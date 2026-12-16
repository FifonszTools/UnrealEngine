// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "StateStreamInterface.h"
#include "StateStreamLane.h"
#include "StateStreamTypeId.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#define UE_API STATESTREAM_API

/** Debug logging behind r.StateStream.DebugStateStream. Off in Shipping, where CanDebugStateStream() is a constant
 *  false so the checks on the per-write and per-entity paths compile away. */
#ifndef UE_STATESTREAM_DEBUG
#define UE_STATESTREAM_DEBUG !UE_BUILD_SHIPPING
#endif

STATESTREAM_API DECLARE_LOG_CATEGORY_EXTERN(LogStateStream, Log, All);

CSV_DECLARE_CATEGORY_MODULE_EXTERN(STATESTREAM_API, StateStream);

namespace UE::StateStream
{

/** Check if state stream is enabled or not */
UE_API bool IsStateStreamEnabled();

/** Check if we can debug state stream or not */
#if UE_STATESTREAM_DEBUG
UE_API bool CanDebugStateStream();
#else
inline bool CanDebugStateStream() { return false; }
#endif

/** Optional debug filter: FName id of the entity type to log for, or 0 for none. Resolved on the game
 *  thread from r.StateStream.DebugEntityName so the render thread can read it safely. */
UE_API uint64 GetDebugEntityNameId();

/** Optional debug filter: only log for this entity index. INDEX_NONE (the default) means no
 *  index filtering. Driven by r.StateStream.DebugEntityIndex. */
UE_API int32 GetDebugEntityIndex();

/** Whether a producer close logs a line per component closed, for r.StateStream.LogPageCloses. Narrowed to one entity type
 *  by r.StateStream.DebugEntityName. */
UE_API bool ShouldLogPageCloses();

/** Owns the lanes and their state streams, which it creates as consumers subscribe to them. Producers and
 *  consumers hold it shared; there is one per world. */
class FStateStreamManager
{
public:
	
	UE_API ~FStateStreamManager();
	
	/** Open this lane's tick. Lane state only - the producer ticks its own streams (see
	 *  FStateStreamProducer::BeginProducerTick), the same way a consumer drives its own - except for the streams
	 *  consumers created off the producer's timeline, which the producer adopts here, and the retired ticks of
	 *  ReclaimedStreams, reclaimed here under the consumer lock (see IProducerProxy::ReclaimRetiredTicks). */
	UE_API void OpenLaneTick(uint32 LaneId, TConstArrayView<IStateStream*> ReclaimedStreams);

	/** For each of CheckedStreams, the lane's streams about to close, holding many ticks (see IProducerProxy::HoldsManyTicks), what holds them:
	 *  - no consumer proxy: the stream retires them, a first consumer starts from a join tick;
	 *  - a consumer type with no consumer left (its scene gone): its proxy lets go of them, and a consumer claiming it later
	 *    starts from a join tick;
	 *  - a subscribed consumer that stopped collecting: the ticks are kept, however many, and a warning is logged, again
	 *    each time they double, then once it caught up.
	 *  Producer thread, before the lane's close. */
	UE_API void CheckRetainedTicks(uint32 LaneId, TConstArrayView<IStateStream*> CheckedStreams);

	/** Close this lane's tick at Time and hand each consumer the part of Batch on the streams it reads, in an array of its
	 *  own to keep, under ConsumerLock so none can be destroyed between being chosen and being called. Every consumer of
	 *  the lane is told a new Time, also with none of its streams in Batch: a stream with nothing new publishes no tick,
	 *  and holds as it is up to that time. */
	UE_API void CloseLaneTick(uint32 LaneId, StateStreamTime Time, TConstArrayView<UE::StateStream::FPublishedProducerTick> Batch);

	/** Bind a producer to its lane, and release it again. Asserts the lane is not already claimed. */
	UE_API void ClaimProducerLane(uint32 LaneId, UE::StateStream::FStateStreamProducer& Producer);
	UE_API void ReleaseProducerLane(uint32 LaneId, UE::StateStream::FStateStreamProducer& Producer);

	/** Bind a consumer to streams, and release them again. Asserts none has another consumer of its type. Joining
	 *  creates the type's proxies, which hold back the producer's reclaim from then on. A stream no consumer read
	 *  yet is created here, but produced only from its producer's next tick: reserve it first to have it produced
	 *  at once. Each stream's lane is the one it is declared or registered on. */
	UE_API TArray<IStateStream*> ClaimConsumerStreams(TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer);
	UE_API void ReleaseConsumerStreams(TConstArrayView<IStateStream*> Streams, UE::StateStream::FStateStreamConsumer& Consumer);

