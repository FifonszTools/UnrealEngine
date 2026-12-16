// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/Optional.h"
#include "StateStreamInterface.h"
#include "StateStreamTypeId.h"
#include "Templates/RefCounting.h"

#include <atomic>

// Namespaced because names like MaxLanes are too generic for global scope.
namespace UE::StateStream
{
	class FStateStreamProducer;
	class FStateStreamConsumer;

	/** One stream's just-closed tick, in transit from its lane's producer to its consumer. Type-erased to
	 *  stay free of the entity stream templates. */
	struct FPublishedProducerTick
	{
		IStateStream* Stream = nullptr;
		TRefCountPtr<FStateStreamTick> Tick;
	};
}

namespace UE::StateStream::Private
{
	/** Hard cap on lanes. The manager presizes its lane table to this once so it never reallocates,
	 *  which is what lets producers on different threads read the table without a lock. */
	inline constexpr uint32 MaxLanes = 64;

	/** Hard cap on consumer types: each stream presizes one consumer proxy slot per consumer type. */
	inline constexpr uint32 MaxConsumerTypes = 64;

	/** One consumer type's subscription to one stream of a lane. Kept only while it holds a consumer or a
	 *  reservation. Guarded by the lane's ConsumerLock. */
	struct FStreamSubscription
	{
		IStateStream* Stream = nullptr;
		uint32 ConsumerTypeId = 0;

		/** Consumer of this type reading the stream, or null while none does. At most one: a second reader
		 *  interpolating the type's proxy at a different time would clobber the first. */
		FStateStreamConsumer* Consumer = nullptr;

		/** Consumer of this type that will claim the stream from another thread. Reserved on the producer's
		 *  timeline, so ticks closed from then on are published to it in order behind the claim. */
		FStateStreamConsumer* ReservedConsumer = nullptr;
	};

	/** A group of state streams sharing one producer and one tick boundary, indexed by the dense id
	 *  from GetProducerTypeId<ProducerType>(). One lane owns a given stream, which keeps it single-writer. */
	struct FStateStreamLane
	{
		/** Streams the producer ticks. Producer thread only: a stream joins at registration, or when the
		 *  producer adopts it (see FStateStreamManager::OpenLaneTick). */
		TArray<IStateStream*> StateStreams;

		/** Every stream created on this lane, adopted or still queued. Guarded by ConsumerLock. */
		TArray<IStateStream*> CreatedStreams;

		/** Streams a consumer created off the producer's timeline, waiting for the producer to adopt them.
		 *  Guarded by ConsumerLock; the flag lets the producer skip the lock while nothing waits. */
		TArray<IStateStream*> QueuedStreams;
		std::atomic<bool> bHasQueuedStreams = false;

		/** Producer driving this lane's ticks, or null while unclaimed. At most one: a second would make
		 *  this lane's streams multi-writer. */
		FStateStreamProducer* LaneProducer = nullptr;

		/** Guards the subscriptions against changing mid-publish. Held across the publish call itself, or the
		 *  consumer could be destroyed between the pointer read and the call. */
		UE::FMutex ConsumerLock;

		/** A closed tick is published to the consumers subscribed to its stream. */
		TArray<FStreamSubscription> Subscriptions;

		/** Newest closed tick per stream, delivered to each consumer joining that stream. Older ticks stay
		 *  reachable through the chain. Guarded by ConsumerLock. */
		TArray<FPublishedProducerTick> NewestTicks;

		/** The time of the lane's last close, unset before its first one. Every consumer of the lane is told it, with the
		 *  ticks published or alone when its streams had nothing new. Written by the producer's thread, under ConsumerLock. */
		TOptional<StateStreamTime> SealedTime;

		/** The time the lane was at before SealedTime: the ticks closed at SealedTime start there (see
		 *  FStateStreamTick::StartTime). Written with SealedTime. */
		StateStreamTime StartTime = 0;

		/** The retained ticks the last stalled-consumer warning reported, 0 while none is stalled: the next warning comes at
		 *  twice as many (see FStateStreamManager::CheckRetainedTicks). Producer thread only. */
		uint32 WarnedRetainedTicks = 0;
	};
}
