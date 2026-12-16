// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderCodeArchive.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "ProfilingDebugging/MiscTrace.h"
#include "Misc/CoreDelegatesInternal.h"
#include "IShaderRuntimeMaterializer.h"
#include "ShaderRuntimeColumnGroup.h"
#include "ShaderRuntimeStats.h"
#include "ShaderLibrary/ShaderMaterializationTableRegistry.h"
#include "ShaderRuntimeRegistry.h"
#include "Async/ParallelFor.h"
#include "Compression/OodleDataCompression.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/MemStack.h"
#include "Misc/ScopeRWLock.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "RHI.h"
#include "RenderUtils.h"
#include "RHICommandList.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCompilerCore.h"
#include "ShaderCore.h"
#include "ShaderPreloadMissStatsPrivate.h"
#include "ShaderRuntimeCommon.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "ShaderLibrary/ShaderLibraryInstance.h"
#include "ShaderLibrary/ZenShaderCodeArchive.h"
#include "ShaderLibrary/ZenShaderLibraryFormat.h"
#include "Stats/Stats.h"
#include "Serialization/StaticMemoryReader.h"
#include "ProfilingDebugging/IoStoreTrace.h"
#include "IO/IoDispatcherBackend.h"
#include "IO/IoDispatcherInternal.h"

#if WITH_EDITORONLY_DATA
#include "Algo/Sort.h"
#include "Misc/Optional.h"
#include "Misc/StringBuilder.h"
#include "Serialization/CompactBinarySerialization.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Templates/Greater.h"
#endif

#if UE_SCA_VISUALIZE_SHADER_USAGE
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#endif // UE_SCA_VISUALIZE_SHADER_USAGE

int32 GShaderCodeLibraryAsyncLoadingPriority = int32(AIOP_Normal);
static FAutoConsoleVariableRef CVarShaderCodeLibraryAsyncLoadingPriority(
	TEXT("r.ShaderCodeLibrary.DefaultAsyncIOPriority"),
	GShaderCodeLibraryAsyncLoadingPriority,
	TEXT(""),
	ECVF_Default
);

int32 GShaderCodeLibraryAsyncLoadingAllowDontCache = 0;
static FAutoConsoleVariableRef CVarShaderCodeLibraryAsyncLoadingAllowDontCache(
	TEXT("r.ShaderCodeLibrary.AsyncIOAllowDontCache"),
	GShaderCodeLibraryAsyncLoadingAllowDontCache,
	TEXT(""),
	ECVF_Default
);

