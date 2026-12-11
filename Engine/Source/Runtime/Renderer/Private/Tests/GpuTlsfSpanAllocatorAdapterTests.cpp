// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "GpuTlsfSpanAllocatorAdapter.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGpuTlsfSpanAllocatorAdapterDeferredFreeTest,
	"System.Renderer.GpuTlsfSpanAllocatorAdapter.DeferredFree",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FGpuTlsfSpanAllocatorAdapterDeferredFreeTest::RunTest(const FString& Parameters)
{
	const bool bGrowOnly = false;
	FGpuTlsfSpanAllocatorAdapter Allocator(bGrowOnly, 1024);

	const int32 A = Allocator.Allocate(64);
	const int32 B = Allocator.Allocate(64);
	const int32 C = Allocator.Allocate(64);
	Allocator.Free(B, 64);
	Allocator.Consolidate();
	Allocator.Free(A, 64);
	TestEqual(TEXT("A freed span is pending"), Allocator.GetNumPendingFreeSpans(), 1);
	TestEqual(TEXT("A pending span is not counted as allocated"), Allocator.GetSparselyAllocatedSize(), 64);

	const int32 D = Allocator.Allocate(64);
	TestEqual(TEXT("A free span below the high-water is used before pending spans"), D, B);
	TestEqual(TEXT("The pending span stays pending"), Allocator.GetNumPendingFreeSpans(), 1);

	const int32 E = Allocator.Allocate(64);
	TestEqual(TEXT("A pending span is reused before the high-water grows"), E, A);
	TestEqual(TEXT("The high-water stays at the live spans"), Allocator.GetMaxSize(), C + 64);

	// Churn with a small live set must not grow the high-water with the number of frees.
	FGpuTlsfSpanAllocatorAdapter ChurnAllocator(bGrowOnly, 1024);
	TArray<int32> Live;
	Live.Reserve(8);
	for (int32 Index = 0; Index < 8; ++Index)
	{
		Live.Add(ChurnAllocator.Allocate(1));
	}

	for (int32 Iteration = 0; Iteration < 4096; ++Iteration)
	{
		const int32 Slot = Iteration % Live.Num();
		ChurnAllocator.Free(Live[Slot], 1);
		Live[Slot] = ChurnAllocator.Allocate(1);
	}

	TestTrue(TEXT("Churn keeps the high-water near the live set"), ChurnAllocator.GetMaxSize() <= 16);

	// Released pending spans that still don't fit fall through to growth.
	FGpuTlsfSpanAllocatorAdapter GrowAllocator(bGrowOnly, 1024);
	const int32 Small = GrowAllocator.Allocate(512);
	GrowAllocator.Free(Small, 512);
	const int32 Large = GrowAllocator.Allocate(2048);
	TestTrue(TEXT("An allocation larger than the pool grows it after releasing pending spans"), Large >= 0);
	TestEqual(TEXT("Growth released the pending spans"), GrowAllocator.GetNumPendingFreeSpans(), 0);

	FGpuTlsfSpanAllocatorAdapter FullAllocator(bGrowOnly, 1024);
	const int32 Whole = FullAllocator.Allocate(1024);
	FullAllocator.Free(Whole, 1024);
	const int32 Reused = FullAllocator.Allocate(1024);
	TestEqual(TEXT("A full pool reuses pending spans before it grows"), Reused, Whole);

	// The cases below are FSpanAllocator behavior that callers of the adapter depend on.
	FGpuTlsfSpanAllocatorAdapter HoleAllocator(bGrowOnly, 1024);
	TestEqual(TEXT("An unused allocator has no free spans"), HoleAllocator.GetNumFreeSpans(), 0);
	const int32 Low = HoleAllocator.Allocate(16);
	const int32 Middle = HoleAllocator.Allocate(16);
	const int32 High = HoleAllocator.Allocate(16);
	HoleAllocator.Consolidate();
	TestEqual(TEXT("The unused pool above the live spans is not a free span"), HoleAllocator.GetNumFreeSpans(), 0);
	HoleAllocator.Free(Middle, 16);
	HoleAllocator.Consolidate();
	TestEqual(TEXT("A hole between live spans is a free span"), HoleAllocator.GetNumFreeSpans(), 1);
	HoleAllocator.Free(High, 16);
	HoleAllocator.Consolidate();
	TestEqual(TEXT("A hole that reaches the unused pool is not a free span"), HoleAllocator.GetNumFreeSpans(), 0);

	const int32 Empty = HoleAllocator.Allocate(0);
	TestTrue(TEXT("An empty span gets an offset"), Empty >= 0);
	HoleAllocator.Free(Low, 0);
	HoleAllocator.Consolidate();
	TestEqual(TEXT("Freeing an empty span leaves the live span at the same offset alone"), HoleAllocator.GetSparselyAllocatedSize(), 16);
	TestEqual(TEXT("Allocating an empty span reserves nothing"), HoleAllocator.GetMaxSize(), Low + 16);

	FGpuTlsfSpanAllocatorAdapter TinyAllocator(bGrowOnly, 1);
	const int32 First = TinyAllocator.Allocate(1);
	const int32 Second = TinyAllocator.Allocate(1);
	TestTrue(TEXT("A pool configured below the allocator's minimum still allocates"), First >= 0 && Second >= 0 && First != Second);
	return true;
}

#endif
