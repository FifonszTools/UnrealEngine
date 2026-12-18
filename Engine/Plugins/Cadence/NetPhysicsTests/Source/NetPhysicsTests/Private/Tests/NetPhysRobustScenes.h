// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/NumericLimits.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestScenario.h"
#include "Templates/Function.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * What the robustness cases share: the two scenes every sweep runs (a pawn holds a direction and releases; a pawn pushes a box),
 * and a pacer that ticks the worlds of a fixture on one timeline with seeded frame times, send delays and losses.
 */
namespace UE::NetPhysics::Tests::RobustScenes
{

inline constexpr int32 OwnerClient = 0;
inline constexpr int32 ObserverClient = 1;
inline constexpr int32 NumSettleFrames = 30;
/** The centre of a 100 cm cube dropped from 1 cm above a floor at height 0. */
inline constexpr double RestZ = 51.0;
/** The bodies of the robustness scenes are in Resimulation and at rest when a scene ends. */
inline constexpr double ConvergedCm = RestRule::RestCm;
inline constexpr int32 NumConvergedFrames = 10;

/** How long the frames of the server and of the clients are; the ranges are those of the frame-time modes of the Cadence test worlds. */
enum class EFrameTimes : uint8
{
	/** Every world one physics step per frame. */
	Fixed,
	/** Every world draws 11 to 25 ms of its own. */
	VariableIndependent,
	/** The server draws 16 to 33 ms, each client 2 to 5 ms. */
	VariableFast,
	/** The server draws 16 to 33 ms, each client 50 to 100 ms. */
	VariableSlow,
	/** VariableIndependent with every 90th frame of each client 400 ms long. */
	HitchClient,
	/** VariableIndependent with every 90th frame of the server 400 ms long. */
	HitchServer,
	/** The server draws 16 to 33 ms, each client's frames are 120 ms. */
	ConstantSlow,
};

inline const TCHAR* GetName(EFrameTimes FrameTimes)
{
	switch (FrameTimes)
	{
	case EFrameTimes::VariableIndependent: return TEXT("VariableIndependent");
	case EFrameTimes::VariableFast: return TEXT("VariableFast");
	case EFrameTimes::VariableSlow: return TEXT("VariableSlow");
	case EFrameTimes::HitchClient: return TEXT("HitchClient");
	case EFrameTimes::HitchServer: return TEXT("HitchServer");
	case EFrameTimes::ConstantSlow: return TEXT("ConstantSlow");
	default: return TEXT("Fixed");
	}
}

/** The network and the frame times of one run. */
struct FNetConditions
{
	/** How long each side holds back what it sends, in physics steps of time. */
	int32 LagFrames = 3;
	/** The share of each world's ticks whose packets are all lost, in percent. */
	int32 LossPercent = 0;
	/** True: each tick's packets are held back for the lag plus a seeded draw of up to two steps of time, never under one tick. */
	bool bJitter = false;
	EFrameTimes FrameTimes = EFrameTimes::Fixed;

	bool IsDefaultTicking() const
	{
		return FrameTimes == EFrameTimes::Fixed && LossPercent == 0 && !bJitter;
	}
};

/** Ticks the worlds of a fixture on one timeline: a world ticks when its drawn frame ends, alone in a fixture frame unless another world's frame ends at the same instant. */
class FPacer
{
public:
	FPacer(FNetPhysFixture& InFixture, const FNetConditions& InConditions)
		: Fixture(InFixture)
		, Conditions(InConditions)
		, StepSeconds(InFixture.GetStepSeconds())
	{
		Clocks.SetNum(Fixture.NumWorlds());
		for (int32 WorldIndex = 0; WorldIndex < Clocks.Num(); ++WorldIndex)
		{
			FWorldClock& Clock = Clocks[WorldIndex];
			Clock.FrameStream.Initialize(GetFrameSeed(WorldIndex));
			Clock.NetStream.Initialize(9001 + WorldIndex);
			const float MeanSeconds = GetMeanFrameSeconds(WorldIndex);
			Clock.DelayTicks = Conditions.LagFrames > 0 ? FMath::Max(1, FMath::RoundToInt32(static_cast<float>(Conditions.LagFrames) * StepSeconds / MeanSeconds)) : 0;
			Clock.JitterTicks = FMath::Max(1, FMath::RoundToInt32(2.0f * StepSeconds / MeanSeconds));
			Clock.NextSeconds = DrawFrameSeconds(WorldIndex);
		}
	}

