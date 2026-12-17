// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/SparseArray.h"
#include "AutoRTFM.h"
#include "GenericPlatform/GenericPlatformMath.h"
#include "Mass/EntityHandle.h"
#include "Mass/Element.h"
#include "Mass/EntityMacros.h"
#include "StructUtils/StructView.h"
#include "MassCoreConcepts.h"
#include "UObject/ObjectKey.h"
#include "StructUtils/StructArrayView.h"
#include "Templates/Function.h"

#include <atomic>
#include <type_traits>

#define UE_API MASSCORE_API

/**
 * Known limitations:
 * - doesn't support reloading ScriptStruct types
 */

struct FMassEntityManager;

namespace UE::Mass
{

struct FSparseElementIterator;

/**
 * A callable the typed ForEachElement overloads can invoke per element: as (TElement&) or as (TElement&, int32 EntityIndex).
 * TElement is const-qualified for the const overloads.
 */
template<typename TCallable, typename TElement>
concept CSparseElementVisitor = std::is_invocable_v<TCallable&, TElement&, int32> || std::is_invocable_v<TCallable&, TElement&>;

/**
 * Storage type for hosting instances of sparse elements.
 *
 * Sparse elements are optional tags and fragments that can be added to an entity without causing it to
 * change archetypes. Sparse elements are not part of Archetype's composition - instead, data on which
 * entity has which elements is stored per archetype chunk. Sparse tags live there (since they don't contain
 * any data per instance). Sparse fragment instances live in FSparseElementsStorage.
 *
 * FSparseElementsStorage provides a way iterate through all instances of a given sparse element type,
 * using UE::Mass::FSparseElementIterator. To create one call FMassEntityManager::CreateSparseElementsIterator
 * A walk that does not change the storage goes through ForEachElement instead, reached via FMassEntityManager::ForEachSparseElement.
 *
 * Sparse fragment instances are stored in per-type pools (FSparseElementsStorage::FTypePool) which store data in
 * chunks (FSparseElementsStorage::FPackedStructDataChunk), and each chunk contains uniform array of instances
 * of the hosted struct type, along with a bitset indicating which elements are valid (i.e. "set").
 *
 * A sparse fragment's destructor must not add or remove sparse elements, configure sparse element types or drop pools,
 * in the storage destroying the fragment or in any other.
 * The storage destroying the fragment goes on using its pools once the destructor has returned, and any of those calls can relocate or destroy them.
 * Outside Shipping builds, where DO_CHECK is enabled, such a call on the storage destroying the fragment is fatal.
 * Outside Shipping builds, such a call on any other storage, or on that one where DO_CHECK is disabled,
 * is reported through an ensure where DO_ENSURE is enabled, unless it is an add or a removal that returns before reaching a pool.
 * A Shipping build detects none of these calls.
 * A fragment is no longer found by its storage's lookups, iteration and element counts once its destructor has started.
 *
 * Do not use directly. The storage is to be accessed via FMassEntityManager and other means that forward their
 * calls to the entity manager.
 */
struct FSparseElementsStorage
{
private:
	friend FSparseElementIterator;
	struct FTypePool;

public:
	struct FTypeConfig
	{
		FTypeConfig(TNotNull<const UScriptStruct*> InElementType)
			: AllocSizePerElement(InElementType->GetStructureSize())
			, ElementAlignment(InElementType->GetMinAlignment())
			, ElementType(InElementType)
		{
		}
		FTypeConfig(const FTypeConfig&) = default;

		SIZE_T GetElementSize() const
		{
			return AllocSizePerElement;
		}

		/** @return the element type's required alignment, as passed to FMemory::Malloc when allocating a chunk. */
		int32 GetElementAlignment() const
		{
			return ElementAlignment;
		}

		const UScriptStruct* GetType() const
		{
			return ElementType;
		}

		/**
		 * Converts down to a power of 2 and sets ElementsPerChunk and ChunkIndexShift
		 * @return actual value used for ElementsPerChunk
		 */
		uint32 SetElementsPerChunk(uint32 InElementsPerChunk)
		{
			constexpr uint32 MinElementsPerChunk = 1u << 5;
			constexpr uint32 MaxChunkShift = 32 - 5;
			InElementsPerChunk = FMath::Max(InElementsPerChunk, MinElementsPerChunk);
			ChunkIndexShift = FMath::FloorLog2(InElementsPerChunk);
			check(ChunkIndexShift < MaxChunkShift);
			ElementsPerChunk = (1u << ChunkIndexShift);
			ElementIndexMask = ElementsPerChunk - 1;
			return ElementsPerChunk;
		}

		uint32 GetChunkIndexShift() const
		{
			return ChunkIndexShift;
		}

		uint32 GetElementsPerChunk() const
		{
			return ElementsPerChunk;
		}

	private:
		friend FTypePool;
		FTypeConfig();
		static constexpr int32 DefaultChunkIndexShift = 7;
		uint32 ChunkIndexShift = DefaultChunkIndexShift;
		uint32 ElementsPerChunk = 1 << DefaultChunkIndexShift;
		uint32 ElementIndexMask = (1 << DefaultChunkIndexShift) - 1;
		const SIZE_T AllocSizePerElement = 0;
		const int32 ElementAlignment = DEFAULT_ALIGNMENT;
		TNotNull<const UScriptStruct*> ElementType;
	};

private:
	struct FPackedStructDataChunk
	{
		uint8* RawMemory = nullptr;
		TBitArray<> OccupationMask;
		/**
		 * The number of set bits in OccupationMask, plus one for each element of this chunk whose destructor FTypePool::Remove is running.
		 * FTypePool's destructor clears bits without lowering it,
		 * so a removal made from an element's destructor cannot release the chunk it is walking.
		 */
		uint32 NumElements = 0;

