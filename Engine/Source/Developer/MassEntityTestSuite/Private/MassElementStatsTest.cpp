// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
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

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

// The statistics only exist with WITH_MASSENTITY_DEBUG, so the tests are not registered without it.
#if WITH_MASSENTITY_DEBUG

namespace FMassElementStatsTest
{

/** Narrows the uint64 counters to int32, which keeps the comparisons and the failure output free of sign and width conversions. */
static int32 ToInt(const uint64 Value)
{
	return IntCastChecked<int32>(Value);
}

// Adds to and removes from live entities are counted per sparse type, and holders reflect the current state.
struct FElementStats_SparseAddsAndRemovesCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);

		for (int32 EntityIndex = 0; EntityIndex < 3; ++EntityIndex)
		{
			FStructView _ = EntityManager->AddSparseElementToEntity(Entities[EntityIndex], FTestFragment_SparseInt::StaticStruct());
		}
		EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);

		AITEST_EQUAL("Each add to an entity that did not hold the element counts once", ToInt(SparseStats->NumAdds), 3);
		AITEST_EQUAL("The remove from a holder counts once", ToInt(SparseStats->NumRemoves), 1);
		AITEST_EQUAL("Adds to entities that existed already are not creation adds", ToInt(SparseStats->NumCreationAdds), 0);
		AITEST_EQUAL("Holders are the entities holding the element now", SparseStats->NumHolders, 2);
		AITEST_EQUAL("A sparse fragment has one stored instance per holder", ToInt(SparseStats->NumStoredInstances), 2);

		AITEST_EQUAL("Only the archetype hosting the entities has a row", SparseStats->Archetypes.Num(), 1);
		const UE::Mass::Debug::FSparseElementArchetypeStats& ArchetypeStats = SparseStats->Archetypes[0];
		AITEST_TRUE("The row names the hosting archetype", ArchetypeStats.Archetype == FloatsArchetype);
		AITEST_EQUAL("Holders in the archetype", ArchetypeStats.NumHolders, 2);
		AITEST_EQUAL("Entities in the archetype", ArchetypeStats.NumEntities, 4);
		AITEST_FALSE("Two holders out of four entities is not a fully populated archetype", ArchetypeStats.IsFullyPopulated());
		AITEST_TRUE("No entity moved between archetypes, so there are no regular element rows", Stats.RegularElements.IsEmpty());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseAddsAndRemovesCounted, "System.Mass.ElementStats.SparseAddsAndRemovesCounted");

// Re-adding an element an entity holds and removing one it does not hold leave the counters alone, on the single and batch paths.
struct FElementStats_SparseRedundantOperationsNotCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);

		for (int32 AddIndex = 0; AddIndex < 2; ++AddIndex)
		{
			FStructView _ = EntityManager->AddSparseElementToEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
		}
		EntityManager->RemoveSparseElementFromEntity(Entities[1], FTestFragment_SparseInt::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("The second add to the same entity is not counted", ToInt(SparseStats->NumAdds), 1);
			AITEST_EQUAL("Removing from an entity that does not hold the element is not counted", ToInt(SparseStats->NumRemoves), 0);
		}

		// the batch covers all four entities, one of which holds the element already
		EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Setup: every entity holds the element after the batch add", SparseStats->NumHolders, 4);
			AITEST_EQUAL("The batch add counts the three entities that did not hold the element, on top of the earlier single add"
				, ToInt(SparseStats->NumAdds), 4);
		}

		EntityManager->RemoveSparseElementFromEntity(Entities[3], FTestFragment_SparseInt::StaticStruct());
		// the batch covers all four entities, one of which no longer holds the element
		EntityManager->BatchRemoveElementFromEntities(Entities, FTestFragment_SparseInt::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Setup: no entity holds the element after the batch remove", SparseStats->NumHolders, 0);
			AITEST_EQUAL("The batch remove counts the three remaining holders, on top of the single remove", ToInt(SparseStats->NumRemoves), 4);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseRedundantOperationsNotCounted, "System.Mass.ElementStats.SparseRedundantOperationsNotCounted");

