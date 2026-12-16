// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "EntityStateStream.h"
#include "HAL/PlatformTLS.h"
#include "Misc/Optional.h"
#include "StateStreamDebugRenderer.h"
#include "StateStreamDefinitions.h"
#include "StateStreamLane.h"
#include "StateStreamTypeId.h"
#include "Templates/SharedPointer.h"

#include <atomic>

#define UE_API STATESTREAM_API

namespace UE::StateStream
{
	/** Which entities a query visits. Created/Deleted are one-shot: a query sees each entity once per window. */
	enum class EFilterDataState : uint8
	{
		Valid,
		Dirty,
		Created,
		Deleted
	};

	/** A consumer's published interpolation target, held apart from the consumer so a deferred transport can carry
	 *  it without claiming the consumer's lifetime. */
	struct FConsumerFrameTime
	{
		/** The time the slowest lane read has published up to; each delivered batch updates it */
		std::atomic<StateStreamTime> PublishedTime{0};

		/** Record the time a lane's delivered batch reaches, and retarget to the oldest across lanes so no lane
		 *  is interpolated past what it has published. Call in order with the batch becoming visible. */
		UE_API void PublishLaneTime(uint32 LaneId, StateStreamTime LaneTime);

		/** Whether a frame may open at Time: no later than every lane read published up to. True while none published yet. */
		UE_API bool IsTimePublished(StateStreamTime Time);

		/** Stop a lane the consumer no longer reads from holding the target back: the target moves to the oldest time across
		 *  the lanes still read. */
		UE_API void RemoveLane(uint32 LaneId);

	private:
		/** Set the target to the oldest time across LaneTimes, which holds one at least. Under LaneTimesLock. */
		void RetargetPublishedTime();

		/** Time each lane's newest delivered batch reaches. Guarded because the default transport publishes
		 *  from every producer thread. */
		TMap<uint32, StateStreamTime> LaneTimes;
		UE::FMutex LaneTimesLock;
	};

	/** Interpolates the streams it subscribes to (one consumer per stream and type), runs their systems and retires
	 *  old ticks. A stream's lane stays the unit of time: the target waits for the slowest lane read. Subscribing
	 *  to a stream nothing read yet has its producer start writing it. PublishProducerTicks runs on producer
	 *  threads, everything else on this one's. */
	class FStateStreamConsumer
	{
	public:
		/** InConsumerTypeId comes from GetConsumerTypeId<ConsumerType>() and picks the consumer proxies this
		 *  consumer reads, so a consumer replacing one of the same type takes over its proxies. */
		UE_API FStateStreamConsumer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager, uint32 InConsumerTypeId);
		UE_API virtual ~FStateStreamConsumer();

		FStateStreamConsumer(const FStateStreamConsumer&) = delete;
		FStateStreamConsumer& operator=(const FStateStreamConsumer&) = delete;

		/** Take over reading streams, from any lanes and any modules declaring them. None may have another consumer
		 *  of this type. */
		UE_API void AddStateStreams(TConstArrayView<uint32> StreamIds);
		void AddStateStream(uint32 StreamId)
		{
			AddStateStreams({StreamId});
		}
		void AddStateStream(IStateStream* StateStream)
		{
			check(StateStream);
			AddStateStreams({StateStream->GetStreamId()});
		}
		template<typename EntityType> void AddStateStream()
		{
			AddStateStreams({TEntityStateStream<EntityType>::Id});
		}

		/** For an AddStateStreams deferred to another thread: call on the producers' timeline first, so ticks
		 *  closed in between reach this consumer in order. AddStateStreams must follow before the next frame. The
		 *  reservation may overlap a consumer of this type still holding the streams: both receive every tick until
		 *  it releases them, and they must not run frames concurrently, since they share the type's proxy. */
		UE_API void ReserveStateStreams(TConstArrayView<uint32> StreamIds);
		void ReserveStateStream(uint32 StreamId)
		{
			ReserveStateStreams({StreamId});
		}
		void ReserveStateStream(IStateStream* StateStream)
		{
			check(StateStream);
			ReserveStateStreams({StateStream->GetStreamId()});
		}
		template<typename EntityType> void ReserveStateStream()
		{
			ReserveStateStreams({TEntityStateStream<EntityType>::Id});
		}

