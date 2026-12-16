// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StateStream/StateStreamTypes.h"
#include "StateStreamConsumer.h"
#include "StateStreamTypeId.h"

#include <type_traits>

namespace UE::StateStream
{
	namespace Private
	{
		/** True when TEntitySceneDataId names an id type for EntityType. The gate below and TRenderConsumerContext key off this SAME
		 *  trait, so they cannot disagree: an entity type whose context carries its id is gated on having one, and one that cannot is
		 *  visited unconditionally. */
		template<typename EntityType, typename = void>
		struct TBindsSceneData : std::false_type {};

		template<typename EntityType>
		struct TBindsSceneData<EntityType, std::void_t<typename TEntitySceneDataId<EntityType>::Type>> : std::true_type {};
	}

	/** The context render code names in its walks over an entity type with scene data: the core context, plus the scene data the entity is
	 *  bound to, typed as TEntitySceneDataId declares it. Valid in every walk the gate admits only bound entities to; invalid in a created
	 *  walk, where the entity is not bound yet, and in a deleted walk for an entity that never had scene data or left it before its
	 *  deletion was consumed. An entity type without scene data names TEntityConsumerContext. */
	template<typename EntityType>
	struct TRenderConsumerContext : TEntityConsumerContext<EntityType>
	{
		using TEntityConsumerContext<EntityType>::TEntityConsumerContext;

		/** Filled by FRenderStateStreamConsumer::MakeContext */
		typename TEntitySceneDataId<EntityType>::Type SceneDataId = typename TEntitySceneDataId<EntityType>::Type(INDEX_NONE);
	};

	/** Consumer that reads its lanes on the render thread, and owns the binding between an entity and
	 *  the scene-side data allocated for it.
	 *
	 *  Batches are carried over through the render command queue rather than a plain hand-off queue, so
	 *  render work enqueued alongside a tick sees exactly that tick. The binding map (entity index ->
	 *  persistent scene data index) lives here because the entities it keys off are reachable only
	 *  through the lanes this consumer subscribed to. */
	class FRenderStateStreamConsumer
	:	public FStateStreamConsumer
	,	public TEntityConsumerQueries<FRenderStateStreamConsumer>
	{
	public:
		explicit FRenderStateStreamConsumer(TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> InManager)
		:	FStateStreamConsumer(MoveTemp(InManager), UE::StateStream::GetConsumerTypeId<FRenderConsumerType>())
		{
		}
		virtual ~FRenderStateStreamConsumer() override
		{
			Shutdown();
		}

		/** What the render side allocated for one entity. */
		struct FEntityRenderData
		{
			/** Persistent index of the render data, or INDEX_NONE while the entity has none. */
			int32 PersistentIndex = INDEX_NONE;
		};

		//~ Begin FStateStreamConsumer interface
		virtual void PublishProducerTicks(uint32 LaneId, StateStreamTime LaneTime, TArray<FPublishedProducerTick>&& Batch) override;
		//~ End FStateStreamConsumer interface

		/** Makes room for the render data bindings of the entity types EntityTypeIds (GetEntityTypeId), whose streams the scene subscribes to.
		 *  Render thread, outside any scene update: the per-type arrays only grow here, while no scene extension task reads them. */
		void AddRenderEntityTypes(TConstArrayView<int32> EntityTypeIds)
		{
			for (const int32 TypeId : EntityTypeIds)
			{
				if (TypeId >= RenderData.Num())
				{
					RenderData.SetNum(TypeId + 1);
				}
			}
		}

		/** Bind an entity to the render data allocated for it. PersistentIndex may be INDEX_NONE, which
		 *  records the entity as seen but still unbound. */
		template<typename EntityType>
		void AddRenderData(const uint32 EntityIndex, const int32 PersistentIndex = INDEX_NONE);

		/** Unbind an entity. */
		template<typename EntityType>
		void RemoveRenderData(const uint32 EntityIndex);

		/** The context of a walk: a TRenderConsumerContext gets the scene data its entity is bound to */
		template<typename ContextType>
		ContextType MakeContext(const int32 EntityIndex, const bool bIsCreated, const bool bIsDeleted, const bool bIsDirty) const
		{
			ContextType Context(EntityIndex, bIsCreated, bIsDeleted, bIsDirty);
			using EntityType = typename ContextType::FEntityType;
			if constexpr (Private::TBindsSceneData<EntityType>::value)
			{
				if constexpr (std::is_base_of_v<TRenderConsumerContext<EntityType>, ContextType>)
				{
					Context.SceneDataId = typename TEntitySceneDataId<EntityType>::Type(GetRenderIndex<EntityType>(EntityIndex));
				}
			}
			return Context;
		}

		/** The gate TEntityConsumerQueries asks per entity: created walks visit only unbound entities, deleted walks every entity
		 *  (one may have left its scene data before its deletion is consumed: check TRenderConsumerContext::SceneDataId), every other
		 *  walk only bound ones. Entity types without scene data are not gated. */
		template<typename EntityType>
		bool IsQueryValid(const TEntityConsumerContext<EntityType>& Context, const EFilterDataState DataState) const
		{
			if constexpr (Private::TBindsSceneData<EntityType>::value)
			{
				if (DataState == EFilterDataState::Deleted)
				{
					return true;
				}
				const bool bWantsBound = DataState != EFilterDataState::Created;
				return (GetRenderIndex<EntityType>(Context.EntityIndex) != INDEX_NONE) == bWantsBound;
			}
			else
			{
				return true;
			}
		}

	private:
		/** Render index bound to an entity, or INDEX_NONE. Read through TRenderConsumerContext::SceneDataId, typed per entity type. */
		template<typename EntityType>
		int32 GetRenderIndex(const uint32 EntityIndex) const;

		/** Render-side data per entity type, indexed by entity index. One per subscribed entity type (AddRenderEntityTypes), grown only when
		 *  a subscription is claimed: a type binding its first entity never moves another type's array under a scene extension task reading
		 *  it (an annotation task while the first primitives bind). */
		TArray<TArray<FEntityRenderData>> RenderData;
	};

