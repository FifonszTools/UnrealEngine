// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
ShaderLibraryCookCollection.cpp: cook-side shader library collection, the shader library cooker and its cook host.
=============================================================================*/

#include "RenderCooker/ShaderLibraryCooker.h"

#include "Algo/BinarySearch.h"
#include "Algo/ParallelSort.h"
#include "Cooker/CookArtifact.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "FileCache/FileCache.h"
#include "HAL/FileManager.h"
#include "Interfaces/ITargetPlatform.h"
#include "Internationalization/Regex.h"
#include "IO/IoHash.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/DiagnosticTable.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RHIStrings.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Shader.h"
#include "ShaderCodeArchive.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompilerCore.h"
#include "ShaderLibrary/EditorShaderCodeArchive.h"
#include "ShaderLibrary/EditorShaderStableInfo.h"
#include "ShaderLibrary/IShaderLibraryCookHost.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "String/HexToBytes.h"
#include "UObject/ArchiveCookContext.h"

#include <atomic>

using namespace UE::ShaderLibrary::Private;

namespace UE::ShaderLibrary::Private
{
	using ESaveToDiskTarget = ShaderCodeArchive::ESaveToDiskTarget;
	using ESaveToDiskSortOrder = ShaderCodeArchive::ESaveToDiskSortOrder;

	FCompositeBuffer MakeShaderLibraryResourceBuffer(const FShaderCodeResource& Resource)
	{
		// FShaderCodeResource::AddPipelineUsage writes the usage of one shader map into the header, so the same
		// shader has different headers in different shader maps. The library keeps the usage of a shader in its
		// metadata, merged over every shader map that holds the shader, and stores the resource as the compile
		// job produced it: PopulateHeader builds the header the way the compile job does.
		if (Resource.GetPipelineUsage() == EShaderPipelineUsageFlags::None)
		{
			return Resource.GetCacheBuffer();
		}
		FShaderCodeResource WithoutUsage;
		WithoutUsage.PopulateFromComposite(Resource.GetCacheBuffer(), TArray<FShaderSymbolFile>());
		WithoutUsage.PopulateHeader(Resource.GetUncompressedSize(), Resource.GetShaderCodeSize(), Resource.GetFrequency());
		return WithoutUsage.GetCacheBuffer();
	}
} // UE::ShaderLibrary::Private

/** Index-aligned private cook annotation; only the small stored header is separately owned. */
struct FShaderLibrarySelectedResource
{
	FShaderLibraryResourceDescriptor Descriptor;
	FSharedBuffer StoredHeader;
	FShaderLibraryPlatformHash PlatformHash;
};

/** A stored form of a shader other than the one the archive holds. */
struct FShaderLibraryVariantResource
{
	FShaderLibrarySelectedResource Resource;
	FSharedBuffer Code;
};

static void WriteCookResourceAnnotation(FCbWriter& Writer, const FShaderLibrarySelectedResource& Selected)
{
	Writer.BeginObject();
	Writer << "hash" << Selected.Descriptor.ShaderHash.Hash;
	Writer << "rawhash" << Selected.Descriptor.RawHash;
	Writer << "usize" << Selected.Descriptor.UncompressedSize;
	Writer << "csize" << Selected.Descriptor.CompressedSize;
	Writer << "frequency" << Selected.Descriptor.Frequency;
	Writer.AddBinary("header", Selected.StoredHeader.GetView());
	if (Selected.PlatformHash.IsKnown())
	{
		Writer.AddBinary("platformhash", Selected.PlatformHash.Bytes, Selected.PlatformHash.Size);
	}
	Writer.EndObject();
}

static int64 MeasureCookResourceAnnotation(const FShaderLibrarySelectedResource& Selected)
{
	FCbWriter Row;
	WriteCookResourceAnnotation(Row, Selected);
	return static_cast<int64>(Row.GetSaveSize());
}

static int64 WriteCookResourceAnnotations(FCbWriter& Writer, const FSerializedShaderArchive& Source,
	const FSerializedShaderArchive& Transfer, TConstArrayView<FShaderLibrarySelectedResource> Selected)
{
	check(Selected.Num() == Source.GetNumShaders());
	FCbWriter Annotations;
	Annotations.BeginArray();
	for (int32 TransferIndex = 0; TransferIndex < Transfer.ShaderHashes.Num(); ++TransferIndex)
	{
		if (Transfer.ShaderEntries[TransferIndex].Offset == INDEX_NONE)
		{
			continue; // The coordinator already owns the selected association.
		}
		const int32 SourceIndex = Source.FindShader(Transfer.ShaderHashes[TransferIndex]);
		check(Selected.IsValidIndex(SourceIndex));
		WriteCookResourceAnnotation(Annotations, Selected[SourceIndex]);
	}
	Annotations.EndArray();
	const int64 EncodedSize = static_cast<int64>(Annotations.GetSaveSize()) + 32;
	Writer.AddField("SelectedResources", Annotations.Save());
	return EncodedSize;
}

static bool ReadCookResourceAnnotation(FCbObjectView Row, FShaderLibrarySelectedResource& Out)
{
	Out.Descriptor.ShaderHash.Hash = Row["hash"].AsUInt64();
	Out.Descriptor.RawHash = Row["rawhash"].AsHash();
	Out.Descriptor.UncompressedSize = Row["usize"].AsUInt32();
	Out.Descriptor.CompressedSize = Row["csize"].AsUInt32();
	Out.Descriptor.Frequency = Row["frequency"].AsUInt8();
	const FMemoryView Header = Row["header"].AsBinaryView();
	if (Out.Descriptor.RawHash.IsZero() || Header.IsEmpty())
	{
		return false;
	}
	Out.StoredHeader = FSharedBuffer::Clone(Header);
	const FMemoryView PlatformHash = Row["platformhash"].AsBinaryView();
	if (!PlatformHash.IsEmpty() && PlatformHash.GetSize() <= FShaderLibraryPlatformHash::MaxSize)
	{
		Out.PlatformHash.Size = static_cast<uint8>(PlatformHash.GetSize());
		FMemory::Memcpy(Out.PlatformHash.Bytes, PlatformHash.GetData(), PlatformHash.GetSize());
	}
	return true;
}

/**
 * ExistingShaderCode is the code the transfer carried for shaders the archive already had: where such a shader
 * arrives in another stored form than the selected one, that form is kept in InOutVariants.
 */
static bool AdoptCookResourceAnnotations(FCbFieldView Field, int32 FirstNewShaderIndex,
	const FSerializedShaderArchive& Archive, TArray<FShaderLibrarySelectedResource>& Selected,
	const TMap<FShaderHash, FMemoryView>& ExistingShaderCode, TMap<FIoHash, FShaderLibraryVariantResource>& InOutVariants)
{
	if (!Field.HasValue())
	{
		return Archive.GetNumShaders() == FirstNewShaderIndex;
	}
	check(Selected.Num() == FirstNewShaderIndex);
	Selected.SetNum(Archive.GetNumShaders());
	if (!Field.IsArray())
	{
		return false;
	}
	for (FCbFieldView RowField : Field.AsArrayView())
	{
		if (!RowField.IsObject())
		{
			return false;
		}
		FCbObjectView Row = RowField.AsObjectView();
		FShaderHash ShaderHash;
		ShaderHash.Hash = Row["hash"].AsUInt64();
		const int32 ShaderIndex = Archive.FindShader(ShaderHash);
		if (ShaderIndex != INDEX_NONE && ShaderIndex < FirstNewShaderIndex)
		{
			// The coordinator keeps its first-installed association; another stored form is kept beside it.
			const FIoHash RawHash = Row["rawhash"].AsHash();
			if (RawHash != Selected[ShaderIndex].Descriptor.RawHash && !InOutVariants.Contains(RawHash))
			{
				const FMemoryView* Code = ExistingShaderCode.Find(ShaderHash);
				FShaderLibraryVariantResource Variant;
				if (!Code || !ReadCookResourceAnnotation(Row, Variant.Resource) || Variant.Resource.Descriptor.CompressedSize != Code->GetSize())
				{
					return false;
				}
				Variant.Code = FSharedBuffer::Clone(*Code);
				InOutVariants.Add(RawHash, MoveTemp(Variant));
			}
			continue;
		}
		if (!Selected.IsValidIndex(ShaderIndex) || Selected[ShaderIndex].StoredHeader)
		{
			return false;
		}
		FShaderLibrarySelectedResource& Association = Selected[ShaderIndex];
		if (!ReadCookResourceAnnotation(Row, Association) || Association.Descriptor.CompressedSize != Archive.ShaderEntries[ShaderIndex].Size)
		{
			return false;
		}
	}
	for (int32 Index = FirstNewShaderIndex; Index < Selected.Num(); ++Index)
	{
		if (!Selected[Index].StoredHeader || Selected[Index].Descriptor.ShaderHash != Archive.ShaderHashes[Index])
		{
			return false;
		}
	}
	return true;
}

// Formats whose PlatformHash statistic is known to equal the hash embedded in the shader code.
static bool CapturesPlatformHash(FName ShaderFormat)
{
	return ShaderFormat.ToString().StartsWith(TEXT("PCD3D_"));
}

static FShaderLibraryPlatformHash GetCompilerPlatformHash(const FShaderMapResourceCode& Code, int32 Index)
{
	// Producer: UE::ShaderCompilerCommon::kPlatformHashStatName, set in D3DShaderCompilerDXC.cpp. RenderCooker does not depend on ShaderCompilerCommon.
	static const FName PlatformHashStatName(TEXT("PlatformHash"));
	FShaderLibraryPlatformHash PlatformHash;
	if (!Code.ShaderEditorOnlyDataEntries.IsValidIndex(Index))
	{
		return PlatformHash;
	}
	for (const FGenericShaderStat& Stat : Code.ShaderEditorOnlyDataEntries[Index].ShaderStatistics)
	{
		if (Stat.StatName != PlatformHashStatName)
		{
			continue;
		}
		const FString* Hex = Stat.Value.TryGet<FString>();
		if (Hex && Hex->Len() % 2 == 0 && Hex->Len() <= 2 * FShaderLibraryPlatformHash::MaxSize)
		{
			bool bAllHex = true;
			for (int32 CharIndex = 0; CharIndex < Hex->Len(); ++CharIndex)
			{
				bAllHex &= FChar::IsHexDigit((*Hex)[CharIndex]);
			}
			if (bAllHex)
			{
				UE::String::HexToBytes(FStringView(*Hex), PlatformHash.Bytes);
				PlatformHash.Size = static_cast<uint8>(Hex->Len() / 2);
			}
		}
		break;
	}
	return PlatformHash;
}

/**
 * The metadata of the library that a Zen cook has open for one shader platform. Targets with the same shader platform
 * share it, one after the other: the cook saves and publishes a target's library before it populates the next target's.
 */
struct FShaderLibraryEffectiveState
{
	/** Global: what every target populated so far published. A project library: the packages of the target populated last. */
	FShaderLibraryMetadataState Reusable;
	/** The Stages each target published or saved. They outlive the population of another target. */
	TMap<const ITargetPlatform*, TArray<FShaderLibraryStageMetadata>> RetainedStagesByTarget;
	uint32 ResourceHeaderSize = 0;
};

static FShaderLibraryMetadataState FilterShaderLibraryMetadata(const FShaderLibraryMetadataState& Parent,
	FShaderMapAssetAssociations::FAssetFilterFunctionRef KeepAsset,
	FShaderMapAssetAssociations::FShaderMapFilterFunction ExcludeMap = nullptr)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FilterMetadata);
	FShaderLibraryMetadataState Filtered;
	TArray<int32> NewToOld;
	Filtered.Metadata.CreateFromFilteredAssets(Parent.Metadata, NewToOld, KeepAsset, ExcludeMap);
	check(NewToOld.Num() == Filtered.Metadata.GetNumShaders());
	check(Parent.SelectedResources.Num() == Parent.Metadata.GetNumShaders());
	check(Parent.PlatformHashes.IsEmpty() || Parent.PlatformHashes.Num() == Parent.SelectedResources.Num());
	Filtered.SelectedResources.Reserve(NewToOld.Num());
	for (int32 OldIndex : NewToOld)
	{
		Filtered.SelectedResources.Add(Parent.SelectedResources[OldIndex]);
	}
	if (!Parent.PlatformHashes.IsEmpty())
	{
		Filtered.PlatformHashes.Reserve(NewToOld.Num());
		for (int32 OldIndex : NewToOld)
		{
			Filtered.PlatformHashes.Add(Parent.PlatformHashes[OldIndex]);
		}
	}
	return Filtered;
}

