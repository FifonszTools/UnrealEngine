// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderStateStreamConsumer.h"

#include "RenderingThread.h"

namespace UE::StateStream
{
	void FRenderStateStreamConsumer::PublishProducerTicks(uint32 LaneId, StateStreamTime LaneTime, TArray<FPublishedProducerTick>&& Batch)
	{
		// The queue orders the batch with the render work around it, so a render loop sub-frame queued after it
		// still overrides the target. Captures the manager and frame time, not this consumer, so destroying the
		// consumer needs no flush.
		ENQUEUE_RENDER_COMMAND(PublishStateStreamTicks)(
			[LaneId, LaneTime, Batch = MoveTemp(Batch), LocalConsumerTypeId = GetConsumerTypeId(), LocalManager = GetStreamManager(), LocalFrameTime = GetFrameTime()](FRHICommandListImmediate&) mutable
			{
				(void)LocalManager; // captured only to keep the streams alive until this runs
				ApplyPublishedTicks(LocalConsumerTypeId, Batch);
				LocalFrameTime->PublishLaneTime(LaneId, LaneTime);
			});
	}
}
