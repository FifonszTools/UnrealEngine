// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"

namespace UE::SemanticSearch::Private::Tests
{
	/**
	 * Index fixture shared by the hybrid search tests. Query vector (1, 0) ranks the shapes by vector distance as
	 * Cube, Cone, Cylinder, Plane, Sphere. For the text query "green chair", Cone (both terms, twice each, short) and
	 * Sphere (both terms once, long caption) match both terms, Cylinder matches only "green", Plane only "chair" and
	 * Cube neither.
	 */
	struct FHybridRankShapes
	{
		int64 Cube = 0;
		int64 Cone = 0;
		int64 Cylinder = 0;
		int64 Plane = 0;
		int64 Sphere = 0;
	};

	enum class EHybridRankSetUp : uint8
	{
		Ready,
		Skipped,
		Failed
	};

	/** What a fused result should hold for an asset, built from the single-source rankings. */
	struct FHybridRankExpectedHit
	{
		float RRFScore = 0.0f;
		float VectorDistance = -1.0f;
		float BM25Score = -1.0f;
	};

	static constexpr float HybridRankTolerance = 1.0e-6f;
	static constexpr int32 HybridRankAssetCount = 5;

	static TArray<float> HybridRankQueryVector()
	{
		return {1.0f, 0.0f};
	}

	/** Pins the ranking settings for the scope so user config does not change the expected ranks. */
	class FHybridRankSettingsScope : public FNoncopyable
	{
	public:
		explicit FHybridRankSettingsScope(int32 InRRFConstant = 60, int32 InRRFOversample = 3, int32 InMinShouldMatchPercent = 75)
			: Settings(*GetMutableDefault<USemanticSearchSettings>())
			, RRFConstantGuard(Settings.RRFConstant, InRRFConstant)
			, RRFOversampleGuard(Settings.RRFOversample, InRRFOversample)
			, MinShouldMatchGuard(Settings.BM25MinShouldMatchPercent, InMinShouldMatchPercent)
		{
		}

	private:
		USemanticSearchSettings& Settings;
		TGuardValue<int32> RRFConstantGuard;
		TGuardValue<int32> RRFOversampleGuard;
		TGuardValue<int32> MinShouldMatchGuard;
	};

	/** Adds the five BasicShapes to the fixture and waits until both indices hold them. */
	static EHybridRankSetUp HybridRankSetUp(FAutomationTestBase& Test, const FScopedSemanticSearchIndexFixture& Fixture, FHybridRankShapes& OutShapes)
	{
		if (!Fixture.IsReady())
		{
			return EHybridRankSetUp::Failed;
		}

		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
		const FAssetData Cylinder = GetBasicShapeAsset(TEXT("Cylinder"));
		const FAssetData Plane = GetBasicShapeAsset(TEXT("Plane"));
		const FAssetData Sphere = GetBasicShapeAsset(TEXT("Sphere"));
		const FAssetData* const Assets[] = {&Cube, &Cone, &Cylinder, &Plane, &Sphere};
		for (const FAssetData* Asset : Assets)
		{
			if (!Test.TestTrue(TEXT("The BasicShapes fixture assets are registered"), Asset->IsValid()))
			{
				return EHybridRankSetUp::Failed;
			}
		}
		for (const FAssetData* Asset : Assets)
		{
			if (!ISemanticSearchModule::IsAssetVisible(*Asset))
			{
				// The index keeps only visible assets resident, so hidden fixture assets would never become searchable.
				Test.AddInfo(TEXT("Skipped: the editor's visibility rules hide the /Engine/BasicShapes fixture assets."));
				return EHybridRankSetUp::Skipped;
			}
		}

		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("red table"));
		Fixture.Add(Cone, {1.0f, 0.5f}, TEXT("green chair"), {TEXT("green"), TEXT("chair")});
		Fixture.Add(Cylinder, {1.0f, 1.0f}, TEXT("green lamp"));
		Fixture.Add(Plane, {1.0f, 1.5f}, TEXT("wooden chair seat"));
		Fixture.Add(Sphere, {1.0f, 2.0f}, TEXT("green chair in a big dusty old room"));

