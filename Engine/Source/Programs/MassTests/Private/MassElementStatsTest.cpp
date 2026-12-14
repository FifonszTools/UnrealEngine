// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"
#include "MassArchetypeData.h"
#include "Mass/ArchetypeGroup.h"
#include "Mass/Commands.h"
#include "Mass/Debugger.h"
#include "Mass/ElementStats.h"
#include "Mass/EntityBuilder.h"
#include "Mass/EntityManager.h"
#include "Mass/ObserverManager.h"
#include "CoreGlobals.h"
#include "Misc/StringOutputDevice.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

// The statistics only exist with WITH_MASSENTITY_DEBUG, so the tests are not registered without it.
#if WITH_MASSENTITY_DEBUG

namespace UE::Mass::LLT
{

namespace ElementStatsTest
{
	/** Narrows the uint64 counters to int32, which keeps the comparisons and the failure output free of sign and width conversions. */
	static int32 ToInt(const uint64 Value)
	{
		return IntCastChecked<int32>(Value);
	}

	static Debug::FElementStats GatherStats(const FMassEntityManager& EntityManager)
	{
		Debug::FElementStats Stats;
		const bool bGathered = FMassDebugger::GetElementStats(EntityManager, Stats);
		INFO("Gathering element stats outside processing is not refused");
		CHECK(bGathered);
		return Stats;
	}
} // namespace ElementStatsTest

// Adds to and removes from live entities are counted per sparse type, and holders reflect the current state.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseAddsAndRemovesCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);

	for (int32 EntityIndex = 0; EntityIndex < 3; ++EntityIndex)
	{
		FStructView _ = EntityManager->AddSparseElementToEntity(Entities[EntityIndex], FTestFragment_SparseInt::StaticStruct());
	}
	EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
	// REQUIRE: the checks below dereference the entry
	REQUIRE(SparseStats != nullptr);

	INFO("Each add to an entity that did not hold the element counts once");
	CHECK(ToInt(SparseStats->NumAdds) == 3);
	INFO("The remove from a holder counts once");
	CHECK(ToInt(SparseStats->NumRemoves) == 1);
	INFO("Adds to entities that existed already are not creation adds");
	CHECK(ToInt(SparseStats->NumCreationAdds) == 0);
	INFO("Holders are the entities holding the element now");
	CHECK(SparseStats->NumHolders == 2);
	INFO("A sparse fragment has one stored instance per holder");
	CHECK(SparseStats->NumStoredInstances == 2);

	INFO("Only the archetype hosting the entities has a row");
	REQUIRE(SparseStats->Archetypes.Num() == 1);
	const Debug::FSparseElementArchetypeStats& ArchetypeStats = SparseStats->Archetypes[0];
	INFO("The row names the hosting archetype");
	CHECK(ArchetypeStats.Archetype == FloatsArchetype);
	CHECK(ArchetypeStats.NumHolders == 2);
	CHECK(ArchetypeStats.NumEntities == 4);
	INFO("Two holders out of four entities is not a fully populated archetype");
	CHECK_FALSE(ArchetypeStats.IsFullyPopulated());
	INFO("No entity moved between archetypes, so there are no regular element rows");
	CHECK(Stats.RegularElements.IsEmpty());
}