// Sparse tags have no storage pool but are counted like sparse fragments.
struct FElementStats_SparseTagsCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);

		EntityManager->BatchAddElementToEntities(Entities, FTestTag_SparseA::StaticStruct());
		EntityManager->RemoveSparseElementFromEntity(Entities[2], FTestTag_SparseA::StaticStruct());

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
		AITEST_NOT_NULL("The sparse tag has a row", SparseStats);

		AITEST_EQUAL("Adds of the sparse tag", ToInt(SparseStats->NumAdds), 3);
		AITEST_EQUAL("Removes of the sparse tag", ToInt(SparseStats->NumRemoves), 1);
		AITEST_EQUAL("Holders of the sparse tag", SparseStats->NumHolders, 2);
		AITEST_EQUAL("Tags have no instances in the sparse elements storage", ToInt(SparseStats->NumStoredInstances), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseTagsCounted, "System.Mass.ElementStats.SparseTagsCounted");

// Sparse elements an entity is created with count as creation adds, once each, and never as adds to a live entity.
struct FElementStats_SparseCreationAddsCountedSeparately : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle BuilderEntity;
		{
			UE::Mass::FEntityBuilder Builder(*EntityManager.Get());
			Builder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Float>()
				.Add<FTestFragment_SparseInt>(7)
				.Add<FTestTag_SparseA>();
			BuilderEntity = Builder.Commit();
		}
		AITEST_TRUE("Setup: the builder created the entity synchronously", EntityManager->IsEntityActive(BuilderEntity));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			const UE::Mass::Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", FragmentStats);
			AITEST_NOT_NULL("The sparse tag has a row", TagStats);
			AITEST_EQUAL("The builder sets the fragment's value and then adds its sparse composition; the element is counted once"
				, ToInt(FragmentStats->NumCreationAdds), 1);
			AITEST_EQUAL("The builder's fragment is not an add to a live entity", ToInt(FragmentStats->NumAdds), 0);
			AITEST_EQUAL("The builder's tag is a creation add", ToInt(TagStats->NumCreationAdds), 1);
			AITEST_EQUAL("The builder's tag is not an add to a live entity", ToInt(TagStats->NumAdds), 0);
		}

		const FMassEntityHandle CommandEntity = EntityManager->ReserveEntity();
		EntityManager->Defer().PushCommand<FMassCommandBuildEntity>(CommandEntity, FTestFragment_Float(1.f), FTestFragment_SparseInt(3)
			, FTestTag_SparseA());
		EntityManager->FlushCommands();
		AITEST_TRUE("Setup: the build command created the entity", EntityManager->IsEntityActive(CommandEntity));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			const UE::Mass::Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", FragmentStats);
			AITEST_NOT_NULL("The sparse tag has a row", TagStats);
			AITEST_EQUAL("The build command's sparse fragment is a creation add as well", ToInt(FragmentStats->NumCreationAdds), 2);
			AITEST_EQUAL("The build command's fragment is not an add to a live entity", ToInt(FragmentStats->NumAdds), 0);
			AITEST_EQUAL("Both created entities hold the fragment", FragmentStats->NumHolders, 2);
			AITEST_EQUAL("The build command adds the sparse tag itself, after the batch build that sets the fragment values"
				, ToInt(TagStats->NumCreationAdds), 2);
			AITEST_EQUAL("The build command's tag is not an add to a live entity", ToInt(TagStats->NumAdds), 0);
		}

		const FMassEntityHandle SharedCommandEntity = EntityManager->ReserveEntity();
		EntityManager->Defer().PushCommand<FMassCommandBuildEntityWithSharedFragments<FMassArchetypeSharedFragmentValues, FTestFragment_Float
			, FTestFragment_SparseInt, FTestTag_SparseA>>(SharedCommandEntity, FMassArchetypeSharedFragmentValues(), FTestFragment_Float(1.f)
			, FTestFragment_SparseInt(5), FTestTag_SparseA());
		EntityManager->FlushCommands();
		AITEST_TRUE("Setup: the build command with shared fragments created the entity", EntityManager->IsEntityActive(SharedCommandEntity));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* FragmentStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			const UE::Mass::Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseA::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", FragmentStats);
			AITEST_NOT_NULL("The sparse tag has a row", TagStats);
			AITEST_EQUAL("The shared-fragments build command's sparse fragment is a creation add", ToInt(FragmentStats->NumCreationAdds), 3);
			AITEST_EQUAL("The shared-fragments build command's fragment is not an add to a live entity", ToInt(FragmentStats->NumAdds), 0);
			AITEST_EQUAL("The shared-fragments build command's sparse tag is a creation add", ToInt(TagStats->NumCreationAdds), 3);
			AITEST_EQUAL("The shared-fragments build command's tag is not an add to a live entity", ToInt(TagStats->NumAdds), 0);
		}

		// an add to an entity that exists, after both creation paths ran, must not inherit their classification
		FStructView _ = EntityManager->AddSparseElementToEntity(BuilderEntity, FTestTag_SparseB::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* TagStats = Stats.FindSparseElement(FTestTag_SparseB::StaticStruct());
			AITEST_NOT_NULL("The second sparse tag has a row", TagStats);
			AITEST_EQUAL("The add to the existing entity is an add", ToInt(TagStats->NumAdds), 1);
			AITEST_EQUAL("The add to the existing entity is not a creation add", ToInt(TagStats->NumCreationAdds), 0);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseCreationAddsCountedSeparately, "System.Mass.ElementStats.SparseCreationAddsCountedSeparately");

