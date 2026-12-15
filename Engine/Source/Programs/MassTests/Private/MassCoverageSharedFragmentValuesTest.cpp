// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "Mass/ArchetypeCompositionTypes.h"
#include "StructUtils/SharedStruct.h"
#include "StructUtils/StructUtilsTypes.h"
#include "StructUtils/StructView.h"
#include "Tests/EnsureScope.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::Replace", "[Mass][Coverage][SharedFragmentValues]")
{
	REQUIRE(EntityManager);

	FMassArchetypeSharedFragmentValues SharedValues;
	const FSharedStruct OriginalShared = FSharedStruct::Make<FTestSharedFragment_Int>(10);
	SharedValues.Add(OriginalShared);

	// Verify original value
	const FTestSharedFragment_Int* Data = SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct()).GetPtr<FTestSharedFragment_Int>();
	INFO("Original shared data accessible");
	REQUIRE(Data != nullptr);
	INFO("Original value is 10");
	CHECK(Data->Value == 10);

	// Replace with new value
	const FSharedStruct ReplacementShared = FSharedStruct::Make<FTestSharedFragment_Int>(42);
	SharedValues.ReplaceSharedFragments(MakeArrayView(&ReplacementShared, 1));

	// Verify replaced value
	const FTestSharedFragment_Int* ReplacedData = SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct()).GetPtr<FTestSharedFragment_Int>();
	INFO("Replaced shared data accessible");
	REQUIRE(ReplacedData != nullptr);
	INFO("Replaced value is 42");
	CHECK(ReplacedData->Value == 42);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::ReplaceKeepsSortedState", "[Mass][Coverage][SharedFragmentValues]")
{
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
	SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(1.f));
	SharedValues.Sort();
	// primes HashCache, so a substitution that fails to invalidate it shows up as a stale hash
	(void)GetTypeHash(SharedValues);

	const FSharedStruct Replacement = FSharedStruct::Make<FTestSharedFragment_Int>(42);
	SharedValues.ReplaceSharedFragments(MakeArrayView(&Replacement, 1));

	INFO("A value substitution leaves the container flagged sorted");
	CHECK(SharedValues.IsSorted());

	FMassArchetypeSharedFragmentValues Expected;
	Expected.Add(Replacement);
	Expected.Add(SharedValues.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()));
	Expected.Sort();
	INFO("The post-substitution hash matches a freshly built set of the same instances");
	CHECK(GetTypeHash(SharedValues) == GetTypeHash(Expected));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::HashIgnoresInsertionOrder", "[Mass][Coverage][SharedFragmentValues]")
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

	FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("hashing an unsorted value set")));
	INFO("An unsorted value set is expected to hash the same as its sorted copy");
	CHECK(GetTypeHash(ValuesIntFirst) == GetTypeHash(SortedValues));
	INFO("Two unsorted value sets differing only by insertion order are expected to be equivalent");
	CHECK(ValuesIntFirst.IsEquivalent(ValuesFloatFirst));

	FMassArchetypeSharedFragmentValues DifferentValues;
	DifferentValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(7));
	DifferentValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(11.f));
	DifferentValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(13));
	DifferentValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(17.f));

	INFO("Unsorted value sets backed by different shared struct instances are not expected to be equivalent");
	CHECK_FALSE(ValuesIntFirst.IsEquivalent(DifferentValues));

	// IsEquivalent compares hashes, so all three unsorted sets reach the ensure; its site reports only the first hit
	INFO("Hashing an unsorted value set is reported");
	CHECK(EnsureScope.GetCount() == 1);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::RemoveKeepsSortedOrder", "[Mass][Coverage][SharedFragmentValues]")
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
		INFO("A single fragment type is expected to get removed");
		CHECK(RemovedCount == 1);
		INFO("The container is expected to remain sorted after Remove");
		CHECK(Values.IsSorted());
		INFO("Shared fragment count after Remove");
		REQUIRE(Values.GetSharedFragments().Num() == Expected.GetSharedFragments().Num());
		for (int32 Index = 0; Index < Expected.GetSharedFragments().Num(); ++Index)
		{
			INFO("Surviving values follow the canonical sorted order");
			CHECK(Values.GetSharedFragments()[Index].GetScriptStruct() == Expected.GetSharedFragments()[Index].GetScriptStruct());
		}
		INFO("Post-Remove contents are expected to be equivalent to a freshly built set of the remaining instances");
		CHECK(Values.IsEquivalent(Expected));
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::RemoveKeepsRelativeOrder", "[Mass][Coverage][SharedFragmentValues]")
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
	INFO("A single fragment type is expected to get removed");
	CHECK(Values.Remove(HeadToRemove) == 1);
	INFO("An unsorted multi-element set stays flagged unsorted");
	CHECK_FALSE(Values.IsSorted());
	INFO("Two values survive");
	REQUIRE(Values.GetSharedFragments().Num() == 2);
	INFO("The survivors keep their relative order");
	CHECK(Values.GetSharedFragments()[0].GetMemory() == IntInstance.GetMemory());
	CHECK(Values.GetSharedFragments()[1].GetMemory() == FloatInstance.GetMemory());

	FMassArchetypeSharedFragmentValues IntToRemove;
	IntToRemove.Add(IntInstance);
	INFO("A single fragment type is expected to get removed");
	CHECK(Values.Remove(IntToRemove) == 1);
	INFO("A set reduced to a single element is flagged sorted");
	CHECK(Values.IsSorted());
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::AppendKeepsSortedState", "[Mass][Coverage][SharedFragmentValues]")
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
		INFO("Appending an empty set changes nothing");
		CHECK(Values.Append(FMassArchetypeSharedFragmentValues()) == 0);
		INFO("Appending an empty set leaves the container flagged sorted");
		CHECK(Values.IsSorted());
		INFO("Appending an empty set leaves the hash unchanged");
		CHECK(GetTypeHash(Values) == HashBefore);
	}
	{
		FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
		// primes HashCache, so a replacement that fails to invalidate it shows up as a stale hash
		(void)GetTypeHash(Values);

		const FSharedStruct Replacement = FSharedStruct::Make<FTestSharedFragment_Int>(42);
		FMassArchetypeSharedFragmentValues Replacements;
		Replacements.Add(Replacement);
		INFO("The stored value of the type gets replaced");
		CHECK(Values.Append(Replacements) == 1);
		INFO("A replace-only Append leaves the container flagged sorted");
		CHECK(Values.IsSorted());

		FMassArchetypeSharedFragmentValues Expected;
		Expected.Add(Replacement);
		Expected.Add(FloatInstance);
		Expected.Sort();
		INFO("The post-replacement hash matches a freshly built set of the same instances");
		CHECK(GetTypeHash(Values) == GetTypeHash(Expected));
	}
	{
		// never sorted on purpose: keeping the order must not be mistaken for establishing it
		FMassArchetypeSharedFragmentValues Values;
		Values.Add(IntInstance);
		Values.Add(FloatInstance);

		FMassArchetypeSharedFragmentValues Replacements;
		Replacements.Add(FSharedStruct::Make<FTestSharedFragment_Int>(42));
		INFO("The stored value of the type gets replaced");
		CHECK(Values.Append(Replacements) == 1);
		INFO("A replace-only Append leaves an unsorted container flagged unsorted");
		CHECK_FALSE(Values.IsSorted());
	}
	{
		FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
		FMassArchetypeSharedFragmentValues ConflictingValues;
		ConflictingValues.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(23));

		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("already stored as a NON-CONST shared struct")));
		const int32 AppendedCount = Values.Append(ConflictingValues);
		INFO("The role change is reported once");
		CHECK(EnsureScope.GetCount() == 1);
		INFO("A skipped role change appends nothing");
		CHECK(AppendedCount == 0);
		INFO("An Append that skipped every candidate leaves the container flagged sorted");
		CHECK(Values.IsSorted());
	}
	{
		FMassArchetypeSharedFragmentValues Values = MakeSortedValues();
		FMassArchetypeSharedFragmentValues NewType;
		NewType.Add(FSharedStruct::Make<FTestSharedFragment_Array>());
		INFO("The new type gets stored");
		CHECK(Values.Append(NewType) == 1);
		INFO("Storing a new type in a multi-element set flags it unsorted");
		CHECK_FALSE(Values.IsSorted());
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::AppendRoleCollision", "[Mass][Coverage][SharedFragmentValues]")
{
	constexpr int32 OriginalValue = 17;
	constexpr int32 ConflictingValue = 23;

	// each scope absorbs only its own role-specific message, so the opposite role's guard firing instead fails the case
	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Add(FSharedStruct::Make<FTestSharedFragment_Int>(OriginalValue));

		FMassArchetypeSharedFragmentValues ConflictingValues;
		ConflictingValues.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(ConflictingValue));

		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("already stored as a NON-CONST shared struct")));
		const int32 AppendedCount = Values.Append(ConflictingValues);
		INFO("The role change of a non-const shared fragment is reported once");
		CHECK(EnsureScope.GetCount() == 1);
		INFO("No fragments are expected to get appended when the only candidate changes its role");
		CHECK(AppendedCount == 0);
		INFO("The const shared fragments container is expected to remain empty");
		CHECK(Values.GetConstSharedFragments().Num() == 0);

		const FSharedStruct StoredStruct = Values.GetSharedFragmentStruct(FTestSharedFragment_Int::StaticStruct());
		const FTestSharedFragment_Int* StoredFragment = StoredStruct.IsValid() ? StoredStruct.GetPtr<FTestSharedFragment_Int>() : nullptr;
		INFO("The originally stored fragment is expected to still be present");
		REQUIRE(StoredFragment != nullptr);
		INFO("The originally stored fragment's value is expected to be unchanged");
		CHECK(StoredFragment->Value == OriginalValue);
	}
	{
		FMassArchetypeSharedFragmentValues Values;
		Values.Add(FConstSharedStruct::Make<FTestSharedFragment_Int>(OriginalValue));

		FMassArchetypeSharedFragmentValues ConflictingValues;
		ConflictingValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(ConflictingValue));

		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("already stored as a CONST shared struct")));
		const int32 AppendedCount = Values.Append(ConflictingValues);
		INFO("The role change of a const shared fragment is reported once");
		CHECK(EnsureScope.GetCount() == 1);
		INFO("No fragments are expected to get appended when the only candidate changes its role");
		CHECK(AppendedCount == 0);
		INFO("The shared fragments container is expected to remain empty");
		CHECK(Values.GetSharedFragments().Num() == 0);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::AppendRepairsBitSetMismatch"
	, "[Mass][Coverage][SharedFragmentValues]")
{
	// each block violates CreateCombined's precondition on purpose: Float joins the composition without a value, so it is in the bitset only
	// each scope absorbs only the message naming its own type, so a mismatch reported for any other type fails the case
	{
		FMassArchetypeSharedFragmentValues Original;
		Original.Add(FSharedStruct::Make<FTestSharedFragment_Int>(17));

		FMassElementBitSet NewComposition;
		NewComposition.Add(FTestSharedFragment_Int::StaticStruct());
		NewComposition.Add(FTestSharedFragment_Float::StaticStruct());
		FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
		INFO("The bitset claims the value-less type");
		CHECK(Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));
		INFO("No non-const value is stored for the value-less type");
		CHECK_FALSE(Values.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).IsValid());
		INFO("No const value is stored for the value-less type");
		CHECK_FALSE(Values.GetConstSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).IsValid());

		const FSharedStruct MissingValue = FSharedStruct::Make<FTestSharedFragment_Float>(5.f);
		FMassArchetypeSharedFragmentValues Supplement;
		Supplement.Add(MissingValue);

		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("TestSharedFragment_Float is in the bitset")));
		const int32 AppendedCount = Values.Append(Supplement);
		INFO("The bitset mismatch of the non-const type is reported once");
		CHECK(EnsureScope.GetCount() == 1);
		INFO("The missing value is expected to get stored");
		CHECK(AppendedCount == 1);
		INFO("The repair appends rather than overwriting the stored value");
		CHECK(Values.GetSharedFragments().Num() == 2);
		INFO("The stored value is the appended instance, in the non-const container");
		CHECK(Values.GetSharedFragmentStruct(FTestSharedFragment_Float::StaticStruct()).GetMemory() == MissingValue.GetMemory());
		INFO("The const container is untouched");
		CHECK(Values.GetConstSharedFragments().Num() == 0);
		INFO("Storing the repaired value in a now multi-element set flags it unsorted");
		CHECK_FALSE(Values.IsSorted());
	}
	{
		FMassArchetypeSharedFragmentValues Original;
		Original.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(17));

		FMassElementBitSet NewComposition;
		NewComposition.Add(FTestConstSharedFragment_Int::StaticStruct());
		NewComposition.Add(FTestConstSharedFragment_Float::StaticStruct());
		FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
		INFO("The bitset claims the value-less type");
		CHECK(Values.ContainsType(FTestConstSharedFragment_Float::StaticStruct()));
		INFO("No non-const value is stored for the value-less type");
		CHECK_FALSE(Values.GetSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).IsValid());
		INFO("No const value is stored for the value-less type");
		CHECK_FALSE(Values.GetConstSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).IsValid());

		const FConstSharedStruct MissingValue = FConstSharedStruct::Make<FTestConstSharedFragment_Float>(5.f);
		FMassArchetypeSharedFragmentValues Supplement;
		Supplement.Add(MissingValue);

		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("TestConstSharedFragment_Float is in the bitset")));
		const int32 AppendedCount = Values.Append(Supplement);
		INFO("The bitset mismatch of the const type is reported once");
		CHECK(EnsureScope.GetCount() == 1);
		INFO("The missing value is expected to get stored");
		CHECK(AppendedCount == 1);
		INFO("The repair appends rather than overwriting the stored value");
		CHECK(Values.GetConstSharedFragments().Num() == 2);
		INFO("The stored value is the appended instance, in the const container");
		CHECK(Values.GetConstSharedFragmentStruct(FTestConstSharedFragment_Float::StaticStruct()).GetMemory() == MissingValue.GetMemory());
		INFO("The non-const container is untouched");
		CHECK(Values.GetSharedFragments().Num() == 0);
		INFO("Storing the repaired value in a now multi-element set flags it unsorted");
		CHECK_FALSE(Values.IsSorted());
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::RemoveClearsValuelessBit"
	, "[Mass][Coverage][SharedFragmentValues]")
{
	// violates CreateCombined's precondition on purpose: Float joins the composition without a value, so it is in the bitset only
	FMassArchetypeSharedFragmentValues Original;
	Original.Add(FSharedStruct::Make<FTestSharedFragment_Int>(17));

	FMassElementBitSet NewComposition;
	NewComposition.Add(FTestSharedFragment_Int::StaticStruct());
	NewComposition.Add(FTestSharedFragment_Float::StaticStruct());
	FMassArchetypeSharedFragmentValues Values = FMassArchetypeSharedFragmentValues::CreateCombined(Original, NewComposition, nullptr);
	INFO("The bitset claims the value-less type");
	CHECK(Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));

	FMassElementBitSet ToRemove;
	ToRemove.Add(FTestSharedFragment_Float::StaticStruct());

	FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("TestSharedFragment_Float is in the bitset")));
	const int32 RemovedCount = Values.Remove(ToRemove);