		FPackedStructDataChunk() = default;

		FPackedStructDataChunk(const FPackedStructDataChunk&) = delete;
		FPackedStructDataChunk& operator=(const FPackedStructDataChunk&) = delete;

		/** Move constructor required since the array holding FPackedStructDataChunk instances will get reallocated */
		FPackedStructDataChunk(FPackedStructDataChunk&& Other)
			: RawMemory(Other.RawMemory)
			, OccupationMask(MoveTemp(Other.OccupationMask))
			, NumElements(Other.NumElements)
#if WITH_MASSENTITY_DEBUG
			, DebugMallocAlignment(Other.DebugMallocAlignment)
#endif // WITH_MASSENTITY_DEBUG
		{
			Other.RawMemory = nullptr;
			Other.NumElements = 0;
		}

		FPackedStructDataChunk& operator=(FPackedStructDataChunk&& Other)
		{
			if (this != &Other)
			{
				if (RawMemory)
				{
					FMemory::Free(RawMemory);
				}

				RawMemory = Other.RawMemory;
				OccupationMask = MoveTemp(Other.OccupationMask);
				NumElements = Other.NumElements;
#if WITH_MASSENTITY_DEBUG
				DebugMallocAlignment = Other.DebugMallocAlignment;
#endif // WITH_MASSENTITY_DEBUG

				Other.RawMemory = nullptr;
				Other.NumElements = 0;
			}
			return *this;
		}

		~FPackedStructDataChunk()
		{
			if (RawMemory != nullptr)
			{
				FMemory::Free(RawMemory);
				RawMemory = nullptr;
			}
		}

		void Init(const int32 MaxElements, const SIZE_T ElementSize, const int32 ElementAlignment)
		{
			OccupationMask.Init(false, MaxElements);
#if WITH_MASSENTITY_DEBUG
			DebugMallocAlignment = ElementAlignment;
#endif // WITH_MASSENTITY_DEBUG
			// the chunk hosts a uniform array of the element type, so the base pointer needs the type's own alignment
			RawMemory = static_cast<uint8*>(FMemory::Malloc(MaxElements * ElementSize, static_cast<uint32>(ElementAlignment)));
		}

		bool HasElement(const uint32 ElementIndex) const
		{
			return OccupationMask.IsValidIndex(ElementIndex) && OccupationMask[ElementIndex];
		}

		/** @return the element's memory, or null when this chunk holds no element at ElementIndex */
		uint8* GetElement(const uint32 ElementIndex, const SIZE_T ElementSize)
		{
			return HasElement(ElementIndex) ? &RawMemory[ElementSize * ElementIndex] : nullptr;
		}

		const uint8* GetElement(const uint32 ElementIndex, const SIZE_T ElementSize) const
		{
			return HasElement(ElementIndex) ? &RawMemory[ElementSize * ElementIndex] : nullptr;
		}

		/** returns uninitialized memory, to be initialized by the caller */
		uint8* Add(const uint32 ElementIndex, const SIZE_T ElementSize)
		{
			checkSlow(HasElement(ElementIndex) == false);
			OccupationMask[ElementIndex] = true;
			++NumElements;
			return &RawMemory[ElementSize * ElementIndex];
		}

#if WITH_MASSENTITY_DEBUG
		/**
		 * The alignment Init passed to FMemory::Malloc for RawMemory, so tests can check the request independently of the allocator.
		 * INDEX_NONE until recorded, since DEFAULT_ALIGNMENT is 0.
		 */
		int32 DebugMallocAlignment = INDEX_NONE;
#endif // WITH_MASSENTITY_DEBUG

	private:
		friend FTypePool;
		uint8* GetElementUnsafe(const uint32 ElementIndex, const SIZE_T ElementSize) const
		{
			return &RawMemory[ElementSize * ElementIndex];
		}
	};

	struct FTypePool
	{
		FTypePool() = default;
		FTypePool(const FTypeConfig& InConfig)
			: Config(InConfig)
		{
		}
		UE_API ~FTypePool();

		TNotNull<uint8*> Add(uint32 EntityIndex);
		TNotNull<uint8*> Add(uint32 EntityIndex, TNotNull<const uint8*> SourceData);
		TNotNull<uint8*> AddMove(uint32 EntityIndex, TNotNull<uint8*> SourceData);
		FStructView Add_GetView(uint32 EntityIndex);
		bool Remove(uint32 EntityIndex);
		FConstStructView Get(uint32 EntityIndex) const;
		FStructView GetMutable(uint32 EntityIndex);
		FStructView GetOrCreateMutable(uint32 EntityIndex);

		uint32 GetNumElements() const
		{
			return NumElements;
		}

		UE_API static FTypePool& GetDummyPool();

	private:
		friend FSparseElementIterator;
		friend FSparseElementsStorage;

