// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityMacros.h"
#include "HAL/Platform.h"
#if WITH_MASSENTITY_DEBUG
#include "Mass/ArchetypeTypes.h"
#include "Containers/Array.h"
#endif // WITH_MASSENTITY_DEBUG

#define UE_API MASSCORE_API

class UScriptStruct;

namespace UE::Mass::Debug
{
	/**
	 * RAII scope declaring that sparse elements the calling thread adds to entities are part of creating those entities.
	 * With WITH_MASSENTITY_DEBUG the element statistics record such additions as creation adds rather than as adds to live entities.
	 * Thread-local and counted, so scopes nest.
	 * Without WITH_MASSENTITY_DEBUG the scope does nothing.
	 */
	struct FScopedSparseElementCreation
	{
#if WITH_MASSENTITY_DEBUG
		UE_API FScopedSparseElementCreation();
		UE_API ~FScopedSparseElementCreation();
#else
		FScopedSparseElementCreation()
		{
		}
#endif // WITH_MASSENTITY_DEBUG

		FScopedSparseElementCreation(const FScopedSparseElementCreation&) = delete;
		FScopedSparseElementCreation(FScopedSparseElementCreation&&) = delete;
		FScopedSparseElementCreation& operator=(const FScopedSparseElementCreation&) = delete;
		FScopedSparseElementCreation& operator=(FScopedSparseElementCreation&&) = delete;
	};

#if WITH_MASSENTITY_DEBUG
	/**
	 * One archetype's share of a sparse element type's statistics.
	 * Holders follow an entity to the archetype it moves to, while adds and removes stay with the archetype they happened in,
	 * so the two reconcile per element type (FSparseElementStats) and not per archetype.
	 */
	struct FSparseElementArchetypeStats
	{
		FMassArchetypeHandle Archetype;
		/** Entities of Archetype holding the element when the statistics were read. */
		int32 NumHolders = 0;
		/** Entities of Archetype when the statistics were read. */
		int32 NumEntities = 0;
		/** Additions made outside entity creation, to entities that did not hold the element. */
		uint64 NumAdds = 0;
		/** Removals from entities that lived on, which excludes elements dropped by entity destruction. */
		uint64 NumRemoves = 0;
		/** Additions made under FScopedSparseElementCreation or while a creation context was alive, on any entity. */
		uint64 NumCreationAdds = 0;

		/** @return whether every entity of Archetype holds the element, which is what a regular element would look like */
		bool IsFullyPopulated() const
		{
			return NumEntities > 0 && NumHolders == NumEntities;
		}
	};

	/** Statistics of one sparse element type across an entity manager. */
	struct FSparseElementStats
	{
		/** Valid only when the statistics were read, as a module unload can destroy the type afterwards. */
		const UScriptStruct* ElementType = nullptr;
		/** Sums of the per-archetype values in Archetypes. */
		int32 NumHolders = 0;
		uint64 NumAdds = 0;
		uint64 NumRemoves = 0;
		uint64 NumCreationAdds = 0;
		/** Instances in the sparse elements storage, always 0 for sparse tags as they have no storage. */
		uint32 NumStoredInstances = 0;
		/** Archetypes that hold the element now or recorded an addition or removal of it. */
		TArray<FSparseElementArchetypeStats> Archetypes;
	};

	/** Statistics of one regular (archetype composition) element type across an entity manager. */
	struct FRegularElementStats
	{
		/** Valid only when the statistics were read, as a module unload can destroy the type afterwards. */
		const UScriptStruct* ElementType = nullptr;
		/** Entities in archetypes whose composition contains the element, when the statistics were read. */
		int32 NumHolders = 0;
		/** Entities moved from an archetype without the element into one with it. */
		uint64 NumEntitiesGained = 0;
		/** Entities moved from an archetype with the element into one without it. */
		uint64 NumEntitiesLost = 0;
		/** Ordered archetype pairs entities moved between whose compositions differ by this element alone. */
		int32 NumArchetypePairsDifferingOnlyByElement = 0;
		/** Whether an observer is registered for the element being added or removed, respectively. */
		bool bHasAddObservers = false;
		bool bHasRemoveObservers = false;
	};

	/** Element statistics of one entity manager, as filled by FMassDebugger::GetElementStats. */
	struct FElementStats
	{
		/** Sparse element types held by any entity or with any recorded addition or removal, most churned first. */
		TArray<FSparseElementStats> SparseElements;
		/** Regular element types gained or lost by any recorded move between archetypes, most churned first. */
		TArray<FRegularElementStats> RegularElements;
		/** Entities moved between archetypes of identical composition, e.g. between archetype groups. */
		uint64 NumEntitiesMovedWithoutCompositionChange = 0;
		/** Frames since the statistics started accumulating: since the manager's first archetype was created, or since the last reset. */
		uint64 NumFramesCovered = 0;

		/** @return the entry for ElementType, null when the type has no sparse statistics */
		const FSparseElementStats* FindSparseElement(const UScriptStruct* ElementType) const
		{
			return SparseElements.FindByPredicate([ElementType](const FSparseElementStats& Stats)
				{
					return Stats.ElementType == ElementType;
				});
		}

		/** @return the entry for ElementType, null when no recorded move gained or lost the type */
		const FRegularElementStats* FindRegularElement(const UScriptStruct* ElementType) const
		{
			return RegularElements.FindByPredicate([ElementType](const FRegularElementStats& Stats)
				{
					return Stats.ElementType == ElementType;
				});
		}
	};
#endif // WITH_MASSENTITY_DEBUG
} // namespace UE::Mass::Debug

#undef UE_API
