// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Sleep, bodies at rest whose sleep differs between the server and a client while nothing else does: what the difference costs. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSleepRestSpec, "Flow.Sleep", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** True when the world's newest row of the body has it asleep. */
	bool IsAsleep(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const;
	/** Logs under Stage how often each client resimulated since the counts given, and returns the larger of the two. */
	int32 LogResimsSince(const TCHAR* Stage, int32 NumOwnerBefore, int32 NumObserverBefore);
	/** SLP-09: a Resimulation box asleep on the server, resting against a box that has no replication target. */
	void RunBesideUnreplicatedBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SLP-10: a Resimulation box at rest that the server alone never lets sleep. */
	void RunAwakeOnServerOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SLP-11: a Resimulation box that cannot fall asleep by itself, put to sleep on the server; its control runs it with np2.Resim.ResimulateSleepDesync 0. */
	void RunAsleepOnServerOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bSettleSleepMismatch);

	/** What SLP-12 runs its box under. */
	enum class ESettling : uint8
	{
		/** The engine's settings as they are; the server goes on sending the state of its sleeping box. */
		Plain,
		/** The server's box goes dormant once it sleeps: the clients get its sleeping state a few times and then nothing. */
		ServerGoesSilent,
		/** A box that may sleep, on a floor, with the server's asleep before the owner's copy slides off. */
		OnFloor,
	};

	/** SLP-12: the owner alone has its copy a few centimetres off and still moving when the server has its box asleep. */
	void RunSettlingOffPlace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, ESettling Settling);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 ServerWorld = 0;
	static constexpr int32 OwnerWorld = 1;
	static constexpr int32 ObserverWorld = 2;
	/** Server frames from the server's sleep to a client's in SLP-11: the client's lead and the way there, 10 in the first clean run, times 1.5. */
	static constexpr int32 MaxSleepLagFrames = 15;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSleepRestSpec)

void FNetPhysFlowSleepRestSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("SLP-09 A sleeping body resting against a body without replication costs no resimulation"), [this, Context]()
		{
			RunBesideUnreplicatedBody(Context);
		}, Needs);

		Case(TEXT("SLP-10 A resting body the server alone keeps awake costs no resimulation"), [this, Context]()
		{
			RunAwakeOnServerOnly(Context);
		}, Needs);

		Case(TEXT("SLP-11 A resting body that only replication can put to sleep sleeps where the server has it asleep, without a resimulation"), [this, Context]()
		{
			RunAsleepOnServerOnly(Context, /*bSettleSleepMismatch*/ true);
		}, Needs);

		Case(TEXT("SLP-12a A body a few centimetres off and still settling when the server's falls asleep ends where the server has it"), [this, Context]()
		{
			RunSettlingOffPlace(Context, TEXT("SLP-12a"), ESettling::Plain);
		}, Needs);

		Case(TEXT("SLP-12c A body off and still settling when the server's falls asleep and goes silent ends where the server has it"), [this, Context]()
		{
			RunSettlingOffPlace(Context, TEXT("SLP-12c"), ESettling::ServerGoesSilent);
		}, Needs);

		Case(TEXT("SLP-12d A body on a floor that slides to rest off its place while the server's sleeps ends where the server has it"), [this, Context]()
		{
			RunSettlingOffPlace(Context, TEXT("SLP-12d"), ESettling::OnFloor);
		}, Needs);

		Control(TEXT("SLP-11"), { TEXT("SLP-11.1") }, [this, Context]()
		{
			RunAsleepOnServerOnly(Context, /*bSettleSleepMismatch*/ false);
		}, Needs);
	});
}

bool FNetPhysFlowSleepRestSpec::IsAsleep(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysStateRow Row;
	return BodyProbes::FindLatestState(Fixture, WorldIndex, Body, Row) && Row.bSleeping;
}

int32 FNetPhysFlowSleepRestSpec::LogResimsSince(const TCHAR* Stage, int32 NumOwnerBefore, int32 NumObserverBefore)
{
	const int32 NumOwner = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerBefore;
	const int32 NumObserver = Fixture.GetRecorder().NumResims(ObserverWorld) - NumObserverBefore;
	LogValue(*FString::Printf(TEXT("Resims.%s.Owner"), Stage), NumOwner);
	LogValue(*FString::Printf(TEXT("Resims.%s.Observer"), Stage), NumObserver);
	return FMath::Max(NumOwner, NumObserver);
}

