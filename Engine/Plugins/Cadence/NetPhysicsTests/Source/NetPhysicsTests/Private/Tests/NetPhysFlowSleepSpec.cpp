// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Sleep: a body that falls asleep or wakes on the server, and what the clients make of it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSleepSpec, "Flow.Sleep", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FSleeper
	{
		UE::NetPhysics::Tests::FNetPhysBodyId Body;
		const TCHAR* ModeName = TEXT("");
	};

	/** Sets the fixture up with a floor and one body per mode that may sleep, resting on it, and ticks until the server has every one asleep; false when it did not get there. */
	bool StartRestingBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<EPhysicsReplicationMode> Modes, TArray<FSleeper>& OutBodies);
	bool AreAsleep(TConstArrayView<FSleeper> Bodies, int32 WorldIndex) const;
	/** Ticks until the server has every body asleep (check Setup.Asleep). */
	bool TickUntilAsleepOnServer(TConstArrayView<FSleeper> Bodies, int32 MaxEngineFrames);
	/** Frames after FromServerFrame at which a world first has the body awake, in the pass given; INDEX_NONE when it never does in the 90 frames from there. */
	int32 FindWakeAfterFrames(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, UE::NetPhysics::Tests::ENetPhysPass Pass) const;
	void HashRows(TConstArrayView<FSleeper> Bodies, int32 BaseServerFrame);

	/** SLP-01: bodies that come to rest on the server. */
	void RunComeToRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SLP-02 and SLP-06: sleeping bodies the server wakes by an impulse after NumRestFrames more frames asleep. */
	void RunServerWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumRestFrames);
	/** SLP-03: the owner's pawn pushes a sleeping Resimulation body, with np2.Resim.ResimulateSleepDesync as given. */
	void RunPawnPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bResimulateSleepDesync);
	/** SLP-04a: a resimulation on the owner from before the frame the body fell asleep. */
	void RunRewindToBeforeSleep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SLP-04b: a resimulation on the owner from before the frame the server woke the body. */
	void RunRewindToBeforeWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** SLP-07: bodies that cannot fall asleep by themselves, put to sleep on the server. */
	void RunSleepThroughReplication(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SLP-08 with the fake target as given; its control runs it with np2.PredictiveInterpolation.FakeTargetOnClientWakeUp 0. */
	void RunClientSideWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bFakeTargetOnWake, bool bJudgeReason);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** How far from its rest pose the body woken on the owner may end with the fake target: 13.1 cm in the first clean run, times 1.5. */
	static constexpr double MaxFakeTargetOffsetCm = 20.0;
	/** Frames from the server's wake to the owner's, per mode in the order Default, PredictiveInterpolation, Resimulation: 11, 10 and 1 in the first clean run, times 1.5. */
	static constexpr int32 MaxWakeLagFrames[3] = { 17, 15, 2 };
	/** How far from the server's a body pushed along the floor may rest on the owner, per mode in the same order. Default: 2.12 cm in the first clean run, times 1.5. */
	static constexpr double MaxRestErrorCm[3] = { 3.2, 2.0, 2.0 };
	/** Resimulations on the owner while its pawn pushes the body: 2 in the first clean run, times 1.5. */
	static constexpr int32 MaxPawnPushResims = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSleepSpec)

void FNetPhysFlowSleepSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("SLP-01 Body comes to rest on the server"), [this, Context]()
		{
			RunComeToRest(Context);
		}, Needs);

		Case(TEXT("SLP-02 Server wakes it by impulse"), [this, Context]()
		{
			RunServerWake(Context, TEXT("SLP-02"), /*NumRestFrames*/ 60);
		}, Needs);

		Case(TEXT("SLP-03a Owner's pawn pushes a sleeping body"), [this, Context]()
		{
			RunPawnPush(Context, TEXT("SLP-03a"), /*bResimulateSleepDesync*/ true);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("SLP-03b Owner's pawn pushes a sleeping body, sleep desync not resimulated"), [this, Context]()
		{
			RunPawnPush(Context, TEXT("SLP-03b"), /*bResimulateSleepDesync*/ false);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SLP-03b")))
		{
			Case(TEXT("SLP-03br Owner's pawn pushes a sleeping body, sleep desync not resimulated, body and pawn rest where the server has them"), [this, Context]()
			{
				RunPawnPush(Context, TEXT("SLP-03br"), /*bResimulateSleepDesync*/ false);
			}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SLP-04a Rewind to before sleep"), [this, Context]()
		{
			RunRewindToBeforeSleep(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SLP-04b Rewind to before wake"), [this, Context]()
		{
			RunRewindToBeforeWake(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SLP-06 Long-resting body, then hit"), [this, Context]()
		{
			RunServerWake(Context, TEXT("SLP-06"), /*NumRestFrames*/ 600);
		}, Needs);

		Case(TEXT("SLP-07 Legacy Default with async physics"), [this, Context]()
		{
			RunSleepThroughReplication(Context);
		}, Needs);

		Case(TEXT("SLP-08a Fake target on a client-side wake of an interpolated body"), [this, Context]()
		{
			RunClientSideWake(Context, /*bFakeTargetOnWake*/ true, /*bJudgeReason*/ false);
		}, Needs);

		Control(TEXT("SLP-08a"), { TEXT("SLP-08a.1"), TEXT("SLP-08a.2") }, [this, Context]()
		{
			RunClientSideWake(Context, /*bFakeTargetOnWake*/ false, /*bJudgeReason*/ false);
		}, Needs);

		Case(TEXT("SLP-08b Fake target on a client-side wake names its reason"), [this, Context]()
		{
			RunClientSideWake(Context, /*bFakeTargetOnWake*/ true, /*bJudgeReason*/ true);
		}, Needs);
	});
}

bool FNetPhysFlowSleepSpec::StartRestingBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<EPhysicsReplicationMode> Modes, TArray<FSleeper>& OutBodies)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	for (int32 ModeIndex = 0; ModeIndex < Modes.Num(); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, Host.GetBodyHalfHeight() + 1.0);
		BodyParams.bAllowSleep = true;
		FSleeper& Sleeper = OutBodies.AddDefaulted_GetRef();
		Sleeper.Body = Host.SpawnBody(BodyParams);
		Sleeper.ModeName = Modes[ModeIndex] == EPhysicsReplicationMode::Default ? TEXT("Default") : (Modes[ModeIndex] == EPhysicsReplicationMode::PredictiveInterpolation ? TEXT("PredictiveInterpolation") : TEXT("Resimulation"));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return TickUntilAsleepOnServer(OutBodies, 300);
}

bool FNetPhysFlowSleepSpec::AreAsleep(TConstArrayView<FSleeper> Bodies, int32 WorldIndex) const
{
	using namespace UE::NetPhysics::Tests;

	bool bAllAsleep = Bodies.Num() > 0;
	for (const FSleeper& Sleeper : Bodies)
	{
		FNetPhysStateRow Row;
		bAllAsleep &= BodyProbes::FindLatestState(Fixture, WorldIndex, Sleeper.Body, Row) && Row.bSleeping;
	}
	return bAllAsleep;
}

bool FNetPhysFlowSleepSpec::TickUntilAsleepOnServer(TConstArrayView<FSleeper> Bodies, int32 MaxEngineFrames)
{
	using namespace UE::NetPhysics::Tests;

	const bool bAsleep = Fixture.TickUntil([this, Bodies]() { return AreAsleep(Bodies, FNetPhysFixture::ServerWorldIndex); }, MaxEngineFrames);
	return Check(TEXT("Setup.Asleep"), bAsleep, FString::Printf(TEXT("the server did not have every body asleep after %d engine frames"), MaxEngineFrames));
}

int32 FNetPhysFlowSleepSpec::FindWakeAfterFrames(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, UE::NetPhysics::Tests::ENetPhysPass Pass) const
{
	using namespace UE::NetPhysics::Tests;

	const int32 WakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, WorldIndex, Body, FromServerFrame, FromServerFrame + 90, /*bSleeping*/ false, Pass);
	return WakeFrame == INDEX_NONE ? INDEX_NONE : WakeFrame - FromServerFrame;
}

void FNetPhysFlowSleepSpec::HashRows(TConstArrayView<FSleeper> Bodies, int32 BaseServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
	TArray<int32> PingDependentBodies;
	for (const FSleeper& Sleeper : Bodies)
	{
		FNetPhysBodyStatus Status;
		const bool bResimulation = Fixture.GetHost().GetStatus(Sleeper.Body, OwnerClient, Status) && Status.RequestedMode == EPhysicsReplicationMode::Resimulation;
		if (!bResimulation)
		{
			PingDependentBodies.Add(Sleeper.Body.Index);
		}
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowSleepSpec::RunComeToRest(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FSleeper> Bodies;
	if (!StartRestingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	const int32 AsleepFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Fixture.TickPhysicsFrames(60);
	LogValue(TEXT("OwnerResimsInAll"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)));

	for (const FSleeper& Sleeper : Bodies)
	{
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ObserverRow;
		const bool bOwnerAsleep = BodyProbes::FindLatestState(Fixture, FNetPhysFixture::GetClientWorldIndex(OwnerClient), Sleeper.Body, OwnerRow) && OwnerRow.bSleeping;
		const bool bObserverAsleep = BodyProbes::FindLatestState(Fixture, FNetPhysFixture::GetClientWorldIndex(ObserverClient), Sleeper.Body, ObserverRow) && ObserverRow.bSleeping;
		const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
		const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, ObserverClient);
		const int32 ServerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, AsleepFrame - 300, AsleepFrame + 60, /*bSleeping*/ true);
		const int32 OwnerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, FNetPhysFixture::GetClientWorldIndex(OwnerClient), Sleeper.Body, AsleepFrame - 300, AsleepFrame + 60, /*bSleeping*/ true);
		LogValue(*FString::Printf(TEXT("OwnerSleepAfterServerFrames.%s"), Sleeper.ModeName), (ServerSleepFrame != INDEX_NONE && OwnerSleepFrame != INDEX_NONE) ? OwnerSleepFrame - ServerSleepFrame : -1000);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), Sleeper.ModeName), OwnerErrorCm);
		LogValue(*FString::Printf(TEXT("ObserverErrorCm.%s"), Sleeper.ModeName), ObserverErrorCm);
		Check(*FString::Printf(TEXT("SLP-01.1.%s"), Sleeper.ModeName), bOwnerAsleep && bObserverAsleep,
			FString::Printf(TEXT("60 frames after the %s body fell asleep on the server it sleeps on the owner (%d) and on the observer (%d)"), Sleeper.ModeName, bOwnerAsleep ? 1 : 0, bObserverAsleep ? 1 : 0));
		Check(*FString::Printf(TEXT("SLP-01.2.%s"), Sleeper.ModeName), OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the %s body rests %.3f cm from the server's on the owner and %.3f cm on the observer; tolerance %.1f cm"), Sleeper.ModeName, OwnerErrorCm, ObserverErrorCm, ToleranceCm));
	}

	HashRows(Bodies, AsleepFrame);
}

