// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysEntityHost.h"

#include "NetPhysEntityStatusProbe.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Assets/AssetTypes.h"
#include "CollisionQueryParams.h"
#include "Engine/HitResult.h"
#include "Components/BoxComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/ReplicatedState.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityVerseEngineSubsystem.h"
#include "ExecutionEngine.h"
#include "GameFramework/Actor.h"
#include "HasCollisionInterface.h"
#include "HasDynamicsInterface.h"
#include "HasUEPhysicsProperties.h"
#include "IVersePredictsModule.h"
#include "NetPhysEntityTypes.h"
#include "NetPhysTestActors.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestLog.h"
#include "NetworkPhysicsSettingsEntityComponent.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PhysicsReplicationInterface.h"
#include "PhysicsReplicationLODInterface.h"
#include "PhysicsReplicationEntityComponent.h"
#include "ReplicationEntityComponent.h"
#include "RigidBodyComponent.h"
#include "SimulationEntity.h"
#include "SpatialMath/Rotation.h"
#include "SpatialMath/Vector3.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Utils/ContentScopeRepository.h"

namespace UE::NetPhysics::Tests
{

namespace Private
{
	static const TCHAR* BoxMeshPath = TEXT("/VerseEngineAssets/Cube.Cube");

	/** GWorld and the content scope of one world's simulation entity: what a Scene Graph call from test code needs around it. */
	struct FEntityScope
	{
		explicit FEntityScope(UWorld* World)
			: GWorldScope(World)
			, ContentScope(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel))
		{
		}

		FNetPhysScopedGWorld GWorldScope;
		UContentScopeRepository::FScopeGuard ContentScope;
	};

	/** A struct member of a settings struct, found by name: the engine's settings structs cannot be built outside their module, so the asset is filled in through its properties. */
	static void* FindStructMember(const UStruct* Struct, void* Container, const TCHAR* Name, const UStruct*& OutMemberStruct)
	{
		const FStructProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FStructProperty>(Struct, Name) : nullptr;
		OutMemberStruct = Property ? Property->Struct.Get() : nullptr;
		return Property ? Property->ContainerPtrToValuePtr<void>(Container) : nullptr;
	}

	static bool SetBoolMember(const UStruct* Struct, void* Container, const TCHAR* Name, bool bValue)
	{
		const FBoolProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FBoolProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, bValue);
		}
		return Property != nullptr;
	}

	static bool SetFloatMember(const UStruct* Struct, void* Container, const TCHAR* Name, float Value)
	{
		const FFloatProperty* Property = (Struct != nullptr && Container != nullptr) ? FindFProperty<FFloatProperty>(Struct, Name) : nullptr;
		if (Property != nullptr)
		{
			Property->SetPropertyValue_InContainer(Container, Value);
		}
		return Property != nullptr;
	}
}

FName GetEntityHostName()
{
	static const FName EntityName(TEXT("Entity"));
	return EntityName;
}

FName FNetPhysEntityHost::GetName() const
{
	return GetEntityHostName();
}

ENetPhysHostCapability FNetPhysEntityHost::GetStaticCapabilities()
{
	/** No pawn yet, and the physics replication component hands every body to physics replication in Resimulation mode. */
	return ENetPhysHostCapability::Body;
}

ENetPhysHostCapability FNetPhysEntityHost::GetCapabilities() const
{
	return GetStaticCapabilities();
}

void FNetPhysEntityHost::PrepareWorlds(FNetPhysWorldOptions& WorldOptions)
{
	SetupNetTests.SetReplicationSystem(WorldOptions.ReplicationSystem);
	SetupNetTests.BeforeEach();
	bPrepared = true;
	WorldOptions.OnServerWorldCreated = [this](UE::Net::FTestWorlds& TestWorlds)
	{
		SetupNetTests.OnTestWorldCreated(TestWorlds);
	};
}

void FNetPhysEntityHost::Initialize(FNetPhysFixture& InFixture)
{
	Fixture = &InFixture;
	StatusProbe.Reset(NewObject<UNetPhysEntityStatusProbe>(GetTransientPackage()));
	SimulationStartedHandle = GOnEntityPhysicsSimulationStarted.AddLambda([this](UWorld* World, Chaos::FPhysicsObjectHandle PhysicsObject)
	{
		OnSimulationAnnounced(World, PhysicsObject, /*bStarted*/ true);
	});
	SimulationStoppedHandle = GOnEntityPhysicsSimulationStopped.AddLambda([this](UWorld* World, Chaos::FPhysicsObjectHandle PhysicsObject)
	{
		OnSimulationAnnounced(World, PhysicsObject, /*bStarted*/ false);
	});
}

void FNetPhysEntityHost::OnSimulationAnnounced(UWorld* World, Chaos::FPhysicsObjectHandle PhysicsObject, bool bStarted)
{
	if (Fixture == nullptr)
	{
		return;
	}
	for (int32 WorldIndex = 0; WorldIndex < Fixture->NumWorlds(); ++WorldIndex)
	{
		if (Fixture->GetWorld(WorldIndex) == World)
		{
			SimulationAnnouncements.Add(FSimulationAnnouncement{ WorldIndex, PhysicsObject, bStarted });
		}
	}
}

void FNetPhysEntityHost::Shutdown()
{
	GOnEntityPhysicsSimulationStarted.Remove(SimulationStartedHandle);
	GOnEntityPhysicsSimulationStopped.Remove(SimulationStoppedHandle);
	SimulationStartedHandle.Reset();
	SimulationStoppedHandle.Reset();
	SimulationAnnouncements.Reset();
	StatusProbe.Reset();
	if (Fixture != nullptr && Fixture->GetServerWorld() != nullptr)
	{
		Private::FEntityScope ServerScope(Fixture->GetServerWorld());
		for (const FBody& Body : Bodies)
		{
			if (verse::entity* Entity = Body.ServerEntity.Get())
			{
				Entity->RemoveFromParent();
				FEntityTestHelpers::RemoveTedsEntityData(Entity);
			}
			if (AActor* Actor = Body.ServerActor.Get())
			{
				Actor->Destroy();
			}
		}
		if (verse::entity* Floor = ServerFloor.Get())
		{
			Floor->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(Floor);
		}
	}
	Bodies.Reset();
	ServerFloor.Reset();
	Fixture = nullptr;
}

