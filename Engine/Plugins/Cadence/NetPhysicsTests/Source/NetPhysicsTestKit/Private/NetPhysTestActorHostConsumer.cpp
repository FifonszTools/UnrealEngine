// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GeometryCollection/GeometryCollectionComponent.h"
#include "GameFramework/PawnMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "NetPhysTestConsumerActors.h"
#include "NetPhysTestDestruction.h"
#include "NetPhysTestFixture.h"
#include "PhysicsEngine/ClusterUnionComponent.h"
#include "Tests/NetTestHelpers.h"
#include "UObject/UnrealType.h"

/** The Actor host's operations for two engine consumers: a cluster union with children added and removed at runtime, and a character on the character movement component. */
namespace UE::NetPhysics::Tests
{

namespace Private
{
	static ENetPhysRigidState ToRigidState(Chaos::EObjectStateType ObjectState)
	{
		switch (ObjectState)
		{
		case Chaos::EObjectStateType::Dynamic: return ENetPhysRigidState::Dynamic;
		case Chaos::EObjectStateType::Sleeping: return ENetPhysRigidState::Sleeping;
		case Chaos::EObjectStateType::Kinematic: return ENetPhysRigidState::Kinematic;
		case Chaos::EObjectStateType::Static: return ENetPhysRigidState::Static;
		default: return ENetPhysRigidState::None;
		}
	}

	static Chaos::EObjectStateType ToObjectState(ENetPhysRigidState RigidState)
	{
		switch (RigidState)
		{
		case ENetPhysRigidState::Sleeping: return Chaos::EObjectStateType::Sleeping;
		case ENetPhysRigidState::Kinematic: return Chaos::EObjectStateType::Kinematic;
		case ENetPhysRigidState::Static: return Chaos::EObjectStateType::Static;
		default: return Chaos::EObjectStateType::Dynamic;
		}
	}

	static EPhysicsStateAction ToPhysicsStateAction(ENetPhysCharacterAction Kind)
	{
		switch (Kind)
		{
		case ENetPhysCharacterAction::AddAcceleration: return EPhysicsStateAction::AddAcceleration;
		case ENetPhysCharacterAction::AddForceAtPosition: return EPhysicsStateAction::AddForceAtPosition;
		default: return EPhysicsStateAction::AddLinearVelocity;
		}
	}
}

FNetPhysBodyId FNetPhysActorHost::SpawnClusterUnion(const FNetPhysClusterUnionParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestClusterUnion* Actor = ServerWorld->SpawnActorDeferred<ANetPhysTestClusterUnion>(ANetPhysTestClusterUnion::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr)
	{
		return FNetPhysBodyId();
	}
	Actor->Setup.Mode = Params.Mode;
	Actor->Setup.bEnableDamageFromCollision = Params.bEnableDamageFromCollision;
	Actor->SetNetUpdateFrequency(Params.NetUpdateFrequency);
	Actor->FinishSpawning(Transform);
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Actor) };
}

UClusterUnionComponent* FNetPhysActorHost::FindClusterUnion(FNetPhysBodyId Union, int32 WorldIndex) const
{
	const ANetPhysTestClusterUnion* Actor = Cast<ANetPhysTestClusterUnion>(FindBody(Union, WorldIndex));
	return Actor ? Actor->GetUnion() : nullptr;
}

void FNetPhysActorHost::AddClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child)
{
	UClusterUnionComponent* Component = FindClusterUnion(Union, WorldIndex);
	UPrimitiveComponent* ChildRoot = FindRoot(Child, WorldIndex);
	if (Component != nullptr && ChildRoot != nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->AddComponentToCluster(ChildRoot, TArray<int32>());
	}
}

void FNetPhysActorHost::RemoveClusterUnionChild(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysBodyId Child)
{
	UClusterUnionComponent* Component = FindClusterUnion(Union, WorldIndex);
	UPrimitiveComponent* ChildRoot = FindRoot(Child, WorldIndex);
	if (Component != nullptr && ChildRoot != nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->RemoveComponentFromCluster(ChildRoot);
	}
}

