// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestCommon/Initialization.h"
#include "StateStreamCreator.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include "StateStreamConsumer.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "EntityStateStream.h"
#include "StateStreamProxyAccess.h"
#include "StateStreamTestLane.h"
#include "Containers/ValuePageSnapshot.h"
#include "HAL/IConsoleManager.h"
#include "HAL/Thread.h"
#include "Math/RandomStream.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "StateStreamDebugRenderer.h"

TEST_CASE("FPow2ChunkedArray", "[StateStream]")
{
	using namespace UE::StateStream::Private;

	//   0 -  15 Bucket 0  (16 entries)
	//  16 -  47 Bucket 1  (32 entries)
	//  48 - 111 Bucket 2  (64 entries)
	// 112 - 239 Bucket 3  (128 entries)
	// 240 - 495 Bucket 4  (256 entries)

	FPow2ChunkedArray<int32> Store;
	CHECK_EQUAL(Store.SkipCount, 4);
	CHECK_EQUAL(Store.BucketCount, 21);
	CHECK_EQUAL(Store.GetBucketIndex(0), 0);
	CHECK_EQUAL(Store.GetBucketIndex(15), 0);
	CHECK_EQUAL(Store.GetBucketIndex(16), 1);
	CHECK_EQUAL(Store.GetBucketIndex(47), 1);
	CHECK_EQUAL(Store.GetBucketIndex(48), 2);
	CHECK_EQUAL(Store.GetBucketIndex(111), 2);
	CHECK_EQUAL(Store.GetBucketIndex(112), 3);
	CHECK_EQUAL(Store.GetBucketIndex(16777215), Store.BucketCount - 1);

	CHECK_EQUAL(Store.GetBucketSize(0), 16);
	CHECK_EQUAL(Store.GetBucketSize(1), 32);
	CHECK_EQUAL(Store.GetBucketSize(2), 64);
	CHECK_EQUAL(Store.GetBucketSize(3), 128);

	CHECK_EQUAL(Store.GetBucketStart(0), 0);
	CHECK_EQUAL(Store.GetBucketStart(1), 16);
	CHECK_EQUAL(Store.GetBucketStart(2), 48);
	CHECK_EQUAL(Store.GetBucketStart(3), 112);
	CHECK_EQUAL(Store.GetBucketStart(4), 240);

	for (int32 Index = 0; Index != 1000; ++Index)
	{
		Store.Add(Index);
	}

	for (int32 Index = 0; Index != 1000; ++Index)
	{
		CHECK_EQUAL(Store[Index], Index);
	}

	// Bounds/publish-tolerant accessors
	CHECK_EQUAL(Store.IsValidIndex(999), true);
	CHECK_EQUAL(Store.IsValidIndex(1000), false);
	CHECK_EQUAL(Store.GetOr(500, -1), 500);
	CHECK_EQUAL(Store.GetOr(1000, -1), -1);
	CHECK_EQUAL(Store.GetPtr(1000), nullptr);

	// Nested arrays: the outer one constructs and destructs them
	FPow2ChunkedArray<FPow2ChunkedArray<int32>> Nested;
	FPow2ChunkedArray<int32>& Inner = Nested.AddDefaulted();
	for (int32 Index = 0; Index != 100; ++Index)
	{
		Inner.Add(Index);
	}
	CHECK_EQUAL(Nested[0][99], 99);

	// Emptied but keeping its buckets: refilling lands in the same memory, and nested elements are destructed
	const int32* StoreBucket0 = &Store[0];
	const int32* StoreBucket4 = &Store[300];
	CHECK_EQUAL(Store.GetCapacity(), 1008);
	Store.ResetKeepingCapacity();
	CHECK_EQUAL(Store.Num(), 0);
	CHECK_EQUAL(Store.GetPtr(0), nullptr);
	for (int32 Index = 0; Index != 301; ++Index)
	{
		Store.Add(Index + 1);
	}
	CHECK(&Store[0] == StoreBucket0);
	CHECK(&Store[300] == StoreBucket4);
	CHECK_EQUAL(Store[300], 301);

	// A reset keeps every bucket, however few the last fill reached
	Store.ResetKeepingCapacity();
	for (int32 Index = 0; Index != 10; ++Index)
	{
		Store.Add(Index);
	}
	Store.ResetKeepingCapacity();
	CHECK_EQUAL(Store.GetCapacity(), 1008);

	Nested.ResetKeepingCapacity();
	CHECK_EQUAL(Nested.Num(), 0);
	CHECK_EQUAL(Nested.AddDefaulted().Num(), 0);
}

TEST_CASE("FChunkedBitArray::ReadOnlyIntersections", "[StateStream]")
{
	using namespace UE::StateStream::Private;

	// Spans several summary words, so the walk crosses summary blocks
	constexpr int32 NumBits = 10000;
	FChunkedBitArray Multiples2;
	FChunkedBitArray Multiples3;
	FChunkedBitArray Multiples5;
	Multiples2.PadToNum(NumBits);
	Multiples3.PadToNum(NumBits);
	Multiples5.PadToNum(NumBits);
	for (int32 Index = 0; Index < NumBits; ++Index)
	{
		if (Index % 2 == 0)
		{
			Multiples2.SetWordBit(Index);
		}
		if (Index % 3 == 0)
		{
			Multiples3.SetWordBit(Index);
		}
		if (Index % 5 == 0)
		{
			Multiples5.SetWordBit(Index);
		}
	}
	// Emptying a word leaves its summary bit set, which the walk must step over
	for (int32 Index = 64; Index < 128; Index += 2)
	{
		Multiples2.ClearWordBit(Index);
	}

	int32 ExpectedNumIn23 = 0;
	TArray<int32> ExpectedIn235;
	for (int32 Index = 0; Index < NumBits; ++Index)
	{
		if (Multiples2[Index] && Multiples3[Index])
		{
			++ExpectedNumIn23;
			if (Multiples5[Index])
			{
				ExpectedIn235.Add(Index);
			}
		}
	}

	CHECK_EQUAL(Multiples2.NumSetBitsInAnd(Multiples3), ExpectedNumIn23);
	CHECK_EQUAL(Multiples3.NumSetBitsInAnd(Multiples2), ExpectedNumIn23);

	TArray<int32> VisitedIn235;
	Multiples2.ForEachSetWordInAnd(Multiples3, &Multiples5, [&VisitedIn235](const int32 WordIndex, uint64 Bits)
	{
		for (; Bits; Bits &= Bits - 1)
		{
			VisitedIn235.Add((WordIndex << 6) + static_cast<int32>(FMath::CountTrailingZeros64(Bits)));
		}
	});
	CHECK(VisitedIn235 == ExpectedIn235);

	// Counting inside the walk's callback must not disturb the walk
	int32 NumVisited = 0;
	bool bNestedCountsMatch = true;
	Multiples2.ForEachSetWordInAnd(Multiples3, nullptr, [&Multiples2, &Multiples5, &NumVisited, &bNestedCountsMatch](int32, const uint64 Bits)
	{
		NumVisited += static_cast<int32>(FMath::CountBits64(Bits));
		int32 NumNestedVisited = 0;
		Multiples2.ForEachSetWordInAnd(Multiples5, nullptr, [&NumNestedVisited](int32, const uint64 NestedBits)
		{
			NumNestedVisited += static_cast<int32>(FMath::CountBits64(NestedBits));
		});
		if (NumNestedVisited != Multiples2.NumSetBitsInAnd(Multiples5) || Multiples5.NumSetBitsInAnd(Multiples2) != NumNestedVisited)
		{
			bNestedCountsMatch = false;
		}
	});
	CHECK_EQUAL(NumVisited, ExpectedNumIn23);
	CHECK(bNestedCountsMatch);
}

namespace
{
	/** A value opting out of its destruction between uses (see CKeepsValueMemory) */
	struct FKeptArrayValue
	{
		static constexpr bool bKeepsValues = true;
		TArray<int32> Values;
	};

	/** A kept value holding a reference too, released as its use ends (see CReleasesKeptValues) */
	struct FReleasedArrayValue
	{
		static constexpr bool bKeepsValues = true;
		TArray<int32> Values;
		TSharedPtr<int32> SharedReference;

		/** The array emptied, its memory kept, and the reference let go of */
		void ReleaseKeptValue()
		{
			Values.Reset();
			SharedReference.Reset();
		}
	};

	/** A component nothing blends (see CSnapsValues): no lerp, no interpolated members, no overload of its own */
	struct FSnappedArrayValue
	{
		TArray<int32> Values;
	};
}

TEST_CASE("ValuePageSnapshots", "[StateStream]")
{
	using namespace UE::StateStream::Private;
	using FIntBlock = TValuePageBlock<int32>;
	using FIntSource = TValuePageSource<int32>;
	using FIntSnapshot = TValuePageSnapshot<int32>;
	static_assert(CKeepsValueMemory<FKeptArrayValue> && !CKeepsValueMemory<TArray<int32>>);
	static_assert(CReleasesKeptValues<FReleasedArrayValue> && !CReleasesKeptValues<FKeptArrayValue>);

	// The blocks come from a pool, as a component's do, and go back to it once no snapshot names them
	TValueBlockPool<int32> BlockPool;

	// A dense block holds its mask's values one after the other: an entity's slot is its rank in the mask
	CHECK_EQUAL(GetMaskRank((1ull << 5) | (1ull << 7) | (1ull << 9), 9), 2);
	FIntBlock* const OlderBlock = BlockPool.TakeDenseBlock((1ull << 5) | (1ull << 6));
	OlderBlock->GetBlockValues()[0] = -5;
	OlderBlock->GetBlockValues()[1] = -6;
	FIntBlock* const NewerBlock = BlockPool.TakeDenseBlock(1ull << 5);
	NewerBlock->GetBlockValues()[0] = 50;

	// A snapshot: per entity, the block holding its newest value, the default where none does
	TPageSnapshotPtr<int32> Snapshot = FIntSnapshot::MakePooledSnapshot(BlockPool);
	Snapshot->AddPageSource(FIntSource(OlderBlock, 1ull << 6));
	Snapshot->AddPageSource(FIntSource(NewerBlock, 1ull << 5));
	CHECK_EQUAL(Snapshot->GetSourceIndex(5), 1);
	CHECK_EQUAL(*Snapshot->FindEntityValue(5), 50);
	CHECK_EQUAL(*Snapshot->FindEntityValue(6), -6);
	CHECK_EQUAL(Snapshot->GetEntityValue(3, 42), 42);
	CHECK_EQUAL(Snapshot->ValidMask, ((1ull << 5) | (1ull << 6)));
	CHECK(Snapshot->FindWholeValues() == nullptr);
	CHECK(Snapshot->FindWrittenBlock(1ull << 5) == NewerBlock);

	// The page's next snapshot starts from it for the entities its tick did not write. The blocks keep their places, so those
	// entities keep their source index; the places after the last block still read are dropped. It tells which of the
	// snapshot's blocks it does not name: the newer one, at place 1.
	FIntBlock* const NewestBlock = BlockPool.TakeDenseBlock((1ull << 5) | (1ull << 9));
	NewestBlock->GetBlockValues()[0] = 500;
	NewestBlock->GetBlockValues()[1] = 900;
	TPageSnapshotPtr<int32> NextSnapshot = FIntSnapshot::MakePooledSnapshot(BlockPool);
	const uint64 FirstDropped = NextSnapshot->CopyKeptSources(*Snapshot, 1ull << 6);
	CHECK_EQUAL(FirstDropped, 1ull << 1);
	CHECK_EQUAL(NextSnapshot->PageSources.Num(), 1);
	NextSnapshot->AddPageSource(FIntSource(NewestBlock, (1ull << 5) | (1ull << 9)));
	CHECK_EQUAL(NextSnapshot->ValidMask, ((1ull << 5) | (1ull << 6) | (1ull << 9)));
	CHECK_EQUAL(NextSnapshot->GetSourceIndex(6), 0);
	CHECK_EQUAL(NextSnapshot->GetSourceIndex(9), 1);
	CHECK_EQUAL(*NextSnapshot->FindEntityValue(5), 500);
	CHECK_EQUAL(*NextSnapshot->FindEntityValue(6), -6);
	CHECK_EQUAL(*NextSnapshot->FindEntityValue(9), 900);

	// A place whose block no entity reads anymore goes to the next block added
	FIntBlock* const LastBlock = BlockPool.TakeDenseBlock(1ull << 6);
	LastBlock->GetBlockValues()[0] = 6000;
	TPageSnapshotPtr<int32> LastSnapshot = FIntSnapshot::MakePooledSnapshot(BlockPool);
	const uint64 NextDropped = LastSnapshot->CopyKeptSources(*NextSnapshot, (1ull << 5) | (1ull << 9));
	CHECK_EQUAL(NextDropped, 1ull << 0);
	CHECK_EQUAL(LastSnapshot->PageSources.Num(), 2);
	LastSnapshot->AddPageSource(FIntSource(LastBlock, 1ull << 6));
	CHECK_EQUAL(LastSnapshot->PageSources.Num(), 2);
	CHECK_EQUAL(LastSnapshot->GetSourceIndex(6), 0);
	CHECK_EQUAL(*LastSnapshot->FindEntityValue(6), 6000);
	CHECK_EQUAL(*LastSnapshot->FindEntityValue(9), 900);

	// A run of entities: the source of the last one looked up is tried first, and left for another entity's
	const FIntSource* RunSource = nullptr;
	CHECK_EQUAL(NextSnapshot->GetRunValue(5, RunSource), 500);
	CHECK(RunSource == &NextSnapshot->PageSources[1]);
	CHECK_EQUAL(NextSnapshot->GetRunValue(6, RunSource), -6);
	CHECK(RunSource == &NextSnapshot->PageSources[0]);
	CHECK_EQUAL(NextSnapshot->GetRunValue(9, RunSource), 900);
	CHECK(RunSource == &NextSnapshot->PageSources[1]);

	// Started from the entities of a later place only, the places before it stand empty
	FIntSnapshot LaterSnapshot;
	const uint64 LaterDropped = LaterSnapshot.CopyKeptSources(*NextSnapshot, 1ull << 9);
	CHECK_EQUAL(LaterDropped, 1ull << 0);
	CHECK_EQUAL(LaterSnapshot.PageSources.Num(), 2);
	CHECK(LaterSnapshot.PageSources[0].PageBlock == nullptr);
	CHECK_EQUAL(LaterSnapshot.PageSources[0].EntityMask, 0ull);
	CHECK(LaterSnapshot.PageSources[1].PageBlock == NewestBlock);
	CHECK(LaterSnapshot.FindEntityValue(9) == NextSnapshot->FindEntityValue(9));
	CHECK(LaterSnapshot.FindEntityValue(6) == nullptr);

	// A page whose every entity reads one block holding them all: its values read at their slot, with no lookup
	FIntBlock* const WholeBlock = BlockPool.TakeDenseBlock(AllPageEntities);
	FIntSnapshot WholeSnapshot;
	WholeSnapshot.AddPageSource(FIntSource(WholeBlock, AllPageEntities));
	CHECK(WholeSnapshot.FindWholeValues() == WholeBlock->GetBlockValues());

	// A block goes with the last snapshot of the page to name it: a replaced snapshot goes with the blocks the next one did
	// not name, the page's newest with every block it names. The older block outlives the first snapshot, as the next one
	// names it too. A snapshot nothing holds discards nothing.
	Snapshot.Release()->DestroyPageSnapshot(FirstDropped);
	CHECK_EQUAL(*NextSnapshot->FindEntityValue(6), -6);
	NextSnapshot.Release()->DestroyPageSnapshot(NextDropped);
	CHECK_EQUAL(*LastSnapshot->FindEntityValue(6), 6000);
	CHECK_EQUAL(*LastSnapshot->FindEntityValue(9), 900);
	CHECK(LastSnapshot->FindEntityValue(7) == nullptr);
	LastSnapshot = nullptr;
	BlockPool.FreePageBlock(WholeBlock);
}

TEST_CASE("FindKeyframeTick", "[StateStream]")
{
	using namespace UE::StateStream;
	struct FKeyframeTestEntity {};
	using FTick = Private::TProducerPublishedTick<FKeyframeTestEntity>;

	// Ticks at times 10, 20, 20, 30: two seals in the frame at 20. Each names where its time starts, as the producer sets it.
	TRefCountPtr<FTick> Ticks[4];
	const StateStreamTime TickTimes[4] = {10, 20, 20, 30};
	const StateStreamTime StartTimes[4] = {10, 10, 10, 20};
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Ticks[Index] = MakeRefCount<FTick>();
		Ticks[Index]->TickIndex = static_cast<uint32>(Index + 1);
		Ticks[Index]->TickTime = TickTimes[Index];
		Ticks[Index]->StartTime = StartTimes[Index];
		if (Index > 0)
		{
			Ticks[Index]->PreviousTick = Ticks[Index - 1];
			Ticks[Index - 1]->NextTick = Ticks[Index].GetReference();
		}
	}
	FTick* const Newest = Ticks[3].GetReference();
	FTick* const Oldest = Ticks[0].GetReference();
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(25)) == Newest);
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(30)) == Newest);
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(15)) == Ticks[2].GetReference());
	// On a tick's time: that time's newest tick, not the next one
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(20)) == Ticks[2].GetReference());
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(10)) == Oldest);
	CHECK(Private::FindKeyframeTick(Newest, Oldest, StateStreamTime(5)) == Oldest);
	CHECK(Private::FindKeyframeTick(Newest, Ticks[2].GetReference(), StateStreamTime(5)) == Ticks[2].GetReference());

	// The lerp start: the newest tick before the tick's time, when it is retained
	CHECK(Private::FindLerpStartTick(Newest, Oldest) == Ticks[2].GetReference());
	CHECK(Private::FindLerpStartTick(Ticks[2].GetReference(), Oldest) == Oldest);
	CHECK(Private::FindLerpStartTick(Ticks[1].GetReference(), Oldest) == Oldest);
	CHECK(Private::FindLerpStartTick(Oldest, Oldest) == nullptr);
	CHECK(Private::FindLerpStartTick(Newest, Ticks[2].GetReference()) == Ticks[2].GetReference());
	CHECK(Private::FindLerpStartTick(Ticks[2].GetReference(), Ticks[1].GetReference()) == nullptr);

	// Unlinked newest first, so no tick releases a chain on the stack
	for (int32 Index = 3; Index > 0; --Index)
	{
		Ticks[Index]->PreviousTick = nullptr;
	}
}

TEST_CASE("TPartitionedSparseArray", "[StateStream]")
{
	using namespace UE::StateStream::Private;

	TPartitionedSparseArray<int32> Store;

	// Partition clustering: first allocation of each partition binds a fresh chunk, a value page of ids
	constexpr uint32 ChunkSize = TPartitionedSparseArray<int32>::ChunkSize;
	const uint32 A0 = Store.Add(100, 1);
	const uint32 B0 = Store.Add(200, 2);
	CHECK_EQUAL(A0, 0u);
	CHECK_EQUAL(B0, ChunkSize);
	CHECK_EQUAL(Store.GetPartition(A0), 1);
	CHECK_EQUAL(Store.GetPartition(B0), 2);
	CHECK_EQUAL(Store[A0], 100);
	CHECK_EQUAL(Store[B0], 200);

	// Fill partition 1's chunk; the next allocation carves a new chunk for the same partition
	for (uint32 Index = 1; Index < ChunkSize; ++Index)
	{
		Store.Add(100 + static_cast<int32>(Index), 1);
	}
	const uint32 ANext = Store.Add(999, 1);
	CHECK_EQUAL(ANext, 2 * ChunkSize);
	CHECK_EQUAL(Store.GetPartition(ANext), 1);
	CHECK_EQUAL(Store.GetUsedCount(), ChunkSize + 2);

	// Ids freed across the words of a chunk, in one batch
	const uint32 BatchIds[] = {3, ChunkSize / 2, ChunkSize - 1};
	Store.RemoveAtBatch(UE_ARRAY_COUNT(BatchIds), [&BatchIds](const int32 BatchIndex) { return BatchIds[BatchIndex]; });
	CHECK_FALSE(Store.IsValidIndex(static_cast<int32>(ChunkSize / 2)));
	CHECK_EQUAL(Store.GetUsedCount(), ChunkSize - 1);
	for (int32 BatchIndex = 0; BatchIndex < UE_ARRAY_COUNT(BatchIds); ++BatchIndex)
	{
		const uint32 ReusedId = Store.Add(7, 1);
		CHECK((ReusedId == BatchIds[0] || ReusedId == BatchIds[1] || ReusedId == BatchIds[2]));
	}

	// Free-slot reuse within a partition's chunk
	Store.RemoveAt(5);
	CHECK_EQUAL(Store.IsValidIndex(5), false);
	const uint32 Reused = Store.Add(555, 1);
	CHECK_EQUAL(Reused, 5u);
	CHECK_EQUAL(Store.IsValidIndex(5), true);

	// Empty-chunk recycling: partition 2's chunk fully freed, unbound, then re-bound to partition 3
	Store.RemoveAt(B0);
	CHECK_EQUAL(Store.GetPartition(B0), static_cast<int32>(INDEX_NONE));
	const uint32 C0 = Store.Add(300, 3);
	CHECK_EQUAL(C0 / ChunkSize, 1u);
	CHECK_EQUAL(Store.GetPartition(C0), 3);

	// Default partition (id 0)
	const uint32 D0 = Store.Add(7);
	CHECK_EQUAL(Store.GetPartition(D0), 0);

	// Element types smaller than the freed-slot link: the slots grow to hold it, the elements need no padding
	struct FEmptyElement {};
	TPartitionedSparseArray<FEmptyElement> EmptyStore;
	const uint32 E0 = EmptyStore.Add(FEmptyElement());
	const uint32 E1 = EmptyStore.Add(FEmptyElement());
	EmptyStore.RemoveAt(E0);
	CHECK_EQUAL(EmptyStore.Add(FEmptyElement()), E0);
	CHECK_EQUAL(EmptyStore.Add(FEmptyElement()), E1 + 1);
	CHECK_EQUAL(EmptyStore.GetUsedCount(), 3u);

	// A non-trivially destructible element: only the live ones are destructed with the store
	int32 NumLiveElements = 0;
	struct FCountedElement
	{
		explicit FCountedElement(int32& InNumLive) : NumLive(&InNumLive) { ++*NumLive; }
		FCountedElement(const FCountedElement& Other) : NumLive(Other.NumLive) { ++*NumLive; }
		~FCountedElement() { --*NumLive; }
		int32* NumLive;
	};
	{
		TPartitionedSparseArray<FCountedElement> CountedStore;
		CountedStore.Emplace(0, NumLiveElements);
		const uint32 Removed = CountedStore.Emplace(0, NumLiveElements);
		CountedStore.Emplace(0, NumLiveElements);
		CountedStore.RemoveAt(Removed);
		CHECK_EQUAL(NumLiveElements, 2);
	}
	CHECK_EQUAL(NumLiveElements, 0);
}

/** Second producer type used to check that a lane lists only the creators declaring it. Any empty struct works
 *  as a producer type. */
struct FOtherTestProducerType {};

TEST_CASE("StateStreamCreator", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;

	TArray<uint32> CreatedIds;

	// Captureless: converts to the FGetProducerTypeIdFunction function pointer the creator stores.
	auto TestLane = []() -> uint32 { return GetProducerTypeId<FTestProducerType>(); };
	auto OtherLane = []() -> uint32 { return GetProducerTypeId<FOtherTestProducerType>(); };

	// Declared out of id order, to check the list sorts them whatever the static init order.
	FStateStreamCreator Creator1(1, TestLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(1); return nullptr; });
	FStateStreamCreator Creator2(3, TestLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(3); return nullptr; });
	FStateStreamCreator Creator3(2, TestLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(2); return nullptr; });
	FStateStreamCreator Creator4(0, TestLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(0); return nullptr; });
	FStateStreamCreator Creator5(4, TestLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(4); return nullptr; });
	FStateStreamCreator Creator6(5, OtherLane, [&CreatedIds]() -> IStateStream* { CreatedIds.Add(5); return nullptr; });

	// Each lane lists its own declarations in id order, and declaring creates nothing.
	TArray<uint32> TestLaneIds;
	FStateStreamCreator::GetDeclaredStreamIds(TestLane(), TestLaneIds);
	CHECK(TestLaneIds == TArray<uint32>({0, 1, 2, 3, 4}));

	TArray<uint32> OtherLaneIds;
	FStateStreamCreator::GetDeclaredStreamIds(OtherLane(), OtherLaneIds);
	CHECK(OtherLaneIds == TArray<uint32>({5}));
	CHECK(CreatedIds.IsEmpty());

	uint32 LaneId = 0;
	CHECK(FStateStreamCreator::FindDeclaredLaneId(5, LaneId));
	CHECK_EQUAL(LaneId, OtherLane());
	CHECK_FALSE(FStateStreamCreator::FindDeclaredLaneId(6, LaneId));

	// Creating runs only the matching declaration; an undeclared id creates nothing.
	CHECK(FStateStreamCreator::CreateStateStream(3) == nullptr);
	CHECK(CreatedIds == TArray<uint32>({3}));
	CHECK(FStateStreamCreator::CreateStateStream(6) == nullptr);
	CHECK(CreatedIds == TArray<uint32>({3}));
}
namespace UE::StateStream
{
	/** State stream base entity */
	struct FStateStreamBaseEntity
	{
		FStateStreamBaseEntity() {}
		static inline constexpr const TCHAR* DebugName = TEXT("StateStreamBaseEntity");

		uint32 EntityIndex = 0;
	};

	/** A second entity type, so two streams can be registered at once: a stream is looked up by its
	 *  entity type's id, so two streams of the SAME entity type would collide. */
	struct FStateStreamSecondEntity
	{
		FStateStreamSecondEntity() {}
		static inline constexpr const TCHAR* DebugName = TEXT("StateStreamSecondEntity");

		uint32 EntityIndex = 0;
	};

	/** An entity type without data: everything it carries lives in its components. */
	struct FStateStreamEmptyEntity
	{
		static inline constexpr const TCHAR* DebugName = TEXT("StateStreamEmptyEntity");
	};

	/** State stream base component */
	template<typename ComponentType, int32 Id>
	struct TStateStreamBaseComponent
	{
		TStateStreamBaseComponent() : ComponentData(0) {}
		TStateStreamBaseComponent(const ComponentType& InComponentData) : ComponentData(InComponentData)
		{}
		
		static inline constexpr const TCHAR* DebugName = TEXT("FStateStreamBaseComponent");
		
		ComponentType ComponentData;
	};
	
	template<typename ComponentType, int32 Id>
	FORCEINLINE void StateStreamInterpolate(const FStateStreamInterpolateContext& Context, TStateStreamBaseComponent<ComponentType, Id>& Out, 
		const TStateStreamBaseComponent<ComponentType, Id>& From, const TStateStreamBaseComponent<ComponentType, Id>& To)
	{
		StateStreamInterpolate(Context, Out.ComponentData, From.ComponentData, To.ComponentData);
	}
}

namespace
{
	/** Between producer ticks: whether the newest closed tick wrote the entity's component (the producer reads that tick's
	 *  values then, see ReadComponentData) */
	template<typename ComponentType>
	bool IsWrittenByNewestTick(const UE::StateStream::TStateStreamHandle<UE::StateStream::FStateStreamBaseEntity>& EntityHandle)
	{
		using namespace UE::StateStream;
		const TRefCountPtr<Private::TProducerPublishedTick<FStateStreamBaseEntity>> NewestTick =
			GetProducerProxy(*EntityHandle.GetStateStream()).GetProducerTick<EComponentTickType::Newest>();
		const Private::FTickBaseState* NewestValues = NewestTick->TickUpdates.FindComponentValues(
			Private::TProducerComponentState<FStateStreamBaseEntity, ComponentType>::TypeId);
		if (!EntityHandle.ReadComponentData<ComponentType>() || !NewestValues)
		{
			return false;
		}

		// The tick lists the page when it changed it, with the entities it wrote
		const int32 EntityIndex = EntityHandle.GetEntityIndex();
		const auto* const TickPage = static_cast<const Private::TTickComponentState<ComponentType>*>(NewestValues)->FindTickPage(EntityIndex >> Private::ValuePageShift);
		return TickPage && ((TickPage->WrittenMask >> (EntityIndex & (Private::ValuePageSize - 1))) & 1) != 0;
	}
}

