// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.

#include "AutoRTFM.h"
#include "Misc/AssertionMacros.h"
#include "StateStreamInterface.h"
#include "StateStreamTypeId.h"
#include "Entity/EntityComponentUtils.h"

#include <type_traits>

namespace UE::StateStream
{
	/** Unowned id of an entity on a state stream, for owners that manage entity lifetime themselves and move their
	 *  storage bitwise (Mass fragments): trivially copyable, no stream reference, nothing released on destruction. The
	 *  caller knows the stream and keeps it alive, and releases its entities before
	 *  dropping their ids: a dropped id leaks its entity. Minted, written and released through the batch functions of
	 *  TEntityStateStream. */
	template<typename EntityType>
	struct TStateStreamEntityId
	{
		/** True once minted, until released */
		bool IsValid() const;

		/** The entity's index in the stream. The id must be valid. */
		uint32 GetEntityIndex() const;

		/** Whether both name the same entity, or are both empty */
		bool operator==(const TStateStreamEntityId& Other) const;

	private:
		template<typename> friend class TEntityStateStream;

		/** Entity index + 1, 0 when none */
		uint32 Id = 0;
	};
	static_assert(std::is_trivially_copyable_v<TStateStreamEntityId<void>>, "Entity ids are moved and copied bitwise (Mass fragments)");

	template<typename EntityType>
	bool TStateStreamEntityId<EntityType>::IsValid() const
	{
		return Id != 0;
	}

	template<typename EntityType>
	uint32 TStateStreamEntityId<EntityType>::GetEntityIndex() const
	{
		return Id - 1;
	}

	template<typename EntityType>
	bool TStateStreamEntityId<EntityType>::operator==(const TStateStreamEntityId& Other) const
	{
		return Id == Other.Id;
	}

	/**
	 * Entity handle to know where the data are stored on a state stream.
	 * From closed (AutoRTFM) code the stream behaves as render commands do, since its locks and atomics are not
	 * transactional: FStateStreamProducer::CreateEntityData reserves the entity at once and publishes it at commit, and an abort removes it,
	 * ReleaseEntityData detaches the handle at once and removes the entity at commit, and the callable writes,
	 * SetComponentData, TriggerTagData and EnqueueQuerySystem run at commit. Their callables must therefore own what
	 * they capture (no references to locals); they write the entity the handle held when they were made. The reads are
	 * open-only.
	 */
	template<typename EntityType>
	struct TStateStreamHandle
	{
		TStateStreamHandle(IStateStream& Owner, const uint32 EntityIndex)
			: OwnerRawPtr(&Owner)
		{
			Owner.AddReference();
			SetEntityIndex(EntityIndex);
		}

		TStateStreamHandle() = default;

		/** Move-only: an entity has exactly one owning handle, so copying would let two owners race to
		 *  release the same entity. Pass by const reference to use an entity; move to transfer ownership. */
		TStateStreamHandle(const TStateStreamHandle&) = delete;
		TStateStreamHandle& operator=(const TStateStreamHandle&) = delete;

		TStateStreamHandle(TStateStreamHandle&& Other)
			: Id(Other.Id)
			, OwnerRawPtr(Other.OwnerRawPtr)
		{
			Other.OwnerRawPtr = nullptr;
			Other.Id = 0;
		}

		/** Assigning over a handle that still owns an entity is the same leak as destroying it: see ReleaseLeakedEntity */
		TStateStreamHandle& operator=(TStateStreamHandle&& Other)
		{
			if (this != &Other)
			{
				ReleaseLeakedEntity();
				ReleaseOwner();
				Id = Other.Id;
				OwnerRawPtr = Other.OwnerRawPtr;
				Other.OwnerRawPtr = nullptr;
				Other.Id = 0;
			}
			return *this;
		}

		/** Destroying a handle that still owns an entity is a leak: see ReleaseLeakedEntity */
		~TStateStreamHandle()
		{
			ReleaseLeakedEntity();
			ReleaseOwner();
		}

		/** True once the handle has been assigned an entity. Says nothing about the stream still being
		 *  alive or the entity still existing on it: see IsEntityValid for that. */
		bool IsHandleValid() const { return Id != 0; }

