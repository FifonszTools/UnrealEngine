// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"
#include "NetPhysTickRows.h"
#include "ServerPhysicsCatchUpSubsystem.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Tick, the rows that need the application's delta time or a second connection: the server catch-up after a hitch, and late joiners. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickOwedSpec, "Flow.Tick", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What the server's catch-up and its solver did in one fixture frame. */
	struct FCatchUpFrame
	{
		double DebtSeconds = 0.0;
		bool bLockedDown = false;
		int32 NumSteps = 0;
		/** The scale the catch-up left on the scene: what the next frame's physics time is multiplied by. */
		float Scale = 1.0f;
	};

	/** Sets the fixture up with the application's delta time following each world, synced, and the catch-up as given. Null when a set-up check failed. */
	const UServerPhysicsCatchUpSubsystem* SetUpCatchUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCatchUpEnabled);
	/** Ticks one frame and reads the catch-up and the server's steps after it. */
	FCatchUpFrame TickCatchUpFrame(const UServerPhysicsCatchUpSubsystem& CatchUp);
	/** TCK-14 with the catch-up as given; its control runs it with the catch-up off. */
	void RunServerCatchUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCatchUpEnabled);
	void RunServerCatchUpLockDown(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLateJoinerDuringResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReconnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunStepCapWithPendingTask(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Judges a client that connected after the others: its offset assigned within the handshake's time (check .1), its lead on target (.2), its physics thread on the same frames (.3). False when the offset was not assigned. */
	bool CheckJoinerSynced(const TCHAR* IdPrefix, int32 JoinerClient, int32 ConnectedFrame);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	/** The baseline pins the handshake interval at 100 ms and the buffer at 90 ms. */
	static constexpr float HandshakeIntervalSeconds = 0.1f;
	static constexpr float BufferSeconds = 0.09f;
	/** The longest frame a world passes on to its physics: the engine's default clamp of the frame time. */
	static constexpr double WorldClampSeconds = 0.4;
	/** The engine's defaults of the catch-up: the debt it accepts and the extra steps it runs per frame. */
	static constexpr double MaxDebtSeconds = 0.5;
	static constexpr int32 MaxExtraStepsPerFrame = 2;
	/** The share of a frame the clients are credited with while there is debt: one minus the lowest time dilation of the baseline. */
	static constexpr double ClientCreditPerFrame = 0.25;
	static constexpr double DebtToleranceSeconds = 0.001;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTickOwedSpec)

void FNetPhysFlowTickOwedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-14 Server catch-up after a hitch"), [this, Context]()
		{
			RunServerCatchUp(Context, /*bCatchUpEnabled*/ true);
		});

		Control(TEXT("TCK-14"), { TEXT("TCK-14.1"), TEXT("TCK-14.2") }, [this, Context]()
		{
			RunServerCatchUp(Context, /*bCatchUpEnabled*/ false);
		});

		Case(TEXT("TCK-14b Server catch-up locks down at its largest debt"), [this, Context]()
		{
			RunServerCatchUpLockDown(Context);
		});

		Case(TEXT("TCK-07e A client disconnects and another connects in its place"), [this, Context]()
		{
			RunReconnect(Context);
		});
	});

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-07d Late joiner while another client resimulates"), [this, Context]()
		{
			RunLateJoinerDuringResims(Context);
		}, ENetPhysHostCapability::Body);
	});

	/** Under this driver a physics step runs on a worker thread, so one can be left in flight; a run does not repeat, and the case feeds no recorder hash. */
	const FName ThreadedDriver[] = { GetStockThreadedDriverName() };
	ForEachDriverOf(ThreadedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("TCK-17b A client frame needing 5 steps with a step still in flight"), [this, Context]()
		{
			RunStepCapWithPendingTask(Context);
		});
	});
}

