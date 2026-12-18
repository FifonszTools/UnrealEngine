// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "ChaosMover/Backends/ChaosMoverBackend.h"
#include "ChaosMover/Backends/ChaosMoverBackendComponent.h"
#include "ChaosMover/ChaosMoverSimulation.h"
#include "ChaosMover/Character/ChaosCharacterMoverComponent.h"
#include "ChaosMover/Character/Modes/ChaosWalkingMode.h"
#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Pawn.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "MoverSimulationTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysConsumerMoverActors.generated.h"

class UCapsuleComponent;
class UNetworkPhysicsComponent;

/** One rollback a Chaos Mover simulation or its backend was told of. */
struct FNetPhysConsumerMoverRollback
{
	/** The server frame of the step the rollback was raised for. */
	int32 ServerFrame = 0;
	bool bIsResimulating = false;
	bool bIsFirstResimFrame = false;
};

/** The Chaos Mover simulation with a count of the rollbacks its physics thread half is told of; nothing else differs. */
UCLASS(NotBlueprintable, Transient)
class UNetPhysConsumerMoverSimulation : public UChaosMoverSimulation
{
	GENERATED_BODY()

public:
	/** The rollbacks so far, oldest first. */
	TArray<FNetPhysConsumerMoverRollback> CopyRollbacks() const;

protected:
	virtual void OnSimulationRollback(const FMoverTimeStep& NewTimeStep, const FMoverSyncState& PrevSyncState) override;

private:
	mutable FCriticalSection RollbackLock;
	TArray<FNetPhysConsumerMoverRollback> Rollbacks;
};

/** The Chaos Mover backend running the counting simulation, with a count of the rollbacks its game thread half is told of. */
UCLASS(NotBlueprintable, Transient)
class UNetPhysConsumerMoverBackend : public UChaosMoverBackend
{
	GENERATED_BODY()

public:
	UNetPhysConsumerMoverBackend();

	virtual void OnSimulationRollback(const FMoverSyncState& NewSyncState, const FMoverTimeStep& NewBaseTimeStep, const FMoverTimeStep& InPreRollbackTimeStep) override;

	/** The network physics component the backend made for its actor; null where it made none. */
	UNetworkPhysicsComponent* GetNetworkPhysicsComponent() const
	{
		return NetworkPhysicsComponent;
	}

	/** Game thread only. */
	TArray<FNetPhysConsumerMoverRollback> Rollbacks;
};

/** The backend component that runs the counting backend. */
UCLASS(NotBlueprintable, Transient)
class UNetPhysConsumerMoverBackendComponent : public UChaosMoverBackendComponent
{
	GENERATED_BODY()

public:
	UNetPhysConsumerMoverBackendComponent();
};

/** The Chaos walking mode with the engine's jump check among its transitions: a jump is a transition a game adds to the mode. */
UCLASS(NotBlueprintable)
class UNetPhysConsumerWalkingMode : public UChaosWalkingMode
{
	GENERATED_BODY()

public:
	UNetPhysConsumerWalkingMode(const FObjectInitializer& ObjectInitializer);
};

/** The Chaos character mover component with its default modes, the walking mode with a jump, on the counting backend. */
UCLASS(NotBlueprintable)
class UNetPhysConsumerMoverComponent : public UChaosCharacterMoverComponent
{
	GENERATED_BODY()

public:
	UNetPhysConsumerMoverComponent();
};

/** What a mover pawn is in one world, read on the game thread between steps. */
struct FNetPhysConsumerMoverStatus
{
	bool bExists = false;
	ENetRole LocalRole = ROLE_None;
	bool bPawnLocallyControlled = false;
	EPhysicsReplicationMode ReplicationMode = EPhysicsReplicationMode::Default;
	bool bSimulatingPhysics = false;
	FName MovementMode;
	/** Of the capsule's centre, as the game thread has it. */
	FVector Location = FVector::ZeroVector;
	FVector Velocity = FVector::ZeroVector;
	/** The move input along X of the last input command the mover used in that world. */
	double LastUsedMoveX = 0.0;
	bool bHasLastUsedInput = false;
	bool bSimulationActive = false;
	bool bHasComponent = false;
	bool bComponentReplicates = false;
	bool bHasPhysicsThreadHalf = false;
	bool bIsLocallyControlled = false;
	bool bIsRelayingLocalInputs = false;
	bool bPhysicsThreadIsLocallyControlled = false;
	bool bPhysicsThreadIsServer = false;
	EPhysicsReplicationMode PhysicsThreadMode = EPhysicsReplicationMode::Default;
	bool bHasInputHistory = false;
	bool bHasStateHistory = false;
	/** How many input commands the pawn of that world produced. */
	int32 NumProducedInputs = 0;
	int32 NumPhysicsThreadRollbacks = 0;
	int32 NumGameThreadRollbacks = 0;
	int32 NumLandings = 0;
	int32 NumJumps = 0;
};

/** A replicated pawn on the Chaos character mover: a simulated capsule root, the mover with its default modes, and the input its owner feeds it. Every machine builds it the same way from the class alone. */
UCLASS(NotPlaceable, Transient)
class ANetPhysConsumerMoverPawn : public APawn, public IMoverInputProducerInterface
{
	GENERATED_BODY()

public:
	ANetPhysConsumerMoverPawn();

	virtual void BeginPlay() override;
	virtual void ProduceInput_Implementation(int32 SimTimeMs, FMoverInputCmdContext& InputCmdResult) override;

	UNetPhysConsumerMoverComponent* GetMover() const
	{
		return Mover;
	}

	UCapsuleComponent* GetCapsule() const
	{
		return Capsule;
	}

	/** The network physics component the mover's backend made; null where it made none. */
	UNetworkPhysicsComponent* FindNetworkPhysicsComponent() const;

	FNetPhysConsumerMoverStatus GetStatus() const;

	TArray<FNetPhysConsumerMoverRollback> CopyPhysicsThreadRollbacks() const;
	TArray<FNetPhysConsumerMoverRollback> CopyGameThreadRollbacks() const;

	/** The next input this machine produces says the jump was just pressed. */
	void PressJump()
	{
		bJumpPending = true;
	}

	/** What the machine that controls the pawn puts into every input it produces: a direction along the world X and Y axes, at most 1 long. */
	FVector2D MoveInput = FVector2D::ZeroVector;

	/** Capsule size and mass: the same on every machine. */
	static constexpr float CapsuleRadius = 34.0f;
	static constexpr float CapsuleHalfHeight = 88.0f;
	static constexpr float MassKg = 80.0f;

private:
	UFUNCTION()
	void HandleLanded(UChaosCharacterMoverComponent* ChaosMoverComponent, FLandedEventData LandedEventData);

	UFUNCTION()
	void HandleJumped(float StartingJumpHeight);

	UPROPERTY()
	TObjectPtr<UCapsuleComponent> Capsule;

	UPROPERTY()
	TObjectPtr<UNetPhysConsumerMoverComponent> Mover;

	int32 NumProducedInputs = 0;
	int32 NumLandings = 0;
	int32 NumJumps = 0;
	bool bJumpPending = false;
};