		/** Entity index + 1, or 0 when unassigned */
		uint32 GetHandleId() const { return Id; }

		/** Get the entity index */
		uint32 GetEntityIndex() const {return GetHandleId()-1;}

		/** Remove the entity from the stream and detach this handle, which ends its ownership */
		void ReleaseEntityData();

		/** Trigger a transient one-shot tag on this entity for the current tick, delivered exactly once
		 *  on the render side (QueryTaggedEntities / ForeachTaggedEntities / Filter::Tagged). */
		template<typename TagType>
		void TriggerTagData() const;

		/** Modify the component in the current tick, from its previous value: ModifyFunction(ComponentType& Value), the type taken from its
		 *  (concrete, never const auto&) first parameter. An invalid handle or inaccessible stream (see GetStateStream) is a no-op. */
		template<typename FunctionType>
		void ModifyComponentData(const FunctionType& ModifyFunction) const;

		/** Like ModifyComponentData but skips copying the previous tick's payload, for components rewritten every tick (bone poses). The
		 *  function must assign every member: a value that needs no construction arrives uninitialized, one declaring bKeepsValues keeps
		 *  its allocations. */
		template<typename FunctionType>
		void OverwriteComponentData(const FunctionType& ModifyFunction) const;

		/** Move a whole component value into the current tick. Rvalues only, so an lvalue is never moved
		 *  from behind the caller's back: pass MoveTemp(Value), or use ModifyComponentData to copy. */
		template<typename ComponentType>
		void SetComponentData(ComponentType&& ComponentData) const;

		/** The component as the producer last wrote it (open tick, else newest closed), or null. Unlike
		 *  ModifyComponentData it neither dirties the component nor adds a value to the tick. The open tick's writes are
		 *  this thread's: another thread's show from the close on. */
		template<typename ComponentType>
		const ComponentType* ReadComponentData() const;

		/** Enqueue a query system to be executed later on, by the consumer of ConsumerType (see GetConsumerTypeId) */
		template<TFixedString PayloadName, typename ConsumerType, typename... AllArgs>
		void EnqueueQuerySystem(AllArgs&&... Args) const;

		/** Check if the open producer tick wrote a component, on whichever thread. Consumer code asks the consumer
		 *  instead: it sees the consumed window, not the tick being built. */
		template<typename ComponentType>
		bool IsComponentDirty() const;

		/** Check if a component is valid in the open producer tick: a first value another thread gave it shows from the close on */
		template<typename ComponentType>
		bool IsComponentValid() const;

		/** Check if an entiy is valid */
		bool IsEntityValid() const;

		/** True once the tick that created the entity closed, which published its creation: a component given from then on reaches the
		 *  consumers in a later tick than the creation. False without an entity or its stream. */
		bool IsEntitySealed() const;

		/** Get the state stream pointer: null when unassigned or when the stream's owner released it
		 *  (handles can outlive their manager at world teardown). */
		TEntityStateStream<EntityType>* GetStateStream() const;
		
	private:
		/** Mints entities from closed code through AdoptOpenEntity and DetachKeepingReference */
		friend class FStateStreamProducer;

		/** Private: only the stream mints entity ids, through the constructor */
		void SetEntityIndex(const uint32 EntityIndex) { Id = EntityIndex+1; }

		/** Takes an entity minted in the open whose stream reference was already taken (see DetachKeepingReference).
		 *  Plain writes only, so that from closed code an abort rolls the handle back. */
		void AdoptOpenEntity(IStateStream& Owner, const uint32 EntityIndex)
		{
			OwnerRawPtr = &Owner;
			SetEntityIndex(EntityIndex);
		}

		/** Forgets the entity and the stream but keeps the stream reference, for the handle adopting them */
		void DetachKeepingReference() { OwnerRawPtr = nullptr; Id = 0; }

