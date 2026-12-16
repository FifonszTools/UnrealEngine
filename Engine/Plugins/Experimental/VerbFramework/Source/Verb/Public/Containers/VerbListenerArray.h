// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ContainerElementTypeCompatibility.h"
#include "Misc/Timespan.h"
#include "Templates/UniquePtr.h"

/**
 * The TVerbListenerArray<T> allows you to create an array of elements that you can safely iterate and use, while at the
 * same time allowing them to be removed mid-way through operations.  This is subtly different from the RemoveCurrent()
 * capability of the normal array iterator.  In that situation you *know* you are mutating the array.  With the
 * TVerbListenerArray<T> you can safely run code that may or may not mutate the array in a way you don't know about, but
 * still be able to iterate the ORIGINAL set you started iterating with.  It's important to understand the
 * iterators do not own the CopyOnWrite clone of the array (there's only one), so if you are iterating the array,
 * and some nested code mutates the array, and then attempts to perform a ranged iterator on it, it will get the
 * original array, not the modified array.  So the TVerbListenerArray is not aware of scope or generations of changes.
 * Num(), Contains() and IsEmpty() read the live array, so they can disagree with a locked iteration.
 */
template<typename ElementType>
class TVerbListenerArray
{
public:
	typedef TVerbListenerArray ContainerType;
	typedef TArray<ElementType>::SizeType SizeType;

	template <typename InElementType, typename SizeType>
	struct TVerbListenerItemIterator
	{
		[[nodiscard]] explicit TVerbListenerItemIterator(ContainerType* InContainer, const SizeType& InIndex)
			: Container(InContainer)
			, Index(InIndex)
		{
			Container->Lock();
		}

		~TVerbListenerItemIterator()
		{
			Container->Unlock();
		}

		[[nodiscard]] InElementType& operator*() const
		{
			return (*Container->GetLiveOrBufferedArray())[Index];
		}

		TVerbListenerItemIterator& operator++()
		{
			++Index;
			return *this;
		}

		TVerbListenerItemIterator& operator--()
		{
			--Index;
			return *this;
		}

		/** conversion to "bool" returning true if the iterator still points at an element. */
		[[nodiscard]] explicit operator bool() const
		{
			return Container->GetLiveOrBufferedArray()->IsValidIndex(Index);
		}
		
	private:
		[[nodiscard]] friend bool operator!=(const TVerbListenerItemIterator& Lhs, const TVerbListenerItemIterator& Rhs)
		{
			return Lhs.Index != Rhs.Index;
		}

	private:
		ContainerType* Container;
		SizeType  Index;
	};

	typedef TVerbListenerItemIterator<ElementType, SizeType>       Iterator;
	typedef TVerbListenerItemIterator<const ElementType, SizeType> ConstIterator;

public:
	/** Locks the array: until the matching Unlock, iteration sees it as before the first change. Nestable */
	void Lock() const { bLockData++; }

	/** Ends one Lock; the last Unlock drops the pre-change copy. Extra Unlock calls ensure and reset the count */
	void Unlock() const
	{
		// Guard against more Unlock calls than Lock calls
		if (!ensureAlwaysMsgf(--bLockData >= 0, TEXT("Unlock called more times than Lock.")))
		{
			// Reset this so a subsequent call to Lock works as intended
			bLockData = 0;
		}

		if (bLockData == 0 && DataCopyBeforeModify)
		{
			DataCopyBeforeModify = nullptr;
		}
	}

	/** True between Lock and its matching Unlock */
	[[nodiscard]] bool IsLocked() const { return bLockData > 0; }

	[[nodiscard]] int32 Num() const { return LiveData.Num(); }
	
	template <typename ComparisonType>
	[[nodiscard]] bool Contains(const ComparisonType& Item) const { return LiveData.Contains(Item); }

	//////////////////////////////////////////////////////////////////////////////////

	SizeType Add(ElementType&& Item)
	{
		ModifyingArray();
		return LiveData.Add(MoveTempIfPossible(Item));
	}

