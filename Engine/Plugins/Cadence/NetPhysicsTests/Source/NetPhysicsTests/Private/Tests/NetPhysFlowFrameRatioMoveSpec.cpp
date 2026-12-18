// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/Quat.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, sleep and teleport: what a client that steps slower than the server makes of a sleep or a teleport on a server frame that starts one of its local frames, and on one inside. The owner and the observer tick on alternate engine frames, so every server frame is the one for one of them and the other for the other. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMoveSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The fixture with both clients at ratio 2, the observer ticking on the engine frames the owner does not (checks Setup.*). */
	bool SetUpAlternating(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Checks Setup.Alternate once the clients are synced: the server frames that start a local frame of the owner are the ones inside a local frame of the observer. */
	bool CheckAlternating();
	/** The first server frame of the local frame of a client that covers a server frame. */
	int32 GetLocalFrameStart(int32 WorldIndex, int32 ServerFrame) const;

	void RunComeToRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunFlaggedTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMoving);
	void RunTeleportEveryFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-32d: two teleports on two server frames in a row, which one local frame of one of the clients covers. */
	void RunTwoTeleportsInARow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunBounce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 Ratio = 2;
	static constexpr double TeleportDistanceCm = 500.0;
	static constexpr double DriftCmPerSecond = 60.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMoveSpec)

void FNetPhysFlowFrameRatioMoveSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-30a Body comes to rest on the server, clients at ratio 2"), [this, Context]()
		{
			RunComeToRest(Context);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-32a Server teleport with the teleport flag, bodies at rest, clients at ratio 2"), [this, Context]()
		{
			RunFlaggedTeleport(Context, TEXT("FRT-32a"), /*bMoving*/ false);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-32b Server teleport with the teleport flag, bodies moving, clients at ratio 2"), [this, Context]()
		{
			RunFlaggedTeleport(Context, TEXT("FRT-32b"), /*bMoving*/ true);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-32c Teleport every server frame of a simulated body, clients at ratio 2"), [this, Context]()
		{
			RunTeleportEveryFrame(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-32d Two server teleports on two server frames in a row, clients at ratio 2"), [this, Context]()
		{
			RunTwoTeleportsInARow(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-29a A body bounces off a wall at 2000 cm/s, clients at ratio 2, a target every server frame"), [this, Context]()
		{
			RunBounce(Context);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowFrameRatioMoveSpec::SetUpAlternating(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return false;
	}
	Fixture.SetTickCadencePhase(ObserverWorld, 1);
	return true;
}

bool FNetPhysFlowFrameRatioMoveSpec::CheckAlternating()
{
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 OwnerRemainder = GetOffsetRemainder(Fixture, OwnerClient);
	const int32 ObserverRemainder = GetOffsetRemainder(Fixture, ObserverClient);
	return Check(TEXT("Setup.Alternate"), OwnerRemainder != ObserverRemainder, FString::Printf(TEXT("the owner's tick offset leaves %d modulo 2 and the observer's %d; the case needs them to differ"), OwnerRemainder, ObserverRemainder));
}

int32 FNetPhysFlowFrameRatioMoveSpec::GetLocalFrameStart(int32 WorldIndex, int32 ServerFrame) const
{
	return Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerFrame));
}

void FNetPhysFlowFrameRatioMoveSpec::RunComeToRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("Default"), TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FNetPhysBodyId> Bodies;
	for (int32 ModeIndex = 0; ModeIndex < 3; ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, Host.GetBodyHalfHeight() + 1.0);
		BodyParams.bAllowSleep = true;
		Bodies.Add(Host.SpawnBody(BodyParams));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating())
	{
		return;
	}
	const bool bAsleep = Fixture.TickUntil([this, &Bodies]()
	{
		bool bAllAsleep = true;
		for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
		{
			FNetPhysStateRow Row;
			bAllAsleep &= BodyProbes::FindLatestState(Fixture, FrameRatioRows::ServerWorld, Bodies[BodyIndex], Row) && Row.bSleeping;
		}
		return bAllAsleep;
	}, 300);
	if (!Check(TEXT("Setup.Asleep"), bAsleep, TEXT("the server has every body asleep within 300 engine frames")))
	{
		return;
	}
	const int32 AsleepFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.TickPhysicsFrames(60);
	LogValue(TEXT("OwnerResimsInAll"), Fixture.GetRecorder().NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResimsInAll"), Fixture.GetRecorder().NumResims(ObserverWorld));

	TArray<int32> PingDependentBodies;
	for (int32 ModeIndex = 0; ModeIndex < 3; ++ModeIndex)
	{
		const FNetPhysBodyId Body = Bodies[ModeIndex];
		const TCHAR* ModeName = ModeNames[ModeIndex];
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ObserverRow;
		const bool bOwnerAsleep = BodyProbes::FindLatestState(Fixture, OwnerWorld, Body, OwnerRow) && OwnerRow.bSleeping;
		const bool bObserverAsleep = BodyProbes::FindLatestState(Fixture, ObserverWorld, Body, ObserverRow) && ObserverRow.bSleeping;
		const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient, 5 * Ratio);
		const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient, 5 * Ratio);
		/** Which client the server's first sleeping frame starts a local frame of, and which it falls inside a local frame of. */
		const int32 ServerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, ServerWorld, Body, AsleepFrame - 300, AsleepFrame + 60, /*bSleeping*/ true);
		const int32 OwnerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Body, AsleepFrame - 300, AsleepFrame + 60, /*bSleeping*/ true);
		const int32 ObserverSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, ObserverWorld, Body, AsleepFrame - 300, AsleepFrame + 60, /*bSleeping*/ true);
		LogValue(*FString::Printf(TEXT("ServerSleepFramesIntoOwnerLocalFrame.%s"), ModeName), ServerSleepFrame != INDEX_NONE ? ServerSleepFrame - GetLocalFrameStart(OwnerWorld, ServerSleepFrame) : -1);
		LogValue(*FString::Printf(TEXT("OwnerSleepAfterServerFrames.%s"), ModeName), (ServerSleepFrame != INDEX_NONE && OwnerSleepFrame != INDEX_NONE) ? OwnerSleepFrame - ServerSleepFrame : -1000);
		LogValue(*FString::Printf(TEXT("ObserverSleepAfterServerFrames.%s"), ModeName), (ServerSleepFrame != INDEX_NONE && ObserverSleepFrame != INDEX_NONE) ? ObserverSleepFrame - ServerSleepFrame : -1000);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), ModeName), OwnerErrorCm);
		LogValue(*FString::Printf(TEXT("ObserverErrorCm.%s"), ModeName), ObserverErrorCm);
		Check(*FString::Printf(TEXT("FRT-30a.1.%s"), ModeName), bOwnerAsleep && bObserverAsleep,
			FString::Printf(TEXT("60 server frames after the %s body fell asleep on the server it sleeps on the owner (%d) and on the observer (%d)"), ModeName, bOwnerAsleep ? 1 : 0, bObserverAsleep ? 1 : 0));
		/** The rest rule: 2 cm for a body in Resimulation, the 11 cm of one correction for a body a client corrects by its measured ping. */
		const double ToleranceCm = Modes[ModeIndex] == EPhysicsReplicationMode::Resimulation ? RestRule::RestCm : RestRule::ThresholdCm;
		Check(*FString::Printf(TEXT("FRT-30a.2.%s"), ModeName), OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the %s body rests %.3f cm from the server's on the owner and %.3f cm on the observer; at most %.1f cm expected"), ModeName, OwnerErrorCm, ObserverErrorCm, ToleranceCm));
		if (Modes[ModeIndex] != EPhysicsReplicationMode::Resimulation)
		{
			PingDependentBodies.Add(Body.Index);
		}
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, AsleepFrame, PingDependentBodies);
}

