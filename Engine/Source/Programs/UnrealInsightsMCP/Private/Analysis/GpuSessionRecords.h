// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ChunkedArray.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "GpuStringStore.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

#include <limits>

/**
 * Session-side GPU record types: the GPU data that FGpuEditableProvider writes into the session-owned FGpuData.
 */

// Problems in the GPU data found while loading the trace: a count per kind. trace_open reports them as warnings.
struct FGpuDataErrors
{
	uint32 NumFrameDecodeFailures = 0;  // work intervals dropped: no decoded frame
	uint32 NumEndsWithNoOpenScope = 0;  // work end events dropped: no open work scope
	uint32 NumScopesWithNoMetadata = 0; // work scopes dropped: their timer index is not a metadata id
	uint32 NumDroppedOpenScopes = 0;    // work scopes dropped: the next work scope on the queue began while they were open
	uint32 NumOpenAtEnd = 0;            // work scopes still open at the end of the trace, ended at the last time; their frames are removed
	uint64 NumUnnamedBreadcrumbs = 0;   // breadcrumb events whose timer never got a name
	uint32 NumRedeclarations = 0;       // QueueSpec events for a known queue id with a different name, ignored
	uint64 NumEventsBeforeQueueSpec = 0; // work, wait and breadcrumb begin and end events dropped: before the QueueSpec
	uint64 NumUndecodedScopeNames = 0;  // breadcrumbs whose metadata could not be decoded or stored

	void Add(const FGpuDataErrors& Other)
	{
		NumFrameDecodeFailures += Other.NumFrameDecodeFailures;
		NumEndsWithNoOpenScope += Other.NumEndsWithNoOpenScope;
		NumScopesWithNoMetadata += Other.NumScopesWithNoMetadata;
		NumDroppedOpenScopes += Other.NumDroppedOpenScopes;
		NumOpenAtEnd += Other.NumOpenAtEnd;
		NumUnnamedBreadcrumbs += Other.NumUnnamedBreadcrumbs;
		NumRedeclarations += Other.NumRedeclarations;
		NumEventsBeforeQueueSpec += Other.NumEventsBeforeQueueSpec;
		NumUndecodedScopeNames += Other.NumUndecodedScopeNames;
	}
};

// GPU queue spec from the GPU profiler
struct FGpuQueueInfo
{
	// The engine's queue type of a Graphics queue (FRHIGPUProfiler::FQueue::EType::Graphics).
	static constexpr uint8 GraphicsType = 0;

	uint32 QueueId = 0;
	uint8 Gpu = 0;
	uint8 Index = 0;
	uint8 Type = 0;
	FString Name; // queue type name from the trace, e.g. "Graphics"
	FGpuDataErrors Errors;

	// The scopes whose children are the passes of the queue: the timer name of its scene scopes, else "Frame" (its frame
	// breadcrumbs); empty for a queue with no breadcrumb. PassParentTimerIds: the timers with that name.
	FString PassParentName;
	TArray<uint32> PassParentTimerIds;

	// The queue's display name: GPU<n>-<Name><i>, e.g. "GPU0-Graphics0".
	FString GetDisplayName() const;

	bool IsGraphics() const
	{
		return Type == GraphicsType;
	}

	// The queue the GPU frames start on: GPU0-Graphics0, which every RHI registers.
	bool IsFrameStartQueue() const
	{
		return IsGraphics() && Gpu == 0 && Index == 0;
	}
};

// One GpuWork or GpuWait scope of a GPU queue's work timeline
struct FGpuWorkInterval
{
	double StartTime = 0.0;
	double EndTime = 0.0;
	uint32 Frame = 0;     // GPU frame number (the scope's CBOR metadata), never 0
	bool bIsWait = false; // GpuWait, else GpuWork
};

// One breadcrumb scope of a GPU queue
struct FGpuBreadcrumb
{
	double StartTime = 0.0;
	double EndTime = 0.0;           // StartTime for a zero-length scope
	uint32 NameId = 0;              // index into FGpuScopeNames::Names
	int32 ParentIndex = INDEX_NONE; // the parent record on the same queue
};

// The breadcrumb scopes of a GPU queue, in begin order. They can be several million, so they stay in chunks.
class FGpuBreadcrumbRecords
{
public:
	using FChunks = TChunkedArray<FGpuBreadcrumb, 65536 * sizeof(FGpuBreadcrumb)>;

	// Takes the records. All of them are in use.
	void SetRecords(FChunks&& InChunks)
	{
		Chunks = MoveTemp(InChunks);
		NumKept = Chunks.Num();
	}

