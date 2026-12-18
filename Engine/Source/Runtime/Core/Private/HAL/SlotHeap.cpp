// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/SlotHeap.h"
#include "HAL/MallocBinned4.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Async/UniqueLock.h"
#include "CoreGlobals.h"
#include "Logging/LogMacros.h"
#include "HAL/LowLevelMemTracker.h"

FSlotHeap::FSlotHeap(void* InReservation)
{
	const uint32 VMPages = uint32(PlatformSlotHeapReservationSize / FPlatformMemory::FPlatformVirtualMemoryBlock::GetVirtualSizeAlignment());
	MemoryBlock = FPlatformMemory::FPlatformVirtualMemoryBlock(InReservation, VMPages);
	Base = (uint8*)MemoryBlock.GetVirtualPointer();
	if (!Base)
	{
		UE_LOGF(LogMemory, Fatal, "Failed to reserve %d GB of virtual memory for platform slot heap allocator", UE_PLATFORM_SLOT_HEAP_RESERVATION_GB);
		return;
	}
	if (!IsAligned(Base, LargePageSize))
	{
		UE_LOGF(LogMemory, Fatal, "Slot heap reservation must be 2MB aligned");
	}

	NumPages = uint32(PlatformSlotHeapReservationSize / LargePageSize);
}

void FSlotHeap::InitMetadata(void* MetaChunk, uint64 MetaLen)
{
	check(MetaLen >= GetMetaDataSize());

	uint8* Meta = (uint8*)MetaChunk;

	const uint32 MaskBytes = NumPages * sizeof(uint64);
	const uint32 LinkBytes = NumPages * sizeof(uint32);

	SlotsMask  = (uint64*)(Meta);
	uint32 Offset = Align(MaskBytes, 16);
	Size64Mask = (uint64*)(Meta + Offset);

	Offset = Align(Offset + MaskBytes, 16);
	PageNext   = (uint32*)(Meta + Offset);

	Offset = Align(Offset + LinkBytes, 16);
	PagePrev   = (uint32*)(Meta + Offset);

	FMemory::Memzero(SlotsMask, MaskBytes * 2);
	FMemory::Memset(PageNext, 0xff, LinkBytes * 2);

	FMemory::Memset(FreeSlotsNumBucketHead, 0xff);
	NonEmptyBucketsMask = 0;
}

void FSlotHeap::AddToBucket(uint32 PageIndex, uint32 FreeCount)
{
	PagePrev[PageIndex] = InvalidPage;
	PageNext[PageIndex] = FreeSlotsNumBucketHead[FreeCount];
	if (FreeSlotsNumBucketHead[FreeCount] != InvalidPage)
	{
		PagePrev[FreeSlotsNumBucketHead[FreeCount]] = PageIndex;
	}
	FreeSlotsNumBucketHead[FreeCount] = PageIndex;
	NonEmptyBucketsMask |= (1ull << FreeCount);
}

void FSlotHeap::RemoveFromBucket(uint32 PageIndex, uint32 FreeCount)
{
	const uint32 Prev = PagePrev[PageIndex];
	const uint32 Next = PageNext[PageIndex];
	if (Prev != InvalidPage)
	{
		PageNext[Prev] = Next;
	}
	else
	{
		FreeSlotsNumBucketHead[FreeCount] = Next;
	}
	if (Next != InvalidPage)
	{
		PagePrev[Next] = Prev;
	}
	if (FreeSlotsNumBucketHead[FreeCount] == InvalidPage)
	{
		NonEmptyBucketsMask &= ~(1ull << FreeCount);
	}
}