TEST_CASE("StateStream::EntitySetup", "[StateStream]")
{
	UE::StateStream::TEntityStateStream<UE::StateStream::FStateStreamBaseEntity>* StateStreamPtr = new UE::StateStream::TEntityStateStream<UE::StateStream::FStateStreamBaseEntity>();
	UE::StateStream::TEntityStateStream<UE::StateStream::FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<UE::StateStream::FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<UE::StateStream::FStateStreamManager>();
	UE::StateStream::FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	UE::StateStream::FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	// Single-threaded test: the consumer takes delivery of published ticks at BeginFrame, which on one
	// thread is the same instant the producer closed them.
	UE::StateStream::FStateStreamConsumer Consumer(ManagerPtr, UE::StateStream::GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	
	using FComponentTypeA = UE::StateStream::TStateStreamBaseComponent<float,3>;
	using FComponentTypeB = UE::StateStream::TStateStreamBaseComponent<float,6>;
	using FComponentTypeC = UE::StateStream::TStateStreamBaseComponent<float,12>;
	using FComponentTypeD = UE::StateStream::TStateStreamBaseComponent<float,34>;
	
	auto CheckComponentMask = [](const UE::StateStream::TStateStreamHandle<UE::StateStream::FStateStreamBaseEntity>& EntityHandle, 
		const bool bModifiedA, const bool bModifiedB, const bool bModifiedC, const bool bModifiedD, 
		const bool bValidA, const bool bValidB, const bool bValidC, const bool bValidD)
		{
			CHECK_EQUAL(IsWrittenByNewestTick<FComponentTypeA>(EntityHandle), bModifiedA);
			CHECK_EQUAL(IsWrittenByNewestTick<FComponentTypeB>(EntityHandle), bModifiedB);
			CHECK_EQUAL(IsWrittenByNewestTick<FComponentTypeC>(EntityHandle), bModifiedC);
			CHECK_EQUAL(IsWrittenByNewestTick<FComponentTypeD>(EntityHandle), bModifiedD);
	
			CHECK_EQUAL((EntityHandle.ReadComponentData<FComponentTypeA>() != nullptr), bValidA);
			CHECK_EQUAL((EntityHandle.ReadComponentData<FComponentTypeB>() != nullptr), bValidB);
			CHECK_EQUAL((EntityHandle.ReadComponentData<FComponentTypeC>() != nullptr), bValidC);
			CHECK_EQUAL((EntityHandle.ReadComponentData<FComponentTypeD>() != nullptr), bValidD);
		};
	
	// Tick 1
	
	Producer.BeginProducerTick();
	auto EntityHandleA = GetProducerProxy(StateStream).AddEntityData(UE::StateStream::FStateStreamBaseEntity());
	EntityHandleA.SetComponentData(FComponentTypeA(1.0f));
	EntityHandleA.SetComponentData(FComponentTypeB(2.0f));
	Producer.EndProducerTick(10);
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);
	CHECK(EntityHandleA.IsEntityValid());
	
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>()), 1);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>()), 1);
	
	CHECK(!GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick);

	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickIndex, 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickTime, 10.0f);
	
	CheckComponentMask(EntityHandleA, true, true, false, false, true, true, false, false);
	
	// Tick 2
	
	Producer.BeginProducerTick();
	auto EntityHandleB = GetProducerProxy(StateStream).AddEntityData(UE::StateStream::FStateStreamBaseEntity());
	auto EntityHandleC = GetProducerProxy(StateStream).AddEntityData(UE::StateStream::FStateStreamBaseEntity());
	EntityHandleA.SetComponentData(FComponentTypeA(3.0f));
	EntityHandleB.SetComponentData(FComponentTypeC(1.0f));
	Producer.EndProducerTick(100);
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 3);
	CHECK(EntityHandleB.IsEntityValid());
	CHECK(EntityHandleC.IsEntityValid());
	
	// The producer counts the entities holding a value, however many ticks keep older ones

	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>()), 1);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>()), 1);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>()), 1);
	
	CHECK(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick.IsValid());

	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickIndex, 2);
	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickTime, 100.0f);
	
	CheckComponentMask(EntityHandleA, true, false, false, false, true, true, false, false);
	CheckComponentMask(EntityHandleB, false, false, true, false, false, false, true, false);
	CheckComponentMask(EntityHandleC, false, false, false, false, false, false, false, false);
	
	// Tick 3
	
	Producer.BeginProducerTick();
	auto EntityHandleD = GetProducerProxy(StateStream).AddEntityData(UE::StateStream::FStateStreamBaseEntity());
	EntityHandleD.SetComponentData(FComponentTypeB(1.0f));
	EntityHandleC.SetComponentData(FComponentTypeD(5.0f));
	Producer.EndProducerTick(200);
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 4);
	CHECK(EntityHandleD.IsEntityValid());
	
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>()), 1);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>()), 2);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>()), 1);
	CHECK_EQUAL((GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeD>()), 1);
	
	CHECK(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick.IsValid());
	
	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickIndex, 3);
	CHECK_EQUAL(GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->TickTime, 200.0f);
	
	CheckComponentMask(EntityHandleA, false, false, false, false, true, true, false, false);
	CheckComponentMask(EntityHandleB, false, false, false, false, false, false, true, false);
	CheckComponentMask(EntityHandleC, false, false, false, true, false, false, false, true);
	CheckComponentMask(EntityHandleD, false, true, false, false, false, true, false, false);
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 3);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 0);
	
	// Interpolate 1
	
	Consumer.BeginConsumerFrame(5.0f);
	Consumer.EndConsumerFrame();
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 3);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 1);
	
	// Render-side stored counts are the values the consumer holds itself: this frame's blends, the components created after
	// the lerp start (shown as written) included. The values it applied are the ticks', which its start pages point into. At
	// t=5 (before the first keyframe) everything snaps -> the t=10 keyframe's A and B of entity A are applied, nothing is
	// blended. Data correctness is asserted separately via GetComponentData.
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 0);

	// Interpolate 2
	
	Consumer.BeginConsumerFrame(55.0f);
	Consumer.EndConsumerFrame();
	
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 1);
	
	// A changes between the t=10 and t=100 keyframes -> blended from its applied t=10 value. B keeps its applied t=10 value,
	// not blended. C was created on the t=100 keyframe, after the lerp start -> shown as written, in the blend.
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 0);

	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Oldest>()->NextTick,
	  GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Interpolated>(),
	  GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetInterpolatedTime(), 55.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeA>(EntityHandleA.GetEntityIndex()).ComponentData, 2.0f);
	
	// Dirty means the value shown changed this frame: B, created on the t=10 keyframe and shown since t=5, is not
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeA>(), 1);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeB>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeB>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeC>(), 1);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeD>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeD>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleA.GetEntityIndex()), true);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleA.GetEntityIndex()), false);

	// Interpolate 3
	
	Consumer.BeginConsumerFrame(150.0f);
	Consumer.EndConsumerFrame();

	// The consumer let go of tick 1, but the producer only reclaims it when it next opens a tick
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 1);
	
	// Nothing changes between the t=100 and t=200 keyframes: A, B (entity A) and C keep their applied values, the ticks'.
	// Entity D's B and entity C's D were created on the t=200 keyframe, after the lerp start -> shown as written, in the blend:
	// the consumer's only values.
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 1);

	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 3);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Oldest>(), GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>()->PreviousTick);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Interpolated>(), GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>());
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetInterpolatedTime(), 150.0f);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeA>(), 1);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeB>(), 1);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeC>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeD>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeD>(), 1);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeA>(EntityHandleA.GetEntityIndex()).ComponentData, 3.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeB>(EntityHandleA.GetEntityIndex()).ComponentData, 2.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeC>(EntityHandleB.GetEntityIndex()).ComponentData, 1.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeD>(EntityHandleC.GetEntityIndex()).ComponentData, 5.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeB>(EntityHandleD.GetEntityIndex()).ComponentData, 1.0f);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleA.GetEntityIndex()), true);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleA.GetEntityIndex()), false);

	// Interpolate 4: settle exactly on the last published tick (t=200). Rendering past it (e.g. 250)
	// is disallowed: you can't interpolate toward a keyframe that hasn't been published yet.

	Consumer.BeginConsumerFrame(200.0f);
	Consumer.EndConsumerFrame();

	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeD>(), 1);

	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 3);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Oldest>(), GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>());
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<UE::StateStream::EComponentTickType::Interpolated>(), GetProducerProxy(StateStream).GetProducerTick<UE::StateStream::EComponentTickType::Newest>());
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetInterpolatedTime(), 200.0f);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeA>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeA>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeB>(), 2);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeB>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeC>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeC>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidComponents<FComponentTypeD>(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FComponentTypeD>(), 0);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeA>(EntityHandleA.GetEntityIndex()).ComponentData, 3.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeB>(EntityHandleA.GetEntityIndex()).ComponentData, 2.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeC>(EntityHandleB.GetEntityIndex()).ComponentData, 1.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeD>(EntityHandleC.GetEntityIndex()).ComponentData, 5.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FComponentTypeB>(EntityHandleD.GetEntityIndex()).ComponentData, 1.0f);
	
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleA.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleA.GetEntityIndex()), false);

	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleB.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleB.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleB.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleB.GetEntityIndex()), false);

	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleC.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleC.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleC.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleC.GetEntityIndex()), false);

	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeA>(EntityHandleD.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeB>(EntityHandleD.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeC>(EntityHandleD.GetEntityIndex()), false);
	CHECK_EQUAL(GetConsumerProxy(StateStream).HasDirtyComponent<FComponentTypeD>(EntityHandleD.GetEntityIndex()), false);
	
	// Ids are handed out in dynamic-initialization order, which the standard leaves unspecified, so only check
	// they are dense and distinct, not which type got which id.
	const uint32 ComponentTypeIds[] =
	{
		UE::StateStream::Private::TProducerComponentState<UE::StateStream::FStateStreamBaseEntity,UE::StateStream::TStateStreamBaseComponent<float,3>>::TypeId,
		UE::StateStream::Private::TProducerComponentState<UE::StateStream::FStateStreamBaseEntity,UE::StateStream::TStateStreamBaseComponent<float,6>>::TypeId,
		UE::StateStream::Private::TProducerComponentState<UE::StateStream::FStateStreamBaseEntity,UE::StateStream::TStateStreamBaseComponent<float,9>>::TypeId,
		UE::StateStream::Private::TProducerComponentState<UE::StateStream::FStateStreamBaseEntity,UE::StateStream::TStateStreamBaseComponent<float,12>>::TypeId,
		UE::StateStream::Private::TProducerComponentState<UE::StateStream::FStateStreamBaseEntity,UE::StateStream::TStateStreamBaseComponent<float,34>>::TypeId,
	};
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(ComponentTypeIds); ++Index)
	{
		CHECK(ComponentTypeIds[Index] < static_cast<uint32>(UE::StateStream::TEntityStateStream<UE::StateStream::FStateStreamBaseEntity>::MaxComponentTypes));
		for (int32 OtherIndex = Index + 1; OtherIndex < UE_ARRAY_COUNT(ComponentTypeIds); ++OtherIndex)
		{
			CHECK(ComponentTypeIds[Index] != ComponentTypeIds[OtherIndex]);
		}
	}

	auto EnqueueQueryFunction = [&EntityHandleA](const float ComponentValueA, const float ComponentValueB)
	{
		EntityHandleA.EnqueueQuerySystem<"UpdateBaseComponent", FTestConsumerType>(ComponentValueA, ComponentValueB,  [](
		const UE::StateStream::FStateStreamBaseEntity& EntityData, const float& InterpValueA, const float& InterpValueB)
		{
			CHECK_EQUAL(InterpValueA, 35.0f);
			CHECK_EQUAL(InterpValueB, 45.0f);
		});
	};
	
	Producer.BeginProducerTick();

	// Ticks 1 and 2 are reclaimed now: the consumer landed exactly on tick 3, so it no longer lerps from tick 2
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FComponentTypeA>(), 1);

	EnqueueQueryFunction(30.0f, 40.0f);
	Producer.EndProducerTick(300);
	
	Producer.BeginProducerTick();
	EnqueueQueryFunction(40.0f, 50.0f);
	Producer.EndProducerTick(400);
	
	Consumer.BeginConsumerFrame(350.0f);
	Consumer.ExecuteRegisteredSystems();
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityHandleA.ReleaseEntityData();
	EntityHandleB.ReleaseEntityData();
	EntityHandleC.ReleaseEntityData();
	EntityHandleD.ReleaseEntityData();
	Producer.EndProducerTick(500);


}

TEST_CASE("StateStream::FilteredEntities", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Filter;

	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompB = TStateStreamBaseComponent<float, 6>;
	using FCompC = TStateStreamBaseComponent<float, 12>;
	using FCompD = TStateStreamBaseComponent<float, 34>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	// Single-threaded test: the consumer takes delivery of published ticks at BeginFrame.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Source types are id partitions established at creation; EntityC stays default (no source).
	struct FSourceA {};
	struct FSourceB {};

	// Tick 1: EntityA with FCompA + FCompB, minted from source A
	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData<FSourceA>(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityA.SetComponentData(FCompB(2.0f));
	Producer.EndProducerTick(10);

	// Tick 2: add EntityB (FCompC) from source B; dirty EntityA's FCompA
	Producer.BeginProducerTick();
	auto EntityB = GetProducerProxy(StateStream).AddEntityData<FSourceB>(FStateStreamBaseEntity());
	EntityB.SetComponentData(FCompC(10.0f));
	EntityA.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(100);

	// Tick 3: add EntityC (FCompD); add FCompB to EntityB; add EntityE (FCompA) from source A, dynamic: its id is in another
	// value page than EntityA's, its source the same
	Producer.BeginProducerTick();
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityC.SetComponentData(FCompD(20.0f));
	EntityB.SetComponentData(FCompB(30.0f));
	auto EntityE = GetProducerProxy(StateStream).AddEntityData<FSourceA>(FStateStreamBaseEntity(), EEntityMobility::Dynamic);
	EntityE.SetComponentData(FCompA(40.0f));
	CHECK_NOT_EQUAL(EntityE.GetEntityIndex() >> Private::ValuePageShift, EntityA.GetEntityIndex() >> Private::ValuePageShift);
	Producer.EndProducerTick(200);

	// Consume to a render frame with a mix of valid/dirty + freshly created entities
	Consumer.BeginConsumerFrame(150.0f);
	Consumer.EndConsumerFrame();

	// Collect the entity indices visited for a given filter expression.
	auto Collect = [&StateStream](const auto& Expr)
	{
		TArray<int32> Out;
		GetConsumerProxy(StateStream).QueryFilteredEntities(Expr,
			[&Out](const TComponentIterator<FStateStreamBaseEntity>& It, bool, bool, bool)
			{
				Out.Add(It.GetEntityIndex());
			});
		Out.Sort();
		return Out;
	};

	// Independently compute the expected set by applying a predicate over the alive entities.
	auto Expected = [&StateStream](auto Predicate)
	{
		TArray<int32> Out;
		const Private::TEntityConsumerProxy<FStateStreamBaseEntity>& Proxy = GetConsumerProxy(StateStream);
		Proxy.GetValidItems().ForEachSetWord([&Out, &Predicate](const int32 WordIndex, uint64 Bits)
		{
			for (; Bits; Bits &= Bits - 1)
			{
				const int32 Index = (WordIndex << 6) + static_cast<int32>(FMath::CountTrailingZeros64(Bits));
				if (Predicate(Index))
				{
					Out.Add(Index);
				}
			}
		});
		Out.Sort();
		return Out;
	};

	// Per-entity leaf predicates, sourced from the (independently tested) render proxy accessors.
	auto IsValidA = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndex); };
	auto IsValidB = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasValidComponent<FCompB>(EntityIndex); };
	auto IsValidC = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasValidComponent<FCompC>(EntityIndex); };
	auto IsDirtyA = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndex); };
	auto IsDirtyC = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasDirtyComponent<FCompC>(EntityIndex); };
	auto IsCreated = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityIndex); };
	auto IsDeleted = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndex); };
	auto IsDirtyEntity = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Dirty, EntityIndex); };
	auto IsSourceA = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).GetSourceType(EntityIndex) == GetSourceTypeId<FSourceA>(); };
	auto IsSourceB = [&StateStream](int32 EntityIndex){ return GetConsumerProxy(StateStream).GetSourceType(EntityIndex) == GetSourceTypeId<FSourceB>(); };
	CHECK(IsSourceA(static_cast<int32>(EntityE.GetEntityIndex())));

	// Leaves
	CHECK((Collect(Valid<FCompA>) == Expected([&IsValidA](int32 EntityIndex){ return IsValidA(EntityIndex); })));
	CHECK((Collect(Dirty<FCompA>) == Expected([&IsDirtyA](int32 EntityIndex){ return IsDirtyA(EntityIndex); })));
	CHECK((Collect(Created)      == Expected([&IsCreated](int32 EntityIndex){ return IsCreated(EntityIndex); })));
	CHECK((Collect(Deleted)      == Expected([&IsDeleted](int32 EntityIndex){ return IsDeleted(EntityIndex); })));
	CHECK((Collect(Updated)      == Expected([&IsDirtyEntity](int32 EntityIndex){ return IsDirtyEntity(EntityIndex); })));

	// Composition: Or, And, Not
	CHECK((Collect(Valid<FCompA> || Valid<FCompC>) == Expected([&IsValidA, &IsValidC](int32 EntityIndex){ return IsValidA(EntityIndex) || IsValidC(EntityIndex); })));
	CHECK((Collect(Dirty<FCompA> && Valid<FCompB>) == Expected([&IsDirtyA, &IsValidB](int32 EntityIndex){ return IsDirtyA(EntityIndex) && IsValidB(EntityIndex); })));
	CHECK((Collect(!Dirty<FCompA>)                == Expected([&IsDirtyA](int32 EntityIndex){ return !IsDirtyA(EntityIndex); })));

	// Full example from the design: ((A.dirty || B.valid) && C.dirty) || Entity.created
	CHECK((Collect((Dirty<FCompA> || Valid<FCompB>) && Dirty<FCompC> || Created)
		== Expected([&IsCreated, &IsDirtyA, &IsDirtyC, &IsValidB](int32 EntityIndex){ return ((IsDirtyA(EntityIndex) || IsValidB(EntityIndex)) && IsDirtyC(EntityIndex)) || IsCreated(EntityIndex); })));

	// Source leaves: the entity id's partition, established at creation (AddEntityData<FSourceX>).
	// Built word-aligned from the partitioned store's chunk bindings and ANDed with the valid set.
	CHECK((Collect(Source<FSourceA>)                    == Expected([&IsSourceA](int32 EntityIndex){ return IsSourceA(EntityIndex); })));
	CHECK((Collect(Source<FSourceA> || Source<FSourceB>) == Expected([&IsSourceA, &IsSourceB](int32 EntityIndex){ return IsSourceA(EntityIndex) || IsSourceB(EntityIndex); })));
	CHECK((Collect(Source<FSourceA> && Dirty<FCompA>)     == Expected([&IsDirtyA, &IsSourceA](int32 EntityIndex){ return IsSourceA(EntityIndex) && IsDirtyA(EntityIndex); })));

	// The iterator-side source query agrees with the proxy accessor over visited entities.
	GetConsumerProxy(StateStream).QueryFilteredEntities(Valid<FCompA> || Valid<FCompC> || Valid<FCompD>,
		[&IsSourceA, &IsSourceB](const TComponentIterator<FStateStreamBaseEntity>& It, bool, bool, bool)
		{
			CHECK_EQUAL(It.HasSourceType<FSourceA>(), IsSourceA(It.GetEntityIndex()));
			CHECK_EQUAL(It.HasSourceType<FSourceB>(), IsSourceB(It.GetEntityIndex()));
		});

	// Leaf cardinality ties back to the independently asserted Num* accessors.
	CHECK_EQUAL(Collect(Valid<FCompA>).Num(), GetConsumerProxy(StateStream).NumValidComponents<FCompA>());
	CHECK_EQUAL(Collect(Dirty<FCompA>).Num(), GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>());

	// Iterator wiring: index + component access by const reference.
	GetConsumerProxy(StateStream).QueryFilteredEntities(Valid<FCompA>,
		[&StateStream](const TComponentIterator<FStateStreamBaseEntity>& It, bool, bool, bool)
		{
			CHECK(It.HasValidComponent<FCompA>());
			CHECK_EQUAL(It.GetComponentData<FCompA>().ComponentData, GetConsumerProxy(StateStream).GetComponentData<FCompA>(It.GetEntityIndex()).ComponentData);
		});

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	EntityC.ReleaseEntityData();
	EntityE.ReleaseEntityData();
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::ConsumerPublication", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// Producers and consumers share the manager and outlive no part of it, so it is held shared.
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// Closing a tick hands the batch to the lane's consumer, and BeginFrame is what makes it visible
	// to interpolation. Interpolating without taking delivery would find no valid tick at all.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 1);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	// One frame takes delivery of both batches, then interpolates halfway between the two keyframes.
	Consumer.BeginConsumerFrame(150);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 15.0f);
	Consumer.ExecuteRegisteredSystems();
	Consumer.EndConsumerFrame();

	// A tick closed after that frame is only visible to the next one.
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(30.0f));
	Producer.EndProducerTick(300);

	Consumer.BeginConsumerFrame(300);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 30.0f);
	Consumer.EndConsumerFrame();

	// Release inside a tick: removal is a component-style write, so it needs an open one. Skipping this
	// trips the handle-leak ensure in ~TStateStreamHandle.
	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(400);

	// Releasing the lane leaves it free for another consumer to take over.
	Consumer.RemoveStateStream(StateStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 0);
}

TEST_CASE("StateStream::SnappedComponentShowsTickValue", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	static_assert(CSnapsValues<FSnappedArrayValue> && CSnapsValues<TArray<int32>> && CSnapsValues<uint32>);
	static_assert(!CSnapsValues<FCompA> && !CSnapsValues<float> && !CSnapsValues<TArray<float>> && !CSnapsValues<FTransform>);

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto Moved = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto Deleted = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Moved.SetComponentData(FSnappedArrayValue{ { 1, 2, 3 } });
	Moved.SetComponentData(FCompA(10.0f));
	Deleted.SetComponentData(FSnappedArrayValue{ { 7 } });
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	auto Created = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Moved.SetComponentData(FSnappedArrayValue{ { 4, 5, 6, 7 } });
	Moved.SetComponentData(FCompA(20.0f));
	Created.SetComponentData(FSnappedArrayValue{ { 9 } });
	Deleted.ReleaseEntityData();
	Producer.EndProducerTick(200);

	// Between the ticks: the snapped component shows the newer tick's value itself, the producer's own memory, not a copy; the
	// blended one blends
	Consumer.BeginConsumerFrame(150);
	const auto& Proxy = GetConsumerProxy(StateStream);
	const FSnappedArrayValue& MovedValue = Proxy.GetComponentData<FSnappedArrayValue>(Moved.GetEntityIndex());
	CHECK(MovedValue.Values == TArray<int32>({ 4, 5, 6, 7 }));
	CHECK(&MovedValue == Moved.ReadComponentData<FSnappedArrayValue>());
	CHECK_EQUAL(Proxy.GetComponentData<FCompA>(Moved.GetEntityIndex()).ComponentData, 15.0f);
	CHECK(Proxy.GetComponentData<FSnappedArrayValue>(Created.GetEntityIndex()).Values == TArray<int32>({ 9 }));
	CHECK(&Proxy.GetComponentData<FSnappedArrayValue>(Created.GetEntityIndex()) == Created.ReadComponentData<FSnappedArrayValue>());
	// An entity deleted since shows no component, snapped or blended alike: its last visit is the deleted walk
	CHECK(Proxy.GetComponentData<FSnappedArrayValue>(Deleted.GetEntityIndex()).Values.IsEmpty());

	// A dirty walk shows the same values
	int32 NumWalked = 0;
	GetConsumerProxy(StateStream).QueryComponentData<FSnappedArrayValue>([&NumWalked, &Moved](const FSnappedArrayValue& Value, const int32 EntityIndex, bool, bool)
	{
		++NumWalked;
		if (EntityIndex == static_cast<int32>(Moved.GetEntityIndex()))
		{
			CHECK(&Value == Moved.ReadComponentData<FSnappedArrayValue>());
		}
	}, true /*bDirtyData*/);
	CHECK(NumWalked >= 2);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Moved.ReleaseEntityData();
	Created.ReleaseEntityData();
	Producer.EndProducerTick(300);
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::SnappedComponentDirtyOnce", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Whether the entity's component is dirty in the frame the consumer is in
	const auto IsDirty = [&StateStream]<typename ComponentType>(const int32 EntityIndex)
	{
		bool bDirty = false;
		GetConsumerProxy(StateStream).template QueryComponentData<ComponentType>([&bDirty, EntityIndex](const ComponentType&, const int32 WalkedIndex, bool, bool)
		{
			bDirty |= WalkedIndex == EntityIndex;
		}, true /*bDirtyData*/);
		return bDirty;
	};

	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FSnappedArrayValue{ { 1 } });
	Entity.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	const int32 EntityIndex = static_cast<int32>(Entity.GetEntityIndex());
	CHECK(IsDirty.operator()<FSnappedArrayValue>(EntityIndex));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.SetComponentData(FSnappedArrayValue{ { 2 } });
	Entity.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	// Several frames between the same two ticks: the snapped value shows the newer write from the first one on, so only that
	// frame changes it (a one-shot payload, such as a GPU writer, runs once). The blended value changes every frame.
	const TPair<StateStreamTime, bool> Frames[] = { { 130, true }, { 160, false }, { 200, false } };
	for (const TPair<StateStreamTime, bool>& Frame : Frames)
	{
		Consumer.BeginConsumerFrame(Frame.Key);
		CHECK(GetConsumerProxy(StateStream).GetComponentData<FSnappedArrayValue>(EntityIndex).Values == TArray<int32>({ 2 }));
		CHECK_EQUAL(IsDirty.operator()<FSnappedArrayValue>(EntityIndex), Frame.Value);
		CHECK(IsDirty.operator()<FCompA>(EntityIndex));
		Consumer.EndConsumerFrame();
	}

	// A frame landing on a tick it did not blend toward shows the write as it is applied
	Producer.BeginProducerTick();
	Entity.SetComponentData(FSnappedArrayValue{ { 3 } });
	Producer.EndProducerTick(300);
	Consumer.BeginConsumerFrame(300);
	CHECK(IsDirty.operator()<FSnappedArrayValue>(EntityIndex));
	Consumer.EndConsumerFrame();

	// No write since: nothing changes
	Producer.BeginProducerTick();
	Producer.EndProducerTick(400);
	Consumer.BeginConsumerFrame(400);
	CHECK(!IsDirty.operator()<FSnappedArrayValue>(EntityIndex));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(500);
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::FrameOnTickShowsTick", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Three ticks, all published before the frames: a frame on a tick's time must not take the next one
	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FSnappedArrayValue{ { 1 } });
	Entity.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndex = static_cast<int32>(Entity.GetEntityIndex());
	for (int32 TickIndex = 2; TickIndex <= 3; ++TickIndex)
	{
		Producer.BeginProducerTick();
		Entity.SetComponentData(FSnappedArrayValue{ { TickIndex } });
		Entity.SetComponentData(FCompA(10.0f * TickIndex));
		Producer.EndProducerTick(100 * TickIndex);
	}

	// On a tick's time, the snapped value and the blended one both show that tick; between two ticks, the snapped one the newer
	struct FFrameValues
	{
		StateStreamTime FrameTime;
		int32 SnappedValue;
		float BlendedValue;
	};
	const FFrameValues Frames[] = { { 100, 1, 10.0f }, { 200, 2, 20.0f }, { 250, 3, 25.0f }, { 300, 3, 30.0f } };
	for (const FFrameValues& Frame : Frames)
	{
		Consumer.BeginConsumerFrame(Frame.FrameTime);
		CHECK(GetConsumerProxy(StateStream).GetComponentData<FSnappedArrayValue>(EntityIndex).Values == TArray<int32>({ Frame.SnappedValue }));
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData, Frame.BlendedValue);
		Consumer.EndConsumerFrame();
	}

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(400);
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::KeptValuesRecycled", "[StateStream]")
{
	using namespace UE::StateStream;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// A kept value overwritten every tick, as a display list is: once a tick retires, the next overwrite in place gets a value back
	// released, its reference let go of and its memory kept
	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	constexpr int32 NumTicks = 8;
	TWeakPtr<int32> TickReferences[NumTicks];
	int32 ArrivedCapacity[NumTicks] = {};
	int32 ArrivedNum[NumTicks] = {};
	for (int32 TickIndex = 0; TickIndex < NumTicks; ++TickIndex)
	{
		if (TickIndex > 0)
		{
			Producer.BeginProducerTick();
		}
		TSharedPtr<int32> SharedReference = MakeShared<int32>(TickIndex);
		TickReferences[TickIndex] = SharedReference;
		Entity.OverwriteComponentData([TickIndex, &ArrivedCapacity, &ArrivedNum, SharedReference](FReleasedArrayValue& Value)
		{
			ArrivedCapacity[TickIndex] = Value.Values.Max();
			ArrivedNum[TickIndex] = Value.Values.Num();
			Value.Values.Reset();
			Value.Values.AddZeroed(64);
			Value.SharedReference = SharedReference;
		});
		Producer.EndProducerTick(100 * (TickIndex + 1));
		Consumer.BeginConsumerFrame(100 * (TickIndex + 1));
		Consumer.EndConsumerFrame();
	}

	// Every overwrite arrives empty; the last ones with the memory of a retired tick's value
	for (int32 TickIndex = 0; TickIndex < NumTicks; ++TickIndex)
	{
		CHECK_EQUAL(ArrivedNum[TickIndex], 0);
	}
	CHECK(ArrivedCapacity[NumTicks - 1] >= 64);
	CHECK(ArrivedCapacity[NumTicks - 2] >= 64);

	// The references of the retired ticks' values were let go of as those ticks retired, not when the memory was reused
	CHECK_FALSE(TickReferences[0].IsValid());
	CHECK_FALSE(TickReferences[NumTicks - 4].IsValid());
	CHECK(TickReferences[NumTicks - 1].IsValid());

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(100 * (NumTicks + 1));
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::ConsumerLaneHandover", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer FirstConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	FirstConsumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	FirstConsumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 10.0f);
	FirstConsumer.EndConsumerFrame();

	// A recreated scene's order: the old consumer releases the lane, the producer keeps ticking, then the
	// new one claims it. Ticks closed in the gap must reach the new consumer, not be dropped.
	FirstConsumer.RemoveStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(25.0f));
	Producer.EndProducerTick(250);

	FStateStreamConsumer SecondConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	SecondConsumer.AddStateStream(StateStreamPtr);
	CHECK_EQUAL(SecondConsumer.GetStateStream<FStateStreamBaseEntity>(), &StateStream);

	SecondConsumer.BeginConsumerFrame(250);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Published>()->TickTime, 250);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 25.0f);
	SecondConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);

	SecondConsumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::ConsumerLaneReservation", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	// A consumer destroyed between its reservation and its claim must stop being a publish target.
	{
		FStateStreamConsumer AbandonedConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
		AbandonedConsumer.ReserveStateStream(StateStreamPtr);
	}

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	// A new scene's deferred claim: the held tick is handed over at the reservation and later ticks queue
	// behind it, so the consumer receives them in close order even though it claims afterwards.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.ReserveStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(25.0f));
	Producer.EndProducerTick(250);

	Consumer.AddStateStream(StateStreamPtr);

	Consumer.BeginConsumerFrame(250);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Published>()->TickTime, 250);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 25.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::ReservationOverlapsHolder", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer OldConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	OldConsumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	OldConsumer.BeginConsumerFrame();
	OldConsumer.EndConsumerFrame();

	// A recreated scene reserves while the old consumer of the same type still holds the streams. Ticks closed in
	// the overlap must reach the new consumer too: the old one drops its queued batches when it releases.
	FStateStreamConsumer NewConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	NewConsumer.ReserveStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(30.0f));
	Producer.EndProducerTick(300);

	OldConsumer.RemoveStateStream(StateStreamPtr);
	NewConsumer.AddStateStream(StateStreamPtr);

	NewConsumer.BeginConsumerFrame();
	CHECK_EQUAL(NewConsumer.GetInterpolationTime(), 300);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 30.0f);
	NewConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(400);

	NewConsumer.RemoveStateStream(StateStreamPtr);
}

/** A consumer type that leaves the streams, and may come back later */
struct FLeavingConsumerType {};

