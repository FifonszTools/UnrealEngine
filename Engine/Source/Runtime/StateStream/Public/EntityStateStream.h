// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <atomic>

#include "StateStreamInterface.h"
#include "StateStreamMath.h"
#include "StateStreamCreator.h"
#include "StateStreamDebugRenderer.h"
#include "Containers/ArrayView.h"
#include "Containers/PublishOncePtr.h"
#include "HAL/PreprocessorHelpers.h"
#include "StateStreamManager.h"
#include "StateStreamTypeId.h"

#include <tuple>

namespace UE::StateStream
{
	template<typename EntityType>
	class TEntityStateStream;
}

// The entity state stream building blocks, split by class. Each compiles on its own; this header
// is still the one to include.
#include "Entity/EntityComponentUtils.h"
#include "Containers/BitArrayTable.h"
#include "Entity/EntityStreamHandle.h"
#include "Entity/EntityTickUpdates.h"
#include "Entity/EntityDataStore.h"
#include "Entity/TickComponentState.h"
#include "Entity/ProducerComponentState.h"
#include "Entity/ConsumerComponentState.h"
#include "Entity/EntityProducerProxy.h"
#include "Entity/EntityConsumerProxy.h"
#include "Entity/ComponentConsumerIterator.h"
#include "Entity/ComponentQueryFilter.h"

namespace UE::StateStream
{
	/** Main scene entity state stream */
	template<typename EntityType>
	class TEntityStateStream : public IStateStream
	{
	public:

		/** Hard cap on component types per entity stream. The component and system arrays are presized to
		 *  it and never reallocate, which keeps the ModifyComponentArray fast path lock-free. */
		static constexpr int32 MaxComponentTypes = Private::MaxTickComponentTypes;

		/** Retained ticks from which the stream is checked at each close (see FStateStreamManager::CheckRetainedTicks): not a
		 *  cap. A consumer running every frame retains single digits. */
		static constexpr int32 RetainedTicksWarning = Private::RetainedTicksWarning;

		TEntityStateStream() = default;
		TEntityStateStream(const TEntityStateStream&) = delete;

		/** TypeId used to register the state stream. Dynamically initialized with no order guarantee against
		 *  other globals, so static initializers must call GetStaticStreamId instead. */
		static inline const uint32 Id = GetEntityTypeId<EntityType>();

		/** Same value as Id, safe to call from a static initializer */
		static uint32 GetStaticStreamId();

		//~ Begin IStateStream interface (used by StateStreamManager)

		/** Get the debug name */
		virtual const TCHAR* GetDebugName() const override;

		/** Get the stream id */
		virtual uint32 GetStreamId() override;

		/** Producer-side proxy, driven by the lane's producer */
		virtual IProducerProxy& GetProducerProxy() override;

		/** Consumer-side proxy of a consumer type, driven by the consumer of that type */
		virtual IConsumerProxy& GetConsumerProxy(uint32 ConsumerTypeId) override;

		/** The consumer type whose proxy applied the fewest ticks, INDEX_NONE without any. A dropped proxy applies none. */
		virtual int32 GetSlowestConsumerTypeId() const override;

		/** A consumer claims the stream: its type's proxy made, or brought back from a drop */
		virtual void AttachConsumerProxy(uint32 ConsumerTypeId) override;

		/** The proxy of a consumer type with no consumer anymore lets go of everything, and of the producer's ticks */
		virtual void DropConsumerProxy(uint32 ConsumerTypeId) override;
		//~ End IStateStream interface

		/** Batch functions on unowned entity ids (see TStateStreamEntityId), for owners storing ids in columns, like Mass
		 *  fragments. Each takes the ids at IdIndices of EntityIds, or all of them without IdIndices, and passes the
		 *  index into EntityIds to its function. The checks, lookups and buckets are taken once for the batch. Same
		 *  threads and tick as handle writes: several threads may write disjoint batches. */

