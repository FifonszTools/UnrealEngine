// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "ActorEntityComponent.h"
#include "ActorEntitySubsystem.h"
#include "AITypes.h"
#include "CollisionQueryParams.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EntityEQSTestUtils.h"
#include "EnvironmentQuery/Contexts/EnvQueryContext_Querier.h"
#include "EnvironmentQuery/EnvQueryManager.h"
#include "EnvironmentQuery/EnvQueryTypes.h"
#include "EnvironmentQuery/Items/EnvQueryItemType_Actor.h"
#include "GameFramework/Actor.h"
#include "Items/EnvQueryItemType_Entity.h"
#include "Misc/AutomationTest.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "UObject/Package.h"
#include "VersePackedMesh.h"
#include "UObject/WeakObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSItemTypeQuerierRegistryTest, "System.AI.EQS.Entity.ItemType.QuerierRegistry", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSItemTypeQuerierRegistryTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	verse::entity* Entity = SpawnEntity(World, FTransform::Identity, /*bWithCollision=*/false);
	if (!Entity)
	{
		AddError(TEXT("Failed to spawn the querier entity"));
		return false;
	}

	verse::simulation_entity* RootEntity = ASimulationEntity::GetRootSimulationEntity(World);
	if (!RootEntity)
	{
		AddError(TEXT("The test world has no root simulation entity"));
		return false;
	}

	const UEnvQueryItemType_Entity* EntityItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!EntityItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	TestTrue(TEXT("verse::entity derives from UBaseEntity, the registered querier base class"), verse::entity::StaticClass()->IsChildOf(UBaseEntity::StaticClass()));
	TestTrue(TEXT("An entity querier uses the entity item type"), UEnvQueryManager::FindQuerierItemType(Entity) == EntityItemType);
	TestTrue(TEXT("The root simulation entity (an entity subclass) uses the entity item type"), UEnvQueryManager::FindQuerierItemType(RootEntity) == EntityItemType);
	TestTrue(TEXT("Actors keep the actor item type"), UEnvQueryManager::FindQuerierItemType(GetDefault<AActor>()) == GetDefault<UEnvQueryItemType_Actor>());
	TestNull(TEXT("An unrelated class has no item type"), UEnvQueryManager::FindQuerierItemType(GetTransientPackage()));
	TestTrue(TEXT("The blackboard object class is verse::entity"), EntityItemType->GetBlackboardObjectClass() == verse::entity::StaticClass());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSItemTypeLocationRotationForwardTest, "System.AI.EQS.Entity.ItemType.LocationRotationForward", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSItemTypeLocationRotationForwardTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	const FTransform Transform(FRotator(0.0, 90.0, 0.0), FVector(100.0, 200.0, 300.0));
	verse::entity* Entity = SpawnEntity(World, Transform, /*bWithCollision=*/false);
	if (!Entity)
	{
		AddError(TEXT("Failed to spawn the item entity"));
		return false;
	}

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!ItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	TArray<uint8> RawData;
	RawData.SetNumZeroed(WeakPtrSize);
	UEnvQueryItemType_Entity::SetValue(RawData.GetData(), FWeakObjectPtr(Entity));

	const FVector Location = ItemType->GetItemLocation(RawData.GetData());
	TestTrue(FString::Printf(TEXT("Item location %s is the entity location"), *Location.ToString()), Location.Equals(Transform.GetLocation(), 0.01));

	const FRotator Rotation = ItemType->GetItemRotation(RawData.GetData());
	TestTrue(FString::Printf(TEXT("Item rotation %s has yaw 90"), *Rotation.ToString()), FMath::IsNearlyEqual(Rotation.Yaw, 90.0, 0.01));

	FVector Forward = FVector::ZeroVector;
	TestTrue(TEXT("The entity has a forward"), ItemType->GetObjectForward(*Entity, Forward));
	TestTrue(FString::Printf(TEXT("Forward %s is about (0, 1, 0)"), *Forward.ToString()), Forward.Equals(FVector(0.0, 1.0, 0.0), 0.001));
	TestTrue(FString::Printf(TEXT("Forward %s is a unit vector"), *Forward.ToString()), Forward.IsUnit(0.001));

	TestTrue(TEXT("The item object is the entity"), ItemType->GetItemObject(RawData.GetData()) == Entity);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSItemTypeInvalidWithoutTransformOrSceneTest, "System.AI.EQS.Entity.ItemType.InvalidWithoutTransformOrScene", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSItemTypeInvalidWithoutTransformOrSceneTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	verse::entity* EntityWithoutTransform = SpawnEntity(World, FTransform::Identity, /*bWithCollision=*/false, {}, /*bWithTransform=*/false);
	if (!EntityWithoutTransform)
	{
		AddError(TEXT("Failed to spawn the entity without a transform_component"));
		return false;
	}
	if (EntityWithoutTransform->GetTransformComponent())
	{
		AddError(TEXT("The entity spawned without a transform_component has one"));
		return false;
	}
	TestTrue(TEXT("The entity without a transform_component is in the scene"), EntityWithoutTransform->IsInScene());

	verse::simulation_entity* RootEntity = ASimulationEntity::GetRootSimulationEntity(World);
	if (!RootEntity)
	{
		AddError(TEXT("The test world has no root simulation entity"));
		return false;
	}

	// Never added to the simulation, so it has a transform but is not in the scene
	verse::entity* EntityNotInScene = NewObject<verse::entity>(RootEntity, NAME_None, RF_Transient);
	verse::transform_component* TransformComponent = EntityNotInScene->GetOrCreateComponentByType<verse::transform_component>();
	if (!TransformComponent)
	{
		AddError(TEXT("Failed to add a transform_component to the entity outside the scene"));
		return false;
	}
	TransformComponent->SetGlobalFTransform(FTransform(FVector(10.0, 20.0, 30.0)));
	TestFalse(TEXT("The entity outside the scene is not in the scene"), EntityNotInScene->IsInScene());

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!ItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	struct FCase
	{
		const TCHAR* Name;
		verse::entity* Entity;
	};
	const FCase Cases[] =
	{
		{ TEXT("in-scene entity without a transform_component"), EntityWithoutTransform },
		{ TEXT("entity with a transform_component outside the scene"), EntityNotInScene },
		{ TEXT("zeroed raw data"), nullptr },
	};

	for (const FCase& Case : Cases)
	{
		TArray<uint8> RawData;
		RawData.SetNumZeroed(WeakPtrSize);
		if (Case.Entity)
		{
			UEnvQueryItemType_Entity::SetValue(RawData.GetData(), FWeakObjectPtr(Case.Entity));
		}

		TestFalse(FString::Printf(TEXT("Location is invalid for the %s"), Case.Name), FAISystem::IsValidLocation(ItemType->GetItemLocation(RawData.GetData())));
		TestFalse(FString::Printf(TEXT("Rotation is invalid for the %s"), Case.Name), FAISystem::IsValidRotation(ItemType->GetItemRotation(RawData.GetData())));

		if (Case.Entity)
		{
			FVector Forward = FVector::ZeroVector;
			TestFalse(FString::Printf(TEXT("No forward for the %s"), Case.Name), ItemType->GetObjectForward(*Case.Entity, Forward));
		}
		else
		{
			TestNull(FString::Printf(TEXT("No item object for the %s"), Case.Name), ItemType->GetItemObject(RawData.GetData()));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSItemTypeQuerierContextTest, "System.AI.EQS.Entity.ItemType.QuerierContext", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSItemTypeQuerierContextTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	const FTransform Transform(FRotator(0.0, 45.0, 0.0), FVector(100.0, 200.0, 300.0));
	verse::entity* Entity = SpawnEntity(World, Transform, /*bWithCollision=*/false);
	if (!Entity)
	{
		AddError(TEXT("Failed to spawn the querier entity"));
		return false;
	}

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	const UEnvQueryContext_Querier* QuerierContext = GetDefault<UEnvQueryContext_Querier>();
	if (!ItemType || !QuerierContext)
	{
		AddError(TEXT("Missing the entity item type or querier context default object"));
		return false;
	}

	FEnvQueryInstance Instance;
	Instance.Owner = Entity;
	FEnvQueryContextData ContextData;
	QuerierContext->ProvideContext(Instance, ContextData);

	TestTrue(TEXT("The entity querier context uses the entity item type"), ContextData.ValueType == UEnvQueryItemType_Entity::StaticClass());
	TestEqual(TEXT("The entity querier context has one value"), ContextData.NumValues, 1);
	TestEqual(TEXT("The entity querier context raw size"), ContextData.RawData.Num(), WeakPtrSize);
	if (ContextData.RawData.Num() < WeakPtrSize)
	{
		AddError(TEXT("The entity querier context is too small to hold an entity"));
		return false;
	}

	TestTrue(TEXT("The entity querier context holds the entity"), UEnvQueryItemType_Entity::GetValue(ContextData.RawData.GetData()) == Entity);
	const FVector Location = ItemType->GetItemLocation(ContextData.RawData.GetData());
	TestTrue(FString::Printf(TEXT("Context location %s is the entity location"), *Location.ToString()), Location.Equals(Transform.GetLocation(), 0.01));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSItemTypeIgnoreListExcludesBodyTest, "System.AI.EQS.Entity.ItemType.IgnoreListExcludesBody", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSItemTypeIgnoreListExcludesBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	verse::entity* CubeEntity = SpawnEntity(World, FTransform::Identity, /*bWithCollision=*/true);
	verse::entity* EntityWithoutBody = SpawnEntity(World, FTransform(FVector(0.0, 1000.0, 0.0)), /*bWithCollision=*/false);
	if (!CubeEntity || !EntityWithoutBody)
	{
		AddError(TEXT("Failed to spawn the test entities"));
		return false;
	}

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!ItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	const FVector TraceStart(-4.0 * CubeHalfExtent, 0.0, 0.0);
	const FVector TraceEnd(4.0 * CubeHalfExtent, 0.0, 0.0);
	const FCollisionObjectQueryParams ObjectParams(FCollisionObjectQueryParams::AllObjects);

	const FCollisionQueryParams DefaultParams(SCENE_QUERY_STAT(EntityEQSIgnoreListTest), false);
	TestTrue(TEXT("A trace through the cube hits it with default params"), World->LineTraceTestByObjectType(TraceStart, TraceEnd, ObjectParams, DefaultParams));

	FCollisionQueryParams IgnoreParams = DefaultParams;
	ItemType->AddObjectToIgnoreList(*CubeEntity, IgnoreParams);
	TestFalse(TEXT("A trace through the cube misses it once the cube is on the ignore list"), World->LineTraceTestByObjectType(TraceStart, TraceEnd, ObjectParams, IgnoreParams));

	FCollisionQueryParams WithoutBodyParams = DefaultParams;
	ItemType->AddObjectToIgnoreList(*EntityWithoutBody, WithoutBodyParams);
	TestEqual(TEXT("An entity without a body adds no ignored source object"), WithoutBodyParams.GetIgnoredSourceObjects().Num(), DefaultParams.GetIgnoredSourceObjects().Num());
	TestEqual(TEXT("An entity without a body adds no ignored component"), WithoutBodyParams.GetIgnoredComponents().Num(), DefaultParams.GetIgnoredComponents().Num());
	return true;
}

// Repro for BugHawk 429647 E3: FindActorForEntity checks one parent level only, so a grandchild of an actor-backed entity
// does not ignore the actor.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSReproGrandchildIgnoresOwningActorTest, "System.AI.EQS.Entity.Repro.E3_GrandchildIgnoresOwningActor", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSReproGrandchildIgnoresOwningActorTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	UActorEntitySubsystem* ActorEntities = UActorEntitySubsystem::Get(World);
	if (!ActorEntities)
	{
		AddError(TEXT("The test world has no actor entity subsystem"));
		return false;
	}

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags = RF_Transient;
	AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator, SpawnParameters);
	verse::entity* ActorEntity = SpawnEntity(World, FTransform::Identity, /*bWithCollision=*/false);
	if (!Actor || !ActorEntity)
	{
		AddError(TEXT("Failed to spawn the actor or its entity"));
		return false;
	}

	UActorEntityComponent* ActorBinding = NewObject<UActorEntityComponent>(Actor);
	ActorEntities->RegisterActorEntity(ActorEntity, ActorBinding);

	verse::entity* Child = NewObject<verse::entity>(ActorEntity, NAME_None, RF_Transient);
	if (!ActorEntity->AddEntitiesNative({ Child }))
	{
		AddError(TEXT("Failed to add the child entity"));
		return false;
	}
	verse::entity* Grandchild = NewObject<verse::entity>(Child, NAME_None, RF_Transient);
	if (!Child->AddEntitiesNative({ Grandchild }))
	{
		AddError(TEXT("Failed to add the grandchild entity"));
		return false;
	}

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!ItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	const FCollisionQueryParams DefaultParams(SCENE_QUERY_STAT(EntityEQSReproE3), false);
	const int32 NumDefaultIgnored = DefaultParams.GetIgnoredSourceObjects().Num();

	FCollisionQueryParams ChildParams = DefaultParams;
	ItemType->AddObjectToIgnoreList(*Child, ChildParams);
	TestEqual(TEXT("Control: a child of the actor-backed entity ignores the actor"), ChildParams.GetIgnoredSourceObjects().Num(), NumDefaultIgnored + 1);

	FCollisionQueryParams GrandchildParams = DefaultParams;
	ItemType->AddObjectToIgnoreList(*Grandchild, GrandchildParams);
	TestEqual(TEXT("A grandchild of the actor-backed entity ignores the actor"), GrandchildParams.GetIgnoredSourceObjects().Num(), NumDefaultIgnored + 1);
	return true;
}

