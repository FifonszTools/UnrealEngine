// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysFlowLifted.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestFrames.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, the second-priority rows: settings that count frames, modes other than Resimulation, sparse targets, and what a client does that changes its ratio without asking. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMoreSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What the owner's first resimulation was after a body at rest was moved on it alone. */
	struct FDisplaceOutcome
	{
		bool bRan = false;
		int32 NumResims = 0;
		int32 StartAfterDisplace = 0;
		int32 NumSteps = 0;
		float FirstStepSeconds = 0.0f;
		double RestErrorCm = 0.0;
	};
	/** How far apart the owner's resimulations were while the server alone pushed a body. */
	struct FResimSpacing
	{
		bool bRan = false;
		int32 NumResims = 0;
		int32 MinGapLocalFrames = MAX_int32;
	};

	/** The fixture with both clients at InRatio and a floor (checks Setup.*). */
	bool SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, int32 InRatio);
	FDisplaceOutcome RunDisplaced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStartResimInsideFrame);
	FResimSpacing RunPushedOnServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 CooldownFrames);
	void RunRatioChangedOnSyncedClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-06b: the input and state histories of a pawn's network physics component against the rewind history of its world. */
	void RunComponentHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOwnerResimInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunQuantizedFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunServerWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-05a: the owner's tick offset moves by one server frame, to the other parity, while the server's targets of a drifting body are on their way. */
	void RunOffsetChangeWithTargetsInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-25: the server's packets of 2 and of 4 server frames lost, with RedundantStates more states in every update. */
	void RunStateLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 RedundantStates);
	/** FRT-47: what the owner's game thread shows of a body a resimulation moved 50 cm. */
	void RunRenderErrorAfterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-20: a pawn nobody possesses, driven by the server's own input on every server frame. */
	void RunServerOwnedPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** PRF-04f on one fixture: what the owner's connection carries per second while its input changes every step; negative when the fixture could not run it. */
	double MeasureOwnerSentBitsPerSecond(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio);
	/** A body drifting at constant velocity in a mode and with a net update frequency, then moved on the owner alone. */
	void RunDriftAndDisplace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, float NetUpdateFrequency);

	static constexpr int32 Ratio = 2;
	static constexpr double DriftCmPerSecond = 60.0;
	/** Characterization: resimulations of owner and observer together in five seconds of free fall with per-step quantization on; FRT-27d pins 14 without it. */
	static constexpr int32 PinnedQuantizedFallResims = 14;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioMoreSpec)

void FNetPhysFlowFrameRatioMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-34 A target every server frame keeps a resimulation from starting inside the frame"), [this, Context]()
		{
			const FDisplaceOutcome Off = RunDisplaced(Context, /*bStartResimInsideFrame*/ false);
			Fixture.TearDown();
			const FDisplaceOutcome On = RunDisplaced(Context, /*bStartResimInsideFrame*/ true);
			if (!Off.bRan || !On.bRan)
			{
				return;
			}
			const float LocalStepSeconds = static_cast<float>(Ratio) / 30.0f;
			LogValue(TEXT("FirstStepSecondsOff"), Off.FirstStepSeconds);
			LogValue(TEXT("FirstStepSecondsOn"), On.FirstStepSeconds);
			LogValue(TEXT("ResimStepsOff"), Off.NumSteps);
			LogValue(TEXT("ResimStepsOn"), On.NumSteps);
			LogValue(TEXT("RestErrorCmOn"), On.RestErrorCm);
			Check(TEXT("FRT-34.1"), On.NumResims == 1 && FMath::IsNearlyEqual(On.FirstStepSeconds, LocalStepSeconds, 1.e-6f),
				FString::Printf(TEXT("with np2.Resim.StartResimInsideFrame on and a target on every server frame the owner resimulated %d times (once expected) and the first step of the resimulation is %.5f s long; expected a whole local step, %.5f s: the target on the frame start blocks the start inside"), On.NumResims, On.FirstStepSeconds, LocalStepSeconds));
			Check(TEXT("FRT-34.2"), On.NumResims == Off.NumResims && On.StartAfterDisplace == Off.StartAfterDisplace && On.NumSteps == Off.NumSteps && On.RestErrorCm <= RestRule::RestCm,
				FString::Printf(TEXT("the resimulation starts %d server frames after the displaced frame and runs %d steps with the console variable on, %d and %d with it off (the same expected), and the body rests %.4f cm from the server's; at most %.1f cm expected"),
					On.StartAfterDisplace, On.NumSteps, Off.StartAfterDisplace, Off.NumSteps, On.RestErrorCm, RestRule::RestCm));
		}, ENetPhysHostCapability::Body);

		/** Characterization: the cooldown counts the client's own frames, so the same setting holds a ratio-2 client off twice as long. */
		Case(TEXT("FRT-43 The resimulation cooldown counts local frames"), [this, Context]()
		{
			constexpr int32 CooldownFrames = 10;
			const FResimSpacing Baseline = RunPushedOnServer(Context, 0);
			Fixture.TearDown();
			const FResimSpacing Spaced = RunPushedOnServer(Context, CooldownFrames);
			if (!Baseline.bRan || !Spaced.bRan)
			{
				return;
			}
			LogValue(TEXT("BaselineResims"), Baseline.NumResims);
			LogValue(TEXT("BaselineMinGapLocalFrames"), Baseline.MinGapLocalFrames);
			LogValue(TEXT("CooldownResims"), Spaced.NumResims);
			LogValue(TEXT("CooldownMinGapLocalFrames"), Spaced.MinGapLocalFrames);
			Check(TEXT("FRT-43.Script"), Baseline.NumResims >= 3 && Baseline.MinGapLocalFrames < CooldownFrames,
				FString::Printf(TEXT("without a cooldown the owner resimulated %d times, as little as %d local frames apart (at least 3 times and closer than %d local frames needed)"), Baseline.NumResims, Baseline.MinGapLocalFrames, CooldownFrames));
			Check(TEXT("FRT-43.1"), Spaced.NumResims >= 2 && Spaced.MinGapLocalFrames >= CooldownFrames,
				FString::Printf(TEXT("with p.Resim.CooldownFrames %d the owner at ratio %d resimulated %d times, at least %d local frames apart; pinned: at least %d local frames, which is %d server frames"), CooldownFrames, Ratio, Spaced.NumResims, Spaced.MinGapLocalFrames, CooldownFrames, CooldownFrames * Ratio));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-06 Latency setting and step size at ratio 2"), [this, Context]()
		{
			RunHistoryLength(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-06b Latency setting and step size at ratio 2, the component's histories"), [this, Context]()
		{
			RunComponentHistoryLength(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-21 The inputs of an owner's resimulation at ratio 2"), [this, Context]()
		{
			RunOwnerResimInputs(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-05a The owner's tick offset moves to the other parity while targets are in flight"), [this, Context]()
		{
			RunOffsetChangeWithTargetsInFlight(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-25a State loss at ratio 2, one state per update"), [this, Context]()
		{
			RunStateLoss(Context, TEXT("FRT-25a"), 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-25b State loss at ratio 2, three states per update"), [this, Context]()
		{
			RunStateLoss(Context, TEXT("FRT-25b"), 2);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-47 Render error after a resimulation at ratio 2"), [this, Context]()
		{
			RunRenderErrorAfterResim(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-20 A pawn the server drives, observers at ratio 2"), [this, Context]()
		{
			RunServerOwnedPawn(Context);
		}, ENetPhysHostCapability::Pawn);

		/** Reported, not judged beyond the script: what the longer input messages of a slower owner cost. */
		Case(TEXT("PRF-04f What an owner sends per second at frame ratio 1 and at 2"), [this, Context]()
		{
			const double BitsAtOne = MeasureOwnerSentBitsPerSecond(Context, 1);
			Fixture.TearDown();
			const double BitsAtTwo = MeasureOwnerSentBitsPerSecond(Context, Ratio);
			LogValue(TEXT("OwnerSentBitsPerSecondAtRatio1"), BitsAtOne);
			LogValue(TEXT("OwnerSentBitsPerSecondAtRatio2"), BitsAtTwo);
			LogValue(TEXT("Ratio2OverRatio1"), BitsAtOne > 0.0 ? BitsAtTwo / BitsAtOne : 0.0);
			Check(TEXT("PRF-04f.Script"), BitsAtOne > 0.0 && BitsAtTwo > 0.0, FString::Printf(TEXT("the owner's connection carried %.0f bits a second at frame ratio 1 and %.0f at ratio 2 while its input changed every step; both measured"), BitsAtOne, BitsAtTwo));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-40 Free fall at ratio 2 with per-step quantization on"), [this, Context]()
		{
			RunQuantizedFall(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-31 Server wakes a sleeping body by impulse, clients at ratio 2"), [this, Context]()
		{
			RunServerWake(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-38 Resimulation body with a net update frequency of 10 Hz, clients at ratio 2"), [this, Context]()
		{
			RunDriftAndDisplace(Context, TEXT("FRT-38"), EPhysicsReplicationMode::Resimulation, 10.0f);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-36a PredictiveInterpolation body with a target every server frame, clients at ratio 2"), [this, Context]()
		{
			RunDriftAndDisplace(Context, TEXT("FRT-36a"), EPhysicsReplicationMode::PredictiveInterpolation, 100.0f);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-36b PredictiveInterpolation body with a target every second server frame, clients at ratio 2"), [this, Context]()
		{
			RunDriftAndDisplace(Context, TEXT("FRT-36b"), EPhysicsReplicationMode::PredictiveInterpolation, 15.0f);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-36c PredictiveInterpolation body with a target every third server frame, clients at ratio 2"), [this, Context]()
		{
			RunDriftAndDisplace(Context, TEXT("FRT-36c"), EPhysicsReplicationMode::PredictiveInterpolation, 10.0f);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-39 Fallback at ratio 2: waiting for a server frame"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.Resim.DisableReplicationOnInteraction"), TEXT("1") });
			if (!SetUpWithFloor(Options, Ratio))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			/** An interpolated body resting on a Resimulation body is in its island: its replication is suspended while they touch. */
			FNetPhysBodyParams BaseParams;
			BaseParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
			Host.SpawnBody(BaseParams);
			FNetPhysBodyParams RiderParams = BaseParams;
			RiderParams.Mode = EPhysicsReplicationMode::PredictiveInterpolation;
			RiderParams.Location.Z += 2.0 * Host.GetBodyHalfHeight() + 0.5;
			const FNetPhysBodyId Rider = Host.SpawnBody(RiderParams);
			if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(90))
			{
				return;
			}
			Fixture.ResetStatusSummaries();
			Fixture.TickPhysicsFrames(60);
			const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Rider, FrameRatioRows::OwnerClient);
			LogValue(TEXT("EffectiveModesSeen"), Summary.EffectiveModesSeen);
			LogValue(TEXT("FallbackReasonsSeen"), Summary.FallbackReasonsSeen);
			LogValue(TEXT("ResultsSeen"), Summary.ResultsSeen);
			Check(TEXT("FRT-39.1"), Summary.NumPollsWithTarget > 0 && Summary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::WaitingForServerFrame) && Summary.HasSeenResult(EPhysicsReplicationTargetResult::SkippedDuringInteraction),
				FString::Printf(TEXT("on an owner at ratio 2 the PredictiveInterpolation body resting on a Resimulation body: fallback reasons seen 0x%x (waiting for a server frame expected among them), results seen 0x%x (skipped during interaction expected among them), effective modes 0x%x, over %d frames with a target"),
					Summary.FallbackReasonsSeen, Summary.ResultsSeen, Summary.EffectiveModesSeen, Summary.NumPollsWithTarget));
			RecorderHash.Add(static_cast<int32>(Summary.FallbackReasonsSeen));
			RecorderHash.Add(static_cast<int32>(Summary.ResultsSeen));
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("FRT-37 Default mode body, clients at ratio 2"), [this, Context]()
		{
			RunDriftAndDisplace(Context, TEXT("FRT-37"), EPhysicsReplicationMode::Default, 100.0f);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);
	});

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		/** Characterization: nothing refuses a ratio that changes on a client the server has synced; its frames are wrong until the server gives it a new offset. */
		Case(TEXT("FRT-08 The ratio of a synced client goes from 1 to 2 without a new handshake"), [this, Context]()
		{
			RunRatioChangedOnSyncedClient(Context);
		});
	});
}

bool FNetPhysFlowFrameRatioMoreSpec::SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, int32 InRatio)
{
	using namespace UE::NetPhysics::Tests;

	if (!FrameRatioRows::SetUp(*this, Options, InRatio, InRatio))
	{
		return false;
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

FNetPhysFlowFrameRatioMoreSpec::FDisplaceOutcome FNetPhysFlowFrameRatioMoreSpec::RunDisplaced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStartResimInsideFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FDisplaceOutcome Outcome;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), bStartResimInsideFrame ? TEXT("1") : TEXT("0") });
	if (!SetUpWithFloor(Options, Ratio))
	{
		return Outcome;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(60))
	{
		return Outcome;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	Outcome.NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	if (Outcome.NumResims >= 1)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
		FNetPhysStateRow FirstStepRow;
		Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame, NumResimsBefore + 1, FirstStepRow);
		Outcome.StartAfterDisplace = Resim.StartServerFrame - DisplaceFrame;
		Outcome.NumSteps = Resim.NumSteps;
		Outcome.FirstStepSeconds = FirstStepRow.StepSeconds;
	}
	int32 NumFramesCompared = 0;
	Outcome.RestErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesCompared);
	Outcome.bRan = NumFramesCompared == 10;
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	return Outcome;
}

FNetPhysFlowFrameRatioMoreSpec::FResimSpacing FNetPhysFlowFrameRatioMoreSpec::RunPushedOnServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 CooldownFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FResimSpacing Spacing;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.CooldownFrames"), FString::FromInt(CooldownFrames) });
	Options.CVars.Add({ TEXT("p.Resim.CooldownDepthScale"), TEXT("0") });
	if (!SetUpWithFloor(Options, Ratio))
	{
		return Spacing;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return Spacing;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** Pushed on the server alone, the body is somewhere else on every target the owner receives for three seconds. */
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 10;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Body.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 90;
	Push.OnlyWorldIndex = ServerWorld;
	Recorder.AddScriptedForce(Push);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(270);

	Spacing.NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	for (int32 ResimIndex = NumResimsBefore + 1; ResimIndex < NumResimsBefore + Spacing.NumResims; ++ResimIndex)
	{
		const int32 GapLocalFrames = Recorder.GetResim(OwnerWorld, ResimIndex).HeadLocalFrame - Recorder.GetResim(OwnerWorld, ResimIndex - 1).HeadLocalFrame;
		Spacing.MinGapLocalFrames = FMath::Min(Spacing.MinGapLocalFrames, GapLocalFrames);
	}
	Spacing.bRan = true;
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
	return Spacing;
}

void FNetPhysFlowFrameRatioMoreSpec::RunRatioChangedOnSyncedClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** Every client at the server's step, synced, and settled for two seconds. */
	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), 1, 1) || !Fixture.TickUntilSynced())
	{
		return;
	}
	Fixture.TickFrames(60);
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const FNetPhysGameThreadFrame Before = Frames.GetGameThreadFrame(OwnerWorld, Frames.NumGameThreadFrames(OwnerWorld) - 1);
	const int32 ServerStepBefore = Fixture.GetUpcomingServerFrame(ServerWorld);

	if (!Fixture.SetWorldFrameRatio(OwnerWorld, Ratio))
	{
		return;
	}
	Fixture.TickFrames(Ratio);
	const FNetPhysGameThreadFrame After = Frames.GetGameThreadFrame(OwnerWorld, Frames.NumGameThreadFrames(OwnerWorld) - 1);
	const int32 ServerStepAfter = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 LeadBefore = Before.UpcomingServerFrame - ServerStepBefore;
	const int32 LeadAfter = After.UpcomingServerFrame - ServerStepAfter;
	LogValue(TEXT("OwnerStepAtChange"), Before.NextStep);
	LogValue(TEXT("LeadBefore"), LeadBefore);
	LogValue(TEXT("LeadRightAfter"), LeadAfter);
	Check(TEXT("FRT-08.1"), After.TickOffset == Before.TickOffset && After.UpcomingServerFrame == After.NextStep * Ratio + After.TickOffset && LeadAfter >= LeadBefore + Before.NextStep - 2 * Ratio,
		FString::Printf(TEXT("right after the ratio changed the owner keeps its tick offset (%d, before %d) and names server frame %d for its step %d, %d frames ahead of the server where it was %d ahead; pinned: step times ratio plus the old offset, ahead by about the %d steps it had taken"),
			After.TickOffset, Before.TickOffset, After.UpcomingServerFrame, After.NextStep, LeadAfter, LeadBefore, Before.NextStep));

	/** The server sees a client far ahead of where it should be and gives it a new offset. */
	const int32 OffsetBefore = After.TickOffset;
	const int32 ChangeFrame = Fixture.GetEngineFrame();
	const bool bReassigned = Fixture.TickUntil([this, OffsetBefore]() { return Fixture.GetTickOffset(FrameRatioRows::OwnerWorld) != OffsetBefore; }, 600);
	const int32 FramesToReassign = Fixture.GetEngineFrame() - ChangeFrame;
	Fixture.TickFrames(60);
	const FNetPhysGameThreadFrame Settled = Frames.GetGameThreadFrame(OwnerWorld, Frames.NumGameThreadFrames(OwnerWorld) - 1);
	const int32 LeadSettled = Settled.UpcomingServerFrame - Fixture.GetUpcomingServerFrame(ServerWorld);
	LogValue(TEXT("FramesToReassign"), bReassigned ? FramesToReassign : -1);
	LogValue(TEXT("LeadSettled"), LeadSettled);
	Check(TEXT("FRT-08.2"), bReassigned && LeadSettled >= 1 && LeadSettled <= 3 * LeadBefore + 2 * Ratio,
		FString::Printf(TEXT("the server gave the owner a new tick offset %d engine frames after the change (-1: not within 600), and two seconds later the owner is %d server frames ahead of the server; expected a new offset and a lead of the size it had before, %d"),
			bReassigned ? FramesToReassign : -1, LeadSettled, LeadBefore));
	RecorderHash.Add(LeadAfter - LeadBefore - Before.NextStep);
	RecorderHash.Add(bReassigned ? 1 : 0);
}

void FNetPhysFlowFrameRatioMoreSpec::RunHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** The owner at ratio 2 and the observer at 1 beside a server at three step rates: the history holds the latency setting in the client's own steps. */
	const float LatencyMs = 1000.0f;
	const float StepRates[] = { 30.0f, 60.0f, 120.0f };
	for (const float StepRate : StepRates)
	{
		FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
		Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / StepRate;
		Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = LatencyMs;
		if (!FrameRatioRows::SetUp(*this, Options, Ratio, 1))
		{
			return;
		}
		IHost& Host = Fixture.GetHost();
		Host.SpawnFloor(0.0f);
		FNetPhysBodyParams BodyParams;
		BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
		Host.SpawnBody(BodyParams);
		if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
		{
			return;
		}
		/** The latency in steps of the client, and the history holds the next power of two of that. */
		const int32 ObserverLatencyFrames = FMath::CeilToInt32(LatencyMs * 0.001f * StepRate);
		const int32 OwnerLatencyFrames = FMath::CeilToInt32(LatencyMs * 0.001f * StepRate / static_cast<float>(Ratio));
		const int32 ExpectedObserverFrames = static_cast<int32>(FMath::RoundUpToPowerOfTwo(static_cast<uint32>(ObserverLatencyFrames)));
		const int32 ExpectedOwnerFrames = static_cast<int32>(FMath::RoundUpToPowerOfTwo(static_cast<uint32>(OwnerLatencyFrames)));
		const int32 OwnerFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(OwnerClient));
		const int32 ObserverFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(ObserverClient));
		LogValue(*FString::Printf(TEXT("OwnerHistoryFrames.%dHz"), FMath::RoundToInt32(StepRate)), OwnerFrames);
		LogValue(*FString::Printf(TEXT("ObserverHistoryFrames.%dHz"), FMath::RoundToInt32(StepRate)), ObserverFrames);
		Check(TEXT("FRT-06.1"), OwnerFrames == ExpectedOwnerFrames && ObserverFrames == ExpectedObserverFrames,
			FString::Printf(TEXT("at %.0f server steps per second and a latency setting of %.0f ms the rewind history of the owner at ratio %d holds %d frames (%d expected, %d steps of its own) and the observer's at ratio 1 holds %d (%d expected)"),
				StepRate, LatencyMs, Ratio, OwnerFrames, ExpectedOwnerFrames, OwnerLatencyFrames, ObserverFrames, ExpectedObserverFrames));
		RecorderHash.Add(OwnerFrames);
		RecorderHash.Add(ObserverFrames);
		Fixture.TearDown();
	}
}

void FNetPhysFlowFrameRatioMoreSpec::RunOwnerResimInputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A move no two ticks of the owner have alike, too weak to move the pawn: what a step applied tells which frame's input it was. */
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, 3);
	for (int32 Index = 0; Index < 30; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / Ratio), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;

	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumResimSteps = 0;
	int32 NumResimBuilds = 0;
	int32 NumResimApplies = 0;
	int32 NumAppliesEqualToForwardBuild = 0;
	int32 NumAppliesAltered = 0;
	int32 NumAppliesWithoutForwardBuild = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (!Row.bIsResim)
		{
			continue;
		}
		NumResimSteps += Row.Kind == ENetPhysPawnCallback::Simulate ? 1 : 0;
		NumResimBuilds += Row.Kind == ENetPhysPawnCallback::BuildInput ? 1 : 0;
		if (Row.Kind != ENetPhysPawnCallback::ApplyInput)
		{
			continue;
		}
		++NumResimApplies;
		NumAppliesAltered += (Row.Flags & NpcFlow::AlteredFlag) != 0 ? 1 : 0;
		const int32 LocalFrame = Row.LocalFrame;
		const FNetPhysPawnCallbackRow* ForwardBuild = Rows.FindByPredicate([LocalFrame](const FNetPhysPawnCallbackRow& Other) { return !Other.bIsResim && Other.Kind == ENetPhysPawnCallback::BuildInput && Other.LocalFrame == LocalFrame; });
		NumAppliesWithoutForwardBuild += ForwardBuild == nullptr ? 1 : 0;
		NumAppliesEqualToForwardBuild += (ForwardBuild != nullptr && ForwardBuild->Value == Row.Value) ? 1 : 0;
	}
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimSteps"), NumResimSteps);
	LogValue(TEXT("ResimBuilds"), NumResimBuilds);
	LogValue(TEXT("ResimApplies"), NumResimApplies);
	LogValue(TEXT("ResimAppliesEqualToForwardBuild"), NumAppliesEqualToForwardBuild);
	LogValue(TEXT("ResimAppliesAltered"), NumAppliesAltered);
	Check(TEXT("FRT-21.Script"), NumResims == 1 && NumResimSteps >= 3, FString::Printf(TEXT("the owner resimulated %d times over %d steps; the case needs one resimulation of 3 steps or more"), NumResims, NumResimSteps));
	Check(TEXT("FRT-21.1"), NumResimBuilds == 0 && NumResimApplies == NumResimSteps,
		FString::Printf(TEXT("in the resimulation the owner built %d inputs (none expected) and applied %d over %d steps (one per step expected)"), NumResimBuilds, NumResimApplies, NumResimSteps));
	Check(TEXT("FRT-21.2"), NumAppliesEqualToForwardBuild == NumResimApplies && NumAppliesAltered == 0 && NumAppliesWithoutForwardBuild == 0,
		FString::Printf(TEXT("of the %d inputs the resimulation applied, %d are the value the owner built for that local frame when it first simulated it, %d carry the altered flag and %d are of a local frame the owner never built for; expected every one the forward value, none altered: nothing was lost"),
			NumResimApplies, NumAppliesEqualToForwardBuild, NumAppliesAltered, NumAppliesWithoutForwardBuild));
	RecorderHash.Add(NumResimSteps);
	RecorderHash.Add(NumResimBuilds);
	RecorderHash.Add(NumAppliesEqualToForwardBuild);
}

