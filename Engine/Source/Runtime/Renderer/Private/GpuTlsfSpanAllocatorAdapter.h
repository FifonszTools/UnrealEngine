// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "GpuTlsfAllocator.h"
#include "SpanAllocator.h"		// FSpanAllocatorStats + SPAN_ALLOCATOR_STATS

// FSpanAllocator's element-offset interface backed by FGpuTlsfAllocator, so GPUScene can A/B the two via
// GPUSCENE_USE_TLSF_ALLOCATOR. 1 element = one 4-byte TLSF block (offsets stay exact); grows on demand.
// Not internally synchronized, same as FSpanAllocator.
class FGpuTlsfSpanAllocatorAdapter
{
public:
	// InInitialMaxElements sizes the pool on first use; 0 falls back to r.GPUScene.Tlsf.InitialMaxElements.
	explicit FGpuTlsfSpanAllocatorAdapter(bool bInGrowOnly = false, int32 InInitialMaxElements = 0);
	~FGpuTlsfSpanAllocatorAdapter();

	FGpuTlsfSpanAllocatorAdapter(const FGpuTlsfSpanAllocatorAdapter&) = delete;
	FGpuTlsfSpanAllocatorAdapter& operator=(const FGpuTlsfSpanAllocatorAdapter&) = delete;

	// Set the initial pool size (elements) for a default-constructed adapter. Must be called before the first Allocate.
	void SetInitialMaxElements(int32 InInitialMaxElements)
	{
		check(!bInitialized);
		InitialMaxElements = FMath::Max(0, InInitialMaxElements);
	}

	int32 Allocate(int32 Num = 1);
	void Free(int32 BaseOffset, int32 Num = 1);
	void Reset();
	void Empty();
	void Consolidate();

	int32 GetSparselyAllocatedSize() const;
	int32 GetMaxSize() const { return bGrowOnly ? PeakElements : HighWaterElements; }
	int32 GetNumFreeSpans() const;
	int32 GetNumPendingFreeSpans() const { return PendingFrees.Num(); }
	SIZE_T GetAllocatedSize() const { return OffsetToHandle.GetAllocatedSize() + PendingFrees.GetAllocatedSize(); }

#if DO_CHECK
	// Debug-only, matches FSpanAllocator::IsFree. Walks the free list, so costly — for checks only.
	bool IsFree(int32 Index) const;
#endif

	FSpanAllocatorStats GetStats() const;

#if SPAN_ALLOCATOR_STATS
	void RegisterForStats(FName InDebugName, uint32 InBytesPerElement = 0, FName InContext = NAME_None, bool bInIsPrimary = true);
	void UnregisterFromStats();
#else
	inline void RegisterForStats(FName, uint32 = 0, FName = NAME_None, bool = true) {}
	inline void UnregisterFromStats() {}
#endif

private:
	/**
	 * Open-addressing table from the element offset of a live span to its TLSF handle. Every span is added once and
	 * removed once, so the table is built for those two operations to touch a single cache line each.
	 */
	class FOffsetToHandleTable
	{
	public:
		/** Offset must not be in the table already. */
		void Add(int32 Offset, FGpuTlsfAllocation Handle);
		bool RemoveAndCopyValue(int32 Offset, FGpuTlsfAllocation& OutHandle);
		void Reset();
		SIZE_T GetAllocatedSize() const { return Slots.GetAllocatedSize(); }

	private:
		struct FSlot
		{
			// INDEX_NONE marks an empty slot; element offsets are never negative.
			int32 Offset = INDEX_NONE;
			FGpuTlsfAllocation Handle;
		};

		uint32 GetHomeIndex(int32 Offset) const;
		void Rehash(int32 NewNumSlots);

		// Always a power of two, and at most half full.
		TArray<FSlot> Slots;
		int32 NumUsed = 0;
		uint32 HashShift = 0;
	};

	// 1 element == one MinBlockSize block. MinAlignmentLog2 must be >= 2 (FGpuTlsfAllocator constraint).
	static constexpr uint32 AdapterMinAlignmentLog2 = 2;
	static constexpr uint64 BytesPerElement = 1ull << AdapterMinAlignmentLog2;

	void EnsureInitialized(int32 MinElements);
	// Grows the pool toward NeededBytes, clamped to the allocator's 4 GiB ceiling.
	// Returns false when already at the ceiling (can't grow further) so callers can
	// treat that as OOM instead of overshooting into Grow()'s assert.
	bool GrowToFit(uint64 NeededBytes);
	void ReleasePendingFrees();

	FGpuTlsfAllocator Tlsf;
	FOffsetToHandleTable OffsetToHandle;

	// As in FSpanAllocator, freed spans are reused only after Consolidate, or when an allocation would otherwise raise the high-water.
	TArray<FGpuTlsfAllocation> PendingFrees;
	uint64 PendingFreeBytes = 0;

	int32 HighWaterElements = 0;
	int32 PeakElements = 0;
	int32 InitialMaxElements = 0;
	bool bInitialized = false;
	bool bGrowOnly = false;

#if SPAN_ALLOCATOR_STATS
	FName StatsDebugName;
	FName StatsContext;
	uint32 StatsBytesPerElement = 0;
	bool bRegisteredForStats = false;
#endif
};
