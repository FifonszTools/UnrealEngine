// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassArchetypeData.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverNotificationTypes.h"
#include "StructUtils/StructUtilsTypes.h"
#include "Algo/RandomShuffle.h"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"

#include <type_traits>


UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

//-----------------------------------------------------------------------------
// Helpers
//-----------------------------------------------------------------------------
template<typename TMassSharedFragmentType>
const TMassSharedFragmentType* GetConstSharedFragmentPtr(const FMassArchetypeSharedFragmentValues& Values)
{
	FConstSharedStruct SharedStruct = Values.GetConstSharedFragmentStruct(TMassSharedFragmentType::StaticStruct());
	return SharedStruct.IsValid() ? SharedStruct.GetPtr<const TMassSharedFragmentType>() : nullptr;
}

template<typename TMassSharedFragmentType>
TMassSharedFragmentType* GetMutableSharedFragmentPtr(FMassArchetypeSharedFragmentValues& Values)
{
	FSharedStruct SharedStruct = Values.GetSharedFragmentStruct(TMassSharedFragmentType::StaticStruct());
	return SharedStruct.IsValid() ? SharedStruct.GetPtr<TMassSharedFragmentType>() : nullptr;
}

bool HasExactSharedFragmentTypesMatch(const FMassArchetypeSharedFragmentValues& Values, const FMassSharedFragmentBitSet SharedFragmentBitSet)
{
	return Values.GetBitSet().Get<FMassSharedFragmentBitSet>() == SharedFragmentBitSet;
}

bool HasExactConstSharedFragmentTypesMatch(const FMassArchetypeSharedFragmentValues& Values, const FMassConstSharedFragmentBitSet SharedFragmentBitSet)
{
	return Values.GetBitSet().Get<FMassConstSharedFragmentBitSet>() == SharedFragmentBitSet;
}

//-----------------------------------------------------------------------------
// FMassLLTSharedFragmentFixture - extends entity fixture with shared fragment helpers
//-----------------------------------------------------------------------------
struct FMassLLTSharedFragmentFixture : FMassLLTEntityFixture
{
	template<typename TSharedStruct, typename TSharedFragment>
	FConstStructView GetSharedFragmentView(const FMassEntityHandle EntityHandle)
	{
		if constexpr (std::is_base_of_v<FSharedStruct, TSharedStruct>)
		{
			return EntityManager->GetSharedFragmentDataStruct(EntityHandle, TSharedFragment::StaticStruct());
		}
		else
		{
			return EntityManager->GetConstSharedFragmentDataStruct(EntityHandle, TSharedFragment::StaticStruct());
		}
	}

	template<typename TSharedStruct, typename TSharedFragment>
	void CreateEntities(TArray<FMassEntityHandle>& OutEntityHandles, const int32 NumToCreate, const typename TSharedFragment::FValueType TestValue)
	{
		TSharedFragment FragmentInstance(TestValue);
		FMassArchetypeSharedFragmentValues SharedIntValues;

		TSharedStruct SharedFragmentInstance = TSharedStruct::Make(FragmentInstance);
		SharedIntValues.Add(SharedFragmentInstance);

		EntityManager->BatchCreateEntities(FloatsArchetype, SharedIntValues, NumToCreate, OutEntityHandles);
	}

	template<typename TSharedStruct, typename TSharedFragment>
	void CreateEntity(FMassEntityHandle& OutEntityHandle, const typename TSharedFragment::FValueType TestValue)
	{
		TSharedFragment FragmentInstance(TestValue);
		FMassArchetypeSharedFragmentValues SharedIntValues;

		TSharedStruct SharedFragmentInstance = TSharedStruct::Make(FragmentInstance);
		SharedIntValues.Add(SharedFragmentInstance);

		OutEntityHandle = EntityManager->CreateEntity(FloatsArchetype, SharedIntValues);
	}
};

