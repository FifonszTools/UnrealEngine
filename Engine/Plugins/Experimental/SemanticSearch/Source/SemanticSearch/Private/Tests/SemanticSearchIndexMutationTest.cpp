// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HybridSearchIndex.h"
#include "IO/IoHash.h"
#include "Interfaces/IVectorIndex.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/NameTypes.h"
#include "VectorIndex/FlatVectorIndex.h"

namespace UE::SemanticSearch::Private::Tests
{
	/** Registered /Engine/BasicShapes assets used by the index mutation tests. */
	struct FIndexMutationTestShapes
	{
		FAssetData Cube;
		FAssetData Cone;
		FAssetData Cylinder;
		FAssetData Sphere;
		FAssetData Plane;
	};

	static bool IndexMutationTestGetShapes(FAutomationTestBase& Test, FIndexMutationTestShapes& OutShapes)
	{
		OutShapes.Cube = GetBasicShapeAsset(TEXT("Cube"));
		OutShapes.Cone = GetBasicShapeAsset(TEXT("Cone"));
		OutShapes.Cylinder = GetBasicShapeAsset(TEXT("Cylinder"));
		OutShapes.Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		OutShapes.Plane = GetBasicShapeAsset(TEXT("Plane"));
		return Test.TestTrue(TEXT("The basic shape fixture assets are registered"),
			OutShapes.Cube.IsValid() && OutShapes.Cone.IsValid() && OutShapes.Cylinder.IsValid()
			&& OutShapes.Sphere.IsValid() && OutShapes.Plane.IsValid());
	}

	/** Waits until the cached stats report the given resident counts and no load is in progress. */
	static bool IndexMutationTestWaitForCounts(int32 VectorCount, int32 BM25Count)
	{
		return PumpGameThreadUntil([VectorCount, BM25Count]()
		{
			const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
			return Stats.VectorCount == VectorCount && Stats.BM25Count == BM25Count && !Stats.bIsLoading;
		});
	}

	/** Waits until the cached stats report FailedCount retryable failures. Used as an in-order completion marker. */
	static bool IndexMutationTestWaitForFailedCount(int32 FailedCount)
	{
		return PumpGameThreadUntil([FailedCount]()
		{
			const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
			return Stats.FailedCount == FailedCount && !Stats.bIsLoading;
		});
	}

	/**
	 * Runs ContainsAsync and waits for its game thread callback. Unset on timeout. Queries run before the mutations
	 * of the same worker batch, so only call this once the stats show that the mutations of interest were applied.
	 */
	static TOptional<TSet<int64>> IndexMutationTestContains(TArray<int64> IDs)
	{
		const TSharedRef<TOptional<TSet<int64>>> Result = MakeShared<TOptional<TSet<int64>>>();
		FHybridSearchIndex::Get().ContainsAsync(MoveTemp(IDs), [Result](TSet<int64>&& Found)
		{
			Result->Emplace(MoveTemp(Found));
		});
		if (!PumpGameThreadUntil([Result]() { return Result->IsSet(); }))
		{
			return {};
		}
		return *Result;
	}

	static bool IndexMutationTestHasExactly(const TOptional<TSet<int64>>& Found, const TSet<int64>& Expected)
	{
		if (!Found.IsSet() || Found->Num() != Expected.Num())
		{
			return false;
		}
		for (const int64 ID : Expected)
		{
			if (!Found->Contains(ID))
			{
				return false;
			}
		}
		return true;
	}

