// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuTlsfAllocator.h"

#include "HAL/UnrealMemory.h"
#include "HAL/PlatformMath.h"
#include "HAL/PlatformMisc.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"

DEFINE_LOG_CATEGORY_STATIC(LogGpuTlsf, Log, All);


// =============================================================================
// Construction / Initialization
// =============================================================================

FGpuTlsfAllocator::FGpuTlsfAllocator() = default;

FGpuTlsfAllocator::~FGpuTlsfAllocator()
{
	Shutdown();
}

void FGpuTlsfAllocator::Initialize(const FGpuTlsfConfig& Config)
{
	checkf(HeaderChunks.Num() == 0, TEXT("FGpuTlsfAllocator already initialized."));
	checkf(Config.Size > 0, TEXT("FGpuTlsfAllocator requires a non-zero size."));
	checkf(Config.MinAlignmentLog2 >= 2 && Config.MinAlignmentLog2 <= 12,
		TEXT("FGpuTlsfAllocator: MinAlignmentLog2 must be in [2,12]."));

	BaseAddress      = Config.BaseAddress;
	TotalSize        = Config.Size;
	MinAlignmentLog2 = Config.MinAlignmentLog2;
	MinBlockSize     = 1ull << MinAlignmentLog2;
	FL_INDEX_SHIFT   = MinAlignmentLog2 + SL_INDEX_COUNT_LOG2;
	FL_INDEX_COUNT   = FL_INDEX_MAX - FL_INDEX_SHIFT + 1;
	SmallBlockSize   = 1ull << FL_INDEX_SHIFT;
	DebugName        = Config.DebugName ? Config.DebugName : TEXT("GpuTlsf");

	// Round size down to MinBlockSize so the initial free block respects alignment.
	const uint64 AlignedSize = TotalSize & ~(MinBlockSize - 1);
	checkf(AlignedSize >= SmallBlockSize,
		TEXT("FGpuTlsfAllocator: pool size %llu is smaller than the small-block bucket size %llu."),
		(unsigned long long)AlignedSize, (unsigned long long)SmallBlockSize);
	checkf(AlignedSize < (1ull << FL_INDEX_MAX),
		TEXT("FGpuTlsfAllocator: pool size %llu exceeds the addressable range (2^%u = %llu). Raise FL_INDEX_MAX."),
		(unsigned long long)AlignedSize, FL_INDEX_MAX, (unsigned long long)(1ull << FL_INDEX_MAX));
	// AddGpuTlsfCopyPass uses RWByteAddressBuffer with HLSL `uint` (32-bit) offsets,
	// and FGpuTlsfCopySubOp stores offsets/sizes as uint32. The end of the last byte
	// must therefore fit in uint32, so the practical pool cap is UINT32_MAX bytes
	// (one byte shy of 4 GiB). Shard larger working sets into multiple < 4 GiB pools
	// with one allocator each.
	checkf(AlignedSize <= (uint64)TNumericLimits<uint32>::Max(),
		TEXT("FGpuTlsfAllocator: pool size %llu exceeds the 4 GiB compute-shader addressing limit. ")
		TEXT("Configure FGpuTlsfConfig::Size to <= UINT32_MAX (4 GiB - 1), or shard the working set ")
		TEXT("across multiple allocators."),
		(unsigned long long)AlignedSize);

	SlBitmap.Init(0, FL_INDEX_COUNT);
	Blocks.Init(INDEX_NONE, FL_INDEX_COUNT * SL_INDEX_COUNT);
	FlBitmap = 0;

	// Pre-reserve header storage so steady-state allocation never grows the pool.
	const int32 ChunksToReserve = FMath::Max<int32>(1, static_cast<int32>((Config.InitialHeaderCapacity + HEADER_CHUNK_SIZE - 1) / HEADER_CHUNK_SIZE));
	HeaderChunks.Reserve(ChunksToReserve);

	Stats = {};
	Stats.TotalBytes = AlignedSize;
	Stats.FreeBytes  = AlignedSize;

	// Seed the pool with a single free block spanning the entire range.
	const int32 RootIdx = AllocBlockSlot();
	FBlockHeader& Root = Block(RootIdx);
	Root.Offset      = BaseAddress;
	Root.Size        = AlignedSize;
	Root.PrevPhysIdx = INDEX_NONE;
	Root.NextPhysIdx = INDEX_NONE;
	Root.Flags       = BLOCK_FLAG_FREE;
#if ENABLE_GPU_TLSF_VALIDATION
	Root.Magic       = BLOCK_MAGIC;
	Root.AllocSerial = 0;
	Root.DebugTag    = nullptr;
#endif
	RecomputeCrc(Root);

	FirstBlockIdx = RootIdx;
	LastBlockIdx = RootIdx;
	InsertFreeBlock(RootIdx);

	UE_LOGF(LogGpuTlsf, Log,
		"FGpuTlsfAllocator '%ls' initialized: %.2f MiB, granularity=%u, FL=%u, SL=%u",
		DebugName,
		(double)AlignedSize / (1024.0 * 1024.0),
		(uint32)MinBlockSize, FL_INDEX_COUNT, SL_INDEX_COUNT);
}

void FGpuTlsfAllocator::Grow(uint64 NewTotalSize)
{
	checkf(HeaderChunks.Num() != 0, TEXT("FGpuTlsfAllocator::Grow called before Initialize."));

	// Round down to the block granularity, matching how Initialize treats the pool size.
	const uint64 AlignedNewSize = NewTotalSize & ~(MinBlockSize - 1);
	if (AlignedNewSize <= Stats.TotalBytes)
	{
		return;
	}
	checkf(AlignedNewSize < (1ull << FL_INDEX_MAX),
		TEXT("FGpuTlsfAllocator '%s': Grow size %llu exceeds the addressable range (2^%u)."),
		DebugName, (unsigned long long)AlignedNewSize, FL_INDEX_MAX);
	checkf(AlignedNewSize <= (uint64)TNumericLimits<uint32>::Max(),
		TEXT("FGpuTlsfAllocator '%s': Grow size %llu exceeds the 4 GiB compute-shader addressing limit."),
		DebugName, (unsigned long long)AlignedNewSize);

	const uint64 Delta = AlignedNewSize - Stats.TotalBytes;

	// The new space is appended after the highest-offset (last) physical block.
	const int32 LastIdx = LastBlockIdx;
	checkf(LastIdx != INDEX_NONE, TEXT("FGpuTlsfAllocator '%s': Grow found no physical blocks."), DebugName);

	if ((Block(LastIdx).Flags & BLOCK_FLAG_FREE) != 0 && (Block(LastIdx).Flags & BLOCK_FLAG_PENDING_MOVE) == 0)
	{
		// Trailing block is already free — just enlarge it and re-bucket. Offset is unchanged.
		RemoveFreeBlock(LastIdx);
		Block(LastIdx).Size += Delta;
		RecomputeCrc(Block(LastIdx));
		InsertFreeBlock(LastIdx);
	}
	else
	{
		// Trailing block is in use (or pending) — append a fresh free block after it.
		const int32 NewIdx = AllocBlockSlot();
		FBlockHeader& NewBlk = Block(NewIdx);
		NewBlk.Offset      = Block(LastIdx).Offset + Block(LastIdx).Size;
		NewBlk.Size        = Delta;
		NewBlk.PrevPhysIdx = LastIdx;
		NewBlk.NextPhysIdx = INDEX_NONE;
		NewBlk.Flags       = BLOCK_FLAG_FREE;
#if ENABLE_GPU_TLSF_VALIDATION
		NewBlk.Magic       = BLOCK_MAGIC;
		NewBlk.AllocSerial = 0;
		NewBlk.DebugTag    = nullptr;
#endif
		RecomputeCrc(NewBlk);

		Block(LastIdx).NextPhysIdx = NewIdx;
		RecomputeCrc(Block(LastIdx));
		LastBlockIdx = NewIdx;

		InsertFreeBlock(NewIdx);
	}

	Stats.TotalBytes += Delta;
	Stats.FreeBytes  += Delta;
	TotalSize = AlignedNewSize;

	UE_LOGF(LogGpuTlsf, Log, "FGpuTlsfAllocator '%ls' grew to %.2f MiB (+%.2f MiB).",
		DebugName, (double)AlignedNewSize / (1024.0 * 1024.0), (double)Delta / (1024.0 * 1024.0));
}

