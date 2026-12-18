// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "HAL/IConsoleManager.h"
#include "MassEntityTestTypes.h"
#include "Mass/Debugger.h"
#include "Mass/EntityManager.h"
#include "Mass/SharedFragmentStats.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringOutputDevice.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "StructUtils/SharedStruct.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace FMassSharedFragmentStatsTest
{

static SIZE_T MeasureManagerResourceSizeBytes(FMassEntityManager& EntityManager)
{
	FResourceSizeEx ResourceSize(EResourceSizeMode::Exclusive);
	EntityManager.GetResourceSizeEx(ResourceSize);
	return ResourceSize.GetDedicatedSystemMemoryBytes();
}

// GetResourceSizeEx counts both shared-fragment containers, dynamic UPROPERTY allocations, and deduplication.
struct FSharedFragmentStats_ResourceSizeCountsContainers : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const SIZE_T BaselineBytes = MeasureManagerResourceSizeBytes(*EntityManager);

		constexpr int32 NumUniqueConst = 16;
		for (int32 Index = 0; Index < NumUniqueConst; ++Index)
		{
			const FConstSharedStruct ConstShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(Index));
			AITEST_TRUE("Created const shared fragment is valid", ConstShared.IsValid());
		}
		const SIZE_T AfterConstBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		const SIZE_T MinConstPayloadBytes = static_cast<SIZE_T>(NumUniqueConst) * sizeof(FTestConstSharedFragment_Int);
		AITEST_TRUE("Adding unique const shared fragments increases GetResourceSizeEx by at least their payload size"
			, AfterConstBytes >= BaselineBytes + MinConstPayloadBytes);

		// Deduplicating existing values must not increase container memory.
		for (int32 Index = 0; Index < NumUniqueConst; ++Index)
		{
			const FConstSharedStruct DedupShared = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(Index));
			AITEST_TRUE("Deduplicated const shared fragment is valid", DedupShared.IsValid());
		}
		const SIZE_T AfterDedupBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		AITEST_EQUAL("Deduplicated const shared values add zero container bytes", AfterDedupBytes, AfterConstBytes);

		// Mutable shared fragments are also counted.
		constexpr int32 NumUniqueShared = 8;
		for (int32 Index = 0; Index < NumUniqueShared; ++Index)
		{
			const FSharedStruct MutableShared = EntityManager->GetOrCreateSharedFragment(FTestSharedFragment_Int(Index));
			AITEST_TRUE("Created mutable shared fragment is valid", MutableShared.IsValid());
		}
		const SIZE_T AfterSharedBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		AITEST_TRUE("Adding unique mutable shared fragments increases GetResourceSizeEx"
			, AfterSharedBytes >= AfterDedupBytes + static_cast<SIZE_T>(NumUniqueShared) * sizeof(FTestSharedFragment_Int));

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
		AITEST_TRUE("Created dynamic const shared fragment is valid", DynamicShared.IsValid());
		const SIZE_T AfterDynamicBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		const SIZE_T ExpectedMinDynamicBytes = DynamicFragment.IntArray.GetAllocatedSize()
			+ DynamicFragment.Label.GetAllocatedSize()
			+ DynamicFragment.FixedStrings[0].GetAllocatedSize()
			+ DynamicFragment.FixedStrings[1].GetAllocatedSize()
			+ sizeof(FTestFragment_Large);
		AITEST_TRUE("Reflected dynamic heap allocations inside shared structs are included in GetResourceSizeEx"
			, AfterDynamicBytes >= AfterSharedBytes + ExpectedMinDynamicBytes);

		// Verify TMap reflected allocations independently.
		FTestConstSharedFragment_DynamicMemory MapOnlyFragment;
		for (int32 Index = 0; Index < 32; ++Index)
		{
			MapOnlyFragment.StringMap.Add(Index, FString::ChrN(32, TEXT('M')));
		}
		const FConstSharedStruct MapShared = EntityManager->GetOrCreateConstSharedFragment(MapOnlyFragment);
		AITEST_TRUE("Created map const shared fragment is valid", MapShared.IsValid());
		const SIZE_T AfterMapBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		const SIZE_T ExpectedMinMapBytes = sizeof(FTestConstSharedFragment_DynamicMemory)
			+ static_cast<SIZE_T>(32) * (sizeof(int32) + sizeof(FString) + static_cast<SIZE_T>(33) * sizeof(TCHAR));
		AITEST_TRUE("Reflected TMap allocations are included in GetResourceSizeEx"
			, AfterMapBytes >= AfterDynamicBytes + ExpectedMinMapBytes);

		// Verify TSet reflected allocations independently.
		FTestConstSharedFragment_DynamicMemory SetOnlyFragment;
		for (int32 Index = 0; Index < 256; ++Index)
		{
			SetOnlyFragment.IntSet.Add(Index);
		}
		const FConstSharedStruct SetShared = EntityManager->GetOrCreateConstSharedFragment(SetOnlyFragment);
		AITEST_TRUE("Created set const shared fragment is valid", SetShared.IsValid());
		const SIZE_T AfterSetBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		const SIZE_T ExpectedMinSetBytes = sizeof(FTestConstSharedFragment_DynamicMemory) + static_cast<SIZE_T>(256) * sizeof(int32);
		AITEST_TRUE("Reflected TSet allocations are included in GetResourceSizeEx"
			, AfterSetBytes >= AfterMapBytes + ExpectedMinSetBytes);

		// While IsProcessing() is true, GetResourceSizeEx skips reflected dynamic walks on mutable shared fragments to avoid racing async workers,
		// while still counting fixed block sizes and immutable const shared fragments.
		TArray<int32> MutablePayload;
		MutablePayload.SetNumZeroed(512);
		const SIZE_T MutableHeapBytes = MutablePayload.GetAllocatedSize();
		const FSharedStruct MutableArrayShared = EntityManager->GetOrCreateSharedFragment(FTestSharedFragment_Array(MoveTemp(MutablePayload)));
		AITEST_TRUE("Created mutable array shared fragment is valid", MutableArrayShared.IsValid());
		const SIZE_T BeforeProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		AITEST_TRUE("Mutable shared fragment dynamic array is counted outside processing"
			, BeforeProcessingBytes >= AfterSetBytes + sizeof(FTestSharedFragment_Array) + MutableHeapBytes);

		{
			const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
			const SIZE_T DuringProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
			AITEST_TRUE("GetResourceSizeEx skips mutable dynamic walk while processing"
				, DuringProcessingBytes < BeforeProcessingBytes && (BeforeProcessingBytes - DuringProcessingBytes) >= MutableHeapBytes);
			AITEST_TRUE("GetResourceSizeEx retains fixed block and const shared accounting while processing"
				, DuringProcessingBytes >= AfterSetBytes + sizeof(FTestSharedFragment_Array));
		}

		const SIZE_T AfterProcessingBytes = MeasureManagerResourceSizeBytes(*EntityManager);
		AITEST_EQUAL("GetResourceSizeEx restores mutable dynamic accounting after processing", AfterProcessingBytes, BeforeProcessingBytes);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_ResourceSizeCountsContainers, "System.Mass.SharedFragmentStats.ResourceSizeCountsContainers");