	// Leaves only the first InNum records in use.
	void KeepFirst(int32 InNum) { NumKept = FMath::Min(NumKept, InNum); }

	FGpuBreadcrumb& operator[](int32 Index) { return Chunks[Index]; }
	const FGpuBreadcrumb& operator[](int32 Index) const { return Chunks[Index]; }
	int32 Num() const { return NumKept; }
	bool IsEmpty() const { return NumKept == 0; }

private:
	FChunks Chunks;
	int32 NumKept = 0; // the records in use: the first ones of Chunks
};

// The GPU frame of a run of breadcrumb records of a queue
struct FGpuBreadcrumbFrame
{
	int32 FirstRecord = 0; // the first record of the run
	uint32 Frame = 0;      // GPU frame number; 0 before the first work of the queue
};

enum class EGpuScopeKind : uint8
{
	Normal,
	Draw,        // MaterialDrawEvent
	RdgPassName, // RDGEvent: a wrapper when it has a pass inside, seen through structural scopes
	Structural,  // a timer name that starts with ParallelDraw: always a wrapper
};

// One unique timer and payload of a breadcrumb
struct FGpuScopeName
{
	uint32 TimerId = 0;
	uint32 DisplayId = 0; // index into FGpuScopeNames::DisplayNames
};

// The values of a draw (MaterialDrawEvent)
struct FGpuDrawFields
{
	int32 MaterialId = INDEX_NONE; // index into FGpuScopeNames::DrawStrings; INDEX_NONE for a name that is not a draw
	int32 MeshId = INDEX_NONE;
	uint32 Instances = 0;
};

// The names of the breadcrumb scopes, built once after loading, read-only afterwards.
struct FGpuScopeNames
{
	TArray<FGpuScopeName> Names;               // by name id
	FGpuStringStore DisplayNames;              // unique display names; names that differ only by case are two
	TArray<FGpuDrawFields> DrawFields;         // by name id
	FGpuStringStore DrawStrings;               // unique material and mesh names, by the same rule
	TMap<uint32, EGpuScopeKind> KindByTimerId; // a timer not in the map is Normal
	TArray<uint32> SceneScopeTimerIds;         // timers named MobileSceneRender or Scene
	TArray<uint32> FrameTimerIds;              // timers named Frame

	EGpuScopeKind GetKind(uint32 NameId) const;
	bool IsSceneScope(uint32 NameId) const;
};

// Values of one GPU queue over a time window, for trace_gpu_queues
struct FGpuQueueWindowStats
{
	uint32 WorkCount = 0;           // GpuWork intervals that start in the window
	uint32 ZeroLengthWorkCount = 0; // of them, with equal start and end
	double BusySeconds = 0.0;       // whole length of those GpuWork intervals
	double WaitSeconds = 0.0;       // whole length of the GpuWait intervals that start in the window
	int32 NumFramesWithWork = 0;    // distinct frames of those GpuWork intervals
};

// One GPU frame: the values that are not per queue
struct FGpuFrame
{
	uint32 Frame = 0;            // GPU frame number
	double StartTime = 0.0;      // usually the first GpuWork start on GPU0-Graphics0; the full rule is in FGpuData::BuildFrames
	double FirstItemStart = 0.0; // earliest GpuWork or GpuWait start on any queue
	double LastWorkEnd = 0.0;    // latest GpuWork end on any queue (with no GpuWork: latest GpuWait end)
	double UnionSeconds = 0.0;   // length of the union of the frame's GpuWork across queues; on each GPU, other queues' work from its first Graphics GpuWork
	double IdleSeconds = 0.0;    // time in the frame's span with no GpuWork on any queue, of any frame
	double SpanEnd = 0.0;        // next frame's StartTime; LastWorkEnd for the last frame of a range
};

// A run of GPU frames with consecutive numbers. With more than one range, the GPU data has gaps between them (e.g. the gpu
// trace channel turned off for a time).
struct FGpuFrameRange
{
	double StartTime = 0.0; // StartTime of its first frame
	double EndTime = 0.0;   // SpanEnd of its last frame: the region is the spans of its frames
	uint32 StartFrame = 0;  // the smallest frame number
	int32 NumFrames = 0;
	int32 FirstIndex = 0;   // the position of its first frame in FGpuFrames::Frames
};