void FNetPhysEntityHost::OnWorldsDestroyed()
{
	if (bPrepared)
	{
		SetupNetTests.AfterEach();
		IVersePredictsModule::Get().ResetAllDataAndCallbacks();
		bPrepared = false;
	}
}

verse::entity* FNetPhysEntityHost::SpawnBoxEntity(const FTransform& Transform)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return nullptr;
	}
	Private::FEntityScope ServerScope(ServerWorld);
	verse::simulation_entity* Simulation = ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
	verse::entity* Entity = FEntityAutomationAccess::CreateEntity(Simulation);
	if (Entity == nullptr)
	{
		return nullptr;
	}
	UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
	if (verse::transform_component* TransformComponent = Entity->CreateComponentNative<verse::transform_component>())
	{
		TransformComponent->SetGlobalFTransform(Transform);
	}
	Entity->CreateComponentNative<verse::net_phys_box_mesh_component>();
	return Entity;
}

verse::entity* FNetPhysEntityHost::SpawnServerOnlyBoxEntity(const FTransform& Transform)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return nullptr;
	}
	Private::FEntityScope ServerScope(ServerWorld);
	verse::simulation_entity* Simulation = ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
	/** Put together outside the scene: the replication of an entity can only be turned off before it enters it. */
	verse::entity* Entity = FEntityAutomationAccess::ConstructEntity(Simulation);
	if (Entity == nullptr)
	{
		return nullptr;
	}
	if (verse::replication_component* Replication = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity))
	{
		Replication->SetReplicationEnabled(false);
	}
	if (verse::transform_component* TransformComponent = Entity->CreateComponentNative<verse::transform_component>())
	{
		TransformComponent->SetGlobalFTransform(Transform);
	}
	Entity->CreateComponentNative<verse::net_phys_box_mesh_component>();
	FEntityAutomationAccess::AddEntity(Simulation, Entity);
	return Entity;
}

void FNetPhysEntityHost::SpawnFloor(float TopZ)
{
	if (ServerFloor.IsValid())
	{
		return;
	}
	/** The box mesh scaled to 100 m by 100 m, one box high, left static. */
	const float HalfExtent = GetBodyHalfHeight();
	const FVector Scale(5000.0 / HalfExtent, 5000.0 / HalfExtent, 1.0);
	ServerFloor = SpawnBoxEntity(FTransform(FQuat::Identity, FVector(0.0, 0.0, TopZ - HalfExtent), Scale));
}

FNetPhysBodyId FNetPhysEntityHost::SpawnBody(const FNetPhysBodyParams& Params)
{
	const FNetPhysBodyParams Defaults;
	if (Params.Mode != EPhysicsReplicationMode::Resimulation)
	{
		ReportUnsupported(TEXT("a body in a replication mode other than Resimulation"));
	}
	if (Params.NetUpdateFrequency != Defaults.NetUpdateFrequency || Params.LocationQuantization != Defaults.LocationQuantization
		|| Params.VelocityQuantization != Defaults.VelocityQuantization || Params.RotationQuantization != Defaults.RotationQuantization)
	{
		ReportUnsupported(TEXT("a body with its own net update frequency or quantization levels"));
	}
	const float HalfExtent = GetBodyHalfHeight();
	const FVector Scale = Params.HalfExtent / HalfExtent;
	const FTransform Transform(Params.Rotation, Params.Location, Scale);
	verse::entity* Entity = Params.bServerOnly ? SpawnServerOnlyBoxEntity(Transform) : SpawnBoxEntity(Transform);
	if (Entity == nullptr)
	{
		return FNetPhysBodyId();
	}
	FBody& Body = Bodies.AddDefaulted_GetRef();
	Body.ServerEntity = Entity;
	Body.Params = Params;
	if (bMakeDynamicAtSpawn && Params.bSimulatePhysics)
	{
		Private::FEntityScope ServerScope(Fixture->GetServerWorld());
		if (verse::net_phys_box_mesh_component* Mesh = Entity->GetComponentByType<verse::net_phys_box_mesh_component>())
		{
			Mesh->Body->HasDynamicsImpl->SetDynamicImpl(true);
			Body.bMadeDynamic = Mesh->Body->HasDynamicsImpl->GetDynamicImpl();
		}
	}
	return FNetPhysBodyId{ Bodies.Num() - 1 };
}

int32 FNetPhysEntityHost::NumBodies() const
{
	return Bodies.Num();
}

float FNetPhysEntityHost::GetBodyHalfHeight() const
{
	if (MeshHalfExtent <= 0.0f)
	{
		const UStaticMesh* BoxMesh = LoadObject<UStaticMesh>(nullptr, Private::BoxMeshPath);
		MeshHalfExtent = BoxMesh ? static_cast<float>(BoxMesh->GetBounds().BoxExtent.Z) : 50.0f;
	}
	return MeshHalfExtent;
}

verse::entity* FNetPhysEntityHost::FindEntity(const FBody& Body, int32 WorldIndex) const
{
	verse::entity* ServerEntity = Body.ServerEntity.Get();
	if (Fixture == nullptr || WorldIndex == FNetPhysFixture::ServerWorldIndex)
	{
		return ServerEntity;
	}
	const TWeakObjectPtr<verse::entity> Known = Body.KnownEntities.IsValidIndex(WorldIndex) ? Body.KnownEntities[WorldIndex] : TWeakObjectPtr<verse::entity>();
	const UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	const int32 ClientId = Fixture->GetClientId(WorldIndex - 1);
	if (ServerEntity == nullptr || TestWorlds == nullptr || ClientId == INDEX_NONE)
	{
		return Known.Get();
	}
	if (!ServerEntity->IsInScene())
	{
		/** Taken out of the scene on the server, the entity is in no world and replicates to nobody. */
		return nullptr;
	}
	if (!TestWorlds->IsServerObjectReplicated(ServerEntity))
	{
		return nullptr;
	}
	return Cast<verse::entity>(TestWorlds->FindReplicatedObjectOnClient(ServerEntity, static_cast<uint32>(ClientId)));
}

verse::net_phys_box_mesh_component* FNetPhysEntityHost::FindMesh(const FBody& Body, int32 WorldIndex) const
{
	const verse::entity* Entity = FindEntity(Body, WorldIndex);
	return Entity ? Entity->GetComponentByType<verse::net_phys_box_mesh_component>() : nullptr;
}

