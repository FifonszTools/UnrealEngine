// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header
// directly. TEntityProducerProxy: the game-thread entry points (ticks, entities, component writes).

#include "Entity/EntityComponentUtils.h"
#include "Entity/EntityStreamHandle.h"
#include "Entity/EntityDataStore.h"
#include "Entity/EntityStreamStats.h"
#include "Entity/ProducerComponentState.h"
#include "HAL/PlatformTLS.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Pow2ChunkedArray.h"
#include "Containers/PublishOncePtr.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "StateStreamDebugRenderer.h"
#include "Templates/Tuple.h"
#include <atomic>
#include <type_traits>

namespace UE::StateStream::Private
{
	/** Producer side of an entity stream: records entity and component writes into the open tick. */
	template<typename EntityType>
	struct TEntityProducerProxy final : public IProducerProxy
	{
		/** Per component type id, its store; and per payload component type id, its system */
		using FComponentTable = TPublishOnceTable<TProducerBaseState<EntityType>, MaxTickComponentTypes>;
		using FSystemTable = TPublishOnceTable<TSystemInterface<EntityType>, MaxTickComponentTypes>;

		/** Sizes the tables of component types, so a component's store is found by its type id */
		explicit TEntityProducerProxy(TEntityStateStream<EntityType>& InputStream);

		/** Releases the tick chain one tick at a time: letting PrevTick cascade would recurse once per retained tick */
		~TEntityProducerProxy();

		/** Owned by the stream and handed out by reference: a copy would split the producer state */
		TEntityProducerProxy(const TEntityProducerProxy&) = delete;
		TEntityProducerProxy& operator=(const TEntityProducerProxy&) = delete;

		/** Asserts the caller may write this stream. The lane's thread validator decides when its producer type
		 *  declares one (see GetProducerTypeId), otherwise only the thread that opened the current tick may. */
		void CheckProducerThread() const;

		/** Asserts a tick is open: every write records into the current tick */
		void CheckInTick() const;

		/** Add entity data to the state stream and return a handle. SourceTypeId and Mobility pick the immutable id
		 *  partition (source 0 = none), the source read back via TEntityConsumerProxy::GetSourceType / Filter::Source. */
		TStateStreamHandle<EntityType> AddEntityData(EntityType&& EntityData, const int32 SourceTypeId = 0, const EEntityMobility Mobility = EEntityMobility::Static);

		/** AddEntityData for a creation in a transaction: the index is taken and the data stored now, but no tick lists the entity as
		 *  created, and no joining consumer takes it in, until PublishEntityData. Producer thread. */
		TStateStreamHandle<EntityType> ReserveEntityData(EntityType&& EntityData, const int32 SourceTypeId, const EEntityMobility Mobility);

		/** Lists a reserved entity as created in the open tick, at the transaction's commit: after every seal the transaction queued
		 *  before its creation, and before the writes it made after it, as outside a transaction. Producer thread. */
		void PublishEntityData(const uint32 EntityIndex);

		/** The batch functions of TEntityStateStream build on the three below */

		/** Add NumEntities entities: MakeEntityData(int32 BatchIndex) returns the data of each, and StoreEntityIndex(int32
		 *  BatchIndex, uint32 EntityIndex) receives its index. SourceTypeId and Mobility as for AddEntityData. */
		template<typename MakeFunctionType, typename StoreFunctionType>
		void AddEntityBatch(const int32 NumEntities, const MakeFunctionType& MakeEntityData, const StoreFunctionType& StoreEntityIndex,
			const int32 SourceTypeId, const EEntityMobility Mobility);

		/** Write one component of NumWrites entities: GetEntityIndex(int32 WriteIndex) names the entity of each, INDEX_NONE
		 *  skipping it, and WriteFunction(int32 WriteIndex, ComponentType& Value) writes it. The value starts from the
		 *  previous one when bInitFromPrevious. GetEntityIndex is called once per write, in order, ahead of the write. */
		template<typename ComponentType, bool bInitFromPrevious, typename EntityIndexFunctionType, typename WriteFunctionType>
		void WriteComponentBatch(const int32 NumWrites, const EntityIndexFunctionType& GetEntityIndex, const WriteFunctionType& WriteFunction);

		/** Remove NumRemovals entities: GetEntityIndex(int32 RemovalIndex) names each, INDEX_NONE skipping it */
		template<typename EntityIndexFunctionType>
		void RemoveEntityBatch(const int32 NumRemovals, const EntityIndexFunctionType& GetEntityIndex);

		/** Sugar: add entity data sourced from a source type (any empty struct; see GetSourceTypeId) */
		template<typename SourceType>
		TStateStreamHandle<EntityType> AddEntityData(EntityType&& EntityData, const EEntityMobility Mobility = EEntityMobility::Static);

		/** Remove entity data from the state stream given a persistent id */
		void RemoveEntityData(const TStateStreamHandle<EntityType>& EntityHandle);

		/** Remove entity data given its index: the leak-backstop path (OnRemoveHandle), where the
		 *  handle object is mid-destruction and only its id survives */
		void RemoveEntityData(const uint32 EntityIndex);

		/** Trigger a one-shot tag (any empty struct) on the entity for the current tick. The consumer sees it
		 *  exactly once, via QueryTaggedEntities / ForeachTaggedEntities / Filter::Tagged. */
		template<typename TagType>
		void TriggerTagData(const TStateStreamHandle<EntityType>& EntityHandle);

		/** Get the number of stored entities */
		int32 NumStoredEntities() const;

		/** The number of entities holding a value of the component, deleted ones included until their deletion tick
		 *  retires. Producer thread. */
		template<typename ComponentType>
		int32 NumStoredComponents() const;

		/** Get the number of component types */
		int32 NumComponentTypes() const;

		/** Start building the current tick, on whichever thread the lane's producer runs */
		virtual void OpenCurrentTick() override;

		/** End building the current tick and return it, now the newest one, for publication. Null for a quiet tick, which is
		 *  not published (see QuietTick), but the stream's first one and one closed at a time before the newest tick's. */
		virtual TRefCountPtr<FStateStreamTick> CloseCurrentTick(StateStreamTime AbsoluteTime) override;

		/** Whether a seal at Time has a tick of the stream to publish, values every consumer moved past to let go of, or a debug
		 *  snapshot to build, or the stream holds many ticks (see HoldsManyTicks). The ticks its consumers let go of do not count
		 *  on their own: they retire the next time the stream is sealed, the first seal of the next time at the latest. */
		virtual bool HasSealWork(StateStreamTime Time) const override;

		/** Retire every tick below the oldest one a consumer proxy retains (see RetireTicksBefore). Under the lane's consumer
		 *  lock (see IProducerProxy::ReclaimRetiredTicks). */
		virtual void ReclaimRetiredTicks() override;

		/** Whether the closed ticks not reclaimed yet reached RetainedTicksWarning */
		virtual bool HoldsManyTicks() const override;

		/** Retire every tick but the newest, no consumer proxy holding any (see IProducerProxy::RetireUnconsumedTicks) */
		virtual void RetireUnconsumedTicks() override;

		/** A consumer proxy must start from a join tick, its stream's first tick retired: the next close names every
		 *  component's values (see FProducerTickUpdates::JoinEntities). Any thread. */
		void RequestJoinTick()
		{
			bJoinRequested.store(true, std::memory_order_release);
		}

		/** Draws the stream's stat statestream rows from the snapshot the producer built at its last tick close, and
		 *  asks for the next one. Any thread: it never touches the tick chain. */
		virtual void RenderDebugData(IStateStreamDebugRenderer& Renderer) override;

		/** Rebuilds the snapshot RenderDebugData draws if a draw asked for one since the last rebuild. Producer thread, after
		 *  the tick closes. */
		virtual void RefreshDebugData() override;

		/** Best-effort release of the leaked entity so it does not ghost. Only legal while a tick is open:
		  * the only closed-tick window is teardown, where the stream dies anyway */
		virtual void OnRemoveHandle(uint32 HandleId) override;

		/** True between OpenCurrentTick and CloseCurrentTick: entity add/remove and component writes record
		 *  into the current tick, so they are only legal while one is open */
		bool IsInTick() const;

		/** Get a producer-owned tick: the open one (Current) or the newest closed one (Newest) */
		template<EComponentTickType TickType>
		const TRefCountPtr<TProducerPublishedTick<EntityType>>& GetProducerTick() const;