int32 GShaderCodeLibraryVisualizeShaderUsage = 0;
static FAutoConsoleVariableRef CVarShaderCodeLibraryVisualizeShaderUsage(
	TEXT("r.ShaderCodeLibrary.VisualizeShaderUsage"),
	GShaderCodeLibraryVisualizeShaderUsage,
	TEXT("If 1, a bitmap with the used shaders (for each shader library chunk) will be saved at the exit. Works in standalone games only."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

int32 GShaderCodeLibraryMaxShaderGroupSize = 1024 * 1024;	// decompressing 1MB of shaders takes about 0.1ms on PC (TR 3970x, Oodle Mermaid6).
static FAutoConsoleVariableRef CVarShaderCodeLibraryMaxShaderGroupSize(
	TEXT("r.ShaderCodeLibrary.MaxShaderGroupSize"),
	GShaderCodeLibraryMaxShaderGroupSize,
	TEXT("Max (uncompressed) size of a group of shaders to be compressed/decompressed together.")
	TEXT("If a group exceeds it, it will be evenly split into subgroups which strive to not exceed it. However, if a shader group is down to one shader and still exceeds the limit, the limit will be ignored."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

float GShaderCodeLibraryMaxShaderPreloadWaitTime = 0.001f;
static FAutoConsoleVariableRef CVarShaderCodeLibraryMaxShaderPreloadWaitTime(
	TEXT("r.ShaderCodeLibrary.MaxShaderPreloadWaitTime"),
	GShaderCodeLibraryMaxShaderPreloadWaitTime,
	TEXT("If we wait on shader preloads longer than this amount of seconds, we will log it as a warning."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

static constexpr const TCHAR* GShaderCodeLibraryFallbackSuffix = TEXT("Fallback");

inline constexpr float GShaderCodeLibraryCacheTickSeconds = 1.0f;

static TAutoConsoleVariable<int32> CVarShaderCodeLibraryColumnStateCacheMB(
	TEXT("r.ShaderCodeLibrary.ColumnStateCache.SizeMB"),
	4,
	TEXT("Reader state cache per shader library in megabytes"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarShaderCodeLibraryDecodedGroupCacheMB(
	TEXT("r.ShaderCodeLibrary.DecodedGroupCache.SizeMB"),
	0,
	TEXT("Decoded group cache per shader library in megabytes, zero decodes per creation"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarShaderCodeLibraryDecodedGroupCacheTargetMB(
	TEXT("r.ShaderCodeLibrary.DecodedGroupCache.TargetMB"),
	9,
	TEXT("Decoded group cache target per shader library in megabytes"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarShaderCodeLibraryColumnStateCacheTargetMB(
	TEXT("r.ShaderCodeLibrary.ColumnStateCache.TargetMB"),
	4,
	TEXT("Reader state cache target per shader library in megabytes"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<float> CVarShaderCodeLibraryCacheTrimSeconds(
	TEXT("r.ShaderCodeLibrary.GroupCaches.TrimSeconds"),
	30.0f,
	TEXT("Seconds between trims of the group caches to their targets"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<float> CVarShaderCodeLibraryCacheExpireSeconds(
	TEXT("r.ShaderCodeLibrary.GroupCaches.ExpireSeconds"),
	240.0f,
	TEXT("Seconds unused after which a decoded group or reader state is dropped"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarShaderCodeLibraryUseFallbackLibraries(
	TEXT("r.ShaderCodeLibrary.UseFallbackLibraries"),
	false,
	TEXT("Open the untouched fallback twin of a dematerialized shader library instead of the library"),
	ECVF_ReadOnly
);

int32 GPreloadShaderPriority = 2;
static FAutoConsoleVariableRef CVarPreloadShaderPriority(
	TEXT("r.PreloadShaderPriority"),
	GPreloadShaderPriority,
	TEXT("Change PreloadShaderGroup I/O priority.\n")
	TEXT("0-Min\n")
	TEXT("1-Low\n")
	TEXT("2-Medium (Default)\n")
	TEXT("3-High\n")
	TEXT("4-Max\n"),
	ECVF_Default
);

#if !UE_BUILD_SHIPPING
float GShaderCodeLibraryOptionalShaderFailChance = 0.0f;
static FAutoConsoleVariableRef CVarShaderCodeLibraryOptionalShaderFailChance(
	TEXT("r.ShaderCodeLibrary.OptionalShaderFailChance"),
	GShaderCodeLibraryOptionalShaderFailChance,
	TEXT("Chance (0.0-1.0) of artificially failing creation of any optional (bRequired=false) shader, to test failure handling"),
	ECVF_Default
);
#endif

int32 GetShaderCodeArchivePriority()
{
	switch (GPreloadShaderPriority)
	{
		case 4:
			return IoDispatcherPriority_Max;
		case 3:
			return IoDispatcherPriority_High;
		case 1:
			return IoDispatcherPriority_Low;
		case 0:
			return IoDispatcherPriority_Min;
		default:
			return IoDispatcherPriority_Medium;
	}
}

#if RHI_RAYTRACING	// this function is only needed to check if we need to avoid excluding raytracing shaders
namespace
{
	bool IsCreateShadersOnLoadEnabled()
	{
		static IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CreateShadersOnLoad"));
		return CVar && CVar->GetInt() != 0;
	}
}
#endif // RHI_RAYTRACING

int32 FSerializedShaderArchive::FindShaderMapWithKey(const FShaderHash& Hash, uint32 Key) const
{
	for (uint32 Index = ShaderMapHashTable.First(Key); ShaderMapHashTable.IsValid(Index); Index = ShaderMapHashTable.Next(Index))
	{
		if (ShaderMapHashes[Index] == Hash)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

int32 FSerializedShaderArchive::FindShaderMap(const FShaderHash& Hash) const
{
	const uint32 Key = GetTypeHash(Hash);
	return FindShaderMapWithKey(Hash, Key);
}

#if !USE_MMAPPED_SHADERARCHIVE
bool FSerializedShaderArchive::FindOrAddShaderMapNonEditorInternal(const FShaderHash& Hash, int32& OutIndex)
{
	const uint32 Key = GetTypeHash(Hash);
	int32 Index = FindShaderMapWithKey(Hash, Key);
	bool bAdded = Index == INDEX_NONE;
	if (bAdded)
	{
		Index = ShaderMapHashes.Add(Hash);
		ShaderMapEntries.AddDefaulted();
		check(ShaderMapEntries.Num() == ShaderMapHashes.Num());
		ShaderMapHashTable.Add(Key, Index);
	}
	OutIndex = Index;
	return bAdded;
}

#if WITH_EDITORONLY_DATA
bool FSerializedShaderArchive::FindOrAddShaderMapEditor(const FShaderHash& Hash, int32& OutIndex,
	const FShaderMapAssetPaths* AssociatedAssets, ECookShaderLibrarySource CookSource)
{
	// Temporary, selected-package diagnostic; no output file I/O under archive locks.
	static const TArray<FString> ParityFilters = []
	{
		FString S; FParse::Value(FCommandLine::Get(), TEXT("ShaderParityAssets="), S);
		TArray<FString> Values; S.ParseIntoArray(Values, TEXT(";"));
		if (!Values.IsEmpty()) { TRACE_BOOKMARK(TEXT("ShaderParity.Ready associations")); }
		return Values;
	}();
	auto TraceParityAssociations = [&](const TCHAR* Phase)
	{
		if (ParityFilters.IsEmpty() || !AssociatedAssets) { return; }
		for (FName Asset : *AssociatedAssets)
		{
			const FString Name = Asset.ToString();
			if (!ParityFilters.ContainsByPredicate([&Name](const FString& F) { return Name.Contains(F, ESearchCase::IgnoreCase); })) { continue; }
			const FShaderMapAssetAssociations::FAssociatedAssetData* Data = ShaderMapAssetAssociations.FindAsset(Asset);
			FString Maps;
			if (Data) { for (const FShaderHash& Map : Data->ShaderMaps) { Maps += Map.ToString() + TEXT(";"); } }
			TRACE_BOOKMARK(TEXT("ShaderParity.Association phase=%s archive=%p asset=%s incomingMap=%s source=%d exists=%d latest=%d oplog=%d stage=%d maps=%s"),
				Phase, this, *Name, *Hash.ToString(), static_cast<int32>(CookSource), Data != nullptr,
				Data ? static_cast<int32>(Data->LatestSource) : -1,
				Data ? Data->bReferencedByOplog : false, Data ? Data->bReferencedByStaging : false, *Maps);
		}
	};
	TraceParityAssociations(TEXT("merge.before"));
	const bool bResult = FindOrAddShaderMapNonEditorInternal(Hash, OutIndex);

	FShaderMapAssetPaths AssociatedAssetsProxy;
	if (!AssociatedAssets || AssociatedAssets->IsEmpty())
	{
		UE_LOGF(LogShaderLibrary, Error,
			"FindOrAddShaderMapEditor must be called with non-empty AssociatedAssets using the ShaderMap. "
			"ShaderMaps without assets will be pruned. Pass NAME_None for ShaderMaps that are re-added on every cook. "
			"Hash %ls is being assigned to NAME_None and will be pruned next cook.",
			*Hash.ToString());
		AssociatedAssetsProxy.Add(NAME_None);
		AssociatedAssets = &AssociatedAssetsProxy;
	}

	for (FName Asset : *AssociatedAssets)
	{
		FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = ShaderMapAssetAssociations.FindAsset(Asset);
		if (AssetData)
		{
			if (UE::ShaderLibrary::Private::bIncrementalCookPruningEnabled)
			{
				// When loading ShaderArchive data from a previous cook, if we have recooked the Asset and
				// already have data from the current cook, do not add the stale references.
				if (CookSource >= ECookShaderLibrarySource::PreviousIncremental
					&& AssetData->LatestSource < ECookShaderLibrarySource::PreviousIncremental)
				{
					continue;
				}
				// When recooking an asset, the first time we add a ShaderMap for it remove any Assets added from a
				// previous cook.
				if (CookSource == ECookShaderLibrarySource::CurrentCook
					&& AssetData->LatestSource >= ECookShaderLibrarySource::PreviousIncremental)
				{
					ShaderMapAssetAssociations.RemoveAsset(Asset);
					// Add the current ShaderMap to ShaderMapAssetAssociations.
					AssetData = &ShaderMapAssetAssociations.FindOrAddAsset(Asset, Hash);
				}
				else
				{
					// We keep both the previous and current ShaderMap in ShaderMapAssetAssociations, so add the current
					// ShaderMap to the existing ShaderMaps.
					ShaderMapAssetAssociations.FindOrAddAsset(Asset, Hash);
				}
			}
			else
			{
				// We keep both the previous and current ShaderMap in ShaderMapAssetAssociations, so add the current
				// ShaderMap to the existing ShaderMaps.
				ShaderMapAssetAssociations.FindOrAddAsset(Asset, Hash);
			}

			// Report the lower of previous and current source as the current source; lower sources are newer
			// and we report the newest.
			AssetData->MergeSource(CookSource);
		}
		else if (Asset.IsNone() && UE::ShaderLibrary::Private::bIncrementalCookPruningEnabled
			&& CookSource >= ECookShaderLibrarySource::PreviousIncremental)
		{
			// ShaderMaps that are associated with asset name NAME_None have a contract that they are never loaded from
			// incremental and instead are always added in every cook. Add support to enforce this contract in the case
			// that some shaders previously existed for NAME_None but in the current cook they were not added. We need
			// to not add the stale references in that case.
			continue;
		}
		else
		{
			// Add the new Asset to ShaderMapAssetAssociations with the current ShaderMap.
			ShaderMapAssetAssociations.FindOrAddAsset(Asset, Hash).LatestSource = CookSource;
		}
	}

	TraceParityAssociations(TEXT("merge.after"));
	return bResult;
}
#else // WITH_EDITOR
bool FSerializedShaderArchive::FindOrAddShaderMapNonEditor(const FShaderHash& Hash, int32& OutIndex)
{
	return FindOrAddShaderMapNonEditorInternal(Hash, OutIndex);
}
#endif // #else !WITH_EDITOR

#endif // !USE_MMAPPED_SHADERARCHIVE

int32 FSerializedShaderArchive::FindShaderWithKey(const FShaderHash& Hash, uint32 Key) const
{
	for (uint32 Index = ShaderHashTable.First(Key); ShaderHashTable.IsValid(Index); Index = ShaderHashTable.Next(Index))
	{
		if (ShaderHashes[Index] == Hash)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

int32 FSerializedShaderArchive::FindShader(const FShaderHash& Hash) const
{
	const uint32 Key = GetTypeHash(Hash);
	return FindShaderWithKey(Hash, Key);
}

#if !USE_MMAPPED_SHADERARCHIVE
bool FSerializedShaderArchive::FindOrAddShader(const FShaderHash& Hash, int32& OutIndex)
{
	const uint32 Key = GetTypeHash(Hash);
	OutIndex = FindShaderWithKey(Hash, Key);
	if (OutIndex == INDEX_NONE)
	{
		OutIndex = ShaderHashes.Add(Hash);
		ShaderEntries.AddDefaulted();
		check(ShaderEntries.Num() == ShaderHashes.Num());
		ShaderHashTable.Add(Key, OutIndex);
#if WITH_EDITORONLY_DATA
		ShaderTypes.AddDefaulted();
		checkf(ShaderTypes.Num() == ShaderEntries.Num(), TEXT("Mismatch in number of shader (%d) and shader type (%d) entries when adding shader to archive"), ShaderEntries.Num(), ShaderTypes.Num());
#endif
		return true;
	}

	return false;
}

void FSerializedShaderArchive::RemoveLastAddedShader()
{
	check(!ShaderEntries.IsEmpty() && ShaderEntries.Num() == ShaderHashes.Num());
	int32 ShaderIndex = ShaderEntries.Num() - 1;
	const uint32 Key = GetTypeHash(ShaderHashes[ShaderIndex]);
	ShaderHashTable.Remove(Key, ShaderIndex);
	ShaderHashes.RemoveAt(ShaderIndex);
	ShaderEntries.RemoveAt(ShaderIndex);
#if WITH_EDITORONLY_DATA
	ShaderTypes.RemoveAt(ShaderIndex);
	checkf(ShaderTypes.Num() == ShaderEntries.Num(), TEXT("Mismatch in number of shader (%d) and shader type (%d) entries when removing last added shader from archive"), ShaderEntries.Num(), ShaderTypes.Num());
#endif
}

void FSerializedShaderArchive::AddShaderPipelineUsage(int32 ShaderIndex, EShaderPipelineUsageFlags PipelineUsage)
{
	ShaderEntries[ShaderIndex].AddPipelineUsage(PipelineUsage);
}

#if WITH_EDITORONLY_DATA
FCbWriter& operator<<(FCbWriter& Writer, const FSerializedShaderArchive& Archive)
{
	TArray64<uint8> SerializedBytes;
	{
		FMemoryWriter64 SerializeArchive(SerializedBytes);
		const_cast<FSerializedShaderArchive&>(Archive).Serialize(SerializeArchive);
	}

	checkf(Archive.ShaderTypes.Num() == Archive.ShaderEntries.Num(), TEXT("Mismatch in number of shader (%d) and shader type (%d) entries when serializing shader archive"), Archive.ShaderEntries.Num(), Archive.ShaderTypes.Num());

	Writer.BeginObject();
	{
		Writer << "SerializedBytes";
		Writer.AddBinary(FMemoryView(SerializedBytes.GetData(), SerializedBytes.Num()));
		SerializedBytes.Empty();

		// Serialize is meant for runtime fields only, so copy the editor-only fields separately
		Writer.BeginArray("ShaderMapAssetAssociations");
		for (const TPair<FName, FShaderMapAssetAssociations::FAssociatedAssetData>& Pair : Archive.ShaderMapAssetAssociations.ViewAssets())
		{
			Writer.BeginArray();
			Writer << Pair.Key;
			Writer << (uint8)Pair.Value.LatestSource;
			Writer << Pair.Value.ShaderMaps;
			Writer.EndArray();
		}
		Writer.EndArray();

		Writer.BeginArray("ShaderTypes");
		for (const FSerializedShaderArchive::FShaderTypeHashes& SingleShaderTypes : Archive.ShaderTypes)
		{
			Writer.BeginArray();
			for (uint64 ShaderTypeHash : SingleShaderTypes.Data)
			{
				Writer << ShaderTypeHash;
			}
			Writer.EndArray();
		}
		Writer.EndArray();
	}
	Writer.EndObject();
	return Writer;
}

bool LoadFromCompactBinary(FCbFieldView Field, FSerializedShaderArchive& OutArchive)
{
	FMemoryView SerializedBytes = Field["SerializedBytes"].AsBinaryView();
	{
		FMemoryReaderView SerializeArchive(SerializedBytes);
		OutArchive.Serialize(SerializeArchive);
		if (SerializeArchive.IsError())
		{
			OutArchive = FSerializedShaderArchive();
			return false;
		}
	}

	bool bOk = true;
	{
		FCbFieldView ShaderCodeToAssetsField = Field["ShaderCodeToAssets"];
		if (ShaderCodeToAssetsField.AsArrayView().Num() > 0)
		{
			// Legacy field, no longer supported
			OutArchive = FSerializedShaderArchive();
			return false;
		}
	}

	{

		FCbFieldView ShaderMapAssetAssociationsField = Field["ShaderMapAssetAssociations"];
		int32 NumAssets = ShaderMapAssetAssociationsField.AsArrayView().Num() / 2;
		bOk = !ShaderMapAssetAssociationsField.HasError() && bOk;
		OutArchive.ShaderMapAssetAssociations.ReserveAssets(NumAssets);

		for (FCbFieldView AssetFieldIter : ShaderMapAssetAssociationsField)
		{
			FCbArrayView AssetField = AssetFieldIter.AsArrayView();
			if (AssetField.Num() < 3)
			{
				bOk = false;
				continue;
			}
			FCbFieldViewIterator ArrayIter = AssetField.CreateViewIterator();
			FName AssetName;
			TArray<FShaderHash> ShaderMaps;
			ShaderCodeArchive::ECookShaderLibrarySource LatestSource = ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook;
			bOk = LoadFromCompactBinary(*ArrayIter++, AssetName) && bOk;
			uint8 LatestSourceInt = 0xFF;
			if (LoadFromCompactBinary(*ArrayIter++, LatestSourceInt)
				&& LatestSourceInt >= (uint8)ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook
				&& LatestSourceInt <= (uint8)ShaderCodeArchive::ECookShaderLibrarySource::PreviousIncremental)
			{
				LatestSource = (ShaderCodeArchive::ECookShaderLibrarySource)LatestSourceInt;
			}
			else
			{
				bOk = false;
			}
			bOk = LoadFromCompactBinary(*ArrayIter++, ShaderMaps) && bOk;
			if (bOk && ShaderMaps.Num() > 0)
			{
				FShaderMapAssetAssociations::FAssociatedAssetData* AssetData;
				AssetData = &OutArchive.ShaderMapAssetAssociations.FindOrAddAsset(AssetName, ShaderMaps[0]);
				AssetData->LatestSource = LatestSource;
				for (int32 Index = 1; Index < ShaderMaps.Num(); ++Index)
				{
					OutArchive.ShaderMapAssetAssociations.FindOrAddAsset(AssetName, ShaderMaps[Index]);
				}
			}
		}
	}

	{
		FCbFieldView ShaderTypesField = Field["ShaderTypes"];
		bOk = !ShaderTypesField.HasError() && bOk;
		OutArchive.ShaderTypes.Empty(ShaderTypesField.AsArrayView().Num());
		FCbFieldViewIterator It = ShaderTypesField.CreateViewIterator();
		while (It)
		{
			bOk = !It->HasError() && bOk;
			FSerializedShaderArchive::FShaderTypeHashes& ShaderTypeHashes = OutArchive.ShaderTypes.AddDefaulted_GetRef();
			FCbArrayView ArrayView = It.AsArrayView();
			ShaderTypeHashes.Data.Reserve(ArrayView.Num());
			for (FCbFieldViewIterator ArrayIt = It.AsArrayView().CreateViewIterator(); ArrayIt; ++ArrayIt)
			{
				ShaderTypeHashes.Data.Add(ArrayIt.AsUInt64());
			}
			It++;
		}

		checkf(OutArchive.ShaderTypes.Num() == OutArchive.ShaderEntries.Num(), 
			TEXT("Mismatch in number of shader (%d) and shader type (%d) entries when loading shader archive from compact binary"),
			OutArchive.ShaderEntries.Num(), 
			OutArchive.ShaderTypes.Num());
	}

	return bOk;
}
#endif //WITH_EDITORONLY_DATA
#endif //!USE_MMAPPED_SHADERARCHIVE


#if UE_SCA_VISUALIZE_SHADER_USAGE
void FShaderUsageVisualizer::Initialize(const int32 InNumShaders)
{
	FScopeLock Lock(&VisualizeLock);
	NumShaders = InNumShaders;
}

void FShaderUsageVisualizer::SaveShaderUsageBitmap(const FString& Name, EShaderPlatform ShaderPlatform)
{
	if (GShaderCodeLibraryVisualizeShaderUsage)
	{
		if (NumShaders)
		{
			if (IImageWrapperModule* ImageWrapperModule = FModuleManager::Get().GetModulePtr<IImageWrapperModule>(TEXT("ImageWrapper")))
			{
				if (TSharedPtr<IImageWrapper> PNGImageWrapper = ImageWrapperModule->CreateImageWrapper(EImageFormat::PNG))
				{
					UE_LOGF(LogShaderLibrary, Log, "Creating shader usage bitmap for archive %ls (NumShaders: %d, preloaded %d, created %d)", *Name, NumShaders, PreloadedShaders.Num(), CreatedShaders.Num());

					// find a value close to sqrt(NumShaders)
					int32 ImageDimension = static_cast<int32>(FMath::Sqrt(static_cast<float>(NumShaders))) + 1;
					TArray<FColor> ShaderUsageBitmap;
					ShaderUsageBitmap.Reserve(ImageDimension * ImageDimension);

					// map legend:
					FColor UnusedShaderColor(128, 128, 128);	// unused shaders - this is the majority of the bitmap content
					FColor PreloadedShaderColor(192, 192, 192);	// preloaded shaders - including those that weren't explicitly so, but they happened to be grouped with shaders we needed
					FColor ExplicitlyPreloadedShaderColor(0, 255, 0);	// shaders we explicitly wanted to preload - they can become the majority under certain circumstances. Pure white can blend with some viewer's background
					FColor PreloadedAndDecompressedShaderColor(0, 0, 255);	// shaders that we wanted to preload and that got decompressed (as part of the creating them or their neighbor in group)
					FColor NotPreloadedButDecompressedShaderColor(255, 0, 0);	// shaders that we decompressed just because they were grouped together with others. We did not want to preload them at all.
					FColor CreatedShaderColor(255, 255, 255);	// created shaders - in practice, always few and far between. Blue is more noticeable on a largely bright background than magenta

					for (int32 Idx = 0; Idx < NumShaders; ++Idx)
					{
						ShaderUsageBitmap.Add(UnusedShaderColor);
					}
					// the rest can be zero/transparent
					ShaderUsageBitmap.AddZeroed(ImageDimension * ImageDimension - NumShaders);
					check(ShaderUsageBitmap.Num() == ImageDimension * ImageDimension);

					{
						// in case this ever gets called runtime
						FScopeLock Lock(&VisualizeLock);

						// fill preloaded ones first
						for (int32 ShaderIdx : PreloadedShaders)
						{
							ShaderUsageBitmap[ShaderIdx] = PreloadedShaderColor;
						}

						// explicitly preloaded shaders
						for (int32 ShaderIdx : ExplicitlyPreloadedShaders)
						{
							ShaderUsageBitmap[ShaderIdx] = ExplicitlyPreloadedShaderColor;
						}

						// fill decompressed ones, but mark up those that we didn't ask to preload differently
						for (int32 ShaderIdx : DecompressedShaders)
						{
							bool bShaderWasRequestedToBePreloaded = ExplicitlyPreloadedShaders.Contains(ShaderIdx);
							ShaderUsageBitmap[ShaderIdx] = bShaderWasRequestedToBePreloaded ? PreloadedAndDecompressedShaderColor : NotPreloadedButDecompressedShaderColor;
						}

						for (int32 ShaderIdx : CreatedShaders)
						{
							ShaderUsageBitmap[ShaderIdx] = CreatedShaderColor;
						}
					}

					bool bSet = PNGImageWrapper->SetRaw(ShaderUsageBitmap.GetData(), ShaderUsageBitmap.Num() * sizeof(FColor),
						ImageDimension, ImageDimension, ERGBFormat::BGRA, 8);

					if (bSet)
					{
						TArray64<uint8> CompressedData = PNGImageWrapper->GetCompressed(100);

						const FString Filename = FString::Printf(TEXT("%s_%s_RuntimeShaderUsage_%s.png"), *Name, *LexToString(ShaderPlatform), *FDateTime::Now().ToString());
						const FString SaveDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Profiling"));
						const FString FilePath = FPaths::Combine(SaveDir, Filename);

						if (!FFileHelper::SaveArrayToFile(CompressedData, *FilePath))
						{
							UE_LOGF(LogShaderLibrary, Warning, "Couldn't write shader usage bitmap %ls", *FilePath);
						}
						else
						{
							UE_LOGF(LogShaderLibrary, Log, "Saved shader usage bitmap %ls. Legend: shaders not loaded from disk - dark grey, loaded to RAM explicitly - green, loaded as part of their compressed group - bright grey, decompressed: blue if they were loaded explicitly, red if just because they were a part of the group. Actually created shaders - white", 
								*FilePath);
						}
					}
					else
					{
						UE_LOGF(LogShaderLibrary, Warning, "Error creating shader usage bitmap for archive %ls (NumShaders: %d, preloaded %d, created %d) - cannot create a PNG image", *Name, NumShaders, PreloadedShaders.Num(), CreatedShaders.Num());
					}
				}
				else
				{
					UE_LOGF(LogShaderLibrary, Warning, "Couldn't create shader usage bitmap for archive %ls (NumShaders: %d, preloaded %d, created %d) - cannot create ImageWrapper for PNG format", *Name, NumShaders, PreloadedShaders.Num(), CreatedShaders.Num());
				}
			}
			else
			{
				UE_LOGF(LogShaderLibrary, Warning, "Couldn't create shader usage bitmap for archive %ls (NumShaders: %d, preloaded %d, created %d) - no ImageWrapper module", *Name, NumShaders, PreloadedShaders.Num(), CreatedShaders.Num());
			}
		}
	}
}
#endif


static FString GetDecompressionFailureExtraMessage()
{
	FString Brand = FPlatformMisc::GetCPUBrand();

	// most common offender is 13900K
	//	also seems to be a problem on 14900K and maybe 12900K
	//	not sure if 700K is affected
	// don't try to filter the brand string, just always log it if we hit a fatal error
	#if 0
	bool Is900K =
	 ( Brand.Find(TEXT("900K")) != INDEX_NONE ) ||
	 ( Brand.Find(TEXT("900-K")) != INDEX_NONE ) ||
	 ( Brand.Find(TEXT("900 K")) != INDEX_NONE );

	if ( ! Is900K )
	{
		return FString();
	}
	#endif

	return FString::Printf(TEXT("The CPU (%s) may be unstable; for details see http://www.radgametools.com/oodleintel.htm"),*Brand);
}

void ShaderCodeArchive::DecompressShaderWithOodle(uint8* OutDecompressedShader, int64 UncompressedSize, const uint8* CompressedShaderCode, int64 CompressedSize)
{
	// Iostore always compresses with Oodle.
	bool bSucceed = FCompression::UncompressMemory(NAME_Oodle, OutDecompressedShader, UncompressedSize, CompressedShaderCode, CompressedSize);
	if (!bSucceed)
	{
		UE_LOGF(LogShaderLibrary, Fatal, "ShaderCodeArchive::DecompressShader(): Could not decompress shader with Oodle. %ls",
			*GetDecompressionFailureExtraMessage());
	}
}

namespace
{
	void DecompressShadergroupWithOodleAndExtraLogging(
			const int32 GroupIndex, const FIoChunkId& GroupHash, FIoStoreShaderGroupEntry& Entry, const int32 ShaderIndex, const uint64 ShaderInGroupIndex, const FShaderHash& ShaderHash, 
			uint8* OutDecompressedShader, int64 UncompressedSize, const uint8* CompressedShaderCode, int64 CompressedSize)
	{
		bool bSucceed = FCompression::UncompressMemory(NAME_Oodle, OutDecompressedShader, UncompressedSize, CompressedShaderCode, CompressedSize);
		if (!bSucceed)
		{
			UE_LOGF(LogShaderLibrary, Fatal, "DecompressShaderWithOodleAndExtraLogging(): Could not decompress shader group with Oodle. Group Index: %d Group IoStoreHash:%ls Group NumShaders: %d Shader Index: %d Shader In-group Index: %" UINT64_FMT " Shader Hash: %ls. %ls",
				GroupIndex,
				*LexToString(GroupHash),
				Entry.NumShaders,
				ShaderIndex,
				ShaderInGroupIndex,
				*LexToString(ShaderHash),
				*GetDecompressionFailureExtraMessage()
				);
		}
	}
}

bool ShaderCodeArchive::CompressShaderWithOodle(uint8* OutCompressedShader, int64& OutCompressedSize, const uint8* InUncompressedShaderCode, int64 InUncompressedSize, FOodleDataCompression::ECompressor InOodleCompressor, FOodleDataCompression::ECompressionLevel InOodleLevel)
{
	if (OutCompressedShader)
	{
		OutCompressedSize = FOodleDataCompression::Compress(OutCompressedShader, OutCompressedSize, InUncompressedShaderCode, InUncompressedSize, InOodleCompressor, InOodleLevel);
		check(OutCompressedSize != 0);
		return OutCompressedSize != 0;
	}
	else
	{
		// Just requesting an estimate.
		OutCompressedSize = FOodleDataCompression::CompressedBufferSizeNeeded(InUncompressedSize);
		return false;
	}	
}

void FSerializedShaderArchive::DecompressShader(int32 Index, const TArray<FSharedBuffer>& ShaderCode, TArray<uint8>& OutDecompressedShader) const
{
	const FShaderCodeEntry& Entry = ShaderEntries[Index];
	if (!Entry.IsCompressed())
	{
		OutDecompressedShader.SetNum(Entry.Size, EAllowShrinking::No);
		FMemory::Memcpy(OutDecompressedShader.GetData(), ShaderCode[Index].GetData(), Entry.Size);
	}
	else
	{
		OutDecompressedShader.SetNum(0, EAllowShrinking::No);
		(void)FSerializedShaderArchive::DecompressShaderEntryAndAppend(Entry, static_cast<const uint8*>(ShaderCode[Index].GetData()), OutDecompressedShader);
	}
}

void FSerializedShaderArchive::DecompressShaderEntryAndAppend(const FShaderCodeEntry& InEntry, const uint8* InCompressedShaderCode, TArray<uint8>& OutDecompressedShader)
{
	const int32 StartOffset = OutDecompressedShader.Num();
	OutDecompressedShader.SetNum(StartOffset + InEntry.GetUncompressedSize(), EAllowShrinking::No);
	if (!InEntry.IsCompressed())
	{
		FMemory::Memcpy(OutDecompressedShader.GetData() + StartOffset, InCompressedShaderCode, InEntry.GetUncompressedSize());
	}
	else
	{
		ShaderCodeArchive::DecompressShaderWithOodle(OutDecompressedShader.GetData() + StartOffset, InEntry.GetUncompressedSize(), InCompressedShaderCode, InEntry.Size);
	}
}

#if !USE_MMAPPED_SHADERARCHIVE
#if WITH_EDITORONLY_DATA
void SortShaderArchiveMetadata(FSerializedShaderArchive& Archive, TArray<int32>& OutNewToOldShaderIndices)
{
	auto& ShaderEntries = Archive.ShaderEntries;
	auto& ShaderHashes = Archive.ShaderHashes;
	auto& ShaderTypes = Archive.ShaderTypes;
	auto& ShaderMapEntries = Archive.ShaderMapEntries;
	auto& ShaderMapHashes = Archive.ShaderMapHashes;
	auto& ShaderIndices = Archive.ShaderIndices;
	auto& ShaderHashTable = Archive.ShaderHashTable;
	auto& ShaderMapHashTable = Archive.ShaderMapHashTable;
	OutNewToOldShaderIndices.Reset();

	const uint32 NumShaders = ShaderEntries.Num();
	const uint32 NumShaderMaps = ShaderMapEntries.Num();
	check(ShaderHashes.Num() == NumShaders);
	check(ShaderTypes.Num() == NumShaders);
	check(ShaderMapHashes.Num() == NumShaderMaps);

	// Find the SortOrder of Shaders
	TArray<int32>& ShaderSortOrder = OutNewToOldShaderIndices;
	ShaderSortOrder.SetNum(NumShaders);
	for (uint32 Index = 0; Index < NumShaders; ++Index)
	{
		ShaderSortOrder[Index] = Index;
	}
	Algo::Sort(ShaderSortOrder, [&](uint32 AIndex, uint32 BIndex)
		{
			return ShaderHashes[AIndex] < ShaderHashes[BIndex];
		});
	TArray<uint32> ShaderIndexRemap;
	ShaderIndexRemap.SetNumUninitialized(NumShaders);
	for (uint32 NewIndex = 0; NewIndex < NumShaders; ++NewIndex)
	{
		ShaderIndexRemap[ShaderSortOrder[NewIndex]] = NewIndex;
	}

	// Remap all values that store an index into ShaderEntries (except ShaderHashTable, that's done below).
	for (uint32& ShaderIndex : ShaderIndices)
	{
		ShaderIndex = ShaderIndexRemap[ShaderIndex];
	}

	// Shuffle Shaders into the new order
	FSerializedShaderArchive::TArrayType<FShaderCodeEntry> NewShaderEntries;
	FSerializedShaderArchive::TArrayType<FShaderHash> NewShaderHashes;
	TArray<FSerializedShaderArchive::FShaderTypeHashes> NewShaderTypes;
	NewShaderEntries.SetNum(NumShaders);
	NewShaderHashes.SetNum(NumShaders);
	NewShaderTypes.SetNum(NumShaders);
	for (uint32 NewIndex = 0; NewIndex < NumShaders; ++NewIndex)
	{
		const uint32 OldIndex = ShaderSortOrder[NewIndex];
		NewShaderEntries[NewIndex] = MoveTemp(ShaderEntries[OldIndex]);
		NewShaderHashes[NewIndex] = MoveTemp(ShaderHashes[OldIndex]);
		NewShaderTypes[NewIndex] = MoveTemp(ShaderTypes[OldIndex]);
	}
	ShaderHashes = MoveTemp(NewShaderHashes);
	ShaderEntries = MoveTemp(NewShaderEntries);
	ShaderTypes = MoveTemp(NewShaderTypes);

	// Remap ShaderHashTable
	ShaderHashTable.Clear(); // Resets values but does not deallocate
	for (uint32 NewIndex = 0; NewIndex < NumShaders; ++NewIndex)
	{
		const uint32 Key = GetTypeHash(ShaderHashes[NewIndex]);
		ShaderHashTable.Add(Key, NewIndex);
	}

	// PreloadEntries are recreated in deterministic order during Finalize, so we do not need to sort them.

	// Indices positions of a ShaderMap inside ShaderIndices should not be modified, as FShader::ResourceIndex depends on it.
	// PreloadIndices are recreated during Finalize, so we do not need to sort them.

	// Find the SortOrder of ShaderMaps
	TArray<uint32> ShaderMapSortOrder;
	ShaderMapSortOrder.SetNum(NumShaderMaps);
	for (uint32 Index = 0; Index < NumShaderMaps; ++Index)
	{
		ShaderMapSortOrder[Index] = Index;
	}
	Algo::Sort(ShaderMapSortOrder, [&](uint32 AIndex, uint32 BIndex)
		{
			return ShaderMapHashes[AIndex] < ShaderMapHashes[BIndex];
		});

	TArrayView<uint32> ShaderIndicesView = TArrayView<uint32>(ShaderIndices);
	// Shuffle ShaderMaps into the new order
	FSerializedShaderArchive::TArrayType<FShaderMapEntry> NewShaderMapEntries;
	FSerializedShaderArchive::TArrayType<FShaderHash> NewShaderMapHashes;
	FSerializedShaderArchive::TArrayType<uint32> NewShaderIndices;
	NewShaderMapEntries.SetNum(NumShaderMaps);
	NewShaderMapHashes.SetNum(NumShaderMaps);
	NewShaderIndices.Reserve(ShaderIndices.Num()); // Reserve rather than SetNum so we can use Append.
	for (uint32 NewIndex = 0; NewIndex < NumShaderMaps; ++NewIndex)
	{
		const uint32 OldIndex = ShaderMapSortOrder[NewIndex];
		FShaderMapEntry& Entry = NewShaderMapEntries[NewIndex];
		Entry = MoveTemp(ShaderMapEntries[OldIndex]);
		NewShaderMapHashes[NewIndex] = MoveTemp(ShaderMapHashes[OldIndex]);

		if (Entry.NumShaders > 0)
		{
			uint32 OldShaderIndicesOffset = Entry.ShaderIndicesOffset;
			uint32 NewShaderIndicesOffset = NewShaderIndices.Num();
			TArrayView<uint32> Indices = ShaderIndicesView.Mid(OldShaderIndicesOffset, Entry.NumShaders);
			NewShaderIndices.Append(Indices);
			Entry.ShaderIndicesOffset = NewShaderIndicesOffset;
		}
	}
	ShaderMapEntries = MoveTemp(NewShaderMapEntries);
	ShaderMapHashes = MoveTemp(NewShaderMapHashes);
	ShaderIndices = MoveTemp(NewShaderIndices);

	// Remap ShaderMapHashTable
	ShaderMapHashTable.Clear(); // Resets values but does not deallocate
	for (uint32 NewIndex = 0; NewIndex < NumShaderMaps; ++NewIndex)
	{
		const uint32 Key = GetTypeHash(ShaderMapHashes[NewIndex]);
		ShaderMapHashTable.Add(Key, NewIndex);
	}
}

void FSerializedShaderArchive::SortByHashes(TArray<FSharedBuffer>& InOutShaderCodeForShaderIndex)
{
	check(InOutShaderCodeForShaderIndex.Num() == ShaderEntries.Num());
	TArray<int32> NewToOld;
	SortShaderArchiveMetadata(*this, NewToOld);
	TArray<FSharedBuffer> SortedCode;
	SortedCode.SetNum(NewToOld.Num());
	for (int32 NewIndex = 0; NewIndex < NewToOld.Num(); ++NewIndex)
	{
		SortedCode[NewIndex] = MoveTemp(InOutShaderCodeForShaderIndex[NewToOld[NewIndex]]);
	}
	InOutShaderCodeForShaderIndex = MoveTemp(SortedCode);
}

void SortShaderLibraryMetadata(FShaderLibraryMetadataState& State,
	ShaderCodeArchive::ESaveToDiskSortOrder SortOrder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::SortMetadata);
	if (SortOrder == ShaderCodeArchive::ESaveToDiskSortOrder::ShaderHash)
	{
		TArray<int32> NewToOld;
		SortShaderArchiveMetadata(State.Metadata, NewToOld);
		TArray<FShaderLibraryResourceDescriptor> Sorted;
		Sorted.Reserve(NewToOld.Num());
		for (int32 OldIndex : NewToOld)
		{
			Sorted.Add(State.SelectedResources[OldIndex]);
		}
		State.SelectedResources = MoveTemp(Sorted);
		if (!State.PlatformHashes.IsEmpty())
		{
			TArray<FShaderLibraryPlatformHash> SortedHashes;
			SortedHashes.Reserve(NewToOld.Num());
			for (int32 OldIndex : NewToOld)
			{
				SortedHashes.Add(State.PlatformHashes[OldIndex]);
			}
			State.PlatformHashes = MoveTemp(SortedHashes);
		}
	}
}

void SortAndFinalizeShaderLibraryMetadata(FShaderLibraryMetadataState& State,
	ShaderCodeArchive::ESaveToDiskSortOrder SortOrder)
{
	SortShaderLibraryMetadata(State, SortOrder);
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::FinalizeMetadata);
	State.Metadata.Finalize();
}

/** Adds one shader map, with fresh entries, to a piece or Stage under construction; SlotShaders is in slot order. */
bool AddShaderMapWithCombinedShaders(FShaderLibraryMetadataState& State, const FShaderHash& MapHash,
	TConstArrayView<FShaderHash> SlotShaders, const FShaderMapAssetPaths* AssociatedAssets,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FString& OutError)
{
	FSerializedShaderArchive& Target = State.Metadata;
	int32 MapIndex = INDEX_NONE;
	if (!Target.FindOrAddShaderMapEditor(MapHash, MapIndex, AssociatedAssets, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook))
	{
		const FShaderMapEntry& Existing = Target.ShaderMapEntries[MapIndex];
		bool bSame = Existing.NumShaders == static_cast<uint32>(SlotShaders.Num());
		for (int32 Slot = 0; bSame && Slot < SlotShaders.Num(); ++Slot)
		{
			bSame = Target.ShaderHashes[Target.ShaderIndices[Existing.ShaderIndicesOffset + Slot]] == SlotShaders[Slot];
		}
		if (!bSame)
		{
			OutError = FString::Printf(TEXT("Shader map %s is described with two different lists of shaders"), *MapHash.ToString());
		}
		return bSame;
	}
	const uint32 Offset = Target.ShaderIndices.AddZeroed(SlotShaders.Num());
	Target.ShaderMapEntries[MapIndex].NumShaders = SlotShaders.Num();
	Target.ShaderMapEntries[MapIndex].ShaderIndicesOffset = Offset;
	for (int32 Slot = 0; Slot < SlotShaders.Num(); ++Slot)
	{
		const FShaderHash& ShaderHash = SlotShaders[Slot];
		int32 ShaderIndex = INDEX_NONE;
		if (Target.FindOrAddShader(ShaderHash, ShaderIndex))
		{
			const FShaderLibraryCombinedShader* Combined = CombinedShaders.Find(ShaderHash);
			if (!Combined || Combined->Selected.ShaderHash != ShaderHash)
			{
				OutError = FString::Printf(TEXT("Shader %s of shader map %s has no combined record"),
					*ShaderHash.ToString(), *MapHash.ToString());
				return false;
			}
			FShaderCodeEntry& Entry = Target.ShaderEntries[ShaderIndex];
			Entry.Size = Combined->Selected.CompressedSize;
			Entry.SetUncompressedSize(Combined->Selected.UncompressedSize);
			Entry.SetFrequency(static_cast<EShaderFrequency>(Combined->Selected.Frequency));
			Target.AddShaderPipelineUsage(ShaderIndex, Combined->PipelineUsage);
			Target.ShaderTypes[ShaderIndex].Data = Combined->Types;
			// The state is only ever added to, so its per-shader arrays follow the archive's shaders.
			check(State.SelectedResources.Num() == ShaderIndex && State.PlatformHashes.Num() == ShaderIndex);
			State.SelectedResources.Add(Combined->Selected);
			State.PlatformHashes.Add(Combined->PlatformHash);
		}
		Target.ShaderIndices[Offset + Slot] = ShaderIndex;
	}
	return true;
}

/** Drops the platform hashes when none is known, then sorts and finalizes. */
void FinishCombinedShaderLibraryState(FShaderLibraryMetadataState& State)
{
	if (!State.PlatformHashes.ContainsByPredicate([](const FShaderLibraryPlatformHash& Hash) { return Hash.IsKnown(); }))
	{
		State.PlatformHashes.Empty();
	}
	SortAndFinalizeShaderLibraryMetadata(State, ShaderCodeArchive::ESaveToDiskSortOrder::ShaderHash);
}

bool MergeShaderLibraryStagePieces(TConstArrayView<const FShaderLibraryMetadataState*> Pieces,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryMetadataState& OutStage, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::MergeStagePieces);
	OutStage = FShaderLibraryMetadataState();
	TArray<FShaderHash> SlotShaders;
	for (const FShaderLibraryMetadataState* Piece : Pieces)
	{
		const FSerializedShaderArchive& Source = Piece->Metadata;
		for (int32 SourceMapIndex = 0; SourceMapIndex < Source.ShaderMapHashes.Num(); ++SourceMapIndex)
		{
			const FShaderHash& MapHash = Source.ShaderMapHashes[SourceMapIndex];
			// A piece can come from a store: nothing is assumed about its tables.
			const FShaderMapEntry* SourceMap = Source.ShaderMapEntries.IsValidIndex(SourceMapIndex) ? &Source.ShaderMapEntries[SourceMapIndex] : nullptr;
			bool bValid = SourceMap && SourceMap->NumShaders > 0 && Source.GetShaderMapAssetAssociations().FindShaderMap(MapHash)
				&& SourceMap->ShaderIndicesOffset <= static_cast<uint32>(Source.ShaderIndices.Num())
				&& SourceMap->NumShaders <= static_cast<uint32>(Source.ShaderIndices.Num()) - SourceMap->ShaderIndicesOffset;
			// Entries are built, not copied: a finalized piece carries the offsets and preload counts of its own layout.
			SlotShaders.Reset();
			for (uint32 Slot = 0; bValid && Slot < SourceMap->NumShaders; ++Slot)
			{
				const uint32 ShaderIndex = Source.ShaderIndices[SourceMap->ShaderIndicesOffset + Slot];
				bValid = Source.ShaderHashes.IsValidIndex(ShaderIndex);
				if (bValid)
				{
					SlotShaders.Add(Source.ShaderHashes[ShaderIndex]);
				}
			}
			if (!bValid)
			{
				OutError = FString::Printf(TEXT("Shader map %s of a piece has no assets or invalid shaders"), *MapHash.ToString());
				return false;
			}
			if (!AddShaderMapWithCombinedShaders(OutStage, MapHash, SlotShaders,
				Source.GetShaderMapAssetAssociations().FindShaderMap(MapHash), CombinedShaders, OutError))
			{
				return false;
			}
		}
	}
	FinishCombinedShaderLibraryState(OutStage);
	return true;
}

bool MergeShaderLibraryStage(TConstArrayView<const FShaderLibraryStageMetadata*> Pieces,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryStageMetadata& OutStage, FString& OutError)
{
	if (Pieces.IsEmpty())
	{
		OutError = TEXT("A Stage has no piece");
		return false;
	}
	const FShaderLibraryStageMetadata& First = *Pieces[0];
	TArray<const FShaderLibraryMetadataState*> States;
	States.Reserve(Pieces.Num());
	for (const FShaderLibraryStageMetadata* Piece : Pieces)
	{
		if (Piece->Name != First.Name || Piece->FormatName != First.FormatName || Piece->Destination != First.Destination || Piece->ChunkId != First.ChunkId)
		{
			OutError = FString::Printf(TEXT("Libraries disagree on the format, destination or chunk of Stage %s"), *First.Name);
			return false;
		}
		States.Add(&Piece->State);
	}
	OutStage.Name = First.Name;
	OutStage.FormatName = First.FormatName;
	OutStage.Destination = First.Destination;
	OutStage.ChunkId = First.ChunkId;
	return MergeShaderLibraryStagePieces(States, CombinedShaders, OutStage.State, OutError);
}

void CombineShaderUse(TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders,
	const FShaderLibraryResourceDescriptor& Descriptor, const FShaderLibraryPlatformHash& PlatformHash,
	EShaderPipelineUsageFlags PipelineUsage, TConstArrayView<uint64> Types)
{
	FShaderLibraryCombinedShader* Combined = InOutCombinedShaders.Find(Descriptor.ShaderHash);
	if (!Combined)
	{
		Combined = &InOutCombinedShaders.Add(Descriptor.ShaderHash);
		Combined->Selected = Descriptor;
		Combined->PlatformHash = PlatformHash;
	}
	else if (Descriptor.RawHash < Combined->Selected.RawHash)
	{
		Combined->Selected = Descriptor;
		Combined->PlatformHash = PlatformHash;
	}
	else if (Descriptor.RawHash == Combined->Selected.RawHash)
	{
		MergeShaderLibraryPlatformHash(Combined->PlatformHash, PlatformHash);
	}
	Combined->PipelineUsage |= PipelineUsage;
	AddShaderTypeHashes(Combined->Types, Types);
}

void CombineShaderLibraryPieces(TConstArrayView<const FShaderLibraryMetadataState*> Pieces,
	TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderLibrary::CombinePieces);
	for (const FShaderLibraryMetadataState* Piece : Pieces)
	{
		const FSerializedShaderArchive& Metadata = Piece->Metadata;
		checkf(Piece->SelectedResources.Num() == Metadata.GetNumShaders(), TEXT("A piece selects one stored form per shader"));
		for (int32 Index = 0; Index < Metadata.GetNumShaders(); ++Index)
		{
			CombineShaderUse(InOutCombinedShaders, Piece->SelectedResources[Index], Piece->GetPlatformHash(Index),
				Metadata.GetShaderPipelineUsage(Index), Metadata.ShaderTypes[Index].Data);
		}
	}
}

#endif // WITH_EDITORONLY_DATA

void FSerializedShaderArchive::Finalize()
{
	// Set the correct offsets
	{
		uint64 Offset = 0u;
		for (FShaderCodeEntry& Entry : ShaderEntries)
		{
			Entry.Offset = Offset;
			Offset += Entry.Size;
		}
	}

	constexpr int32 MaxByteGapAllowedInAPreload = 1024;
	PreloadEntries.Empty();
	for (FShaderMapEntry& ShaderMapEntry : ShaderMapEntries)
	{
		check(ShaderMapEntry.NumShaders > 0u);
		TArray<FFileCachePreloadEntry> SortedPreloadEntries;
		SortedPreloadEntries.Empty(ShaderMapEntry.NumShaders + 1);
		for (uint32 i = 0; i < ShaderMapEntry.NumShaders; ++i)
		{
			const int32 ShaderIndex = ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + i];
			const FShaderCodeEntry& ShaderEntry = ShaderEntries[ShaderIndex];
			SortedPreloadEntries.Add(FFileCachePreloadEntry(ShaderEntry.Offset, ShaderEntry.Size));
		}
		SortedPreloadEntries.Sort([](const FFileCachePreloadEntry& Lhs, const FFileCachePreloadEntry& Rhs) { return Lhs.Offset < Rhs.Offset; });
		SortedPreloadEntries.Add(FFileCachePreloadEntry(INT64_MAX, 0));

		ShaderMapEntry.FirstPreloadIndex = PreloadEntries.Num();
		FFileCachePreloadEntry CurrentPreloadEntry = SortedPreloadEntries[0];
		for (uint32 PreloadIndex = 1; PreloadIndex <= ShaderMapEntry.NumShaders; ++PreloadIndex)
		{
			const FFileCachePreloadEntry& PreloadEntry = SortedPreloadEntries[PreloadIndex];
			const int64 Gap = PreloadEntry.Offset - CurrentPreloadEntry.Offset - CurrentPreloadEntry.Size;
			checkf(Gap >= 0, TEXT("Overlapping preload entries, [%lld-%lld), [%lld-%lld)"),
				CurrentPreloadEntry.Offset, CurrentPreloadEntry.Offset + CurrentPreloadEntry.Size, PreloadEntry.Offset, PreloadEntry.Offset + PreloadEntry.Size);
			if (Gap > MaxByteGapAllowedInAPreload)
			{
				++ShaderMapEntry.NumPreloadEntries;
				PreloadEntries.Add(CurrentPreloadEntry);
				CurrentPreloadEntry = PreloadEntry;
			}
			else
			{
				CurrentPreloadEntry.Size = PreloadEntry.Offset + PreloadEntry.Size - CurrentPreloadEntry.Offset;
			}
		}
		check(ShaderMapEntry.NumPreloadEntries > 0u);
		check(CurrentPreloadEntry.Size == 0);
	}
}
#endif // !USE_MMAPPED_SHADERARCHIVE

static void MakeDebugDirectoryTreeGuarded(const TCHAR* InPath)
{
	if (!IFileManager::Get().MakeDirectory(InPath, true))
	{
		UE_LOGF(LogShaderLibrary, Warning, "Failed to create directory tree for debug output: %ls", InPath);
	}
}

FString FSerializedShaderArchive::MakeDebugDirectory(const FString LibraryName, const FName& FormatAndPlatformName, const TCHAR* BasePath)
{
	using namespace UE::ShaderLibrary::Private;
	FString DebugLibFolder = BasePath != nullptr ? BasePath : GetShaderDebugInfoPath();
	if (!LibraryName.IsEmpty() && FormatAndPlatformName != NAME_None)
	{
		DebugLibFolder = GetShaderDebugFolder(DebugLibFolder / FormatAndPlatformName.ToString(), LibraryName, FormatAndPlatformName);
	}
	MakeDebugDirectoryTreeGuarded(*DebugLibFolder);
	return DebugLibFolder;
}

bool FSerializedShaderArchive::SerializeHeaderVersion(FArchive& Ar)
{
	using UE::ShaderLibrary::Private::GShaderCodeArchiveVersion;
	uint32 Version = Ar.IsLoading() ? 0u : GShaderCodeArchiveVersion;
	Ar << Version;
	return !Ar.GetError() && Version == GShaderCodeArchiveVersion;
}

#if USE_MMAPPED_SHADERARCHIVE

namespace UE::ShaderLibrary::Private
{
	/**
	 * Advances InOutPos over one serialized array, which is an element count followed by that many elements,
	 * without reading the elements. Returns false if the array does not fit in the archive. The count is range
	 * checked before it is read so that a truncated library fails cleanly instead of through a read past the end.
	 *
	 * The member pointer is never dereferenced. It only names the FSerializedShaderArchive array being skipped so
	 * that its element and count types are taken from the declaration rather than repeated by hand.
	 */
	template<typename ElementType, typename SizeType>
	bool SkipSerializedArray(FArchive& Ar, int64 TotalSize, int64& InOutPos, TArrayView<ElementType, SizeType> FSerializedShaderArchive::* /*ArrayMember*/)
	{
		if (InOutPos + static_cast<int64>(sizeof(SizeType)) > TotalSize)
		{
			return false;
		}

		SizeType NumElements = 0;
		Ar.Seek(InOutPos);
		Ar << NumElements;
		if (Ar.IsError() || NumElements < 0)
		{
			return false;
		}

		InOutPos += static_cast<int64>(sizeof(SizeType)) + static_cast<int64>(NumElements) * static_cast<int64>(sizeof(ElementType));
		return InOutPos <= TotalSize;
	}
}

bool FSerializedShaderArchive::PeekSerializedSize(FArchive& Ar, int64& OutNumBytes)
{
	using UE::ShaderLibrary::Private::SkipSerializedArray;

	checkf(Ar.IsLoading(), TEXT("PeekSerializedSize() inspects serialized data and is only meaningful when loading."));

	const int64 StartPos = Ar.Tell();
	const int64 TotalSize = Ar.TotalSize();
	int64 Pos = StartPos;

	// Must list the same arrays in the same order as Serialize(). A mismatch cannot corrupt memory: too small a
	// size fails the range checks in Serialize(), too large fails the consumed-size check in
	// FShaderCodeArchive::Create(). Either way the library refuses to load.
	const bool bIsWellFormed =
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::ShaderMapHashes) &&
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::ShaderHashes) &&
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::ShaderMapEntries) &&
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::ShaderEntries) &&
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::PreloadEntries) &&
		SkipSerializedArray(Ar, TotalSize, Pos, &FSerializedShaderArchive::ShaderIndices);

	Ar.Seek(StartPos);
	OutNumBytes = bIsWellFormed ? Pos - StartPos : 0;
	return bIsWellFormed;
}

#endif // USE_MMAPPED_SHADERARCHIVE

void FSerializedShaderArchive::Serialize(FArchive& Ar)
{
#if USE_MMAPPED_SHADERARCHIVE
	// Aliases ArrayView onto the bytes at Ar's current position instead of copying them. On a truncated or
	// malformed header the view is left empty and the archive is marked as errored, so that the hash table build
	// below - and every later user of the views - cannot read out of bounds.
	auto SerializeMappedToArrayView = [](auto& ArrayView, FStaticMemoryReader& Ar)
	{
		using ArrayType = std::remove_cvref_t<decltype(ArrayView)>;
		using ElementType = typename ArrayType::ElementType;

		typename ArrayType::SizeType NumElements = 0;
		Ar << NumElements;

		const int64 Offset = Ar.Tell();
		const int64 ArrayBytes = static_cast<int64>(NumElements) * static_cast<int64>(sizeof(ElementType));
		if (Ar.IsError() || NumElements < 0 || ArrayBytes > Ar.TotalSize() - Offset)
		{
			ArrayView = TArrayView<ElementType>();
			Ar.SetError();
			return;
		}

		// The views are non-const only because they share their declaration with the TArray members of
		// non-mmapped builds; nothing writes through them.
		const ElementType* ArrayData = reinterpret_cast<const ElementType*>(Ar.GetData() + Offset);
		ArrayView = TArrayView<ElementType>(const_cast<ElementType*>(ArrayData), NumElements);
		Ar.Seek(Offset + ArrayBytes);
	};

	if (Ar.GetArchiveName() != TEXT("FStaticMemoryReader"))
	{
		// The whole serialized header has to be resident in one contiguous buffer for the arrays to be aliased.
		// FShaderCodeArchive::Create() and FMetalDynamicRHI::RHICreateShaderLibrary() both arrange that;
		// reaching this point means a new caller did not.
		UE_LOGF(LogShaderLibrary, Error, "mmapped shader archive must be serialized via FStaticMemoryReader, got '%ls'.", *Ar.GetArchiveName());
		Ar.SetError();
	}
	else
	{
		FStaticMemoryReader& MemReaderAr = static_cast<FStaticMemoryReader&>(Ar);
		SerializeMappedToArrayView(ShaderMapHashes, MemReaderAr);
		SerializeMappedToArrayView(ShaderHashes, MemReaderAr);
		SerializeMappedToArrayView(ShaderMapEntries, MemReaderAr);
		SerializeMappedToArrayView(ShaderEntries, MemReaderAr);
		SerializeMappedToArrayView(PreloadEntries, MemReaderAr);
		SerializeMappedToArrayView(ShaderIndices, MemReaderAr);
	}

	if (Ar.IsError())
	{
		// Do not leave some arrays aliased and others empty: the invariants checked below would not hold.
		*this = FSerializedShaderArchive();
		return;
	}
#else
	Ar << ShaderMapHashes;
	Ar << ShaderHashes;
	Ar << ShaderMapEntries;
	Ar << ShaderEntries;
	Ar << PreloadEntries;
	Ar << ShaderIndices;
#endif

	check(ShaderHashes.Num() == ShaderEntries.Num());
	check(ShaderMapHashes.Num() == ShaderMapEntries.Num());

	if (Ar.IsLoading())
	{
		{
			const uint32 HashSize = FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(ShaderMapHashes.Num()));
			ShaderMapHashTable.Clear(HashSize, ShaderMapHashes.Num());
			for (int32 Index = 0; Index < ShaderMapHashes.Num(); ++Index)
			{
				const uint32 Key = GetTypeHash(ShaderMapHashes[Index]);
				ShaderMapHashTable.Add(Key, Index);
			}
		}
		{
			const uint32 HashSize = FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(ShaderHashes.Num()));
			ShaderHashTable.Clear(HashSize, ShaderHashes.Num());
			for (int32 Index = 0; Index < ShaderHashes.Num(); ++Index)
			{
				const uint32 Key = GetTypeHash(ShaderHashes[Index]);
				ShaderHashTable.Add(Key, Index);
			}
		}
	}
}

#if WITH_EDITORONLY_DATA
void FSerializedShaderArchive::SaveAssetInfo(FArchive& Ar)
{
	if (Ar.IsSaving())
	{
		FString JsonTcharText;
		{
			TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&JsonTcharText);
			Writer->WriteObjectStart();

			Writer->WriteValue(TEXT("AssetInfoVersion"), static_cast<int32>(EAssetInfoVersion::CurrentVersion));

			TArray<const TPair<FShaderHash, FShaderMapAssetPaths>*> SortedData;
			ShaderMapAssetAssociations.SortForSaving();
			SortedData.Reserve(ShaderMapAssetAssociations.ViewShaderMaps().Num());
			for (const TPair<FShaderHash, FShaderMapAssetPaths>& Pair : ShaderMapAssetAssociations.ViewShaderMaps())
			{
				SortedData.Add(&Pair);
			}

			Writer->WriteArrayStart(TEXT("ShaderCodeToAssets"));
			for (const TPair<FShaderHash, FShaderMapAssetPaths>* Pair : SortedData)
			{
				Writer->WriteObjectStart();
				const FShaderHash& Hash = Pair->Key;
				Writer->WriteValue(TEXT("ShaderMapHash"), Hash.ToString());
				const FShaderMapAssetPaths& Assets = Pair->Value;

				Writer->WriteArrayStart(TEXT("Assets"));
				for (FShaderMapAssetPaths::TConstIterator AssetIter(Assets); AssetIter; ++AssetIter)
				{
					Writer->WriteValue((*AssetIter).ToString());
				}
				Writer->WriteArrayEnd();
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();

			Writer->WriteObjectEnd();
			Writer->Close();
		}

		FTCHARToUTF8 JsonUtf8(*JsonTcharText);
		Ar.Serialize(const_cast<void *>(reinterpret_cast<const void*>(JsonUtf8.Get())), JsonUtf8.Length() * sizeof(UTF8CHAR));
	}
}

bool FSerializedShaderArchive::LoadAssetInfo(const FString& Filename, ECookShaderLibrarySource CookSource)
{
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Filename));
	return LoadAssetInfo(Reader.Get(), CookSource);
}

bool FSerializedShaderArchive::LoadAssetInfo(FArchive* Ar, ECookShaderLibrarySource CookSource)
{
	if (!Ar)
	{
		return false;
	}

	FString JsonText;
	FFileHelper::LoadFileToString(JsonText, *Ar);

	TSharedPtr<FJsonObject> JsonObject;
	TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(JsonText);

	// Attempt to deserialize JSON
	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		return false;
	}

	TSharedPtr<FJsonValue> AssetInfoVersion = JsonObject->Values.FindRef(TEXT("AssetInfoVersion"));
	if (!AssetInfoVersion.IsValid())
	{
		UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: missing AssetInfoVersion (damaged file?)", 
			*Ar->GetArchiveName());
		return false;
	}
	
	const EAssetInfoVersion FileVersion = static_cast<EAssetInfoVersion>(static_cast<int64>(AssetInfoVersion->AsNumber()));
	if (FileVersion != EAssetInfoVersion::CurrentVersion)
	{
		UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: expected version %d, got unsupported version %d.",
			*Ar->GetArchiveName(), static_cast<int32>(EAssetInfoVersion::CurrentVersion), static_cast<int32>(FileVersion));
		return false;
	}

	TSharedPtr<FJsonValue> AssetInfoArrayValue = JsonObject->Values.FindRef(TEXT("ShaderCodeToAssets"));
	if (!AssetInfoArrayValue.IsValid())
	{
		UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: missing ShaderCodeToAssets array (damaged file?)",
			*Ar->GetArchiveName());
		return false;
	}
	
	TArray<TSharedPtr<FJsonValue>> AssetInfoArray = AssetInfoArrayValue->AsArray();
	UE_LOGF(LogShaderLibrary, Display, "Reading asset info file %ls: found %d existing mappings",
		*Ar->GetArchiveName(), AssetInfoArray.Num());

	for (int32 IdxPair = 0, NumPairs = AssetInfoArray.Num(); IdxPair < NumPairs; ++IdxPair)
	{
		TSharedPtr<FJsonObject> Pair = AssetInfoArray[IdxPair]->AsObject();
		if (UNLIKELY(!Pair.IsValid()))
		{
			UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: ShaderCodeToAssets array contains unreadable mapping #%d (damaged file?)",
				*Ar->GetArchiveName(),
				IdxPair
				);
			return false;
		}

		TSharedPtr<FJsonValue> ShaderMapHashJson = Pair->Values.FindRef(TEXT("ShaderMapHash"));
		if (UNLIKELY(!ShaderMapHashJson.IsValid()))
		{
			UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: ShaderCodeToAssets array contains unreadable ShaderMapHash for mapping %d (damaged file?)",
				*Ar->GetArchiveName(),
				IdxPair
				);
			return false;
		}

		FShaderHash ShaderMapHash;
		ShaderMapHash.FromString(ShaderMapHashJson->AsString());

		TSharedPtr<FJsonValue> AssetPathsArrayValue = Pair->Values.FindRef(TEXT("Assets"));
		if (UNLIKELY(!AssetPathsArrayValue.IsValid()))
		{
			UE_LOGF(LogShaderLibrary, Warning, "Rejecting asset info file %ls: ShaderCodeToAssets array contains unreadable Assets array for mapping %d (damaged file?)",
				*Ar->GetArchiveName(),
				IdxPair
			);
			return false;
		}

		TArray<TSharedPtr<FJsonValue>> AssetPathsArray = AssetPathsArrayValue->AsArray();
		for (TSharedPtr<FJsonValue>& AssetPath : AssetPathsArray)
		{
			FShaderMapAssetAssociations::FAssociatedAssetData& AssetData
				= ShaderMapAssetAssociations.FindOrAddAsset(FName(*AssetPath->AsString()), ShaderMapHash);
			AssetData.MergeSource(CookSource);
		}
	}

	return true;
}

void FSerializedShaderArchive::CreateFromFilteredAssets(const FSerializedShaderArchive& Parent, TArray<int32>& OutShaderCodeEntriesNeeded,
	FShaderMapAssetAssociations::FAssetFilterFunctionRef ShouldKeepAsset,
	FShaderMapAssetAssociations::FShaderMapFilterFunction ShouldExcludeShaderMap)
{
	// we should begin with a clean slate
	checkf(ShaderMapHashes.Num() == 0 && ShaderHashes.Num() == 0 && ShaderMapEntries.Num() == 0 && ShaderEntries.Num() == 0 && PreloadEntries.Num() == 0 && ShaderIndices.Num() == 0,
		TEXT("Expecting a new, uninitialized FSerializedShaderArchive instance for CreateFromFilteredAssets."));

	// go through parent's shadermap hashes in the order of their addition
	for (int32 IdxSM = 0, NumSMs = Parent.ShaderMapHashes.Num(); IdxSM < NumSMs; ++IdxSM)
	{
		const FShaderHash& ShaderMapHash = Parent.ShaderMapHashes[IdxSM];
		const FShaderMapAssetPaths* Assets = Parent.ShaderMapAssetAssociations.FindShaderMap(ShaderMapHash);
		bool bIncludeSM = false;
		if (UNLIKELY(Assets == nullptr))
		{
			if (UE::ShaderLibrary::Private::bIncrementalCookPruningEnabled)
			{
				// ShaderMaps with no Assets occur when we load a ShaderLibrary from a previous cook, and find that
				// one of the Assets it recorded has recompiled in the current cook, and it recompiled with different ShaderMaps
				// than were previously recorded. The old ShaderMaps are added, but their association with the Asset is removed.
				// These unreferenced ShaderMaps should be pruned from any CreateFromFilteredAssets call.
				bIncludeSM = false;
			}
			else
			{
				// In the behavior before IncrementalCookPruning was implemented, it should never be possible for a ShaderMap
				// to be lacking an asset. Log a warning and conservatively keep the ShaderMap in every CreateFromFilteredAssets call.
				UE_LOGF(LogShaderLibrary, Warning, "Shadermap %ls is not associated with any asset. Including it in CreateFromFilteredAssets", *ShaderMapHash.ToString());
				bIncludeSM = true;
			}
		}
		else if (!ShouldExcludeShaderMap || !ShouldExcludeShaderMap(ShaderMapHash))
		{
			// if any asset is in the chunk, include
			for (const FName& AssetName : *Assets)
			{
				const FShaderMapAssetAssociations::FAssociatedAssetData* AssetData = Parent.ShaderMapAssetAssociations.FindAsset(AssetName);
				check(AssetData); // FShaderMapAssetAssociations guarantees that the Assets using a Shader are present in its list of assets.
				if (ShouldKeepAsset(AssetName, *AssetData))
				{
					bIncludeSM = true;
					break;
				}
			}
		}

		if (bIncludeSM)
		{
			// add this shader map
			int32 ShaderMapIndex = INDEX_NONE;
			if (FindOrAddShaderMapEditor(ShaderMapHash, ShaderMapIndex, Assets, ECookShaderLibrarySource::CurrentCook))
			{
				// if we're in this scope, it means it's a new shadermap for the chunk and we need more information about it from the parent
				int32 ParentShaderMapIndex = IdxSM;
				const FShaderMapEntry& ParentShaderMapDescriptor = Parent.ShaderMapEntries[ParentShaderMapIndex];

				const int32 NumShaders = ParentShaderMapDescriptor.NumShaders;

				FShaderMapEntry& ShaderMapDescriptor = ShaderMapEntries[ShaderMapIndex];
				ShaderMapDescriptor.NumShaders = NumShaders;
				ShaderMapDescriptor.ShaderIndicesOffset = ShaderIndices.AddZeroed(NumShaders);

				// add shader by shader
				for (int32 ShaderIdx = 0; ShaderIdx < NumShaders; ++ShaderIdx)
				{
					int32 ParentShaderIndex = Parent.ShaderIndices[ParentShaderMapDescriptor.ShaderIndicesOffset + ShaderIdx];

					int32 ShaderIndex = INDEX_NONE;
					if (FindOrAddShader(Parent.ShaderHashes[ParentShaderIndex], ShaderIndex))
					{
						// new shader! add it to the mapping of parent shadercode entries to ours. and check the integrity of the mapping
						checkf(OutShaderCodeEntriesNeeded.Num() == ShaderIndex, TEXT("Mapping between the shader indices in a chunk and the whole archive is inconsistent"));
						OutShaderCodeEntriesNeeded.Add(ParentShaderIndex);

						// copy the entry as is
						ShaderEntries[ShaderIndex] = Parent.ShaderEntries[ParentShaderIndex];
						ShaderTypes[ShaderIndex] = Parent.ShaderTypes[ParentShaderIndex];
					}
					ShaderIndices[ShaderMapDescriptor.ShaderIndicesOffset + ShaderIdx] = ShaderIndex;
				}
			}
		}
	}
}

void FSerializedShaderArchive::CollectStatsAndDebugInfo(FDebugStats& OutDebugStats, FExtendedDebugStats* OutExtendedDebugStats)
{
	// collect the light-weight stats first
	FMemory::Memzero(OutDebugStats);
	OutDebugStats.NumUniqueShaders = ShaderHashes.Num();
	OutDebugStats.NumShaderMaps = ShaderMapHashes.Num();
	int32 TotalShaders = 0;
	int64 TotalShaderSize = 0;
	uint32 MinSMSizeInShaders = UINT_MAX;
	uint32 MaxSMSizeInShaders = 0;
	for (const FShaderMapEntry& SMEntry : ShaderMapEntries)
	{
		MinSMSizeInShaders = FMath::Min(MinSMSizeInShaders, SMEntry.NumShaders);
		MaxSMSizeInShaders = FMath::Max(MaxSMSizeInShaders, SMEntry.NumShaders);
		TotalShaders += SMEntry.NumShaders;

		const int32 ThisSMShaders = SMEntry.NumShaders;
		for (int32 ShaderIdx = 0; ShaderIdx < ThisSMShaders; ++ShaderIdx)
		{
			TotalShaderSize += ShaderEntries[ShaderIndices[SMEntry.ShaderIndicesOffset + ShaderIdx]].Size;
		}
	}
	OutDebugStats.NumShaders = TotalShaders;
	OutDebugStats.ShadersSize = TotalShaderSize;
	OutDebugStats.NumAssets = ShaderMapAssetAssociations.ViewAssets().Num();

	int64 ActuallySavedShaderSize = 0;
	for (const FShaderCodeEntry& ShaderEntry : ShaderEntries)
	{
		ActuallySavedShaderSize += ShaderEntry.Size;
	}
	OutDebugStats.ShadersUniqueSize = ActuallySavedShaderSize;

	// If OutExtendedDebugStats pointer is passed, we're asked to fill out a heavy-weight stats.
	if (OutExtendedDebugStats)
	{
		// textual rep
		DumpContentsInPlaintext(OutExtendedDebugStats->TextualRepresentation);

		OutExtendedDebugStats->MinNumberOfShadersPerSM = MinSMSizeInShaders;
		OutExtendedDebugStats->MaxNumberofShadersPerSM = MaxSMSizeInShaders;

		// median SM size in shaders
		TArray<int32> ShadersInSM;

		// shader usage
		TMap<int32, int32> ShaderToUsageMap;

		for (const FShaderMapEntry& SMEntry : ShaderMapEntries)
		{
			const int32 ThisSMShaders = SMEntry.NumShaders;
			ShadersInSM.Add(ThisSMShaders);

			for (int32 ShaderIdx = 0; ShaderIdx < ThisSMShaders; ++ShaderIdx)
			{
				int ShaderIndex = ShaderIndices[SMEntry.ShaderIndicesOffset + ShaderIdx];
				int32& Usage = ShaderToUsageMap.FindOrAdd(ShaderIndex, 0);
				++Usage;
			}
		}

		ShadersInSM.Sort();
		OutExtendedDebugStats->MedianNumberOfShadersPerSM = ShadersInSM.Num() ? ShadersInSM[ShadersInSM.Num() / 2] : 0;

		ShaderToUsageMap.ValueSort(TGreater<int32>());
		// add top 10 shaders
		for (const TTuple<int32, int32>& UsagePair : ShaderToUsageMap)
		{
			OutExtendedDebugStats->TopShaderUsages.Add(UsagePair.Value);
			if (OutExtendedDebugStats->TopShaderUsages.Num() >= 10)
			{
				break;
			}
		}

		// calculate per-frequency stats
		FMemory::Memzero(OutExtendedDebugStats->NumShadersPerFrequency);
		FMemory::Memzero(OutExtendedDebugStats->UncompressedSizePerFrequency);
		FMemory::Memzero(OutExtendedDebugStats->CompressedSizePerFrequency);
		for (const FShaderCodeEntry& ShaderEntry : ShaderEntries)
		{
			EShaderFrequency Frequency = ShaderEntry.GetFrequency();
			check(Frequency < UE_ARRAY_COUNT(OutExtendedDebugStats->NumShadersPerFrequency));
			++OutExtendedDebugStats->NumShadersPerFrequency[Frequency];
			check(Frequency < UE_ARRAY_COUNT(OutExtendedDebugStats->UncompressedSizePerFrequency));
			OutExtendedDebugStats->UncompressedSizePerFrequency[Frequency] += ShaderEntry.GetUncompressedSize();
			check(Frequency < UE_ARRAY_COUNT(OutExtendedDebugStats->UncompressedSizePerFrequency));
			OutExtendedDebugStats->CompressedSizePerFrequency[Frequency] += ShaderEntry.Size;
		}
	}

#if 0 // graph visualization - maybe one day we'll return to this
		// enumerate all shaders first (so they can be identified by people looking them up in other debug output)
		int32 IdxShaderNum = 0;
		for (const FShaderHash& ShaderHash : ShaderHashes)
		{
			FString Numeral = FString::Printf(TEXT("Shd_%d"), IdxShaderNum);
			OutRelationshipGraph->Add(TTuple<FString, FString>(Numeral, FString("Hash_") + ShaderHash.ToString()));
			++IdxShaderNum;
		}

		// add all assets if any
		for (TMap<FName, FShaderHash>::TConstIterator Iter(AssetToShaderCode); Iter; ++Iter)
		{
			int32 SMIndex = FindShaderMap(Iter.Value());			
			OutRelationshipGraph->Add(TTuple<FString, FString>(Iter.Key().ToString(), FString::Printf(TEXT("SM_%d"), SMIndex)));
		}

		// shadermaps to shaders
		int NumSMs = ShaderMapHashes.Num();
		for (int32 IdxSM = 0; IdxSM < NumSMs; ++IdxSM)
		{
			FString SMId = FString::Printf(TEXT("SM_%d"), IdxSM);
			const FShaderMapEntry& SMEntry = ShaderMapEntries[IdxSM];

			const int32 ThisSMShaders = SMEntry.NumShaders;
			for (int32 ShaderIdx = 0; ShaderIdx < ThisSMShaders; ++ShaderIdx)
			{
				FString ReferencedShader = FString::Printf(TEXT("Shd_%d"), ShaderIndices[SMEntry.ShaderIndicesOffset + ShaderIdx]);
				OutRelationshipGraph->Add(TTuple<FString, FString>(SMId, ReferencedShader));
			}
		}
#endif // 0
}

void FSerializedShaderArchive::DumpContentsInPlaintext(FString& OutText) const
{
	TStringBuilder<256> Out;
	Out << TEXT("FSerializedShaderArchive\n{\n");
	{
		Out << TEXT("\tShaderMapHashes\n\t{\n");
		for (int32 IdxMapHash = 0, NumMapHashes = ShaderMapHashes.Num(); IdxMapHash < NumMapHashes; ++IdxMapHash)
		{
			Out << TEXT("\t\t");
			Out << ShaderMapHashes[IdxMapHash].ToString();
			Out << TEXT("\n");
		}
		Out << TEXT("\t}\n");
	}

	{
		Out << TEXT("\tShaderHashes\n\t{\n");
		for (int32 IdxHash = 0, NumHashes = ShaderHashes.Num(); IdxHash < NumHashes; ++IdxHash)
		{
			Out << TEXT("\t\t");
			Out << ShaderHashes[IdxHash].ToString();
			Out << TEXT("\n");
		}
		Out << TEXT("\t}\n");
	}

	{
		Out << TEXT("\tShaderMapEntries\n\t{\n");
		for (int32 IdxEntry = 0, NumEntries = ShaderMapEntries.Num(); IdxEntry < NumEntries; ++IdxEntry)
		{
			Out << TEXT("\t\tFShaderMapEntry\n\t\t{\n");

			Out << TEXT("\t\t\tShaderIndicesOffset : ");
			Out << ShaderMapEntries[IdxEntry].ShaderIndicesOffset;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tNumShaders : ");
			Out << ShaderMapEntries[IdxEntry].NumShaders;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tFirstPreloadIndex : ");
			Out << ShaderMapEntries[IdxEntry].FirstPreloadIndex;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tNumPreloadEntries : ");
			Out << ShaderMapEntries[IdxEntry].NumPreloadEntries;
			Out << TEXT("\n");

			Out << TEXT("\t\t}\n");
		}
		Out << TEXT("\t}\n");
	}

	{
		Out << TEXT("\tShaderEntries\n\t{\n");
		for (int32 IdxEntry = 0, NumEntries = ShaderEntries.Num(); IdxEntry < NumEntries; ++IdxEntry)
		{
			Out << TEXT("\t\tFShaderCodeEntry\n\t\t{\n");

			Out << TEXT("\t\t\tOffset : ");
			Out << ShaderEntries[IdxEntry].Offset;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tSize : ");
			Out << ShaderEntries[IdxEntry].Size;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tUncompressedSize : ");
			Out << ShaderEntries[IdxEntry].GetUncompressedSize();
			Out << TEXT("\n");

			Out << TEXT("\t\t\tFrequency : ");
			Out << (uint8)ShaderEntries[IdxEntry].GetFrequency();
			Out << TEXT("\n");

			Out << TEXT("\t\t}\n");
		}
		Out << TEXT("\t}\n");
	}

	{
		Out << TEXT("\tPreloadEntries\n\t{\n");
		for (int32 IdxEntry = 0, NumEntries = PreloadEntries.Num(); IdxEntry < NumEntries; ++IdxEntry)
		{
			Out << TEXT("\t\tFFileCachePreloadEntry\n\t\t{\n");

			Out << TEXT("\t\t\tOffset : ");
			Out << PreloadEntries[IdxEntry].Offset;
			Out << TEXT("\n");

			Out << TEXT("\t\t\tSize : ");
			Out << PreloadEntries[IdxEntry].Size;
			Out << TEXT("\n");

			Out << TEXT("\t\t}\n");
		}
		Out << TEXT("\t}\n");
	}

	{
		Out << TEXT("\tShaderIndices\n\t{\n");
		// split it by shadermaps
		int32 IdxSMEntry = 0;
		int32 NumShadersLeftInSM = ShaderMapEntries.Num() ? ShaderMapEntries[0].NumShaders : 0;
		bool bNewSM = true;
		for (int32 IdxEntry = 0, NumEntries = ShaderIndices.Num(); IdxEntry < NumEntries; ++IdxEntry)
		{
			if (UNLIKELY(bNewSM))
			{
				Out << TEXT("\t\t");
				bNewSM = false;
			}
			else
			{
				Out << TEXT(", ");
			}
			Out << ShaderIndices[IdxEntry];

			--NumShadersLeftInSM;
			while (NumShadersLeftInSM == 0)
			{
				bNewSM = true;
				++IdxSMEntry;
				if (IdxSMEntry >= ShaderMapEntries.Num())
				{
					break;
				}
				NumShadersLeftInSM = ShaderMapEntries[IdxSMEntry].NumShaders;
			}

			if (bNewSM)
			{
				Out << TEXT("\n");
			}
		}
		Out << TEXT("\t}\n");
	}

	Out << TEXT("}\n");
	OutText = FStringView(Out);
}

#endif // WITH_EDITORONLY_DATA

FShaderCodeArchive* FShaderCodeArchive::Create(EShaderPlatform InPlatform, FArchive& Ar, const FString& InDestFilePath, const FString& InLibraryDir, const FString& InLibraryName)
{
#if USE_MMAPPED_SHADERARCHIVE
	// SerializedShaders aliases the serialized bytes rather than copying them, so the header is read into storage
	// that the archive owns and that outlives it. It is kept on the heap rather than memory mapped: this path is
	// only used when streaming loose files from the Zen storage server, which cannot be mapped, and the IoStore
	// path keeps its header on the heap as well. Everything is validated before the library is constructed
	// because FRHIResource asserts if a resource that was never referenced is deleted, leaving no way to back out.
	const int64 HeaderBodyOffset = Ar.Tell();
	int64 HeaderBodyNumBytes = 0;
	if (!FSerializedShaderArchive::PeekSerializedSize(Ar, HeaderBodyNumBytes) || HeaderBodyOffset + HeaderBodyNumBytes > MAX_int32)
	{
		UE_LOGF(LogShaderLibrary, Warning, "Shader library '%ls' has a malformed header.", *InDestFilePath);
		return nullptr;
	}

	// Read from offset 0 so that the aliased arrays sit at their file offsets and keep the file's alignment.
	TArray<uint8> HeaderBytes;
	HeaderBytes.SetNumUninitialized(static_cast<int32>(HeaderBodyOffset + HeaderBodyNumBytes));
	Ar.Seek(0);
	Ar.Serialize(HeaderBytes.GetData(), HeaderBytes.Num());
	if (Ar.IsError())
	{
		UE_LOGF(LogShaderLibrary, Warning, "Failed to read the header of shader library '%ls'.", *InDestFilePath);
		return nullptr;
	}

	FStaticMemoryReader HeaderReader(HeaderBytes.GetData(), HeaderBytes.Num());
	HeaderReader.Seek(HeaderBodyOffset);

	FSerializedShaderArchive SerializedShaders;
	HeaderReader << SerializedShaders;

	if (HeaderReader.IsError() || HeaderReader.Tell() != HeaderBytes.Num())
	{
		UE_LOGF(LogShaderLibrary, Warning, "Shader library '%ls' has a malformed header.", *InDestFilePath);
		return nullptr;
	}

	FShaderCodeArchive* Library = new FShaderCodeArchive(InPlatform, InLibraryDir, InLibraryName);
	// Moving the array transfers its allocation, so the views in SerializedShaders stay valid.
	Library->SerializedHeaderBytes = MoveTemp(HeaderBytes);
	Library->SerializedShaders = MoveTemp(SerializedShaders);
	Library->ShaderPreloads.SetNum(Library->SerializedShaders.GetNumShaders());
	Library->LibraryCodeOffset = Library->SerializedHeaderBytes.Num();
#else
	FShaderCodeArchive* Library = new FShaderCodeArchive(InPlatform, InLibraryDir, InLibraryName);
	Ar << Library->SerializedShaders;
	Library->ShaderPreloads.SetNum(Library->SerializedShaders.GetNumShaders());
	Library->LibraryCodeOffset = Ar.Tell();
#endif

	// Open library for async reads
	Library->FileCacheHandle = IFileCacheHandle::CreateFileCacheHandle(*InDestFilePath);

	Library->DebugVisualizer.Initialize(Library->SerializedShaders.GetShaderEntries().Num());

	UE_LOGF(LogShaderLibrary, Display, "Using %ls for material shader code. Total %d unique shaders.", *InDestFilePath, Library->SerializedShaders.GetShaderEntries().Num());

	INC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, Library->GetSizeBytes());

	return Library;
}

FShaderCodeArchive::FShaderCodeArchive(EShaderPlatform InPlatform, const FString& InLibraryDir, const FString& InLibraryName)
	: FRHIShaderLibrary(InPlatform, InLibraryName)
	, LibraryDir(InLibraryDir)
	, LibraryCodeOffset(0)
	, FileCacheHandle(nullptr)
{
}

FShaderCodeArchive::~FShaderCodeArchive()
{
	DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
	Teardown();
}

void FShaderCodeArchive::Teardown()
{
	if (FileCacheHandle)
	{
		delete FileCacheHandle;
		FileCacheHandle = nullptr;
	}

	PendingPreloadReads.Empty();

	for (int32 ShaderIndex = 0; ShaderIndex < SerializedShaders.GetNumShaders(); ++ShaderIndex)
	{
		FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];
		if (ShaderPreloadEntry.Code)
		{
			const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[ShaderIndex];
			FMemory::Free(ShaderPreloadEntry.Code);
			ShaderPreloadEntry.Code = nullptr;
			DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderEntry.Size);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatPreloadedShaderMB->Sub((float)ShaderEntry.Size / (1024.0f * 1024.0f));
#endif
		}
	}

	DebugVisualizer.SaveShaderUsageBitmap(GetName(), GetPlatform());
}

