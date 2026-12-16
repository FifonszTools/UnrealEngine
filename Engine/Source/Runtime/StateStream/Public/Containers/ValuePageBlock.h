// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Entity/EntityStreamConstants.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/AlignmentTemplates.h"
#include "Templates/MemoryOps.h"

#include <atomic>
#include <type_traits>

namespace UE::StateStream::Private
{

/** What a slot of a sparse block took in the open tick. A byte per slot, written by the thread writing the entity: any thread
 *  writing the entity later in the tick reads it, so a modify knows whether the slot already holds the tick's value. */
enum class EValueSlotState : uint8
{
	Untouched,
	Written,
};

template<typename ValueType>
class TValueBlockPool;

/**
 * The memory of objects of one size between two uses: what a thread frees is handed out again, its lines still in the cache,
 * with no call to the allocator on either side. One thread at a time. Never trimmed: it keeps the most that were ever free.
 */
class FRecycledMemoryList
{
public:
	FRecycledMemoryList() = default;
	FRecycledMemoryList(const FRecycledMemoryList&) = delete;
	FRecycledMemoryList& operator=(const FRecycledMemoryList&) = delete;

	~FRecycledMemoryList()
	{
		while (FFreeLink* const FreeLink = FreeHead)
		{
			FreeHead = FreeLink->NextLink;
			FMemory::Free(FreeLink);
		}
	}

	/** Memory for an object: the last one freed, else the allocator's. Every call gives the same Size and Alignment. */
	FORCEINLINE void* TakeObjectMemory(const SIZE_T Size, const uint32 Alignment)
	{
		checkSlow(Size >= sizeof(FFreeLink) && (ObjectSize == 0 || ObjectSize == Size));
		ObjectSize = Size;
		if (FFreeLink* const FreeLink = FreeHead)
		{
			FreeHead = FreeLink->NextLink;
			--NumFree;
			return FreeLink;
		}
		return FMemory::Malloc(Size, Alignment);
	}

	/** The memory of an object TakeObjectMemory gave, the object destroyed */
	FORCEINLINE void FreeObjectMemory(void* const Memory)
	{
		FreeHead = new (Memory) FFreeLink{FreeHead};
		++NumFree;
	}

	/** Bytes of the free memory it holds */
	uint64 GetAllocatedSize() const
	{
		return uint64(NumFree) * ObjectSize;
	}

private:
	struct FFreeLink
	{
		FFreeLink* NextLink = nullptr;
	};

	FFreeLink* FreeHead = nullptr;
	int32 NumFree = 0;
	SIZE_T ObjectSize = 0;
};

/**
 * The values one tick wrote for one value page, in one of two shapes. A sparse block has a slot and a slot state per entity of
 * the page: the open tick's writers fill it, and the close keeps it as it is when more than a few entities were written. A dense block
 * has a slot per entity of EntityMask, in entity order: the close moves a few written values into one.
 * Named by the snapshots of one page, one after the other, and by none of another page: the last of them to name it discards
 * it, and nothing counts who names it (see TValuePageSnapshot). Only the producer's thread makes and discards the snapshots
 * and their blocks; the consumers read. Never written once its tick closed.
 * A discarded block taken from a pool goes back to it. A pool's dense blocks are of few sizes, so one may have room for more
 * values than it holds (see TValueBlockPool::TakeDenseBlock).
 */
template<typename ValueType>
class TValuePageBlock
{
public:
	/** A slot per entity of the page, else a slot per entity of EntityMask */
	bool IsSparseBlock() const
	{
		return BlockShape == EBlockShape::Sparse;
	}

	/** The values it holds, constructed: a sparse block's every slot, a dense block's first ones, one per entity of EntityMask */
	int32 CountBlockValues() const
	{
		return IsSparseBlock() ? NumSlots : static_cast<int32>(FMath::CountBits64(EntityMask));
	}

	ValueType* GetBlockValues()
	{
		return reinterpret_cast<ValueType*>(reinterpret_cast<uint8*>(this) + ValuesOffset);
	}

	const ValueType* GetBlockValues() const
	{
		return const_cast<TValuePageBlock*>(this)->GetBlockValues();
	}

	/** A sparse block's state per slot */
	EValueSlotState* GetSlotStates()
	{
		checkSlow(IsSparseBlock());
		return reinterpret_cast<EValueSlotState*>(this + 1);
	}

	/** The slots of a sparse block that its slot states say were written, a bit per slot */
	uint64 ReadWrittenSlots() const
	{
		// Eight states at a time: bit 0 of a state says written, and the multiply gathers that bit of each byte into the top byte
		static_assert(PLATFORM_LITTLE_ENDIAN && uint8(EValueSlotState::Written) == 1 && sizeof(EValueSlotState) == 1);
		constexpr uint64 LowBits = 0x0101010101010101ull;
		constexpr uint64 GatherBits = 0x0102040810204080ull;
		const EValueSlotState* const SlotStates = const_cast<TValuePageBlock*>(this)->GetSlotStates();
		uint64 WrittenMask = 0;
		for (int32 FirstEntity = 0; FirstEntity < ValuePageSize; FirstEntity += 8)
		{
			uint64 EightStates;
			FMemory::Memcpy(&EightStates, SlotStates + FirstEntity, sizeof(EightStates));
			WrittenMask |= (((EightStates & LowBits) * GatherBits) >> 56) << FirstEntity;
		}
		return WrittenMask;
	}