verse::FVerseRigidBody* FNetPhysEntityHost::FindRigidBody(const FBody& Body, int32 WorldIndex) const
{
	verse::net_phys_box_mesh_component* Mesh = FindMesh(Body, WorldIndex);
	verse::FVerseRigidBody* RigidBody = Mesh ? Mesh->GetVerseRigidBody() : nullptr;
	return (RigidBody != nullptr && RigidBody->GetPhysicsObject() != nullptr) ? RigidBody : nullptr;
}

verse::FVerseRigidBody* FNetPhysEntityHost::FindRigidBody(FNetPhysBodyId Body, int32 WorldIndex) const
{
	return Bodies.IsValidIndex(Body.Index) ? FindRigidBody(Bodies[Body.Index], WorldIndex) : nullptr;
}

void FNetPhysEntityHost::OnBeforeFrame()
{
	if (Fixture == nullptr)
	{
		return;
	}
	for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
	{
		for (int32 WorldIndex = 0; WorldIndex < Fixture->NumWorlds(); ++WorldIndex)
		{
			PrepareBody(Bodies[BodyIndex], WorldIndex);
		}
	}
}

void FNetPhysEntityHost::PrepareBody(FBody& Body, int32 WorldIndex)
{
	if (Body.bIsActor)
	{
		return;
	}
	Body.KnownEntities.SetNum(FMath::Max(Body.KnownEntities.Num(), WorldIndex + 1));
	Body.bConfigured.SetNum(FMath::Max(Body.bConfigured.Num(), WorldIndex + 1));
	UWorld* World = Fixture->GetWorld(WorldIndex);
	verse::entity* Entity = FindEntity(Body, WorldIndex);
	if (World == nullptr || Entity == nullptr)
	{
		return;
	}
	if (Body.KnownEntities[WorldIndex].Get() != Entity)
	{
		/** Another entity stands for the body in this world now: its body instance has the spawn parameters still to get. */
		Body.bConfigured[WorldIndex] = false;
	}
	Body.KnownEntities[WorldIndex] = Entity;
	verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	if (RigidBody == nullptr)
	{
		return;
	}
	Private::FEntityScope WorldScope(World);
	Body.SettingsEntities.SetNum(FMath::Max(Body.SettingsEntities.Num(), WorldIndex + 1));
	if (Body.Params.bHasSettings && Body.SettingsEntities[WorldIndex].Get() != Entity)
	{
		/** Each machine's settings component reads its own asset. The clients get theirs first: the server's then replicates onto it instead of making a second one. */
		bool bEveryClientHasSettings = true;
		for (int32 ClientWorld = 1; WorldIndex == FNetPhysFixture::ServerWorldIndex && ClientWorld < Fixture->NumWorlds(); ++ClientWorld)
		{
			bEveryClientHasSettings &= Body.SettingsEntities.IsValidIndex(ClientWorld) && Body.SettingsEntities[ClientWorld].IsValid();
		}
		if (bEveryClientHasSettings)
		{
			Body.SettingsEntities[WorldIndex] = Entity;
			if (!AddSettingsComponent(Body, Entity))
			{
				UE_LOGF(LogNetPhysicsTests, Error, "A property of the network physics settings data asset the entity body sets was not found by name");
			}
		}
	}
	Body.ConfiguredObjects.SetNum(FMath::Max(Body.ConfiguredObjects.Num(), WorldIndex + 1));
	if (Body.ConfiguredObjects[WorldIndex] != RigidBody->GetPhysicsObject())
	{
		Body.bConfigured[WorldIndex] = false;
		Body.ConfiguredObjects[WorldIndex] = RigidBody->GetPhysicsObject();
	}
	if (!Body.bConfigured[WorldIndex])
	{
		/** Nothing replicates these, so every world's body instance gets them. */
		FBodyInstance& BodyInstance = RigidBody->GetBodyInstance();
		BodyInstance.SetEnableGravity(Body.Params.bEnableGravity);
		BodyInstance.SetMassOverride(Body.Params.MassKg, true);
		BodyInstance.UpdateMassProperties();
		BodyInstance.LinearDamping = Body.Params.LinearDamping;
		BodyInstance.AngularDamping = Body.Params.AngularDamping;
		BodyInstance.UpdateDampingProperties();
		BodyInstance.SetUseCCD(Body.Params.bUseCCD);
		if (!Body.Params.bAllowSleep)
		{
			/** A sleep threshold of zero, as the kit's actor bodies have it; a body that may sleep keeps the sleep policy the engine gives an entity body. */
			BodyInstance.SleepFamily = ESleepFamily::Custom;
			BodyInstance.CustomSleepThresholdMultiplier = 0.0f;
			if (const FPhysicsActorHandle Proxy = BodyInstance.GetPhysicsActor())
			{
				Proxy->GetGameThreadAPI().SetSleepThresholdMultiplier(0.0f);
			}
		}
		Body.bConfigured[WorldIndex] = true;
	}
	if (WorldIndex != FNetPhysFixture::ServerWorldIndex || !Body.Params.bSimulatePhysics)
	{
		return;
	}
	if (!Body.bMadeDynamic)
	{
		/** Once every client has the body: the dynamic flag replicates, and a client applies it to the bodies it has then. */
		/** A server-only body has no client to wait for. */
		bool bEveryClientHasBody = true;
		for (int32 ClientWorld = 1; !Body.Params.bServerOnly && ClientWorld < Fixture->NumWorlds(); ++ClientWorld)
		{
			bEveryClientHasBody &= FindRigidBody(Body, ClientWorld) != nullptr;
		}
		verse::net_phys_box_mesh_component* Mesh = FindMesh(Body, WorldIndex);
		if (bEveryClientHasBody && Mesh != nullptr)
		{
			Mesh->Body->HasDynamicsImpl->SetDynamicImpl(true);
			Body.bMadeDynamic = Mesh->Body->HasDynamicsImpl->GetDynamicImpl();
		}
	}
	if (Body.bMadeDynamic && !Body.bVelocitySet && RigidBody->GetIsDynamic())
	{
		RigidBody->SetLinearVelocity(Body.Params.LinearVelocity);
		RigidBody->SetAngularVelocity(FMath::DegreesToRadians(Body.Params.AngularVelocity));
		Body.bVelocitySet = true;
	}
}

