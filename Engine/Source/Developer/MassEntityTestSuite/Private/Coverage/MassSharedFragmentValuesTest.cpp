// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Mass/EntityManager.h"
#include "MassEntityTestTypes.h"
#include "Mass/ArchetypeCompositionTypes.h"
#include "Mass/TestableEnsures.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test::Coverage
{

struct FSharedValues_Replace : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		CA_ASSUME(EntityManager);

		FMassArchetypeSharedFragmentValues SharedValues;
		const FSharedStruct OriginalShared = FSharedStruct::Make<FTestSharedFragment_Int>(10);
		SharedValues.Add(OriginalShared);

		// Verify original value
		const FTestSharedFragment_Int* Data = SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct()).GetPtr<FTestSharedFragment_Int>();
		AITEST_NOT_NULL("Original shared data accessible", Data);
		AITEST_EQUAL("Original value is 10", Data->Value, 10);

		// Replace with new value
		const FSharedStruct ReplacementShared = FSharedStruct::Make<FTestSharedFragment_Int>(42);
		SharedValues.ReplaceSharedFragments(MakeArrayView(&ReplacementShared, 1));

		// Verify replaced value
		const FTestSharedFragment_Int* ReplacedData = SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct()).GetPtr<FTestSharedFragment_Int>();
		AITEST_NOT_NULL("Replaced shared data accessible", ReplacedData);
		AITEST_EQUAL("Replaced value is 42", ReplacedData->Value, 42);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_Replace, "System.Mass.Coverage.SharedFragmentValues.Replace");

struct FSharedValues_ReplaceKeepsSortedState : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		FMassArchetypeSharedFragmentValues SharedValues;
		SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
		SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(1.f));
		SharedValues.Sort();
		// primes HashCache, so a substitution that fails to invalidate it shows up as a stale hash
		(void)GetTypeHash(SharedValues);

		const FSharedStruct Replacement = FSharedStruct::Make<FTestSharedFragment_Int>(42);
		SharedValues.ReplaceSharedFragments(MakeArrayView(&Replacement, 1));

		AITEST_TRUE("A value substitution leaves the container flagged sorted", SharedValues.IsSorted());

		FMassArchetypeSharedFragmentValues Expected;
		Expected.Add(Replacement);
		Expected.Add(SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()));
		Expected.Sort();
		AITEST_EQUAL("The post-substitution hash matches a freshly built set of the same instances"
			, GetTypeHash(SharedValues), GetTypeHash(Expected));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_ReplaceKeepsSortedState, "System.Mass.Coverage.SharedFragmentValues.ReplaceKeepsSortedState");

struct FSharedValues_HashIgnoresInsertionOrder : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct IntInstance = FSharedStruct::Make<FTestSharedFragment_Int>(7);
		const FSharedStruct FloatInstance = FSharedStruct::Make<FTestSharedFragment_Float>(11.f);
		const FConstSharedStruct ConstIntInstance = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(13);
		const FConstSharedStruct ConstFloatInstance = FConstSharedStruct::Make<FTestConstSharedFragment_Float>(17.f);

		// both containers are populated in opposite relative order, so insertion-order independence is pinned for the const and the non-const sort
		FMassArchetypeSharedFragmentValues ValuesIntFirst;
		ValuesIntFirst.Add(IntInstance);
		ValuesIntFirst.Add(FloatInstance);
		ValuesIntFirst.Add(ConstIntInstance);
		ValuesIntFirst.Add(ConstFloatInstance);

		FMassArchetypeSharedFragmentValues ValuesFloatFirst;
		ValuesFloatFirst.Add(ConstFloatInstance);
		ValuesFloatFirst.Add(ConstIntInstance);
		ValuesFloatFirst.Add(FloatInstance);
		ValuesFloatFirst.Add(IntInstance);

		// copied before any GetTypeHash call so that no cached hash gets carried over
		FMassArchetypeSharedFragmentValues SortedValues = ValuesIntFirst;
		SortedValues.Sort();

		// each of the three unsorted sets is reported once, on its first hash: IsEquivalent compares hashes
		MASS_SCOPED_ENSURE_TEST("hashing an unsorted value set", 3);
		AITEST_EQUAL("An unsorted value set is expected to hash the same as its sorted copy"
			, GetTypeHash(ValuesIntFirst), GetTypeHash(SortedValues));
		AITEST_TRUE("Two unsorted value sets differing only by insertion order are expected to be equivalent"
			, ValuesIntFirst.IsEquivalent(ValuesFloatFirst));

		FMassArchetypeSharedFragmentValues DifferentValues;
		DifferentValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(7));
		DifferentValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(11.f));
		DifferentValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(13));
		DifferentValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(17.f));

		AITEST_FALSE("Unsorted value sets backed by different shared struct instances are not expected to be equivalent"
			, ValuesIntFirst.IsEquivalent(DifferentValues));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_HashIgnoresInsertionOrder, "System.Mass.Coverage.SharedFragmentValues.HashIgnoresInsertionOrder");