void FNetPhysFlowSleepSpec::RunServerWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 NumRestFrames)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FSleeper> Bodies;
	if (!StartRestingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Fixture.TickPhysicsFrames(NumRestFrames);

	FVector ServerStart[UE_ARRAY_COUNT(Modes)];
	for (int32 ModeIndex = 0; ModeIndex < Bodies.Num(); ++ModeIndex)
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Bodies[ModeIndex].Body, ServerRow);
		const bool bOwnerAsleep = BodyProbes::FindLatestState(Fixture, OwnerWorld, Bodies[ModeIndex].Body, OwnerRow) && OwnerRow.bSleeping;
		ServerStart[ModeIndex] = ServerRow.Position;
		FNetPhysBodyStatus Status;
		const bool bHasStatus = Host.GetStatus(Bodies[ModeIndex].Body, OwnerClient, Status);
		FNetPhysReceivedMovement ServerMovement;
		Host.GetServerMovement(Bodies[ModeIndex].Body, ServerMovement);
		LogValue(*FString::Printf(TEXT("OwnerAsleepBeforeWake.%s"), Bodies[ModeIndex].ModeName), bOwnerAsleep ? 1 : 0);
		LogValue(*FString::Printf(TEXT("OwnerHasTargetBeforeWake.%s"), Bodies[ModeIndex].ModeName), (bHasStatus && Status.bHasReplicationTarget) ? 1 : 0);
		LogValue(*FString::Printf(TEXT("ServerGatherAgeFrames.%s"), Bodies[ModeIndex].ModeName), ServerMovement.ServerFrame > 0 ? Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - ServerMovement.ServerFrame : -1);
	}

	const int32 WakeFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	for (const FSleeper& Sleeper : Bodies)
	{
		Host.AddBodyImpulse(Sleeper.Body, FNetPhysFixture::ServerWorldIndex, FVector(300.0, 0.0, 0.0));
	}
	Fixture.TickPhysicsFrames(30);
	if (!TickUntilAsleepOnServer(Bodies, 600))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	for (int32 ModeIndex = 0; ModeIndex < Bodies.Num(); ++ModeIndex)
	{
		const FSleeper& Sleeper = Bodies[ModeIndex];
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, ServerRow);
		const bool bOwnerAsleep = BodyProbes::FindLatestState(Fixture, OwnerWorld, Sleeper.Body, OwnerRow) && OwnerRow.bSleeping;
		const double ServerMovedCm = FVector::Dist(ServerRow.Position, ServerStart[ModeIndex]);
		const int32 ServerWakeAfterFrames = FindWakeAfterFrames(FNetPhysFixture::ServerWorldIndex, Sleeper.Body, WakeFrame - 2, ENetPhysPass::Last);
		/** A resimulation rewrites the frames it covers for every body, so only a Resimulation body is read as the owner believes it now; the others as it first simulated them. */
		const int32 OwnerWakeAfterFrames = FindWakeAfterFrames(OwnerWorld, Sleeper.Body, WakeFrame - 2, Modes[ModeIndex] == EPhysicsReplicationMode::Resimulation ? ENetPhysPass::Last : ENetPhysPass::First);
		const int32 WakeLagFrames = (ServerWakeAfterFrames != INDEX_NONE && OwnerWakeAfterFrames != INDEX_NONE) ? OwnerWakeAfterFrames - ServerWakeAfterFrames : MAX_int32;
		const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
		LogValue(*FString::Printf(TEXT("ServerMovedCm.%s"), Sleeper.ModeName), ServerMovedCm);
		LogValue(*FString::Printf(TEXT("ServerWakeAfterFrames.%s"), Sleeper.ModeName), ServerWakeAfterFrames);
		LogValue(*FString::Printf(TEXT("OwnerWakeAfterFrames.%s"), Sleeper.ModeName), OwnerWakeAfterFrames);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), Sleeper.ModeName), OwnerErrorCm);
		Check(*FString::Printf(TEXT("%s.Script"), CaseId), ServerMovedCm >= 20.0 && ServerWakeAfterFrames != INDEX_NONE,
			FString::Printf(TEXT("the impulse woke the %s body on the server (%d frames after it was given) and moved it %.1f cm, at least 20 cm expected"), Sleeper.ModeName, ServerWakeAfterFrames, ServerMovedCm));
		Check(*FString::Printf(TEXT("%s.1.%s"), CaseId, Sleeper.ModeName), WakeLagFrames <= MaxWakeLagFrames[ModeIndex],
			FString::Printf(TEXT("the %s body woke on the owner %d frames after it woke on the server, in server frames; at most %d expected"), Sleeper.ModeName, WakeLagFrames, MaxWakeLagFrames[ModeIndex]));
		Check(*FString::Printf(TEXT("%s.2.%s"), CaseId, Sleeper.ModeName), bOwnerAsleep && OwnerErrorCm <= MaxRestErrorCm[ModeIndex],
			FString::Printf(TEXT("after the %s body came to rest again it sleeps on the owner (%d) %.3f cm from the server's; tolerance %.1f cm"), Sleeper.ModeName, bOwnerAsleep ? 1 : 0, OwnerErrorCm, MaxRestErrorCm[ModeIndex]));
	}

	HashRows(Bodies, WakeFrame);
}

