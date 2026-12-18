// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysConsumerPathedActors.h"

#include "ChaosMover/Backends/ChaosMoverBackendComponent.h"
#include "ChaosMover/PathedMovement/ChaosPathedMovementControllerComponent.h"
#include "ChaosMover/PathedMovement/ChaosPathedMovementMode.h"
#include "ChaosMover/PathedMovement/ChaosPathedMovementPatternBase.h"
#include "ChaosMover/PathedMovement/ChaosPointMovementPathPattern.h"
#include "Components/BoxComponent.h"
#include "Engine/CollisionProfile.h"
#include "MoverComponent.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysConsumerPathedActors)

namespace UE::NetPhysics::Tests::Private
{
	static const FName PathedModeName(TEXT("Pathed"));

	/** A class of the Chaos Mover module that the module does not export, by its path. */
	static UClass* FindChaosMoverClass(const TCHAR* ClassName)
	{
		return FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/ChaosMover.%s"), ClassName));
	}
}

ANetPhysConsumerPathedPlatform::ANetPhysConsumerPathedPlatform()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	Box->InitBoxExtent(FVector(HalfExtentX, HalfExtentY, HalfExtentZ));
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetSimulatePhysics(true);
	Box->SetEnableGravity(false);
	Box->BodyInstance.SetMassOverride(MassKg);
	/** A body the mode moves as a kinematic one shows on the game thread where the simulation has it. */
	Box->BodyInstance.bUpdateKinematicFromSimulation = true;
	SetRootComponent(Box);

	Mover = CreateDefaultSubobject<UMoverComponent>(TEXT("Mover"));
	Mover->BackendClass = UChaosMoverBackendComponent::StaticClass();
	Mover->StartingMovementMode = UE::NetPhysics::Tests::Private::PathedModeName;
}

void ANetPhysConsumerPathedPlatform::PreRegisterAllComponents()
{
	Super::PreRegisterAllComponents();
	using namespace UE::NetPhysics::Tests::Private;

	/** The mode, its pattern and the controller are made here, so that they register with the actor's other components: the mode and the pattern keep their settings private, so they are set through their properties. */
	UClass* PatternClass = FindChaosMoverClass(TEXT("ChaosPointMovementPathPattern"));
	UClass* ControllerClass = FindChaosMoverClass(TEXT("ChaosPathedMovementControllerComponent"));
	if (Mover == nullptr || PatternClass == nullptr || ControllerClass == nullptr || Mover->MovementModes.Contains(PathedModeName))
	{
		return;
	}
	UChaosPathedMovementMode* Mode = NewObject<UChaosPathedMovementMode>(Mover, TEXT("PathedMode"));
	UObject* Pattern = NewObject<UObject>(Mode, PatternClass, TEXT("StraightPath"));

	if (const FArrayProperty* PointsProperty = FindFProperty<FArrayProperty>(PatternClass, TEXT("PathPoints")))
	{
		TArray<FChaosPointMovementPathPoint>* Points = PointsProperty->ContainerPtrToValuePtr<TArray<FChaosPointMovementPathPoint>>(Pattern);
		FChaosPointMovementPathPoint First;
		First.Basis = EChaosPointMovementLocationBasis::PathOrigin;
		FChaosPointMovementPathPoint Second;
		Second.Basis = EChaosPointMovementLocationBasis::PreviousPoint;
		Second.Location = FVector(PathLengthCm, 0.0, 0.0);
		Points->Reset();
		Points->Add(First);
		Points->Add(Second);
	}
	if (const FBoolProperty* JointProperty = FindFProperty<FBoolProperty>(UChaosPathedMovementMode::StaticClass(), TEXT("bUseJointConstraint")))
	{
		/** The mode moves the box as a kinematic body, not by a joint. */
		JointProperty->SetPropertyValue_InContainer(Mode, false);
	}
	if (const FFloatProperty* DurationProperty = FindFProperty<FFloatProperty>(UChaosPathedMovementMode::StaticClass(), TEXT("OneWayPlaybackDuration")))
	{
		DurationProperty->SetPropertyValue_InContainer(Mode, OneWaySeconds);
	}
	if (const FArrayProperty* PatternsProperty = FindFProperty<FArrayProperty>(UChaosPathedMovementMode::StaticClass(), TEXT("PathPatterns")))
	{
		TArray<TObjectPtr<UChaosPathedMovementPatternBase>>* Patterns = PatternsProperty->ContainerPtrToValuePtr<TArray<TObjectPtr<UChaosPathedMovementPatternBase>>>(Mode);
		Patterns->Reset();
		Patterns->Add(static_cast<UChaosPathedMovementPatternBase*>(Pattern));
	}
	Mover->MovementModes.Add(PathedModeName, Mode);

	Controller = NewObject<UActorComponent>(this, ControllerClass, TEXT("PathedController"));
	if (UChaosPathedMovementControllerComponent* PathedController = GetController())
	{
		/** One way: the platform goes to the end of the path and stays there. */
		PathedController->InitialProperties.bWantsOneWayPlayback = true;
	}
}

