// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetSearchCache.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "HybridSearchIndex.h"
#include "IAssetTools.h"
#include "IO/IoHash.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IVectorIndex.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"
#include "VectorIndex/FlatVectorIndex.h"
#include "VectorIndex/PQVectorIndex.h"
#include "VectorIndex/VectorIndexFactory.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{
	static FString MakeIndexPersistenceTempPath()
	{
		return FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / (FGuid::NewGuid().ToString() + TEXT(".cache"));
	}

	static void DeleteIndexPersistenceFile(const FString& Path)
	{
		IFileManager::Get().Delete(*Path, false, false, true);
		// A save keeps the replaced file under this name until the replacement is published.
		IFileManager::Get().Delete(*(Path + TEXT(".bak")), false, false, true);
	}

	/** Unique temporary cache paths, deleted on destruction. Declare before the index fixture so pending saves finish first. */
	class FIndexPersistenceTempFiles : public FNoncopyable
	{
	public:
		~FIndexPersistenceTempFiles()
		{
			for (const FString& Path : Paths)
			{
				DeleteIndexPersistenceFile(Path);
			}
		}

		FString Make()
		{
			FString Path = MakeIndexPersistenceTempPath();
			Paths.Add(Path);
			return Path;
		}

	private:
		TArray<FString> Paths;
	};

	/** The package's saved hash as FQuantizedAssetRecord::PackageHash documents it. */
	static FIoHash GetIndexPersistenceSavedHash(const FAssetData& Asset)
	{
		const TOptional<FAssetPackageData> PackageData = IAssetRegistry::GetChecked().GetAssetPackageDataCopy(Asset.PackageName);
		return PackageData ? PackageData->GetPackageSavedHash() : FIoHash();
	}

	/**
	 * A trained 2-dimensional PQ index with one-byte codes, whose 256 centroids form a 16 x 16 grid over [0, Scale]^2.
	 * Built from a serialized codebook instead of k-means training, which takes far longer. Different scales give
	 * different codebooks. Null if the codebook is rejected.
	 */
	static TUniquePtr<FPQVectorIndex> MakeIndexPersistenceTrainedPQ(float Scale)
	{
		constexpr uint64 Dimension = 2;
		constexpr uint64 SubquantizerCount = 1;
		constexpr uint64 NBits = 8;
		constexpr int32 GridSize = 16;
		// The layout DeserializeCodebook documents: d, M, nbits and the centroid count as 64-bit values, then the centroids.
		const uint64 Header[4] = {Dimension, SubquantizerCount, NBits, Dimension * (uint64(1) << NBits)};
		TArray<uint8> Codebook;
		Codebook.Append(reinterpret_cast<const uint8*>(Header), sizeof(Header));
		for (int32 Centroid = 0; Centroid < GridSize * GridSize; ++Centroid)
		{
			const float Coordinates[2] = {
				Scale * float(Centroid % GridSize) / float(GridSize - 1),
				Scale * float(Centroid / GridSize) / float(GridSize - 1)};
			Codebook.Append(reinterpret_cast<const uint8*>(Coordinates), sizeof(Coordinates));
		}
		return FPQVectorIndex::DeserializeCodebook(Codebook, int32(Dimension));
	}

	/**
	 * Opens a cache file the index has just published. Its name can appear before the saving thread has released the
	 * file, so read errors are retried briefly; content that is not a valid cache fails at once.
	 */
	static bool OpenIndexPersistenceSavedCache(FAssetSearchCache& Cache, const FString& Path, FAssetSearchCachePolicy& OutPolicy,
		EAssetSearchCacheOpenResult& OutResult)
	{
		bool bOpened = false;
		PumpGameThreadUntil([&Cache, &Path, &OutPolicy, &OutResult, &bOpened]()
		{
			bOpened = Cache.Open(Path, OutPolicy, nullptr, []() { return false; }, &OutResult);
			return bOpened || OutResult != EAssetSearchCacheOpenResult::ReadError;
		}, 2.0);
		return bOpened;
	}

	/** Loads Path into the unloaded index, starts it and waits for the cached records to become resident. */
	static bool LoadIndexPersistenceCache(const FString& Path, const IVectorIndex& Expected)
	{
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		if (!Index.LoadFromFile(Path, &Expected))
		{
			return false;
		}
		Index.StartCommandQueue();
		Index.SetAssetVisibilityFilter(ISemanticSearchModule::GetAssetVisibilityFilter());
		return PumpGameThreadUntil([&Index]() { return !Index.GetCachedIndexStats().bIsLoading; });
	}

	static bool WaitForIndexPersistenceFile(const FString& Path)
	{
		return PumpGameThreadUntil([&Path]() { return IFileManager::Get().FileExists(*Path); });
	}

	static bool IndexPersistenceResultsContain(const TOptional<TArray<FHybridSearchResult>>& Results, int64 ID)
	{
		return Results && Results->ContainsByPredicate([ID](const FHybridSearchResult& Result) { return Result.ID == ID; });
	}

	/** The basic shapes must be registered and visible to become resident. The cooked editor's visibility rules may hide them. */
	static bool IndexPersistenceShapesAreUsable(FAutomationTestBase& Test, const TArray<FAssetData>& Assets)
	{
		for (const FAssetData& Asset : Assets)
		{
			if (!Asset.IsValid())
			{
				Test.AddError(TEXT("The basic shape fixture assets are registered."));
				return false;
			}
			if (!ISemanticSearchModule::IsAssetVisible(Asset))
			{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
				Test.AddInfo(TEXT("Skipped: the cooked editor's visibility rules hide the basic shape fixture assets."));
#else
				Test.AddError(TEXT("The basic shape fixture assets are visible to the editor user."));
#endif
				return false;
			}
		}
		return true;
	}

	struct FIndexPersistenceQuantizeOutcome
	{
		TArray<uint8> Codes;
		bool bSuccess = false;
		bool bCompleted = false;
	};

	/** Runs FHybridSearchIndex::QuantizeAsync and waits for its callback, which runs on the consumer thread. */
	static FIndexPersistenceQuantizeOutcome RunIndexPersistenceQuantize(TArray<float> Embedding)
	{
		struct FState
		{
			TArray<uint8> Codes;
			bool bSuccess = false;
			std::atomic<bool> bDone{false};
		};
		const TSharedRef<FState> State = MakeShared<FState>();
		FHybridSearchIndex::Get().QuantizeAsync(MoveTemp(Embedding), [State](TArray<uint8>&& Codes, bool bQuantized)
		{
			State->Codes = MoveTemp(Codes);
			State->bSuccess = bQuantized;
			State->bDone = true;
		});
		FIndexPersistenceQuantizeOutcome Outcome;
		Outcome.bCompleted = PumpGameThreadUntil([State]() { return State->bDone.load(); });
		if (Outcome.bCompleted)
		{
			Outcome.Codes = MoveTemp(State->Codes);
			Outcome.bSuccess = State->bSuccess;
		}
		return Outcome;
	}

	static FQuantizedAssetRecord MakeIndexPersistenceRecord(const FAssetData& Asset, TArray<uint8> Codes, FString Caption, const FIoHash& PackageHash)
	{
		FQuantizedAssetRecord Record;
		Record.Asset = Asset;
		Record.Codes = MoveTemp(Codes);
		Record.Caption = MoveTemp(Caption);
		Record.PackageHash = PackageHash;
		return Record;
	}

	/**
	 * Replaces the Flat index of an FScopedSemanticSearchIndexFixture with an empty trained PQ index backed by its own
	 * temporary cache. Declare it after the fixture. On destruction, unloads the PQ index, waits for its retired save
	 * and deletes its file; the fixture then restores everything else. Game thread only.
	 */
	class FScopedIndexPersistencePQ : public FNoncopyable
	{
	public:
		FScopedIndexPersistencePQ(FAutomationTestBase& Test, const FScopedSemanticSearchIndexFixture& Fixture)
			: Quantized(MakeIndexPersistenceTrainedPQ(1.0f))
		{
			if (!Fixture.IsReady())
			{
				return;
			}
			if (!Test.TestNotNull(TEXT("The PQ test codebook deserializes into a trained index"), Quantized.Get()))
			{
				return;
			}
			Path = MakeIndexPersistenceTempPath();
			FAssetSearchCachePolicy Policy;
			Policy.IndexType = uint8(ESemanticSearchIndexType::PQ);
			Policy.Dimension = Quantized->GetDimension();
			Policy.VectorBytes = Quantized->GetCodeSize();
			Policy.Codebook = Quantized->SerializeCodebook();
			Policy.CodebookHash = Quantized->GetCodebookHash();
			{
				FAssetSearchCache Cache;
				Cache.Create(Path, Policy);
				bReady = Cache.Save(Path);
			}
			bReady = bReady && Reload();
			Test.TestTrue(TEXT("The trained PQ test index loads"), bReady);
		}

		~FScopedIndexPersistencePQ()
		{
			if (bSwapped)
			{
				FHybridSearchIndex& Index = FHybridSearchIndex::Get();
				Index.Unload();
				// Loading another cache waits for the retired save, so the PQ file can be deleted.
				Index.LoadFromFile(FString());
			}
			if (!Path.IsEmpty())
			{
				DeleteIndexPersistenceFile(Path);
			}
		}

		/** Unloads the current index and loads the PQ cache again. */
		bool Reload()
		{
			bSwapped = true;
			return FHybridSearchIndex::Get().Unload() && LoadIndexPersistenceCache(Path, *Quantized);
		}

		bool IsReady() const
		{
			return bReady;
		}

		const FString& GetCachePath() const
		{
			return Path;
		}

		const FPQVectorIndex& GetQuantized() const
		{
			return *Quantized;
		}

		TArray<uint8> Quantize(const TArray<float>& Embedding) const
		{
			return Quantized->Quantize(Embedding, 1);
		}

	private:
		TUniquePtr<FPQVectorIndex> Quantized;
		FString Path;
		bool bReady = false;
		bool bSwapped = false;
	};

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceSaveTest,
		"System.SemanticSearch.Index.Persistence.SaveWritesAddedRecords",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceSaveTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere}))
		{
			return !HasAnyErrors();
		}

		const TArray<float> CubeEmbedding = {1.0f, 0.0f};
		Fixture.Add(Cube, CubeEmbedding, TEXT("persisted cube"));
		Fixture.Add(Sphere, {0.0f, 1.0f}, TEXT("persisted sphere"));
		if (!TestTrue(TEXT("Both added assets become resident"), Fixture.WaitForVectorCount(2)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FString Destination = TempFiles.Make();
		Index.Save(Destination, Index.GetIndexId());
		if (!TestTrue(TEXT("Save writes the destination file"), WaitForIndexPersistenceFile(Destination)))
		{
			return false;
		}

		FAssetSearchCache Saved;
		FAssetSearchCachePolicy Policy;
		EAssetSearchCacheOpenResult OpenResult = EAssetSearchCacheOpenResult::Invalid;
		const bool bOpened = OpenIndexPersistenceSavedCache(Saved, Destination, Policy, OpenResult);
		if (!TestTrue(*FString::Printf(TEXT("The saved file opens as a search cache (open result %d)"), int32(OpenResult)), bOpened))
		{
			return false;
		}
		TestEqual(TEXT("The saved cache keeps the Flat index type"), int32(Policy.IndexType), int32(ESemanticSearchIndexType::Flat));
		TestEqual(TEXT("The saved cache keeps the index dimension"), Policy.Dimension, 2);
		TestEqual(TEXT("The saved cache stores raw float vectors"), Policy.VectorBytes, int32(2 * sizeof(float)));

		const int64 CubeID = GetAssetIndexID(Cube);
		const int64 SphereID = GetAssetIndexID(Sphere);
		TArray<int64> EnumeratedIDs;
		TestTrue(TEXT("The saved records can be enumerated"), Saved.Enumerate([&EnumeratedIDs](const FAssetSearchCacheMetadata& Metadata)
		{
			EnumeratedIDs.Add(Metadata.ID);
			return true;
		}));
		TestEqual(TEXT("The saved file holds exactly the added records"), EnumeratedIDs.Num(), 2);
		TestTrue(TEXT("The saved file holds the cube"), EnumeratedIDs.Contains(CubeID));
		TestTrue(TEXT("The saved file holds the sphere"), EnumeratedIDs.Contains(SphereID));

		TArray<int64> SortedIDs = {CubeID, SphereID};
		SortedIDs.Sort();
		TArray<FAssetSearchCacheRecord> Records;
		TArray<int64> InvalidIDs;
		TestTrue(TEXT("The saved records can be read back"), Saved.ReadSelected(SortedIDs, Records, InvalidIDs));
		TestEqual(TEXT("No saved record is damaged"), InvalidIDs.Num(), 0);
		const FAssetSearchCacheRecord* CubeRecord = Records.FindByPredicate([CubeID](const FAssetSearchCacheRecord& Record) { return Record.ID == CubeID; });
		if (TestNotNull(TEXT("The cube record is saved"), CubeRecord))
		{
			TArray<uint8> ExpectedVector;
			ExpectedVector.Append(reinterpret_cast<const uint8*>(CubeEmbedding.GetData()), CubeEmbedding.Num() * sizeof(float));
			TestEqual(TEXT("The saved record keeps the asset path"), CubeRecord->AssetPath, Cube.GetObjectPathString());
			TestTrue(TEXT("The saved vector holds the added embedding"), CubeRecord->Vector == ExpectedVector);
			TestFalse(TEXT("The saved record has search text while hybrid search is on"), CubeRecord->Text.IsEmpty());
			TestTrue(TEXT("The saved record carries the package's saved hash"), CubeRecord->PackageHash == GetIndexPersistenceSavedHash(Cube));
			TestFalse(TEXT("A successful add is not saved as a permanent failure"), CubeRecord->bPermanentFailure);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceStaleSaveTest,
		"System.SemanticSearch.Index.Persistence.SaveWithStaleIndexIdWritesNothing",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceStaleSaveTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("stale save cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const uint32 StaleIndexId = Index.GetIndexId();
		Index.InvalidateIndexId();
		TestTrue(TEXT("Invalidating the index ID makes the previous one stale"), Index.GetIndexId() != StaleIndexId);

		const int64 CacheBytesBefore = IFileManager::Get().FileSize(*Fixture.GetCachePath());
		const FString StaleDestination = TempFiles.Make();
		const FString CurrentDestination = TempFiles.Make();
		Index.Save(StaleDestination, StaleIndexId);
		Index.Save(Fixture.GetCachePath(), StaleIndexId);
		// Saves complete in order, so the current one finishing means the stale ones would have been written.
		Index.Save(CurrentDestination, Index.GetIndexId());
		if (!TestTrue(TEXT("A save for the current index ID completes"), WaitForIndexPersistenceFile(CurrentDestination)))
		{
			return false;
		}
		TestFalse(TEXT("A save for a stale index ID does not create its destination"), IFileManager::Get().FileExists(*StaleDestination));
		TestEqual(TEXT("A save for a stale index ID leaves the index's own cache file unchanged"),
			IFileManager::Get().FileSize(*Fixture.GetCachePath()), CacheBytesBefore);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceSaveBeforeDiscardTest,
		"System.SemanticSearch.Index.Persistence.SaveQueuedBeforeDiscardIsKept",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceSaveBeforeDiscardTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FScopedParkedIndexConsumer Parked;
		if (!TestTrue(TEXT("The consumer is held inside its batch"), Parked.Park()))
		{
			return false;
		}

		// The held consumer takes the save and the discard marker in the same batch, so the discard sees the save.
		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FString Destination = TempFiles.Make();
		Index.Save(Destination, Index.GetIndexId());
		Index.DiscardPendingMutations();
		Parked.Release();

		TestTrue(TEXT("A save queued before a discard still writes its file"), WaitForIndexPersistenceFile(Destination));
		TestFalse(TEXT("The consumer was released by the test, not by the time limit"), Parked.TimedOut());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceSavePrunesFailuresTest,
		"System.SemanticSearch.Index.Persistence.SavePrunesPermanentFailuresOutsideIndexedFolders",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceSavePrunesFailuresTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Outside = IAssetRegistry::GetChecked().GetAssetByObjectPath(
			FSoftObjectPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial")), true);
		if (!TestTrue(TEXT("The fixture assets are registered"), Cube.IsValid() && Outside.IsValid()))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		Index.MarkFailed(Cube, EAssetIndexFailureReason::PreProcessor, Index.GetIndexId());
		Index.MarkFailed(Outside, EAssetIndexFailureReason::PreProcessor, Index.GetIndexId());
		if (!TestTrue(TEXT("Both permanent failures are recorded"), PumpGameThreadUntil([&Index]()
			{
				return Index.GetCachedIndexStats().PreProcessorFailedCount == 2;
			})))
		{
			return false;
		}

		const FString Destination = TempFiles.Make();
		{
			FDirectoryPath BasicShapes;
			BasicShapes.Path = TEXT("/Engine/BasicShapes");
			// Save reads the folders when it is queued, so the guard only needs to cover the call.
			const TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, TArray<FDirectoryPath>{BasicShapes});
			Index.Save(Destination, Index.GetIndexId());
		}
		if (!TestTrue(TEXT("Save writes the destination file"), WaitForIndexPersistenceFile(Destination)))
		{
			return false;
		}
		TestTrue(TEXT("Save drops the permanent failure outside the indexed folders"), PumpGameThreadUntil([&Index]()
		{
			return Index.GetCachedIndexStats().PreProcessorFailedCount == 1;
		}));

		FAssetSearchCache Saved;
		FAssetSearchCachePolicy Policy;
		EAssetSearchCacheOpenResult OpenResult = EAssetSearchCacheOpenResult::Invalid;
		const bool bOpened = OpenIndexPersistenceSavedCache(Saved, Destination, Policy, OpenResult);
		if (!TestTrue(*FString::Printf(TEXT("The saved file opens as a search cache (open result %d)"), int32(OpenResult)), bOpened))
		{
			return false;
		}
		TArray<FAssetSearchCacheMetadata> SavedRecords;
		TestTrue(TEXT("The saved records can be enumerated"), Saved.Enumerate([&SavedRecords](const FAssetSearchCacheMetadata& Metadata)
		{
			SavedRecords.Add(Metadata);
			return true;
		}));
		TestTrue(TEXT("The saved file keeps only the permanent failure inside the indexed folders"),
			SavedRecords.Num() == 1 && SavedRecords[0].ID == GetAssetIndexID(Cube) && SavedRecords[0].bPermanentFailure);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceSaveKeepsHiddenTest,
		"System.SemanticSearch.Index.Persistence.SaveKeepsHiddenPayloads",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceSaveKeepsHiddenTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere}))
		{
			return !HasAnyErrors();
		}

		const TArray<float> SphereEmbedding = {0.0f, 1.0f};
		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("visible cube"));
		Fixture.Add(Sphere, SphereEmbedding, TEXT("hidden sphere"));
		if (!TestTrue(TEXT("Both added assets become resident"), Fixture.WaitForVectorCount(2)))
		{
			return false;
		}
		// Saves complete in order, so the marker appearing means the payloads are in the index's own file and the
		// later save has to stream the hidden one from there.
		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FString Marker = TempFiles.Make();
		Index.Save(Fixture.GetCachePath(), Index.GetIndexId());
		Index.Save(Marker, Index.GetIndexId());
		if (!TestTrue(TEXT("The index's own file is saved"), WaitForIndexPersistenceFile(Marker)))
		{
			return false;
		}

		const FName OwnerName(TEXT("SemanticSearchIndexPersistenceTest.SaveKeepsHidden"));
		ON_SCOPE_EXIT
		{
			IAssetTools::Get().GetAssetPermissionList()->UnregisterOwner(OwnerName);
		};
		IAssetTools::Get().GetAssetPermissionList()->AddDenyListItem(OwnerName, Sphere.PackageName);
		if (ISemanticSearchModule::IsAssetVisible(Sphere))
		{
			AddInfo(TEXT("Skipped: the editor applies no package deny rules here, so nothing can be hidden."));
			return true;
		}
		Index.SetAssetVisibilityFilter(ISemanticSearchModule::GetAssetVisibilityFilter());
		if (!TestTrue(TEXT("The hidden record leaves the resident set"), PumpGameThreadUntil([&Index]()
			{
				const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
				return Stats.VectorCount == 1 && !Stats.bIsLoading;
			})))
		{
			return false;
		}

		const FString Destination = TempFiles.Make();
		Index.Save(Destination, Index.GetIndexId());
		if (!TestTrue(TEXT("Save writes the destination file"), WaitForIndexPersistenceFile(Destination)))
		{
			return false;
		}
		FAssetSearchCache Saved;
		FAssetSearchCachePolicy Policy;
		EAssetSearchCacheOpenResult OpenResult = EAssetSearchCacheOpenResult::Invalid;
		const bool bOpened = OpenIndexPersistenceSavedCache(Saved, Destination, Policy, OpenResult);
		if (!TestTrue(*FString::Printf(TEXT("The saved file opens as a search cache (open result %d)"), int32(OpenResult)), bOpened))
		{
			return false;
		}
		const int64 CubeID = GetAssetIndexID(Cube);
		const int64 SphereID = GetAssetIndexID(Sphere);
		TArray<int64> SortedIDs = {CubeID, SphereID};
		SortedIDs.Sort();
		TArray<FAssetSearchCacheRecord> Records;
		TArray<int64> InvalidIDs;
		TestTrue(TEXT("The saved records can be read back"), Saved.ReadSelected(SortedIDs, Records, InvalidIDs));
		TestNotNull(TEXT("The resident record is saved"),
			Records.FindByPredicate([CubeID](const FAssetSearchCacheRecord& Record) { return Record.ID == CubeID; }));
		const FAssetSearchCacheRecord* SphereRecord = Records.FindByPredicate([SphereID](const FAssetSearchCacheRecord& Record) { return Record.ID == SphereID; });
		if (TestNotNull(TEXT("The hidden record is saved"), SphereRecord))
		{
			TArray<uint8> ExpectedVector;
			ExpectedVector.Append(reinterpret_cast<const uint8*>(SphereEmbedding.GetData()), SphereEmbedding.Num() * sizeof(float));
			TestTrue(TEXT("The hidden record keeps its vector"), SphereRecord->Vector == ExpectedVector);
			TestFalse(TEXT("The hidden record keeps its search text"), SphereRecord->Text.IsEmpty());
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceFlatMismatchTest,
		"System.SemanticSearch.Index.Persistence.LoadRejectsMismatchedFlatPolicy",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceFlatMismatchTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("reloaded cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}
		const FFlatVectorIndex WrongDimension(3);
		TestFalse(TEXT("A load expecting another dimension is rejected"), Index.LoadFromFile(Fixture.GetCachePath(), &WrongDimension));
		// The type check runs before any codebook comparison, so the expectation needs no training.
		const FPQVectorIndex QuantizedExpectation(2, 1, 8);
		TestFalse(TEXT("A load expecting a PQ index rejects a Flat cache"), Index.LoadFromFile(Fixture.GetCachePath(), &QuantizedExpectation));

		const FFlatVectorIndex Expected(2);
		if (!TestTrue(TEXT("The matching cache still loads after rejected loads"), LoadIndexPersistenceCache(Fixture.GetCachePath(), Expected)))
		{
			return false;
		}
		TestTrue(TEXT("The record saved on unload becomes resident again"), Fixture.WaitForVectorCount(1));
		TestTrue(TEXT("Search finds the reloaded record"),
			IndexPersistenceResultsContain(Fixture.Search(TEXT("reloaded cube"), {1.0f, 0.0f}, 1), GetAssetIndexID(Cube)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceQuantizedMismatchTest,
		"System.SemanticSearch.Index.Persistence.LoadRejectsMismatchedQuantizedPolicy",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceQuantizedMismatchTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}
		const FFlatVectorIndex FlatExpectation(2);
		TestFalse(TEXT("A load expecting a Flat index rejects a PQ cache"), Index.LoadFromFile(Quantized.GetCachePath(), &FlatExpectation));
		const TUniquePtr<FPQVectorIndex> OtherCodebook = MakeIndexPersistenceTrainedPQ(0.5f);
		if (TestNotNull(TEXT("The other PQ test codebook deserializes into a trained index"), OtherCodebook.Get())
			&& TestTrue(TEXT("The other trained codebook differs"), OtherCodebook->GetCodebookHash() != Quantized.GetQuantized().GetCodebookHash()))
		{
			TestFalse(TEXT("A load expecting another codebook is rejected"), Index.LoadFromFile(Quantized.GetCachePath(), OtherCodebook.Get()));
		}

		if (!TestTrue(TEXT("The matching PQ cache still loads after rejected loads"), Quantized.Reload()))
		{
			return false;
		}
		TestTrue(TEXT("The reloaded index reports the cache's codebook"), Index.GetCachedCodebookHash() == Quantized.GetQuantized().GetCodebookHash());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceMissingFileTest,
		"System.SemanticSearch.Index.Persistence.LoadMissingFileFails",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceMissingFileTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}
		const FString MissingPath = TempFiles.Make();
		const FFlatVectorIndex Expected(2);
		TestFalse(TEXT("Loading a missing cache file fails"), Index.LoadFromFile(MissingPath, &Expected));
		TestFalse(TEXT("Loading a missing cache file without an expected index also fails"), Index.LoadFromFile(MissingPath));
		TestFalse(TEXT("A failed load does not create the missing file"), IFileManager::Get().FileExists(*MissingPath));

		if (!TestTrue(TEXT("An existing cache still loads after a failed load"), LoadIndexPersistenceCache(Fixture.GetCachePath(), Expected)))
		{
			return false;
		}
		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("after missing cube"));
		TestTrue(TEXT("The reloaded index accepts new records"), Fixture.WaitForVectorCount(1));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceCorruptFileTest,
		"System.SemanticSearch.Index.Persistence.LoadCorruptFileFails",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceCorruptFileTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		TArray<uint8> Truncated;
		Truncated.Init(0xAB, 16);
		TArray<uint8> BadHeader;
		BadHeader.Init(0xAB, 256);
		const FString TruncatedPath = TempFiles.Make();
		const FString BadHeaderPath = TempFiles.Make();
		if (!TestTrue(TEXT("The corrupt files are written"),
			FFileHelper::SaveArrayToFile(Truncated, *TruncatedPath) && FFileHelper::SaveArrayToFile(BadHeader, *BadHeaderPath)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}
		const FFlatVectorIndex Expected(2);
		TestFalse(TEXT("Loading a truncated cache file fails"), Index.LoadFromFile(TruncatedPath, &Expected));
		TestFalse(TEXT("Loading a truncated cache file without an expected index also fails"), Index.LoadFromFile(TruncatedPath));
		TestFalse(TEXT("Loading a cache file with a bad header fails"), Index.LoadFromFile(BadHeaderPath, &Expected));
		TestFalse(TEXT("Loading a cache file with a bad header without an expected index also fails"), Index.LoadFromFile(BadHeaderPath));

		if (!TestTrue(TEXT("An existing cache still loads after corrupt loads"), LoadIndexPersistenceCache(Fixture.GetCachePath(), Expected)))
		{
			return false;
		}
		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("after corrupt cube"));
		TestTrue(TEXT("The reloaded index accepts new records"), Fixture.WaitForVectorCount(1));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceUnreadableFileTest,
		"System.SemanticSearch.Index.Persistence.LoadUnreadableFileFails",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceUnreadableFileTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("unreadable cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}
		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}

		// A directory in place of the file blocks recovery from the backup beside it, which reads as an I/O error.
		const FString BlockedPath = TempFiles.Make();
		const TArray<uint8> Backup = {0xAB};
		const bool bBlocked = IFileManager::Get().MakeDirectory(*BlockedPath, true)
			&& FFileHelper::SaveArrayToFile(Backup, *(BlockedPath + TEXT(".bak")));
		const FFlatVectorIndex Expected(2);
		const bool bLoaded = Index.LoadFromFile(BlockedPath, &Expected);
		IFileManager::Get().DeleteDirectory(*BlockedPath, false, true);
		DeleteIndexPersistenceFile(BlockedPath);
		// The rejected load keeps its unreadable cache for a retry save. Loading again replaces it unsaved, while an
		// Unload first would try to save it and fail.
		const bool bReloaded = LoadIndexPersistenceCache(Fixture.GetCachePath(), Expected);

		TestTrue(TEXT("The unreadable cache file is set up"), bBlocked);
		TestFalse(TEXT("Loading an unreadable cache file fails"), bLoaded);
		if (!TestTrue(TEXT("An existing cache still loads after an unreadable load"), bReloaded))
		{
			return false;
		}
		TestTrue(TEXT("The record saved on unload becomes resident again"), Fixture.WaitForVectorCount(1));
		TestTrue(TEXT("Search finds the reloaded record"),
			IndexPersistenceResultsContain(Fixture.Search(TEXT("unreadable cube"), {1.0f, 0.0f}, 1), GetAssetIndexID(Cube)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceRejectedLoadCachePathTest,
		"System.SemanticSearch.Index.Persistence.RejectedInitialLoadKeepsItsCachePath",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceRejectedLoadCachePathTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The basic shape fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
		{
			return false;
		}
		const FString MissingPath = TempFiles.Make();
		const FFlatVectorIndex Expected(Fixture.GetDimension());
		TestFalse(TEXT("Loading a missing cache file fails"), Index.LoadFromFile(MissingPath, &Expected));

		// An initial index keeps EnsureInitialized away from the settings, as Initialize's fallback after a rejected load does.
		Index.EnsureInitialized(Fixture.GetDimension(), MakeShared<FFlatVectorIndex>(Fixture.GetDimension()));
		Index.StartCommandQueue();
		Fixture.ShowAllAssets();
		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("rejected path cube"));
		if (!TestTrue(TEXT("The new index accepts a record"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}
		Index.Unload();
		// Loading another cache waits for the save Unload retired.
		Index.LoadFromFile(FString());
		TestTrue(TEXT("The cache created after the rejected load is written to the rejected file's path"), IFileManager::Get().FileExists(*MissingPath));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceAssetsOnDiskTest,
		"System.SemanticSearch.Index.Persistence.UpdateAssetsOnDiskMatchesMetadataAndSavedUpdates",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceAssetsOnDiskTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere}))
		{
			return !HasAnyErrors();
		}

		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("diskrescan cube"));
		Fixture.Add(Sphere, {0.0f, 1.0f}, TEXT("diskrescan sphere"));
		if (!TestTrue(TEXT("Both added assets become resident"), Fixture.WaitForVectorCount(2)))
		{
			return false;
		}

		const int64 CubeID = GetAssetIndexID(Cube);
		const int64 SphereID = GetAssetIndexID(Sphere);
		const TConstArrayView<FAssetData> Rescanned(&Cube, 1);
		FHybridSearchIndex& Index = Fixture.GetIndex();
		const auto SearchRescanned = [&Fixture]()
		{
			return Fixture.Search(TEXT("diskrescan"), {0.6f, 0.8f}, 4);
		};
		// Waits for a result set that contains the cube again, since the saved-version half is validated after the
		// access half and only access updates hold searches back.
		const auto SearchUntilCubeReturns = [&SearchRescanned, CubeID]()
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			TOptional<TArray<FHybridSearchResult>> Results = SearchRescanned();
			while (!IndexPersistenceResultsContain(Results, CubeID) && FPlatformTime::Seconds() < Deadline)
			{
				Results = SearchRescanned();
			}
			return Results;
		};

		const FIoHash CubeHash = GetIndexPersistenceSavedHash(Cube);
		if (CubeHash == FIoHash())
		{
			// Records without a saved hash are always current, so no version can be made obsolete.
			AddInfo(TEXT("The cube package has no saved hash; only checking that a rescan keeps every result."));
			Index.UpdateAssetsOnDisk(Rescanned);
			const TOptional<TArray<FHybridSearchResult>> Results = SearchUntilCubeReturns();
			TestTrue(TEXT("A rescan of an unchanged asset keeps its result"), IndexPersistenceResultsContain(Results, CubeID));
			TestTrue(TEXT("A rescan keeps unrelated results"), IndexPersistenceResultsContain(Results, SphereID));
			return true;
		}

		const uint64 NewerSeed = 0x5E5A11D15CULL;
		const FIoHash NewerHash = FIoHash::HashBuffer(&NewerSeed, sizeof(NewerSeed));
		TArray<int32> ResultCounts;
		for (int32 Round = 0; Round < 2; ++Round)
		{
			// A save the registry has not rescanned yet makes the cached cube obsolete.
			Index.UpdateSavedAssets(Rescanned, TOptional<FIoHash>(NewerHash));
			const TOptional<TArray<FHybridSearchResult>> Obsolete = SearchRescanned();
			TestFalse(TEXT("A newer unscanned save withholds the obsolete cached record"), IndexPersistenceResultsContain(Obsolete, CubeID));
			TestTrue(TEXT("A newer save of one asset keeps unrelated results"), IndexPersistenceResultsContain(Obsolete, SphereID));

			// The rescan publishes the registry's hash, which still matches the cached record.
			if (Round == 0)
			{
				Index.UpdateAssetsOnDisk(Rescanned);
			}
			else
			{
				Index.UpdateAssetMetadata(Rescanned);
				Index.UpdateSavedAssets(Rescanned);
			}
			const TOptional<TArray<FHybridSearchResult>> Current = SearchUntilCubeReturns();
			const TCHAR* Variant = Round == 0 ? TEXT("UpdateAssetsOnDisk") : TEXT("UpdateAssetMetadata and UpdateSavedAssets");
			TestTrue(*FString::Printf(TEXT("After %s, the record matching the registry's hash is searchable again"), Variant),
				IndexPersistenceResultsContain(Current, CubeID));
			TestTrue(*FString::Printf(TEXT("After %s, unrelated results are kept"), Variant), IndexPersistenceResultsContain(Current, SphereID));
			ResultCounts.Add(Current ? Current->Num() : INDEX_NONE);
		}
		TestEqual(TEXT("UpdateAssetsOnDisk gives the same results as UpdateAssetMetadata followed by UpdateSavedAssets"), ResultCounts[0], ResultCounts[1]);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceQuantizeTest,
		"System.SemanticSearch.Index.Quantized.QuantizeAsyncMatchesTrainedCodebook",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceQuantizeTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestTrue(TEXT("The loaded index is a trained quantized index"), Stats.bSupportsQuantization && Stats.bIsTrained);
		TestTrue(TEXT("The cached codebook hash is the PQ index's codebook hash"),
			Index.GetCachedCodebookHash() == Quantized.GetQuantized().GetCodebookHash());

		const TArray<float> Embedding = {0.25f, 0.75f};
		const FIndexPersistenceQuantizeOutcome Outcome = RunIndexPersistenceQuantize(Embedding);
		if (!TestTrue(TEXT("QuantizeAsync completes"), Outcome.bCompleted))
		{
			return false;
		}
		TestTrue(TEXT("QuantizeAsync succeeds with a trained quantized index"), Outcome.bSuccess);
		TestEqual(TEXT("QuantizeAsync returns one code vector"), Outcome.Codes.Num(), Quantized.GetQuantized().GetCodeSize());
		TestTrue(TEXT("QuantizeAsync returns the codebook's codes for the embedding"), Outcome.Codes == Quantized.Quantize(Embedding));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceQuantizeFlatTest,
		"System.SemanticSearch.Index.Quantized.QuantizeAsyncFailsOnFlat",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceQuantizeFlatTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		TestTrue(TEXT("A Flat index has no codebook hash"), Fixture.GetIndex().GetCachedCodebookHash() == FIoHash());
		const FIndexPersistenceQuantizeOutcome Outcome = RunIndexPersistenceQuantize({1.0f, 0.0f});
		if (!TestTrue(TEXT("QuantizeAsync completes"), Outcome.bCompleted))
		{
			return false;
		}
		TestFalse(TEXT("QuantizeAsync fails without a trained quantized index"), Outcome.bSuccess);
		TestEqual(TEXT("A failed QuantizeAsync returns no codes"), Outcome.Codes.Num(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceBatchAddTest,
		"System.SemanticSearch.Index.Quantized.AddQuantizedBatchAddsRecords",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceBatchAddTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere, Cone}))
		{
			return !HasAnyErrors();
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		TArray<FQuantizedAssetRecord> Records;
		Records.Add(MakeIndexPersistenceRecord(Cube, Quantized.Quantize({1.0f, 0.0f}), TEXT("quantbatch cube"), GetIndexPersistenceSavedHash(Cube)));
		Records.Add(MakeIndexPersistenceRecord(Sphere, Quantized.Quantize({0.0f, 1.0f}), TEXT("quantbatch sphere"), GetIndexPersistenceSavedHash(Sphere)));
		Index.AddQuantizedBatch(MoveTemp(Records), Index.GetIndexId());
		if (!TestTrue(TEXT("Both batch records become resident"), Fixture.WaitForVectorCount(2)))
		{
			return false;
		}
		TestEqual(TEXT("Both batch records are searchable by text"), Index.GetCachedIndexStats().BM25Count, 2);
		const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("quantbatch"), {1.0f, 0.0f}, 4);
		TestTrue(TEXT("Search finds the cube from the batch"), IndexPersistenceResultsContain(Results, GetAssetIndexID(Cube)));
		TestTrue(TEXT("Search finds the sphere from the batch"), IndexPersistenceResultsContain(Results, GetAssetIndexID(Sphere)));

		// A second source replaces one record, adds another and leaves the cube untouched.
		TArray<FQuantizedAssetRecord> Overlapping;
		Overlapping.Add(MakeIndexPersistenceRecord(Sphere, Quantized.Quantize({0.0f, 1.0f}), TEXT("updatedsphere"), GetIndexPersistenceSavedHash(Sphere)));
		Overlapping.Add(MakeIndexPersistenceRecord(Cone, Quantized.Quantize({0.5f, 0.5f}), TEXT("addedcone"), GetIndexPersistenceSavedHash(Cone)));
		Index.AddQuantizedBatch(MoveTemp(Overlapping), Index.GetIndexId());
		if (!TestTrue(TEXT("The two batches have three distinct assets"), Fixture.WaitForVectorCount(3)))
		{
			return false;
		}
		TestEqual(TEXT("A replacement keeps one text document per asset"), Index.GetCachedIndexStats().BM25Count, 3);
		const TOptional<TArray<FHybridSearchResult>> Merged = Fixture.Search(TEXT("updatedsphere"), {1.0f, 0.0f}, 6);
		TestTrue(TEXT("The earlier cube stays searchable"), IndexPersistenceResultsContain(Merged, GetAssetIndexID(Cube)));
		TestTrue(TEXT("The new cone is searchable"), IndexPersistenceResultsContain(Merged, GetAssetIndexID(Cone)));
		TestTrue(TEXT("The changed caption finds the sphere"), Merged && Merged->ContainsByPredicate([SphereID = GetAssetIndexID(Sphere)](const FHybridSearchResult& Hit)
		{
			return Hit.ID == SphereID && Hit.BM25Score >= 0.0f;
		}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceBatchIdenticalTest,
		"System.SemanticSearch.Index.Quantized.AddQuantizedBatchSkipsIdenticalRecords",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceBatchIdenticalTest::RunTest(const FString& Parameters)
	{
		FIndexPersistenceTempFiles TempFiles;
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere}))
		{
			return !HasAnyErrors();
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FString& CachePath = Quantized.GetCachePath();
		const TArray<uint8> CubeCodes = Quantized.Quantize({1.0f, 0.0f});
		const TArray<uint8> SphereCodes = Quantized.Quantize({0.0f, 1.0f});
		const auto MakeBatch = [&Cube, &Sphere, &CubeCodes, &SphereCodes](const TCHAR* CubeCaption)
		{
			TArray<FQuantizedAssetRecord> Batch;
			Batch.Add(MakeIndexPersistenceRecord(Cube, CubeCodes, CubeCaption, GetIndexPersistenceSavedHash(Cube)));
			Batch.Add(MakeIndexPersistenceRecord(Sphere, SphereCodes, TEXT("identical sphere"), GetIndexPersistenceSavedHash(Sphere)));
			return Batch;
		};
		// A same-path save of a clean cache does no I/O. Saves complete in order, so a later save to another
		// destination finishing means the same-path save has completed or was skipped.
		const auto SaveInPlace = [&Index, &CachePath, &TempFiles]()
		{
			const FString Marker = TempFiles.Make();
			Index.Save(CachePath, Index.GetIndexId());
			Index.Save(Marker, Index.GetIndexId());
			return WaitForIndexPersistenceFile(Marker);
		};

		Index.AddQuantizedBatch(MakeBatch(TEXT("identical cube")), Index.GetIndexId());
		if (!TestTrue(TEXT("Both batch records become resident"), Fixture.WaitForVectorCount(2))
			|| !TestTrue(TEXT("The first batch is saved"), SaveInPlace()))
		{
			return false;
		}

		const FDateTime Untouched(2001, 1, 1);
		IFileManager::Get().SetTimeStamp(*CachePath, Untouched);
		if (!TestTrue(TEXT("The saved cache can be marked to detect rewrites"), IFileManager::Get().GetTimeStamp(*CachePath) == Untouched))
		{
			return false;
		}

		Index.AddQuantizedBatch(MakeBatch(TEXT("identical cube")), Index.GetIndexId());
		if (!TestTrue(TEXT("The identical batch is processed"), SaveInPlace()))
		{
			return false;
		}
		TestTrue(TEXT("Re-adding identical records leaves the saved cache unwritten"), IFileManager::Get().GetTimeStamp(*CachePath) == Untouched);
		TestEqual(TEXT("Re-adding identical records keeps them resident"), Index.GetCachedIndexStats().VectorCount, 2);
		const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("identical"), {1.0f, 0.0f}, 4);
		TestTrue(TEXT("Search still finds the cube after an identical re-add"), IndexPersistenceResultsContain(Results, GetAssetIndexID(Cube)));
		TestTrue(TEXT("Search still finds the sphere after an identical re-add"), IndexPersistenceResultsContain(Results, GetAssetIndexID(Sphere)));

		// A changed caption is not identical, so the same check sees the rewrite.
		Index.AddQuantizedBatch(MakeBatch(TEXT("identical cube renamed")), Index.GetIndexId());
		if (!TestTrue(TEXT("The changed batch is processed"), SaveInPlace()))
		{
			return false;
		}
		TestTrue(TEXT("A changed record is written to the saved cache"), IFileManager::Get().GetTimeStamp(*CachePath) != Untouched);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceBatchStaleTest,
		"System.SemanticSearch.Index.Quantized.AddQuantizedBatchDropsStalePackageVersions",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceBatchStaleTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere}))
		{
			return !HasAnyErrors();
		}

		const uint64 StaleSeed = 0x57A1E0DDULL;
		const FIoHash StaleHash = FIoHash::HashBuffer(&StaleSeed, sizeof(StaleSeed));
		if (!TestTrue(TEXT("The stale hash differs from the sphere's registered hash"), StaleHash != GetIndexPersistenceSavedHash(Sphere)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		TArray<FQuantizedAssetRecord> Records;
		Records.Add(MakeIndexPersistenceRecord(Cube, Quantized.Quantize({1.0f, 0.0f}), TEXT("versioned cube"), GetIndexPersistenceSavedHash(Cube)));
		Records.Add(MakeIndexPersistenceRecord(Sphere, Quantized.Quantize({0.0f, 1.0f}), TEXT("versioned sphere"), StaleHash));
		Index.AddQuantizedBatch(MoveTemp(Records), Index.GetIndexId());
		// Both records are applied by one command, so the count settles at one only if the stale record is dropped.
		if (!TestTrue(TEXT("Only the current record becomes resident"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}
		const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("versioned"), {0.0f, 1.0f}, 4);
		TestTrue(TEXT("Search finds the record whose package version is current"), IndexPersistenceResultsContain(Results, GetAssetIndexID(Cube)));
		TestFalse(TEXT("A record whose package version no longer matches the registry is dropped"),
			IndexPersistenceResultsContain(Results, GetAssetIndexID(Sphere)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceBatchFromConsumerTest,
		"System.SemanticSearch.Index.Quantized.AddQuantizedBatchFromConsumerCallbackDoesNotWait",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceBatchFromConsumerTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube}))
		{
			return !HasAnyErrors();
		}

		const FQuantizedAssetRecord Record =
			MakeIndexPersistenceRecord(Cube, Quantized.Quantize({1.0f, 0.0f}), TEXT("consumer cube"), GetIndexPersistenceSavedHash(Cube));
		const uint32 IndexId = Fixture.GetIndex().GetIndexId();
		const TSharedRef<std::atomic<bool>> bDone = MakeShared<std::atomic<bool>>(false);
		// The consumer is the only thread that dequeues batches, so waiting for queue space here would never end.
		FHybridSearchIndex::Get().QuantizeAsync({1.0f, 0.0f}, [Record, IndexId, bDone](TArray<uint8>&&, bool)
		{
			// More batches than the queue holds before a background producer is made to wait.
			constexpr int32 NumBatches = 16;
			for (int32 BatchIndex = 0; BatchIndex < NumBatches; ++BatchIndex)
			{
				FHybridSearchIndex::Get().AddQuantizedBatch({Record}, IndexId);
			}
			bDone->store(true);
		});
		if (!TestTrue(TEXT("Batches queued from a consumer-thread callback do not wait for queue space"),
			PumpGameThreadUntil([bDone]() { return bDone->load(); })))
		{
			return false;
		}
		TestTrue(TEXT("The batches queued from the callback are applied"), Fixture.WaitForVectorCount(1));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceQuantizedDiscardTest,
		"System.SemanticSearch.Index.Quantized.DiscardDropsQueuedQuantizedAdds",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceQuantizedDiscardTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		FScopedIndexPersistencePQ Quantized(*this, Fixture);
		if (!Fixture.IsReady() || !Quantized.IsReady())
		{
			return false;
		}
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
		if (!IndexPersistenceShapesAreUsable(*this, {Cube, Sphere, Cone}))
		{
			return !HasAnyErrors();
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		TArray<FQuantizedAssetRecord> Records;
		Records.Add(MakeIndexPersistenceRecord(Sphere, Quantized.Quantize({0.0f, 1.0f}), TEXT("discarded sphere"), GetIndexPersistenceSavedHash(Sphere)));
		// Stopping the queue holds the commands so they all run in one batch, without racing the worker.
		Index.StopCommandQueue();
		Index.AddQuantized(Cube, Quantized.Quantize({1.0f, 0.0f}), TEXT("discarded cube"), {}, Index.GetIndexId());
		Index.AddQuantizedBatch(MoveTemp(Records), Index.GetIndexId());
		Index.DiscardPendingMutations();
		Index.AddQuantized(Cone, Quantized.Quantize({0.5f, 0.5f}), TEXT("kept cone"), {}, Index.GetIndexId());
		Index.StartCommandQueue();

		if (!TestTrue(TEXT("The quantized add queued after the discard becomes resident"), Fixture.WaitForVectorCount(1))
			|| !TestTrue(TEXT("The batch settles"), Fixture.Flush()))
		{
			return false;
		}
		TestEqual(TEXT("The quantized adds queued before the discard are dropped"), Index.GetCachedIndexStats().VectorCount, 1);
		const TArray<int64> IDs = {GetAssetIndexID(Cube), GetAssetIndexID(Sphere), GetAssetIndexID(Cone)};
		const TSharedRef<TOptional<TSet<int64>>> Found = MakeShared<TOptional<TSet<int64>>>();
		Index.ContainsAsync(IDs, [Found](TSet<int64>&& Contained)
		{
			Found->Emplace(MoveTemp(Contained));
		});
		TestTrue(TEXT("Only the quantized add queued after the discard is cached"), PumpGameThreadUntil([Found]() { return Found->IsSet(); })
			&& Found->GetValue().Num() == 1 && Found->GetValue().Contains(GetAssetIndexID(Cone)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceEnsureInitializedFallbackTest,
		"System.SemanticSearch.Index.Persistence.EnsureInitializedFallsBackToFlatWithoutChangingSettings",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceEnsureInitializedFallbackTest::RunTest(const FString& Parameters)
	{
		const FSettingsFilesSnapshot SettingsFiles;
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			// Empty, so the PQ preference finds no codebook on any target.
			const FScopedCodebookDirectoryForTesting CodebookDirectory;
			USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
			// The fixture pins Flat, which would hide a fallback that changes the preference.
			TGuardValue<ESemanticSearchIndexType> IndexTypeGuard(Settings->IndexType, ESemanticSearchIndexType::PQ);
			FHybridSearchIndex& Index = Fixture.GetIndex();
			if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
			{
				return false;
			}

			Index.EnsureInitialized(Fixture.GetDimension());
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			TestTrue(TEXT("EnsureInitialized initializes an unloaded index"), Stats.bIsInitialized);
			TestTrue(TEXT("Without a codebook the index falls back to Flat"), Stats.IndexType == ESemanticSearchIndexType::Flat);
			TestEqual(TEXT("The fallback index has the requested dimension"), Stats.Dimension, Fixture.GetDimension());
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			TestTrue(TEXT("A fallback on the game thread leaves the index type preference unchanged"), Settings->IndexType == ESemanticSearchIndexType::PQ);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceEnsureInitializedCodebookTest,
		"System.SemanticSearch.Index.Persistence.EnsureInitializedLoadsThePreferredCodebook",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceEnsureInitializedCodebookTest::RunTest(const FString& Parameters)
	{
		const FSettingsFilesSnapshot SettingsFiles;
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			const FScopedCodebookDirectoryForTesting CodebookDirectory;
			const TArray<uint8> Codebook = MakeTestPQCodebook();
			const TUniquePtr<FPQVectorIndex> Reference = FPQVectorIndex::DeserializeCodebook(Codebook, Fixture.GetDimension());
			if (!TestTrue(TEXT("The test codebook loads"), Reference.IsValid())
				|| !TestTrue(TEXT("The test codebook is written to the codebook folder"), CodebookDirectory.WritePQCodebook(Codebook)))
			{
				return false;
			}
			USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
			TGuardValue<ESemanticSearchIndexType> IndexTypeGuard(Settings->IndexType, ESemanticSearchIndexType::PQ);
			FHybridSearchIndex& Index = Fixture.GetIndex();
			if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
			{
				return false;
			}

			Index.EnsureInitialized(Fixture.GetDimension());
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			TestTrue(TEXT("EnsureInitialized initializes an unloaded index"), Stats.bIsInitialized);
			TestTrue(TEXT("The PQ preference loads a quantized index"), Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bSupportsQuantization);
			TestTrue(TEXT("The quantized index is trained"), Stats.bIsTrained);
			TestEqual(TEXT("The quantized index has the requested dimension"), Stats.Dimension, Fixture.GetDimension());
			TestTrue(TEXT("The quantized index uses the codebook file"), Index.GetCachedCodebookHash() == Reference->GetCodebookHash());
			TestTrue(TEXT("Loading the codebook keeps the index type preference"), Settings->IndexType == ESemanticSearchIndexType::PQ);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceEnsureInitializedInitialIndexTest,
		"System.SemanticSearch.Index.Persistence.EnsureInitializedPrefersTheInitialIndex",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceEnsureInitializedInitialIndexTest::RunTest(const FString& Parameters)
	{
		const FSettingsFilesSnapshot SettingsFiles;
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			const TArray<uint8> Codebook = MakeTestPQCodebook();
			const TUniquePtr<FPQVectorIndex> Reference = FPQVectorIndex::DeserializeCodebook(Codebook, Fixture.GetDimension());
			TSharedPtr<IVectorIndex> InitialIndex = DeserializeCodebook(ESemanticSearchIndexType::PQ, Codebook, Fixture.GetDimension());
			if (!TestTrue(TEXT("The test codebook loads"), Reference.IsValid() && InitialIndex.IsValid())
				|| !TestTrue(TEXT("The fixture prefers Flat"), Settings->IndexType == ESemanticSearchIndexType::Flat))
			{
				return false;
			}
			FHybridSearchIndex& Index = Fixture.GetIndex();
			if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
			{
				return false;
			}

			Index.EnsureInitialized(Fixture.GetDimension(), MoveTemp(InitialIndex));
			// The queue is stopped, so the new index keeps reporting a pending load; only its shape is checked.
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			TestTrue(TEXT("EnsureInitialized initializes an unloaded index"), Stats.bIsInitialized);
			TestTrue(TEXT("The initial PQ index is used over the Flat preference"),
				Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bSupportsQuantization);
			TestTrue(TEXT("The initial index is trained"), Stats.bIsTrained);
			TestEqual(TEXT("The initial index has the requested dimension"), Stats.Dimension, Fixture.GetDimension());
			TestTrue(TEXT("The index uses the initial index's codebook"), Index.GetCachedCodebookHash() == Reference->GetCodebookHash());
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			TestTrue(TEXT("An initial index leaves the index type preference unchanged"), Settings->IndexType == ESemanticSearchIndexType::Flat);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexPersistenceLazyInitializationTest,
		"System.SemanticSearch.Index.Persistence.LazyInitializationPersistsFlatOnTheGameThread",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexPersistenceLazyInitializationTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		const FSettingsFilesSnapshot SettingsFiles;
		{
			FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			const FScopedCodebookDirectoryForTesting CodebookDirectory;
			USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
			TGuardValue<ESemanticSearchIndexType> IndexTypeGuard(Settings->IndexType, ESemanticSearchIndexType::PQ);
			FHybridSearchIndex& Index = Fixture.GetIndex();
			if (!TestTrue(TEXT("The index unloads"), Index.Unload()))
			{
				return false;
			}

			// The first add initializes the index on the consumer thread.
			Index.StartCommandQueue();
			Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("lazy cube"));
			TestTrue(TEXT("The first add initializes the index"), PumpGameThreadUntil([&Index]()
			{
				return Index.GetCachedIndexStats().bIsInitialized;
			}));
			TestTrue(TEXT("Without a codebook the index falls back to Flat"), Index.GetCachedIndexStats().IndexType == ESemanticSearchIndexType::Flat);
			TestTrue(TEXT("The Flat fallback becomes the index type preference on the game thread"), PumpGameThreadUntil([Settings]()
			{
				return Settings->IndexType == ESemanticSearchIndexType::Flat;
			}));
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
