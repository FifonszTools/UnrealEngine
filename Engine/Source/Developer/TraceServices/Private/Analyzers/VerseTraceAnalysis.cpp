// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseTraceAnalysis.h"

#include "CborWriter.h"
#include "HAL/LowLevelMemTracker.h"
#include "Serialization/MemoryWriter.h"

// TraceServices
#include "Common/ProviderLock.h"
#include "Common/Utils.h"
#include "Model/TimingProfilerPrivate.h"
#include "TraceServices/Model/AnalysisSession.h"

namespace TraceServices
{

FVerseAnalyzer::FVerseAnalyzer(IAnalysisSession& InSession, FTimingProfilerProvider& InTimingProfilerProvider)
	: Session(InSession)
	, TimingProfilerProvider(InTimingProfilerProvider)
{
}

void FVerseAnalyzer::OnAnalysisBegin(const FOnAnalysisContext& Context)
{
	auto& Builder = Context.InterfaceBuilder;

	// temporary backward compatibility
	Builder.RouteEvent(RouteId_DeclareString,  "VerseVMSampler", "StringEvent");
	Builder.RouteEvent(RouteId_BytecodeSample, "VerseVMSampler", "SampleEvent");
	Builder.RouteEvent(RouteId_NativeSample,   "VerseVMSampler", "NativeSampleEvent");

	Builder.RouteEvent(RouteId_DeclareString,  "Verse", "DeclareString");
	Builder.RouteEvent(RouteId_BytecodeSample, "Verse", "BytecodeSample");
	Builder.RouteEvent(RouteId_NativeSample,   "Verse", "NativeSample");
}

void FVerseAnalyzer::OnAnalysisEnd()
{
	uint32 NumNativeCallSites = 0;
	if (NumSamples > 0)
	{
		FAnalysisSessionEditScope _(Session);
		NumNativeCallSites = TimingProfilerProvider.GetVerseNativeCallSiteCount();
		IEditableTimeline<FTimingProfilerEvent>* Timeline = TimingProfilerProvider.GetVerseEditableTimeline();
		const double EndTime = ComputeLastSampleEndTime(LastSample);
		if (Timeline)
		{
			const int32 LastSampleStackSize = LastSampleStack.Num();
			for (int32 StackIndex = 0; StackIndex < LastSampleStackSize; ++StackIndex)
			{
				Timeline->AppendEndEvent(EndTime);
			}
			// Close the last "bytecode" or "native" event.
			Timeline->AppendEndEvent(EndTime);
		}
		Session.UpdateDurationSeconds(EndTime);
		LastSampleStack.Reset();
	}
	Timers.Reset();
	const int32 NumSampleMetadata = SampleMetadataIds.Num();
	SampleMetadataIds.Empty();

	UE_LOGF(LogTraceServices, Log, "[Verse] Analysis completed (%u timers, %u samples, %u native samples, %u native call sites, %d sample metadata; max stack size = %d).",
		NumVerseTimers, NumSamples, NumNativeSamples, NumNativeCallSites, NumSampleMetadata, MaxStackSize);
}

bool FVerseAnalyzer::OnEvent(uint16 RouteId, EStyle Style, const FOnEventContext& Context)
{
	LLM_SCOPE_BYNAME(TEXT("Insights/FVerseAnalyzer"));

	switch (RouteId)
	{
	case RouteId_DeclareString:
	{
		const auto& EventData = Context.EventData;
		const uint32 Id = EventData.GetValue<uint32>("Id");
		FString Name;
		EventData.GetString("Name", Name);
		// Older runtimes don't trace the procedure's location.
		FString FilePath;
		EventData.GetString("FilePath", FilePath);
		const TCHAR* File = FilePath.IsEmpty() ? nullptr : *FilePath;
		const uint32 Line = EventData.GetValue<uint32>("Line", 0);

		UE_LOGF(LogTraceServices, VeryVerbose, "[Verse] DeclareString Id=0x%X Name=\"%ls\" FilePath=\"%ls\" Line=%u", Id, *Name, *FilePath, Line);

		uint32 TimerId = 0;
		uint32* FoundTimerId = Timers.Find(Id);
		if (FoundTimerId)
		{
			TimerId = *FoundTimerId;
			const FTimingProfilerTimer* Timer = TimingProfilerProvider.GetTimer(TimerId);
			const TCHAR* TimerName = (Timer && Timer->Name) ? Timer->Name : TEXT("");
			if (UnknownTimerName.Equals(TimerName))
			{
				FAnalysisSessionEditScope _(Session);
				TimingProfilerProvider.SetTimerNameAndLocation(TimerId, Name, File, Line);
			}
			else if (!FStringView(Name).Equals(TimerName))
			{
				UE_LOGF(LogTraceServices, Warning, "[Verse] Timer Id=0x%X re-declared with a different name \"%ls\" (was \"%ls\") --> TimerId=%u", Id, *Name, TimerName, TimerId);
			}
			else if (!FStringView(FilePath).Equals((Timer && Timer->File) ? Timer->File : TEXT("")) || Line != (Timer ? Timer->Line : 0u))
			{
				UE_LOGF(LogTraceServices, Warning, "[Verse] Timer Id=0x%X \"%ls\" re-declared at \"%ls\" (%u) (was \"%ls\" (%u)) --> TimerId=%u",
					Id, *Name, *FilePath, Line, (Timer && Timer->File) ? Timer->File : TEXT(""), Timer ? Timer->Line : 0u, TimerId);
			}
			else
			{
				// Expected when the stream contains both the declarations re-sent on connect and the originals (ex. tail or snapshot).
				UE_LOGF(LogTraceServices, VeryVerbose, "[Verse] Duplicated timer Id=0x%X Name=\"%ls\" --> TimerId=%u", Id, *Name, TimerId);
			}
		}
		else
		{
			{
				FAnalysisSessionEditScope _(Session);
				TimerId = TimingProfilerProvider.AddTimer(ETimingProfilerTimerType::VerseSampling, Name, File, Line);
				++NumVerseTimers;
			}
			Timers.Add(Id, TimerId);
		}
		break;
	}
	case RouteId_BytecodeSample:
	case RouteId_NativeSample:
	{
		const auto& EventData = Context.EventData;
		uint64 Cycles = EventData.GetValue<uint64>("Cycles");
		double Time = Cycles != 0 ? Context.EventTime.AsSeconds(Cycles) : LastSample.Time + MaxSampleDuration / 2;
		TArrayView<const uint32> CallstackData = EventData.GetArrayView<uint32>("Callstack");

		TArray<uint32> Callstack;
		Callstack.Reserve(CallstackData.Num());
		for (int32 StackIndex = CallstackData.Num() - 1; StackIndex >= 0; --StackIndex)
		{
			Callstack.Add(CallstackData[StackIndex]);
		}

		// Bytecode Sample Event
		const int32 Offset = EventData.GetValue<int32>("BytecodeOffset", 0);
		const int32 Line = EventData.GetValue<int32>("Line", 0);

		const int32 LastSampleStackSize = LastSampleStack.Num();
		const int32 NewSampleStackSize = Callstack.Num();

		if (NewSampleStackSize > MaxStackSize)
		{
			MaxStackSize = NewSampleStackSize;
		}
		const bool bStackSizeWarning = (NewSampleStackSize >= 256);

		if (RouteId == RouteId_BytecodeSample)
		{
			if (bStackSizeWarning)
			{
				UE_LOGF(LogTraceServices, Warning, "[Verse] BytecodeSample Time=%f [%d callstack frames] BytecodeOffset=%d Line=%d", Time, NewSampleStackSize, Offset, Line);
			}
			else
			{
				UE_LOGF(LogTraceServices, VeryVerbose, "[Verse] BytecodeSample Time=%f [%d callstack frames] BytecodeOffset=%d Line=%d", Time, NewSampleStackSize, Offset, Line);
			}
		}
		else
		{
			if (bStackSizeWarning)
			{
				UE_LOGF(LogTraceServices, Warning, "[Verse] NativeSample Time=%f [%d callstack frames]", Time, NewSampleStackSize);
			}
			else
			{
				UE_LOGF(LogTraceServices, VeryVerbose, "[Verse] NativeSample Time=%f [%d callstack frames]", Time, NewSampleStackSize);
			}
		}

		// Ensure monotonic increase of time values.
		if (!ensure(Time >= LastSample.Time))
		{
			UE_LOGF(LogTraceServices, Warning, "[Verse] Time should increase monotonically (Time=%f < %f)!", Time, LastSample.Time);
			Time = LastSample.Time;
		}

		FSampleTiming Sample;
		Sample.Time = Time;
		Sample.SleepGap = Context.EventTime.AsSecondsAbsolute(EventData.GetValue<uint32>("SleepGap", 0));
		const uint64 RunningSinceCycles = EventData.GetValue<uint64>("RunningSince", 0);
		Sample.bHasRunningSince = (RunningSinceCycles != 0);
		Sample.RunningSinceTime = Sample.bHasRunningSince ? Context.EventTime.AsSeconds(RunningSinceCycles) : 0.0;
		const FSampleGap Gap = ComputeSampleGap(NumSamples > 0 ? &LastSample : nullptr, Sample);
		const int32 StartNewStackIndex = Gap.bShareStack ? ComputeSharedStackSize(LastSampleStack, Callstack) : 0;

		{
			FAnalysisSessionEditScope _(Session);

			FVerseSamplePoint SamplePoint;
			SamplePoint.Time = Time;
			SamplePoint.Type = (RouteId == RouteId_BytecodeSample) ? EVerseSampleType::Bytecode : EVerseSampleType::Native;
			if (RouteId == RouteId_NativeSample)
			{
				++NumNativeSamples;

				// In a native sample with a line, the native is innermost and the line is that of its call. Older runtimes also traced
				// bytecode run from a native callback as native samples, without a line.
				if (NewSampleStackSize > 0 && EventData.GetTypeInfo().GetFieldIndex("Line") >= 0)
				{
					FVerseNativeCallSite CallSite;
					CallSite.NativeTimerId = GetOrAddVerseTimerId(Callstack[NewSampleStackSize - 1]);
					if (NewSampleStackSize > 1)
					{
						CallSite.CallerTimerId = GetOrAddVerseTimerId(Callstack[NewSampleStackSize - 2]);
					}
					CallSite.Line = static_cast<uint32>(Line);
					SamplePoint.NativeCallSiteId = TimingProfilerProvider.AddVerseNativeCallSite(CallSite);
					SamplePoint.NativeDepth = static_cast<uint16>(FMath::Min(NewSampleStackSize - 1, int32(MAX_uint16)));
				}
			}
			TimingProfilerProvider.AddVerseSamplePoint(SamplePoint);

			IEditableTimeline<FTimingProfilerEvent>* Timeline = TimingProfilerProvider.GetVerseEditableTimeline();
			if (Timeline)
			{
				const double EndTime = Gap.PreviousEndTime;
				const double StartTime = Gap.NextStartTime;

				for (int32 StackIndex = StartNewStackIndex; StackIndex < LastSampleStackSize; ++StackIndex)
				{
					Timeline->AppendEndEvent(EndTime);
				}
				if (NumSamples > 0)
				{
					// Close the previous "bytecode" or "native" event.
					Timeline->AppendEndEvent(EndTime);
				}
				for (int32 StackIndex = StartNewStackIndex; StackIndex < NewSampleStackSize; ++StackIndex)
				{
					FTimingProfilerEvent Event;
					Event.TimerIndex = GetOrAddVerseTimerId(Callstack[StackIndex]);
					Timeline->AppendBeginEvent(StartTime, Event);
				}
				if (RouteId == RouteId_BytecodeSample || Line != 0)
				{
					const uint32 MarkerTimerId = (RouteId == RouteId_BytecodeSample) ? GetVerseBytecodeTimerId() : GetVerseNativeTimerId();
					FTimingProfilerEvent Event;
					Event.TimerIndex = GetOrAddSampleMetadata(MarkerTimerId, SamplePoint.NativeCallSiteId, Offset, Line);
					Timeline->AppendBeginEvent(StartTime, Event);
				}
				else
				{
					FTimingProfilerEvent Event;
					Event.TimerIndex = GetVerseNativeTimerId();
					Timeline->AppendBeginEvent(StartTime, Event);
				}
			}
			Session.UpdateDurationSeconds(Time);
		}

		// LastSampleStack = Callstack
		if (StartNewStackIndex < LastSampleStackSize)
		{
			LastSampleStack.RemoveAt(StartNewStackIndex, LastSampleStackSize - StartNewStackIndex, EAllowShrinking::No);
		}
		for (int32 StackIndex = StartNewStackIndex; StackIndex < NewSampleStackSize; ++StackIndex)
		{
			LastSampleStack.Push(Callstack[StackIndex]);
		}

		LastSample = Sample;
		NumSamples++;
		break;
	}
	} // switch (RouteId)

	return true;
}

int32 FVerseAnalyzer::ComputeSharedStackSize(TArrayView<const uint32> PreviousStack, TArrayView<const uint32> NextStack)
{
	const int32 MaxSharedStackSize = FMath::Min(PreviousStack.Num(), NextStack.Num());
	int32 SharedStackSize = 0;
	while (SharedStackSize < MaxSharedStackSize && NextStack[SharedStackSize] == PreviousStack[SharedStackSize])
	{
		++SharedStackSize;
	}
	return SharedStackSize;
}

FVerseAnalyzer::FSampleGap FVerseAnalyzer::ComputeSampleGap(const FSampleTiming* Previous, const FSampleTiming& Next)
{
	FSampleGap Gap;
	if (!Next.bHasRunningSince)
	{
		constexpr double HalfDuration = MaxSampleDuration / 2.0;
		constexpr double Tolerance = 0.5; // 50%; i.e. 1ms for 2ms intervals
		const double PreviousTime = Previous ? Previous->Time : 0.0;
		const double MidTime = (PreviousTime + Next.Time) / 2.0;
		const double UsualEndTime = PreviousTime + HalfDuration;
		const double UsualStartTime = FMath::Max(0.0, Next.Time - HalfDuration);
		Gap.PreviousEndTime = FMath::Min(UsualEndTime, MidTime);
		Gap.NextStartTime = FMath::Max(UsualStartTime, MidTime);
		Gap.bShareStack = UsualStartTime - MaxSampleDuration * Tolerance <= UsualEndTime;
		return Gap;
	}

	const double OneSleepEarlierTime = Next.Time - Next.SleepGap;
	if (!Previous)
	{
		Gap.NextStartTime = FMath::Max(FMath::Min(Next.RunningSinceTime, OneSleepEarlierTime), 0.0);
		Gap.PreviousEndTime = Gap.NextStartTime;
		return Gap;
	}

	Gap.PreviousEndTime = Previous->Time;
	Gap.NextStartTime = FMath::Clamp(FMath::Min(Next.RunningSinceTime, OneSleepEarlierTime), Previous->Time, Next.Time);
	Gap.bShareStack = (Gap.NextStartTime == Previous->Time);
	return Gap;
}

double FVerseAnalyzer::ComputeLastSampleEndTime(const FSampleTiming& Last)
{
	return Last.bHasRunningSince ? Last.Time : Last.Time + MaxSampleDuration / 2.0;
}

uint32 FVerseAnalyzer::GetOrAddSampleMetadata(uint32 LeafTimerId, uint32 NativeCallSiteId, int32 Offset, int32 Line)
{
	const FSampleMetadataKey Key(LeafTimerId, NativeCallSiteId, Offset, Line);
	if (const uint32* MetadataTimerId = SampleMetadataIds.Find(Key))
	{
		return *MetadataTimerId;
	}

	TArray<uint8> CborData;
	{
		CborData.Reserve(32);
		FMemoryWriter MemoryWriter(CborData, false, true);
		FCborWriter CborWriter(&MemoryWriter, ECborEndianness::StandardCompliant);
		CborWriter.WriteContainerStart(ECborCode::Map, 2); // 2 is the FieldCount
		CborWriter.WriteValue("Offset", 6);
		CborWriter.WriteValue((int64)Offset);
		CborWriter.WriteValue("Line", 4);
		CborWriter.WriteValue((int64)Line);
	}

	const uint32 MetadataTimerId = TimingProfilerProvider.AddMetadata(LeafTimerId, MoveTemp(CborData));
	if (NativeCallSiteId != FVerseSamplePoint::InvalidNativeCallSiteId)
	{
		TimingProfilerProvider.SetVerseNativeCallSiteOfMetadata(MetadataTimerId, NativeCallSiteId);
	}
	SampleMetadataIds.Add(Key, MetadataTimerId);
	return MetadataTimerId;
}

uint32 FVerseAnalyzer::GetOrAddVerseTimerId(uint32 StringId)
{
	if (const uint32* FoundTimerId = Timers.Find(StringId))
	{
		return *FoundTimerId;
	}

	// The DeclareString event for this id can arrive after the samples that reference it; the name is set then.
	uint32 TimerId = 0;
	{
		FAnalysisSessionEditScope _(Session);
		TimerId = TimingProfilerProvider.AddTimer(TraceServices::ETimingProfilerTimerType::VerseSampling, UnknownTimerName);
		++NumVerseTimers;
	}
	Timers.Add(StringId, TimerId);
	return TimerId;
}

uint32 FVerseAnalyzer::GetVerseBytecodeTimerId()
{
	if (!BytecodeTimerId)
	{
		FAnalysisSessionEditScope _(Session);
		BytecodeTimerId = TimingProfilerProvider.AddTimer(TraceServices::ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">bytecode"));
		++NumVerseTimers;
	}
	return BytecodeTimerId;
}

uint32 FVerseAnalyzer::GetVerseNativeTimerId()
{
	if (!NativeTimerId)
	{
		FAnalysisSessionEditScope _(Session);
		NativeTimerId = TimingProfilerProvider.AddTimer(TraceServices::ETimingProfilerTimerType::VerseSampling, TEXTVIEW(">native"));
		++NumVerseTimers;
	}
	return NativeTimerId;
}

} // namespace TraceServices