// One GPU frame on one queue
struct FGpuFrameQueueValues
{
	double BusySeconds = 0.0; // sum of the frame's GpuWork lengths on the queue
	double WaitSeconds = 0.0; // sum of the frame's GpuWait lengths on the queue
	bool bHasWork = false;    // the frame has a GpuWork interval on the queue, zero-length too
};

// The GPU frames whose start is in a time range, for trace_gpu_frame_summary
struct FGpuFrameSummary
{
	struct FQueue
	{
		TArray<double> BusyMs; // one value per frame in the range (0 with no work on the queue), sorted
		TArray<double> WaitMs; // one value per frame in the range, sorted
		int32 NumFramesWithWork = 0;
	};

	int32 FirstFrame = 0; // the frames in the range are FGpuFrames::Frames[FirstFrame, FirstFrame + NumFrames)
	int32 NumFrames = 0;

	// One value per frame in the range, sorted
	TArray<double> GpuTimeMs;      // union of GpuWork across queues
	TArray<double> MaxQueueBusyMs; // the busiest queue's busy time
	TArray<double> IdleMs;         // FGpuFrame::IdleSeconds

	TArray<FQueue> Queues; // one entry per FGpuData::Queues entry, in the same order

	int32 OverBudgetCount = 0;         // frames with a union above the budget
	int32 MaxQueueOverBudgetCount = 0; // frames with a busiest queue's busy time above the budget

	TArray<int32> WorstFrames; // FGpuFrames::Frames indexes, highest union first (equal values: lower frame number first)
};

// The GPU frames of the session, built by FGpuData::BuildFrames after loading, read-only afterwards.
struct FGpuFrames
{
	TArray<FGpuFrame> Frames;                 // in frame number order, which is StartTime order too
	TArray<FGpuFrameRange> FrameRanges;       // in frame number order
	TArray<FGpuFrameQueueValues> FrameQueues; // Frames.Num() x NumQueues, see GetFrameQueue
	int32 NumQueues = 0;                      // FGpuData::Queues.Num()

	void Reset();

	// The Frames index of the frame with this number, from the ranges. INDEX_NONE when there is none.
	int32 FindFrame(uint32 FrameNumber) const;

	const FGpuFrameQueueValues& GetFrameQueue(int32 FrameIndex, int32 QueueIndex) const;

	// From the frame's start to its SpanEnd.
	double GetFrameSpanSeconds(int32 FrameIndex) const;

	double GetFrameMaxQueueBusySeconds(int32 FrameIndex) const;

	// The Frames indexes [OutBegin, OutEnd) of the frames whose StartTime is in [StartTime, EndTime); a negative edge sets
	// no limit.
	void GetFrameIndexRange(double StartTime, double EndTime, int32& OutBegin, int32& OutEnd) const;

	// The frames whose StartTime is in [StartTime, EndTime); a negative edge sets no limit. BudgetMs gives the over
	// budget counts, TopN the length of WorstFrames.
	FGpuFrameSummary ComputeFrameSummary(double StartTime, double EndTime, double BudgetMs, int32 TopN) const;
};

// The earliest begins of one GPU frame's GpuWork and GpuWait scopes, which give the frame's start
struct FGpuFrameStarts
{
	static constexpr double NoStart = std::numeric_limits<double>::max();

	double WorkStart = NoStart;  // GpuWork, on the frame start queue (FGpuQueueInfo::IsFrameStartQueue)
	double WaitStart = NoStart;  // GpuWait, on the frame start queue
	double FirstStart = NoStart; // GpuWork or GpuWait, on any queue

	void Add(double StartTime, bool bIsWait, bool bIsStartQueue)
	{
		FirstStart = FMath::Min(FirstStart, StartTime);
		if (bIsStartQueue)
		{
			double& Start = bIsWait ? WaitStart : WorkStart;
			Start = FMath::Min(Start, StartTime);
		}
	}

	// WorkStart, else WaitStart. NoStart with neither: then the start depends on the frames around it, which
	// FGpuData::BuildFrames sets.
	double GetStart() const
	{
		return WorkStart != NoStart ? WorkStart : WaitStart;
	}
};

// GPU profiler data of the session
struct FGpuData
{
	TArray<FGpuQueueInfo> Queues;
	TMap<uint32, TArray<FGpuWorkInterval>> WorkIntervals; // by queue id, in start order once BuildFrames has run
	FGpuDataErrors Errors; // the sum of the queues' Errors

	TMap<uint32, FGpuBreadcrumbRecords> Breadcrumbs;            // by queue id
	TMap<uint32, TArray<FGpuBreadcrumbFrame>> BreadcrumbFrames; // by queue id, in record order
	FGpuScopeNames ScopeNames;

