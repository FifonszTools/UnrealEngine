// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ProcessingTypes.h"
#include "StructUtils/StructArrayView.h"
#include "Async/SharedLock.h"
#include "Async/TransactionallySafeSharedMutex.h"
#include "Async/UniqueLock.h"
#include "StructUtils/SharedStruct.h"
#include "MassCoreConcepts.h"
#include "MassLogging.h"
#include "Mass/TestableEnsures.h"
#include "Mass/Element.h"
#include "MassCoreTypes.h"
#include <functional>

#define UE_API MASSCORE_API

struct FMassArchetypeData;
struct FMassArchetypeHandle;

// UE::Mass::FExecutionLimiter, UE::Mass::EIncludeSparseElements, EMassObservedOperation,
// EMassObservedOperationFlags, EMassExecutionContextType, FMassGenericPayloadView,
// FMassGenericPayloadViewSlice, UE::Mass::TMultiTypeList and UE::Mass::TMultiArray now live
// in MassCore's "MassCoreTypes.h", included above.

/** The type summarily describing a composition of an entity or an archetype. It contains information on both the
 *  fragments and tags */
PRAGMA_DISABLE_DEPRECATION_WARNINGS
struct FMassArchetypeCompositionDescriptor
{
	FMassArchetypeCompositionDescriptor() = default;
	FMassArchetypeCompositionDescriptor(const FMassFragmentBitSet& InFragments,
		const FMassTagBitSet& InTags,
		const FMassChunkFragmentBitSet& InChunkFragments,
		const FMassSharedFragmentBitSet& InSharedFragments,
		const FMassConstSharedFragmentBitSet& InConstSharedFragments)
		: Fragments(InFragments)
		, Tags(InTags)
		, ChunkFragments(InChunkFragments)
		, SharedFragments(InSharedFragments)
		, ConstSharedFragments(InConstSharedFragments)
	{
		SetElementsBitSet();
	}

	FMassArchetypeCompositionDescriptor(TConstArrayView<const UScriptStruct*> InFragments,
		const FMassTagBitSet& InTags,
		const FMassChunkFragmentBitSet& InChunkFragments,
		const FMassSharedFragmentBitSet& InSharedFragments,
		const FMassConstSharedFragmentBitSet& InConstSharedFragments)
		: FMassArchetypeCompositionDescriptor(FMassFragmentBitSet(InFragments), InTags, InChunkFragments, InSharedFragments, InConstSharedFragments)
	{
	}

	FMassArchetypeCompositionDescriptor(TConstArrayView<FInstancedStruct> InFragmentInstances,
		const FMassTagBitSet& InTags,
		const FMassChunkFragmentBitSet& InChunkFragments,
		const FMassSharedFragmentBitSet& InSharedFragments,
		const FMassConstSharedFragmentBitSet& InConstSharedFragments)
		: FMassArchetypeCompositionDescriptor(FMassFragmentBitSet(InFragmentInstances), InTags, InChunkFragments, InSharedFragments, InConstSharedFragments)
	{
	}

	FMassArchetypeCompositionDescriptor(FMassFragmentBitSet&& InFragments,
		FMassTagBitSet&& InTags,
		FMassChunkFragmentBitSet&& InChunkFragments,
		FMassSharedFragmentBitSet&& InSharedFragments,
		FMassConstSharedFragmentBitSet&& InConstSharedFragments)
		: Fragments(MoveTemp(InFragments))
		, Tags(MoveTemp(InTags))
		, ChunkFragments(MoveTemp(InChunkFragments))
		, SharedFragments(MoveTemp(InSharedFragments))
		, ConstSharedFragments(MoveTemp(InConstSharedFragments))
	{
		SetElementsBitSet();
	}

	FMassArchetypeCompositionDescriptor(FMassElementBitSet&& InElements)
		: ElementsBitSet(MoveTemp(InElements))
	{}

	/**
	 * Constructor deliberately not marked as explicit to support near-future change where we get rid of FMassArchetypeCompositionDescriptor
	 * since it's just a wrapper for FMassElementBitSet now.
	 */
	FMassArchetypeCompositionDescriptor(const FMassElementBitSet& InElements)
		: ElementsBitSet(InElements)
	{}

	explicit UE_API FMassArchetypeCompositionDescriptor(const FMassArchetypeHandle& ArchetypeHandle);

	void Reset()
	{
		ElementsBitSet.Reset();
	}

	/**
	 * Compares contents of two FMassArchetypeCompositionDescriptor instances, ignoring the trailing empty bits in the bitsets
	 */
	bool IsEquivalent(const FMassArchetypeCompositionDescriptor& OtherDescriptor) const
	{
		return ElementsBitSet.IsEquivalent(OtherDescriptor.GetElementsBitSet());
	}

	/**
	 * Checks whether contents of two FMassArchetypeCompositionDescriptor instances are identical.
	 */
	bool IsIdentical(const FMassArchetypeCompositionDescriptor& OtherDescriptor) const
	{
		return ElementsBitSet == OtherDescriptor.GetElementsBitSet();
	}

