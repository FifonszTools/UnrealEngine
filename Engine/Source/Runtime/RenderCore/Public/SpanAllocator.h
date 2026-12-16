// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#define UE_API RENDERCORE_API

// Debug-only stats/registry; compiled out of Shipping.
#ifndef SPAN_ALLOCATOR_STATS
#define SPAN_ALLOCATOR_STATS (!UE_BUILD_SHIPPING)
#endif

// Snapshot from FSpanAllocator::GetStats(). Counts are in elements; bytes need a non-zero BytesPerElement.
struct FSpanAllocatorStats
{
	int32 AllocatedCount = 0;		// elements in use
	int32 MaxSize = 0;				// GetMaxSize() (peak when grow-only)
	int32 CurrentMaxSize = 0;		// live linear range
	int32 PeakMaxSize = 0;			// peak since last Reset/Empty
	int32 FreeCount = 0;			// free elements inside the range (the holes)
	int32 NumFreeSpans = 0;			// hole count, adjacent/overlapping merged
	int32 LargestFreeSpan = 0;
	int32 SmallestFreeSpan = 0;		// 0 when no holes
	int32 NumPendingFreeSpans = 0;	// frees not yet consolidated
	SIZE_T BookkeepingBytes = 0;	// the allocator's own free-list memory
	uint32 BytesPerElement = 0;		// 0 = counts only
	bool bGrowOnly = false;

	// 0 = free space is one contiguous block, approaches 1 as it scatters into more holes.
	float ExternalFragmentation = 0.0f;
	float Utilization = 0.0f;		// AllocatedCount / CurrentMaxSize

	inline float GetAverageFreeSpanSize() const
	{
		return NumFreeSpans > 0 ? (float)FreeCount / (float)NumFreeSpans : 0.0f;
	}
};

/**
 * Allocator for spans from some range that is allowed to grow and shrink to accomodate the allocations.
 * Implementation is biased towards the case where allocations and frees are performed in bulk, if they are interleaved performance will degrade.
 * Prefers allocations at the start of the range, such that the high-watermark can be reduced optimally.
 * Primarily optimized for the use-case where span size == 1, for variable span size allocation performance is sub-optimal as it does not accelerate the search for larger allocs.
 */
class FSpanAllocator
{
public:
	/**
	 * If bInGrowOnly is true the size reported by GetMaxSize() will never decrease except when for when Reset() or Empty() is called.
	 */
	UE_API FSpanAllocator(bool bInGrowOnly = false);

#if SPAN_ALLOCATOR_STATS
	UE_API ~FSpanAllocator();

	// The registry is keyed by address, so a copy/move just isn't registered until RegisterForStats() is
	// called again (Unregister is a no-op for an unknown address). Defaulting keeps the existing value semantics.
	FSpanAllocator(const FSpanAllocator&) = default;
	FSpanAllocator& operator=(const FSpanAllocator&) = default;
	FSpanAllocator(FSpanAllocator&&) = default;
	FSpanAllocator& operator=(FSpanAllocator&&) = default;
#endif

	// Allocate a range.  Returns allocated StartOffset.
	inline int32 Allocate(int32 Num = 1)
	{
		int32 FoundIndex = SearchFreeList(Num, FirstNonEmptySpan);

		if (FoundIndex == INDEX_NONE && !PendingFreeSpans.IsEmpty())
		{
			Consolidate();
			FoundIndex = SearchFreeList(Num, FirstNonEmptySpan);
		}

		CurrentSize += Num;

		// Use an existing free span if one is found
		if (FoundIndex != INDEX_NONE)
		{
			FLinearAllocation FreeSpan = FreeSpans[FoundIndex];

			// Update existing free span with remainder, 
			// note: may become zero, not removing empty spans to avoid moving free list, will be cleaned out when consolidating.
			FreeSpans[FoundIndex] = FLinearAllocation{ FreeSpan.StartOffset + Num, FreeSpan.Num - Num };

			// If this span is now empty && the found index was the first non-empty, we update the first non-empty span index past this.
			if (FreeSpan.Num == Num && FirstNonEmptySpan == FoundIndex)
			{
				FirstNonEmptySpan = FoundIndex + 1;
			}

			return FreeSpan.StartOffset;
		}

		// New allocation
		int32 StartOffset = CurrentMaxSize;
		CurrentMaxSize = CurrentMaxSize + Num;

		PeakMaxSize = FMath::Max(PeakMaxSize, CurrentMaxSize);

		return StartOffset;
	}