//-----------------------------------------------------------------------------
// FMassArchetypeSharedFragmentValues Tests
//-----------------------------------------------------------------------------

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::CreateValue", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 59;
	FMassArchetypeSharedFragmentValues Values;

	{
		FTestSharedFragment_Int FragmentInstance(TestIntValue);
		FSharedStruct SharedFragmentInstance = FSharedStruct::Make(FragmentInstance);
		Values.Add(SharedFragmentInstance);
	}

	const FTestSharedFragment_Int* ConstInstance = GetConstSharedFragmentPtr<FTestSharedFragment_Int>(Values);
	FTestSharedFragment_Int* NonConstInstance = GetMutableSharedFragmentPtr<FTestSharedFragment_Int>(Values);

	INFO("Fetching fragment as a const shared fragment should fail");
	CHECK(ConstInstance == nullptr);
	INFO("Fetching fragment as a shared fragment should not fail");
	REQUIRE(NonConstInstance != nullptr);
	INFO("The fetched value should match the expectations");
	CHECK(NonConstInstance->Value == TestIntValue);
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::CreateConstValue", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 59;
	FMassArchetypeSharedFragmentValues Values;

	{
		FConstSharedStruct SharedFragmentInstance = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue);
		Values.Add(SharedFragmentInstance);
	}

	const FTestConstSharedFragment_Int* ConstInstance = GetConstSharedFragmentPtr<FTestConstSharedFragment_Int>(Values);
	FTestConstSharedFragment_Int* NonConstInstance = GetMutableSharedFragmentPtr<FTestConstSharedFragment_Int>(Values);

	INFO("Fetching fragment as a shared fragment should fail");
	CHECK(NonConstInstance == nullptr);
	INFO("Fetching fragment as a const shared fragment should not fail");
	REQUIRE(ConstInstance != nullptr);
	INFO("The fetched value should match the expectations");
	CHECK(ConstInstance->Value == TestIntValue);
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::Contains", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 31;
	constexpr float TestFloatValue = 63.f;
	FMassArchetypeSharedFragmentValues Values;

	INFO("Empty FMassArchetypeSharedFragmentValues should fail ContainsType tests (StaticStruct)");
	CHECK_FALSE(Values.ContainsType(FTestSharedFragment_Int::StaticStruct()));
	INFO("Empty FMassArchetypeSharedFragmentValues should fail ContainsType tests (template)");
	CHECK_FALSE(Values.ContainsType<FTestSharedFragment_Int>());

	{
		FSharedStruct SharedFragmentInstance = FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue);
		Values.Add(SharedFragmentInstance);
	}

	INFO("After adding Int, ContainsType with StaticStruct should succeed");
	CHECK(Values.ContainsType(FTestSharedFragment_Int::StaticStruct()));
	INFO("After adding Int, ContainsType with template should succeed");
	CHECK(Values.ContainsType<FTestSharedFragment_Int>());

	{
		FSharedStruct SharedFragmentInstance = FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue);
		Values.Add(SharedFragmentInstance);
	}
	INFO("After adding Float, ContainsType with StaticStruct should succeed");
	CHECK(Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));
	INFO("After adding Float, ContainsType with template should succeed");
	CHECK(Values.ContainsType<FTestSharedFragment_Float>());
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::Append", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 31;
	constexpr float TestFloatValue = 63.f;

	FMassArchetypeSharedFragmentValues ValuesNonConstInt;
	ValuesNonConstInt.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
	FMassArchetypeSharedFragmentValues ValuesNonConstFloat;
	ValuesNonConstFloat.Add(FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue));
	FMassArchetypeSharedFragmentValues ValuestNonConstIntFloat;
	ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
	ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue));

	// Appending int/float values to a new Values instance should result in the same result as Adding them
	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Append(ValuesNonConstInt);
		INFO("#1 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuesNonConstInt));
		Values.Append(ValuesNonConstFloat);
		INFO("#2 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuestNonConstIntFloat));
	}
	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Append(ValuesNonConstFloat);
		INFO("#3 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuesNonConstFloat));
		Values.Append(ValuesNonConstInt);
		INFO("#4 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuestNonConstIntFloat));
	}

	FMassArchetypeSharedFragmentValues ValuesConstInt;
	ValuesConstInt.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue));
	FMassArchetypeSharedFragmentValues ValuesConstFloat;
	ValuesConstFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(TestFloatValue));
	FMassArchetypeSharedFragmentValues ValuestConstIntFloat;
	ValuestConstIntFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue));
	ValuestConstIntFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(TestFloatValue));

	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Append(ValuesConstInt);
		INFO("#5 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuesConstInt));
		Values.Append(ValuesConstFloat);
		INFO("#6 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuestConstIntFloat));
	}
	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Append(ValuesConstFloat);
		INFO("#7 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuesConstFloat));
		Values.Append(ValuesConstInt);
		INFO("#8 Append results should match expectations");
		CHECK(Values.HasSameValues(ValuestConstIntFloat));
	}
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::Remove", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 31;
	constexpr float TestFloatValue = 63.f;

	{
		FMassArchetypeSharedFragmentValues ValuesNonConstInt;
		ValuesNonConstInt.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
		FMassArchetypeSharedFragmentValues ValuesNonConstFloat;
		ValuesNonConstFloat.Add(FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue));
		FMassArchetypeSharedFragmentValues ValuestNonConstIntFloat;
		ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
		ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue));

		{
			FMassArchetypeSharedFragmentValues Values = ValuestNonConstIntFloat;
			INFO("Assignment should result in same values");
			CHECK(Values.HasSameValues(ValuestNonConstIntFloat));

			// removing just the Int shared fragment
			Values.Remove(ValuesNonConstInt);
			INFO("#1 Removal results should match expectations");
			CHECK(Values.HasSameValues(ValuesNonConstFloat));
		}
		{
			FMassArchetypeSharedFragmentValues Values = ValuestNonConstIntFloat;
			// removing just the Float shared fragment
			Values.Remove(ValuesNonConstFloat);
			INFO("#2 Removal results should match expectations");
			CHECK(Values.HasSameValues(ValuesNonConstInt));
		}
	}
	{
		FMassArchetypeSharedFragmentValues ValuesConstInt;
		ValuesConstInt.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue));
		FMassArchetypeSharedFragmentValues ValuesConstFloat;
		ValuesConstFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(TestFloatValue));
		FMassArchetypeSharedFragmentValues ValuestConstIntFloat;
		ValuestConstIntFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue));
		ValuestConstIntFloat.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(TestFloatValue));

		{
			FMassArchetypeSharedFragmentValues Values = ValuestConstIntFloat;
			INFO("Assignment should result in same values");
			CHECK(Values.HasSameValues(ValuestConstIntFloat));

			// removing just the Int shared fragment
			Values.Remove(ValuesConstInt);
			INFO("#3 Removal results should match expectations");
			CHECK(Values.HasSameValues(ValuesConstFloat));
		}
		{
			FMassArchetypeSharedFragmentValues Values = ValuestConstIntFloat;
			// removing just the Float shared fragment
			Values.Remove(ValuesConstFloat);
			INFO("#4 Removal results should match expectations");
			CHECK(Values.HasSameValues(ValuesConstInt));
		}
	}
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::Hash", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 31;
	constexpr float TestFloatValue = 63.f;

	FMassArchetypeSharedFragmentValues ValuestNonConstIntFloat;
	ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
	ValuestNonConstIntFloat.Add(FSharedStruct::Make<FTestSharedFragment_Float>(TestFloatValue));

	// Hashing an unsorted collection is expected to trigger an ensure (the containers must be sorted)
	// and return 0. Use a parameterless FEnsureScope to absorb the ensure: the message-matching overload
	// requires the exact full ensure string, and the behavioural CHECK below is what actually verifies the
	// contract (CalculateHash returns 0 on an unsorted collection regardless of whether the one-shot ensure
	// is still live this run).
	{
		FEnsureScope EnsureScope;
		const uint32 EmptyHash = ValuestNonConstIntFloat.CalculateHash();
		INFO("Expecting unsorted collection hashing to result in 0");
		CHECK(EmptyHash == 0u);
	}

	ValuestNonConstIntFloat.Sort();
	const uint32 ValidHash = ValuestNonConstIntFloat.CalculateHash();
	INFO("Expecting sorted collection hashing to result in non 0");
	CHECK(ValidHash != 0u);
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::SharedFragments::ForEach", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 NumSharedFragments = 4;
	TStaticArray<int32, NumSharedFragments> TestInitValues = { 9, 1, 12, 13 };

	for (int32 InitValue : TestInitValues)
	{
		EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(InitValue); //-V530
	}

	TArray<int32> Results;
	TArray<int32> ModifiedValues;
	EntityManager->ForEachSharedFragment<FTestSharedFragment_Int>([&Results, &ModifiedValues](FTestSharedFragment_Int& SharedFragment)
	{
		Results.Add(SharedFragment.Value);
		ModifiedValues.Add(SharedFragment.Value += 100);
	});

	INFO("Number of processed shared fragments");
	CHECK(Results.Num() == NumSharedFragments);
	for (int32 InitValue : TestInitValues)
	{
		INFO("Read values matches init values");
		CHECK(Results.Find(InitValue) != INDEX_NONE);
	}

	TArray<int32> MutatedResults;
	EntityManager->ForEachSharedFragment<FTestSharedFragment_Int>([&MutatedResults](const FTestSharedFragment_Int& SharedFragment)
	{
		MutatedResults.Add(SharedFragment.Value);
	});

	INFO("Number of shared fragments processed in second round");
	CHECK(MutatedResults.Num() == NumSharedFragments);
	for (int32 ModifiedValue : ModifiedValues)
	{
		INFO("Read values matches values set in the first round");
		CHECK(MutatedResults.Find(ModifiedValue) != INDEX_NONE);
	}

	constexpr int32 ConditionalLimit = 10;
	TArray<int32> ConditionalResults;
	EntityManager->ForEachSharedFragmentConditional<FTestSharedFragment_Int>(
		[](FTestSharedFragment_Int& SharedFragment)
		{
			return SharedFragment.Value > ConditionalLimit;
		}
		, [&ConditionalResults](FTestSharedFragment_Int& SharedFragment)
		{
			ConditionalResults.Add(SharedFragment.Value);
		}
	);
	for (int32 Value : ConditionalResults)
	{
		INFO("Only the values matching the condition get processed");
		CHECK(Value > ConditionalLimit);
	}
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::ConstSharedFragments::ForEach", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 NumSharedFragments = 4;
	TStaticArray<int32, NumSharedFragments> TestInitValues = { 9, 1, 12, 13 };

	for (int32 InitValue : TestInitValues)
	{
		EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(InitValue); //-V530
	}

	TArray<int32> Results;
	EntityManager->ForEachConstSharedFragment<FTestConstSharedFragment_Int>([&Results](const FTestConstSharedFragment_Int& SharedFragment)
	{
		Results.Add(SharedFragment.Value);
	});

	INFO("Number of processed shared fragments");
	CHECK(Results.Num() == NumSharedFragments);
	for (int32 InitValue : TestInitValues)
	{
		INFO("Read values matches init values");
		CHECK(Results.Find(InitValue) != INDEX_NONE);
	}

	constexpr int32 ConditionalLimit = 10;
	TArray<int32> ConditionalResults;
	EntityManager->ForEachConstSharedFragmentConditional<FTestConstSharedFragment_Int>(
		[](const FTestConstSharedFragment_Int& SharedFragment)
		{
			return SharedFragment.Value > ConditionalLimit;
		}
		, [&ConditionalResults](const FTestConstSharedFragment_Int& SharedFragment)
		{
			ConditionalResults.Add(SharedFragment.Value);
		}
	);
	for (int32 Value : ConditionalResults)
	{
		INFO("Only the values matching the condition get processed");
		CHECK(Value > ConditionalLimit);
	}
}

