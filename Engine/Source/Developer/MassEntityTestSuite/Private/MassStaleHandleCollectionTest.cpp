// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Mass/EntityManager.h"
#include "Mass/ArchetypeTypes.h"
#include "MassEntityTestTypes.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test
{

struct FSingleEntityCollection_StaleAndForeignHandles : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle ValidHandle = EntityManager->CreateEntity(FloatsArchetype);
		const FMassEntityHandle ForeignHandle = EntityManager->CreateEntity(IntsArchetype);
		FMassEntityHandle StaleHandle = EntityManager->CreateEntity(FloatsArchetype);
		EntityManager->DestroyEntity(StaleHandle);

		const FMassArchetypeEntityCollection ValidCollection(FloatsArchetype, ValidHandle);
		AITEST_EQUAL("A resident entity produces a single range", ValidCollection.GetRanges().Num(), 1);
		AITEST_EQUAL("The single range covers exactly one entity", ValidCollection.GetRanges()[0].Length, 1);

		const FMassArchetypeEntityCollection StaleCollection(FloatsArchetype, StaleHandle);
		AITEST_EQUAL("A destroyed entity's handle produces no ranges", StaleCollection.GetRanges().Num(), 0);

		const FMassArchetypeEntityCollection ForeignCollection(FloatsArchetype, ForeignHandle);
		AITEST_EQUAL("A handle resident in a different archetype produces no ranges", ForeignCollection.GetRanges().Num(), 0);

		const FMassArchetypeEntityCollection InvalidHandleCollection(FloatsArchetype, FMassEntityHandle());
		AITEST_EQUAL("An invalid handle produces no ranges", InvalidHandleCollection.GetRanges().Num(), 0);

		const FMassEntityHandle SingleElementArray[] = { StaleHandle };
		const FMassArchetypeEntityCollection SingleElementCollection(FloatsArchetype, SingleElementArray, FMassArchetypeEntityCollection::NoDuplicates);
		AITEST_EQUAL("The single-element array constructor drops a handle no longer in the archetype", SingleElementCollection.GetRanges().Num(), 0);

		const FMassEntityHandle MultiElementArray[] = { StaleHandle, ForeignHandle };
		const FMassArchetypeEntityCollection MultiElementCollection(FloatsArchetype, MultiElementArray, FMassArchetypeEntityCollection::NoDuplicates);
		AITEST_EQUAL("The multi-element path drops an input none of whose handles are in the archetype", MultiElementCollection.GetRanges().Num(), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSingleEntityCollection_StaleAndForeignHandles, "System.Mass.ArchetypeEntityCollection.Create.SingleEntityStaleHandles");

// the count below needs a report per stale handle, which MASS_SCOPED_ENSURE_TEST gives only where it raises TestsInProgress
#if DO_ENSURE && !UE_BUILD_SHIPPING && !UE_BUILD_TEST
struct FEntityCollection_StaleHandleOfReusedIndexIsReported : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle LiveHandle = EntityManager->CreateEntity(FloatsArchetype);
		const FMassEntityHandle StaleHandle = EntityManager->CreateEntity(FloatsArchetype);
		EntityManager->DestroyEntity(StaleHandle);
		const FMassEntityHandle ReusingHandle = EntityManager->CreateEntity(FloatsArchetype);
		// without an entity of the archetype at the destroyed entity's index there is nothing to report
		AITEST_TRUE("The entity created after the destruction reuses the destroyed entity's index under another serial number"
			, ReusingHandle.Index == StaleHandle.Index && ReusingHandle.SerialNumber != StaleHandle.SerialNumber);

		// one report by the single-handle constructor and one by the multi-element path: a report naming another handle is unexpected
		const FString Report = FString::Printf(TEXT("Building an entity collection from a stale entity handle (index %d, serial number %d)")
			, StaleHandle.Index, StaleHandle.SerialNumber);
		MASS_SCOPED_ENSURE_TEST(*Report, 2);

		const FMassArchetypeEntityCollection StaleCollection(FloatsArchetype, StaleHandle);
		TArray<FMassEntityHandle> StaleEntities;
		StaleCollection.ExportEntityHandles(StaleEntities);
		AITEST_TRUE("A stale handle whose index is reused still produces the range of the entity reusing it"
			, StaleCollection.GetRanges().Num() == 1 && StaleEntities.Num() == 1 && StaleEntities[0] == ReusingHandle);

		const FMassEntityHandle StaleAndLive[] = { StaleHandle, LiveHandle };
		const FMassArchetypeEntityCollection StaleAndLiveCollection(FloatsArchetype, StaleAndLive, FMassArchetypeEntityCollection::NoDuplicates);
		TArray<FMassEntityHandle> StaleAndLiveEntities;
		StaleAndLiveCollection.ExportEntityHandles(StaleAndLiveEntities);
		AITEST_TRUE("The multi-element path covers the entity reusing the stale handle's index along with the live one"
			, StaleAndLiveEntities.Num() == 2 && StaleAndLiveEntities.Contains(ReusingHandle) && StaleAndLiveEntities.Contains(LiveHandle));

		const FMassArchetypeEntityCollection LiveCollection(FloatsArchetype, ReusingHandle);
		AITEST_EQUAL("The handle of the entity reusing the index produces a single range", LiveCollection.GetRanges().Num(), 1);
		const FMassEntityHandle LiveHandles[] = { ReusingHandle, LiveHandle };
		const FMassArchetypeEntityCollection LiveArrayCollection(FloatsArchetype, LiveHandles, FMassArchetypeEntityCollection::NoDuplicates);
		TArray<FMassEntityHandle> LiveEntities;
		LiveArrayCollection.ExportEntityHandles(LiveEntities);
		AITEST_EQUAL("The multi-element path covers both live entities", LiveEntities.Num(), 2);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FEntityCollection_StaleHandleOfReusedIndexIsReported
	, "System.Mass.ArchetypeEntityCollection.Create.StaleHandleOfReusedIndexIsReported");