// Publication fingerprints cover metadata only; no shader body access or serialized-output buffer.
class FShaderPublicationHasher
{
public:
	void Scalar(uint64 Value)
	{
		if (BufferedBytes + sizeof(Value) > sizeof(Buffer)) { Flush(); }
		for (uint32 Index = 0; Index != 8; ++Index) { Buffer[BufferedBytes++] = uint8(Value >> (Index * 8)); }
	}
	void String(const FString& Value)
	{
		FTCHARToUTF8 Utf8(*Value);
		Scalar(Utf8.Length());
		Append(Utf8.Get(), Utf8.Length());
	}
	void State(const FShaderLibraryMetadataState& State, bool bStoredLayout)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(bStoredLayout ? TEXT("FingerprintStoredStage") : TEXT("FingerprintReusable"));
		const FSerializedShaderArchive& Metadata = State.Metadata;
		Scalar(bStoredLayout);
		if (!bStoredLayout)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintSortShaders);
			Indices.Reset();
			Indices.Reserve(FMath::Max(Metadata.ShaderHashes.Num(), Metadata.ShaderMapHashes.Num()));
			for (int32 Index = 0; Index < Metadata.ShaderHashes.Num(); ++Index) { Indices.Add(Index); }
			Indices.Sort([&](int32 A, int32 B) { return Metadata.ShaderHashes[A] < Metadata.ShaderHashes[B]; });
		}
		Scalar(Metadata.ShaderHashes.Num());
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintShaderFields);
			for (int32 Position = 0; Position < Metadata.ShaderHashes.Num(); ++Position)
			{
				const int32 Index = bStoredLayout ? Position : Indices[Position];
				Scalar(Metadata.ShaderHashes[Index].Hash);
				const FShaderCodeEntry& Entry = Metadata.ShaderEntries[Index];
				Scalar(Entry.Size);
				Scalar(Entry.Packed);
				Scalar(Entry.IsPartOfLibrary() ? Entry.GetLibraryIndex() : Entry.GetUncompressedSize());
				if (bStoredLayout) { Scalar(Entry.Offset); }
				const FShaderLibraryPlatformHash PlatformHash = State.GetPlatformHash(Index);
				Scalar(PlatformHash.Size);
				Append(PlatformHash.Bytes, sizeof(PlatformHash.Bytes));
				const auto& Resource = State.SelectedResources[Index];
				Scalar(Resource.ShaderHash.Hash);
				Append(Resource.RawHash.GetBytes(), sizeof(FIoHash));
				Scalar(Resource.CompressedSize);
				Scalar(Resource.UncompressedSize);
				Scalar(Resource.Frequency);
				const auto& Types = Metadata.ShaderTypes[Index].Data;
				Scalar(Types.Num());
				for (uint64 Type : Types) { Scalar(Type); }
			}
		}
		if (!bStoredLayout)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintSortMaps);
			Indices.Reset();
			for (int32 Index = 0; Index < Metadata.ShaderMapHashes.Num(); ++Index) { Indices.Add(Index); }
			Indices.Sort([&](int32 A, int32 B) { return Metadata.ShaderMapHashes[A] < Metadata.ShaderMapHashes[B]; });
		}
		Scalar(Metadata.ShaderMapHashes.Num());
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintMapFields);
			for (int32 Position = 0; Position < Metadata.ShaderMapHashes.Num(); ++Position)
			{
				const int32 Index = bStoredLayout ? Position : Indices[Position];
				Scalar(Metadata.ShaderMapHashes[Index].Hash);
				const FShaderMapEntry& Map = Metadata.ShaderMapEntries[Index];
				Scalar(Map.NumShaders);
				// Finalize increments this count. The direct-copy reusable path preserves its seed.
				Scalar(Map.NumPreloadEntries);
				if (bStoredLayout)
				{
					Scalar(Map.ShaderIndicesOffset);
					Scalar(Map.FirstPreloadIndex);
				}
				else
				{
					for (uint32 Slot = 0; Slot < Map.NumShaders; ++Slot)
					{
						Scalar(Metadata.ShaderHashes[Metadata.ShaderIndices[Map.ShaderIndicesOffset + Slot]].Hash);
					}
				}
			}
		}
		if (bStoredLayout)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintStoredLayout);
			Scalar(Metadata.ShaderIndices.Num());
			for (uint32 Index : Metadata.ShaderIndices) { Scalar(Index); }
			Scalar(Metadata.PreloadEntries.Num());
			for (const FFileCachePreloadEntry& Entry : Metadata.PreloadEntries)
			{
				Scalar(Entry.Offset);
				Scalar(Entry.Size);
			}
		}
		const auto& Assets = Metadata.GetShaderMapAssetAssociations().ViewAssets();
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintSortAssets);
			AssetEntries.Reset(Assets.Num());
			for (const auto& Pair : Assets) { AssetEntries.Add(&Pair); }
			Algo::ParallelDeterministicSort(AssetEntries,
				[](const auto* A, const auto* B) { return A->Key.LexicalLess(B->Key); });
		}
		Scalar(AssetEntries.Num());
		TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FingerprintAssetFields);
		for (const auto* Asset : AssetEntries)
		{
			String(Asset->Key.ToString());
			Maps.Reset();
			Maps.Append(Asset->Value.ShaderMaps);
			Maps.Sort();
			Scalar(Maps.Num());
			for (FShaderHash Map : Maps) { Scalar(Map.Hash); }
		}
	}
	FIoHash Finalize() { Flush(); return Hash.Finalize(); }
private:
	// Batch the same byte stream; update boundaries must not affect publication identity.
	void Flush()
	{
		if (BufferedBytes)
		{
			Hash.Update(Buffer, BufferedBytes);
			BufferedBytes = 0;
		}
	}
	void Append(const void* Data, uint64 Size)
	{
		if (Size == 0) { return; }
		if (BufferedBytes + Size > sizeof(Buffer)) { Flush(); }
		if (Size >= sizeof(Buffer))
		{
			Hash.Update(Data, Size);
		}
		else
		{
			FMemory::Memcpy(Buffer + BufferedBytes, Data, Size);
			BufferedBytes += Size;
		}
	}
	FIoHashBuilder Hash;
	uint8 Buffer[4096];
	uint64 BufferedBytes = 0;
	TArray<int32> Indices;
	TArray<const TPair<FName, FShaderMapAssetAssociations::FAssociatedAssetData>*> AssetEntries;
	TArray<FShaderHash> Maps;
};

FIoHash HashShaderLibraryPublicationMetadata(const FShaderLibraryPublicationSource& Source)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::HashPublicationMetadata);
	FShaderPublicationHasher Hash;
	Hash.String(TEXT("ShaderLibraryPublicationMetadata"));
	Hash.String(Source.LibraryName);
	Hash.String(Source.FormatName.ToString());
	Hash.Scalar(Source.ResourceHeaderSize);
	Hash.State(*Source.Reusable, false);
	Hash.Scalar(Source.StageViews.Num());
	for (const FShaderLibraryStageMetadata& Stage : Source.StageViews)
	{
		Hash.String(Stage.Name);
		Hash.String(Stage.FormatName.ToString());
		Hash.Scalar(uint32(Stage.ChunkId));
		Hash.State(Stage.State, true);
	}
	return Hash.Finalize();
}

void CombineShaderLibraryDescriptions(TConstArrayView<const FShaderLibraryCaptureOutput*> Members,
	FName FormatName, TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::CombineDescriptions);
	for (const FShaderLibraryCaptureOutput* Member : Members)
	{
		for (const FShaderLibraryCapturedMap& Map : Member->Maps)
		{
			if (Map.FormatName != FormatName)
			{
				continue;
			}
			checkf(Map.Uses.Num() == Map.Shaders.Num(), TEXT("A described shader map has one use per shader"));
			for (int32 Slot = 0; Slot < Map.Shaders.Num(); ++Slot)
			{
				const FShaderLibraryShaderUse& Use = Map.Uses[Slot];
				CombineShaderUse(InOutCombinedShaders, Map.Shaders[Slot], Use.PlatformHash, Use.PipelineUsage, Use.Types);
			}
		}
	}
}

/** Adds the shader maps of FormatName in Members to State, each associated with the package that describes it. */
static bool AddDescribedShaderMaps(TConstArrayView<const FShaderLibraryCaptureOutput*> Members, FName FormatName,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryMetadataState& State, FString& OutError)
{
	TArray<FShaderHash> SlotShaders;
	for (const FShaderLibraryCaptureOutput* Member : Members)
	{
		FShaderMapAssetPaths Package;
		Package.Add(Member->PackageName);
		for (const FShaderLibraryCapturedMap& Map : Member->Maps)
		{
			if (Map.FormatName != FormatName)
			{
				continue;
			}
			SlotShaders.Reset();
			for (const FShaderLibraryResourceDescriptor& Descriptor : Map.Shaders)
			{
				SlotShaders.Add(Descriptor.ShaderHash);
			}
			if (!AddShaderMapWithCombinedShaders(State, Map.ResourceHash, SlotShaders, &Package, CombinedShaders, OutError))
			{
				return false;
			}
		}
	}
	return true;
}

bool BuildShaderLibraryPiece(TConstArrayView<const FShaderLibraryCaptureOutput*> Members, FName FormatName,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryMetadataState& OutPiece, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::BuildPiece);
	OutPiece = FShaderLibraryMetadataState();
	if (!AddDescribedShaderMaps(Members, FormatName, CombinedShaders, OutPiece, OutError))
	{
		return false;
	}
	FinishCombinedShaderLibraryState(OutPiece);
	return true;
}

namespace
{
	class FShaderLibraryCountArchive final : public FArchive
	{
	public:
		FShaderLibraryCountArchive() { SetIsSaving(true); }
		virtual void Serialize(void*, int64 Length) override { Position += Length; }
		virtual int64 Tell() override { return Position; }
		virtual void Seek(int64 InPosition) override { Position = InPosition; }
	private:
		int64 Position = 0;
	};

	int64 GetProjectedShaderStageBytes(FSerializedShaderArchive& Metadata)
	{
		if (Metadata.GetNumShaderMaps() == 0)
		{
			return 0;
		}
		FShaderLibraryCountArchive Counter;
		FSerializedShaderArchive::SerializeHeaderVersion(Counter);
		Metadata.Serialize(Counter);
		int64 Result = Counter.Tell();
		for (const FShaderCodeEntry& Shader : Metadata.ShaderEntries)
		{
			Result += Shader.Size;
		}
		return Result;
	}
}

static bool SaveShaderLibraryMetadataSidecars(FShaderLibraryMetadataState& State,
	const FString& LibraryName, FName FormatName, const FString& OutputDir, const FString& MetaOutputDir,
	ShaderCodeArchive::ESaveToDiskTarget Target, TArray<FString>* OutFilenames = nullptr)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::SaveMetadataSidecars);
	if (State.Metadata.GetNumShaderMaps() == 0)
	{
		return true;
	}
	const FString IntermediateDir = GetShaderCodeIntermediatePath() / FormatName.ToString();
	if (!IFileManager::Get().MakeDirectory(*IntermediateDir, true) ||
		!IFileManager::Get().MakeDirectory(*OutputDir, true))
	{
		UE_LOGF(LogShaderLibrary, Error, "Cannot create shader sidecar directories '%ls' or '%ls' for %ls/%ls",
			*IntermediateDir, *OutputDir, *LibraryName, *FormatName.ToString());
		return false;
	}
	auto CopySidecar = [&](const FString& Source, const FString& Destination, bool bAddOutput)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::CopyMetadataSidecar);
		if (IFileManager::Get().Copy(*Destination, *Source, true, true) != COPY_OK)
		{
			UE_LOGF(LogShaderLibrary, Error, "Cannot copy shader sidecar from '%ls' to '%ls' for %ls/%ls",
				*Source, *Destination, *LibraryName, *FormatName.ToString());
			return false;
		}
		if (bAddOutput && OutFilenames)
		{
			OutFilenames->Add(Destination);
		}
		if (!MetaOutputDir.IsEmpty())
		{
			const FString MetadataDestination = MetaOutputDir / TEXT("../ShaderLibrarySource") / FPaths::GetCleanFilename(Destination);
			if (IFileManager::Get().Copy(*MetadataDestination, *Source, true, true) != COPY_OK)
			{
				UE_LOGF(LogShaderLibrary, Error, "Cannot copy shader sidecar from '%ls' to '%ls' for %ls/%ls",
					*Source, *MetadataDestination, *LibraryName, *FormatName.ToString());
				return false;
			}
		}
		return true;
	};
	const FString TypeIntermediate = GetShaderTypeInfoFilename(IntermediateDir, LibraryName, FormatName, Target);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::WriteTypeSidecar);
		TUniquePtr<FArchive> Writer(IFileManager::Get().CreateFileWriter(*TypeIntermediate));
		if (!Writer)
		{
			UE_LOGF(LogShaderLibrary, Error, "Cannot write shader type sidecar '%ls' for %ls/%ls",
				*TypeIntermediate, *LibraryName, *FormatName.ToString());
			return false;
		}
		*Writer << State.Metadata.ShaderTypes;
		Writer->Close();
		if (Writer->IsError())
		{
			UE_LOGF(LogShaderLibrary, Error, "Cannot finish shader type sidecar '%ls' for %ls/%ls",
				*TypeIntermediate, *LibraryName, *FormatName.ToString());
			return false;
		}
	}
	if (!CopySidecar(TypeIntermediate, GetShaderTypeInfoFilename(OutputDir, LibraryName, FormatName, Target), true))
	{
		return false;
	}
	const FString AssetIntermediate = GetShaderAssetInfoFilename(IntermediateDir, LibraryName, FormatName, Target);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::WriteAssetSidecar);
		TUniquePtr<FArchive> Writer(IFileManager::Get().CreateFileWriter(*AssetIntermediate));
		if (!Writer)
		{
			UE_LOGF(LogShaderLibrary, Error, "Cannot write shader asset sidecar '%ls' for %ls/%ls",
				*AssetIntermediate, *LibraryName, *FormatName.ToString());
			return false;
		}
		State.Metadata.SaveAssetInfo(*Writer);
		Writer->Close();
		if (Writer->IsError())
		{
			UE_LOGF(LogShaderLibrary, Error, "Cannot finish shader asset sidecar '%ls' for %ls/%ls",
				*AssetIntermediate, *LibraryName, *FormatName.ToString());
			return false;
		}
	}
	return CopySidecar(AssetIntermediate, GetShaderAssetInfoFilename(OutputDir, LibraryName, FormatName, Target), false);
}

bool TryDeleteShaderLibraryStageSidecars(const FString& LibraryName, int32 ChunkId, FName FormatName, const FString& ShaderCodeDir,
	const FString& MetaDataPath)
{
	using namespace UE::ShaderLibrary::Private;
	const FString StageLibraryName = GetShaderLibraryNameForChunk(LibraryName, ChunkId);
	bool bDeleted = true;
	for (const FString& Directory : { ShaderCodeDir, MetaDataPath.IsEmpty() ? FString() : MetaDataPath / TEXT("../ShaderLibrarySource") })
	{
		if (Directory.IsEmpty()) { continue; }
		for (const FString& Filename : {
			GetShaderTypeInfoFilename(Directory, StageLibraryName, FormatName, ESaveToDiskTarget::Staging),
			GetShaderAssetInfoFilename(Directory, StageLibraryName, FormatName, ESaveToDiskTarget::Staging) })
		{
			// The cook's artifact view is told first; the file itself is what must not stay.
			ShaderDeleteFile(*Filename, false, false, true);
			if (IFileManager::Get().FileExists(*Filename) && !IFileManager::Get().Delete(*Filename, false, false, true))
			{
				UE_LOGF(LogShaderLibrary, Error, "Cannot delete obsolete shader sidecar '%ls'", *Filename);
				bDeleted = false;
			}
		}
	}
	return bDeleted;
}

/** The cook's shader library: shader code and stable keys collected per shader platform while cooking, and the archives written from them. */
class FShaderLibraryCookCollection
{
	FCriticalSection ShaderCodeCS;
	// At cook time, shader code collection for each shader platform
	FEditorShaderCodeArchive* EditorShaderCodeArchive[EShaderPlatform::SP_NumPlatforms];
	// Zen cook only: exact selected DDC resource annotations, aligned with each archive's shader indices.
	TArray<FShaderLibrarySelectedResource> EditorSelectedResources[EShaderPlatform::SP_NumPlatforms];
	int64 MaxSelectedAnnotationSize[EShaderPlatform::SP_NumPlatforms];
	TUniquePtr<FShaderLibraryEffectiveState> EffectiveMetadata[EShaderPlatform::SP_NumPlatforms];
	TUniquePtr<FShaderLibraryPreparedOutput> PreparedOutput[EShaderPlatform::SP_NumPlatforms];
	/** By raw hash. A package description can name any stored form its save used, so all of them are kept. */
	TMap<FIoHash, FShaderLibraryVariantResource> EditorVariantResources[EShaderPlatform::SP_NumPlatforms];
	/** Variants a cook worker has not sent to the director yet. */
	TArray<FIoHash> EditorVariantsToSend[EShaderPlatform::SP_NumPlatforms];
	// At cook time, whether we saved the shader code archive via SaveShaderLibraryChunk, so we can avoid saving it again in the end.
	// [RCL] FIXME 2020-11-25: this tracking is not perfect as the code in the asset registry performs chunking by ITargetPlatform, whereas if two platforms
	// share the same shader format (e.g. Vulkan on Linux and Windows), we cannot make such a distinction. However, as of now it is a very hypothetical case
	// as the project settings don't allow disabling chunking for a particular platform.
	TSet<int32> ChunksSaved[EShaderPlatform::SP_NumPlatforms];
	// At cook time, shader code collection for each shader platform
	FEditorShaderStableInfo* EditorShaderStableInfo[EShaderPlatform::SP_NumPlatforms];
	// Cached bit field for shader formats that require stable keys
	TBitArray<> ShaderFormatsThatNeedStableKeys;
	// At cook time, shader stats for each shader platform
	FShaderCodeStats EditorShaderCodeStats[EShaderPlatform::SP_NumPlatforms];
	// At cook time, EditorShaderCodeStats as it was when the open library was opened: the total of the libraries closed before it
	FShaderCodeStats CodeStatsAtLibraryOpen[EShaderPlatform::SP_NumPlatforms];
	// At cook time, whether the shader archive supports pipelines (only OpenGL should)
	bool EditorArchivePipelines[EShaderPlatform::SP_NumPlatforms];
	bool bIsEditorShaderCodeArchiveEmpty = true;
	bool bIsEditorShaderStableInfoEmpty = true;
	// Whether the archives are also packaged as native shader libraries for formats that support them
	bool bNativeFormat;