// Re-adding an element an entity holds and removing one it does not hold leave the counters alone, on the single and batch paths.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseRedundantOperationsNotCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);

	for (int32 AddIndex = 0; AddIndex < 2; ++AddIndex)
	{
		FStructView _ = EntityManager->AddSparseElementToEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
	}
	EntityManager->RemoveSparseElementFromEntity(Entities[1], FTestFragment_SparseInt::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("The second add to the same entity is not counted");
		CHECK(ToInt(SparseStats->NumAdds) == 1);
		INFO("Removing from an entity that does not hold the element is not counted");
		CHECK(ToInt(SparseStats->NumRemoves) == 0);
	}

	// the batch covers all four entities, one of which holds the element already
	EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Setup: every entity holds the element after the batch add");
		CHECK(SparseStats->NumHolders == 4);
		INFO("The batch add counts the three entities that did not hold the element, on top of the earlier single add");
		CHECK(ToInt(SparseStats->NumAdds) == 4);
	}

	EntityManager->RemoveSparseElementFromEntity(Entities[3], FTestFragment_SparseInt::StaticStruct());
	// the batch covers all four entities, one of which no longer holds the element
	EntityManager->BatchRemoveElementFromEntities(Entities, FTestFragment_SparseInt::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Setup: no entity holds the element after the batch remove");
		CHECK(SparseStats->NumHolders == 0);
		INFO("The batch remove counts the three remaining holders, on top of the single remove");
		CHECK(ToInt(SparseStats->NumRemoves) == 4);
	}
}

// Sparse tags have no storage pool but are counted like sparse fragments.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseTagsCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);

	EntityManager->BatchAddElementToEntities(Entities, FTestTag_SparseA::StaticStruct());
	EntityManager->RemoveSparseElementFromEntity(Entities[2], FTestTag_SparseA::StaticStruct());

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
	// REQUIRE: the checks below dereference the entry
	REQUIRE(SparseStats != nullptr);

	CHECK(ToInt(SparseStats->NumAdds) == 3);
	CHECK(ToInt(SparseStats->NumRemoves) == 1);
	CHECK(SparseStats->NumHolders == 2);
	INFO("Tags have no instances in the sparse elements storage");
	CHECK(SparseStats->NumStoredInstances == 0);
}

// Sparse elements an entity is created with count as creation adds, once each, and never as adds to a live entity.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseCreationAddsCountedSeparately", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	FMassEntityHandle BuilderEntity;
	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>()
			.Add<FTestFragment_SparseInt>(7)
			.Add<FTestTag_SparseA>();
		BuilderEntity = Builder.Commit();
	}
	INFO("Setup: the builder created the entity synchronously");
	REQUIRE(EntityManager->IsEntityActive(BuilderEntity));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		const Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
		// REQUIRE: the checks below dereference the entries
		REQUIRE(FragmentStats != nullptr);
		REQUIRE(TagStats != nullptr);
		INFO("The builder sets the fragment's value and then adds its sparse composition; the element is counted once");
		CHECK(ToInt(FragmentStats->NumCreationAdds) == 1);
		CHECK(ToInt(FragmentStats->NumAdds) == 0);
		CHECK(ToInt(TagStats->NumCreationAdds) == 1);
		CHECK(ToInt(TagStats->NumAdds) == 0);
	}

	const FMassEntityHandle CommandEntity = EntityManager->ReserveEntity();
	EntityManager->Defer().PushCommand<FMassCommandBuildEntity>(CommandEntity, FTestFragment_Float(1.f), FTestFragment_SparseInt(3)
		, FTestTag_SparseA());
	EntityManager->FlushCommands();
	INFO("Setup: the build command created the entity");
	REQUIRE(EntityManager->IsEntityActive(CommandEntity));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		const Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
		// REQUIRE: the checks below dereference the entries
		REQUIRE(FragmentStats != nullptr);
		REQUIRE(TagStats != nullptr);
		INFO("The build command's sparse fragment is a creation add as well");
		CHECK(ToInt(FragmentStats->NumCreationAdds) == 2);
		CHECK(ToInt(FragmentStats->NumAdds) == 0);
		CHECK(FragmentStats->NumHolders == 2);
		INFO("The build command adds the sparse tag itself, after the batch build that sets the fragment values");
		CHECK(ToInt(TagStats->NumCreationAdds) == 2);
		CHECK(ToInt(TagStats->NumAdds) == 0);
	}

	const FMassEntityHandle SharedCommandEntity = EntityManager->ReserveEntity();
	EntityManager->Defer().PushCommand<FMassCommandBuildEntityWithSharedFragments<FMassArchetypeSharedFragmentValues, FTestFragment_Float
		, FTestFragment_SparseInt, FTestTag_SparseA>>(SharedCommandEntity, FMassArchetypeSharedFragmentValues(), FTestFragment_Float(1.f)
		, FTestFragment_SparseInt(5), FTestTag_SparseA());
	EntityManager->FlushCommands();
	INFO("Setup: the build command with shared fragments created the entity");
	REQUIRE(EntityManager->IsEntityActive(SharedCommandEntity));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		const Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
		// REQUIRE: the checks below dereference the entries
		REQUIRE(FragmentStats != nullptr);
		REQUIRE(TagStats != nullptr);
		CHECK(ToInt(FragmentStats->NumCreationAdds) == 3);
		CHECK(ToInt(FragmentStats->NumAdds) == 0);
		CHECK(ToInt(TagStats->NumCreationAdds) == 3);
		CHECK(ToInt(TagStats->NumAdds) == 0);
	}

	// an add to an entity that exists, after both creation paths ran, must not inherit their classification
	FStructView _ = EntityManager->AddSparseElementToEntity(BuilderEntity, FTestTag_SparseB::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseB::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(TagStats != nullptr);
		CHECK(ToInt(TagStats->NumAdds) == 1);
		CHECK(ToInt(TagStats->NumCreationAdds) == 0);
	}
}

