// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

#include "Trace/Trace.h"

#if UE_TRACE_ENABLED && UE_TRACE_STATISTICS_ENABLED

#include "Async/ParallelFor.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Trace/Trace.inl"

#include <atomic>

UE_TRACE_CHANNEL_DEFINE(TraceLogStatisticsTestChannel)

UE_TRACE_EVENT_BEGIN(TraceLogStatisticsTest, SharedBufferEvent, NoSync | Important | Uncached)
	UE_TRACE_EVENT_FIELD(uint8[], Payload)
UE_TRACE_EVENT_END()

namespace UE::Trace::Tests
{

////////////////////////////////////////////////////////////////////////////////////////////////////
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTraceLogStatisticsSharedBufferBytesEmittedTest, "UnrealInsights.UnitTest.TraceLog.Statistics.SharedBufferBytesEmitted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)
bool FTraceLogStatisticsSharedBufferBytesEmittedTest::RunTest(const FString& Parameters)
{
	const bool bWasChannelEnabled = TraceLogStatisticsTestChannel.IsEnabled();
	TraceLogStatisticsTestChannel.Toggle(true);
	if (!TraceLogStatisticsTestChannel.IsEnabled())
	{
		AddInfo(TEXT("This process's TraceLog cannot enable the test channel; the test does not apply."));
		return true;
	}

	constexpr int32 TaskCount = 8;
	constexpr uint32 EventsPerTask = 75;
	constexpr uint32 PayloadSize = 200;
	constexpr uint32 MaxEventOverhead = 16;
	constexpr uint64 MaxBytesInHeadBuffer = 1 << 10;
	uint8 Payload[PayloadSize] = {};

	FStatistics Before;
	GetStatistics(Before);

	ParallelFor(TaskCount, [&Payload](int32 TaskIndex)
	{
		for (uint32 EventIndex = 0; EventIndex < EventsPerTask; ++EventIndex)
		{
			UE_TRACE_LOG(TraceLogStatisticsTest, SharedBufferEvent, TraceLogStatisticsTestChannel, PayloadSize)
				<< SharedBufferEvent.Payload(Payload, PayloadSize);
		}
	});

	FStatistics After;
	GetStatistics(After);

	TraceLogStatisticsTestChannel.Toggle(bWasChannelEnabled);

	const uint64 EventCount = uint64(TaskCount) * EventsPerTask;
	const uint64 PayloadBytes = EventCount * PayloadSize;
	const uint64 MaxEventBytes = EventCount * (PayloadSize + MaxEventOverhead);
	const uint64 MaxBytesEmitted = MaxEventBytes + MaxEventBytes / 2;
	const uint64 BytesEmitted = After.BytesEmitted - Before.BytesEmitted;
	TestTrue(FString::Printf(TEXT("BytesEmitted grew by %llu bytes: at least the %llu payload bytes written, less the head buffer"), BytesEmitted, PayloadBytes), BytesEmitted + MaxBytesInHeadBuffer >= PayloadBytes);
	TestTrue(FString::Printf(TEXT("BytesEmitted grew by %llu bytes: at most %llu, half again the %llu bytes the events can take, so no buffer is counted twice"), BytesEmitted, MaxBytesEmitted, MaxEventBytes), BytesEmitted <= MaxBytesEmitted);
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
namespace TraceLogStatisticsTestHelpers
{
	constexpr int32 SessionPrologueWriteCount = 2;
	constexpr int32 AcceptedWriteCount = SessionPrologueWriteCount + 2;

	static std::atomic<int32> WriteCount{0};
	static std::atomic<uint64> BytesAccepted{0};
	static std::atomic<int32> CloseCount{0};

	static bool RejectingWrite(UPTRINT Handle, const void* Data, uint32 Size)
	{
		const int32 WriteIndex = WriteCount.fetch_add(1);
		if (WriteIndex >= AcceptedWriteCount)
		{
			return false;
		}
		if (WriteIndex >= SessionPrologueWriteCount)
		{
			BytesAccepted += Size;
		}
		return true;
	}

	static void CountingClose(UPTRINT Handle)
	{
		++CloseCount;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTraceLogStatisticsBytesSentRejectedWriteTest, "UnrealInsights.UnitTest.TraceLog.Statistics.BytesSentRejectedWrite", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)
bool FTraceLogStatisticsBytesSentRejectedWriteTest::RunTest(const FString& Parameters)
{
	using namespace TraceLogStatisticsTestHelpers;

	if (IsTracing())
	{
		AddInfo(TEXT("This process traces already; the test, which relays a trace of its own, does not apply."));
		return true;
	}

	AddExpectedErrorPlain(TEXT("(error code "), EAutomationExpectedErrorFlags::Contains, 0);

	WriteCount = 0;
	BytesAccepted = 0;
	CloseCount = 0;

	if (!RelayTo(UPTRINT(1), &RejectingWrite, &CountingClose))
	{
		AddInfo(TEXT("This process's TraceLog takes no relay connection; the test does not apply."));
		return true;
	}

	const double Start = FPlatformTime::Seconds();
	while ((CloseCount.load() == 0 || IsTracing()) && FPlatformTime::Seconds() - Start < 5.0)
	{
		Update();
		FPlatformProcess::Sleep(0.01f);
	}

	FStatistics After;
	GetStatistics(After);

	TestEqual(TEXT("The endpoint is closed once a write fails"), CloseCount.load(), 1);
	TestTrue(FString::Printf(TEXT("The endpoint rejected a write after accepting %d"), AcceptedWriteCount), WriteCount.load() > AcceptedWriteCount);
	TestEqual(TEXT("BytesSent counts the bytes the endpoint accepted after the session prologue, and none it rejected"), After.BytesSent, BytesAccepted.load());
	return true;
}

} // namespace UE::Trace::Tests

#endif // UE_TRACE_ENABLED && UE_TRACE_STATISTICS_ENABLED

#endif // WITH_DEV_AUTOMATION_TESTS
