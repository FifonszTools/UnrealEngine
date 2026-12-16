// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/SharedRecursiveMutex.h"
#include "AutoRTFM.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "EntityStateStream.h"
#include "Misc/Optional.h"
#include "StateStreamDefinitions.h"
#include "StateStreamLane.h"
#include "StateStreamTypeId.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#define UE_API STATESTREAM_API

namespace UE::StateStream
{
	/** A producer's tick lock held exclusive, as FStateStreamProducer::SealProducerTick returns it: no write scope opens in the next tick
	 *  until it is destroyed or released. Taken and let go in the open, as the mutex is AutoRTFM-disabled. Move-only. */
	class FProducerTickLock
	{
	public:
		FProducerTickLock() = default;

		FProducerTickLock(FProducerTickLock&& Other)
		:	TickMutex(Other.TickMutex)
		{
			Other.TickMutex = nullptr;
		}

		FProducerTickLock& operator=(FProducerTickLock&& Other)
		{
			if (this != &Other)
			{
				ReleaseTickLock();
				TickMutex = Other.TickMutex;
				Other.TickMutex = nullptr;
			}
			return *this;
		}

		~FProducerTickLock()
		{
			ReleaseTickLock();
		}

		FProducerTickLock(const FProducerTickLock&) = delete;
		FProducerTickLock& operator=(const FProducerTickLock&) = delete;

		/** Lets the lock go, if held. Inline: the modules sealing through ENQUEUE_SCENE_UPDATE destroy the lock without linking this module. */
		AUTORTFM_OPEN void ReleaseTickLock()
		{
			if (TickMutex)
			{
				TickMutex->Unlock();
				TickMutex = nullptr;
			}
		}

		/** Whether the lock is still held */
		bool IsTickLocked() const { return TickMutex != nullptr; }

	private:
		friend class FStateStreamProducer;

		/** Holds InMutex, which the caller locked exclusive */
		explicit FProducerTickLock(UE::FSharedRecursiveMutex& InMutex)
		:	TickMutex(&InMutex)
		{
		}

		/** The producer's tick mutex while held, else null */
		UE::FSharedRecursiveMutex* TickMutex = nullptr;
	};

	/** Drives one lane's ticks. One producer per lane and one lane per stream keep every stream single-writer,
	 *  so a producer can run on any thread without locks. A declared stream is created when a consumer first
	 *  subscribes to it, so the producer writes only what something reads: until then GetStateStream is null.
	 *  Threads the lane does not allow (an async task, a pipe) write inside an FProducerWriteScope. */
	class FStateStreamProducer
	{
		friend class FProducerWriteScope;

	public:
		/** Claims ProducerLane's lane, which must be unclaimed. ProducerLane is passed by value only to name it,
		 *  since a constructor cannot take explicit template arguments. */
		template<typename ProducerLane>
		FStateStreamProducer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager, ProducerLane)
			: FStateStreamProducer(MoveTemp(InManager), GetProducerTypeId<ProducerLane>())
		{
		}

		/** Releases the lane; its streams stay with the manager. The lane must NOT be mid-tick: closing a
		 *  tick needs a time only the owner knows, so the owner force-closes it before letting the producer go. */
		UE_API ~FStateStreamProducer();

		FStateStreamProducer(const FStateStreamProducer&) = delete;
		FStateStreamProducer& operator=(const FStateStreamProducer&) = delete;

		/** Open a tick on this lane's streams */
		UE_API void BeginProducerTick();

		/** Close this lane's tick at Time. Every lane must use the same clock (world time): a consumer
		 *  interpolates all its lanes at a single position. A Time earlier than the last close's (an editor tool rewinding its world's
		 *  time, the Niagara baker) closes a tick that starts a timeline: a consumer never blends across it (see
		 *  FStateStreamTick::StartsNewTimeline). */
		UE_API void EndProducerTick(StateStreamTime Time);