	/** Ticks until the server's clock is NumSteps physics steps of time further; through the scenario when one is given, so its phase is sampled. */
	void TickSteps(int32 NumSteps, FNetPhysScenario* Scenario = nullptr)
	{
		if (Clocks.Num() == 0)
		{
			return;
		}
		const double TargetSeconds = Clocks[0].Seconds + static_cast<double>(NumSteps) * static_cast<double>(StepSeconds);
		while (Clocks[0].Seconds < TargetSeconds - 1.0e-6)
		{
			TickNextEvent(Scenario);
		}
	}

	/** Puts every world back to one tick of a step per fixture frame, the fixture's lag and no loss. */
	void Restore()
	{
		for (int32 WorldIndex = 0; WorldIndex < Clocks.Num(); ++WorldIndex)
		{
			Fixture.SetTickCadence(WorldIndex, 1, 1);
			Fixture.SetFrameSeconds(WorldIndex, StepSeconds);
			Fixture.SetLagFrames(WorldIndex, Fixture.GetLagFrames());
			Fixture.SetDropPackets(WorldIndex, false);
		}
	}

	int32 GetNumTicks(int32 WorldIndex) const
	{
		return Clocks.IsValidIndex(WorldIndex) ? Clocks[WorldIndex].NumTicks : 0;
	}

	int32 GetNumDroppedTicks(int32 WorldIndex) const
	{
		return Clocks.IsValidIndex(WorldIndex) ? Clocks[WorldIndex].NumDroppedTicks : 0;
	}

	/** How many of its own ticks a world holds back what it sends for the lag of the conditions. */
	int32 GetDelayTicks(int32 WorldIndex) const
	{
		return Clocks.IsValidIndex(WorldIndex) ? Clocks[WorldIndex].DelayTicks : 0;
	}

private:
	struct FWorldClock
	{
		FRandomStream FrameStream;
		FRandomStream NetStream;
		/** The time the world has ticked through. */
		double Seconds = 0.0;
		float NextSeconds = 0.0f;
		int32 NumDraws = 0;
		int32 NumTicks = 0;
		int32 NumDroppedTicks = 0;
		int32 DelayTicks = 0;
		int32 JitterTicks = 1;
	};

	static int32 GetFrameSeed(int32 WorldIndex)
	{
		/** The seeds of the Cadence test worlds for server, client and observer. */
		static constexpr int32 Seeds[] = { 1337, 4242, 7777 };
		return WorldIndex < static_cast<int32>(UE_ARRAY_COUNT(Seeds)) ? Seeds[WorldIndex] : 7777 + 1000 * WorldIndex;
	}

	float GetMeanFrameSeconds(int32 WorldIndex) const
	{
		const bool bServer = WorldIndex == FNetPhysFixture::ServerWorldIndex;
		switch (Conditions.FrameTimes)
		{
		case EFrameTimes::VariableIndependent:
		case EFrameTimes::HitchClient:
		case EFrameTimes::HitchServer: return 0.018f;
		case EFrameTimes::VariableFast: return bServer ? 0.0245f : 0.0035f;
		case EFrameTimes::VariableSlow: return bServer ? 0.0245f : 0.075f;
		case EFrameTimes::ConstantSlow: return bServer ? 0.0245f : 0.12f;
		default: return StepSeconds;
		}
	}

	float DrawFrameSeconds(int32 WorldIndex)
	{
		FWorldClock& Clock = Clocks[WorldIndex];
		const bool bServer = WorldIndex == FNetPhysFixture::ServerWorldIndex;
		++Clock.NumDraws;
		switch (Conditions.FrameTimes)
		{
		case EFrameTimes::VariableIndependent: return Clock.FrameStream.FRandRange(0.011f, 0.025f);
		case EFrameTimes::HitchClient:
		case EFrameTimes::HitchServer:
		{
			const float Drawn = Clock.FrameStream.FRandRange(0.011f, 0.025f);
			const bool bHitchSide = bServer == (Conditions.FrameTimes == EFrameTimes::HitchServer);
			return (bHitchSide && Clock.NumDraws % 90 == 0) ? 0.4f : Drawn;
		}
		case EFrameTimes::VariableFast: return bServer ? Clock.FrameStream.FRandRange(0.016f, 0.033f) : Clock.FrameStream.FRandRange(0.002f, 0.005f);
		case EFrameTimes::VariableSlow: return bServer ? Clock.FrameStream.FRandRange(0.016f, 0.033f) : Clock.FrameStream.FRandRange(0.05f, 0.10f);
		case EFrameTimes::ConstantSlow: return bServer ? Clock.FrameStream.FRandRange(0.016f, 0.033f) : 0.12f;
		default: return StepSeconds;
		}
	}

