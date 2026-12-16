// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// The producer's state of one component: its pages as of the newest closed tick, and per value page the sparse block the
// open tick's writers write in.

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/ChunkedBitArray.h"
#include "Containers/Pow2ChunkedArray.h"
#include "Containers/ValuePageBlock.h"
#include "Containers/ValuePageSnapshot.h"
#include "Entity/EntityComponentUtils.h"
#include "Entity/EntityDataStore.h"
#include "Entity/TickComponentState.h"
#include "HAL/PlatformMisc.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/UniquePtr.h"
#include <atomic>
#include <type_traits>

namespace UE::StateStream::Private
{

	/** Value pages the component's per-page lists grow by, as a shift: a write or a close reaching a new page grows them for
	 *  the pages after it too */
	inline constexpr int32 PageGrowthShift = 6;

	template<typename EntityType>
	struct TConsumerBaseState;

	template<typename EntityType, typename ComponentType>
	struct TConsumerComponentState;

	/** The producer's state of one component, type-erased (see TProducerComponentState). It also makes the consumers' states of
	 *  the component, as only the typed state knows the component type. */
	template<typename EntityType>
	struct TProducerBaseState
	{
		explicit TProducerBaseState(const int32 InByteSize);
		virtual ~TProducerBaseState() = default;

		/** The open tick closes: the pages its writers wrote go to the tick, each as of it, in page order; the entities given a
		 *  first value are checked against CloseContext. Called for the components with pages to visit, and for every one
		 *  on a join tick: a component nothing wrote is left as it is. Producer thread, once the tick's writers are done. */
		virtual void CloseTickValues(FProducerTickUpdates& TickUpdates, const FTickCloseContext& CloseContext) = 0;

		/** The tick deleting entities retires: every consumer dropped them, so they hold no value anymore, and the next close
		 *  takes them out of their pages. Producer thread. */
		virtual void RemoveDeletedValues(const FPow2ChunkedArray<int32>& DeletedEntities) = 0;

		/** A consumer's state of this component */
		virtual TUniquePtr<TConsumerBaseState<EntityType>> MakeConsumerState() const = 0;

		/** A human-readable name of the component type, for debug output */
		virtual const TCHAR* GetDebugName() const = 0;

		/** Bytes of the blocks holding the component's values as of the newest closed tick. A block only an older tick or a
		 *  consumer still names lives on until they let go, uncounted. */
		virtual int64 GetMemorySize() const = 0;

		/** Bytes of the state's lists and bits, and of its free blocks: its values' blocks are GetMemorySize */
		virtual uint64 GetAllocatedSize() const;

		/** Bytes of the blocks a retained tick wrote that the component's newest values read no more: held until the ticks
		 *  and the consumers naming them let go */
		virtual uint64 GetReplacedSize(const FTickBaseState& TickState) const = 0;

		/** The tick deleting the entities closes: their newest values take no more writes. Producer thread, the writers done. */
		void ForgetDeletedValues(const FPow2ChunkedArray<int32>& DeletedEntities);

		/** Bytes of a value, which checks the type of a typed lookup */
		const int32 ByteSize = 0;

		/** The entities holding a newest value of the component: set as the tick of their first write closes, cleared when the
		 *  tick deleting them closes. Producer side. */
		FChunkedBitArray ValueBits;

		/** Number of entities holding a value of the component in a closed tick: counted as the tick of their first value
		 *  closes, until the tick deleting them retires. They are the entities the newest pages hold a value of, those whose
		 *  removal waits for the next close aside: a consumer taking a deletion in shows the deleted entity once more. Producer
		 *  thread. */
		int32 NumStored = 0;
	};

	/**
	 * Producer state of one component. The component's every value as of the newest closed tick: per value page, the page's
	 * newest snapshot (LastPages). The open tick's writers write an entity in its page's sparse block, a slot and a slot state
	 * per entity, which the page's first writer of the tick takes from the component's pool and publishes: every thread writes
	 * the page in that one block, so a modify starts from the tick's earlier write of the entity whichever thread made it. One
	 * entity is written by one thread at a time.
	 * The close visits the pages written, and no other: each gets a new snapshot naming the tick's block for the entities written
	 * and the last snapshot's blocks for the others. No value is copied; a page written by a few entities
	 * (MaxDenseEntities) moves them to a dense block, and its sparse block goes back to the pool. The new snapshot is the page's
	 * newest from then on; the tick lists the pages written, and holds the snapshots theirs replaced until every consumer
	 * applied it (see TTickComponentState). So a close costs what it wrote, whatever the number of pages the component holds. A
	 * tick nothing wrote the component in holds nothing of it.
	 * Only the producer's thread makes and destroys snapshots and blocks: the consumers read them.
	 * A value written over or deleted stays in its block while other entities read that block, unread. Of a type holding
	 * references (CReleasesUnreadValues), it must go with the ticks showing it: the close that leaves a block with such a value
	 * copies the block's values still read to a block of their own, once.
	 */
	template<typename EntityType, typename ComponentType>
	struct TProducerComponentState : public TProducerBaseState<EntityType>
	{
		using Super = TProducerBaseState<EntityType>;
		using Super::ValueBits;
		using Super::NumStored;
		using FTickComponentState = TTickComponentState<ComponentType>;
		using FTickValuePage = typename FTickComponentState::FTickValuePage;
		using FPastValuePage = typename FTickComponentState::FPastValuePage;
		using FValuePageBlock = TValuePageBlock<ComponentType>;
		using FValuePageSource = TValuePageSource<ComponentType>;
		using FValuePageSnapshot = TValuePageSnapshot<ComponentType>;
		using FPageSnapshotPtr = TPageSnapshotPtr<ComponentType>;

		/** Unique id of the component type, indexing the tables of component types */
		static inline const uint32 TypeId = GetComponentTypeId<EntityType, ComponentType>();

		/** InClosingBit: the component type's bit of its proxy (see TEntityProducerProxy::ClosingTypes), which this state raises */
		explicit TProducerComponentState(FSharedWordBit InClosingBit);
		virtual ~TProducerComponentState() override;