// Sparse fragment values set while a creation context is alive count as creation adds, and the same calls without one count as adds.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseValuesSetDuringCreationAreCreationAdds", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	const TArray<FInstancedStruct> Values = { FInstancedStruct::Make(FTestFragment_SparseInt(3)) };

	{
		// held the way a spawner holds it: create, then set the initial values
		TArray<FMassEntityHandle> Created;
		const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext
			= EntityManager->BatchCreateEntities(FloatsArchetype, 4, Created);
		INFO("Setup: the creation context is alive");
		REQUIRE(EntityManager->IsDuringEntityCreation());

		EntityManager->BatchSetEntityFragmentValues(
			FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Created[0], 3), FMassArchetypeEntityCollection::NoDuplicates)
			, MakeConstArrayView(Values));
		EntityManager->SetEntityFragmentValues(Created[3], MakeConstArrayView(Values));
	}
	INFO("Setup: the creation context is released");
	REQUIRE_FALSE(EntityManager->IsDuringEntityCreation());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Values set while the creation context is alive are creation adds, on the batch and the single path");
		CHECK(ToInt(SparseStats->NumCreationAdds) == 4);
		CHECK(ToInt(SparseStats->NumAdds) == 0);
	}

	// the context returned here is dropped at once, so the entities are live by the time the values are set
	TArray<FMassEntityHandle> Live;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Live);
	EntityManager->BatchSetEntityFragmentValues(
		FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Live[0], 2), FMassArchetypeEntityCollection::NoDuplicates)
		, MakeConstArrayView(Values));
	EntityManager->SetEntityFragmentValues(Live[2], MakeConstArrayView(Values));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Values set without a creation context are adds to live entities");
		CHECK(ToInt(SparseStats->NumAdds) == 3);
		CHECK(ToInt(SparseStats->NumCreationAdds) == 4);
		CHECK(SparseStats->NumHolders == 7);
	}

	// the range covers two holders and no one else
	EntityManager->BatchSetEntityFragmentValues(
		FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Live[0], 2), FMassArchetypeEntityCollection::NoDuplicates)
		, MakeConstArrayView(Values));
	EntityManager->SetEntityFragmentValues(Live[2], MakeConstArrayView(Values));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Setting the value again on entities that hold the element is not counted");
		CHECK(ToInt(SparseStats->NumAdds) == 3);
	}
}

