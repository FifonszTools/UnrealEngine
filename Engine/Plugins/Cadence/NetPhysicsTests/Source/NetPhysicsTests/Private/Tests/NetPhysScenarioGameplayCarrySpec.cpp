// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysScenarioGameplayStand.h"
#include "NetPhysTestGameplayTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Gameplay, grab, carry and throw: the carried body as part of the pawn's networked state with grab and throw as actions, and the carried body held by a joint. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayCarrySpec, "Scenario.Gameplay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunCarryInState(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);

	/** What a case with a joint judges of one run of the scene. */
	enum class EJoint : uint8
	{
		/** Every machine makes and destroys the joint: the carry and where the scene ends. */
		Carry,
		/** As Carry, with a resimulation of the owner across the frame the joint is made on, which is all the case judges. */
		MadeAcrossResim,
		/** As Carry, with a resimulation of the owner across the frame the joint is destroyed on, which is all the case judges. */
		DestroyedAcrossResim,
		/** The server and the owner alone have the joint: what the observer then shows is pinned. */
		GrabbingMachinesOnly,
	};
	/** What the observer of a joint it does not have measured in the first clean run. */
	struct FLocalJointPins
	{
		double ObserverBeliefErrorCm = 0.0;
		int32 NumObserverResims = 0;
	};
	void RunCarryByJoint(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EJoint Joint, const FLocalJointPins& Pins);
	/** The farthest the body is from its place beside the pawn over a frame range of one world's first simulation, in cm; OutNumFrames counts the frames with both rows. */
	double MeasureCarryOffCm(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, UE::NetPhysics::Tests::FNetPhysBodyId Prop, const FVector& Offset, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumFrames) const;
	/** The largest distance between the rows of the forward steps and the rows of one resimulation of a world, over the frames that resimulation replayed, in cm. */
	double MeasureReplayDifferenceCm(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 Pass, const UE::NetPhysics::Tests::FNetPhysResimRow& Resim) const;

	static constexpr int32 GrabTag = 3;
	static constexpr int32 ServerGrabTag = 4;
	static constexpr int32 ThrowTag = 5;
	static constexpr int32 ServerThrowTag = 6;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayCarrySpec)

void FNetPhysScenarioGameplayCarrySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-GPL-06a Grab, carry and throw with the carried body in the pawn's state"), [this, Context]()
		{
			RunCarryInState(Context, TEXT("SC-GPL-06a"));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-06b Carry by a joint every machine makes and destroys on the same server frame"), [this, Context]()
		{
			RunCarryByJoint(Context, TEXT("SC-GPL-06b"), EJoint::Carry, FLocalJointPins());
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-06c Joint made across a resimulation"), [this, Context]()
		{
			RunCarryByJoint(Context, TEXT("SC-GPL-06c"), EJoint::MadeAcrossResim, FLocalJointPins());
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-06d Joint destroyed across a resimulation"), [this, Context]()
		{
			RunCarryByJoint(Context, TEXT("SC-GPL-06d"), EJoint::DestroyedAcrossResim, FLocalJointPins());
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-GPL-06e Carry by a joint only the grabbing machines have"), [this, Context]()
		{
			/** Characterization: the observer has no joint and learns of the carry from the replicated states alone: its first simulation has the body up to 120 cm off and it resimulates 12 times in 75 frames. */
			RunCarryByJoint(Context, TEXT("SC-GPL-06e"), EJoint::GrabbingMachinesOnly, FLocalJointPins{ 120.4, 12 });
		}, ENetPhysHostCapability::Pawn);
	});
}

double FNetPhysScenarioGameplayCarrySpec::MeasureCarryOffCm(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, UE::NetPhysics::Tests::FNetPhysBodyId Prop, const FVector& Offset, int32 FromServerFrame, int32 ToServerFrame, int32& OutNumFrames) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	double MaxOffCm = 0.0;
	OutNumFrames = 0;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow PawnRow;
		FNetPhysStateRow PropRow;
		if (Recorder.FindState(WorldIndex, Pawn.Index, ServerFrame, ENetPhysPass::First, PawnRow) && Recorder.FindState(WorldIndex, Prop.Index, ServerFrame, ENetPhysPass::First, PropRow))
		{
			++OutNumFrames;
			MaxOffCm = FMath::Max(MaxOffCm, FVector::Dist(PropRow.Position, PawnRow.Position + Offset));
		}
	}
	return MaxOffCm;
}