		/** Mint new entities into the ids, which must be empty: MakeEntityData(int32 IdIndex) returns the data of each.
		 *  SourceTypeId and Mobility pick the id partition, as for AddEntityData. */
		template<typename FunctionType>
		void AddEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& MakeEntityData, const int32 SourceTypeId = 0,
			const EEntityMobility Mobility = EEntityMobility::Static);
		template<typename FunctionType>
		void AddEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices, const FunctionType& MakeEntityData,
			const int32 SourceTypeId = 0, const EEntityMobility Mobility = EEntityMobility::Static);

		/** Write one component of the entities: WriteFunction(int32 IdIndex, ComponentType& Value) for each valid id, the
		 *  value starting from the entity's previous one like ModifyComponentData. Only the entities written are dirty
		 *  for consumers. */
		template<typename ComponentType, typename FunctionType>
		void ModifyComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& WriteFunction);
		template<typename ComponentType, typename FunctionType>
		void ModifyComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices, const FunctionType& WriteFunction);

		/** ModifyComponentBatch for functions assigning every member: the value is not initialized from the previous
		 *  one, and arrives uninitialized when it needs no construction (see OverwriteComponentData) */
		template<typename ComponentType, typename FunctionType>
		void OverwriteComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& WriteFunction);
		template<typename ComponentType, typename FunctionType>
		void OverwriteComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices, const FunctionType& WriteFunction);

		/** Remove the entities of the ids and empty the ids. Empty ids and entities already removed are skipped. */
		void ReleaseEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds);
		void ReleaseEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices);

	private :

		/** Mint NumEntities entities into the ids GetIdIndex(int32 BatchIndex) picks */
		template<typename IdIndexFunctionType, typename FunctionType>
		void MintIdsBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumEntities, const IdIndexFunctionType& GetIdIndex,
			const FunctionType& MakeEntityData, const int32 SourceTypeId, const EEntityMobility Mobility);

		/** Write one component of the NumWrites entities of the ids GetIdIndex(int32 WriteIndex) picks. IdIndices: the rows
		 *  GetIdIndex picks, null when it takes every row in order. The batch asks for the writes in order, ahead of writing
		 *  them, and prefetches what each names; picked rows, which may come in any order, have their ids prefetched further
		 *  ahead still. */
		template<typename ComponentType, bool bInitFromPrevious, typename IdIndexFunctionType, typename FunctionType>
		void WriteIdsBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumWrites, const IdIndexFunctionType& GetIdIndex,
			const int32* const IdIndices, const FunctionType& WriteFunction);

		/** Remove the entities of the NumReleases ids GetIdIndex(int32 ReleaseIndex) picks, and empty the ids */
		template<typename IdIndexFunctionType>
		void ReleaseIdsBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumReleases, const IdIndexFunctionType& GetIdIndex);

		friend struct TStateStreamHandle<EntityType>;
		friend struct Private::TEntityProducerProxy<EntityType>;
		friend struct Private::TEntityConsumerProxy<EntityType>;

		friend class FStateStreamProducer;
		friend class FStateStreamConsumer;

		/** Non-virtual producer proxy for the hot write path, checked against the threads its lane allows */
		Private::TEntityProducerProxy<EntityType>& TypedProducerProxy();

		/** Non-virtual consumer proxy for the hot read path, created on first use: normally by the type's lane
		 *  reservation or claim (on the producer or consumer thread), else by its consumer. */
		Private::TEntityConsumerProxy<EntityType>& TypedConsumerProxy(uint32 ConsumerTypeId);

		/** The smallest ConsumedTickIndex across the consumer proxies, the watermark: the producer retires every tick
		 *  below it, the newest one aside.
		 *  0 while no proxy exists or one has not collected yet, so nothing is reclaimed before a consumer has read the
		 *  chain. A dropped proxy holds back nothing: with only dropped ones, every tick but the newest retires. Producer
		 *  thread. */
		uint32 GetConsumedTickIndex() const;

		/** Producer proxy that will be used on the producer side */
		Private::TEntityProducerProxy<EntityType> ProducerProxy{*this};

		/** One consumer proxy per consumer type, each interpolating for its own consumer */
		Private::TPublishOncePtr<Private::TEntityConsumerProxy<EntityType>> ConsumerProxies[Private::MaxConsumerTypes];

		/** The slots of ConsumerProxies in use: one past the highest consumer type a proxy was made for. Raised before the proxy
		 *  shows in its slot, so a walk of the slots below it misses no proxy. Few consumer types read a stream, and the
		 *  producer walks them at every seal. */
		std::atomic<uint32> NumProxySlots = 0;
	};

	template<typename EntityType>
	uint32 TEntityStateStream<EntityType>::GetStaticStreamId()
	{
		return GetEntityTypeId<EntityType>();
	}

	template<typename EntityType>
	const TCHAR* TEntityStateStream<EntityType>::GetDebugName() const
	{
		return EntityType::DebugName;
	}

	template<typename EntityType>
	uint32 TEntityStateStream<EntityType>::GetStreamId()
	{
		return Id;
	}

	template<typename EntityType>
	IProducerProxy& TEntityStateStream<EntityType>::GetProducerProxy()
	{
		return ProducerProxy;
	}

	template<typename EntityType>
	IConsumerProxy& TEntityStateStream<EntityType>::GetConsumerProxy(uint32 ConsumerTypeId)
	{
		return TypedConsumerProxy(ConsumerTypeId);
	}

	template<typename EntityType>
	int32 TEntityStateStream<EntityType>::GetSlowestConsumerTypeId() const
	{
		int32 SlowestConsumerTypeId = INDEX_NONE;
		uint32 ConsumedTickIndex = MAX_uint32;
		const uint32 NumSlots = NumProxySlots.load(std::memory_order_acquire);
		for (uint32 ConsumerTypeId = 0; ConsumerTypeId < NumSlots; ++ConsumerTypeId)
		{
			const Private::TEntityConsumerProxy<EntityType>* Proxy = ConsumerProxies[ConsumerTypeId].Get();
			if (Proxy && !Proxy->IsDropped())
			{
				if (Proxy->GetConsumedTickIndex() < ConsumedTickIndex)
				{
					ConsumedTickIndex = Proxy->GetConsumedTickIndex();
					SlowestConsumerTypeId = static_cast<int32>(ConsumerTypeId);
				}
			}
		}
		return SlowestConsumerTypeId;
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityStateStream<EntityType>::AddEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& MakeEntityData, const int32 SourceTypeId,
		const EEntityMobility Mobility)
	{
		MintIdsBatch(EntityIds, EntityIds.Num(), [](const int32 BatchIndex) { return BatchIndex; }, MakeEntityData, SourceTypeId, Mobility);
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TEntityStateStream<EntityType>::AddEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices,
		const FunctionType& MakeEntityData, const int32 SourceTypeId, const EEntityMobility Mobility)
	{
		MintIdsBatch(EntityIds, IdIndices.Num(), [&IdIndices](const int32 BatchIndex) { return IdIndices[BatchIndex]; }, MakeEntityData, SourceTypeId, Mobility);
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityStateStream<EntityType>::ModifyComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& WriteFunction)
	{
		WriteIdsBatch<ComponentType, true /*bInitFromPrevious*/>(EntityIds, EntityIds.Num(), [](const int32 WriteIndex) { return WriteIndex; }, nullptr, WriteFunction);
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityStateStream<EntityType>::ModifyComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices,
		const FunctionType& WriteFunction)
	{
		WriteIdsBatch<ComponentType, true /*bInitFromPrevious*/>(EntityIds, IdIndices.Num(), [&IdIndices](const int32 WriteIndex) { return IdIndices[WriteIndex]; },
			IdIndices.GetData(), WriteFunction);
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityStateStream<EntityType>::OverwriteComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const FunctionType& WriteFunction)
	{
		WriteIdsBatch<ComponentType, false /*bInitFromPrevious*/>(EntityIds, EntityIds.Num(), [](const int32 WriteIndex) { return WriteIndex; }, nullptr, WriteFunction);
	}

	template<typename EntityType>
	template<typename ComponentType, typename FunctionType>
	void TEntityStateStream<EntityType>::OverwriteComponentBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices,
		const FunctionType& WriteFunction)
	{
		WriteIdsBatch<ComponentType, false /*bInitFromPrevious*/>(EntityIds, IdIndices.Num(), [&IdIndices](const int32 WriteIndex) { return IdIndices[WriteIndex]; },
			IdIndices.GetData(), WriteFunction);
	}

	template<typename EntityType>
	void TEntityStateStream<EntityType>::ReleaseEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds)
	{
		ReleaseIdsBatch(EntityIds, EntityIds.Num(), [](const int32 ReleaseIndex) { return ReleaseIndex; });
	}

	template<typename EntityType>
	void TEntityStateStream<EntityType>::ReleaseEntityBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, TConstArrayView<int32> IdIndices)
	{
		ReleaseIdsBatch(EntityIds, IdIndices.Num(), [&IdIndices](const int32 ReleaseIndex) { return IdIndices[ReleaseIndex]; });
	}

	template<typename EntityType>
	template<typename IdIndexFunctionType, typename FunctionType>
	void TEntityStateStream<EntityType>::MintIdsBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumEntities, const IdIndexFunctionType& GetIdIndex,
		const FunctionType& MakeEntityData, const int32 SourceTypeId, const EEntityMobility Mobility)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::AddEntityBatch);
		const FScopedProducerTiming Timing(GetLaneId(), EProducerTimingStep::Write);
		TypedProducerProxy().AddEntityBatch(NumEntities,
			[&MakeEntityData, &GetIdIndex](const int32 BatchIndex)
			{
				return MakeEntityData(GetIdIndex(BatchIndex));
			},
			[&EntityIds, &GetIdIndex](const int32 BatchIndex, const uint32 EntityIndex)
			{
				TStateStreamEntityId<EntityType>& EntityId = EntityIds[GetIdIndex(BatchIndex)];
				checkf(!EntityId.IsValid(), TEXT("%s entity minted into a used id: release it first"), EntityType::DebugName);
				EntityId.Id = EntityIndex + 1;
			},
			SourceTypeId, Mobility);
	}

	template<typename EntityType>
	template<typename ComponentType, bool bInitFromPrevious, typename IdIndexFunctionType, typename FunctionType>
	void TEntityStateStream<EntityType>::WriteIdsBatch(TConstArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumWrites, const IdIndexFunctionType& GetIdIndex,
		const int32* const IdIndices, const FunctionType& WriteFunction)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::WriteComponentBatch);
		const FScopedProducerTiming Timing(GetLaneId(), EProducerTimingStep::Write);
		constexpr int32 IdPrefetchDistance = Private::WritePrefetchDistance;
		const int32 NumPrefetchedIds = IdIndices ? NumWrites - IdPrefetchDistance : 0;
		TypedProducerProxy().template WriteComponentBatch<ComponentType, bInitFromPrevious>(NumWrites,
			[&EntityIds, &GetIdIndex, IdIndices, NumPrefetchedIds](const int32 WriteIndex)
			{
				if (WriteIndex < NumPrefetchedIds)
				{
					FPlatformMisc::Prefetch(EntityIds.GetData() + IdIndices[WriteIndex + IdPrefetchDistance]);
				}
				const TStateStreamEntityId<EntityType>& EntityId = EntityIds[GetIdIndex(WriteIndex)];
				return EntityId.IsValid() ? static_cast<int32>(EntityId.GetEntityIndex()) : INDEX_NONE;
			},
			[&WriteFunction, &GetIdIndex](const int32 WriteIndex, ComponentType& Value)
			{
				WriteFunction(GetIdIndex(WriteIndex), Value);
			});
	}

	template<typename EntityType>
	template<typename IdIndexFunctionType>
	void TEntityStateStream<EntityType>::ReleaseIdsBatch(TArrayView<TStateStreamEntityId<EntityType>> EntityIds, const int32 NumReleases, const IdIndexFunctionType& GetIdIndex)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ReleaseEntityBatch);
		const FScopedProducerTiming Timing(GetLaneId(), EProducerTimingStep::Write);
		TypedProducerProxy().RemoveEntityBatch(NumReleases, [&EntityIds, &GetIdIndex](const int32 ReleaseIndex)
		{
			const TStateStreamEntityId<EntityType>& EntityId = EntityIds[GetIdIndex(ReleaseIndex)];
			return EntityId.IsValid() ? static_cast<int32>(EntityId.GetEntityIndex()) : INDEX_NONE;
		});
		for (int32 ReleaseIndex = 0; ReleaseIndex < NumReleases; ++ReleaseIndex)
		{
			EntityIds[GetIdIndex(ReleaseIndex)].Id = 0;
		}
	}

	template<typename EntityType>
	Private::TEntityProducerProxy<EntityType>& TEntityStateStream<EntityType>::TypedProducerProxy()
	{
		ProducerProxy.CheckProducerThread();
		return ProducerProxy;
	}

	template<typename EntityType>
	Private::TEntityConsumerProxy<EntityType>& TEntityStateStream<EntityType>::TypedConsumerProxy(uint32 ConsumerTypeId)
	{
		check(ConsumerTypeId < Private::MaxConsumerTypes);
		Private::TPublishOncePtr<Private::TEntityConsumerProxy<EntityType>>& ConsumerProxy = ConsumerProxies[ConsumerTypeId];
		if (Private::TEntityConsumerProxy<EntityType>* Proxy = ConsumerProxy.Get())
		{
			return *Proxy;
		}

		// The slots in use cover the proxy before it shows in its slot (see NumProxySlots)
		uint32 NumSlots = NumProxySlots.load(std::memory_order_relaxed);
		while (NumSlots <= ConsumerTypeId && !NumProxySlots.compare_exchange_weak(NumSlots, ConsumerTypeId + 1, std::memory_order_release, std::memory_order_relaxed))
		{
		}
		return *ConsumerProxy.PublishOrGet(MakeUnique<Private::TEntityConsumerProxy<EntityType>>(*this, ConsumerTypeId));
	}

	template<typename EntityType>
	uint32 TEntityStateStream<EntityType>::GetConsumedTickIndex() const
	{
		uint32 ConsumedTickIndex = MAX_uint32;
		bool bHasConsumerProxy = false;
		const uint32 NumSlots = NumProxySlots.load(std::memory_order_acquire);
		for (uint32 ConsumerTypeId = 0; ConsumerTypeId < NumSlots; ++ConsumerTypeId)
		{
			if (const Private::TEntityConsumerProxy<EntityType>* Proxy = ConsumerProxies[ConsumerTypeId].Get())
			{
				bHasConsumerProxy = true;
				if (!Proxy->IsDropped())
				{
					ConsumedTickIndex = FMath::Min(ConsumedTickIndex, Proxy->GetConsumedTickIndex());
				}
			}
		}
		return bHasConsumerProxy ? ConsumedTickIndex : 0;
	}

	template<typename EntityType>
	void TEntityStateStream<EntityType>::AttachConsumerProxy(uint32 ConsumerTypeId)
	{
		TypedConsumerProxy(ConsumerTypeId).AttachProxy();
	}

	template<typename EntityType>
	void TEntityStateStream<EntityType>::DropConsumerProxy(uint32 ConsumerTypeId)
	{
		check(ConsumerTypeId < Private::MaxConsumerTypes);
		if (Private::TEntityConsumerProxy<EntityType>* Proxy = ConsumerProxies[ConsumerTypeId].Get())
		{
			Proxy->DropProxy();
		}
	}
}