void FNetPhysFlowFrameRatioMoreSpec::RunServerOwnedPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = INDEX_NONE;
	Params.bServerRelaysLocalInputs = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid() || !Fixture.TickPhysicsFrames(20))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 4;

	/** The server writes a move of its own on every frame: no two frames in a row alike, all one way, too weak to beat the floor's friction. */
	for (int32 Index = 0; Index < 120; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, ServerWorld, FVector2D(0.2f + 0.01f * static_cast<float>(Fixture.GetEngineFrame() % 5), 0.0));
		Fixture.TickFrames(1);
	}
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumFrames = ToFrame - FromFrame + 1;
	Host.SetPawnMoveInputInWorld(Pawn, ServerWorld, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;

	int32 NumServerBuilds = 0;
	for (const FNetPhysPawnCallbackRow& Row : Host.GetPawnCallbackRows(Pawn, ServerWorld))
	{
		NumServerBuilds += (!Row.bIsResim && Row.Kind == ENetPhysPawnCallback::BuildInput && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame) ? 1 : 0;
	}
	LogValue(TEXT("ServerFrames"), NumFrames);
	LogValue(TEXT("ServerInputsBuilt"), NumServerBuilds);
	LogValue(TEXT("ClientResims"), NumResims);
	Check(TEXT("FRT-20.1"), NumServerBuilds == NumFrames, FString::Printf(TEXT("over %d server frames the server built %d inputs for the pawn it drives; expected one per server frame"), NumFrames, NumServerBuilds));

	double WorstRestErrorCm = 0.0;
	bool bAllRestFrames = true;
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Client0") : TEXT("Client1");
		int32 NumSimulates = 0;
		int32 NumApplies = 0;
		int32 NumBuilds = 0;
		for (const FNetPhysPawnCallbackRow& Row : Host.GetPawnCallbackRows(Pawn, WorldIndex))
		{
			if (Row.bIsResim || Row.ServerFrame < FromFrame || Row.ServerFrame > ToFrame)
			{
				continue;
			}
			NumSimulates += Row.Kind == ENetPhysPawnCallback::Simulate ? 1 : 0;
			NumApplies += Row.Kind == ENetPhysPawnCallback::ApplyInput ? 1 : 0;
			NumBuilds += Row.Kind == ENetPhysPawnCallback::BuildInput ? 1 : 0;
		}
		int32 NumRestFrames = 0;
		const double RestErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Pawn.Index, 10, NumRestFrames);
		WorstRestErrorCm = FMath::Max(WorstRestErrorCm, RestErrorCm);
		bAllRestFrames &= NumRestFrames == 10;
		LogValue(*FString::Printf(TEXT("%sSimulates"), ClientName), NumSimulates);
		LogValue(*FString::Printf(TEXT("%sInputsApplied"), ClientName), NumApplies);
		LogValue(*FString::Printf(TEXT("%sRestErrorCm"), ClientName), RestErrorCm);
		Check(*FString::Printf(TEXT("FRT-20.2.%s"), ClientName), FMath::Abs(NumSimulates * Ratio - NumFrames) <= Ratio && NumApplies > 0 && NumApplies <= NumSimulates && NumBuilds == 0,
			FString::Printf(TEXT("over the same %d server frames client %d simulated the pawn %d times (once per local frame expected), applied %d inputs of the server's (some expected, at most one per step) and built %d (none expected)"), NumFrames, ClientIndex, NumSimulates, NumApplies, NumBuilds));
	}
	Check(TEXT("FRT-20.3"), NumResims == 0 && bAllRestFrames && WorstRestErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("the clients resimulated %d times while the server's inputs of two server frames were folded into each of their steps (none expected), and two seconds after the last input the pawn rests at most %.4f cm from the server's; at most %.1f cm expected"), NumResims, WorstRestErrorCm, RestRule::RestCm));
	RecorderHash.Add(NumServerBuilds);
	RecorderHash.Add(NumResims);
}

