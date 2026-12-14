// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Misc/ScopeLock.h"

#include <type_traits>

namespace UE::PixelStreaming2
{
	/** A TThreadSafeMapBase specialization that only allows a single value associated with each key whilst being thread safe.*/
	template <typename InKeyType, typename InValueType, typename SetAllocator = FDefaultSetAllocator, typename KeyFuncs = TDefaultMapHashableKeyFuncs<InKeyType, InValueType, false>>
	class TThreadSafeMap : protected TSortableMapBase<InKeyType, InValueType, SetAllocator, KeyFuncs>
	{
		template <typename, typename>
		friend class TScriptThreadSafeMap;

		static_assert(!KeyFuncs::bAllowDuplicateKeys, "TThreadSafeMap cannot be instantiated with a KeyFuncs which allows duplicate keys");

	public:
		typedef InKeyType	 KeyType;
		typedef InValueType	 ValueType;
		typedef SetAllocator SetAllocatorType;
		typedef KeyFuncs	 KeyFuncsType;

		typedef TSortableMapBase<KeyType, ValueType, SetAllocator, KeyFuncs> Super;
		typedef typename Super::KeyInitType									 KeyInitType;
		typedef TPair<KeyType, ValueType>									 ElementType;

PRAGMA_DISABLE_DEPRECATION_WARNINGS
		UE_DEPRECATED(5.8, "KeyConstPointerType is deprecated - use KeyInitType instead.")
		typedef typename Super::KeyConstPointerType							 KeyConstPointerType;
PRAGMA_ENABLE_DEPRECATION_WARNINGS

		TThreadSafeMap() = default;
		TThreadSafeMap(TThreadSafeMap&&) = default;
		TThreadSafeMap(const TThreadSafeMap&) = default;
		TThreadSafeMap& operator=(TThreadSafeMap&&) = default;
		TThreadSafeMap& operator=(const TThreadSafeMap&) = default;

		/** Constructor for moving elements from a TThreadSafeMap with a different SetAllocator */
		template <typename OtherSetAllocator>
		TThreadSafeMap(TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>&& Other)
			: Super(MoveTemp(Other))
		{
		}

		/** Constructor for copying elements from a TThreadSafeMap with a different SetAllocator */
		template <typename OtherSetAllocator>
		TThreadSafeMap(const TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>& Other)
			: Super(Other)
		{
		}

		/** Constructor which gets its elements from a native initializer list */
		TThreadSafeMap(std::initializer_list<TPair<KeyType, ValueType>> InitList)
		{
			FScopeLock Lock(&Mutex);

			this->Reserve((int32)InitList.size());
			for (const TPair<KeyType, ValueType>& Element : InitList)
			{
				this->Add(Element.Key, Element.Value);
			}
		}

		/** Assignment operator for moving elements from a TThreadSafeMap with a different SetAllocator */
		template <typename OtherSetAllocator>
		TThreadSafeMap& operator=(TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>&& Other)
		{
			// Move Pairs so they they are destroyed outside of the ScopeLock
			TSet<TPair<KeyType, ValueType>, KeyFuncs, SetAllocator> MovedPairs;
			{
				FScopeLock Lock(&Mutex);
				MovedPairs = MoveTemp(Super::Pairs);

				(Super&)* this = MoveTemp(Other);
			}
			MovedPairs.Empty();
			return *this;
		}

		/** Assignment operator for copying elements from a TThreadSafeMap with a different SetAllocator */
		template <typename OtherSetAllocator>
		TThreadSafeMap& operator=(const TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>& Other)
		{
			// Move Pairs so they they are destroyed outside of the ScopeLock
			TSet<TPair<KeyType, ValueType>, KeyFuncs, SetAllocator> MovedPairs;
			{
				FScopeLock Lock(&Mutex);
				MovedPairs = MoveTemp(Super::Pairs);

				(Super&)* this = Other;
			}
			MovedPairs.Empty();
			return *this;
		}

		/** Assignment operator which gets its elements from a native initializer list */
		TThreadSafeMap& operator=(std::initializer_list<TPair<KeyType, ValueType>> InitList)
		{
			FScopeLock Lock(&Mutex);

			this->Empty((int32)InitList.size());
			for (const TPair<KeyType, ValueType>& Element : InitList)
			{
				this->Add(Element.Key, Element.Value);
			}
			return *this;
		}