		/** Stop reading streams, so another consumer of this type can take them over. A lane left with none read
		 *  stops holding the interpolation target back. */
		UE_API void RemoveStateStreams(TConstArrayView<uint32> StreamIds);
		void RemoveStateStream(uint32 StreamId)
		{
			RemoveStateStreams({StreamId});
		}
		void RemoveStateStream(IStateStream* StateStream)
		{
			check(StateStream);
			RemoveStateStreams({StateStream->GetStreamId()});
		}
		template<typename EntityType> void RemoveStateStream()
		{
			RemoveStateStreams({TEntityStateStream<EntityType>::Id});
		}

		/** Called on the producer's thread with the ticks it just closed on LaneId at LaneTime: those of this consumer's
		 *  streams that had something new, none when they all hold as they are up to LaneTime. The default queues them
		 *  for BeginConsumerFrame; override to order them against the consumer's own work, then ApplyPublishedTicks
		 *  and FConsumerFrameTime::PublishLaneTime. */
		UE_API virtual void PublishProducerTicks(uint32 LaneId, StateStreamTime LaneTime, TArray<FPublishedProducerTick>&& Batch);

		/** Have the next frame interpolate at Time instead of the published target (the oldest newest tick across
		 *  lanes). Consumer thread, before the frame opens; deliveries never override it, and it applies to that
		 *  frame only. */
		UE_API void RequestInterpolationTime(StateStreamTime Time);

		/** The open frame's interpolation time. Between frames, the time the next frame would open with: the
		 *  requested time if any, else the published target. Consumer thread: a request or a frame opening changes it
		 *  unsynchronized. */
		UE_API StateStreamTime GetInterpolationTime() const;

		/** Interpolate part of the frame early, for a reader that runs before BeginConsumerFrame. The first call
		 *  opens the frame; BeginConsumerFrame then skips what these did and runs every post-update. */
		template<typename EntityType> void InterpolateStreamEntity();
		template<typename EntityType, typename ComponentType> void InterpolateStreamComponent();

		/** Run the system functions registered against the streams this consumer reads. Consumer
		 *  thread; must follow BeginConsumerFrame, whose interpolation produces the data they read. */
		UE_API void ExecuteRegisteredSystems();
		
		/** Take delivery of everything published so far, then interpolate to the current target whatever the
		 *  partial interpolations have not. Consumer thread. */
		UE_API void BeginConsumerFrame();
		
		/** Request Time and begin the frame at it. */
		UE_API void BeginConsumerFrame(StateStreamTime Time);

		/**
		 * Retire ticks older than the interpolated one. Runs after every reader of the frame, which the caller orders, or entity data disappears from under it.
		 * A consumer type with a thread validator may close on any thread it accepts; one without closes on the thread that opened the frame.
		 */
		UE_API void EndConsumerFrame();

		/** Lanes this consumer reads streams of. */
		const TArray<uint32>& GetProducerLanes() const
		{
			return ProducerLanes;
		}

		/** True from AddStateStreams taking the stream with this id until RemoveStateStreams releases it. */
		bool IsConsumingStream(uint32 StreamId) const
		{
			return ConsumedStreamIds.IsValidIndex(static_cast<int32>(StreamId)) && ConsumedStreamIds[static_cast<int32>(StreamId)];
		}

		/** Consumer type this consumer was constructed with, and the slot of the consumer proxies it reads. */
		uint32 GetConsumerTypeId() const
		{
			return ConsumerTypeId;
		}

		// Queries: consumer thread, between BeginConsumerFrame and EndConsumerFrame. Entity walks live in
		// TEntityConsumerQueries so they can reach the concrete consumer's gate.

		/** The entity stream for EntityType, or null while nothing reads it. Asserts if it exists but this consumer
		 *  does not read it. */
		template<typename EntityType>
		TEntityStateStream<EntityType>* GetStateStream() const;

		template<typename EntityType, typename ComponentType> int32 NumValidComponents() const;
		template<typename EntityType, typename ComponentType> int32 NumDirtyComponents() const;
		template<typename EntityType> int32 NumValidEntities() const;
		template<typename EntityType> int32 NumDirtyEntities() const;

		template<typename EntityType, typename ComponentType> bool HasValidComponent(const int32 EntityIndex) const;
		template<typename EntityType, typename ComponentType> bool HasDirtyComponent(const int32 EntityIndex) const;
		template<typename EntityType> bool HasCreatedEntity(const int32 EntityIndex) const;
		template<typename EntityType> bool HasDeletedEntity(const int32 EntityIndex) const;
		template<typename EntityType> bool HasDirtyEntity(const int32 EntityIndex) const;
		template<typename EntityType, typename TagType> bool HasTaggedEntity(const int32 EntityIndex) const;