const UServerPhysicsCatchUpSubsystem* FNetPhysFlowTickOwedSpec::SetUpCatchUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCatchUpEnabled)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.bSetAppDeltaTime = true;
	Options.CVars.Add({ TEXT("p.ServerCatchUp.Enabled"), bCatchUpEnabled ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options) || !Fixture.TickUntilSynced())
	{
		return nullptr;
	}
	Fixture.TickFrames(60);
	const UWorld* ServerWorld = Fixture.GetServerWorld();
	const UServerPhysicsCatchUpSubsystem* CatchUp = ServerWorld ? ServerWorld->GetSubsystem<UServerPhysicsCatchUpSubsystem>() : nullptr;
	const bool bIsDedicatedServer = ServerWorld != nullptr && ServerWorld->GetNetMode() == NM_DedicatedServer;
	if (!Check(TEXT("Setup.CatchUp"), CatchUp != nullptr && bIsDedicatedServer, FString::Printf(TEXT("the server world is a dedicated server (%d) with a catch-up subsystem (%d)"), bIsDedicatedServer ? 1 : 0, CatchUp != nullptr ? 1 : 0)))
	{
		return nullptr;
	}
	CA_ASSUME(CatchUp != nullptr);
	const bool bIdle = CatchUp->GetDebtSeconds() == 0.0 && !CatchUp->IsLockedDown();
	Check(TEXT("Setup.NoDebt"), bIdle, FString::Printf(TEXT("after 2 s of steady frames the server holds a debt of %.3f ms (none expected) and is locked down %d"), CatchUp->GetDebtSeconds() * 1000.0, CatchUp->IsLockedDown() ? 1 : 0));
	return CatchUp;
}

FNetPhysFlowTickOwedSpec::FCatchUpFrame FNetPhysFlowTickOwedSpec::TickCatchUpFrame(const UServerPhysicsCatchUpSubsystem& CatchUp)
{
	using namespace UE::NetPhysics::Tests;

	Fixture.TickFrames(1);
	FCatchUpFrame Frame;
	Frame.DebtSeconds = CatchUp.GetDebtSeconds();
	Frame.bLockedDown = CatchUp.IsLockedDown();
	Frame.NumSteps = TickRows::GetStepsInFrame(Fixture, FNetPhysFixture::ServerWorldIndex, Fixture.GetEngineFrame());
	Frame.Scale = FNetPhysFrameReader::ReadGameThread(Fixture.GetServerWorld(), Fixture.GetEngineFrame()).DeltaTimeScale;
	UE_LOGF(LogNetPhysicsTests, Display, "CatchUpFrame Path=%ls EngineFrame=%d DebtMs=%.3f LockedDown=%d ServerSteps=%d NextScale=%.4f", *GetTestFullName(), Fixture.GetEngineFrame(), Frame.DebtSeconds * 1000.0, Frame.bLockedDown ? 1 : 0, Frame.NumSteps, Frame.Scale);
	RecorderHash.Add(FMath::RoundToInt32(Frame.DebtSeconds * 100000.0));
	RecorderHash.Add(Frame.bLockedDown ? 1 : 0);
	RecorderHash.Add(Frame.NumSteps);
	return Frame;
}

