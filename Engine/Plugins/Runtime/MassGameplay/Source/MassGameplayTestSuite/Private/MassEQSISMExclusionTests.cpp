// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "DataProviders/AIDataProvider.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EnvironmentQuery/EnvQuery.h"
#include "EnvironmentQuery/EnvQueryManager.h"
#include "EnvironmentQuery/EnvQueryOption.h"
#include "EnvironmentQuery/EnvQueryTypes.h"
#include "GameFramework/Actor.h"
#include "Generators/MassEnvQueryGenerator_MassEntityHandles.h"
#include "HAL/PlatformAtomics.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityView.h"
#include "Mass/Processor.h"
#include "Mass/ProcessorDependencySolver.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEntitySubsystem.h"
#include "MassEQSTypes.h"
#include "MassEQSUtils.h"
#include "Materials/Material.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#include <initializer_list>

namespace UE::Mass::EQS::Private::ISMExclusionTests
{

static FMassEntityHandle CreateSyntheticDynamicISMGroup(FMassEntityManager& EntityManager, const UStaticMesh* StaticMesh
	, UMaterialInterface* ISMMaterial, const bool bUseDeltaManager)
{
	UE::MassEngine::Mesh::FMassDynamicISMGroupCreationParams Params;
	Params.StaticMesh = StaticMesh;
	Params.GroupTransform = FTransform::Identity;
	Params.bUseDeltaManager = bUseDeltaManager;
	Params.VisualizationFlags.CastShadow = false;
	Params.OverrideMaterials.Init(ISMMaterial, StaticMesh->GetStaticMaterials().Num());
	return UE::MassEngine::Mesh::CreateDynamicISMGroupEntity(EntityManager, MoveTemp(Params));
}

static UEnvQuery* CreateMassEntityHandlesQuery(FAutomationTestBase& Test, UObject* Outer, const float SearchRadiusValue)
{
	const FName UniqueQueryName = MakeUniqueObjectName(Outer, UEnvQuery::StaticClass(), TEXT("MassEntityHandlesEQSTestQuery"));
	UEnvQuery* Query = NewObject<UEnvQuery>(Outer, UniqueQueryName, RF_Transient);
	UEnvQueryOption* Option = NewObject<UEnvQueryOption>(Query, NAME_None, RF_Transient);
	UMassEnvQueryGenerator_MassEntityHandles* Generator = NewObject<UMassEnvQueryGenerator_MassEntityHandles>(Option, NAME_None, RF_Transient);

	// SearchRadius is protected on MinimalAPI UMassEnvQueryGenerator_MassEntityHandles.
	const FStructProperty* RadiusProp = FindFProperty<FStructProperty>(
		UMassEnvQueryGenerator_MassEntityHandles::StaticClass()
		, TEXT("SearchRadius"));
	if (!Test.TestNotNull(TEXT("UMassEnvQueryGenerator_MassEntityHandles::SearchRadius property exists"), RadiusProp)
		|| !Test.TestEqual(TEXT("SearchRadius property struct matches FAIDataProviderFloatValue")
			, RadiusProp->Struct.Get(), FAIDataProviderFloatValue::StaticStruct()))
	{
		return nullptr;
	}
	RadiusProp->ContainerPtrToValuePtr<FAIDataProviderFloatValue>(Generator)->DefaultValue = SearchRadiusValue;

	Option->Generator = Generator;
	Query->GetOptionsMutable().Add(Option);
	return Query;
}

struct FScopedMassEQSISMTestFixture final
{
	UStaticMesh* Mesh = nullptr;
	TStrongObjectPtr<UMaterial> ISMMaterial;
	UWorld* World = nullptr;
	UMassEntitySubsystem* EntitySubsystem = nullptr;
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = nullptr;
	AActor* Querier = nullptr;
	FMassEntityHandle DenseGroup;
	FMassEntityHandle ManagedGroup;

	bool Initialize(FAutomationTestBase& Test, const TCHAR* WorldName)
	{
		if (GEngine == nullptr)
		{
			Test.AddError(TEXT("GEngine is required for MassEQS automation tests"));
			return false;
		}

		Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Test.TestNotNull(TEXT("Engine cube mesh"), Mesh))
		{
			return false;
		}

		ISMMaterial.Reset(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		ISMMaterial->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);

		FWorldInitializationValues InitValues;
		InitValues.InitializeScenes(false)
			.AllowAudioPlayback(false)
			.RequiresHitProxies(false)
			.CreatePhysicsScene(false)
			.CreateNavigation(false)
			.CreateAISystem(true)
			.ShouldSimulatePhysics(false)
			.CreateFXSystem(false)
			.SetTransactional(false);

