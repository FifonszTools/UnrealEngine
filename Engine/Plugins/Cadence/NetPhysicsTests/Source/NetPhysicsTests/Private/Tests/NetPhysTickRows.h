// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "GameFramework/PlayerController.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestFrames.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Readings of the fixture's frame rows shared by the tick offset cases: the lead of a client over the server, its tick offset and the steps a world ran per frame. */
namespace UE::NetPhysics::Tests::TickRows
{

/** How far the client is ahead of the server now, in server frames. */
inline int32 GetLead(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	return Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(ClientIndex)) - Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
}

/** The lead the server steers the client to: the frames a packet of the client is held back, one frame for the server ticking first, and the server's buffer for it. */
inline int32 GetTargetLead(const FNetPhysFixture& Fixture, int32 ClientIndex, int32 UplinkLagFrames, float DefaultBufferSeconds)
{
	const APlayerController* ServerController = Fixture.GetServerPlayerController(ClientIndex);
	const float BufferMilliseconds = ServerController ? ServerController->GetTickOffsetBufferTime() : DefaultBufferSeconds * 1000.0f;
	return UplinkLagFrames + 1 + FMath::CeilToInt32((BufferMilliseconds * 0.001f) / Fixture.GetStepSeconds());
}

/** Fixture ticks in [FromEngineFrame, ToEngineFrame] after which the client's tick offset differed from the tick before, or was unassigned. */
inline int32 CountOffsetChanges(const FNetPhysFixture& Fixture, int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame)
{
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	int32 NumChanges = 0;
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(ClientWorld, EngineFrame);
		if (Row < 1)
		{
			continue;
		}
		const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(ClientWorld, Row);
		const FNetPhysGameThreadFrame Previous = Frames.GetGameThreadFrame(ClientWorld, Row - 1);
		NumChanges += (Frame.TickOffset != Previous.TickOffset || !Frame.bTickOffsetAssigned) ? 1 : 0;
	}
	return NumChanges;
}

/** The smallest and largest lead of the client over the server, in server frames, over the fixture ticks [FromEngineFrame, ToEngineFrame]. */
inline void MeasureLead(const FNetPhysFixture& Fixture, int32 ClientIndex, int32 FromEngineFrame, int32 ToEngineFrame, int32& OutMinLead, int32& OutMaxLead)
{
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	OutMinLead = MAX_int32;
	OutMaxLead = MIN_int32;
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 ClientRow = Frames.FindGameThreadRow(ClientWorld, EngineFrame);
		const int32 ServerRow = Frames.FindGameThreadRow(FNetPhysFixture::ServerWorldIndex, EngineFrame);
		if (ClientRow == INDEX_NONE || ServerRow == INDEX_NONE)
		{
			continue;
		}
		const FNetPhysGameThreadFrame Client = Frames.GetGameThreadFrame(ClientWorld, ClientRow);
		const FNetPhysGameThreadFrame Server = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, ServerRow);
		const int32 Lead = Client.SolverFrame + Client.TickOffset - Server.SolverFrame;
		OutMinLead = FMath::Min(OutMinLead, Lead);
		OutMaxLead = FMath::Max(OutMaxLead, Lead);
	}
}

/** The smallest and largest delta time scale of one world's scene over the fixture ticks [FromEngineFrame, ToEngineFrame]. */
inline void MeasureScale(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame, float& OutMinScale, float& OutMaxScale)
{
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	OutMinScale = TNumericLimits<float>::Max();
	OutMaxScale = TNumericLimits<float>::Lowest();
	for (int32 EngineFrame = FromEngineFrame; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		const int32 Row = Frames.FindGameThreadRow(WorldIndex, EngineFrame);
		if (Row == INDEX_NONE)
		{
			continue;
		}
		const float Scale = Frames.GetGameThreadFrame(WorldIndex, Row).DeltaTimeScale;
		OutMinScale = FMath::Min(OutMinScale, Scale);
		OutMaxScale = FMath::Max(OutMaxScale, Scale);
	}
}

