// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "HybridSearchIndex.h"
#include "IO/IoHash.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/NameTypes.h"

namespace UE::SemanticSearch::Private::Tests
{
	/** Registered /Engine/BasicShapes assets and their index IDs, used as failure fixtures. */
	struct FFailureStateShapes
	{
		FAssetData Cube;
		FAssetData Cone;
		FAssetData Cylinder;
		FAssetData Plane;
		FAssetData Sphere;
		int64 CubeID = 0;
		int64 ConeID = 0;
		int64 CylinderID = 0;
		int64 PlaneID = 0;
		int64 SphereID = 0;

		FFailureStateShapes()
			: Cube(GetBasicShapeAsset(TEXT("Cube")))
			, Cone(GetBasicShapeAsset(TEXT("Cone")))
			, Cylinder(GetBasicShapeAsset(TEXT("Cylinder")))
			, Plane(GetBasicShapeAsset(TEXT("Plane")))
			, Sphere(GetBasicShapeAsset(TEXT("Sphere")))
			, CubeID(GetAssetIndexID(Cube))
			, ConeID(GetAssetIndexID(Cone))
			, CylinderID(GetAssetIndexID(Cylinder))
			, PlaneID(GetAssetIndexID(Plane))
			, SphereID(GetAssetIndexID(Sphere))
		{
		}

		bool IsValid() const
		{
			return Cube.IsValid() && Cone.IsValid() && Cylinder.IsValid() && Plane.IsValid() && Sphere.IsValid();
		}

		TArray<int64> GetAllIDs() const
		{
			return {CubeID, ConeID, CylinderID, PlaneID, SphereID};
		}
	};

	enum class EFailureStateQuery : uint8
	{
		AnyFailure,
		RetryableOnly,
	};

	/** Queues an asset failure for the current index generation. */
	static void MarkFailureStateAsset(const FAssetData& Asset, EAssetIndexFailureReason Reason)
	{
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Index.MarkFailed(Asset, Reason, Index.GetIndexId());
	}

	/**
	 * Waits until the cached stats report exactly the given failure counts. Mutations run in order on the consumer, so
	 * reaching the counts of the last queued change means every earlier change was applied too.
	 */
	static bool WaitForFailureStateCounts(FAutomationTestBase& Test, const TCHAR* What, int32 Failed, int32 FailedInRetryScope, int32 PreProcessorFailed)
	{
		const bool bReached = PumpGameThreadUntil([Failed, FailedInRetryScope, PreProcessorFailed]()
		{
			const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
			return Stats.FailedCount == Failed
				&& Stats.FailedInRetryScopeCount == FailedInRetryScope
				&& Stats.PreProcessorFailedCount == PreProcessorFailed;
		});
		if (!bReached)
		{
			const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
			Test.AddError(FString::Printf(TEXT("%s: expected %d retryable, %d in retry scope and %d permanent failures, but the index reports %d, %d and %d."),
				What, Failed, FailedInRetryScope, PreProcessorFailed, Stats.FailedCount, Stats.FailedInRetryScopeCount, Stats.PreProcessorFailedCount));
		}
		return bReached;
	}

	/** Runs IsFailedAsync or IsRetryableFailedAsync and waits for its game thread callback. Unset on timeout. */
	static TOptional<TSet<int64>> QueryFailureStateIDs(EFailureStateQuery Query, TArray<int64> IDs)
	{
		const TSharedRef<TOptional<TSet<int64>>> Result = MakeShared<TOptional<TSet<int64>>>();
		TFunction<void(TSet<int64>&&)> Callback = [Result](TSet<int64>&& FoundIDs)
		{
			Result->Emplace(MoveTemp(FoundIDs));
		};
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		if (Query == EFailureStateQuery::RetryableOnly)
		{
			Index.IsRetryableFailedAsync(MoveTemp(IDs), MoveTemp(Callback));
		}
		else
		{
			Index.IsFailedAsync(MoveTemp(IDs), MoveTemp(Callback));
		}
		if (!PumpGameThreadUntil([Result]() { return Result->IsSet(); }))
		{
			return {};
		}
		return *Result;
	}

