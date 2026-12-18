// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysConsumerMoverActors.h"

#include "ChaosMover/Character/Transitions/ChaosCharacterJumpCheck.h"
#include "Components/CapsuleComponent.h"
#include "Engine/CollisionProfile.h"
#include "Misc/ScopeLock.h"
#include "MoverDataModelTypes.h"
#include "Physics/NetworkPhysicsComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysConsumerMoverActors)

TArray<FNetPhysConsumerMoverRollback> UNetPhysConsumerMoverSimulation::CopyRollbacks() const
{
	FScopeLock ScopeLock(&RollbackLock);
	return Rollbacks;
}

void UNetPhysConsumerMoverSimulation::OnSimulationRollback(const FMoverTimeStep& NewTimeStep, const FMoverSyncState& PrevSyncState)
{
	{
		FScopeLock ScopeLock(&RollbackLock);
		FNetPhysConsumerMoverRollback& Rollback = Rollbacks.AddDefaulted_GetRef();
		Rollback.ServerFrame = NewTimeStep.ServerFrame;
		Rollback.bIsResimulating = NewTimeStep.bIsResimulating;
		Rollback.bIsFirstResimFrame = NewTimeStep.bIsFirstResimFrame;
	}
	Super::OnSimulationRollback(NewTimeStep, PrevSyncState);
}

UNetPhysConsumerMoverBackend::UNetPhysConsumerMoverBackend()
{
	SimulationClass = UNetPhysConsumerMoverSimulation::StaticClass();
}

void UNetPhysConsumerMoverBackend::OnSimulationRollback(const FMoverSyncState& NewSyncState, const FMoverTimeStep& NewBaseTimeStep, const FMoverTimeStep& InPreRollbackTimeStep)
{
	FNetPhysConsumerMoverRollback& Rollback = Rollbacks.AddDefaulted_GetRef();
	Rollback.ServerFrame = NewBaseTimeStep.ServerFrame;
	Rollback.bIsResimulating = NewBaseTimeStep.bIsResimulating;
	Rollback.bIsFirstResimFrame = NewBaseTimeStep.bIsFirstResimFrame;
	Super::OnSimulationRollback(NewSyncState, NewBaseTimeStep, InPreRollbackTimeStep);
}

UNetPhysConsumerMoverBackendComponent::UNetPhysConsumerMoverBackendComponent()
{
	InnerBackendClass = UNetPhysConsumerMoverBackend::StaticClass();
}

UNetPhysConsumerWalkingMode::UNetPhysConsumerWalkingMode(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Transitions.Add(CreateDefaultSubobject<UChaosCharacterJumpCheck>(TEXT("JumpCheck")));
}

UNetPhysConsumerMoverComponent::UNetPhysConsumerMoverComponent()
{
	MovementModes.Add(DefaultModeNames::Walking, CreateDefaultSubobject<UNetPhysConsumerWalkingMode>(TEXT("ConsumerWalkingMode")));
	BackendClass = UNetPhysConsumerMoverBackendComponent::StaticClass();
}

ANetPhysConsumerMoverPawn::ANetPhysConsumerMoverPawn()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Capsule = CreateDefaultSubobject<UCapsuleComponent>(TEXT("Capsule"));
	Capsule->InitCapsuleSize(CapsuleRadius, CapsuleHalfHeight);
	Capsule->SetCollisionProfileName(UCollisionProfile::Pawn_ProfileName);
	Capsule->SetSimulatePhysics(true);
	Capsule->SetEnableGravity(true);
	Capsule->BodyInstance.SetMassOverride(MassKg);
	SetRootComponent(Capsule);

	Mover = CreateDefaultSubobject<UNetPhysConsumerMoverComponent>(TEXT("Mover"));
}

void ANetPhysConsumerMoverPawn::BeginPlay()
{
	Super::BeginPlay();
	Mover->OnLandedDelegate.AddDynamic(this, &ANetPhysConsumerMoverPawn::HandleLanded);
	Mover->OnJumped.AddDynamic(this, &ANetPhysConsumerMoverPawn::HandleJumped);
}