//-----------------------------------------------------------------------------
// Entity-related Tests
//-----------------------------------------------------------------------------

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::CreateEntities", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValueA = 1023;
	constexpr int32 TestIntValueB = 63;
	FMassEntityHandle EntityA, EntityB;

	CreateEntity<FSharedStruct, FTestSharedFragment_Int>(EntityA, TestIntValueA);
	CreateEntity<FSharedStruct, FTestSharedFragment_Int>(EntityB, TestIntValueB);

	INFO("Both entities should end up in the same archetype");
	CHECK(EntityManager->GetArchetypeForEntityUnsafe(EntityA) == EntityManager->GetArchetypeForEntityUnsafe(EntityB));

	FConstStructView SharedFragmentA = GetSharedFragmentView<FSharedStruct, FTestSharedFragment_Int>(EntityA);
	FConstStructView SharedFragmentB = GetSharedFragmentView<FSharedStruct, FTestSharedFragment_Int>(EntityB);

	INFO("SharedFragmentA should be valid");
	CHECK(SharedFragmentA.IsValid());
	INFO("SharedFragmentB should be valid");
	CHECK(SharedFragmentB.IsValid());
	INFO("SharedFragmentA should be of expected type");
	CHECK(SharedFragmentA.GetScriptStruct() == FTestSharedFragment_Int::StaticStruct());
	INFO("SharedFragmentB should be of expected type");
	CHECK(SharedFragmentB.GetScriptStruct() == FTestSharedFragment_Int::StaticStruct());
	INFO("SharedFragmentA and SharedFragmentB should be different instances");
	CHECK(SharedFragmentA != SharedFragmentB);
	INFO("SharedFragmentA's value should match the expected value");
	CHECK(SharedFragmentA.Get<const FTestSharedFragment_Int>().Value == TestIntValueA);
	INFO("SharedFragmentB's value should match the expected value");
	CHECK(SharedFragmentB.Get<const FTestSharedFragment_Int>().Value == TestIntValueB);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::CreateEntitiesConst", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValueA = 1023;
	constexpr int32 TestIntValueB = 63;
	FMassEntityHandle EntityA, EntityB;

	CreateEntity<FConstSharedStruct, FTestConstSharedFragment_Int>(EntityA, TestIntValueA);
	CreateEntity<FConstSharedStruct, FTestConstSharedFragment_Int>(EntityB, TestIntValueB);

	INFO("Both entities should end up in the same archetype");
	CHECK(EntityManager->GetArchetypeForEntityUnsafe(EntityA) == EntityManager->GetArchetypeForEntityUnsafe(EntityB));

	FConstStructView SharedFragmentA = GetSharedFragmentView<FConstSharedStruct, FTestConstSharedFragment_Int>(EntityA);
	FConstStructView SharedFragmentB = GetSharedFragmentView<FConstSharedStruct, FTestConstSharedFragment_Int>(EntityB);

	INFO("SharedFragmentA should be valid");
	CHECK(SharedFragmentA.IsValid());
	INFO("SharedFragmentB should be valid");
	CHECK(SharedFragmentB.IsValid());
	INFO("SharedFragmentA should be of expected type");
	CHECK(SharedFragmentA.GetScriptStruct() == FTestConstSharedFragment_Int::StaticStruct());
	INFO("SharedFragmentB should be of expected type");
	CHECK(SharedFragmentB.GetScriptStruct() == FTestConstSharedFragment_Int::StaticStruct());
	INFO("SharedFragmentA and SharedFragmentB should be different instances");
	CHECK(SharedFragmentA != SharedFragmentB);
	INFO("SharedFragmentA's value should match the expected value");
	CHECK(SharedFragmentA.Get<const FTestConstSharedFragment_Int>().Value == TestIntValueA);
	INFO("SharedFragmentB's value should match the expected value");
	CHECK(SharedFragmentB.Get<const FTestConstSharedFragment_Int>().Value == TestIntValueB);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::BatchCreateEntities", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValueA = 1023;
	constexpr int32 TestIntValueB = 63;
	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	// we create more than one chunk can handle to properly test moving entities between chunks
	const int32 EntitiesToCreateNumA = FMath::FloorToInt(static_cast<float>(EntitiesPerChunk) * 1.2f);
	const int32 EntitiesToCreateNumB = 1;
	constexpr int32 ExpectedNumberOfInitialChunks = 3;
	TArray<FMassEntityHandle> EntitiesA;
	TArray<FMassEntityHandle> EntitiesB;

	CreateEntities<FSharedStruct, FTestSharedFragment_Int>(EntitiesA, EntitiesToCreateNumA, TestIntValueA);
	CreateEntities<FSharedStruct, FTestSharedFragment_Int>(EntitiesB, EntitiesToCreateNumB, TestIntValueB);

	FMassArchetypeHandle CommonArchetype = EntityManager->GetArchetypeForEntityUnsafe(EntitiesA[0]);
	INFO("All the entities should end up in the same archetype");
	CHECK(FMassArchetypeHelper::ArchetypeDataFromHandleChecked(CommonArchetype).GetNumEntities() == EntitiesToCreateNumA + EntitiesToCreateNumB);
	INFO("The total number of chunks in the resulting archetype should match expectations");
	CHECK(FMassArchetypeHelper::ArchetypeDataFromHandleChecked(CommonArchetype).GetChunkCount() == ExpectedNumberOfInitialChunks);

	for (FMassEntityHandle EntityHandle : EntitiesA)
	{
		FConstStructView SharedFragment = GetSharedFragmentView<FSharedStruct, FTestSharedFragment_Int>(EntityHandle);
		INFO("SharedFragment for entity type A should be valid");
		CHECK(SharedFragment.IsValid());
		INFO("SharedFragment for entity type A should be of expected type");
		CHECK(SharedFragment.GetScriptStruct() == FTestSharedFragment_Int::StaticStruct());
		INFO("SharedFragment's value for entity type A should match the expected value");
		CHECK(SharedFragment.Get<const FTestSharedFragment_Int>().Value == TestIntValueA);
	}

	FConstStructView SharedFragment = GetSharedFragmentView<FSharedStruct, FTestSharedFragment_Int>(EntitiesB[0]);
	INFO("SharedFragment for entity type B should be valid");
	CHECK(SharedFragment.IsValid());
	INFO("SharedFragment for entity type B should be of expected type");
	CHECK(SharedFragment.GetScriptStruct() == FTestSharedFragment_Int::StaticStruct());
	INFO("SharedFragment's value for entity type B should match the expected value");
	CHECK(SharedFragment.Get<const FTestSharedFragment_Int>().Value == TestIntValueB);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::BatchCreateEntitiesConst", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValueA = 1023;
	constexpr int32 TestIntValueB = 63;
	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	const int32 EntitiesToCreateNumA = FMath::FloorToInt(static_cast<float>(EntitiesPerChunk) * 1.2f);
	const int32 EntitiesToCreateNumB = 1;
	constexpr int32 ExpectedNumberOfInitialChunks = 3;
	TArray<FMassEntityHandle> EntitiesA;
	TArray<FMassEntityHandle> EntitiesB;

	CreateEntities<FConstSharedStruct, FTestConstSharedFragment_Int>(EntitiesA, EntitiesToCreateNumA, TestIntValueA);
	CreateEntities<FConstSharedStruct, FTestConstSharedFragment_Int>(EntitiesB, EntitiesToCreateNumB, TestIntValueB);

	FMassArchetypeHandle CommonArchetype = EntityManager->GetArchetypeForEntityUnsafe(EntitiesA[0]);
	INFO("All the entities should end up in the same archetype");
	CHECK(FMassArchetypeHelper::ArchetypeDataFromHandleChecked(CommonArchetype).GetNumEntities() == EntitiesToCreateNumA + EntitiesToCreateNumB);
	INFO("The total number of chunks in the resulting archetype should match expectations");
	CHECK(FMassArchetypeHelper::ArchetypeDataFromHandleChecked(CommonArchetype).GetChunkCount() == ExpectedNumberOfInitialChunks);

	for (FMassEntityHandle EntityHandle : EntitiesA)
	{
		FConstStructView SharedFragment = GetSharedFragmentView<FConstSharedStruct, FTestConstSharedFragment_Int>(EntityHandle);
		INFO("SharedFragment for entity type A should be valid");
		CHECK(SharedFragment.IsValid());
		INFO("SharedFragment for entity type A should be of expected type");
		CHECK(SharedFragment.GetScriptStruct() == FTestConstSharedFragment_Int::StaticStruct());
		INFO("SharedFragment's value for entity type A should match the expected value");
		CHECK(SharedFragment.Get<const FTestConstSharedFragment_Int>().Value == TestIntValueA);
	}

	FConstStructView SharedFragment = GetSharedFragmentView<FConstSharedStruct, FTestConstSharedFragment_Int>(EntitiesB[0]);
	INFO("SharedFragment for entity type B should be valid");
	CHECK(SharedFragment.IsValid());
	INFO("SharedFragment for entity type B should be of expected type");
	CHECK(SharedFragment.GetScriptStruct() == FTestConstSharedFragment_Int::StaticStruct());
	INFO("SharedFragment's value for entity type B should match the expected value");
	CHECK(SharedFragment.Get<const FTestConstSharedFragment_Int>().Value == TestIntValueB);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::CreateEntityFromFragmentList", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);
	constexpr int32 SharedIntValue = 17;
	constexpr int32 ConstSharedIntValue = 29;

	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(EntityManager->GetOrCreateSharedFragment(FTestSharedFragment_Int(SharedIntValue)));
	SharedValues.Add(EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(ConstSharedIntValue)));
	SharedValues.Sort();

	const FMassEntityHandle Entity = EntityManager->CreateEntity({ FInstancedStruct::Make(FTestFragment_Int()) }, SharedValues);
	{
		INFO("The entity is expected to be created");
		// GetArchetypeComposition asserts (DO_CHECK) on the invalid handle GetArchetypeForEntity returns for an entity that was not built
		REQUIRE(EntityManager->IsEntityBuilt(Entity));
	}

	const FMassArchetypeCompositionDescriptor Composition = EntityManager->GetArchetypeComposition(EntityManager->GetArchetypeForEntity(Entity));
	{
		INFO("The entity's archetype is expected to contain the given shared fragment type");
		CHECK(Composition.Contains<FTestSharedFragment_Int>());
	}
	{
		INFO("The entity's archetype is expected to contain the given const shared fragment type");
		CHECK(Composition.Contains<FTestConstSharedFragment_Int>());
	}

	FMassEntityQuery Query(EntityManager.ToSharedRef());
	Query.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);
	Query.AddSharedRequirement<FTestSharedFragment_Int>(EMassFragmentAccess::ReadOnly);
	Query.AddConstSharedRequirement<FTestConstSharedFragment_Int>();
	int32 NumVisited = 0;
	int32 VisitedSharedIntValue = 0;
	int32 VisitedConstSharedIntValue = 0;
	FMassExecutionContext ExecContext(*EntityManager.Get());
	Query.ForEachEntityChunk(ExecContext, [&NumVisited, &VisitedSharedIntValue, &VisitedConstSharedIntValue](FMassExecutionContext& Context)
		{
			NumVisited += Context.GetNumEntities();
			VisitedSharedIntValue = Context.GetSharedFragment<FTestSharedFragment_Int>().Value;
			VisitedConstSharedIntValue = Context.GetConstSharedFragment<FTestConstSharedFragment_Int>().Value;
		});
	{
		INFO("A query requiring the shared fragments is expected to visit the entity");
		CHECK(NumVisited == 1);
	}
	{
		INFO("The visited shared fragment is expected to hold the given value");
		CHECK(VisitedSharedIntValue == SharedIntValue);
	}
	{
		INFO("The visited const shared fragment is expected to hold the given value");
		CHECK(VisitedConstSharedIntValue == ConstSharedIntValue);
	}
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::ConstSharedFragments::AddToEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;
	const FTestConstSharedFragment_Int FragmentInstance(TestIntValue);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	const FTestConstSharedFragment_Int* EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("Initially the entity is not expected to have the shared fragment");
	CHECK(EntitySharedFragment == nullptr);

	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("shared struct requires to be registered first")));
		const FConstSharedStruct UnregisteredSharedFragmentInstance = FConstSharedStruct::Make(FragmentInstance);
		INFO("Adding unregistered const shared fragment struct should fail");
		CHECK_FALSE(EntityManager->AddConstSharedFragmentToEntity(EntityHandle, UnregisteredSharedFragmentInstance));
		INFO("The refusal is reported once");
		CHECK(EnsureScope.GetCount() == 1);
	}

	{
		const FConstSharedStruct& RegisteredSharedFragmentInstance = EntityManager->GetOrCreateConstSharedFragment(FragmentInstance);
		const bool bSuccessfullyAddedConstSharedFragment = EntityManager->AddConstSharedFragmentToEntity(EntityHandle, RegisteredSharedFragmentInstance);
		INFO("Adding registered const shared fragment struct should succeed");
		CHECK(bSuccessfullyAddedConstSharedFragment);
	}

	EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("The entity is expected to have the shared fragment after the operation");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("The shared fragment is expected to store the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);
	INFO("The entity's new archetype is not the same as the original one");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) != FloatsArchetype);

	// At this point the entity already has a shared fragment of this type; adding the same type with a
	// different value is expected to fail with an ensure.
	{
		constexpr int32 DifferentTestIntValue = TestIntValue + 1;
		const FTestConstSharedFragment_Int DifferentFragmentInstance(DifferentTestIntValue);
		const FConstSharedStruct DifferentConstSharedFragmentInstance = EntityManager->GetOrCreateConstSharedFragment(DifferentFragmentInstance);

		FEnsureScope EnsureScope("Changing shared fragment value of entities is not supported");
		// The rejected change-value attempt also logs a LogMass Warning
		FExpectMassWarnings ExpectedChangeValueWarnings;
		const bool bSuccessfullyAddedConstSharedFragment = EntityManager->AddConstSharedFragmentToEntity(EntityHandle, DifferentConstSharedFragmentInstance);
		INFO("Adding existing const shared fragment type should fail");
		CHECK_FALSE(bSuccessfullyAddedConstSharedFragment);
	}
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::AddToEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;
	const FTestSharedFragment_Int FragmentInstance(TestIntValue);
	const FSharedStruct SharedFragmentInstance = EntityManager->GetOrCreateSharedFragment(FragmentInstance);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	const FTestSharedFragment_Int* EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("Initially the entity is not expected to have the shared fragment");
	CHECK(EntitySharedFragment == nullptr);

	EntityManager->AddSharedFragmentToEntity(EntityHandle, SharedFragmentInstance);

	EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("The entity is expected to have the shared fragment after the operation");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("The shared fragment is expected to store the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);

	// At this point the entity already has a shared fragment of this type; adding the same type with a
	// different value is expected to fail with an ensure.
	{
		constexpr int32 DifferentTestIntValue = TestIntValue + 1;
		const FTestSharedFragment_Int DifferentFragmentInstance(DifferentTestIntValue);
		const FSharedStruct DifferentSharedFragmentInstance = EntityManager->GetOrCreateSharedFragment(DifferentFragmentInstance);

		FEnsureScope EnsureScope("Changing shared fragment value of entities is not supported");
		// The rejected change-value attempt also logs a LogMass Warning
		FExpectMassWarnings ExpectedChangeValueWarnings;
		const bool bSuccessfullyAddedSharedFragment = EntityManager->AddSharedFragmentToEntity(EntityHandle, DifferentSharedFragmentInstance);
		INFO("Adding existing shared fragment type should fail");
		CHECK_FALSE(bSuccessfullyAddedSharedFragment);
	}
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::AddUnregisteredToEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("shared struct requires to be registered first")));
	const FSharedStruct UnregisteredSharedFragmentInstance = FSharedStruct::Make<FTestSharedFragment_Int>(1023);
	INFO("Adding a shared fragment struct of a type the manager never created should fail");
	CHECK_FALSE(EntityManager->AddSharedFragmentToEntity(EntityHandle, UnregisteredSharedFragmentInstance));
	INFO("The refusal is reported once");
	CHECK(EnsureScope.GetCount() == 1);
	INFO("The entity is not expected to have the shared fragment after the refused add");
	CHECK(EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle) == nullptr);
	INFO("The refused add is expected to leave the entity in its archetype");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::ConstSharedFragments::SwapUnregisteredForEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("shared struct requires to be registered first")));
	const FConstSharedStruct UnregisteredSharedFragmentInstance = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(1023);
	INFO("Swapping in a const shared fragment struct of a type the manager never created should fail");
	CHECK_FALSE(EntityManager->SwapConstSharedFragmentForEntity(EntityHandle, UnregisteredSharedFragmentInstance));
	INFO("The refusal is reported once");
	CHECK(EnsureScope.GetCount() == 1);
	INFO("The entity is not expected to have the const shared fragment after the refused swap");
	CHECK(EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle) == nullptr);
	INFO("The refused swap is expected to leave the entity in its archetype");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::ConstSharedFragments::RemoveFromEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;
	const FTestConstSharedFragment_Int FragmentInstance(TestIntValue);
	const FConstSharedStruct SharedFragmentInstance = EntityManager->GetOrCreateConstSharedFragment(FragmentInstance);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	const FTestConstSharedFragment_Int* EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("Initially the entity is not expected to have the shared fragment");
	CHECK(EntitySharedFragment == nullptr);

	INFO("Attempt to remove shared fragment from entity that doesn't have shared fragment should return false and do nothing");
	CHECK_FALSE(EntityManager->RemoveConstSharedFragmentFromEntity(EntityHandle, FTestConstSharedFragment_Int::StaticStruct()));

	INFO("Adding shared fragment to entity should succeed");
	CHECK(EntityManager->AddConstSharedFragmentToEntity(EntityHandle, SharedFragmentInstance));

	EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("The entity is expected to have the shared fragment after the operation");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("The shared fragment is expected to store the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);

	INFO("Removing shared fragment from entity that has the shared fragment should succeed");
	CHECK(EntityManager->RemoveConstSharedFragmentFromEntity(EntityHandle, FTestConstSharedFragment_Int::StaticStruct()));

	EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("The entity is not expected to have the shared fragment after the operation");
	CHECK(EntitySharedFragment == nullptr);

	INFO("The entity's new archetype is the same as the initial one");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::RemoveFromEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;
	const FTestSharedFragment_Int FragmentInstance(TestIntValue);
	const FSharedStruct SharedFragmentInstance = EntityManager->GetOrCreateSharedFragment(FragmentInstance);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	const FTestSharedFragment_Int* EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("Initially the entity is not expected to have the shared fragment");
	CHECK(EntitySharedFragment == nullptr);

	INFO("Attempt to remove shared fragment from entity that doesn't have shared fragment should return false and do nothing");
	CHECK_FALSE(EntityManager->RemoveSharedFragmentFromEntity(EntityHandle, FTestSharedFragment_Int::StaticStruct()));

	INFO("Adding shared fragment to entity should succeed");
	CHECK(EntityManager->AddSharedFragmentToEntity(EntityHandle, SharedFragmentInstance));

	EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("The entity is expected to have the shared fragment after the operation");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("The shared fragment is expected to store the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);

	INFO("Removing shared fragment from entity that has the shared fragment should succeed");
	CHECK(EntityManager->RemoveSharedFragmentFromEntity(EntityHandle, FTestSharedFragment_Int::StaticStruct()));

	EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("The entity is not expected to have the shared fragment after the operation");
	CHECK(EntitySharedFragment == nullptr);

	INFO("The entity's new archetype is the same as the initial one");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::BatchAddToEntity", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;

	const FMassArchetypeHandle InitialArchetype = FloatsArchetype;
	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(InitialArchetype).GetNumEntitiesPerChunk();
	const int32 EntitiesToCreateNum = FMath::FloorToInt(static_cast<float>(EntitiesPerChunk) * 2.2f);
	const int32 EntitiesToMoveNum = FMath::FloorToInt(static_cast<float>(EntitiesPerChunk) * 1.2f);

	TArray<FMassEntityHandle> CreatedEntityHandles;

	EntityManager->BatchCreateEntities(InitialArchetype, EntitiesToCreateNum, CreatedEntityHandles);

	TArray<FMassEntityHandle> EntitiesToMove = CreatedEntityHandles;
	Algo::RandomShuffle(EntitiesToMove);
	TConstArrayView<FMassEntityHandle> EntitiesMoved = MakeArrayView(EntitiesToMove.GetData(), EntitiesToMoveNum);
	FMassArchetypeEntityCollection EntityCollection(InitialArchetype, EntitiesMoved, FMassArchetypeEntityCollection::EDuplicatesHandling::NoDuplicates);

	FMassArchetypeSharedFragmentValues SharedValues;
	FConstSharedStruct ConstSharedFragment = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue);
	SharedValues.Add(ConstSharedFragment);
	EntityManager->BatchAddSharedFragmentsForEntities(MakeArrayView(&EntityCollection, 1), SharedValues);

	const FMassArchetypeHandle TargetArchetype = EntityManager->GetArchetypeForEntityUnsafe(EntitiesToMove[0]);
	const int32 EntitiesMovedNum = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(TargetArchetype).GetNumEntities();
	INFO("Number of entities moved needs to match expectations");
	CHECK(EntitiesMovedNum == EntitiesToMoveNum);
	for (const FMassEntityHandle& EntityHandle : EntitiesMoved)
	{
		FTestConstSharedFragment_Int* SharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
		INFO("Every entity moved needs to have a valid shared fragment");
		REQUIRE(SharedFragmentInstance != nullptr);
		INFO("The shared fragment's value needs to match expectations");
		CHECK(SharedFragmentInstance->Value == TestIntValue);
	}
}

