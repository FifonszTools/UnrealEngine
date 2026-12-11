// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "HAL/Platform.h"

/**
 * FGpuTlsfAllocator
 *
 * A Two-Level Segregated Fit (TLSF) allocator suitable for managing a single
 * GPU memory range where the underlying memory is not addressable by the CPU.
 *
 * Design highlights:
 *  - O(1) Allocate and Free in the common path (bitmap-indexed segregated lists).
 *  - All block metadata is stored CPU-side in a slot-based header pool, so the
 *    GPU memory itself is never touched.
 *  - Supports allocations from a single alignment unit up to multi-GB in size.
 *  - Reports defragmentation and resize plans as lists of GPU copy operations,
 *    leaving the actual transfer up to the caller (typically a render graph).
 *  - Robust validation layer (canaries, double-free / use-after-free detection,
 *    integrity walk) that compiles out in shipping builds.
 *
 * Threading: the allocator is not internally synchronized. Callers must
 * serialize access. This matches the model used by RHI and render-graph code.
 */

// Enable extra validation (canaries, walks, double-free detection).
// On by default outside Shipping/Test. Override by defining before include.
#ifndef ENABLE_GPU_TLSF_VALIDATION
	#if UE_BUILD_SHIPPING || UE_BUILD_TEST
		#define ENABLE_GPU_TLSF_VALIDATION 0
	#else
		#define ENABLE_GPU_TLSF_VALIDATION 1
	#endif
#endif


/** Opaque handle to a live allocation. Stable across defrag and pool growth. */
struct FGpuTlsfAllocation
{
	int32 BlockIndex = INDEX_NONE;

	FORCEINLINE bool IsValid() const { return BlockIndex != INDEX_NONE; }
	FORCEINLINE void Reset() { BlockIndex = INDEX_NONE; }

	FORCEINLINE bool operator==(const FGpuTlsfAllocation& Other) const { return BlockIndex == Other.BlockIndex; }
	FORCEINLINE bool operator!=(const FGpuTlsfAllocation& Other) const { return BlockIndex != Other.BlockIndex; }
};


/** A single GPU copy the caller must execute to honor a resize or defrag plan.
 *  SrcOffset/DstOffset are relative to the base address given at Initialize.
 *
 *  - Defrag (BuildDefragPlan): DstOffset < SrcOffset and ranges may overlap, so
 *    execute as a forward (ascending) copy. Relocation is in place — the handle
 *    is stable, so OldAllocation == Allocation and callers reconcile nothing.
 *  - Resize (relocate): the destination is a distinct new block (no overlap), so
 *    OldAllocation != Allocation. Any tracker holding the old handle must swap it
 *    for Allocation before CommitPendingMoves frees the source slot. */
struct FGpuTlsfCopyOp
{
	FGpuTlsfAllocation OldAllocation;	// Source handle. Defrag: same as Allocation. Resize: freed by CommitPendingMoves.
	FGpuTlsfAllocation Allocation;	// Post-move handle the caller's tracker should hold.
	uint64          SrcOffset = 0;
	uint64          DstOffset = 0;
	uint64          Size      = 0;
};


/** Runtime statistics. Cheap to query — all O(1) counters except where noted. */
struct FGpuTlsfStats
{
	uint64 TotalBytes        = 0;	// Total managed range.
	uint64 UsedBytes         = 0;	// Sum of live allocation sizes (header-rounded).
	uint64 FreeBytes         = 0;	// TotalBytes - UsedBytes.
	uint64 LargestFreeBlock  = 0;	// Updated lazily; see GetStats().
	uint32 LiveAllocations   = 0;
	uint32 FreeBlocks        = 0;
	uint32 PeakLiveAllocations = 0;
	uint64 PeakUsedBytes     = 0;
};


