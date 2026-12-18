// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Resim: when a client resimulates a Resimulation body, from which frame, and what it agrees on afterwards. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSpec, "Flow.Resim", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** RSM-01's script on one fixture: three bodies and 30 s with nothing diverging. Returns the resimulations of owner plus observer once the script runs; INDEX_NONE when the fixture could not run it. */
	int32 CountResimsWithNothingDiverging(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPerStepQuantization, bool bPushOnEveryWorld);
	/** RSM-02 with resimulation as given; its control runs it with p.Resim.ForceSkipResim 1. */
	void RunOneForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** Resimulations in 30 s of RSM-01 without per-step quantization, from the first clean run. */
	static constexpr int32 MaxResimsWithoutQuantization = 0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSpec)

void FNetPhysFlowResimSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("RSM-01 No divergence"), [this, Context]()
		{
			const int32 NumResimsQuantized = CountResimsWithNothingDiverging(Context, /*bPerStepQuantization*/ true, /*bPushOnEveryWorld*/ true);
			Check(TEXT("RSM-01.1"), NumResimsQuantized == 0, FString::Printf(TEXT("owner and observer resimulated %d times in 30 s with nothing diverging and per-step quantization on, expected none"), NumResimsQuantized));
			Fixture.TearDown();

			const int32 NumResimsUnquantized = CountResimsWithNothingDiverging(Context, /*bPerStepQuantization*/ false, /*bPushOnEveryWorld*/ true);
			LogValue(TEXT("ResimsWithoutQuantization"), NumResimsUnquantized);
			Check(TEXT("RSM-01.2"), NumResimsUnquantized >= 0 && NumResimsUnquantized <= MaxResimsWithoutQuantization, FString::Printf(TEXT("owner and observer resimulated %d times in 30 s with nothing diverging and per-step quantization off, ceiling %d"), NumResimsUnquantized, MaxResimsWithoutQuantization));
		}, ENetPhysHostCapability::Body);

		Control(TEXT("RSM-01"), { TEXT("RSM-01.1") }, [this, Context]()
		{
			const int32 NumResims = CountResimsWithNothingDiverging(Context, /*bPerStepQuantization*/ true, /*bPushOnEveryWorld*/ false);
			Check(TEXT("RSM-01.1"), NumResims == 0, FString::Printf(TEXT("owner and observer resimulated %d times with the push applied on the server only"), NumResims));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-02 One forced divergence"), [this, Context]()
		{
			RunOneForcedDivergence(Context, /*bResimAllowed*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("RSM-02"), { TEXT("RSM-02.1"), TEXT("RSM-02.3") }, [this, Context]()
		{
			RunOneForcedDivergence(Context, /*bResimAllowed*/ false);
		}, ENetPhysHostCapability::Body);
	});
}