void FGpuTlsfAllocator::Shutdown()
{
	for (FBlockHeader* Chunk : HeaderChunks)
	{
		FMemory::Free(Chunk);
	}
	HeaderChunks.Reset();
	SlBitmap.Reset();
	Blocks.Reset();

	FlBitmap = 0;
	FirstBlockIdx = INDEX_NONE;
	LastBlockIdx = INDEX_NONE;
	HeaderPoolFirstFreeIdx = INDEX_NONE;
	HeaderPoolCommitted = 0;
	TotalSize = 0;
	Stats = {};
}


// =============================================================================
// Header pool (slot-based, never relocates entries)
// =============================================================================

int32 FGpuTlsfAllocator::AllocBlockSlot()
{
	if (HeaderPoolFirstFreeIdx != INDEX_NONE)
	{
		const int32 Idx = HeaderPoolFirstFreeIdx;
		FBlockHeader& Header = Block(Idx);
		HeaderPoolFirstFreeIdx = Header.NextFreeIdx;

		// Reset to a clean state.
		Header = FBlockHeader{};
		return Idx;
	}

	// Need to materialize a new slot. Grow the chunk array if this overflows
	// the current chunk.
	const int32 Idx = HeaderPoolCommitted++;
	const int32 ChunkIdx = Idx >> HEADER_CHUNK_SIZE_LOG2;
	if (ChunkIdx >= HeaderChunks.Num())
	{
		// FMemory ensures suitable alignment; explicit cast for the chunk pointer.
		FBlockHeader* NewChunk = (FBlockHeader*)FMemory::Malloc(sizeof(FBlockHeader) * HEADER_CHUNK_SIZE, alignof(FBlockHeader));
		// Construct in-place. FBlockHeader is trivially constructible aside from defaults.
		for (int32 i = 0; i < HEADER_CHUNK_SIZE; ++i)
		{
			new (NewChunk + i) FBlockHeader();
		}
		HeaderChunks.Add(NewChunk);
	}
	return Idx;
}

void FGpuTlsfAllocator::FreeBlockSlot(int32 Idx)
{
	checkSlow(Idx >= 0 && Idx < HeaderPoolCommitted);
	FBlockHeader& Header = Block(Idx);

#if ENABLE_GPU_TLSF_VALIDATION
	// Wipe metadata so use-after-free hits an obvious invalid header.
	Header.Magic = 0xDEADBEEFu;
	Header.Offset = 0xFEEEFEEEFEEEFEEEull;
	Header.Size   = 0;
	Header.AllocSerial++;
#endif

	Header.PrevPhysIdx = INDEX_NONE;
	Header.PrevFreeIdx = INDEX_NONE;
	Header.Flags       = 0;
	Header.NextFreeIdx = HeaderPoolFirstFreeIdx;
	HeaderPoolFirstFreeIdx = Idx;
}


// =============================================================================
// Bit-scan helpers (intrinsics via FPlatformMath)
// =============================================================================

FORCEINLINE uint32 FGpuTlsfAllocator::ComputeFls64(uint64 Size)
{
	checkSlow(Size != 0);
	// FloorLog2_64 returns floor(log2(x)). Equivalent to FLS for nonzero input.
	return (uint32)FPlatformMath::FloorLog2_64(Size);
}

FORCEINLINE uint32 FGpuTlsfAllocator::ComputeFfs32(uint32 Word)
{
	checkSlow(Word != 0);
	return (uint32)FPlatformMath::CountTrailingZeros(Word);
}


// =============================================================================
// FL/SL mapping
// =============================================================================
//
// The mapping logic is the canonical TLSF formulation:
//
//   Small block (size < SmallBlockSize):
//       fl = 0
//       sl = size / (SmallBlockSize / SL_INDEX_COUNT)
//
//   Large block:
//       fl = floor(log2(size))                                    // top set bit
//       sl = (size >> (fl - SL_INDEX_COUNT_LOG2)) ^ SL_INDEX_COUNT  // next 5 bits
//       fl -= (FL_INDEX_SHIFT - 1)                                // shift down to 0-based index
//
// mapping_search rounds size up to the next sub-bin boundary so that the bin
// it locates is guaranteed to hold blocks >= requested size.

void FGpuTlsfAllocator::MappingInsert(uint64 Size, uint32& OutFl, uint32& OutSl) const
{
	if (Size < SmallBlockSize)
	{
		OutFl = 0;
		OutSl = (uint32)(Size / (SmallBlockSize / SL_INDEX_COUNT));
	}
	else
	{
		const uint32 Fls = ComputeFls64(Size);
		OutSl = (uint32)((Size >> (Fls - SL_INDEX_COUNT_LOG2)) ^ SL_INDEX_COUNT);
		OutFl = Fls - (FL_INDEX_SHIFT - 1);
	}
	checkSlow(OutFl < FL_INDEX_COUNT);
	checkSlow(OutSl < SL_INDEX_COUNT);
}

void FGpuTlsfAllocator::MappingSearch(uint64 Size, uint32& OutFl, uint32& OutSl) const
{
	if (Size >= SmallBlockSize)
	{
		const uint64 Round = (1ull << (ComputeFls64(Size) - SL_INDEX_COUNT_LOG2)) - 1ull;
		Size += Round;
	}
	MappingInsert(Size, OutFl, OutSl);
}

int32 FGpuTlsfAllocator::FindSuitableBlock(uint32& InOutFl, uint32& InOutSl) const
{
	// Try the requested SL bucket and everything above it within the same FL.
	uint32 SlMap = SlBitmap[InOutFl] & (~0u << InOutSl);
	if (SlMap == 0)
	{
		// No matching SL bucket in this FL — climb to the next non-empty FL.
		const uint32 FlMap = FlBitmap & (~0u << (InOutFl + 1));
		if (FlMap == 0)
		{
			return INDEX_NONE;
		}
		InOutFl = ComputeFfs32(FlMap);
		SlMap = SlBitmap[InOutFl];
		checkSlow(SlMap != 0);
	}
	InOutSl = ComputeFfs32(SlMap);
	return Blocks[InOutFl * SL_INDEX_COUNT + InOutSl];
}


// =============================================================================
// Free-list insert/remove (maintains bitmaps)
// =============================================================================

