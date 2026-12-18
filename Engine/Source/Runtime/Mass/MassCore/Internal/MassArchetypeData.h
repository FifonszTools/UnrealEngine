// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityHandle.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/ArchetypeGroup.h"
#include "Mass/EntityTrace.h"
#include "Misc/MTTransactionallySafeAccessDetector.h"
#include "Mass/Requirements.h"
#include "Mass/SparseElementsStorage.h"
#include "MassProcessingThreadMark.h"
#include "HAL/LowLevelMemTracker.h"

#define UE_API MASSCORE_API

#if UE_MASS_TRACE_ENABLED
#include <atomic>
#endif

struct FMassEntityQuery;
struct FMassEntityManager;
struct FMassExecutionContext;
class FOutputDevice;
struct FMassArchetypeEntityCollection;
struct FMassFragmentRequirementDescription;
struct FMassFragmentRequirements;
namespace UE::Mass
{
	struct FProcessingWindowState;
	struct FSparseElementsStorage;
	struct FChunkSparseElements;

	UE_API uint32 SanitizeChunkMemorySize(const uint32 InChunkMemorySize, const bool bLogMismatch = true);

	struct FChunkSparseElements
	{
		FChunkSparseElements() = default;
		FChunkSparseElements(const uint32 NumEntitiesPerChunk)
		{
			Init(NumEntitiesPerChunk);
		}

		void Init(const uint32 NumEntitiesPerChunk)
		{
			PerEntityElements.AddDefaulted(NumEntitiesPerChunk);
		}

		/** Outcome of adding one element type to, or removing it from, entities of a chunk. */
		struct FPresenceChange
		{
			/** Entities whose own presence of the element type changed, which excludes entities already in the requested state. */
			int32 NumEntities = 0;
			/** Whether SparseElementsPresent has been modified: the chunk gained its first or lost its last instance of the element type. */
			bool bChunkPresenceChanged = false;
#if WITH_MASSENTITY_DEBUG
			/** The element type's index in FMassElementBitSet, so the element statistics do not look it up again. */
			int32 DebugTypeIndex = INDEX_NONE;
#endif // WITH_MASSENTITY_DEBUG
		};

		/**
		 * Marks the entity as holding ElementType.
		 * @return NumEntities is 1 when the entity did not hold ElementType before, 0 otherwise.
		 *	bChunkPresenceChanged is true when this is the chunk's first instance of ElementType.
		 */
		FPresenceChange Add(const FMassRawEntityInChunkData& EntityInChunkHandle, TNotNull<const UScriptStruct*> ElementType);
		/**
		 * Marks the entity as not holding ElementType.
		 * @return NumEntities is 1 when the entity held ElementType before, 0 otherwise.
		 *	bChunkPresenceChanged is true when this was the chunk's last instance of ElementType.
		 */
		FPresenceChange Remove(const FMassRawEntityInChunkData& EntityInChunkHandle, TNotNull<const UScriptStruct*> ElementType);
		/** @return whether SparseElementsPresent has been modified */
		bool UpdateElementsPresenceOnEntityRemoval(const int32 IndexWithinChunk);

		/**
		 * Chunk presence changes when the range adds the chunk's first instances of ElementType.
		 * @return the entities of the range that did not hold ElementType already
		 */
		FPresenceChange BatchAdd(TNotNull<const UScriptStruct*> ElementType, int32 SubchunkStart, int32 RangeLength);
		/**
		 * Chunk presence changes when the range removes the chunk's last instances of ElementType.
		 * @return the entities of the range that held ElementType
		 */
		FPresenceChange BatchRemove(TNotNull<const UScriptStruct*> ElementType, int32 SubchunkStart, int32 RangeLength);

		/**
		 * Removes every instance of the given element types from the chunk's bookkeeping: per-entity bitsets,
		 * SparseElementsPresent and the per-type counters.
		 * Part of the module-unload InstanceData sweep.
		 * @return whether SparseElementsPresent has been modified
		 */
		bool RemoveElementsOfTypes(const FMassElementBitSet& ElementTypes);

		bool IsEmpty() const
		{
			return PerEntityElements.IsEmpty();
		}

		bool Contains(const FMassRawEntityInChunkData& EntityInChunkHandle, TNotNull<const UScriptStruct*> ElementType) const;
		/** @return whether anything in the chunk potentially has the element */
		bool Contains(TNotNull<const UScriptStruct*> ElementType) const
		{
			return SparseElementsPresent.Contains(ElementType);
		}

		bool HasElementsInRange(int32 IndexWithinChunk, int32 Num) const
		{
			for (int32 Index = 0; Index < Num; ++Index)
			{
				if (PerEntityElements.IsValidIndex(IndexWithinChunk + Index)
					&& PerEntityElements[IndexWithinChunk + Index].IsEmpty() == false)
				{
					return true;
				}
			}
			return false;
		}

		/**
		 * Moves Num sparse elements bitsets from OriginalSparseElements, starting at index OriginalIndexWithinChunk
		 * to `this` FChunkSparseElements instances, starting at index NewIndexWithinChunk
		 * @return true if any bits have been added to or remove from SparseElementsPresent, both from `this` and OriginalSparseElements (if it's not the same).
		 */
		bool MoveElementsFrom(FChunkSparseElements& OriginalSparseElements, int32 OriginalIndexWithinChunk, int32 NewIndexWithinChunk, int32 Num);

		const FMassElementBitSet& GetSparseElementsPresent() const
		{
			return SparseElementsPresent;
		}

		FMassElementBitSet& GetElementsForEntity(const FMassRawEntityInChunkData& EntityInChunkHandle)
		{
			check(PerEntityElements.IsEmpty() == false);
			return PerEntityElements[EntityInChunkHandle.IndexWithinChunk];
		}

		const FMassElementBitSet& GetElementsForEntity(const FMassRawEntityInChunkData& EntityInChunkHandle) const
		{
			check(PerEntityElements.IsEmpty() == false);
			return PerEntityElements[EntityInChunkHandle.IndexWithinChunk];
		}

		FMassElementBitSet& GetElementsForEntityUnsafe(const int32 Index)
		{
			check(PerEntityElements.IsValidIndex(Index));
			return PerEntityElements[Index];
		}

#if WITH_MASSENTITY_DEBUG
		/** @return number of entities in this chunk holding the element type registered at TypeIndex in FMassElementBitSet */
		int32 DebugGetNumEntitiesWithElement(const int32 TypeIndex) const
		{
			return SparseElementTypesCount.Find(TypeIndex);
		}
#endif // WITH_MASSENTITY_DEBUG

		/**
		 * Reports the size of memory allocations owned by this instance, including the per-entity bitset payloads
		 * and the FElementCounter dense arrays. Returns 0 when the instance has not been initialized
		 * (i.e. IsEmpty() == true).
		 */
		SIZE_T GetAllocatedSize() const;

	private:
		FMassElementBitSet SparseElementsPresent;
		TArray<FMassElementBitSet> PerEntityElements;

		struct FElementCounter
		{
			uint16& Get(const int32 TypeIndex)
			{
				if (LIKELY(DenseIndexToElementIndex.IsValidIndex(LastAccessedDenseIndex)
					&& DenseIndexToElementIndex[LastAccessedDenseIndex] == TypeIndex))
				{
					return DenseCounters[LastAccessedDenseIndex];
				}
				if (UNLIKELY(DenseIndexToElementIndex.IsEmpty()))
				{
					// add a new one at the end
					LastAccessedDenseIndex = DenseIndexToElementIndex.Add(static_cast<uint16>(TypeIndex));
					return DenseCounters.Add_GetRef(0);
				}

				const int32 DenseIndex = Algo::LowerBound(DenseIndexToElementIndex, TypeIndex);
				LastAccessedDenseIndex = DenseIndex;

				if (DenseIndex == DenseIndexToElementIndex.Num()
					|| DenseIndexToElementIndex[DenseIndex] != TypeIndex)
				{
					// in this case DenseIndex indicates the new element insertion index
					DenseIndexToElementIndex.Insert(static_cast<uint16>(TypeIndex), DenseIndex);
					return DenseCounters.Insert_GetRef(0, DenseIndex);
				}

				return DenseCounters[DenseIndex];
			}

			SIZE_T GetAllocatedSize() const
			{
				return DenseCounters.GetAllocatedSize() + DenseIndexToElementIndex.GetAllocatedSize();
			}

#if WITH_MASSENTITY_DEBUG
			/** @return the counter stored for TypeIndex without creating one, 0 when there is none */
			uint16 Find(const int32 TypeIndex) const
			{
				const int32 DenseIndex = Algo::LowerBound(DenseIndexToElementIndex, TypeIndex);
				return DenseIndexToElementIndex.IsValidIndex(DenseIndex) && DenseIndexToElementIndex[DenseIndex] == TypeIndex
					? DenseCounters[DenseIndex]
					: uint16(0);
			}
#endif // WITH_MASSENTITY_DEBUG

		private:
			int32 LastAccessedDenseIndex = INDEX_NONE;
			TArray<uint16, TInlineAllocator<16>> DenseCounters;
			TArray<uint16, TInlineAllocator<16>> DenseIndexToElementIndex;
		};
		FElementCounter SparseElementTypesCount;
	};
} // namespace UE::Mass

/** This type represents a single chunk within an archetype */
struct FMassArchetypeChunk
{
private:
	uint8* RawMemory = nullptr;
	SIZE_T AllocSize = 0;
	int32 NumInstances = 0;
	int32 SerialModificationNumber = 0;
	/**
	 * Runtime-only per-chunk direct-contention gate for the Mass processing queue (not serialized). Each
	 * concurrently-runnable pair of queries with direct chunk contention shares a "color" bit; while a query
	 * is processing this chunk its colors are OR'd in here so a conflicting query can detect it and defer.
	 * Plain int64 (accessed atomically via FPlatformAtomics) rather than std::atomic so FMassArchetypeChunk
	 * stays relocatable inside TArray. Always 0 outside a processing phase (acquire/release are balanced).
	 */
	int64 ActiveContentionMask = 0;
	TArray<FInstancedStruct> ChunkFragmentData;
	FMassArchetypeSharedFragmentValues SharedFragmentValues;
	TArray<uint16, TInlineAllocator<256>> ElementTypeCounts;
	UE::Mass::FChunkSparseElements SparseElements;

public:
	explicit FMassArchetypeChunk(const SIZE_T InAllocSize, TConstArrayView<FInstancedStruct> InChunkFragmentTemplates, const FMassArchetypeSharedFragmentValues& InSharedFragmentValues)
		: AllocSize(InAllocSize)
		, ChunkFragmentData(InChunkFragmentTemplates)
		, SharedFragmentValues(InSharedFragmentValues)
	{

		LLM_SCOPE_BYNAME(TEXT("Mass/ArchetypeChunk"));
		RawMemory = static_cast<uint8*>(FMemory::Malloc(AllocSize));
	}

