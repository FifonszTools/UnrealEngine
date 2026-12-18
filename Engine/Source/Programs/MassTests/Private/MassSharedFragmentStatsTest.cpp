// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "HAL/IConsoleManager.h"
#include "MassEntityLLTTypes.h"
#include "Mass/Debugger.h"
#include "Mass/EntityManager.h"
#include "Mass/SharedFragmentStats.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringOutputDevice.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "StructUtils/SharedStruct.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

namespace SharedFragmentStatsTest
{
	static SIZE_T MeasureManagerResourceSizeBytes(FMassEntityManager& EntityManager)
	{
		FResourceSizeEx ResourceSize(EResourceSizeMode::Exclusive);
		EntityManager.GetResourceSizeEx(ResourceSize);
		return ResourceSize.GetDedicatedSystemMemoryBytes();
	}
} // namespace SharedFragmentStatsTest

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::ResourceSizeCountsContainers", "[Mass][SharedFragmentStats]")
{
	using namespace SharedFragmentStatsTest;
	REQUIRE(EntityManager);

	const SIZE_T BaselineBytes = MeasureManagerResourceSizeBytes(*EntityManager);

	constexpr int32 NumUniqueConst = 16;
	for (int32 Index = 0; Index < NumUniqueConst; ++Index)
	{
		const FConstSharedStruct ConstShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(Index));
		CHECK(ConstShared.IsValid());
	}
	const SIZE_T AfterConstBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	const SIZE_T MinConstPayloadBytes = static_cast<SIZE_T>(NumUniqueConst) * sizeof(FTestConstSharedFragment_Int);
	CHECK(AfterConstBytes >= BaselineBytes + MinConstPayloadBytes);

	// Deduplicating existing values must not increase container memory.
	for (int32 Index = 0; Index < NumUniqueConst; ++Index)
	{
		const FConstSharedStruct DedupShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(Index));
		CHECK(DedupShared.IsValid());
	}
	const SIZE_T AfterDedupBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	CHECK(AfterDedupBytes == AfterConstBytes);

	// Mutable shared fragments are also counted.
	constexpr int32 NumUniqueShared = 8;
	for (int32 Index = 0; Index < NumUniqueShared; ++Index)
	{
		const FSharedStruct MutableShared = EntityManager->GetOrCreateSharedFragment(FTestSharedFragment_Int(Index));
		CHECK(MutableShared.IsValid());
	}
	const SIZE_T AfterSharedBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	CHECK(AfterSharedBytes >= AfterDedupBytes + static_cast<SIZE_T>(NumUniqueShared) * sizeof(FTestSharedFragment_Int));

	// Dynamic UPROPERTY containers (TArray, FString, TMap, TSet, fixed C-array, FInstancedStruct) are reflected in container size.
	FTestConstSharedFragment_DynamicMemory DynamicFragment;
	DynamicFragment.IntArray.SetNumZeroed(256);
	DynamicFragment.Label = FString::ChrN(128, TEXT('A'));
	DynamicFragment.StringMap.Add(1, FString::ChrN(64, TEXT('B')));
	DynamicFragment.IntSet.Reserve(32);
	DynamicFragment.IntSet.Add(7);
	DynamicFragment.FixedStrings[0] = FString::ChrN(48, TEXT('C'));
	DynamicFragment.FixedStrings[1] = FString::ChrN(48, TEXT('D'));
	DynamicFragment.NestedStruct.InitializeAs<FTestFragment_Large>(static_cast<uint8>(42));

	const FConstSharedStruct DynamicShared = EntityManager->GetOrCreateConstSharedFragment(DynamicFragment);
	CHECK(DynamicShared.IsValid());
	const SIZE_T AfterDynamicBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	const SIZE_T ExpectedMinDynamicBytes = DynamicFragment.IntArray.GetAllocatedSize()
		+ DynamicFragment.Label.GetAllocatedSize()
		+ DynamicFragment.FixedStrings[0].GetAllocatedSize()
		+ DynamicFragment.FixedStrings[1].GetAllocatedSize()
		+ sizeof(FTestFragment_Large);
	CHECK(AfterDynamicBytes >= AfterSharedBytes + ExpectedMinDynamicBytes);

	// Verify TMap reflected allocations independently.
	FTestConstSharedFragment_DynamicMemory MapOnlyFragment;
	for (int32 Index = 0; Index < 32; ++Index)
	{
		MapOnlyFragment.StringMap.Add(Index, FString::ChrN(32, TEXT('M')));
	}
	const FConstSharedStruct MapShared = EntityManager->GetOrCreateConstSharedFragment(MapOnlyFragment);
	CHECK(MapShared.IsValid());
	const SIZE_T AfterMapBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	const SIZE_T ExpectedMinMapBytes = sizeof(FTestConstSharedFragment_DynamicMemory)
		+ static_cast<SIZE_T>(32) * (sizeof(int32) + sizeof(FString) + static_cast<SIZE_T>(33) * sizeof(TCHAR));
	CHECK(AfterMapBytes >= AfterDynamicBytes + ExpectedMinMapBytes);

	// Verify TSet reflected allocations independently.
	FTestConstSharedFragment_DynamicMemory SetOnlyFragment;
	for (int32 Index = 0; Index < 256; ++Index)
	{
		SetOnlyFragment.IntSet.Add(Index);
	}
	const FConstSharedStruct SetShared = EntityManager->GetOrCreateConstSharedFragment(SetOnlyFragment);
	CHECK(SetShared.IsValid());
	const SIZE_T AfterSetBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	const SIZE_T ExpectedMinSetBytes = sizeof(FTestConstSharedFragment_DynamicMemory) + static_cast<SIZE_T>(256) * sizeof(int32);
	CHECK(AfterSetBytes >= AfterMapBytes + ExpectedMinSetBytes);

	// While IsProcessing() is true, GetResourceSizeEx skips reflected dynamic walks on mutable shared fragments to avoid racing async workers,
	// while still counting fixed block sizes and immutable const shared fragments.
	TArray<int32> MutablePayload;
	MutablePayload.SetNumZeroed(512);
	const SIZE_T MutableHeapBytes = MutablePayload.GetAllocatedSize();
	const FSharedStruct MutableArrayShared = EntityManager->GetOrCreateSharedFragment(FTestSharedFragment_Array(MoveTemp(MutablePayload)));
	CHECK(MutableArrayShared.IsValid());
	const SIZE_T BeforeProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	CHECK(BeforeProcessingBytes >= AfterSetBytes + sizeof(FTestSharedFragment_Array) + MutableHeapBytes);

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
		const SIZE_T DuringProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		CHECK(DuringProcessingBytes < BeforeProcessingBytes);
		CHECK((BeforeProcessingBytes - DuringProcessingBytes) >= MutableHeapBytes);
		CHECK(DuringProcessingBytes >= AfterSetBytes + sizeof(FTestSharedFragment_Array));
	}

	const SIZE_T AfterProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
	CHECK(AfterProcessingBytes == BeforeProcessingBytes);
}