void FGpuTlsfAllocator::InsertFreeBlock(int32 BlockIdx)
{
	FBlockHeader& B = Block(BlockIdx);
	checkSlow((B.Flags & BLOCK_FLAG_FREE) != 0);

	uint32 Fl, Sl;
	MappingInsert(B.Size, Fl, Sl);

	const int32 HeadIdx = Blocks[Fl * SL_INDEX_COUNT + Sl];
	B.PrevFreeIdx = INDEX_NONE;
	B.NextFreeIdx = HeadIdx;
	if (HeadIdx != INDEX_NONE)
	{
		Block(HeadIdx).PrevFreeIdx = BlockIdx;
		RecomputeCrc(Block(HeadIdx));
	}
	Blocks[Fl * SL_INDEX_COUNT + Sl] = BlockIdx;

	FlBitmap |= (1u << Fl);
	SlBitmap[Fl] |= (1u << Sl);

	// Propagate prev-free hint into the next physical neighbor.
	if (B.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& Next = Block(B.NextPhysIdx);
		Next.Flags |= BLOCK_FLAG_PREV_FREE;
		RecomputeCrc(Next);
	}

	RecomputeCrc(B);
	++Stats.FreeBlocks;
}

void FGpuTlsfAllocator::RemoveFreeBlock(int32 BlockIdx)
{
	FBlockHeader& B = Block(BlockIdx);
	checkSlow((B.Flags & BLOCK_FLAG_FREE) != 0);

	uint32 Fl, Sl;
	MappingInsert(B.Size, Fl, Sl);

	if (B.PrevFreeIdx != INDEX_NONE)
	{
		FBlockHeader& Prev = Block(B.PrevFreeIdx);
		Prev.NextFreeIdx = B.NextFreeIdx;
		RecomputeCrc(Prev);
	}
	else
	{
		// B was the head of its bucket.
		Blocks[Fl * SL_INDEX_COUNT + Sl] = B.NextFreeIdx;
	}

	if (B.NextFreeIdx != INDEX_NONE)
	{
		FBlockHeader& Next = Block(B.NextFreeIdx);
		Next.PrevFreeIdx = B.PrevFreeIdx;
		RecomputeCrc(Next);
	}

	// If bucket emptied, clear bitmap bits in cascade.
	if (Blocks[Fl * SL_INDEX_COUNT + Sl] == INDEX_NONE)
	{
		SlBitmap[Fl] &= ~(1u << Sl);
		if (SlBitmap[Fl] == 0)
		{
			FlBitmap &= ~(1u << Fl);
		}
	}

	B.PrevFreeIdx = INDEX_NONE;
	B.NextFreeIdx = INDEX_NONE;
	RecomputeCrc(B);
	--Stats.FreeBlocks;
}


// =============================================================================
// Split / coalesce
// =============================================================================

int32 FGpuTlsfAllocator::SplitBlock(int32 BlockIdx, uint64 SizeForFirst)
{
	FBlockHeader& B = Block(BlockIdx);
	checkSlow(B.Size > SizeForFirst);
	checkSlow((SizeForFirst & (MinBlockSize - 1)) == 0);
	checkSlow((B.Size - SizeForFirst) >= MinBlockSize);

	const int32 RemainderIdx = AllocBlockSlot();
	FBlockHeader& Remainder = Block(RemainderIdx);
	Remainder.Offset      = B.Offset + SizeForFirst;
	Remainder.Size        = B.Size - SizeForFirst;
	Remainder.PrevPhysIdx = BlockIdx;
	Remainder.NextPhysIdx = B.NextPhysIdx;
	Remainder.Flags       = 0;
#if ENABLE_GPU_TLSF_VALIDATION
	Remainder.Magic       = BLOCK_MAGIC;
	Remainder.AllocSerial = 0;
	Remainder.DebugTag    = nullptr;
#endif
	RecomputeCrc(Remainder);

	if (B.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& OldNext = Block(B.NextPhysIdx);
		OldNext.PrevPhysIdx = RemainderIdx;
		RecomputeCrc(OldNext);
	}
	else
	{
		LastBlockIdx = RemainderIdx;
	}

	B.Size = SizeForFirst;
	B.NextPhysIdx = RemainderIdx;
	RecomputeCrc(B);

	return RemainderIdx;
}

int32 FGpuTlsfAllocator::CoalesceWithPrev(int32 BlockIdx)
{
	FBlockHeader& B = Block(BlockIdx);
	// The hint spares reading the header of an allocated lower neighbor, which is rarely in the cache.
	if (B.PrevPhysIdx == INDEX_NONE || (B.Flags & BLOCK_FLAG_PREV_FREE) == 0)
		return BlockIdx;

	const int32 PrevIdx = B.PrevPhysIdx;
	FBlockHeader& Prev = Block(PrevIdx);
	if ((Prev.Flags & BLOCK_FLAG_FREE) == 0 || (Prev.Flags & BLOCK_FLAG_PENDING_MOVE) != 0)
		return BlockIdx;

	RemoveFreeBlock(PrevIdx);

	Prev.Size += B.Size;
	Prev.NextPhysIdx = B.NextPhysIdx;
	if (B.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& Next = Block(B.NextPhysIdx);
		Next.PrevPhysIdx = PrevIdx;
		RecomputeCrc(Next);
	}
	else
	{
		LastBlockIdx = PrevIdx;
	}
	RecomputeCrc(Prev);

	FreeBlockSlot(BlockIdx);
	return PrevIdx;
}

int32 FGpuTlsfAllocator::CoalesceWithNext(int32 BlockIdx)
{
	FBlockHeader& B = Block(BlockIdx);
	if (B.NextPhysIdx == INDEX_NONE)
		return BlockIdx;

	const int32 NextIdx = B.NextPhysIdx;
	FBlockHeader& Next = Block(NextIdx);
	if ((Next.Flags & BLOCK_FLAG_FREE) == 0 || (Next.Flags & BLOCK_FLAG_PENDING_MOVE) != 0)
		return BlockIdx;

	RemoveFreeBlock(NextIdx);

	B.Size += Next.Size;
	B.NextPhysIdx = Next.NextPhysIdx;
	if (Next.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& AfterNext = Block(Next.NextPhysIdx);
		AfterNext.PrevPhysIdx = BlockIdx;
		RecomputeCrc(AfterNext);
	}
	else
	{
		LastBlockIdx = BlockIdx;
	}
	RecomputeCrc(B);

	FreeBlockSlot(NextIdx);
	return BlockIdx;
}


// =============================================================================
// Public API: Allocate / Free
// =============================================================================