	/** A sparse block's values at the slots of SlotMask hold nothing from their write anymore, and those slots are untouched
	 *  again: a kept type's (CKeepsValueMemory) let go of their references and keep their memory, any other type's holding
	 *  more than its bytes (CReleasesUnreadValues) start over from the default */
	void ReleaseSlotValues(const uint64 SlotMask)
	{
		EValueSlotState* const SlotStates = GetSlotStates();
		ValueType* const SlotValues = GetBlockValues();
		for (uint64 Slots = SlotMask; Slots; Slots &= Slots - 1)
		{
			const int32 Slot = static_cast<int32>(FMath::CountTrailingZeros64(Slots));
			SlotStates[Slot] = EValueSlotState::Untouched;
			if constexpr (CReleasesKeptValues<ValueType>)
			{
				SlotValues[Slot].ReleaseKeptValue();
			}
			else if constexpr (CReleasesUnreadValues<ValueType>)
			{
				SlotValues[Slot] = ValueType();
			}
		}
	}

	/** The value of an entity of EntityMask, by its index in the page */
	const ValueType& GetEntityValue(const int32 LocalEntity) const
	{
		return GetBlockValues()[IsSparseBlock() ? LocalEntity : GetMaskRank(EntityMask, LocalEntity)];
	}

	uint64 GetAllocatedSize() const
	{
		return ValuesOffset + NumSlots * sizeof(ValueType);
	}

	/** The entities it holds a value of: a dense block's layout. A sparse block's is set by the close that keeps it. */
	uint64 EntityMask = 0;

	/** The values it has room for: every entity's for a sparse block, those it holds or more for a dense one */
	const int32 NumSlots;

private:
	friend class TValueBlockPool<ValueType>;

	enum class EBlockShape : uint8
	{
		Sparse,
		Dense,
	};

	TValuePageBlock(const int32 InNumSlots, const uint32 InValuesOffset, const EBlockShape InBlockShape)
		: NumSlots(InNumSlots)
		, ValuesOffset(InValuesOffset)
		, BlockShape(InBlockShape)
	{
	}

	static uint32 GetBlockAlignment()
	{
		return static_cast<uint32>(FMath::Max(alignof(TValuePageBlock), alignof(ValueType)));
	}

	/** A sparse block, its values default-constructed: they stay constructed from one use to the next, so a value holding
	 *  memory gets it back */
	static TValuePageBlock* MakeSparseBlock()
	{
		const SIZE_T ValuesOffset = Align(sizeof(TValuePageBlock) + ValuePageSize * sizeof(EValueSlotState), alignof(ValueType));
		void* const BlockMemory = FMemory::Malloc(ValuesOffset + ValuePageSize * sizeof(ValueType), GetBlockAlignment());
		TValuePageBlock* const PageBlock = new (BlockMemory) TValuePageBlock(ValuePageSize, static_cast<uint32>(ValuesOffset), EBlockShape::Sparse);
		DefaultConstructItems<ValueType>(PageBlock->GetBlockValues(), ValuePageSize);
		return PageBlock;
	}

	/** A dense block with room for InNumSlots values, none constructed, holding no entity yet */
	static TValuePageBlock* MakeEmptyBlock(const int32 InNumSlots)
	{
		const SIZE_T ValuesOffset = Align(sizeof(TValuePageBlock), alignof(ValueType));
		void* const BlockMemory = FMemory::Malloc(ValuesOffset + InNumSlots * sizeof(ValueType), GetBlockAlignment());
		return new (BlockMemory) TValuePageBlock(InNumSlots, static_cast<uint32>(ValuesOffset), EBlockShape::Dense);
	}

	/** Its values destroyed and its memory freed: of a block its pool holds */
	void DestroyPageBlock()
	{
		DestructItems(GetBlockValues(), CountBlockValues());
		this->~TValuePageBlock();
		FMemory::Free(this);
	}

	const uint32 ValuesOffset;

	const EBlockShape BlockShape;
};

/**
 * A component's sparse blocks between two uses, shared by every thread writing the component. Taking one is a single atomic
 * decrement. Only the producer's thread frees one, while no writer runs: as a tick closes, a block whose values moved to a
 * dense one; as a tick lets go of the snapshots its own replaced, a block the page's snapshots after them do not name.
 * Also the component's dense blocks and the memory of its page snapshots between two uses. A close takes them, and a tick
 * letting go of the snapshots it replaced frees them, all on the producer's thread: each takes what the last one left, with
 * no call to the allocator.
 * Owned by the component's producer state: every snapshot and block of the component goes back to it before it is destroyed.
 * Never trimmed yet: it keeps the most blocks the retained ticks ever held.
 */
template<typename ValueType>
class TValueBlockPool
{
public:
	using FPageBlock = TValuePageBlock<ValueType>;