		/** Copy one entity's component into OutComponentData. Returns false, leaving it untouched, when the
		 *  entity has no valid component of that type. Prefer a walk that reads in place when visiting many. */
		template<typename EntityType, typename ComponentType>
		bool ExtractComponentData(const int32 EntityIndex, ComponentType& OutComponentData) const;

		/** The entity shows its newest write of the component as written rather than blended, until the tick SnapTickIndex names shows as
		 *  written. Returns the index to pass on the next frames, 0 once done: see TEntityConsumerProxy::SnapComponentData. Inside the frame,
		 *  after its interpolation. */
		template<typename EntityType, typename ComponentType>
		uint32 SnapComponentData(const int32 EntityIndex, const uint32 SnapTickIndex = 0);

		/** The consumer side created the entity's data by a command: checked against the next frame window, and visited by its readers
		 *  (ForeachCreatedCommands). Consumer thread, between frames. */
		template<typename EntityType> void EnqueueCreateCommand(const uint32 EntityIndex) const;

		/** The consumer side removed the entity by a command, ahead of the tick deleting it: visited by the next frame's readers
		 *  (ForeachDeletedCommands). Consumer thread, between frames. */
		template<typename EntityType> void EnqueueDeleteCommand(const uint32 EntityIndex) const;

		/** Calls VisitFunction(int32 EntityIndex) for each entity whose data a command created before this frame. Inside the frame. */
		template<typename EntityType, typename FunctionType>
		void ForeachCreatedCommands(const FunctionType& VisitFunction) const;

		/** Calls VisitFunction(int32 EntityIndex) for each entity a command removed before this frame. Inside the frame. */
		template<typename EntityType, typename FunctionType>
		void ForeachDeletedCommands(const FunctionType& VisitFunction) const;

	protected:
		/** Disconnect from the manager and every lane. A consumer overriding PublishProducerTicks must call it first
		 *  in its own destructor, or a producer may call it on a half-destroyed object. Idempotent. */
		UE_API void Shutdown();

		/** Make a published batch visible to the interpolation of InConsumerTypeId's consumer proxies. Static so a
		 *  deferred transport captures the manager (which owns the streams) instead of the consumer. */
		static UE_API void ApplyPublishedTicks(uint32 InConsumerTypeId, TArrayView<FPublishedProducerTick> Batch);

		/** Manager owning the streams. Capture this in a deferred transport to keep them alive. */
		const TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe>& GetStreamManager() const
		{
			return Manager;
		}

		/** The published target (never a requested time), for a PublishProducerTicks override to capture instead of the
		 *  consumer, so it can publish each batch's lane time. */
		const TSharedRef<FConsumerFrameTime, ESPMode::ThreadSafe>& GetFrameTime() const
		{
			return FrameTime;
		}

	private:
		template<typename DerivedConsumer> friend class TEntityConsumerQueries;

		/** The consumer proxy this consumer reads on EntityType's stream, or null while nothing reads it.
		 *  Checked like GetStateStream. */
		template<typename EntityType>
		Private::TEntityConsumerProxy<EntityType>* FindConsumerProxy() const;

		/** ApplyPublishedTicks for a batch from the default queue, checking it came from a lane this
		 *  consumer reads. */
		UE_API void ApplyPublishedBatch(uint32 LaneId, TArrayView<FPublishedProducerTick> Batch);

		/** Hand streams already dropped from ConsumedStreams back to the manager, then forget their lanes and
		 *  queued ticks. */
		UE_API void ReleaseConsumedStreams(TConstArrayView<IStateStream*> Streams);

		/** Take delivery and fix the frame's target, once per frame. */
		UE_API void OpenConsumerFrame();

		/** Asserts the caller may read through this consumer. The consumer type's thread validator decides when it
		 *  declares one (see GetConsumerTypeId), otherwise only the thread inside the open frame may. */
		void CheckConsumerThread(const TCHAR* ReadName) const
		{
#if DO_CHECK
			if (ConsumerThreadValidator)
			{
				checkf(ConsumerThreadValidator(), TEXT("%s read from thread %u, which its consumer type does not allow to consume."),
					ReadName, FPlatformTLS::GetCurrentThreadId());
			}
			else
			{
				const uint32 OpenFrameThreadId = FrameThreadId.load(std::memory_order_relaxed);
				checkf(OpenFrameThreadId == 0 || OpenFrameThreadId == FPlatformTLS::GetCurrentThreadId(),
					TEXT("%s read off the consumer thread during a consumer frame: nothing orders that read against the frame's interpolation"),
					ReadName);
			}
#endif
		}