void* FSlotHeap::Alloc(uint32 Size, uint32 Alignment)
{
	// Slots are aligned to 64KB at most, a stricter request would silently get a misaligned block
	checkf(Alignment <= MaxAllocSize, TEXT("FSlotHeap cannot align an allocation to %u bytes, the maximum is %u"), Alignment, MaxAllocSize);
	checkSlow(Size == MinAllocSize || Size == MaxAllocSize);

	const uint32 NumSlots = (Size == SlotSize) ? 1 : 2;

	uint32 Page = InvalidPage;
	uint32 SlotIndex = 0;

	UE::TDynamicUniqueLock Lock(Mutex);
	//TODO: evaluate lock free approach

	// Start by walking a list of fullest pages and find one that can accommodate our allocation. FreeSlotsNumBucketHead[i] is the list of committed partial pages with exactly i free slots (i in 1..63)
	// Allocating from the fullest pages allows us to drain the rest towards fully free
	for (uint32 i = NumSlots; i < SlotsPerPage; ++i)
	{
		if ((NonEmptyBucketsMask & (1ull << i)) == 0)
		{
			continue;
		}
		// walk this bucket (all pages in it are equally full) and take the first page that has a fitting slot
		for (uint32 p = FreeSlotsNumBucketHead[i]; p != InvalidPage; p = PageNext[p])
		{
			uint64 FreeMask = ~SlotsMask[p];
			// to find a slot with two consecutive free bits for a 64kb allocation we right shift mask by 1 and bitwise and it with original mask - 010101 pattern will produce zeros, two consecutive ones will produce 1
			FreeMask &= (NumSlots == 1) ? FreeMask : (FreeMask >> 1);
			if (Alignment > SlotSize)
			{
				FreeMask &= 0x5555555555555555ULL;
			}

			if (FreeMask != 0)
			{
				Page = p;
				SlotIndex = uint32(FPlatformMath::CountTrailingZeros64(FreeMask));
				RemoveFromBucket(Page, i);	// page is in bucket i => it has exactly i free slots
				const uint32 FreeSlotsAfter = i - NumSlots;
				if (FreeSlotsAfter > 0)
				{
					AddToBucket(Page, FreeSlotsAfter);
				}
				goto found;
			}
		}
	}

	if (NumCachedFreePages.load(std::memory_order_relaxed))
	{
		Page = PopFreePage(CachedFreeHead);
		NumCachedFreePages.fetch_sub(1, std::memory_order_relaxed);
	}
	else if (DecommittedHead != InvalidPage || HighWatermarkCommittedPages < NumPages)
	{
		Page = (DecommittedHead != InvalidPage) ? PopFreePage(DecommittedHead) : HighWatermarkCommittedPages++;

		// A commit can fail and trim this heap, so it needs to run without a mutex. Downside is that multiple threads can commit a page here.
#if UE_PLATFORM_HEAP_VALIDATION
		// This page is on no list yet, so no other thread can reach it while the mutex is released.
		++NumPagesBeingCommitted;
#endif
		Lock.Unlock();
		MemoryBlock.CommitByPtr(Base + uint64(Page) * LargePageSize, LargePageSize);
		Lock.Lock();
		LLM(++PendingLLMDeltaPages);

#if UE_PLATFORM_HEAP_VALIDATION
		--NumPagesBeingCommitted;
#endif

		UE_PLATFORM_HEAP_UPDATE_STATS(++NumCommittedPages);
	}
	else
	{
		static_assert(UE_MB4_BLOCK_SIZE == MinAllocSize || UE_MB4_BLOCK_SIZE == MaxAllocSize, "FSlotHeap must be able to serve MB4 blocks");
		if (Size == UE_MB4_BLOCK_SIZE && Alignment <= UE_MB4_BLOCK_SIZE)
		{
			// OOM crash on allocation of MB4 block size only as MB4 relies on it's blocks to be allocated from this contiguous heap reservation
			FPlatformMemory::OnOutOfMemory(Size, Alignment);
		}
		else
		{
			// ... allocation of the other size can be handled by the owning allocator, and so can a 32kb one that needs 64kb alignment: MB4 never asks for it, and odd slots can still be free here
			return nullptr;
		}
	}

	AddToBucket(Page, 64 - NumSlots);

found:
	const uint64 AllocMask = ((1ull << NumSlots) - 1) << SlotIndex;
	check((SlotsMask[Page] & AllocMask) == 0);	// allocation is not free!

	SlotsMask[Page] |= AllocMask;
	if (NumSlots == 2)
	{
		// Set a flag that this allocation is a 64kb allocation
		Size64Mask[Page] |= (1ull << SlotIndex);
	}

	UE_PLATFORM_HEAP_UPDATE_STATS(NumAllocatedSlots += NumSlots);

	// Report this commit together with what Trim decommitted since the last report.
	// LLM can allocate under its own locks, and an LLM allocation that fails to commit trims this heap, which takes this mutex, so report with lock released
	LLM(const int32 LLMDelta = PendingLLMDeltaPages);
	LLM(PendingLLMDeltaPages = 0);
	Lock.Unlock();
	LLM(UE::Memory::ReportPlatformHeapMemoryToLLM((int64)LLMDelta * LargePageSize));

	void* Result = Base + (uint64(Page) * LargePageSize) + (uint64(SlotIndex) * SlotSize);
	FPlatformMemory::TrackPlatformHeapAlloc(Result, SIZE_T(NumSlots) * SlotSize);
	return Result;
}

