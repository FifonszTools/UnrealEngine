// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Online/Trace/OnlineTracingMacros.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TraceIds.h"
#include "Online/Trace/TracingProvider.h"
#include "CountingMalloc.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

// DescribeSlot: a pool slot as text, for debugging.

namespace UE::Online::Trace
{

#if !UE_BUILD_SHIPPING

TEST_CASE("Span pool - DescribeSlot gives the slot's state, generation and lowercase hex ids, its names and status, and its attributes and events with their values, a Sensitive one hidden", "[OnlineTracing][SpanPool][DescribeSlot]")
{
	TestUtils::FScopedPoolProvider Provider;
	const FSpanContext Parent = TestUtils::MakeContext(0xAB, ETraceFlags::Sampled);
	FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Describe.Span", { .Kind = ESpanKind::Client, .Parent = Parent });
	UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Count, -12);
	UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Flag, true);
	UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Ratio, 0.5);
	UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Label, "text");
	UE_ONLINE_TRACE_ADD_EVENT(Span, "describe.event", TestAttributes::Count, 3, TestAttributes::Flag, false);
	UE_ONLINE_TRACE_ADD_EVENT(Span, "describe.empty");
	UE_ONLINE_TRACE_SET_ERROR(Span, "describe.failed");
	const FSpanSnapshot Slot = Provider.RequireSlot(Span.GetContext());

	const FString Text = Provider.Get().DescribeSlot(Slot.SlotIndex);
	CAPTURE(Text);
	const FString TraceHex = LexToString(Parent.GetTraceId());
	REQUIRE(TraceHex == TraceHex.ToLower());
	CHECK(TraceHex.StartsWith(TEXT("ab"), ESearchCase::CaseSensitive));
	CHECK_FALSE(Text.Contains(TEXT("text"), ESearchCase::CaseSensitive));
	for (const FString& Expected : {
		FString::Printf(TEXT("Slot=[%u]"), Slot.SlotIndex),
		FString(TEXT("State=[Building]")),
		FString(TEXT("Generation=[1]")),
		TEXT("TraceId=[") + TraceHex + TEXT("]"),
		TEXT("SpanId=[") + LexToString(Span.GetContext().GetSpanId()) + TEXT("]"),
		TEXT("ParentSpanId=[") + LexToString(Parent.GetSpanId()) + TEXT("]"),
		FString(TEXT("Sampled=[true]")),
		FString(TEXT("Scope=[OnlineTracing.Test]")),
		FString(TEXT("Name=[Describe.Span]")),
		FString(TEXT("Kind=[Client]")),
		FString(TEXT("Status=[Error]")),
		FString(TEXT("ErrorCode=[describe.failed]")),
		// A Pii value prints, since the text is treated as holding personal data; a Sensitive one shows only its size.
		FString(TEXT("Attributes=[test.count=-12, test.flag=true, test.ratio=0.5, test.label=<sensitive, 4 bytes>]")),
		FString(TEXT("Events=[describe.event{test.count=3, test.flag=false}, describe.empty{}]")),
		FString(TEXT("Dropped=[Attributes 0, Events 0]")),
		FString(TEXT("Truncated=[0]")) })
	{
		CAPTURE(Expected);
		CHECK(Text.Contains(Expected, ESearchCase::CaseSensitive));
	}
	Span.End();
	CHECK(Provider.Get().DescribeSlot(Slot.SlotIndex).Contains(TEXT("State=[Ended]"), ESearchCase::CaseSensitive));
}