#if WITH_EDITOR
// Repro for BugHawk 429647 E2: packed mesh bodies are not enumerated by AddEntityBodyExclusions (no FVerseRigidBody).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityEQSReproPackedMeshIgnoreListTest, "System.AI.EQS.Entity.Repro.E2_PackedMeshBodiesIgnored", UE::EntityEQS::Tests::TestFlags)
bool FEntityEQSReproPackedMeshIgnoreListTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityEQS::Tests;

	FTestWorld TestWorld;
	UWorld* World = TestWorld.World;
	if (!World)
	{
		AddError(TEXT("Failed to create the test world"));
		return false;
	}

	verse::entity* RootEntity = ASimulationEntity::GetRootSimulationEntity(World);
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!RootEntity || !CubeMesh)
	{
		AddError(TEXT("Missing the root entity or the cube mesh"));
		return false;
	}

	verse::entity* Entity = NewObject<verse::entity>(RootEntity, NAME_None, RF_Transient);
	FPackedMeshBuildInput Input;
	FPackedMeshBuildInput::FInstance& BuildInstance = Input.Instances.AddDefaulted_GetRef();
	BuildInstance.Mesh = CubeMesh;
	BuildInstance.Transform = FTransform::Identity;
	UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, GetTransientPackage());
	if (!PackedMesh)
	{
		AddError(TEXT("Failed to build the packed mesh"));
		return false;
	}

	verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
	verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
	verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transient);
	Wrapper->SetAssetPath(PackedMesh->GetPathName());
	MeshComponent->Mesh.Init(Wrapper, MeshComponent);

	TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
	Components.Add(TransformComponent);
	Components.Add(MeshComponent);
	Entity->AddComponentsNative(Components);
	if (!RootEntity->AddEntitiesNative({ Entity }))
	{
		AddError(TEXT("Failed to add the packed mesh entity to the simulation"));
		return false;
	}
	for (int32 Frame = 0; Frame < 3; Frame++)
	{
		World->Tick(LEVELTICK_All, 1.0f / 60.0f);
	}

	const UEnvQueryItemType_Entity* ItemType = GetDefault<UEnvQueryItemType_Entity>();
	if (!ItemType)
	{
		AddError(TEXT("Missing the entity item type default object"));
		return false;
	}

	const FVector TraceStart(-4.0 * CubeHalfExtent, 0.0, 0.0);
	const FVector TraceEnd(4.0 * CubeHalfExtent, 0.0, 0.0);
	const FCollisionObjectQueryParams ObjectParams(FCollisionObjectQueryParams::AllObjects);
	const FCollisionQueryParams DefaultParams(SCENE_QUERY_STAT(EntityEQSReproE2), false);
	if (!World->LineTraceTestByObjectType(TraceStart, TraceEnd, ObjectParams, DefaultParams))
	{
		AddError(TEXT("Precondition: a trace through the packed mesh cube hits it with default params"));
		return false;
	}

	FCollisionQueryParams IgnoreParams = DefaultParams;
	ItemType->AddObjectToIgnoreList(*Entity, IgnoreParams);
	TestFalse(TEXT("A trace through the packed mesh cube misses it once the entity is on the ignore list"), World->LineTraceTestByObjectType(TraceStart, TraceEnd, ObjectParams, IgnoreParams));
	return true;
}
#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