FGpuTlsfAllocation FGpuTlsfAllocator::Allocate(uint64 Size, uint32 Alignment, const TCHAR* DebugTag)
{
	if (Size == 0)
	{
		return FGpuTlsfAllocation{};
	}

	// Normalize alignment. 0 means "use the configured minimum."
	if (Alignment == 0)
	{
		Alignment = (uint32)MinBlockSize;
	}
	checkf((Alignment & (Alignment - 1)) == 0, TEXT("Alignment %u is not a power of two."), Alignment);

	const uint64 AlignedSize = AlignUp(Size, MinBlockSize);

	// If the caller demands stronger alignment than the natural granularity,
	// over-request so the head can be trimmed to land on an aligned offset.
	uint64 SearchSize = AlignedSize;
	const bool bNeedsExtraAlignment = (Alignment > MinBlockSize);
	if (bNeedsExtraAlignment)
	{
		// Worst case the block start is misaligned by (Alignment - MinBlockSize).
		SearchSize += (Alignment - MinBlockSize);
	}

	uint32 Fl, Sl;
	MappingSearch(SearchSize, Fl, Sl);
	int32 BlockIdx = FindSuitableBlock(Fl, Sl);

	if (BlockIdx == INDEX_NONE)
	{
		// Good-fit fallback. MappingSearch's round-up (up to ~1/32 of the size) can
		// cross a power-of-two boundary into a higher class than the one holding a
		// block that fits — most visibly when allocating near the full pool size.
		// Retry from the exact (un-rounded) bucket: scan it for a block that fits,
		// else climb to the next non-empty bucket (fits by construction).
		uint32 ExactFl, ExactSl;
		MappingInsert(SearchSize, ExactFl, ExactSl);
		for (int32 It = Blocks[ExactFl * SL_INDEX_COUNT + ExactSl]; It != INDEX_NONE; It = Block(It).NextFreeIdx)
		{
			if (Block(It).Size >= SearchSize)
			{
				BlockIdx = It;
				break;
			}
		}
		if (BlockIdx == INDEX_NONE)
		{
			uint32 NextFl = ExactFl;
			uint32 NextSl = ExactSl + 1;
			if (NextSl >= SL_INDEX_COUNT)
			{
				NextFl += 1;
				NextSl = 0;
			}
			if (NextFl < FL_INDEX_COUNT)
			{
				BlockIdx = FindSuitableBlock(NextFl, NextSl);
			}
		}
	}

	if (BlockIdx == INDEX_NONE)
	{
		// Not a warning: a caller that grows the pool on demand gets here on every growth, and the invalid handle already
		// tells a caller with a fixed pool that it is full.
		UE_LOGF(LogGpuTlsf, Verbose,
			"FGpuTlsfAllocator '%ls': out of memory (requested %llu bytes, alignment %u).",
			DebugName, (unsigned long long)Size, Alignment);
		return FGpuTlsfAllocation{};
	}

	if (!bNeedsExtraAlignment)
	{
		const FGpuTlsfAllocation InPlace = AllocateFromFreeBlockInPlace(BlockIdx, AlignedSize, DebugTag);
		if (InPlace.IsValid())
		{
			return InPlace;
		}
	}

	RemoveFreeBlock(BlockIdx);
	FBlockHeader& B = Block(BlockIdx);

	// Trim unaligned head, if needed, by splitting at the aligned offset.
	if (bNeedsExtraAlignment)
	{
		const uint64 AlignedOffset = AlignUp(B.Offset, Alignment);
		const uint64 HeadSize = AlignedOffset - B.Offset;
		if (HeadSize > 0)
		{
			// HeadSize is a multiple of MinBlockSize because both endpoints are.
			checkSlow((HeadSize & (MinBlockSize - 1)) == 0);
			const int32 PayloadIdx = SplitBlock(BlockIdx, HeadSize);

			// Original block becomes the head (free); payload continues as B'.
			FBlockHeader& Head = Block(BlockIdx);
			Head.Flags |= BLOCK_FLAG_FREE;
			RecomputeCrc(Head);
			InsertFreeBlock(BlockIdx);

			// Switch focus to payload and continue.
			return FinishAllocation_Helper(PayloadIdx, AlignedSize, DebugTag);
		}
	}

	return FinishAllocation_Helper(BlockIdx, AlignedSize, DebugTag);
}


FGpuTlsfAllocation FGpuTlsfAllocator::AllocateFromFreeBlockInPlace(int32 FreeIdx, uint64 AlignedSize, const TCHAR* DebugTag)
{
	FBlockHeader& FreeBlock = Block(FreeIdx);
	if (FreeBlock.Size < AlignedSize + MinBlockSize)
	{
		return FGpuTlsfAllocation{};
	}

	uint32 Fl, Sl, RemainderFl, RemainderSl;
	MappingInsert(FreeBlock.Size, Fl, Sl);
	MappingInsert(FreeBlock.Size - AlignedSize, RemainderFl, RemainderSl);
	if (Fl != RemainderFl || Sl != RemainderSl)
	{
		return FGpuTlsfAllocation{};
	}

	// The free block keeps its slot, its free-list links and its upper neighbor, and only moves its start up. The
	// general path would unlink it, split it and link the remainder back, touching four more headers on the way.
	const int32 NewIdx = AllocBlockSlot();
	FBlockHeader& New = Block(NewIdx);
	New.Offset      = FreeBlock.Offset;
	New.Size        = AlignedSize;
	New.PrevPhysIdx = FreeBlock.PrevPhysIdx;
	New.NextPhysIdx = FreeIdx;
	// No PREV_FREE: the lower neighbor of a free block is never free.
	New.Flags       = 0;
#if ENABLE_GPU_TLSF_VALIDATION
	New.Magic       = BLOCK_MAGIC;
	New.AllocSerial = 1;
	New.DebugTag    = DebugTag;
#endif
	RecomputeCrc(New);

	if (FreeBlock.PrevPhysIdx != INDEX_NONE)
	{
		FBlockHeader& Prev = Block(FreeBlock.PrevPhysIdx);
		Prev.NextPhysIdx = NewIdx;
		RecomputeCrc(Prev);
	}
	else
	{
		FirstBlockIdx = NewIdx;
	}

	FreeBlock.Offset     += AlignedSize;
	FreeBlock.Size       -= AlignedSize;
	FreeBlock.PrevPhysIdx = NewIdx;
	RecomputeCrc(FreeBlock);

	Stats.UsedBytes += AlignedSize;
	Stats.FreeBytes -= AlignedSize;
	++Stats.LiveAllocations;
	UpdatePeakStats();

	FGpuTlsfAllocation Result;
	Result.BlockIndex = NewIdx;
	return Result;
}

FGpuTlsfAllocation FGpuTlsfAllocator::FinishAllocation_Helper(int32 BlockIdx, uint64 AlignedSize, const TCHAR* DebugTag)
{
	FBlockHeader& B = Block(BlockIdx);

	// Tail-trim: if the block is meaningfully larger than the request, split it.
	if (B.Size >= AlignedSize + MinBlockSize)
	{
		const int32 TailIdx = SplitBlock(BlockIdx, AlignedSize);
		FBlockHeader& Tail = Block(TailIdx);
		Tail.Flags |= BLOCK_FLAG_FREE;
		RecomputeCrc(Tail);
		InsertFreeBlock(TailIdx);
	}

	// Mark this block as allocated.
	B.Flags &= ~BLOCK_FLAG_FREE;
	if (B.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& Next = Block(B.NextPhysIdx);
		Next.Flags &= ~BLOCK_FLAG_PREV_FREE;
		RecomputeCrc(Next);
	}
#if ENABLE_GPU_TLSF_VALIDATION
	B.AllocSerial++;
	B.DebugTag = DebugTag;
#endif
	RecomputeCrc(B);

	Stats.UsedBytes += B.Size;
	Stats.FreeBytes -= B.Size;
	++Stats.LiveAllocations;
	UpdatePeakStats();

	FGpuTlsfAllocation Result;
	Result.BlockIndex = BlockIdx;
	return Result;
}