	/** Checks that a failed-set query completed and returned exactly Expected. */
	static bool TestFailureStateIDs(FAutomationTestBase& Test, const TCHAR* What, const TOptional<TSet<int64>>& Found, const TSet<int64>& Expected)
	{
		if (!Found)
		{
			Test.AddError(FString::Printf(TEXT("%s: the failed-set query did not complete."), What));
			return false;
		}
		return Test.TestTrue(What, Found->Num() == Expected.Num() && Found->Includes(Expected));
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateReasonClassificationTest,
		"System.SemanticSearch.FailureState.ReasonClassification",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateReasonClassificationTest::RunTest(const FString& Parameters)
	{
		TestTrue(TEXT("A pre-processor failure is permanent"), IsPreProcessorFailure(EAssetIndexFailureReason::PreProcessor));
		TestFalse(TEXT("A provider failure is not permanent"), IsPreProcessorFailure(EAssetIndexFailureReason::Provider));
		TestFalse(TEXT("Success is not a permanent failure"), IsPreProcessorFailure(EAssetIndexFailureReason::None));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateBucketsTest,
		"System.SemanticSearch.FailureState.Buckets",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateBucketsTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady()
			|| !WaitForFailureStateCounts(*this, TEXT("A fresh index has no failures"), 0, 0, 0))
		{
			return false;
		}

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("A provider failure is retryable and a pre-processor failure is permanent"), 1, 1, 1))
		{
			return false;
		}

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("Failing the same asset again counts it once"), 2, 2, 1))
		{
			return false;
		}

		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("A retryable failure that then fails pre-processing moves to the permanent bucket"), 1, 1, 2))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("An asset moved to the permanent bucket is no longer retryable"),
			QueryFailureStateIDs(EFailureStateQuery::RetryableOnly, {Shapes.SphereID}), TSet<int64>());
		TestFailureStateIDs(*this, TEXT("An asset moved to the permanent bucket is still reported as failed"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, {Shapes.SphereID}), TSet<int64>{Shapes.SphereID});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateQueriesTest,
		"System.SemanticSearch.FailureState.Queries",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateQueriesTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		TestFailureStateIDs(*this, TEXT("No asset is failed in a fresh index"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>());

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("Both failures are recorded"), 1, 1, 1))
		{
			return false;
		}

		TestFailureStateIDs(*this, TEXT("IsFailedAsync returns retryable and permanent failures among the requested IDs"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>{Shapes.CubeID, Shapes.ConeID});
		TestFailureStateIDs(*this, TEXT("IsRetryableFailedAsync returns only the retryable failures among the requested IDs"),
			QueryFailureStateIDs(EFailureStateQuery::RetryableOnly, Shapes.GetAllIDs()), TSet<int64>{Shapes.CubeID});
		TestFailureStateIDs(*this, TEXT("IsFailedAsync returns only requested IDs"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, {Shapes.ConeID, Shapes.SphereID}), TSet<int64>{Shapes.ConeID});
		TestFailureStateIDs(*this, TEXT("IsRetryableFailedAsync does not return a permanent failure"),
			QueryFailureStateIDs(EFailureStateQuery::RetryableOnly, {Shapes.ConeID}), TSet<int64>());
		TestFailureStateIDs(*this, TEXT("IsFailedAsync with no IDs returns nothing"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, {}), TSet<int64>());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateStaleIndexIdTest,
		"System.SemanticSearch.FailureState.StaleIndexId",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateStaleIndexIdTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const uint32 StaleIndexId = Index.GetIndexId() + 1;
		Index.MarkFailed(Shapes.Cube, EAssetIndexFailureReason::Provider, StaleIndexId);
		Index.MarkFailed(Shapes.Cone, EAssetIndexFailureReason::PreProcessor, StaleIndexId);
		// Queued after the stale reports, so reaching its counts means they were processed or dropped.
		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("Failures reported for another index generation are dropped"), 1, 1, 0))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("Only the failure for the current index generation is recorded"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>{Shapes.SphereID});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStatePackageVersionTest,
		"System.SemanticSearch.FailureState.PackageVersion",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStatePackageVersionTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const FString SavedVersion = FGuid::NewGuid().ToString();
		const FIoHash SavedHash = FIoHash::HashBuffer(*SavedVersion, SavedVersion.Len() * sizeof(TCHAR));
		// A save the registry has not rescanned yet replaces the version a failure report captures.
		Index.UpdateSavedAssets(MakeConstArrayView(&Shapes.Cube, 1), SavedHash);
		ON_SCOPE_EXIT
		{
			// Without a saved hash the observed save retires, as on a registry rescan.
			FHybridSearchIndex::Get().UpdateSavedAssets(MakeConstArrayView(&Shapes.Cube, 1));
		};

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("A failure for a package version replaced by a newer save is dropped"), 1, 1, 0))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("Only the failure for the current package version is recorded"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, {Shapes.CubeID, Shapes.ConeID}), TSet<int64>{Shapes.ConeID});

		Index.UpdateSavedAssets(MakeConstArrayView(&Shapes.Cube, 1));
		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("A failure for the package version the registry reports again is recorded"), 2, 2, 0))
		{
			return false;
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateRetryScopeTest,
		"System.SemanticSearch.FailureState.RetryScope",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateRetryScopeTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		ON_SCOPE_EXIT
		{
			FHybridSearchIndex::Get().SetRetryScope(TUniqueFunction<bool(const FAssetData&)>());
		};

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("Without a retry scope every retryable failure is in scope"), 2, 2, 0))
		{
			return false;
		}

		Index.SetRetryScope(TUniqueFunction<bool(const FAssetData&)>(
			[CubeName = Shapes.Cube.AssetName, CylinderName = Shapes.Cylinder.AssetName](const FAssetData& Asset)
			{
				return Asset.AssetName == CubeName || Asset.AssetName == CylinderName;
			}));
		if (!WaitForFailureStateCounts(*this, TEXT("Setting a retry scope recounts the existing retryable failures"), 2, 1, 0))
		{
			return false;
		}

		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("A new retryable failure outside the scope is not counted in scope"), 3, 1, 0))
		{
			return false;
		}

		MarkFailureStateAsset(Shapes.Cylinder, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("A permanent failure inside the scope is not counted in scope"), 3, 1, 1))
		{
			return false;
		}

		TestFailureStateIDs(*this, TEXT("The retry scope does not restrict which retryable failures are reported"),
			QueryFailureStateIDs(EFailureStateQuery::RetryableOnly, Shapes.GetAllIDs()), TSet<int64>{Shapes.CubeID, Shapes.ConeID, Shapes.SphereID});

		Index.ClearFailedState(Shapes.CubeID);
		if (!WaitForFailureStateCounts(*this, TEXT("Clearing an in-scope failure lowers the in-scope count"), 2, 0, 1))
		{
			return false;
		}

		Index.SetRetryScope(TUniqueFunction<bool(const FAssetData&)>());
		if (!WaitForFailureStateCounts(*this, TEXT("Unsetting the retry scope counts every retryable failure again"), 2, 2, 1))
		{
			return false;
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateClearFailedStateTest,
		"System.SemanticSearch.FailureState.ClearFailedState",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateClearFailedStateTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Plane, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("All failures are recorded"), 2, 2, 2))
		{
			return false;
		}

		Index.ClearFailedState(Shapes.CubeID);
		Index.ClearFailedState(Shapes.ConeID);
		Index.ClearFailedState(Shapes.CylinderID);
		if (!WaitForFailureStateCounts(*this, TEXT("Clearing removes a retryable and a permanent failure, and ignores an asset that never failed"), 1, 1, 1))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("Cleared assets are no longer reported as failed"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>{Shapes.SphereID, Shapes.PlaneID});
		TestFailureStateIDs(*this, TEXT("Cleared assets are no longer reported as retryable"),
			QueryFailureStateIDs(EFailureStateQuery::RetryableOnly, Shapes.GetAllIDs()), TSet<int64>{Shapes.SphereID});

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("A cleared asset can fail again"), 2, 2, 1))
		{
			return false;
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStatePurgeByValidSetTest,
		"System.SemanticSearch.FailureState.PurgeByValidSet",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStatePurgeByValidSetTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Cylinder, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("All failures are recorded"), 1, 1, 3))
		{
			return false;
		}

		// The retryable Sphere is left out of the valid set on purpose: the purge only concerns permanent failures.
		Index.PurgePreProcessorFailedNotIn(TSet<int64>{Shapes.CubeID, Shapes.PlaneID});
		if (!WaitForFailureStateCounts(*this, TEXT("Permanent failures outside the valid set are purged and retryable ones are kept"), 1, 1, 1))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("Only the permanent failure in the valid set and the retryable failure remain"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>{Shapes.CubeID, Shapes.SphereID});

		Index.PurgePreProcessorFailedNotIn(TSet<int64>());
		if (!WaitForFailureStateCounts(*this, TEXT("An empty valid set purges every permanent failure"), 1, 1, 0))
		{
			return false;
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStatePurgeByPredicateTest,
		"System.SemanticSearch.FailureState.PurgeByPredicate",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStatePurgeByPredicateTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Cylinder, EAssetIndexFailureReason::PreProcessor);
		MarkFailureStateAsset(Shapes.Sphere, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("All failures are recorded"), 1, 1, 3))
		{
			return false;
		}

		// The retryable Sphere is rejected too on purpose: the purge only concerns permanent failures.
		Index.PurgePreProcessorFailedNotIn(TUniqueFunction<bool(int64)>(
			[InvalidID = Shapes.ConeID, RetryableID = Shapes.SphereID](int64 ID)
			{
				return ID != InvalidID && ID != RetryableID;
			}));
		if (!WaitForFailureStateCounts(*this, TEXT("Permanent failures the predicate rejects are purged and retryable ones are kept"), 1, 1, 2))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("Only the accepted permanent failures and the retryable failure remain"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>{Shapes.CubeID, Shapes.CylinderID, Shapes.SphereID});

		Index.PurgePreProcessorFailedNotIn(TUniqueFunction<bool(int64)>([](int64)
		{
			return true;
		}));
		// Queued after the purge, so reaching its counts means the purge ran.
		MarkFailureStateAsset(Shapes.Plane, EAssetIndexFailureReason::Provider);
		if (!WaitForFailureStateCounts(*this, TEXT("A predicate that accepts every ID purges nothing"), 2, 2, 2))
		{
			return false;
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFailureStateResetBM25AndFailedStateTest,
		"System.SemanticSearch.FailureState.ResetBM25AndFailedState",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FFailureStateResetBM25AndFailedStateTest::RunTest(const FString& Parameters)
	{
		const FFailureStateShapes Shapes;
		if (!TestTrue(TEXT("The fixture assets are registered"), Shapes.IsValid()))
		{
			return false;
		}
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();

#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		// The cooked editor's visibility rules can keep /Engine assets nonresident, so their text never reaches BM25.
		AddInfo(TEXT("Skipping the BM25 part in the cooked editor, where the fixture asset may not be resident."));
#else
		Fixture.Add(Shapes.Sphere, {1.0f, 0.0f}, TEXT("failure state sphere"));
		const bool bTextReady = PumpGameThreadUntil([]()
		{
			const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
			return Stats.VectorCount == 1 && Stats.BM25Count == 1;
		});
		if (!TestTrue(TEXT("The added asset has a resident vector and text"), bTextReady))
		{
			return false;
		}
#endif

		MarkFailureStateAsset(Shapes.Cube, EAssetIndexFailureReason::Provider);
		MarkFailureStateAsset(Shapes.Cone, EAssetIndexFailureReason::PreProcessor);
		if (!WaitForFailureStateCounts(*this, TEXT("Both failures are recorded"), 1, 1, 1))
		{
			return false;
		}

		Index.ResetBM25AndFailedState();
		if (!WaitForFailureStateCounts(*this, TEXT("Resetting clears retryable and permanent failures"), 0, 0, 0))
		{
			return false;
		}
		TestFailureStateIDs(*this, TEXT("No asset is reported as failed after the reset"),
			QueryFailureStateIDs(EFailureStateQuery::AnyFailure, Shapes.GetAllIDs()), TSet<int64>());
#if !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestEqual(TEXT("Resetting clears the BM25 text index"), Stats.BM25Count, 0);
		TestEqual(TEXT("Resetting keeps the vector index"), Stats.VectorCount, 1);
#endif
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