/** The physics steps one world's solver ran in the fixture tick EngineFrame; 0 for a tick the world has no row before. */
inline int32 GetStepsInFrame(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 EngineFrame)
{
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 Row = Frames.FindGameThreadRow(WorldIndex, EngineFrame);
	return Row < 1 ? 0 : Frames.GetGameThreadFrame(WorldIndex, Row).SolverFrame - Frames.GetGameThreadFrame(WorldIndex, Row - 1).SolverFrame;
}

/** The most physics steps one world ran in one fixture tick over the ticks (FromEngineFrame, ToEngineFrame]. */
inline int32 MeasureMaxStepsPerFrame(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 FromEngineFrame, int32 ToEngineFrame)
{
	int32 MaxSteps = 0;
	for (int32 EngineFrame = FromEngineFrame + 1; EngineFrame <= ToEngineFrame; ++EngineFrame)
	{
		MaxSteps = FMath::Max(MaxSteps, GetStepsInFrame(Fixture, WorldIndex, EngineFrame));
	}
	return MaxSteps;
}

/** Ticks until the lead of the client is within Tolerance of its target; returns the frames it took, INDEX_NONE after MaxFrames. */
inline int32 TickUntilLeadIsOnTarget(FNetPhysFixture& Fixture, int32 ClientIndex, int32 UplinkLagFrames, float DefaultBufferSeconds, int32 Tolerance, int32 MaxFrames)
{
	const int32 StartFrame = Fixture.GetEngineFrame();
	const bool bOnTarget = Fixture.TickUntil([&Fixture, ClientIndex, UplinkLagFrames, DefaultBufferSeconds, Tolerance]()
	{
		return FMath::Abs(GetLead(Fixture, ClientIndex) - GetTargetLead(Fixture, ClientIndex, UplinkLagFrames, DefaultBufferSeconds)) <= Tolerance;
	}, MaxFrames);
	return bOnTarget ? Fixture.GetEngineFrame() - StartFrame : INDEX_NONE;
}

/** NumFrames engine frames in which one world ticks only on the last, with all of their time at once: a hitch of that world. */
inline void TickHitch(FNetPhysFixture& Fixture, int32 HitchWorld, int32 NumFrames)
{
	const float FrameSeconds = Fixture.GetFrameSeconds(HitchWorld);
	Fixture.SetTickCadence(HitchWorld, 0, 1);
	Fixture.TickFrames(NumFrames - 1);
	Fixture.SetTickCadence(HitchWorld, 1, 1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds * static_cast<float>(NumFrames));
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds);
}

/** Feeds the lead and the scale of a client over the fixture ticks from FromEngineFrame on into Hash, with frames relative to the first row. */
inline void AddClientRowsToHash(const FNetPhysFixture& Fixture, FNetPhysRecorderHash& Hash, int32 ClientIndex, int32 FromEngineFrame)
{
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 FirstClientRow = Frames.FindGameThreadRow(ClientWorld, FromEngineFrame);
	const int32 FirstServerRow = Frames.FindGameThreadRow(FNetPhysFixture::ServerWorldIndex, FromEngineFrame);
	if (FirstClientRow == INDEX_NONE || FirstServerRow == INDEX_NONE)
	{
		return;
	}
	const FNetPhysGameThreadFrame FirstClient = Frames.GetGameThreadFrame(ClientWorld, FirstClientRow);
	const FNetPhysGameThreadFrame FirstServer = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, FirstServerRow);
	const int32 NumRows = Frames.NumGameThreadFrames(ClientWorld) - FirstClientRow;
	for (int32 Index = 0; Index < NumRows; ++Index)
	{
		const FNetPhysGameThreadFrame Client = Frames.GetGameThreadFrame(ClientWorld, FirstClientRow + Index);
		const FNetPhysGameThreadFrame Server = Frames.GetGameThreadFrame(FNetPhysFixture::ServerWorldIndex, FirstServerRow + Index);
		Hash.Add(Client.EngineFrame - FirstClient.EngineFrame);
		Hash.Add(Client.SolverFrame - FirstClient.SolverFrame);
		Hash.Add(Server.SolverFrame - FirstServer.SolverFrame);
		Hash.Add(Client.SolverFrame + Client.TickOffset - Server.SolverFrame);
		Hash.Add(static_cast<double>(Client.DeltaTimeScale));
	}
}

} // namespace UE::NetPhysics::Tests::TickRows

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