#if WITH_MASSENTITY_DEBUG

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::PerValueUsageAndFanout", "[Mass][SharedFragmentStats]")
{
	REQUIRE(EntityManager);

	const FConstSharedStruct WellShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(100));
	const FConstSharedStruct SingleEntityA = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(201));
	const FConstSharedStruct SingleEntityB = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(202));
	const FConstSharedStruct Orphaned = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(999));
	(void)Orphaned;

	FMassArchetypeSharedFragmentValues WellSharedValues;
	WellSharedValues.Add(WellShared);
	WellSharedValues.Sort();

	TArray<FMassEntityHandle> WellSharedFloats;
	EntityManager->BatchCreateEntities(FloatsArchetype, WellSharedValues, 10, WellSharedFloats);
	TArray<FMassEntityHandle> WellSharedInts;
	EntityManager->BatchCreateEntities(IntsArchetype, WellSharedValues, 5, WellSharedInts);

	FMassArchetypeSharedFragmentValues SingleValuesA;
	SingleValuesA.Add(SingleEntityA);
	SingleValuesA.Sort();
	EntityManager->CreateEntity(FloatsArchetype, SingleValuesA);

	FMassArchetypeSharedFragmentValues SingleValuesB;
	SingleValuesB.Add(SingleEntityB);
	SingleValuesB.Sort();
	EntityManager->CreateEntity(FloatsArchetype, SingleValuesB);

	Debug::FSharedFragmentStats Stats;
	REQUIRE(FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

	const Debug::FSharedFragmentTypeStats* IntType = Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true);
	REQUIRE(IntType != nullptr);
	CHECK(IntType->NumValues == 4);
	CHECK(IntType->NumUnusedValues == 1);
	CHECK(IntType->NumSingleEntityValues == 2);
	CHECK(IntType->NumEntities == 17);
	CHECK(IntType->NumChunks == 4);
	CHECK(IntType->MinEntitiesPerActiveValue == 1);
	CHECK(IntType->MaxEntitiesPerActiveValue == 15);
	CHECK(IntType->CountLowFanoutValues(4) == 2);

	REQUIRE(IntType->Values.Num() == 4);
	CHECK(IntType->Values[0].IsUnused());
	CHECK(IntType->Values[0].NumChunks == 0);
	CHECK(IntType->Values[0].NumArchetypes == 0);
	CHECK(IntType->Values[3].NumEntities == 15);
	CHECK(IntType->Values[3].NumChunks == 2);
	CHECK(IntType->Values[3].NumArchetypes == 2);
	CHECK(IntType->Values[3].bIsHostedInContainer);

	REQUIRE(Stats.Archetypes.Num() == 2);
	const FMassArchetypeHandle FragmentedHandle = EntityManager->GetArchetypeForEntity(WellSharedFloats[0]);
	const Debug::FSharedFragmentArchetypeStats* FragmentedArch = Stats.Archetypes.FindByPredicate(
		[&FragmentedHandle](const Debug::FSharedFragmentArchetypeStats& Entry)
		{
			return Entry.Archetype == FragmentedHandle;
		});
	REQUIRE(FragmentedArch != nullptr);
	CHECK(FragmentedArch->NumValuesGroups == 3);
	CHECK(FragmentedArch->NumSingleEntityChunks == 2);
	CHECK(FragmentedArch->ActiveChunkOccupancy > 0.0f);
	CHECK(FragmentedArch->ActiveChunkOccupancy < 1.0f);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::MultiFragmentTupleCardinality", "[Mass][SharedFragmentStats]")
{
	REQUIRE(EntityManager);

	constexpr int32 NumEntities = 6;
	const FConstSharedStruct CommonMesh = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Float(1.0f));
	TArray<FMassEntityHandle> CreatedEntities;
	CreatedEntities.Reserve(NumEntities);

	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		const FConstSharedStruct UniqueOverride = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(Index));
		FMassArchetypeSharedFragmentValues Values;
		Values.Add(CommonMesh);
		Values.Add(UniqueOverride);
		Values.Sort();
		CreatedEntities.Add(EntityManager->CreateEntity(FloatsArchetype, Values));
	}

	Debug::FSharedFragmentStats Stats;
	REQUIRE(FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

	const Debug::FSharedFragmentTypeStats* CommonStats = Stats.FindType(FTestConstSharedFragment_Float::StaticStruct(), /*bIsConst=*/true);
	const Debug::FSharedFragmentTypeStats* CulpritStats = Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true);
	REQUIRE(CommonStats != nullptr);
	REQUIRE(CulpritStats != nullptr);

	CHECK(CommonStats->NumValues == 1);
	CHECK(CommonStats->NumSingleEntityValues == 0);
	CHECK(CommonStats->NumChunks == NumEntities);

	CHECK(CulpritStats->NumValues == NumEntities);
	CHECK(CulpritStats->NumSingleEntityValues == NumEntities);

	const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(CreatedEntities[0]);
	Debug::FSharedFragmentArchetypeStats SingleArchStats;
	FMassDebugger::GetArchetypeSharedFragmentStats(ArchetypeHandle, SingleArchStats);
	CHECK(SingleArchStats.NumValuesGroups == NumEntities);
	CHECK(SingleArchStats.NumSingleEntityChunks == NumEntities);
	REQUIRE(SingleArchStats.FragmentCardinalities.Num() == 2);
	CHECK(SingleArchStats.FragmentCardinalities[0].FragmentName == FTestConstSharedFragment_Int::StaticStruct()->GetFName());
	CHECK(SingleArchStats.FragmentCardinalities[0].NumDistinctValues == NumEntities);
	CHECK(SingleArchStats.FragmentCardinalities[1].NumDistinctValues == 1);

	// Aliasing self-refresh must preserve the input handle instead of clearing it when resetting OutStats.
	FMassDebugger::GetArchetypeSharedFragmentStats(SingleArchStats.Archetype, SingleArchStats);
	CHECK(SingleArchStats.Archetype == ArchetypeHandle);
	CHECK(SingleArchStats.NumValuesGroups == NumEntities);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::OversizedDynamicArrayValueDetected", "[Mass][SharedFragmentStats]")
{
	REQUIRE(EntityManager);

	FTestConstSharedFragment_DynamicMemory LargeFragment;
	LargeFragment.IntArray.SetNumZeroed(128);
	LargeFragment.Label = FString::ChrN(64, TEXT('X'));
	LargeFragment.StringMap.Add(1, FString::ChrN(32, TEXT('Y')));
	LargeFragment.IntSet.Add(42);
	LargeFragment.FixedStrings[0] = FString::ChrN(32, TEXT('Z'));
	LargeFragment.NestedStruct.InitializeAs<FTestFragment_Large>(static_cast<uint8>(7));

	const FConstSharedStruct LargeShared = EntityManager->GetOrCreateConstSharedFragment(LargeFragment);
	FMassArchetypeSharedFragmentValues Values;
	Values.Add(LargeShared);
	Values.Sort();
	EntityManager->CreateEntity(FloatsArchetype, Values);

	Debug::FSharedFragmentStats Stats;
	REQUIRE(FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

	const Debug::FSharedFragmentTypeStats* DynamicType = Stats.FindType(FTestConstSharedFragment_DynamicMemory::StaticStruct(), /*bIsConst=*/true);
	REQUIRE(DynamicType != nullptr);
	REQUIRE(DynamicType->Values.Num() == 1);

	const Debug::FSharedFragmentValueStats& ValueStats = DynamicType->Values[0];
	const SIZE_T ExpectedMinBytes = LargeFragment.IntArray.GetAllocatedSize() + LargeFragment.Label.GetAllocatedSize() + sizeof(FTestFragment_Large);
	CHECK(ValueStats.EstimatedSizeBytes > ValueStats.StructSizeBytes + ExpectedMinBytes);
	CHECK(ValueStats.IsOversizedLowFanout(/*MinBytes=*/512, /*MaxEntities=*/4));
	CHECK(DynamicType->CountOversizedLowFanoutValues(/*MinBytes=*/512, /*MaxEntities=*/4) == 1);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::NeutralizedAndProcessingGuard", "[Mass][SharedFragmentStats]")
{
	REQUIRE(EntityManager);

	const FConstSharedStruct ToNeutralize = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(77));
	UE::StructUtils::Private::NeutralizeSharedStructMemory(ToNeutralize);

	Debug::FSharedFragmentStats Stats;
	REQUIRE(FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));
	CHECK(Stats.NumNeutralizedConstValues == 1);
	CHECK(Stats.FindType(FNeutralizedStructSentinel::StaticStruct(), /*bIsConst=*/true) == nullptr);
	CHECK(Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true) == nullptr);

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
		CHECK_FALSE(FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

		FStringOutputDevice Output;
		CHECK_FALSE(FMassDebugger::PrintSharedFragmentStats(*EntityManager, Output));
		CHECK(Output.Contains(TEXT("skipped, the entity manager is processing")));
	}

	// Refusal before Initialize and after Deinitialize.
	{
		const TSharedRef<FMassEntityManager> LifecycleManager = MakeShared<FMassEntityManager>(nullptr);
		Debug::FSharedFragmentStats LifecycleStats;
		CHECK_FALSE(FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));

		FStringOutputDevice UninitOutput;
		CHECK_FALSE(FMassDebugger::PrintSharedFragmentStats(*LifecycleManager, UninitOutput));
		CHECK(UninitOutput.Contains(TEXT("skipped, the entity manager is not initialized")));

		FMassEntityManagerStorageInitParams InitParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
		InitParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
