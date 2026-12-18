// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Map.h"
#include "Misc/AutomationTest.h"
#include "VT/FlatHashMap.h"

namespace UE::FlatHashMap::Tests
{
	/** The key is its own hash, so the home slot of a key is Key % NumSlots and the tests can place keys exactly. */
	struct FIdentityKeyFuncs
	{
		using KeyType = uint32;
		static constexpr uint32 GetEmptyKey() { return ~0u; }
		static uint32 GetKeyHash(uint32 InKey) { return InKey; }
	};

	using FIdentityMap = TFlatHashMap<uint32, uint32, FIdentityKeyFuncs>;

	/** Small deterministic generator, so a failure reproduces. */
	struct FRandom
	{
		uint64 State = 0x9E3779B97F4A7C15ull;
		uint32 Next()
		{
			State = State * 6364136223846793005ull + 1442695040888963407ull;
			return (uint32)(State >> 33);
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlatHashMapCollisionRunTest, "System.Engine.VirtualTexture.FlatHashMap.CollisionRun",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlatHashMapCollisionRunTest::RunTest(const FString& Parameters)
{
	using namespace UE::FlatHashMap::Tests;

	FIdentityMap Map;
	TestEqual(TEXT("Starts with the minimum slots"), Map.GetNumSlots(), FIdentityMap::MinNumSlots);

	// 3, 19 and 35 share home slot 3. 4 and 20 have home 4 but run on behind them: slots 3 4 5 6 7 hold 3 19 35 4 20.
	for (uint32 Key : { 3u, 19u, 35u, 4u, 20u })
	{
		Map.Add(Key, Key * 10u);
	}
	TestEqual(TEXT("Num after adds"), Map.Num(), 5u);

	// Removing 19 opens a hole in the middle of the run. 35, 4 and 20 must shift back so they stay reachable.
	TestTrue(TEXT("Remove 19"), Map.Remove(19u));
	TestNull(TEXT("19 is gone"), Map.Find(19u));
	for (uint32 Key : { 3u, 35u, 4u, 20u })
	{
		uint32 const* Value = Map.Find(Key);
		if (TestNotNull(*FString::Printf(TEXT("%u still found after removing 19"), Key), Value))
		{
			TestEqual(*FString::Printf(TEXT("%u keeps its value"), Key), *Value, Key * 10u);
		}
	}

	TestFalse(TEXT("Removing a missing key returns false"), Map.Remove(19u));
	TestFalse(TEXT("Removing a never added key returns false"), Map.Remove(5u));
	TestEqual(TEXT("Num after removes"), Map.Num(), 4u);

	// Removing the head of the run.
	TestTrue(TEXT("Remove 3"), Map.Remove(3u));
	for (uint32 Key : { 35u, 4u, 20u })
	{
		TestNotNull(*FString::Printf(TEXT("%u still found after removing 3"), Key), Map.Find(Key));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlatHashMapWrapAroundTest, "System.Engine.VirtualTexture.FlatHashMap.WrapAround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlatHashMapWrapAroundTest::RunTest(const FString& Parameters)
{
	using namespace UE::FlatHashMap::Tests;

	// 14, 30 and 46 share home slot 14 of 16, so 46 wraps round to slot 0. 0 itself has home 0 and runs on to slot 1.
	FIdentityMap Map;
	for (uint32 Key : { 14u, 30u, 46u, 0u })
	{
		Map.Add(Key, Key + 1u);
	}

	TestTrue(TEXT("Remove 14"), Map.Remove(14u));
	for (uint32 Key : { 30u, 46u, 0u })
	{
		uint32 const* Value = Map.Find(Key);
		if (TestNotNull(*FString::Printf(TEXT("%u found after the wrapped run shifted back"), Key), Value))
		{
			TestEqual(*FString::Printf(TEXT("%u keeps its value"), Key), *Value, Key + 1u);
		}
	}

	TestTrue(TEXT("Remove 46"), Map.Remove(46u));
	TestNotNull(TEXT("0 found after removing the wrapped key before it"), Map.Find(0u));
	TestNotNull(TEXT("30 found"), Map.Find(30u));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlatHashMapGrowShrinkTest, "System.Engine.VirtualTexture.FlatHashMap.GrowAndShrink",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlatHashMapGrowShrinkTest::RunTest(const FString& Parameters)
{
	TFlatHashMap<uint32, uint32, TFlatHashMapIntegerKeyFuncs<uint32, ~0u>> Map;
	constexpr uint32 NumKeys = 5000u;
	for (uint32 Index = 0u; Index < NumKeys; ++Index)
	{
		Map.Add(Index * 7919u + 1u, Index);
	}
	TestEqual(TEXT("Num after growing"), Map.Num(), NumKeys);
	TestTrue(TEXT("At most three quarters full"), Map.Num() * 4u <= Map.GetNumSlots() * 3u);

	bool bAllFound = true;
	for (uint32 Index = 0u; Index < NumKeys; ++Index)
	{
		uint32 const* Value = Map.Find(Index * 7919u + 1u);
		bAllFound &= (Value != nullptr && *Value == Index);
	}
	TestTrue(TEXT("Every key found with its value after growing"), bAllFound);

	const uint32 NumSlotsBeforeShrink = Map.GetNumSlots();
	for (uint32 Index = 0u; Index < NumKeys - 100u; ++Index)
	{
		Map.Remove(Index * 7919u + 1u);
	}
	Map.Shrink();
	TestTrue(TEXT("Shrink gave slots back"), Map.GetNumSlots() < NumSlotsBeforeShrink);
	TestTrue(TEXT("Still at most three quarters full after shrinking"), Map.Num() * 4u <= Map.GetNumSlots() * 3u);

	bAllFound = true;
	for (uint32 Index = NumKeys - 100u; Index < NumKeys; ++Index)
	{
		uint32 const* Value = Map.Find(Index * 7919u + 1u);
		bAllFound &= (Value != nullptr && *Value == Index);
	}
	TestTrue(TEXT("Remaining keys found after shrinking"), bAllFound);

	Map.Reset(100u);
	TestEqual(TEXT("Reset empties the map"), Map.Num(), 0u);
	TestNull(TEXT("Nothing found after Reset"), Map.Find(NumKeys * 7919u + 1u - 7919u));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlatHashMapKey64Test, "System.Engine.VirtualTexture.FlatHashMap.Key64",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlatHashMapKey64Test::RunTest(const FString& Parameters)
{
	TFlatHashMap<FFlatHashMapKey64, uint32, FFlatHashMapKey64Funcs> Map;

	// Keys that differ only in their high or low half.
	const uint64 KeyA = 0x0000000100000002ull;
	const uint64 KeyB = 0x0000000200000002ull;
	const uint64 KeyC = 0x0000000100000003ull;
	Map.Add(FFlatHashMapKey64(KeyA), 1u);
	Map.Add(FFlatHashMapKey64(KeyB), 2u);
	Map.Add(FFlatHashMapKey64(KeyC), 3u);

	TestEqual(TEXT("Key round trip"), FFlatHashMapKey64(KeyB).Get(), KeyB);
	uint32 const* ValueB = Map.Find(FFlatHashMapKey64(KeyB));
	if (TestNotNull(TEXT("High half key found"), ValueB))
	{
		TestEqual(TEXT("High half key value"), *ValueB, 2u);
	}
	TestTrue(TEXT("Remove low half key"), Map.Remove(FFlatHashMapKey64(KeyC)));
	TestNull(TEXT("Removed key gone"), Map.Find(FFlatHashMapKey64(KeyC)));
	TestNotNull(TEXT("Other key kept"), Map.Find(FFlatHashMapKey64(KeyA)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FFlatHashMapRandomTest, "System.Engine.VirtualTexture.FlatHashMap.RandomAgainstTMap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FFlatHashMapRandomTest::RunTest(const FString& Parameters)
{
	using namespace UE::FlatHashMap::Tests;

	// Few distinct keys and a small table, so runs, wrap around and removals in the middle of runs happen often.
	FIdentityMap Map;
	TMap<uint32, uint32> Reference;
	FRandom Random;
	for (uint32 Step = 0u; Step < 200000u; ++Step)
	{
		const uint32 Key = Random.Next() % 512u;
		const uint32 Action = Random.Next() % 3u;
		if (Action == 0u && !Reference.Contains(Key))
		{
			Map.Add(Key, Step);
			Reference.Add(Key, Step);
		}
		else if (Action == 1u)
		{
			const bool bRemoved = Map.Remove(Key);
			if (bRemoved != (Reference.Remove(Key) > 0))
			{
				AddError(FString::Printf(TEXT("Remove(%u) disagrees with TMap at step %u"), Key, Step));
				return false;
			}
		}
		else if ((Step % 1024u) == 0u)
		{
			Map.Shrink();
		}

		uint32 const* Found = Map.Find(Key);
		uint32 const* Expected = Reference.Find(Key);
		if ((Found == nullptr) != (Expected == nullptr) || (Found != nullptr && *Found != *Expected))
		{
			AddError(FString::Printf(TEXT("Find(%u) disagrees with TMap at step %u"), Key, Step));
			return false;
		}
	}

	TestEqual(TEXT("Num matches TMap"), (int32)Map.Num(), Reference.Num());
	for (TPair<uint32, uint32> const& Pair : Reference)
	{
		uint32 const* Found = Map.Find(Pair.Key);
		if (Found == nullptr || *Found != Pair.Value)
		{
			AddError(FString::Printf(TEXT("Final Find(%u) disagrees with TMap"), Pair.Key));
			return false;
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
