// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityEventCache.h"

#include "Common/ProviderLock.h"
#include "Math/NumericLimits.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/ValueOrError.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"

namespace UE::Mass::Trace
{

namespace Private
{
/** Game frame data the cache needs from the analysis session. */
struct FGameFrameState
{
	/** Start time of the first game frame, unset while analysis has not reached it. */
	TOptional<double> FirstFrameStartTime;

	/** Start time of the newest analyzed game frame. */
	double NewestFrameStartTime = 0.0;

	bool bAnalysisComplete = false;
};

FGameFrameState ReadGameFrameState(const TraceServices::IAnalysisSession& Session)
{
	TraceServices::FAnalysisSessionReadScope SessionReadScope(Session);
	FGameFrameState State;
	State.bAnalysisComplete = Session.IsAnalysisComplete();

	const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(Session);
	const uint64 FrameCount = FrameProvider.GetFrameCount(TraceFrameType_Game);
	if (FrameCount > 0)
	{
		const TraceServices::FFrame* FirstFrame = FrameProvider.GetFrame(TraceFrameType_Game, 0);
		const TraceServices::FFrame* NewestFrame = FrameProvider.GetFrame(TraceFrameType_Game, FrameCount - 1);
		if (FirstFrame != nullptr && NewestFrame != nullptr)
		{
			State.FirstFrameStartTime = FirstFrame->StartTime;
			State.NewestFrameStartTime = NewestFrame->StartTime;
		}
	}
	return State;
}
} // namespace Private

void FEntityEventCache::Update(
	const IMassTraceProvider& Provider,
	const TSharedRef<const TraceServices::IAnalysisSession>& Session)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FEntityEventCache::Update);
	check(IsInGameThread());

	if (!IndexedSession.HasSameObject(&Session.Get()))
	{
		// Each analysis session has its own provider, so the indices built from the previous one are dropped.
		FWriteScopeLock WriteLock(CacheLock);
		OwnerIndices.Reset();
		IndexedEventCount = 0;
		LastUpdateCounter = 0;
		LastIndexBeforeTime = -1.0;
		FirstGameFrameStartTime.Reset();
		IndexedSession = Session;
		++Version;
	}

	const Private::FGameFrameState FrameState = Private::ReadGameFrameState(*Session);
	if (!FrameState.FirstFrameStartTime.IsSet())
	{
		// Event times are converted against the first game frame, so nothing is indexed before analysis reaches it.
		return;
	}
	FirstGameFrameStartTime = FrameState.FirstFrameStartTime;

	// The frame index of an event at or after the newest frame start is not final until the next frame start is analyzed.
	// Such an event waits for that frame or for the end of analysis.
	const double IndexBeforeTime = FrameState.bAnalysisComplete ? TNumericLimits<double>::Max() : FrameState.NewestFrameStartTime;

	FAppendedRanges AppendedRanges;
	{
		TraceServices::FProviderReadScopeLock ReadLock(Provider);
		const uint64 CurrentCounter = Provider.GetUpdateCounter();
		if (CurrentCounter == LastUpdateCounter && IndexBeforeTime == LastIndexBeforeTime)
		{
			return;
		}
		LastUpdateCounter = CurrentCounter;
		LastIndexBeforeTime = IndexBeforeTime;

		FWriteScopeLock WriteLock(CacheLock);

		const uint64 TotalEvents = Provider.GetEntityEventCount();
		if (TotalEvents < IndexedEventCount)
		{
			OwnerIndices.Reset();
			IndexedEventCount = 0;
			++Version;
		}

		if (TotalEvents == IndexedEventCount)
		{
			return;
		}

		// Nothing can be indexed while the first pending event is held, so the pending events are not enumerated.
		const TValueOrError<FEntityEventRecord, void> FirstPendingEvent = Provider.GetEntityEvent(IndexedEventCount);
		if (FirstPendingEvent.HasValue() && FirstPendingEvent.GetValue().ProfileTime >= IndexBeforeTime)
		{
			return;
		}

		uint64 NewIndexedEventCount = IndexedEventCount;
		bool bHoldingRemainingEvents = false;
		Provider.EnumerateEntityEvents(IndexedEventCount, TotalEvents - IndexedEventCount,
			[this, &AppendedRanges, &NewIndexedEventCount, &bHoldingRemainingEvents, IndexBeforeTime]
			(const FEntityEventRecord& Record, uint64 /*EventIndex*/)
			{
				// The indexed events stay a prefix of the provider's events, so everything after the first held event waits with it.
				bHoldingRemainingEvents = bHoldingRemainingEvents || Record.ProfileTime >= IndexBeforeTime;
				if (bHoldingRemainingEvents)
				{
					return;
				}

				FOwnerEventIndex& OwnerIndex = OwnerIndices.FindOrAdd(Record.OwnerId);
				TArray<FCachedEntityEventRecord>& Events = OwnerIndex.EntityEvents.FindOrAdd(Record.Entity);
				AppendedRanges.FindOrAdd(TPair<uint64, uint64>(Record.OwnerId, Record.Entity), Events.Num());
				FCachedEntityEventRecord& CachedRecord = Events.AddDefaulted_GetRef();
				static_cast<FEntityEventRecord&>(CachedRecord) = Record;
				if (Record.ArchetypeID != 0)
				{
					OwnerIndex.ArchetypeEntities.FindOrAdd(Record.ArchetypeID).Add(Record.Entity);
					OwnerIndex.ActiveArchetypeIds.Add(Record.ArchetypeID);
				}
				++NewIndexedEventCount;
			});

		if (NewIndexedEventCount == IndexedEventCount)
		{
			return;
		}
		IndexedEventCount = NewIndexedEventCount;
		++Version;
	}

	ConvertTimesToRecordingTime(*Session, AppendedRanges);

	// Sort each touched entity's events by ProfileTime so consumers can rely on ascending
	// chronological order.  We use ProfileTime rather than Time (ElapsedTime) because
	// ElapsedTime freezes during pauses - events in different frames can share the
	// same ElapsedTime value, and sorting by it could interleave frames and break
	// the FrameIndex-based batching in ResolveArchetypesAtScrubTime.
	// A stable sort keeps events sharing a ProfileTime in trace order across the repeated sorts of an entity.
	{
		FWriteScopeLock WriteLock(CacheLock);
		for (const FAppendedRanges::ElementType& Appended : AppendedRanges)
		{
			OwnerIndices[Appended.Key.Key].EntityEvents[Appended.Key.Value].StableSort(
				[](const FCachedEntityEventRecord& A, const FCachedEntityEventRecord& B)
				{
					return A.ProfileTime < B.ProfileTime;
				});
		}
	}
}