		//~ Begin TProducerBaseState interface
		virtual void CloseTickValues(FProducerTickUpdates& TickUpdates, const FTickCloseContext& CloseContext) override;
		virtual void RemoveDeletedValues(const FPow2ChunkedArray<int32>& DeletedEntities) override;
		virtual TUniquePtr<TConsumerBaseState<EntityType>> MakeConsumerState() const override;
		virtual const TCHAR* GetDebugName() const override;
		virtual int64 GetMemorySize() const override;
		virtual uint64 GetAllocatedSize() const override;
		virtual uint64 GetReplacedSize(const FTickBaseState& TickState) const override;
		//~ End TProducerBaseState interface

		//~ Writes, to the entity's value in the open tick. Any thread, one entity written by one thread at a time. A returned
		//~ reference stays valid until the tick closes; that of a dropped write, until the thread's next one. ValidEntities:
		//~ the stream's entities, which a write growing the component's pages checks its entity against.

		/** Write the whole value */
		void SetComponentData(const int32 EntityIndex, ComponentType&& ComponentData, const FChunkedBitArray& ValidEntities);

		/** The value to change, starting from the tick's earlier write of the entity, else from its newest value */
		ComponentType& ModifyComponentData(const int32 EntityIndex, const FChunkedBitArray& ValidEntities);

		/** Like ModifyComponentData for FULL overwrites: a value that needs construction starts from the default on the tick's
		 *  first write of it, rather than from the newest one. The caller must assign every member it reads back. */
		ComponentType& OverwriteComponentData(const int32 EntityIndex, const FChunkedBitArray& ValidEntities);

		/** Writes of NumWrites entities in one go: WriteFunction(WriteIndex, ComponentType& Value) for the entity
		 *  GetEntityIndex(WriteIndex) returns, skipped when it returns INDEX_NONE. The value starts from the previous one
		 *  when bInitFromPrevious. A page's block is looked up once for a run of its entities. */
		template<bool bInitFromPrevious, typename EntityIndexFunctionType, typename WriteFunctionType>
		void WriteProducerComponents(const FChunkedBitArray& ValidEntities, const int32 NumWrites, const EntityIndexFunctionType& GetEntityIndex,
			const WriteFunctionType& WriteFunction);

		//~ Reads

		/** The value the open tick wrote of the entity, whichever thread wrote it, null when it wrote none. Any thread, but
		 *  while another writes that entity. */
		const ComponentType* FindOpenValue(const int32 EntityIndex) const;

		/** The entity's value as of the newest closed tick, null when it holds none. Any thread while a tick is open; the
		 *  producer's between two. */
		const ComponentType* FindNewestValue(const int32 EntityIndex) const;

		/** Sparse blocks free for the next writes: for tests */
		int32 NumFreeBlocks() const;

	private:
		/** The entities' life ticks, looked up a bucket at a time */
		using FLifeTicksCursor = FLifeTickArray::FLastBucketCursor;

		/** A page the close visits: one written, or one an entity deleted since the last close held a value in */
		struct FClosingValuePage
		{
			int32 PageIndex = 0;

			/** The entities whose deletion retired since the last close */
			uint64 RemovedMask = 0;
		};

		/** The sparse block the open tick writes the entity's page in, taken on the page's first write of the tick. Null for an
		 *  index naming no entity of a page no write reached yet: its write is dropped. */
		FValuePageBlock* FindWriteBlock(const int32 EntityIndex, const FChunkedBitArray& ValidEntities);

		/** The page's first write of the tick: a block of the pool published by one compare-exchange, the loser of a race taking
		 *  the winner's */
		FValuePageBlock& ClaimOpenBlock(std::atomic<FValuePageBlock*>& OpenSlot, const int32 PageIndex);

		/** The open blocks grown to the page: under a lock, the slots never moving */
		std::atomic<FValuePageBlock*>& CoverOpenPages(const int32 PageIndex);

		/** The entity's slot of its page's open block, marked written: started from the previous value (bInitFromPrevious) or as
		 *  an overwrite on the tick's first write of it, as it is on a later one */
		template<bool bInitFromPrevious>
		ComponentType& WriteBlockValue(FValuePageBlock& OpenBlock, const int32 EntityIndex);

		template<bool bInitFromPrevious>
		ComponentType& WriteSingleValue(const int32 EntityIndex, const FChunkedBitArray& ValidEntities);

		/** Where a write that must be dropped goes: a value nobody reads, started afresh, of its own per write (no thread-local
		 *  storage, which some platforms' monolithic links reject). It lives until the tick closes. Any thread. */
		ComponentType& GetDroppedValue();

		/** The values of the dropped writes go. Producer thread, the writers done. */
		void FreeDroppedValues();

		/** The first values of a page the close accepts: those of live entities. A write on an entity an earlier tick deleted
		 *  is reported and dropped. */
		uint64 AcceptFirstValues(const int32 PageIndex, const uint64 FirstValues, const FTickCloseContext& CloseContext, FLifeTicksCursor& LifeCursor) const;

		/** A page as of the closing tick: the tick's block for the entities written, the last snapshot's blocks for the others,
		 *  each with the entities still reading it. The snapshot keeps OpenBlock when more than a few entities were written, else the
		 *  written values move to a dense block and OpenBlock is free again. OutNumMoved: the values moved, and those copied
		 *  out of a block left with an unread value (see CReleasesUnreadValues). OutDroppedSources: the places of
		 *  LastSnapshot's blocks the new snapshot does not name, a bit per place, which LastSnapshot discards as it goes. */
		FPageSnapshotPtr MakePageSnapshot(const FValuePageSnapshot* LastSnapshot, FValuePageBlock* OpenBlock, const uint64 WrittenMask,
			const uint64 RemovedMask, int32& OutNumMoved, uint64& OutDroppedSources);

		/** A block of the values the entities of EntityMask still read in SourceBlock, copied: SourceBlock, which holds a value
		 *  no entity reads anymore, goes with the last snapshot naming it */
		FValuePageBlock* CopyReadValues(const FValuePageBlock& SourceBlock, const uint64 EntityMask);

