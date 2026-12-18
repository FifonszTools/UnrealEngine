// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "PlatformMemory.h"
#include "PlatformMutex.h"
#include "HAL/LowLevelMemTracker.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/AlignmentTemplates.h"

#include <atomic>

#ifndef UE_PLATFORM_SLOT_HEAP_RESERVATION_GB
#	define UE_PLATFORM_SLOT_HEAP_RESERVATION_GB 2
#endif

#define UE_PLATFORM_HEAP_STATS (!UE_BUILD_SHIPPING)

#if UE_PLATFORM_HEAP_STATS
#	define UE_PLATFORM_HEAP_UPDATE_STATS(x) x
#else
#	define UE_PLATFORM_HEAP_UPDATE_STATS(x)
#endif

#define UE_PLATFORM_HEAP_VALIDATION (DO_CHECK && !UE_BUILD_SHIPPING)

namespace UE::Memory
{
	// Align for platform heap sizes that cannot wrap around to a small value.
	FORCEINLINE SIZE_T AlignSizeNoWrap(SIZE_T Size, uint32 Alignment)
	{
		const SIZE_T Aligned = Align(Size, Alignment);
		return Aligned >= Size ? Aligned : Size;
	}

	// Number of Granularity sized units that cover Size, clamped to 32 bits. No heap has MAX_uint32 units, so a clamped request fails as an OOM instead of truncating to a small block.
	FORCEINLINE uint32 SizeToNumUnitsClamped(SIZE_T Size, uint32 Granularity)
	{
		return uint32(FMath::Min<uint64>(AlignSizeNoWrap(Size, Granularity) / Granularity, MAX_uint32));
	}

	// Reports a platform heap commit or decommit to LLM. Opens its own FMalloc scope, because LLM charges the delta to a platform tag the caller has open before it falls back to the tag passed in.
	// LLM can allocate under its own locks, so call it with the heap mutex released.
	FORCEINLINE void ReportPlatformHeapMemoryToLLM(int64 DeltaBytes)
	{
#if ENABLE_LOW_LEVEL_MEM_TRACKER
		if (DeltaBytes != 0)
		{
			LLM_PLATFORM_SCOPE(ELLMTag::FMalloc);
			LLM_IF_ENABLED(FLowLevelMemTracker::Get().OnLowLevelChangeInMemoryUse(ELLMTracker::Platform, DeltaBytes, ELLMTag::FMalloc));
		}
#endif
	}
}

//
// Memory stats reported by a platform heap that owns an FSlotHeap.
//
struct FPlatformHeapMemStats
{
	uint64 HeapCommitted = 0;
	uint64 HeapAllocated = 0;	// Only sub page allocations, needed to track waste
	uint64 HeapCached    = 0;	// Committed but fully-free 2MB pages
	uint64 SlotCommitted = 0;	// FSlotHeap
	uint64 SlotAllocated = 0;
	uint64 SlotCached    = 0;
	uint32 NumFreeAreas  = 0;	// Useful to track fragmentation
};

//
// FSlotHeap - a dense fixed-size slot allocator for 32/64KB blocks as they are a dominant allocation class.
// It uses 2MB pages, each with one 64 bit mask to track 32KB allocations. 64KB allocations are not allowed to cross page boundary
//
// Allocation policy: fullest partial page first. Partial committed pages are bucketed by free-slot count (1..63) in intrusive doubly-linked lists.
// Allocate scans those buckets from the fewest free slots upward and takes the first fitting page, so allocations concentrate in already-full pages and the rest drain toward a whole-page decommit.
//
class FSlotHeap
{
public:
	static constexpr uint32 LargePageSize = 2 * 1024 * 1024;
	static constexpr uint32 InvalidPage = -1;

	static constexpr uint32 MinAllocSize = 32 * 1024;
	static constexpr uint32 MaxAllocSize = 64 * 1024;

	static constexpr uint64 PlatformSlotHeapReservationSize = uint64(UE_PLATFORM_SLOT_HEAP_RESERVATION_GB) * 1024ull * 1024ull * 1024ull;

	// InReservation is PlatformSlotHeapReservationSize bytes of 2MB aligned address space that the owner already reserved, so the platform can place it.
	explicit FSlotHeap(void* InReservation);

	void InitMetadata(void* MetaChunk, uint64 MetaLen);

	// Bytes of metadata FSlotHeap needs for a reservation of PlatformSlotHeapReservationSize, so the caller can provide a properly sized block.
	static constexpr uint64 GetMetaDataSize()
	{
		const uint32 NumMetaPages = uint32(PlatformSlotHeapReservationSize / LargePageSize);

		const uint32 MaskBytes = NumMetaPages * sizeof(uint64);
		const uint32 LinkBytes = NumMetaPages * sizeof(uint32);

		uint32 TotalBytes;
		TotalBytes = Align(MaskBytes, 16);
		TotalBytes = Align(TotalBytes + MaskBytes, 16);
		TotalBytes = Align(TotalBytes + LinkBytes, 16);
		TotalBytes += LinkBytes;

		return TotalBytes;
	}

