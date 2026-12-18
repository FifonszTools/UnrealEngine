// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "Templates/Function.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * What the Flow.ResimSafe and Flow.Life cases do with a fixture again and again: act in each world on the tick of one
 * server frame, make a client resimulate, and hold the two passes of a frame against each other.
 */
namespace UE::NetPhysics::Tests
{

/** The largest difference between the first and the last row a world recorded of a body, over the server frames it has rows of. */
struct FNetPhysPassDifference
{
	double PositionCm = 0.0;
	double VelocityCmPerSecond = 0.0;
	int32 NumFrames = 0;
	/** Frames of the range whose last row was recorded on a resimulated step. */
	int32 NumResimulatedFrames = 0;
};

class FNetPhysSafeScene
{
public:
	explicit FNetPhysSafeScene(FNetPhysFixture& InFixture)
		: Fixture(InFixture)
	{
	}

	FNetPhysSafeScene(const FNetPhysSafeScene&) = delete;
	FNetPhysSafeScene& operator=(const FNetPhysSafeScene&) = delete;

	/** Sets the fixture up with the bodies of Params and ticks until every world simulates them; BeforeBodies runs once the worlds exist. False when the fixture could not run the case. */
	bool SetUp(INetPhysChecks& Checks, const FNetPhysFixtureOptions& Options, TConstArrayView<FNetPhysBodyParams> Params, TArray<FNetPhysBodyId>& OutBodies, TFunctionRef<void(IHost&)> BeforeBodies)
	{
		if (!Fixture.SetUp(Checks, Options))
		{
			return false;
		}
		IHost& Host = Fixture.GetHost();
		BeforeBodies(Host);
		for (int32 ParamsIndex = 0; ParamsIndex < Params.Num(); ++ParamsIndex)
		{
			OutBodies.Add(Host.SpawnBody(Params[ParamsIndex]));
		}
		if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
		{
			return false;
		}
		return Fixture.TickPhysicsFrames(30);
	}

	/** A body that floats where it is put: no gravity, no damping. */
	static FNetPhysBodyParams MakeFloatingBodyParams(const FVector& Location)
	{
		FNetPhysBodyParams Params;
		Params.Location = Location;
		Params.bEnableGravity = false;
		Params.LinearDamping = 0.0f;
		return Params;
	}

	/** A server frame no world has simulated yet, LeadFrames after the frame the world furthest ahead simulates next. */
	int32 PickFutureServerFrame(int32 LeadFrames) const
	{
		int32 UpcomingServerFrame = 0;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			UpcomingServerFrame = FMath::Max(UpcomingServerFrame, Fixture.GetUpcomingServerFrame(WorldIndex));
		}
		return UpcomingServerFrame + LeadFrames;
	}

	/** Has Act run in one world right before the tick in which that world simulates ServerFrame, as game code of that world would on its game thread. */
	void At(int32 WorldIndex, int32 ServerFrame, TFunction<void()> Act)
	{
		Actions.Add({ WorldIndex, ServerFrame, MoveTemp(Act), false });
	}

	/** One engine frame at a time, running the actions that are due before each. */
	void Tick(int32 NumFrames = 1)
	{
		for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
			{
				FAction& Action = Actions[ActionIndex];
				if (!Action.bDone && Fixture.GetUpcomingServerFrame(Action.WorldIndex) >= Action.ServerFrame)
				{
					Action.bDone = true;
					NumActionsRunLate += Fixture.GetUpcomingServerFrame(Action.WorldIndex) > Action.ServerFrame ? 1 : 0;
					Action.Act();
				}
			}
			Fixture.TickFrames(1);
		}
	}

	/** Actions that ran, and of those the ones whose world was already past their frame. */
	int32 NumActionsDone() const
	{
		int32 NumDone = 0;
		for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
		{
			NumDone += Actions[ActionIndex].bDone ? 1 : 0;
		}
		return NumDone;
	}

	int32 GetNumActionsRunLate() const
	{
		return NumActionsRunLate;
	}

	/** Ticks until the world simulates ServerFrame next; false when it is past it or does not get there in 400 frames. */
	bool TickUntilUpcoming(int32 WorldIndex, int32 ServerFrame)
	{
		for (int32 FrameIndex = 0; FrameIndex < 400 && Fixture.GetUpcomingServerFrame(WorldIndex) < ServerFrame; ++FrameIndex)
		{
			Tick(1);
		}
		return Fixture.GetUpcomingServerFrame(WorldIndex) == ServerFrame;
	}

	/** Ticks until the server ran NumSteps more steps. */
	void TickServerSteps(int32 NumSteps)
	{
		TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + NumSteps);
	}

	/** Asks one client for a resimulation of the last Depth frames and ticks until it ran; false when none ran within 6 frames. */
	bool RunRequestedResim(FNetPhysBodyId Body, int32 ClientIndex, int32 Depth, FNetPhysResimRow& OutResim)
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const int32 NumResimsBefore = Recorder.NumResims(WorldIndex);
		Fixture.RequestResim(Body, ClientIndex, Depth);
		bool bRan = false;
		for (int32 FrameIndex = 0; FrameIndex < 6 && !bRan; ++FrameIndex)
		{
			Tick(1);
			bRan = Recorder.NumResims(WorldIndex) > NumResimsBefore && Recorder.GetResim(WorldIndex, NumResimsBefore).HeadLocalFrame != INDEX_NONE;
		}
		OutResim = Recorder.GetResim(WorldIndex, NumResimsBefore);
		return bRan;
	}

	FNetPhysPassDifference MeasurePassDifference(int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame) const
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		FNetPhysPassDifference Difference;
		for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow FirstRow;
			FNetPhysStateRow LastRow;
			if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, FirstRow) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, LastRow))
			{
				++Difference.NumFrames;
				Difference.NumResimulatedFrames += (FirstRow.Pass == 0 && LastRow.Pass > 0) ? 1 : 0;
				Difference.PositionCm = FMath::Max(Difference.PositionCm, FVector::Dist(FirstRow.Position, LastRow.Position));
				Difference.VelocityCmPerSecond = FMath::Max(Difference.VelocityCmPerSecond, FVector::Dist(FirstRow.LinearVelocity, LastRow.LinearVelocity));
			}
		}
		return Difference;
	}

	/** The change of a body's velocity between the rows of two server frames of one pass; false when a row is missing. */
	bool MeasureVelocityChange(int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, ENetPhysPass Pass, FVector& OutChange) const
	{
		FNetPhysStateRow FromRow;
		FNetPhysStateRow ToRow;
		if (!Fixture.GetRecorder().FindState(WorldIndex, Body.Index, FromServerFrame, Pass, FromRow) || !Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ToServerFrame, Pass, ToRow))
		{
			return false;
		}
		OutChange = ToRow.LinearVelocity - FromRow.LinearVelocity;
		return true;
	}

	/** The largest distance in cm between a client's first simulation of a frame and the server's, over [FromServerFrame, ToServerFrame]. */
	double MeasureErrorCm(int32 ClientIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumFrames) const
	{
		return Fixture.GetRecorder().MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Body.Index, FromServerFrame, ToServerFrame, ENetPhysPass::First, OutNumFrames);
	}

private:
	struct FAction
	{
		int32 WorldIndex = INDEX_NONE;
		int32 ServerFrame = 0;
		TFunction<void()> Act;
		bool bDone = false;
	};

	FNetPhysFixture& Fixture;
	TArray<FAction> Actions;
	int32 NumActionsRunLate = 0;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