bool FNetPhysEntityHost::IsBodyReady(const FBody& Body, int32 WorldIndex) const
{
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	if (RigidBody == nullptr || !Body.bConfigured.IsValidIndex(WorldIndex) || !Body.bConfigured[WorldIndex])
	{
		return false;
	}
	if (Body.Params.bHasSettings && !(Body.SettingsEntities.IsValidIndex(WorldIndex) && Body.SettingsEntities[WorldIndex].IsValid()))
	{
		return false;
	}
	/** A body asked to simulate is there once this world's copy is dynamic and the server gave it its velocity. */
	return !Body.Params.bSimulatePhysics || (Body.bVelocitySet && RigidBody->GetIsDynamic());
}

FNetPhysBodyId FNetPhysEntityHost::SpawnActorBody(const FNetPhysBodyParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(Params.Rotation, Params.Location);
	ANetPhysTestBody* Actor = ServerWorld->SpawnActorDeferred<ANetPhysTestBody>(ANetPhysTestBody::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestBodySetup& Setup = Actor->Setup;
	Setup.Mode = Params.Mode;
	Setup.bEnableGravity = Params.bEnableGravity;
	Setup.bAllowSleep = Params.bAllowSleep;
	Setup.bSimulatePhysics = Params.bSimulatePhysics;
	Setup.HalfExtent = Params.HalfExtent;
	Setup.MassKg = Params.MassKg;
	Setup.LinearDamping = Params.LinearDamping;
	Setup.AngularDamping = Params.AngularDamping;
	Setup.LocationQuantization = Params.LocationQuantization;
	Setup.VelocityQuantization = Params.VelocityQuantization;
	Setup.RotationQuantization = Params.RotationQuantization;
	Actor->FinishSpawning(Transform);
	if (!Params.LinearVelocity.IsZero())
	{
		Actor->GetBox()->SetPhysicsLinearVelocity(Params.LinearVelocity);
	}

	FBody& Body = Bodies.AddDefaulted_GetRef();
	Body.ServerActor = Actor;
	Body.bIsActor = true;
	Body.Params = Params;
	return FNetPhysBodyId{ Bodies.Num() - 1 };
}

Chaos::FConstPhysicsObjectHandle FNetPhysEntityHost::GetPhysicsObject(FNetPhysBodyId Body, int32 WorldIndex) const
{
	if (Bodies.IsValidIndex(Body.Index) && Bodies[Body.Index].bIsActor)
	{
		AActor* ServerActor = Bodies[Body.Index].ServerActor.Get();
		const AActor* Actor = ServerActor;
		const UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
		if (ServerActor != nullptr && WorldIndex != FNetPhysFixture::ServerWorldIndex)
		{
			const int32 ClientId = Fixture ? Fixture->GetClientId(WorldIndex - 1) : INDEX_NONE;
			const bool bReplicated = TestWorlds != nullptr && ClientId != INDEX_NONE && TestWorlds->IsServerObjectReplicated(ServerActor);
			Actor = bReplicated ? Cast<AActor>(TestWorlds->FindReplicatedObjectOnClient(ServerActor, static_cast<uint32>(ClientId))) : nullptr;
		}
		const UPrimitiveComponent* Root = Actor ? Cast<UPrimitiveComponent>(Actor->GetRootComponent()) : nullptr;
		return Root ? Root->GetPhysicsObjectByName(NAME_None) : nullptr;
	}
	if (!Bodies.IsValidIndex(Body.Index) || !IsBodyReady(Bodies[Body.Index], WorldIndex))
	{
		return nullptr;
	}
	return FindRigidBody(Bodies[Body.Index], WorldIndex)->GetPhysicsObject();
}

void FNetPhysEntityHost::SetBodyMode(FNetPhysBodyId Body, int32 WorldIndex, EPhysicsReplicationMode Mode)
{
	ReportUnsupported(TEXT("SetBodyMode"));
}

void FNetPhysEntityHost::TeleportBody(FNetPhysBodyId Body, const FVector& Location, const FQuat& Rotation, ENetPhysTeleport Teleport)
{
	verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, FNetPhysFixture::ServerWorldIndex);
	if (RigidBody == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(Fixture->GetServerWorld());
	if (!RigidBody->GetIsDynamic())
	{
		/** A kinematic entity is where its transform is and replicates by it, so it is moved the way game code moves one, whatever the kind of teleport. */
		verse::entity* Entity = FindEntity(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex);
		FTransform EntityTransform = UE::SceneGraphAPI::GetGlobalFTransform(Entity);
		EntityTransform.SetLocation(Location);
		EntityTransform.SetRotation(Rotation);
		UE::SceneGraphAPI::SetGlobalFTransform(Entity, EntityTransform);
		return;
	}
	const FTransform Transform(Rotation, Location, RigidBody->GetBodyInstance().GetUnrealWorldTransform().GetScale3D());
	switch (Teleport)
	{
	case ENetPhysTeleport::TeleportPhysics:
		RigidBody->UpdateTransform(Transform);
		break;
	case ENetPhysTeleport::ResetPhysics:
		RigidBody->SetTransform(Transform);
		break;
	default:
		RigidBody->SetGlobalTranslation(Location);
		RigidBody->SetGlobalRotation(Rotation);
		break;
	}
}

void FNetPhysEntityHost::SetBodyLinearVelocity(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Velocity)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex))
	{
		Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
		RigidBody->SetLinearVelocity(Velocity);
	}
}

void FNetPhysEntityHost::AddBodyImpulse(FNetPhysBodyId Body, int32 WorldIndex, const FVector& VelocityChange)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex))
	{
		Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
		RigidBody->GetBodyInstance().AddImpulse(VelocityChange, /*bVelChange*/ true);
	}
}

void FNetPhysEntityHost::SetBodySimulatePhysics(FNetPhysBodyId Body, int32 WorldIndex, bool bSimulate)
{
	if (!Bodies.IsValidIndex(Body.Index))
	{
		return;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	if (WorldIndex == FNetPhysFixture::ServerWorldIndex)
	{
		/** On the server through the part, which replicates the flag. */
		if (verse::net_phys_box_mesh_component* Mesh = FindMesh(Bodies[Body.Index], WorldIndex))
		{
			Mesh->Body->HasDynamicsImpl->SetDynamicImpl(bSimulate);
		}
	}
	else if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex))
	{
		RigidBody->SetIsDynamic(bSimulate);
	}
}

