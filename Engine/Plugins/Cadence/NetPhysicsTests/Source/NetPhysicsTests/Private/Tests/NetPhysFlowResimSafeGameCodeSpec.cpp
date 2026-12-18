// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.ResimSafe, the rows about game code beside the physics: solver commands sent by the server, game thread writes and the fixed physics tick, across a resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeGameCodeSpec, "Flow.ResimSafe", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	enum class EGameThreadWrite : uint8
	{
		Impulse,
		Velocity,
		Force,
		ForceAndImpulse,
	};

	/** The runs of one command in one world. */
	struct FRunSummary
	{
		int32 NumForward = 0;
		int32 NumResim = 0;
		/** Runs on another server frame than the one the command names. */
		int32 NumOffFrame = 0;
		int32 FirstForwardServerFrame = INDEX_NONE;
		int32 FirstResimServerFrame = INDEX_NONE;
	};

	FRunSummary SummarizeRuns(int32 WorldIndex, int32 CommandIndex, int32 CommandServerFrame);
	/** SAF-05 and SAF-16: one write, or two, on every machine on the tick of one server frame, then a resimulation across it on the owner; the control runs with p.Resim.CachePushDataDirtyProxies 0. */
	void RunGameThreadWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EGameThreadWrite Write, bool bDirtyProxiesRecorded);
	/** SAF-04 and SAF-04b up to the point where every machine has run a command the clients got after its frame; false when the fixture could not run the case. */
	bool RunLateCommand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysSafeScene& Scene, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId& OutBody, int32& OutCommandIndex, int32& OutCommandFrame);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr double SameStateCm = 0.01;
	static constexpr double SameStateCmPerSecond = 0.01;
	static constexpr int32 RequestedDepth = 6;
	/** Characterization of SAF-06, from the first clean run: owner resimulations in the 60 frames after the requested one, and the owner's error after it. */
	static constexpr int32 PinnedAsyncTickResims = 8;
	static constexpr double PinnedAsyncTickErrorCm = 23.33;
	/** Characterization of SAF-15, from the first clean run: the share of a field's effect a resimulation across its frame has, and the owner's resimulations in the case. */
	static constexpr double PinnedFieldReplayedShare = 0.0;
	static constexpr int32 PinnedFieldResims = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeGameCodeSpec)

void FNetPhysFlowResimSafeGameCodeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SAF-03 Scheduled solver command by server frame from an RPC"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost& Host) { Host.PrepareBodyCommands(); }))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);

			/** Far enough ahead that the call reaches both clients before they simulate the frame. */
			const int32 CommandFrame = Scene.PickFutureServerFrame(12);
			FNetPhysBodyCommand Scheduled;
			Scheduled.ServerFrame = CommandFrame;
			Scheduled.VelocityChange = FVector(100.0, 0.0, 0.0);
			const int32 ScheduledIndex = Host.SendBodyCommand(Body, Scheduled);

			/** The owner replays the frame of the command four frames after it ran it. */
			const bool bReached = ScheduledIndex != INDEX_NONE && Scene.TickUntilUpcoming(OwnerWorld, CommandFrame + 4);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-03.Resim"), bResimRan && Resim.StartServerFrame <= CommandFrame && Resim.StartServerFrame + Resim.NumSteps > CommandFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the command's frame %d"), Resim.NumSteps, Resim.StartServerFrame, CommandFrame)))
			{
				return;
			}
			const FRunSummary OwnerAfterResim = SummarizeRuns(OwnerWorld, ScheduledIndex, CommandFrame);
			const FNetPhysPassDifference PassDifference = Scene.MeasurePassDifference(OwnerWorld, Body, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
			Scene.TickServerSteps(30);

			const FRunSummary ServerRuns = SummarizeRuns(FNetPhysFixture::ServerWorldIndex, ScheduledIndex, CommandFrame);
			const FRunSummary OwnerRuns = SummarizeRuns(OwnerWorld, ScheduledIndex, CommandFrame);
			const FRunSummary ObserverRuns = SummarizeRuns(ObserverWorld, ScheduledIndex, CommandFrame);
			Check(TEXT("SAF-03.1"), ServerRuns.NumForward == 1 && OwnerRuns.NumForward == 1 && ObserverRuns.NumForward == 1 && ServerRuns.NumOffFrame + OwnerRuns.NumOffFrame + ObserverRuns.NumOffFrame == 0,
				FString::Printf(TEXT("forward, the command for server frame %d ran %d times on the server (frame %d), %d on the owner (frame %d) and %d on the observer (frame %d): once each on that frame expected"),
					CommandFrame, ServerRuns.NumForward, ServerRuns.FirstForwardServerFrame, OwnerRuns.NumForward, OwnerRuns.FirstForwardServerFrame, ObserverRuns.NumForward, ObserverRuns.FirstForwardServerFrame));
			Check(TEXT("SAF-03.2"), OwnerAfterResim.NumResim == 1 && OwnerAfterResim.FirstResimServerFrame == CommandFrame && OwnerRuns.NumResim == 1,
				FString::Printf(TEXT("the resimulation across frame %d ran the command %d times, on frame %d (once on that frame expected); %d resimulated runs by the end"), CommandFrame, OwnerAfterResim.NumResim, OwnerAfterResim.FirstResimServerFrame, OwnerRuns.NumResim));
			LogValue(TEXT("PassDifferenceCm"), PassDifference.PositionCm);
			LogValue(TEXT("PassDifferenceCmPerSecond"), PassDifference.VelocityCmPerSecond);
			Check(TEXT("SAF-03.3"), PassDifference.NumResimulatedFrames == Resim.NumSteps && PassDifference.PositionCm <= SameStateCm && PassDifference.VelocityCmPerSecond <= SameStateCmPerSecond,
				FString::Printf(TEXT("the body is on every replayed step where it was the first time: %d of %d frames replayed, largest difference %.4f cm and %.4f cm/s"), PassDifference.NumResimulatedFrames, Resim.NumSteps, PassDifference.PositionCm, PassDifference.VelocityCmPerSecond));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, CommandFrame, LatestServerFrame, NumOwnerFrames);
			const double ObserverErrorCm = Scene.MeasureErrorCm(ObserverClient, Body, CommandFrame, LatestServerFrame, NumObserverFrames);
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			Check(TEXT("SAF-03.4"), NumOwnerFrames > 20 && NumObserverFrames > 20 && OwnerErrorCm <= SameStateCm && ObserverErrorCm <= SameStateCm && NumOwnerResims == 1 && NumObserverResims == 0,
				FString::Printf(TEXT("from the command's frame on the owner is at most %.4f cm and the observer %.4f cm from the server at the same frames (the same state expected); the owner resimulated %d times (the requested one) and the observer %d times"),
					OwnerErrorCm, ObserverErrorCm, NumOwnerResims, NumObserverResims));

			/** An immediate command: every machine runs it when it gets it; the owner then replays the frame it ran it on. */
			FNetPhysBodyCommand Immediate;
			Immediate.VelocityChange = FVector(0.0, 60.0, 0.0);
			const int32 ImmediateIndex = Host.SendBodyCommand(Body, Immediate);
			FRunSummary OwnerImmediateRuns;
			for (int32 FrameIndex = 0; FrameIndex < 20 && OwnerImmediateRuns.NumForward == 0; ++FrameIndex)
			{
				Scene.Tick(1);
				OwnerImmediateRuns = SummarizeRuns(OwnerWorld, ImmediateIndex, INDEX_NONE);
			}
			FNetPhysResimRow ImmediateResim;
			const bool bImmediateResimRan = OwnerImmediateRuns.NumForward == 1 && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, ImmediateResim);
			const bool bCoversImmediate = bImmediateResimRan && ImmediateResim.StartServerFrame <= OwnerImmediateRuns.FirstForwardServerFrame && ImmediateResim.StartServerFrame + ImmediateResim.NumSteps > OwnerImmediateRuns.FirstForwardServerFrame;
			OwnerImmediateRuns = SummarizeRuns(OwnerWorld, ImmediateIndex, INDEX_NONE);
			const FNetPhysPassDifference ImmediateDifference = Scene.MeasurePassDifference(OwnerWorld, Body, ImmediateResim.StartServerFrame, ImmediateResim.StartServerFrame + ImmediateResim.NumSteps - 1);
			LogValue(TEXT("ImmediatePassDifferenceCmPerSecond"), ImmediateDifference.VelocityCmPerSecond);
			Check(TEXT("SAF-03.5"), bCoversImmediate && OwnerImmediateRuns.NumForward == 1 && OwnerImmediateRuns.NumResim == 0,
				FString::Printf(TEXT("the owner ran the immediate command %d times forward (on frame %d) and %d times in the resimulation of frames %d to %d across it (once forward, never replayed expected); the replayed steps differ by up to %.2f cm/s from the first time"),
					OwnerImmediateRuns.NumForward, OwnerImmediateRuns.FirstForwardServerFrame, OwnerImmediateRuns.NumResim, ImmediateResim.StartServerFrame, ImmediateResim.StartServerFrame + ImmediateResim.NumSteps - 1, ImmediateDifference.VelocityCmPerSecond));

			RecorderHash.Add(OwnerRuns.NumForward + 10 * OwnerRuns.NumResim + 100 * OwnerImmediateRuns.NumForward + 1000 * OwnerImmediateRuns.NumResim);
			Recorder.AddRowsToHash(RecorderHash, CommandFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-04 The same command arriving after its frame"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			FNetPhysBodyId Body;
			int32 CommandIndex = INDEX_NONE;
			int32 CommandFrame = INDEX_NONE;
			if (!RunLateCommand(Context, Scene, TEXT("SAF-04"), Body, CommandIndex, CommandFrame))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

			const FRunSummary OwnerRuns = SummarizeRuns(OwnerWorld, CommandIndex, CommandFrame);
			const FRunSummary ObserverRuns = SummarizeRuns(ObserverWorld, CommandIndex, CommandFrame);
			LogValue(TEXT("OwnerRunFramesLate"), OwnerRuns.FirstForwardServerFrame - CommandFrame);
			Check(TEXT("SAF-04.1"), OwnerRuns.NumOffFrame == 0 && ObserverRuns.NumOffFrame == 0,
				FString::Printf(TEXT("a client that gets the command after frame %d applies it on that frame through a resimulation, or refuses it; the owner ran it forward on frame %d and the observer on frame %d (%d and %d runs off the frame)"),
					CommandFrame, OwnerRuns.FirstForwardServerFrame, ObserverRuns.FirstForwardServerFrame, OwnerRuns.NumOffFrame, ObserverRuns.NumOffFrame));

			/** A later resimulation from before the command's frame. */
			const int32 Depth = Fixture.GetUpcomingServerFrame(OwnerWorld) - CommandFrame + 1;
			FNetPhysResimRow Resim;
			const bool bResimRan = Scene.RunRequestedResim(Body, OwnerClient, Depth, Resim);
			if (!Check(TEXT("SAF-04.Resim"), bResimRan && Resim.StartServerFrame <= CommandFrame && Resim.StartServerFrame + Resim.NumSteps > CommandFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the command's frame %d (asked for a depth of %d)"), Resim.NumSteps, Resim.StartServerFrame, CommandFrame, Depth)))
			{
				return;
			}
			const FRunSummary OwnerRunsAfterResim = SummarizeRuns(OwnerWorld, CommandIndex, CommandFrame);
			const bool bRefused = OwnerRunsAfterResim.NumForward + OwnerRunsAfterResim.NumResim == 0;
			Check(TEXT("SAF-04.2"), bRefused || (OwnerRunsAfterResim.NumResim >= 1 && OwnerRunsAfterResim.FirstResimServerFrame == CommandFrame),
				FString::Printf(TEXT("a resimulation across frame %d replays the command on that frame; it ran %d times in resimulations (first on frame %d) after %d forward runs"),
					CommandFrame, OwnerRunsAfterResim.NumResim, OwnerRunsAfterResim.FirstResimServerFrame, OwnerRunsAfterResim.NumForward));

			RecorderHash.Add(OwnerRunsAfterResim.NumForward + 10 * OwnerRunsAfterResim.NumResim);
			Recorder.AddRowsToHash(RecorderHash, CommandFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-04b A command that arrived late is made up for by replication"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			FNetPhysBodyId Body;
			int32 CommandIndex = INDEX_NONE;
			int32 CommandFrame = INDEX_NONE;
			if (!RunLateCommand(Context, Scene, TEXT("SAF-04b"), Body, CommandIndex, CommandFrame))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			Scene.TickServerSteps(60);

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, LatestServerFrame - 20, LatestServerFrame, NumOwnerFrames);
			const double ObserverErrorCm = Scene.MeasureErrorCm(ObserverClient, Body, LatestServerFrame - 20, LatestServerFrame, NumObserverFrames);
			FNetPhysStateRow ServerRow;
			const bool bMoves = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, ServerRow) && FMath::Abs(ServerRow.LinearVelocity.X - 100.0) <= 0.5;
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			Check(TEXT("SAF-04b.1"), bMoves && NumOwnerFrames > 0 && NumObserverFrames > 0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
				FString::Printf(TEXT("two seconds on, the body moves at %.2f cm/s on the server (100 expected) and the owner is at most %.3f cm and the observer %.3f cm from it over the last %d frames; tolerance %.1f cm"),
					ServerRow.LinearVelocity.X, OwnerErrorCm, ObserverErrorCm, NumOwnerFrames, ToleranceCm));

			Recorder.AddRowsToHash(RecorderHash, CommandFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-05a Game-thread impulse on a resimulated body"), [this, Context]()
		{
			RunGameThreadWrite(Context, TEXT("SAF-05a"), EGameThreadWrite::Impulse, /*bDirtyProxiesRecorded*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("SAF-05a"), { TEXT("SAF-05a.2"), TEXT("SAF-05a.3") }, [this, Context]()
		{
			RunGameThreadWrite(Context, TEXT("SAF-05a"), EGameThreadWrite::Impulse, /*bDirtyProxiesRecorded*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-05b Game-thread velocity write on a resimulated body"), [this, Context]()
		{
			RunGameThreadWrite(Context, TEXT("SAF-05b"), EGameThreadWrite::Velocity, /*bDirtyProxiesRecorded*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-05c Game-thread force on a resimulated body"), [this, Context]()
		{
			RunGameThreadWrite(Context, TEXT("SAF-05c"), EGameThreadWrite::Force, /*bDirtyProxiesRecorded*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-16 Two game-thread writes to one body in one frame"), [this, Context]()
		{
			RunGameThreadWrite(Context, TEXT("SAF-16"), EGameThreadWrite::ForceAndImpulse, /*bDirtyProxiesRecorded*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-06 AsyncPhysicsTick actor"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** Game code on every machine pushes the body from the fixed physics tick of its game thread with 300 cm/s^2, which is 10 cm/s per step, from the same server frame on. */
			const int32 StartFrame = Scene.PickFutureServerFrame(8);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Scene.At(WorldIndex, StartFrame, [this, Body, WorldIndex]()
				{
					Fixture.GetHost().StartBodyAsyncTick(Body, WorldIndex, FVector(300.0, 0.0, 0.0));
				});
			}
			const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, StartFrame + 11);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			const int32 NumTicksBeforeResim = Host.GetBodyAsyncTicks(Body, OwnerWorld).Num();
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-06.Resim"), bResimRan && Resim.StartServerFrame > StartFrame && Scene.GetNumActionsRunLate() == 0,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, after the push began on frame %d (%d of the starts ran late)"), Resim.NumSteps, Resim.StartServerFrame, StartFrame, Scene.GetNumActionsRunLate())))
			{
				return;
			}

			/** Characterization: the fixed physics tick of the game thread runs once per forward step and never on a resimulated one. Read before a later correction replays these frames again. */
			const int32 LastResimFrame = Resim.StartServerFrame + Resim.NumSteps - 1;
			const TArray<FNetPhysAsyncTickRow> OwnerTicks = Host.GetBodyAsyncTicks(Body, OwnerWorld);
			int32 NumTicksOnReplayedFrames = 0;
			int32 NumTicksFlaggedResim = 0;
			for (int32 TickIndex = 0; TickIndex < OwnerTicks.Num(); ++TickIndex)
			{
				NumTicksOnReplayedFrames += (OwnerTicks[TickIndex].ServerFrame >= Resim.StartServerFrame && OwnerTicks[TickIndex].ServerFrame <= LastResimFrame) ? 1 : 0;
				NumTicksFlaggedResim += OwnerTicks[TickIndex].bIsResim ? 1 : 0;
			}
			const int32 NumForwardStepsSinceRequest = Fixture.GetUpcomingServerFrame(OwnerWorld) - (StartFrame + 11);
			const int32 NumTicksSinceRequest = OwnerTicks.Num() - NumTicksBeforeResim;
			LogValue(TEXT("TicksOnReplayedFrames"), NumTicksOnReplayedFrames);
			LogValue(TEXT("TicksSinceRequest"), NumTicksSinceRequest);
			Check(TEXT("SAF-06.1"), NumTicksOnReplayedFrames == Resim.NumSteps && NumTicksFlaggedResim == 0 && NumTicksSinceRequest == NumForwardStepsSinceRequest,
				FString::Printf(TEXT("the fixed physics tick ran %d times on the %d replayed frames (once each, the first time), %d times while the solver resimulated (never), and %d times over the %d forward steps since the request"),
					NumTicksOnReplayedFrames, Resim.NumSteps, NumTicksFlaggedResim, NumTicksSinceRequest, NumForwardStepsSinceRequest));

			FVector ForwardGain = FVector::ZeroVector;
			FVector ReplayedGain = FVector::ZeroVector;
			const bool bHasGains = Scene.MeasureVelocityChange(OwnerWorld, Body, Resim.StartServerFrame, LastResimFrame, ENetPhysPass::First, ForwardGain)
				&& Scene.MeasureVelocityChange(OwnerWorld, Body, Resim.StartServerFrame, LastResimFrame, ENetPhysPass::Last, ReplayedGain);
			const double ExpectedForwardGain = 10.0 * (Resim.NumSteps - 1);
			LogValue(TEXT("ForwardGainCmPerSecond"), ForwardGain.X);
			LogValue(TEXT("ReplayedGainCmPerSecond"), ReplayedGain.X);
			Check(TEXT("SAF-06.2"), bHasGains && FMath::Abs(ForwardGain.X - ExpectedForwardGain) <= 0.5 && FMath::Abs(ReplayedGain.X) <= SameStateCmPerSecond,
				FString::Printf(TEXT("over the replayed frames the body gained %.3f cm/s the first time (%.1f expected) and %.3f cm/s in the resimulation (none: the push of the fixed tick is not replayed)"), ForwardGain.X, ExpectedForwardGain, ReplayedGain.X));

			/** Characterization: the lost push leaves the owner wrong, the correction replays frames without the push again, and so on for as long as the code pushes. */
			Scene.TickServerSteps(60);
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			int32 NumErrorFrames = 0;
			const double ErrorAfterResimCm = Scene.MeasureErrorCm(OwnerClient, Body, LastResimFrame + 1, LastResimFrame + 7, NumErrorFrames);
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			LogValue(TEXT("ErrorAfterResimCm"), ErrorAfterResimCm);
			Check(TEXT("SAF-06.3"), NumOwnerResims == PinnedAsyncTickResims && FMath::Abs(ErrorAfterResimCm - PinnedAsyncTickErrorCm) <= 0.5,
				FString::Printf(TEXT("the owner resimulated %d times in the 60 frames from the request on (pinned %d) and is up to %.2f cm from the server in the 7 frames after the first resimulation (pinned %.2f)"), NumOwnerResims, PinnedAsyncTickResims, ErrorAfterResimCm, PinnedAsyncTickErrorCm));

			RecorderHash.Add(NumTicksOnReplayedFrames);
			RecorderHash.Add(NumOwnerResims);
			Recorder.AddRowsToHash(RecorderHash, StartFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-15 A field applied to Resimulation bodies with a resim across its frame"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(200.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);

			/** Every machine applies the same radial force field for one step on the tick of the same server frame; the body is 200 cm from its centre along X. */
			const int32 FieldFrame = Scene.PickFutureServerFrame(8);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Scene.At(WorldIndex, FieldFrame, [this, WorldIndex]()
				{
					Fixture.GetHost().ApplyRadialForceField(WorldIndex, FVector(0.0, 0.0, 300.0), 300000.0f);
				});
			}
			const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, FieldFrame + 4);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-15.Resim"), bResimRan && Resim.StartServerFrame < FieldFrame && Resim.StartServerFrame + Resim.NumSteps > FieldFrame + 3,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the field's frame %d"), Resim.NumSteps, Resim.StartServerFrame, FieldFrame)))
			{
				return;
			}
			FVector OwnerForwardChange = FVector::ZeroVector;
			FVector OwnerReplayedChange = FVector::ZeroVector;
			const bool bHasOwnerChanges = Scene.MeasureVelocityChange(OwnerWorld, Body, FieldFrame - 1, FieldFrame + 3, ENetPhysPass::First, OwnerForwardChange)
				&& Scene.MeasureVelocityChange(OwnerWorld, Body, FieldFrame - 1, FieldFrame + 3, ENetPhysPass::Last, OwnerReplayedChange);
			Scene.TickServerSteps(60);

			FVector ServerChange = FVector::ZeroVector;
			FVector ObserverChange = FVector::ZeroVector;
			const bool bHasOtherChanges = Scene.MeasureVelocityChange(FNetPhysFixture::ServerWorldIndex, Body, FieldFrame - 1, FieldFrame + 3, ENetPhysPass::First, ServerChange)
				&& Scene.MeasureVelocityChange(ObserverWorld, Body, FieldFrame - 1, FieldFrame + 3, ENetPhysPass::First, ObserverChange);
			LogValue(TEXT("ServerChangeX"), ServerChange.X);
			LogValue(TEXT("ForwardChangeX"), OwnerForwardChange.X);
			LogValue(TEXT("ReplayedChangeX"), OwnerReplayedChange.X);
			Check(TEXT("SAF-15.1"), bHasOwnerChanges && bHasOtherChanges && Scene.GetNumActionsRunLate() == 0 && ServerChange.X >= 10.0
				&& FVector::Dist(ServerChange, OwnerForwardChange) <= 0.5 && FVector::Dist(ServerChange, ObserverChange) <= 0.5,
				FString::Printf(TEXT("forward, the field changed the velocity by %s cm/s on the server, %s on the owner and %s on the observer (the same on each, at least 10 along X expected)"),
					*ServerChange.ToCompactString(), *OwnerForwardChange.ToCompactString(), *ObserverChange.ToCompactString()));

			/** Characterization: how much of the field's effect the replay of its frame has, as a share of the forward effect: 0 lost, 1 replayed, 2 doubled. */
			const double ReplayedShare = FMath::Abs(OwnerForwardChange.X) > 1.0 ? OwnerReplayedChange.X / OwnerForwardChange.X : -1.0;
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			LogValue(TEXT("ReplayedShare"), ReplayedShare);
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			Check(TEXT("SAF-15.2"), FMath::Abs(ReplayedShare - PinnedFieldReplayedShare) <= 0.02 && NumOwnerResims == PinnedFieldResims,
				FString::Printf(TEXT("the resimulation across the field's frame has %.2f of the field's effect (pinned %.2f) and the owner resimulated %d times in all (pinned %d)"), ReplayedShare, PinnedFieldReplayedShare, NumOwnerResims, PinnedFieldResims));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumFrames = 0;
			const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, LatestServerFrame - 15, LatestServerFrame, NumFrames);
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			Check(TEXT("SAF-15.3"), NumFrames > 0 && OwnerErrorCm <= ToleranceCm, FString::Printf(TEXT("two seconds on the owner is at most %.3f cm from the server over the last %d frames; tolerance %.1f cm"), OwnerErrorCm, NumFrames, ToleranceCm));

			Recorder.AddRowsToHash(RecorderHash, FieldFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-17a A notify handler that schedules a command on a machine with no local controller"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost& Host) { Host.PrepareBodyCommands(); }))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

			/** The command travels as a replicated property; the server, which has no player controller of its own, handles it where it sets it. */
			const int32 CommandFrame = Scene.PickFutureServerFrame(12);
			FNetPhysBodyCommand Command;
			Command.ServerFrame = CommandFrame;
			Command.VelocityChange = FVector(100.0, 0.0, 0.0);
			Command.Transport = ENetPhysCommandTransport::ReplicatedProperty;
			const int32 CommandIndex = Host.SendBodyCommand(Body, Command);
			Scene.TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, CommandFrame + 30);

			bool bServerHadNoOffset = false;
			bool bClientsHadOffset = true;
			FString RunFrames;
			int32 NumRunsOnFrame = 0;
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				const TArray<FNetPhysBodyCommandRun> Runs = Host.GetBodyCommandRuns(WorldIndex);
				const FRunSummary Summary = SummarizeRuns(WorldIndex, CommandIndex, CommandFrame);
				NumRunsOnFrame += (Summary.NumForward == 1 && Summary.NumOffFrame == 0) ? 1 : 0;
				RunFrames += FString::Printf(TEXT(" world %d: %d runs, first on frame %d;"), WorldIndex, Summary.NumForward + Summary.NumResim, Summary.FirstForwardServerFrame);
				for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
				{
					bServerHadNoOffset |= WorldIndex == FNetPhysFixture::ServerWorldIndex && !Runs[RunIndex].bHadTickOffset;
					bClientsHadOffset &= WorldIndex == FNetPhysFixture::ServerWorldIndex || Runs[RunIndex].bHadTickOffset;
				}
			}
			Check(TEXT("SAF-17a.1"), CommandIndex != INDEX_NONE && NumRunsOnFrame == Fixture.NumWorlds() && bServerHadNoOffset && bClientsHadOffset,
				FString::Printf(TEXT("the command for server frame %d ran once on that frame in %d of %d worlds; the server handled it with no player controller of its own (%d), the clients with their tick offset (%d):%s"),
					CommandFrame, NumRunsOnFrame, Fixture.NumWorlds(), bServerHadNoOffset ? 1 : 0, bClientsHadOffset ? 1 : 0, *RunFrames));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, CommandFrame, LatestServerFrame, NumOwnerFrames);
			const double ObserverErrorCm = Scene.MeasureErrorCm(ObserverClient, Body, CommandFrame, LatestServerFrame, NumObserverFrames);
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			Check(TEXT("SAF-17a.2"), NumOwnerFrames > 20 && NumObserverFrames > 20 && OwnerErrorCm <= SameStateCm && ObserverErrorCm <= SameStateCm,
				FString::Printf(TEXT("from the command's frame on the owner is at most %.4f cm and the observer %.4f cm from the server at the same frames (the same state expected)"), OwnerErrorCm, ObserverErrorCm));

			Recorder.AddRowsToHash(RecorderHash, CommandFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-17b A notify handler that schedules a command before the tick offset is assigned"), [this, Context]()
		{
			/** The first handshake is put off by three seconds, so the clients have their bodies and no tick offset for about 90 frames. */
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("3000") });
			if (!Fixture.SetUp(*this, Options))
			{
				return;
			}
			FNetPhysSafeScene Scene(Fixture);
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			Host.PrepareBodyCommands();
			const FNetPhysBodyId Body = Host.SpawnBody(FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)));
			if (!Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			Scene.Tick(5);

			const int32 CommandFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 20;
			FNetPhysBodyCommand Command;
			Command.ServerFrame = CommandFrame;
			Command.VelocityChange = FVector(100.0, 0.0, 0.0);
			Command.Transport = ENetPhysCommandTransport::ReplicatedProperty;
			const int32 CommandIndex = Host.SendBodyCommand(Body, Command);
			/** The engine frames in which the server and the owner run the command: with its offset the owner would run it before the server, by its lead. */
			int32 ServerRunEngineFrame = INDEX_NONE;
			int32 OwnerRunEngineFrame = INDEX_NONE;
			for (int32 FrameIndex = 0; FrameIndex < 60; ++FrameIndex)
			{
				Scene.Tick(1);
				ServerRunEngineFrame = (ServerRunEngineFrame == INDEX_NONE && SummarizeRuns(FNetPhysFixture::ServerWorldIndex, CommandIndex, CommandFrame).NumForward > 0) ? Fixture.GetEngineFrame() : ServerRunEngineFrame;
				OwnerRunEngineFrame = (OwnerRunEngineFrame == INDEX_NONE && SummarizeRuns(OwnerWorld, CommandIndex, CommandFrame).NumForward > 0) ? Fixture.GetEngineFrame() : OwnerRunEngineFrame;
			}
			LogValue(TEXT("OwnerRanAfterServerEngineFrames"), (ServerRunEngineFrame != INDEX_NONE && OwnerRunEngineFrame != INDEX_NONE) ? OwnerRunEngineFrame - ServerRunEngineFrame : -1000);
			const bool bStillUnassigned = !Fixture.IsTickOffsetAssigned(OwnerClient) && !Fixture.IsTickOffsetAssigned(ObserverClient);
			if (!Check(TEXT("SAF-17b.Unassigned"), CommandIndex != INDEX_NONE && bStillUnassigned, TEXT("sixty frames after the command was sent neither client has its tick offset, so both handled it without one")))
			{
				return;
			}
			if (!Fixture.TickUntilSynced())
			{
				return;
			}

			/** The clients scheduled the command on a local step taken from an offset of zero; tick until both ran it, however late. */
			FRunSummary OwnerRuns = SummarizeRuns(OwnerWorld, CommandIndex, CommandFrame);
			FRunSummary ObserverRuns = SummarizeRuns(ObserverWorld, CommandIndex, CommandFrame);
			for (int32 FrameIndex = 0; FrameIndex < 600 && (OwnerRuns.NumForward == 0 || ObserverRuns.NumForward == 0); ++FrameIndex)
			{
				Scene.Tick(1);
				OwnerRuns = SummarizeRuns(OwnerWorld, CommandIndex, CommandFrame);
				ObserverRuns = SummarizeRuns(ObserverWorld, CommandIndex, CommandFrame);
			}
			Scene.TickServerSteps(90);
			const FRunSummary ServerRuns = SummarizeRuns(FNetPhysFixture::ServerWorldIndex, CommandIndex, CommandFrame);
			const TArray<FNetPhysBodyCommandRun> OwnerRunRows = Host.GetBodyCommandRuns(OwnerWorld);
			const bool bOwnerHadNoOffset = OwnerRunRows.Num() > 0 && !OwnerRunRows[0].bHadTickOffset;
			LogValue(TEXT("OwnerRunFramesLate"), OwnerRuns.FirstForwardServerFrame == INDEX_NONE ? -1 : OwnerRuns.FirstForwardServerFrame - CommandFrame);
			LogValue(TEXT("ObserverRunFramesLate"), ObserverRuns.FirstForwardServerFrame == INDEX_NONE ? -1 : ObserverRuns.FirstForwardServerFrame - CommandFrame);
			Check(TEXT("SAF-17b.1"), ServerRuns.NumForward == 1 && ServerRuns.NumOffFrame == 0 && OwnerRuns.NumForward == 1 && ObserverRuns.NumForward == 1 && bOwnerHadNoOffset,
				FString::Printf(TEXT("nothing tripped over the missing offset: the server ran the command once on frame %d, the owner once (on frame %d, handled without an offset: %d) and the observer once (on frame %d)"),
					CommandFrame, OwnerRuns.FirstForwardServerFrame, bOwnerHadNoOffset ? 1 : 0, ObserverRuns.FirstForwardServerFrame));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, LatestServerFrame - 20, LatestServerFrame, NumOwnerFrames);
			const double ObserverErrorCm = Scene.MeasureErrorCm(ObserverClient, Body, LatestServerFrame - 20, LatestServerFrame, NumObserverFrames);
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			Check(TEXT("SAF-17b.2"), NumOwnerFrames > 0 && NumObserverFrames > 0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
				FString::Printf(TEXT("three seconds after both clients ran the command the owner is at most %.3f cm and the observer %.3f cm from the server over the last %d frames (caught up by replication; tolerance %.1f cm)"), OwnerErrorCm, ObserverErrorCm, NumOwnerFrames, ToleranceCm));

			RecorderHash.Add(OwnerRuns.FirstForwardServerFrame - CommandFrame);
			RecorderHash.Add(ObserverRuns.FirstForwardServerFrame - CommandFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-17c A notify handler that schedules a command during join"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost& Host) { Host.PrepareBodyCommands(); }))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

			/** The command is set for a frame a second ahead and a third client starts to join in the same frame: it gets the command with the sender, as its first value. */
			const int32 CommandFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
			FNetPhysBodyCommand Command;
			Command.ServerFrame = CommandFrame;
			Command.VelocityChange = FVector(100.0, 0.0, 0.0);
			Command.Transport = ENetPhysCommandTransport::ReplicatedProperty;
			const int32 CommandIndex = Host.SendBodyCommand(Body, Command);
			const int32 JoinerClient = Fixture.AddClient();
			if (JoinerClient == INDEX_NONE)
			{
				return;
			}
			const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
			Fixture.TickUntilSynced();

			FRunSummary JoinerRuns;
			for (int32 FrameIndex = 0; FrameIndex < 600 && JoinerRuns.NumForward == 0; ++FrameIndex)
			{
				Scene.Tick(1);
				JoinerRuns = SummarizeRuns(JoinerWorld, CommandIndex, CommandFrame);
			}
			Scene.TickServerSteps(90);
			const FRunSummary ServerRuns = SummarizeRuns(FNetPhysFixture::ServerWorldIndex, CommandIndex, CommandFrame);
			const TArray<FNetPhysBodyCommandRun> JoinerRunRows = Host.GetBodyCommandRuns(JoinerWorld);
			const bool bJoinerHadOffset = JoinerRunRows.Num() > 0 && JoinerRunRows[0].bHadTickOffset;
			LogValue(TEXT("JoinerRuns"), JoinerRuns.NumForward + JoinerRuns.NumResim);
			LogValue(TEXT("JoinerRunFramesLate"), JoinerRuns.FirstForwardServerFrame == INDEX_NONE ? -1 : JoinerRuns.FirstForwardServerFrame - CommandFrame);
			LogValue(TEXT("JoinerHadTickOffset"), bJoinerHadOffset ? 1 : 0);
			Check(TEXT("SAF-17c.1"), CommandIndex != INDEX_NONE && ServerRuns.NumForward == 1 && ServerRuns.NumOffFrame == 0 && JoinerRuns.NumForward == 1,
				FString::Printf(TEXT("nothing tripped over the join: the server ran the command once on frame %d and the joiner got it with the sender and ran it once (on frame %d, handled with a tick offset: %d)"),
					CommandFrame, JoinerRuns.FirstForwardServerFrame, bJoinerHadOffset ? 1 : 0));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumJoinerFrames = 0;
			const double JoinerErrorCm = Scene.MeasureErrorCm(JoinerClient, Body, LatestServerFrame - 20, LatestServerFrame, NumJoinerFrames);
			LogValue(TEXT("JoinerErrorCm"), JoinerErrorCm);
			Check(TEXT("SAF-17c.2"), NumJoinerFrames > 0 && JoinerErrorCm <= ToleranceCm,
				FString::Printf(TEXT("three seconds after the joiner ran the command it is at most %.3f cm from the server over the last %d frames (caught up by replication; tolerance %.1f cm)"), JoinerErrorCm, NumJoinerFrames, ToleranceCm));

			RecorderHash.Add(JoinerRuns.FirstForwardServerFrame - CommandFrame);
		}, ENetPhysHostCapability::Body);
	});
}