		/**
		 * Remove the pair with the specified key and copies the value
		 * that was removed to the ref parameter
		 *
		 * @param Key The key to search for
		 * @param OutRemovedValue If found, the value that was removed (not modified if the key was not found)
		 * @return whether or not the key was found
		 */
		FORCEINLINE bool RemoveAndCopyValue(KeyInitType Key, ValueType& OutRemovedValue)
		{
			FScopeLock Lock(&Mutex);

			const FSetElementId PairId = Super::Pairs.FindId(Key);
			if (!PairId.IsValidId())
			{
				return false;
			}

			OutRemovedValue = MoveTempIfPossible(Super::Pairs[PairId].Value);
			Super::Pairs.Remove(PairId);
			return true;
		}

		/** See RemoveAndCopyValue() and class documentation section on ByHash() functions */
		template <typename ComparableKey>
		FORCEINLINE bool RemoveAndCopyValueByHash(uint32 KeyHash, const ComparableKey& Key, ValueType& OutRemovedValue)
		{
			FScopeLock Lock(&Mutex);

			const FSetElementId PairId = Super::Pairs.FindIdByHash(KeyHash, Key);
			if (!PairId.IsValidId())
			{
				return false;
			}

			OutRemovedValue = MoveTempIfPossible(Super::Pairs[PairId].Value);
			Super::Pairs.Remove(PairId);
			return true;
		}

		/**
		 * Find a pair with the specified key, removes it from the map, and returns the value part of the pair.
		 *
		 * If no pair was found, an exception is thrown.
		 *
		 * @param Key the key to search for
		 * @return whether or not the key was found
		 */
		FORCEINLINE ValueType FindAndRemoveChecked(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			const FSetElementId PairId = Super::Pairs.FindId(Key);
			check(PairId.IsValidId());
			ValueType Result = MoveTempIfPossible(Super::Pairs[PairId].Value);
			Super::Pairs.Remove(PairId);
			return Result;
		}

		/**
		 * Move all items from another map into our map (if any keys are in both,
		 * the value from the other map wins) and empty the other map.
		 *
		 * @param OtherMap The other map of items to move the elements from.
		 */
		template <typename OtherSetAllocator>
		void Append(TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>&& OtherMap)
		{
			AppendPairs(OtherMap.TakePairs());
		}

		/**
		 * Add all items from another map to our map (if any keys are in both,
		 * the value from the other map wins).
		 *
		 * @param OtherMap The other map of items to add.
		 */
		template <typename OtherSetAllocator>
		void Append(const TThreadSafeMap<KeyType, ValueType, OtherSetAllocator, KeyFuncs>& OtherMap)
		{
			AppendPairs(OtherMap.CopyPairs());
		}

		FORCEINLINE ValueType& operator[](KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->FindChecked(Key);
		}

		FORCEINLINE const ValueType& operator[](KeyInitType Key) const
		{
			FScopeLock Lock(&Mutex);

			return static_cast<const Super*>(this)->FindChecked(Key);
		}

		/** Marks the end of a snapshot iterator range. Returned by end() for range-based for loops. */
		struct FSnapshotEnd
		{
		};

		/**
		 * Iterates a copy of the map's pairs taken under the lock when the iterator is created. No lock is held while the
		 * loop body runs, so the body may call any map method or into code that takes other locks, and changes to the map
		 * made during iteration are not seen. Values are read-only because writes would only reach the copy.
		 */
		template <bool bConst>
		class TBaseSnapshotIterator
		{
		public:
			using OwnerType = std::conditional_t<bConst, const TThreadSafeMap, TThreadSafeMap>;

			explicit TBaseSnapshotIterator(OwnerType& InOwner)
				: Owner(InOwner)
				, SnapshotPairs(InOwner.CopyPairs())
			{
			}

			TBaseSnapshotIterator& operator++()
			{
				++Index;
				return *this;
			}

			[[nodiscard]] explicit operator bool() const
			{
				return SnapshotPairs.IsValidIndex(Index);
			}

			[[nodiscard]] const ElementType& operator*() const
			{
				return SnapshotPairs[Index];
			}

			[[nodiscard]] const ElementType* operator->() const
			{
				return &SnapshotPairs[Index];
			}

			[[nodiscard]] const KeyType& Key() const
			{
				return SnapshotPairs[Index].Key;
			}

			[[nodiscard]] const ValueType& Value() const
			{
				return SnapshotPairs[Index].Value;
			}

			/**
			 * Removes the current key from the map if it still holds the value this iterator saw. If another thread replaced the
			 * value since the snapshot was taken, the new entry is kept. The iteration itself is unaffected.
			 */
			void RemoveCurrent()
				requires(!bConst)
			{
				Owner.RemoveIfValueEquals(SnapshotPairs[Index].Key, SnapshotPairs[Index].Value);
			}

			[[nodiscard]] friend bool operator!=(const TBaseSnapshotIterator& Iterator, FSnapshotEnd)
			{
				return static_cast<bool>(Iterator);
			}