void FSlotHeap::Free(void* Ptr)
{
	const uint64 Offset = uint64((const uint8*)Ptr - Base);
	const uint32 Page = uint32(Offset / LargePageSize);
	const uint32 SlotIndex = uint32((Offset & (LargePageSize - 1)) / SlotSize);

	check(IsAligned(Offset, SlotSize));

	FPlatformMemory::TrackPlatformHeapFree(Ptr);

	UE::TUniqueLock Lock(Mutex);

	// A double free would bucket the page under a wrong free count, or push an already cached page onto the cached list a second time
	checkf(SlotsMask[Page] & (1ull << SlotIndex), TEXT("FSlotHeap: freeing %p, which is not allocated"), Ptr);
	checkf(SlotIndex == 0 || !(Size64Mask[Page] & (1ull << (SlotIndex - 1))), TEXT("FSlotHeap: freeing %p, which is the second half of a 64KB block"), Ptr);

	const uint32 FreeBefore = SlotsPerPage - FPlatformMath::CountBits64(SlotsMask[Page]);

	uint32 NumSlots = 1;
	SlotsMask[Page] &= ~(1ull << SlotIndex);
	if (Size64Mask[Page] & (1ull << SlotIndex))
	{
		NumSlots = 2;
		SlotsMask[Page]  &= ~(2ull << SlotIndex);
		Size64Mask[Page] &= ~(1ull << SlotIndex);
	}

	UE_PLATFORM_HEAP_UPDATE_STATS(NumAllocatedSlots -= NumSlots);

	// Update linked lists
	if (FreeBefore > 0)
	{
		RemoveFromBucket(Page, FreeBefore);
	}
	if (SlotsMask[Page] == 0)
	{
		PushFreePage(CachedFreeHead, Page);
		NumCachedFreePages.fetch_add(1, std::memory_order_relaxed);
	}
	else
	{
		AddToBucket(Page, FreeBefore + NumSlots);
	}
}

uint32 FSlotHeap::GetAllocationSize(const void* Ptr) const
{
	const uint64 Offset = uint64((const uint8*)Ptr - Base);
	const uint32 Page = uint32(Offset / LargePageSize);
	const uint32 SlotIndex = uint32((Offset & (LargePageSize - 1)) / SlotSize);

	UE::TUniqueLock Lock(Mutex);
	return (Size64Mask[Page] & (1ull << SlotIndex)) ? (2 * SlotSize) : SlotSize;
}