TEST_CASE("StateStream::LeftConsumerTypeLetsLaneClose", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	const uint32 LeavingTypeId = GetConsumerTypeId<FLeavingConsumerType>();

	FStateStreamConsumer StayingConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	StayingConsumer.AddStateStream(StateStreamPtr);
	TUniquePtr<FStateStreamConsumer> LeavingConsumer = MakeUnique<FStateStreamConsumer>(ManagerPtr, LeavingTypeId);
	LeavingConsumer->AddStateStream(StateStreamPtr);

	// A page of quiet entities, written once: it ends up held by its base alone, which only a join tick lists again. Then an
	// entity written every tick, in the next page.
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> QuietEntities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < ValuePageSize; ++Index)
	{
		QuietEntities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		QuietEntities.Last().SetComponentData(FCompA(float(Index)));
	}
	auto MovingEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	MovingEntity.SetComponentData(FCompA(0.0f));
	Producer.EndProducerTick(1.0);
	StayingConsumer.BeginConsumerFrame(1.0);
	StayingConsumer.EndConsumerFrame();
	LeavingConsumer->BeginConsumerFrame(1.0);
	LeavingConsumer->EndConsumerFrame();

	// The leaving type's scene goes: its proxy keeps the ticks until the stream holds many, then lets go of them
	LeavingConsumer->RemoveStateStream(StateStreamPtr);
	LeavingConsumer.Reset();
	const int32 NumTicks = TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning + 20;
	for (int32 TickIndex = 2; TickIndex <= NumTicks; ++TickIndex)
	{
		Producer.BeginProducerTick();
		MovingEntity.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(double(TickIndex));
		StayingConsumer.BeginConsumerFrame(double(TickIndex));
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(MovingEntity.GetEntityIndex()).ComponentData, float(TickIndex));
		StayingConsumer.EndConsumerFrame();
	}
	CHECK(GetConsumerProxy(StateStream, LeavingTypeId).IsDropped());
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() < uint32(TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning));

	// The type comes back: its proxy asks for a join tick, and shows nothing until the next close is one
	FStateStreamConsumer ReturningConsumer(ManagerPtr, LeavingTypeId);
	ReturningConsumer.AddStateStream(StateStreamPtr);
	TEntityConsumerProxy<FStateStreamBaseEntity>& ReturningProxy = GetConsumerProxy(StateStream, LeavingTypeId);
	CHECK_FALSE(ReturningProxy.IsDropped());
	ReturningConsumer.BeginConsumerFrame(double(NumTicks));
	CHECK(ReturningProxy.GetConsumerTick<EComponentTickType::Published>() == nullptr);
	ReturningConsumer.EndConsumerFrame();

	// The join tick: every live entity is created for it, with its current value, the quiet page's from its base
	const double JoinTime = double(NumTicks + 1);
	Producer.BeginProducerTick();
	MovingEntity.SetComponentData(FCompA(1000.0f));
	Producer.EndProducerTick(JoinTime);
	StayingConsumer.BeginConsumerFrame(JoinTime);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(EEntityTagType::Created, QuietEntities[0].GetEntityIndex()));
	StayingConsumer.EndConsumerFrame();
	ReturningConsumer.BeginConsumerFrame(JoinTime);
	REQUIRE(ReturningProxy.GetConsumerTick<EComponentTickType::Published>() != nullptr);
	CHECK_EQUAL(ReturningProxy.GetComponentData<FCompA>(MovingEntity.GetEntityIndex()).ComponentData, 1000.0f);
	for (int32 Index = 0; Index < ValuePageSize; ++Index)
	{
		const int32 EntityIndex = QuietEntities[Index].GetEntityIndex();
		CHECK(ReturningProxy.HasValidComponent<FCompA>(EntityIndex));
		CHECK(ReturningProxy.HasEntityTag(EEntityTagType::Created, EntityIndex));
		CHECK_EQUAL(ReturningProxy.GetComponentData<FCompA>(EntityIndex).ComponentData, float(Index));
	}
	CHECK(ReturningProxy.HasEntityTag(EEntityTagType::Created, MovingEntity.GetEntityIndex()));
	ReturningConsumer.EndConsumerFrame();

	// From then on, as any consumer: the creations were shown once
	Producer.BeginProducerTick();
	MovingEntity.SetComponentData(FCompA(1001.0f));
	Producer.EndProducerTick(JoinTime + 1.0);
	ReturningConsumer.BeginConsumerFrame(JoinTime + 1.0);
	CHECK_EQUAL(ReturningProxy.GetComponentData<FCompA>(MovingEntity.GetEntityIndex()).ComponentData, 1001.0f);
	CHECK_EQUAL(ReturningProxy.GetComponentData<FCompA>(QuietEntities[3].GetEntityIndex()).ComponentData, 3.0f);
	CHECK_FALSE(ReturningProxy.HasEntityTag(EEntityTagType::Created, QuietEntities[3].GetEntityIndex()));
	ReturningConsumer.EndConsumerFrame();
	StayingConsumer.BeginConsumerFrame(JoinTime + 1.0);
	StayingConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& QuietEntity : QuietEntities)
	{
		QuietEntity.ReleaseEntityData();
	}
	MovingEntity.ReleaseEntityData();
	Producer.EndProducerTick(JoinTime + 2.0);
	ReturningConsumer.RemoveStateStream(StateStreamPtr);
	StayingConsumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::UnconsumedStreamRetiresTicks", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// No consumer ever reads the stream (a world without a scene): its ticks are kept for a first consumer, until it holds
	// many, then retired
	Producer.BeginProducerTick();
	auto QuietEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	QuietEntity.SetComponentData(FCompA(7.0f));
	auto MovingEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	MovingEntity.SetComponentData(FCompA(0.0f));
	Producer.EndProducerTick(1.0);
	const int32 NumTicks = 3 * TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning;
	uint32 MaxRetainedTicks = 0;
	for (int32 TickIndex = 2; TickIndex <= NumTicks; ++TickIndex)
	{
		Producer.BeginProducerTick();
		MovingEntity.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(double(TickIndex));
		MaxRetainedTicks = FMath::Max(MaxRetainedTicks, GetProducerProxy(StateStream).NumProducerTicks());
	}
	CHECK(MaxRetainedTicks <= uint32(TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning) + 1);
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() < uint32(TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning));

	// A first consumer starts from a join tick: both entities created, with their current values
	FStateStreamConsumer LateConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	LateConsumer.AddStateStream(StateStreamPtr);
	const double JoinTime = double(NumTicks + 1);
	Producer.BeginProducerTick();
	MovingEntity.SetComponentData(FCompA(1000.0f));
	Producer.EndProducerTick(JoinTime);
	LateConsumer.BeginConsumerFrame(JoinTime);
	TEntityConsumerProxy<FStateStreamBaseEntity>& ConsumerProxy = GetConsumerProxy(StateStream);
	REQUIRE(ConsumerProxy.GetConsumerTick<EComponentTickType::Published>() != nullptr);
	CHECK(ConsumerProxy.HasEntityTag(EEntityTagType::Created, QuietEntity.GetEntityIndex()));
	CHECK(ConsumerProxy.HasEntityTag(EEntityTagType::Created, MovingEntity.GetEntityIndex()));
	CHECK_EQUAL(ConsumerProxy.GetComponentData<FCompA>(QuietEntity.GetEntityIndex()).ComponentData, 7.0f);
	CHECK_EQUAL(ConsumerProxy.GetComponentData<FCompA>(MovingEntity.GetEntityIndex()).ComponentData, 1000.0f);
	LateConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	QuietEntity.ReleaseEntityData();
	MovingEntity.ReleaseEntityData();
	Producer.EndProducerTick(JoinTime + 1.0);
	LateConsumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::StalledConsumerKeepsTicks", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto MovingEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	MovingEntity.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(1.0);
	Consumer.BeginConsumerFrame(1.0);
	Consumer.EndConsumerFrame();

	// The consumer stops collecting while subscribed: no cap, the producer keeps every tick (and warns as they double)
	const int32 NumTicks = 3 * TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> SpawnedEntities;
	for (int32 TickIndex = 2; TickIndex <= NumTicks; ++TickIndex)
	{
		Producer.BeginProducerTick();
		MovingEntity.SetComponentData(FCompA(float(TickIndex)));
		if (TickIndex % 50 == 0)
		{
			SpawnedEntities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
			SpawnedEntities.Last().SetComponentData(FCompA(-float(TickIndex)));
		}
		Producer.EndProducerTick(double(TickIndex));
	}
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() >= uint32(NumTicks - 1));

	// It resumes: every tick since its last frame is applied, then let go of
	TEntityConsumerProxy<FStateStreamBaseEntity>& ConsumerProxy = GetConsumerProxy(StateStream);
	Consumer.BeginConsumerFrame(double(NumTicks));
	CHECK_EQUAL(ConsumerProxy.GetComponentData<FCompA>(MovingEntity.GetEntityIndex()).ComponentData, float(NumTicks));
	for (const TStateStreamHandle<FStateStreamBaseEntity>& SpawnedEntity : SpawnedEntities)
	{
		CHECK(ConsumerProxy.HasEntityTag(EEntityTagType::Created, SpawnedEntity.GetEntityIndex()));
		CHECK(ConsumerProxy.HasValidComponent<FCompA>(SpawnedEntity.GetEntityIndex()));
	}
	Consumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	MovingEntity.SetComponentData(FCompA(0.0f));
	Producer.EndProducerTick(double(NumTicks + 1));
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() <= 2u);

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& SpawnedEntity : SpawnedEntities)
	{
		SpawnedEntity.ReleaseEntityData();
	}
	MovingEntity.ReleaseEntityData();
	Producer.EndProducerTick(double(NumTicks + 2));
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::QuietSealDropsGoneConsumer", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	TUniquePtr<FStateStreamConsumer> Consumer = MakeUnique<FStateStreamConsumer>(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer->AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto MovingEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	MovingEntity.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(1.0);
	Consumer->BeginConsumerFrame(1.0);
	Consumer->EndConsumerFrame();

	// The consumer stops collecting while subscribed: the producer keeps every tick
	const int32 NumTicks = TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning + 20;
	for (int32 TickIndex = 2; TickIndex <= NumTicks; ++TickIndex)
	{
		Producer.BeginProducerTick();
		MovingEntity.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(double(TickIndex));
	}
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() >= uint32(NumTicks - 1));

	// Its scene goes, and nothing writes the stream anymore. A seal has nothing to publish, and still works on a stream
	// holding many ticks: the close finds no consumer of the type left, and its proxy lets go of them.
	Consumer->RemoveStateStream(StateStreamPtr);
	Consumer.Reset();
	Producer.BeginProducerTick();
	Producer.SealProducerTick(double(NumTicks));
	CHECK(Producer.IsInTick());
	CHECK(GetConsumerProxy(StateStream).IsDropped());
	CHECK(GetProducerProxy(StateStream).NumProducerTicks() < uint32(TEntityStateStream<FStateStreamBaseEntity>::RetainedTicksWarning));

	MovingEntity.ReleaseEntityData();
	Producer.EndProducerTick(double(NumTicks + 1));
}

TEST_CASE("StateStream::RemovedLaneFreesTarget", "[StateStream]")
{
	using namespace UE::StateStream;

	// The target is the oldest time across the lanes read
	FConsumerFrameTime FrameTime;
	FrameTime.PublishLaneTime(0, 100.0);
	FrameTime.PublishLaneTime(1, 200.0);
	CHECK_EQUAL(FrameTime.PublishedTime.load(), StateStreamTime(100.0));
	CHECK_FALSE(FrameTime.IsTimePublished(200.0));

	// The lane holding it back is read no more: the target moves to the other lane's time, with no publish from it
	FrameTime.RemoveLane(0);
	CHECK_EQUAL(FrameTime.PublishedTime.load(), StateStreamTime(200.0));
	CHECK(FrameTime.IsTimePublished(200.0));
	CHECK_FALSE(FrameTime.IsTimePublished(300.0));

	// A lane never published changes nothing, and with no lane left the target stays where it was
	FrameTime.RemoveLane(7);
	CHECK_EQUAL(FrameTime.PublishedTime.load(), StateStreamTime(200.0));
	FrameTime.RemoveLane(1);
	CHECK_EQUAL(FrameTime.PublishedTime.load(), StateStreamTime(200.0));
	CHECK(FrameTime.IsTimePublished(300.0));
}

TEST_CASE("StateStream::LateConsumerTypeJoins", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer FirstConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	FirstConsumer.AddStateStream(StateStreamPtr);

	// The first consumer reads every tick: the producer retires the stream's first ticks
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	TStateStreamHandle<FStateStreamBaseEntity> EntityB;
	for (int32 TickIndex = 1; TickIndex <= 4; ++TickIndex)
	{
		Producer.BeginProducerTick();
		if (TickIndex == 1)
		{
			EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
			EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
			EntityB.SetComponentData(FCompA(7.0f));
		}
		EntityA.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(double(TickIndex));
		FirstConsumer.BeginConsumerFrame(double(TickIndex));
		FirstConsumer.EndConsumerFrame();
	}

	// A consumer type never seen before joins: it starts from a join tick, not from the retired first tick
	FStateStreamConsumer LateConsumer(ManagerPtr, GetConsumerTypeId<FLeavingConsumerType>());
	LateConsumer.AddStateStream(StateStreamPtr);
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(5.0f));
	Producer.EndProducerTick(5.0);
	FirstConsumer.BeginConsumerFrame(5.0);
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(5.0);
	TEntityConsumerProxy<FStateStreamBaseEntity>& LateProxy = GetConsumerProxy(StateStream, GetConsumerTypeId<FLeavingConsumerType>());
	REQUIRE(LateProxy.GetConsumerTick<EComponentTickType::Published>() != nullptr);
	CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 5.0f);
	CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityB.GetEntityIndex()).ComponentData, 7.0f);
	CHECK(LateProxy.HasEntityTag(EEntityTagType::Created, EntityB.GetEntityIndex()));
	LateConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(6.0);
	LateConsumer.RemoveStateStream(StateStreamPtr);
	FirstConsumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::LogPageCloses", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// The log's line runs for a page written whole, which keeps its sparse block, then for pages written in part, moved to
	// dense ones
	IConsoleVariable* const LogPageCloses = IConsoleManager::Get().FindConsoleVariable(TEXT("r.StateStream.LogPageCloses"));
	REQUIRE(LogPageCloses != nullptr);
	const int32 SavedLevel = LogPageCloses->GetInt();
	LogPageCloses->Set(1, ECVF_SetByCode);
	ON_SCOPE_EXIT
	{
		LogPageCloses->Set(SavedLevel, ECVF_SetByCode);
	};
	struct FCapturedLines : public FOutputDevice
	{
		virtual void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category == FName(TEXT("LogStateStream")))
			{
				Lines.Add(Text);
			}
		}
		TArray<FString> Lines;
	};
	FCapturedLines CapturedLines;
	GLog->AddOutputDevice(&CapturedLines);
	ON_SCOPE_EXIT
	{
		GLog->RemoveOutputDevice(&CapturedLines);
	};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	for (int32 TickIndex = 1; TickIndex <= 6; ++TickIndex)
	{
		Producer.BeginProducerTick();
		if (TickIndex == 1)
		{
			for (int32 Index = 0; Index < 70; ++Index)
			{
				Entities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
			}
		}
		for (int32 Index = 0; Index < Entities.Num(); Index += (TickIndex == 1 ? 1 : 9))
		{
			Entities[Index].SetComponentData(FCompA(float(TickIndex)));
		}
		Producer.EndProducerTick(double(TickIndex));
		Consumer.BeginConsumerFrame(double(TickIndex));
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entities[9].GetEntityIndex()).ComponentData, float(TickIndex));
		Consumer.EndConsumerFrame();
	}

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(7.0);
	Consumer.RemoveStateStream(StateStreamPtr);

	CHECK(CapturedLines.Lines.ContainsByPredicate([](const FString& Line) { return Line.Contains(TEXT("Changed pages=2 Written pages=2 Entities written=70")); }));
	CHECK(CapturedLines.Lines.ContainsByPredicate([](const FString& Line) { return Line.Contains(TEXT("Moved=8")); }));
}

TEST_CASE("StateStream::QuietPagesKeepBlocks", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// A few entities of one page, added over consecutive ticks and then never written again, like the lights of a level
	constexpr int32 NumEntities = 12;
	constexpr int32 NumAddTicks = 4;
	TStateStreamHandle<FStateStreamBaseEntity> Entities[NumEntities];
	const auto RunTick = [&](const int32 TickIndex, const TFunctionRef<void()>& Writes)
	{
		Producer.BeginProducerTick();
		Writes();
		Producer.EndProducerTick(TickIndex * 100.0);
		Consumer.BeginConsumerFrame(TickIndex * 100.0);
		Consumer.EndConsumerFrame();
	};
	for (int32 AddTick = 0; AddTick < NumAddTicks; ++AddTick)
	{
		RunTick(AddTick + 1, [&]
		{
			for (int32 EntityIndex = AddTick; EntityIndex < NumEntities; EntityIndex += NumAddTicks)
			{
				Entities[EntityIndex] = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
				Entities[EntityIndex].SetComponentData(FCompA(float(EntityIndex)));
			}
		});
	}

	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);
	const auto FindNewestValues = [&Entities, ComponentStore]()
	{
		TArray<const FCompA*> NewestValues;
		for (const TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
		{
			NewestValues.Add(ComponentStore->FindNewestValue(Entity.GetEntityIndex()));
		}
		return NewestValues;
	};
	const TArray<const FCompA*> AddedValues = FindNewestValues();
	CHECK_FALSE(AddedValues.Contains(nullptr));

	// Unwritten, the page's values stay where their ticks wrote them, in a block per adding tick, shared by the producer and the
	// consumer: the quiet ticks hold nothing of the component, and copy nothing. The one sparse block the writes went through
	// is free again.
	for (int32 TickIndex = NumAddTicks + 1; TickIndex <= 40; ++TickIndex)
	{
		RunTick(TickIndex, [] {});
	}
	CHECK(FindNewestValues() == AddedValues);
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), 1);
	CHECK(GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Newest>()->TickUpdates.FindComponentValues(
		Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>::TypeId) == nullptr);

	// A write after goes to a block of its own, the others of its page still read where they were
	RunTick(41, [&]
	{
		Entities[3].ModifyComponentData([](FCompA& Component) { Component.ComponentData = 30.0f; });
		CHECK_EQUAL(Entities[4].ReadComponentData<FCompA>()->ComponentData, 4.0f);
	});
	CHECK_EQUAL(Entities[3].ReadComponentData<FCompA>()->ComponentData, 30.0f);
	CHECK_EQUAL(Entities[4].ReadComponentData<FCompA>()->ComponentData, 4.0f);
	for (int32 TickIndex = 42; TickIndex <= 50; ++TickIndex)
	{
		RunTick(TickIndex, [] {});
	}
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entities[3].GetEntityIndex()).ComponentData, 30.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entities[4].GetEntityIndex()).ComponentData, 4.0f);

	// Quiet again: the write is in a block of its own, the page's other entities read theirs where they were
	for (int32 TickIndex = 51; TickIndex <= 80; ++TickIndex)
	{
		RunTick(TickIndex, [] {});
	}
	TArray<const FCompA*> WrittenValues = FindNewestValues();
	CHECK(WrittenValues[3] != AddedValues[3]);
	WrittenValues[3] = AddedValues[3];
	CHECK(WrittenValues == AddedValues);
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), 1);
	CHECK_EQUAL(Entities[3].ReadComponentData<FCompA>()->ComponentData, 30.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entities[3].GetEntityIndex()).ComponentData, 30.0f);

	RunTick(81, [&]
	{
		for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
		{
			Entity.ReleaseEntityData();
		}
	});
}

TEST_CASE("StateStream::StatTimings", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	struct FTimingsTestProducerType {};

	class FCaptureDebugRenderer : public IStateStreamDebugRenderer
	{
	public:
		virtual void DrawText(const FStringView& Text, const FColor& Color) override
		{
			Lines.Add(FString(Text));
		}

		virtual void DrawRow(TConstArrayView<FStringView> Values, const FColor& LabelColor, const FColor& ValueColor, int32 Repetition) override
		{
			TArray<FString>& Row = Rows.AddDefaulted_GetRef();
			for (const FStringView& Value : Values)
			{
				Row.Add(FString(Value));
			}
		}

		TArray<FString> Lines;
		TArray<TArray<FString>> Rows;
	};

	// The timings only run while the stat is shown, and average over a window of frames: the test moves the frame counter
	const uint64 SavedFrameCounter = GFrameCounter;
	ON_SCOPE_EXIT
	{
		GFrameCounter = SavedFrameCounter;
	};
	FStateStreamTimings& Timings = IStateStreamDebugRenderer::GetDebugTimings();

	// The timings are one instance for the process, and the tests don't advance the frame counter: one that drew or marked the stat
	// earlier in the run left it gathering every consumer frame since. Far past any frame drawn before, the stat is hidden and the
	// first draw below restarts the window, its counts dropped.
	GFrameCounter = SavedFrameCounter + 1000000;
	FCaptureDebugRenderer FirstDraw;
	Timings.DrawDebugTimings(FirstDraw);
	Timings.MarkActive();

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	ManagerPtr->RegisterStateStream<FTimingsTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTimingsTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TStateStreamHandle<FStateStreamBaseEntity> Entity;
	for (int32 TickIndex = 1; TickIndex <= 2; ++TickIndex)
	{
		Producer.BeginProducerTick();
		if (!Entity.IsHandleValid())
		{
			Entity = GetProducerProxy(*StateStreamPtr).AddEntityData(FStateStreamBaseEntity());
		}
		Entity.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(TickIndex * 100.0);
		Consumer.BeginConsumerFrame(TickIndex * 100.0);
		Consumer.ExecuteRegisteredSystems();
		Consumer.EndConsumerFrame();
	}

	// The stat drawn each frame of a window (hidden frames restart it): then the producer and the consumer each have a row
	FCaptureDebugRenderer Draw;
	for (uint64 Frame = 0; Frame < FStateStreamTimings::WindowFrames; ++Frame)
	{
		++GFrameCounter;
		Timings.MarkActive();
		Draw.Lines.Reset();
		Draw.Rows.Reset();
		Timings.DrawDebugTimings(Draw);
	}
	const TArray<FString>* ProducerRow = Draw.Rows.FindByPredicate([](const TArray<FString>& Row) { return Row[0].Contains(TEXT("FTimingsTestProducerType")); });
	const TArray<FString>* ConsumerRow = Draw.Rows.FindByPredicate([](const TArray<FString>& Row) { return Row[0].Contains(TEXT("FTestConsumerType")); });
	REQUIRE(ProducerRow != nullptr);
	REQUIRE(ConsumerRow != nullptr);
	CHECK_EQUAL(ProducerRow->Num(), 6);
	CHECK_EQUAL(ConsumerRow->Num(), 6);

	// Two ticks and two frames over a window of WindowFrames frames
	const FString PassesPerFrame = FString::Printf(TEXT("%.1f"), 2.0 / double(FStateStreamTimings::WindowFrames));
	CHECK_EQUAL((*ProducerRow)[1], PassesPerFrame);
	CHECK_EQUAL((*ConsumerRow)[1], PassesPerFrame);

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(300.0);
}

TEST_CASE("StateStream::DebugSnapshotFromProducerThread", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// No thread validator: whichever thread opens the tick produces, here a worker while the overlay draws on this one.
	struct FSnapshotTestProducerType {};

	class FCaptureDebugRenderer : public IStateStreamDebugRenderer
	{
	public:
		virtual void DrawText(const FStringView& Text, const FColor& Color) override
		{
			Lines.Add(FString(Text));
		}

		virtual void DrawRow(TConstArrayView<FStringView> Values, const FColor& LabelColor, const FColor& ValueColor, int32 Repetition) override
		{
			TArray<FString>& Row = Rows.AddDefaulted_GetRef();
			for (const FStringView& Value : Values)
			{
				Row.Add(FString(Value));
			}
		}

		TArray<FString> Lines;
		TArray<TArray<FString>> Rows;
	};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FSnapshotTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FSnapshotTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	IConsoleVariable* ExpandCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.StateStream.DebugExpand"));
	REQUIRE(ExpandCVar);
	const FString OriginalExpand = ExpandCVar->GetString();
	ExpandCVar->Set(TEXT("*"), ECVF_SetByCode);
	ON_SCOPE_EXIT
	{
		ExpandCVar->Set(*OriginalExpand, ECVF_SetByCode);
	};

	// The first draw only asks for snapshots: the producer builds one at its next close.
	FCaptureDebugRenderer FirstDraw;
	GetProducerProxy(StateStream).RenderDebugData(FirstDraw);
	CHECK(FirstDraw.Rows.IsEmpty());

	TStateStreamHandle<FStateStreamBaseEntity> Entities[3];
	{
		FThread ProducerThread(TEXT("StateStreamSnapshotProducer"), [&Producer, &StateStream, &Entities]()
		{
			Producer.BeginProducerTick();
			for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
			{
				Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
				Entity.SetComponentData(FCompA(1.0f));
			}
			Producer.EndProducerTick(100);
		});
		ProducerThread.Join();
	}

	FCaptureDebugRenderer SecondDraw;
	GetProducerProxy(StateStream).RenderDebugData(SecondDraw);
	REQUIRE(SecondDraw.Lines.Num() > 0);
	CHECK(SecondDraw.Lines.Last().Contains(TEXT("Entities: 3")));
	REQUIRE(SecondDraw.Rows.Num() == 1);
	CHECK_EQUAL(SecondDraw.Rows[0][1], FString(TEXT("3")));
	CHECK_EQUAL(SecondDraw.Rows[0][5], FString(TEXT("3")));
	CHECK_EQUAL(SecondDraw.Rows[0][6], FString(TEXT("3")));

	// The overlay keeps drawing while the producer ticks on its own thread: they only share the snapshot. The
	// producer waits for the first draw, so the two always overlap. The consumer runs no frame, so nothing retires
	// ticks, and the release runs on the producing thread anyway.
	constexpr int32 LastTickIndex = 100;
	std::atomic<bool> bHasDrawn = false;
	std::atomic<bool> bProducerDone = false;
	{
		FThread ProducerThread(TEXT("StateStreamSnapshotProducer"), [&Producer, &Entities, &bHasDrawn, &bProducerDone]()
		{
			while (!bHasDrawn.load(std::memory_order_acquire))
			{
				FPlatformProcess::SleepNoStats(0.0f);
			}
			for (int32 TickIndex = 2; TickIndex < LastTickIndex; ++TickIndex)
			{
				Producer.BeginProducerTick();
				for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
				{
					Entity.SetComponentData(FCompA(float(TickIndex)));
				}
				Producer.EndProducerTick(TickIndex * 100.0);
			}

			Producer.BeginProducerTick();
			for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
			{
				Entity.ReleaseEntityData();
			}
			Producer.EndProducerTick(LastTickIndex * 100.0);
			bProducerDone.store(true, std::memory_order_release);
		});
		int32 NumDraws = 0;
		while (!bProducerDone.load(std::memory_order_acquire))
		{
			FCaptureDebugRenderer Draw;
			GetProducerProxy(StateStream).RenderDebugData(Draw);
			++NumDraws;
			bHasDrawn.store(true, std::memory_order_release);
		}
		ProducerThread.Join();
		CHECK(NumDraws > 0);
		CHECK_FALSE(Producer.IsInTick());
	}
}

TEST_CASE("StateStream::MultipleConsumerTypes", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	const uint32 SecondTypeId = GetConsumerTypeId<FTestSecondConsumerType>();

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	FStateStreamConsumer SecondConsumer(ManagerPtr, SecondTypeId);
	SecondConsumer.AddStateStream(StateStreamPtr);

	int32 Count = 0;
	int32 SecondCount = 0;

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	// Same payload name for both types: the consumer type is part of the payload type, so these are two systems.
	EntityA.EnqueueQuerySystem<"UpdateBaseComponent", FTestConsumerType>(1.0f, 2.0f,
		[&Count](const FStateStreamBaseEntity&, const float&, const float&) { ++Count; });
	EntityA.EnqueueQuerySystem<"UpdateBaseComponent", FTestSecondConsumerType>(1.0f, 2.0f,
		[&SecondCount](const FStateStreamBaseEntity&, const float&, const float&) { ++SecondCount; });
	Producer.EndProducerTick(100);

	// A system belongs to the consumer type it was enqueued for, so the other type never runs it.
	Consumer.BeginConsumerFrame(100);
	Consumer.ExecuteRegisteredSystems();
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(Count, 1);
	CHECK_EQUAL(SecondCount, 0);

	SecondConsumer.BeginConsumerFrame(100);
	SecondConsumer.ExecuteRegisteredSystems();
	SecondConsumer.EndConsumerFrame();
	CHECK_EQUAL(Count, 1);
	CHECK_EQUAL(SecondCount, 1);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(30.0f));
	Producer.EndProducerTick(300);

	// Every closed tick reaches both types, and each reads it through its own proxy at its own pace.
	Consumer.BeginConsumerFrame(150);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 15.0f);
	Consumer.EndConsumerFrame();

	SecondConsumer.BeginConsumerFrame(300);
	CHECK_EQUAL(GetConsumerProxy(StateStream, SecondTypeId).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 30.0f);
	SecondConsumer.EndConsumerFrame();

	// The slower type still lerps from tick 100, so nothing is reclaimed although the faster one is done with it.
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 3);
	EntityA.SetComponentData(FCompA(40.0f));
	Producer.EndProducerTick(400);

	Consumer.BeginConsumerFrame(400);
	Consumer.EndConsumerFrame();
	SecondConsumer.BeginConsumerFrame(400);
	SecondConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(500);
}

TEST_CASE("StateStream::ReleasedConsumerTypeKeepsItsProxy", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	const uint32 SecondTypeId = GetConsumerTypeId<FTestSecondConsumerType>();

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	{
		FStateStreamConsumer SecondConsumer(ManagerPtr, SecondTypeId);
		SecondConsumer.AddStateStream(StateStreamPtr);
		Producer.BeginProducerTick();
		Producer.EndProducerTick(150);
		SecondConsumer.BeginConsumerFrame(150);
		CHECK(GetConsumerProxy(StateStream, SecondTypeId).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityA.GetEntityIndex()));
		CHECK_EQUAL(GetConsumerProxy(StateStream, SecondTypeId).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 10.0f);
		SecondConsumer.EndConsumerFrame();
	}

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();

	// A type whose consumer is gone keeps its proxy for the next one, so its last retained tick stays
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 2);
	EntityA.SetComponentData(FCompA(30.0f));
	Producer.EndProducerTick(300);

	// A consumer of that type coming back takes the proxy over and reads on from where it stopped
	FStateStreamConsumer ReturningConsumer(ManagerPtr, SecondTypeId);
	ReturningConsumer.AddStateStream(StateStreamPtr);
	Producer.BeginProducerTick();
	Producer.EndProducerTick(400);
	ReturningConsumer.BeginConsumerFrame(400);
	CHECK(!GetConsumerProxy(StateStream, SecondTypeId).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityA.GetEntityIndex()));
	CHECK_EQUAL(GetConsumerProxy(StateStream, SecondTypeId).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 30.0f);
	ReturningConsumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(400);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(500);
}