// Sparse elements added while a creation context is alive count as creation adds on every add path, and the same calls without one count as adds.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseElementsAddedDuringCreationAreCreationAdds", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	const FMassElementBitSet SparseElement(FTestFragment_SparseInt::StaticStruct());
	// takes eight entities: one each for the single add, the bit set add, the batch add and the generic element add,
	// and two each for the batch add with instances and the batch add of fragment instances
	const auto AddOnEveryPath = [this, &SparseElement](TConstArrayView<FMassEntityHandle> Entities)
	{
		FStructView _ = EntityManager->AddSparseElementToEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddSparseElementsToEntity(Entities[1], SparseElement);
		EntityManager->BatchAddElementToEntities(Entities.Slice(2, 1), FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddElementToEntity(Entities[3], FTestFragment_SparseInt::StaticStruct());
		EntityManager->BatchAddSparseElementInstancesToEntities(Entities.Slice(4, 2)
			, TArray<FTestFragment_SparseInt>{ FTestFragment_SparseInt(1), FTestFragment_SparseInt(2) });

		TArray<FTestFragment_SparseInt> Instances = { FTestFragment_SparseInt(3), FTestFragment_SparseInt(4) };
		TArray<FStructArrayView> Payload;
		Payload.Emplace(*FTestFragment_SparseInt::StaticStruct(), Instances.GetData(), Instances.Num());
		TArray<FMassArchetypeEntityCollectionWithPayload> EntityCollections;
		FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload(*EntityManager, Entities.Slice(6, 2)
			, FMassArchetypeEntityCollection::FoldDuplicates, FMassGenericPayloadView(Payload), EntityCollections);
		EntityManager->BatchAddFragmentInstancesForEntities(EntityCollections, FMassFragmentBitSet(FTestFragment_SparseInt::StaticStruct()));
	};

	{
		TArray<FMassEntityHandle> Created;
		const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext
			= EntityManager->BatchCreateEntities(FloatsArchetype, 8, Created);
		INFO("Setup: the creation context is alive");
		REQUIRE(EntityManager->IsDuringEntityCreation());

		AddOnEveryPath(Created);
	}
	INFO("Setup: the creation context is released");
	REQUIRE_FALSE(EntityManager->IsDuringEntityCreation());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Elements added while the creation context is alive are creation adds on every add path");
		CHECK(ToInt(SparseStats->NumCreationAdds) == 8);
		CHECK(ToInt(SparseStats->NumAdds) == 0);
	}

	// the context returned here is dropped at once, so the entities are live by the time the elements are added
	TArray<FMassEntityHandle> Live;
	EntityManager->BatchCreateEntities(FloatsArchetype, 8, Live);
	AddOnEveryPath(Live);
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(SparseStats != nullptr);
		INFO("Elements added without a creation context are adds to live entities");
		CHECK(ToInt(SparseStats->NumAdds) == 8);
		CHECK(ToInt(SparseStats->NumCreationAdds) == 8);
		CHECK(SparseStats->NumHolders == 16);
	}
}

// Destroying a holder drops its sparse elements without counting a remove.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseDestructionNotCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
	EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());

	EntityManager->DestroyEntity(Entities[0]);
	EntityManager->BatchDestroyEntities(MakeArrayView(&Entities[1], 2));

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
	INFO("A type with recorded adds keeps its row after the last holder is gone");
	// REQUIRE: the checks below dereference the entry
	REQUIRE(SparseStats != nullptr);

	INFO("Setup: the destroyed entities were the only holders");
	CHECK(SparseStats->NumHolders == 0);
	CHECK(ToInt(SparseStats->NumAdds) == 3);
	INFO("Neither the single nor the batch destroy counts as a remove");
	CHECK(ToInt(SparseStats->NumRemoves) == 0);
}