	~FMassArchetypeChunk()
	{
		// Only release memory if it was not done already.
		if (RawMemory != nullptr)
		{
			FMemory::Free(RawMemory);
			RawMemory = nullptr;
		}
	}

	// Returns the Entity array element at the specified index
	FMassEntityHandle& GetEntityArrayElementRef(int32 ChunkBase, int32 IndexWithinChunk)
	{
		uint8* RawMemoryChunkBase = RawMemory + ChunkBase;
		checkSlow(ChunkBase + IndexWithinChunk * sizeof(FMassEntityHandle) < AllocSize
			&& (reinterpret_cast<SIZE_T>(RawMemoryChunkBase) % alignof(FMassEntityHandle)) == 0);
		return reinterpret_cast<FMassEntityHandle*>(RawMemoryChunkBase)[IndexWithinChunk];
	}

	const FMassEntityHandle* GetEntityArray(int32 ChunkBase) const
	{
		uint8* RawMemoryChunkBase = RawMemory + ChunkBase;
		checkSlow(ChunkBase < AllocSize
			&& (reinterpret_cast<SIZE_T>(RawMemoryChunkBase) % alignof(FMassEntityHandle)) == 0);
		return reinterpret_cast<const FMassEntityHandle*>(RawMemoryChunkBase);
	}

	uint8* GetRawMemory() const
	{
		return RawMemory;
	}

	int32 GetNumInstances() const
	{
		return NumInstances;
	}

	bool HasSparseElements() const
	{
		return SparseElements.IsEmpty() == false;
	}

	UE::Mass::FChunkSparseElements& GetSparseElements(const uint32 NumEntitiesPerChunk)
	{
		if (SparseElements.IsEmpty())
		{
			SparseElements.Init(NumEntitiesPerChunk);
		}
		return SparseElements;
	}

	/**
	 * Note that the returned FChunkSparseElements instance might not be initialized.
	 * It's caller's responsibility to call FChunkSparseElements.IsEmpty to verify the instance's state.
	 * Call GetSparseElements(uint32) if you need a guaranteed initialized instance.
	 */
	UE::Mass::FChunkSparseElements& GetSparseElementsUnsafe()
	{
		return SparseElements;
	}

	/** The caller is responsible for checking whether SparseElements.IsEmpty */
	const UE::Mass::FChunkSparseElements& GetSparseElementsUnsafe() const
	{
		return SparseElements;
	}

	/**
	 * Reports the size of memory allocations owned by this chunk, excluding the raw chunk buffer
	 * (which is accounted for separately via FMassArchetypeData::GetChunkAllocSize). Currently
	 * covers the per-chunk SparseElements bookkeeping.
	 */
	SIZE_T GetAllocatedSize() const
	{
		return SparseElements.GetAllocatedSize();
	}

	bool DoesMatchComposition(const FMassElementBitSet& RequiredAllSparseElements, const FMassElementBitSet& RequiredAnySparseElements) const
	{
		if (SparseElements.IsEmpty() == false)
		{
			return (RequiredAllSparseElements.IsEmpty() || SparseElements.GetSparseElementsPresent().HasAll(RequiredAllSparseElements))
				&& (RequiredAnySparseElements.IsEmpty() || SparseElements.GetSparseElementsPresent().HasAny(RequiredAnySparseElements));
		}
		return RequiredAllSparseElements.IsEmpty() && RequiredAnySparseElements.IsEmpty();
	}

	void AddMultipleInstances(uint32 Count)
	{
		NumInstances += Count;
		SerialModificationNumber++;
	}

	void RemoveMultipleInstances(uint32 Count)
	{
		NumInstances -= Count;
		check(NumInstances >= 0);
		SerialModificationNumber++;

		// Because we only remove trailing chunks to avoid messing up the absolute indices in the entities map,
		// We are freeing the memory here to save memory
		if (NumInstances == 0)
		{
			FMemory::Free(RawMemory);
			RawMemory = nullptr;
		}
	}

	void AddInstance()
	{
		AddMultipleInstances(1);
	}

	void RemoveInstance()
	{
		RemoveMultipleInstances(1);
	}

	int32 GetSerialModificationNumber() const
	{
		return SerialModificationNumber;
	}

	/**
	 * Try to claim this chunk for a query whose direct-contention color mask is Mask. Lock-free.
	 * Mask == 0 (the query conflicts with no concurrently-runnable query) is the common case and takes no
	 * atomic at all. Returns true on success - the caller MUST later call ReleaseContention(Mask); returns
	 * false if a conflicting query is currently processing this chunk (caller should defer and retry).
	 */
	bool TryAcquireContention(uint64 Mask)
	{
		if (Mask == 0)
		{
			return true;
		}
		for (;;)
		{
			const int64 Current = FPlatformAtomics::AtomicRead(&ActiveContentionMask);
			if ((static_cast<uint64>(Current) & Mask) != 0)
			{
				return false;
			}
			const int64 Desired = static_cast<int64>(static_cast<uint64>(Current) | Mask);
			if (FPlatformAtomics::InterlockedCompareExchange(&ActiveContentionMask, Desired, Current) == Current)
			{
				return true;
			}
		}
	}

	/** Releases the color bits previously claimed by TryAcquireContention(Mask). */
	void ReleaseContention(uint64 Mask)
	{
		if (Mask == 0)
		{
			return;
		}
		for (;;)
		{
			const int64 Current = FPlatformAtomics::AtomicRead(&ActiveContentionMask);
			const int64 Desired = static_cast<int64>(static_cast<uint64>(Current) & ~Mask);
			if (FPlatformAtomics::InterlockedCompareExchange(&ActiveContentionMask, Desired, Current) == Current)
			{
				return;
			}
		}
	}

	FStructView GetMutableChunkFragmentViewChecked(const int32 Index)
	{
		return FStructView(ChunkFragmentData[Index]);
	}

	FInstancedStruct* FindMutableChunkFragment(const UScriptStruct* Type)
	{
		return ChunkFragmentData.FindByPredicate([Type](const FInstancedStruct& Element)
			{
				return Element.GetScriptStruct()->IsChildOf(Type);
			});
	}

	void Recycle(TConstArrayView<FInstancedStruct> InChunkFragmentsTemplate, const FMassArchetypeSharedFragmentValues& InSharedFragmentValues)
	{
		checkf(NumInstances == 0, TEXT("Recycling a chunk that is not empty."));
		SerialModificationNumber++;
		// Plain (non-atomic) store: safe only because NumInstances == 0 guarantees no query is processing this
		// chunk, so nothing is concurrently touching ActiveContentionMask via the atomic acquire/release path.
		ActiveContentionMask = 0;
		ChunkFragmentData = InChunkFragmentsTemplate;
		SharedFragmentValues = InSharedFragmentValues;

		// If this chunk previously had entity and it does not anymore, we might have to reallocate the memory as it was freed to save memory
		if (RawMemory == nullptr)
		{
			RawMemory = static_cast<uint8*>(FMemory::Malloc(AllocSize));
		}
	}

	bool IsValidSubChunk(const int32 StartIndex, const int32 Length) const
	{
		return StartIndex >= 0 && StartIndex < NumInstances && (StartIndex + Length) <= NumInstances;
	}

#if WITH_MASSENTITY_DEBUG
	int32 DebugGetChunkFragmentCount() const
	{
		return ChunkFragmentData.Num();
	}
#endif // WITH_MASSENTITY_DEBUG

	FMassArchetypeSharedFragmentValues& GetMutableSharedFragmentValues()
	{
		return SharedFragmentValues;
	}
	const FMassArchetypeSharedFragmentValues& GetSharedFragmentValues() const
	{
		return SharedFragmentValues;
	}
};

// Information for a single fragment type in an archetype
struct FMassArchetypeFragmentConfig
{
private:
	const UScriptStruct* FragmentType = nullptr;
	int32 ArrayOffsetWithinChunk = 0;

	/**
	 * Cached FragmentType->GetStructureSize(), no extra memory - occupies the tail padding
	 */
	int32 StructSize = 0;

public:
	void* GetFragmentData(uint8* ChunkBase, int32 IndexWithinChunk) const
	{
		return ChunkBase + ArrayOffsetWithinChunk + (IndexWithinChunk * StructSize);
	}

	void SetFragmentType(TNotNull<const UScriptStruct*> InFragmentType)
	{
		FragmentType = InFragmentType;
		StructSize = InFragmentType->GetStructureSize();
	}

	void SetArrayOffsetWithinChunk(int32 InArrayOffsetWithinChunk)
	{
		ArrayOffsetWithinChunk = InArrayOffsetWithinChunk;
	}

	const UScriptStruct* GetFragmentType() const
	{
		return FragmentType;
	}

	int32 GetArrayOffsetWithinChunk() const
	{
		return ArrayOffsetWithinChunk;
	}

	int32 GetStructSize() const
	{
		return StructSize;
	}
};

// An archetype is defined by a collection of unique fragment types (no duplicates).
// Order doesn't matter, there will only ever be one FMassArchetypeData per unique set of fragment types per entity manager subsystem
struct FMassArchetypeData
{
private:
	// One-stop-shop variable describing composition of entities hosted by the archetype
	FMassElementBitSet CompositionBitSet;
	mutable FMassElementBitSet CachedSparseElementsBitSet;

	/** OR-folded 64-bit signature of CompositionBitSet for fast pre-filtering in query matching. */
	uint64 CompositionSignature = 0;

	// Pre-created default chunk fragment templates
	TArray<FInstancedStruct> ChunkFragmentsTemplate;

	TArray<FMassArchetypeFragmentConfig, TInlineAllocator<16>> FragmentConfigs;

	TArray<FMassArchetypeChunk> Chunks;

	/**
	 * Lower bound on the first Chunks index that might have free space, for any shared fragment values:
	 * every chunk before it is exactly full. Advanced by GetOrAddChunk and PrepareNextEntitiesSpanInternal,
	 * pulled down by InvalidateChunkSpaceHint(), which every space-freeing code path must call.
	 * Under-advancing only costs extra scanning, never correctness. The hint cannot advance past a chunk that
	 * is not exactly full: it may still be a fill target for its own values group, and once empty it is a
	 * recycle target for any group. FirstChunkWithSpaceHintByHash is the per-values-hash refinement that gets
	 * other groups past a partial chunk they cannot use.
	 * Covered by ChunkIterationDetector write access, except CompactEntities (see its comment).
	 */
	int32 FirstChunkWithSpaceHint = 0;