// Tests that an entity's shared fragment values are preserved (not dropped) when
// RemoveFragmentListFromEntity triggers an archetype change.
TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::RemoveFragmentList::PreservesSharedFragmentValues", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 42;
	const FTestSharedFragment_Int FragmentInstance(TestIntValue);
	const FSharedStruct SharedFragmentInstance = EntityManager->GetOrCreateSharedFragment(FragmentInstance);

	// Start with an entity that has a float fragment (FloatsArchetype)
	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	// Add a shared fragment - entity now lives in a new archetype: {float, SharedInt}
	INFO("Adding shared fragment should succeed");
	CHECK(EntityManager->AddSharedFragmentToEntity(EntityHandle, SharedFragmentInstance));

	const FTestSharedFragment_Int* EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("Entity should have the shared fragment before the remove");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("Shared fragment should hold the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);

	// Remove the regular float fragment via RemoveFragmentListFromEntity - triggers an archetype change to {SharedInt}
	const UScriptStruct* FragmentsToRemove[] = { FTestFragment_Float::StaticStruct() };
	EntityManager->RemoveFragmentListFromEntity(EntityHandle, MakeArrayView(FragmentsToRemove));

	// Shared fragment must survive the archetype move
	EntitySharedFragment = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Int>(EntityHandle);
	INFO("Entity should still have the shared fragment after removing the regular fragment");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("Shared fragment value should be unchanged after the archetype move");
	CHECK(EntitySharedFragment->Value == TestIntValue);
}