	bool IsEmpty() const
	{
		return ElementsBitSet.IsEmpty();
	}

	bool HasAll(const FMassArchetypeCompositionDescriptor& OtherDescriptor) const
	{
		return ElementsBitSet.HasAll(OtherDescriptor.GetElementsBitSet());
	}

	void Append(const FMassArchetypeCompositionDescriptor& OtherDescriptor)
	{
		ElementsBitSet += OtherDescriptor.ElementsBitSet;
	}

	void Remove(const FMassArchetypeCompositionDescriptor& OtherDescriptor)
	{
		ElementsBitSet -= OtherDescriptor.ElementsBitSet;
	}

	/**
	 * Finds all the elements contained in `this` while missing in `OtherDescriptor` and returns
	 * the data as a FMassArchetypeCompositionDescriptor instance
	 */
	FMassArchetypeCompositionDescriptor CalculateDifference(const FMassArchetypeCompositionDescriptor& OtherDescriptor) const
	{
		return FMassArchetypeCompositionDescriptor(ElementsBitSet - OtherDescriptor.ElementsBitSet);
	}

	uint32 CalculateHash() const
	{
		return GetTypeHash(ElementsBitSet);
	}

	UE_DEPRECATED(5.8, "This function is deprecated. Use FMassArchetypeCompositionDescriptor::CalculateHash() instead")
	static uint32 CalculateHash(const FMassFragmentBitSet& InFragments, const FMassTagBitSet& InTags
		, const FMassChunkFragmentBitSet& InChunkFragments, const FMassSharedFragmentBitSet& InSharedFragmentBitSet
		, const FMassConstSharedFragmentBitSet& InConstSharedFragmentBitSet)
	{
		return GetTypeHash(InFragments + InTags + InChunkFragments + InSharedFragmentBitSet + InConstSharedFragmentBitSet);
	}

	UE_API int32 CountStoredTypes() const;

	UE_API void DebugOutputDescription(FOutputDevice& Ar) const;

	template<typename T>
	auto GetContainer() const;

	template<typename T>
	UE_DEPRECATED(5.8, "Mutable GetContainer is deprecated")
	auto& GetContainer()
	{
		return GetElementsBitSet();
	}

	template<typename T>
	bool Contains() const;

	bool Contains(TNotNull<const UScriptStruct*> ElementType) const;

	template<typename T>
	void Add();

	void Add(TNotNull<const UScriptStruct*> ElementType);

	template<typename T>
	void Remove();

	void Remove(TNotNull<const UScriptStruct*> ElementType);

	FMassFragmentBitSet DebugGetFragments() const;
	FMassTagBitSet DebugGetTags() const;
	FMassChunkFragmentBitSet DebugGetChunkFragments() const;
	FMassSharedFragmentBitSet DebugGetSharedFragments() const;
	FMassConstSharedFragmentBitSet DebugGetConstSharedFragments() const;

