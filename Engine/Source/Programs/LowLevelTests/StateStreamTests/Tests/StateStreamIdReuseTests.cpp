// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestCommon/Initialization.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include "Containers/PartitionedSparseArray.h"
#include "EntityStateStream.h"
#include "StateStreamConsumer.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "StateStreamProxyAccess.h"
#include "StateStreamTestLane.h"

// Entity ids are reused lowest first, within a chunk and across a partition's chunks: entities released and created again in
// their creation order (lights hidden then shown) get their ids back, whatever order they were released in. The renderer
// adds the lights a frame creates in id order, so this keeps their light ids, and the scene's choices that follow the order
// lights were added in, the same from one run to the next.
namespace UE::StateStream
{
	struct FIdReuseTestEntity
	{
		static inline constexpr const TCHAR* DebugName = TEXT("IdReuseTestEntity");

		uint32 Marker = 0;
	};
}

namespace UE::StateStream::IdReuseTests
{
	using FIdStore = Private::TPartitionedSparseArray<int32>;
	constexpr uint32 ChunkSize = FIdStore::ChunkSize;

	/** Fill a partition with NumIds ids in a fresh store, checking they come in order */
	void FillPartition(FIdStore& Store, const uint32 NumIds, const int32 PartitionId)
	{
		for (uint32 Index = 0; Index < NumIds; ++Index)
		{
			CHECK_EQUAL(Store.Add(static_cast<int32>(Index), PartitionId), Index);
		}
	}
}

TEST_CASE("TPartitionedSparseArray::LowestFreeIdInChunk", "[StateStream]")
{
	using namespace UE::StateStream::IdReuseTests;

	// Ids freed one by one, the higher first: they come back lowest first
	FIdStore Store;
	FillPartition(Store, 16, 1);
	Store.RemoveAt(7);
	Store.RemoveAt(3);
	Store.RemoveAt(12);
	CHECK_EQUAL(Store.Add(0, 1), 3u);
	CHECK_EQUAL(Store.Add(0, 1), 7u);
	CHECK_EQUAL(Store.Add(0, 1), 12u);

	// Freed slots before the fresh ones
	CHECK_EQUAL(Store.Add(0, 1), 16u);

	// A batch freed in any order, taken again by a batch: in id order
	const uint32 BatchIds[] = {9, 2, 5};
	Store.RemoveAtBatch(UE_ARRAY_COUNT(BatchIds), [&BatchIds](const int32 BatchIndex) { return BatchIds[BatchIndex]; });
	TArray<uint32> Reused;
	Store.AddUninitializedBatch(3, 1, Reused);
	CHECK_EQUAL(Reused.Num(), 3);
	CHECK_EQUAL(Reused[0], 2u);
	CHECK_EQUAL(Reused[1], 5u);
	CHECK_EQUAL(Reused[2], 9u);
	CHECK_EQUAL(Store.GetUsedCount(), 17u);
}

TEST_CASE("TPartitionedSparseArray::LowestFreeIdAcrossChunks", "[StateStream]")
{
	using namespace UE::StateStream::IdReuseTests;

	// Two full chunks of one partition: an id freed in the first, then one in the second, are taken again first-chunk first
	{
		FIdStore Store;
		FillPartition(Store, 2 * ChunkSize, 1);
		const uint32 FirstId = 10;
		const uint32 SecondId = ChunkSize + 20;
		Store.RemoveAt(FirstId);
		Store.RemoveAt(SecondId);
		CHECK_EQUAL(Store.Add(0, 1), FirstId);
		CHECK_EQUAL(Store.Add(0, 1), SecondId);
	}

	// Freed the other way round: the same
	{
		FIdStore Store;
		FillPartition(Store, 2 * ChunkSize, 1);
		const uint32 FirstId = 10;
		const uint32 SecondId = ChunkSize + 20;
		Store.RemoveAt(SecondId);
		Store.RemoveAt(FirstId);
		CHECK_EQUAL(Store.Add(0, 1), FirstId);
		CHECK_EQUAL(Store.Add(0, 1), SecondId);
	}

	// Three chunks freed in reverse, taken again by a batch: in id order, the last chunk's fresh space after them
	{
		FIdStore Store;
		FillPartition(Store, 3 * ChunkSize - 8, 1);
		const uint32 FreedIds[] = {2 * ChunkSize + 5, ChunkSize + 20, ChunkSize + 3, 10};
		for (const uint32 FreedId : FreedIds)
		{
			Store.RemoveAt(FreedId);
		}
		TArray<uint32> Reused;
		Store.AddUninitializedBatch(UE_ARRAY_COUNT(FreedIds) + 1, 1, Reused);
		CHECK_EQUAL(Reused.Num(), static_cast<int32>(UE_ARRAY_COUNT(FreedIds)) + 1);
		CHECK_EQUAL(Reused[0], 10u);
		CHECK_EQUAL(Reused[1], ChunkSize + 3);
		CHECK_EQUAL(Reused[2], ChunkSize + 20);
		CHECK_EQUAL(Reused[3], 2 * ChunkSize + 5);
		CHECK_EQUAL(Reused[4], 3 * ChunkSize - 8);
	}
}

