// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestFrames.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the frame ratio specs share: a fixture whose clients step their physics slower than the server, and readings in a slower client's own frames. */
namespace UE::NetPhysics::Tests::FrameRatioRows
{

static constexpr int32 OwnerClient = 0;
static constexpr int32 ObserverClient = 1;
static constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
static constexpr int32 OwnerWorld = 1;
static constexpr int32 ObserverWorld = 2;

/** The handshake values of the fixture's baseline, in seconds. */
static constexpr float HandshakeIntervalSeconds = 0.1f;
static constexpr float BufferSeconds = 0.09f;

inline int32 Modulo(int32 Value, int32 Divisor)
{
	return ((Value % Divisor) + Divisor) % Divisor;
}

/** The ticks a client that ticks once per Ratio server frames holds its packets: the fixture's lag in server frames, rounded up to whole ticks of the client. */
inline int32 GetClientLagTicks(const FNetPhysFixture& Fixture, int32 Ratio)
{
	return FMath::DivideAndRoundUp(static_cast<int32>(Fixture.GetLagFrames()), FMath::Max(Ratio, 1));
}

/** Sets the fixture up with the owner and the observer at a frame ratio each, and gives a slower client its lag in its own ticks (checks Setup.*). */
inline bool SetUp(FNetPhysSpecBase& Spec, FNetPhysFixtureOptions Options, int32 OwnerRatio, int32 ObserverRatio)
{
	Options.ClientFrameRatios.Reset();
	Options.ClientFrameRatios.Add(OwnerRatio);
	Options.ClientFrameRatios.Add(ObserverRatio);
	FNetPhysFixture& Fixture = Spec.Fixture;
	if (!Fixture.SetUp(Spec, Options))
	{
		return false;
	}
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const int32 Ratio = Fixture.GetWorldFrameRatio(WorldIndex);
		if (Ratio > 1)
		{
			Fixture.SetLagFrames(WorldIndex, static_cast<uint32>(GetClientLagTicks(Fixture, Ratio)));
		}
	}
	return true;
}

/** How many server frames the handshake buffer is. */
inline int32 GetBufferFrames(const FNetPhysFixture& Fixture)
{
	return FMath::CeilToInt32(BufferSeconds / Fixture.GetStepSeconds());
}

/** Before the first fixture tick: the remainder modulo Ratio of the tick offset a client gets that ticks on the engine frames of Phase. The server answers the frame after a tick of the client released the question, with its own next frame plus the buffer, for a local frame the client multiplies by its ratio. */
inline int32 PredictOffsetRemainder(const FNetPhysFixture& Fixture, int32 Ratio, int32 Phase)
{
	return Modulo(Fixture.GetUpcomingServerFrame(ServerWorld) + Phase + 1 + GetBufferFrames(Fixture), Ratio);
}

/** Before the first fixture tick: has a slower client tick on the engine frames that give its tick offset the remainder Remainder modulo its ratio, so the server frames with that remainder start its local frames. */
inline void ChooseOffsetRemainder(FNetPhysFixture& Fixture, int32 ClientIndex, int32 Remainder)
{
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 Ratio = Fixture.GetWorldFrameRatio(WorldIndex);
	const int32 RemainderAtPhaseZero = PredictOffsetRemainder(Fixture, Ratio, 0);
	Fixture.SetTickCadencePhase(WorldIndex, Modulo(Remainder - RemainderAtPhaseZero, Ratio));
}

/** The remainder modulo its ratio of a client's tick offset: the server frames with this remainder start a local frame of the client. */
inline int32 GetOffsetRemainder(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	return Modulo(Fixture.GetTickOffset(WorldIndex), Fixture.GetWorldFrameRatio(WorldIndex));
}

/** How many of the server frames [FromServerFrame, ToServerFrame] a world has a row of: the ones that start one of its local frames, every one for a world that steps at the server's rate. */
inline int32 CountLocalFrameStarts(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame)
{
	if (Fixture.GetWorldFrameRatio(WorldIndex) <= 1)
	{
		return ToServerFrame - FromServerFrame + 1;
	}
	int32 NumStarts = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		NumStarts += Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerFrame)) == ServerFrame ? 1 : 0;
	}
	return NumStarts;
}

/** The farthest a world's first simulation moved a body from one of its local frames to the next over the server frames [FromServerFrame, ToServerFrame], in cm; OutNumSteps counts the pairs of rows compared. */
inline double MeasureMaxLocalStepCm(const FNetPhysFixture& Fixture, int32 WorldIndex, int32 BodyIndex, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumSteps)
{
	const int32 Ratio = Fixture.GetWorldFrameRatio(WorldIndex);
	const int32 FirstFrame = Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, FromServerFrame));
	double MaxStepCm = 0.0;
	OutNumSteps = 0;
	for (int32 ServerFrame = FirstFrame; ServerFrame + Ratio <= ToServerFrame; ServerFrame += Ratio)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (Fixture.GetRecorder().FindState(WorldIndex, BodyIndex, ServerFrame, ENetPhysPass::First, Row) && Fixture.GetRecorder().FindState(WorldIndex, BodyIndex, ServerFrame + Ratio, ENetPhysPass::First, NextRow))
		{
			MaxStepCm = FMath::Max(MaxStepCm, FVector::Dist(Row.Position, NextRow.Position));
			++OutNumSteps;
		}
	}
	return MaxStepCm;
}

/** The largest distance in cm between a client's and the server's position of a body over the client's last NumLocalFrames forward frames the server has simulated too; OutNumFramesCompared counts them. */
inline double MeasureErrorOnLastLocalFrames(const FNetPhysFixture& Fixture, int32 ClientIndex, int32 BodyIndex, int32 NumLocalFrames, int32& OutNumFramesCompared)
{
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 Ratio = Fixture.GetWorldFrameRatio(WorldIndex);
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, BodyIndex);
	return Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, BodyIndex, LastServerFrame - NumLocalFrames * Ratio + 1, LastServerFrame, ENetPhysPass::Last, OutNumFramesCompared);
}

} // namespace UE::NetPhysics::Tests::FrameRatioRows

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