struct FSharedValues_RemoveKeepsSortedOrder : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct AllValues[] =
			{
				FSharedStruct::Make<FTestSharedFragment_Int>(3),
				FSharedStruct::Make<FTestSharedFragment_Float>(5.f),
				FSharedStruct::Make<FTestSharedFragment_Array>(),
				FSharedStruct::Make<FTestSharedFragment_ObjectRef>(),
			};
		constexpr int32 NumValues = UE_ARRAY_COUNT(AllValues);

		// iterating RemovedIndex over every type forces at least one non-tail removal, the case a swapping removal would disturb
		for (int32 RemovedIndex = 0; RemovedIndex < NumValues; ++RemovedIndex)
		{
			FMassArchetypeSharedFragmentValues Values;
			FMassArchetypeSharedFragmentValues Expected;
			for (int32 Index = 0; Index < NumValues; ++Index)
			{
				Values.Add(AllValues[Index]);
				if (Index != RemovedIndex)
				{
					Expected.Add(AllValues[Index]);
				}
			}
			Values.Sort();
			Expected.Sort();

			FMassArchetypeSharedFragmentValues ValuesToRemove;
			ValuesToRemove.Add(AllValues[RemovedIndex]);

			const int32 RemovedCount = Values.Remove(ValuesToRemove);
			AITEST_EQUAL("A single fragment type is expected to get removed", RemovedCount, 1);
			AITEST_TRUE("The container is expected to remain sorted after Remove", Values.IsSorted());
			AITEST_EQUAL("Shared fragment count after Remove"
				, Values.GetSharedFragments().Num(), Expected.GetSharedFragments().Num());
			for (int32 Index = 0; Index < Expected.GetSharedFragments().Num(); ++Index)
			{
				AITEST_TRUE("Surviving values follow the canonical sorted order"
					, Values.GetSharedFragments()[Index].GetScriptStruct() == Expected.GetSharedFragments()[Index].GetScriptStruct());
			}
			AITEST_TRUE("Post-Remove contents are expected to be equivalent to a freshly built set of the remaining instances"
				, Values.IsEquivalent(Expected));
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_RemoveKeepsSortedOrder, "System.Mass.Coverage.SharedFragmentValues.RemoveKeepsSortedOrder");

struct FSharedValues_RemoveKeepsRelativeOrder : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct ArrayInstance = FSharedStruct::Make<FTestSharedFragment_Array>();
		const FSharedStruct IntInstance = FSharedStruct::Make<FTestSharedFragment_Int>(3);
		const FSharedStruct FloatInstance = FSharedStruct::Make<FTestSharedFragment_Float>(5.f);

		// never sorted on purpose: Remove keeps the insertion order rather than imposing the canonical one
		FMassArchetypeSharedFragmentValues Values;
		Values.Add(ArrayInstance);
		Values.Add(IntInstance);
		Values.Add(FloatInstance);

		// removing the head is the case where a swapping removal moves the tail forward
		FMassArchetypeSharedFragmentValues HeadToRemove;
		HeadToRemove.Add(ArrayInstance);
		AITEST_EQUAL("A single fragment type is expected to get removed", Values.Remove(HeadToRemove), 1);
		AITEST_FALSE("An unsorted multi-element set stays flagged unsorted", Values.IsSorted());
		AITEST_EQUAL("Two values survive", Values.GetSharedFragments().Num(), 2);
		AITEST_TRUE("The survivors keep their relative order"
			, Values.GetSharedFragments()[0].GetMemory() == IntInstance.GetMemory()
			&& Values.GetSharedFragments()[1].GetMemory() == FloatInstance.GetMemory());

		FMassArchetypeSharedFragmentValues IntToRemove;
		IntToRemove.Add(IntInstance);
		AITEST_EQUAL("A single fragment type is expected to get removed", Values.Remove(IntToRemove), 1);
		AITEST_TRUE("A set reduced to a single element is flagged sorted", Values.IsSorted());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_RemoveKeepsRelativeOrder, "System.Mass.Coverage.SharedFragmentValues.RemoveKeepsRelativeOrder");

