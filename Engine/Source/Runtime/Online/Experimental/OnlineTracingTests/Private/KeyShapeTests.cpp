// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Online/Trace/AttributeKey.h"
#include "Online/Trace/OnlineTracingMacros.h"
#include "Online/Trace/Span.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TraceNameRegistry.h"
#include "Online/Trace/TracingProvider.h"
#include "Online/Trace/TracingStats.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"

#include <type_traits>

// Key shapes and byte caps: what a key declares, what the registry keeps of it, and the cut at write.

namespace UE::Online::Trace
{

namespace
{
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeCode, "shape.code", None, Identifier, 6);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeOther, "shape.other", None, Enumerated, 6);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeAccent, "shape.accent", None, FreeText, 5);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeWide, "shape.wide", None, FreeText, 4096);
	UE_ONLINE_TRACE_DECLARE_ATTRIBUTE(ShapeCount, Int64, "shape.count", None);

	// The registry's conflict check: the same name with another shape, or another cap.
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeCodeAsFreeText, "shape.code", None, FreeText, 6);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(ShapeCodeWider, "shape.code", None, Identifier, 7);
}

static_assert(sizeof(void*) != 8 || sizeof(FAttributeKey) == 32);
static_assert(ShapeCode.GetShape() == EAttributeShape::Identifier && ShapeCode.GetMaxBytes() == 6);
static_assert(ShapeOther.GetShape() == EAttributeShape::Enumerated);
static_assert(ShapeWide.GetShape() == EAttributeShape::FreeText && ShapeWide.GetMaxBytes() == FAttributeKey::MaxStringBytes);
static_assert(ShapeCount.GetShape() == EAttributeShape::Scalar && ShapeCount.GetMaxBytes() == 0);

TEST_CASE("Keys - a wide value over its cap and the span's room is cut by the limit it reaches first, and only that cut counts", "[OnlineTracing][Keys][Counters]")
{
	TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config)
	{
		Config.Boot.MaxValueBytesPerSpan = 8;
	});
	FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Keys.Wide", { .Parent = FSpanParent::Root() });
	// The cap of 6 comes before the room of 8: a cap cut.
	UE_ONLINE_TRACE_SET_ATTR(Span, ShapeCode, TEXT("abcdefghij"));
	FTracingCounterTotals Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 1);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 0);
	// The room of 2 comes before the cap of 6: a room cut, and no cap cut.
	UE_ONLINE_TRACE_SET_ATTR(Span, ShapeOther, TEXT("xyz123456"));
	FSpanSnapshot Slot = Provider.RequireSlot(Span.GetContext());
	REQUIRE(Slot.Attributes.Num() == 2);
	CHECK(Slot.GetString(Slot.Attributes[0]) == UTF8TEXTVIEW("abcdef"));
	CHECK(Slot.GetString(Slot.Attributes[1]) == UTF8TEXTVIEW("xy"));
	CHECK(Slot.NumTruncatedValues == 2);
	Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 1);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 1);
	// With the room spent, a value with any byte is cut by the room.
	UE_ONLINE_TRACE_SET_ATTR(Span, ShapeAccent, TEXT("abcdefgh"));
	Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 1);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 2);
}

TEST_CASE("Keys - a string key keeps its shape and byte cap, a scalar key is Scalar with no cap, and the registry keeps both", "[OnlineTracing][Keys]")
{
	CHECK(ShapeCode.GetShape() == EAttributeShape::Identifier);
	CHECK(ShapeCode.GetMaxBytes() == 6);
	CHECK(TestAttributes::Count.GetShape() == EAttributeShape::Scalar);
	FTraceNameRegistryHolder Holder;
	FTraceNameRegistry& Registry = Holder.Get();
	const FAttributeKeyId Id = Registry.RegisterAttributeKey(ShapeAccent);
	REQUIRE(Id.IsValid());
	FTraceNameRegistry::FAttributeKeyInfo Info;
	REQUIRE(Registry.ResolveAttributeKey(Id, Info));
	CHECK(Info.Type == EAttributeType::String);
	CHECK(Info.Sensitivity == EAttributeSensitivity::None);
	CHECK(Info.Shape == EAttributeShape::FreeText);
	CHECK(Info.MaxBytes == 5);
}

TEST_CASE("Keys - the registry refuses a key redeclared with another shape or another cap, keeping the first", "[OnlineTracing][Keys]")
{
	TestUtils::FScopedWarningCapture Warnings;
	FTraceNameRegistryHolder Holder;
	FTraceNameRegistry& Registry = Holder.Get();
	const FAttributeKeyId First = Registry.RegisterAttributeKey(ShapeCode);
	REQUIRE(First.IsValid());
	CHECK_FALSE(Registry.RegisterAttributeKey(ShapeCodeAsFreeText).IsValid());
	CHECK_FALSE(Registry.RegisterAttributeKey(ShapeCodeWider).IsValid());
	CHECK(Registry.GetNumKeyConflicts() == 2);
	CHECK(Registry.RegisterAttributeKey(ShapeCode) == First);
	FTraceNameRegistry::FAttributeKeyInfo Info;
	REQUIRE(Registry.ResolveAttributeKey(First, Info));
	CHECK(Info.Shape == EAttributeShape::Identifier);
	CHECK(Info.MaxBytes == 6);
	// One Warning per key name, as for a type or class conflict.
	CHECK(Warnings.CountLinesWith(TEXT("Key=[shape.code]")) == 1);
}

