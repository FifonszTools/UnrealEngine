// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TextureBuildConversionCommandlet.h"

#include "Algo/Accumulate.h"
#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "Algo/Sort.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetRegistry/PackageReader.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StaticArray.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheInterface.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheReplay.h"
#include "EditorWorldUtils.h"
#include "Engine/Level.h"
#include "Engine/Texture.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "LandscapeComponent.h"
#include "LevelInstance/LevelInstanceInterface.h"
#include "Logging/LogMacros.h"
#include "Misc/Crc.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringBuilder.h"
#include "RenderCooker/TextureBuildConversionTools.h"
#include "RenderCooker/TextureBuildData.h"
#include "UObject/Class.h"
#include "UObject/LinkerLoad.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "WorldPartition/DataLayer/ExternalDataLayerEngineSubsystem.h"
#include "WorldPartition/DataLayer/ExternalDataLayerHelper.h"
#include "WorldPartition/DataLayer/ExternalDataLayerUID.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"
#include "WorldPartition/WorldPartitionHelpers.h"

DEFINE_LOG_CATEGORY_STATIC(LogTextureBuildConversionCommandlet, Log, All);

namespace UE::TextureBuildConversionCommandlet
{

using namespace UE::DerivedData;
using namespace UE::TextureDerivedData;

/** Collects the legacy texture cache keys of a replay and the textures that they were requested for. */
class FLegacyTextureReplayReader final : public ICacheReplayReader
{
public:
	TSet<FCacheKey> Keys;
	/** The keys of the serialized platform data that were requested for each texture, by texture path. */
	TMap<FString, TArray<FCacheKey, TInlineAllocator<1>>> PlatformDataKeysByTexture;
	/** The keys of the chunks of virtual textures that were fetched whole. Texture build functions do not build virtual textures. */
	TSet<FCacheKey> VirtualTextureChunkKeys;

	virtual void Read(TConstArrayView<FCachePutRequest> Requests, TConstArrayView<FCachePutResponse> Responses, EPriority Priority) override
	{
	}

	virtual void Read(TConstArrayView<FCacheGetRequest> Requests, TConstArrayView<FCacheGetResponse> Responses, EPriority Priority) override
	{
	}

	virtual void Read(TConstArrayView<FCachePutValueRequest> Requests, TConstArrayView<FCachePutValueResponse> Responses, EPriority Priority) override
	{
		// Not added by texture, because the mips of a texture are put with the same name as its platform data.
		for (const FCachePutValueRequest& Request : Requests)
		{
			if (Request.Key.Bucket == LegacyTextureBucket)
			{
				Keys.Add(Request.Key);
			}
		}
	}

	virtual void Read(TConstArrayView<FCacheGetValueRequest> Requests, TConstArrayView<FCacheGetValueResponse> Responses, EPriority Priority) override
	{
		for (const FCacheGetValueRequest& Request : Requests)
		{
			Add(Request.Name, Request.Key, Request.Policy);
		}
	}

	virtual void Read(TConstArrayView<FCacheGetChunkRequest> Requests, TConstArrayView<FCacheGetChunkResponse> Responses, EPriority Priority) override
	{
	}

private:
	void Add(FStringView Name, const FCacheKey& Key, ECachePolicy Policy)
	{
		if (Key.Bucket != LegacyTextureBucket)
		{
			return;
		}
		if (IsNamedWithKey(Name, Key))
		{
			VirtualTextureChunkKeys.Add(Key);
			return;
		}
		Keys.Add(Key);
		FStringView TexturePath;
		// The mips of a texture are checked for existence under the name of its platform data, by requests that skip the data.
		const bool bIsPlatformData = IsLegacyCachePlatformDataRequest(Name, TexturePath) && !EnumHasAnyFlags(Policy, ECachePolicy::SkipData);
		TArray<FCacheKey, TInlineAllocator<1>>& PlatformDataKeys = PlatformDataKeysByTexture.FindOrAdd(FString(TexturePath));
		if (bIsPlatformData)
		{
			PlatformDataKeys.AddUnique(Key);
		}
	}

	/**
	 * The streaming of a virtual texture names the request for a chunk with the file that it keeps the chunk in,
	 * and names the file with the legacy cache key of the chunk.
	 */
	static bool IsNamedWithKey(FStringView Name, const FCacheKey& Key)
	{
		const FStringView LegacyKey = FPathViews::GetCleanFilename(Name);
		// Only a name with the prefix is converted, because the start of other names can be invalid as a bucket.
		return LegacyKey.StartsWith(LegacyTextureKeyPrefix) && ConvertLegacyCacheKey(LegacyKey) == Key;
	}