#if DO_ENSURE
	INFO("The bitset mismatch is reported once");
	CHECK(EnsureScope.GetCount() == 1);
#endif // DO_ENSURE
	INFO("No value is removed for a type that has none");
	CHECK(RemovedCount == 0);
	INFO("The value-less type's bit is cleared");
	CHECK_FALSE(Values.ContainsType(FTestSharedFragment_Float::StaticStruct()));
	INFO("The other type's bit stays");
	CHECK(Values.ContainsType(FTestSharedFragment_Int::StaticStruct()));
	INFO("The other type's value stays");
	CHECK(Values.GetSharedFragments().Num() == 1);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::DoesMatchComposition", "[Mass][Coverage][SharedFragmentValues]")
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

	INFO("Matches composition with same shared types");
	CHECK(SharedValues.DoesMatchComposition(MatchingDesc));

	// Non-matching: missing a type
	FMassArchetypeCompositionDescriptor PartialDesc;
	PartialDesc.Add<FTestSharedFragment_Int>();
	// Missing FTestConstSharedFragment_Int

	INFO("Does not match composition with missing type");
	CHECK_FALSE(SharedValues.DoesMatchComposition(PartialDesc));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::CreateCombined", "[Mass][Coverage][SharedFragmentValues]")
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
	INFO("Combined has original const shared int");
	REQUIRE(IntData != nullptr);
	INFO("Original value preserved");
	CHECK(IntData->Value == 10);

	const FTestConstSharedFragment_Float* FloatData = Combined.GetConstSharedFragmentStruct(
		FTestConstSharedFragment_Float::StaticStruct()).GetPtr<FTestConstSharedFragment_Float>();
	INFO("Combined has added const shared float");
	CHECK(FloatData != nullptr);
}