// An archetype whose every entity holds a sparse element is reported as fully populated, and stops being so with the first non-holder.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::SparseFullyPopulatedArchetypeFlagged", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
	EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry and its only archetype row
		REQUIRE(SparseStats != nullptr);
		REQUIRE(SparseStats->Archetypes.Num() == 1);
		CHECK(SparseStats->Archetypes[0].NumHolders == 3);
		CHECK(SparseStats->Archetypes[0].NumEntities == 3);
		CHECK(SparseStats->Archetypes[0].IsFullyPopulated());
	}

	const FMassEntityHandle NonHolder = EntityManager->CreateEntity(FloatsArchetype);
	INFO("Setup: the archetype gained an entity without the element");
	REQUIRE(EntityManager->IsEntityActive(NonHolder));
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		// REQUIRE: the checks below dereference the entry and its only archetype row
		REQUIRE(SparseStats != nullptr);
		REQUIRE(SparseStats->Archetypes.Num() == 1);
		CHECK(SparseStats->Archetypes[0].NumEntities == 4);
		CHECK_FALSE(SparseStats->Archetypes[0].IsFullyPopulated());
	}
}

// Moves between archetypes are attributed to the element types the two compositions differ by, per entity moved.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::RegularGainedAndLostCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 5, Entities);

	EntityManager->AddTagToEntity(Entities[0], FTestTag_A::StaticStruct());
	EntityManager->AddTagToEntity(Entities[1], FTestTag_A::StaticStruct());
	EntityManager->RemoveTagFromEntity(Entities[0], FTestTag_A::StaticStruct());
	// one batch move of three entities
	EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[2], 3), FTestTag_A::StaticStruct());
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
		// REQUIRE: the checks below dereference the entry
		REQUIRE(TagStats != nullptr);
		INFO("Two single moves and one batch move of three entities gained the tag");
		CHECK(ToInt(TagStats->NumEntitiesGained) == 5);
		CHECK(ToInt(TagStats->NumEntitiesLost) == 1);
		INFO("Holders are the entities in archetypes with the tag now");
		CHECK(TagStats->NumHolders == 4);
		INFO("Entities moved both ways between the two archetypes that differ by the tag alone: two ordered pairs");
		CHECK(TagStats->NumArchetypePairsDifferingOnlyByElement == 2);
		INFO("No observer is registered for the tag");
		CHECK_FALSE(TagStats->bHasAddObservers);
		CHECK_FALSE(TagStats->bHasRemoveObservers);
		INFO("An element present on both sides of every move has no row");
		CHECK(Stats.FindRegularElement(FTestFragment_Float::StaticStruct()) == nullptr);
		INFO("Every move changed the composition");
		CHECK(ToInt(Stats.NumEntitiesMovedWithoutCompositionChange) == 0);
	}

	// with Entities[0] back in FloatsArchetype, this move differs by two types at once
	EntityManager->MoveEntityToAnotherArchetype(Entities[0], IntsArchetype);
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		const Debug::FRegularElementStats* FloatStats = Stats.FindRegularElement(FTestFragment_Float::StaticStruct());
		const Debug::FRegularElementStats* IntStats = Stats.FindRegularElement(FTestFragment_Int::StaticStruct());
		// REQUIRE: the checks below dereference the entries
		REQUIRE(FloatStats != nullptr);
		REQUIRE(IntStats != nullptr);
		CHECK(ToInt(FloatStats->NumEntitiesLost) == 1);
		CHECK(ToInt(FloatStats->NumEntitiesGained) == 0);
		CHECK(ToInt(IntStats->NumEntitiesGained) == 1);
		CHECK(ToInt(IntStats->NumEntitiesLost) == 0);
		INFO("A move differing by two types is not a single-element pair for either");
		CHECK(FloatStats->NumArchetypePairsDifferingOnlyByElement == 0);
		CHECK(IntStats->NumArchetypePairsDifferingOnlyByElement == 0);
		CHECK(FloatStats->NumHolders == 4);
		CHECK(IntStats->NumHolders == 1);
	}
}

// A move between archetypes of identical composition, here into an archetype group, is reported on its own and against no element type.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::MovesWithoutCompositionChangeCounted", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FArchetypeGroupType GroupType = EntityManager->FindOrAddArchetypeGroupType(TEXT("ElementStatsTestGroup"));
	EntityManager->BatchGroupEntities(FArchetypeGroupHandle(GroupType, 1), Entities);
	INFO("Setup: grouping moved the entities out of the ungrouped archetype");
	REQUIRE(EntityManager->GetArchetypeForEntity(Entities[0]) != IntsArchetype);

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	CHECK(ToInt(Stats.NumEntitiesMovedWithoutCompositionChange) == 3);
	CHECK(Stats.RegularElements.IsEmpty());
}