		constexpr bool bInformEngineOfWorld = false;
		constexpr bool bAddToRoot = true;
		World = UWorld::CreateWorld(EWorldType::Game, bInformEngineOfWorld, WorldName
			, /*InWorldPackage*/nullptr, bAddToRoot, SP_NumPlatforms, &InitValues);
		if (!Test.TestNotNull(TEXT("Test UWorld created"), World))
		{
			return false;
		}

		GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
		World->InitializeActorsForPlay(FURL());
		World->BeginPlay();

		EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		EndOfFrameSubsystem = World->GetSubsystem<UMassEndOfFrameSubsystem>();
		if (!Test.TestNotNull(TEXT("MassEntitySubsystem exists"), EntitySubsystem)
			|| !Test.TestNotNull(TEXT("MassEndOfFrameSubsystem exists"), EndOfFrameSubsystem))
		{
			return false;
		}

		// UEnvQueryContext_Querier requires an AActor owner.
		FActorSpawnParameters SpawnParams;
		SpawnParams.ObjectFlags |= RF_Transient;
		Querier = World->SpawnActor<AActor>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
		if (!Test.TestNotNull(TEXT("EQS querier actor spawned"), Querier))
		{
			return false;
		}

		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
		DenseGroup = CreateSyntheticDynamicISMGroup(EntityManager, Mesh, ISMMaterial.Get(), /*bUseDeltaManager*/false);
		ManagedGroup = CreateSyntheticDynamicISMGroup(EntityManager, Mesh, ISMMaterial.Get(), /*bUseDeltaManager*/true);
		const bool bDenseGroupBuilt = EntityManager.IsEntityValid(DenseGroup) && EntityManager.IsEntityBuilt(DenseGroup);
		const bool bManagedGroupBuilt = EntityManager.IsEntityValid(ManagedGroup) && EntityManager.IsEntityBuilt(ManagedGroup);
		if (!Test.TestTrue(TEXT("DynamicDense group built"), bDenseGroupBuilt)
			|| !Test.TestTrue(TEXT("DynamicManaged group built"), bManagedGroupBuilt))
		{
			return false;
		}

		return true;
	}

	FMassEntityManager& GetEntityManager() const
	{
		return EntitySubsystem->GetMutableEntityManager();
	}

	bool RunMassEntityHandlesQuery(FAutomationTestBase& Test, const float SearchRadiusValue
		, TSharedPtr<FEnvQueryResult>& OutResult, TArray<FMassEntityHandle>& OutHandles) const
	{
		OutResult.Reset();
		OutHandles.Reset();

		if (World == nullptr || Querier == nullptr)
		{
			return false;
		}

		const UEnvQuery* Query = CreateMassEntityHandlesQuery(Test, World, SearchRadiusValue);
		if (Query == nullptr)
		{
			return false;
		}

		UEnvQueryManager* QueryManager = UEnvQueryManager::GetCurrent(World);
		if (QueryManager == nullptr)
		{
			return false;
		}

		struct FAsyncQueryState
		{
			bool bCompleted = false;
			TSharedPtr<FEnvQueryResult> Result;
		};
		const TSharedRef<FAsyncQueryState> State = MakeShared<FAsyncQueryState>();

		FEnvQueryRequest Request(Query, Querier);
		const int32 QueryID = Request.Execute(EEnvQueryRunMode::AllMatching, FQueryFinishedSignature::CreateLambda(
			[State](TSharedPtr<FEnvQueryResult> Result)
			{
				State->Result = MoveTemp(Result);
				State->bCompleted = true;
			}));

		constexpr int32 MaxTicks = 20;
		constexpr float TickDeltaSeconds = 0.016f;
		for (int32 TickIndex = 0; TickIndex < MaxTicks && !State->bCompleted; ++TickIndex)
		{
			FPlatformAtomics::AtomicStore_Relaxed(reinterpret_cast<volatile int64*>(&GFrameCounter), static_cast<int64>(GFrameCounter + 1));
			QueryManager->Tick(TickDeltaSeconds);
			World->Tick(LEVELTICK_All, TickDeltaSeconds);
		}

		if (!State->bCompleted)
		{
			if (QueryID != INDEX_NONE)
			{
				QueryManager->AbortQuery(QueryID);
			}
			return false;
		}

		OutResult = MoveTemp(State->Result);
		if (OutResult.IsValid() && OutResult->Items.Num() > 0)
		{
			TArray<FMassEnvQueryEntityInfo> EntityInfos;
			FMassEQSUtils::GetAllAsEntityInfo(*OutResult, EntityInfos);
			FMassEQSUtils::GetEntityHandles(EntityInfos, OutHandles);
		}
		return true;
	}