void FNetPhysFlowFrameRatioMoveSpec::RunFlaggedTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMoving)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Floating bodies, clear of each other; a moving one drifts upwards, across the line of the teleport. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FNetPhysBodyId> Bodies;
	for (int32 ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		BodyParams.LinearVelocity = bMoving ? FVector(0.0, 0.0, DriftCmPerSecond) : FVector::ZeroVector;
		BodyParams.LinearDamping = bMoving ? 0.0f : 0.01f;
		BodyParams.bEnableGravity = false;
		Bodies.Add(Host.SpawnBody(BodyParams));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore[] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	const int32 MoveFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	uint8 SeqBefore[2] = { 0, 0 };
	double StartX[2] = { 0.0, 0.0 };
	for (int32 ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
	{
		FNetPhysReceivedMovement ServerMovement;
		Host.GetServerMovement(Bodies[ModeIndex], ServerMovement);
		SeqBefore[ModeIndex] = ServerMovement.TeleportSeq;
		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, ServerWorld, Bodies[ModeIndex], ServerRow);
		StartX[ModeIndex] = ServerRow.Position.X;
		Host.TeleportBody(Bodies[ModeIndex], ServerRow.Position + FVector(TeleportDistanceCm, 0.0, 0.0), ServerRow.Rotation, ENetPhysTeleport::TeleportPhysics);
	}
	const int32 NumFrames = 90;
	Fixture.TickPhysicsFrames(NumFrames);
	const int32 LastFrame = MoveFrame + NumFrames - 1;
	LogValue(TEXT("MoveFramesIntoOwnerLocalFrame"), MoveFrame - GetLocalFrameStart(OwnerWorld, MoveFrame));
	LogValue(TEXT("MoveFramesIntoObserverLocalFrame"), MoveFrame - GetLocalFrameStart(ObserverWorld, MoveFrame));

	bool bServerMoved = true;
	for (int32 ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
	{
		const int32 ServerArrivalFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, ServerWorld, Bodies[ModeIndex], MoveFrame - 2, LastFrame, StartX[ModeIndex] + 0.5 * TeleportDistanceCm);
		bServerMoved &= ServerArrivalFrame == MoveFrame;
	}
	Check(*FString::Printf(TEXT("%s.Script"), Id), bServerMoved, TEXT("the server has both bodies at the destination from the move frame on"));

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const int32 MoveLocalFrameStart = GetLocalFrameStart(WorldIndex, MoveFrame);

		/** The sequence: one teleport, told to the client once. */
		bool bSeqAdvanced = true;
		FString SeqText;
		for (int32 ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
		{
			FNetPhysReceivedMovement ServerMovement;
			FNetPhysReceivedMovement ClientMovement;
			Host.GetServerMovement(Bodies[ModeIndex], ServerMovement);
			Host.GetReceivedMovement(Bodies[ModeIndex], ClientIndex, ClientMovement);
			bSeqAdvanced &= ServerMovement.TeleportSeq == ((SeqBefore[ModeIndex] + 1) & 7) && ClientMovement.TeleportSeq == ServerMovement.TeleportSeq;
			SeqText += FString::Printf(TEXT(" [%s: server %d -> %d, client %d]"), ModeNames[ModeIndex], SeqBefore[ModeIndex], ServerMovement.TeleportSeq, ClientMovement.TeleportSeq);
		}
		Check(*FString::Printf(TEXT("%s.1.%s"), Id, ClientName), bSeqAdvanced, FString::Printf(TEXT("the teleport sequence advanced by one on the server and reached the %s:%s"), ClientName, *SeqText));

		/** No interpolation across: no frame of either body between 5 and 95 percent of the way. */
		const int32 InterpolatedOnTheWay = BodyProbes::CountFramesWithXBetween(Fixture, WorldIndex, Bodies[0], MoveFrame - 2 * Ratio, LastFrame, StartX[0] + 0.05 * TeleportDistanceCm, StartX[0] + 0.95 * TeleportDistanceCm);
		const int32 ResimulatedOnTheWay = BodyProbes::CountFramesWithXBetween(Fixture, WorldIndex, Bodies[1], MoveFrame - 2 * Ratio, LastFrame, StartX[1] + 0.05 * TeleportDistanceCm, StartX[1] + 0.95 * TeleportDistanceCm, ENetPhysPass::Last);
		const int32 InterpolatedArrivalFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, WorldIndex, Bodies[0], MoveFrame - 2 * Ratio, LastFrame, StartX[0] + 0.5 * TeleportDistanceCm);
		const double InterpolatedErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[0], ClientIndex, 5 * Ratio);
		LogValue(*FString::Printf(TEXT("%sInterpolatedArrivalAfterFrames"), ClientName), InterpolatedArrivalFrame == INDEX_NONE ? -1 : InterpolatedArrivalFrame - MoveFrame);
		LogValue(*FString::Printf(TEXT("%sInterpolatedErrorCm"), ClientName), InterpolatedErrorCm);
		/** A body a client corrects by its measured ping: within one correction of the server's at the end, and when it moves it trails by what it moves in the client's lead and the lag, a third of a second here; half a second is allowed. */
		const double InterpolatedToleranceCm = RestRule::ThresholdCm + (bMoving ? 0.5 * DriftCmPerSecond : 0.0);
		Check(*FString::Printf(TEXT("%s.2.%s"), Id, ClientName), InterpolatedArrivalFrame != INDEX_NONE && InterpolatedOnTheWay == 0 && ResimulatedOnTheWay == 0 && InterpolatedErrorCm <= InterpolatedToleranceCm,
			FString::Printf(TEXT("on the %s the PredictiveInterpolation body went to the destination in one step (%d frames between 5 and 95 percent of the way, none expected) and ends %.3f cm from the server's (at most %.1f cm expected); the Resimulation body has %d frames on the way (none expected)"),
				ClientName, InterpolatedOnTheWay, InterpolatedErrorCm, InterpolatedToleranceCm, ResimulatedOnTheWay));

		/** One resimulation, from the local frame that covers the server's move frame or the one after; the client is where the server is from the local frame after that one on. */
		const int32 NumResims = Recorder.NumResims(WorldIndex) - NumResimsBefore[WorldIndex];
		const FNetPhysResimRow Resim = NumResims > 0 ? Recorder.GetResim(WorldIndex, NumResimsBefore[WorldIndex]) : FNetPhysResimRow();
		const int32 StartAfterMoveLocalFrame = NumResims > 0 ? Resim.StartServerFrame - MoveLocalFrameStart : -1000;
		int32 NumFramesCompared = 0;
		const double ErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Bodies[1].Index, MoveLocalFrameStart + 2 * Ratio, LastFrame, ENetPhysPass::Last, NumFramesCompared);
		LogValue(*FString::Printf(TEXT("%sResims"), ClientName), NumResims);
		LogValue(*FString::Printf(TEXT("%sResimStartAfterMoveLocalFrame"), ClientName), StartAfterMoveLocalFrame);
		LogValue(*FString::Printf(TEXT("%sResimulatedErrorCm"), ClientName), ErrorCm);
		Check(*FString::Printf(TEXT("%s.3.%s"), Id, ClientName), NumResims == 1 && (StartAfterMoveLocalFrame == 0 || StartAfterMoveLocalFrame == Ratio) && NumFramesCompared > 0 && ErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("the %s resimulated %d times (one expected), from %d server frames after the start of the local frame that covers the move frame (0 or %d expected), and has the Resimulation body at most %.3f cm from the server's from two local frames after that start on, over %d frames; at most %.1f cm expected"),
				ClientName, NumResims, StartAfterMoveLocalFrame, Ratio, ErrorCm, NumFramesCompared, RestRule::RestCm));
	}

	/** The PredictiveInterpolation body is corrected by the measured ping, which is wall-clock time: its client rows differ between runs. */
	const int32 PingDependentBodies[] = { Bodies[0].Index };
	Recorder.AddRowsToHash(RecorderHash, MoveFrame, PingDependentBodies);
}