// Tests the typed template overload RemoveConstSharedFragmentFromEntity<T>().
TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::ConstSharedFragments::RemoveFromEntity::Typed", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 77;
	const FTestConstSharedFragment_Int FragmentInstance(TestIntValue);
	const FConstSharedStruct SharedFragmentInstance = EntityManager->GetOrCreateConstSharedFragment(FragmentInstance);

	const FMassEntityHandle EntityHandle = EntityManager->CreateEntity(FloatsArchetype);

	INFO("Adding const shared fragment should succeed");
	CHECK(EntityManager->AddConstSharedFragmentToEntity(EntityHandle, SharedFragmentInstance));

	const FTestConstSharedFragment_Int* EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("Entity should have the const shared fragment");
	REQUIRE(EntitySharedFragment != nullptr);
	INFO("Const shared fragment should hold the configured value");
	CHECK(EntitySharedFragment->Value == TestIntValue);

	// Use the typed template overload (the new API being tested)
	INFO("Typed RemoveConstSharedFragmentFromEntity<T>() should succeed");
	CHECK(EntityManager->RemoveConstSharedFragmentFromEntity<FTestConstSharedFragment_Int>(EntityHandle));

	EntitySharedFragment = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(EntityHandle);
	INFO("Entity should no longer have the const shared fragment after typed removal");
	CHECK(EntitySharedFragment == nullptr);

	INFO("Entity's archetype should be back to the initial one");
	CHECK(EntityManager->GetArchetypeForEntity(EntityHandle) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::BatchSetAttempt", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 1023;
	constexpr int32 OtherTestIntValue = TestIntValue + 1;

	const int32 EntitiesPerChunk = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(FloatsArchetype).GetNumEntitiesPerChunk();
	const int32 EntitiesToCreateNum = FMath::FloorToInt(static_cast<float>(EntitiesPerChunk) * 2.2f);

	TArray<FMassEntityHandle> CreatedEntityHandles;
	FMassArchetypeSharedFragmentValues SharedIntValues;
	FConstSharedStruct ConstSharedFragment = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue);
	SharedIntValues.Add(ConstSharedFragment);

	TSharedRef<UE::Mass::ObserverManager::FCreationContext> CreationContext = EntityManager->BatchCreateEntities(FloatsArchetype, SharedIntValues, EntitiesToCreateNum, CreatedEntityHandles);
	const FMassArchetypeHandle ResultingArchetype = CreationContext->GetEntityCollections(*EntityManager.Get())[0].GetArchetype();

	FMassArchetypeEntityCollection EntityCollection(ResultingArchetype, CreatedEntityHandles, FMassArchetypeEntityCollection::EDuplicatesHandling::NoDuplicates);

	// Attempting to set shared fragment values without an archetype change is a no-op, guarded by a
	// `testableEnsureMsgf`. FEnsureScope absorbs the ensure so it neither crashes nor breaks an attached
	// debugger. We verify the no-op behaviourally (value unchanged) rather than asserting the ensure count:
	// ensureMsgf is one-shot per callsite, so a count assertion would be order-dependent under Catch2's
	// randomized test execution.
	{
		FEnsureScope EnsureScope;
		// The rejected set attempt also logs a LogMass Warning alongside the absorbed ensure
		FExpectMassWarnings ExpectedSetValueWarnings;
		EntityManager->BatchAddSharedFragmentsForEntities(MakeArrayView(&EntityCollection, 1), SharedIntValues);
	}
	{
		FMassArchetypeSharedFragmentValues DifferentSharedIntValues;
		FConstSharedStruct OtherConstSharedFragment = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(OtherTestIntValue);
		DifferentSharedIntValues.Add(OtherConstSharedFragment);

		FEnsureScope EnsureScope;
		// The rejected set attempt also logs a LogMass Warning alongside the absorbed ensure
		FExpectMassWarnings ExpectedSetValueWarnings;
		EntityManager->BatchAddSharedFragmentsForEntities(MakeArrayView(&EntityCollection, 1), DifferentSharedIntValues);
	}

	const FTestConstSharedFragment_Int* StoredValue = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(CreatedEntityHandles[0]);
	INFO("The rejected set operations must leave the original shared fragment value unchanged");
	REQUIRE(StoredValue != nullptr);
	CHECK(StoredValue->Value == TestIntValue);
}

