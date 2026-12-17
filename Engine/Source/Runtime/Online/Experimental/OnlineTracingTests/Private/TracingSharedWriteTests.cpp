// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanHandle.h"
#include "Online/Trace/TracingProvider.h"
#include "Online/Trace/TracingSharedWrites.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

// The test-only count of writes to cache lines other threads write, which the benchmarks read: per start and end on
// the recorded and the not-recorded paths, against the budget's 0, 2 and 3.

namespace UE::Online::Trace
{

namespace
{
	/** The shared-line writes Work makes on this thread, with the wake apart. */
	template <typename WorkType>
	uint64 CountSharedWrites(WorkType&& Work, uint64& OutWakes)
	{
		TestUtils::FScopedSharedWriteCount Count;
		Work();
		OutWakes = FTracingSharedWrites::Get(ETracingSharedWrite::Wake);
		return FTracingSharedWrites::GetTotal() - OutWakes;
	}
}

TEST_CASE("SharedWrites - a recorded child writes two shared lines, a sampled or kept root three, and a span not recorded none", "[OnlineTracing][SharedWrites]")
{
#if !IS_MONOLITHIC
	SKIP("Each module of a modular build holds its own copy of the counting flag and the counts, so none is seen here.");
#endif
	TestUtils::FFixedSampler Sampler(true);
	TestUtils::FScopedPoolProvider Provider([&Sampler](FTracingProviderConfig& Config)
	{
		Config.Sampler = &Sampler;
		Config.EnabledScopes = { TEXT("OnlineTracing.Test"), TEXT("OnlineTracing.OtherTest") };
		Config.FailureWatchScopes = { TEXT("OnlineTracing.OtherTest") };
	});
	// The thread's first start claims its counter block: one shared write per thread per provider, made here.
	uint64 Wakes = 0;
	const uint64 FirstStart = CountSharedWrites([]() { StartSpan(OnlineTracingTestScope, "Shared.Warm", { .Parent = FSpanParent::Root() }).End(); }, Wakes);
	CHECK(FirstStart == 4);
	CHECK(FTracingSharedWrites::Get(ETracingSharedWrite::CounterBlockClaim) == 1);
	Provider.Pump();

	FOwnedSpan Parent = StartSpan(OnlineTracingTestScope, "Shared.Parent", { .Parent = FSpanParent::Root() });
	REQUIRE(Parent.IsRecording());
	const uint64 Child = CountSharedWrites([&Parent]() { StartSpan(OnlineTracingTestScope, "Shared.Child", { .Parent = Parent }).End(); }, Wakes);
	CHECK(Child == 2);
	// At most one wake, counted at three sites: the in-flight add, the trigger and the subtract; the trigger's own
	// writes inside the event loop are not counted.
	CHECK(Wakes <= 3);
	const uint64 SampledRoot = CountSharedWrites([]() { StartSpan(OnlineTracingTestScope, "Shared.Root", { .Parent = FSpanParent::Root() }).End(); }, Wakes);
	CHECK(SampledRoot == 3);
	Parent.End();
	Provider.Pump();

	Sampler.bSample = false;
	// Unsampled in a failure-watch scope: recorded, with a keep roll on the kept roots' limiter.
	const uint64 KeptRoot = CountSharedWrites([]() { StartSpan(OnlineTracingOtherTestScope, "Shared.Kept", { .Parent = FSpanParent::Root() }).End(); }, Wakes);
	CHECK(KeptRoot == 3);
	// Not recorded: an unsampled root outside the failure watch, and a child of a parent that records nothing.
	const uint64 NotSampled = CountSharedWrites([]() { StartSpan(OnlineTracingTestScope, "Shared.NotSampled", { .Parent = FSpanParent::Root() }).End(); }, Wakes);
	CHECK(NotSampled == 0);
	CHECK(Wakes == 0);
	const FSpanContext NotRecording = TestUtils::MakeContext(81, ETraceFlags::Sampled, ESpanContextOrigin::Local, ESpanLocalFlags::None);
	const uint64 UnderNotRecording = CountSharedWrites([&NotRecording]() { StartSpan(OnlineTracingTestScope, "Shared.Under", { .Parent = NotRecording }).End(); }, Wakes);
	CHECK(UnderNotRecording == 0);
	Provider.Pump();
	// Counting is off outside a count's scope, for a span that records.
	Sampler.bSample = true;
	FTracingSharedWrites::Reset();
	StartSpan(OnlineTracingTestScope, "Shared.Uncounted", { .Parent = FSpanParent::Root() }).End();
	CHECK(FTracingSharedWrites::GetTotal() == 0);
}

} // UE::Online::Trace