	// Whole-trace values of the intervals of all queues, kept while loading, then set again by BuildFrames for the intervals
	// it keeps. The times are valid only when there is an interval.
	uint64 NumWorkIntervals = 0;
	uint64 NumWaitIntervals = 0;
	double EarliestStartTime = std::numeric_limits<double>::max();
	double LatestEndTime = std::numeric_limits<double>::lowest();
	uint64 NumWorkEvents = 0;         // GpuWork and GpuWait begin and end events, also those of dropped intervals
	uint64 NumFrameZeroIntervals = 0; // GpuWork and GpuWait intervals of GPU frame 0, dropped (see MakeNoKeptIntervalsWarning)
	// Queue id --> the work, wait and breadcrumb begin and end events of a queue with no QueueSpec in the trace, dropped.
	// Such a queue is not in Queues.
	TMap<uint32, uint64> NumEventsByUndeclaredQueue;

	// Per-frame values, built by BuildFrames after loading, read-only afterwards.
	FGpuFrames FrameList;
	int32 NumIncompleteFrames = 0;            // frames removed by BuildFrames
	uint64 NumIncompleteFrameIntervals = 0;   // their GpuWork and GpuWait intervals, removed from WorkIntervals
	uint64 NumDrawEventScopes = 0;            // MaterialDrawEvent breadcrumbs, all queues
	uint64 NumRdgPassNameScopes = 0;          // RDGEvent breadcrumbs (RDG pass names), all queues
	uint64 NumBreadcrumbs = 0;                // breadcrumbs of all timers, unnamed ones too, all queues

	// The problems in the GPU data found while loading the trace: one string for each kind with a count above 0,
	// with the queues (the ids of those not declared), then MakeNoKeptIntervalsWarning. Empty for good data.
	TArray<FString> MakeLoadWarnings() const;

	bool HasGpuWork() const;
	bool HasGpuWait() const;

	// True when the trace declares GPU queues but has no GpuWork, GpuWait or breadcrumb scope, kept or dropped, so there
	// is no GPU time. The null RHI (-nullrhi) declares one graphics queue and sends only frame boundaries. A scope before
	// its queue's QueueSpec, or on a queue with none, counts too (NumEventsBeforeQueueSpec, NumEventsByUndeclaredQueue).
	// TraceServices' analyzer drops a work end without its begin (a trace that starts inside a scope) before the provider
	// sees it: such an end is not a scope.
	bool HasNoGpuScopes() const;

	// True when GPU work, wait or breadcrumb events were dropped while loading for a reason other than GPU frame 0: no
	// frame number, no metadata, an end with no open scope, before their queue's QueueSpec, or on a queue without one.
	// Each reason has its load warning.
	bool HasDroppedGpuEvents() const;

	// For GPU data with GpuWork or GpuWait intervals in GPU frame 0, which is dropped, or with dropped events
	// (HasDroppedGpuEvents), but no interval kept: says that the trace has no GPU times. When frame 0 holds all the
	// intervals, that this is why; else, that no interval was kept, how many frame 0 holds, and that events were dropped,
	// as the load warnings before it say. Empty for any other GPU data. The analyzer gives work the frame number of its
	// queue's last frame boundary, 0 before the first; a boundary carries the number of the frame it ends, and the
	// engine's first frame is 0, so in a trace from the engine's start frame 0 lasts until the second boundary. Frame 0
	// is dropped in every trace; it leaves no GPU time only when it holds all the intervals.
	FString MakeNoKeptIntervalsWarning() const;

	// The earliest interval start and the latest interval end, on any queue. 0 and 0 when there is no interval.
	void GetTimeSpan(double& OutStart, double& OutEnd) const;

	// One entry per Queues entry, in the same order. An interval counts, with its whole length, when it starts in
	// [StartTime, EndTime). Zero-length intervals too. An empty window (EndTime <= StartTime)
	// counts no interval.
	TArray<FGpuQueueWindowStats> ComputeQueueWindowStats(double StartTime, double EndTime) const;

	// Fills FrameList from WorkIntervals. A frame number with a GpuWork or a GpuWait interval on any queue is a frame. The
	// incomplete frames are removed, with their intervals on every queue: the frame before each jump in the frame numbers,
	// the frame with the largest number (its work can be cut by the end of the trace), and InIncompleteFrames (frames that
	// lost a scope while loading). The starts, the spans and the idle times are set after, on the frames kept.
	void BuildFrames(const TSet<uint32>& InIncompleteFrames);
};