void ANetPhysConsumerPathedPlatform::BeginPlay()
{
	Super::BeginPlay();
	if (UChaosPathedMovementControllerComponent* PathedController = GetController())
	{
		PathedController->OnPathedMovementStarted.AddDynamic(this, &ANetPhysConsumerPathedPlatform::HandleStarted);
		PathedController->OnPathedMovementStopped.AddDynamic(this, &ANetPhysConsumerPathedPlatform::HandleStopped);
	}
}

UChaosPathedMovementControllerComponent* ANetPhysConsumerPathedPlatform::GetController() const
{
	return static_cast<UChaosPathedMovementControllerComponent*>(Controller.Get());
}

void ANetPhysConsumerPathedPlatform::StartPlayback(bool bScheduled)
{
	if (UChaosPathedMovementControllerComponent* PathedController = GetController())
	{
		PathedController->RequestStartPlayingPath(EChaosPathedMovementExecutionType::AuthorityOnly, bScheduled);
	}
}

FNetPhysConsumerPathedStatus ANetPhysConsumerPathedPlatform::GetStatus() const
{
	FNetPhysConsumerPathedStatus Status;
	Status.bExists = true;
	Status.LocalRole = GetLocalRole();
	Status.ReplicationMode = GetPhysicsReplicationMode();
	Status.Location = GetActorLocation();
	if (const UChaosPathedMovementControllerComponent* PathedController = GetController())
	{
		Status.bHasController = true;
		Status.bIsPlaying = PathedController->IsPlayingPath();
	}
	Status.bHasSettingsComponent = FindComponentByClass<UNetworkPhysicsSettingsComponent>() != nullptr;
	if (UNetworkPhysicsComponent* NetworkPhysicsComponent = FindComponentByClass<UNetworkPhysicsComponent>())
	{
		Status.bHasComponent = true;
		Status.bHasPhysicsThreadHalf = NetworkPhysicsComponent->GetNetworkPhysicsComponent_Internal() != nullptr;
		Status.bIsLocallyControlled = NetworkPhysicsComponent->IsLocallyControlled();
		Status.bIsRelayingLocalInputs = NetworkPhysicsComponent->GetIsRelayingLocalInputs();
	}
	Status.NumStarted = NumStarted;
	Status.NumStopped = NumStopped;
	return Status;
}

void ANetPhysConsumerPathedPlatform::HandleStarted()
{
	++NumStarted;
}

void ANetPhysConsumerPathedPlatform::HandleStopped(bool bReachedEndOfPlayback)
{
	++NumStopped;
}

ANetPhysConsumerPathedPlatformWithSettings::ANetPhysConsumerPathedPlatformWithSettings()
{
	NetworkPhysicsSettings = CreateDefaultSubobject<UNetworkPhysicsSettingsComponent>(TEXT("NetworkPhysicsSettings"));
}
