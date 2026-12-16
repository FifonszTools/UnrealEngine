// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ValuePageBlock.h"
#include "CoreTypes.h"
#include "Misc/AssertionMacros.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/UniquePtr.h"

namespace UE::StateStream::Private
{

/** A block, and the entities whose newest value it holds as of a snapshot. With where the block's values are, so a read
 *  finds a value from the snapshot alone, the block's header left alone (measured: a lookup through the header is 13 to 19%
 *  slower). */
template<typename ValueType>
struct TValuePageSource
{
	TValuePageSource() = default;

	/** The entities of InEntityMask read InPageBlock */
	TValuePageSource(TValuePageBlock<ValueType>* const InPageBlock, const uint64 InEntityMask)
		: PageBlock(InPageBlock)
		, EntityMask(InEntityMask)
		, BlockValues(InPageBlock->GetBlockValues())
		, LayoutMask(InPageBlock->IsSparseBlock() ? AllPageEntities : InPageBlock->EntityMask)
	{
	}

	/** The value of an entity of EntityMask */
	FORCEINLINE const ValueType& GetEntityValue(const int32 LocalEntity) const
	{
		return BlockValues[GetMaskRank(LayoutMask, LocalEntity)];
	}

	/** The block, not held: null at a place no entity reads. The last snapshot of the page to name it discards it (see
	 *  TValuePageSnapshot). */
	TValuePageBlock<ValueType>* PageBlock = nullptr;

	/** The entities reading the block as of the snapshot */
	uint64 EntityMask = 0;

	/** The block's values, and the entities it holds a slot for, one after the other: an entity's value is at its rank among
	 *  them. Every entity of the page for a sparse block. */
	const ValueType* BlockValues = nullptr;
	uint64 LayoutMask = 0;
};

template<typename ValueType>
class TValuePageSnapshot;

/** Destroys the page snapshot a TPageSnapshotPtr lets go of, with every block it names: called with null by one holding
 *  nothing */
template<typename ValueType>
struct TPageSnapshotDeleter
{
	void operator()(TValuePageSnapshot<ValueType>* PageSnapshot) const;
};

/** The holder of a page's newest snapshot, which no snapshot follows: letting go of it destroys the snapshot and discards
 *  every block it names */
template<typename ValueType>
using TPageSnapshotPtr = TUniquePtr<TValuePageSnapshot<ValueType>, TPageSnapshotDeleter<ValueType>>;

/**
 * Every value of a value page as of a tick: where each entity holding one finds its newest. A tick writing the page makes a new
 * snapshot, which names the tick's block for the entities it wrote and the blocks of the snapshot before for the others: no
 * value is copied. It is the page's newest until a tick writes the page again, and a consumer shows it until it applies that
 * tick.
 * It has one holder at a time: the producer's state while it is the page's newest (TPageSnapshotPtr), then the tick whose
 * snapshot replaced it, which destroys it (see TTickComponentState). Only the producer's thread makes and destroys snapshots.
 * A block is named by the snapshots of its page from the one whose tick wrote it to the last one an entity reads it in, and
 * that last one discards it as it is destroyed: the blocks the snapshot after it did not keep (CopyKeptSources tells which),
 * or all of them for the page's newest. So no snapshot counts a block, and making or destroying one leaves alone the blocks
 * the page goes on reading. A snapshot is destroyed once no consumer shows it or an older one of its page, whatever the order.
 * Never written once its tick closed. An allocation of its own, apart from its blocks:
 * a walk reads the pages' snapshots one after the other.
 */
template<typename ValueType>
class TValuePageSnapshot
{
public:
	using FPageSource = TValuePageSource<ValueType>;

	TValuePageSnapshot() = default;
	TValuePageSnapshot(const TValuePageSnapshot&) = delete;
	TValuePageSnapshot& operator=(const TValuePageSnapshot&) = delete;

	/** A snapshot holding no value, in memory of InBlockPool, which gets the memory back as the snapshot is destroyed, for the
	 *  next snapshot made, and the blocks the snapshot discards */
	static TPageSnapshotPtr<ValueType> MakePooledSnapshot(TValueBlockPool<ValueType>& InBlockPool)
	{
		TValuePageSnapshot* const Snapshot = new (InBlockPool.SnapshotMemory.TakeObjectMemory(sizeof(TValuePageSnapshot), alignof(TValuePageSnapshot))) TValuePageSnapshot();
		Snapshot->BlockPool = &InBlockPool;
		return TPageSnapshotPtr<ValueType>(Snapshot);
	}

