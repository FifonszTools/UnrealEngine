// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StateStreamConsumer.h"

#include "Async/UniqueLock.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "StateStreamDebugRenderer.h"
#include "StateStreamInterface.h"
#include "StateStreamManager.h"

namespace UE::StateStream
{
	void FConsumerFrameTime::PublishLaneTime(uint32 LaneId, StateStreamTime LaneTime)
	{
		UE::TUniqueLock Lock(LaneTimesLock);
		LaneTimes.Add(LaneId, LaneTime);
		RetargetPublishedTime();
	}

	bool FConsumerFrameTime::IsTimePublished(StateStreamTime Time)
	{
		UE::TUniqueLock Lock(LaneTimesLock);
		return LaneTimes.IsEmpty() || Time <= PublishedTime.load(std::memory_order_relaxed);
	}

	void FConsumerFrameTime::RemoveLane(uint32 LaneId)
	{
		UE::TUniqueLock Lock(LaneTimesLock);

		// The lane may be the one that held the target back. With none left, the target stays: no lane says how far a frame may go.
		if (LaneTimes.Remove(LaneId) > 0 && !LaneTimes.IsEmpty())
		{
			RetargetPublishedTime();
		}
	}

	void FConsumerFrameTime::RetargetPublishedTime()
	{
		StateStreamTime Target = TNumericLimits<StateStreamTime>::Max();
		for (const TPair<uint32, StateStreamTime>& LaneTime : LaneTimes)
		{
			Target = FMath::Min(Target, LaneTime.Value);
		}
		PublishedTime.store(Target, std::memory_order_relaxed);
	}