		/** From closed (AutoRTFM) code: runs Write(Handle) at commit on the entity this handle holds now, through a handle naming it.
		 *  The entity is still there when the transaction released it too: the release's removal runs at commit after the writes made
		 *  before it (commit handlers run in order), so a created and released entity still carries its proxy. Write captures by value. */
		template<typename FunctionType>
		void DeferClosedWrite(FunctionType&& Write) const
		{
			if (!IsHandleValid())
			{
				return;
			}
			AutoRTFM::OnCommit([EntityStream = OwnerRawPtr, EntityIndex = GetEntityIndex(), Write = Forward<FunctionType>(Write)]() mutable
			{
				if (EntityStream->IsHandleAccessDisabled())
				{
					return;
				}
				// Holds no stream reference: the writing handle, or the release's commit handler, keeps the stream alive until after this.
				TStateStreamHandle CommitHandle;
				CommitHandle.AdoptOpenEntity(*EntityStream, EntityIndex);
				Write(CommitHandle);
				CommitHandle.DetachKeepingReference();
			});
		}

		/** True while the stream is usable. Its memory outlives its owner, which disables handle access at world teardown. */
		bool CanAccessStream() const { return OwnerRawPtr && !OwnerRawPtr->IsHandleAccessDisabled(); }

		/** Drop this handle's reference, which frees a released stream once no handle is left */
		void ReleaseOwner()
		{
			if (OwnerRawPtr)
			{
				OwnerRawPtr->ReleaseReference();
				OwnerRawPtr = nullptr;
			}
		}

		/** Leak backstop: ensures when a live handle is dropped without ReleaseEntityData, then releases the
		 *  entity best effort. */
		void ReleaseLeakedEntity()
		{
			if (IsHandleValid() && CanAccessStream())
			{
				ensureAlwaysMsgf(false,
					TEXT("Entity handle leaked for %s (Id=%u): handle destroyed or overwritten without releasing the entity"),
					EntityType::DebugName, GetHandleId());

				// Virtual on purpose: naming TEntityStateStream in this always-instantiated function would
				// pull the stream template (and its dllimport static init) into modules not linking StateStream.
				OwnerRawPtr->GetProducerProxy().OnRemoveHandle(Id);
			}
		}

		/** Forget the stream without releasing the entity. Private: done by anyone but ReleaseEntityData,
		 *  it leaks the entity with no ensure to flag it. */
		void DetachWithoutRemoving() { ReleaseOwner(); Id = 0; }

		/** Entity index + 1, so that 0 means unassigned */
		uint32 Id = 0;

		/** Stream owning the entity, referenced so it stays in memory while this handle lives */
		IStateStream* OwnerRawPtr = nullptr;

		/** Execute a system function */
		template <typename FunctionType, typename... TupleTypes, uint32... PayloadIndices>
		static void ExecuteSystemFunction(FunctionType&& Function, const TTuple<TupleTypes...>& Tuple, TIntegerSequence<uint32, PayloadIndices...>);
		
		/** Pack variadic args into a component payload and build the system that will be executed at query time */
		template<TFixedString PayloadName, typename ConsumerType, int32 NumArgs, typename TupleType, uint32... PayloadIndices>
		void PackComponentPayload(TupleType&& ArgsTuple, TIntegerSequence<uint32, PayloadIndices...>) const;

		/** Set component data and store a system function to be executed  */
        template<TFixedString TagName, typename ConsumerType, typename ComponentType, typename FunctionType>
        void AddSystemFunction(const ComponentType& ComponentData, FunctionType&& SystemFunction) const;
	};

	template<typename EntityType>
	TEntityStateStream<EntityType>* TStateStreamHandle<EntityType>::GetStateStream() const
	{
		if (CanAccessStream())
		{
			return static_cast<TEntityStateStream<EntityType>*>(OwnerRawPtr);
		}
		return nullptr;
	}