	/**
	 * Per-shared-fragment-values-hash refinement of FirstChunkWithSpaceHint: [H] is a lower bound on the
	 * first Chunks index usable (space and matching values) for values hashing to H. Unlike the global hint,
	 * it also advances past non-empty chunks holding other groups' values, since those can never satisfy H
	 * until they empty - and a chunk emptying pulls EVERY entry down, not just its own group's, since an
	 * empty chunk can be recycled by any group. Only GetOrAddChunk advances entries; the batch scan advances
	 * just the global hint, so entries lag behind under batch-heavy use until the next GetOrAddChunk for
	 * their hash. A hash collision only costs precision (extra scanning/churn for the colliding groups),
	 * never correctness - matching is always by exact comparison. Entries are never removed, so the map is
	 * unbounded under pathological unique-shared-values churn. Consulted only for non-empty shared fragment
	 * values.
	 */
	TMap<uint32, int32> FirstChunkWithSpaceHintByHash;

	// Entity ID to index within archetype
	//@TODO: Could be folded into FEntityData in the entity manager at the expense of a bit
	// of loss of encapsulation and extra complexity during archetype changes
	TMap<int32, int32> EntityMap;

	TMap<const UScriptStruct*, int32> FragmentIndexMap;

	UE::Mass::FArchetypeGroups Groups;

	int32 NumEntitiesPerChunk;
	uint32 TotalBytesPerEntity = 0;
	int32 EntityListOffsetWithinChunk;

	/**
	 * Archetype version at which this archetype was created, useful for query to do incremental archetype matching.
	 * Note that it's set once and never changed afterward.
	 */
	uint32 CreatedArchetypeDataVersion = 0;

	/**
	 * The current version of this archetype, this value is incremented whenever an entity is added to or removed from this archetype and when
	 * any operation modifies the order of hosted entities (e.g compaction). This value can be checked to see if the archetype has changed in
	 * any way after an operation.
	 */
	uint32 ArchetypeVersion = 0;

	/**
	 * Incremented whenever an operation modifies the order of hosted entities, for example entity removal and compaction.
	 * Unlike ArchetypeVersion - this value is only incremented when the order changes. E.g adding an entity to the archetype will not
	 * increment this value since it does not modify entity order.
	 * This value is used to validate stored entity ranges, including FMassArchetypeEntityCollection.
	 */
	uint32 EntityOrderVersion = 0;

	/** Highest EntityMap.Num() and Chunks.Num() ever reached, kept after the archetype empties so a refill can reserve in one step. */
	int32 PeakEntityCount = 0;
	int32 PeakChunkCount = 0;

	/** Number of times the archetype went from hosting entities to hosting none. */
	int32 DrainCount = 0;

	/**
	 * Whether a shared-values group may hold more than one partially filled chunk, i.e. whether CompactEntities has
	 * anything to do. Cleared by a CompactEntities pass that runs to completion. Raised by the only two events that can
	 * add a partial chunk to a group: a removal that takes a full chunk to partial (InvalidateChunkSpaceHint), and
	 * placement opening a chunk by recycling or appending (AcquireChunkForPlacement), since batch placement can recycle
	 * an empty chunk below the group's existing partial chunk. Placement raises it on every open, a conservative superset
	 * of that case. Same access rules as FirstChunkWithSpaceHint.
	 */
	bool bMayHaveCompactableChunks = true;

	/**
	 * Set by the module-unload sweep, whose dying element types stay in this archetype's composition.
	 * Query matching and archetype memory reclaim skip a retired archetype.
	 * Queries that cached it earlier keep it until they re-cache.
	 */
	bool bRetired = false;

	/** Number of times the archetype released its slack after draining. */
	int32 ReclaimCount = 0;

	/** Set at construction: FMassArchetypeCreationParams::ChunkMemorySize if provided, otherwise the
	 *  constructor's FallbackChunkMemorySize; sanitized (clamped to the supported range) either way. */
	const uint32 ChunkMemorySize = 0;

	/**
	 * Points to the EntityManager-owned SparseElementsStorage. This is why it's safe to use a raw pointer here,
	 * because that's the manager that the sole owner and creator of FMassArchetypeData instances
	 */
	UE::Mass::FSparseElementsStorage* SparseElementsStorage = nullptr;

	/**
	 * Guards the structure of the Chunks array: resizing (which can reallocate) vs iterating over it.
	 * Also covers FirstChunkWithSpaceHint, FirstChunkWithSpaceHintByHash and bMayHaveCompactableChunks, which are
	 * mutated only under it (CompactEntities excepted, see the members' comment).
	 * Every resize site claims write access; readers claim it where practical - query-execution hot paths
	 * iterate Chunks unguarded since per-chunk detector traffic there is a perf trade-off left unmade.
	 */
	UE_MT_DECLARE_TS_RW_ACCESS_DETECTOR(ChunkIterationDetector);

	/**
	 * Guards the sparse-elements presence state: bSparseElementsBitSetDirty, CachedSparseElementsBitSet
	 * and the per-chunk FChunkSparseElements presence bitsets. Separate from ChunkIterationDetector since
	 * this state is mutated independently of the Chunks array's structure. Mind the coverage limits: presence
	 * bitsets are claimed on the mutation side only (query filtering reads them unguarded, same trade-off
	 * as above), and the per-entity element bitsets are not covered at all.
	 */
	UE_MT_DECLARE_TS_RW_ACCESS_DETECTOR(SparseElementsCacheDetector);

	mutable bool bSparseElementsBitSetDirty = false;

#if WITH_MASSENTITY_DEBUG
	/**
	 * Co-owned view of the owning manager's processing-window state, used by external fragment-access detection.
	 * Deliberately not a reference to the manager itself, weak or strong: the block outlives the manager harmlessly
	 * (externally retained FMassArchetypeHandle instances can keep this archetype alive past its manager's
	 * destruction), and reading it never risks this thread becoming the manager's last owner and running its
	 * destructor. A destroyed manager leaves the block with no window open, which reads as "nothing to check".
	 */
	TSharedPtr<const UE::Mass::FProcessingWindowState> DebugOwnerWindowState;

	/**
	 * The owner by identity, for thread-local checks that only ever compare the address. Never dereferenced,
	 * so a stale value after manager destruction is harmless.
	 */
	const FMassEntityManager* DebugOwnerManagerPtr = nullptr;

	/** The owning manager's debug name as of this archetype's initialization; report payload only. */
	FString DebugOwnerName;

	/** Sparse element additions and removals on this archetype's entities, for one element type. */
	struct FDebugSparseElementChurn
	{
		/** The element type's index in FMassElementBitSet. */
		int32 TypeIndex = INDEX_NONE;
		/** Additions made outside entity creation, to entities that did not hold the element. */
		uint64 NumAdds = 0;
		/** Removals from entities that live on, which excludes elements dropped by entity destruction. */
		uint64 NumRemoves = 0;
		/** Additions made under UE::Mass::Debug::FScopedSparseElementCreation, which the entity manager opens while a creation context is alive. */
		uint64 NumCreationAdds = 0;
	};

	/** Entities moved out of this archetype into one target archetype. */
	struct FDebugOutgoingMoves
	{
		/** The target's CreatedArchetypeDataVersion: an archetype cannot reach its manager, so the target is resolved when the stats are read. */
		uint32 TargetArchetypeDataVersion = 0;
		uint64 NumEntities = 0;
	};

	/**
	 * Element statistics, read and reset through FMassDebugger.
	 * Kept on the archetype rather than its chunks, so trimming chunks and ReclaimDrainedSlack leave them intact.
	 * Not synchronized: written by the operations that change this archetype's entities, under whatever exclusion their callers provide.
	 * FMassDebugger reads and resets only while the entity manager is not processing.
	 * One entry per sparse element type ever added or removed here, and one per target archetype entities ever moved to.
	 */
	TArray<FDebugSparseElementChurn> DebugSparseElementChurn;
	TArray<FDebugOutgoingMoves> DebugOutgoingMoves;

	/** Index into DebugOutgoingMoves of the last counted move's target, which consecutive moves mostly share. */
	int32 DebugLastOutgoingMovesIndex = INDEX_NONE;

	/** GFrameCounter when the element statistics started accumulating: at initialization, or at the last reset. */
	uint64 DebugElementStatsStartFrame = 0;

	/** Arrays of names the archetype is referred as. */
	TArray<FName> DebugNames;

	/**
	 * Color to be used when representing this archetype. If not set with FMassArchetypeCreationParams
	 * will be deterministically set based on archetype's composition. Can be overridden at any point
	 * via SetDebugColor.
	 */
	FColor DebugColor;
#endif // WITH_MASSENTITY_DEBUG

#if UE_MASS_TRACE_ENABLED
	/**
	 * Co-owned trace metadata from the owning FMassEntityManager (OwnerId, recording time, editor-world flag).
	 * Shared pointer avoids dangling when externally retained handles outlive the manager.
	 */
	TSharedPtr<UE::Mass::Trace::FTraceOwnerInfo> TraceOwnerInfo;

	/**
	 * Trace-session generation at which this archetype was last emitted as a RegisterMassArchetype event.
	 * Compared against the global UE::Mass::Trace::GRegistrationGeneration in FMassTrace::RegisterArchetype
	 * to dedupe per-session registrations and guarantee every entity event that references this archetype
	 * is preceded by at least one registration in the stream. Mutable because trace emission is a
	 * conceptually const observation of the archetype.
	 */
	mutable std::atomic<uint64> LastTraceRegistrationGeneration{0};
#endif // UE_MASS_TRACE_ENABLED

	friend FMassEntityQuery;
	friend FMassArchetypeEntityCollection;
	friend FMassDebugger;

public:
	/** FallbackChunkMemorySize is used when CreationParams doesn't carry a chunk memory size; the creating
	 *  entity manager passes the default it cached at initialization time (see FMassEntityManager::DefaultChunkMemorySize). */
	FMassArchetypeData(const FMassArchetypeCreationParams& CreationParams, const uint32 FallbackChunkMemorySize);

	TConstArrayView<FMassArchetypeFragmentConfig> GetFragmentConfigs() const
	{
		return FragmentConfigs;
	}
	const FMassElementBitSet& GetCompositionBitSet() const;
	FORCEINLINE uint64 GetCompositionSignature() const
	{
		return CompositionSignature;
	}
	FMassArchetypeCompositionDescriptor GetCompositionDescriptor() const;

#if UE_MASS_TRACE_ENABLED
	UE::Mass::Trace::FTraceOwnerInfo* GetTraceOwnerInfo() const
	{
		return TraceOwnerInfo.Get();
	}