		/** Per-component stores, indexed by component TypeId. The consumer reads them lock-free. */
		const FComponentTable& GetProducerComponents() const;

		/** Entities of the stream. Only the producer adds and frees them; the consumer reads them lock-free. */
		const TEntityDataStore<EntityType>& GetStreamEntities() const;

		/** Systems the consumers run after interpolation, each only on its own consumer type's proxy. Indexed by
		 *  payload component TypeId. */
		const FSystemTable& GetStreamSystems() const;

		/** Number of systems registered, counted after each is published: a consumer rescans GetStreamSystems when it
		 *  changes. Any thread. */
		uint32 GetNumSystems() const;

		/** Get the number of retained ticks */
		virtual uint32 NumProducerTicks() const override;

		/** Adds the last close's counts: what the newest tick's components' closes did, its entities, and whether it wrote
		 *  nothing; or a stream skipped, when that close published no tick */
		virtual void AccumulateCloseCounts(FTickCloseCounts& InOutCounts) const override;

		/** Bytes the producer holds: its entities, its components and its overhead. A component's bytes are the blocks of its
		 *  newest values, its state's lists, bits and free blocks, and what the ticks hold of it (their lists, and the blocks
		 *  they wrote that newer writes replaced); per component type id in OutComponentBytes when given (MaxTickComponentTypes
		 *  of them). Producer thread: walks the tick chain. */
		FStreamMemoryStats GetMemoryStats(TArrayView<uint64> OutComponentBytes = TArrayView<uint64>()) const;


		/** Register the system the proxies of ConsumerTypeId run for a payload component. The first registration
		 *  per payload type wins, so every call site with the same PayloadName must pass an equivalent function. */
		template<typename ComponentType, typename FunctionType>
		void AddSystemFunction(uint32 ConsumerTypeId, FunctionType&& SystemFunction);

		/** Check if the entity component data has its mask valid */
		bool IsEntityValid(const TStateStreamHandle<EntityType>& EntityHandle) const;

		/** True once the tick that created the entity closed: the creation is published, and a write made from then on reaches the
		 *  consumers in a later tick than it. Producer thread, or inside a write scope. */
		bool IsEntitySealed(const TStateStreamHandle<EntityType>& EntityHandle) const;

		/** True when the entity has the component in the open tick */
		template<typename ComponentType>
		bool IsComponentValid(const TStateStreamHandle<EntityType>& EntityHandle) const;

		/** True when the entity has the component in the open tick, and the tick wrote it, on whichever thread */
		template<typename ComponentType>
		bool IsComponentDirty(const TStateStreamHandle<EntityType>& EntityHandle) const;

		/** Set the component data */
		template<typename ComponentType>
		void SetComponentData(const TStateStreamHandle<EntityType>& EntityHandle, ComponentType&& ComponentData);

		/** Modify the component data store in state stream. The reference stays valid until the tick closes. */
		template<typename ComponentType>
		ComponentType& ModifyComponentData(const TStateStreamHandle<EntityType>& EntityHandle);

		/** Full-overwrite variant: a new value of the tick is default-constructed rather than copied from the previous
		 *  one. CONTRACT: assign every member it reads back. */
		template<typename ComponentType>
		ComponentType& OverwriteComponentData(const TStateStreamHandle<EntityType>& EntityHandle);

		/** Read-only view of the component on the open tick, else on the newest closed one. Null when the
		 *  component is not valid there. */
		template<typename ComponentType>
		const ComponentType* ReadComponentData(const TStateStreamHandle<EntityType>& EntityHandle) const;

		/** Modify the components given a type */
		template <typename ComponentType>
		TProducerComponentState<EntityType,ComponentType>* ModifyComponentArray();

		/** Get the components given a type */
		template <typename ComponentType>
		const TProducerComponentState<EntityType,ComponentType>* GetComponentArray() const;
	private :

		/** The entity's value of a component on a producer tick: the open one (Current), with its writes, or the newest
		 *  closed one (Newest). Null without one. */
		template<typename ComponentType>
		const ComponentType* FindComponentValue(const EComponentTickType TickType, const int32 EntityIndex) const;

		/** The open tick takes what its writers wrote of each component. Producer thread, once the tick's writers are done.
		 *  bIsJoinTick: the tick names every component's values (see RequestJoinTick). */
		void CloseComponentValues(const bool bIsJoinTick);

		/** The entities live as of the closing tick, its deletions not taken in yet: the valid ones but those an earlier
		 *  retained tick deleted */
		void FindJoinEntities(FChunkedBitArray& OutEntities) const;

		/** Retire the ticks below ConsumedTickIndex, the newest aside: each one lets go of its components' values, and its
		 *  deleted entities are freed */
		void RetireTicksBefore(uint32 ConsumedTickIndex);

		/** Let go of everything Tick holds, every consumer having applied it: its components' values, its lists, and the
		 *  entities it deleted, which are freed. The tick may stay, holding nothing, as a quiet one. */
		void ReleaseTickUpdates(TProducerPublishedTick<EntityType>& Tick);

		/** Whether the open tick has something to publish: a value written, or an entity created, deleted or tagged */
		bool HasOpenUpdates() const;

		/** Function(uint32 ComponentTypeId, TProducerBaseState& State) for each component type the stream holds, in type id order */
		template<typename FunctionType>
		void ForEachComponentState(const FunctionType& Function) const;

		/** Whether a component type is raised in ClosingTypes */
		bool HasClosingTypes() const;

		/** Function(TProducerBaseState& State) for each component type raised in ClosingTypes, in type id order: their bits
		 *  are taken. Producer thread. */
		template<typename FunctionType>
		void TakeClosingTypes(const FunctionType& Function);

		/** State stream the proxy is linked to */
		TEntityStateStream<EntityType>& StateStream;

		/** Words of ClosingTypes, a mask holding a bit per component type id */
		static constexpr int32 NumTypeWords = MaxTickComponentTypes / WordBits;
		static_assert(NumTypeWords * WordBits == MaxTickComponentTypes, "A mask of component types is whole words");

		/** The component types the open tick's close has pages to visit of: raised by a type's first claim of a page in the
		 *  tick, on the claiming thread, and by a retired deletion that leaves values to take out of their pages. The close
		 *  takes them and visits those components only, so a tick that wrote nothing visits none. Declared ahead of the
		 *  components, which raise them. */
		std::atomic<uint64> ClosingTypes[NumTypeWords] = {};

		/** Per-component stores, indexed by component TypeId: written and retired here */
		FComponentTable ProducerComponents;

		/** List of scene entities within that stream: added here, freed once their deletion tick retires */
		TEntityDataStore<EntityType> StreamEntities;

		/** System functions registered here and executed by the consumer, indexed by payload component TypeId */
		FSystemTable StreamSystems;

		/** Tick being built between OpenCurrentTick and CloseCurrentTick, null otherwise */
		TRefCountPtr<TProducerPublishedTick<EntityType>> CurrentTick;

		/** Mirrors CurrentTick for OnRemoveHandle. A handle may only die off the producer thread at teardown, while no
		 *  tick is open, and this lets that case skip the release without reading CurrentTick. */
		std::atomic<bool> bIsTickOpen = false;

		/** The tick a close did not publish, held until the next open goes on with it: a quiet one (no value written, no
		 *  entity created, deleted or tagged), which shows a consumer nothing new. Several seals of a frame share its time,
		 *  most streams write in one of them at most, and many in few frames. Null otherwise. */
		TRefCountPtr<TProducerPublishedTick<EntityType>> QuietTick;

		/** Last closed tick */
		TRefCountPtr<TProducerPublishedTick<EntityType>> NewestTick;

		/** Oldest tick not retired yet, where ReclaimRetiredTicks resumes */
		TRefCountPtr<TProducerPublishedTick<EntityType>> OldestTick;

		/** Closed ticks not reclaimed yet. Atomic because the debug overlay reads it from any thread. */
		std::atomic<int32> NumTicks = 0;

		/** Set by a consumer proxy that must start from a join tick (see RequestJoinTick), taken by the next close */
		std::atomic<bool> bJoinRequested = false;

		/** Entities the closed ticks not reclaimed yet deleted: none, and a close checks no first value against a deletion.
		 *  Producer thread. */
		int32 NumRetainedDeletions = 0;