void FGpuTlsfAllocator::Free(FGpuTlsfAllocation& Allocation)
{
	if (!Allocation.IsValid())
	{
		return;
	}

	const int32 BlockIdx = Allocation.BlockIndex;
	ValidateBlockIndex(BlockIdx, /*bMustBeAllocated=*/true);
	FBlockHeader& B = Block(BlockIdx);

	checkf((B.Flags & BLOCK_FLAG_FREE) == 0,
		TEXT("FGpuTlsfAllocator '%s': double-free detected on block %d (offset %llu)."),
		DebugName, BlockIdx, (unsigned long long)B.Offset);
	checkf((B.Flags & BLOCK_FLAG_PENDING_MOVE) == 0,
		TEXT("FGpuTlsfAllocator '%s': Free called on a block with a pending move. Call CommitPendingMoves first."),
		DebugName);

	Stats.UsedBytes -= B.Size;
	Stats.FreeBytes += B.Size;
	--Stats.LiveAllocations;

	B.Flags |= BLOCK_FLAG_FREE;
#if ENABLE_GPU_TLSF_VALIDATION
	B.AllocSerial++;
	B.DebugTag = nullptr;
#endif
	RecomputeCrc(B);

	// Coalesce with neighbors before reinsertion so we end up in the largest
	// possible bucket. Order matters: collapse forward first so the resulting
	// index stays valid when we then collapse backward.
	int32 MergedIdx = CoalesceWithNext(BlockIdx);
	MergedIdx = CoalesceWithPrev(MergedIdx);

	// Reinsert into the appropriate free list.
	if (MergedIdx == FirstBlockIdx || Block(MergedIdx).PrevPhysIdx == INDEX_NONE)
	{
		// Maintain FirstBlockIdx if a forward-coalesce shifted ownership.
		FirstBlockIdx = MergedIdx;
	}
	InsertFreeBlock(MergedIdx);

	Allocation.Reset();
}


void FGpuTlsfAllocator::PrefetchBlock(int32 Idx) const
{
	if (Idx >= 0 && Idx < HeaderPoolCommitted)
	{
		// A header can straddle two cache lines.
		const FBlockHeader* Header = &Block(Idx);
		FPlatformMisc::Prefetch(Header);
		FPlatformMisc::Prefetch(Header, sizeof(FBlockHeader) - 1);
	}
}

void FGpuTlsfAllocator::Free(TArrayView<FGpuTlsfAllocation> Allocations)
{
	// A free reads the header of the block and of the neighbors it may merge with. Fetch the header a few frees ahead,
	// and the neighbors once that header has had time to arrive.
	constexpr int32 HeaderPrefetchDistance = 8;
	constexpr int32 NeighborPrefetchDistance = 4;

	const int32 Num = Allocations.Num();
	for (int32 Index = 0; Index < Num; ++Index)
	{
		if (Index + HeaderPrefetchDistance < Num)
		{
			PrefetchBlock(Allocations[Index + HeaderPrefetchDistance].BlockIndex);
		}
		if (Index + NeighborPrefetchDistance < Num)
		{
			const int32 AheadIdx = Allocations[Index + NeighborPrefetchDistance].BlockIndex;
			if (AheadIdx >= 0 && AheadIdx < HeaderPoolCommitted)
			{
				const FBlockHeader& Ahead = Block(AheadIdx);
				PrefetchBlock(Ahead.NextPhysIdx);
				if ((Ahead.Flags & BLOCK_FLAG_PREV_FREE) != 0)
				{
					PrefetchBlock(Ahead.PrevPhysIdx);
				}
			}
		}

		Free(Allocations[Index]);
	}
}


// =============================================================================
// Resize
// =============================================================================

bool FGpuTlsfAllocator::Resize(FGpuTlsfAllocation& Allocation, uint64 NewSize, TArray<FGpuTlsfCopyOp>& OutCopyOps)
{
	if (!Allocation.IsValid() || NewSize == 0)
	{
		return false;
	}

	const int32 BlockIdx = Allocation.BlockIndex;
	ValidateBlockIndex(BlockIdx, /*bMustBeAllocated=*/true);
	FBlockHeader& B = Block(BlockIdx);

	const uint64 AlignedNewSize = AlignUp(NewSize, MinBlockSize);
	if (AlignedNewSize == B.Size)
	{
		return true;
	}

	// --- Shrink: split off the tail as free ---------------------------------
	if (AlignedNewSize < B.Size)
	{
		if ((B.Size - AlignedNewSize) >= MinBlockSize)
		{
			const int32 TailIdx = SplitBlock(BlockIdx, AlignedNewSize);
			FBlockHeader& Tail = Block(TailIdx);
			Tail.Flags |= BLOCK_FLAG_FREE;
			RecomputeCrc(Tail);

			Stats.UsedBytes -= Tail.Size;
			Stats.FreeBytes += Tail.Size;

			// If the next physical neighbor is also free, fold them together.
			const int32 Merged = CoalesceWithNext(TailIdx);
			InsertFreeBlock(Merged);
		}
		return true;
	}

	// --- In-place grow by absorbing the trailing free neighbor --------------
	const uint64 Delta = AlignedNewSize - B.Size;
	if (B.NextPhysIdx != INDEX_NONE)
	{
		FBlockHeader& Next = Block(B.NextPhysIdx);
		if ((Next.Flags & BLOCK_FLAG_FREE) != 0 &&
			(Next.Flags & BLOCK_FLAG_PENDING_MOVE) == 0 &&
			Next.Size >= Delta)
		{
			const int32 NextIdx = B.NextPhysIdx;
			RemoveFreeBlock(NextIdx);

			if (Next.Size == Delta)
			{
				// Consume the entire neighbor.
				B.Size += Next.Size;
				B.NextPhysIdx = Next.NextPhysIdx;
				if (Next.NextPhysIdx != INDEX_NONE)
				{
					FBlockHeader& AfterNext = Block(Next.NextPhysIdx);
					AfterNext.PrevPhysIdx = BlockIdx;
					AfterNext.Flags &= ~BLOCK_FLAG_PREV_FREE;
					RecomputeCrc(AfterNext);
				}
				else
				{
					LastBlockIdx = BlockIdx;
				}
				FreeBlockSlot(NextIdx);
			}
			else
			{
				// Shrink the neighbor: move its offset forward, reinsert into
				// the appropriate (smaller) free-list bucket.
				Next.Offset += Delta;
				Next.Size   -= Delta;
				B.Size      += Delta;
				RecomputeCrc(Next);
				InsertFreeBlock(NextIdx);
			}

			RecomputeCrc(B);
			Stats.UsedBytes += Delta;
			Stats.FreeBytes -= Delta;
			return true;
		}
	}

	// --- Relocate: allocate fresh, queue a copy op, mark old as pending -----
	const FGpuTlsfAllocation NewAlloc = Allocate(NewSize, /*Alignment=*/0,
#if ENABLE_GPU_TLSF_VALIDATION
		B.DebugTag
#else
		nullptr
#endif
	);
	if (!NewAlloc.IsValid())
	{
		return false;
	}

	FGpuTlsfCopyOp Op;
	Op.OldAllocation.BlockIndex = BlockIdx;
	Op.Allocation = NewAlloc;
	Op.SrcOffset  = B.Offset;
	Op.DstOffset  = Block(NewAlloc.BlockIndex).Offset;
	Op.Size       = FMath::Min(B.Size, AlignedNewSize);
	OutCopyOps.Add(Op);

	// Keep the source block alive (out of the free lists) until commit.
	B.Flags |= BLOCK_FLAG_PENDING_MOVE;
	RecomputeCrc(B);
	PendingSourceBlocks.Add(BlockIdx);

	// Hand the caller the new allocation handle. They will receive the copy
	// op in OutCopyOps; once they have scheduled it, CommitPendingMoves will
	// finalize the release of the source.
	Allocation = NewAlloc;
	return true;
}