void FNetPhysFlowTickOwedSpec::RunServerCatchUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCatchUpEnabled)
{
	using namespace UE::NetPhysics::Tests;

	const UServerPhysicsCatchUpSubsystem* CatchUp = SetUpCatchUp(Context, bCatchUpEnabled);
	if (CatchUp == nullptr)
	{
		return;
	}
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const double StepSeconds = static_cast<double>(Fixture.GetStepSeconds());
	const int32 StartFrame = Fixture.GetEngineFrame();
	const int32 LeadBefore = TickRows::GetLead(Fixture, OwnerClient);

	/** Eighteen frames in one on the server: 0.6 s, of which the world passes 0.4 s on to its physics and drops 0.2 s. */
	const int32 HitchFrames = 18;
	const double DroppedSeconds = static_cast<double>(HitchFrames) * StepSeconds - WorldClampSeconds;
	TickRows::TickHitch(Fixture, FNetPhysFixture::ServerWorldIndex, HitchFrames);
	const double DebtAfterHitch = CatchUp->GetDebtSeconds();
	const int32 HitchSteps = TickRows::GetStepsInFrame(Fixture, FNetPhysFixture::ServerWorldIndex, Fixture.GetEngineFrame());
	const int32 LeadAfterHitch = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("DebtAfterHitchMs"), DebtAfterHitch * 1000.0);
	LogValue(TEXT("DroppedMs"), DroppedSeconds * 1000.0);
	LogValue(TEXT("ServerStepsInHitchFrame"), HitchSteps);
	LogValue(TEXT("LeadBeforeHitch"), LeadBefore);
	LogValue(TEXT("LeadAfterHitch"), LeadAfterHitch);
	Check(TEXT("TCK-14.1"), FMath::Abs(DebtAfterHitch - DroppedSeconds) <= DebtToleranceSeconds && !CatchUp->IsLockedDown(),
		FString::Printf(TEXT("after a server frame of %.0f ms the debt is %.3f ms, expected the %.3f ms the world's frame time clamp dropped, and the server is locked down %d, expected not"), HitchFrames * StepSeconds * 1000.0, DebtAfterHitch * 1000.0, DroppedSeconds * 1000.0, CatchUp->IsLockedDown() ? 1 : 0));

	/** Each frame with debt gives the next frame up to two steps of extra physics time and credits the clients a quarter of a step, so 6 steps of debt are gone after three frames with 5.25 steps of extra time given. */
	const int32 NumRepayFrames = 12;
	int32 NumExtraSteps = 0;
	double ExtraStepsOfTime = 0.0;
	int32 MaxStepsPerFrame = 0;
	int32 NumFramesWithDebt = 0;
	int32 NumDebtIncreases = 0;
	double PreviousDebt = DebtAfterHitch;
	FCatchUpFrame LastFrame;
	for (int32 Index = 0; Index < NumRepayFrames; ++Index)
	{
		LastFrame = TickCatchUpFrame(*CatchUp);
		NumExtraSteps += LastFrame.NumSteps - 1;
		ExtraStepsOfTime += static_cast<double>(LastFrame.Scale) - 1.0;
		MaxStepsPerFrame = FMath::Max(MaxStepsPerFrame, LastFrame.NumSteps);
		NumFramesWithDebt += LastFrame.DebtSeconds > 0.0 ? 1 : 0;
		NumDebtIncreases += LastFrame.DebtSeconds > PreviousDebt ? 1 : 0;
		PreviousDebt = LastFrame.DebtSeconds;
	}
	const int32 DebtSteps = FMath::RoundToInt32(DroppedSeconds / StepSeconds);
	const int32 ExpectedFramesWithDebt = FMath::CeilToInt32(static_cast<double>(DebtSteps) / (static_cast<double>(MaxExtraStepsPerFrame) + ClientCreditPerFrame));
	const double ExpectedExtraStepsOfTime = static_cast<double>(DebtSteps) - ClientCreditPerFrame * static_cast<double>(ExpectedFramesWithDebt);
	/** The solver's accumulator can hold up to a step of time from before the repayment, so the whole steps run are the time given rounded down, or one more. */
	const int32 MinExtraSteps = FMath::FloorToInt32(ExpectedExtraStepsOfTime);
	LogValue(TEXT("ExtraServerSteps"), NumExtraSteps);
	LogValue(TEXT("ExtraServerStepsOfTime"), ExtraStepsOfTime);
	LogValue(TEXT("ExpectedExtraServerStepsOfTime"), ExpectedExtraStepsOfTime);
	LogValue(TEXT("MaxServerStepsPerFrame"), MaxStepsPerFrame);
	LogValue(TEXT("FramesWithDebt"), NumFramesWithDebt);
	Check(TEXT("TCK-14.2"), FMath::Abs(ExtraStepsOfTime - ExpectedExtraStepsOfTime) <= 0.01 && NumExtraSteps >= MinExtraSteps && NumExtraSteps <= MinExtraSteps + 1 && MaxStepsPerFrame == 1 + MaxExtraStepsPerFrame,
		FString::Printf(TEXT("in the %d frames after the hitch the server's physics was given %.3f steps of extra time, expected %.3f (%d steps of debt less a quarter step of client credit on each of %d frames); it ran %d steps more than frames, expected %d or %d, and at most %d steps in a frame, expected %d (one and the %d extra allowed)"),
			NumRepayFrames, ExtraStepsOfTime, ExpectedExtraStepsOfTime, DebtSteps, ExpectedFramesWithDebt, NumExtraSteps, MinExtraSteps, MinExtraSteps + 1, MaxStepsPerFrame, 1 + MaxExtraStepsPerFrame, MaxExtraStepsPerFrame));
	Check(TEXT("TCK-14.3"), LastFrame.DebtSeconds == 0.0 && LastFrame.Scale == 1.0f && NumDebtIncreases == 0 && !LastFrame.bLockedDown,
		FString::Printf(TEXT("%d frames after the hitch the debt is %.3f ms (none expected), the server's physics time scale %.4f (1 expected), and the debt grew on %d frames (none expected)"), NumRepayFrames, LastFrame.DebtSeconds * 1000.0, LastFrame.Scale, NumDebtIncreases));

	/** Not judged: what the server's catch-up leaves for the clients' time dilation to take out. */
	const int32 LeadAfterRepay = TickRows::GetLead(Fixture, OwnerClient);
	const int32 FramesToRecover = TickRows::TickUntilLeadIsOnTarget(Fixture, OwnerClient, LagFrames, BufferSeconds, 0, 600);
	LogValue(TEXT("LeadAfterRepay"), LeadAfterRepay);
	LogValue(TEXT("OwnerFramesToRecoverLead"), FramesToRecover);
	LogValue(TEXT("OwnerOffsetChanges"), TickRows::CountOffsetChanges(Fixture, OwnerClient, StartFrame + 1, Fixture.GetEngineFrame()));
	RecorderHash.Add(HitchSteps);
	RecorderHash.Add(LeadAfterHitch - LeadBefore);
	RecorderHash.Add(LeadAfterRepay - LeadBefore);
}