// Sparse fragment values set while a creation context is alive count as creation adds, and the same calls without one count as adds.
struct FElementStats_SparseValuesSetDuringCreationAreCreationAdds : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const TArray<FInstancedStruct> Values = { FInstancedStruct::Make(FTestFragment_SparseInt(3)) };

		{
			// held the way a spawner holds it: create, then set the initial values
			TArray<FMassEntityHandle> Created;
			const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext
				= EntityManager->BatchCreateEntities(FloatsArchetype, 4, Created);
			AITEST_TRUE("Setup: the creation context is alive", EntityManager->IsDuringEntityCreation());

			EntityManager->BatchSetEntityFragmentValues(
				FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Created[0], 3), FMassArchetypeEntityCollection::NoDuplicates)
				, MakeConstArrayView(Values));
			EntityManager->SetEntityFragmentValues(Created[3], MakeConstArrayView(Values));
		}
		AITEST_FALSE("Setup: the creation context is released", EntityManager->IsDuringEntityCreation());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Values set while the creation context is alive are creation adds, on the batch and the single path"
				, ToInt(SparseStats->NumCreationAdds), 4);
			AITEST_EQUAL("Values set while the creation context is alive are not adds to live entities", ToInt(SparseStats->NumAdds), 0);
		}

		// the context returned here is dropped at once, so the entities are live by the time the values are set
		TArray<FMassEntityHandle> Live;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Live);
		EntityManager->BatchSetEntityFragmentValues(
			FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Live[0], 2), FMassArchetypeEntityCollection::NoDuplicates)
			, MakeConstArrayView(Values));
		EntityManager->SetEntityFragmentValues(Live[2], MakeConstArrayView(Values));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Values set without a creation context are adds to live entities", ToInt(SparseStats->NumAdds), 3);
			AITEST_EQUAL("The later adds leave the creation adds alone", ToInt(SparseStats->NumCreationAdds), 4);
			AITEST_EQUAL("Every entity holds the fragment", SparseStats->NumHolders, 7);
		}

		// the range covers two holders and no one else
		EntityManager->BatchSetEntityFragmentValues(
			FMassArchetypeEntityCollection(FloatsArchetype, MakeArrayView(&Live[0], 2), FMassArchetypeEntityCollection::NoDuplicates)
			, MakeConstArrayView(Values));
		EntityManager->SetEntityFragmentValues(Live[2], MakeConstArrayView(Values));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Setting the value again on entities that hold the element is not counted", ToInt(SparseStats->NumAdds), 3);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseValuesSetDuringCreationAreCreationAdds
	, "System.Mass.ElementStats.SparseValuesSetDuringCreationAreCreationAdds");

// Sparse elements added while a creation context is alive count as creation adds on every add path, and the same calls without one count as adds.
struct FElementStats_SparseElementsAddedDuringCreationAreCreationAdds : FEntityTestBase
{
	/**
	 * Takes eight entities: one each for the single add, the bit set add, the batch add and the generic element add,
	 * and two each for the batch add with instances and the batch add of fragment instances.
	 */
	void AddOnEveryPath(TConstArrayView<FMassEntityHandle> Entities)
	{
		FStructView _ = EntityManager->AddSparseElementToEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddSparseElementsToEntity(Entities[1], FMassElementBitSet(FTestFragment_SparseInt::StaticStruct()));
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
	}