	template<typename EntityType>
	bool TStateStreamHandle<EntityType>::IsEntityValid() const
	{
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			return StateStream->TypedProducerProxy().IsEntityValid(*this);
		}
		return false;
	}

	template<typename EntityType>
	bool TStateStreamHandle<EntityType>::IsEntitySealed() const
	{
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			return StateStream->TypedProducerProxy().IsEntitySealed(*this);
		}
		return false;
	}

	template<typename EntityType>
	void TStateStreamHandle<EntityType>::ReleaseEntityData()
	{
		if (AutoRTFM::IsClosed())
		{
			// The handle detaches now, which an abort rolls back; the entity goes at commit, so an aborted release keeps it.
			if (IsHandleValid())
			{
				AutoRTFM::OnCommit([StateStream = static_cast<TEntityStateStream<EntityType>*>(OwnerRawPtr), EntityIndex = GetEntityIndex()]()
				{
					if (!StateStream->IsHandleAccessDisabled())
					{
						StateStream->TypedProducerProxy().RemoveEntityData(EntityIndex);
					}
					StateStream->ReleaseReference();
				});
			}
			DetachKeepingReference();
			return;
		}

		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			// An open-code release inside a transaction frees the index now, before the transaction's deferred writes run at commit
			// (DeferClosedWrite): they would write a removed entity, or one an open create minted on the recycled index.
			ensureMsgf(!AutoRTFM::IsTransactional(), TEXT("State stream entity %u released from open code inside a transaction"), GetEntityIndex());
			StateStream->TypedProducerProxy().RemoveEntityData(*this);
		}
		// Detach even when the stream died first: the release attempt ends this handle's ownership.
		DetachWithoutRemoving();
	}

	template<typename EntityType>
	template<typename TagType>
	void TStateStreamHandle<EntityType>::TriggerTagData() const
	{
		if (AutoRTFM::IsClosed())
		{
			DeferClosedWrite([](const TStateStreamHandle& CommitHandle) { CommitHandle.template TriggerTagData<TagType>(); });
			return;
		}

		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			StateStream->TypedProducerProxy().template TriggerTagData<TagType>(*this);
		}
	}
	
	template<typename EntityType>
	template<typename ComponentType>
	bool TStateStreamHandle<EntityType>::IsComponentDirty() const
	{
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			return StateStream->TypedProducerProxy().template IsComponentDirty<ComponentType>(*this);
		}
		return false;
	}

	template<typename EntityType>
	template<typename ComponentType>
	bool TStateStreamHandle<EntityType>::IsComponentValid() const
	{
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			return StateStream->TypedProducerProxy().template IsComponentValid<ComponentType>(*this);
		}
		return false;
	}
	
	template<typename EntityType>
	template<typename FunctionType>
	void TStateStreamHandle<EntityType>::ModifyComponentData(const FunctionType& ModifyFunction) const
	{
		if (AutoRTFM::IsClosed())
		{
			DeferClosedWrite([ModifyFunction](const TStateStreamHandle& CommitHandle) { CommitHandle.ModifyComponentData(ModifyFunction); });
			return;
		}

		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			ModifyFunction(StateStream->TypedProducerProxy().template ModifyComponentData<Private::TFirstArgOf<FunctionType>>(*this));
		}
	}

	template<typename EntityType>
	template<typename FunctionType>
	void TStateStreamHandle<EntityType>::OverwriteComponentData(const FunctionType& ModifyFunction) const
	{
		if (AutoRTFM::IsClosed())
		{
			DeferClosedWrite([ModifyFunction](const TStateStreamHandle& CommitHandle) { CommitHandle.OverwriteComponentData(ModifyFunction); });
			return;
		}

		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			ModifyFunction(StateStream->TypedProducerProxy().template OverwriteComponentData<Private::TFirstArgOf<FunctionType>>(*this));
		}
	}

	template<typename EntityType>
	template<typename ComponentType>
	void TStateStreamHandle<EntityType>::SetComponentData(ComponentType&& ComponentData) const
	{
		static_assert(!std::is_lvalue_reference_v<ComponentType>,
			"SetComponentData moves from its argument: pass MoveTemp(Value), or use ModifyComponentData to copy");

		if (AutoRTFM::IsClosed())
		{
			DeferClosedWrite([Value = MoveTemp(ComponentData)](const TStateStreamHandle& CommitHandle) mutable { CommitHandle.SetComponentData(MoveTemp(Value)); });
			return;
		}

		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			StateStream->TypedProducerProxy().template SetComponentData<ComponentType>(*this, MoveTemp(ComponentData));
		}
	}

	template<typename EntityType>
	template<typename ComponentType>
	const ComponentType* TStateStreamHandle<EntityType>::ReadComponentData() const
	{
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			return StateStream->TypedProducerProxy().template ReadComponentData<ComponentType>(*this);
		}
		return nullptr;
	}

	template<typename EntityType>
	template<TFixedString TagName, typename ConsumerType, typename ComponentType, typename FunctionType>
	void TStateStreamHandle<EntityType>::AddSystemFunction(const ComponentType& ComponentData, FunctionType&& SystemFunction) const
	{
		if (AutoRTFM::IsClosed())
		{
			DeferClosedWrite([ComponentData, SystemFunction = Forward<FunctionType>(SystemFunction)](const TStateStreamHandle& CommitHandle) mutable
			{
				CommitHandle.template AddSystemFunction<TagName, ConsumerType>(ComponentData, MoveTemp(SystemFunction));
			});
			return;
		}

		// No stream means no consumer reads it, so the query has nobody to run for.
		if (TEntityStateStream<EntityType>* StateStream = GetStateStream())
		{
			StateStream->TypedProducerProxy().template ModifyComponentData<ComponentType>(*this) = ComponentData;
			StateStream->TypedProducerProxy().template AddSystemFunction<ComponentType,FunctionType>(GetConsumerTypeId<ConsumerType>(), Forward<FunctionType>(SystemFunction));
		}
	}
	
	template<typename EntityType>
	template <typename FunctionType, typename... TupleTypes, uint32... PayloadIndices>
	void TStateStreamHandle<EntityType>::ExecuteSystemFunction(FunctionType&& Function, const TTuple<TupleTypes...>& Tuple, TIntegerSequence<uint32, PayloadIndices...>)
	{
		Function(Tuple.template Get<PayloadIndices>()...);
	}
	
	template<typename EntityType>
	template<TFixedString PayloadName, typename ConsumerType, int32 NumArgs, typename TupleType, uint32... PayloadIndices>
	void TStateStreamHandle<EntityType>::PackComponentPayload(TupleType&& ArgsTuple, TIntegerSequence<uint32, PayloadIndices...>) const
    {
    	// 1. Extract the very last argument (This is the Lambda)
    	auto&& InLambda = ArgsTuple.template Get<NumArgs - 1>();

    	// 2. Deduce the Payload type using the remaining indices
    	using FPayloadType = TComponentPayload<PayloadName, ConsumerType, std::decay_t<decltype(ArgsTuple.template Get<PayloadIndices>())>...>;

    	// 3. Construct the Payload, perfectly forwarding the data arguments
    	FPayloadType PayloadData(Forward<decltype(ArgsTuple.template Get<PayloadIndices>())>(ArgsTuple.template Get<PayloadIndices>())...);

    	// 4. Create the unpacking wrapper lambda
    	auto UnpackingLambda = [UserLambda = Forward<decltype(InLambda)>(InLambda)](const EntityType& EntityData, const FPayloadType& ComponentPayload, const int32 /*EntityIndex*/)
    	{
    		ExecuteSystemFunction([&](const auto&... UnpackedArgs)
    		{
    			UserLambda(EntityData, UnpackedArgs...);
    		}, ComponentPayload.ComponentData, TIntegerSequence<uint32, PayloadIndices...>{});
    	};
    	// 5. Enqueue the render function
    	AddSystemFunction<PayloadName, ConsumerType, FPayloadType>(PayloadData, MoveTemp(UnpackingLambda));
    }

	template<typename EntityType>
	template<TFixedString PayloadName, typename ConsumerType, typename... AllArgs>
	void TStateStreamHandle<EntityType>::EnqueueQuerySystem(AllArgs&&... Args) const
	{
		constexpr int32 NumArgs = sizeof...(AllArgs);
		static_assert(NumArgs > 0, "UpdateGenericPayload requires at least a lambda argument.");

		// Pack everything into a tuple, then pass an integer sequence representing all arguments EXCEPT the last one.
		PackComponentPayload<PayloadName, ConsumerType, NumArgs>(ForwardAsTuple(Forward<AllArgs>(Args)...), TMakeIntegerSequence<uint32, NumArgs - 1>{});
	}
}
