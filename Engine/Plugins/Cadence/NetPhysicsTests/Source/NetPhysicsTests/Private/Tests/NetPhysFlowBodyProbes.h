// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Math/NumericLimits.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysTestFixture.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Readings of recorded body rows that the movement, teleport and sleep cases share. */
namespace UE::NetPhysics::Tests::BodyProbes
{

/** The largest distance in cm between a client's and the server's position of a body over the newest NumFrames server frames both recorded; the largest double when they share none. */
inline double MeasureClientErrorNow(const FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 ClientIndex, int32 NumFrames = 5)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - NumFrames + 1, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

/** The newest row a world has of a body, as it believes it now; false without one. */
inline bool FindLatestState(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, FNetPhysStateRow& OutRow)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	return LatestServerFrame != INDEX_NONE && Recorder.FindState(WorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, OutRow);
}

/** The first server frame in [FromServerFrame, ToServerFrame] at which the world first simulated the body with X at or beyond ThresholdX; INDEX_NONE without one. */
inline int32 FindFirstFrameAtOrBeyondX(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, double ThresholdX, ENetPhysPass Pass = ENetPhysPass::First)
{
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Row.Position.X >= ThresholdX)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

/** How many server frames in [FromServerFrame, ToServerFrame] the world first simulated the body with X strictly inside (LowX, HighX): the rows of a move that was not one step. */
inline int32 CountFramesWithXBetween(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, double LowX, double HighX, ENetPhysPass Pass = ENetPhysPass::First)
{
	int32 NumFrames = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Row.Position.X > LowX && Row.Position.X < HighX)
		{
			++NumFrames;
		}
	}
	return NumFrames;
}

/** The first server frame in [FromServerFrame, ToServerFrame] at which the world has the body asleep (bSleeping) or awake (!bSleeping), as it believes it now; INDEX_NONE without one. */
inline int32 FindFirstFrameWithSleep(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, bool bSleeping, ENetPhysPass Pass = ENetPhysPass::Last)
{
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && Row.bSleeping == bSleeping)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

/** The largest distance in cm a world moved the body between two consecutive server frames in [FromServerFrame, ToServerFrame], in its first simulation of each. */
inline double MeasureMaxStepCm(const FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame)
{
	double MaxStepCm = 0.0;
	FNetPhysStateRow PreviousRow;
	bool bHasPreviousRow = false;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (!Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, Row))
		{
			bHasPreviousRow = false;
			continue;
		}
		if (bHasPreviousRow)
		{
			MaxStepCm = FMath::Max(MaxStepCm, FVector::Dist(Row.Position, PreviousRow.Position));
		}
		PreviousRow = Row;
		bHasPreviousRow = true;
	}
	return MaxStepCm;
}

/** The body's pose on the game thread of one world; false while the body does not exist there. */
inline bool GetBodyPose(FNetPhysFixture& Fixture, FNetPhysBodyId Body, int32 WorldIndex, FVector& OutLocation, FQuat& OutRotation)
{
	FNetPhysRenderedPose Pose;
	if (!Fixture.GetHost().GetRenderedPose(Body, WorldIndex, Pose))
	{
		return false;
	}
	OutLocation = Pose.Position;
	OutRotation = Pose.Rotation;
	return true;
}

/** The distance in cm past which a client corrects a Resimulation body by a resimulation: the project default the fixture runs on. */
inline double GetResimPositionThresholdCm()
{
	return FNetPhysPhysicsSettings().PhysicsPrediction.ResimulationSettings.ResimulationErrorPositionThreshold;
}

/** The resimulations a client world ran since NumBefore of them were counted. */
inline int32 CountResimsSince(const FNetPhysFixture& Fixture, int32 ClientIndex, int32 NumBefore)
{
	return Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(ClientIndex)) - NumBefore;
}

} // namespace UE::NetPhysics::Tests::BodyProbes

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