void ANetPhysConsumerMoverPawn::ProduceInput_Implementation(int32 SimTimeMs, FMoverInputCmdContext& InputCmdResult)
{
	++NumProducedInputs;
	FCharacterDefaultInputs& CharacterInputs = InputCmdResult.InputCollection.FindOrAddMutableDataByType<FCharacterDefaultInputs>();
	CharacterInputs.SetMoveInput(EMoveInputType::DirectionalIntent, FVector(MoveInput.X, MoveInput.Y, 0.0));
	CharacterInputs.OrientationIntent = FVector::ForwardVector;
	CharacterInputs.ControlRotation = FRotator::ZeroRotator;
	CharacterInputs.bIsJumpJustPressed = bJumpPending;
	CharacterInputs.bIsJumpPressed = bJumpPending;
	bJumpPending = false;
}

UNetworkPhysicsComponent* ANetPhysConsumerMoverPawn::FindNetworkPhysicsComponent() const
{
	return FindComponentByClass<UNetworkPhysicsComponent>();
}

FNetPhysConsumerMoverStatus ANetPhysConsumerMoverPawn::GetStatus() const
{
	FNetPhysConsumerMoverStatus Status;
	Status.bExists = true;
	Status.LocalRole = GetLocalRole();
	Status.bPawnLocallyControlled = IsLocallyControlled();
	Status.ReplicationMode = GetPhysicsReplicationMode();
	Status.bSimulatingPhysics = Capsule->IsSimulatingPhysics();
	Status.MovementMode = Mover->GetMovementModeName();
	Status.Location = GetActorLocation();
	Status.Velocity = Mover->GetVelocity();
	if (const FCharacterDefaultInputs* LastInputs = Mover->GetLastInputCmd().InputCollection.FindDataByType<FCharacterDefaultInputs>())
	{
		Status.bHasLastUsedInput = true;
		Status.LastUsedMoveX = LastInputs->GetMoveInput().X;
	}
	Status.bSimulationActive = Mover->GetOperationalMode() == EMoverOperationalMode::Active;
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
	Status.NumProducedInputs = NumProducedInputs;
	Status.NumPhysicsThreadRollbacks = CopyPhysicsThreadRollbacks().Num();
	Status.NumGameThreadRollbacks = CopyGameThreadRollbacks().Num();
	Status.NumLandings = NumLandings;
	Status.NumJumps = NumJumps;
	return Status;
}

TArray<FNetPhysConsumerMoverRollback> ANetPhysConsumerMoverPawn::CopyPhysicsThreadRollbacks() const
{
	const UChaosMoverBackendComponent* BackendComponent = FindComponentByClass<UChaosMoverBackendComponent>();
	const UNetPhysConsumerMoverSimulation* Simulation = BackendComponent ? Cast<UNetPhysConsumerMoverSimulation>(BackendComponent->GetSimulation()) : nullptr;
	return Simulation ? Simulation->CopyRollbacks() : TArray<FNetPhysConsumerMoverRollback>();
}

TArray<FNetPhysConsumerMoverRollback> ANetPhysConsumerMoverPawn::CopyGameThreadRollbacks() const
{
	const UChaosMoverBackendComponent* BackendComponent = FindComponentByClass<UChaosMoverBackendComponent>();
	const UNetPhysConsumerMoverBackend* Backend = BackendComponent ? Cast<UNetPhysConsumerMoverBackend>(BackendComponent->GetInnerBackend()) : nullptr;
	return Backend ? Backend->Rollbacks : TArray<FNetPhysConsumerMoverRollback>();
}

void ANetPhysConsumerMoverPawn::HandleLanded(UChaosCharacterMoverComponent* ChaosMoverComponent, FLandedEventData LandedEventData)
{
	++NumLandings;
}

void ANetPhysConsumerMoverPawn::HandleJumped(float StartingJumpHeight)
{
	++NumJumps;
}