	// Zen cook: the library publishes metadata and selected DDC resources instead of shader code files
	bool bWithoutCodeFiles = false;

public:
	FShaderLibraryCookCollection(bool bInNativeFormat, bool bInWithoutCodeFiles)
		: bNativeFormat(bInNativeFormat)
		, bWithoutCodeFiles(bInWithoutCodeFiles)
	{
		ShaderFormatsThatNeedStableKeys.Init(false, EShaderPlatform::SP_NumPlatforms);
		FMemory::Memzero(EditorShaderCodeArchive);
		FMemory::Memzero(MaxSelectedAnnotationSize);
		FMemory::Memzero(EditorShaderStableInfo);
		FMemory::Memzero(EditorShaderCodeStats);
		FMemory::Memzero(EditorArchivePipelines);
		for (int32 Idx = 0; Idx < UE_ARRAY_COUNT(ChunksSaved); ++Idx)
		{
			ChunksSaved[Idx].Empty();
		}
	}

	~FShaderLibraryCookCollection()
	{
		for (uint32 i = 0; i < EShaderPlatform::SP_NumPlatforms; i++)
		{
			if (EditorShaderCodeArchive[i])
			{
				delete EditorShaderCodeArchive[i];
			}
			if (EditorShaderStableInfo[i])
			{
				delete EditorShaderStableInfo[i];
			}
		}
		FMemory::Memzero(EditorShaderCodeArchive);
		FMemory::Memzero(EditorShaderStableInfo);
	}

	void OpenLibrary(FString const& Name)
	{
		if (!bIsEditorShaderCodeArchiveEmpty)
		{
			for (uint32 i = 0; i < EShaderPlatform::SP_NumPlatforms; i++)
			{
				FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[i];
				if (CodeArchive)
				{
					CodeArchive->OpenLibrary(Name);
					CodeStatsAtLibraryOpen[i] = EditorShaderCodeStats[i];
					EditorSelectedResources[i].Reset();
					EditorVariantResources[i].Reset();
					EditorVariantsToSend[i].Reset();
					MaxSelectedAnnotationSize[i] = 0;
					EffectiveMetadata[i].Reset();
					PreparedOutput[i].Reset();
				}
			}
		}
		if (!bIsEditorShaderStableInfoEmpty)
		{
			for (uint32 i = 0; i < EShaderPlatform::SP_NumPlatforms; i++)
			{
				FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[i];
				if (StableArchive)
				{
					StableArchive->OpenLibrary(Name);
				}
			}
		}
	}

	void CloseLibrary(FString const& Name)
	{
		for (uint32 i = 0; i < EShaderPlatform::SP_NumPlatforms; i++)
		{
			if (EditorShaderCodeArchive[i])
			{
				EditorShaderCodeArchive[i]->CloseLibrary(Name);
				EditorSelectedResources[i].Reset();
				EditorVariantResources[i].Reset();
				EditorVariantsToSend[i].Reset();
				MaxSelectedAnnotationSize[i] = 0;
				EffectiveMetadata[i].Reset();
				PreparedOutput[i].Reset();
			}
			if (EditorShaderStableInfo[i])
			{
				EditorShaderStableInfo[i]->CloseLibrary(Name);
			}
			ChunksSaved[i].Empty();
		}
	}

	FString GetFormatAndPlatformName(const FName& Format)
	{
		EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(Format);
		FName PossiblyAdjustedFormat = LegacyShaderPlatformToShaderFormat(Platform);	// Vulkan and GL switch between name variants depending on CVars

		return PossiblyAdjustedFormat.ToString() + TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
	}

	void CleanDirectories(TArray<FName> const& ShaderFormats)
	{
		const FString IntermediatePathBase = GetShaderCodeIntermediatePath();
		for (FName const& Format : ShaderFormats)
		{
			FString ShaderIntermediateLocation = IntermediatePathBase / Format.ToString();
			FString ShaderPlatformIntermediateLocation = IntermediatePathBase / GetFormatAndPlatformName(Format);
			ShaderDeleteDirectory(*ShaderIntermediateLocation, false, true);
			ShaderDeleteDirectory(*ShaderPlatformIntermediateLocation, false, true);
		}
	}

	void CookShaderFormats(TArray<FShaderLibraryCooker::FShaderFormatDescriptor> const& ShaderFormats)
	{
		for (const FShaderLibraryCooker::FShaderFormatDescriptor& Descriptor : ShaderFormats)
		{
			FName const& Format = Descriptor.ShaderFormat;

			EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(Format);
			FString FormatAndPlatformName = GetFormatAndPlatformName(Format);
			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
			if (!CodeArchive)
			{
				bIsEditorShaderCodeArchiveEmpty = false;
				CodeArchive = new FEditorShaderCodeArchive(FName(FormatAndPlatformName));
				EditorShaderCodeArchive[Platform] = CodeArchive;
				EditorArchivePipelines[Platform] = !bNativeFormat;
			}
			check(CodeArchive);
		}
		for (const FShaderLibraryCooker::FShaderFormatDescriptor& Descriptor : ShaderFormats)
		{
			FName const& Format = Descriptor.ShaderFormat;
			bool bUseStableKeys = Descriptor.bNeedsStableKeys;

			EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(Format);
			FName PossiblyAdjustedFormat = LegacyShaderPlatformToShaderFormat(Platform);	// Vulkan and GL switch between name variants depending on CVars
			FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[Platform];
			if (!StableArchive && bUseStableKeys)
			{
				bIsEditorShaderStableInfoEmpty = false;
				StableArchive = new FEditorShaderStableInfo(PossiblyAdjustedFormat);
				EditorShaderStableInfo[Platform] = StableArchive;
				ShaderFormatsThatNeedStableKeys[(int)Platform] = true;
			}
		}
	}

	bool NeedsShaderStableKeys(EShaderPlatform Platform)
	{
		if (Platform == EShaderPlatform::SP_NumPlatforms)
		{
			return ShaderFormatsThatNeedStableKeys.Find(true) != INDEX_NONE;
		}
		return (ShaderFormatsThatNeedStableKeys[(int)Platform]) != 0;
	}

	void AddShaderCode(EShaderPlatform Platform, const FShaderMapResourceCode* Code,
		const FShaderMapAssetPaths& AssociatedAssets, FShaderLibraryCapturedMap* OutCapturedMap = nullptr)
	{
		// Hash the stored representation once per contribution, before taking the archive lock.
		// The same descriptors serve package capture and genuinely installed slots.
		TArray<FShaderLibraryResourceDescriptor> Descriptors;
		TArray<FSharedBuffer> StoredHeaders;
		const bool bCapturePlatformHash = bWithoutCodeFiles && CapturesPlatformHash(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform));
		if (bWithoutCodeFiles)
		{
			Descriptors.Reserve(Code->ShaderCodeResources.Num());
			StoredHeaders.Reserve(Code->ShaderCodeResources.Num());
			for (int32 Index = 0; Index < Code->ShaderCodeResources.Num(); ++Index)
			{
				const FShaderCodeResource& Resource = Code->ShaderCodeResources[Index];
				auto& Descriptor = Descriptors.AddDefaulted_GetRef();
				Descriptor.ShaderHash = Code->ShaderHashes[Index];
				const FCompositeBuffer Stored = MakeShaderLibraryResourceBuffer(Resource);
				Descriptor.RawHash = FIoHash::HashBuffer(Stored);
				StoredHeaders.Add(Stored.GetSegments()[0]);
				Descriptor.UncompressedSize = Resource.GetUncompressedSize();
				Descriptor.CompressedSize = Resource.GetCodeBuffer().GetSize();
				Descriptor.Frequency = static_cast<uint8>(Resource.GetFrequency());
			}
		}
		if (OutCapturedMap)
		{
			OutCapturedMap->ResourceHash = Code->ResourceHash;
			OutCapturedMap->Shaders = Descriptors;
			OutCapturedMap->Uses.Reserve(Descriptors.Num());
			for (int32 Index = 0; Index < Descriptors.Num(); ++Index)
			{
				FShaderLibraryShaderUse& Use = OutCapturedMap->Uses.AddDefaulted_GetRef();
				Use.PipelineUsage = Code->GetShaderPipelineUsage(Index);
				if (Code->ShaderEditorOnlyDataEntries.IsValidIndex(Index))
				{
					AddShaderTypeHashes(Use.Types, Code->ShaderEditorOnlyDataEntries[Index].ShaderTypeHashes);
				}
				if (bCapturePlatformHash)
				{
					Use.PlatformHash = GetCompilerPlatformHash(*Code, Index);
				}
			}
		}
		FScopeLock ScopeLock(&ShaderCodeCS);
		checkf(Platform < UE_ARRAY_COUNT(EditorShaderCodeStats), TEXT("FShaderCodeLibrary::AddShaderCode can only be called with a valid shader platform (expected no more than %d, passed: %d)"),
			static_cast<int32>(UE_ARRAY_COUNT(EditorShaderCodeStats)), static_cast<int32>(Platform));
		static_assert(UE_ARRAY_COUNT(EditorShaderCodeStats) == UE_ARRAY_COUNT(EditorShaderCodeArchive), "Size of EditorShaderCodeStats must match size of EditorShaderCodeArchive");

		FShaderCodeStats& CodeStats = EditorShaderCodeStats[Platform];
		FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
		checkf(CodeArchive, TEXT("EditorShaderCodeArchive for (EShaderPlatform)%d is null!"), (int32)Platform);
		if (OutCapturedMap && bWithoutCodeFiles)
		{
			OutCapturedMap->LibraryName = CodeArchive->GetLibraryName();
			OutCapturedMap->FormatName = CodeArchive->GetFormatAndPlatformName();
		}