	/** The places of PageSources holding a block, a bit per place: what the page's newest snapshot discards as it goes */
	uint64 GetSourcePlaces() const
	{
		uint64 SourcePlaces = 0;
		for (int32 SourceIndex = 0; SourceIndex < PageSources.Num(); ++SourceIndex)
		{
			SourcePlaces |= PageSources.GetData()[SourceIndex].PageBlock ? 1ull << SourceIndex : 0;
		}
		return SourcePlaces;
	}

	/** Its holder lets go of it: the blocks at the places of DiscardedSources, which no later snapshot of the page names, are
	 *  free again in the pool, and the snapshot is destroyed, its memory back in the pool too */
	void DestroyPageSnapshot(const uint64 DiscardedSources)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(StateStream::DestroyPageSnapshot);
		TValueBlockPool<ValueType>* const FreedPool = BlockPool;
		for (uint64 Places = DiscardedSources; Places; Places &= Places - 1)
		{
			FreedPool->FreePageBlock(PageSources.GetData()[FMath::CountTrailingZeros64(Places)].PageBlock);
		}
		this->~TValuePageSnapshot();
		FreedPool->SnapshotMemory.FreeObjectMemory(this);
	}

	/** The place in PageSources of the block holding the value of an entity of ValidMask: the same time however many blocks
	 *  the page reads */
	FORCEINLINE int32 GetSourceIndex(const int32 LocalEntity) const
	{
		uint64 SourceIndex = 0;
		for (int32 BitIndex = 0; BitIndex < SourceIndexBits; ++BitIndex)
		{
			SourceIndex |= ((SourcePlanes[BitIndex] >> LocalEntity) & 1) << BitIndex;
		}
		return static_cast<int32>(SourceIndex);
	}

	/** A snapshot holding no value starts as LastSnapshot for the entities of KeptMask, which that one holds a value of: its
	 *  blocks at their places, each with the entities of KeptMask still reading it, and those entities' source indices. One
	 *  AND per block: no value is copied, and no block is read. Returns the places of LastSnapshot's blocks that no entity
	 *  of KeptMask reads, a bit per place: LastSnapshot is the last to name them, and discards them as it is destroyed.
	 *  Inlined in the close, which makes a snapshot per page written (measured: 5% of the close of a tick rewriting every
	 *  value). */
	[[nodiscard]] FORCEINLINE uint64 CopyKeptSources(const TValuePageSnapshot& LastSnapshot, const uint64 KeptMask)
	{
		checkSlow(PageSources.IsEmpty() && (KeptMask & ~LastSnapshot.ValidMask) == 0);
		ValidMask = KeptMask;
		FMemory::Memcpy(SourcePlanes, LastSnapshot.SourcePlanes, sizeof(SourcePlanes));
		const int32 NumLastSources = LastSnapshot.PageSources.Num();
		const FPageSource* const LastSources = LastSnapshot.PageSources.GetData();
		PageSources.SetNum(NumLastSources, EAllowShrinking::No);
		FPageSource* const KeptSources = PageSources.GetData();
		int32 NumUsedSources = 0;
		uint64 DroppedSources = 0;
		for (int32 SourceIndex = 0; SourceIndex < NumLastSources; ++SourceIndex)
		{
			const FPageSource& LastSource = LastSources[SourceIndex];
			if (const uint64 SourceMask = LastSource.EntityMask & KeptMask)
			{
				KeptSources[SourceIndex] = LastSource;
				KeptSources[SourceIndex].EntityMask = SourceMask;
				NumUsedSources = SourceIndex + 1;
			}
			else if (LastSource.PageBlock)
			{
				DroppedSources |= 1ull << SourceIndex;
			}
		}

		// The places after the last block still read are let go of
		PageSources.SetNum(NumUsedSources, EAllowShrinking::No);
		return DroppedSources;
	}

	/** A block for the entities of PageSource.EntityMask, which read no block of the snapshot yet: at the first place no
	 *  entity reads, with their source indices. Inlined, as CopyKeptSources. */
	FORCEINLINE void AddPageSource(FPageSource&& PageSource)
	{
		const uint64 EntityMask = PageSource.EntityMask;
		checkSlow((EntityMask & ValidMask) == 0);
		ValidMask |= EntityMask;
		int32 SourceIndex = PageSources.IndexOfByPredicate([](const FPageSource& KeptSource)
		{
			return KeptSource.EntityMask == 0;
		});
		if (SourceIndex == INDEX_NONE)
		{
			SourceIndex = PageSources.Add(MoveTemp(PageSource));
		}
		else
		{
			PageSources[SourceIndex] = MoveTemp(PageSource);
		}
		SetSourceIndex(EntityMask, SourceIndex);
	}

