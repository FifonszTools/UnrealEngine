// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "MassEntityConfigAsset.h"
#include "MassSpawner.h"
#include "MassSpawnerGenerationTestTypes.h"
#include "MassSpawnerTypes.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Spawner::Tests
{

/** Tests AMassSpawner::DoSpawning with loaded entity configs and generators that report from within Generate. */
struct FSpawnerGenerationTestBase : FAITestBase
{
	static constexpr int32 SpawnerCount = 4;

	AMassSpawner* Spawner = nullptr;
	UMassTestSpawningFinishedListener* Listener = nullptr;
	TArray<FMassSpawnDataGenerator>* Generators = nullptr;
	const FIntProperty* CountProperty = nullptr;
	float SavedSpawnDensityMultiplier = 1.f;

	virtual bool SetUp() override
	{
		if (!FAITestBase::SetUp())
		{
			return false;
		}

		// DoSpawning scales the count by the multiplier, and the tests assert on unscaled counts
		SavedSpawnDensityMultiplier = UE::MassSpawner::ScalabilitySpawnDensityMultiplier;
		UE::MassSpawner::ScalabilitySpawnDensityMultiplier = 1.f;

		// construction is left unfinished so that the spawner does not spawn on its own in a world that has begun play
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.bDeferConstruction = true;
		SpawnParameters.ObjectFlags = RF_Transient;
		Spawner = GetWorld().SpawnActor<AMassSpawner>(SpawnParameters);
		CountProperty = FindFProperty<FIntProperty>(AMassSpawner::StaticClass(), TEXT("Count"));
		const FArrayProperty* EntityTypesProperty = FindFProperty<FArrayProperty>(AMassSpawner::StaticClass(), TEXT("EntityTypes"));
		const FArrayProperty* GeneratorsProperty = FindFProperty<FArrayProperty>(AMassSpawner::StaticClass(), TEXT("SpawnDataGenerators"));
		if (!GetTestRunner().TestNotNull(TEXT("The test spawner"), Spawner)
			|| !GetTestRunner().TestNotNull(TEXT("AMassSpawner::Count"), CountProperty)
			|| !GetTestRunner().TestNotNull(TEXT("AMassSpawner::EntityTypes"), EntityTypesProperty)
			|| !GetTestRunner().TestNotNull(TEXT("AMassSpawner::SpawnDataGenerators"), GeneratorsProperty))
		{
			return false;
		}

		CountProperty->SetPropertyValue_InContainer(Spawner, SpawnerCount);
		Generators = GeneratorsProperty->ContainerPtrToValuePtr<TArray<FMassSpawnDataGenerator>>(Spawner);

		// generation starts within DoSpawning only when every entity config is loaded, and GetEntityConfig loads it
		TArray<FMassSpawnedEntityType>* EntityTypes = EntityTypesProperty->ContainerPtrToValuePtr<TArray<FMassSpawnedEntityType>>(Spawner);
		FMassSpawnedEntityType& EntityType = EntityTypes->AddDefaulted_GetRef();
		EntityType.EntityConfig = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
		EntityType.GetEntityConfig();
		if (!GetTestRunner().TestTrue(TEXT("The entity config is expected to be loaded"), EntityType.IsLoaded()))
		{
			return false;
		}

		Listener = NewObject<UMassTestSpawningFinishedListener>(GetTransientPackage());
		Spawner->OnSpawningFinishedEvent.AddDynamic(Listener, &UMassTestSpawningFinishedListener::OnSpawningFinished);
		return true;
	}

	virtual void TearDown() override
	{
		if (Spawner)
		{
			Spawner->Destroy();
			Spawner = nullptr;
		}
		UE::MassSpawner::ScalabilitySpawnDensityMultiplier = SavedSpawnDensityMultiplier;
		FAITestBase::TearDown();
	}

	UMassTestInstantSpawnDataGenerator* AddGenerator(const bool bWithInstance, const float Proportion)
	{
		FMassSpawnDataGenerator& Generator = Generators->AddDefaulted_GetRef();
		Generator.Proportion = Proportion;
		UMassTestInstantSpawnDataGenerator* Instance = bWithInstance ? NewObject<UMassTestInstantSpawnDataGenerator>(Spawner) : nullptr;
		Generator.GeneratorInstance = Instance;
		return Instance;
	}
};

struct FSpawnerGeneration_SingleGenerator : FSpawnerGenerationTestBase
{
	virtual bool InstantTest() override
	{
		const UMassTestInstantSpawnDataGenerator* Instance = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/1.f);

		Spawner->DoSpawning();

		AITEST_EQUAL("The generator is expected to be asked once", Instance->NumGenerateCalls, 1);
		AITEST_EQUAL("The only generator is expected to be asked for the whole count", Instance->LastCount, SpawnerCount);
		AITEST_EQUAL("Spawning is expected to finish once", Listener->NumCalls, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSpawnerGeneration_SingleGenerator, "System.Mass.Spawner.Generation.SingleGenerator");

struct FSpawnerGeneration_NegativeCount : FSpawnerGenerationTestBase
{
	virtual bool InstantTest() override
	{
		const UMassTestInstantSpawnDataGenerator* Instance = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/1.f);
		CountProperty->SetPropertyValue_InContainer(Spawner, -1);

		Spawner->DoSpawning();

		AITEST_EQUAL("The generator is expected to be asked once", Instance->NumGenerateCalls, 1);
		AITEST_EQUAL("The generator is expected to be handed the negative count", Instance->LastCount, -1);
		AITEST_EQUAL("Spawning is expected to finish once", Listener->NumCalls, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSpawnerGeneration_NegativeCount, "System.Mass.Spawner.Generation.NegativeCount");

struct FSpawnerGeneration_EntryWithoutInstance : FSpawnerGenerationTestBase
{
	virtual bool InstantTest() override
	{
		AddGenerator(/*bWithInstance=*/false, /*Proportion=*/1.f);
		const UMassTestInstantSpawnDataGenerator* Instance = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/1.f);

		Spawner->DoSpawning();

		AITEST_EQUAL("The generator is expected to be asked once", Instance->NumGenerateCalls, 1);
		AITEST_EQUAL("An entry without a generator instance is not expected to hold spawning back", Listener->NumCalls, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSpawnerGeneration_EntryWithoutInstance, "System.Mass.Spawner.Generation.EntryWithoutInstance");

struct FSpawnerGeneration_ZeroProportionAfterInstantGenerator : FSpawnerGenerationTestBase
{
	virtual bool InstantTest() override
	{
		const UMassTestInstantSpawnDataGenerator* Generating = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/1.f);
		const UMassTestInstantSpawnDataGenerator* Idle = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/0.f);

		Spawner->DoSpawning();

		AITEST_EQUAL("The generator with a proportion is expected to be asked once", Generating->NumGenerateCalls, 1);
		AITEST_EQUAL("The generator with no proportion is not expected to be asked", Idle->NumGenerateCalls, 0);
		AITEST_EQUAL("A generator with no proportion is not expected to hold spawning back", Listener->NumCalls, 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSpawnerGeneration_ZeroProportionAfterInstantGenerator
	, "System.Mass.Spawner.Generation.ZeroProportionAfterInstantGenerator");

struct FSpawnerGeneration_RepeatedSpawning : FSpawnerGenerationTestBase
{
	virtual bool InstantTest() override
	{
		AddGenerator(/*bWithInstance=*/false, /*Proportion=*/1.f);
		const UMassTestInstantSpawnDataGenerator* First = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/1.f);
		const UMassTestInstantSpawnDataGenerator* Second = AddGenerator(/*bWithInstance=*/true, /*Proportion=*/3.f);

		Spawner->DoSpawning();
		Spawner->DoSpawning();

		AITEST_EQUAL("The first generator is expected to be asked once per DoSpawning", First->NumGenerateCalls, 2);
		AITEST_EQUAL("The second generator is expected to be asked once per DoSpawning", Second->NumGenerateCalls, 2);
		AITEST_EQUAL("The first generator is expected to be asked for a quarter of the count", First->LastCount, 1);
		AITEST_EQUAL("The second generator is expected to be asked for the rest of the count", Second->LastCount, 3);
		AITEST_EQUAL("Spawning is expected to finish once per DoSpawning", Listener->NumCalls, 2);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FSpawnerGeneration_RepeatedSpawning, "System.Mass.Spawner.Generation.RepeatedSpawning");

} // UE::Mass::Spawner::Tests

UE_ENABLE_OPTIMIZATION_SHIP