	~FScopedMassEQSISMTestFixture()
	{
		if (EntitySubsystem != nullptr)
		{
			FMassEntityManager& EntityManager = GetEntityManager();
			for (const FMassEntityHandle Group : { DenseGroup, ManagedGroup })
			{
				if (EntityManager.IsEntityValid(Group))
				{
					UE::MassEngine::Mesh::DestroyISMGroupEntity(EntityManager, Group);
				}
			}
			EntityManager.FlushCommands();
		}

		if (World != nullptr)
		{
			World->EndPlay(EEndPlayReason::Destroyed);
			World->RemoveFromRoot();
			constexpr bool bInformEngineOfWorld = false;
			World->DestroyWorld(bInformEngineOfWorld);
			if (GEngine != nullptr)
			{
				GEngine->DestroyWorldContext(World);
			}
			World = nullptr;
		}
	}
};

} // namespace UE::Mass::EQS::Private::ISMExclusionTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEQSExcludesSyntheticISMGroupEntitiesTest
	, "System.AI.Mass.EQS.Generator.ExcludesSyntheticISMGroupEntities"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEQSExcludesSyntheticISMGroupEntitiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::EQS::Private::ISMExclusionTests;

	FScopedMassEQSISMTestFixture Fixture;
	if (!Fixture.Initialize(*this, TEXT("MassEQSExcludesSyntheticISMGroupEntitiesWorld")))
	{
		return false;
	}
	FMassEntityManager& EntityManager = Fixture.GetEntityManager();

	FMassElementBitSet TransformOnlyComposition;
	TransformOnlyComposition.Add<FTransformFragment>();
	const FMassArchetypeHandle TransformOnlyArchetype = EntityManager.CreateArchetype(TransformOnlyComposition);

	TArray<FMassEntityHandle> SimEntities;
	EntityManager.BatchCreateEntities(TransformOnlyArchetype, 2, SimEntities);
	UTEST_EQUAL(TEXT("Created 2 simulation entities"), SimEntities.Num(), 2);
	const FMassEntityHandle NearEntity = SimEntities[0];
	const FMassEntityHandle FarEntity = SimEntities[1];
	EntityManager.GetFragmentDataChecked<FTransformFragment>(NearEntity).SetTransform(FTransform(FVector(100.0, 0.0, 0.0)));
	EntityManager.GetFragmentDataChecked<FTransformFragment>(FarEntity).SetTransform(FTransform(FVector(5000.0, 0.0, 0.0)));

	// Place the auto-ISM instance outside SearchRadius so only a leaked group transform at the origin matches the radius query.
	FMassElementBitSet AutoISMComposition;
	AutoISMComposition.Add<FTransformFragment>();
	AutoISMComposition.Add<FMassRenderISMCandidateTag>();
	AutoISMComposition.Add<FMassStaticMeshFragment>();
	AutoISMComposition.Add<FMassVisualizationMeshFragment>();
	AutoISMComposition.Add<FMassOverrideMaterialsFragment>();
	const FMassArchetypeHandle AutoISMArchetype = EntityManager.CreateArchetype(AutoISMComposition);

	FMassOverrideMaterialsFragment OverrideMaterials;
	OverrideMaterials.OverrideMaterials.Init(Fixture.ISMMaterial.Get(), Fixture.Mesh->GetStaticMaterials().Num());
	FMassArchetypeSharedFragmentValues AutoISMSharedValues;
	AutoISMSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(Fixture.Mesh)));
	AutoISMSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(FMassVisualizationMeshFragment()));
	AutoISMSharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(OverrideMaterials));
	AutoISMSharedValues.Sort();

	TArray<FMassEntityHandle> AutoISMCandidates;
	EntityManager.BatchCreateEntities(AutoISMArchetype, AutoISMSharedValues, 1, AutoISMCandidates);
	UTEST_EQUAL(TEXT("Created 1 auto-ISM candidate entity"), AutoISMCandidates.Num(), 1);
	const FMassEntityHandle AutoISMInstance = AutoISMCandidates[0];
	EntityManager.GetFragmentDataChecked<FTransformFragment>(AutoISMInstance).SetTransform(FTransform(FVector(6000.0, 0.0, 0.0)));

	// Destroy the auto-ISM instance entity first so UMassISMDestroyRenderStateProcessor tears down its linked group cleanly.
	ON_SCOPE_EXIT
	{
		for (const FMassEntityHandle Entity : { AutoISMInstance, NearEntity, FarEntity })
		{
			if (EntityManager.IsEntityValid(Entity))
			{
				EntityManager.DestroyEntity(Entity);
			}
		}
		EntityManager.FlushCommands();
	};

	UTEST_TRUE(TEXT("End-of-frame pass ran to create auto-ISM group"), Fixture.EndOfFrameSubsystem->SendEndOfFrameUpdates());

	const FMassEntityView AutoISMInstanceView(EntityManager, AutoISMInstance);
	const FMassRenderISMLinkFragment* LinkFragment = AutoISMInstanceView.GetConstSharedFragmentDataPtr<FMassRenderISMLinkFragment>();
	UTEST_NOT_NULL(TEXT("Auto-ISM candidate linked to a synthetic group"), LinkFragment);
	const FMassEntityHandle AutoISMGroup = LinkFragment->LinkedEntityHandle;
	UTEST_TRUE(TEXT("Auto-ISM group entity is valid"), EntityManager.IsEntityValid(AutoISMGroup));

	UTEST_NULL(TEXT("DynamicDense group omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(Fixture.DenseGroup));
	UTEST_NULL(TEXT("DynamicManaged group omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(Fixture.ManagedGroup));
	UTEST_NULL(TEXT("Auto-ISM group omits FTransformFragment"), EntityManager.GetFragmentDataPtr<FTransformFragment>(AutoISMGroup));

	{
		constexpr float SearchRadius = 1000.0f;
		TSharedPtr<FEnvQueryResult> Result;
		TArray<FMassEntityHandle> Handles;
		UTEST_TRUE(TEXT("Radius EQS query completes within tick budget")
			, Fixture.RunMassEntityHandlesQuery(*this, SearchRadius, Result, Handles));
		UTEST_TRUE(TEXT("Radius EQS query succeeded"), Result.IsValid() && Result->IsSuccessful());

		UTEST_TRUE(TEXT("Radius query returns NearEntity"), Handles.Contains(NearEntity));
		UTEST_FALSE(TEXT("Radius query excludes FarEntity"), Handles.Contains(FarEntity));
		UTEST_FALSE(TEXT("Radius query excludes AutoISMInstance"), Handles.Contains(AutoISMInstance));
		UTEST_FALSE(TEXT("Radius query excludes DynamicDense group"), Handles.Contains(Fixture.DenseGroup));
		UTEST_FALSE(TEXT("Radius query excludes DynamicManaged group"), Handles.Contains(Fixture.ManagedGroup));
		UTEST_FALSE(TEXT("Radius query excludes auto-ISM group"), Handles.Contains(AutoISMGroup));
	}

	{
		constexpr float UnboundedSearchRadius = 0.0f;
		TSharedPtr<FEnvQueryResult> Result;
		TArray<FMassEntityHandle> Handles;
		UTEST_TRUE(TEXT("Unbounded EQS query completes within tick budget")
			, Fixture.RunMassEntityHandlesQuery(*this, UnboundedSearchRadius, Result, Handles));
		UTEST_TRUE(TEXT("Unbounded EQS query succeeded"), Result.IsValid() && Result->IsSuccessful());

		UTEST_TRUE(TEXT("Unbounded query includes NearEntity"), Handles.Contains(NearEntity));
		UTEST_TRUE(TEXT("Unbounded query includes FarEntity"), Handles.Contains(FarEntity));
		UTEST_TRUE(TEXT("Unbounded query includes AutoISMInstance"), Handles.Contains(AutoISMInstance));
		UTEST_FALSE(TEXT("Unbounded query excludes DynamicDense group"), Handles.Contains(Fixture.DenseGroup));
		UTEST_FALSE(TEXT("Unbounded query excludes DynamicManaged group"), Handles.Contains(Fixture.ManagedGroup));
		UTEST_FALSE(TEXT("Unbounded query excludes auto-ISM group"), Handles.Contains(AutoISMGroup));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEQSEmptyWhenOnlySyntheticISMGroupEntitiesTest
	, "System.AI.Mass.EQS.Generator.EmptyWhenOnlySyntheticISMGroupEntities"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassEQSEmptyWhenOnlySyntheticISMGroupEntitiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::EQS::Private::ISMExclusionTests;

	FScopedMassEQSISMTestFixture Fixture;
	if (!Fixture.Initialize(*this, TEXT("MassEQSEmptyWhenOnlySyntheticISMGroupEntitiesWorld")))
	{
		return false;
	}
	UWorld& World = *Fixture.World;

	// Test pruning on an isolated FMassEntityManager because project plugins can pre-register empty FTransformFragment archetypes in a full UWorld.
	{
		UClass* GeneratorProcessorClass = FindObject<UClass>(nullptr, TEXT("/Script/MassEQS.MassEnvQueryGeneratorProcessor_MassEntityHandles"));
		UTEST_NOT_NULL(TEXT("MassEntityHandles generator processor class exists"), GeneratorProcessorClass);

		const TSharedRef<FMassEntityManager> IsolatedEntityManager = MakeShared<FMassEntityManager>(&World);
		IsolatedEntityManager->Initialize(FMassEntityManagerStorageInitParams(TInPlaceType<FMassEntityManager_InitParams_Concurrent>()));

		constexpr bool bUseDeltaManager = false;
		const FMassEntityHandle IsolatedDenseGroup = CreateSyntheticDynamicISMGroup(
			*IsolatedEntityManager
			, Fixture.Mesh
			, Fixture.ISMMaterial.Get()
			, bUseDeltaManager);
		UTEST_TRUE(TEXT("Isolated DynamicDense group built"), IsolatedEntityManager->IsEntityValid(IsolatedDenseGroup));
		ON_SCOPE_EXIT
		{
			if (IsolatedEntityManager->IsEntityValid(IsolatedDenseGroup))
			{
				UE::MassEngine::Mesh::DestroyISMGroupEntity(*IsolatedEntityManager, IsolatedDenseGroup);
			}
			IsolatedEntityManager->FlushCommands();
		};

		FMassEntityQuery TransformQuery(IsolatedEntityManager);
		TransformQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
		TransformQuery.CacheArchetypes();
		UTEST_EQUAL(TEXT("Isolated entity manager has zero FTransformFragment archetypes"), TransformQuery.GetArchetypes().Num(), 0);

		UMassProcessor* GeneratorProcessor = NewObject<UMassProcessor>(&World, GeneratorProcessorClass);
		GeneratorProcessor->CallInitialize(&World, IsolatedEntityManager);
		UTEST_FALSE(TEXT("MassEntityHandles generator processor disables runtime query-based pruning")
			, GeneratorProcessor->ShouldAllowQueryBasedPruning(/*bRuntimeMode*/true));

		TArray<UMassProcessor*> Processors = { GeneratorProcessor };
		TArray<FMassProcessorOrderInfo> SortedProcessors;
		FMassProcessorDependencySolver::FResult SolverResult;
		FMassProcessorDependencySolver Solver(Processors, /*bIsGameRuntime*/true);
		Solver.ResolveDependencies(SortedProcessors, IsolatedEntityManager, &SolverResult);

		UTEST_FALSE(TEXT("MassEntityHandles generator processor is not pruned when only synthetic ISM groups exist")
			, SolverResult.PrunedProcessors.Contains(GeneratorProcessor));
		UTEST_EQUAL(TEXT("MassEntityHandles generator processor remains scheduled"), SortedProcessors.Num(), 1);
	}

	constexpr float UnboundedSearchRadius = 0.0f;
	TSharedPtr<FEnvQueryResult> Result;
	TArray<FMassEntityHandle> Handles;
	UTEST_TRUE(TEXT("Unbounded EQS query completes within tick budget")
		, Fixture.RunMassEntityHandlesQuery(*this, UnboundedSearchRadius, Result, Handles));
	UTEST_TRUE(TEXT("EQS query finished without aborting"), Result.IsValid() && Result->IsFinished() && !Result->IsAborted());
	UTEST_FALSE(TEXT("Unbounded query excludes DynamicDense group"), Handles.Contains(Fixture.DenseGroup));
	UTEST_FALSE(TEXT("Unbounded query excludes DynamicManaged group"), Handles.Contains(Fixture.ManagedGroup));
	const EEnvQueryStatus::Type ExpectedStatus = Handles.IsEmpty() ? EEnvQueryStatus::Failed : EEnvQueryStatus::Success;
	UTEST_EQUAL(TEXT("EQS query status matches whether any entities were returned"), Result->GetRawStatus(), ExpectedStatus);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