	static constexpr FStringView LegacyTextureKeyPrefix = TEXTVIEW("TEXTURE_");
	const FCacheBucket LegacyTextureBucket = ConvertLegacyCacheKey(LegacyTextureKeyPrefix).Bucket;
};

static void FindReplayFiles(const FString& ReplayArgument, TArray<FString>& OutReplayFiles)
{
	TArray<FString> ReplayPaths;
	// Not the + that separates platforms and textures, because file paths can contain it.
	ReplayArgument.ParseIntoArray(ReplayPaths, TEXT(";"));
	for (const FString& ReplayPath : ReplayPaths)
	{
		if (IFileManager::Get().DirectoryExists(*ReplayPath))
		{
			IFileManager::Get().FindFilesRecursive(OutReplayFiles, *ReplayPath, TEXT("*.ddr"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
		}
		else
		{
			OutReplayFiles.Add(ReplayPath);
		}
	}
}

/** Returns whether a texture is in the sample. The same textures are sampled on every run and for every platform. */
static bool IsInSample(const FString& TexturePath, double SampleRatePercent)
{
	constexpr uint32 SampleBuckets = 10000;
	return (FCrc::StrCrc32(*TexturePath.ToLower()) % SampleBuckets) < static_cast<uint32>(SampleRatePercent * (SampleBuckets / 100));
}

/**
 * Returns the package of the map whose actors hold a texture that did not load by its path, or nothing when the
 * path is not in a map. A cook names such a texture as it finds it once the actors of the map are loaded.
 */
static FString FindMapPackageOfUnloadedTexture(const FString& TexturePath)
{
	FString PackageName = FPackageName::ObjectPathToPackageName(TexturePath);
	// A cook generates the packages of the streaming cells of a map in a folder under the name of the map.
	if (const int32 GeneratedIndex = PackageName.Find(*WriteToString<32>(TEXTVIEW("/"), FPackageName::GetGeneratedPackageSubPath(), TEXTVIEW("/"))); GeneratedIndex != INDEX_NONE)
	{
		PackageName.LeftInline(GeneratedIndex);
		// The cells of the actors that an external data layer adds to a map are generated under the root of the
		// layer, which is followed by the package of the map.
		if (FExternalDataLayerUID LayerUID; FExternalDataLayerHelper::IsExternalDataLayerPath(PackageName, &LayerUID))
		{
			const FString LayerFolder = FString::Printf(TEXT("/%s/"), *LayerUID.ToString());
			if (const int32 LayerFolderIndex = PackageName.Find(LayerFolder); LayerFolderIndex != INDEX_NONE)
			{
				PackageName.RightChopInline(LayerFolderIndex + LayerFolder.Len() - 1);
			}
		}
		return PackageName;
	}
	// The failed load of the texture has loaded its package.
	UPackage* Package = FindPackage(nullptr, *PackageName);
	return Package && UWorld::FindWorldInPackage(Package) ? PackageName : FString();
}

template <typename ResultType>
struct TResultCounts
{
	TStaticArray<int32, static_cast<int32>(ResultType::Count)> Counts{InPlace, 0};

	void Add(TConstArrayView<ResultType> Results)
	{
		for (ResultType Result : Results)
		{
			++Counts[static_cast<int32>(Result)];
		}
	}

	int32 Get(ResultType Result) const
	{
		return Counts[static_cast<int32>(Result)];
	}

	int32 GetTotal() const
	{
		return Algo::Accumulate(Counts, 0);
	}

	FString ToString() const
	{
		TStringBuilder<256> Builder;
		for (int32 ResultIndex = 0; ResultIndex < Counts.Num(); ++ResultIndex)
		{
			Builder << (ResultIndex ? TEXTVIEW(", ") : TEXTVIEW("")) << LexToString(static_cast<ResultType>(ResultIndex)) << TEXTVIEW("=") << Counts[ResultIndex];
		}
		return Builder.ToString();
	}
};

/** The result of each legacy cache key that was processed. */
template <typename ResultType>
struct TKeyResults
{
	TMap<FCacheKey, ResultType> ResultByKey;

	/** Keeps the first result of each key in KeysToKeep, because textures with the same key are built from the same input. */
	void Add(TConstArrayView<FCacheKey> Keys, TConstArrayView<ResultType> Results, const TSet<FCacheKey>& KeysToKeep)
	{
		for (int32 Index = 0; Index < Keys.Num(); ++Index)
		{
			if (Results[Index] != ResultType::NotRequested && KeysToKeep.Contains(Keys[Index]))
			{
				ResultByKey.FindOrAdd(Keys[Index], Results[Index]);
			}
		}
	}

	/** Counts the results of the keys that have one. */
	TResultCounts<ResultType> Count(const TSet<FCacheKey>& Keys) const
	{
		TResultCounts<ResultType> ResultCounts;
		for (const FCacheKey& Key : Keys)
		{
			if (const ResultType* Result = ResultByKey.Find(Key))
			{
				ResultCounts.Add(MakeConstArrayView(Result, 1));
			}
		}
		return ResultCounts;
	}
};

/** Copies or compares textures, and keeps the legacy cache keys that it found a texture for and what became of them. */
class FTextureProcessor
{
public:
	/** @param InCopier   The copier to copy with, or null to compare. */
	FTextureProcessor(TConstArrayView<const ITargetPlatform*> InTargetPlatforms, FTextureLegacyCacheCopier* InCopier, ETextureCacheCopyOverwrite InOverwrite)
		: TargetPlatforms(InTargetPlatforms)
		, Copier(InCopier)
		, Overwrite(InOverwrite)
	{
	}

	/**
	 * Records that a texture has the key. Returns whether to process the key: a copy of a key that is already
	 * copied finds the record, and a comparison builds, so it runs once per key.
	 */
	bool MarkKeyFound(const FCacheKey& LegacyKey)
	{
		bool bAlreadyFound = false;
		FoundKeys.Add(LegacyKey, &bAlreadyFound);
		return Copier || !bAlreadyFound;
	}

	bool IsKeyFound(const FCacheKey& LegacyKey) const
	{
		return FoundKeys.Contains(LegacyKey);
	}

	/** Processes loaded textures as one batch. */
	void ProcessTextures(TConstArrayView<UTexture*> Textures, TFunctionRef<bool (const FCacheKey& LegacyKey)> WasLegacyKeyRequested);

	/**
	 * Loads a map and processes the textures of its actors that have one of the keys.
	 * Adds the levels that the level instances of the map reference to InOutInstancedMaps.
	 */
	void ProcessMapTextures(const FString& MapPackage, const TSet<FCacheKey>& MapKeys, TArray<FString>& InOutInstancedMaps);

	FString GetCountsString() const
	{
		return Copier ? CopyCounts.ToString() : CompareCounts.ToString();
	}

	/** Logs what became of each of the keys. Returns the number of them that were not processed. */
	int32 LogKeyResults(const TSet<FCacheKey>& Keys) const;

	TResultCounts<ETextureCacheCopyResult> CopyCounts;
	TResultCounts<ETextureBuildCompareResult> CompareCounts;

private:
	/** Returns the number of textures in the package. */
	int32 ProcessPackageTextures(const UPackage* Package, const TSet<FCacheKey>& MapKeys);

	TConstArrayView<const ITargetPlatform*> TargetPlatforms;
	FTextureLegacyCacheCopier* Copier;
	ETextureCacheCopyOverwrite Overwrite;
	/** Textures with the same key are built from the same input. */
	TSet<FCacheKey> FoundKeys;
	TKeyResults<ETextureCacheCopyResult> CopyKeyResults;
	TKeyResults<ETextureBuildCompareResult> CompareKeyResults;
};

int32 FTextureProcessor::LogKeyResults(const TSet<FCacheKey>& Keys) const
{
	const int32 NumWithoutTexture = Algo::CountIf(Keys, [this](const FCacheKey& Key) { return !FoundKeys.Contains(Key); });
	int32 NumWithResult = 0;
	FString ResultCounts;
	if (Copier)
	{
		const TResultCounts<ETextureCacheCopyResult> Counts = CopyKeyResults.Count(Keys);
		NumWithResult = Counts.GetTotal();
		ResultCounts = Counts.ToString();
	}
	else
	{
		const TResultCounts<ETextureBuildCompareResult> Counts = CompareKeyResults.Count(Keys);
		NumWithResult = Counts.GetTotal();
		ResultCounts = Counts.ToString();
	}
	const int32 NumWithoutResult = Keys.Num() - NumWithResult - NumWithoutTexture;
	UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Results by legacy cache key: the replay has %d keys for these textures, %d have a result, %d have no texture, and %d have a texture and no result. %ls",
		Keys.Num(), NumWithResult, NumWithoutTexture, NumWithoutResult, *ResultCounts);
	if (NumWithoutTexture)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "No texture was found for %d of the legacy cache keys that the replay has for these textures, so they were not processed. Run with -LogCmds=\"LogTextureBuildConversionCommandlet Verbose\" to list them.", NumWithoutTexture);
	}
	// A copy and a comparison report a result for every key that they are told to process, so this guards that contract.
	if (NumWithoutResult)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "%d of the legacy cache keys that the replay has for these textures have a texture and were not processed.", NumWithoutResult);
	}
	return NumWithoutTexture + NumWithoutResult;
}