#if WITH_MASSENTITY_DEBUG

// Per-value entities, chunks, archetypes, unused container entries, and low-fanout/occupancy rollups.
struct FSharedFragmentStats_PerValueUsageAndFanout : FEntityTestBase
{
	virtual bool InstantTest() override
	{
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

		UE::Mass::Debug::FSharedFragmentStats Stats;
		AITEST_TRUE("Gathering shared fragment stats outside processing succeeds", FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

		const UE::Mass::Debug::FSharedFragmentTypeStats* IntType = Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true);
		AITEST_NOT_NULL("Const shared int type has a row", IntType);
		AITEST_EQUAL("Total values includes active and orphaned entries", IntType->NumValues, 4);
		AITEST_EQUAL("Orphaned value counted as unused", IntType->NumUnusedValues, 1);
		AITEST_EQUAL("Two values serve exactly one entity", IntType->NumSingleEntityValues, 2);
		AITEST_EQUAL("Total entities across all values", IntType->NumEntities, 17);
		AITEST_EQUAL("Total chunks across all values", IntType->NumChunks, 4);
		AITEST_EQUAL("Min entities per active value excludes unused value", IntType->MinEntitiesPerActiveValue, 1);
		AITEST_EQUAL("Max entities per active value", IntType->MaxEntitiesPerActiveValue, 15);
		AITEST_EQUAL("Low-fanout count excludes unused value", IntType->CountLowFanoutValues(4), 2);

		// Values are sorted ascending by NumEntities: [0 (orphaned), 1, 1, 15].
		AITEST_EQUAL("Values array has 4 entries", IntType->Values.Num(), 4);
		AITEST_TRUE("First value is unused", IntType->Values[0].IsUnused());
		AITEST_EQUAL("Orphaned value has 0 chunks and 0 archetypes", IntType->Values[0].NumChunks, 0);
		AITEST_EQUAL("Orphaned value has 0 archetypes", IntType->Values[0].NumArchetypes, 0);
		AITEST_EQUAL("Well-shared value serves 15 entities", IntType->Values[3].NumEntities, 15);
		AITEST_EQUAL("Well-shared value spans 2 chunks", IntType->Values[3].NumChunks, 2);
		AITEST_EQUAL("Well-shared value spans 2 distinct archetypes", IntType->Values[3].NumArchetypes, 2);
		AITEST_TRUE("Container-hosted values are marked hosted", IntType->Values[3].bIsHostedInContainer);

		// Verify archetype-level occupancy & single-entity chunks on the fragmented Floats+ConstSharedInt archetype.
		AITEST_EQUAL("Two archetypes carry shared fragments", Stats.Archetypes.Num(), 2);
		const FMassArchetypeHandle FragmentedHandle = EntityManager->GetArchetypeForEntity(WellSharedFloats[0]);
		const UE::Mass::Debug::FSharedFragmentArchetypeStats* FragmentedArch = Stats.Archetypes.FindByPredicate(
			[&FragmentedHandle](const UE::Mass::Debug::FSharedFragmentArchetypeStats& Entry)
			{
				return Entry.Archetype == FragmentedHandle;
			});
		AITEST_NOT_NULL("Fragmented archetype is reported", FragmentedArch);
		AITEST_EQUAL("Three distinct values groups in fragmented archetype", FragmentedArch->NumValuesGroups, 3);
		AITEST_EQUAL("Two single-entity chunks in fragmented archetype", FragmentedArch->NumSingleEntityChunks, 2);
		AITEST_TRUE("Active chunk occupancy is strictly between 0 and 1", FragmentedArch->ActiveChunkOccupancy > 0.0f && FragmentedArch->ActiveChunkOccupancy < 1.0f);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_PerValueUsageAndFanout, "System.Mass.SharedFragmentStats.PerValueUsageAndFanout");

// Multi-fragment tuple: 1 shared mesh-like value + N unique override-like values identifies the high-cardinality culprit.
struct FSharedFragmentStats_MultiFragmentTupleCardinality : FEntityTestBase
{
	virtual bool InstantTest() override
	{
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

		UE::Mass::Debug::FSharedFragmentStats Stats;
		AITEST_TRUE("Gathering shared fragment stats succeeds", FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

		const UE::Mass::Debug::FSharedFragmentTypeStats* CommonStats = Stats.FindType(FTestConstSharedFragment_Float::StaticStruct(), /*bIsConst=*/true);
		const UE::Mass::Debug::FSharedFragmentTypeStats* CulpritStats = Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true);
		AITEST_NOT_NULL("Common fragment has a row", CommonStats);
		AITEST_NOT_NULL("Culprit fragment has a row", CulpritStats);

		AITEST_EQUAL("Common fragment has 1 value serving all entities", CommonStats->NumValues, 1);
		AITEST_EQUAL("Common fragment has 0 single-entity values", CommonStats->NumSingleEntityValues, 0);
		AITEST_EQUAL("Common fragment spans all chunks caused by sibling", CommonStats->NumChunks, NumEntities);

		AITEST_EQUAL("Culprit fragment has N distinct values", CulpritStats->NumValues, NumEntities);
		AITEST_EQUAL("Every culprit value serves 1 entity", CulpritStats->NumSingleEntityValues, NumEntities);

		const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(CreatedEntities[0]);
		UE::Mass::Debug::FSharedFragmentArchetypeStats SingleArchStats;
		FMassDebugger::GetArchetypeSharedFragmentStats(ArchetypeHandle, SingleArchStats);
		AITEST_EQUAL("Archetype reports N values groups", SingleArchStats.NumValuesGroups, NumEntities);
		AITEST_EQUAL("Archetype reports N single-entity chunks", SingleArchStats.NumSingleEntityChunks, NumEntities);
		AITEST_EQUAL("Two fragment cardinalities recorded", SingleArchStats.FragmentCardinalities.Num(), 2);
		AITEST_EQUAL("Highest-cardinality culprit is ranked first", SingleArchStats.FragmentCardinalities[0].FragmentName, FTestConstSharedFragment_Int::StaticStruct()->GetFName());
		AITEST_EQUAL("Culprit cardinality equals N", SingleArchStats.FragmentCardinalities[0].NumDistinctValues, NumEntities);
		AITEST_EQUAL("Common sibling cardinality equals 1", SingleArchStats.FragmentCardinalities[1].NumDistinctValues, 1);

		// Aliasing self-refresh must preserve the input handle instead of clearing it when resetting OutStats.
		FMassDebugger::GetArchetypeSharedFragmentStats(SingleArchStats.Archetype, SingleArchStats);
		AITEST_TRUE("Aliased GetArchetypeSharedFragmentStats preserves archetype handle", SingleArchStats.Archetype == ArchetypeHandle);
		AITEST_EQUAL("Aliased GetArchetypeSharedFragmentStats preserves values groups", SingleArchStats.NumValuesGroups, NumEntities);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_MultiFragmentTupleCardinality, "System.Mass.SharedFragmentStats.MultiFragmentTupleCardinality");

// Oversized dynamic array/string/map/set/instanced values serving few entities are measured and flagged.
struct FSharedFragmentStats_OversizedDynamicArrayValueDetected : FEntityTestBase
{
	virtual bool InstantTest() override
	{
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

		UE::Mass::Debug::FSharedFragmentStats Stats;
		AITEST_TRUE("Gathering shared fragment stats succeeds", FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

		const UE::Mass::Debug::FSharedFragmentTypeStats* DynamicType = Stats.FindType(FTestConstSharedFragment_DynamicMemory::StaticStruct(), /*bIsConst=*/true);
		AITEST_NOT_NULL("Dynamic shared fragment type has a row", DynamicType);
		AITEST_EQUAL("One value recorded", DynamicType->Values.Num(), 1);

		const UE::Mass::Debug::FSharedFragmentValueStats& ValueStats = DynamicType->Values[0];
		const SIZE_T ExpectedMinBytes = LargeFragment.IntArray.GetAllocatedSize() + LargeFragment.Label.GetAllocatedSize() + sizeof(FTestFragment_Large);
		AITEST_TRUE("EstimatedSizeBytes includes dynamic container allocations beyond fixed StructSizeBytes"
			, ValueStats.EstimatedSizeBytes > ValueStats.StructSizeBytes + ExpectedMinBytes);
		AITEST_TRUE("Oversized low-fanout predicate triggers for large 1-entity value"
			, ValueStats.IsOversizedLowFanout(/*MinBytes=*/512, /*MaxEntities=*/4));
		AITEST_EQUAL("Type rollup counts 1 oversized low-fanout value", DynamicType->CountOversizedLowFanoutValues(/*MinBytes=*/512, /*MaxEntities=*/4), 1);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_OversizedDynamicArrayValueDetected, "System.Mass.SharedFragmentStats.OversizedDynamicArrayValueDetected");

// Neutralized tombstones are separated from live/unused types, and stats refuse while IsProcessing().
struct FSharedFragmentStats_NeutralizedAndProcessingGuard : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		const FConstSharedStruct ToNeutralize = EntityManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(77));
		UE::StructUtils::Private::NeutralizeSharedStructMemory(ToNeutralize);