	SizeType Add(const ElementType& Item)
	{
		ModifyingArray();
		return LiveData.Add(Item);
	}

	void Append(const ElementType* Ptr, SizeType Count)
	{
		ModifyingArray();
		LiveData.Append(Ptr, Count);
	}

	template <
		typename AliasElementType = ElementType
		UE_REQUIRES(TIsContainerElementTypeCopyable_V<AliasElementType>)
	>
	void Append(const typename TContainerElementTypeCompatibility<ElementType>::CopyFromOtherType* Ptr, SizeType Count)
	{
		ModifyingArray();
		LiveData.Append(Ptr, Count);
	}

	template <class PREDICATE_CLASS>
	SizeType RemoveAll(const PREDICATE_CLASS& Predicate)
	{
		ModifyingArray();
		return LiveData.RemoveAll(Predicate);
	}
	
	SizeType Remove(const ElementType& Item)
	{
		ModifyingArray();
		return LiveData.Remove(Item);
	}

	/**
	 * Returns the memory allocated by this object in Bytes. Does not include sizeof(*this).
	 */
	[[nodiscard]] SIZE_T GetAllocatedSize() const { return LiveData.GetAllocatedSize(); }

	[[nodiscard]] bool IsEmpty() const { return LiveData.IsEmpty(); }

	//////////////////////////////////////////////////////////////////////////////////

	/**
	 * DO NOT USE DIRECTLY
	 * STL-like iterators to enable range-based for loop support.
	 */
	[[nodiscard]] Iterator begin() { return Iterator(this, 0); }
	[[nodiscard]] Iterator end() { return Iterator(this, GetLiveOrBufferedArray()->Num()); }

	[[nodiscard]] ConstIterator begin() const { return ConstIterator(const_cast<ContainerType*>(this), 0); }
	[[nodiscard]] ConstIterator end() const { return ConstIterator(const_cast<ContainerType*>(this), GetLiveOrBufferedArray()->Num()); }
	
	TVerbListenerArray() = default;
	
	// Not copyable: the only holder is a TSharedPtr, and a copy would silently drop the lock state and the copy-before-modify buffer.
	TVerbListenerArray(const TVerbListenerArray&) = delete;
	TVerbListenerArray& operator=(const TVerbListenerArray&) = delete;
	
private:
	void ModifyingArray()
	{
		if (IsLocked() && DataCopyBeforeModify == nullptr)
		{
			DataCopyBeforeModify = MakeUnique<TArray<ElementType>>(LiveData);
		}
	}

private:
	TArray<ElementType> LiveData;
	mutable TUniquePtr<TArray<ElementType>> DataCopyBeforeModify = nullptr;
	/** Lock depth counter, despite the b prefix: Lock increments it, Unlock decrements it, and the array is locked while it is above 0 */
	mutable int32 bLockData = 0;

	const TArray<ElementType>* GetLiveOrBufferedArray() const { return (IsLocked() && DataCopyBeforeModify) ? DataCopyBeforeModify.Get() : &LiveData; }
	TArray<ElementType>* GetLiveOrBufferedArray() { return (IsLocked() && DataCopyBeforeModify) ? DataCopyBeforeModify.Get() : &LiveData; }
};

/** Locks a TVerbListenerArray for the lifetime of the guard, so nested code can add to or remove from it safely. */
template<typename ElementType>
class TVerbListenerArrayLock
{
public:
	[[nodiscard]] explicit TVerbListenerArrayLock(const TVerbListenerArray<ElementType>& InArray)
		: Array(InArray)
	{
		Array.Lock();
	}
	
	~TVerbListenerArrayLock()
	{
		Array.Unlock();
	}
	
	TVerbListenerArrayLock(const TVerbListenerArrayLock&) = delete;
	TVerbListenerArrayLock& operator=(const TVerbListenerArrayLock&) = delete;
	
private:
	const TVerbListenerArray<ElementType>& Array;
};