TEST_CASE("StateStream::LaneThreadValidatorWrite", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// FTestProducerType validates like the game producer: the tick is opened on the game thread, and a worker
	// may write only once it tags itself EParallelGameThread, as the engine's parallel GT paths do.
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	CHECK(IsInGameThread());
	Producer.BeginProducerTick();

	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	bool bWorkerWasParallelGameThread = false;
	{
		// A real thread is needed, not just a tag scope on this one: the test's main thread is already
		// tagged EGameThread, and a fresh thread starts untagged like a task-graph worker.
		FThread WorkerThread(TEXT("StateStreamFakeWorker"), [&StateStream, &EntityA, &bWorkerWasParallelGameThread]()
		{
			FTaskTagScope WorkerScope(ETaskTag::EParallelGameThread);
			bWorkerWasParallelGameThread = IsInParallelGameThread();

			EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
			EntityA.SetComponentData(FCompA(5.0f));
		});
		WorkerThread.Join();
	}
	// Catch2 assertions are not thread-safe, so the worker only records what it saw.
	CHECK(bWorkerWasParallelGameThread);
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 5.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

namespace
{
	/** Values of a component on a tick that are not exactly one per expected entity, plus the expected entities with
	 *  no value */
	template<typename ComponentType>
	int32 CountSlotUpdateMismatches(const UE::StateStream::Private::TEntityProducerProxy<UE::StateStream::FStateStreamBaseEntity>& Game,
		const UE::StateStream::Private::FProducerTickUpdates& TickUpdates, const TSet<int32>& ExpectedEntities)
	{
		using namespace UE::StateStream::Private;
		const TTickComponentState<ComponentType>* ComponentValues = static_cast<const TTickComponentState<ComponentType>*>(
			TickUpdates.FindComponentValues(TProducerComponentState<UE::StateStream::FStateStreamBaseEntity, ComponentType>::TypeId));
		if (!ComponentValues || !Game.template GetComponentArray<ComponentType>())
		{
			return ExpectedEntities.Num();
		}

		TSet<int32> SeenEntities;
		int32 NumMismatches = 0;
		for (const typename TTickComponentState<ComponentType>::FTickValuePage& TickPage : ComponentValues->TickPages)
		{
			for (uint64 Bits = TickPage.WrittenMask; Bits; Bits &= Bits - 1)
			{
				const int32 EntityIndex = (TickPage.PageIndex << ValuePageShift) | static_cast<int32>(FMath::CountTrailingZeros64(Bits));
				bool bIsAlreadySeen = false;
				SeenEntities.Add(EntityIndex, &bIsAlreadySeen);
				if (bIsAlreadySeen || !ExpectedEntities.Contains(EntityIndex))
				{
					++NumMismatches;
				}
			}
		}
		return NumMismatches + (ExpectedEntities.Num() - SeenEntities.Intersect(ExpectedEntities).Num());
	}
}

TEST_CASE("StateStream::ParallelWritersTickUpdates", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompB = TStateStreamBaseComponent<float, 4>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	constexpr int32 NumEntities = 65536;
	constexpr int32 NumWorkers = 4;
	constexpr int32 NumWritesPerEntity = 3;

	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Handles;
	Handles.Reserve(NumEntities);
	Producer.BeginProducerTick();
	for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
	{
		Handles.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Handles.Last().SetComponentData(FCompA(0.0f));
	}
	Producer.EndProducerTick(100);
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	// Workers write disjoint entities several times, and race to add a component type no tick has seen yet
	Producer.BeginProducerTick();
	{
		TArray<TUniquePtr<FThread>> Workers;
		for (int32 WorkerIndex = 0; WorkerIndex < NumWorkers; ++WorkerIndex)
		{
			Workers.Add(MakeUnique<FThread>(TEXT("StateStreamParallelWriter"), [&Handles, WorkerIndex]()
			{
				FTaskTagScope WorkerScope(ETaskTag::EParallelGameThread);
				for (int32 Write = 0; Write < NumWritesPerEntity; ++Write)
				{
					for (int32 EntityIndex = WorkerIndex; EntityIndex < NumEntities; EntityIndex += NumWorkers)
					{
						Handles[EntityIndex].ModifyComponentData([EntityIndex, Write](FCompA& Component)
						{
							Component.ComponentData = float(EntityIndex * 10 + Write);
						});
						if (EntityIndex % 2 == 0)
						{
							Handles[EntityIndex].SetComponentData(FCompB(float(EntityIndex)));
						}
					}
				}
			}));
		}
		for (TUniquePtr<FThread>& Worker : Workers)
		{
			Worker->Join();
		}
	}
	Producer.EndProducerTick(200);

	// One update per written entity and component, whatever the number of writes and writers
	const Private::TEntityProducerProxy<FStateStreamBaseEntity>& Game = GetProducerProxy(StateStream);
	const Private::FProducerTickUpdates& TickUpdates = Game.GetProducerTick<EComponentTickType::Newest>()->TickUpdates;
	TSet<int32> AllEntities;
	TSet<int32> EvenEntities;
	for (int32 LoopIndex = 0; LoopIndex < NumEntities; ++LoopIndex)
	{
		AllEntities.Add(Handles[LoopIndex].GetEntityIndex());
		if (LoopIndex % 2 == 0)
		{
			EvenEntities.Add(Handles[LoopIndex].GetEntityIndex());
		}
	}
	CHECK_EQUAL(CountSlotUpdateMismatches<FCompA>(Game, TickUpdates, AllEntities), 0);
	CHECK_EQUAL(CountSlotUpdateMismatches<FCompB>(Game, TickUpdates, EvenEntities), 0);

	Consumer.BeginConsumerFrame(200);
	int32 NumWrongValues = 0;
	for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
	{
		if (GetConsumerProxy(StateStream).GetComponentData<FCompA>(Handles[EntityIndex].GetEntityIndex()).ComponentData != float(EntityIndex * 10 + NumWritesPerEntity - 1))
		{
			++NumWrongValues;
		}
	}
	CHECK_EQUAL(NumWrongValues, 0);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Handle : Handles)
	{
		Handle.ReleaseEntityData();
	}
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::SuccessivePassesWriteOneEntity", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// Several writes of one entity in one tick: a modify starts from the tick's earlier write of the entity. Two parallel passes,
	// one after the other (two ParallelFors on the game thread), may give the entity to two different worker threads: the
	// second pass's set replaces the first one's value, and its modify starts from it, whichever thread made it, as every
	// thread writes a page in the tick's one block of it. So for an entity written every tick, one written long ago, a new
	// one in a page holding values and new ones in a page holding none.
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Page 0: an entity written every tick, and one written once
	using FHandle = TStateStreamHandle<FStateStreamBaseEntity>;
	Producer.BeginProducerTick();
	FHandle WrittenEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	FHandle WokenEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	WrittenEntity.SetComponentData(FCompA(100.0f));
	WokenEntity.SetComponentData(FCompA(200.0f));
	Producer.EndProducerTick(100);
	for (int32 Tick = 2; Tick <= 5; ++Tick)
	{
		// The game thread's modifies of the tick, one after the other
		Producer.BeginProducerTick();
		WrittenEntity.ModifyComponentData([](FCompA& Component) { Component.ComponentData += 0.5f; });
		WrittenEntity.ModifyComponentData([](FCompA& Component) { Component.ComponentData += 0.5f; });
		Producer.EndProducerTick(Tick * 100);
	}
	Consumer.BeginConsumerFrame(500);
	Consumer.EndConsumerFrame();

	// New entities: the first in page 0 (holding values), the last in page 1 (holding none)
	Producer.BeginProducerTick();
	TArray<FHandle> NewEntities;
	for (int32 Index = 0; Index < 64; ++Index)
	{
		NewEntities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
	}
	REQUIRE((NewEntities[0].GetEntityIndex() >> 6) == 0);
	REQUIRE((NewEntities.Last().GetEntityIndex() >> 6) == 1);

	// The first pass sets or adds 1, the second adds 10 to the first pass's value, each pass on a thread of its own
	const auto RunPass = [&WrittenEntity, &WokenEntity, &NewEntities](const bool bFirstPass)
	{
		FThread PassThread(TEXT("StateStreamPassWorker"), [&WrittenEntity, &WokenEntity, &NewEntities, bFirstPass]()
		{
			FTaskTagScope WorkerScope(ETaskTag::EParallelGameThread);
			const float Added = bFirstPass ? 1.0f : 10.0f;
			if (bFirstPass)
			{
				WrittenEntity.SetComponentData(FCompA(105.0f));
			}
			else
			{
				WrittenEntity.ModifyComponentData([Added](FCompA& Component) { Component.ComponentData += Added; });
			}
			WokenEntity.ModifyComponentData([Added](FCompA& Component) { Component.ComponentData += Added; });
			if (bFirstPass)
			{
				NewEntities[0].SetComponentData(FCompA(1.0f));
			}
			else
			{
				NewEntities[0].ModifyComponentData([Added](FCompA& Component) { Component.ComponentData += Added; });
			}
			for (int32 Index = 1; Index < NewEntities.Num(); ++Index)
			{
				if (bFirstPass)
				{
					NewEntities[Index].SetComponentData(FCompA(1.0f));
				}
				else
				{
					NewEntities[Index].ModifyComponentData([Added](FCompA& Component) { Component.ComponentData += Added; });
				}
			}
		});
		PassThread.Join();
	};
	RunPass(true);
	RunPass(false);
	Producer.EndProducerTick(600);

	Consumer.BeginConsumerFrame(600);
	const auto ShownValue = [&StateStream](const FHandle& Handle)
	{
		return GetConsumerProxy(StateStream).GetComponentData<FCompA>(Handle.GetEntityIndex()).ComponentData;
	};
	CHECK_EQUAL(ShownValue(WrittenEntity), 115.0f);
	CHECK_EQUAL(ShownValue(WokenEntity), 211.0f);
	CHECK_EQUAL(ShownValue(NewEntities[0]), 11.0f);
	CHECK_EQUAL(ShownValue(NewEntities.Last()), 11.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	WrittenEntity.ReleaseEntityData();
	WokenEntity.ReleaseEntityData();
	for (FHandle& NewEntity : NewEntities)
	{
		NewEntity.ReleaseEntityData();
	}
	Producer.EndProducerTick(700);
}

TEST_CASE("StateStream::UnvalidatedLaneProducerThread", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// A producer type without IsProducerThread may be produced from any one thread: whichever opened the tick.
	struct FUnvalidatedTestProducerType {};

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FUnvalidatedTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FUnvalidatedTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	bool bProducerWasGameThread = true;
	{
		FThread ProducerThread(TEXT("StateStreamFakeProducer"), [&Producer, &StateStream, &EntityA, &bProducerWasGameThread]()
		{
			bProducerWasGameThread = IsInGameThread();

			Producer.BeginProducerTick();
			EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
			EntityA.SetComponentData(FCompA(5.0f));
			Producer.EndProducerTick(100);
		});
		ProducerThread.Join();
	}
	CHECK(!bProducerWasGameThread);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 5.0f);
	Consumer.EndConsumerFrame();

	// Released on the producing thread: the handle's leak backstop would write from this one.
	{
		FThread ProducerThread(TEXT("StateStreamFakeProducer"), [&Producer, &EntityA]()
		{
			Producer.BeginProducerTick();
			EntityA.ReleaseEntityData();
			Producer.EndProducerTick(200);
		});
		ProducerThread.Join();
	}
}

TEST_CASE("StateStream::WriteScopeFromUntaggedThread", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// A thread the lane does not allow (untagged, like a pipe's worker) writes inside a write scope: it creates, writes in a
	// nested scope, and releases in a later tick
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	bool bWorkerWasProducerThread = true;
	{
		FThread WorkerThread(TEXT("StateStreamScopedWriter"), [&Producer, &EntityA, &bWorkerWasProducerThread]()
		{
			bWorkerWasProducerThread = FTestProducerType::IsProducerThread();
			FProducerWriteScope WriteScope(Producer);
			Producer.CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
			{
				FProducerWriteScope NestedScope(Producer);
				EntityA.SetComponentData(FCompA(5.0f));
			}
		});
		WorkerThread.Join();
	}
	// Catch2 assertions are not thread-safe, so the worker only records what it saw.
	CHECK_FALSE(bWorkerWasProducerThread);
	Producer.SealProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 5.0f);
	Consumer.EndConsumerFrame();

	{
		FThread WorkerThread(TEXT("StateStreamScopedWriter"), [&Producer, &EntityA]()
		{
			FProducerWriteScope WriteScope(Producer);
			EntityA.ReleaseEntityData();
		});
		WorkerThread.Join();
	}
	CHECK_FALSE(EntityA.IsHandleValid());
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::SealWaitsForWriteScope", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// A seal waits for the open write scope: the writes the scope makes while the seal waits still land in the sealed tick
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer.CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	EntityA.SetComponentData(FCompA(1.0f));
	Producer.SealProducerTick(100);

	// The seal must be called while the worker's scope is open for the attempt to prove anything: the main thread is told to seal once the
	// scope is open, but may only reach the seal after it closed, which is retried. The seal then returns only after the scope closed.
	bool bSealCalledInScope = false;
	bool bSealWaitedForScope = false;
	StateStreamTime SealTime = 200;
	for (int32 Attempt = 0; Attempt < 10 && !bSealCalledInScope; ++Attempt)
	{
		std::atomic<bool> bScopeOpen = false;
		std::atomic<bool> bSealStarted = false;
		std::atomic<double> ScopeEndTime = 0.0;
		FThread WorkerThread(TEXT("StateStreamHeldScope"), [&]()
		{
			FProducerWriteScope WriteScope(Producer);
			EntityA.SetComponentData(FCompA(2.0f));
			bScopeOpen = true;
			while (!bSealStarted)
			{
				FPlatformProcess::SleepNoStats(0.0f);
			}
			// However long the scope stays open, the seal cannot finish meanwhile
			FPlatformProcess::SleepNoStats(0.02f);
			EntityA.SetComponentData(FCompA(3.0f));
			ScopeEndTime = FPlatformTime::Seconds();	// Before the scope closes
		});
		while (!bScopeOpen)
		{
			FPlatformProcess::SleepNoStats(0.0f);
		}
		bSealStarted = true;
		SealTime = 200 + Attempt;
		const double SealStartTime = FPlatformTime::Seconds();
		Producer.SealProducerTick(SealTime);
		const double SealEndTime = FPlatformTime::Seconds();
		WorkerThread.Join();
		bSealCalledInScope = SealStartTime < ScopeEndTime.load();
		bSealWaitedForScope = SealEndTime >= ScopeEndTime.load();
	}
	CHECK(bSealCalledInScope);
	CHECK(bSealWaitedForScope);

	Consumer.BeginConsumerFrame(SealTime);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 3.0f);
	Consumer.EndConsumerFrame();

	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::StreamWriteScope", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// The scope found from an entity's stream: none on the lane's producer thread or without an entity, one on a thread the lane does not
	// allow, which then writes and releases the entity the producer thread created
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	const FStateStreamProducer* const ScopeProducer = &Producer;

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer.CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	{
		FStreamWriteScope WriteScope(EntityA.GetStateStream());
		EntityA.SetComponentData(FCompA(1.0f));
#if DO_CHECK
		CHECK_FALSE(Private::IsInWriteScope(ScopeProducer));
#endif
	}
	{
		TStateStreamHandle<FStateStreamBaseEntity> NoEntity;
		FStreamWriteScope WriteScope(NoEntity.GetStateStream());
	}
	Producer.SealProducerTick(100);

	bool bWorkerInScope = false;
	{
		FThread WorkerThread(TEXT("StateStreamStreamScopedWriter"), [&EntityA, &bWorkerInScope, ScopeProducer]()
		{
			FStreamWriteScope WriteScope(EntityA.GetStateStream());
#if DO_CHECK
			bWorkerInScope = Private::IsInWriteScope(ScopeProducer);
#else
			bWorkerInScope = true;
#endif
			EntityA.SetComponentData(FCompA(2.0f));
		});
		WorkerThread.Join();
	}
	// Catch2 assertions are not thread-safe, so the worker only records what it saw.
	CHECK(bWorkerInScope);
	Producer.SealProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	{
		FThread WorkerThread(TEXT("StateStreamStreamScopedWriter"), [&EntityA]()
		{
			FStreamWriteScope WriteScope(EntityA.GetStateStream());
			EntityA.ReleaseEntityData();
		});
		WorkerThread.Join();
	}
	CHECK_FALSE(EntityA.IsHandleValid());
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::SealHeldTickLock", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// The lock a seal returns keeps write scopes out of the next tick until it is let go: what the producer thread does meanwhile (the scene
	// update it enqueues) comes before any write to that tick from another thread
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer.CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	EntityA.SetComponentData(FCompA(1.0f));

	std::atomic<bool> bLockReleased = false;
	bool bReleasedBeforeScope = false;
	{
		TOptional<FProducerTickLock> TickLock;
		TickLock.Emplace(Producer.SealProducerTick(100));
		FThread WorkerThread(TEXT("StateStreamSealHeldTickLock"), [&EntityA, &bLockReleased, &bReleasedBeforeScope]()
		{
			FStreamWriteScope WriteScope(EntityA.GetStateStream());
			bReleasedBeforeScope = bLockReleased.load();
			EntityA.SetComponentData(FCompA(2.0f));
		});
		// Gives the worker time to reach its scope while the lock is held
		FPlatformProcess::Sleep(0.01f);
		bLockReleased = true;
		TickLock.Reset();
		WorkerThread.Join();
	}
	// Catch2 assertions are not thread-safe, so the worker only records what it saw.
	CHECK(bReleasedBeforeScope);
	Producer.SealProducerTick(200);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 1.0f);
	Consumer.EndConsumerFrame();
	Consumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::SealHolderOpensNoScope", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// A lane without a thread validator: the thread holding the lock a seal returns opens no write scope, which would wait on its own lock
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FOtherTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FOtherTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer.CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	EntityA.SetComponentData(FCompA(1.0f));
	CHECK_FALSE(Producer.IsProducerThread());
	{
		FProducerTickLock TickLock = Producer.SealProducerTick(100);
		CHECK(Producer.IsHoldingTickLock());
		FStreamWriteScope StreamScope(EntityA.GetStateStream());
		FStreamWriteScope ProducerScope(&Producer);
		EntityA.SetComponentData(FCompA(2.0f));
	}
	CHECK_FALSE(Producer.IsHoldingTickLock());
	Producer.SealProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::ProducerTickLockMoves", "[StateStream]")
{
	using namespace UE::StateStream;

	// The tick lock a seal returns moves with its holder and is let go once, by release or destruction
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	Producer.BeginProducerTick();
	{
		FProducerTickLock TickLock = Producer.SealProducerTick(100);
		CHECK(TickLock.IsTickLocked());
		CHECK(Producer.IsHoldingTickLock());

		FProducerTickLock MovedLock(MoveTemp(TickLock));
		CHECK_FALSE(TickLock.IsTickLocked());
		CHECK(MovedLock.IsTickLocked());
		CHECK(Producer.IsHoldingTickLock());

		// Assigning over a held lock lets it go first: the nested seal's lock is recursive, so one release per lock
		MovedLock = Producer.SealProducerTick(200);
		CHECK(MovedLock.IsTickLocked());
		MovedLock.ReleaseTickLock();
		CHECK_FALSE(MovedLock.IsTickLocked());
		CHECK_FALSE(Producer.IsHoldingTickLock());
		MovedLock.ReleaseTickLock();
	}
	CHECK_FALSE(Producer.IsHoldingTickLock());
	Producer.EndProducerTick(300);
}

TEST_CASE("StateStream::StreamWriteScopeAfterTeardown", "[StateStream]")
{
	using namespace UE::StateStream;

	// Once the producer is gone and handle access is off (world teardown), a late release off the producer thread finds no stream, opens no
	// scope and only detaches its handle
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	TOptional<FStateStreamProducer> Producer;
	Producer.Emplace(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	const FStateStreamProducer* const ScopeProducer = &Producer.GetValue();

	Producer->BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer->CreateEntityData(EntityA, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	Producer->EndProducerTick(100);
	Producer.Reset();
	ManagerPtr->DisableStreamHandleAccess();

	bool bStreamFound = true;
	bool bWorkerInScope = true;
	{
		FThread WorkerThread(TEXT("StateStreamLateRelease"), [&EntityA, &bStreamFound, &bWorkerInScope, ScopeProducer]()
		{
			bStreamFound = EntityA.GetStateStream() != nullptr;
			FStreamWriteScope WriteScope(EntityA.GetStateStream());
#if DO_CHECK
			bWorkerInScope = Private::IsInWriteScope(ScopeProducer);
#else
			bWorkerInScope = false;
#endif
			EntityA.ReleaseEntityData();
		});
		WorkerThread.Join();
	}
	CHECK_FALSE(bStreamFound);
	CHECK_FALSE(bWorkerInScope);
	CHECK_FALSE(EntityA.IsHandleValid());
}

namespace UE::StateStream
{
	/** A write scope's count, written by the scope in both FWriteScopeCountA and FWriteScopeCountB: a tick shows both equal */
	struct FWriteScopeCountA
	{
		int32 Count = 0;
	};

	/** See FWriteScopeCountA */
	struct FWriteScopeCountB
	{
		int32 Count = 0;
	};

	inline void StateStreamInterpolate(const FStateStreamInterpolateContext&, FWriteScopeCountA& Out, const FWriteScopeCountA&, const FWriteScopeCountA& To)
	{
		Out = To;
	}

	inline void StateStreamInterpolate(const FStateStreamInterpolateContext&, FWriteScopeCountB& Out, const FWriteScopeCountB&, const FWriteScopeCountB& To)
	{
		Out = To;
	}
}

TEST_CASE("StateStream::WriteScopesStress", "[StateStream]")
{
	using namespace UE::StateStream;
	using FHandle = TStateStreamHandle<FStateStreamBaseEntity>;
	constexpr int32 NumWorkers = 4;
	constexpr int32 NumScopesPerWorker = 20000;
	constexpr int32 NumCountedPerWorker = 64;
	constexpr int32 NumChurnPerWorker = 1024;

	// Untagged workers write in scopes, some nested, while the game thread seals as fast as it can: each scope's two counts show
	// in the same tick. Meanwhile the workers create and release entities, growing and reusing the pages.
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TArray<FHandle> Counted;
	Counted.SetNum(NumWorkers * NumCountedPerWorker);
	Producer.BeginProducerTick();
	for (FHandle& Handle : Counted)
	{
		Producer.CreateEntityData(Handle, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
		Handle.SetComponentData(FWriteScopeCountA{0});
		Handle.SetComponentData(FWriteScopeCountB{0});
	}
	StateStreamTime Time = 100;
	Producer.SealProducerTick(Time);

	std::atomic<int32> NumWorkersDone = 0;
	std::atomic<int32> NumSealsDone = 0;
	const auto RunWorker = [&Producer, &Counted, &NumWorkersDone, &NumSealsDone](const int32 WorkerIndex)
	{
		// The game thread seals once before the scopes start, so the seals interleave with them however the threads are scheduled
		while (NumSealsDone.load() == 0)
		{
			FPlatformProcess::SleepNoStats(0.0f);
		}

		TArray<FHandle> Churn;
		Churn.Reserve(NumChurnPerWorker + 1);
		FRandomStream Random(WorkerIndex + 1);
		for (int32 Scope = 1; Scope <= NumScopesPerWorker; ++Scope)
		{
			FProducerWriteScope WriteScope(Producer);
			FHandle& CountedEntity = Counted[WorkerIndex * NumCountedPerWorker + Scope % NumCountedPerWorker];
			CountedEntity.SetComponentData(FWriteScopeCountA{Scope});
			if (Random.RandRange(0, 3) == 0)
			{
				// Let through while a seal waits, since this thread already holds the lock
				FProducerWriteScope NestedScope(Producer);
				CountedEntity.SetComponentData(FWriteScopeCountB{Scope});
			}
			else
			{
				CountedEntity.SetComponentData(FWriteScopeCountB{Scope});
			}

			FHandle& NewEntity = Churn.AddDefaulted_GetRef();
			Producer.CreateEntityData(NewEntity, FStateStreamBaseEntity(), 0, EEntityMobility::Static);
			NewEntity.SetComponentData(FWriteScopeCountA{Scope});
			if (Churn.Num() > NumChurnPerWorker)
			{
				const int32 Released = Random.RandRange(0, Churn.Num() - 1);
				Churn[Released].ReleaseEntityData();
				Churn.RemoveAtSwap(Released, EAllowShrinking::No);
			}
		}
		{
			FProducerWriteScope WriteScope(Producer);
			for (FHandle& Handle : Churn)
			{
				Handle.ReleaseEntityData();
			}
		}
		++NumWorkersDone;
	};

	// The counted entities a frame shows with unequal counts, or with one count only
	const auto CountUnequal = [&Consumer, &Counted]()
	{
		int32 NumUnequal = 0;
		for (const FHandle& Handle : Counted)
		{
			FWriteScopeCountA CountA;
			FWriteScopeCountB CountB;
			const bool bHasA = Consumer.ExtractComponentData<FStateStreamBaseEntity, FWriteScopeCountA>(Handle.GetEntityIndex(), CountA);
			const bool bHasB = Consumer.ExtractComponentData<FStateStreamBaseEntity, FWriteScopeCountB>(Handle.GetEntityIndex(), CountB);
			NumUnequal += (!bHasA || !bHasB || CountA.Count != CountB.Count) ? 1 : 0;
		}
		return NumUnequal;
	};

	int32 NumSeals = 0;
	int32 NumUnequal = 0;
	{
		TArray<TUniquePtr<FThread>> Workers;
		for (int32 WorkerIndex = 0; WorkerIndex < NumWorkers; ++WorkerIndex)
		{
			Workers.Add(MakeUnique<FThread>(TEXT("StateStreamScopeStress"), [&RunWorker, WorkerIndex]() { RunWorker(WorkerIndex); }));
		}
		// At least two seals: the workers start after the first, and may all be done before the loop checks again
		while (NumWorkersDone.load() < NumWorkers || NumSeals < 2)
		{
			Time += 100;
			Producer.SealProducerTick(Time);
			++NumSeals;
			NumSealsDone = NumSeals;
			Consumer.BeginConsumerFrame(Time);
			NumUnequal += CountUnequal();
			Consumer.EndConsumerFrame();
		}
		for (TUniquePtr<FThread>& Worker : Workers)
		{
			Worker->Join();
		}
	}

	// Each counted entity shows the last scope that wrote it
	Time += 100;
	Producer.SealProducerTick(Time);
	Consumer.BeginConsumerFrame(Time);
	NumUnequal += CountUnequal();
	int32 NumStale = 0;
	for (int32 CountedIndex = 0; CountedIndex < Counted.Num(); ++CountedIndex)
	{
		const int32 Slot = CountedIndex % NumCountedPerWorker;
		const int32 LastScope = NumScopesPerWorker - (NumScopesPerWorker - Slot) % NumCountedPerWorker;
		FWriteScopeCountA CountA;
		Consumer.ExtractComponentData<FStateStreamBaseEntity, FWriteScopeCountA>(Counted[CountedIndex].GetEntityIndex(), CountA);
		NumStale += CountA.Count != LastScope ? 1 : 0;
	}
	Consumer.EndConsumerFrame();

	printf("  WriteScopesStress: %d seals, %d unequal, %d stale, %d entities stored\n", NumSeals, NumUnequal, NumStale,
		GetProducerProxy(*StateStreamPtr).NumStoredEntities());
	CHECK(NumSeals > 1);
	CHECK_EQUAL(NumUnequal, 0);
	CHECK_EQUAL(NumStale, 0);

	for (FHandle& Handle : Counted)
	{
		Handle.ReleaseEntityData();
	}
	Producer.EndProducerTick(Time + 100);
}

/** Consumer type whose validator accepts any thread and counts how often it was asked */
struct FValidatedTestConsumerType
{
	static inline std::atomic<int32> NumValidations = 0;

	static bool IsConsumerThread()
	{
		++NumValidations;
		return true;
	}
};

TEST_CASE("StateStream::ValidatedConsumerThread", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FValidatedTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TStateStreamHandle<FStateStreamBaseEntity> EntityA;
	Producer.BeginProducerTick();
	EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(5.0f));
	Producer.EndProducerTick(100);

	// The validator replaces the open-frame thread check, so a worker may read while the frame is open, as a
	// parallel render task does. Without one, this read would assert.
	FValidatedTestConsumerType::NumValidations = 0;
	Consumer.BeginConsumerFrame(100);
	{
		int32 NumValidOnWorker = 0;
		FThread ReaderThread(TEXT("StateStreamFakeConsumerWorker"), [&Consumer, &NumValidOnWorker]()
		{
			NumValidOnWorker = Consumer.NumValidComponents<FStateStreamBaseEntity, FCompA>();
		});
		ReaderThread.Join();
		CHECK_EQUAL(NumValidOnWorker, 1);
	}
	Consumer.EndConsumerFrame();

#if DO_CHECK
	CHECK(FValidatedTestConsumerType::NumValidations > 0);
#endif

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::EqualTimeTicks", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	// Single-threaded test: the consumer takes delivery of published ticks at BeginFrame.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Two game ticks stamped at the SAME time (t=0); the newest (TickIndex 2) becomes the published tick.
	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(0);

	Producer.BeginProducerTick();
	Entity.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(0);

	const int32 EntityIndex = Entity.GetEntityIndex();

	// Render at t=0 must resolve the interpolated tick to the NEWEST tick at that time (index 2), NOT walk back
	// to the older same-time tick (index 1). Regression guard for the strict '>' in tick selection:
	// with '>=' the walk overshoots same-time predecessors and lands on index 1.
	Consumer.BeginConsumerFrame(0.0f);

	// Checked after BeginFrame, not before: closing a tick only hands it to the consumer, and taking
	// delivery is what promotes the newest closed tick to the published one.
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Published>()->TickIndex, 2u);

	const TRefCountPtr<Private::TProducerPublishedTick<FStateStreamBaseEntity>> InterpolatedTick = GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Interpolated>();
	CHECK(InterpolatedTick.IsValid());
	CHECK_EQUAL(InterpolatedTick->TickIndex, 2u);
	CHECK_EQUAL(InterpolatedTick, GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Published>());

	// The component is visible on the render side through that tick. Rendering exactly on the tick time applies it: the
	// value is the tick's, which the consumer's start page points into, so the consumer holds none itself.
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumStoredComponents<FCompA>(), 0);
	CHECK(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndex));
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData, 2.0f);

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(1);

}

TEST_CASE("StateStream::EmptyEntityType", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	static_assert(std::is_empty_v<FStateStreamEmptyEntity>);

	TEntityStateStream<FStateStreamEmptyEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamEmptyEntity>();
	TEntityStateStream<FStateStreamEmptyEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto First = GetProducerProxy(StateStream).AddEntityData(FStateStreamEmptyEntity());
	auto Second = GetProducerProxy(StateStream).AddEntityData(FStateStreamEmptyEntity());
	First.SetComponentData(FCompA(1.0f));
	Second.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(0);

	Consumer.BeginConsumerFrame(0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(First.GetEntityIndex()).ComponentData, 1.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Second.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	// A released entity's id goes back to the store and is handed out again once the consumer is past it.
	const int32 FirstIndex = First.GetEntityIndex();
	Producer.BeginProducerTick();
	First.ReleaseEntityData();
	Producer.EndProducerTick(1);
	Consumer.BeginConsumerFrame(1);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Producer.EndProducerTick(2);
	Consumer.BeginConsumerFrame(2);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	auto Third = GetProducerProxy(StateStream).AddEntityData(FStateStreamEmptyEntity());
	Third.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(3);
	CHECK_EQUAL(Third.GetEntityIndex(), FirstIndex);

	Consumer.BeginConsumerFrame(3);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Third.GetEntityIndex()).ComponentData, 3.0f);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Second.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Second.ReleaseEntityData();
	Third.ReleaseEntityData();
	Producer.EndProducerTick(4);
}

TEST_CASE("StateStream::ProducerReadComponent", "[StateStream]")
{
	using namespace UE::StateStream;
	// Component types already used above, so the dense per-stream TypeIds EntitySetup checks stay put.
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompB = TStateStreamBaseComponent<float, 6>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Inside the tick that wrote it: the current tick's value
	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(1.0f));
	REQUIRE(Entity.ReadComponentData<FCompA>() != nullptr);
	CHECK_EQUAL(Entity.ReadComponentData<FCompA>()->ComponentData, 1.0f);
	CHECK(Entity.ReadComponentData<FCompB>() == nullptr);
	Producer.EndProducerTick(10);

	// Between ticks: the newest closed tick's value
	REQUIRE(Entity.ReadComponentData<FCompA>() != nullptr);
	CHECK_EQUAL(Entity.ReadComponentData<FCompA>()->ComponentData, 1.0f);

	// A new tick carries the value forward, and reading it neither dirties the component nor claims a slot
	Producer.BeginProducerTick();
	REQUIRE(Entity.ReadComponentData<FCompA>() != nullptr);
	CHECK_EQUAL(Entity.ReadComponentData<FCompA>()->ComponentData, 1.0f);
	CHECK_EQUAL(Entity.IsComponentDirty<FCompA>(), false);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FCompA>(), 1);

	Entity.ModifyComponentData([](FCompA& Component) { Component.ComponentData = 2.0f; });
	CHECK_EQUAL(Entity.IsComponentDirty<FCompA>(), true);
	CHECK_EQUAL(Entity.ReadComponentData<FCompA>()->ComponentData, 2.0f);
	Producer.EndProducerTick(20);

	CHECK_EQUAL(Entity.ReadComponentData<FCompA>()->ComponentData, 2.0f);

	Consumer.BeginConsumerFrame(20);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(30);

}

TEST_CASE("StateStream::HandleOutlivesManager", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	struct FTrackedStream : TEntityStateStream<FStateStreamBaseEntity>
	{
		explicit FTrackedStream(bool& bInDestroyed) : bDestroyed(bInDestroyed) {}
		~FTrackedStream() { bDestroyed = true; }
		bool& bDestroyed;
	};

	// Without handles, releasing the manager frees its streams
	bool bUnusedDestroyed = false;
	{
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
		ManagerPtr->RegisterStateStream<FTestProducerType>(new FTrackedStream(bUnusedDestroyed));
	}
	CHECK(bUnusedDestroyed);

	// A live handle keeps the released stream in memory, and no-ops without flagging a leak
	bool bDestroyed = false;
	TStateStreamHandle<FStateStreamBaseEntity> Entity;
	{
		FTrackedStream* StateStreamPtr = new FTrackedStream(bDestroyed);
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
		ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
		FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

		Producer.BeginProducerTick();
		Entity = GetProducerProxy(*StateStreamPtr).AddEntityData(FStateStreamBaseEntity());
		Entity.SetComponentData(FCompA(1.0f));
		Producer.EndProducerTick(10);
		CHECK(Entity.IsEntityValid());
	}
	CHECK_FALSE(bDestroyed);
	CHECK(Entity.IsHandleValid());
	CHECK(Entity.GetStateStream() == nullptr);
	CHECK_FALSE(Entity.IsEntityValid());
	Entity.SetComponentData(FCompA(2.0f));

	Entity = TStateStreamHandle<FStateStreamBaseEntity>();
	CHECK(bDestroyed);
}

