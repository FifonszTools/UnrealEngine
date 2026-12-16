// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestCommon/Initialization.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include "EntityStateStream.h"
#include "StateStreamConsumer.h"
#include "StateStreamManager.h"
#include "StateStreamProducer.h"
#include "StateStreamProxyAccess.h"
#include "StateStreamTestLane.h"

namespace UE::StateStream
{
	/** The entity the clock tests produce */
	struct FClockTestEntity
	{
		static inline constexpr const TCHAR* DebugName = TEXT("ClockTestEntity");
	};

	/** A value that blends between ticks */
	struct FClockTestValue
	{
		float Value = 0.0f;
	};

	inline void StateStreamInterpolate(const FStateStreamInterpolateContext& Context, FClockTestValue& Out, const FClockTestValue& From, const FClockTestValue& To)
	{
		StateStreamInterpolate(Context, Out.Value, From.Value, To.Value);
	}
}

// The tick searches stop at a tick that rewinds the clock: the keyframe search never walks back past it, and nothing blends from
// the tick before it
TEST_CASE("StateStream::TickSearchStopsAtRewind", "[StateStream]")
{
	using namespace UE::StateStream;
	using FTick = Private::TProducerPublishedTick<FClockTestEntity>;

	// Closed at 100, 200, 50 (rewind), 50 (a second seal in that frame), 150, 20 (rewind), 10 (rewind), 40
	constexpr int32 NumTicks = 8;
	const StateStreamTime TickTimes[NumTicks] = {100, 200, 50, 50, 150, 20, 10, 40};

	// The time the lane was at before each tick's, as the lane sets it: the tick's own time for the first tick and after a
	// clock gone back, which start a timeline
	const StateStreamTime StartTimes[NumTicks] = {100, 100, 50, 50, 50, 20, 10, 10};
	TRefCountPtr<FTick> Ticks[NumTicks];
	for (int32 Index = 0; Index < NumTicks; ++Index)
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
	auto Tick = [&Ticks](const int32 Index) { return Ticks[Index].GetReference(); };
	FTick* const Oldest = Tick(0);

	// Before the first rewind is published, the ticks blend as usual
	CHECK(Private::FindKeyframeTick(Tick(1), Oldest, StateStreamTime(150)) == Tick(1));
	CHECK(Private::FindLerpStartTick(Tick(1), Oldest) == Tick(0));

	// A time on the old timeline lands on the rewind's newest tick at its time, which has nothing to blend from
	CHECK(Private::FindKeyframeTick(Tick(4), Oldest, StateStreamTime(40)) == Tick(3));
	CHECK(Private::FindLerpStartTick(Tick(3), Oldest) == nullptr);
	CHECK(Private::FindLerpStartTick(Tick(2), Oldest) == nullptr);

	// The tick after a rewind blends from it
	CHECK(Private::FindKeyframeTick(Tick(4), Oldest, StateStreamTime(100)) == Tick(4));
	CHECK(Private::FindLerpStartTick(Tick(4), Oldest) == Tick(3));

	// Two rewinds in a row: the newest one starts the timeline, and the one before it is never reached
	CHECK(Private::FindKeyframeTick(Tick(7), Oldest, StateStreamTime(25)) == Tick(7));
	CHECK(Private::FindLerpStartTick(Tick(7), Oldest) == Tick(6));
	CHECK(Private::FindKeyframeTick(Tick(7), Oldest, StateStreamTime(5)) == Tick(6));
	CHECK(Private::FindLerpStartTick(Tick(6), Oldest) == nullptr);

	// Unlinked newest first, so no tick releases a chain on the stack
	for (int32 Index = NumTicks - 1; Index > 0; --Index)
	{
		Ticks[Index]->PreviousTick = nullptr;
	}
}