double FNetPhysFlowFrameRatioMoreSpec::MeasureOwnerSentBitsPerSecond(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 OwnerRatio)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), OwnerRatio, 1))
	{
		return -1.0;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid() || !Fixture.TickPhysicsFrames(60))
	{
		return -1.0;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.BeginPhase(TEXT("steady"));
	for (int32 Index = 0; Index < 300; ++Index)
	{
		Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame() / OwnerRatio), 0.0));
		Scenario.Tick(1);
	}
	Scenario.EndPhase();
	FNetPhysScenarioReport Report;
	return Scenario.GetReport(TEXT("steady"), OwnerClient, Report) ? Report.SentBitsPerSecond : -1.0;
}

void FNetPhysFlowFrameRatioMoreSpec::RunQuantizedFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Quantization.Enabled"), TEXT("1") });
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Hung far above anything until the script lets it fall. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 30000.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 30;
	constexpr int32 NumScriptFrames = 150;
	FNetPhysScriptedForce Fall;
	Fall.BodyIndex = Body.Index;
	Fall.Acceleration = FVector(0.0, 0.0, -980.0);
	Fall.StartServerFrame = ScriptStartFrame;
	Fall.EndServerFrame = ScriptStartFrame + NumScriptFrames;
	Recorder.AddScriptedForce(Fall);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickPhysicsFrames(30 + NumScriptFrames);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;

	int32 NumFramesCompared = 0;
	const double FirstBeliefErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, ScriptStartFrame + NumScriptFrames - 1, ENetPhysPass::First, NumFramesCompared);
	int32 NumLastFramesCompared = 0;
	const double LastBeliefErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, ScriptStartFrame + NumScriptFrames - 1, ENetPhysPass::Last, NumLastFramesCompared);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ResimsBeforeScript"), NumResimsBefore);
	LogValue(TEXT("OwnerFirstBeliefErrorCm"), FirstBeliefErrorCm);
	LogValue(TEXT("OwnerLastBeliefErrorCm"), LastBeliefErrorCm);
	Check(TEXT("FRT-40.Script"), NumFramesCompared > 60, FString::Printf(TEXT("the owner and the server share %d frames of the fall, more than 60 needed"), NumFramesCompared));
	Check(TEXT("FRT-40.1"), NumResims == PinnedQuantizedFallResims,
		FString::Printf(TEXT("with np2.Quantization.Enabled 1 owner and observer at ratio %d together resimulated %d times in 5 s of free fall, the owner's first belief up to %.2f cm off; pinned at %d times (14 without the quantization)"), Ratio, NumResims, FirstBeliefErrorCm, PinnedQuantizedFallResims));
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

