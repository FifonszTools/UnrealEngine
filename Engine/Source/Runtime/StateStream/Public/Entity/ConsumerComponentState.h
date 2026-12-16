// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// A consumer's state of one component: the snapshot each page shows as of the lerp start (the newest tick applied), and the
// frame's blend of the ticks after the lerp start.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ChunkedBitArray.h"
#include "Containers/ValuePageSnapshot.h"
#include "Entity/EntityTickUpdates.h"
#include "Entity/ProducerComponentState.h"
#include "Entity/TickComponentState.h"
#include "Math/Interval.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StateStreamMath.h"

#include <type_traits>

namespace UE::StateStream::Private
{
	/** What a consumer frame replays of each component */
	struct FConsumerReplayFrame
	{
		/** The ticks this frame applies, shown as written. Min: the one after the last frame's Max, which the consumer's
		 *  oldest retained tick stays on. Max: the lerp start tick, or the interpolated tick when the frame lands on it.
		 *  Empty (Min > Max) when the frame applies no new tick. */
		TInterval<uint32> AppliedRange{0, 0};

		/** The interpolated tick: the ticks after AppliedRange.Max up to it blend from the values as of that one */
		uint32 InterpolatedIndex = 0;

		/** The updates of the frame's ticks, AppliedRange.Min to the interpolated one, one after the other: tick indices are
		 *  consecutive, so a tick is at its index less AppliedRange.Min. Listed again every frame from the consumer's chain
		 *  of ticks, the allocation kept. */
		TArray<const FProducerTickUpdates*> FrameTicks;

		/** The updates of a tick of the frame */
		FORCEINLINE const FProducerTickUpdates& GetTickUpdates(const uint32 TickIndex) const
		{
			return *FrameTicks[static_cast<int32>(TickIndex - AppliedRange.Min)];
		}

		/** How far the blend goes from the lerp start toward the interpolated tick */
		FStateStreamInterpolateContext InterpolateContext;

		/** Bound of the entity indices the ticks name */
		int32 NumEntities = 0;

		/** Entities whose deletion this frame takes in: their final visit shows their value at the lerp start rather than
		 *  a blend. Null when none. */
		const FChunkedBitArray* DeletedEntities = nullptr;

		/** The consumer's live entities, while deleted ones wait to be dropped: those are past their final visit and show
		 *  no component, so the frame leaves out every entity not in it. Null when no deletion waits. */
		const FChunkedBitArray* LiveEntities = nullptr;

		/** Whether the blends let go of the values they hold far beyond their use (see MaxTrimmedSlack): once every
		 *  IdleTrimCycles frames, so they keep the capacity the busiest frame of the period needed */
		bool bTrimSlack = false;

		/** The join tick a joining consumer starts from (see FProducerTickUpdates::JoinEntities), 0 on another frame: applying
		 *  it, every value its pages hold of the live entities JoinedEntities name is valid, and shown as written */
		uint32 JoinTickIndex = 0;
		const FChunkedBitArray* JoinedEntities = nullptr;
	};

	/** A consumer's state of one component, type-erased: TConsumerComponentState. Consumer thread. */
	template<typename EntityType>
	struct TConsumerBaseState
	{
		virtual ~TConsumerBaseState() = default;

		/** Starts a frame, before the frame's ticks are stored: the components created after the last frame's lerp start
		 *  lose their Valid bit */
		virtual void StartConsumerFrame() = 0;

		/** Apply and blend the frame's ticks. Sets ValidBits, and this frame's DirtyBits. */
		virtual void ReplayConsumerFrame(const FConsumerReplayFrame& Frame) = 0;

		/** Everything let go of, as made: the consumer proxy no longer holds back the producer's ticks, nor this state the
		 *  values of the lerp start (see TEntityConsumerProxy::DropProxy) */
		virtual void ResetConsumerState() = 0;

		/** Number of values the consumer holds itself: its blend's. Its start values are shared with the producer's ticks. */
		virtual int32 NumStoredValues() const = 0;

		/** Bytes of the state's lists and blend values: its start values are the producer's */
		virtual uint64 GetAllocatedSize() const = 0;

		/** Clear ValidBits and DirtyBits of the dropped entities, a word of them at a time. Their values go as the producer
		 *  takes them out of their pages. */
		void RemoveDroppedEntities(TConstArrayView<FIndexedBitWord> DroppedWords);

		/** The deleted entities of a word of entity bits had their final visit: they show the component no more */
		void HideDeletedEntities(const int32 WordIndex, const uint64 DeletedBits);

		/** The entities the consumer shows the component of this frame: they had it as of the lerp start, or got it after and
		 *  show it as written. Written by the consumer thread, read by the queries after. */
		FORCEINLINE const FChunkedBitArray& GetValidBits() const
		{
			return ValidBits;
		}

