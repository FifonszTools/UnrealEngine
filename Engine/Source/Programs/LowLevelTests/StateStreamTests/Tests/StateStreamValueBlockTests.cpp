// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The value blocks of the page-source storage (Containers/ValuePageBlock.h): the two block shapes and the pool they go back to.
// And what a tick holds of the pages it changed (Entity/TickComponentState.h).

#include "TestHarness.h"
#include "TestCommon/CoreUtilities.h"
#include "Containers/ValuePageBlock.h"
#include "Containers/ValuePageSnapshot.h"
#include "Async/ParallelFor.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Entity/TickComponentState.h"
#include "Templates/UniquePtr.h"

#include <atomic>

namespace
{
	using namespace UE::StateStream::Private;

	/** A value that counts its live instances */
	struct FCountedValue
	{
		FCountedValue()
		{
			NumLive.fetch_add(1, std::memory_order_relaxed);
		}

		FCountedValue(const FCountedValue& Other)
			: Payload(Other.Payload)
		{
			NumLive.fetch_add(1, std::memory_order_relaxed);
		}

		~FCountedValue()
		{
			NumLive.fetch_sub(1, std::memory_order_relaxed);
		}

		FCountedValue& operator=(const FCountedValue&) = default;

		int32 Payload = 0;

		static inline std::atomic<int32> NumLive = 0;
	};

	using FCountedBlock = TValuePageBlock<FCountedValue>;
	using FCountedPool = TValueBlockPool<FCountedValue>;
	using FCountedSnapshot = TValuePageSnapshot<FCountedValue>;
	using FCountedTick = TTickComponentState<FCountedValue>;

	/** One of BlockPool's sparse blocks, which Snapshot names for the entities of EntityMask */
	void AddCountedBlock(FCountedSnapshot& Snapshot, FCountedPool& BlockPool, const uint64 EntityMask)
	{
		FCountedBlock* const Block = BlockPool.TakeFreeBlock();
		Block->EntityMask = EntityMask;
		Snapshot.AddPageSource(TValuePageSource<FCountedValue>(Block, EntityMask));
	}

	/** A snapshot of one page in BlockPool's memory, naming one of its sparse blocks for the entities of EntityMask */
	TPageSnapshotPtr<FCountedValue> MakeCountedSnapshot(FCountedPool& BlockPool, const uint64 EntityMask)
	{
		TPageSnapshotPtr<FCountedValue> Snapshot = FCountedSnapshot::MakePooledSnapshot(BlockPool);
		AddCountedBlock(*Snapshot, BlockPool, EntityMask);
		return Snapshot;
	}
}

TEST_CASE("StateStream::ValuePageBlock::DenseBlock", "[StateStream]")
{
	// A slot per entity of the mask, in entity order
	const uint64 EntityMask = (1ull << 3) | (1ull << 10) | (1ull << 40);
	TValueBlockPool<int32> BlockPool;
	TValuePageBlock<int32>* const DenseBlock = BlockPool.TakeDenseBlock(EntityMask);
	CHECK(!DenseBlock->IsSparseBlock());
	CHECK_EQUAL(DenseBlock->CountBlockValues(), 3);
	DenseBlock->GetBlockValues()[0] = 30;
	DenseBlock->GetBlockValues()[1] = 100;
	DenseBlock->GetBlockValues()[2] = 400;
	CHECK_EQUAL(DenseBlock->GetEntityValue(3), 30);
	CHECK_EQUAL(DenseBlock->GetEntityValue(10), 100);
	CHECK_EQUAL(DenseBlock->GetEntityValue(40), 400);
	BlockPool.FreePageBlock(DenseBlock);
}

