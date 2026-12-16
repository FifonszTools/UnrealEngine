// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "HAL/PlatformMath.h"
#include "HAL/UnrealMemory.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h" // MoveTemp / Forward (required for standalone header compilation)
#include <atomic>
#include <type_traits>

namespace UE::StateStream::Private
{

/** Buckets of an FPow2ChunkedArray: 16 elements in the first, each twice the previous, 16M elements in all */
inline constexpr uint32 Pow2BucketCount = 21;

/** Array of chunks, each twice the size of the previous. Add and access are O(1), and Add is thread-safe.
 *  It never reallocates, so references stay valid. The first InlineBuckets chunks are found inline, the others through a
 *  table allocated with the first of them: an empty array holds no memory, and one within its inline chunks no table. All
 *  of them inline (Pow2BucketCount) for an array of the stream a hot path reads per entity: one load less per access, for
 *  the table's size held inline. */
template<typename T, uint32 InlineBuckets = 1>
class FPow2ChunkedArray
{
public:
	/** Elements of the first bucket, and of all of them at most */
	static constexpr uint32 MinSize = 16;
	static constexpr uint32 MaxSize = 16777216;

	/** Buckets skipped below MinSize: the first bucket holds MinSize elements */
	enum : uint32 { SkipCount = FGenericPlatformMath::CeilLogTwo(MinSize) };

	/** Buckets up to MaxSize elements */
	enum : uint32 { BucketCount = FGenericPlatformMath::CeilLogTwo(MaxSize) - SkipCount + 1 };
	static_assert(BucketCount == Pow2BucketCount && InlineBuckets >= 1 && InlineBuckets <= BucketCount);

	/** Buckets found through the table */
	static constexpr uint32 TableBuckets = BucketCount - InlineBuckets;

	/** Empty, no bucket allocated */
	inline FPow2ChunkedArray();

	/** Destructs the elements and frees the buckets */
	inline ~FPow2ChunkedArray();

	/** Held in place: readers keep references to its elements */
	FPow2ChunkedArray(const FPow2ChunkedArray&) = delete;
	FPow2ChunkedArray& operator=(const FPow2ChunkedArray&) = delete;

	/** Append a copy or a move of Value, from any thread; OutIndex receives its index */
	FORCEINLINE T& Add(const T& Value, uint32& OutIndex);
	FORCEINLINE T& Add(const T& Value);
	FORCEINLINE T& Add(T&& Value);

	/** Append a default-constructed element (grow-to-cover helper) */
	inline T& AddDefaulted();

	/** Bulk grow to NewNum slots WITHOUT constructing elements - single-threaded (caller serializes);
	 *  the caller owns element lifetime in the grown range. No-op when NewNum <= Num(). */
	inline void GrowToNum(uint32 NewNum);

	/** Bulk grow that COPY-CONSTRUCTS every new slot from InitValue BEFORE publishing Size - the
	 *  grow primitive for a lock-SERIALIZED grower racing lock-free probes (IsValidIndex / GetPtr /
	 *  GetOr): a probe either fails on the old Size or sees fully constructed elements. Add /
	 *  AddUninitialized / AddRange do NOT give this guarantee - their concurrent-adder contract claims Size
	 *  first and writes the element after, so a racing prober can pass the bounds check and read an
	 *  unconstructed slot. Single-threaded with respect to other growers. No-op when NewNum <= Num(). */
	template<typename InitType>
	inline void GrowToNumConstructed(uint32 NewNum, const InitType& InitValue);

	/** An element below Num */
	FORCEINLINE const T& operator[](uint32 Index) const;
	FORCEINLINE T& operator[](uint32 Index);

	/** Number of elements */
	FORCEINLINE uint32 Num() const;

	/** Whether Index is below Num */
	FORCEINLINE bool IsValidIndex(uint32 Index) const;

	/** An element below Num */
	FORCEINLINE const T& GetElementAt(uint32 Index) const;

	/** Lock-free tolerant element access: returns nullptr when Index is out of range OR when the
	 *  element's bucket is not yet published by a concurrent Add (Size is incremented before the
	 *  bucket CAS, so a racing reader can observe the count without the bucket). */
	FORCEINLINE const T* GetPtr(uint32 Index) const;
	FORCEINLINE T* GetPtr(uint32 Index);