void FEntityEventCache::ConvertTimesToRecordingTime(const TraceServices::IAnalysisSession& Session, const FAppendedRanges& AppendedRanges)
{
	TraceServices::FAnalysisSessionReadScope SessionReadScope(Session);
	const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(Session);

	// For new traces, Event.Time is already in ElapsedTime (recording time) space -
	// set at trace emission via FMassTrace::SetRecordingTime / FObjectTrace::GetWorldElapsedTime.
	//
	// For old traces that lack the RecordingTime field, the analyzer falls back to
	// ProfileTime for Event.Time (Time == ProfileTime). These are raw absolute values
	// that are incomparable to the RewindDebugger's ElapsedTime-based scrub time.
	// Normalize them relative to the first frame's start time so they become
	// approximately comparable (not pause-aligned, but functional).
	// Each event is visited exactly once, on the update that appended it, so the normalization cannot be applied twice.
	// Update only indexes events once the first game frame is known, so every old-trace event gets normalized.
	const double ProfileStart = FirstGameFrameStartTime.GetValue();

	FWriteScopeLock WriteLock(CacheLock);
	for (const FAppendedRanges::ElementType& Appended : AppendedRanges)
	{
		TArray<FCachedEntityEventRecord>& Events = OwnerIndices[Appended.Key.Key].EntityEvents[Appended.Key.Value];
		for (int32 Index = Appended.Value; Index < Events.Num(); ++Index)
		{
			FCachedEntityEventRecord& Event = Events[Index];
			Event.FrameIndex = FrameProvider.GetFrameNumberForTimestamp(TraceFrameType_Game, Event.ProfileTime);

			// Events from old traces have Time == ProfileTime (analyzer fallback).
			// Events with proper RecordingTime (Time != ProfileTime) are left untouched.
			if (Event.Time == Event.ProfileTime)
			{
				Event.Time -= ProfileStart;
			}
		}
	}
}

