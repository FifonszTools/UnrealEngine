// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h"
#include "GameFramework/Actor.h"
#include "Physics/Experimental/ChaosEventType.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestDestruction.generated.h"

class UGeometryCollection;
class UGeometryCollectionComponent;

/** How a test collection is built, set on the server before the actor finishes spawning and applied by every machine when it begins play. */
USTRUCT()
struct FNetPhysTestCollectionSetup
{
	GENERATED_BODY()

	/** The engine does not replicate an actor's physics replication mode, so the actor does. */
	UPROPERTY()
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;

	UPROPERTY()
	int32 NumPieces = 4;

	UPROPERTY()
	float PieceSize = 50.0f;

	UPROPERTY()
	float DamageThreshold = 200000.0f;

	UPROPERTY()
	bool bAnchored = false;

	UPROPERTY()
	bool bEnableGravity = true;

	UPROPERTY()
	bool bReplicates = true;
};

/** A replicated actor whose root is a geometry collection of cubes in a row under one cluster, with the collection's own replication on: the destructible of the Actor host. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestCollection : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestCollection();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	UGeometryCollectionComponent* GetCollection() const
	{
		return Collection;
	}

	/** The rest collection of a shape, built in code once per process: it is no saved asset, so every machine's actor takes it from here and not by replication. Null when it could not be built. */
	static UGeometryCollection* FindOrBuildRestCollection(int32 NumPieces, float PieceSize, bool bAnchored);

	UPROPERTY(Replicated)
	FNetPhysTestCollectionSetup Setup;

	/** Break events this machine's game thread was told about the collection. */
	int32 NumBreakEvents = 0;

private:
	UFUNCTION()
	void HandleBreak(const FChaosBreakEvent& BreakEvent);

	UPROPERTY()
	TObjectPtr<UGeometryCollectionComponent> Collection;
};

/** Counts the break events the game thread is told about one joint. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API UNetPhysTestJointBreakCounter : public UActorComponent
{
	GENERATED_BODY()

public:
	UFUNCTION()
	void HandleJointBroken(int32 ConstraintIndex);

	int32 NumBreaks = 0;
};