void* FSlotHeap::Realloc(void* Ptr, SIZE_T NewSize, uint32 Alignment)
{
	// Only the 32KB<->64KB classes at up to 64KB alignment live in this heap. Null tells the owner to relocate the block.
	if (NewSize > SIZE_T(2) * SlotSize || Alignment > MaxAllocSize)
	{
		return nullptr;
	}
	const uint32 NewNumSlots = (NewSize <= SlotSize) ? 1u : 2u;

	const uint64 Offset    = uint64((const uint8*)Ptr - Base);
	const uint32 Page      = uint32(Offset / LargePageSize);
	const uint32 SlotIndex = uint32((Offset & (LargePageSize - 1)) / SlotSize);
	// Base is 2MB aligned, so the offset alignment is the pointer alignment. A misaligned block can only be fixed by relocating it.
	const bool   bAligned  = (Offset & (uint64(Alignment) - 1)) == 0;

	uint32 CurNumSlots;
	bool bResizedInPlace = false;
	{
		UE::TUniqueLock Lock(Mutex);

		CurNumSlots = (Size64Mask[Page] & (1ull << SlotIndex)) ? 2u : 1u;

		if (bAligned)
		{
			// Same slot class (e.g. 32KB->20KB, or 64KB->40KB): the block already covers the request, nothing to do.
			if (NewNumSlots == CurNumSlots)
			{
				return Ptr;
			}

			const uint32 FreeBefore = SlotsPerPage - FPlatformMath::CountBits64(SlotsMask[Page]);

			if (CurNumSlots == 2)
			{
				// Shrink 64KB -> 32KB: release the tail slot;
				SlotsMask[Page]  &= ~(1ull << (SlotIndex + 1));
				Size64Mask[Page] &= ~(1ull << SlotIndex);

				if (FreeBefore > 0)
				{
					RemoveFromBucket(Page, FreeBefore);
				}
				AddToBucket(Page, FreeBefore + 1);

				UE_PLATFORM_HEAP_UPDATE_STATS(--NumAllocatedSlots);

				bResizedInPlace = true;
			}
			// Grow 32KB -> 64KB in place: the tail slot must exist in this page (a 64KB pair never crosses a page boundary) and be free.
			else if ((SlotIndex + 1 < SlotsPerPage) && ((SlotsMask[Page] & (1ull << (SlotIndex + 1))) == 0))
			{
				SlotsMask[Page]  |= (1ull << (SlotIndex + 1));
				Size64Mask[Page] |= (1ull << SlotIndex);

				// The page had the free tail slot, so it was a partial page in bucket FreeBefore; re-bucket with one fewer free slot (or leave it unbucketed if it is now full).
				RemoveFromBucket(Page, FreeBefore);
				if (FreeBefore - 1 > 0)
				{
					AddToBucket(Page, FreeBefore - 1);
				}

				UE_PLATFORM_HEAP_UPDATE_STATS(++NumAllocatedSlots);

				bResizedInPlace = true;
			}
		}
	}

	if (bResizedInPlace)
	{
		// A platform profiler tracks a block by address and size, so it sees a resize in place as a free and an allocation
		FPlatformMemory::TrackPlatformHeapFree(Ptr);
		FPlatformMemory::TrackPlatformHeapAlloc(Ptr, SIZE_T(NewNumSlots) * SlotSize);
		return Ptr;
	}

	// Misaligned for the new request, or no room to grow in place
	void* NewPtr = Alloc(NewNumSlots * SlotSize, Alignment);
	if (!NewPtr)
	{
		return nullptr;
	}
	FMemory::Memcpy(NewPtr, Ptr, FMath::Min<SIZE_T>(NewSize, SIZE_T(CurNumSlots) * SlotSize));
	Free(Ptr);
	return NewPtr;
}

uint64 FSlotHeap::GetCachedFreeBytes() const
{
	return uint64(NumCachedFreePages.load(std::memory_order_relaxed)) * LargePageSize;
}

void FSlotHeap::GetMemStats(uint64& OutCommitted, uint64& OutAllocated, uint64& OutCached) const
{
#if UE_PLATFORM_HEAP_STATS
	UE::TUniqueLock Lock(Mutex);

	OutAllocated = uint64(NumAllocatedSlots) * SlotSize;
	OutCommitted = uint64(NumCommittedPages) * LargePageSize;
	OutCached    = uint64(NumCachedFreePages.load(std::memory_order_relaxed)) * LargePageSize;
#endif
}

