// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SpanAllocator.h"
#include "CoreGlobals.h"

#if SPAN_ALLOCATOR_STATS
#include "SpanAllocatorStatsRegistration.h"
#endif

FSpanAllocator::FSpanAllocator(bool bInGrowOnly) 
	: CurrentSize(0)
	, CurrentMaxSize(0)
	, PeakMaxSize(0)
	, FirstNonEmptySpan(0)
	, bGrowOnly(bInGrowOnly)
{}


void FSpanAllocator::Reset()
{
	CurrentSize = 0;
	CurrentMaxSize = 0;
	PeakMaxSize = 0;
	FirstNonEmptySpan = 0;
	FreeSpans.Reset();
	PendingFreeSpans.Reset();
}

void FSpanAllocator::Empty()
{
	CurrentSize = 0;
	CurrentMaxSize = 0;
	PeakMaxSize = 0;
	FirstNonEmptySpan = 0;
	FreeSpans.Empty();
	PendingFreeSpans.Empty();
}

#if DO_CHECK

bool FSpanAllocator::IsFree(int32 Index) const
{
	// If outside the max size, it is considered free as the allocator can grow at will
	if (Index >= CurrentMaxSize)
	{
		return true;
	}

	for (const auto& FreeSpan : FreeSpans)
	{
		if (Index >= FreeSpan.StartOffset && Index < FreeSpan.StartOffset + FreeSpan.Num)
		{
			return true;
		}
	}

	return false;
}

#endif // DO_CHECK

void FSpanAllocator::Consolidate()
{
	// Consolidation 

	if (PendingFreeSpans.IsEmpty() && FirstNonEmptySpan == 0)
	{
		return;
	}

	// 1. Sort the Newly free list by span start, the existing free list is already sorted by construction
	PendingFreeSpans.Sort();

	// alternate free list, used during consolidation to avoid N^2 worst case, retained to avoid re-allocations.
	TArray<FLinearAllocation, TInlineAllocator<10>> FreeSpansTmp;
	FreeSpansTmp.Reset(FreeSpans.Num());

	int32 PrevEndOffset = INDEX_NONE;
	int32 PendingFreeIndex = 0;

	// 2. Joint loop and merge over both free list and newly freed and fuse all adjacent, copy into new free list (to avoid compaction)
	for (int32 Index = 0; Index < FreeSpans.Num() || PendingFreeIndex < PendingFreeSpans.Num(); )
	{
		FLinearAllocation Alloc = Index < FreeSpans.Num() ? FreeSpans[Index] : FLinearAllocation{ MAX_int32, 0 };
		// Make sure we don't run out of both somehow...
		check(PendingFreeIndex < PendingFreeSpans.Num() || Alloc.StartOffset < MAX_int32);
		// Consume the next new alloc if it is before the next old one
		if (PendingFreeIndex < PendingFreeSpans.Num() && PendingFreeSpans[PendingFreeIndex].StartOffset < Alloc.StartOffset)
		{
			Alloc = PendingFreeSpans[PendingFreeIndex++];
		}
		else
		{
			// Otherwise advance the old allocs
			++Index;
		}
		check(Alloc.StartOffset < MAX_int32);

		// Discard empty allocs
		if (Alloc.Num > 0)
		{
			// Continues the previous one, fuse
			if (PrevEndOffset == Alloc.StartOffset)
			{
				FreeSpansTmp.Last().Num += Alloc.Num;
			}
			else
			{
				FreeSpansTmp.Add(Alloc);
			}
			PrevEndOffset = FreeSpansTmp.Last().Num + FreeSpansTmp.Last().StartOffset;
		}
	}

	// Trim last span
	if (!FreeSpansTmp.IsEmpty() && FreeSpansTmp.Last().StartOffset + FreeSpansTmp.Last().Num == CurrentMaxSize)
	{
		CurrentMaxSize -= FreeSpansTmp.Last().Num;
		FreeSpansTmp.Pop(EAllowShrinking::No);
	}

	// 3. Store new free list
	FreeSpans = MoveTemp(FreeSpansTmp);
	PendingFreeSpans.Empty(PendingFreeSpans.Num());
	FirstNonEmptySpan = 0;
}