TEST_CASE("Keys - a value over its key's cap is cut at a character boundary and counted; over both its cap and the span's room, only the limit it reaches first counts", "[OnlineTracing][Keys][Counters]")
{
	TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config)
	{
		Config.Boot.MaxValueBytesPerSpan = 8;
	});
	FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Keys.Capped", { .Parent = FSpanParent::Root() });
	UE_ONLINE_TRACE_SET_ATTR(Span, ShapeCode, "abcdefghij");
	FSpanSnapshot Slot = Provider.RequireSlot(Span.GetContext());
	REQUIRE(Slot.Attributes.Num() == 1);
	CHECK(Slot.GetString(Slot.Attributes[0]) == UTF8TEXTVIEW("abcdef"));
	CHECK(Slot.NumTruncatedValues == 1);
	FTracingCounterTotals Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 1);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 0);

	// Over its cap of 6 and the 2 bytes the span has left: the room comes first, so only the room's cut counts.
	UE_ONLINE_TRACE_SET_ATTR(Span, ShapeOther, "xyz123456");
	Slot = Provider.RequireSlot(Span.GetContext());
	REQUIRE(Slot.Attributes.Num() == 2);
	CHECK(Slot.GetString(Slot.Attributes[1]) == UTF8TEXTVIEW("xy"));
	CHECK(Slot.NumTruncatedValues == 2);
	Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 1);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 1);
	Span.End();

	// A cap that falls inside a character keeps only the whole characters before it.
	FOwnedSpan Accented = StartSpan(OnlineTracingTestScope, "Keys.Accented", { .Parent = FSpanParent::Root() });
	UE_ONLINE_TRACE_SET_ATTR(Accented, ShapeAccent, TEXT("abcd\u00e9f"));
	Slot = Provider.RequireSlot(Accented.GetContext());
	REQUIRE(Slot.Attributes.Num() == 1);
	CHECK(Slot.GetString(Slot.Attributes[0]) == UTF8TEXTVIEW("abcd"));
	// A cap above what the span has left is allowed: the room cut decides, and only it counts.
	UE_ONLINE_TRACE_SET_ATTR(Accented, ShapeWide, "0123456789");
	Slot = Provider.RequireSlot(Accented.GetContext());
	REQUIRE(Slot.Attributes.Num() == 2);
	CHECK(Slot.GetString(Slot.Attributes[1]) == UTF8TEXTVIEW("0123"));
	Totals = Provider.Get().GetCounterTotals();
	CHECK(Totals.Get(ETracingCounter::ByteCapCut) == 2);
	CHECK(Totals.Get(ETracingCounter::SpanRoomCut) == 2);
	Accented.End();
}

namespace
{
	/** Keeps the error code of each snapshot its sink kind receives. */
	struct FSpanRecorderErrorProbe final : ISpanSnapshotSink
	{
		virtual ETracingSink GetSink() const override
		{
			return ETracingSink::Otlp;
		}

		virtual void ReceiveSnapshots(const TConstArrayView<FSpanSnapshot> Snapshots) override
		{
			for (const FSpanSnapshot& Snapshot : Snapshots)
			{
				Codes.Add(Snapshot.ErrorCode);
			}
		}

		TArray<FErrorCodeId> Codes;
	};
}
TEST_CASE("Keys - an error code is cut to error.type's 128 bytes before it registers, and the cut is counted as a byte-cap cut", "[OnlineTracing][Keys]")
{
	TestUtils::FScopedPoolProvider Provider;
	const uint64 CutsBefore = Provider.Get().GetCounterTotals().Get(ETracingCounter::ByteCapCut);
	{
		FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "Keys.LongError", { .Parent = FSpanParent::Root() });
		UE_ONLINE_TRACE_SET_ERROR(Span, "E_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
	}
	FSpanRecorderErrorProbe Probe;
	TestUtils::FScopedSnapshotSink ProbeRegistration(Provider.GetPool(), Probe);
	Provider.Pump();
	REQUIRE(Probe.Codes.Num() == 1);
	const FAnsiStringView Code = Provider.GetRegistry().Resolve(Probe.Codes[0]);
	CHECK(Code.Len() == 128);
	CHECK(Code == FAnsiStringView("E_xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx").Left(128));
	CHECK(Provider.Get().GetCounterTotals().Get(ETracingCounter::ByteCapCut) == CutsBefore + 1);
}
} // UE::Online::Trace
