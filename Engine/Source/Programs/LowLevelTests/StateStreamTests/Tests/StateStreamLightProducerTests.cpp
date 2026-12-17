// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "TestCommon/Initialization.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include "EntityStateStream.h"
#include "HAL/Thread.h"
#include "Math/RandomStream.h"
#include "StateStreamConsumer.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "StateStreamProxyAccess.h"
#include "StateStreamTestLane.h"

// The stream behaviours the renderer's light consumer (FLightSceneExtension) relies on:
// entities created and released from the engine's parallel game-thread work, and entities created and deleted
// within one consumer window still readable, so the consumer can free the proxy they carried.
namespace UE::StateStream
{
	struct FLightProducerTestEntity
	{
		static inline constexpr const TCHAR* DebugName = TEXT("LightProducerTestEntity");

		uint32 Marker = 0;
	};

	struct FLightProducerTestComponent
	{
		FLightProducerTestComponent() = default;
		explicit FLightProducerTestComponent(const float InValue) : Value(InValue)
		{
		}

		float Value = 0.0f;
	};

	FORCEINLINE void StateStreamInterpolate(const FStateStreamInterpolateContext& Context, FLightProducerTestComponent& Out,
		const FLightProducerTestComponent& From, const FLightProducerTestComponent& To)
	{
		StateStreamInterpolate(Context, Out.Value, From.Value, To.Value);
	}

	/** Written once, in the tick creating its entity, and never blended, as a primitive's proxy component: trivially destructible */
	struct FLightProducerTestProxy
	{
		const void* Proxy = nullptr;
	};

	/** The same with a value holding memory: a page releasing its values destroys it, through another producer path */
	struct FLightProducerTestPayload
	{
		TArray<int32> Values;
	};

	/** Binds nothing, like the renderer's walks of an entity type with no scene data: every walk is ungated. */
	class FLightProducerTestConsumer
	:	public FStateStreamConsumer
	,	public TEntityConsumerQueries<FLightProducerTestConsumer>
	{
	public:
		using FStateStreamConsumer::FStateStreamConsumer;
	};

	/** Records the side of the binding each walk asks its gate for, as a consumer binding entities to scene data reads it. */
	class FGateStateTestConsumer
	:	public FStateStreamConsumer
	,	public TEntityConsumerQueries<FGateStateTestConsumer>
	{
	public:
		using FStateStreamConsumer::FStateStreamConsumer;

		/** The gate TEntityConsumerQueries asks per entity: records DataState and admits every entity. */
		template<typename EntityType>
		bool IsQueryValid(const TEntityConsumerContext<EntityType>&, const EFilterDataState DataState) const
		{
			AskedStates.AddUnique(DataState);
			return true;
		}

		/** The states the walks asked since the last reset. */
		mutable TArray<EFilterDataState> AskedStates;
	};
}

