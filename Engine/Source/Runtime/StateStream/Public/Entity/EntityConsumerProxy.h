// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header
// directly. TEntityConsumerProxy: the render-thread entry points (interpolation, queries, GC).

#include "Entity/EntityComponentUtils.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/BitArrayTable.h"
#include "Entity/EntityDataStore.h"
#include "Entity/ConsumerComponentState.h"
#include "Math/NumericLimits.h"
#include "Containers/Array.h"
#include "Containers/PublishOncePtr.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StateStreamDebugRenderer.h"

namespace UE::StateStream::Private
{
	/** An entity whose deletion the consumer took in, and the tick that deleted it */
	struct FDeletedEntityTick
	{
		/** The entity */
		int32 EntityIndex = INDEX_NONE;

		/** The tick that deleted it */
		uint32 TickIndex = 0;
	};

	/** Consumer side of an entity stream: interpolates each frame's tick window into the data queries read. */
	template<typename EntityType>
	struct TEntityConsumerProxy final : public IConsumerProxy
	{
		/** Sizes the tables of component types, so a component's store is found by its type id */
		TEntityConsumerProxy(TEntityStateStream<EntityType>& InputStream, uint32 InConsumerTypeId);

		/** Owned by the stream and handed out by reference: a copy would split the consumer state */
		TEntityConsumerProxy(const TEntityConsumerProxy&) = delete;
		TEntityConsumerProxy& operator=(const TEntityConsumerProxy&) = delete;

		/** The number of values the consumer holds itself for a component type: this frame's blends */
		template<typename ComponentType>
		int32 NumStoredComponents() const;

		/** Get the number of modified entities given a component type */
		template<typename ComponentType>
		int32 NumDirtyComponents() const;

		/** Get the number of valid entities given a component type */
		template<typename ComponentType>
		int32 NumValidComponents() const;

		/** Get the number of valid entities given a component type */
		int32 NumValidEntities() const;

		/** Get the number of dirty entities given a component type */
		int32 NumDirtyEntities() const;

		/** Get the render time */
		StateStreamTime GetInterpolatedTime() const;

		/** The tick this proxy applied through, published after each GarbageCollectData. Any thread. */
		virtual uint32 GetConsumedTickIndex() const override;

		/** Whether the proxy was dropped (see DropProxy): it holds back none of the producer's ticks then. Any thread. */
		bool IsDropped() const;

		/** The proxy's consumer type has no consumer anymore, and the producer holds many ticks (see
		 *  FStateStreamManager::CheckRetainedTicks): the proxy lets go
		 *  of everything it holds, as made, and stops holding back the producer's ticks. A consumer claiming it later starts
		 *  from a join tick (see SetPublishedTick). Under the lane's consumer lock, no consumer reading the proxy. */
		void DropProxy();

		/** A consumer claims the proxy: a dropped one holds back the producer's ticks again, until its join tick. Under the
		 *  lane's consumer lock. */
		void AttachProxy();

		/** Bytes the consumer holds: its entity tags, its component stores and its overhead. The value blocks its pages share are
		 *  the producer's. Consumer thread. */
		FStreamMemoryStats GetMemoryStats() const;

		/** The whole proxy's GetMemoryStats as of the last frame the stat was shown, which RefreshDebugData publishes for the
		 *  producer's stat rows. Any thread. */
		FStreamMemoryStats GetStatMemory() const;

		/** The bytes of one component type's store as GetStatMemory counts them, 0 without one. Any thread. */
		uint64 GetComponentMemory(const uint32 ComponentTypeId) const;

		/** Get one of the consumer-owned ticks, null until the first published tick is adopted */
		template<EComponentTickType TickType>
		const TRefCountPtr<TProducerPublishedTick<EntityType>>& GetConsumerTick() const;

		/** Walk the entities holding a value of the component (all, or the dirty ones), never a deleted one. The callable
		 *  also takes whether the window created the entity and dirtied it, read once per 64 entities:
		 *  (const ComponentType&, int32 EntityIndex, bool bIsCreated, bool bIsDirty), copied once per page: a cheap callable.
		 *  GetEntityData gives the entity's data. */
		template<typename ComponentType, typename FunctionType>
		void QueryComponentData(const FunctionType& SystemFunction, const bool bDirtyData);

		/** The data of an entity the consumer holds */
		const EntityType& GetEntityData(const int32 EntityIndex) const;

		/** Execute all the render functions */
		virtual void ExecuteRegisteredSystems() override;

		/** Walk the entities of Bits (the valid set, a tag, a filter's match) a word of 64 at a time: Function(int32 EntityIndex,
		 *  bool bIsCreated, bool bIsDeleted, bool bIsDirty), the window's tags read once per word. The callable is copied once
		 *  per word, so its loop holds it in registers: a cheap callable. */
		template<typename FunctionType>
		void QueryEntityBits(const FChunkedBitArray& Bits, const FunctionType& Function) const;

		/** Query valid entities */
		template<typename FunctionType>
		void QueryValidEntities(const FunctionType& SystemFunction);

		/** Query dirty entities */
		template<typename FunctionType>
		void QueryDirtyEntities(const FunctionType& SystemFunction);

		/** Interpolate at AbsoluteTime every component this frame has not interpolated yet */
		virtual void InterpolateFrameData(StateStreamTime AbsoluteTime) override;

		/** Interpolate only ComponentType ahead of the rest of the frame, which then skips it.
		 *  AbsoluteTime must match every other interpolation of this stream in the frame. */
		template<typename ComponentType>
		void InterpolateComponentData(StateStreamTime AbsoluteTime);

		/** Clean the components/entities not used anymore, and end the frame's interpolation */
		virtual void GarbageCollectData() override;

		/** Publishes GetStatMemory and GetComponentMemory while the stat is shown */
		virtual void RefreshDebugData() override;

		/** Adopt the newest tick the producer published to this consumer */
		virtual void SetPublishedTick(const TRefCountPtr<FStateStreamTick>& Tick) override;

		/** The consumer store of a component type, null before its first interpolation */
		template <typename ComponentType>
		const TConsumerComponentState<EntityType,ComponentType>* GetComponentStore() const;

		/** Get the const component data */
		template<typename ComponentType>
		const ComponentType& GetComponentData(const int32 EntityIndex) const;

		/** The component data of an entity, or null when it has no valid component of that type */
		template<typename ComponentType>
		const ComponentType* FindComponentData(const int32 EntityIndex) const;

		/** The entity shows its newest write of the component as written, not blended toward, until the blend window's lerp start
		 *  reaches SnapTickIndex: 0 names the tick this frame blends toward. For a change a blend would misplace, such as a teleport.
		 *  Returns the tick index to pass on the next frames, 0 once that tick shows as written: a tag shows on the frame its tick
		 *  enters the blend window only, so the caller keeps the entity until then. Consumer thread, after the frame's interpolation. */
		template<typename ComponentType>
		uint32 SnapComponentData(const int32 EntityIndex, uint32 SnapTickIndex = 0);

		/** Function(int32 EntityIndex) for each trigger of TagType in the ticks this frame blends toward, after its lerp start: on every
		 *  frame of the blend, unlike QueryTaggedEntities, which visits a tick's tags on the frame it enters the window only, and none once
		 *  the tick shows as written. Those ticks share the interpolated tick's time. An entity tagged twice is visited twice. Consumer
		 *  thread, inside the frame. */
		template<typename TagType, typename FunctionType>
		void QueryBlendTaggedEntities(const FunctionType& Function) const;

		/** Records that the consumer side removed the entity by a command, ahead of the tick deleting it. Consumer thread, between
		 *  frames: the next frame's readers visit it (ForeachDeletedCommands). */
		void EnqueueDeleteCommand(const int32 EntityIndex);

		/** Records that the consumer side created the entity's data by a command, before the tick creating it is consumed. Consumer thread,
		 *  between frames: the next frame window checks that an entity it holds was created in it, and the frame's readers visit it
		 *  (ForeachCreatedCommands). */
		void EnqueueCreateCommand(const int32 EntityIndex);

		/** Calls VisitFunction(int32 EntityIndex) for each entity whose data a command created before this frame. Consumer thread, inside
		 *  the frame. */
		template<typename FunctionType>
		void ForeachCreatedCommands(const FunctionType& VisitFunction) const
		{
			for (const int32 EntityIndex : CreateCommands)
			{
				VisitFunction(EntityIndex);
			}
		}