	virtual bool InstantTest() override
	{
		{
			TArray<FMassEntityHandle> Created;
			const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext
				= EntityManager->BatchCreateEntities(FloatsArchetype, 8, Created);
			AITEST_TRUE("Setup: the creation context is alive", EntityManager->IsDuringEntityCreation());

			AddOnEveryPath(Created);
		}
		AITEST_FALSE("Setup: the creation context is released", EntityManager->IsDuringEntityCreation());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Elements added while the creation context is alive are creation adds on every add path"
				, ToInt(SparseStats->NumCreationAdds), 8);
			AITEST_EQUAL("Elements added while the creation context is alive are not adds to live entities", ToInt(SparseStats->NumAdds), 0);
		}

		// the context returned here is dropped at once, so the entities are live by the time the elements are added
		TArray<FMassEntityHandle> Live;
		EntityManager->BatchCreateEntities(FloatsArchetype, 8, Live);
		AddOnEveryPath(Live);
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Elements added without a creation context are adds to live entities", ToInt(SparseStats->NumAdds), 8);
			AITEST_EQUAL("The later adds leave the creation adds alone", ToInt(SparseStats->NumCreationAdds), 8);
			AITEST_EQUAL("Every entity holds the fragment", SparseStats->NumHolders, 16);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseElementsAddedDuringCreationAreCreationAdds
	, "System.Mass.ElementStats.SparseElementsAddedDuringCreationAreCreationAdds");

// Destroying a holder drops its sparse elements without counting a remove.
struct FElementStats_SparseDestructionNotCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
		EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());

		EntityManager->DestroyEntity(Entities[0]);
		EntityManager->BatchDestroyEntities(MakeArrayView(&Entities[1], 2));

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		AITEST_NOT_NULL("A type with recorded adds keeps its row after the last holder is gone", SparseStats);

		AITEST_EQUAL("Setup: the destroyed entities were the only holders", SparseStats->NumHolders, 0);
		AITEST_EQUAL("The adds recorded before the destruction", ToInt(SparseStats->NumAdds), 3);
		AITEST_EQUAL("Neither the single nor the batch destroy counts as a remove", ToInt(SparseStats->NumRemoves), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseDestructionNotCounted, "System.Mass.ElementStats.SparseDestructionNotCounted");

// An archetype whose every entity holds a sparse element is reported as fully populated, and stops being so with the first non-holder.
struct FElementStats_SparseFullyPopulatedArchetypeFlagged : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
		EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Only the archetype hosting the entities has a row", SparseStats->Archetypes.Num(), 1);
			AITEST_EQUAL("Holders in the archetype", SparseStats->Archetypes[0].NumHolders, 3);
			AITEST_EQUAL("Entities in the archetype", SparseStats->Archetypes[0].NumEntities, 3);
			AITEST_TRUE("Every entity holding the element makes the archetype fully populated", SparseStats->Archetypes[0].IsFullyPopulated());
		}

		const FMassEntityHandle NonHolder = EntityManager->CreateEntity(FloatsArchetype);
		AITEST_TRUE("Setup: the archetype gained an entity without the element", EntityManager->IsEntityActive(NonHolder));
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
			AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
			AITEST_EQUAL("Only the archetype hosting the entities has a row", SparseStats->Archetypes.Num(), 1);
			AITEST_EQUAL("Entities in the archetype", SparseStats->Archetypes[0].NumEntities, 4);
			AITEST_FALSE("One non-holder ends the fully populated state", SparseStats->Archetypes[0].IsFullyPopulated());
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_SparseFullyPopulatedArchetypeFlagged, "System.Mass.ElementStats.SparseFullyPopulatedArchetypeFlagged");