void FTextureProcessor::ProcessTextures(TConstArrayView<UTexture*> Textures, TFunctionRef<bool (const FCacheKey& LegacyKey)> WasLegacyKeyRequested)
{
	if (!Copier)
	{
		CompareTextureBuildConversion(Textures, TargetPlatforms, WasLegacyKeyRequested,
			[this](const UTexture& Texture, const ITargetPlatform& TargetPlatform, TConstArrayView<FCacheKey> LegacyKeys, TConstArrayView<ETextureBuildCompareResult> CompareResults)
			{
				CompareCounts.Add(CompareResults);
				CompareKeyResults.Add(LegacyKeys, CompareResults, FoundKeys);
				if (CompareResults.ContainsByPredicate([](ETextureBuildCompareResult Result) { return Result != ETextureBuildCompareResult::NotRequested; }))
				{
					UE_LOGF(LogTextureBuildConversionCommandlet, Verbose, "Texture '%ls' for %ls: %ls", *Texture.GetPathName(), *TargetPlatform.PlatformName(),
						*FString::JoinBy(CompareResults, TEXT(", "), [](ETextureBuildCompareResult Result) { return LexToString(Result); }));
				}
			});
		return;
	}

	for (UTexture* Texture : Textures)
	{
		Copier->AddTexture(*Texture, TargetPlatforms, WasLegacyKeyRequested);
	}
	Copier->CopyAddedTextures(Overwrite, [this](const UTexture& Texture, TConstArrayView<FCacheKey> LegacyKeys, TConstArrayView<ETextureCacheCopyResult> CopyResults)
	{
		CopyCounts.Add(CopyResults);
		CopyKeyResults.Add(LegacyKeys, CopyResults, FoundKeys);
		if (CopyResults.ContainsByPredicate([](ETextureCacheCopyResult Result) { return Result != ETextureCacheCopyResult::NotRequested; }))
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Verbose, "Texture '%ls': %ls", *Texture.GetPathName(),
				*FString::JoinBy(CopyResults, TEXT(", "), [](ETextureCacheCopyResult Result) { return LexToString(Result); }));
		}
	});
}