// A pool's dense blocks have room for the next power of two of their values, so one freed serves the next of its size
TEST_CASE("StateStream::ValuePageBlock::PoolDenseBlocks", "[StateStream]")
{
	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;
		const auto TakeFilledBlock = [&BlockPool](const uint64 EntityMask)
		{
			FCountedBlock* const DenseBlock = BlockPool.TakeDenseBlock(EntityMask);
			for (int32 ValueIndex = 0; ValueIndex < DenseBlock->CountBlockValues(); ++ValueIndex)
			{
				(new (DenseBlock->GetBlockValues() + ValueIndex) FCountedValue())->Payload = 10 * (ValueIndex + 1);
			}
			return DenseBlock;
		};

		// Three entities: room for four values, three constructed by the caller
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
		FCountedBlock* const FirstBlock = TakeFilledBlock((1ull << 3) | (1ull << 10) | (1ull << 40));
		CHECK(!FirstBlock->IsSparseBlock());
		CHECK_EQUAL(FirstBlock->NumSlots, 4);
		CHECK_EQUAL(FirstBlock->CountBlockValues(), 3);
		CHECK_EQUAL(FirstBlock->GetEntityValue(40).Payload, 30);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore + 3);

		// Discarded, its values are destroyed and it is free. Five entities take a larger block, four take the one freed.
		BlockPool.FreePageBlock(FirstBlock);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
		FCountedBlock* const LargerBlock = TakeFilledBlock(0x1Full);
		CHECK(LargerBlock != FirstBlock);
		CHECK_EQUAL(LargerBlock->NumSlots, 8);
		FCountedBlock* const SecondBlock = TakeFilledBlock(0xFull << 20);
		CHECK(SecondBlock == FirstBlock);
		CHECK_EQUAL(SecondBlock->CountBlockValues(), 4);
		CHECK_EQUAL(SecondBlock->GetEntityValue(23).Payload, 40);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore + 9);

		// One entity and all of them
		FCountedBlock* const SingleBlock = TakeFilledBlock(1ull << 63);
		CHECK_EQUAL(SingleBlock->NumSlots, 1);
		FCountedBlock* const WholeBlock = TakeFilledBlock(AllPageEntities);
		CHECK_EQUAL(WholeBlock->NumSlots, ValuePageSize);
		CHECK(!WholeBlock->IsSparseBlock());
		CHECK_EQUAL(WholeBlock->GetEntityValue(63).Payload, 640);

		BlockPool.FreePageBlock(LargerBlock);
		BlockPool.FreePageBlock(SecondBlock);
		BlockPool.FreePageBlock(SingleBlock);
		BlockPool.FreePageBlock(WholeBlock);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
		CHECK_EQUAL(BlockPool.GetNumFree(), 0);
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
}

// A snapshot made in a list's memory gives it back as it is destroyed, and the next one made takes it
TEST_CASE("StateStream::ValuePageBlock::PoolSnapshots", "[StateStream]")
{
	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;
		FRecycledMemoryList& MemoryList = BlockPool.SnapshotMemory;
		TPageSnapshotPtr<FCountedValue> FirstSnapshot = FCountedSnapshot::MakePooledSnapshot(BlockPool);
		const FCountedSnapshot* const FirstMemory = FirstSnapshot.Get();
		CHECK(MemoryList.GetAllocatedSize() == 0);

		// It names a block: letting go of it frees the block for its pool too
		FCountedBlock* const DenseBlock = BlockPool.TakeDenseBlock(1ull << 7);
		new (DenseBlock->GetBlockValues()) FCountedValue();
		FirstSnapshot->AddPageSource(TValuePageSource<FCountedValue>(DenseBlock, 1ull << 7));
		CHECK(FirstSnapshot->FindEntityValue(7) != nullptr);
		FirstSnapshot = nullptr;
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
		CHECK(MemoryList.GetAllocatedSize() == sizeof(FCountedSnapshot));

		const TPageSnapshotPtr<FCountedValue> SecondSnapshot = FCountedSnapshot::MakePooledSnapshot(BlockPool);
		CHECK(SecondSnapshot.Get() == FirstMemory);
		CHECK(SecondSnapshot->ValidMask == 0);
		CHECK(SecondSnapshot->PageSources.IsEmpty());
		CHECK(SecondSnapshot->FindEntityValue(7) == nullptr);
		CHECK(MemoryList.GetAllocatedSize() == 0);
		FCountedBlock* const ReusedBlock = BlockPool.TakeDenseBlock(1ull << 9);
		CHECK(ReusedBlock == DenseBlock);
		new (ReusedBlock->GetBlockValues()) FCountedValue();
		BlockPool.FreePageBlock(ReusedBlock);
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
}

TEST_CASE("StateStream::ValuePageBlock::PoolReuse", "[StateStream]")
{
	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;
		FCountedBlock* const FirstBlock = BlockPool.TakeFreeBlock();
		CHECK(FirstBlock->IsSparseBlock());
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore + ValuePageSize);
		FirstBlock->GetSlotStates()[5] = EValueSlotState::Written;
		FirstBlock->GetBlockValues()[5].Payload = 55;
		CHECK_EQUAL(FirstBlock->GetEntityValue(5).Payload, 55);

		// Discarded, it is free at once, the value written starting over
		CHECK_EQUAL(BlockPool.GetNumFree(), 0);
		BlockPool.FreePageBlock(FirstBlock);
		CHECK_EQUAL(FirstBlock->GetBlockValues()[5].Payload, 0);
		CHECK_EQUAL(BlockPool.GetNumFree(), 1);

		// Taken again with its states cleared and its values still constructed
		FCountedBlock* const SecondBlock = BlockPool.TakeFreeBlock();
		CHECK(SecondBlock == FirstBlock);
		CHECK(SecondBlock->GetSlotStates()[5] == EValueSlotState::Untouched);
		CHECK_EQUAL(BlockPool.GetNumFree(), 0);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore + ValuePageSize);

		// A block nothing named, its values moved away or its writes dropped, is freed as it is
		BlockPool.FreePageBlock(SecondBlock);
		CHECK_EQUAL(BlockPool.GetNumFree(), 1);
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
}