struct FSharedValues_AppendKeepsSortedState : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct IntInstance = FSharedStruct::Make<FTestSharedFragment_Int>(1);
		const FSharedStruct FloatInstance = FSharedStruct::Make<FTestSharedFragment_Float>(2.f);
		// two elements: a single-element set counts as sorted whatever happens to it
		auto MakeSortedValues = [&IntInstance, &FloatInstance]()
			{
				FMassArchetypeSharedFragmentValues Values;
				Values.Add(IntInstance);
				Values.Add(FloatInstance);
				Values.Sort();
				return Values;
			};

		{
			FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
			const uint32 HashBefore = GetTypeHash(Values);
			AITEST_EQUAL("Appending an empty set changes nothing", Values.Append(FMassArchetypeSharedFragmentValues()), 0);
			AITEST_TRUE("Appending an empty set leaves the container flagged sorted", Values.IsSorted());
			AITEST_EQUAL("Appending an empty set leaves the hash unchanged", GetTypeHash(Values), HashBefore);
		}
		{
			FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
			// primes HashCache, so a replacement that fails to invalidate it shows up as a stale hash
			(void)GetTypeHash(Values);

			const FSharedStruct Replacement = FSharedStruct::Make<FTestSharedFragment_Int>(42);
			FMassArchetypeSharedFragmentValues Replacements;
			Replacements.Add(Replacement);
			AITEST_EQUAL("The stored value of the type gets replaced", Values.Append(Replacements), 1);
			AITEST_TRUE("A replace-only Append leaves the container flagged sorted", Values.IsSorted());

			FMassArchetypeSharedFragmentValues Expected;
			Expected.Add(Replacement);
			Expected.Add(FloatInstance);
			Expected.Sort();
			AITEST_EQUAL("The post-replacement hash matches a freshly built set of the same instances"
				, GetTypeHash(Values), GetTypeHash(Expected));
		}
		{
			// never sorted on purpose: keeping the order must not be mistaken for establishing it
			FMassArchetypeSharedFragmentValues Values;
			Values.Add(IntInstance);
			Values.Add(FloatInstance);

			FMassArchetypeSharedFragmentValues Replacements;
			Replacements.Add(FSharedStruct::Make<FTestSharedFragment_Int>(42));
			AITEST_EQUAL("The stored value of the type gets replaced", Values.Append(Replacements), 1);
			AITEST_FALSE("A replace-only Append leaves an unsorted container flagged unsorted", Values.IsSorted());
		}
		{
			FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
			FMassArchetypeSharedFragmentValues ConflictingValues;
			ConflictingValues.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(23));

			MASS_SCOPED_ENSURE_TEST("already stored as a NON-CONST shared struct", 1);
			AITEST_EQUAL("A skipped role change appends nothing", Values.Append(ConflictingValues), 0);
			AITEST_TRUE("An Append that skipped every candidate leaves the container flagged sorted", Values.IsSorted());
		}
		{
			FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
			FMassArchetypeSharedFragmentValues NewType;
			NewType.Add(FSharedStruct::Make<FTestSharedFragment_Array>());
			AITEST_EQUAL("The new type gets stored", Values.Append(NewType), 1);
			AITEST_FALSE("Storing a new type in a multi-element set flags it unsorted", Values.IsSorted());
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_AppendKeepsSortedState, "System.Mass.Coverage.SharedFragmentValues.AppendKeepsSortedState");