int32 FTextureProcessor::ProcessPackageTextures(const UPackage* Package, const TSet<FCacheKey>& MapKeys)
{
	// A cook creates the weightmaps of the mobile renderer when it caches a landscape component.
	TArray<ULandscapeComponent*> LandscapeComponents;
	ForEachObjectWithPackage(Package, [&LandscapeComponents](UObject* Object)
	{
		if (ULandscapeComponent* Component = Cast<ULandscapeComponent>(Object))
		{
			LandscapeComponents.Add(Component);
		}
		return true;
	});
	for (ULandscapeComponent* Component : LandscapeComponents)
	{
		for (const ITargetPlatform* TargetPlatform : TargetPlatforms)
		{
			Component->BeginCacheForCookedPlatformData(TargetPlatform);
		}
	}

	// Builds create objects, so the textures are collected before any of them is built.
	TArray<UTexture*> Textures;
	ForEachObjectWithPackage(Package, [&Textures](UObject* Object)
	{
		if (UTexture* Texture = Cast<UTexture>(Object))
		{
			Textures.Add(Texture);
		}
		return true;
	});
	ProcessTextures(Textures, [this, &MapKeys](const FCacheKey& LegacyKey)
	{
		return MapKeys.Contains(LegacyKey) && MarkKeyFound(LegacyKey);
	});
	return Textures.Num();
}

/** Returns whether the file of the package has a texture. A file that cannot be read is taken to have one. */
static bool HasTextureExport(FName PackageName)
{
	FString Filename;
	FPackageReader Reader;
	TMap<FSoftObjectPath, FPackageReader::FObjectData> Exports;
	TMap<FSoftObjectPath, FPackageReader::FObjectData> Imports;
	TMap<FName, bool> SoftPackageReferences;
	if (!FPackageName::DoesPackageExist(PackageName.ToString(), &Filename)
		|| !Reader.OpenPackageFile(Filename)
		|| !Reader.ReadLinkerObjects(Exports, Imports, SoftPackageReferences))
	{
		return true;
	}
	return Algo::AnyOf(Exports, [](const TPair<FSoftObjectPath, FPackageReader::FObjectData>& Export)
	{
		// A texture class is native, so it is in memory, but a saved package can name it by a path that has since been redirected.
		const FTopLevelAssetPath ClassPath = Export.Value.ClassPath.GetAssetPath();
		const UClass* Class = FindObject<UClass>(ClassPath);
		if (!Class)
		{
			const FString RedirectedPath = FLinkerLoad::FindNewPathNameForClass(ClassPath.ToString(), false /* bIsInstance */);
			Class = RedirectedPath.IsEmpty() ? nullptr : FindObject<UClass>(nullptr, *RedirectedPath);
		}
		return Class && Class->IsChildOf<UTexture>();
	});
}