void FNetPhysFlowFrameRatioMoreSpec::RunServerWake(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpWithFloor(MakeFixtureOptions(Context), Ratio))
	{
		return;
	}
	/** The observer ticks on the engine frames the owner does not: the server frame of the impulse starts a local frame of one of them and falls inside one of the other. */
	Fixture.SetTickCadencePhase(ObserverWorld, 1);
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	auto IsAsleepEverywhere = [this, Body]()
	{
		bool bAllAsleep = true;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			FNetPhysStateRow Row;
			bAllAsleep &= BodyProbes::FindLatestState(Fixture, WorldIndex, Body, Row) && Row.bSleeping;
		}
		return bAllAsleep;
	};
	if (!Check(TEXT("Setup.Asleep"), Fixture.TickUntil(IsAsleepEverywhere, 300), TEXT("the body sleeps on the server and on both clients within 300 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);
	FNetPhysStateRow ServerStart;
	BodyProbes::FindLatestState(Fixture, ServerWorld, Body, ServerStart);

	const int32 WakeFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.AddBodyImpulse(Body, ServerWorld, FVector(300.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(30);
	const bool bAsleepAgain = Fixture.TickUntil(IsAsleepEverywhere, 600);
	Fixture.TickPhysicsFrames(60);
	const int32 LastFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;

	FNetPhysStateRow ServerEnd;
	BodyProbes::FindLatestState(Fixture, ServerWorld, Body, ServerEnd);
	const double ServerMovedCm = FVector::Dist(ServerEnd.Position, ServerStart.Position);
	const int32 ServerWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, ServerWorld, Body, WakeFrame - 2, LastFrame, /*bSleeping*/ false);
	LogValue(TEXT("ServerMovedCm"), ServerMovedCm);
	LogValue(TEXT("ServerWakeAfterFrames"), ServerWakeFrame == INDEX_NONE ? -1 : ServerWakeFrame - WakeFrame);
	if (!Check(TEXT("FRT-31.Script"), ServerMovedCm >= 20.0 && ServerWakeFrame != INDEX_NONE && bAsleepAgain,
		FString::Printf(TEXT("the impulse woke the body on the server (%d frames after it was given) and moved it %.1f cm, at least 20 cm expected; asleep again everywhere within 600 frames: %d"), ServerWakeFrame == INDEX_NONE ? -1 : ServerWakeFrame - WakeFrame, ServerMovedCm, bAsleepAgain ? 1 : 0)))
	{
		return;
	}
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const int32 WakeFramesIntoLocalFrame = ServerWakeFrame - Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerWakeFrame));
		/** A resimulation rewrites the frames it covers, so the body is read as the client believes it now. */
		const int32 ClientWakeFrame = BodyProbes::FindFirstFrameWithSleep(Fixture, WorldIndex, Body, WakeFrame - 2 * Ratio, LastFrame, /*bSleeping*/ false);
		const int32 WakeLagFrames = ClientWakeFrame == INDEX_NONE ? MAX_int32 : ClientWakeFrame - ServerWakeFrame;
		FNetPhysStateRow ClientRow;
		const bool bAsleep = BodyProbes::FindLatestState(Fixture, WorldIndex, Body, ClientRow) && ClientRow.bSleeping;
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ClientIndex, 5 * Ratio);
		LogValue(*FString::Printf(TEXT("%sWakeFramesIntoLocalFrame"), ClientName), WakeFramesIntoLocalFrame);
		LogValue(*FString::Printf(TEXT("%sWakeLagFrames"), ClientName), WakeLagFrames);
		LogValue(*FString::Printf(TEXT("%sErrorCm"), ClientName), ErrorCm);
		/** The client's frame that covers the server's wake frame starts up to Ratio - 1 server frames before it, and its next one Ratio after that. */
		Check(*FString::Printf(TEXT("FRT-31.1.%s"), ClientName), WakeLagFrames >= -(Ratio - 1) && WakeLagFrames <= Ratio,
			FString::Printf(TEXT("the %s, on which the server's wake frame is %d server frames into a local frame, has the body awake from %d server frames after the server's wake frame; expected from the local frame that covers it or the next, %d to %d"), ClientName, WakeFramesIntoLocalFrame, WakeLagFrames, -(Ratio - 1), Ratio));
		Check(*FString::Printf(TEXT("FRT-31.2.%s"), ClientName), bAsleep && ErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("after the body came to rest again it sleeps on the %s (%d) %.3f cm from the server's; at most %.1f cm expected"), ClientName, bAsleep ? 1 : 0, ErrorCm, RestRule::RestCm));
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, WakeFrame);
}

