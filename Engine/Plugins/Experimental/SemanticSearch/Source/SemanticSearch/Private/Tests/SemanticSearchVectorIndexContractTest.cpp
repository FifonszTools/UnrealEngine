// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Interfaces/IQuantizedVectorIndex.h"
#include "Interfaces/IVectorIndex.h"
#include "IO/IoHash.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "VectorIndex/FlatVectorIndex.h"
#include "VectorIndex/PQVectorIndex.h"
#include "VectorIndex/VectorIndexFactory.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{

// The shared data set lives in 4 dimensions as (A, 0, B, 0). The test PQ codebook has 2 subquantizers of 2 dimensions,
// 4 bits each, whose centroid C is (C, 0), so every data set vector encodes without loss and PQ distances are exact.
constexpr int32 VectorIndexContractDimension = 4;
constexpr int32 VectorIndexContractSubvectorSize = 2;
constexpr int32 VectorIndexContractNumSubquantizers = VectorIndexContractDimension / VectorIndexContractSubvectorSize;
constexpr int32 VectorIndexContractNBits = 4;
constexpr float VectorIndexContractTolerance = 1e-4f;

static TArray<float> VectorIndexContractMakeVector(float A, float B)
{
	return TArray<float>({A, 0.0f, B, 0.0f});
}

/** The query used by every search. Squared L2 distances to the data set: 14 -> 0, 13 -> 2, 12 -> 10, 11 -> 13, 10 -> 18. */
static TArray<float> VectorIndexContractQuery()
{
	return VectorIndexContractMakeVector(3.0f, 3.0f);
}

/** The data set vector stored under ID, or an empty array for an ID outside the data set. */
static TArray<float> VectorIndexContractDatasetVector(int64 ID)
{
	switch (ID)
	{
	case 10:
		return VectorIndexContractMakeVector(0.0f, 0.0f);
	case 11:
		return VectorIndexContractMakeVector(1.0f, 0.0f);
	case 12:
		return VectorIndexContractMakeVector(2.0f, 0.0f);
	case 13:
		return VectorIndexContractMakeVector(2.0f, 2.0f);
	case 14:
		return VectorIndexContractMakeVector(3.0f, 3.0f);
	default:
		return TArray<float>();
	}
}

/** Adds the data set in one batch, out of distance order. */
static void VectorIndexContractAddDataset(IVectorIndex& Index)
{
	const int64 IDs[] = {12, 10, 14, 11, 13};
	TArray<float> Vectors;
	for (const int64 ID : IDs)
	{
		Vectors.Append(VectorIndexContractDatasetVector(ID));
	}
	Index.Add(MakeArrayView(IDs), Vectors);
}

/** A payload in the FAISS write_ProductQuantizer layout (d, M, nbits, centroid count, centroids) that DeserializeCodebook accepts. */
static TArray<uint8> VectorIndexContractMakeCodebook(float Scale)
{
	const int64 NumCentroids = int64(1) << VectorIndexContractNBits;
	const uint64 Header[4] = {
		static_cast<uint64>(VectorIndexContractDimension),
		static_cast<uint64>(VectorIndexContractNumSubquantizers),
		static_cast<uint64>(VectorIndexContractNBits),
		static_cast<uint64>(VectorIndexContractDimension * NumCentroids)};
	TArray<float> Centroids;
	Centroids.SetNumZeroed(static_cast<int32>(VectorIndexContractDimension * NumCentroids));
	for (int32 Subquantizer = 0; Subquantizer < VectorIndexContractNumSubquantizers; ++Subquantizer)
	{
		for (int64 Code = 0; Code < NumCentroids; ++Code)
		{
			const int64 FirstComponent = (Subquantizer * NumCentroids + Code) * VectorIndexContractSubvectorSize;
			Centroids[static_cast<int32>(FirstComponent)] = Scale * static_cast<float>(Code);
		}
	}

	TArray<uint8> Data;
	Data.Append(reinterpret_cast<const uint8*>(Header), static_cast<int32>(sizeof(Header)));
	Data.Append(reinterpret_cast<const uint8*>(Centroids.GetData()), Centroids.Num() * static_cast<int32>(sizeof(float)));
	return Data;
}