void FNetPhysFlowSleepRestSpec::RunBesideUnreplicatedBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Host.SpawnFloor(0.0f);

	/** Two boxes on the floor, face against face. The neighbour's movement is not replicated: every machine simulates it on its own and no client has a target for it. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	FNetPhysBodyParams NeighbourParams = BodyParams;
	NeighbourParams.Location = FVector(0.0, 2.0 * BodyParams.HalfExtent.Y, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Neighbour = Host.SpawnBody(NeighbourParams);
	Host.SetBodyReplicatesMovement(Neighbour, false);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const bool bServerAsleep = Fixture.TickUntil([this, Body, Neighbour]() { return IsAsleep(Body, ServerWorld) && IsAsleep(Neighbour, ServerWorld); }, 300);
	if (!Check(TEXT("SLP-09.Script"), bServerAsleep, TEXT("the server has both boxes asleep within 300 engine frames")))
	{
		return;
	}

	/** Three seconds from the frame the server fell asleep: a client comes to rest by its own simulation, a few frames apart from the server. */
	int32 NumOwnerBefore = Recorder.NumResims(OwnerWorld);
	int32 NumObserverBefore = Recorder.NumResims(ObserverWorld);
	Fixture.TickFrames(90);
	const int32 NumResimsComingToRest = LogResimsSince(TEXT("ComingToRest"), NumOwnerBefore, NumObserverBefore);
	LogValue(TEXT("ComingToRest.OwnerAsleep"), IsAsleep(Body, OwnerWorld) ? 1 : 0);
	LogValue(TEXT("ComingToRest.ObserverAsleep"), IsAsleep(Body, ObserverWorld) ? 1 : 0);

	/** Each client alone nudges its neighbour against the box, which wakes both there; the server's stay asleep. */
	FNetPhysStateRow ServerRowBefore;
	BodyProbes::FindLatestState(Fixture, ServerWorld, Body, ServerRowBefore);
	Host.AddBodyImpulse(Neighbour, OwnerWorld, FVector(0.0, -3.0, 0.0));
	Host.AddBodyImpulse(Neighbour, ObserverWorld, FVector(0.0, -3.0, 0.0));
	const int32 NudgeFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	NumOwnerBefore = Recorder.NumResims(OwnerWorld);
	NumObserverBefore = Recorder.NumResims(ObserverWorld);
	Fixture.TickFrames(90);
	const int32 NumResimsAfterNudge = LogResimsSince(TEXT("AfterNudge"), NumOwnerBefore, NumObserverBefore);
	const int32 OwnerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Body, NudgeFrame - 30, NudgeFrame + 90, /*bSleeping*/ false, ENetPhysPass::First);
	const int32 ServerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, ServerWorld, Body, NudgeFrame - 30, NudgeFrame + 90, /*bSleeping*/ false);
	LogValue(TEXT("OwnerWakeAfterNudgeFrames"), OwnerWakeFrame == INDEX_NONE ? -1000 : OwnerWakeFrame - NudgeFrame);
	if (!Check(TEXT("SLP-09.Script"), OwnerWakeFrame != INDEX_NONE && ServerWakeFrame == INDEX_NONE,
		FString::Printf(TEXT("the nudge woke the box on the owner (first awake on server frame %d) and the server's stayed asleep (first awake on %d, -1 expected)"), OwnerWakeFrame, ServerWakeFrame)))
	{
		return;
	}

	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	const bool bOwnerAsleep = IsAsleep(Body, OwnerWorld);
	const bool bObserverAsleep = IsAsleep(Body, ObserverWorld);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	Check(TEXT("SLP-09.1"), NumResimsComingToRest == 0 && NumResimsAfterNudge == 0,
		FString::Printf(TEXT("a client resimulated at most %d times in the 3 s after the server fell asleep and %d times in the 3 s after its neighbour was nudged (none expected: the box is where the server has it and differs in sleep alone)"), NumResimsComingToRest, NumResimsAfterNudge));
	Check(TEXT("SLP-09.2"), bOwnerAsleep && bObserverAsleep && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("3 s after the nudge the box sleeps on the owner (%d) and on the observer (%d), %.3f cm and %.3f cm from the server's (asleep on both, within %.1f cm expected)"),
			bOwnerAsleep ? 1 : 0, bObserverAsleep ? 1 : 0, OwnerErrorCm, ObserverErrorCm, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysFlowSleepRestSpec::RunAwakeOnServerOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Host.SpawnFloor(0.0f);

	/** A box that may sleep, at rest on the floor. The server alone gives its copy a sleep policy of never: a consumer whose machines do not share one policy. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	Host.SetBodyNeverSleeps(Body, ServerWorld, true);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const bool bClientsAsleep = Fixture.TickUntil([this, Body]() { return IsAsleep(Body, OwnerWorld) && IsAsleep(Body, ObserverWorld); }, 300);
	FNetPhysStateRow ServerRow;
	const bool bServerAwake = BodyProbes::FindLatestState(Fixture, ServerWorld, Body, ServerRow) && !ServerRow.bSleeping && ServerRow.bNeverSleep;
	if (!Check(TEXT("SLP-10.Script"), bClientsAsleep && bServerAwake,
		FString::Printf(TEXT("both clients have the box asleep within 300 engine frames (%d) while the server has it awake under a sleep policy of never (%d)"), bClientsAsleep ? 1 : 0, bServerAwake ? 1 : 0)))
	{
		return;
	}

	/** Five seconds at rest: awake on the server, asleep by its material on the clients. */
	const int32 NumOwnerBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverBefore = Recorder.NumResims(ObserverWorld);
	Fixture.TickFrames(150);
	const int32 NumResims = LogResimsSince(TEXT("AtRest"), NumOwnerBefore, NumObserverBefore);
	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	const bool bServerAwakeAtEnd = !IsAsleep(Body, ServerWorld);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerAsleepAtEnd"), IsAsleep(Body, OwnerWorld) ? 1 : 0);
	LogValue(TEXT("ObserverAsleepAtEnd"), IsAsleep(Body, ObserverWorld) ? 1 : 0);
	Check(TEXT("SLP-10.Script"), bServerAwakeAtEnd, TEXT("the server still has the box awake after the 5 s at rest"));
	Check(TEXT("SLP-10.1"), NumResims == 0,
		FString::Printf(TEXT("a client resimulated at most %d times in 5 s with the box at rest, awake on the server and asleep on the client (none expected: the two differ in sleep alone)"), NumResims));
	Check(TEXT("SLP-10.2"), OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("after the 5 s the box rests %.3f cm from the server's on the owner and %.3f cm on the observer (within %.1f cm expected)"), OwnerErrorCm, ObserverErrorCm, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysFlowSleepRestSpec::RunAsleepOnServerOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bSettleSleepMismatch)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ResimulateSleepDesync"), bSettleSleepMismatch ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** A box that never falls asleep by itself, floating at rest: a client has it awake where the server has it until replication puts it to sleep. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}
	const int32 SleepFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumOwnerBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverBefore = Recorder.NumResims(ObserverWorld);
	Host.PutBodyToSleep(Body, ServerWorld);
	constexpr int32 NumFrames = 90;
	Fixture.TickPhysicsFrames(NumFrames);
	if (!Check(TEXT("SLP-11.Script"), IsAsleep(Body, ServerWorld), TEXT("the server has the box asleep 90 frames after it put it to sleep")))
	{
		return;
	}

	const int32 NumResims = LogResimsSince(TEXT("AfterSleep"), NumOwnerBefore, NumObserverBefore);
	const int32 OwnerSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, OwnerWorld, Body, SleepFrame, SleepFrame + NumFrames, /*bSleeping*/ true);
	const int32 ObserverSleepFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, ObserverWorld, Body, SleepFrame, SleepFrame + NumFrames, /*bSleeping*/ true);
	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	LogValue(TEXT("OwnerSleepAfterServerFrames"), OwnerSleepFrame == INDEX_NONE ? -1000 : OwnerSleepFrame - SleepFrame);
	LogValue(TEXT("ObserverSleepAfterServerFrames"), ObserverSleepFrame == INDEX_NONE ? -1000 : ObserverSleepFrame - SleepFrame);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	Check(TEXT("SLP-11.1"), IsAsleep(Body, OwnerWorld) && IsAsleep(Body, ObserverWorld) && OwnerSleepFrame != INDEX_NONE && ObserverSleepFrame != INDEX_NONE && OwnerSleepFrame - SleepFrame <= MaxSleepLagFrames && ObserverSleepFrame - SleepFrame <= MaxSleepLagFrames,
		FString::Printf(TEXT("the box sleeps on the owner from %d server frames after the server put it to sleep and on the observer from %d (asleep on both within %d frames expected: -1000 is never)"),
			OwnerSleepFrame == INDEX_NONE ? -1000 : OwnerSleepFrame - SleepFrame, ObserverSleepFrame == INDEX_NONE ? -1000 : ObserverSleepFrame - SleepFrame, MaxSleepLagFrames));
	Check(TEXT("SLP-11.2"), NumResims == 0 && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("a client resimulated at most %d times for it and has the box %.3f cm (owner) and %.3f cm (observer) from the server's (no resimulation and within %.1f cm expected: the box rests where the server has it)"), NumResims, OwnerErrorCm, ObserverErrorCm, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, SleepFrame);
}