// The counters live on the archetype, so they outlast its chunks and the release of its drained slack.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::CountersSurviveDrainAndReclaim", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
	EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[0], 2), FTestFragment_SparseInt::StaticStruct());
	EntityManager->AddTagToEntity(Entities[2], FTestTag_A::StaticStruct());

	EntityManager->BatchDestroyEntities(Entities);
	const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype);
	INFO("Setup: the archetype is drained and its chunks are gone");
	REQUIRE(ArchetypeData.GetNumEntities() == 0);
	REQUIRE(ArchetypeData.GetChunkCount() == 0);
	const FMassEntityManager::FArchetypeReclaimResult ReclaimResult = EntityManager->ReclaimDrainedArchetypeSlack();
	INFO("Setup: the drained archetypes had their slack released");
	REQUIRE(ReclaimResult.ArchetypeCount > 0);

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
	const Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
	// REQUIRE: the checks below dereference the entries
	REQUIRE(SparseStats != nullptr);
	REQUIRE(TagStats != nullptr);
	CHECK(ToInt(SparseStats->NumAdds) == 2);
	CHECK(ToInt(TagStats->NumEntitiesGained) == 1);
}

// While the manager is processing, gathering, printing and resetting are all refused, and a refused reset leaves the counters intact.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::RefusedWhileProcessing", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 2, Entities);
	EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());

	// pre-populated, so an untouched output would not pass for an emptied one
	Debug::FElementStats StatsWhileProcessing = GatherStats(*EntityManager);
	INFO("Setup: the stats passed into the refused call are not empty");
	REQUIRE(StatsWhileProcessing.SparseElements.Num() == 1);

	bool bGathered = true;
	bool bPrinted = true;
	bool bReset = true;
	FStringOutputDevice Output;
	{
		// observed into locals and asserted once the scope is closed
		FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
		bGathered = FMassDebugger::GetElementStats(*EntityManager, StatsWhileProcessing);
		bPrinted = FMassDebugger::PrintElementStats(*EntityManager, Output);
		bReset = FMassDebugger::ResetElementStats(*EntityManager);
	}

	CHECK_FALSE(bGathered);
	INFO("A refused gather hands back empty stats");
	CHECK(StatsWhileProcessing.SparseElements.IsEmpty());
	CHECK_FALSE(bPrinted);
	INFO("A refused print says so instead of printing rows");
	CHECK(Output.Contains(TEXT("skipped, the entity manager is processing")));
	CHECK_FALSE(Output.Contains(TEXT("sparse ")));
	CHECK_FALSE(bReset);

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
	// REQUIRE: the check below dereferences the entry
	REQUIRE(SparseStats != nullptr);
	INFO("The refused reset cleared nothing");
	CHECK(ToInt(SparseStats->NumAdds) == 2);
}

// A reset zeroes the counters and restarts the frame count, while holders keep reflecting the current state.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::ResetClearsCounters", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
	EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
	EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
	EntityManager->AddTagToEntity(Entities[1], FTestTag_A::StaticStruct());

	const int32 NumFramesCoveredBefore = ToInt(GatherStats(*EntityManager).NumFramesCovered);
	const TGuardValue<uint64> FrameCounterGuard(GFrameCounter, GFrameCounter + 3);
	{
		const Debug::FElementStats Stats = GatherStats(*EntityManager);
		INFO("Setup: counters are non-zero before the reset");
		// REQUIRE: the check below dereferences the sparse entry
		REQUIRE(Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct()) != nullptr);
		CHECK(ToInt(Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct())->NumAdds) == 3);
		CHECK(Stats.FindRegularElement(FTestTag_A::StaticStruct()) != nullptr);
		INFO("The frames covered follow the frame counter");
		CHECK(ToInt(Stats.NumFramesCovered) == NumFramesCoveredBefore + 3);
	}

	const bool bReset = FMassDebugger::ResetElementStats(*EntityManager);
	CHECK(bReset);

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
	INFO("A sparse type that is still held keeps its row");
	// REQUIRE: the checks below dereference the entry
	REQUIRE(SparseStats != nullptr);
	CHECK(SparseStats->NumHolders == 2);
	CHECK(ToInt(SparseStats->NumAdds) == 0);
	CHECK(ToInt(SparseStats->NumRemoves) == 0);
	INFO("Regular rows come from recorded moves only, and those are gone");
	CHECK(Stats.RegularElements.IsEmpty());
	INFO("The frame count restarts at the reset");
	CHECK(ToInt(Stats.NumFramesCovered) == 0);
}