#if UE_PLATFORM_HEAP_VALIDATION
void FSlotHeap::Validate() const
{
	UE::TUniqueLock Lock(Mutex);

	// One bit per page, set when the page is found on a list. Catches a page linked twice and stops a corrupted list from cycling forever.
	static constexpr uint32 MaxNumPages = uint32(PlatformSlotHeapReservationSize / LargePageSize);
	uint64 PageOnList[(MaxNumPages + 63) / 64] = {};

	auto MarkOnList = [this, &PageOnList](uint32 Page)
	{
		checkf(Page < HighWatermarkCommittedPages, TEXT("FSlotHeap: listed page %u is past the high watermark %u"), Page, HighWatermarkCommittedPages);
		uint64& Word = PageOnList[Page / 64];
		const uint64 Bit = 1ull << (Page % 64);
		checkf((Word & Bit) == 0, TEXT("FSlotHeap: page %u is linked more than once"), Page);
		Word |= Bit;
	};

	checkf(HighWatermarkCommittedPages <= NumPages, TEXT("FSlotHeap: high watermark %u exceeds %u pages"), HighWatermarkCommittedPages, NumPages);
	checkf(FreeSlotsNumBucketHead[0] == InvalidPage && (NonEmptyBucketsMask & 1) == 0, TEXT("FSlotHeap: full pages must not be bucketed"));

	for (uint32 FreeCount = 1; FreeCount < SlotsPerPage; ++FreeCount)
	{
		const uint32 Head = FreeSlotsNumBucketHead[FreeCount];
		checkf(((NonEmptyBucketsMask >> FreeCount) & 1) == (Head != InvalidPage), TEXT("FSlotHeap: NonEmptyBucketsMask disagrees with bucket %u"), FreeCount);

		uint32 Prev = InvalidPage;
		for (uint32 Page = Head; Page != InvalidPage; Page = PageNext[Page])
		{
			MarkOnList(Page);
			checkf(PagePrev[Page] == Prev, TEXT("FSlotHeap: page %u in bucket %u has a broken Prev link"), Page, FreeCount);
			const uint32 NumFree = SlotsPerPage - FPlatformMath::CountBits64(SlotsMask[Page]);
			checkf(NumFree == FreeCount, TEXT("FSlotHeap: page %u has %u free slots but is in bucket %u"), Page, NumFree, FreeCount);
			Prev = Page;
		}
	}

	uint32 NumCached = 0;
	for (uint32 Page = CachedFreeHead; Page != InvalidPage; Page = PageNext[Page])
	{
		MarkOnList(Page);
		checkf(SlotsMask[Page] == 0, TEXT("FSlotHeap: cached free page %u has allocated slots"), Page);
		++NumCached;
	}
	checkf(NumCached == NumCachedFreePages.load(std::memory_order_relaxed), TEXT("FSlotHeap: cached list holds %u pages, NumCachedFreePages is %u"), NumCached, NumCachedFreePages.load(std::memory_order_relaxed));

	uint32 NumDecommitted = 0;
	for (uint32 Page = DecommittedHead; Page != InvalidPage; Page = PageNext[Page])
	{
		MarkOnList(Page);
		checkf(SlotsMask[Page] == 0, TEXT("FSlotHeap: decommitted page %u has allocated slots"), Page);
		++NumDecommitted;
	}

	uint32 NumAllocated = 0;
	uint32 NumUnlistedEmpty = 0;
	for (uint32 Page = 0; Page < NumPages; ++Page)
	{
		const uint64 Used     = SlotsMask[Page];
		const uint64 Starts64 = Size64Mask[Page];
		const uint64 Tails64  = Starts64 << 1;

		// A 64KB block owns its start slot and the next one in the same page, and never shares a slot with another block
		checkf((Starts64 >> (SlotsPerPage - 1)) == 0, TEXT("FSlotHeap: 64KB block crosses the end of page %u"), Page);
		checkf(((Starts64 | Tails64) & ~Used) == 0, TEXT("FSlotHeap: 64KB block in page %u covers a free slot"), Page);
		checkf((Starts64 & Tails64) == 0, TEXT("FSlotHeap: 64KB blocks overlap in page %u"), Page);

		if (Page >= HighWatermarkCommittedPages)
		{
			checkf(Used == 0, TEXT("FSlotHeap: page %u was never committed but has allocated slots"), Page);
			continue;
		}

		// Lists checked the kind of each listed page. Here every page must be on exactly one list, except full pages, which are on none, and empty pages that Alloc is committing with the mutex released.
		const bool bOnList = ((PageOnList[Page / 64] >> (Page % 64)) & 1) != 0;
		if (!bOnList && Used == 0)
		{
			++NumUnlistedEmpty;
		}
		else
		{
			checkf(bOnList != (Used == ~0ull), TEXT("FSlotHeap: page %u (mask 0x%" UINT64_X_FMT ") is %s"), Page, Used, bOnList ? TEXT("full but listed") : TEXT("not on any list"));
		}

		NumAllocated += FPlatformMath::CountBits64(Used);
	}

	checkf(NumUnlistedEmpty == NumPagesBeingCommitted, TEXT("FSlotHeap: %u empty pages are on no list, %u commits are in progress"), NumUnlistedEmpty, NumPagesBeingCommitted);

#if UE_PLATFORM_HEAP_STATS
	checkf(NumAllocatedSlots == NumAllocated, TEXT("FSlotHeap: NumAllocatedSlots is %u, masks hold %u"), NumAllocatedSlots, NumAllocated);
	const uint32 ExpectedCommitted = HighWatermarkCommittedPages - NumDecommitted - NumPagesBeingCommitted;
	checkf(NumCommittedPages == ExpectedCommitted, TEXT("FSlotHeap: NumCommittedPages is %u, expected %u"), NumCommittedPages, ExpectedCommitted);
#endif
}
#endif