		const int32 FirstNewShaderIndex = CodeArchive->GetMetadata().GetNumShaders();
		CodeArchive->AddShaderCode(Code, AssociatedAssets, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook, &CodeStats);
		if (bWithoutCodeFiles)
		{
			TArray<FShaderLibrarySelectedResource>& Selected = EditorSelectedResources[Platform];
			check(Selected.Num() == FirstNewShaderIndex);
			const FSerializedShaderArchive& Metadata = CodeArchive->GetMetadata();
			for (int32 Index = 0; Index < Descriptors.Num(); ++Index)
			{
				const int32 InstalledIndex = Metadata.FindShader(Descriptors[Index].ShaderHash);
				if (InstalledIndex >= Selected.Num())
				{
					check(InstalledIndex == Selected.Num());
					FShaderLibrarySelectedResource& Association = Selected.AddDefaulted_GetRef();
					Association.Descriptor = Descriptors[Index];
					// Unpack can retain the entire original DDC value through its header view.
					// Own only the small header beside the unchanged code buffer.
					Association.StoredHeader = FSharedBuffer::Clone(StoredHeaders[Index].GetView());
					// The first contribution decides: a later duplicate never fills in an unknown hash, and readers then use the shader body.
					if (bCapturePlatformHash)
					{
						Association.PlatformHash = GetCompilerPlatformHash(*Code, Index);
					}
					MaxSelectedAnnotationSize[Platform] = FMath::Max(MaxSelectedAnnotationSize[Platform],
						MeasureCookResourceAnnotation(Association));
				}
				else if (Selected[InstalledIndex].Descriptor.RawHash != Descriptors[Index].RawHash
					&& !EditorVariantResources[Platform].Contains(Descriptors[Index].RawHash))
				{
					FShaderLibraryVariantResource& Variant = EditorVariantResources[Platform].Add(Descriptors[Index].RawHash);
					Variant.Resource.Descriptor = Descriptors[Index];
					Variant.Resource.StoredHeader = FSharedBuffer::Clone(StoredHeaders[Index].GetView());
					if (bCapturePlatformHash)
					{
						Variant.Resource.PlatformHash = GetCompilerPlatformHash(*Code, Index);
					}
					Variant.Code = Code->ShaderCodeResources[Index].GetCodeBuffer();
					EditorVariantsToSend[Platform].Add(Descriptors[Index].RawHash);
				}
			}
			check(Selected.Num() == Metadata.GetNumShaders());
		}
	}

	std::atomic<int32> NumSavesWithoutCaptureReported{ 0 };

	/**
	 * Logs an Error, for the first occurrences, when the save of a package adds a shader map that the library does not
	 * have yet to a package library outside a capture: only in a cook without code files, and not for Global. Such a
	 * map is in no package's shader description, so no package library gets it. A map that the library has was
	 * described by the save that added it, which a further pass of the same save does not repeat.
	 */
	void ReportSaveWithoutCapture(EShaderPlatform Platform, const FShaderMapResourceCode* Code, const FShaderMapAssetPaths& AssociatedAssets)
	{
		constexpr int32 MaxReported = 20;
		if (!bWithoutCodeFiles || NumSavesWithoutCaptureReported.load(std::memory_order_relaxed) >= MaxReported)
		{
			return;
		}
		FString LibraryName;
		{
			FScopeLock ScopeLock(&ShaderCodeCS);
			const FEditorShaderCodeArchive* CodeArchive = Platform < UE_ARRAY_COUNT(EditorShaderCodeArchive) ? EditorShaderCodeArchive[Platform] : nullptr;
			if (!CodeArchive || CodeArchive->GetLibraryName() == TEXT("Global")
				|| CodeArchive->GetMetadata().FindShaderMap(Code->ResourceHash) != INDEX_NONE)
			{
				return;
			}
			LibraryName = CodeArchive->GetLibraryName();
		}
		const int32 NumReported = NumSavesWithoutCaptureReported.fetch_add(1, std::memory_order_relaxed) + 1;
		if (NumReported <= MaxReported)
		{
			FString Assets;
			int32 NumListed = 0;
			for (const FName& Asset : AssociatedAssets)
			{
				if (NumListed++ == 4) { Assets += TEXT(" ..."); break; }
				Assets += TEXT(" ");
				Assets += Asset.ToString();
			}
			UE_LOGF(LogShaderLibrary, Error, "Shader map %ls (%d shaders) was saved to library %ls outside the shader capture of a package save, so no shader library will hold it. Assets:%ls%ls",
				*Code->ResourceHash.ToString(), Code->ShaderHashes.Num(), *LibraryName, *Assets,
				NumReported == MaxReported ? TEXT(". Further occurrences are not reported.") : TEXT(""));
		}
	}

	void CopyToCompactBinaryAndClear(FCbWriter& Writer, bool& bOutHasData, bool& bOutRanOutOfRoom, int64 MaxShaderSize)
	{
		bOutRanOutOfRoom = false;

		TArray<EShaderPlatform, TInlineAllocator<10>> PlatformsToCopy;
		FScopeLock ScopeLock(&ShaderCodeCS);
		for (EShaderPlatform Platform = (EShaderPlatform)0; Platform < (EShaderPlatform)UE_ARRAY_COUNT(EditorShaderCodeStats);
			Platform = (EShaderPlatform)((int)Platform + 1))
		{
			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
			FEditorShaderStableInfo* StableInfo = EditorShaderStableInfo[Platform];
			if ((CodeArchive && CodeArchive->HasDataToCopy()) || (StableInfo && StableInfo->HasDataToCopy()) || !EditorVariantsToSend[Platform].IsEmpty())
			{
				PlatformsToCopy.Add(Platform);
			}
		}

		if (PlatformsToCopy.IsEmpty())
		{
			bOutHasData = false;
			return;
		}
		bOutHasData = true;
		int64 RemainingSize = MaxShaderSize;
		Writer.BeginArray();
		for (EShaderPlatform Platform : PlatformsToCopy)
		{
			if (bOutRanOutOfRoom)
			{
				break;
			}
			Writer.BeginObject();
			{
				Writer << "Platform" << (uint32)Platform;
				FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
				FEditorShaderStableInfo* StableInfo = EditorShaderStableInfo[Platform];

				if ((CodeArchive && CodeArchive->HasDataToCopy()))
				{
					FSerializedShaderArchive TransferArchive;
					TArray64<uint8> TransferCode;
					int64 MaxShaderSizeThisCall = RemainingSize;
					int64 MaxShaderCount = -1;
					if (bWithoutCodeFiles && RemainingSize > 0)
					{
						const TArray<FShaderLibrarySelectedResource>& Selected = EditorSelectedResources[Platform];
						const int64 MaxAnnotation = MaxSelectedAnnotationSize[Platform];
						if (MaxAnnotation > 0)
						{
							// Reserve room before copying code. The actual annotation array is charged below.
							MaxShaderCount = FMath::Min<int64>(Selected.Num(), FMath::Max<int64>(1, RemainingSize / (2 * MaxAnnotation)));
							MaxShaderSizeThisCall = FMath::Max<int64>(1, RemainingSize - MaxShaderCount * MaxAnnotation - 32);
						}
					}
					bool bRanOutOfRoom;
					CodeArchive->CopyToArchiveAndClear(TransferArchive, TransferCode, bRanOutOfRoom, MaxShaderSizeThisCall,
						MaxShaderCount, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
					bOutRanOutOfRoom |= bRanOutOfRoom;
					if (bRanOutOfRoom && TransferCode.IsEmpty() && RemainingSize == MaxShaderSize)
					{
						UE_LOGF(LogShaderLibrary, Error,
							"MaxShaderSize %" INT64_FMT " is too small to read even a single shader. We will ignore it and allow uncapped size, which will possibly cause an overflow in the caller.",
							MaxShaderSize);
						MaxShaderSizeThisCall = -1;
						MaxShaderCount = 1;
						TransferArchive.Empty();
						CodeArchive->CopyToArchiveAndClear(TransferArchive, TransferCode, bRanOutOfRoom,
							MaxShaderSizeThisCall, MaxShaderCount, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
					}
					if (!TransferArchive.IsEmpty())
					{
						RemainingSize -= TransferCode.Num();
						Writer.SetName("EditorShaderCodeArchive");
						CodeArchive->CopyToCompactBinary(Writer, TransferArchive, TransferCode);
						if (bWithoutCodeFiles)
						{
							RemainingSize -= WriteCookResourceAnnotations(Writer, CodeArchive->GetMetadata(),
								TransferArchive, EditorSelectedResources[Platform]);
						}
					}

				}
				if (!EditorVariantsToSend[Platform].IsEmpty())
				{
					// As many as fit, and at least one; the rest goes with a later message.
					TArray<FIoHash>& ToSend = EditorVariantsToSend[Platform];
					int32 NumSent = 0;
					Writer.BeginArray("Variants");
					for (; NumSent < ToSend.Num() && (NumSent == 0 || RemainingSize > 0); ++NumSent)
					{
						FShaderLibraryVariantResource& Variant = EditorVariantResources[Platform].FindChecked(ToSend[NumSent]);
						Writer.BeginObject();
						Writer.SetName("resource");
						WriteCookResourceAnnotation(Writer, Variant.Resource);
						Writer.AddBinary("code", Variant.Code.GetView());
						Writer.EndObject();
						RemainingSize -= Variant.Code.GetSize();
						// The sender keeps the raw hash, which tells it that this form was sent, not the code.
						Variant.Code.Reset();
					}
					Writer.EndArray();
					ToSend.RemoveAt(0, NumSent);
					// A message whose size is limited and that the forms used up carries nothing further, also not of the next
					// platform. Without a limit RemainingSize means nothing.
					const bool bLimitReached = MaxShaderSize > 0 && RemainingSize <= 0;
					bOutRanOutOfRoom |= !ToSend.IsEmpty() || bLimitReached;
				}
				if (!bOutRanOutOfRoom && StableInfo && StableInfo->HasDataToCopy())
				{
					Writer.SetName("EditorShaderStableInfo");
					StableInfo->CopyToCompactBinary(Writer);
				}

				// ChunksSaved is not copied; it is constructed at end of cook after copying from remote workers is complete
				// EditorShaderCodeStats is not copied; it is gathered from the shadercode we send when the coordinator receives it
				// bShaderFormatsThatNeedStableKeys is not copied; it is constructed during BeginCook and is the same on all machines
				// EditorArchivePipelines is not copied; it is constructed during BeginCook and is the same on all machines

			}
			Writer.EndObject();
		}
		Writer.EndArray();
	}

	bool AppendFromCompactBinary(FCbFieldView Field)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		bool bOk = true;
		for (FCbFieldView PlatformField : Field)
		{
			uint32 PlatformInt;
			if (!LoadFromCompactBinary(PlatformField["Platform"], PlatformInt) ||
				PlatformInt >= UE_ARRAY_COUNT(EditorShaderCodeStats))
			{
				bOk = false;
				continue;
			}
			EShaderPlatform Platform = (EShaderPlatform)PlatformInt;

			for (FCbFieldView VariantField : PlatformField["Variants"])
			{
				FShaderLibraryVariantResource Variant;
				const FMemoryView VariantCode = VariantField["code"].AsBinaryView();
				if (!ReadCookResourceAnnotation(VariantField["resource"].AsObjectView(), Variant.Resource)
					|| Variant.Resource.Descriptor.CompressedSize != VariantCode.GetSize())
				{
					bOk = false;
					continue;
				}
				if (!EditorVariantResources[Platform].Contains(Variant.Resource.Descriptor.RawHash))
				{
					Variant.Code = FSharedBuffer::Clone(VariantCode);
					EditorVariantResources[Platform].Add(Variant.Resource.Descriptor.RawHash, MoveTemp(Variant));
				}
			}
			FCbFieldView CodeArchiveField = PlatformField["EditorShaderCodeArchive"];
			if (CodeArchiveField.HasValue())
			{
				FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
				if (CodeArchive)
				{
					FShaderCodeStats& CodeStats = EditorShaderCodeStats[Platform];
					const int32 FirstNewShaderIndex = CodeArchive->GetMetadata().ShaderEntries.Num();
					TMap<FShaderHash, FMemoryView> ExistingShaderCode;
					const bool bCodeOk = CodeArchive->AppendFromCompactBinary(CodeArchiveField,
						ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook, &CodeStats, bWithoutCodeFiles ? &ExistingShaderCode : nullptr);
					bOk = bCodeOk && bOk;
					if (bCodeOk && bWithoutCodeFiles)
					{
						bOk = AdoptCookResourceAnnotations(PlatformField["SelectedResources"], FirstNewShaderIndex,
							CodeArchive->GetMetadata(), EditorSelectedResources[Platform], ExistingShaderCode, EditorVariantResources[Platform]) && bOk;
					}
				}
				else
				{
					UE_LOGF(LogShaderLibrary, Error,
						"ShaderMapLibrary transfer received from a remote machine includes data for Platform %d, but the ShaderMapLibrary has not been initialized for that platform in the local process. "
						"The information will be ignored.", (int32)Platform);
					bOk = false;
				}
			}

			FCbFieldView StableArchiveField = PlatformField["EditorShaderStableInfo"];
			if (StableArchiveField.HasValue())
			{
				FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[Platform];
				if (StableArchive)
				{
					bOk = StableArchive->AppendFromCompactBinary(StableArchiveField) && bOk;
				}
			}
		}
		return bOk;
	}

	void AddShaderStableKeyValue(EShaderPlatform InShaderPlatform, FStableShaderKeyAndValue& StableKeyValue)
	{
		FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[InShaderPlatform];
		if (!StableArchive)
		{
			return;
		}

		FScopeLock ScopeLock(&ShaderCodeCS);

		StableKeyValue.ComputeKeyHash();
		StableArchive->AddShader(StableKeyValue, FEditorShaderStableInfo::EMergeRule::OverwriteUnmodifiedWarnModified);
	}

	bool FinishPopulateShaderCodeFromMetadata(const ITargetPlatform* TargetPlatform, const FString& LibraryName, const FString& StableInfoDir,
		const TArray<FName>& ShaderFormats, TArray<FShaderLibraryPublishedInput>&& PublishedInputs)
	{
		check(bWithoutCodeFiles);
		for (FName ShaderFormatName : ShaderFormats)
		{
			const EShaderPlatform Platform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);
			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
			if (CodeArchive)
			{
				FShaderLibraryPublishedInput* Published = PublishedInputs.FindByPredicate(
					[CodeArchive](const FShaderLibraryPublishedInput& Input)
					{
						return Input.FormatName == CodeArchive->GetFormatAndPlatformName();
					});
				if (!Published || CodeArchive->GetLibraryName() != LibraryName ||
					Published->Reusable.SelectedResources.Num() != Published->Reusable.Metadata.GetNumShaders())
				{
					return false; // Missing or incompatible published input is not an empty library.
				}
				// Other formats keep the platform hash array empty, which means every row is unknown.
				const bool bCapturesPlatformHash = CapturesPlatformHash(ShaderFormatName);
				if (!EffectiveMetadata[Platform])
				{
					TUniquePtr<FShaderLibraryEffectiveState> Effective = MakeUnique<FShaderLibraryEffectiveState>();
					Effective->Reusable.Metadata = CodeArchive->GetMetadata();
					const TArray<FShaderLibrarySelectedResource>& CurrentSelected = EditorSelectedResources[Platform];
					if (CurrentSelected.Num() != Effective->Reusable.Metadata.GetNumShaders())
					{
						return false;
					}
					Effective->Reusable.SelectedResources.Reserve(CurrentSelected.Num() + Published->Reusable.SelectedResources.Num());
					if (bCapturesPlatformHash)
					{
						Effective->Reusable.PlatformHashes.Reserve(CurrentSelected.Num() + Published->Reusable.SelectedResources.Num());
					}
					for (const FShaderLibrarySelectedResource& Selection : CurrentSelected)
					{
						const uint32 HeaderSize = Selection.StoredHeader.GetSize();
						if (HeaderSize == 0 || (Effective->ResourceHeaderSize && Effective->ResourceHeaderSize != HeaderSize))
						{
							return false;
						}
						Effective->ResourceHeaderSize = HeaderSize;
						Effective->Reusable.SelectedResources.Add(Selection.Descriptor);
						if (bCapturesPlatformHash)
						{
							Effective->Reusable.PlatformHashes.Add(Selection.PlatformHash);
						}
					}
					EffectiveMetadata[Platform] = MoveTemp(Effective);
				}
				FShaderLibraryEffectiveState& Effective = *EffectiveMetadata[Platform];
				if (Published->ResourceHeaderSize)
				{
					if (Effective.ResourceHeaderSize && Effective.ResourceHeaderSize != Published->ResourceHeaderSize)
					{
						return false;
					}
					Effective.ResourceHeaderSize = Published->ResourceHeaderSize;
				}
				Effective.Reusable.SelectedResources.Reserve(Effective.Reusable.SelectedResources.Num() + Published->Reusable.SelectedResources.Num());
				if (bCapturesPlatformHash)
				{
					Effective.Reusable.PlatformHashes.Reserve(Effective.Reusable.PlatformHashes.Num() + Published->Reusable.SelectedResources.Num());
				}
				TArray<TPair<int32, int32>> Installed;
				for (int32 MapIndex = 0; MapIndex < Published->Reusable.Metadata.GetNumShaderMaps(); ++MapIndex)
				{
					// Previous publications may retain maps whose last owner was replaced during cooking.
					if (!Published->Reusable.Metadata.GetShaderMapAssetAssociations().FindShaderMap(
						Published->Reusable.Metadata.ShaderMapHashes[MapIndex]))
					{
						continue;
					}
					MergePreviousShaderMapMetadata(Effective.Reusable.Metadata, Published->Reusable.Metadata,
						MapIndex, ShaderCodeArchive::ECookShaderLibrarySource::PreviousIncremental, Installed,
						&EditorShaderCodeStats[Platform]);
					for (const TPair<int32, int32>& Pair : Installed)
					{
						check(Effective.Reusable.SelectedResources.Num() == Pair.Value);
						Effective.Reusable.SelectedResources.Add(Published->Reusable.SelectedResources[Pair.Key]);
						if (bCapturesPlatformHash)
						{
							Effective.Reusable.PlatformHashes.Add(Published->Reusable.GetPlatformHash(Pair.Key));
						}
					}
				}
				Effective.RetainedStagesByTarget.FindOrAdd(TargetPlatform) = MoveTemp(Published->StageViews);
			}
			FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[Platform];
			if (StableArchive)
			{
				StableArchive->FinishPopulate(StableInfoDir);
			}
		}
		return true;
	}

	bool PopulateFromDescriptions(const ITargetPlatform* TargetPlatform, const FString& LibraryName, FName FormatName,
		const FString& StableInfoDir, uint32 PublishedResourceHeaderSize, TConstArrayView<FShaderLibraryDescribedPackage> Packages,
		TArray<FShaderLibraryStageMetadata>&& PublishedStages, FString& OutError)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::PopulateFromDescriptions);
		FScopeLock Lock(&ShaderCodeCS);
		check(bWithoutCodeFiles);
		int32 Platform = 0;
		for (; Platform < EShaderPlatform::SP_NumPlatforms; ++Platform)
		{
			const FEditorShaderCodeArchive* Archive = EditorShaderCodeArchive[Platform];
			if (Archive && Archive->GetLibraryName() == LibraryName && Archive->GetFormatAndPlatformName() == FormatName)
			{
				break;
			}
		}
		if (Platform == EShaderPlatform::SP_NumPlatforms)
		{
			OutError = FString::Printf(TEXT("Shader library %s/%s is not open"), *LibraryName, *FormatName.ToString());
			return false;
		}
		TUniquePtr<FShaderLibraryEffectiveState> Effective = MakeUnique<FShaderLibraryEffectiveState>();
		Effective->ResourceHeaderSize = PublishedResourceHeaderSize;
		for (const FShaderLibrarySelectedResource& Selection : EditorSelectedResources[Platform])
		{
			const uint32 HeaderSize = Selection.StoredHeader.GetSize();
			if (HeaderSize == 0 || (Effective->ResourceHeaderSize && Effective->ResourceHeaderSize != HeaderSize))
			{
				OutError = FString::Printf(TEXT("Shader library %s/%s holds stored shaders with different header sizes"), *LibraryName, *FormatName.ToString());
				return false;
			}
			Effective->ResourceHeaderSize = HeaderSize;
		}
		TArray<const FShaderLibraryCaptureOutput*> Descriptions;
		TMap<FName, const FShaderLibraryDescribedPackage*> PackagesByName;
		Descriptions.Reserve(Packages.Num());
		PackagesByName.Reserve(Packages.Num());
		for (const FShaderLibraryDescribedPackage& Package : Packages)
		{
			checkf(Package.Description, TEXT("A described package has a shader description"));
			Descriptions.Add(Package.Description);
			PackagesByName.Add(Package.Description->PackageName, &Package);
		}
		TMap<FShaderHash, FShaderLibraryCombinedShader> CombinedShaders;
		CombinedShaders.Reserve(EditorSelectedResources[Platform].Num());
		CombineShaderLibraryDescriptions(Descriptions, FormatName, CombinedShaders);
		FShaderLibraryMetadataState& State = Effective->Reusable;
		if (!AddDescribedShaderMaps(Descriptions, FormatName, CombinedShaders, State, OutError))
		{
			return false;
		}
		if (!State.PlatformHashes.ContainsByPredicate([](const FShaderLibraryPlatformHash& Hash) { return Hash.IsKnown(); }))
		{
			State.PlatformHashes.Empty();
		}
		for (TPair<FName, FShaderMapAssetAssociations::FAssociatedAssetData>& Asset : State.Metadata.GetShaderMapAssetAssociations().ViewAssets())
		{
			const FShaderLibraryDescribedPackage* Package = PackagesByName.FindChecked(Asset.Key);
			Asset.Value.bReferencedByOplog = Package->ReferenceType != UE::Cook::EPackageReferenceType::Unreferenced;
			Asset.Value.bReferencedByStaging = Package->ReferenceType == UE::Cook::EPackageReferenceType::Stage;
		}
		// The stats of this library are those of the described state, not of what was added to it: one entry per type of each shader.
		FShaderCodeStats& Stats = EditorShaderCodeStats[Platform];
		Stats = CodeStatsAtLibraryOpen[Platform];
		Stats.NumShaderMaps += State.Metadata.GetNumShaderMaps();
		for (int32 ShaderIndex = 0; ShaderIndex < State.Metadata.GetNumShaders(); ++ShaderIndex)
		{
			for (uint64 ShaderTypeHash : State.Metadata.ShaderTypes[ShaderIndex].Data)
			{
				Stats.AddEntry(ShaderTypeHash, State.Metadata.ShaderEntries[ShaderIndex].Size);
			}
		}
		if (EffectiveMetadata[Platform])
		{
			Effective->RetainedStagesByTarget = MoveTemp(EffectiveMetadata[Platform]->RetainedStagesByTarget);
		}
		Effective->RetainedStagesByTarget.FindOrAdd(TargetPlatform) = MoveTemp(PublishedStages);
		EffectiveMetadata[Platform] = MoveTemp(Effective);
		PreparedOutput[Platform].Reset();
		if (FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[Platform])
		{
			StableArchive->FinishPopulate(StableInfoDir);
		}
		return true;
	}

	bool FinishPopulateShaderCode(const FString& ShaderCodeDir, const FString& MetaOutputDir, const TArray<FName>& ShaderFormats,
		bool bInitializeReferenceTracking)
	{
		bool bSuccess = true;
		for (FName ShaderFormatName : ShaderFormats)
		{
			EShaderPlatform SPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);

			FShaderCodeStats& CodeStats = EditorShaderCodeStats[SPlatform];

			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[SPlatform];
			if (CodeArchive)
			{
				if (!CodeArchive->FinishPopulate(ShaderCodeDir,
					ShaderCodeArchive::ECookShaderLibrarySource::PreviousIncremental, &CodeStats))
				{
					bSuccess = false;
				}
				if (bInitializeReferenceTracking)
				{
					CodeArchive->InitializeReferenceTracking();
				}
			}

			FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[SPlatform];
			if (StableArchive)
			{
				StableArchive->FinishPopulate(MetaOutputDir);
			}
		}
		return bSuccess;
	}

	void UpdateOplogPackages(UE::Cook::Artifact::FUpdateOplogPackagesContext& Context, const TArray<FName>& ShaderFormats)
	{
		checkf(!bWithoutCodeFiles, TEXT("The state built from shader descriptions takes the references from the packages it is given"));
		for (FName ShaderFormatName : ShaderFormats)
		{
			EShaderPlatform SPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);

			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[SPlatform];
			if (CodeArchive)
			{
				CodeArchive->UpdateOplogPackages(Context);
			}
		}
	}

	void PruneShaderLibrary(const TArray<FName>& ShaderFormats)
	{
		checkf(!bWithoutCodeFiles, TEXT("The state built from shader descriptions holds only what the cook references: there is nothing to prune"));
		for (FName ShaderFormatName : ShaderFormats)
		{
			EShaderPlatform SPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);

			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[SPlatform];
			if (CodeArchive)
			{
				CodeArchive->Prune();
			}
		}
	}

	FShaderLibraryStageMetadata MakeZenStage(const FString& Name, FName FormatName,
		int32 ChunkId, FShaderLibraryMetadataState&& State)
	{
		FShaderLibraryStageMetadata Stage;
		Stage.Name = FPaths::GetCleanFilename(GetCodeArchiveFilename(TEXT(""), Name, FormatName,
			ShaderCodeArchive::ESaveToDiskTarget::Staging));
		Stage.FormatName = FormatName;
		Stage.ChunkId = ChunkId;
		Stage.State = MoveTemp(State);
		return Stage;
	}

	void ReplaceZenStage(FShaderLibraryEffectiveState& Effective, const ITargetPlatform* TargetPlatform, FShaderLibraryStageMetadata&& Stage)
	{
		TArray<FShaderLibraryStageMetadata>& RetainedStages = Effective.RetainedStagesByTarget.FindOrAdd(TargetPlatform);
		const int32 ExistingIndex = RetainedStages.IndexOfByPredicate(
			[&](const FShaderLibraryStageMetadata& Existing) { return Existing.Name == Stage.Name; });
		if (ExistingIndex == INDEX_NONE)
		{
			RetainedStages.Add(MoveTemp(Stage));
		}
		else
		{
			RetainedStages[ExistingIndex] = MoveTemp(Stage);
		}
	}

	/** Every stored form of a shader that this cook holds, by raw hash: the archive's and the further ones. */
	void AddStoredResources(EShaderPlatform Platform, TMap<FIoHash, FCompositeBuffer>& OutResources)
	{
		const FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
		const TArray<FShaderLibrarySelectedResource>& Current = EditorSelectedResources[Platform];
		OutResources.Reserve(Current.Num() + EditorVariantResources[Platform].Num());
		for (int32 Index = 0; Index < Current.Num(); ++Index)
		{
			FSharedBuffer Code = CodeArchive->GetShaderCode(Index);
			if (Code && Current[Index].StoredHeader)
			{
				check(Code.GetSize() == Current[Index].Descriptor.CompressedSize);
				OutResources.FindOrAdd(Current[Index].Descriptor.RawHash) = FCompositeBuffer(Current[Index].StoredHeader, MoveTemp(Code));
			}
		}
		for (const TPair<FIoHash, FShaderLibraryVariantResource>& Variant : EditorVariantResources[Platform])
		{
			// A cook worker that sent a form on keeps its hash only.
			if (Variant.Value.Code)
			{
				OutResources.FindOrAdd(Variant.Key) = FCompositeBuffer(Variant.Value.Resource.StoredHeader, Variant.Value.Code);
			}
		}
	}

	bool GetStoredResources(const FString& LibraryName, FName FormatName, TMap<FIoHash, FCompositeBuffer>& OutResources)
	{
		FScopeLock Lock(&ShaderCodeCS);
		check(bWithoutCodeFiles);
		OutResources.Reset();
		for (int32 Platform = 0; Platform < EShaderPlatform::SP_NumPlatforms; ++Platform)
		{
			const FEditorShaderCodeArchive* Archive = EditorShaderCodeArchive[Platform];
			if (Archive && Archive->GetLibraryName() == LibraryName && Archive->GetFormatAndPlatformName() == FormatName)
			{
				AddStoredResources(EShaderPlatform(Platform), OutResources);
				return true;
			}
		}
		return false;
	}

	void PrepareZenOutput(EShaderPlatform Platform, const ITargetPlatform* TargetPlatform)
	{
		FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[Platform];
		FShaderLibraryEffectiveState& Effective = *EffectiveMetadata[Platform];
		TUniquePtr<FShaderLibraryPreparedOutput> Output = MakeUnique<FShaderLibraryPreparedOutput>();
		Output->LibraryName = CodeArchive->GetLibraryName();
		Output->FormatName = CodeArchive->GetFormatAndPlatformName();
		// FShaderCodeResource's persisted header is two int32 values, an 8-bit
		// frequency, pipeline-usage byte and a pad uint16, even for valid empty output.
		Output->ResourceHeaderSize = Effective.ResourceHeaderSize ? Effective.ResourceHeaderSize : 12;
		// As with file output, do not publish maps that lost their last asset association.
		// Already-pruned libraries retain the direct-copy path.
		if (Effective.Reusable.Metadata.GetShaderMapAssetAssociations().ViewShaderMaps().Num()
			< Effective.Reusable.Metadata.GetNumShaderMaps())
		{
			Output->Reusable = FilterShaderLibraryMetadata(Effective.Reusable,
				[](FName, const FShaderMapAssetAssociations::FAssociatedAssetData&) { return true; });
		}
		else
		{
			Output->Reusable = Effective.Reusable;
		}
		SortAndFinalizeShaderLibraryMetadata(Output->Reusable, ShaderCodeArchive::ESaveToDiskSortOrder::ShaderHash);
		Output->StageViews = Effective.RetainedStagesByTarget.FindRef(TargetPlatform);
		if (Output->LibraryName == TEXT("Global"))
		{
			Output->CurrentGlobalMaps.Append(CodeArchive->GetMetadata().ShaderMapHashes);
		}
		AddStoredResources(Platform, Output->ReadyResources);
		PreparedOutput[Platform] = MoveTemp(Output);
	}

	bool PreparePublication(const ITargetPlatform* TargetPlatform, const FString& LibraryName,
		FName FormatName, FShaderLibraryPreparedOutput& Out)
	{
		FScopeLock Lock(&ShaderCodeCS);
		check(bWithoutCodeFiles);
		for (int32 Platform = 0; Platform < EShaderPlatform::SP_NumPlatforms; ++Platform)
		{
			const FEditorShaderCodeArchive* Archive = EditorShaderCodeArchive[Platform];
			if (Archive && Archive->GetLibraryName() == LibraryName && Archive->GetFormatAndPlatformName() == FormatName)
			{
				PrepareZenOutput(EShaderPlatform(Platform), TargetPlatform);
				Out = MoveTemp(*PreparedOutput[Platform]);
				PreparedOutput[Platform].Reset();
				return true;
			}
		}
		return false;
	}

	bool TakePreparedZenOutput(const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& Out)
	{
		FScopeLock Lock(&ShaderCodeCS);
		for (int32 Platform = 0; Platform < EShaderPlatform::SP_NumPlatforms; ++Platform)
		{
			TUniquePtr<FShaderLibraryPreparedOutput>& Prepared = PreparedOutput[Platform];
			if (Prepared && Prepared->LibraryName == LibraryName && Prepared->FormatName == FormatName)
			{
				Out = MoveTemp(*Prepared);
				Prepared.Reset();
				return true;
			}
		}
		return false;
	}

	bool SaveShaderCode(const ITargetPlatform* TargetPlatform, const FString& ShaderCodeDir, const FString& MetaOutputDir, const TArray<FName>& ShaderFormats,
		TArray<FString>& OutSCLCSVPath, ESaveToDiskSortOrder SortOrder,
		TArray<FShaderLibraryPublicationSource>* PublicationSources = nullptr)
	{
		using namespace UE::ShaderLibrary::Private;
		bool bAllOk = ShaderFormats.Num() > 0;
		check(!PublicationSources || bWithoutCodeFiles);
		if (PublicationSources) { PublicationSources->Reserve(PublicationSources->Num() + ShaderFormats.Num()); }

		FScopeLock ScopeLock(&ShaderCodeCS);

		for (const FName ShaderFormatName : ShaderFormats)
		{
			EShaderPlatform SPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);

			FEditorShaderCodeArchive* CodeArchive = EditorShaderCodeArchive[SPlatform];
			if (CodeArchive)
			{
				if (bWithoutCodeFiles)
				{
					FShaderLibraryEffectiveState* Effective = EffectiveMetadata[SPlatform].Get();
					if (!Effective)
					{
						bAllOk = false;
					}
					else
					{
						FShaderLibraryMetadataState& State = Effective->Reusable;
						bool bHasUnchunkedStage = false;
						if (ChunksSaved[SPlatform].IsEmpty())
						{
							FShaderLibraryMetadataState Staging = FilterShaderLibraryMetadata(State,
								[](FName, const FShaderMapAssetAssociations::FAssociatedAssetData& Asset)
								{
									return Asset.bReferencedByStaging;
								});
							if (Staging.Metadata.GetNumShaders() > 0)
							{
								bHasUnchunkedStage = true;
								SortAndFinalizeShaderLibraryMetadata(Staging, SortOrder);
								const bool bSidecars = SaveShaderLibraryMetadataSidecars(Staging,
									CodeArchive->GetLibraryName(), CodeArchive->GetFormatAndPlatformName(),
									ShaderCodeDir, MetaOutputDir, ESaveToDiskTarget::Staging);
								bAllOk = bSidecars && bAllOk;
								if (bSidecars)
								{
									ReplaceZenStage(*Effective, TargetPlatform, MakeZenStage(CodeArchive->GetLibraryName(),
										CodeArchive->GetFormatAndPlatformName(), INDEX_NONE, MoveTemp(Staging)));
								}
							}
						}
						if (!bHasUnchunkedStage)
						{
							// The current staging selection supersedes the retained full-library view.
							// Numbered views are replaced by chunk generation, independently per target.
							const bool bDeletedSidecars = TryDeleteShaderLibraryStageSidecars(CodeArchive->GetLibraryName(), INDEX_NONE,
								CodeArchive->GetFormatAndPlatformName(), ShaderCodeDir, MetaOutputDir);
							bAllOk = bDeletedSidecars && bAllOk;
							if (bDeletedSidecars)
							{
								if (TArray<FShaderLibraryStageMetadata>* Stages = Effective->RetainedStagesByTarget.Find(TargetPlatform))
								{
									Stages->RemoveAll([](const FShaderLibraryStageMetadata& Stage) { return Stage.ChunkId == INDEX_NONE; });
								}
							}
						}
						FShaderLibraryMetadataState CookOnly = FilterShaderLibraryMetadata(State,
							[](FName, const FShaderMapAssetAssociations::FAssociatedAssetData& Asset)
							{
								return Asset.bReferencedByOplog && !Asset.bReferencedByStaging;
							});
						if (CookOnly.Metadata.GetNumShaders() > 0)
						{
							// Sidecars consume types and associations, not shader offsets or preload ranges.
							SortShaderLibraryMetadata(CookOnly, ESaveToDiskSortOrder::ShaderHash);
							bAllOk = SaveShaderLibraryMetadataSidecars(CookOnly,
								CodeArchive->GetLibraryName(), CodeArchive->GetFormatAndPlatformName(),
								ShaderCodeDir, MetaOutputDir, ESaveToDiskTarget::CookCache) && bAllOk;
						}
						if (PublicationSources)
						{
							FShaderLibraryPublicationSource& Source = PublicationSources->AddDefaulted_GetRef();
							Source.LibraryName = CodeArchive->GetLibraryName();
							Source.FormatName = CodeArchive->GetFormatAndPlatformName();
							Source.ResourceHeaderSize = Effective->ResourceHeaderSize ? Effective->ResourceHeaderSize : 12;
							Source.Reusable = &Effective->Reusable;
							if (const auto* Stages = Effective->RetainedStagesByTarget.Find(TargetPlatform))
							{
								Source.StageViews = *Stages;
							}
							if (Source.LibraryName == TEXT("Global"))
							{
								Source.CurrentGlobalMaps = CodeArchive->GetMetadata().ShaderMapHashes;
							}
						}
						else
						{
							PrepareZenOutput(SPlatform, TargetPlatform);
						}
					}
				}
				else
				{
					// If we saved the shader code while generating the chunk, do not save a single consolidated library as it should not be used and
					// will only bloat the build.
					// Still save the full asset info for debugging
					if (ChunksSaved[SPlatform].Num() == 0)
					{
						TUniquePtr<FEditorShaderCodeArchive> ReferencedAssetsArchive(CodeArchive->CreateArchiveFromAssetsReferencedByStaging());
						if (!ReferencedAssetsArchive->IsEmpty())
						{
							// always save shaders in our format even if the platform will use native one. This is needed for iterative cooks (Launch On et al)
							// to reload previously cooked shaders
							bool bOk = ReferencedAssetsArchive->SaveToDisk(ShaderCodeDir, MetaOutputDir,
								ESaveToDiskTarget::Staging, SortOrder);

							bool bShouldWriteInNativeFormat = bOk && bNativeFormat && ReferencedAssetsArchive->SupportsShaderArchives();
							if (bShouldWriteInNativeFormat)
							{
								bOk = ReferencedAssetsArchive->PackageNativeShaderLibrary(ShaderCodeDir) && bOk;
							}

							if (bOk)
							{
								ReferencedAssetsArchive->DumpStatsAndDebugInfo();
							}
							bAllOk = bAllOk && bOk;
						}
					}
					// save UnreferencedAssets for IncrementalCook
					TUniquePtr<FEditorShaderCodeArchive> UnreferencedAssetsArchive(CodeArchive->CreateArchiveFromAssetsOnlyReferencedByOplog());
					if (!UnreferencedAssetsArchive->IsEmpty())
					{
						bAllOk = UnreferencedAssetsArchive->SaveToDisk(ShaderCodeDir, MetaOutputDir,
							ESaveToDiskTarget::CookCache, ESaveToDiskSortOrder::ShaderHash) && bAllOk;
					}
				}
			}
			FEditorShaderStableInfo* StableArchive = EditorShaderStableInfo[SPlatform];
			if (StableArchive)
			{
				// Stable shader info is not saved per-chunk (it is not needed at runtime), so save it always
				FString SCLCSVPath;
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::SaveStableInfo);
					bAllOk = StableArchive->SaveToDisk(MetaOutputDir, SCLCSVPath) && bAllOk;
				}

				// Only add output files if they were actually written to disk (if there were no shaders in the library it is not a failure).
				if (!SCLCSVPath.IsEmpty())
				{
					OutSCLCSVPath.Add(SCLCSVPath);
				}
			}
		}

		return bAllOk;
	}

	bool SaveShaderCodeChunk(const ITargetPlatform* TargetPlatform, int32 ChunkId, const TSet<FName>& InPackagesInChunk, const TArray<FName>& ShaderFormats,
		const FString& SandboxDestinationPath, const FString& SandboxMetadataPath,
		ShaderCodeArchive::ESaveToDiskSortOrder SortOrder, TArray<FString>& OutChunkFilenames)
	{
		using namespace UE::ShaderLibrary::Private;

		bool bOk = ShaderFormats.Num() > 0;

		FScopeLock ScopeLock(&ShaderCodeCS);

		for (const FName ShaderFormatName : ShaderFormats)
		{
			EShaderPlatform SPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormatName);

			// we may get duplicate calls for the same Chunk Id because the cooker sometimes calls asset registry SaveManifests twice.
			if (ChunksSaved[SPlatform].Contains(ChunkId))
			{
				continue;
			}

			FEditorShaderCodeArchive* OrginalCodeArchive = EditorShaderCodeArchive[SPlatform];
			if (!OrginalCodeArchive)
			{
				bOk = false;
				break;
			}

			if (bWithoutCodeFiles)
			{
				// Chunk generation only transfers the projected byte count for size accounting.
				// The complete reusable/library output is prepared once by the final save.
				PreparedOutput[SPlatform].Reset();
				FShaderLibraryEffectiveState* Effective = EffectiveMetadata[SPlatform].Get();
				if (!Effective)
				{
					bOk = false;
					break;
				}
				FShaderLibraryMetadataState Staging = FilterShaderLibraryMetadata(Effective->Reusable,
					[&InPackagesInChunk](FName AssetName, const FShaderMapAssetAssociations::FAssociatedAssetData&)
					{
						return InPackagesInChunk.Contains(AssetName);
					});
				if (Staging.Metadata.GetNumShaders() > 0)
				{
					SortAndFinalizeShaderLibraryMetadata(Staging, SortOrder);
					const FString StageLibraryName = GetShaderLibraryNameForChunk(
						OrginalCodeArchive->GetLibraryName(), ChunkId);
					if (!SaveShaderLibraryMetadataSidecars(Staging, StageLibraryName,
						OrginalCodeArchive->GetFormatAndPlatformName(), SandboxDestinationPath,
						SandboxMetadataPath, ESaveToDiskTarget::Staging, &OutChunkFilenames))
					{
						bOk = false;
						break;
					}
					FShaderLibraryStageMetadata NewStage = MakeZenStage(StageLibraryName,
						OrginalCodeArchive->GetFormatAndPlatformName(), ChunkId, MoveTemp(Staging));
					NewStage.Packages = InPackagesInChunk;
					TUniquePtr<FShaderLibraryPreparedOutput> ChunkOutput = MakeUnique<FShaderLibraryPreparedOutput>();
					ChunkOutput->LibraryName = OrginalCodeArchive->GetLibraryName();
					ChunkOutput->FormatName = OrginalCodeArchive->GetFormatAndPlatformName();
					ChunkOutput->GeneratedChunkId = ChunkId;
					ChunkOutput->GeneratedChunkBytes = GetProjectedShaderStageBytes(NewStage.State.Metadata);
					PreparedOutput[SPlatform] = MoveTemp(ChunkOutput);
					ReplaceZenStage(*Effective, TargetPlatform, MoveTemp(NewStage));
					ChunksSaved[SPlatform].Add(ChunkId);
				}
				continue;
			}

			TUniquePtr<FEditorShaderCodeArchive> PerChunkArchive = OrginalCodeArchive->CreateChunk(ChunkId, InPackagesInChunk);
			if (!PerChunkArchive)
			{
				bOk = false;
				break;
			}

			// skip saving if no shaders are actually stored
			if (!PerChunkArchive->IsEmpty())
			{

				// always save shaders in our format even if the platform will use native one. This is needed for iterative cooks (Launch On et al)
				// to reload previously cooked shaders
				bOk = PerChunkArchive->SaveToDisk(SandboxDestinationPath, SandboxMetadataPath,
					ESaveToDiskTarget::Staging, SortOrder, &OutChunkFilenames) && bOk;

				bool bShouldWriteInNativeFormat = bOk && bNativeFormat && PerChunkArchive->SupportsShaderArchives();
				if (bShouldWriteInNativeFormat)
				{
					bOk = PerChunkArchive->PackageNativeShaderLibrary(SandboxDestinationPath, &OutChunkFilenames) && bOk;
				}

				if (bOk)
				{
					PerChunkArchive->DumpStatsAndDebugInfo();
					ChunksSaved[SPlatform].Add(ChunkId);
				}
			}
		}

		return bOk;
	}

	void DeleteShaderCodeChunks(const ITargetPlatform* TargetPlatform, const FString& SandboxDestinationPath, const FString& SandboxMetadataPath)
	{
		if (bWithoutCodeFiles)
		{
			// The selected cook's named views are the deletion authority. Never scan
			// stale ordinary shader-body archives in this mode.
			for (int32 Platform = 0; Platform < EShaderPlatform::SP_NumPlatforms; ++Platform)
			{
				ChunksSaved[Platform].Empty();
				PreparedOutput[Platform].Reset();
				TUniquePtr<FShaderLibraryEffectiveState>& Effective = EffectiveMetadata[Platform];
				if (!Effective || !EditorShaderCodeArchive[Platform]) { continue; }
				TArray<FShaderLibraryStageMetadata>* RetainedStages = Effective->RetainedStagesByTarget.Find(TargetPlatform);
				if (!RetainedStages) { continue; }
				for (int32 Index = RetainedStages->Num() - 1; Index >= 0; --Index)
				{
					const FShaderLibraryStageMetadata& Stage = (*RetainedStages)[Index];
					if (Stage.ChunkId == INDEX_NONE) { continue; }
					if (TryDeleteShaderLibraryStageSidecars(EditorShaderCodeArchive[Platform]->GetLibraryName(), Stage.ChunkId, Stage.FormatName,
						SandboxDestinationPath, SandboxMetadataPath))
					{
						RetainedStages->RemoveAt(Index);
					}
				}
			}
			return;
		}
		TArray<FString> ExistingFiles;
		ShaderFindFiles(ExistingFiles, *SandboxDestinationPath, nullptr);
		for (FString& FileName : ExistingFiles)
		{
			FileName = FPaths::Combine(SandboxDestinationPath, FileName);
		}
		if (SandboxMetadataPath.Len() > 0)
		{
			FString MetadataShaderPath = SandboxMetadataPath / TEXT("../ShaderLibrarySource");
			TArray<FString> ExistingFilesMetadata;
			ShaderFindFiles(ExistingFilesMetadata, *MetadataShaderPath, nullptr);
			for (FString& FileName : ExistingFilesMetadata)
			{
				FileName = FPaths::Combine(MetadataShaderPath, FileName);
			}
			ExistingFiles.Append(ExistingFilesMetadata);
		}
		if (ExistingFiles.IsEmpty())
		{
			return;
		}

		FRegexPattern ShaderFileForChunkPattern(ShaderFileForChunkPatternStr);
		for (FString& ExistingFileName : ExistingFiles)
		{
			// Delete all the per-chunk files, we haven't written any of those yet in this cook, but do not
			// delete .ushaderbytecode files for other libraries such as the GlobalShaderLibrary which is
			// written at beginning of cook.
			FString LeafName(FPathViews::GetPathLeaf(ExistingFileName));
			FRegexMatcher ChunkFileMatcher(ShaderFileForChunkPattern, LeafName);
			if (ChunkFileMatcher.FindNext())
			{
				ShaderDeleteFile(*ExistingFileName, true /* RequireExists */, false /* EvenReadOnly */, true /* Quiet */);
			}
		}
	}

	/**
	 * Returns true if the specified shader type is referenced by any asset for staging,
	 * and optionally reports referencers.
	 */
	bool IsShaderTypeReferencedByStaging(int32 PlatformId, uint64 InShaderTypeHash,
		TArray<FName>* OutAssetNames = nullptr, int32 MaxNumAssetNames = 1)
	{
		bool bOutIsReferencedByStaging = false;
		if (OutAssetNames)
		{
			OutAssetNames->Empty();
		}
		auto VisitAsset = [&bOutIsReferencedByStaging, OutAssetNames, MaxNumAssetNames]
			(FName AssetName, const FShaderMapAssetAssociations::FAssociatedAssetData& AssetData) -> bool
		{
			if (AssetData.bReferencedByStaging)
			{
				bOutIsReferencedByStaging = true;
				if (OutAssetNames)
				{
					OutAssetNames->Add(AssetName);
					return MaxNumAssetNames < 1 || OutAssetNames->Num() < MaxNumAssetNames;
				}
				return false;
			}
			return true;
		};
		if (bWithoutCodeFiles)
		{
			if (const TUniquePtr<FShaderLibraryEffectiveState>& Effective = EffectiveMetadata[PlatformId])
			{
				ForEachAssetReferencingShaderTypeMetadata(Effective->Reusable.Metadata, InShaderTypeHash, VisitAsset);
			}
		}
		else if (FEditorShaderCodeArchive* ShaderArchive = EditorShaderCodeArchive[PlatformId])
		{
			ShaderArchive->ForEachAssetReferencingShaderType(InShaderTypeHash, VisitAsset);
		}
		return bOutIsReferencedByStaging;
	};

	void DumpShaderTypeStats(const FString& DebugInfoDir, const FString& MetaDataDir,
		TFunctionRef<void(FName AssetName, bool& bImplemented, bool& bOutReferenced, bool& bOutRecooked)> GetCookStatus)
	{
		for (int32 PlatformId = 0; PlatformId < EShaderPlatform::SP_NumPlatforms; ++PlatformId)
		{
			const FShaderCodeStats& PlatformCodeStats = EditorShaderCodeStats[PlatformId];
			if (PlatformCodeStats.NumShaderMaps > 0)
			{
				const FName PlatformFName = FGenericDataDrivenShaderPlatformInfo::GetName((EShaderPlatform)PlatformId);
				FString PlatformName = PlatformFName.ToString();
				FString Filename = FPaths::Combine(*DebugInfoDir, *PlatformName, TEXT("ShaderTypeStats.csv"));
				TMap<const FShaderType*, FShaderCodeStats::FPerTypeStats> CountersByTypeName;
				for (const TPair<uint64, FShaderCodeStats::FPerTypeStats>& Pair : PlatformCodeStats.ShaderTypeStats)
				{
					if (const FShaderType* ShaderType = FindShaderTypeByName(FHashedName(Pair.Key)))
					{
						CountersByTypeName.Add(ShaderType, Pair.Value);
					}
					else
					{
						// This error needs to be suppressed for data used by ShaderMaps or Shaders
						// that are not referenced by any assets that have bReferencedByStaging.
						TArray<FName> AssetNames;
						bool bReferencedbyStaging = IsShaderTypeReferencedByStaging(PlatformId, Pair.Key,
							&AssetNames, 1 /* MaxNumAssetNames */);
						if (bReferencedbyStaging)
						{
							FString CookStatus = TEXT("It is unknown whether this asset was incrementally skipped in the current cook.");
							if (!AssetNames.IsEmpty())
							{
								bool bImplemented = false;
								bool bReferenced = false;
								bool bRecooked = false;
								GetCookStatus(AssetNames[0], bImplemented, bReferenced, bRecooked);
								if (bImplemented)
								{
									if (!bReferenced)
									{
										CookStatus = TEXT("This asset was not referenced in the current cook; ")
											TEXT("there is a Cooker bug that reported it to the ShaderCodeLibrary as referenced by staging.");
									}
									else if (bRecooked)
									{
										CookStatus = TEXT("This asset was referenced and recooked in the current cook; ")
											TEXT("there is a Cooker or ShaderCodeLibrary bug that failed to remove its now-stale previously cooked shader that uses the removed or renamed ShaderType.");
									}
									else
									{
										CookStatus = TEXT("This asset was referenced but was incrementally skipped in the current cook; ")
											TEXT("the change that removed or renamed the ShaderType is missing a version bump that triggers the recook of the asset.");
									}
								}
							}

							checkf(false,
								TEXT("Shader library contains a reference to an FShaderType with hash %" UINT64_FMT " which does not exist.\n")
								TEXT("Removed or renamed ShaderTypes are supposed to be impossible to stage; recooks should not be able ")
								TEXT("to reference them and incremental cooks are supposed to recook assets that use them.\n")
								TEXT("This shadertype however is referenced by an asset which is being staged: \"%s\". %s"),
								Pair.Key, AssetNames.IsEmpty() ? TEXT("<Unknown>") : *AssetNames[0].ToString(), *CookStatus);
						}
					}
				}

				// sort first by the type of shadertype, then by the name (so all global, material, etc. shaders are grouped together in the CSV)
				struct FShaderTypeSort
				{
					bool operator()(const FShaderType& A, const FShaderType& B) const
					{
						if (A.GetTypeForDynamicCast() == B.GetTypeForDynamicCast())
						{
							return FCString::Strcmp(A.GetName(), B.GetName()) < 0;
						}
						return A.GetTypeForDynamicCast() < B.GetTypeForDynamicCast();
					}
				};
				CountersByTypeName.KeySort(FShaderTypeSort());

				{
					TUniquePtr<FArchive> ShaderTypeStatsCsv(IFileManager::Get().CreateFileWriter(*Filename));
					if (ShaderTypeStatsCsv)
					{
						FDiagnosticTableWriterCSV StatWriter(ShaderTypeStatsCsv.Get());
						StatWriter.AddColumn(TEXT("ShaderTypeName"));
						StatWriter.AddColumn(TEXT("ShaderType"));
						StatWriter.AddColumn(TEXT("Frequency"));
						StatWriter.AddColumn(TEXT("NumShaders"));
						StatWriter.AddColumn(TEXT("ShadersSize"));
						StatWriter.CycleRow();

						for (const TPair<const FShaderType*, FShaderCodeStats::FPerTypeStats>& Pair : CountersByTypeName)
						{
							StatWriter.AddColumn(Pair.Key->GetName());
							StatWriter.AddColumn(*LexToString(Pair.Key->GetTypeForDynamicCast()));
							StatWriter.AddColumn(GetShaderFrequencyString(Pair.Key->GetFrequency()));
							StatWriter.AddColumn(TEXT("%d"), Pair.Value.NumShaders);
							StatWriter.AddColumn(TEXT("%lld"), Pair.Value.ShadersSize);
							StatWriter.CycleRow();
						}
					}
					else
					{
						UE_LOGF(LogShaderLibrary, Warning, "Failed to create shader type stats file '%ls'", *Filename);
					}
				}

				// Add a copy of the type stats to the build metadata as well, potentially overriding name by cvar
				const FName ShaderFormat = FDataDrivenShaderPlatformInfo::GetShaderFormat((EShaderPlatform)PlatformId);
				FString StatsFileName = FString::Printf(TEXT("ShaderTypeStats-%s"), *PlatformName);
				GetShaderFileNameOverride(StatsFileName, TEXT("r.Shaders.ShaderTypeStatsFileNameOverride"), ShaderFormat, PlatformFName);
				FString MetaPath = FString::Printf(TEXT("%s/%s.csv"), *MetaDataDir, *StatsFileName);

				if (IFileManager::Get().Copy(*MetaPath, *Filename) != COPY_OK)
				{
					UE_LOGF(LogShaderLibrary, Warning, "Failed to copy from '%ls' to '%ls'", *Filename, *MetaPath);
				}
			}
		}
	}
};