	void TickNextEvent(FNetPhysScenario* Scenario)
	{
		double EventSeconds = TNumericLimits<double>::Max();
		for (int32 WorldIndex = 0; WorldIndex < Clocks.Num(); ++WorldIndex)
		{
			EventSeconds = FMath::Min(EventSeconds, Clocks[WorldIndex].Seconds + static_cast<double>(Clocks[WorldIndex].NextSeconds));
		}
		const bool bDefaultTicking = Conditions.IsDefaultTicking();
		TArray<bool, TInlineAllocator<8>> Ticking;
		for (int32 WorldIndex = 0; WorldIndex < Clocks.Num(); ++WorldIndex)
		{
			FWorldClock& Clock = Clocks[WorldIndex];
			const bool bTicks = Clock.Seconds + static_cast<double>(Clock.NextSeconds) <= EventSeconds + 1.0e-9;
			Ticking.Add(bTicks);
			if (bDefaultTicking)
			{
				continue;
			}
			Fixture.SetTickCadence(WorldIndex, bTicks ? 1 : 0, 1);
			if (!bTicks)
			{
				continue;
			}
			Fixture.SetFrameSeconds(WorldIndex, Clock.NextSeconds);
			if (Conditions.bJitter)
			{
				/** A delay of no tick at all would send a packet past the ones still held: packets out of order, which this lag emulation is not meant to make. */
				Fixture.SetLagFrames(WorldIndex, static_cast<uint32>(FMath::Max(1, Clock.DelayTicks + Clock.NetStream.RandRange(0, Clock.JitterTicks))));
			}
			else
			{
				Fixture.SetLagFrames(WorldIndex, static_cast<uint32>(Clock.DelayTicks));
			}
			if (Conditions.LossPercent > 0)
			{
				const bool bDrop = Clock.NetStream.FRand() * 100.0f < static_cast<float>(Conditions.LossPercent);
				Fixture.SetDropPackets(WorldIndex, bDrop);
				Clock.NumDroppedTicks += bDrop ? 1 : 0;
			}
		}
		if (Scenario != nullptr)
		{
			Scenario->Tick(1);
		}
		else
		{
			Fixture.TickFrames(1);
		}
		for (int32 WorldIndex = 0; WorldIndex < Clocks.Num(); ++WorldIndex)
		{
			if (Ticking[WorldIndex])
			{
				FWorldClock& Clock = Clocks[WorldIndex];
				Clock.Seconds += static_cast<double>(Clock.NextSeconds);
				++Clock.NumTicks;
				Clock.NextSeconds = DrawFrameSeconds(WorldIndex);
			}
		}
	}

	FNetPhysFixture& Fixture;
	FNetConditions Conditions;
	float StepSeconds = 1.0f / 30.0f;
	TArray<FWorldClock, TInlineAllocator<8>> Clocks;
};

/** How one run of a scene is set up and judged. */
struct FSceneOptions
{
	FNetPhysFixtureOptions Fixture;
	FNetConditions Conditions;
	ENetPhysPawnModel Model = ENetPhysPawnModel::Legacy;
	/** The path the oracle's rows of the run carry: the case's path and the name of the cell. */
	FString RowPath;
	/** Not empty: the id the oracle's convergence check of the run is reported under. */
	FString ConvergedCheckId;
	/** Steps of time ticked under the conditions before the script starts, so the tick offset has followed them. */
	int32 NumWarmUpSteps = 90;
	/** Above 0: the judged body is moved this far aside on its owner halfway through the steady phase, a divergence the owner has to correct. */
	double OwnerDisplacementCm = 0.0;
	int32 NumTailSteps = 90;
};

/** What one run of a scene measured. */
struct FSceneResult
{
	/** The fixture, the bodies and the owner's control were there. */
	bool bSetUp = false;
	/** How far the server moved the body the scene is about along the input: the pawn of the hold, the box of the push. */
	double ServerTravelCm = 0.0;
	/** The farthest a tracked body is from the server's on a client over the last server frames, and whether every one of those frames was there on every client. */
	double WorstRestCm = 0.0;
	bool bAllFramesCompared = false;
	bool bConverged = false;
	/** What WorstRestCm was held to: the rest rule, or the correction threshold where a client ran a tracked body in a fallback, which corrects by its measured ping. */
	double RestBoundCm = ConvergedCm;
	/** Indexed by client. */
	int32 NumResims[2] = { 0, 0 };
	int32 MaxResimDepth[2] = { 0, 0 };
	double MaxFirstBeliefCm[2] = { 0.0, 0.0 };
	double MaxHeadCorrectionCm[2] = { 0.0, 0.0 };
	int32 MinLead[2] = { 0, 0 };
	int32 MaxLead[2] = { 0, 0 };
	/** Indexed by world. */
	int32 NumTicks[3] = { 0, 0, 0 };
	int32 NumDroppedTicks[3] = { 0, 0, 0 };
	int32 ScriptStartFrame = 0;
	uint64 Hash = 0;
	int32 NumHashedRows = 0;
	/** The hash of the server's rows alone: what repeats when a client corrects by its measured ping. */
	uint64 ServerHash = 0;
	int32 NumServerHashedRows = 0;
	/** What the clients' statuses of the tracked bodies read over the script: one bit per effective mode and per fallback reason seen on either client. */
	uint32 ClientEffectiveModesSeen = 0;
	uint32 ClientFallbackReasonsSeen = 0;