		/** Entities ReserveEntityData stored that PublishEntityData has not listed yet: valid in the store, created by no tick (their
		 *  creation tick is 0, which no tick is). FindJoinEntities looks for them only while some are. */
		std::atomic<int32> ReservedCount = 0;

		/** Tick counter used to increment tick indices */
		uint32 TickCounter = 1;

		/** Function(const TProducerPublishedTick&) for every tick the producer holds: the open one and the chain. Producer
		 *  thread. */
		template<typename FunctionType>
		void ForEachHeldTick(const FunctionType& Function) const;

		/** The snapshot RenderDebugData draws, which RefreshDebugData builds */
		FEntityStreamStats DebugStats;

		/** See GetNumSystems */
		std::atomic<uint32> NumSystems = 0;

#if DO_CHECK
		/** Thread that opened the current tick, checked when the lane declares no thread validator */
		std::atomic<uint32> ProducerThreadId = 0;
#endif
	};

	template<typename EntityType>
	TEntityProducerProxy<EntityType>::TEntityProducerProxy(TEntityStateStream<EntityType>& InputStream)
		: StateStream(InputStream)
	{
	}

	template<typename EntityType>
	TEntityProducerProxy<EntityType>::~TEntityProducerProxy()
	{
		CurrentTick = nullptr;
		OldestTick = nullptr;

		// The ticks let go of the values they replaced here, before the states destroying their newest values go: a consumer
		// may hold a tick longer
		for (TProducerPublishedTick<EntityType>* HeldTick = NewestTick.GetReference(); HeldTick; HeldTick = HeldTick->PreviousTick.GetReference())
		{
			HeldTick->TickUpdates.TickComponents.Empty();
		}
		TRefCountPtr<TProducerPublishedTick<EntityType>> Tick = MoveTemp(NewestTick);
		while (Tick && Tick->GetRefCount() == 1)
		{
			TRefCountPtr<TProducerPublishedTick<EntityType>> PrevTick = MoveTemp(Tick->PreviousTick);
			Tick = MoveTemp(PrevTick);
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::CheckProducerThread() const
	{
#if DO_CHECK
		if (IsInStreamWriteScope(StateStream))
		{
			return;
		}
		if (const FThreadValidator Validator = StateStream.ProducerThreadValidator)
		{
			checkf(Validator(), TEXT("%s written from thread %u, which its lane does not allow to produce."),
				EntityType::DebugName, FPlatformTLS::GetCurrentThreadId());
		}
		else
		{
			const uint32 OwningThreadId = ProducerThreadId.load(std::memory_order_relaxed);
			checkf(OwningThreadId == 0 || OwningThreadId == FPlatformTLS::GetCurrentThreadId(),
				TEXT("%s written from thread %u, not the thread its lane's producer opened the tick on (%u)."),
				EntityType::DebugName, FPlatformTLS::GetCurrentThreadId(), OwningThreadId);
		}
#endif
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::CheckInTick() const
	{
		checkf(IsInTick(), TEXT("%s written outside a producer tick: writes are only legal between BeginProducerTick and EndProducerTick."),
			EntityType::DebugName);
	}

	template<typename EntityType>
	template<typename SourceType>
	TStateStreamHandle<EntityType> TEntityProducerProxy<EntityType>::AddEntityData(EntityType&& EntityData, const EEntityMobility Mobility)
	{
		return AddEntityData(MoveTemp(EntityData), GetSourceTypeId<SourceType>(), Mobility);
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::HoldsManyTicks() const
	{
		return NumTicks.load(std::memory_order_relaxed) >= TEntityStateStream<EntityType>::RetainedTicksWarning;
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RetireUnconsumedTicks()
	{
		checkSlow(StateStream.GetSlowestConsumerTypeId() == INDEX_NONE);
		RetireTicksBefore(MAX_uint32);
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::OnRemoveHandle(uint32 HandleId)
	{
		if (bIsTickOpen.load(std::memory_order_acquire))
		{
			CheckProducerThread();
			RemoveEntityData(HandleId - 1);
		}
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::IsInTick() const
	{
		return CurrentTick.IsValid();
	}

	template<typename EntityType>
	template<EComponentTickType TickType>
	const TRefCountPtr<TProducerPublishedTick<EntityType>>& TEntityProducerProxy<EntityType>::GetProducerTick() const
	{
		static_assert(TickType == EComponentTickType::Current || TickType == EComponentTickType::Newest,
			"The producer owns the Current and Newest ticks, the consumer proxy the others");
		if constexpr (TickType == EComponentTickType::Current)
		{
			return CurrentTick;
		}
		else
		{
			return NewestTick;
		}
	}

	template<typename EntityType>
	const typename TEntityProducerProxy<EntityType>::FComponentTable& TEntityProducerProxy<EntityType>::GetProducerComponents() const
	{
		return ProducerComponents;
	}

	template<typename EntityType>
	const TEntityDataStore<EntityType>& TEntityProducerProxy<EntityType>::GetStreamEntities() const
	{
		return StreamEntities;
	}

	template<typename EntityType>
	const typename TEntityProducerProxy<EntityType>::FSystemTable& TEntityProducerProxy<EntityType>::GetStreamSystems() const
	{
		return StreamSystems;
	}

	template<typename EntityType>
	uint32 TEntityProducerProxy<EntityType>::GetNumSystems() const
	{
		return NumSystems.load(std::memory_order_acquire);
	}

	template<typename EntityType>
	int32 TEntityProducerProxy<EntityType>::NumComponentTypes() const
	{
		return ProducerComponents.Num();
	}

	template<typename EntityType>
	int32 TEntityProducerProxy<EntityType>::NumStoredEntities() const
	{
		return StreamEntities.EntityState.GetUsedCount();
	}

	template<typename EntityType>
	template<typename ComponentType>
	int32 TEntityProducerProxy<EntityType>::NumStoredComponents() const
	{
		const TProducerComponentState<EntityType,ComponentType>* ComponentArray = GetComponentArray<ComponentType>();
		return ComponentArray ? ComponentArray->NumStored : 0;
	}

	template<typename EntityType>
	uint32 TEntityProducerProxy<EntityType>::NumProducerTicks() const
	{
		return static_cast<uint32>(NumTicks.load(std::memory_order_relaxed));
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::AccumulateCloseCounts(FTickCloseCounts& InOutCounts) const
	{
		if (!NewestTick)
		{
			return;
		}
		InOutCounts.MaxRetainedTicks = FMath::Max(InOutCounts.MaxRetainedTicks, NumTicks.load(std::memory_order_relaxed));
		if (QuietTick)
		{
			// The close published no tick: the newest one is an earlier close's
			++InOutCounts.NumStreams;
			++InOutCounts.NumQuietStreams;
			++InOutCounts.NumSkippedStreams;
			return;
		}

		const FProducerTickUpdates& TickUpdates = NewestTick->TickUpdates;
		int32 NumWrittenValues = 0;
		for (const TUniquePtr<FTickBaseState>& TickValues : TickUpdates.TickComponents)
		{
			if (TickValues)
			{
				NumWrittenValues += TickValues->NumValues;
				InOutCounts.NumListedPages += TickValues->NumListedPages;
				InOutCounts.NumCloseValues += TickValues->NumCloseValues;
			}
		}
		const int32 NumCreatedEntities = static_cast<int32>(TickUpdates.CreatedEntities.Num());
		const int32 NumDeletedEntities = static_cast<int32>(TickUpdates.DeletedEntities.Num());
		const bool bIsQuiet = NumWrittenValues == 0 && NumCreatedEntities == 0 && NumDeletedEntities == 0 && TickUpdates.TaggedEntities.Num() == 0;

		++InOutCounts.NumStreams;
		InOutCounts.NumQuietStreams += bIsQuiet ? 1 : 0;
		InOutCounts.NumCreatedEntities += NumCreatedEntities;
		InOutCounts.NumDeletedEntities += NumDeletedEntities;
		InOutCounts.NumWrittenValues += NumWrittenValues;
	}

	template<typename EntityType>
	FStreamMemoryStats TEntityProducerProxy<EntityType>::GetMemoryStats(const TArrayView<uint64> OutComponentBytes) const
	{
		FStreamMemoryStats Stats;
		uint64 ComponentBytes[MaxTickComponentTypes] = {};

		// Per entity: their state and life ticks, and the ticks' lists of them. Neither: the proxy, its tables and the ticks
		// with their tables of components.
		Stats.EntityBytes = StreamEntities.EntityState.GetAllocatedSize() + StreamEntities.LifeTicks.GetAllocatedSize();
		Stats.OverheadBytes = sizeof(*this) + ProducerComponents.GetAllocatedSize() + StreamSystems.GetAllocatedSize();
		ForEachComponentState([&Stats, &ComponentBytes](const uint32 ComponentTypeId, const TProducerBaseState<EntityType>& State)
		{
			Stats.ValueBytes += uint64(State.GetMemorySize());
			ComponentBytes[ComponentTypeId] += uint64(State.GetMemorySize()) + State.GetAllocatedSize();
		});
		ForEachHeldTick([this, &Stats, &ComponentBytes](const TProducerPublishedTick<EntityType>& Tick)
		{
			Stats.EntityBytes += Tick.TickUpdates.GetEntitySize();
			Stats.OverheadBytes += sizeof(Tick) + Tick.TickUpdates.TickComponents.GetAllocatedSize();
			for (int32 ComponentTypeId = 0; ComponentTypeId < Tick.TickUpdates.TickComponents.Num(); ++ComponentTypeId)
			{
				const FTickBaseState* const TickValues = Tick.TickUpdates.TickComponents[ComponentTypeId].Get();
				const TProducerBaseState<EntityType>* const State = TickValues ? ProducerComponents.Find(ComponentTypeId) : nullptr;
				if (State)
				{
					// The blocks a tick wrote are the component's newest values, counted with its state, until newer writes
					// replace them
					const uint64 ReplacedBytes = State->GetReplacedSize(*TickValues);
					ComponentBytes[ComponentTypeId] += TickValues->GetAllocatedSize() - TickValues->GetValueSize() + ReplacedBytes;
					Stats.ValueBytes += ReplacedBytes;
				}
			}
		});
		for (int32 ComponentTypeId = 0; ComponentTypeId < MaxTickComponentTypes; ++ComponentTypeId)
		{
			Stats.ComponentBytes += ComponentBytes[ComponentTypeId];
		}
		if (!OutComponentBytes.IsEmpty())
		{
			check(OutComponentBytes.Num() == MaxTickComponentTypes);
			FMemory::Memcpy(OutComponentBytes.GetData(), ComponentBytes, sizeof(ComponentBytes));
		}
		return Stats;
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityProducerProxy<EntityType>::ForEachComponentState(const FunctionType& Function) const
	{
		for (int32 ComponentTypeId = 0; ComponentTypeId < ProducerComponents.Num(); ++ComponentTypeId)
		{
			if (TProducerBaseState<EntityType>* const State = ProducerComponents.Find(ComponentTypeId))
			{
				Function(static_cast<uint32>(ComponentTypeId), *State);
			}
		}
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::HasClosingTypes() const
	{
		uint64 RaisedBits = 0;
		for (int32 WordIndex = 0; WordIndex < NumTypeWords; ++WordIndex)
		{
			RaisedBits |= ClosingTypes[WordIndex].load(std::memory_order_relaxed);
		}
		return RaisedBits != 0;
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityProducerProxy<EntityType>::TakeClosingTypes(const FunctionType& Function)
	{
		for (int32 WordIndex = 0; WordIndex < NumTypeWords; ++WordIndex)
		{
			// None raised, most often: one load, and the word is not written
			if (ClosingTypes[WordIndex].load(std::memory_order_relaxed) == 0)
			{
				continue;
			}
			for (uint64 TypeBits = ClosingTypes[WordIndex].exchange(0, std::memory_order_relaxed); TypeBits; TypeBits &= TypeBits - 1)
			{
				TProducerBaseState<EntityType>* const State = ProducerComponents.Find((WordIndex << WordShift) + static_cast<int32>(FMath::CountTrailingZeros64(TypeBits)));
				checkSlow(State);
				Function(*State);
			}
		}
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityProducerProxy<EntityType>::ForEachHeldTick(const FunctionType& Function) const
	{
		if (CurrentTick)
		{
			Function(*CurrentTick);
		}
		for (const TProducerPublishedTick<EntityType>* Tick = NewestTick.GetReference(); Tick; Tick = Tick->PreviousTick.GetReference())
		{
			Function(*Tick);
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RefreshDebugData()
	{
		if (!DebugStats.TakeSnapshotRequest())
		{
			return;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::RefreshDebugData);

		FEntityStreamSnapshot Snapshot;
		uint64 ComponentBytes[MaxTickComponentTypes];
		Snapshot.ProducerMemory = GetMemoryStats(ComponentBytes);

		// A removed entity keeps its index until the tick that deleted it retires, so leave those out of the counts
		const FChunkedBitArray& ValidEntities = StreamEntities.EntityState.GetValidItems();
		FChunkedBitArray LiveEntities(ValidEntities);
		ValidEntities.ForEachSetWord([this, &LiveEntities](const int32 WordIndex, uint64 Bits)
		{
			for (; Bits; Bits &= Bits - 1)
			{
				const int32 EntityIndex = (WordIndex << WordShift) + static_cast<int32>(FMath::CountTrailingZeros64(Bits));
				if (StreamEntities.FindLifeTicks(EntityIndex).DeletionTick != 0)
				{
					LiveEntities.ClearWordBit(EntityIndex);
				}
			}
		});
		Snapshot.NumLiveEntities = LiveEntities.NumSetBits();
		Snapshot.NumRemovedEntities = ValidEntities.NumSetBits() - Snapshot.NumLiveEntities;
		Snapshot.TickIndex = NewestTick ? NewestTick->TickIndex : 0;

		// A tick closes on every scene update, so a frame's writes spread over several ticks
		const bool bWithRows = (CurrentTick || NewestTick) && DebugStats.AreRowsRequested();
		const uint32 DrawnTickIndex = DebugStats.GetDrawnTickIndex();
		ForEachComponentState([this, &Snapshot, &ComponentBytes, &LiveEntities, bWithRows, DrawnTickIndex](const uint32 ComponentTypeId,
			const TProducerBaseState<EntityType>& State)
		{
			++Snapshot.NumComponents;
			if (!bWithRows)
			{
				return;
			}
			FEntityStreamSnapshot::FComponentRow& Row = Snapshot.ComponentRows.AddDefaulted_GetRef();
			Row.Name = State.GetDebugName();
			Row.ComponentTypeId = ComponentTypeId;
			Row.ByteSize = State.ByteSize;
			Row.ValuesMemory = uint64(State.GetMemorySize());
			Row.ProducerMemory = ComponentBytes[ComponentTypeId];

			// Dirty: written by a closed tick after the drawn one
			FChunkedBitArray WrittenSinceDrawn;
			WrittenSinceDrawn.PadToNum(State.ValueBits.Num());
			for (const TProducerPublishedTick<EntityType>* Tick = NewestTick.GetReference(); Tick && Tick->TickIndex > DrawnTickIndex; Tick = Tick->PreviousTick.GetReference())
			{
				if (const FTickBaseState* TickValues = Tick->TickUpdates.FindComponentValues(ComponentTypeId))
				{
					TickValues->OrEntityBits(WrittenSinceDrawn);
				}
			}
			Row.NumValid = State.ValueBits.NumSetBitsInAnd(LiveEntities);
			Row.NumDirty = WrittenSinceDrawn.NumSetBitsInAnd(LiveEntities);
		});
		DebugStats.PublishSnapshot(MoveTemp(Snapshot));
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RenderDebugData(IStateStreamDebugRenderer& Renderer)
	{
		const bool bExpanded = IsStreamExpanded(EntityType::DebugName);
		const FEntityStreamSnapshot Snapshot = DebugStats.ReadSnapshot(bExpanded);

		// The producer's memory, and the consumers' as they last published it (see TEntityConsumerProxy::GetStatMemory)
		FStreamMemoryStats StreamMemory = Snapshot.ProducerMemory;
		TArray<uint64, TInlineAllocator<32>> ConsumerRowMemory;
		ConsumerRowMemory.SetNumZeroed(Snapshot.ComponentRows.Num());
		for (const TPublishOncePtr<TEntityConsumerProxy<EntityType>>& ConsumerProxy : StateStream.ConsumerProxies)
		{
			if (const TEntityConsumerProxy<EntityType>* Proxy = ConsumerProxy.Get())
			{
				StreamMemory += Proxy->GetStatMemory();
				for (int32 RowIndex = 0; RowIndex < Snapshot.ComponentRows.Num(); ++RowIndex)
				{
					ConsumerRowMemory[RowIndex] += Proxy->GetComponentMemory(Snapshot.ComponentRows[RowIndex].ComponentTypeId);
				}
			}
		}
		DrawEntityStreamStats(Renderer, EntityType::DebugName, bExpanded, Snapshot, NumTicks.load(std::memory_order_relaxed), StreamMemory, ConsumerRowMemory);
	}
	
	template<typename EntityType>
	TStateStreamHandle<EntityType> TEntityProducerProxy<EntityType>::AddEntityData(EntityType&& EntityData, const int32 SourceTypeId, const EEntityMobility Mobility)
	{
		CheckInTick();

		int32 EntityIndex;
		{
			// No cross-thread lock needed: EntityState.Emplace synchronizes the store (partitioned chunk
			// binding, slot alloc, valid bit, free lists, count) via its own FreeListLock, so parallel producer
			// workers stay consistent on it. Only the producer frees entities (ReclaimRetiredTicks). The source
			// type is a property of the minted id (its chunk's partition), so there is no per-entity side array.
			EntityIndex = StreamEntities.EntityState.Emplace(GetEntityPartition(SourceTypeId, Mobility), MoveTemp(EntityData));
		}

		// A recycled index starts a new life: no deletion yet
		StreamEntities.GetLifeTicks(EntityIndex) = FEntityLifeTicks{CurrentTick->TickIndex, 0};
		CurrentTick->TickUpdates.CreatedEntities.Add(EntityIndex);

		if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
		{
			UE_LOGF(LogStateStream, Log, "[GT][%ls][Entity=%d][Tick=%d][Stream=%p]-Adding entity data", 
				EntityType::DebugName, EntityIndex, CurrentTick->TickIndex, &StateStream);
		}
	
		return TStateStreamHandle<EntityType>(StateStream, EntityIndex);
	}

	template<typename EntityType>
	TStateStreamHandle<EntityType> TEntityProducerProxy<EntityType>::ReserveEntityData(EntityType&& EntityData, const int32 SourceTypeId, const EEntityMobility Mobility)
	{
		CheckInTick();

		const int32 EntityIndex = StreamEntities.EntityState.Emplace(GetEntityPartition(SourceTypeId, Mobility), MoveTemp(EntityData));

		// Created by no tick until published, rather than by the recycled index's previous life
		StreamEntities.GetLifeTicks(EntityIndex) = FEntityLifeTicks{0, 0};
		ReservedCount.fetch_add(1, std::memory_order_relaxed);

		return TStateStreamHandle<EntityType>(StateStream, EntityIndex);
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::PublishEntityData(const uint32 EntityIndex)
	{
		CheckInTick();

		FEntityLifeTicks& LifeTicks = StreamEntities.GetLifeTicks(EntityIndex);
		checkf(LifeTicks.CreationTick == 0 && LifeTicks.DeletionTick == 0, TEXT("%s entity %u is published without being reserved"), EntityType::DebugName, EntityIndex);
		LifeTicks = FEntityLifeTicks{CurrentTick->TickIndex, 0};
		CurrentTick->TickUpdates.CreatedEntities.Add(static_cast<int32>(EntityIndex));
		ReservedCount.fetch_sub(1, std::memory_order_relaxed);

		if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
		{
			UE_LOGF(LogStateStream, Log, "[GT][%ls][Entity=%u][Tick=%d][Stream=%p]-Publishing reserved entity data",
				EntityType::DebugName, EntityIndex, CurrentTick->TickIndex, &StateStream);
		}
	}

	template<typename EntityType>
	template<typename MakeFunctionType, typename StoreFunctionType>
	void TEntityProducerProxy<EntityType>::AddEntityBatch(const int32 NumEntities, const MakeFunctionType& MakeEntityData,
		const StoreFunctionType& StoreEntityIndex, const int32 SourceTypeId, const EEntityMobility Mobility)
	{
		CheckInTick();
		if (NumEntities <= 0)
		{
			return;
		}

		TArray<uint32> EntityIndices;
		StreamEntities.EntityState.AddUninitializedBatch(NumEntities, GetEntityPartition(SourceTypeId, Mobility), EntityIndices);
		uint32 MaxEntityIndex = 0;
		for (int32 BatchIndex = 0; BatchIndex < NumEntities; ++BatchIndex)
		{
			const uint32 EntityIndex = EntityIndices[BatchIndex];
			new (&StreamEntities.EntityState[EntityIndex]) EntityType(MakeEntityData(BatchIndex));
			MaxEntityIndex = FMath::Max(MaxEntityIndex, EntityIndex);
		}

		// A recycled index starts a new life: no deletion yet
		StreamEntities.GetLifeTicks(MaxEntityIndex);
		FLifeTickArray::FLastBucketCursor LifeTicks(StreamEntities.LifeTicks);
		FPow2ChunkedArray<int32>& CreatedEntities = CurrentTick->TickUpdates.CreatedEntities;
		const uint32 FirstCreatedIndex = CreatedEntities.AddRange(static_cast<uint32>(NumEntities), INDEX_NONE);
		for (int32 BatchIndex = 0; BatchIndex < NumEntities; ++BatchIndex)
		{
			const uint32 EntityIndex = EntityIndices[BatchIndex];
			LifeTicks[EntityIndex] = FEntityLifeTicks{CurrentTick->TickIndex, 0};
			CreatedEntities[FirstCreatedIndex + BatchIndex] = static_cast<int32>(EntityIndex);
			StoreEntityIndex(BatchIndex, EntityIndex);
		}
	}

	template<typename EntityType>
	template<typename EntityIndexFunctionType>
	void TEntityProducerProxy<EntityType>::RemoveEntityBatch(const int32 NumRemovals, const EntityIndexFunctionType& GetEntityIndex)
	{
		// RemoveEntityData for each, the checks and the tick's list taken once for the batch
		CheckInTick();
		const bool bCanDebug = CanDebugStateStream();
		TArray<int32, TInlineAllocator<16>> RemovedEntities;
		RemovedEntities.Reserve(NumRemovals);

		// A live entity's life ticks are covered since its creation. The entities' bits are read a word at a time: the ones
		// of a batch are live from before it, whatever other threads add alongside.
		const FChunkedBitArray& LiveEntities = StreamEntities.EntityState.GetValidItems();
		int32 LiveWordIndex = INDEX_NONE;
		uint64 LiveWord = 0;
		FLifeTickArray::FLastBucketCursor EntityLifeTicks(StreamEntities.LifeTicks);
		for (int32 RemovalIndex = 0; RemovalIndex < NumRemovals; ++RemovalIndex)
		{
			const int32 EntityIndex = GetEntityIndex(RemovalIndex);
			if (EntityIndex == INDEX_NONE)
			{
				continue;
			}
			if ((EntityIndex >> ValuePageShift) != LiveWordIndex)
			{
				LiveWordIndex = EntityIndex >> ValuePageShift;
				LiveWord = LiveEntities.GetWordBits(LiveWordIndex);
			}
			if ((LiveWord & (1ull << (EntityIndex & (ValuePageSize - 1)))) == 0)
			{
				continue;
			}
			if (bCanDebug && CanDebugEntity<EntityType>(EntityIndex))
			{
				UE_LOGF(LogStateStream, Log, "[GT][%ls][Entity=%d][Tick=%d][Stream=%p]-Removing entity data",
					EntityType::DebugName, EntityIndex, CurrentTick->TickIndex, &StateStream);
			}
			FEntityLifeTicks& LifeTicks = EntityLifeTicks[static_cast<uint32>(EntityIndex)];
			if (LifeTicks.DeletionTick == 0)
			{
				LifeTicks.DeletionTick = CurrentTick->TickIndex;
				RemovedEntities.Add(EntityIndex);
			}
		}
		if (RemovedEntities.IsEmpty())
		{
			return;
		}
		FPow2ChunkedArray<int32>& DeletedEntities = CurrentTick->TickUpdates.DeletedEntities;
		const uint32 FirstDeletedIndex = DeletedEntities.AddRange(static_cast<uint32>(RemovedEntities.Num()), INDEX_NONE);
		for (int32 RemovedIndex = 0; RemovedIndex < RemovedEntities.Num(); ++RemovedIndex)
		{
			DeletedEntities[FirstDeletedIndex + RemovedIndex] = RemovedEntities[RemovedIndex];
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RemoveEntityData(const TStateStreamHandle<EntityType>& EntityHandle)
	{
		if (IsEntityValid(EntityHandle))
		{
			RemoveEntityData(EntityHandle.GetEntityIndex());
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RemoveEntityData(const uint32 EntityIndex)
	{
		RemoveEntityBatch(1, [EntityIndex](int32) { return static_cast<int32>(EntityIndex); });
	}
	
	template<typename EntityType>
	template<typename TagType>
	void TEntityProducerProxy<EntityType>::TriggerTagData(const TStateStreamHandle<EntityType>& EntityHandle)
	{
		CheckInTick();

		const uint32 EntityIndex = EntityHandle.GetEntityIndex();
		if (IsEntityValid(EntityHandle) && StreamEntities.IsValidIndex(EntityIndex))
		{
			const int32 TagId = Private::GetTagTypeId<EntityType, TagType>();
			CurrentTick->TickUpdates.TaggedEntities.Add(FEntityTagEvent{TagId, static_cast<int32>(EntityIndex)});

			if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
			{
				UE_LOGF(LogStateStream, Log, "[GT][%ls][Entity=%d][Tick=%d][Stream=%p]-Triggering tag %d",
					EntityType::DebugName, EntityIndex, CurrentTick->TickIndex, &StateStream, TagId);
			}
		}
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityProducerProxy<EntityType>::AddSystemFunction(uint32 ConsumerTypeId, FunctionType&& SystemFunction)
	{
		const uint32 ComponentIndex = TProducerComponentState<EntityType,ComponentType>::TypeId;
		checkf(ComponentIndex < TEntityStateStream<EntityType>::MaxComponentTypes,
			TEXT("Component TypeId exceeds MaxComponentTypes: raise the cap on TEntityStateStream"));

		// StreamSystems never reallocates: the first registration of a payload type publishes its system
		if (StreamSystems.Find(static_cast<int32>(ComponentIndex)))
		{
			return;
		}
		TUniquePtr<TSystemInterface<EntityType>> System = MakeUnique<TStateStreamSystem<EntityType,ComponentType,std::decay_t<FunctionType>>>(ConsumerTypeId, Forward<FunctionType>(SystemFunction));
		const TSystemInterface<EntityType>* const Registered = System.Get();
		if (StreamSystems.PublishOrGet(static_cast<int32>(ComponentIndex), MoveTemp(System)) == Registered)
		{
			NumSystems.fetch_add(1, std::memory_order_release);
		}
	}
	

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::OpenCurrentTick()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::OpenCurrentTick);
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(EntityType::DebugName);
#if DO_CHECK
		// Recorded before anything else: this tick's writes are checked against it
		ProducerThreadId.store(FPlatformTLS::GetCurrentThreadId(), std::memory_order_relaxed);
#endif
		CheckProducerThread();

		check(!CurrentTick);

		if (QuietTick)
		{
			// The tick the last close did not publish, nothing in it: this one goes on with it, under its index
			CurrentTick = MoveTemp(QuietTick);
		}
		else
		{
			CurrentTick = MakeRefCount<TProducerPublishedTick<EntityType>>();
			CurrentTick->TickIndex = TickCounter++;
		}

		bIsTickOpen.store(true, std::memory_order_release);

		if (CanDebugStateStream() && CanDebugType<EntityType>())
		{
			UE_LOGF(LogStateStream, Log, "[GT][%ls][Tick=%d]-Begin game tick",
				EntityType::DebugName, CurrentTick->TickIndex);
		}
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::HasSealWork(const StateStreamTime Time) const
	{
		// A tick to open, a first tick to publish, or a clock gone back before the stream's newest tick: the tick closed then
		// marks the rewind.
		if (!CurrentTick || !NewestTick || Time < NewestTick->TickTime)
		{
			return true;
		}

		// The close checks who retains the ticks of a stream holding many, and looks only at the streams the seal works on (see
		// FStateStreamManager::CheckRetainedTicks): a consumer gone or stalled is found also once nothing writes the stream.
		if (HoldsManyTicks())
		{
			return true;
		}

		// A later time alone is no work: the newest tick holds until the stream has something new (see
		// FStateStreamTick::StartTime)
#if DO_CHECK
		// A lane with no thread validator checks the writes against the thread that opened the tick: a seal on another thread
		// opens the tick again
		if (!StateStream.ProducerThreadValidator && ProducerThreadId.load(std::memory_order_relaxed) != FPlatformTLS::GetCurrentThreadId())
		{
			return true;
		}
#endif
		// The ticks every consumer applied let go of what they hold, and all but the newest retire, as the seal opens the
		// stream's tick again (see RetireTicksBefore). Looked for while the oldest tick holds something or is not the newest:
		// a stream left with a newest tick that holds nothing reads no consumer's state.
		const bool bHoldsUpdates = !OldestTick->TickUpdates.HoldsNoUpdates();
		if (bHoldsUpdates || OldestTick != NewestTick)
		{
			// The oldest tick retires, or stays and lets go of what it holds
			const uint32 ConsumedTickIndex = StateStream.GetConsumedTickIndex();
			const bool bRetiresTick = OldestTick->TickIndex < ConsumedTickIndex && OldestTick != NewestTick;
			const bool bReleasesUpdates = OldestTick->TickIndex <= ConsumedTickIndex && bHoldsUpdates;
			if (bRetiresTick || bReleasesUpdates)
			{
				return true;
			}
		}
		return HasOpenUpdates() || bJoinRequested.load(std::memory_order_acquire) || DebugStats.HasSnapshotRequest();
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::HasOpenUpdates() const
	{
		const FProducerTickUpdates& TickUpdates = CurrentTick->TickUpdates;
		return HasClosingTypes() || TickUpdates.CreatedEntities.Num() != 0 || TickUpdates.DeletedEntities.Num() != 0
			|| TickUpdates.TaggedEntities.Num() != 0;
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::CloseComponentValues(const bool bIsJoinTick)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::CloseComponentValues);
		FTickCloseContext CloseContext{StreamEntities.LifeTicks, StreamEntities.EntityState.GetValidItems(), CurrentTick->TickIndex, NumRetainedDeletions > 0,
			bIsJoinTick};
		CloseContext.bLogsCloses = CanDebugType<EntityType>() && ShouldLogPageCloses();
		if (bIsJoinTick)
		{
			// Every component, in type id order: a join tick names the values of those nothing wrote too
			for (std::atomic<uint64>& TypeWord : ClosingTypes)
			{
				TypeWord.store(0, std::memory_order_relaxed);
			}
			ForEachComponentState([this, &CloseContext](uint32, TProducerBaseState<EntityType>& State)
			{
				State.CloseTickValues(CurrentTick->TickUpdates, CloseContext);
			});
			return;
		}

		// The components with pages to visit, in type id order: the tick holds nothing of the others, which are not looked at
		TakeClosingTypes([this, &CloseContext](TProducerBaseState<EntityType>& State)
		{
			State.CloseTickValues(CurrentTick->TickUpdates, CloseContext);
		});
	}

	template<typename EntityType>
	TRefCountPtr<FStateStreamTick> TEntityProducerProxy<EntityType>::CloseCurrentTick(StateStreamTime AbsoluteTime)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::CloseCurrentTick);
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(EntityType::DebugName);
		CheckProducerThread();
		check(CurrentTick);

		if (CanDebugStateStream() && CanDebugType<EntityType>())
		{
			UE_LOGF(LogStateStream, Log, "[GT][%ls][Tick=%d]-End game tick | Time=%f",
				EntityType::DebugName, CurrentTick->TickIndex, static_cast<double>(AbsoluteTime));
		}

		// The returned tick is published to the lane's consumer by FStateStreamManager::CloseLaneTick.

		// A join tick, which a consumer proxy asked for: it names every component's values, and the entities live as of it
		const bool bIsJoinTick = bJoinRequested.exchange(false, std::memory_order_acq_rel);

		// A quiet tick wrote no value and created, deleted or tagged no entity: it holds nothing, and its close looks at no
		// component
		const bool bIsQuietTick = !bIsJoinTick && !HasOpenUpdates();
		if (bIsQuietTick && NewestTick && NewestTick->TickTime <= AbsoluteTime)
		{
			// Nothing new for a consumer, and no rewind to mark: not published (see QuietTick). The newest tick holds until the
			// stream's next one, which says when the change began (see FStateStreamTick::StartTime).
			QuietTick = MoveTemp(CurrentTick);
			bIsTickOpen.store(false, std::memory_order_release);
			return nullptr;
		}
		CloseComponentValues(bIsJoinTick);
		if (bIsJoinTick)
		{
			CurrentTick->TickUpdates.JoinEntities = MakeUnique<FChunkedBitArray>();
			FindJoinEntities(*CurrentTick->TickUpdates.JoinEntities);
		}

		// The entities deleted on the tick keep their values for the consumers until it retires, and take no write after it
		const FPow2ChunkedArray<int32>& DeletedEntities = CurrentTick->TickUpdates.DeletedEntities;
		if (DeletedEntities.Num() > 0)
		{
			ForEachComponentState([&DeletedEntities](uint32, TProducerBaseState<EntityType>& State)
			{
				State.ForgetDeletedValues(DeletedEntities);
			});
			NumRetainedDeletions += static_cast<int32>(DeletedEntities.Num());
		}
#if CSV_PROFILER_STATS
		// The size walks every component's values: only while a capture records it, and of a tick that holds something
		if (!bIsQuietTick && FCsvProfiler::IsCapturing())
		{
			CSV_CUSTOM_STAT(StateStream, TickUpdatesMB, double(CurrentTick->TickUpdates.GetAllocatedSize()) / (1024.0 * 1024.0), ECsvCustomStatOp::Accumulate);
		}
#endif

		// A clock may go back (an editor tool rewinding its world's time, the Niagara baker): the tick keeps its time, and its
		// lane, which says where each tick's time starts as it publishes it, has it start a timeline, so a consumer never
		// blends across it (see FStateStreamTick::StartTime)
		CurrentTick->TickTime = AbsoluteTime;
		CurrentTick->PreviousTick = NewestTick;
		if (NewestTick)
		{
			NewestTick->NextTick = CurrentTick.GetReference();
		}

		// the current tick is being reset and the newest one available to rendering
		// is getting updated
		if (!OldestTick)
		{
			OldestTick = CurrentTick;
		}
		NewestTick = CurrentTick;
		bIsTickOpen.store(false, std::memory_order_release);
		CurrentTick = nullptr;
		++NumTicks;

		return TRefCountPtr<FStateStreamTick>(NewestTick.GetReference());
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::FindJoinEntities(FChunkedBitArray& OutEntities) const
	{
		// An index stays valid until the tick deleting it retires: those of the retained ticks are not live anymore
		OutEntities = StreamEntities.EntityState.GetValidItems();
		for (const TProducerPublishedTick<EntityType>* Tick = OldestTick.GetReference(); Tick; Tick = Tick->NextTick)
		{
			Tick->TickUpdates.DeletedEntities.ForEachElement([&OutEntities](const int32 EntityIndex)
			{
				if (EntityIndex < OutEntities.Num())
				{
					OutEntities.ClearWordBitsSingleWriter(EntityIndex >> WordShift, 1ull << (EntityIndex & (WordBits - 1)));
				}
			});
		}

		// Nor are the reserved ones, created by no tick: the tick publishing them lists them as created. Almost never any, as a join
		// rarely meets an open transaction.
		if (ReservedCount.load(std::memory_order_relaxed) > 0)
		{
			TArray<TPair<int32, uint64>> ReservedWords;
			OutEntities.ForEachSetWord([this, &ReservedWords](const int32 WordIndex, const uint64 Bits)
			{
				uint64 ReservedBits = 0;
				for (uint64 Remaining = Bits; Remaining; Remaining &= Remaining - 1)
				{
					const int32 BitIndex = static_cast<int32>(FMath::CountTrailingZeros64(Remaining));
					if (StreamEntities.FindLifeTicks((WordIndex << WordShift) + BitIndex).CreationTick == 0)
					{
						ReservedBits |= 1ull << BitIndex;
					}
				}
				if (ReservedBits)
				{
					ReservedWords.Emplace(WordIndex, ReservedBits);
				}
			});
			for (const TPair<int32, uint64>& ReservedWord : ReservedWords)
			{
				OutEntities.ClearWordBitsSingleWriter(ReservedWord.Key, ReservedWord.Value);
			}
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::ReclaimRetiredTicks()
	{
		// Acquire pairs with the consumer's release in GarbageCollectData: everything it did with these ticks
		// happened before, and it never reads the PrevTick of the retained tick, the one link written here.
		RetireTicksBefore(StateStream.GetConsumedTickIndex());
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::RetireTicksBefore(const uint32 ConsumedTickIndex)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ReclaimRetiredTicks);
		// No CheckProducerThread: the lane's producer reclaims before it opens the tick, which records its thread, and it may
		// open each tick on another thread

		// A tick every consumer applied lets go of what it holds: none reads that again. It retires too, but the last one
		// each consumer applied, which a consumer stands on, and the stream's newest one, which the next one links to. Such
		// a tick stays, holding nothing, as a quiet one: the stream publishes no tick after it until it has something new.
		while (OldestTick && OldestTick->TickIndex <= ConsumedTickIndex)
		{
			if (!OldestTick->TickUpdates.HoldsNoUpdates())
			{
				ReleaseTickUpdates(*OldestTick);
			}
			if (OldestTick == NewestTick || OldestTick->TickIndex == ConsumedTickIndex)
			{
				break;
			}

			TRefCountPtr<TProducerPublishedTick<EntityType>> RetiredTick = MoveTemp(OldestTick);
			check(RetiredTick->NextTick);
			OldestTick = RetiredTick->NextTick;
			OldestTick->PreviousTick = nullptr;
			RetiredTick->NextTick = nullptr;
			--NumTicks;
		}
	}

	template<typename EntityType>
	void TEntityProducerProxy<EntityType>::ReleaseTickUpdates(TProducerPublishedTick<EntityType>& Tick)
	{
		FProducerTickUpdates& TickUpdates = Tick.TickUpdates;

		// Every consumer dropped the entities the tick deleted: their indices are free, their components gone, and the
		// next close takes their values out of their pages
		if (TickUpdates.DeletedEntities.Num() > 0)
		{
			ForEachComponentState([&TickUpdates](uint32, TProducerBaseState<EntityType>& State)
			{
				State.RemoveDeletedValues(TickUpdates.DeletedEntities);
			});
			StreamEntities.RemoveDeletedEntities(TickUpdates.DeletedEntities, Tick.TickIndex);
			NumRetainedDeletions -= static_cast<int32>(TickUpdates.DeletedEntities.Num());
		}

		// Its values, and those it replaced, go here, on the producer's thread, whoever lets go of the tick last
		if (TickUpdates.TickComponents.Num() > 0)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::RetireTickValues);
			TickUpdates.TickComponents.Empty();
		}
		TickUpdates.CreatedEntities.Reset();
		TickUpdates.DeletedEntities.Reset();
		TickUpdates.TaggedEntities.Reset();
		TickUpdates.JoinEntities.Reset();
	}

	template<typename EntityType>
	template <typename ComponentType>
	TProducerComponentState<EntityType,ComponentType>* TEntityProducerProxy<EntityType>::ModifyComponentArray()
	{
		// Not a function-local static: its thread-safe initialization guard would be checked on every write
		const uint32 ComponentIndex = TProducerComponentState<EntityType,ComponentType>::TypeId;
		static_assert(sizeof(ComponentType) > 0);
		checkSlow(ComponentIndex < TEntityStateStream<EntityType>::MaxComponentTypes);

		// Lock-free (a read lock measurably taxed bulk publishes): ProducerComponents never reallocates once made, and each slot
		// goes from null to valid once.
		if (TProducerBaseState<EntityType>* ComponentArray = ProducerComponents.Find(ComponentIndex))
		{
			checkSlow(ComponentArray->ByteSize == sizeof(ComponentType));
			return static_cast<TProducerComponentState<EntityType,ComponentType>*>(ComponentArray);
		}

		// First registration of the component type: the first thread to publish its state wins
		checkf(ComponentIndex < TEntityStateStream<EntityType>::MaxComponentTypes,
			TEXT("Component TypeId exceeds MaxComponentTypes: raise the cap on TEntityStateStream"));
		TProducerBaseState<EntityType>* const ComponentArray = ProducerComponents.PublishOrGet(ComponentIndex,
			MakeUnique<TProducerComponentState<EntityType,ComponentType>>(FSharedWordBit{&ClosingTypes[ComponentIndex >> WordShift], 1ull << (ComponentIndex & (WordBits - 1))}));
		check(ComponentArray->ByteSize == sizeof(ComponentType));
		return static_cast<TProducerComponentState<EntityType,ComponentType>*>(ComponentArray);
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::IsEntityValid(const TStateStreamHandle<EntityType>& EntityHandle) const
	{
		const int32 EntityIndex = EntityHandle.GetEntityIndex();
		return (EntityHandle.IsHandleValid() && StreamEntities.IsValidIndex(EntityIndex));
	}

	template<typename EntityType>
	bool TEntityProducerProxy<EntityType>::IsEntitySealed(const TStateStreamHandle<EntityType>& EntityHandle) const
	{
		// An entity reserved from closed code is created by no tick (0) until its commit lists it
		if (!IsEntityValid(EntityHandle))
		{
			return false;
		}
		const uint32 CreationTick = StreamEntities.FindLifeTicks(EntityHandle.GetEntityIndex()).CreationTick;
		return CreationTick != 0 && (!CurrentTick || CreationTick != CurrentTick->TickIndex);
	}

	template<typename EntityType>
	template<typename ComponentType>
	const ComponentType* TEntityProducerProxy<EntityType>::FindComponentValue(const EComponentTickType TickType, const int32 EntityIndex) const
	{
		const TProducerComponentState<EntityType, ComponentType>* ComponentArray = GetComponentArray<ComponentType>();
		if (!ComponentArray)
		{
			return nullptr;
		}
		const FEntityLifeTicks LifeTicks = StreamEntities.FindLifeTicks(EntityIndex);
		if (TickType == EComponentTickType::Current)
		{
			// The newest value, the open tick's writes included: a first value is in ValueBits once its tick closes. A deletion
			// hides the components from the tick it happens on, unless the tick also created the entity; once that tick closed,
			// the entity has no newest value.
			const ComponentType* const OpenValue = CurrentTick ? ComponentArray->FindOpenValue(EntityIndex) : nullptr;
			if (!CurrentTick || (!OpenValue && !ComponentArray->ValueBits.IsSet(EntityIndex))
				|| (LifeTicks.DeletionTick == CurrentTick->TickIndex && LifeTicks.CreationTick != CurrentTick->TickIndex))
			{
				return nullptr;
			}
			return OpenValue ? OpenValue : ComponentArray->FindNewestValue(EntityIndex);
		}

		// The newest closed tick's value: the producer's newest values, no tick being open. That tick shows a deleted
		// entity's values only when it also created it.
		if (!NewestTick || (LifeTicks.DeletionTick != 0 && LifeTicks.DeletionTick <= NewestTick->TickIndex
			&& !(LifeTicks.DeletionTick == NewestTick->TickIndex && LifeTicks.CreationTick == NewestTick->TickIndex)))
		{
			return nullptr;
		}
		return ComponentArray->FindNewestValue(EntityIndex);
	}

	template<typename EntityType>
	template<typename ComponentType>
	bool TEntityProducerProxy<EntityType>::IsComponentValid(const TStateStreamHandle<EntityType>& EntityHandle) const
	{
		return IsEntityValid(EntityHandle) && FindComponentValue<ComponentType>(EComponentTickType::Current, EntityHandle.GetEntityIndex()) != nullptr;
	}

	template<typename EntityType>
	template<typename ComponentType>
	bool TEntityProducerProxy<EntityType>::IsComponentDirty(const TStateStreamHandle<EntityType>& EntityHandle) const
	{
		const TProducerComponentState<EntityType, ComponentType>* const ComponentArray = GetComponentArray<ComponentType>();
		return IsComponentValid<ComponentType>(EntityHandle) && ComponentArray->FindOpenValue(EntityHandle.GetEntityIndex()) != nullptr;
	}

	template<typename EntityType>
	template<typename ComponentType>
	void TEntityProducerProxy<EntityType>::SetComponentData(const TStateStreamHandle<EntityType>& EntityHandle, ComponentType&& ComponentData)
	{
		CheckInTick();

		if (IsEntityValid(EntityHandle))
		{
			if (TProducerComponentState<EntityType,ComponentType>* ComponentArray = ModifyComponentArray<ComponentType>())
			{
				ComponentArray->SetComponentData(EntityHandle.GetEntityIndex(), MoveTemp(ComponentData), StreamEntities.EntityState.GetValidItems());
			}
		}
	}

	template<typename EntityType>
	template<typename ComponentType>
	ComponentType& TEntityProducerProxy<EntityType>::ModifyComponentData(const TStateStreamHandle<EntityType>& EntityHandle)
	{
		CheckInTick();
		TProducerComponentState<EntityType,ComponentType>* ComponentArray = ModifyComponentArray<ComponentType>();
		check(ComponentArray);
		ComponentType& ComponentData = ComponentArray->ModifyComponentData(EntityHandle.GetEntityIndex(), StreamEntities.EntityState.GetValidItems());

		if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityHandle.GetEntityIndex()))
		{
			UE_LOGF(LogStateStream, Log, "[GT][%ls][Entity=%d][%ls][Tick=%d]-Modifying game component",
				EntityType::DebugName, EntityHandle.GetEntityIndex(), ComponentArray->GetDebugName(), CurrentTick->TickIndex);
		}

		return ComponentData;
	}

	template<typename EntityType>
	template<typename ComponentType>
	ComponentType& TEntityProducerProxy<EntityType>::OverwriteComponentData(const TStateStreamHandle<EntityType>& EntityHandle)
	{
		CheckInTick();
		TProducerComponentState<EntityType,ComponentType>* ComponentArray = ModifyComponentArray<ComponentType>();
		check(ComponentArray);
		return ComponentArray->OverwriteComponentData(EntityHandle.GetEntityIndex(), StreamEntities.EntityState.GetValidItems());
	}

	template<typename EntityType>
	template<typename ComponentType, bool bInitFromPrevious, typename EntityIndexFunctionType, typename WriteFunctionType>
	void TEntityProducerProxy<EntityType>::WriteComponentBatch(const int32 NumWrites, const EntityIndexFunctionType& GetEntityIndex,
		const WriteFunctionType& WriteFunction)
	{
		CheckInTick();
		if (NumWrites <= 0)
		{
			return;
		}
		TProducerComponentState<EntityType,ComponentType>* ComponentArray = ModifyComponentArray<ComponentType>();
		check(ComponentArray);
		ComponentArray->template WriteProducerComponents<bInitFromPrevious>(StreamEntities.EntityState.GetValidItems(), NumWrites, GetEntityIndex, WriteFunction);
	}

	template<typename EntityType>
	template<typename ComponentType>
	const ComponentType* TEntityProducerProxy<EntityType>::ReadComponentData(const TStateStreamHandle<EntityType>& EntityHandle) const
	{
		// The producer thread's own reads: the values it reads are not reused before the next open
		if (!IsEntityValid(EntityHandle))
		{
			return nullptr;
		}
		return FindComponentValue<ComponentType>(CurrentTick ? EComponentTickType::Current : EComponentTickType::Newest, EntityHandle.GetEntityIndex());
	}

	template<typename EntityType>
	template <typename ComponentType>
	const TProducerComponentState<EntityType,ComponentType>* TEntityProducerProxy<EntityType>::GetComponentArray() const
	{
		const uint32 ComponentIndex = TProducerComponentState<EntityType,ComponentType>::TypeId;

		if (ProducerComponents.IsValidIndex(ComponentIndex))
		{
			if (TProducerBaseState<EntityType>* ComponentArray = ProducerComponents.Find(ComponentIndex))
			{
				check(ComponentArray->ByteSize == sizeof(ComponentType));
				return static_cast<TProducerComponentState<EntityType,ComponentType>*>(ComponentArray);
			}
		}
		return nullptr;
	}
}
