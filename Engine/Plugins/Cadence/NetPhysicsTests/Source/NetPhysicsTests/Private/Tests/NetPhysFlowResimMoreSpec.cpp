// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "HAL/PlatformProcess.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Resim, second file: what makes a client resimulate, which frames it resimulates, and what the bodies are afterwards. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimMoreSpec, "Flow.Resim", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	enum class EThreshold : uint8
	{
		Position,
		Rotation,
		LinearVelocity,
		AngularVelocity,
	};

	/** The largest difference between one world's last belief of a body and the server's, over the server frames both recorded. */
	struct FStateDifference
	{
		double PositionCm = 0.0;
		double RotationDegrees = 0.0;
		double LinearVelocityCmPerSecond = 0.0;
		double AngularVelocityDegreesPerSecond = 0.0;
		int32 NumFramesCompared = 0;
	};

	FStateDifference MeasureDifference(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const;
	/** The difference over the last five frames the server recorded. */
	FStateDifference MeasureDifferenceNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const;

	/** RSM-03 for one threshold: a divergence just under it, then just over it. The control runs it with the threshold's check turned off. */
	void RunThreshold(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EThreshold Threshold, bool bThresholdEnabled);

	/** What one forced divergence of a pushed body did on the owner, with one console variable set as given. */
	struct FDivergenceResult
	{
		bool bRan = false;
		int32 NumResims = 0;
		/** Frames from the displaced frame to the first resimulated step and to the first step simulated forward after the resimulation. */
		int32 StartAfterDisplace = 0;
		int32 HeadAfterDisplace = 0;
		double ErrorAfterCm = 0.0;
		/** Where the owner has the body 60 frames after the displaced frame. */
		FVector ProbePosition = FVector::ZeroVector;
	};

	bool SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	bool TickUntilReady(int32 NumFrames);
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeRestingBodyParams(double X, double Y);
	/** One world's distance from the server's position of a body over the last frames both recorded; a huge value without a frame in common. */
	double MeasureErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const;
	int32 CountOwnerResims() const;

	/** RSM-04: bodies whose settings asset overrides the position threshold, one alone or two with different values. */
	void RunPerActorThresholds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bTwoActors);
	FDivergenceResult RunOneDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CVarName, const TCHAR* CVarValue);
	/** RSM-08b for one value of the step gate, on an owner that runs two physics steps per frame. ExpectedStepIndex is INDEX_NONE when either step may resimulate. */
	void RunStepGate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 Gate, int32 ExpectedStepIndex);
	void RunIslandNeighbour(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 ValidationSet);
	/** RSM-14 with runtime correction as given; its control runs it with the correction off. */
	void RunRuntimeCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bEnabled);
	/** RSM-12 for a pushed body and a stack of three: the owner's largest distance from the server per body, with a resimulation asked for every second frame or never. */
	void RunForcedResimsOnBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForceResims, const TCHAR* IdSuffix);
	void RunForcedResimsOnPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForceResims, const TCHAR* IdSuffix);

	/** How the owner's resimulations were spaced while the server alone pushed a body for three seconds. */
	struct FResimSpacing
	{
		bool bRan = false;
		int32 NumResims = 0;
		/** The fewest frames between the heads of two consecutive resimulations. */
		int32 MinGapFrames = MAX_int32;
		/** The smallest of those gaps less the cooldown the earlier resimulation asked for. */
		int32 MinGapOverCooldown = MAX_int32;
		double ErrorAfterCm = 0.0;
	};

	FResimSpacing RunCooldown(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 CooldownFrames, float DepthScale);
	/** RSM-07c with the performance guard as given; its control runs it with the guard off. */
	void RunPerformanceGuard(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bGuard);
	void RunIncompleteHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bIncompleteHistory);
	/** Runs Operation for both clients now and for the server once it is about to simulate the frame the clients simulate next, so every machine applies it on the same server frame. Returns that frame; INDEX_NONE when the clients do not agree on one. */
	int32 ApplyOnSameServerFrame(TFunctionRef<void(int32)> Operation);
	/** RSM-11: a body whose simulation, or whose collision, is turned off and on again on every machine, with a resimulation across each change. */
	void RunToggleInsideWindow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCollision, const TCHAR* IdPrefix);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr double ToleranceDegrees = 0.5;
	static constexpr double ToleranceCmPerSecond = 1.0;
	static constexpr double ToleranceDegreesPerSecond = 0.5;
	static constexpr double DisplacementCm = 50.0;
	/** Resimulations for ten corrections of the bottom box of a stack of five, and the stack's distance from the server after them: 10 and 1.86 cm in the first clean run, times 1.5. */
	static constexpr int32 MaxStackResims = 15;
	static constexpr double MaxStackDriftCm = 2.8;
	/** Resimulations for one brief push by a body the owner does not have: 1 in the first clean run, times 1.5. */
	static constexpr int32 MaxContactResims = 2;
	/** How far two end states may differ that each took its positions from the wire grid of whole centimetres. */
	static constexpr double WireGridCm = 1.0;
	/** Deep enough for a resimulation to start on frames the owner already has server states for: its lead plus the lag. */
	static constexpr int32 DepthWithTargets = 12;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimMoreSpec)

void FNetPhysFlowResimMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("RSM-03a Position threshold"), [this, Context]()
		{
			RunThreshold(Context, EThreshold::Position, /*bThresholdEnabled*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("RSM-03a"), { TEXT("RSM-03.2"), TEXT("RSM-03.3") }, [this, Context]()
		{
			RunThreshold(Context, EThreshold::Position, /*bThresholdEnabled*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-03b Rotation threshold"), [this, Context]()
		{
			RunThreshold(Context, EThreshold::Rotation, /*bThresholdEnabled*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-03c Linear velocity threshold"), [this, Context]()
		{
			RunThreshold(Context, EThreshold::LinearVelocity, /*bThresholdEnabled*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-03d Angular velocity threshold"), [this, Context]()
		{
			RunThreshold(Context, EThreshold::AngularVelocity, /*bThresholdEnabled*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-04a One actor with its own position threshold"), [this, Context]()
		{
			RunPerActorThresholds(Context, /*bTwoActors*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-04b Two actors with different position thresholds"), [this, Context]()
		{
			RunPerActorThresholds(Context, /*bTwoActors*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-05a Several requests in one step"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
			const int32 ShallowDepth = 5;
			const int32 DeepDepth = 9;
			Fixture.RequestResim(Body, OwnerClient, ShallowDepth);
			Fixture.RequestResim(Body, OwnerClient, DeepDepth);
			Fixture.TickPhysicsFrames(30);

			const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
			const int32 StartBeforeRequest = RequestFrame - Resim.StartServerFrame;
			LogValue(TEXT("Resims"), NumResims);
			LogValue(TEXT("StartBeforeRequestFrames"), StartBeforeRequest);
			LogValue(TEXT("ResimSteps"), Resim.NumSteps);
			Check(TEXT("RSM-05a.1"), NumResims == 1, FString::Printf(TEXT("two requests made in one step, %d and %d frames deep, gave %d resimulations (one expected)"), ShallowDepth, DeepDepth, NumResims));
			/** The search for a frame every body has a server state for may step back from the requested frame by one frame more than p.Resim.FindValidFrameNFramesBehind, which is 1. */
			Check(TEXT("RSM-05a.2"), NumResims >= 1 && StartBeforeRequest >= DeepDepth && StartBeforeRequest <= DeepDepth + 2,
				FString::Printf(TEXT("the resimulation starts %d frames before the frame of the requests: expected the deeper request of %d frames, or up to 2 frames before it"), StartBeforeRequest, DeepDepth));
			Recorder.AddRowsToHash(RecorderHash, RequestFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-05b A request during a resim"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

			/** While the first resimulation replays the frame 4 before the request, the script asks for another one from 6 frames before the request. */
			FNetPhysScriptedAction DuringResim;
			DuringResim.WorldIndex = OwnerWorld;
			DuringResim.BodyIndex = Body.Index;
			DuringResim.ServerFrame = RequestFrame - 4;
			DuringResim.bDuringResim = true;
			DuringResim.RequestResimFromServerFrame = RequestFrame - 6;
			Recorder.AddScriptedAction(DuringResim);
			Fixture.RequestResim(Body, OwnerClient, 9);
			Fixture.TickPhysicsFrames(4);
			const int32 NumResimsAfterFirst = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow FirstResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
			const bool bCoveredScriptedFrame = FirstResim.StartServerFrame <= DuringResim.ServerFrame && FirstResim.StartServerFrame + FirstResim.NumSteps > DuringResim.ServerFrame;
			Check(TEXT("RSM-05b.1"), NumResimsAfterFirst == 1 && bCoveredScriptedFrame,
				FString::Printf(TEXT("4 steps after the request the owner ran %d resimulations (one expected: the request made while it resimulated is ignored); the resimulation covered server frames %d to %d and the scripted request ran on frame %d"),
					NumResimsAfterFirst, FirstResim.StartServerFrame, FirstResim.StartServerFrame + FirstResim.NumSteps - 1, DuringResim.ServerFrame));

			/** The same request made on a forward step is served. */
			FNetPhysScriptedAction Forward;
			Forward.WorldIndex = OwnerWorld;
			Forward.BodyIndex = Body.Index;
			Forward.ServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 1;
			Forward.RequestResimFromServerFrame = Forward.ServerFrame - 4;
			Recorder.AddScriptedAction(Forward);
			Fixture.TickPhysicsFrames(10);
			const int32 NumResimsAfterSecond = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			const FNetPhysResimRow SecondResim = Recorder.GetResim(OwnerWorld, NumResimsBefore + 1);
			Check(TEXT("RSM-05b.2"), NumResimsAfterSecond == 2 && SecondResim.HeadLocalFrame - SecondResim.NumSteps == SecondResim.StartLocalFrame && SecondResim.StartServerFrame + SecondResim.NumSteps == Forward.ServerFrame + 1,
				FString::Printf(TEXT("the request repeated on the forward step of server frame %d gave %d resimulations in all (two expected), the second from server frame %d over %d steps (expected to run at the start of the next step, frame %d)"),
					Forward.ServerFrame, NumResimsAfterSecond, SecondResim.StartServerFrame, SecondResim.NumSteps, Forward.ServerFrame + 1));
			Recorder.AddRowsToHash(RecorderHash, RequestFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-06 Request for a frame without server states, IncompleteHistory on and off"), [this, Context]()
		{
			RunIncompleteHistory(Context, /*bIncompleteHistory*/ true);
			Fixture.TearDown();
			RunIncompleteHistory(Context, /*bIncompleteHistory*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-07a Cooldown"), [this, Context]()
		{
			constexpr int32 CooldownFrames = 10;
			const FResimSpacing Baseline = RunCooldown(Context, 0, 0.0f);
			Fixture.TearDown();
			const FResimSpacing Spaced = RunCooldown(Context, CooldownFrames, 0.0f);
			if (!Baseline.bRan || !Spaced.bRan)
			{
				return;
			}
			LogValue(TEXT("Resims.Baseline"), Baseline.NumResims);
			LogValue(TEXT("MinGapFrames.Baseline"), Baseline.MinGapFrames);
			LogValue(TEXT("Resims.Cooldown"), Spaced.NumResims);
			LogValue(TEXT("MinGapFrames.Cooldown"), Spaced.MinGapFrames);
			Check(TEXT("RSM-07a.Scenario"), Baseline.NumResims >= 3 && Baseline.MinGapFrames < CooldownFrames,
				FString::Printf(TEXT("without a cooldown the owner resimulated %d times, as little as %d frames apart (at least 3 times and closer than %d frames expected: the scenario asks more often than the cooldown allows)"), Baseline.NumResims, Baseline.MinGapFrames, CooldownFrames));
			Check(TEXT("RSM-07a.1"), Spaced.NumResims >= 2 && Spaced.MinGapFrames >= CooldownFrames,
				FString::Printf(TEXT("with p.Resim.CooldownFrames %d the owner resimulated %d times, at least %d frames apart (at least %d expected)"), CooldownFrames, Spaced.NumResims, Spaced.MinGapFrames, CooldownFrames));
			Check(TEXT("RSM-07a.2"), Baseline.ErrorAfterCm <= ToleranceCm && Spaced.ErrorAfterCm <= ToleranceCm,
				FString::Printf(TEXT("once the push is over the owner is %.3f cm from the server without a cooldown and %.3f cm with it (tolerance %.1f cm): a request refused during the cooldown is served later"), Baseline.ErrorAfterCm, Spaced.ErrorAfterCm, ToleranceCm));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-07b Depth-scaled cooldown"), [this, Context]()
		{
			const float DepthScale = 2.0f;
			const FResimSpacing Scaled = RunCooldown(Context, 0, DepthScale);
			if (!Scaled.bRan)
			{
				return;
			}
			LogValue(TEXT("Resims"), Scaled.NumResims);
			LogValue(TEXT("MinGapFrames"), Scaled.MinGapFrames);
			LogValue(TEXT("MinGapOverCooldown"), Scaled.MinGapOverCooldown);
			Check(TEXT("RSM-07b.1"), Scaled.NumResims >= 2 && Scaled.MinGapOverCooldown >= 0,
				FString::Printf(TEXT("with p.Resim.CooldownDepthScale %.1f the owner resimulated %d times; the closest pair is %d frames apart and no pair is closer than the depth of the earlier resimulation times the scale asks (smallest margin %d frames, 0 or more expected)"), DepthScale, Scaled.NumResims, Scaled.MinGapFrames, Scaled.MinGapOverCooldown));
			Check(TEXT("RSM-07b.2"), Scaled.ErrorAfterCm <= ToleranceCm, FString::Printf(TEXT("once the push is over the owner is %.3f cm from the server; tolerance %.1f cm"), Scaled.ErrorAfterCm, ToleranceCm));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-07c Performance guard"), [this, Context]()
		{
			RunPerformanceGuard(Context, /*bGuard*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("RSM-07c"), { TEXT("RSM-07c.1") }, [this, Context]()
		{
			RunPerformanceGuard(Context, /*bGuard*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-10 Body spawned and destroyed inside the window"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Anchor = Host.SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

			/** Two frames after the new body reaches the owner, the owner resimulates frames from before it had the body. */
			const FNetPhysBodyId Late = Host.SpawnBody(MakeRestingBodyParams(0.0, 600.0));
			const bool bAppeared = Fixture.TickUntil([this, Late, OwnerWorld]() { return Fixture.GetHost().GetPhysicsObject(Late, OwnerWorld) != nullptr; }, 60);
			Fixture.TickFrames(2);
			Fixture.RequestResim(Anchor, OwnerClient, DepthWithTargets);
			Fixture.TickPhysicsFrames(40);
			const FNetPhysResimRow SpawnResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
			const int32 NumResimsAfterSpawn = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			/** A frame the owner first simulated without the body has no forward row of it: its first row there is of the resimulation. */
			FNetPhysStateRow Row;
			const bool bExistedAtStart = Recorder.FindState(OwnerWorld, Late.Index, SpawnResim.StartServerFrame, ENetPhysPass::First, Row) && Row.Pass == 0;
			const bool bExistedAtEnd = Recorder.FindState(OwnerWorld, Late.Index, SpawnResim.StartServerFrame + SpawnResim.NumSteps - 1, ENetPhysPass::First, Row) && Row.Pass == 0;
			const double AnchorErrorAfterSpawn = MeasureErrorNow(Anchor, OwnerWorld);
			const double LateErrorCm = MeasureErrorNow(Late, OwnerWorld);
			LogValue(TEXT("LateBodyErrorCm"), LateErrorCm);
			Check(TEXT("RSM-10.Spawned"), bAppeared && NumResimsAfterSpawn == 1 && !bExistedAtStart && bExistedAtEnd,
				FString::Printf(TEXT("the owner got the new body: %d, then ran %d resimulations (one expected) over frames %d to %d; it had the body on the first of them: %d (not expected) and on the last: %d (expected)"), bAppeared ? 1 : 0, NumResimsAfterSpawn, SpawnResim.StartServerFrame, SpawnResim.StartServerFrame + SpawnResim.NumSteps - 1, bExistedAtStart ? 1 : 0, bExistedAtEnd ? 1 : 0));
			Check(TEXT("RSM-10.1"), AnchorErrorAfterSpawn <= ToleranceCm && LateErrorCm <= ToleranceCm,
				FString::Printf(TEXT("after a resimulation across the frame the body appeared on, the owner has it %.3f cm and the older body %.3f cm from the server's; tolerance %.1f cm"), LateErrorCm, AnchorErrorAfterSpawn, ToleranceCm));

			/** Two frames after the body is gone from the owner, the owner resimulates frames on which it still had it. */
			Host.DestroyBody(Late);
			const bool bGone = Fixture.TickUntil([this, Late, OwnerWorld]() { return !Fixture.GetHost().DoesBodyExist(Late, OwnerWorld); }, 60);
			Fixture.TickFrames(2);
			Fixture.RequestResim(Anchor, OwnerClient, DepthWithTargets);
			Fixture.TickPhysicsFrames(40);
			const int32 NumResimsAfterDestroy = Recorder.NumResims(OwnerWorld) - NumResimsBefore - NumResimsAfterSpawn;
			const FNetPhysResimRow DestroyResim = Recorder.GetResim(OwnerWorld, NumResimsBefore + NumResimsAfterSpawn);
			const bool bExistedInWindow = Recorder.FindState(OwnerWorld, Late.Index, DestroyResim.StartServerFrame, ENetPhysPass::First, Row) && Row.Pass == 0;
			const double AnchorErrorAfterDestroy = MeasureErrorNow(Anchor, OwnerWorld);
			Check(TEXT("RSM-10.Destroyed"), bGone && NumResimsAfterDestroy == 1 && bExistedInWindow,
				FString::Printf(TEXT("the body was gone from the owner: %d, then the owner ran %d resimulations (one expected) from frame %d, on which it still had the body: %d (expected)"), bGone ? 1 : 0, NumResimsAfterDestroy, DestroyResim.StartServerFrame, bExistedInWindow ? 1 : 0));
			Check(TEXT("RSM-10.2"), AnchorErrorAfterDestroy <= ToleranceCm && !Host.DoesBodyExist(Late, OwnerWorld),
				FString::Printf(TEXT("after a resimulation across the frame the body was destroyed on, the owner has the older body %.3f cm from the server's (tolerance %.1f cm) and the destroyed body is still gone"), AnchorErrorAfterDestroy, ToleranceCm));
			Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-11a Physics off and on inside the window"), [this, Context]()
		{
			RunToggleInsideWindow(Context, /*bCollision*/ false, TEXT("RSM-11a"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-11b Collision off and on inside the window"), [this, Context]()
		{
			RunToggleInsideWindow(Context, /*bCollision*/ true, TEXT("RSM-11b"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-18 Server reads a past state from its rewind data"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsHistoryCapture = true;
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			/** The body slides, so where it was ten frames ago is not where it is now. */
			const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 5;
			FNetPhysScriptedForce Push;
			Push.BodyIndex = Body.Index;
			Push.Acceleration = FVector(1000.0, 0.0, 0.0);
			Push.StartServerFrame = ScriptStartFrame;
			Push.EndServerFrame = ScriptStartFrame + 90;
			Recorder.AddScriptedForce(Push);
			Fixture.TickPhysicsFrames(45);

			const int32 PastFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 10;
			Recorder.RequestPastState(FNetPhysFixture::ServerWorldIndex, Body.Index, PastFrame);
			Fixture.TickFrames(2);
			FNetPhysStateRow PastRow;
			FNetPhysStateRow RecordedRow;
			FNetPhysStateRow NowRow;
			const bool bHasPast = Recorder.FindPastState(FNetPhysFixture::ServerWorldIndex, Body.Index, PastFrame, PastRow);
			const bool bHasRecorded = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, PastFrame, ENetPhysPass::Last, RecordedRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, PastFrame + 10, ENetPhysPass::Last, NowRow);
			const double PositionDifferenceCm = FVector::Dist(PastRow.Position, RecordedRow.Position);
			const double VelocityDifference = FVector::Dist(PastRow.LinearVelocity, RecordedRow.LinearVelocity);
			const double TravelSinceCm = FVector::Dist(NowRow.Position, RecordedRow.Position);
			LogValue(TEXT("PositionDifferenceCm"), PositionDifferenceCm);
			LogValue(TEXT("VelocityDifferenceCmPerSecond"), VelocityDifference);
			LogValue(TEXT("TravelSinceCm"), TravelSinceCm);
			Check(TEXT("RSM-18.1"), bHasPast && bHasRecorded && PositionDifferenceCm <= 0.001 && VelocityDifference <= 0.001 && TravelSinceCm >= 10.0,
				FString::Printf(TEXT("the server's rewind data has the body's state of ten frames ago: %d; it is %.5f cm and %.5f cm/s from what the body was at the start of that step (0.001 allowed), %.1f cm before where the body is ten frames later (at least 10 cm expected)"), bHasPast ? 1 : 0, PositionDifferenceCm, VelocityDifference, TravelSinceCm));
			Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-20 A server-only body pushing a predicted body"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

			/** The pusher is not replicated. It flies at the body, hits it about a third of a second later and is pulled back the way it came: one brief contact. */
			FNetPhysBodyParams PusherParams = MakeRestingBodyParams(-400.0, 0.0);
			PusherParams.bServerOnly = true;
			PusherParams.bEnableGravity = false;
			PusherParams.LinearDamping = 0.0f;
			PusherParams.LinearVelocity = FVector(1100.0, 0.0, 0.0);
			const FNetPhysBodyId Pusher = Host.SpawnBody(PusherParams);
			FNetPhysScriptedForce PullBack;
			PullBack.BodyIndex = Pusher.Index;
			PullBack.Acceleration = FVector(-1500.0, 0.0, 0.0);
			PullBack.StartServerFrame = BaseServerFrame;
			PullBack.EndServerFrame = BaseServerFrame + 60;
			PullBack.OnlyWorldIndex = FNetPhysFixture::ServerWorldIndex;
			Recorder.AddScriptedForce(PullBack);

			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
			Fixture.TickPhysicsFrames(120);
			const int32 NumResimsForContact = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			Fixture.TickPhysicsFrames(120);
			const int32 NumResimsLater = Recorder.NumResims(OwnerWorld) - NumResimsBefore - NumResimsForContact;

			FNetPhysStateRow StartRow;
			FNetPhysStateRow EndRow;
			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, BaseServerFrame, ENetPhysPass::Last, StartRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, EndRow);
			const double PushedCm = bHasRows ? FVector::Dist(StartRow.Position, EndRow.Position) : 0.0;
			const bool bOwnerHasPusher = Host.GetPhysicsObject(Pusher, OwnerWorld) != nullptr;
			LogValue(TEXT("PushedCm"), PushedCm);
			LogValue(TEXT("ResimsForContact"), NumResimsForContact);
			LogValue(TEXT("ResimsLater"), NumResimsLater);
			Check(TEXT("RSM-20.Scenario"), PushedCm >= 20.0 && !bOwnerHasPusher, FString::Printf(TEXT("on the server the body was pushed %.1f cm (at least 20 cm expected) by a body the owner has: %d (not expected)"), PushedCm, bOwnerHasPusher ? 1 : 0));
			Check(TEXT("RSM-20.1"), NumResimsForContact >= 1 && NumResimsForContact <= MaxContactResims, FString::Printf(TEXT("the owner resimulated %d times for the one contact (at least once expected, ceiling %d)"), NumResimsForContact, MaxContactResims));
			const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
			LogValue(TEXT("OwnerErrorCm"), ErrorCm);
			Check(TEXT("RSM-20.2"), NumResimsLater == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("in the 4 s after it the owner resimulated %d times (none expected: no storm) and is %.3f cm from the server; tolerance %.1f cm"), NumResimsLater, ErrorCm, ToleranceCm));
			Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-08a RewindBeforeAdvance 0 and 1"), [this, Context]()
		{
			const FDivergenceResult Before = RunOneDivergence(Context, TEXT("p.Resim.RewindBeforeAdvance"), TEXT("1"));
			Fixture.TearDown();
			const FDivergenceResult After = RunOneDivergence(Context, TEXT("p.Resim.RewindBeforeAdvance"), TEXT("0"));
			if (!Before.bRan || !After.bRan)
			{
				return;
			}
			LogValue(TEXT("HeadAfterDisplace.Before"), Before.HeadAfterDisplace);
			LogValue(TEXT("HeadAfterDisplace.After"), After.HeadAfterDisplace);
			Check(TEXT("RSM-08a.1"), Before.NumResims == 1 && After.NumResims == 1 && Before.ErrorAfterCm <= ToleranceCm && After.ErrorAfterCm <= ToleranceCm,
				FString::Printf(TEXT("the displacement was corrected by %d resimulations to %.3f cm from the server with the rewind before the advance, and by %d to %.3f cm with it after (one each expected; tolerance %.1f cm)"), Before.NumResims, Before.ErrorAfterCm, After.NumResims, After.ErrorAfterCm, ToleranceCm));
			const double EndStateDifferenceCm = FVector::Dist(Before.ProbePosition, After.ProbePosition);
			LogValue(TEXT("EndStateDifferenceCm"), EndStateDifferenceCm);
			Check(TEXT("RSM-08a.2"), EndStateDifferenceCm <= WireGridCm, FString::Printf(TEXT("60 frames after the displaced frame the owner has the body %.4f cm apart in the two runs (the same end state expected, to the %.1f cm of the wire grid)"), EndStateDifferenceCm, WireGridCm));
			Check(TEXT("RSM-08a.3"), After.HeadAfterDisplace - Before.HeadAfterDisplace == 1,
				FString::Printf(TEXT("the resimulation lands %d frames after the displaced frame with the rewind before the advance and %d frames after it with the rewind after (one step later expected)"), Before.HeadAfterDisplace, After.HeadAfterDisplace));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-08b ResimulateOnSpecifiedStep with two steps per frame"), [this, Context]()
		{
			RunStepGate(Context, /*Gate*/ 1, /*ExpectedStepIndex*/ 0);
			Fixture.TearDown();
			RunStepGate(Context, /*Gate*/ 2, /*ExpectedStepIndex*/ 1);
			Fixture.TearDown();
			RunStepGate(Context, /*Gate*/ -1, /*ExpectedStepIndex*/ 1);
			Fixture.TearDown();
			RunStepGate(Context, /*Gate*/ 0, /*ExpectedStepIndex*/ INDEX_NONE);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-09a Island neighbour without targets, validation set 0"), [this, Context]()
		{
			RunIslandNeighbour(Context, /*ValidationSet*/ 0);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-09b Island neighbour without targets, validation set 1"), [this, Context]()
		{
			RunIslandNeighbour(Context, /*ValidationSet*/ 1);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-09c Island neighbour without targets, validation set 2"), [this, Context]()
		{
			RunIslandNeighbour(Context, /*ValidationSet*/ 2);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-12a Forced resims every 2 frames: pushed body and stack"), [this, Context]()
		{
			RunForcedResimsOnBodies(Context, /*bForceResims*/ false, TEXT("Baseline"));
			Fixture.TearDown();
			RunForcedResimsOnBodies(Context, /*bForceResims*/ true, TEXT("Forced"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-12b Forced resims every 2 frames: pawn with input"), [this, Context]()
		{
			RunForcedResimsOnPawn(Context, /*bForceResims*/ false, TEXT("Baseline"));
			Fixture.TearDown();
			RunForcedResimsOnPawn(Context, /*bForceResims*/ true, TEXT("Forced"));
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("RSM-13 Stack of 5 boxes under repeated corrections"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			constexpr int32 NumBoxes = 5;
			FNetPhysBodyId Boxes[NumBoxes];
			for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
			{
				FNetPhysBodyParams BoxParams = MakeRestingBodyParams(0.0, 0.0);
				BoxParams.Location.Z += BoxIndex * (2.0 * Host.GetBodyHalfHeight() + 0.5);
				Boxes[BoxIndex] = Host.SpawnBody(BoxParams);
			}
			if (!TickUntilReady(90))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			double SettledErrorCm = 0.0;
			for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
			{
				SettledErrorCm = FMath::Max(SettledErrorCm, MeasureErrorNow(Boxes[BoxIndex], OwnerWorld));
			}
			LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
			Check(TEXT("RSM-13.Settled"), SettledErrorCm <= ToleranceCm, FString::Printf(TEXT("before any correction the owner's stack is at most %.3f cm from the server's; tolerance %.1f cm"), SettledErrorCm, ToleranceCm));

			/** The bottom box is moved past the position threshold on the owner ten times, one second apart. */
			constexpr int32 NumCorrections = 10;
			const double BottomDisplacementCm = 15.0;
			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
			for (int32 CorrectionIndex = 0; CorrectionIndex < NumCorrections; ++CorrectionIndex)
			{
				Fixture.DisplaceOnClient(Boxes[0], OwnerClient, FVector(BottomDisplacementCm, 0.0, 0.0));
				Fixture.TickPhysicsFrames(30);
			}
			Fixture.TickPhysicsFrames(90);
			const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			LogValue(TEXT("Resims"), NumResims);
			Check(TEXT("RSM-13.1"), NumResims >= NumCorrections && NumResims <= MaxStackResims, FString::Printf(TEXT("%d displacements of the bottom box by %.0f cm gave %d resimulations on the owner (at least one each expected, ceiling %d)"), NumCorrections, BottomDisplacementCm, NumResims, MaxStackResims));

			double DriftCm = 0.0;
			for (int32 BoxIndex = 0; BoxIndex < NumBoxes; ++BoxIndex)
			{
				const double BoxDriftCm = MeasureErrorNow(Boxes[BoxIndex], OwnerWorld);
				LogValue(*FString::Printf(TEXT("DriftCm.Box%d"), BoxIndex), BoxDriftCm);
				DriftCm = FMath::Max(DriftCm, BoxDriftCm);
			}
			Check(TEXT("RSM-13.2"), DriftCm <= MaxStackDriftCm, FString::Printf(TEXT("after the corrections the owner's boxes are at most %.3f cm from the server's at the same server frames; ceiling %.1f cm"), DriftCm, MaxStackDriftCm));
			Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-14 Runtime correction instead of resim"), [this, Context]()
		{
			RunRuntimeCorrection(Context, /*bEnabled*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("RSM-14"), { TEXT("RSM-14.2") }, [this, Context]()
		{
			RunRuntimeCorrection(Context, /*bEnabled*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("RSM-16 Server with history capture on"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsHistoryCapture = true;
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(0.0, 0.0));
			const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 600.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
			if (!TickUntilReady(30))
			{
				return;
			}
			const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
			{
				return;
			}
			const bool bServerCaptures = FNetPhysFixture::HasRewindData(Fixture.GetServerWorld());
			Check(TEXT("RSM-16.1"), bServerCaptures, FString::Printf(TEXT("with history capture on the server solver has rewind data: %d (expected)"), bServerCaptures ? 1 : 0));

			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Host.SetPawnMoveInput(Pawn, FVector2D(1.0, 0.0));
			Fixture.TickPhysicsFrames(30);
			Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
			Fixture.TickPhysicsFrames(90);

			const int32 NumServerResims = Recorder.NumResims(FNetPhysFixture::ServerWorldIndex);
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			const double BodyErrorCm = MeasureErrorNow(Body, OwnerWorld);
			const double PawnErrorCm = MeasureErrorNow(Pawn, OwnerWorld);
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
			LogValue(TEXT("PawnErrorCm"), PawnErrorCm);
			Check(TEXT("RSM-16.2"), NumServerResims == 0 && NumOwnerResims >= 1, FString::Printf(TEXT("the server resimulated %d times in the whole case (never expected) while the owner resimulated %d times for a displaced body and a driven pawn (at least once expected)"), NumServerResims, NumOwnerResims));
			Check(TEXT("RSM-16.3"), BodyErrorCm <= ToleranceCm && PawnErrorCm <= ToleranceCm, FString::Printf(TEXT("afterwards the owner's body is %.3f cm and its pawn %.3f cm from the server's; tolerance %.1f cm"), BodyErrorCm, PawnErrorCm, ToleranceCm));
			Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("RSM-17 ApplyTargetsWhileResimulating on and off"), [this, Context]()
		{
			const FDivergenceResult On = RunOneDivergence(Context, TEXT("np2.Resim.ApplyTargetsWhileResimulating"), TEXT("1"));
			Fixture.TearDown();
			const FDivergenceResult Off = RunOneDivergence(Context, TEXT("np2.Resim.ApplyTargetsWhileResimulating"), TEXT("0"));
			if (!On.bRan || !Off.bRan)
			{
				return;
			}
			Check(TEXT("RSM-17.1"), On.NumResims == 1 && Off.NumResims == 1 && On.ErrorAfterCm <= ToleranceCm && Off.ErrorAfterCm <= ToleranceCm,
				FString::Printf(TEXT("the displacement was corrected by %d resimulations to %.3f cm from the server with targets applied on every resimulated step, and by %d to %.3f cm with targets on the first step only (one each expected; tolerance %.1f cm)"), On.NumResims, On.ErrorAfterCm, Off.NumResims, Off.ErrorAfterCm, ToleranceCm));
			const double EndStateDifferenceCm = FVector::Dist(On.ProbePosition, Off.ProbePosition);
			LogValue(TEXT("EndStateDifferenceCm"), EndStateDifferenceCm);
			Check(TEXT("RSM-17.2"), EndStateDifferenceCm <= WireGridCm, FString::Printf(TEXT("60 frames after the displaced frame the owner has the body %.4f cm apart in the two runs (the same end state expected, to the %.1f cm of the wire grid)"), EndStateDifferenceCm, WireGridCm));
		}, ENetPhysHostCapability::Body);
	});
}

FNetPhysFlowResimMoreSpec::FStateDifference FNetPhysFlowResimMoreSpec::MeasureDifference(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FStateDifference Difference;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, Row) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
		{
			++Difference.NumFramesCompared;
			Difference.PositionCm = FMath::Max(Difference.PositionCm, FVector::Dist(Row.Position, ServerRow.Position));
			Difference.RotationDegrees = FMath::Max(Difference.RotationDegrees, FMath::RadiansToDegrees(Row.Rotation.AngularDistance(ServerRow.Rotation)));
			Difference.LinearVelocityCmPerSecond = FMath::Max(Difference.LinearVelocityCmPerSecond, FVector::Dist(Row.LinearVelocity, ServerRow.LinearVelocity));
			Difference.AngularVelocityDegreesPerSecond = FMath::Max(Difference.AngularVelocityDegreesPerSecond, FMath::RadiansToDegrees(FVector::Dist(Row.AngularVelocity, ServerRow.AngularVelocity)));
		}
	}
	return Difference;
}

FNetPhysFlowResimMoreSpec::FStateDifference FNetPhysFlowResimMoreSpec::MeasureDifferenceNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const
{
	/** The server trails the clients, so the newest frames both have are the server's newest. */
	const int32 LatestServerFrame = Fixture.GetRecorder().GetLatestServerFrame(UE::NetPhysics::Tests::FNetPhysFixture::ServerWorldIndex, Body.Index);
	return MeasureDifference(Body, WorldIndex, LatestServerFrame - 4, LatestServerFrame);
}

void FNetPhysFlowResimMoreSpec::RunThreshold(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EThreshold Threshold, bool bThresholdEnabled)
{
	using namespace UE::NetPhysics::Tests;

	/** Only the check of the threshold under test runs, so a divergence under it stays for as long as the case looks. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	FPhysicsReplicationResimulationSettings& Settings = Options.PhysicsSettings.PhysicsPrediction.ResimulationSettings;
	Settings.bEnableResimulationErrorPositionThreshold = bThresholdEnabled && Threshold == EThreshold::Position;
	Settings.bEnableResimulationErrorRotationThreshold = bThresholdEnabled && Threshold == EThreshold::Rotation;
	Settings.bEnableResimulationErrorLinearVelocityThreshold = bThresholdEnabled && Threshold == EThreshold::LinearVelocity;
	Settings.bEnableResimulationErrorAngularVelocityThreshold = bThresholdEnabled && Threshold == EThreshold::AngularVelocity;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** A body that floats at rest keeps whatever pose or velocity it is given. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}

	/** Half a unit under the threshold, then one unit more: half a unit over it. */
	const double Margin = 0.5;
	FNetPhysPerturbation Under;
	FNetPhysPerturbation Step;
	double ThresholdValue = 0.0;
	const TCHAR* Unit = TEXT("");
	switch (Threshold)
	{
	case EThreshold::Position:
		ThresholdValue = Settings.ResimulationErrorPositionThreshold;
		Unit = TEXT("cm");
		Under.Position = FVector(ThresholdValue - Margin, 0.0, 0.0);
		Step.Position = FVector(2.0 * Margin, 0.0, 0.0);
		break;
	case EThreshold::Rotation:
		ThresholdValue = Settings.ResimulationErrorRotationThreshold;
		Unit = TEXT("degrees");
		Under.Rotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(ThresholdValue - Margin));
		Step.Rotation = FQuat(FVector::UpVector, FMath::DegreesToRadians(2.0 * Margin));
		break;
	case EThreshold::LinearVelocity:
		ThresholdValue = Settings.ResimulationErrorLinearVelocityThreshold;
		Unit = TEXT("cm/s");
		Under.LinearVelocity = FVector(ThresholdValue - Margin, 0.0, 0.0);
		Step.LinearVelocity = FVector(2.0 * Margin, 0.0, 0.0);
		break;
	default:
		ThresholdValue = Settings.ResimulationErrorAngularVelocityThreshold;
		Unit = TEXT("degrees/s");
		Under.AngularVelocity = FVector(0.0, 0.0, ThresholdValue - Margin);
		Step.AngularVelocity = FVector(0.0, 0.0, 2.0 * Margin);
		break;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 PerturbFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);

	auto GetJudgedDifference = [Threshold](const FStateDifference& Difference)
	{
		switch (Threshold)
		{
		case EThreshold::Position: return Difference.PositionCm;
		case EThreshold::Rotation: return Difference.RotationDegrees;
		case EThreshold::LinearVelocity: return Difference.LinearVelocityCmPerSecond;
		default: return Difference.AngularVelocityDegreesPerSecond;
		}
	};

	Fixture.PerturbOnClient(Body, OwnerClient, Under);
	Fixture.TickPhysicsFrames(45);
	const int32 NumResimsUnder = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const double DifferenceUnder = GetJudgedDifference(MeasureDifferenceNow(Body, OwnerWorld));
	LogValue(TEXT("ResimsUnder"), NumResimsUnder);
	LogValue(TEXT("DifferenceUnder"), DifferenceUnder);
	Check(TEXT("RSM-03.1"), NumResimsUnder == 0 && FMath::Abs(DifferenceUnder - (ThresholdValue - Margin)) <= 0.1,
		FString::Printf(TEXT("the owner resimulated %d times in 45 frames with the body %.3f %s off the server's, under the threshold of %.1f (no resimulation and a difference of %.1f expected)"), NumResimsUnder, DifferenceUnder, Unit, ThresholdValue, ThresholdValue - Margin));

	Fixture.PerturbOnClient(Body, OwnerClient, Step);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsOver = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore - NumResimsUnder;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("ResimsOver"), NumResimsOver);
	Check(TEXT("RSM-03.2"), NumResimsOver == 1 && NumObserverResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times in 60 frames once the body was %.1f %s off, over the threshold of %.1f (one expected); the observer, which nothing moved, %d times (none expected)"), NumResimsOver, ThresholdValue + Margin, Unit, ThresholdValue, NumObserverResims));

	const FStateDifference After = MeasureDifferenceNow(Body, OwnerWorld);
	LogValue(TEXT("PositionDifferenceAfterCm"), After.PositionCm);
	LogValue(TEXT("RotationDifferenceAfterDegrees"), After.RotationDegrees);
	LogValue(TEXT("LinearVelocityDifferenceAfter"), After.LinearVelocityCmPerSecond);
	LogValue(TEXT("AngularVelocityDifferenceAfter"), After.AngularVelocityDegreesPerSecond);
	const bool bAgrees = After.NumFramesCompared > 0 && After.PositionCm <= ToleranceCm && After.RotationDegrees <= ToleranceDegrees && After.LinearVelocityCmPerSecond <= ToleranceCmPerSecond && After.AngularVelocityDegreesPerSecond <= ToleranceDegreesPerSecond;
	Check(TEXT("RSM-03.3"), bAgrees, FString::Printf(TEXT("afterwards the owner is %.3f cm, %.3f degrees, %.3f cm/s and %.3f degrees/s from the server at the same server frames over %d frames (tolerances %.1f, %.1f, %.1f, %.1f)"),
		After.PositionCm, After.RotationDegrees, After.LinearVelocityCmPerSecond, After.AngularVelocityDegreesPerSecond, After.NumFramesCompared, ToleranceCm, ToleranceDegrees, ToleranceCmPerSecond, ToleranceDegreesPerSecond));

	Recorder.AddRowsToHash(RecorderHash, PerturbFrame);
}

bool FNetPhysFlowResimMoreSpec::SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

bool FNetPhysFlowResimMoreSpec::TickUntilReady(int32 NumFrames)
{
	return Fixture.TickUntilSynced() && Fixture.TickUntilBodiesReplicated() && Fixture.TickPhysicsFrames(NumFrames);
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowResimMoreSpec::MakeRestingBodyParams(double X, double Y)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(X, Y, Fixture.GetHost().GetBodyHalfHeight() + 1.0);
	return BodyParams;
}

double FNetPhysFlowResimMoreSpec::MeasureErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const
{
	const FStateDifference Difference = MeasureDifferenceNow(Body, WorldIndex);
	return Difference.NumFramesCompared > 0 ? Difference.PositionCm : TNumericLimits<double>::Max();
}

int32 FNetPhysFlowResimMoreSpec::CountOwnerResims() const
{
	return Fixture.GetRecorder().NumResims(UE::NetPhysics::Tests::FNetPhysFixture::GetClientWorldIndex(OwnerClient));
}

void FNetPhysFlowResimMoreSpec::RunPerActorThresholds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bTwoActors)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const double ProjectThresholdCm = Options.PhysicsSettings.PhysicsPrediction.ResimulationSettings.ResimulationErrorPositionThreshold;
	const double WideThresholdCm = 30.0;
	const double NarrowThresholdCm = 5.0;

	/** One body tolerates more than the project's threshold, the other less. */
	FNetPhysBodyParams WideParams = MakeRestingBodyParams(0.0, 0.0);
	WideParams.bHasSettings = true;
	WideParams.Settings.bOverrideResimulationErrorPositionThreshold = true;
	WideParams.Settings.ResimulationErrorPositionThreshold = static_cast<float>(WideThresholdCm);
	const FNetPhysBodyId WideBody = Host.SpawnBody(WideParams);
	FNetPhysBodyId NarrowBody;
	if (bTwoActors)
	{
		FNetPhysBodyParams NarrowParams = MakeRestingBodyParams(0.0, 600.0);
		NarrowParams.bHasSettings = true;
		NarrowParams.Settings.bOverrideResimulationErrorPositionThreshold = true;
		NarrowParams.Settings.ResimulationErrorPositionThreshold = static_cast<float>(NarrowThresholdCm);
		NarrowBody = Host.SpawnBody(NarrowParams);
	}
	if (!TickUntilReady(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const TCHAR* IdPrefix = bTwoActors ? TEXT("RSM-04b") : TEXT("RSM-04a");

	/** Between the project's threshold and the body's own: no resimulation. */
	const double UnderWideCm = 20.0;
	int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(WideBody, OwnerClient, FVector(UnderWideCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsUnderWide = CountOwnerResims() - NumResimsBefore;
	const double ErrorUnderWide = MeasureErrorNow(WideBody, OwnerWorld);
	LogValue(TEXT("Resims.UnderWide"), NumResimsUnderWide);
	LogValue(TEXT("ErrorCm.UnderWide"), ErrorUnderWide);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), NumResimsUnderWide == 0 && FMath::Abs(ErrorUnderWide - UnderWideCm) <= 0.5,
		FString::Printf(TEXT("the body with its own threshold of %.0f cm, moved %.0f cm on the owner (project threshold %.0f cm): %d resimulations (none expected), still %.3f cm from the server's (the %.0f cm expected)"), WideThresholdCm, UnderWideCm, ProjectThresholdCm, NumResimsUnderWide, ErrorUnderWide, UnderWideCm));

	if (bTwoActors)
	{
		/** Between the body's own threshold and the project's: one resimulation. */
		const double OverNarrowCm = 8.0;
		NumResimsBefore = CountOwnerResims();
		Fixture.DisplaceOnClient(NarrowBody, OwnerClient, FVector(OverNarrowCm, 0.0, 0.0));
		Fixture.TickPhysicsFrames(60);
		const int32 NumResimsOverNarrow = CountOwnerResims() - NumResimsBefore;
		const double ErrorOverNarrow = MeasureErrorNow(NarrowBody, OwnerWorld);
		LogValue(TEXT("Resims.OverNarrow"), NumResimsOverNarrow);
		LogValue(TEXT("ErrorCm.OverNarrow"), ErrorOverNarrow);
		Check(*FString::Printf(TEXT("%s.2"), IdPrefix), NumResimsOverNarrow == 1 && ErrorOverNarrow <= ToleranceCm,
			FString::Printf(TEXT("the body with its own threshold of %.0f cm, moved %.0f cm on the owner (project threshold %.0f cm): %d resimulations (one expected), %.3f cm from the server's after; tolerance %.1f cm"), NarrowThresholdCm, OverNarrowCm, ProjectThresholdCm, NumResimsOverNarrow, ErrorOverNarrow, ToleranceCm));
	}

	/** Past its own threshold: one resimulation. With two actors the resimulation for the other body has brought this one back to the server's, so its step is what is left to the same total. */
	const double TotalOverWideCm = 35.0;
	const double ErrorBeforeOverWide = bTwoActors ? MeasureErrorNow(WideBody, OwnerWorld) : UnderWideCm;
	const double StepOverWideCm = bTwoActors ? TotalOverWideCm - ErrorBeforeOverWide : 15.0;
	LogValue(TEXT("ErrorCm.BeforeOverWide"), ErrorBeforeOverWide);
	NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(WideBody, OwnerClient, FVector(StepOverWideCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsOverWide = CountOwnerResims() - NumResimsBefore;
	const double ErrorOverWide = MeasureErrorNow(WideBody, OwnerWorld);
	LogValue(TEXT("Resims.OverWide"), NumResimsOverWide);
	LogValue(TEXT("ErrorCm.OverWide"), ErrorOverWide);
	Check(*FString::Printf(TEXT("%s.3"), IdPrefix), NumResimsOverWide == 1 && ErrorOverWide <= ToleranceCm,
		FString::Printf(TEXT("the same body moved %.0f cm more, %.0f cm in all: %d resimulations (one expected), %.3f cm from the server's after; tolerance %.1f cm"), StepOverWideCm, ErrorBeforeOverWide + StepOverWideCm, NumResimsOverWide, ErrorOverWide, ToleranceCm));

	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
}

FNetPhysFlowResimMoreSpec::FDivergenceResult FNetPhysFlowResimMoreSpec::RunOneDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CVarName, const TCHAR* CVarValue)
{
	using namespace UE::NetPhysics::Tests;

	FDivergenceResult Result;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ CVarName, CVarValue });
	if (!SetUpWithFloor(Options))
	{
		return Result;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return Result;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** The body is pushed along the floor on every world, so the frames a resimulation replays are frames it moves on. */
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 20;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Body.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 90;
	Recorder.AddScriptedForce(Push);
	Fixture.TickPhysicsFrames(40);

	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, DisplacementCm, 0.0));
	Fixture.TickPhysicsFrames(90);

	Result.NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	if (Result.NumResims >= 1)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
		Result.StartAfterDisplace = Resim.StartServerFrame - DisplaceFrame;
		Result.HeadAfterDisplace = Resim.StartServerFrame + Resim.NumSteps - DisplaceFrame;
	}
	Result.ErrorAfterCm = MeasureErrorNow(Body, OwnerWorld);
	FNetPhysStateRow ProbeRow;
	Result.bRan = Recorder.FindState(OwnerWorld, Body.Index, DisplaceFrame + 60, ENetPhysPass::Last, ProbeRow);
	Result.ProbePosition = ProbeRow.Position;
	LogValue(*FString::Printf(TEXT("Resims.%s.%s"), CVarName, CVarValue), Result.NumResims);
	LogValue(*FString::Printf(TEXT("ErrorAfterCm.%s.%s"), CVarName, CVarValue), Result.ErrorAfterCm);
	LogValue(*FString::Printf(TEXT("StartAfterDisplace.%s.%s"), CVarName, CVarValue), Result.StartAfterDisplace);
	Check(TEXT("Setup.Probe"), Result.bRan, FString::Printf(TEXT("the owner has a row of the body 60 frames after the displaced frame %d"), DisplaceFrame));
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	return Result;
}

void FNetPhysFlowResimMoreSpec::RunStepGate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 Gate, int32 ExpectedStepIndex)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.ResimulateOnSpecifiedStep"), FString::FromInt(Gate) });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const UWorld* OwnerWorldObject = Fixture.GetClientWorld(OwnerClient);

	/** The owner renders at half the physics rate: every other engine frame it ticks once and runs two steps. */
	Fixture.SetFrameSeconds(OwnerWorld, 2.0f * Fixture.GetStepSeconds());
	Fixture.SetTickCadence(OwnerWorld, 1, 2);
	Fixture.TickPhysicsFrames(90);

	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	int32 NumStepsInDispatch = 0;
	int32 StepIndex = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 120 && StepIndex == INDEX_NONE; ++FrameIndex)
	{
		const int32 FirstStepOfDispatch = FNetPhysFixture::GetSolverFrame(OwnerWorldObject);
		Fixture.TickFrames(1);
		if (Recorder.NumResims(OwnerWorld) > NumResimsBefore)
		{
			NumStepsInDispatch = FNetPhysFixture::GetSolverFrame(OwnerWorldObject) - FirstStepOfDispatch;
			StepIndex = Recorder.GetResim(OwnerWorld, NumResimsBefore).HeadLocalFrame - FirstStepOfDispatch;
		}
	}
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
	LogValue(*FString::Printf(TEXT("StepIndex.Gate%d"), Gate), StepIndex);
	LogValue(*FString::Printf(TEXT("StepsInDispatch.Gate%d"), Gate), NumStepsInDispatch);
	LogValue(*FString::Printf(TEXT("Resims.Gate%d"), Gate), NumResims);
	LogValue(*FString::Printf(TEXT("ErrorCm.Gate%d"), Gate), ErrorCm);

	const bool bOnExpectedStep = ExpectedStepIndex == INDEX_NONE ? (StepIndex == 0 || StepIndex == 1) : StepIndex == ExpectedStepIndex;
	Check(*FString::Printf(TEXT("RSM-08b.1.Gate%d"), Gate), NumStepsInDispatch == 2 && bOnExpectedStep,
		FString::Printf(TEXT("with p.Resim.ResimulateOnSpecifiedStep %d the owner resimulated before step %d of a frame of %d steps (two steps expected, and step %d; -1 here means either)"), Gate, StepIndex, NumStepsInDispatch, ExpectedStepIndex));
	Check(*FString::Printf(TEXT("RSM-08b.2.Gate%d"), Gate), NumResims == 1 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("with p.Resim.ResimulateOnSpecifiedStep %d the displacement was corrected by %d resimulations (one expected) to %.3f cm from the server; tolerance %.1f cm"), Gate, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowResimMoreSpec::RunIslandNeighbour(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 ValidationSet)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.ResimFrameValidation"), FString::FromInt(ValidationSet) });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	/** The neighbour rests on the body and never gets a server state: its movement is not replicated. */
	FNetPhysBodyParams NeighbourParams = MakeRestingBodyParams(0.0, 0.0);
	NeighbourParams.Location.Z += 2.0 * Host.GetBodyHalfHeight() + 0.5;
	const FNetPhysBodyId Neighbour = Host.SpawnBody(NeighbourParams);
	Host.SetBodyReplicatesMovement(Neighbour, false);
	if (!TickUntilReady(90))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const double SettledErrorCm = FMath::Max(MeasureErrorNow(Body, OwnerWorld), MeasureErrorNow(Neighbour, OwnerWorld));
	LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
	Check(TEXT("RSM-09.Settled"), SettledErrorCm <= ToleranceCm, FString::Printf(TEXT("before the correction the owner's body and neighbour are at most %.3f cm from the server's; tolerance %.1f cm"), SettledErrorCm, ToleranceCm));

	/** Moved out from under it on the owner, the body leaves the neighbour to fall there until the correction. */
	const double SupportDisplacementCm = 120.0;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(SupportDisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("Resims"), NumResims);
	if (!Check(TEXT("RSM-09.1"), NumResims >= 1, FString::Printf(TEXT("the owner resimulated %d times after the body was moved %.0f cm (at least once expected)"), NumResims, SupportDisplacementCm)))
	{
		return;
	}
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	int32 NumFramesCompared = 0;
	const double MispredictedCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Neighbour.Index, DisplaceFrame, Resim.StartServerFrame + Resim.NumSteps - 1, ENetPhysPass::First, NumFramesCompared);
	LogValue(TEXT("NeighbourMispredictedCm"), MispredictedCm);
	Check(TEXT("RSM-09.2"), NumFramesCompared > 0 && MispredictedCm >= 5.0, FString::Printf(TEXT("before the correction the owner's first belief of the neighbour was up to %.3f cm from the server's over %d frames (at least 5 cm expected: it fell)"), MispredictedCm, NumFramesCompared));

	const double BodyErrorCm = MeasureErrorNow(Body, OwnerWorld);
	const double NeighbourErrorCm = MeasureErrorNow(Neighbour, OwnerWorld);
	LogValue(TEXT("BodyErrorCm"), BodyErrorCm);
	LogValue(TEXT("NeighbourErrorCm"), NeighbourErrorCm);
	Check(TEXT("RSM-09.3"), BodyErrorCm <= ToleranceCm && NeighbourErrorCm <= ToleranceCm,
		FString::Printf(TEXT("afterwards the body is %.3f cm and the neighbour, which no server state corrects, %.3f cm from the server's (tolerance %.1f cm): the neighbour was rewound and replayed with the corrected body"), BodyErrorCm, NeighbourErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowResimMoreSpec::RunRuntimeCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bEnabled)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.RuntimeCorrectionEnabled"), bEnabled ? TEXT("1") : TEXT("0") });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsBefore = CountOwnerResims();

	/** Under the position threshold, so no resimulation is asked for. */
	const double SmallDisplacementCm = 8.0;
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(SmallDisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = CountOwnerResims() - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ErrorCm"), ErrorCm);
	Check(TEXT("RSM-14.1"), NumResims == 0, FString::Printf(TEXT("a %.0f cm displacement on the owner, under the position threshold, caused %d resimulations (none expected)"), SmallDisplacementCm, NumResims));
	Check(TEXT("RSM-14.2"), ErrorCm <= 1.0, FString::Printf(TEXT("90 frames later the owner's body is %.3f cm from the server's (at most 1 cm expected with runtime correction on)"), ErrorCm));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowResimMoreSpec::RunForcedResimsOnBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForceResims, const TCHAR* IdSuffix)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	constexpr int32 NumBodies = 4;
	const TCHAR* BodyNames[NumBodies] = { TEXT("Pushed"), TEXT("StackBottom"), TEXT("StackMiddle"), TEXT("StackTop") };
	FNetPhysBodyId Bodies[NumBodies];
	Bodies[0] = Host.SpawnBody(MakeRestingBodyParams(0.0, -1000.0));
	for (int32 BoxIndex = 0; BoxIndex < 3; ++BoxIndex)
	{
		FNetPhysBodyParams BoxParams = MakeRestingBodyParams(0.0, 1000.0);
		BoxParams.Location.Z += BoxIndex * (2.0 * Host.GetBodyHalfHeight() + 0.5);
		Bodies[1 + BoxIndex] = Host.SpawnBody(BoxParams);
	}
	if (!TickUntilReady(90))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** The first body is pushed one way for a second and the other way for the next, on every world, for the 10 s of the case. */
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 20;
	for (int32 CycleIndex = 0; CycleIndex < 6; ++CycleIndex)
	{
		FNetPhysScriptedForce Push;
		Push.BodyIndex = Bodies[0].Index;
		Push.Acceleration = FVector(1000.0, 0.0, 0.0);
		Push.StartServerFrame = ScriptStartFrame + 60 * CycleIndex;
		Push.EndServerFrame = Push.StartServerFrame + 30;
		Recorder.AddScriptedForce(Push);
		Push.Acceleration = FVector(-1000.0, 0.0, 0.0);
		Push.StartServerFrame += 30;
		Push.EndServerFrame += 30;
		Recorder.AddScriptedForce(Push);
	}

	constexpr int32 NumRequests = 150;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		if (bForceResims)
		{
			Fixture.RequestResim(Bodies[RequestIndex % NumBodies], OwnerClient, DepthWithTargets);
		}
		Fixture.TickFrames(2);
	}
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(*FString::Printf(TEXT("Resims.%s"), IdSuffix), NumResims);
	if (bForceResims)
	{
		Check(TEXT("RSM-12a.Resims"), NumResims >= NumRequests - 5, FString::Printf(TEXT("%d requests two frames apart gave %d resimulations on the owner (at least %d expected)"), NumRequests, NumResims, NumRequests - 5));
	}

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bodies[0].Index);
	for (int32 BodyIndex = 0; BodyIndex < NumBodies; ++BodyIndex)
	{
		int32 NumFramesCompared = 0;
		const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Bodies[BodyIndex].Index, ScriptStartFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
		LogValue(*FString::Printf(TEXT("MaxErrorCm.%s.%s"), BodyNames[BodyIndex], IdSuffix), ErrorCm);
		Check(*FString::Printf(TEXT("RSM-12a.%s.%s"), IdSuffix, BodyNames[BodyIndex]), NumFramesCompared > 300 && ErrorCm <= ToleranceCm,
			FString::Printf(TEXT("%s: over %d server frames the owner's last belief of the %s body is at most %.3f cm from the server's at the same server frame; tolerance %.1f cm"), IdSuffix, NumFramesCompared, BodyNames[BodyIndex], ErrorCm, ToleranceCm));
	}
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

void FNetPhysFlowResimMoreSpec::RunForcedResimsOnPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bForceResims, const TCHAR* IdSuffix)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!TickUntilReady(30))
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** The move input is held one way for a second and the other way for the next, so the pawn stays on the floor for the 10 s of the case. */
	constexpr int32 NumRequests = 150;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (int32 RequestIndex = 0; RequestIndex < NumRequests; ++RequestIndex)
	{
		Host.SetPawnMoveInput(Pawn, FVector2D(((RequestIndex / 15) % 2) == 0 ? 1.0 : -1.0, 0.0));
		if (bForceResims)
		{
			Fixture.RequestResim(Pawn, OwnerClient, DepthWithTargets);
		}
		Fixture.TickFrames(2);
	}
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(*FString::Printf(TEXT("Resims.%s"), IdSuffix), NumResims);
	if (bForceResims)
	{
		Check(TEXT("RSM-12b.Resims"), NumResims >= NumRequests - 5, FString::Printf(TEXT("%d requests two frames apart gave %d resimulations on the owner (at least %d expected)"), NumRequests, NumResims, NumRequests - 5));
	}

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, BaseServerFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	FNetPhysStateRow FirstRow;
	FNetPhysStateRow FarRow;
	double TravelCm = 0.0;
	if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, BaseServerFrame, ENetPhysPass::Last, FirstRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, BaseServerFrame + 30, ENetPhysPass::Last, FarRow))
	{
		TravelCm = FVector::Dist(FirstRow.Position, FarRow.Position);
	}
	LogValue(*FString::Printf(TEXT("MaxErrorCm.%s"), IdSuffix), ErrorCm);
	LogValue(*FString::Printf(TEXT("TravelCm.%s"), IdSuffix), TravelCm);
	Check(*FString::Printf(TEXT("RSM-12b.%s"), IdSuffix), NumFramesCompared > 300 && TravelCm > 50.0 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("%s: over %d server frames the owner's last belief of the pawn, which travelled %.1f cm in its first second, is at most %.3f cm from the server's at the same server frame; tolerance %.1f cm"), IdSuffix, NumFramesCompared, TravelCm, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

FNetPhysFlowResimMoreSpec::FResimSpacing FNetPhysFlowResimMoreSpec::RunCooldown(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 CooldownFrames, float DepthScale)
{
	using namespace UE::NetPhysics::Tests;

	FResimSpacing Spacing;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.CooldownFrames"), FString::FromInt(CooldownFrames) });
	Options.CVars.Add({ TEXT("p.Resim.CooldownDepthScale"), FString::SanitizeFloat(DepthScale) });
	if (!SetUpWithFloor(Options))
	{
		return Spacing;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return Spacing;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** Pushed on the server alone, the body is somewhere else on every state the owner receives for three seconds. */
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 10;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Body.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 90;
	Push.OnlyWorldIndex = FNetPhysFixture::ServerWorldIndex;
	Recorder.AddScriptedForce(Push);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(270);

	Spacing.NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	for (int32 ResimIndex = NumResimsBefore + 1; ResimIndex < NumResimsBefore + Spacing.NumResims; ++ResimIndex)
	{
		const FNetPhysResimRow Previous = Recorder.GetResim(OwnerWorld, ResimIndex - 1);
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		const int32 GapFrames = Resim.HeadLocalFrame - Previous.HeadLocalFrame;
		/** The depth-scaled part is capped so a request as deep as the resimulation is still in the history when the cooldown ends; the history holds at least 30 frames here. */
		const int32 ScaledCooldown = DepthScale > 0.0f ? FMath::Min(FMath::CeilToInt32(static_cast<float>(Previous.NumSteps) * DepthScale), 29 - Previous.NumSteps) : 0;
		Spacing.MinGapFrames = FMath::Min(Spacing.MinGapFrames, GapFrames);
		Spacing.MinGapOverCooldown = FMath::Min(Spacing.MinGapOverCooldown, GapFrames - FMath::Max(CooldownFrames, ScaledCooldown));
	}
	Spacing.ErrorAfterCm = MeasureErrorNow(Body, OwnerWorld);
	Spacing.bRan = true;
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
	return Spacing;
}

void FNetPhysFlowResimMoreSpec::RunPerformanceGuard(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bGuard)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.GuardFromPerformanceCollapse"), bGuard ? TEXT("1") : TEXT("0") });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);

	/** The first correction is made slow in a controlled way: one of its resimulated steps sleeps for two seconds, far longer than the frames that follow take. */
	const float SlowStepSeconds = 2.0f;
	FNetPhysScriptedAction SlowStep;
	SlowStep.WorldIndex = OwnerWorld;
	SlowStep.BodyIndex = Body.Index;
	SlowStep.ServerFrame = DisplaceFrame + 4;
	SlowStep.bDuringResim = true;
	SlowStep.SleepSeconds = SlowStepSeconds;
	Recorder.AddScriptedAction(SlowStep);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(14);
	const int32 NumSlowResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow SlowResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const bool bSlept = SlowResim.StartServerFrame <= SlowStep.ServerFrame && SlowResim.StartServerFrame + SlowResim.NumSteps > SlowStep.ServerFrame;
	if (!Check(TEXT("RSM-07c.Slow"), NumSlowResims == 1 && bSlept, FString::Printf(TEXT("the first displacement was corrected by %d resimulations (one expected) over server frames %d to %d, which hold the slow step of frame %d: %d"), NumSlowResims, SlowResim.StartServerFrame, SlowResim.StartServerFrame + SlowResim.NumSteps - 1, SlowStep.ServerFrame, bSlept ? 1 : 0)))
	{
		return;
	}

	/** A second divergence right after: its request comes while the guard still holds, 25 fast frames later it is still not served. */
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(25);
	const int32 NumResimsWhileGuarded = Recorder.NumResims(OwnerWorld) - NumResimsBefore - NumSlowResims;
	LogValue(TEXT("ResimsWhileGuarded"), NumResimsWhileGuarded);
	Check(TEXT("RSM-07c.1"), NumResimsWhileGuarded == 0, FString::Printf(TEXT("in the 25 frames after a second displacement, right after a resimulation that took %.0f s, the owner resimulated %d times (none expected while the guard holds)"), SlowStepSeconds, NumResimsWhileGuarded));

	/** Once as much real time has passed as the slow resimulation took, the request is served. */
	FPlatformProcess::Sleep(SlowStepSeconds + 0.5f);
	Fixture.TickPhysicsFrames(40);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ErrorCm"), ErrorCm);
	Check(TEXT("RSM-07c.2"), NumResims == 2 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("after waiting the owner has resimulated %d times in all (two expected: the refused request is served, not lost) and is %.3f cm from the server; tolerance %.1f cm"), NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowResimMoreSpec::RunIncompleteHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bIncompleteHistory)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.IncompleteHistory"), bIncompleteHistory ? TEXT("1") : TEXT("0") });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(0.0, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

	/** Five frames back the owner has no server state of the body yet: its lead and the lag are ten frames. */
	const int32 ShallowDepth = 5;
	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.RequestResim(Body, OwnerClient, ShallowDepth);
	Fixture.TickPhysicsFrames(20);
	const int32 NumShallowResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow ShallowResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	if (bIncompleteHistory)
	{
		Check(TEXT("RSM-06.1"), NumShallowResims == 1 && ShallowResim.StartServerFrame == RequestFrame - ShallowDepth,
			FString::Printf(TEXT("with p.Resim.IncompleteHistory 1 a request for a frame %d back, which has no server state, gave %d resimulations (one expected) from %d frames back (the requested frame expected)"), ShallowDepth, NumShallowResims, RequestFrame - ShallowResim.StartServerFrame));
	}
	else
	{
		Check(TEXT("RSM-06.2"), NumShallowResims == 0, FString::Printf(TEXT("with p.Resim.IncompleteHistory 0 a request for a frame %d back, which has no server state, gave %d resimulations (none expected)"), ShallowDepth, NumShallowResims));
	}

	/** A frame the owner has a server state for is valid either way. */
	Fixture.RequestResim(Body, OwnerClient, DepthWithTargets);
	Fixture.TickPhysicsFrames(20);
	const int32 NumDeepResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore - NumShallowResims;
	Check(bIncompleteHistory ? TEXT("RSM-06.3") : TEXT("RSM-06.4"), NumDeepResims == 1, FString::Printf(TEXT("with p.Resim.IncompleteHistory %d a request for a frame %d back, which has a server state, gave %d resimulations (one expected)"), bIncompleteHistory ? 1 : 0, DepthWithTargets, NumDeepResims));
	Recorder.AddRowsToHash(RecorderHash, RequestFrame);
}

int32 FNetPhysFlowResimMoreSpec::ApplyOnSameServerFrame(TFunctionRef<void(int32)> Operation)
{
	using namespace UE::NetPhysics::Tests;

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	if (!Check(TEXT("Setup.SameLead"), Fixture.GetUpcomingServerFrame(ObserverWorld) == Frame, FString::Printf(TEXT("the owner is about to simulate server frame %d and the observer %d (the same frame expected)"), Frame, Fixture.GetUpcomingServerFrame(ObserverWorld))))
	{
		return INDEX_NONE;
	}
	Operation(OwnerWorld);
	Operation(ObserverWorld);
	for (int32 FrameIndex = 0; FrameIndex < 60 && Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) < Frame; ++FrameIndex)
	{
		Fixture.TickFrames(1);
	}
	if (!Check(TEXT("Setup.ServerFrame"), Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) == Frame, FString::Printf(TEXT("the server is about to simulate frame %d, expected %d"), Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), Frame)))
	{
		return INDEX_NONE;
	}
	Operation(FNetPhysFixture::ServerWorldIndex);
	return Frame;
}

void FNetPhysFlowResimMoreSpec::RunToggleInsideWindow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCollision, const TCHAR* IdPrefix)
{
	using namespace UE::NetPhysics::Tests;

	if (bCollision)
	{
		/** The engine warns that a simulated body needs collision, twice on each of the three machines when the collision goes off. */
		AddExpectedMessagePlain(TEXT("is set to simulate physics but Collision Enabled is incompatible"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);
	}
	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Anchor = Host.SpawnBody(MakeRestingBodyParams(0.0, -1000.0));
	const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(0.0, 1000.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 10;
	if (!bCollision)
	{
		/** The body slides while its simulation is turned off, so the frame it stops on shows in where it stops. */
		FNetPhysScriptedForce Push;
		Push.BodyIndex = Body.Index;
		Push.Acceleration = FVector(1000.0, 0.0, 0.0);
		Push.StartServerFrame = ScriptStartFrame;
		Push.EndServerFrame = ScriptStartFrame + 150;
		Recorder.AddScriptedForce(Push);
	}
	Fixture.TickPhysicsFrames(40);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

	auto SetState = [this, Body, bCollision](int32 WorldIndex, bool bOn)
	{
		if (bCollision)
		{
			Fixture.GetHost().SetBodyCollisionEnabled(Body, WorldIndex, bOn);
		}
		else
		{
			Fixture.GetHost().SetBodySimulatePhysics(Body, WorldIndex, bOn);
		}
	};

	/** Off on every machine on one server frame, then a resimulation on the owner that starts before that frame. */
	const int32 OffFrame = ApplyOnSameServerFrame([&SetState](int32 WorldIndex) { SetState(WorldIndex, false); });
	Fixture.TickPhysicsFrames(3);
	Fixture.RequestResim(Anchor, OwnerClient, 16);
	Fixture.TickPhysicsFrames(20);
	const int32 OnFrame = ApplyOnSameServerFrame([&SetState](int32 WorldIndex) { SetState(WorldIndex, true); });
	Fixture.TickPhysicsFrames(3);
	Fixture.RequestResim(Anchor, OwnerClient, 16);
	Fixture.TickPhysicsFrames(40);
	if (OffFrame == INDEX_NONE || OnFrame == INDEX_NONE)
	{
		return;
	}

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow OffResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const FNetPhysResimRow OnResim = Recorder.GetResim(OwnerWorld, NumResimsBefore + 1);
	const bool bOffInWindow = OffResim.StartServerFrame < OffFrame && OffResim.StartServerFrame + OffResim.NumSteps > OffFrame;
	const bool bOnInWindow = OnResim.StartServerFrame < OnFrame && OnResim.StartServerFrame + OnResim.NumSteps > OnFrame;
	LogValue(TEXT("Resims"), NumResims);
	Check(*FString::Printf(TEXT("%s.Scenario"), IdPrefix), NumResims >= 2 && bOffInWindow && bOnInWindow,
		FString::Printf(TEXT("the owner resimulated %d times (at least the two asked for expected); the first covered server frames %d to %d with the change to off on frame %d inside: %d, the second frames %d to %d with the change to on on frame %d inside: %d"),
			NumResims, OffResim.StartServerFrame, OffResim.StartServerFrame + OffResim.NumSteps - 1, OffFrame, bOffInWindow ? 1 : 0, OnResim.StartServerFrame, OnResim.StartServerFrame + OnResim.NumSteps - 1, OnFrame, bOnInWindow ? 1 : 0));

	/** Every machine made the same change on the same frame, so the owner's last belief of every frame is the server's: a replay that lost or moved the change would differ. */
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	int32 NumKinematicMismatches = 0;
	int32 NumKinematicFrames = 0;
	double MaxErrorCm = 0.0;
	for (int32 ServerFrame = OffFrame - 5; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(OwnerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, OwnerRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
		{
			++NumFramesCompared;
			NumKinematicMismatches += OwnerRow.bKinematic != ServerRow.bKinematic ? 1 : 0;
			NumKinematicFrames += ServerRow.bKinematic ? 1 : 0;
			MaxErrorCm = FMath::Max(MaxErrorCm, FVector::Dist(OwnerRow.Position, ServerRow.Position));
		}
	}
	FNetPhysStateRow BeforeRow;
	FNetPhysStateRow AfterRow;
	const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, OffFrame, ENetPhysPass::Last, BeforeRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, AfterRow);
	const double MovedCm = bHasRows ? FVector::Dist(BeforeRow.Position, AfterRow.Position) : 0.0;
	LogValue(TEXT("MaxErrorCm"), MaxErrorCm);
	LogValue(TEXT("KinematicFrames"), NumKinematicFrames);
	LogValue(TEXT("KinematicMismatches"), NumKinematicMismatches);
	LogValue(TEXT("MovedCm"), MovedCm);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), NumFramesCompared > 40 && NumKinematicMismatches == 0 && (bCollision || NumKinematicFrames >= 20),
		FString::Printf(TEXT("over %d server frames from before the change the owner's last belief has the body kinematic on the same frames as the server but for %d frames (none expected); the server has it kinematic on %d frames"), NumFramesCompared, NumKinematicMismatches, NumKinematicFrames));
	if (bCollision)
	{
		/** Characterization: a simulated body whose collision is turned off is not simulated at all; it stays where it is instead of falling through the floor. */
		Check(*FString::Printf(TEXT("%s.2"), IdPrefix), MaxErrorCm <= ToleranceCm && MovedCm <= 0.1,
			FString::Printf(TEXT("over those frames the owner's last belief of the body is at most %.3f cm from the server's (tolerance %.1f cm); with its collision off the body moved %.3f cm on the server (pinned: it stays in place)"), MaxErrorCm, ToleranceCm, MovedCm));
	}
	else
	{
		Check(*FString::Printf(TEXT("%s.2"), IdPrefix), MaxErrorCm <= ToleranceCm && MovedCm >= 10.0,
			FString::Printf(TEXT("over those frames the owner's last belief of the body is at most %.3f cm from the server's (tolerance %.1f cm), while the body moved %.1f cm on the server from the change to off to the end (at least 10 cm expected)"), MaxErrorCm, ToleranceCm, MovedCm));
	}
	/** A body that was not simulated for over a second gets its first server state without a frame and is interpolated onto it by the measured ping, so its client rows differ between runs. */
	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame, MakeArrayView(&Body.Index, 1));
	RecorderHash.Add(NumKinematicFrames);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