// =============================================================================
// Defragmentation
// =============================================================================

void FGpuTlsfAllocator::BuildDefragPlan(TArray<FGpuTlsfCopyOp>& OutCopyOps, int32 MaxOps)
{
	if (MaxOps <= 0)
	{
		return;
	}

	// Plans must be committed before another is built or the write cursor below
	// would compute targets against stale (already-planned) offsets.
	checkf(PendingCompactions.Num() == 0 && PendingSourceBlocks.Num() == 0,
		TEXT("FGpuTlsfAllocator '%s': BuildDefragPlan called with moves still pending. Call CommitPendingMoves first."),
		DebugName);

	// Left-compaction: walk live blocks low-to-high behind a write cursor and
	// slide each down to abut the previous, packing allocations against the low
	// end and coalescing all holes into one trailing free region. Any block above
	// the cursor can move regardless of the holes below it, so this can't stall.
	//
	// Every op has DstOffset < SrcOffset; ranges may overlap when the hole below a
	// block is smaller than the block, so the copy pass runs them forward
	// (ascending). The move is applied in place at CommitPendingMoves (slot and
	// handle unchanged); until then offsets still reflect GPU memory.
	uint64 WriteCursor = BaseAddress;
	int32  Proposed    = 0;

	for (int32 Cur = FirstBlockIdx; Cur != INDEX_NONE; )
	{
		FBlockHeader& B = Block(Cur);
		const int32 NextIdx = B.NextPhysIdx;

		const bool bMovable =
			(B.Flags & BLOCK_FLAG_FREE) == 0 &&
			(B.Flags & BLOCK_FLAG_PENDING_MOVE) == 0 &&
			(B.Flags & BLOCK_FLAG_SENTINEL) == 0;

		if (bMovable)
		{
			if (B.Offset != WriteCursor)
			{
				// Compaction only moves blocks downward.
				checkSlow(WriteCursor < B.Offset);

				FGpuTlsfCopyOp Op;
				Op.OldAllocation.BlockIndex = Cur;	// Defrag keeps the same handle;
				Op.Allocation.BlockIndex    = Cur;	// only the offset changes on commit.
				Op.SrcOffset = B.Offset;
				Op.DstOffset = WriteCursor;
				Op.Size      = B.Size;
				OutCopyOps.Add(Op);

				B.Flags |= BLOCK_FLAG_PENDING_MOVE;
				RecomputeCrc(B);

				PendingCompactions.Add(FPendingCompaction{ Cur, WriteCursor });
				++Proposed;
			}

			WriteCursor += B.Size;

			if (Proposed >= MaxOps)
			{
				// Amortize the rest across a later call; the partial plan is valid
				// (the packed prefix can't overlap the untouched, higher suffix).
				break;
			}
		}

		Cur = NextIdx;
	}
}

void FGpuTlsfAllocator::CommitPendingMoves(TArrayView<const FGpuTlsfCopyOp> /*CompletedOps*/)
{
	// Resize-relocate sources: free the still-allocated source (its destination
	// was a distinct block), coalescing into the hole the move opened up.
	for (int32 SrcIdx : PendingSourceBlocks)
	{
		FBlockHeader& B = Block(SrcIdx);
		checkf((B.Flags & BLOCK_FLAG_PENDING_MOVE) != 0,
			TEXT("FGpuTlsfAllocator '%s': pending source %d lost its pending-move flag."),
			DebugName, SrcIdx);

		B.Flags &= ~BLOCK_FLAG_PENDING_MOVE;
		RecomputeCrc(B);
		// Free() expects an allocated block (not in the free lists), which this is.
		FGpuTlsfAllocation Handle;
		Handle.BlockIndex = SrcIdx;
		Free(Handle);
	}
	PendingSourceBlocks.Reset();

	// Defrag moves: rewrite each block's offset in place, then rebuild the chain
	// so reclaimed space coalesces into the gaps.
	if (PendingCompactions.Num() > 0)
	{
		for (const FPendingCompaction& Move : PendingCompactions)
		{
			FBlockHeader& B = Block(Move.BlockIdx);
			checkf((B.Flags & BLOCK_FLAG_PENDING_MOVE) != 0,
				TEXT("FGpuTlsfAllocator '%s': pending compaction block %d lost its pending-move flag."),
				DebugName, Move.BlockIdx);

			B.Offset = Move.TargetOffset;
			B.Flags &= ~BLOCK_FLAG_PENDING_MOVE;
			RecomputeCrc(B);
		}
		PendingCompactions.Reset();

		RebuildChainAfterCompaction();
	}
}

void FGpuTlsfAllocator::RebuildChainAfterCompaction()
{
	// 1) Gather live allocations in offset order (chain order still equals offset
	//    order after compaction); drop the stale free blocks.
	TArray<int32> AllocOrder;
	AllocOrder.Reserve(Stats.LiveAllocations);
	TArray<int32> FreeToRelease;
	for (int32 Cur = FirstBlockIdx; Cur != INDEX_NONE; )
	{
		const FBlockHeader& B = Block(Cur);
		const int32 NextIdx = B.NextPhysIdx;
		if ((B.Flags & BLOCK_FLAG_FREE) != 0)
		{
			FreeToRelease.Add(Cur);
		}
		else
		{
			AllocOrder.Add(Cur);
		}
		Cur = NextIdx;
	}

	// 2) Remove those free blocks from their buckets (keeps bitmaps and the
	//    FreeBlocks counter honest) and release their slots.
	for (int32 FreeIdx : FreeToRelease)
	{
		RemoveFreeBlock(FreeIdx);
		FreeBlockSlot(FreeIdx);
	}

	auto MakeFreeBlock = [this](uint64 Offset, uint64 Size) -> int32
	{
		const int32 Idx = AllocBlockSlot();
		FBlockHeader& F = Block(Idx);
		F.Offset = Offset;
		F.Size   = Size;
		F.Flags  = BLOCK_FLAG_FREE;
#if ENABLE_GPU_TLSF_VALIDATION
		F.Magic       = BLOCK_MAGIC;
		F.AllocSerial = 0;
		F.DebugTag    = nullptr;
#endif
		return Idx;
	};

	// 3) Build the new order: each allocation, preceded by a free block for any
	//    gap below it, plus a trailing free block. Frees are never adjacent.
	TArray<int32> NewOrder;
	NewOrder.Reserve(AllocOrder.Num() * 2 + 1);
	uint64 ExpectedOff = BaseAddress;
	const uint64 EndOfRange = BaseAddress + Stats.TotalBytes;

	for (int32 AllocIdx : AllocOrder)
	{
		const uint64 AOffset = Block(AllocIdx).Offset;
		const uint64 ASize   = Block(AllocIdx).Size;
		if (AOffset > ExpectedOff)
		{
			NewOrder.Add(MakeFreeBlock(ExpectedOff, AOffset - ExpectedOff));
		}

		// Clear the PREV_FREE hint and free-list linkage; both are re-established
		// for the whole chain in step 5.
		FBlockHeader& A = Block(AllocIdx);
		A.Flags &= ~BLOCK_FLAG_PREV_FREE;
		A.PrevFreeIdx = INDEX_NONE;
		A.NextFreeIdx = INDEX_NONE;
		NewOrder.Add(AllocIdx);

		ExpectedOff = AOffset + ASize;
	}
	if (ExpectedOff < EndOfRange)
	{
		NewOrder.Add(MakeFreeBlock(ExpectedOff, EndOfRange - ExpectedOff));
	}

	// 4) Relink the physical chain in the new order.
	FirstBlockIdx = NewOrder.Num() > 0 ? NewOrder[0] : INDEX_NONE;
	LastBlockIdx = NewOrder.Num() > 0 ? NewOrder.Last() : INDEX_NONE;
	for (int32 i = 0; i < NewOrder.Num(); ++i)
	{
		FBlockHeader& B = Block(NewOrder[i]);
		B.PrevPhysIdx = (i > 0) ? NewOrder[i - 1] : INDEX_NONE;
		B.NextPhysIdx = (i + 1 < NewOrder.Num()) ? NewOrder[i + 1] : INDEX_NONE;
		RecomputeCrc(B);
	}

	// 5) Insert the new free blocks into their buckets. InsertFreeBlock sets the
	//    bitmaps, the FreeBlocks counter, and the successor's PREV_FREE hint.
	for (int32 Idx : NewOrder)
	{
		if ((Block(Idx).Flags & BLOCK_FLAG_FREE) != 0)
		{
			InsertFreeBlock(Idx);
		}
	}
}