		uint32 GetChunkIndex(const uint32 EntityIndex) const
		{
			return EntityIndex >> Config.ChunkIndexShift;
		}

		uint32 GetElementIndex(const uint32 EntityIndex) const
		{
			return EntityIndex & Config.ElementIndexMask;
		}

		FPackedStructDataChunk* GetPackedData(uint32 ChunkIndex);
		const FPackedStructDataChunk* GetPackedData(uint32 ChunkIndex) const;
		FPackedStructDataChunk& GetOrCreatePackedData(uint32 ChunkIndex);

		/**
		 * Called with the index of a chunk that has just lost its last element.
		 * Moves that chunk into SpareChunks while that holds fewer than mass.sparse.MaxSpareChunksPerPool, otherwise frees its memory,
		 * and removes it from Chunks.
		 */
		void ReleaseEmptyChunk(uint32 EmptiedChunkIndex);

		void GetChunkAndElementIndex(const uint32 EntityIndex, uint32& OutChunkIndex, uint32& OutElementIndex) const
		{
			OutChunkIndex = GetChunkIndex(EntityIndex);
			OutElementIndex = GetElementIndex(EntityIndex);
		}

		/**
		 * Keyed by chunk index.
		 * A slot is allocated while its chunk is initialized, from GetOrCreatePackedData, and freed by ReleaseEmptyChunk.
		 * The array is never shrunk, so its slot count stays one past the highest chunk index the pool has hosted.
		 */
		TSparseArray<FPackedStructDataChunk> Chunks;
		/**
		 * Changes whenever a chunk enters or leaves Chunks, the only events that relocate Chunks' storage or destroy a chunk.
		 * A chunk pointer taken from Chunks stays valid while this value is unchanged.
		 * ConfigureType continues the count in a pool it reconstructs, so the new pool repeats no value of the one it replaces.
		 */
		uint32 ChunkLayoutSerial = 0;
		/** Number of instances of this pool's element type, not counting one whose destructor is running. */
		uint32 NumElements = 0;
		/**
		 * Emptied chunks, each keeping its element memory and all-false occupation mask, handed to the next chunks that need initializing.
		 * Every chunk of a pool shares Config's element count, size and alignment, so any chunk can take any of them.
		 * Parking stops at mass.sparse.MaxSpareChunksPerPool; a pool already holding more keeps them until they are reused.
		 */
		TArray<FPackedStructDataChunk> SpareChunks;
		const FTypeConfig Config;
	};

public:
	FSparseElementsStorage() = default;
	/** Destroys the stored elements through Deinitialize, so that their destructors run under the same reentry check as every other removal. */
	~FSparseElementsStorage()
	{
		Deinitialize();
	}
	FSparseElementsStorage(const FSparseElementsStorage&) = delete;
	FSparseElementsStorage& operator=(const FSparseElementsStorage&) = delete;

	UE_API void Deinitialize();

	/**
	 * Destroys every stored instance of the given element types and drops their pools, part of the module-unload InstanceData sweep.
	 * Must run while the types are still valid - the pool destructor runs the elements' struct destructors.
	 * Indices come from the bitset rather than type lookups, so the call stays correct for types the tracker has already quarantined.
	 */
	UE_API void DropTypePools(const FMassElementBitSet& ElementTypes);

	/**
	 * Creates and instance of FSparseElementIterator that can be used to iterate over all available
	 * instances of sparse fragment of type ElementType
	 */
	FSparseElementIterator CreateElementIterator(TNotNull<const UScriptStruct*> ElementType);

	/**
	 * Calls Callable for every stored instance of T, in ascending entity index order.
	 * Callable must not add or remove sparse elements of any type on this storage, nor call its ConfigureType, DropTypePools or Deinitialize.
	 * The walk holds a reference to T's pool and pointers into that pool's chunk array and chunk memory.
	 * Creating a pool, by the first add or ConfigureType of a type this storage has no pool for, can relocate every pool.
	 * Adding elements of T can relocate the pool's chunk array, and removing them can free the chunk being walked.
	 * DropTypePools and Deinitialize destroy pools.
	 * The calls among those that leave the walked pool alone are forbidden all the same, since the check does not tell them apart.
	 * The one exception is a RemoveEntity call for an entity that holds no element in any pool of the types named: it changes nothing and is allowed.
	 * Where DO_CHECK is enabled outside Shipping builds a forbidden call made from Callable is fatal,
	 * unless a test scope outside Test builds makes it recoverable, in which case the call is refused.
	 * The reference-returning AddElementToEntity<T> stays fatal under such a test scope:
	 * its own check on the refused add's invalid view is not recoverable.
	 * One made by another thread during the walk is caught only if it reads the walk's count after the walk has raised it.
	 * Where DO_CHECK is disabled, and in Shipping builds, none is detected, and the walk can go on to read relocated or freed memory.
	 * Writing through the element reference, lookups and nested ForEachElement calls are allowed.
	 * ForEachElement calls and lookups write no storage state but that count, an atomic kept where DO_CHECK is enabled outside Shipping builds;
	 * access to the elements themselves is for the callers to coordinate.
	 * Use FSparseElementIterator to remove elements while walking them, or collect in Callable and apply once this call has returned.
	 * An element can be visited from the moment an add has marked it stored, which is before its constructor or the copy of its value has run.
	 * A call made from a sparse element's destructor during Deinitialize or the storage's destructor can look up a pool that is already destroyed:
	 * those destroy every pool before they mark any of them as gone.
	 * @param Callable invoked once per element, as (T&) or as (T&, int32 EntityIndex)
	 */
	template<CSparse T, CSparseElementVisitor<T> TCallable>
	requires CFragment<T>
	void ForEachElement(TCallable&& Callable)
	{
		FTypePool* TypePool = GetTypePool(T::StaticStruct());
		if (TypePool != nullptr && TypePool->GetNumElements() > 0)
		{
			const FScopedElementVisit VisitScope(*this);
			VisitPool<T>(*TypePool, Callable);
		}
	}

