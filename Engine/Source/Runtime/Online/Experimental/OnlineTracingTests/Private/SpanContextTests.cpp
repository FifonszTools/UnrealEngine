// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/UnrealMemory.h"
#include "Online/Trace/SpanContext.h"
#include "Online/Trace/TraceIds.h"
#include "TestHarness.h"
#include "TraceTestValues.h"

#include <initializer_list>

namespace UE::Online::Trace
{

// Every handle and activation copies the context, so it stays two ids and two bytes with no padding: trust lives in
// the origin rather than a field of its own. Grow it only on purpose.
static_assert(sizeof(FSpanContext) == FTraceId::NumBytes + FSpanId::NumBytes + sizeof(ETraceFlags) + sizeof(ESpanContextOrigin));

TEST_CASE("FSpanContext - default - invalid, unsampled and local", "[OnlineTracing][SpanContext]")
{
	const FSpanContext Context;
	CHECK_FALSE(Context.IsValid());
	CHECK_FALSE(Context.IsSampled());
	CHECK_FALSE(Context.IsRemote());
	CHECK_FALSE(Context.IsFromUntrustedPeer());
	CHECK_FALSE(Context.GetTraceId().IsValid());
	CHECK_FALSE(Context.GetSpanId().IsValid());
}

TEST_CASE("FSpanContext - IsValid - needs both a trace id and a span id", "[OnlineTracing][SpanContext]")
{
	const FTraceId TraceId = TestValues::MakeExampleTraceId();
	const FSpanId SpanId = TestValues::MakeExampleSpanId();

	CHECK(FSpanContext(TraceId, SpanId, ETraceFlags::None).IsValid());
	CHECK_FALSE(FSpanContext(FTraceId(), SpanId, ETraceFlags::None).IsValid());
	CHECK_FALSE(FSpanContext(TraceId, FSpanId(), ETraceFlags::None).IsValid());
	CHECK_FALSE(FSpanContext(FTraceId(), FSpanId(), ETraceFlags::Sampled).IsValid());
}

TEST_CASE("FSpanContext - a context missing either id is the invalid context", "[OnlineTracing][SpanContext]")
{
	const FSpanContext NoTraceId(FTraceId(), TestValues::MakeExampleSpanId(), ETraceFlags::Sampled, ESpanContextOrigin::UntrustedRemote);
	const FSpanContext NoSpanId(TestValues::MakeExampleTraceId(), FSpanId(), ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote);
	for (const FSpanContext& Context : { NoTraceId, NoSpanId })
	{
		CHECK_FALSE(Context.IsValid());
		CHECK_FALSE(Context.GetTraceId().IsValid());
		CHECK_FALSE(Context.GetSpanId().IsValid());
		CHECK_FALSE(Context.IsSampled());
		CHECK_FALSE(Context.IsRemote());
		CHECK_FALSE(Context.IsFromUntrustedPeer());
		CHECK(Context == FSpanContext());
	}
}

TEST_CASE("FSpanContext - accessors - return what it was built with", "[OnlineTracing][SpanContext]")
{
	const FTraceId TraceId = TestValues::MakeExampleTraceId();
	const FSpanId SpanId = TestValues::MakeExampleSpanId();

	SECTION("Sampled, with the default origin, Local.")
	{
		const FSpanContext Context(TraceId, SpanId, ETraceFlags::Sampled);
		CHECK(Context.GetTraceId() == TraceId);
		CHECK(Context.GetSpanId() == SpanId);
		CHECK(Context.IsSampled());
		CHECK_FALSE(Context.IsRemote());
		CHECK_FALSE(Context.IsFromUntrustedPeer());
	}

	SECTION("Unsampled, from a trusted peer.")
	{
		const FSpanContext Context(TraceId, SpanId, ETraceFlags::None, ESpanContextOrigin::TrustedRemote);
		CHECK(Context.GetTraceId() == TraceId);
		CHECK(Context.GetSpanId() == SpanId);
		CHECK_FALSE(Context.IsSampled());
		CHECK(Context.IsRemote());
		CHECK_FALSE(Context.IsFromUntrustedPeer());
	}

	SECTION("From an untrusted peer: the ids are kept, the sampled flag is not.")
	{
		const FSpanContext Context(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::UntrustedRemote);
		CHECK(Context.GetTraceId() == TraceId);
		CHECK(Context.GetSpanId() == SpanId);
		CHECK_FALSE(Context.IsSampled());
		CHECK(Context.IsRemote());
		CHECK(Context.IsFromUntrustedPeer());
	}

	SECTION("Explicitly local.")
	{
		const FSpanContext Context(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::Local);
		CHECK_FALSE(Context.IsRemote());
		CHECK_FALSE(Context.IsFromUntrustedPeer());
	}
}

TEST_CASE("FSpanContext - a context from an untrusted peer never carries the sampled flag", "[OnlineTracing][SpanContext]")
{
	const FTraceId TraceId = TestValues::MakeExampleTraceId();
	const FSpanId SpanId = TestValues::MakeExampleSpanId();

	const FSpanContext AskedToSample(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::UntrustedRemote);
	const FSpanContext NotAsked(TraceId, SpanId, ETraceFlags::None, ESpanContextOrigin::UntrustedRemote);
	CHECK_FALSE(AskedToSample.IsSampled());
	CHECK(AskedToSample == NotAsked);

	// The receiver decides: the same request from a trusted peer keeps the flag.
	CHECK(FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote).IsSampled());
	CHECK(FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::Local).IsSampled());
}