void FNetPhysFlowTickOwedSpec::RunServerCatchUpLockDown(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const UServerPhysicsCatchUpSubsystem* CatchUp = SetUpCatchUp(Context, /*bCatchUpEnabled*/ true);
	if (CatchUp == nullptr)
	{
		return;
	}
	const double StepSeconds = static_cast<double>(Fixture.GetStepSeconds());

	/** 1.2 s in one server frame drops 0.8 s, more than the largest debt. */
	TickRows::TickHitch(Fixture, FNetPhysFixture::ServerWorldIndex, 36);
	const double DebtAfterFirst = CatchUp->GetDebtSeconds();
	LogValue(TEXT("DebtAfterFirstHitchMs"), DebtAfterFirst * 1000.0);
	Check(TEXT("TCK-14b.1"), FMath::Abs(DebtAfterFirst - MaxDebtSeconds) <= DebtToleranceSeconds && CatchUp->IsLockedDown(),
		FString::Printf(TEXT("after a server frame that dropped 800 ms the debt is %.3f ms, expected the largest debt of %.0f ms, and the server is locked down %d, expected so"), DebtAfterFirst * 1000.0, MaxDebtSeconds * 1000.0, CatchUp->IsLockedDown() ? 1 : 0));

	/** A second long frame right after: its 0.2 s is discarded, and its 0.4 s of world time credits the clients a quarter of it. */
	TickRows::TickHitch(Fixture, FNetPhysFixture::ServerWorldIndex, 18);
	const double DebtAfterSecond = CatchUp->GetDebtSeconds();
	const double ExpectedAfterSecond = MaxDebtSeconds - WorldClampSeconds * ClientCreditPerFrame;
	LogValue(TEXT("DebtAfterSecondHitchMs"), DebtAfterSecond * 1000.0);
	Check(TEXT("TCK-14b.2"), FMath::Abs(DebtAfterSecond - ExpectedAfterSecond) <= DebtToleranceSeconds && CatchUp->IsLockedDown(),
		FString::Printf(TEXT("after a second server frame that dropped 200 ms while locked down the debt is %.3f ms, expected %.3f ms (the dropped time discarded, the clients credited), and the server is locked down %d, expected so"), DebtAfterSecond * 1000.0, ExpectedAfterSecond * 1000.0, CatchUp->IsLockedDown() ? 1 : 0));

	/** The debt goes at two steps and a quarter per frame: 12 steps take six frames, the lock-down ends with the last of it. */
	const int32 MaxRepayFrames = 20;
	int32 NumFramesToRepay = INDEX_NONE;
	int32 MaxStepsPerFrame = 0;
	int32 NumFramesUnlockedWithDebt = 0;
	for (int32 Index = 0; Index < MaxRepayFrames; ++Index)
	{
		const FCatchUpFrame Frame = TickCatchUpFrame(*CatchUp);
		MaxStepsPerFrame = FMath::Max(MaxStepsPerFrame, Frame.NumSteps);
		NumFramesUnlockedWithDebt += (Frame.DebtSeconds > 0.0 && !Frame.bLockedDown) ? 1 : 0;
		if (NumFramesToRepay == INDEX_NONE && Frame.DebtSeconds == 0.0)
		{
			NumFramesToRepay = Index + 1;
		}
	}
	LogValue(TEXT("FramesToRepay"), NumFramesToRepay);
	LogValue(TEXT("MaxServerStepsPerFrame"), MaxStepsPerFrame);
	Check(TEXT("TCK-14b.3"), NumFramesToRepay != INDEX_NONE && !CatchUp->IsLockedDown() && NumFramesUnlockedWithDebt == 0 && MaxStepsPerFrame == 1 + MaxExtraStepsPerFrame,
		FString::Printf(TEXT("the debt was repaid after %d frames (within %d expected), the lock-down is %d after it (off expected) and was off on %d frames that still had debt (none expected); the server ran at most %d steps in a frame, expected %d"),
			NumFramesToRepay, MaxRepayFrames, CatchUp->IsLockedDown() ? 1 : 0, NumFramesUnlockedWithDebt, MaxStepsPerFrame, 1 + MaxExtraStepsPerFrame));

	/** With the lock-down over, dropped time counts again. */
	TickRows::TickHitch(Fixture, FNetPhysFixture::ServerWorldIndex, 18);
	const double DebtAfterThird = CatchUp->GetDebtSeconds();
	const double DroppedSeconds = 18.0 * StepSeconds - WorldClampSeconds;
	LogValue(TEXT("DebtAfterThirdHitchMs"), DebtAfterThird * 1000.0);
	Check(TEXT("TCK-14b.4"), FMath::Abs(DebtAfterThird - DroppedSeconds) <= DebtToleranceSeconds && !CatchUp->IsLockedDown(),
		FString::Printf(TEXT("after a third server frame that dropped 200 ms, with the lock-down over, the debt is %.3f ms, expected %.3f ms, and the server is locked down %d, expected not"), DebtAfterThird * 1000.0, DroppedSeconds * 1000.0, CatchUp->IsLockedDown() ? 1 : 0));

	RecorderHash.Add(FMath::RoundToInt32(DebtAfterFirst * 100000.0));
	RecorderHash.Add(FMath::RoundToInt32(DebtAfterSecond * 100000.0));
	RecorderHash.Add(FMath::RoundToInt32(DebtAfterThird * 100000.0));
	RecorderHash.Add(NumFramesToRepay);
}