int32 FSpanAllocator::SearchFreeList(int32 Num, int32 SearchStartIndex)
{
	// Search free list for first matching
	for (int32 Index = SearchStartIndex; Index < FreeSpans.Num(); Index++)
	{
		FLinearAllocation CurrentSpan = FreeSpans[Index];

		if (CurrentSpan.Num >= Num)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

FSpanAllocatorStats FSpanAllocator::GetStats() const
{
	FSpanAllocatorStats Stats;
	Stats.AllocatedCount = CurrentSize;
	Stats.MaxSize = GetMaxSize();
	Stats.CurrentMaxSize = CurrentMaxSize;
	Stats.PeakMaxSize = PeakMaxSize;
	Stats.FreeCount = CurrentMaxSize - CurrentSize;
	Stats.NumPendingFreeSpans = PendingFreeSpans.Num();
	Stats.BookkeepingBytes = GetAllocatedSize();
	Stats.bGrowOnly = bGrowOnly;
	Stats.Utilization = CurrentMaxSize > 0 ? (float)CurrentSize / (float)CurrentMaxSize : 1.0f;

#if SPAN_ALLOCATOR_STATS
	Stats.BytesPerElement = StatsBytesPerElement;
#endif

	// Merge both free lists (sorted, fusing adjacent/overlapping spans) so each hole counts once. Doesn't mutate.
	TArray<FLinearAllocation, TInlineAllocator<32>> Holes;
	Holes.Reserve(FreeSpans.Num() + PendingFreeSpans.Num());
	for (const FLinearAllocation& Span : FreeSpans)
	{
		if (Span.Num > 0)
		{
			Holes.Add(Span);
		}
	}
	for (const FLinearAllocation& Span : PendingFreeSpans)
	{
		if (Span.Num > 0)
		{
			Holes.Add(Span);
		}
	}
	Holes.Sort();

	int32 NumHoles = 0;
	int32 LargestHole = 0;
	int32 SmallestHole = MAX_int32;
	int32 MergedStart = INDEX_NONE;
	int32 MergedEnd = INDEX_NONE;

	const auto FlushHole = [&NumHoles, &LargestHole, &SmallestHole, &MergedStart, &MergedEnd]()
	{
		if (MergedStart != INDEX_NONE)
		{
			const int32 HoleSize = MergedEnd - MergedStart;
			++NumHoles;
			LargestHole = FMath::Max(LargestHole, HoleSize);
			SmallestHole = FMath::Min(SmallestHole, HoleSize);
		}
	};

	for (const FLinearAllocation& Span : Holes)
	{
		const int32 SpanEnd = Span.StartOffset + Span.Num;
		if (MergedStart == INDEX_NONE)
		{
			MergedStart = Span.StartOffset;
			MergedEnd = SpanEnd;
		}
		else if (Span.StartOffset <= MergedEnd)
		{
			// Adjacent or overlapping — fuse into the running hole.
			MergedEnd = FMath::Max(MergedEnd, SpanEnd);
		}
		else
		{
			FlushHole();
			MergedStart = Span.StartOffset;
			MergedEnd = SpanEnd;
		}
	}
	FlushHole();

	Stats.NumFreeSpans = NumHoles;
	Stats.LargestFreeSpan = LargestHole;
	Stats.SmallestFreeSpan = NumHoles > 0 ? SmallestHole : 0;
	Stats.ExternalFragmentation = Stats.FreeCount > 0
		? 1.0f - (float)LargestHole / (float)Stats.FreeCount
		: 0.0f;

	return Stats;
}

#if SPAN_ALLOCATOR_STATS

FSpanAllocator::~FSpanAllocator()
{
	if (bRegisteredForStats)
	{
		UnregisterFromStats();
	}
}

void FSpanAllocator::RegisterForStats(FName InDebugName, uint32 InBytesPerElement, FName InContext, bool bInIsPrimary)
{
	StatsDebugName = InDebugName;
	StatsContext = InContext;
	StatsBytesPerElement = InBytesPerElement;
	bStatsIsPrimary = bInIsPrimary;
	bRegisteredForStats = true;
	UE::SpanAllocatorStats::Register(this, [this]() { return GetStats(); }, InDebugName, InBytesPerElement, InContext, bInIsPrimary);
}

void FSpanAllocator::UnregisterFromStats()
{
	UE::SpanAllocatorStats::Unregister(this);
	bRegisteredForStats = false;
	StatsDebugName = NAME_None;
}

#endif // SPAN_ALLOCATOR_STATS