// Merge two PageNext-linked lists that are each already ascending by page index.
uint32 FSlotHeap::MergeSortedPageLists(uint32 A, uint32 B)
{
	uint32  Dummy = InvalidPage;
	uint32* Tail  = &Dummy;
	while (A != InvalidPage && B != InvalidPage)
	{
		if (uint32(A) <= uint32(B))
		{
			*Tail = A;
			A = PageNext[A];
		}
		else
		{
			*Tail = B;
			B = PageNext[B];
		}
		Tail = &PageNext[*Tail];
	}
	*Tail = (A != InvalidPage) ? A : B;
	return Dummy;
}

// Merge sort a PageNext-linked page list ascending by index. Recursion depth is O(log NumPages).
uint32 FSlotHeap::SortPageListByIndex(uint32 Head)
{
	if (Head == InvalidPage || PageNext[Head] == InvalidPage)
	{
		return Head;
	}

	// Split into halves with a slow/fast walk.
	uint32 Slow = Head;
	uint32 Fast = PageNext[Head];
	while (Fast != InvalidPage && PageNext[Fast] != InvalidPage)
	{
		Slow = PageNext[Slow];
		Fast = PageNext[PageNext[Fast]];
	}
	const uint32 Mid = PageNext[Slow];
	PageNext[Slow] = InvalidPage;

	return MergeSortedPageLists(SortPageListByIndex(Head), SortPageListByIndex(Mid));
}

void FSlotHeap::Trim()
{
	UE::TUniqueLock Lock(Mutex);

	// Sort empty pages by index so physically-adjacent pages are released together. Trim runs rarely, so the sort cost is irrelevant.
	uint32 Head = SortPageListByIndex(CachedFreeHead);
	CachedFreeHead = InvalidPage;

	// Decommit consecutive free pages in one DecommitByPtr
	while (Head != InvalidPage)
	{
		const uint32 Start = uint32(Head);
		uint32 End = Start;
		uint32 Next = PageNext[Head];
		while (Next != InvalidPage && Next == End + 1)
		{
			End = Next;
			Next = PageNext[Next];
		}

		const uint32 Len = End - Start + 1;
		const SSIZE_T Size = SIZE_T(Len) * LargePageSize;
		MemoryBlock.DecommitByPtr(Base + (uint64(Start) * LargePageSize), Size);
		// Platform stats read this lock-free. Dropping the pages before their decommit would report them as used, and a commit on another thread could record that in the physical peak
		NumCachedFreePages.fetch_sub(Len, std::memory_order_relaxed);
		// No LLM call here, the next Alloc reports it
		LLM(PendingLLMDeltaPages -= Len);
		UE_PLATFORM_HEAP_UPDATE_STATS(NumCommittedPages -= Len);

		// Move every decommitted page into the list for a faster recommit in the future
		for (uint32 Page = Start; Page <= End; ++Page)
		{
			PushFreePage(DecommittedHead, Page);
		}

		Head = Next;
	}
}
