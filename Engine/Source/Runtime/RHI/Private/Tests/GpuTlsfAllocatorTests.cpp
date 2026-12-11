// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuTlsfAllocator.h"

#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "Containers/Array.h"

#if WITH_DEV_AUTOMATION_TESTS

// Helper: assert integrity, with a context label so failures point at the call site.
#define GPU_TLSF_CHECK_INTEGRITY(Alloc, Label) \
	TestTrue(FString::Printf(TEXT("Integrity after %s"), TEXT(Label)), (Alloc).CheckIntegrity())


// =============================================================================
// Test 1: Basic allocate / free
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Basic, "GpuTlsfAllocator.Basic",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Basic::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.BaseAddress      = 0;
	Config.Size             = 64ull << 20;	// 64 MiB pool.
	Config.MinAlignmentLog2 = 8;             // 256-byte granularity (typical GPU CB alignment).
	Config.DebugName        = TEXT("BasicTest");
	Alloc.Initialize(Config);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Initialize");

	// --- Single alloc / free round-trip ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(4096, 0, TEXT("first"));
		TestTrue(TEXT("Allocate returns valid handle"), A.IsValid());
		TestEqual(TEXT("Offset is aligned"), Alloc.GetOffset(A) % 256, (uint64)0);
		TestTrue(TEXT("Size >= requested"), Alloc.GetSize(A) >= 4096);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Single allocate");

		Alloc.Free(A);
		TestFalse(TEXT("Handle invalidated after Free"), A.IsValid());
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Single free");
	}

	// --- Capacity restored after free (large alloc should fit again) ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(60ull << 20, 0);
		TestTrue(TEXT("Large alloc fits"), A.IsValid());
		Alloc.Free(A);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Large alloc/free");
	}

	// --- Out-of-memory returns invalid (does not crash) ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(128ull << 20, 0);
		TestFalse(TEXT("Oversized alloc rejected"), A.IsValid());
	}

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 2: Coalescing after free in mixed order
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Coalesce, "GpuTlsfAllocator.Coalesce",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Coalesce::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 16ull << 20;
	Config.DebugName = TEXT("CoalesceTest");
	Alloc.Initialize(Config);

	// Allocate three adjacent blocks.
	FGpuTlsfAllocation A = Alloc.Allocate(64 * 1024);
	FGpuTlsfAllocation B = Alloc.Allocate(64 * 1024);
	FGpuTlsfAllocation C = Alloc.Allocate(64 * 1024);
	TestTrue(TEXT("All three allocate"), A.IsValid() && B.IsValid() && C.IsValid());
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Three allocs");

	// Free middle, then ends — middle should coalesce on each side.
	Alloc.Free(B);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Free middle");
	Alloc.Free(A);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Free first");
	Alloc.Free(C);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Free last");

	// After all frees, free pool should equal total.
	const FGpuTlsfStats S = Alloc.GetStats();
	TestEqual(TEXT("Used bytes back to zero"), S.UsedBytes, (uint64)0);
	TestEqual(TEXT("Live allocations back to zero"), S.LiveAllocations, (uint32)0);
	TestEqual(TEXT("Free blocks collapsed to one"), S.FreeBlocks, (uint32)1);

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 3: Custom alignment
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Alignment, "GpuTlsfAllocator.Alignment",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Alignment::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 16ull << 20;
	Config.MinAlignmentLog2 = 4;	// 16-byte granularity.
	Alloc.Initialize(Config);

	// First, force the head to be misaligned for 64KB alignment by allocating a
	// small block, then request a 64KB-aligned chunk.
	FGpuTlsfAllocation Pad = Alloc.Allocate(48);	// Eats a small unaligned chunk.
	TestTrue(TEXT("Pad allocates"), Pad.IsValid());

	const uint32 BigAlign = 64 * 1024;
	FGpuTlsfAllocation Big = Alloc.Allocate(32 * 1024, BigAlign);
	TestTrue(TEXT("Aligned alloc succeeds"), Big.IsValid());
	TestEqual(TEXT("Offset honors alignment"),
		Alloc.GetOffset(Big) % BigAlign, (uint64)0);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Aligned alloc");

	Alloc.Free(Big);
	Alloc.Free(Pad);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Aligned cleanup");

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 4: Resize (shrink, in-place grow, relocate)
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Resize, "GpuTlsfAllocator.Resize",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Resize::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 16ull << 20;
	Alloc.Initialize(Config);

	TArray<FGpuTlsfCopyOp> Ops;

	// --- Shrink: should be in-place, no copy ops. ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(64 * 1024);
		const uint64 OriginalOffset = Alloc.GetOffset(A);

		Ops.Reset();
		TestTrue(TEXT("Shrink resize succeeds"), Alloc.Resize(A, 16 * 1024, Ops));
		TestEqual(TEXT("Shrink produces no copy ops"), Ops.Num(), 0);
		TestEqual(TEXT("Shrink keeps offset"), Alloc.GetOffset(A), OriginalOffset);
		TestTrue(TEXT("Shrink reduces size"), Alloc.GetSize(A) <= 32 * 1024);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Shrink");

		Alloc.Free(A);
	}

	// --- In-place grow into adjacent free space. ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(16 * 1024);
		const uint64 OriginalOffset = Alloc.GetOffset(A);

		Ops.Reset();
		TestTrue(TEXT("Grow resize succeeds"), Alloc.Resize(A, 64 * 1024, Ops));
		TestEqual(TEXT("In-place grow has no copy ops"), Ops.Num(), 0);
		TestEqual(TEXT("In-place grow keeps offset"), Alloc.GetOffset(A), OriginalOffset);
		TestTrue(TEXT("Size reflects new request"), Alloc.GetSize(A) >= 64 * 1024);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "In-place grow");

		Alloc.Free(A);
	}

	// --- Relocate: caller boxed in by a neighbor, has to move. ---
	{
		FGpuTlsfAllocation A = Alloc.Allocate(16 * 1024);
		FGpuTlsfAllocation Blocker = Alloc.Allocate(16 * 1024);
		(void)Blocker;
		const uint64 OriginalOffset = Alloc.GetOffset(A);

		Ops.Reset();
		TestTrue(TEXT("Relocate resize succeeds"), Alloc.Resize(A, 1ull << 20, Ops));
		TestEqual(TEXT("Relocate produces one copy op"), Ops.Num(), 1);
		TestEqual(TEXT("Copy op source matches old offset"), Ops[0].SrcOffset, OriginalOffset);
		TestEqual(TEXT("Copy op destination matches new offset"), Ops[0].DstOffset, Alloc.GetOffset(A));
		TestNotEqual(TEXT("Allocation moved"), Alloc.GetOffset(A), OriginalOffset);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Relocated (pre-commit)");

		// Commit moves: the old source slot should be released and coalesce
		// with surrounding free space.
		Alloc.CommitPendingMoves(Ops);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Committed");

		Alloc.Free(A);
		Alloc.Free(Blocker);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Cleanup after relocate");
	}

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 5: Defrag round-trip
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Defrag, "GpuTlsfAllocator.Defrag",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Defrag::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 64ull << 20;
	Alloc.Initialize(Config);

	// Fragment the pool: fill it with equal-sized blocks, then free every
	// other one. Block size is chosen so 256 allocations exactly tile the
	// 64 MiB pool — otherwise the unused tail dominates the free space and
	// ShouldDefragment's "largest-free < half-of-total-free" heuristic never
	// fires.
	constexpr int32  NumBlocks = 256;
	constexpr uint64 BlockSize = 256u * 1024u;	// 256 KiB each * 256 = 64 MiB pool.
	TArray<FGpuTlsfAllocation> Live;
	Live.Reserve(NumBlocks);
	for (int32 i = 0; i < NumBlocks; ++i)
	{
		Live.Add(Alloc.Allocate(BlockSize));
		TestTrue(TEXT("Fragmenting alloc succeeds"), Live.Last().IsValid());
	}
	for (int32 i = 1; i < NumBlocks; i += 2)
	{
		Alloc.Free(Live[i]);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Fragmented");

	const FGpuTlsfStats BeforeDefrag = Alloc.GetStats();
	TestTrue(TEXT("ShouldDefragment fires on fragmented pool"), Alloc.ShouldDefragment());

	// Build and commit a defrag plan.
	TArray<FGpuTlsfCopyOp> Ops;
	Alloc.BuildDefragPlan(Ops, /*MaxOps=*/32);
	TestTrue(TEXT("Defrag generates ops"), Ops.Num() > 0);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Defrag planned");

	// Every defrag op compacts a block toward a lower offset. Compaction relocates
	// in place, so the handle is stable: OldAllocation == Allocation. Callers do
	// not need to reconcile any stored handles (Live already holds valid handles).
	for (const FGpuTlsfCopyOp& Op : Ops)
	{
		TestTrue(TEXT("Op moves to lower offset"), Op.DstOffset < Op.SrcOffset);
		TestTrue(TEXT("Op has nonzero size"), Op.Size > 0);
		TestTrue(TEXT("Op has a valid allocation handle"), Op.Allocation.IsValid());
		TestEqual(TEXT("Defrag keeps the same handle (in-place relocate)"),
			Op.OldAllocation.BlockIndex, Op.Allocation.BlockIndex);
	}

	Alloc.CommitPendingMoves(Ops);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Defrag committed");

	const FGpuTlsfStats AfterDefrag = Alloc.GetStats();
	TestEqual(TEXT("Used bytes unchanged by defrag"),
		AfterDefrag.UsedBytes, BeforeDefrag.UsedBytes);
	TestTrue(TEXT("Largest free block improved"),
		AfterDefrag.LargestFreeBlock >= BeforeDefrag.LargestFreeBlock);

	// Cleanup.
	for (int32 i = 0; i < Live.Num(); i += 2)
	{
		Alloc.Free(Live[i]);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Cleanup after defrag");

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 6: Randomized stress
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Stress, "GpuTlsfAllocator.Stress",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Stress::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 128ull << 20;
	Config.MinAlignmentLog2 = 6;	// 64-byte granularity.
	Alloc.Initialize(Config);

	FRandomStream Rng(0xC0FFEE);
	TArray<FGpuTlsfAllocation> Live;
	Live.Reserve(2048);

	// Mixed workload: 70% alloc when small, 50/50 otherwise; occasional resize.
	constexpr int32 NumOps = 5000;
	constexpr int32 IntegrityEvery = 250;	// Full integrity walk is O(N); throttle it.

	int32 TotalAllocs = 0;
	int32 TotalFrees = 0;
	int32 TotalResizes = 0;

	for (int32 Op = 0; Op < NumOps; ++Op)
	{
		const float AllocBias = (Live.Num() < 64) ? 0.7f : 0.5f;
		const float Roll = Rng.GetFraction();

		if (Roll < AllocBias)
		{
			// Allocate. Mix of small / medium / large.
			const float SizeRoll = Rng.GetFraction();
			uint64 Size;
			if      (SizeRoll < 0.7f) Size = 64    + Rng.RandHelper(4 * 1024);
			else if (SizeRoll < 0.95f) Size = 16 * 1024 + Rng.RandHelper(256 * 1024);
			else                       Size = 1ull * 1024 * 1024 + Rng.RandHelper(4 * 1024 * 1024);

			const uint32 Align = (Rng.RandHelper(10) == 0) ? 4096 : 0;
			FGpuTlsfAllocation A = Alloc.Allocate(Size, Align);
			if (A.IsValid())
			{
				if (Align != 0)
				{
					TestEqual(TEXT("Stress: alignment honored"),
						Alloc.GetOffset(A) % Align, (uint64)0);
				}
				Live.Add(A);
				++TotalAllocs;
			}
		}
		else if (!Live.IsEmpty() && Rng.GetFraction() < 0.15f)
		{
			// Resize a random live allocation.
			const int32 Idx = Rng.RandHelper(Live.Num());
			TArray<FGpuTlsfCopyOp> Ops;
			const uint64 OldSize = Alloc.GetSize(Live[Idx]);
			const uint64 NewSize = FMath::Max<uint64>(64,
				OldSize + Rng.RandRange(-(int64)(OldSize/2), (int64)(OldSize/2)));
			if (Alloc.Resize(Live[Idx], NewSize, Ops))
			{
				if (Ops.Num() > 0)
				{
					Alloc.CommitPendingMoves(Ops);
				}
				++TotalResizes;
			}
		}
		else if (!Live.IsEmpty())
		{
			// Free a random live allocation (swap-remove).
			const int32 Idx = Rng.RandHelper(Live.Num());
			Alloc.Free(Live[Idx]);
			Live.RemoveAtSwap(Idx, 1, EAllowShrinking::No);
			++TotalFrees;
		}

		if ((Op + 1) % IntegrityEvery == 0)
		{
			if (!Alloc.CheckIntegrity())
			{
				AddError(FString::Printf(TEXT("Integrity failure at op %d (live=%d, allocs=%d, frees=%d, resizes=%d)"),
					Op, Live.Num(), TotalAllocs, TotalFrees, TotalResizes));
				return false;
			}
		}
	}

	// Final cleanup — free everything and check that the pool is whole again.
	for (FGpuTlsfAllocation& A : Live)
	{
		Alloc.Free(A);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Stress cleanup");

	const FGpuTlsfStats S = Alloc.GetStats();
	TestEqual(TEXT("Stress: used bytes back to zero"), S.UsedBytes, (uint64)0);
	TestEqual(TEXT("Stress: live allocations back to zero"), S.LiveAllocations, (uint32)0);
	TestEqual(TEXT("Stress: free pool collapses to single block"), S.FreeBlocks, (uint32)1);

	AddInfo(FString::Printf(TEXT("Stress completed: %d allocs, %d frees, %d resizes."),
		TotalAllocs, TotalFrees, TotalResizes));

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 7: Walker visits every block exactly once
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Walk, "GpuTlsfAllocator.Walk",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Walk::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 4ull << 20;
	Alloc.Initialize(Config);

	TArray<FGpuTlsfAllocation> Live;
	for (int32 i = 0; i < 16; ++i)
	{
		Live.Add(Alloc.Allocate(32 * 1024 + i * 1024, 0, TEXT("walk-tagged")));
	}
	for (int32 i = 0; i < 8; ++i)
	{
		Alloc.Free(Live[i * 2]);
	}

	uint64 SumSize = 0;
	uint64 LastOffsetEnd = 0;
	int32  NumBlocks = 0;
	bool   bOrderedAndContiguous = true;

	Alloc.Walk([&](uint64 Offset, uint64 Size, bool /*bUsed*/, const TCHAR* /*Tag*/)
	{
		if (Offset != LastOffsetEnd)
		{
			bOrderedAndContiguous = false;
		}
		SumSize += Size;
		LastOffsetEnd = Offset + Size;
		++NumBlocks;
	});

	TestTrue(TEXT("Walk visits blocks in contiguous order"), bOrderedAndContiguous);
	TestEqual(TEXT("Walk covers entire pool"), SumSize, (uint64)(4ull << 20));
	TestTrue(TEXT("Walk sees some blocks"), NumBlocks > 0);

	for (FGpuTlsfAllocation& A : Live)
	{
		if (A.IsValid()) Alloc.Free(A);
	}
	Alloc.Shutdown();
	return true;
}

// =============================================================================
// Test 8: Grow extends the range and preserves existing allocations
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Grow, "GpuTlsfAllocator.Grow",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Grow::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size             = 1ull << 20;	// 1 MiB pool.
	Config.MinAlignmentLog2 = 8;			// 256-byte granularity.
	Config.DebugName        = TEXT("GrowTest");
	Alloc.Initialize(Config);

	// Fill most of the pool and remember where each block landed.
	TArray<FGpuTlsfAllocation> Handles;
	TArray<uint64> Offsets;
	TArray<uint64> Sizes;
	for (int32 i = 0; i < 14; ++i)	// 14 * 64 KiB = 896 KiB of a 1 MiB pool.
	{
		FGpuTlsfAllocation A = Alloc.Allocate(64 * 1024);
		TestTrue(TEXT("Fill alloc succeeds"), A.IsValid());
		Handles.Add(A);
		Offsets.Add(Alloc.GetOffset(A));
		Sizes.Add(Alloc.GetSize(A));
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Filled");

	// A 1 MiB request can't fit in the ~128 KiB that's left — fails before growing.
	TestFalse(TEXT("Oversized alloc fails pre-grow"), Alloc.Allocate(1ull << 20).IsValid());

	const FGpuTlsfStats Before = Alloc.GetStats();

	// Grow to 4x. Existing allocations must keep their offsets and sizes.
	Alloc.Grow(4ull << 20);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Grow");

	for (int32 i = 0; i < Handles.Num(); ++i)
	{
		TestEqual(TEXT("Grow preserves offset"), Alloc.GetOffset(Handles[i]), Offsets[i]);
		TestEqual(TEXT("Grow preserves size"), Alloc.GetSize(Handles[i]), Sizes[i]);
	}

	const FGpuTlsfStats After = Alloc.GetStats();
	TestEqual(TEXT("Grow raises total to the new size"), After.TotalBytes, (uint64)(4ull << 20));
	TestEqual(TEXT("Grow leaves used bytes unchanged"), After.UsedBytes, Before.UsedBytes);
	TestTrue(TEXT("Grow adds free bytes"), After.FreeBytes > Before.FreeBytes);

	// The request that failed before now fits in the grown range.
	FGpuTlsfAllocation Big = Alloc.Allocate(1ull << 20);
	TestTrue(TEXT("Oversized alloc fits post-grow"), Big.IsValid());
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Alloc into grown space");

	Alloc.Free(Big);
	for (FGpuTlsfAllocation& A : Handles)
	{
		Alloc.Free(A);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Grow cleanup");
	const FGpuTlsfStats End = Alloc.GetStats();
	TestEqual(TEXT("All freed after grow"), End.UsedBytes, (uint64)0);
	TestEqual(TEXT("Free pool collapses to one block"), End.FreeBlocks, (uint32)1);

	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 9: Grow edge cases — no-op, trailing-free enlarge, trailing-allocated append
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_GrowEdgeCases, "GpuTlsfAllocator.GrowEdgeCases",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_GrowEdgeCases::RunTest(const FString&)
{
	// --- No-op: growing to <= the current size changes nothing. ---
	{
		FGpuTlsfAllocator Alloc;
		FGpuTlsfConfig Config;
		Config.Size = 1ull << 20;
		Alloc.Initialize(Config);

		const FGpuTlsfStats Before = Alloc.GetStats();
		Alloc.Grow(512ull << 10);	// Smaller than current.
		const FGpuTlsfStats After = Alloc.GetStats();
		TestEqual(TEXT("Shrinking Grow is a no-op"), After.TotalBytes, Before.TotalBytes);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "No-op grow");
		Alloc.Shutdown();
	}

	// --- Trailing free block: grow enlarges it rather than adding another. ---
	{
		FGpuTlsfAllocator Alloc;
		FGpuTlsfConfig Config;
		Config.Size = 1ull << 20;
		Alloc.Initialize(Config);

		const FGpuTlsfStats Before = Alloc.GetStats();
		TestEqual(TEXT("Fresh pool is a single free block"), Before.FreeBlocks, (uint32)1);

		Alloc.Grow(2ull << 20);
		const FGpuTlsfStats After = Alloc.GetStats();
		TestEqual(TEXT("Still one free block after enlarging the free tail"), After.FreeBlocks, (uint32)1);
		TestEqual(TEXT("Total doubled"), After.TotalBytes, (uint64)(2ull << 20));
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Grow trailing-free");
		Alloc.Shutdown();
	}

	// --- Trailing allocated block: grow appends a fresh, usable free block. ---
	{
		FGpuTlsfAllocator Alloc;
		FGpuTlsfConfig Config;
		Config.Size = 1ull << 20;
		Alloc.Initialize(Config);

		// Consume the whole pool so the last physical block is allocated.
		FGpuTlsfAllocation Whole = Alloc.Allocate(1ull << 20);
		TestTrue(TEXT("Whole-pool alloc succeeds"), Whole.IsValid());
		const uint64 WholeOffset = Alloc.GetOffset(Whole);
		TestEqual(TEXT("Pool is full"), Alloc.GetStats().FreeBytes, (uint64)0);

		Alloc.Grow(2ull << 20);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Grow trailing-allocated");
		TestEqual(TEXT("Existing allocation keeps its offset"), Alloc.GetOffset(Whole), WholeOffset);

		const FGpuTlsfStats After = Alloc.GetStats();
		TestEqual(TEXT("Appended exactly one free block"), After.FreeBlocks, (uint32)1);
		TestEqual(TEXT("Free space equals the grown delta"), After.FreeBytes, (uint64)(1ull << 20));

		FGpuTlsfAllocation B = Alloc.Allocate(512ull << 10);
		TestTrue(TEXT("Alloc into appended space succeeds"), B.IsValid());
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Use appended space");

		Alloc.Free(B);
		Alloc.Free(Whole);
		Alloc.Shutdown();
	}

	return true;
}

// =============================================================================
// Test 10: Defrag converges on an adversarial multi-size-class layout
//
// Builds [free N0][alloc N1][free N1][alloc N2]... where each hole is strictly
// smaller than the allocation above it (powers of 4 — the streaming mip-chain
// case). Left-compaction must still pack everything to the low end and coalesce
// into one trailing free block. Small MaxOps exercises the partial-plan /
// rebuild path across multiple commits.
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_DefragAdversarial, "GpuTlsfAllocator.DefragAdversarial",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_DefragAdversarial::RunTest(const FString&)
{
	// Spacer (freed → hole) / keeper (stays) pairs, keeper strictly larger than
	// the spacer below it. Powers of 4, mimicking a mip chain.
	const uint64 SpacerSizes[] = {  64ull << 10,  256ull << 10, 1ull << 20, 4ull << 20 };
	const uint64 KeeperSizes[] = { 256ull << 10, 1024ull << 10, 4ull << 20, 8ull << 20 };
	constexpr int32 NumPairs = UE_ARRAY_COUNT(SpacerSizes);

	// Size the pool to exactly the sum of all allocations so there is no dominant
	// trailing free block — the only free space is the interior holes.
	uint64 PoolSize = 0;
	for (int32 i = 0; i < NumPairs; ++i)
	{
		PoolSize += SpacerSizes[i] + KeeperSizes[i];
	}

	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.BaseAddress      = 0;
	Config.Size             = PoolSize;
	Config.MinAlignmentLog2 = 8;	// 256-byte granularity; every size above is a clean multiple.
	Config.DebugName        = TEXT("DefragAdversarial");
	Alloc.Initialize(Config);

	TArray<FGpuTlsfAllocation> Spacers;
	TArray<FGpuTlsfAllocation> Keepers;
	for (int32 i = 0; i < NumPairs; ++i)
	{
		Spacers.Add(Alloc.Allocate(SpacerSizes[i]));
		Keepers.Add(Alloc.Allocate(KeeperSizes[i]));
		TestTrue(TEXT("Adversarial fill allocates"), Spacers.Last().IsValid() && Keepers.Last().IsValid());
	}
	for (FGpuTlsfAllocation& S : Spacers)
	{
		Alloc.Free(S);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Adversarial fragmented");

	uint64 ExpectedUsed = 0;
	for (const FGpuTlsfAllocation& K : Keepers)
	{
		ExpectedUsed += Alloc.GetSize(K);
	}
	const FGpuTlsfStats Before = Alloc.GetStats();
	TestEqual(TEXT("Used bytes are all keepers"), Before.UsedBytes, ExpectedUsed);
	TestTrue(TEXT("Pool is meaningfully fragmented (many free blocks)"), Before.FreeBlocks >= (uint32)NumPairs);

	// Drive compaction to convergence with a deliberately small MaxOps so the
	// partial-plan path (and the post-commit chain rebuild) runs several times.
	int32 TotalOps       = 0;
	int32 FirstPlanOps   = -1;
	int32 Iterations     = 0;
	constexpr int32 MaxIterations = 64;	// Guard against a non-converging (stuck) defrag.
	for (;;)
	{
		TArray<FGpuTlsfCopyOp> Ops;
		Alloc.BuildDefragPlan(Ops, /*MaxOps=*/2);
		if (FirstPlanOps < 0)
		{
			FirstPlanOps = Ops.Num();
		}
		if (Ops.IsEmpty())
		{
			break;
		}
		for (const FGpuTlsfCopyOp& Op : Ops)
		{
			TestTrue(TEXT("Compaction op moves downward"), Op.DstOffset < Op.SrcOffset);
		}
		Alloc.CommitPendingMoves(Ops);
		GPU_TLSF_CHECK_INTEGRITY(Alloc, "Adversarial defrag step");
		TotalOps += Ops.Num();

		if (++Iterations > MaxIterations)
		{
			AddError(TEXT("Defrag did not converge — possible stuck state on the adversarial layout."));
			Alloc.Shutdown();
			return false;
		}
	}

	// Regression guard: the first plan must make progress on this layout.
	TestTrue(TEXT("First defrag plan makes forward progress"), FirstPlanOps > 0);
	TestTrue(TEXT("Compaction emitted at least one move overall"), TotalOps > 0);

	// Converged state: all free space is one trailing block, keepers preserved.
	const FGpuTlsfStats After = Alloc.GetStats();
	TestEqual(TEXT("Used bytes unchanged by defrag"), After.UsedBytes, Before.UsedBytes);
	TestEqual(TEXT("Free space coalesced into a single block"), After.FreeBlocks, (uint32)1);
	TestEqual(TEXT("Largest free block equals all free bytes"), After.LargestFreeBlock, After.FreeBytes);

	// Keepers are packed contiguously from the base, in their original order.
	uint64 WalkOffset = 0;
	for (int32 i = 0; i < Keepers.Num(); ++i)
	{
		TestTrue(TEXT("Keeper handle still valid after defrag"), Keepers[i].IsValid());
		TestEqual(TEXT("Keeper packed at running offset"), Alloc.GetOffset(Keepers[i]), WalkOffset);
		TestEqual(TEXT("Keeper size preserved"), Alloc.GetSize(Keepers[i]), KeeperSizes[i]);
		WalkOffset += Alloc.GetSize(Keepers[i]);
	}
	TestEqual(TEXT("Packed keepers end where used bytes end"), WalkOffset, After.UsedBytes);

	for (FGpuTlsfAllocation& K : Keepers)
	{
		Alloc.Free(K);
	}
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Adversarial cleanup");
	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test 11: Near-4-GiB pool — offset arithmetic must not overflow uint32
//
// The allocator is pure CPU metadata, so a ~4 GiB pool is cheap to instantiate.
// Covers the reviewer's specific worry: a pool laid out [small alloc][~4 GiB
// alloc][small free], free the head, then defrag — which must emit a single
// downward move of the huge block with source+size landing just under
// UINT32_MAX, with no wraparound anywhere.
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_Near4GiB, "GpuTlsfAllocator.Near4GiB",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_Near4GiB::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.BaseAddress      = 0;
	Config.Size             = (uint64)TNumericLimits<uint32>::Max();	// 4 GiB - 1, the addressing cap.
	Config.MinAlignmentLog2 = 8;	// 256-byte granularity.
	Config.DebugName        = TEXT("Near4GiB");
	Alloc.Initialize(Config);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Near4GiB initialize");

	const uint64 PoolSize  = Alloc.GetStats().TotalBytes;	// Rounded down to MinBlockSize.
	const uint64 HeadSize  = 256;
	const uint64 TailSize  = 4096;
	const uint64 HugeSize  = PoolSize - HeadSize - TailSize;	// Just under 4 GiB.

	FGpuTlsfAllocation Head = Alloc.Allocate(HeadSize);
	FGpuTlsfAllocation Huge = Alloc.Allocate(HugeSize);
	TestTrue(TEXT("Head + huge allocate"), Head.IsValid() && Huge.IsValid());
	TestTrue(TEXT("Huge allocation is genuinely near 4 GiB"), Alloc.GetSize(Huge) > (4ull << 30) - (1ull << 20));

	const uint64 HugeSrcOffset = Alloc.GetOffset(Huge);
	TestEqual(TEXT("Huge sits right after the head"), HugeSrcOffset, HeadSize);

	// Free the head → [free 256][alloc ~4 GiB][free 4096].
	Alloc.Free(Head);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Near4GiB head freed");

	// Compaction must slide the huge block down to the base in a single op.
	TArray<FGpuTlsfCopyOp> Ops;
	Alloc.BuildDefragPlan(Ops, /*MaxOps=*/16);
	TestEqual(TEXT("Exactly one compaction op"), Ops.Num(), 1);
	if (Ops.Num() == 1)
	{
		const FGpuTlsfCopyOp& Op = Ops[0];
		TestEqual(TEXT("Destination is the base"), Op.DstOffset, (uint64)0);
		TestEqual(TEXT("Source is the huge block's offset"), Op.SrcOffset, HugeSrcOffset);
		TestTrue(TEXT("Move is downward"), Op.DstOffset < Op.SrcOffset);
		TestEqual(TEXT("Op size is the huge block"), Op.Size, Alloc.GetSize(Huge));
		// The overflow-prone endpoint: source end must fit in uint32 with no wrap.
		TestTrue(TEXT("Source end fits in uint32"),
			Op.SrcOffset <= (uint64)TNumericLimits<uint32>::Max() - Op.Size);
	}

	Alloc.CommitPendingMoves(Ops);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Near4GiB committed");

	// Huge now at the base; a single trailing free block covers head+tail; the
	// physical chain still sums to the whole pool with no wraparound.
	TestEqual(TEXT("Huge relocated to base"), Alloc.GetOffset(Huge), (uint64)0);
	const FGpuTlsfStats After = Alloc.GetStats();
	TestEqual(TEXT("Free space is one block"), After.FreeBlocks, (uint32)1);
	TestEqual(TEXT("Free bytes are the reclaimed head + tail"), After.FreeBytes, HeadSize + TailSize);

	uint64 WalkSum = 0;
	uint64 LastEnd = 0;
	bool bContiguous = true;
	Alloc.Walk([&](uint64 Offset, uint64 Size, bool /*bUsed*/, const TCHAR* /*Tag*/)
	{
		if (Offset != LastEnd)
		{
			bContiguous = false;
		}
		WalkSum += Size;
		LastEnd = Offset + Size;	// uint64: no wrap even at the 4 GiB boundary.
	});
	TestTrue(TEXT("Chain stays contiguous across the 4 GiB boundary"), bContiguous);
	TestEqual(TEXT("Chain covers the whole pool"), WalkSum, PoolSize);
	TestEqual(TEXT("Chain ends exactly at the pool top"), LastEnd, PoolSize);

	Alloc.Free(Huge);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "Near4GiB cleanup");
	Alloc.Shutdown();
	return true;
}


// =============================================================================
// Test: GetUsedEndOffset follows the highest live allocation
// =============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfAllocator_UsedEnd, "GpuTlsfAllocator.UsedEnd",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfAllocator_UsedEnd::RunTest(const FString&)
{
	FGpuTlsfAllocator Alloc;
	FGpuTlsfConfig Config;
	Config.Size = 1ull << 20;
	Config.MinAlignmentLog2 = 6;
	Alloc.Initialize(Config);

	TestEqual(TEXT("Nothing is used in a new pool"), Alloc.GetUsedEndOffset(), (uint64)0);

	// A fresh pool hands out ascending offsets, so C is the highest allocation.
	FGpuTlsfAllocation A = Alloc.Allocate(1024);
	FGpuTlsfAllocation B = Alloc.Allocate(4096);
	FGpuTlsfAllocation C = Alloc.Allocate(256);
	const uint64 EndOfB = Alloc.GetOffset(B) + Alloc.GetSize(B);
	const uint64 EndOfC = Alloc.GetOffset(C) + Alloc.GetSize(C);
	TestEqual(TEXT("The used end is the end of the highest allocation"), Alloc.GetUsedEndOffset(), EndOfC);

	Alloc.Free(A);
	TestEqual(TEXT("A hole below the highest allocation leaves the used end alone"), Alloc.GetUsedEndOffset(), EndOfC);

	Alloc.Free(C);
	TestEqual(TEXT("Freeing the highest allocation drops the used end to the next one down"), Alloc.GetUsedEndOffset(), EndOfB);

	Alloc.Grow(2ull << 20);
	TestEqual(TEXT("Growing the pool leaves the used end alone"), Alloc.GetUsedEndOffset(), EndOfB);

	// With the pool full the last block is live, and growing appends a new last block.
	const FGpuTlsfStats Stats = Alloc.GetStats();
	FGpuTlsfAllocation Front = Alloc.Allocate(1024);
	FGpuTlsfAllocation Tail = Alloc.Allocate(Stats.FreeBytes - 1024);
	TestTrue(TEXT("The pool can be filled"), Front.IsValid() && Tail.IsValid());
	TestEqual(TEXT("A full pool is used up to its end"), Alloc.GetUsedEndOffset(), Stats.TotalBytes);
	Alloc.Grow(4ull << 20);
	TestEqual(TEXT("Growing a full pool leaves the used end alone"), Alloc.GetUsedEndOffset(), Stats.TotalBytes);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "UsedEnd grow");

	Alloc.Free(Tail);
	TestEqual(TEXT("Freeing the tail merges it with the grown space"), Alloc.GetUsedEndOffset(), EndOfB);
	Alloc.Free(Front);
	Alloc.Free(B);
	TestEqual(TEXT("Nothing is used after everything is freed"), Alloc.GetUsedEndOffset(), (uint64)0);
	GPU_TLSF_CHECK_INTEGRITY(Alloc, "UsedEnd cleanup");
	Alloc.Shutdown();
	return true;
}

#endif	// WITH_DEV_AUTOMATION_TESTS