		/** Calls VisitFunction(int32 EntityIndex) for each entity a command removed before this frame. Consumer thread, inside the frame. */
		template<typename FunctionType>
		void ForeachDeletedCommands(const FunctionType& VisitFunction) const
		{
			for (const int32 EntityIndex : DeleteCommands)
			{
				VisitFunction(EntityIndex);
			}
		}

		/** Check if the component data existsand is valid*/
		template<typename ComponentType>
		bool HasValidComponent(const int32 EntityIndex) const;

		/** Check if the component data exists and is dirty */
		template<typename ComponentType>
		bool HasDirtyComponent(const int32 EntityIndex) const;

		/** Source type (partition) the entity was created with */
		int32 GetSourceType(const int32 EntityIndex) const;

		/** Query entities created in the (LastTickIndex, InterpolatedTick] window. The
		 *  lambda is invoked with (const EntityType& EntityData, int32 EntityIndex). Backed by the
		 *  Created entity tag, unioned each interpolation from the per-tick Created lists. */
		template<typename FunctionType>
		void QueryCreatedEntities(const FunctionType& SystemFunction);

		/** Query entities deleted in the (LastTickIndex, InterpolatedTick] window. The
		 *  lambda is invoked with (const EntityType& EntityData, int32 EntityIndex). Backed by the
		 *  Deleted entity tag, unioned each interpolation from the per-tick Deleted lists. */
		template<typename FunctionType>
		void QueryDeletedEntities(const FunctionType& SystemFunction);

		/** Query entities with TagType triggered (TriggerTagData) in the (LastTickIndex, InterpolatedTick]
		 *  window, each trigger seen once. Lambda: (const EntityType& EntityData, int32 EntityIndex). */
		template<typename TagType, typename FunctionType>
		void QueryTaggedEntities(const FunctionType& SystemFunction);

		/** Whether a tick of the (LastTickIndex, InterpolatedTick] window tagged the entity: Created, Deleted, Dirty (a component
		 *  written, or the entity created or deleted), or a user tag (GetTagTypeId) triggered. Each tag is the union of the
		 *  window's ticks, so an event shows on the one frame that takes its tick in. Lock-free. */
		bool HasEntityTag(const int32 TagId, const int32 EntityIndex) const;
		bool HasEntityTag(const EEntityTagType TagType, const int32 EntityIndex) const;

		/** Iterate over the entities matching a compile-time filter expression (see UE::StateStream::Filter), with the window's
		 *  tags of each (see QueryEntityBits). The filter is evaluated to a single per-entity mask, intersected with the
		 *  alive-entity set, then iterated: Function(const TComponentIterator<EntityType>& Iterator, bool bIsCreated,
		 *  bool bIsDeleted, bool bIsDirty) */
		template<typename FilterType, typename FunctionType>
		void QueryFilteredEntities(const FilterType& InFilter, const FunctionType& Function) const;

		/** Get the stored per-entity mask for a component id + mask type, or nullptr if absent. */
		const FChunkedBitArray* GetComponentTagPtr(const int32 ComponentId, const EComponentTagType TagType) const;

		/** Set of entities alive as of the interpolated tick (see ConsumerEntities). */
		const FChunkedBitArray& GetValidItems() const;

		/** Per-entity tag (Dirty / Created / Deleted) refreshed each interpolation. */
		const FChunkedBitArray& GetEntityTag(const EEntityTagType TagType) const;

		/** Tolerant per-entity tag access by id (built-in or dynamic); nullptr when absent this frame. */
		const FChunkedBitArray* GetEntityTagPtr(const int32 TagId) const;

		/** OR the given source partition's id range into Out, word-aligned (chunk == 64 ids == one word).
		 *  Used by Filter::Source; includes freed-but-still-bound slots - intersect with GetValidItems. */
		void BuildSourceTag(const int32 SourceTypeId, FChunkedBitArray& Out) const;


	private :
		/** Move the tick window and its one-shot entity events to AbsoluteTime, once per frame: a second
		 *  window in the same frame would be empty and drop the first one's events. */
		void AdvanceFrameWindow(StateStreamTime AbsoluteTime);

		/** The frame takes in nothing, as the one before it (see bWasQuietFrame): the window moves to the frame's tick, and
		 *  nothing else is done for it, by the window, the components or the frame's end. False when the frame has something to
		 *  take in or to finish: it is advanced in full. */
		bool TrySkipQuietFrame(StateStreamTime AbsoluteTime);

		/** Take in the entity events of a tick of the window */
		void TakeTickEvents(TProducerPublishedTick<EntityType>& Tick);

		/** Interpolate one component to the frame's window, once per frame */
		void InterpolateComponent(int32 ComponentId);

		/** Interpolate every component the frame has not interpolated yet */
		void InterpolateRemainingComponents();

		/** The part of InterpolateComponent that touches only its own component's state, so components may replay in
		 *  parallel. False when there was nothing to replay. */
		bool ReplayComponentWindow(int32 ComponentId);

		/** Whether the frame interpolated the component already */
		FORCEINLINE bool IsComponentInterpolated(const int32 ComponentId) const
		{
			return (InterpolatedComponentIds[ComponentId >> WordShift].load(std::memory_order_relaxed) >> (ComponentId & (WordBits - 1))) & 1;
		}

		/** The frame's interpolated components forgotten */
		void ClearInterpolatedComponents()
		{
			for (std::atomic<uint64>& IdWord : InterpolatedComponentIds)
			{
				IdWord.store(0, std::memory_order_relaxed);
			}
		}

		/** Flag dirty the entities whose component of ComponentId is dirty */
		void MarkDirtyEntities(int32 ComponentId);

		/** Set one of the entity tags for this frame only */
		void SetFrameTag(const int32 TagId, const int32 EntityIndex);

		/** Every component store drops the entities of DroppedWords */
		void RemoveDroppedEntities();

		/** Everything the proxy holds let go of, as made (see DropProxy) */
		void ResetProxyState();

		/** Function(TConsumerBaseState& State) for each component state made so far, in type id order */
		template<typename FunctionType>
		void ForEachComponentState(const FunctionType& Function) const;

		/** A built-in entity tag of the frame, to write */
		FChunkedBitArray& GetFrameTag(const EEntityTagType TagType)
		{
			return EntityTags.GetBits(static_cast<int32>(TagType));
		}

		/** State stream the proxy is linked to */
		TEntityStateStream<EntityType>& StateStream;

		/** Consumer type this proxy interpolates for, which picks the registered systems it runs */
		const uint32 ConsumerTypeId;

		/** Newest published tick, the latest one interpolation may reach */
		TRefCountPtr<TProducerPublishedTick<EntityType>> PublishedTick;

		/** Tick the last interpolation moved toward, lerping from FindLerpStartTick: the newest tick before its time */
		TRefCountPtr<TProducerPublishedTick<EntityType>> InterpolatedTick;

		/** Oldest retained tick, seeded by SetPublishedTick and advanced by GarbageCollectData */
		TRefCountPtr<TProducerPublishedTick<EntityType>> OldestTick;

		/** OldestTick's index, the tick this proxy applied through: it is done with every tick before it, and may still
		 *  blend from this one. Written back for the producer, which retires every tick below the smallest across proxies
		 *  and unlinks its PrevTick, which the consumer never reads. 0 until the first frame ends: the proxy holds back
		 *  retirement from its creation. */
		std::atomic<uint32> ConsumedTickIndex = 0;

		/** See IsDropped. Written under the lane's consumer lock and PublishLock, read by the producer. */
		std::atomic<bool> bIsDropped = false;

		/** Orders the published ticks against a drop and a claim: a consumer that released its streams may still deliver a
		 *  tick it had queued (a render command) while the producer drops the proxy. Taken after the lane's consumer lock. */
		UE::FMutex PublishLock;

		/** GetStatMemory's entity bytes, written by RefreshDebugData while the stat is shown */
		std::atomic<uint64> EntityBytes = 0;

		/** GetStatMemory's component bytes, as EntityBytes */
		std::atomic<uint64> ComponentBytes = 0;