		/** A batch waiting for the next BeginConsumerFrame, tagged with the lane that produced it. */
		struct FPendingBatch
		{
			uint32 LaneId = 0;
			TArray<FPublishedProducerTick> Ticks;
		};

		/** Manager owning the lane table and the state streams. Shared because a consumer is not bound
		 *  to the lifetime of whatever created it. */
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> Manager;

		/** Lanes of the streams this consumer reads, each dropped with its last stream. */
		TArray<uint32> ProducerLanes;

		/** Streams claimed by AddStateStreams, in claim order. Kept here rather than read from the manager, whose
		 *  per-lane list belongs to the producer thread. */
		TArray<IStateStream*> ConsumedStreams;

		/** ConsumedStreams by stream id, for the lookup checks. */
		TBitArray<> ConsumedStreamIds;

		const uint32 ConsumerTypeId;

		/** Interpolation target. Held by shared ref so PublishProducerTicks overrides can hand it to a
		 *  deferred transport without that transport outliving, or having to wait for, this consumer. */
		TSharedRef<FConsumerFrameTime, ESPMode::ThreadSafe> FrameTime;

		/** Batches handed over by the default PublishProducerTicks, awaiting the next BeginConsumerFrame.
		 *  Guarded because producers on several threads may publish between two frames. */
		TArray<FPendingBatch> PendingBatches;
		UE::FMutex PendingBatchesLock;

		/** From the frame's first interpolation to EndConsumerFrame. The time is fixed at the open, since a batch
		 *  delivered mid-frame moves the published target ahead of the ticks this frame applied. */
		bool bIsFrameOpen = false;
		StateStreamTime InterpolationTime = 0;

		/** Set by RequestInterpolationTime, cleared by EndConsumerFrame. Consumer thread only, unlike the published
		 *  target, which is why it is kept apart from it. */
		TOptional<StateStreamTime> RequestedTime;

#if DO_CHECK
		/** Thread inside BeginConsumerFrame/EndConsumerFrame, 0 outside. Without a consumer thread validator,
		 *  reads between frames are allowed on purpose (render loop, primitive commands). */
		std::atomic<uint32> FrameThreadId = 0;

