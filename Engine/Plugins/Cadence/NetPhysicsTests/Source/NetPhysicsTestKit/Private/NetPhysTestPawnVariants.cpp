// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnVariants.h"

#include "Components/BoxComponent.h"
#include "Engine/CollisionProfile.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/BodyInstance.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnVariants)

namespace UE::NetPhysics::Tests::Private
{
	/** The network physics component of the drive, as the path a pawn class names it by to its initializer. */
	static const TCHAR* const DriveNetworkPhysicsComponentPath = TEXT("Drive.NetworkPhysicsComponent");
}

ANetPhysTestPayloadPawn::ANetPhysTestPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestInputOnlyPawn::ANetPhysTestInputOnlyPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::LegacyInputOnly, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestEarlyPawn::ANetPhysTestEarlyPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Legacy, ENetPhysDriveRegistration::AtRegister, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestEarlyPayloadPawn::ANetPhysTestEarlyPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtRegister, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestUnregisteredPawn::ANetPhysTestUnregisteredPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Legacy, ENetPhysDriveRegistration::None, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestRuntimePawn::ANetPhysTestRuntimePawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.DoNotCreateNestedDefaultSubobject(UE::NetPhysics::Tests::Private::DriveNetworkPhysicsComponentPath))
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Legacy, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ true);
}

ANetPhysTestRuntimePayloadPawn::ANetPhysTestRuntimePayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ true);
}

ANetPhysTestUnflaggedPawn::ANetPhysTestUnflaggedPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	/** The flag has no public way back, so it is cleared through its property. */
	const FBoolProperty* NetAddressable = FindFProperty<FBoolProperty>(UActorComponent::StaticClass(), TEXT("bNetAddressable"));
	UNetworkPhysicsComponent* NetworkPhysicsComponent = GetDrive()->GetNetworkPhysicsComponent();
	if (NetAddressable != nullptr && NetworkPhysicsComponent != nullptr)
	{
		NetAddressable->SetPropertyValue_InContainer(NetworkPhysicsComponent, false);
	}
}

ANetPhysTestUnflaggedPayloadPawn::ANetPhysTestUnflaggedPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestBarePawn::ANetPhysTestBarePawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.DoNotCreateNestedDefaultSubobject(UE::NetPhysics::Tests::Private::DriveNetworkPhysicsComponentPath))
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Legacy, ENetPhysDriveRegistration::None, /*bInAddComponentAtInitialize*/ false);
}

ANetPhysTestDrivenActor::ANetPhysTestDrivenActor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	RootComponent = Box;
	Box->InitBoxExtent(FVector(ANetPhysTestPawn::HalfExtent));
	Box->BodyInstance.SetMassOverride(ANetPhysTestPawn::MassKg, true);
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetSimulatePhysics(true);
	Box->BodyInstance.SleepFamily = ESleepFamily::Custom;
	Box->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;

	Drive = CreateDefaultSubobject<UNetPhysTestDriveComponent>(TEXT("Drive"));
}

void ANetPhysTestDrivenActor::BeginPlay()
{
	/** Before the components begin play: the network physics component hands the mode to its physics thread half then and not again. */
	SetPhysicsReplicationMode(EPhysicsReplicationMode::Resimulation);
	Super::BeginPlay();
}

ANetPhysTestDrivenPayloadActor::ANetPhysTestDrivenPayloadActor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}
