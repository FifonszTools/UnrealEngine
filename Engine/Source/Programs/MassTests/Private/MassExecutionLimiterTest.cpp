// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "MassArchetypeData.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

namespace ExecutionLimiterTest
{
	/** The chunks a query visits, in the order an unlimited ForEachEntityChunk call visits them. */
	struct FChunkLayout
	{
		/** The first entity of every chunk, which identifies the chunk. */
		TArray<FMassEntityHandle> FirstEntities;
		TArray<int32> Sizes;

		int32 Num() const
		{
			return Sizes.Num();
		}
	};

	FChunkLayout GatherChunkLayout(FMassEntityQuery& Query, FMassExecutionContext& ExecContext)
	{
		FChunkLayout Layout;
		Query.ForEachEntityChunk(ExecContext, [&Layout](FMassExecutionContext& Context)
			{
				Layout.FirstEntities.Add(Context.GetEntities()[0]);
				Layout.Sizes.Add(Context.GetNumEntities());
			});
		return Layout;
	}

	/** @return the index within Layout of every chunk a single limited ForEachEntityChunk call visited, in visit order. */
	TArray<int32> RunLimited(FMassEntityQuery& Query, FMassExecutionContext& ExecContext
		, UE::Mass::FExecutionLimiter& Limiter, const FChunkLayout& Layout)
	{
		TArray<int32> VisitedChunks;
		Query.ForEachEntityChunk(ExecContext, Limiter, [&VisitedChunks, &Layout](FMassExecutionContext& Context)
			{
				VisitedChunks.Add(Layout.FirstEntities.IndexOfByKey(Context.GetEntities()[0]));
			});
		return VisitedChunks;
	}

	/**
	 * Models a single limited call: chunks are taken whole, starting at Cursor and wrapping around the layout,
	 * until the budget runs out or every chunk has been taken once.
	 * @param Cursor the chunk the call starts at; set to the chunk the next call starts at
	 */
	TArray<int32> PredictLimited(const FChunkLayout& Layout, int32& Cursor, const int32 EntityLimit)
	{
		TArray<int32> ExpectedChunks;
		int32 EntityCountRemaining = EntityLimit;
		for (int32 Count = 0; Count < Layout.Num() && EntityCountRemaining > 0; ++Count)
		{
			ExpectedChunks.Add(Cursor);
			EntityCountRemaining -= Layout.Sizes[Cursor];
			Cursor = (Cursor + 1) % Layout.Num();
		}
		return ExpectedChunks;
	}