struct FSharedValues_AppendRoleCollision : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		constexpr int32 OriginalValue = 17;
		constexpr int32 ConflictingValue = 23;

		// the two guard messages differ by their role-specific substring: FAutomationTestBase keys expected messages on the pattern string alone
		{
			FMassArchetypeSharedFragmentValues Values;
			Values.Add(FSharedStruct::Make<FTestSharedFragment_Int>(OriginalValue));

			FMassArchetypeSharedFragmentValues ConflictingValues;
			ConflictingValues.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(ConflictingValue));

			MASS_SCOPED_ENSURE_TEST("already stored as a NON-CONST shared struct", 1);
			const int32 AppendedCount = Values.Append(ConflictingValues);
			AITEST_EQUAL("No fragments are expected to get appended when the only candidate changes its role", AppendedCount, 0);
			AITEST_EQUAL("The const shared fragments container is expected to remain empty", Values.GetConstSharedFragments().Num(), 0);

			const FSharedStruct StoredStruct = Values.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct());
			const FTestSharedFragment_Int* StoredFragment = StoredStruct.IsValid() ? StoredStruct.GetPtr<FTestSharedFragment_Int>() : nullptr;
			AITEST_NOT_NULL("The originally stored fragment is expected to still be present", StoredFragment);
			AITEST_EQUAL("The originally stored fragment's value is expected to be unchanged", StoredFragment->Value, OriginalValue);
		}
		{
			FMassArchetypeSharedFragmentValues Values;
			Values.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(OriginalValue));

			FMassArchetypeSharedFragmentValues ConflictingValues;
			ConflictingValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(ConflictingValue));

			MASS_SCOPED_ENSURE_TEST("already stored as a CONST shared struct", 1);
			const int32 AppendedCount = Values.Append(ConflictingValues);
			AITEST_EQUAL("No fragments are expected to get appended when the only candidate changes its role", AppendedCount, 0);
			AITEST_EQUAL("The shared fragments container is expected to remain empty", Values.GetSharedFragments().Num(), 0);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_AppendRoleCollision, "System.Mass.Coverage.SharedFragmentValues.AppendRoleCollision");

struct FSharedValues_AppendRepairsBitSetMismatch : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		// each block violates CreateCombined's precondition on purpose: Float joins the composition without a value, so it is in the bitset only
		// each block expects its own type-specific pattern: a shared pattern would let the second block reset the first block's count
		{
			FMassArchetypeSharedFragmentValues Original;
			Original.Add(FSharedStruct::Make<FTestSharedFragment_Int>(17));

			FMassElementBitSet NewComposition;
			NewComposition.Add(FTestSharedFragment_Int::StaticStruct());
			NewComposition.Add(FTestSharedFragment_Float::StaticStruct());
			FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
			AITEST_TRUE("The bitset claims the value-less type", Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));
			AITEST_FALSE("No non-const value is stored for the value-less type"
				, Values.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).IsValid());
			AITEST_FALSE("No const value is stored for the value-less type"
				, Values.GetConstSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).IsValid());

			const FSharedStruct MissingValue = FSharedStruct::Make<FTestSharedFragment_Float>(5.f);
			FMassArchetypeSharedFragmentValues Supplement;
			Supplement.Add(MissingValue);

			MASS_SCOPED_ENSURE_TEST("TestSharedFragment_Float is in the bitset", 1);
			const int32 AppendedCount = Values.Append(Supplement);
			AITEST_EQUAL("The missing value is expected to get stored", AppendedCount, 1);
			AITEST_EQUAL("The repair appends rather than overwriting the stored value", Values.GetSharedFragments().Num(), 2);
			AITEST_TRUE("The stored value is the appended instance, in the non-const container"
				, Values.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).GetMemory() == MissingValue.GetMemory());
			AITEST_EQUAL("The const container is untouched", Values.GetConstSharedFragments().Num(), 0);
			AITEST_FALSE("Storing the repaired value in a now multi-element set flags it unsorted", Values.IsSorted());
		}
		{
			FMassArchetypeSharedFragmentValues Original;
			Original.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(17));

			FMassElementBitSet NewComposition;
			NewComposition.Add(FTestConstSharedFragment_Int::StaticStruct());
			NewComposition.Add(FTestConstSharedFragment_Float::StaticStruct());
			FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
			AITEST_TRUE("The bitset claims the value-less type", Values.ContainsType(FTestConstSharedFragment_Float::StaticStruct()));
			AITEST_FALSE("No non-const value is stored for the value-less type"
				, Values.GetSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).IsValid());
			AITEST_FALSE("No const value is stored for the value-less type"
				, Values.GetConstSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).IsValid());

			const FConstSharedStruct MissingValue = FConstSharedStruct::Make<FTestConstSharedFragment_Float>(5.f);
			FMassArchetypeSharedFragmentValues Supplement;
			Supplement.Add(MissingValue);

			MASS_SCOPED_ENSURE_TEST("TestConstSharedFragment_Float is in the bitset", 1);
			const int32 AppendedCount = Values.Append(Supplement);
			AITEST_EQUAL("The missing value is expected to get stored", AppendedCount, 1);
			AITEST_EQUAL("The repair appends rather than overwriting the stored value", Values.GetConstSharedFragments().Num(), 2);
			AITEST_TRUE("The stored value is the appended instance, in the const container"
				, Values.GetConstSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).GetMemory() == MissingValue.GetMemory());
			AITEST_EQUAL("The non-const container is untouched", Values.GetSharedFragments().Num(), 0);
			AITEST_FALSE("Storing the repaired value in a now multi-element set flags it unsorted", Values.IsSorted());
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_AppendRepairsBitSetMismatch, "System.Mass.Coverage.SharedFragmentValues.AppendRepairsBitSetMismatch");