	/**
	 * Const flavor of the above, with the same contract.
	 * @param Callable invoked once per element, as (const T&) or as (const T&, int32 EntityIndex)
	 */
	template<CSparse T, CSparseElementVisitor<const T> TCallable>
	requires CFragment<T>
	void ForEachElement(TCallable&& Callable) const
	{
		const FTypePool* TypePool = GetTypePool(T::StaticStruct());
		if (TypePool != nullptr && TypePool->GetNumElements() > 0)
		{
			const FScopedElementVisit VisitScope(*this);
			VisitPool<const T>(*TypePool, Callable);
		}
	}

	/**
	 * Runtime-typed flavor of the above, with the same contract.
	 * Makes one indirect call per element, so prefer the typed flavor where the type is known at compile time.
	 * @param ElementType the sparse fragment type to visit; a type this storage has no pool for visits nothing
	 * @param Callable invoked once per element with a view of it and its entity index
	 */
	UE_API void ForEachElement(TNotNull<const UScriptStruct*> ElementType
		, TFunctionRef<void(FStructView /*Element*/, int32 /*EntityIndex*/)> Callable);

	/**
	 * The runtime-typed add path.
	 * The returned view is invalid when ElementType has no element type index, which GetOrCreateTypePool reports through an ensure.
	 * A call made from the destructor of an element this storage is destroying, or from a ForEachElement callable of this storage,
	 * is refused only where DO_CHECK is enabled outside Shipping builds:
	 * it is fatal, unless a test scope outside Test builds makes it recoverable, in which case the returned view is invalid.
	 * @return a view over the added element, or an invalid view if no element was added
	 */
	UE_API FStructView AddElementToEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType);

	/**
	 * Reference-returning overload of the above.
	 * An invalid view from that overload is fatal where DO_CHECK is enabled.
	 */
	template<CSparse T>
	requires CFragment<T>
	T& AddElementToEntity(FMassEntityHandle EntityHandle)
	{
		const FStructView ElementInstance = AddElementToEntity(EntityHandle, T::StaticStruct());
		checkf(ElementInstance.IsValid(), TEXT("%hs: no sparse element of type %s was added"), __FUNCTION__, *T::StaticStruct()->GetName());
		return ElementInstance.template Get<T>();
	}

	/** @return a view over the added element, or an invalid view where AddElementToEntity returns one */
	FStructView AddElementInstanceToEntity(FMassEntityHandle EntityHandle, const FConstStructView Instance)
	{
		const UScriptStruct* FragmentType = Instance.GetScriptStruct();
		checkfSlow(IsA<FMassFragment>(FragmentType) && IsSparse(FragmentType), TEXT("%s is not a sparse fragment type"), *GetNameSafe(FragmentType));
		FStructView ElementInstance = AddElementToEntity(EntityHandle, Instance.GetScriptStruct());
		if (ElementInstance.IsValid())
		{
			FragmentType->CopyScriptStruct(ElementInstance.GetMemory(), Instance.GetMemory());
		}
		return ElementInstance;
	}

	UE_API bool RemoveElementFromEntity(FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType);

	template<CSparse T>
	requires CFragment<T>
	bool RemoveElementFromEntity(FMassEntityHandle EntityHandle)
	{
		return RemoveElementFromEntity(EntityHandle, T::StaticStruct());
	}