bool FNetPhysFlowTickOwedSpec::CheckJoinerSynced(const TCHAR* IdPrefix, int32 JoinerClient, int32 ConnectedFrame)
{
	using namespace UE::NetPhysics::Tests;

	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	/** The joiner asks after one interval, the question and the answer each travel the lag, and five frames are slack. */
	const int32 MaxAssignFrames = FMath::CeilToInt32(HandshakeIntervalSeconds / Fixture.GetStepSeconds()) + 2 * LagFrames + 5;
	const bool bAssigned = Fixture.IsTickOffsetAssigned(JoinerClient) || Fixture.TickUntil([this, JoinerClient]() { return Fixture.IsTickOffsetAssigned(JoinerClient); }, MaxAssignFrames);
	LogValue(TEXT("AssignFramesAfterConnect"), Fixture.GetEngineFrame() - ConnectedFrame);
	if (!Check(*FString::Printf(TEXT("%s.1"), IdPrefix), bAssigned, FString::Printf(TEXT("the joiner's tick offset was not assigned within %d engine frames of its connect"), MaxAssignFrames)))
	{
		return false;
	}
	const int32 AssignedFrame = Fixture.GetEngineFrame();
	Fixture.TickFrames(120);
	const int32 EndFrame = Fixture.GetEngineFrame();

	int32 MinLead = 0;
	int32 MaxLead = 0;
	TickRows::MeasureLead(Fixture, JoinerClient, EndFrame - 60, EndFrame, MinLead, MaxLead);
	const int32 TargetLead = TickRows::GetTargetLead(Fixture, JoinerClient, LagFrames, BufferSeconds);
	LogValue(TEXT("JoinerLeadMin"), MinLead);
	LogValue(TEXT("JoinerLeadMax"), MaxLead);
	LogValue(TEXT("JoinerLeadTarget"), TargetLead);
	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), MinLead == TargetLead && MaxLead == TargetLead, FString::Printf(TEXT("the joiner leads the server by %d to %d server frames over the last 60 frames, expected %d (lag %d, one frame, and the buffer)"), MinLead, MaxLead, TargetLead, LagFrames));

	int32 NumStepsCompared = 0;
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const int32 NumPhysicsThreadMismatches = Fixture.GetFrames().CountPhysicsThreadMismatches(JoinerWorld, Fixture.GetFrames().FindGameThreadRow(JoinerWorld, AssignedFrame), NumStepsCompared);
	Check(*FString::Printf(TEXT("%s.3"), IdPrefix), NumPhysicsThreadMismatches == 0 && NumStepsCompared >= 60, FString::Printf(TEXT("joiner, physics thread: local frame plus tick offset differs from the server frame the game thread gave the step on %d of %d steps"), NumPhysicsThreadMismatches, NumStepsCompared));

	TickRows::AddClientRowsToHash(Fixture, RecorderHash, JoinerClient, AssignedFrame);
	return true;
}

