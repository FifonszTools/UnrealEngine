// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityEQSSpawnPointsGenerator.h"
#include "MassEntityZoneGraphSpawnPointsGenerator.h"
#include "MassSpawnerTypes.h"
#include "Math/RandomStream.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "ZoneGraphData.h"
#include "ZoneGraphSubsystem.h"
#include "ZoneGraphTypes.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Spawner::Tests
{

struct FZoneGraphGeneratorAccess : UMassEntityZoneGraphSpawnPointsGenerator
{
	using UMassEntityZoneGraphSpawnPointsGenerator::GeneratePointsForZoneGraphData;
};

/** Counts the calls of the delegate a generator reports its results through. */
struct FFinishedGeneratingListener
{
	int32 NumCalls = 0;
	int32 NumResults = INDEX_NONE;

	FFinishedGeneratingSpawnDataSignature MakeDelegate()
	{
		return FFinishedGeneratingSpawnDataSignature::CreateLambda([this](TConstArrayView<FMassEntitySpawnDataGeneratorResult> Results)
			{
				++NumCalls;
				NumResults = Results.Num();
			});
	}
};

struct FZoneGraphGeneratorTestBase : FAITestBase
{
	UMassEntityZoneGraphSpawnPointsGenerator* Generator = nullptr;
	AZoneGraphData* ZoneGraphData = nullptr;

	virtual bool SetUp() override
	{
		Generator = NewObject<UMassEntityZoneGraphSpawnPointsGenerator>(GetTransientPackage());
		return FAITestBase::SetUp();
	}

	bool SetGaps(const float MinGap, const float MaxGap)
	{
		const FFloatProperty* MinGapProperty = FindFProperty<FFloatProperty>(UMassEntityZoneGraphSpawnPointsGenerator::StaticClass(), TEXT("MinGap"));
		const FFloatProperty* MaxGapProperty = FindFProperty<FFloatProperty>(UMassEntityZoneGraphSpawnPointsGenerator::StaticClass(), TEXT("MaxGap"));
		if (MinGapProperty == nullptr || MaxGapProperty == nullptr)
		{
			return false;
		}
		MinGapProperty->SetPropertyValue_InContainer(Generator, MinGap);
		MaxGapProperty->SetPropertyValue_InContainer(Generator, MaxGap);
		return true;
	}

	/** The spawned data registers itself with the world's UZoneGraphSubsystem, and unregisters when destroyed. */
	bool SpawnZoneGraphData()
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient;
		ZoneGraphData = GetWorld().SpawnActor<AZoneGraphData>(SpawnParameters);
		return ZoneGraphData != nullptr;
	}

	virtual void TearDown() override
	{
		if (ZoneGraphData)
		{
			ZoneGraphData->Destroy();
			ZoneGraphData = nullptr;
		}
		FAITestBase::TearDown();
	}

	int32 CountZoneGraphDataInUse()
	{
		const UZoneGraphSubsystem* ZoneGraph = UWorld::GetSubsystem<UZoneGraphSubsystem>(&GetWorld());
		int32 NumInUse = 0;
		if (ZoneGraph)
		{
			for (const FRegisteredZoneGraphData& Registered : ZoneGraph->GetRegisteredZoneGraphData())
			{
				NumInUse += (Registered.bInUse && Registered.ZoneGraphData) ? 1 : 0;
			}
		}
		return NumInUse;
	}
};

struct FZoneGraphGenerator_GapsThatCannotAdvance : FZoneGraphGeneratorTestBase
{
	static constexpr float LaneLength = 1000.f;

	virtual bool SetUp() override
	{
		if (!FZoneGraphGeneratorTestBase::SetUp() || !SpawnZoneGraphData())
		{
			return false;
		}

		// a single straight lane along X
		FZoneGraphStorage& Storage = ZoneGraphData->GetStorageMutable();
		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.Width = 100.f;
		Lane.PointsBegin = 0;
		Lane.PointsEnd = 2;
		Storage.LanePoints = { FVector::ZeroVector, FVector(LaneLength, 0., 0.) };
		Storage.LaneUpVectors = { FVector::UpVector, FVector::UpVector };
		Storage.LaneTangentVectors = { FVector::ForwardVector, FVector::ForwardVector };
		Storage.LanePointProgressions = { 0.f, LaneLength };
		return true;
	}

	int32 GeneratePoints() const
	{
		TArray<FVector> Locations;
		const FRandomStream RandomStream(/*InSeed=*/1);
		(Generator->*(&FZoneGraphGeneratorAccess::GeneratePointsForZoneGraphData))(*ZoneGraphData, Locations, RandomStream);
		return Locations.Num();
	}