struct FSharedValues_RemoveClearsValuelessBit : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		// violates CreateCombined's precondition on purpose: Float joins the composition without a value, so it is in the bitset only
		FMassArchetypeSharedFragmentValues Original;
		Original.Add(FSharedStruct::Make<FTestSharedFragment_Int>(17));

		FMassElementBitSet NewComposition;
		NewComposition.Add(FTestSharedFragment_Int::StaticStruct());
		NewComposition.Add(FTestSharedFragment_Float::StaticStruct());
		FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
		AITEST_TRUE("The bitset claims the value-less type", Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));

		FMassElementBitSet ToRemove;
		ToRemove.Add(FTestSharedFragment_Float::StaticStruct());

		MASS_SCOPED_ENSURE_TEST("TestSharedFragment_Float is in the bitset", 1);
		const int32 RemovedCount = Values.Remove(ToRemove);
		AITEST_EQUAL("No value is removed for a type that has none", RemovedCount, 0);
		AITEST_FALSE("The value-less type's bit is cleared", Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));
		AITEST_TRUE("The other type's bit stays", Values.ContainsType(FTestSharedFragment_Int::StaticStruct()));
		AITEST_EQUAL("The other type's value stays", Values.GetSharedFragments().Num(), 1);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_RemoveClearsValuelessBit, "System.Mass.Coverage.SharedFragmentValues.RemoveClearsValuelessBit");

struct FSharedValues_DoesMatchComposition : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		FMassArchetypeSharedFragmentValues SharedValues;
		const FSharedStruct SharedInt = FSharedStruct::Make<FTestSharedFragment_Int>(1);
		SharedValues.Add(SharedInt);
		const FConstSharedStruct ConstSharedInt = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(2);
		SharedValues.Add(ConstSharedInt);

		// Matching composition
		FMassArchetypeCompositionDescriptor MatchingDesc;
		MatchingDesc.Add<FTestSharedFragment_Int>();
		MatchingDesc.Add<FTestConstSharedFragment_Int>();

		AITEST_TRUE("Matches composition with same shared types", SharedValues.DoesMatchComposition(MatchingDesc));

		// Non-matching: missing a type
		FMassArchetypeCompositionDescriptor PartialDesc;
		PartialDesc.Add<FTestSharedFragment_Int>();
		// Missing FTestConstSharedFragment_Int

		AITEST_FALSE("Does not match composition with missing type", SharedValues.DoesMatchComposition(PartialDesc));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_DoesMatchComposition, "System.Mass.Coverage.SharedFragmentValues.DoesMatchComposition");

struct FSharedValues_CreateCombined : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		// Create original shared values with one shared fragment
		FMassArchetypeSharedFragmentValues Original;
		const FConstSharedStruct ConstSharedInt = FConstSharedStruct::Make<FTestConstSharedFragment_Int>(10);
		Original.Add(ConstSharedInt);

		// Modification adds a new shared fragment
		FMassArchetypeSharedFragmentValues Modification;
		const FConstSharedStruct ConstSharedFloat = FConstSharedStruct::Make<FTestConstSharedFragment_Float>(3.14f);
		Modification.Add(ConstSharedFloat);

		// New composition includes both original and new types
		FMassElementBitSet NewComposition;
		NewComposition.Add(FTestConstSharedFragment_Int::StaticStruct());
		NewComposition.Add(FTestConstSharedFragment_Float::StaticStruct());

		FMassArchetypeSharedFragmentValues Combined = FMassArchetypeSharedFragmentValues::CreateCombined(
			Original, NewComposition, &Modification);

		// Verify combined has both fragments
		const FTestConstSharedFragment_Int* IntData = Combined.GetConstSharedFragmentStruct(
			FTestConstSharedFragment_Int::StaticStruct()).GetPtr<FTestConstSharedFragment_Int>();
		AITEST_NOT_NULL("Combined has original const shared int", IntData);
		AITEST_EQUAL("Original value preserved", IntData->Value, 10);

		const FTestConstSharedFragment_Float* FloatData = Combined.GetConstSharedFragmentStruct(
			FTestConstSharedFragment_Float::StaticStruct()).GetPtr<FTestConstSharedFragment_Float>();
		AITEST_NOT_NULL("Combined has added const shared float", FloatData);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_CreateCombined, "System.Mass.Coverage.SharedFragmentValues.CreateCombined");