	/**
	 * @param InOutEntityHandles may get modified by the function - sorted and invalid handles removed
	 */
	void BatchAddElementToEntities(TArray<FMassEntityHandle>& InOutEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements = nullptr);
	void BatchAddElementToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements = nullptr);

	template<CSparse T>
	requires CFragment<T>
	void BatchAddElementToEntities(TArray<FMassEntityHandle>& InOutEntityHandles, TArray<FStructView>* OutAddedElements = nullptr)
	{
		BatchAddElementToEntities(InOutEntityHandles, T::StaticStruct(), OutAddedElements);
	}

	/**
	 * Copy-adds the i-th element of FragmentPayload to InEntityHandles[i]. FragmentPayload.Num() must
	 * equal InEntityHandles.Num() and the payload's script struct determines the element type added.
	 */
	UE_API void BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, const FStructArrayView& FragmentPayload);
	/**
	 * Move-adds the i-th element of FragmentPayload to InEntityHandles[i] - prefer this overload when
	 * the caller owns the payload and won't reuse it. FragmentPayload's elements are left in a
	 * moved-from state. Same Num() and type rules as the const& overload.
	 */
	UE_API void BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, FStructArrayView&& FragmentPayload);
	/**
	 * Adds FragmentInstance (type and values) to each entity indicated by InEntityHandles
	 */
	UE_API void BatchAddElementInstancesToEntities(TArrayView<const FMassEntityHandle> InEntityHandles, FConstStructView FragmentInstance);

	/**
	 * @param InOutEntityHandles may get modified by the function - sorted and invalid handles removed
	 * @return num element instances actually removed
	 */
	int32 BatchRemoveElementFromEntities(TArray<FMassEntityHandle>& InOutEntityHandles, TNotNull<const UScriptStruct*> ElementType);
	int32 BatchRemoveElementFromEntities(TArrayView<const FMassEntityHandle> InEntityHandles, TNotNull<const UScriptStruct*> ElementType);

	/** @return num element instances actually removed */
	template<CSparse T>
	requires CFragment<T>
	int32 BatchRemoveElementFromEntities(TArray<FMassEntityHandle>& InOutEntityHandles)
	{
		return BatchRemoveElementFromEntities(InOutEntityHandles, T::StaticStruct());
	}

	/**
	 * Clears sparse elements instances belonging to entities indicated by EntityHandles
	 * Entity destruction calls this for every entity of an archetype chunk that has sparse bookkeeping, whatever the entity itself holds.
	 * A chunk has it once one of its entities has held a sparse element or tag, or an entity has moved in from a chunk that had it.
	 * Where DO_CHECK is enabled outside Shipping builds, a call made during a ForEachElement visit of this storage is fatal
	 * only if the entity holds an element of a type in Elements,
	 * and a call made from the destructor of an element this storage is destroying is fatal whatever the entity holds.
	 * A test scope outside Test builds makes either recoverable, in which case nothing is removed.
	 */
	UE_API void RemoveEntity(FMassEntityHandle EntityHandle, const FMassElementBitSet& Elements);

	/**
	 * Returns the number of instances of the given sparse element type, not counting one whose destructor is running.
	 */
	uint32 GetNumElementsOfType(TNotNull<const UScriptStruct*> ElementType) const
	{
		const FTypePool* TypePool = GetTypePool(ElementType);
		return TypePool ? TypePool->GetNumElements() : 0;
	}

	template<CSparse T>
	requires CFragment<T>
	uint32 GetNumElementsOfType() const
	{
		return GetNumElementsOfType(T::StaticStruct());
	}

	/**
	 * Checks whether there are any instances of the given sparse element type
	 */
	bool HasAnyElementsOfType(TNotNull<const UScriptStruct*> ElementType) const
	{
		const FTypePool* TypePool = GetTypePool(ElementType);
		return TypePool && (TypePool->GetNumElements() > 0);
	}

	template<CSparse T>
	requires CFragment<T>
	bool HasAnyElementsOfType() const
	{
		return HasAnyElementsOfType(T::StaticStruct());
	}

	UE_API FStructView GetMutableElementDataForEntity(const FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType);
	UE_API FConstStructView GetElementDataForEntity(const FMassEntityHandle EntityHandle, TNotNull<const UScriptStruct*> ElementType) const;

	UE_API void ConfigureType(TNotNull<const UScriptStruct*> ElementType, FTypeConfig& Config);

#if WITH_MASSENTITY_DEBUG
	/** Snapshot of one type pool's chunk bookkeeping, for tests asserting on chunk release, allocation reuse and alignment. */
	struct FDebugPoolLayout
	{
		/** Slots of the pool's chunk array, free ones included: one past the highest chunk index the pool has hosted. */
		int32 NumChunks = 0;
		/** Chunks currently in the pool, each holding an allocation. */
		int32 NumAllocatedChunks = 0;
		/** Emptied chunks parked for the next chunks that need initializing. */
		int32 NumSpareChunks = 0;
		/**
		 * The alignment passed to FMemory::Malloc for every allocated chunk of the pool.
		 * INDEX_NONE when none is allocated or when chunks disagree.
		 */
		int32 ChunkMallocAlignment = INDEX_NONE;
	};

	/** @return ElementType's pool layout, the FDebugPoolLayout defaults when this storage has no pool for it */
	UE_API FDebugPoolLayout DebugGetPoolLayout(TNotNull<const UScriptStruct*> ElementType) const;
#endif // WITH_MASSENTITY_DEBUG

private:
	template<typename TContainer>
	void BatchAddElementToEntities(TContainer InEntityHandles, TNotNull<const UScriptStruct*> ElementType, TArray<FStructView>* OutAddedElements);

	TSparseArray<FTypePool> TypePools;

#if DO_CHECK && !UE_BUILD_SHIPPING
	/**
	 * True while this storage runs element destructors.
	 * Every method that adds or removes elements, configures a type or drops pools tests it first and is fatal while it is set.
	 */
	bool bDestroyingElements = false;
	/**
	 * Number of ForEachElement calls walking a pool of this storage, on any thread.
	 * A call that finds no element to visit is not counted.
	 * The methods that test bDestroyingElements test it as well and are fatal while it is not zero,
	 * except RemoveEntity when it has no element to remove.
	 * Atomic since const ForEachElement calls can run on several threads at once.
	 * Mutable since a const walk has to be counted too.
	 * This is check bookkeeping that exists only where DO_CHECK is enabled outside Shipping builds, not storage state.
	 */
	mutable std::atomic<int32> NumActiveVisits = 0;