// A producer's clock may go back: an editor tool rewinds its world's time (the Niagara baker re-seeks its preview world for every
// frame it bakes, UE-405211). The tick closed at the earlier time rewinds the clock: it keeps its time, a consumer never blends
// across it, and the ticks after it blend from it.
TEST_CASE("StateStream::RewoundClockStartsTicksOver", "[StateStream]")
{
	using namespace UE::StateStream;

	TSharedPtr<FStateStreamManager, ESPMode::ThreadSafe> ManagerPtr = MakeShared<FStateStreamManager>();
	TEntityStateStream<FClockTestEntity>* StateStreamPtr = new TEntityStateStream<FClockTestEntity>();
	TEntityStateStream<FClockTestEntity>& StateStream = *StateStreamPtr;
	ManagerPtr->RegisterStateStream<FTestProducerType>(StateStreamPtr);
	FStateStreamProducer Producer(ManagerPtr, FTestProducerType());
	FStateStreamConsumer Consumer(ManagerPtr, GetConsumerTypeId<FTestConsumerType>());
	Consumer.AddStateStream(StateStreamPtr);

	auto ReadValue = [&StateStream](const int32 EntityIndex)
	{
		return GetConsumerProxy(StateStream).GetComponentData<FClockTestValue>(EntityIndex).Value;
	};

	Producer.BeginProducerTick();
	auto EntityA = GetProducerProxy(StateStream).AddEntityData(FClockTestEntity());
	const int32 EntityIndex = EntityA.GetEntityIndex();
	EntityA.SetComponentData(FClockTestValue{10.0f});
	Producer.SealProducerTick(100);
	EntityA.SetComponentData(FClockTestValue{20.0f});
	Producer.SealProducerTick(200);

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), StateStreamTime(200));
	CHECK_EQUAL(ReadValue(EntityIndex), 20.0f);
	Consumer.EndConsumerFrame();

	// The clock goes back by 150: the tick keeps its time, and a frame before it lands on it instead of blending from the tick at 200
	EntityA.SetComponentData(FClockTestValue{30.0f});
	Producer.SealProducerTick(50);
	Consumer.BeginConsumerFrame(40);
	CHECK_EQUAL(ReadValue(EntityIndex), 30.0f);
	Consumer.EndConsumerFrame();

	// With no time requested, a frame lands on the published time: the rewound one
	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), StateStreamTime(50));
	CHECK_EQUAL(ReadValue(EntityIndex), 30.0f);
	Consumer.EndConsumerFrame();

	// The tick after blends from the rewound one
	EntityA.SetComponentData(FClockTestValue{40.0f});
	Producer.SealProducerTick(150);
	Consumer.BeginConsumerFrame(100);
	CHECK_EQUAL(ReadValue(EntityIndex), 35.0f);
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), StateStreamTime(150));
	CHECK_EQUAL(ReadValue(EntityIndex), 40.0f);
	Consumer.EndConsumerFrame();

	// Two rewinds before one frame, as the baker makes when it seeks its world twice: the frame blends the two newest ticks only
	EntityA.SetComponentData(FClockTestValue{50.0f});
	Producer.SealProducerTick(20);
	EntityA.SetComponentData(FClockTestValue{60.0f});
	Producer.SealProducerTick(10);
	EntityA.SetComponentData(FClockTestValue{70.0f});
	Producer.SealProducerTick(40);
	Consumer.BeginConsumerFrame(25);
	CHECK_EQUAL(ReadValue(EntityIndex), 65.0f);
	Consumer.EndConsumerFrame();

	Consumer.BeginConsumerFrame();
	CHECK_EQUAL(Consumer.GetInterpolationTime(), StateStreamTime(40));
	CHECK_EQUAL(ReadValue(EntityIndex), 70.0f);
	Consumer.EndConsumerFrame();

	// The owner's forced close at teardown takes the world's time too, rewound or not
	EntityA.ReleaseEntityData();
	Producer.EndProducerTick(30);
	Consumer.RemoveStateStream(StateStreamPtr);
}
