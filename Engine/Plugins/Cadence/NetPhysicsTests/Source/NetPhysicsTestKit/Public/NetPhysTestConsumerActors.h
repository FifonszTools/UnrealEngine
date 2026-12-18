// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "Math/Vector2D.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestConsumerActors.generated.h"

class UClusterUnionComponent;
class UPrimitiveComponent;
struct FClusterUnionBoneData;

/** How a test cluster union is built, set on the server before the actor finishes spawning and applied by every machine when it begins play. */
USTRUCT()
struct FNetPhysTestClusterUnionSetup
{
	GENERATED_BODY()

	/** The engine does not replicate an actor's physics replication mode, so the actor does. */
	UPROPERTY()
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;

	UPROPERTY()
	bool bEnableDamageFromCollision = false;
};

/** A replicated actor whose root is a cluster union with no child of its own and replicated movement: the cluster union of the Actor host. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestClusterUnion : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestClusterUnion();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	UClusterUnionComponent* GetUnion() const
	{
		return Union;
	}

	UPROPERTY(Replicated)
	FNetPhysTestClusterUnionSetup Setup;

	/** How often this machine's game thread was told that a child joined the union, and that one left it. */
	int32 NumAddedEvents = 0;
	int32 NumRemovedEvents = 0;

private:
	void HandleChildAdded(UPrimitiveComponent* Component, const TArray<FClusterUnionBoneData>& BoneIds, const TArray<FClusterUnionBoneData>& RemovedBoneIds, bool bIsNew);
	void HandleChildRemoved(UPrimitiveComponent* Component, const TArray<FClusterUnionBoneData>& RemovedBoneIds);

	UPROPERTY()
	TObjectPtr<UClusterUnionComponent> Union;
};

/** A replicated character on the engine's character movement component with its defaults, walked by a move input its owner feeds it: the character of the Actor host. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestCharacter : public ACharacter
{
	GENERATED_BODY()

public:
	ANetPhysTestCharacter();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	/** Set on the server before the character finishes spawning and applied by every machine when it begins play, in cm/s. */
	UPROPERTY(Replicated)
	float WalkSpeed = 300.0f;

	/** What the machine that controls the character adds to its movement input in every tick of the character: a direction along the world X and Y axes, at most 1 long. */
	FVector2D MoveInput = FVector2D::ZeroVector;
};