void FNetPhysFlowTickOwedSpec::RunLateJoinerDuringResims(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);

	/** The owner is asked for a resimulation of four frames on every one of its steps while the joiner connects and gets its offset. */
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 FirstResimFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 1;
	const int32 NumResimFrames = 90;
	const int32 ResimDepth = 4;
	for (int32 Index = 0; Index < NumResimFrames; ++Index)
	{
		FNetPhysScriptedAction Request;
		Request.WorldIndex = OwnerWorld;
		Request.BodyIndex = Body.Index;
		Request.ServerFrame = FirstResimFrame + Index;
		Request.RequestResimFromServerFrame = FirstResimFrame + Index - ResimDepth;
		Recorder.AddScriptedAction(Request);
	}
	const int32 BeforeJoinFrame = Fixture.GetEngineFrame();
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 OwnerOffsetBefore = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();
	const int32 ObserverOffsetBefore = Fixture.GetClientPlayerController(ObserverClient)->GetNetworkPhysicsTickOffset();

	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 ConnectedFrame = Fixture.GetEngineFrame();
	const bool bSynced = CheckJoinerSynced(TEXT("TCK-07d"), JoinerClient, ConnectedFrame);
	const int32 ConnectFrames = ConnectedFrame - BeforeJoinFrame;
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	LogValue(TEXT("ConnectFrames"), ConnectFrames);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	Check(TEXT("TCK-07d.Script"), ConnectFrames < NumResimFrames - 20 && NumOwnerResims >= NumResimFrames - 2,
		FString::Printf(TEXT("the joiner connected in %d frames, inside the %d frames on each of which the owner was asked to resimulate, and the owner resimulated %d times in them"), ConnectFrames, NumResimFrames, NumOwnerResims));
	if (!bSynced)
	{
		return;
	}

	const int32 OwnerOffsetAfter = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();
	const int32 ObserverOffsetAfter = Fixture.GetClientPlayerController(ObserverClient)->GetNetworkPhysicsTickOffset();
	const int32 NumOwnerOffsetChanges = TickRows::CountOffsetChanges(Fixture, OwnerClient, BeforeJoinFrame + 1, Fixture.GetEngineFrame());
	LogValue(TEXT("OwnerOffsetMoved"), OwnerOffsetAfter - OwnerOffsetBefore);
	LogValue(TEXT("ObserverOffsetMoved"), ObserverOffsetAfter - ObserverOffsetBefore);
	Check(TEXT("TCK-07d.4"), OwnerOffsetAfter == OwnerOffsetBefore && ObserverOffsetAfter == ObserverOffsetBefore && NumOwnerOffsetChanges == 0,
		FString::Printf(TEXT("the join moved the tick offset of a client that was already there: the resimulating owner %d to %d (%d changes on the way), the observer %d to %d; none expected"), OwnerOffsetBefore, OwnerOffsetAfter, NumOwnerOffsetChanges, ObserverOffsetBefore, ObserverOffsetAfter));

	TickRows::AddClientRowsToHash(Fixture, RecorderHash, OwnerClient, BeforeJoinFrame);
	RecorderHash.Add(NumOwnerResims);
}

