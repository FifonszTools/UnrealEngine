// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Optional.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TracingProvider.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

#include <atomic>

// The span pool's free and export lists.

namespace UE::Online::Trace
{

namespace
{
	/** The slot that holds Span, which the test requires. */
	uint32 GetSlotIndex(TestUtils::FScopedPoolProvider& Provider, const FOwnedSpan& Span)
	{
		return Provider.RequireSlot(Span.GetContext()).SlotIndex;
	}
}

TEST_CASE("Span pool lists - the free and export heads are lock-free atomics, each alone on a cache line", "[OnlineTracing][SpanPool][Lists]")
{
	TestUtils::FScopedPoolProvider Provider;
	const FSpanPool& Pool = Provider.GetPool();
	const UPTRINT Free = reinterpret_cast<UPTRINT>(FSpanPoolTestAccess::GetFreeHead(Pool));
	const UPTRINT Export = reinterpret_cast<UPTRINT>(FSpanPoolTestAccess::GetExportHead(Pool));
	const UPTRINT After = reinterpret_cast<UPTRINT>(FSpanPoolTestAccess::GetAfterExportHead(Pool));
	CHECK(Free % PLATFORM_CACHE_LINE_SIZE == 0);
	CHECK(Export % PLATFORM_CACHE_LINE_SIZE == 0);
	CHECK(After % PLATFORM_CACHE_LINE_SIZE == 0);
	CHECK(Export - Free == PLATFORM_CACHE_LINE_SIZE);
	CHECK(After - Export == PLATFORM_CACHE_LINE_SIZE);
}

TEST_CASE("Span pool lists - the free list holds every slot at first, hands each out once in order, then none", "[OnlineTracing][SpanPool][Lists]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 3);
	const FSpanPool& Pool = Provider.GetPool();
	CHECK(FSpanPoolTestAccess::GetFreeList(Pool) == TArray<uint32>({ 0, 1, 2 }));
	const uint64 TagBefore = FSpanPoolTestAccess::GetFreeTag(Pool);

	FOwnedSpan First = StartSpan(OnlineTracingTestScope, "Lists.First", { .Parent = FSpanParent::Root() });
	FOwnedSpan Second = StartSpan(OnlineTracingTestScope, "Lists.Second", { .Parent = FSpanParent::Root() });
	FOwnedSpan Third = StartSpan(OnlineTracingTestScope, "Lists.Third", { .Parent = FSpanParent::Root() });
	CHECK(GetSlotIndex(Provider, First) == 0);
	CHECK(GetSlotIndex(Provider, Second) == 1);
	CHECK(GetSlotIndex(Provider, Third) == 2);
	CHECK(FSpanPoolTestAccess::GetFreeList(Pool).IsEmpty());
	// Every pop bumps the tag.
	CHECK(FSpanPoolTestAccess::GetFreeTag(Pool) == TagBefore + 3);

	const FOwnedSpan NoRoom = StartSpan(OnlineTracingTestScope, "Lists.NoRoom", { .Parent = FSpanParent::Root() });
	CHECK_FALSE(NoRoom.IsRecording());
	CHECK(Provider.Get().GetNumDroppedSpans() == 1);
	CHECK(FSpanPoolTestAccess::GetFreeTag(Pool) == TagBefore + 3);
	First.End();
	Second.End();
	Third.End();
}

TEST_CASE("Span pool lists - End() pushes its slot onto the export list once, the last to end first, and only a push onto an empty list wakes", "[OnlineTracing][SpanPool][Lists]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 4);
	FSpanPool& Pool = Provider.GetPool();
	int32 NumWakes = 0;
	Pool.SetWakeHook([&NumWakes]() { ++NumWakes; });
	CHECK(FSpanPoolTestAccess::GetExportList(Pool).IsEmpty());

	FOwnedSpan First = StartSpan(OnlineTracingTestScope, "Lists.First", { .Parent = FSpanParent::Root() });
	FOwnedSpan Second = StartSpan(OnlineTracingTestScope, "Lists.Second", { .Parent = FSpanParent::Root() });
	FOwnedSpan Third = StartSpan(OnlineTracingTestScope, "Lists.Third", { .Parent = FSpanParent::Root() });
	const FSpanHandle SecondHandle = Second.GetHandle();
	CHECK(NumWakes == 0);
	Second.End();
	CHECK(NumWakes == 1);
	First.End();
	Third.End();
	SecondHandle.End();
	CHECK(NumWakes == 1);
	CHECK(FSpanPoolTestAccess::GetExportList(Pool) == TArray<uint32>({ 2, 0, 1 }));
	CHECK(Pool.GetNumPendingSpans() == 3);
	CHECK(Pool.GetNumLiveSpans() == 0);
	Pool.SetWakeHook(nullptr);
}

TEST_CASE("Span pool lists - spans ended on several threads at once are each pushed onto the export list once", "[OnlineTracing][SpanPool][Lists][Threads]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("This platform runs no other threads.");
	}
	constexpr int32 NumThreads = 8;
	constexpr int32 NumSpansPerThread = 64;
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ NumThreads * NumSpansPerThread);
	FSpanPool& Pool = Provider.GetPool();
	std::atomic<int32> NumWakes = 0;
	std::atomic<int32> NumNotRecorded = 0;
	Pool.SetWakeHook([&NumWakes]() { NumWakes.fetch_add(1); });
	TestUtils::FStartBarrier Barrier(NumThreads);
	{
		TArray<TestUtils::FJoinedThread> Threads;
		for (int32 ThreadIndex = 0; ThreadIndex < NumThreads; ++ThreadIndex)
		{
			Threads.Emplace([&Barrier, &NumNotRecorded]()
			{
				Barrier.Arrive();
				for (int32 Index = 0; Index < NumSpansPerThread; ++Index)
				{
					FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Lists.Threads", { .Parent = FSpanParent::Root() });
					if (!Span.IsRecording())
					{
						NumNotRecorded.fetch_add(1);
					}
				}
			});
		}
		for (TestUtils::FJoinedThread& Thread : Threads)
		{
			Thread.Join();
		}
	}
	REQUIRE(Barrier.AllArrived());
	CHECK(NumNotRecorded.load() == 0);
	const TArray<uint32> Exported = FSpanPoolTestAccess::GetExportList(Pool);
	CHECK(Exported.Num() == NumThreads * NumSpansPerThread);
	CHECK(TSet<uint32>(Exported).Num() == NumThreads * NumSpansPerThread);
	CHECK(NumWakes.load() == 1);
	CHECK(Pool.GetNumPendingSpans() == static_cast<uint32>(NumThreads * NumSpansPerThread));
	CHECK(FSpanPoolTestAccess::GetFreeList(Pool).IsEmpty());
	Pool.SetWakeHook(nullptr);
}

TEST_CASE("Span pool lists - the free list's tag is wider than 32 bits, so it carries on past them rather than wrapping", "[OnlineTracing][SpanPool][Lists]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 2);
	FSpanPool& Pool = Provider.GetPool();
	constexpr uint64 Tag = (uint64(1) << 32) - 1;
	FSpanPoolTestAccess::SetFreeTag(Pool, Tag);
	{
		FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Lists.WideTag", { .Parent = FSpanParent::Root() });
		REQUIRE(Span.IsRecording());
		CHECK(FSpanPoolTestAccess::GetFreeTag(Pool) == Tag + 1);
		CHECK(FSpanPoolTestAccess::GetFreeList(Pool) == TArray<uint32>({ 1 }));
	}
	CHECK(Provider.Pump() == 1);
	CHECK(FSpanPoolTestAccess::GetFreeTag(Pool) == Tag + 2);
	CHECK(FSpanPoolTestAccess::GetFreeList(Pool).Num() == 2);
}
} // UE::Online::Trace
