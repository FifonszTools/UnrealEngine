// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStreamProducer.h"

#include "StateStreamDebugRenderer.h"
#include "StateStreamManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"

#if DO_CHECK
namespace UE::StateStream::Private
{
	namespace
	{
		/** The producer of each write scope this thread holds, in opening order: a few at most, so only deep nesting allocates */
		thread_local TArray<const FStateStreamProducer*, TInlineAllocator<4>> ThreadScopeProducers;
	}

	bool IsInWriteScope(const FStateStreamProducer* Producer)
	{
		return Producer && ThreadScopeProducers.Contains(Producer);
	}

	bool IsInStreamWriteScope(const IStateStream& StateStream)
	{
		// Read off the producer thread: a scope on it keeps the producer alive
		const FStateStreamLane* Lane = StateStream.GetBoundLane();
		return Lane && IsInWriteScope(Lane->LaneProducer);
	}
}
#endif

#if CSV_PROFILER_STATS
namespace UE::StateStream::Private
{
	namespace
	{
		/** Records what a lane tick's close did, a stat per count. A count of zero is not recorded, the streams closed and the ticks
		 *  retained aside: a capture records every seal of every frame, and most seals write little. */
		void RecordCloseCounts(const FTickCloseCounts& CloseCounts)
		{
#define STATESTREAM_CSV_CLOSE_COUNT(StatName, Value) \
			if ((Value) != 0) \
			{ \
				CSV_CUSTOM_STAT(StateStream, StatName, Value, ECsvCustomStatOp::Accumulate); \
			}

			CSV_CUSTOM_STAT(StateStream, StreamCloses, CloseCounts.NumStreams, ECsvCustomStatOp::Accumulate);
			STATESTREAM_CSV_CLOSE_COUNT(QuietStreamCloses, CloseCounts.NumQuietStreams);
			STATESTREAM_CSV_CLOSE_COUNT(SkippedStreamCloses, CloseCounts.NumSkippedStreams);
			STATESTREAM_CSV_CLOSE_COUNT(EntitiesCreated, CloseCounts.NumCreatedEntities);
			STATESTREAM_CSV_CLOSE_COUNT(EntitiesDeleted, CloseCounts.NumDeletedEntities);
			STATESTREAM_CSV_CLOSE_COUNT(PagesListed, CloseCounts.NumListedPages);
			STATESTREAM_CSV_CLOSE_COUNT(ValuesWritten, CloseCounts.NumWrittenValues);
			STATESTREAM_CSV_CLOSE_COUNT(ValuesMoved, CloseCounts.NumCloseValues);
			CSV_CUSTOM_STAT(StateStream, RetainedTicks, CloseCounts.MaxRetainedTicks, ECsvCustomStatOp::Max);

#undef STATESTREAM_CSV_CLOSE_COUNT
		}
	}
}
#endif

namespace UE::StateStream
{
	FProducerWriteScope::FProducerWriteScope(FStateStreamProducer& InProducer)
	:	TickLock(InProducer.TickMutex)
#if DO_CHECK
	,	ScopeProducer(&InProducer)
#endif
	{
		// Read under the lock: the tick only opens and closes with the lock held exclusive
		checkf(InProducer.IsInTick(), TEXT("Write scope opened on lane %u while it is between ticks"), InProducer.GetLaneId());
#if DO_CHECK
		Private::ThreadScopeProducers.Add(ScopeProducer);
#endif
	}

	FProducerWriteScope::~FProducerWriteScope()
	{
#if DO_CHECK
		// The newest scope of the producer: a scope held in a TOptional may close out of order
		const int32 ScopeIndex = Private::ThreadScopeProducers.FindLast(ScopeProducer);
		check(ScopeIndex != INDEX_NONE);
		Private::ThreadScopeProducers.RemoveAt(ScopeIndex, EAllowShrinking::No);
#endif
	}

	FStreamWriteScope::FStreamWriteScope(IStateStream* StateStream)
	{
		// Closed code's writes run at commit, on the producer thread; a scope held there would outlive an abort
		if (!StateStream || AutoRTFM::IsClosed() || StateStream->IsHandleAccessDisabled() || StateStream->IsProducerThread())
		{
			return;
		}

		// Handle access is on, so the manager owning the lane is alive. The producer is read off its thread: the lane's owner keeps this
		// scope ahead of the producer's teardown.
		if (Private::FStateStreamLane* Lane = StateStream->GetBoundLane())
		{
			FStateStreamProducer* Producer = Lane->LaneProducer;
			if (Producer && !Producer->IsHoldingTickLock())
			{
				WriteScope.Emplace(*Producer);
			}
		}
	}

