// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// HEADER_UNIT_SKIP - Internal to EntityStateStream.h (include that header instead; these siblings rely on its include order)
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// What each tick wrote (FProducerTickUpdates: its entities, and per component written its values by value page), and the tick
// the producer publishes (TProducerPublishedTick).

#include "Containers/Array.h"
#include "Containers/ChunkedBitArray.h"
#include "Containers/Pow2ChunkedArray.h"
#include "CoreTypes.h"
#include "Entity/EntityStreamConstants.h"
#include "StateStreamDefinitions.h"
#include "StateStreamInterface.h"
#include "Templates/Function.h"
#include "Templates/RefCounting.h"
#include "Templates/UniquePtr.h"

#include <atomic>

namespace UE::StateStream::Private
{
	static_assert(FChunkedBitArray::BitsPerWord == ValuePageSize && WordBits == ValuePageSize, "A value page's entities are one word of entity bits");

	/** The ticks that created and deleted an entity, 0 for none */
	struct FEntityLifeTicks
	{
		/** Index of the tick that created the entity */
		uint32 CreationTick = 0;

		/** Index of the tick that deleted the entity, 0 while it lives */
		uint32 DeletionTick = 0;
	};

	/** Per entity, its life ticks: read per entity by the spawns and the close, so its bucket table is inline */
	using FLifeTickArray = FPow2ChunkedArray<FEntityLifeTicks, Pow2BucketCount>;

	/** A user tag triggered on an entity */
	struct FEntityTagEvent
	{
		/** Id from GetTagTypeId */
		int32 TagId = INDEX_NONE;

		/** The entity tagged */
		int32 EntityIndex = INDEX_NONE;
	};

	/** One component in one tick that wrote it, type-erased (see TTickComponentState): the pages the tick wrote, and the values
	 *  theirs replaced. Made as the tick closes. What a consumer reads of it is immutable once published. */
	struct FTickBaseState
	{
		virtual ~FTickBaseState() = default;

		/** Bytes of the entity lists and values */
		virtual uint64 GetAllocatedSize() const = 0;

		/** The values of GetAllocatedSize */
		virtual uint64 GetValueSize() const = 0;

		/** Set in Bits, which covers them, the entities it holds a value of. Single writer of Bits. */
		virtual void OrEntityBits(FChunkedBitArray& Bits) const = 0;

		/** Number of values written */
		int32 NumValues = 0;

		/** Number of entities this tick added the component to: they had no value of it before (see TTickComponentState::FTickValuePage) */
		int32 NumAddedValues = 0;

		/** Number of pages the tick lists: those it wrote, and those it took deleted entities' values out of */
		int32 NumListedPages = 0;

		/** Number of values the close moved to dense blocks, those of the pages written by a few entities, or
		 *  copied out of a block left with an unread value (see CReleasesUnreadValues) */
		int32 NumCloseValues = 0;
	};

	/** What one tick changed */
	struct FProducerTickUpdates
	{
		/** Sizes the component table, so a component's values are found by its type id */
		FProducerTickUpdates();

		/** The tick's state of a component type, or null when the tick did not write it */
		const FTickBaseState* FindComponentValues(const uint32 ComponentTypeId) const;

		/** Bytes allocated for the lists and values */
		STATESTREAM_API uint64 GetAllocatedSize() const;

		/** The part of GetAllocatedSize held per entity: the lists of created, deleted and tagged entities, not the values */
		STATESTREAM_API uint64 GetEntitySize() const;

		/** Whether the tick holds nothing for a consumer to take in: no component's values, no entity created, deleted or
		 *  tagged, no join data. So of a tick that changed nothing, and of one that let go of what it held once every
		 *  consumer applied it (see TEntityProducerProxy::ReleaseTickUpdates). */
		bool HoldsNoUpdates() const;

		/** Whether a consumer proxy may start from the tick (see JoinEntities) */
		bool IsJoinTick() const;

		/** Per component type id up to the highest one the tick closed, its state of the component: null for one it did not
		 *  write. Filled on the producer thread when the tick closes, emptied once every consumer applied the tick (see
		 *  TEntityProducerProxy::ReleaseTickUpdates). */
		TArray<TUniquePtr<FTickBaseState>> TickComponents;

		/** Entities created on the tick, appended lock-free */
		FPow2ChunkedArray<int32> CreatedEntities;

		/** Entities deleted on the tick, appended lock-free */
		FPow2ChunkedArray<int32> DeletedEntities;

		/** User tags triggered on the tick, appended lock-free. A tag triggered twice on an entity is listed twice. */
		FPow2ChunkedArray<FEntityTagEvent> TaggedEntities;

		/** A join tick names every component's values as of the tick, by the component's every page (see
		 *  TTickComponentState::JoinPages), so a consumer proxy may start from it rather than from the stream's first tick
		 *  (see TEntityConsumerProxy::SetPublishedTick): JoinEntities are then the entities live as of the tick, its deletions
		 *  not taken in yet. Null on another tick, and once the tick let go of what it held. */
		TUniquePtr<FChunkedBitArray> JoinEntities;
	};