void FNetPhysFlowFrameRatioMoveSpec::RunTeleportEveryFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore[] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	FVector StartLocation = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Body, ServerWorld, StartLocation, Rotation);

	/** Three seconds of a body carried 150 cm/s by teleports alone: two teleports in every local frame of a client. */
	constexpr int32 NumTeleportFrames = 90;
	constexpr double StepCm = 5.0;
	for (int32 Frame = 0; Frame < NumTeleportFrames; ++Frame)
	{
		Host.TeleportBody(Body, StartLocation + FVector(StepCm * (Frame + 1), 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
		Fixture.TickFrames(1);
	}
	int32 NumResimsWhileMoving[3] = { 0, 0, 0 };
	double EarlyErrorCm[3] = { 0.0, 0.0, 0.0 };
	double LateErrorCm[3] = { 0.0, 0.0, 0.0 };
	int32 NumFramesCompared[3] = { 0, 0, 0 };
	for (int32 WorldIndex = OwnerWorld; WorldIndex <= ObserverWorld; ++WorldIndex)
	{
		int32 NumEarlyFrames = 0;
		int32 NumLateFrames = 0;
		NumResimsWhileMoving[WorldIndex] = Recorder.NumResims(WorldIndex) - NumResimsBefore[WorldIndex];
		EarlyErrorCm[WorldIndex] = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, StartFrame + 30, StartFrame + 59, ENetPhysPass::First, NumEarlyFrames);
		LateErrorCm[WorldIndex] = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, StartFrame + 60, StartFrame + 89, ENetPhysPass::First, NumLateFrames);
		NumFramesCompared[WorldIndex] = FMath::Min(NumEarlyFrames, NumLateFrames);
	}

	Fixture.TickPhysicsFrames(90);
	FNetPhysStateRow ServerRow;
	BodyProbes::FindLatestState(Fixture, ServerWorld, Body, ServerRow);
	Check(TEXT("FRT-32c.Script"), FMath::Abs(ServerRow.Position.X - StartLocation.X - StepCm * NumTeleportFrames) <= 1.0 && NumFramesCompared[OwnerWorld] > 0 && NumFramesCompared[ObserverWorld] > 0,
		FString::Printf(TEXT("the server carried the body %.1f cm by teleports, %.0f cm expected"), ServerRow.Position.X - StartLocation.X, StepCm * NumTeleportFrames));

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		int32 NumRestFrames = 0;
		const double ErrorAtEndCm = MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Body.Index, 10, NumRestFrames);
		const int32 NumResimsInAll = Recorder.NumResims(WorldIndex) - NumResimsBefore[WorldIndex];
		LogValue(*FString::Printf(TEXT("%sResimsWhileMoving"), ClientName), NumResimsWhileMoving[WorldIndex]);
		LogValue(*FString::Printf(TEXT("%sResimsInAll"), ClientName), NumResimsInAll);
		LogValue(*FString::Printf(TEXT("%sErrorSecondSecondCm"), ClientName), EarlyErrorCm[WorldIndex]);
		LogValue(*FString::Printf(TEXT("%sErrorThirdSecondCm"), ClientName), LateErrorCm[WorldIndex]);
		LogValue(*FString::Printf(TEXT("%sErrorAtEndCm"), ClientName), ErrorAtEndCm);

		/** A client trails a body it cannot predict; the trail must not grow from the second second of the motion to the third, and must be gone at rest. */
		Check(*FString::Printf(TEXT("FRT-32c.1.%s"), ClientName), LateErrorCm[WorldIndex] <= EarlyErrorCm[WorldIndex] + RestRule::RestCm && NumRestFrames == 10 && ErrorAtEndCm <= RestRule::RestCm,
			FString::Printf(TEXT("the %s is at most %.3f cm from the server in the second second of the motion and %.3f cm in the third (no more expected), and %.3f cm at rest over its last %d local frames; at most %.1f cm expected at rest"),
				ClientName, EarlyErrorCm[WorldIndex], LateErrorCm[WorldIndex], ErrorAtEndCm, NumRestFrames, RestRule::RestCm));
		/** No resimulation loop: no more than one local frame in four starts one. */
		Check(*FString::Printf(TEXT("FRT-32c.2.%s"), ClientName), NumResimsWhileMoving[WorldIndex] * 4 * Ratio <= NumTeleportFrames,
			FString::Printf(TEXT("the %s resimulated %d times in the %d local frames of the motion; no more than one local frame in four expected"), ClientName, NumResimsWhileMoving[WorldIndex], NumTeleportFrames / Ratio));
	}

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysFlowFrameRatioMoveSpec::RunTwoTeleportsInARow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore[] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	const int32 MoveFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysReceivedMovement MovementBefore;
	Host.GetServerMovement(Body, MovementBefore);
	FVector StartLocation = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Body, ServerWorld, StartLocation, Rotation);

	/** Half the way on one server frame and the rest on the next: a stop the server has the body at for one frame. */
	Host.TeleportBody(Body, StartLocation + FVector(0.5 * TeleportDistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
	Fixture.TickFrames(1);
	Host.TeleportBody(Body, StartLocation + FVector(TeleportDistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
	const int32 NumFrames = 90;
	Fixture.TickPhysicsFrames(NumFrames);
	const int32 LastFrame = MoveFrame + NumFrames;

	FNetPhysReceivedMovement ServerMovement;
	Host.GetServerMovement(Body, ServerMovement);
	const int32 ServerStopFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, ServerWorld, Body, MoveFrame - 2, LastFrame, StartLocation.X + 0.25 * TeleportDistanceCm);
	const int32 ServerArrivalFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, ServerWorld, Body, MoveFrame - 2, LastFrame, StartLocation.X + 0.75 * TeleportDistanceCm);
	const bool bOwnerCoversBoth = GetLocalFrameStart(OwnerWorld, MoveFrame) == GetLocalFrameStart(OwnerWorld, MoveFrame + 1);
	const bool bObserverCoversBoth = GetLocalFrameStart(ObserverWorld, MoveFrame) == GetLocalFrameStart(ObserverWorld, MoveFrame + 1);
	if (!Check(TEXT("FRT-32d.Script"), ServerStopFrame == MoveFrame && ServerArrivalFrame == MoveFrame + 1 && ServerMovement.TeleportSeq == ((MovementBefore.TeleportSeq + 2) & 7) && bOwnerCoversBoth != bObserverCoversBoth,
		FString::Printf(TEXT("the server has the body at the stop on frame %+d and at the destination on frame %+d from the first teleport (0 and 1 expected), its teleport sequence went from %d to %d (two on expected), and one local frame covers both frames on the owner: %d, on the observer: %d (one of the two expected)"),
			ServerStopFrame - MoveFrame, ServerArrivalFrame - MoveFrame, MovementBefore.TeleportSeq, ServerMovement.TeleportSeq, bOwnerCoversBoth ? 1 : 0, bObserverCoversBoth ? 1 : 0)))
	{
		return;
	}

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const bool bCoversBoth = ClientIndex == OwnerClient ? bOwnerCoversBoth : bObserverCoversBoth;
		const int32 MoveLocalFrameStart = GetLocalFrameStart(WorldIndex, MoveFrame);
		FNetPhysReceivedMovement ClientMovement;
		Host.GetReceivedMovement(Body, ClientIndex, ClientMovement);
		const int32 NumFramesAtStop = BodyProbes::CountFramesWithXBetween(Fixture, WorldIndex, Body, MoveFrame - 2 * Ratio, LastFrame, StartLocation.X + 0.05 * TeleportDistanceCm, StartLocation.X + 0.95 * TeleportDistanceCm, ENetPhysPass::Last);
		const int32 NumFirstBeliefsAtStop = BodyProbes::CountFramesWithXBetween(Fixture, WorldIndex, Body, MoveFrame - 2 * Ratio, LastFrame, StartLocation.X + 0.05 * TeleportDistanceCm, StartLocation.X + 0.95 * TeleportDistanceCm);
		const int32 NumResims = Recorder.NumResims(WorldIndex) - NumResimsBefore[WorldIndex];
		int32 NumFramesCompared = 0;
		const double ErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, MoveLocalFrameStart + 3 * Ratio, LastFrame, ENetPhysPass::Last, NumFramesCompared);
		LogValue(*FString::Printf(TEXT("%sCoversBothFrames"), ClientName), bCoversBoth ? 1.0 : 0.0);
		LogValue(*FString::Printf(TEXT("%sFramesAtStop"), ClientName), NumFramesAtStop);
		LogValue(*FString::Printf(TEXT("%sFirstBeliefsAtStop"), ClientName), NumFirstBeliefsAtStop);
		LogValue(*FString::Printf(TEXT("%sResims"), ClientName), NumResims);
		LogValue(*FString::Printf(TEXT("%sErrorCm"), ClientName), ErrorCm);

		Check(*FString::Printf(TEXT("FRT-32d.1.%s"), ClientName), ClientMovement.TeleportSeq == ServerMovement.TeleportSeq,
			FString::Printf(TEXT("the %s has the server's teleport sequence: %d against %d"), ClientName, ClientMovement.TeleportSeq, ServerMovement.TeleportSeq));
		/** A client whose one local frame covers both server frames has one teleport to make: it never has the body at the stop, and it resimulates once. */
		const int32 MaxFramesAtStop = bCoversBoth ? 0 : 1;
		const int32 MaxResims = bCoversBoth ? 1 : 2;
		Check(*FString::Printf(TEXT("FRT-32d.2.%s"), ClientName), NumFramesAtStop <= MaxFramesAtStop && NumResims >= 1 && NumResims <= MaxResims,
			FString::Printf(TEXT("the %s, whose local frame covers %s, has the body at the stop on %d of its frames (at most %d expected) and resimulated %d times (1 to %d expected)"),
				ClientName, bCoversBoth ? TEXT("both server frames") : TEXT("the first server frame alone"), NumFramesAtStop, MaxFramesAtStop, NumResims, MaxResims));
		Check(*FString::Printf(TEXT("FRT-32d.3.%s"), ClientName), NumFramesCompared > 0 && ErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("from three local frames after the first teleport on the %s has the body at most %.3f cm from the server's, over %d frames; at most %.1f cm expected"), ClientName, ErrorCm, NumFramesCompared, RestRule::RestCm));
	}
	Recorder.AddRowsToHash(RecorderHash, MoveFrame);
}