TEST_CASE_METHOD(FMassLLTFixture, "Mass::Coverage::SharedFragmentValues::CreateCombinedRemovalKeepsCanonicalOrder"
	, "[Mass][Coverage][SharedFragmentValues]")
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

		INFO("Combined const shared count");
		REQUIRE(Combined.GetConstSharedFragments().Num() == Expected.GetConstSharedFragments().Num());
		for (int32 Index = 0; Index < Expected.GetConstSharedFragments().Num(); ++Index)
		{
			INFO("Combined value types follow the canonical sorted order");
			CHECK(Combined.GetConstSharedFragments()[Index].GetScriptStruct() == Expected.GetConstSharedFragments()[Index].GetScriptStruct());
		}
		INFO("Combined hash matches an equivalent freshly-built value set");
		CHECK(GetTypeHash(Combined) == GetTypeHash(Expected));
		INFO("Combined hash is not the stale cached hash of the pre-removal Original");
		CHECK(GetTypeHash(Combined) != OriginalHash);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::ResetLeavesSortedState", "[Mass][Coverage][SharedFragmentValues]")
{
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
	SharedValues.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Float>(3.14f));
	SharedValues.Sort();

	SharedValues.Reset();

	INFO("An emptied value set is sorted");
	CHECK(SharedValues.IsSorted());
	// the sorted flag matters beyond hashing: IsSorted() gates the DO_CHECK sortedness check on entity creation
	INFO("An emptied value set hashes as an empty one");
	CHECK(GetTypeHash(SharedValues) == GetTypeHash(FMassArchetypeSharedFragmentValues()));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::MoveLeavesEmptyHashState", "[Mass][Coverage][SharedFragmentValues]")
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
		INFO("The populated set's cached hash differs from the empty set's");
		CHECK(SourceHash != EmptyHash);

		const FMassArchetypeSharedFragmentValues Target(MoveTemp(Source));
		INFO("The move-constructed set hashes as the source did");
		CHECK(GetTypeHash(Target) == SourceHash);
		INFO("Move construction empties the source's bitset");
		CHECK(Source.GetBitSet().IsEmpty());
		INFO("Move construction empties the source's shared values");
		CHECK(Source.GetSharedFragments().Num() == 0);
		INFO("Move construction empties the source's const shared values");
		CHECK(Source.GetConstSharedFragments().Num() == 0);
		INFO("A set emptied by move construction hashes as an empty one");
		CHECK(GetTypeHash(Source) == EmptyHash);
	}
	{
		FMassArchetypeSharedFragmentValues Source;
		AddTwoValues(Source);
		Source.Sort();
		const uint32 SourceHash = GetTypeHash(Source);
		INFO("The populated set's cached hash differs from the empty set's");
		CHECK(SourceHash != EmptyHash);

		FMassArchetypeSharedFragmentValues Target;
		Target = MoveTemp(Source);
		INFO("The move-assigned set hashes as the source did");
		CHECK(GetTypeHash(Target) == SourceHash);
		INFO("Move assignment empties the source's bitset");
		CHECK(Source.GetBitSet().IsEmpty());
		INFO("Move assignment empties the source's shared values");
		CHECK(Source.GetSharedFragments().Num() == 0);
		INFO("Move assignment empties the source's const shared values");
		CHECK(Source.GetConstSharedFragments().Num() == 0);
		INFO("A set emptied by move assignment hashes as an empty one");
		CHECK(GetTypeHash(Source) == EmptyHash);
	}
	// two values added without Sort(): a moved-from set that kept the unsorted flag would trip the unsorted-hash ensure when hashed
	{
		FMassArchetypeSharedFragmentValues Source;
		AddTwoValues(Source);
		INFO("Two values added without Sort() are flagged unsorted");
		CHECK_FALSE(Source.IsSorted());

		const FMassArchetypeSharedFragmentValues Target(MoveTemp(Source));
		INFO("Move construction carries the unsorted flag over");
		CHECK_FALSE(Target.IsSorted());
		INFO("A set emptied by move construction is sorted");
		CHECK(Source.IsSorted());
	}
	{
		FMassArchetypeSharedFragmentValues Source;
		AddTwoValues(Source);
		INFO("Two values added without Sort() are flagged unsorted");
		CHECK_FALSE(Source.IsSorted());

		FMassArchetypeSharedFragmentValues Target;
		Target = MoveTemp(Source);
		INFO("Move assignment carries the unsorted flag over");
		CHECK_FALSE(Target.IsSorted());
		INFO("A set emptied by move assignment is sorted");
		CHECK(Source.IsSorted());
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::MutableSharedFragmentViews", "[Mass][Coverage][SharedFragmentValues]")
{
	const FSharedStruct SharedInt = FSharedStruct::Make<FTestSharedFragment_Int>(10);
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(SharedInt);
	SharedValues.Add(FSharedStruct::Make<FTestSharedFragment_Float>(1.f));
	SharedValues.Sort();

	const FStructView ByType = SharedValues.FindMutableSharedFragmentView(FTestSharedFragment_Int::StaticStruct());
	INFO("A stored type is found");
	REQUIRE(ByType.IsValid());
	INFO("The view addresses the stored instance");
	CHECK(ByType.GetMemory() == SharedInt.GetMemory());
	ByType.Get<FTestSharedFragment_Int>().Value = 42;
	INFO("Writing through the view reaches the shared instance");
	CHECK(SharedInt.Get<FTestSharedFragment_Int>().Value == 42);

	INFO("A type that was never added is not found");
	CHECK_FALSE(SharedValues.FindMutableSharedFragmentView(FTestSharedFragment_Array::StaticStruct()).IsValid());

	const int32 IntIndex = SharedValues.GetSharedFragments().IndexOfByPredicate(
		FStructTypeEqualOperator(FTestSharedFragment_Int::StaticStruct()));
	INFO("The stored type has an index to look up by");
	REQUIRE(IntIndex != INDEX_NONE);
	INFO("Index and type lookups address the same instance");
	CHECK(SharedValues.GetMutableSharedFragmentView(IntIndex).GetMemory() == ByType.GetMemory());
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::SortOrderIsTotal", "[Mass][Coverage][SharedFragmentValues]")
{
	const FSharedStruct SharedInt = FSharedStruct::Make<FTestSharedFragment_Int>(10);
	const FSharedStruct SharedFloat = FSharedStruct::Make<FTestSharedFragment_Float>(1.f);
	const FStructTypeSortOperator SortOperator;

	INFO("A valid entry does not precede itself");
	CHECK_FALSE(SortOperator(SharedInt, SharedInt));
	INFO("A null entry does not precede itself");
	CHECK_FALSE(SortOperator(FSharedStruct(), FSharedStruct()));
	INFO("A null entry precedes a valid one");
	CHECK(SortOperator(FSharedStruct(), SharedInt));
	INFO("A valid entry does not precede a null one");
	CHECK_FALSE(SortOperator(SharedInt, FSharedStruct()));
	INFO("Two distinct types order strictly one way");
	CHECK(SortOperator(SharedInt, SharedFloat) != SortOperator(SharedFloat, SharedInt));

	// nulls cannot be added through Add, which checks validity, but FindFirstValid's lockstep walk relies on the operator gathering them at the front
	TArray<FSharedStruct> WithNulls = { FSharedStruct(), SharedInt, FSharedStruct(), SharedFloat };
	WithNulls.Sort(SortOperator);
	INFO("Sorting gathers the first null at the front");
	CHECK_FALSE(WithNulls[0].IsValid());
	INFO("Sorting gathers the second null at the front");
	CHECK_FALSE(WithNulls[1].IsValid());
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::Coverage::SharedFragmentValues::HasSameInstances", "[Mass][Coverage][SharedFragmentValues]")
{
	const FSharedStruct SharedTen = FSharedStruct::Make<FTestSharedFragment_Int>(10);

	FMassArchetypeSharedFragmentValues A;
	A.Add(SharedTen);

	{
		FMassArchetypeSharedFragmentValues SameInstance;
		SameInstance.Add(SharedTen);
		INFO("Same instance is the same instance");
		CHECK(A.HasSameInstances(SameInstance));
		INFO("Same instance is also the same value");
		CHECK(A.HasSameValues(SameInstance));
		INFO("Same instance hashes equal");
		CHECK(A.IsEquivalent(SameInstance));
	}

	{
		// a separate allocation holding identical data - the case that makes HasSameValues unusable as an identity test
		FMassArchetypeSharedFragmentValues EqualValueOtherInstance;
		EqualValueOtherInstance.Add(FSharedStruct::Make<FTestSharedFragment_Int>(10));
		INFO("Distinct instance holding equal data is not the same instance");
		CHECK_FALSE(A.HasSameInstances(EqualValueOtherInstance));
		INFO("Distinct instance holding equal data is the same value");
		CHECK(A.HasSameValues(EqualValueOtherInstance));
	}

	{
		FMassArchetypeSharedFragmentValues DifferentValue;
		DifferentValue.Add(FSharedStruct::Make<FTestSharedFragment_Int>(11));
		INFO("Different value is not the same instance");
		CHECK_FALSE(A.HasSameInstances(DifferentValue));
		INFO("Different value is not the same value");
		CHECK_FALSE(A.HasSameValues(DifferentValue));
	}

	{
		FMassArchetypeSharedFragmentValues DifferentType;
		DifferentType.Add(FConstSharedStruct::Make<FTestConstSharedFragment_Int>(10));
		INFO("A different stored type is not the same instance");
		CHECK_FALSE(A.HasSameInstances(DifferentType));
	}

	{
		FMassArchetypeSharedFragmentValues Empty;
		INFO("An empty value set is not the same instance");
		CHECK_FALSE(A.HasSameInstances(Empty));
		INFO("An empty value set matches itself");
		CHECK(Empty.HasSameInstances(Empty));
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
			// HasSameInstances' sortedness guard is a testableEnsureMsgf whose failure arm returns false
			FEnsureScope EnsureScope;
			INFO("Unsorted value sets are rejected rather than compared");
			CHECK_FALSE(Forward.HasSameInstances(Reverse));
		}

		Forward.Sort();
		Reverse.Sort();
		INFO("Insertion order does not affect instance identity");
		CHECK(Forward.HasSameInstances(Reverse));
	}
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
