// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityMacros.h"
#include "HAL/Platform.h"
#if WITH_MASSENTITY_DEBUG
#include "Containers/Array.h"
#include "Mass/ArchetypeTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"
#endif // WITH_MASSENTITY_DEBUG

class UScriptStruct;

namespace UE::Mass::Debug
{
#if WITH_MASSENTITY_DEBUG
	/**
	 * Usage and estimated memory footprint of a single shared-fragment value instance across an entity manager.
	 * Captured on demand by FMassDebugger::GetSharedFragmentStats while the entity manager is not processing.
	 */
	struct FSharedFragmentValueStats
	{
		/** Valid only when the statistics were read, as a module unload can destroy the type afterwards. */
		const UScriptStruct* FragmentType = nullptr;
		/** Backing FStructSharedMemory payload address identifying this distinct shared value instance. */
		const void* ValueIdentity = nullptr;
		/** True for const shared fragments (FConstSharedStruct), false for mutable shared fragments (FSharedStruct). */
		bool bIsConst = false;
		/** True when owned by the entity manager's shared fragment container, false when only attached externally to chunks. */
		bool bIsHostedInContainer = false;
		/** Fixed UScriptStruct size in bytes (FragmentType->GetStructureSize()). */
		SIZE_T StructSizeBytes = 0;
		/** Estimated allocated bytes: FStructSharedMemory header + fixed struct + reflected dynamic containers. */
		SIZE_T EstimatedSizeBytes = 0;
		/** Active entities across all non-empty chunks referencing this value. */
		int32 NumEntities = 0;
		/** Non-empty chunks referencing this value. */
		int32 NumChunks = 0;
		/** Distinct archetypes holding at least one non-empty chunk referencing this value. */
		int32 NumArchetypes = 0;

		/** @return whether no live entity currently references this value */
		bool IsUnused() const
		{
			return NumEntities == 0;
		}

		/** @return whether this value serves at least one entity, up to MaxEntities */
		bool IsLowFanout(int32 MaxEntities) const
		{
			return NumEntities > 0 && NumEntities <= MaxEntities;
		}

		/** @return whether this value meets MinBytes while serving at most MaxEntities (including unused values) */
		bool IsOversizedLowFanout(SIZE_T MinBytes, int32 MaxEntities) const
		{
			return EstimatedSizeBytes >= MinBytes && NumEntities <= MaxEntities;
		}
	};

	/** Aggregated usage and fragmentation statistics for one shared or const-shared fragment type. */
	struct FSharedFragmentTypeStats
	{
		/** Valid only when the statistics were read, as a module unload can destroy the type afterwards. */
		const UScriptStruct* FragmentType = nullptr;
		bool bIsConst = false;
		/** Fixed UScriptStruct size in bytes. */
		SIZE_T StructSizeBytes = 0;
		/** Sum of EstimatedSizeBytes across all entries in Values. */
		SIZE_T TotalEstimatedValueBytes = 0;
		/** Container TypeToInstanceMap inner TArray allocation bytes for this type (0 if not hosted in container). */
		SIZE_T TypeMapArrayBytes = 0;
		/** Total distinct values observed (container-hosted plus any external live chunk values). */
		int32 NumValues = 0;
		/** Subset of NumValues with NumEntities == 0 (unused container entries, including template-referenced values before first spawn). */
		int32 NumUnusedValues = 0;
		/** Subset of NumValues with NumEntities == 1. */
		int32 NumSingleEntityValues = 0;
		/** Sum of NumEntities across Values. */
		int32 NumEntities = 0;
		/** Sum of NumChunks across Values. */
		int32 NumChunks = 0;
		/** Minimum entities behind any active (NumEntities > 0) value; 0 when no value is active. */
		int32 MinEntitiesPerActiveValue = 0;
		/** Maximum entities behind any active value; 0 when no value is active. */
		int32 MaxEntitiesPerActiveValue = 0;
		/** Average entities per active value; 0 when no value is active. */
		float AvgEntitiesPerActiveValue = 0.0f;
		/** Average non-empty chunks per active value; 0 when no value is active. */
		float AvgChunksPerActiveValue = 0.0f;
		/** Per-value breakdown, sorted by NumEntities ascending then EstimatedSizeBytes descending. */
		TArray<FSharedFragmentValueStats> Values;