	/**
	 * Acquire-load of the per-session trace registration stamp. Paired with SetTraceRegistrationGeneration
	 * so that any trace emit released before the matching store happens-before an observing acquire-load here.
	 */
	uint64 GetTraceRegistrationGeneration() const
	{
		return LastTraceRegistrationGeneration.load(std::memory_order_acquire);
	}
	/**
	 * Release-store of the per-session trace registration stamp. See GetTraceRegistrationGeneration.
	 * const-qualified because the member is mutable - trace emission is a conceptually const observation.
	 */
	void SetTraceRegistrationGeneration(uint64 Generation) const
	{
		LastTraceRegistrationGeneration.store(Generation, std::memory_order_release);
	}
#endif // UE_MASS_TRACE_ENABLED

	FORCEINLINE const FMassArchetypeSharedFragmentValues& GetSharedFragmentValues(int32 EntityIndex) const
	{
		const int32 AbsoluteIndex = EntityMap.FindChecked(EntityIndex);
		const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;

		return Chunks[ChunkIndex].GetSharedFragmentValues();
	}
	FORCEINLINE const FMassArchetypeSharedFragmentValues& GetSharedFragmentValues(FMassEntityHandle Entity) const
	{
		return GetSharedFragmentValues(Entity.Index);
	}

	const UE::Mass::FArchetypeGroups& GetGroups() const;
	bool IsInGroup(const UE::Mass::FArchetypeGroupHandle GroupHandle) const;
	bool IsInGroupOfType(const UE::Mass::FArchetypeGroupType GroupType) const;

	/** Method to iterate on all the fragment types */
	void ForEachFragmentType(TFunction< void(const UScriptStruct* /*FragmentType*/)> Function) const;

	/**
	 * checks whether a given fragment type is part of this archetype's entities' composition
	 */
	bool HasFragmentType(const UScriptStruct* FragmentType) const
	{
		return UE::Mass::IsA<FMassFragment>(FragmentType)
			&& CompositionBitSet.Contains(FragmentType);
	}

	/**
	 * checks whether a given tag type is part of this archetype's entities' composition
	 */
	bool HasTagType(const UScriptStruct* TagType) const
	{
		return UE::Mass::IsA<FMassTag>(TagType)
			&& CompositionBitSet.Contains(TagType);
	}

	/**
	 * checks whether a given element type is part of this archetype's entities' composition
	 */
	bool HasElement(TNotNull<const UScriptStruct*> ElementType) const
	{
		return CompositionBitSet.Contains(ElementType);
	}

	bool DoesContainEntitiesWithSparseElement(const UScriptStruct* ElementType) const
	{
		return UE::Mass::IsSparse(ElementType) && GetSparseElementsBitSet().Contains(ElementType);
	}

	bool IsEquivalent(const FMassElementBitSet& OtherCompositionBitSet, const UE::Mass::FArchetypeGroups& OtherGroups) const;

	void Initialize(const FMassEntityManager& EntityManager, const FMassElementBitSet& InCompositionBitSet
		, const uint32 ArchetypeDataVersion, UE::Mass::FSparseElementsStorage& InSparseElementsStorage);

	/**
	 * A special way of initializing an archetype resulting in a copy of BaseArchetype's setup with OverrideTags
	 * replacing original tags of BaseArchetype
	 */
	void InitializeWithSimilar(const FMassEntityManager& EntityManager, const FMassArchetypeData& BaseArchetype
		, FMassElementBitSet&& InCompositionBitSet, const UE::Mass::FArchetypeGroups& InGroups, const uint32 ArchetypeDataVersion
		, UE::Mass::FSparseElementsStorage& InSparseElementsStorage);

	/**
	 * Removes the ChunkFragmentsTemplate entries of the given types, part of the module-unload InstanceData sweep.
	 * Entries are removed rather than reset in place: GetRequirementsChunkFragmentMapping dereferences every
	 * template entry's type, so a nulled entry would crash the next chunk-fragment query binding.
	 * Must run while the types are still valid - the entries' payload destructors need them.
	 */
	void RemoveChunkFragmentTemplatesOfTypes(const FMassElementBitSet& ElementTypes);

	/**
	 * Clears the given sparse element types from every chunk's presence bookkeeping (per-entity bitsets, presence set and counters),
	 * part of the module-unload InstanceData sweep.
	 * The instance data itself lives in FSparseElementsStorage and is purged separately (see FSparseElementsStorage::DropTypePools).
	 */
	void RemoveSparseElementsPresence(const FMassElementBitSet& ElementTypes);

	void AddEntity(FMassEntityHandle Entity, const FMassArchetypeSharedFragmentValues& InSharedFragmentValues);
	void RemoveEntity(FMassEntityHandle Entity);

	/**
	 * @return if ElementType is a tag the function will return an empty struct view. Otherwise, the function will
	 *	return a valid view to the element owned by the entity, provided it does own one, or an empty view otherwise.
	 */
	FStructView AddSparseElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType);
	/** Works with all sparse element types (fragments and tags). */
	void RemoveSparseElementFromEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType);
	/** Removes all sparse elements indicated by SparseElementsBitSet from the given entity. Works with all sparse element types (fragments and tags). */
	void RemoveSparseElementFromEntity(FMassEntityHandle EntityHandle, const FMassElementBitSet& SparseElementsBitSet);
	/** Expects non-tag sparse element type. Will assert if the assumption is broken.
	 * @todo this method is const but returns mutable data (const doesn't propagate through the SparseElementsStorage
	 * raw pointer indirection). Consider making non-const to match GetMutableFragmentDataForEntity's convention. */
	FStructView GetMutableSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const;
	/** Expects non-tag sparse element type. Will assert if the assumption is broken. */
	FConstStructView GetSparseElementDataForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const;
	/** @return a bitset indicating all sparse elements (both tags and fragments) owned by the given entity */
	FMassElementBitSet GetSparseElementsBitSetForEntity(const FMassEntityHandle EntityHandle) const;

	void* GetMutableFragmentDataForEntityChecked(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle);
	void* GetMutableFragmentDataForEntity(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle);
	const void* GetFragmentDataForEntityChecked(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle) const;
	const void* GetFragmentDataForEntity(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle) const;

	UE_API bool HasSparseElementForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityHandle EntityHandle) const;
	bool HasSparseElementForEntity(TNotNull<const UScriptStruct*> ElementType, const FMassEntityInChunkDataHandle& EntityInChunkHandle) const;
	bool DoesEntityMatchSparseComposition(const FMassEntityInChunkDataHandle& EntityInChunkHandle
		, const FMassElementBitSet& RequiredAllSparseElements
		, const FMassElementBitSet& RequiredAnySparseElements
		, const FMassElementBitSet& RequiredNoneSparseElements) const;
	bool ContainsAnySparseData() const;
	bool ContainsSparseElement(TNotNull<const UScriptStruct*> ElementType) const;
	const FMassElementBitSet& GetSparseElementsBitSet() const;

	FORCEINLINE const int32* GetInternalIndexForEntity(const int32 EntityIndex) const
	{
		return EntityMap.Find(EntityIndex);
	}
	FORCEINLINE int32 GetInternalIndexForEntityChecked(const int32 EntityIndex) const
	{
		return EntityMap.FindChecked(EntityIndex);
	}
	int32 GetNumEntitiesPerChunk() const
	{
		return NumEntitiesPerChunk;
	}
	SIZE_T GetBytesPerEntity() const
	{
		return TotalBytesPerEntity;
	}

	int32 GetNumEntities() const
	{
		return EntityMap.Num();
	}

	SIZE_T GetChunkAllocSize() const
	{
		return ChunkMemorySize;
	}

	int32 GetChunkCount() const
	{
		return Chunks.Num();
	}
	UE_API int32 GetNonEmptyChunkCount() const;

	int32 GetPeakEntityCount() const
	{
		return PeakEntityCount;
	}

	int32 GetPeakChunkCount() const
	{
		return PeakChunkCount;
	}

	int32 GetDrainCount() const
	{
		return DrainCount;
	}

	/** See bRetired. */
	void MarkRetired()
	{
		bRetired = true;
	}

	bool IsRetired() const
	{
		return bRetired;
	}

	int32 GetReclaimCount() const
	{
		return ReclaimCount;
	}

	FORCEINLINE static int32 CalculateRangeLength(FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange, const FMassArchetypeChunk& Chunk)
	{
		return EntityRange.Length > 0
			? EntityRange.Length
			: (Chunk.GetNumInstances() - EntityRange.SubchunkStart);
	}

	int32 CalculateRangeLength(FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange) const
	{
		check(Chunks.IsValidIndex(EntityRange.ChunkIndex));
		const FMassArchetypeChunk& Chunk = Chunks[EntityRange.ChunkIndex];
		return CalculateRangeLength(EntityRange, Chunk);
	}

	uint32 GetCreatedArchetypeDataVersion() const;
	uint32 GetEntityOrderVersion() const;
	uint32 GetArchetypeVersion() const;

	void ExecuteFunction(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function, const FMassQueryRequirementIndicesMapping& RequirementMapping
		, FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer, const FMassQueryExecutionFilter& Filter = {});
	void ExecuteFunction(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function, const FMassQueryRequirementIndicesMapping& RequirementMapping
		, const FMassQueryExecutionFilter& Filter = {}, UE::Mass::FExecutionLimiter* ExecutionLimiter = nullptr);

	void ExecutionFunctionForChunk(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function, const FMassQueryRequirementIndicesMapping& RequirementMapping
		, const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange, const FMassQueryExecutionFilter& Filter = {});

	/**
	 * Processing-queue per-chunk direct-contention gate. Forwards to the chunk's lock-free color-mask check
	 * (see FMassArchetypeChunk::TryAcquireContention). ChunkIndex is the same index used by EntityRange.
	 */
	bool TryAcquireChunkContention(int32 ChunkIndex, uint64 ColorMask)
	{
		checkSlow(Chunks.IsValidIndex(ChunkIndex));
		return Chunks[ChunkIndex].TryAcquireContention(ColorMask);
	}
	void ReleaseChunkContention(int32 ChunkIndex, uint64 ColorMask)
	{
		checkSlow(Chunks.IsValidIndex(ChunkIndex));
		Chunks[ChunkIndex].ReleaseContention(ColorMask);
	}

	/**
	 * Compacts entities to fill up chunks as much as possible. Returns immediately while no shared-values group can
	 * hold more than one partially filled chunk (see bMayHaveCompactableChunks).
	 * Mutates chunk populations, EntityMap and the chunk-space hints while claiming ChunkIterationDetector write access only
	 * around the final trim of trailing empty chunks, so the caller must serialize compaction against all chunk access by
	 * other means and must not hold ChunkIterationDetector across the call.
	 * @return number of entities moved around
	 */
	UE_API int32 CompactEntities(const double TimeAllowed);

	/** @return whether CompactEntities may have anything to do: false only while every shared-values group holds at most one partial chunk */
	bool MayHaveCompactableChunks() const
	{
		return bMayHaveCompactableChunks;
	}

	/**
	 * With mass.ValidateSkippedCompaction set, ensures that an archetype whose compaction is being skipped holds at most
	 * one partially filled chunk per shared-values group. Called from both skip points: DoEntityCompaction's and
	 * CompactEntities' own early return. Compiled out without WITH_MASSENTITY_DEBUG.
	 */
