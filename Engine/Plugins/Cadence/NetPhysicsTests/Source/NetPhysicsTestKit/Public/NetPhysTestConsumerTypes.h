// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Engine/EngineTypes.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "Templates/Function.h"

class AActor;
class UClass;

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Plain types of the host operations for two engine consumers that replicate beside predicted bodies:
 * a cluster union with children added and removed at runtime, and a character on the character movement component.
 */
namespace UE::NetPhysics::Tests
{

struct FNetPhysClusterUnionParams
{
	/** Set on the union's actor on every machine. */
	EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;
	/** Of the union's own origin; a child keeps the place it has when it is added. */
	FVector Location = FVector::ZeroVector;
	/** True: a collision can strain a child out of the union on the server. */
	bool bEnableDamageFromCollision = false;
	/** How often the server considers the union for replication, per second. */
	float NetUpdateFrequency = 100.0f;
};

/** What a rigid particle is. */
enum class ENetPhysRigidState : uint8
{
	None,
	Dynamic,
	Sleeping,
	Kinematic,
	Static,
};

/** A child of a cluster union in one world: a body or a geometry collection of the host. */
struct FNetPhysClusterUnionChild
{
	/** The index of the body, or of the collection. */
	int32 Index = INDEX_NONE;
	/** Where the child is in the union's own space, as the game thread of that world has both: a body's component, a collection's root. */
	FTransform ChildToUnion = FTransform::Identity;
};

/** A cluster union as the game thread of one world shows it. */
struct FNetPhysClusterUnionState
{
	bool bExists = false;
	bool bHasPhysicsState = false;
	/** What the union's particle is on the game thread. */
	ENetPhysRigidState RigidState = ENetPhysRigidState::None;
	/** What the union's replicated rigid state holds: what the server last wrote, or what a client last received; None before the first. */
	ENetPhysRigidState ReplicatedRigidState = ENetPhysRigidState::None;
	FTransform Transform = FTransform::Identity;
	/** The children the physics thread has told the game thread of: bodies by body index, collections by collection index. */
	TArray<FNetPhysClusterUnionChild> Bodies;
	TArray<FNetPhysClusterUnionChild> Collections;
	/** Every child component the union counts, the ones still waiting for the physics thread included. */
	int32 NumChildComponents = 0;
	/** How often the game thread was told that a child joined the union, and that one left it, since the union began play. */
	int32 NumAddedEvents = 0;
	int32 NumRemovedEvents = 0;

	/** The place of a body among Bodies; INDEX_NONE when it is no child. */
	int32 FindBody(int32 BodyIndex) const
	{
		return FindIn(Bodies, BodyIndex);
	}

	/** The place of a collection among Collections; INDEX_NONE when it is no child. */
	int32 FindCollection(int32 CollectionIndex) const
	{
		return FindIn(Collections, CollectionIndex);
	}

private:
	static int32 FindIn(const TArray<FNetPhysClusterUnionChild>& Children, int32 Index)
	{
		for (int32 ChildIndex = 0; ChildIndex < Children.Num(); ++ChildIndex)
		{
			if (Children[ChildIndex].Index == Index)
			{
				return ChildIndex;
			}
		}
		return INDEX_NONE;
	}
};

/** The capsule of the host's character: the engine's default for a character. */
inline constexpr double CharacterCapsuleRadiusCm = 34.0;
inline constexpr double CharacterCapsuleHalfHeightCm = 88.0;

struct FNetPhysCharacterParams
{
	/** Of the capsule's centre. */
	FVector Location = FVector::ZeroVector;
	/** The client whose player possesses the character when it spawns. */
	int32 OwnerClient = 0;
	/** In cm/s. */
	float MaxWalkSpeed = 300.0f;
};

/** A character as the game thread of one world shows it. */
struct FNetPhysCharacterState
{
	bool bExists = false;
	bool bLocallyControlled = false;
	ENetRole LocalRole = ROLE_None;
	/** Of the capsule's centre. */
	FVector Location = FVector::ZeroVector;
	FVector Velocity = FVector::ZeroVector;
	bool bWalking = false;
	bool bFalling = false;
	/** True while the character stands on something. */
	bool bHasBase = false;
	/** The body the character stands on; INDEX_NONE without a base or on one that is no body of the host. */
	int32 BaseBodyIndex = INDEX_NONE;
};

/** What a character's movement component does to a body through its timestamped physics action: on the owner on its next step, on the server on the server frame of that step. */
enum class ENetPhysCharacterAction : uint8
{
	/** Vector is a change of velocity in cm/s. */
	AddLinearVelocity,
	/** Vector is an acceleration in cm/s^2 that acts for one physics step. */
	AddAcceleration,
	/** Vector is a force that acts at Position, a place in the world, for one physics step. */
	AddForceAtPosition,
};

struct FNetPhysCharacterAction
{
	ENetPhysCharacterAction Kind = ENetPhysCharacterAction::AddLinearVelocity;
	FVector Vector = FVector::ZeroVector;
	FVector Position = FVector::ZeroVector;
};

/** A body that is an actor of a class another test module brings: an engine consumer the kit does not depend on. */
struct FNetPhysActorBodyParams
{
	/** Spawned on the server and replicated as the class says; its root has to be a primitive component, whose physics object is the body in every world. */
	UClass* ActorClass = nullptr;
	FVector Location = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	/** The client whose player possesses the actor when it is a pawn; INDEX_NONE: nobody does. */
	int32 OwnerClient = INDEX_NONE;
	/** Called with the server's actor before it finishes spawning. */
	TFunction<void(AActor&)> Prepare;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