		/** The entities whose shown value changed this frame */
		FORCEINLINE const FChunkedBitArray& GetDirtyBits() const
		{
			return DirtyBits;
		}

		/** GetAllocatedSize as of the last frame the stat was shown (see TEntityConsumerProxy::RefreshDebugData). Any thread. */
		mutable std::atomic<uint64> StatSize = 0;

	protected:
		/** See GetValidBits. Grown with the state's pages. */
		FChunkedBitArray ValidBits;

		/** See GetDirtyBits */
		FChunkedBitArray DirtyBits;
	};

	/** A consumer's state of one component. Per value page, the page's snapshot as of the lerp start (the newest applied tick):
	 *  kept up from the pages each applied tick lists, nothing copied and nothing held. The producer keeps a snapshot until
	 *  the tick that replaced it retires, which is after this consumer applied that tick (see TTickComponentState). And this
	 *  frame's blend over it: per page blended, the blended entities' values, each lerped from its start value toward the
	 *  newest target tick's. A shown value is the blend's, else the start snapshot's. */
	template<typename EntityType, typename ComponentType>
	struct TConsumerComponentState final : public TConsumerBaseState<EntityType>
	{
		using Super = TConsumerBaseState<EntityType>;
		using Super::ValidBits;
		using Super::DirtyBits;
		using FTickComponentState = TTickComponentState<ComponentType>;
		using FTickValuePage = typename FTickComponentState::FTickValuePage;
		using FProducerComponentState = TProducerComponentState<EntityType, ComponentType>;
		using FValuePageSnapshot = TValuePageSnapshot<ComponentType>;
		using FValuePageSource = TValuePageSource<ComponentType>;

		//~ Begin TConsumerBaseState interface
		virtual void StartConsumerFrame() override;
		virtual void ReplayConsumerFrame(const FConsumerReplayFrame& Frame) override;
		virtual void ResetConsumerState() override;
		virtual int32 NumStoredValues() const override;
		virtual uint64 GetAllocatedSize() const override;
		//~ End TConsumerBaseState interface

		/** The value the consumer shows for an entity holding the component. Lock-free: the state only changes during the
		 *  consumer frame's interpolation. */
		const ComponentType& GetShownValue(const int32 EntityIndex) const;

		/** A blending entity shows its newest write this frame, as written, instead of the blend toward it. No change for an entity not
		 *  blending this frame, or for a snapping type (CSnapsValues), which shows its newest write already. Consumer thread, after the
		 *  frame's replay. */
		void SnapBlendValue(const int32 EntityIndex);

		/** Function(int32 EntityIndex, const ComponentType& Value) for the entities of Bits in a page (a word of entity bits), in
		 *  entity order, with the value the consumer shows: the page is looked up once. Lock-free, as GetShownValue. */
		template<typename FunctionType>
		FORCEINLINE void QueryPageValues(const int32 PageIndex, uint64 Bits, const FunctionType& Function) const;

	private:
		/** A page blended this frame: the entities blended, the page as of the lerp start (null when it held no value) and as of
		 *  the newest target tick (the tick is retained for the frame), and the blended entities' values, one after the other
		 *  in entity order. A snapping type (CSnapsValues) has no values: the entities of TargetMask show the target's. */
		struct FBlendValuePage
		{
			int32 PageIndex = 0;
			uint64 BlendMask = 0;
			const FValuePageSnapshot* TargetSnapshot = nullptr;
			ComponentType* PageValues = nullptr;
			uint64 TargetMask = 0;
		};

		/** A frame's blend: the pages it blends, where a page finds its own, and the blended values. Made anew every frame,
		 *  its allocations kept. */
		struct FBlendPageList
		{
			/** Per value page, its place in BlendPages plus one, 0 for a page the frame does not blend */
			TArray<int32> PageSlots;

			/** The pages the frame blends, in the order its target ticks list them */
			TArray<FBlendValuePage> BlendPages;

			/** The frame's blended values, the pages' one after the other. Destroyed as the frame's blend ends, the allocation
			 *  kept; a type keeping its values (CKeepsValueMemory) keeps them constructed instead, and releases their references. */
			TArray<ComponentType> BlendValues;
			int32 NumBlendValues = 0;

			/** The most values a frame blended since the last trim */
			int32 NumPeakValues = 0;
		};

		/** Grow the per-page lists and bits to NumEntities */
		void GrowToEntities(const int32 NumEntities);

		/** The component's state in a tick of the frame, null when the tick did not write it */
		static const FTickComponentState* FindTickState(const FConsumerReplayFrame& Frame, const uint32 TickIndex);