void FShaderCodeArchive::OnShaderPreloadFinished(int32 ShaderIndex, IMemoryReadStreamRef PreloadData)
{
	const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[ShaderIndex];
	PreloadData->EnsureReadNonBlocking();		// Ensure data is ready before taking the lock
	{
		FWriteScopeLock Lock(ShaderPreloadLock);
		PendingPreloadReads.Remove(ShaderIndex);
		FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];
		if (!PreloadData->CopyTo(ShaderPreloadEntry.Code, 0, ShaderEntry.Size))
		{
			// FShaderPreloadEntry has no way to report this onwards, so the zeroed code will fail later at RHI shader
			// creation. Report here so that a downstream RHI failure is traceable back to the IO that caused it.
			UE_LOGF(LogShaderLibrary, Error, "Failed to read preloaded code for shader %d of archive %ls", ShaderIndex, *GetName());
			ensureMsgf(false, TEXT("Failed to read preloaded shader code, see LogShaderLibrary for the archive and shader index."));
		}
		ShaderPreloadEntry.PreloadEvent.SafeRelease();
		// Before ReleaseShaderWorkPreloadTask: the stream holds file-cache slots, and ~FFileCacheHandle checks that none is locked.
		PreloadData.SafeRelease();
	}
	// Don't touch a member after this: WaitShaderWorkDrained may return and the archive be destroyed.
	UE::ShaderLibrary::Private::ReleaseShaderWorkPreloadTask();
}