	/** Reserve streams for a consumer that claims them later on another thread. Call on the producers' timeline:
	 *  ticks closed from then on are published to it, so none reach it ahead of what the caller queues next. A
	 *  stream no consumer read yet is created and produced at once, so writes from here on reach it. */
	UE_API void ReserveConsumerStreams(TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer);

	/** Drop every reservation this consumer still holds, for a consumer destroyed before its claim ran. */
	UE_API void CancelConsumerReservations(UE::StateStream::FStateStreamConsumer& Consumer);

	/** Register a state stream on ProducerLane's lane, produced from then on whether a consumer reads it or not.
	 *  For streams created outside STATESTREAM_CREATOR_INSTANCE, such as the low-level tests'. The manager takes
	 *  ownership of a stream allocated with new, and releases it on destruction: entity handles still alive then
	 *  keep its memory until they go. */
	template<typename ProducerLane>
	void RegisterStateStream(IStateStream* Stream)
	{
		RegisterStateStream(Stream, GetProducerTypeId<ProducerLane>());
	}

	/** Disable handle access on every stream at teardown, once no producer is left. Consumers may hold the
	 *  manager well past that point (a scene does until its world finishes destroying), and a handle released
	 *  in between, such as one from another world or a component unregistering late, would otherwise write
	 *  outside a tick. */
	UE_API void DisableStreamHandleAccess();

	/** Streams the lane's producer ticks. Producer thread. */
	UE_API const TArray<IStateStream*>& GetStateStreams(uint32 LaneId) const;

	/** Ids of every stream a consumer may subscribe to on LaneId: the declared ones and the registered ones. */
	UE_API TArray<uint32> GetLaneStreamIds(uint32 LaneId);

	/** Lane the stream with this id is declared or registered on. False when there is none. */
	[[nodiscard]] UE_API bool FindStreamLaneId(uint32 StreamId, uint32& OutLaneId) const;

	/** Fetch the state stream for this id, or null until its producer writes it here */
	UE_API IStateStream* GetStreamPointer(uint32 TypeId);

	/** Debug: true when every subscribed consumer's last frame interpolated each of its streams exactly at the latest
	 *  sealed tick and ended, judged by the retained-tick watermark its GC publishes. Readbacks assert this after their
	 *  flush, since their pixels are decoded against the producer's current state. Any thread. */
	UE_API bool HaveConsumersReachedLatestTick();

private:

	/** See the typed RegisterStateStream, which keeps setup code from passing a raw lane id. */
	UE_API void RegisterStateStream(IStateStream* Stream, uint32 LaneId);

	/** Stream ids of one lane, in the order the caller gave them. */
	struct FLaneStreamIds
	{
		uint32 LaneId = 0;
		TArray<uint32> StreamIds;
	};

	/** StreamIds split by the lane each is declared or registered on. Asserts every id has one. */
	TArray<FLaneStreamIds> GroupStreamIdsByLane(TConstArrayView<uint32> StreamIds) const;

	/** ClaimConsumerStreams, ReserveConsumerStreams and ReleaseConsumerStreams for one lane, under its lock. */
	void ClaimLaneStreams(uint32 LaneId, TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer, TArray<IStateStream*>& OutStreams);
	void ReserveLaneStreams(uint32 LaneId, TConstArrayView<uint32> StreamIds, UE::StateStream::FStateStreamConsumer& Consumer);
	void ReleaseLaneStreams(uint32 LaneId, TConstArrayView<IStateStream*> Streams, UE::StateStream::FStateStreamConsumer& Consumer);

	/** LaneId's stream with this id, created and queued for the producer to adopt if no consumer read it yet.
	 *  Under the lane's ConsumerLock. */
	IStateStream* FindOrCreateLaneStream(uint32 LaneId, uint32 StreamId);

	/** Hand the queued streams to the lane's producer, opening them when bOpenTick. On the producer's timeline,
	 *  under the lane's ConsumerLock. */
	void AdoptQueuedStreams(uint32 LaneId, bool bOpenTick);

	/** Hard cap on state stream ids (they are dense, see GetEntityTypeId). */
	static constexpr uint32 MaxStateStreams = 1024;

	/** State stream for each adopted id. Fixed size so a stream joining one lane never reallocates it under
	 *  another lane's lock-free GetStreamPointer. */
	std::atomic<IStateStream*> StateStreamsLookup[MaxStateStreams] = {};

	/** Per-lane state, indexed by the dense id from GetProducerTypeId<ProducerType>(). Presized and never
	 *  reallocated so producers on different threads can read it without a lock. */
	Private::FStateStreamLane Lanes[Private::MaxLanes];
};

}

#undef UE_API