void FNetPhysFlowSleepSpec::RunPawnPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bResimulateSleepDesync)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ResimulateSleepDesync"), bResimulateSleepDesync ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	FSleeper Sleeper;
	Sleeper.Body = Host.SpawnBody(BodyParams);
	Sleeper.ModeName = TEXT("Resimulation");
	/** A body width of clear floor between the pawn and the body. */
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(-4.0 * Host.GetBodyHalfHeight(), 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner did not control its pawn after 120 engine frames")))
	{
		return;
	}
	const FSleeper Sleepers[] = { Sleeper };
	if (!TickUntilAsleepOnServer(Sleepers, 300))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 PushFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	FNetPhysStateRow ServerStartRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, ServerStartRow);

	Host.SetPawnMoveInput(Pawn, FVector2D(1.0, 0.0));
	Fixture.TickPhysicsFrames(30);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(150);

	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Sleeper.Body.Index);
	const int32 ServerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, PushFrame, LastFrame, /*bSleeping*/ false);
	const int32 OwnerFirstWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Sleeper.Body, PushFrame, LastFrame, /*bSleeping*/ false, ENetPhysPass::First);
	FNetPhysStateRow ServerEndRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, ServerEndRow);
	const double ServerMovedCm = FVector::Dist(ServerEndRow.Position, ServerStartRow.Position);
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), ServerWakeFrame != INDEX_NONE && ServerMovedCm >= 20.0,
		FString::Printf(TEXT("the pawn woke the body on the server (%d frames after the push began) and moved it %.1f cm, at least 20 cm expected"), ServerWakeFrame == INDEX_NONE ? -1 : ServerWakeFrame - PushFrame, ServerMovedCm));

	LogValue(TEXT("ServerWakeAfterPushFrames"), ServerWakeFrame == INDEX_NONE ? -1 : ServerWakeFrame - PushFrame);
	LogValue(TEXT("OwnerFirstWakeAfterPushFrames"), OwnerFirstWakeFrame == INDEX_NONE ? -1 : OwnerFirstWakeFrame - PushFrame);
	Check(*FString::Printf(TEXT("%s.1"), CaseId), ServerWakeFrame != INDEX_NONE && OwnerFirstWakeFrame != INDEX_NONE && FMath::Abs(OwnerFirstWakeFrame - ServerWakeFrame) <= 1,
		FString::Printf(TEXT("the owner woke the body in its own first simulation of server frame %d, the server on frame %d: the same frame expected, give or take one"), OwnerFirstWakeFrame, ServerWakeFrame));

	/** Kept: over the second from the wake, the owner's belief of each frame has the body awake wherever the server has. What follows, to the end, is logged. */
	constexpr int32 NumKeptFrames = 30;
	int32 NumFramesCompared = 0;
	int32 NumSleepMismatches = 0;
	int32 NumLaterSleepMismatches = 0;
	int32 FirstMismatchFrame = INDEX_NONE;
	for (int32 ServerFrame = ServerWakeFrame; ServerWakeFrame != INDEX_NONE && ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Sleeper.Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow) && Recorder.FindState(OwnerWorld, Sleeper.Body.Index, ServerFrame, ENetPhysPass::Last, OwnerRow))
		{
			const bool bMismatch = ServerRow.bSleeping != OwnerRow.bSleeping;
			const bool bInKeptFrames = ServerFrame < ServerWakeFrame + NumKeptFrames;
			NumFramesCompared += bInKeptFrames ? 1 : 0;
			NumSleepMismatches += (bMismatch && bInKeptFrames) ? 1 : 0;
			NumLaterSleepMismatches += (bMismatch && !bInKeptFrames) ? 1 : 0;
			FirstMismatchFrame = (bMismatch && FirstMismatchFrame == INDEX_NONE) ? ServerFrame : FirstMismatchFrame;
		}
	}
	LogValue(TEXT("SleepMismatchFrames"), NumSleepMismatches);
	LogValue(TEXT("LaterSleepMismatchFrames"), NumLaterSleepMismatches);
	LogValue(TEXT("FirstSleepMismatchAfterWakeFrames"), FirstMismatchFrame == INDEX_NONE ? -1 : FirstMismatchFrame - ServerWakeFrame);
	const int32 ServerSleepAgainFrame = ServerWakeFrame == INDEX_NONE ? INDEX_NONE : BodyProbes::FindFirstFrameWithSleep(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, ServerWakeFrame, LastFrame, /*bSleeping*/ true);
	LogValue(TEXT("ServerSleepAgainAfterWakeFrames"), ServerSleepAgainFrame == INDEX_NONE ? -1 : ServerSleepAgainFrame - ServerWakeFrame);
	for (int32 ResimIndex = NumOwnerResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		LogValue(TEXT("OwnerResimStartAfterWakeFrames"), Recorder.GetResim(OwnerWorld, ResimIndex).StartServerFrame - ServerWakeFrame);
	}
	Check(*FString::Printf(TEXT("%s.2"), CaseId), NumFramesCompared > 0 && NumSleepMismatches == 0,
		FString::Printf(TEXT("over the %d frames from the wake the owner has the body awake as the server has on %d of them"), NumFramesCompared, NumFramesCompared - NumSleepMismatches));

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const double BodyErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
	const double PawnErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Pawn, OwnerClient);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
	LogValue(TEXT("PawnErrorCm"), PawnErrorCm);
	Check(*FString::Printf(TEXT("%s.3"), CaseId), NumOwnerResims <= MaxPawnPushResims, FString::Printf(TEXT("the owner resimulated %d times from the push to the end (ceiling %d)"), NumOwnerResims, MaxPawnPushResims));
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*FString::Printf(TEXT("%s.4"), CaseId), BodyErrorCm <= RestRule::RestCm && PawnErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("at the end the body rests %.3f cm and the pawn %.3f cm from the server's on the owner; within %.1f cm expected"), BodyErrorCm, PawnErrorCm, RestRule::RestCm));
	}

	Recorder.AddRowsToHash(RecorderHash, PushFrame);
}