void FNetPhysFlowFrameRatioMoveSpec::RunBounce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A wall that does not move and a body that floats at rest before it, both with a surface that gives the whole speed back. */
	FNetPhysBodyParams WallParams;
	WallParams.Location = FVector(1000.0, 0.0, 500.0);
	WallParams.HalfExtent = FVector(50.0, 500.0, 500.0);
	WallParams.bSimulatePhysics = false;
	WallParams.bEnableGravity = false;
	WallParams.bHasMaterial = true;
	WallParams.Friction = 0.0f;
	WallParams.Restitution = 1.0f;
	Host.SpawnBody(WallParams);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(-3000.0, 0.0, 500.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.bUseCCD = true;
	BodyParams.bHasMaterial = true;
	BodyParams.Friction = 0.0f;
	BodyParams.Restitution = 1.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}

	/** The server sends the body at the wall; the clients learn of it from the server and correct once. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LaunchFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const double SpeedCmPerSecond = 2000.0;
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(SpeedCmPerSecond, 0.0, 0.0));
	Fixture.TickPhysicsFrames(40);
	const int32 NumResimsBeforeBounce[] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	Fixture.TickPhysicsFrames(80);
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);

	/** The bounce: the first server frame whose step starts with the body flying back. */
	int32 BounceFrame = INDEX_NONE;
	FNetPhysStateRow BounceRow;
	for (int32 ServerFrame = LaunchFrame; ServerFrame <= LastFrame && BounceFrame == INDEX_NONE; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row) && Row.LinearVelocity.X < 0.0)
		{
			BounceFrame = ServerFrame;
			BounceRow = Row;
		}
	}
	LogValue(TEXT("BounceAfterLaunchFrames"), BounceFrame == INDEX_NONE ? -1 : BounceFrame - LaunchFrame);
	LogValue(TEXT("SpeedAfterBounce"), BounceRow.LinearVelocity.X);
	if (!Check(TEXT("FRT-29a.Script"), BounceFrame != INDEX_NONE && BounceFrame - LaunchFrame > 45 && BounceFrame - LaunchFrame < 75 && BounceRow.LinearVelocity.X < -0.9 * SpeedCmPerSecond,
		FString::Printf(TEXT("on the server the body flies back from server frame %+d after the launch at %.1f cm/s; the case needs a bounce between 45 and 75 frames after the launch that keeps nine tenths of the speed"), BounceFrame - LaunchFrame, BounceRow.LinearVelocity.X)))
	{
		return;
	}

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const int32 NumResims = Recorder.NumResims(WorldIndex) - NumResimsBeforeBounce[WorldIndex];
		int32 NumFlightFrames = 0;
		int32 NumEndFrames = 0;
		const double BeforeBounceErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, LaunchFrame + 40, BounceFrame - 2 * Ratio, ENetPhysPass::First, NumFlightFrames);
		const double EndErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Body.Index, 10, NumEndFrames);
		int32 NumAfterFrames = 0;
		const double AfterBounceFirstBeliefCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, BounceFrame, LastFrame, ENetPhysPass::First, NumAfterFrames);
		LogValue(*FString::Printf(TEXT("%sBounceFramesIntoLocalFrame"), ClientName), BounceFrame - GetLocalFrameStart(WorldIndex, BounceFrame));
		LogValue(*FString::Printf(TEXT("%sResimsFromBeforeBounce"), ClientName), NumResims);
		LogValue(*FString::Printf(TEXT("%sFlightErrorCm"), ClientName), BeforeBounceErrorCm);
		LogValue(*FString::Printf(TEXT("%sFirstBeliefAfterBounceCm"), ClientName), AfterBounceFirstBeliefCm);
		LogValue(*FString::Printf(TEXT("%sEndErrorCm"), ClientName), EndErrorCm);
		Check(*FString::Printf(TEXT("FRT-29a.1.%s"), ClientName), NumResims <= 1, FString::Printf(TEXT("the %s resimulated %d times from 20 frames before the bounce to the end of the case; at most one expected for the one bounce"), ClientName, NumResims));
		/** The 2 cm of the rest rule: once the bounce is corrected nothing acts on the body, and a step of any length predicts it. */
		Check(*FString::Printf(TEXT("FRT-29a.2.%s"), ClientName), NumEndFrames == 10 && EndErrorCm <= RestRule::RestCm && NumFlightFrames > 0 && BeforeBounceErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("the %s has the body at most %.3f cm from the server's on its way to the wall (%d frames) and %.3f cm on its last %d local frames, well after the bounce; at most %.1f cm expected of each"),
				ClientName, BeforeBounceErrorCm, NumFlightFrames, EndErrorCm, NumEndFrames, RestRule::RestCm));
	}

	Recorder.AddRowsToHash(RecorderHash, LaunchFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