void FNetPhysEntityHost::SetBodyCollisionEnabled(FNetPhysBodyId Body, int32 WorldIndex, bool bEnabled)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex))
	{
		Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
		RigidBody->SetIsCollidable(bEnabled);
	}
}

void FNetPhysEntityHost::PutBodyToSleep(FNetPhysBodyId Body, int32 WorldIndex)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex))
	{
		Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
		RigidBody->GetBodyInstance().PutInstanceToSleep();
	}
}

void FNetPhysEntityHost::SetBodyReplicatesMovement(FNetPhysBodyId Body, bool bReplicates)
{
	ReportUnsupported(TEXT("SetBodyReplicatesMovement"));
}

void FNetPhysEntityHost::DestroyBody(FNetPhysBodyId Body)
{
	verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? Bodies[Body.Index].ServerEntity.Get() : nullptr;
	if (Entity != nullptr)
	{
		Private::FEntityScope ServerScope(Fixture->GetServerWorld());
		Entity->RemoveFromParent();
		FEntityTestHelpers::RemoveTedsEntityData(Entity);
		Bodies[Body.Index].ServerEntity.Reset();
	}
}

bool FNetPhysEntityHost::DoesBodyExist(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	return IsValid(Entity) && Entity->IsInScene();
}

bool FNetPhysEntityHost::IsReplicationComponentBridged(FNetPhysBodyId Body, int32 ClientIndex) const
{
	if (!Bodies.IsValidIndex(Body.Index) || Fixture == nullptr)
	{
		return false;
	}
	const verse::entity* ServerEntity = FindEntity(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex);
	const verse::entity* ClientEntity = FindEntity(Bodies[Body.Index], FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	verse::physics_replication_component* ServerComponent = ServerEntity ? ServerEntity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	verse::physics_replication_component* ClientComponent = ClientEntity ? ClientEntity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	const UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	const int32 ClientId = Fixture->GetClientId(ClientIndex);
	return ServerComponent != nullptr && ClientComponent != nullptr && TestWorlds != nullptr && ClientId != INDEX_NONE
		&& TestWorlds->FindReplicatedObjectOnClient(ServerComponent, static_cast<uint32>(ClientId)) == ClientComponent;
}

void FNetPhysEntityHost::SetMakeDynamicAtSpawn(bool bAtSpawn)
{
	bMakeDynamicAtSpawn = bAtSpawn;
}

void FNetPhysEntityHost::SetServerBodyGravity(FNetPhysBodyId Body, bool bEnabled)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		Private::FEntityScope ServerScope(Fixture->GetServerWorld());
		RigidBody->GetBodyInstance().SetEnableGravity(bEnabled);
	}
}

void FNetPhysEntityHost::SetServerBodyCCD(FNetPhysBodyId Body, bool bEnabled)
{
	if (verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		Private::FEntityScope ServerScope(Fixture->GetServerWorld());
		RigidBody->GetBodyInstance().SetUseCCD(bEnabled);
	}
}

void FNetPhysEntityHost::SetServerSleepType(FNetPhysBodyId Body, bool bNeverSleep)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(Fixture->GetServerWorld());
	Mesh->Body->HasUEPhysicsPropertiesImpl->SetSleepTypeImpl(bNeverSleep ? Eue_phys_sleep_type::NeverSleep : Eue_phys_sleep_type::MaterialSleep);
}

verse::entity* FNetPhysEntityHost::SpawnBoxEntityUnder(verse::entity* Parent, const FTransform& Transform)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr || Parent == nullptr)
	{
		return nullptr;
	}
	Private::FEntityScope ServerScope(ServerWorld);
	verse::entity* Entity = FEntityAutomationAccess::CreateEntity(Parent);
	if (Entity == nullptr)
	{
		return nullptr;
	}
	UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
	if (verse::transform_component* TransformComponent = Entity->CreateComponentNative<verse::transform_component>())
	{
		TransformComponent->SetGlobalFTransform(Transform);
	}
	Entity->CreateComponentNative<verse::net_phys_box_mesh_component>();
	return Entity;
}

FNetPhysBodyId FNetPhysEntityHost::SpawnShapedBody(const FNetPhysBodyParams& Params, const FSpawnShape& Shape)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysBodyId();
	}
	Private::FEntityScope ServerScope(ServerWorld);
	verse::simulation_entity* Simulation = ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
	verse::entity* Entity = FEntityAutomationAccess::ConstructEntity(Simulation);
	if (Entity == nullptr)
	{
		return FNetPhysBodyId();
	}
	UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
	const FVector Scale = Params.HalfExtent / GetBodyHalfHeight();
	if (verse::transform_component* TransformComponent = Entity->CreateComponentNative<verse::transform_component>())
	{
		TransformComponent->SetGlobalFTransform(FTransform(Params.Rotation, Params.Location, Scale));
	}
	verse::net_phys_box_mesh_component* Mesh = Entity->CreateComponentNative<verse::net_phys_box_mesh_component>();
	if (Mesh == nullptr)
	{
		return FNetPhysBodyId();
	}
	if (Shape.bCollisionOff)
	{
		Mesh->SetCollidable(Eaccessor{}, false);
		Mesh->SetQueryable(Eaccessor{}, false);
	}
	if (Shape.bRigidBodyComponentDynamic)
	{
		if (verse::rigid_body_component* RigidBodyComponent = Entity->CreateComponentNative<verse::rigid_body_component>())
		{
			RigidBodyComponent->SetDynamic(Eaccessor{}, true);
		}
	}
	FEntityAutomationAccess::AddEntity(Simulation, Entity);

	FBody& Body = Bodies.AddDefaulted_GetRef();
	Body.ServerEntity = Entity;
	Body.Params = Params;
	if (Shape.bHasDynamicsDynamic)
	{
		Mesh->Body->HasDynamicsImpl->SetDynamicImpl(true);
		Body.bMadeDynamic = true;
	}
	else if (Shape.bRigidBodyComponentDynamic)
	{
		/** has_dynamics is never told, so the host leaves the body's dynamic flag alone. */
		Body.Params.bSimulatePhysics = false;
	}
	else if (Shape.bCollisionOff && Params.bSimulatePhysics)
	{
		Mesh->Body->HasDynamicsImpl->SetDynamicImpl(true);
		Body.bMadeDynamic = true;
	}
	return FNetPhysBodyId{ Bodies.Num() - 1 };
}