#if WITH_MASSENTITY_DEBUG
	void DebugValidateSkippedCompaction() const;

	/** @return The largest number of partially filled chunks one shared-values group holds, grouped by hash as CompactEntities groups them. */
	UE_API int32 DebugGetMaxPartialChunksPerGroup() const;
#else
	void DebugValidateSkippedCompaction() const
	{
	}
#endif // WITH_MASSENTITY_DEBUG

	/**
	 * Moves the entity from this archetype to another, will only copy all matching fragment types.
	 * Uses an internally-cached fragment index mapping for the source->target archetype pair.
	 * @param Entity is the entity to move
	 * @param NewArchetype the archetype to move to
	 * @param SharedFragmentValuesOverride if provided will override all given Entity's shared fragment values
	 */
	void MoveEntityToAnotherArchetype(FMassEntityHandle Entity, FMassArchetypeData& NewArchetype, const FMassArchetypeSharedFragmentValues* SharedFragmentValuesOverride = nullptr);

	/**
	 * Set all fragment sources data on specified entity, will check if there are fragment sources type that does not exist in the archetype
	 * @param Entity is the entity to set the data of all fragments
	 * @param FragmentSources are the fragments to copy the data from
	 */
	template<typename TStruct>
	void SetFragmentsData(const FMassEntityHandle Entity, TConstArrayView<TStruct> FragmentSources);

	/**
	 * For all entities indicated by EntityCollection the function sets the value of fragment of type
	 *  FragmentSource.GetScriptStruct to the value represented by FragmentSource.GetMemory
	 */
	template<typename TStruct>
	void SetFragmentData(FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer, const TStruct& FragmentSource);

	/** Returns conversion from given Requirements to archetype's fragment indices */
	void GetRequirementsFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const;

	/** Returns conversion from given ChunkRequirements to archetype's chunk fragment indices */
	void GetRequirementsChunkFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> ChunkRequirements, FMassFragmentIndicesMapping& OutFragmentIndices) const;

	/** Returns conversion from given const shared requirements to archetype's const shared fragment indices */
	void GetRequirementsConstSharedFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const;

	/** Returns conversion from given shared requirements to archetype's shared fragment indices */
	void GetRequirementsSharedFragmentMapping(TConstArrayView<FMassFragmentRequirementDescription> Requirements, FMassFragmentIndicesMapping& OutFragmentIndices) const;

	SIZE_T GetAllocatedSize() const;

	/** Counts the chunks holding a buffer and sums their bookkeeping allocations, in a single pass over the chunks. */
	void CountChunkAllocations(int32& OutNonEmptyChunkCount, SIZE_T& OutSparseElementsBookkeepingSize) const;

	/** Adds up the allocations GetAllocatedSize reports, from the chunk numbers the caller already gathered. */
	SIZE_T CalculateAllocatedSize(const int32 NonEmptyChunkCount, const SIZE_T SparseElementsBookkeepingSize) const;

	/** Sum of FChunkSparseElements::GetAllocatedSize across all chunks; subset of GetAllocatedSize. */
	SIZE_T GetSparseElementsBookkeepingAllocatedSize() const;

	/**
	 * Slack ReclaimDrainedSlack releases: the capacity of the containers that only grow while entities are added. Only slack
	 * once the archetype is drained, since until then those containers hold live data.
	 */
	SIZE_T GetDrainedSlackSize() const;

	/**
	 * Releases the slack of a drained archetype, which refills as normal afterwards. An archetype that still holds entities
	 * is left untouched and raises an ensure.
	 */
	void ReclaimDrainedSlack();

	/**
	 * Reserves the containers ReclaimDrainedSlack releases back to the peaks the archetype has reached, so refilling costs one
	 * allocation per container rather than repeated growth. Does nothing when the peak fits in a single chunk or the
	 * containers are already that large.
	 */
	void ReserveForRefill();

	/** Reserves the containers ReclaimDrainedSlack releases back to the peaks the archetype has reached, whatever their size. */
	void RestoreDrainedSlack();

	/**
	 * Releases the slack of a drained archetype and forgets its peaks, so neither a refill nor RestoreDrainedSlack reserves the capacity back.
	 * For archetypes nothing is expected to refill, like the ones a module-unload sweep drops from the archetype lookup.
	 * An archetype that still holds entities is left untouched and raises an ensure.
	 */
	void DiscardDrainedSlack();

	UE_API void ExportEntityHandles(const TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> Ranges, TArray<FMassEntityHandle>& InOutHandles) const;

	void ExportEntityHandles(TArray<FMassEntityHandle>& InOutHandles) const;

	void ListEntitiesForEachChunk(TFunctionRef<void(TConstArrayView<FMassEntityHandle>)> Function) const;

	// Converts the list of fragments into a user-readable debug string
	FString DebugGetDescription() const;

	/** Copies debug names from another archetype data. */
	void CopyDebugNamesFrom(const FMassArchetypeData& Other)
	{
#if WITH_MASSENTITY_DEBUG
		DebugNames = Other.DebugNames;
#endif // WITH_MASSENTITY_DEBUG
	}

#if WITH_MASSENTITY_DEBUG
	/** Fetches how much memory is allocated for active chunks, and how much of that memory is actually occupied */
	void DebugGetEntityMemoryNumbers(SIZE_T& OutActiveChunksMemorySize, SIZE_T& OutActiveEntitiesMemorySize) const;

	/** Test/debug read of the global chunk-space hint, for tests probing the hint mechanism itself; behavioral
	 *  tests should assert placement outcomes instead. */
	int32 DebugGetFirstChunkWithSpaceHint() const
	{
		return FirstChunkWithSpaceHint;
	}

	/** Per-hash hint entry for the given shared fragment values, or INDEX_NONE when none exists. The map is
	 *  keyed by GetTypeHash, which hashes the shared struct instance POINTERS: the argument must hold the same
	 *  FSharedStruct instances used at creation, and must be Sort()ed, or the lookup misses. */
	int32 DebugGetChunkSpaceHintForValues(const FMassArchetypeSharedFragmentValues& SharedFragmentValues) const
	{
		checkSlow(SharedFragmentValues.IsSorted());
		const int32* Entry = FirstChunkWithSpaceHintByHash.Find(GetTypeHash(SharedFragmentValues));
		return Entry ? *Entry : INDEX_NONE;
	}

	/** Test-only corruption hook for exercising GetCheckedFirstChunkWithSpaceHint's repair path. */
	void DebugCorruptFirstChunkWithSpaceHint(const int32 Value)
	{
		FirstChunkWithSpaceHint = Value;
	}

	/** Adds new debug name associated with the archetype. */
	void AddUniqueDebugName(const FName& Name)
	{
		DebugNames.AddUnique(Name);
	}

	/** Whether the archetype was created using the default name (NAME_None) */
	bool IsUnnamedArchetype() const
	{
		return DebugNames.Num() >= 1 && DebugNames[0].IsNone();
	}

	/** @return array of debug names associated with this archetype. */
	TConstArrayView<FName> GetDebugNames() const
	{
		// For unnamed archetype we chop the "None" entry so the first name will be the unique identifier from the composition hash
		const TConstArrayView<FName> AllNames = DebugNames;
		return IsUnnamedArchetype() ? AllNames.RightChop(1) : AllNames;
	}

	/** @return string of all debug names combined */
	FString GetCombinedDebugNamesAsString() const;

	/** @return the owning manager's debug name as captured at this archetype's initialization */
	const FString& DebugGetOwnerName() const
	{
		return DebugOwnerName;
	}

	/**
	 * Prints out debug information about the archetype
	 */
	void DebugPrintArchetype(FOutputDevice& Ar);

	/**
	 * Prints out fragment's values for the specified entity.
	 * @param Entity The entity for which we want to print fragment values
	 * @param Ar The output device
	 * @param InPrefix Optional prefix to remove from fragment names
	 */
	void DebugPrintEntity(FMassEntityHandle Entity, FOutputDevice& Ar, const TCHAR* InPrefix = TEXT("")) const;

	UE_API const FMassArchetypeChunk& DebugGetChunk(const int32 Index) const;

	/**
	 * Verifies that handing out a fragment pointer right now is sanctioned: outside any processing or command-flush
	 * window of the owning manager, on a thread marked as executing Mass framework code for that manager, or under
	 * an explicit UE::Mass::Debug::FScopedSanctionedFragmentAccess. Reports a violation otherwise, as configured by
	 * the mass.debug.DetectExternalFragmentAccess console variable (0 disables all checking).
	 * FragmentType == nullptr means whole-chunk raw memory access. The check sits on this class's
	 * fragment-pointer-producing accessors, the low-level GetFragmentData overloads included. What escapes it:
	 * chunk memory read straight off the entity-in-chunk handles (their ChunkRawMemory member is public, and
	 * GetFragmentConfigs' layout metadata turns it into fragment addresses with no accessor involved), and the
	 * sparse-element and chunk/shared-fragment accessors, which are deliberately not wired to this check.
	 */
	UE_API void DebugCheckExternalAccess(UE::Mass::Debug::EFragmentAccessIntent Intent, const UScriptStruct* FragmentType) const;

	/**
	 * Inline gate for DebugCheckExternalAccess at hot acquisition sites: with the detector disabled the cost is one
	 * global load and a not-taken branch, with no call and no argument setup. The fragment type lookup is sunk into
	 * the cold branch.
	 */
	FORCEINLINE void DebugCheckExternalAccessGated(const UE::Mass::Debug::EFragmentAccessIntent Intent, const int32 FragmentIndex) const
	{
		if (UNLIKELY(UE::Mass::Debug::GDetectExternalFragmentAccessMode > 0))
		{
			DebugCheckExternalAccess(Intent, FragmentConfigs[FragmentIndex].GetFragmentType());
		}
	}