#endif
		LifecycleManager->Initialize(InitParams);
		const FConstSharedStruct LifecycleShared = LifecycleManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(13));
		CHECK(LifecycleShared.IsValid());
		CHECK(FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));

		LifecycleManager->Deinitialize();
		CHECK_FALSE(FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::SharedFragmentStats::PrintFormatAndDebugPrintArchetype", "[Mass][SharedFragmentStats]")
{
	REQUIRE(EntityManager);

	FTestConstSharedFragment_DynamicMemory LargeFragment;
	LargeFragment.IntArray.SetNumZeroed(64);
	const FConstSharedStruct LargeShared = EntityManager->GetOrCreateConstSharedFragment(LargeFragment);

	FTestConstSharedFragment_DynamicMemory UnusedOversizedA;
	UnusedOversizedA.IntArray.SetNumZeroed(128);
	const FConstSharedStruct UnusedSharedA = EntityManager->GetOrCreateConstSharedFragment(UnusedOversizedA);
	CHECK(UnusedSharedA.IsValid());

	FTestConstSharedFragment_DynamicMemory UnusedOversizedB;
	UnusedOversizedB.IntArray.SetNumZeroed(96);
	const FConstSharedStruct UnusedSharedB = EntityManager->GetOrCreateConstSharedFragment(UnusedOversizedB);
	CHECK(UnusedSharedB.IsValid());

	const FConstSharedStruct CommonShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(5));

	FMassArchetypeSharedFragmentValues Values;
	Values.Add(LargeShared);
	Values.Add(CommonShared);
	Values.Sort();
	const FMassEntityHandle CreatedEntity = EntityManager->CreateEntity(FloatsArchetype, Values);
	const FMassArchetypeHandle CreatedArchetype = EntityManager->GetArchetypeForEntity(CreatedEntity);
	const uint32 CompositionHash = EntityManager->GetArchetypeComposition(CreatedArchetype).CalculateHash();
	const FString ExpectedHashToken = FString::Printf(TEXT("[%s]"), *BytesToHexLower(reinterpret_cast<const uint8*>(&CompositionHash), sizeof(CompositionHash)));

	IConsoleVariable* OversizedCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.debug.SharedFragmentOversizedBytesThreshold"));
	IConsoleVariable* LowFanoutCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.debug.SharedFragmentLowFanoutThreshold"));
	IConsoleVariable* MaxValuesCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.debug.SharedFragmentMaxValuesPerType"));
	const int32 PrevOversized = OversizedCVar ? OversizedCVar->GetInt() : 64;
	const int32 PrevLowFanout = LowFanoutCVar ? LowFanoutCVar->GetInt() : 4;
	const int32 PrevMaxValues = MaxValuesCVar ? MaxValuesCVar->GetInt() : 10;
	const EConsoleVariableFlags OversizedPriority = OversizedCVar
		? static_cast<EConsoleVariableFlags>(OversizedCVar->GetFlags() & ECVF_SetByMask)
		: ECVF_Default;
	const EConsoleVariableFlags LowFanoutPriority = LowFanoutCVar
		? static_cast<EConsoleVariableFlags>(LowFanoutCVar->GetFlags() & ECVF_SetByMask)
		: ECVF_Default;
	const EConsoleVariableFlags MaxValuesPriority = MaxValuesCVar
		? static_cast<EConsoleVariableFlags>(MaxValuesCVar->GetFlags() & ECVF_SetByMask)
		: ECVF_Default;
	if (OversizedCVar)
	{
		OversizedCVar->Set(64, OversizedPriority);
	}
	if (LowFanoutCVar)
	{
		LowFanoutCVar->Set(4, LowFanoutPriority);
	}
	if (MaxValuesCVar)
	{
		MaxValuesCVar->Set(10, MaxValuesPriority);
	}
	ON_SCOPE_EXIT
	{
		if (OversizedCVar)
		{
			OversizedCVar->Set(PrevOversized, OversizedPriority);
		}
		if (LowFanoutCVar)
		{
			LowFanoutCVar->Set(PrevLowFanout, LowFanoutPriority);
		}
		if (MaxValuesCVar)
		{
			MaxValuesCVar->Set(PrevMaxValues, MaxValuesPriority);
		}
	};

	FStringOutputDevice StatsOutput;
	REQUIRE(FMassDebugger::PrintSharedFragmentStats(*EntityManager, StatsOutput));
	CHECK(StatsOutput.Contains(TEXT("constContainerBytes=")));
	CHECK(StatsOutput.Contains(TEXT("[OVERSIZED_LOW_FANOUT]")));
	CHECK(StatsOutput.Contains(TEXT("[UNUSED] [OVERSIZED_LOW_FANOUT]")));
	CHECK(StatsOutput.Contains(ExpectedHashToken));
	CHECK(StatsOutput.Contains(TEXT("activeOccupancy=")));
	CHECK(StatsOutput.Contains(TEXT("cardinalities=[")));

	if (MaxValuesCVar)
	{
		MaxValuesCVar->Set(1, MaxValuesPriority);
		FStringOutputDevice CappedOutput;
		REQUIRE(FMassDebugger::PrintSharedFragmentStats(*EntityManager, CappedOutput));
		CHECK(CappedOutput.Contains(TEXT("entities=1 chunks=1")));
		CHECK_FALSE(CappedOutput.Contains(TEXT("[UNUSED] [OVERSIZED_LOW_FANOUT]")));
		CHECK(CappedOutput.Contains(TEXT("2 more flagged value(s) omitted")));
	}

	FStringOutputDevice ArchetypeOutput;
	EntityManager->DebugPrintArchetypes(ArchetypeOutput, /*bIncludeEmpty=*/false);
	CHECK(ArchetypeOutput.Contains(TEXT("1 single-entity chunk(s)")));
	CHECK(ArchetypeOutput.Contains(TEXT("% occupancy)")));
}

#endif // WITH_MASSENTITY_DEBUG

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
