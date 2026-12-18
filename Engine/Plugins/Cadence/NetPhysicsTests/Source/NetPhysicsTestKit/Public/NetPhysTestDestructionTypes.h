// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Engine/EngineTypes.h"
#include "Math/Transform.h"
#include "Math/Vector.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Plain types of the host operations for destruction: a geometry collection built in code, what a case does to it,
 * and what the game thread of one world shows of it.
 */
namespace UE::NetPhysics::Tests
{

/** A geometry collection a host spawned, valid for the life of the fixture. It is no body: it replicates through its own component and the recorder does not track it. */
struct FNetPhysCollectionId
{
	int32 Index = INDEX_NONE;

	bool IsValid() const
	{
		return Index != INDEX_NONE;
	}
};

struct FNetPhysCollectionParams
{
	/** Set on the collection's actor on every machine. */
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;
	/** Of the centre of the row of pieces. */
	FVector Location = FVector::ZeroVector;
	/** Cubes in a row along X, clustered under one root. */
	int32 NumPieces = 4;
	/** The edge of a piece, in cm. */
	float PieceSize = 50.0f;
	/** The strain a piece is released from its cluster at. */
	float DamageThreshold = 200000.0f;
	/** True: the first piece of the row is anchored, which holds the cluster where it is until that piece is released. */
	bool bAnchored = false;
	bool bEnableGravity = true;
	/** False: the collection's own replication is off on every machine, so what the server does to its copy stays on the server. */
	bool bReplicates = true;
};

/** A physics field applied to a collection for one physics step. */
enum class ENetPhysCollectionField : uint8
{
	/** Adds Vector to the linear velocity of every simulated part of the collection. */
	UniformVelocity,
	/** Adds a velocity of Magnitude away from Center to every simulated part. */
	RadialVelocity,
	/** Adds Vector scaled by a noise over space between 0 and 1, which repeats every NoiseSize, to the linear velocity of every simulated part. */
	NoiseVelocity,
	/** Every simulated part slower than Magnitude is put to sleep. */
	SleepingThreshold,
	/** Every simulated part slower than Magnitude is disabled: taken out of the simulation. */
	DisableThreshold,
};

struct FNetPhysCollectionField
{
	ENetPhysCollectionField Kind = ENetPhysCollectionField::UniformVelocity;
	FVector Vector = FVector::ZeroVector;
	FVector Center = FVector::ZeroVector;
	float Magnitude = 0.0f;
	float NoiseSize = 1000.0f;
};

/** One piece of a collection as the game thread of one world shows it. */
struct FNetPhysCollectionPiece
{
	/** Of the piece's centre of mass, in the world. */
	FTransform Transform = FTransform::Identity;
	/** True once the piece left the cluster it was built in, on its own or with others. */
	bool bReleased = false;
	/** True while a released piece takes part in the simulation, on its own or in a cluster a break left behind; false once it is disabled. */
	bool bActive = false;
	/** True while the piece is part of a cluster a break left behind. */
	bool bInInternalCluster = false;
	bool bSleeping = false;
};

/** A collection as the game thread of one world shows it. */
struct FNetPhysCollectionState
{
	bool bExists = false;
	bool bHasPhysicsState = false;
	bool bRootBroken = false;
	/** True while the unbroken cluster is simulated as one body. */
	bool bRootActive = false;
	bool bRootSleeping = false;
	/** Of the root of the cluster, in the world. */
	FTransform RootTransform = FTransform::Identity;
	TArray<FNetPhysCollectionPiece> Pieces;
	/** The break events the game thread of that world was told about the collection since it began play. */
	int32 NumBreakEvents = 0;

	int32 NumReleased() const
	{
		int32 Num = 0;
		for (int32 PieceIndex = 0; PieceIndex < Pieces.Num(); ++PieceIndex)
		{
			Num += Pieces[PieceIndex].bReleased ? 1 : 0;
		}
		return Num;
	}

	int32 NumActive() const
	{
		int32 Num = 0;
		for (int32 PieceIndex = 0; PieceIndex < Pieces.Num(); ++PieceIndex)
		{
			Num += Pieces[PieceIndex].bActive ? 1 : 0;
		}
		return Num;
	}

	int32 NumSleeping() const
	{
		int32 Num = 0;
		for (int32 PieceIndex = 0; PieceIndex < Pieces.Num(); ++PieceIndex)
		{
			Num += Pieces[PieceIndex].bSleeping ? 1 : 0;
		}
		return Num;
	}
};

/** The cluster a collection was built as, as the physics thread of one world has it between two ticks. */
struct FNetPhysCollectionPhysicsState
{
	/** False while the collection has no particles on the physics thread. */
	bool bValid = false;
	/** True while the cluster is out of the simulation: once the collection broke, or while it is a child of a cluster union. */
	bool bRootDisabled = false;
	/** The pairs of the collision detection the cluster's particle is part of. */
	int32 NumRootContacts = 0;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