void FNetPhysFlowSleepRestSpec::RunSettlingOffPlace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, ESettling Settling)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const bool bOnFloor = Settling == ESettling::OnFloor;

	/** Floating, the box cannot fall asleep by itself and a drag brings a drift to rest within a centimetre; on the floor it may sleep and friction stops it. */
	FNetPhysBodyParams BodyParams;
	if (bOnFloor)
	{
		Host.SpawnFloor(0.0f);
		BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
		BodyParams.bAllowSleep = true;
	}
	else
	{
		BodyParams.Location = FVector(0.0, 0.0, 300.0);
		BodyParams.bEnableGravity = false;
		BodyParams.LinearDamping = 2.0f;
	}
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}
	if (bOnFloor)
	{
		const bool bAsleepEverywhere = Fixture.TickUntil([this, Body]() { return IsAsleep(Body, ServerWorld) && IsAsleep(Body, OwnerWorld) && IsAsleep(Body, ObserverWorld); }, 300);
		if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bAsleepEverywhere, TEXT("the box is asleep on every machine within 300 engine frames")) || !Fixture.TickPhysicsFrames(30))
		{
			return;
		}
	}

	/** The owner alone has its box 5 cm off and moving on at 2 cm/s, a speed under the resimulation velocity threshold; floating, the server puts its box to sleep at that moment. */
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumOwnerBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverBefore = Recorder.NumResims(ObserverWorld);
	FNetPhysPerturbation Perturbation;
	Perturbation.Position = FVector(5.0, 0.0, 0.0);
	Perturbation.LinearVelocity = FVector(2.0, 0.0, 0.0);
	Fixture.PerturbOnClient(Body, OwnerClient, Perturbation);
	if (!bOnFloor)
	{
		Host.PutBodyToSleep(Body, ServerWorld);
	}
	if (Settling == ESettling::ServerGoesSilent)
	{
		Fixture.TickFrames(4);
		Host.SetBodyDormant(Body, true);
	}
	Fixture.TickFrames(10);
	FNetPhysReceivedMovement EarlyMovement;
	const bool bHasEarlyMovement = Host.GetReceivedMovement(Body, OwnerClient, EarlyMovement);
	const double OwnerErrorEarlyCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient, 1);
	FNetPhysStateRow EarlyRow;
	const double OwnerSpeedEarly = BodyProbes::FindLatestState(Fixture, OwnerWorld, Body, EarlyRow) ? EarlyRow.LinearVelocity.Size() : -1.0;
	LogValue(TEXT("OwnerErrorEarlyCm"), OwnerErrorEarlyCm);
	LogValue(TEXT("OwnerSpeedEarly"), OwnerSpeedEarly);
	LogValue(TEXT("OwnerReceivedSleepEarly"), (bHasEarlyMovement && EarlyMovement.bSleeping) ? 1 : 0);
	Fixture.TickFrames(110);

	FNetPhysReceivedMovement LateMovement;
	const bool bHasLateMovement = Host.GetReceivedMovement(Body, OwnerClient, LateMovement);
	LogValue(TEXT("OwnerReceivedFramesAfterEarly"), (bHasEarlyMovement && bHasLateMovement) ? LateMovement.ServerFrame - EarlyMovement.ServerFrame : -1);
	const bool bServerAsleep = IsAsleep(Body, ServerWorld);
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bServerAsleep && bHasLateMovement && LateMovement.bSleeping,
		FString::Printf(TEXT("the server has its box asleep (%d) and the owner has received a state of it that says so (%d)"), bServerAsleep ? 1 : 0, (bHasLateMovement && LateMovement.bSleeping) ? 1 : 0)))
	{
		return;
	}

	const int32 NumResims = LogResimsSince(TEXT("Scene"), NumOwnerBefore, NumObserverBefore);
	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	const bool bOwnerAsleep = IsAsleep(Body, OwnerWorld);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerAsleep"), bOwnerAsleep ? 1 : 0);
	Check(*FString::Printf(TEXT("%s.1"), CaseId), bOwnerAsleep && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("4 s after the owner had its box 5 cm off and still moving, the owner's box is asleep (%d) %.3f cm from the server's and the observer's %.3f cm, after %d resimulations of a client at most (asleep within %.1f cm expected)"),
			bOwnerAsleep ? 1 : 0, OwnerErrorCm, ObserverErrorCm, NumResims, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