	/** Lock-free tolerant read by value: Default when out of range or bucket unpublished. */
	FORCEINLINE T GetOr(uint32 Index, const T& Default) const;

	/** Append an unconstructed element, from any thread, for the caller to construct; OutIndex receives its index */
	FORCEINLINE void* AddUninitialized(uint32& OutIndex);

	/** Reserve Count consecutive elements in one atomic step and copy-construct them from Value, so concurrent adders
	 *  each fill a block of their own. Returns the first index. */
	inline uint32 AddRange(uint32 Count, const T& Value);

	/** Call Function(const T&) on every element in index order, a bucket at a time rather than an index lookup per
	 *  element. The elements must not be added to meanwhile. */
	template<typename FunctionType>
	inline void ForEachElement(const FunctionType& Function) const;

	/** Element access remembering the last bucket it used, for runs of nearby indices. Every index must be below Num. */
	class FLastBucketCursor
	{
	public:
		explicit FLastBucketCursor(FPow2ChunkedArray& InArray);

		/** An element below Num */
		FORCEINLINE T& operator[](uint32 Index);

	private:
		/** The array read */
		FPow2ChunkedArray& OwnerArray;

		/** The last bucket used: its elements, first index and size */
		T* BucketElements = nullptr;
		uint32 BucketStart = 0;
		uint32 BucketSize = 0;
	};

	/** The bucket of an element */
	FORCEINLINE uint32 GetBucketIndex(uint32 Index) const;

	/** The index of a bucket's first element */
	FORCEINLINE uint32 GetBucketStart(uint32 BucketIndex) const;

	/** Number of elements a bucket holds */
	FORCEINLINE uint32 GetBucketSize(uint32 BucketIndex) const;

	/** Destruct every element and free every bucket. NOT thread-safe. */
	inline void Reset();

	/** Destruct every element and keep every bucket, so a refill allocates nothing: for a list emptied and filled again
	 *  each tick. NOT thread-safe. */
	inline void ResetKeepingCapacity();

	/** Number of elements the allocated buckets hold */
	inline uint32 GetCapacity() const;

	/** Bytes of the buckets and of their table */
	inline uint64 GetAllocatedSize() const;

private:
	/** A bucket, null when unpublished */
	FORCEINLINE void* LoadBucket(const uint32 BucketIndex, const std::memory_order MemoryOrder = std::memory_order_relaxed) const
	{
		if constexpr (TableBuckets == 0)
		{
			return InlineSlots[BucketIndex].load(MemoryOrder);
		}
		else
		{
			if (BucketIndex < InlineBuckets)
			{
				return InlineSlots[BucketIndex].load(MemoryOrder);
			}
			const std::atomic<void*>* const Table = BucketTable.load(std::memory_order_acquire);
			return Table ? Table[BucketIndex - InlineBuckets].load(MemoryOrder) : nullptr;
		}
	}

	/** A bucket's slot, the table published by the first thread needing one */
	inline std::atomic<void*>& GetBucketSlot(uint32 BucketIndex);

	/** Raw slot address without the liveness check (for constructing into not-yet-published slots) */
	inline T* GetSlotPtr(uint32 Index);

	/** Publish a bucket at BucketIndex unless another thread already has, and return the published one */
	inline void* PublishBucket(uint32 BucketIndex);

	/** Number of elements, claimed before they are written by concurrent adders */
	std::atomic<uint32> Size = 0;

	/** The first InlineBuckets buckets, each published once */
	std::atomic<void*> InlineSlots[InlineBuckets] = {};