	template<typename EntityType>
	void FRenderStateStreamConsumer::AddRenderData(const uint32 EntityIndex, const int32 PersistentIndex)
	{
		static const int32 TypeId = GetEntityTypeId<EntityType>();
		if (TypeId < 0)
		{
			return;
		}

		checkf(RenderData.IsValidIndex(TypeId), TEXT("Entity type %d binds render data without a subscription (AddStateStreams<EntityType>)"), TypeId);

		RenderData[TypeId].PadToNum(EntityIndex + 1, {INDEX_NONE});
		RenderData[TypeId][EntityIndex] = {PersistentIndex};

		if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
		{
			UE_LOGF(LogStateStream, Log, "[RT][%ls][Entity=%d]-Setting render data | Index=%d | Time=[%f]",
				EntityType::DebugName, EntityIndex, PersistentIndex, static_cast<double>(GetInterpolationTime()));
		}
	}

	template<typename EntityType>
	void FRenderStateStreamConsumer::RemoveRenderData(const uint32 EntityIndex)
	{
		static const int32 TypeId = GetEntityTypeId<EntityType>();
		if (TypeId < 0 || !RenderData.IsValidIndex(TypeId) || !RenderData[TypeId].IsValidIndex(EntityIndex))
		{
			return;
		}

		if (CanDebugStateStream() && CanDebugEntity<EntityType>(EntityIndex))
		{
			UE_LOGF(LogStateStream, Log, "[RT][%ls][Entity=%d]-Clearing render data | Time=[%f]",
				EntityType::DebugName, EntityIndex, static_cast<double>(GetInterpolationTime()));
		}

		RenderData[TypeId][EntityIndex].PersistentIndex = INDEX_NONE;
	}

	template<typename EntityType>
	int32 FRenderStateStreamConsumer::GetRenderIndex(const uint32 EntityIndex) const
	{
		static const int32 TypeId = GetEntityTypeId<EntityType>();
		if (TypeId >= 0 && RenderData.IsValidIndex(TypeId) && RenderData[TypeId].IsValidIndex(EntityIndex))
		{
			return RenderData[TypeId][EntityIndex].PersistentIndex;
		}
		return INDEX_NONE;
	}
}
