// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"
#include "MassArchetypeData.h"
#include "MassEntityTestTypes.h"

#define LOCTEXT_NAMESPACE "MassTest"

namespace FMassExecutionLimiterTest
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

struct FExecutionLimiter_VisitsEveryChunkOfAnArchetype : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		CA_ASSUME(EntityManager);

		const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
		const int32 NumChunks = 4;
		const int32 NumEntities = EntitiesPerChunk * (NumChunks - 1) + 1;
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, NumEntities, Entities);

		FMassExecutionContext ExecContext(*EntityManager.Get());
		FMassEntityQuery Query(EntityManager.ToSharedRef(), { FTestFragment_Float::StaticStruct() });

		const FChunkLayout Layout = GatherChunkLayout(Query, ExecContext);
		AITEST_EQUAL("The archetype is expected to span the requested number of chunks", Layout.Num(), NumChunks);

		// a limit below the size of a chunk makes every call take exactly one chunk
		UE::Mass::FExecutionLimiter Limiter(1);
		for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
		{
			const TArray<int32> VisitedChunks = RunLimited(Query, ExecContext, Limiter, Layout);
			AITEST_TRUE(FString::Printf(TEXT("Call %d is expected to visit chunk %d only, visited: [%s]")
				, ChunkIndex, ChunkIndex, *ToString(VisitedChunks)), VisitedChunks == TArray<int32>{ ChunkIndex });
		}

		const TArray<int32> VisitedAfterFullCycle = RunLimited(Query, ExecContext, Limiter, Layout);
		AITEST_TRUE(FString::Printf(TEXT("The call following a full cycle is expected to wrap around to chunk 0, visited: [%s]")
			, *ToString(VisitedAfterFullCycle)), VisitedAfterFullCycle == TArray<int32>{ 0 });

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FExecutionLimiter_VisitsEveryChunkOfAnArchetype
	, "System.Mass.Query.ExecutionLimiterMultiChunk.VisitsEveryChunkOfAnArchetype");

struct FExecutionLimiter_ResumesAfterCycleStartedMidArchetype : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		CA_ASSUME(EntityManager);

		const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
		const int32 NumChunks = 4;
		const int32 NumEntities = EntitiesPerChunk * (NumChunks - 1) + 1;
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, NumEntities, Entities);

		FMassExecutionContext ExecContext(*EntityManager.Get());
		FMassEntityQuery Query(EntityManager.ToSharedRef(), { FTestFragment_Float::StaticStruct() });

		const FChunkLayout Layout = GatherChunkLayout(Query, ExecContext);
		AITEST_EQUAL("The archetype is expected to span the requested number of chunks", Layout.Num(), NumChunks);

		// a single call that runs out of budget leaves the cursor past the first chunk, which is all the checks of the following cycle rely on
		UE::Mass::FExecutionLimiter Limiter(1);
		const TArray<int32> FirstCall = RunLimited(Query, ExecContext, Limiter, Layout);

		Limiter.EntityLimit = NumEntities * 2;
		const TArray<int32> FullCycle = RunLimited(Query, ExecContext, Limiter, Layout);
		AITEST_TRUE(FString::Printf(TEXT("A call with budget to spare is expected to start past chunk 0, visited: [%s]")
			, *ToString(FullCycle)), FullCycle.Num() > 0 && FullCycle[0] != 0);

		Limiter.EntityLimit = 1;
		const TArray<int32> AfterFullCycle = RunLimited(Query, ExecContext, Limiter, Layout);

		TArray<int32> ExpectedCycle;
		for (int32 Count = 0; Count < NumChunks; ++Count)
		{
			ExpectedCycle.Add((FullCycle[0] + Count) % NumChunks);
		}
		// the checks are independent of one another, so all of them run before any of them fails the test
		bool bSuccess = GetTestRunner().TestTrue(FString::Printf(TEXT("The first call is expected to visit chunk 0 only, visited: [%s]")
			, *ToString(FirstCall)), FirstCall == TArray<int32>{ 0 });
		bSuccess &= GetTestRunner().TestTrue(FString::Printf(
			TEXT("A call with budget to spare is expected to visit every chunk once, in order, starting at chunk 1, visited: [%s]")
			, *ToString(FullCycle)), FullCycle == ExpectedCycle && FullCycle[0] == 1);
		bSuccess &= GetTestRunner().TestTrue(FString::Printf(
			TEXT("The call following a full cycle is expected to start at chunk %d, where the cycle started, visited: [%s]")
			, FullCycle[0], *ToString(AfterFullCycle)), AfterFullCycle == TArray<int32>{ FullCycle[0] });

		return bSuccess;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FExecutionLimiter_ResumesAfterCycleStartedMidArchetype
	, "System.Mass.Query.ExecutionLimiterMultiChunk.ResumesAfterCycleStartedMidArchetype");

struct FExecutionLimiter_VisitsEveryChunkAcrossArchetypes : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		CA_ASSUME(EntityManager);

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

		const FChunkLayout Layout = GatherChunkLayout(Query, ExecContext);
		AITEST_EQUAL("The archetypes are expected to span the requested number of chunks", Layout.Num(), NumChunks);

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
				const TArray<int32> ExpectedChunks = PredictLimited(Layout, Cursor, EntityLimit);
				const TArray<int32> VisitedChunks = RunLimited(Query, ExecContext, Limiter, Layout);
				AITEST_TRUE(FString::Printf(TEXT("Entity limit %d, call %d is expected to visit chunks [%s], visited: [%s]")
					, EntityLimit, CallIndex, *ToString(ExpectedChunks), *ToString(VisitedChunks)), VisitedChunks == ExpectedChunks);

				for (const int32 ChunkIndex : VisitedChunks)
				{
					++NumVisitsPerChunk[ChunkIndex];
				}
			}

			const int32 MinVisits = FMath::Min(NumVisitsPerChunk);
			const int32 MaxVisits = FMath::Max(NumVisitsPerChunk);
			AITEST_TRUE(FString::Printf(
				TEXT("Entity limit %d, no chunk is expected to be visited more than one time more than any other, visits per chunk: [%s]")
				, EntityLimit, *ToString(NumVisitsPerChunk)), MinVisits > 0 && MaxVisits - MinVisits <= 1);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FExecutionLimiter_VisitsEveryChunkAcrossArchetypes
	, "System.Mass.Query.ExecutionLimiterMultiChunk.VisitsEveryChunkAcrossArchetypes");

} // FMassExecutionLimiterTest

#undef LOCTEXT_NAMESPACE