#endif // WITH_MASSENTITY_DEBUG

	void SetDebugColor(const FColor InDebugColor);

	void REMOVEME_GetArrayViewForFragmentInChunk(int32 ChunkIndex, const UScriptStruct* FragmentType, void*& OutChunkBase, int32& OutNumEntities);

	//////////////////////////////////////////////////////////////////////
	// low level api
	FORCEINLINE const int32* GetFragmentIndex(const UScriptStruct* FragmentType) const
	{
		return FragmentIndexMap.Find(FragmentType);
	}
	FORCEINLINE int32 GetFragmentIndexChecked(const UScriptStruct* FragmentType) const
	{
		return FragmentIndexMap.FindChecked(FragmentType);
	}

	FORCEINLINE void* GetFragmentData(const int32 FragmentIndex, const FMassRawEntityInChunkData RawEntityInChunkHandle) const
	{
#if WITH_MASSENTITY_DEBUG
		DebugCheckExternalAccessGated(UE::Mass::Debug::EFragmentAccessIntent::Write, FragmentIndex);
#endif
		return FragmentConfigs[FragmentIndex].GetFragmentData(RawEntityInChunkHandle.ChunkRawMemory, RawEntityInChunkHandle.IndexWithinChunk);
	}

	FORCEINLINE bool IsValidHandle(const FMassEntityInChunkDataHandle Handle) const
	{
		return Handle.IsSet() && Chunks.IsValidIndex(Handle.ChunkIndex) && Chunks[Handle.ChunkIndex].GetSerialModificationNumber() == Handle.ChunkSerialNumber;
	}

	FORCEINLINE void* GetFragmentData(const int32 FragmentIndex, const FMassEntityInChunkDataHandle EntityInChunkHandle) const
	{
		checkf(IsValidHandle(EntityInChunkHandle), TEXT("Input FMassRawEntityInChunkData is out of date."));
#if WITH_MASSENTITY_DEBUG
		DebugCheckExternalAccessGated(UE::Mass::Debug::EFragmentAccessIntent::Write, FragmentIndex);
#endif
		return FragmentConfigs[FragmentIndex].GetFragmentData(EntityInChunkHandle.ChunkRawMemory, EntityInChunkHandle.IndexWithinChunk);
	}

	FORCEINLINE FMassRawEntityInChunkData MakeRawEntityHandle(int32 EntityIndex) const
	{
		const int32 AbsoluteIndex = EntityMap.FindChecked(EntityIndex);
		const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;

		return FMassRawEntityInChunkData(Chunks[ChunkIndex].GetRawMemory(), AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex));
	}

	FORCEINLINE FMassRawEntityInChunkData MakeRawEntityHandle(const FMassEntityHandle Entity) const
	{
		return MakeRawEntityHandle(Entity.Index);
	}

	FORCEINLINE FMassEntityInChunkDataHandle MakeEntityHandle(int32 EntityIndex) const
	{
		const int32 AbsoluteIndex = EntityMap.FindChecked(EntityIndex);
		const int32 ChunkIndex = AbsoluteIndex / NumEntitiesPerChunk;
		checkf(Chunks.IsValidIndex(ChunkIndex), TEXT("Provided Entity Index %d is not hosted by this archetype"), EntityIndex);
		const FMassArchetypeChunk& Chunk = Chunks[ChunkIndex];

		return FMassEntityInChunkDataHandle(Chunk.GetRawMemory(), AbsoluteIndex - (NumEntitiesPerChunk * ChunkIndex)
			, ChunkIndex, Chunk.GetSerialModificationNumber());
	}

	FORCEINLINE FMassEntityInChunkDataHandle MakeEntityHandle(const FMassEntityHandle Entity) const
	{
		return MakeEntityHandle(Entity.Index);
	}

	bool IsInitialized() const
	{
		return TotalBytesPerEntity > 0 && FragmentConfigs.IsEmpty() == false;
	}

	//////////////////////////////////////////////////////////////////////
	// batched api
	void BatchDestroyEntityChunks(FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer, TArray<FMassEntityHandle>& OutEntitiesRemoved);
	void BatchAddEntities(TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeSharedFragmentValues& SharedFragmentValues
		, TArray<FMassArchetypeEntityCollection::FArchetypeEntityRange>& OutNewRanges);
	/**
	 * Moves the entities described by EntityCollection out of this archetype into NewArchetype. Stale or invalid
	 * ranges are skipped - and reported where DO_ENSURE is enabled - so fewer entities than EntityCollection
	 * describes may end up moved; a skipped range desyncs OutEntitiesBeingMoved and OutNewRanges from anything
	 * the caller built to correspond to EntityCollection, per-entity payloads included.
	 * Each moved chunk's shared fragment values carry over unless one of the three shared-composition params is
	 * provided, in which case the per-chunk values are recomputed: SharedFragmentValuesToAdd is appended, then
	 * every type absent from the requested composition (current, minus the remove bitsets, plus the added types)
	 * is dropped - which is what makes removing a type that is also added a no-op. The resulting composition
	 * must match NewArchetype's shared composition or the whole move is refused. None of the pointer params are
	 * retained past the call.
	 * @param EntityCollection entities to move; must have been created for this archetype
	 * @param NewArchetype destination archetype; must not be this archetype
	 * @param OutEntitiesBeingMoved appended (not reset) with the handles of the entities actually moved, in
	 *    EntityCollection's order
	 * @param OutNewRanges when non-null, appended with the ranges in NewArchetype the moved entities landed in,
	 *    adjacent ranges merged - the first produced range can extend the last entry of a non-empty incoming
	 *    array; entry order matches the entities appended to OutEntitiesBeingMoved
	 * @param SharedFragmentValuesToAdd when non-null, values to combine with each source chunk's existing shared
	 *    fragment values: new types get added, types the chunk already has get their values replaced
	 * @param SharedFragmentToRemoveBitSet when non-null, shared fragment types to drop from each chunk's values
	 * @param ConstSharedFragmentToRemoveBitSet when non-null, const shared fragment types to drop from each
	 *    chunk's values
	 */
	void BatchMoveEntitiesToAnotherArchetype(const FMassArchetypeEntityCollection& EntityCollection, FMassArchetypeData& NewArchetype
		, TArray<FMassEntityHandle>& OutEntitiesBeingMoved, TArray<FMassArchetypeEntityCollection::FArchetypeEntityRange>* OutNewRanges = nullptr
		, const FMassArchetypeSharedFragmentValues* SharedFragmentValuesToAdd = nullptr
		, const FMassSharedFragmentBitSet* SharedFragmentToRemoveBitSet = nullptr
		, const FMassConstSharedFragmentBitSet* ConstSharedFragmentToRemoveBitSet = nullptr);
	/**
	 * @return whether every range got its payload values applied; false means the batch was refused before any
	 *    value was written, on an invalid range or on the ranges' resolved total disagreeing with the payload
	 *    size; either refusal is logged to LogMass at Error wherever logging is compiled in
	 */
	[[nodiscard]] UE_API bool BatchSetFragmentValues(TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> EntityCollection
		, const FMassGenericPayloadViewSlice& Payload);

	/** Works with all sparse element types (fragments and tags). */
	UE_API void BatchAddSparseElementToEntities(const FMassArchetypeEntityCollection& EntityCollection
		, TNotNull<const UScriptStruct*> ElementType);

	/**
	 * Adds a sparse fragment with a per-entity payload. Payload size must equal the number of entities in EntityCollection
	 * and elements must be ordered consistently with the entity ranges produced by FMassArchetypeEntityCollectionWithPayload.
	 * Tag types are not allowed (use the no-payload overload).
	 * @return whether every range got its payload applied; false means the batch was aborted on an invalid range.
	 */
	[[nodiscard]] UE_API bool BatchAddSparseElementToEntities(const FMassArchetypeEntityCollection& EntityCollection
		, TNotNull<const UScriptStruct*> ElementType, FStructArrayView&& Payload);

	/** Works with all sparse element types (fragments and tags). */
	UE_API void BatchRemoveSparseElementFromEntities(const FMassArchetypeEntityCollection& EntityCollection
		, TNotNull<const UScriptStruct*> ElementType);

	template<typename TSharedStruct>
	requires std::is_same_v<typename TDecay<TSharedStruct>::Type, FSharedStruct> || std::is_same_v<typename TDecay<TSharedStruct>::Type, FConstSharedStruct>
	void SetSharedFragmentsData(const FMassEntityHandle Entity, const TArray<TSharedStruct>& SharedFragmentValueOverrides)
	{
		SetSharedFragmentsData(Entity, MakeArrayView(SharedFragmentValueOverrides));
	}

	/**
	 * The function first creates new FMassArchetypeSharedFragmentValues instance combining existing values
	 * and the contents of SharedFragmentValueOverrides. Then that is used to find the target chunk for Entity,
	 * and if one cannot be found a new one will be created.
	 * Note that if SharedFragmentValueOverrides contains types not already present in archetype's composition,
	 * then those elements will be ignored (there will be an ensure failing).
	 * @param SharedFragmentValueOverrides is expected to contain only instance of types already
	 *    present in given archetypes FMassArchetypeSharedFragmentValues
	 */
	template<typename TSharedStruct>
	requires std::is_same_v<typename TDecay<TSharedStruct>::Type, FSharedStruct> || std::is_same_v<typename TDecay<TSharedStruct>::Type, FConstSharedStruct>
	void SetSharedFragmentsData(const FMassEntityHandle Entity, TArrayView<TSharedStruct> SharedFragmentValueOverrides)
	{
		FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(Entity.Index);

		// Gets or adds a new chunk that will hold the new entity with the new shared values
		FMassArchetypeSharedFragmentValues NewSharedFragmentValues(Chunks[EntityInChunkHandle.ChunkIndex].GetSharedFragmentValues());
		NewSharedFragmentValues.ReplaceSharedFragments<TSharedStruct>(SharedFragmentValueOverrides);
		NewSharedFragmentValues.Sort();

		SetSharedFragmentsData(Entity, EntityInChunkHandle, MoveTemp(NewSharedFragmentValues));
	}