TEST_CASE("StateStream::HandleAccessDisabledWhileConsumerHoldsManager", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	// World teardown: the producer is gone and its last tick closed, but the scene's consumer still holds the
	// manager, so the stream is alive. A handle released then must no-op rather than write outside a tick.
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	TStateStreamHandle<FStateStreamBaseEntity> Entity;
	{
		FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
		Producer.BeginProducerTick();
		Entity = GetProducerProxy(*StateStreamPtr).AddEntityData(FStateStreamBaseEntity());
		Entity.SetComponentData(FCompA(1.0f));
		Producer.EndProducerTick(10);
	}
	const uint32 EntityIndex = Entity.GetEntityIndex();

	ManagerPtr->DisableStreamHandleAccess();
	CHECK(Entity.GetStateStream() == nullptr);

	Entity.SetComponentData(FCompA(2.0f));
	Entity.ReleaseEntityData();
	CHECK_FALSE(Entity.IsHandleValid());

	// Only handles lose access: the consumer still reads what was published
	Consumer.BeginConsumerFrame(10);
	CHECK_EQUAL(GetConsumerProxy(*StateStreamPtr).GetComponentData<FCompA>(EntityIndex).ComponentData, 1.0f);
	Consumer.EndConsumerFrame();

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::TickChainReleased", "[StateStream]")
{
	using namespace UE::StateStream;

	// Destroying the stream frees its retained ticks: only this reference is left on the first one
	TRefCountPtr<Private::TProducerPublishedTick<FStateStreamBaseEntity>> FirstTick;
	{
		TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
		ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
		FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

		// Joined on the first tick and never collecting, so the producer retains the whole chain
		FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
		Consumer.AddStateStream(StateStreamPtr);

		for (int32 TickTime = 10; TickTime <= 30; TickTime += 10)
		{
			Producer.BeginProducerTick();
			Producer.EndProducerTick(TickTime);
			if (!FirstTick)
			{
				FirstTick = GetProducerProxy(*StateStreamPtr).GetProducerTick<EComponentTickType::Newest>();
			}
		}
		CHECK(FirstTick->GetRefCount() > 1u);
	}
	CHECK_EQUAL(FirstTick->GetRefCount(), 1u);
}

TEST_CASE("StateStream::ProducerReclaimsRetiredTicks", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(10);
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(20);

	// The consumer keeps a deleted entity's data until it retires the deletion tick, but it is not live after its final
	// visit
	Consumer.BeginConsumerFrame(20.0f);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexB));
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidEntities(), 1);

	// Landing exactly on tick 2 retains only it, so tick 1 goes (its reuse is covered by TickPoolReuse), and tick 2, which
	// every consumer applied, lets go of B
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);
	Producer.EndProducerTick(30);

	Consumer.BeginConsumerFrame(30.0f);
	Consumer.EndConsumerFrame();

	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidEntities(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 2);

	// Tick 2 is reclaimed now, and with it B and its component data
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FCompA>(), 1);
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(40);
}

TEST_CASE("StateStream::RepeatFrameAfterExactLanding", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(10);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(20);

	Consumer.BeginConsumerFrame(20.0f);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndexA).ComponentData, 2.0f);

	// The producer reclaims tick 1 and unlinks tick 2's PrevTick while the consumer runs again on tick 2
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1);

	// Same time: the deleted B is still held but neither visited nor live, and A keeps tick 2's value
	Consumer.BeginConsumerFrame(20.0f);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexB));
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidEntities(), 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndexA).ComponentData, 2.0f);

	Producer.EndProducerTick(30);
	Consumer.BeginConsumerFrame(30.0f);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumValidEntities(), 1);

	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(40);
}

TEST_CASE("StateStream::MidFrameConsumerWindows", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Created = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityIndex); };
	auto Deleted = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndex); };

	// Mid-frame scene updates close same-time ticks: a creation and a later deletion land in different windows
	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(10);
	const int32 EntityIndexA = EntityA.GetEntityIndex();

	Consumer.BeginConsumerFrame(10.0f);
	CHECK(Created(EntityIndexA));
	CHECK_FALSE(Deleted(EntityIndexA));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(10);

	Consumer.BeginConsumerFrame(10.0f);
	CHECK_FALSE(Created(EntityIndexA));
	CHECK(Deleted(EntityIndexA));
	Consumer.EndConsumerFrame();

	// A consumer time between two ticks targets every tick at the next time, so the deletion closed there later fires
	// on its next frame, without waiting for that time. On a tick's time it shows that tick instead (FrameOnTickShowsTick).
	Producer.BeginProducerTick();
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityB.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(20);
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(15.0f);
	CHECK(Created(EntityIndexB));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(20);

	Consumer.BeginConsumerFrame(15.0f);
	CHECK_FALSE(Created(EntityIndexB));
	CHECK(Deleted(EntityIndexB));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(20.0f);
	CHECK_FALSE(Created(EntityIndexB));
	CHECK_FALSE(Deleted(EntityIndexB));
	Consumer.EndConsumerFrame();

	// Only a creation and deletion with no consumer frame in between share a window
	Producer.BeginProducerTick();
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityC.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(30);
	const int32 EntityIndexC = EntityC.GetEntityIndex();

	Producer.BeginProducerTick();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(30);

	Consumer.BeginConsumerFrame(30.0f);
	CHECK(Created(EntityIndexC));
	CHECK(Deleted(EntityIndexC));
	CHECK(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexC));
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndexC).ComponentData, 1.0f);
	Consumer.EndConsumerFrame();

	// A creation and deletion in one tick keep their data readable for that window, and do not ghost into the next
	Producer.BeginProducerTick();
	auto EntityD = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityD.SetComponentData(FCompA(4.0f));
	const int32 EntityIndexD = EntityD.GetEntityIndex();
	EntityD.ReleaseEntityData();
	Producer.EndProducerTick(40);

	Consumer.BeginConsumerFrame(40.0f);
	CHECK(Created(EntityIndexD));
	CHECK(Deleted(EntityIndexD));
	CHECK(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexD));
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndexD).ComponentData, 4.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Producer.EndProducerTick(50);

	// Between the two ticks, so the deletion tick is still retained as the previous keyframe
	Consumer.BeginConsumerFrame(45.0f);
	CHECK_FALSE(Created(EntityIndexD));
	CHECK_FALSE(Deleted(EntityIndexD));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexD));
	Consumer.EndConsumerFrame();
}

TEST_CASE("StateStream::SameTimeTicksInterpolation", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };
	auto Created = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityIndex); };

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(0);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(0);
	Consumer.EndConsumerFrame();

	// One frame sealed twice: A is written only by its first tick, B by both, and C created by the second
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	EntityB.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityB.SetComponentData(FCompA(30.0f));
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityC.SetComponentData(FCompA(5.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndexC = EntityC.GetEntityIndex();

	// Halfway, the lerp runs from the previous time's values to the newest tick's, and sees the second tick's creation
	Consumer.BeginConsumerFrame(50);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.5f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 20.0f));
	CHECK(Created(EntityIndexC));
	Consumer.EndConsumerFrame();

	// Still toward the same time with nothing new: A, written only by the first tick, keeps blending, and C's
	// creation is not seen twice
	Consumer.BeginConsumerFrame(75);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.75f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 25.0f));
	CHECK_FALSE(Created(EntityIndexC));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(100);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 30.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexC), 5.0f));
	CHECK_FALSE(Created(EntityIndexC));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

// A stream publishes no tick at a time it has nothing new for, once a quiet tick followed its last written one, which
// retires then. Its consumers follow the lane's time meanwhile, and the tick it writes next blends from the lane's last
// sealed time before it, not from the time of the tick before.
TEST_CASE("StateStream::BlendStartsAfterQuietTimes", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	const auto FindNewestTick = [&StateStream]()
	{
		return GetProducerProxy(StateStream).GetProducerTick<EComponentTickType::Newest>();
	};
	const auto ShowFrameValue = [&StateStream, &Consumer](const StateStreamTime Time, const int32 EntityIndex)
	{
		Consumer.BeginConsumerFrame(Time);
		const float FrameValue = GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData;
		Consumer.EndConsumerFrame();
		return FrameValue;
	};

	Producer.BeginProducerTick();
	auto Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(0.0f));
	Producer.SealProducerTick(10);
	const int32 EntityIndex = Entity.GetEntityIndex();
	const uint32 FirstIndex = FindNewestTick()->TickIndex;
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(10, EntityIndex), 0.0f));

	// Quiet at 20, 30 and 40: no tick. The written one let go of what it held once the consumer applied it.
	CHECK(!FindNewestTick()->TickUpdates.HoldsNoUpdates());
	Producer.SealProducerTick(20);
	CHECK(FindNewestTick()->TickUpdates.HoldsNoUpdates());
	Producer.SealProducerTick(30);
	Producer.SealProducerTick(40);
	CHECK_EQUAL(FindNewestTick()->TickIndex, FirstIndex);
	CHECK_EQUAL(FindNewestTick()->TickTime, 10);

	// The consumer is told the lane's time, and shows the stream as it is at a time past its newest tick
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 40);
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(30, EntityIndex), 0.0f));

	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);

	// Written at 50: the change began at 40
	Entity.SetComponentData(FCompA(100.0f));
	Producer.SealProducerTick(50);
	CHECK_EQUAL(FindNewestTick()->TickIndex, FirstIndex + 1);
	CHECK_EQUAL(FindNewestTick()->StartTime, 40);
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(35, EntityIndex), 0.0f));
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(40, EntityIndex), 0.0f));
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(45, EntityIndex), 50.0f));
	CHECK(FMath::IsNearlyEqual(ShowFrameValue(50, EntityIndex), 100.0f));

	Entity.ReleaseEntityData();
	Producer.EndProducerTick(60);
}

// A tick every consumer applied lets go of what it holds and stays as the stream's newest one, quiet: no tick follows it until
// the stream has something new. A consumer type joining then starts from a join tick, not from that tick, and an entity the
// tick deleted is freed with no tick after it.
TEST_CASE("StateStream::AppliedTickHoldsNothing", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer FirstConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	FirstConsumer.AddStateStream(StateStreamPtr);

	const auto FindNewestTick = [&StateStream]()
	{
		return GetProducerProxy(StateStream).GetProducerTick<EComponentTickType::Newest>();
	};
	const auto SealQuietTick = [&Producer](const StateStreamTime Time)
	{
		Producer.BeginProducerTick();
		Producer.EndProducerTick(Time);
	};

	// The stream's first tick, applied by its one consumer
	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	TStateStreamHandle<FStateStreamBaseEntity> EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(7.0f));
	Producer.EndProducerTick(1.0);
	const uint32 FirstIndex = FindNewestTick()->TickIndex;
	FirstConsumer.BeginConsumerFrame(1.0);
	FirstConsumer.EndConsumerFrame();
	CHECK_FALSE(FindNewestTick()->TickUpdates.HoldsNoUpdates());

	// Quiet times: no tick, and the first one holds nothing from the next open on
	SealQuietTick(2.0);
	SealQuietTick(3.0);
	CHECK_EQUAL(FindNewestTick()->TickIndex, FirstIndex);
	CHECK(FindNewestTick()->TickUpdates.HoldsNoUpdates());
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);
	FirstConsumer.BeginConsumerFrame(3.0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 1.0f);
	FirstConsumer.EndConsumerFrame();

	// A consumer type never seen before joins: the stream's first tick is still its newest one, but holds nothing, so the
	// consumer starts from a join tick
	FStateStreamConsumer LateConsumer(ManagerPtr, GetConsumerTypeId<FLeavingConsumerType>());
	LateConsumer.AddStateStream(StateStreamPtr);
	SealQuietTick(4.0);
	CHECK(FindNewestTick()->TickUpdates.IsJoinTick());
	FirstConsumer.BeginConsumerFrame(4.0);
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(4.0);
	TEntityConsumerProxy<FStateStreamBaseEntity>& LateProxy = GetConsumerProxy(StateStream, GetConsumerTypeId<FLeavingConsumerType>());
	REQUIRE(LateProxy.GetConsumerTick<EComponentTickType::Published>() != nullptr);
	CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 1.0f);
	CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityB.GetEntityIndex()).ComponentData, 7.0f);
	CHECK(LateProxy.HasEntityTag(EEntityTagType::Created, EntityB.GetEntityIndex()));
	LateConsumer.EndConsumerFrame();

	// Written and quiet times in turn: one tick per written time, and the stream is left with its newest tick alone,
	// holding nothing, after each quiet one
	for (int32 TimeIndex = 0; TimeIndex < 4; ++TimeIndex)
	{
		const double WrittenTime = 5.0 + 2.0 * TimeIndex;
		const uint32 IndexBefore = FindNewestTick()->TickIndex;
		Producer.BeginProducerTick();
		EntityA.SetComponentData(FCompA(float(WrittenTime)));
		Producer.EndProducerTick(WrittenTime);
		CHECK_EQUAL(FindNewestTick()->TickIndex, IndexBefore + 1);
		FirstConsumer.BeginConsumerFrame(WrittenTime);
		FirstConsumer.EndConsumerFrame();
		LateConsumer.BeginConsumerFrame(WrittenTime);
		LateConsumer.EndConsumerFrame();

		SealQuietTick(WrittenTime + 1.0);
		CHECK_EQUAL(FindNewestTick()->TickIndex, IndexBefore + 1);
		CHECK(FindNewestTick()->TickUpdates.HoldsNoUpdates());
		CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);
		FirstConsumer.BeginConsumerFrame(WrittenTime + 1.0);
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, float(WrittenTime));
		FirstConsumer.EndConsumerFrame();
		LateConsumer.BeginConsumerFrame(WrittenTime + 1.0);
		CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, float(WrittenTime));
		LateConsumer.EndConsumerFrame();
	}

	// A deletion: the entity is freed once both consumers applied its tick, which no tick followed
	const int32 EntityIndexB = EntityB.GetEntityIndex();
	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(20.0);
	FirstConsumer.BeginConsumerFrame(20.0);
	FirstConsumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 2);
	Producer.EndProducerTick(20.0);
	LateConsumer.BeginConsumerFrame(20.0);
	LateConsumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 1);

	// Its index is free: the next entity takes it, with no component of the one before
	TStateStreamHandle<FStateStreamBaseEntity> EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	CHECK_EQUAL(EntityC.GetEntityIndex(), EntityIndexB);
	Producer.EndProducerTick(21.0);
	FirstConsumer.BeginConsumerFrame(21.0);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(EEntityTagType::Created, EntityC.GetEntityIndex()));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityC.GetEntityIndex()));
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityA.GetEntityIndex()).ComponentData, 11.0f);
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(21.0);
	CHECK(LateProxy.HasEntityTag(EEntityTagType::Created, EntityC.GetEntityIndex()));
	CHECK_FALSE(LateProxy.HasValidComponent<FCompA>(EntityC.GetEntityIndex()));
	LateConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(22.0);
	LateConsumer.RemoveStateStream(StateStreamPtr);
	FirstConsumer.RemoveStateStream(StateStreamPtr);
}

// A consumer proxy starts from a join tick, also when the stream's first tick is still held: it shows nothing of the stream
// until the close after it joined, which is the join tick it asked for.
TEST_CASE("StateStream::ConsumerStartsFromJoinTick", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// Two ticks no consumer read: the producer holds both
	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(1.0);
	Producer.BeginProducerTick();
	Entity.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(2.0);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 2u);

	// The chain holds no join tick yet: the consumer's first frame takes nothing in
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	Consumer.BeginConsumerFrame(2.0);
	CHECK(GetConsumerProxy(StateStream).GetConsumerTick<EComponentTickType::Published>() == nullptr);
	Consumer.EndConsumerFrame();

	// The next close is the join tick, with nothing written: the consumer starts from it
	Producer.BeginProducerTick();
	Producer.EndProducerTick(3.0);
	CHECK(GetProducerProxy(StateStream).GetProducerTick<EComponentTickType::Newest>()->TickUpdates.IsJoinTick());
	Consumer.BeginConsumerFrame(3.0);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(EEntityTagType::Created, Entity.GetEntityIndex()));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(4.0);
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::SameTimeTicksDeletion", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityD = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityD.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(0);
	const int32 EntityIndexD = EntityD.GetEntityIndex();

	Consumer.BeginConsumerFrame(0);
	Consumer.EndConsumerFrame();

	// One frame sealed twice: D is deleted by the first tick, A written by both
	Producer.BeginProducerTick();
	EntityD.ReleaseEntityData();
	EntityA.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(100);

	// The part-way frame sees D's deletion
	Consumer.BeginConsumerFrame(50);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexD));
	Consumer.EndConsumerFrame();

	// The first tick is retained after a part-way frame, so D is still held, but its deletion-tick Dirty tags
	// must not come back with the re-lerp of the same-time predecessors: only A is dirty
	Consumer.BeginConsumerFrame(75);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexD));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndexD));
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 1);
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::SameTimeTicksDeletionThreeSeals", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityE = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityE.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(0);
	const int32 EntityIndexE = EntityE.GetEntityIndex();

	Consumer.BeginConsumerFrame(0);
	Consumer.EndConsumerFrame();

	// One frame sealed three times: E is written by the first tick and deleted by the second, A written by the third
	Producer.BeginProducerTick();
	EntityE.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityE.ReleaseEntityData();
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(50);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexE));
	Consumer.EndConsumerFrame();

	// The first tick's Dirty tags, combined after the second's, must not bring E back
	Consumer.BeginConsumerFrame(75);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexE));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndexE));
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 1);
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::OneSystemPerPayload", "[StateStream]")
{
	using namespace UE::StateStream;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Two distinct lambdas against the same payload (the one EntitySetup already uses): the payload
	// type, not the lambda type, keys the system, so only the first registration ever runs.
	int32 FirstCount = 0;
	int32 SecondCount = 0;

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.EnqueueQuerySystem<"UpdateBaseComponent", FTestConsumerType>(1.0f, 2.0f,
		[&FirstCount](const FStateStreamBaseEntity&, const float&, const float&) { ++FirstCount; });
	EntityB.EnqueueQuerySystem<"UpdateBaseComponent", FTestConsumerType>(1.0f, 2.0f,
		[&SecondCount](const FStateStreamBaseEntity&, const float&, const float&) { ++SecondCount; });
	Producer.EndProducerTick(10);

	Consumer.BeginConsumerFrame(10);
	Consumer.ExecuteRegisteredSystems();
	Consumer.EndConsumerFrame();

	CHECK_EQUAL(FirstCount, 2);
	CHECK_EQUAL(SecondCount, 0);

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(20);

}

namespace UE::StateStream
{
	// Dynamic-tag test types (file scope so GetTagTypeId sees stable names)
	struct FTestTagA {};
	struct FTestTagB {};
}

TEST_CASE("StateStream::DynamicTags", "[StateStream]")
{
	using namespace UE::StateStream;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	// Single-threaded test: the consumer takes delivery of published ticks at BeginFrame.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	using FComponentTypeA = TStateStreamBaseComponent<float,3>;

	// Tick 1: two entities; A gets a component and triggers TagA
	Producer.BeginProducerTick();
	auto EntityHandleA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityHandleB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityHandleA.SetComponentData(FComponentTypeA(1.0f));
	EntityHandleA.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(10);

	// Frame 1 observes tick 1: TagA fires exactly once, on entity A only
	Consumer.BeginConsumerFrame(10);
	{
		int32 Count = 0;
		int32 TaggedIndex = INDEX_NONE;
		GetConsumerProxy(StateStream).QueryTaggedEntities<FTestTagA>(
			[&Count, &TaggedIndex](const FStateStreamBaseEntity&, const int32 EntityIndex) { ++Count; TaggedIndex = EntityIndex; });
		CHECK_EQUAL(Count, 1);
		CHECK_EQUAL(TaggedIndex, static_cast<int32>(EntityHandleA.GetEntityIndex()));
		CHECK_EQUAL(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::GetTagTypeId<UE::StateStream::FStateStreamBaseEntity, FTestTagA>(), EntityHandleA.GetEntityIndex()), true);
		CHECK_EQUAL(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::GetTagTypeId<UE::StateStream::FStateStreamBaseEntity, FTestTagA>(), EntityHandleB.GetEntityIndex()), false);

		// Untriggered tag type: absent id resolves to an empty set
		int32 CountB = 0;
		GetConsumerProxy(StateStream).QueryTaggedEntities<FTestTagB>(
			[&CountB](const FStateStreamBaseEntity&, const int32) { ++CountB; });
		CHECK_EQUAL(CountB, 0);

		// Filter composition: dynamic tag AND component validity
		int32 FilterCount = 0;
		GetConsumerProxy(StateStream).QueryFilteredEntities(Filter::Tagged<FTestTagA> && Filter::Valid<FComponentTypeA>,
			[&FilterCount](const TComponentIterator<FStateStreamBaseEntity>&, bool, bool, bool) { ++FilterCount; });
		CHECK_EQUAL(FilterCount, 1);
	}
	Consumer.EndConsumerFrame();

	// Ticks 2+3 land in one render window, tagging different entities: the union yields both
	Producer.BeginProducerTick();
	EntityHandleA.TriggerTagData<FTestTagB>();
	Producer.EndProducerTick(20);
	Producer.BeginProducerTick();
	EntityHandleB.TriggerTagData<FTestTagB>();
	Producer.EndProducerTick(30);

	Consumer.BeginConsumerFrame(30);
	{
		int32 Count = 0;
		GetConsumerProxy(StateStream).QueryTaggedEntities<FTestTagB>(
			[&Count](const FStateStreamBaseEntity&, const int32) { ++Count; });
		CHECK_EQUAL(Count, 2);
		// One-shot: TagA (consumed by frame 1) is gone
		CHECK_EQUAL(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::GetTagTypeId<UE::StateStream::FStateStreamBaseEntity, FTestTagA>(), EntityHandleA.GetEntityIndex()), false);
	}
	Consumer.EndConsumerFrame();

	// A frame with no new game ticks observes an empty window: nothing fires again
	Consumer.BeginConsumerFrame(30);
	{
		int32 Count = 0;
		GetConsumerProxy(StateStream).QueryTaggedEntities<FTestTagB>(
			[&Count](const FStateStreamBaseEntity&, const int32) { ++Count; });
		CHECK_EQUAL(Count, 0);
	}
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityHandleA.ReleaseEntityData();
	EntityHandleB.ReleaseEntityData();
	Producer.EndProducerTick(40);

}

TEST_CASE("StateStream::ConsumerQueries", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Filter;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompB = TStateStreamBaseComponent<float, 6>;
	using FContext = TEntityConsumerContext<FStateStreamBaseEntity>;

	struct FQueryTag {};

	// A consumer that binds nothing, so it mixes in the walks and takes the default gate: every entity
	// a walk selects is its business.
	class FQueryConsumer
	:	public FStateStreamConsumer
	,	public TEntityConsumerQueries<FQueryConsumer>
	{
	public:
		using FStateStreamConsumer::FStateStreamConsumer;
	};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FQueryConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// The stream is reachable through the consumer only because the consumer subscribed to its lane.
	CHECK_EQUAL(Consumer.GetStateStream<FStateStreamBaseEntity>(), &StateStream);

	Producer.BeginProducerTick();
	// A marker on A lets the filtered walk prove GetEntityData reads the entity it visits.
	FStateStreamBaseEntity EntityDataA;
	EntityDataA.EntityIndex = 42;
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(MoveTemp(EntityDataA));
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityA.SetComponentData(FCompB(2.0f));
	EntityB.SetComponentData(FCompA(3.0f));
	EntityA.TriggerTagData<FQueryTag>();
	Producer.EndProducerTick(100);

	const int32 IndexA = EntityA.GetEntityIndex();
	const int32 IndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(100);

	// Counts and per-entity predicates agree with the proxy they forward to.
	CHECK_EQUAL(Consumer.NumValidEntities<FStateStreamBaseEntity>(), 2);
	CHECK_EQUAL((Consumer.NumValidComponents<FStateStreamBaseEntity, FCompA>()), 2);
	CHECK_EQUAL((Consumer.NumValidComponents<FStateStreamBaseEntity, FCompB>()), 1);
	CHECK_EQUAL((Consumer.NumDirtyComponents<FStateStreamBaseEntity, FCompA>()), 2);
	CHECK((Consumer.HasValidComponent<FStateStreamBaseEntity, FCompA>(IndexA)));
	CHECK((Consumer.HasDirtyComponent<FStateStreamBaseEntity, FCompA>(IndexA)));
	CHECK_FALSE((Consumer.HasValidComponent<FStateStreamBaseEntity, FCompB>(IndexB)));
	CHECK(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(IndexA));
	CHECK_FALSE(Consumer.HasDeletedEntity<FStateStreamBaseEntity>(IndexA));
	CHECK((Consumer.HasTaggedEntity<FStateStreamBaseEntity, FQueryTag>(IndexA)));
	CHECK_FALSE((Consumer.HasTaggedEntity<FStateStreamBaseEntity, FQueryTag>(IndexB)));

	FCompA ExtractedA(0.0f);
	CHECK((Consumer.ExtractComponentData<FStateStreamBaseEntity, FCompA>(IndexA, ExtractedA)));
	CHECK_EQUAL(ExtractedA.ComponentData, 1.0f);

	FCompB ExtractedB(0.0f);
	CHECK_FALSE((Consumer.ExtractComponentData<FStateStreamBaseEntity, FCompB>(IndexB, ExtractedB)));

	// Entity and component walks: no caller ever names the entity type - the context does, and the
	// context comes from the callable's second parameter.
	TArray<int32> Visited;
	Consumer.ForeachValidEntities([&Visited](const FStateStreamBaseEntity&, const FContext& Context)
	{
		Visited.Add(Context.EntityIndex);
		CHECK(Context.bIsCreated);
	});
	Visited.Sort();
	CHECK_EQUAL(Visited.Num(), 2);

	float ComponentSum = 0.0f;
	Consumer.ForeachDirtyComponents([&ComponentSum](const FCompA& ComponentData, const FContext&)
	{
		ComponentSum += ComponentData.ComponentData;
	});
	CHECK_EQUAL(ComponentSum, 4.0f);

	int32 NumCreated = 0;
	Consumer.ForeachCreatedEntities([&NumCreated](const FStateStreamBaseEntity&, const FContext& Context)
	{
		++NumCreated;
		CHECK(Context.bIsCreated);
	});
	CHECK_EQUAL(NumCreated, 2);

	int32 NumTagged = 0;
	Consumer.ForeachTaggedEntities<FQueryTag>([&NumTagged, IndexA](const FStateStreamBaseEntity&, const FContext& Context)
	{
		++NumTagged;
		CHECK_EQUAL(Context.EntityIndex, IndexA);
	});
	CHECK_EQUAL(NumTagged, 1);

	int32 NumFiltered = 0;
	Consumer.ForeachFilteredComponents(Valid<FCompA> && Valid<FCompB>,
		[&NumFiltered, IndexA](const TComponentIterator<FStateStreamBaseEntity>& ComponentIterator, const FContext& Context)
		{
			++NumFiltered;
			CHECK_EQUAL(Context.EntityIndex, IndexA);
			CHECK_EQUAL(ComponentIterator.GetEntityData().EntityIndex, 42u);
			CHECK_EQUAL(ComponentIterator.GetComponentData<FCompB>().ComponentData, 2.0f);
		});
	CHECK_EQUAL(NumFiltered, 1);

	Consumer.EndConsumerFrame();

	// A deletion is only observable in the window that carries it, and Created is one-shot.
	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);

	int32 NumDeleted = 0;
	Consumer.ForeachDeletedEntities([&NumDeleted, IndexB](const FStateStreamBaseEntity&, const FContext& Context)
	{
		++NumDeleted;
		CHECK_EQUAL(Context.EntityIndex, IndexB);
		CHECK(Context.bIsDeleted);
	});
	CHECK_EQUAL(NumDeleted, 1);

	int32 NumStillCreated = 0;
	Consumer.ForeachCreatedEntities([&NumStillCreated](const FStateStreamBaseEntity&, const FContext&) { ++NumStillCreated; });
	CHECK_EQUAL(NumStillCreated, 0);

	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::NestedAndConcurrentCounts", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompB = TStateStreamBaseComponent<float, 6>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerImpl.RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Enough entities to span several bit words. Every entity has A and every third one B; the third tick
	// rewrites every other A, so the valid and dirty counts differ.
	constexpr int32 NumEntities = 1000;
	constexpr int32 NumDirtyA = (NumEntities + 1) / 2;
	constexpr int32 NumValidB = (NumEntities + 2) / 3;

	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		TStateStreamHandle<FStateStreamBaseEntity>& Entity = Entities.Add_GetRef(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Entity.SetComponentData(FCompA(1.0f));
		if (Index % 3 == 0)
		{
			Entity.SetComponentData(FCompB(2.0f));
		}
	}
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	// An empty tick, so the first tick's writes are no longer a keyframe of the window measured below
	Producer.BeginProducerTick();
	Producer.EndProducerTick(200);
	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; Index += 2)
	{
		Entities[Index].SetComponentData(FCompA(3.0f));
	}
	Producer.EndProducerTick(300);

	Consumer.BeginConsumerFrame(300);
	Private::TEntityConsumerProxy<FStateStreamBaseEntity>& Proxy = GetConsumerProxy(StateStream);
	CHECK_EQUAL(Proxy.NumValidComponents<FCompA>(), NumEntities);
	CHECK_EQUAL(Proxy.NumDirtyComponents<FCompA>(), NumDirtyA);
	CHECK_EQUAL(Proxy.NumValidComponents<FCompB>(), NumValidB);
	CHECK_EQUAL(Proxy.NumDirtyComponents<FCompB>(), 0);

	// Counting inside a query callback must not disturb the query walking the same proxy
	int32 NumVisited = 0;
	bool bNestedCountsMatch = true;
	Proxy.QueryComponentData<FCompA>([&Proxy, &NumVisited, &bNestedCountsMatch](const FCompA&, int32, bool, bool)
	{
		++NumVisited;
		if (Proxy.NumDirtyComponents<FCompA>() != NumDirtyA || Proxy.NumValidComponents<FCompB>() != NumValidB)
		{
			bNestedCountsMatch = false;
		}
	}, true /*bDirtyData*/);
	CHECK_EQUAL(NumVisited, NumDirtyA);
	CHECK(bNestedCountsMatch);

	// Counts share no scratch state, so two threads counting at once both get exact results
	std::atomic<int32> NumMismatches{0};
	const auto CountRepeatedly = [&Proxy, &NumMismatches]()
	{
		for (int32 Iteration = 0; Iteration < 1000; ++Iteration)
		{
			if (Proxy.NumValidComponents<FCompA>() != NumEntities || Proxy.NumDirtyComponents<FCompA>() != NumDirtyA
				|| Proxy.NumValidComponents<FCompB>() != NumValidB)
			{
				NumMismatches.fetch_add(1, std::memory_order_relaxed);
			}
		}
	};
	FThread FirstCounter(TEXT("StateStreamCounterA"), [&CountRepeatedly]()
	{
		CountRepeatedly();
	});
	FThread SecondCounter(TEXT("StateStreamCounterB"), [&CountRepeatedly]()
	{
		CountRepeatedly();
	});
	FirstCounter.Join();
	SecondCounter.Join();
	CHECK_EQUAL(NumMismatches.load(), 0);

	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(400);

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::MultipleProducerLanes", "[StateStream]")
{
	using namespace UE::StateStream;
	using FFastComponent = TStateStreamBaseComponent<float, 3>;
	using FSlowComponent = TStateStreamBaseComponent<float, 102>;

	// Two lanes driven at different rates, read by ONE consumer: the point of lanes. Each lane
	// interpolates from its OWN keyframes, so a single consumer time lands mid-tick on one lane and
	// exactly on a tick of the other.
	struct FFastProducerType {};
	struct FSlowProducerType {};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamManager& ManagerImpl = *ManagerPtr;

	const uint32 FastLane = GetProducerTypeId<FFastProducerType>();
	const uint32 SlowLane = GetProducerTypeId<FSlowProducerType>();
	CHECK(FastLane != SlowLane);

	TEntityStateStream<FStateStreamBaseEntity>* FastStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SlowStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& FastStream = *FastStreamPtr;
	TEntityStateStream<FStateStreamSecondEntity>& SlowStream = *SlowStreamPtr;

	ManagerImpl.RegisterStateStream<FFastProducerType>(FastStreamPtr);
	ManagerImpl.RegisterStateStream<FSlowProducerType>(SlowStreamPtr);

	// One consumer for both lanes.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(FastStreamPtr);
	Consumer.AddStateStream(SlowStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 2);

	// Real producers, one per lane, attached to the streams registered above rather than creating
	// their own. Each owns its lane and drives only that lane's streams.
	FStateStreamProducer FastProducer(ManagerPtr, FFastProducerType());
	FStateStreamProducer SlowProducer(ManagerPtr, FSlowProducerType());
	CHECK_EQUAL(FastProducer.GetLaneId(), FastLane);
	CHECK_EQUAL(SlowProducer.GetLaneId(), SlowLane);
	CHECK_FALSE(FastProducer.IsInTick());

	// Both streams are reachable through it, each from its own lane.
	CHECK_EQUAL(Consumer.GetStateStream<FStateStreamBaseEntity>(), &FastStream);
	CHECK_EQUAL(Consumer.GetStateStream<FStateStreamSecondEntity>(), &SlowStream);

	// Baseline: fast lane closes at 100, slow lane closes at 100.
	FastProducer.BeginProducerTick();
	CHECK(FastProducer.IsInTick());
	CHECK_FALSE(SlowProducer.IsInTick());   // lanes tick independently
	auto FastEntity = GetProducerProxy(FastStream).AddEntityData(FStateStreamBaseEntity());
	FastEntity.SetComponentData(FFastComponent(10.0f));
	FastProducer.EndProducerTick(100);

	SlowProducer.BeginProducerTick();
	auto SlowEntity = GetProducerProxy(SlowStream).AddEntityData(FStateStreamSecondEntity());
	SlowEntity.SetComponentData(FSlowComponent(100.0f));
	SlowProducer.EndProducerTick(100);

	// The fast lane closes TWO more ticks while the slow lane closes one: 100 -> 200 -> 300 against
	// 100 -> 300. Interleaved deliberately, so neither lane sees the other mid-tick.
	FastProducer.BeginProducerTick();
	FastEntity.SetComponentData(FFastComponent(20.0f));
	FastProducer.EndProducerTick(200);

	SlowProducer.BeginProducerTick();
	SlowEntity.SetComponentData(FSlowComponent(300.0f));
	SlowProducer.EndProducerTick(300);

	FastProducer.BeginProducerTick();
	FastEntity.SetComponentData(FFastComponent(30.0f));
	FastProducer.EndProducerTick(300);

	// One frame, one time, both lanes: 150 sits halfway between the fast lane's 100 and 200 keyframes
	// (10 -> 20 gives 15) and a quarter of the way along the slow lane's 100 -> 300 span
	// (100 -> 300 gives 150).
	Consumer.BeginConsumerFrame(150);
	CHECK_EQUAL(GetConsumerProxy(FastStream).GetComponentData<FFastComponent>(FastEntity.GetEntityIndex()).ComponentData, 15.0f);
	CHECK_EQUAL(GetConsumerProxy(SlowStream).GetComponentData<FSlowComponent>(SlowEntity.GetEntityIndex()).ComponentData, 150.0f);
	Consumer.EndConsumerFrame();

	// Landing exactly on a shared tick time gives both lanes their published values, not a blend.
	Consumer.BeginConsumerFrame(300);
	CHECK_EQUAL(GetConsumerProxy(FastStream).GetComponentData<FFastComponent>(FastEntity.GetEntityIndex()).ComponentData, 30.0f);
	CHECK_EQUAL(GetConsumerProxy(SlowStream).GetComponentData<FSlowComponent>(SlowEntity.GetEntityIndex()).ComponentData, 300.0f);
	Consumer.EndConsumerFrame();

	// Each entity is released on its own lane, inside a tick opened for that lane.
	const int32 SlowIndex = SlowEntity.GetEntityIndex();
	FastProducer.BeginProducerTick();
	FastEntity.ReleaseEntityData();
	FastProducer.EndProducerTick(400);

	SlowProducer.BeginProducerTick();
	SlowEntity.ReleaseEntityData();
	SlowProducer.EndProducerTick(400);

	// Dropping one lane leaves the other readable.
	Consumer.RemoveStateStream(FastStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 1);
	CHECK_EQUAL(Consumer.GetStateStream<FStateStreamSecondEntity>(), &SlowStream);

	// The fast lane's 400 batch was still queued when it was dropped: the next frame must not deliver it.
	Consumer.BeginConsumerFrame(400);
	CHECK_EQUAL(GetConsumerProxy(FastStream).GetConsumerTick<EComponentTickType::Published>()->TickTime, 300);
	CHECK(GetConsumerProxy(SlowStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, SlowIndex));
	Consumer.EndConsumerFrame();

	Consumer.RemoveStateStream(SlowStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 0);
}