double FNetPhysScenarioGameplayCarrySpec::MeasureReplayDifferenceCm(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 Pass, const UE::NetPhysics::Tests::FNetPhysResimRow& Resim) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	double MaxCm = 0.0;
	for (int32 ServerFrame = Resim.StartServerFrame; ServerFrame < Resim.StartServerFrame + Resim.NumSteps; ++ServerFrame)
	{
		FNetPhysStateRow ForwardRow;
		FNetPhysStateRow ReplayRow;
		if (Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame, 0, ForwardRow) && Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame, Pass, ReplayRow))
		{
			MaxCm = FMath::Max(MaxCm, FVector::Dist(ForwardRow.Position, ReplayRow.Position));
		}
	}
	return MaxCm;
}

void FNetPhysScenarioGameplayCarrySpec::RunCarryInState(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Scene.SpawnPawn(FVector(0.0, 0.0, RestZ));
	/** A 50 cm box on the floor in front of the pawn; held, its centre is 95 cm above the pawn's. */
	const FNetPhysBodyId Prop = Scene.SpawnBox(FVector(120.0, 0.0, 26.0), 20.0f, FVector(25.0));
	if (!Scene.Finish())
	{
		return;
	}
	const FVector HoldOffset(0.0, 0.0, 95.0);
	const FVector ThrowVelocity(500.0, 0.0, 300.0);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		/** The owner's actions and the server's carry other tags; an accepted proposal is applied with the owner's payload, so both tags have the effect. */
		for (const int32 Tag : { GrabTag, ServerGrabTag })
		{
			FNetPhysActionEffect Grab;
			Grab.Tag = Tag;
			Grab.Kind = ENetPhysActionEffect::Grab;
			Grab.BodyIndices.Add(Prop.Index);
			Grab.Offset = HoldOffset;
			Host.SetPawnActionEffect(Pawn, WorldIndex, Grab);
		}
		for (const int32 Tag : { ThrowTag, ServerThrowTag })
		{
			FNetPhysActionEffect Throw;
			Throw.Tag = Tag;
			Throw.Kind = ENetPhysActionEffect::Throw;
			Throw.Velocity = ThrowVelocity;
			Host.SetPawnActionEffect(Pawn, WorldIndex, Throw);
		}
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Prop, TEXT("Prop"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysStateRow PawnRestRow;
	FindLatestState(Recorder, ServerWorld, Pawn, PawnRestRow);

	/** Grab and throw are proposals of the owner that the server's simulation makes too; being carried is state of the pawn, restored by a rewind. */
	Scenario.BeginPhase(TEXT("grab"));
	const int32 GrabFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, GrabTag));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ActRows::ProducedBySimulation(ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, ServerGrabTag), GrabFrame));
	Scenario.Tick(15);
	Scenario.BeginPhase(TEXT("carry"));
	Host.SetPawnMoveInput(Pawn, FVector2D(0.6, 0.0));
	Scenario.Tick(60);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("throw"));
	const int32 ThrowFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, ThrowTag));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ActRows::ProducedBySimulation(ActRows::MakeRequest(ActRows::EStyle::ProposedAutonomousOnly, ServerThrowTag), ThrowFrame));
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Scenario.EndPhase();

	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog OwnerLog = Host.GetPawnActionLog(Pawn, OwnerWorld);
	ActRows::LogRows(Fixture, Pawn, StartFrame);
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Prop.Index);
	const int32 NumServerGrabs = ActRows::Count(ServerLog.Applied, GrabTag, 0, GrabFrame) + ActRows::Count(ServerLog.Applied, ServerGrabTag, 0, GrabFrame);
	const int32 NumServerThrows = ActRows::Count(ServerLog.Applied, ThrowTag, 0, ThrowFrame) + ActRows::Count(ServerLog.Applied, ServerThrowTag, 0, ThrowFrame);
	int32 NumServerCarryFrames = 0;
	const double ServerCarryOffCm = MeasureCarryOffCm(ServerWorld, Pawn, Prop, HoldOffset, GrabFrame + 2, ThrowFrame - 1, NumServerCarryFrames);
	FNetPhysStateRow PawnThrowRow;
	const bool bPawnThrowRow = Recorder.FindState(ServerWorld, Pawn.Index, ThrowFrame, ENetPhysPass::Last, PawnThrowRow);
	const double ServerPawnTravelCm = bPawnThrowRow ? FVector::Dist2D(PawnThrowRow.Position, PawnRestRow.Position) : 0.0;
	const double ServerThrownCm = MeasureMaxDistanceFrom(Recorder, ServerWorld, Prop, PawnThrowRow.Position + HoldOffset, ThrowFrame, LastFrame, ENetPhysPass::Last);
	LogValue(TEXT("GrabFrame"), GrabFrame - StartFrame);
	LogValue(TEXT("ThrowFrame"), ThrowFrame - StartFrame);
	LogValue(TEXT("ServerCarryOffCm"), ServerCarryOffCm);
	LogValue(TEXT("ServerPawnTravelCm"), ServerPawnTravelCm);
	LogValue(TEXT("ServerThrownCm"), ServerThrownCm);
	LogValue(TEXT("OwnerResims"), Scene.NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResims"), Scene.NumResims(ObserverWorld));
	if (!Scene.Check(TEXT("Script"), NumServerGrabs == 1 && NumServerThrows == 1 && NumServerCarryFrames >= 80 && ServerCarryOffCm <= 5.0 && ServerPawnTravelCm >= 100.0 && ServerThrownCm >= 150.0,
		FString::Printf(TEXT("the server applied %d grabs on script frame %d and %d throws on script frame %d; between them, over %d frames, its body was at most %.2f cm from its place above the pawn, which travelled %.1f cm, and the throw took the body %.1f cm away (one grab, one throw, 80 frames or more within 5 cm, 100 cm and 150 cm or more expected)"),
			NumServerGrabs, GrabFrame - StartFrame, NumServerThrows, ThrowFrame - StartFrame, NumServerCarryFrames, ServerCarryOffCm, ServerPawnTravelCm, ServerThrownCm)))
	{
		return;
	}

	int32 NumOwnerCarryFrames = 0;
	const double OwnerCarryOffCm = MeasureCarryOffCm(OwnerWorld, Pawn, Prop, HoldOffset, GrabFrame + 2, ThrowFrame - 1, NumOwnerCarryFrames);
	LogValue(TEXT("OwnerCarryOffCm"), OwnerCarryOffCm);
	Scene.Check(TEXT("1"), NumOwnerCarryFrames >= 80 && OwnerCarryOffCm <= 5.0,
		FString::Printf(TEXT("in the owner's first simulation of the %d frames from two after its grab to its throw the body is at most %.2f cm from its place above the pawn (80 frames or more within 5 cm expected: the carried body follows without waiting for the server)"), NumOwnerCarryFrames, OwnerCarryOffCm));

	const FApplies OwnerThrows = CountApplies(OwnerLog.Applied, ThrowTag, ThrowFrame);
	FVector OwnerGain = FVector::ZeroVector;
	FVector ServerGain = FVector::ZeroVector;
	const bool bGains = MeasureVelocityGain(Recorder, OwnerWorld, Prop, ThrowFrame, ENetPhysPass::First, OwnerGain) && MeasureVelocityGain(Recorder, ServerWorld, Prop, ThrowFrame, ENetPhysPass::Last, ServerGain);
	LogValue(TEXT("OwnerThrowGain"), OwnerGain.Size());
	LogValue(TEXT("ServerThrowGain"), ServerGain.Size());
	Scene.Check(TEXT("2"), OwnerThrows.NumForward == 1 && OwnerThrows.IsOnceOnFrame() && bGains && ServerGain.Size() >= 400.0 && FVector::Dist(OwnerGain, ServerGain) <= 5.0,
		FString::Printf(TEXT("the owner applied the throw: %s; the step of script frame %d gave the body %.1f cm/s in the owner's first simulation and %.1f cm/s on the server (one throw on that frame on both, 400 cm/s or more and the two within 5 cm/s expected)"),
			*DescribeApplies(OwnerThrows, StartFrame), ThrowFrame - StartFrame, OwnerGain.Size(), ServerGain.Size()));
	Scenario.CheckConverged(*Scene.Id(TEXT("3")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, StartFrame);
}

void FNetPhysScenarioGameplayCarrySpec::RunCarryByJoint(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EJoint Joint, const FLocalJointPins& Pins)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Scene.SpawnPawn(FVector(0.0, 0.0, RestZ));
	/** A 50 cm box on the floor beside the pawn's way: the pawn passes it 35 cm away and takes it along from the frame the joint is made on. */
	const FVector PropRest(150.0, 110.0, 26.0);
	const FNetPhysBodyId Prop = Scene.SpawnBox(PropRest, 20.0f, FVector(25.0));
	if (!Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Prop, TEXT("Prop"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const bool bObserverHasJoint = Joint != EJoint::GrabbingMachinesOnly;

	/** The game code of every machine that grabs makes the joint on its game thread before the step of one server frame, and destroys it before the step of another. */
	Scenario.BeginPhase(TEXT("press"));
	const int32 DriveFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 MakeFrame = DriveFrame + 22;
	const int32 DestroyFrame = MakeFrame + 60;
	Host.SetPawnMoveInput(Pawn, FVector2D(0.6, 0.0));
	Scene.AtInEveryWorld(MakeFrame, [this, Pawn, Prop, PropRest, bObserverHasJoint](int32 WorldIndex)
	{
		if (WorldIndex != ObserverWorld || bObserverHasJoint)
		{
			FNetPhysJointParams JointParams;
			JointParams.Body = Prop;
			JointParams.OtherBody = Pawn;
			JointParams.Location = PropRest;
			Fixture.GetHost().AddJoint(WorldIndex, JointParams);
		}
	});
	Scene.AtInEveryWorld(DestroyFrame, [this](int32 WorldIndex)
	{
		Fixture.GetHost().RemoveJoint(WorldIndex, 0);
	});
	/** The resimulation a case asks the owner for starts three frames before the frame of the joint and is asked for three frames after it. */
	const int32 AcrossFrame = Joint == EJoint::MadeAcrossResim ? MakeFrame : DestroyFrame;
	if (Joint == EJoint::MadeAcrossResim || Joint == EJoint::DestroyedAcrossResim)
	{
		Scene.At(OwnerWorld, AcrossFrame + 3, [this, Prop]()
		{
			Fixture.RequestResim(Prop, OwnerClient, 6);
		});
		/** A second one in the middle of the carry, where the joint neither comes nor goes: what the measure reads of a resimulation that has nothing to get wrong. */
		Scene.At(OwnerWorld, MakeFrame + 33, [this, Prop]()
		{
			Fixture.RequestResim(Prop, OwnerClient, 6);
		});
	}
	Scene.Tick(Scenario, 30);
	Scenario.BeginPhase(TEXT("steady"));
	Scene.Tick(Scenario, 45);
	const int32 NumObserverResimsInCarry = Scene.NumResims(ObserverWorld);
	Scenario.BeginPhase(TEXT("release"));
	Scene.Tick(Scenario, 30);
	Scenario.BeginPhase(TEXT("tail"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Scene.Tick(Scenario, 90);
	Scenario.EndPhase();

	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Prop.Index);
	FNetPhysStateRow ServerPropAtDestroy;
	FNetPhysStateRow ServerPropAtEnd;
	FNetPhysStateRow ServerPawnAtEnd;
	const bool bRows = Recorder.FindState(ServerWorld, Prop.Index, DestroyFrame, ENetPhysPass::Last, ServerPropAtDestroy) && FindLatestState(Recorder, ServerWorld, Prop, ServerPropAtEnd) && FindLatestState(Recorder, ServerWorld, Pawn, ServerPawnAtEnd);
	const double ServerDraggedCm = FVector::Dist2D(ServerPropAtDestroy.Position, PropRest);
	const double ServerLeftBehindCm = FVector::Dist2D(ServerPawnAtEnd.Position, ServerPropAtEnd.Position);
	const int32 NumServerJointsBroken = Host.IsJointBroken(ServerWorld, 0) ? 1 : 0;
	LogValue(TEXT("MakeFrame"), MakeFrame - StartFrame);
	LogValue(TEXT("DestroyFrame"), DestroyFrame - StartFrame);
	LogValue(TEXT("ServerDraggedCm"), ServerDraggedCm);
	LogValue(TEXT("ServerLeftBehindCm"), ServerLeftBehindCm);
	LogValue(TEXT("ActionsRunLate"), Scene.GetNumActionsRunLate());
	LogValue(TEXT("OwnerResims"), Scene.NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResims"), Scene.NumResims(ObserverWorld));
	if (!Scene.Check(TEXT("Script"), bRows && Scene.GetNumActionsRunLate() == 0 && NumServerJointsBroken == 0 && ServerDraggedCm >= 100.0 && ServerLeftBehindCm >= 150.0,
		FString::Printf(TEXT("the joint was made on script frame %d and destroyed on script frame %d, %d of the game code calls late; by then the server's pawn had dragged the body %.1f cm, and at the end the body is %.1f cm from the pawn that drove on (no late call, 100 cm or more and 150 cm or more expected)"),
			MakeFrame - StartFrame, DestroyFrame - StartFrame, Scene.GetNumActionsRunLate(), ServerDraggedCm, ServerLeftBehindCm)))
	{
		return;
	}

	if (Joint == EJoint::MadeAcrossResim || Joint == EJoint::DestroyedAcrossResim)
	{
		/** The resimulation the game code asked for starts three frames before the frame of the joint; the forward rows of the frames it replayed against its own rows. */
		const int32 FirstResim = Scene.GetFirstResim(OwnerWorld);
		int32 ResimIndex = INDEX_NONE;
		for (int32 Index = FirstResim; Index < Recorder.NumResims(OwnerWorld) && ResimIndex == INDEX_NONE; ++Index)
		{
			const FNetPhysResimRow Candidate = Recorder.GetResim(OwnerWorld, Index);
			ResimIndex = (Candidate.StartServerFrame == AcrossFrame - 3 && Candidate.StartServerFrame + Candidate.NumSteps > AcrossFrame) ? Index : INDEX_NONE;
		}
		const FNetPhysResimRow Resim = ResimIndex != INDEX_NONE ? Recorder.GetResim(OwnerWorld, ResimIndex) : FNetPhysResimRow();
		const double PropDifferenceCm = ResimIndex != INDEX_NONE ? MeasureReplayDifferenceCm(OwnerWorld, Prop, ResimIndex + 1, Resim) : -1.0;
		const double PawnDifferenceCm = ResimIndex != INDEX_NONE ? MeasureReplayDifferenceCm(OwnerWorld, Pawn, ResimIndex + 1, Resim) : -1.0;
		LogValue(TEXT("ResimStartFrame"), Resim.StartServerFrame - StartFrame);
		LogValue(TEXT("ResimSteps"), Resim.NumSteps);
		LogValue(TEXT("ReplayPropDifferenceCm"), PropDifferenceCm);
		LogValue(TEXT("ReplayPawnDifferenceCm"), PawnDifferenceCm);
		int32 MidResimIndex = INDEX_NONE;
		for (int32 Index = Scene.GetFirstResim(OwnerWorld); Index < Recorder.NumResims(OwnerWorld) && MidResimIndex == INDEX_NONE; ++Index)
		{
			const FNetPhysResimRow Candidate = Recorder.GetResim(OwnerWorld, Index);
			MidResimIndex = (Candidate.StartServerFrame == MakeFrame + 27 && Candidate.StartServerFrame + Candidate.NumSteps <= DestroyFrame) ? Index : INDEX_NONE;
		}
		const FNetPhysResimRow MidResim = MidResimIndex != INDEX_NONE ? Recorder.GetResim(OwnerWorld, MidResimIndex) : FNetPhysResimRow();
		const double MidPropDifferenceCm = MidResimIndex != INDEX_NONE ? MeasureReplayDifferenceCm(OwnerWorld, Prop, MidResimIndex + 1, MidResim) : -1.0;
		const double MidPawnDifferenceCm = MidResimIndex != INDEX_NONE ? MeasureReplayDifferenceCm(OwnerWorld, Pawn, MidResimIndex + 1, MidResim) : -1.0;
		LogValue(TEXT("MidResimStartFrame"), MidResim.StartServerFrame - StartFrame);
		LogValue(TEXT("MidReplayPropDifferenceCm"), MidPropDifferenceCm);
		LogValue(TEXT("MidReplayPawnDifferenceCm"), MidPawnDifferenceCm);
		Scene.Check(TEXT("Steady"), MidResimIndex != INDEX_NONE && MidPropDifferenceCm <= 1.0 && MidPawnDifferenceCm <= 1.0,
			FString::Printf(TEXT("a resimulation of the script frames %d to %d, in the middle of the carry, has the body at most %.2f cm and the pawn at most %.2f cm from where the forward steps had them (1 cm at most expected: with the joint there all along a replay repeats the forward steps)"),
				MidResim.StartServerFrame - StartFrame, MidResim.StartServerFrame + MidResim.NumSteps - 1 - StartFrame, MidPropDifferenceCm, MidPawnDifferenceCm));
		if (Scene.Check(TEXT("Resim"), ResimIndex != INDEX_NONE, FString::Printf(TEXT("the owner ran a resimulation that began before script frame %d and replayed it"), AcrossFrame - StartFrame)))
		{
			Scene.Check(TEXT("1"), PropDifferenceCm <= 1.0 && PawnDifferenceCm <= 1.0,
				FString::Printf(TEXT("the resimulation of the script frames %d to %d, across the frame the joint is %s on, has the body at most %.2f cm and the pawn at most %.2f cm from where the forward steps of the same frames had them (1 cm at most expected: the joint is there in a replayed step exactly when it was in the forward step)"),
					Resim.StartServerFrame - StartFrame, Resim.StartServerFrame + Resim.NumSteps - 1 - StartFrame, Joint == EJoint::MadeAcrossResim ? TEXT("made") : TEXT("destroyed"), PropDifferenceCm, PawnDifferenceCm));
		}
		Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}

	/** Held by the joint, the body keeps its distance to the pawn: what the owner first simulated of the carry, with no wait for the server. */
	double MinDistanceCm = TNumericLimits<double>::Max();
	double MaxDistanceCm = 0.0;
	int32 NumCarryFrames = 0;
	for (int32 ServerFrame = MakeFrame + 1; ServerFrame <= DestroyFrame; ++ServerFrame)
	{
		FNetPhysStateRow PawnRow;
		FNetPhysStateRow PropRow;
		if (Recorder.FindState(OwnerWorld, Pawn.Index, ServerFrame, ENetPhysPass::First, PawnRow) && Recorder.FindState(OwnerWorld, Prop.Index, ServerFrame, ENetPhysPass::First, PropRow))
		{
			++NumCarryFrames;
			MinDistanceCm = FMath::Min(MinDistanceCm, FVector::Dist(PawnRow.Position, PropRow.Position));
			MaxDistanceCm = FMath::Max(MaxDistanceCm, FVector::Dist(PawnRow.Position, PropRow.Position));
		}
	}
	const double OwnerStretchCm = NumCarryFrames > 0 ? MaxDistanceCm - MinDistanceCm : -1.0;
	LogValue(TEXT("OwnerJointStretchCm"), OwnerStretchCm);
	Scene.Check(TEXT("1"), NumCarryFrames >= 55 && OwnerStretchCm <= 5.0,
		FString::Printf(TEXT("in the owner's first simulation of the %d frames the joint held, the distance between pawn and body changed by %.2f cm (55 frames or more and 5 cm at most expected: the carried body follows without waiting for the server)"), NumCarryFrames, OwnerStretchCm));

	if (Joint == EJoint::GrabbingMachinesOnly)
	{
		/** Characterization: a machine without the joint simulates the body at rest and is corrected by every state it gets. */
		const double ObserverBeliefErrorCm = MeasureErrorToServer(Recorder, ObserverWorld, Prop, MakeFrame, DestroyFrame, ENetPhysPass::First);
		LogValue(TEXT("ObserverBeliefErrorCm"), ObserverBeliefErrorCm);
		LogValue(TEXT("ObserverResimsInCarry"), NumObserverResimsInCarry);
		Scene.Check(TEXT("Char1"), ObserverBeliefErrorCm >= Pins.ObserverBeliefErrorCm / 1.5 && ObserverBeliefErrorCm <= Pins.ObserverBeliefErrorCm * 1.5,
			FString::Printf(TEXT("while the joint held, the observer's first simulation had the body up to %.2f cm from the server's (pinned at %.1f cm, within a factor of 1.5)"), ObserverBeliefErrorCm, Pins.ObserverBeliefErrorCm));
		Scene.Check(TEXT("Char2"), NumObserverResimsInCarry >= FMath::CeilToInt32(Pins.NumObserverResims / 1.5) && NumObserverResimsInCarry <= FMath::FloorToInt32(Pins.NumObserverResims * 1.5),
			FString::Printf(TEXT("the observer resimulated %d times in the 75 frames from the pawn's start to 23 frames before the joint was destroyed (pinned at %d, within a factor of 1.5)"), NumObserverResimsInCarry, Pins.NumObserverResims));
	}
	Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