struct FSharedValues_CreateCombinedRemovalKeepsCanonicalOrder : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FConstSharedStruct AllValues[] =
			{
				FConstSharedStruct::Make<FTestConstSharedFragment_Int>(10),
				FConstSharedStruct::Make<FTestConstSharedFragment_Float>(3.14f),
				FConstSharedStruct::Make<FTestConstSharedFragment_Instanced>(),
			};
		constexpr int32 NumValues = UE_ARRAY_COUNT(AllValues);

		// Removal-only combine (no value modification), the path taken when a batch composition change
		// removes const shared fragments. CreateCombined strips values with RemoveAllSwap directly on the
		// arrays, so the result used to keep a swap-scrambled order (with bSorted still claiming sorted)
		// and the hash cache copied from Original. Chunks keyed that way violate the canonical type order
		// the per-archetype requirement index mapping assumes, misbinding shared fragment views.
		// Removing each type in turn guarantees at least one iteration forces the trailing value into the
		// removal hole regardless of the sort comparator's ordering of the test types.
		for (int32 RemovedIndex = 0; RemovedIndex < NumValues; ++RemovedIndex)
		{
			FMassArchetypeSharedFragmentValues Original;
			for (const FConstSharedStruct& Value : AllValues)
			{
				Original.Add(Value);
			}
			Original.Sort();

			// Prime the hash cache so a stale copy in the combined result is observable.
			const uint32 OriginalHash = GetTypeHash(Original);

			FMassElementBitSet NewComposition;
			FMassArchetypeSharedFragmentValues Expected;
			for (int32 Index = 0; Index < NumValues; ++Index)
			{
				if (Index != RemovedIndex)
				{
					NewComposition.Add(AllValues[Index].GetScriptStruct());
					Expected.Add(AllValues[Index]);
				}
			}
			Expected.Sort();

			const FMassArchetypeSharedFragmentValues Combined = FMassArchetypeSharedFragmentValues::CreateCombined(
				Original, NewComposition, /*SharedFragmentValuesModification*/nullptr);

			AITEST_EQUAL("Combined const shared count", Combined.GetConstSharedFragments().Num(), Expected.GetConstSharedFragments().Num());
			for (int32 Index = 0; Index < Expected.GetConstSharedFragments().Num(); ++Index)
			{
				AITEST_TRUE("Combined value types follow the canonical sorted order"
					, Combined.GetConstSharedFragments()[Index].GetScriptStruct() == Expected.GetConstSharedFragments()[Index].GetScriptStruct());
			}
			AITEST_EQUAL("Combined hash matches an equivalent freshly-built value set", GetTypeHash(Combined), GetTypeHash(Expected));
			AITEST_TRUE("Combined hash is not the stale cached hash of the pre-removal Original", GetTypeHash(Combined) != OriginalHash);
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_CreateCombinedRemovalKeepsCanonicalOrder, "System.Mass.Coverage.SharedFragmentValues.CreateCombinedRemovalKeepsCanonicalOrder");

struct FSharedValues_ResetLeavesSortedState : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		FMassArchetypeSharedFragmentValues SharedValues;
		SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
		SharedValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(3.14f));
		SharedValues.Sort();

		SharedValues.Reset();

		AITEST_TRUE("An emptied value set is sorted", SharedValues.IsSorted());
		// the sorted flag matters beyond hashing: IsSorted() gates the DO_CHECK sortedness check on entity creation
		AITEST_EQUAL("An emptied value set hashes as an empty one"
			, GetTypeHash(SharedValues), GetTypeHash(FMassArchetypeSharedFragmentValues()));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_ResetLeavesSortedState, "System.Mass.Coverage.SharedFragmentValues.ResetLeavesSortedState");