	/** What a component's close reads of the stream: the entities' life ticks and valid bits, to check the entities its writes
	 *  gave a first value */
	struct FTickCloseContext
	{
		/** The entities' creation and deletion ticks */
		FLifeTickArray& LifeTicks;

		/** The stream's entities: a value stays with its entity until the tick deleting it retires and its index is freed */
		const FChunkedBitArray& ValidEntities;

		/** The closing tick */
		uint32 TickIndex = 0;

		/** Whether an earlier tick deleted entities its retirement did not free yet: else none of the entities is deleted, but
		 *  by the closing tick */
		bool bHasRetainedDeletions = false;

		/** A join tick: it lists the pages of every component holding values (see FProducerTickUpdates::JoinEntities) */
		bool bIsJoinTick = false;

		/** Whether each component closed logs a line (see ShouldLogPageCloses) */
		bool bLogsCloses = false;
	};

	/** State stream tick to store snapshots of the entity components data in time. Published to the
	 *  consumer as its FStateStreamTick base (IProducerProxy::CloseCurrentTick / IConsumerProxy::SetPublishedTick). */
	template<typename EntityType>
	struct TProducerPublishedTick : public FStateStreamTick
	{
		/** What this tick changed */
		FProducerTickUpdates TickUpdates;

		/** Previous state stream tick. Owning, so the producer's newest tick keeps the whole chain alive. */
		TRefCountPtr<TProducerPublishedTick> PreviousTick = nullptr;

		/** Next state stream tick. Not owning, so the chain has no refcount cycle; kept alive by its own successor or the newest tick. */
		TProducerPublishedTick* NextTick = nullptr;
	};

	/** The tick a lerp toward Tick starts from: the newest one before Tick's time. Ticks closed by several seals in
	 *  one frame share a time, so this is not Tick->PreviousTick then. Null when no older time is retained: the walk stops
	 *  at OldestTick, whose PrevTick the producer may be unlinking. Null too for a tick that starts a timeline. */
	template<typename TickType>
	TickType* FindLerpStartTick(TickType* Tick, const TickType* OldestTick);

	/** The tick a frame at Time interpolates toward, from NewestTick back: the newest one the stream had begun to change
	 *  toward by Time (see FStateStreamTick::StartTime), clamped to OldestTick, whose PrevTick the producer may be unlinking.
	 *  The ticks several seals of one frame closed share a time and a start time: the newest of them is found. A frame on a
	 *  tick's time lands on that tick, every value as written, not on the next one at factor 0, where the values that snap
	 *  would already show the next tick's. Never past a tick that starts a timeline: a time before it lands on it. */
	template<typename TickType>
	TickType* FindKeyframeTick(TickType* NewestTick, const TickType* OldestTick, const StateStreamTime Time);

	//~ FProducerTickUpdates

	inline FProducerTickUpdates::FProducerTickUpdates() = default;

	inline bool FProducerTickUpdates::HoldsNoUpdates() const
	{
		return TickComponents.IsEmpty() && CreatedEntities.Num() == 0 && DeletedEntities.Num() == 0 && TaggedEntities.Num() == 0 && !IsJoinTick();
	}

	inline bool FProducerTickUpdates::IsJoinTick() const
	{
		return JoinEntities.IsValid();
	}

	inline const FTickBaseState* FProducerTickUpdates::FindComponentValues(const uint32 ComponentTypeId) const
	{
		return ComponentTypeId < static_cast<uint32>(TickComponents.Num()) ? TickComponents[ComponentTypeId].Get() : nullptr;
	}

	//~ Helpers

	template<typename TickType>
	TickType* FindKeyframeTick(TickType* NewestTick, const TickType* OldestTick, const StateStreamTime Time)
	{
		// Back while the stream had not begun to change toward the tick by Time: the tick before held until the tick's start
		// time. Never back past a tick that starts a timeline: the ticks before it are on the old one.
		TickType* Tick = NewestTick;
		while (Tick != OldestTick && Tick->PreviousTick && !Tick->StartsNewTimeline() && Tick->StartTime >= Time)
		{
			Tick = Tick->PreviousTick.GetReference();
		}
		return Tick;
	}

	template<typename TickType>
	TickType* FindLerpStartTick(TickType* Tick, const TickType* OldestTick)
	{
		// Nothing leads to a tick that starts a timeline, nor to the ticks sharing its time, which share its start time
		if (!Tick || Tick->StartsNewTimeline())
		{
			return nullptr;
		}
		const StateStreamTime TickTime = Tick->TickTime;
		while (Tick != OldestTick && Tick->PreviousTick)
		{
			Tick = Tick->PreviousTick.GetReference();
			if (Tick->TickTime != TickTime)
			{
				return Tick;
			}
		}
		return nullptr;
	}
}