FNetPhysBodyId FNetPhysEntityHost::SpawnChildBody(const FNetPhysBodyParams& Params, FNetPhysBodyId Parent)
{
	verse::entity* ParentEntity = Bodies.IsValidIndex(Parent.Index) ? Bodies[Parent.Index].ServerEntity.Get() : nullptr;
	const FVector Scale = Params.HalfExtent / GetBodyHalfHeight();
	verse::entity* Entity = SpawnBoxEntityUnder(ParentEntity, FTransform(Params.Rotation, Params.Location, Scale));
	if (Entity == nullptr)
	{
		return FNetPhysBodyId();
	}
	FBody& Body = Bodies.AddDefaulted_GetRef();
	Body.ServerEntity = Entity;
	Body.Params = Params;
	return FNetPhysBodyId{ Bodies.Num() - 1 };
}

void FNetPhysEntityHost::TeleportBodyBy(FNetPhysBodyId Body, int32 WorldIndex, ETeleportEntry Entry, const FVector& Location, const FQuat& Rotation)
{
	verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	if (RigidBody == nullptr)
	{
		return;
	}
	verse::entity* Entity = FindEntity(Bodies[Body.Index], WorldIndex);
	verse::net_phys_box_mesh_component* Mesh = FindMesh(Bodies[Body.Index], WorldIndex);
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	switch (Entry)
	{
	case ETeleportEntry::GlobalTransform:
	{
		FTransform Transform = UE::SceneGraphAPI::GetGlobalFTransform(Entity);
		Transform.SetLocation(Location);
		Transform.SetRotation(Rotation);
		UE::SceneGraphAPI::SetGlobalFTransform(Entity, Transform);
		break;
	}
	case ETeleportEntry::RigidBodySetters:
		RigidBody->SetGlobalTranslation(Location);
		/** Each setter is a teleport of its own, so the rotation is written only when it changes. */
		if (!RigidBody->GetGlobalRotation().Equals(Rotation, UE_KINDA_SMALL_NUMBER))
		{
			RigidBody->SetGlobalRotation(Rotation);
		}
		break;
	case ETeleportEntry::PhysicsTransform:
	{
		FVRotation VerseRotation;
		VerseRotation.Quaternion = Rotation;
		Mesh->Body->HasUEPhysicsPropertiesImpl->SetPhysicsTransformImpl(VerseSpatialMath::FromFVector(Location), VerseRotation);
		break;
	}
	default:
		RigidBody->SetGlobalMassTranslation(Location);
		break;
	}
}

FTransform FNetPhysEntityHost::GetBodyGlobalTransform(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Entity == nullptr)
	{
		return FTransform::Identity;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	return UE::SceneGraphAPI::GetGlobalFTransform(Entity);
}

void FNetPhysEntityHost::SetBodyScale(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Scale)
{
	verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Entity == nullptr)
	{
		return;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	FTransform LocalTransform = UE::SceneGraphAPI::GetLocalFTransform(Entity);
	LocalTransform.SetScale3D(Scale);
	UE::SceneGraphAPI::SetLocalFTransform(Entity, LocalTransform);
}

FVector FNetPhysEntityHost::GetBodyInstanceScale(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	return RigidBody ? RigidBody->GetBodyInstance().Scale3D : FVector::ZeroVector;
}

void FNetPhysEntityHost::WriteBodyDynamics(FNetPhysBodyId Body, int32 WorldIndex, EDynamicsWrite Write, const FVector& Value)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	/** The interface takes metres where the engine has centimetres. */
	const FVVector3 VerseValue = VerseSpatialMath::FromFVector(Value * 0.01);
	switch (Write)
	{
	case EDynamicsWrite::LinearImpulse:
		Mesh->Body->HasDynamicsImpl->ApplyLinearImpulseImpl(VerseValue);
		break;
	case EDynamicsWrite::Force:
		Mesh->Body->HasDynamicsImpl->ApplyForceImpl(VerseValue);
		break;
	case EDynamicsWrite::LinearVelocity:
		Mesh->Body->HasDynamicsImpl->SetLinearVelocityImpl(VerseValue);
		break;
	default:
		Mesh->Body->HasDynamicsImpl->SetMaxLinearVelocityImpl(Value.X * 0.01);
		break;
	}
}

void FNetPhysEntityHost::WriteBodyProperties(FNetPhysBodyId Body, int32 WorldIndex, EPropertiesWrite Write, const FVector& Value)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	switch (Write)
	{
	case EPropertiesWrite::GravityOn:
		Mesh->Body->HasUEPhysicsPropertiesImpl->SetGravityEnabledImpl(true);
		break;
	case EPropertiesWrite::GravityOff:
		Mesh->Body->HasUEPhysicsPropertiesImpl->SetGravityEnabledImpl(false);
		break;
	case EPropertiesWrite::LinearVelocity:
		Mesh->Body->HasUEPhysicsPropertiesImpl->SetLinearVelocityImpl(VerseSpatialMath::FromFVector(Value));
		break;
	default:
		Mesh->Body->HasUEPhysicsPropertiesImpl->SetAngularVelocityImpl(VerseSpatialMath::FromFVector(Value));
		break;
	}
}

void FNetPhysEntityHost::SetBodyDynamicThroughRigidBody(FNetPhysBodyId Body, int32 WorldIndex, bool bDynamic)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	Mesh->GetRigidBody()->SetIsDynamic(Eaccessor{}, bDynamic);
}

void FNetPhysEntityHost::SetServerMeshCollision(FNetPhysBodyId Body, bool bCollidable, bool bQueryable)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(Fixture->GetServerWorld());
	Mesh->SetCollidable(Eaccessor{}, bCollidable);
	Mesh->SetQueryable(Eaccessor{}, bQueryable);
}