struct FSharedValues_MoveLeavesEmptyHashState : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const auto AddTwoValues = [](FMassArchetypeSharedFragmentValues& Values)
		{
			Values.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
			Values.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(3.14f));
		};
		const uint32 EmptyHash = GetTypeHash(FMassArchetypeSharedFragmentValues());
		{
			FMassArchetypeSharedFragmentValues Source;
			AddTwoValues(Source);
			Source.Sort();
			const uint32 SourceHash = GetTypeHash(Source);
			AITEST_NOT_EQUAL("The populated set's cached hash differs from the empty set's", SourceHash, EmptyHash);

			const FMassArchetypeSharedFragmentValues Target(MoveTemp(Source));
			AITEST_EQUAL("The move-constructed set hashes as the source did", GetTypeHash(Target), SourceHash);
			AITEST_TRUE("Move construction empties the source's bitset", Source.GetBitSet().IsEmpty());
			AITEST_EQUAL("Move construction empties the source's shared values", Source.GetSharedFragments().Num(), 0);
			AITEST_EQUAL("Move construction empties the source's const shared values", Source.GetConstSharedFragments().Num(), 0);
			AITEST_EQUAL("A set emptied by move construction hashes as an empty one", GetTypeHash(Source), EmptyHash);
		}
		{
			FMassArchetypeSharedFragmentValues Source;
			AddTwoValues(Source);
			Source.Sort();
			const uint32 SourceHash = GetTypeHash(Source);
			AITEST_NOT_EQUAL("The populated set's cached hash differs from the empty set's", SourceHash, EmptyHash);

			FMassArchetypeSharedFragmentValues Target;
			Target = MoveTemp(Source);
			AITEST_EQUAL("The move-assigned set hashes as the source did", GetTypeHash(Target), SourceHash);
			AITEST_TRUE("Move assignment empties the source's bitset", Source.GetBitSet().IsEmpty());
			AITEST_EQUAL("Move assignment empties the source's shared values", Source.GetSharedFragments().Num(), 0);
			AITEST_EQUAL("Move assignment empties the source's const shared values", Source.GetConstSharedFragments().Num(), 0);
			AITEST_EQUAL("A set emptied by move assignment hashes as an empty one", GetTypeHash(Source), EmptyHash);
		}
		// two values added without Sort(): a moved-from set that kept the unsorted flag would trip the unsorted-hash ensure when hashed
		{
			FMassArchetypeSharedFragmentValues Source;
			AddTwoValues(Source);
			AITEST_FALSE("Two values added without Sort() are flagged unsorted", Source.IsSorted());

			const FMassArchetypeSharedFragmentValues Target(MoveTemp(Source));
			AITEST_FALSE("Move construction carries the unsorted flag over", Target.IsSorted());
			AITEST_TRUE("A set emptied by move construction is sorted", Source.IsSorted());
		}
		{
			FMassArchetypeSharedFragmentValues Source;
			AddTwoValues(Source);
			AITEST_FALSE("Two values added without Sort() are flagged unsorted", Source.IsSorted());

			FMassArchetypeSharedFragmentValues Target;
			Target = MoveTemp(Source);
			AITEST_FALSE("Move assignment carries the unsorted flag over", Target.IsSorted());
			AITEST_TRUE("A set emptied by move assignment is sorted", Source.IsSorted());
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_MoveLeavesEmptyHashState, "System.Mass.Coverage.SharedFragmentValues.MoveLeavesEmptyHashState");

struct FSharedValues_MutableSharedFragmentViews : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct SharedInt = FSharedStruct::Make<FTestSharedFragment_Int>(10);
		FMassArchetypeSharedFragmentValues SharedValues;
		SharedValues.Add(SharedInt);
		SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(1.f));
		SharedValues.Sort();

		const FStructView ByType = SharedValues.FindMutableSharedFragmentView(FTestSharedFragment_Int::StaticStruct());
		AITEST_TRUE("A stored type is found", ByType.IsValid());
		AITEST_TRUE("The view addresses the stored instance", ByType.GetMemory() == SharedInt.GetMemory());
		ByType.Get<FTestSharedFragment_Int>().Value = 42;
		AITEST_EQUAL("Writing through the view reaches the shared instance", SharedInt.Get<FTestSharedFragment_Int>().Value, 42);

		AITEST_FALSE("A type that was never added is not found"
			, SharedValues.FindMutableSharedFragmentView(FTestSharedFragment_Array::StaticStruct()).IsValid());

		const int32 IntIndex = SharedValues.GetSharedFragments().IndexOfByPredicate(
			FStructTypeEqualOperator(FTestSharedFragment_Int::StaticStruct()));
		AITEST_TRUE("Index and type lookups address the same instance"
			, SharedValues.GetMutableSharedFragmentView(IntIndex).GetMemory() == ByType.GetMemory());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_MutableSharedFragmentViews, "System.Mass.Coverage.SharedFragmentValues.MutableSharedFragmentViews");