void FNetPhysFlowSleepSpec::RunRewindToBeforeSleep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Resimulation };
	TArray<FSleeper> Bodies;
	if (!StartRestingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	const FNetPhysBodyId Body = Bodies[0].Body;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** The owner falls asleep by its own simulation a few frames after the server; the request follows on the next frame, while that frame is inside the rewind window. */
	const bool bOwnerAsleep = AreAsleep(Bodies, OwnerWorld) || Fixture.TickUntil([this, Bodies, OwnerWorld]() { return AreAsleep(Bodies, OwnerWorld); }, 60);
	const int32 OwnerUpcomingFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 OwnerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Body, OwnerUpcomingFrame - 300, OwnerUpcomingFrame, /*bSleeping*/ true);
	const int32 Depth = OwnerUpcomingFrame - OwnerSleepFrame + 5;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	LogValue(TEXT("OwnerResimsBeforeRequest"), NumResimsBefore);
	LogValue(TEXT("RequestDepth"), Depth);
	if (!Check(TEXT("SLP-04a.Script"), bOwnerAsleep && OwnerSleepFrame != INDEX_NONE && Depth <= 28, FString::Printf(TEXT("the owner has the body asleep from server frame %d, %d frames before its next step: inside the rewind window"), OwnerSleepFrame, Depth - 5)))
	{
		return;
	}
	Fixture.RequestResim(Body, OwnerClient, Depth);
	Fixture.TickPhysicsFrames(60);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	Check(TEXT("SLP-04a.Script"), NumResims >= 1 && Resim.StartServerFrame < OwnerSleepFrame,
		FString::Printf(TEXT("the owner resimulated %d times, first from server frame %d, before the frame %d it fell asleep on"), NumResims, Resim.StartServerFrame, OwnerSleepFrame));

	int32 NumFramesCompared = 0;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, Resim.StartServerFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	const bool bOwnerAsleepAtEnd = AreAsleep(Bodies, OwnerWorld);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("SLP-04a.1"), NumFramesCompared > 0 && ErrorCm <= ToleranceCm && bOwnerAsleepAtEnd,
		FString::Printf(TEXT("after a resimulation from before the sleep the owner is at most %.3f cm from the server over %d frames (tolerance %.1f cm) and has the body asleep (%d)"), ErrorCm, NumFramesCompared, ToleranceCm, bOwnerAsleepAtEnd ? 1 : 0));

	Recorder.AddRowsToHash(RecorderHash, OwnerSleepFrame);
}

