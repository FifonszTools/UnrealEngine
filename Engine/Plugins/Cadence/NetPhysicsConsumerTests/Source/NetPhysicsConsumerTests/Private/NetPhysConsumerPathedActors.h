// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "Math/Vector.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysConsumerPathedActors.generated.h"

class UActorComponent;
class UBoxComponent;
class UChaosPathedMovementControllerComponent;
class UMoverComponent;
class UNetworkPhysicsSettingsComponent;

/** What a pathed platform is in one world, read on the game thread between steps. */
struct FNetPhysConsumerPathedStatus
{
	bool bExists = false;
	ENetRole LocalRole = ROLE_None;
	EPhysicsReplicationMode ReplicationMode = EPhysicsReplicationMode::Default;
	/** Of the box's centre, as the game thread has it. */
	FVector Location = FVector::ZeroVector;
	bool bHasController = false;
	/** What the controller says of the playback under way in that world. */
	bool bIsPlaying = false;
	bool bHasSettingsComponent = false;
	bool bHasComponent = false;
	bool bHasPhysicsThreadHalf = false;
	bool bIsLocallyControlled = false;
	bool bIsRelayingLocalInputs = false;
	int32 NumStarted = 0;
	int32 NumStopped = 0;
};

/** A replicated platform on Chaos Mover pathed movement: a simulated box root, a mover on the Chaos backend with one pathed mode that moves the box as a kinematic body along a straight path of two points played one way, and the pathed movement controller. Every machine builds it the same way. */
UCLASS(NotPlaceable, Transient)
class ANetPhysConsumerPathedPlatform : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysConsumerPathedPlatform();

	virtual void PreRegisterAllComponents() override;
	virtual void BeginPlay() override;

	/** Server: asks the controller to start the playback; scheduled, it starts after the controller's minimum scheduling delay. */
	void StartPlayback(bool bScheduled);

	FNetPhysConsumerPathedStatus GetStatus() const;

	/** Half the size of the box, the length of the path along X and the time one way takes: the same on every machine. */
	static constexpr double HalfExtentX = 200.0;
	static constexpr double HalfExtentY = 200.0;
	static constexpr double HalfExtentZ = 25.0;
	static constexpr double PathLengthCm = 600.0;
	static constexpr float OneWaySeconds = 3.0f;
	static constexpr float MassKg = 1000.0f;

protected:
	UPROPERTY()
	TObjectPtr<UNetworkPhysicsSettingsComponent> NetworkPhysicsSettings;

private:
	UChaosPathedMovementControllerComponent* GetController() const;

	UFUNCTION()
	void HandleStarted();

	UFUNCTION()
	void HandleStopped(bool bReachedEndOfPlayback);

	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;

	UPROPERTY()
	TObjectPtr<UMoverComponent> Mover;

	/** The pathed movement controller, made before the components register: its class is not one another module can name in code. */
	UPROPERTY()
	TObjectPtr<UActorComponent> Controller;

	int32 NumStarted = 0;
	int32 NumStopped = 0;
};

/** The platform with a network physics settings component beside the controller, with the settings the component has without an asset. */
UCLASS(NotPlaceable, Transient)
class ANetPhysConsumerPathedPlatformWithSettings : public ANetPhysConsumerPathedPlatform
{
	GENERATED_BODY()

public:
	ANetPhysConsumerPathedPlatformWithSettings();
};
