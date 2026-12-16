// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Online/Trace/OnlineTracingMacros.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TracingProvider.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

// The pool's guards, each shown through the fault seam: the slot changes between a call's advisory check and its lock.

namespace UE::Online::Trace
{

#if UE_ONLINE_TRACING_TEST_SEAMS

namespace
{
	using EFaultPoint = FSpanPool::EFaultPoint;

	/** The writes the guards protect, each through a handle. */
	enum class EWrite : uint8
	{
		Attribute,
		Event,
		Status,
		End,
	};

	const TCHAR* LexToString(const EWrite Write)
	{
		switch (Write)
		{
		case EWrite::Attribute:
			return TEXT("Attribute");
		case EWrite::Event:
			return TEXT("Event");
		case EWrite::Status:
			return TEXT("Status");
		case EWrite::End:
			return TEXT("End");
		default:
			return TEXT("Unknown");
		}
	}

	void Write(const FSpanHandle& Handle, const EWrite Kind)
	{
		switch (Kind)
		{
		case EWrite::Attribute:
			UE_ONLINE_TRACE_SET_ATTR(Handle, TestAttributes::Count, 7);
			break;
		case EWrite::Event:
			UE_ONLINE_TRACE_ADD_EVENT(Handle, "guard.event");
			break;
		case EWrite::Status:
			UE_ONLINE_TRACE_SET_ERROR(Handle, "guard.error");
			break;
		case EWrite::End:
			Handle.End();
			break;
		default:
			break;
		}
	}

	/** Runs a hook once, at the first call at Point; calls the hook makes itself are let through. */
	struct FOnceAt
	{
		FOnceAt(FSpanPool& InPool, const EFaultPoint InPoint, TFunction<void()>&& InFault)
			: Pool(InPool)
		{
			Pool.SetFaultHook([this, InPoint, Fault = MoveTemp(InFault)](const EFaultPoint Point, uint32)
			{
				if (Point == InPoint && !bFired)
				{
					bFired = true;
					Fault();
				}
			});
		}

		~FOnceAt()
		{
			Pool.SetFaultHook(nullptr);
		}

		FSpanPool& Pool;
		bool bFired = false;
	};
}

TEST_CASE("Span pool guards - a write whose slot was ended, drained and claimed again before its lock is refused by the generation check", "[OnlineTracing][SpanPool][Guards]")
{
	for (const EWrite Kind : { EWrite::Attribute, EWrite::Event, EWrite::Status, EWrite::End })
	{
		CAPTURE(LexToString(Kind));
		TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 1);
		FOwnedSpan Old = StartSpan(OnlineTracingTestScope, "Guard.Old", { .Parent = FSpanParent::Root() });
		const FSpanHandle OldHandle = Old.GetHandle();
		FOwnedSpan New;
		{
			FOnceAt Fault(Provider.GetPool(), EFaultPoint::BeforeRecordLock, [&Provider, &OldHandle, &New]()
			{
				OldHandle.End();
				REQUIRE(Provider.Pump() == 1);
				New = StartSpan(OnlineTracingTestScope, "Guard.New", { .Parent = FSpanParent::Root() });
			});
			Write(OldHandle, Kind);
			CHECK(Fault.bFired);
		}
		REQUIRE(New.IsRecording());
		const FSpanSnapshot Slot = Provider.RequireSlot(New.GetContext());
		CHECK(Slot.Generation == 2);
		CHECK(Slot.State == ESpanSlotState::Building);
		CHECK(Slot.Attributes.IsEmpty());
		CHECK(Slot.Events.IsEmpty());
		CHECK(Slot.Status == ESpanStatus::Unset);
		New.End();
		Old.End();
	}
}

TEST_CASE("Span pool guards - a write whose span ended before its lock is refused by the state check, and an end pushes its slot once", "[OnlineTracing][SpanPool][Guards]")
{
	for (const EWrite Kind : { EWrite::Attribute, EWrite::Event, EWrite::Status, EWrite::End })
	{
		CAPTURE(LexToString(Kind));
		TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 2);
		FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Guard.Ended", { .Parent = FSpanParent::Root() });
		const FSpanHandle Handle = Span.GetHandle();
		uint64 EndCycles = 0;
		{
			FOnceAt Fault(Provider.GetPool(), EFaultPoint::BeforeRecordLock, [&Provider, &Handle, &EndCycles]()
			{
				Handle.End();
				const FSpanSnapshot Ended = Provider.RequireSlot(Handle.GetContext());
				EndCycles = Ended.EndCycles;
			});
			Write(Handle, Kind);
			CHECK(Fault.bFired);
		}
		const FSpanSnapshot Slot = Provider.RequireSlot(Handle.GetContext());
		CHECK(Slot.State == ESpanSlotState::Ended);
		CHECK(Slot.EndCycles == EndCycles);
		CHECK(Slot.Attributes.IsEmpty());
		CHECK(Slot.Events.IsEmpty());
		CHECK(Slot.Status == ESpanStatus::Unset);
		CHECK(FSpanPoolTestAccess::GetExportList(Provider.GetPool()) == TArray<uint32>({ Slot.SlotIndex }));
		CHECK(Provider.Pump() == 1);
	}
}

TEST_CASE("Span pool guards - a claim whose free list head was popped and pushed back before its exchange retries, thanks to the counted tag", "[OnlineTracing][SpanPool][Guards]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 4);
	FSpanPool& Pool = Provider.GetPool();
	FOwnedSpan Held;
	{
		// The outer claim read head 0 with link 1. Meanwhile 0 and 1 are claimed, 0 is drained and pushed back, so the
		// head is 0 again but its link is now 2, and 1 belongs to Held.
		FOnceAt Fault(Pool, EFaultPoint::BeforeFreePop, [&Provider, &Held]()
		{
			{
				FOwnedSpan Drained = StartSpan(OnlineTracingTestScope, "Guard.Drained", { .Parent = FSpanParent::Root() });
				Held = StartSpan(OnlineTracingTestScope, "Guard.Held", { .Parent = FSpanParent::Root() });
			}
			REQUIRE(Provider.Pump() == 1);
		});
		FOwnedSpan Outer = StartSpan(OnlineTracingTestScope, "Guard.Outer", { .Parent = FSpanParent::Root() });
		CHECK(Fault.bFired);
		REQUIRE(Outer.IsRecording());
		REQUIRE(Held.IsRecording());
		const TOptional<FSpanSnapshot> OuterSlot = Provider.FindSlot(Outer.GetContext());
		const TOptional<FSpanSnapshot> HeldSlot = Provider.FindSlot(Held.GetContext());
		REQUIRE(OuterSlot.IsSet());
		REQUIRE(HeldSlot.IsSet());
		CHECK(OuterSlot->SlotIndex == 0);
		CHECK(HeldSlot->SlotIndex == 1);
		// The slot Held owns is not on the free list, so the next claim takes another.
		CHECK_FALSE(FSpanPoolTestAccess::GetFreeList(Pool).Contains(HeldSlot->SlotIndex));
		FOwnedSpan Next = StartSpan(OnlineTracingTestScope, "Guard.Next", { .Parent = FSpanParent::Root() });
		REQUIRE(Next.IsRecording());
		const FSpanSnapshot NextSlot = Provider.RequireSlot(Next.GetContext());
		CHECK(NextSlot.SlotIndex != HeldSlot->SlotIndex);
		CHECK(NextSlot.SlotIndex != OuterSlot->SlotIndex);
		CHECK(Provider.FindSlot(Held.GetContext()).IsSet());
	}
	Held.End();
}

#endif

} // UE::Online::Trace
