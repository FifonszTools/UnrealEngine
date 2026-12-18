// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Math/Vector.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Plain types of the host operations for game code around a body: a solver command the server sends to every machine,
 * code on the fixed physics tick of the game thread, and the events the game thread is told about a body.
 */
namespace UE::NetPhysics::Tests
{

/** How the server tells every machine about a command for a body. */
enum class ENetPhysCommandTransport : uint8
{
	/** A reliable multicast call. */
	Rpc,
	/** A replicated property with a notify, so a machine that joins later gets the last command when it gets the sender. */
	ReplicatedProperty,
};

struct FNetPhysBodyCommand
{
	/** The server frame every machine schedules the command on; INDEX_NONE: each machine runs it as an immediate command when it gets it. */
	int32 ServerFrame = INDEX_NONE;
	/** Added to the body's linear velocity by the command, in cm/s. */
	FVector VelocityChange = FVector::ZeroVector;
	/** An acceleration in cm/s^2 every machine gives the body for the one step of ServerFrame, through the body's own force call with a timestamp; needs a server frame. */
	FVector Force = FVector::ZeroVector;
	/** An angular acceleration in radians/s^2, given as Force is. */
	FVector Torque = FVector::ZeroVector;
	ENetPhysCommandTransport Transport = ENetPhysCommandTransport::Rpc;
};

/** One run of a command on the physics thread of one world. */
struct FNetPhysBodyCommandRun
{
	/** Which command of the fixture, from 0 in the order they were sent. */
	int32 CommandIndex = INDEX_NONE;
	int32 BodyIndex = INDEX_NONE;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
	/** Whether the world's own player had its tick offset when the world got the command; false on a world without one. */
	bool bHadTickOffset = false;
};

/** One fixed physics tick of game code on the game thread of one world. */
struct FNetPhysAsyncTickRow
{
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
};

/** The events the game thread of one world was told about a body since counting started. */
struct FNetPhysBodyEventCounts
{
	int32 NumHits = 0;
	int32 NumWakes = 0;
	int32 NumSleeps = 0;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
