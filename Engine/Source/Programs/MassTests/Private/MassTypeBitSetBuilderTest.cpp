// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "Mass/TypeBitSetBuilder.h"
#include "Mass/BitSetRegistry.h"


UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

//-----------------------------------------------------------------------------
// Templated helper for testing both Builder (wrapping existing set) and Factory (standalone)
//-----------------------------------------------------------------------------
template<typename Traits, typename TBuilderType>
struct FBitSetBuilderTest
{
	using FTestElement_A = typename Traits::FTestElement_A;
	using FTestElement_B = typename Traits::FTestElement_B;
	using FTestElement_C = typename Traits::FTestElement_C;

	typename Traits::FBitRegistry BitRegistry;

	FBitSetBuilderTest()
	{
		BitRegistry.RegisterType(FTestElement_A::StaticStruct());
		BitRegistry.RegisterType(FTestElement_B::StaticStruct());
		BitRegistry.RegisterType(FTestElement_C::StaticStruct());
	}

	template<typename T>
	void MakeBuilderAndTest();
};

template<typename Traits, typename TBuilderType>
template<typename T>
void FBitSetBuilderTest<Traits, TBuilderType>::MakeBuilderAndTest()
{
	// default: no specialization
}

// Fragment Traits
struct FFragmentTraits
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

// Tag Traits
struct FTagTraits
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