/** Configuration passed to FGpuTlsfAllocator::Initialize. */
struct FGpuTlsfConfig
{
	uint64 BaseAddress       = 0;	// Logical base offset of the GPU range (often 0).
	uint64 Size              = 0;	// Total size of the GPU range in bytes. Capped at
									// UINT32_MAX (~4 GiB - 1) because AddGpuTlsfCopyPass
									// uses uint32 offsets in the compute shader;
									// Initialize() asserts on violations. Shard larger
									// working sets across multiple allocators.
	uint32 MinAlignmentLog2  = 4;	// Internal granularity (16 bytes by default).
	uint32 InitialHeaderCapacity = 4096;	// Pre-reserve N block-header slots.
	const TCHAR* DebugName   = TEXT("GpuTlsf");
};


class FGpuTlsfAllocator
{
public:
	RHI_API FGpuTlsfAllocator();
	RHI_API ~FGpuTlsfAllocator();

	// Non-copyable, non-movable (the destructor suppresses implicit moves).
	FGpuTlsfAllocator(const FGpuTlsfAllocator&) = delete;
	FGpuTlsfAllocator& operator=(const FGpuTlsfAllocator&) = delete;

	/** The smallest pool Initialize accepts, in blocks of the configured granularity. */
	static constexpr uint32 MinPoolSizeInBlocks = 32;

	/** Initialize the allocator over a GPU memory range. Must be called once. */
	RHI_API void Initialize(const FGpuTlsfConfig& Config);

	/** Tear down and release CPU-side metadata. The GPU range itself is not touched. */
	RHI_API void Shutdown();

	// Extend the managed range to NewTotalSize without moving existing allocations (offsets stay valid), by
	// appending/enlarging the trailing free block. No-op if not larger. Bounded by the 4 GiB addressing limit.
	RHI_API void Grow(uint64 NewTotalSize);

	/**
	 * Allocate Size bytes, optionally with a stronger alignment than the
	 * configured granularity. Returns an invalid handle on failure.
	 *
	 * Alignment must be a power of two, or 0 to use the configured minimum.
	 */
	RHI_API FGpuTlsfAllocation Allocate(uint64 Size, uint32 Alignment = 0, const TCHAR* DebugTag = nullptr);

	/** Release an allocation. The handle is invalidated on return. */
	RHI_API void Free(FGpuTlsfAllocation& Allocation);

	/**
	 * Release several allocations. Gives the same result as calling Free on each one in order, but fetches the block
	 * headers ahead of their use, which is most of the cost of a large batch. Every handle is invalidated on return.
	 */
	RHI_API void Free(TArrayView<FGpuTlsfAllocation> Allocations);

	/**
	 * Resize an existing allocation.
	 *
	 *  - Shrink:                 always in-place, OutCopyOps left empty.
	 *  - Grow w/ trailing free:  in-place absorb, OutCopyOps left empty.
	 *  - Otherwise:              new block allocated, one FGpuTlsfCopyOp appended,
	 *                            and the original block is freed only after the
	 *                            caller schedules the copy (it is held in
	 *                            "pending" state — see CommitPendingMoves).
	 *
	 * On failure the allocation is left unchanged and the function returns false.
	 */
	RHI_API bool Resize(FGpuTlsfAllocation& Allocation, uint64 NewSize, TArray<FGpuTlsfCopyOp>& OutCopyOps);

	/**
	 * Build a defragmentation plan. Walks live allocations in offset order and
	 * proposes moves that pack them toward the low end of the range.
	 *
	 * MaxOps caps the plan size so the caller can amortize defrag across
	 * frames. The plan does not mutate the allocator state — call
	 * CommitPendingMoves once the GPU copies have completed (or are scheduled
	 * with appropriate fencing) to finalize the new layout.
	 */
	RHI_API void BuildDefragPlan(TArray<FGpuTlsfCopyOp>& OutCopyOps, int32 MaxOps = 64);

	/**
	 * Apply a plan returned by Resize / BuildDefragPlan once the GPU copies
	 * have been scheduled. This updates header offsets and frees the source
	 * blocks. The caller must guarantee that the copies will execute before
	 * any future read of the moved data is issued.
	 */
	RHI_API void CommitPendingMoves(TArrayView<const FGpuTlsfCopyOp> CompletedOps);