/** Set from InitForCooking until Shutdown; the cook-mode runtime collection in RenderCore lives for the same span. */
static std::atomic<FShaderLibraryCookCollection*> GShaderLibraryCookCollection{ nullptr };

static FShaderLibraryCookCollection* GetCookCollection()
{
	return GShaderLibraryCookCollection.load();
}

static void CreateCookCollection(bool bNativeFormat, bool bWithoutCodeFiles, UE::Cook::ICookArtifactView* InCookArtifactReader)
{
	GShaderLibraryCookCollection = new FShaderLibraryCookCollection(bNativeFormat, bWithoutCodeFiles);
	UE::ShaderLibrary::BeginShaderLibraryCookCollection(InCookArtifactReader);
}

void FShaderLibraryCooker::InitForCooking(bool bNativeFormat, UE::Cook::ICookArtifactView* InCookArtifactReader)
{
	CreateCookCollection(bNativeFormat, false, InCookArtifactReader);
}

void InitShaderLibraryCookingWithoutCodeFiles(UE::Cook::ICookArtifactView* InCookArtifactReader)
{
	CreateCookCollection(false, true, InCookArtifactReader);
}

void FShaderLibraryCooker::Shutdown()
{
	UE::ShaderLibrary::EndShaderLibraryCookCollection();
	delete GShaderLibraryCookCollection.exchange(nullptr);
}