void FNetPhysFlowTickOwedSpec::RunReconnect(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickFrames(60);
	const int32 BeforeFrame = Fixture.GetEngineFrame();
	const int32 OwnerOffsetBefore = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();
	const UNetDriver* ServerNetDriver = Fixture.GetServerWorld()->GetNetDriver();
	const int32 NumConnectionsBefore = ServerNetDriver ? ServerNetDriver->ClientConnections.Num() : 0;

	/** The observer closes its connection; a second later a client connects in its place, as the same player would with a new connection. */
	Fixture.DisconnectClient(ObserverClient);
	Fixture.TickFrames(30);
	const int32 NumConnectionsWhileGone = ServerNetDriver ? ServerNetDriver->ClientConnections.Num() : 0;
	Check(TEXT("TCK-07e.Script"), NumConnectionsBefore == 2 && NumConnectionsWhileGone == 1, FString::Printf(TEXT("the server holds %d connections before the observer leaves (2 expected) and %d a second after (1 expected)"), NumConnectionsBefore, NumConnectionsWhileGone));

	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	LogValue(TEXT("ConnectFrames"), Fixture.GetEngineFrame() - BeforeFrame - 30);
	if (!CheckJoinerSynced(TEXT("TCK-07e"), JoinerClient, Fixture.GetEngineFrame()))
	{
		return;
	}

	const int32 OwnerOffsetAfter = Fixture.GetClientPlayerController(OwnerClient)->GetNetworkPhysicsTickOffset();
	const int32 NumOwnerOffsetChanges = TickRows::CountOffsetChanges(Fixture, OwnerClient, BeforeFrame + 1, Fixture.GetEngineFrame());
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const int32 OwnerLead = TickRows::GetLead(Fixture, OwnerClient);
	const int32 OwnerTargetLead = TickRows::GetTargetLead(Fixture, OwnerClient, LagFrames, BufferSeconds);
	LogValue(TEXT("OwnerOffsetMoved"), OwnerOffsetAfter - OwnerOffsetBefore);
	Check(TEXT("TCK-07e.4"), OwnerOffsetAfter == OwnerOffsetBefore && NumOwnerOffsetChanges == 0 && OwnerLead == OwnerTargetLead,
		FString::Printf(TEXT("the client that stayed: its tick offset went from %d to %d with %d changes on the way (none expected) and it leads the server by %d frames, expected %d"), OwnerOffsetBefore, OwnerOffsetAfter, NumOwnerOffsetChanges, OwnerLead, OwnerTargetLead));

	TickRows::AddClientRowsToHash(Fixture, RecorderHash, OwnerClient, BeforeFrame);
}