		/** The blocks the writers took for pages claimed first by another thread are free again. Producer thread, the writers
		 *  done. */
		void FreeSpareBlocks();

		/** The tick's state of the component, made on its first close of it */
		FTickComponentState& GetTickState(FProducerTickUpdates& TickUpdates);

		/** A join tick names the component's every page as of the tick, written or not */
		void ListJoinPages(FProducerTickUpdates& TickUpdates);

		/** A page's snapshot as of the newest closed tick, null for a page holding no value */
		const FValuePageSnapshot* FindLastPage(const int32 PageIndex) const;

		/** Per value page, its sparse block of the open tick: null until the page's first write. Every write looks its page up:
		 *  the bucket table is inline. */
		FPow2ChunkedArray<std::atomic<FValuePageBlock*>, Pow2BucketCount> OpenBlocks;

		/** The pages holding an open block, each listed by its first writer of the tick: one atomic add. On cache lines of its
		 *  own: the claims write it while the other threads' writes read the members around it. */
		alignas(PLATFORM_CACHE_LINE_SIZE) FPow2ChunkedArray<int32> ClaimedPages;

		/** The blocks taken for a page another thread claimed first: free again as the tick closes */
		FPow2ChunkedArray<FValuePageBlock*> SpareBlocks;

		/** The values the dropped writes of the open tick went to, one per write: freed as the tick closes */
		FPow2ChunkedArray<ComponentType*> DroppedValues;

		/** Serializes the growth of OpenBlocks */
		alignas(PLATFORM_CACHE_LINE_SIZE) UE::FMutex CoverLock;

		/** The sparse blocks no page holds, with the dense blocks and the snapshots' memory between two uses. Ahead of the lists
		 *  naming snapshots and blocks, which go back to it before it is destroyed. */
		TValueBlockPool<ComponentType> BlockPool;

		/** Per value page, its snapshot as of the newest closed tick, null for a page holding no value: the component's every
		 *  value. Read by the writers; a page's is replaced by the close of a tick that changed it, and the one replaced goes
		 *  to that tick (see TTickComponentState). */
		TArray<FPageSnapshotPtr> LastPages;

		/** Per page (its index and a word of its entities), the entities whose deletion retired since the last close: it takes
		 *  them out of their pages */
		TArray<FIndexedBitWord> RemovedPages;

		/** The pages of the tick being closed, and a bit per page claimed, which puts them in page order, with per word of
		 *  bits the place of its first page among the closing ones: kept for their capacity */
		TArray<FClosingValuePage> ClosingPages;
		TArray<uint64> ClaimedWords;
		TArray<int32> ClaimedStarts;

		/** Raised once the next close has pages of the component to visit: by a tick's first claim of a page, on its thread,
		 *  and by a removal. The proxy closes the components raised, and no other. */
		const FSharedWordBit ClosingBit;
	};

	//~ TProducerBaseState

	template<typename EntityType>
	TProducerBaseState<EntityType>::TProducerBaseState(const int32 InByteSize)
		: ByteSize(InByteSize)
	{
	}

	template<typename EntityType>
	void TProducerBaseState<EntityType>::ForgetDeletedValues(const FPow2ChunkedArray<int32>& DeletedEntities)
	{
		FChunkedBitArray::FBatchedBitClearer ClearedValueBits(ValueBits);
		DeletedEntities.ForEachElement([&ClearedValueBits](const int32 EntityIndex)
		{
			ClearedValueBits.ClearWordBit(EntityIndex);
		});
	}

	template<typename EntityType>
	uint64 TProducerBaseState<EntityType>::GetAllocatedSize() const
	{
		return ValueBits.GetAllocatedSize();
	}

	//~ TProducerComponentState: the tick steps

	template<typename EntityType, typename ComponentType>
	TProducerComponentState<EntityType, ComponentType>::TProducerComponentState(const FSharedWordBit InClosingBit)
		: Super(sizeof(ComponentType))
		, ClosingBit(InClosingBit)
	{
	}