const FEntityEventCache::FOwnerEventIndex* FEntityEventCache::FindOwnerIndex(const uint64 OwnerId) const
{
	if (OwnerId != 0)
	{
		if (const FOwnerEventIndex* Exact = OwnerIndices.Find(OwnerId))
		{
			return Exact;
		}
		// Pre-OwnerId traces emit OwnerId 0 for every event.
		// Fall back to key 0 only when the cache contains untagged events exclusively.
		if (OwnerIndices.Num() == 1)
		{
			return OwnerIndices.Find(0);
		}
		return nullptr;
	}

	return OwnerIndices.Find(0);
}

TConstArrayView<FEntityEventCache::FCachedEntityEventRecord> FEntityEventCache::GetEntityEvents(const uint64 EntityId, const uint64 OwnerId) const
{
	FReadScopeLock ReadLock(CacheLock);
	if (OwnerId != 0)
	{
		if (const FOwnerEventIndex* OwnerIndex = FindOwnerIndex(OwnerId))
		{
			if (const TArray<FCachedEntityEventRecord>* Events = OwnerIndex->EntityEvents.Find(EntityId))
			{
				return MakeArrayView(*Events);
			}
		}
		return {};
	}

	if (const FOwnerEventIndex* LegacyIndex = OwnerIndices.Find(0))
	{
		if (const TArray<FCachedEntityEventRecord>* Events = LegacyIndex->EntityEvents.Find(EntityId))
		{
			return MakeArrayView(*Events);
		}
	}
	for (const TPair<uint64, FOwnerEventIndex>& Pair : OwnerIndices)
	{
		if (Pair.Key == 0)
		{
			continue;
		}
		if (const TArray<FCachedEntityEventRecord>* Events = Pair.Value.EntityEvents.Find(EntityId))
		{
			return MakeArrayView(*Events);
		}
	}
	return {};
}

int32 FEntityEventCache::CountOwnersForEntity(const uint64 EntityId) const
{
	FReadScopeLock ReadLock(CacheLock);
	int32 MatchingOwnerCount = 0;
	for (const TPair<uint64, FOwnerEventIndex>& Pair : OwnerIndices)
	{
		if (const TArray<FCachedEntityEventRecord>* Events = Pair.Value.EntityEvents.Find(EntityId))
		{
			if (!Events->IsEmpty())
			{
				++MatchingOwnerCount;
			}
		}
	}
	return MatchingOwnerCount;
}

const TSet<uint64>* FEntityEventCache::GetEntitiesForArchetype(const uint64 ArchetypeId, const uint64 OwnerId) const
{
	FReadScopeLock ReadLock(CacheLock);
	if (const FOwnerEventIndex* OwnerIndex = FindOwnerIndex(OwnerId))
	{
		return OwnerIndex->ArchetypeEntities.Find(ArchetypeId);
	}
	return nullptr;
}

const TSet<uint64>& FEntityEventCache::GetActiveArchetypeIds(const uint64 OwnerId) const
{
	static const TSet<uint64> EmptySet;
	FReadScopeLock ReadLock(CacheLock);
	if (const FOwnerEventIndex* OwnerIndex = FindOwnerIndex(OwnerId))
	{
		return OwnerIndex->ActiveArchetypeIds;
	}
	return EmptySet;
}

bool FEntityEventCache::HasData() const
{
	FReadScopeLock ReadLock(CacheLock);
	for (const TPair<uint64, FOwnerEventIndex>& Pair : OwnerIndices)
	{
		if (Pair.Value.EntityEvents.Num() > 0)
		{
			return true;
		}
	}
	return false;
}

} // namespace UE::Mass::Trace