	FString ToString(const TArray<int32>& Chunks)
	{
		return FString::JoinBy(Chunks, TEXT(","), [](const int32 Chunk) { return FString::FromInt(Chunk); });
	}
} // namespace ExecutionLimiterTest

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Query::ExecutionLimiterMultiChunk::VisitsEveryChunkOfAnArchetype", "[Mass][Query]")
{
	REQUIRE(EntityManager);

	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	const int32 NumChunks = 4;
	const int32 NumEntities = EntitiesPerChunk * (NumChunks - 1) + 1;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, NumEntities, Entities);

	FMassExecutionContext ExecContext(*EntityManager.Get());
	FMassEntityQuery Query(EntityManager.ToSharedRef(), { FTestFragment_Float::StaticStruct() });

	const ExecutionLimiterTest::FChunkLayout Layout = ExecutionLimiterTest::GatherChunkLayout(Query, ExecContext);
	REQUIRE(Layout.Num() == NumChunks);

	// a limit below the size of a chunk makes every call take exactly one chunk
	UE::Mass::FExecutionLimiter Limiter(1);
	for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
	{
		const TArray<int32> VisitedChunks = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
		INFO(*FString::Printf(TEXT("Call %d is expected to visit chunk %d only, visited: [%s]")
			, ChunkIndex, ChunkIndex, *ExecutionLimiterTest::ToString(VisitedChunks)));
		CHECK(VisitedChunks == TArray<int32>{ ChunkIndex });
	}

	const TArray<int32> VisitedAfterFullCycle = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
	INFO(*FString::Printf(TEXT("The call following a full cycle is expected to wrap around to chunk 0, visited: [%s]")
		, *ExecutionLimiterTest::ToString(VisitedAfterFullCycle)));
	CHECK(VisitedAfterFullCycle == TArray<int32>{ 0 });
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Query::ExecutionLimiterMultiChunk::ResumesAfterCycleStartedMidArchetype", "[Mass][Query]")
{
	REQUIRE(EntityManager);

	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	const int32 NumChunks = 4;
	const int32 NumEntities = EntitiesPerChunk * (NumChunks - 1) + 1;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, NumEntities, Entities);

	FMassExecutionContext ExecContext(*EntityManager.Get());
	FMassEntityQuery Query(EntityManager.ToSharedRef(), { FTestFragment_Float::StaticStruct() });

	const ExecutionLimiterTest::FChunkLayout Layout = ExecutionLimiterTest::GatherChunkLayout(Query, ExecContext);
	REQUIRE(Layout.Num() == NumChunks);

	// a single call that runs out of budget leaves the cursor past the first chunk, which is all the checks of the following cycle rely on
	UE::Mass::FExecutionLimiter Limiter(1);
	{
		const TArray<int32> FirstCall = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
		INFO(*FString::Printf(TEXT("The first call is expected to visit chunk 0 only, visited: [%s]"), *ExecutionLimiterTest::ToString(FirstCall)));
		CHECK(FirstCall == TArray<int32>{ 0 });
	}

	Limiter.EntityLimit = NumEntities * 2;
	const TArray<int32> FullCycle = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
	{
		INFO(*FString::Printf(
			TEXT("A call with budget to spare is expected to start past chunk 0 and visit every chunk once, in order, visited: [%s]")
			, *ExecutionLimiterTest::ToString(FullCycle)));
		REQUIRE(FullCycle.Num() > 0);
		REQUIRE(FullCycle[0] != 0);
		TArray<int32> ExpectedCycle;
		for (int32 Count = 0; Count < NumChunks; ++Count)
		{
			ExpectedCycle.Add((FullCycle[0] + Count) % NumChunks);
		}
		CHECK(FullCycle == ExpectedCycle);
		CHECK(FullCycle == TArray<int32>{ 1, 2, 3, 0 });
	}

	Limiter.EntityLimit = 1;
	{
		const TArray<int32> AfterFullCycle = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
		INFO(*FString::Printf(TEXT("The call following a full cycle is expected to start at chunk %d, where the cycle started, visited: [%s]")
			, FullCycle[0], *ExecutionLimiterTest::ToString(AfterFullCycle)));
		CHECK(AfterFullCycle == TArray<int32>{ FullCycle[0] });
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Query::ExecutionLimiterMultiChunk::VisitsEveryChunkAcrossArchetypes", "[Mass][Query]")
{
	REQUIRE(EntityManager);

	const int32 FloatsPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	const int32 FloatsIntsPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsIntsArchetype).GetNumEntitiesPerChunk();
	const int32 NumFloatsChunks = 4;
	const int32 NumFloatsIntsChunks = 3;
	const int32 NumChunks = NumFloatsChunks + NumFloatsIntsChunks;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, FloatsPerChunk * (NumFloatsChunks - 1) + 1, Entities);
	EntityManager->BatchCreateEntities(FloatsIntsArchetype, FloatsIntsPerChunk * (NumFloatsIntsChunks - 1) + 1, Entities);

	FMassExecutionContext ExecContext(*EntityManager.Get());
	FMassEntityQuery Query(EntityManager.ToSharedRef(), { FTestFragment_Float::StaticStruct() });

	const ExecutionLimiterTest::FChunkLayout Layout = ExecutionLimiterTest::GatherChunkLayout(Query, ExecContext);
	REQUIRE(Layout.Num() == NumChunks);

	// the first limit takes one chunk per call, the second runs out in the middle of an archetype with more than one chunk taken
	for (const int32 EntityLimit : { 1, FMath::Min(FloatsPerChunk, FloatsIntsPerChunk) + 1 })
	{
		UE::Mass::FExecutionLimiter Limiter(EntityLimit);
		int32 Cursor = 0;
		TArray<int32> NumVisitsPerChunk;
		NumVisitsPerChunk.SetNumZeroed(NumChunks);

		// enough calls to go around the chunks at least twice
		for (int32 CallIndex = 0; CallIndex < NumChunks * 2; ++CallIndex)
		{
			const TArray<int32> ExpectedChunks = ExecutionLimiterTest::PredictLimited(Layout, Cursor, EntityLimit);
			const TArray<int32> VisitedChunks = ExecutionLimiterTest::RunLimited(Query, ExecContext, Limiter, Layout);
			INFO(*FString::Printf(TEXT("Entity limit %d, call %d is expected to visit chunks [%s], visited: [%s]")
				, EntityLimit, CallIndex, *ExecutionLimiterTest::ToString(ExpectedChunks), *ExecutionLimiterTest::ToString(VisitedChunks)));
			CHECK(VisitedChunks == ExpectedChunks);

			for (const int32 ChunkIndex : VisitedChunks)
			{
				if (NumVisitsPerChunk.IsValidIndex(ChunkIndex))
				{
					++NumVisitsPerChunk[ChunkIndex];
				}
			}
		}

		const int32 MinVisits = FMath::Min(NumVisitsPerChunk);
		const int32 MaxVisits = FMath::Max(NumVisitsPerChunk);
		INFO(*FString::Printf(
			TEXT("Entity limit %d, no chunk is expected to be visited more than one time more than any other, visits per chunk: [%s]")
			, EntityLimit, *ExecutionLimiterTest::ToString(NumVisitsPerChunk)));
		CHECK(MinVisits > 0);
		CHECK(MaxVisits - MinVisits <= 1);
	}
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