	// Size is exactly 32KB or 64KB. Fatal OOM crash when running out of memory on UE_MB4_BLOCK_SIZE allocation aligned to UE_MB4_BLOCK_SIZE at most - MB4 relies on all its blocks to be served from SlotHeap's address range.
	// Otherwise returns nullptr, so the owning heap can serve an allocation of the other size, or a 32KB one that needs 64KB alignment
	void* Alloc(uint32 Size, uint32 Alignment);
	void  Free(void* Ptr);
	uint32 GetAllocationSize(const void* Ptr) const;

	// Resize between the 32KB and 64KB classes, keeping the block in the slot heap. In place when possible.
	void* Realloc(void* Ptr, SIZE_T NewSize, uint32 Alignment);

	// Release retained free pages back to kernel.
	void Trim();

	uint64 GetCachedFreeBytes() const;

	// Committed / live-allocated / cached (committed-but-empty) bytes
	void GetMemStats(uint64& OutCommitted, uint64& OutAllocated, uint64& OutCached) const;

#if UE_PLATFORM_HEAP_VALIDATION
	// Checks slot masks, page lists and stats against each other. O(NumPages), fails a check on the first broken invariant.
	void Validate() const;
#endif

	FORCEINLINE uint64 GetBaseAddress() const
	{
		return uint64(Base);
	}

	FORCEINLINE bool Contains(const void* Ptr) const
	{
		return (const uint8*)Ptr >= Base && (const uint8*)Ptr < Base + PlatformSlotHeapReservationSize;
	}

private:
	static constexpr uint32 SlotSize = 32 * 1024;
	static constexpr uint32 SlotsPerPage = LargePageSize / SlotSize; // 64

	void AddToBucket(uint32 PageIndex, uint32 FreeCount);
	void RemoveFromBucket(uint32 PageIndex, uint32 FreeCount);

	// Adds free page to either free or decommitted singly linked list
	FORCEINLINE void PushFreePage(uint32& Head, uint32 PageIndex)
	{
		PageNext[PageIndex] = Head;
		Head = PageIndex;
	}

	FORCEINLINE uint32 PopFreePage(uint32& Head)
	{
		const uint32 PageIndex = Head;
		Head = PageNext[PageIndex];
		return PageIndex;
	}

	// Ascending-by-index sort of a PageNext-linked page list
	uint32 SortPageListByIndex(uint32 Head);
	uint32 MergeSortedPageLists(uint32 A, uint32 B);

	FPlatformMemory::FPlatformVirtualMemoryBlock MemoryBlock;
	uint8* Base = nullptr;
	uint32 NumPages = 0;

	uint64* SlotsMask = nullptr;	// per page bit mask (metadata is provided by the owning heap)
	uint64* Size64Mask = nullptr;	// a bit set here = slot is the start of 64kb allocation
	uint32* PageNext = nullptr;		// intrusive linked lists that links together all pages with the same amount of free slots in them
	uint32* PagePrev = nullptr;

	uint32 FreeSlotsNumBucketHead[SlotsPerPage];	// [1..63] head page per free-slot count; [0] unused (full pages)
	uint64 NonEmptyBucketsMask = 0;					// bit f set => FreeSlotsNumBucketHead[f] has pages (f in 1..63)

	uint32 CachedFreeHead = InvalidPage;
	uint32 DecommittedHead = InvalidPage;
	uint32 HighWatermarkCommittedPages = 0;	// page [0, HighWatermarkCommittedPages) have been committed at least once
	// Size of the CachedFree list. Written under Mutex, read lock-free by GetCachedFreeBytes: platform stats query it while holding the page cache lock, which a commit under Mutex also takes
	std::atomic<uint32> NumCachedFreePages = 0;

#if UE_PLATFORM_HEAP_VALIDATION
	// Pages Alloc popped and is committing with Mutex released. They are empty and on no list until the commit finishes.
	uint32 NumPagesBeingCommitted = 0;
#endif

#if UE_PLATFORM_HEAP_STATS
	uint32 NumCommittedPages = 0;
	uint32 NumAllocatedSlots = 0;
#endif

#if ENABLE_LOW_LEVEL_MEM_TRACKER
	// Large Pages Trim decommitted that LLM has not been told about yet. Reported on next Alloc call.
	int32 PendingLLMDeltaPages = 0;
#endif

	mutable UE::FPlatformRecursiveMutex Mutex;
};