void FNetPhysFlowSleepSpec::RunRewindToBeforeWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A sleeping body and, half a body width from it, a pusher that never sleeps. A force every world applies on the same frames drives the pusher into the body, so every world wakes the body in its own simulation and none needs a resimulation for it. */
	FNetPhysBodyParams SleeperParams;
	SleeperParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	SleeperParams.bAllowSleep = true;
	FSleeper Sleeper;
	Sleeper.Body = Host.SpawnBody(SleeperParams);
	Sleeper.ModeName = TEXT("Resimulation");
	FNetPhysBodyParams PusherParams;
	PusherParams.Location = FVector(-3.0 * Host.GetBodyHalfHeight(), 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pusher = Host.SpawnBody(PusherParams);
	const FSleeper Sleepers[] = { Sleeper };
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !TickUntilAsleepOnServer(Sleepers, 300))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const int32 PushStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Pusher.Index;
	Push.Acceleration = FVector(1500.0, 0.0, 0.0);
	Push.StartServerFrame = PushStartFrame;
	Push.EndServerFrame = PushStartFrame + 20;
	Fixture.GetRecorder().AddScriptedForce(Push);
	const int32 NumResimsBeforePush = Recorder.NumResims(OwnerWorld);

	/** Until the server has simulated 18 frames of the push: the owner, ahead of it, woke the body a dozen frames ago. */
	Fixture.TickPhysicsFrames(30 + 18);
	const int32 OwnerUpcomingFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 OwnerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Sleeper.Body, PushStartFrame, OwnerUpcomingFrame, /*bSleeping*/ false, ENetPhysPass::First);
	const int32 NumResimsBeforeRequest = Recorder.NumResims(OwnerWorld);
	const int32 Depth = OwnerUpcomingFrame - OwnerWakeFrame + 5;
	LogValue(TEXT("OwnerWakeAfterPushStartFrames"), OwnerWakeFrame == INDEX_NONE ? -1 : OwnerWakeFrame - PushStartFrame);
	LogValue(TEXT("OwnerResimsBeforeRequest"), NumResimsBeforeRequest - NumResimsBeforePush);
	LogValue(TEXT("RequestDepth"), Depth);
	if (!Check(TEXT("SLP-04b.Script"), OwnerWakeFrame != INDEX_NONE && Depth <= 28 && NumResimsBeforeRequest == NumResimsBeforePush,
		FString::Printf(TEXT("the owner woke the body in its own simulation of server frame %d, %d frames before its next step, with %d resimulations since the push began (none expected)"), OwnerWakeFrame, Depth - 5, NumResimsBeforeRequest - NumResimsBeforePush)))
	{
		return;
	}
	Fixture.RequestResim(Sleeper.Body, OwnerClient, Depth);
	/** Eight seconds: the push is over and both bodies have come to rest, the body against a pusher that never sleeps. */
	Fixture.TickPhysicsFrames(240);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforeRequest;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBeforeRequest);
	Check(TEXT("SLP-04b.Script"), NumResims >= 1 && Resim.StartServerFrame < OwnerWakeFrame,
		FString::Printf(TEXT("the owner resimulated %d times after the request, first from server frame %d, before the frame %d it woke the body on"), NumResims, Resim.StartServerFrame, OwnerWakeFrame));

	const bool bOwnerAsleep = AreAsleep(Sleepers, OwnerWorld);
	const bool bServerAsleep = AreAsleep(Sleepers, FNetPhysFixture::ServerWorldIndex);
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
	const double PusherErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Pusher, OwnerClient);
	FNetPhysStateRow ServerRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Sleeper.Body, ServerRow);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ServerMovedCm"), ServerRow.Position.X);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	LogValue(TEXT("PusherErrorCm"), PusherErrorCm);
	Check(TEXT("SLP-04b.Script"), ServerRow.Position.X >= 10.0, FString::Printf(TEXT("the pusher moved the body %.1f cm on the server, at least 10 cm expected"), ServerRow.Position.X));

	Check(TEXT("SLP-04b.1"), ErrorCm <= RestRule::RestCm && PusherErrorCm <= RestRule::RestCm && bOwnerAsleep == bServerAsleep,
		FString::Printf(TEXT("after a resimulation from before the wake the body rests %.3f cm and the pusher %.3f cm from the server's on the owner (within %.1f cm expected), the body asleep %d against the server's %d"),
			ErrorCm, PusherErrorCm, RestRule::RestCm, bOwnerAsleep ? 1 : 0, bServerAsleep ? 1 : 0));

	Recorder.AddRowsToHash(RecorderHash, PushStartFrame);
}