#endif // DO_CHECK && !UE_BUILD_SHIPPING

	/** Counts a ForEachElement call in NumActiveVisits for its own lifetime, where that member exists. */
	struct FScopedElementVisit
	{
#if DO_CHECK && !UE_BUILD_SHIPPING
		explicit FScopedElementVisit(const FSparseElementsStorage& InStorage)
			: Storage(InStorage)
		{
			// open because an atomic write aborts an AutoRTFM transaction
			UE_AUTORTFM_OPEN
			{
				Storage.NumActiveVisits.fetch_add(1, std::memory_order_relaxed);
			};
			// a transaction aborted while the callable runs unwinds without running the destructor
			// the handler is popped by the destructor and an abort runs it before unwinding, so it only runs while Storage is still alive
			AutoRTFM::PushOnAbortHandler(this, [&NumActiveVisits = Storage.NumActiveVisits]
				{
					NumActiveVisits.fetch_sub(1, std::memory_order_relaxed);
				});
		}

		~FScopedElementVisit()
		{
			UE_AUTORTFM_OPEN
			{
				Storage.NumActiveVisits.fetch_sub(1, std::memory_order_relaxed);
			};
			AutoRTFM::PopOnAbortHandler(this);
		}

		const FSparseElementsStorage& Storage;
#else
		// the constructor and destructor are user-provided so that declaring one does not count as an unreferenced local
		explicit FScopedElementVisit(const FSparseElementsStorage&) {}
		~FScopedElementVisit() {}
#endif // DO_CHECK && !UE_BUILD_SHIPPING

		FScopedElementVisit(const FScopedElementVisit&) = delete;
		FScopedElementVisit& operator=(const FScopedElementVisit&) = delete;
	};

	/**
	 * The walk of the typed ForEachElement overloads.
	 * @param Pool a pool whose element type is TElement, const qualifier aside
	 * @param Callable invoked once per element, as (TElement&) or as (TElement&, int32 EntityIndex)
	 */
	template<typename TElement, CSparseElementVisitor<TElement> TCallable>
	static void VisitPool(const FTypePool& Pool, TCallable& Callable);

	/**
	 * The chunk and occupation word scan every ForEachElement overload walks a pool with.
	 * Taken by value: the scan then owns its copy of the visitor, which is meant to let the compiler keep it out of memory across the calls.
	 * @param Visitor invoked once per stored element, in ascending entity index order,
	 *	as (uint8* ChunkMemory, uint32 ElementIndex, int32 EntityIndex), with ElementIndex the element's index within the chunk at ChunkMemory
	 */
	template<typename TVisitor>
	requires std::is_invocable_v<TVisitor&, uint8*, uint32, int32>
	static void ScanPool(const FTypePool& Pool, TVisitor Visitor);

	/**
	 * @param InTypeIndex if INDEX_NONE then the index will be calculated based on ElementType
	 * @return the pool hosting ElementType instances, or null when FStructTracker has no element type index for the type
	 */
	FTypePool* GetOrCreateTypePool(TNotNull<const UScriptStruct*> ElementType, const int32 InTypeIndex = INDEX_NONE);
	UE_API const FTypePool* GetTypePool(TNotNull<const UScriptStruct*> ElementType) const;
	UE_API FTypePool* GetTypePool(TNotNull<const UScriptStruct*> ElementType);
};

/**
 * Iterates the continuous list of sparse elements of one type.
 *
 * Removing elements of the iterated type can release the chunk an iterator is in, which leaves the iterator's position stale.
 * IsValid checks that the pool holds a chunk at the iterator's position, and GetElementView re-tests occupancy before handing out a view.
 * While no chunk has entered or left the pool since the iterator last moved, both skip the chunk array lookup,
 * except that GetElementView looks the chunk up again to report a position that holds no element.
 * Elements are visited in ascending entity index order.
 * An element added during iteration is visited if its entity index is past the iterator's position and the iterator is not exhausted.
 * Some storage calls invalidate the iterator outright, since it holds a reference to the pool itself.
 * Creating a pool, by the first add or ConfigureType of a type this storage has no pool for, can relocate every pool.
 * ConfigureType on a type with an existing pool reconstructs that pool in place.
 * An iterator created before that, on a pool the call gave another chunk size, is rejected by IsValid and GetElementView
 * and exhausted by its next increment.
 * DropTypePools and Deinitialize destroy pools.
 * FSparseElementsStorage::ForEachElement is the walk for callers that do not change the storage while walking it.
 */
struct FSparseElementIterator
{
	FSparseElementIterator()
		: Pool(FSparseElementsStorage::FTypePool::GetDummyPool())
		, ElementsPerChunk(Pool.Config.GetElementsPerChunk()), ElementSize(Pool.Config.GetElementSize()), ElementType(Pool.Config.GetType())
	{
	}
private:
	friend FSparseElementsStorage;
	// instances to be created only via FSparseElementsStorage
	FORCEINLINE FSparseElementIterator(const FSparseElementsStorage::FTypePool& InPool)
		: Pool(InPool)
		, ElementsPerChunk(InPool.Config.GetElementsPerChunk()), ElementSize(InPool.Config.GetElementSize()), ElementType(InPool.Config.GetType())
	{
		ResolveChunk();
		++(*this);
	}
public:
	FORCEINLINE bool IsValid() const
	{
		// an exhausted or default-constructed iterator has no element index
		return ElementIndex < ElementsPerChunk
			&& (LayoutSerial == Pool.ChunkLayoutSerial || (Pool.Chunks.IsValidIndex(ChunkIndex) && HasChunkSizeOfPool()));
	}