	/**
	 * Heuristic: returns true when the caller is likely to benefit from
	 * running a defrag pass. Cheap (O(1)).
	 */
	RHI_API bool ShouldDefragment() const;

	/** O(1) accessors against the cached header. */
	RHI_API uint64 GetOffset(FGpuTlsfAllocation Allocation) const;
	RHI_API uint64 GetSize(FGpuTlsfAllocation Allocation) const;

	/**
	 * End of the highest live allocation, in the same space as GetOffset: everything at or above it is free.
	 * Equal to the base address when nothing is allocated. O(1). The source of a pending move counts as live.
	 */
	RHI_API uint64 GetUsedEndOffset() const;

	/** Snapshot statistics. LargestFreeBlock is recomputed by walking the bitmaps (O(1)). */
	RHI_API FGpuTlsfStats GetStats() const;

	/**
	 * Walk every block (free and used) in physical-offset order.
	 * Visitor signature: void(uint64 Offset, uint64 Size, bool bUsed, const TCHAR* Tag).
	 * Intended for diagnostics and tools; not on a perf path.
	 */
	template <typename FnType>
	void Walk(FnType&& Visitor) const;

	/**
	 * Run a full integrity check: physical chain continuity, free-list / bitmap
	 * consistency, header CRC validation, double-free detection.
	 * Returns true if everything is consistent. Always available, but
	 * substantially cheaper when ENABLE_GPU_TLSF_VALIDATION is off.
	 */
	RHI_API bool CheckIntegrity() const;

private:
	// --- Constants -----------------------------------------------------------

	// 32 second-level bins per first-level bin. Matches the canonical paper.
	static constexpr uint32 SL_INDEX_COUNT_LOG2 = 5;
	static constexpr uint32 SL_INDEX_COUNT      = 1u << SL_INDEX_COUNT_LOG2;
	static_assert(MinPoolSizeInBlocks == SL_INDEX_COUNT, "The pool has to hold at least the small-block bucket.");

	// Largest supported size class is (1 << FL_INDEX_MAX). The pool is capped at
	// UINT32_MAX (4 GiB), so a raw size's top set bit is <= 31 — but MappingSearch
	// rounds an allocation request up to the next second-level sub-bin, which can
	// carry a near-4 GiB request across the 2^32 boundary to an effective bit 32.
	// FL_INDEX_MAX = 33 gives that rounded case a bin; it also keeps FL_INDEX_COUNT
	// (below) within the 32 bins the uint32 FlBitmap can track.
	static constexpr uint32 FL_INDEX_MAX        = 33;

	// FlBitmap is a single uint32, so it can only track 32 first-level bins. The
	// largest FL_INDEX_COUNT occurs at the smallest permitted MinAlignmentLog2 (2,
	// enforced in Initialize); assert that worst case still fits the bitmap.
	static_assert(FL_INDEX_MAX - (2 + SL_INDEX_COUNT_LOG2) + 1 <= 32,
		"FL_INDEX_COUNT can exceed the 32-bit FlBitmap width; widen FlBitmap or lower FL_INDEX_MAX.");

	// The lower FL_INDEX_SHIFT bits of size are covered by the linear small-block
	// bin, where FL=0. Set at Initialize() based on MinAlignmentLog2.
	uint32 FL_INDEX_SHIFT = 0;
	uint32 FL_INDEX_COUNT = 0;	// FL_INDEX_MAX - FL_INDEX_SHIFT + 1.
	uint64 SmallBlockSize  = 0;	// 1 << FL_INDEX_SHIFT.
	uint64 MinBlockSize    = 0;	// 1 << MinAlignmentLog2.
	uint32 MinAlignmentLog2 = 4;