void FNetPhysFlowSleepSpec::RunSleepThroughReplication(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Bodies that never fall asleep by themselves, floating at rest: on a client only replication can put one to sleep. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FSleeper> Bodies;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		BodyParams.bEnableGravity = false;
		FSleeper& Sleeper = Bodies.AddDefaulted_GetRef();
		Sleeper.Body = Host.SpawnBody(BodyParams);
		Sleeper.ModeName = Modes[ModeIndex] == EPhysicsReplicationMode::Default ? TEXT("Default") : (Modes[ModeIndex] == EPhysicsReplicationMode::PredictiveInterpolation ? TEXT("PredictiveInterpolation") : TEXT("Resimulation"));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 SleepFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	for (const FSleeper& Sleeper : Bodies)
	{
		Host.PutBodyToSleep(Sleeper.Body, FNetPhysFixture::ServerWorldIndex);
	}
	constexpr int32 NumFrames = 120;
	Fixture.TickPhysicsFrames(NumFrames);
	Check(TEXT("SLP-07.Script"), AreAsleep(Bodies, FNetPhysFixture::ServerWorldIndex), TEXT("the server has every body asleep 120 frames after it put them to sleep"));

	int32 NumOwnerFramesAsleep[UE_ARRAY_COUNT(Modes)] = {};
	for (int32 ModeIndex = 0; ModeIndex < Bodies.Num(); ++ModeIndex)
	{
		for (int32 ServerFrame = SleepFrame; ServerFrame < SleepFrame + NumFrames; ++ServerFrame)
		{
			FNetPhysStateRow OwnerRow;
			NumOwnerFramesAsleep[ModeIndex] += (Fixture.GetRecorder().FindState(OwnerWorld, Bodies[ModeIndex].Body.Index, ServerFrame, ENetPhysPass::Last, OwnerRow) && OwnerRow.bSleeping) ? 1 : 0;
		}
		LogValue(*FString::Printf(TEXT("OwnerFramesAsleep.%s"), Bodies[ModeIndex].ModeName), NumOwnerFramesAsleep[ModeIndex]);
	}

	Check(TEXT("SLP-07.1"), NumOwnerFramesAsleep[0] >= NumFrames / 2, FString::Printf(TEXT("the Default body was asleep on the owner on %d of the %d frames after the server put it to sleep, at least half expected: replication puts a body that is where its target is to sleep"), NumOwnerFramesAsleep[0], NumFrames));
	Check(TEXT("SLP-07.2"), NumOwnerFramesAsleep[1] >= NumFrames / 2, FString::Printf(TEXT("the PredictiveInterpolation body was asleep on the owner on %d of the %d frames, at least half expected: replication can put this body to sleep"), NumOwnerFramesAsleep[1], NumFrames));

	HashRows(Bodies, SleepFrame);
}