	FORCEINLINE explicit operator bool() const
	{
		return IsValid();
	}

	FORCEINLINE void operator++()
	{
		// stays exhausted when chunks are added past the end it reached
		if (bExhausted)
		{
			return;
		}
		if (LIKELY(LayoutSerial == Pool.ChunkLayoutSerial && Chunk != nullptr))
		{
			checkfSlow(static_cast<uint32>(Chunk->OccupationMask.Num()) == ElementsPerChunk
				, TEXT("OccupationMask does not hold exactly the pool's elements per chunk."));
			constexpr uint32 WordMask = NumBitsPerDWORD - 1;
			// ElementsPerChunk is a power of two no smaller than a word, so the mask is whole words
			// this scan is repeated in StepFrom, and the two change together
			const uint32* Words = Chunk->OccupationMask.GetData();
			for (uint32 NextIndex = ElementIndex + 1; NextIndex < ElementsPerChunk; NextIndex = (NextIndex | WordMask) + 1)
			{
				const uint32 Word = Words[NextIndex >> NumBitsPerDWORDLogTwo] & (~0u << (NextIndex & WordMask));
				if (Word != 0)
				{
					ElementIndex = (NextIndex & ~WordMask) + FMath::CountTrailingZeros(Word);
					return;
				}
			}
		}
		// the position has no element left in its chunk, the layout has changed since the iterator last moved, or there is no chunk to scan
		const FPosition Next = StepFrom(Pool, ElementsPerChunk, FPosition{ Chunk, ChunkIndex, LayoutSerial, ElementIndex, bExhausted });
		Chunk = Next.Chunk;
		ChunkIndex = Next.ChunkIndex;
		LayoutSerial = Next.LayoutSerial;
		ElementIndex = Next.ElementIndex;
		bExhausted = Next.bExhausted;
	}

	FORCEINLINE FStructView GetElementView() const
	{
		const FSparseElementsStorage::FPackedStructDataChunk* CurrentChunk = Chunk;
		// Chunk is null without a chunk position and untrusted once the layout has changed
		// ConfigureType continues the serial when it rebuilds a pool, so an equal serial also excludes a pool rebuilt with another chunk size
		// one unsigned compare rejects INDEX_NONE, the only value ElementIndex takes outside of [0, ElementsPerChunk)
		// the bit test is repeated in GetElementViewSlow, and the two change together
		// a chunk of the pool the iterator was created on holds exactly ElementsPerChunk mask bits, as FPackedStructDataChunk::Init sizes it
		if (LIKELY(LayoutSerial == Pool.ChunkLayoutSerial && CurrentChunk != nullptr && ElementIndex < ElementsPerChunk
			&& (CurrentChunk->OccupationMask.GetData()[ElementIndex >> NumBitsPerDWORDLogTwo]
				& (1u << (ElementIndex & (NumBitsPerDWORD - 1)))) != 0))
		{
			return FStructView(ElementType, &CurrentChunk->RawMemory[ElementIndex * ElementSize]);
		}
		return GetElementViewSlow(Pool, ElementsPerChunk, ElementSize, ElementType, ChunkIndex, ElementIndex);
	}

	FORCEINLINE FStructView operator*() const
	{
		return GetElementView();
	}

	int32 GetEntityIndex() const
	{
		return ChunkIndex * ElementsPerChunk + ElementIndex;
	}

	UE_API FMassEntityHandle GetEntityHandle(const FMassEntityManager& EntityManager) const;

private:
	/** @return whether the pool still has the chunk size this iterator cached, which ConfigureType changes by rebuilding an emptied pool */
	bool HasChunkSizeOfPool() const
	{
		return ElementsPerChunk == Pool.Config.GetElementsPerChunk();
	}

	/** Points Chunk at the pool's chunk at ChunkIndex, or at null when there is none, and records the layout serial that holds for. */
	void ResolveChunk()
	{
		LayoutSerial = Pool.ChunkLayoutSerial;
		Chunk = Pool.Chunks.IsValidIndex(ChunkIndex) ? &Pool.Chunks[ChunkIndex] : nullptr;
	}

	/** The part of an iterator's position that a step changes, so that a step out of line takes values rather than the iterator's address. */
	struct FPosition
	{
		const FSparseElementsStorage::FPackedStructDataChunk* Chunk = nullptr;
		int32 ChunkIndex = 0;
		uint32 LayoutSerial = 0;
		uint32 ElementIndex = INDEX_NONE;
		bool bExhausted = false;
	};

	/**
	 * The increment of a position that operator++ did not settle inside its chunk.
	 * That is a chunk with no later element, a changed layout serial and a null Chunk, which is a position with no chunk.
	 * A changed serial that comes with another chunk size, from a pool ConfigureType rebuilt, exhausts the position.
	 * @param InElementsPerChunk the chunk size the iterator cached when it was created
	 */
	UE_API static FPosition StepFrom(const FSparseElementsStorage::FTypePool& InPool, uint32 InElementsPerChunk, FPosition From);