	// Free an already allocated range.  
	inline void Free(int32 BaseOffset, int32 Num = 1)
	{
		checkSlow(BaseOffset + Num <= CurrentMaxSize);
		checkSlow(Num <= CurrentSize);
		PendingFreeSpans.Add(FLinearAllocation{ BaseOffset, Num });
		CurrentSize -= Num;
	}

	UE_API void Reset();

	UE_API void Empty();

	inline int32 GetSparselyAllocatedSize() const
	{
		return CurrentSize;
	}

	inline int32 GetMaxSize() const
	{
		return bGrowOnly ? PeakMaxSize : CurrentMaxSize;
	}

	inline int32 GetNumFreeSpans() const
	{
		return FreeSpans.Num() + PendingFreeSpans.Num();
	}

	inline int32 GetNumPendingFreeSpans() const
	{
		return PendingFreeSpans.Num();
	}

	SIZE_T GetAllocatedSize() const
	{
		return FreeSpans.GetAllocatedSize() + PendingFreeSpans.GetAllocatedSize();
	}

#if DO_CHECK
	/**
	 * Loop over all free spans and check if Index is in any of them.
	 * Note: Very costly, only intended for debugging use, and probably best if under a toggle even then.
	 */
	UE_API bool IsFree(int32 Index) const;
#endif // DO_CHECK

	/**
	 * Between these calls to Free just appends the allocation to the free list, rather than trying to merge with existing allocations.
	 * At EndDeferMerges the free list is consolidated by sorting and merging all spans. This amortises the cost of the merge over many calls.
	 */
	UE_API void Consolidate();

	// Reads the free list, so call from the thread that owns the allocator (render-thread allocators go
	// through the registry's render-thread capture). Non-mutating.
	UE_API FSpanAllocatorStats GetStats() const;

#if SPAN_ALLOCATOR_STATS
	/**
	 * Adds this allocator to the stats registry so the SpanAllocator.Stats.* overlay can show it. Call once
	 * after construction.
	 * @param InBytesPerElement  Element stride for byte sizes; 0 = counts only.
	 * @param InContext          Grouping label, e.g. the owning world ("Editor"/"PIE"/"Game"/"Preview").
	 * @param bInIsPrimary       False for preview/thumbnail scenes, which the overlay hides by default.
	 */
	UE_API void RegisterForStats(FName InDebugName, uint32 InBytesPerElement = 0, FName InContext = NAME_None, bool bInIsPrimary = true);

	// Called automatically from the destructor.
	UE_API void UnregisterFromStats();
#else
	// No-ops so call sites need no #if guards in Shipping.
	inline void RegisterForStats(FName, uint32 = 0, FName = NAME_None, bool = true) {}
	inline void UnregisterFromStats() {}
#endif

private:
	
	struct FLinearAllocation
	{
		int32 StartOffset;
		int32 Num;

		inline bool operator<(const FLinearAllocation& Other) const
		{
			return StartOffset < Other.StartOffset;
		}
	};
	
	// Total of number of items currently allocated
	int32 CurrentSize;
	// Size of the linear range used by the allocator
	int32 CurrentMaxSize;
	// Peak tracked size since last Reset or Empty
	int32 PeakMaxSize;
	// First span in free list that is not empty, used to speed up search for free items
	int32 FirstNonEmptySpan;
	// Ordered free list from low to high
	TArray<FLinearAllocation, TInlineAllocator<10>> FreeSpans;
	// Unordered list of freed items since last consolidate
	TArray<FLinearAllocation, TInlineAllocator<10>> PendingFreeSpans;
	bool bGrowOnly;

#if SPAN_ALLOCATOR_STATS
	// Registry metadata; only valid while bRegisteredForStats.
	FName StatsDebugName;
	FName StatsContext;
	uint32 StatsBytesPerElement = 0;
	bool bStatsIsPrimary = true;
	bool bRegisteredForStats = false;
#endif

	UE_API int32 SearchFreeList(int32 Num, int32 SearchStartIndex = 0);
};

#undef UE_API