		/** Threads the consumer type allows to read, or null to allow only the open frame's thread */
		FThreadValidator ConsumerThreadValidator = nullptr;
#endif
	};

	/** Passed to query callables: which entity, and what happened to it this window. Consumer-specific data
	 *  (e.g. a render binding) goes through the consumer's own accessors, never here. */
	template<typename EntityType>
	struct TEntityConsumerContext
	{
		/** Queries take the entity type from here, so a callable naming this context names neither. */
		using FEntityType = EntityType;

		int32 EntityIndex = INDEX_NONE;
		bool bIsCreated = false;
		bool bIsDeleted = false;
		bool bIsDirty = false;

		TEntityConsumerContext(const int32 InEntityIndex, const Private::TEntityConsumerProxy<EntityType>& ConsumerProxy)
		:	EntityIndex(InEntityIndex)
		,	bIsCreated(ConsumerProxy.HasEntityTag(Private::EEntityTagType::Created, InEntityIndex))
		,	bIsDeleted(ConsumerProxy.HasEntityTag(Private::EEntityTagType::Deleted, InEntityIndex))
		,	bIsDirty(ConsumerProxy.HasEntityTag(Private::EEntityTagType::Dirty, InEntityIndex))
		{
		}

		/** For a walk reading the window's tags a word of entities at a time (see TEntityConsumerProxy::QueryEntityBits) */
		TEntityConsumerContext(const int32 InEntityIndex, const bool bInIsCreated, const bool bInIsDeleted, const bool bInIsDirty)
		:	EntityIndex(InEntityIndex)
		,	bIsCreated(bInIsCreated)
		,	bIsDeleted(bInIsDeleted)
		,	bIsDirty(bInIsDirty)
		{
		}
	};

	/** Which frames ForeachTaggedEntities visits a trigger on */
	enum class ETagWindow : uint8
	{
		/** The frame its tick enters the window, once */
		Taken,

		/** Every frame that blends toward its tick, after the lerp start: those ticks share the interpolated tick's time, so a snap on each
		 *  of them shows the tagged write (see TEntityConsumerProxy::QueryBlendTaggedEntities). None once the tick shows as written. */
		Blended
	};

	/** Entity walks, mixed in next to FStateStreamConsumer (class FMyConsumer : public FStateStreamConsumer,
	 *  public TEntityConsumerQueries<FMyConsumer>) so each walk can ask the concrete consumer's IsQueryValid. The context type is the
	 *  callable's second parameter: TEntityConsumerContext, or a type derived from it that the consumer's MakeContext fills. */
	template<typename DerivedConsumer>
	class TEntityConsumerQueries
	{
	public:
		/** Entity walks. Callable: (const EntityType&, const TEntityConsumerContext<EntityType>&) */
		template<typename FunctionType> void ForeachValidEntities(const FunctionType& Function) const
		{
			ForeachEntityData(Function, EFilterDataState::Valid);
		}
		template<typename FunctionType> void ForeachDirtyEntities(const FunctionType& Function) const
		{
			ForeachEntityData(Function, EFilterDataState::Dirty);
		}
		template<typename FunctionType> void ForeachCreatedEntities(const FunctionType& Function) const
		{
			ForeachEntityData(Function, EFilterDataState::Created);
		}
		template<typename FunctionType> void ForeachDeletedEntities(const FunctionType& Function) const
		{
			ForeachEntityData(Function, EFilterDataState::Deleted);
		}

		/** Every entity holding the component, or only those written this window.
		 *  Callable: (const ComponentType&, const TEntityConsumerContext<EntityType>&) */
		template<typename FunctionType> void ForeachValidComponents(const FunctionType& Function) const
		{
			ForeachComponentData(Function, false);
		}
		template<typename FunctionType> void ForeachDirtyComponents(const FunctionType& Function) const
		{
			ForeachComponentData(Function, true);
		}

		/** Components of the entities matching a filter expression (see UE::StateStream::Filter).
		 *  Callable: (const TComponentIterator<EntityType>&, const TEntityConsumerContext<EntityType>&) */
		template<typename FilterType, typename FunctionType>
		void ForeachFilteredComponents(const FilterType& Filter, const FunctionType& Function) const;

		/** Entities that had TagType triggered, on the frames TagWindow picks. Taken: each trigger once, gated as a dirty entity. Blended:
		 *  an entity tagged twice is visited twice, on frames it may not be dirty, and ungated: a snap must reach an entity not bound yet.
		 *  Callable: (const EntityType&, const TEntityConsumerContext<EntityType>&) */
		template<typename TagType, typename FunctionType>
		void ForeachTaggedEntities(const FunctionType& Function, const ETagWindow TagWindow = ETagWindow::Taken) const;

		/** Whether a walk visits this entity. Hidden by a consumer that binds entities to its own data;
		 *  DataState is what tells it which side of that binding the walk is for. */
		template<typename EntityType>
		bool IsQueryValid(const TEntityConsumerContext<EntityType>&, const EFilterDataState) const
		{
			return true;
		}

		/** The context a walk hands its callable. Hidden by a consumer whose context type carries its own data. */
		template<typename ContextType>
		ContextType MakeContext(const int32 EntityIndex, const bool bIsCreated, const bool bIsDeleted, const bool bIsDirty) const
		{
			return ContextType(EntityIndex, bIsCreated, bIsDeleted, bIsDirty);
		}

	private:
		const DerivedConsumer& Self() const
		{
			return static_cast<const DerivedConsumer&>(*this);
		}

		/** Shared implementations behind the named walks. Private so a caller states which set it wants
		 *  by name rather than by an enum argument. */
		template<typename FunctionType>
		void ForeachEntityData(const FunctionType& Function, const EFilterDataState DataState) const;
		template<typename FunctionType>
		void ForeachComponentData(const FunctionType& Function, const bool bDirtyOnly) const;

		/** Function(EntityData, Context) for the entities of the bits GetBits(const TEntityConsumerProxy&) picks (null for none),
		 *  each visited when IsQueryValid for DataState */
		template<typename FunctionType, typename BitsFunctionType>
		void ForeachEntityBits(const FunctionType& Function, const EFilterDataState DataState, const BitsFunctionType& GetBits) const;
	};

	template<typename EntityType>
	TEntityStateStream<EntityType>* FStateStreamConsumer::GetStateStream() const
	{
		TEntityStateStream<EntityType>* StateStream = static_cast<TEntityStateStream<EntityType>*>(
			Manager->GetStreamPointer(TEntityStateStream<EntityType>::Id));

		checkf(!StateStream || IsConsumingStream(TEntityStateStream<EntityType>::Id),
			TEXT("%s is read by another consumer, not this one"), EntityType::DebugName);

		CheckConsumerThread(EntityType::DebugName);

		return StateStream;
	}

	template<typename EntityType>
	Private::TEntityConsumerProxy<EntityType>* FStateStreamConsumer::FindConsumerProxy() const
	{
		TEntityStateStream<EntityType>* StateStream = GetStateStream<EntityType>();
		return StateStream ? &StateStream->TypedConsumerProxy(ConsumerTypeId) : nullptr;
	}

	template<typename EntityType>
	void FStateStreamConsumer::InterpolateStreamEntity()
	{
		OpenConsumerFrame();
		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			ConsumerProxy->InterpolateFrameData(InterpolationTime);
		}
	}

	template<typename EntityType, typename ComponentType>
	void FStateStreamConsumer::InterpolateStreamComponent()
	{
		OpenConsumerFrame();
		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			ConsumerProxy->template InterpolateComponentData<ComponentType>(InterpolationTime);
		}
	}

	template<typename DerivedConsumer>
	template<typename FunctionType>
	void TEntityConsumerQueries<DerivedConsumer>::ForeachEntityData(const FunctionType& Function, const EFilterDataState DataState) const
	{
		using EntityType = typename Private::TSecondArgOf<FunctionType>::FEntityType;
		ForeachEntityBits(Function, DataState, [DataState](const Private::TEntityConsumerProxy<EntityType>& ConsumerProxy) -> const Private::FChunkedBitArray*
		{
			switch (DataState)
			{
				case EFilterDataState::Valid:   return &ConsumerProxy.GetValidItems();
				case EFilterDataState::Dirty:   return &ConsumerProxy.GetEntityTag(Private::EEntityTagType::Dirty);
				case EFilterDataState::Created: return &ConsumerProxy.GetEntityTag(Private::EEntityTagType::Created);
				case EFilterDataState::Deleted: return &ConsumerProxy.GetEntityTag(Private::EEntityTagType::Deleted);
				default:                        return nullptr;
			}
		});
	}

	template<typename DerivedConsumer>
	template<typename FunctionType, typename BitsFunctionType>
	void TEntityConsumerQueries<DerivedConsumer>::ForeachEntityBits(const FunctionType& Function, const EFilterDataState DataState, const BitsFunctionType& GetBits) const
	{
		const FScopedConsumerTiming Timing(Self().GetConsumerTypeId(), EConsumerTimingStep::Query);
		using ContextType = Private::TSecondArgOf<FunctionType>;
		using EntityType = typename ContextType::FEntityType;
		const Private::TEntityConsumerProxy<EntityType>* const ConsumerProxyPtr = Self().template FindConsumerProxy<EntityType>();
		const Private::FChunkedBitArray* const Bits = ConsumerProxyPtr ? GetBits(*ConsumerProxyPtr) : nullptr;
		if (!Bits)
		{
			return;
		}
		const Private::TEntityConsumerProxy<EntityType>& ConsumerProxy = *ConsumerProxyPtr;
		ConsumerProxy.QueryEntityBits(*Bits, [this, &Function, &ConsumerProxy, DataState](const int32 EntityIndex, const bool bIsCreated, const bool bIsDeleted,
			const bool bIsDirty)
		{
			const ContextType Context = Self().template MakeContext<ContextType>(EntityIndex, bIsCreated, bIsDeleted, bIsDirty);
			if (Self().IsQueryValid(Context, DataState))
			{
				Function(ConsumerProxy.GetEntityData(EntityIndex), Context);
			}
		});
	}

	template<typename DerivedConsumer>
	template<typename FunctionType>
	void TEntityConsumerQueries<DerivedConsumer>::ForeachComponentData(const FunctionType& Function, const bool bDirtyOnly) const
	{
		const FScopedConsumerTiming Timing(Self().GetConsumerTypeId(), EConsumerTimingStep::Query);
		using ComponentType = Private::TFirstArgOf<FunctionType>;
		using ContextType = Private::TSecondArgOf<FunctionType>;
		using EntityType = typename ContextType::FEntityType;

		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxyPtr = Self().template FindConsumerProxy<EntityType>())
		{
			Private::TEntityConsumerProxy<EntityType>& ConsumerProxy = *ConsumerProxyPtr;
			const EFilterDataState DataState = bDirtyOnly ? EFilterDataState::Dirty : EFilterDataState::Valid;

			auto QueryFunction = [this, &Function, DataState](const ComponentType& ComponentData, const int32 EntityIndex, const bool bIsCreated,
				const bool bIsDirty)
			{
				// A component walk never visits a deleted entity
				const ContextType Context = Self().template MakeContext<ContextType>(EntityIndex, bIsCreated, false /*bIsDeleted*/, bIsDirty);
				if (Self().IsQueryValid(Context, DataState))
				{
					Function(ComponentData, Context);
				}
			};

			ConsumerProxy.template QueryComponentData<ComponentType>(QueryFunction, bDirtyOnly);
		}
	}

	template<typename DerivedConsumer>
	template<typename FilterType, typename FunctionType>
	void TEntityConsumerQueries<DerivedConsumer>::ForeachFilteredComponents(const FilterType& Filter, const FunctionType& Function) const
	{
		const FScopedConsumerTiming Timing(Self().GetConsumerTypeId(), EConsumerTimingStep::Query);
		using ContextType = Private::TSecondArgOf<FunctionType>;
		using EntityType = typename ContextType::FEntityType;

		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxyPtr = Self().template FindConsumerProxy<EntityType>())
		{
			Private::TEntityConsumerProxy<EntityType>& ConsumerProxy = *ConsumerProxyPtr;

			// The filter expression already selected the entities, so the gate only needs to know which
			// side of the binding the walk is on: a walk restricted to created entities is the one that binds them, Created && Deleted
			// ones included (never bound, so a gate asking for a binding on leaving entities would skip them), and one restricted to
			// deleted entities the one for leaving entities.
			constexpr EFilterDataState DataState = Filter::TRequiresCreated<FilterType>::Value ? EFilterDataState::Created
				: Filter::TRequiresDeleted<FilterType>::Value ? EFilterDataState::Deleted : EFilterDataState::Valid;

			ConsumerProxy.QueryFilteredEntities(Filter,
				[this, &Function](const TComponentIterator<EntityType>& Iterator, const bool bIsCreated, const bool bIsDeleted, const bool bIsDirty)
				{
					const ContextType Context = Self().template MakeContext<ContextType>(Iterator.GetEntityIndex(), bIsCreated, bIsDeleted, bIsDirty);
					if (Self().IsQueryValid(Context, DataState))
					{
						Function(Iterator, Context);
					}
				});
		}
	}

	template<typename DerivedConsumer>
	template<typename TagType, typename FunctionType>
	void TEntityConsumerQueries<DerivedConsumer>::ForeachTaggedEntities(const FunctionType& Function, const ETagWindow TagWindow) const
	{
		using ContextType = Private::TSecondArgOf<FunctionType>;
		using EntityType = typename ContextType::FEntityType;
		if (TagWindow == ETagWindow::Taken)
		{
			// A trigger is a write, so a tagged entity is by definition dirty this window
			ForeachEntityBits(Function, EFilterDataState::Dirty, [](const Private::TEntityConsumerProxy<EntityType>& ConsumerProxy)
			{
				return ConsumerProxy.GetEntityTagPtr(Private::GetTagTypeId<EntityType, TagType>());
			});
			return;
		}

		const FScopedConsumerTiming Timing(Self().GetConsumerTypeId(), EConsumerTimingStep::Query);
		if (const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = Self().template FindConsumerProxy<EntityType>())
		{
			ConsumerProxy->template QueryBlendTaggedEntities<TagType>([this, &Function, ConsumerProxy](const int32 EntityIndex)
			{
				const ContextType Context = Self().template MakeContext<ContextType>(EntityIndex,
					ConsumerProxy->HasEntityTag(Private::EEntityTagType::Created, EntityIndex),
					ConsumerProxy->HasEntityTag(Private::EEntityTagType::Deleted, EntityIndex),
					ConsumerProxy->HasEntityTag(Private::EEntityTagType::Dirty, EntityIndex));
				Function(ConsumerProxy->GetEntityData(EntityIndex), Context);
			});
		}
	}

	template<typename EntityType, typename ComponentType>
	int32 FStateStreamConsumer::NumValidComponents() const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy ? ConsumerProxy->template NumValidComponents<ComponentType>() : 0;
	}

	template<typename EntityType, typename ComponentType>
	int32 FStateStreamConsumer::NumDirtyComponents() const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy ? ConsumerProxy->template NumDirtyComponents<ComponentType>() : 0;
	}

	template<typename EntityType>
	int32 FStateStreamConsumer::NumValidEntities() const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy ? ConsumerProxy->NumValidEntities() : 0;
	}

	template<typename EntityType>
	int32 FStateStreamConsumer::NumDirtyEntities() const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy ? ConsumerProxy->NumDirtyEntities() : 0;
	}

	template<typename EntityType, typename ComponentType>
	bool FStateStreamConsumer::HasValidComponent(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->template HasValidComponent<ComponentType>(EntityIndex);
	}

	template<typename EntityType, typename ComponentType>
	bool FStateStreamConsumer::HasDirtyComponent(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->template HasDirtyComponent<ComponentType>(EntityIndex);
	}

	template<typename EntityType>
	bool FStateStreamConsumer::HasCreatedEntity(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->HasEntityTag(Private::EEntityTagType::Created, EntityIndex);
	}

	template<typename EntityType>
	bool FStateStreamConsumer::HasDeletedEntity(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->HasEntityTag(Private::EEntityTagType::Deleted, EntityIndex);
	}

	template<typename EntityType>
	bool FStateStreamConsumer::HasDirtyEntity(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->HasEntityTag(Private::EEntityTagType::Dirty, EntityIndex);
	}

	template<typename EntityType, typename TagType>
	bool FStateStreamConsumer::HasTaggedEntity(const int32 EntityIndex) const
	{
		const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy && ConsumerProxy->HasEntityTag(Private::GetTagTypeId<EntityType, TagType>(), EntityIndex);
	}

	template<typename EntityType, typename ComponentType>
	bool FStateStreamConsumer::ExtractComponentData(const int32 EntityIndex, ComponentType& OutComponentData) const
	{
		if (const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			if (const ComponentType* ComponentData = EntityIndex != INDEX_NONE ? ConsumerProxy->template FindComponentData<ComponentType>(EntityIndex) : nullptr)
			{
				OutComponentData = *ComponentData;
				return true;
			}
		}
		return false;
	}

	template<typename EntityType, typename ComponentType>
	uint32 FStateStreamConsumer::SnapComponentData(const int32 EntityIndex, const uint32 SnapTickIndex)
	{
		Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>();
		return ConsumerProxy ? ConsumerProxy->template SnapComponentData<ComponentType>(EntityIndex, SnapTickIndex) : 0;
	}

	template<typename EntityType>
	void FStateStreamConsumer::EnqueueCreateCommand(const uint32 EntityIndex) const
	{
		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			// The lists are emptied when the frame ends: a command sent inside it would never reach a reader.
			checkf(!bIsFrameOpen, TEXT("A create command was sent inside a consumer frame: its readers would never see it"));

			if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
			{
				UE_LOGF(LogStateStream, Log, "[RT][%ls][Entity=%u]-Create render resources | PublishedTime=[%f]",
					EntityType::DebugName, EntityIndex, static_cast<double>(FrameTime->PublishedTime.load(std::memory_order_relaxed)));
			}

			ConsumerProxy->EnqueueCreateCommand(EntityIndex);
		}
	}

	template<typename EntityType>
	void FStateStreamConsumer::EnqueueDeleteCommand(const uint32 EntityIndex) const
	{
		if (Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			checkf(!bIsFrameOpen, TEXT("A delete command was sent inside a consumer frame: its readers would never see it"));

			if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
			{
				UE_LOGF(LogStateStream, Log, "[RT][%ls][Entity=%u]-Destroy render resource | PublishedTime=[%f]",
					EntityType::DebugName, EntityIndex, static_cast<double>(FrameTime->PublishedTime.load(std::memory_order_relaxed)));
			}

			ConsumerProxy->EnqueueDeleteCommand(EntityIndex);
		}
	}

	template<typename EntityType, typename FunctionType>
	void FStateStreamConsumer::ForeachCreatedCommands(const FunctionType& VisitFunction) const
	{
		if (const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			ConsumerProxy->ForeachCreatedCommands(VisitFunction);
		}
	}

	template<typename EntityType, typename FunctionType>
	void FStateStreamConsumer::ForeachDeletedCommands(const FunctionType& VisitFunction) const
	{
		if (const Private::TEntityConsumerProxy<EntityType>* ConsumerProxy = FindConsumerProxy<EntityType>())
		{
			ConsumerProxy->ForeachDeletedCommands(VisitFunction);
		}
	}
}

#undef UE_API