TEST_CASE("StateStream::ConsumerTargetFollowsOldestLane", "[StateStream]")
{
	using namespace UE::StateStream;
	using FLeadComponent = TStateStreamBaseComponent<float, 3>;
	using FLagComponent = TStateStreamBaseComponent<float, 102>;

	// Each delivered batch retargets the consumer to the oldest newest tick across its lanes, so a lane that
	// closes less often holds the target back instead of being interpolated past what it published.
	struct FLeadProducerType {};
	struct FLagProducerType {};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	TEntityStateStream<FStateStreamBaseEntity>* LeadStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* LagStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FLeadProducerType>(LeadStreamPtr);
	ManagerPtr->RegisterStateStream<FLagProducerType>(LagStreamPtr);

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(LeadStreamPtr);
	Consumer.AddStateStream(LagStreamPtr);

	FStateStreamProducer LeadProducer(ManagerPtr, FLeadProducerType());
	FStateStreamProducer LagProducer(ManagerPtr, FLagProducerType());

	// A lane that has published nothing yet does not hold the target back.
	LeadProducer.BeginProducerTick();
	auto LeadEntity = GetProducerProxy(*LeadStreamPtr).AddEntityData(FStateStreamBaseEntity());
	LeadEntity.SetComponentData(FLeadComponent(10.0f));
	LeadProducer.EndProducerTick(100);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 100);

	LagProducer.BeginProducerTick();
	auto LagEntity = GetProducerProxy(*LagStreamPtr).AddEntityData(FStateStreamSecondEntity());
	LagEntity.SetComponentData(FLagComponent(100.0f));
	LagProducer.EndProducerTick(100);

	LeadProducer.BeginProducerTick();
	LeadEntity.SetComponentData(FLeadComponent(20.0f));
	LeadProducer.EndProducerTick(200);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 100);

	// No explicit time: the frame lands on the lagging lane's newest tick, even though the lead lane has a newer one.
	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(*LeadStreamPtr).GetComponentData<FLeadComponent>(LeadEntity.GetEntityIndex()).ComponentData, 10.0f);
	CHECK_EQUAL(GetConsumerProxy(*LagStreamPtr).GetComponentData<FLagComponent>(LagEntity.GetEntityIndex()).ComponentData, 100.0f);
	Consumer.EndConsumerFrame();

	LagProducer.BeginProducerTick();
	LagEntity.SetComponentData(FLagComponent(300.0f));
	LagProducer.EndProducerTick(300);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 200);

	// A requested time, as the render loop sets per sub-frame, applies to the next frame only.
	Consumer.RequestInterpolationTime(150);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 150);
	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(*LeadStreamPtr).GetComponentData<FLeadComponent>(LeadEntity.GetEntityIndex()).ComponentData, 15.0f);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 200);

	// A delivery between the request and the frame moves the published target but not the request.
	Consumer.RequestInterpolationTime(150);
	LeadProducer.BeginProducerTick();
	LeadProducer.EndProducerTick(250);
	LagProducer.BeginProducerTick();
	LagProducer.EndProducerTick(350);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 150);
	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 150);
	CHECK_EQUAL(GetConsumerProxy(*LeadStreamPtr).GetComponentData<FLeadComponent>(LeadEntity.GetEntityIndex()).ComponentData, 15.0f);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 250);

	// Once the lagging lane is dropped it no longer holds the target back.
	Consumer.RemoveStateStream(LagStreamPtr);
	LeadProducer.BeginProducerTick();
	LeadEntity.SetComponentData(FLeadComponent(40.0f));
	LeadProducer.EndProducerTick(400);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 400);

	LeadProducer.BeginProducerTick();
	LeadEntity.ReleaseEntityData();
	LeadProducer.EndProducerTick(500);

	LagProducer.BeginProducerTick();
	LagEntity.ReleaseEntityData();
	LagProducer.EndProducerTick(500);

	Consumer.RemoveStateStream(LeadStreamPtr);
}

TEST_CASE("StateStream::PartialInterpolation", "[StateStream]")
{
	using namespace UE::StateStream;
	using FEarlyComponent = TStateStreamBaseComponent<float, 3>;
	using FLateComponent = TStateStreamBaseComponent<float, 6>;
	using FSecondComponent = TStateStreamBaseComponent<float, 105>;

	struct FFirstProducerType {};
	struct FSecondProducerType {};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	TEntityStateStream<FStateStreamBaseEntity>* FirstStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SecondStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FFirstProducerType>(FirstStreamPtr);
	ManagerPtr->RegisterStateStream<FSecondProducerType>(SecondStreamPtr);

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(FirstStreamPtr);
	Consumer.AddStateStream(SecondStreamPtr);

	FStateStreamProducer FirstProducer(ManagerPtr, FFirstProducerType());
	FStateStreamProducer SecondProducer(ManagerPtr, FSecondProducerType());

	FirstProducer.BeginProducerTick();
	auto FirstEntity = GetProducerProxy(*FirstStreamPtr).AddEntityData(FStateStreamBaseEntity());
	FirstEntity.SetComponentData(FEarlyComponent(10.0f));
	FirstEntity.SetComponentData(FLateComponent(100.0f));
	FirstProducer.EndProducerTick(100);

	SecondProducer.BeginProducerTick();
	auto SecondEntity = GetProducerProxy(*SecondStreamPtr).AddEntityData(FStateStreamSecondEntity());
	SecondEntity.SetComponentData(FSecondComponent(1000.0f));
	SecondProducer.EndProducerTick(100);

	const int32 FirstIndex = FirstEntity.GetEntityIndex();
	const int32 SecondIndex = SecondEntity.GetEntityIndex();

	// The early passes consume the window, so the full pass must not advance it again and lose the creations.
	Consumer.InterpolateStreamComponent<FStateStreamBaseEntity, FEarlyComponent>();
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FEarlyComponent>(FirstIndex).ComponentData, 10.0f);
	CHECK(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(FirstIndex));

	Consumer.InterpolateStreamEntity<FStateStreamSecondEntity>();
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FSecondComponent>(SecondIndex).ComponentData, 1000.0f);

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FLateComponent>(FirstIndex).ComponentData, 100.0f);
	CHECK(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(FirstIndex));
	CHECK(Consumer.HasCreatedEntity<FStateStreamSecondEntity>(SecondIndex));
	Consumer.EndConsumerFrame();

	FirstProducer.BeginProducerTick();
	FirstEntity.SetComponentData(FEarlyComponent(20.0f));
	FirstEntity.SetComponentData(FLateComponent(200.0f));
	FirstProducer.EndProducerTick(200);

	SecondProducer.BeginProducerTick();
	SecondEntity.SetComponentData(FSecondComponent(2000.0f));
	SecondProducer.EndProducerTick(200);

	// A batch delivered mid-frame moves the published target, but the open frame keeps the time it started with.
	Consumer.RequestInterpolationTime(150);
	Consumer.InterpolateStreamEntity<FStateStreamSecondEntity>();
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FSecondComponent>(SecondIndex).ComponentData, 1500.0f);

	FirstProducer.BeginProducerTick();
	FirstEntity.SetComponentData(FEarlyComponent(30.0f));
	FirstEntity.SetComponentData(FLateComponent(300.0f));
	FirstProducer.EndProducerTick(300);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 150);

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FEarlyComponent>(FirstIndex).ComponentData, 15.0f);
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FLateComponent>(FirstIndex).ComponentData, 150.0f);
	CHECK_FALSE(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(FirstIndex));
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 200);

	// The next frame takes the held batch and the new target.
	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FEarlyComponent>(FirstIndex).ComponentData, 20.0f);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FSecondComponent>(SecondIndex).ComponentData, 2000.0f);
	Consumer.EndConsumerFrame();

	FirstProducer.BeginProducerTick();
	FirstEntity.ReleaseEntityData();
	FirstProducer.EndProducerTick(400);

	SecondProducer.BeginProducerTick();
	SecondEntity.ReleaseEntityData();
	SecondProducer.EndProducerTick(400);

	Consumer.RemoveStateStream(FirstStreamPtr);
	Consumer.RemoveStateStream(SecondStreamPtr);
}

TEST_CASE("StateStream::DeclaredStreamCreatedOnSubscribe", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	auto TestLane = []() -> uint32 { return GetProducerTypeId<FTestProducerType>(); };
	const uint32 BaseId = TEntityStateStream<FStateStreamBaseEntity>::Id;
	const uint32 SecondId = TEntityStateStream<FStateStreamSecondEntity>::Id;

	int32 BaseCreates = 0;
	int32 SecondCreates = 0;
	Private::FStateStreamCreator BaseCreator(BaseId, TestLane,
		[&BaseCreates]() -> IStateStream* { ++BaseCreates; return new TEntityStateStream<FStateStreamBaseEntity>(); });
	Private::FStateStreamCreator SecondCreator(SecondId, TestLane,
		[&SecondCreates]() -> IStateStream* { ++SecondCreates; return new TEntityStateStream<FStateStreamSecondEntity>(); });

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	const uint32 LaneId = TestLane();
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// Declared streams are listed for the lane, but a lane nobody reads produces nothing.
	const TArray<uint32> LaneStreamIds = ManagerPtr->GetLaneStreamIds(LaneId);
	CHECK(LaneStreamIds.Contains(BaseId));
	CHECK(LaneStreamIds.Contains(SecondId));

	Producer.BeginProducerTick();
	CHECK(Producer.GetStateStream<FStateStreamBaseEntity>() == nullptr);
	Producer.EndProducerTick(100);

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream<FStateStreamBaseEntity>();
	CHECK_EQUAL(BaseCreates, 1);
	CHECK(Consumer.IsConsumingStream(BaseId));
	CHECK_FALSE(Consumer.IsConsumingStream(SecondId));

	// A claim is made on the consumer's thread, so the producer only adopts the stream when its next tick opens.
	CHECK(Producer.GetStateStream<FStateStreamBaseEntity>() == nullptr);

	// A frame before the stream's first close has nothing to interpolate, and skips it.
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	TEntityStateStream<FStateStreamBaseEntity>* BaseStream = Producer.GetStateStream<FStateStreamBaseEntity>();
	REQUIRE(BaseStream != nullptr);
	auto Entity = GetProducerProxy(*BaseStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	CHECK(Consumer.GetStateStream<FStateStreamBaseEntity>() == BaseStream);
	CHECK(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(Entity.GetEntityIndex()));
	CHECK_EQUAL(GetConsumerProxy(*BaseStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 10.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream<FStateStreamBaseEntity>();
	CHECK(Producer.GetStateStream<FStateStreamSecondEntity>() == nullptr);
	CHECK_EQUAL(SecondCreates, 0);
}

TEST_CASE("StateStream::ReservedStreamOpensInTick", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	auto TestLane = []() -> uint32 { return GetProducerTypeId<FTestProducerType>(); };
	const uint32 BaseId = TEntityStateStream<FStateStreamBaseEntity>::Id;
	const uint32 SecondId = TEntityStateStream<FStateStreamSecondEntity>::Id;

	Private::FStateStreamCreator BaseCreator(BaseId, TestLane,
		[]() -> IStateStream* { return new TEntityStateStream<FStateStreamBaseEntity>(); });
	Private::FStateStreamCreator SecondCreator(SecondId, TestLane,
		[]() -> IStateStream* { return new TEntityStateStream<FStateStreamSecondEntity>(); });

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());

	// A scene created mid-frame reserves on the producer's timeline: components registering after it in the same
	// tick must find the stream, so the reservation opens it in the tick already running.
	Producer.BeginProducerTick();
	Consumer.ReserveStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>* BaseStream = Producer.GetStateStream<FStateStreamBaseEntity>();
	REQUIRE(BaseStream != nullptr);
	auto Entity = GetProducerProxy(*BaseStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	Entity.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);

	// Only the reserved subset is read: the other declared stream stays uncreated.
	Consumer.AddStateStream<FStateStreamBaseEntity>();
	CHECK(Consumer.IsConsumingStream(BaseId));
	CHECK(Producer.GetStateStream<FStateStreamSecondEntity>() == nullptr);

	Consumer.BeginConsumerFrame(200);
	CHECK(Consumer.HasCreatedEntity<FStateStreamBaseEntity>(Entity.GetEntityIndex()));
	CHECK_EQUAL(GetConsumerProxy(*BaseStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 20.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream<FStateStreamBaseEntity>();
}

TEST_CASE("StateStream::ConsumerTypesReadDifferentStreams", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompSecond = TStateStreamBaseComponent<float, 102>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	const uint32 SecondTypeId = GetConsumerTypeId<FTestSecondConsumerType>();

	TEntityStateStream<FStateStreamBaseEntity>* BaseStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SecondStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(BaseStreamPtr);
	ManagerPtr->RegisterStateStream<FTestProducerType>(SecondStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(BaseStreamPtr);
	FStateStreamConsumer SecondConsumer(ManagerPtr, SecondTypeId);
	SecondConsumer.AddStateStream(SecondStreamPtr->GetStreamId());
	CHECK(Consumer.IsConsumingStream(BaseStreamPtr->GetStreamId()));
	CHECK(SecondConsumer.IsConsumingStream(SecondStreamPtr->GetStreamId()));

	Producer.BeginProducerTick();
	auto BaseEntity = GetProducerProxy(*BaseStreamPtr).AddEntityData(FStateStreamBaseEntity());
	BaseEntity.SetComponentData(FCompA(10.0f));
	auto SecondEntity = GetProducerProxy(*SecondStreamPtr).AddEntityData(FStateStreamSecondEntity());
	SecondEntity.SetComponentData(FCompSecond(100.0f));
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(*BaseStreamPtr).GetComponentData<FCompA>(BaseEntity.GetEntityIndex()).ComponentData, 10.0f);
	Consumer.EndConsumerFrame();

	SecondConsumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr, SecondTypeId).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 100.0f);
	SecondConsumer.EndConsumerFrame();

	// Every tick closes on every stream of the lane, so a consumer whose stream had no writes still advances.
	Producer.BeginProducerTick();
	BaseEntity.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(200);
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 200);
	CHECK_EQUAL(SecondConsumer.GetInterpolationTime(), 200);

	Producer.BeginProducerTick();
	BaseEntity.ReleaseEntityData();
	SecondEntity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream(BaseStreamPtr);
	SecondConsumer.RemoveStateStream(SecondStreamPtr);
}

TEST_CASE("StateStream::SameTypeConsumersSplitLane", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompSecond = TStateStreamBaseComponent<float, 102>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	TEntityStateStream<FStateStreamBaseEntity>* BaseStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SecondStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(BaseStreamPtr);
	ManagerPtr->RegisterStateStream<FTestProducerType>(SecondStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// Ownership is per stream, so two consumers of one type can share a lane as long as they read different streams.
	FStateStreamConsumer BaseConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	BaseConsumer.AddStateStream<FStateStreamBaseEntity>();
	FStateStreamConsumer SecondConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	SecondConsumer.AddStateStream<FStateStreamSecondEntity>();

	Producer.BeginProducerTick();
	auto BaseEntity = GetProducerProxy(*BaseStreamPtr).AddEntityData(FStateStreamBaseEntity());
	BaseEntity.SetComponentData(FCompA(10.0f));
	auto SecondEntity = GetProducerProxy(*SecondStreamPtr).AddEntityData(FStateStreamSecondEntity());
	SecondEntity.SetComponentData(FCompSecond(100.0f));
	Producer.EndProducerTick(100);

	BaseConsumer.BeginConsumerFrame(100);
	CHECK(BaseConsumer.GetStateStream<FStateStreamBaseEntity>() == BaseStreamPtr);
	CHECK_EQUAL(GetConsumerProxy(*BaseStreamPtr).GetComponentData<FCompA>(BaseEntity.GetEntityIndex()).ComponentData, 10.0f);
	BaseConsumer.EndConsumerFrame();

	SecondConsumer.BeginConsumerFrame(100);
	CHECK(SecondConsumer.GetStateStream<FStateStreamSecondEntity>() == SecondStreamPtr);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 100.0f);
	SecondConsumer.EndConsumerFrame();

	// Releasing one consumer's streams leaves the other reading its own.
	BaseConsumer.RemoveStateStream(BaseStreamPtr);
	CHECK_FALSE(BaseConsumer.IsConsumingStream(TEntityStateStream<FStateStreamBaseEntity>::Id));

	Producer.BeginProducerTick();
	SecondEntity.SetComponentData(FCompSecond(200.0f));
	Producer.EndProducerTick(200);

	SecondConsumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 200.0f);
	SecondConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	BaseEntity.ReleaseEntityData();
	SecondEntity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	SecondConsumer.RemoveStateStream(SecondStreamPtr);
}

TEST_CASE("StateStream::AddStateStreamsAcrossLanes", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompSecond = TStateStreamBaseComponent<float, 102>;

	struct FFirstProducerType {};
	struct FSecondProducerType {};

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	const uint32 BaseId = TEntityStateStream<FStateStreamBaseEntity>::Id;
	const uint32 SecondId = TEntityStateStream<FStateStreamSecondEntity>::Id;

	TEntityStateStream<FStateStreamBaseEntity>* FirstStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SecondStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FFirstProducerType>(FirstStreamPtr);
	ManagerPtr->RegisterStateStream<FSecondProducerType>(SecondStreamPtr);
	FStateStreamProducer FirstProducer(ManagerPtr, FFirstProducerType());
	FStateStreamProducer SecondProducer(ManagerPtr, FSecondProducerType());

	// One call names streams only; each joins the lane it was declared or registered on.
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStreams({BaseId, SecondId});
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 2);
	CHECK(Consumer.IsConsumingStream(BaseId));
	CHECK(Consumer.IsConsumingStream(SecondId));

	FirstProducer.BeginProducerTick();
	auto FirstEntity = GetProducerProxy(*FirstStreamPtr).AddEntityData(FStateStreamBaseEntity());
	FirstEntity.SetComponentData(FCompA(10.0f));
	FirstProducer.EndProducerTick(100);

	SecondProducer.BeginProducerTick();
	auto SecondEntity = GetProducerProxy(*SecondStreamPtr).AddEntityData(FStateStreamSecondEntity());
	SecondEntity.SetComponentData(FCompSecond(100.0f));
	SecondProducer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(*FirstStreamPtr).GetComponentData<FCompA>(FirstEntity.GetEntityIndex()).ComponentData, 10.0f);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 100.0f);
	Consumer.EndConsumerFrame();

	// Releasing the stream of one lane drops that lane only.
	Consumer.RemoveStateStream(BaseId);
	CHECK_FALSE(Consumer.IsConsumingStream(BaseId));
	CHECK(Consumer.IsConsumingStream(SecondId));
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 1);

	FirstProducer.BeginProducerTick();
	FirstEntity.ReleaseEntityData();
	FirstProducer.EndProducerTick(200);

	SecondProducer.BeginProducerTick();
	SecondEntity.ReleaseEntityData();
	SecondProducer.EndProducerTick(200);

	Consumer.RemoveStateStream(SecondId);
}

TEST_CASE("StateStream::RemoveStateStreamKeepsLane", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FCompSecond = TStateStreamBaseComponent<float, 102>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	TEntityStateStream<FStateStreamBaseEntity>* BaseStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamSecondEntity>* SecondStreamPtr = new TEntityStateStream<FStateStreamSecondEntity>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(BaseStreamPtr);
	ManagerPtr->RegisterStateStream<FTestProducerType>(SecondStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(BaseStreamPtr);
	Consumer.AddStateStream(SecondStreamPtr);

	Producer.BeginProducerTick();
	auto BaseEntity = GetProducerProxy(*BaseStreamPtr).AddEntityData(FStateStreamBaseEntity());
	BaseEntity.SetComponentData(FCompA(10.0f));
	auto SecondEntity = GetProducerProxy(*SecondStreamPtr).AddEntityData(FStateStreamSecondEntity());
	SecondEntity.SetComponentData(FCompSecond(100.0f));
	Producer.EndProducerTick(100);

	// Released with its tick still queued: the lane stays read for the other stream, whose tick still applies.
	Consumer.RemoveStateStream(BaseStreamPtr);
	CHECK_FALSE(Consumer.IsConsumingStream(BaseStreamPtr->GetStreamId()));
	CHECK(Consumer.IsConsumingStream(SecondStreamPtr->GetStreamId()));
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 1);

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 100);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 100.0f);
	Consumer.EndConsumerFrame();

	// Another consumer of the same type picks the released stream up: it joins on the next close.
	FStateStreamConsumer BaseConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	BaseConsumer.AddStateStream<FStateStreamBaseEntity>();

	Producer.BeginProducerTick();
	BaseEntity.SetComponentData(FCompA(20.0f));
	SecondEntity.SetComponentData(FCompSecond(200.0f));
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), 200);
	CHECK_EQUAL(GetConsumerProxy(*SecondStreamPtr).GetComponentData<FCompSecond>(SecondEntity.GetEntityIndex()).ComponentData, 200.0f);
	Consumer.EndConsumerFrame();

	BaseConsumer.BeginConsumerFrame(200);
	CHECK(BaseConsumer.HasCreatedEntity<FStateStreamBaseEntity>(BaseEntity.GetEntityIndex()));
	CHECK_EQUAL(GetConsumerProxy(*BaseStreamPtr).GetComponentData<FCompA>(BaseEntity.GetEntityIndex()).ComponentData, 20.0f);
	BaseConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	BaseEntity.ReleaseEntityData();
	SecondEntity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.RemoveStateStream(SecondStreamPtr);
	CHECK_EQUAL(Consumer.GetProducerLanes().Num(), 0);
	BaseConsumer.RemoveStateStream<FStateStreamBaseEntity>();
}

TEST_CASE("StateStream::EventsFireOnceAcrossFrames", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Counts what the current frame delivers, so an event seen twice shows
	struct FFrameEvents
	{
		int32 NumCreated = 0;
		int32 NumDeleted = 0;
		int32 NumTagged = 0;
	};
	auto CountFrameEvents = [&StateStream]()
	{
		FFrameEvents Events;
		GetConsumerProxy(StateStream).QueryCreatedEntities([&Events](const FStateStreamBaseEntity&, const int32) { ++Events.NumCreated; });
		GetConsumerProxy(StateStream).QueryDeletedEntities([&Events](const FStateStreamBaseEntity&, const int32) { ++Events.NumDeleted; });
		GetConsumerProxy(StateStream).QueryTaggedEntities<FTestTagA>([&Events](const FStateStreamBaseEntity&, const int32) { ++Events.NumTagged; });
		return Events;
	};
	auto CheckNoFrameEvents = [&CountFrameEvents]()
	{
		const FFrameEvents Events = CountFrameEvents();
		CHECK_EQUAL(Events.NumCreated, 0);
		CHECK_EQUAL(Events.NumDeleted, 0);
		CHECK_EQUAL(Events.NumTagged, 0);
	};

	// One frame sealed twice at the same time: A and B created by the first tick, C by the second, the tag on B then A
	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(1.0f));
	EntityB.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(10);

	Producer.BeginProducerTick();
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityC.SetComponentData(FCompA(1.0f));
	EntityA.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(10);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexC = EntityC.GetEntityIndex();

	// A part-way frame toward them delivers each event once, then frames toward the same ticks deliver none
	Consumer.BeginConsumerFrame(5);
	{
		const FFrameEvents Events = CountFrameEvents();
		CHECK_EQUAL(Events.NumCreated, 3);
		CHECK_EQUAL(Events.NumDeleted, 0);
		CHECK_EQUAL(Events.NumTagged, 2);
		CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Dirty, EntityIndexC));
	}
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(8);
	CheckNoFrameEvents();
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(10);
	CheckNoFrameEvents();
	Consumer.EndConsumerFrame();

	// One frame skipping three keyframes delivers each of their events once. B tagged by two of them is seen once.
	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(20);

	Producer.BeginProducerTick();
	EntityB.TriggerTagData<FTestTagA>();
	EntityC.TriggerTagData<FTestTagA>();
	EntityC.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(30);

	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(40);

	Consumer.BeginConsumerFrame(40);
	{
		const FFrameEvents Events = CountFrameEvents();
		CHECK_EQUAL(Events.NumCreated, 0);
		CHECK_EQUAL(Events.NumDeleted, 2);
		CHECK_EQUAL(Events.NumTagged, 2);
		CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Dirty, EntityIndexA));
	}
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Producer.EndProducerTick(50);

	Consumer.BeginConsumerFrame(45);
	CheckNoFrameEvents();
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Dirty, EntityIndexA));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(50);
	CheckNoFrameEvents();
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(60);
}

TEST_CASE("StateStream::SkippedKeyframesValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };

	// B is written only by the first tick, A by every one
	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(100.0f));
	Producer.EndProducerTick(10);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(10);
	Consumer.EndConsumerFrame();

	for (int32 TickTime = 20; TickTime <= 40; TickTime += 10)
	{
		Producer.BeginProducerTick();
		EntityA.SetComponentData(FCompA(float(TickTime / 10)));
		Producer.EndProducerTick(TickTime);
	}

	// Skipping the ticks at 20 and 30, the lerp runs between the two around the frame time
	Consumer.BeginConsumerFrame(35);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 3.5f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 100.0f));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndexB));
	Consumer.EndConsumerFrame();

	// The ticks before the lerp start retire: A and B still hold their values, B's from Base
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FCompA>(), 2);
	Producer.EndProducerTick(50);

	Consumer.BeginConsumerFrame(40);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 4.0f));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FCompA>(), 2);
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(60);
}

TEST_CASE("StateStream::LerpSetSnapsWhenLerpStartMoves", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };
	auto Dirty = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndex); };

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(200);

	// Part-way frames toward the same tick keep blending A, and leave B alone
	Consumer.BeginConsumerFrame(150);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.5f));
	CHECK(Dirty(EntityIndexA));
	CHECK_FALSE(Dirty(EntityIndexB));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(175);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.75f));
	CHECK(Dirty(EntityIndexA));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityB.SetComponentData(FCompA(30.0f));
	Producer.EndProducerTick(300);

	// The lerp start moves past A's write: A shows its final value once, B starts blending
	Consumer.BeginConsumerFrame(250);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	CHECK(Dirty(EntityIndexA));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 20.0f));
	CHECK(Dirty(EntityIndexB));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(275);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	CHECK_FALSE(Dirty(EntityIndexA));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 25.0f));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(300);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 30.0f));
	CHECK(Dirty(EntityIndexB));
	CHECK_FALSE(Dirty(EntityIndexA));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(400);
}

