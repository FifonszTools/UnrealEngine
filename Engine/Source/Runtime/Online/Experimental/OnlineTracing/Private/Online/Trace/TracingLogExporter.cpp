// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Online/Trace/TracingLogExporter.h"
#include "Online/Trace/TracingArrayBytes.h"

#include "Containers/StringConv.h"
#include "Logging/StructuredLog.h"
#include "Math/UnrealMathUtility.h"
#include "Online/Trace/OnlineTracingLog.h"
#include "Online/Trace/TraceLogIds.h"
#include "Online/Trace/TracingCounters.h"
#include "Online/Trace/TracingProvider.h"
#include "Online/Trace/TracingResource.h"
#include "Online/Trace/TracingSpanFormat.h"

#include <atomic>

namespace UE::Online::Trace
{

SIZE_T FTracingLogExporter::GetBytes(const FTracingBootConfig& Boot, const int32 NumScopeIds)
{
	// As the constructor allocates, so the bytes are what the allocator reserves.
	return GetTracingArrayBytes<ANSICHAR>(GetTracingRecordBufferBytes(Boot)) + GetTracingArrayBytes<uint8>(FPackedSpanLayout(Boot).GetEntryBytes())
		+ GetTracingArrayBytes<uint8>(NumScopeIds + 1);
}

FTracingLogExporter::FTracingLogExporter(const FTracingBootConfig& Boot, FTraceNameRegistry& InRegistry, FTracingCounters& InCounters, TArray<FString>&& InSubscribed,
	TFunction<const FTracingResource*()>&& InGetResource, TFunction<void(FTracingNetModeTable&)>&& InCopyNetModes)
	: Registry(InRegistry)
	, Counters(InCounters)
	, Subscribed(MoveTemp(InSubscribed))
	, GetResource(MoveTemp(InGetResource))
	, CopyNetModes(MoveTemp(InCopyNetModes))
	, Layout(Boot)
{
	// Made once, so a record allocates nothing of the exporter's own.
	Buffer.SetNumZeroed(GetTracingRecordBufferBytes(Boot));
	Entry.SetNumZeroed(Layout.GetEntryBytes());
	Subscriptions.SetNumZeroed(Counters.GetNumScopeIds() + 1);
	// Before any span: a scope the full partition gave no id is never exported.
	int32 NumRefused = 0;
	for (const FString& Scope : Subscribed)
	{
		const auto Name = StringCast<ANSICHAR>(*Scope, Scope.Len());
		NumRefused += InRegistry.RegisterScopeName(FAnsiStringView(Name.Get(), Name.Length())).IsValid() ? 0 : 1;
	}
	if (NumRefused > 0)
	{
		// The registry's own Warning for the full partition is the one this raises.
		UE_LOGFMT(LogOnlineTracing, Log, "OnlineTracing's log exporter could not register some subscribed scope names; their spans are not exported. NumSubscribed=[{num_subscribed}], NumRefused=[{num_refused}]",
			Subscribed.Num(), NumRefused);
	}
}

SIZE_T FTracingLogExporter::GetBytes() const
{
	return GetTracingAllocatedBytes(Buffer) + GetTracingAllocatedBytes(Entry) + GetTracingAllocatedBytes(Subscriptions);
}

bool FTracingLogExporter::IsSubscribed(const FScopeNameId Scope)
{
	if (!Scope.IsValid())
	{
		return false;
	}
	uint8& Resolved = Subscriptions[FMath::Min(static_cast<int32>(Scope.GetValue()), Subscriptions.Num() - 1)];
	if (Resolved == 0)
	{
		const FAnsiStringView Name = Registry.Resolve(Scope);
		const bool bSubscribed = Subscribed.ContainsByPredicate([Name](const FString& Each) { return Name.Equals(FStringView(Each), ESearchCase::IgnoreCase); });
		Resolved = bSubscribed ? 1 : 2;
	}
	return Resolved == 1;
}

void FTracingLogExporter::ReceiveSnapshots(const TConstArrayView<FSpanSnapshot> Snapshots)
{
	// First, so a suppressed category costs one test.
	if (!UE_LOG_ACTIVE(LogOnlineTracing, Verbose))
	{
		return;
	}
	if (bResourcePending.load(std::memory_order_acquire))
	{
		WriteResourceRecord();
	}
	FTracingNetModeCache NetModes(CopyNetModes);
	for (const FSpanSnapshot& Snapshot : Snapshots)
	{
		if (!IsSubscribed(Snapshot.Scope))
		{
			continue;
		}
		FTracingNetModeName NetMode;
		const bool bHasNetMode = NetModes.Find(Snapshot.PlayInEditorId, NetMode);
		// All zeros here, so no byte of an older span remains.
		Layout.Pack(Snapshot, bHasNetMode ? &NetMode : nullptr, EPackedSpanFlags::None, Entry.GetData());
		// Redacted for Log by the pool, deny-all included, so every value it holds may be written.
		FTracingRecordOutcome Outcome;
		const int32 Len = WriteTracingSpanRecord(Layout, Entry.GetData(), Registry, /*bWithValues*/ true, Buffer.GetData(), Buffer.Num(), Outcome);
		const FTraceLogIds Ids(FSpanContext(Snapshot.TraceId, Snapshot.SpanId, ETraceFlags::None));
		// The ids first, so no value in the record can put another trace_id ahead of them.
		if (ShouldLog())
		{
			UE_LOGFMT(LogOnlineTracing, Verbose, "OnlineTracing span trace_id={trace_id} span_id={span_id} {record}", UE_ONLINE_TRACE_LOG_FIELDS(Ids),
				("record", FAnsiStringView(Buffer.GetData(), Len)));
		}
		// Its values may hold personal data. A cut record's first attempt wrote to the buffer's end, so all of it is
		// zeroed.
		FMemory::Memzero(Buffer.GetData(), Outcome.bCut ? Buffer.Num() : Len);
		FMemory::Memzero(Entry.GetData(), Entry.Num());
		Counters.AddDrain(ETracingDrainCounter::LogRecords);
		Counters.AddDrain(ETracingDrainCounter::LogRecordBytes, static_cast<uint64>(Len));
		++SummarySpans;
		SummaryBytes += static_cast<uint64>(Len);
		if (Outcome.bCut)
		{
			Counters.AddDrain(ETracingDrainCounter::LogRecordsCut);
			++SummaryCut;
		}
	}
}

void FTracingLogExporter::WriteResourceRecord()
{
	// Cleared before the Resource is read: a publish after this sets it again, and is written at the next drain.
	if (!bResourcePending.exchange(false, std::memory_order_acq_rel))
	{
		return;
	}
	const FTracingResource* const Resource = GetResource ? GetResource() : nullptr;
	if (!Resource)
	{
		bResourcePending.store(true, std::memory_order_release);
		return;
	}
	FTracingRecordOutcome Outcome;
	const int32 Len = WriteTracingResourceRecord(*Resource, Buffer.GetData(), Buffer.Num(), Outcome);
	if (ShouldLog())
	{
		UE_LOGFMT(LogOnlineTracing, Verbose, "OnlineTracing resource {record}", ("record", FAnsiStringView(Buffer.GetData(), Len)));
	}
	// As for a span: a cut record's first attempt wrote to the buffer's end.
	FMemory::Memzero(Buffer.GetData(), Outcome.bCut ? Buffer.Num() : Len);
	Counters.AddDrain(ETracingDrainCounter::LogResourceRecords);
	Counters.AddDrain(ETracingDrainCounter::LogRecordBytes, static_cast<uint64>(Len));
	SummaryBytes += static_cast<uint64>(Len);
	if (Outcome.bCut)
	{
		Counters.AddDrain(ETracingDrainCounter::LogRecordsCut);
		++SummaryCut;
	}
}

void FTracingLogExporter::AfterDrain(const bool bWindowClosed)
{
	if (bResourcePending.load(std::memory_order_acquire) && UE_LOG_ACTIVE(LogOnlineTracing, Verbose))
	{
		WriteResourceRecord();
	}
	if (bWindowClosed && (SummarySpans > 0 || SummaryBytes > 0))
	{
		UE_LOGFMT(LogOnlineTracing, Log, "OnlineTracing log export summary since the last. Spans=[{spans}], Bytes=[{bytes}], Cut=[{cut}]", SummarySpans, SummaryBytes, SummaryCut);
		SummarySpans = 0;
		SummaryBytes = 0;
		SummaryCut = 0;
	}
}

} // UE::Online::Trace
