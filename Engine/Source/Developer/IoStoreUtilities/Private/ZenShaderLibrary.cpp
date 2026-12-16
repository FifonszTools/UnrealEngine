// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ZenShaderLibrary.h"
#include "ZenShaderLibraryInputInternal.h"
#include "ShaderLibrary/ZenShaderLibraryFormat.h"

#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "Compression/CompressedBuffer.h"
#include "Logging/LogMacros.h"
#include "Memory/CompositeBuffer.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryValidation.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "Templates/UnrealTemplate.h"

namespace
{
// Process-cumulative publication decisions and prepared resources; bytes are not network-upload bytes.
TRACE_DECLARE_INT_COUNTER(ZenShaderOpCandidates, TEXT("Cook/ZenShaders/Candidates"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpUnchanged, TEXT("Cook/ZenShaders/Unchanged"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpInputRefresh, TEXT("Cook/ZenShaders/InputRecordRefresh"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpChanged, TEXT("Cook/ZenShaders/Changed"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpReadyResourcesPrepared, TEXT("Cook/ZenShaders/ReadyResourcesPrepared"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpReadyResourceRawBytesPrepared, TEXT("Cook/ZenShaders/ReadyResourceRawBytesPrepared"));
TRACE_DECLARE_INT_COUNTER(ZenShaderOpLastRetainedResourceHashes, TEXT("Cook/ZenShaders/LastRetainedResourceHashes"));

using namespace UE::ShaderLibrary::Zen;

DEFINE_LOG_CATEGORY_STATIC(LogZenShaderLibrary, Log, All);

// Row: hash size (0 is unknown), then the hash padded with zeros to MaxSize.
constexpr uint64 PlatformHashWireSize = 1 + FShaderLibraryPlatformHash::MaxSize;

class FZenWireWriter
{
public:
	explicit FZenWireWriter(TArray<uint8>& InBytes) : Bytes(InBytes) {}
	void U8(uint8 Value) { Bytes.Add(Value); }
	void U32(uint32 Value) { for (uint32 Shift = 0; Shift != 32; Shift += 8) { U8(static_cast<uint8>(Value >> Shift)); } }
	void U64(uint64 Value) { for (uint32 Shift = 0; Shift != 64; Shift += 8) { U8(static_cast<uint8>(Value >> Shift)); } }
	void Raw(const void* Data, uint32 Size) { Bytes.Append(static_cast<const uint8*>(Data), Size); }
	void Identity(const FTCHARToUTF8& Value)
	{
		U32(Value.Length());
		Raw(Value.Get(), Value.Length());
	}
	void Descriptor(const FShaderLibraryResourceDescriptor& Value, EShaderPipelineUsageFlags PipelineUsage)
	{
		U64(Value.ShaderHash.Hash);
		Raw(Value.RawHash.GetBytes(), 20);
		U32(Value.UncompressedSize);
		U32(Value.CompressedSize);
		U8(Value.Frequency);
		U8(static_cast<uint8>(PipelineUsage));
	}
private:
	TArray<uint8>& Bytes;
};

void SaveDescriptor(FCbWriter& Writer, const FShaderLibraryResourceDescriptor& Descriptor)
{
	Writer.BeginObject();
	Writer << "hash" << Descriptor.ShaderHash.Hash;
	Writer << "rawhash" << Descriptor.RawHash;
	Writer << "usize" << Descriptor.UncompressedSize;
	Writer << "csize" << Descriptor.CompressedSize;
	Writer << "frequency" << Descriptor.Frequency;
	Writer.EndObject();
}

bool LoadDescriptor(FCbFieldView Field, FShaderLibraryResourceDescriptor& Descriptor)
{
	if (!Field.IsObject()) { return false; }
	FCbObjectView Object = Field.AsObjectView();
	Descriptor.ShaderHash.Hash = Object["hash"].AsUInt64();
	Descriptor.RawHash = Object["rawhash"].AsHash();
	Descriptor.UncompressedSize = Object["usize"].AsUInt32();
	Descriptor.CompressedSize = Object["csize"].AsUInt32();
	Descriptor.Frequency = Object["frequency"].AsUInt8();
	return !Descriptor.RawHash.IsZero() && Descriptor.CompressedSize > 0;
}

void SaveArchiveState(FCbWriter& Writer, const FShaderLibraryMetadataState& State)
{
	Writer.BeginObject();
	TArray64<uint8> SerializedBytes;
	{
		FMemoryWriter64 Ar(SerializedBytes);
		const_cast<FSerializedShaderArchive&>(State.Metadata).Serialize(Ar);
	}
	Writer.AddBinary("archive", FMemoryView(SerializedBytes.GetData(), SerializedBytes.Num()));
	Writer.BeginArray("types");
	for (const FSerializedShaderArchive::FShaderTypeHashes& TypeHashes : State.Metadata.ShaderTypes)
	{
		TArray<uint64> Sorted = TypeHashes.Data;
		Sorted.Sort();
		Writer.BeginArray();
		for (uint64 Hash : Sorted) { Writer << Hash; }
		Writer.EndArray();
	}
	Writer.EndArray();
	Writer.BeginArray("associations");
	TArray<FName> AssetNames;
	AssetNames.Reserve(State.Metadata.GetShaderMapAssetAssociations().ViewAssets().Num());
	for (const auto& Pair : State.Metadata.GetShaderMapAssetAssociations().ViewAssets())
	{
		AssetNames.Add(Pair.Key);
	}
	AssetNames.Sort(FNameLexicalLess());
	for (FName AssetName : AssetNames)
	{
		const auto* Asset = State.Metadata.GetShaderMapAssetAssociations().ViewAssets().Find(AssetName);
		check(Asset);
		TArray<FShaderHash> MapHashes = Asset->ShaderMaps;
		MapHashes.Sort();
		Writer.BeginObject();
		Writer << "asset" << AssetName.ToString();
		Writer.BeginArray("maps");
		for (const FShaderHash& MapHash : MapHashes) { Writer << MapHash.Hash; }
		Writer.EndArray();
		Writer.EndObject();
	}
	Writer.EndArray();
	Writer.BeginArray("selected");
	for (const FShaderLibraryResourceDescriptor& Descriptor : State.SelectedResources)
	{
		SaveDescriptor(Writer, Descriptor);
	}
	Writer.EndArray();
	if (State.PlatformHashes.ContainsByPredicate([](const FShaderLibraryPlatformHash& Hash) { return Hash.IsKnown(); }))
	{
		check(State.PlatformHashes.Num() == State.SelectedResources.Num());
		TArray<uint8> HashBytes;
		HashBytes.Reserve(IntCastChecked<int32>(State.PlatformHashes.Num() * PlatformHashWireSize));
		FZenWireWriter HashWriter(HashBytes);
		for (const FShaderLibraryPlatformHash& Hash : State.PlatformHashes)
		{
			check(Hash.Size <= FShaderLibraryPlatformHash::MaxSize);
			HashWriter.U8(Hash.Size);
			HashWriter.Raw(Hash.Bytes, sizeof(Hash.Bytes));
		}
		Writer.AddBinary("platformhashes", FMemoryView(HashBytes.GetData(), HashBytes.Num()));
	}
	Writer.EndObject();
}

bool LoadArchiveState(FCbFieldView Field, FShaderLibraryMetadataState& Out)
{
	FMemoryView SerializedBytes = Field["archive"].AsBinaryView();
	if (SerializedBytes.IsEmpty()) { return false; }
	{
		FMemoryReaderView Ar(SerializedBytes);
		Out.Metadata.Serialize(Ar);
		if (Ar.IsError() || Ar.Tell() != static_cast<int64>(SerializedBytes.GetSize())) { return false; }
	}
	FCbArrayView TypeArray = Field["types"].AsArrayView();
	FCbArrayView Associations = Field["associations"].AsArrayView();
	FCbArrayView Selected = Field["selected"].AsArrayView();
	if (!Field["types"].IsArray() || !Field["associations"].IsArray() || !Field["selected"].IsArray()
		|| TypeArray.Num() != Out.Metadata.GetNumShaders() || Selected.Num() != Out.Metadata.GetNumShaders())
	{
		return false;
	}
	Out.Metadata.ShaderTypes.Reserve(Out.Metadata.GetNumShaders());
	Out.SelectedResources.Reserve(Out.Metadata.GetNumShaders());
	for (FCbFieldView TypeField : TypeArray)
	{
		auto& TypeHashes = Out.Metadata.ShaderTypes.AddDefaulted_GetRef();
		const FCbArrayView Hashes = TypeField.AsArrayView();
		TypeHashes.Data.Reserve(IntCastChecked<int32>(Hashes.Num()));
		for (FCbFieldView HashField : Hashes)
		{
			TypeHashes.Data.Add(HashField.AsUInt64());
		}
	}
	for (FCbFieldView AssetField : Associations)
	{
		FCbObjectView Asset = AssetField.AsObjectView();
		FName AssetName(FString(Asset["asset"].AsString()));
		for (FCbFieldView MapField : Asset["maps"].AsArrayView())
		{
			FShaderHash MapHash;
			MapHash.Hash = MapField.AsUInt64();
			Out.Metadata.GetShaderMapAssetAssociations().FindOrAddAsset(AssetName, MapHash);
		}
	}
	for (FCbFieldView DescriptorField : Selected)
	{
		FShaderLibraryResourceDescriptor& Descriptor = Out.SelectedResources.AddDefaulted_GetRef();
		if (!LoadDescriptor(DescriptorField, Descriptor)) { return false; }
	}
	for (int32 Index = 0; Index < Out.SelectedResources.Num(); ++Index)
	{
		const FShaderLibraryResourceDescriptor& Descriptor = Out.SelectedResources[Index];
		const FShaderCodeEntry& Entry = Out.Metadata.ShaderEntries[Index];
		if (Descriptor.ShaderHash != Out.Metadata.ShaderHashes[Index] ||
			Descriptor.CompressedSize != Entry.Size ||
			Descriptor.UncompressedSize != Entry.GetUncompressedSize() ||
			Descriptor.Frequency != static_cast<uint8>(Entry.GetFrequency()))
		{
			return false;
		}
	}
	// Optional acceleration data: a malformed field discards the index, never the library.
	if (FCbFieldView HashField = Field["platformhashes"]; HashField.HasValue())
	{
		const FMemoryView HashBytes = HashField.AsBinaryView();
		bool bValid = HashField.IsBinary() &&
			HashBytes.GetSize() % PlatformHashWireSize == 0 &&
			HashBytes.GetSize() / PlatformHashWireSize == static_cast<uint64>(Out.SelectedResources.Num());
		const uint8* Bytes = static_cast<const uint8*>(HashBytes.GetData());
		for (int32 Index = 0; bValid && Index < Out.SelectedResources.Num(); ++Index)
		{
			bValid = Bytes[Index * PlatformHashWireSize] <= FShaderLibraryPlatformHash::MaxSize;
		}
		if (!bValid)
		{
			UE_LOGF(LogZenShaderLibrary, Warning, "Ignoring malformed shader platform hash index");
			return true;
		}
		Out.PlatformHashes.SetNum(Out.SelectedResources.Num());
		for (FShaderLibraryPlatformHash& Hash : Out.PlatformHashes)
		{
			Hash.Size = *Bytes;
			FMemory::Memcpy(Hash.Bytes, Bytes + 1, Hash.Size);
			Bytes += PlatformHashWireSize;
		}
	}
	return true;
}

/**
 * The layout that SerializeMetadata writes. The package records are an attachment of the op, not part of it.
 * ShaderLibraryOplogEntry.cs has the same value.
 */
constexpr uint32 MetadataVersion = 2;
/** The layout of the records attachment. */
constexpr uint32 RecordsVersion = 1;

FCbObject SerializeMetadata(const FZenShaderLibraryOutput& Output)
{
	FCbWriter Writer;
	Writer.BeginObject();
	Writer << "version" << MetadataVersion;
	Writer << "library" << Output.LibraryName;
	Writer << "format" << Output.FormatName.ToString();
	Writer << "resourceheadersize" << Output.ResourceHeaderSize;
	Writer << "reusable";
	SaveArchiveState(Writer, Output.Reusable);
	Writer.BeginArray("stages");
	for (const FShaderLibraryStageMetadata& Stage : Output.StageViews)
	{
		Writer.BeginObject();
		Writer << "name" << Stage.Name;
		Writer << "format" << Stage.FormatName.ToString();
		Writer << "destination" << Stage.Destination;
		Writer << "chunk" << Stage.ChunkId;
		Writer << "state";
		SaveArchiveState(Writer, Stage.State);
		Writer.EndObject();
	}
	Writer.EndArray();
	Writer.EndObject();
	return Writer.Save().AsObject();
}

FCbObject SerializeRecords(const TMap<FName, FIoHash>& Records)
{
	FCbWriter Writer;
	Writer.BeginObject();
	Writer << "version" << RecordsVersion;
	Writer.BeginArray("packages");
	TArray<FName> Packages;
	Records.GetKeys(Packages);
	Packages.Sort(FNameLexicalLess());
	for (FName Package : Packages)
	{
		Writer.BeginObject();
		Writer << "package" << Package.ToString();
		Writer << "hash" << Records.FindChecked(Package);
		Writer.EndObject();
	}
	Writer.EndArray();
	Writer.EndObject();
	return Writer.Save().AsObject();
}

bool BuildRuntimeHeader(const FZenShaderLibraryOutput& Output, TArray<uint8>& OutBytes,
	TArray<FShaderLibraryResourceDescriptor>& OutRuntimeResources, FString& OutError)
{
	const FSerializedShaderArchive& Archive = Output.Reusable.Metadata;
	const TArray<FShaderLibraryResourceDescriptor>& Selected = Output.Reusable.SelectedResources;
	if (Selected.Num() != Archive.GetNumShaders() || Output.ResourceHeaderSize == 0)
	{
		OutError = TEXT("Reusable selected-resource count or header size is invalid");
		return false;
	}
	TArray<FShaderHash> MapHashes = Output.RequiredRuntimeMaps;
	MapHashes.Sort();
	MapHashes.SetNum(Algo::Unique(MapHashes));
	TArray<FMapRow> MapRows;
	MapRows.Reserve(MapHashes.Num());
	TArray<FShaderHash> OrderedMembers;
	TMap<FShaderHash, FShaderLibraryResourceDescriptor> RuntimeByHash;
	for (const FShaderHash& MapHash : MapHashes)
	{
		const int32 MapIndex = Archive.FindShaderMap(MapHash);
		if (MapIndex == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("Required shader map %ls is absent from reusable library"), *MapHash.ToString());
			return false;
		}
		const FShaderMapEntry& Map = Archive.ShaderMapEntries[MapIndex];
		if (!Map.NumShaders || Map.ShaderIndicesOffset > static_cast<uint32>(Archive.ShaderIndices.Num())
			|| Map.NumShaders > static_cast<uint32>(Archive.ShaderIndices.Num()) - Map.ShaderIndicesOffset)
		{
			OutError = TEXT("Required shader map has invalid membership");
			return false;
		}
		FMapRow& Row = MapRows.AddDefaulted_GetRef();
		Row.ResourceHash = MapHash;
		Row.FirstMembershipIndex = OrderedMembers.Num();
		Row.ShaderCount = Map.NumShaders;
		for (uint32 Slot = 0; Slot < Map.NumShaders; ++Slot)
		{
			const uint32 ShaderIndex = Archive.ShaderIndices[Map.ShaderIndicesOffset + Slot];
			if (!Selected.IsValidIndex(ShaderIndex) || Selected[ShaderIndex].ShaderHash != Archive.ShaderHashes[ShaderIndex])
			{
				OutError = TEXT("Required shader has no selected resource association");
				return false;
			}
			OrderedMembers.Add(Selected[ShaderIndex].ShaderHash);
			RuntimeByHash.FindOrAdd(Selected[ShaderIndex].ShaderHash) = Selected[ShaderIndex];
		}
	}
	RuntimeByHash.GenerateValueArray(OutRuntimeResources);
	OutRuntimeResources.Sort([](const FShaderLibraryResourceDescriptor& A, const FShaderLibraryResourceDescriptor& B) { return A.ShaderHash < B.ShaderHash; });
	TMap<FShaderHash, uint32> RuntimeIndex;
	RuntimeIndex.Reserve(OutRuntimeResources.Num());
	for (int32 Index = 0; Index < OutRuntimeResources.Num(); ++Index)
	{
		RuntimeIndex.Add(OutRuntimeResources[Index].ShaderHash, Index);
	}
	const FString LibraryName = Output.LibraryName.ToLower();
	const FString FormatName = Output.FormatName.ToString().ToLower();
	const FTCHARToUTF8 LibraryIdentity(*LibraryName);
	const FTCHARToUTF8 FormatIdentity(*FormatName);
	// Tag, two string lengths, resource-header size, and three table counts.
	const uint64 HeaderSize = 7 * sizeof(uint32) + uint64(LibraryIdentity.Length()) + FormatIdentity.Length()
		+ uint64(MapRows.Num()) * MapRowWireSize + uint64(OutRuntimeResources.Num()) * ShaderDescriptorWireSize
		+ uint64(OrderedMembers.Num()) * sizeof(uint32);
	OutBytes.Reserve(IntCastChecked<int32>(HeaderSize));
	FZenWireWriter Writer(OutBytes);
	Writer.U32(RuntimeHeaderTag);
	Writer.Identity(LibraryIdentity);
	Writer.Identity(FormatIdentity);
	Writer.U32(Output.ResourceHeaderSize);
	Writer.U32(MapRows.Num());
	for (const FMapRow& Row : MapRows)
	{
		Writer.U64(Row.ResourceHash.Hash);
		Writer.U32(Row.FirstMembershipIndex);
		Writer.U32(Row.ShaderCount);
	}
	Writer.U32(OutRuntimeResources.Num());
	for (const FShaderLibraryResourceDescriptor& Descriptor : OutRuntimeResources)
	{
		// Usage is the union of all map contributions, not just the selected raw resource's header.
		Writer.Descriptor(Descriptor, Archive.GetShaderPipelineUsage(Archive.FindShader(Descriptor.ShaderHash)));
	}
	Writer.U32(OrderedMembers.Num());
	for (const FShaderHash& ShaderHash : OrderedMembers) { Writer.U32(RuntimeIndex.FindChecked(ShaderHash)); }
	return true;
}

FCompressedBuffer CompressDerived(const FCompositeBuffer& Raw)
{
	return FCompressedBuffer::Compress(Raw, ECompressedBufferCompressor::Mermaid,
		ECompressedBufferCompressionLevel::VeryFast, 256 * 1024);
}
}

FString MakeZenShaderLibraryOpKey(const FString& LibraryName, FName FormatName)
{
	FCbWriter Writer;
	Writer.BeginObject();
	Writer << "library" << LibraryName.ToLower();
	Writer << "format" << FormatName.ToString().ToLower();
	Writer.EndObject();
	FString HashHex = LexToString(Writer.Save().AsObject().GetHash());
	HashHex.ToLowerInline();
	return TEXT("ShaderLibrary-") + HashHex;
}

static bool LoadShaderLibraryMetadata(FMemoryView RawBytes, FZenShaderLibraryOutput& OutOutput, FString& OutError, bool bIncludeReusable)
{
	OutOutput = FZenShaderLibraryOutput();
	OutError.Reset();
	if (ValidateCompactBinary(RawBytes, ECbValidateMode::Default) != ECbValidateError::None)
	{
		OutError = TEXT("Invalid Compact Binary Zen shader library metadata");
		return false;
	}
	FCbFieldView Root(RawBytes.GetData());
	if (!Root.IsObject())
	{
		OutError = TEXT("Zen shader library metadata must be a Compact Binary object");
		return false;
	}
	const FCbObjectView Metadata = Root.AsObjectView();
	if (Metadata["version"].AsUInt32() != MetadataVersion)
	{
		OutError = TEXT("Incompatible Zen shader library metadata version");
		return false;
	}
	OutOutput.LibraryName = FString(Metadata["library"].AsString());
	OutOutput.FormatName = FName(FString(Metadata["format"].AsString()));
	OutOutput.ResourceHeaderSize = Metadata["resourceheadersize"].AsUInt32();
	if (!Metadata["reusable"].IsObject() || (bIncludeReusable && !LoadArchiveState(Metadata["reusable"], OutOutput.Reusable)))
	{
		OutError = TEXT("Invalid reusable Zen shader library metadata");
		return false;
	}
	const FCbArrayView Stages = Metadata["stages"].AsArrayView();
	if (!Metadata["stages"].IsArray())
	{
		OutError = TEXT("Invalid Zen shader library Stage array");
		return false;
	}
	OutOutput.StageViews.Reserve(IntCastChecked<int32>(Stages.Num()));
	for (FCbFieldView StageField : Stages)
	{
		FShaderLibraryStageMetadata& Stage = OutOutput.StageViews.AddDefaulted_GetRef();
		Stage.Name = FString(StageField["name"].AsString());
		Stage.FormatName = FName(FString(StageField["format"].AsString()));
		Stage.Destination = FString(StageField["destination"].AsString());
		Stage.ChunkId = StageField["chunk"].AsInt32();
		if (!LoadArchiveState(StageField["state"], Stage.State))
		{
			OutError = TEXT("Invalid Zen shader Stage view");
			return false;
		}
	}
	return true;
}

bool LoadZenShaderLibraryMetadata(FMemoryView RawBytes, FZenShaderLibraryOutput& OutOutput, FString& OutError)
{
	return LoadShaderLibraryMetadata(RawBytes, OutOutput, OutError, true /* bIncludeReusable */);
}

bool LoadZenShaderLibraryStageMetadata(FMemoryView RawBytes, FZenShaderLibraryOutput& OutOutput, FString& OutError)
{
	return LoadShaderLibraryMetadata(RawBytes, OutOutput, OutError, false /* bIncludeReusable */);
}

bool LoadZenShaderLibraryRecords(FMemoryView RawBytes, TMap<FName, FIoHash>& OutRecords, FString& OutError)
{
	OutRecords.Reset();
	OutError.Reset();
	if (ValidateCompactBinary(RawBytes, ECbValidateMode::Default) != ECbValidateError::None)
	{
		OutError = TEXT("Invalid Compact Binary Zen shader library package records");
		return false;
	}
	FCbFieldView Root(RawBytes.GetData());
	if (!Root.IsObject())
	{
		OutError = TEXT("Zen shader library package records must be a Compact Binary object");
		return false;
	}
	const FCbObjectView Records = Root.AsObjectView();
	if (Records["version"].AsUInt32() != RecordsVersion || !Records["packages"].IsArray())
	{
		OutError = TEXT("Incompatible Zen shader library package records");
		return false;
	}
	const FCbArrayView Packages = Records["packages"].AsArrayView();
	OutRecords.Reserve(IntCastChecked<int32>(Packages.Num()));
	for (FCbFieldView Package : Packages)
	{
		const FString Name(Package["package"].AsString());
		const FIoHash Hash = Package["hash"].AsHash();
		if (Name.IsEmpty() || Name.Len() >= NAME_SIZE || Hash.IsZero())
		{
			OutError = TEXT("Invalid Zen shader library package record");
			OutRecords.Reset();
			return false;
		}
		OutRecords.Add(FName(Name), Hash);
	}
	return true;
}

bool BuildZenShaderLibraryOp(const FZenShaderLibraryOutput& Output,
	const FCbObject* PublishedOp, FCbPackage& OutOp, bool& bOutUnchanged, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::BuildLibraryOp);
	TRACE_COUNTER_INCREMENT(ZenShaderOpCandidates);
	OutOp = FCbPackage();
	bOutUnchanged = false;
	OutError.Reset();
	if (Output.ChunkDirectory.IsEmpty())
	{
		OutError = TEXT("A Zen shader library has no directory to name its chunks in");
		return false;
	}
	TArray<uint8> HeaderBytes;
	TArray<FShaderLibraryResourceDescriptor> RuntimeResources;
	if (!BuildRuntimeHeader(Output, HeaderBytes, RuntimeResources, OutError))
	{
		return false;
	}
	const FCbObject Metadata = SerializeMetadata(Output);
	// A library without package records, such as Global, has no records attachment.
	const FCbObject Records = Output.ConsumedPackageRecords.IsEmpty() ? FCbObject() : SerializeRecords(Output.ConsumedPackageRecords);
	const FIoHash HeaderHash = FIoHash::HashBuffer(HeaderBytes.GetData(), HeaderBytes.Num());
	const FIoHash MetadataHash = Metadata.GetHash();
	TSet<FIoHash> RuntimeHashes;
	RuntimeHashes.Reserve(RuntimeResources.Num());
	for (const FShaderLibraryResourceDescriptor& Resource : RuntimeResources) { RuntimeHashes.Add(Resource.RawHash); }
	TSet<FIoHash> Retained = RuntimeHashes;
	Retained.Append(Output.RetainedResources);
	for (const FShaderLibraryResourceDescriptor& Resource : Output.Reusable.SelectedResources) { Retained.Add(Resource.RawHash); }
	for (const FShaderLibraryStageMetadata& View : Output.StageViews)
	{
		for (const FShaderLibraryResourceDescriptor& Resource : View.State.SelectedResources) { Retained.Add(Resource.RawHash); }
	}
	TArray<FIoHash> Additional;
	Additional.Reserve(Retained.Num() - RuntimeHashes.Num());
	for (const FIoHash& Hash : Retained)
	{
		if (!RuntimeHashes.Contains(Hash)) { Additional.Add(Hash); }
	}
	Additional.Sort([](const FIoHash& A, const FIoHash& B) { return FMemory::Memcmp(A.GetBytes(), B.GetBytes(), 20) < 0; });
	TArray<FIoHash> Runtime;
	Runtime.Reserve(RuntimeHashes.Num());
	TMap<FIoHash, uint64> RuntimeSizes;
	RuntimeSizes.Reserve(RuntimeHashes.Num());
	for (const FShaderLibraryResourceDescriptor& Resource : RuntimeResources)
	{
		const uint64 Size = static_cast<uint64>(Output.ResourceHeaderSize) + Resource.CompressedSize;
		if (const uint64* PreviousSize = RuntimeSizes.Find(Resource.RawHash))
		{
			if (*PreviousSize != Size)
			{
				OutError = TEXT("A shared shader resource has inconsistent raw sizes");
				return false;
			}
		}
		else
		{
			RuntimeSizes.Add(Resource.RawHash, Size);
		}
	}
	for (const FIoHash& Hash : RuntimeHashes) { Runtime.Add(Hash); }
	Runtime.Sort([](const FIoHash& A, const FIoHash& B) { return FMemory::Memcmp(A.GetBytes(), B.GetBytes(), 20) < 0; });
	FCbWriter Writer;
	Writer.BeginObject();
	const FString Key = MakeZenShaderLibraryOpKey(Output.LibraryName, Output.FormatName);
	const FIoChunkId LibraryChunkId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(Output.LibraryName, Output.FormatName);
	Writer << "key" << Key;
	Writer << "type" << "ShaderLibrary";
	Writer << "version" << uint32(1);
	Writer << "library" << Output.LibraryName;
	Writer << "format" << Output.FormatName.ToString();
	Writer.AddBinaryAttachment("header", HeaderHash);
	Writer.AddBinaryAttachment("metadata", MetadataHash);
	if (Records)
	{
		Writer.AddBinaryAttachment("records", Records.GetHash());
	}
	// See FZenShaderLibraryOutput::ChunkDirectory. .ushaderbytecode is the format of a shader archive, not of a chunk.
	FString ArchiveName = Output.LibraryName;
	ArchiveName.RemoveFromEnd(TEXT("/"));
	const FString ChunkName = FString::Printf(TEXT("%s/ShaderArchive-%s-%s"), *Output.ChunkDirectory,
		*FPaths::GetCleanFilename(ArchiveName), *Output.FormatName.ToString());
	Writer.BeginArray("bulkdata");
	Writer.BeginObject();
	Writer << "id" << LibraryChunkId;
	Writer << "rawsize" << uint64(HeaderBytes.Num());
	Writer.AddBinaryAttachment("data", HeaderHash);
	Writer << "filename" << ChunkName + TEXT(".ushaderheader");
	Writer.EndObject();
	for (const FIoHash& Hash : Runtime)
	{
		const FIoChunkId ResourceChunkId = GetRawResourceChunkId(LibraryChunkId, Hash);
		Writer.BeginObject();
		Writer << "id" << ResourceChunkId;
		Writer << "rawsize" << RuntimeSizes.FindChecked(Hash);
		Writer.AddBinaryAttachment("data", Hash);
		Writer << "filename" << FString::Printf(TEXT("%s/%s.ushaderresource"), *ChunkName, *LexToString(ResourceChunkId));
		Writer.EndObject();
	}
	Writer.EndArray();
	Writer.BeginArray("resources");
	for (const FIoHash& Hash : Additional) { Writer.AddBinaryAttachment(Hash); }
	Writer.EndArray();
	Writer.EndObject();
	FCbObject Candidate = Writer.Save().AsObject();
	TRACE_COUNTER_SET(ZenShaderOpLastRetainedResourceHashes, Retained.Num());
	const FIoHash OutputHash = Candidate.GetHash();
	const FIoHash PublishedOutputHash = PublishedOp
		? (*PublishedOp)["build"]["output"].AsHash()
		: FIoHash();
	const bool bSameOutput = PublishedOp && PublishedOutputHash == OutputHash;
	if (bSameOutput && (*PublishedOp)["build"]["recipe"].AsUInt32() == ZenShaderLibraryInputRecipe &&
		(*PublishedOp)["build"]["inputs"].AsHash() == Output.InputHash)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::UnchangedLibraryOp);
		TRACE_COUNTER_INCREMENT(ZenShaderOpUnchanged);
		bOutUnchanged = true;
		return true;
	}
	Writer.Reset();
	Writer.BeginObject();
	for (FCbFieldView Field : Candidate) { Writer.AddField(Field.GetName(), Field); }
	Writer.BeginObject("build");
	Writer << "recipe" << ZenShaderLibraryInputRecipe;
	Writer << "inputs" << Output.InputHash;
	Writer << "output" << OutputHash;
	Writer.EndObject();
	Writer.EndObject();
	Candidate = Writer.Save().AsObject();
	if (bSameOutput)
	{
		TRACE_COUNTER_INCREMENT(ZenShaderOpInputRefresh);
		OutOp.SetObject(MoveTemp(Candidate));
		return true; // Refresh only the referencing body; all output attachments are unchanged.
	}
	TRACE_COUNTER_INCREMENT(ZenShaderOpChanged);
	TRACE_CPUPROFILER_EVENT_SCOPE(ZenShaders::PrepareChangedAttachments);
	const FCompressedBuffer HeaderBody = CompressDerived(
		FCompositeBuffer(FSharedBuffer::Clone(HeaderBytes.GetData(), HeaderBytes.Num())));
	const FCompressedBuffer MetadataBody = CompressDerived(Metadata.GetBuffer());
	if (!HeaderBody || !MetadataBody || HeaderBody.GetRawHash() != HeaderHash || MetadataBody.GetRawHash() != MetadataHash)
	{
		OutError = TEXT("Failed to compress Zen shader library header or metadata");
		return false;
	}
	OutOp.SetObject(MoveTemp(Candidate));
	OutOp.AddAttachment(FCbAttachment(HeaderBody));
	OutOp.AddAttachment(FCbAttachment(MetadataBody));
	if (Records)
	{
		const FCompressedBuffer RecordsBody = CompressDerived(Records.GetBuffer());
		if (!RecordsBody || RecordsBody.GetRawHash() != Records.GetHash())
		{
			OutError = TEXT("Failed to compress Zen shader library package records");
			OutOp = FCbPackage();
			return false;
		}
		OutOp.AddAttachment(FCbAttachment(RecordsBody));
	}
	TArray<FIoHash> ReadyHashes;
	ReadyHashes.Reserve(Output.ReadyResources.Num());
	for (const auto& Pair : Output.ReadyResources)
	{
		if (Retained.Contains(Pair.Key)) { ReadyHashes.Add(Pair.Key); }
	}
	// FCbPackage keeps attachments sorted by hash; ordered insertion avoids shifting the array per resource.
	ReadyHashes.Sort();
	[[maybe_unused]] uint64 PreparedResourceBytes = 0;
	for (const FIoHash& Hash : ReadyHashes)
	{
		// Wrap the complete original resource only for changed publication. None
		// preserves its bytes and raw CAS identity; it never recompresses code.
		FCompressedBuffer Ready = FCompressedBuffer::Compress(Output.ReadyResources.FindChecked(Hash),
			ECompressedBufferCompressor::NotSet, ECompressedBufferCompressionLevel::None);
		if (!Ready || Ready.GetRawHash() != Hash)
		{
			OutError = TEXT("Ready shader resource does not match its original RawHash");
			OutOp = FCbPackage();
			return false;
		}
		PreparedResourceBytes += Ready.GetRawSize();
		OutOp.AddAttachment(FCbAttachment(MoveTemp(Ready)));
	}
	TRACE_COUNTER_ADD(ZenShaderOpReadyResourcesPrepared, ReadyHashes.Num());
	TRACE_COUNTER_ADD(ZenShaderOpReadyResourceRawBytesPrepared, PreparedResourceBytes);
	return true;
}