	FStateStreamConsumer::FStateStreamConsumer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager, uint32 InConsumerTypeId)
	:	Manager(MoveTemp(InManager))
	,	ConsumerTypeId(InConsumerTypeId)
	,	FrameTime(MakeShared<FConsumerFrameTime, ESPMode::ThreadSafe>())
	{
		check(Manager.IsValid());
		check(ConsumerTypeId < Private::MaxConsumerTypes);

#if DO_CHECK
		ConsumerThreadValidator = Private::GetConsumerThreadValidator(ConsumerTypeId);
#endif
	}

	FStateStreamConsumer::~FStateStreamConsumer()
	{
		Shutdown();
	}

	void FStateStreamConsumer::Shutdown()
	{
		Manager->CancelConsumerReservations(*this);

		// Release every stream so no producer keeps a pointer to this consumer.
		const TArray<IStateStream*> ReleasedStreams = MoveTemp(ConsumedStreams);
		ConsumedStreamIds.Reset();
		ReleaseConsumedStreams(ReleasedStreams);
	}

	void FStateStreamConsumer::AddStateStreams(TConstArrayView<uint32> StreamIds)
	{
		for (uint32 StreamId : StreamIds)
		{
			checkf(!IsConsumingStream(StreamId), TEXT("State stream consumer already reads stream %u"), StreamId);
		}

		// Claim first: claiming asserts no other consumer of this type reads these streams, so a conflicting
		// subscription fails before this consumer starts reading streams another one owns.
		for (IStateStream* Stream : Manager->ClaimConsumerStreams(StreamIds, *this))
		{
			const int32 StreamId = static_cast<int32>(Stream->GetStreamId());
			if (ConsumedStreamIds.Num() <= StreamId)
			{
				ConsumedStreamIds.SetNum(StreamId + 1, false);
			}
			ConsumedStreamIds[StreamId] = true;
			ConsumedStreams.Add(Stream);
			ProducerLanes.AddUnique(Stream->GetLaneId());
		}
	}

	void FStateStreamConsumer::ReserveStateStreams(TConstArrayView<uint32> StreamIds)
	{
		Manager->ReserveConsumerStreams(StreamIds, *this);
	}

	void FStateStreamConsumer::RemoveStateStreams(TConstArrayView<uint32> StreamIds)
	{
		TArray<IStateStream*> ReleasedStreams;
		for (uint32 StreamId : StreamIds)
		{
			checkf(IsConsumingStream(StreamId), TEXT("State stream consumer does not read stream %u"), StreamId);
			ConsumedStreamIds[static_cast<int32>(StreamId)] = false;

			const int32 Index = ConsumedStreams.IndexOfByPredicate([StreamId](IStateStream* Stream) { return Stream->GetStreamId() == StreamId; });
			ReleasedStreams.Add(ConsumedStreams[Index]);
			ConsumedStreams.RemoveAt(Index);
		}
		ReleaseConsumedStreams(ReleasedStreams);
	}

	void FStateStreamConsumer::ReleaseConsumedStreams(TConstArrayView<IStateStream*> Streams)
	{
		if (Streams.IsEmpty())
		{
			return;
		}
		Manager->ReleaseConsumerStreams(Streams, *this);

		TArray<uint32, TInlineAllocator<2>> ReleasedLanes;
		for (IStateStream* Stream : Streams)
		{
			const uint32 LaneId = Stream->GetLaneId();
			const bool bIsLaneStillRead = ConsumedStreams.ContainsByPredicate([LaneId](IStateStream* Consumed) { return Consumed->GetLaneId() == LaneId; });
			if (!bIsLaneStillRead && ProducerLanes.Remove(LaneId) > 0)
			{
				FrameTime->RemoveLane(LaneId);
				ReleasedLanes.Add(LaneId);
			}
		}

		// After the release, so no producer can queue another tick of these streams behind the purge. Ticks of a
		// lane still read are dropped one by one: applying them would race the stream's next consumer of this type.
		UE::TUniqueLock Lock(PendingBatchesLock);
		PendingBatches.RemoveAll([&ReleasedLanes](const FPendingBatch& Batch) { return ReleasedLanes.Contains(Batch.LaneId); });
		for (FPendingBatch& Batch : PendingBatches)
		{
			Batch.Ticks.RemoveAll([Streams](const FPublishedProducerTick& Published) { return Streams.Contains(Published.Stream); });
		}
	}

	void FStateStreamConsumer::PublishProducerTicks(uint32 LaneId, StateStreamTime LaneTime, TArray<FPublishedProducerTick>&& Batch)
	{
		// Retargeted under the lock that queues the batch: BeginConsumerFrame reads the target before taking the
		// batches, so it never sees a target ahead of them.
		UE::TUniqueLock Lock(PendingBatchesLock);
		FrameTime->PublishLaneTime(LaneId, LaneTime);
		if (!Batch.IsEmpty())
		{
			PendingBatches.Add(FPendingBatch{LaneId, MoveTemp(Batch)});
		}
	}

	void FStateStreamConsumer::RequestInterpolationTime(StateStreamTime Time)
	{
		CheckConsumerThread(TEXT("RequestInterpolationTime"));
		checkf(!bIsFrameOpen || Time == InterpolationTime,
			TEXT("Interpolation time requested while a frame is open at another time - request it before the frame opens"));
		RequestedTime = Time;
	}

	StateStreamTime FStateStreamConsumer::GetInterpolationTime() const
	{
		CheckConsumerThread(TEXT("GetInterpolationTime"));
		if (bIsFrameOpen)
		{
			return InterpolationTime;
		}
		return RequestedTime.Get(FrameTime->PublishedTime.load(std::memory_order_relaxed));
	}

	void FStateStreamConsumer::ApplyPublishedTicks(uint32 InConsumerTypeId, TArrayView<FPublishedProducerTick> Batch)
	{
		for (FPublishedProducerTick& Published : Batch)
		{
			if (Published.Stream)
			{
				Published.Stream->GetConsumerProxy(InConsumerTypeId).SetPublishedTick(Published.Tick);
			}
		}
	}

	void FStateStreamConsumer::ApplyPublishedBatch(uint32 LaneId, TArrayView<FPublishedProducerTick> Batch)
	{
		// Releasing a lane's last stream purges its batches and a reserved stream is claimed before the next frame,
		// so only a misrouted override delivery can fail this.
		checkSlow(ProducerLanes.Contains(LaneId));

		ApplyPublishedTicks(ConsumerTypeId, Batch);
	}

	void FStateStreamConsumer::OpenConsumerFrame()
	{
		CheckConsumerThread(TEXT("Consumer frame"));

		if (bIsFrameOpen)
		{
			return;
		}
		bIsFrameOpen = true;

#if DO_CHECK
		FrameThreadId.store(FPlatformTLS::GetCurrentThreadId(), std::memory_order_relaxed);
#endif

		InterpolationTime = RequestedTime.Get(FrameTime->PublishedTime.load(std::memory_order_relaxed));

		// Checked before the batches are taken, which hold at least what the published time says. A stream with nothing new
		// publishes no tick, so its own newest tick's time says nothing of how far the frame may go.
		checkf(InterpolationTime == TNumericLimits<StateStreamTime>::Max() || FrameTime->IsTimePublished(InterpolationTime),
			TEXT("Game tick not yet published to be used by interpolation"));

		// Interpolation reads the valid tick these batches publish. Apply outside the lock so a producer
		// closing a tick never waits on this frame.
		TArray<FPendingBatch> Batches;
		{
			UE::TUniqueLock Lock(PendingBatchesLock);
			Batches = MoveTemp(PendingBatches);
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ApplyPublishedTicks);
		const FScopedConsumerTiming Timing(ConsumerTypeId, EConsumerTimingStep::Apply);
		for (FPendingBatch& Batch : Batches)
		{
			ApplyPublishedBatch(Batch.LaneId, Batch.Ticks);
		}
	}

	void FStateStreamConsumer::BeginConsumerFrame(StateStreamTime Time)
	{
		RequestInterpolationTime(Time);
		BeginConsumerFrame();
	}

	void FStateStreamConsumer::BeginConsumerFrame()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::BeginConsumerFrame);
		CSV_SCOPED_TIMING_STAT(StateStream, ConsumerBegin);
		OpenConsumerFrame();

		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::InterpolateFrameData);
		const FScopedConsumerTiming Timing(ConsumerTypeId, EConsumerTimingStep::Blend);
		for (IStateStream* Stream : ConsumedStreams)
		{
			Stream->GetConsumerProxy(ConsumerTypeId).InterpolateFrameData(InterpolationTime);
		}
	}

	void FStateStreamConsumer::ExecuteRegisteredSystems()
	{
		CheckConsumerThread(TEXT("ExecuteRegisteredSystems"));
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ExecuteRegisteredSystems);

		for (IStateStream* Stream : ConsumedStreams)
		{
			Stream->GetConsumerProxy(ConsumerTypeId).ExecuteRegisteredSystems();
		}
	}

	void FStateStreamConsumer::EndConsumerFrame()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::EndConsumerFrame);
		CSV_SCOPED_TIMING_STAT(StateStream, ConsumerEnd);
		CheckConsumerThread(TEXT("EndConsumerFrame"));

		// Runs after every reader of the frame, which the caller orders (see TEntityConsumerProxy::GarbageCollectData).
		for (IStateStream* Stream : ConsumedStreams)
		{
			Stream->GetConsumerProxy(ConsumerTypeId).GarbageCollectData();
		}
		IStateStreamDebugRenderer::GetDebugTimings().AddConsumerFrame(ConsumerTypeId);
		for (IStateStream* Stream : ConsumedStreams)
		{
			Stream->GetConsumerProxy(ConsumerTypeId).RefreshDebugData();
		}

		bIsFrameOpen = false;
		RequestedTime.Reset();

#if DO_CHECK
		FrameThreadId.store(0, std::memory_order_relaxed);
#endif
	}
}
