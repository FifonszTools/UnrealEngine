// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Components/ActorComponent.h"
#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestSafeActors.generated.h"

class UPrimitiveComponent;

/** A command the server sends every machine for one body: add a velocity change on the step of a server frame. */
USTRUCT()
struct FNetPhysTestSafeOrder
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<AActor> Target;

	UPROPERTY()
	int32 CommandIndex = INDEX_NONE;

	UPROPERTY()
	int32 BodyIndex = INDEX_NONE;

	/** INDEX_NONE: an immediate command. */
	UPROPERTY()
	int32 ServerFrame = INDEX_NONE;

	UPROPERTY()
	FVector VelocityChange = FVector::ZeroVector;

	UPROPERTY()
	FVector Force = FVector::ZeroVector;

	UPROPERTY()
	FVector Torque = FVector::ZeroVector;
};

/** One run of an order's solver command, as the physics thread ran it. */
struct FNetPhysTestSafeRun
{
	int32 CommandIndex = INDEX_NONE;
	int32 BodyIndex = INDEX_NONE;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
	bool bHadTickOffset = false;
};

/** Written by the physics thread when a command runs, read by the game thread between steps. */
struct FNetPhysTestSafeRunLog
{
	FCriticalSection Lock;
	TArray<FNetPhysTestSafeRun> Runs;
};

/** Carries orders from the server to every machine, by a reliable multicast call or a replicated property, and turns each into a solver command the way a game device does. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestSafeRelay : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestSafeRelay();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	/** On the server: every machine gets the order by a reliable multicast call. */
	void SendByRpc(const FNetPhysTestSafeOrder& Order);

	/** On the server: every machine gets the order as the value of a replicated property. */
	void SendByProperty(const FNetPhysTestSafeOrder& Order);

	TArray<FNetPhysTestSafeRun> CopyRuns() const;

private:
	UFUNCTION(NetMulticast, Reliable)
	void MulticastOrder(const FNetPhysTestSafeOrder& Order);

	UFUNCTION()
	void OnRep_LatestOrder();

	/** Schedules the order's solver command in this world, once per order. */
	void HandleOrder(const FNetPhysTestSafeOrder& Order);

	UPROPERTY(ReplicatedUsing = OnRep_LatestOrder)
	FNetPhysTestSafeOrder LatestOrder;

	TSharedPtr<FNetPhysTestSafeRunLog, ESPMode::ThreadSafe> RunLog;
	TArray<int32> HandledCommands;
};

/** One fixed physics tick of the ticker below. */
struct FNetPhysTestSafeTick
{
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
};

/** Game code on the fixed physics tick of the game thread: pushes one body with a force on every tick and logs the tick. Lives in one world only. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestSafeAsyncTicker : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestSafeAsyncTicker();

	virtual void AsyncPhysicsTickActor(float DeltaTime, float SimTime) override;

	/** The body to push and the push, as an acceleration in cm/s^2. */
	void SetTarget(UPrimitiveComponent* InTarget, const FVector& InAcceleration);

	const TArray<FNetPhysTestSafeTick>& GetTicks() const
	{
		return Ticks;
	}

private:
	UPROPERTY()
	TObjectPtr<UPrimitiveComponent> Target;

	FVector Acceleration = FVector::ZeroVector;
	/** Written and read on the game thread: the fixed physics tick runs there. */
	TArray<FNetPhysTestSafeTick> Ticks;
};

/** Counts the hit, wake and sleep events the game thread is told about one simulated component. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API UNetPhysTestSafeEventCounter : public UActorComponent
{
	GENERATED_BODY()

public:
	/** Turns the events of Primitive on and counts them from now on. */
	void StartCounting(UPrimitiveComponent* Primitive);

	int32 NumHits = 0;
	int32 NumWakes = 0;
	int32 NumSleeps = 0;

private:
	UFUNCTION()
	void HandleHit(UPrimitiveComponent* HitComponent, AActor* OtherActor, UPrimitiveComponent* OtherComponent, FVector NormalImpulse, const FHitResult& Hit);

	UFUNCTION()
	void HandleWake(UPrimitiveComponent* WakingComponent, FName BoneName);

	UFUNCTION()
	void HandleSleep(UPrimitiveComponent* SleepingComponent, FName BoneName);
};