// Registered observers show up on the regular element's row, per operation.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::RegularObserversReported", "[Mass][ElementStats]")
{
	using namespace ElementStatsTest;
	REQUIRE(EntityManager);

	UMassLLTProcessorBase* ObserverProcessor = NewTestProcessor<UMassLLTProcessorBase>(EntityManager);
	ObserverProcessor->ForEachEntityChunkExecutionFunction = [](FMassExecutionContext&)
		{
		};
	EntityManager->GetObserverManager().AddObserverInstance(FTestTag_A::StaticStruct(), EMassObservedOperationFlags::AddElement, ObserverProcessor);

	const FMassEntityHandle Entity = EntityManager->CreateEntity(FloatsArchetype);
	EntityManager->AddTagToEntity(Entity, FTestTag_A::StaticStruct());

	const Debug::FElementStats Stats = GatherStats(*EntityManager);
	const Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
	// REQUIRE: the checks below dereference the entry
	REQUIRE(TagStats != nullptr);
	CHECK(TagStats->bHasAddObservers);
	CHECK_FALSE(TagStats->bHasRemoveObservers);
}

// Pins the row format mass.debug.PrintElementStats logs.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::ElementStats::PrintRowFormat", "[Mass][ElementStats]")
{
	REQUIRE(EntityManager);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);
	EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[0], 3), FTestFragment_SparseInt::StaticStruct());
	EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
	EntityManager->AddTagToEntity(Entities[3], FTestTag_A::StaticStruct());

	FStringOutputDevice Output;
	const bool bPrinted = FMassDebugger::PrintElementStats(*EntityManager, Output);
	CHECK(bPrinted);

	const FString ExpectedSparseRow = FString::Printf(
		TEXT("sparse %s: holders=2 adds=3 removes=1 creationAdds=0 storedInstances=2 archetypes=1 fullyPopulatedArchetypes=0")
		, *FTestFragment_SparseInt::StaticStruct()->GetName());
	const FString ExpectedRegularRow = FString::Printf(
		TEXT("regular %s: holders=1 gained=1 lost=0 archetypePairsDifferingOnlyByElement=1 addObservers=no removeObservers=no")
		, *FTestTag_A::StaticStruct()->GetName());
	INFO("Printed output: " << TCHAR_TO_UTF8(*Output));
	CHECK(Output.Contains(TEXT("sparseTypes=1 regularTypes=1")));
	CHECK(Output.Contains(ExpectedSparseRow));
	INFO("Two holders among the three entities left in the archetype after one moved out");
	CHECK(Output.Contains(TEXT("holders=2/3 fill=66.7% adds=3 removes=1 creationAdds=0")));
	CHECK(Output.Contains(ExpectedRegularRow));
	CHECK(Output.Contains(TEXT("moves without composition change: entities=0")));
	INFO("Sparse rows come with the reminder that holders and adds reconcile per type only");
	CHECK(Output.Contains(TEXT("compare them per type, not per archetype")));
}

} // namespace UE::Mass::LLT

#endif // WITH_MASSENTITY_DEBUG

UE_ENABLE_OPTIMIZATION_SHIP