/** A trained, empty PQ index built by the factory from the test codebook, or null if the factory rejects it. */
static TSharedPtr<IVectorIndex> VectorIndexContractMakePQIndex(float Scale = 1.0f)
{
	return UE::SemanticSearch::DeserializeCodebook(ESemanticSearchIndexType::PQ, VectorIndexContractMakeCodebook(Scale), VectorIndexContractDimension);
}

static bool VectorIndexContractNearlyEqual(TConstArrayView<float> Actual, TConstArrayView<float> Expected, float Tolerance)
{
	if (Actual.Num() != Expected.Num())
	{
		return false;
	}
	for (int32 Component = 0; Component < Actual.Num(); ++Component)
	{
		if (FMath::Abs(Actual[Component] - Expected[Component]) > Tolerance)
		{
			return false;
		}
	}
	return true;
}

/** Written by the continuation, which can run on any thread. Owns the scratch buffer so it outlives a deferred search. */
struct FVectorIndexContractSearchState
{
	TArray<uint32> Scratch;
	TArray<FSearchResult> Results;
	std::atomic<int32> ContinuationCount{0};
};

struct FVectorIndexContractSearchOutcome
{
	TArray<FSearchResult> Results;
	int32 ContinuationCount = 0;
	bool bReadEventCompleted = false;
};

/**
 * Runs IVectorIndex::Search with an index read event created here, then waits for the continuation and the event.
 * The continuation keeps the index alive in case a deferred search outlives a failed wait.
 */
static FVectorIndexContractSearchOutcome VectorIndexContractSearch(
	const TSharedRef<IVectorIndex>& Index,
	TConstArrayView<float> Query,
	int32 K,
	TArray<int64> IDFilter = {},
	float DistanceCutoff = TNumericLimits<float>::Max(),
	bool bWithReadEvent = true)
{
	const FGraphEventRef ReadEvent = bWithReadEvent ? FGraphEvent::CreateGraphEvent() : FGraphEventRef();
	const TSharedRef<FVectorIndexContractSearchState, ESPMode::ThreadSafe> State = MakeShared<FVectorIndexContractSearchState, ESPMode::ThreadSafe>();
	const TSharedRef<IVectorIndex> IndexKeepAlive = Index;
	Index->Search(Query, K, MakeShared<const TArray<int64>>(MoveTemp(IDFilter)), DistanceCutoff, State->Scratch, ReadEvent,
		[State, IndexKeepAlive](TArray<FSearchResult>&& Results)
		{
			State->Results = MoveTemp(Results);
			State->ContinuationCount.fetch_add(1);
		});

	FVectorIndexContractSearchOutcome Outcome;
	const bool bContinuationRan = PumpGameThreadUntil([State]()
	{
		return State->ContinuationCount.load() > 0;
	});
	if (bWithReadEvent)
	{
		Outcome.bReadEventCompleted = PumpGameThreadUntil([ReadEvent]()
		{
			return ReadEvent->IsComplete();
		});
	}
	else
	{
		Outcome.bReadEventCompleted = true;
	}
	Outcome.ContinuationCount = State->ContinuationCount.load();
	if (bContinuationRan)
	{
		Outcome.Results = State->Results;
	}
	return Outcome;
}

struct FVectorIndexContractExpectedResult
{
	int64 ID = -1;
	float Distance = 0.0f;
};