TEST_CASE("StateStream::SnapComponentDataUntilTick", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };
	auto Snap = [&Consumer](int32 EntityIndex, uint32 SnapTickIndex) { return Consumer.SnapComponentData<FStateStreamBaseEntity, FCompA>(EntityIndex, SnapTickIndex); };

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	// A frame landing on its tick shows it as written: nothing to snap
	Consumer.BeginConsumerFrame(100);
	CHECK(Snap(EntityIndexA, 0) == 0);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(200);

	// The snap shows A's newest write instead of the blend, and leaves B, which is not blending, alone
	Consumer.BeginConsumerFrame(150);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.5f));
	const uint32 SnapTickIndex = Snap(EntityIndexA, 0);
	CHECK(SnapTickIndex != 0);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	CHECK(Snap(EntityIndexB, 0) == SnapTickIndex);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 10.0f));
	Consumer.EndConsumerFrame();

	// The next frame toward the same tick blends again until snapped again
	Consumer.BeginConsumerFrame(175);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.75f));
	CHECK(Snap(EntityIndexA, SnapTickIndex) == SnapTickIndex);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(300);

	// The snapped tick is the lerp start now: it shows as written, and the blend after it is left alone
	Consumer.BeginConsumerFrame(250);
	CHECK(Snap(EntityIndexA, SnapTickIndex) == 0);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.5f));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(400);
}

namespace BlendTaggedEntitiesTest
{
	using namespace UE::StateStream;

	/** A context carrying the consumer's own data, filled by its MakeContext, as the render consumer's carries the scene data id */
	struct FBlendContext : TEntityConsumerContext<FStateStreamBaseEntity>
	{
		using TEntityConsumerContext<FStateStreamBaseEntity>::TEntityConsumerContext;

		/** Twice the entity index, to tell a filled context from a default one */
		int32 DoubledIndex = INDEX_NONE;
	};

	class FBlendQueryConsumer
	:	public FStateStreamConsumer
	,	public TEntityConsumerQueries<FBlendQueryConsumer>
	{
	public:
		using FStateStreamConsumer::FStateStreamConsumer;

		/** Fills FBlendContext's own data, as FRenderStateStreamConsumer fills the scene data id */
		template<typename ContextType>
		ContextType MakeContext(const int32 EntityIndex, const bool bIsCreated, const bool bIsDeleted, const bool bIsDirty) const
		{
			ContextType Context(EntityIndex, bIsCreated, bIsDeleted, bIsDirty);
			if constexpr (std::is_same_v<ContextType, FBlendContext>)
			{
				Context.DoubledIndex = EntityIndex * 2;
			}
			return Context;
		}
	};
}

TEST_CASE("StateStream::BlendTaggedEntities", "[StateStream]")
{
	using namespace BlendTaggedEntitiesTest;
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FBlendQueryConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Visited = [&Consumer]()
	{
		TArray<int32> EntityIndices;
		Consumer.ForeachTaggedEntities<FTestTagA>([&EntityIndices](const FStateStreamBaseEntity&, const FBlendContext& Context)
		{
			CHECK_EQUAL(Context.DoubledIndex, Context.EntityIndex * 2);
			EntityIndices.Add(Context.EntityIndex);
		}, ETagWindow::Blended);
		return EntityIndices;
	};

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(*StateStreamPtr).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(*StateStreamPtr).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndexA = EntityA.GetEntityIndex();

	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	EntityA.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(200);

	// Every frame blending toward the tagged tick visits the tag, not only the frame it enters the window
	Consumer.BeginConsumerFrame(150);
	CHECK(Visited() == TArray<int32>({ EntityIndexA }));
	Consumer.EndConsumerFrame();
	Consumer.BeginConsumerFrame(175);
	CHECK(Visited() == TArray<int32>({ EntityIndexA }));
	Consumer.EndConsumerFrame();

	// Landing on the tagged tick: it shows as written, nothing blends toward it
	Consumer.BeginConsumerFrame(200);
	CHECK(Visited().IsEmpty());
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(3.0f));
	Producer.EndProducerTick(300);

	// The tagged tick is the lerp start: the blend after it is not tagged
	Consumer.BeginConsumerFrame(250);
	CHECK(Visited().IsEmpty());
	Consumer.EndConsumerFrame();

	// A frame taking in two ticks: the tag of the one it shows as written is not visited for the blend toward the next
	Producer.BeginProducerTick();
	EntityB.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(400);
	Producer.BeginProducerTick();
	EntityB.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(500);

	Consumer.BeginConsumerFrame(450);
	CHECK(Visited().IsEmpty());
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(600);
}

TEST_CASE("StateStream::SameTimeTicksAcrossFrames", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(10.0f));
	Producer.EndProducerTick(0);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();

	Consumer.BeginConsumerFrame(0);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	EntityB.SetComponentData(FCompA(20.0f));
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(50);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.5f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 15.0f));
	Consumer.EndConsumerFrame();

	// A second tick at the same time arrives after a frame already blended toward the first one
	Producer.BeginProducerTick();
	EntityB.SetComponentData(FCompA(30.0f));
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityC.SetComponentData(FCompA(5.0f));
	Producer.EndProducerTick(100);
	const int32 EntityIndexC = EntityC.GetEntityIndex();

	// Both still blend from the previous time: A toward the first tick's value, B toward the second's
	Consumer.BeginConsumerFrame(75);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.75f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 25.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexC), 5.0f));
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityIndexC));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(100);
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 2.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 30.0f));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Created, EntityIndexC));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::DeletedEntityValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityB = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	auto EntityC = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	EntityB.SetComponentData(FCompA(10.0f));
	EntityC.SetComponentData(FCompA(100.0f));
	Producer.EndProducerTick(0);
	const int32 EntityIndexA = EntityA.GetEntityIndex();
	const int32 EntityIndexB = EntityB.GetEntityIndex();
	const int32 EntityIndexC = EntityC.GetEntityIndex();

	Consumer.BeginConsumerFrame(0);
	Consumer.EndConsumerFrame();

	// A is written then deleted by the tick the frame blends toward, B deleted without a write, C only written
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(2.0f));
	EntityA.ReleaseEntityData();
	EntityB.ReleaseEntityData();
	EntityC.SetComponentData(FCompA(200.0f));
	Producer.EndProducerTick(100);

	// On its final visit a deleted entity holds its value at the lerp start, a written one never reaching its new value
	Consumer.BeginConsumerFrame(50);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexA));
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexB));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexA), 1.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexB), 10.0f));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexC), 150.0f));
	Consumer.EndConsumerFrame();

	// From the next frame on they have no component, while the deletion tick is still the lerp start's successor
	Consumer.BeginConsumerFrame(75);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexA));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexB));
	CHECK(FMath::IsNearlyEqual(Value(EntityIndexC), 175.0f));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(200);
}

TEST_CASE("StateStream::SharedWholePages", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Two pages of entities, in index order
	constexpr int32 NumEntities = 2048;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	TArray<float> Expected;
	Expected.SetNumZeroed(NumEntities);
	int32 TickTime = 0;
	// Each value, as the producer reads it with no tick open (its newest tick) and as the consumer shows it on that tick
	const auto CheckClosedTick = [&](const TCHAR* Step)
	{
		Consumer.BeginConsumerFrame(TickTime);
		int32 NumWrongProducerValues = 0;
		int32 NumWrongConsumerValues = 0;
		for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
		{
			const FCompA* ProducerValue = Entities[EntitySlot].ReadComponentData<FCompA>();
			NumWrongProducerValues += (!ProducerValue || ProducerValue->ComponentData != Expected[EntitySlot]) ? 1 : 0;
			NumWrongConsumerValues += GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entities[EntitySlot].GetEntityIndex()).ComponentData != Expected[EntitySlot] ? 1 : 0;
		}
		Consumer.EndConsumerFrame();
		INFO(Step);
		CHECK_EQUAL(NumWrongProducerValues, 0);
		CHECK_EQUAL(NumWrongConsumerValues, 0);
	};
	// Each value as the producer reads it in the open tick
	const auto CountWrongOpenTickValues = [&]()
	{
		int32 NumWrongValues = 0;
		for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
		{
			const FCompA* ProducerValue = Entities[EntitySlot].ReadComponentData<FCompA>();
			NumWrongValues += (!ProducerValue || ProducerValue->ComponentData != Expected[EntitySlot]) ? 1 : 0;
		}
		return NumWrongValues;
	};

	// Tick 1 writes both pages whole: the ticks share their blocks
	Producer.BeginProducerTick();
	for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
	{
		Entities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		check(int32(Entities.Last().GetEntityIndex()) == EntitySlot);
		Expected[EntitySlot] = float(EntitySlot);
		Entities[EntitySlot].SetComponentData(FCompA(Expected[EntitySlot]));
	}
	Producer.EndProducerTick(TickTime += 100);
	CheckClosedTick(TEXT("written whole"));

	// Tick 2: page 0 modified in part, which copies the page; page 1 overwritten in part, which leaves the rest to the close
	Producer.BeginProducerTick();
	for (int32 EntitySlot = 0; EntitySlot < 1024; EntitySlot += 2)
	{
		Expected[EntitySlot] += 1000.0f;
		Entities[EntitySlot].ModifyComponentData([](FCompA& Component) { Component.ComponentData += 1000.0f; });
	}
	Expected[1500] = -1.0f;
	Entities[1500].SetComponentData(FCompA(-1.0f));
	CHECK_EQUAL(CountWrongOpenTickValues(), 0);
	Producer.EndProducerTick(TickTime += 100);
	CheckClosedTick(TEXT("modified and overwritten in part"));

	// Tick 3: both pages whole again, page 0 by modify and page 1 by overwrite
	Producer.BeginProducerTick();
	for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
	{
		if (EntitySlot < 1024)
		{
			Expected[EntitySlot] *= 2.0f;
			Entities[EntitySlot].ModifyComponentData([](FCompA& Component) { Component.ComponentData *= 2.0f; });
		}
		else
		{
			Expected[EntitySlot] = float(EntitySlot) * 3.0f;
			Entities[EntitySlot].SetComponentData(FCompA(Expected[EntitySlot]));
		}
	}
	CHECK_EQUAL(CountWrongOpenTickValues(), 0);
	Producer.EndProducerTick(TickTime += 100);
	CheckClosedTick(TEXT("written whole again"));

	// Tick 4 writes nothing: the pages stay shared
	Producer.BeginProducerTick();
	CHECK_EQUAL(CountWrongOpenTickValues(), 0);
	Producer.EndProducerTick(TickTime += 100);
	CheckClosedTick(TEXT("not written"));

	// Tick 5: a shared page overwritten in one entity, then modified in another by the same thread: the modify starts
	// from the shared value, and the close fills the rest
	Producer.BeginProducerTick();
	Expected[5] = 7.0f;
	Entities[5].SetComponentData(FCompA(7.0f));
	Expected[6] += 0.5f;
	Entities[6].ModifyComponentData([](FCompA& Component) { Component.ComponentData += 0.5f; });
	CHECK_EQUAL(CountWrongOpenTickValues(), 0);
	Producer.EndProducerTick(TickTime += 100);
	CheckClosedTick(TEXT("overwritten then modified in part"));

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(TickTime += 100);
	Consumer.BeginConsumerFrame(TickTime);
	Consumer.EndConsumerFrame();
}

TEST_CASE("StateStream::StaticWorldHoldsNoTickUpdates", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	constexpr int32 NumEntities = 1000;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	Producer.BeginProducerTick();
	for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
	{
		TStateStreamHandle<FStateStreamBaseEntity>& Entity = Entities.Add_GetRef(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Entity.SetComponentData(FCompA(float(EntityIndex)));
	}
	Producer.EndProducerTick(10);
	const FStreamMemoryStats CreatedStats = GetProducerProxy(StateStream).GetMemoryStats();
	CHECK(CreatedStats.EntityBytes > 0);
	CHECK(CreatedStats.ComponentBytes > CreatedStats.ValueBytes);
	CHECK(CreatedStats.OverheadBytes > 0);

	// The ticks after the creating one hold no list of entities, and the rest stays the same size
	FStreamMemoryStats SteadyStats;
	for (int32 TickTime = 20; TickTime <= 200; TickTime += 10)
	{
		Consumer.BeginConsumerFrame(TickTime - 10);
		Consumer.EndConsumerFrame();
		Producer.BeginProducerTick();
		if (TickTime >= 120)
		{
			const FStreamMemoryStats Stats = GetProducerProxy(StateStream).GetMemoryStats();
			if (SteadyStats.GetTotalBytes() == 0)
			{
				SteadyStats = Stats;
			}
			CHECK_EQUAL(Stats.EntityBytes, SteadyStats.EntityBytes);
			CHECK_EQUAL(Stats.ComponentBytes, SteadyStats.ComponentBytes);
			CHECK_EQUAL(Stats.OverheadBytes, SteadyStats.OverheadBytes);
		}
		Producer.EndProducerTick(TickTime);
	}
	// Once the creating tick retired, with its list of 1000 created entities
	CHECK(SteadyStats.EntityBytes < CreatedStats.EntityBytes);

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(210);
}

TEST_CASE("StateStream::WriteAfterDeletionDropped", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	EntityA.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(10);
	const int32 EntityIndexA = EntityA.GetEntityIndex();

	Consumer.BeginConsumerFrame(10);
	Consumer.EndConsumerFrame();

	// Deleted by index, as the leak backstop does, so the handle still names the entity
	Producer.BeginProducerTick();
	GetProducerProxy(StateStream).RemoveEntityData(static_cast<uint32>(EntityIndexA));
	Producer.EndProducerTick(20);

	// A write after the deletion tick, which no consumer applied yet, is dropped as the tick closes: the tick holds no value,
	// and no consumer sees it
	Producer.BeginProducerTick();
	EntityA.SetComponentData(FCompA(5.0f));
	CHECK_ENSURE(Producer.EndProducerTick(30));
	CHECK(GetProducerProxy(StateStream).GetProducerTick<EComponentTickType::Newest>()->TickUpdates.FindComponentValues(
		Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>::TypeId) == nullptr);

	Consumer.BeginConsumerFrame(20);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, EntityIndexA));
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame(30);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(EntityIndexA));
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 0);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredComponents<FCompA>(), 0);
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(40);
}

// A creation in a transaction reserves its entity at the call and publishes it at commit (FStateStreamProducer::CreateEntityData): a
// tick closed in between carries nothing of it, not even to a consumer type joining at that tick, and the publishing tick carries the
// entity with the writes made after it. An abort publishes and removes it in one tick.
TEST_CASE("StateStream::ReservedEntityPublishedLater", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::Private;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer FirstConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	FirstConsumer.AddStateStream(StateStreamPtr);

	// The first consumer reads every tick: the producer retires the first ones, so a consumer type joining later starts from a join tick
	TStateStreamHandle<FStateStreamBaseEntity> LiveEntity;
	for (int32 TickIndex = 1; TickIndex <= 4; ++TickIndex)
	{
		Producer.BeginProducerTick();
		if (TickIndex == 1)
		{
			LiveEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
		}
		LiveEntity.SetComponentData(FCompA(float(TickIndex)));
		Producer.EndProducerTick(double(TickIndex));
		FirstConsumer.BeginConsumerFrame(double(TickIndex));
		FirstConsumer.EndConsumerFrame();
	}

	// Reserved, then sealed: the tick creates nothing, and the joining consumer type takes in only the live entity
	FStateStreamConsumer LateConsumer(ManagerPtr, GetConsumerTypeId<FLeavingConsumerType>());
	LateConsumer.AddStateStream(StateStreamPtr);
	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> Entity = GetProducerProxy(StateStream).ReserveEntityData(FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	const int32 EntityIndex = Entity.GetEntityIndex();
	Producer.EndProducerTick(5.0);
	// Created by no tick: still unsealed once the tick it was reserved in closed
	CHECK_FALSE(Entity.IsEntitySealed());

	TEntityConsumerProxy<FStateStreamBaseEntity>& FirstProxy = GetConsumerProxy(StateStream);
	TEntityConsumerProxy<FStateStreamBaseEntity>& LateProxy = GetConsumerProxy(StateStream, GetConsumerTypeId<FLeavingConsumerType>());
	FirstConsumer.BeginConsumerFrame(5.0);
	CHECK_FALSE(FirstProxy.HasEntityTag(EEntityTagType::Created, EntityIndex));
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(5.0);
	REQUIRE(LateProxy.GetConsumerTick<EComponentTickType::Published>() != nullptr);
	CHECK(LateProxy.HasEntityTag(EEntityTagType::Created, LiveEntity.GetEntityIndex()));
	CHECK_FALSE(LateProxy.HasEntityTag(EEntityTagType::Created, EntityIndex));
	LateConsumer.EndConsumerFrame();

	// Published, then written: both consumer types take in the creation and the value in one tick
	Producer.BeginProducerTick();
	GetProducerProxy(StateStream).PublishEntityData(EntityIndex);
	Entity.SetComponentData(FCompA(3.0f));
	CHECK_FALSE(Entity.IsEntitySealed());
	Producer.EndProducerTick(6.0);
	CHECK(Entity.IsEntitySealed());

	FirstConsumer.BeginConsumerFrame(6.0);
	CHECK(FirstProxy.HasEntityTag(EEntityTagType::Created, EntityIndex));
	CHECK_EQUAL(FirstProxy.GetComponentData<FCompA>(EntityIndex).ComponentData, 3.0f);
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(6.0);
	CHECK(LateProxy.HasEntityTag(EEntityTagType::Created, EntityIndex));
	CHECK_EQUAL(LateProxy.GetComponentData<FCompA>(EntityIndex).ComponentData, 3.0f);
	LateConsumer.EndConsumerFrame();

	// What an abort's callback does (CreateEntityData's OnAbort; this test has no transaction): it publishes and removes the entity in one
	// tick, created and deleted in the same window
	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> AbortedEntity = GetProducerProxy(StateStream).ReserveEntityData(FStateStreamBaseEntity(), 0, EEntityMobility::Static);
	const int32 AbortedIndex = AbortedEntity.GetEntityIndex();
	GetProducerProxy(StateStream).PublishEntityData(AbortedIndex);
	AbortedEntity.ReleaseEntityData();
	Producer.EndProducerTick(7.0);

	FirstConsumer.BeginConsumerFrame(7.0);
	CHECK(FirstProxy.HasEntityTag(EEntityTagType::Created, AbortedIndex));
	CHECK(FirstProxy.HasEntityTag(EEntityTagType::Deleted, AbortedIndex));
	FirstConsumer.EndConsumerFrame();
	LateConsumer.BeginConsumerFrame(7.0);
	LateConsumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	LiveEntity.ReleaseEntityData();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(8.0);
	LateConsumer.RemoveStateStream(StateStreamPtr);
	FirstConsumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::BatchWrites", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };
	auto NumNewestUpdates = [&StateStream]()
	{
		const Private::FTickBaseState* ComponentValues = GetProducerProxy(StateStream).GetProducerTick<EComponentTickType::Newest>()->TickUpdates.FindComponentValues(
			Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>::TypeId);
		return ComponentValues ? ComponentValues->NumValues : 0;
	};

	using FEntityId = TStateStreamEntityId<FStateStreamBaseEntity>;
	TArray<FEntityId> EntityIds;
	EntityIds.SetNum(3);
	Producer.BeginProducerTick();
	StateStream.AddEntityBatch(EntityIds, [](const int32) { return FStateStreamBaseEntity(); });
	StateStream.OverwriteComponentBatch<FCompA>(EntityIds, [](const int32, FCompA& Component)
	{
		Component = FCompA(1.0f);
	});
	Producer.EndProducerTick(10);
	const int32 EntityIndex0 = EntityIds[0].GetEntityIndex();
	const int32 EntityIndex2 = EntityIds[2].GetEntityIndex();

	Consumer.BeginConsumerFrame(10);
	Consumer.EndConsumerFrame();

	// A batch starts from the previous values, a second one in the same tick writes in place, and a released id is
	// skipped: one update per written entity
	Producer.BeginProducerTick();
	StateStream.ReleaseEntityBatch(EntityIds, TArray<int32>{1});
	StateStream.ModifyComponentBatch<FCompA>(EntityIds, [](const int32 IdIndex, FCompA& Component)
	{
		Component.ComponentData += float(IdIndex + 1);
	});
	StateStream.ModifyComponentBatch<FCompA>(EntityIds, [](const int32 IdIndex, FCompA& Component)
	{
		Component.ComponentData *= 10.0f;
	});
	Producer.EndProducerTick(20);
	CHECK_EQUAL(NumNewestUpdates(), 2);

	Consumer.BeginConsumerFrame(20);
	CHECK_EQUAL(Value(EntityIndex0), 20.0f);
	CHECK_EQUAL(Value(EntityIndex2), 40.0f);
	Consumer.EndConsumerFrame();

	// An overwrite batch assigns the whole value
	Producer.BeginProducerTick();
	StateStream.OverwriteComponentBatch<FCompA>(EntityIds, [](const int32 IdIndex, FCompA& Component)
	{
		Component = FCompA(float(100 + IdIndex));
	});
	Producer.EndProducerTick(30);
	CHECK_EQUAL(NumNewestUpdates(), 2);

	Consumer.BeginConsumerFrame(30);
	CHECK_EQUAL(Value(EntityIndex0), 100.0f);
	CHECK_EQUAL(Value(EntityIndex2), 102.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	StateStream.ReleaseEntityBatch(EntityIds);
	Producer.EndProducerTick(40);
}

TEST_CASE("StateStream::BatchSpawn", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FEntityId = TStateStreamEntityId<FStateStreamBaseEntity>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Entities spawned in one batch from a source type, then given a component in one batch
	struct FSourceA {};
	constexpr int32 NumEntities = 100;
	TArray<FEntityId> EntityIds;
	EntityIds.SetNum(NumEntities);
	Producer.BeginProducerTick();
	StateStream.AddEntityBatch(EntityIds, [](const int32 IdIndex)
	{
		FStateStreamBaseEntity EntityData;
		EntityData.EntityIndex = uint32(1000 + IdIndex);
		return EntityData;
	}, GetSourceTypeId<FSourceA>());
	StateStream.OverwriteComponentBatch<FCompA>(EntityIds, [](const int32 IdIndex, FCompA& Component)
	{
		Component = FCompA(float(IdIndex));
	});
	Producer.EndProducerTick(10);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), NumEntities);

	Consumer.BeginConsumerFrame(10);
	int32 NumCreated = 0;
	GetConsumerProxy(StateStream).QueryCreatedEntities([&NumCreated](const FStateStreamBaseEntity&, const int32) { ++NumCreated; });
	CHECK_EQUAL(NumCreated, NumEntities);
	for (int32 IdIndex = 0; IdIndex < NumEntities; ++IdIndex)
	{
		REQUIRE(EntityIds[IdIndex].IsValid());
		const int32 EntityIndex = EntityIds[IdIndex].GetEntityIndex();
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetSourceType(EntityIndex), GetSourceTypeId<FSourceA>());
		CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData, float(IdIndex));
	}
	Consumer.EndConsumerFrame();

	// Releasing the ids deletes their entities
	Producer.BeginProducerTick();
	StateStream.ReleaseEntityBatch(EntityIds);
	Producer.EndProducerTick(20);

	Consumer.BeginConsumerFrame(20);
	int32 NumDeleted = 0;
	GetConsumerProxy(StateStream).QueryDeletedEntities([&NumDeleted](const FStateStreamBaseEntity&, const int32) { ++NumDeleted; });
	CHECK_EQUAL(NumDeleted, NumEntities);
	Consumer.EndConsumerFrame();
}

TEST_CASE("StateStream::EntityIdBatches", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;
	using FEntityId = TStateStreamEntityId<FStateStreamBaseEntity>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();

	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto Value = [&StateStream](const FEntityId EntityId) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityId.GetEntityIndex()).ComponentData; };
	auto IsDirty = [&StateStream](const FEntityId EntityId) { return GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityId.GetEntityIndex()); };

	// A column of ids, like a Mass fragment column: the create pass mints only the even rows
	constexpr int32 NumRows = 8;
	TArray<FEntityId> EntityIds;
	EntityIds.SetNum(NumRows);
	const TArray<int32> EvenRows = {0, 2, 4, 6};
	Producer.BeginProducerTick();
	StateStream.AddEntityBatch(EntityIds, EvenRows, [](const int32 Row)
	{
		FStateStreamBaseEntity EntityData;
		EntityData.EntityIndex = uint32(Row);
		return EntityData;
	});
	StateStream.OverwriteComponentBatch<FCompA>(EntityIds, EvenRows, [](const int32 Row, FCompA& Component)
	{
		Component = FCompA(float(Row));
	});
	Producer.EndProducerTick(10);
	for (int32 Row = 0; Row < NumRows; ++Row)
	{
		const bool bIsEvenRow = Row % 2 == 0;
		CHECK_EQUAL(EntityIds[Row].IsValid(), bIsEvenRow);
	}

	Consumer.BeginConsumerFrame(10);
	CHECK_EQUAL(Value(EntityIds[4]), 4.0f);
	Consumer.EndConsumerFrame();

	// Mint the odd rows from the whole column overload's sibling, then move the column bitwise, as Mass does when entities
	// change archetype: the moved ids keep naming their entities
	Producer.BeginProducerTick();
	StateStream.AddEntityBatch(EntityIds, TArray<int32>{1, 3, 5, 7}, [](const int32) { return FStateStreamBaseEntity(); });
	TArray<FEntityId> MovedIds;
	MovedIds.SetNumUninitialized(NumRows);
	FMemory::Memcpy(MovedIds.GetData(), EntityIds.GetData(), NumRows * sizeof(FEntityId));
	StateStream.OverwriteComponentBatch<FCompA>(MovedIds, [](const int32 Row, FCompA& Component)
	{
		Component = FCompA(float(100 + Row));
	});
	Producer.EndProducerTick(20);

	Consumer.BeginConsumerFrame(20);
	CHECK_EQUAL(Value(EntityIds[2]), 102.0f);
	CHECK_EQUAL(Value(EntityIds[3]), 103.0f);
	Consumer.EndConsumerFrame();

	// A selected write touches only its rows: the others stay clean for consumers
	Producer.BeginProducerTick();
	StateStream.ModifyComponentBatch<FCompA>(MovedIds, TArray<int32>{5}, [](const int32 Row, FCompA& Component)
	{
		Component.ComponentData += 1.0f;
	});
	Producer.EndProducerTick(30);

	Consumer.BeginConsumerFrame(30);
	CHECK(IsDirty(MovedIds[5]));
	CHECK_FALSE(IsDirty(MovedIds[4]));
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 1);
	CHECK_EQUAL(Value(MovedIds[5]), 106.0f);
	Consumer.EndConsumerFrame();

	// Releasing some rows removes their entities and empties their ids; releasing an empty id is a no-op
	Producer.BeginProducerTick();
	const FEntityId ReleasedId = MovedIds[0];
	StateStream.ReleaseEntityBatch(MovedIds, TArray<int32>{0, 1});
	StateStream.ReleaseEntityBatch(MovedIds, TArray<int32>{0});
	CHECK_FALSE(MovedIds[0].IsValid());
	CHECK_FALSE(MovedIds[1].IsValid());
	CHECK(MovedIds[2].IsValid());
	Producer.EndProducerTick(40);

	Consumer.BeginConsumerFrame(40);
	CHECK(GetConsumerProxy(StateStream).HasEntityTag(UE::StateStream::Private::EEntityTagType::Deleted, ReleasedId.GetEntityIndex()));
	int32 NumDeleted = 0;
	GetConsumerProxy(StateStream).QueryDeletedEntities([&NumDeleted](const FStateStreamBaseEntity&, const int32) { ++NumDeleted; });
	CHECK_EQUAL(NumDeleted, 2);
	Consumer.EndConsumerFrame();

	// The whole column goes at teardown
	Producer.BeginProducerTick();
	StateStream.ReleaseEntityBatch(MovedIds);
	Producer.EndProducerTick(50);

	Producer.BeginProducerTick();
	Producer.EndProducerTick(60);
	Consumer.BeginConsumerFrame(60);
	Consumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), 0);
	Producer.EndProducerTick(70);
}

namespace UE::StateStream
{
	/** A value naming its entity and the tick that wrote it. A blend keeps the target and records the start it came
	 *  from, so a consumer can check both against the write schedule. */
	struct FStressComponent
	{
		int32 Entity = INDEX_NONE;
		int32 WriteTick = 0;
		int32 StartTick = INDEX_NONE;
		int32 StartEntity = INDEX_NONE;
	};

	inline void StateStreamInterpolate(const FStateStreamInterpolateContext&, FStressComponent& Out, const FStressComponent& From, const FStressComponent& To)
	{
		Out = To;
		Out.StartTick = From.WriteTick;
		Out.StartEntity = From.Entity;
	}
}

namespace
{
	/** A third consumer type for the stress, so three consumers run at once */
	struct FStressThirdConsumerType
	{
	};

	/** The stress's write schedule: whole pages every tick, the others now and then, and a group whose component only
	 *  appears at FirstLateTick */
	struct FStressSchedule
	{
		static constexpr int32 NumEntities = 20000;
		static constexpr int32 NumEveryTickEntities = 4096;
		static constexpr int32 FirstLateEntity = 12000;
		static constexpr int32 NumLateEntities = 2048;
		static constexpr int32 FirstLateTick = 20;

		static bool IsLate(const int32 Entity)
		{
			return Entity >= FirstLateEntity && Entity < FirstLateEntity + NumLateEntities;
		}

		static bool IsWritten(const int32 Entity, const int32 Tick)
		{
			if (IsLate(Entity) && Tick < FirstLateTick)
			{
				return false;
			}
			if (Tick == 1 || Entity < NumEveryTickEntities || (IsLate(Entity) && Tick == FirstLateTick))
			{
				return true;
			}
			return ((uint32(Entity) * 2654435761u) ^ (uint32(Tick) * 40503u)) % 7u == 0;
		}

		/** The newest tick up to Tick that wrote the entity, 0 for none */
		static int32 LatestWrite(const int32 Entity, int32 Tick)
		{
			for (; Tick >= 1; --Tick)
			{
				if (IsWritten(Entity, Tick))
				{
					return Tick;
				}
			}
			return 0;
		}
	};
}