		UE::Mass::Debug::FSharedFragmentStats Stats;
		AITEST_TRUE("Gathering shared fragment stats outside processing succeeds", FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));
		AITEST_EQUAL("Neutralized const value counted separately", Stats.NumNeutralizedConstValues, 1);
		AITEST_NULL("Neutralized sentinel does not appear as a regular shared fragment type"
			, Stats.FindType(FNeutralizedStructSentinel::StaticStruct(), /*bIsConst=*/true));
		AITEST_NULL("Neutralized original type has no live values", Stats.FindType(FTestConstSharedFragment_Int::StaticStruct(), /*bIsConst=*/true));

		// Refusal while processing.
		{
			const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager->NewProcessingScope();
			AITEST_FALSE("GetSharedFragmentStats refuses while processing", FMassDebugger::GetSharedFragmentStats(*EntityManager, Stats));

			FStringOutputDevice Output;
			AITEST_FALSE("PrintSharedFragmentStats refuses while processing", FMassDebugger::PrintSharedFragmentStats(*EntityManager, Output));
			AITEST_TRUE("Refusal message logged", Output.Contains(TEXT("skipped, the entity manager is processing")));
		}

		// Refusal before Initialize and after Deinitialize.
		{
			const TSharedRef<FMassEntityManager> LifecycleManager = MakeShared<FMassEntityManager>(nullptr);
			UE::Mass::Debug::FSharedFragmentStats LifecycleStats;
			AITEST_FALSE("GetSharedFragmentStats refuses before Initialize", FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));

