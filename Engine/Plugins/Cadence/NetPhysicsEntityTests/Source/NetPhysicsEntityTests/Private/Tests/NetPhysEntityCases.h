// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Math/NumericLimits.h"
#include "Math/Vector.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the Entity case files share: the fixture on the Entity host, bodies that never rest, and readings of the recorder. */
namespace UE::NetPhysics::Tests::EntityCases
{

static constexpr int32 OwnerClient = 0;
static constexpr int32 ObserverClient = 1;
static constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
static constexpr int32 OwnerWorld = 1;
static constexpr int32 ObserverWorld = 2;

/** Sets the fixture up on the Entity host; false when the fixture could not run the case. */
inline bool SetUpOnEntityHost(FNetPhysFixture& Fixture, INetPhysChecks& Checks, FNetPhysFixtureOptions Options)
{
	Options.Host = GetEntityHostName();
	return Fixture.SetUp(Checks, Options);
}

inline FNetPhysEntityHost& GetEntityHost(FNetPhysFixture& Fixture)
{
	return static_cast<FNetPhysEntityHost&>(Fixture.GetHost());
}

/** A body with gravity off and nothing to touch that keeps the velocity it is given: it never rests, so no machine puts it to sleep. */
inline FNetPhysBodyParams MakeDriftingBodyParams(const FVector& Location, const FVector& Velocity)
{
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = Location;
	BodyParams.LinearVelocity = Velocity;
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	return BodyParams;
}

/** Ticks until the clients are synced and have every body, then NumFrames server steps more. */
inline bool TickUntilReady(FNetPhysFixture& Fixture, int32 NumFrames)
{
	return Fixture.TickUntilSynced() && Fixture.TickUntilBodiesReplicated(240) && Fixture.TickPhysicsFrames(NumFrames);
}

/** One world's largest distance from the server's position of a body, at the same server frames, over the last NumFrames frames both recorded; a huge value without a frame in common. */
inline double MeasureErrorNow(const FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex, int32 NumFrames = 5)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, LatestServerFrame - NumFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

/** The newest state row of a body in one world; false when the world has none. */
inline bool GetLatestState(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	return LatestFrame != INDEX_NONE && Recorder.FindState(WorldIndex, Body.Index, LatestFrame, ENetPhysPass::Last, OutRow);
}

/** The newest server frame the server and one client both have a row of the body for; INDEX_NONE without one. */
inline int32 GetLatestCommonFrame(const FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 ClientWorldIndex)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ServerLatest = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	const int32 ClientLatest = Recorder.GetLatestServerFrame(ClientWorldIndex, Body.Index);
	return (ServerLatest == INDEX_NONE || ClientLatest == INDEX_NONE) ? INDEX_NONE : FMath::Min(ServerLatest, ClientLatest);
}

/** The distance between one world's and the server's linear velocity of a body at the newest server frame both recorded; a huge value without one. */
inline double MeasureVelocityErrorNow(const FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 Frame = GetLatestCommonFrame(Fixture, Body, WorldIndex);
	FNetPhysStateRow ServerRow;
	FNetPhysStateRow WorldRow;
	if (Frame == INDEX_NONE || !Recorder.FindState(ServerWorld, Body.Index, Frame, ENetPhysPass::Last, ServerRow) || !Recorder.FindState(WorldIndex, Body.Index, Frame, ENetPhysPass::Last, WorldRow))
	{
		return TNumericLimits<double>::Max();
	}
	return FVector::Dist(ServerRow.LinearVelocity, WorldRow.LinearVelocity);
}

/** Resimulations of one world whose first step is a server frame in [FromServerFrame, ToServerFrame]. */
inline int32 CountResimsStartingIn(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	int32 NumResims = 0;
	for (int32 ResimIndex = 0; ResimIndex < Recorder.NumResims(WorldIndex); ++ResimIndex)
	{
		const int32 StartFrame = Recorder.GetResim(WorldIndex, ResimIndex).StartServerFrame;
		NumResims += (StartFrame >= FromServerFrame && StartFrame <= ToServerFrame) ? 1 : 0;
	}
	return NumResims;
}

} // namespace UE::NetPhysics::Tests::EntityCases

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