// Hidden ([.], about 25 s): run it by name or with the [Stress] tag
TEST_CASE("StateStream::ProducerConsumersStress", "[StateStream][Stress][.]")
{
	using namespace UE::StateStream;
	using FSchedule = FStressSchedule;
	constexpr int32 NumTicks = 1500;
	constexpr int32 MaxTicksAhead = 150;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	const uint32 ConsumerTypeIds[] = {GetConsumerTypeId<FTestConsumerType>(), GetConsumerTypeId<FTestSecondConsumerType>(),
		GetConsumerTypeId<FStressThirdConsumerType>()};
	FStateStreamConsumer FastConsumer(ManagerPtr, ConsumerTypeIds[0]);
	FStateStreamConsumer SlowConsumer(ManagerPtr, ConsumerTypeIds[1]);
	FStateStreamConsumer LandingConsumer(ManagerPtr, ConsumerTypeIds[2]);
	FastConsumer.AddStateStream(StateStreamPtr);
	SlowConsumer.AddStateStream(StateStreamPtr);
	LandingConsumer.AddStateStream(StateStreamPtr);

	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Handles;
	TArray<int32> EntityIndices;
	const auto Write = [&Handles](const int32 Entity, const int32 Tick)
	{
		Handles[Entity].SetComponentData(FStressComponent{Entity, Tick, INDEX_NONE, INDEX_NONE});
	};
	Producer.BeginProducerTick();
	for (int32 Entity = 0; Entity < FSchedule::NumEntities; ++Entity)
	{
		Handles.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		EntityIndices.Add(static_cast<int32>(Handles.Last().GetEntityIndex()));
		if (FSchedule::IsWritten(Entity, 1))
		{
			Write(Entity, 1);
		}
	}
	Producer.EndProducerTick(100);


	// A frame shows each value as of the tick it interpolates toward, blended from the tick before unless it lands on
	// the target's time or retains no older tick. Returns the values it found wrong.
	const auto CheckFrame = [&EntityIndices, &StateStream](const FStateStreamConsumer& Consumer, const StateStreamTime Time)
	{
		const Private::TEntityConsumerProxy<FStateStreamBaseEntity>& Proxy = GetConsumerProxy(StateStream, Consumer.GetConsumerTypeId());
		if (!Proxy.GetConsumerTick<EComponentTickType::Interpolated>())
		{
			// Nothing taken in yet
			return 0;
		}
		const int32 TargetTick = int32(Proxy.GetConsumerTick<EComponentTickType::Interpolated>()->TickIndex);
		const int32 OldestTick = int32(Proxy.GetConsumerTick<EComponentTickType::Oldest>()->TickIndex);
		const bool bBlends = Time != StateStreamTime(TargetTick) * 100 && OldestTick < TargetTick;
		int32 NumWrong = 0;
		for (int32 Entity = 0; Entity < FSchedule::NumEntities; ++Entity)
		{
			const int32 TargetWrite = FSchedule::LatestWrite(Entity, TargetTick);
			FStressComponent Value;
			const bool bHasValue = Consumer.ExtractComponentData<FStateStreamBaseEntity, FStressComponent>(EntityIndices[Entity], Value);
			if (TargetWrite == 0 || !bHasValue)
			{
				NumWrong += (TargetWrite == 0) != !bHasValue ? 1 : 0;
				continue;
			}
			int32 ExpectedStart = INDEX_NONE;
			if (bBlends)
			{
				// Written on the target tick: blends from the value before, unless the component did not exist then
				const int32 StartWrite = FSchedule::LatestWrite(Entity, TargetTick - 1);
				ExpectedStart = (StartWrite != TargetWrite && StartWrite != 0) ? StartWrite : INDEX_NONE;
			}
			const bool bIsRight = Value.Entity == Entity && Value.WriteTick == TargetWrite && Value.StartTick == ExpectedStart
				&& (ExpectedStart == INDEX_NONE || Value.StartEntity == Entity);
			NumWrong += bIsRight ? 0 : 1;
		}
		return NumWrong;
	};

	// Fast: every published tick, alternately half a tick before it. Slow: half a tick per frame, sleeping, while the
	// producer runs ahead. Landing: lands on the published ticks.
	std::atomic<int32> NumWrongValues[3] = {};
	std::atomic<int32> NumFrames[3] = {};
	const auto RunConsumer = [&](const int32 ConsumerSlot, FStateStreamConsumer& Consumer)
	{
		StateStreamTime LastTime = 0;
		FRandomStream Random(ConsumerSlot + 1);
		while (LastTime < StateStreamTime(NumTicks) * 100)
		{
			const StateStreamTime PublishedTime = Consumer.GetInterpolationTime();
			StateStreamTime Time = PublishedTime;
			if (ConsumerSlot == 0 && NumFrames[0].load() % 2 == 1)
			{
				Time = FMath::Max(PublishedTime - 50, LastTime);
			}
			else if (ConsumerSlot == 1)
			{
				Time = FMath::Min(LastTime + 50, PublishedTime);
				FPlatformProcess::SleepNoStats(Random.FRand() * 0.002f);
			}
			if (Time <= 0 || Time < LastTime)
			{
				FPlatformProcess::SleepNoStats(0.0f);
				continue;
			}
			Consumer.BeginConsumerFrame(Time);
			NumWrongValues[ConsumerSlot] += CheckFrame(Consumer, Time);
			Consumer.EndConsumerFrame();
			LastTime = Time;
			++NumFrames[ConsumerSlot];
		}
	};

	FThread FastThread(TEXT("StressFastConsumer"), [&]() { RunConsumer(0, FastConsumer); });
	FThread SlowThread(TEXT("StressSlowConsumer"), [&]() { RunConsumer(1, SlowConsumer); });
	FThread LandingThread(TEXT("StressLandingConsumer"), [&]() { RunConsumer(2, LandingConsumer); });

	for (int32 Tick = 2; Tick <= NumTicks; ++Tick)
	{
		// Kept a few ticks ahead of the slowest consumer, so the retained ticks stay bounded
		for (;;)
		{
			uint32 ConsumedTickIndex = MAX_uint32;
			for (const uint32 ConsumerTypeId : ConsumerTypeIds)
			{
				ConsumedTickIndex = FMath::Min(ConsumedTickIndex, GetConsumerProxy(StateStream, ConsumerTypeId).GetConsumedTickIndex());
			}
			if (Tick < int32(ConsumedTickIndex) + MaxTicksAhead)
			{
				break;
			}
			FPlatformProcess::SleepNoStats(0.0f);
		}

		Producer.BeginProducerTick();
		if (Tick % 10 == 0)
		{
			// Two threads write the same pages: the tick merges their values
			FThread Helper(TEXT("StressHelperWriter"), [&Write, Tick]()
			{
				FTaskTagScope WorkerScope(ETaskTag::EParallelGameThread);
				for (int32 Entity = FSchedule::NumEveryTickEntities + 1; Entity < FSchedule::NumEntities; Entity += 2)
				{
					if (FSchedule::IsWritten(Entity, Tick))
					{
						Write(Entity, Tick);
					}
				}
			});
			for (int32 Entity = 0; Entity < FSchedule::NumEntities; Entity += (Entity < FSchedule::NumEveryTickEntities ? 1 : 2))
			{
				if (FSchedule::IsWritten(Entity, Tick))
				{
					Write(Entity, Tick);
				}
			}
			Helper.Join();
		}
		else
		{
			for (int32 Entity = 0; Entity < FSchedule::NumEntities; ++Entity)
			{
				if (FSchedule::IsWritten(Entity, Tick))
				{
					Write(Entity, Tick);
				}
			}
		}
		Producer.EndProducerTick(StateStreamTime(Tick) * 100);
	}

	FastThread.Join();
	SlowThread.Join();
	LandingThread.Join();

	printf("  ProducerConsumersStress: frames fast %d / slow %d / landing %d, wrong %d / %d / %d, %u retained ticks\n",
		NumFrames[0].load(), NumFrames[1].load(), NumFrames[2].load(), NumWrongValues[0].load(), NumWrongValues[1].load(),
		NumWrongValues[2].load(), GetProducerProxy(StateStream).NumProducerTicks());
	CHECK(NumFrames[2].load() > 0);
	CHECK_EQUAL(NumWrongValues[0].load(), 0);
	CHECK_EQUAL(NumWrongValues[1].load(), 0);
	CHECK_EQUAL(NumWrongValues[2].load(), 0);

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Handle : Handles)
	{
		Handle.ReleaseEntityData();
	}
	Producer.EndProducerTick(StateStreamTime(NumTicks + 1) * 100);
}

namespace UE::StateStream
{
	/** A value holding a reference: the stream lets go of it once no tick, frame or base can show it anymore */
	struct FSharedRefComponent
	{
		TSharedPtr<int32> SharedValue;
	};

	inline void StateStreamInterpolate(const FStateStreamInterpolateContext&, FSharedRefComponent& Out, const FSharedRefComponent& From, const FSharedRefComponent& To)
	{
		Out = To;
	}
}

TEST_CASE("StateStream::ReleasedReferences", "[StateStream]")
{
	using namespace UE::StateStream;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Four quiet entities and one written every tick, in one page: the quiet ones end up in a block of their own
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> QuietEntities;
	TArray<TWeakPtr<int32>> QuietValues;
	TWeakPtr<int32> MovingValues[4];
	TStateStreamHandle<FStateStreamBaseEntity> MovingEntity;
	int32 TickIndex = 0;
	const auto RunStreamTicks = [&Producer, &Consumer, &MovingEntity, &MovingValues, &TickIndex](const int32 NumTicks)
	{
		for (int32 Tick = 0; Tick < NumTicks; ++Tick)
		{
			++TickIndex;
			Producer.BeginProducerTick();
			TSharedPtr<int32> MovingValue = MakeShared<int32>(TickIndex);
			MovingValues[TickIndex & 3] = MovingValue;
			MovingEntity.SetComponentData(FSharedRefComponent{MoveTemp(MovingValue)});
			Producer.EndProducerTick(double(TickIndex));
			Consumer.BeginConsumerFrame(double(TickIndex));
			Consumer.EndConsumerFrame();
		}
	};

	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < 4; ++Index)
	{
		QuietEntities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		TSharedPtr<int32> QuietValue = MakeShared<int32>(Index);
		QuietValues.Add(QuietValue);
		QuietEntities.Last().SetComponentData(FSharedRefComponent{MoveTemp(QuietValue)});
	}
	MovingEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	MovingEntity.SetComponentData(FSharedRefComponent{MakeShared<int32>(0)});
	Producer.EndProducerTick(0.0);
	RunStreamTicks(10);

	// The moving entity's values retire with their ticks
	const TWeakPtr<int32> OldMovingValue = MovingValues[(TickIndex - 2) & 3];
	RunStreamTicks(10);
	CHECK_FALSE(OldMovingValue.IsValid());

	// A deleted entity's value: let go of once its deleting tick retired, though the other entities of its page stay quiet
	Producer.BeginProducerTick();
	QuietEntities[1].ReleaseEntityData();
	Producer.EndProducerTick(double(++TickIndex));
	CHECK(QuietValues[1].IsValid());
	RunStreamTicks(10);
	CHECK_FALSE(QuietValues[1].IsValid());
	CHECK(QuietValues[0].IsValid());
	CHECK(QuietValues[2].IsValid());

	// An overwritten value: let go of once the ticks showing it retired, the block's other values copied out of it
	Producer.BeginProducerTick();
	QuietEntities[0].SetComponentData(FSharedRefComponent{MakeShared<int32>(100)});
	Producer.EndProducerTick(double(++TickIndex));
	RunStreamTicks(20);
	CHECK_FALSE(QuietValues[0].IsValid());
	CHECK(QuietValues[2].IsValid());

	// A frame between two ticks blends the moving entity toward its newest write: the blended value is the consumer's own, let
	// go of as the next frame ends the blend. The tick closes a few whole times later, to leave a time between the two.
	Producer.BeginProducerTick();
	TSharedPtr<int32> BlendedValue = MakeShared<int32>(1000);
	const TWeakPtr<int32> BlendedReference = BlendedValue;
	MovingEntity.SetComponentData(FSharedRefComponent{MoveTemp(BlendedValue)});
	TickIndex += 4;
	Producer.EndProducerTick(double(TickIndex));
	Consumer.BeginConsumerFrame(double(TickIndex - 2));
	const FSharedRefComponent& ShownComponent = GetConsumerProxy(StateStream).GetComponentData<FSharedRefComponent>(MovingEntity.GetEntityIndex());
	CHECK(ShownComponent.SharedValue == BlendedReference.Pin());
	CHECK(&ShownComponent != MovingEntity.ReadComponentData<FSharedRefComponent>());
	Consumer.EndConsumerFrame();
	RunStreamTicks(10);
	CHECK_FALSE(BlendedReference.IsValid());

	// Every entity gone
	Producer.BeginProducerTick();
	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : QuietEntities)
	{
		Entity.ReleaseEntityData();
	}
	MovingEntity.ReleaseEntityData();
	Producer.EndProducerTick(double(++TickIndex));
	for (int32 Tick = 0; Tick < 10; ++Tick)
	{
		Producer.BeginProducerTick();
		Producer.EndProducerTick(double(++TickIndex));
		Consumer.BeginConsumerFrame(double(TickIndex));
		Consumer.EndConsumerFrame();
	}
	for (const TWeakPtr<int32>& QuietValue : QuietValues)
	{
		CHECK_FALSE(QuietValue.IsValid());
	}
	for (const TWeakPtr<int32>& MovingValue : MovingValues)
	{
		CHECK_FALSE(MovingValue.IsValid());
	}
	Consumer.RemoveStateStream(StateStreamPtr);
}

// A write on an entity an earlier tick deleted is dropped as its tick closes. Its value goes then, even when the page's block is
// kept for the other entities written: the reference it holds is let go of with it.
TEST_CASE("StateStream::DroppedWriteReleasesReference", "[StateStream]")
{
	using namespace UE::StateStream;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// More entities of one page than a close moves to a dense block: the page keeps the block its writers filled
	constexpr int32 NumKeptEntities = Private::MaxDenseEntities + 4;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> KeptEntities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumKeptEntities; ++Index)
	{
		KeptEntities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		KeptEntities.Last().SetComponentData(FSharedRefComponent{MakeShared<int32>(Index)});
	}
	TStateStreamHandle<FStateStreamBaseEntity> DeletedEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	DeletedEntity.SetComponentData(FSharedRefComponent{MakeShared<int32>(-1)});
	Producer.EndProducerTick(10);
	Consumer.BeginConsumerFrame(10);
	Consumer.EndConsumerFrame();
	REQUIRE((DeletedEntity.GetEntityIndex() >> Private::ValuePageShift) == (KeptEntities[0].GetEntityIndex() >> Private::ValuePageShift));

	// Deleted by index, so the handle still names the entity
	Producer.BeginProducerTick();
	// No consumer applies the deletion's tick before the write below: the entity is still held
	GetProducerProxy(StateStream).RemoveEntityData(static_cast<uint32>(DeletedEntity.GetEntityIndex()));
	Producer.EndProducerTick(20);

	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumKeptEntities; ++Index)
	{
		KeptEntities[Index].SetComponentData(FSharedRefComponent{MakeShared<int32>(100 + Index)});
	}
	TSharedPtr<int32> DroppedValue = MakeShared<int32>(1000);
	const TWeakPtr<int32> DroppedReference = DroppedValue;
	DeletedEntity.SetComponentData(FSharedRefComponent{MoveTemp(DroppedValue)});
	CHECK(DroppedReference.IsValid());
	CHECK_ENSURE(Producer.EndProducerTick(30));
	CHECK_FALSE(DroppedReference.IsValid());

	// The deleted entity's final visit
	Consumer.BeginConsumerFrame(20);
	Consumer.EndConsumerFrame();

	// The other entities' writes of the tick show
	Consumer.BeginConsumerFrame(30);
	CHECK_EQUAL(*GetConsumerProxy(StateStream).GetComponentData<FSharedRefComponent>(KeptEntities[3].GetEntityIndex()).SharedValue, 103);
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FSharedRefComponent>(DeletedEntity.GetEntityIndex()));
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	DeletedEntity.ReleaseEntityData();
	for (TStateStreamHandle<FStateStreamBaseEntity>& KeptEntity : KeptEntities)
	{
		KeptEntity.ReleaseEntityData();
	}
	Producer.EndProducerTick(40);
	Consumer.BeginConsumerFrame(40);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

// A seal that wrote nothing publishes no tick when the stream's newest one is at its time already: the next open goes on with
// the tick. A quiet seal at a later time publishes, and so does one that created, tagged or deleted an entity, took a retired
// deletion's values out, or closes a join tick.
TEST_CASE("StateStream::QuietSealPublishesNothing", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	const auto FindNewestIndex = [&StateStream]()
	{
		return GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Newest>()->TickIndex;
	};
	const auto SealQuietTick = [&Producer](const StateStreamTime Time)
	{
		Producer.BeginProducerTick();
		Producer.EndProducerTick(Time);
	};

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(1.0f));
	Producer.EndProducerTick(100);
	const uint32 FirstIndex = FindNewestIndex();
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);

	// Two more seals of the frame, nothing written: no tick, and the stream is in a tick between them as after any open
	for (int32 SealIndex = 0; SealIndex < 2; ++SealIndex)
	{
		Producer.BeginProducerTick();
		CHECK(GetProducerProxy(StateStream).IsInTick());
		Producer.EndProducerTick(100);
		CHECK_FALSE(GetProducerProxy(StateStream).IsInTick());
		CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);
		CHECK_EQUAL(FindNewestIndex(), FirstIndex);
	}

	// A write in a later seal of the frame is published by the tick the quiet seals left: the indices have no gap
	Producer.BeginProducerTick();
	Entity.SetComponentData(FCompA(2.0f));
	Producer.EndProducerTick(100);
	CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 2u);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	// The next frame's time: a quiet seal publishes nothing there either, and the consumer's frame at that time shows the
	// stream as its newest tick left it
	SealQuietTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	SealQuietTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	Consumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	// An entity created, a tag, a deletion: each is published, at the same time
	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> OtherEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Producer.EndProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 2);
	const int32 OtherIndex = OtherEntity.GetEntityIndex();

	Producer.BeginProducerTick();
	OtherEntity.SetComponentData(FCompA(5.0f));
	Entity.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 3);

	Producer.BeginProducerTick();
	Entity.TriggerTagData<FTestTagA>();
	Producer.EndProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 4);

	Producer.BeginProducerTick();
	OtherEntity.ReleaseEntityData();
	Producer.EndProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 5);

	// A join tick a consumer proxy asked for is published, whatever it wrote
	GetProducerProxy(StateStream).RequestJoinTick();
	SealQuietTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 6);
	CHECK(GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Newest>()->TickUpdates.IsJoinTick());

	// The consumer took the deletion in: its tick retires as the next one opens, and that tick's close takes the deleted entity's
	// value out of its page, with nothing written
	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();
	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);
	CHECK(ComponentStore->FindNewestValue(OtherIndex) != nullptr);
	SealQuietTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 7);
	CHECK(ComponentStore->FindNewestValue(OtherIndex) == nullptr);
	CHECK_EQUAL(ComponentStore->FindNewestValue(Entity.GetEntityIndex())->ComponentData, 2.0f);

	// Quiet again
	SealQuietTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 7);

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(300);
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

// The values a tick replaced go as the next tick opens, once the consumer applied the tick, their blocks free again: also when
// that open goes on with the tick a quiet seal left, and nothing wrote the component since.
TEST_CASE("StateStream::QuietSealFreesReplacedValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// More entities of one page than a close moves to a dense block: each tick writing them keeps the block its writers filled
	constexpr int32 NumEntities = Private::MaxDenseEntities + 4;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Entities.Last().SetComponentData(FCompA(float(Index)));
	}
	Producer.EndProducerTick(100);
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	// Every value written again: nothing reads the first tick's block once the consumer moved on
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities[Index].SetComponentData(FCompA(float(100 + Index)));
	}
	Producer.EndProducerTick(200);

	// A quiet seal of the same frame, the consumer's frame inside it: it applies the second tick
	Producer.BeginProducerTick();
	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();
	Producer.EndProducerTick(200);
	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);
	const int32 NumFreeBlocks = ComponentStore->NumFreeBlocks();

	// The open after it lets go of what the second tick replaced: the first tick's block is free
	Producer.BeginProducerTick();
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks + 1);
	CHECK_EQUAL(Entities[3].ReadComponentData<FCompA>()->ComponentData, 103.0f);

	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(300);
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

// The values a tick replaced go at the first seal after the consumer applied the tick, also when nothing is written anymore: a
// stream that goes idle after a rewrite holds no second copy of what it rewrote. The seals before and after leave it alone.
TEST_CASE("StateStream::SealFreesReplacedValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);
	const auto FindOpenTick = [&StateStream]()
	{
		return GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Current>().GetReference();
	};

	// More entities of one page than a close moves to a dense block: each tick writing them keeps the block its writers filled
	constexpr int32 NumEntities = Private::MaxDenseEntities + 4;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Entities.Last().SetComponentData(FCompA(float(Index)));
	}
	Producer.SealProducerTick(100);
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	// Every value written again, and never after
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities[Index].SetComponentData(FCompA(float(100 + Index)));
	}
	Producer.SealProducerTick(200);
	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);
	const int32 NumFreeBlocks = ComponentStore->NumFreeBlocks();
	const int32 ShownIndex = Entities[3].GetEntityIndex();

	// The frame's other seals, before the consumer's frame: it still shows the first tick's values, which stay
	const auto* const OpenTick = FindOpenTick();
	Producer.SealProducerTick(200);
	Producer.SealProducerTick(200);
	CHECK(FindOpenTick() == OpenTick);
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(ShownIndex).ComponentData, 3.0f);

	// The consumer applies the second tick: the next seal, which writes nothing, lets go of the first tick's block
	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks);
	Producer.SealProducerTick(200);
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks + 1);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(ShownIndex).ComponentData, 103.0f);

	// Nothing is left to let go of: the seals after it leave the stream alone again
	const auto* const IdleTick = FindOpenTick();
	Producer.SealProducerTick(200);
	CHECK(FindOpenTick() == IdleTick);
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks + 1);

	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(300);
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

// A value a tick replaced stays while a consumer still shows it: it goes once the slowest consumer applied the tick
TEST_CASE("StateStream::SlowConsumerKeepsReplacedValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer FastConsumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	FastConsumer.AddStateStream(StateStreamPtr);
	FStateStreamConsumer SlowConsumer(ManagerPtr, GetConsumerTypeId<FLeavingConsumerType>());
	SlowConsumer.AddStateStream(StateStreamPtr);

	constexpr int32 NumEntities = Private::MaxDenseEntities + 4;
	TArray<TStateStreamHandle<FStateStreamBaseEntity>> Entities;
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities.Add(GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity()));
		Entities.Last().SetComponentData(FCompA(float(Index)));
	}
	Producer.EndProducerTick(100);
	FastConsumer.BeginConsumerFrame(100);
	FastConsumer.EndConsumerFrame();
	SlowConsumer.BeginConsumerFrame(100);
	SlowConsumer.EndConsumerFrame();

	// Every value written again
	Producer.BeginProducerTick();
	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		Entities[Index].SetComponentData(FCompA(float(100 + Index)));
	}
	Producer.EndProducerTick(200);
	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);
	const int32 NumFreeBlocks = ComponentStore->NumFreeBlocks();
	const int32 ShownIndex = Entities[3].GetEntityIndex();
	Private::TEntityConsumerProxy<FStateStreamBaseEntity>& SlowProxy = GetConsumerProxy(StateStream, GetConsumerTypeId<FLeavingConsumerType>());

	// The fast consumer applies the tick. The slow one still shows the first tick's values: the next open leaves them.
	FastConsumer.BeginConsumerFrame(200);
	FastConsumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks);
	CHECK_EQUAL(SlowProxy.GetComponentData<FCompA>(ShownIndex).ComponentData, 3.0f);
	Producer.EndProducerTick(200);

	// The slow one applies it too: the open after lets go of them
	SlowConsumer.BeginConsumerFrame(200);
	SlowConsumer.EndConsumerFrame();
	Producer.BeginProducerTick();
	CHECK_EQUAL(ComponentStore->NumFreeBlocks(), NumFreeBlocks + 1);
	CHECK_EQUAL(SlowProxy.GetComponentData<FCompA>(ShownIndex).ComponentData, 103.0f);

	for (TStateStreamHandle<FStateStreamBaseEntity>& Entity : Entities)
	{
		Entity.ReleaseEntityData();
	}
	Producer.EndProducerTick(300);
	SlowConsumer.RemoveStateStream(StateStreamPtr);
	FastConsumer.RemoveStateStream(StateStreamPtr);
}

// SealProducerTick leaves a stream it has nothing to do on untouched: its tick stays open across the seal, the same one, and
// what is written after is published by the next seal. A seal at a later time, a join tick asked for and values to let go of
// each make it work on the stream; the ticks a consumer let go of wait for such a seal to retire.
TEST_CASE("StateStream::SealSkipsQuietStream", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	const auto FindNewestIndex = [&StateStream]()
	{
		return GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Newest>()->TickIndex;
	};
	const auto FindOpenTick = [&StateStream]()
	{
		return GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Current>().GetReference();
	};

	Producer.BeginProducerTick();
	TStateStreamHandle<FStateStreamBaseEntity> Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	Entity.SetComponentData(FCompA(1.0f));
	Producer.SealProducerTick(100);
	const uint32 FirstIndex = FindNewestIndex();
	const auto* const OpenTick = FindOpenTick();
	REQUIRE(OpenTick != nullptr);

	// Two more seals of the frame, nothing written: no tick, and the open one is left as it is
	for (int32 SealIndex = 0; SealIndex < 2; ++SealIndex)
	{
		Producer.SealProducerTick(100);
		CHECK(Producer.IsInTick());
		CHECK(FindOpenTick() == OpenTick);
		CHECK_EQUAL(GetProducerProxy(StateStream).NumProducerTicks(), 1u);
		CHECK_EQUAL(FindNewestIndex(), FirstIndex);
	}

	// A write after them is published by the next seal, in that tick: the indices have no gap
	Entity.SetComponentData(FCompA(2.0f));
	Producer.SealProducerTick(100);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	CHECK(FindOpenTick() != OpenTick);
	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	// The next frame's time: nothing written, no tick
	Producer.SealProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	Producer.SealProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 1);
	Consumer.BeginConsumerFrame(200);
	CHECK_EQUAL(GetConsumerProxy(StateStream).GetComponentData<FCompA>(Entity.GetEntityIndex()).ComponentData, 2.0f);
	Consumer.EndConsumerFrame();

	// A join tick a consumer proxy asked for is published, whatever it wrote
	GetProducerProxy(StateStream).RequestJoinTick();
	Producer.SealProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 2);

	// An entity created, then deleted, each published
	TStateStreamHandle<FStateStreamBaseEntity> OtherEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
	OtherEntity.SetComponentData(FCompA(5.0f));
	const int32 OtherIndex = OtherEntity.GetEntityIndex();
	Producer.SealProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 3);
	OtherEntity.ReleaseEntityData();
	Producer.SealProducerTick(200);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 4);
	const Private::TProducerComponentState<FStateStreamBaseEntity, FCompA>* ComponentStore = GetProducerProxy(StateStream).GetComponentArray<FCompA>();
	REQUIRE(ComponentStore != nullptr);

	// The consumer moves past the deletion's tick at the next time. The tick retires when a seal next works on the stream,
	// the first one of the time after at the latest, and the close after that takes the entity's value out of its page.
	Producer.SealProducerTick(300);
	CHECK_EQUAL(FindNewestIndex(), FirstIndex + 4);
	CHECK(ComponentStore->FindNewestValue(OtherIndex) != nullptr);
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();
	Producer.SealProducerTick(400);
	Producer.SealProducerTick(400);
	CHECK(ComponentStore->FindNewestValue(OtherIndex) == nullptr);
	CHECK_EQUAL(ComponentStore->FindNewestValue(Entity.GetEntityIndex())->ComponentData, 2.0f);

	Entity.ReleaseEntityData();
	Producer.EndProducerTick(500);
	Consumer.BeginConsumerFrame(500);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

// A consumer frame that takes in nothing, right after another one, is skipped: its window still moves to the frame's tick, so the
// producer retires the ticks behind it, and the first frame with something to take in shows it as any frame would.
TEST_CASE("StateStream::ConsumerSkipsQuietFrames", "[StateStream]")
{
	using namespace UE::StateStream;
	using FCompA = TStateStreamBaseComponent<float, 3>;

	TEntityStateStream<FStateStreamBaseEntity>* StateStreamPtr = new TEntityStateStream<FStateStreamBaseEntity>();
	TEntityStateStream<FStateStreamBaseEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	const auto FindValue = [&StateStream](const int32 EntityIndex) { return GetConsumerProxy(StateStream).GetComponentData<FCompA>(EntityIndex).ComponentData; };
	const auto HasTag = [&StateStream](const Private::EEntityTagType TagType, const int32 EntityIndex)
	{
		return GetConsumerProxy(StateStream).HasEntityTag(TagType, EntityIndex);
	};

	// A producer tick at the next time, and the consumer's frame on it, left open for the checks
	StateStreamTime Time = 0;
	const auto BeginFrame = [&](const TFunctionRef<void()>& Writes)
	{
		Time += 100;
		Producer.BeginProducerTick();
		Writes();
		Producer.EndProducerTick(Time);
		Consumer.BeginConsumerFrame(Time);
	};

	// Frames with nothing written: the first runs in full, those after it are skipped, and each lets the producer retire its ticks
	const auto RunQuietFrames = [&]()
	{
		for (int32 FrameIndex = 0; FrameIndex < 6; ++FrameIndex)
		{
			BeginFrame([] {});
			CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 0);
			Consumer.EndConsumerFrame();
			CHECK_EQUAL(GetConsumerProxy(StateStream).GetConsumedTickIndex(),
				GetProducerProxy(StateStream).template GetProducerTick<EComponentTickType::Newest>()->TickIndex);
		}
		CHECK(GetProducerProxy(StateStream).NumProducerTicks() <= 2u);
	};

	TStateStreamHandle<FStateStreamBaseEntity> Entity;
	BeginFrame([&]
	{
		Entity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
		Entity.SetComponentData(FCompA(1.0f));
	});
	const int32 EntityIndex = Entity.GetEntityIndex();
	CHECK(HasTag(Private::EEntityTagType::Created, EntityIndex));
	CHECK_EQUAL(FindValue(EntityIndex), 1.0f);
	Consumer.EndConsumerFrame();
	RunQuietFrames();
	CHECK_EQUAL(FindValue(EntityIndex), 1.0f);

	// A write after them shows, dirty in its frame and no more in the next
	BeginFrame([&] { Entity.SetComponentData(FCompA(2.0f)); });
	CHECK_EQUAL(FindValue(EntityIndex), 2.0f);
	CHECK(GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndex));
	CHECK_EQUAL(GetConsumerProxy(StateStream).NumDirtyComponents<FCompA>(), 1);
	Consumer.EndConsumerFrame();
	BeginFrame([] {});
	CHECK_FALSE(GetConsumerProxy(StateStream).HasDirtyComponent<FCompA>(EntityIndex));
	CHECK_EQUAL(FindValue(EntityIndex), 2.0f);
	Consumer.EndConsumerFrame();
	RunQuietFrames();

	// An entity created after them is seen created once, with its value
	TStateStreamHandle<FStateStreamBaseEntity> OtherEntity;
	BeginFrame([&]
	{
		OtherEntity = GetProducerProxy(StateStream).AddEntityData(FStateStreamBaseEntity());
		OtherEntity.SetComponentData(FCompA(5.0f));
	});
	const int32 OtherIndex = OtherEntity.GetEntityIndex();
	CHECK(HasTag(Private::EEntityTagType::Created, OtherIndex));
	CHECK_EQUAL(FindValue(OtherIndex), 5.0f);
	Consumer.EndConsumerFrame();
	RunQuietFrames();
	BeginFrame([] {});
	CHECK_FALSE(HasTag(Private::EEntityTagType::Created, OtherIndex));
	CHECK_EQUAL(FindValue(OtherIndex), 5.0f);
	Consumer.EndConsumerFrame();

	// Its deletion is seen once, and it shows no component after
	BeginFrame([&] { OtherEntity.ReleaseEntityData(); });
	CHECK(HasTag(Private::EEntityTagType::Deleted, OtherIndex));
	Consumer.EndConsumerFrame();
	RunQuietFrames();
	BeginFrame([] {});
	CHECK_FALSE(HasTag(Private::EEntityTagType::Deleted, OtherIndex));
	CHECK_FALSE(GetConsumerProxy(StateStream).HasValidComponent<FCompA>(OtherIndex));
	CHECK_EQUAL(FindValue(EntityIndex), 2.0f);
	Consumer.EndConsumerFrame();
	RunQuietFrames();

	// A frame part-way to a written tick blends, right after skipped frames, then lands
	Time += 100;
	Producer.BeginProducerTick();
	Entity.SetComponentData(FCompA(4.0f));
	Producer.EndProducerTick(Time);
	Consumer.BeginConsumerFrame(Time - 50);
	CHECK(FMath::IsNearlyEqual(FindValue(EntityIndex), 3.0f));
	Consumer.EndConsumerFrame();
	Consumer.BeginConsumerFrame(Time);
	CHECK_EQUAL(FindValue(EntityIndex), 4.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(Time + 100);
	Consumer.BeginConsumerFrame(Time + 100);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}