	/** False when a client ran a body in a fallback over the script: such a body is corrected by the measured ping and its client rows do not repeat. */
	bool DoClientRowsRepeat() const
	{
		return (ClientFallbackReasonsSeen & ~(1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None))) == 0;
	}
};

namespace Private
{
	inline bool FinishSetUp(FNetPhysFixture& Fixture, INetPhysChecks& Checks, FNetPhysBodyId Pawn)
	{
		if (!Checks.Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn of the scene")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
		{
			return false;
		}
		const bool bControlled = Fixture.GetHost().IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([&Fixture, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 240);
		if (!Checks.Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 240 engine frames")))
		{
			return false;
		}
		return Fixture.TickPhysicsFrames(NumSettleFrames);
	}

	/** Reads the oracle's phases and the recorder into the result once the script has run. */
	inline void Measure(FNetPhysFixture& Fixture, FNetPhysScenario& Scenario, const FPacer& Pacer, const FSceneOptions& Options, TConstArrayView<FNetPhysBodyId> Bodies, TConstArrayView<const TCHAR*> Labels, FSceneResult& Result)
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		Result.bAllFramesCompared = Bodies.Num() > 0;
		for (int32 ClientIndex = 0; ClientIndex < 2 && ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			bool bHasLead = false;
			for (const TCHAR* Phase : { TEXT("press"), TEXT("steady"), TEXT("release"), TEXT("tail") })
			{
				FNetPhysScenarioReport Report;
				if (Scenario.GetReport(Phase, ClientIndex, Report))
				{
					Result.NumResims[ClientIndex] += Report.NumResims;
					Result.MaxResimDepth[ClientIndex] = FMath::Max(Result.MaxResimDepth[ClientIndex], Report.MaxResimDepth);
					Result.MinLead[ClientIndex] = bHasLead ? FMath::Min(Result.MinLead[ClientIndex], Report.MinLead) : Report.MinLead;
					Result.MaxLead[ClientIndex] = bHasLead ? FMath::Max(Result.MaxLead[ClientIndex], Report.MaxLead) : Report.MaxLead;
					bHasLead = true;
				}
				for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
				{
					Result.MaxFirstBeliefCm[ClientIndex] = FMath::Max(Result.MaxFirstBeliefCm[ClientIndex], Scenario.GetMeasure(Phase, Labels[BodyIndex], ClientIndex, ENetPhysScenarioMeasure::FirstBeliefError));
					Result.MaxHeadCorrectionCm[ClientIndex] = FMath::Max(Result.MaxHeadCorrectionCm[ClientIndex], Scenario.GetMeasure(Phase, Labels[BodyIndex], ClientIndex, ENetPhysScenarioMeasure::HeadCorrection));
				}
			}
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bodies[BodyIndex].Index);
				int32 NumFramesCompared = 0;
				const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Bodies[BodyIndex].Index, LastServerFrame - NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumFramesCompared);
				Result.bAllFramesCompared &= NumFramesCompared == FrameRatioRows::CountLocalFrameStarts(Fixture, FNetPhysFixture::GetClientWorldIndex(ClientIndex), LastServerFrame - NumConvergedFrames + 1, LastServerFrame);
				Result.WorstRestCm = FMath::Max(Result.WorstRestCm, ErrorCm);
			}
		}
		for (int32 ClientIndex = 0; ClientIndex < 2 && ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Bodies[BodyIndex], ClientIndex);
				Result.ClientEffectiveModesSeen |= Summary.EffectiveModesSeen;
				Result.ClientFallbackReasonsSeen |= Summary.FallbackReasonsSeen;
			}
		}
		Result.RestBoundCm = Result.DoClientRowsRepeat() ? ConvergedCm : RestRule::ThresholdCm;
		Result.bConverged = Result.bAllFramesCompared && Result.WorstRestCm <= Result.RestBoundCm;
		if (!Options.ConvergedCheckId.IsEmpty())
		{
			Scenario.CheckConverged(*Options.ConvergedCheckId, Result.RestBoundCm, NumConvergedFrames);
		}
		for (int32 WorldIndex = 0; WorldIndex < 3 && WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Result.NumTicks[WorldIndex] = Pacer.GetNumTicks(WorldIndex);
			Result.NumDroppedTicks[WorldIndex] = Pacer.GetNumDroppedTicks(WorldIndex);
		}
		FNetPhysRecorderHash Hash;
		Recorder.AddRowsToHash(Hash, Result.ScriptStartFrame);
		Result.Hash = Hash.GetValue();
		Result.NumHashedRows = Hash.GetNumRows();
		TArray<int32> BodyIndices;
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			BodyIndices.Add(Bodies[BodyIndex].Index);
		}
		FNetPhysRecorderHash ServerHash;
		Recorder.AddRowsToHash(ServerHash, Result.ScriptStartFrame, BodyIndices);
		Result.ServerHash = ServerHash.GetValue();
		Result.NumServerHashedRows = ServerHash.GetNumRows();
	}

	/** The phases press, steady, release and tail of a drive, in steps of time, with the pawn's input held through the first two. */
	inline void RunDrivePhases(FNetPhysFixture& Fixture, FNetPhysScenario& Scenario, FPacer& Pacer, const FSceneOptions& Options, FNetPhysBodyId Pawn, FNetPhysBodyId DisplacedBody, double MoveInput)
	{
		IHost& Host = Fixture.GetHost();
		Fixture.ResetStatusSummaries();
		Scenario.BeginPhase(TEXT("press"));
		Host.SetPawnMoveInput(Pawn, FVector2D(MoveInput, 0.0));
		Pacer.TickSteps(30, &Scenario);
		Scenario.BeginPhase(TEXT("steady"));
		Pacer.TickSteps(30, &Scenario);
		if (Options.OwnerDisplacementCm > 0.0)
		{
			Fixture.DisplaceOnClient(DisplacedBody, OwnerClient, FVector(0.0, Options.OwnerDisplacementCm, 0.0));
		}
		Pacer.TickSteps(30, &Scenario);
		Scenario.BeginPhase(TEXT("release"));
		Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
		Pacer.TickSteps(30, &Scenario);
		Scenario.BeginPhase(TEXT("tail"));
		Pacer.TickSteps(Options.NumTailSteps, &Scenario);
		Scenario.EndPhase();
	}

	inline double GetServerX(const FNetPhysRecorder& Recorder, FNetPhysBodyId Body)
	{
		FNetPhysStateRow Row;
		Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index), ENetPhysPass::Last, Row);
		return Row.Position.X;
	}
}