TEST_CASE("StateStream::ParallelEntityCreateAndRelease", "[StateStream]")
{
	using namespace UE::StateStream;
	using FContext = TEntityConsumerContext<FLightProducerTestEntity>;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// End-of-frame render state creation runs on workers tagged EParallelGameThread, each creating entities through the world's producer.
	constexpr int32 NumWorkers = 4;
	constexpr int32 NumEntitiesPerWorker = 4096;
	constexpr int32 NumEntities = NumWorkers * NumEntitiesPerWorker;

	TArray<TStateStreamHandle<FLightProducerTestEntity>> Handles;
	Handles.SetNum(NumEntities);
	auto RunWorkers = [&Handles](const TFunction<void(int32 EntitySlot)>& Work)
	{
		TArray<TUniquePtr<FThread>> Workers;
		for (int32 WorkerIndex = 0; WorkerIndex < NumWorkers; ++WorkerIndex)
		{
			Workers.Add(MakeUnique<FThread>(TEXT("StateStreamParallelProducer"), [&Work, WorkerIndex]()
			{
				FTaskTagScope WorkerScope(ETaskTag::EParallelGameThread);
				for (int32 EntitySlot = WorkerIndex; EntitySlot < NumEntities; EntitySlot += NumWorkers)
				{
					Work(EntitySlot);
				}
			}));
		}
		for (TUniquePtr<FThread>& Worker : Workers)
		{
			Worker->Join();
		}
	};

	Producer.BeginProducerTick();
	RunWorkers([&Producer, &Handles](const int32 EntitySlot)
	{
		// Two id partitions, as different producer sources (light components, FastGeo) create entities in one stream.
		Producer.CreateEntityData(Handles[EntitySlot], FLightProducerTestEntity{ .Marker = uint32(EntitySlot) }, EntitySlot % 2, EEntityMobility::Static);
		Handles[EntitySlot].SetComponentData(FLightProducerTestComponent(float(EntitySlot)));
	});
	Producer.EndProducerTick(100);

	// Catch2 assertions are not thread-safe, so everything is checked back on this thread.
	TSet<int32> EntityIndices;
	int32 NumInvalidHandles = 0;
	for (const TStateStreamHandle<FLightProducerTestEntity>& Handle : Handles)
	{
		NumInvalidHandles += Handle.IsHandleValid() ? 0 : 1;
		EntityIndices.Add(Handle.GetEntityIndex());
	}
	CHECK_EQUAL(NumInvalidHandles, 0);
	CHECK_EQUAL(EntityIndices.Num(), NumEntities);

	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(Consumer.NumValidEntities<FLightProducerTestEntity>(), NumEntities);
	int32 NumCreated = 0;
	Consumer.ForeachCreatedEntities([&NumCreated](const FLightProducerTestEntity&, const FContext&)
	{
		++NumCreated;
	});
	CHECK_EQUAL(NumCreated, NumEntities);
	int32 NumWrongValues = 0;
	for (int32 EntitySlot = 0; EntitySlot < NumEntities; ++EntitySlot)
	{
		FLightProducerTestComponent Component;
		if (!Consumer.ExtractComponentData<FLightProducerTestEntity, FLightProducerTestComponent>(Handles[EntitySlot].GetEntityIndex(), Component)
			|| Component.Value != float(EntitySlot))
		{
			++NumWrongValues;
		}
	}
	CHECK_EQUAL(NumWrongValues, 0);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	RunWorkers([&Handles](const int32 EntitySlot)
	{
		Handles[EntitySlot].ReleaseEntityData();
	});
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	int32 NumDeleted = 0;
	Consumer.ForeachDeletedEntities([&NumDeleted](const FLightProducerTestEntity&, const FContext&)
	{
		++NumDeleted;
	});
	CHECK_EQUAL(NumDeleted, NumEntities);
	Consumer.EndConsumerFrame();

	// The consumer lets the deleted entities go once it retires the tick that deleted them, and the producer frees them after.
	Producer.BeginProducerTick();
	Producer.EndProducerTick(300);
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();
	CHECK_EQUAL(Consumer.NumValidEntities<FLightProducerTestEntity>(), 0);
	Producer.BeginProducerTick();
	CHECK_EQUAL(GetProducerProxy(*StateStreamPtr).NumStoredEntities(), 0);
	Producer.EndProducerTick(400);

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::CreatedAndDeletedInOneWindowReadable", "[StateStream]")
{
	using namespace UE::StateStream;
	using FContext = TEntityConsumerContext<FLightProducerTestEntity>;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// A: created and released within one tick (a render state recreated within one frame).
	// B: created in one tick and released in the next, both before the consumer's next frame (the renderer skipped a frame).
	TStateStreamHandle<FLightProducerTestEntity> EntityA;
	TStateStreamHandle<FLightProducerTestEntity> EntityB;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(EntityA, FLightProducerTestEntity{ .Marker = 1 }, 0, EEntityMobility::Static);
	Producer.CreateEntityData(EntityB, FLightProducerTestEntity{ .Marker = 2 }, 0, EEntityMobility::Static);
	EntityA.SetComponentData(FLightProducerTestComponent(7.0f));
	EntityB.SetComponentData(FLightProducerTestComponent(9.0f));
	const int32 IndexA = EntityA.GetEntityIndex();
	const int32 IndexB = EntityB.GetEntityIndex();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(100);

	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);

	// What FLightSceneExtension::AllocateStreamLights does: a created entity already deleted is skipped, its proxy freed.
	TSet<int32> CreatedAndDeleted;
	Consumer.ForeachCreatedEntities([&CreatedAndDeleted](const FLightProducerTestEntity&, const FContext& Context)
	{
		if (Context.bIsDeleted)
		{
			CreatedAndDeleted.Add(Context.EntityIndex);
		}
	});
	CHECK(CreatedAndDeleted.Contains(IndexA));
	CHECK(CreatedAndDeleted.Contains(IndexB));

	FLightProducerTestComponent ComponentA;
	CHECK((Consumer.ExtractComponentData<FLightProducerTestEntity, FLightProducerTestComponent>(IndexA, ComponentA)));
	CHECK_EQUAL(ComponentA.Value, 7.0f);
	FLightProducerTestComponent ComponentB;
	CHECK((Consumer.ExtractComponentData<FLightProducerTestEntity, FLightProducerTestComponent>(IndexB, ComponentB)));
	CHECK_EQUAL(ComponentB.Value, 9.0f);

	// An ungated deleted walk reports them too.
	TSet<int32> Deleted;
	Consumer.ForeachDeletedEntities([&Deleted](const FLightProducerTestEntity&, const FContext& Context)
	{
		Deleted.Add(Context.EntityIndex);
	});
	CHECK(Deleted.Contains(IndexA));
	CHECK(Deleted.Contains(IndexB));

	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::CommandListsLastOneFrame", "[StateStream]")
{
	using namespace UE::StateStream;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto GatherCreated = [&Consumer]()
	{
		TArray<int32> Visited;
		Consumer.ForeachCreatedCommands<FLightProducerTestEntity>([&Visited](const int32 EntityIndex) { Visited.Add(EntityIndex); });
		return Visited;
	};
	auto GatherDeleted = [&Consumer]()
	{
		TArray<int32> Visited;
		Consumer.ForeachDeletedCommands<FLightProducerTestEntity>([&Visited](const int32 EntityIndex) { Visited.Add(EntityIndex); });
		return Visited;
	};

	// What the scene's add does: the entity is written and its create command sent before the tick is sealed. The frame consuming the
	// creation checks the command against it, and its readers visit the command.
	TStateStreamHandle<FLightProducerTestEntity> Entity;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(Entity, FLightProducerTestEntity{ .Marker = 1 }, 0, EEntityMobility::Static);
	const int32 EntityIndex = Entity.GetEntityIndex();
	Consumer.EnqueueCreateCommand<FLightProducerTestEntity>(EntityIndex);
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK(GatherCreated() == TArray<int32>{ EntityIndex });
	CHECK(GatherDeleted().IsEmpty());
	Consumer.EndConsumerFrame();

	// What the scene's remove does from the render thread: its command runs ahead of the tick holding the release. The next frame's readers
	// visit the command while the entity is still live, and no check expects its deletion yet.
	Consumer.EnqueueDeleteCommand<FLightProducerTestEntity>(EntityIndex);
	Producer.BeginProducerTick();
	Producer.EndProducerTick(200);

	Consumer.BeginConsumerFrame(200);
	CHECK(GatherCreated().IsEmpty());
	CHECK(GatherDeleted() == TArray<int32>{ EntityIndex });
	CHECK_EQUAL(Consumer.NumValidEntities<FLightProducerTestEntity>(), 1);
	Consumer.EndConsumerFrame();

	// The frame's end emptied both lists: the release reaches the frame after without a command.
	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(300);

	Consumer.BeginConsumerFrame(300);
	CHECK(GatherCreated().IsEmpty());
	CHECK(GatherDeleted().IsEmpty());
	CHECK(Consumer.HasDeletedEntity<FLightProducerTestEntity>(EntityIndex));
	Consumer.EndConsumerFrame();

	// A frame that consumes no tick still empties the commands sent before it.
	Consumer.EnqueueDeleteCommand<FLightProducerTestEntity>(EntityIndex);
	Consumer.BeginConsumerFrame(300);
	CHECK(GatherDeleted() == TArray<int32>{ EntityIndex });
	Consumer.EndConsumerFrame();
	Consumer.BeginConsumerFrame(300);
	CHECK(GatherDeleted().IsEmpty());
	Consumer.EndConsumerFrame();

	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::RetiredDeletionKeepsPageValues", "[StateStream]")
{
	using namespace UE::StateStream;
	using FContext = TEntityConsumerContext<FLightProducerTestEntity>;
	using FIterator = TComponentIterator<FLightProducerTestEntity>;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// Page 0 full of live entities, page 1 holding A and B
	const FLightProducerTestProxy LiveProxy{ &Producer };
	TArray<TStateStreamHandle<FLightProducerTestEntity>> Fillers;
	Fillers.SetNum(64);
	TStateStreamHandle<FLightProducerTestEntity> EntityA;
	TStateStreamHandle<FLightProducerTestEntity> EntityB;
	Producer.BeginProducerTick();
	for (TStateStreamHandle<FLightProducerTestEntity>& Filler : Fillers)
	{
		Producer.CreateEntityData(Filler, FLightProducerTestEntity(), 0, EEntityMobility::Static);
		Filler.SetComponentData(FLightProducerTestProxy(LiveProxy));
	}
	Producer.CreateEntityData(EntityA, FLightProducerTestEntity(), 0, EEntityMobility::Static);
	Producer.CreateEntityData(EntityB, FLightProducerTestEntity(), 0, EEntityMobility::Static);
	EntityA.SetComponentData(FLightProducerTestProxy(LiveProxy));
	EntityB.SetComponentData(FLightProducerTestProxy(LiveProxy));
	Producer.EndProducerTick(100);
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	// A and B leave page 1 in two ticks, then E is created with its value and released in the same tick, as a primitive whose render state
	// is recreated within a frame. The page has no newest value left.
	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(200);
	Producer.BeginProducerTick();
	EntityB.ReleaseEntityData();
	Producer.EndProducerTick(300);
	TStateStreamHandle<FLightProducerTestEntity> EntityE;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(EntityE, FLightProducerTestEntity(), 0, EEntityMobility::Static);
	const int32 IndexE = EntityE.GetEntityIndex();
	CHECK_EQUAL(IndexE >> 6, 1);
	EntityE.SetComponentData(FLightProducerTestProxy(LiveProxy));
	EntityE.ReleaseEntityData();
	Producer.EndProducerTick(400);

	// A frame behind the newest tick takes the deletions of A and B in, not E's tick: A's deletion retires at the next open, which may let the
	// page go of its values while E's still has to be shown
	Consumer.BeginConsumerFrame(300);
	Consumer.EndConsumerFrame();

	// A tick at E's time, then a frame blending toward both from the lerp start before E: E shows the value it was created with
	Producer.BeginProducerTick();
	Producer.EndProducerTick(400);
	Consumer.BeginConsumerFrame(399);
	bool bVisited = false;
	Consumer.ForeachFilteredComponents(Filter::Created && Filter::Deleted && Filter::Valid<FLightProducerTestProxy>,
		[&bVisited, &LiveProxy, IndexE](const FIterator& Iterator, const FContext& Context)
	{
		if (Context.EntityIndex == IndexE)
		{
			bVisited = true;
			CHECK(Iterator.GetComponentData<FLightProducerTestProxy>().Proxy == LiveProxy.Proxy);
		}
	});
	CHECK(bVisited);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	for (TStateStreamHandle<FLightProducerTestEntity>& Filler : Fillers)
	{
		Filler.ReleaseEntityData();
	}
	Producer.EndProducerTick(500);
	Consumer.BeginConsumerFrame(500);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::CreatedAndDeletedShowsWrite", "[StateStream]")
{
	using namespace UE::StateStream;
	using FContext = TEntityConsumerContext<FLightProducerTestEntity>;
	using FIterator = TComponentIterator<FLightProducerTestEntity>;

	// What FPrimitiveSceneExtension::ProcessRemovedPrimitives reads (UE-418213): an entity created and deleted in a frame's window shows the
	// value written in the tick creating it, which the renderer frees the proxy of. Random churn, as the editor's level loads: entities released
	// in the tick creating them or later, index reuse, ticks sharing a time, frames behind the newest tick, a consumer joining late. Seed 177
	// retires an older deletion of a page while a newer deleted entity of it is still to be consumed, which emptied the page's next tick
	// (RetiredDeletionKeepsPageValues is that case on its own).
	int32 NumWalked = 0;
	int32 NumUnshownProxies = 0;
	int32 NumUnshownPayloads = 0;
	for (int32 Seed = 150; Seed <= 200; ++Seed)
	{
		FRandomStream Random(Seed);
		TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
		TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
		ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
		FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
		FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
		const int32 JoinTick = Random.RandRange(0, 1) ? 40 : INDEX_NONE;
		if (JoinTick == INDEX_NONE)
		{
			Consumer.AddStateStream(StateStreamPtr);
		}

		TArray<TStateStreamHandle<FLightProducerTestEntity>> Live;
		StateStreamTime Time = 0;
		StateStreamTime FrameTime = 0;
		int32 NextValue = 1;
		for (int32 Tick = 0; Tick < 300; ++Tick)
		{
			Producer.BeginProducerTick();
			for (int32 NumCreates = Random.RandRange(0, 6); NumCreates > 0; --NumCreates)
			{
				TStateStreamHandle<FLightProducerTestEntity> Handle;
				Producer.CreateEntityData(Handle, FLightProducerTestEntity(), 0, EEntityMobility::Static);
				const int32 Kind = Random.RandRange(0, 9);
				if (Kind != 0)
				{
					Handle.SetComponentData(FLightProducerTestProxy{ &Live });
					Handle.SetComponentData(FLightProducerTestPayload{ { NextValue++ } });
				}
				if (Random.RandRange(0, 1))
				{
					Handle.SetComponentData(FLightProducerTestComponent(float(Tick)));
				}
				if (Kind <= 1)
				{
					Handle.ReleaseEntityData();
					continue;
				}
				Live.Add(MoveTemp(Handle));
			}
			for (int32 Slot = Live.Num() - 1; Slot >= 0; --Slot)
			{
				const int32 Roll = Random.RandRange(0, 99);
				if (Roll < 12)
				{
					Live[Slot].ReleaseEntityData();
					Live.RemoveAtSwap(Slot);
				}
				else if (Roll < 40)
				{
					Live[Slot].SetComponentData(FLightProducerTestComponent(float(Tick)));
				}
			}
			Time += Random.RandRange(0, 2) == 0 ? 0 : 100;
			Producer.EndProducerTick(Time);
			if (Tick == JoinTick)
			{
				Consumer.AddStateStream(StateStreamPtr);
			}

			if (Tick >= JoinTick && Random.RandRange(0, 2) == 0)
			{
				FrameTime = FMath::Max(FrameTime, Consumer.GetInterpolationTime() - StateStreamTime(Random.RandRange(0, 250)));
				Consumer.BeginConsumerFrame(FrameTime);
				Consumer.ForeachFilteredComponents(Filter::Created && Filter::Deleted && Filter::Valid<FLightProducerTestProxy>,
					[&NumWalked, &NumUnshownProxies](const FIterator& Iterator, const FContext&)
				{
					++NumWalked;
					NumUnshownProxies += Iterator.GetComponentData<FLightProducerTestProxy>().Proxy ? 0 : 1;
				});
				Consumer.ForeachFilteredComponents(Filter::Created && Filter::Deleted && Filter::Valid<FLightProducerTestPayload>,
					[&NumUnshownPayloads](const FIterator& Iterator, const FContext&)
				{
					NumUnshownPayloads += Iterator.GetComponentData<FLightProducerTestPayload>().Values.IsEmpty() ? 1 : 0;
				});
				Consumer.EndConsumerFrame();
			}
		}

		Producer.BeginProducerTick();
		for (TStateStreamHandle<FLightProducerTestEntity>& Handle : Live)
		{
			Handle.ReleaseEntityData();
		}
		Producer.EndProducerTick(Time + 100);
		Consumer.RemoveStateStream(StateStreamPtr);
	}
	CHECK(NumWalked > 0);
	CHECK_EQUAL(NumUnshownProxies, 0);
	CHECK_EQUAL(NumUnshownPayloads, 0);
}

TEST_CASE("StateStream::EntityCreationScopeCounts", "[StateStream]")
{
	using namespace UE::StateStream;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// What the scene's add holds on the game thread, where no write scope keeps the tick open: the entity, its proxy and the create command
	// in one tick. A close inside the scope would ensure; the close after it does not.
	TStateStreamHandle<FLightProducerTestEntity> Entity;
	Producer.BeginProducerTick();
	{
		const FEntityCreationScope NoProducer(nullptr);
		CHECK_FALSE(Producer.IsCreatingEntities());

		const FEntityCreationScope CreationScope(&Producer);
		CHECK(Producer.IsCreatingEntities());
		Producer.CreateEntityData(Entity, FLightProducerTestEntity{ .Marker = 1 }, 0, EEntityMobility::Static);
		{
			// The light helpers nest their entity's build in their own scope
			const FEntityCreationScope NestedScope(&Producer);
			CHECK(Producer.IsCreatingEntities());
			Entity.SetComponentData(FLightProducerTestComponent(3.0f));
		}
		CHECK(Producer.IsCreatingEntities());
		Consumer.EnqueueCreateCommand<FLightProducerTestEntity>(Entity.GetEntityIndex());
	}
	CHECK_FALSE(Producer.IsCreatingEntities());

	// Off the producer thread the write scope holds the tick open, and the creation scope counts none
	FThread Worker(TEXT("StateStreamCreationScope"), [&Producer]()
	{
		const FEntityCreationScope WorkerScope(&Producer);
		check(!Producer.IsCreatingEntities());
	});
	Worker.Join();
	Producer.EndProducerTick(100);

	Consumer.BeginConsumerFrame(100);
	CHECK(Consumer.HasCreatedEntity<FLightProducerTestEntity>(Entity.GetEntityIndex()));
	FLightProducerTestComponent ShownComponent;
	CHECK((Consumer.ExtractComponentData<FLightProducerTestEntity, FLightProducerTestComponent>(Entity.GetEntityIndex(), ShownComponent)));
	CHECK_EQUAL(ShownComponent.Value, 3.0f);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	Entity.ReleaseEntityData();
	Producer.EndProducerTick(200);
	Consumer.BeginConsumerFrame(200);
	Consumer.EndConsumerFrame();
	Consumer.RemoveStateStream(StateStreamPtr);
}

TEST_CASE("StateStream::DeletedWalksAskDeletedGate", "[StateStream]")
{
	using namespace UE::StateStream;
	using FContext = TEntityConsumerContext<FLightProducerTestEntity>;
	using FIterator = TComponentIterator<FLightProducerTestEntity>;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FGateStateTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	// A: in the scene, then released. B: created and released in one window. C: created.
	TStateStreamHandle<FLightProducerTestEntity> EntityA;
	TStateStreamHandle<FLightProducerTestEntity> EntityB;
	TStateStreamHandle<FLightProducerTestEntity> EntityC;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(EntityA, FLightProducerTestEntity{ .Marker = 1 }, 0, EEntityMobility::Static);
	EntityA.SetComponentData(FLightProducerTestComponent(1.0f));
	Producer.EndProducerTick(100);
	Consumer.BeginConsumerFrame(100);
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityA.ReleaseEntityData();
	Producer.CreateEntityData(EntityB, FLightProducerTestEntity{ .Marker = 2 }, 0, EEntityMobility::Static);
	EntityB.SetComponentData(FLightProducerTestComponent(2.0f));
	EntityB.ReleaseEntityData();
	Producer.CreateEntityData(EntityC, FLightProducerTestEntity{ .Marker = 3 }, 0, EEntityMobility::Static);
	EntityC.SetComponentData(FLightProducerTestComponent(3.0f));
	Producer.EndProducerTick(200);
	Consumer.BeginConsumerFrame(200);

	// The gate state each walk asks for: a walk of leaving entities admits them bound or not, a created one only unbound ones,
	// created and deleted ones included (never bound).
	auto AskedStates = [&Consumer](const auto& Walk)
	{
		Consumer.AskedStates.Reset();
		Walk();
		return Consumer.AskedStates;
	};
	const auto NoVisit = [](const FIterator&, const FContext&) {};
	CHECK(AskedStates([&] { Consumer.ForeachDeletedEntities([](const FLightProducerTestEntity&, const FContext&) {}); })
		== TArray<EFilterDataState>{ EFilterDataState::Deleted });
	CHECK(AskedStates([&] { Consumer.ForeachFilteredComponents(Filter::Deleted, NoVisit); })
		== TArray<EFilterDataState>{ EFilterDataState::Deleted });
	CHECK(AskedStates([&] { Consumer.ForeachFilteredComponents(Filter::Valid<FLightProducerTestComponent> && Filter::Deleted, NoVisit); })
		== TArray<EFilterDataState>{ EFilterDataState::Deleted });
	CHECK(AskedStates([&] { Consumer.ForeachFilteredComponents(Filter::Created && Filter::Deleted, NoVisit); })
		== TArray<EFilterDataState>{ EFilterDataState::Created });
	CHECK(AskedStates([&] { Consumer.ForeachFilteredComponents(Filter::Created && !Filter::Deleted, NoVisit); })
		== TArray<EFilterDataState>{ EFilterDataState::Created });
	CHECK(AskedStates([&] { Consumer.ForeachFilteredComponents(Filter::Valid<FLightProducerTestComponent>, NoVisit); })
		== TArray<EFilterDataState>{ EFilterDataState::Valid });
	Consumer.EndConsumerFrame();

	Producer.BeginProducerTick();
	EntityC.ReleaseEntityData();
	Producer.EndProducerTick(300);
	Consumer.RemoveStateStream(StateStreamPtr);
}

// The stream outlives the consumers reading it (a scene that unsubscribed): an entity created while none subscribes would never be read nor
// freed, so none is created.
TEST_CASE("StateStream::CreateEntityDataNeedsSubscription", "[StateStream]")
{
	using namespace UE::StateStream;

	TEntityStateStream<FLightProducerTestEntity>* StateStreamPtr = new TEntityStateStream<FLightProducerTestEntity>();
	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());

	// Before any consumer subscribes
	TStateStreamHandle<FLightProducerTestEntity> Unread;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(Unread, FLightProducerTestEntity{ .Marker = 1 }, 0, EEntityMobility::Static);
	CHECK_FALSE(Unread.IsHandleValid());
	Producer.EndProducerTick(100);

	// While a consumer reads it
	{
		FLightProducerTestConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
		Consumer.AddStateStream(StateStreamPtr);
		TStateStreamHandle<FLightProducerTestEntity> Read;
		Producer.BeginProducerTick();
		Producer.CreateEntityData(Read, FLightProducerTestEntity{ .Marker = 2 }, 0, EEntityMobility::Static);
		CHECK(Read.IsHandleValid());
		Read.ReleaseEntityData();
		Producer.EndProducerTick(200);
		Consumer.RemoveStateStream(StateStreamPtr);
	}

	// After the consumer let go of it
	TStateStreamHandle<FLightProducerTestEntity> AfterRelease;
	Producer.BeginProducerTick();
	Producer.CreateEntityData(AfterRelease, FLightProducerTestEntity{ .Marker = 3 }, 0, EEntityMobility::Static);
	CHECK_FALSE(AfterRelease.IsHandleValid());
	Producer.EndProducerTick(300);
}