void FTextureProcessor::ProcessMapTextures(const FString& MapPackage, const TSet<FCacheKey>& MapKeys, TArray<FString>& InOutInstancedMaps)
{
	UWorld::InitializationValues WorldValues;
	WorldValues.RequiresHitProxies(false);
	WorldValues.ShouldSimulatePhysics(false);
	WorldValues.EnableTraceCollision(false);
	WorldValues.CreateNavigation(false);
	WorldValues.CreateAISystem(false);
	WorldValues.AllowAudioPlayback(false);

	// A cook adds the actors of every registered external data layer to a map. An editor adds those of the active ones.
	UExternalDataLayerEngineSubsystem& DataLayerSubsystem = UExternalDataLayerEngineSubsystem::Get();
	const FDelegateHandle InjectionHandle = DataLayerSubsystem.OnExternalDataLayerOverrideInjection.AddLambda(
		[](const UWorld* World, const UExternalDataLayerAsset* DataLayerAsset, bool& bOutCanInject)
		{
			bOutCanInject = true;
		});
	ON_SCOPE_EXIT
	{
		DataLayerSubsystem.OnExternalDataLayerOverrideInjection.Remove(InjectionHandle);
	};

	FScopedEditorWorld EditorWorld(MapPackage, WorldValues);
	UWorld* World = EditorWorld.GetWorld();
	if (!World)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Warning, "Failed to load map '%ls'.", *MapPackage);
		return;
	}

	int32 NumPackages = 1;
	int32 NumTextures = ProcessPackageTextures(World->GetPackage(), MapKeys);
	const auto ProcessActorPackage = [this, &MapKeys, &NumPackages, &NumTextures](const AActor* Actor)
	{
		if (Actor->IsPackageExternal())
		{
			++NumPackages;
			NumTextures += ProcessPackageTextures(Actor->GetExternalPackage(), MapKeys);
		}
	};

	if (UWorldPartition* WorldPartition = World->GetWorldPartition())
	{
		// Only the actors that have a texture in their package are loaded, so the maps of level instances come from the descriptors.
		FWorldPartitionHelpers::ForEachActorDescInstance(WorldPartition, AActor::StaticClass(), [&InOutInstancedMaps](const FWorldPartitionActorDescInstance* ActorDesc)
		{
			if (const FName InstancedMap = ActorDesc->GetChildContainerPackage(); !InstancedMap.IsNone() && FPackageName::DoesPackageExist(InstancedMap.ToString()))
			{
				InOutInstancedMaps.AddUnique(InstancedMap.ToString());
			}
			return true;
		});
		FWorldPartitionHelpers::FForEachActorWithLoadingParams LoadingParams;
		LoadingParams.FilterActorDescInstance = [MapPackageName = World->GetPackage()->GetFName()](const FWorldPartitionActorDescInstance* ActorDesc)
		{
			// The textures in the package of the map are processed above.
			const FName ActorPackage = ActorDesc->GetActorPackage();
			return ActorPackage != MapPackageName && HasTextureExport(ActorPackage);
		};
		FWorldPartitionHelpers::ForEachActorWithLoading(WorldPartition, [this, &MapKeys, &ProcessActorPackage](const FWorldPartitionActorDescInstance* ActorDesc)
		{
			if (AActor* Actor = ActorDesc->GetActor())
			{
				ProcessActorPackage(Actor);
				// A cook reruns the construction scripts of the actors of a streaming cell, and a script can create the textures of an actor again.
				if (Actor->IsPackageExternal() && Algo::AnyOf(MapKeys, [this](const FCacheKey& Key) { return !IsKeyFound(Key); }))
				{
					Actor->RerunConstructionScripts();
					ProcessPackageTextures(Actor->GetExternalPackage(), MapKeys);
				}
			}
			return true;
		}, LoadingParams);
	}
	else
	{
		for (const ULevel* Level : World->GetLevels())
		{
			for (const AActor* Actor : Level->Actors)
			{
				if (!Actor)
				{
					continue;
				}
				ProcessActorPackage(Actor);
				if (const ILevelInstanceInterface* LevelInstance = Cast<ILevelInstanceInterface>(Actor); LevelInstance && LevelInstance->IsWorldAssetValid())
				{
					InOutInstancedMaps.AddUnique(LevelInstance->GetWorldAssetPackage());
				}
			}
		}
	}
	UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Processed %d textures in %d packages of map '%ls'. %ls", NumTextures, NumPackages, *MapPackage, *GetCountsString());
}

} // UE::TextureBuildConversionCommandlet

