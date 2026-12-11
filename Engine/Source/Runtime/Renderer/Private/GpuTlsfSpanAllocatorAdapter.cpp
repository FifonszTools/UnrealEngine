// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuTlsfSpanAllocatorAdapter.h"
#include "SpanAllocatorStatsRegistration.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarGpuTlsfInitialMaxElements(
	TEXT("r.GPUScene.Tlsf.InitialMaxElements"),
	256 * 1024,
	TEXT("Initial element capacity for the TLSF-backed GPUScene allocators. Grows on demand; lower it to force/test growth."),
	ECVF_RenderThreadSafe);

uint32 FGpuTlsfSpanAllocatorAdapter::FOffsetToHandleTable::GetHomeIndex(int32 Offset) const
{
	// Fibonacci hashing: spans of similar size sit at regularly spaced offsets, which the multiply spreads over the table.
	return (uint32(Offset) * 0x9E3779B1u) >> HashShift;
}

void FGpuTlsfSpanAllocatorAdapter::FOffsetToHandleTable::Rehash(int32 NewNumSlots)
{
	TArray<FSlot> OldSlots = MoveTemp(Slots);
	Slots.SetNum(NewNumSlots);
	HashShift = 32 - FMath::FloorLog2(uint32(NewNumSlots));

	const uint32 Mask = uint32(NewNumSlots) - 1;
	for (const FSlot& OldSlot : OldSlots)
	{
		if (OldSlot.Offset != INDEX_NONE)
		{
			uint32 Index = GetHomeIndex(OldSlot.Offset);
			while (Slots[Index].Offset != INDEX_NONE)
			{
				Index = (Index + 1) & Mask;
			}
			Slots[Index] = OldSlot;
		}
	}
}

void FGpuTlsfSpanAllocatorAdapter::FOffsetToHandleTable::Add(int32 Offset, FGpuTlsfAllocation Handle)
{
	constexpr int32 MinNumSlots = 1024;
	if ((NumUsed + 1) * 2 > Slots.Num())
	{
		Rehash(FMath::Max(MinNumSlots, Slots.Num() * 2));
	}

	const uint32 Mask = uint32(Slots.Num()) - 1;
	uint32 Index = GetHomeIndex(Offset);
	while (Slots[Index].Offset != INDEX_NONE)
	{
		checkSlow(Slots[Index].Offset != Offset);
		Index = (Index + 1) & Mask;
	}
	Slots[Index].Offset = Offset;
	Slots[Index].Handle = Handle;
	++NumUsed;
}

bool FGpuTlsfSpanAllocatorAdapter::FOffsetToHandleTable::RemoveAndCopyValue(int32 Offset, FGpuTlsfAllocation& OutHandle)
{
	if (NumUsed == 0)
	{
		return false;
	}

	const uint32 Mask = uint32(Slots.Num()) - 1;
	uint32 Hole = GetHomeIndex(Offset);
	while (Slots[Hole].Offset != Offset)
	{
		if (Slots[Hole].Offset == INDEX_NONE)
		{
			return false;
		}
		Hole = (Hole + 1) & Mask;
	}
	OutHandle = Slots[Hole].Handle;
	--NumUsed;

	// Backward-shift deletion: move later entries of the probe run into the hole, so lookups never need tombstones.
	for (uint32 Index = (Hole + 1) & Mask; Slots[Index].Offset != INDEX_NONE; Index = (Index + 1) & Mask)
	{
		// An entry can move only if its home slot is not inside (Hole, Index], or a lookup would no longer reach it.
		const uint32 Home = GetHomeIndex(Slots[Index].Offset);
		const bool bHomeIsBetween = Hole <= Index ? (Hole < Home && Home <= Index) : (Hole < Home || Home <= Index);
		if (!bHomeIsBetween)
		{
			Slots[Hole] = Slots[Index];
			Hole = Index;
		}
	}
	Slots[Hole] = FSlot();
	return true;
}

void FGpuTlsfSpanAllocatorAdapter::FOffsetToHandleTable::Reset()
{
	Slots.Empty();
	NumUsed = 0;
	HashShift = 0;
}