			FStringOutputDevice UninitOutput;
			AITEST_FALSE("PrintSharedFragmentStats refuses before Initialize", FMassDebugger::PrintSharedFragmentStats(*LifecycleManager, UninitOutput));
			AITEST_TRUE("Not-initialized refusal message logged", UninitOutput.Contains(TEXT("skipped, the entity manager is not initialized")));

			FMassEntityManagerStorageInitParams InitParams;
#if WITH_MASS_CONCURRENT_RESERVE
			InitParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
			InitParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
#endif
			LifecycleManager->Initialize(InitParams);
			const FConstSharedStruct LifecycleShared = LifecycleManager->GetOrCreateConstSharedFragment(FTestConstSharedFragment_Int(13));
			AITEST_TRUE("Created lifecycle const shared fragment is valid", LifecycleShared.IsValid());
			AITEST_TRUE("GetSharedFragmentStats succeeds while initialized", FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));

			LifecycleManager->Deinitialize();
			AITEST_FALSE("GetSharedFragmentStats refuses after Deinitialize", FMassDebugger::GetSharedFragmentStats(*LifecycleManager, LifecycleStats));
		}

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_NeutralizedAndProcessingGuard, "System.Mass.SharedFragmentStats.NeutralizedAndProcessingGuard");

// Pins PrintSharedFragmentStats output format and DebugPrintArchetype per-group occupancy line.
struct FSharedFragmentStats_PrintFormatAndDebugPrintArchetype : FEntityTestBase
{
	virtual bool InstantTest() override
	{
		FTestConstSharedFragment_DynamicMemory LargeFragment;
		LargeFragment.IntArray.SetNumZeroed(64);
		const FConstSharedStruct LargeShared = EntityManager->GetOrCreateConstSharedFragment(LargeFragment);

		FTestConstSharedFragment_DynamicMemory UnusedOversizedA;
		UnusedOversizedA.IntArray.SetNumZeroed(128);
		const FConstSharedStruct UnusedSharedA = EntityManager->GetOrCreateConstSharedFragment(UnusedOversizedA);
		AITEST_TRUE("Created first unused oversized const shared fragment is valid", UnusedSharedA.IsValid());

		FTestConstSharedFragment_DynamicMemory UnusedOversizedB;
		UnusedOversizedB.IntArray.SetNumZeroed(96);
		const FConstSharedStruct UnusedSharedB = EntityManager->GetOrCreateConstSharedFragment(UnusedOversizedB);
		AITEST_TRUE("Created second unused oversized const shared fragment is valid", UnusedSharedB.IsValid());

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
		AITEST_TRUE("PrintSharedFragmentStats succeeds outside processing", FMassDebugger::PrintSharedFragmentStats(*EntityManager, StatsOutput));
		AITEST_INFO(FString::Printf(TEXT("PrintSharedFragmentStats output:\n%s"), *StatsOutput));
		AITEST_TRUE("Header prints container byte totals", StatsOutput.Contains(TEXT("constContainerBytes=")));
		AITEST_TRUE("Dynamic type row prints oversized flag", StatsOutput.Contains(TEXT("[OVERSIZED_LOW_FANOUT]")));
		AITEST_TRUE("Oversized unused value keeps UNUSED flag visible alongside OVERSIZED_LOW_FANOUT"
			, StatsOutput.Contains(TEXT("[UNUSED] [OVERSIZED_LOW_FANOUT]")));
		AITEST_TRUE("Archetype row prints composition hash", StatsOutput.Contains(ExpectedHashToken));
		AITEST_TRUE("Archetype row prints activeOccupancy and cardinalities", StatsOutput.Contains(TEXT("activeOccupancy=")) && StatsOutput.Contains(TEXT("cardinalities=[")));

		if (MaxValuesCVar)
		{
			MaxValuesCVar->Set(1, MaxValuesPriority);
			FStringOutputDevice CappedOutput;
			AITEST_TRUE("Capped PrintSharedFragmentStats succeeds", FMassDebugger::PrintSharedFragmentStats(*EntityManager, CappedOutput));
			AITEST_TRUE("Capped output prioritizes active low-fanout value over unused entries", CappedOutput.Contains(TEXT("entities=1 chunks=1")));
			AITEST_FALSE("Capped output does not let unused values crowd out the active value", CappedOutput.Contains(TEXT("[UNUSED] [OVERSIZED_LOW_FANOUT]")));
			AITEST_TRUE("Capped output prints omitted flagged value count", CappedOutput.Contains(TEXT("2 more flagged value(s) omitted")));
		}

		FStringOutputDevice ArchetypeOutput;
		EntityManager->DebugPrintArchetypes(ArchetypeOutput, /*bIncludeEmpty=*/false);
		AITEST_INFO(FString::Printf(TEXT("DebugPrintArchetypes output:\n%s"), *ArchetypeOutput));
		AITEST_TRUE("DebugPrintArchetype reports single-entity chunks in Values Groups header"
			, ArchetypeOutput.Contains(TEXT("1 single-entity chunk(s)")));
		AITEST_TRUE("DebugPrintArchetype reports per-group occupancy percentage"
			, ArchetypeOutput.Contains(TEXT("% occupancy)")));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSharedFragmentStats_PrintFormatAndDebugPrintArchetype, "System.Mass.SharedFragmentStats.PrintFormatAndDebugPrintArchetype");

#endif // WITH_MASSENTITY_DEBUG

} // namespace FMassSharedFragmentStatsTest

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