void FNetPhysFlowFrameRatioMoreSpec::RunDriftAndDisplace(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, float NetUpdateFrequency)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Mode = Mode;
	BodyParams.Location = FVector(-1000.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(DriftCmPerSecond, 0.0, 0.0);
	BodyParams.NetUpdateFrequency = NetUpdateFrequency;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(90))
	{
		return;
	}
	const bool bResimulation = Mode == EPhysicsReplicationMode::Resimulation;
	/** A Resimulation body is predicted: the rest rule's 2 cm. A body a client corrects by its measured ping trails by what it moves in the client's lead and the lag; one correction and half a second of travel are allowed. */
	const double ToleranceCm = bResimulation ? RestRule::RestCm : RestRule::ThresholdCm + 0.5 * DriftCmPerSecond;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** Three seconds of steady drift. */
	const int32 SteadyFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsAtSteady = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickPhysicsFrames(90);
	const int32 NumSteadyResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsAtSteady;
	const double OwnerSteadyErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient, 5 * Ratio);
	const double ObserverSteadyErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient, 5 * Ratio);
	LogValue(TEXT("SteadyResims"), NumSteadyResims);
	LogValue(TEXT("OwnerSteadyErrorCm"), OwnerSteadyErrorCm);
	LogValue(TEXT("ObserverSteadyErrorCm"), ObserverSteadyErrorCm);
	Check(*FString::Printf(TEXT("%s.1"), Id), OwnerSteadyErrorCm <= ToleranceCm && ObserverSteadyErrorCm <= ToleranceCm && NumSteadyResims == 0,
		FString::Printf(TEXT("drifting at %.0f cm/s with %.0f net updates a second the body is %.3f cm from the server's on the owner and %.3f cm on the observer (at most %.1f cm expected), and the clients resimulated %d times in three seconds (none expected)"),
			DriftCmPerSecond, NetUpdateFrequency, OwnerSteadyErrorCm, ObserverSteadyErrorCm, ToleranceCm, NumSteadyResims));

	/** Moved 30 cm sideways on the owner alone. */
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, 30.0, 0.0));
	Fixture.TickPhysicsFrames(150);
	const int32 LastFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient, 5 * Ratio);
	int32 NumStepsCompared = 0;
	const double MaxStepCm = MeasureMaxLocalStepCm(Fixture, OwnerWorld, Body.Index, DisplaceFrame + 2 * Ratio, LastFrame, NumStepsCompared);
	const double DriftStepCm = DriftCmPerSecond * static_cast<double>(Fixture.GetWorldStepSeconds(OwnerWorld));
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("OwnerMaxStepCm"), MaxStepCm);
	LogValue(TEXT("OwnerStepsCompared"), NumStepsCompared);
	if (bResimulation)
	{
		Check(*FString::Printf(TEXT("%s.2"), Id), NumOwnerResims >= 1 && NumOwnerResims <= 2 && OwnerErrorCm <= ToleranceCm,
			FString::Printf(TEXT("moved 30 cm on the owner alone, the body is %.3f cm from the server's five seconds later (at most %.1f cm expected) after %d resimulations (one expected, two at the most)"), OwnerErrorCm, ToleranceCm, NumOwnerResims));
		Recorder.AddRowsToHash(RecorderHash, SteadyFrame);
		return;
	}

	/** No snap: the body never moves in one step by more than its drift and half the displacement. */
	const double MaxAllowedStepCm = DriftStepCm + 15.0;
	Check(*FString::Printf(TEXT("%s.2"), Id), OwnerErrorCm <= ToleranceCm && NumStepsCompared > 30 && MaxStepCm <= MaxAllowedStepCm && NumOwnerResims == 0,
		FString::Printf(TEXT("moved 30 cm on the owner alone, the body is %.3f cm from the server's five seconds later (at most %.1f cm expected), its largest move in one step of the owner was %.2f cm over %d steps (at most %.2f cm expected: no snap) and the owner resimulated %d times (none expected)"),
			OwnerErrorCm, ToleranceCm, MaxStepCm, NumStepsCompared, MaxAllowedStepCm, NumOwnerResims));
	/** A body a client corrects by its measured ping is corrected in wall-clock time: its client rows differ between runs. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, SteadyFrame, PingDependentBodies);
}

void FNetPhysFlowFrameRatioMoreSpec::RunOffsetChangeWithTargetsInFlight(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body that drifts at about 300 cm/s with no gravity: one server frame of offset is 10 cm of it. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 500.0);
	BodyParams.LinearVelocity = FVector(300.0, 0.0, 0.0);
	BodyParams.bEnableGravity = false;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 RemainderBefore = GetOffsetRemainder(Fixture, OwnerClient);

	/** The owner's offset moves by one server frame while targets stamped under the old mapping are on their way; the claim keeps the stock handshake from moving it back. The call is made as code of the owner's machine. */
	APlayerController* OwnerController = Fixture.GetClientPlayerController(OwnerClient);
	const float OwnerSeconds = Fixture.GetClientWorld(OwnerClient)->GetTimeSeconds();
	Fixture.RunAsWorld(OwnerWorld, [OwnerController, OwnerSeconds]()
	{
		OwnerController->SetNetworkPhysicsTickOffsetExternallyDriven(true);
		OwnerController->SetNetworkPhysicsTickOffset(OwnerController->GetNetworkPhysicsTickOffset() + 1, true, OwnerSeconds);
	});
	Fixture.TickFrames(Ratio);
	const int32 ChangeFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 RemainderAfter = GetOffsetRemainder(Fixture, OwnerClient);
	Fixture.TickFrames(90);
	LogValue(TEXT("OffsetRemainderBefore"), RemainderBefore);
	LogValue(TEXT("OffsetRemainderAfter"), RemainderAfter);
	if (!Check(TEXT("FRT-05a.Script"), RemainderAfter != RemainderBefore, FString::Printf(TEXT("the owner's tick offset left %d modulo 2 before the change and leaves %d after it; the case needs the other parity"), RemainderBefore, RemainderAfter)))
	{
		return;
	}

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResimsAfterChange"), NumResims);
	/** Characterization, as at ratio 1: a target keeps the offset it was received under for its resimulation request while the compare uses the live one, so every target in flight at the change asks for a correction of its own. */
	const int32 MaxResims = static_cast<int32>(Fixture.GetLagFrames()) + 1;
	Check(TEXT("FRT-05a.1"), NumResims >= 1 && NumResims <= MaxResims, FString::Printf(TEXT("the owner resimulated %d times in 3 s after its tick offset moved by one server frame; at least one and at most one per target in flight (%d) expected, not a run of them"), NumResims, MaxResims));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ChangeFrame + 30, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("OwnerErrorAfterChangeCm"), ErrorCm);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	Check(TEXT("FRT-05a.2"), NumFramesCompared >= 10 && ErrorCm <= RestRule::RestCm, FString::Printf(TEXT("from one second after the change the owner's body is at most %.3f cm from the server's at the same server frame over %d frames; at most %.1f cm expected: targets received after the change map to the local frame of the new offset"), ErrorCm, NumFramesCompared, RestRule::RestCm));

	/** The owner ticks on every second engine frame: the row of one of the two frames a second ago is its own. */
	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 FirstRow = FMath::Max(Frames.FindGameThreadRow(OwnerWorld, Fixture.GetEngineFrame() - 60), Frames.FindGameThreadRow(OwnerWorld, Fixture.GetEngineFrame() - 61));
	int32 NumStepsCompared = 0;
	const int32 NumPhysicsThreadMismatches = Frames.CountPhysicsThreadMismatches(OwnerWorld, FirstRow, NumStepsCompared);
	Check(TEXT("FRT-05a.3"), FirstRow != INDEX_NONE && NumPhysicsThreadMismatches == 0 && NumStepsCompared >= 15, FString::Printf(TEXT("after the change the physics thread's local frame times %d plus offset differs from the server frame the game thread gave the step on %d of %d steps"), Ratio, NumPhysicsThreadMismatches, NumStepsCompared));

	Recorder.AddRowsToHash(RecorderHash, ChangeFrame);
}

