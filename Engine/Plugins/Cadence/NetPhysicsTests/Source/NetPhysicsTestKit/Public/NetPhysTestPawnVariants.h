// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "GameFramework/Actor.h"
#include "NetPhysTestPawn.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestPawnVariants.generated.h"

class UBoxComponent;

/**
 * Test pawns that differ in what their drive does when it is constructed and when it initializes. A client's copy initializes its
 * components before any replicated property arrives, so the class, which the spawn itself carries, is what tells the copy.
 */

/** The pawn on the payload data model: the drive registers the payload types and its implementation interface when it initializes. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestPayloadPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The pawn with an input and no state: the drive registers the legacy input type alone when it initializes. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestInputOnlyPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestInputOnlyPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The drive registers the legacy types when it registers itself: before any component initializes, so before the network physics component has a physics thread half. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestEarlyPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestEarlyPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** As ANetPhysTestEarlyPawn, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestEarlyPayloadPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestEarlyPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The pawn has its network physics component and registers no data until a case tells it to. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestUnregisteredPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestUnregisteredPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The pawn has no network physics component as a default subobject: the drive adds one when it initializes, then registers the legacy types. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestRuntimePawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestRuntimePawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** As ANetPhysTestRuntimePawn, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestRuntimePayloadPawn : public ANetPhysTestRuntimePawn
{
	GENERATED_BODY()

public:
	ANetPhysTestRuntimePayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The pawn whose default-subobject component does not carry the explicit net addressable flag. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestUnflaggedPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestUnflaggedPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** As ANetPhysTestUnflaggedPawn, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestUnflaggedPayloadPawn : public ANetPhysTestUnflaggedPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestUnflaggedPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** The pawn has no network physics component until a case adds one. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestBarePawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestBarePawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};

/** A replicated actor that is no pawn: one simulated box in Resimulation mode with the pawn's drive, for a network physics component that is controlled through its owner or by relaying. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestDrivenActor : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestDrivenActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void BeginPlay() override;

	UBoxComponent* GetBox() const
	{
		return Box;
	}

	UNetPhysTestDriveComponent* GetDrive() const
	{
		return Drive;
	}

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;

	UPROPERTY()
	TObjectPtr<UNetPhysTestDriveComponent> Drive;
};

/** As ANetPhysTestDrivenActor, on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestDrivenPayloadActor : public ANetPhysTestDrivenActor
{
	GENERATED_BODY()

public:
	ANetPhysTestDrivenPayloadActor(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};