	// Free-block flags packed in FBlockHeader::Flags.
	static constexpr uint32 BLOCK_FLAG_FREE      = 1u << 0;
	static constexpr uint32 BLOCK_FLAG_PREV_FREE = 1u << 1;
	static constexpr uint32 BLOCK_FLAG_PENDING_MOVE = 1u << 2;	// Source of an in-flight move.
	static constexpr uint32 BLOCK_FLAG_SENTINEL  = 1u << 3;	// End-of-pool guard.

#if ENABLE_GPU_TLSF_VALIDATION
	static constexpr uint32 BLOCK_MAGIC          = 0x7B10C4FEu;	// "TLSF" sentinel.
#endif

	// --- Block header (CPU-side) --------------------------------------------

	struct FBlockHeader
	{
		uint64 Offset       = 0;	// Offset within the managed GPU range.
		uint64 Size         = 0;	// Size in bytes (already aligned to MinBlockSize).

		int32  PrevPhysIdx  = INDEX_NONE;	// Physical neighbor on the lower side.
		int32  NextPhysIdx  = INDEX_NONE;	// Physical neighbor on the higher side.
		int32  PrevFreeIdx  = INDEX_NONE;	// Free-list linkage. Unused when allocated.
		int32  NextFreeIdx  = INDEX_NONE;

		uint32 Flags        = 0;

#if ENABLE_GPU_TLSF_VALIDATION
		uint32 Magic        = 0;
		uint32 Crc          = 0;	// XOR-fold of the above; recomputed on each mutation.
		uint32 AllocSerial  = 0;	// Incremented on every Allocate / Free for ABA detection.
		const TCHAR* DebugTag = nullptr;
#endif
	};

	// --- Header pool ---------------------------------------------------------
	// Slot-based pool. Slots are never moved; freed slots form an intrusive
	// free list via NextFreeIdx. We use a chunked storage so that growing the
	// pool does not invalidate pointers from any cached slot.

	static constexpr int32 HEADER_CHUNK_SIZE_LOG2 = 12;	// 4096 entries per chunk.
	static constexpr int32 HEADER_CHUNK_SIZE      = 1 << HEADER_CHUNK_SIZE_LOG2;
	static constexpr int32 HEADER_CHUNK_MASK      = HEADER_CHUNK_SIZE - 1;

	TArray<FBlockHeader*> HeaderChunks;
	int32 HeaderPoolFirstFreeIdx = INDEX_NONE;
	int32 HeaderPoolCommitted    = 0;	// Number of slots ever materialized.

	FORCEINLINE FBlockHeader& Block(int32 Idx)
	{
		checkSlow(Idx >= 0 && Idx < HeaderPoolCommitted);
		return HeaderChunks[Idx >> HEADER_CHUNK_SIZE_LOG2][Idx & HEADER_CHUNK_MASK];
	}
	FORCEINLINE const FBlockHeader& Block(int32 Idx) const
	{
		checkSlow(Idx >= 0 && Idx < HeaderPoolCommitted);
		return HeaderChunks[Idx >> HEADER_CHUNK_SIZE_LOG2][Idx & HEADER_CHUNK_MASK];
	}

	int32 AllocBlockSlot();
	void  FreeBlockSlot(int32 Idx);

	// --- Free-list grid ------------------------------------------------------
	// Blocks[fl][sl] is the head index of a doubly-linked free list, or
	// INDEX_NONE when empty. FlBitmap bit fl is set iff SlBitmap[fl] is nonzero.
	// SlBitmap[fl] bit sl is set iff Blocks[fl][sl] != INDEX_NONE.

	uint32 FlBitmap = 0;
	TArray<uint32> SlBitmap;	// FL_INDEX_COUNT entries.
	TArray<int32>  Blocks;		// FL_INDEX_COUNT * SL_INDEX_COUNT entries.

	// --- State ---------------------------------------------------------------

	uint64 BaseAddress = 0;
	uint64 TotalSize   = 0;
	int32  FirstBlockIdx = INDEX_NONE;	// Lowest-offset physical block.
	int32  LastBlockIdx  = INDEX_NONE;	// Highest-offset physical block.

