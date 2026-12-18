// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysSafeProbes.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.ResimSafe, the rows about what the game thread and scene readers see: hit, wake and sleep events, contact modification and a ray cast from a sim callback, across a resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeEventsSpec, "Flow.ResimSafe", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Two floating bodies: the mover is set off along X on one server frame on every machine and meets the target when their lanes overlap. */
	struct FImpactScene
	{
		UE::NetPhysics::Tests::FNetPhysBodyId Mover;
		UE::NetPhysics::Tests::FNetPhysBodyId Target;
		int32 PushFrame = 0;
	};

	/** Sets the impact scene up and has every world count the mover's events; false when the fixture could not run the case. */
	bool SetUpImpact(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysSafeScene& Scene, double MoverY, FImpactScene& OutImpact);
	/** The first server frame from which a world's first pass has the target moving; INDEX_NONE when it never moves. */
	int32 FindFirstMovingFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Target, int32 FromServerFrame, int32 ToServerFrame) const;
	/** SAF-14a and SAF-14b: the owner's mover is moved onto or off the target's lane before the impact, and the correction puts it back. */
	void RunCollisionOnOneTimeline(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bCollisionOnServer, int32 PinnedOwnerHits);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr int32 RequestedDepth = 6;
	/** Characterization of SAF-07, from the first clean run: hit events of one impact on the owner's game thread after a resimulation across it. */
	static constexpr int32 PinnedHitsAfterResim = 2;
	/** Characterization of SAF-08, from the first clean run: wake and sleep events on the owner's game thread after a resimulation across each. */
	static constexpr int32 PinnedWakesAfterResim = 1;
	static constexpr int32 PinnedSleepsAfterResim = 1;
	/** Characterization of SAF-14, from the first clean run: hit events on the owner's game thread for a collision only the corrected timeline has, and for one only the mispredicted timeline had. */
	static constexpr int32 PinnedHitsOnCorrectedTimelineOnly = 1;
	static constexpr int32 PinnedHitsOnMispredictedTimelineOnly = 1;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeEventsSpec)

void FNetPhysFlowResimSafeEventsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SAF-07 Hit event for one impact with a resim across it"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			FImpactScene Impact;
			if (!SetUpImpact(Context, Scene, /*MoverY*/ 0.0, Impact))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** Tick until the owner's target moves: the row that shows it is the frame after the impact. */
			int32 OwnerImpactFrame = INDEX_NONE;
			for (int32 FrameIndex = 0; FrameIndex < 80 && OwnerImpactFrame == INDEX_NONE; ++FrameIndex)
			{
				Scene.Tick(1);
				const int32 MovingFrame = FindFirstMovingFrame(OwnerWorld, Impact.Target, Impact.PushFrame, Fixture.GetUpcomingServerFrame(OwnerWorld));
				OwnerImpactFrame = MovingFrame != INDEX_NONE ? MovingFrame - 1 : INDEX_NONE;
			}
			const bool bReached = OwnerImpactFrame != INDEX_NONE && Scene.TickUntilUpcoming(OwnerWorld, OwnerImpactFrame + 4);
			const int32 NumOwnerHitsForward = Host.GetBodyEventCounts(Impact.Mover, OwnerWorld).NumHits;
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Impact.Mover, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-07.Resim"), bResimRan && Resim.StartServerFrame <= OwnerImpactFrame && Resim.StartServerFrame + Resim.NumSteps > OwnerImpactFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the impact on frame %d"), Resim.NumSteps, Resim.StartServerFrame, OwnerImpactFrame)))
			{
				return;
			}
			const int32 NumOwnerHitsAfterResim = Host.GetBodyEventCounts(Impact.Mover, OwnerWorld).NumHits;
			const FNetPhysPassDifference MoverDifference = Scene.MeasurePassDifference(OwnerWorld, Impact.Mover, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
			Scene.TickServerSteps(40);

			const int32 NumServerHits = Host.GetBodyEventCounts(Impact.Mover, FNetPhysFixture::ServerWorldIndex).NumHits;
			const int32 NumOwnerHits = Host.GetBodyEventCounts(Impact.Mover, OwnerWorld).NumHits;
			LogValue(TEXT("ServerHits"), NumServerHits);
			LogValue(TEXT("OwnerHitsForward"), NumOwnerHitsForward);
			LogValue(TEXT("OwnerHitsAfterResim"), NumOwnerHitsAfterResim);
			LogValue(TEXT("OwnerHits"), NumOwnerHits);
			LogValue(TEXT("MoverPassDifferenceCm"), MoverDifference.PositionCm);
			Check(TEXT("SAF-07.1"), NumServerHits == 1 && NumOwnerHitsForward == 1,
				FString::Printf(TEXT("forward, the one impact reached the game thread as %d hit events on the server and %d on the owner (one each expected)"), NumServerHits, NumOwnerHitsForward));
			/** Characterization: the resimulated steps gather event data like any step, and what they gather reaches the game thread with the frame's. */
			Check(TEXT("SAF-07.2"), NumOwnerHitsAfterResim == PinnedHitsAfterResim && NumOwnerHits == PinnedHitsAfterResim,
				FString::Printf(TEXT("after the resimulation across the impact the owner's game thread has had %d hit events for it, %d by the end (pinned %d; one is the goal)"), NumOwnerHitsAfterResim, NumOwnerHits, PinnedHitsAfterResim));

			RecorderHash.Add(NumServerHits + 10 * NumOwnerHitsForward + 100 * NumOwnerHits);
			Recorder.AddRowsToHash(RecorderHash, Impact.PushFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-08 Wake and sleep events across a resim"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			FNetPhysBodyParams BodyParams = FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0));
			BodyParams.bAllowSleep = true;
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&BodyParams, 1), Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** A body at rest that may sleep does, on every machine, before the case starts counting. */
			bool bAllAsleep = false;
			for (int32 FrameIndex = 0; FrameIndex < 300 && !bAllAsleep; ++FrameIndex)
			{
				Scene.Tick(1);
				bAllAsleep = true;
				for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
				{
					FNetPhysStateRow Row;
					bAllAsleep &= Recorder.FindState(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), ENetPhysPass::Last, Row) && Row.bSleeping;
				}
			}
			if (!Check(TEXT("SAF-08.Asleep"), bAllAsleep, TEXT("the body at rest is asleep on every machine within 300 frames")))
			{
				return;
			}
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Host.StartCountingBodyEvents(Body, WorldIndex);
			}
			Scene.Tick(5);

			/** Every machine wakes the body with an impulse on the tick of one server frame, and stops it 20 frames later so it falls asleep again. */
			const int32 WakeFrame = Scene.PickFutureServerFrame(8);
			const int32 StopFrame = WakeFrame + 20;
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Scene.At(WorldIndex, WakeFrame, [this, Body, WorldIndex]()
				{
					Fixture.GetHost().AddBodyImpulse(Body, WorldIndex, FVector(100.0, 0.0, 0.0));
				});
				Scene.At(WorldIndex, StopFrame, [this, Body, WorldIndex]()
				{
					Fixture.GetHost().SetBodyLinearVelocity(Body, WorldIndex, FVector::ZeroVector);
				});
			}
			const bool bReachedBeforeWake = Scene.TickUntilUpcoming(OwnerWorld, WakeFrame - 1);
			const FNetPhysBodyEventCounts OwnerBeforeWake = Host.GetBodyEventCounts(Body, OwnerWorld);
			const FNetPhysBodyEventCounts ServerBeforeWake = Host.GetBodyEventCounts(Body, FNetPhysFixture::ServerWorldIndex);
			LogValue(TEXT("OwnerWakesBeforeWake"), OwnerBeforeWake.NumWakes);
			LogValue(TEXT("OwnerSleepsBeforeWake"), OwnerBeforeWake.NumSleeps);
			LogValue(TEXT("ServerSleepsBeforeWake"), ServerBeforeWake.NumSleeps);
			const bool bReachedWake = bReachedBeforeWake && Scene.TickUntilUpcoming(OwnerWorld, WakeFrame + 4);
			const FNetPhysBodyEventCounts OwnerForwardWake = Host.GetBodyEventCounts(Body, OwnerWorld);
			LogValue(TEXT("OwnerSleepsAtWakeForward"), OwnerForwardWake.NumSleeps);
			LogValue(TEXT("ServerWakesAtOwnerWakeForward"), Host.GetBodyEventCounts(Body, FNetPhysFixture::ServerWorldIndex).NumWakes);
			LogValue(TEXT("ServerSleepsAtOwnerWakeForward"), Host.GetBodyEventCounts(Body, FNetPhysFixture::ServerWorldIndex).NumSleeps);
			FNetPhysResimRow WakeResim;
			const bool bWakeResimRan = bReachedWake && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, WakeResim);
			const FNetPhysBodyEventCounts OwnerAfterWakeResim = Host.GetBodyEventCounts(Body, OwnerWorld);
			LogValue(TEXT("OwnerSleepsAfterWakeResim"), OwnerAfterWakeResim.NumSleeps);
			if (!Check(TEXT("SAF-08.WakeResim"), bWakeResimRan && WakeResim.StartServerFrame <= WakeFrame && WakeResim.StartServerFrame + WakeResim.NumSteps > WakeFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the wake on frame %d"), WakeResim.NumSteps, WakeResim.StartServerFrame, WakeFrame)))
			{
				return;
			}

			/** Tick until the owner's body sleeps again: the first sleeping row is the frame after it fell asleep. */
			int32 OwnerSleepFrame = INDEX_NONE;
			for (int32 FrameIndex = 0; FrameIndex < 300 && OwnerSleepFrame == INDEX_NONE; ++FrameIndex)
			{
				Scene.Tick(1);
				const int32 LatestFrame = Recorder.GetLatestServerFrame(OwnerWorld, Body.Index);
				FNetPhysStateRow Row;
				const bool bSleeps = LatestFrame > StopFrame && Recorder.FindState(OwnerWorld, Body.Index, LatestFrame, ENetPhysPass::Last, Row) && Row.bSleeping;
				OwnerSleepFrame = bSleeps ? LatestFrame - 1 : INDEX_NONE;
			}
			const bool bReachedSleep = OwnerSleepFrame != INDEX_NONE && Scene.TickUntilUpcoming(OwnerWorld, OwnerSleepFrame + 4);
			const FNetPhysBodyEventCounts OwnerForwardSleep = Host.GetBodyEventCounts(Body, OwnerWorld);
			LogValue(TEXT("OwnerSleepFrameAfterStop"), OwnerSleepFrame - StopFrame);
			LogValue(TEXT("OwnerWakesAtSleepForward"), OwnerForwardSleep.NumWakes);
			FNetPhysResimRow SleepResim;
			const bool bSleepResimRan = bReachedSleep && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, SleepResim);
			const FNetPhysBodyEventCounts OwnerAfterSleepResim = Host.GetBodyEventCounts(Body, OwnerWorld);
			if (!Check(TEXT("SAF-08.SleepResim"), bSleepResimRan && SleepResim.StartServerFrame <= OwnerSleepFrame && SleepResim.StartServerFrame + SleepResim.NumSteps > OwnerSleepFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the frame %d it fell asleep on"), SleepResim.NumSteps, SleepResim.StartServerFrame, OwnerSleepFrame)))
			{
				return;
			}
			Scene.TickServerSteps(60);

			const FNetPhysBodyEventCounts ServerCounts = Host.GetBodyEventCounts(Body, FNetPhysFixture::ServerWorldIndex);
			const FNetPhysBodyEventCounts OwnerCounts = Host.GetBodyEventCounts(Body, OwnerWorld);
			LogValue(TEXT("ServerWakes"), ServerCounts.NumWakes);
			LogValue(TEXT("ServerSleeps"), ServerCounts.NumSleeps);
			LogValue(TEXT("OwnerWakesForward"), OwnerForwardWake.NumWakes);
			LogValue(TEXT("OwnerWakesAfterResim"), OwnerAfterWakeResim.NumWakes);
			LogValue(TEXT("OwnerSleepsForward"), OwnerForwardSleep.NumSleeps);
			LogValue(TEXT("OwnerSleepsAfterResim"), OwnerAfterSleepResim.NumSleeps);
			LogValue(TEXT("OwnerWakes"), OwnerCounts.NumWakes);
			LogValue(TEXT("OwnerSleeps"), OwnerCounts.NumSleeps);
			/** Counting was turned on for a body that slept already: what each game thread was told before the wake is left out of the counts below. */
			const int32 NumServerWakes = ServerCounts.NumWakes - ServerBeforeWake.NumWakes;
			const int32 NumServerSleeps = ServerCounts.NumSleeps - ServerBeforeWake.NumSleeps;
			const int32 NumOwnerWakesForward = OwnerForwardWake.NumWakes - OwnerBeforeWake.NumWakes;
			const int32 NumOwnerSleepsForward = OwnerForwardSleep.NumSleeps - OwnerBeforeWake.NumSleeps;
			Check(TEXT("SAF-08.1"), NumServerWakes == 1 && NumServerSleeps == 1 && NumOwnerWakesForward == 1 && NumOwnerSleepsForward == 1,
				FString::Printf(TEXT("forward, one wake and one sleep reached the game thread as %d wake and %d sleep events on the server and, before each resimulation, %d wake and %d sleep events on the owner (one each expected)"),
					NumServerWakes, NumServerSleeps, NumOwnerWakesForward, NumOwnerSleepsForward));
			/** Characterization: what the owner's game thread has been told after a resimulation across the wake, and after one across the sleep. */
			const int32 NumOwnerWakesAfterWakeResim = OwnerAfterWakeResim.NumWakes - OwnerBeforeWake.NumWakes;
			const int32 NumOwnerSleepsAfterWakeResim = OwnerAfterWakeResim.NumSleeps - OwnerBeforeWake.NumSleeps;
			Check(TEXT("SAF-08.2"), NumOwnerWakesAfterWakeResim == PinnedWakesAfterResim && NumOwnerSleepsAfterWakeResim == 0,
				FString::Printf(TEXT("after the resimulation across the wake the owner's game thread has had %d wake events (pinned %d; one is the goal) and %d sleep events (none)"), NumOwnerWakesAfterWakeResim, PinnedWakesAfterResim, NumOwnerSleepsAfterWakeResim));
			const int32 NumOwnerSleepsAfterSleepResim = OwnerAfterSleepResim.NumSleeps - OwnerBeforeWake.NumSleeps;
			const int32 NumOwnerSleepsAtEnd = OwnerCounts.NumSleeps - OwnerBeforeWake.NumSleeps;
			const int32 NumOwnerWakesAtEnd = OwnerCounts.NumWakes - OwnerBeforeWake.NumWakes;
			Check(TEXT("SAF-08.3"), NumOwnerSleepsAfterSleepResim == PinnedSleepsAfterResim && NumOwnerSleepsAtEnd == PinnedSleepsAfterResim && NumOwnerWakesAtEnd == PinnedWakesAfterResim,
				FString::Printf(TEXT("after the resimulation across the sleep the owner's game thread has had %d sleep events, %d by the end (pinned %d; one is the goal) and %d wake events by the end (pinned %d)"),
					NumOwnerSleepsAfterSleepResim, NumOwnerSleepsAtEnd, PinnedSleepsAfterResim, NumOwnerWakesAtEnd, PinnedWakesAfterResim));

			RecorderHash.Add(ServerCounts.NumWakes + 10 * ServerCounts.NumSleeps + 100 * OwnerCounts.NumWakes + 1000 * OwnerCounts.NumSleeps);
			Recorder.AddRowsToHash(RecorderHash, WakeFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-09a Contact modification callback on resim steps"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			FNetPhysBodyParams BodyParams;
			BodyParams.Location = FVector(0.0, 0.0, 51.0);
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&BodyParams, 1), Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** The body is pushed along the floor on every machine, so it is somewhere else on every frame. */
			const int32 PushFrame = Scene.PickFutureServerFrame(8);
			FNetPhysScriptedForce Push;
			Push.BodyIndex = Body.Index;
			Push.Acceleration = FVector(1500.0, 0.0, 0.0);
			Push.StartServerFrame = PushFrame;
			Push.EndServerFrame = PushFrame + 60;
			Fixture.GetRecorder().AddScriptedForce(Push);

			const FNetPhysSafeLogRef Log = MakeNetPhysSafeLog();
			FNetPhysSafeProbes Probes(Fixture);
			FNetPhysSafeScript Script;
			Script.PhysicsObject = Host.GetPhysicsObject(Body, OwnerWorld);
			Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::ContactModification)>(OwnerWorld, Log, Script);

			const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, PushFrame + 20);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-09a.Resim"), bResimRan && Resim.StartServerFrame > PushFrame, FString::Printf(TEXT("the owner replayed %d steps from server frame %d, while the body slides (pushed from frame %d)"), Resim.NumSteps, Resim.StartServerFrame, PushFrame)))
			{
				return;
			}
			Scene.Tick(5);

			int32 NumStepsRun = 0;
			int32 NumStepsWithContact = 0;
			double MaxSeenDifferenceCm = 0.0;
			double MinDistanceFromHeadCm = TNumericLimits<double>::Max();
			FNetPhysSafeRow HeadRow;
			const bool bHasHeadRow = Log->Find(ENetPhysSafeHook::ContactModification, /*bIsResim*/ false, Resim.StartLocalFrame + Resim.NumSteps, HeadRow);
			for (int32 LocalFrame = Resim.StartLocalFrame; LocalFrame < Resim.StartLocalFrame + Resim.NumSteps; ++LocalFrame)
			{
				FNetPhysSafeRow ForwardRow;
				FNetPhysSafeRow ResimRow;
				const bool bHasForward = Log->Find(ENetPhysSafeHook::ContactModification, /*bIsResim*/ false, LocalFrame, ForwardRow);
				const bool bHasResim = Log->Find(ENetPhysSafeHook::ContactModification, /*bIsResim*/ true, LocalFrame, ResimRow);
				NumStepsRun += (bHasForward && bHasResim) ? 1 : 0;
				NumStepsWithContact += (bHasResim && ResimRow.Value >= 1) ? 1 : 0;
				if (bHasForward && bHasResim)
				{
					MaxSeenDifferenceCm = FMath::Max(MaxSeenDifferenceCm, FVector::Dist(ForwardRow.Seen, ResimRow.Seen));
					MinDistanceFromHeadCm = FMath::Min(MinDistanceFromHeadCm, FVector::Dist(HeadRow.Seen, ResimRow.Seen));
				}
				RecorderHash.Add(ResimRow.Value);
			}
			LogValue(TEXT("ResimStepsRun"), NumStepsRun);
			LogValue(TEXT("SeenDifferenceCm"), MaxSeenDifferenceCm);
			LogValue(TEXT("DistanceFromHeadCm"), MinDistanceFromHeadCm);
			Check(TEXT("SAF-09a.1"), NumStepsRun == Resim.NumSteps && NumStepsWithContact == Resim.NumSteps,
				FString::Printf(TEXT("the contact modification callback ran on %d of the %d resimulated steps and was given the body's contact with the floor on %d (every step expected)"), NumStepsRun, Resim.NumSteps, NumStepsWithContact));
			Check(TEXT("SAF-09a.2"), bHasHeadRow && NumStepsRun > 0 && MaxSeenDifferenceCm <= 0.5 && MinDistanceFromHeadCm >= 5.0,
				FString::Printf(TEXT("on a resimulated step the callback sees the body within %.3f cm of where it saw it the first time (0.5 cm allowed) and at least %.2f cm from where the body is at the head (at least 5 cm expected: the scene of that frame, not the newest)"), MaxSeenDifferenceCm, MinDistanceFromHeadCm));

			Recorder.AddRowsToHash(RecorderHash, PushFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-09b Raycast from a sim callback against a kinematic platform on resim steps"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			/** A kinematic platform, and a dynamic body beside it for the resimulation to be asked for. */
			FNetPhysBodyParams PlatformParams;
			PlatformParams.Location = FVector(0.0, 0.0, 300.0);
			PlatformParams.bSimulatePhysics = false;
			const FNetPhysBodyParams BodyParams[] = { PlatformParams, FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 600.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Platform = Bodies[0];
			const FNetPhysBodyId Body = Bodies[1];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** Every machine moves its platform itself, 5 cm up per frame from the same server frame on, so the server's movement updates are turned off. */
			Host.SetBodyReplicatesMovement(Platform, false);
			Scene.Tick(10);
			const int32 MoveFrame = Scene.PickFutureServerFrame(8);
			constexpr int32 NumMoveFrames = 60;
			const FNetPhysSafeLogRef RayLog = MakeNetPhysSafeLog();
			FNetPhysSafeProbes Probes(Fixture);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				FNetPhysSafeScript MoveScript;
				MoveScript.Act = ENetPhysSafeAct::MoveKinematic;
				MoveScript.PhysicsObject = Host.GetPhysicsObject(Platform, WorldIndex);
				MoveScript.StartServerFrame = MoveFrame;
				MoveScript.EndServerFrame = MoveFrame + NumMoveFrames;
				MoveScript.Vector = FVector(0.0, 0.0, 5.0);
				Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(WorldIndex, MakeNetPhysSafeLog(), MoveScript);
			}
			FNetPhysSafeScript RayScript;
			RayScript.Act = ENetPhysSafeAct::RayDown;
			RayScript.Vector = FVector(0.0, 0.0, 1000.0);
			RayScript.World = Fixture.GetWorld(OwnerWorld);
			RayScript.ExecutionOrder = 100;
			Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(OwnerWorld, RayLog, RayScript);

			const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, MoveFrame + 20);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Body, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-09b.Resim"), bResimRan && Resim.StartServerFrame > MoveFrame + 2, FString::Printf(TEXT("the owner replayed %d steps from server frame %d, while the platform rises (from frame %d)"), Resim.NumSteps, Resim.StartServerFrame, MoveFrame)))
			{
				return;
			}
			Scene.Tick(5);

			int32 NumStepsWithHit = 0;
			int32 NumStepsSeeingForwardScene = 0;
			int32 NumStepsSeeingHeadScene = 0;
			FString SeenHeights;
			FNetPhysSafeRow HeadRow;
			const bool bHasHeadRow = RayLog->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false, Resim.StartLocalFrame + Resim.NumSteps, HeadRow);
			for (int32 LocalFrame = Resim.StartLocalFrame; LocalFrame < Resim.StartLocalFrame + Resim.NumSteps; ++LocalFrame)
			{
				FNetPhysSafeRow ForwardRow;
				FNetPhysSafeRow ResimRow;
				const bool bHasForward = RayLog->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false, LocalFrame, ForwardRow) && ForwardRow.State == 1;
				const bool bHasResim = RayLog->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true, LocalFrame, ResimRow) && ResimRow.State == 1;
				NumStepsWithHit += (bHasForward && bHasResim) ? 1 : 0;
				NumStepsSeeingForwardScene += (bHasForward && bHasResim && FMath::Abs(ForwardRow.Seen.Z - ResimRow.Seen.Z) <= 0.1) ? 1 : 0;
				NumStepsSeeingHeadScene += (bHasHeadRow && bHasResim && FMath::Abs(HeadRow.Seen.Z - ResimRow.Seen.Z) <= 0.1) ? 1 : 0;
				SeenHeights += FString::Printf(TEXT(" %.1f/%.1f"), ForwardRow.Seen.Z, ResimRow.Seen.Z);
				RecorderHash.Add(ResimRow.Seen.Z - ForwardRow.Seen.Z);
			}
			LogValue(TEXT("ResimStepsSeeingForwardScene"), NumStepsSeeingForwardScene);
			LogValue(TEXT("ResimStepsSeeingHeadScene"), NumStepsSeeingHeadScene);
			LogValue(TEXT("HeadHitHeight"), HeadRow.Seen.Z);
			Check(TEXT("SAF-09b.1"), NumStepsWithHit == Resim.NumSteps,
				FString::Printf(TEXT("the ray cast from the callback hit the platform on %d of the %d resimulated steps, as it did the first time (every step expected); heights forward/resim:%s"), NumStepsWithHit, Resim.NumSteps, *SeenHeights));
			Check(TEXT("SAF-09b.2"), NumStepsSeeingForwardScene == Resim.NumSteps && NumStepsSeeingHeadScene == 0,
				FString::Printf(TEXT("on %d of the %d resimulated steps the ray hit the platform at the height it hit it the first time, and on %d at the height of the head, %.1f (every step the height of its frame expected: the rewound scene); heights forward/resim:%s"),
					NumStepsSeeingForwardScene, Resim.NumSteps, NumStepsSeeingHeadScene, HeadRow.Seen.Z, *SeenHeights));

			Recorder.AddRowsToHash(RecorderHash, MoveFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-14a A collision that exists only on the corrected timeline"), [this, Context]()
		{
			RunCollisionOnOneTimeline(Context, TEXT("SAF-14a"), /*bCollisionOnServer*/ true, PinnedHitsOnCorrectedTimelineOnly);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-14b A collision that existed forward but not after the correction"), [this, Context]()
		{
			RunCollisionOnOneTimeline(Context, TEXT("SAF-14b"), /*bCollisionOnServer*/ false, PinnedHitsOnMispredictedTimelineOnly);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowResimSafeEventsSpec::SetUpImpact(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, UE::NetPhysics::Tests::FNetPhysSafeScene& Scene, double MoverY, FImpactScene& OutImpact)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, MoverY, 300.0)), FNetPhysSafeScene::MakeFloatingBodyParams(FVector(250.0, 0.0, 300.0)) };
	if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost&) {}))
	{
		return false;
	}
	OutImpact.Mover = Bodies[0];
	OutImpact.Target = Bodies[1];
	IHost& Host = Fixture.GetHost();
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.StartCountingBodyEvents(OutImpact.Mover, WorldIndex);
	}
	Scene.Tick(5);

	/** 300 cm/s is 10 cm a frame: the mover's face reaches the target's, 150 cm away, about 15 frames after the push. */
	OutImpact.PushFrame = Scene.PickFutureServerFrame(8);
	const FNetPhysBodyId Mover = OutImpact.Mover;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Scene.At(WorldIndex, OutImpact.PushFrame, [this, Mover, WorldIndex]()
		{
			Fixture.GetHost().SetBodyLinearVelocity(Mover, WorldIndex, FVector(300.0, 0.0, 0.0));
		});
	}
	return true;
}