	UE_DEPRECATED(5.8, "Getting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	FMassFragmentBitSet GetFragments() const;
	UE_DEPRECATED(5.8, "Getting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	FMassTagBitSet GetTags() const;
	UE_DEPRECATED(5.8, "Getting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	FMassChunkFragmentBitSet GetChunkFragments() const;
	UE_DEPRECATED(5.8, "Getting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	FMassSharedFragmentBitSet GetSharedFragments() const;
	UE_DEPRECATED(5.8, "Getting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	FMassConstSharedFragmentBitSet GetConstSharedFragments() const;

	/**
	 * Functions setting specific type of bits. These functions are a lot slower now.
	 * Consider changing your code to work directly on FMassElementBitSet
	 */
	UE_DEPRECATED(5.8, "Setting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	void SetFragments(const FMassFragmentBitSet& InBitSet);
	UE_DEPRECATED(5.8, "Setting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	void SetTags(const FMassTagBitSet& InBitSet);
	UE_DEPRECATED(5.8, "Setting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	void SetChunkFragments(const FMassChunkFragmentBitSet& InBitSet);
	UE_DEPRECATED(5.8, "Setting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	void SetSharedFragments(const FMassSharedFragmentBitSet& InBitSet);
	UE_DEPRECATED(5.8, "Setting a subset of composition's bitsets is slow now. Consider refactoring your code to work directly on FMassElementBitSet")
	void SetConstSharedFragments(const FMassConstSharedFragmentBitSet& InBitSet);

	void SetAllSharedElements(const FMassElementBitSet& InBitSet);

	FMassElementBitSet GetAllSharedFragments() const
	{
		return ElementsBitSet & (FMassElementBitSet::GetAllSharedFragments());
	}

	const FMassElementBitSet& GetElementsBitSet() const
	{
		return ElementsBitSet;
	}

	FMassElementBitSet& GetElementsBitSet()
	{
		return ElementsBitSet;
	}

	UE_DEPRECATED(5.7, "Direct access to FMassArchetypeCompositionDescriptor's bitsets is deprecated. Use any of the newly added getters instead.")
	FMassFragmentBitSet Fragments;

	UE_DEPRECATED(5.7, "Direct access to FMassArchetypeCompositionDescriptor's bitsets is deprecated. Use any of the newly added getters instead.")
	FMassTagBitSet Tags;

	UE_DEPRECATED(5.7, "Direct access to FMassArchetypeCompositionDescriptor's bitsets is deprecated. Use any of the newly added getters instead.")
	FMassChunkFragmentBitSet ChunkFragments;

	UE_DEPRECATED(5.7, "Direct access to FMassArchetypeCompositionDescriptor's bitsets is deprecated. Use any of the newly added getters instead.")
	FMassSharedFragmentBitSet SharedFragments;

	UE_DEPRECATED(5.7, "Direct access to FMassArchetypeCompositionDescriptor's bitsets is deprecated. Use any of the newly added getters instead.")
	FMassConstSharedFragmentBitSet ConstSharedFragments;

protected:
	FMassElementBitSet ElementsBitSet;

public:
	template<typename TBitSet>
	TBitSet Get() const
	{
		return ElementsBitSet.Get<TBitSet>();
	}

	void SetElementsBitSet()
	{
		ElementsBitSet = Fragments;
		ElementsBitSet += Tags;
		ElementsBitSet += ChunkFragments;
		ElementsBitSet += SharedFragments;
		ElementsBitSet += ConstSharedFragments;
	}

	template<typename TElementType>
	bool HasAny() const
	{
		return ElementsBitSet.HasAny<TElementType>();
	}

	template<typename TElementType>
	bool HasAll() const
	{
		return ElementsBitSet.HasAll<TElementType>();
	}
};
PRAGMA_ENABLE_DEPRECATION_WARNINGS

/**
 * Wrapper for const and non-const shared fragment containers that tracks which struct types it holds (via a FMassSharedFragmentBitSet).
 * Note that having multiple instances of a given struct type is not supported and Add* functions will fetch the previously
 * added fragment instead of adding a new one.
 *
 * Shared fragment TYPES contribute to archetype composition (two archetypes with different shared fragment type sets are distinct).
 * Shared fragment VALUES are stored per-chunk - entities within the same archetype but with different shared values are placed
 * in separate chunks. Chunk selection uses IsEquivalent() which compares by pointer identity (hash of backing struct memory
 * addresses). When shared fragments are obtained via GetOrCreateConstSharedFragment/GetOrCreateSharedFragment, identical
 * values are deduplicated (same pointer), so IsEquivalent effectively acts as value comparison in the expected usage path.
 *
 * Storing a new type via Add* or Append leaves a multi-element container unsorted.
 * Sort() must be called before the values are used to create entities or select chunks.
 * The consuming code verifies IsSorted() only where DO_CHECK is enabled.
 * Remove(), ReplaceSharedFragments(), and an Append() that only replaces values of stored types preserve the sorted state.
 * Removal keeps the survivors' relative order, and a same-type in-slot substitution cannot change the ordering.
 * CreateCombined() always returns a sorted set.
 */
struct FMassArchetypeSharedFragmentValues
{
	FMassArchetypeSharedFragmentValues() = default;

	FMassArchetypeSharedFragmentValues(const FMassArchetypeSharedFragmentValues& Other)
	{
		// the shared lock keeps every HashLock writer on Other out for the whole copy, CacheHash's lazy HashCache write and Sort's reorder among them
		UE::TSharedLock OtherReadLock{ Other.HashLock };
		CopyContentsLockedByCaller(Other);
	}

	FMassArchetypeSharedFragmentValues(FMassArchetypeSharedFragmentValues&& Other)
		: HashCache(Other.HashCache)
		, bSorted(Other.bSorted)
		, StoredElementsBitSet(MoveTemp(Other.StoredElementsBitSet))
		, ConstSharedFragments(MoveTemp(Other.ConstSharedFragments))
		, SharedFragments(MoveTemp(Other.SharedFragments))
	{
		Other.MarkEmptiedByMove();
	}

	FMassArchetypeSharedFragmentValues& operator=(const FMassArchetypeSharedFragmentValues& Other)
	{
		if (this != &Other)
		{
			// both HashLocks are held for the whole copy, taken in address order so that cross-assigning threads cannot deadlock
			// members are assigned in place: a temporary would cost an allocation on the chunk-reuse path (FMassArchetypeChunk::Recycle)
			if (std::less<const FMassArchetypeSharedFragmentValues*>()(this, &Other))
			{
				UE::TUniqueLock WriteLock{ HashLock };
				UE::TSharedLock OtherReadLock{ Other.HashLock };
				CopyContentsLockedByCaller(Other);
			}
			else
			{
				UE::TSharedLock OtherReadLock{ Other.HashLock };
				UE::TUniqueLock WriteLock{ HashLock };
				CopyContentsLockedByCaller(Other);
			}
		}
		return *this;
	}

	FMassArchetypeSharedFragmentValues& operator=(FMassArchetypeSharedFragmentValues&& Other) noexcept
	{
		if (this != &Other)
		{
			UE::TUniqueLock WriteLock{ HashLock };

			StoredElementsBitSet = MoveTemp(Other.StoredElementsBitSet);
			ConstSharedFragments = MoveTemp(Other.ConstSharedFragments);
			SharedFragments = MoveTemp(Other.SharedFragments);
			HashCache = Other.HashCache;
			bSorted = Other.bSorted;
			Other.MarkEmptiedByMove();
		}
		return *this;
	}

	/**
	 * @param SharedFragmentValuesModification if provided will be used to override or add values already existing in Original.
	 *	Needs to be consistent with NewSharedElementComposition, meaning, not add anything that's not already in the bitset.
	 * Also, if NewSharedElementComposition contains elements not in Original, then SharedFragmentValuesModification has to provide a value for it.
	 */
	UE_API static FMassArchetypeSharedFragmentValues CreateCombined(const FMassArchetypeSharedFragmentValues& Original
		, const FMassElementBitSet& NewSharedElementComposition, const FMassArchetypeSharedFragmentValues* SharedFragmentValuesModification);

	/**
	 * @return whether the stored shared fragment values exactly match shared fragment types indicated by InDescriptor
	 */
	bool DoesMatchComposition(const FMassArchetypeCompositionDescriptor& InDescriptor) const
	{
		return DoContainEquivalentSharedFragments(StoredElementsBitSet, InDescriptor.GetElementsBitSet());
	}

	bool DoesMatchComposition(const FMassElementBitSet& CompositionBitSet) const
	{
		return DoContainEquivalentSharedFragments(StoredElementsBitSet, CompositionBitSet);
	}

	inline bool IsEquivalent(const FMassArchetypeSharedFragmentValues& OtherSharedFragmentValues) const
	{
		return GetTypeHash(*this) == GetTypeHash(OtherSharedFragmentValues);
	}

	/**
	 * Compares contents of `this` and the Other, and allows different order of elements in both containers.
	 * Note that the function ignores "nulls", i.e. empty FConstSharedStruct and FSharedStruct instances. The function
	 * does care however about matching "mode", meaning ConstSharedFragments and SharedFragments arrays are compared
	 * independently.
	 */
	UE_API bool HasSameValues(const FMassArchetypeSharedFragmentValues& Other) const;

	/**
	 * Exact instance-level comparison: the same struct types backed by the same struct instances.
	 * This is the identity IsEquivalent only approximates with a hash.
	 * Distinct instances holding equal data are not the same instance, even though HasSameValues reports them equal.
	 * Like HasSameValues, this ignores "nulls", i.e. empty FConstSharedStruct and FSharedStruct instances, which
	 * CalculateHash does fold in - so two sets this reports equal can still hash differently.
	 * Both sets have to be sorted: the comparison walks them in lockstep. Unsorted input ensures and returns false.
	 * Note: the function doesn't use HashCache for short-circuiting. It's caller's call whether testing the hash first would be beneficial.
	 * @param Other the value set to compare against
	 * @return whether Other stores the exact same shared struct instances as `this`, ConstSharedFragments and SharedFragments compared independently
	 */
	UE_API bool HasSameInstances(const FMassArchetypeSharedFragmentValues& Other) const;

	inline bool ContainsType(const UScriptStruct* FragmentType) const
	{
		return (UE::Mass::IsA<FMassSharedFragment>(FragmentType) || UE::Mass::IsA<FMassConstSharedFragment>(FragmentType))
			&& StoredElementsBitSet.Contains(FragmentType);
	}

	template<typename T>
	inline bool ContainsType() const
	{
		if constexpr (UE::Mass::CConstSharedFragment<T> || UE::Mass::CSharedFragment<T>)
		{
			return StoredElementsBitSet.Contains(T::StaticStruct());
		}
		else
		{
			return false;
		}
	}

	/**
	 * Adds Fragment to the collection.
	 * Method will ensure if a fragment of the given FMassConstSharedFragment subclass has already been added.
	 */
	void Add(const FConstSharedStruct& Fragment)
	{
		(void)Add_GetRef(Fragment);
	}

	/**
	 * Adds Fragment to the collection.
	 * Method will ensure if a fragment of the given FMassConstSharedFragment subclass has already been added.
	 * In that case the method will return the previously added instance if the given type has been added
	 * as a CONST shared fragment and if not it will return an empty FConstSharedStruct.
	 */
	UE_API FConstSharedStruct Add_GetRef(const FConstSharedStruct& Fragment);

	/**
	 * Adds Fragment to the collection.
	 * Method will ensure if a fragment of the given FMassSharedFragment subclass has already been added.
	 */
	void Add(const FSharedStruct& Fragment)
	{
		(void)Add_GetRef(Fragment);
	}

	/**
	 * Adds Fragment to the collection.
	 * Method will ensure if a fragment of the given FMassSharedFragment subclass has already been added.
	 * In that case the method will return the previously added instance if the given type has been added
	 * as a NON-CONST shared fragment and if not it will return an empty FSharedStruct.
	 */
	UE_API FSharedStruct Add_GetRef(const FSharedStruct& Fragment);

	/**
	 * Finds instances of fragment types given by Fragments and replaces their values with contents of respective
	 * element of Fragments.
	 * Note that it's callers responsibility to ensure every fragment type in Fragments already has an instance in
	 * this FMassArchetypeSharedFragmentValues instance. Failing that assumption will result in ensure failure.
	 */
	template<typename TSharedStruct>
	void ReplaceSharedFragments(TArrayView<TSharedStruct> Fragments)
	{
		using FDecayedSharedStruct = TDecay<TSharedStruct>::Type;

		// substituting values in place changes neither the stored type set nor its order, so the sorted state carries over
		DirtyHashCacheKeepingOrder();
		for (const TSharedStruct& NewFragment : Fragments)
		{
			const UScriptStruct* NewFragScriptStruct = NewFragment.GetScriptStruct();
			check(NewFragScriptStruct);

			bool bEntryFound = false;
			for (FDecayedSharedStruct& MyFragment : GetMutableFragmentsContainerInternal<FDecayedSharedStruct>())
			{
				if (MyFragment.GetScriptStruct() == NewFragScriptStruct)
				{
					MyFragment = NewFragment;
					bEntryFound = true;
					break;
				}
			}
			ensureMsgf(bEntryFound, TEXT("Existing fragment of type %s could not be found"), *GetNameSafe(NewFragScriptStruct));
		}
	}

	/**
	 * Appends contents of Other to `this` instance. All common fragments will get overridden with values in Other.
	 * Note that changing a fragment's "role" (being const or non-const) is not supported.
	 * The function will fail an ensure and skip the offending fragment when that is attempted.
	 * A type present in the bitset but stored in neither container also fails an ensure, and gets stored in the role Other gives it.
	 * Replacing values of already stored types, or changing nothing, keeps the sorted state.
	 * @return number of fragments added or changed
	 */
	UE_API int32 Append(const FMassArchetypeSharedFragmentValues& Other);

	/**
	 * Removes the stored values of the types in ElementBitSet, and those types from the bitset.
	 * A type present in the bitset but stored in neither container fails an ensure, and is dropped from the bitset.
	 * @return number of stored values removed
	 */
	UE_API int32 Remove(const FMassElementBitSet& ElementBitSet);

	/**
	 * Note that the function removes the shared fragments by type
	 * @return number of fragments types removed
	 */
	int32 Remove(const FMassSharedFragmentBitSet& SharedFragmentToRemoveBitSet)
	{
		return Remove(FMassElementBitSet(SharedFragmentToRemoveBitSet));
	}

	/**
	 * Note that the function removes the const shared fragments by type
	 * @return number of fragments types removed
	 */
	int32 Remove(const FMassConstSharedFragmentBitSet& ConstSharedFragmentToRemoveBitSet)
	{
		return Remove(FMassElementBitSet(ConstSharedFragmentToRemoveBitSet));
	}

	/**
	 * Remove all the shared and const shared fragments indicated by InDescriptor
	 * @return number of fragments types removed
	 */
	int32 Remove(const FMassArchetypeCompositionDescriptor& InDescriptor)
	{
		return Remove(InDescriptor.GetAllSharedFragments());
	}

	int32 Remove(const FMassArchetypeSharedFragmentValues& Other)
	{
		return Remove(Other.GetBitSet());
	}

	inline const TArray<FConstSharedStruct>& GetConstSharedFragments() const
	{
		return ConstSharedFragments;
	}

	UE_DEPRECATED(5.9, "Handing out the container lets callers reorder or grow it behind bSorted's back. Use GetMutableSharedFragmentView or FindMutableSharedFragmentView for element access, and Add/Remove/ReplaceSharedFragments to change the contents.")
	inline TArray<FSharedStruct>& GetMutableSharedFragments()
	{
		return SharedFragments;
	}

	/** depending on TSharedStruct returns Shared or ConstShared fragment container */
	template<typename TSharedStruct>
	UE_DEPRECATED(5.9, "Handing out the container lets callers reorder or grow it behind bSorted's back. Use GetMutableSharedFragmentView or FindMutableSharedFragmentView for element access, and Add/Remove/ReplaceSharedFragments to change the contents.")
	TArray<TSharedStruct>& GetMutableFragmentsContainer()
	{
		return GetMutableFragmentsContainerInternal<TSharedStruct>();
	}

	/**
	 * Grants mutable access to the payload of a stored shared fragment, addressed the way a per-archetype requirement
	 * index mapping addresses it.
	 * @param Index position in the canonical sorted order. Will assert invalid values. @see Sort
	 * @return a view of the fragment at valid Index; failed check otherwise.
	 */
	FStructView GetMutableSharedFragmentView(const int32 Index)
	{
		// not validating Index is deliberate, TArray::operator[] range-checks it
		return FStructView(SharedFragments[Index]);
	}

	/**
	 * Grants mutable access to the payload of the stored shared fragment of the given type.
	 * @param StructType the shared fragment type to look for
	 * @return a view of the stored fragment, or an invalid view if this value set stores no instance of StructType
	 */
	FStructView FindMutableSharedFragmentView(const UScriptStruct* StructType)
	{
		const int32 FragmentIndex = SharedFragments.IndexOfByPredicate(FStructTypeEqualOperator(StructType));
		return FragmentIndex != INDEX_NONE ? FStructView(SharedFragments[FragmentIndex]) : FStructView();
	}

	inline const TArray<FSharedStruct>& GetSharedFragments() const
	{
		return SharedFragments;
	}

	FConstSharedStruct GetConstSharedFragmentStruct(const UScriptStruct* StructType) const
	{
		const int32 FragmentIndex = ConstSharedFragments.IndexOfByPredicate(FStructTypeEqualOperator(StructType));
		return FragmentIndex != INDEX_NONE ? ConstSharedFragments[FragmentIndex] : FConstSharedStruct();
	}

	FSharedStruct GetSharedFragmentStruct(const UScriptStruct* StructType)
	{
		const int32 FragmentIndex = SharedFragments.IndexOfByPredicate(FStructTypeEqualOperator(StructType));
		return FragmentIndex != INDEX_NONE ? SharedFragments[FragmentIndex] : FSharedStruct();
	}

	FConstSharedStruct GetSharedFragmentStruct(const UScriptStruct* StructType) const
	{
		const int32 FragmentIndex = SharedFragments.IndexOfByPredicate(FStructTypeEqualOperator(StructType));
		return FragmentIndex != INDEX_NONE ? SharedFragments[FragmentIndex] : FSharedStruct();
	}

	const FMassElementBitSet& GetBitSet() const
	{
		return StoredElementsBitSet;
	}

	UE_DEPRECATED(5.8, "This function is deprecated. Use GetBitSet instead")
	FMassSharedFragmentBitSet GetSharedFragmentBitSet() const
	{
		return GetBitSet();
	}

	UE_DEPRECATED(5.8, "This function is deprecated. Use GetBitSet instead")
	FMassConstSharedFragmentBitSet GetConstSharedFragmentBitSet() const
	{
		return GetBitSet();
	}

	inline void DirtyHashCache()
	{
		UE::TUniqueLock ScopeLock{ HashLock };
		HashCache = UINT32_MAX;
		// we consider a single shared fragment as being "sorted"
		bSorted = (SharedFragments.Num() + ConstSharedFragments.Num() <= 1);
	}

	/** Returns the cached-or-calculated hash */
	inline uint32 CacheHash() const
	{
		{
			UE::TSharedLock ReadLock{ HashLock };
			if (HashCache != UINT32_MAX)
			{
				return HashCache;
			}
		}

		{
			UE::TUniqueLock WriteLock{ HashLock };
			// another thread may have published the hash between the shared lock's release and this lock's acquisition
			if (HashCache == UINT32_MAX) //-V547
			{
				// an unsorted instance is reported, and still gets the hash Sort() would produce rather than one value shared by every unsorted set
				if (testableEnsureMsgf(bSorted, "%hs: hashing an unsorted value set, Sort() has to be called first", __FUNCTION__))
				{
					HashCache = CalculateHash();
				}
				else
				{
					HashCache = CalculateHashFromSortedCopy();
				}
			}
			return HashCache;
		}
	}

	friend inline uint32 GetTypeHash(const FMassArchetypeSharedFragmentValues& SharedFragmentValues)
	{
		return SharedFragmentValues.CacheHash();
	}

	UE_API uint32 CalculateHash() const;
	SIZE_T GetAllocatedSize() const;

	void Sort()
	{
		{
			// the already-sorted fast path takes only a shared lock
			UE::TSharedLock ReadLock{ HashLock };
			if (bSorted)
			{
				return;
			}
		}

		// HashLock guards the array reorder and the bSorted flip against a concurrent CacheHash reading both
		UE::TUniqueLock ScopeLock{ HashLock };
		if(!bSorted)
		{
			ConstSharedFragments.Sort(FStructTypeSortOperator());
			SharedFragments.Sort(FStructTypeSortOperator());
			bSorted = true;
		}
	}

	bool IsSorted() const;

	bool IsEmpty() const;

	void Reset();

protected:
	/**
	 * Depending on TSharedStruct returns the Shared or the ConstShared fragment container.
	 * Kept out of the public surface: bSorted and HashCache describe these arrays, so only members that maintain them
	 * are allowed to touch the containers directly.
	 */
	template<typename TSharedStruct>
	TArray<TSharedStruct>& GetMutableFragmentsContainerInternal();

	/**
	 * Invalidates the cached hash without unsorting: bSorted can only become true, once at most one element remains.
	 * For mutations that keep the stored values' relative order: in-place substitution and order-preserving removal.
	 */
	inline void DirtyHashCacheKeepingOrder()
	{
		UE::TUniqueLock ScopeLock{ HashLock };
		HashCache = UINT32_MAX;
		// the single-element rule DirtyHashCache applies
		bSorted = bSorted || (SharedFragments.Num() + ConstSharedFragments.Num() <= 1);
	}

	/**
	 * Computes the hash CalculateHash would return had Sort() been called first.
	 * Sorts local copies of the fragment arrays instead of mutating this instance.
	 * Lets CacheHash produce the canonical hash for instances that were never sorted, at the cost of the copies.
	 * @return the canonical (sorted-order) hash of the stored fragment values
	 */
	UE_API uint32 CalculateHashFromSortedCopy() const;

	mutable uint32 HashCache = UINT32_MAX;
	/**
	 * We consider empty FMassArchetypeSharedFragmentValues a sorted container.Same goes for a container containing
	 * a single element, @see DirtyHashCache
	 */
	mutable bool bSorted = true;

	FMassElementBitSet StoredElementsBitSet;
	TArray<FConstSharedStruct> ConstSharedFragments;
	TArray<FSharedStruct> SharedFragments;

private:
	/**
	 * Copies Other's state member by member, doing no locking of its own.
	 * The caller holds Other.HashLock, and this instance's HashLock too unless this instance is not yet reachable by another thread.
	 */
	void CopyContentsLockedByCaller(const FMassArchetypeSharedFragmentValues& Other)
	{
		HashCache = Other.HashCache;
		bSorted = Other.bSorted;
		StoredElementsBitSet = Other.StoredElementsBitSet;
		ConstSharedFragments = Other.ConstSharedFragments;
		SharedFragments = Other.SharedFragments;
	}

	/**
	 * Gives a moved-from instance, whose arrays and bitset the move emptied, the hash state of an empty set.
	 * Takes no lock: the caller moving from the instance has exclusive access to it.
	 */
	void MarkEmptiedByMove()
	{
		HashCache = UINT32_MAX;
		bSorted = true;
	}

	/**
	 * Guards HashCache, bSorted, StoredElementsBitSet, and the fragment arrays, and only in the members named in the next sentence.
	 * Those are CacheHash, IsSorted, Sort, DirtyHashCache, DirtyHashCacheKeepingOrder, Reset, the copy constructor, and copy and move assignment.
	 * Copy assignment holds both instances' locks in address order.
	 * Every other acquisition site is single-lock.
	 * Add*, Append, Remove, and ReplaceSharedFragments take it only through DirtyHashCache or DirtyHashCacheKeepingOrder.
	 * They never hold it across their own array edits.
	 * Callers of those need exclusive access to the instance.
	 * So does moving from an instance: the move constructor and move assignment write the source without taking its lock.
	 */
	mutable UE::FTransactionallySafeSharedMutex HashLock;
};

struct FMassArchetypeCreationParams
{
	FMassArchetypeCreationParams() = default;
	explicit FMassArchetypeCreationParams(const FName DebugName)
		: DebugName(DebugName)
	{
	}

	explicit FMassArchetypeCreationParams(const struct FMassArchetypeData& Archetype);

	/** Created archetype will have chunks of this size. 0 denotes "use default" (see UE::Mass::ChunkSize) */
	int32 ChunkMemorySize = 0;

	/** Name to identify the archetype while debugging*/
	FName DebugName;

#if WITH_MASSENTITY_DEBUG
	FColor DebugColor{0};
#endif // WITH_MASSENTITY_DEBUG
};

//-----------------------------------------------------------------------------
// INLINES
//-----------------------------------------------------------------------------
PRAGMA_DISABLE_DEPRECATION_WARNINGS
template<typename T>
auto FMassArchetypeCompositionDescriptor::GetContainer() const
{
	if constexpr (std::is_same_v<FMassFragment, T>)
	{
		return ElementsBitSet.Get<FMassFragmentBitSet>();
	}
	else if constexpr (std::is_same_v<FMassTag, T>)
	{
		return ElementsBitSet.Get<FMassTagBitSet>();
	}
	else if constexpr (std::is_same_v<FMassChunkFragment, T>)
	{
		return ElementsBitSet.Get<FMassChunkFragmentBitSet>();
	}
	else if constexpr (std::is_same_v<FMassSharedFragment, T>)
	{
		return ElementsBitSet.Get<FMassSharedFragmentBitSet>();
	}
	else if constexpr (std::is_same_v<FMassConstSharedFragment, T>)
	{
		return ElementsBitSet.Get<FMassConstSharedFragmentBitSet>();
	}
	else
	{
		static_assert(UE::Mass::TAlwaysFalse<T>, "Unknown element type passed to GetContainer.");
	}
}

template<typename T>
bool FMassArchetypeCompositionDescriptor::Contains() const
{
	return ElementsBitSet.Contains(T::StaticStruct());
}

inline bool FMassArchetypeCompositionDescriptor::Contains(TNotNull<const UScriptStruct*> ElementType) const
{
	return ElementsBitSet.Contains(ElementType);
}

template<typename T>
void FMassArchetypeCompositionDescriptor::Add()
{
	return ElementsBitSet.Add(T::StaticStruct());
}

inline void FMassArchetypeCompositionDescriptor::Add(TNotNull<const UScriptStruct*> ElementType)
{
	return ElementsBitSet.Add(ElementType);
}

template<typename T>
void FMassArchetypeCompositionDescriptor::Remove()
{
	return ElementsBitSet.Remove(T::StaticStruct());
}

inline void FMassArchetypeCompositionDescriptor::Remove(TNotNull<const UScriptStruct*> ElementType)
{
	return ElementsBitSet.Remove(ElementType);
}

inline FMassFragmentBitSet FMassArchetypeCompositionDescriptor::DebugGetFragments() const
{
	return ElementsBitSet.Get<FMassFragmentBitSet>();
}

inline FMassTagBitSet FMassArchetypeCompositionDescriptor::DebugGetTags() const
{
	return ElementsBitSet.Get<FMassTagBitSet>();
}

inline FMassChunkFragmentBitSet FMassArchetypeCompositionDescriptor::DebugGetChunkFragments() const
{
	return ElementsBitSet.Get<FMassChunkFragmentBitSet>();
}

inline FMassSharedFragmentBitSet FMassArchetypeCompositionDescriptor::DebugGetSharedFragments() const
{
	return ElementsBitSet.Get<FMassSharedFragmentBitSet>();
}

inline FMassConstSharedFragmentBitSet FMassArchetypeCompositionDescriptor::DebugGetConstSharedFragments() const
{
	return ElementsBitSet.Get<FMassConstSharedFragmentBitSet>();
}

inline FMassFragmentBitSet FMassArchetypeCompositionDescriptor::GetFragments() const
{
	return DebugGetFragments();
}

inline FMassTagBitSet FMassArchetypeCompositionDescriptor::GetTags() const
{
	return DebugGetTags();
}

inline FMassChunkFragmentBitSet FMassArchetypeCompositionDescriptor::GetChunkFragments() const
{
	return DebugGetChunkFragments();
}

inline FMassSharedFragmentBitSet FMassArchetypeCompositionDescriptor::GetSharedFragments() const
{
	return DebugGetSharedFragments();
}

inline FMassConstSharedFragmentBitSet FMassArchetypeCompositionDescriptor::GetConstSharedFragments() const
{
	return DebugGetConstSharedFragments();
}

inline void FMassArchetypeCompositionDescriptor::SetFragments(const FMassFragmentBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - UE::Mass::FElementBitSet::GetTypeBitArray(UE::Mass::EElementType::Fragment)) + InBitSet;
}

inline void FMassArchetypeCompositionDescriptor::SetTags(const FMassTagBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - UE::Mass::FElementBitSet::GetTypeBitArray(UE::Mass::EElementType::Tag)) + InBitSet;
}

inline void FMassArchetypeCompositionDescriptor::SetChunkFragments(const FMassChunkFragmentBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - UE::Mass::FElementBitSet::GetTypeBitArray(UE::Mass::EElementType::ChunkFragment)) + InBitSet;
}

inline void FMassArchetypeCompositionDescriptor::SetSharedFragments(const FMassSharedFragmentBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - UE::Mass::FElementBitSet::GetTypeBitArray(UE::Mass::EElementType::SharedFragment)) + InBitSet;
}

inline void FMassArchetypeCompositionDescriptor::SetConstSharedFragments(const FMassConstSharedFragmentBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - UE::Mass::FElementBitSet::GetTypeBitArray(UE::Mass::EElementType::ConstSharedFragment)) + InBitSet;
}

inline void FMassArchetypeCompositionDescriptor::SetAllSharedElements(const FMassElementBitSet& InBitSet)
{
	ElementsBitSet = (ElementsBitSet - ElementsBitSet.GetAllSharedFragments()) + InBitSet;
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

inline SIZE_T FMassArchetypeSharedFragmentValues::GetAllocatedSize() const
{
	return StoredElementsBitSet.GetAllocatedSize()
		+ ConstSharedFragments.GetAllocatedSize()
		+ SharedFragments.GetAllocatedSize();
}

inline bool FMassArchetypeSharedFragmentValues::IsSorted() const
{
	UE::TSharedLock ReadLock{ HashLock };
	return bSorted;
}

inline bool FMassArchetypeSharedFragmentValues::IsEmpty() const
{
	return ConstSharedFragments.IsEmpty() && SharedFragments.IsEmpty();
}

inline void FMassArchetypeSharedFragmentValues::Reset()
{
	UE::TUniqueLock ScopeLock{ HashLock };

	HashCache = UINT32_MAX;
	// an empty container is sorted: the rule DirtyHashCache applies, and the state a default-constructed instance starts in
	// IsSorted() and the DO_CHECK sortedness check on entity creation rely on it
	bSorted = true;
	StoredElementsBitSet.Reset();
	ConstSharedFragments.Reset();
	SharedFragments.Reset();
}

template<>
inline TArray<FSharedStruct>& FMassArchetypeSharedFragmentValues::GetMutableFragmentsContainerInternal<FSharedStruct>()
{
	return SharedFragments;
}

template<>
inline TArray<FConstSharedStruct>& FMassArchetypeSharedFragmentValues::GetMutableFragmentsContainerInternal<FConstSharedStruct>()
{
	return ConstSharedFragments;
}

#undef UE_API