	/** The entity's value, null when the page holds none */
	FORCEINLINE const ValueType* FindEntityValue(const int32 LocalEntity) const
	{
		return (ValidMask >> LocalEntity) & 1 ? &PageSources.GetData()[GetSourceIndex(LocalEntity)].GetEntityValue(LocalEntity) : nullptr;
	}

	/** FindEntityValue for a run of entities of ValidMask, which most often read one block: InOutSource, null at first, is
	 *  the source of the last entity looked up, tried first */
	FORCEINLINE const ValueType& GetRunValue(const int32 LocalEntity, const FPageSource*& InOutSource) const
	{
		if (!InOutSource || ((InOutSource->EntityMask >> LocalEntity) & 1) == 0)
		{
			InOutSource = &PageSources.GetData()[GetSourceIndex(LocalEntity)];
		}
		return InOutSource->GetEntityValue(LocalEntity);
	}

	/** The entity's value, DefaultValue when the page holds none */
	FORCEINLINE const ValueType& GetEntityValue(const int32 LocalEntity, const ValueType& DefaultValue) const
	{
		const ValueType* const Value = FindEntityValue(LocalEntity);
		return Value ? *Value : DefaultValue;
	}

	/** The values of every entity of the page at their slot, when one sparse block holds them all: else null */
	FORCEINLINE const ValueType* FindWholeValues() const
	{
		if (ValidMask != AllPageEntities)
		{
			return nullptr;
		}
		const FPageSource& FirstSource = PageSources.GetData()[GetSourceIndex(0)];
		return FirstSource.EntityMask == AllPageEntities && FirstSource.LayoutMask == AllPageEntities ? FirstSource.BlockValues : nullptr;
	}

	/** The block of the entities of WrittenMask, those the snapshot's tick wrote: null when it only removed values */
	const TValuePageBlock<ValueType>* FindWrittenBlock(const uint64 WrittenMask) const
	{
		return WrittenMask ? PageSources[GetSourceIndex(static_cast<int32>(FMath::CountTrailingZeros64(WrittenMask)))].PageBlock : nullptr;
	}

	/** Bytes of the snapshot and its list of sources: the blocks are their own */
	uint64 GetAllocatedSize() const
	{
		return sizeof(*this) + PageSources.GetAllocatedSize();
	}

	/** The entities holding a value: the union of the sources' masks, which share no entity */
	uint64 ValidMask = 0;

	/** The blocks the entities' values are in, each with the entities reading it. A block keeps its place from one snapshot of
	 *  the page to the next, so the entities a tick did not write keep their source index; a place whose block no entity reads
	 *  anymore is empty, and the next block written takes it. */
	TArray<FPageSource, TInlineAllocator<3>> PageSources;

private:
	/** Bits of an entity's source index: the 64 entities of a value page read 64 blocks at most */
	static constexpr int32 SourceIndexBits = ValuePageShift;

	/** The entities of EntityMask read the block at SourceIndex: six word operations, whatever their number */
	void SetSourceIndex(const uint64 EntityMask, const int32 SourceIndex)
	{
		for (int32 BitIndex = 0; BitIndex < SourceIndexBits; ++BitIndex)
		{
			SourcePlanes[BitIndex] = (SourcePlanes[BitIndex] & ~EntityMask) | (((SourceIndex >> BitIndex) & 1) ? EntityMask : 0);
		}
	}

	/** Per entity of ValidMask, its source index, a bit per plane: the six bits of entity E are bit E of each word */
	uint64 SourcePlanes[SourceIndexBits] = {};

	/** The pool its memory and its blocks came from, and go back to (see MakePooledSnapshot) */
	TValueBlockPool<ValueType>* BlockPool = nullptr;
};

template<typename ValueType>
void TPageSnapshotDeleter<ValueType>::operator()(TValuePageSnapshot<ValueType>* const PageSnapshot) const
{
	// A holder of nothing lets go too
	if (PageSnapshot)
	{
		PageSnapshot->DestroyPageSnapshot(PageSnapshot->GetSourcePlaces());
	}
}

} // namespace UE::StateStream::Private