struct FPreloadShaderTask
{
	explicit FPreloadShaderTask(FShaderCodeArchive* InArchive, int32 InShaderIndex, const IMemoryReadStreamRef& InData)
		: Archive(InArchive), Data(InData), ShaderIndex(InShaderIndex)
	{}

	FShaderCodeArchive* Archive;
	IMemoryReadStreamRef Data;
	int32 ShaderIndex;

	void DoTask(ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
	{
		// Touch no Archive member after this call: it calls ReleaseShaderWorkPreloadTask, and the archive may be destroyed after it.
		Archive->OnShaderPreloadFinished(ShaderIndex, MoveTemp(Data));
	}

	FORCEINLINE static ESubsequentsMode::Type GetSubsequentsMode() { return ESubsequentsMode::TrackSubsequents; }
	FORCEINLINE ENamedThreads::Type GetDesiredThread() { return ENamedThreads::AnyNormalThreadNormalTask; }
	FORCEINLINE TStatId GetStatId() const { return TStatId(); }
};

bool FShaderCodeArchive::PreloadShader(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents)
{
	bool bStartedRead = false;
	return PreloadShaderInternal(ShaderIndex, OutCompletionEvents, bStartedRead);
}

bool FShaderCodeArchive::PreloadShaderInternal(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents, bool& bOutStartedRead)
{
	LLM_SCOPE(ELLMTag::Shaders);

	TGraphTask<FPreloadShaderTask>* Task = nullptr;
	{
		FWriteScopeLock Lock(ShaderPreloadLock);

		FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];
		checkf(!ShaderPreloadEntry.bNeverToBePreloaded, TEXT("We are preloading a shader that shouldn't be preloaded in this run (e.g. raytracing shader on D3D11)."));
		const uint32 ShaderNumRefs = ShaderPreloadEntry.NumRefs++;
		bOutStartedRead = ShaderNumRefs == 0u;
		if (ShaderNumRefs == 0u)
		{
			check(!ShaderPreloadEntry.PreloadEvent);
			UE::ShaderLibrary::Private::AddShaderWorkPreloadTask();

			const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[ShaderIndex];
			ShaderPreloadEntry.Code = FMemory::Malloc(ShaderEntry.Size);
			ShaderPreloadEntry.FramePreloadStarted = GFrameNumber;
			DebugVisualizer.MarkExplicitlyPreloadedForVisualization(ShaderIndex);

			const EAsyncIOPriorityAndFlags IOPriority = (EAsyncIOPriorityAndFlags)GShaderCodeLibraryAsyncLoadingPriority;

			FGraphEventArray ReadCompletionEvents;

			EAsyncIOPriorityAndFlags DontCache = GShaderCodeLibraryAsyncLoadingAllowDontCache ? AIOP_FLAG_DONTCACHE : AIOP_MIN;
			IMemoryReadStreamRef PreloadData = FileCacheHandle->ReadData(ReadCompletionEvents, LibraryCodeOffset + ShaderEntry.Offset, ShaderEntry.Size, IOPriority | DontCache);
			Task = TGraphTask<FPreloadShaderTask>::CreateTask(&ReadCompletionEvents).ConstructAndHold(this, ShaderIndex, MoveTemp(PreloadData));
			ShaderPreloadEntry.PreloadEvent = Task->GetCompletionEvent();

			// Keep the task prerequisites so a waiter can wait for the reads and then run the task itself.
			if (!ReadCompletionEvents.IsEmpty())
			{
				PendingPreloadReads.Add(ShaderIndex, MoveTemp(ReadCompletionEvents));
			}

			INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderEntry.Size);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatPreloadedShaderMB->Add((float)ShaderEntry.Size / (1024.0f * 1024.0f));
#endif
		}

		if (ShaderPreloadEntry.PreloadEvent)
		{
			OutCompletionEvents.Add(ShaderPreloadEntry.PreloadEvent);
		}
	}

	if (Task)
	{
		// Unlock outside the lock so that with no threading we do not deadlock taking ShaderPreloadLock twice
		Task->Unlock();
	}

	return true;
}

bool FShaderCodeArchive::PreloadShaderMap(int32 ShaderMapIndex, FGraphEventArray& OutCompletionEvents)
{
	LLM_SCOPE(ELLMTag::Shaders);

	const FShaderMapEntry& ShaderMapEntry = SerializedShaders.GetShaderMapEntries()[ShaderMapIndex];
	const EAsyncIOPriorityAndFlags IOPriority = (EAsyncIOPriorityAndFlags)GShaderCodeLibraryAsyncLoadingPriority;
	const uint32 FrameNumber = GFrameNumber;
	uint32 PreloadMemory = 0u;
	
	TArray<TGraphTask<FPreloadShaderTask>*, TInlineAllocator<32>> Tasks;
	Tasks.Reserve(ShaderMapEntry.NumShaders);
	{
		FWriteScopeLock Lock(ShaderPreloadLock);

		TArrayView ShaderIndices = SerializedShaders.GetShaderIndices();
		for (uint32 i = 0u; i < ShaderMapEntry.NumShaders; ++i)
		{
			const int32 ShaderIndex = ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + i];
			FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];
			const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[ShaderIndex];

#if RHI_RAYTRACING
			if (!IsRayTracingAllowed() && !IsCreateShadersOnLoadEnabled() && IsRayTracingShaderFrequency(static_cast<EShaderFrequency>(ShaderEntry.GetFrequency())))
			{
				ShaderPreloadEntry.bNeverToBePreloaded = 1;
				continue;
			}
#endif

			const uint32 ShaderNumRefs = ShaderPreloadEntry.NumRefs++;
			if (ShaderNumRefs == 0u)
			{
				check(!ShaderPreloadEntry.PreloadEvent);
				UE::ShaderLibrary::Private::AddShaderWorkPreloadTask();
				ShaderPreloadEntry.Code = FMemory::Malloc(ShaderEntry.Size);
				ShaderPreloadEntry.FramePreloadStarted = FrameNumber;
				DebugVisualizer.MarkExplicitlyPreloadedForVisualization(ShaderIndex);
				PreloadMemory += ShaderEntry.Size;

				FGraphEventArray ReadCompletionEvents;
				EAsyncIOPriorityAndFlags DontCache = GShaderCodeLibraryAsyncLoadingAllowDontCache ? AIOP_FLAG_DONTCACHE : AIOP_MIN;
				IMemoryReadStreamRef PreloadData = FileCacheHandle->ReadData(ReadCompletionEvents, LibraryCodeOffset + ShaderEntry.Offset, ShaderEntry.Size, IOPriority | DontCache);
				auto Task = TGraphTask<FPreloadShaderTask>::CreateTask(&ReadCompletionEvents).ConstructAndHold(this, ShaderIndex, MoveTemp(PreloadData));
				Tasks.Add(Task);
				ShaderPreloadEntry.PreloadEvent = Task->GetCompletionEvent();

				// Keep the task prerequisites so a waiter can wait for the reads and then run the task itself.
				if (!ReadCompletionEvents.IsEmpty())
				{
					PendingPreloadReads.Add(ShaderIndex, MoveTemp(ReadCompletionEvents));
				}

				OutCompletionEvents.Add(ShaderPreloadEntry.PreloadEvent);
			}
			else if (ShaderPreloadEntry.PreloadEvent)
			{
				OutCompletionEvents.Add(ShaderPreloadEntry.PreloadEvent);
			}
		}

		INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, PreloadMemory);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatPreloadedShaderMB->Add((float)PreloadMemory / (1024.0f * 1024.0f));
#endif
	}

	// Unlock outside the lock so that with no threading we do not deadlock taking ShaderPreloadLock twice
	for (auto Task : Tasks)
	{
		Task->Unlock();
	}

	return true;
}

bool FShaderCodeArchive::WaitForPreload(int32 ShaderIndex)
{
	FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];

	FGraphEventRef Event;
	FGraphEventArray ReadCompletionEvents;
	{
		FReadScopeLock Lock(ShaderPreloadLock);
		if(ShaderPreloadEntry.NumRefs > 0u)
		{
			Event = ShaderPreloadEntry.PreloadEvent;
			if (const FGraphEventArray* PendingReads = PendingPreloadReads.Find(ShaderIndex))
			{
				ReadCompletionEvents = *PendingReads;
			}
		}
		else
		{
			check(!ShaderPreloadEntry.PreloadEvent);
		}
	}

	const bool bNeedToWait = Event && !Event->IsComplete();
	if (bNeedToWait)
	{
		// Wait for the reads before the task. Once every prerequisite of the preload task is complete, the wait below
		// retracts the task and runs it here. Waiting on the task first cannot retract it, so it would need a task
		// worker, and the caller of this function may be running on one of those workers itself, which can deadlock
		// when out of workers.
		const bool bWaitForReads = !ReadCompletionEvents.IsEmpty();
		if (bWaitForReads)
		{
			FTaskGraphInterface::Get().WaitUntilTasksComplete(ReadCompletionEvents);
		}
		FTaskGraphInterface::Get().WaitUntilTaskCompletes(Event);
	}
	return bNeedToWait;
}

void FShaderCodeArchive::ReleasePreloadedShader(int32 ShaderIndex)
{
	FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[ShaderIndex];
	if (!ShaderPreloadEntry.bNeverToBePreloaded)
	{
		const bool bNeedToWait = WaitForPreload(ShaderIndex);
		// While IsShaderWorkMoving, the game thread must not wait here: its wait would run game-thread tasks. Other threads may wait, for example
		// the render thread releasing a resource that ReleaseOrMoveShaderMapResources did not move because its last reference was gone.
		check(!bNeedToWait || !IsInGameThread() || !UE::ShaderLibrary::Private::IsShaderWorkMoving());

		FWriteScopeLock Lock(ShaderPreloadLock);

		ShaderPreloadEntry.PreloadEvent.SafeRelease();

		const uint32 ShaderNumRefs = ShaderPreloadEntry.NumRefs--;
		check(ShaderPreloadEntry.Code);
		check(ShaderNumRefs > 0u);
		if (ShaderNumRefs == 1u)
		{
			FMemory::Free(ShaderPreloadEntry.Code);
			ShaderPreloadEntry.Code = nullptr;
			const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[ShaderIndex];
			DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderEntry.Size);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatPreloadedShaderMB->Sub((float)ShaderEntry.Size / (1024.0f * 1024.0f));
#endif
		}
	}
}

