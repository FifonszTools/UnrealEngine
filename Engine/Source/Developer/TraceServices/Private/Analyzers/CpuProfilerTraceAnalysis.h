// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Templates/Tuple.h"

// TraceAnalysis
#include "Trace/Analyzer.h"

// TraceServices
#include "Model/MonotonicTimeline.h"
#include "TraceServices/Model/TimingProfiler.h"

namespace TraceServices
{

class IAnalysisSession;
class IEditableTimingProfilerProvider;
class IEditableThreadProvider;

class FCpuProfilerAnalyzer
	: public UE::Trace::IAnalyzer
{
public:
	FCpuProfilerAnalyzer(IAnalysisSession& Session, IEditableTimingProfilerProvider& InEditableTimingProfilerProvider, IEditableThreadProvider& InEditableThreadProvider);
	~FCpuProfilerAnalyzer();
	virtual void OnAnalysisBegin(const FOnAnalysisContext& Context) override;
	virtual void OnAnalysisEnd(/*const FOnAnalysisEndContext& Context*/) override;
	virtual bool OnEvent(uint16 RouteId, EStyle Style, const FOnEventContext& Context) override;

private:
	struct FEventScopeState
	{
		uint64 StartCycle;
		uint32 EventTypeId;
	};

	struct FPendingEvent
	{
		uint64 Cycle;
		double Time;
		uint32 TimerId;
	};

	struct FCoroutineState
	{
		uint64 Id = 0;
		uint32 ResumeNumber = 0; // 0 when the trace does not number the resumes of the coroutine

		// Size of the scope stack below the CPU scoped timers of the coroutine, its "Coroutine" timer included.
		int32 ScopeBase = 0;
	};

	// An execution of a coroutine, from a resume to the suspension that follows it.
	//
	// The CPU scoped timers a slice begins again are the timers open when the slice before it suspended, which is the slice
	// with the resume number before its own. The two can be traced by different threads, whose buffers are analyzed in any
	// order, so a slice is only kept from the first of these two events that is analyzed to the second:
	// - The suspension first: the timers open at it, until the next slice resumes and takes them over.
	// - The resume first: a placeholder for each timer it begins again, until the slice before it suspends and names them.
	//
	// A timer stays <unknown> when:
	// - The trace does not number the resumes of the coroutine (EventBatchV4 and older, or a resume traced without a number).
	// - The slice before its own is not in the trace, or only in part. That slice is waited for until the analysis ends.
	struct FCoroutineSlice
	{
		TArray<uint32> PlaceholderIds; // placeholder of each CPU scoped timer begun again at the resume, outermost first
		TArray<uint32> SuspendedTimerIds; // each CPU scoped timer open at the suspension, outermost first
		bool bSuspended = false;
	};

	using FCoroutineSliceKey = TPair<uint64, uint32>; // CoroutineId, resume number

	struct FThreadState
	{
		uint32 ThreadId = 0;
		TArray<FEventScopeState> ScopeStack;
		TArray<FCoroutineState> Coroutines; // the coroutines that are executing on the thread, innermost last
		TArray<FPendingEvent> PendingEvents;
		IEditableTimeline<FTimingProfilerEvent>* Timeline = nullptr;
		uint64 LastCycle = 0;
		bool bShouldIgnorePendingEvents = false; // becomes true when we detect first pending event with incorrect timestamp (i.e < LastCycle)
		double LastPendingEventTime = 0;
		int32 MetadataEventsDepth = 0;
	};

	struct FTimerInfo
	{
		uint32 Id;
		uint32 Count;
	};

	enum : uint16
	{
		RouteId_EventSpec,
		RouteId_EndThread,
		RouteId_EventBatch, // backward compatibility
		RouteId_EventBatchV2, // backward compatibility; from here on in version order, which gives the version of a batch
		RouteId_EventBatchV3,
		RouteId_EventBatchV4,
		RouteId_EventBatchV5,
		RouteId_EndCapture, // backward compatibility
		RouteId_CpuScope,
		RouteId_MetadataSpec,
		RouteId_Metadata,
	};

	void ProcessBuffer(const FEventTime& EventTime, FThreadState& ThreadState, const uint8* BufferPtr, uint32 BufferSize);
	void ProcessBufferV2(const FEventTime& EventTime, FThreadState& ThreadState, const uint8* BufferPtr, uint32 BufferSize, int32 Version);
	void DispatchPendingEvents(uint64& LastCycle, uint64 CurrentCycle, FThreadState& ThreadState, const FPendingEvent*& PendingCursor, int32& RemainingPending, bool bIsBeginEvent);
	void DispatchRemainingPendingEvents(FThreadState& ThreadState);
	void EndOpenEvents(FThreadState& ThreadState, double Timestamp);
	void OnCpuScopeEnter(const FOnEventContext& Context);
	void OnCpuScopeLeave(const FOnEventContext& Context);
	void OnEventSpec(const FOnEventContext& Context);
	void OnMetadataSpec(const FOnEventContext& Context);

	uint32 GetOrAddTimer(uint32 SpecId);
	uint32 AddCpuTimer(uint32 SpecId, const TCHAR* TimerName, const TCHAR* File = nullptr, uint32 Line = 0); // returns the TimerId
	uint32 DefineMergedTimer(uint32 SpecId, const TCHAR* TimerName, const TCHAR* File, uint32 Line); // returns the TimerId
	uint32 DefineUniqueTimer(uint32 SpecId, const TCHAR* TimerName, const TCHAR* File, uint32 Line); // returns the TimerId
	const TCHAR* GetTimerName(uint32 TimerId) const;
	void SetTimerName(uint32 SpecId, uint32 TimerId, const TCHAR* TimerName);

	FThreadState& GetOrAddThreadState(uint32 ThreadId);

	// Gives the timer to begin again for each of the TimerCount CPU scoped timers that a slice resumes with, outermost first.
	void RestoreCoroutineTimers(uint64 CoroutineId, uint32 ResumeNumber, int32 TimerCount, TArray<uint32, TInlineAllocator<8>>& OutTimerIds);
	// Hands the TimerCount CPU scoped timers open on top of the scope stack to the slice that resumes the coroutine next.
	void SuspendCoroutineTimers(const FThreadState& ThreadState, const FCoroutineState& Coroutine, int32 TimerCount);
	// Points a placeholder, and the placeholders that wait for it, at the timer they stand for.
	void ResolveCoroutinePlaceholder(uint32 PlaceholderId, uint32 TimerId);

private:
	IAnalysisSession& Session;
	IEditableTimingProfilerProvider& EditableTimingProfilerProvider;
	IEditableThreadProvider& EditableThreadProvider;

	TMap<uint32, FThreadState*> ThreadStatesMap;
	TMap<uint32, uint32> SpecIdToTimerIdMap; // SpecId --> TimerId
	TMap<uint64, FTimerInfo> ScopeNameToTimerIdMap; // (uint64)Name --> FTimerInfo
	TMap<uint32, uint32> MetadataIdToTimerIdMap; // MetadataId --> TimerId
	TMap<FCoroutineSliceKey, FCoroutineSlice> CoroutineSlices; // the slices that wait for the slice before or after them
	TMap<uint32, TArray<uint32>> CoroutinePlaceholderAliases; // placeholder, or metadata timer, without a name yet --> the placeholders that get the same name

	uint32 CoroutineTimerId = ~0;
	uint32 CoroutineUnknownTimerId = ~0;
	uint32 MetadataUnknownTimerId = ~0;
	uint64 TotalEventSize = 0;
	uint64 TotalScopeCount = 0;
	double BytesPerScope = 0.0;

	uint32 NumTimerWarnings = 0;
	static constexpr uint32 NumMaxWarnings = 100;
};

} // namespace TraceServices
