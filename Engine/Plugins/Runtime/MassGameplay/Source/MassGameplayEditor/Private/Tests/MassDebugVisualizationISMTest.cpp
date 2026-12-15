// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassCommonTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA

#include "DebugVisLocationProcessor.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "InstanceDataSceneProxy.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"
#include "MassDebuggerSubsystem.h"
#include "MassDebugVisualizationTrait.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEntityConfigAsset.h"
#include "MassEntitySubsystem.h"
#include "MassEntityTemplate.h"
#include "MassGameplayDebugTypes.h"
#include "Materials/MaterialInterface.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "RenderingThread.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::Mass::Debug::ISMTests
{

struct FScopedDebugVisTestWorld
{
	UWorld* World = nullptr;

	bool Initialize(FAutomationTestBase& Test, const ENetMode NetMode = NM_Standalone)
	{
		if (GEngine == nullptr)
		{
			Test.AddError(TEXT("GEngine is required for MassGameplayDebug ISM world tests"));
			return false;
		}

		constexpr bool bInformEngineOfWorld = false;
		if (NetMode == NM_DedicatedServer)
		{
			constexpr bool bAddToRoot = true;
			constexpr bool bSkipInitWorld = true;
			World = UWorld::CreateWorld(EWorldType::PIE, bInformEngineOfWorld, TEXT("MassDebugVisDedicatedServerTestWorld")
				, nullptr, bAddToRoot, SP_NumPlatforms, nullptr, bSkipInitWorld);
			if (World == nullptr)
			{
				Test.AddError(TEXT("Failed to create dedicated-server test UWorld"));
				return false;
			}

			World->SetPlayInEditorInitialNetMode(NM_DedicatedServer);
			World->SetShouldTick(false);
			GEngine->CreateNewWorldContext(EWorldType::PIE).SetCurrentWorld(World);

			FWorldInitializationValues InitValues;
			InitValues.bInitializeScenes = false;
			InitValues.bAllowAudioPlayback = false;
			InitValues.bRequiresHitProxies = false;
			InitValues.bCreatePhysicsScene = false;
			InitValues.bCreateNavigation = false;
			InitValues.bCreateAISystem = false;
			InitValues.bShouldSimulatePhysics = false;
			InitValues.bCreateFXSystem = false;
			InitValues.bTransactional = false;
			World->InitWorld(InitValues);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
			return true;
		}

		World = UWorld::CreateWorld(EWorldType::Game, bInformEngineOfWorld, TEXT("MassDebugVisISMTestWorld"));
		if (World == nullptr)
		{
			Test.AddError(TEXT("Failed to create test UWorld"));
			return false;
		}

		GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
		World->InitializeActorsForPlay(FURL());
		World->BeginPlay();
		return true;
	}

	~FScopedDebugVisTestWorld()
	{
		if (World != nullptr)
		{
			World->EndPlay(EEndPlayReason::Destroyed);
			if (GEngine != nullptr)
			{
				GEngine->DestroyWorldContext(World);
			}
			World->RemoveFromRoot();
			constexpr bool bInformEngineOfWorld = false;
			World->DestroyWorld(bInformEngineOfWorld);
			World = nullptr;
		}
	}
};

static FMassArchetypeHandle CreateDebugVisArchetype(FMassEntityManager& EntityManager)
{
	FMassElementBitSet Composition;
	Composition.Add<FTransformFragment>();
	Composition.Add<FSimDebugVisFragment>();
	Composition.Add<FMassDebuggableTag>();
	return EntityManager.CreateArchetype(Composition);
}

static TArray<FMassEntityHandle> SpawnDebugVisEntities(FMassEntityManager& EntityManager, const FMassArchetypeHandle Archetype
	, const uint16 VisualType, const TConstArrayView<FTransform> InitialTransforms)
{
	TArray<FMassEntityHandle> SpawnedEntities;
	{
		TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext =
			EntityManager.BatchCreateEntities(Archetype, InitialTransforms.Num(), SpawnedEntities);
		for (int32 Index = 0; Index < SpawnedEntities.Num(); ++Index)
		{
			EntityManager.GetFragmentDataChecked<FTransformFragment>(SpawnedEntities[Index]).SetTransform(InitialTransforms[Index]);
			EntityManager.GetFragmentDataChecked<FSimDebugVisFragment>(SpawnedEntities[Index]).VisualType = static_cast<int16>(VisualType);
		}
	}
	return SpawnedEntities;
}

static bool ContainsLocation(const TConstArrayView<FTransform> Transforms, const FVector& TargetLocation, const double Tolerance = 1.0)
{
	for (const FTransform& Transform : Transforms)
	{
		if (Transform.GetLocation().Equals(TargetLocation, Tolerance))
		{
			return true;
		}
	}
	return false;
}

} // namespace UE::Mass::Debug::ISMTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMLifecycleTest
	, "System.Mass.Debug.MassEngineISM.SpawnMoveDespawnLifecycle"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UMaterialInterface* OverrideMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);
	UTEST_NOT_NULL(TEXT("Override material"), OverrideMat);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorld.World->GetSubsystem<UMassEndOfFrameSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);
	UTEST_NOT_NULL(TEXT("UMassEndOfFrameSubsystem"), EndOfFrameSubsystem);

	const int32 PersistentActorsBefore = TestWorld.World->PersistentLevel->Actors.Num();

	FAgentDebugVisualization VisualDesc;
	VisualDesc.Mesh = CubeMesh;
	VisualDesc.MaterialOverride = OverrideMat;
	VisualDesc.VisualNearCullDistance = 1234;
	VisualDesc.VisualFarCullDistance = 5678;
	const uint16 VisualType = Debugger->AddDebugVisType(VisualDesc);

	UTEST_EQUAL(TEXT("Group entity is not built lazily before any entity spawns"), Debugger->GetDebugVisGroupEntityCount(), 0);
	UTEST_EQUAL(TEXT("GetDebugVisStaticMesh returns registered mesh"), Debugger->GetDebugVisStaticMesh(VisualType), CubeMesh);
	UTEST_EQUAL(TEXT("Registering debug-vis type spawns zero actors"), TestWorld.World->PersistentLevel->Actors.Num(), PersistentActorsBefore);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);

	const TArray<FTransform> InitialTransforms =
		{
			FTransform(FVector(100.0, 200.0, 300.0)),
			FTransform(FVector(400.0, 500.0, 600.0)),
		};
	const TArray<FMassEntityHandle> Entities = SpawnDebugVisEntities(EntityManager, Archetype, VisualType, InitialTransforms);
	UTEST_EQUAL(TEXT("Spawned 2 debug-vis entities"), Entities.Num(), 2);
	UTEST_EQUAL(TEXT("Spawning debug-vis entities spawns zero helper actors")
		, TestWorld.World->PersistentLevel->Actors.Num(), PersistentActorsBefore);
	UTEST_EQUAL(TEXT("One built MassEngine ISM group entity"), Debugger->GetDebugVisGroupEntityCount(), 1);

	const TConstArrayView<FTransform> PublishedAfterSpawn = Debugger->GetDebugVisInstanceTransforms(VisualType);
	UTEST_EQUAL(TEXT("Two published debug-vis transforms after spawn"), PublishedAfterSpawn.Num(), 2);
	UTEST_TRUE(TEXT("Published transforms contain spawn location 0"), ContainsLocation(PublishedAfterSpawn, InitialTransforms[0].GetLocation()));
	UTEST_TRUE(TEXT("Published transforms contain spawn location 1"), ContainsLocation(PublishedAfterSpawn, InitialTransforms[1].GetLocation()));
	const FQuat ExpectedRotation(FVector::UpVector, -HALF_PI);
	UTEST_TRUE(TEXT("Spawn applies alignment rotation consistently"), PublishedAfterSpawn[0].GetRotation().Equals(ExpectedRotation, 1e-4));

	const FMassEntityHandle GroupEntity = Debugger->GetDebugVisGroupEntity(VisualType);
	UTEST_TRUE(TEXT("Group entity handle is valid and built")
		, EntityManager.IsEntityValid(GroupEntity) && EntityManager.IsEntityBuilt(GroupEntity));
	UTEST_NULL(TEXT("DynamicDense debug-vis group entity carries no FTransformFragment")
		, EntityManager.GetFragmentDataPtr<FTransformFragment>(GroupEntity));

	const FMassRenderISMFragment* RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment on group entity"), RenderISM);
	UTEST_EQUAL(TEXT("Group uses DynamicDense mode"), RenderISM->GroupMode, EMassISMGroupMode::DynamicDense);
	UTEST_EQUAL(TEXT("Group has 2 live instances"), RenderISM->NumLiveInstances, 2);
	UTEST_EQUAL(TEXT("Group static mesh matches"), RenderISM->GetStaticMesh(), static_cast<const UStaticMesh*>(CubeMesh));
	UTEST_NOT_NULL(TEXT("Proxy desc allocated"), RenderISM->InstancedStaticMeshSceneProxyDesc.Get());
	UTEST_EQUAL(TEXT("Near cull distance propagated"), RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceStartCullDistance, 1234);
	UTEST_EQUAL(TEXT("Far cull distance propagated"), RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceEndCullDistance, 5678);

	const FMassVisualizationMeshFragment* VisFlags =
		EntityManager.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassVisualizationMeshFragment present"), VisFlags);
	UTEST_FALSE(TEXT("Debug vis group does not cast shadows"), static_cast<bool>(VisFlags->CastShadow));

	const FMassOverrideMaterialsFragment* MaterialOverrides =
		EntityManager.GetConstSharedFragmentDataPtr<FMassOverrideMaterialsFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassOverrideMaterialsFragment present"), MaterialOverrides);
	UTEST_EQUAL(TEXT("One material override propagated"), MaterialOverrides->OverrideMaterials.Num(), 1);
	UTEST_EQUAL(TEXT("Slot 0 material override matches"), MaterialOverrides->OverrideMaterials[0].Get(), OverrideMat);

	// Stationary tick-1 location processor run must not dirty visuals because spawn already applied alignment rotation.
	UDebugVisLocationProcessor* LocationProcessor = NewObject<UDebugVisLocationProcessor>(GetTransientPackage());
	LocationProcessor->CallInitialize(TestWorld.World, EntityManager.AsShared());
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
		UTEST_FALSE(TEXT("Stationary tick-1 leaves visuals clean"), Debugger->HasDirtyDebugVisuals());
		UTEST_FALSE(TEXT("Stationary tick-1 queues no deferred flush")
			, ProcessingContext.GetExecutionContext().Defer().HasPendingCommands());
	}

	const FVector MovedLocation(900.0, 800.0, 700.0);
	EntityManager.GetFragmentDataChecked<FTransformFragment>(Entities[0]).GetMutableTransform().SetLocation(MovedLocation);
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
	}
	UTEST_FALSE(TEXT("Dirty flag cleared after deferred flush"), Debugger->HasDirtyDebugVisuals());

	const TConstArrayView<FTransform> PublishedAfterMove = Debugger->GetDebugVisInstanceTransforms(VisualType);
	UTEST_EQUAL(TEXT("Two transforms published after move"), PublishedAfterMove.Num(), 2);
	UTEST_TRUE(TEXT("Updated location propagated"), ContainsLocation(PublishedAfterMove, MovedLocation));

	// Single-entity DestroyEntity fires URemoveDebugVisProcessor, which defers gather/flush until FlushCommands.
	EntityManager.DestroyEntity(Entities[0]);
	EntityManager.FlushCommands();
	const TConstArrayView<FTransform> PublishedAfterPartialDespawn = Debugger->GetDebugVisInstanceTransforms(VisualType);
	UTEST_EQUAL(TEXT("Published instance count drops to 1 after partial despawn"), PublishedAfterPartialDespawn.Num(), 1);
	UTEST_TRUE(TEXT("Surviving entity 1 location remains published")
		, ContainsLocation(PublishedAfterPartialDespawn, InitialTransforms[1].GetLocation()));
	UTEST_EQUAL(TEXT("Group entity still built with 1 remaining instance"), Debugger->GetDebugVisGroupEntityCount(), 1);
	RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("Group fragment still exists"), RenderISM);
	UTEST_EQUAL(TEXT("Group live count updated to 1"), RenderISM->NumLiveInstances, 1);

	const TArray<FTransform> RespawnTransform = { FTransform(FVector(50.0, 60.0, 70.0)) };
	const TArray<FMassEntityHandle> Respawned = SpawnDebugVisEntities(EntityManager, Archetype, VisualType, RespawnTransform);
	UTEST_EQUAL(TEXT("Respawned 1 entity"), Respawned.Num(), 1);
	UTEST_EQUAL(TEXT("Published instance count back to 2"), Debugger->GetDebugVisInstanceTransforms(VisualType).Num(), 2);

	// Destroy Respawned[0] without flushing, then move Entities[1] and run UDebugVisLocationProcessor.
	// The interleaved flush must publish the moved location rather than stale pre-move state.
	EntityManager.DestroyEntity(Respawned[0]);
	const FVector FinalMovedLocation(1500.0, 1600.0, 1700.0);
	EntityManager.GetFragmentDataChecked<FTransformFragment>(Entities[1]).GetMutableTransform().SetLocation(FinalMovedLocation);
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
	}
	UTEST_FALSE(TEXT("Visuals clean after interleaved observer + location flush"), Debugger->HasDirtyDebugVisuals());
	RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("Group fragment present after interleaved flush"), RenderISM);
	UTEST_EQUAL(TEXT("Group live count is 1 after interleaved flush"), RenderISM->NumLiveInstances, 1);
	const FMassRenderPrimitiveFragment* MovedPrimitive = EntityManager.GetFragmentDataPtr<FMassRenderPrimitiveFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("Primitive fragment present after interleaved flush"), MovedPrimitive);
	UTEST_TRUE(TEXT("Group WorldBounds center reflects post-move location")
		, MovedPrimitive->WorldBounds.Origin.Equals(FinalMovedLocation, 1.0));

	const TArray<FMassEntityHandle> RemainingEntities = { Entities[1] };
	EntityManager.BatchDestroyEntities(RemainingEntities);
	UTEST_EQUAL(TEXT("Published instance count drops to 0 after full despawn"), Debugger->GetDebugVisInstanceTransforms(VisualType).Num(), 0);
	UTEST_EQUAL(TEXT("Built group entity count drops to 0 after full despawn"), Debugger->GetDebugVisGroupEntityCount(), 0);
	UTEST_FALSE(TEXT("Group entity destroyed when last instance despawns"), EntityManager.IsEntityValid(GroupEntity));

	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMRenderProxyTest
	, "System.Mass.Debug.MassEngineISM.RenderProxyAndGPUBuffers"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
bool FMassDebugVisISMRenderProxyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorld.World->GetSubsystem<UMassEndOfFrameSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);
	UTEST_NOT_NULL(TEXT("UMassEndOfFrameSubsystem"), EndOfFrameSubsystem);

	FAgentDebugVisualization VisualDesc;
	VisualDesc.Mesh = CubeMesh;
	const uint16 VisualType = Debugger->AddDebugVisType(VisualDesc);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);
	const TArray<FTransform> InitialTransforms =
		{
			FTransform(FVector(100.0, 200.0, 300.0)),
			FTransform(FVector(400.0, 500.0, 600.0)),
		};
	const TArray<FMassEntityHandle> Entities = SpawnDebugVisEntities(EntityManager, Archetype, VisualType, InitialTransforms);
	const FMassEntityHandle GroupEntity = Debugger->GetDebugVisGroupEntity(VisualType);
	const FMassRenderISMFragment* RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment present"), RenderISM);
	UTEST_NOT_NULL(TEXT("Proxy desc allocated"), RenderISM->InstancedStaticMeshSceneProxyDesc.Get());

	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	// Re-fetch fragment pointers after SendEndOfFrameUpdates: UMassCreateRenderStateProcessor adds a tag and moves the entity's archetype.
	const FMassPrimitiveRenderStateFragment* RenderState = EntityManager.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassPrimitiveRenderStateFragment present"), RenderState);
	UTEST_TRUE(TEXT("Render state helper created"), RenderState->HasRenderStateHelper());
	UTEST_TRUE(TEXT("Scene proxy created under renderer"), RenderState->GetRenderStateHelper().IsRenderStateCreated());

	RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment present after create pass"), RenderISM);
	UTEST_NOT_NULL(TEXT("Proxy desc present after create pass"), RenderISM->InstancedStaticMeshSceneProxyDesc.Get());

	TSharedPtr<FInstanceDataSceneProxy, ESPMode::ThreadSafe> DataProxy =
		RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy;
	UTEST_TRUE(TEXT("Instance data scene proxy created"), DataProxy.IsValid());
	if (FInstanceDataUpdateTaskInfo* TaskInfo = DataProxy->GetUpdateTaskInfo())
	{
		TaskInfo->WaitForUpdateCompletion();
	}
	const FInstanceSceneDataBuffers* Buffers = DataProxy->GeInstanceSceneDataBuffers();
	UTEST_NOT_NULL(TEXT("Instance scene data buffers present"), Buffers);
	UTEST_EQUAL(TEXT("GPU instance buffer holds 2 instances"), Buffers->GetNumInstances(), 2);

	UDebugVisLocationProcessor* LocationProcessor = NewObject<UDebugVisLocationProcessor>(GetTransientPackage());
	LocationProcessor->CallInitialize(TestWorld.World, EntityManager.AsShared());
	const FVector MovedLocation(900.0, 800.0, 700.0);
	EntityManager.GetFragmentDataChecked<FTransformFragment>(Entities[0]).GetMutableTransform().SetLocation(MovedLocation);
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
	}

	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();

	RenderISM = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
	UTEST_NOT_NULL(TEXT("FMassRenderISMFragment present after move"), RenderISM);
	UTEST_NOT_NULL(TEXT("Proxy desc present after move"), RenderISM->InstancedStaticMeshSceneProxyDesc.Get());

	DataProxy = RenderISM->InstancedStaticMeshSceneProxyDesc->InstanceDataSceneProxy;
	UTEST_TRUE(TEXT("Instance data scene proxy valid after move"), DataProxy.IsValid());
	if (FInstanceDataUpdateTaskInfo* TaskInfo = DataProxy->GetUpdateTaskInfo())
	{
		TaskInfo->WaitForUpdateCompletion();
	}
	Buffers = DataProxy->GeInstanceSceneDataBuffers();
	UTEST_NOT_NULL(TEXT("Instance scene data buffers valid after move"), Buffers);
	UTEST_EQUAL(TEXT("GPU instance buffer still holds 2 instances"), Buffers->GetNumInstances(), 2);
	bool bFoundMovedInGPU = false;
	for (int32 BufferIndex = 0; BufferIndex < Buffers->GetNumInstances(); ++BufferIndex)
	{
		const FVector BufferLocation = FVector(Buffers->GetInstanceToWorld(BufferIndex).GetOrigin());
		if (BufferLocation.Equals(MovedLocation, 1.0))
		{
			bFoundMovedInGPU = true;
			break;
		}
	}
	UTEST_TRUE(TEXT("GPU instance buffer reflects moved entity location"), bFoundMovedInGPU);

	EntityManager.BatchDestroyEntities(Entities);
	EndOfFrameSubsystem->SendEndOfFrameUpdates();
	FlushRenderingCommands();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMInvalidAndNullMeshTest
	, "System.Mass.Debug.MassEngineISM.InvalidAndNullMeshTypes"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMInvalidAndNullMeshTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);

	UTEST_NULL(TEXT("Negative VisualType returns null mesh"), Debugger->GetDebugVisStaticMesh(INDEX_NONE));
	UTEST_NULL(TEXT("Out-of-range VisualType returns null mesh"), Debugger->GetDebugVisStaticMesh(99));
	UTEST_EQUAL(TEXT("Negative VisualType returns empty transforms"), Debugger->GetDebugVisInstanceTransforms(-5).Num(), 0);
	UTEST_FALSE(TEXT("Invalid VisualType returns unset group handle"), Debugger->GetDebugVisGroupEntity(99).IsValid());

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);

	// Null mesh visual type with live entities creates zero group entities and stays clean across ticks.
	FAgentDebugVisualization NullMeshDesc;
	NullMeshDesc.Mesh = nullptr;
	const uint16 NullMeshType = Debugger->AddDebugVisType(NullMeshDesc);
	const TArray<FTransform> NullMeshTransform = { FTransform(FVector(5.0, 6.0, 7.0)) };
	const TArray<FMassEntityHandle> NullMeshEntities = SpawnDebugVisEntities(EntityManager, Archetype, NullMeshType, NullMeshTransform);
	UTEST_EQUAL(TEXT("Null-mesh type creates zero group entities"), Debugger->GetDebugVisGroupEntityCount(), 0);

	UDebugVisLocationProcessor* LocationProcessor = NewObject<UDebugVisLocationProcessor>(GetTransientPackage());
	LocationProcessor->CallInitialize(TestWorld.World, EntityManager.AsShared());
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
		UTEST_FALSE(TEXT("Null-mesh type stays clean after location tick"), Debugger->HasDirtyDebugVisuals());
		UTEST_FALSE(TEXT("Null-mesh tick queues no deferred flush")
			, ProcessingContext.GetExecutionContext().Defer().HasPendingCommands());
	}
	UTEST_EQUAL(TEXT("Null-mesh type still has zero group entities after location tick"), Debugger->GetDebugVisGroupEntityCount(), 0);
	EntityManager.BatchDestroyEntities(NullMeshEntities);

	// Fresh UStaticMesh with empty bounds must produce finite bounds, and ClearDebugVisuals keeps registered types.
	UStaticMesh* EmptyMesh = NewObject<UStaticMesh>(GetTransientPackage());
	FAgentDebugVisualization EmptyBoxDesc;
	EmptyBoxDesc.Mesh = EmptyMesh;
	const uint16 EmptyBoxType = Debugger->AddDebugVisType(EmptyBoxDesc);
	const TArray<FTransform> EmptyBoxTransform = { FTransform(FVector(10.0, 20.0, 30.0)) };
	const TArray<FMassEntityHandle> EmptyBoxEntities = SpawnDebugVisEntities(EntityManager, Archetype, EmptyBoxType, EmptyBoxTransform);
	const FMassEntityHandle EmptyBoxGroup = Debugger->GetDebugVisGroupEntity(EmptyBoxType);
	UTEST_TRUE(TEXT("Group created for empty-box mesh")
		, EntityManager.IsEntityValid(EmptyBoxGroup) && EntityManager.IsEntityBuilt(EmptyBoxGroup));
	const FMassRenderPrimitiveFragment* PrimitiveFrag = EntityManager.GetFragmentDataPtr<FMassRenderPrimitiveFragment>(EmptyBoxGroup);
	UTEST_NOT_NULL(TEXT("Primitive fragment exists"), PrimitiveFrag);
	UTEST_FALSE(TEXT("LocalBounds has no NaN with invalid mesh FBox"), PrimitiveFrag->LocalBounds.ContainsNaN());
	UTEST_FALSE(TEXT("WorldBounds has no NaN with invalid mesh FBox"), PrimitiveFrag->WorldBounds.ContainsNaN());

	const int32 TypesBeforeClear = Debugger->GetNumDebugVisTypes();
	Debugger->ClearDebugVisuals();
	UTEST_EQUAL(TEXT("ClearDebugVisuals preserves registered visual type count"), Debugger->GetNumDebugVisTypes(), TypesBeforeClear);
	UTEST_EQUAL(TEXT("ClearDebugVisuals destroys all built group entities"), Debugger->GetDebugVisGroupEntityCount(), 0);
	UTEST_FALSE(TEXT("Empty-box group entity destroyed on ClearDebugVisuals"), EntityManager.IsEntityValid(EmptyBoxGroup));
	EntityManager.BatchDestroyEntities(EmptyBoxEntities);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMFragmentRemovalAndMultiTypeTest
	, "System.Mass.Debug.MassEngineISM.FragmentRemovalAndMultiType"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMFragmentRemovalAndMultiTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UStaticMesh* SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);
	UTEST_NOT_NULL(TEXT("Sphere mesh"), SphereMesh);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);

	// Fragment-only removal (entity stays alive without FSimDebugVisFragment) tears down the group entity.
	FAgentDebugVisualization CubeDesc;
	CubeDesc.Mesh = CubeMesh;
	const uint16 CubeType = Debugger->AddDebugVisType(CubeDesc);
	const TArray<FTransform> FragRemoveTransform = { FTransform(FVector(15.0, 25.0, 35.0)) };
	const TArray<FMassEntityHandle> FragRemoveEntities = SpawnDebugVisEntities(EntityManager, Archetype, CubeType, FragRemoveTransform);
	const FMassEntityHandle FragRemoveGroup = Debugger->GetDebugVisGroupEntity(CubeType);
	UTEST_TRUE(TEXT("Group entity built before fragment removal"), EntityManager.IsEntityValid(FragRemoveGroup));
	EntityManager.RemoveFragmentFromEntity(FragRemoveEntities[0], FSimDebugVisFragment::StaticStruct());
	EntityManager.FlushCommands();
	UTEST_TRUE(TEXT("Entity remains alive after fragment removal"), EntityManager.IsEntityValid(FragRemoveEntities[0]));
	UTEST_EQUAL(TEXT("Group entity torn down on FSimDebugVisFragment removal"), Debugger->GetDebugVisGroupEntityCount(), 0);
	UTEST_FALSE(TEXT("Removed group entity no longer valid"), EntityManager.IsEntityValid(FragRemoveGroup));
	EntityManager.BatchDestroyEntities(FragRemoveEntities);

	// Multiple visual types active concurrently stay isolated across partial despawns.
	FAgentDebugVisualization SphereDesc;
	SphereDesc.Mesh = SphereMesh;
	const uint16 SphereType = Debugger->AddDebugVisType(SphereDesc);
	const TArray<FTransform> MultiTransformsA = { FTransform(FVector(100.0, 0.0, 0.0)) };
	const TArray<FTransform> MultiTransformsB = { FTransform(FVector(200.0, 0.0, 0.0)) };
	const TArray<FMassEntityHandle> CubeEntities = SpawnDebugVisEntities(EntityManager, Archetype, CubeType, MultiTransformsA);
	const TArray<FMassEntityHandle> SphereEntities = SpawnDebugVisEntities(EntityManager, Archetype, SphereType, MultiTransformsB);
	UTEST_EQUAL(TEXT("Two concurrent group entities built"), Debugger->GetDebugVisGroupEntityCount(), 2);
	EntityManager.BatchDestroyEntities(CubeEntities);
	UTEST_EQUAL(TEXT("Despawning cube type leaves sphere group active"), Debugger->GetDebugVisGroupEntityCount(), 1);
	UTEST_FALSE(TEXT("Cube group destroyed"), EntityManager.IsEntityValid(Debugger->GetDebugVisGroupEntity(CubeType)));
	UTEST_TRUE(TEXT("Sphere group still active"), EntityManager.IsEntityActive(Debugger->GetDebugVisGroupEntity(SphereType)));
	EntityManager.BatchDestroyEntities(SphereEntities);
	UTEST_EQUAL(TEXT("Both group entities destroyed"), Debugger->GetDebugVisGroupEntityCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMDeferredCommandsTest
	, "System.Mass.Debug.MassEngineISM.DeferredCommandsAndObserverLock"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMDeferredCommandsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);

	FAgentDebugVisualization CubeDesc;
	CubeDesc.Mesh = CubeMesh;
	const uint16 CubeType = Debugger->AddDebugVisType(CubeDesc);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);

	IConsoleVariable* LockObserversCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.commands.LockObserversDuringFlushing"));
	UTEST_NOT_NULL(TEXT("mass.commands.LockObserversDuringFlushing CVar"), LockObserversCVar);
	const bool bPrevLockObservers = LockObserversCVar->GetBool();
	ON_SCOPE_EXIT
	{
		LockObserversCVar->SetWithCurrentPriority(bPrevLockObservers);
	};

	const bool Regimes[] = { false, true };
	for (const bool bLockObservers : Regimes)
	{
		LockObserversCVar->SetWithCurrentPriority(bLockObservers);

		const FMassEntityHandle ReservedEntity = EntityManager.ReserveEntity();
		EntityManager.Defer().PushCommand<FMassDeferredCommand<EMassCommandOperationType::Create>>(
			[ReservedEntity, Archetype, CubeType](FMassEntityManager& InEntityManager)
			{
				const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = InEntityManager.GetOrMakeCreationContext();
				InEntityManager.BuildEntity(ReservedEntity, Archetype, FMassArchetypeSharedFragmentValues());
				InEntityManager.GetFragmentDataChecked<FTransformFragment>(ReservedEntity).SetTransform(
					FTransform(FVector(12.0, 34.0, 56.0)));
				InEntityManager.GetFragmentDataChecked<FSimDebugVisFragment>(ReservedEntity).VisualType = static_cast<int16>(CubeType);
			});
		EntityManager.FlushCommands();

		UTEST_EQUAL(TEXT("Deferred create built group entity"), Debugger->GetDebugVisGroupEntityCount(), 1);
		const FMassEntityHandle GroupEntity = Debugger->GetDebugVisGroupEntity(CubeType);
		UTEST_TRUE(TEXT("Deferred create group entity valid and built")
			, EntityManager.IsEntityValid(GroupEntity) && EntityManager.IsEntityBuilt(GroupEntity));

		EntityManager.Defer().DestroyEntity(ReservedEntity);
		EntityManager.FlushCommands();

		UTEST_EQUAL(TEXT("Deferred destroy tore down group entity"), Debugger->GetDebugVisGroupEntityCount(), 0);
		UTEST_FALSE(TEXT("Deferred destroy released group entity"), EntityManager.IsEntityValid(GroupEntity));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMTraitRegistrationTest
	, "System.Mass.Debug.MassEngineISM.TraitRegistration"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMTraitRegistrationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this))
	{
		return false;
	}

	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);

	FAgentDebugVisualization CubeDesc;
	CubeDesc.Mesh = CubeMesh;

	const int32 ActorsBeforeTrait = TestWorld.World->PersistentLevel->Actors.Num();
	UMassEntityConfigAsset* ConfigAsset = NewObject<UMassEntityConfigAsset>(GetTransientPackage());
	UMassEntityTraitBase* AddedTrait = ConfigAsset->AddTrait(UMassDebugVisualizationTrait::StaticClass());
	UTEST_NOT_NULL(TEXT("Added UMassDebugVisualizationTrait"), AddedTrait);
	FStructProperty* DebugShapeProperty = FindFProperty<FStructProperty>(UMassDebugVisualizationTrait::StaticClass(), TEXT("DebugShape"));
	UTEST_NOT_NULL(TEXT("DebugShape property on trait"), DebugShapeProperty);
	*DebugShapeProperty->ContainerPtrToValuePtr<FAgentDebugVisualization>(AddedTrait) = CubeDesc;
	const FMassEntityTemplate& BuiltTemplate = ConfigAsset->GetOrCreateEntityTemplate(*TestWorld.World);
	UTEST_EQUAL(TEXT("Trait BuildTemplate spawns zero actors"), TestWorld.World->PersistentLevel->Actors.Num(), ActorsBeforeTrait);
	int16 TraitVisualType = INDEX_NONE;
	for (const FInstancedStruct& InitialValue : BuiltTemplate.GetInitialFragmentValues())
	{
		if (const FSimDebugVisFragment* Frag = InitialValue.GetPtr<FSimDebugVisFragment>())
		{
			TraitVisualType = Frag->VisualType;
			break;
		}
	}
	UTEST_TRUE(TEXT("Trait registered a valid visual type"), TraitVisualType >= 0);
	UTEST_EQUAL(TEXT("Trait registered CubeMesh on UMassDebuggerSubsystem"), Debugger->GetDebugVisStaticMesh(TraitVisualType), CubeMesh);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMWorldTeardownTest
	, "System.Mass.Debug.MassEngineISM.WorldTeardown"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMWorldTeardownTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FAgentDebugVisualization CubeDesc;
	CubeDesc.Mesh = CubeMesh;

	// Editor-style world teardown without EndPlay:
	// 1. PreDeinitialize must destroy live MassEngine groups before SubsystemCollection::Deinitialize runs.
	// 2. A deferred destroy flushed inside UMassEntitySubsystem::Deinitialize must not recreate a group mid-deinit.
	{
		constexpr bool bInformEngineOfWorld = false;
		UWorld* EditorWorld = UWorld::CreateWorld(EWorldType::Editor, bInformEngineOfWorld, TEXT("MassDebugVisEditorTeardownWorld"));
		UTEST_NOT_NULL(TEXT("Editor teardown test world"), EditorWorld);
		GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(EditorWorld);
		bool bEditorWorldDestroyed = false;
		FDelegateHandle PostCleanupHandle;
		ON_SCOPE_EXIT
		{
			if (PostCleanupHandle.IsValid())
			{
				FWorldDelegates::OnPostWorldCleanup.Remove(PostCleanupHandle);
			}
			if (!bEditorWorldDestroyed)
			{
				GEngine->DestroyWorldContext(EditorWorld);
				EditorWorld->RemoveFromRoot();
				EditorWorld->DestroyWorld(bInformEngineOfWorld);
			}
		};

		UMassEntitySubsystem* EditorEntitySubsystem = EditorWorld->GetSubsystem<UMassEntitySubsystem>();
		UMassDebuggerSubsystem* EditorDebugger = EditorWorld->GetSubsystem<UMassDebuggerSubsystem>();
		UTEST_NOT_NULL(TEXT("Editor UMassEntitySubsystem"), EditorEntitySubsystem);
		UTEST_NOT_NULL(TEXT("Editor UMassDebuggerSubsystem"), EditorDebugger);

		const uint16 EditorCubeType = EditorDebugger->AddDebugVisType(CubeDesc);
		FMassEntityManager& EditorEntityManager = EditorEntitySubsystem->GetMutableEntityManager();
		const FMassArchetypeHandle EditorArchetype = CreateDebugVisArchetype(EditorEntityManager);
		const TArray<FTransform> EditorTransforms =
			{
				FTransform(FVector(4.0, 5.0, 6.0)),
				FTransform(FVector(7.0, 8.0, 9.0)),
			};
		const TArray<FMassEntityHandle> EditorEntities =
			SpawnDebugVisEntities(EditorEntityManager, EditorArchetype, EditorCubeType, EditorTransforms);
		const FMassEntityHandle EditorGroupEntity = EditorDebugger->GetDebugVisGroupEntity(EditorCubeType);
		UTEST_EQUAL(TEXT("Editor world built group entity before DestroyWorld"), EditorDebugger->GetDebugVisGroupEntityCount(), 1);
		UTEST_TRUE(TEXT("Editor group entity valid before DestroyWorld"), EditorEntityManager.IsEntityValid(EditorGroupEntity));

		// Queue a deferred destroy of entity 0 so flushing after PreDeinitialize fires URemoveDebugVisProcessor while entity 1 is alive.
		EditorEntityManager.Defer().DestroyEntity(EditorEntities[0]);

		bool bPostWorldCleanupFired = false;
		bool bGroupValidAfterPreDeinit = true;
		int32 GroupCountAfterPreDeinit = INDEX_NONE;
		bool bGroupRecreatedAfterDeinitFlush = true;
		PostCleanupHandle = FWorldDelegates::OnPostWorldCleanup.AddLambda(
			[EditorWorld, EditorDebugger, &EditorEntityManager, EditorGroupEntity, EditorCubeType
				, &bPostWorldCleanupFired, &bGroupValidAfterPreDeinit, &GroupCountAfterPreDeinit
				, &bGroupRecreatedAfterDeinitFlush]
			(UWorld* World, bool /*bSessionEnded*/, bool bCleanupResources)
			{
				if (World == EditorWorld && bCleanupResources)
				{
					bPostWorldCleanupFired = true;
					bGroupValidAfterPreDeinit = EditorEntityManager.IsEntityValid(EditorGroupEntity);
					GroupCountAfterPreDeinit = EditorDebugger->GetDebugVisGroupEntityCount();

					// Flush before SubsystemCollection::Deinitialize resets VisualDataGroups so bIsDeinitializing is actually tested.
					EditorEntityManager.FlushCommands();
					bGroupRecreatedAfterDeinitFlush = EditorDebugger->GetDebugVisGroupEntity(EditorCubeType).IsValid();
				}
			});

		bEditorWorldDestroyed = true;
		GEngine->DestroyWorldContext(EditorWorld);
		EditorWorld->RemoveFromRoot();
		EditorWorld->DestroyWorld(bInformEngineOfWorld);
		FWorldDelegates::OnPostWorldCleanup.Remove(PostCleanupHandle);
		PostCleanupHandle.Reset();

		UTEST_TRUE(TEXT("OnPostWorldCleanup fired after PreDeinitialize"), bPostWorldCleanupFired);
		UTEST_FALSE(TEXT("PreDeinitialize destroyed the live MassEngine group entity"), bGroupValidAfterPreDeinit);
		UTEST_EQUAL(TEXT("PreDeinitialize reduced active group count to 0"), GroupCountAfterPreDeinit, 0);
		UTEST_FALSE(TEXT("Post-PreDeinitialize flush did not recreate a group entity"), bGroupRecreatedAfterDeinitFlush);
	}

	// Game-world teardown with a live render state exercises PreDeinitialize cleanly.
	{
		FScopedDebugVisTestWorld TestWorld;
		if (!TestWorld.Initialize(*this))
		{
			return false;
		}
		UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
		UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
		UMassEndOfFrameSubsystem* EndOfFrameSubsystem = TestWorld.World->GetSubsystem<UMassEndOfFrameSubsystem>();
		UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
		UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);
		UTEST_NOT_NULL(TEXT("UMassEndOfFrameSubsystem"), EndOfFrameSubsystem);

		const uint16 CubeType = Debugger->AddDebugVisType(CubeDesc);
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
		const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);
		SpawnDebugVisEntities(EntityManager, Archetype, CubeType, { FTransform(FVector(1.0, 2.0, 3.0)) });
		UTEST_EQUAL(TEXT("Group entity live before game-world teardown"), Debugger->GetDebugVisGroupEntityCount(), 1);
		EndOfFrameSubsystem->SendEndOfFrameUpdates();
		FlushRenderingCommands();
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassDebugVisISMDedicatedServerTest
	, "System.Mass.Debug.MassEngineISM.DedicatedServerSkipsGroupEntity"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMassDebugVisISMDedicatedServerTest::RunTest(const FString& Parameters)
{
	using namespace UE::Mass::Debug::ISMTests;

	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL(TEXT("Cube mesh"), CubeMesh);

	FScopedDebugVisTestWorld TestWorld;
	if (!TestWorld.Initialize(*this, NM_DedicatedServer))
	{
		return false;
	}
	UTEST_EQUAL(TEXT("Test world runs as NM_DedicatedServer"), TestWorld.World->GetNetMode(), NM_DedicatedServer);

	UMassEntitySubsystem* EntitySubsystem = TestWorld.World->GetSubsystem<UMassEntitySubsystem>();
	UMassDebuggerSubsystem* Debugger = TestWorld.World->GetSubsystem<UMassDebuggerSubsystem>();
	UTEST_NOT_NULL(TEXT("UMassEntitySubsystem"), EntitySubsystem);
	UTEST_NOT_NULL(TEXT("UMassDebuggerSubsystem"), Debugger);

	FAgentDebugVisualization CubeDesc;
	CubeDesc.Mesh = CubeMesh;
	const uint16 CubeType = Debugger->AddDebugVisType(CubeDesc);

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const FMassArchetypeHandle Archetype = CreateDebugVisArchetype(EntityManager);
	const TArray<FTransform> Transforms = { FTransform(FVector(77.0, 88.0, 99.0)) };
	const TArray<FMassEntityHandle> Entities = SpawnDebugVisEntities(EntityManager, Archetype, CubeType, Transforms);

	UDebugVisLocationProcessor* LocationProcessor = NewObject<UDebugVisLocationProcessor>(GetTransientPackage());
	LocationProcessor->CallInitialize(TestWorld.World, EntityManager.AsShared());
	{
		FMassProcessingContext ProcessingContext(EntityManager, 0.016f);
		UE::Mass::Executor::Run(*LocationProcessor, ProcessingContext);
		UTEST_EQUAL(TEXT("Dedicated server publishes zero CPU transforms"), Debugger->GetDebugVisInstanceTransforms(CubeType).Num(), 0);
		UTEST_FALSE(TEXT("Dedicated server leaves debug visuals clean"), Debugger->HasDirtyDebugVisuals());
		UTEST_FALSE(TEXT("Dedicated server queues no deferred flush"), ProcessingContext.GetExecutionContext().Defer().HasPendingCommands());
	}

	UTEST_EQUAL(TEXT("Dedicated server creates zero MassEngine ISM group entities"), Debugger->GetDebugVisGroupEntityCount(), 0);
	UTEST_FALSE(TEXT("Dedicated server leaves GroupEntity handle unset"), Debugger->GetDebugVisGroupEntity(CubeType).IsValid());

	EntityManager.BatchDestroyEntities(Entities);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