TRefCountPtr<FRHIShader> FShaderCodeArchive::CreateShader(int32 Index, bool bRequired)
{
	LLM_SCOPE(ELLMTag::Shaders);

	TRefCountPtr<FRHIShader> Shader;

	FMemStackBase& MemStack = FMemStack::Get();
	FMemMark Mark(MemStack);

	const FShaderCodeEntry& ShaderEntry = SerializedShaders.GetShaderEntries()[Index];
	FShaderPreloadEntry& ShaderPreloadEntry = ShaderPreloads[Index];
	checkf(!ShaderPreloadEntry.bNeverToBePreloaded, TEXT("We are creating a shader that shouldn't be preloaded in this run (e.g. raytracing shader on D3D11)."));

	// Cold: nobody preloaded the shader, so this call starts the read.
	bool bCold = false;
	{
		FGraphEventArray Dummy;
		PreloadShaderInternal(Index, Dummy, bCold);
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(BlockingShaderLoad);
		double TimeStarted = FPlatformTime::Seconds();
		const bool bNeededToWait = WaitForPreload(Index);
		if (bNeededToWait)
		{
			const double WaitDuration = FPlatformTime::Seconds() - TimeStarted;
			UE::ShaderLibrary::Private::RecordShaderPreloadWait((float)(WaitDuration * 1000.0), bCold);
			// only complain if we spent more than 1ms waiting, and only if the wait may have stalled a frame: waits in work nothing
			// on the frame waits for (PSO precache collection tasks, Niagara compute PSO precaching while its scripts load on
			// parallel loading tasks) only delay that work. See IsShaderPreloadWaitCritical.
			if (WaitDuration > GShaderCodeLibraryMaxShaderPreloadWaitTime && UE::ShaderLibrary::Private::IsShaderPreloadWaitCritical())
			{
				const TArrayView<const FShaderHash> Hashes = SerializedShaders.GetShaderHashes();
				const FShaderHash StalledShaderHash = Hashes.IsValidIndex(Index) ? Hashes[Index] : FShaderHash();

				UE_LOGF(LogShaderLibrary, Warning, "Spent %.2f ms in a blocking wait for shader preload (%ls), Library '%ls' (Id=0x%08X), Hash: %ls, LibraryShaderIndex=%d, NumRefs: %d, FramePreloadStarted: %d, CurrentFrame: %d, %ls"
					, WaitDuration * 1000.0, bCold ? TEXT("cold") : TEXT("late"), *GetName(), GetId(), *LexToString(StalledShaderHash), Index
					, ShaderPreloadEntry.NumRefs, ShaderPreloadEntry.FramePreloadStarted, GFrameNumber, *UE::ShaderLibrary::Private::GetShaderPreloadWaitContext());
			}
		}
	}

	const uint8* ShaderCode = (uint8*)ShaderPreloadEntry.Code;
	if (ShaderEntry.IsCompressed())
	{
		uint32 UncompressedSize = ShaderEntry.GetUncompressedSize();
		uint8* UncompressedCode = reinterpret_cast<uint8*>(MemStack.Alloc(UncompressedSize, 16));
		ShaderCodeArchive::DecompressShaderWithOodle(UncompressedCode, UncompressedSize, ShaderCode, ShaderEntry.Size);
		ShaderCode = (uint8*)UncompressedCode;
	}

	// detect the breach of contract early
	ensureAlwaysMsgf(IsInRenderingThread() || GRHISupportsMultithreadedShaderCreation, TEXT("More than one thread is creating shaders, but GRHISupportsMultithreadedShaderCreation is false."));

	const FRHICreateShaderDesc CreateShaderDesc = FRHICreateShaderDesc(MakeArrayView(ShaderCode, ShaderEntry.GetUncompressedSize()), this, SerializedShaders.GetShaderPipelineUsage(Index));

	switch (ShaderEntry.GetFrequency())
	{
	case SF_Vertex: Shader = RHICreateVertexShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_Mesh: Shader = RHICreateMeshShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_Amplification: Shader = RHICreateAmplificationShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_Pixel: Shader = RHICreatePixelShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_Geometry: Shader = RHICreateGeometryShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_Compute: Shader = RHICreateComputeShader(CreateShaderDesc); CheckShaderCreation(Shader, Index); break;
	case SF_RayGen: case SF_RayMiss: case SF_RayHitGroup: case SF_RayCallable:
#if RHI_RAYTRACING
		if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
		{
			Shader = RHICreateRayTracingShader(CreateShaderDesc, ShaderEntry.GetFrequency());
			CheckShaderCreation(Shader, Index);
		}
#endif // RHI_RAYTRACING
		break;
	default: checkNoEntry(); break;
	}
	DebugVisualizer.MarkCreatedForVisualization(Index);

	// Release the reference we were holding
	ReleasePreloadedShader(Index);

	if (Shader)
	{
		INC_DWORD_STAT(STAT_Shaders_NumShadersCreated);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<int>* CsvStatNumShadersCreated = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersCreated"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShadersCreated->Add(1);
#endif
		Shader->SetHash(SerializedShaders.GetShaderHashes()[Index]);
	}

	return Shader;
}