		/** GetStatMemory's overhead bytes, as EntityBytes */
		std::atomic<uint64> OverheadBytes = 0;

		/** Time of the last interpolation */
		StateStreamTime InterpolatedTime = 0;

		/** Index of the interpolated tick before the last interpolation, the lower bound of the event window */
		uint32 LastTickIndex = 0;

		/** Set by AdvanceFrameWindow, cleared by GarbageCollectData */
		bool bIsWindowAdvanced = false;

		/** The components the frame interpolated already, a bit per type id: set by InterpolateComponent, cleared by
		 *  GarbageCollectData */
		std::atomic<uint64> InterpolatedComponentIds[MaxTickComponentTypes / WordBits] = {};

		/** Time the frame's window was advanced to: a second interpolation in the frame must ask for the same */
		StateStreamTime RequestedTime = 0;

		/** What the frame replays of each component */
		FConsumerReplayFrame ReplayFrame;

		/** Frames since the blends' lists were last trimmed (see FConsumerReplayFrame::bTrimSlack) */
		int32 TrimCounter = 0;

		/** Whether the last frame ended took in nothing: no tick, no command, no deletion, landing on its tick. Run in full,
		 *  such a frame leaves nothing for the next one to clear or end: it cleared the tags and marks of the frame before
		 *  it, ended its blend and trimmed. A frame taking in nothing after it is skipped (see TrySkipQuietFrame), and so are
		 *  those after that one. Most streams change in few frames, and publish no tick in the others. */
		bool bWasQuietFrame = false;

		/** Whether the frame is skipped (see TrySkipQuietFrame): set as its window advances, cleared by GarbageCollectData */
		bool bIsSkippedFrame = false;

		/** The entity tags of the (LastTickIndex, InterpolatedTick] window. The components' Valid and Dirty bits are in
		 *  their stores. */
		FBitArrayTable EntityTags{static_cast<int32>(EEntityTagType::Num)};

		/** Live entities: their creation was taken in, and their final visit, if they were deleted, has not passed yet.
		 *  Stands in for the store's valid bits, which the producer clears when it frees an index. */
		FChunkedBitArray ConsumerEntities;

		/** The deletions taken in, until the lerp start passes their tick: the entity is dropped for good then, as until
		 *  then later frames still apply ticks naming it */
		TArray<FDeletedEntityTick> PendingDeletions;

		/** The entities dropped as the ticks deleting them are let go of, a word at a time, kept for its capacity */
		TArray<FIndexedBitWord> DroppedWords;

		/** Set when this frame took a deletion in */
		bool bTookDeletions = false;

		/** Entities commands removed since the previous frame, emptied when this frame ends (GarbageCollectData) */
		TArray<int32> DeleteCommands;

		/** Entities whose data commands created since the previous frame, emptied when this frame ends */
		TArray<int32> CreateCommands;

		/** The payload component TypeIds of the stream's systems for this consumer type, rebuilt when the producer registers
		 *  one (see TEntityProducerProxy::GetNumSystems) */
		TArray<int32> ConsumerSystems;

		/** The producer's number of systems when ConsumerSystems was built */
		uint32 KnownSystems = 0;

		/** Per component TypeId, created on the component's first interpolation: the consumer's values of the component */
		TPublishOnceTable<TConsumerBaseState<EntityType>, MaxTickComponentTypes> ConsumerComponents;
	};

	template<typename EntityType>
	TEntityConsumerProxy<EntityType>::TEntityConsumerProxy(TEntityStateStream<EntityType>& InputStream, uint32 InConsumerTypeId)
		: StateStream(InputStream)
		, ConsumerTypeId(InConsumerTypeId)
	{
	}

	template<typename EntityType>
	StateStreamTime TEntityConsumerProxy<EntityType>::GetInterpolatedTime() const
	{
		return InterpolatedTime;
	}

	template<typename EntityType>
	uint32 TEntityConsumerProxy<EntityType>::GetConsumedTickIndex() const
	{
		return ConsumedTickIndex.load(std::memory_order_acquire);
	}

	template<typename EntityType>
	FStreamMemoryStats TEntityConsumerProxy<EntityType>::GetMemoryStats() const
	{
		FStreamMemoryStats Stats;
		Stats.EntityBytes = EntityTags.GetAllocatedSize() + ConsumerEntities.GetAllocatedSize() + PendingDeletions.GetAllocatedSize()
			+ DeleteCommands.GetAllocatedSize() + CreateCommands.GetAllocatedSize();
		Stats.OverheadBytes = sizeof(*this) + ConsumerComponents.GetAllocatedSize() + ConsumerSystems.GetAllocatedSize() + ReplayFrame.FrameTicks.GetAllocatedSize();
		ForEachComponentState([&Stats](const TConsumerBaseState<EntityType>& State)
		{
			Stats.ComponentBytes += State.GetAllocatedSize();
		});
		return Stats;
	}

	template<typename EntityType>
	uint64 TEntityConsumerProxy<EntityType>::GetComponentMemory(const uint32 ComponentTypeId) const
	{
		const TConsumerBaseState<EntityType>* ComponentStore = ConsumerComponents.Find(ComponentTypeId);
		return ComponentStore ? ComponentStore->StatSize.load(std::memory_order_relaxed) : 0;
	}

	template<typename EntityType>
	FStreamMemoryStats TEntityConsumerProxy<EntityType>::GetStatMemory() const
	{
		FStreamMemoryStats Stats;
		Stats.EntityBytes = EntityBytes.load(std::memory_order_relaxed);
		Stats.ComponentBytes = ComponentBytes.load(std::memory_order_relaxed);
		Stats.OverheadBytes = OverheadBytes.load(std::memory_order_relaxed);
		return Stats;
	}