int32 FNetPhysFlowResimSpec::CountResimsWithNothingDiverging(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPerStepQuantization, bool bPushOnEveryWorld)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Quantization.Enabled"), bPerStepQuantization ? TEXT("1") : TEXT("0") });
	if (!Fixture.SetUp(*this, Options))
	{
		return INDEX_NONE;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** Per-step quantization leaves a body at the engine-default levels alone, so with it on the bodies carry the two decimals and short levels it snaps to. */
	FNetPhysBodyParams LevelParams;
	if (bPerStepQuantization)
	{
		LevelParams.LocationQuantization = EVectorQuantization::RoundTwoDecimals;
		LevelParams.VelocityQuantization = EVectorQuantization::RoundTwoDecimals;
		LevelParams.RotationQuantization = ERotatorQuantization::ShortComponents;
	}

	/** A body hung at 300 cm until the script drops it, one at rest, and one at rest until the script pushes it. */
	FNetPhysBodyParams FallingParams = LevelParams;
	FallingParams.Location = FVector(0.0, 0.0, 300.0 + Host.GetBodyHalfHeight());
	FallingParams.bEnableGravity = false;
	const FNetPhysBodyId FallingBody = Host.SpawnBody(FallingParams);

	FNetPhysBodyParams RestingParams = LevelParams;
	RestingParams.Location = FVector(0.0, 400.0, Host.GetBodyHalfHeight() + 1.0);
	Host.SpawnBody(RestingParams);

	FNetPhysBodyParams PushedParams = LevelParams;
	PushedParams.Location = FVector(0.0, 800.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId PushedBody = Host.SpawnBody(PushedParams);

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return INDEX_NONE;
	}
	Fixture.TickPhysicsFrames(30);

	/** The script starts at a server frame no world has simulated yet: the clients run a few frames ahead of the server. */
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Drop;
	Drop.BodyIndex = FallingBody.Index;
	Drop.Acceleration = FVector(0.0, 0.0, -980.0);
	Drop.StartServerFrame = ScriptStartFrame;
	Fixture.GetRecorder().AddScriptedForce(Drop);

	/** Two seconds of push, enough to overcome friction and slide a few metres across the floor. */
	FNetPhysScriptedForce Push;
	Push.BodyIndex = PushedBody.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 60;
	Push.OnlyWorldIndex = bPushOnEveryWorld ? INDEX_NONE : FNetPhysFixture::ServerWorldIndex;
	Fixture.GetRecorder().AddScriptedForce(Push);

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld);
	LogValue(TEXT("ResimsBeforeScript"), NumResimsBefore);

	Fixture.TickPhysicsFrames(900);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;

	FNetPhysStateRow FallenRow;
	const int32 LatestServerFrame = Fixture.GetRecorder().GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, FallingBody.Index);
	const bool bFell = Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, FallingBody.Index, LatestServerFrame, ENetPhysPass::Last, FallenRow) && FallenRow.Position.Z < 2.0 * Host.GetBodyHalfHeight();
	FNetPhysStateRow PushedRow;
	const bool bSlid = Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, PushedBody.Index, LatestServerFrame, ENetPhysPass::Last, PushedRow) && PushedRow.Position.X > 100.0;
	Check(TEXT("RSM-01.Script"), bFell && bSlid, FString::Printf(TEXT("on the server the script dropped one body to the floor (z %.1f) and slid another along it (x %.1f)"), FallenRow.Position.Z, PushedRow.Position.X));

	Fixture.GetRecorder().AddRowsToHash(RecorderHash, ScriptStartFrame);
	return NumResims;
}

void FNetPhysFlowResimSpec::RunOneForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bResimAllowed)
	{
		Options.CVars.Add({ TEXT("p.Resim.ForceSkipResim"), TEXT("1") });
	}
	if (!Fixture.SetUp(*this, Options))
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
	Fixture.TickPhysicsFrames(30);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	/** The owner's next step is the first to start from the moved body. */
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	Check(TEXT("RSM-02.1"), NumOwnerResims == 1 && NumObserverResims == 0, FString::Printf(TEXT("the owner resimulated %d times (one expected) and the observer %d times (none expected)"), NumOwnerResims, NumObserverResims));

	int32 AgreeFromFrame = DisplaceFrame + 30;
	if (NumOwnerResims >= 1)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumOwnerResimsBefore);
		const int32 StartAfterDisplace = Resim.StartServerFrame - DisplaceFrame;
		LogValue(TEXT("ResimStartAfterDisplaceFrames"), StartAfterDisplace);
		LogValue(TEXT("ResimSteps"), Resim.NumSteps);
		/** The first server state stamped at or after the displaced frame is the first the owner's history disagrees with; states arrive every frame. */
		const bool bStartsAtFirstTarget = StartAfterDisplace >= 0 && StartAfterDisplace <= 1;
		const bool bEndsAtHead = Resim.HeadLocalFrame != INDEX_NONE && Resim.NumSteps >= 1 && Resim.StartLocalFrame + Resim.NumSteps == Resim.HeadLocalFrame;
		Check(TEXT("RSM-02.2"), bStartsAtFirstTarget && bEndsAtHead, FString::Printf(TEXT("the resimulation starts %d frames after the displaced frame (0 or 1 expected), runs %d steps and ends at local frame %d (start %d plus steps expected)"), StartAfterDisplace, Resim.NumSteps, Resim.HeadLocalFrame, Resim.StartLocalFrame));
		AgreeFromFrame = Resim.StartServerFrame + Resim.NumSteps;
	}

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, AgreeFromFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("OwnerErrorAfterResimCm"), ErrorCm);
	LogValue(TEXT("FramesComparedAfterResim"), NumFramesCompared);
	Check(TEXT("RSM-02.3"), NumFramesCompared > 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("from server frame %d on the owner is at most %.3f cm from the server at the same server frame over %d frames; tolerance %.1f cm"), AgreeFromFrame, ErrorCm, NumFramesCompared, ToleranceCm));

	FNetPhysBodyStatus Status;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, Status);
	Check(TEXT("RSM-02.4"), bHasStatus && Status.bHasReplicationTarget && Status.LastResult == EPhysicsReplicationTargetResult::Applied, FString::Printf(TEXT("the body's last replication result on the owner is Applied (target %d, result %d)"), Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