// DISABLED in LLT: BatchAddSharedFragmentsForEntities guards archetype-less entities with a
// `testableCheckfReturn` (MassEntityManager.cpp) that runs a real checkf with no recovery branch when
// TestsInProgress==0, crashing the call. FEnsureScope cannot absorb a check. Stays in the automation suite.
DISABLED_TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::BatchAddToEmpty", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 NumToReserve = 32;

	FMassArchetypeSharedFragmentValues SharedIntValues;
	FSharedStruct SharedFragment = FSharedStruct::Make<FTestSharedFragment_Int>();
	SharedIntValues.Add(SharedFragment);

	TArray<FMassEntityHandle> ReservedEntityHandles;
	EntityManager->BatchReserveEntities(NumToReserve, ReservedEntityHandles);

	FMassArchetypeEntityCollection EntityCollection(FMassArchetypeHandle(), ReservedEntityHandles, FMassArchetypeEntityCollection::EDuplicatesHandling::NoDuplicates);
	// Attempting to add the values before the entities are created is not a valid operation.
	{
		FEnsureScope EnsureScope("Adding shared fragments to archetype-less entities is not supported");
		EntityManager->BatchAddSharedFragmentsForEntities(MakeArrayView(&EntityCollection, 1), SharedIntValues);
		INFO("Adding shared fragments to archetype-less entities should ensure");
		CHECK(EnsureScope.GetCount() > 0);
	}
}