static int32 FindChunkTail(const FString& LibraryName)
{
	const FString ChunkTag = TEXT("_Chunk");
	const int32 Tail = LibraryName.Find(ChunkTag, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
	if (Tail == INDEX_NONE || Tail + ChunkTag.Len() >= LibraryName.Len())
	{
		return INDEX_NONE;
	}

	// Digits after the tag, then the pak chunk suffix letters
	int32 i = Tail + ChunkTag.Len();
	if (!FChar::IsDigit(LibraryName[i]))
	{
		return INDEX_NONE;
	}

	while (i < LibraryName.Len() && FChar::IsDigit(LibraryName[i]))
	{
		i++;
	}

	for (; i < LibraryName.Len(); i++)
	{
		if (!FChar::IsAlpha(LibraryName[i]))
		{
			return INDEX_NONE;
		}
	}

	return Tail;
}

FString ShaderCodeArchive::GetBaseLibraryName(const FString& LibraryName)
{
	const int32 Tail = FindChunkTail(LibraryName);

	return Tail == INDEX_NONE ? LibraryName : LibraryName.Left(Tail);
}

FString ShaderCodeArchive::GetFallbackLibraryName(const FString& LibraryName)
{
	const int32 Tail = FindChunkTail(LibraryName);
	if (Tail == INDEX_NONE)
	{
		return LibraryName + GShaderCodeLibraryFallbackSuffix;
	}

	return LibraryName.Left(Tail) + GShaderCodeLibraryFallbackSuffix + LibraryName.Mid(Tail);
}

bool FShaderLibraryNameInfo::ParseFromFilename(const TCHAR* Filename)
{
	// Parse 
	// ShaderArchive-<MyProject>_Chunk<N>-<ShaderFormat>-<ShaderPlatform>
	// E.g. "ShaderArchive-Lyra_Chunk0-PCD3D_SM6-PCD3D_SM6
	// This also need to take projects with dashes into account
	// E.g. "ShaderArchive-b03cf9b5-4234-1233-9fcc-a5413a00f58f-PCD3D_SM5-PCD3D_SM5"
	const FString BaseFilename = FPaths::GetBaseFilename(Filename);

	const FStringView ShaderArchivePrefix = TEXTVIEW("ShaderArchive-");
	if (!BaseFilename.StartsWith(ShaderArchivePrefix))
	{
		return false;
	}

	const int32 LastDash = BaseFilename.Find(TEXT("-"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
	if (LastDash == INDEX_NONE)
	{
		return false;
	}

	const int32 SecondLastDash = BaseFilename.Find(TEXT("-"), ESearchCase::IgnoreCase, ESearchDir::FromEnd, LastDash);
	if (SecondLastDash == INDEX_NONE)
	{
		return false;
	}

	// Extract chunk name from the left after the "ShaderArchive-" prefix and shader format and platform names from the right
	ChunkName = BaseFilename.Mid(ShaderArchivePrefix.Len(), SecondLastDash - ShaderArchivePrefix.Len());
	ShaderFormatName = FName(BaseFilename.Mid(SecondLastDash + 1, LastDash - SecondLastDash - 1));
	ShaderPlatformName = FName(BaseFilename.Mid(LastDash + 1));

	return true;
}

FString FShaderLibraryNameInfo::GetAssetInfoFilename() const
{
	//@todo-lh - Should be merged with GetShaderAssetInfoFilename() in ShaderCodeLibrary.cpp
	return FString::Printf(TEXT("ShaderAssetInfo-%s-%s.assetinfo.json"), *ChunkName, *GetFormatAndPlatformName());
}

FString FShaderLibraryNameInfo::GetTypeInfoFilename() const
{
	//@todo-lh - Should be merged with GetShaderTypeInfoFilename() in ShaderCodeLibrary.cpp
	return FString::Printf(TEXT("ShaderTypeInfo-%s-%s.stinfo"), *ChunkName, *GetFormatAndPlatformName());
}

// Grammar after the prefix: <int|name>[ondemand|optional|iad|fatiad]...[-<postfix>]...[-<platform>]. Postfix segments are not part of the suffix.
// This mirrors the grammar of FGenericPlatformMisc::GetPakchunkIndexFromPakFile, and additionally returns the stripped markers as the suffix.
// Named pakchunks carry no numeric ID, so the caller seeds InOutChunkId with the resolved ID (pak chunk index at runtime, assigner chunk ID at stage); the parse fails if it is INDEX_NONE.
// Markers are matched at the end of the name without validation, so a chunk name that itself ends in a marker word (e.g. "pakchunkTriad") parses as a suffixed chunk. The chunk assigner must not emit such names.
// A chunk name must not start with a digit either: the leading digit run is read as the numeric chunk id here and in Core, so "pakchunk3DAssets" is chunk 3 with suffix "DAssets".
//     "pakchunk100iad-Windows" -> 100, "iad"
//     "pakchunkFoo-Windows" (seeded 1000) -> 1000, ""
//     "pakchunkFooondemand-Windows" (seeded 1000) -> 1000, "ondemand"
bool FShaderLibraryNameInfo::ParsePakChunkId(const FStringView& PakChunkName, int32& InOutChunkId, FString& OutChunkIdSuffix)
{
	const FStringView PakchunkPrefix = TEXTVIEW("pakchunk");
	if (!PakChunkName.StartsWith(PakchunkPrefix))
	{
		return false;
	}

	const FStringView Identifier = PakChunkName.RightChop(PakchunkPrefix.Len());
	int32 FirstDash = INDEX_NONE;
	Identifier.FindChar(TEXT('-'), FirstDash);
	const FStringView Token = FirstDash == INDEX_NONE ? Identifier : Identifier.Left(FirstDash);

	int32 SuffixStart = 0;
	while (SuffixStart < Token.Len() && FChar::IsDigit(Token[SuffixStart]))
	{
		++SuffixStart;
	}
	if (SuffixStart > 0)
	{
		InOutChunkId = FCString::Atoi(*FString(Token.Left(SuffixStart)));
	}
	else
	{
		if (InOutChunkId == INDEX_NONE)
		{
			return false;
		}

		// Named pakchunk: strip trailing markers to find where the name ends
		FStringView Name = Token;
		for (bool bTrimmed = true; bTrimmed;)
		{
			bTrimmed = false;
			for (const FStringView Marker : { TEXTVIEW("optional"), TEXTVIEW("ondemand"), TEXTVIEW("fatiad"), TEXTVIEW("iad") })
			{
				if (Name.EndsWith(Marker))
				{
					Name.LeftChopInline(Marker.Len());
					bTrimmed = true;
				}
			}
		}
		if (Name.IsEmpty())
		{
			return false;
		}
		SuffixStart = Name.Len();
	}

	OutChunkIdSuffix = FString(Token.RightChop(SuffixStart));
	return true;
}

struct FShaderIndexToShaderMapIndicesPair
{
	uint32 ShaderIndex;
	TArray<int32> ShaderMapIndices;

	static bool Sort(const FShaderIndexToShaderMapIndicesPair& EntryA, const FShaderIndexToShaderMapIndicesPair& EntryB)
	{
		const TArray<int32>& A = EntryA.ShaderMapIndices;
		const TArray<int32>& B = EntryB.ShaderMapIndices;
		// if the number of shadermaps is the same, we need to sort "alphabetically"
		if (A.Num() == B.Num())
		{
			for (int32 Idx = 0, Num = A.Num(); Idx < Num; ++Idx)
			{
				if (A[Idx] != B[Idx])
				{
					return A[Idx] < B[Idx];
				}
			}

			return EntryA.ShaderIndex < EntryB.ShaderIndex;
		}

		return A.Num() < B.Num();
	}
};

class FShaderCodeArchiveProcessor
{
	const bool bSeparateRaytracingShaders;
	const uint32 MaxUncompressedShaderGroupSize;
	const TStringConversion<TStringConvert<TCHAR, UTF8CHAR>> Utf8FormatName;

	FIoStoreShaderCodeArchiveHeader& OutHeader;
	const FSerializedShaderArchive* SerializedShaders;

	TArray<FShaderIndexToShaderMapIndicesPair> ShaderToShadermapsArray;

	// for statistics
	struct FProcessingStats
	{
		uint64 TotalUncompressedMemory = 0;
		uint32 MinGroupSize = MAX_uint32;
		uint32 MaxGroupSize = 0;
		int32 GroupsThatAppendedToShaderIndices = 0;
	};
	FProcessingStats Stats;

	// We want to avoid adding group indices to ShaderIndices, however looking them up sequentially is to slow. Store them here for a future ParallelFor lookup.
	TArray<TArray<uint32>> StoredGroupShaderIndices;

public:
	FShaderCodeArchiveProcessor(const FName& Format, FIoStoreShaderCodeArchiveHeader& OutHeader);

	void ProcessSerializedShaders(const FSerializedShaderArchive& SerializedShaders);

private:
	// Populates the ShaderToShadermapsArray member via information from the archive header.
	void BuildShaderToShadermapsArray();

	// First stage of processing a streak of shaders all referenced by the same set of shadermaps.
	// We begin with separating raytracing and non-raytracing shaders, so we can avoid preloading RTX in non-RT runs.
	void SplitShaderGroupForRaytracing(TArray<uint32>& CurrentShaderGroup);

	// Second stage of processing shader group. Here we potentially split the group into smaller ones (as equally as possible),
	// striving to meet limit imposed by r.ShaderCodeLibrary.MaxShaderGroupSize.
	void SplitShaderGroupBySize(TArray<uint32>& CurrentShaderGroup);

	// Third and last stage of processing the shader group. We actually add it here, and do the book-keeping.
	void AddNewShaderGroup(TArray<uint32>& ShaderIndicesInGroup);

};

FShaderCodeArchiveProcessor::FShaderCodeArchiveProcessor(const FName& Format, FIoStoreShaderCodeArchiveHeader& OutHeader)
	: bSeparateRaytracingShaders(Format == FName("PCD3D_SM5"))
	// get the effective maximum uncompressed group size (cannot be lower than 1)
	, MaxUncompressedShaderGroupSize(FMath::Max(static_cast<uint32>(GShaderCodeLibraryMaxShaderGroupSize), 1U))
	, Utf8FormatName(Format.ToString())
	, OutHeader(OutHeader)
{
}

/** Tries to find whether SequenceToFind exists as a subsequence in ExistingIndices. Returns INDEX_NONE if not found. */
static int32 FindStartOfSequenceInArray(const TArrayView<const uint32> SuperSet, const TArrayView<const uint32> SequenceToFind)
{
	check(SequenceToFind.Num() > 0);

	const uint32 FirstSequenceEntry = SequenceToFind[0];
	const int32 SequenceLength = SequenceToFind.Num();
	for (int32 SuperSetIndex = 0, SuperSetLength = SuperSet.Num(); SuperSetIndex < SuperSetLength - SequenceLength + 1; ++SuperSetIndex)
	{
		if (LIKELY(SuperSet[SuperSetIndex] != FirstSequenceEntry))
		{
			continue;
		}

		// check the rest
		bool bFoundSequence = true;
		for (int32 SequenceIndex = 1; SequenceIndex < SequenceLength; ++SequenceIndex)
		{
			checkSlow(SuperSetIndex + SequenceIndex < SuperSetLength);
			if (LIKELY(SuperSet[SuperSetIndex + SequenceIndex] != SequenceToFind[SequenceIndex]))
			{
				bFoundSequence = false;
				break;
			}
		}

		if (UNLIKELY(bFoundSequence))
		{
			return SuperSetIndex;
		}
	}

	return INDEX_NONE;
}

void FShaderCodeArchiveProcessor::ProcessSerializedShaders(const FSerializedShaderArchive& InSerializedShaders)
{
	// Load up serialized shaders and populate archive header
	SerializedShaders = &InSerializedShaders;

	OutHeader.ShaderMapHashes = SerializedShaders->GetShaderMapHashes();
	OutHeader.ShaderHashes = SerializedShaders->GetShaderHashes();
	// shader group hashes will be populated later

	OutHeader.ShaderMapEntries.Empty(SerializedShaders->GetShaderMapEntries().Num());
	for (const FShaderMapEntry& ShaderMapEntry : SerializedShaders->GetShaderMapEntries())
	{
		FIoStoreShaderMapEntry& IoStoreShaderMapEntry = OutHeader.ShaderMapEntries.AddDefaulted_GetRef();
		IoStoreShaderMapEntry.ShaderIndicesOffset = ShaderMapEntry.ShaderIndicesOffset;
		IoStoreShaderMapEntry.NumShaders = ShaderMapEntry.NumShaders;
	}

	// indices should be copied before grouping as the groups will append to the array
	OutHeader.ShaderIndices = SerializedShaders->GetShaderIndices();

	// shader entries are copied, the remainder of the field will be assigned when splitting into groups
	OutHeader.ShaderEntries.Empty(SerializedShaders->GetShaderEntries().Num());
	for (const FShaderCodeEntry& ShaderEntry : SerializedShaders->GetShaderEntries())
	{
		FIoStoreShaderCodeEntry& IoStoreShaderEntry = OutHeader.ShaderEntries.AddDefaulted_GetRef();
		IoStoreShaderEntry.Frequency = ShaderEntry.GetFrequency();
		IoStoreShaderEntry.PipelineUsage = static_cast<uint64>(ShaderEntry.GetPipelineUsage());
	}

	BuildShaderToShadermapsArray();

	// now split this into streaks of shaders that are referenced by the same set of shadermaps and compress
	TArray<uint32> CurrentShaderGroup;
	TArray<int32> LastShadermapSetSeen;
	for (const FShaderIndexToShaderMapIndicesPair& ShaderIndexInfo : ShaderToShadermapsArray)
	{
		// if we have have just started the group, we don't check the last seen
		if (UNLIKELY(CurrentShaderGroup.IsEmpty()))
		{
			CurrentShaderGroup.Add(ShaderIndexInfo.ShaderIndex);
			LastShadermapSetSeen = ShaderIndexInfo.ShaderMapIndices;
		}
		else if (UNLIKELY(LastShadermapSetSeen != ShaderIndexInfo.ShaderMapIndices))
		{
			SplitShaderGroupForRaytracing(CurrentShaderGroup);

			// reset the collection, but don't forget to add to it the current element
			CurrentShaderGroup.SetNum(1);
			CurrentShaderGroup[0] = ShaderIndexInfo.ShaderIndex;
			LastShadermapSetSeen = ShaderIndexInfo.ShaderMapIndices;
		}
		else
		{
			// keep adding to the same group
			CurrentShaderGroup.Add(ShaderIndexInfo.ShaderIndex);
		}
	}
	// add the last group
	if (!CurrentShaderGroup.IsEmpty())
	{
		SplitShaderGroupForRaytracing(CurrentShaderGroup);
	}

	// now, try to see if we can look up group's indices in the existing ShaderIndicesArray to avoid storing them there.
	checkf(StoredGroupShaderIndices.Num() == OutHeader.ShaderGroupEntries.Num(), TEXT("We should have stored shader indices for all groups."));
	ParallelFor(StoredGroupShaderIndices.Num(),
		[this](int32 ShaderGroupIndex)
		{
			const TArray<uint32>& ShaderIndicesInGroup = StoredGroupShaderIndices[ShaderGroupIndex];
			FIoStoreShaderGroupEntry& GroupEntry = OutHeader.ShaderGroupEntries[ShaderGroupIndex];
			// See if we can find indices in that order somewhere in the ShaderIndices array already, to avoid adding new indices.
			// We are looking in the read-only original array, because there's no sense to look in OutHeader.ShaderIndices - groups don't overlap,
			// so we know that newly added (by some previous group) indices aren't useful for us.
			const int32 ExistingOffset = FindStartOfSequenceInArray(SerializedShaders->GetShaderIndices(), ShaderIndicesInGroup);
			if (ExistingOffset != INDEX_NONE)
			{
				GroupEntry.ShaderIndicesOffset = static_cast<uint32>(ExistingOffset);
			}
			else
			{
				GroupEntry.ShaderIndicesOffset = MAX_uint32;
			}
		}
	);

	// Now append all the groups that weren't found to the end of ShaderIndices, slow (we could have done that in above ParallelFor, with a lock), but good for determinism
	for (int32 ShaderGroupIndex = 0, NumGroups = OutHeader.ShaderGroupEntries.Num(); ShaderGroupIndex < NumGroups; ++ShaderGroupIndex)
	{
		FIoStoreShaderGroupEntry& GroupEntry = OutHeader.ShaderGroupEntries[ShaderGroupIndex];

		if (GroupEntry.ShaderIndicesOffset == MAX_uint32)
		{
			const TArray<uint32>& ShaderIndicesInGroup = StoredGroupShaderIndices[ShaderGroupIndex];
			GroupEntry.ShaderIndicesOffset = OutHeader.ShaderIndices.Num();
			OutHeader.ShaderIndices.Append(ShaderIndicesInGroup);
			Stats.GroupsThatAppendedToShaderIndices++;
		}
	}

	// Validate and log stats
	checkf(OutHeader.ShaderEntries.Num() == SerializedShaders->GetShaderEntries().Num(),
		TEXT("Error creating IoStoreShaderArchive header - shader entries differ (%d in IoStore, %d original). Bug in grouping logic?"),
		OutHeader.ShaderEntries.Num(), SerializedShaders->GetShaderEntries().Num());
	checkf(OutHeader.ShaderGroupIoHashes.Num() == OutHeader.ShaderGroupEntries.Num(),
		TEXT("Error creating IoStoreShaderArchive header - mismatch between shader group hashes and descriptors (%d descriptors, %d hashes). Bug in grouping logic?"),
		OutHeader.ShaderGroupEntries.Num(), OutHeader.ShaderGroupIoHashes.Num());

	const int32 NumShaderGroupEntries = OutHeader.ShaderGroupEntries.Num();
	UE_LOGF(LogShaderLibrary, Display,
		"Created IoStoreShaderArchive header: shaders grouped in %d groups (%d of them didn't need new indices), average uncompressed size %llu bytes, min %u bytes, max %u bytes (r.ShaderCodeLibrary.MaxShaderGroupSize=%u)",
		NumShaderGroupEntries,
		NumShaderGroupEntries - Stats.GroupsThatAppendedToShaderIndices,
		NumShaderGroupEntries > 0 ? Stats.TotalUncompressedMemory / static_cast<uint64>(NumShaderGroupEntries) : 0llu,
		Stats.MinGroupSize,
		Stats.MaxGroupSize,
		MaxUncompressedShaderGroupSize);
}

void FShaderCodeArchiveProcessor::BuildShaderToShadermapsArray()
{
	ShaderToShadermapsArray.AddDefaulted(OutHeader.ShaderEntries.Num());

	{
		FCriticalSection ShaderLocks[1024];
		// for each shader, find all the shadermaps it belongs to
		ParallelFor(OutHeader.ShaderMapEntries.Num(),
			[this, &ShaderLocks](int32 ShaderMapIndex)
			{
				const FIoStoreShaderMapEntry& ShaderMapEntry = OutHeader.ShaderMapEntries[ShaderMapIndex];
				const int32 ShaderIndicesRange[2] =
				{
					ShaderMapEntry.ShaderIndicesOffset,
					ShaderMapEntry.ShaderIndicesOffset + ShaderMapEntry.NumShaders
				};
				for (int32 ShaderIndicesEntryIndex = ShaderIndicesRange[0]; ShaderIndicesEntryIndex < ShaderIndicesRange[1]; ++ShaderIndicesEntryIndex)
				{
					// add this shadermap as a dependency.
					const int32 ShaderIndex = OutHeader.ShaderIndices[ShaderIndicesEntryIndex];
					const int32 ShaderLockNumber = ShaderIndex % UE_ARRAY_COUNT(ShaderLocks);
					FScopeLock Locker(&ShaderLocks[ShaderLockNumber]);
					ShaderToShadermapsArray[ShaderIndex].ShaderMapIndices.Add(ShaderMapIndex);
				}
			}
		);
	}

	// sort shadermaps entries in shaders
	{
		constexpr int32 kShaderSortedPerThread = 1024;
		const int32 NumThreads = (ShaderToShadermapsArray.Num() / kShaderSortedPerThread) + 1;
		ParallelFor(NumThreads,
			[this, kShaderSortedPerThread](int32 ThreadIndex)
			{
				const int32 ShaderIndexStart = ThreadIndex * kShaderSortedPerThread;
				const int32 ShaderIndexEnd = FMath::Min(ShaderIndexStart + kShaderSortedPerThread, ShaderToShadermapsArray.Num());
				for (int32 ShaderIndex = ShaderIndexStart; ShaderIndex < ShaderIndexEnd; ++ShaderIndex)
				{
					ShaderToShadermapsArray[ShaderIndex].ShaderMapIndices.Sort();
				}
			},
			EParallelForFlags::Unbalanced
		);
	}

	// now assigning the indices in the array so we can sort it
	for (int32 ShaderIndex = 0, Num = ShaderToShadermapsArray.Num(); ShaderIndex < Num; ++ShaderIndex)
	{
		// check that no shader is unreferenced
		checkf(!ShaderToShadermapsArray[ShaderIndex].ShaderMapIndices.IsEmpty(),
			TEXT("Error converting to IoStore archive: shader (index=%d) is not referenced by any of the shadermaps!"), ShaderIndex);
		ShaderToShadermapsArray[ShaderIndex].ShaderIndex = ShaderIndex;
	}

	// sort the mapping so the first are shaders that are referenced by a smaller number of shadermaps, then by index for determinism
	Algo::Sort(ShaderToShadermapsArray, FShaderIndexToShaderMapIndicesPair::Sort);
}

void FShaderCodeArchiveProcessor::SplitShaderGroupForRaytracing(TArray<uint32>& CurrentShaderGroup)
{
	if (!bSeparateRaytracingShaders)
	{
		SplitShaderGroupBySize(CurrentShaderGroup);
	}
	else
	{
		// The streak changed. Create the group, but first, determine if the group needs to be split in two because of the raytracing shaders.
		// We want to isolate them into separate groups so their preload can be skipped if raytracing is off.
		TArray<uint32> RaytracingShaders;
		TArray<uint32> NonraytracingShaders;
		for (int32 ShaderIndex : CurrentShaderGroup)
		{
			if (LIKELY(!IsRayTracingShaderFrequency(static_cast<EShaderFrequency>(OutHeader.ShaderEntries[ShaderIndex].Frequency))))
			{
				NonraytracingShaders.Add(ShaderIndex);
			}
			else
			{
				RaytracingShaders.Add(ShaderIndex);
			}
		}
		check(CurrentShaderGroup.Num() == NonraytracingShaders.Num() + RaytracingShaders.Num());

		if (LIKELY(!NonraytracingShaders.IsEmpty()))
		{
			SplitShaderGroupBySize(NonraytracingShaders);
		}
		if (UNLIKELY(!RaytracingShaders.IsEmpty()))
		{
			SplitShaderGroupBySize(RaytracingShaders);
		}
	}
}

void FShaderCodeArchiveProcessor::SplitShaderGroupBySize(TArray<uint32>& CurrentShaderGroup)
{
	// calculate current group size
	uint32 GroupSize = 0;
	const TArrayView<const FShaderCodeEntry> ShaderEntries = SerializedShaders->GetShaderEntries();
	for (uint32 ShaderIdx : CurrentShaderGroup)
	{
		GroupSize += ShaderEntries[ShaderIdx].GetUncompressedSize();
	}

	if (LIKELY(GroupSize <= MaxUncompressedShaderGroupSize || CurrentShaderGroup.Num() == 1))
	{
		AddNewShaderGroup(CurrentShaderGroup);
	}
	else
	{
		// split the shaders evenly into N new groups (don't allow more new groups than there are shaders)
		int32 NumNewGroups = FMath::Min(static_cast<int32>(GroupSize / MaxUncompressedShaderGroupSize + 1), CurrentShaderGroup.Num());
		checkf(NumNewGroups > 1, TEXT("Off by one error in group count calculation? NumNewGroups=%d, GroupSize=%u, MaxUncompressedShaderGroupSize=%u, CurrentShaderGroup.Num()=%d"), NumNewGroups, GroupSize, MaxUncompressedShaderGroupSize, CurrentShaderGroup.Num());

		TArray<TArray<uint32>> NewGroups;
		TArray<uint32> NewGroupSizes;
		NewGroups.AddDefaulted(NumNewGroups);
		NewGroupSizes.AddZeroed(NumNewGroups);

		// sort the shaders descending, as this is easier to split (greedy algorithm)
		CurrentShaderGroup.Sort(
			[this](const int32 ShaderIndexA, const int32 ShaderIndexB)
			{
				const TArrayView<const FShaderCodeEntry> ShaderEntries = SerializedShaders->GetShaderEntries();
				const FShaderCodeEntry& ShaderEntryA = ShaderEntries[ShaderIndexA];
				const FShaderCodeEntry& ShaderEntryB = ShaderEntries[ShaderIndexB];
				uint32 UncompressedSizeA = ShaderEntryA.GetUncompressedSize();
				uint32 UncompressedSizeB = ShaderEntryB.GetUncompressedSize();
				if (UncompressedSizeA != UncompressedSizeB)
				{
					return UncompressedSizeA > UncompressedSizeB;
				}
				if (ShaderEntryA.Size != ShaderEntryB.Size)
				{
					return ShaderEntryA.Size > ShaderEntryB.Size;
				}
				EShaderFrequency FrequencyA = ShaderEntryA.GetFrequency();
				EShaderFrequency FrequencyB = ShaderEntryB.GetFrequency();
				if (FrequencyA != FrequencyB)
				{
					return FrequencyA > FrequencyB;
				}
				return ShaderEntryA.Offset > ShaderEntryB.Offset;
			}
		);

		for (int32 ShaderIdx : CurrentShaderGroup)
		{
			// add the shader to the group of smallest size
			int32 SmallestNewGroupIdx = 0;
			for (int32 IdxNewGroup = 1; IdxNewGroup < NumNewGroups; ++IdxNewGroup)
			{
				if (NewGroupSizes[IdxNewGroup] < NewGroupSizes[SmallestNewGroupIdx])
				{
					SmallestNewGroupIdx = IdxNewGroup;
				}
			}

			NewGroups[SmallestNewGroupIdx].Add(ShaderIdx);
			NewGroupSizes[SmallestNewGroupIdx] += ShaderEntries[ShaderIdx].GetUncompressedSize();
		}

#if DO_CHECK // sanity checks
		uint32 NewGroupTotalSize = 0;
		for (uint32 NewGroupSize : NewGroupSizes)
		{
			NewGroupTotalSize += NewGroupSize;
		}
		checkf(NewGroupTotalSize == GroupSize, TEXT("Original shader group was of size %u bytes, which was larger than limit %u, but it was split into %d group of total size %u, which is not %u - sizes must agree"),
			GroupSize,
			MaxUncompressedShaderGroupSize,
			NumNewGroups,
			NewGroupTotalSize, GroupSize
		);
#endif

		for (TArray<uint32>& NewGroup : NewGroups)
		{
			// note there can be empty groups (take a very edge case of MaxUncompressedShaderGroupSize = 2 bytes and a shader group of 1 shader)
			if (!NewGroup.IsEmpty())
			{
				AddNewShaderGroup(NewGroup);
			}
		}
	}
}

void FShaderCodeArchiveProcessor::AddNewShaderGroup(TArray<uint32>& ShaderIndicesInGroup)
{
	// first, sort the shaders by uncompressed size, as this was found to compress better
	ShaderIndicesInGroup.Sort(
		[this](const int32 ShaderIndexA, const int32 ShaderIndexB)
		{
			const FShaderCodeEntry& ShaderEntryA = SerializedShaders->GetShaderEntries()[ShaderIndexA];
			const FShaderCodeEntry& ShaderEntryB = SerializedShaders->GetShaderEntries()[ShaderIndexB];
			uint32 UncompressedSizeA = ShaderEntryA.GetUncompressedSize();
			uint32 UncompressedSizeB = ShaderEntryB.GetUncompressedSize();
			if (UncompressedSizeA != UncompressedSizeB)
			{
				return UncompressedSizeA < UncompressedSizeB;
			}
			if (ShaderEntryA.Size != ShaderEntryB.Size)
			{
				return ShaderEntryA.Size < ShaderEntryB.Size;
			}
			EShaderFrequency FrequencyA = ShaderEntryA.GetFrequency();
			EShaderFrequency FrequencyB = ShaderEntryB.GetFrequency();
			if (FrequencyA != FrequencyB)
			{
				return FrequencyA < FrequencyB;
			}
			return ShaderEntryA.Offset < ShaderEntryB.Offset;
		}
	);

	// add a new group entry
	const int32 CurrentGroupIdx = OutHeader.ShaderGroupEntries.Num();
	FIoStoreShaderGroupEntry& GroupEntry = OutHeader.ShaderGroupEntries.AddDefaulted_GetRef();
	StoredGroupShaderIndices.Add(ShaderIndicesInGroup);
	GroupEntry.NumShaders = ShaderIndicesInGroup.Num();
	// ShaderIndicesOffset will be filled later, once we know all the groups (see comment about StoredGroupShaderIndices above).

	const TArrayView<const FShaderHash> ShaderHashes = SerializedShaders->GetShaderHashes();
	const TArrayView<const FShaderCodeEntry> ShaderEntries = SerializedShaders->GetShaderEntries();

	// update shader entries both with the group number and their uncompressed offset in the group
	// we use 128-bit xxhash explicitly here rather than FShaderHash as the IO chunk IDs are 11 bytes + 1 byte type
	FXxHash128Builder GroupHasher;
	uint32 CurrentGroupSize = 0;
	for (int32 ShaderIdxIdx = 0, NumIdxIdx = ShaderIndicesInGroup.Num(); ShaderIdxIdx < NumIdxIdx; ++ShaderIdxIdx)
	{
		int32 ShaderIndex = ShaderIndicesInGroup[ShaderIdxIdx];
		FIoStoreShaderCodeEntry& IoStoreShaderEntry = OutHeader.ShaderEntries[ShaderIndex];
		IoStoreShaderEntry.ShaderGroupIndex = CurrentGroupIdx;
		IoStoreShaderEntry.SetUncompressedOffsetInGroup(CurrentGroupSize);

		// group hash is constructed from hashing the shaders in the group.
		GroupHasher.Update(reinterpret_cast<const uint8*>(&ShaderHashes[ShaderIndex].Hash), sizeof(FShaderHash));
		// shader hash as of now excludes optional data, so we cannot rely on it, especially across the shader formats. Make the group hash a bit more robust by including the shader size in it.
		uint32 UncompressedSize = ShaderEntries[ShaderIndex].GetUncompressedSize();
		GroupHasher.Update(reinterpret_cast<const uint8*>(&UncompressedSize), sizeof(UncompressedSize));

		CurrentGroupSize += UncompressedSize;
	}

	// Shader hashes cannot be used to uniquely identify across shader formats due to aforementioned exclusion of optional data from it.
	// Include the shader format (in a platform-agnostic way) into the group hash to lower the risk of collision of shaders of different formats.
	GroupHasher.Update(reinterpret_cast<const uint8*>(Utf8FormatName.Get()), Utf8FormatName.Length());
	static_assert(sizeof(uint8) == sizeof(UTF8CHAR), "Unexpected UTF-8 char size.");

	GroupEntry.UncompressedSize = CurrentGroupSize;
	FXxHash128 Hash = GroupHasher.Finalize();
	uint8 HashBytes[16];
	Hash.ToByteArray(HashBytes);
	OutHeader.ShaderGroupIoHashes.Add(ShaderCodeArchive::GetShaderCodeChunkId(HashBytes));

	Stats.TotalUncompressedMemory += CurrentGroupSize;
	Stats.MinGroupSize = FMath::Min(Stats.MinGroupSize, CurrentGroupSize);
	Stats.MaxGroupSize = FMath::Max(Stats.MaxGroupSize, CurrentGroupSize);
}

void FIoStoreShaderCodeArchive::CreateIoStoreShaderCodeArchiveHeader(const FName& Format, const FSerializedShaderArchive& SerializedShaders, FIoStoreShaderCodeArchiveHeader& OutHeader)
{
	// Higher level description of the group splitting algo that follows:
	// We compress together shaders that are loaded together (all other strategies, like grouping similar shaders, were found to compress better but not reduce RAM usage).
	// For that, we find for each shader which shadermaps are referencing it (often times it will be just one, but for some simple and shared shaders it can be thousands).
	// We group the shaders by those sets of shadermaps - all shaders referenced by the same shadermap(s) are a candidate for being a single group. Then we potentially split this candidate group
	// into raytracing and non-raytracing groups (so we can avoid preloading RTX shaders run-time if RTX is disabled), and then each of those is potentially split further by size
	// (to avoid too large groups that will take too much time to decompress - this is regulated by r.ShaderCodeLibrary.MaxShaderGroupSize). The results of that process (note, it can still be
	// a single group) is added to the header.
	// Each group's indices, like in case of shadermaps, are stored in ShaderIndices array. Before we append a new group's indices however, we look if we can find an existing range that we can reuse.
	FShaderCodeArchiveProcessor ArchiveProcessor(Format, OutHeader);
	ArchiveProcessor.ProcessSerializedShaders(SerializedShaders);
}

FArchive& operator <<(FArchive& Ar, FIoStoreShaderCodeArchiveHeader& Ref)
{
	Ar << Ref.ShaderMapHashes;
	Ar << Ref.ShaderHashes;
	Ar << Ref.ShaderGroupIoHashes;
	Ar << Ref.ShaderMapEntries;
	Ar << Ref.ShaderEntries;
	Ar << Ref.ShaderGroupEntries;
	Ar << Ref.ShaderIndices;
	Ar << Ref.Flags;
	return Ar;
}

void FIoStoreShaderCodeArchive::SaveIoStoreShaderCodeArchive(const FIoStoreShaderCodeArchiveHeader& Header, FArchive& OutLibraryAr)
{
	uint32 Version = CurrentVersion;
	OutLibraryAr << Version;
	OutLibraryAr << const_cast<FIoStoreShaderCodeArchiveHeader &>(Header);
}

/**
 * Checks every index the header's lookups follow, so a truncated or corrupt library is rejected when it is loaded rather than
 * read out of bounds later. Shader hashes and entries share the shader index, and group hashes and entries the group index.
 */
static bool IsIoStoreShaderCodeArchiveHeaderValid(const FIoStoreShaderCodeArchiveHeader& Header)
{
	if (Header.ShaderMapHashes.Num() != Header.ShaderMapEntries.Num()
		|| Header.ShaderHashes.Num() != Header.ShaderEntries.Num()
		|| Header.ShaderGroupIoHashes.Num() != Header.ShaderGroupEntries.Num())
	{
		return false;
	}

	const uint64 NumShaderIndices = static_cast<uint64>(Header.ShaderIndices.Num());
	for (const FIoStoreShaderMapEntry& ShaderMapEntry : Header.ShaderMapEntries)
	{
		// The cook never writes an empty shader map (FShaderCodeArchive asserts NumShaders > 0), and one would resolve to no chunks.
		if (ShaderMapEntry.NumShaders == 0
			|| static_cast<uint64>(ShaderMapEntry.ShaderIndicesOffset) + ShaderMapEntry.NumShaders > NumShaderIndices)
		{
			return false;
		}
	}
	for (const FIoStoreShaderGroupEntry& GroupEntry : Header.ShaderGroupEntries)
	{
		// Groups are built from the shaders assigned to them, so an empty one is malformed, and it would count as ray tracing only.
		if (GroupEntry.NumShaders == 0
			|| static_cast<uint64>(GroupEntry.ShaderIndicesOffset) + GroupEntry.NumShaders > NumShaderIndices)
		{
			return false;
		}
	}

	const uint64 NumShaders = static_cast<uint64>(Header.ShaderEntries.Num());
	for (const uint32 ShaderIndex : Header.ShaderIndices)
	{
		if (ShaderIndex >= NumShaders)
		{
			return false;
		}
	}

	const uint64 NumShaderGroups = static_cast<uint64>(Header.ShaderGroupEntries.Num());
	for (const FIoStoreShaderCodeEntry& ShaderEntry : Header.ShaderEntries)
	{
		if (ShaderEntry.ShaderGroupIndex >= NumShaderGroups)
		{
			return false;
		}
	}
	return true;
}

bool FIoStoreShaderCodeArchive::LoadIoStoreShaderCodeArchiveHeader(FArchive& LibraryAr, FIoStoreShaderCodeArchiveHeader& OutHeader)
{
	uint32 Version = 0;
	LibraryAr << Version;
	if (LibraryAr.IsError() || Version != CurrentVersion)
	{
		return false;
	}
	LibraryAr << OutHeader;
	return !LibraryAr.IsError() && IsIoStoreShaderCodeArchiveHeaderValid(OutHeader);
}

/** Returns true if every shader in the group is a ray tracing shader, so the group is not needed while ray tracing is off. */
static bool GroupOnlyContainsRayTracingShaders(const FIoStoreShaderCodeArchiveHeader& Header, int32 ShaderGroupIndex)
{
	const FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[ShaderGroupIndex];
	for (uint32 ShaderIdxIdx = GroupEntry.ShaderIndicesOffset, StopIdxIdx = GroupEntry.ShaderIndicesOffset + GroupEntry.NumShaders; ShaderIdxIdx < StopIdxIdx; ++ShaderIdxIdx)
	{
		const int32 ShaderIndex = Header.ShaderIndices[ShaderIdxIdx];
		if (!IsRayTracingShaderFrequency(static_cast<EShaderFrequency>(Header.ShaderEntries[ShaderIndex].Frequency)))
		{
			return false;
		}
	}
	return true;
}

void FIoStoreShaderCodeArchiveHeader::ForEachShaderGroupChunkInShaderMap(int32 ShaderMapIndex, bool bSkipRayTracingOnlyGroups, TFunctionRef<void(const FIoChunkId&)> Callback) const
{
	const FIoStoreShaderMapEntry& ShaderMapEntry = ShaderMapEntries[ShaderMapIndex];
	for (uint32 Index = 0u; Index < ShaderMapEntry.NumShaders; ++Index)
	{
		const int32 ShaderIndex = ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + Index];
		const int32 ShaderGroupIndex = static_cast<int32>(ShaderEntries[ShaderIndex].ShaderGroupIndex);
		if (bSkipRayTracingOnlyGroups && GroupOnlyContainsRayTracingShaders(*this, ShaderGroupIndex))
		{
			continue;
		}
		Callback(ShaderGroupIoHashes[ShaderGroupIndex]);
	}
}

// Dumps all shader, shader map, and shader group hashes and how they are connected to a text file for debugging purposes.
static void DumpShaderCodeArchiveHashes(const FIoStoreShaderCodeArchiveHeader& InLibraryHeader, FArchive& Ar)
{
	FString DebugOutput;

	// Build shader-to-shadermap links for faster access
	TMap<FShaderHash, TSet<FShaderHash>> ShaderToShaderMaps;
	for (int32 ShaderMapIndex = 0; ShaderMapIndex < InLibraryHeader.ShaderMapEntries.Num(); ++ShaderMapIndex)
	{
		const FShaderHash& ShaderMapHash = InLibraryHeader.ShaderMapHashes[ShaderMapIndex];
		InLibraryHeader.ForEachShaderInShaderMap(ShaderMapIndex, [&](int32 ShaderIndex)
		{
			TSet<FShaderHash>& ShaderMapHahses = ShaderToShaderMaps.FindOrAdd(InLibraryHeader.ShaderHashes[ShaderIndex]);
			ShaderMapHahses.Add(ShaderMapHash);
		});
	}

	// Dump hashes of all IoChunks with their shaders and associated shadermaps
	DebugOutput.Appendf(TEXT("--------------- ShaderGroupIoHashes: ---------------\n"));
	for (int32 GroupIndex = 0; GroupIndex < InLibraryHeader.ShaderGroupIoHashes.Num(); ++GroupIndex)
	{
		const FIoChunkId& ShaderGroupChunkId = InLibraryHeader.ShaderGroupIoHashes[GroupIndex];
		const FIoStoreShaderGroupEntry& GroupEntry = InLibraryHeader.ShaderGroupEntries[GroupIndex];
		DebugOutput.Appendf(TEXT("IoChunk %s (%d shaders)\n"), *LexToString(ShaderGroupChunkId), GroupEntry.NumShaders);

		InLibraryHeader.ForEachShaderInGroup(GroupIndex, [&](int32 ShaderIndex)
		{
			const FShaderHash& ShaderHash = InLibraryHeader.ShaderHashes[ShaderIndex];
			DebugOutput.Appendf(TEXT("  %s"), *LexToString(ShaderHash));

			// Append all shadermaps that reference this shader
			if (const TSet<FShaderHash>* FoundShaderMaps = ShaderToShaderMaps.Find(ShaderHash))
			{
				DebugOutput.Append(TEXT(" (Referenced By Shadermaps: "));
				bool bIsFirstEntry = true;
				for (const FShaderHash& ShaderMapHash : *FoundShaderMaps)
				{
					if (!bIsFirstEntry)
					{
						DebugOutput.Append(TEXT(", "));
					}
					DebugOutput.Append(LexToString(ShaderMapHash));
					bIsFirstEntry = false;
				}
				DebugOutput.Append(TEXT(")"));
			}
			else
			{
				DebugOutput.Append(TEXT(" (No Shadermap References)"));
			}

			DebugOutput.Append(TEXT("\n"));
		});
		DebugOutput.Append(TEXT("\n"));
	}
	DebugOutput.Append(TEXT("\n\n\n"));

	// Dump hashes of all shadermaps with their shaders
	DebugOutput.Appendf(TEXT("--------------- ShaderMapHashes: ---------------\n"));
	for (int32 ShaderMapIndex = 0; ShaderMapIndex < InLibraryHeader.ShaderMapEntries.Num(); ++ShaderMapIndex)
	{
		const FIoStoreShaderMapEntry& ShaderMapEntry = InLibraryHeader.ShaderMapEntries[ShaderMapIndex];
		DebugOutput.Appendf(TEXT("ShaderMap %s (%d shaders)\n"), *LexToString(InLibraryHeader.ShaderMapHashes[ShaderMapIndex]), ShaderMapEntry.NumShaders);
		InLibraryHeader.ForEachShaderInShaderMap(ShaderMapIndex, [&](int32 ShaderIndex)
		{
			const FShaderHash& ShaderHash = InLibraryHeader.ShaderHashes[ShaderIndex];
			DebugOutput.Appendf(TEXT("  %s\n"), *LexToString(ShaderHash));
		});
		DebugOutput.Append(TEXT("\n"));
	}

	FTCHARToUTF8 DebugOutputUtf8Converter(*DebugOutput);
	Ar.Serialize(const_cast<UTF8CHAR*>(reinterpret_cast<const UTF8CHAR*>(DebugOutputUtf8Converter.Get())), DebugOutputUtf8Converter.Length());
}

FRHIShaderLibrary* CreateShaderCodeArchiveFromChunk(
	EShaderPlatform Platform, const FString& LibraryName, FIoDispatcher& Dispatcher, bool bAllowZen)
{
	const FName PlatformName(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString());
	FString ArchiveName = LibraryName;
	if (CVarShaderCodeLibraryUseFallbackLibraries.GetValueOnAnyThread())
	{
		const FString FallbackName = ShaderCodeArchive::GetFallbackLibraryName(LibraryName);
		if (Dispatcher.DoesChunkExist(ShaderCodeArchive::GetShaderCodeArchiveChunkId(FallbackName, PlatformName)))
		{
			ArchiveName = FallbackName;
			UE_LOGF(LogShaderLibrary, Display, "Using fallback shader archive %ls for library %ls", *ArchiveName, *LibraryName);
		}
	}
	const FIoChunkId HeaderChunkId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(ArchiveName, PlatformName);
	if (!Dispatcher.DoesChunkExist(HeaderChunkId))
	{
		return nullptr;
	}

	FIoBatch Batch = Dispatcher.NewBatch();
	FIoRequest Request = Batch.Read(HeaderChunkId, FIoReadOptions(), IoDispatcherPriority_Max);
	FEvent* Event = FPlatformProcess::GetSynchEventFromPool();
	Batch.IssueAndTriggerEvent(Event);
	Event->Wait();
	FPlatformProcess::ReturnSynchEventToPool(Event);
	const FIoBuffer* Header = bAllowZen ? Request.GetResult() : &Request.GetResultOrDie();
	if (!Header || Header->DataSize() < sizeof(uint32))
	{
		return nullptr;
	}
	const uint8* Data = Header->Data();
	const uint32 Tag = static_cast<uint32>(Data[0]) | static_cast<uint32>(Data[1]) << 8
		| static_cast<uint32>(Data[2]) << 16 | static_cast<uint32>(Data[3]) << 24;
	FMemoryView Bytes(Data, Header->DataSize());
	if (bAllowZen && Tag == UE::ShaderLibrary::Zen::LibraryIndexTag)
	{
		return CreateZenShaderCodeArchiveFromIndex(Platform, LibraryName, Dispatcher, Bytes);
	}
	if (bAllowZen && Tag == UE::ShaderLibrary::Zen::RuntimeHeaderTag)
	{
		return CreateZenShaderCodeArchiveFromHeader(Platform, LibraryName, ArchiveName, Dispatcher, Bytes);
	}
	// The packed decoder owns version validation, factory overrides and canonical-table setup.
	FIoStoreShaderCodeArchive* Library = FIoStoreShaderCodeArchive::CreateFromHeader(Platform, LibraryName, Dispatcher, Bytes);
	if (Library)
	{
		Library->OnCreated(ArchiveName != LibraryName);
	}
	return Library;
}

FRHIShaderLibrary* CreateDirectZenShaderCodeArchive(
	EShaderPlatform Platform, const FString& LibraryName, FIoDispatcher& Dispatcher)
{
	return CreateShaderCodeArchiveFromChunk(Platform, LibraryName, Dispatcher, true);
}

FIoStoreShaderCodeArchive* FIoStoreShaderCodeArchive::Create(EShaderPlatform InPlatform, const FString& InLibraryName, FIoDispatcher& InIoDispatcher)
{
	return static_cast<FIoStoreShaderCodeArchive*>(
		CreateShaderCodeArchiveFromChunk(InPlatform, InLibraryName, InIoDispatcher, false));
}

FIoStoreShaderCodeArchive* FIoStoreShaderCodeArchive::CreateFromHeader(
	EShaderPlatform InPlatform, const FString& InLibraryName, FIoDispatcher& InIoDispatcher, FMemoryView HeaderBytes)
{
	const FName PlatformName = FName(FDataDrivenShaderPlatformInfo::GetShaderFormat(InPlatform).ToString() + TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(InPlatform).ToString());
	FMemoryReaderView Ar(HeaderBytes);
	uint32 Version = 0;
	Ar << Version;
	if (Version == CurrentVersion)
	{
		FIoStoreShaderCodeArchive* Library;
		if (IoStoreShaderCodeArchiveFactory)
		{
			Library = IoStoreShaderCodeArchiveFactory(InPlatform, InLibraryName, InIoDispatcher);
		}
		else
		{
			Library = new FIoStoreShaderCodeArchive(InPlatform, InLibraryName, InIoDispatcher);
		}
		Ar << Library->Header;

		// Dematerialized? The shared table loads before any shader
		if (EnumHasAnyFlags(Library->Header.Flags, EIoStoreShaderCodeArchiveFlags::Dematerialized))
		{
			Library->MaterializationTableRef = FShaderMaterializationTableRegistry::Get().FindOrLoadTable(InPlatform, InIoDispatcher);
			if (!Library->MaterializationTableRef)
			{
				UE_LOGF(LogShaderLibrary, Fatal, "Shader library '%ls' is dematerialized but its canonical table is missing", *InLibraryName);
			}

			UE_LOGF(LogShaderLibrary, Display, "Using shared canonical table for shader library '%ls'", *InLibraryName);

			// Group caches only serve dematerialized libraries, a zero size disables one
			Library->bDecodedGroupCache = CVarShaderCodeLibraryDecodedGroupCacheMB.GetValueOnAnyThread() > 0;
			Library->bGroupStateCache = CVarShaderCodeLibraryColumnStateCacheMB.GetValueOnAnyThread() > 0 && Library->Header.ShaderGroupEntries.ContainsByPredicate([](const FIoStoreShaderGroupEntry& Group) { return Group.IsColumnGroup(); });
			if (Library->bDecodedGroupCache || Library->bGroupStateCache)
			{
				Library->TrimTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(Library, &FIoStoreShaderCodeArchive::TrimCaches), GShaderCodeLibraryCacheTickSeconds);
			}
		}

		{
			const uint32 HashSize = FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(Library->Header.ShaderMapHashes.Num()));
			Library->ShaderMapHashTable.Clear(HashSize, Library->Header.ShaderMapHashes.Num());
			for (int32 Index = 0, Num = Library->Header.ShaderMapHashes.Num(); Index < Num; ++Index)
			{
				const uint32 Key = GetTypeHash(Library->Header.ShaderMapHashes[Index]);
				Library->ShaderMapHashTable.Add(Key, Index);
			}
		}
		{
			const uint32 HashSize = FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(Library->Header.ShaderHashes.Num()));
			Library->ShaderHashTable.Clear(HashSize, Library->Header.ShaderHashes.Num());
			for (int32 Index = 0, Num = Library->Header.ShaderHashes.Num(); Index < Num; ++Index)
			{
				const uint32 Key = GetTypeHash(Library->Header.ShaderHashes[Index]);
				Library->ShaderHashTable.Add(Key, Index);
			}
		}

		Library->DebugVisualizer.Initialize(Library->Header.ShaderEntries.Num());

		// Dump debug info if enabled
		if (FParse::Param(FCommandLine::Get(), TEXT("DumpShaderLibraryHashes")))
		{
			if (!Library->Header.ShaderGroupIoHashes.IsEmpty() ||
				!Library->Header.ShaderHashes.IsEmpty() ||
				!Library->Header.ShaderMapHashes.IsEmpty())
			{
				const FString DumpPath = GetShaderDebugInfoPath();
				if (!FPaths::DirectoryExists(DumpPath))
				{
					MakeDebugDirectoryTreeGuarded(*DumpPath);
				}
				const FString DumpFilename = FPaths::Combine(DumpPath, FString::Printf(TEXT("ShaderHashes-%s-%s.txt"), *InLibraryName, *PlatformName.ToString()));
				UE_LOGF(LogShaderLibrary, Display, "Dump IoStoreShaderCodeArchive '%ls-%ls' header to file '%ls'",
					*InLibraryName, *PlatformName.ToString(), *DumpFilename);

				if (TUniquePtr<FArchive> DumpFile = TUniquePtr<FArchive>(IFileManager::Get().CreateFileWriter(*DumpFilename)))
				{
					DumpShaderCodeArchiveHashes(Library->Header, *DumpFile);
				}
			}
		}

		UE_LOGF(LogShaderLibrary, Display, "Using IoDispatcher for shader code library %ls. Total %d unique shaders.", *InLibraryName, Library->Header.ShaderEntries.Num());
		INC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, Library->GetSizeBytes());
		return Library;
	}

	return nullptr;
}