TEST_CASE("Span pool - DescribeSlot scrubs its copy of the slot, so no block it frees holds a value", "[OnlineTracing][SpanPool][DescribeSlot][Privacy]")
{
#if PLATFORM_USES_FIXED_GMalloc_CLASS
	SKIP("The counting proxy cannot be installed in front of a fixed allocator.");
#else
	if (!TestUtils::FCountingMalloc::CanSizeBlocks())
	{
		SKIP("This allocator gives no block's size, so a freed block cannot be scanned.");
	}
	TestUtils::FScopedPoolProvider Provider;
	FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Describe.Scrubbed", { .Parent = FSpanParent::Root() });
	static constexpr ANSICHAR Needle[] = "NeedleDescribe7";
	UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Label, Needle);
	const FSpanSnapshot Slot = Provider.RequireSlot(Span.GetContext());
	TestUtils::FCountingMalloc::ArmFreedScan(Needle, UE_ARRAY_COUNT(Needle) - 1);
	const FString Text = Provider.Get().DescribeSlot(Slot.SlotIndex);
	TestUtils::FCountingMalloc::DisarmFreedScan();
	CAPTURE(Text);
	CHECK(TestUtils::FCountingMalloc::GetNumFreedScanned() > 0);
	CHECK(TestUtils::FCountingMalloc::GetNumFreedUnscanned() == 0);
	CHECK(TestUtils::FCountingMalloc::GetNumNeedleHits() == 0);
	CHECK_FALSE(Text.Contains(TEXT("NeedleDescribe7")));
	Span.End();
#endif
}

TEST_CASE("Span pool - DescribeSlot gives a free slot's state and generation, and says when an index is beyond the slots", "[OnlineTracing][SpanPool][DescribeSlot]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 2);
	const FString Free = Provider.Get().DescribeSlot(1);
	CHECK(Free.Contains(TEXT("Slot=[1]"), ESearchCase::CaseSensitive));
	CHECK(Free.Contains(TEXT("State=[Free]"), ESearchCase::CaseSensitive));
	CHECK(Free.Contains(TEXT("Generation=[1]"), ESearchCase::CaseSensitive));
	const FString Beyond = Provider.Get().DescribeSlot(2);
	CHECK(Beyond.Contains(TEXT("Slot=[2]"), ESearchCase::CaseSensitive));
	CHECK(Beyond.Contains(TEXT("NumSlots=[2]"), ESearchCase::CaseSensitive));
	CHECK_FALSE(Beyond.Contains(TEXT("State="), ESearchCase::CaseSensitive));
}

#if UE_ONLINE_TRACING_TEST_SEAMS
TEST_CASE("Span pool - DescribeSlot during a claim, before the span is published, gives the slot as Free and none of the claimer's ids", "[OnlineTracing][SpanPool][DescribeSlot]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 1);
	FSpanPool& Pool = Provider.GetPool();
	const FSpanContext Parent = TestUtils::MakeContext(0xAB, ETraceFlags::Sampled);
	FString Text;
	FSpanSnapshot Copied;
	bool bFired = false;
	Pool.SetFaultHook([&Provider, &Pool, &Text, &Copied, &bFired](const FSpanPool::EFaultPoint Point, uint32)
	{
		if (Point == FSpanPool::EFaultPoint::BeforePublish && !bFired)
		{
			bFired = true;
			Text = Provider.Get().DescribeSlot(0);
			Pool.CopySlot(0, Copied);
		}
	});
	FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Describe.Claiming", { .Parent = Parent });
	Pool.SetFaultHook(nullptr);
	REQUIRE(bFired);
	REQUIRE(Span.IsRecording());
	CAPTURE(Text);
	CHECK(Text.Contains(TEXT("State=[Free]"), ESearchCase::CaseSensitive));
	CHECK_FALSE(Text.Contains(LexToString(Parent.GetTraceId()), ESearchCase::CaseSensitive));
	CHECK(Copied.State == ESpanSlotState::Free);
	CHECK(Copied.Generation == 1);
	CHECK_FALSE(Copied.TraceId.IsValid());
	CHECK_FALSE(Copied.SpanId.IsValid());
	CHECK_FALSE(Copied.Name.IsValid());
	Span.End();
}
#endif

#endif

} // UE::Online::Trace