int32 FNetPhysFlowResimSafeEventsSpec::FindFirstMovingFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Target, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Fixture.GetRecorder().FindState(WorldIndex, Target.Index, ServerFrame, ENetPhysPass::First, Row) && Row.LinearVelocity.Size() > 1.0)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

void FNetPhysFlowResimSafeEventsSpec::RunCollisionOnOneTimeline(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bCollisionOnServer, int32 PinnedOwnerHits)
{
	using namespace UE::NetPhysics::Tests;

	/** The mover's lane meets the target's on the server or passes 150 cm beside it; the owner's mover is moved to the other lane ten frames after the push. */
	FNetPhysSafeScene Scene(Fixture);
	FImpactScene Impact;
	if (!SetUpImpact(Context, Scene, bCollisionOnServer ? 0.0 : 150.0, Impact))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);

	const int32 DisplaceFrame = Impact.PushFrame + 10;
	const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, DisplaceFrame);
	Fixture.DisplaceOnClient(Impact.Mover, OwnerClient, FVector(0.0, bCollisionOnServer ? 150.0 : -150.0, 0.0));
	Scene.TickServerSteps(60);

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Impact.Mover.Index);
	const int32 ServerMovingFrame = FindFirstMovingFrame(FNetPhysFixture::ServerWorldIndex, Impact.Target, Impact.PushFrame, LatestServerFrame);
	const int32 OwnerMovingFrame = FindFirstMovingFrame(OwnerWorld, Impact.Target, Impact.PushFrame, LatestServerFrame);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumOwnerResimsBefore);
	const int32 NumServerHits = Host.GetBodyEventCounts(Impact.Mover, FNetPhysFixture::ServerWorldIndex).NumHits;
	const int32 NumOwnerHits = Host.GetBodyEventCounts(Impact.Mover, OwnerWorld).NumHits;
	LogValue(TEXT("ServerHits"), NumServerHits);
	LogValue(TEXT("OwnerHits"), NumOwnerHits);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ServerImpactAfterPushFrames"), ServerMovingFrame == INDEX_NONE ? -1 : ServerMovingFrame - 1 - Impact.PushFrame);
	LogValue(TEXT("OwnerFirstPassImpactAfterPushFrames"), OwnerMovingFrame == INDEX_NONE ? -1 : OwnerMovingFrame - 1 - Impact.PushFrame);
	LogValue(TEXT("ResimStartAfterPushFrames"), Resim.StartServerFrame - Impact.PushFrame);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);

	if (bCollisionOnServer)
	{
		/** The owner's first simulation of the frames up to the correction has no collision; the correction's replay runs across the server's impact frame. */
		const int32 ServerImpactFrame = ServerMovingFrame - 1;
		const bool bImpactInsideReplay = ServerMovingFrame != INDEX_NONE && NumOwnerResims >= 1 && Resim.StartServerFrame <= ServerImpactFrame && Resim.StartServerFrame + Resim.NumSteps > ServerImpactFrame;
		const bool bOwnerMissedForward = OwnerMovingFrame == INDEX_NONE || OwnerMovingFrame >= Resim.StartServerFrame + Resim.NumSteps;
		Check(*FString::Printf(TEXT("%s.Scene"), Id), bReached && NumServerHits == 1 && bImpactInsideReplay && bOwnerMissedForward,
			FString::Printf(TEXT("the server has the collision on frame %d and one hit event (%d); the owner's first pass has the target at rest until frame %d and its correction replays frames %d to %d"),
				ServerImpactFrame, NumServerHits, OwnerMovingFrame, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1));
	}
	else
	{
		/** The owner's first simulation has a collision the server never has. */
		Check(*FString::Printf(TEXT("%s.Scene"), Id), bReached && NumServerHits == 0 && ServerMovingFrame == INDEX_NONE && OwnerMovingFrame != INDEX_NONE && NumOwnerResims >= 1,
			FString::Printf(TEXT("the server has no collision (%d hit events, target moving from frame %d); the owner's first pass has the target moving from frame %d and the owner resimulated %d times"),
				NumServerHits, ServerMovingFrame, OwnerMovingFrame, NumOwnerResims));
	}

	/** Characterization: which hit events the owner's game thread got. */
	Check(*FString::Printf(TEXT("%s.1"), Id), NumOwnerHits == PinnedOwnerHits,
		FString::Printf(TEXT("the owner's game thread got %d hit events for the mover (pinned %d); the server's got %d"), NumOwnerHits, PinnedOwnerHits, NumServerHits));

	int32 NumMoverFrames = 0;
	int32 NumTargetFrames = 0;
	const double MoverErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Impact.Mover.Index, LatestServerFrame - 15, LatestServerFrame, ENetPhysPass::Last, NumMoverFrames);
	const double TargetErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Impact.Target.Index, LatestServerFrame - 15, LatestServerFrame, ENetPhysPass::Last, NumTargetFrames);
	LogValue(TEXT("MoverErrorCm"), MoverErrorCm);
	LogValue(TEXT("TargetErrorCm"), TargetErrorCm);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumMoverFrames > 0 && NumTargetFrames > 0 && MoverErrorCm <= ToleranceCm && TargetErrorCm <= ToleranceCm,
		FString::Printf(TEXT("at the end the owner's mover is at most %.3f cm and its target %.3f cm from the server's; tolerance %.1f cm"), MoverErrorCm, TargetErrorCm, ToleranceCm));

	RecorderHash.Add(NumServerHits + 10 * NumOwnerHits);
	Recorder.AddRowsToHash(RecorderHash, Impact.PushFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
