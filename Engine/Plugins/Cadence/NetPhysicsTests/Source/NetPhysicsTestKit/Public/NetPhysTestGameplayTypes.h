// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Math/Vector.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Plain types of the host operations for gameplay built on a pawn's actions and on the server frame: what an action does
 * to other bodies, a force volume, and an impulse a client sends the server with the frame it applied it on.
 */
namespace UE::NetPhysics::Tests
{

/** What the actions of one tag of a pawn do on a machine, on top of what the pawn's action handler does with them. */
enum class ENetPhysActionEffect : uint8
{
	/** Pushes every body of BodyIndices away from a centre: Strength cm/s at the centre, falling in a straight line to none at Radius. */
	Blast,
	/** The pawn takes hold of the first body of BodyIndices: its state says so from that step on, and while it does every step puts the body at Offset from the pawn's centre with the pawn's velocity. */
	Grab,
	/** The pawn lets go of the body it holds and gives it Velocity on top of its own. */
	Throw,
};

struct FNetPhysActionEffect
{
	int32 Tag = 0;
	ENetPhysActionEffect Kind = ENetPhysActionEffect::Blast;
	TArray<int32> BodyIndices;
	/** Of a blast. */
	FVector Center = FVector::ZeroVector;
	/** A valid index: the blast is centred where that body is on the step of the action. */
	int32 CenterBodyIndex = INDEX_NONE;
	float Radius = 0.0f;
	float Strength = 0.0f;
	/** Of a grab. */
	FVector Offset = FVector::ZeroVector;
	/** Of a throw, in cm/s. */
	FVector Velocity = FVector::ZeroVector;
};

/** A box that pushes every simulated body whose centre is inside it. It is a function of the server frame alone: the same in every world on the same frame, resimulated steps included, with nothing networked. */
struct FNetPhysForceVolumeParams
{
	FVector Center = FVector::ZeroVector;
	FVector HalfExtent = FVector(100.0);
	/** In cm/s^2. */
	FVector Acceleration = FVector::ZeroVector;
	/** The volume does nothing before this server frame. */
	int32 StartServerFrame = 0;
	/** Above 0: the volume pushes on the first OnFrames of every PeriodFrames server frames and not on the others. */
	int32 PeriodFrames = 0;
	int32 OnFrames = 0;
	/** Above 0: the centre swings from Center to Center + Travel and back once every TravelPeriodFrames server frames. */
	int32 TravelPeriodFrames = 0;
	FVector Travel = FVector::ZeroVector;
};

/** One run of an impulse a client asked for, on the physics thread of that client or of the server. */
struct FNetPhysClientImpulseRun
{
	/** Which impulse of the fixture, from 0 in the order they were sent. */
	int32 ImpulseIndex = INDEX_NONE;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	/** The server frame the run was scheduled for. */
	int32 NamedServerFrame = 0;
	bool bIsResim = false;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