TEST_CASE_METHOD(FMassLLTSharedFragmentFixture, "Mass::SharedFragments::TypeEquivalency", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 TestIntValue = 32;

	FMassArchetypeSharedFragmentValues Values;
	const FMassSharedFragmentBitSet EmptySharedFragmentBitSet;
	const FMassConstSharedFragmentBitSet EmptyConstSharedFragmentBitSet;

	INFO("Empty shared values match type with empty bitset");
	CHECK(HasExactSharedFragmentTypesMatch(Values, EmptySharedFragmentBitSet));
	INFO("Empty const shared values match type with empty const bitset");
	CHECK(HasExactConstSharedFragmentTypesMatch(Values, EmptyConstSharedFragmentBitSet));

	const FMassSharedFragmentBitSet IntSharedFragmentBitSet = FMassSharedFragmentBitSet::GetTypeBitSet<FTestSharedFragment_Int>();
	FMassSharedFragmentBitSet IntFloatSharedFragmentBitSet = IntSharedFragmentBitSet;
	IntFloatSharedFragmentBitSet.Add<FTestSharedFragment_Float>();
	Values.Add(FSharedStruct::Make<FTestSharedFragment_Int>(TestIntValue));
	INFO("Single shared value type matches expected bitset");
	CHECK(HasExactSharedFragmentTypesMatch(Values, IntSharedFragmentBitSet));
	INFO("Single shared value type doesn't match two-type bitset");
	CHECK_FALSE(HasExactSharedFragmentTypesMatch(Values, IntFloatSharedFragmentBitSet));
	INFO("Single shared value type doesn't match empty");
	CHECK_FALSE(HasExactSharedFragmentTypesMatch(Values, EmptySharedFragmentBitSet));

	const FMassConstSharedFragmentBitSet IntConstSharedFragmentBitSet = FMassConstSharedFragmentBitSet::GetTypeBitSet<FTestConstSharedFragment_Int>();
	FMassConstSharedFragmentBitSet IntFloatConstSharedFragmentBitSet = IntConstSharedFragmentBitSet;
	IntFloatConstSharedFragmentBitSet.Add<FTestConstSharedFragment_Float>();
	Values.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(TestIntValue));
	INFO("Single const shared value type matches expected bitset");
	CHECK(HasExactConstSharedFragmentTypesMatch(Values, IntConstSharedFragmentBitSet));
	INFO("Single const shared value type doesn't match two-type bitset");
	CHECK_FALSE(HasExactConstSharedFragmentTypesMatch(Values, IntFloatConstSharedFragmentBitSet));
	INFO("Single const shared value type doesn't match empty");
	CHECK_FALSE(HasExactConstSharedFragmentTypesMatch(Values, EmptyConstSharedFragmentBitSet));

	Values.Remove(IntSharedFragmentBitSet);
	INFO("Emptied shared values match type with empty bitset");
	CHECK(HasExactSharedFragmentTypesMatch(Values, EmptySharedFragmentBitSet));
	Values.Remove(IntConstSharedFragmentBitSet);
	INFO("Emptied const shared values match type with empty const bitset");
	CHECK(HasExactConstSharedFragmentTypesMatch(Values, EmptyConstSharedFragmentBitSet));
}

//-----------------------------------------------------------------------------
// GetOrCreate Tests
//-----------------------------------------------------------------------------

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::WithArgs", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 ConstIntValueOne = 1;
	constexpr int32 ConstIntValueTwo = 2;

	const FSharedStruct SharedFragment1 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(/*Args*/ConstIntValueOne);
	const FSharedStruct SharedFragment2 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(/*Args*/ConstIntValueOne);
	const FSharedStruct SharedFragment3 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(/*Args*/ConstIntValueTwo);

	INFO("Shared fragments created for same struct type using same constructor value should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateSharedFragment");
	CHECK(SharedFragment1.Get<FTestSharedFragment_Int>().Value == ConstIntValueOne);

	INFO("Shared fragments created for same struct type using different constructor values should not share memory");
	CHECK(SharedFragment1 != SharedFragment3);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateSharedFragment");
	CHECK(SharedFragment3.Get<FTestSharedFragment_Int>().Value == ConstIntValueTwo);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::WithStruct", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 ConstIntValueOne = 1;
	constexpr int32 ConstIntValueTwo = 2;

	const FTestSharedFragment_Int TestSharedFragment_Int1(ConstIntValueOne);
	const FTestSharedFragment_Int TestSharedFragment_Int2(ConstIntValueOne);
	const FTestSharedFragment_Int TestSharedFragment_Int3(ConstIntValueTwo);
	const FSharedStruct SharedFragment1 = EntityManager->GetOrCreateSharedFragment(TestSharedFragment_Int1);
	const FSharedStruct SharedFragment2 = EntityManager->GetOrCreateSharedFragment(TestSharedFragment_Int2);
	const FSharedStruct SharedFragment3 = EntityManager->GetOrCreateSharedFragment(TestSharedFragment_Int3);

	INFO("Shared fragments created for same struct type using same constructor value should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateSharedFragment");
	CHECK(SharedFragment1.Get<FTestSharedFragment_Int>().Value == ConstIntValueOne);

	INFO("Shared fragments created for same struct type using different constructor values should not share memory");
	CHECK(SharedFragment1 != SharedFragment3);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateSharedFragment");
	CHECK(SharedFragment3.Get<FTestSharedFragment_Int>().Value == ConstIntValueTwo);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::NoArgs", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	const FSharedStruct SharedFragment1 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>();
	const FSharedStruct SharedFragment2 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>();
	const FSharedStruct SharedFragment3 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>();

	INFO("Shared fragments created for same struct type using default constructor should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Shared fragments created for same struct type using default constructor should share memory");
	CHECK(SharedFragment1 == SharedFragment3);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::WithArray", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	const FSharedStruct SharedFragment1 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Array>(TArray<int32>{ 1, 2, 3 });
	const FSharedStruct SharedFragment2 = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Array>(TArray<int32>{ 1, 2, 3 });
	FTestSharedFragment_Array TestFragment;
	TestFragment.Value = { 1, 2, 3 };
	const FSharedStruct SharedFragment3 = EntityManager->GetOrCreateSharedFragment(TestFragment);

	INFO("Shared fragments created for same struct type using same TArray contents should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Shared fragments created for same struct type using same TArray contents should share memory");
	CHECK(SharedFragment1 == SharedFragment3);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::ConstNoArgs", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	const FConstSharedStruct SharedFragment1 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>();
	const FConstSharedStruct SharedFragment2 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>();
	const FConstSharedStruct SharedFragment3 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>();

	INFO("Shared fragments created for same struct type using default constructor should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Shared fragments created for same struct type using default constructor should share memory");
	CHECK(SharedFragment1 == SharedFragment3);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::ConstWithArgs", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 ConstIntValueOne = 1;
	constexpr int32 ConstIntValueTwo = 2;

	const FConstSharedStruct SharedFragment1 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(/*Args*/ConstIntValueOne);
	const FConstSharedStruct SharedFragment2 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(/*Args*/ConstIntValueOne);
	const FConstSharedStruct SharedFragment3 = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(/*Args*/ConstIntValueTwo);

	INFO("Shared fragments created for same struct type using same constructor value should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateConstSharedFragment");
	CHECK(SharedFragment1.Get<const FTestConstSharedFragment_Int>().Value == ConstIntValueOne);

	INFO("Shared fragments created for same struct type using different constructor values should not share memory");
	CHECK(SharedFragment1 != SharedFragment3);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateConstSharedFragment");
	CHECK(SharedFragment3.Get<const FTestConstSharedFragment_Int>().Value == ConstIntValueTwo);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::ConstWithStruct", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	constexpr int32 ConstIntValueOne = 1;
	constexpr int32 ConstIntValueTwo = 2;

	const FTestConstSharedFragment_Int TestSharedFragment_Int1(ConstIntValueOne);
	const FTestConstSharedFragment_Int TestSharedFragment_Int2(ConstIntValueOne);
	const FTestConstSharedFragment_Int TestSharedFragment_Int3(ConstIntValueTwo);
	const FConstSharedStruct SharedFragment1 = EntityManager->GetOrCreateConstSharedFragment(TestSharedFragment_Int1);
	const FConstSharedStruct SharedFragment2 = EntityManager->GetOrCreateConstSharedFragment(TestSharedFragment_Int2);
	const FConstSharedStruct SharedFragment3 = EntityManager->GetOrCreateConstSharedFragment(TestSharedFragment_Int3);

	INFO("Shared fragments created for same struct type using same constructor value should share memory");
	CHECK(SharedFragment1 == SharedFragment2);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateConstSharedFragment");
	CHECK(SharedFragment1.Get<const FTestConstSharedFragment_Int>().Value == ConstIntValueOne);

	INFO("Shared fragments created for same struct type using different constructor values should not share memory");
	CHECK(SharedFragment1 != SharedFragment3);
	INFO("Value in shared struct should be the same as the argument provided to GetOrCreateConstSharedFragment");
	CHECK(SharedFragment3.Get<const FTestConstSharedFragment_Int>().Value == ConstIntValueTwo);
}