FIoStoreShaderCodeArchive::FCreateIoStoreShaderCodeArchiveDelegate FIoStoreShaderCodeArchive::IoStoreShaderCodeArchiveFactory;

void FIoStoreShaderCodeArchive::RegisterIoStoreShaderCodeArchiveFactory(FCreateIoStoreShaderCodeArchiveDelegate InFactory)
{
	// One factory: a second one would silently replace the first RHI's archive type
	ensureMsgf(!IoStoreShaderCodeArchiveFactory || !InFactory, TEXT("An IoStore shader code archive factory is already registered"));
	IoStoreShaderCodeArchiveFactory = MoveTemp(InFactory);
}

FIoStoreShaderCodeArchive::FIoStoreShaderCodeArchive(EShaderPlatform InPlatform, const FString& InLibraryName, FIoDispatcher& InIoDispatcher)
	: FRHIShaderLibrary(InPlatform, InLibraryName)
	, IoDispatcher(InIoDispatcher)
{
	OwnerReleaseTarget->Archive = this;
}

FIoStoreShaderCodeArchive::~FIoStoreShaderCodeArchive()
{
	FTSTicker::GetCoreTicker().RemoveTicker(TrimTicker);
	DEC_MEMORY_STAT_BY(STAT_ShaderRuntime_DecodedGroupBytes, StatDecodedGroupBytes);
	DEC_MEMORY_STAT_BY(STAT_ShaderRuntime_ReaderStateBytes, StatReaderStateBytes);
	DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
	Teardown();
}

void FIoStoreShaderCodeArchive::OnCloseShaderCode()
{
	// Release unpinned shader group data now since the backing IoStore memory is about to be unmounted.
	// The preload entries themselves are kept alive and will be cleaned up in Teardown().
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	bClosed = true;
	for (TMap<int32, FShaderGroupPreloadEntry*>::TIterator Iter(PreloadedShaderGroups); Iter; ++Iter)
	{
		FShaderGroupPreloadEntry* PreloadEntry = Iter.Value();
		if (!PreloadEntry->ChunkPins.IsValid())
		{
			PreloadEntry->ShaderGroupData.Reset();
		}
	}
}

void FIoStoreShaderCodeArchive::Teardown()
{
	// A deleter can still run after this point, whenever the RHI's own wait for it timed out, and this archive
	// is destroyed right afterwards. The write lock also drains the deleters inside the callback right now.
	{
		FWriteScopeLock OwnerReleaseLock(OwnerReleaseTarget->Lock);
		OwnerReleaseTarget->Archive = nullptr;
	}

	// Release table
	MaterializationTableRef.Reset();
	
	DebugVisualizer.SaveShaderUsageBitmap(GetName(), GetPlatform());
	uint32 DeletedPreloadEntryBytes = 0;
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	for (TMap<int32, FShaderGroupPreloadEntry*>::TIterator Iter(PreloadedShaderGroups); Iter; ++Iter)
	{
		FShaderGroupPreloadEntry* PreloadEntry = Iter.Value();

#if UE_SCA_DEBUG_PRELOADING
		checkf(PreloadEntry->NumRefs == 0, TEXT("Group %d has still %d references on deletion. Group extended debug info: \n%s"), Iter.Key(), PreloadEntry->NumRefs,
			*PreloadEntry->DebugInfo);
#else
		checkf(PreloadEntry->NumRefs == 0, TEXT("Group %d has still %d references on deletion. Group extended debug info: \n%s"), Iter.Key(), PreloadEntry->NumRefs,
			TEXT("Not compiled in (set UE_SCA_DEBUG_PRELOADING to 1 in ShaderCodeArchive.h and recompile the game binary)"));
#endif

		const FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[Iter.Key()];
		DeletedPreloadEntryBytes += (GroupEntry.CompressedSize + sizeof(FShaderGroupPreloadEntry));

		delete PreloadEntry;
	}
	PreloadedShaderGroups.Empty();

	DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, DeletedPreloadEntryBytes);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
	TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
	CsvStatPreloadedShaderMB->Sub((float)DeletedPreloadEntryBytes / (1024.0f * 1024.0f));
#endif
}

void FIoStoreShaderCodeArchive::SetupPreloadEntryForLoading(int32 ShaderGroupIndex, FShaderGroupPreloadEntry& PreloadEntry)
{
	PreloadEntry.FramePreloadStarted = GFrameNumber;
	check(!PreloadEntry.PreloadEvent);
	PreloadEntry.PreloadEvent = FGraphEvent::CreateGraphEvent();

#if UE_SCA_VISUALIZE_SHADER_USAGE
	const FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[ShaderGroupIndex];
	for (uint32 ShaderIdxIdx = GroupEntry.ShaderIndicesOffset, StopBeforeIdxIdx = GroupEntry.ShaderIndicesOffset + GroupEntry.NumShaders; ShaderIdxIdx < StopBeforeIdxIdx; ++ShaderIdxIdx)
	{
		DebugVisualizer.MarkPreloadedForVisualization(Header.ShaderIndices[ShaderIdxIdx]);
	}
#endif // UE_SCA_VISUALIZE_SHADER_USAGE
}

bool FIoStoreShaderCodeArchive::PreloadShaderGroup(int32 ShaderGroupIndex, FGraphEventArray& OutCompletionEvents, 
#if UE_SCA_DEBUG_PRELOADING
	const FString& CallsiteInfo,
#endif
	FCoreDelegates::FAttachShaderReadRequestFunc* AttachShaderReadRequestFuncPtr, bool* bOutStartedRead)
{
	// should be called within LLMTag::Shaders scope
	// Mirrors the kick and re-kick conditions below.
	auto NeedsIoRequest = [](const FShaderGroupPreloadEntry& Entry)
	{
		if (!Entry.ShaderGroupData)
		{
			return true;
		}
#if USE_MMAPPED_SHADERARCHIVE
		if (Entry.ShaderGroupData->MappedRegionStatus.IsOk())
		{
			return false;
		}
#endif
		return Entry.ShaderGroupData->IoRequest.Status() == FIoStatus::Invalid
			|| (Entry.PreloadEvent.IsValid() && Entry.PreloadEvent->IsCompleted() && Entry.ShaderGroupData->IoRequest.GetResult() == nullptr);
	};

	FWriteScopeLock Lock(PreloadedShaderGroupsLock);

	if (bClosed)
	{
		UE_LOGF(LogShaderLibrary, Warning, "PreloadShaderGroup: group %d requested from closed library '%ls'", ShaderGroupIndex, *GetName());
		return false;
	}

	// Pin before a load starts; on failure no entry is created.
	FIoChunkPinsHandle ChunkPins;
	FShaderGroupPreloadEntry** ExistingEntry = PreloadedShaderGroups.Find(ShaderGroupIndex);
	if (!ExistingEntry || (!(*ExistingEntry)->ChunkPins.IsValid() && NeedsIoRequest(**ExistingEntry)))
	{
		const FIoChunkId& ChunkId = Header.ShaderGroupIoHashes[ShaderGroupIndex];
		if (!FCoreInternalDelegates::TryAcquireIoChunkPins(MakeArrayView(&ChunkId, 1), ChunkPins))
		{
			return false;
		}
	}

	FShaderGroupPreloadEntry& PreloadEntry = *FindOrAddPreloadEntry(ShaderGroupIndex);
	checkf(!PreloadEntry.bNeverToBePreloaded, TEXT("We are preloading a shader group (index=%d) that shouldn't be preloaded in this run (e.g. raytracing shaders on D3D11)."), ShaderGroupIndex);

	if (!PreloadEntry.ShaderGroupData)
	{
		PreloadEntry.ShaderGroupData = MakeShared<FShaderGroupData>();
		PreloadEntry.PreloadEvent.SafeRelease();
	}
	if (ChunkPins.IsValid())
	{
		PreloadEntry.ChunkPins = MoveTemp(ChunkPins);
	}
	const uint32 NumRefs = PreloadEntry.NumRefs++;
#if UE_SCA_DEBUG_PRELOADING
	FString AppendInfo = FString::Printf(TEXT("PreloadShaderGroup: NumRefs %d -> %d    CallsiteInfo: %s\n"),
		NumRefs, PreloadEntry.NumRefs, *CallsiteInfo
	);
	PreloadEntry.DebugInfo.Append(AppendInfo);
#endif

	auto KickOffIoRequest = [this, AttachShaderReadRequestFuncPtr, &PreloadEntry, ShaderGroupIndex, bOutStartedRead]()
		{
			SetupPreloadEntryForLoading(ShaderGroupIndex, PreloadEntry);
			if (bOutStartedRead)
			{
				*bOutStartedRead = true;
			}

			// only global shaders and retries of asset shaders are going to hit this path, regular asset shaders will be preloaded with the package
			if (UNLIKELY(AttachShaderReadRequestFuncPtr == nullptr))
			{
#if USE_MMAPPED_SHADERARCHIVE
				PreloadEntry.ShaderGroupData->MappedRegionStatus = IoDispatcher.OpenMapped(Header.ShaderGroupIoHashes[ShaderGroupIndex], FIoReadOptions());
				if (PreloadEntry.ShaderGroupData->MappedRegionStatus.IsOk())
				{
					PreloadEntry.PreloadEvent->DispatchSubsequents();
					PreloadEntry.PreloadEvent.SafeRelease();
				}
				else
#endif
				{
					FIoBatch IoBatch = IoDispatcher.NewBatch();
					PreloadEntry.ShaderGroupData->IoRequest = IoBatch.Read(Header.ShaderGroupIoHashes[ShaderGroupIndex], FIoReadOptions(), GetShaderCodeArchivePriority());
					IoBatch.IssueAndDispatchSubsequents(PreloadEntry.PreloadEvent);
				}
			}
			else
			{
				FCoreDelegates::FShaderReadRequestResult Result = (*AttachShaderReadRequestFuncPtr)(Header.ShaderGroupIoHashes[ShaderGroupIndex], PreloadEntry.PreloadEvent);
#if USE_MMAPPED_SHADERARCHIVE
				PreloadEntry.ShaderGroupData->IoRequest = Result.Key;
				PreloadEntry.ShaderGroupData->MappedRegionStatus = Result.Value;
#else
				PreloadEntry.ShaderGroupData->IoRequest = Result;
#endif
			}
		};

	if (PreloadEntry.ShaderGroupData->IoRequest.Status() == FIoStatus::Invalid
#if USE_MMAPPED_SHADERARCHIVE
		&& !PreloadEntry.ShaderGroupData->MappedRegionStatus.IsOk()
#endif
		)
	{
		KickOffIoRequest();

		if (!PreloadEntry.bPreloadMemoryCounted)
		{
			PreloadEntry.bPreloadMemoryCounted = 1;
			uint32 ShaderGroupSize = Header.ShaderGroupEntries[ShaderGroupIndex].CompressedSize + sizeof(FShaderGroupPreloadEntry);

			INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderGroupSize);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatPreloadedShaderMB->Add((float)ShaderGroupSize / (1024.0f * 1024.0f));
#endif
		}
	}
	else if (PreloadEntry.PreloadEvent.IsValid() && PreloadEntry.PreloadEvent->IsCompleted() && PreloadEntry.ShaderGroupData->IoRequest.GetResult() == nullptr
#if USE_MMAPPED_SHADERARCHIVE
		&& !PreloadEntry.ShaderGroupData->MappedRegionStatus.IsOk()
#endif
			 )
	{
		// failed request, re-kick in-place, without changing stats
		PreloadEntry.ShaderGroupData->IoRequest.Cancel();
		PreloadEntry.ShaderGroupData->IoRequest = FIoRequest();
		PreloadEntry.PreloadEvent.SafeRelease();

		KickOffIoRequest();
	}

	if (AttachShaderReadRequestFuncPtr == nullptr && PreloadEntry.PreloadEvent && !PreloadEntry.PreloadEvent->IsComplete())
	{
		OutCompletionEvents.Add(PreloadEntry.PreloadEvent);
	}
	return true;
}

void FIoStoreShaderCodeArchive::MarkPreloadEntrySkipped(int32 ShaderGroupIndex
#if UE_SCA_DEBUG_PRELOADING
	, const FString& CallsiteInfo
#endif
)
{
	// should be called within LLMTag::Shaders scope
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	FShaderGroupPreloadEntry& PreloadEntry = *FindOrAddPreloadEntry(ShaderGroupIndex);
	const uint32 NumRefs = PreloadEntry.NumRefs++;
#if UE_SCA_DEBUG_PRELOADING
	FString AppendInfo = FString::Printf(TEXT("MarkPreloadEntrySkipped: NumRefs %d -> %d    CallsiteInfo: %s\n"),
		NumRefs, PreloadEntry.NumRefs, *CallsiteInfo
	);
	PreloadEntry.DebugInfo.Append(AppendInfo);
#endif
	if (NumRefs == 0u)
	{
		PreloadEntry.bNeverToBePreloaded = 1;
		uint32 ShaderGroupSize = sizeof(FShaderGroupPreloadEntry);
		
		INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderGroupSize);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatPreloadedShaderMB->Add((float)ShaderGroupSize / (1024.0f * 1024.0f));
#endif
	}
}

uint32 FIoStoreShaderCodeArchive::GetShaderSizeBytes(int32 ShaderIndex) const
{
	return Header.GetShaderUncompressedSize(ShaderIndex);
}

void FIoStoreShaderCodeArchive::AddRefPreloadedShaderGroup(int32 ShaderGroupIndex)
{
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	FShaderGroupPreloadEntry& PreloadEntry = *FindOrAddPreloadEntry(ShaderGroupIndex);
	PreloadEntry.NumRefs++;
}

void FIoStoreShaderCodeArchive::ReleasePreloadedShaderGroup(int32 ShaderGroupIndex)
{
	ReleasePreloadEntry(ShaderGroupIndex
#if UE_SCA_DEBUG_PRELOADING
		, FString::Printf(TEXT("ReleasePreloadedShaderGroup %d"), ShaderGroupIndex)
#endif
						);
}

bool FIoStoreShaderCodeArchive::IsPreloading(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents)
{
	LLM_SCOPE(ELLMTag::Shaders);
	int32 ShaderGroupIndex = GetGroupIndexForShader(ShaderIndex);

	FReadScopeLock Lock(PreloadedShaderGroupsLock);
	FShaderGroupPreloadEntry** EntryPtrPtr = PreloadedShaderGroups.Find(ShaderGroupIndex);
	if (EntryPtrPtr)
	{
		FShaderGroupPreloadEntry& Entry = **EntryPtrPtr;
		if (Entry.PreloadEvent && !Entry.PreloadEvent->IsComplete())
		{
			OutCompletionEvents.Add(Entry.PreloadEvent);
			return true;
		}
	}
	return false;
}

bool FIoStoreShaderCodeArchive::PreloadShader(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents)
{
	LLM_SCOPE(ELLMTag::Shaders);
	DebugVisualizer.MarkExplicitlyPreloadedForVisualization(ShaderIndex);
	return PreloadShaderGroup(GetGroupIndexForShader(ShaderIndex), OutCompletionEvents
#if UE_SCA_DEBUG_PRELOADING
		, FString::Printf(TEXT("PreloadShader %d"), ShaderIndex)
#endif
	);
}

bool FIoStoreShaderCodeArchive::PreloadShaderMapGroups(int32 ShaderMapIndex, FGraphEventArray& OutCompletionEvents,
#if UE_SCA_DEBUG_PRELOADING
	const FString& CallsiteInfo,
#endif
	FCoreDelegates::FAttachShaderReadRequestFunc* AttachShaderReadRequestFuncPtr)
{
	const FIoStoreShaderMapEntry& ShaderMapEntry = Header.ShaderMapEntries[ShaderMapIndex];

	// One group ref per successful iteration, skipped and repeated groups included.
	uint32 NumAcquiredShaders = 0;
	for (; NumAcquiredShaders < ShaderMapEntry.NumShaders; ++NumAcquiredShaders)
	{
		const int32 ShaderIndex = Header.ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + NumAcquiredShaders];
		const int32 ShaderGroupIndex = GetGroupIndexForShader(ShaderIndex);

#if RHI_RAYTRACING
		if (!IsRayTracingAllowed() && !IsCreateShadersOnLoadEnabled() && GroupOnlyContainsRayTracingShaders(Header, ShaderGroupIndex))
		{
			MarkPreloadEntrySkipped(ShaderGroupIndex
#if UE_SCA_DEBUG_PRELOADING
				, CallsiteInfo
#endif
			);
			continue;
		}
#endif

		// only shaders we actually want to preload should be marked as such, not just everything in the group
		DebugVisualizer.MarkExplicitlyPreloadedForVisualization(ShaderIndex);
		if (!PreloadShaderGroup(ShaderGroupIndex, OutCompletionEvents
#if UE_SCA_DEBUG_PRELOADING
			, CallsiteInfo
#endif
			, AttachShaderReadRequestFuncPtr))
		{
			break;
		}
	}

	const bool bSuccess = NumAcquiredShaders == ShaderMapEntry.NumShaders;
	if (!bSuccess)
	{
		// RecordShaderMapPreload owes no releases on failure, so unwind the successful prefix.
		for (uint32 i = 0; i < NumAcquiredShaders; ++i)
		{
			const int32 ShaderIndex = Header.ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + i];
			ReleasePreloadEntry(GetGroupIndexForShader(ShaderIndex)
#if UE_SCA_DEBUG_PRELOADING
				, CallsiteInfo
#endif
			);
		}
	}

	return bSuccess;
}

bool FIoStoreShaderCodeArchive::PreloadShaderMap(int32 ShaderMapIndex, FGraphEventArray& OutCompletionEvents)
{
	LLM_SCOPE(ELLMTag::Shaders);
	TRACE_IOSTORE_METADATA_SCOPE_TAG(*LibraryName);

#if UE_SCA_DEBUG_PRELOADING
	FString Callsite = FString::Printf(TEXT("PreloadShaderMap %d"), ShaderMapIndex);
#endif
	return PreloadShaderMapGroups(ShaderMapIndex, OutCompletionEvents
#if UE_SCA_DEBUG_PRELOADING
		, Callsite
#endif
	);
}

bool FIoStoreShaderCodeArchive::ResolveShaderMap(int32 ShaderMapIndex, FCoreDelegates::FIoChunkIdResolvedFunc IoChunkIdResolvedFunc) const
{
	bool bSkipRayTracingOnlyGroups = false;
#if RHI_RAYTRACING
	bSkipRayTracingOnlyGroups = !IsRayTracingAllowed() && !IsCreateShadersOnLoadEnabled();
#endif
	Header.ForEachShaderGroupChunkInShaderMap(ShaderMapIndex, bSkipRayTracingOnlyGroups, IoChunkIdResolvedFunc);
	return true;
}

bool FIoStoreShaderCodeArchive::PreloadShaderMap(int32 ShaderMapIndex, FCoreDelegates::FAttachShaderReadRequestFunc AttachShaderReadRequestFunc)
{
	LLM_SCOPE(ELLMTag::Shaders);
	TRACE_IOSTORE_METADATA_SCOPE_TAG(*LibraryName);

	FGraphEventArray Dummy;
#if UE_SCA_DEBUG_PRELOADING
	FString Callsite = FString::Printf(TEXT("PreloadShaderMap(AttachShaderReadRequestFunc) %d"), ShaderMapIndex);
#endif
	return PreloadShaderMapGroups(ShaderMapIndex, Dummy,
#if UE_SCA_DEBUG_PRELOADING
		Callsite,
#endif
		&AttachShaderReadRequestFunc);
}

void FIoStoreShaderCodeArchive::RaiseShaderMapPreloadPriority(int32 ShaderMapIndex, int32 Priority)
{
	const FIoStoreShaderMapEntry& ShaderMapEntry = Header.ShaderMapEntries[ShaderMapIndex];

	// Group reads are shared and keep the priority of the package that started them.
	// The write lock stops concurrent raises from lowering a read again.
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	for (uint32 Index = 0u; Index < ShaderMapEntry.NumShaders; ++Index)
	{
		const int32 ShaderIndex = Header.ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + Index];
		FShaderGroupPreloadEntry** EntryPtrPtr = PreloadedShaderGroups.Find(GetGroupIndexForShader(ShaderIndex));
		if (EntryPtrPtr == nullptr)
		{
			continue;
		}

		FShaderGroupPreloadEntry& Entry = **EntryPtrPtr;
		const bool bReadInFlight = Entry.PreloadEvent && !Entry.PreloadEvent->IsComplete();
		if (bReadInFlight && Entry.ShaderGroupData->IoRequest.GetPriority() < Priority)
		{
			Entry.ShaderGroupData->IoRequest.UpdatePriority(Priority);
		}
	}
}