TEST_CASE("StateStream::ValuePageBlock::ParallelTakes", "[StateStream]")
{
	constexpr int32 NumFreeBlocks = 64;
	constexpr int32 NumTakes = 1024;

	const bool bStartedTaskGraph = !FTaskGraphInterface::IsRunning();
	if (bStartedTaskGraph)
	{
		InitTaskGraph(true /*bMultiThreaded*/);
	}

	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;
		TArray<FCountedBlock*> TakenBlocks;
		for (int32 BlockIndex = 0; BlockIndex < NumFreeBlocks; ++BlockIndex)
		{
			TakenBlocks.Add(BlockPool.TakeFreeBlock());
		}
		for (FCountedBlock* const TakenBlock : TakenBlocks)
		{
			BlockPool.FreePageBlock(TakenBlock);
		}
		CHECK_EQUAL(BlockPool.GetNumFree(), NumFreeBlocks);

		// Writers take more blocks than are free, each its own
		TakenBlocks.SetNumZeroed(NumTakes);
		ParallelFor(NumTakes, [&BlockPool, &TakenBlocks](const int32 TakeIndex)
		{
			FCountedBlock* const TakenBlock = BlockPool.TakeFreeBlock();
			TakenBlock->GetBlockValues()[0].Payload = TakeIndex;
			TakenBlocks[TakeIndex] = TakenBlock;
		});
		TSet<FCountedBlock*> DistinctBlocks;
		int32 NumWrongValues = 0;
		for (int32 TakeIndex = 0; TakeIndex < NumTakes; ++TakeIndex)
		{
			DistinctBlocks.Add(TakenBlocks[TakeIndex]);
			NumWrongValues += TakenBlocks[TakeIndex]->GetBlockValues()[0].Payload == TakeIndex ? 0 : 1;
		}
		CHECK_EQUAL(DistinctBlocks.Num(), NumTakes);
		CHECK_EQUAL(NumWrongValues, 0);

		// The producer frees them, the writers done
		for (FCountedBlock* const TakenBlock : TakenBlocks)
		{
			BlockPool.FreePageBlock(TakenBlock);
		}
		CHECK_EQUAL(BlockPool.GetNumFree(), NumTakes);
		CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore + NumTakes * ValuePageSize);
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);

	if (bStartedTaskGraph)
	{
		CleanupTaskGraph();
	}
}
// What a tick holds of the pages it changed: their snapshots, found by page index, and the snapshots theirs replaced, which it
// lets go of when told every consumer applied it, at the latest as it is destroyed
TEST_CASE("StateStream::TickComponentState::PastPages", "[StateStream]")
{
	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;

		// Pages 2 and 7 changed. The producer holds their snapshots as of the tick, which lists them and holds the two replaced,
		// each with its block, which the page's new snapshot does not name
		TPageSnapshotPtr<FCountedValue> LastPages[2] = {MakeCountedSnapshot(BlockPool, 1ull << 1), MakeCountedSnapshot(BlockPool, 1ull << 3)};
		TUniquePtr<FCountedTick> TickState = MakeUnique<FCountedTick>();
		TickState->TickPages.Add(FCountedTick::FTickValuePage{2, 1ull << 1, 0, LastPages[0].Get()});
		TickState->TickPages.Add(FCountedTick::FTickValuePage{7, 1ull << 3, 0, LastPages[1].Get()});
		TickState->PastPages.Add(FCountedTick::FPastValuePage{MakeCountedSnapshot(BlockPool, 1ull << 1).Release(), 1ull << 0});
		TickState->PastPages.Add(FCountedTick::FPastValuePage{MakeCountedSnapshot(BlockPool, 1ull << 3).Release(), 1ull << 0});
		CHECK(TickState->FindTickPage(2)->TickSnapshot == LastPages[0].Get());
		CHECK(TickState->FindTickPage(7)->TickSnapshot == LastPages[1].Get());
		CHECK(TickState->FindTickPage(0) == nullptr);
		CHECK(TickState->FindTickPage(5) == nullptr);
		CHECK(TickState->FindTickPage(8) == nullptr);
		CHECK_EQUAL(BlockPool.GetNumFree(), 0);

		// Every consumer applied the tick: the replaced snapshots go, their blocks free again, and the listed ones stay
		TickState->ReleasePastPages();
		CHECK(TickState->PastPages.IsEmpty());
		CHECK_EQUAL(BlockPool.GetNumFree(), 2);
		CHECK(TickState->FindTickPage(7)->TickSnapshot->FindEntityValue(3) != nullptr);

		// A tick destroyed before that lets go of them then. More of them than the release asks for ahead.
		constexpr int32 NumPast = 5 * ClosePrefetchDistance;
		for (int32 PastIndex = 0; PastIndex < NumPast; ++PastIndex)
		{
			TickState->PastPages.Add(FCountedTick::FPastValuePage{MakeCountedSnapshot(BlockPool, 1ull << (PastIndex & (ValuePageSize - 1))).Release(), 1ull << 0});
		}
		CHECK_EQUAL(BlockPool.GetNumFree(), 0);
		TickState = nullptr;
		CHECK_EQUAL(BlockPool.GetNumFree(), NumPast);
		LastPages[0] = nullptr;
		LastPages[1] = nullptr;
		CHECK_EQUAL(BlockPool.GetNumFree(), NumPast + 2);
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
}