		int32 CountLowFanoutValues(int32 MaxEntities) const
		{
			int32 Count = 0;
			for (const FSharedFragmentValueStats& Value : Values)
			{
				if (Value.IsLowFanout(MaxEntities))
				{
					++Count;
				}
			}
			return Count;
		}

		int32 CountOversizedLowFanoutValues(SIZE_T MinBytes, int32 MaxEntities) const
		{
			int32 Count = 0;
			for (const FSharedFragmentValueStats& Value : Values)
			{
				if (Value.IsOversizedLowFanout(MinBytes, MaxEntities))
				{
					++Count;
				}
			}
			return Count;
		}
	};

	/** Distinct live value count of one shared fragment type within a single archetype. */
	struct FSharedFragmentArchetypeTypeCardinality
	{
		/** Weak reference to the struct type so cached debugger UI data stays safe across module unloads. */
		TWeakObjectPtr<const UScriptStruct> FragmentType;
		/** Captured struct name for safe display even if the type is later unloaded. */
		FName FragmentName;
		bool bIsConst = false;
		/** Distinct non-empty-chunk values of this fragment type observed in the archetype. */
		int32 NumDistinctValues = 0;
	};

	/** Shared-fragment chunk occupancy and fragmentation statistics for one archetype. */
	struct FSharedFragmentArchetypeStats
	{
		FMassArchetypeHandle Archetype;
		int32 NumEntities = 0;
		int32 NumEntitiesPerChunk = 0;
		int32 NumChunks = 0;
		int32 NumNonEmptyChunks = 0;
		/** Distinct shared-fragment values hashes across non-empty chunks. */
		int32 NumValuesGroups = 0;
		/** Non-empty chunks hosting exactly one entity. */
		int32 NumSingleEntityChunks = 0;
		/** Ratio in [0, 1]: NumEntities / (NumNonEmptyChunks * NumEntitiesPerChunk). */
		float ActiveChunkOccupancy = 0.0f;
		SIZE_T ActiveChunksMemoryBytes = 0;
		SIZE_T WastedEntityMemoryBytes = 0;
		/** Per-fragment-type distinct value counts in this archetype, sorted descending by NumDistinctValues. */
		TArray<FSharedFragmentArchetypeTypeCardinality> FragmentCardinalities;
	};

	/** Shared-fragment usage and fragmentation snapshot of one entity manager, filled by FMassDebugger::GetSharedFragmentStats. */
	struct FSharedFragmentStats
	{
		/** Allocated bytes reported by ConstSharedFragmentsContainer.GetAllocatedSize(). */
		SIZE_T ConstSharedContainerAllocatedSize = 0;
		/** Allocated bytes reported by SharedFragmentsContainer.GetAllocatedSize(). */
		SIZE_T SharedContainerAllocatedSize = 0;
		/** Neutralized const shared fragment tombstones retained in the container after module unloads. */
		int32 NumNeutralizedConstValues = 0;
		/** Neutralized mutable shared fragment tombstones retained in the container after module unloads. */
		int32 NumNeutralizedSharedValues = 0;
		/** Per-type statistics, sorted with the most fragmented / highest-value-count types first. */
		TArray<FSharedFragmentTypeStats> Types;
		/** Non-empty archetypes carrying shared or const-shared fragments, sorted descending by WastedEntityMemoryBytes. */
		TArray<FSharedFragmentArchetypeStats> Archetypes;

		const FSharedFragmentTypeStats* FindType(const UScriptStruct* FragmentType, bool bIsConst) const
		{
			return Types.FindByPredicate([FragmentType, bIsConst](const FSharedFragmentTypeStats& Entry)
				{
					return Entry.FragmentType == FragmentType && Entry.bIsConst == bIsConst;
				});
		}
	};
#endif // WITH_MASSENTITY_DEBUG
} // namespace UE::Mass::Debug
