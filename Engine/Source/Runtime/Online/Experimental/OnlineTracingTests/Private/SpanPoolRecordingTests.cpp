// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TraceProvider.h"
#include "Online/Trace/TracingProvider.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

// Which spans the pool's provider records, and the context each gets.

namespace UE::Online::Trace
{

TEST_CASE("Span pool - at the default rate a root and a span under an untrusted parent are sampled and recorded, and a child keeps its parent's bit", "[OnlineTracing][SpanPool][Recording]")
{
	TestUtils::FScopedPoolProvider Provider;

	const FOwnedSpan Root = StartSpan(OnlineTracingTestScope, "Who.Root", { .Parent = FSpanParent::Root() });
	CHECK(Root.IsRecording());
	CHECK(Root.IsSampled());

	const FSpanContext Untrusted = TestUtils::MakeContext(40, ETraceFlags::Sampled, ESpanContextOrigin::UntrustedRemote);
	const FOwnedSpan UnderUntrusted = StartSpan(OnlineTracingTestScope, "Who.Untrusted", { .Parent = Untrusted });
	CHECK(UnderUntrusted.IsRecording());
	CHECK(UnderUntrusted.IsSampled());
	CHECK(UnderUntrusted.GetContext().GetTraceId() == Untrusted.GetTraceId());
	CHECK_FALSE(UnderUntrusted.GetContext().IsRemote());

	for (const ETraceFlags Flags : { ETraceFlags::Sampled, ETraceFlags::None })
	{
		for (const ESpanContextOrigin Origin : { ESpanContextOrigin::Local, ESpanContextOrigin::TrustedRemote })
		{
			CAPTURE(Flags, Origin);
			const FSpanContext Parent = TestUtils::MakeContext(41, Flags, Origin);
			const FOwnedSpan Child = StartSpan(OnlineTracingTestScope, "Who.Child", { .Parent = Parent });
			// A trusted peer's unsampled trace is not recorded here; a recorded local parent's always is.
			if (Origin == ESpanContextOrigin::TrustedRemote && Flags == ETraceFlags::None)
			{
				CHECK_FALSE(Child.IsRecording());
				CHECK_FALSE(Child.IsSampled());
				continue;
			}
			CHECK(Child.IsRecording());
			CHECK(Child.IsSampled() == Parent.IsSampled());
			CHECK(Child.GetContext().GetTraceId() == Parent.GetTraceId());
			const FSpanSnapshot Slot = Provider.RequireSlot(Child.GetContext());
			CHECK(Slot.Flags == (Parent.IsSampled() ? ETraceFlags::Sampled : ETraceFlags::None));
		}
	}
	CHECK(Provider.Get().GetNumDroppedSpans() == 0);
}

TEST_CASE("Span pool - with every slot taken a span is dropped and counted, with a new span id and its parent's sampled bit, or none at a root", "[OnlineTracing][SpanPool][Recording]")
{
	TestUtils::FScopedPoolProvider Provider(/*MaxLiveSpans*/ 1);
	FOwnedSpan Filler = StartSpan(OnlineTracingTestScope, "Who.Filler", { .Parent = FSpanParent::Root() });
	REQUIRE(Filler.IsRecording());

	const FSpanContext Parent = TestUtils::MakeContext(44, ETraceFlags::Sampled);
	const FOwnedSpan Child = StartSpan(OnlineTracingTestScope, "Who.Dropped", { .Parent = Parent });
	CHECK_FALSE(Child.IsRecording());
	CHECK(Child.IsSampled());
	CHECK(Child.GetContext().GetTraceId() == Parent.GetTraceId());
	CHECK(Child.GetContext().GetSpanId() != Parent.GetSpanId());
	const FOwnedSpan Root = StartSpan(OnlineTracingTestScope, "Who.DroppedRoot", { .Parent = FSpanParent::Root() });
	CHECK(Root.IsValid());
	CHECK_FALSE(Root.IsRecording());
	CHECK_FALSE(Root.IsSampled());
	CHECK(Provider.Get().GetNumDroppedSpans() == 2);
	CHECK_FALSE(Provider.FindSlot(Child.GetContext()).IsSet());
	CHECK(Provider.Get().GetNumLiveSpans() == 1);
	Filler.End();
}

TEST_CASE("Span pool - spans in flight still end once the kill switch is off or the provider has shut down", "[OnlineTracing][SpanPool][Recording]")
{
	TestUtils::FScopedPoolProvider Provider;
	FTracingProvider& Tracing = Provider.Get();
	const FSpanContext Parent = TestUtils::MakeContext(45, ETraceFlags::Sampled);
	FOwnedSpan BeforeKill = StartSpan(OnlineTracingTestScope, "Who.BeforeKill", { .Parent = Parent });
	FOwnedSpan BeforeShutdown = StartSpan(OnlineTracingTestScope, "Who.BeforeShutdown", { .Parent = Parent });
	REQUIRE(BeforeKill.IsRecording());
	REQUIRE(BeforeShutdown.IsRecording());

	Tracing.SetTracingEnabled(false);
	RefreshTraceScopes();
	REQUIRE_FALSE(OnlineTracingTestScope.IsEnabled());
	const FOwnedSpan Killed = StartSpan(OnlineTracingTestScope, "Who.Killed", { .Parent = Parent });
	CHECK(TestUtils::IsSameContext(Killed.GetContext(), Parent));
	CHECK(BeforeKill.IsRecording());
	const FSpanContext KilledContext = BeforeKill.GetContext();
	BeforeKill.End();
	const FSpanSnapshot EndedAfterKill = Provider.RequireSlot(KilledContext);
	CHECK(EndedAfterKill.State == ESpanSlotState::Ended);

	Tracing.SetTracingEnabled(true);
	Tracing.LatchShutdown();
	RefreshTraceScopes();
	REQUIRE_FALSE(OnlineTracingTestScope.IsEnabled());
	const FSpanContext ShutdownContext = BeforeShutdown.GetContext();
	BeforeShutdown.End();
	const FSpanSnapshot EndedAfterShutdown = Provider.RequireSlot(ShutdownContext);
	CHECK(EndedAfterShutdown.State == ESpanSlotState::Ended);
	CHECK(Tracing.GetNumLiveSpans() == 0);
	CHECK(Tracing.GetNumDroppedSpans() == 0);
}

} // UE::Online::Trace
