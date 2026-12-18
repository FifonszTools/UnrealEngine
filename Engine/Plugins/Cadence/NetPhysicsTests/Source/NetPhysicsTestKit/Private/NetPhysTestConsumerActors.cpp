// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestConsumerActors.h"

#include "Components/CapsuleComponent.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Math/Vector.h"
#include "Net/UnrealNetwork.h"
#include "PhysicsEngine/ClusterUnionComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestConsumerActors)

ANetPhysTestClusterUnion::ANetPhysTestClusterUnion()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	/** The union's place reaches a client as the replicated movement of its actor, as the engine's own cluster union actor has it. */
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Union = CreateDefaultSubobject<UClusterUnionComponent>(TEXT("Union"));
	RootComponent = Union;
}

void ANetPhysTestClusterUnion::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestClusterUnion, Setup);
}

void ANetPhysTestClusterUnion::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	Union->SetEnableDamageFromCollision(Setup.bEnableDamageFromCollision);
	Union->OnComponentAddedNativeEvent.AddUObject(this, &ANetPhysTestClusterUnion::HandleChildAdded);
	Union->OnComponentRemovedNativeEvent.AddUObject(this, &ANetPhysTestClusterUnion::HandleChildRemoved);
}

void ANetPhysTestClusterUnion::HandleChildAdded(UPrimitiveComponent* Component, const TArray<FClusterUnionBoneData>& BoneIds, const TArray<FClusterUnionBoneData>& RemovedBoneIds, bool bIsNew)
{
	/** The union tells of a child again whenever the physics thread reports it; only the first time is the child joining. */
	NumAddedEvents += bIsNew ? 1 : 0;
}

void ANetPhysTestClusterUnion::HandleChildRemoved(UPrimitiveComponent* Component, const TArray<FClusterUnionBoneData>& RemovedBoneIds)
{
	++NumRemovedEvents;
}

ANetPhysTestCharacter::ANetPhysTestCharacter()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);
	GetCapsuleComponent()->InitCapsuleSize(34.0f, 88.0f);
}

void ANetPhysTestCharacter::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestCharacter, WalkSpeed);
}

void ANetPhysTestCharacter::BeginPlay()
{
	Super::BeginPlay();
	if (UCharacterMovementComponent* Movement = GetCharacterMovement())
	{
		Movement->MaxWalkSpeed = WalkSpeed;
	}
}

void ANetPhysTestCharacter::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (IsLocallyControlled() && !MoveInput.IsZero())
	{
		AddMovementInput(FVector(MoveInput.X, MoveInput.Y, 0.0), 1.0f);
	}
}
