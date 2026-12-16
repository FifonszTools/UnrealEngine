// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// What one tick holds of one component it wrote: the pages it changed, and the snapshots theirs took the place of.

#include "Algo/BinarySearch.h"
#include "Containers/Array.h"
#include "Containers/ValuePageSnapshot.h"
#include "Entity/EntityStreamConstants.h"
#include "Entity/EntityTickUpdates.h"
#include "HAL/PlatformMisc.h"
#include "Math/UnrealMathUtility.h"

namespace UE::StateStream::Private
{
	/** One component in one tick that wrote it: the pages the tick changed, in page order, each with its snapshot as of the
	 *  tick. A tick holds no picture of the pages it did not change: the producer keeps the newest snapshot of every page
	 *  (TProducerComponentState::LastPages) and a consumer the one it shows (TConsumerComponentState::LerpPages), each kept
	 *  up from these lists. But a join tick, which names every page, written or not, for the consumers starting from it.
	 *  A page's snapshot lives from the tick that made it until every consumer applied the tick that replaced it: none shows
	 *  the replaced snapshot from then on. So the tick holds the snapshots its own took the place of, and lets go
	 *  of them once the producer finds every consumer applied it (TEntityProducerProxy::ReleaseTickUpdates), while it may
	 *  stay as its stream's newest tick. A replaced snapshot goes with the blocks the tick's own snapshot of the page did not keep:
	 *  it was the last to name them.
	 *  Filled by the producer as the tick closes, what the consumers read of it immutable once published, destroyed by the
	 *  producer as the tick retires. */
	template<typename ComponentType>
	struct TTickComponentState final : public FTickBaseState
	{
		using FValuePageSnapshot = TValuePageSnapshot<ComponentType>;

		/** A page the tick changed: the entities it wrote (none for a page it only took deleted entities' values out of), those
		 *  given their first value, and the page as of the tick. A consumer applying the tick reads the three one page after the
		 *  other, and no snapshot. */
		struct FTickValuePage
		{
			int32 PageIndex = 0;
			uint64 WrittenMask = 0;
			uint64 AddedMask = 0;
			const FValuePageSnapshot* TickSnapshot = nullptr;
		};

		/** A snapshot the tick's own took the place of, held, and the places of its blocks that the tick's snapshot of the
		 *  page did not keep, a bit per place: discarded with it */
		struct FPastValuePage
		{
			FValuePageSnapshot* PastSnapshot = nullptr;
			uint64 DroppedSources = 0;
		};

		virtual ~TTickComponentState() override;

		//~ Begin FTickBaseState interface
		virtual uint64 GetAllocatedSize() const override;
		virtual uint64 GetValueSize() const override;
		virtual void OrEntityBits(FChunkedBitArray& Bits) const override;
		//~ End FTickBaseState interface

		/** Let go of the snapshots the tick's own took the place of: no consumer shows them once each applied the tick, and
		 *  the producer destroys the tick's state then. Producer thread. */
		void ReleasePastPages();

		/** What the tick lists of a page, when it changed it: else null */
		const FTickValuePage* FindTickPage(const int32 PageIndex) const;

		/** The pages the tick changed, in page order */
		TArray<FTickValuePage> TickPages;

		/** Of a join tick: per value page, its snapshot as of the tick, null for a page holding no value. Not held: a
		 *  snapshot listed lives until every consumer applied the tick that replaces it, and this tick retired by then. */
		TArray<const FValuePageSnapshot*> JoinPages;

		/** The snapshots the tick's own took the place of, in page order: let go of once every consumer applied the tick, with
		 *  the tick at the latest. Producer thread only: no consumer reads it. */
		TArray<FPastValuePage> PastPages;
	};

	//~ TTickComponentState

	template<typename ComponentType>
	TTickComponentState<ComponentType>::~TTickComponentState()
	{
		ReleasePastPages();
	}

	template<typename ComponentType>
	void TTickComponentState<ComponentType>::ReleasePastPages()
	{
		// In page order. Each snapshot is memory of its own, as its blocks are: the snapshot of a page a few ahead is asked
		// for, then the first block it discards, so the waits overlap, as when the pages close (measured: letting go of the
		// 1563 pages a tick written on workers replaced went from 0.087 to 0.051 ms; a tick replacing a few pages pays about
		// 5% for it)
		const int32 NumPastPages = PastPages.Num();
		const FPastValuePage* const DestroyedPages = PastPages.GetData();
		for (int32 PageSlot = 0; PageSlot < NumPastPages; ++PageSlot)
		{
			if (PageSlot + 2 * ClosePrefetchDistance < NumPastPages)
			{
				FPlatformMisc::Prefetch(DestroyedPages[PageSlot + 2 * ClosePrefetchDistance].PastSnapshot);
			}
			if (PageSlot + ClosePrefetchDistance < NumPastPages)
			{
				const FPastValuePage& AheadPage = DestroyedPages[PageSlot + ClosePrefetchDistance];
				if (AheadPage.DroppedSources != 0)
				{
					FPlatformMisc::Prefetch(AheadPage.PastSnapshot->PageSources.GetData()[FMath::CountTrailingZeros64(AheadPage.DroppedSources)].PageBlock);
				}
			}
			DestroyedPages[PageSlot].PastSnapshot->DestroyPageSnapshot(DestroyedPages[PageSlot].DroppedSources);
		}
		PastPages.Empty();
	}

	template<typename ComponentType>
	const typename TTickComponentState<ComponentType>::FTickValuePage* TTickComponentState<ComponentType>::FindTickPage(const int32 PageIndex) const
	{
		const int32 PageSlot = Algo::LowerBoundBy(TickPages, PageIndex, &FTickValuePage::PageIndex);
		return TickPages.IsValidIndex(PageSlot) && TickPages[PageSlot].PageIndex == PageIndex ? &TickPages[PageSlot] : nullptr;
	}

	template<typename ComponentType>
	uint64 TTickComponentState<ComponentType>::GetAllocatedSize() const
	{
		// Its lists and the blocks it wrote: its snapshots are the producer's, or the newer tick's that replaced them
		return sizeof(*this) + TickPages.GetAllocatedSize() + JoinPages.GetAllocatedSize() + PastPages.GetAllocatedSize() + GetValueSize();
	}

	template<typename ComponentType>
	uint64 TTickComponentState<ComponentType>::GetValueSize() const
	{
		uint64 NumBytes = 0;
		for (const FTickValuePage& TickPage : TickPages)
		{
			const TValuePageBlock<ComponentType>* const WrittenBlock = TickPage.TickSnapshot->FindWrittenBlock(TickPage.WrittenMask);
			NumBytes += WrittenBlock ? WrittenBlock->GetAllocatedSize() : 0;
		}
		return NumBytes;
	}

	template<typename ComponentType>
	void TTickComponentState<ComponentType>::OrEntityBits(FChunkedBitArray& Bits) const
	{
		for (const FTickValuePage& TickPage : TickPages)
		{
			if (TickPage.WrittenMask != 0 && TickPage.PageIndex < Bits.GetNumWords())
			{
				Bits.OrWordSingleWriter(TickPage.PageIndex, TickPage.WrittenMask);
			}
		}
	}
}