/** The pawn drive scene: a pawn alone on a floor holds a direction for three seconds, releases, and rests for the tail. */
inline FSceneResult RunPawnHold(FNetPhysFixture& Fixture, INetPhysChecks& Checks, const FSceneOptions& Options)
{
	FSceneResult Result;
	FNetPhysFixtureOptions FixtureOptions = Options.Fixture;
	FixtureOptions.LagFrames = static_cast<uint32>(Options.Conditions.LagFrames);
	if (!Fixture.SetUp(Checks, FixtureOptions))
	{
		return Result;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Model = Options.Model;
	PawnParams.Location = FVector(-1000.0, 0.0, RestZ);
	PawnParams.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!Private::FinishSetUp(Fixture, Checks, Pawn))
	{
		return Result;
	}
	Result.bSetUp = true;

	FPacer Pacer(Fixture, Options.Conditions);
	Pacer.TickSteps(Options.NumWarmUpSteps);
	FNetPhysScenario Scenario(Fixture, Checks, Options.RowPath);
	Scenario.Track(Pawn, TEXT("Pawn"));
	Result.ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const double StartX = Private::GetServerX(Fixture.GetRecorder(), Pawn);
	/** Half of the pawn's drive: 1000 cm/s^2 against 686 cm/s^2 of friction. */
	Private::RunDrivePhases(Fixture, Scenario, Pacer, Options, Pawn, Pawn, 0.5);
	Result.ServerTravelCm = Private::GetServerX(Fixture.GetRecorder(), Pawn) - StartX;

	const FNetPhysBodyId Bodies[] = { Pawn };
	const TCHAR* Labels[] = { TEXT("Pawn") };
	Private::Measure(Fixture, Scenario, Pacer, Options, Bodies, Labels, Result);
	return Result;
}