// Declares the producer the stream belongs to: only that producer's lane instantiates and ticks it.
// ProducerType is any empty struct (e.g. FGameProducerType in Engine).
#define REGISTER_ENTITY_STATE_STREAM(StreamName, EntityType, ProducerType) \
using F##StreamName##StateStream = UE::StateStream::TEntityStateStream<EntityType>; \
STATESTREAM_CREATOR_INSTANCE(F##StreamName##StateStream, ProducerType) \

#define DECLARE_COMPONENT_INTERPOLATED_MEMBERS(...) \
auto GetInterpolatedMembers() { return std::tie(__VA_ARGS__); } \
auto GetInterpolatedMembers() const { return std::tie(__VA_ARGS__); } \

#define DECLARE_ENTITY_REGISTERED_NAME(EntityName) \
static inline constexpr const TCHAR* DebugName = TEXT(#EntityName); \

/**
 * Declares a protected state stream handle member with public Get<Name>/Has<Name> accessors and a <Name>Type alias, then leaves the class in protected access.
 * DECLARE_STATE_STREAM_HANDLE(EntityType) names it StateStreamHandle (GetStateStreamHandle, HasStateStreamHandle, StateStreamHandleType).
 * DECLARE_STATE_STREAM_HANDLE(EntityType, Name) names it Name, for a class holding more than one handle.
 * EntityType cannot contain a top-level comma.
 */
#define DECLARE_STATE_STREAM_HANDLE(...) UE_APPEND_VA_ARG_COUNT(UE_PRIVATE_DECLARE_STATE_STREAM_HANDLE_, __VA_ARGS__)(__VA_ARGS__)
#define UE_PRIVATE_DECLARE_STATE_STREAM_HANDLE_1(EntityType) UE_PRIVATE_DECLARE_STATE_STREAM_HANDLE_2(EntityType, StateStreamHandle)
#define UE_PRIVATE_DECLARE_STATE_STREAM_HANDLE_2(EntityType, HandleName) \
public:\
using HandleName##Type = UE::StateStream::TStateStreamHandle<EntityType>;\
HandleName##Type& Get##HandleName() { return HandleName; }\
const HandleName##Type& Get##HandleName() const { return HandleName; }\
bool Has##HandleName() const { return HandleName.IsHandleValid(); }\
protected:\
HandleName##Type HandleName;