FGpuTlsfSpanAllocatorAdapter::FGpuTlsfSpanAllocatorAdapter(bool bInGrowOnly, int32 InInitialMaxElements)
	: InitialMaxElements(FMath::Max(0, InInitialMaxElements))
	, bGrowOnly(bInGrowOnly)
{
}

FGpuTlsfSpanAllocatorAdapter::~FGpuTlsfSpanAllocatorAdapter()
{
#if SPAN_ALLOCATOR_STATS
	if (bRegisteredForStats)
	{
		UnregisterFromStats();
	}
#endif
}

void FGpuTlsfSpanAllocatorAdapter::EnsureInitialized(int32 MinElements)
{
	if (bInitialized)
	{
		return;
	}

	// Prefer the per-instance initial size when set; otherwise fall back to the shared CVar default.
	const int32 ConfiguredMax = InitialMaxElements > 0 ? InitialMaxElements : FMath::Max(1, CVarGpuTlsfInitialMaxElements.GetValueOnAnyThread());
	// One element is one block, and FGpuTlsfAllocator asserts on a pool below its minimum. A small configured size with a
	// small first allocation would otherwise ask for one.
	const uint64 InitialElements = (uint64)FMath::Max3(ConfiguredMax, MinElements, (int32)FGpuTlsfAllocator::MinPoolSizeInBlocks);

	FGpuTlsfConfig Config;
	Config.Size = InitialElements * BytesPerElement;
	Config.MinAlignmentLog2 = AdapterMinAlignmentLog2;
	Config.DebugName = TEXT("GPUScene.Tlsf");
	Tlsf.Initialize(Config);
	bInitialized = true;
}

bool FGpuTlsfSpanAllocatorAdapter::GrowToFit(uint64 NeededBytes)
{
	// FGpuTlsfAllocator caps a pool at UINT32_MAX bytes (its GPU offsets are uint32),
	// so never request past that — Grow() asserts otherwise. Align the ceiling down
	// to a whole element.
	const uint64 MaxPoolBytes = (uint64)TNumericLimits<uint32>::Max() & ~(BytesPerElement - 1);
	const uint64 Current = Tlsf.GetStats().TotalBytes;
	if (Current >= MaxPoolBytes)
	{
		return false;	// Already at the ceiling; can't grow further.
	}

	uint64 NewSize = FMath::Max(Current * 2, Current + NeededBytes);
	NewSize = (NewSize + BytesPerElement - 1) & ~(BytesPerElement - 1);
	NewSize = FMath::Min(NewSize, MaxPoolBytes);
	Tlsf.Grow(NewSize);
	return true;
}

int32 FGpuTlsfSpanAllocatorAdapter::Allocate(int32 Num)
{
	check(Num >= 0);
	if (Num == 0)
	{
		// FSpanAllocator hands out an offset for an empty span without reserving anything, and callers rely on it.
		return HighWaterElements;
	}

	EnsureInitialized(Num);

	const uint64 Bytes = (uint64)Num * BytesPerElement;
	FGpuTlsfAllocation Handle = Tlsf.Allocate(Bytes);

	// Pending frees are reused before the high-water grows, so it follows live spans rather than churn (Consolidate still trims it).
	if (!PendingFrees.IsEmpty())
	{
		const bool bRaisesHighWater = !Handle.IsValid() || (Tlsf.GetOffset(Handle) + Bytes) / BytesPerElement > (uint64)HighWaterElements;
		if (bRaisesHighWater)
		{
			if (Handle.IsValid())
			{
				Tlsf.Free(Handle);
			}

			ReleasePendingFrees();
			Handle = Tlsf.Allocate(Bytes);
		}
	}

	// Grow on demand. GrowToFit is in the loop condition (not inside a check) so the
	// growth still happens in shipping, and it returns false at the 4 GiB ceiling so a
	// genuine OOM exits the loop instead of overshooting the cap or spinning.
	while (!Handle.IsValid() && GrowToFit(Bytes))
	{
		Handle = Tlsf.Allocate(Bytes);
	}
	checkf(Handle.IsValid(),
		TEXT("FGpuTlsfSpanAllocatorAdapter: out of memory allocating %d elements; the backing pool hit ")
		TEXT("the 4 GiB FGpuTlsfAllocator cap. Shard the working set across multiple allocators."),
		Num);

	// The int32 element interface mirrors FSpanAllocator. The 4 GiB byte cap keeps the
	// byte offset < 2^32, so the element offset is < 2^30 and always fits int32; guard
	// the invariant in case that cap is ever raised.
	const uint64 ByteOffset = Tlsf.GetOffset(Handle);
	checkf((ByteOffset / BytesPerElement) <= (uint64)MAX_int32,
		TEXT("FGpuTlsfSpanAllocatorAdapter: element offset %llu overflows the int32 interface."),
		(unsigned long long)(ByteOffset / BytesPerElement));
	const int32 ElementOffset = (int32)(ByteOffset / BytesPerElement);
	OffsetToHandle.Add(ElementOffset, Handle);

	HighWaterElements = FMath::Max(HighWaterElements, ElementOffset + Num);
	PeakElements = FMath::Max(PeakElements, HighWaterElements);
	return ElementOffset;
}