/** The interaction scene: a pawn pushes a 50 kg box that stands 60 cm ahead of it, releases, and both rest for the tail. */
inline FSceneResult RunPushBox(FNetPhysFixture& Fixture, INetPhysChecks& Checks, const FSceneOptions& Options)
{
	FSceneResult Result;
	FNetPhysFixtureOptions FixtureOptions = Options.Fixture;
	FixtureOptions.LagFrames = static_cast<uint32>(Options.Conditions.LagFrames);
	if (!Fixture.SetUp(Checks, FixtureOptions))
	{
		return Result;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Model = Options.Model;
	PawnParams.Location = FVector(0.0, 0.0, RestZ);
	PawnParams.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	FNetPhysBodyParams BoxParams;
	BoxParams.Location = FVector(160.0, 0.0, RestZ);
	BoxParams.HalfExtent = FVector(50.0);
	BoxParams.MassKg = 50.0f;
	BoxParams.Mode = EPhysicsReplicationMode::Resimulation;
	const FNetPhysBodyId Box = Host.SpawnBody(BoxParams);
	if (!Private::FinishSetUp(Fixture, Checks, Pawn))
	{
		return Result;
	}
	Result.bSetUp = true;

	FPacer Pacer(Fixture, Options.Conditions);
	Pacer.TickSteps(Options.NumWarmUpSteps);
	FNetPhysScenario Scenario(Fixture, Checks, Options.RowPath);
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Box, TEXT("Box"));
	Result.ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const double StartX = Private::GetServerX(Fixture.GetRecorder(), Box);
	Private::RunDrivePhases(Fixture, Scenario, Pacer, Options, Pawn, Box, 0.6);
	Result.ServerTravelCm = Private::GetServerX(Fixture.GetRecorder(), Box) - StartX;

	const FNetPhysBodyId Bodies[] = { Pawn, Box };
	const TCHAR* Labels[] = { TEXT("Pawn"), TEXT("Box") };
	Private::Measure(Fixture, Scenario, Pacer, Options, Bodies, Labels, Result);
	return Result;
}

/** What NumRuns runs of one scene gave, each on a fixture of its own. */
struct FRepeatResult
{
	int32 NumRan = 0;
	/** Runs after the first whose recorder rows are not the first run's. */
	int32 NumDifferent = 0;
	FSceneResult First;
	/** Hash, rows and resimulations of owner and observer per run. */
	FString Runs;
};

/** Runs a scene NumRuns times and holds every run's recorder rows against the first run's. */
inline FRepeatResult RunRepeated(FNetPhysFixture& Fixture, int32 NumRuns, TFunctionRef<FSceneResult()> RunOnce)
{
	FRepeatResult Repeat;
	for (int32 RunIndex = 0; RunIndex < NumRuns; ++RunIndex)
	{
		const FSceneResult Result = RunOnce();
		Fixture.TearDown();
		if (!Result.bSetUp)
		{
			break;
		}
		++Repeat.NumRan;
		if (RunIndex == 0)
		{
			Repeat.First = Result;
		}
		else if (Result.Hash != Repeat.First.Hash || Result.NumHashedRows != Repeat.First.NumHashedRows)
		{
			++Repeat.NumDifferent;
		}
		Repeat.Runs += FString::Printf(TEXT("%s%016llx (%d rows, %d and %d resims)"), RunIndex == 0 ? TEXT("") : TEXT(", "), Result.Hash, Result.NumHashedRows, Result.NumResims[OwnerClient], Result.NumResims[ObserverClient]);
	}
	return Repeat;
}

} // namespace UE::NetPhysics::Tests::RobustScenes

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