		private:
			OwnerType&			Owner;
			TArray<ElementType> SnapshotPairs;
			int32				Index = 0;
		};

		using TSnapshotIterator = TBaseSnapshotIterator<false>;
		using TConstSnapshotIterator = TBaseSnapshotIterator<true>;

		/** See TBaseSnapshotIterator. */
		[[nodiscard]] TSnapshotIterator CreateIterator()
		{
			return TSnapshotIterator(*this);
		}

		/** See TBaseSnapshotIterator. */
		[[nodiscard]] TConstSnapshotIterator CreateConstIterator() const
		{
			return TConstSnapshotIterator(*this);
		}

		/** Range-based for support. Each loop iterates its own snapshot, see TBaseSnapshotIterator. */
		[[nodiscard]] TSnapshotIterator begin()
		{
			return TSnapshotIterator(*this);
		}

		[[nodiscard]] TConstSnapshotIterator begin() const
		{
			return TConstSnapshotIterator(*this);
		}

		[[nodiscard]] FSnapshotEnd end() const
		{
			return FSnapshotEnd();
		}

		FORCEINLINE ValueType& FindOrAdd(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->FindOrAdd(Key);
		}

		FORCEINLINE ValueType* Find(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Find(Key);
		}

		FORCEINLINE ValueType FindRef(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->FindRef(Key);
		}

		FORCEINLINE int32 Remove(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Remove(Key);
		}

		FORCEINLINE bool IsEmpty()
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->IsEmpty();
		}

		FORCEINLINE void Empty(int32 ExpectedNumElements = 0)
		{
			// Move Pairs so they they are destroyed outside of the ScopeLock
			TSet<TPair<KeyType, ValueType>, KeyFuncs, SetAllocator> MovedPairs;
			{
				FScopeLock Lock(&Mutex);
				MovedPairs = MoveTemp(Super::Pairs);
			}
			MovedPairs.Empty(ExpectedNumElements);
		}

		template <typename InSetKeyFuncs, typename InSetAllocator>
		int32 GetKeys(TSet<KeyType, InSetKeyFuncs, InSetAllocator>& OutKeys)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->GetKeys(OutKeys);
		}

		[[nodiscard]] FORCEINLINE bool Contains(KeyInitType Key)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Contains(Key);
		}

		FORCEINLINE ValueType& Add(const KeyType& InKey, const ValueType& InValue)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Emplace(InKey, InValue);
		}

		FORCEINLINE ValueType& Add(const KeyType& InKey, ValueType&& InValue)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Emplace(InKey, MoveTempIfPossible(InValue));
		}

		FORCEINLINE ValueType& Add(KeyType&& InKey, const ValueType& InValue)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Emplace(MoveTempIfPossible(InKey), InValue);
		}

		FORCEINLINE ValueType& Add(KeyType&& InKey, ValueType&& InValue)
		{
			FScopeLock Lock(&Mutex);

			return static_cast<Super*>(this)->Emplace(MoveTempIfPossible(InKey), MoveTempIfPossible(InValue));
		}

	private:
		template <typename, typename, typename, typename>
		friend class TThreadSafeMap;

		[[nodiscard]] TArray<ElementType> CopyPairs() const
		{
			FScopeLock Lock(&Mutex);

			TArray<ElementType> Result;
			Result.Reserve(Super::Pairs.Num());
			for (const ElementType& Pair : Super::Pairs)
			{
				Result.Add(Pair);
			}
			return Result;
		}

		[[nodiscard]] TArray<ElementType> TakePairs()
		{
			FScopeLock Lock(&Mutex);

			TArray<ElementType> Result;
			Result.Reserve(Super::Pairs.Num());
			for (ElementType& Pair : Super::Pairs)
			{
				Result.Add(MoveTemp(Pair));
			}
			Super::Pairs.Empty();
			return Result;
		}

		void RemoveIfValueEquals(KeyInitType Key, const ValueType& ExpectedValue)
		{
			FScopeLock Lock(&Mutex);

			const ValueType* const CurrentValue = static_cast<Super*>(this)->Find(Key);
			if (CurrentValue != nullptr && *CurrentValue == ExpectedValue)
			{
				static_cast<Super*>(this)->Remove(Key);
			}
		}

		// Takes pairs already extracted from another map, so this map's lock is never held together with the other's
		void AppendPairs(TArray<ElementType>&& InPairs)
		{
			FScopeLock Lock(&Mutex);

			this->Reserve(this->Num() + InPairs.Num());
			for (ElementType& Pair : InPairs)
			{
				static_cast<Super*>(this)->Emplace(MoveTemp(Pair.Key), MoveTemp(Pair.Value));
			}
		}

		mutable FCriticalSection Mutex;
	};

} // namespace UE::PixelStreaming2