void FNetPhysActorHost::SetClusterUnionRigidState(FNetPhysBodyId Union, int32 WorldIndex, ENetPhysRigidState RigidState)
{
	if (UClusterUnionComponent* Component = FindClusterUnion(Union, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->SetRigidState(Private::ToObjectState(RigidState));
	}
}

FNetPhysClusterUnionState FNetPhysActorHost::GetClusterUnionState(FNetPhysBodyId Union, int32 WorldIndex) const
{
	FNetPhysClusterUnionState State;
	const ANetPhysTestClusterUnion* Actor = Cast<ANetPhysTestClusterUnion>(FindBody(Union, WorldIndex));
	UClusterUnionComponent* Component = Actor ? Actor->GetUnion() : nullptr;
	if (Component == nullptr)
	{
		return State;
	}
	State.bExists = true;
	State.bHasPhysicsState = Component->HasValidPhysicsState();
	State.RigidState = Private::ToRigidState(Component->GetRigidState());
	/** The replicated rigid state is private to the component: read through its property. */
	if (const FStructProperty* ReplicatedProperty = FindFProperty<FStructProperty>(UClusterUnionComponent::StaticClass(), TEXT("ReplicatedRigidState")))
	{
		const FClusterUnionReplicatedData* Replicated = ReplicatedProperty->ContainerPtrToValuePtr<FClusterUnionReplicatedData>(Component);
		State.ReplicatedRigidState = Private::ToRigidState(static_cast<Chaos::EObjectStateType>(Replicated->ObjectState));
	}
	State.Transform = Component->GetComponentTransform();
	State.NumChildComponents = Component->NumChildClusterComponents();
	State.NumAddedEvents = Actor->NumAddedEvents;
	State.NumRemovedEvents = Actor->NumRemovedEvents;
	const TArray<UPrimitiveComponent*> ChildComponents = Component->GetPrimitiveComponents();
	for (int32 BodyIndex = 0; BodyIndex < ServerBodies.Num(); ++BodyIndex)
	{
		UPrimitiveComponent* BodyRoot = FindRoot(FNetPhysBodyId{ BodyIndex }, WorldIndex);
		if (BodyRoot != nullptr && ChildComponents.Contains(BodyRoot))
		{
			FNetPhysClusterUnionChild& Child = State.Bodies.AddDefaulted_GetRef();
			Child.Index = BodyIndex;
			Child.ChildToUnion = BodyRoot->GetComponentTransform().GetRelativeTransform(State.Transform);
		}
	}
	for (int32 CollectionIndex = 0; CollectionIndex < ServerCollections.Num(); ++CollectionIndex)
	{
		const ANetPhysTestCollection* CollectionActor = FindCollection(FNetPhysCollectionId{ CollectionIndex }, WorldIndex);
		UGeometryCollectionComponent* CollectionComponent = CollectionActor ? CollectionActor->GetCollection() : nullptr;
		if (CollectionComponent != nullptr && ChildComponents.Contains(CollectionComponent))
		{
			FNetPhysClusterUnionChild& Child = State.Collections.AddDefaulted_GetRef();
			Child.Index = CollectionIndex;
			Child.ChildToUnion = CollectionComponent->GetRootCurrentTransform().GetRelativeTransform(State.Transform);
		}
	}
	return State;
}

void FNetPhysActorHost::AddClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection)
{
	UClusterUnionComponent* Component = FindClusterUnion(Union, WorldIndex);
	const ANetPhysTestCollection* CollectionActor = FindCollection(Collection, WorldIndex);
	UGeometryCollectionComponent* CollectionComponent = CollectionActor ? CollectionActor->GetCollection() : nullptr;
	if (Component != nullptr && CollectionComponent != nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->AddComponentToCluster(CollectionComponent, TArray<int32>());
	}
}

void FNetPhysActorHost::RemoveClusterUnionCollection(FNetPhysBodyId Union, int32 WorldIndex, FNetPhysCollectionId Collection)
{
	UClusterUnionComponent* Component = FindClusterUnion(Union, WorldIndex);
	const ANetPhysTestCollection* CollectionActor = FindCollection(Collection, WorldIndex);
	UGeometryCollectionComponent* CollectionComponent = CollectionActor ? CollectionActor->GetCollection() : nullptr;
	if (Component != nullptr && CollectionComponent != nullptr)
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Component->RemoveComponentFromCluster(CollectionComponent);
	}
}

FNetPhysBodyId FNetPhysActorHost::SpawnCharacter(const FNetPhysCharacterParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = Fixture ? Fixture->GetClientId(Params.OwnerClient) : INDEX_NONE;
	if (ServerWorld == nullptr || TestWorlds == nullptr || ClientId == INDEX_NONE)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	APlayerController* ServerController = TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId));
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestCharacter* Character = ServerWorld->SpawnActorDeferred<ANetPhysTestCharacter>(ANetPhysTestCharacter::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (ServerController == nullptr || Character == nullptr)
	{
		return FNetPhysBodyId();
	}
	Character->WalkSpeed = Params.MaxWalkSpeed;
	Character->FinishSpawning(Transform);
	ServerController->Possess(Character);
	OwnerClients.Add(Params.OwnerClient);
	return FNetPhysBodyId{ ServerBodies.Add(Character) };
}

ANetPhysTestCharacter* FNetPhysActorHost::FindCharacter(FNetPhysBodyId Character, int32 WorldIndex) const
{
	return Cast<ANetPhysTestCharacter>(FindBody(Character, WorldIndex));
}