void FShaderLibraryCooker::CleanDirectories(TArray<FName> const& ShaderFormats)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->CleanDirectories(ShaderFormats);
	}
}

bool FShaderLibraryCooker::BeginCookingLibrary(FString const& Name)
{
	bool bResult = false;
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		// The cook-mode runtime collection reports whether a runtime library was discovered; the cook archives open regardless.
		bResult = FShaderCodeLibrary::OpenLibrary(Name, TEXT(""));
		Collection->OpenLibrary(Name);
	}
	return bResult;
}

void FShaderLibraryCooker::EndCookingLibrary(FString const& Name)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		FShaderCodeLibrary::CloseLibrary(Name);
		Collection->CloseLibrary(Name);
	}
}

bool FShaderLibraryCooker::IsShaderLibraryEnabled()
{
	return GetCookCollection() != nullptr;
}

void FShaderLibraryCooker::CookShaderFormats(TArray<FShaderFormatDescriptor> const& ShaderFormats)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->CookShaderFormats(ShaderFormats);
	}
}

namespace
{
struct FActiveShaderLibraryCapture
{
	FShaderLibraryCaptureOutput Output;
	const ITargetPlatform* TargetPlatform = nullptr;
	TSet<FName> ShaderFormats;
};
FCriticalSection GShaderLibraryCaptureCS;
TMap<FArchiveCookContext*, FActiveShaderLibraryCapture> GShaderLibraryCaptures;
std::atomic<int32> GShaderLibraryActiveCaptureCount{ 0 };
}