protected:
	UE_API void SetSharedFragmentsData(FMassEntityHandle Entity, FMassEntityInChunkDataHandle EntityInChunkHandle, FMassArchetypeSharedFragmentValues&& SharedFragmentValues);

	FMassArchetypeEntityCollection::FArchetypeEntityRange PrepareNextEntitiesSpanInternal(TConstArrayView<FMassEntityHandle> Entities, const FMassArchetypeSharedFragmentValues& InSharedFragmentValues, const int32 StartingChunk = 0);
	void BatchRemoveEntitiesInternal(const int32 ChunkIndex, const int32 StartIndexWithinChunk, const int32 NumberToRemove);

	/** Outcome of TryResolveEntityRange: a chunk and entity count to process, an empty range, or an invalid range. */
	struct FResolvedEntityRange
	{
		FResolvedEntityRange() = default;
		FResolvedEntityRange(FMassArchetypeChunk& InChunk, const int32 InLength)
			: Chunk(&InChunk), Length(InLength)
		{
		}

		/** False for ranges TryResolveEntityRange rejected; those must not be processed. */
		bool IsValid() const
		{
			return Chunk != nullptr;
		}

		/** True when the range resolves to no entities at all, in which case the chunk holds no accessible data. */
		bool IsEmpty() const
		{
			return Length == 0;
		}

		FMassArchetypeChunk& GetChunkChecked() const
		{
			checkf(Chunk && Length > 0, TEXT("Only ranges resolving to at least one entity have accessible chunk data"));
			return *Chunk;
		}

		/** The resolved entity count, 0 for empty as well as invalid ranges. */
		int32 GetLength() const
		{
			return Length;
		}

	private:
		FMassArchetypeChunk* Chunk = nullptr;
		int32 Length = 0;
	};

	/**
	 * Validates EntityRange against the archetype's current chunks and resolves the "Length == 0 means to the
	 * end of the chunk" encoding (see CalculateRangeLength).
	 * Invalid ranges - nonexistent chunk, entities past the chunk's current population (stale entity
	 * collection), or otherwise malformed - are reported via CallerName on every occurrence (no throttling)
	 * and resolve to INDEX_NONE; callers must not process them.
	 * A resolved length of 0 means no entities, in which case the chunk's entity array may not be
	 * allocated at all - do not access it.
	 * @param EntityRange the range to validate and resolve
	 * @param CallerName the name reported by the ensure messages when the range is rejected
	 * @return the resolved entity count, or INDEX_NONE for rejected ranges
	 */
	int32 TryResolveRangeLength(const FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange
		, const ANSICHAR* CallerName) const;

	/**
	 * TryResolveRangeLength paired with the range's chunk.
	 * The resolved chunk is invalidated by any chunk add or remove.
	 * Acquires no ChunkIterationDetector scope; that is the caller's responsibility.
	 * @param EntityRange the range to validate and resolve
	 * @param CallerName the name reported by the ensure messages when the range is rejected
	 * @return the resolved chunk and entity count; invalid (IsValid() == false) for rejected ranges
	 */
	FResolvedEntityRange TryResolveEntityRange(const FMassArchetypeEntityCollection::FArchetypeEntityRange EntityRange
		, const ANSICHAR* CallerName);

	struct FTransientChunkLocation
	{
		uint8* RawChunkMemory;
		int32 IndexWithinChunk;
	};

	void MoveFragmentsToAnotherArchetypeInternal(FMassArchetypeData& TargetArchetype, FMassArchetypeChunk& TargetChunk, int32 NewIndexWithinChunk
		, FMassArchetypeChunk& SourceChunk, int32 OriginalIndexWithinChunk, int32 ElementsNum);
	void MoveFragmentsToNewLocationInternal(FTransientChunkLocation Target, const FTransientChunkLocation Source, const int32 NumberToMove);
	void ConfigureFragments(const FMassEntityManager& EntityManager);
	/** Populates ChunkFragmentsTemplate from CompositionBitSet's chunk-fragment types, sorted for stable binding order. */
	void BuildChunkFragmentsTemplate();

	void BindEntityRequirements(FMassExecutionContext& RunContext, const FMassFragmentIndicesMapping& EntityFragmentsMapping, FMassArchetypeChunk& Chunk, const int32 SubchunkStart, const int32 SubchunkLength);
	void BindChunkFragmentRequirements(FMassExecutionContext& RunContext, const FMassFragmentIndicesMapping& ChunkFragmentsMapping, FMassArchetypeChunk& Chunk);
	void BindConstSharedFragmentRequirements(FMassExecutionContext& RunContext, const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassFragmentIndicesMapping& ChunkFragmentsMapping);
	void BindSharedFragmentRequirements(FMassExecutionContext& RunContext, FMassArchetypeSharedFragmentValues& SharedFragmentValues, const FMassFragmentIndicesMapping& ChunkFragmentsMapping);

	FMassArchetypeChunk& GetOrAddChunk(const FMassArchetypeSharedFragmentValues& SharedFragmentValues, int32& OutAbsoluteIndex, int32& OutIndexWithinChunk);

	/**
	 * Pulls FirstChunkWithSpaceHint and the relevant FirstChunkWithSpaceHintByHash entry down to ChunkIndex.
	 * Every code path that reduces Chunks[ChunkIndex]'s instance count must call this, after the decrement, or GetOrAddChunk
	 * and PrepareNextEntitiesSpanInternal can start skipping a chunk that has space, and compaction can skip an archetype
	 * whose shared-values group holds several partial chunks. Callers hold
	 * ChunkIterationDetector write access (CompactEntities excepted, see the hint members' comment).
	 * ChunkSharedFragmentValues may be read either side of the decrement: a chunk's values only change via
	 * Recycle(), which requires NumInstances == 0.
	 *
	 * @param bChunkIsNowEmpty whether Chunks[ChunkIndex] has zero instances *after* the decrement; when true,
	 *   every per-hash entry gets pulled down, since an empty chunk can be recycled by any group.
	 * @param NumInstancesRemoved how many instances the decrement removed from Chunks[ChunkIndex]; added to the chunk's
	 *   current count to tell whether it was full before the decrement. A chunk that was full before it and is partial
	 *   after it adds a partial chunk to its group, which raises bMayHaveCompactableChunks.
	 */
	void InvalidateChunkSpaceHint(int32 ChunkIndex, const FMassArchetypeSharedFragmentValues& ChunkSharedFragmentValues, bool bChunkIsNowEmpty
		, int32 NumInstancesRemoved);

	/**
	 * Removes the empty chunks at the end of Chunks. Only trailing chunks can go, since removing any other would shift
	 * the absolute indices stored in EntityMap. The caller must hold ChunkIterationDetector write access.
	 */
	void TrimTrailingEmptyChunks();

private:
	/** 
	 *  Ensure-checked read of FirstChunkWithSpaceHint, used to seed every placement scan: a value past
	 *  Chunks.Num() means some path decremented an instance count without calling InvalidateChunkSpaceHint(),
	 *  and gets repaired to 0 (still correct, just pre-hint slow). *
	 */
	int32 GetCheckedFirstChunkWithSpaceHint();

	/**
	 * Produces the chunk GetOrAddChunk and PrepareNextEntitiesSpanInternal place entities into, always succeeding.
	 * Starting at StartingChunk, looks for a non-empty, not-yet-full chunk whose shared values match SharedFragmentValues.
	 * Failing that, recycles the lowest empty chunk in that range, or appends a new one.
	 * Advances FirstChunkWithSpaceHint across the run of exactly-full chunks the scan actually visits, so nothing
	 * advances while StartingChunk is above the hint.
	 * That advance preserves "hint <= index of the lowest not-exactly-full chunk".
	 * Callers must hold ChunkIterationDetector write access.
	 * This function acquires no access scope of its own.
	 * @param SharedFragmentValues The values group the entities being placed belong to.
	 * @param StartingChunk Index of the first chunk to consider.
	 * @param PerHashHint Optional FirstChunkWithSpaceHintByHash entry for SharedFragmentValues' hash.
	 *   Advanced across the run of chunks unusable for this group starting at the entry itself.
	 *   Requires StartingChunk == *PerHashHint, since the advance fires only on the chunk the entry names.
	 *   Null when the caller does not consult the map.
	 *   Nothing here may insert into FirstChunkWithSpaceHintByHash, which would invalidate the pointer.
	 * @param bStopAtMatchingEmptyChunk When true the scan ends at the first empty chunk whose stale values match,
	 *   costing a later same-group partial chunk that would have packed better.
	 *   True suits a caller whose next scan cannot start lower, as BatchAddEntities reseeds each range at the chunk
	 *   the previous one filled, forfeiting any chunk passed over for the rest of the batch.
	 * @param OutIndexWithinChunk Offset the caller's entities go at, being the chunk's instance count before this call.
	 *   Zero for a recycled or newly appended chunk.
	 * @return Index into Chunks of a chunk holding SharedFragmentValues with room for at least one entity.
	 *   Appending invalidates references into Chunks, so callers re-resolve through the index.
	 */
	int32 AcquireChunkForPlacement(const FMassArchetypeSharedFragmentValues& SharedFragmentValues, const int32 StartingChunk
		, int32* PerHashHint, const bool bStopAtMatchingEmptyChunk, int32& OutIndexWithinChunk);

	/** Handles per-chunk bind/check/execute for a single subchunk range.
	 *  Returns the number of entities actually executed (for limiter budget).
	 *  @param InOutPrevSharedHash non-null = hash-optimize shared binding; null = always bind. */
	int32 ExecuteForSubchunk(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
		, const FMassQueryRequirementIndicesMapping& RequirementMapping
		, int32 ChunkIndex, int32 SubchunkStart, int32 SubchunkLength
		, const FMassQueryExecutionFilter& Filter, uint32* InOutPrevSharedHash);

	/** Evaluates EntityFilter, finds contiguous runs of passing entities, executes each.
	 *  Returns total passing entity count. */
	int32 ExecuteFilteredSubranges(FMassExecutionContext& RunContext, const FMassExecuteFunction& Function
		, const FMassFragmentIndicesMapping& EntityFragmentsMapping
		, FMassArchetypeChunk& Chunk, int32 SubchunkStart, int32 SubchunkLength
		, const FMassEntityFilterFunction& EntityFilter);

	int32 AddEntityInternal(FMassEntityHandle Entity, const FMassArchetypeSharedFragmentValues& InSharedFragmentValues);
	void RemoveEntityInternal(const int32 AbsoluteIndex);

	/**
	 * Called once at the end of every operation that removed at least one entity, after EntityMap reflects the removal.
	 * The batch paths only update EntityMap after their last BatchRemoveEntitiesInternal call, so the empty state cannot
	 * be acted on from inside the trailing chunk removal.
	 */
	void HandleEntitiesRemoved();

#if WITH_MASSENTITY_DEBUG
	/** Records the additions Change reports in the element statistics, as creation adds under FScopedSparseElementCreation. */
	UE_API void DebugCountSparseElementAdds(UE::Mass::FChunkSparseElements::FPresenceChange Change);
	/** Records the removals Change reports in the element statistics. */
	void DebugCountSparseElementRemoves(UE::Mass::FChunkSparseElements::FPresenceChange Change);
	/** Records NumEntities moved out of this archetype into the one created at TargetArchetypeDataVersion. */
	void DebugCountOutgoingMoves(uint32 TargetArchetypeDataVersion, int32 NumEntities);
	/** Clears the element statistics and restarts their frame count. */
	void DebugResetElementStats();