	TValueBlockPool() = default;
	TValueBlockPool(const TValueBlockPool&) = delete;
	TValueBlockPool& operator=(const TValueBlockPool&) = delete;

	/** Every block is back by then */
	~TValueBlockPool()
	{
		for (int32 FreeIndex = 0; FreeIndex < GetNumFree(); ++FreeIndex)
		{
			FreeBlocks[FreeIndex]->DestroyPageBlock();
		}
		for (const TArray<FPageBlock*>& SizeBlocks : DenseBlocks)
		{
			for (FPageBlock* const DenseBlock : SizeBlocks)
			{
				DenseBlock->DestroyPageBlock();
			}
		}
	}

	/** A sparse block nothing names, its slot states cleared. Any thread, while the tick is open. */
	FPageBlock* TakeFreeBlock()
	{
		const int32 FreeIndex = NumFree.fetch_sub(1, std::memory_order_relaxed) - 1;
		FPageBlock* const PageBlock = FreeIndex >= 0 ? FreeBlocks[FreeIndex] : FPageBlock::MakeSparseBlock();
		FMemory::Memzero(PageBlock->GetSlotStates(), ValuePageSize * sizeof(EValueSlotState));
		return PageBlock;
	}

	/** A dense block for the values of the entities of EntityMask, none constructed: the caller constructs every one. It has
	 *  room for the next power of two of their number, so the blocks are of few sizes and one freed serves the next taken of
	 *  its size, however many values each holds. Producer thread. */
	FPageBlock* TakeDenseBlock(const uint64 EntityMask)
	{
		checkSlow(EntityMask != 0);
		const uint32 SizeIndex = FMath::CeilLogTwo(static_cast<uint32>(FMath::CountBits64(EntityMask)));
		TArray<FPageBlock*>& SizeBlocks = DenseBlocks[SizeIndex];
		FPageBlock* const PageBlock = SizeBlocks.IsEmpty() ? FPageBlock::MakeEmptyBlock(1 << SizeIndex) : SizeBlocks.Pop(EAllowShrinking::No);
		PageBlock->EntityMask = EntityMask;
		return PageBlock;
	}

	/** A block nothing names is free again, the values its last use wrote holding nothing anymore: the next one taken, its
	 *  lines still in the cache. Producer thread, while no writer runs. */
	void FreePageBlock(FPageBlock* PageBlock)
	{
		if (!PageBlock->IsSparseBlock())
		{
			// A dense block's values are destroyed: its next use constructs its own
			DestructItems(PageBlock->GetBlockValues(), PageBlock->CountBlockValues());
			PageBlock->EntityMask = 0;
			DenseBlocks[FMath::CeilLogTwo(static_cast<uint32>(PageBlock->NumSlots))].Add(PageBlock);
			return;
		}
		if constexpr (CReleasesUnreadValues<ValueType>)
		{
			PageBlock->ReleaseSlotValues(PageBlock->ReadWrittenSlots());
		}

		// The blocks the writers took since the last one freed are off the list
		FreeBlocks.SetNum(GetNumFree(), EAllowShrinking::No);
		FreeBlocks.Add(PageBlock);
		NumFree.store(FreeBlocks.Num(), std::memory_order_relaxed);
	}

	int32 GetNumFree() const
	{
		return FMath::Max(NumFree.load(std::memory_order_relaxed), 0);
	}

	/** Bytes of the free blocks, of the lists of them and of the snapshots' free memory. Producer thread. */
	uint64 GetAllocatedSize() const
	{
		// The sparse blocks are all one size, and so are the dense blocks of a list
		const int32 NumFreeBlocks = GetNumFree();
		uint64 AllocatedSize = sizeof(*this) + FreeBlocks.GetAllocatedSize() + (NumFreeBlocks > 0 ? NumFreeBlocks * FreeBlocks[0]->GetAllocatedSize() : 0);
		for (const TArray<FPageBlock*>& SizeBlocks : DenseBlocks)
		{
			AllocatedSize += SizeBlocks.GetAllocatedSize() + (SizeBlocks.IsEmpty() ? 0 : SizeBlocks.Num() * SizeBlocks[0]->GetAllocatedSize());
		}
		return AllocatedSize + SnapshotMemory.GetAllocatedSize();
	}

	/** The memory of the component's page snapshots between two uses (see TValuePageSnapshot::MakePooledSnapshot). Producer
	 *  thread. */
	FRecycledMemoryList SnapshotMemory;

private:
	/** The first NumFree are free, when positive: the writers take from the end */
	TArray<FPageBlock*> FreeBlocks;
	std::atomic<int32> NumFree = 0;

	/** The free dense blocks, a list per size: those of the list at index N have room for 2^N values, and hold none */
	TArray<FPageBlock*> DenseBlocks[ValuePageShift + 1];
};

} // namespace UE::StateStream::Private