template<typename Traits>
void RunBitSetBuilderScenario(typename Traits::FBitRegistry& BitRegistry, auto& BitSetBuilder)
{
	using FTestElement_A = typename Traits::FTestElement_A;
	using FTestElement_B = typename Traits::FTestElement_B;
	using FTestElement_C = typename Traits::FTestElement_C;

	BitSetBuilder.template Add<FTestElement_B>();

	typename Traits::FBitSetReader BitSetReader = BitSetBuilder;
	CHECK(BitSetReader.template Contains<FTestElement_B>() == BitSetReader.Contains(FTestElement_B::StaticStruct()));
	CHECK(BitSetReader.template Contains<FTestElement_A>() == BitSetReader.Contains(FTestElement_A::StaticStruct()));
	CHECK(BitSetReader.template Contains<FTestElement_B>());
	CHECK_FALSE(BitSetReader.template Contains<FTestElement_A>());

	const typename Traits::FBitSet BitSetCopy = BitSetBuilder;

	BitSetBuilder.template Add<FTestElement_B>();
	CHECK(BitSetCopy == typename Traits::FBitSet(BitSetBuilder));

	BitSetBuilder.template Add<FTestElement_C>();
	CHECK_FALSE(BitSetCopy == typename Traits::FBitSet(BitSetBuilder));

	BitSetBuilder.template Remove<FTestElement_C>();
	CHECK(BitSetCopy == typename Traits::FBitSet(BitSetBuilder));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Wrapper::Fragments", "[Mass][BitSetBuilder]")
{
	FFragmentTraits::FBitRegistry BitRegistry;
	BitRegistry.RegisterType(FTestFragment_Float::StaticStruct());
	BitRegistry.RegisterType(FTestFragment_Int::StaticStruct());
	BitRegistry.RegisterType(FTestFragment_Bool::StaticStruct());

	FFragmentTraits::FBitSet BitSet;
	FFragmentTraits::FBitSetBuilder BitSetBuilder = BitRegistry.MakeBuilder(BitSet);
	RunBitSetBuilderScenario<FFragmentTraits>(BitRegistry, BitSetBuilder);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Standalone::Fragments", "[Mass][BitSetBuilder]")
{
	FFragmentTraits::FBitRegistry BitRegistry;
	BitRegistry.RegisterType(FTestFragment_Float::StaticStruct());
	BitRegistry.RegisterType(FTestFragment_Int::StaticStruct());
	BitRegistry.RegisterType(FTestFragment_Bool::StaticStruct());

	FFragmentTraits::FBitSetFactory BitSetFactory = BitRegistry.MakeBuilder();
	RunBitSetBuilderScenario<FFragmentTraits>(BitRegistry, BitSetFactory);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Wrapper::Tags", "[Mass][BitSetBuilder]")
{
	FTagTraits::FBitRegistry BitRegistry;
	BitRegistry.RegisterType(FTestTag_A::StaticStruct());
	BitRegistry.RegisterType(FTestTag_B::StaticStruct());
	BitRegistry.RegisterType(FTestTag_C::StaticStruct());

	FTagTraits::FBitSet BitSet;
	FTagTraits::FBitSetBuilder BitSetBuilder = BitRegistry.MakeBuilder(BitSet);
	RunBitSetBuilderScenario<FTagTraits>(BitRegistry, BitSetBuilder);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Standalone::Tags", "[Mass][BitSetBuilder]")
{
	FTagTraits::FBitRegistry BitRegistry;
	BitRegistry.RegisterType(FTestTag_A::StaticStruct());
	BitRegistry.RegisterType(FTestTag_B::StaticStruct());
	BitRegistry.RegisterType(FTestTag_C::StaticStruct());

	FTagTraits::FBitSetFactory BitSetFactory = BitRegistry.MakeBuilder();
	RunBitSetBuilderScenario<FTagTraits>(BitRegistry, BitSetFactory);
}

/**
 * Coverage for the builder's value-returning operators: each has to produce an owning bitset holding the
 * operation's result while leaving both operands' referenced containers untouched.
 */
template<typename Traits>
void RunBitSetBuilderOperatorsScenario(typename Traits::FBitRegistry& BitRegistry, const int32 TypeAIndex
	, const int32 TypeBIndex, const int32 TypeCIndex)
{
	using FTestElement_A = typename Traits::FTestElement_A;
	using FTestElement_B = typename Traits::FTestElement_B;
	using FTestElement_C = typename Traits::FTestElement_C;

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
		INFO("The difference keeps the unshared bit");
		CHECK(Difference.Contains(TypeAIndex));
		INFO("The difference drops the shared bit");
		CHECK_FALSE(Difference.Contains(TypeBIndex));
		INFO("The difference holds nothing from the other operand");
		CHECK_FALSE(Difference.Contains(TypeCIndex));
	}

	{
		const typename Traits::FBitSet Sum = BuilderAB + BuilderBC;
		INFO("The sum holds all source bits");
		CHECK((Sum.Contains(TypeAIndex) && Sum.Contains(TypeBIndex) && Sum.Contains(TypeCIndex)));
		INFO("The sum grows to the larger operand's length");
		CHECK(Sum.Num() == FMath::Max(StorageAB.Num(), StorageBC.Num()));

		const typename Traits::FBitSet Union = BuilderAB | BuilderBC;
		INFO("operator| matches operator+");
		CHECK(Sum == Union);
	}

	{
		const typename Traits::FBitSet Intersection = BuilderAB & BuilderBC;
		INFO("The intersection holds the shared bit");
		CHECK(Intersection.Contains(TypeBIndex));
		INFO("The intersection holds nothing else");
		CHECK_FALSE((Intersection.Contains(TypeAIndex) || Intersection.Contains(TypeCIndex)));
		INFO("The intersection is clipped to the shorter operand's length");
		CHECK(Intersection.Num() == FMath::Min(StorageAB.Num(), StorageBC.Num()));

		const typename Traits::FBitSet Overlap = BuilderAB.GetOverlap(BuilderBC);
		INFO("GetOverlap matches operator&");
		CHECK(Overlap == Intersection);
	}

	{
		const typename Traits::FBitSet Extended = BuilderAB + FTestElement_C::StaticStruct();
		INFO("Adding a type produces a value holding it");
		CHECK(Extended.Contains(TypeCIndex));

		const typename Traits::FBitSet Reduced = BuilderAB - FTestElement_B::StaticStruct();
		INFO("Removing a type produces a value without it");
		CHECK_FALSE(Reduced.Contains(TypeBIndex));
		INFO("The reduced value keeps the other bits");
		CHECK(Reduced.Contains(TypeAIndex));
	}

	// the operators must not have mutated the containers the operands reference
	INFO("The left operand's contents are untouched");
	CHECK(SnapshotAB == typename Traits::FBitSet(BuilderAB));
	INFO("The right operand's contents are untouched");
	CHECK(SnapshotBC == typename Traits::FBitSet(BuilderBC));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Operators::Fragments", "[Mass][BitSetBuilder]")
{
	FFragmentTraits::FBitRegistry BitRegistry;
	// register types ahead of time to ensure a known order
	const int32 TypeAIndex = BitRegistry.RegisterType(FTestFragment_Float::StaticStruct());
	const int32 TypeBIndex = BitRegistry.RegisterType(FTestFragment_Int::StaticStruct());
	const int32 TypeCIndex = BitRegistry.RegisterType(FTestFragment_Bool::StaticStruct());

	RunBitSetBuilderOperatorsScenario<FFragmentTraits>(BitRegistry, TypeAIndex, TypeBIndex, TypeCIndex);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::Operators::Tags", "[Mass][BitSetBuilder]")
{
	FTagTraits::FBitRegistry BitRegistry;
	// register types ahead of time to ensure a known order
	const int32 TypeAIndex = BitRegistry.RegisterType(FTestTag_A::StaticStruct());
	const int32 TypeBIndex = BitRegistry.RegisterType(FTestTag_B::StaticStruct());
	const int32 TypeCIndex = BitRegistry.RegisterType(FTestTag_C::StaticStruct());

	RunBitSetBuilderOperatorsScenario<FTagTraits>(BitRegistry, TypeAIndex, TypeBIndex, TypeCIndex);
}

/**
 * Coverage for the callback form of ExportTypes, called through a const builder:
 * it has to visit exactly the set types, in ascending index order, and stop as soon as the callback returns false.
 */
template<typename Traits>
void RunBitSetBuilderExportTypesCallbackScenario(typename Traits::FBitRegistry& BitRegistry, const int32 TypeAIndex
	, const int32 TypeBIndex, const int32 TypeCIndex)
{
	using FTestElement_A = typename Traits::FTestElement_A;
	using FTestElement_B = typename Traits::FTestElement_B;
	using FTestElement_C = typename Traits::FTestElement_C;

	typename Traits::FBitSetFactory BitSetFactory = BitRegistry.MakeBuilder();
	typename Traits::FBitSetReader& BitSetReader = BitSetFactory;

	TArray<const UScriptStruct*> VisitedTypes;

	{
		BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
			{
				VisitedTypes.Add(Type);
				return true;
			});
		INFO("An empty set visits nothing");
		CHECK(VisitedTypes.IsEmpty());
	}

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

	{
		INFO("A type is readable back from its index through a const builder");
		CHECK(BitSetReader.GetTypeAtIndex(TypeAIndex) == FTestElement_A::StaticStruct());
		CHECK(BitSetReader.GetTypeAtIndex(TypeBIndex) == FTestElement_B::StaticStruct());
		CHECK(BitSetReader.GetTypeAtIndex(TypeCIndex) == FTestElement_C::StaticStruct());
	}

	{
		VisitedTypes.Reset();
		BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
			{
				VisitedTypes.Add(Type);
				return true;
			});
		INFO("Only the set types are visited, in ascending index order");
		REQUIRE(VisitedTypes.Num() == 2);
		CHECK(VisitedTypes[0] == LowestType);
		CHECK(VisitedTypes[1] == HighestType);
	}

	{
		VisitedTypes.Reset();
		BitSetReader.ExportTypes([&VisitedTypes](const UScriptStruct* Type)
			{
				VisitedTypes.Add(Type);
				return false;
			});
		INFO("Returning false from the callback stops the iteration");
		REQUIRE(VisitedTypes.Num() == 1);
		CHECK(VisitedTypes[0] == LowestType);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::ExportTypesCallback::Fragments", "[Mass][BitSetBuilder]")
{
	FFragmentTraits::FBitRegistry BitRegistry;
	const int32 TypeAIndex = BitRegistry.RegisterType(FTestFragment_Float::StaticStruct());
	const int32 TypeBIndex = BitRegistry.RegisterType(FTestFragment_Int::StaticStruct());
	const int32 TypeCIndex = BitRegistry.RegisterType(FTestFragment_Bool::StaticStruct());

	RunBitSetBuilderExportTypesCallbackScenario<FFragmentTraits>(BitRegistry, TypeAIndex, TypeBIndex, TypeCIndex);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::BitSetBuilder::ExportTypesCallback::Tags", "[Mass][BitSetBuilder]")
{
	FTagTraits::FBitRegistry BitRegistry;
	const int32 TypeAIndex = BitRegistry.RegisterType(FTestTag_A::StaticStruct());
	const int32 TypeBIndex = BitRegistry.RegisterType(FTestTag_B::StaticStruct());
	const int32 TypeCIndex = BitRegistry.RegisterType(FTestTag_C::StaticStruct());

	RunBitSetBuilderExportTypesCallbackScenario<FTagTraits>(BitRegistry, TypeAIndex, TypeBIndex, TypeCIndex);
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