struct FSharedValues_SortOrderIsTotal : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct SharedInt = FSharedStruct::Make<FTestSharedFragment_Int>(10);
		const FSharedStruct SharedFloat = FSharedStruct::Make<FTestSharedFragment_Float>(1.f);
		const FStructTypeSortOperator SortOperator;

		AITEST_FALSE("A valid entry does not precede itself", SortOperator(SharedInt, SharedInt));
		AITEST_FALSE("A null entry does not precede itself", SortOperator(FSharedStruct(), FSharedStruct()));
		AITEST_TRUE("A null entry precedes a valid one", SortOperator(FSharedStruct(), SharedInt));
		AITEST_FALSE("A valid entry does not precede a null one", SortOperator(SharedInt, FSharedStruct()));
		AITEST_TRUE("Two distinct types order strictly one way"
			, SortOperator(SharedInt, SharedFloat) != SortOperator(SharedFloat, SharedInt));

		// nulls cannot be added through Add, which checks validity, but FindFirstValid's lockstep walk relies on the
		// operator gathering them at the front
		TArray<FSharedStruct> WithNulls = { FSharedStruct(), SharedInt, FSharedStruct(), SharedFloat };
		WithNulls.Sort(SortOperator);
		AITEST_FALSE("Sorting gathers the first null at the front", WithNulls[0].IsValid());
		AITEST_FALSE("Sorting gathers the second null at the front", WithNulls[1].IsValid());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_SortOrderIsTotal, "System.Mass.Coverage.SharedFragmentValues.SortOrderIsTotal");

struct FSharedValues_HasSameInstances : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FSharedStruct SharedTen = FSharedStruct::Make<FTestSharedFragment_Int>(10);

		FMassArchetypeSharedFragmentValues A;
		A.Add(SharedTen);

		{
			FMassArchetypeSharedFragmentValues SameInstance;
			SameInstance.Add(SharedTen);
			AITEST_TRUE("Same instance is the same instance", A.HasSameInstances(SameInstance));
			AITEST_TRUE("Same instance is also the same value", A.HasSameValues(SameInstance));
			AITEST_TRUE("Same instance hashes equal", A.IsEquivalent(SameInstance));
		}

		{
			// a separate allocation holding identical data - the case that makes HasSameValues unusable as an identity test
			FMassArchetypeSharedFragmentValues EqualValueOtherInstance;
			EqualValueOtherInstance.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
			AITEST_FALSE("Distinct instance holding equal data is not the same instance", A.HasSameInstances(EqualValueOtherInstance));
			AITEST_TRUE("Distinct instance holding equal data is the same value", A.HasSameValues(EqualValueOtherInstance));
		}

		{
			FMassArchetypeSharedFragmentValues DifferentValue;
			DifferentValue.Add(FSharedStruct::Make<FTestSharedFragment_Int>(11));
			AITEST_FALSE("Different value is not the same instance", A.HasSameInstances(DifferentValue));
			AITEST_FALSE("Different value is not the same value", A.HasSameValues(DifferentValue));
		}

		{
			FMassArchetypeSharedFragmentValues DifferentType;
			DifferentType.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(10));
			AITEST_FALSE("A different stored type is not the same instance", A.HasSameInstances(DifferentType));
		}

		{
			FMassArchetypeSharedFragmentValues Empty;
			AITEST_FALSE("An empty value set is not the same instance", A.HasSameInstances(Empty));
			AITEST_TRUE("An empty value set matches itself", Empty.HasSameInstances(Empty));
		}

		{
			// insertion order is an implementation detail, the canonical sorted order is what the comparison walks
			const FSharedStruct SharedFloat = FSharedStruct::Make<FTestSharedFragment_Float>(1.f);
			FMassArchetypeSharedFragmentValues Forward;
			Forward.Add(SharedTen);
			Forward.Add(SharedFloat);
			FMassArchetypeSharedFragmentValues Reverse;
			Reverse.Add(SharedFloat);
			Reverse.Add(SharedTen);

			{
				UE::Mass::Test::FInProgressTestScope EnsureScope;
				AITEST_FALSE("Unsorted value sets are rejected rather than compared", Forward.HasSameInstances(Reverse));
			}

			Forward.Sort();
			Reverse.Sort();
			AITEST_TRUE("Insertion order does not affect instance identity", Forward.HasSameInstances(Reverse));
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedValues_HasSameInstances, "System.Mass.Coverage.SharedFragmentValues.HasSameInstances");


} // UE::Mass::Test::Coverage

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