	static bool IndexMutationTestHasResult(const TOptional<TArray<FHybridSearchResult>>& Results, int64 ID)
	{
		return Results.IsSet() && Results->ContainsByPredicate([ID](const FHybridSearchResult& Result) { return Result.ID == ID; });
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationAssetIndexIDTest,
		"System.SemanticSearch.IndexMutation.AssetIndexID",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationAssetIndexIDTest::RunTest(const FString& Parameters)
	{
		// Saved indexes and caches store these IDs, so a change here invalidates every one of them.
		TestEqual(TEXT("The ID of a fixed path is the same in every run and build"),
			GetAssetIndexID(TEXT("/Game/SemanticSearchTests/Golden.Golden")), int64(4659986437946165131));

		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}

		const FString CubePath = Shapes.Cube.GetObjectPathString();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		TestEqual(TEXT("The asset and object path overloads give the same ID"), CubeID, GetAssetIndexID(CubePath));
		TestEqual(TEXT("The ID of an asset is the same on every call"), GetAssetIndexID(Shapes.Cube), CubeID);
		const FString RebuiltPath = FString::Printf(TEXT("%s.%s"), *Shapes.Cube.PackageName.ToString(), *Shapes.Cube.AssetName.ToString());
		TestEqual(TEXT("The ID depends only on the path characters"), GetAssetIndexID(RebuiltPath), CubeID);
		TestTrue(TEXT("The ID of an asset is non-negative"), CubeID >= 0);
		TestTrue(TEXT("The ID of another asset is non-negative"), GetAssetIndexID(Shapes.Cone) >= 0);
		TestTrue(TEXT("The ID of an empty path is non-negative"), GetAssetIndexID(FStringView()) >= 0);
		TestTrue(TEXT("The ID of an unregistered path is non-negative"),
			GetAssetIndexID(TEXT("/Game/SemanticSearchTests/Missing.Missing")) >= 0);
		TestNotEqual(TEXT("Different assets get different IDs"), GetAssetIndexID(Shapes.Cone), CubeID);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationCodebookPathTest,
		"System.SemanticSearch.IndexMutation.CodebookPath",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationCodebookPathTest::RunTest(const FString& Parameters)
	{
		const FString FlatPath = FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::Flat);
		const FString PQPath = FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ);
		TestTrue(TEXT("A Flat index has no codebook, so it has no codebook path"), FlatPath.IsEmpty());
		TestFalse(TEXT("A PQ index has a codebook path"), PQPath.IsEmpty());
		TestNotEqual(TEXT("Each index type has its own codebook path"), PQPath, FlatPath);
		TestEqual(TEXT("The Flat codebook path is the same on every call"), FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::Flat), FlatPath);
		TestEqual(TEXT("The PQ codebook path is the same on every call"), FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ), PQPath);
		const FString CodebookDir = FPaths::ProjectConfigDir() / TEXT("SemanticSearch");
		TestTrue(TEXT("The PQ codebook is in the project Config/SemanticSearch directory"),
			FPaths::IsSamePath(FPaths::GetPath(PQPath), CodebookDir));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationContainsTest,
		"System.SemanticSearch.IndexMutation.ContainsAsync",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationContainsTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		const TOptional<TSet<int64>> Empty = IndexMutationTestContains({});
		TestTrue(TEXT("Checking no IDs reports none"), IndexMutationTestHasExactly(Empty, {}));

		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), IndexMutationTestWaitForCounts(1, 1)))
		{
			return false;
		}

		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 SphereID = GetAssetIndexID(Shapes.Sphere);
		const int64 MissingID = GetAssetIndexID(TEXT("/Game/SemanticSearchTests/Missing.Missing"));
		TestTrue(TEXT("An indexed asset is reported as contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID}), {CubeID}));
		TestTrue(TEXT("Only the indexed asset is reported among registered and unknown IDs"),
			IndexMutationTestHasExactly(IndexMutationTestContains({SphereID, CubeID, MissingID}), {CubeID}));
		TestTrue(TEXT("A registered asset that was never added is not contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({SphereID}), {}));
		TestTrue(TEXT("An ID that belongs to no asset is not contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({MissingID}), {}));

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const FFlatVectorIndex Expected(Fixture.GetDimension());
		if (!TestTrue(TEXT("The index unloads"), Index.Unload())
			|| !TestTrue(TEXT("The saved cache loads again"), Index.LoadFromFile(Fixture.GetCachePath(), &Expected)))
		{
			return false;
		}
		// No visibility filter is published, so the loaded records stay in the cache and none becomes resident.
		Index.StartCommandQueue();
		TestTrue(TEXT("A record that is cached but not resident is reported as contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, SphereID}), {CubeID}));
		TestEqual(TEXT("The cached record is not resident"), Index.GetCachedIndexStats().VectorCount, 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationRemoveVariantsTest,
		"System.SemanticSearch.IndexMutation.RemoveVariants",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationRemoveVariantsTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 ConeID = GetAssetIndexID(Shapes.Cone);
		const int64 CylinderID = GetAssetIndexID(Shapes.Cylinder);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		Fixture.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"));
		Fixture.Add(Shapes.Cylinder, {0.7f, 0.7f}, TEXT("mutation cylinder"));
		if (!TestTrue(TEXT("The three added assets become resident"), IndexMutationTestWaitForCounts(3, 3)))
		{
			return false;
		}

		Index.Remove(Shapes.Cube);
		TestTrue(TEXT("Remove by asset drops its vector and text"), IndexMutationTestWaitForCounts(2, 2));
		TestTrue(TEXT("Remove by asset drops only that asset"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID, CylinderID}), {ConeID, CylinderID}));

		Index.RemoveByPath(Shapes.Cone.GetObjectPathString());
		TestTrue(TEXT("Remove by path drops its vector and text like remove by asset"), IndexMutationTestWaitForCounts(1, 1));
		TestTrue(TEXT("Remove by path drops only that asset like remove by asset"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID, CylinderID}), {CylinderID}));

		Index.RemoveById(CylinderID);
		TestTrue(TEXT("Remove by ID drops its vector and text like remove by asset"), IndexMutationTestWaitForCounts(0, 0));
		TestTrue(TEXT("Remove by ID drops the asset like remove by asset"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID, CylinderID}), {}));

		const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(TEXT("mutation"), {0.7f, 0.7f}, 3);
		TestTrue(TEXT("Search finds none of the removed assets"), Results.IsSet() && Results->IsEmpty());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationDiscardPendingTest,
		"System.SemanticSearch.IndexMutation.DiscardPendingMutations",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationDiscardPendingTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 ConeID = GetAssetIndexID(Shapes.Cone);
		const int64 CylinderID = GetAssetIndexID(Shapes.Cylinder);
		const int64 SphereID = GetAssetIndexID(Shapes.Sphere);
		const int64 PlaneID = GetAssetIndexID(Shapes.Plane);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		Fixture.Add(Shapes.Plane, {0.5f, 0.5f}, TEXT("mutation plane"));
		// No later add clears this failure, so only the ClearFailedState below can.
		Index.MarkFailed(Shapes.Plane, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!TestTrue(TEXT("The first assets become resident"), IndexMutationTestWaitForCounts(2, 2))
			|| !TestTrue(TEXT("The first failure is recorded"), IndexMutationTestWaitForFailedCount(1)))
		{
			return false;
		}

		// Stopping the queue holds the commands so they all run in one batch, without racing the worker.
		Index.StopCommandQueue();
		Fixture.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"));
		Index.MarkFailed(Shapes.Cone, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		Index.RemoveById(CubeID);
		Index.ClearFailedState(PlaneID);
		Index.DiscardPendingMutations();
		Fixture.Add(Shapes.Cylinder, {0.7f, 0.7f}, TEXT("mutation cylinder"));
		Fixture.Add(Shapes.Sphere, {-1.0f, 0.0f}, TEXT("mutation sphere"));
		Index.MarkFailed(Shapes.Cube, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		Index.StartCommandQueue();

		TestTrue(TEXT("The add queued before the discard is dropped, the removal and the later adds still run"), IndexMutationTestWaitForCounts(3, 3));
		TestTrue(TEXT("Only the kept asset and the assets added after the discard are contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID, CylinderID, SphereID, PlaneID}), {CylinderID, SphereID, PlaneID}));
		TestEqual(TEXT("One failure is left after the discard"), Index.GetCachedIndexStats().FailedCount, 1);

		const TSharedRef<TOptional<TSet<int64>>> Failed = MakeShared<TOptional<TSet<int64>>>();
		Index.IsFailedAsync({CubeID, ConeID, PlaneID}, [Failed](TSet<int64>&& Found)
		{
			Failed->Emplace(MoveTemp(Found));
		});
		TestTrue(TEXT("The failure queued before the discard is dropped, the clear queued before it still runs and the later failure is kept"),
			PumpGameThreadUntil([Failed]() { return Failed->IsSet(); }) && IndexMutationTestHasExactly(*Failed, {CubeID}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationStoppedQueueTest,
		"System.SemanticSearch.IndexMutation.StoppedQueueHoldsQueriesUntilRestart",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationStoppedQueueTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), IndexMutationTestWaitForCounts(1, 1)))
		{
			return false;
		}

		Index.StopCommandQueue();
		const TSharedRef<TOptional<TSet<int64>>> Held = MakeShared<TOptional<TSet<int64>>>();
		Index.ContainsAsync({CubeID}, [Held](TSet<int64>&& Found)
		{
			Held->Emplace(MoveTemp(Found));
		});
		const TOptional<TArray<FHybridSearchResult>> StoppedResults = Fixture.Search(TEXT("mutation cube"), {1.0f, 0.0f}, 1);
		// Gives a wrongly answered query time to reach the game thread.
		PumpGameThreadUntil([]() { return false; }, 0.05);
		const bool bAnsweredWhileStopped = Held->IsSet();
		Index.StartCommandQueue();

		TestTrue(TEXT("A search submitted while the queue is stopped is answered at once with no results"),
			StoppedResults.IsSet() && StoppedResults->IsEmpty());
		TestFalse(TEXT("A query queued while the queue is stopped is not answered"), bAnsweredWhileStopped);
		TestTrue(TEXT("The restarted queue answers the held query with the cached asset"),
			PumpGameThreadUntil([Held]() { return Held->IsSet(); }) && IndexMutationTestHasExactly(*Held, {CubeID}));
		TestTrue(TEXT("The same search finds the asset once the queue runs"),
			IndexMutationTestHasResult(Fixture.Search(TEXT("mutation cube"), {1.0f, 0.0f}, 1), CubeID));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationStopWaitsForBatchTest,
		"System.SemanticSearch.IndexMutation.StopCommandQueueWaitsForInFlightBatch",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationStopWaitsForBatchTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FScopedParkedIndexConsumer Parked;
		if (!TestTrue(TEXT("The consumer is held inside its batch"), Parked.Park(0.05)))
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		Index.StopCommandQueue();
		const bool bReturned = Parked.HasReturned();
		Index.StartCommandQueue();
		// Without the wait, Stop would return within microseconds, while the held callback still has about 50 ms left.
		TestTrue(TEXT("StopCommandQueue returns only after the in-flight batch has finished"), bReturned);
		TestTrue(TEXT("The restarted queue still answers queries"), Fixture.Flush());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationInvalidateIdTest,
		"System.SemanticSearch.IndexMutation.InvalidateIndexId",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationInvalidateIdTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const uint32 OldIndexId = Index.GetIndexId();
		Index.InvalidateIndexId();
		const uint32 NewIndexId = Index.GetIndexId();
		TestNotEqual(TEXT("Invalidating gives a new index ID"), NewIndexId, OldIndexId);
		TestEqual(TEXT("The index ID is stable until the next invalidation"), Index.GetIndexId(), NewIndexId);

		Index.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"), {}, OldIndexId);
		Index.MarkFailed(Shapes.Sphere, EAssetIndexFailureReason::Provider, OldIndexId);
		Index.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"), {}, NewIndexId);
		TestTrue(TEXT("Only the add tagged with the current index ID is applied"), IndexMutationTestWaitForCounts(1, 1));
		TestTrue(TEXT("The add tagged with the old index ID is dropped"),
			IndexMutationTestHasExactly(IndexMutationTestContains({GetAssetIndexID(Shapes.Cube), GetAssetIndexID(Shapes.Cone)}),
				{GetAssetIndexID(Shapes.Cone)}));
		TestEqual(TEXT("A failure tagged with the old index ID is dropped"), Index.GetCachedIndexStats().FailedCount, 0);
		return true;
	}

	/** Enough assets for the bulk-add shrink to compact the staged text, which it skips for small adds. */
	static constexpr int32 IndexMutationTestBulkAssetCount = 300;

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationShrinkTest,
		"System.SemanticSearch.IndexMutation.ShrinkAfterBulkAdd",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationShrinkTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}

		TArray<FAssetData> BulkAssets;
		BulkAssets.Reserve(IndexMutationTestBulkAssetCount);
		{
			FARFilter Filter;
			Filter.PackagePaths.Add(FName(TEXT("/Engine")));
			Filter.bRecursivePaths = true;
			Filter.bIncludeOnlyOnDiskAssets = true;
			// The completion markers below use basic shapes, so keep them out of the bulk set.
			const FName BasicShapesPath(TEXT("/Engine/BasicShapes"));
			IAssetRegistry::GetChecked().EnumerateAssets(Filter, [&BulkAssets, BasicShapesPath](const FAssetData& Asset)
			{
				if (!Asset.IsRedirector() && Asset.PackagePath != BasicShapesPath)
				{
					BulkAssets.Add(Asset);
				}
				return BulkAssets.Num() < IndexMutationTestBulkAssetCount;
			});
		}
		if (BulkAssets.Num() < IndexMutationTestBulkAssetCount)
		{
			AddInfo(TEXT("Fewer engine assets than a bulk add needs; checking only that the shrink keeps the index."));
		}

		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		for (int32 AssetIndex = 0; AssetIndex < BulkAssets.Num(); ++AssetIndex)
		{
			Fixture.Add(BulkAssets[AssetIndex], {1.0f, float(AssetIndex) / float(BulkAssets.Num())}, TEXT("bulk asset"));
		}
		// Commands run in queue order, so the failure marker is counted once every earlier add has run.
		Index.MarkFailed(Shapes.Sphere, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!TestTrue(TEXT("The bulk add completes"), IndexMutationTestWaitForFailedCount(1)))
		{
			return false;
		}
		const FSemanticSearchIndexStats Before = Index.GetCachedIndexStats();
		TestTrue(TEXT("The bulk add makes assets resident"), Before.VectorCount > 0);

		Index.ShrinkAfterBulkAdd();
		Index.MarkFailed(Shapes.Plane, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!TestTrue(TEXT("The shrink completes"), IndexMutationTestWaitForFailedCount(2)))
		{
			return false;
		}
		const FSemanticSearchIndexStats After = Index.GetCachedIndexStats();
		TestTrue(TEXT("Shrinking after a bulk add lowers or keeps the vector memory estimate"),
			After.EstimatedVectorMemoryBytes <= Before.EstimatedVectorMemoryBytes);
		// Adds leave their text staged and the shrink compacts it from this many staged documents; vector capacity
		// trimming is only a request, so only the text estimate must drop.
		constexpr int32 MinStagedDocumentsToShrink = 256;
		if (Before.BM25Count >= MinStagedDocumentsToShrink)
		{
			TestTrue(TEXT("Shrinking after a bulk add compacts the staged text"),
				After.EstimatedBM25MemoryBytes < Before.EstimatedBM25MemoryBytes);
		}
		TestEqual(TEXT("Shrinking keeps every resident vector"), After.VectorCount, Before.VectorCount);
		TestEqual(TEXT("Shrinking keeps every text document"), After.BM25Count, Before.BM25Count);
		if (!BulkAssets.IsEmpty())
		{
			const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(FString(), {1.0f, 0.0f}, 1);
			TestTrue(TEXT("Vector search still finds a bulk asset after shrinking"), Results.IsSet() && Results->Num() == 1);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationClearBM25Test,
		"System.SemanticSearch.IndexMutation.ClearBM25",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationClearBM25Test::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 ConeID = GetAssetIndexID(Shapes.Cone);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		Fixture.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"));
		if (!TestTrue(TEXT("Both assets have a vector and a text document"), IndexMutationTestWaitForCounts(2, 2)))
		{
			return false;
		}
		TestTrue(TEXT("A text search finds an asset before the text index is cleared"),
			IndexMutationTestHasResult(Fixture.Search(TEXT("mutation cube"), {}, 2), CubeID));

		Index.ClearBM25();
		TestTrue(TEXT("Clearing the text index drops every text document and keeps the vectors"), IndexMutationTestWaitForCounts(2, 0));
		const TOptional<TArray<FHybridSearchResult>> TextResults = Fixture.Search(TEXT("mutation cube"), {}, 2);
		TestTrue(TEXT("A text search finds nothing after the text index is cleared"), TextResults.IsSet() && TextResults->IsEmpty());
		const TOptional<TArray<FHybridSearchResult>> VectorResults = Fixture.Search(FString(), {1.0f, 0.0f}, 2);
		TestTrue(TEXT("A vector search still finds both assets"),
			IndexMutationTestHasResult(VectorResults, CubeID) && IndexMutationTestHasResult(VectorResults, ConeID));
		TestTrue(TEXT("The cached records are still reported as contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID}), {CubeID, ConeID}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationSetVectorIndexTest,
		"System.SemanticSearch.IndexMutation.SetVectorIndex",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationSetVectorIndexTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 ConeID = GetAssetIndexID(Shapes.Cone);
		const int64 SphereID = GetAssetIndexID(Shapes.Sphere);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		Fixture.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"));
		if (!TestTrue(TEXT("Both assets become resident"), IndexMutationTestWaitForCounts(2, 2)))
		{
			return false;
		}

		Index.SetVectorIndex(MakeShared<FFlatVectorIndex>(Fixture.GetDimension()));
		TestTrue(TEXT("Replacing the vector index with an empty one leaves no vectors or text"), IndexMutationTestWaitForCounts(0, 0));
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestTrue(TEXT("The replacement index is initialized"), Stats.bIsInitialized);
		TestEqual(TEXT("The stats report the replacement index dimension"), Stats.Dimension, Fixture.GetDimension());
		TestTrue(TEXT("The stats report a Flat replacement index"), Stats.IndexType == ESemanticSearchIndexType::Flat);
		TestFalse(TEXT("A Flat replacement index does not support quantization"), Stats.bSupportsQuantization);
		TestTrue(TEXT("Records cached for the previous index are no longer contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID}), {}));

		Fixture.Add(Shapes.Sphere, {0.7f, 0.7f}, TEXT("mutation sphere"));
		TestTrue(TEXT("An add after the replacement goes into the new index"), IndexMutationTestWaitForCounts(1, 1));
		TestTrue(TEXT("Only the asset added after the replacement is contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID, SphereID}), {SphereID}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationFlatCodebookHashTest,
		"System.SemanticSearch.IndexMutation.FlatCodebookHash",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationFlatCodebookHashTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		TestTrue(TEXT("An empty Flat index has the default codebook hash"), Index.GetCachedCodebookHash() == FIoHash());
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), IndexMutationTestWaitForCounts(1, 1)))
		{
			return false;
		}
		TestTrue(TEXT("A Flat index with vectors still has the default codebook hash"), Index.GetCachedCodebookHash() == FIoHash());
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestTrue(TEXT("The stats report a Flat index"), Stats.IndexType == ESemanticSearchIndexType::Flat);
		TestFalse(TEXT("A Flat index does not support quantization"), Stats.bSupportsQuantization);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationEnsureInitializedTest,
		"System.SemanticSearch.IndexMutation.EnsureInitializedWhenInitialized",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationEnsureInitializedTest::RunTest(const FString& Parameters)
	{
		FIndexMutationTestShapes Shapes;
		if (!IndexMutationTestGetShapes(*this, Shapes))
		{
			return false;
		}
		if (SkipIfAssetsHidden(*this, {Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Sphere, Shapes.Plane}))
		{
			return true;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = Fixture.GetIndex();
		// An uninitialized index would create one; this test only covers the initialized case.
		if (!TestTrue(TEXT("The fixture index is initialized"), Index.GetCachedIndexStats().bIsInitialized))
		{
			return false;
		}
		const int64 CubeID = GetAssetIndexID(Shapes.Cube);
		const int64 ConeID = GetAssetIndexID(Shapes.Cone);
		Fixture.Add(Shapes.Cube, {1.0f, 0.0f}, TEXT("mutation cube"));
		if (!TestTrue(TEXT("The added asset becomes resident"), IndexMutationTestWaitForCounts(1, 1)))
		{
			return false;
		}

		Index.EnsureInitialized(Fixture.GetDimension());
		Index.EnsureInitialized(Fixture.GetDimension(), MakeShared<FFlatVectorIndex>(Fixture.GetDimension()));
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestTrue(TEXT("The index stays initialized"), Stats.bIsInitialized);
		TestEqual(TEXT("The resident vectors are kept"), Stats.VectorCount, 1);
		TestEqual(TEXT("The dimension is kept"), Stats.Dimension, Fixture.GetDimension());

		Fixture.Add(Shapes.Cone, {0.0f, 1.0f}, TEXT("mutation cone"));
		TestTrue(TEXT("The existing index keeps accepting adds"), IndexMutationTestWaitForCounts(2, 2));
		TestTrue(TEXT("Assets added before and after the calls are both contained"),
			IndexMutationTestHasExactly(IndexMutationTestContains({CubeID, ConeID}), {CubeID, ConeID}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexMutationOnIndexChangedTest,
		"System.SemanticSearch.IndexMutation.OnIndexChanged",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexMutationOnIndexChangedTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		// The fixture's load can post its ready notification just after the stats report it; deliver it before listening.
		if (!TestTrue(TEXT("Work queued by the fixture settles"), Fixture.Flush()))
		{
			return false;
		}
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);

		struct FIndexMutationTestBroadcasts
		{
			int32 SuccessCount = 0;
			int32 FailureCount = 0;
			bool bOffGameThread = false;
		};
		const TSharedRef<FIndexMutationTestBroadcasts> Broadcasts = MakeShared<FIndexMutationTestBroadcasts>();
		FHybridSearchIndex& Index = Fixture.GetIndex();
		// Declared after the fixture, so the listener is removed before the fixture restores the index.
		const FDelegateHandle Handle = Index.OnIndexChanged().AddLambda([Broadcasts](bool bSuccess)
		{
			Broadcasts->bOffGameThread |= !IsInGameThread();
			if (bSuccess)
			{
				++Broadcasts->SuccessCount;
			}
			else
			{
				++Broadcasts->FailureCount;
			}
		});
		ON_SCOPE_EXIT
		{
			FHybridSearchIndex::Get().OnIndexChanged().Remove(Handle);
		};

		// Replacing the vector index reloads the visible records, so the index reports loading and then ready.
		Index.SetVectorIndex(MakeShared<FFlatVectorIndex>(Fixture.GetDimension()));
		TestTrue(TEXT("Replacing the vector index notifies listeners of a successful change"),
			PumpGameThreadUntil([Broadcasts]() { return Broadcasts->SuccessCount > 0; }));
		TestTrue(TEXT("The index finishes loading after the replacement"),
			PumpGameThreadUntil([]() { return !FHybridSearchIndex::Get().GetCachedIndexStats().bIsLoading; }));
		TestEqual(TEXT("Replacing the vector index reports no failure"), Broadcasts->FailureCount, 0);
		TestFalse(TEXT("Listeners are notified on the game thread"), Broadcasts->bOffGameThread);
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