	template<typename EntityType>
	template<EComponentTickType TickType>
	const TRefCountPtr<TProducerPublishedTick<EntityType>>& TEntityConsumerProxy<EntityType>::GetConsumerTick() const
	{
		static_assert(TickType == EComponentTickType::Published || TickType == EComponentTickType::Interpolated || TickType == EComponentTickType::Oldest,
			"The consumer owns the Published, Interpolated and Oldest ticks, the producer proxy the others");
		if constexpr (TickType == EComponentTickType::Published)
		{
			return PublishedTick;
		}
		else if constexpr (TickType == EComponentTickType::Interpolated)
		{
			return InterpolatedTick;
		}
		else
		{
			return OldestTick;
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::SetPublishedTick(const TRefCountPtr<FStateStreamTick>& Tick)
	{
		// A dropped proxy's consumer left: a tick it had queued comes too late, the proxy holds nothing now
		UE::TUniqueLock Lock(PublishLock);
		if (bIsDropped.load(std::memory_order_relaxed))
		{
			return;
		}
		TProducerPublishedTick<EntityType>* const NewTick = static_cast<TProducerPublishedTick<EntityType>*>(Tick.GetReference());
		if (!OldestTick && NewTick)
		{
			// A proxy starts from a join tick, which names every component's values and the live entities: the newest one the
			// chain holds. The proxy asked for one as it attached, so the stream's first tick is one for a proxy attached
			// before it. With none in the chain, the producer is asked again, and the proxy shows nothing until it comes.
			TProducerPublishedTick<EntityType>* JoinTick = NewTick;
			while (JoinTick && !JoinTick->TickUpdates.IsJoinTick())
			{
				JoinTick = JoinTick->PreviousTick.GetReference();
			}
			if (!JoinTick)
			{
				StateStream.ProducerProxy.RequestJoinTick();
				return;
			}
			OldestTick = JoinTick;
		}
		PublishedTick = NewTick;
	}

	template<typename EntityType>
	bool TEntityConsumerProxy<EntityType>::IsDropped() const
	{
		return bIsDropped.load(std::memory_order_acquire);
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::DropProxy()
	{
		// The producer retires the ticks the state reads once it sees the flag: let go of first
		UE::TUniqueLock Lock(PublishLock);
		ResetProxyState();
		bIsDropped.store(true, std::memory_order_release);
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::AttachProxy()
	{
		// A proxy that took no tick in yet may find its stream's first tick retired: the next close, which comes before the
		// claiming consumer's first frame takes the ticks in, is a join tick then. One a proxy taken over from an earlier
		// consumer goes on from its ticks. The earlier consumer may still run (a reservation): its atomic watermark is read
		// rather than its chain, 0 until a frame took ticks in (an extra join tick does no harm).
		UE::TUniqueLock Lock(PublishLock);
		const bool bWasDropped = bIsDropped.load(std::memory_order_relaxed);
		if (bWasDropped || ConsumedTickIndex.load(std::memory_order_relaxed) == 0)
		{
			StateStream.ProducerProxy.RequestJoinTick();
		}
		if (bWasDropped)
		{
			// From its claim on, it holds back every tick, until its join tick is applied
			ConsumedTickIndex.store(0, std::memory_order_relaxed);
			bIsDropped.store(false, std::memory_order_release);
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::ResetProxyState()
	{
		PublishedTick = nullptr;
		InterpolatedTick = nullptr;
		OldestTick = nullptr;
		InterpolatedTime = 0;
		LastTickIndex = 0;
		bIsWindowAdvanced = false;
		ClearInterpolatedComponents();
		RequestedTime = 0;
		ReplayFrame = FConsumerReplayFrame();
		TrimCounter = 0;
		bWasQuietFrame = false;
		bIsSkippedFrame = false;
		// Its memory goes too: a dropped proxy may wait long for its next consumer
		EntityTags.EmptyAllBits();
		ConsumerEntities.EmptyAllBits();
		PendingDeletions.Empty();
		DroppedWords.Empty();
		bTookDeletions = false;
		DeleteCommands.Empty();
		CreateCommands.Empty();
		ForEachComponentState([](TConsumerBaseState<EntityType>& State)
		{
			State.ResetConsumerState();
		});
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::RemoveDroppedEntities()
	{
		ForEachComponentState([this](TConsumerBaseState<EntityType>& State)
		{
			State.RemoveDroppedEntities(DroppedWords);
		});
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::ForEachComponentState(const FunctionType& Function) const
	{
		for (int32 ComponentId = 0; ComponentId < ConsumerComponents.Num(); ++ComponentId)
		{
			if (TConsumerBaseState<EntityType>* const State = ConsumerComponents.Find(ComponentId))
			{
				Function(*State);
			}
		}
	}

	template<typename EntityType>
	template<typename ComponentType>
	int32 TEntityConsumerProxy<EntityType>::NumStoredComponents() const
	{
		const uint32 ComponentId = TProducerComponentState<EntityType,ComponentType>::TypeId;
		const TConsumerBaseState<EntityType>* ComponentStore = ConsumerComponents.IsValidIndex(ComponentId) ? ConsumerComponents.Find(ComponentId) : nullptr;
		return ComponentStore ? ComponentStore->NumStoredValues() : 0;
	}

	template<typename EntityType>
	template<typename ComponentType>
	int32 TEntityConsumerProxy<EntityType>::NumDirtyComponents() const
	{
		const TConsumerComponentState<EntityType, ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		return ComponentStore ? ConsumerEntities.NumSetBitsInAnd(ComponentStore->GetDirtyBits()) : 0;
	}

	template<typename EntityType>
	template<typename ComponentType>
	int32 TEntityConsumerProxy<EntityType>::NumValidComponents() const
	{
		const TConsumerComponentState<EntityType, ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		return ComponentStore ? ConsumerEntities.NumSetBitsInAnd(ComponentStore->GetValidBits()) : 0;
	}

	template<typename EntityType>
	int32 TEntityConsumerProxy<EntityType>::NumValidEntities() const
	{
		return ConsumerEntities.NumSetBits();
	}

	template<typename EntityType>
	int32 TEntityConsumerProxy<EntityType>::NumDirtyEntities() const
	{
		return GetEntityTag(EEntityTagType::Dirty).NumSetBits();
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::BuildSourceTag(const int32 SourceTypeId, FChunkedBitArray& Out) const
	{
		// Lock-free: NumChunks is monotonic; a chunk's binding is published before any of its ids. Both mobilities of the source.
		using FEntityState = TPartitionedSparseArray<EntityType>;
		const FEntityState& EntityState = StateStream.ProducerProxy.GetStreamEntities().EntityState;
		const int32 NumChunks = EntityState.NumChunks();
		Out.PadToNum(NumChunks << FEntityState::ChunkShift);
		for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
		{
			// A chunk is one word of entity bits
			const int32 Partition = EntityState.GetChunkPartition(ChunkIndex);
			if (Partition != INDEX_NONE && GetPartitionSourceType(Partition) == SourceTypeId)
			{
				Out.OrWordSingleWriter(ChunkIndex, ~0ull);
			}
		}
	}

	template<typename EntityType>
	int32 TEntityConsumerProxy<EntityType>::GetSourceType(const int32 EntityIndex) const
	{
		// Lock-free, pure: the source is a property of the entity id - the partition of the chunk it was
		// minted from, bound before the id was published. Unbound/out-of-range reads as 0 (no source).
		const int32 Partition = StateStream.ProducerProxy.GetStreamEntities().EntityState.GetPartition(static_cast<uint32>(EntityIndex));
		return Partition != INDEX_NONE ? GetPartitionSourceType(Partition) : 0;
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryComponentData(const FunctionType& SystemFunction, const bool bDirtyData)
	{
		const TConsumerComponentState<EntityType,ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		if (!ComponentStore)
		{
			return;
		}

		// Walked read-only, so the callback may query this proxy again and parallel readers do not collide. The masks
		// already select entities holding a value, so the values are read without a check per entity.
		const FChunkedBitArray& ValidTag = ComponentStore->GetValidBits();
		const FChunkedBitArray& CreatedTag = GetFrameTag(EEntityTagType::Created);
		const FChunkedBitArray& DeletedTag = GetFrameTag(EEntityTagType::Deleted);
		const FChunkedBitArray& DirtyEntityTag = GetFrameTag(EEntityTagType::Dirty);

		// A tag with no entity is not read per page: most frames create and delete none
		const FChunkedBitArray* const CreatedBitsTag = CreatedTag.IsEmpty() ? nullptr : &CreatedTag;
		const FChunkedBitArray* const DeletedBitsTag = DeletedTag.IsEmpty() ? nullptr : &DeletedTag;
		const FChunkedBitArray* const DirtyBitsTag = DirtyEntityTag.IsEmpty() ? nullptr : &DirtyEntityTag;
		const auto QueryPage = [ComponentStore, &SystemFunction, CreatedBitsTag, DeletedBitsTag, DirtyBitsTag](const int32 WordIndex, uint64 Bits)
		{
			// Component data is hidden from the entity's deletion tick on; the deletion itself is QueryDeletedEntities'. A word of
			// entity bits is a value page.
			Bits &= DeletedBitsTag ? ~DeletedBitsTag->GetWordBits(WordIndex) : ~0ull;
			const uint64 CreatedBits = CreatedBitsTag ? CreatedBitsTag->GetWordBits(WordIndex) : 0;
			const uint64 DirtyEntityBits = DirtyBitsTag ? DirtyBitsTag->GetWordBits(WordIndex) : 0;
			// A copy of the callable the page's loop holds in registers: the caller's, reached through references, would be read
			// again after every store the callable makes, which may alias it
			const FunctionType PageFunction = SystemFunction;
			ComponentStore->QueryPageValues(WordIndex, Bits, [&PageFunction, CreatedBits, DirtyEntityBits](const int32 EntityIndex,
				const ComponentType& ComponentData)
			{
				const uint64 EntityBit = 1ULL << (EntityIndex & (ValuePageSize - 1));
				PageFunction(ComponentData, EntityIndex, (CreatedBits & EntityBit) != 0, (DirtyEntityBits & EntityBit) != 0);
			});
		};

		// The walk follows the sparsest bits' summary: the dirty ones, when only they are asked for
		if (bDirtyData)
		{
			ComponentStore->GetDirtyBits().ForEachSetWordInAnd(ConsumerEntities, &ValidTag, QueryPage);
		}
		else
		{
			ConsumerEntities.ForEachSetWordInAnd(ValidTag, nullptr, QueryPage);
		}
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryEntityBits(const FChunkedBitArray& Bits, const FunctionType& Function) const
	{
		// Lock-free: the pointer-stable sets and tags, which already encode the (LastTickIndex, InterpolatedTick] window (filled
		// during interpolation). See the StreamEntities concurrency model.
		const FChunkedBitArray& CreatedTag = GetEntityTag(EEntityTagType::Created);
		const FChunkedBitArray& DeletedTag = GetEntityTag(EEntityTagType::Deleted);
		const FChunkedBitArray& DirtyTag = GetEntityTag(EEntityTagType::Dirty);
		Bits.ForEachSetWord([&Function, &CreatedTag, &DeletedTag, &DirtyTag](const int32 WordIndex, uint64 Word)
		{
			// See QueryComponentData: the caller's callable, reached through references, would be read again after every store it makes
			const FunctionType WordFunction = Function;
			const uint64 CreatedBits = CreatedTag.GetWordBits(WordIndex);
			const uint64 DeletedBits = DeletedTag.GetWordBits(WordIndex);
			const uint64 DirtyBits = DirtyTag.GetWordBits(WordIndex);
			const int32 FirstEntity = WordIndex << ValuePageShift;
			for (; Word; Word &= Word - 1)
			{
				const int32 LocalEntityIndex = static_cast<int32>(FMath::CountTrailingZeros64(Word));
				const uint64 EntityBit = 1ull << LocalEntityIndex;
				WordFunction(FirstEntity + LocalEntityIndex, (CreatedBits & EntityBit) != 0, (DeletedBits & EntityBit) != 0, (DirtyBits & EntityBit) != 0);
			}
		});
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryValidEntities(const FunctionType& SystemFunction)
	{
		QueryEntityBits(ConsumerEntities, [this, &SystemFunction](const int32 EntityIndex, bool, bool, bool)
		{
			SystemFunction(GetEntityData(EntityIndex), EntityIndex);
		});
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryDirtyEntities(const FunctionType& SystemFunction)
	{
		QueryEntityBits(GetEntityTag(EEntityTagType::Dirty), [this, &SystemFunction](const int32 EntityIndex, bool, bool, bool)
		{
			SystemFunction(GetEntityData(EntityIndex), EntityIndex);
		});
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryCreatedEntities(const FunctionType& SystemFunction)
	{
		QueryEntityBits(GetEntityTag(EEntityTagType::Created), [this, &SystemFunction](const int32 EntityIndex, bool, bool, bool)
		{
			SystemFunction(GetEntityData(EntityIndex), EntityIndex);
		});
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryDeletedEntities(const FunctionType& SystemFunction)
	{
		QueryEntityBits(GetEntityTag(EEntityTagType::Deleted), [this, &SystemFunction](const int32 EntityIndex, bool, bool, bool)
		{
			SystemFunction(GetEntityData(EntityIndex), EntityIndex);
		});
	}

	template<typename EntityType>
	template<typename TagType, typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryTaggedEntities(const FunctionType& SystemFunction)
	{
		// The tag's bits, unioned during interpolation. Absent id = never triggered.
		if (const FChunkedBitArray* Tag = EntityTags.FindBits(Private::GetTagTypeId<EntityType, TagType>()))
		{
			QueryEntityBits(*Tag, [this, &SystemFunction](const int32 EntityIndex, bool, bool, bool)
			{
				SystemFunction(GetEntityData(EntityIndex), EntityIndex);
			});
		}
	}

	template<typename EntityType>
	bool TEntityConsumerProxy<EntityType>::HasEntityTag(const int32 TagId, const int32 EntityIndex) const
	{
		return EntityTags.IsBitSet(TagId, EntityIndex);
	}

	template<typename EntityType>
	bool TEntityConsumerProxy<EntityType>::HasEntityTag(const EEntityTagType TagType, const int32 EntityIndex) const
	{
		return EntityTags.IsBitSet(static_cast<int32>(TagType), EntityIndex);
	}

	template<typename EntityType>
	const FChunkedBitArray* TEntityConsumerProxy<EntityType>::GetEntityTagPtr(const int32 TagId) const
	{
		return EntityTags.FindBits(TagId);
	}

	template<typename EntityType>
	const EntityType& TEntityConsumerProxy<EntityType>::GetEntityData(const int32 EntityIndex) const
	{
		return StateStream.ProducerProxy.GetStreamEntities().EntityState[static_cast<uint32>(EntityIndex)];
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::ExecuteRegisteredSystems()
	{
		// The systems of this consumer type, looked up again only when the producer registered one since
		const TEntityProducerProxy<EntityType>& ProducerProxy = StateStream.ProducerProxy;
		const typename TEntityProducerProxy<EntityType>::FSystemTable& StreamSystems = ProducerProxy.GetStreamSystems();
		const uint32 NumSystems = ProducerProxy.GetNumSystems();
		if (NumSystems != KnownSystems)
		{
			KnownSystems = NumSystems;
			ConsumerSystems.Reset();
			for (int32 ComponentId = 0; ComponentId < StreamSystems.Num(); ++ComponentId)
			{
				const TSystemInterface<EntityType>* const System = StreamSystems.Find(ComponentId);
				if (System && System->ConsumerTypeId == ConsumerTypeId)
				{
					ConsumerSystems.Add(ComponentId);
				}
			}
		}
		if (ConsumerSystems.IsEmpty())
		{
			return;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(EntityType::DebugName);
		for (const int32 ComponentId : ConsumerSystems)
		{
			StreamSystems.Find(ComponentId)->ExecuteSystemFunction(*this);
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::InterpolateFrameData(StateStreamTime AbsoluteTime)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(EntityType::DebugName);
		AdvanceFrameWindow(AbsoluteTime);
		InterpolateRemainingComponents();
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::InterpolateRemainingComponents()
	{
		if (bIsSkippedFrame)
		{
			return;
		}
		const typename TEntityProducerProxy<EntityType>::FComponentTable& ProducerComponents = StateStream.ProducerProxy.GetProducerComponents();
		TArray<int32, TInlineAllocator<32>> ComponentIds;
		for (int32 ComponentId = 0; ComponentId < ProducerComponents.Num(); ++ComponentId)
		{
			if (ProducerComponents.Find(ComponentId) && !IsComponentInterpolated(ComponentId))
			{
				ComponentIds.Add(ComponentId);
			}
		}

		// The values the replays read: those of the ticks the frame applies and blends toward
		int32 NumFrameValues = 0;
		if (InterpolatedTick)
		{
			for (uint32 TickIndex = ReplayFrame.AppliedRange.Min; TickIndex <= ReplayFrame.InterpolatedIndex; ++TickIndex)
			{
				const FProducerTickUpdates& TickUpdates = ReplayFrame.GetTickUpdates(TickIndex);
				for (const int32 ComponentId : ComponentIds)
				{
					if (const FTickBaseState* ComponentValues = TickUpdates.FindComponentValues(ComponentId))
					{
						NumFrameValues += ComponentValues->NumValues;
					}
				}
			}
		}

		// Each component replays its own state: side by side on workers when they have enough values to share out
		ParallelForWork(ComponentIds.Num(), NumFrameValues, [this, &ComponentIds](const int32 Index)
		{
			ReplayComponentWindow(ComponentIds[Index]);
		});
		for (const int32 ComponentId : ComponentIds)
		{
			MarkDirtyEntities(ComponentId);
		}
	}

	template<typename EntityType>
	template<typename ComponentType>
	void TEntityConsumerProxy<EntityType>::InterpolateComponentData(StateStreamTime AbsoluteTime)
	{
		AdvanceFrameWindow(AbsoluteTime);
		InterpolateComponent(TProducerComponentState<EntityType, ComponentType>::TypeId);
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::InterpolateComponent(const int32 ComponentId)
	{
		if (ReplayComponentWindow(ComponentId))
		{
			MarkDirtyEntities(ComponentId);
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::MarkDirtyEntities(const int32 ComponentId)
	{
		// A frame with no tick to take in yet replays no component, which then has no store
		if (const TConsumerBaseState<EntityType>* ComponentStore = ConsumerComponents.Find(ComponentId))
		{
			GetFrameTag(EEntityTagType::Dirty).OrSetWordsSingleWriter(ComponentStore->GetDirtyBits());
		}
	}

	template<typename EntityType>
	bool TEntityConsumerProxy<EntityType>::ReplayComponentWindow(const int32 ComponentId)
	{
		if (!InterpolatedTick || IsComponentInterpolated(ComponentId))
		{
			return false;
		}

		const typename TEntityProducerProxy<EntityType>::FComponentTable& ProducerComponents = StateStream.ProducerProxy.GetProducerComponents();
		if (!ProducerComponents.Find(ComponentId))
		{
			return false;
		}
		InterpolatedComponentIds[ComponentId >> WordShift].fetch_or(1ull << (ComponentId & (WordBits - 1)), std::memory_order_relaxed);

		TConsumerBaseState<EntityType>* ComponentStore = ConsumerComponents.Find(ComponentId);
		if (!ComponentStore)
		{
			ComponentStore = ConsumerComponents.PublishOrGet(ComponentId, ProducerComponents.Find(ComponentId)->MakeConsumerState());
		}
		ComponentStore->ReplayConsumerFrame(ReplayFrame);
		return true;
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::TakeTickEvents(TProducerPublishedTick<EntityType>& Tick)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::TakeTickEvents);
		// The join tick the proxy starts from: its live entities are new to the consumer
		if (Tick.TickIndex == ReplayFrame.JoinTickIndex)
		{
			const FChunkedBitArray& JoinEntities = *Tick.TickUpdates.JoinEntities;
			ConsumerEntities.OrSetWordsSingleWriter(JoinEntities);
			GetFrameTag(EEntityTagType::Created).OrSetWordsSingleWriter(JoinEntities);
			GetFrameTag(EEntityTagType::Dirty).OrSetWordsSingleWriter(JoinEntities);
		}

		// The events of the tick. Created and deleted entities are dirty even with no component to interpolate, so
		// ForeachDirtyEntities sees the one-shot events.
		// Entities come in runs (a batch, a spawn): their bits are set a word at a time.
		{
			FChunkedBitArray::FBatchedBitSetter DirtyBits(GetFrameTag(EEntityTagType::Dirty));
			FChunkedBitArray::FBatchedBitSetter CreatedBits(GetFrameTag(EEntityTagType::Created));
			FChunkedBitArray::FBatchedBitSetter LiveBits(ConsumerEntities);
			Tick.TickUpdates.CreatedEntities.ForEachElement([&DirtyBits, &CreatedBits, &LiveBits](const int32 EntityIndex)
			{
				CreatedBits.SetWordBit(EntityIndex);
				DirtyBits.SetWordBit(EntityIndex);
				LiveBits.SetWordBit(EntityIndex);
			});
		}
		if (const uint32 NumDeleted = Tick.TickUpdates.DeletedEntities.Num())
		{
			FChunkedBitArray::FBatchedBitSetter DirtyBits(GetFrameTag(EEntityTagType::Dirty));
			FChunkedBitArray::FBatchedBitSetter DeletedBits(GetFrameTag(EEntityTagType::Deleted));
			PendingDeletions.Reserve(PendingDeletions.Num() + static_cast<int32>(NumDeleted));
			Tick.TickUpdates.DeletedEntities.ForEachElement([this, &DirtyBits, &DeletedBits, &Tick](const int32 EntityIndex)
			{
				DeletedBits.SetWordBit(EntityIndex);
				DirtyBits.SetWordBit(EntityIndex);
				PendingDeletions.Add(FDeletedEntityTick{EntityIndex, Tick.TickIndex});
			});
			bTookDeletions = true;
		}
		Tick.TickUpdates.TaggedEntities.ForEachElement([this](const FEntityTagEvent& TaggedEntity)
		{
			SetFrameTag(TaggedEntity.TagId, TaggedEntity.EntityIndex);
		});
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::AdvanceFrameWindow(StateStreamTime AbsoluteTime)
	{
		if (bIsWindowAdvanced)
		{
			checkf(AbsoluteTime == RequestedTime,
				TEXT("%s interpolated twice in one consumer frame at different times"), EntityType::DebugName);
			return;
		}
		bIsWindowAdvanced = true;
		RequestedTime = AbsoluteTime;
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::AdvanceFrameWindow);

		// Lock-free: reads published (immutable) ticks no older than OldestTick, which the producer keeps, and
		// writes consumer-owned state. Serialized against GarbageCollectData by the caller's frame order (interpolate -> readers -> GC), not a lock.

		// No published tick yet (e.g. a stream claimed without a reservation, before its first close) means no
		// data to interpolate, so the frame skips the stream. A newest tick older than the frame's time holds at it: the
		// stream published nothing since.

		if (TrySkipQuietFrame(AbsoluteTime))
		{
			return;
		}

		if(PublishedTick )
		{
			// Clear the last frame's entity tags: the window's ticks and the component replays set this frame's. Done
			// inside this block so a skipped interpolation (no valid tick) keeps the previous frame's set. The consumer
			// thread is the only writer of these tags, and growth is bucket-stable, so the frame-ordered lock-free
			// readers are never invalidated. Every entity a window tick names is below NumEntities, read after the
			// tick was published.
			const int32 NumEntities = StateStream.ProducerProxy.GetStreamEntities().NumEntities();
			EntityTags.ResetAllBits(NumEntities);
			ConsumerEntities.PadToNum(NumEntities);

			// The last frame's created components and blend marks end before the ticks below are taken in
			ForEachComponentState([](TConsumerBaseState<EntityType>& State)
			{
				State.StartConsumerFrame();
			});

			// The render tick: the keyframe the frame interpolates toward
			TRefCountPtr<TProducerPublishedTick<EntityType>> LastTick = FindKeyframeTick(PublishedTick.GetReference(), OldestTick.GetReference(), AbsoluteTime);

			// The window only moves forward: walking it from InterpolatedTick to an older LastTick would run off
			// the published chain. A time before the consumed window holds at the previous frame's time.
			if (InterpolatedTick && !ensureMsgf(LastTick->TickIndex >= InterpolatedTick->TickIndex,
				TEXT("%s interpolation time %f went back before the consumed tick %u"),
				EntityType::DebugName, static_cast<double>(AbsoluteTime), InterpolatedTick->TickIndex))
			{
				LastTick = InterpolatedTick;
				AbsoluteTime = InterpolatedTime;
			}

			// Take in every tick in (LastTickIndex, InterpolatedTick]; LastTickIndex is 0 on the first interpolation so
			// the chain's first tick is included only then.
			LastTickIndex = InterpolatedTick ? InterpolatedTick->TickIndex : 0;

			// The proxy's first frame starts from a join tick (see SetPublishedTick): it takes the tick's live entities in as
			// created, and every value it lists as valid
			ReplayFrame.JoinTickIndex = InterpolatedTick ? 0 : OldestTick->TickIndex;

			// The last frame's GC kept OldestTick on the tick it applied through: this frame applies the ticks after it,
			// or every tick from the chain start on the first frame
			ReplayFrame.AppliedRange.Min = InterpolatedTick ? OldestTick->TickIndex + 1 : OldestTick->TickIndex;
			TProducerPublishedTick<EntityType>* WindowTick = InterpolatedTick ? InterpolatedTick.GetReference() : OldestTick.GetReference();
			if (!InterpolatedTick)
			{
				TakeTickEvents(*WindowTick);
			}
			while (WindowTick != LastTick.GetReference())
			{
				check(WindowTick->NextTick);
				WindowTick = WindowTick->NextTick;
				TakeTickEvents(*WindowTick);
			}
			InterpolatedTick = LastTick;

			// The ticks the frame's replays read, from the first one it applies to the interpolated one: the chain from
			// OldestTick on, listed again as the window moved. No NextTick is read past the interpolated tick, whose own the
			// producer may be linking.
			ReplayFrame.FrameTicks.Reset();
			for (TProducerPublishedTick<EntityType>* FrameTick = OldestTick.GetReference(); ; FrameTick = FrameTick->NextTick)
			{
				if (FrameTick->TickIndex >= ReplayFrame.AppliedRange.Min)
				{
					ReplayFrame.FrameTicks.Add(&FrameTick->TickUpdates);
				}
				if (FrameTick == InterpolatedTick.GetReference())
				{
					break;
				}
			}

			// The ticks up to the lerp start show as written, the ones after it blend toward the interpolated tick's time.
			// Landing on that time, or with nothing older to lerp from, everything shows as written.
			const TProducerPublishedTick<EntityType>* LerpStartTick = FindLerpStartTick(InterpolatedTick.GetReference(), OldestTick.GetReference());
			const bool bLandsOnInterpolatedTick = InterpolatedTick->TickTime <= AbsoluteTime || !LerpStartTick;
			ReplayFrame.AppliedRange.Max = bLandsOnInterpolatedTick ? InterpolatedTick->TickIndex : LerpStartTick->TickIndex;
			ReplayFrame.InterpolatedIndex = InterpolatedTick->TickIndex;
			ReplayFrame.NumEntities = NumEntities;
			double BlendFactor = 1.0;
			if (!bLandsOnInterpolatedTick)
			{
				// The blend starts when the stream began to change toward the interpolated tick: later than the lerp start
				// tick's time when the stream published nothing for a while (see FStateStreamTick::StartTime)
				const double BlendStart = double(InterpolatedTick->StartTime);
				BlendFactor = (double(AbsoluteTime) - BlendStart) / (double(InterpolatedTick->TickTime) - BlendStart);
			}
			ReplayFrame.InterpolateContext.Factor = BlendFactor;

			// A deleted entity's final visit shows its value at the lerp start, and the frames after show it no component
			ReplayFrame.DeletedEntities = bTookDeletions ? &GetFrameTag(EEntityTagType::Deleted) : nullptr;
			ReplayFrame.LiveEntities = PendingDeletions.IsEmpty() ? nullptr : &ConsumerEntities;
			TrimCounter = TrimCounter + 1 < IdleTrimCycles ? TrimCounter + 1 : 0;
			// A frame taking no tick in (its window did not move) trims too: the frames after it may be skipped
			ReplayFrame.bTrimSlack = TrimCounter == 0 || (LastTickIndex == InterpolatedTick->TickIndex && bLandsOnInterpolatedTick);
			ReplayFrame.JoinedEntities = ReplayFrame.JoinTickIndex ? OldestTick->TickUpdates.JoinEntities.Get() : nullptr;

			if (CanDebugStateStream() && CanDebugType<EntityType>())
			{
				UE_LOGF(LogStateStream, Log, "[RT][%ls][Tick=%d][Last=%d]-Interpolating state stream | Time=[%f->%f] | Published=%d",
					 EntityType::DebugName, InterpolatedTick->TickIndex, LastTickIndex,
						static_cast<double>(InterpolatedTime), static_cast<double>(AbsoluteTime), PublishedTick->TickIndex);
			}
			// A time past the interpolated tick's (the max time asks for the newest) lands on it: GC then keeps no lerp start,
			// so the next frame does not apply the tick again
			InterpolatedTime = FMath::Min(AbsoluteTime, InterpolatedTick->TickTime);
		}

		{
			const uint32 InterpolatedTickIndex = InterpolatedTick ? InterpolatedTick->TickIndex : 1;

			// A create command is sent before the tick creating its entity is consumed (the producer writes the entity and sends the command
			// before it seals): an entity this window holds must have been created in it. One it does not hold yet is created in a later
			// window, unchecked. Delete commands have no such check: a command may remove its entity several frames ahead of its deletion.
			for (int32& EntityIndex : CreateCommands)
			{
				if (ConsumerEntities.IsSet(EntityIndex))
				{
					if (CanDebugStateStream() && (CanDebugEntity<EntityType>(EntityIndex) || !HasEntityTag(EEntityTagType::Created, EntityIndex)))
					{
						UE_LOGF(LogStateStream, Log, "[RT][%ls][Entity=%d][Tick=%d][Last=%d][Stream=%p]-Created entity resource | Validation=%d",
							 EntityType::DebugName, EntityIndex, InterpolatedTickIndex, LastTickIndex, &StateStream, HasEntityTag(EEntityTagType::Created, EntityIndex));
					}
					check(HasEntityTag(EEntityTagType::Created, EntityIndex));
				}
			}
		}
	}

	template<typename EntityType>
	bool TEntityConsumerProxy<EntityType>::TrySkipQuietFrame(const StateStreamTime AbsoluteTime)
	{
		bIsSkippedFrame = false;
		if (!bWasQuietFrame || !PublishedTick || !InterpolatedTick || !CreateCommands.IsEmpty() || !DeleteCommands.IsEmpty())
		{
			return false;
		}

		// The frame's tick, found as a full advance finds it: the one the last frame landed on, when the stream published
		// nothing since (a stream with nothing new publishes no tick)
		const TProducerPublishedTick<EntityType>* const LastTick = FindKeyframeTick(PublishedTick.GetReference(), OldestTick.GetReference(), AbsoluteTime);
		if (LastTick != InterpolatedTick.GetReference() || LastTick->TickTime > AbsoluteTime)
		{
			return false;
		}

		// The window stays on the tick. The frame applies and blends nothing: its replay names no tick, and every component
		// counts as interpolated, so none replays.
		LastTickIndex = LastTick->TickIndex;
		InterpolatedTime = LastTick->TickTime;
		ReplayFrame.FrameTicks.Reset();
		ReplayFrame.AppliedRange.Min = LastTick->TickIndex + 1;
		ReplayFrame.AppliedRange.Max = LastTick->TickIndex;
		ReplayFrame.InterpolatedIndex = LastTick->TickIndex;
		ReplayFrame.InterpolateContext.Factor = 1.0;
		ReplayFrame.DeletedEntities = nullptr;
		ReplayFrame.LiveEntities = nullptr;
		ReplayFrame.bTrimSlack = false;
		for (std::atomic<uint64>& IdWord : InterpolatedComponentIds)
		{
			IdWord.store(~0ull, std::memory_order_relaxed);
		}
		bIsSkippedFrame = true;
		return true;
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::SetFrameTag(const int32 TagId, const int32 EntityIndex)
	{
		// The consumer thread is the only one to grow the tags
		EntityTags.CoverBit(TagId, EntityIndex).SetWordBitSingleWriter(EntityIndex);
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::GarbageCollectData()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::GarbageCollectData);

		// The frame's readers visited the commands sent before it (ForeachCreatedCommands, ForeachDeletedCommands): the next frame gets the
		// ones sent after. Also when the window did not advance, so no command is visited twice.
		// A frame took no tick in when its window did not move: LastTickIndex is the interpolated tick's own then.
		const bool bIsQuietFrame = InterpolatedTick && LastTickIndex == InterpolatedTick->TickIndex && InterpolatedTick->TickTime == InterpolatedTime
			&& CreateCommands.IsEmpty() && DeleteCommands.IsEmpty() && !bTookDeletions && PendingDeletions.IsEmpty();
		CreateCommands.Reset();
		DeleteCommands.Reset();

		// Only drops the consumer's own hold on the retired ticks: the ticks, entities and producer values are freed by
		// the producer (ReclaimRetiredTicks) once ConsumedTickIndex passes them.
		// Runs after every reader of the frame has observed the window, which the caller orders (interpolate -> readers -> GC).
		if (bIsWindowAdvanced)
		{
			bWasQuietFrame = bIsQuietFrame;
		}
		if (bIsWindowAdvanced && !bIsSkippedFrame)
		{
			// Every component applies the frame's ticks, also those the frame did not read: the frame after goes on from them
			InterpolateRemainingComponents();

			// A join tick is taken in by the first frame only
			ReplayFrame.JoinTickIndex = 0;
			ReplayFrame.JoinedEntities = nullptr;

			// Entities deleted in this frame's window had their final visit: from the next frame on they are not live and
			// have no component
			if (bTookDeletions)
			{
				// A word of entities at a time: deletions come in runs
				const FChunkedBitArray& DeletedTag = GetFrameTag(EEntityTagType::Deleted);
				ForEachComponentState([&DeletedTag](TConsumerBaseState<EntityType>& State)
				{
					DeletedTag.ForEachSetWord([&State](const int32 WordIndex, const uint64 DeletedBits)
					{
						State.HideDeletedEntities(WordIndex, DeletedBits);
					});
				});
				DeletedTag.ForEachSetWord([this](const int32 WordIndex, const uint64 DeletedBits)
				{
					ConsumerEntities.ClearWordBitsSingleWriter(WordIndex, DeletedBits);
				});
			}
			bTookDeletions = false;
		}
		bIsWindowAdvanced = false;
		bIsSkippedFrame = false;
		ClearInterpolatedComponents();

		if (OldestTick)
		{
			// Keep the lerp start only while the next frame may lerp from it: not after landing exactly on the
			// interpolated tick, and never past OldestTick, whose PrevTick the producer unlinks.
			TRefCountPtr<TProducerPublishedTick<EntityType>> LastTick = InterpolatedTick;
			if (InterpolatedTick && InterpolatedTick->TickTime != InterpolatedTime)
			{
				if (TProducerPublishedTick<EntityType>* LerpStartTick = FindLerpStartTick(InterpolatedTick.GetReference(), OldestTick.GetReference()))
				{
					LastTick = LerpStartTick;
				}
			}
			if (LastTick)
			{
				// The entities deleted on the ticks let go of are dropped, a word of them at a time. Their values stay in the
				// stores' pages until they are written again or pruned: no Valid bit shows them.
				int32 NumKeptDeletions = 0;
				DroppedWords.Reset();
				for (const FDeletedEntityTick& Deletion : PendingDeletions)
				{
					if (Deletion.TickIndex > LastTick->TickIndex)
					{
						PendingDeletions[NumKeptDeletions++] = Deletion;
						continue;
					}
					const int32 WordIndex = Deletion.EntityIndex >> ValuePageShift;
					if (DroppedWords.IsEmpty() || DroppedWords.Last().WordIndex != WordIndex)
					{
						DroppedWords.Add(FIndexedBitWord{WordIndex, 0});
					}
					DroppedWords.Last().WordBits |= 1ull << (Deletion.EntityIndex & (ValuePageSize - 1));
				}
				if (!DroppedWords.IsEmpty())
				{
					RemoveDroppedEntities();
				}
				PendingDeletions.SetNum(NumKeptDeletions, EAllowShrinking::No);

				OldestTick = LastTick;
				ConsumedTickIndex.store(OldestTick->TickIndex, std::memory_order_release);
			}
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::RefreshDebugData()
	{
		// For the stat, which the game thread draws: it never reads the consumer's state itself
		if (IStateStreamDebugRenderer::GetDebugTimings().IsActive())
		{
			const FStreamMemoryStats Stats = GetMemoryStats();
			EntityBytes.store(Stats.EntityBytes, std::memory_order_relaxed);
			ComponentBytes.store(Stats.ComponentBytes, std::memory_order_relaxed);
			OverheadBytes.store(Stats.OverheadBytes, std::memory_order_relaxed);
			ForEachComponentState([](const TConsumerBaseState<EntityType>& State)
			{
				State.StatSize.store(State.GetAllocatedSize(), std::memory_order_relaxed);
			});
		}
	}

	template<typename EntityType>
	template <typename ComponentType>
	const TConsumerComponentState<EntityType,ComponentType>* TEntityConsumerProxy<EntityType>::GetComponentStore() const
	{
		const uint32 ComponentIndex = TProducerComponentState<EntityType,ComponentType>::TypeId;
		if (ConsumerComponents.IsValidIndex(ComponentIndex))
		{
			if (const TConsumerBaseState<EntityType>* ComponentStore = ConsumerComponents.Find(ComponentIndex))
			{
				return static_cast<const TConsumerComponentState<EntityType,ComponentType>*>(ComponentStore);
			}
		}
		return nullptr;
	}

	template<typename EntityType>
	template<typename ComponentType>
	const ComponentType& TEntityConsumerProxy<EntityType>::GetComponentData(const int32 EntityIndex) const
	{
		// Lock-free - safe by FRAME ORDERING: every production caller (ExtractComponentData via the light /
		// primitive scene extensions) runs inline in FScene::UpdateAllPrimitiveSceneInfos strictly AFTER
		// InterpolateStateStreamData, so it can never overlap the replay rewriting the store's pages and masks
		// (which only runs inside InterpolateFrameData). Do NOT call this from parallel tasks or
		// from anything that can execute during interpolation without reintroducing synchronization.
		// The returned reference points into a block the store's start pages name, which the producer keeps, or this frame's blends.
		if (const ComponentType* ComponentData = FindComponentData<ComponentType>(EntityIndex))
		{
			return *ComponentData;
		}
		static ComponentType EmptyComponent;
		return EmptyComponent;
	}

	template<typename EntityType>
	template<typename ComponentType>
	const ComponentType* TEntityConsumerProxy<EntityType>::FindComponentData(const int32 EntityIndex) const
	{
		// Same frame-ordering contract as GetComponentData
		const TConsumerComponentState<EntityType,ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		if (ComponentStore && ConsumerEntities.IsSet(EntityIndex) && ComponentStore->GetValidBits().IsSet(EntityIndex))
		{
			return &ComponentStore->GetShownValue(EntityIndex);
		}
		return nullptr;
	}

	template<typename EntityType>
	template<typename ComponentType>
	uint32 TEntityConsumerProxy<EntityType>::SnapComponentData(const int32 EntityIndex, uint32 SnapTickIndex)
	{
		// The page lookups below only bound the index from above
		check(EntityIndex >= 0);
		SnapTickIndex = SnapTickIndex ? SnapTickIndex : ReplayFrame.InterpolatedIndex;

		// The lerp start reached the tick, or the frame lands on it: it shows as written
		if (ReplayFrame.AppliedRange.Max >= SnapTickIndex)
		{
			return 0;
		}

		// A deleted entity's final visit shows its value at the lerp start, not a blend
		const bool bFinalVisit = ReplayFrame.DeletedEntities && ReplayFrame.DeletedEntities->IsSet(EntityIndex);
		if (const TConsumerComponentState<EntityType, ComponentType>* ComponentStore = GetComponentStore<ComponentType>(); ComponentStore && !bFinalVisit)
		{
			// The proxy owns its stores: only the const lookup exists
			const_cast<TConsumerComponentState<EntityType, ComponentType>*>(ComponentStore)->SnapBlendValue(EntityIndex);
		}
		return SnapTickIndex;
	}

	template<typename EntityType>
	template<typename TagType, typename FunctionType>
	void TEntityConsumerProxy<EntityType>::QueryBlendTaggedEntities(const FunctionType& Function) const
	{
		// The retained ticks after the lerp start up to the interpolated one, which the frame's replay read: none when it lands on its tick
		const int32 TagId = Private::GetTagTypeId<EntityType, TagType>();
		for (uint32 TickIndex = ReplayFrame.AppliedRange.Max + 1; TickIndex <= ReplayFrame.InterpolatedIndex; ++TickIndex)
		{
			ReplayFrame.GetTickUpdates(TickIndex).TaggedEntities.ForEachElement([TagId, &Function](const FEntityTagEvent& TagEvent)
			{
				if (TagEvent.TagId == TagId)
				{
					Function(TagEvent.EntityIndex);
				}
			});
		}
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::EnqueueDeleteCommand(const int32 EntityIndex)
	{
		// Lock-free: only the consumer thread touches DeleteCommands. The next frame's readers visit it.
		DeleteCommands.Add(EntityIndex);
	}

	template<typename EntityType>
	void TEntityConsumerProxy<EntityType>::EnqueueCreateCommand(const int32 EntityIndex)
	{
		// Lock-free: only the consumer thread touches CreateCommands. Not validated here: the frame window only checks commands for
		// entities it holds (ConsumerEntities) and skips the rest.
		CreateCommands.Add(EntityIndex);
	}

	template<typename EntityType>
	template<typename ComponentType>
	bool TEntityConsumerProxy<EntityType>::HasValidComponent(const int32 EntityIndex) const
	{
		const TConsumerComponentState<EntityType, ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		return ComponentStore && ConsumerEntities.IsSet(EntityIndex) && ComponentStore->GetValidBits().IsSet(EntityIndex);
	}

	template<typename EntityType>
	template<typename ComponentType>
	bool TEntityConsumerProxy<EntityType>::HasDirtyComponent(const int32 EntityIndex) const
	{
		const TConsumerComponentState<EntityType, ComponentType>* ComponentStore = GetComponentStore<ComponentType>();
		return ComponentStore && ConsumerEntities.IsSet(EntityIndex) && ComponentStore->GetDirtyBits().IsSet(EntityIndex);
	}
}
