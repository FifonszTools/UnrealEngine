// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "SpanAllocator.h"
#include "SpanAllocatorStatsRegistry.h"
#include "TestHarness.h"

TEST_CASE("RenderCore::SpanAllocator::ReusesLowestFreedOffset", "[RenderCore][SpanAllocator]")
{
	FSpanAllocator Allocator;
	CHECK(Allocator.Allocate() == 0);
	CHECK(Allocator.Allocate() == 1);
	CHECK(Allocator.Allocate() == 2);

	Allocator.Free(1);
	Allocator.Free(0);

	CHECK(Allocator.Allocate() == 0);
	CHECK(Allocator.Allocate() == 1);
	CHECK(Allocator.Allocate() == 3);
	CHECK(Allocator.GetSparselyAllocatedSize() == 4);
}

TEST_CASE("RenderCore::SpanAllocator::MergesAdjacentFreedSpans", "[RenderCore][SpanAllocator]")
{
	FSpanAllocator Allocator;
	const int32 First = Allocator.Allocate(4);
	const int32 Second = Allocator.Allocate(4);
	const int32 Third = Allocator.Allocate(4);

	Allocator.Free(Second, 4);
	Allocator.Free(First, 4);

	// Fits only when the two freed spans are merged into one
	CHECK(Allocator.Allocate(8) == First);
	CHECK(Allocator.GetMaxSize() == Third + 4);
}

TEST_CASE("RenderCore::SpanAllocator::TrailingFreeShrinksMaxSize", "[RenderCore][SpanAllocator]")
{
	for (const bool bGrowOnly : { false, true })
	{
		FSpanAllocator Allocator(bGrowOnly);
		Allocator.Allocate(4);
		Allocator.Allocate(4);
		const int32 Last = Allocator.Allocate(4);

		Allocator.Free(Last, 4);
		Allocator.Consolidate();

		CHECK(Allocator.GetMaxSize() == (bGrowOnly ? 12 : 8));
		CHECK(Allocator.GetNumFreeSpans() == 0);
		CHECK(Allocator.Allocate(4) == Last);
	}
}

TEST_CASE("RenderCore::SpanAllocator::StatsMergePendingFrees", "[RenderCore][SpanAllocator]")
{
	FSpanAllocator Allocator;
	const int32 First = Allocator.Allocate(4);
	const int32 Middle = Allocator.Allocate(4);
	Allocator.Allocate(4);

	Allocator.Free(Middle, 4);
	Allocator.Free(First, 4);

	const FSpanAllocatorStats Stats = Allocator.GetStats();
	CHECK(Stats.AllocatedCount == 4);
	CHECK(Stats.CurrentMaxSize == 12);
	CHECK(Stats.FreeCount == 8);
	CHECK(Stats.NumPendingFreeSpans == 2);
	CHECK(Stats.NumFreeSpans == 1);
	CHECK(Stats.LargestFreeSpan == 8);
}

#if SPAN_ALLOCATOR_STATS

TEST_CASE("RenderCore::SpanAllocator::RegistryTracksAllocatorLifetime", "[RenderCore][SpanAllocator]")
{
	const FString NameFilter = TEXT("SpanAllocatorTests.Registered");
	const bool bPrimaryOnly = true;
	FSpanAllocatorStatsRegistry& Registry = FSpanAllocatorStatsRegistry::Get();
	TArray<FSpanAllocatorStatsRegistry::FEntry> Entries;

	{
		FSpanAllocator Allocator;
		Allocator.RegisterForStats(FName(*NameFilter), 16 /*InBytesPerElement*/);

		Registry.GetSnapshot(NameFilter, bPrimaryOnly, Entries);
		REQUIRE(Entries.Num() == 1);
		CHECK(Entries[0].Owner == &Allocator);
		CHECK(Entries[0].BytesPerElement == 16);
	}

	Registry.GetSnapshot(NameFilter, bPrimaryOnly, Entries);
	CHECK(Entries.IsEmpty());
}

#endif // SPAN_ALLOCATOR_STATS

#endif // WITH_LOW_LEVEL_TESTS