FNetPhysFlowResimSafeGameCodeSpec::FRunSummary FNetPhysFlowResimSafeGameCodeSpec::SummarizeRuns(int32 WorldIndex, int32 CommandIndex, int32 CommandServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	FRunSummary Summary;
	const TArray<FNetPhysBodyCommandRun> Runs = Fixture.GetHost().GetBodyCommandRuns(WorldIndex);
	for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
	{
		const FNetPhysBodyCommandRun& Run = Runs[RunIndex];
		if (Run.CommandIndex != CommandIndex)
		{
			continue;
		}
		Summary.NumOffFrame += (CommandServerFrame != INDEX_NONE && Run.ServerFrame != CommandServerFrame) ? 1 : 0;
		if (Run.bIsResim)
		{
			Summary.FirstResimServerFrame = Summary.NumResim == 0 ? Run.ServerFrame : Summary.FirstResimServerFrame;
			++Summary.NumResim;
		}
		else
		{
			Summary.FirstForwardServerFrame = Summary.NumForward == 0 ? Run.ServerFrame : Summary.FirstForwardServerFrame;
			++Summary.NumForward;
		}
	}
	return Summary;
}

bool FNetPhysFlowResimSafeGameCodeSpec::RunLateCommand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysSafeScene& Scene, const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId& OutBody, int32& OutCommandIndex, int32& OutCommandFrame)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
	if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost& Host) { Host.PrepareBodyCommands(); }))
	{
		return false;
	}
	OutBody = Bodies[0];
	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	/** A frame the server has yet to simulate and both clients, which run ahead of it, have simulated already. */
	OutCommandFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 3;
	const bool bClientsArePast = Fixture.GetUpcomingServerFrame(OwnerWorld) > OutCommandFrame && Fixture.GetUpcomingServerFrame(ObserverWorld) > OutCommandFrame;
	FNetPhysBodyCommand Command;
	Command.ServerFrame = OutCommandFrame;
	Command.VelocityChange = FVector(100.0, 0.0, 0.0);
	OutCommandIndex = Host.SendBodyCommand(OutBody, Command);

	FRunSummary OwnerRuns;
	FRunSummary ObserverRuns;
	for (int32 FrameIndex = 0; FrameIndex < 30 && (OwnerRuns.NumForward + OwnerRuns.NumResim == 0 || ObserverRuns.NumForward + ObserverRuns.NumResim == 0); ++FrameIndex)
	{
		Scene.Tick(1);
		OwnerRuns = SummarizeRuns(OwnerWorld, OutCommandIndex, OutCommandFrame);
		ObserverRuns = SummarizeRuns(ObserverWorld, OutCommandIndex, OutCommandFrame);
	}
	const FRunSummary ServerRuns = SummarizeRuns(FNetPhysFixture::ServerWorldIndex, OutCommandIndex, OutCommandFrame);
	return Check(*FString::Printf(TEXT("%s.Late"), Id), bClientsArePast && OutCommandIndex != INDEX_NONE && ServerRuns.NumForward == 1 && ServerRuns.NumOffFrame == 0,
		FString::Printf(TEXT("the command for server frame %d was sent when both clients had simulated that frame and the server had not; the server ran it %d times, on frame %d"), OutCommandFrame, ServerRuns.NumForward, ServerRuns.FirstForwardServerFrame));
}