void FNetPhysFlowFrameRatioMoreSpec::RunStateLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 RedundantStates)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	if (RedundantStates > 0)
	{
		Params.bHasSettings = true;
		Params.Settings.bOverrideRedundantStates = true;
		Params.Settings.RedundantStates = RedundantStates;
	}
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	NpcFlow::FSampler Sampler(Fixture, Pawn);
	Sampler.bHasFixedMove = true;
	Sampler.FixedMove = 0.2f;
	Sampler.Tick(60);
	const int32 DistanceBefore = Sampler.Last().ServerUpcomingFrame - Sampler.Last().Owner.LatestReceivedStateServerFrame;

	/** The states the server stamped while its packets were lost are in no later packet unless it sends redundant ones; the owner keeps the states of the server frames that start its local frames. */
	const int32 NumLost[2] = { 2, 4 };
	int32 NumMissing[2] = { 0, 0 };
	int32 NumJudged[2] = { 0, 0 };
	int32 NumExpected[2] = { 0, 0 };
	for (int32 LossIndex = 0; LossIndex < 2; ++LossIndex)
	{
		int32 FirstLostStamp = 0;
		StateLoss::LoseServerPackets(Fixture, Sampler, Pawn, ServerWorld, OwnerWorld, NumLost[LossIndex], NumMissing[LossIndex], NumJudged[LossIndex], &FirstLostStamp);
		/** The newest update after the loss brings the last RedundantStates lost states; of the others the ones that start a local frame of the owner are gone for good. */
		for (int32 Stamp = FirstLostStamp; Stamp < FirstLostStamp + NumLost[LossIndex] - RedundantStates; ++Stamp)
		{
			NumExpected[LossIndex] += Fixture.LocalToServerFrame(OwnerWorld, Fixture.ServerToLocalFrame(OwnerWorld, Stamp)) == Stamp ? 1 : 0;
		}
		Sampler.Tick(20);
	}
	const int32 DistanceAfter = Sampler.Last().ServerUpcomingFrame - Sampler.Last().Owner.LatestReceivedStateServerFrame;
	LogValue(TEXT("StatesPerUpdate"), RedundantStates + 1);
	LogValue(TEXT("MissingAfterTwoLost"), NumMissing[0]);
	LogValue(TEXT("ExpectedAfterTwoLost"), NumExpected[0]);
	LogValue(TEXT("MissingAfterFourLost"), NumMissing[1]);
	LogValue(TEXT("ExpectedAfterFourLost"), NumExpected[1]);
	LogValue(TEXT("FramesBehindServerBefore"), DistanceBefore);
	LogValue(TEXT("FramesBehindServerAfter"), DistanceAfter);

	Check(*FString::Printf(TEXT("%s.1"), Id), NumJudged[0] > 0 && NumMissing[0] == NumExpected[0],
		FString::Printf(TEXT("%d states per update, the server's packets of 2 server frames lost: the owner's state history lacks %d of the %d local frames around the loss; expected %d, the lost states no later update brings that start a local frame"), RedundantStates + 1, NumMissing[0], NumJudged[0], NumExpected[0]));
	Check(*FString::Printf(TEXT("%s.2"), Id), NumJudged[1] > 0 && NumMissing[1] == NumExpected[1],
		FString::Printf(TEXT("%d states per update, the server's packets of 4 server frames lost: the owner's state history lacks %d of the %d local frames around the loss; expected %d"), RedundantStates + 1, NumMissing[1], NumJudged[1], NumExpected[1]));
	Check(*FString::Printf(TEXT("%s.3"), Id), FMath::Abs(DistanceAfter - DistanceBefore) <= Ratio - 1,
		FString::Printf(TEXT("twenty frames after the loss the owner's latest received state frame is %d server frames behind the server, before the loss %d; expected the same, give or take the frame of a local step: the next state that arrives brings the owner up to date"), DistanceAfter, DistanceBefore));

	RecorderHash.Add(NumMissing[0]);
	RecorderHash.Add(NumMissing[1]);
	RecorderHash.Add(NumExpected[0]);
	RecorderHash.Add(NumExpected[1]);
}