	template<typename EntityType, typename ComponentType>
	TProducerComponentState<EntityType, ComponentType>::~TProducerComponentState()
	{
		// A state destroyed with a tick open: its blocks go back to the pool
		for (uint32 PageIndex = 0; PageIndex < OpenBlocks.Num(); ++PageIndex)
		{
			if (FValuePageBlock* const OpenBlock = OpenBlocks[PageIndex].load(std::memory_order_relaxed))
			{
				BlockPool.FreePageBlock(OpenBlock);
			}
		}
		FreeSpareBlocks();
		FreeDroppedValues();

		// Its values go with it: the ticks let go of the snapshots they replaced before the states go (see
		// TEntityProducerProxy's destructor)
		LastPages.Empty();
	}

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::FreeSpareBlocks()
	{
		if (SpareBlocks.Num() > 0)
		{
			SpareBlocks.ForEachElement([this](FValuePageBlock* const SpareBlock)
			{
				BlockPool.FreePageBlock(SpareBlock);
			});
			SpareBlocks.ResetKeepingCapacity();
		}
	}

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::CloseTickValues(FProducerTickUpdates& TickUpdates, const FTickCloseContext& CloseContext)
	{
		// Producer thread, the writers done
		FreeDroppedValues();
		if (ClaimedPages.Num() == 0 && RemovedPages.IsEmpty())
		{
			// Nothing wrote the component: the tick holds nothing of it. But a join tick, which names its pages as they are.
			if (CloseContext.bIsJoinTick)
			{
				ListJoinPages(TickUpdates);
			}
			return;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::CloseTickValues);

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::ListClosingPages);
			// The pages to visit, in page order: those the writers listed as they claimed them, and those an entity deleted since
			// the last close held a value in. A bit per page puts them in order.
			FreeSpareBlocks();
			ClaimedWords.Reset();
			ClaimedWords.SetNumZeroed((static_cast<int32>(OpenBlocks.Num()) + WordBits - 1) >> WordShift);
			const auto MarkClaimedPage = [this](const int32 PageIndex)
			{
				ClaimedWords[PageIndex >> WordShift] |= 1ull << (PageIndex & (WordBits - 1));
			};
			ClaimedPages.ForEachElement(MarkClaimedPage);
			ClaimedPages.ResetKeepingCapacity();
			for (const FIndexedBitWord& RemovedPage : RemovedPages)
			{
				MarkClaimedPage(RemovedPage.WordIndex);
			}
			ClosingPages.Reset();
			ClaimedStarts.SetNumUninitialized(ClaimedWords.Num(), EAllowShrinking::No);
			for (int32 WordIndex = 0; WordIndex < ClaimedWords.Num(); ++WordIndex)
			{
				ClaimedStarts[WordIndex] = ClosingPages.Num();
				for (uint64 PageBits = ClaimedWords[WordIndex]; PageBits; PageBits &= PageBits - 1)
				{
					ClosingPages.Add(FClosingValuePage{(WordIndex << WordShift) + static_cast<int32>(FMath::CountTrailingZeros64(PageBits))});
				}
			}
			for (const FIndexedBitWord& RemovedPage : RemovedPages)
			{
				// The page's place among the closing pages: its word's first place, and its rank among the word's bits
				const int32 WordIndex = RemovedPage.WordIndex >> WordShift;
				const uint64 LowerPages = (1ull << (RemovedPage.WordIndex & (WordBits - 1))) - 1;
				const int32 ClosingIndex = ClaimedStarts[WordIndex] + static_cast<int32>(FMath::CountBits64(ClaimedWords[WordIndex] & LowerPages));
				checkSlow(ClosingPages[ClosingIndex].PageIndex == RemovedPage.WordIndex);
				ClosingPages[ClosingIndex].RemovedMask |= RemovedPage.WordBits;
			}
			RemovedPages.Reset();
		}

		// The component's pages grown to those written, a run of pages at a time
		const int32 NumCoveredPages = ((ClosingPages.Last().PageIndex >> PageGrowthShift) + 1) << PageGrowthShift;
		if (LastPages.Num() < NumCoveredPages)
		{
			LastPages.SetNum(NumCoveredPages);
		}
		ValueBits.PadToNum(NumCoveredPages << ValuePageShift);

		// Per page: the entities given a first value join ValueBits, a write the page does not accept dropped; then its
		// snapshot as of the tick, the page's newest from then on, which the tick lists. The tick's state of the component is
		// made at the first page it changes.
		FLifeTicksCursor LifeCursor(CloseContext.LifeTicks);
		FTickComponentState* TickState = nullptr;
		int32 NumChangedPages = 0;
		int32 NumWrittenPages = 0;
		int32 NumWrittenValues = 0;
		int32 NumAddedValues = 0;
		int32 NumMovedValues = 0;
		for (int32 ClosingIndex = 0; ClosingIndex < ClosingPages.Num(); ++ClosingIndex)
		{
			const FClosingValuePage& ClosingPage = ClosingPages[ClosingIndex];
			const int32 PageIndex = ClosingPage.PageIndex;

			// A block written on another thread is in that thread's cache: the block of a page a few ahead is asked for now, its
			// header and its slot states, so the waits overlap (measured: the close of 100,000 values written on workers went
			// from 0.33 to 0.18 ms)
			if (ClosingIndex + ClosePrefetchDistance < ClosingPages.Num())
			{
				const std::atomic<FValuePageBlock*>* const AheadSlot = OpenBlocks.GetPtr(static_cast<uint32>(ClosingPages[ClosingIndex + ClosePrefetchDistance].PageIndex));
				if (const FValuePageBlock* const AheadBlock = AheadSlot ? AheadSlot->load(std::memory_order_relaxed) : nullptr)
				{
					FPlatformMisc::Prefetch(AheadBlock);
					FPlatformMisc::Prefetch(AheadBlock, PLATFORM_CACHE_LINE_SIZE);
				}
			}

			// The page's block of the tick, which nothing names yet: the page's snapshot keeps it, or it is free again
			FValuePageBlock* OpenBlock = nullptr;
			if (std::atomic<FValuePageBlock*>* const OpenSlot = OpenBlocks.GetPtr(static_cast<uint32>(PageIndex)))
			{
				OpenBlock = OpenSlot->load(std::memory_order_relaxed);
				OpenSlot->store(nullptr, std::memory_order_relaxed);
			}
			uint64 WrittenMask = OpenBlock ? OpenBlock->ReadWrittenSlots() : 0;
			uint64 AddedMask = 0;
			if (const uint64 FirstValues = WrittenMask & ~ValueBits.GetWordBits(PageIndex))
			{
				AddedMask = AcceptFirstValues(PageIndex, FirstValues, CloseContext, LifeCursor);
				if (const uint64 RejectedMask = FirstValues & ~AddedMask)
				{
					// A dropped write's value goes now: no entity reads it, and the block may be kept for the page's other
					// writes, long after the tick
					WrittenMask &= ~RejectedMask;
					if (OpenBlock)
					{
						OpenBlock->ReleaseSlotValues(RejectedMask);
					}
				}
				if (AddedMask)
				{
					ValueBits.SetWordBits(PageIndex, AddedMask);
					NumAddedValues += static_cast<int32>(FMath::CountBits64(AddedMask));
				}
			}
			FPageSnapshotPtr& LastPage = LastPages.GetData()[PageIndex];
			const FValuePageSnapshot* const LastSnapshot = LastPage.Get();
			const uint64 RemovedMask = ClosingPage.RemovedMask & (LastSnapshot ? LastSnapshot->ValidMask : 0);
			if (WrittenMask == 0 && RemovedMask == 0)
			{
				// Its every write dropped, and nothing to take out: the page stays as it was
				if (OpenBlock)
				{
					BlockPool.FreePageBlock(OpenBlock);
				}
				continue;
			}
			int32 NumMoved = 0;
			uint64 DroppedSources = 0;
			FPageSnapshotPtr TickSnapshot = MakePageSnapshot(LastSnapshot, OpenBlock, WrittenMask, RemovedMask, NumMoved, DroppedSources);

			// The tick lists the page, with room for the pages left to visit: a consumer applying the tick shows its snapshot
			// from then on
			if (!TickState)
			{
				TickState = &GetTickState(TickUpdates);
				TickState->TickPages.Reserve(ClosingPages.Num() - ClosingIndex);
			}
			TickState->TickPages.Add(FTickValuePage{PageIndex, WrittenMask, AddedMask, TickSnapshot.Get()});

			// The snapshot is the page's newest from now on. The one before goes to the tick, which lets go of it once every
			// consumer applied the tick: a consumer shows it until then. It goes with the blocks the new one does not name.
			if (LastPage)
			{
				if (TickState->PastPages.IsEmpty())
				{
					TickState->PastPages.Reserve(ClosingPages.Num() - ClosingIndex);
				}
				TickState->PastPages.Add(FPastValuePage{LastPage.Release(), DroppedSources});
			}
			LastPage = MoveTemp(TickSnapshot);
			++NumChangedPages;
			NumWrittenPages += WrittenMask != 0 ? 1 : 0;
			NumWrittenValues += static_cast<int32>(FMath::CountBits64(WrittenMask));
			NumMovedValues += NumMoved;
		}

		if (TickState)
		{
			TickState->NumValues = NumWrittenValues;
			TickState->NumAddedValues = NumAddedValues;
			TickState->NumListedPages = NumChangedPages;
			TickState->NumCloseValues = NumMovedValues;
			if (CloseContext.bLogsCloses)
			{
				UE_LOGF(LogStateStream, Log, "[%ls][Tick=%u]-Changed pages=%d Written pages=%d Entities written=%d Added=%d Moved=%d",
					GetDebugName(), CloseContext.TickIndex, NumChangedPages, NumWrittenPages, NumWrittenValues, NumAddedValues, NumMovedValues);
			}
		}
		NumStored += NumAddedValues;
		if (CloseContext.bIsJoinTick)
		{
			// A joining consumer starts from the component's every value as of the tick: its every page. The entities deleted
			// since their values were taken in are not among those the tick names as live.
			ListJoinPages(TickUpdates);
		}
	}

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::RemoveDeletedValues(const FPow2ChunkedArray<int32>& DeletedEntities)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::RemoveDeletedValues);
		// Producer thread, between the ticks. The entities hold no value anymore: the next close takes them out of their pages,
		// so a block they alone read is let go of, and a new entity taking an index does not find the old value.
		if (LastPages.IsEmpty())
		{
			return;
		}
		DeletedEntities.ForEachElement([this](const int32 EntityIndex)
		{
			const int32 PageIndex = EntityIndex >> ValuePageShift;
			const uint64 EntityBit = 1ull << (EntityIndex & (ValuePageSize - 1));
			const FValuePageSnapshot* const PageSnapshot = FindLastPage(PageIndex);
			if (!PageSnapshot || (PageSnapshot->ValidMask & EntityBit) == 0)
			{
				return;
			}
			--NumStored;
			if (!RemovedPages.IsEmpty() && RemovedPages.Last().WordIndex == PageIndex)
			{
				RemovedPages.Last().WordBits |= EntityBit;
			}
			else
			{
				RemovedPages.Add(FIndexedBitWord{PageIndex, EntityBit});
			}
		});
		if (!RemovedPages.IsEmpty())
		{
			ClosingBit.RaiseWordBit();
		}
	}

	template<typename EntityType, typename ComponentType>
	TUniquePtr<TConsumerBaseState<EntityType>> TProducerComponentState<EntityType, ComponentType>::MakeConsumerState() const
	{
		return MakeUnique<TConsumerComponentState<EntityType, ComponentType>>();
	}

	template<typename EntityType, typename ComponentType>
	const TCHAR* TProducerComponentState<EntityType, ComponentType>::GetDebugName() const
	{
		return Private::GetDebugName<ComponentType>();
	}

	template<typename EntityType, typename ComponentType>
	int64 TProducerComponentState<EntityType, ComponentType>::GetMemorySize() const
	{
		// A block is named by the snapshots of one page only: each is counted once
		int64 BlockBytes = 0;
		for (const FPageSnapshotPtr& LastPage : LastPages)
		{
			if (!LastPage)
			{
				continue;
			}
			for (const FValuePageSource& PageSource : LastPage->PageSources)
			{
				BlockBytes += PageSource.PageBlock ? static_cast<int64>(PageSource.PageBlock->GetAllocatedSize()) : 0;
			}
		}
		return BlockBytes;
	}

	template<typename EntityType, typename ComponentType>
	uint64 TProducerComponentState<EntityType, ComponentType>::GetAllocatedSize() const
	{
		uint64 NumBytes = sizeof(*this) + Super::GetAllocatedSize() + OpenBlocks.GetAllocatedSize() + ClaimedPages.GetAllocatedSize() + ClaimedStarts.GetAllocatedSize() + ClaimedWords.GetAllocatedSize()
			+ RemovedPages.GetAllocatedSize() + ClosingPages.GetAllocatedSize() + BlockPool.GetAllocatedSize() + LastPages.GetAllocatedSize()
			+ DroppedValues.GetAllocatedSize() + static_cast<uint64>(DroppedValues.Num()) * sizeof(ComponentType);
		for (const FPageSnapshotPtr& LastPage : LastPages)
		{
			NumBytes += LastPage ? LastPage->GetAllocatedSize() : 0;
		}
		return NumBytes;
	}

	template<typename EntityType, typename ComponentType>
	uint64 TProducerComponentState<EntityType, ComponentType>::GetReplacedSize(const FTickBaseState& TickState) const
	{
		uint64 NumBytes = 0;
		for (const FTickValuePage& TickPage : static_cast<const FTickComponentState&>(TickState).TickPages)
		{
			const FValuePageBlock* const WrittenBlock = TickPage.TickSnapshot->FindWrittenBlock(TickPage.WrittenMask);
			const FValuePageSnapshot* const LastSnapshot = FindLastPage(TickPage.PageIndex);
			const bool bIsRead = LastSnapshot && LastSnapshot->PageSources.ContainsByPredicate([WrittenBlock](const FValuePageSource& PageSource)
			{
				return PageSource.PageBlock == WrittenBlock;
			});
			NumBytes += (bIsRead || !WrittenBlock) ? 0 : WrittenBlock->GetAllocatedSize();
		}
		return NumBytes;
	}

	template<typename EntityType, typename ComponentType>
	int32 TProducerComponentState<EntityType, ComponentType>::NumFreeBlocks() const
	{
		return BlockPool.GetNumFree();
	}

	template<typename EntityType, typename ComponentType>
	typename TProducerComponentState<EntityType, ComponentType>::FTickComponentState& TProducerComponentState<EntityType, ComponentType>::GetTickState(
		FProducerTickUpdates& TickUpdates)
	{
		if (TickUpdates.TickComponents.Num() <= static_cast<int32>(TypeId))
		{
			TickUpdates.TickComponents.SetNum(static_cast<int32>(TypeId) + 1);
		}
		TUniquePtr<FTickBaseState>& TickState = TickUpdates.TickComponents[TypeId];
		if (!TickState)
		{
			TickState = MakeUnique<FTickComponentState>();
		}
		return static_cast<FTickComponentState&>(*TickState);
	}

	template<typename EntityType, typename ComponentType>
	uint64 TProducerComponentState<EntityType, ComponentType>::AcceptFirstValues(const int32 PageIndex, const uint64 FirstValues, const FTickCloseContext& CloseContext,
		FLifeTicksCursor& LifeCursor) const
	{
		// A live entity's life ticks are covered since its creation. One deleted by an earlier tick is reported.
		uint64 Accepted = FirstValues & CloseContext.ValidEntities.GetWordBits(PageIndex);
		for (uint64 Bits = CloseContext.bHasRetainedDeletions ? Accepted : 0; Bits; Bits &= Bits - 1)
		{
			const int32 EntityIndex = (PageIndex << ValuePageShift) + static_cast<int32>(FMath::CountTrailingZeros64(Bits));
			const uint32 DeletionTick = LifeCursor[static_cast<uint32>(EntityIndex)].DeletionTick;
			if (!ensureMsgf(DeletionTick == 0 || DeletionTick == CloseContext.TickIndex, TEXT("%s written on entity %d deleted by tick %u: the write is dropped"),
				GetDebugName(), EntityIndex, DeletionTick))
			{
				Accepted &= ~(1ull << (EntityIndex & (ValuePageSize - 1)));
			}
		}
		return Accepted;
	}

	template<typename EntityType, typename ComponentType>
	typename TProducerComponentState<EntityType, ComponentType>::FPageSnapshotPtr TProducerComponentState<EntityType, ComponentType>::MakePageSnapshot(
		const FValuePageSnapshot* const LastSnapshot, FValuePageBlock* const OpenBlock, const uint64 WrittenMask, const uint64 RemovedMask, int32& OutNumMoved,
		uint64& OutDroppedSources)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::MakePageSnapshot);

		// The block of the entities written: the sparse block as it is for more than a few of them, or a type whose values keep their
		// memory; else a dense block the values move to, the sparse one free again for the next page claimed
		FValuePageBlock* WrittenBlock = nullptr;
		OutNumMoved = 0;
		OutDroppedSources = 0;
		if (WrittenMask != 0)
		{
			const int32 NumWritten = static_cast<int32>(FMath::CountBits64(WrittenMask));
			if (NumWritten > MaxDenseEntities || CKeepsValueMemory<ComponentType>)
			{
				OpenBlock->EntityMask = WrittenMask;
				WrittenBlock = OpenBlock;
			}
			else
			{
				WrittenBlock = BlockPool.TakeDenseBlock(WrittenMask);
				ComponentType* const SparseValues = OpenBlock->GetBlockValues();
				ComponentType* DenseValue = WrittenBlock->GetBlockValues();
				for (uint64 Written = WrittenMask; Written; Written &= Written - 1, ++DenseValue)
				{
					new (DenseValue) ComponentType(MoveTemp(SparseValues[FMath::CountTrailingZeros64(Written)]));
				}
				OutNumMoved = NumWritten;
				BlockPool.FreePageBlock(OpenBlock);
			}
		}
		else if (OpenBlock)
		{
			// Its every write dropped
			BlockPool.FreePageBlock(OpenBlock);
		}

		FPageSnapshotPtr NewSnapshot = FValuePageSnapshot::MakePooledSnapshot(BlockPool);
		const uint64 LastValid = LastSnapshot ? LastSnapshot->ValidMask & ~RemovedMask : 0;

		// The last snapshot's blocks keep their place, each with the unwritten entities still reading it, and the tick's block
		// takes the first place left with no entity
		if (LastSnapshot)
		{
			OutDroppedSources = NewSnapshot->CopyKeptSources(*LastSnapshot, LastValid & ~WrittenMask);
			if constexpr (CReleasesUnreadValues<ComponentType>)
			{
				// A block holding a value written over or deleted: the values still read get a block of their own, at the same
				// place, so the unread one is let go of once the ticks showing it retire. The copy happens once: the new block
				// holds read values only. The last snapshot is the last to name the block left behind.
				for (int32 SourceIndex = 0; SourceIndex < NewSnapshot->PageSources.Num(); ++SourceIndex)
				{
					FValuePageSource& KeptSource = NewSnapshot->PageSources[SourceIndex];
					if (KeptSource.EntityMask != 0 && KeptSource.EntityMask != KeptSource.PageBlock->EntityMask)
					{
						OutNumMoved += static_cast<int32>(FMath::CountBits64(KeptSource.EntityMask));
						KeptSource = FValuePageSource(CopyReadValues(*KeptSource.PageBlock, KeptSource.EntityMask), KeptSource.EntityMask);
						OutDroppedSources |= 1ull << SourceIndex;
					}
				}
			}
		}
		if (WrittenBlock)
		{
			NewSnapshot->AddPageSource(FValuePageSource(WrittenBlock, WrittenMask));
		}
		return NewSnapshot;
	}

	template<typename EntityType, typename ComponentType>
	typename TProducerComponentState<EntityType, ComponentType>::FValuePageBlock* TProducerComponentState<EntityType, ComponentType>::CopyReadValues(
		const FValuePageBlock& SourceBlock, const uint64 EntityMask)
	{
		if constexpr (CKeepsValueMemory<ComponentType>)
		{
			// A sparse block of the pool: its values, assigned, get their memory back
			FValuePageBlock* const SparseBlock = BlockPool.TakeFreeBlock();
			SparseBlock->EntityMask = EntityMask;
			for (uint64 Entities = EntityMask; Entities; Entities &= Entities - 1)
			{
				const int32 LocalEntity = static_cast<int32>(FMath::CountTrailingZeros64(Entities));
				SparseBlock->GetBlockValues()[LocalEntity] = SourceBlock.GetEntityValue(LocalEntity);
				SparseBlock->GetSlotStates()[LocalEntity] = EValueSlotState::Written;
			}
			return SparseBlock;
		}
		else
		{
			FValuePageBlock* const DenseBlock = BlockPool.TakeDenseBlock(EntityMask);
			ComponentType* DenseValue = DenseBlock->GetBlockValues();
			for (uint64 Entities = EntityMask; Entities; Entities &= Entities - 1, ++DenseValue)
			{
				new (DenseValue) ComponentType(SourceBlock.GetEntityValue(static_cast<int32>(FMath::CountTrailingZeros64(Entities))));
			}
			return DenseBlock;
		}
	}

	//~ TProducerComponentState: writes

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::SetComponentData(const int32 EntityIndex, ComponentType&& ComponentData, const FChunkedBitArray& ValidEntities)
	{
		WriteSingleValue<false /*bInitFromPrevious*/>(EntityIndex, ValidEntities) = MoveTemp(ComponentData);
	}

	template<typename EntityType, typename ComponentType>
	ComponentType& TProducerComponentState<EntityType, ComponentType>::ModifyComponentData(const int32 EntityIndex, const FChunkedBitArray& ValidEntities)
	{
		return WriteSingleValue<true /*bInitFromPrevious*/>(EntityIndex, ValidEntities);
	}

	template<typename EntityType, typename ComponentType>
	ComponentType& TProducerComponentState<EntityType, ComponentType>::OverwriteComponentData(const int32 EntityIndex, const FChunkedBitArray& ValidEntities)
	{
		return WriteSingleValue<false /*bInitFromPrevious*/>(EntityIndex, ValidEntities);
	}

	template<typename EntityType, typename ComponentType>
	template<bool bInitFromPrevious, typename EntityIndexFunctionType, typename WriteFunctionType>
	void TProducerComponentState<EntityType, ComponentType>::WriteProducerComponents(const FChunkedBitArray& ValidEntities, const int32 NumWrites,
		const EntityIndexFunctionType& GetEntityIndex, const WriteFunctionType& WriteFunction)
	{
		FValuePageBlock* OpenBlock = nullptr;
		int32 OpenPage = INDEX_NONE;
		for (int32 WriteIndex = 0; WriteIndex < NumWrites; ++WriteIndex)
		{
			const int32 EntityIndex = GetEntityIndex(WriteIndex);
			if (EntityIndex == INDEX_NONE)
			{
				continue;
			}
			if ((EntityIndex >> ValuePageShift) != OpenPage)
			{
				OpenBlock = FindWriteBlock(EntityIndex, ValidEntities);

				// A page no write reached yet is looked up again by the next write, whose entity may be valid
				OpenPage = OpenBlock ? EntityIndex >> ValuePageShift : INDEX_NONE;
			}
			if (!OpenBlock)
			{
				// A value nobody reads, destroyed as the write returns
				ComponentType DroppedValue{};
				WriteFunction(WriteIndex, DroppedValue);
				continue;
			}
			WriteFunction(WriteIndex, WriteBlockValue<bInitFromPrevious>(*OpenBlock, EntityIndex));
		}
	}

	template<typename EntityType, typename ComponentType>
	template<bool bInitFromPrevious>
	FORCEINLINE ComponentType& TProducerComponentState<EntityType, ComponentType>::WriteSingleValue(const int32 EntityIndex, const FChunkedBitArray& ValidEntities)
	{
		FValuePageBlock* const OpenBlock = FindWriteBlock(EntityIndex, ValidEntities);
		return OpenBlock ? WriteBlockValue<bInitFromPrevious>(*OpenBlock, EntityIndex) : GetDroppedValue();
	}

	template<typename EntityType, typename ComponentType>
	FORCEINLINE typename TProducerComponentState<EntityType, ComponentType>::FValuePageBlock* TProducerComponentState<EntityType, ComponentType>::FindWriteBlock(
		const int32 EntityIndex, const FChunkedBitArray& ValidEntities)
	{
		const int32 PageIndex = EntityIndex >> ValuePageShift;
		std::atomic<FValuePageBlock*>* OpenSlot = OpenBlocks.GetPtr(static_cast<uint32>(PageIndex));
		if (UNLIKELY(!OpenSlot))
		{
			// No write reached the page yet: the entity is checked before the pages grow to it
			if (!ValidEntities.IsSet(EntityIndex))
			{
				return nullptr;
			}
			OpenSlot = &CoverOpenPages(PageIndex);
		}
		FValuePageBlock* const OpenBlock = OpenSlot->load(std::memory_order_acquire);
		return OpenBlock ? OpenBlock : &ClaimOpenBlock(*OpenSlot, PageIndex);
	}

	template<typename EntityType, typename ComponentType>
	FORCENOINLINE typename TProducerComponentState<EntityType, ComponentType>::FValuePageBlock& TProducerComponentState<EntityType, ComponentType>::ClaimOpenBlock(
		std::atomic<FValuePageBlock*>& OpenSlot, const int32 PageIndex)
	{
		FValuePageBlock* const NewBlock = BlockPool.TakeFreeBlock();
		FValuePageBlock* OpenBlock = nullptr;
		if (OpenSlot.compare_exchange_strong(OpenBlock, NewBlock, std::memory_order_acq_rel))
		{
			// The close hands it to the page's snapshot, or frees it
			ClaimedPages.Add(PageIndex);
			ClosingBit.RaiseWordBit();
			return *NewBlock;
		}

		// Another thread claimed the page first: only the producer's thread frees a block, as the tick closes
		SpareBlocks.Add(NewBlock);
		return *OpenBlock;
	}

	template<typename EntityType, typename ComponentType>
	FORCENOINLINE std::atomic<typename TProducerComponentState<EntityType, ComponentType>::FValuePageBlock*>& TProducerComponentState<EntityType, ComponentType>::CoverOpenPages(
		const int32 PageIndex)
	{
		UE::TUniqueLock Lock(CoverLock);
		if (static_cast<uint32>(PageIndex) >= OpenBlocks.Num())
		{
			// A run of pages at a time
			const int32 NumPages = ((PageIndex >> PageGrowthShift) + 1) << PageGrowthShift;
			OpenBlocks.GrowToNumConstructed(static_cast<uint32>(NumPages), static_cast<FValuePageBlock*>(nullptr));
		}
		return OpenBlocks[static_cast<uint32>(PageIndex)];
	}

	template<typename EntityType, typename ComponentType>
	template<bool bInitFromPrevious>
	FORCEINLINE ComponentType& TProducerComponentState<EntityType, ComponentType>::WriteBlockValue(FValuePageBlock& OpenBlock, const int32 EntityIndex)
	{
		const int32 LocalEntity = EntityIndex & (ValuePageSize - 1);
		ComponentType& SlotValue = OpenBlock.GetBlockValues()[LocalEntity];
		EValueSlotState& SlotState = OpenBlock.GetSlotStates()[LocalEntity];
		if (SlotState == EValueSlotState::Written)
		{
			// The tick's earlier write of the entity, this thread's or another's in an earlier pass
			return SlotValue;
		}
		SlotState = EValueSlotState::Written;

		// A modify starts from the newest value, the default for a first value: an entity an earlier tick deleted has none, nor
		// has the new entity that took its index. An overwrite of a value that needs construction starts from the default, not
		// what the slot held before; of a trivially copyable one, or of a type keeping its values' memory (CKeepsValueMemory), as
		// the slot holds it: the caller assigns it whole.
		if constexpr (bInitFromPrevious)
		{
			const bool bHasValue = (ValueBits.GetWordBits(EntityIndex >> ValuePageShift) >> LocalEntity) & 1;
			const ComponentType* const Previous = bHasValue ? FindNewestValue(EntityIndex) : nullptr;
			SlotValue = Previous ? *Previous : ComponentType();
		}
		else if constexpr (!std::is_trivially_copyable_v<ComponentType> && !CKeepsValueMemory<ComponentType>)
		{
			SlotValue = ComponentType();
		}
		return SlotValue;
	}

	template<typename EntityType, typename ComponentType>
	ComponentType& TProducerComponentState<EntityType, ComponentType>::GetDroppedValue()
	{
		// A value of its own, which no other writer shares: the close of the tick frees it, so it raises the component
		ComponentType* const DroppedValue = new ComponentType();
		DroppedValues.Add(DroppedValue);
		ClosingBit.RaiseWordBit();
		return *DroppedValue;
	}

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::FreeDroppedValues()
	{
		if (DroppedValues.Num() > 0)
		{
			DroppedValues.ForEachElement([](ComponentType* const DroppedValue)
			{
				delete DroppedValue;
			});
			DroppedValues.ResetKeepingCapacity();
		}
	}

	template<typename EntityType, typename ComponentType>
	void TProducerComponentState<EntityType, ComponentType>::ListJoinPages(FProducerTickUpdates& TickUpdates)
	{
		if (LastPages.IsEmpty())
		{
			return;
		}

		// Not held: a snapshot listed lives until every consumer applied the tick that replaces it, and this tick retired
		// by then
		FTickComponentState& TickState = GetTickState(TickUpdates);
		TickState.JoinPages.SetNumUninitialized(LastPages.Num());
		for (int32 PageIndex = 0; PageIndex < LastPages.Num(); ++PageIndex)
		{
			TickState.JoinPages[PageIndex] = LastPages[PageIndex].Get();
		}
	}

	//~ TProducerComponentState: reads

	template<typename EntityType, typename ComponentType>
	FORCEINLINE const typename TProducerComponentState<EntityType, ComponentType>::FValuePageSnapshot* TProducerComponentState<EntityType, ComponentType>::FindLastPage(
		const int32 PageIndex) const
	{
		return LastPages.IsValidIndex(PageIndex) ? LastPages.GetData()[PageIndex].Get() : nullptr;
	}

	template<typename EntityType, typename ComponentType>
	FORCEINLINE const ComponentType* TProducerComponentState<EntityType, ComponentType>::FindNewestValue(const int32 EntityIndex) const
	{
		const FValuePageSnapshot* const LastPage = FindLastPage(EntityIndex >> ValuePageShift);
		return LastPage ? LastPage->FindEntityValue(EntityIndex & (ValuePageSize - 1)) : nullptr;
	}

	template<typename EntityType, typename ComponentType>
	const ComponentType* TProducerComponentState<EntityType, ComponentType>::FindOpenValue(const int32 EntityIndex) const
	{
		const std::atomic<FValuePageBlock*>* const OpenSlot = OpenBlocks.GetPtr(static_cast<uint32>(EntityIndex >> ValuePageShift));
		FValuePageBlock* const OpenBlock = OpenSlot ? OpenSlot->load(std::memory_order_acquire) : nullptr;
		const int32 LocalEntity = EntityIndex & (ValuePageSize - 1);
		return OpenBlock && OpenBlock->GetSlotStates()[LocalEntity] == EValueSlotState::Written ? OpenBlock->GetBlockValues() + LocalEntity : nullptr;
	}
}