	/**
	 * GetElementView for every position the inline path does not hand out an element for.
	 * Reads the chunk from the pool rather than from the iterator's cache.
	 * Reports a stale position and returns an invalid view when there is no element.
	 */
	UE_API static FStructView GetElementViewSlow(const FSparseElementsStorage::FTypePool& InPool, uint32 InElementsPerChunk
		, SIZE_T InElementSize, const UScriptStruct* InElementType, int32 InChunkIndex, uint32 InElementIndex);

	/**
	 * Reports a GetElementView call on a position that holds no element.
	 * Static and out of line, since its only caller is GetElementViewSlow and it reads nothing of the iterator.
	 * @param bChunkInPool whether the pool holds a chunk at the iterator's position
	 */
	UE_API static void ReportStalePosition(bool bChunkInPool);

	const FSparseElementsStorage::FTypePool& Pool;
	/** Stepped with plain index arithmetic, so that the increment makes no out-of-line call that takes this iterator's address. */
	int32 ChunkIndex = 0;
	/** Elements per chunk of the pool this iterator was created on, which a rebuilt pool can change. */
	const uint32 ElementsPerChunk;
	/** Element size of the pool this iterator was created on, which any pool of the same type shares. */
	const SIZE_T ElementSize;
	/** Element type of the pool this iterator was created on, which any pool of the same type shares. */
	const UScriptStruct* const ElementType;
	/** The pool's chunk at ChunkIndex, trusted only while LayoutSerial equals the pool's ChunkLayoutSerial. */
	const FSparseElementsStorage::FPackedStructDataChunk* Chunk = nullptr;
	uint32 LayoutSerial = 0;
	uint32 ElementIndex = INDEX_NONE;
	bool bExhausted = false;
};

//-----------------------------------------------------------------------------
// INLINES
//-----------------------------------------------------------------------------
inline FSparseElementIterator FSparseElementsStorage::CreateElementIterator(TNotNull<const UScriptStruct*> ElementType)
{
	FTypePool* TypePool = GetTypePool(ElementType);
	return TypePool ? FSparseElementIterator(*TypePool) : FSparseElementIterator();
}

template<typename TElement, CSparseElementVisitor<TElement> TCallable>
void FSparseElementsStorage::VisitPool(const FTypePool& Pool, TCallable& Callable)
{
	checkf(Pool.Config.GetElementSize() == sizeof(TElement)
		, TEXT("%hs: the pool of %s holds elements of %llu bytes while the visited type takes %llu, so the walk would hand out misplaced elements")
		, __FUNCTION__, *GetNameSafe(Pool.Config.GetType()), static_cast<uint64>(Pool.Config.GetElementSize())
		, static_cast<uint64>(sizeof(TElement)));

	// a struct rather than a lambda so that its call can be marked FORCEINLINE, meant to have the scan instantiated for it call Callable directly
	struct FTypedVisitor
	{
		TCallable& ElementCallable;

		FORCEINLINE void operator()(uint8* const ChunkMemory, const uint32 ElementIndex, const int32 EntityIndex) const
		{
			TElement* const Elements = reinterpret_cast<TElement*>(ChunkMemory);
			if constexpr (std::is_invocable_v<TCallable&, TElement&, int32>)
			{
				ElementCallable(Elements[ElementIndex], EntityIndex);
			}
			else
			{
				ElementCallable(Elements[ElementIndex]);
			}
		}
	};
	ScanPool(Pool, FTypedVisitor{ Callable });
}

template<typename TVisitor>
requires std::is_invocable_v<TVisitor&, uint8*, uint32, int32>
void FSparseElementsStorage::ScanPool(const FTypePool& Pool, TVisitor Visitor)
{
	const uint32 ChunkIndexShift = Pool.Config.GetChunkIndexShift();
	// the elements per chunk are a power of two no smaller than a word, so a chunk's mask is whole words
	// FSparseElementIterator's scans rely on the same
	const uint32 NumWordsPerChunk = Pool.Config.GetElementsPerChunk() >> NumBitsPerDWORDLogTwo;
	for (TSparseArray<FPackedStructDataChunk>::TConstIterator ChunkIt(Pool.Chunks); ChunkIt; ++ChunkIt)
	{
		checkfSlow(static_cast<uint32>(ChunkIt->OccupationMask.Num()) == Pool.Config.GetElementsPerChunk()
			, TEXT("OccupationMask does not hold exactly the pool's elements per chunk."));
		// everything read off the chunk is copied to locals up front: the callable behind Visitor writes through an element reference the compiler
		// cannot prove distinct from the chunk, whose mask words can sit inline in it, and would otherwise make it read them again after every call
		uint8* const ChunkMemory = ChunkIt->RawMemory;
		const uint32* const Words = ChunkIt->OccupationMask.GetData();
		const int32 FirstEntityIndex = ChunkIt.GetIndex() << ChunkIndexShift;
		for (uint32 WordIndex = 0; WordIndex < NumWordsPerChunk; ++WordIndex)
		{
			const uint32 FirstElementIndex = WordIndex << NumBitsPerDWORDLogTwo;
			for (uint32 Word = Words[WordIndex]; Word != 0; Word &= Word - 1)
			{
				const uint32 ElementIndex = FirstElementIndex + FMath::CountTrailingZeros(Word);
				Visitor(ChunkMemory, ElementIndex, static_cast<int32>(FirstEntityIndex + ElementIndex));
			}
		}
	}
}

} // namespace UE::Mass

#undef UE_API