	virtual bool InstantTest() override
	{
		AITEST_TRUE("The generator is expected to have the gap properties", SetGaps(100.f, 300.f));
		const int32 NumPointsWithValidGaps = GeneratePoints();
		// gaps from [100, 300] fit between 3 and 10 points on the lane
		AITEST_TRUE("Valid gaps are expected to produce points along the test lane", NumPointsWithValidGaps >= 3 && NumPointsWithValidGaps <= 10);

		SetGaps(0.f, 300.f);
		AITEST_TRUE("A range starting at zero is expected to produce points", GeneratePoints() >= 3);
		SetGaps(300.f, 100.f);
		const int32 NumPointsWithSwappedGaps = GeneratePoints();
		AITEST_TRUE("Gaps given in the reverse order are expected to produce points", NumPointsWithSwappedGaps >= 3 && NumPointsWithSwappedGaps <= 10);

		GetTestRunner().AddExpectedErrorPlain(TEXT("Min Gap and Max Gap cannot be negative and one of them has to be greater than 0.0f")
			, EAutomationExpectedErrorFlags::Contains, 4);

		SetGaps(0.f, 0.f);
		AITEST_EQUAL("Zero gaps are expected to be rejected", GeneratePoints(), 0);
		SetGaps(-50.f, -50.f);
		AITEST_EQUAL("Negative gaps are expected to be rejected", GeneratePoints(), 0);
		SetGaps(-10.f, 100.f);
		AITEST_EQUAL("A range reaching below zero is expected to be rejected", GeneratePoints(), 0);
		SetGaps(100.f, -10.f);
		AITEST_EQUAL("A reversed range reaching below zero is expected to be rejected", GeneratePoints(), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneGraphGenerator_GapsThatCannotAdvance, "System.Mass.Spawner.ZoneGraphGenerator.GapsThatCannotAdvance");

struct FZoneGraphGenerator_NoZoneGraphReportsFinished : FZoneGraphGeneratorTestBase
{
	UWorld* EmptyWorld = nullptr;

	virtual bool SetUp() override
	{
		// UZoneGraphSubsystem keeps the slot of unregistered data, so only a world that never had any takes the tested exit
		EmptyWorld = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
		return FZoneGraphGeneratorTestBase::SetUp() && EmptyWorld != nullptr;
	}

	virtual void TearDown() override
	{
		if (EmptyWorld)
		{
			EmptyWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
			EmptyWorld = nullptr;
		}
		FZoneGraphGeneratorTestBase::TearDown();
	}

	virtual bool InstantTest() override
	{
		const UZoneGraphSubsystem* ZoneGraph = UWorld::GetSubsystem<UZoneGraphSubsystem>(EmptyWorld);
		AITEST_NOT_NULL("The world is expected to have a zone graph subsystem", ZoneGraph);
		AITEST_TRUE("The world is expected to have no zone graph data registered", ZoneGraph->GetRegisteredZoneGraphData().IsEmpty());

		FFinishedGeneratingListener Listener;
		FFinishedGeneratingSpawnDataSignature Delegate = Listener.MakeDelegate();

		GetTestRunner().AddExpectedErrorPlain(TEXT("No zone graphs found"), EAutomationExpectedErrorFlags::Contains, 1);
		Generator->Generate(*EmptyWorld, TConstArrayView<FMassSpawnedEntityType>(), /*Count=*/5, Delegate);

		AITEST_EQUAL("A failed generation is expected to report that it finished, once", Listener.NumCalls, 1);
		AITEST_EQUAL("A failed generation is expected to report no results", Listener.NumResults, 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneGraphGenerator_NoZoneGraphReportsFinished, "System.Mass.Spawner.ZoneGraphGenerator.NoZoneGraphReportsFinished");

struct FZoneGraphGenerator_NoLocationsReportsFinished : FZoneGraphGeneratorTestBase
{
	virtual bool SetUp() override
	{
		// zone graph data without lanes
		return FZoneGraphGeneratorTestBase::SetUp() && SpawnZoneGraphData();
	}

	virtual bool InstantTest() override
	{
		AITEST_EQUAL("The spawned zone graph data is expected to be the only one in use", CountZoneGraphDataInUse(), 1);

		FFinishedGeneratingListener Listener;
		FFinishedGeneratingSpawnDataSignature Delegate = Listener.MakeDelegate();

		GetTestRunner().AddExpectedErrorPlain(TEXT("No locations found on zone graphs"), EAutomationExpectedErrorFlags::Contains, 1);
		Generator->Generate(GetWorld(), TConstArrayView<FMassSpawnedEntityType>(), /*Count=*/5, Delegate);

		AITEST_EQUAL("A failed generation is expected to report that it finished, once", Listener.NumCalls, 1);
		AITEST_EQUAL("A failed generation is expected to report no results", Listener.NumResults, 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneGraphGenerator_NoLocationsReportsFinished, "System.Mass.Spawner.ZoneGraphGenerator.NoLocationsReportsFinished");

struct FEQSGenerator_QueryThatCannotStartReportsFinished : FAITestBase
{
	virtual bool InstantTest() override
	{
		// the generator's request has no query template
		const UMassEntityEQSSpawnPointsGenerator* Generator = NewObject<UMassEntityEQSSpawnPointsGenerator>(GetTransientPackage());

		FFinishedGeneratingListener Listener;
		FFinishedGeneratingSpawnDataSignature Delegate = Listener.MakeDelegate();

		// the generator builds a result per entity type before it runs the query
		FMassSpawnedEntityType EntityType;
		EntityType.EntityConfig = NewObject<UMassEntityConfigAsset>(GetTransientPackage());

		GetTestRunner().AddExpectedErrorPlain(TEXT("EQS query could not be started"), EAutomationExpectedErrorFlags::Contains, 1);
		Generator->Generate(GetWorld(), MakeArrayView(&EntityType, 1), /*Count=*/5, Delegate);

		AITEST_EQUAL("A query that did not start is expected to report that it finished, once", Listener.NumCalls, 1);
		AITEST_EQUAL("A query that did not start is expected to report no results", Listener.NumResults, 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FEQSGenerator_QueryThatCannotStartReportsFinished, "System.Mass.Spawner.EQSGenerator.QueryThatCannotStartReportsFinished");

} // UE::Mass::Spawner::Tests

UE_ENABLE_OPTIMIZATION_SHIP