#else
	void DebugCountSparseElementAdds(UE::Mass::FChunkSparseElements::FPresenceChange)
	{
	}
	void DebugCountSparseElementRemoves(UE::Mass::FChunkSparseElements::FPresenceChange)
	{
	}
#endif // WITH_MASSENTITY_DEBUG

	/**
	 * Shared per-entity fragment lookup backing the GetFragmentDataForEntity / GetMutableFragmentDataForEntity
	 * accessor families. Runs the external-access check with the caller's intent on the regular-fragment branch
	 * only - the sparse-element fallback is outside the detector's coverage.
	 */
	void* GetFragmentDataForEntityInternal(TNotNull<const UScriptStruct*> FragmentType, const FMassEntityHandle EntityHandle
		, UE::Mass::Debug::EFragmentAccessIntent Intent);
};


struct FMassArchetypeHelper
{
	FORCEINLINE static FMassArchetypeData* ArchetypeDataFromHandle(const FMassArchetypeHandle& ArchetypeHandle)
	{
		return ArchetypeHandle.DataPtr.Get();
	}
	FORCEINLINE static FMassArchetypeData& ArchetypeDataFromHandleChecked(const FMassArchetypeHandle& ArchetypeHandle)
	{
		check(ArchetypeHandle.IsValid());
		return *ArchetypeHandle.DataPtr.Get();
	}
	FORCEINLINE static FMassArchetypeHandle ArchetypeHandleFromData(const TSharedPtr<FMassArchetypeData>& Archetype)
	{
		return FMassArchetypeHandle(Archetype);
	}

	/**
	 * Determines whether given Archetype matches given Requirements. In case of failure to match and if WITH_MASSENTITY_DEBUG
	 * the function will also log the reasons for said failure (at VeryVerbose level).
	 * @param bBailOutOnFirstFail if true will skip the remaining tests as soon as a single mismatch is detected. This option
	 *	is used when looking for matching archetypes. For debugging purposes use `false` to list all the mismatching elements.
	 */
#if WITH_MASSENTITY_DEBUG
	UE_API static bool DoesArchetypeMatchRequirements(const FMassArchetypeData& Archetype, const FMassFragmentRequirements& Requirements
		, const bool bBailOutOnFirstFail = true, FOutputDevice* OutputDevice = nullptr);
#endif // WITH_MASSENTITY_DEBUG

	UE_API static bool DoesArchetypeMatchRequirements(const FMassArchetypeData& Archetype, const FMassFragmentRequirements& Requirements);
	UE_API static bool DoesArchetypeMatchRequirements(const FMassArchetypeCompositionDescriptor& ArchetypeComposition, const FMassFragmentRequirements& Requirements);
	UE_API static bool DoesArchetypeMatchRequirements(const FMassElementBitSet& ArchetypeCompositionBitSet, const FMassFragmentRequirements& Requirements);
};

//-----------------------------------------------------------------------------
// INLINES
//-----------------------------------------------------------------------------
inline const UE::Mass::FArchetypeGroups& FMassArchetypeData::GetGroups() const
{
	return Groups;
}

inline bool FMassArchetypeData::IsInGroup(const UE::Mass::FArchetypeGroupHandle GroupHandle) const
{
	if (GroupHandle.IsValid())
	{
		UE::Mass::FArchetypeGroupID FoundGroupID = Groups.GetID(GroupHandle.GetGroupType());
		return FoundGroupID.IsValid() && FoundGroupID == GroupHandle.GetGroupID();
	}
	return false;
}

inline bool FMassArchetypeData::IsInGroupOfType(const UE::Mass::FArchetypeGroupType GroupType) const
{
	return Groups.ContainsType(GroupType);
}

inline uint32 FMassArchetypeData::GetCreatedArchetypeDataVersion() const
{
	return CreatedArchetypeDataVersion;
}

inline uint32 FMassArchetypeData::GetEntityOrderVersion() const
{
	return EntityOrderVersion;
}

inline uint32 FMassArchetypeData::GetArchetypeVersion() const
{
	return ArchetypeVersion;
}

inline const FMassElementBitSet& FMassArchetypeData::GetCompositionBitSet() const
{
	return CompositionBitSet;
}

inline FMassArchetypeCompositionDescriptor FMassArchetypeData::GetCompositionDescriptor() const
{
	return FMassArchetypeCompositionDescriptor(CompositionBitSet);
}

template<typename TStruct>
void FMassArchetypeData::SetFragmentsData(const FMassEntityHandle Entity, TConstArrayView<TStruct> FragmentSources)
{
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	FMassEntityInChunkDataHandle EntityInChunkHandle = MakeEntityHandle(Entity);

	for (const TStruct& Instance : FragmentSources)
	{
		const UScriptStruct* FragmentType = Instance.GetScriptStruct();
		check(FragmentType);

		if (UE::Mass::IsSparse(FragmentType) == false)
		{
			const int32 FragmentIndex = FragmentIndexMap.FindChecked(FragmentType);
			void* FragmentMemory = GetFragmentData(FragmentIndex, EntityInChunkHandle);
			FragmentType->CopyScriptStruct(FragmentMemory, Instance.GetMemory());
		}
		else
		{
			UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
			bSparseElementsBitSetDirty = true;
			UE::Mass::FChunkSparseElements& SparseElements = Chunks[EntityInChunkHandle.ChunkIndex].GetSparseElements(NumEntitiesPerChunk);
			DebugCountSparseElementAdds(SparseElements.Add(EntityInChunkHandle, FragmentType));
			FStructView _ = SparseElementsStorage->AddElementInstanceToEntity(Entity, Instance);
		}
	}
}

template<typename TStruct>
void FMassArchetypeData::SetFragmentData(FMassArchetypeEntityCollection::FConstEntityRangeArrayView EntityRangeContainer, const TStruct& FragmentSource)
{
	check(FragmentSource.IsValid());
	const UScriptStruct* FragmentType = FragmentSource.GetScriptStruct();
	check(FragmentType);

	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	if (UE::Mass::IsSparse(FragmentType) == false)
	{
		const int32* FragmentIndex = FragmentIndexMap.Find(FragmentType);
		if (LIKELY(FragmentIndex))
		{
#if WITH_MASSENTITY_DEBUG
			if (UNLIKELY(UE::Mass::Debug::GDetectExternalFragmentAccessMode > 0))
			{
				DebugCheckExternalAccess(UE::Mass::Debug::EFragmentAccessIntent::Write, FragmentType);
			}
#endif
			const int32 FragmentTypeSize = FragmentType->GetStructureSize();
			const uint8* FragmentSourceMemory = FragmentSource.GetMemory();
			check(FragmentSourceMemory);

			for (FMassArchetypeChunkIterator ChunkIterator(EntityRangeContainer); ChunkIterator; ++ChunkIterator)
			{
				uint8* FragmentMemory = static_cast<uint8*>(FragmentConfigs[*FragmentIndex].GetFragmentData(Chunks[ChunkIterator->ChunkIndex].GetRawMemory(), ChunkIterator->SubchunkStart));
				// Note that we cannot handle the copying with a single FragmentType->CopyScriptStruct call
				// because we have a single FragmentSource instance we're using as a copy source (i.e. we don't have a source array).
				for (int i = ChunkIterator->Length; i; --i, FragmentMemory += FragmentTypeSize)
				{
					FragmentType->CopyScriptStruct(FragmentMemory, FragmentSourceMemory);
				}
			}
		}
		else
		{
			UE_LOGF(LogMass, Warning
				, "Attempting to set value of fragment of type %ls, while it's not part of the archetype's composition"
				, *FragmentType->GetName());
		}
	}
	else
	{
		UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
		bSparseElementsBitSetDirty = true;
		for (FMassArchetypeChunkIterator ChunkIterator(EntityRangeContainer); ChunkIterator; ++ChunkIterator)
		{
			FMassArchetypeChunk& Chunk = Chunks[ChunkIterator->ChunkIndex];
			const FMassArchetypeEntityCollection::FArchetypeEntityRange& EntityRange = *ChunkIterator;

			UE::Mass::FChunkSparseElements& SparseElements = Chunk.GetSparseElements(NumEntitiesPerChunk);
			DebugCountSparseElementAdds(SparseElements.BatchAdd(FragmentType, EntityRange.SubchunkStart, EntityRange.Length));

			const FMassEntityHandle* EntitiesArray = Chunk.GetEntityArray(EntityListOffsetWithinChunk);
			TArrayView<const FMassEntityHandle> EntityHandlesView(&EntitiesArray[EntityRange.SubchunkStart], EntityRange.Length);
			SparseElementsStorage->BatchAddElementInstancesToEntities(EntityHandlesView, FragmentSource);
		}
	}
}

inline bool FMassArchetypeData::ContainsAnySparseData() const
{
	return !GetSparseElementsBitSet().IsEmpty();
}

inline bool FMassArchetypeData::ContainsSparseElement(TNotNull<const UScriptStruct*> ElementType) const
{
	return GetSparseElementsBitSet().Contains(ElementType);
}

inline const FMassElementBitSet& FMassArchetypeData::GetSparseElementsBitSet() const
{
	{
		UE_MT_SCOPED_READ_ACCESS(SparseElementsCacheDetector);
		if (bSparseElementsBitSetDirty == false)
		{
			return CachedSparseElementsBitSet;
		}
	}

	// The rebuild mutates the cache members despite the accessor being const, so it requires exclusive
	// access to the sparse presence state. A read scope would not do: read-read never conflicts, so two
	// threads rebuilding concurrently would corrupt the cache without tripping the detector. Iterating
	// Chunks only reads the array's structure, hence the read scope on ChunkIterationDetector.
	// Note that the returned reference escapes both scopes - a caller holding it across a concurrent
	// rebuild is a race the detectors cannot see.
	UE_MT_SCOPED_WRITE_ACCESS(SparseElementsCacheDetector);
	UE_MT_SCOPED_READ_ACCESS(ChunkIterationDetector);

	CachedSparseElementsBitSet.Reset();
	for (const FMassArchetypeChunk& Chunk : Chunks)
	{
		if (Chunk.HasSparseElements())
		{
			CachedSparseElementsBitSet += Chunk.GetSparseElementsUnsafe().GetSparseElementsPresent();
		}
	}
	bSparseElementsBitSetDirty = false;

	return CachedSparseElementsBitSet;
}

#undef UE_API