// =============================================================================
// Heuristics, accessors, walkers
// =============================================================================

bool FGpuTlsfAllocator::ShouldDefragment() const
{
	// Cheap heuristic: trigger when there's meaningful free space and the
	// largest free block is smaller than half of total free space (i.e. the
	// free pool is fractured into many pieces).
	if (Stats.FreeBytes < (16ull << 20))
	{
		return false;	// Below 16 MiB free, defrag savings rarely justify the copies.
	}

	// Look up the largest free block via the bitmap (O(1)).
	if (FlBitmap == 0)
	{
		return false;
	}
	const uint32 HighestFl = 31u - (uint32)FPlatformMath::CountLeadingZeros(FlBitmap);
	const uint32 HighestSl = 31u - (uint32)FPlatformMath::CountLeadingZeros(SlBitmap[HighestFl]);
	const int32  HeadIdx   = Blocks[HighestFl * SL_INDEX_COUNT + HighestSl];
	if (HeadIdx == INDEX_NONE)
	{
		return false;
	}
	const uint64 LargestFree = Block(HeadIdx).Size;

	// Fragmentation ratio in [0,1]; suggest defrag above 0.5.
	const double Frag = 1.0 - ((double)LargestFree / (double)Stats.FreeBytes);
	return Frag > 0.5;
}

uint64 FGpuTlsfAllocator::GetOffset(FGpuTlsfAllocation Allocation) const
{
	ValidateBlockIndex(Allocation.BlockIndex, /*bMustBeAllocated=*/true);
	return Block(Allocation.BlockIndex).Offset;
}

uint64 FGpuTlsfAllocator::GetSize(FGpuTlsfAllocation Allocation) const
{
	ValidateBlockIndex(Allocation.BlockIndex, /*bMustBeAllocated=*/true);
	return Block(Allocation.BlockIndex).Size;
}

uint64 FGpuTlsfAllocator::GetUsedEndOffset() const
{
	if (LastBlockIdx == INDEX_NONE)
	{
		return BaseAddress;
	}

	// A free block always coalesces with its free neighbors, so a free last block starts where the highest live
	// allocation ends.
	const FBlockHeader& Last = Block(LastBlockIdx);
	return (Last.Flags & BLOCK_FLAG_FREE) != 0 ? Last.Offset : Last.Offset + Last.Size;
}

FGpuTlsfStats FGpuTlsfAllocator::GetStats() const
{
	FGpuTlsfStats Out = Stats;
	if (FlBitmap != 0)
	{
		const uint32 HighestFl = 31u - (uint32)FPlatformMath::CountLeadingZeros(FlBitmap);
		const uint32 HighestSl = 31u - (uint32)FPlatformMath::CountLeadingZeros(SlBitmap[HighestFl]);
		const int32  HeadIdx   = Blocks[HighestFl * SL_INDEX_COUNT + HighestSl];
		Out.LargestFreeBlock = (HeadIdx != INDEX_NONE) ? Block(HeadIdx).Size : 0;
	}
	return Out;
}

void FGpuTlsfAllocator::UpdatePeakStats()
{
	if (Stats.LiveAllocations > Stats.PeakLiveAllocations)
	{
		Stats.PeakLiveAllocations = Stats.LiveAllocations;
	}
	if (Stats.UsedBytes > Stats.PeakUsedBytes)
	{
		Stats.PeakUsedBytes = Stats.UsedBytes;
	}
}


// =============================================================================
// Validation
// =============================================================================

#if ENABLE_GPU_TLSF_VALIDATION

uint32 FGpuTlsfAllocator::ComputeCrc(const FBlockHeader& H) const
{
	// Fast XOR-fold over the integrity-critical fields. Not cryptographic;
	// purpose is to catch stray writes into the header pool.
	uint32 C = 0x9E3779B9u;
	const uint64 OffsetMix = H.Offset * 0xBF58476D1CE4E5B9ull;
	const uint64 SizeMix   = H.Size   * 0x94D049BB133111EBull;
	C ^= (uint32)(OffsetMix ^ (OffsetMix >> 32));
	C ^= (uint32)(SizeMix   ^ (SizeMix >> 32));
	C ^= (uint32)H.PrevPhysIdx * 0x85EBCA6Bu;
	C ^= (uint32)H.NextPhysIdx * 0xC2B2AE35u;
	C ^= (uint32)H.PrevFreeIdx * 0x27D4EB2Fu;
	C ^= (uint32)H.NextFreeIdx * 0x165667B1u;
	C ^= H.Flags;
	C ^= H.AllocSerial * 0xD1B54A32u;
	return C;
}

void FGpuTlsfAllocator::RecomputeCrc(FBlockHeader& H) const
{
	H.Magic = BLOCK_MAGIC;
	H.Crc   = ComputeCrc(H);
}

void FGpuTlsfAllocator::ValidateHeader(const FBlockHeader& H) const
{
	checkf(H.Magic == BLOCK_MAGIC,
		TEXT("FGpuTlsfAllocator '%s': block header magic corrupted (got 0x%08X, expected 0x%08X)."),
		DebugName, H.Magic, BLOCK_MAGIC);
	const uint32 Expected = ComputeCrc(H);
	checkf(H.Crc == Expected,
		TEXT("FGpuTlsfAllocator '%s': block header CRC corrupted (got 0x%08X, expected 0x%08X). Memory stomp into header pool?"),
		DebugName, H.Crc, Expected);
}