	FStreamWriteScope::FStreamWriteScope(FStateStreamProducer* Producer)
	{
		if (Producer && !AutoRTFM::IsClosed() && !Producer->IsProducerThread() && !Producer->IsHoldingTickLock())
		{
			WriteScope.Emplace(*Producer);
		}
	}

	FEntityCreationScope::FEntityCreationScope(FStateStreamProducer* InProducer)
	{
		if (InProducer && !AutoRTFM::IsClosed() && InProducer->IsProducerThread())
		{
			ScopeProducer = InProducer;
			ScopeProducer->OpenCreations.fetch_add(1, std::memory_order_relaxed);
		}
	}

	FEntityCreationScope::~FEntityCreationScope()
	{
		if (ScopeProducer)
		{
			ScopeProducer->OpenCreations.fetch_sub(1, std::memory_order_relaxed);
		}
	}

	FStateStreamProducer::FStateStreamProducer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager, uint32 InLaneId)
	:	Manager(MoveTemp(InManager))
	,	LaneId(InLaneId)
	,	ThreadValidator(Private::GetProducerThreadValidator(InLaneId))
	{
		check(Manager.IsValid());
		Manager->ClaimProducerLane(LaneId, *this);
	}

	FStateStreamProducer::~FStateStreamProducer()
	{
		// The owner closes the tick: EndProducerTick needs a time this destructor has no way to supply, and
		// silently dropping an open tick would strand whatever was written into it.
		checkf(!IsInTick(),
			TEXT("State stream producer for lane %u destroyed mid-tick - call EndProducerTick(Time) first"), LaneId);
		checkf(!HasWriteScopes(), TEXT("State stream producer for lane %u destroyed while a write scope holds it"), LaneId);

		Manager->ReleaseProducerLane(LaneId, *this);
	}

	FProducerTickLock FStateStreamProducer::LockProducerTick()
	{
#if DO_CHECK
		// A shared lock this thread holds would never let the exclusive one through
		checkf(!Private::IsInWriteScope(this), TEXT("Lane %u opens or closes its tick inside one of its own write scopes"), LaneId);
#endif
		if (!TickMutex.TryLock())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::WaitWriteScopes);
			TickMutex.Lock();
		}
		return FProducerTickLock(TickMutex);
	}

	FProducerTickLock FStateStreamProducer::SealProducerTick(StateStreamTime Time)
	{
		// Held across both, and handed to the caller
		FProducerTickLock TickLock = LockProducerTick();

		// The streams the seal has something to do on. The others keep their tick open across it: nothing writes them meanwhile,
		// the lock being held, and they have nothing to publish. A consumer joining a stream after this look is served by the
		// next seal: its request for a join tick stays raised until a close publishes one (see RequestJoinTick), and it shows
		// nothing of the stream until then, as after any join.
		const TArray<IStateStream*>& LaneStreams = Manager->GetStateStreams(LaneId);
		const int32 NumLaneStreams = LaneStreams.Num();
		FLaneStreamList SealedStreams;
		for (IStateStream* Stream : LaneStreams)
		{
			if (Stream->GetProducerProxy().HasSealWork(Time))
			{
				SealedStreams.Add(Stream);
			}
		}
		CloseLaneStreams(Time, SealedStreams, NumLaneStreams);
		OpenLaneStreams(SealedStreams, NumLaneStreams);
		if (AutoRTFM::IsClosed())
		{
			// An abort would never let a lock held by closed code go
			TickLock.ReleaseTickLock();
		}
		return TickLock;
	}

	void FStateStreamProducer::BeginProducerTick()
	{
		const FProducerTickLock TickLock = LockProducerTick();
		const FLaneStreamList LaneStreams(Manager->GetStateStreams(LaneId));
		OpenLaneStreams(LaneStreams, LaneStreams.Num());
	}

	void FStateStreamProducer::EndProducerTick(StateStreamTime Time)
	{
		// Held through the debug refresh too, which reads what the write scopes write
		const FProducerTickLock TickLock = LockProducerTick();
		const FLaneStreamList LaneStreams(Manager->GetStateStreams(LaneId));
		CloseLaneStreams(Time, LaneStreams, LaneStreams.Num());
	}

	void FStateStreamProducer::OpenLaneStreams(const FLaneStreamList& OpenedStreams, const int32 NumLaneStreams)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::BeginProducerTick);
		const FScopedProducerTiming Timing(LaneId, EProducerTimingStep::Open);
		CSV_SCOPED_TIMING_STAT(StateStream, OpenTick);
		// The producer drives its own streams, the same way a consumer drives the streams of the lanes it
		// reads. The manager owns only the lane state and, on close, the hand-off to the consumer.
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::OpenLaneTick);
			Manager->OpenLaneTick(LaneId, OpenedStreams);
		}
		check(!bIsInTick);
		bIsInTick = true;

		for (IStateStream* Stream : OpenedStreams)
		{
			Stream->GetProducerProxy().OpenCurrentTick();
		}

		// The streams the lane adopted as it opened, queued by consumers since its last open: listed after the others
		const TArray<IStateStream*>& LaneStreams = Manager->GetStateStreams(LaneId);
		for (int32 StreamIndex = NumLaneStreams; StreamIndex < LaneStreams.Num(); ++StreamIndex)
		{
			LaneStreams[StreamIndex]->GetProducerProxy().OpenCurrentTick();
		}
	}

	void FStateStreamProducer::CloseLaneStreams(StateStreamTime Time, const FLaneStreamList& ClosedStreams, const int32 NumLaneStreams)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::EndProducerTick);
		check(bIsInTick);
		ensureMsgf(!IsCreatingEntities(), TEXT("Lane %u closed its tick inside an entity creation: the entity is published without its proxy, its build's ")
			TEXT("writes or its render command (a proxy build issuing a scene update?)"), LaneId);
		{
			const FScopedProducerTiming Timing(LaneId, EProducerTimingStep::Close);
			CSV_SCOPED_TIMING_STAT(StateStream, CloseTick);
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::CheckRetainedTicks);
				Manager->CheckRetainedTicks(LaneId, ClosedStreams);
			}
			{
				// Built in full before CloseLaneTick so a consumer never observes part of the lane's snapshot. A tick per closed
				// stream at most, in the room their list has: the manager reads it, so a seal allocates nothing for it.
				TArray<FPublishedProducerTick, FLaneStreamList::AllocatorType> Batch;
				Batch.Reserve(ClosedStreams.Num());
				for (IStateStream* Stream : ClosedStreams)
				{
					if (TRefCountPtr<FStateStreamTick> ClosedTick = Stream->GetProducerProxy().CloseCurrentTick(Time))
					{
						Batch.Add(FPublishedProducerTick{Stream, MoveTemp(ClosedTick)});
					}
				}

				{
					TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::PublishLaneTicks);
					Manager->CloseLaneTick(LaneId, Time, Batch);
				}
				bIsInTick = false;
				IStateStreamDebugRenderer::GetDebugTimings().AddProducerTick(LaneId);
				CSV_CUSTOM_STAT(StateStream, ClosedTicks, 1, ECsvCustomStatOp::Accumulate);
			}
		}

		// Outside the timed close: the snapshots the stat asks for are not part of the cost it draws
		for (IStateStream* Stream : ClosedStreams)
		{
			Stream->GetProducerProxy().RefreshDebugData();
		}

#if CSV_PROFILER_STATS
		// Outside the timed close too, and only while a capture records them
		if (FCsvProfiler::IsCapturing())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::RecordCloseCounts);
			FTickCloseCounts CloseCounts;
			for (IStateStream* Stream : ClosedStreams)
			{
				Stream->GetProducerProxy().AccumulateCloseCounts(CloseCounts);
			}

			// The streams the seal left alone: quiet, and publishing nothing
			const int32 NumUntouchedStreams = NumLaneStreams - ClosedStreams.Num();
			CloseCounts.NumStreams += NumUntouchedStreams;
			CloseCounts.NumQuietStreams += NumUntouchedStreams;
			CloseCounts.NumSkippedStreams += NumUntouchedStreams;
			Private::RecordCloseCounts(CloseCounts);
		}
#endif
	}
}