void FNetPhysEntityHost::SetServerPartCollidable(FNetPhysBodyId Body, bool bCollidable)
{
	verse::net_phys_box_mesh_component* Mesh = Bodies.IsValidIndex(Body.Index) ? FindMesh(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex) : nullptr;
	if (Mesh == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(Fixture->GetServerWorld());
	Mesh->Body->HasCollisionImpl->SetCollidableImpl(bCollidable);
}

void FNetPhysEntityHost::RemoveBodyFromScene(FNetPhysBodyId Body)
{
	verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? Bodies[Body.Index].ServerEntity.Get() : nullptr;
	if (Entity == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(Fixture->GetServerWorld());
	Entity->RemoveFromParent();
}

void FNetPhysEntityHost::AddBodyToScene(FNetPhysBodyId Body)
{
	verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? Bodies[Body.Index].ServerEntity.Get() : nullptr;
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (Entity == nullptr || ServerWorld == nullptr)
	{
		return;
	}
	Private::FEntityScope ServerScope(ServerWorld);
	FEntityAutomationAccess::AddEntity(ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel), Entity);
}

bool FNetPhysEntityHost::AddSettingsComponent(const FBody& Body, verse::entity* Entity)
{
	if (Entity->GetComponentByType<verse::network_physics_settings_component>() != nullptr)
	{
		/** A client that joined later got the component with the entity. */
		return true;
	}
	UNetworkPhysicsSettingsDataAsset* Asset = NewObject<UNetworkPhysicsSettingsDataAsset>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UNetworkPhysicsSettingsDataAsset::StaticClass(), TEXT("NetPhysEntitySettings")));
	const FNetPhysBodySettings& BodySettings = Body.Params.Settings;
	const UStruct* SettingsStruct = nullptr;
	const UStruct* ResimulationStruct = nullptr;
	const UStruct* ErrorCorrectionStruct = nullptr;
	void* Settings = Private::FindStructMember(UNetworkPhysicsSettingsDataAsset::StaticClass(), Asset, TEXT("Settings"), SettingsStruct);
	void* Resimulation = Private::FindStructMember(SettingsStruct, Settings, TEXT("ResimulationSettings"), ResimulationStruct);
	void* ErrorCorrection = Private::FindStructMember(ResimulationStruct, Resimulation, TEXT("ResimulationErrorCorrectionSettings"), ErrorCorrectionStruct);
	bool bAllSet = Private::SetBoolMember(ResimulationStruct, Resimulation, TEXT("bOverrideResimulationErrorPositionThreshold"), BodySettings.bOverrideResimulationErrorPositionThreshold);
	bAllSet &= Private::SetFloatMember(ResimulationStruct, Resimulation, TEXT("ResimulationErrorPositionThreshold"), BodySettings.ResimulationErrorPositionThreshold);
	bAllSet &= Private::SetBoolMember(ErrorCorrectionStruct, ErrorCorrection, TEXT("bOverrideResimErrorInterpolationSettings"), BodySettings.bOverrideResimErrorInterpolationSettings);
	bAllSet &= Private::SetFloatMember(ErrorCorrectionStruct, ErrorCorrection, TEXT("ResimErrorCorrectionDuration"), BodySettings.ResimErrorCorrectionDuration);

	/** The component reaches the asset through the Verse asset wrapper it holds. */
	verse::network_physics_settings_data* Wrapper = NewObject<verse::network_physics_settings_data>(Entity);
	Wrapper->AssetForEditor = Asset;
	Wrapper->SetAssetPath(Asset->GetPathName());
	verse::network_physics_settings_component* Component = FEntityAutomationAccess::ConstructComponent<verse::network_physics_settings_component>(Entity);
	if (Component == nullptr)
	{
		return false;
	}
	Component->NetworkedPhysicsSettingsData.Set(TNonNullPtr<verse::network_physics_settings_data>(Wrapper), Component);
	Entity->AddComponents({ Component });
	return bAllSet;
}

bool FNetPhysEntityHost::TraceBody(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, FVector& OutHitLocation) const
{
	return TraceBodyWith(Body, WorldIndex, Start, End, /*bFlushEntityMoves*/ true, OutHitLocation);
}

bool FNetPhysEntityHost::TraceBodyRaw(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, FVector& OutHitLocation) const
{
	return TraceBodyWith(Body, WorldIndex, Start, End, /*bFlushEntityMoves*/ false, OutHitLocation);
}

bool FNetPhysEntityHost::TraceBodyWith(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Start, const FVector& End, bool bFlushEntityMoves, FVector& OutHitLocation) const
{
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (RigidBody == nullptr || World == nullptr)
	{
		return false;
	}
	Private::FEntityScope WorldScope(World);
	if (bFlushEntityMoves)
	{
		/** Every physics query of the framework starts with this. */
		UWorldExecutionSubsystem::FlushPhysicsTransforms(World);
	}
	FHitResult Hit;
	if (!World->LineTraceSingleByObjectType(Hit, Start, End, FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllObjects)) || Hit.PhysicsObject != RigidBody->GetPhysicsObject())
	{
		return false;
	}
	OutHitLocation = Hit.ImpactPoint;
	return true;
}

bool FNetPhysEntityHost::IsBodyDynamic(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	return RigidBody != nullptr && RigidBody->GetIsDynamic();
}

bool FNetPhysEntityHost::HasReplicationComponent(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	return Entity != nullptr && Entity->GetComponentByType<verse::physics_replication_component>() != nullptr;
}

int32 FNetPhysEntityHost::GetMovementTeleportSeq(FNetPhysBodyId Body, int32 WorldIndex) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	verse::physics_replication_component* Replication = Entity ? Entity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	return Replication ? static_cast<int32>(Replication->GetReplicatedMovement().TeleportSeq) : INDEX_NONE;
}

bool FNetPhysEntityHost::GetGatheredMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex) : nullptr;
	verse::physics_replication_component* Replication = Entity ? Entity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	if (Replication == nullptr)
	{
		return false;
	}
	const FRepMovement& Movement = Replication->GetReplicatedMovement();
	OutMovement.ServerFrame = Movement.ServerFrame;
	OutMovement.Location = Movement.Location;
	OutMovement.Rotation = Movement.Rotation.Quaternion();
	OutMovement.LinearVelocity = Movement.LinearVelocity;
	return true;
}