TEST_CASE("FSpanContext - flags - unknown bits do not make a context sampled", "[OnlineTracing][SpanContext]")
{
	const ETraceFlags UnknownBitsOnly = static_cast<ETraceFlags>(0xFE);
	CHECK_FALSE(TestValues::MakeExampleContext(UnknownBitsOnly).IsSampled());
	CHECK(TestValues::MakeExampleContext(UnknownBitsOnly) == TestValues::MakeExampleContext(ETraceFlags::None));

	const ETraceFlags AllBits = static_cast<ETraceFlags>(0xFF);
	CHECK(TestValues::MakeExampleContext(AllBits).IsSampled());
	CHECK(TestValues::MakeExampleContext(AllBits) == TestValues::MakeExampleContext(ETraceFlags::Sampled));
}

TEST_CASE("FSpanContext - equality - compares ids, the sampled flag and the origin", "[OnlineTracing][SpanContext]")
{
	const FTraceId TraceId = TestValues::MakeExampleTraceId();
	const FSpanId SpanId = TestValues::MakeExampleSpanId();
	const FSpanContext Context(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote);

	CHECK(Context == FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote));
	CHECK_FALSE(Context != FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote));
	CHECK(FSpanContext() == FSpanContext());

	uint8 OtherTraceBytes[FTraceId::NumBytes];
	FMemory::Memcpy(OtherTraceBytes, TestValues::ExampleTraceIdBytes, FTraceId::NumBytes);
	OtherTraceBytes[0] ^= 0x01;
	uint8 OtherSpanBytes[FSpanId::NumBytes];
	FMemory::Memcpy(OtherSpanBytes, TestValues::ExampleSpanIdBytes, FSpanId::NumBytes);
	OtherSpanBytes[0] ^= 0x01;

	CHECK(Context != FSpanContext(FTraceId(OtherTraceBytes), SpanId, ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote));
	CHECK(Context != FSpanContext(TraceId, FSpanId(OtherSpanBytes), ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote));
	CHECK(Context != FSpanContext(TraceId, SpanId, ETraceFlags::None, ESpanContextOrigin::TrustedRemote));
	CHECK(Context != FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::UntrustedRemote));
	CHECK(Context != FSpanContext(TraceId, SpanId, ETraceFlags::Sampled, ESpanContextOrigin::Local));
	CHECK(Context != FSpanContext());
}

TEST_CASE("FSpanContext - value type - copies keep ids, flags and origin", "[OnlineTracing][SpanContext]")
{
	const FSpanContext Original(TestValues::MakeExampleTraceId(), TestValues::MakeExampleSpanId(), ETraceFlags::Sampled, ESpanContextOrigin::TrustedRemote);

	FSpanContext Copy = Original;
	CHECK(Copy.GetTraceId() == Original.GetTraceId());
	CHECK(Copy.GetSpanId() == Original.GetSpanId());
	CHECK(Copy.IsSampled());
	CHECK(Copy.IsRemote());
	CHECK_FALSE(Copy.IsFromUntrustedPeer());
	CHECK(Copy == Original);

	Copy = FSpanContext();
	CHECK_FALSE(Copy.IsValid());
	CHECK(Original.IsValid());
}

} // UE::Online::Trace