TEST_CASE("TPartitionedSparseArray::LowestFreeIdOfPartition", "[StateStream]")
{
	using namespace UE::StateStream::IdReuseTests;

	// Partition 2's chunk sits between partition 1's two: a free slot in it is never handed to partition 1
	FIdStore Store;
	const uint32 FirstOfPartition1 = Store.Add(0, 1);
	const uint32 FirstOfPartition2 = Store.Add(0, 2);
	CHECK_EQUAL(FirstOfPartition1, 0u);
	CHECK_EQUAL(FirstOfPartition2, ChunkSize);
	for (uint32 Index = 1; Index < ChunkSize + 4; ++Index)
	{
		Store.Add(0, 1);
	}
	Store.Add(0, 2);
	Store.RemoveAt(FirstOfPartition2);
	Store.RemoveAt(2 * ChunkSize + 1);
	Store.RemoveAt(5);
	CHECK_EQUAL(Store.Add(0, 1), 5u);
	CHECK_EQUAL(Store.Add(0, 1), 2 * ChunkSize + 1);
	CHECK_EQUAL(Store.GetPartition(Store.Add(0, 1)), 1);
	CHECK_EQUAL(Store.Add(0, 2), FirstOfPartition2);
}

TEST_CASE("StateStream::RecreatedEntitiesKeepTheirIds", "[StateStream]")
{
	using namespace UE::StateStream;
	using namespace UE::StateStream::IdReuseTests;

	TEntityStateStream<FIdReuseTestEntity>* StateStreamPtr = new TEntityStateStream<FIdReuseTestEntity>();
	TEntityStateStream<FIdReuseTestEntity>& StateStream = *StateStreamPtr;
	TSharedPtr<FStateStreamManager> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Entities of one source over three chunks, as the lights of a level
	constexpr int32 NumEntities = static_cast<int32>(3 * ChunkSize);
	constexpr int32 SourceTypeId = 1;
	TArray<TStateStreamHandle<FIdReuseTestEntity>> Handles;
	Handles.SetNum(NumEntities);
	float Time = 10.0f;
	const auto EndTick = [&Producer, &Consumer, &Time]()
	{
		Producer.EndProducerTick(Time);
		Consumer.BeginConsumerFrame(Time);
		Consumer.EndConsumerFrame();
		Time += 10.0f;
	};

	Producer.BeginProducerTick();
	for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
	{
		Producer.CreateEntityData(Handles[EntitySlot], FIdReuseTestEntity{ .Marker = uint32(EntitySlot) }, SourceTypeId, EEntityMobility::Static);
	}
	EndTick();

	// Hidden in an order of their own, across the chunks
	const int32 HiddenSlots[] = {2 * static_cast<int32>(ChunkSize) + 5, 10, static_cast<int32>(ChunkSize) + 20};
	TArray<uint32> HiddenIds;
	Producer.BeginProducerTick();
	for (const int32 EntitySlot : HiddenSlots)
	{
		HiddenIds.Add(Handles[EntitySlot].GetEntityIndex());
		Handles[EntitySlot].ReleaseEntityData();
	}
	EndTick();

	// The producer frees the ids once the consumer retired the deletion
	const int32 NumLiveEntities = NumEntities - static_cast<int32>(UE_ARRAY_COUNT(HiddenSlots));
	Producer.BeginProducerTick();
	for (int32 Tick = 0; Tick < 8 && GetProducerProxy(StateStream).NumStoredEntities() != NumLiveEntities; ++Tick)
	{
		EndTick();
		Producer.BeginProducerTick();
	}
	CHECK_EQUAL(GetProducerProxy(StateStream).NumStoredEntities(), NumLiveEntities);

	// Shown again in their creation order: each gets its id back
	TArray<int32> ShownSlots(HiddenSlots, UE_ARRAY_COUNT(HiddenSlots));
	ShownSlots.Sort();
	for (const int32 EntitySlot : ShownSlots)
	{
		Producer.CreateEntityData(Handles[EntitySlot], FIdReuseTestEntity{ .Marker = uint32(EntitySlot) }, SourceTypeId, EEntityMobility::Static);
	}
	for (int32 HiddenIndex = 0; HiddenIndex < UE_ARRAY_COUNT(HiddenSlots); ++HiddenIndex)
	{
		CHECK_EQUAL(Handles[HiddenSlots[HiddenIndex]].GetEntityIndex(), HiddenIds[HiddenIndex]);
	}
	EndTick();

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FIdReuseTestEntity>& Handle : Handles)
	{
		Handle.ReleaseEntityData();
	}
	EndTick();
}