void BeginShaderLibraryCapture(FArchiveCookContext* Context, FName PackageName,
	const ITargetPlatform* TargetPlatform, TConstArrayView<FName> ShaderFormats)
{
	check(Context && TargetPlatform);
	FScopeLock Lock(&GShaderLibraryCaptureCS);
	check(!GShaderLibraryCaptures.Contains(Context));
	FActiveShaderLibraryCapture& Capture = GShaderLibraryCaptures.Add(Context);
	GShaderLibraryActiveCaptureCount.fetch_add(1, std::memory_order_release);
	Capture.Output.PackageName = PackageName;
	Capture.TargetPlatform = TargetPlatform;
	for (FName Format : ShaderFormats)
	{
		Capture.ShaderFormats.Add(Format);
	}
}

bool TakeShaderLibraryCapture(FArchiveCookContext* Context, FShaderLibraryCaptureOutput& Out)
{
	FScopeLock Lock(&GShaderLibraryCaptureCS);
	FActiveShaderLibraryCapture Capture;
	if (!GShaderLibraryCaptures.RemoveAndCopyValue(Context, Capture))
	{
		return false;
	}
	Out = MoveTemp(Capture.Output);
	GShaderLibraryActiveCaptureCount.fetch_sub(1, std::memory_order_release);
	return true;
}

static bool AddShaderCodeWithCapture(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code,
	const FShaderMapAssetPaths& AssociatedAssets, FArchive& Ar)
{
	// Other passes over a package serialize its shader maps too. Only the save adds them to its capture.
	FArchiveCookContext* Context = Ar.GetCookContext();
	const bool bPackageSave = Context && Ar.IsSaving() && Ar.IsCooking() && !Ar.IsObjectReferenceCollector() && !Ar.ShouldSkipBulkData();
	bool bRegistered = false;
	if (bPackageSave && GShaderLibraryActiveCaptureCount.load(std::memory_order_acquire) != 0)
	{
		FScopeLock Lock(&GShaderLibraryCaptureCS);
		if (const FActiveShaderLibraryCapture* Capture = GShaderLibraryCaptures.Find(Context))
		{
			bRegistered = Capture->TargetPlatform == Context->GetTargetPlatform()
				&& Capture->ShaderFormats.Contains(FDataDrivenShaderPlatformInfo::GetShaderFormat(ShaderPlatform));
		}
	}
	FShaderLibraryCookCollection* Collection = GetCookCollection();
	if (!bRegistered || !Collection)
	{
		if (bPackageSave && Collection)
		{
			Collection->ReportSaveWithoutCapture(ShaderPlatform, Code, AssociatedAssets);
		}
		return FShaderLibraryCooker::AddShaderCode(ShaderPlatform, Code, AssociatedAssets);
	}
	FShaderLibraryCapturedMap CapturedMap;
	Collection->AddShaderCode(ShaderPlatform, Code, AssociatedAssets, &CapturedMap);
	{
		FScopeLock Lock(&GShaderLibraryCaptureCS);
		if (FActiveShaderLibraryCapture* Capture = GShaderLibraryCaptures.Find(Context))
		{
			Capture->Output.Maps.Add(MoveTemp(CapturedMap));
		}
	}
	return true;
}

bool FShaderLibraryCooker::AddShaderCode(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code, const FShaderMapAssetPaths& AssociatedAssets)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->AddShaderCode(ShaderPlatform, Code, AssociatedAssets);
		return true;
	}
	return false;
}

void FShaderLibraryCooker::CopyToCompactBinaryAndClear(FCbWriter& Writer, bool& bOutHasData,
	bool& bOutRanOutOfRoom, int64 MaxShaderSize)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->CopyToCompactBinaryAndClear(Writer, bOutHasData,
			bOutRanOutOfRoom, MaxShaderSize);
	}
}

bool FShaderLibraryCooker::AppendFromCompactBinary(FCbFieldView Field)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		return Collection->AppendFromCompactBinary(Field);
	}
	return false;
}

bool FShaderLibraryCooker::NeedsShaderStableKeys(EShaderPlatform ShaderPlatform)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		return Collection->NeedsShaderStableKeys(ShaderPlatform);
	}
	return false;
}

void FShaderLibraryCooker::AddShaderStableKeyValue(EShaderPlatform ShaderPlatform, FStableShaderKeyAndValue& StableKeyValue)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->AddShaderStableKeyValue(ShaderPlatform, StableKeyValue);
	}
}

void FShaderLibraryCooker::DumpShaderTypeStats(const FString& DebugInfoDir, const FString& MetaDataDir,
	TFunctionRef<void(FName AssetName, bool& bImplemented, bool& bOutReferenced, bool& bOutRecooked)> GetCookStatus)
{
	if (FShaderLibraryCookCollection* Collection = GetCookCollection())
	{
		Collection->DumpShaderTypeStats(DebugInfoDir, MetaDataDir, GetCookStatus);
	}
}

bool FShaderLibraryCooker::CreatePatchLibrary(TArray<FString> const& OldMetaDataDirs, FString const& NewMetaDataDir, FString const& OutDir, bool bNativeFormat, bool /*bNeedsDeterministicOrder*/)
{
	TMap<FName, TSet<FString>> FormatLibraryMap;
	TArray<FString> LibraryFiles;
	ShaderFindFiles(LibraryFiles, *(NewMetaDataDir / TEXT("ShaderLibrarySource")), *ShaderExtension);

	for (FString const& Path : LibraryFiles)
	{
		FString Name = FPaths::GetBaseFilename(Path);
		if (Name.RemoveFromStart(TEXT("ShaderArchive-")))
		{
			TArray<FString> Components;
			if (Name.ParseIntoArray(Components, TEXT("-")) == 3)
			{
				FName Format(*Components[1]);
				FName Platform(*Components[2]);
				FString FormatAndPlatform = Format.ToString() + TEXT("-") + Platform.ToString();

				TSet<FString>& Libraries = FormatLibraryMap.FindOrAdd(FName(FormatAndPlatform));
				Libraries.Add(Components[0]);
			}
		}
	}

	bool bOK = true;
	for (auto const& Entry : FormatLibraryMap)
	{
		for (auto const& Library : Entry.Value)
		{
			bOK |= FEditorShaderCodeArchive::CreatePatchLibrary(Entry.Key, Library, OldMetaDataDirs, NewMetaDataDir, OutDir, bNativeFormat);
		}
	}
	return bOK;
}

bool FShaderLibraryCooker::FinishPopulateShaderLibrary(const ITargetPlatform* TargetPlatform, FString const& Name,
	FString const& SandboxDestinationPath, FString const& SandboxMetadataPath, bool bInitializeReferenceTracking)
{
	const FString& ShaderCodeDir = SandboxDestinationPath;
	const FString& MetaDataPath = SandboxMetadataPath;

	FShaderLibraryCookCollection* Collection = GetCookCollection();
	checkf(Collection != nullptr, TEXT("FShaderLibraryCooker was not initialized properly"));
	checkf(TargetPlatform, TEXT("A valid TargetPlatform is expected"));

	// note that shader formats can be shared across the target platforms
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.Num() > 0)
	{
		return Collection->FinishPopulateShaderCode(ShaderCodeDir, MetaDataPath, ShaderFormats, bInitializeReferenceTracking);
	}
	return true;
}

