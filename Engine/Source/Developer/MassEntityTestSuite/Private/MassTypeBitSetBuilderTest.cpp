// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "Mass/TypeBitSetBuilder.h"
#include "Mass/BitSetRegistry.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test::BitSetBuilder
{
	using namespace UE::Mass;

	template<typename Traits, typename TBuilderType>
	struct FBitSetBuilderTestBase : FEntityTestBase
	{
		using FTestElement_A = typename Traits::FTestElement_A;
		using FTestElement_B = typename Traits::FTestElement_B;
		using FTestElement_C = typename Traits::FTestElement_C;

		typename Traits::FBitRegistry BitRegistry;
		int32 TypeAIndex = INDEX_NONE;
		int32 TypeBIndex = INDEX_NONE;
		int32 TypeCIndex = INDEX_NONE;

		virtual bool SetUp() override
		{
			// register types ahead of type to ensure a known order
			TypeAIndex = BitRegistry.RegisterType(FTestElement_A::StaticStruct());
			TypeBIndex = BitRegistry.RegisterType(FTestElement_B::StaticStruct());
			TypeCIndex = BitRegistry.RegisterType(FTestElement_C::StaticStruct());

			return FEntityTestBase::SetUp();
		}

		virtual bool InstantTest() override
		{
			return MakeBuilderAndTest<TBuilderType>();
		}

		template<typename T>
		bool MakeBuilderAndTest();

		template<>
		bool MakeBuilderAndTest<typename Traits::FBitSetBuilder>()
		{
			typename Traits::FBitSet BitSet;
			typename Traits::FBitSetBuilder BitSetBuilder = BitRegistry.MakeBuilder(BitSet);
			return TestScenario(BitSetBuilder);
		}

		template<>
		bool MakeBuilderAndTest<typename Traits::FBitSetFactory>()
		{
			typename Traits::FBitSetFactory BitSetFactory = BitRegistry.MakeBuilder();
			return TestScenario(BitSetFactory);
		}

		bool TestScenario(typename Traits::FBitSetBuilder& BitSetBuilder)
		{
			BitSetBuilder.template Add<FTestElement_B>();

			typename Traits::FBitSetReader BitSetReader = BitSetBuilder;
			AITEST_EQUAL("The reading result is the same regardless of the method, existing element", BitSetReader.template Contains<FTestElement_B>(), BitSetReader.Contains(FTestElement_B::StaticStruct()));
			AITEST_EQUAL("The reading result is the same regardless of the method, non-existing element", BitSetReader.template Contains<FTestElement_A>(), BitSetReader.Contains(FTestElement_A::StaticStruct()));
			AITEST_TRUE("The resulting bitset has the right bit set", BitSetReader.template Contains<FTestElement_B>());
			AITEST_FALSE("(NOT) The resulting bitset has the wrong bit set", BitSetReader.template Contains<FTestElement_A>());

			const typename Traits::FBitSet BitSetCopy = BitSetBuilder;

			BitSetBuilder.template Add<FTestElement_B>();
			AITEST_EQUAL("Adding the same element doesn't change a thing", BitSetCopy, typename Traits::FBitSet(BitSetBuilder));

			BitSetBuilder.template Add<FTestElement_C>();
			AITEST_NOT_EQUAL("(NOT) Adding a different element doesn't change a thing", BitSetCopy, typename Traits::FBitSet(BitSetBuilder));

			BitSetBuilder.template Remove<FTestElement_C>();
			AITEST_EQUAL("Removing the added element makes bitsets equal again", BitSetCopy, typename Traits::FBitSet(BitSetBuilder));

			return true;
		}
	};

	/**
	 * Coverage for the builder's value-returning operators: each has to produce an owning bitset holding the
	 * operation's result while leaving both operands' referenced containers untouched.
	 */
	template<typename Traits>
	struct FBitSetBuilderOperatorsTestBase : FEntityTestBase
	{
		using FTestElement_A = typename Traits::FTestElement_A;
		using FTestElement_B = typename Traits::FTestElement_B;
		using FTestElement_C = typename Traits::FTestElement_C;

		typename Traits::FBitRegistry BitRegistry;
		int32 TypeAIndex = INDEX_NONE;
		int32 TypeBIndex = INDEX_NONE;
		int32 TypeCIndex = INDEX_NONE;

		virtual bool SetUp() override
		{
			// register types ahead of time to ensure a known order
			TypeAIndex = BitRegistry.RegisterType(FTestElement_A::StaticStruct());
			TypeBIndex = BitRegistry.RegisterType(FTestElement_B::StaticStruct());
			TypeCIndex = BitRegistry.RegisterType(FTestElement_C::StaticStruct());

			return FEntityTestBase::SetUp();
		}

		virtual bool InstantTest() override
		{
			typename Traits::FBitSet StorageAB;
			typename Traits::FBitSetBuilder BuilderAB = BitRegistry.MakeBuilder(StorageAB);
			BuilderAB.template Add<FTestElement_A>();
			BuilderAB.template Add<FTestElement_B>();

			typename Traits::FBitSet StorageBC;
			typename Traits::FBitSetBuilder BuilderBC = BitRegistry.MakeBuilder(StorageBC);
			BuilderBC.template Add<FTestElement_B>();
			BuilderBC.template Add<FTestElement_C>();

			const typename Traits::FBitSet SnapshotAB = BuilderAB;
			const typename Traits::FBitSet SnapshotBC = BuilderBC;

			{
				const typename Traits::FBitSet Difference = BuilderAB - BuilderBC;
				AITEST_TRUE("The difference keeps the unshared bit", Difference.Contains(TypeAIndex));
				AITEST_FALSE("The difference drops the shared bit", Difference.Contains(TypeBIndex));
				AITEST_FALSE("The difference holds nothing from the other operand", Difference.Contains(TypeCIndex));
			}

			{
				const typename Traits::FBitSet Sum = BuilderAB + BuilderBC;
				AITEST_TRUE("The sum holds all source bits", Sum.Contains(TypeAIndex) && Sum.Contains(TypeBIndex) && Sum.Contains(TypeCIndex));
				AITEST_EQUAL("The sum grows to the larger operand's length", Sum.Num(), FMath::Max(StorageAB.Num(), StorageBC.Num()));

				const typename Traits::FBitSet Union = BuilderAB | BuilderBC;
				AITEST_EQUAL("operator| matches operator+", Sum, Union);
			}

			{
				const typename Traits::FBitSet Intersection = BuilderAB & BuilderBC;
				AITEST_TRUE("The intersection holds the shared bit", Intersection.Contains(TypeBIndex));
				AITEST_FALSE("The intersection holds nothing else", Intersection.Contains(TypeAIndex) || Intersection.Contains(TypeCIndex));
				AITEST_EQUAL("The intersection is clipped to the shorter operand's length", Intersection.Num(), FMath::Min(StorageAB.Num(), StorageBC.Num()));

				const typename Traits::FBitSet Overlap = BuilderAB.GetOverlap(BuilderBC);
				AITEST_EQUAL("GetOverlap matches operator&", Overlap, Intersection);
			}

			{
				const typename Traits::FBitSet Extended = BuilderAB + FTestElement_C::StaticStruct();
				AITEST_TRUE("Adding a type produces a value holding it", Extended.Contains(TypeCIndex));

				const typename Traits::FBitSet Reduced = BuilderAB - FTestElement_B::StaticStruct();
				AITEST_FALSE("Removing a type produces a value without it", Reduced.Contains(TypeBIndex));
				AITEST_TRUE("The reduced value keeps the other bits", Reduced.Contains(TypeAIndex));
			}

			// the operators must not have mutated the containers the operands reference
			AITEST_EQUAL("The left operand's contents are untouched", typename Traits::FBitSet(BuilderAB), SnapshotAB);
			AITEST_EQUAL("The right operand's contents are untouched", typename Traits::FBitSet(BuilderBC), SnapshotBC);

			return true;
		}
	};

	/**
	 * Coverage for the callback form of ExportTypes, called through a const builder:
	 * it has to visit exactly the set types, in ascending index order, and stop as soon as the callback returns false.
	 */
	template<typename Traits>
	struct FBitSetBuilderExportTypesCallbackTestBase : FEntityTestBase
	{
		using FTestElement_A = typename Traits::FTestElement_A;
		using FTestElement_B = typename Traits::FTestElement_B;
		using FTestElement_C = typename Traits::FTestElement_C;

		typename Traits::FBitRegistry BitRegistry;
		int32 TypeAIndex = INDEX_NONE;
		int32 TypeBIndex = INDEX_NONE;
		int32 TypeCIndex = INDEX_NONE;

		virtual bool SetUp() override
		{
			TypeAIndex = BitRegistry.RegisterType(FTestElement_A::StaticStruct());
			TypeBIndex = BitRegistry.RegisterType(FTestElement_B::StaticStruct());
			TypeCIndex = BitRegistry.RegisterType(FTestElement_C::StaticStruct());

			return FEntityTestBase::SetUp();
		}

		virtual bool InstantTest() override
		{
			typename Traits::FBitSetFactory BitSetFactory = BitRegistry.MakeBuilder();
			typename Traits::FBitSetReader& BitSetReader = BitSetFactory;

			TArray<const UScriptStruct*> VisitedTypes;

			BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
				{
					VisitedTypes.Add(Type);
					return true;
				});
			AITEST_TRUE("An empty set visits nothing", VisitedTypes.IsEmpty());

			// the tracker is process-wide, so the relative order of the indices depends on whichever test registered the types first
			TArray<TPair<int32, const UScriptStruct*>> TypesByIndex;
			TypesByIndex.Emplace(TypeAIndex, FTestElement_A::StaticStruct());
			TypesByIndex.Emplace(TypeBIndex, FTestElement_B::StaticStruct());
			TypesByIndex.Emplace(TypeCIndex, FTestElement_C::StaticStruct());
			TypesByIndex.Sort([](const TPair<int32, const UScriptStruct*>& Left, const TPair<int32, const UScriptStruct*>& Right)
				{
					return Left.Key < Right.Key;
				});

			// only an unset bit below the highest set one is within the bit array's length, so the middle index is the one left unset
			const UScriptStruct* LowestType = TypesByIndex[0].Value;
			const UScriptStruct* HighestType = TypesByIndex[2].Value;
			BitSetFactory.Add(LowestType);
			BitSetFactory.Add(HighestType);

			AITEST_TRUE("The first type is readable back from its index through a const builder"
				, BitSetReader.GetTypeAtIndex(TypeAIndex) == FTestElement_A::StaticStruct());
			AITEST_TRUE("The second type is readable back from its index through a const builder"
				, BitSetReader.GetTypeAtIndex(TypeBIndex) == FTestElement_B::StaticStruct());
			AITEST_TRUE("The third type is readable back from its index through a const builder"
				, BitSetReader.GetTypeAtIndex(TypeCIndex) == FTestElement_C::StaticStruct());

			VisitedTypes.Reset();
			BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
				{
					VisitedTypes.Add(Type);
					return true;
				});
			AITEST_EQUAL("Only the set types are visited", VisitedTypes.Num(), 2);
			AITEST_TRUE("The type at the lowest set index is visited first", VisitedTypes[0] == LowestType);
			AITEST_TRUE("The type at the highest set index is visited second", VisitedTypes[1] == HighestType);

			VisitedTypes.Reset();
			BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
				{
					VisitedTypes.Add(Type);
					return false;
				});
			AITEST_EQUAL("Returning false from the callback stops the iteration", VisitedTypes.Num(), 1);
			AITEST_TRUE("The iteration stopped at the lowest set index", VisitedTypes[0] == LowestType);

			return true;
		}
	};

	namespace Fragments
	{
		struct FTraits
		{
			using FBitRegistry = FFragmentBitRegistry;
			using FBitSet = FMassFragmentBitSet_WIP;
			using FBitSetBuilder = FFragmentBitSetBuilder;
			using FBitSetReader = FFragmentBitSetReader;
			using FBitSetFactory = FFragmentBitSetFactory;
			using FTestElement_A = FTestFragment_Float;
			using FTestElement_B = FTestFragment_Int;
			using FTestElement_C = FTestFragment_Bool;
		};
		using FFragmentWrapper = FBitSetBuilderTestBase<FTraits, FTraits::FBitSetBuilder>;
		IMPLEMENT_AI_INSTANT_TEST(FFragmentWrapper, "System.Mass.BitSetBuilder.Wrapper.Fragments");
		using FFragmentStandalone = FBitSetBuilderTestBase<FTraits, FTraits::FBitSetFactory>;
		IMPLEMENT_AI_INSTANT_TEST(FFragmentStandalone, "System.Mass.BitSetBuilder.Standalone.Fragments");
		using FFragmentOperators = FBitSetBuilderOperatorsTestBase<FTraits>;
		IMPLEMENT_AI_INSTANT_TEST(FFragmentOperators, "System.Mass.BitSetBuilder.Operators.Fragments");
		using FFragmentExportTypesCallback = FBitSetBuilderExportTypesCallbackTestBase<FTraits>;
		IMPLEMENT_AI_INSTANT_TEST(FFragmentExportTypesCallback, "System.Mass.BitSetBuilder.ExportTypesCallback.Fragments");
	}

	namespace Tags
	{
		struct FTraits
		{
			using FBitRegistry = FTagBitRegistry;
			using FBitSet = FMassTagBitSet_WIP;
			using FBitSetBuilder = FTagBitSetBuilder;
			using FBitSetReader = FTagBitSetReader;
			using FBitSetFactory = FTagBitSetFactory;
			using FTestElement_A = FTestTag_A;
			using FTestElement_B = FTestTag_B;
			using FTestElement_C = FTestTag_C;
		};
		using FTagWrapper = FBitSetBuilderTestBase<FTraits, FTraits::FBitSetBuilder>;
		IMPLEMENT_AI_INSTANT_TEST(FTagWrapper, "System.Mass.BitSetBuilder.Wrapper.Tags");
		using FTagStandalone = FBitSetBuilderTestBase<FTraits, FTraits::FBitSetFactory>;
		IMPLEMENT_AI_INSTANT_TEST(FTagStandalone, "System.Mass.BitSetBuilder.Standalone.Tags");
		using FTagOperators = FBitSetBuilderOperatorsTestBase<FTraits>;
		IMPLEMENT_AI_INSTANT_TEST(FTagOperators, "System.Mass.BitSetBuilder.Operators.Tags");
		using FTagExportTypesCallback = FBitSetBuilderExportTypesCallbackTestBase<FTraits>;
		IMPLEMENT_AI_INSTANT_TEST(FTagExportTypesCallback, "System.Mass.BitSetBuilder.ExportTypesCallback.Tags");
	}
} // UE::Mass::Test::TypeRegistry

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