#endif // DO_ENSURE && !UE_BUILD_SHIPPING && !UE_BUILD_TEST

struct FSingleEntityCollection_ArchetypeHandleMove : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle ValidHandle = EntityManager->CreateEntity(FloatsArchetype);

		FMassArchetypeHandle ArchetypeToConsume = FloatsArchetype;
		const FMassArchetypeEntityCollection Collection(MoveTemp(ArchetypeToConsume), ValidHandle);
		AITEST_EQUAL("The range is derived before the archetype handle is consumed", Collection.GetRanges().Num(), 1);
		// zero SubchunkStart confirms the range was derived from InArchetype before MoveTemp emptied it
		AITEST_EQUAL("The range addresses the entity's archetype-internal position, not its handle index", Collection.GetRanges()[0].SubchunkStart, 0);
		AITEST_EQUAL("The single range covers exactly one entity", Collection.GetRanges()[0].Length, 1);
		AITEST_TRUE("The consumed archetype handle ends up stored in the collection", Collection.GetArchetype() == FloatsArchetype);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSingleEntityCollection_ArchetypeHandleMove, "System.Mass.ArchetypeEntityCollection.Create.SingleEntityArchetypeHandleMove");

struct FSingleEntityCollection_ReservedEntityWithoutArchetype : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle ReservedHandle = EntityManager->ReserveEntity();
		const FMassArchetypeHandle NoArchetype;

		const FMassArchetypeEntityCollection Collection(NoArchetype, ReservedHandle);
		AITEST_EQUAL("A valid handle with no archetype still produces a range", Collection.GetRanges().Num(), 1);
		AITEST_EQUAL("The archetype-less range sits in the first chunk", Collection.GetRanges()[0].ChunkIndex, 0);
		AITEST_EQUAL("The archetype-less range addresses the entity by its handle index", Collection.GetRanges()[0].SubchunkStart, ReservedHandle.Index);
		AITEST_EQUAL("The archetype-less range covers exactly one entity", Collection.GetRanges()[0].Length, 1);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSingleEntityCollection_ReservedEntityWithoutArchetype, "System.Mass.ArchetypeEntityCollection.Create.SingleReservedEntityWithoutArchetype");

} // UE::Mass::Test

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