/** Checks the continuation ran once, the read event completed, and the results are Expected in order. */
static void VectorIndexContractTestResults(
	FAutomationTestBase& Test,
	const FString& What,
	const FVectorIndexContractSearchOutcome& Outcome,
	const TArray<FVectorIndexContractExpectedResult>& Expected)
{
	Test.TestEqual(*FString::Printf(TEXT("%s: the continuation runs exactly once"), *What), Outcome.ContinuationCount, 1);
	Test.TestTrue(*FString::Printf(TEXT("%s: the index read complete event is completed"), *What), Outcome.bReadEventCompleted);
	Test.TestEqual(*FString::Printf(TEXT("%s: returns the expected number of results"), *What), Outcome.Results.Num(), Expected.Num());

	const int32 NumCompared = FMath::Min(Outcome.Results.Num(), Expected.Num());
	for (int32 ResultIndex = 0; ResultIndex < NumCompared; ++ResultIndex)
	{
		const FSearchResult& Result = Outcome.Results[ResultIndex];
		Test.TestEqual(*FString::Printf(TEXT("%s: result %d has the expected ID"), *What, ResultIndex), Result.ID, Expected[ResultIndex].ID);
		Test.TestTrue(*FString::Printf(TEXT("%s: result %d has squared L2 distance %f (got %f)"), *What, ResultIndex, Expected[ResultIndex].Distance, Result.Distance),
			FMath::Abs(Result.Distance - Expected[ResultIndex].Distance) <= VectorIndexContractTolerance);
	}
	for (int32 ResultIndex = 1; ResultIndex < Outcome.Results.Num(); ++ResultIndex)
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: results are sorted by ascending distance"), *What),
			Outcome.Results[ResultIndex - 1].Distance <= Outcome.Results[ResultIndex].Distance);
	}
}

