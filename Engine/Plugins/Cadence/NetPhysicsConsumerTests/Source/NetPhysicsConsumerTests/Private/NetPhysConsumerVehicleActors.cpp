// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysConsumerVehicleActors.h"

#include "ChaosModularVehicle/ModularVehicleBaseComponent.h"
#include "ChaosModularVehicle/VehicleSimThrusterComponent.h"
#include "Components/BoxComponent.h"
#include "Engine/CollisionProfile.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "SimModule/ModuleInput.h"
#include "SimModule/SimulationModuleBase.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysConsumerVehicleActors)

ANetPhysConsumerModularVehicle::ANetPhysConsumerModularVehicle()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Chassis"));
	Box->InitBoxExtent(FVector(HalfExtentX, HalfExtentY, HalfExtentZ));
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetSimulatePhysics(true);
	Box->SetEnableGravity(true);
	Box->BodyInstance.SetMassOverride(MassKg);
	/** The chassis never sleeps, as the bodies of the other cases. */
	Box->BodyInstance.SleepFamily = ESleepFamily::Custom;
	Box->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;
	SetRootComponent(Box);

	Vehicle = CreateDefaultSubobject<UModularVehicleBaseComponent>(TEXT("VehicleSim"));
	Vehicle->SetClusterComponent(nullptr);
	Vehicle->InputConfig.Add(FModuleInputSetup(Chaos::ThrottleControlName, EModuleInputValueType::MAxis1D));
	Vehicle->InputConfig.Add(FModuleInputSetup(Chaos::BoostControlName, EModuleInputValueType::MAxis1D));

	Thruster = CreateDefaultSubobject<UVehicleSimThrusterComponent>(TEXT("Thruster"));
	Thruster->SetupAttachment(Box);
	Thruster->MaxThrustForce = MassKg * ThrustAcceleration;
	Thruster->ForceAxis = FVector::ForwardVector;
	Thruster->ForceOffset = FVector::ZeroVector;
}

void ANetPhysConsumerModularVehicle::PostInitializeComponents()
{
	Super::PostInitializeComponents();
	/** The vehicle component leaves the mode to the actor; a predicted vehicle is set to Resimulation on its actor, on every machine. */
	SetPhysicsReplicationMode(EPhysicsReplicationMode::Resimulation);
}

void ANetPhysConsumerModularVehicle::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (IsLocallyControlled())
	{
		/** The vehicle's input producer hands over what was set since the last physics step and clears it: a held throttle is set again every frame. */
		Vehicle->SetInput(Chaos::ThrottleControlName, Throttle);
		++NumInputFrames;
	}
}

UNetworkPhysicsComponent* ANetPhysConsumerModularVehicle::FindNetworkPhysicsComponent() const
{
	/** The vehicle component makes it as a subobject of its own, under this name. */
	if (UNetworkPhysicsComponent* NetworkPhysicsComponent = FindObjectFast<UNetworkPhysicsComponent>(Vehicle, TEXT("PC_NetworkPhysicsComponent")))
	{
		return NetworkPhysicsComponent;
	}
	return FindComponentByClass<UNetworkPhysicsComponent>();
}

FNetPhysConsumerVehicleStatus ANetPhysConsumerModularVehicle::GetStatus() const
{
	FNetPhysConsumerVehicleStatus Status;
	Status.bExists = true;
	Status.LocalRole = GetLocalRole();
	Status.bPawnLocallyControlled = IsLocallyControlled();
	Status.ReplicationMode = GetPhysicsReplicationMode();
	Status.Location = GetActorLocation();
	Status.Velocity = Box->GetPhysicsLinearVelocity();
	if (UNetworkPhysicsComponent* NetworkPhysicsComponent = FindNetworkPhysicsComponent())
	{
		Status.bHasComponent = true;
		Status.bComponentReplicates = NetworkPhysicsComponent->GetIsReplicated();
		Status.bIsLocallyControlled = NetworkPhysicsComponent->IsLocallyControlled();
		Status.bIsRelayingLocalInputs = NetworkPhysicsComponent->GetIsRelayingLocalInputs();
		if (const FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal())
		{
			Status.bHasPhysicsThreadHalf = true;
			Status.bPhysicsThreadIsLocallyControlled = PhysicsThreadHalf->IsLocallyControlled();
			Status.bPhysicsThreadIsServer = PhysicsThreadHalf->IsServer();
			Status.PhysicsThreadMode = PhysicsThreadHalf->GetPhysicsReplicationMode();
			Status.bHasInputHistory = NetworkPhysicsComponent->GetInputHistory_Internal().IsValid();
			Status.bHasStateHistory = NetworkPhysicsComponent->GetStateHistory_Internal().IsValid();
		}
	}
	Status.NumInputFrames = NumInputFrames;
	return Status;
}