void FNetPhysFlowFrameRatioMoreSpec::RunRenderErrorAfterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	constexpr float DurationSeconds = 0.3f;
	constexpr double DisplacementCm = 50.0;
	constexpr double OffsetToleranceCm = 0.5;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.RenderInterp.ErrorCorrectionDuration"), FString::SanitizeFloat(DurationSeconds) });
	if (!SetUpWithFloor(Options, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** One sample per tick of the clients, which tick on every second engine frame. */
	TArray<ErrorPoses::FPoseSample> Samples;
	ErrorPoses::SamplePoses(Fixture, Body, OwnerWorld, ObserverWorld, 5, Samples, Ratio);
	const FVector RestPosition = Samples.Last().Owner.Position;
	const int32 DisplaceIndex = Samples.Num() - 1;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	ErrorPoses::SamplePoses(Fixture, Body, OwnerWorld, ObserverWorld, 45, Samples, Ratio);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 ResimIndex = ErrorPoses::FindResimSample(Samples, /*bOwner*/ true, DisplaceIndex);
	if (!Check(TEXT("FRT-47.Resim"), NumResims == 1 && ResimIndex != INDEX_NONE, FString::Printf(TEXT("the owner corrected the %.0f cm displacement with %d resimulations (one expected)"), DisplacementCm, NumResims)))
	{
		return;
	}

	/** Judged from the sample before the resimulation's step, so the move the displacement itself shows is left out. */
	const ErrorPoses::FOffsetSummary Offset = ErrorPoses::SummarizeOffset(Samples, /*bOwner*/ true, ResimIndex);
	const float LocalStepSeconds = Fixture.GetWorldStepSeconds(OwnerWorld);
	const int32 NumSmoothingSamples = Offset.FirstSmoothingIndex == INDEX_NONE ? 0 : Offset.LastSmoothingIndex - Offset.FirstSmoothingIndex + 1;
	const double EndDistanceCm = FVector::Dist(Samples.Last().Owner.Position, RestPosition);
	LogValue(TEXT("MaxRenderedStepCm"), Offset.MaxRenderedStepCm);
	LogValue(TEXT("FirstOffsetCm"), Offset.FirstOffset.X);
	LogValue(TEXT("FirstSmoothingSamplesAfterResim"), Offset.FirstSmoothingIndex == INDEX_NONE ? -1 : Offset.FirstSmoothingIndex - ResimIndex);
	LogValue(TEXT("SmoothingSamples"), NumSmoothingSamples);
	LogValue(TEXT("SmoothingSeconds"), static_cast<double>(NumSmoothingSamples) * LocalStepSeconds);
	LogValue(TEXT("EndDistanceCm"), EndDistanceCm);

	/** Continuous: the shown position never moves by more than one and a half times the share of the offset a whole local step of the decay takes. */
	const double MaxAllowedStepCm = 1.5 * DisplacementCm / static_cast<double>(FMath::FloorToInt32(DurationSeconds / LocalStepSeconds));
	Check(TEXT("FRT-47.1"), Offset.MaxRenderedStepCm <= MaxAllowedStepCm, FString::Printf(TEXT("the shown position moved at most %.3f cm between two ticks of the owner from the resimulation on, while the physics state moved %.0f cm in one step; at most %.2f cm expected"), Offset.MaxRenderedStepCm, DisplacementCm, MaxAllowedStepCm));
	Check(TEXT("FRT-47.2"), Offset.FirstSmoothingIndex != INDEX_NONE && FMath::Abs(Offset.FirstOffset.X - DisplacementCm) <= OffsetToleranceCm && FMath::Abs(Offset.FirstOffset.Y) <= OffsetToleranceCm && FMath::Abs(Offset.FirstOffset.Z) <= OffsetToleranceCm,
		FString::Printf(TEXT("the error offset starts at (%.3f, %.3f, %.3f) cm, expected the %.0f cm the head moved along X"), Offset.FirstOffset.X, Offset.FirstOffset.Y, Offset.FirstOffset.Z, DisplacementCm));
	/** The decay is set in seconds: a client whose step is twice as long shows the offset on half as many ticks. */
	const double SmoothingSeconds = static_cast<double>(NumSmoothingSamples) * LocalStepSeconds;
	Check(TEXT("FRT-47.3"), FMath::Abs(SmoothingSeconds - DurationSeconds) <= LocalStepSeconds && EndDistanceCm <= 0.1 && Samples.Last().Owner.ErrorOffsetAtTickEnd.IsZero(),
		FString::Printf(TEXT("the offset was shown on %d ticks of the owner, %.3f s (the configured %.1f s expected, give or take one tick of %.3f s), and the body is then shown %.4f cm from where it rests"), NumSmoothingSamples, SmoothingSeconds, DurationSeconds, LocalStepSeconds, EndDistanceCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	RecorderHash.Add(NumSmoothingSamples);
}

void FNetPhysFlowFrameRatioMoreSpec::RunComponentHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** The owner at ratio 2 and the observer at 1 beside a server at three step rates: the component's histories are as long as the rewind history of the world they are in. */
	const float StepRates[] = { 30.0f, 60.0f, 120.0f };
	for (const float StepRate : StepRates)
	{
		FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
		Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / StepRate;
		if (!FrameRatioRows::SetUp(*this, Options, Ratio, 1))
		{
			return;
		}
		FNetPhysPawnParams Params;
		Params.OwnerClient = OwnerClient;
		const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
		if (!Pawn.IsValid() || !Fixture.TickPhysicsFrames(60))
		{
			return;
		}
		IHost& Host = Fixture.GetHost();
		const FNetPhysPawnFlowStatus OwnerStatus = Host.GetPawnFlowStatus(Pawn, OwnerWorld);
		const FNetPhysPawnFlowStatus ObserverStatus = Host.GetPawnFlowStatus(Pawn, ObserverWorld);
		const int32 OwnerFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(OwnerClient));
		const int32 ObserverFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(ObserverClient));
		const int32 Rate = FMath::RoundToInt32(StepRate);
		LogValue(*FString::Printf(TEXT("OwnerRewindFrames.%dHz"), Rate), OwnerFrames);
		LogValue(*FString::Printf(TEXT("OwnerInputHistory.%dHz"), Rate), OwnerStatus.InputHistorySize);
		LogValue(*FString::Printf(TEXT("OwnerStateHistory.%dHz"), Rate), OwnerStatus.StateHistorySize);
		LogValue(*FString::Printf(TEXT("ObserverRewindFrames.%dHz"), Rate), ObserverFrames);
		LogValue(*FString::Printf(TEXT("ObserverInputHistory.%dHz"), Rate), ObserverStatus.InputHistorySize);
		LogValue(*FString::Printf(TEXT("ObserverStateHistory.%dHz"), Rate), ObserverStatus.StateHistorySize);
		Check(TEXT("FRT-06b.1"), OwnerFrames > 0 && OwnerStatus.InputHistorySize == OwnerFrames && OwnerStatus.StateHistorySize == OwnerFrames && ObserverStatus.InputHistorySize == ObserverFrames && ObserverStatus.StateHistorySize == ObserverFrames && ObserverFrames == Ratio * OwnerFrames,
			FString::Printf(TEXT("at %d server steps a second the owner at ratio %d holds %d rewind frames, %d inputs and %d states, the observer at ratio 1 holds %d, %d and %d; expected a component's histories as long as its world's rewind history, and the owner's half the observer's"),
				Rate, Ratio, OwnerFrames, OwnerStatus.InputHistorySize, OwnerStatus.StateHistorySize, ObserverFrames, ObserverStatus.InputHistorySize, ObserverStatus.StateHistorySize));
		RecorderHash.Add(OwnerStatus.InputHistorySize);
		RecorderHash.Add(OwnerStatus.StateHistorySize);
		Fixture.TearDown();
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