/** The IVectorIndex::Search contract on an empty index that supports Add with the data set. */
static void VectorIndexContractTestSearch(FAutomationTestBase& Test, const TCHAR* IndexName, const TSharedRef<IVectorIndex>& Index)
{
	VectorIndexContractAddDataset(*Index);
	const TArray<float> Query = VectorIndexContractQuery();
	const FString Name(IndexName);

	VectorIndexContractTestResults(Test, Name + TEXT(" search with K equal to the count"), VectorIndexContractSearch(Index, Query, 5),
		{{14, 0.0f}, {13, 2.0f}, {12, 10.0f}, {11, 13.0f}, {10, 18.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with K below the count keeps the K nearest"), VectorIndexContractSearch(Index, Query, 2),
		{{14, 0.0f}, {13, 2.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with K above the count returns every vector"), VectorIndexContractSearch(Index, Query, 100),
		{{14, 0.0f}, {13, 2.0f}, {12, 10.0f}, {11, 13.0f}, {10, 18.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with an ID filter returns only filtered IDs that are indexed"),
		VectorIndexContractSearch(Index, Query, 5, {10, 13, 999}),
		{{13, 2.0f}, {10, 18.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with an ID filter truncates to K"),
		VectorIndexContractSearch(Index, Query, 1, {10, 13, 999}),
		{{13, 2.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with a filter of unknown IDs returns nothing"),
		VectorIndexContractSearch(Index, Query, 5, {998, 999}),
		{});
	VectorIndexContractTestResults(Test, Name + TEXT(" search drops results at or above the distance cutoff"),
		VectorIndexContractSearch(Index, Query, 5, {}, 10.0f),
		{{14, 0.0f}, {13, 2.0f}});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with a zero cutoff drops even an exact match"),
		VectorIndexContractSearch(Index, Query, 5, {}, 0.0f),
		{});
	VectorIndexContractTestResults(Test, Name + TEXT(" search with K of zero returns nothing"), VectorIndexContractSearch(Index, Query, 0),
		{});
	VectorIndexContractTestResults(Test, Name + TEXT(" search without a read event still completes"),
		VectorIndexContractSearch(Index, Query, 2, {}, TNumericLimits<float>::Max(), false),
		{{14, 0.0f}, {13, 2.0f}});
}

/** Count, dimension, lookup, removal, re-keying, memory estimate and shrinking on an empty index. */
static void VectorIndexContractTestMembership(FAutomationTestBase& Test, const TCHAR* IndexName, const TSharedRef<IVectorIndex>& Index)
{
	const FString Name(IndexName);
	Test.TestEqual(*(Name + TEXT(": an empty index has no vectors")), Index->GetCount(), int64(0));
	Test.TestEqual(*(Name + TEXT(": the index reports its dimension")), Index->GetDimension(), VectorIndexContractDimension);

	VectorIndexContractAddDataset(*Index);
	Test.TestEqual(*(Name + TEXT(": the count matches the added vectors")), Index->GetCount(), int64(5));
	for (const int64 ID : {10, 11, 12, 13, 14})
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: contains added ID %lld"), *Name, ID), Index->Contains(ID));
	}
	Test.TestFalse(*(Name + TEXT(": does not contain an ID that was never added")), Index->Contains(999));

	TArray<float> Embedding;
	Test.TestTrue(*(Name + TEXT(": returns the embedding of an added ID")),
		Index->TryGetEmbedding(12, Embedding) && VectorIndexContractNearlyEqual(Embedding, VectorIndexContractDatasetVector(12), VectorIndexContractTolerance));
	Test.TestFalse(*(Name + TEXT(": returns no embedding for an unknown ID")), Index->TryGetEmbedding(999, Embedding));
	const int64 MemoryWithData = Index->EstimateMemoryBytes();
	Test.TestTrue(*(Name + TEXT(": estimates a positive memory use with data")), MemoryWithData > 0);

	IVectorIndex& Interface = *Index;
	const int64 RemovedID = 11;
	Test.TestTrue(*(Name + TEXT(": removing an indexed ID returns true")), Interface.Remove(RemovedID));
	Test.TestFalse(*(Name + TEXT(": removing the same ID again returns false")), Interface.Remove(RemovedID));
	Test.TestEqual(*(Name + TEXT(": removal lowers the count by one")), Index->GetCount(), int64(4));
	Test.TestFalse(*(Name + TEXT(": a removed ID is no longer contained")), Index->Contains(RemovedID));
	Test.TestFalse(*(Name + TEXT(": a removed ID has no embedding")), Index->TryGetEmbedding(RemovedID, Embedding));

	Test.TestTrue(*(Name + TEXT(": updating an indexed ID returns true")), Index->Update(12, 112));
	Test.TestFalse(*(Name + TEXT(": the old ID is gone after update")), Index->Contains(12));
	Test.TestTrue(*(Name + TEXT(": the new ID is contained after update")), Index->Contains(112));
	Test.TestTrue(*(Name + TEXT(": the new ID keeps the old embedding")),
		Index->TryGetEmbedding(112, Embedding) && VectorIndexContractNearlyEqual(Embedding, VectorIndexContractDatasetVector(12), VectorIndexContractTolerance));
	Test.TestFalse(*(Name + TEXT(": updating an unknown ID returns false")), Index->Update(999, 1000));
	Test.TestFalse(*(Name + TEXT(": a failed update adds nothing")), Index->Contains(1000));
	Test.TestEqual(*(Name + TEXT(": update keeps the count")), Index->GetCount(), int64(4));

	const TArray<FVectorIndexContractExpectedResult> Expected = {{14, 0.0f}, {13, 2.0f}, {112, 10.0f}, {10, 18.0f}};
	VectorIndexContractTestResults(Test, Name + TEXT(" search after remove and update"), VectorIndexContractSearch(Index, VectorIndexContractQuery(), 10), Expected);

	const int64 MemoryBeforeShrink = Index->EstimateMemoryBytes();
	Index->Shrink();
	const int64 MemoryAfterShrink = Index->EstimateMemoryBytes();
	Test.TestTrue(*(Name + TEXT(": shrink keeps a positive memory estimate")), MemoryAfterShrink > 0);
	Test.TestTrue(*(Name + TEXT(": shrink does not grow the memory estimate")), MemoryAfterShrink <= MemoryBeforeShrink);
	Test.TestEqual(*(Name + TEXT(": shrink keeps the count")), Index->GetCount(), int64(4));
	Test.TestTrue(*(Name + TEXT(": shrink keeps the embeddings")),
		Index->TryGetEmbedding(13, Embedding) && VectorIndexContractNearlyEqual(Embedding, VectorIndexContractDatasetVector(13), VectorIndexContractTolerance));
	VectorIndexContractTestResults(Test, Name + TEXT(" search after shrink"), VectorIndexContractSearch(Index, VectorIndexContractQuery(), 10), Expected);
}

/** An empty index searches to an empty result while still completing the event and the continuation. */
static void VectorIndexContractTestEmptySearch(FAutomationTestBase& Test, const TCHAR* IndexName, const TSharedRef<IVectorIndex>& Index)
{
	const FString Name(IndexName);
	VectorIndexContractTestResults(Test, Name + TEXT(" search of an empty index"), VectorIndexContractSearch(Index, VectorIndexContractQuery(), 5), {});
	VectorIndexContractTestResults(Test, Name + TEXT(" filtered search of an empty index"), VectorIndexContractSearch(Index, VectorIndexContractQuery(), 5, {10}), {});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractFlatSearchTest,
	"System.SemanticSearch.VectorIndex.Contract.FlatSearch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractFlatSearchTest::RunTest(const FString& Parameters)
{
	VectorIndexContractTestSearch(*this, TEXT("Flat"), MakeShared<FFlatVectorIndex>(VectorIndexContractDimension));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractPQSearchTest,
	"System.SemanticSearch.VectorIndex.Contract.PQSearch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractPQSearchTest::RunTest(const FString& Parameters)
{
	// PQ searches run on a worker by default and inline when the profiling CVar forces sequential workers; both must
	// honor the continuation and read event contract.
	for (const TCHAR* ForceSequential : {TEXT("0"), TEXT("1")})
	{
		FScopedConsoleVariable SequentialWorker(TEXT("SemanticSearch.ForceSequentialSemanticSearchIndexWorker"), ForceSequential);
		if (!TestTrue(TEXT("The sequential index worker CVar is registered"), SequentialWorker.IsValid()))
		{
			return false;
		}
		const TSharedPtr<IVectorIndex> Index = VectorIndexContractMakePQIndex();
		if (!TestTrue(TEXT("The factory loads the test PQ codebook"), Index.IsValid()))
		{
			return false;
		}
		VectorIndexContractTestSearch(*this, *FString::Printf(TEXT("PQ (sequential worker %s)"), ForceSequential), Index.ToSharedRef());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractEmptySearchTest,
	"System.SemanticSearch.VectorIndex.Contract.EmptySearch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractEmptySearchTest::RunTest(const FString& Parameters)
{
	VectorIndexContractTestEmptySearch(*this, TEXT("Flat"), MakeShared<FFlatVectorIndex>(VectorIndexContractDimension));
	const TSharedPtr<IVectorIndex> PQIndex = VectorIndexContractMakePQIndex();
	if (TestTrue(TEXT("The factory loads the test PQ codebook"), PQIndex.IsValid()))
	{
		VectorIndexContractTestEmptySearch(*this, TEXT("PQ"), PQIndex.ToSharedRef());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractFlatMembershipTest,
	"System.SemanticSearch.VectorIndex.Contract.FlatMembership", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractFlatMembershipTest::RunTest(const FString& Parameters)
{
	VectorIndexContractTestMembership(*this, TEXT("Flat"), MakeShared<FFlatVectorIndex>(VectorIndexContractDimension));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractPQMembershipTest,
	"System.SemanticSearch.VectorIndex.Contract.PQMembership", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractPQMembershipTest::RunTest(const FString& Parameters)
{
	const TSharedPtr<IVectorIndex> Index = VectorIndexContractMakePQIndex();
	if (!TestTrue(TEXT("The factory loads the test PQ codebook"), Index.IsValid()))
	{
		return false;
	}
	VectorIndexContractTestMembership(*this, TEXT("PQ"), Index.ToSharedRef());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractQuantizationSupportTest,
	"System.SemanticSearch.VectorIndex.Contract.QuantizationSupport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractQuantizationSupportTest::RunTest(const FString& Parameters)
{
	const FFlatVectorIndex Flat(VectorIndexContractDimension);
	TestFalse(TEXT("A flat index does not support quantization"), Flat.SupportsQuantization());
	TestTrue(TEXT("A flat index needs no training"), Flat.IsTrained());

	const FPQVectorIndex PQ(VectorIndexContractDimension, VectorIndexContractSubvectorSize, VectorIndexContractNBits);
	const IVectorIndex& PQInterface = PQ;
	TestTrue(TEXT("A PQ index supports quantization"), PQInterface.SupportsQuantization());
	TestFalse(TEXT("A new PQ index is not trained"), PQ.IsTrained());
	TestEqual(TEXT("A new PQ index has no vectors"), PQ.GetCount(), int64(0));
	TestEqual(TEXT("A PQ index reports its dimension"), PQ.GetDimension(), VectorIndexContractDimension);
	TestEqual(TEXT("A PQ index packs one code per subquantizer into whole bytes"), static_cast<const IQuantizedVectorIndex&>(PQInterface).GetCodeSize(),
		(VectorIndexContractNumSubquantizers * VectorIndexContractNBits + 7) / 8);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractPQQuantizeDecodeTest,
	"System.SemanticSearch.VectorIndex.Contract.PQQuantizeDecode", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractPQQuantizeDecodeTest::RunTest(const FString& Parameters)
{
	const TSharedPtr<IVectorIndex> Index = VectorIndexContractMakePQIndex();
	if (!TestTrue(TEXT("The factory loads the test PQ codebook"), Index.IsValid())
		|| !TestTrue(TEXT("The loaded PQ index supports quantization"), Index->SupportsQuantization()))
	{
		return false;
	}
	IQuantizedVectorIndex& Quantized = static_cast<IQuantizedVectorIndex&>(*Index);
	const int32 CodeSize = Quantized.GetCodeSize();
	TestEqual(TEXT("Two 4-bit codes fit in one byte"), CodeSize, 1);

	// Near (2, 0, 1, 0): decoding returns the nearest centroids, close to the input.
	const TArray<float> Input = {2.1f, -0.05f, 0.9f, 0.1f};
	const TArray<uint8> Codes = Quantized.Quantize(Input);
	TestEqual(TEXT("Quantizing one vector yields one code"), Codes.Num(), CodeSize);
	TArray<float> Decoded;
	if (TestTrue(TEXT("Decoding a code of the right size succeeds"), Quantized.Decode(Codes, Decoded)))
	{
		TestTrue(TEXT("Decoding returns the nearest centroids"), VectorIndexContractNearlyEqual(Decoded, VectorIndexContractMakeVector(2.0f, 1.0f), 1e-6f));
		TestTrue(TEXT("Decoding approximately restores the quantized vector"), VectorIndexContractNearlyEqual(Decoded, Input, 0.15f));
	}

	TArray<float> Batch = VectorIndexContractDatasetVector(13);
	Batch.Append(VectorIndexContractDatasetVector(11));
	const TArray<uint8> BatchCodes = Quantized.Quantize(Batch, 2);
	TestEqual(TEXT("Quantizing two vectors yields two codes"), BatchCodes.Num(), 2 * CodeSize);
	if (BatchCodes.Num() == 2 * CodeSize)
	{
		TestTrue(TEXT("The first batch code decodes to the first vector"),
			Quantized.Decode(MakeArrayView(BatchCodes.GetData(), CodeSize), Decoded) && VectorIndexContractNearlyEqual(Decoded, VectorIndexContractDatasetVector(13), 1e-6f));
		TestTrue(TEXT("The second batch code decodes to the second vector"),
			Quantized.Decode(MakeArrayView(BatchCodes.GetData() + CodeSize, CodeSize), Decoded) && VectorIndexContractNearlyEqual(Decoded, VectorIndexContractDatasetVector(11), 1e-6f));
		TestFalse(TEXT("Decoding rejects codes of the wrong size"), Quantized.Decode(BatchCodes, Decoded));
	}
	TestFalse(TEXT("Decoding rejects empty codes"), Quantized.Decode(TConstArrayView<uint8>(), Decoded));

	const FPQVectorIndex Untrained(VectorIndexContractDimension, VectorIndexContractSubvectorSize, VectorIndexContractNBits);
	TestFalse(TEXT("An untrained PQ index cannot decode"), Untrained.Decode(Codes, Decoded));

	const int64 QuantizedID = 77;
	Quantized.AddQuantized(QuantizedID, Codes);
	TestEqual(TEXT("Adding a pre-quantized vector adds one vector"), Quantized.GetCount(), int64(1));
	TestTrue(TEXT("A pre-quantized vector is contained"), Quantized.Contains(QuantizedID));
	TestTrue(TEXT("A pre-quantized vector returns its decoded embedding"),
		Quantized.TryGetEmbedding(QuantizedID, Decoded) && VectorIndexContractNearlyEqual(Decoded, VectorIndexContractMakeVector(2.0f, 1.0f), 1e-6f));
	VectorIndexContractTestResults(*this, TEXT("PQ search of a pre-quantized vector"),
		VectorIndexContractSearch(Index.ToSharedRef(), VectorIndexContractMakeVector(2.0f, 1.0f), 5),
		{{QuantizedID, 0.0f}});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractPQCodebookRoundTripTest,
	"System.SemanticSearch.VectorIndex.Contract.PQCodebookRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractPQCodebookRoundTripTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> Codebook = VectorIndexContractMakeCodebook(1.0f);
	const TSharedPtr<IVectorIndex> Loaded = UE::SemanticSearch::DeserializeCodebook(ESemanticSearchIndexType::PQ, Codebook, VectorIndexContractDimension);
	if (!TestTrue(TEXT("The factory loads a valid PQ codebook"), Loaded.IsValid())
		|| !TestTrue(TEXT("A loaded codebook gives a quantized index"), Loaded->SupportsQuantization()))
	{
		return false;
	}
	TestTrue(TEXT("A loaded codebook gives a trained index"), Loaded->IsTrained());
	TestEqual(TEXT("A loaded codebook gives an empty index"), Loaded->GetCount(), int64(0));
	TestEqual(TEXT("A loaded codebook gives the expected dimension"), Loaded->GetDimension(), VectorIndexContractDimension);

	const IQuantizedVectorIndex& LoadedQuantized = static_cast<const IQuantizedVectorIndex&>(*Loaded);
	const TArray<uint8> Serialized = LoadedQuantized.SerializeCodebook();
	TestTrue(TEXT("Serializing a loaded codebook reproduces its bytes"), Serialized == Codebook);

	const TSharedPtr<IVectorIndex> Reloaded = UE::SemanticSearch::DeserializeCodebook(ESemanticSearchIndexType::PQ, Serialized, VectorIndexContractDimension);
	if (TestTrue(TEXT("The factory loads a serialized codebook"), Reloaded.IsValid() && Reloaded->SupportsQuantization()))
	{
		const IQuantizedVectorIndex& ReloadedQuantized = static_cast<const IQuantizedVectorIndex&>(*Reloaded);
		TestTrue(TEXT("A reloaded codebook has the same codebook hash"), ReloadedQuantized.GetCodebookHash() == LoadedQuantized.GetCodebookHash());
		TestTrue(TEXT("A reloaded codebook quantizes like the original"),
			ReloadedQuantized.Quantize(VectorIndexContractDatasetVector(13)) == LoadedQuantized.Quantize(VectorIndexContractDatasetVector(13)));
	}

	const TSharedPtr<IVectorIndex> Other = VectorIndexContractMakePQIndex(2.0f);
	if (TestTrue(TEXT("The factory loads a second codebook"), Other.IsValid() && Other->SupportsQuantization()))
	{
		TestTrue(TEXT("A different codebook has a different codebook hash"),
			static_cast<const IQuantizedVectorIndex&>(*Other).GetCodebookHash() != LoadedQuantized.GetCodebookHash());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVectorIndexContractPQTrainedCodebookTest,
	"System.SemanticSearch.VectorIndex.Contract.PQTrainedCodebook", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVectorIndexContractPQTrainedCodebookTest::RunTest(const FString& Parameters)
{
	// 2 bits per code gives 4 centroids per subquantizer; 256 grid points are enough for FAISS k-means.
	constexpr int32 TrainNBits = 2;
	constexpr int32 NumTrainingVectors = 256;
	TArray<float> TrainingVectors;
	TrainingVectors.Reserve(NumTrainingVectors * VectorIndexContractDimension);
	for (int32 VectorIndex = 0; VectorIndex < NumTrainingVectors; ++VectorIndex)
	{
		for (int32 Component = 0; Component < VectorIndexContractDimension; ++Component)
		{
			TrainingVectors.Add(static_cast<float>((VectorIndex >> (2 * Component)) & 3));
		}
	}

	const TSharedRef<FPQVectorIndex> Trained = MakeShared<FPQVectorIndex>(VectorIndexContractDimension, VectorIndexContractSubvectorSize, TrainNBits);
	TestFalse(TEXT("A PQ index is untrained before Train"), Trained->IsTrained());
	Trained->Train(TrainingVectors, NumTrainingVectors);
	if (!TestTrue(TEXT("A PQ index is trained after Train"), Trained->IsTrained()))
	{
		return false;
	}

	const FIoHash TrainedHash = Trained->GetCodebookHash();
	const TSharedPtr<IVectorIndex> Reloaded = UE::SemanticSearch::DeserializeCodebook(ESemanticSearchIndexType::PQ, Trained->SerializeCodebook(), VectorIndexContractDimension);
	if (TestTrue(TEXT("The factory loads a trained codebook"), Reloaded.IsValid() && Reloaded->SupportsQuantization()))
	{
		const IQuantizedVectorIndex& ReloadedQuantized = static_cast<const IQuantizedVectorIndex&>(*Reloaded);
		TestTrue(TEXT("A reloaded trained codebook has the same codebook hash"), ReloadedQuantized.GetCodebookHash() == TrainedHash);
		TestTrue(TEXT("A reloaded trained codebook is trained"), Reloaded->IsTrained());
		TestEqual(TEXT("A reloaded trained codebook has no vectors"), Reloaded->GetCount(), int64(0));
		TestEqual(TEXT("A reloaded trained codebook has the same code size"), ReloadedQuantized.GetCodeSize(), Trained->GetCodeSize());
		const TArray<float> Probe = VectorIndexContractMakeVector(1.0f, 2.0f);
		TestTrue(TEXT("A reloaded trained codebook quantizes like the original"),
			ReloadedQuantized.Quantize(Probe, 1) == Trained->Quantize(Probe, 1));
	}

	// Training again changes the codebook, so the hash must follow the new serialized codebook.
	for (float& Value : TrainingVectors)
	{
		Value = Value * 3.0f + 1.0f;
	}
	Trained->Train(TrainingVectors, NumTrainingVectors);
	const FIoHash RetrainedHash = Trained->GetCodebookHash();
	TestTrue(TEXT("Retraining on different data changes the codebook hash"), RetrainedHash != TrainedHash);
	const TSharedPtr<IVectorIndex> ReloadedRetrained = UE::SemanticSearch::DeserializeCodebook(ESemanticSearchIndexType::PQ, Trained->SerializeCodebook(), VectorIndexContractDimension);
	if (TestTrue(TEXT("The factory loads a retrained codebook"), ReloadedRetrained.IsValid() && ReloadedRetrained->SupportsQuantization()))
	{
		TestTrue(TEXT("A reloaded retrained codebook has the retrained codebook hash"),
			static_cast<const IQuantizedVectorIndex&>(*ReloadedRetrained).GetCodebookHash() == RetrainedHash);
	}
	return true;
}

} // namespace UE::SemanticSearch::Private::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