// Repro for UE-371947: GetStructInstanceCrc32 must factor an FInstancedStruct payload into the hash so that
// const shared fragments differing only in that payload do not alias to the same storage.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::ConstWithInstancedStruct", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	FTestConstSharedFragment_Instanced FragmentA;
	FragmentA.Instance.InitializeAs<FTestFragment_Int>(11);

	FTestConstSharedFragment_Instanced FragmentB;
	FragmentB.Instance.InitializeAs<FTestFragment_Int>(11);

	FTestConstSharedFragment_Instanced FragmentC;
	FragmentC.Instance.InitializeAs<FTestFragment_Int>(22);

	// Sanity check: the CRC helper used internally by GetOrCreateConstSharedFragment must
	// distinguish payloads that differ only in their FInstancedStruct member.
	const uint32 HashA = UE::StructUtils::GetStructInstanceCrc32(FConstStructView::Make(FragmentA));
	const uint32 HashC = UE::StructUtils::GetStructInstanceCrc32(FConstStructView::Make(FragmentC));
	INFO("CRC hash must differ when the FInstancedStruct payload differs");
	CHECK(HashA != HashC);

	const FConstSharedStruct SharedFragmentA = EntityManager->GetOrCreateConstSharedFragment(FragmentA);
	const FConstSharedStruct SharedFragmentB = EntityManager->GetOrCreateConstSharedFragment(FragmentB);
	const FConstSharedStruct SharedFragmentC = EntityManager->GetOrCreateConstSharedFragment(FragmentC);

	INFO("Fragments with identical FInstancedStruct payloads should share storage");
	CHECK(SharedFragmentA == SharedFragmentB);
	INFO("Fragments with different FInstancedStruct payloads must NOT share storage");
	CHECK(SharedFragmentA != SharedFragmentC);

	// And the retrieved values must match what was put in (they get aliased on the bug).
	const FTestConstSharedFragment_Instanced& StoredA = SharedFragmentA.Get<const FTestConstSharedFragment_Instanced>();
	const FTestConstSharedFragment_Instanced& StoredC = SharedFragmentC.Get<const FTestConstSharedFragment_Instanced>();
	INFO("Stored fragment A should retain its FInstancedStruct payload");
	REQUIRE(StoredA.Instance.GetPtr<const FTestFragment_Int>() != nullptr);
	INFO("Stored fragment C should retain its FInstancedStruct payload");
	REQUIRE(StoredC.Instance.GetPtr<const FTestFragment_Int>() != nullptr);
	INFO("Stored fragment A should preserve the original int value");
	CHECK(StoredA.Instance.Get<const FTestFragment_Int>().Value == 11);
	INFO("Stored fragment C should preserve the original int value");
	CHECK(StoredC.Instance.Get<const FTestFragment_Int>().Value == 22);
}

// Licensee-reported reproducer: GetOrCreateSharedFragment on a (non-const) shared fragment whose only
// UPROPERTY is a TInstancedStruct<> must not crash in the CRC/serialize path, and must alias / distinguish
// correctly across initialized vs uninitialized payloads.
TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragments::GetOrCreate::WithTypedInstancedStruct", "[Mass][SharedFragments]")
{
	REQUIRE(EntityManager);

	// Match the licensee's reproducer: empty payload, default-initialized via InitializeAs.
	FTestSharedFragment_TypedInstanced TestFragment;
	TestFragment.Struct.InitializeAs<FTestStruct_Empty>();

	// 1. CRC computation must not crash and must succeed for the empty-payload case.
	const uint32 Hash = UE::StructUtils::GetStructInstanceCrc32(FConstStructView::Make(TestFragment));

	// 2. GetOrCreateSharedFragment (non-const overload, with-instance form) must not crash.
	const FSharedStruct SharedFragment = EntityManager->GetOrCreateSharedFragment(TestFragment);
	INFO("GetOrCreateSharedFragment must return a valid FSharedStruct for a fragment with a TInstancedStruct<> member");
	CHECK(SharedFragment.IsValid());

	// 3. A second call with an identically-initialized fragment must alias to the same storage.
	FTestSharedFragment_TypedInstanced TestFragment2;
	TestFragment2.Struct.InitializeAs<FTestStruct_Empty>();
	const uint32 Hash2 = UE::StructUtils::GetStructInstanceCrc32(FConstStructView::Make(TestFragment2));
	INFO("Identical TInstancedStruct payloads must produce the same CRC");
	CHECK(Hash == Hash2);

	const FSharedStruct SharedFragment2 = EntityManager->GetOrCreateSharedFragment(TestFragment2);
	INFO("Identical fragments must share storage");
	CHECK(SharedFragment == SharedFragment2);

	// 4. A fragment with an *uninitialized* TInstancedStruct must also work and must not alias to the
	//    initialized one (different payload type => different hash).
	FTestSharedFragment_TypedInstanced TestFragmentEmpty;
	const uint32 HashEmpty = UE::StructUtils::GetStructInstanceCrc32(FConstStructView::Make(TestFragmentEmpty));
	INFO("Uninitialized TInstancedStruct must hash differently than an initialized one");
	CHECK(Hash != HashEmpty);

	const FSharedStruct SharedFragmentEmpty = EntityManager->GetOrCreateSharedFragment(TestFragmentEmpty);
	INFO("GetOrCreateSharedFragment must succeed for an uninitialized TInstancedStruct member");
	CHECK(SharedFragmentEmpty.IsValid());
	INFO("Fragments with different TInstancedStruct state must not share storage");
	CHECK(SharedFragment != SharedFragmentEmpty);
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