// Moves between archetypes are attributed to the element types the two compositions differ by, per entity moved.
struct FElementStats_RegularGainedAndLostCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 5, Entities);

		EntityManager->AddTagToEntity(Entities[0], FTestTag_A::StaticStruct());
		EntityManager->AddTagToEntity(Entities[1], FTestTag_A::StaticStruct());
		EntityManager->RemoveTagFromEntity(Entities[0], FTestTag_A::StaticStruct());
		// one batch move of three entities
		EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[2], 3), FTestTag_A::StaticStruct());
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
			AITEST_NOT_NULL("The tag has a row", TagStats);
			AITEST_EQUAL("Two single moves and one batch move of three entities gained the tag", ToInt(TagStats->NumEntitiesGained), 5);
			AITEST_EQUAL("One entity lost the tag", ToInt(TagStats->NumEntitiesLost), 1);
			AITEST_EQUAL("Holders are the entities in archetypes with the tag now", TagStats->NumHolders, 4);
			AITEST_EQUAL("Entities moved both ways between the two archetypes that differ by the tag alone: two ordered pairs"
				, TagStats->NumArchetypePairsDifferingOnlyByElement, 2);
			AITEST_FALSE("No add observer is registered for the tag", TagStats->bHasAddObservers);
			AITEST_FALSE("No remove observer is registered for the tag", TagStats->bHasRemoveObservers);
			AITEST_NULL("An element present on both sides of every move has no row", Stats.FindRegularElement(FTestFragment_Float::StaticStruct()));
			AITEST_EQUAL("Every move changed the composition", ToInt(Stats.NumEntitiesMovedWithoutCompositionChange), 0);
		}

		// with Entities[0] back in FloatsArchetype, this move differs by two types at once
		EntityManager->MoveEntityToAnotherArchetype(Entities[0], IntsArchetype);
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			const UE::Mass::Debug::FRegularElementStats* FloatStats = Stats.FindRegularElement(FTestFragment_Float::StaticStruct());
			const UE::Mass::Debug::FRegularElementStats* IntStats = Stats.FindRegularElement(FTestFragment_Int::StaticStruct());
			AITEST_NOT_NULL("The float fragment has a row", FloatStats);
			AITEST_NOT_NULL("The int fragment has a row", IntStats);
			AITEST_EQUAL("The moved entity lost the float fragment", ToInt(FloatStats->NumEntitiesLost), 1);
			AITEST_EQUAL("No entity gained the float fragment", ToInt(FloatStats->NumEntitiesGained), 0);
			AITEST_EQUAL("The moved entity gained the int fragment", ToInt(IntStats->NumEntitiesGained), 1);
			AITEST_EQUAL("No entity lost the int fragment", ToInt(IntStats->NumEntitiesLost), 0);
			AITEST_EQUAL("A move differing by two types is not a single-element pair for the float fragment"
				, FloatStats->NumArchetypePairsDifferingOnlyByElement, 0);
			AITEST_EQUAL("A move differing by two types is not a single-element pair for the int fragment"
				, IntStats->NumArchetypePairsDifferingOnlyByElement, 0);
			AITEST_EQUAL("Holders of the float fragment", FloatStats->NumHolders, 4);
			AITEST_EQUAL("Holders of the int fragment", IntStats->NumHolders, 1);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_RegularGainedAndLostCounted, "System.Mass.ElementStats.RegularGainedAndLostCounted");

// A move between archetypes of identical composition, here into an archetype group, is reported on its own and against no element type.
struct FElementStats_MovesWithoutCompositionChangeCounted : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

		const UE::Mass::FArchetypeGroupType GroupType = EntityManager->FindOrAddArchetypeGroupType(TEXT("ElementStatsTestGroup"));
		EntityManager->BatchGroupEntities(UE::Mass::FArchetypeGroupHandle(GroupType, 1), Entities);
		AITEST_TRUE("Setup: grouping moved the entities out of the ungrouped archetype"
			, EntityManager->GetArchetypeForEntity(Entities[0]) != IntsArchetype);

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		AITEST_EQUAL("The three grouped entities moved without a composition change", ToInt(Stats.NumEntitiesMovedWithoutCompositionChange), 3);
		AITEST_TRUE("A move without a composition change is attributed to no element type", Stats.RegularElements.IsEmpty());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_MovesWithoutCompositionChangeCounted, "System.Mass.ElementStats.MovesWithoutCompositionChangeCounted");

