// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "GameFramework/Actor.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestPlatform.generated.h"

class FNetPhysTestPlatformAsync;
class UBoxComponent;

/**
 * A kinematic platform for bodies to ride, moved along one path by one of four drives, and the actor that tells every
 * machine to put a body somewhere else through a replicated property.
 */

/** Who moves a test platform. */
UENUM()
enum class ENetPhysTestPlatformDrive : uint8
{
	ServerFrame,
	ReplicatedMover,
	KeyframedFromServerTime,
	TeleportedEveryFrame,
};

/** How a platform is built and moved, set on the server before the platform finishes spawning and read by every machine when it begins play. */
USTRUCT()
struct FNetPhysTestPlatformSetup
{
	GENERATED_BODY()

	UPROPERTY()
	ENetPhysTestPlatformDrive Drive = ENetPhysTestPlatformDrive::ServerFrame;

	UPROPERTY()
	FVector RestLocation = FVector::ZeroVector;

	UPROPERTY()
	FVector HalfExtent = FVector(250.0, 250.0, 25.0);

	UPROPERTY()
	FVector Travel = FVector::ZeroVector;

	UPROPERTY()
	float TravelPeriodSeconds = 4.0f;

	UPROPERTY()
	int32 NumPeriods = 0;

	UPROPERTY()
	float YawDegreesPerSecond = 0.0f;

	UPROPERTY()
	int32 StartServerFrame = 0;

	/** The time of the server's world at which the motion starts: what the drives of the game thread count from. */
	UPROPERTY()
	double StartServerSeconds = 0.0;

	/** Where the platform is that many seconds after its start; at rest before it. */
	NETPHYSICSTESTKIT_API FTransform GetPose(double SecondsSinceStart) const;
};

/** A replicated actor whose root is one kinematic box that follows the path of its setup. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestPlatform : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestPlatform();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaSeconds) override;

	UBoxComponent* GetBox() const
	{
		return Box;
	}

	/** On the server: the motion of a platform driven by the server frame starts on that frame, whatever the setup says, and every client is told through a replicated property. */
	void StartOnServerFrame(int32 ServerFrame);

	UPROPERTY(Replicated)
	FNetPhysTestPlatformSetup Setup;

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;

	UFUNCTION()
	void OnRep_StartOrderServerFrame();

	/** Hands the start frame the server ordered to the physics thread half. */
	void ApplyStartOrder();

	/** The start frame the server ordered at runtime; INDEX_NONE: the setup's stands. */
	UPROPERTY(ReplicatedUsing = OnRep_StartOrderServerFrame)
	int32 StartOrderServerFrame = INDEX_NONE;

	/** The physics thread half of the ServerFrame drive; null for the drives of the game thread. */
	FNetPhysTestPlatformAsync* Async = nullptr;
};

/** Where every machine is to put one actor, with its velocities reset. */
USTRUCT()
struct FNetPhysTestRespawnOrder
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<AActor> Target;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;

	/** Counts the orders, so two orders to one place are two. */
	UPROPERTY()
	int32 Serial = 0;
};

/** Carries respawn orders from the server to every client as a replicated property: each client moves its own copy of the target on its game thread when the property arrives. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestRespawner : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestRespawner();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** On the server: moves the target and replicates the order. */
	void Respawn(AActor* Target, const FVector& Location);

	/** How many orders this machine carried out. */
	int32 GetNumRespawns() const
	{
		return NumRespawns;
	}

private:
	UFUNCTION()
	void OnRep_Order();

	/** Teleports the order's target on this machine with its velocities reset, once per order. */
	void CarryOut();

	UPROPERTY(ReplicatedUsing = OnRep_Order)
	FNetPhysTestRespawnOrder Order;

	int32 LastSerialCarriedOut = 0;
	int32 NumRespawns = 0;
};