void FNetPhysFlowSleepSpec::RunClientSideWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bFakeTargetOnWake, bool bJudgeReason)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.PredictiveInterpolation.FakeTargetOnClientWakeUp"), bFakeTargetOnWake ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Mode = EPhysicsReplicationMode::PredictiveInterpolation;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	FSleeper Sleeper;
	Sleeper.Body = Host.SpawnBody(BodyParams);
	Sleeper.ModeName = TEXT("PredictiveInterpolation");
	const FSleeper Sleepers[] = { Sleeper };
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !TickUntilAsleepOnServer(Sleepers, 300))
	{
		return;
	}
	const TCHAR* CaseId = bJudgeReason ? TEXT("SLP-08b") : TEXT("SLP-08a");
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	/** The fake target is made when the game thread is told of the wake, and it is told only of a body that reports its wake events. */
	Host.StartCountingBodyEvents(Sleeper.Body, OwnerWorld);
	Fixture.TickPhysicsFrames(60);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** A client-made state is taken only by a body that has no target, so the server goes silent and the owner drops the target it holds. */
	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickPhysicsFrames(10);
	Host.SetBodyMode(Sleeper.Body, OwnerWorld, EPhysicsReplicationMode::PredictiveInterpolation);
	Fixture.TickPhysicsFrames(5);
	FNetPhysBodyStatus StatusBefore;
	const bool bHasStatusBefore = Host.GetStatus(Sleeper.Body, OwnerClient, StatusBefore);
	const bool bOwnerAsleepBefore = AreAsleep(Sleepers, OwnerWorld);
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bHasStatusBefore && !StatusBefore.bHasReplicationTarget && bOwnerAsleepBefore,
		FString::Printf(TEXT("before the wake the owner has the body asleep (%d) and without a replication target (target %d)"), bOwnerAsleepBefore ? 1 : 0, StatusBefore.bHasReplicationTarget ? 1 : 0)))
	{
		return;
	}

	Fixture.ResetStatusSummaries();
	const int32 WakeOwnerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.AddBodyImpulse(Sleeper.Body, OwnerWorld, FVector(400.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	const int32 OwnerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Sleeper.Body, WakeOwnerFrame - 2, WakeOwnerFrame + 30, /*bSleeping*/ false, ENetPhysPass::First);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Sleeper.Body, OwnerClient);
	const bool bOwnerAsleepAfter = AreAsleep(Sleepers, OwnerWorld);
	const double OffsetCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
	LogValue(TEXT("OwnerWakeAfterImpulseFrames"), OwnerWakeFrame == INDEX_NONE ? -1 : OwnerWakeFrame - WakeOwnerFrame);
	LogValue(TEXT("OwnerWakeEvents"), Host.GetBodyEventCounts(Sleeper.Body, OwnerWorld).NumWakes);
	LogValue(TEXT("FramesWithTarget"), Summary.NumPollsWithTarget);
	LogValue(TEXT("EffectiveModesSeen"), Summary.EffectiveModesSeen);
	LogValue(TEXT("FallbackReasonsSeen"), Summary.FallbackReasonsSeen);
	LogValue(TEXT("ResultsSeen"), Summary.ResultsSeen);
	LogValue(TEXT("OwnerAsleepAfter"), bOwnerAsleepAfter ? 1 : 0);
	LogValue(TEXT("OwnerOffsetCm"), OffsetCm);
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), OwnerWakeFrame != INDEX_NONE, TEXT("the impulse woke the body on the owner"));

	if (bJudgeReason)
	{
		Check(TEXT("SLP-08b.1"), Summary.NumPollsWithTarget > 0 && Summary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::NoServerFrame),
			FString::Printf(TEXT("the status of the body woken on the owner names the reason NoServerFrame (%d frames with a target, fallback reasons seen 0x%x)"), Summary.NumPollsWithTarget, Summary.FallbackReasonsSeen));
	}
	else
	{
		Check(TEXT("SLP-08a.1"), Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation),
			FString::Printf(TEXT("the body woken on the owner got a replication target that runs as PredictiveInterpolation (%d frames with a target, modes seen 0x%x)"), Summary.NumPollsWithTarget, Summary.EffectiveModesSeen));
		Check(TEXT("SLP-08a.2"), bOwnerAsleepAfter && OffsetCm <= MaxFakeTargetOffsetCm,
			FString::Printf(TEXT("90 frames after the wake the body is asleep on the owner again (%d) and %.3f cm from where it rests on the server; at most %.1f cm expected, the pose it was woken at"), bOwnerAsleepAfter ? 1 : 0, OffsetCm, MaxFakeTargetOffsetCm));
	}

	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, false);
	Fixture.TickPhysicsFrames(90);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Sleeper.Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	Check(*FString::Printf(TEXT("%s.3"), CaseId), ErrorAtEndCm <= ToleranceCm, FString::Printf(TEXT("once the server's states arrive again the body is %.3f cm from the server's; tolerance %.1f cm"), ErrorAtEndCm, ToleranceCm));

	HashRows(Sleepers, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