		/** Whether a tick of the frame, applied or blended toward, wrote a value of the component or is the join tick */
		bool HasFramePages(const FConsumerReplayFrame& Frame) const;

		/** No entity shows the component: its pages, values and bits let go of, as a component never consumed */
		void EmptyConsumerState();

		/** The last frame's blend ends: its pages are blended no more, its values are let go of. A frame trimming slack
		 *  (FConsumerReplayFrame::bTrimSlack) lets go too of the values the blend holds far beyond what the busiest frame since
		 *  the last trim used. Its list of pages is not trimmed: a few words per page blended at most, as the per-page lists. */
		void EndFrameBlend(const FConsumerReplayFrame& Frame);

		/** Apply the ticks of the frame's AppliedRange: each page shows the newest snapshot they list of it, as written */
		void ApplyFrameTicks(const FConsumerReplayFrame& Frame);

		/** The components the last frame showed as written (CreatedBits), created after its lerp start, are applied now:
		 *  showing the same write again is no change, unless a tick applied this frame after the last interpolated one wrote it
		 *  again. The blend after shows them anew. */
		void ClearRepeatedDirty(const FConsumerReplayFrame& Frame);

		/** Blend the ticks after AppliedRange.Max up to the interpolated one over the start pages: each entity from its start
		 *  value toward its newest write, the write itself for a component created after the lerp start, the start for a deleted
		 *  entity's final visit */
		void BlendFrameTicks(const FConsumerReplayFrame& Frame);

		/** One blended page of BlendFrameTicks, on its own */
		void BlendValuePage(const FConsumerReplayFrame& Frame, const int32 BlendSlot, const bool bCreatesComponents);

		/** Per value page, of every page the component covers, its snapshot as of the lerp start, null for a page holding no
		 *  value: kept up as the ticks applied list the pages they changed. Not held (see the struct's comment). */
		TArray<const FValuePageSnapshot*> LerpPages;

		/** This frame's blend */
		FBlendPageList FrameBlend;

		/** What an entity with no value shows */
		const ComponentType DefaultValue{};

		/** The entities a frame shows a component created after its lerp start, as written: their Valid bit is cleared at the
		 *  next frame start (as of the lerp start they have no component), the bits kept until its replay's ClearRepeatedDirty */
		FChunkedBitArray CreatedBits;

		/** The interpolated tick of the last frame: the writes up to it were shown already */
		uint32 ShownTick = 0;
	};

	//~ TConsumerBaseState

	template<typename EntityType>
	void TConsumerBaseState<EntityType>::RemoveDroppedEntities(const TConstArrayView<FIndexedBitWord> DroppedWords)
	{
		for (const FIndexedBitWord& Dropped : DroppedWords)
		{
			if (Dropped.WordIndex >= ValidBits.GetNumWords())
			{
				continue;
			}
			ValidBits.ClearWordBitsSingleWriter(Dropped.WordIndex, Dropped.WordBits);
			DirtyBits.ClearWordBitsSingleWriter(Dropped.WordIndex, Dropped.WordBits);
		}
	}

	template<typename EntityType>
	void TConsumerBaseState<EntityType>::HideDeletedEntities(const int32 WordIndex, const uint64 DeletedBits)
	{
		if (WordIndex < ValidBits.GetNumWords())
		{
			ValidBits.ClearWordBitsSingleWriter(WordIndex, DeletedBits);
		}
	}

	//~ TConsumerComponentState

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::StartConsumerFrame()
	{
		// The last frame's created components did not exist as of the lerp start
		CreatedBits.ForEachSetWord([this](const int32 WordIndex, const uint64 Bits)
		{
			ValidBits.ClearWordBitsSingleWriter(WordIndex, Bits);
		});
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::ReplayConsumerFrame(const FConsumerReplayFrame& Frame)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ReplayComponent);
		// A component no entity shows and no tick of the frame wrote holds nothing, until a tick writes it
		if (ValidBits.IsEmpty() && CreatedBits.IsEmpty() && !HasFramePages(Frame))
		{
			if (!LerpPages.IsEmpty())
			{
				EmptyConsumerState();
			}
			ShownTick = Frame.InterpolatedIndex;
			return;
		}
		EndFrameBlend(Frame);
		GrowToEntities(Frame.NumEntities);
		DirtyBits.ClearAllBits();
		ApplyFrameTicks(Frame);
		ClearRepeatedDirty(Frame);
		if (Frame.InterpolatedIndex > Frame.AppliedRange.Max)
		{
			BlendFrameTicks(Frame);
		}
		ShownTick = Frame.InterpolatedIndex;
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::ResetConsumerState()
	{
		// A dropped proxy may wait long for its next consumer: its memory goes too, kept values included
		EmptyConsumerState();
		ShownTick = 0;
	}