		/** Close this lane's tick at Time and open the next at once: an FProducerWriteScope waiting meanwhile opens in the next
		 *  tick, never between two. Waits for the open write scopes to close first. Returns the tick lock, still held: no write scope
		 *  opens in the next tick until it is destroyed, so what the producer thread does meanwhile (enqueue the render command consuming
		 *  the sealed tick) comes before any write to it from another thread. A caller with nothing to order lets it go at once. From
		 *  closed (AutoRTFM) code it comes back released: an abort would never let it go (ENQUEUE_SCENE_UPDATE seals at commit instead).
		 *  A stream the seal has nothing to do on (see IProducerProxy::HasSealWork) keeps its tick open across it, untouched: a frame seals
		 *  several times, and most streams are written in one of them at most. */
		UE_API FProducerTickLock SealProducerTick(StateStreamTime Time);

		/** True between BeginProducerTick and EndProducerTick. A single frame may open and close several ticks. */
		bool IsInTick() const { return bIsInTick; }

		/** Lane this producer drives. */
		uint32 GetLaneId() const { return LaneId; }

		/** True on a thread the lane names its producer thread, which writes without a write scope. Lock-free: the validator is read once,
		 *  at construction, so closed (AutoRTFM) code may ask. */
		bool IsProducerThread() const { return ThreadValidator && ThreadValidator(); }

		/** True on the thread holding the tick lock exclusive (the lock SealProducerTick returns): its writes are ordered with the seal
		 *  already, and a write scope there would wait on its own lock. A lane without a thread validator has no other way to tell. */
		AUTORTFM_OPEN bool IsHoldingTickLock() const { return TickMutex.IsLockedByCurrentThread(); }

		/** True while an FEntityCreationScope is open on a producer thread: closing the tick then publishes an entity without what its
		 *  creation gives it next, which the close ensures on. Any thread. */
		bool IsCreatingEntities() const { return OpenCreations.load(std::memory_order_relaxed) > 0; }

		/** The entity stream for EntityType, or null while no consumer reads it. Asserts if it belongs to another
		 *  lane, since writing through it would break the single-writer guarantee. */
		template<typename EntityType>
		TEntityStateStream<EntityType>* GetStateStream() const;

		/** Create an entity inside a tick, unless OutHandle already holds one. SourceTypeId and Mobility pick the id
		 *  partition (see GetSourceTypeId and EEntityMobility). None is created while no consumer subscribes to the stream
		 *  (see IStateStream::HasSubscriptions): OutHandle stays invalid. Released by TStateStreamHandle::ReleaseEntityData,
		 *  which needs no producer: removal must still work at teardown and for handles from another world's stream.
		 *  From closed (AutoRTFM) code the entity's index is reserved at once and the entity published at commit, after the seals
		 *  queued before it; an abort removes it, see TStateStreamHandle. */
		template<typename EntityType>
		void CreateEntityData(TStateStreamHandle<EntityType>& OutHandle, EntityType&& EntityData, int32 SourceTypeId, EEntityMobility Mobility);