bool FinishPopulateShaderLibraryFromMetadata(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& StableInfoDir, TArray<FShaderLibraryPublishedInput>&& PublishedInputs)
{
	FShaderLibraryCookCollection* Collection = GetCookCollection();
	if (!TargetPlatform || !Collection)
	{
		return false;
	}
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	return Collection->FinishPopulateShaderCodeFromMetadata(TargetPlatform, LibraryName, StableInfoDir,
		ShaderFormats, MoveTemp(PublishedInputs));
}

bool PopulateShaderLibraryFromDescriptions(const ITargetPlatform* TargetPlatform, const FString& LibraryName, FName FormatName,
	const FString& StableInfoDir, uint32 PublishedResourceHeaderSize, TConstArrayView<FShaderLibraryDescribedPackage> Packages,
	TArray<FShaderLibraryStageMetadata>&& PublishedStages, FString& OutError)
{
	check(IsInGameThread() && TargetPlatform && GetCookCollection());
	return GetCookCollection()->PopulateFromDescriptions(TargetPlatform, LibraryName, FormatName, StableInfoDir,
		PublishedResourceHeaderSize, Packages, MoveTemp(PublishedStages), OutError);
}

bool TakePreparedShaderLibraryOutput(const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& Out)
{
	FShaderLibraryCookCollection* Collection = GetCookCollection();
	if (!Collection)
	{
		return false;
	}
	return Collection->TakePreparedZenOutput(LibraryName, FormatName, Out);
}

void FShaderLibraryCooker::UpdateOplogPackages(UE::Cook::Artifact::FUpdateOplogPackagesContext& Context)
{
	TArray<FName> ShaderFormats;
	Context.GetTargetPlatform()->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.Num() > 0)
	{
		GetCookCollection()->UpdateOplogPackages(Context, ShaderFormats);
	}
}

void FShaderLibraryCooker::PruneShaderLibrary(const ITargetPlatform* TargetPlatform, const FString& Name)
{
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.Num() > 0)
	{
		GetCookCollection()->PruneShaderLibrary(ShaderFormats);
	}
}

bool FShaderLibraryCooker::MergeShaderCodeArchive(const TArray<FString>& CookedMetadataDirs, const FString& OutputDir, TArray<FString>& OutWrittenFiles)
{
	using namespace UE::ShaderLibrary::Private;

	OutWrittenFiles.Empty();

	static const FRegexPattern ShaderArchivePattern(ShaderArchivePatternStr);
	static const FRegexPattern StableInfoPattern(StableInfoPatternStr);

	// Map of file name to the archive we are unioning
	TMap<FString, TPair<FEditorShaderCodeArchive, FShaderCodeStats>> ShaderCodeArchives;
	TMap<FString, FEditorShaderStableInfo> ShaderStableInfos;

	for (const FString& MetadataDir : CookedMetadataDirs)
	{
		const FString ShaderCodeDir = MetadataDir / TEXT("ShaderLibrarySource");
		const FString ShaderStableInfoDir = MetadataDir / TEXT("PipelineCaches");

		TArray<FString> ShaderBytecodeFiles;
		ShaderFindFiles(ShaderBytecodeFiles, *ShaderCodeDir, *ShaderExtension);
		for (const FString& ByteCodeFile : ShaderBytecodeFiles)
		{
			if (ShaderCodeArchives.Contains(ByteCodeFile))
			{
				ShaderCodeArchives[ByteCodeFile].Key.AddShaderCodeLibraryFromDirectory(ShaderCodeDir,
					ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook, &ShaderCodeArchives[ByteCodeFile].Value);
			}
			else
			{
				FRegexMatcher FindShaderFormat(ShaderArchivePattern, ByteCodeFile);
				if (ensureMsgf(FindShaderFormat.FindNext(), TEXT("Unable to parse out shader format from %s"), *ByteCodeFile))
				{
					const FName ShaderFormat(*FindShaderFormat.GetCaptureGroup(2));
					FEditorShaderCodeArchive NewCodeArchive(ShaderFormat);
					FShaderCodeStats NewCodeStats;
					NewCodeArchive.OpenLibrary(FindShaderFormat.GetCaptureGroup(1));
					NewCodeArchive.AddShaderCodeLibraryFromDirectory(ShaderCodeDir,
						ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook, &NewCodeStats);

					ShaderCodeArchives.FindOrAdd(ByteCodeFile, { MoveTemp(NewCodeArchive), MoveTemp(NewCodeStats) });
				}
			}
		}

		TArray<FString> StableInfoFiles;
		ShaderFindFiles(StableInfoFiles, *ShaderStableInfoDir, *StableExtension);
		for (const FString& StableInfoFile : StableInfoFiles)
		{
			if (ShaderStableInfos.Contains(StableInfoFile))
			{
				ShaderStableInfos[StableInfoFile].AddShaderCodeLibraryFromDirectory(ShaderStableInfoDir,
					FEditorShaderStableInfo::EMergeRule::OverwriteUnmodifiedWarnModified);
			}
			else
			{
				FRegexMatcher FindShaderInfo(StableInfoPattern, StableInfoFile);
				if (ensureMsgf(FindShaderInfo.FindNext(), TEXT("Unable to parse out shader format from %s"), *StableInfoFile))
				{
					const FName ShaderFormat(*FindShaderInfo.GetCaptureGroup(2));
					FEditorShaderStableInfo NewStableInfo(ShaderFormat);
					NewStableInfo.OpenLibrary(FindShaderInfo.GetCaptureGroup(1));
					NewStableInfo.AddShaderCodeLibraryFromDirectory(ShaderStableInfoDir,
						FEditorShaderStableInfo::EMergeRule::OverwriteUnmodifiedWarnModified);

					ShaderStableInfos.FindOrAdd(StableInfoFile, MoveTemp(NewStableInfo));
				}
			}
		}
	}

	const FString OutShaderCodeDir = OutputDir / TEXT("ShaderLibrarySource");
	const FString OutContentDir = OutputDir / TEXT("../Content");
	const FString OutShaderStableInfoDir = OutputDir / TEXT("PipelineCaches");

	bool bSuccess = true;
	for (TPair<FString, TPair<FEditorShaderCodeArchive, FShaderCodeStats>>& ShaderCodeArchivePair : ShaderCodeArchives)
	{
		TArray<FString> CreatedFiles;
		if (ShaderCodeArchivePair.Value.Key.SaveToDisk(OutShaderCodeDir, TEXT(""),
			ESaveToDiskTarget::Staging, ESaveToDiskSortOrder::PackageLoad, &CreatedFiles))
		{
			OutWrittenFiles.Append(MoveTemp(CreatedFiles));
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Error, "Failed to save %ls", *ShaderCodeArchivePair.Key);
			bSuccess = false;
		}
		CreatedFiles.Reset();
		if (ShaderCodeArchivePair.Value.Key.SaveToDisk(OutContentDir, TEXT(""),
			ESaveToDiskTarget::Staging, ESaveToDiskSortOrder::PackageLoad, &CreatedFiles))
		{
			OutWrittenFiles.Append(MoveTemp(CreatedFiles));
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Error, "Failed to save to Content Dir %ls", *ShaderCodeArchivePair.Key);
			bSuccess = false;
		}
	}

	for (TPair<FString, FEditorShaderStableInfo>& ShaderStableInfoPair : ShaderStableInfos)
	{
		FString WrittenFile;
		if (ShaderStableInfoPair.Value.SaveToDisk(OutShaderStableInfoDir, WrittenFile))
		{
			OutWrittenFiles.Add(MoveTemp(WrittenFile));
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Error, "Failed to save %ls", *ShaderStableInfoPair.Key);
			bSuccess = false;
		}
	}

	return bSuccess;
}

static ShaderCodeArchive::ESaveToDiskSortOrder GetSortOrderForPackagingSystem(UE::Cook::EPackagingSystem PackagingSystem)
{
	using namespace ShaderCodeArchive;

	// We prefer ShaderHash sorting for determinism, but with loose (or .pak file packaging of loose shaderfiles),
	// the ordering from PackageLoad during the cook is important for performance.
	return PackagingSystem != UE::Cook::EPackagingSystem::Loose ?
		ESaveToDiskSortOrder::ShaderHash : ESaveToDiskSortOrder::PackageLoad;
}

bool PrepareShaderLibraryPublicationSources(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, const FString& CodeDir, const FString& MetadataDir,
	UE::Cook::EPackagingSystem PackagingSystem, TArray<FString>& OutStableFiles,
	TArray<FShaderLibraryPublicationSource>& OutSources, FString& OutError)
{
	check(IsInGameThread());
	FShaderLibraryCookCollection* Collection = GetCookCollection();
	check(TargetPlatform && Collection);
	OutSources.Reset();
	TArray<FName> Formats;
	TargetPlatform->GetAllTargetedShaderFormats(Formats);
	if (Formats.IsEmpty()) { return true; }
	if (!Collection->SaveShaderCode(TargetPlatform, CodeDir, MetadataDir,
		Formats, OutStableFiles, GetSortOrderForPackagingSystem(PackagingSystem), &OutSources))
	{
		OutError = FString::Printf(TEXT("Saving shared material shader metadata failed for %s."), *TargetPlatform->PlatformName());
		OutSources.Reset();
		return false;
	}
	for (const FShaderLibraryPublicationSource& Source : OutSources)
	{
		check(Source.LibraryName == LibraryName);
	}
	return true;
}

bool GetShaderLibraryStoredResources(const FString& LibraryName, FName FormatName, TMap<FIoHash, FCompositeBuffer>& OutResources)
{
	check(IsInGameThread() && GetCookCollection());
	return GetCookCollection()->GetStoredResources(LibraryName, FormatName, OutResources);
}

bool PrepareShaderLibraryPublication(const ITargetPlatform* TargetPlatform,
	const FString& LibraryName, FName FormatName, FShaderLibraryPreparedOutput& OutOutput, FString& OutError)
{
	check(IsInGameThread());
	FShaderLibraryCookCollection* Collection = GetCookCollection();
	check(TargetPlatform && Collection);
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::PreparePublication);
	if (!Collection->PreparePublication(TargetPlatform, LibraryName, FormatName, OutOutput))
	{
		OutError = FString::Printf(TEXT("No shader publication source for %s/%s"), *LibraryName, *FormatName.ToString());
		return false;
	}
	return true;
}

bool FShaderLibraryCooker::SaveShaderLibraryWithoutChunking(const ITargetPlatform* TargetPlatform, FString const& Name,
	FString const& SandboxDestinationPath, FString const& SandboxMetadataPath, TArray<FString>& PlatformSCLCSVPaths,
	UE::Cook::EPackagingSystem PackagingSystem, FString& OutErrorMessage, bool& bOutHasData)
{
	checkf(TargetPlatform, TEXT("A valid TargetPlatform is expected"));

	// note that shader formats can be shared across the target platforms
	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.IsEmpty())
	{
		bOutHasData = false;
		return true;
	}
	bOutHasData = true;

	ShaderCodeArchive::ESaveToDiskSortOrder SortOrder = GetSortOrderForPackagingSystem(PackagingSystem);

	const FString& ShaderCodeDir = SandboxDestinationPath;
	const FString& MetaDataPath = SandboxMetadataPath;

	FShaderLibraryCookCollection* Collection = GetCookCollection();
	checkf(Collection != nullptr, TEXT("FShaderLibraryCooker was not initialized properly"));

	const bool bSaved = Collection->SaveShaderCode(TargetPlatform, ShaderCodeDir, MetaDataPath, ShaderFormats,
		PlatformSCLCSVPaths, SortOrder);
	if (UNLIKELY(!bSaved))
	{
		OutErrorMessage = FString::Printf(TEXT("Saving shared material shader code library failed for %s."),
			*TargetPlatform->PlatformName());
		return false;
	}

	return true;
}

bool FShaderLibraryCooker::SaveShaderLibraryChunk(int32 ChunkId, const TSet<FName>& InPackagesInChunk,
	const ITargetPlatform* TargetPlatform, const FString& SandboxDestinationPath, const FString& SandboxMetadataPath,
	UE::Cook::EPackagingSystem PackagingSystem, TArray<FString>& OutChunkFilenames, bool& bOutHasData)
{
	checkf(TargetPlatform, TEXT("A valid TargetPlatform is expected"));

	TArray<FName> ShaderFormats;
	TargetPlatform->GetAllTargetedShaderFormats(ShaderFormats);
	if (ShaderFormats.IsEmpty())
	{
		bOutHasData = false;
		return true;
	}
	bOutHasData = true;

	ShaderCodeArchive::ESaveToDiskSortOrder SortOrder = GetSortOrderForPackagingSystem(PackagingSystem);

	FShaderLibraryCookCollection* Collection = GetCookCollection();
	checkf(Collection != nullptr, TEXT("FShaderLibraryCooker was not initialized properly"));
	return Collection->SaveShaderCodeChunk(TargetPlatform, ChunkId, InPackagesInChunk, ShaderFormats,
		SandboxDestinationPath, SandboxMetadataPath, SortOrder, OutChunkFilenames);
}

void FShaderLibraryCooker::DeleteShaderLibraryChunks(const ITargetPlatform* TargetPlatform,
	const FString& SandboxDestinationPath, const FString& SandboxMetadataPath)
{
	// The destinationpaths are specific to the TargetPlatform, so we are free to delete files in
	// them without worrying about deleting files for other TargetPlatforms
	GetCookCollection()->DeleteShaderCodeChunks(TargetPlatform, SandboxDestinationPath, SandboxMetadataPath);
}

/** Routes the shader library calls of cook-serialized shader maps and stable keys from RenderCore and the asset modules into the cook collection. */
static struct FShaderLibraryCookHost final : UE::ShaderLibrary::IShaderLibraryCookHost
{
	FShaderLibraryCookHost()
	{
		UE::ShaderLibrary::SetShaderLibraryCookHost(this);
	}

	// Restores RenderCore's default host so nothing calls into this module after it unloads
	~FShaderLibraryCookHost()
	{
		UE::ShaderLibrary::SetShaderLibraryCookHost(nullptr);
	}

	virtual bool IsShaderLibraryEnabled() const override
	{
		return FShaderLibraryCooker::IsShaderLibraryEnabled();
	}

	virtual bool NeedsShaderStableKeys(EShaderPlatform ShaderPlatform) const override
	{
		return FShaderLibraryCooker::NeedsShaderStableKeys(ShaderPlatform);
	}

	virtual void AddShaderStableKeyValue(EShaderPlatform ShaderPlatform, FStableShaderKeyAndValue& StableKeyValue) override
	{
		FShaderLibraryCooker::AddShaderStableKeyValue(ShaderPlatform, StableKeyValue);
	}

	virtual bool AddShaderCode(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code,
		const FShaderMapAssetPaths& AssociatedAssets, FArchive& Ar) override
	{
		return AddShaderCodeWithCapture(ShaderPlatform, Code, AssociatedAssets, Ar);
	}
} GShaderLibraryCookHost;