// A block goes with the last snapshot of its page to name it, in whichever order the ticks let go of the snapshots theirs replaced
TEST_CASE("StateStream::ValuePageSnapshot::LastNamerDiscards", "[StateStream]")
{
	const int32 NumLiveBefore = FCountedValue::NumLive.load();
	{
		FCountedPool BlockPool;
		for (const bool bNewestFirst : {false, true})
		{
			// The first snapshot names a block for entities 1 and 2. The second tick writes entity 2: its snapshot keeps the first
			// block for entity 1. The third writes entity 1: no entity reads the first block anymore, and the second snapshot was
			// the last to name it.
			TPageSnapshotPtr<FCountedValue> FirstSnapshot = MakeCountedSnapshot(BlockPool, (1ull << 1) | (1ull << 2));
			TPageSnapshotPtr<FCountedValue> SecondSnapshot = FCountedSnapshot::MakePooledSnapshot(BlockPool);
			const uint64 FirstDropped = SecondSnapshot->CopyKeptSources(*FirstSnapshot, 1ull << 1);
			AddCountedBlock(*SecondSnapshot, BlockPool, 1ull << 2);
			TPageSnapshotPtr<FCountedValue> ThirdSnapshot = FCountedSnapshot::MakePooledSnapshot(BlockPool);
			const uint64 SecondDropped = ThirdSnapshot->CopyKeptSources(*SecondSnapshot, 1ull << 2);
			AddCountedBlock(*ThirdSnapshot, BlockPool, 1ull << 1);
			CHECK_EQUAL(FirstDropped, 0ull);
			CHECK_EQUAL(SecondDropped, 1ull << 0);
			CHECK_EQUAL(BlockPool.GetNumFree(), 0);

			// Each tick holds the snapshot its own replaced. The first snapshot goes with no block, the second with the first
			// block, and the page's newest reads its two blocks throughout.
			FCountedTick SecondTick;
			SecondTick.PastPages.Add(FCountedTick::FPastValuePage{FirstSnapshot.Release(), FirstDropped});
			FCountedTick ThirdTick;
			ThirdTick.PastPages.Add(FCountedTick::FPastValuePage{SecondSnapshot.Release(), SecondDropped});
			if (bNewestFirst)
			{
				ThirdTick.ReleasePastPages();
				CHECK_EQUAL(BlockPool.GetNumFree(), 1);
				SecondTick.ReleasePastPages();
			}
			else
			{
				SecondTick.ReleasePastPages();
				CHECK_EQUAL(BlockPool.GetNumFree(), 0);
				ThirdTick.ReleasePastPages();
			}
			CHECK_EQUAL(BlockPool.GetNumFree(), 1);
			CHECK(ThirdSnapshot->FindEntityValue(1) != nullptr);
			CHECK(ThirdSnapshot->FindEntityValue(2) != nullptr);
			ThirdSnapshot = nullptr;
			CHECK_EQUAL(BlockPool.GetNumFree(), 3);
		}
	}
	CHECK_EQUAL(FCountedValue::NumLive.load(), NumLiveBefore);
}
