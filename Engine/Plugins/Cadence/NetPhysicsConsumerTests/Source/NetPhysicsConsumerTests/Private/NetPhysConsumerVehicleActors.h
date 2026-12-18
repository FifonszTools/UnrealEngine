// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Engine/EngineTypes.h"
#include "GameFramework/Pawn.h"
#include "Math/Vector.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysConsumerVehicleActors.generated.h"

class UBoxComponent;
class UModularVehicleBaseComponent;
class UNetworkPhysicsComponent;
class UVehicleSimThrusterComponent;

/** What a vehicle pawn is in one world, read on the game thread between steps. */
struct FNetPhysConsumerVehicleStatus
{
	bool bExists = false;
	ENetRole LocalRole = ROLE_None;
	bool bPawnLocallyControlled = false;
	EPhysicsReplicationMode ReplicationMode = EPhysicsReplicationMode::Default;
	/** Of the chassis box's centre, as the game thread has it. */
	FVector Location = FVector::ZeroVector;
	FVector Velocity = FVector::ZeroVector;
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
	/** How many game thread frames the pawn of that world fed its throttle to the vehicle. */
	int32 NumInputFrames = 0;
};

/** A replicated pawn on the Chaos modular vehicle component with no cluster union: a simulated box as the chassis and one thruster module along its forward axis, driven by a throttle its owner feeds it. Every machine builds it the same way from the class alone. */
UCLASS(NotPlaceable, Transient)
class ANetPhysConsumerModularVehicle : public APawn
{
	GENERATED_BODY()

public:
	ANetPhysConsumerModularVehicle();

	virtual void PostInitializeComponents() override;
	virtual void Tick(float DeltaSeconds) override;

	UModularVehicleBaseComponent* GetVehicle() const
	{
		return Vehicle;
	}

	/** The network physics component the vehicle component made; null where it made none. */
	UNetworkPhysicsComponent* FindNetworkPhysicsComponent() const;

	FNetPhysConsumerVehicleStatus GetStatus() const;

	/** What the machine that controls the pawn feeds the vehicle in every frame: 0 to 1. */
	double Throttle = 0.0;

	/** Half the size of the chassis box, its mass and the acceleration the thruster gives it at full throttle: the same on every machine. */
	static constexpr double HalfExtentX = 100.0;
	static constexpr double HalfExtentY = 50.0;
	static constexpr double HalfExtentZ = 25.0;
	static constexpr float MassKg = 500.0f;
	static constexpr float ThrustAcceleration = 1500.0f;

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;

	UPROPERTY()
	TObjectPtr<UModularVehicleBaseComponent> Vehicle;

	UPROPERTY()
	TObjectPtr<UVehicleSimThrusterComponent> Thruster;

	int32 NumInputFrames = 0;
};