void FNetPhysFlowTickOwedSpec::RunStepCapWithPendingTask(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)) || !Fixture.TickUntilSynced())
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.TickFrames(60);
	const int32 StartFrame = Fixture.GetEngineFrame();

	/** With nothing in flight: five frames in one for the owner, of which the cap of three steps per game tick lets three through. */
	const int32 LeadBeforeFirst = TickRows::GetLead(Fixture, OwnerClient);
	const int32 NextStepBeforeFirst = FNetPhysFrameReader::ReadGameThread(Fixture.GetClientWorld(OwnerClient), Fixture.GetEngineFrame()).NextStep;
	TickRows::TickHitch(Fixture, OwnerWorld, 5);
	const int32 StepsWithNonePending = FNetPhysFrameReader::ReadGameThread(Fixture.GetClientWorld(OwnerClient), Fixture.GetEngineFrame()).NextStep - NextStepBeforeFirst;
	const int32 LeadAfterFirst = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("StepsWithNonePending"), StepsWithNonePending);
	Check(TEXT("TCK-17b.1"), StepsWithNonePending == 3 && LeadAfterFirst == LeadBeforeFirst - 2,
		FString::Printf(TEXT("with no step in flight a frame of five steps of time dispatched %d steps (three expected under the cap) and moved the lead from %d to %d (two less expected)"), StepsWithNonePending, LeadBeforeFirst, LeadAfterFirst));
	const int32 FramesToRecoverFirst = TickRows::TickUntilLeadIsOnTarget(Fixture, OwnerClient, LagFrames, BufferSeconds, 1, 300);
	LogValue(TEXT("FramesToRecoverWithNonePending"), FramesToRecoverFirst);
	Fixture.TickFrames(60);

	/** One step of the owner sleeps for three seconds on its worker thread, far longer than the five frames that follow take, and the driver does not wait for it. */
	const float SlowStepSeconds = 3.0f;
	const int32 LeadBeforeSecond = TickRows::GetLead(Fixture, OwnerClient);
	FNetPhysScriptedAction SlowStep;
	SlowStep.WorldIndex = OwnerWorld;
	SlowStep.ServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	SlowStep.SleepSeconds = SlowStepSeconds;
	Fixture.GetRecorder().AddScriptedAction(SlowStep);
	Fixture.SetLeaveStepsInFlight(OwnerWorld, true);
	Fixture.TickFrames(1);
	Fixture.SetTickCadence(OwnerWorld, 0, 1);
	Fixture.TickFrames(4);
	Fixture.SetTickCadence(OwnerWorld, 1, 1);
	Fixture.SetLeaveStepsInFlight(OwnerWorld, false);
	const FNetPhysGameThreadFrame BeforeLongFrame = FNetPhysFrameReader::ReadGameThread(Fixture.GetClientWorld(OwnerClient), Fixture.GetEngineFrame());
	const bool bStepInFlight = BeforeLongFrame.SolverFrame < BeforeLongFrame.NextStep;
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds * 5.0f);
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	const int32 StepsWithOnePending = FNetPhysFrameReader::ReadGameThread(Fixture.GetClientWorld(OwnerClient), Fixture.GetEngineFrame()).NextStep - BeforeLongFrame.NextStep;
	const int32 LeadAfterSecond = TickRows::GetLead(Fixture, OwnerClient);
	LogValue(TEXT("StepInFlight"), bStepInFlight ? 1.0 : 0.0);
	LogValue(TEXT("StepsWithOnePending"), StepsWithOnePending);
	Check(TEXT("TCK-17b.Script"), bStepInFlight, FString::Printf(TEXT("a step of the owner is still in flight when its long frame begins: the solver stands at step %d of %d dispatched"), BeforeLongFrame.SolverFrame, BeforeLongFrame.NextStep));
	Check(TEXT("TCK-17b.2"), StepsWithOnePending == 2 && LeadAfterSecond == LeadBeforeSecond - 3,
		FString::Printf(TEXT("with one step in flight a frame of five steps of time dispatched %d steps (two expected: the cap of three less the one pending) and moved the lead from %d to %d (three less expected)"), StepsWithOnePending, LeadBeforeSecond, LeadAfterSecond));

	/** The owner is three frames behind where the server wants it; the dilation speeds it up until it is back. */
	const int32 FramesToRecover = TickRows::TickUntilLeadIsOnTarget(Fixture, OwnerClient, LagFrames, BufferSeconds, 1, 300);
	Fixture.TickFrames(60);
	float MinScale = 0.0f;
	float MaxScale = 0.0f;
	TickRows::MeasureScale(Fixture, OwnerWorld, StartFrame, Fixture.GetEngineFrame(), MinScale, MaxScale);
	const int32 NumOffsetChanges = TickRows::CountOffsetChanges(Fixture, OwnerClient, StartFrame + 1, Fixture.GetEngineFrame());
	const int32 LeadAtEnd = TickRows::GetLead(Fixture, OwnerClient);
	const int32 TargetLead = TickRows::GetTargetLead(Fixture, OwnerClient, LagFrames, BufferSeconds);
	LogValue(TEXT("FramesToRecover"), FramesToRecover);
	LogValue(TEXT("ScaleMax"), MaxScale);
	LogValue(TEXT("LeadAtEnd"), LeadAtEnd);
	Check(TEXT("TCK-17b.3"), FramesToRecover != INDEX_NONE && FMath::Abs(LeadAtEnd - TargetLead) <= 1 && MaxScale > 1.0f && NumOffsetChanges == 0,
		FString::Printf(TEXT("after the long frames the lead is %d (within one frame of %d expected), the scale went up to %.5f (above 1 expected while recovering) and the offset changed %d times (none expected)"), LeadAtEnd, TargetLead, MaxScale, NumOffsetChanges));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
