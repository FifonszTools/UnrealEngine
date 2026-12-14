// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnalysisServicePrivate.h"
#include "Analyzers/CpuProfilerTraceAnalysis.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Model/ThreadsPrivate.h"
#include "Model/TimingProfilerPrivate.h"
#include "ProfilingDebugging/MiscTrace.h"
#include "Templates/SharedPointer.h"
#include "Tests/TraceServicesTestNames.h"

// TraceAnalysis
#include "Trace/Analysis.h"
#include "Trace/DataStream.h"
#include "Trace/OutDataStream.h"
#include "Trace/TraceWriter.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace TraceServices
{

////////////////////////////////////////////////////////////////////////////////////////////////////
// CPU scoped timers of a coroutine
//
// A coroutine that suspends with CPU scoped timers open begins them again when it resumes, possibly on another thread.
// A thread keeps its CPU events in a buffer and sends them in one CpuProfiler.EventBatchV5 event (see
// CpuProfilerTrace.cpp; EventBatchV3 or V4 in older traces), so the suspension and the resume that follows it can be analyzed in either order. The timers a
// slice begins again must only depend on the resume numbers, not on the order the batches are analyzed in.
//
// The test below writes a trace in memory with FTraceWriter, analyzes it with FCpuProfilerAnalyzer and checks the
// scopes of each thread with their frames, and the metadata of the scopes of the timer that has one.
////////////////////////////////////////////////////////////////////////////////////////////////////

namespace CpuProfilerCoroutineTestHelpers
{
	constexpr uint64 StartCycle = 1000 * 1000 * 1000;
	constexpr uint64 CycleFrequency = 1000 * 1000;

	static uint64 ToCycle(double Time)
	{
		return StartCycle + uint64(FMath::RoundToInt64(Time * double(CycleFrequency)));
	}

	// The events that a thread sends in one CpuProfiler.EventBatchV3, V4 or V5 event, encoded as FCpuProfilerTrace
	// does (CpuProfilerTrace.cpp). The first event has the cycle of its time, each of the others has the number of cycles
	// since the event before it.
	class FCpuBatch
	{
	public:
		explicit FCpuBatch(int32 InVersion)
			: Version(InVersion)
		{
		}

		FCpuBatch& Begin(double Time, uint32 SpecId)
		{
			AddCycle(Time, 1);
			AddSpecWord(uint64(SpecId) << 1);
			return *this;
		}

		FCpuBatch& BeginWithMetadata(double Time, uint32 MetadataId)
		{
			AddCycle(Time, 1);
			AddSpecWord((uint64(MetadataId) << 1) | 1);
			return *this;
		}

		FCpuBatch& End(double Time)
		{
			AddCycle(Time, 0);
			return *this;
		}

		// Only an EventBatchV5 has resume numbers. 0 is a resume without a number.
		FCpuBatch& Resume(double Time, uint64 CoroutineId, uint32 TimerCount, uint32 ResumeNumber = 0)
		{
			AddCycle(Time, 3);
			AddVarInt(CoroutineId);
			AddVarInt(TimerCount);
			if (Version >= 5)
			{
				AddSpecWord(ResumeNumber);
			}
			return *this;
		}

		FCpuBatch& Suspend(double Time, uint32 TimerCount)
		{
			AddCycle(Time, 2);
			AddVarInt(TimerCount);
			return *this;
		}

		// The frame of the thread from here on, which an EventBatchV4 or V5 has.
		FCpuBatch& Frame(uint32 FrameNumber)
		{
			PendingFrame = FrameNumber;
			return *this;
		}

		// The thread has no frame from here on.
		FCpuBatch& NoFrame()
		{
			PendingFrame = UnknownFrame;
			return *this;
		}

		int32 GetVersion() const
		{
			return Version;
		}

		const TArray<uint8>& GetData() const
		{
			return Data;
		}

	private:
		void AddCycle(double Time, uint64 EventType)
		{
			const uint64 Cycle = ToCycle(Time);
			AddVarInt(((Cycle - LastCycle) << 2) | EventType);
			LastCycle = Cycle;
		}

		// As FCpuProfilerTraceInternal::EncodeSpec does.
		void AddSpecWord(uint64 SpecWord)
		{
			if (Version >= 4)
			{
				if (PendingFrame >= 0)
				{
					const int64 Delta = PendingFrame - LastFrame;
					const uint64 ZigZag = (uint64(Delta) << 1) ^ uint64(Delta >> 63);
					AddVarInt(1 + FMath::Min<uint64>(ZigZag, 3));
					if (ZigZag >= 3)
					{
						AddVarInt(ZigZag);
					}
					LastFrame = PendingFrame;
				}
				else if (PendingFrame == UnknownFrame)
				{
					AddVarInt(0);
				}
				PendingFrame = SameFrame;
				SpecWord += 5;
			}
			AddVarInt(SpecWord);
		}

		void AddVarInt(uint64 Value)
		{
			uint8 Buffer[10];
			uint8* BufferPtr = Buffer;
			FTraceUtils::Encode7bit(Value, BufferPtr);
			Data.Append(Buffer, int32(BufferPtr - Buffer));
		}

		TArray<uint8> Data;
		uint64 LastCycle = 0;
		static constexpr int64 SameFrame = -1;
		static constexpr int64 UnknownFrame = -2;

		int64 LastFrame = 0;
		int64 PendingFrame = SameFrame; // the frame to write a record for before the next spec word
		int32 Version = 0;
	};

	class FMemoryOutDataStream : public UE::Trace::IOutDataStream
	{
	public:
		virtual int32 Write(void* InData, uint32 Size) override
		{
			Data.Append(static_cast<const uint8*>(InData), int32(Size));
			return int32(Size);
		}

		TArray<uint8> Data;
	};

	class FMemoryInDataStream : public UE::Trace::IInDataStream
	{
	public:
		explicit FMemoryInDataStream(TConstArrayView<uint8> InData)
			: Data(InData)
		{
		}

		virtual int32 Read(void* OutData, uint32 Size) override
		{
			const int32 ReadSize = FMath::Min(int32(Size), Data.Num() - Offset);
			FMemory::Memcpy(OutData, Data.GetData() + Offset, ReadSize);
			Offset += ReadSize;
			return ReadSize;
		}

	private:
		TConstArrayView<uint8> Data;
		int32 Offset = 0;
	};

	// Writes a trace with the CpuProfiler events, declared as CpuProfilerTrace.cpp declares them.
	class FCpuTestTraceWriter
	{
	public:
		FCpuTestTraceWriter()
			: Writer(DataStream)
		{
			using namespace UE::Trace;

			Writer.SetCustomClock(CycleFrequency, []()
				{
					return StartCycle;
				}, StartCycle, 0.0);
			Writer.Begin();

			SpecEventId = Writer.DeclareEvent(ANSITEXTVIEW("CpuProfiler"), ANSITEXTVIEW("EventSpec"), ETraceWriterEventFlags::ImportantNoSync)
				.Field(ANSITEXTVIEW("Id"), ETraceWriterFieldType::Uint32)
				.Field(ANSITEXTVIEW("Name"), ETraceWriterFieldType::AnsiString)
				.End();

			MetadataEventId = Writer.DeclareEvent(ANSITEXTVIEW("CpuProfiler"), ANSITEXTVIEW("Metadata"), ETraceWriterEventFlags::NoSync)
				.Field(ANSITEXTVIEW("Id"), ETraceWriterFieldType::Uint32)
				.Field(ANSITEXTVIEW("SpecId"), ETraceWriterFieldType::Uint32)
				.Field(ANSITEXTVIEW("Metadata"), ETraceWriterFieldType::ArrayFlag | ETraceWriterFieldType::Uint8)
				.End();

			BatchV3EventId = Writer.DeclareEvent(ANSITEXTVIEW("CpuProfiler"), ANSITEXTVIEW("EventBatchV3"), ETraceWriterEventFlags::NoSync)
				.Field(ANSITEXTVIEW("Data"), ETraceWriterFieldType::ArrayFlag | ETraceWriterFieldType::Uint8)
				.End();

			BatchV4EventId = Writer.DeclareEvent(ANSITEXTVIEW("CpuProfiler"), ANSITEXTVIEW("EventBatchV4"), ETraceWriterEventFlags::NoSync)
				.Field(ANSITEXTVIEW("Data"), ETraceWriterFieldType::ArrayFlag | ETraceWriterFieldType::Uint8)
				.End();

			BatchV5EventId = Writer.DeclareEvent(ANSITEXTVIEW("CpuProfiler"), ANSITEXTVIEW("EventBatchV5"), ETraceWriterEventFlags::NoSync)
				.Field(ANSITEXTVIEW("Data"), ETraceWriterFieldType::ArrayFlag | ETraceWriterFieldType::Uint8)
				.End();
		}

		uint32 RegisterThread(const ANSICHAR* ThreadName)
		{
			return Writer.RegisterThread(ThreadName);
		}

		void Spec(uint32 SpecId, const ANSICHAR* Name)
		{
			Writer.SetCurrentThreadImportants();
			Writer.WriteEvent(SpecEventId)
				.Field(0, SpecId)
				.Field(1, FAnsiStringView(Name))
				.End();
		}

		void Metadata(uint32 ThreadId, uint32 MetadataId, uint32 SpecId, TConstArrayView<uint8> Payload)
		{
			Writer.SetCurrentThread(ThreadId);
			Writer.WriteEvent(MetadataEventId)
				.Field(0, MetadataId)
				.Field(1, SpecId)
				.Field(2, static_cast<const void*>(Payload.GetData()), uint32(Payload.Num()))
				.End();
		}

		void Batch(uint32 ThreadId, const FCpuBatch& CpuBatch)
		{
			Writer.SetCurrentThread(ThreadId);
			const uint32 BatchEventIds[] = { BatchV3EventId, BatchV4EventId, BatchV5EventId };
			Writer.WriteEvent(BatchEventIds[CpuBatch.GetVersion() - 3])
				.Field(0, static_cast<const void*>(CpuBatch.GetData().GetData()), uint32(CpuBatch.GetData().Num()))
				.End();
		}

		bool End(FAutomationTestBase& Test)
		{
			Writer.End();

			bool bSuccess = true;
			for (FString Error = Writer.GetLastError(); !Error.IsEmpty(); Error = Writer.GetLastError())
			{
				Test.AddError(FString::Printf(TEXT("FTraceWriter error: %s"), *Error));
				bSuccess = false;
			}
			return bSuccess;
		}

		TConstArrayView<uint8> GetData() const
		{
			return DataStream.Data;
		}

	private:
		FMemoryOutDataStream DataStream;
		UE::Trace::FTraceWriter Writer;
		uint32 SpecEventId = 0;
		uint32 MetadataEventId = 0;
		uint32 BatchV3EventId = 0;
		uint32 BatchV4EventId = 0;
		uint32 BatchV5EventId = 0;
	};

	// An analysis session with a thread provider and a timing profiler provider, for the analysis of a trace with
	// FCpuProfilerAnalyzer.
	class FCpuTestAnalysis
	{
	public:
		FCpuTestAnalysis()
			: Session(0, TEXT("CpuProfilerCoroutineTest"), TUniquePtr<UE::Trace::IInDataStream>())
		{
			FAnalysisSessionEditScope EditScope(Session);

			ThreadProvider = MakeShared<FThreadProvider>(Session);
			Session.AddProvider(GetThreadProviderName(), ThreadProvider, ThreadProvider);

			TimingProfilerProvider = MakeShared<FTimingProfilerProvider>(Session);
			Session.AddProvider(GetTimingProfilerProviderName(), TimingProfilerProvider, TimingProfilerProvider);
		}

		void Analyze(TConstArrayView<uint8> TraceData)
		{
			FMemoryInDataStream DataStream(TraceData);
			FCpuProfilerAnalyzer CpuProfilerAnalyzer(Session, *TimingProfilerProvider, *ThreadProvider);

			UE::Trace::FAnalysisContext Context;
			Context.AddAnalyzer(CpuProfilerAnalyzer);
			Context.Process(DataStream).Wait();
		}

		// The scopes of a thread, each as "<timer name> <start time>-<end time> depth <depth>", with " frame <frame>"
		// after it when the frame is known, in the order of the timeline.
		TArray<FString> ReadScopes(uint32 ThreadId) const
		{
			constexpr double InfiniteTime = std::numeric_limits<double>::infinity();

			TArray<FString> Scopes;
			uint32 TimelineIndex = 0;
			if (TimingProfilerProvider->GetCpuThreadTimelineIndex(ThreadId, TimelineIndex))
			{
				const ITimingProfilerTimerReader& TimerReader = TimingProfilerProvider->GetTimerReader();
				TimingProfilerProvider->ReadTimeline(TimelineIndex, [&TimerReader, &Scopes](const ITimingProfilerProvider::Timeline& Timeline)
					{
						Timeline.EnumerateEvents(-InfiniteTime, InfiniteTime, [&TimerReader, &Scopes](double StartTime, double EndTime, uint32 Depth, const FTimingProfilerEvent& Event)
							{
								const FTimingProfilerTimer* Timer = TimerReader.GetTimer(Event.TimerIndex);
								FString Scope = FString::Printf(TEXT("%s %.2f-%.2f depth %u"), Timer && Timer->Name ? Timer->Name : TEXT("(no timer)"), StartTime, EndTime, Depth);
								if (Event.FrameNumber != FTimingProfilerEvent::NullFrameNumber)
								{
									Scope += FString::Printf(TEXT(" frame %u"), Event.FrameNumber);
								}
								Scopes.Add(MoveTemp(Scope));
								return EEventEnumerate::Continue;
							});
					});
			}
			return Scopes;
		}

		// The metadata of the scopes of a thread with the given timer name, each as "<start time> <metadata as hex>", in
		// the order of the timeline.
		TArray<FString> ReadMetadata(uint32 ThreadId, FStringView TimerName) const
		{
			constexpr double InfiniteTime = std::numeric_limits<double>::infinity();

			TArray<FString> Metadatas;
			uint32 TimelineIndex = 0;
			if (TimingProfilerProvider->GetCpuThreadTimelineIndex(ThreadId, TimelineIndex))
			{
				const ITimingProfilerTimerReader& TimerReader = TimingProfilerProvider->GetTimerReader();
				TimingProfilerProvider->ReadTimeline(TimelineIndex, [&TimerReader, &Metadatas, TimerName](const ITimingProfilerProvider::Timeline& Timeline)
					{
						Timeline.EnumerateEvents(-InfiniteTime, InfiniteTime, [&TimerReader, &Metadatas, TimerName](double StartTime, double EndTime, uint32 Depth, const FTimingProfilerEvent& Event)
							{
								const FTimingProfilerTimer* Timer = TimerReader.GetTimer(Event.TimerIndex);
								if (Timer && Timer->Name && TimerName == Timer->Name)
								{
									const TArrayView<const uint8> Metadata = TimerReader.GetMetadata(Event.TimerIndex);
									Metadatas.Add(FString::Printf(TEXT("%.2f %s"), StartTime, *BytesToHex(Metadata.GetData(), Metadata.Num())));
								}
								return EEventEnumerate::Continue;
							});
					});
			}
			return Metadatas;
		}

		FAnalysisSession Session;

	private:
		TSharedPtr<FThreadProvider> ThreadProvider;
		TSharedPtr<FTimingProfilerProvider> TimingProfilerProvider;
	};

	static void TestScopes(FAutomationTestBase& Test, const FString& What, const TArray<FString>& Scopes, const TArray<FString>& ExpectedScopes)
	{
		if (Scopes != ExpectedScopes)
		{
			Test.AddError(FString::Printf(TEXT("%s: got %d scopes [%s], expected %d scopes [%s]."), *What,
				Scopes.Num(), *FString::Join(Scopes, TEXT(", ")), ExpectedScopes.Num(), *FString::Join(ExpectedScopes, TEXT(", "))));
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Timers begun again by a resume
//
// Coroutine 7 runs four slices on the threads X, Y, Z and X again, with timers open across each suspension, one of them
// with metadata. Its resumes are numbered, so each slice begins the timers of the slice before it again, under their
// names.
//
// Coroutine 15 has slices with the numbers of coroutine 7's first two, and another timer open: a slice only continues
// a suspension of its own coroutine.
//
// Coroutine 17 suspends with a timer count that wrapped below zero, which a slice that ends a scope it did not begin
// traces: its scopes end there, and the scope that its thread has open around the slice stays open. Its next slice
// resumes with that count, and begins no timers again.
//
// Coroutine 21 resumes coroutine 23 inside its own slice, and both suspend with a timer open: each suspension hands on
// the timers of its own coroutine.
//
// Coroutine 25 suspends in frame 7 and resumes in frame 9: the scopes of a slice, also the ones it begins again, have
// the frame the slice resumed in. Thread X has a scope in an EventBatchV4 with frame 3.
//
// Coroutine 27 resumes one frame after the scope around it began, then on a thread whose frame is not known any more:
// its second slice has no frame.
//
// A timer that is begun again stays <unknown> when:
// - The resume has no number: coroutine 13 in EventBatchV3 events, and coroutine 9 with the number 0 in EventBatchV5
//   events. Both suspend with a named timer open before that.
// - The slice before it is not in the trace: coroutine 11, whose first slice in the trace has the number 5.
// - The slice before it suspended with more timers than it had open: coroutine 19, with one timer open and a count
//   of 2. Its "Coroutine" timer is not one of them.
//
// The batches of a thread are analyzed in the order the thread sent them. The test analyzes the threads in each of
// their 6 orders, and with the Metadata event before and after all the batches: a resume is analyzed before or after
// the suspension it continues, and both before or after the metadata of the timer. The timer with metadata keeps its
// metadata in each slice.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCpuProfilerCoroutineTimersTest,
	TRACESERVICES_TEST_NAME("CpuProfiler.CoroutineTimers"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FCpuProfilerCoroutineTimersTest::RunTest(const FString& Parameters)
{
	using namespace CpuProfilerCoroutineTestHelpers;

	constexpr uint32 OuterSpecId = 1;
	constexpr uint32 InnerSpecId = 2;
	constexpr uint32 OtherSpecId = 3;
	constexpr uint32 MetaSpecId = 4;
	constexpr uint32 MetaMetadataId = 1;
	const uint8 MetaPayload[] = { 0x18, 0x64 }; // CBOR: the unsigned integer 100

	enum EThread : int32
	{
		X,
		Y,
		Z,
		ThreadCount,
	};
	const ANSICHAR* const ThreadNames[ThreadCount] = { "Thread X", "Thread Y", "Thread Z" };
	const int32 ThreadOrders[][ThreadCount] = { { X, Y, Z }, { X, Z, Y }, { Y, X, Z }, { Y, Z, X }, { Z, X, Y }, { Z, Y, X } };

	const TArray<FString> ExpectedScopes[ThreadCount] =
	{
		// Thread X
		{
			TEXT("Coroutine 0.30-0.40 depth 0"),
			TEXT("Outer 0.35-0.40 depth 1"),
			TEXT("Other 0.50-0.60 depth 0"),
			TEXT("Coroutine 0.70-0.90 depth 0"),
			TEXT("<unknown> 0.70-0.80 depth 1"),
			TEXT("Other 0.92-0.96 depth 0 frame 3"),
			TEXT("Coroutine 1.00-1.30 depth 0"),
			TEXT("Outer 1.10-1.30 depth 1"),
			TEXT("Meta 1.15-1.30 depth 2"),
			TEXT("Inner 1.20-1.30 depth 3"),
			TEXT("Coroutine 4.00-4.30 depth 0"),
			TEXT("Outer 4.00-4.20 depth 1"),
			TEXT("Meta 4.00-4.10 depth 2"),
			TEXT("Coroutine 5.00-5.20 depth 0"),
			TEXT("Outer 5.10-5.20 depth 1"),
			TEXT("Other 9.90-10.25 depth 0"),
			TEXT("Coroutine 10.00-10.20 depth 1"),
			TEXT("Outer 10.10-10.20 depth 2"),
			TEXT("Coroutine 12.00-12.20 depth 0"),
			TEXT("Outer 12.10-12.20 depth 1"),
			TEXT("Other 19.00-19.40 depth 0 frame 4"),
			TEXT("Coroutine 19.10-19.30 depth 1 frame 5"),
			TEXT("Outer 19.20-19.30 depth 2 frame 5"),
		},
		// Thread Y
		{
			TEXT("Coroutine 2.00-2.30 depth 0"),
			TEXT("Outer 2.00-2.30 depth 1"),
			TEXT("Meta 2.00-2.30 depth 2"),
			TEXT("Inner 2.00-2.10 depth 3"),
			TEXT("Other 2.20-2.30 depth 3"),
			TEXT("Coroutine 6.00-6.20 depth 0"),
			TEXT("<unknown> 6.00-6.10 depth 1"),
			TEXT("Coroutine 9.00-9.20 depth 0"),
			TEXT("Other 9.00-9.10 depth 1"),
			TEXT("Coroutine 11.00-11.30 depth 0"),
			TEXT("Other 11.10-11.20 depth 1"),
			TEXT("Coroutine 14.00-14.50 depth 0"),
			TEXT("Outer 14.10-14.50 depth 1"),
			TEXT("Coroutine 14.20-14.40 depth 2"),
			TEXT("Inner 14.30-14.40 depth 3"),
			TEXT("Other 17.00-17.40 depth 0 frame 7"),
			TEXT("Coroutine 17.10-17.30 depth 1 frame 7"),
			TEXT("Outer 17.20-17.30 depth 2 frame 7"),
			TEXT("Other 20.00-20.40 depth 0 frame 6"),
			TEXT("Coroutine 20.10-20.30 depth 1"),
			TEXT("Outer 20.10-20.20 depth 2"),
		},
		// Thread Z
		{
			TEXT("Coroutine 3.00-3.30 depth 0"),
			TEXT("Outer 3.00-3.30 depth 1"),
			TEXT("Meta 3.00-3.30 depth 2"),
			TEXT("Other 3.00-3.10 depth 3"),
			TEXT("Coroutine 7.00-7.20 depth 0"),
			TEXT("<unknown> 7.00-7.10 depth 1"),
			TEXT("Coroutine 8.00-8.20 depth 0"),
			TEXT("Other 8.10-8.20 depth 1"),
			TEXT("Coroutine 13.00-13.30 depth 0"),
			TEXT("<unknown> 13.00-13.20 depth 1"),
			TEXT("<unknown> 13.00-13.10 depth 2"),
			TEXT("Coroutine 15.00-15.20 depth 0"),
			TEXT("Inner 15.00-15.10 depth 1"),
			TEXT("Coroutine 16.00-16.20 depth 0"),
			TEXT("Outer 16.00-16.10 depth 1"),
			TEXT("Coroutine 18.00-18.20 depth 0 frame 9"),
			TEXT("Outer 18.00-18.10 depth 1 frame 9"),
		},
	};

	// The start time and the metadata of each "Meta" scope.
	const TArray<FString> ExpectedMetadatas[ThreadCount] =
	{
		{ TEXT("1.15 1864"), TEXT("4.00 1864") }, // Thread X
		{ TEXT("2.00 1864") }, // Thread Y
		{ TEXT("3.00 1864") }, // Thread Z
	};

	for (const bool bLateMetadata : { false, true })
	{
		for (const int32* ThreadOrder : ThreadOrders)
		{
			FCpuTestTraceWriter Trace;

			// The threads are registered in the order their events are written, which is the order they are analyzed in.
			const uint32 EarlyThreadId = Trace.RegisterThread("Early");
			uint32 ThreadIds[ThreadCount] = {};
			for (int32 OrderIndex = 0; OrderIndex < ThreadCount; ++OrderIndex)
			{
				ThreadIds[ThreadOrder[OrderIndex]] = Trace.RegisterThread(ThreadNames[ThreadOrder[OrderIndex]]);
			}
			const uint32 LateThreadId = Trace.RegisterThread("Late");

			Trace.Spec(OuterSpecId, "Outer");
			Trace.Spec(InnerSpecId, "Inner");
			Trace.Spec(OtherSpecId, "Other");
			Trace.Spec(MetaSpecId, "Meta");

			if (!bLateMetadata)
			{
				Trace.Metadata(EarlyThreadId, MetaMetadataId, MetaSpecId, MetaPayload);
			}

			for (int32 OrderIndex = 0; OrderIndex < ThreadCount; ++OrderIndex)
			{
				const int32 Thread = ThreadOrder[OrderIndex];
				const uint32 ThreadId = ThreadIds[Thread];
				if (Thread == X)
				{
					// Older traces have EventBatchV3 events, or EventBatchV4 with task timing.
					Trace.Batch(ThreadId, FCpuBatch(3).Resume(0.30, 13, 0).Begin(0.35, OuterSpecId).Suspend(0.40, 1));
					Trace.Batch(ThreadId, FCpuBatch(3).Begin(0.50, OtherSpecId).End(0.60));
					Trace.Batch(ThreadId, FCpuBatch(3).Resume(0.70, 13, 1).End(0.80).Suspend(0.90, 0));
					Trace.Batch(ThreadId, FCpuBatch(4).Frame(3).Begin(0.92, OtherSpecId).End(0.96));

					Trace.Batch(ThreadId, FCpuBatch(5).Resume(1.00, 7, 0, 1).Begin(1.10, OuterSpecId).BeginWithMetadata(1.15, MetaMetadataId).Begin(1.20, InnerSpecId).Suspend(1.30, 3));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(4.00, 7, 2, 4).End(4.10).End(4.20).Suspend(4.30, 0));

					Trace.Batch(ThreadId, FCpuBatch(5).Resume(5.00, 9, 0, 0).Begin(5.10, OuterSpecId).Suspend(5.20, 1));

					Trace.Batch(ThreadId, FCpuBatch(5).Begin(9.90, OtherSpecId).Resume(10.00, 17, 0, 1).Begin(10.10, OuterSpecId).Suspend(10.20, MAX_uint32).End(10.25));

					Trace.Batch(ThreadId, FCpuBatch(5).Resume(12.00, 19, 0, 1).Begin(12.10, OuterSpecId).Suspend(12.20, 2));

					Trace.Batch(ThreadId, FCpuBatch(5).Frame(4).Begin(19.00, OtherSpecId).Frame(5).Resume(19.10, 27, 0, 1).Begin(19.20, OuterSpecId).Suspend(19.30, 1).End(19.40));
				}
				else if (Thread == Y)
				{
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(2.00, 7, 3, 2).End(2.10).Begin(2.20, OtherSpecId).Suspend(2.30, 3));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(6.00, 9, 1, 0).End(6.10).Suspend(6.20, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(9.00, 15, 1, 2).End(9.10).Suspend(9.20, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(11.00, 17, MAX_uint32, 2).Begin(11.10, OtherSpecId).End(11.20).Suspend(11.30, MAX_uint32));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(14.00, 21, 0, 1).Begin(14.10, OuterSpecId).Resume(14.20, 23, 0, 1).Begin(14.30, InnerSpecId).Suspend(14.40, 1).Suspend(14.50, 1));
					Trace.Batch(ThreadId, FCpuBatch(5).Frame(7).Begin(17.00, OtherSpecId).Resume(17.10, 25, 0, 1).Begin(17.20, OuterSpecId).Suspend(17.30, 1).End(17.40));
					Trace.Batch(ThreadId, FCpuBatch(5).Frame(6).Begin(20.00, OtherSpecId).NoFrame().Resume(20.10, 27, 1, 2).End(20.20).Suspend(20.30, 0).End(20.40));
				}
				else
				{
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(3.00, 7, 3, 3).End(3.10).Suspend(3.30, 2));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(7.00, 11, 1, 5).End(7.10).Suspend(7.20, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(8.00, 15, 0, 1).Begin(8.10, OtherSpecId).Suspend(8.20, 1));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(13.00, 19, 2, 2).End(13.10).End(13.20).Suspend(13.30, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(15.00, 23, 1, 2).End(15.10).Suspend(15.20, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Resume(16.00, 21, 1, 2).End(16.10).Suspend(16.20, 0));
					Trace.Batch(ThreadId, FCpuBatch(5).Frame(9).Resume(18.00, 25, 1, 2).End(18.10).Suspend(18.20, 0));
				}
			}

			if (bLateMetadata)
			{
				Trace.Metadata(LateThreadId, MetaMetadataId, MetaSpecId, MetaPayload);
			}

			if (!Trace.End(*this))
			{
				return false;
			}

			FCpuTestAnalysis Analysis;
			Analysis.Analyze(Trace.GetData());

			FAnalysisSessionReadScope ReadScope(Analysis.Session);
			for (int32 Thread = 0; Thread < ThreadCount; ++Thread)
			{
				const FString What = FString::Printf(TEXT("%hs, with the threads analyzed in the order %hs, %hs, %hs and the Metadata event %s"),
					ThreadNames[Thread], ThreadNames[ThreadOrder[0]], ThreadNames[ThreadOrder[1]], ThreadNames[ThreadOrder[2]], bLateMetadata ? TEXT("last") : TEXT("first"));
				TestScopes(*this, What, Analysis.ReadScopes(ThreadIds[Thread]), ExpectedScopes[Thread]);
				TestScopes(*this, What + TEXT(", metadata"), Analysis.ReadMetadata(ThreadIds[Thread], TEXTVIEW("Meta")), ExpectedMetadatas[Thread]);
			}
		}
	}

	return !HasAnyErrors();
}

} // namespace TraceServices

#endif // WITH_DEV_AUTOMATION_TESTS