	private:
		/** See the typed constructor, which keeps setup code from passing a raw lane id. */
		UE_API FStateStreamProducer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager, uint32 InLaneId);

		/** Streams of the lane: a few, so the list of those a seal works on allocates nothing */
		using FLaneStreamList = TArray<IStateStream*, TInlineAllocator<16>>;

		/** TickMutex held exclusive, once the open write scopes closed */
		AUTORTFM_OPEN FProducerTickLock LockProducerTick();

		/** Close the tick of ClosedStreams at Time and publish what they hold. NumLaneStreams: the lane's streams, those not
		 *  closed counted as skipped. The tick lock is held. */
		void CloseLaneStreams(StateStreamTime Time, const FLaneStreamList& ClosedStreams, int32 NumLaneStreams);

		/** Open a tick on OpenedStreams, and on the streams the lane adopts meanwhile: those past its first NumLaneStreams. The
		 *  tick lock is held. */
		void OpenLaneStreams(const FLaneStreamList& OpenedStreams, int32 NumLaneStreams);

		/** Whether a write scope holds TickMutex shared */
		AUTORTFM_OPEN bool HasWriteScopes() const { return TickMutex.IsLockShared(); }

		/** Manager owning the lane table and the state streams; must outlive every producer. */
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> Manager;

		/** Lane claimed by this producer, from GetProducerTypeId<ProducerType>(). */
		uint32 LaneId;

		/** The lane's producer thread validator (see IsProducerThread), null when its producer type declares none */
		FThreadValidator ThreadValidator = nullptr;

		/** See IsInTick */
		bool bIsInTick = false;

		/** Held shared by each FProducerWriteScope, exclusive while the tick opens or closes */
		mutable UE::FSharedRecursiveMutex TickMutex;

		/** The FEntityCreationScope open on producer threads (see IsCreatingEntities): the game thread's, and its parallel tasks' */
		friend class FEntityCreationScope;
		std::atomic<int32> OpenCreations{ 0 };
	};

	/**
	 * Around an entity creation on a producer thread, which nothing else holds in one tick: the entity, what its build writes (a proxy
	 * constructor), its proxy and the render command paired with it. A tick close meanwhile publishes the entity without them, and ensures
	 * (a proxy build issuing a scene update seals the tick). Off the producer thread an FStreamWriteScope holds the tick open instead, so
	 * none counts there; nor in closed (AutoRTFM) code, whose creations are published at commit. Scopes nest.
	 */
	class FEntityCreationScope
	{
	public:
		/** Counts on InProducer while on its producer thread; none for a null producer */
		UE_API explicit FEntityCreationScope(FStateStreamProducer* InProducer);

		UE_API ~FEntityCreationScope();

		FEntityCreationScope(const FEntityCreationScope&) = delete;
		FEntityCreationScope& operator=(const FEntityCreationScope&) = delete;

	private:
		/** The producer counting this scope, null when it counts none */
		FStateStreamProducer* ScopeProducer = nullptr;
	};

	/** Lets a thread its lane does not allow (an async task, a pipe) write a producer's streams. The producer can't close its tick
	 *  while a scope is open, so all of the scope's writes land in one tick, ordered with the render commands enqueued inside the
	 *  scope: the tick holding a write is published after them. A scope opened while the producer seals waits for the next tick.
	 *  Scopes nest. Never wait on the producer's thread inside one, which would deadlock a seal, and never seal inside one.
	 *  Only while the producer is in tick, and the producer must outlive the scope. Scopes hold the tick open, they don't serialize
	 *  each other: an entity's modifies in a tick are one thread's, as for any writers (development builds report a modify and another
	 *  thread's write, see TProducerComponentState). */
	class FProducerWriteScope
	{
	public:
		/** Waits while InProducer seals, then keeps its tick open until destroyed. In the open: the mutex is AutoRTFM-disabled, and closed
		 *  code opens none (its writes run at commit, on the producer thread). */
		AUTORTFM_OPEN UE_API explicit FProducerWriteScope(FStateStreamProducer& InProducer);

		/** Lets the producer seal again once no other scope holds it */
		AUTORTFM_OPEN UE_API ~FProducerWriteScope();

		FProducerWriteScope(const FProducerWriteScope&) = delete;
		FProducerWriteScope& operator=(const FProducerWriteScope&) = delete;

	private:
		/** The producer's TickMutex, held shared for the scope's life */
		UE::TSharedLock<UE::FSharedRecursiveMutex> TickLock;

#if DO_CHECK
		/** The producer, listed in this thread's scopes (see Private::IsInWriteScope) */
		const FStateStreamProducer* ScopeProducer;
#endif
	};

	/**
	 * An FProducerWriteScope for a thread that may be off its lane's producer thread, for any lane: opens none on the lane's producer thread
	 * or on the thread holding its tick lock (FStateStreamProducer::IsHoldingTickLock), in closed (AutoRTFM) code, whose writes run at
	 * commit on the producer thread, for a null stream (no entity, or its handles no longer write) or a lane without a producer. Found from an existing entity's stream
	 * (TStateStreamHandle::GetStateStream), or from the producer for a creation, which has no entity yet. The lane's owner keeps these threads'
	 * scopes ahead of its producer's last tick (the render thread's: a flush before it ends), as FProducerWriteScope requires.
	 */
	class FStreamWriteScope
	{
	public:
		/** Off the stream's producer thread, waits while its producer seals, then keeps its tick open until destroyed */
		UE_API explicit FStreamWriteScope(IStateStream* StateStream);

		/** Off the producer's thread, waits while it seals, then keeps its tick open until destroyed. None for a null producer. */
		UE_API explicit FStreamWriteScope(FStateStreamProducer* Producer);

	private:
		/** Set off the producer thread, while the stream's lane has a producer */
		TOptional<FProducerWriteScope> WriteScope;
	};

	template<typename EntityType>
	TEntityStateStream<EntityType>* FStateStreamProducer::GetStateStream() const
	{
		TEntityStateStream<EntityType>* StateStream = static_cast<TEntityStateStream<EntityType>*>(
			Manager->GetStreamPointer(TEntityStateStream<EntityType>::Id));

		checkf(!StateStream || StateStream->GetLaneId() == LaneId,
			TEXT("%s belongs to lane %u, but was reached through the producer for lane %u"),
			EntityType::DebugName, StateStream->GetLaneId(), LaneId);

		return StateStream;
	}

	template<typename EntityType>
	void FStateStreamProducer::CreateEntityData(TStateStreamHandle<EntityType>& OutHandle, EntityType&& EntityData, int32 SourceTypeId,
		EEntityMobility Mobility)
	{
		if (OutHandle.IsHandleValid())
		{
			return;
		}

		if (AutoRTFM::IsClosed())
		{
			// The stream's locks and atomics are not transactional: the entity's index is reserved in the open, the handle is
			// written in the closed so that an abort rolls it back. The creation is listed at commit, where it lands after the
			// seals the transaction queued before it and before its writes, which also run at commit: in the order of the open
			// code, so no tick carries the entity without the components written with it. An abort lists it and removes it at
			// once, so no consumer keeps it. The stream takes a copy made in the open: an abort frees what the closed data
			// allocated, which a moved value would share.
			TEntityStateStream<EntityType>* StateStream = nullptr;
			uint32 EntityIndex = 0;
			AutoRTFM::Open([&]()
			{
				StateStream = GetStateStream<EntityType>();
				if (StateStream && !StateStream->HasSubscriptions())
				{
					StateStream = nullptr;
				}
				if (StateStream)
				{
					TStateStreamHandle<EntityType> NewHandle = StateStream->TypedProducerProxy().ReserveEntityData(EntityType(EntityData), SourceTypeId, Mobility);
					EntityIndex = NewHandle.GetEntityIndex();
					NewHandle.DetachKeepingReference();
				}
			});

			if (StateStream)
			{
				OutHandle.AdoptOpenEntity(*StateStream, EntityIndex);
				AutoRTFM::OnCommit([StateStream, EntityIndex]()
				{
					if (!StateStream->IsHandleAccessDisabled())
					{
						StateStream->TypedProducerProxy().PublishEntityData(EntityIndex);
					}
				});
				AutoRTFM::OnAbort([StateStream, EntityIndex]()
				{
					StateStream->TypedProducerProxy().PublishEntityData(EntityIndex);
					StateStream->TypedProducerProxy().RemoveEntityData(EntityIndex);
					StateStream->ReleaseReference();
				});
			}
			return;
		}

		TEntityStateStream<EntityType>* StateStream = GetStateStream<EntityType>();
		if (StateStream && StateStream->HasSubscriptions())
		{
			OutHandle = StateStream->TypedProducerProxy().AddEntityData(MoveTemp(EntityData), SourceTypeId, Mobility);
		}
	}
}

#undef UE_API