void FNetPhysEntityHost::SetBodyIsFocal(FNetPhysBodyId Body, int32 ClientIndex, bool bFocal)
{
	UWorld* World = Fixture ? Fixture->GetClientWorld(ClientIndex) : nullptr;
	FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
	IPhysicsReplicationLOD* ReplicationLOD = Scene ? Scene->GetPhysicsReplicationLOD() : nullptr;
	const Chaos::FConstPhysicsObjectHandle PhysicsObject = GetPhysicsObject(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	if (ReplicationLOD == nullptr || PhysicsObject == nullptr)
	{
		return;
	}
	if (bFocal)
	{
		ReplicationLOD->RegisterFocalPoint_External(PhysicsObject);
	}
	else
	{
		ReplicationLOD->UnregisterFocalPoint_External(PhysicsObject);
	}
}

bool FNetPhysEntityHost::GetStatus(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysBodyStatus& OutStatus) const
{
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	UNetPhysEntityStatusProbe* Probe = Cast<UNetPhysEntityStatusProbe>(StatusProbe.Get());
	if (Entity == nullptr || World == nullptr || Probe == nullptr)
	{
		return false;
	}
	/** The physics replication component hands every entity body to physics replication in Resimulation mode. */
	OutStatus = FNetPhysBodyStatus();
	OutStatus.RequestedMode = EPhysicsReplicationMode::Resimulation;
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Bodies[Body.Index], WorldIndex);
	const FPhysScene* Scene = World->GetPhysicsScene();
	const IPhysicsReplication* PhysicsReplication = Scene ? Scene->GetPhysicsReplication() : nullptr;
	/** The engine reads the status by primitive component only and an entity body has none, so the probe stands for the body's physics object. */
	Probe->PhysicsObject = RigidBody ? RigidBody->GetPhysicsObject() : nullptr;
	FPhysicsReplicationTargetStatus TargetStatus;
	if (PhysicsReplication != nullptr && Probe->PhysicsObject != nullptr && PhysicsReplication->GetTargetStatus(Probe, TargetStatus))
	{
		OutStatus.bHasReplicationTarget = true;
		OutStatus.EffectiveMode = TargetStatus.EffectiveMode;
		OutStatus.FallbackReason = TargetStatus.FallbackReason;
		OutStatus.LastResult = TargetStatus.Result;
	}
	Probe->PhysicsObject = nullptr;
	return true;
}

bool FNetPhysEntityHost::GetReceivedMovement(FNetPhysBodyId Body, int32 ClientIndex, FNetPhysReceivedMovement& OutMovement) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], FNetPhysFixture::GetClientWorldIndex(ClientIndex)) : nullptr;
	verse::physics_replication_component* Replication = Entity ? Entity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	if (Replication == nullptr)
	{
		return false;
	}
	const FRepMovement& Movement = Replication->GetReplicatedMovement();
	OutMovement.ServerFrame = Movement.ServerFrame;
	OutMovement.Location = Movement.Location;
	OutMovement.Rotation = Movement.Rotation.Quaternion();
	OutMovement.LinearVelocity = Movement.LinearVelocity;
	OutMovement.TeleportSeq = Movement.TeleportSeq;
	OutMovement.bRepPhysics = Movement.bRepPhysics;
	OutMovement.bSleeping = Movement.bSimulatedPhysicSleep;
	return true;
}

bool FNetPhysEntityHost::GetServerMovement(FNetPhysBodyId Body, FNetPhysReceivedMovement& OutMovement) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], FNetPhysFixture::ServerWorldIndex) : nullptr;
	verse::physics_replication_component* Replication = Entity ? Entity->GetComponentByType<verse::physics_replication_component>() : nullptr;
	if (Replication == nullptr)
	{
		return false;
	}
	const FRepMovement& Movement = Replication->GetReplicatedMovement();
	OutMovement.ServerFrame = Movement.ServerFrame;
	OutMovement.Location = Movement.Location;
	OutMovement.Rotation = Movement.Rotation.Quaternion();
	OutMovement.LinearVelocity = Movement.LinearVelocity;
	OutMovement.TeleportSeq = Movement.TeleportSeq;
	OutMovement.bRepPhysics = Movement.bRepPhysics;
	OutMovement.bSleeping = Movement.bSimulatedPhysicSleep;
	return true;
}

bool FNetPhysEntityHost::GetRenderedPose(FNetPhysBodyId Body, int32 WorldIndex, FNetPhysRenderedPose& OutPose) const
{
	const verse::entity* Entity = Bodies.IsValidIndex(Body.Index) ? FindEntity(Bodies[Body.Index], WorldIndex) : nullptr;
	if (Entity == nullptr)
	{
		return false;
	}
	Private::FEntityScope WorldScope(Fixture->GetWorld(WorldIndex));
	/** The mesh is drawn with the entity's transform, which the body's game thread pose is copied into after every physics tick. */
	const FTransform Transform = UE::SceneGraphAPI::GetGlobalFTransform(Entity);
	OutPose = FNetPhysRenderedPose();
	OutPose.Position = Transform.GetLocation();
	OutPose.Rotation = Transform.GetRotation();
	const verse::FVerseRigidBody* RigidBody = FindRigidBody(Body, WorldIndex);
	const FPhysicsActorHandle Proxy = RigidBody ? RigidBody->GetBodyInstance().GetPhysicsActor() : nullptr;
	if (const FProxyInterpolationBase* Interpolation = Proxy ? Proxy->GetInterpolationData() : nullptr)
	{
		OutPose.ErrorOffsetAtTickStart = Interpolation->GetErrorX(0.0f);
		OutPose.ErrorOffsetAtTickEnd = Interpolation->GetErrorX(1.0f);
		OutPose.ErrorAngleAtTickEnd = FMath::RadiansToDegrees(Interpolation->GetErrorR(1.0f).GetAngle());
		OutPose.bIsErrorSmoothing = Interpolation->IsErrorSmoothing();
	}
	return true;
}

FNetPhysBodyId FNetPhysEntityHost::SpawnPawn(const FVector& Location, int32 OwnerClient)
{
	ReportUnsupported(TEXT("SpawnPawn"));
	return FNetPhysBodyId();
}

bool FNetPhysEntityHost::IsPawnControlledByOwner(FNetPhysBodyId Pawn) const
{
	return false;
}

void FNetPhysEntityHost::SetPawnMoveInput(FNetPhysBodyId Pawn, const FVector2D& MoveInput)
{
	ReportUnsupported(TEXT("SetPawnMoveInput"));
}

TArray<FNetPhysPawnCallbackRow> FNetPhysEntityHost::GetPawnCallbackRows(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	return TArray<FNetPhysPawnCallbackRow>();
}

int32 FNetPhysEntityHost::GetPawnNumFirstResimSteps(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	return 0;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