void FGpuTlsfSpanAllocatorAdapter::Free(int32 BaseOffset, int32 Num)
{
	if (Num == 0)
	{
		// An empty span owns nothing, and its offset can be the start of a live span that must stay.
		return;
	}

	FGpuTlsfAllocation Handle;
	if (OffsetToHandle.RemoveAndCopyValue(BaseOffset, Handle))
	{
		// A block is always exactly the size that was asked for, so the span's size does not need the block header,
		// which is unlikely to be in the cache at this point.
		const uint64 Bytes = (uint64)Num * BytesPerElement;
		checkSlow(Tlsf.GetSize(Handle) == Bytes);
		PendingFrees.Add(Handle);
		PendingFreeBytes += Bytes;
	}
}

void FGpuTlsfSpanAllocatorAdapter::Reset()
{
	if (bInitialized)
	{
		Tlsf.Shutdown();
		bInitialized = false;
	}
	OffsetToHandle.Reset();
	PendingFrees.Reset();
	PendingFreeBytes = 0;
	HighWaterElements = 0;
	PeakElements = 0;
}

void FGpuTlsfSpanAllocatorAdapter::Empty()
{
	Reset();
}

void FGpuTlsfSpanAllocatorAdapter::Consolidate()
{
	// Mirror FSpanAllocator's tail-trim: the high-water drops to the end of the highest live allocation.
	if (!bInitialized)
	{
		HighWaterElements = 0;
		return;
	}

	ReleasePendingFrees();
	HighWaterElements = (int32)(Tlsf.GetUsedEndOffset() / BytesPerElement);
}

void FGpuTlsfSpanAllocatorAdapter::ReleasePendingFrees()
{
	Tlsf.Free(PendingFrees);
	PendingFrees.Reset();
	PendingFreeBytes = 0;
}

int32 FGpuTlsfSpanAllocatorAdapter::GetSparselyAllocatedSize() const
{
	return bInitialized ? (int32)((Tlsf.GetStats().UsedBytes - PendingFreeBytes) / BytesPerElement) : 0;
}

int32 FGpuTlsfSpanAllocatorAdapter::GetNumFreeSpans() const
{
	if (!bInitialized)
	{
		return 0;
	}

	// The free block above the highest live allocation is unused pool. FSpanAllocator trims that range away instead of
	// counting it, and callers read a count above zero as holes between live spans.
	const FGpuTlsfStats TlsfStats = Tlsf.GetStats();
	const int32 NumTrailingFreeBlocks = Tlsf.GetUsedEndOffset() < TlsfStats.TotalBytes ? 1 : 0;
	return (int32)TlsfStats.FreeBlocks - NumTrailingFreeBlocks + PendingFrees.Num();
}

