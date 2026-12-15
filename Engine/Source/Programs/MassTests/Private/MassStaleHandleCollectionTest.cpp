// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityManager.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ArchetypeEntityCollection::Create::SingleEntityStaleHandles", "[Mass][Entity]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle ValidHandle = EntityManager->CreateEntity(FloatsArchetype);
	const FMassEntityHandle ForeignHandle = EntityManager->CreateEntity(IntsArchetype);
	FMassEntityHandle StaleHandle = EntityManager->CreateEntity(FloatsArchetype);
	EntityManager->DestroyEntity(StaleHandle);

	const FMassArchetypeEntityCollection ValidCollection(FloatsArchetype, ValidHandle);
	INFO("A resident entity produces a single range");
	REQUIRE(ValidCollection.GetRanges().Num() == 1);
	INFO("The single range covers exactly one entity");
	CHECK(ValidCollection.GetRanges()[0].Length == 1);

	const FMassArchetypeEntityCollection StaleCollection(FloatsArchetype, StaleHandle);
	INFO("A destroyed entity's handle produces no ranges");
	CHECK(StaleCollection.GetRanges().Num() == 0);

	const FMassArchetypeEntityCollection ForeignCollection(FloatsArchetype, ForeignHandle);
	INFO("A handle resident in a different archetype produces no ranges");
	CHECK(ForeignCollection.GetRanges().Num() == 0);

	const FMassArchetypeEntityCollection InvalidHandleCollection(FloatsArchetype, FMassEntityHandle());
	INFO("An invalid handle produces no ranges");
	CHECK(InvalidHandleCollection.GetRanges().Num() == 0);

	const FMassEntityHandle SingleElementArray[] = { StaleHandle };
	const FMassArchetypeEntityCollection SingleElementCollection(FloatsArchetype, SingleElementArray, FMassArchetypeEntityCollection::NoDuplicates);
	INFO("The single-element array constructor drops a handle no longer in the archetype");
	CHECK(SingleElementCollection.GetRanges().Num() == 0);

	const FMassEntityHandle MultiElementArray[] = { StaleHandle, ForeignHandle };
	const FMassArchetypeEntityCollection MultiElementCollection(FloatsArchetype, MultiElementArray, FMassArchetypeEntityCollection::NoDuplicates);
	INFO("The multi-element path drops an input none of whose handles are in the archetype");
	CHECK(MultiElementCollection.GetRanges().Num() == 0);
}

#if DO_ENSURE
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ArchetypeEntityCollection::Create::StaleHandleOfReusedIndexIsReported"
	, "[Mass][Entity][EntityCollection]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle LiveHandle = EntityManager->CreateEntity(FloatsArchetype);
	const FMassEntityHandle StaleHandle = EntityManager->CreateEntity(FloatsArchetype);
	EntityManager->DestroyEntity(StaleHandle);
	const FMassEntityHandle ReusingHandle = EntityManager->CreateEntity(FloatsArchetype);
	// without an entity of the archetype at the destroyed entity's index there is nothing to report
	INFO("The entity created after the destruction reuses the destroyed entity's index under another serial number");
	REQUIRE((ReusingHandle.Index == StaleHandle.Index && ReusingHandle.SerialNumber != StaleHandle.SerialNumber));

	const FString ReportText = FString::Printf(TEXT("Building an entity collection from a stale entity handle (index %d, serial number %d)")
		, StaleHandle.Index, StaleHandle.SerialNumber);
	const TCHAR* const Report = *ReportText;
	TArray<FMassEntityHandle> SingleHandleEntities;
	int32 NumSingleHandleRanges = 0;
	int32 NumSingleHandleReports = 0;
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(Report));
		const FMassArchetypeEntityCollection Collection(FloatsArchetype, StaleHandle);
		NumSingleHandleRanges = Collection.GetRanges().Num();
		Collection.ExportEntityHandles(SingleHandleEntities);
		NumSingleHandleReports = EnsureScope.GetCount();
	}
	INFO("A stale handle whose index is reused still produces the range of the entity reusing it");
	CHECK((NumSingleHandleRanges == 1 && SingleHandleEntities.Num() == 1 && SingleHandleEntities[0] == ReusingHandle));
	INFO("The single-handle constructor reports the stale handle");
	CHECK(NumSingleHandleReports == 1);

	TArray<FMassEntityHandle> ArrayEntities;
	int32 NumArrayReports = 0;
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(Report));
		const FMassEntityHandle Handles[] = { StaleHandle, LiveHandle };
		const FMassArchetypeEntityCollection Collection(FloatsArchetype, Handles, FMassArchetypeEntityCollection::NoDuplicates);
		Collection.ExportEntityHandles(ArrayEntities);
		NumArrayReports = EnsureScope.GetCount();
	}
	INFO("The multi-element path covers the entity reusing the stale handle's index along with the live one");
	CHECK((ArrayEntities.Num() == 2 && ArrayEntities.Contains(ReusingHandle) && ArrayEntities.Contains(LiveHandle)));
	INFO("The multi-element path reports the stale handle and not the live one");
	CHECK(NumArrayReports == 1);

	int32 NumLiveHandleReports = 0;
	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("Building an entity collection from a stale entity handle")));
		const FMassArchetypeEntityCollection SingleCollection(FloatsArchetype, ReusingHandle);
		const FMassEntityHandle Handles[] = { ReusingHandle, LiveHandle };
		const FMassArchetypeEntityCollection ArrayCollection(FloatsArchetype, Handles, FMassArchetypeEntityCollection::NoDuplicates);
		NumLiveHandleReports = EnsureScope.GetCount();
	}
	INFO("Handles of live entities are not reported, the one reusing an index included");
	CHECK(NumLiveHandleReports == 0);
}
#endif // DO_ENSURE

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ArchetypeEntityCollection::Create::SingleEntityArchetypeHandleMove", "[Mass][Entity]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle ValidHandle = EntityManager->CreateEntity(FloatsArchetype);

	FMassArchetypeHandle ArchetypeToConsume = FloatsArchetype;
	const FMassArchetypeEntityCollection Collection(MoveTemp(ArchetypeToConsume), ValidHandle);
	INFO("The range is derived before the archetype handle is consumed");
	REQUIRE(Collection.GetRanges().Num() == 1);
	// zero SubchunkStart confirms the range was derived from InArchetype before MoveTemp emptied it
	INFO("The range addresses the entity's archetype-internal position, not its handle index");
	CHECK(Collection.GetRanges()[0].SubchunkStart == 0);
	INFO("The single range covers exactly one entity");
	CHECK(Collection.GetRanges()[0].Length == 1);
	INFO("The consumed archetype handle ends up stored in the collection");
	CHECK(Collection.GetArchetype() == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ArchetypeEntityCollection::Create::SingleReservedEntityWithoutArchetype", "[Mass][Entity]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle ReservedHandle = EntityManager->ReserveEntity();
	const FMassArchetypeHandle NoArchetype;

	const FMassArchetypeEntityCollection Collection(NoArchetype, ReservedHandle);
	INFO("A valid handle with no archetype still produces a range");
	REQUIRE(Collection.GetRanges().Num() == 1);
	INFO("The archetype-less range sits in the first chunk");
	CHECK(Collection.GetRanges()[0].ChunkIndex == 0);
	INFO("The archetype-less range addresses the entity by its handle index");
	CHECK(Collection.GetRanges()[0].SubchunkStart == ReservedHandle.Index);
	INFO("The archetype-less range covers exactly one entity");
	CHECK(Collection.GetRanges()[0].Length == 1);
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