	/** The TableBuckets others, each twice the size of the previous, published once; the table published with the first */
	std::atomic<std::atomic<void*>*> BucketTable = nullptr;
};

template<typename T, uint32 InlineBuckets>
FORCEINLINE bool FPow2ChunkedArray<T, InlineBuckets>::IsValidIndex(uint32 Index) const
{
	return Index < Size;
}

template<typename T, uint32 InlineBuckets>
FORCEINLINE T* FPow2ChunkedArray<T, InlineBuckets>::GetPtr(uint32 Index)
{
	return const_cast<T*>(static_cast<const FPow2ChunkedArray*>(this)->GetPtr(Index));
}

template<typename T, uint32 InlineBuckets>
FORCEINLINE T FPow2ChunkedArray<T, InlineBuckets>::GetOr(uint32 Index, const T& Default) const
{
	const T* Ptr = GetPtr(Index);
	return Ptr ? *Ptr : Default;
}

template<typename T, uint32 InlineBuckets>
template<typename FunctionType>
void FPow2ChunkedArray<T, InlineBuckets>::ForEachElement(const FunctionType& Function) const
{
	const uint32 NumElements = Size;
	for (uint32 BucketIndex = 0, BucketStart = 0; BucketStart < NumElements; ++BucketIndex)
	{
		const T* Elements = static_cast<const T*>(LoadBucket(BucketIndex));
		const uint32 BucketEnd = FPlatformMath::Min(BucketStart + GetBucketSize(BucketIndex), NumElements);
		for (uint32 Index = BucketStart; Index < BucketEnd; ++Index)
		{
			Function(Elements[Index - BucketStart]);
		}
		BucketStart = BucketEnd;
	}
}

template<typename T, uint32 InlineBuckets>
FPow2ChunkedArray<T, InlineBuckets>::FLastBucketCursor::FLastBucketCursor(FPow2ChunkedArray& InArray)
	: OwnerArray(InArray)
{
}

template<typename T, uint32 InlineBuckets>
FORCEINLINE T& FPow2ChunkedArray<T, InlineBuckets>::FLastBucketCursor::operator[](uint32 Index)
{
	// Unsigned, so an index before the bucket wraps around and also misses
	if (Index - BucketStart >= BucketSize)
	{
		const uint32 BucketIndex = OwnerArray.GetBucketIndex(Index);
		BucketStart = OwnerArray.GetBucketStart(BucketIndex);
		BucketSize = OwnerArray.GetBucketSize(BucketIndex);
		BucketElements = static_cast<T*>(OwnerArray.LoadBucket(BucketIndex));
	}
	return BucketElements[Index - BucketStart];
}

template<typename T, uint32 InlineBuckets>
T* FPow2ChunkedArray<T, InlineBuckets>::GetSlotPtr(uint32 Index)
{
	const uint32 BucketIndex = GetBucketIndex(Index);
	return static_cast<T*>(LoadBucket(BucketIndex)) + (Index - GetBucketStart(BucketIndex));
}

template<typename T, uint32 InlineBuckets>
void FPow2ChunkedArray<T, InlineBuckets>::Reset()
{
	// Visit every bucket, not only those covering Size: ResetKeepingCapacity keeps them all
	uint32 Left = Size;
	for (uint32 BucketIndex=0; BucketIndex < BucketCount; ++BucketIndex)
	{
		T* Elements = static_cast<T*>(LoadBucket(BucketIndex));
		if (!Elements)
		{
			continue;
		}
		uint32 LeftInBucket = FPlatformMath::Min(Left, GetBucketSize(BucketIndex));
		if (!std::is_trivially_destructible_v<T>)
		{
			for (uint32 I=0, E=LeftInBucket; I!=E; ++I)
			{
				Elements[I].~T();
			}
		}
		Left -= LeftInBucket;
		FMemory::Free(Elements);
	}
	Size = 0;
	for (std::atomic<void*>& Slot : InlineSlots)
	{
		Slot.store(nullptr, std::memory_order_relaxed);
	}
	delete[] BucketTable.exchange(nullptr, std::memory_order_relaxed);
}

template<typename T, uint32 InlineBuckets>
void FPow2ChunkedArray<T, InlineBuckets>::ResetKeepingCapacity()
{
	const uint32 NumElements = Size;
	if constexpr (!std::is_trivially_destructible_v<T>)
	{
		for (uint32 Index = 0; Index < NumElements; ++Index)
		{
			GetSlotPtr(Index)->~T();
		}
	}
	Size = 0;
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::GetCapacity() const
{
	uint32 Capacity = 0;
	for (uint32 BucketIndex = 0; BucketIndex < BucketCount; ++BucketIndex)
	{
		if (LoadBucket(BucketIndex))
		{
			Capacity += GetBucketSize(BucketIndex);
		}
	}
	return Capacity;
}

template<typename T, uint32 InlineBuckets>
uint64 FPow2ChunkedArray<T, InlineBuckets>::GetAllocatedSize() const
{
	return uint64(GetCapacity()) * sizeof(T) + (BucketTable.load(std::memory_order_relaxed) ? TableBuckets * sizeof(std::atomic<void*>) : 0);
}

template<typename T, uint32 InlineBuckets>
FPow2ChunkedArray<T, InlineBuckets>::FPow2ChunkedArray()
{
}

template<typename T, uint32 InlineBuckets>
FPow2ChunkedArray<T, InlineBuckets>::~FPow2ChunkedArray()
{
	Reset();
}

template<typename T, uint32 InlineBuckets>
T& FPow2ChunkedArray<T, InlineBuckets>::Add(const T& Value, uint32& OutIndex)
{
	return *new (AddUninitialized(OutIndex)) T(Value);
}

template<typename T, uint32 InlineBuckets>
T& FPow2ChunkedArray<T, InlineBuckets>::Add(const T& Value)
{
	uint32 OutIndex;
	return *new (AddUninitialized(OutIndex)) T(Value);
}

template<typename T, uint32 InlineBuckets>
T& FPow2ChunkedArray<T, InlineBuckets>::Add(T&& Value)
{
	uint32 OutIndex;
	return *new (AddUninitialized(OutIndex)) T(MoveTemp(Value));
}

template<typename T, uint32 InlineBuckets>
T& FPow2ChunkedArray<T, InlineBuckets>::AddDefaulted()
{
	uint32 OutIndex;
	return *new (AddUninitialized(OutIndex)) T();
}

template<typename T, uint32 InlineBuckets>
void FPow2ChunkedArray<T, InlineBuckets>::GrowToNum(uint32 NewNum)
{
	// Single-threaded bulk grow (caller serializes growers, e.g. under an allocator lock). The grown
	// slots are UNINITIALIZED - the caller owns element lifetime (placement-new before use, and it must
	// ensure every slot below Size is in a destructible state before destruction/Reset). Buckets are
	// published with the same CAS as AddUninitialized, so concurrent lock-free readers of already
	// published elements stay safe; Size is a monotonic atomic bump.
	uint32 CurrentNum = Size;
	if (NewNum <= CurrentNum)
	{
		return;
	}
	const uint32 FirstBucket = GetBucketIndex(CurrentNum);
	const uint32 LastBucket = GetBucketIndex(NewNum - 1);
	check(LastBucket < BucketCount);
	for (uint32 BucketIndex = FirstBucket; BucketIndex <= LastBucket; ++BucketIndex)
	{
		PublishBucket(BucketIndex);
	}
	Size = NewNum;
}

template<typename T, uint32 InlineBuckets>
template<typename InitType>
void FPow2ChunkedArray<T, InlineBuckets>::GrowToNumConstructed(uint32 NewNum, const InitType& InitValue)
{
	const uint32 CurrentNum = Size;
	if (NewNum <= CurrentNum)
	{
		return;
	}
	const uint32 FirstBucket = GetBucketIndex(CurrentNum);
	const uint32 LastBucket = GetBucketIndex(NewNum - 1);
	check(LastBucket < BucketCount);
	for (uint32 BucketIndex = FirstBucket; BucketIndex <= LastBucket; ++BucketIndex)
	{
		PublishBucket(BucketIndex);
	}
	// Construct every new slot BEFORE the Size publish - the whole point of this primitive (see decl).
	for (uint32 Index = CurrentNum; Index < NewNum; ++Index)
	{
		new (GetSlotPtr(Index)) T(InitValue);
	}
	Size = NewNum;
}

template<typename T, uint32 InlineBuckets>
const T* FPow2ChunkedArray<T, InlineBuckets>::GetPtr(uint32 Index) const
{
	if (Index >= Size)
	{
		return nullptr;
	}
	const uint32 BucketIndex = GetBucketIndex(Index);
	const T* BucketPtr = static_cast<const T*>(LoadBucket(BucketIndex, std::memory_order_seq_cst));
	return BucketPtr ? BucketPtr + (Index - GetBucketStart(BucketIndex)) : nullptr;
}

template<typename T, uint32 InlineBuckets>
const T& FPow2ChunkedArray<T, InlineBuckets>::operator[](uint32 Index) const
{
	return GetElementAt(Index);
}

template<typename T, uint32 InlineBuckets>
T& FPow2ChunkedArray<T, InlineBuckets>::operator[](uint32 Index)
{
	return const_cast<T&>(GetElementAt(Index));
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::Num() const
{
	return Size;
}

template<typename T, uint32 InlineBuckets>
const T& FPow2ChunkedArray<T, InlineBuckets>::GetElementAt(uint32 Index) const
{
	// Most element accesses come through here (FLastBucketCursor and ForEachElement walk the buckets directly): debug builds only
	checkSlow(Index < Size);
	uint32 BucketIndex = GetBucketIndex(Index);
	uint32 BucketStart = GetBucketStart(BucketIndex);
	uint32 BucketOffset = Index - BucketStart;
	return static_cast<const T*>(LoadBucket(BucketIndex))[BucketOffset];
}

template<typename T, uint32 InlineBuckets>
void* FPow2ChunkedArray<T, InlineBuckets>::AddUninitialized(uint32& OutIndex)
{
	uint32 Index = Size++;
	uint32 BucketIndex = GetBucketIndex(Index);
	check(BucketIndex < BucketCount);

	void* Bucket = PublishBucket(BucketIndex);

	uint32 BucketStart = GetBucketStart(BucketIndex);
	uint32 BucketOffset = Index - BucketStart;

	OutIndex = Index;

	return static_cast<T*>(Bucket) + BucketOffset;
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::AddRange(uint32 Count, const T& Value)
{
	const uint32 FirstIndex = Size.fetch_add(Count);
	const uint32 EndIndex = FirstIndex + Count;
	check(Count > 0 && GetBucketIndex(EndIndex - 1) < BucketCount);
	for (uint32 BucketIndex = GetBucketIndex(FirstIndex), LastBucket = GetBucketIndex(EndIndex - 1); BucketIndex <= LastBucket; ++BucketIndex)
	{
		PublishBucket(BucketIndex);
	}
	for (uint32 Index = FirstIndex; Index < EndIndex; ++Index)
	{
		new (GetSlotPtr(Index)) T(Value);
	}
	return FirstIndex;
}

template<typename T, uint32 InlineBuckets>
void* FPow2ChunkedArray<T, InlineBuckets>::PublishBucket(uint32 BucketIndex)
{
	std::atomic<void*>& Bucket = GetBucketSlot(BucketIndex);
	void* Published = Bucket.load();
	if (!Published)
	{
		void* NewPtr = FMemory::Malloc(GetBucketSize(BucketIndex) * sizeof(T), alignof(T));
		if (Bucket.compare_exchange_strong(Published, NewPtr))
		{
			Published = NewPtr;
		}
		else
		{
			// Another thread published first, and the exchange loaded its bucket into Published
			FMemory::Free(NewPtr);
		}
	}
	return Published;
}

template<typename T, uint32 InlineBuckets>
std::atomic<void*>& FPow2ChunkedArray<T, InlineBuckets>::GetBucketSlot(const uint32 BucketIndex)
{
	if (BucketIndex < InlineBuckets)
	{
		return InlineSlots[BucketIndex];
	}
	std::atomic<void*>* Table = BucketTable.load(std::memory_order_acquire);
	if (UNLIKELY(!Table))
	{
		std::atomic<void*>* const NewTable = new std::atomic<void*>[TableBuckets]();
		if (BucketTable.compare_exchange_strong(Table, NewTable, std::memory_order_acq_rel))
		{
			Table = NewTable;
		}
		else
		{
			// Another thread published first, and the exchange loaded its table into Table
			delete[] NewTable;
		}
	}
	return Table[BucketIndex - InlineBuckets];
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::GetBucketIndex(uint32 Index) const
{
	return uint32(FPlatformMath::FloorLog2(Index / 16 + 1));
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::GetBucketStart(uint32 BucketIndex) const
{
	return BucketIndex ? 16 * ((1 << BucketIndex) - 1) : 0;
}

template<typename T, uint32 InlineBuckets>
uint32 FPow2ChunkedArray<T, InlineBuckets>::GetBucketSize(uint32 BucketIndex) const
{
	return FPlatformMath::Max(MinSize, 1u << (BucketIndex + SkipCount));
}

}