#if DO_CHECK
bool FGpuTlsfSpanAllocatorAdapter::IsFree(int32 Index) const
{
	// Outside the used range is free, matching FSpanAllocator (the allocator can grow at will).
	if (!bInitialized || Index >= HighWaterElements)
	{
		return true;
	}

	const uint64 ByteOffset = (uint64)Index * BytesPerElement;
	bool bFree = false;
	Tlsf.Walk([ByteOffset, &bFree](uint64 Offset, uint64 Size, bool bUsed, const TCHAR*)
	{
		if (!bUsed && ByteOffset >= Offset && ByteOffset < Offset + Size)
		{
			bFree = true;
		}
	});
	return bFree;
}
#endif

FSpanAllocatorStats FGpuTlsfSpanAllocatorAdapter::GetStats() const
{
	FSpanAllocatorStats Stats;
	Stats.CurrentMaxSize = HighWaterElements;
	Stats.PeakMaxSize = PeakElements;
	Stats.MaxSize = GetMaxSize();
	Stats.bGrowOnly = bGrowOnly;
#if SPAN_ALLOCATOR_STATS
	Stats.BytesPerElement = StatsBytesPerElement;
#endif

	if (!bInitialized)
	{
		Stats.Utilization = 1.0f;
		return Stats;
	}

	const FGpuTlsfStats Tls = Tlsf.GetStats();
	Stats.AllocatedCount = (int32)((Tls.UsedBytes - PendingFreeBytes) / BytesPerElement);
	Stats.FreeCount = Stats.CurrentMaxSize - Stats.AllocatedCount;
	Stats.BookkeepingBytes = OffsetToHandle.GetAllocatedSize();
	Stats.Utilization = Stats.CurrentMaxSize > 0 ? (float)Stats.AllocatedCount / (float)Stats.CurrentMaxSize : 1.0f;

	// Holes within [0, HighWater); clip the trailing growable free region, mirroring FSpanAllocator's tail.
	const int32 HighWater = HighWaterElements;
	int32 NumHoles = 0;
	int32 LargestHole = 0;
	int32 SmallestHole = MAX_int32;
	Tlsf.Walk([&NumHoles, &LargestHole, &SmallestHole, HighWater](uint64 Offset, uint64 Size, bool bUsed, const TCHAR*)
	{
		if (!bUsed)
		{
			const int32 StartElement = (int32)(Offset / BytesPerElement);
			const int32 EndElement = FMath::Min((int32)((Offset + Size) / BytesPerElement), HighWater);
			if (EndElement > StartElement)
			{
				const int32 HoleSize = EndElement - StartElement;
				++NumHoles;
				LargestHole = FMath::Max(LargestHole, HoleSize);
				SmallestHole = FMath::Min(SmallestHole, HoleSize);
			}
		}
	});

	Stats.NumFreeSpans = NumHoles;
	Stats.LargestFreeSpan = LargestHole;
	Stats.SmallestFreeSpan = NumHoles > 0 ? SmallestHole : 0;
	Stats.NumPendingFreeSpans = PendingFrees.Num();
	Stats.ExternalFragmentation = Stats.FreeCount > 0 ? 1.0f - (float)LargestHole / (float)Stats.FreeCount : 0.0f;
	return Stats;
}

#if SPAN_ALLOCATOR_STATS

void FGpuTlsfSpanAllocatorAdapter::RegisterForStats(FName InDebugName, uint32 InBytesPerElement, FName InContext, bool bInIsPrimary)
{
	StatsDebugName = InDebugName;
	StatsContext = InContext;
	StatsBytesPerElement = InBytesPerElement;
	bRegisteredForStats = true;
	UE::SpanAllocatorStats::Register(this, [this]() { return GetStats(); }, InDebugName, InBytesPerElement, InContext, bInIsPrimary);
}

void FGpuTlsfSpanAllocatorAdapter::UnregisterFromStats()
{
	UE::SpanAllocatorStats::Unregister(this);
	bRegisteredForStats = false;
	StatsDebugName = NAME_None;
}

#endif // SPAN_ALLOCATOR_STATS
