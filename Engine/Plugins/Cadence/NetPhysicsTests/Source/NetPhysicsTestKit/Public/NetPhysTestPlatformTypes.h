// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Math/Vector.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Plain types of the host operations for a kinematic platform a body can ride: how it is driven and the path it follows,
 * and for a body the server puts somewhere else while every client does the same when it is told.
 */
namespace UE::NetPhysics::Tests
{

/** Who moves a platform, and by which clock. */
enum class ENetPhysPlatformDrive : uint8
{
	/** The physics thread of every machine sets the kinematic target of each step from the server frame of the step: the same pose on the same frame everywhere, resimulated steps included. */
	ServerFrame,
	/** The game thread of the server moves the platform every tick and its movement replicates: a client has it where the server had it a lag ago. */
	ReplicatedMover,
	/** The game thread of every machine moves the platform every tick to where the server's clock, as that machine knows it, says it is. Nothing of its movement replicates. */
	KeyframedFromServerTime,
	/** As ReplicatedMover, with every move on the server a teleport: the platform has no velocity there. */
	TeleportedEveryFrame,
};

/** A kinematic box and the path it follows from a server frame on. The path is one function of the time since that frame, whoever drives it. */
struct FNetPhysPlatformParams
{
	ENetPhysPlatformDrive Drive = ENetPhysPlatformDrive::ServerFrame;
	/** Of the platform's centre while it rests. */
	FVector Location = FVector::ZeroVector;
	/** Half the size of the box along each axis, in cm. */
	FVector HalfExtent = FVector(250.0, 250.0, 25.0);
	/** The platform swings from Location to Location + Travel and back once every TravelPeriodSeconds, at rest at both ends; zero: it does not travel. */
	FVector Travel = FVector::ZeroVector;
	float TravelPeriodSeconds = 4.0f;
	/** The motion, travel and turn, stops after this many periods; 0: it goes on. */
	int32 NumPeriods = 0;
	/** The platform turns about its vertical axis at this rate, reached evenly over the first second; 0: it does not turn. */
	float YawDegreesPerSecond = 0.0f;
	/** The server frame the motion starts on; until then the platform rests at Location. */
	int32 StartServerFrame = 0;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