void FIoStoreShaderCodeArchive::ReleasePreloadEntry(int32 ShaderGroupIndex
#if UE_SCA_DEBUG_PRELOADING
	, const FString& CallsiteInfo
#endif
)
{
	FWriteScopeLock Lock(PreloadedShaderGroupsLock);
	FShaderGroupPreloadEntry** ExistingEntry = PreloadedShaderGroups.Find(ShaderGroupIndex);
	ensureMsgf(ExistingEntry, TEXT("Preload entry for shader group %d should exist if we're asked to release it"), ShaderGroupIndex);
	if (ExistingEntry)
	{
		FShaderGroupPreloadEntry* PreloadEntry = *ExistingEntry;

		const uint32 ShaderNumRefs = PreloadEntry->NumRefs--;
		check(ShaderNumRefs > 0u);

#if UE_SCA_DEBUG_PRELOADING
		FString AppendInfo = FString::Printf(TEXT("ReleasePreloadEntry: NumRefs %d -> %d    CallsiteInfo: %s\n"),
			ShaderNumRefs, PreloadEntry->NumRefs, *CallsiteInfo
			);
		PreloadEntry->DebugInfo.Append(AppendInfo);
#endif

		if (ShaderNumRefs == 1u)
		{
			uint32 ShaderGroupLoadBytes = 0;
			if (!PreloadEntry->bNeverToBePreloaded)
			{
				PreloadEntry->ShaderGroupData.Reset();
				PreloadEntry->PreloadEvent.SafeRelease();
				const FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[ShaderGroupIndex];
				ShaderGroupLoadBytes = GroupEntry.CompressedSize + sizeof(FShaderGroupPreloadEntry);
			}
			else
			{
				ShaderGroupLoadBytes = sizeof(FShaderGroupPreloadEntry);
			}

#if UE_SCA_DEBUG_PRELOADING
			if (0)	// use this if you need comparison with all other groups
			{
				UE_LOGF(LogInit, Log, "Group %d has still %d references on deletion. Group extended debug info: \n%ls", ShaderGroupIndex, PreloadEntry->NumRefs,
					*PreloadEntry->DebugInfo);
			}
#endif

			delete PreloadEntry;
			PreloadedShaderGroups.Remove(ShaderGroupIndex);

			DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, ShaderGroupLoadBytes);
#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
			TCsvPersistentCustomStat<float>* CsvStatPreloadedShaderMB = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatFloat(TEXT("PreloadedShaderMB"), CSV_CATEGORY_INDEX(Shaders));
			CsvStatPreloadedShaderMB->Sub((float)ShaderGroupLoadBytes / (1024.0f * 1024.0f));
#endif
		}
	}
}

TSharedPtr<FShaderColumnGroupState> FIoStoreShaderCodeArchive::AcquireGroupState(int32 GroupIndex)
{
	// Without the cache every open walks on its own
	if (!bGroupStateCache)
	{
		return nullptr;
	}

	TSharedPtr<FShaderColumnGroupState> State = GroupStates.Find(GroupIndex);
	if (State)
	{
		return State;
	}

	// Admitted at the size its index will reach, so the cap holds while it fills
	State = MakeShared<FShaderColumnGroupState>();
	State->ReservedBytes = FShaderColumnGroup::EstimateStateBytes(Header.ShaderGroupEntries[GroupIndex].NumShaders);

	return GroupStates.Add(GroupIndex, State, State->GetBytes(), static_cast<int64>(CVarShaderCodeLibraryColumnStateCacheMB.GetValueOnAnyThread()) << 20);
}

bool FIoStoreShaderCodeArchive::TrimCaches(float DeltaTime)
{
	// Wall clock, the ticker runs on game time
	const double Now = FPlatformTime::Seconds();
	if (Now - LastTrimSeconds < CVarShaderCodeLibraryCacheTrimSeconds.GetValueOnAnyThread())
	{
		return true;
	}

	LastTrimSeconds = Now;
	const double Before = Now - CVarShaderCodeLibraryCacheExpireSeconds.GetValueOnAnyThread();
	DecodedGroups.Trim(static_cast<int64>(CVarShaderCodeLibraryDecodedGroupCacheTargetMB.GetValueOnAnyThread()) << 20, Before);
	GroupStates.Trim(static_cast<int64>(CVarShaderCodeLibraryColumnStateCacheTargetMB.GetValueOnAnyThread()) << 20, Before);
	UpdateCacheStats();

	return true;
}

const uint8* FIoStoreShaderCodeArchive::DecodeShaderGroup(int32 GroupIndex, int32 ShaderIndex, const uint8* ShaderCode, uint32 DataSize, FMemStackBase& MemStack, FSharedBuffer& OutDecoded)
{
	FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[GroupIndex];
	const FIoStoreShaderCodeEntry& ShaderEntry = Header.ShaderEntries[ShaderIndex];

	// Recently decoded groups serve the next creations
	const int64 CapBytes = bDecodedGroupCache ? static_cast<int64>(CVarShaderCodeLibraryDecodedGroupCacheMB.GetValueOnAnyThread()) << 20 : 0;
	if (CapBytes > 0)
	{
		OutDecoded = DecodedGroups.Find(GroupIndex);
		if (OutDecoded)
		{
			INC_DWORD_STAT(STAT_ShaderRuntime_DecodedGroupHits);
			return static_cast<const uint8*>(OutDecoded.GetData());
		}

		INC_DWORD_STAT(STAT_ShaderRuntime_DecodedGroupMisses);
	}

	// Into the cache buffer or onto the stack; two creations missing the same group both decode it and the second one's buffer is dropped
	SCOPE_CYCLE_COUNTER(STAT_ShaderRuntime_GroupDecode);
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderGroupDecode);
	FUniqueBuffer Decoded;
	uint8* Target;
	if (CapBytes > 0)
	{
		Decoded = FUniqueBuffer::Alloc(GroupEntry.UncompressedSize);
		Target = static_cast<uint8*>(Decoded.GetData());
	}
	else
	{
		Target = reinterpret_cast<uint8*>(MemStack.Alloc(GroupEntry.UncompressedSize, 16));
	}

	// A table with a dictionary means every compressed group of the library was compressed against it
	if (MaterializationTableRef && MaterializationTableRef->HasDictionary())
	{
		if (!MaterializationTableRef->DecompressGroup(Target, GroupEntry.UncompressedSize, ShaderCode, DataSize))
		{
			UE_LOGF(LogShaderLibrary, Fatal, "DecodeShaderGroup: could not decompress dictionary group %d (IoChunkId '%ls') of library '%ls'", GroupIndex, *LexToString(Header.ShaderGroupIoHashes[GroupIndex]), *GetName());
		}
	}
	else
	{
		DecompressShadergroupWithOodleAndExtraLogging(GroupIndex, Header.ShaderGroupIoHashes[GroupIndex], GroupEntry, ShaderIndex, ShaderEntry.ShaderGroupIndex, Header.ShaderHashes[ShaderIndex], Target, GroupEntry.UncompressedSize, ShaderCode, DataSize);
	}

	if (!Decoded)
	{
		return Target;
	}

	// The cache may hold another copy by now
	const int64 DecodedBytes = static_cast<int64>(Decoded.GetSize());
	OutDecoded = DecodedGroups.Add(GroupIndex, Decoded.MoveToShared(), DecodedBytes, CapBytes);

	return static_cast<const uint8*>(OutDecoded.GetData());
}

void FIoStoreShaderCodeArchive::UpdateCacheStats()
{
	const int64 DecodedBytes = DecodedGroups.GetBytes();
	const int64 StateBytes = GroupStates.GetBytes();
	FScopeLock Lock(&CacheStatLock);
	INC_MEMORY_STAT_BY(STAT_ShaderRuntime_DecodedGroupBytes, DecodedBytes - StatDecodedGroupBytes);
	INC_MEMORY_STAT_BY(STAT_ShaderRuntime_ReaderStateBytes, StateBytes - StatReaderStateBytes);
	StatDecodedGroupBytes = DecodedBytes;
	StatReaderStateBytes = StateBytes;
}

bool FIoStoreShaderCodeArchive::MaterializeShader(int32 GroupIndex, int32 ShaderIndex, const uint8* GroupCode, TArray<uint8>& Out)
{
	const FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[GroupIndex];
	const FIoStoreShaderCodeEntry& ShaderEntry = Header.ShaderEntries[ShaderIndex];

	// Shader runtime compression produces byte aligned records
	FShaderRuntimeMaterializationInfo Info;
	Info.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
	Info.Frequency = static_cast<EShaderFrequency>(ShaderEntry.Frequency);

	// The cook stored the materialized container hash, the stitch passes it through
	Info.bSign = false;

	// Column groups materialize by ordinal out of the whole group, the group keeps its reader state
	if (GroupEntry.IsColumnGroup())
	{
		TSharedPtr<FShaderColumnGroupState> GroupState = AcquireGroupState(GroupIndex);

		return FShaderColumnGroup::Materialize(
			TConstArrayView<uint8>(GroupCode, GroupEntry.UncompressedSize),
			static_cast<int32>(ShaderEntry.UncompressedOffsetInGroup),
			GroupState.Get(),
			*MaterializationTableRef->Materializer,
			MaterializationTableRef->CanonicalTable,
			Info,
			Out
		);
	}

	return MaterializationTableRef->Materializer->Materialize(
		TConstArrayView<uint8>(GroupCode + ShaderEntry.UncompressedOffsetInGroup, Header.GetShaderUncompressedSize(ShaderIndex)),
		MaterializationTableRef->CanonicalTable,
		Info,
		Out
	);
}

void FIoStoreShaderCodeArchive::ReleasePreloadedShader(int32 ShaderIndex)
{
	ReleasePreloadEntry(GetGroupIndexForShader(ShaderIndex)
#if UE_SCA_DEBUG_PRELOADING
		, FString::Printf(TEXT("ReleasePreloadedShader %d"), ShaderIndex)
#endif
	);
}

bool FIoStoreShaderCodeArchive::IsShaderMapResolved(int32 ShaderMapIndex, bool bLogUnresolved) const
{
	// Check availability of each IoChunk for the specified shadermap
	const FIoStoreShaderMapEntry& ShaderMapEntry = Header.ShaderMapEntries[ShaderMapIndex];
	for (uint32 ShaderIndex = 0; ShaderIndex < ShaderMapEntry.NumShaders; ++ShaderIndex)
	{
		const uint32 MappedShaderIndex = Header.ShaderIndices[ShaderMapEntry.ShaderIndicesOffset + ShaderIndex];
		const int32 GroupIndex = GetGroupIndexForShader(static_cast<int32>(MappedShaderIndex));
		const FIoChunkId& GroupChunkId = Header.ShaderGroupIoHashes[GroupIndex];

		if (!IoDispatcher.GetSizeForChunk(GroupChunkId).IsOk())
		{
			UE_CLOGF(bLogUnresolved, LogShaderLibrary, Warning, "Shadermap '%ls' (%d) not resolved in library %ls because IoChunk '%ls' is not available",
				*LexToString(Header.ShaderMapHashes[ShaderMapIndex]), ShaderMapIndex, *GetName(), *LexToString(GroupChunkId));
			return false;
		}
	}
	return true;
}

int32 FIoStoreShaderCodeArchive::FindShaderMapIndex(const FShaderHash& Hash)
{
	const uint32 Key = GetTypeHash(Hash);
	for (uint32 Index = ShaderMapHashTable.First(Key); ShaderMapHashTable.IsValid(Index); Index = ShaderMapHashTable.Next(Index))
	{
		if (Header.ShaderMapHashes[Index] == Hash)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

int32 FIoStoreShaderCodeArchive::FindShaderIndex(const FShaderHash& Hash)
{
	const uint32 Key = GetTypeHash(Hash);
	for (uint32 Index = ShaderHashTable.First(Key); ShaderHashTable.IsValid(Index); Index = ShaderHashTable.Next(Index))
	{
		if (Header.ShaderHashes[Index] == Hash)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

static const TCHAR* GetIoRequestBackendName(const FIoRequest& IoRequest)
{
	FIoRequestDebugInfo DebugInfo;
	FIoDispatcherInternal::GetDebugInfo(IoRequest, DebugInfo);
	return DebugInfo.BackendName ? DebugInfo.BackendName : TEXT("<None>");
}

void FIoStoreShaderCodeArchive::VisitCreateShaderDesc(int32 ShaderIndex, bool bRequired, TFunctionRef<void(const FRHICreateShaderDesc&)> Visitor)
{
	LLM_SCOPE(ELLMTag::Shaders);

	TRACE_CPUPROFILER_EVENT_SCOPE(FIoStoreShaderCodeArchive::CreateShader);

	const FIoStoreShaderCodeEntry& ShaderEntry = Header.ShaderEntries[ShaderIndex];
	const int32 GroupIndex = GetGroupIndexForShader(ShaderIndex);

	// Preload shader group if it wasn't yet. This will also addref it so we can be sure it will exist.
	FGraphEventArray Dummy;
#if UE_SCA_DEBUG_PRELOADING
	FString Callsite = FString::Printf(TEXT("CreateShader %d"), ShaderIndex);
#endif
	// Cold: no read in flight (nobody preloaded the group, or its read failed), so this call issues it.
	bool bCold = false;
	if (!PreloadShaderGroup(GroupIndex, Dummy,
#if UE_SCA_DEBUG_PRELOADING
		Callsite,
#endif
		nullptr, &bCold))
	{
		UE_CLOGF(!bRequired, LogShaderLibrary, Warning,
			"FIoStoreShaderCodeArchive::CreateShader is unable to preload the shader group for an optional shader. Library '%ls', shader hash '%ls' (freq=%lld), group %d IoChunkId '%ls'",
			*GetName(), *Header.ShaderHashes[ShaderIndex].ToString(), ShaderEntry.Frequency, GroupIndex,
			*LexToString(Header.ShaderGroupIoHashes[GroupIndex]));
		UE_CLOGF(bRequired, LogShaderLibrary, Fatal,
			"FIoStoreShaderCodeArchive::CreateShader is unable to preload the shader group for a required shader. Library '%ls', shader hash '%ls' (freq=%lld), group %d IoChunkId '%ls'",
			*GetName(), *Header.ShaderHashes[ShaderIndex].ToString(), ShaderEntry.Frequency, GroupIndex,
			*LexToString(Header.ShaderGroupIoHashes[GroupIndex]));
		return;
	}

	// Snapshot data and wait event from the same load.
	FShaderGroupPreloadEntry* PreloadEntryPtr;
	TSharedPtr<FShaderGroupData> ShaderGroupData;
	FGraphEventRef Event;
	{
		FReadScopeLock Lock(PreloadedShaderGroupsLock);
		PreloadEntryPtr = FindExistingPreloadEntry(GroupIndex);
		ShaderGroupData = PreloadEntryPtr->ShaderGroupData;
		Event = PreloadEntryPtr->PreloadEvent;
	}

	if (UNLIKELY(!ShaderGroupData))
	{
		UE_CLOGF(bRequired, LogShaderLibrary, Fatal,
			"FIoStoreShaderCodeArchive::CreateShader lost the shader group data for a required shader. Library '%ls', shader hash '%ls' (freq=%lld), group %d IoChunkId '%ls'",
			*GetName(), *Header.ShaderHashes[ShaderIndex].ToString(), ShaderEntry.Frequency, GroupIndex,
			*LexToString(Header.ShaderGroupIoHashes[GroupIndex]));
		ReleasePreloadEntry(GroupIndex
#if UE_SCA_DEBUG_PRELOADING
			, Callsite
#endif
		);
		return;
	}

#if USE_MMAPPED_SHADERARCHIVE
	if (!ShaderGroupData->MappedRegionStatus.IsOk())
#endif
	{
		// raise the prio if still ongoing
		if (!ShaderGroupData->IoRequest.Status().IsCompleted())
		{
			ShaderGroupData->IoRequest.UpdatePriority(IoDispatcherPriority_Max);
		}
		
		bool bMissedPreLoaded = false;
		const bool bNeededToWait = Event.IsValid() && !Event->IsComplete();
		if (bNeededToWait)
		{
			if (!bRequired)
			{
				PreloadEntryPtr = nullptr;
				ReleasePreloadEntry(GroupIndex
#if UE_SCA_DEBUG_PRELOADING
					, Callsite
#endif
				);
				return;
			}
			
			bMissedPreLoaded = true;
			TRACE_CPUPROFILER_EVENT_SCOPE(BlockingShaderLoad);
			
			const double TimeStarted = FPlatformTime::Seconds();
			FTaskGraphInterface::Get().WaitUntilTaskCompletes(Event);
			const double WaitDuration = FPlatformTime::Seconds() - TimeStarted;
			UE::ShaderLibrary::Private::RecordShaderPreloadWait((float)(WaitDuration * 1000.0), bCold);
			
			// only complain if we spent more than 1ms waiting, and only if the wait may have stalled a frame (see FShaderCodeArchive::CreateShader)
			if (WaitDuration > GShaderCodeLibraryMaxShaderPreloadWaitTime && UE::ShaderLibrary::Private::IsShaderPreloadWaitCritical())
			{
				const FShaderHash StalledShaderHash = Header.ShaderHashes.IsValidIndex(ShaderIndex) ? Header.ShaderHashes[ShaderIndex] : FShaderHash();

				UE_LOGF(LogShaderLibrary, Warning, "Spent %.2f ms in a blocking wait for shader preload (%ls), Library '%ls' (Id=0x%08X), Hash: %ls, LibraryShaderIndex=%d, NumRefs: %d, FramePreloadStarted: %d, CurrentFrame: %d, %ls"
					, WaitDuration * 1000.0, bCold ? TEXT("cold") : TEXT("late"), *GetName(), GetId(), *LexToString(StalledShaderHash), ShaderIndex
					, PreloadEntryPtr->NumRefs, PreloadEntryPtr->FramePreloadStarted, GFrameNumber, *UE::ShaderLibrary::Private::GetShaderPreloadWaitContext());
			}
			CSV_CUSTOM_STAT(Shaders, PreloadShaderMiss, 1, ECsvCustomStatOp::Accumulate);
			CSV_CUSTOM_STAT(Shaders, PreloadShaderWaitTime, WaitDuration * 1000.0f, ECsvCustomStatOp::Accumulate);
		}
		
#if !UE_BUILD_SHIPPING
		const bool bSimulateFailure = !bRequired && GShaderCodeLibraryOptionalShaderFailChance > 0.0f && FMath::FRand() < GShaderCodeLibraryOptionalShaderFailChance;
#else
		const bool bSimulateFailure = false;
#endif

		// If we get here log information, but if the shader isn't required, return. Otherwise continue on and crash
		if (bSimulateFailure || UNLIKELY(ShaderGroupData->IoRequest.GetResult() == nullptr))
		{
			UE_LOGF(LogShaderLibrary, Warning, "IoRequest backing buffer is not there %s. Library '%ls', shader hash '%ls' (freq=%lld), group %d IoChunkId '%ls', started preloading at frame %d, current frame is %d, preloading %ls",
				bRequired ? "when we need it, about to crash" : "and not required",
				*GetName(),
				*Header.ShaderHashes[ShaderIndex].ToString(),
				ShaderEntry.Frequency,
				GroupIndex,
				*LexToString(Header.ShaderGroupIoHashes[GroupIndex]),
				PreloadEntryPtr->FramePreloadStarted,
				GFrameNumber,
				Event.IsValid() ? (Event->IsComplete() ? TEXT("is complete") : TEXT("is NOT complete!")) : TEXT("event is NOT VALID!")
				);
			if (!bRequired)
			{
				ReleasePreloadEntry(GroupIndex
#if UE_SCA_DEBUG_PRELOADING
					, Callsite
#endif
				);
				return;
			}
		}
	}
	
	const uint8* ShaderCode = nullptr;
	uint32 DataSize = 0;
#if USE_MMAPPED_SHADERARCHIVE
	if (ShaderGroupData->MappedRegionStatus.IsOk())
	{
		IMappedFileRegion* MappedFileRegion = ShaderGroupData->MappedRegionStatus.ValueOrDie().MappedFileRegion;
		ShaderCode = MappedFileRegion->GetMappedPtr();
		DataSize = MappedFileRegion->GetMappedSize();
	}
	else
#endif
	{
		const FIoBuffer& IoBuffer = ShaderGroupData->IoRequest.GetResultOrDie();
		ShaderCode = IoBuffer.Data();
		DataSize = IoBuffer.DataSize();
		
		// Verbose logging from what IoDispatcher backend this shader chunk was loaded. If this is null, GetResultOrDie() will have already crashed.
		UE_LOGF(LogShaderLibrary, VeryVerbose, "Received shader chunk '%ls' in library '%ls' from '%ls'",
			*LexToString(Header.ShaderGroupIoHashes[GroupIndex]), *GetName(), GetIoRequestBackendName(ShaderGroupData->IoRequest));
	}
	
	FMemStackBase& MemStack = FMemStack::Get();
	FMemMark Mark(MemStack);
	FIoStoreShaderGroupEntry& GroupEntry = Header.ShaderGroupEntries[GroupIndex];
	const bool IsGroupCompressed = GroupEntry.IsGroupCompressed();
	const uint8* GroupCode = ShaderCode;
	FSharedBuffer DecodedGroup;
	if (IsGroupCompressed)
	{
		GroupCode = DecodeShaderGroup(GroupIndex, ShaderIndex, ShaderCode, DataSize, MemStack, DecodedGroup);
		ShaderCode = GroupCode + ShaderEntry.UncompressedOffsetInGroup;

#if UE_SCA_VISUALIZE_SHADER_USAGE
		for (uint32 ShaderIdxIdx = GroupEntry.ShaderIndicesOffset, StopBeforeIdxIdx = GroupEntry.ShaderIndicesOffset + GroupEntry.NumShaders; ShaderIdxIdx < StopBeforeIdxIdx; ++ShaderIdxIdx)
		{
			DebugVisualizer.MarkDecompressedForVisualization(Header.ShaderIndices[ShaderIdxIdx]);
		}
#endif // UE_SCA_VISUALIZE_SHADER_USAGE
	}
	else
	{
		ShaderCode += ShaderEntry.UncompressedOffsetInGroup;
	}
	
	uint64 ShaderSize = Header.GetShaderUncompressedSize(ShaderIndex);

	// Dematerialized libraries materialize against the table loaded at open
	TArray<uint8> MaterializedData;
	if (EnumHasAnyFlags(Header.Flags, EIoStoreShaderCodeArchiveFlags::Dematerialized))
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FIoStoreShaderCodeArchive::MaterializeShader);
		check(MaterializationTableRef);
		if (!MaterializeShader(GroupIndex, ShaderIndex, GroupCode, MaterializedData))
		{
			// Any failure is a total failure
			UE_LOGF(LogShaderLibrary, Fatal, "Failed to materialize shader %d", ShaderIndex);
		}

		ShaderCode = MaterializedData.GetData();
		ShaderSize = MaterializedData.Num();
	}

	auto MakeCreateShaderDesc = [this, IsGroupCompressed, ShaderCode, ShaderSize, ShaderIndex, &ShaderGroupData]() -> FRHICreateShaderDesc
	{
		if (IsGroupCompressed)
		{
			return FRHICreateShaderDesc(MakeArrayView(ShaderCode, ShaderSize), this, Header.GetShaderPipelineUsage(ShaderIndex));
		}
		OnShaderGroupDataOwnerCreated();
		return FRHICreateShaderDesc(
			MakeArrayView(ShaderCode, ShaderSize),
			[ReleaseTarget = OwnerReleaseTarget, ShaderGroupDataSharedPtr = ShaderGroupData](void*)
			{
				// ShaderGroupDataSharedPtr will be released when this lambda is destroyed
				// The archive may already be gone by then, hence the shared target rather than a captured this.
				FReadScopeLock OwnerReleaseLock(ReleaseTarget->Lock);
				if (ReleaseTarget->Archive)
				{
					ReleaseTarget->Archive->OnShaderGroupDataOwnerReleased();
				}
			},
			this,
			Header.GetShaderPipelineUsage(ShaderIndex)
		);
	};
	
	FRHICreateShaderDesc CreateShaderDesc = MakeCreateShaderDesc();
	
	Visitor(CreateShaderDesc);

	DebugVisualizer.MarkCreatedForVisualization(ShaderIndex);

	PreloadEntryPtr = nullptr;	

	ReleasePreloadEntry(GroupIndex
#if UE_SCA_DEBUG_PRELOADING
						, Callsite
#endif
						);
}

TRefCountPtr<FRHIShader> FIoStoreShaderCodeArchive::CreateShader(int32 ShaderIndex, bool bRequired)
{
	TRefCountPtr<FRHIShader> Shader;

	VisitCreateShaderDesc(ShaderIndex, bRequired, [this, ShaderIndex, &Shader](const FRHICreateShaderDesc& CreateShaderDesc)
	{
		const FIoStoreShaderCodeEntry& ShaderEntry = Header.ShaderEntries[ShaderIndex];
		switch (ShaderEntry.Frequency)
		{
		case SF_Vertex: Shader = RHICreateVertexShader(CreateShaderDesc); break;
		case SF_Mesh: Shader = RHICreateMeshShader(CreateShaderDesc); break;
		case SF_Amplification: Shader = RHICreateAmplificationShader(CreateShaderDesc); break;
		case SF_Pixel: Shader = RHICreatePixelShader(CreateShaderDesc); break;
		case SF_Geometry: Shader = RHICreateGeometryShader(CreateShaderDesc); break;
		case SF_Compute: Shader = RHICreateComputeShader(CreateShaderDesc); break;
		case SF_RayGen: case SF_RayMiss: case SF_RayHitGroup: case SF_RayCallable:
#if RHI_RAYTRACING
			if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
			{
				Shader = RHICreateRayTracingShader(CreateShaderDesc, ShaderEntry.GetFrequency());
			}
#endif // RHI_RAYTRACING
			break;
		default: checkNoEntry(); break;
		}
	});

	if (Shader)
	{
		INC_DWORD_STAT(STAT_Shaders_NumShadersCreated);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING) 
		TCsvPersistentCustomStat<int>* CsvStatNumShadersCreated = FCsvProfiler::Get()->GetOrCreatePersistentCustomStatInt(TEXT("NumShadersCreated"), CSV_CATEGORY_INDEX(Shaders));
		CsvStatNumShadersCreated->Add(1);
#endif

		Shader->SetHash(Header.ShaderHashes[ShaderIndex]);
	}

	return Shader;
}