int32 UTextureBuildConversionCommandlet::Main(const FString& Params)
{
	using namespace UE::DerivedData;
	using namespace UE::TextureDerivedData;
	using namespace UE::TextureBuildConversionCommandlet;

	const bool bCopy = FParse::Param(*Params, TEXT("Copy"));
	const bool bVerify = FParse::Param(*Params, TEXT("Verify"));
	if (bCopy == bVerify)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "Specify exactly one of -Copy and -Verify.");
		return 1;
	}

	const TArray<ITargetPlatform*>& TargetPlatforms = GetTargetPlatformManagerRef().GetActiveTargetPlatforms();
	FString TargetPlatformArgument;
	TArray<FString> TargetPlatformNames;
	if (FParse::Value(*Params, TEXT("TargetPlatform="), TargetPlatformArgument))
	{
		TargetPlatformArgument.ParseIntoArray(TargetPlatformNames, TEXT("+"));
	}
	// The target platform manager drops the names that it does not know as long as it knows one of them.
	const bool bAllPlatforms = TargetPlatformArgument.Equals(TEXT("All"), ESearchCase::IgnoreCase);
	if (TargetPlatforms.IsEmpty() || (!bAllPlatforms && TargetPlatforms.Num() != TargetPlatformNames.Num()))
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "-TargetPlatform=%ls names %d platforms and %d of them are available.", *TargetPlatformArgument, TargetPlatformNames.Num(), TargetPlatforms.Num());
		return 1;
	}

	if (bVerify)
	{
		// Both builds store what they build, so verification must not be able to reach a cache that anything else uses.
		// The cache must also start empty, because the legacy build reads back the mips that it stores and the cache
		// keeps a value that it already has.
		const FStringView GraphName = GetDerivedDataCacheRef().GetGraphName();
		if (GraphName != TEXTVIEW("Cold"))
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Error, "-Verify requires an empty standalone local cache and the cache graph is '%.*ls'. Run with -DDC=Cold.", GraphName.Len(), GraphName.GetData());
			return 1;
		}
	}

	FLegacyTextureReplayReader Replay;
	FString ReplayArgument;
	const bool bHasReplay = FParse::Value(*Params, TEXT("Replay="), ReplayArgument);
	if (bHasReplay)
	{
		TArray<FString> ReplayFiles;
		FindReplayFiles(ReplayArgument, ReplayFiles);
		if (ReplayFiles.IsEmpty())
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Error, "No replay files found in '%ls'.", *ReplayArgument);
			return 1;
		}
		for (const FString& ReplayFile : ReplayFiles)
		{
			if (!ReadReplayFromFile(Replay, *ReplayFile))
			{
				UE_LOGF(LogTextureBuildConversionCommandlet, Error, "Failed to read replay '%ls'.", *ReplayFile);
				return 1;
			}
			UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Read replay '%ls': %d legacy texture keys for %d textures so far.", *ReplayFile, Replay.Keys.Num(), Replay.PlatformDataKeysByTexture.Num());
		}
		UE_CLOGF(!Replay.VirtualTextureChunkKeys.IsEmpty(), LogTextureBuildConversionCommandlet, Display, "The replay has %d legacy cache keys of virtual texture chunks that were fetched whole. Texture build functions do not build virtual textures, so these keys are not processed.", Replay.VirtualTextureChunkKeys.Num());
	}
	else if (bCopy)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "-Copy requires -Replay=.");
		return 1;
	}

	TArray<FString> TexturePaths;
	FString TexturesArgument;
	const bool bHasTextures = FParse::Value(*Params, TEXT("Textures="), TexturesArgument);
	if (bHasTextures)
	{
		TexturesArgument.ParseIntoArray(TexturePaths, TEXT("+"));
	}
	else if (bHasReplay)
	{
		Replay.PlatformDataKeysByTexture.GenerateKeyArray(TexturePaths);
	}
	else
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		AssetRegistry.SearchAllAssets(/*bSynchronousSearch*/ true);
		// Resolve each asset's class rather than filter by class path, because saved assets can name a texture class by a path that has since been redirected.
		AssetRegistry.EnumerateAllAssets([&TexturePaths](const FAssetData& Asset)
		{
			if (const UClass* AssetClass = Asset.GetClass(EResolveClass::Yes); AssetClass && AssetClass->IsChildOf<UTexture>())
			{
				TexturePaths.Add(Asset.GetObjectPathString());
			}
			return true;
		});
	}
	if (TexturePaths.IsEmpty())
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "Found no textures to process.");
		return 1;
	}

	double SampleRatePercent = 100.0;
	FParse::Value(*Params, TEXT("SampleRate="), SampleRatePercent);
	int32 FirstTexture = 0;
	FParse::Value(*Params, TEXT("FirstTexture="), FirstTexture);
	int32 MaxTextures = MAX_int32;
	FParse::Value(*Params, TEXT("MaxTextures="), MaxTextures);
	if (!(SampleRatePercent >= 0.01 && SampleRatePercent <= 100.0) || FirstTexture < 0 || MaxTextures <= 0)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "-SampleRate= must be at least 0.01 and at most 100, -FirstTexture= must not be negative, and -MaxTextures= must be above 0.");
		return 1;
	}
	if (SampleRatePercent < 100.0)
	{
		TexturePaths.RemoveAll([SampleRatePercent](const FString& TexturePath) { return !IsInSample(TexturePath, SampleRatePercent); });
	}
	if (TexturePaths.IsEmpty())
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "The sample has no textures. Raise -SampleRate=.");
		return 1;
	}
	Algo::Sort(TexturePaths);
	if (FirstTexture >= TexturePaths.Num())
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "-FirstTexture=%d is past the end of the %d textures.", FirstTexture, TexturePaths.Num());
		return 1;
	}
	const TConstArrayView<FString> TexturesToProcess = TConstArrayView<FString>(TexturePaths).Mid(FirstTexture, MaxTextures);
	const int32 EndTexture = FirstTexture + TexturesToProcess.Num();

	TArray<const ITargetPlatform*> PlatformsToProcess;
	PlatformsToProcess.Append(TargetPlatforms);
	if (bHasReplay)
	{
		// A cook also builds textures for the platform that the editor runs on, and its replay has their keys.
		PlatformsToProcess.AddUnique(GetTargetPlatformManagerRef().GetRunningTargetPlatform());
	}
	UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Processing textures %d to %d of %d for %d platforms.", FirstTexture, EndTexture, TexturePaths.Num(), PlatformsToProcess.Num());

	TOptional<FTextureLegacyCacheCopier> Copier;
	if (bCopy)
	{
		Copier.Emplace();
		if (!Copier->CanCopy())
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Error, "Another build worker executor is active, so texture builds would not take the legacy cache data. Run without remote or local worker execution.");
			return 1;
		}
	}
	const ETextureCacheCopyOverwrite Overwrite = FParse::Param(*Params, TEXT("Overwrite")) ? ETextureCacheCopyOverwrite::Yes : ETextureCacheCopyOverwrite::No;

	FTextureProcessor Processor(PlatformsToProcess, Copier.GetPtrOrNull(), Overwrite);
	int32 NumNotLoaded = 0;
	int32 NextTexture = FirstTexture;
	// The replay keys of the textures that did not load by path, by the map whose actors hold them.
	TMap<FString, TSet<FCacheKey>> KeysByMap;

	const auto WasLegacyKeyRequested = [bHasReplay, &Replay, &Processor](const FCacheKey& LegacyKey)
	{
		return !bHasReplay || (Replay.Keys.Contains(LegacyKey) && Processor.MarkKeyFound(LegacyKey));
	};

	const auto HasKeyToFind = [&Replay, &Processor](const FString& TexturePath)
	{
		return Algo::AnyOf(Replay.PlatformDataKeysByTexture.FindRef(TexturePath), [&Processor](const FCacheKey& Key) { return !Processor.IsKeyFound(Key); });
	};
	TArray<FString> TexturesWithCompositeAndKeyToFind;

	const auto LoadTexture = [&TargetPlatforms](const FString& TexturePath)
	{
		const auto Load = [&TexturePath]
		{
			return LoadObject<UTexture>(nullptr, *TexturePath, nullptr, LOAD_NoWarn | LOAD_Quiet);
		};
		UTexture* Texture = Load();
		if (!Texture)
		{
			// A cook mounts the plugins that game features leave installed and not mounted.
			const FString PluginName(FPathViews::GetMountPointNameFromPath(TexturePath));
			if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName);
				Plugin && !Plugin->IsMounted() && IPluginManager::Get().MountExplicitlyLoadedPlugin(PluginName))
			{
				Texture = Load();
			}
		}
		if (!Texture)
		{
			// An asset can create textures when a cook caches its platform data, as a Niagara system does for the curves of its scripts.
			if (UObject* Asset = FindObject<UObject>(nullptr, *FSoftObjectPath(TexturePath).GetWithoutSubPath().ToString()))
			{
				for (const ITargetPlatform* TargetPlatform : TargetPlatforms)
				{
					Asset->BeginCacheForCookedPlatformData(TargetPlatform);
					while (!Asset->IsCachedCookedPlatformDataLoaded(TargetPlatform))
					{
						FAssetCompilingManager::Get().ProcessAsyncTasks();
						FPlatformProcess::Sleep(0.01f);
					}
				}
				Texture = Load();
			}
		}
		return Texture;
	};

	constexpr int32 TexturesPerBatch = 64;
	constexpr int32 BatchesPerProgressLog = 16;
	TArray<UTexture*> BatchTextures;
	// The paths that the textures of the batch were loaded by, which a redirector can make differ from their own.
	TArray<FString> BatchTexturePaths;
	for (int32 BatchIndex = 0; BatchIndex * TexturesPerBatch < TexturesToProcess.Num(); ++BatchIndex)
	{
		BatchTextures.Reset();
		BatchTexturePaths.Reset();
		for (const FString& TexturePath : TexturesToProcess.Mid(BatchIndex * TexturesPerBatch, TexturesPerBatch))
		{
			++NextTexture;
			if (UTexture* Texture = LoadTexture(TexturePath))
			{
				BatchTextures.Add(Texture);
				BatchTexturePaths.Add(TexturePath);
				continue;
			}
			const FString MapPackage = bHasReplay ? FindMapPackageOfUnloadedTexture(TexturePath) : FString();
			if (!MapPackage.IsEmpty())
			{
				KeysByMap.FindOrAdd(MapPackage).Append(Replay.PlatformDataKeysByTexture.FindRef(TexturePath));
			}
			else
			{
				++NumNotLoaded;
				UE_LOGF(LogTextureBuildConversionCommandlet, Verbose, "Failed to load texture '%ls'.", *TexturePath);
			}
		}

		Processor.ProcessTextures(BatchTextures, WasLegacyKeyRequested);
		for (int32 TextureIndex = 0; TextureIndex < BatchTextures.Num(); ++TextureIndex)
		{
			if (BatchTextures[TextureIndex]->GetPartial<FTextureBuildData>().GetCompositeTexture() && HasKeyToFind(BatchTexturePaths[TextureIndex]))
			{
				TexturesWithCompositeAndKeyToFind.Add(BatchTexturePaths[TextureIndex]);
			}
		}
		// Unloads the textures of the batch, which processing requires before it is given more.
		CollectGarbage(RF_NoFlags);
		if ((BatchIndex + 1) % BatchesPerProgressLog == 0)
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Processed up to texture %d of %d. %ls", NextTexture, EndTexture, *Processor.GetCountsString());
		}
	}

	// A cook builds a texture without its composite texture when it cannot load the package of the composite texture,
	// for example before the plugin of that package is mounted, and every plugin is mounted here.
	int32 NumWithoutComposite = 0;
	TArray<UTexture*> CompositeTextures;
	for (int32 BatchIndex = 0; BatchIndex * TexturesPerBatch < TexturesWithCompositeAndKeyToFind.Num(); ++BatchIndex)
	{
		BatchTextures.Reset();
		CompositeTextures.Reset();
		for (const FString& TexturePath : MakeConstArrayView(TexturesWithCompositeAndKeyToFind).Mid(BatchIndex * TexturesPerBatch, TexturesPerBatch))
		{
			// Another texture can have had the key since.
			UTexture* Texture = HasKeyToFind(TexturePath) ? LoadObject<UTexture>(nullptr, *TexturePath, nullptr, LOAD_NoWarn | LOAD_Quiet) : nullptr;
			// Two paths can load the same texture.
			if (Texture && !BatchTextures.Contains(Texture))
			{
				BatchTextures.Add(Texture);
				CompositeTextures.Add(Texture->GetPartial<FTextureBuildData>().GetCompositeTexture());
				Texture->GetPartial<FTextureBuildData>().SetCompositeTexture(nullptr);
			}
		}
		Processor.ProcessTextures(BatchTextures, WasLegacyKeyRequested);
		for (int32 TextureIndex = 0; TextureIndex < BatchTextures.Num(); ++TextureIndex)
		{
			BatchTextures[TextureIndex]->GetPartial<FTextureBuildData>().SetCompositeTexture(CompositeTextures[TextureIndex]);
		}
		NumWithoutComposite += BatchTextures.Num();
		CollectGarbage(RF_NoFlags);
	}
	UE_CLOGF(NumWithoutComposite, LogTextureBuildConversionCommandlet, Display, "Processed %d textures again without their composite texture. %ls", NumWithoutComposite, *Processor.GetCountsString());

	KeysByMap.KeySort(TLess<FString>());
	for (const TPair<FString, TSet<FCacheKey>>& Map : KeysByMap)
	{
		// A cook copies the actors of a level instance into the map, and the copies have textures of their own
		// that are built from the same input, so the levels that its level instances reference are searched as well.
		TArray<FString> MapsToLoad;
		MapsToLoad.Add(Map.Key);
		for (int32 MapIndex = 0; MapIndex < MapsToLoad.Num(); ++MapIndex)
		{
			const int32 NumKeysToFind = Algo::CountIf(Map.Value, [&Processor](const FCacheKey& Key) { return !Processor.IsKeyFound(Key); });
			if (NumKeysToFind == 0)
			{
				break;
			}
			// Copied because processing the map adds to the array.
			const FString MapPackage = MapsToLoad[MapIndex];
			UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Loading the actors of map '%ls' to find the textures of %d legacy cache keys.", *MapPackage, NumKeysToFind);
			Processor.ProcessMapTextures(MapPackage, Map.Value, MapsToLoad);
		}
	}
	CollectGarbage(RF_NoFlags);

	UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Processed %d textures.", TexturesToProcess.Num());
	// A replay can name textures that are not assets, but a texture that was asked for by name has to load.
	bool bFailed = false;
	if (NumNotLoaded && bHasTextures)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "%d of the textures in -Textures= could not be loaded.", NumNotLoaded);
		bFailed = true;
	}
	else if (NumNotLoaded)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Warning, "%d textures could not be loaded and are not in a map. Run with -LogCmds=\"LogTextureBuildConversionCommandlet Verbose\" to list them.", NumNotLoaded);
	}

	// Identical textures at different paths have the same key.
	TSet<FCacheKey> ReplayKeys;
	for (const FString& TexturePath : TexturesToProcess)
	{
		for (const FCacheKey& LegacyKey : Replay.PlatformDataKeysByTexture.FindRef(TexturePath))
		{
			ReplayKeys.Add(LegacyKey);
			if (!Processor.IsKeyFound(LegacyKey))
			{
				UE_LOGF(LogTextureBuildConversionCommandlet, Verbose, "No texture was found for legacy cache key %ls of '%ls'.", *WriteToString<96>(LegacyKey), *TexturePath);
			}
		}
	}
	if (bHasReplay && Processor.LogKeyResults(ReplayKeys) > 0)
	{
		bFailed = true;
	}

	if (bCopy)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Copy results by texture format: %ls", *Processor.CopyCounts.ToString());
		if (const int32 NumMissing = Processor.CopyCounts.Get(ETextureCacheCopyResult::LegacyDataMissing))
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Warning, "%d texture formats have no complete legacy cache data to copy, so a cook using texture build functions will build them.", NumMissing);
		}
		const int32 NumFailed = Processor.CopyCounts.Get(ETextureCacheCopyResult::Failed);
		const int32 NumDifferent = Processor.CopyCounts.Get(ETextureCacheCopyResult::PresentButDifferent);
		if (NumFailed || NumDifferent)
		{
			UE_LOGF(LogTextureBuildConversionCommandlet, Error, "%d texture formats failed to copy and %d have build cache records that differ from the legacy cache. Use -Overwrite to replace those.", NumFailed, NumDifferent);
			bFailed = true;
		}
		return bFailed ? 1 : 0;
	}

	UE_LOGF(LogTextureBuildConversionCommandlet, Display, "Verify results by texture format: %ls", *Processor.CompareCounts.ToString());
	if (const int32 NumNondeterministic = Processor.CompareCounts.Get(ETextureBuildCompareResult::Nondeterministic))
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Warning, "%d texture formats built differently twice with their build functions, so they could not be compared with the legacy build.", NumNondeterministic);
	}
	const int32 NumFailed = Processor.CompareCounts.Get(ETextureBuildCompareResult::Failed);
	const int32 NumDifferent = Processor.CompareCounts.Get(ETextureBuildCompareResult::Different);
	if (NumFailed || NumDifferent)
	{
		UE_LOGF(LogTextureBuildConversionCommandlet, Error, "%d texture formats failed to build and %d built differently with the legacy build and with their build functions.", NumFailed, NumDifferent);
		bFailed = true;
	}
	return bFailed ? 1 : 0;
}