void FNetPhysActorHost::SetCharacterMoveInput(FNetPhysBodyId Character, const FVector2D& MoveInput)
{
	const int32 OwnerClient = OwnerClients.IsValidIndex(Character.Index) ? OwnerClients[Character.Index] : INDEX_NONE;
	if (ANetPhysTestCharacter* Actor = OwnerClient != INDEX_NONE ? FindCharacter(Character, FNetPhysFixture::GetClientWorldIndex(OwnerClient)) : nullptr)
	{
		Actor->MoveInput = MoveInput;
	}
}

FNetPhysCharacterState FNetPhysActorHost::GetCharacterState(FNetPhysBodyId Character, int32 WorldIndex) const
{
	FNetPhysCharacterState State;
	const ANetPhysTestCharacter* Actor = FindCharacter(Character, WorldIndex);
	const UCharacterMovementComponent* Movement = Actor ? Actor->GetCharacterMovement() : nullptr;
	if (Movement == nullptr)
	{
		return State;
	}
	State.bExists = true;
	State.bLocallyControlled = Actor->IsLocallyControlled();
	State.LocalRole = Actor->GetLocalRole();
	State.Location = Actor->GetActorLocation();
	State.Velocity = Movement->Velocity;
	State.bWalking = Movement->MovementMode == MOVE_Walking;
	State.bFalling = Movement->MovementMode == MOVE_Falling;
	const UObject* Base = Actor->GetMovementBaseObject();
	State.bHasBase = Base != nullptr;
	for (int32 BodyIndex = 0; Base != nullptr && BodyIndex < ServerBodies.Num(); ++BodyIndex)
	{
		if (FindRoot(FNetPhysBodyId{ BodyIndex }, WorldIndex) == Base)
		{
			State.BaseBodyIndex = BodyIndex;
			break;
		}
	}
	return State;
}

int32 FNetPhysActorHost::ApplyCharacterAction(FNetPhysBodyId Character, FNetPhysBodyId Body, const FNetPhysCharacterAction& Action)
{
	const int32 OwnerClient = OwnerClients.IsValidIndex(Character.Index) ? OwnerClients[Character.Index] : INDEX_NONE;
	if (OwnerClient == INDEX_NONE)
	{
		return INDEX_NONE;
	}
	const int32 OwnerWorldIndex = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	ANetPhysTestCharacter* Actor = FindCharacter(Character, OwnerWorldIndex);
	const UPrimitiveComponent* Target = FindRoot(Body, OwnerWorldIndex);
	APlayerController* Controller = Actor ? Cast<APlayerController>(Actor->GetController()) : nullptr;
	UCharacterMovementComponent* Movement = Actor ? Actor->GetCharacterMovement() : nullptr;
	if (Target == nullptr || Controller == nullptr || Movement == nullptr)
	{
		return INDEX_NONE;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(OwnerWorldIndex));
	/** The movement component stamps the action with this timestamp when it is called next, with no step in between. */
	const FAsyncPhysicsTimestamp Stamp = Controller->GetPhysicsTimestamp();
	Movement->ApplyAsyncPhysicsStateAction(Target, NAME_None, Private::ToPhysicsStateAction(Action.Kind), Action.Vector, Action.Position);
	return Stamp.ServerFrame;
}

FNetPhysBodyId FNetPhysActorHost::SpawnBodyOfClass(const FNetPhysActorBodyParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	const int32 ClientId = (Fixture != nullptr && Params.OwnerClient != INDEX_NONE) ? Fixture->GetClientId(Params.OwnerClient) : INDEX_NONE;
	const bool bIsActorClass = Params.ActorClass != nullptr && Params.ActorClass->IsChildOf(AActor::StaticClass());
	if (ServerWorld == nullptr || TestWorlds == nullptr || !bIsActorClass || (Params.OwnerClient != INDEX_NONE && ClientId == INDEX_NONE))
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	APlayerController* ServerController = ClientId != INDEX_NONE ? TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId)) : nullptr;
	const FTransform Transform(Params.Rotation, Params.Location);
	AActor* Actor = ServerWorld->SpawnActorDeferred<AActor>(Params.ActorClass, Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr || (ClientId != INDEX_NONE && ServerController == nullptr))
	{
		return FNetPhysBodyId();
	}
	if (Params.Prepare)
	{
		Params.Prepare(*Actor);
	}
	Actor->FinishSpawning(Transform);
	APawn* Pawn = Cast<APawn>(Actor);
	if (ServerController != nullptr && Pawn != nullptr)
	{
		ServerController->Possess(Pawn);
	}
	OwnerClients.Add(Pawn != nullptr ? Params.OwnerClient : INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Actor) };
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