	// Resize-relocate sources held alive while their copy is in flight (the
	// destination is a distinct freshly-allocated block). CommitPendingMoves
	// frees each source once the GPU copies have been scheduled.
	TArray<int32> PendingSourceBlocks;

	// Defrag moves in flight: each relocates a live block to a lower offset in
	// place (handle unchanged), applied by CommitPendingMoves. See BuildDefragPlan.
	struct FPendingCompaction
	{
		int32  BlockIdx     = INDEX_NONE;
		uint64 TargetOffset = 0;
	};
	TArray<FPendingCompaction> PendingCompactions;

	mutable FGpuTlsfStats Stats;

	const TCHAR* DebugName = TEXT("GpuTlsf");

	// --- Helpers -------------------------------------------------------------

	FORCEINLINE static uint32 ComputeFls64(uint64 Size);
	FORCEINLINE static uint32 ComputeFfs32(uint32 Word);

	void MappingInsert(uint64 Size, uint32& OutFl, uint32& OutSl) const;
	void MappingSearch(uint64 Size, uint32& OutFl, uint32& OutSl) const;
	int32 FindSuitableBlock(uint32& InOutFl, uint32& InOutSl) const;

	void  InsertFreeBlock(int32 BlockIdx);
	void  RemoveFreeBlock(int32 BlockIdx);

	// Carves an allocation off the low end of a free block that stays in its free list, which is possible when the
	// remainder maps to the same bucket. Returns an invalid handle when it does not, leaving the block untouched.
	FGpuTlsfAllocation AllocateFromFreeBlockInPlace(int32 FreeIdx, uint64 AlignedSize, const TCHAR* DebugTag);

	void PrefetchBlock(int32 Idx) const;

	int32 SplitBlock(int32 BlockIdx, uint64 SizeForFirst);
	int32 CoalesceWithPrev(int32 BlockIdx);
	int32 CoalesceWithNext(int32 BlockIdx);

	// Rebuild the physical chain and free lists from the current set of live
	// allocations after a compaction pass has rewritten their offsets, coalescing
	// all reclaimed space into the gaps between the packed allocations.
	void RebuildChainAfterCompaction();

	// Tail-trim a candidate block (if oversized), mark it allocated, update stats.
	// Shared between the aligned and unaligned Allocate paths.
	FGpuTlsfAllocation FinishAllocation_Helper(int32 BlockIdx, uint64 AlignedSize, const TCHAR* DebugTag);

	FORCEINLINE uint64 AlignUp(uint64 Value, uint64 Alignment) const
	{
		return (Value + (Alignment - 1)) & ~(Alignment - 1);
	}

	void  UpdatePeakStats();

#if ENABLE_GPU_TLSF_VALIDATION
	void  RecomputeCrc(FBlockHeader& Header) const;
	uint32 ComputeCrc(const FBlockHeader& Header) const;
	void  ValidateHeader(const FBlockHeader& Header) const;
	void  ValidateBlockIndex(int32 Idx, bool bMustBeAllocated) const;
#else
	FORCEINLINE void RecomputeCrc(FBlockHeader&) const {}
	FORCEINLINE void ValidateHeader(const FBlockHeader&) const {}
	FORCEINLINE void ValidateBlockIndex(int32, bool) const {}
#endif
};


template <typename FnType>
inline void FGpuTlsfAllocator::Walk(FnType&& Visitor) const
{
	int32 Cur = FirstBlockIdx;
	while (Cur != INDEX_NONE)
	{
		const FBlockHeader& B = Block(Cur);
		const bool bUsed = (B.Flags & BLOCK_FLAG_FREE) == 0 && (B.Flags & BLOCK_FLAG_SENTINEL) == 0;
		if ((B.Flags & BLOCK_FLAG_SENTINEL) == 0)
		{
#if ENABLE_GPU_TLSF_VALIDATION
			Visitor(B.Offset, B.Size, bUsed, B.DebugTag);
#else
			Visitor(B.Offset, B.Size, bUsed, (const TCHAR*)nullptr);
#endif
		}
		Cur = B.NextPhysIdx;
	}
}
