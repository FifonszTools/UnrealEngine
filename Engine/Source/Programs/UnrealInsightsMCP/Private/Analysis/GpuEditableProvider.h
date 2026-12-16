// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/ChunkedArray.h"
#include "Containers/HashTable.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "TraceServices/Model/TimingProfiler.h"

#include "GpuSessionRecords.h"

#include <limits>

namespace TraceAnalysisCore
{

/**
 * IEditableTimingProfilerProvider for TraceServices' GPU profiler analyzer (CreateGpuProfilerAnalyzer)
 *
 * MCP Server only: it writes into the session-owned FGpuData.
 *
 * Keeps the GPU queues and each queue's work timeline: GpuWork / GpuWait intervals with the GPU frame
 * number the analyzer attaches as CBOR metadata ({"Frame": N}). Keeps one record per breadcrumb scope, per queue,
 * with its parent, its GPU frame and the id of its name (timer and payload); Finalize() builds the names once every
 * SetTimerName and metadata spec has arrived, and counts the breadcrumbs with no name.
 *
 * Timer ids start at 1: the GPU analyzer treats timer id 0 as invalid.
 */
class FGpuEditableProvider
	: public TraceServices::ITimingProfilerProvider
	, public TraceServices::ITimingProfilerTimerReader
	, public TraceServices::IEditableTimingProfilerProvider
{
public:
	// InGpuData is the session-owned destination. The session must outlive this provider.
	FGpuEditableProvider(TraceServices::IAnalysisSession& InSession, FGpuData& InGpuData);

	// Call once, after analysis: moves the work intervals and their whole-trace values into GpuData, fills the Errors
	// of GpuData and its queues, and frees the analysis-only state.
	void Finalize();

private:
	static constexpr uint32 NoName = ~0u;

	// A metadata id (what AddMetadata returns) is the complement of an index, so it is never a timer id. This bit of
	// the index tells the array: set for BreadcrumbMetadatas, clear for WorkMetadatas.
	static constexpr uint32 BreadcrumbMetadataBit = 1u << 30;

	// One AddMetadata call with a {"Frame": N} payload: the payload of a GpuWork or GpuWait scope
	struct FWorkMetadata
	{
		uint32 TimerId = 0;
		uint32 Frame = 0; // GPU frame number
	};

	// One AddMetadata call with any other payload: the payload of a breadcrumb
	struct FBreadcrumbMetadata
	{
		uint32 TimerId = 0;
		uint32 NameId = NoName; // NoName when the name could not be stored
	};

	// One unique timer and payload of a breadcrumb
	struct FPendingScopeName
	{
		uint32 TimerId = 0;
		uint32 PayloadOffset = 0; // into PendingPayloads
		uint32 PayloadSize = 0;   // 0 for a breadcrumb with no metadata
	};

	// A queue's work timeline: GpuWork and GpuWait scopes.
	class FWorkTimeline : public TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>
	{
	public:
		explicit FWorkTimeline(const FGpuEditableProvider* InProvider)
			: Provider(InProvider)
		{
		}

		virtual void AppendBeginEvent(double StartTime, const TraceServices::FTimingProfilerEvent& Event) override;
		virtual void AppendEndEvent(double EndTime) override;
		virtual double GetLastTimestamp() const override
		{
			return LastTime;
		}

		// Ends the scope still open at the end of the trace at the last time, like the engine's timeline. Its frame is
		// incomplete.
		void CloseOpenScope();

		TArray<FGpuWorkInterval> Intervals;
		FGpuDataErrors Errors;

		// The frames of the scopes dropped by AppendBeginEvent and of the scope still open at the end of the trace: they lost
		// work, so FGpuData::BuildFrames removes them. Not frame 0 or a scope with no frame, which keep no interval.
		TSet<uint32> IncompleteFrames;

		// Running values of Intervals, updated as each interval is added.
		uint32 NumWorkIntervals = 0;
		uint32 NumWaitIntervals = 0;
		double EarliestStartTime = std::numeric_limits<double>::max();
		double LatestEndTime = std::numeric_limits<double>::lowest();

		// The begin and end events the analyzer sent, also those of dropped intervals; not the ends CloseOpenScope adds.
		uint32 NumEvents = 0;
		// Intervals of frame 0, dropped.
		uint32 NumFrameZeroIntervals = 0;

		// The frame of the last GpuWork or GpuWait begin with a frame number: the GPU frame of the breadcrumbs that follow
		// on the queue. 0 before the first one.
		uint32 CurrentFrame = 0;

	private:
		struct FOpenScope
		{
			double StartTime = 0.0;
			uint32 TimerIndex = 0;
		};

		// Ends the open scope at EndTime and keeps it as an interval, or counts why it is dropped.
		void EndScope(double EndTime);

		// Adds the scope's frame to IncompleteFrames.
		void AddIncompleteFrame(const FOpenScope& Scope);

		const FGpuEditableProvider* Provider;
		// GpuWork and GpuWait scopes do not nest, so a queue has at most one open scope.
		TOptional<FOpenScope> OpenScope;
		double LastTime = 0.0;
	};

	// A queue's breadcrumb timeline: keeps one record per scope, and counts the scopes per timer.
	class FBreadcrumbTimeline : public TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>
	{
	public:
		// InWorkTimeline is the work timeline of the same queue.
		FBreadcrumbTimeline(FGpuEditableProvider* InProvider, const FWorkTimeline* InWorkTimeline)
			: Provider(InProvider)
			, WorkTimeline(InWorkTimeline)
		{
		}

		virtual void AppendBeginEvent(double StartTime, const TraceServices::FTimingProfilerEvent& Event) override;
		virtual void AppendEndEvent(double EndTime) override;
		virtual double GetLastTimestamp() const override
		{
			return LastTime;
		}

		// Ends the scopes still open at the end of the trace at the last time.
		void CloseOpenScopes();

		// Moves the records out, with no copy.
		void MoveRecordsTo(FGpuBreadcrumbRecords& OutRecords);

		TMap<uint32, uint64> CountsByTimerId;
		TArray<FGpuBreadcrumbFrame> Frames; // one entry each time the GPU frame of the records changes

	private:
		// The records, in begin order. It can hold several million elements.
		FGpuBreadcrumbRecords::FChunks Records;
		FGpuEditableProvider* Provider;
		const FWorkTimeline* WorkTimeline;
		TArray<int32> OpenRecords; // the stack of the open scopes, as record indexes
		double LastTime = 0.0;
	};

	// ITimingProfilerProvider -- read side the GPU analyzer uses through GetReadProvider()
	virtual bool ReadTimeline(uint32 Index, TFunctionRef<void(const Timeline&)> Callback) const override
	{
		// Not called by the GPU analyzer.
		return false;
	}
	virtual uint32 GetTimelineCount() const override
	{
		// Not called by the GPU analyzer.
		return 0;
	}
	virtual void EnumerateTimelines(TFunctionRef<void(const Timeline&)> Callback) const override
	{
		// Not called by the GPU analyzer.
	}
	virtual bool GetCpuThreadTimelineIndex(uint32 ThreadId, uint32& OutTimelineIndex) const override
	{
		// Not called by the GPU analyzer.
		return false;
	}
	virtual const TraceServices::ITimingProfilerTimerReader& GetTimerReader() const override
	{
		return *this;
	}
	virtual uint32 GetOriginalTimerIdFromMetadata(uint32 MetadataTimerId) const override; // also in ITimingProfilerTimerReader
	virtual const TraceServices::FMetadataSpec* GetMetadataSpec(uint32 MetadataSpecId) const override;

	// ITimingProfilerTimerReader
	virtual uint32 GetTimerCount() const override;
	virtual const TraceServices::FTimingProfilerTimer* GetTimer(uint32 TimerId) const override;

	// IEditableTimingProfilerProvider -- methods called by the GPU analyzer
	virtual uint32 AddTimer(TraceServices::ETimingProfilerTimerType Type) override;
	virtual void SetTimerName(uint32 TimerId, FStringView Name) override;
	virtual void SetMetadataSpec(uint32 TimerId, uint32 MetadataSpecId) override;
	virtual uint32 AddMetadataSpec(TraceServices::FMetadataSpec&& Spec) override;
	virtual const TraceServices::ITimingProfilerProvider* GetReadProvider() const override
	{
		return this;
	}
	virtual uint32 AddMetadata(uint32 MainTimerId, TArray<uint8>&& Metadata) override;
	virtual TArrayView<uint8> GetEditableMetadata(uint32 MetadataTimerId) override;
	virtual void AddGpuQueue(uint32 QueueId, uint8 GPU, uint8 Index, uint8 Type, const TCHAR* Name) override;
	// The analyzer asks for a queue's timeline once for each begin or end event it appends, and drops the event when the
	// queue has no timeline yet: these two count such events in NumEventsWithNoQueueSpec.
	virtual TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>* GetGpuQueueEditableTimeline(uint32 QueueId) override;
	virtual TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>* GetGpuQueueWorkEditableTimeline(uint32 QueueId) override;
	virtual TraceServices::IEditableTimeline<TraceServices::FTimingProfilerEvent>& GetCpuThreadEditableTimeline(uint32 ThreadId) override;

	TraceServices::IAnalysisSession& Session;
	FGpuData& GpuData;

	// Timers, indexed by timer id. Entry 0 is reserved (invalid id).
	TArray<TraceServices::FTimingProfilerTimer> Timers;
	TArray<TraceServices::FMetadataSpec> MetadataSpecs;
	TMultiMap<uint32, uint32> MetadataSpecMap; // hash of the Format and field name pointers --> metadata spec id

	// nullptr for a queue with no QueueSpec
	FGpuQueueInfo* FindQueue(uint32 QueueId);

	// True for the analyzer's GpuWait timer.
	bool IsGpuWaitTimer(uint32 TimerId) const;

	// True for a timer named Frame. Follows the timer names as they are set, so a begin event can ask.
	bool IsFrameTimer(uint32 TimerId) const
	{
		return TimerId < uint32(FrameTimers.Num()) && FrameTimers[TimerId];
	}

	// The name id of a breadcrumb payload of a timer: an index into PendingNames, added on first use.
	uint32 InternScopeName(uint32 TimerId, TConstArrayView<uint8> Payload);

	TConstArrayView<uint8> GetPendingPayload(const FPendingScopeName& Pending) const
	{
		// No payload is stored when every breadcrumb has an empty one.
		return Pending.PayloadSize > 0
			? MakeArrayView(PendingPayloads.GetData() + Pending.PayloadOffset, Pending.PayloadSize)
			: TConstArrayView<uint8>();
	}

	// The name id and the timer id of a breadcrumb, from the timer index of its begin event.
	uint32 ResolveScopeName(uint32 TimerIndex, uint32& OutTimerId);

	// Fills GpuData.ScopeNames from PendingNames, with the final timer names and metadata specs, and UndecodedNames.
	void BuildScopeNames();

	void SetScopeKinds(FGpuScopeNames& Names) const;

	// The entry of a metadata id, or nullptr when the id is a timer id, is out of range, or is of the other kind.
	const FWorkMetadata* FindWorkMetadata(uint32 MetadataTimerId) const;
	const FBreadcrumbMetadata* FindBreadcrumbMetadata(uint32 MetadataTimerId) const;

	// Every metadata entry: there is one per event with metadata. Freed by Finalize().
	// The breadcrumb entries are not one array, for the same reason as the records of a breadcrumb timeline.
	static constexpr uint32 MetadataChunkBytes = 65536 * sizeof(FBreadcrumbMetadata);
	TArray<FWorkMetadata> WorkMetadatas;
	TChunkedArray<FBreadcrumbMetadata, MetadataChunkBytes> BreadcrumbMetadatas;

	// Every unique timer and payload of a breadcrumb, indexed by name id. Freed by Finalize().
	TArray<FPendingScopeName> PendingNames;
	TArray<uint8> PendingPayloads;           // the payload of each name that has one
	FHashTable PendingNameIds{ 65536 };      // hash of the timer id and the payload --> the name ids with that hash
	TMap<uint32, uint32> NameIdByTimerId;    // breadcrumbs with no metadata: timer id --> name id
	uint32 UnknownNameId = NoName;           // the name of the breadcrumbs whose metadata entry has no name; added on first use
	TBitArray<> UndecodedNames;              // by name id: the payload could not be decoded or stored. Freed by Finalize().
	TBitArray<> FrameTimers;                 // by timer id: the timer is named Frame. Freed by Finalize().

	TMap<uint32, TUniquePtr<FWorkTimeline>> WorkTimelines;
	TMap<uint32, TUniquePtr<FBreadcrumbTimeline>> BreadcrumbTimelines;

	// Queue id --> the begin and end events the analyzer dropped while the queue had no QueueSpec (no timeline). Finalize()
	// moves the counts into the queue's Errors, or GpuData.NumEventsByUndeclaredQueue for a queue never declared.
	TMap<uint32, uint64> NumEventsWithNoQueueSpec;
};

} // namespace TraceAnalysisCore