// The counters live on the archetype, so they outlast its chunks and the release of its drained slack.
struct FElementStats_CountersSurviveDrainAndReclaim : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
		EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[0], 2), FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddTagToEntity(Entities[2], FTestTag_A::StaticStruct());

		EntityManager->BatchDestroyEntities(Entities);
		const FMassArchetypeData& ArchetypeData = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype);
		AITEST_EQUAL("Setup: the archetype is drained", ArchetypeData.GetNumEntities(), 0);
		AITEST_EQUAL("Setup: the archetype's chunks are gone", ArchetypeData.GetChunkCount(), 0);
		const FMassEntityManager::FArchetypeReclaimResult ReclaimResult = EntityManager->ReclaimDrainedArchetypeSlack();
		AITEST_TRUE("Setup: the drained archetypes had their slack released", ReclaimResult.ArchetypeCount > 0);

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		const UE::Mass::Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
		AITEST_NOT_NULL("The sparse fragment keeps its row", SparseStats);
		AITEST_NOT_NULL("The tag keeps its row", TagStats);
		AITEST_EQUAL("The sparse adds outlast the archetype's chunks", ToInt(SparseStats->NumAdds), 2);
		AITEST_EQUAL("The recorded move outlasts the archetype's chunks", ToInt(TagStats->NumEntitiesGained), 1);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_CountersSurviveDrainAndReclaim, "System.Mass.ElementStats.CountersSurviveDrainAndReclaim");

// While the manager is processing, gathering, printing and resetting are all refused, and a refused reset leaves the counters intact.
struct FElementStats_RefusedWhileProcessing : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 2, Entities);
		EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());

		// pre-populated, so an untouched output would not pass for an emptied one
		UE::Mass::Debug::FElementStats StatsWhileProcessing;
		AITEST_TRUE("Gathering element stats outside processing is not refused"
			, FMassDebugger::GetElementStats(*EntityManager, StatsWhileProcessing));
		AITEST_EQUAL("Setup: the stats passed into the refused call are not empty", StatsWhileProcessing.SparseElements.Num(), 1);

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

		AITEST_FALSE("Gathering is refused while processing", bGathered);
		AITEST_TRUE("A refused gather hands back empty stats", StatsWhileProcessing.SparseElements.IsEmpty());
		AITEST_FALSE("Printing is refused while processing", bPrinted);
		AITEST_TRUE("A refused print says so", Output.Contains(TEXT("skipped, the entity manager is processing")));
		AITEST_FALSE("A refused print logs no rows", Output.Contains(TEXT("sparse ")));
		AITEST_FALSE("Resetting is refused while processing", bReset);

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		AITEST_NOT_NULL("The sparse fragment has a row", SparseStats);
		AITEST_EQUAL("The refused reset cleared nothing", ToInt(SparseStats->NumAdds), 2);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_RefusedWhileProcessing, "System.Mass.ElementStats.RefusedWhileProcessing");

// A reset zeroes the counters and restarts the frame count, while holders keep reflecting the current state.
struct FElementStats_ResetClearsCounters : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 3, Entities);
		EntityManager->BatchAddElementToEntities(Entities, FTestFragment_SparseInt::StaticStruct());
		EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddTagToEntity(Entities[1], FTestTag_A::StaticStruct());

		UE::Mass::Debug::FElementStats StatsBefore;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, StatsBefore));
		const int32 NumFramesCoveredBefore = ToInt(StatsBefore.NumFramesCovered);

		const TGuardValue<uint64> FrameCounterGuard(GFrameCounter, GFrameCounter + 3);
		{
			UE::Mass::Debug::FElementStats Stats;
			AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
			AITEST_NOT_NULL("Setup: the sparse fragment has a row before the reset"
				, Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct()));
			AITEST_EQUAL("Setup: counters are non-zero before the reset"
				, ToInt(Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct())->NumAdds), 3);
			AITEST_NOT_NULL("Setup: the tag has a row before the reset", Stats.FindRegularElement(FTestTag_A::StaticStruct()));
			AITEST_EQUAL("The frames covered follow the frame counter", ToInt(Stats.NumFramesCovered), NumFramesCoveredBefore + 3);
		}

		AITEST_TRUE("Resetting outside processing is not refused", FMassDebugger::ResetElementStats(*EntityManager));

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FSparseElementStats* SparseStats = Stats.FindSparseElement(FTestFragment_SparseInt::StaticStruct());
		AITEST_NOT_NULL("A sparse type that is still held keeps its row", SparseStats);
		AITEST_EQUAL("Holders reflect the current state", SparseStats->NumHolders, 2);
		AITEST_EQUAL("The reset zeroed the adds", ToInt(SparseStats->NumAdds), 0);
		AITEST_EQUAL("The reset zeroed the removes", ToInt(SparseStats->NumRemoves), 0);
		AITEST_TRUE("Regular rows come from recorded moves only, and those are gone", Stats.RegularElements.IsEmpty());
		AITEST_EQUAL("The frame count restarts at the reset", ToInt(Stats.NumFramesCovered), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_ResetClearsCounters, "System.Mass.ElementStats.ResetClearsCounters");