void FNetPhysFlowResimSafeGameCodeSpec::RunGameThreadWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EGameThreadWrite Write, bool bDirtyProxiesRecorded)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bDirtyProxiesRecorded)
	{
		Options.CVars.Add({ TEXT("p.Resim.CachePushDataDirtyProxies"), TEXT("0") });
	}
	FNetPhysSafeScene Scene(Fixture);
	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
	if (!Scene.SetUp(*this, Options, BodyParams, Bodies, [](IHost&) {}))
	{
		return;
	}
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	/** Every machine makes the same write from its game thread on the tick of the same server frame; each is worth 100 cm/s along X, the second write of a pair 80 cm/s along Y. */
	const int32 WriteFrame = Scene.PickFutureServerFrame(8);
	const FVector ExpectedChange = Write == EGameThreadWrite::ForceAndImpulse ? FVector(100.0, 80.0, 0.0) : FVector(100.0, 0.0, 0.0);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Scene.At(WorldIndex, WriteFrame, [this, Body, WorldIndex, Write]()
		{
			IHost& Host = Fixture.GetHost();
			switch (Write)
			{
			case EGameThreadWrite::Impulse:
				Host.AddBodyImpulse(Body, WorldIndex, FVector(100.0, 0.0, 0.0));
				break;
			case EGameThreadWrite::Velocity:
				Host.SetBodyLinearVelocity(Body, WorldIndex, FVector(100.0, 0.0, 0.0));
				break;
			case EGameThreadWrite::Force:
				Host.AddBodyForce(Body, WorldIndex, FVector(3000.0, 0.0, 0.0));
				break;
			default:
				Host.AddBodyForce(Body, WorldIndex, FVector(3000.0, 0.0, 0.0));
				Host.AddBodyImpulse(Body, WorldIndex, FVector(0.0, 80.0, 0.0));
				break;
			}
		});
	}

	/** The owner replays the frame of the write four frames after it. */
	const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, WriteFrame + 4);
	FNetPhysResimRow Resim;
	const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
	if (!Check(*FString::Printf(TEXT("%s.Resim"), Id), bResimRan && Resim.StartServerFrame < WriteFrame && Resim.StartServerFrame + Resim.NumSteps > WriteFrame + 2,
		FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the write's frame %d"), Resim.NumSteps, Resim.StartServerFrame, WriteFrame)))
	{
		return;
	}
	/** Read before the next tick: the rows of a later correction would be the last ones. */
	FVector OwnerForwardChange = FVector::ZeroVector;
	FVector OwnerReplayedChange = FVector::ZeroVector;
	const bool bHasOwnerChanges = Scene.MeasureVelocityChange(OwnerWorld, Body, WriteFrame - 1, WriteFrame + 2, ENetPhysPass::First, OwnerForwardChange)
		&& Scene.MeasureVelocityChange(OwnerWorld, Body, WriteFrame - 1, WriteFrame + 2, ENetPhysPass::Last, OwnerReplayedChange);
	const FNetPhysPassDifference PassDifference = Scene.MeasurePassDifference(OwnerWorld, Body, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
	Scene.TickServerSteps(45);

	FVector ServerChange = FVector::ZeroVector;
	FVector ObserverChange = FVector::ZeroVector;
	const bool bHasOtherChanges = Scene.MeasureVelocityChange(FNetPhysFixture::ServerWorldIndex, Body, WriteFrame - 1, WriteFrame + 2, ENetPhysPass::First, ServerChange)
		&& Scene.MeasureVelocityChange(ObserverWorld, Body, WriteFrame - 1, WriteFrame + 2, ENetPhysPass::First, ObserverChange);
	LogValue(TEXT("ForwardChangeX"), OwnerForwardChange.X);
	LogValue(TEXT("ForwardChangeY"), OwnerForwardChange.Y);
	LogValue(TEXT("ReplayedChangeX"), OwnerReplayedChange.X);
	LogValue(TEXT("ReplayedChangeY"), OwnerReplayedChange.Y);
	Check(*FString::Printf(TEXT("%s.1"), Id), bHasOwnerChanges && bHasOtherChanges && Scene.GetNumActionsRunLate() == 0
		&& FVector::Dist(ServerChange, ExpectedChange) <= 0.5 && FVector::Dist(OwnerForwardChange, ExpectedChange) <= 0.5 && FVector::Dist(ObserverChange, ExpectedChange) <= 0.5,
		FString::Printf(TEXT("forward, the write changed the velocity by %s cm/s on the server, %s on the owner and %s on the observer (%s on each expected)"), *ServerChange.ToCompactString(), *OwnerForwardChange.ToCompactString(), *ObserverChange.ToCompactString(), *ExpectedChange.ToCompactString()));
	Check(*FString::Printf(TEXT("%s.2"), Id), bHasOwnerChanges && PassDifference.NumResimulatedFrames == Resim.NumSteps && FVector::Dist(OwnerReplayedChange, ExpectedChange) <= 0.5 && PassDifference.VelocityCmPerSecond <= SameStateCmPerSecond,
		FString::Printf(TEXT("in the resimulation the write changed the velocity by %s cm/s (%s expected: present once, not lost, not doubled); the replayed steps differ by up to %.4f cm/s from the first time over %d of %d frames"),
			*OwnerReplayedChange.ToCompactString(), *ExpectedChange.ToCompactString(), PassDifference.VelocityCmPerSecond, PassDifference.NumResimulatedFrames, Resim.NumSteps));

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = Scene.MeasureErrorCm(OwnerClient, Body, WriteFrame, LatestServerFrame, NumOwnerFrames);
	const double ObserverErrorCm = Scene.MeasureErrorCm(ObserverClient, Body, WriteFrame, LatestServerFrame, NumObserverFrames);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumOwnerFrames > 30 && NumObserverFrames > 30 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm && NumOwnerResims == 1 && NumObserverResims == 0,
		FString::Printf(TEXT("from the write's frame on the owner is at most %.3f cm and the observer %.3f cm from the server at the same frames (tolerance %.1f cm); the owner resimulated %d times (the requested one only) and the observer %d times"),
			OwnerErrorCm, ObserverErrorCm, ToleranceCm, NumOwnerResims, NumObserverResims));

	Recorder.AddRowsToHash(RecorderHash, WriteFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