void FGpuTlsfAllocator::ValidateBlockIndex(int32 Idx, bool bMustBeAllocated) const
{
	checkf(Idx >= 0 && Idx < HeaderPoolCommitted,
		TEXT("FGpuTlsfAllocator '%s': allocation handle has out-of-range index %d (pool size %d)."),
		DebugName, Idx, HeaderPoolCommitted);
	const FBlockHeader& H = Block(Idx);
	ValidateHeader(H);
	if (bMustBeAllocated)
	{
		checkf((H.Flags & BLOCK_FLAG_FREE) == 0,
			TEXT("FGpuTlsfAllocator '%s': use-after-free on block %d (offset %llu)."),
			DebugName, Idx, (unsigned long long)H.Offset);
	}
}

#endif	// ENABLE_GPU_TLSF_VALIDATION


bool FGpuTlsfAllocator::CheckIntegrity() const
{
	bool bOk = true;

	// 1) Walk the physical chain. Verify offset/size are monotonic and contiguous.
	uint64 ExpectedOffset = BaseAddress;
	uint64 SumSize = 0;
	uint32 LiveCount = 0;
	uint32 FreeCount = 0;
	int32  Prev = INDEX_NONE;
	int32  Cur  = FirstBlockIdx;
	while (Cur != INDEX_NONE)
	{
		const FBlockHeader& B = Block(Cur);

#if ENABLE_GPU_TLSF_VALIDATION
		if (B.Magic != BLOCK_MAGIC || B.Crc != ComputeCrc(B))
		{
			UE_LOGF(LogGpuTlsf, Error,
				"Integrity: header corruption at index %d (offset %llu).",
				Cur, (unsigned long long)B.Offset);
			bOk = false;
		}
#endif
		if (B.Offset != ExpectedOffset)
		{
			UE_LOGF(LogGpuTlsf, Error,
				"Integrity: gap at index %d. Offset %llu, expected %llu.",
				Cur, (unsigned long long)B.Offset, (unsigned long long)ExpectedOffset);
			bOk = false;
		}
		if (B.PrevPhysIdx != Prev)
		{
			UE_LOGF(LogGpuTlsf, Error,
				"Integrity: PrevPhys mismatch at %d. Expected %d, got %d.",
				Cur, Prev, B.PrevPhysIdx);
			bOk = false;
		}
		if ((B.Size & (MinBlockSize - 1)) != 0)
		{
			UE_LOGF(LogGpuTlsf, Error,
				"Integrity: misaligned size %llu at index %d.",
				(unsigned long long)B.Size, Cur);
			bOk = false;
		}

		const bool bFree = (B.Flags & BLOCK_FLAG_FREE) != 0;
		if (bFree) ++FreeCount; else ++LiveCount;

		// PrevFree consistency.
		const bool bPrevFree = (B.Flags & BLOCK_FLAG_PREV_FREE) != 0;
		const bool bRealPrevFree = (Prev != INDEX_NONE) && ((Block(Prev).Flags & BLOCK_FLAG_FREE) != 0);
		if (bPrevFree != bRealPrevFree)
		{
			UE_LOGF(LogGpuTlsf, Error,
				"Integrity: PREV_FREE flag mismatch at %d.", Cur);
			bOk = false;
		}

		SumSize += B.Size;
		ExpectedOffset = B.Offset + B.Size;
		Prev = Cur;
		Cur = B.NextPhysIdx;
	}

	if (Prev != LastBlockIdx)
	{
		UE_LOGF(LogGpuTlsf, Error,
			"Integrity: the physical chain ends at index %d, but the last block is recorded as %d.",
			Prev, LastBlockIdx);
		bOk = false;
	}

	if (SumSize != Stats.TotalBytes)
	{
		UE_LOGF(LogGpuTlsf, Error,
			"Integrity: physical-chain sum %llu does not match total %llu.",
			(unsigned long long)SumSize, (unsigned long long)Stats.TotalBytes);
		bOk = false;
	}

	// 2) Verify each non-empty bitmap entry corresponds to a real free-list head,
	//    and every free block sits in the correct bucket.
	for (uint32 Fl = 0; Fl < FL_INDEX_COUNT; ++Fl)
	{
		const bool bFlSet = (FlBitmap & (1u << Fl)) != 0;
		const bool bFlReal = SlBitmap[Fl] != 0;
		if (bFlSet != bFlReal)
		{
			UE_LOGF(LogGpuTlsf, Error, "Integrity: FL bitmap mismatch at %u.", Fl);
			bOk = false;
		}
		for (uint32 Sl = 0; Sl < SL_INDEX_COUNT; ++Sl)
		{
			const bool bSlSet = (SlBitmap[Fl] & (1u << Sl)) != 0;
			const int32 Head = Blocks[Fl * SL_INDEX_COUNT + Sl];
			if (bSlSet != (Head != INDEX_NONE))
			{
				UE_LOGF(LogGpuTlsf, Error,
					"Integrity: SL bitmap mismatch at (%u,%u).", Fl, Sl);
				bOk = false;
			}

			// Walk the free list and verify each block is free, in this bucket,
			// and has consistent linkage.
			int32 ListPrev = INDEX_NONE;
			int32 ListCur  = Head;
			while (ListCur != INDEX_NONE)
			{
				const FBlockHeader& F = Block(ListCur);
				if ((F.Flags & BLOCK_FLAG_FREE) == 0)
				{
					UE_LOGF(LogGpuTlsf, Error,
						"Integrity: allocated block %d sits in free list (%u,%u).",
						ListCur, Fl, Sl);
					bOk = false;
				}
				uint32 ExpFl, ExpSl;
				MappingInsert(F.Size, ExpFl, ExpSl);
				if (ExpFl != Fl || ExpSl != Sl)
				{
					UE_LOGF(LogGpuTlsf, Error,
						"Integrity: block %d in wrong bucket. Found (%u,%u), expected (%u,%u).",
						ListCur, Fl, Sl, ExpFl, ExpSl);
					bOk = false;
				}
				if (F.PrevFreeIdx != ListPrev)
				{
					UE_LOGF(LogGpuTlsf, Error,
						"Integrity: free-list PrevFreeIdx mismatch at %d.", ListCur);
					bOk = false;
				}
				ListPrev = ListCur;
				ListCur = F.NextFreeIdx;
			}
		}
	}

	// 3) Cross-check stats counters.
	// Stats.LiveAllocations tracks non-free blocks (incremented in Allocate, decremented in Free).
	// Pending-move sources are still non-free, so they already contribute to the chain walk's
	// LiveCount AND to Stats.LiveAllocations — they must not be added on top.
	if (LiveCount != Stats.LiveAllocations)
	{
		UE_LOGF(LogGpuTlsf, Error,
			"Integrity: live-block count %u does not match Stats.LiveAllocations %u (%d pending sources).",
			LiveCount, Stats.LiveAllocations, PendingSourceBlocks.Num());
		bOk = false;
	}
	if (FreeCount != Stats.FreeBlocks)
	{
		UE_LOGF(LogGpuTlsf, Error,
			"Integrity: free-block count %u does not match Stats.FreeBlocks %u.",
			FreeCount, Stats.FreeBlocks);
		bOk = false;
	}

	return bOk;
}