		if (!Test.TestTrue(TEXT("The fixture assets become resident in the vector index"), Fixture.WaitForVectorCount(HybridRankAssetCount)))
		{
			return EHybridRankSetUp::Failed;
		}
		const bool bTextResident = PumpGameThreadUntil([]()
		{
			return FHybridSearchIndex::Get().GetCachedIndexStats().BM25Count == HybridRankAssetCount;
		});
		if (!Test.TestTrue(TEXT("The fixture assets become resident in the text index"), bTextResident))
		{
			return EHybridRankSetUp::Failed;
		}

		OutShapes.Cube = GetAssetIndexID(Cube);
		OutShapes.Cone = GetAssetIndexID(Cone);
		OutShapes.Cylinder = GetAssetIndexID(Cylinder);
		OutShapes.Plane = GetAssetIndexID(Plane);
		OutShapes.Sphere = GetAssetIndexID(Sphere);
		return EHybridRankSetUp::Ready;
	}

	/** FHybridSearchIndex::SearchAsync through the fixture; empty on timeout, which the fixture reports as an error. */
	static TArray<FHybridSearchResult> HybridRankSearch(
		const FScopedSemanticSearchIndexFixture& Fixture,
		const TCHAR* QueryText,
		TArray<float> QueryEmbedding,
		int32 K,
		TArray<int64> IDFilter = {},
		float DistanceCutoff = TNumericLimits<float>::Max())
	{
		TOptional<TArray<FHybridSearchResult>> Found = Fixture.Search(FString(QueryText), MoveTemp(QueryEmbedding), K, MoveTemp(IDFilter), DistanceCutoff);
		if (Found)
		{
			return MoveTemp(*Found);
		}
		return {};
	}

	static TArray<int64> HybridRankIDs(const TArray<FHybridSearchResult>& Results)
	{
		TArray<int64> IDs;
		IDs.Reserve(Results.Num());
		for (const FHybridSearchResult& Result : Results)
		{
			IDs.Add(Result.ID);
		}
		return IDs;
	}

	static TArray<int64> HybridRankSortedIDs(const TArray<FHybridSearchResult>& Results)
	{
		TArray<int64> IDs = HybridRankIDs(Results);
		IDs.Sort();
		return IDs;
	}

	static TArray<int64> HybridRankSorted(TArray<int64> IDs)
	{
		IDs.Sort();
		return IDs;
	}

	/** Reciprocal rank fusion of the first FetchK entries of each single-source ranking (rank is 1-based). */
	static TMap<int64, FHybridRankExpectedHit> HybridRankFuse(
		const TArray<FHybridSearchResult>& VectorRanked,
		const TArray<FHybridSearchResult>& TextRanked,
		int32 FetchK,
		int32 RRFConstant)
	{
		TMap<int64, FHybridRankExpectedHit> Expected;
		for (int32 Index = 0; Index < VectorRanked.Num() && Index < FetchK; ++Index)
		{
			FHybridRankExpectedHit& Hit = Expected.FindOrAdd(VectorRanked[Index].ID);
			Hit.RRFScore += 1.0f / (RRFConstant + Index + 1);
			Hit.VectorDistance = VectorRanked[Index].VectorDistance;
		}
		for (int32 Index = 0; Index < TextRanked.Num() && Index < FetchK; ++Index)
		{
			FHybridRankExpectedHit& Hit = Expected.FindOrAdd(TextRanked[Index].ID);
			Hit.RRFScore += 1.0f / (RRFConstant + Index + 1);
			Hit.BM25Score = TextRanked[Index].BM25Score;
		}
		return Expected;
	}

	/** Checks a fused result list against HybridRankFuse: scores, per-source fields, order and the K cut. */
	static void HybridRankCheckFused(
		FAutomationTestBase& Test,
		const TCHAR* Context,
		const TArray<FHybridSearchResult>& Results,
		const TMap<int64, FHybridRankExpectedHit>& Expected,
		int32 K)
	{
		Test.TestEqual(FString::Printf(TEXT("%s: the search returns K results, or every candidate when there are fewer"), Context),
			Results.Num(), FMath::Min(K, Expected.Num()));

		TSet<int64> Seen;
		for (int32 Index = 0; Index < Results.Num(); ++Index)
		{
			const FHybridSearchResult& Result = Results[Index];
			bool bAlreadySeen = false;
			Seen.Add(Result.ID, &bAlreadySeen);
			Test.TestFalse(FString::Printf(TEXT("%s: each asset appears once"), Context), bAlreadySeen);

			const FHybridRankExpectedHit* Hit = Expected.Find(Result.ID);
			if (!Test.TestNotNull(FString::Printf(TEXT("%s: every result was found by the vector or the text search"), Context), Hit))
			{
				continue;
			}
			Test.TestEqual(FString::Printf(TEXT("%s: the RRF score is the sum of 1 / (RRFConstant + rank) over the sources that found the asset"), Context),
				Result.RRFScore, Hit->RRFScore, HybridRankTolerance);
			Test.TestEqual(FString::Printf(TEXT("%s: the vector distance is the vector hit's, or -1 when the vector search missed the asset"), Context),
				Result.VectorDistance, Hit->VectorDistance, HybridRankTolerance);
			Test.TestEqual(FString::Printf(TEXT("%s: the BM25 score is the text hit's, or -1 when the text search missed the asset"), Context),
				Result.BM25Score, Hit->BM25Score, HybridRankTolerance);
			if (Index > 0)
			{
				Test.TestTrue(FString::Printf(TEXT("%s: results are sorted by descending RRF score"), Context),
					Results[Index - 1].RRFScore >= Result.RRFScore);
			}
		}

		if (!Results.IsEmpty())
		{
			const float LowestKept = Results.Last().RRFScore;
			for (const TPair<int64, FHybridRankExpectedHit>& Pair : Expected)
			{
				if (!Seen.Contains(Pair.Key))
				{
					Test.TestTrue(FString::Printf(TEXT("%s: a candidate cut by K scores no higher than the last result kept"), Context),
						Pair.Value.RRFScore <= LowestKept + HybridRankTolerance);
				}
			}
		}
	}

	/** Checks a single-source result list: RRF score 1 / (RRFConstant + rank), -1 for the other source, source order. */
	static void HybridRankCheckSingleSource(
		FAutomationTestBase& Test,
		const TCHAR* Context,
		const TArray<FHybridSearchResult>& Results,
		bool bVectorSource,
		int32 RRFConstant)
	{
		for (int32 Index = 0; Index < Results.Num(); ++Index)
		{
			const FHybridSearchResult& Result = Results[Index];
			Test.TestEqual(FString::Printf(TEXT("%s: a single-source result scores 1 / (RRFConstant + rank)"), Context),
				Result.RRFScore, 1.0f / (RRFConstant + Index + 1), HybridRankTolerance);
			if (bVectorSource)
			{
				Test.TestEqual(FString::Printf(TEXT("%s: a vector-only result has BM25 score -1"), Context), Result.BM25Score, -1.0f);
				Test.TestTrue(FString::Printf(TEXT("%s: a vector-only result has a vector distance"), Context), Result.VectorDistance >= 0.0f);
				if (Index > 0)
				{
					Test.TestTrue(FString::Printf(TEXT("%s: vector hits are ranked by ascending distance"), Context),
						Results[Index - 1].VectorDistance < Result.VectorDistance);
				}
			}
			else
			{
				Test.TestEqual(FString::Printf(TEXT("%s: a text-only result has vector distance -1"), Context), Result.VectorDistance, -1.0f);
				Test.TestTrue(FString::Printf(TEXT("%s: a text-only result has a positive BM25 score"), Context), Result.BM25Score > 0.0f);
				if (Index > 0)
				{
					Test.TestTrue(FString::Printf(TEXT("%s: text hits are ranked by descending BM25 score"), Context),
						Results[Index - 1].BM25Score >= Result.BM25Score);
				}
			}
		}
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankSingleSourceTest,
		"System.SemanticSearch.HybridSearch.SingleSourceScores",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankSingleSourceTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		TestTrue(TEXT("Without query text the search ranks every asset by vector distance"),
			HybridRankIDs(Vector) == TArray<int64>{Shapes.Cube, Shapes.Cone, Shapes.Cylinder, Shapes.Plane, Shapes.Sphere});
		HybridRankCheckSingleSource(*this, TEXT("Vector only"), Vector, true, 60);

		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		TestTrue(TEXT("Without a query embedding the search returns the text matches, the denser match first"),
			HybridRankIDs(Text) == TArray<int64>{Shapes.Cone, Shapes.Sphere});
		HybridRankCheckSingleSource(*this, TEXT("Text only"), Text, false, 60);

		const TArray<FHybridSearchResult> Neither = HybridRankSearch(Fixture, TEXT(""), {}, 5);
		TestTrue(TEXT("A search with neither text nor embedding returns nothing"), Neither.IsEmpty());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankFusedTest,
		"System.SemanticSearch.HybridSearch.FusedRanking",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankFusedTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5);
		HybridRankCheckFused(*this, TEXT("Fused"), Fused, HybridRankFuse(Vector, Text, 5 * 3, 60), 5);

		TestTrue(TEXT("Assets found by both sources outrank the top hit of a single source"),
			HybridRankIDs(Fused) == TArray<int64>{Shapes.Cone, Shapes.Sphere, Shapes.Cube, Shapes.Cylinder, Shapes.Plane});
		if (Fused.Num() == HybridRankAssetCount)
		{
			TestEqual(TEXT("The best asset scores 1 / (60 + 1) for its text rank plus 1 / (60 + 2) for its vector rank"),
				Fused[0].RRFScore, 1.0f / 61 + 1.0f / 62, HybridRankTolerance);
			TestTrue(TEXT("An asset found by both sources has a vector distance and a BM25 score"),
				Fused[0].VectorDistance >= 0.0f && Fused[0].BM25Score > 0.0f);
			TestEqual(TEXT("An asset missed by the text search has BM25 score -1"), Fused[2].BM25Score, -1.0f);
			TestTrue(TEXT("An asset missed by the text search keeps its vector distance"), Fused[2].VectorDistance >= 0.0f);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankTruncationTest,
		"System.SemanticSearch.HybridSearch.KTruncation",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankTruncationTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<int64> AllIDs = HybridRankIDs(HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5));
		for (const int32 K : {1, 2, 4})
		{
			const TArray<FHybridSearchResult> Top = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), K);
			TestEqual(FString::Printf(TEXT("K = %d returns exactly K results"), K), Top.Num(), K);
			const TArray<int64> TopIDs = HybridRankIDs(Top);
			TestTrue(FString::Printf(TEXT("K = %d returns the best K of the full ranking, in order"), K),
				AllIDs.Num() >= K && TopIDs == TArray<int64>(AllIDs.GetData(), K));
		}

		const TArray<FHybridSearchResult> VectorTop = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 2);
		TestTrue(TEXT("A vector-only search keeps the K nearest assets"), HybridRankIDs(VectorTop) == TArray<int64>{Shapes.Cube, Shapes.Cone});
		const TArray<FHybridSearchResult> TextTop = HybridRankSearch(Fixture, TEXT("green chair"), {}, 1);
		TestTrue(TEXT("A text-only search keeps the K best text matches"), HybridRankIDs(TextTop) == TArray<int64>{Shapes.Cone});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankOversampleTest,
		"System.SemanticSearch.HybridSearch.Oversampling",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankOversampleTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);

		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		{
			const TGuardValue<int32> OversampleGuard(Settings->RRFOversample, 1);
			const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 2);
			HybridRankCheckFused(*this, TEXT("Oversample 1"), Fused, HybridRankFuse(Vector, Text, 2 * 1, 60), 2);
			TestTrue(TEXT("Without oversampling each source contributes only its top K, so the far double match is not fused"),
				HybridRankIDs(Fused) == TArray<int64>{Shapes.Cone, Shapes.Cube});
		}
		{
			const TGuardValue<int32> OversampleGuard(Settings->RRFOversample, 3);
			const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 2);
			HybridRankCheckFused(*this, TEXT("Oversample 3"), Fused, HybridRankFuse(Vector, Text, 2 * 3, 60), 2);
			TestTrue(TEXT("Oversampling fetches K * RRFOversample candidates per source, so a far double match outranks the nearest asset"),
				HybridRankIDs(Fused) == TArray<int64>{Shapes.Cone, Shapes.Sphere});
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankCutoffTest,
		"System.SemanticSearch.HybridSearch.DistanceCutoff",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankCutoffTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		if (!TestEqual(TEXT("Every asset has a vector hit without a cutoff"), Vector.Num(), HybridRankAssetCount))
		{
			return false;
		}

		// The third-nearest distance as the cutoff: a distance equal to the cutoff is dropped.
		const float Cutoff = Vector[2].VectorDistance;
		const TArray<FHybridSearchResult> VectorCut = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5, {}, Cutoff);
		TestTrue(TEXT("The cutoff drops vector hits whose distance is at or above it"),
			HybridRankIDs(VectorCut) == TArray<int64>{Shapes.Cube, Shapes.Cone});
		HybridRankCheckSingleSource(*this, TEXT("Vector only with cutoff"), VectorCut, true, 60);

		const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5, {}, Cutoff);
		HybridRankCheckFused(*this, TEXT("Fused with cutoff"), Fused, HybridRankFuse(VectorCut, Text, 5 * 3, 60), 5);
		TestTrue(TEXT("The fused results are the vector hits under the cutoff plus the text matches"),
			HybridRankSortedIDs(Fused) == HybridRankSorted({Shapes.Cube, Shapes.Cone, Shapes.Sphere}));
		const FHybridSearchResult* Rescued = Fused.FindByPredicate([&Shapes](const FHybridSearchResult& Result) { return Result.ID == Shapes.Sphere; });
		if (TestNotNull(TEXT("A text match beyond the distance cutoff is still returned"), Rescued))
		{
			TestEqual(TEXT("A text match beyond the distance cutoff has vector distance -1"), Rescued->VectorDistance, -1.0f);
			TestTrue(TEXT("A text match beyond the distance cutoff keeps its BM25 score"), Rescued->BM25Score > 0.0f);
		}

		const TArray<FHybridSearchResult> TextOnly = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5, {}, 0.0f);
		TestTrue(TEXT("A zero cutoff drops every vector hit and leaves the text matches"),
			HybridRankIDs(TextOnly) == TArray<int64>{Shapes.Cone, Shapes.Sphere});
		HybridRankCheckSingleSource(*this, TEXT("Zero cutoff"), TextOnly, false, 60);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankIDFilterTest,
		"System.SemanticSearch.HybridSearch.IDFilter",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankIDFilterTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<int64> Filter = {Shapes.Cone, Shapes.Plane, Shapes.Sphere};
		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5, Filter);
		TestTrue(TEXT("A filtered vector search ranks only the filtered assets"),
			HybridRankIDs(Vector) == TArray<int64>{Shapes.Cone, Shapes.Plane, Shapes.Sphere});
		HybridRankCheckSingleSource(*this, TEXT("Filtered vector only"), Vector, true, 60);

		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green lamp"), {}, 5, Filter);
		TestTrue(TEXT("A filtered text search skips matches outside the filter"), Text.IsEmpty());

		const TArray<FHybridSearchResult> FilteredText = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5, Filter);
		const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5, Filter);
		HybridRankCheckFused(*this, TEXT("Filtered fused"), Fused, HybridRankFuse(Vector, FilteredText, 5 * 3, 60), 5);
		TestTrue(TEXT("A filtered fused search returns only filtered assets, ranked within the filter"),
			HybridRankIDs(Fused) == TArray<int64>{Shapes.Cone, Shapes.Sphere, Shapes.Plane});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankDisabledTest,
		"System.SemanticSearch.HybridSearch.HybridDisabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankDisabledTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		{
			const TGuardValue<bool> HybridGuard(GetMutableDefault<USemanticSearchSettings>()->bEnableHybridSearch, false);
			const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5);
			HybridRankCheckSingleSource(*this, TEXT("Hybrid disabled"), Fused, true, 60);
			TestTrue(TEXT("With hybrid search disabled the query text is ignored and results are the vector ranking"),
				HybridRankIDs(Fused) == HybridRankIDs(Vector) && Fused.Num() == HybridRankAssetCount);

			const TArray<FHybridSearchResult> TextOnly = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
			TestTrue(TEXT("With hybrid search disabled a text-only search returns nothing"), TextOnly.IsEmpty());
		}

		const TArray<FHybridSearchResult> TextAgain = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		TestTrue(TEXT("Re-enabling hybrid search takes effect for the next search"),
			HybridRankIDs(TextAgain) == TArray<int64>{Shapes.Cone, Shapes.Sphere});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankMinShouldMatchTest,
		"System.SemanticSearch.HybridSearch.MinShouldMatch",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankMinShouldMatchTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		const TArray<FHybridSearchResult> Strict = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		TestTrue(TEXT("At 75% a two-term query needs both terms, so single-term matches like 'green' are not returned"),
			HybridRankSortedIDs(Strict) == HybridRankSorted({Shapes.Cone, Shapes.Sphere}));

		const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5);
		const FHybridSearchResult* GreenOnly = Fused.FindByPredicate([&Shapes](const FHybridSearchResult& Result) { return Result.ID == Shapes.Cylinder; });
		if (TestNotNull(TEXT("An asset matching one of two terms is still found by the vector search"), GreenOnly))
		{
			TestEqual(TEXT("At 75% an asset matching one of two terms has no BM25 score in fused results"), GreenOnly->BM25Score, -1.0f);
		}

		{
			const TGuardValue<int32> MinShouldMatchGuard(Settings->BM25MinShouldMatchPercent, 0);
			const TArray<FHybridSearchResult> Any = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
			TestTrue(TEXT("At 0% any single term match is returned"),
				HybridRankSortedIDs(Any) == HybridRankSorted({Shapes.Cone, Shapes.Cylinder, Shapes.Plane, Shapes.Sphere}));
		}
		{
			const TGuardValue<int32> MinShouldMatchGuard(Settings->BM25MinShouldMatchPercent, 100);
			const TArray<FHybridSearchResult> All = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
			TestTrue(TEXT("At 100% every term must match"),
				HybridRankSortedIDs(All) == HybridRankSorted({Shapes.Cone, Shapes.Sphere}));
		}
		{
			const TGuardValue<int32> MinShouldMatchGuard(Settings->BM25MinShouldMatchPercent, 50);
			const TArray<FHybridSearchResult> Half = HybridRankSearch(Fixture, TEXT("green chair seat"), {}, 5);
			TestTrue(TEXT("The required term count is rounded up, so 50% of three terms needs two"),
				HybridRankSortedIDs(Half) == HybridRankSorted({Shapes.Cone, Shapes.Plane, Shapes.Sphere}));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankConstantTest,
		"System.SemanticSearch.HybridSearch.RRFConstant",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankConstantTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope(10);
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		HybridRankCheckSingleSource(*this, TEXT("Vector only, RRFConstant 10"), Vector, true, 10);
		const TArray<FHybridSearchResult> Text = HybridRankSearch(Fixture, TEXT("green chair"), {}, 5);
		HybridRankCheckSingleSource(*this, TEXT("Text only, RRFConstant 10"), Text, false, 10);

		const TArray<FHybridSearchResult> Fused = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), 5);
		HybridRankCheckFused(*this, TEXT("Fused, RRFConstant 10"), Fused, HybridRankFuse(Vector, Text, 5 * 3, 10), 5);
		if (TestEqual(TEXT("Every asset is returned with RRFConstant 10"), Fused.Num(), HybridRankAssetCount))
		{
			TestEqual(TEXT("With RRFConstant 10 the best asset scores 1 / (10 + 1) + 1 / (10 + 2)"),
				Fused[0].RRFScore, 1.0f / 11 + 1.0f / 12, HybridRankTolerance);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchHybridRankModuleSearchTest,
		"System.SemanticSearch.HybridSearch.ModuleSearchAsync",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchHybridRankModuleSearchTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		const FHybridRankSettingsScope SettingsScope;
		FHybridRankShapes Shapes;
		const EHybridRankSetUp SetUp = HybridRankSetUp(*this, Fixture, Shapes);
		if (SetUp != EHybridRankSetUp::Ready)
		{
			return SetUp == EHybridRankSetUp::Skipped;
		}

		const TArray<FHybridSearchResult> Vector = HybridRankSearch(Fixture, TEXT(""), HybridRankQueryVector(), 5);
		if (!TestEqual(TEXT("Every asset has a vector hit without a cutoff"), Vector.Num(), HybridRankAssetCount))
		{
			return false;
		}

		struct FModuleSearchCase
		{
			const TCHAR* Name;
			int32 K;
			TArray<int64> IDFilter;
			float DistanceCutoff;
		};
		const FModuleSearchCase Cases[] = {
			{TEXT("Unrestricted"), 5, {}, TNumericLimits<float>::Max()},
			// Plane's distance as the cutoff leaves Cone as the only vector hit inside the filter; Sphere comes from the text.
			{TEXT("Filtered with cutoff"), 2, {Shapes.Cone, Shapes.Plane, Shapes.Sphere}, Vector[3].VectorDistance},
		};

		for (const FModuleSearchCase& Case : Cases)
		{
			const TSharedRef<TOptional<TArray<FHybridSearchResult>>> ModuleResults = MakeShared<TOptional<TArray<FHybridSearchResult>>>();
			const TSharedRef<bool> bOnGameThread = MakeShared<bool>(false);
			const FString QueryText(TEXT("green chair"));
			const TArray<float> QueryEmbedding = HybridRankQueryVector();
			ISemanticSearchModule::Get().SearchAsync(QueryText, QueryEmbedding, Case.K, Case.IDFilter, Case.DistanceCutoff,
				[ModuleResults, bOnGameThread](TArray<FHybridSearchResult>&& Found)
				{
					*bOnGameThread = IsInGameThread();
					ModuleResults->Emplace(MoveTemp(Found));
				});
			if (!TestTrue(FString::Printf(TEXT("%s: the module search completes"), Case.Name),
				PumpGameThreadUntil([ModuleResults]() { return ModuleResults->IsSet(); })))
			{
				continue;
			}
			TestTrue(FString::Printf(TEXT("%s: the module search calls back on the game thread"), Case.Name), *bOnGameThread);

			const TArray<FHybridSearchResult> Direct = HybridRankSearch(Fixture, TEXT("green chair"), HybridRankQueryVector(), Case.K, Case.IDFilter, Case.DistanceCutoff);
			const TArray<FHybridSearchResult>& ViaModule = ModuleResults->GetValue();
			TestTrue(FString::Printf(TEXT("%s: the module search returns results"), Case.Name), !ViaModule.IsEmpty());
			if (TestEqual(FString::Printf(TEXT("%s: the module search returns as many results as the index search"), Case.Name), ViaModule.Num(), Direct.Num()))
			{
				for (int32 Index = 0; Index < ViaModule.Num(); ++Index)
				{
					TestTrue(FString::Printf(TEXT("%s: the module search returns the index search's results in the same order"), Case.Name),
						ViaModule[Index].ID == Direct[Index].ID);
					TestEqual(FString::Printf(TEXT("%s: the module search returns the same RRF scores"), Case.Name),
						ViaModule[Index].RRFScore, Direct[Index].RRFScore, HybridRankTolerance);
					TestEqual(FString::Printf(TEXT("%s: the module search returns the same vector distances"), Case.Name),
						ViaModule[Index].VectorDistance, Direct[Index].VectorDistance, HybridRankTolerance);
					TestEqual(FString::Printf(TEXT("%s: the module search returns the same BM25 scores"), Case.Name),
						ViaModule[Index].BM25Score, Direct[Index].BM25Score, HybridRankTolerance);
				}
			}
		}

		const TSharedRef<TOptional<TArray<FHybridSearchResult>>> Filtered = MakeShared<TOptional<TArray<FHybridSearchResult>>>();
		const FString FilteredQueryText(TEXT("green chair"));
		const TArray<float> FilteredQueryEmbedding = HybridRankQueryVector();
		const TArray<int64> FilteredIDs = {Shapes.Cone, Shapes.Plane, Shapes.Sphere};
		ISemanticSearchModule::Get().SearchAsync(FilteredQueryText, FilteredQueryEmbedding, 2, FilteredIDs, Vector[3].VectorDistance,
			[Filtered](TArray<FHybridSearchResult>&& Found)
			{
				Filtered->Emplace(MoveTemp(Found));
			});
		if (TestTrue(TEXT("The filtered module search completes"), PumpGameThreadUntil([Filtered]() { return Filtered->IsSet(); })))
		{
			TestTrue(TEXT("The module forwards K, the ID filter and the distance cutoff"),
				HybridRankIDs(Filtered->GetValue()) == TArray<int64>{Shapes.Cone, Shapes.Sphere});
		}
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