	template<typename EntityType, typename ComponentType>
	FORCEINLINE const typename TConsumerComponentState<EntityType, ComponentType>::FTickComponentState* TConsumerComponentState<EntityType, ComponentType>::FindTickState(
		const FConsumerReplayFrame& Frame, const uint32 TickIndex)
	{
		return static_cast<const FTickComponentState*>(Frame.GetTickUpdates(TickIndex).FindComponentValues(FProducerComponentState::TypeId));
	}

	template<typename EntityType, typename ComponentType>
	bool TConsumerComponentState<EntityType, ComponentType>::HasFramePages(const FConsumerReplayFrame& Frame) const
	{
		for (uint32 TickIndex = Frame.AppliedRange.Min; TickIndex <= FMath::Max(Frame.AppliedRange.Max, Frame.InterpolatedIndex); ++TickIndex)
		{
			// A tick that only took deleted entities' values out changes nothing an entity shows. A join tick names the values
			// it did not write by its pages.
			const FTickComponentState* const TickState = FindTickState(Frame, TickIndex);
			if (TickState && (TickState->NumValues > 0 || TickIndex == Frame.JoinTickIndex))
			{
				return true;
			}
		}
		return false;
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::EmptyConsumerState()
	{
		LerpPages.Empty();
		FrameBlend = FBlendPageList();
		ValidBits.EmptyAllBits();
		DirtyBits.EmptyAllBits();
		CreatedBits.EmptyAllBits();
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::EndFrameBlend(const FConsumerReplayFrame& Frame)
	{
		for (const FBlendValuePage& BlendPage : FrameBlend.BlendPages)
		{
			FrameBlend.PageSlots[BlendPage.PageIndex] = 0;
		}
		FrameBlend.BlendPages.Reset();
		if constexpr (CKeepsValueMemory<ComponentType>)
		{
			ReleaseKeptValues(FrameBlend.BlendValues.GetData(), FrameBlend.NumBlendValues);
		}
		else
		{
			FrameBlend.BlendValues.Reset();
		}
		FrameBlend.NumBlendValues = 0;

		// No page is blended from here on
		if (Frame.bTrimSlack)
		{
			if (FrameBlend.BlendValues.Max() > MaxTrimmedSlack * FrameBlend.NumPeakValues)
			{
				FrameBlend.BlendValues.Empty(FrameBlend.NumPeakValues);
			}
			FrameBlend.NumPeakValues = 0;
		}
	}

	template<typename EntityType, typename ComponentType>
	int32 TConsumerComponentState<EntityType, ComponentType>::NumStoredValues() const
	{
		return FrameBlend.NumBlendValues;
	}

	template<typename EntityType, typename ComponentType>
	uint64 TConsumerComponentState<EntityType, ComponentType>::GetAllocatedSize() const
	{
		return sizeof(*this) + LerpPages.GetAllocatedSize() + FrameBlend.PageSlots.GetAllocatedSize() + FrameBlend.BlendPages.GetAllocatedSize()
			+ FrameBlend.BlendValues.GetAllocatedSize() + ValidBits.GetAllocatedSize() + DirtyBits.GetAllocatedSize() + CreatedBits.GetAllocatedSize();
	}

	template<typename EntityType, typename ComponentType>
	const ComponentType& TConsumerComponentState<EntityType, ComponentType>::GetShownValue(const int32 EntityIndex) const
	{
		const int32 PageIndex = EntityIndex >> ValuePageShift;
		const int32 LocalEntity = EntityIndex & (ValuePageSize - 1);
		if (!LerpPages.IsValidIndex(PageIndex))
		{
			return DefaultValue;
		}

		// A blended entity shows the frame's value (a snapping type's: the target snapshot's), any other the start snapshot's
		if (const int32 BlendSlot = FrameBlend.PageSlots.GetData()[PageIndex])
		{
			const FBlendValuePage& BlendPage = FrameBlend.BlendPages.GetData()[BlendSlot - 1];
			if constexpr (CSnapsValues<ComponentType>)
			{
				if ((BlendPage.TargetMask >> LocalEntity) & 1)
				{
					return *BlendPage.TargetSnapshot->FindEntityValue(LocalEntity);
				}
			}
			else if ((BlendPage.BlendMask >> LocalEntity) & 1)
			{
				return BlendPage.PageValues[GetMaskRank(BlendPage.BlendMask, LocalEntity)];
			}
		}
		const FValuePageSnapshot* const StartSnapshot = LerpPages.GetData()[PageIndex];
		return StartSnapshot ? StartSnapshot->GetEntityValue(LocalEntity, DefaultValue) : DefaultValue;
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::SnapBlendValue(const int32 EntityIndex)
	{
		if constexpr (!CSnapsValues<ComponentType>)
		{
			const int32 PageIndex = EntityIndex >> ValuePageShift;
			const int32 LocalEntity = EntityIndex & (ValuePageSize - 1);
			const int32 BlendSlot = FrameBlend.PageSlots.IsValidIndex(PageIndex) ? FrameBlend.PageSlots[PageIndex] : 0;
			if (BlendSlot == 0)
			{
				return;
			}
			const FBlendValuePage& BlendPage = FrameBlend.BlendPages[BlendSlot - 1];
			if ((BlendPage.BlendMask >> LocalEntity) & 1)
			{
				// The blend values are the consumer's own, unlike the start and target values, which the ticks share. An entity
				// dead since its start has no target value, and keeps its blend.
				if (const ComponentType* const Written = BlendPage.TargetSnapshot->FindEntityValue(LocalEntity))
				{
					BlendPage.PageValues[GetMaskRank(BlendPage.BlendMask, LocalEntity)] = *Written;
				}
			}
		}
	}

	template<typename EntityType, typename ComponentType>
	template<typename FunctionType>
	FORCEINLINE void TConsumerComponentState<EntityType, ComponentType>::QueryPageValues(const int32 PageIndex, uint64 Bits, const FunctionType& Function) const
	{
		const int32 PageFirstEntity = PageIndex << ValuePageShift;
		const bool bIsCovered = LerpPages.IsValidIndex(PageIndex);
		const FValuePageSnapshot* const StartSnapshot = bIsCovered ? LerpPages.GetData()[PageIndex] : nullptr;
		const int32 BlendSlot = bIsCovered ? FrameBlend.PageSlots.GetData()[PageIndex] : 0;
		const FBlendValuePage* const BlendPage = BlendSlot ? &FrameBlend.BlendPages.GetData()[BlendSlot - 1] : nullptr;

		// The entities showing the frame's value (a snapping type's: the target snapshot's), the others the start snapshot's.
		// When every entity of the page reads one array at its slot (a page blended whole, or held whole by one sparse block),
		// a loop reads it with no check.
		uint64 BlendMask = 0;
		const ComponentType* AllValues = nullptr;
		if constexpr (CSnapsValues<ComponentType>)
		{
			BlendMask = BlendPage ? BlendPage->TargetMask : 0;
			AllValues = BlendMask == AllPageEntities ? BlendPage->TargetSnapshot->FindWholeValues() : nullptr;
		}
		else
		{
			BlendMask = BlendPage ? BlendPage->BlendMask : 0;
			AllValues = BlendMask == AllPageEntities ? BlendPage->PageValues : nullptr;
		}
		if (BlendMask == 0 && StartSnapshot)
		{
			AllValues = StartSnapshot->FindWholeValues();
		}
		if (AllValues)
		{
			for (; Bits; Bits &= Bits - 1)
			{
				const int32 LocalEntity = static_cast<int32>(FMath::CountTrailingZeros64(Bits));
				Function(PageFirstEntity + LocalEntity, AllValues[LocalEntity]);
			}
			return;
		}

		// The entities of a run most often read one block of a snapshot: its source is looked up once (see
		// TValuePageSnapshot::GetRunValue)
		const uint64 StartMask = StartSnapshot ? StartSnapshot->ValidMask : 0;
		const FValuePageSource* StartSource = nullptr;
		const FValuePageSource* TargetSource = nullptr;
		for (; Bits; Bits &= Bits - 1)
		{
			const int32 LocalEntity = static_cast<int32>(FMath::CountTrailingZeros64(Bits));
			const ComponentType* ShownValue = &DefaultValue;
			if ((BlendMask >> LocalEntity) & 1)
			{
				// A bit of BlendMask comes from the blend page, which holds a value for it, as one of StartMask comes from the
				// start snapshot
				CA_ASSUME(BlendPage != nullptr);
				if constexpr (CSnapsValues<ComponentType>)
				{
					ShownValue = &BlendPage->TargetSnapshot->GetRunValue(LocalEntity, TargetSource);
				}
				else
				{
					CA_ASSUME(BlendPage->PageValues != nullptr);
					ShownValue = &BlendPage->PageValues[GetMaskRank(BlendMask, LocalEntity)];
				}
			}
			else if ((StartMask >> LocalEntity) & 1)
			{
				CA_ASSUME(StartSnapshot != nullptr);
				ShownValue = &StartSnapshot->GetRunValue(LocalEntity, StartSource);
			}
			Function(PageFirstEntity + LocalEntity, *ShownValue);
		}
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::GrowToEntities(const int32 NumEntities)
	{
		const int32 NumPages = (NumEntities + ValuePageSize - 1) >> ValuePageShift;
		const int32 NumCoveredPages = LerpPages.Num();
		if (NumCoveredPages < NumPages)
		{
			// A page covered from now on shows no value until a tick applied lists it: an entity gets its first value, or
			// joins, in a tick applied once its page is covered
			LerpPages.SetNumZeroed(NumPages);
			FrameBlend.PageSlots.SetNumZeroed(NumPages);

			// The bits in whole pages too, which the replay writes a word at a time
			ValidBits.PadToNum(NumPages << ValuePageShift);
			DirtyBits.PadToNum(NumPages << ValuePageShift);
			CreatedBits.PadToNum(NumPages << ValuePageShift);
		}
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::ApplyFrameTicks(const FConsumerReplayFrame& Frame)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ApplyFrameTicks);
		for (uint32 TickIndex = Frame.AppliedRange.Min; TickIndex <= Frame.AppliedRange.Max; ++TickIndex)
		{
			const FTickComponentState* const TickState = FindTickState(Frame, TickIndex);
			if (!TickState)
			{
				continue;
			}

			// A snapping type's write up to the last frame's interpolated tick was shown by its blend already, at the value it shows
			// now: no change. A newer write of the entity in the frame marks it.
			const bool bShownWrites = CSnapsValues<ComponentType> && TickIndex <= ShownTick;
			for (const FTickValuePage& TickPage : TickState->TickPages)
			{
				// The page as of the tick, shown until a newer tick applied lists the page: the producer keeps the snapshot
				// until this consumer applied that one. A page the tick only took values out of may be one of entities deleted
				// before this consumer joined, past its pages.
				if (LerpPages.IsValidIndex(TickPage.PageIndex))
				{
					LerpPages[TickPage.PageIndex] = TickPage.TickSnapshot;
				}
				const uint64 LiveMask = Frame.LiveEntities ? Frame.LiveEntities->GetWordBits(TickPage.PageIndex) : AllPageEntities;
				if (const uint64 AppliedMask = bShownWrites ? 0 : TickPage.WrittenMask & LiveMask)
				{
					DirtyBits.OrWordSingleWriter(TickPage.PageIndex, AppliedMask);
				}

				// Only a value's first write changes whether the entity has the component
				if (const uint64 AddedMask = TickPage.AddedMask & LiveMask)
				{
					ValidBits.OrWordSingleWriter(TickPage.PageIndex, AddedMask);
				}
			}

			// The join tick a consumer starts from names every page of the component: each shows its snapshot as of the tick,
			// and the values of the live entities joined are all valid, and new to it
			if (TickIndex == Frame.JoinTickIndex)
			{
				for (int32 PageIndex = 0; PageIndex < TickState->JoinPages.Num(); ++PageIndex)
				{
					const FValuePageSnapshot* const PageSnapshot = TickState->JoinPages[PageIndex];
					if (!PageSnapshot)
					{
						continue;
					}
					if (LerpPages.IsValidIndex(PageIndex))
					{
						LerpPages[PageIndex] = PageSnapshot;
					}
					const uint64 LiveMask = Frame.LiveEntities ? Frame.LiveEntities->GetWordBits(PageIndex) : AllPageEntities;
					if (const uint64 JoinedMask = PageSnapshot->ValidMask & LiveMask & Frame.JoinedEntities->GetWordBits(PageIndex))
					{
						ValidBits.OrWordSingleWriter(PageIndex, JoinedMask);
						DirtyBits.OrWordSingleWriter(PageIndex, JoinedMask);
					}
				}
			}
		}
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::ClearRepeatedDirty(const FConsumerReplayFrame& Frame)
	{
		const uint32 OlderTickIndex = FMath::Max(Frame.AppliedRange.Min, ShownTick + 1) - 1;
		CreatedBits.ForEachSetWord([this, &Frame, OlderTickIndex](const int32 PageIndex, const uint64 Bits)
		{
			// A word of entity bits is a value page. The ticks applied after the last interpolated one that changed the page say
			// which of its entities they wrote: newest first, until every entity was found written.
			uint64 Unwritten = Bits;
			for (uint32 TickIndex = Frame.AppliedRange.Max; Unwritten && TickIndex > OlderTickIndex; --TickIndex)
			{
				const FTickComponentState* const TickState = FindTickState(Frame, TickIndex);
				if (const FTickValuePage* const TickPage = TickState ? TickState->FindTickPage(PageIndex) : nullptr)
				{
					Unwritten &= ~TickPage->WrittenMask;
				}
			}
			if (Unwritten)
			{
				DirtyBits.ClearWordBitsSingleWriter(PageIndex, Unwritten);
			}
		});
		CreatedBits.ClearAllBits();
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::BlendFrameTicks(const FConsumerReplayFrame& Frame)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::BlendFrameTicks);
		// The ticks after the lerp start holding the component, newest first
		TArray<const FTickComponentState*, TInlineAllocator<8>> TargetTicks;
		TArray<uint32, TInlineAllocator<8>> TargetTickIndices;
		bool bCreatesComponents = false;
		for (uint32 TickIndex = Frame.InterpolatedIndex; TickIndex > Frame.AppliedRange.Max; --TickIndex)
		{
			if (const FTickComponentState* const TickValues = FindTickState(Frame, TickIndex))
			{
				TargetTicks.Add(TickValues);
				TargetTickIndices.Add(TickIndex);
				bCreatesComponents |= TickValues->NumAddedValues > 0;
			}
		}

		// The pages a target tick wrote a live entity of, newest tick first: each entity blends toward its newest write, and is
		// dirty. One with no Valid bit as of the lerp start got its component after it: it shows its newest write, with no
		// blend, which is no change when the last frame showed it already. A snapping type shows its newest write too: no
		// change either when the last frame showed it, but for a deleted entity's final visit, which shows its start.
		for (int32 TargetIndex = 0; TargetIndex < TargetTicks.Num(); ++TargetIndex)
		{
			const bool bShownTick = TargetTickIndices[TargetIndex] <= ShownTick;
			for (const FTickValuePage& TickPage : TargetTicks[TargetIndex]->TickPages)
			{
				const int32 PageIndex = TickPage.PageIndex;
				if (!FrameBlend.PageSlots.IsValidIndex(PageIndex))
				{
					// A page past the consumer's: the tick only took values out of it (see ApplyFrameTicks)
					continue;
				}
				int32& BlendSlot = FrameBlend.PageSlots[PageIndex];
				if (BlendSlot == 0)
				{
					// Its target is the page as of the newest target tick: the snapshot of the first tick listing the page, as
					// the ticks are walked newest first. Also when that tick wrote no live entity of it, which blends none: an
					// older tick's write then blends toward the page as the newer tick left it.
					FBlendValuePage& AddedPage = FrameBlend.BlendPages.AddDefaulted_GetRef();
					AddedPage.PageIndex = PageIndex;
					AddedPage.TargetSnapshot = TickPage.TickSnapshot;
					BlendSlot = FrameBlend.BlendPages.Num();
				}
				const uint64 LiveMask = Frame.LiveEntities ? Frame.LiveEntities->GetWordBits(PageIndex) : AllPageEntities;
				if ((TickPage.WrittenMask & LiveMask) == 0)
				{
					continue;
				}
				FBlendValuePage& BlendPage = FrameBlend.BlendPages[BlendSlot - 1];
				const uint64 NewlyBlended = TickPage.WrittenMask & LiveMask & ~BlendPage.BlendMask;
				if (NewlyBlended == 0)
				{
					continue;
				}
				BlendPage.BlendMask |= NewlyBlended;
				uint64 ChangedMask = NewlyBlended;
				if constexpr (CSnapsValues<ComponentType>)
				{
					if (bShownTick)
					{
						ChangedMask &= Frame.DeletedEntities ? Frame.DeletedEntities->GetWordBits(PageIndex) : 0;
					}
				}
				DirtyBits.OrWordSingleWriter(PageIndex, ChangedMask);
				if (const uint64 Created = bCreatesComponents ? NewlyBlended & ~ValidBits.GetWordBits(PageIndex) : 0)
				{
					CreatedBits.OrWordSingleWriter(PageIndex, Created);
					if (bShownTick)
					{
						DirtyBits.ClearWordBitsSingleWriter(PageIndex, Created);
					}
				}
			}
		}

		const int32 NumBlendPages = FrameBlend.BlendPages.Num();
		if constexpr (CSnapsValues<ComponentType>)
		{
			// A snapping type's value between ticks is its newest write's: shown from the target snapshot, no value copied. A
			// component created after the lerp start shows its write; an entity deleted since, or with no target value, its
			// start.
			for (FBlendValuePage& BlendPage : FrameBlend.BlendPages)
			{
				const uint64 DeletedMask = Frame.DeletedEntities ? Frame.DeletedEntities->GetWordBits(BlendPage.PageIndex) : 0;
				const uint64 CreatedMask = bCreatesComponents ? ~ValidBits.GetWordBits(BlendPage.PageIndex) : 0;
				BlendPage.TargetMask = BlendPage.BlendMask & BlendPage.TargetSnapshot->ValidMask & (~DeletedMask | CreatedMask);
			}
		}
		else
		{
			// Each blended page: the blended entities' values only, one after the other in the frame's values
			for (const FBlendValuePage& BlendPage : FrameBlend.BlendPages)
			{
				FrameBlend.NumBlendValues += static_cast<int32>(FMath::CountBits64(BlendPage.BlendMask));
			}
			FrameBlend.NumPeakValues = FMath::Max(FrameBlend.NumPeakValues, FrameBlend.NumBlendValues);
			if (FrameBlend.BlendValues.Num() < FrameBlend.NumBlendValues)
			{
				// Grown to exactly that: the values of a world blended at once are the largest array of a frame. A value its
				// blend assigns before any read needs no construction when trivially copyable.
				FrameBlend.BlendValues.Reserve(FrameBlend.NumBlendValues);
				if constexpr (std::is_trivially_copyable_v<ComponentType>)
				{
					FrameBlend.BlendValues.SetNumUninitialized(FrameBlend.NumBlendValues, EAllowShrinking::No);
				}
				else
				{
					FrameBlend.BlendValues.SetNum(FrameBlend.NumBlendValues, EAllowShrinking::No);
				}
			}
			ComponentType* NextValues = FrameBlend.BlendValues.GetData();
			for (FBlendValuePage& BlendPage : FrameBlend.BlendPages)
			{
				BlendPage.PageValues = NextValues;
				NextValues += FMath::CountBits64(BlendPage.BlendMask);
			}

			// The pages side by side on workers, given enough values to share out
			ParallelForWork(NumBlendPages, FrameBlend.NumBlendValues, [this, &Frame, bCreatesComponents](const int32 BlendSlot)
			{
				BlendValuePage(Frame, BlendSlot, bCreatesComponents);
			});
		}

		// The components created after the lerp start are Valid this frame, once blended from the lerp start's
		CreatedBits.ForEachSetWord([this](const int32 WordIndex, const uint64 Bits)
		{
			ValidBits.OrWordSingleWriter(WordIndex, Bits);
		});
	}

	template<typename EntityType, typename ComponentType>
	void TConsumerComponentState<EntityType, ComponentType>::BlendValuePage(const FConsumerReplayFrame& Frame, const int32 BlendSlot, const bool bCreatesComponents)
	{
		const FBlendValuePage& BlendPage = FrameBlend.BlendPages[BlendSlot];
		const int32 PageIndex = BlendPage.PageIndex;
		const FValuePageSnapshot* const Start = LerpPages[PageIndex];
		const FValuePageSnapshot& Target = *BlendPage.TargetSnapshot;
		const uint64 ValidMask = ValidBits.GetWordBits(PageIndex);
		const uint64 DeletedMask = Frame.DeletedEntities ? Frame.DeletedEntities->GetWordBits(PageIndex) : 0;
		if (BlendPage.BlendMask == AllPageEntities && DeletedMask == 0 && (!bCreatesComponents || ValidMask == AllPageEntities))
		{
			const ComponentType* const StartValues = Start ? Start->FindWholeValues() : nullptr;
			const ComponentType* const TargetValues = Target.FindWholeValues();
			if (StartValues && TargetValues)
			{
				// The whole page, block to block
				for (int32 LocalEntity = 0; LocalEntity < ValuePageSize; ++LocalEntity)
				{
					StateStreamInterpolate(Frame.InterpolateContext, BlendPage.PageValues[LocalEntity], StartValues[LocalEntity], TargetValues[LocalEntity]);
				}
				return;
			}
		}
		ComponentType* Value = BlendPage.PageValues;
		for (uint64 Bits = BlendPage.BlendMask; Bits; Bits &= Bits - 1, ++Value)
		{
			const int32 LocalEntity = static_cast<int32>(FMath::CountTrailingZeros64(Bits));
			const uint64 EntityBit = 1ull << LocalEntity;
			const ComponentType& StartValue = Start ? Start->GetEntityValue(LocalEntity, DefaultValue) : DefaultValue;

			// An entity dead since has no target value: it keeps its start value
			const ComponentType* const Written = Target.FindEntityValue(LocalEntity);
			const ComponentType& TargetValue = Written ? *Written : StartValue;
			if (bCreatesComponents && (ValidMask & EntityBit) == 0)
			{
				*Value = TargetValue;
			}
			else if (DeletedMask & EntityBit)
			{
				*Value = StartValue;
			}
			else
			{
				StateStreamInterpolate(Frame.InterpolateContext, *Value, StartValue, TargetValue);
			}
		}
	}
}