// Registered observers show up on the regular element's row, per operation.
struct FElementStats_RegularObserversReported : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		UMassTestProcessorBase* ObserverProcessor = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
		ObserverProcessor->ForEachEntityChunkExecutionFunction = [](FMassExecutionContext&)
			{
			};
		EntityManager->GetObserverManager().AddObserverInstance(FTestTag_A::StaticStruct(), EMassObservedOperationFlags::AddElement
			, ObserverProcessor);

		const FMassEntityHandle Entity = EntityManager->CreateEntity(FloatsArchetype);
		EntityManager->AddTagToEntity(Entity, FTestTag_A::StaticStruct());

		UE::Mass::Debug::FElementStats Stats;
		AITEST_TRUE("Gathering element stats outside processing is not refused", FMassDebugger::GetElementStats(*EntityManager, Stats));
		const UE::Mass::Debug::FRegularElementStats* TagStats = Stats.FindRegularElement(FTestTag_A::StaticStruct());
		AITEST_NOT_NULL("The tag has a row", TagStats);
		AITEST_TRUE("The registered add observer is reported", TagStats->bHasAddObservers);
		AITEST_FALSE("No remove observer is registered", TagStats->bHasRemoveObservers);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_RegularObserversReported, "System.Mass.ElementStats.RegularObserversReported");

// Pins the row format mass.debug.PrintElementStats logs.
struct FElementStats_PrintRowFormat : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		TArray<FMassEntityHandle> Entities;
		EntityManager->BatchCreateEntities(FloatsArchetype, 4, Entities);
		EntityManager->BatchAddElementToEntities(MakeArrayView(&Entities[0], 3), FTestFragment_SparseInt::StaticStruct());
		EntityManager->RemoveSparseElementFromEntity(Entities[0], FTestFragment_SparseInt::StaticStruct());
		EntityManager->AddTagToEntity(Entities[3], FTestTag_A::StaticStruct());

		FStringOutputDevice Output;
		AITEST_TRUE("Printing outside processing is not refused", FMassDebugger::PrintElementStats(*EntityManager, Output));

		const FString ExpectedSparseRow = FString::Printf(
			TEXT("sparse %s: holders=2 adds=3 removes=1 creationAdds=0 storedInstances=2 archetypes=1 fullyPopulatedArchetypes=0")
			, *FTestFragment_SparseInt::StaticStruct()->GetName());
		const FString ExpectedRegularRow = FString::Printf(
			TEXT("regular %s: holders=1 gained=1 lost=0 archetypePairsDifferingOnlyByElement=1 addObservers=no removeObservers=no")
			, *FTestTag_A::StaticStruct()->GetName());
		AITEST_INFO(FString::Printf(TEXT("Printed output: %s"), *Output));
		AITEST_TRUE("The header counts the element types", Output.Contains(TEXT("sparseTypes=1 regularTypes=1")));
		AITEST_TRUE("The sparse element row", Output.Contains(ExpectedSparseRow));
		AITEST_TRUE("The archetype row: two holders among the three entities left in the archetype after one moved out"
			, Output.Contains(TEXT("holders=2/3 fill=66.7% adds=3 removes=1 creationAdds=0")));
		AITEST_TRUE("The regular element row", Output.Contains(ExpectedRegularRow));
		AITEST_TRUE("The row for moves without a composition change", Output.Contains(TEXT("moves without composition change: entities=0")));
		AITEST_TRUE("Sparse rows come with the reminder that holders and adds reconcile per type only"
			, Output.Contains(TEXT("compare them per type, not per archetype")));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FElementStats_PrintRowFormat, "System.Mass.ElementStats.PrintRowFormat");

} // namespace FMassElementStatsTest

#endif // WITH_MASSENTITY_DEBUG

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
