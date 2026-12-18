// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysScenarioGameplayStand.h"
#include "NetPhysTestGameplayTypes.h"
#include "NetPhysTestPlatformTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Gameplay, game code keyed by the server frame: a force volume, a mover the server starts on a frame it replicates, and an impulse a client sends with the frame it applied it on. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayFrameSpec, "Scenario.Gameplay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	enum class EVolume : uint8
	{
		/** A volume that always pushes; the owner's first simulation misses it and the correction replays the entry. */
		Steady,
		/** A volume that pushes on 5 of every 10 frames; the owner replays the entry and a change of the volume. */
		Toggling,
		/** A volume that sweeps over a body at rest; the owner replays the entry. */
		Moving,
	};
	void RunForceVolume(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EVolume Volume);

	/** What a start that reached the clients late measured in its first clean run. */
	struct FLateStartPins
	{
		int32 OwnerFramesOff = 0;
		int32 ObserverFramesOff = 0;
		double OwnerMaxOffCm = 0.0;
		double ObserverMaxOffCm = 0.0;
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
	};
	void RunLinearMover(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 LeadFrames, bool bExpectLate, const FLateStartPins& Pins);
	/** How many frames of one client's first simulation, from FromServerFrame on, had the body more than 0.01 cm from the server's, the last such frame and the largest distance. */
	void MeasureFirstBeliefOff(int32 ClientWorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32& OutNumFrames, int32& OutLastFrame, double& OutMaxCm) const;

	/** What a hit the server got after its frame measured in its first clean run. */
	struct FLateHitPins
	{
		int32 ServerFramesLate = 0;
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
	};
	void RunWeaponHit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bExpectLate, const FLateHitPins& Pins);
	/** The runs of one impulse in one world: how many, how many of them in a resimulation, the frame of the first and the frame it was scheduled for. */
	void CountImpulseRuns(int32 WorldIndex, int32 ImpulseIndex, int32& OutNumRuns, int32& OutNumResimRuns, int32& OutFirstFrame, int32& OutNamedFrame);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayFrameSpec)

void FNetPhysScenarioGameplayFrameSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-GPL-07a Force volume a body enters only in the resimulation that corrects it"), [this, Context]()
		{
			RunForceVolume(Context, TEXT("SC-GPL-07a"), EVolume::Steady);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-07b Force volume that toggles, entered across a resimulation"), [this, Context]()
		{
			RunForceVolume(Context, TEXT("SC-GPL-07b"), EVolume::Toggling);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-07c Force volume that moves over a body, across a resimulation"), [this, Context]()
		{
			RunForceVolume(Context, TEXT("SC-GPL-07c"), EVolume::Moving);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-10a Linear mover started on a replicated frame ahead of every client"), [this, Context]()
		{
			RunLinearMover(Context, TEXT("SC-GPL-10a"), 20, /*bExpectLate*/ false, FLateStartPins());
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-10b Linear mover whose start frame reaches the clients late"), [this, Context]()
		{
			/** Characterization: with the 300 ms lead of the game's prop mover at 100 ms of lag each way the clients get the start frame after they simulated it: one frame of the motion at rest, 0.27 cm off, and no resimulation. */
			RunLinearMover(Context, TEXT("SC-GPL-10b"), 9, /*bExpectLate*/ true, FLateStartPins{ 1, 1, 0.2741, 0.2741, 0, 0 });
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-11a Weapon hit the client sends with its server frame"), [this, Context]()
		{
			RunWeaponHit(Context, TEXT("SC-GPL-11a"), /*bExpectLate*/ false, FLateHitPins());
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-11b Weapon hit for a frame the server already passed"), [this, Context]()
		{
			/** Characterization: the client's packets are held 15 frames from the hit on, so the server gets the frame after it simulated it: it runs the push 9 frames late, and the owner is corrected twice. */
			RunWeaponHit(Context, TEXT("SC-GPL-11b"), /*bExpectLate*/ true, FLateHitPins{ 9, 2, 1 });
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysScenarioGameplayFrameSpec::RunForceVolume(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EVolume Volume)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body that floats where it is put: no gravity, no damping. */
	const bool bMoving = Volume == EVolume::Moving;
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = bMoving ? FVector(600.0, 0.0, 300.0) : FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.MassKg = 50.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Scene.Finish())
	{
		return;
	}

	/** The volume is a function of the server frame and in every world from the start, as a device of the level is; nothing of it is networked. */
	const int32 LaunchFrame = Scene.PickFutureServerFrame(10);
	const double PushAcceleration = 600.0;
	FNetPhysForceVolumeParams VolumeParams;
	VolumeParams.StartServerFrame = LaunchFrame;
	VolumeParams.HalfExtent = FVector(150.0, bMoving ? 150.0 : 200.0, 200.0);
	if (bMoving)
	{
		/** The volume swings 10 m across the body's place once in 4 s and pushes along X while the body is in it. */
		VolumeParams.Center = FVector(600.0, -500.0, 300.0);
		VolumeParams.Travel = FVector(0.0, 1000.0, 0.0);
		VolumeParams.TravelPeriodFrames = 120;
		VolumeParams.Acceleration = FVector(PushAcceleration, 0.0, 0.0);
	}
	else
	{
		/** The body is set off along X at 300 cm/s by a force every world applies on the launch frame, and crosses a volume that pushes it sideways. */
		VolumeParams.Center = FVector(600.0, 0.0, 300.0);
		VolumeParams.Acceleration = FVector(0.0, PushAcceleration, 0.0);
		VolumeParams.PeriodFrames = Volume == EVolume::Toggling ? 10 : 0;
		VolumeParams.OnFrames = Volume == EVolume::Toggling ? 5 : 0;
		FNetPhysScriptedForce Launch;
		Launch.BodyIndex = Body.Index;
		Launch.Acceleration = FVector(9000.0, 0.0, 0.0);
		Launch.StartServerFrame = LaunchFrame;
		Launch.EndServerFrame = LaunchFrame + 1;
		Fixture.GetRecorder().AddScriptedForce(Launch);
	}
	Host.AddForceVolume(VolumeParams);
	const FVector PushAxis = bMoving ? FVector::XAxisVector : FVector::YAxisVector;
	/** The frame the body is first pushed on, as the scene is laid out: 45 frames into its flight, 5 more for a volume that is off just then, or 25 into the volume's swing. */
	const int32 PlannedEntryFrame = LaunchFrame + (bMoving ? 25 : (Volume == EVolume::Toggling ? 50 : 45));

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Body, TEXT("Body"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	if (Volume == EVolume::Steady)
	{
		/** Two frames before the entry the owner alone has the body 4 m to the side, clear of the volume: its first simulation misses the volume. */
		Scene.At(OwnerWorld, PlannedEntryFrame - 2, [this, Body]()
		{
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, 400.0, 0.0));
		});
	}
	else
	{
		/** The resimulation of the toggling volume goes back to the frame the body flies in on, while the volume is off, and on through one whole period. */
		const int32 ResimDepth = Volume == EVolume::Toggling ? 16 : 8;
		Scene.At(OwnerWorld, PlannedEntryFrame + (Volume == EVolume::Toggling ? 10 : 5), [this, Body, ResimDepth]()
		{
			Fixture.RequestResim(Body, OwnerClient, ResimDepth);
		});
	}
	Scenario.BeginPhase(TEXT("press"));
	Scene.Tick(Scenario, 30);
	Scenario.BeginPhase(TEXT("steady"));
	Scene.Tick(Scenario, 60);
	Scenario.BeginPhase(TEXT("tail"));
	Scene.Tick(Scenario, 60);
	Scenario.EndPhase();

	/** A step's push shows in the row of the next frame: the volume acts in the step, after the recorder read it. */
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 EntryFrame = INDEX_NONE;
	double ServerPushTotal = 0.0;
	for (int32 ServerFrame = LaunchFrame + 2; ServerFrame < LastFrame; ++ServerFrame)
	{
		FVector Gain = FVector::ZeroVector;
		if (MeasureVelocityGain(Recorder, ServerWorld, Body, ServerFrame + 1, ENetPhysPass::Last, Gain) && FVector::DotProduct(Gain, PushAxis) > 1.0)
		{
			EntryFrame = EntryFrame == INDEX_NONE ? ServerFrame : EntryFrame;
			ServerPushTotal += FVector::DotProduct(Gain, PushAxis);
		}
	}
	int32 ResimIndex = INDEX_NONE;
	for (int32 Index = Scene.GetFirstResim(OwnerWorld); Index < Recorder.NumResims(OwnerWorld) && ResimIndex == INDEX_NONE; ++Index)
	{
		const FNetPhysResimRow Candidate = Recorder.GetResim(OwnerWorld, Index);
		ResimIndex = (EntryFrame != INDEX_NONE && Candidate.StartServerFrame <= EntryFrame && Candidate.StartServerFrame + Candidate.NumSteps > EntryFrame + 1) ? Index : INDEX_NONE;
	}
	const FNetPhysResimRow Resim = ResimIndex != INDEX_NONE ? Recorder.GetResim(OwnerWorld, ResimIndex) : FNetPhysResimRow();
	FVector OwnerFirstGain = FVector::ZeroVector;
	const bool bOwnerFirstGain = EntryFrame != INDEX_NONE && MeasureVelocityGain(Recorder, OwnerWorld, Body, EntryFrame + 1, ENetPhysPass::First, OwnerFirstGain);
	const double OwnerFirstPush = FVector::DotProduct(OwnerFirstGain, PushAxis);
	LogValue(TEXT("LaunchFrame"), LaunchFrame - StartFrame);
	LogValue(TEXT("EntryFrame"), EntryFrame - StartFrame);
	LogValue(TEXT("PlannedEntryFrame"), PlannedEntryFrame - StartFrame);
	LogValue(TEXT("ServerPushTotal"), ServerPushTotal);
	LogValue(TEXT("OwnerFirstPushOnEntry"), OwnerFirstPush);
	LogValue(TEXT("OwnerResims"), Scene.NumResims(OwnerWorld));
	LogValue(TEXT("ObserverResims"), Scene.NumResims(ObserverWorld));
	LogValue(TEXT("ResimStartFrame"), Resim.StartServerFrame - StartFrame);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	const bool bFirstPassAsPlanned = Volume == EVolume::Steady ? (bOwnerFirstGain && FMath::Abs(OwnerFirstPush) <= 0.01) : true;
	if (!Scene.Check(TEXT("Script"), EntryFrame != INDEX_NONE && ServerPushTotal >= 100.0 && ResimIndex != INDEX_NONE && Scene.GetNumActionsRunLate() == 0 && bFirstPassAsPlanned,
		FString::Printf(TEXT("the server's body is first pushed in the step of script frame %d (planned: %d) and gains %.1f cm/s from the volume in all; the owner %s a resimulation that replayed that step and the next; its first simulation of that step pushed the body by %.3f cm/s (an entry, 100 cm/s or more and such a resimulation expected%s)"),
			EntryFrame - StartFrame, PlannedEntryFrame - StartFrame, ServerPushTotal, ResimIndex != INDEX_NONE ? TEXT("ran") : TEXT("did not run"), OwnerFirstPush, Volume == EVolume::Steady ? TEXT(", and no push in the first simulation: the displaced body missed the volume") : TEXT(""))))
	{
		return;
	}

	/** Step by step through the frames the resimulation replayed from the entry on: what each step added to the body's velocity there against what the server's step of that frame added. */
	const int32 Pass = ResimIndex + 1;
	double WorstPushDifference = 0.0;
	int32 NumStepsCompared = 0;
	int32 NumStepsPushed = 0;
	int32 NumStepsNotPushed = 0;
	for (int32 ServerFrame = EntryFrame; ServerFrame < Resim.StartServerFrame + Resim.NumSteps - 1; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		FVector ServerGain = FVector::ZeroVector;
		if (Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame, Pass, Row) && Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame + 1, Pass, NextRow) && MeasureVelocityGain(Recorder, ServerWorld, Body, ServerFrame + 1, ENetPhysPass::Last, ServerGain))
		{
			++NumStepsCompared;
			const double ServerPush = FVector::DotProduct(ServerGain, PushAxis);
			NumStepsPushed += ServerPush > 1.0 ? 1 : 0;
			NumStepsNotPushed += ServerPush <= 1.0 ? 1 : 0;
			WorstPushDifference = FMath::Max(WorstPushDifference, FVector::Dist(NextRow.LinearVelocity - Row.LinearVelocity, ServerGain));
		}
	}
	LogValue(TEXT("ResimStepsCompared"), NumStepsCompared);
	LogValue(TEXT("ResimStepsPushed"), NumStepsPushed);
	LogValue(TEXT("ResimStepsNotPushed"), NumStepsNotPushed);
	LogValue(TEXT("WorstPushDifference"), WorstPushDifference);
	Scene.Check(TEXT("1"), NumStepsCompared >= 3 && NumStepsPushed >= 2 && (Volume != EVolume::Toggling || NumStepsNotPushed >= 1) && WorstPushDifference <= 0.01,
		FString::Printf(TEXT("of the %d steps the owner's resimulation replayed from the entry on, %d on which the server's volume pushed and %d on which it did not, the change of velocity is at most %.5f cm/s from the server's step of the same frame (3 steps or more, 2 or more pushed%s, and 0.01 cm/s at most expected: a body that enters on a resimulated frame gets the right force)"),
			NumStepsCompared, NumStepsPushed, NumStepsNotPushed, WorstPushDifference, Volume == EVolume::Toggling ? TEXT(", one or more with the volume off") : TEXT("")));
	const double OwnerAfterCm = MeasureErrorToServer(Recorder, OwnerWorld, Body, Resim.StartServerFrame + Resim.NumSteps, LastFrame, ENetPhysPass::First);
	LogValue(TEXT("OwnerErrorAfterResimCm"), OwnerAfterCm);
	Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioGameplayFrameSpec::MeasureFirstBeliefOff(int32 ClientWorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32& OutNumFrames, int32& OutLastFrame, double& OutMaxCm) const
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	OutNumFrames = 0;
	OutLastFrame = INDEX_NONE;
	OutMaxCm = 0.0;
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow ClientRow;
		if (Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow) && Recorder.FindState(ClientWorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, ClientRow))
		{
			const double OffCm = FVector::Dist(ServerRow.Position, ClientRow.Position);
			OutMaxCm = FMath::Max(OutMaxCm, OffCm);
			if (OffCm > 0.01)
			{
				++OutNumFrames;
				OutLastFrame = ServerFrame;
			}
		}
	}
}

void FNetPhysScenarioGameplayFrameSpec::RunLinearMover(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 LeadFrames, bool bExpectLate, const FLateStartPins& Pins)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The mover rests until the server starts it: its path is a function of the server frame from a start frame no machine has yet. */
	const FVector MoverRest(0.0, 0.0, 100.0);
	FNetPhysPlatformParams MoverParams;
	MoverParams.Drive = ENetPhysPlatformDrive::ServerFrame;
	MoverParams.Location = MoverRest;
	MoverParams.Travel = FVector(400.0, 0.0, 0.0);
	MoverParams.TravelPeriodSeconds = 4.0f;
	MoverParams.NumPeriods = 1;
	MoverParams.StartServerFrame = TNumericLimits<int32>::Max() / 2;
	const FNetPhysBodyId Mover = Host.SpawnPlatform(MoverParams);
	const FNetPhysBodyId Rider = Scene.SpawnBox(MoverRest + FVector(0.0, 0.0, 25.0 + RestZ), 50.0f);
	if (!Scene.Check(TEXT("Spawn"), Mover.IsValid() && Rider.IsValid(), TEXT("the host spawned the mover and its rider")) || !Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Mover, TEXT("Mover"));
	Scenario.Track(Rider, TEXT("Rider"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The server's game code starts the mover: it picks the frame LeadFrames ahead of its own and replicates it. */
	Scenario.BeginPhase(TEXT("press"));
	const int32 MotionFrame = StartFrame + LeadFrames;
	Host.StartPlatform(Mover, MotionFrame);
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("steady"));
	Scenario.Tick(100);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Scenario.EndPhase();

	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Mover.Index);
	const double ServerTravelCm = MeasureMaxDistanceFrom(Recorder, ServerWorld, Mover, MoverRest, StartFrame, LastFrame, ENetPhysPass::Last);
	FNetPhysStateRow ServerStartRow;
	const bool bRestsUntilStart = Recorder.FindState(ServerWorld, Mover.Index, MotionFrame, ENetPhysPass::Last, ServerStartRow) && FVector::Dist(ServerStartRow.Position, MoverRest) <= 0.01;
	int32 FramesOff[2] = { 0, 0 };
	int32 LastOffFrame[2] = { INDEX_NONE, INDEX_NONE };
	double MaxOffCm[2] = { 0.0, 0.0 };
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		MeasureFirstBeliefOff(FNetPhysFixture::GetClientWorldIndex(ClientIndex), Mover, StartFrame, FramesOff[ClientIndex], LastOffFrame[ClientIndex], MaxOffCm[ClientIndex]);
		LogValue(*FString::Printf(TEXT("Client%d.FramesOff"), ClientIndex), FramesOff[ClientIndex]);
		LogValue(*FString::Printf(TEXT("Client%d.LastOffFrame"), ClientIndex), LastOffFrame[ClientIndex] == INDEX_NONE ? -1 : LastOffFrame[ClientIndex] - MotionFrame);
		LogValue(*FString::Printf(TEXT("Client%d.MaxOffCm"), ClientIndex), MaxOffCm[ClientIndex]);
	}
	const int32 NumOwnerResims = Scene.NumResims(OwnerWorld);
	const int32 NumObserverResims = Scene.NumResims(ObserverWorld);
	LogValue(TEXT("MotionFrame"), MotionFrame - StartFrame);
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	if (!Scene.Check(TEXT("Script"), bRestsUntilStart && ServerTravelCm >= 390.0,
		FString::Printf(TEXT("the server's mover %s until script frame %d and then travelled %.1f cm (at rest until its start frame and 390 cm or more expected)"), bRestsUntilStart ? TEXT("rested") : TEXT("did not rest"), MotionFrame - StartFrame, ServerTravelCm)))
	{
		return;
	}

	if (!bExpectLate)
	{
		const FPoseDifference OwnerAll = MeasurePoseDifference(Recorder, OwnerWorld, Mover, StartFrame, LastFrame, 0, Recorder.NumResims(OwnerWorld), MoverRest, 50.0);
		const FPoseDifference ObserverAll = MeasurePoseDifference(Recorder, ObserverWorld, Mover, StartFrame, LastFrame, 0, Recorder.NumResims(ObserverWorld), MoverRest, 50.0);
		Scene.Check(TEXT("1"), OwnerAll.NumRowsMoved >= 60 && ObserverAll.NumRowsMoved >= 60 && FMath::Max(OwnerAll.MaxCm, ObserverAll.MaxCm) <= 0.01 && FMath::Max(OwnerAll.MaxDegrees, ObserverAll.MaxDegrees) <= 0.01,
			FString::Printf(TEXT("over %d and %d steps, %d and %d of them with the mover away from its rest, the owner's mover is at most %.5f cm from the server's at the same server frame and the observer's %.5f cm (0.01 cm at most expected over 60 such steps or more)"),
				OwnerAll.NumRows, ObserverAll.NumRows, OwnerAll.NumRowsMoved, ObserverAll.NumRowsMoved, OwnerAll.MaxCm, ObserverAll.MaxCm));
	}
	else
	{
		if (!Scene.Check(TEXT("Late"), FramesOff[0] > 0 && FramesOff[1] > 0,
			FString::Printf(TEXT("the first simulation of the owner had the mover off the server's on %d frames and that of the observer on %d (one or more on both expected: the start frame reached them after they simulated it)"), FramesOff[0], FramesOff[1])))
		{
			return;
		}
		/** Characterization: a client that gets the start late has simulated the first frames of the motion at rest; the mover then jumps onto its path, and nothing replays the frames it missed. */
		Scene.Check(TEXT("Char1"), FramesOff[0] == Pins.OwnerFramesOff && FramesOff[1] == Pins.ObserverFramesOff && FMath::Abs(MaxOffCm[0] - Pins.OwnerMaxOffCm) <= 0.01 && FMath::Abs(MaxOffCm[1] - Pins.ObserverMaxOffCm) <= 0.01,
			FString::Printf(TEXT("the owner first simulated %d frames with the mover off the server's, by %.3f cm at most, the observer %d frames, by %.3f cm (pinned: %d frames and %.3f cm, %d frames and %.3f cm)"),
				FramesOff[0], MaxOffCm[0], FramesOff[1], MaxOffCm[1], Pins.OwnerFramesOff, Pins.OwnerMaxOffCm, Pins.ObserverFramesOff, Pins.ObserverMaxOffCm));
		Scene.Check(TEXT("Char2"), NumOwnerResims == Pins.NumOwnerResims && NumObserverResims == Pins.NumObserverResims,
			FString::Printf(TEXT("the owner resimulated %d times and the observer %d times for the start they got late (pinned: %d and %d)"), NumOwnerResims, NumObserverResims, Pins.NumOwnerResims, Pins.NumObserverResims));
		/** From the frame after the last one a client had wrong, its mover is the function of the server frame again. */
		const int32 EqualFromFrame = FMath::Max(LastOffFrame[0], LastOffFrame[1]) + 1;
		const FPoseDifference OwnerAfter = MeasurePoseDifference(Recorder, OwnerWorld, Mover, EqualFromFrame, LastFrame, 0, Recorder.NumResims(OwnerWorld), MoverRest, 50.0);
		const FPoseDifference ObserverAfter = MeasurePoseDifference(Recorder, ObserverWorld, Mover, EqualFromFrame, LastFrame, 0, Recorder.NumResims(ObserverWorld), MoverRest, 50.0);
		Scene.Check(TEXT("1"), OwnerAfter.NumRowsMoved >= 60 && ObserverAfter.NumRowsMoved >= 60 && FMath::Max(OwnerAfter.MaxCm, ObserverAfter.MaxCm) <= 0.01,
			FString::Printf(TEXT("from %d frames after the start frame on, over %d and %d steps with the mover away from its rest, the owner's mover is at most %.5f cm from the server's and the observer's %.5f cm (0.01 cm at most expected over 60 such steps or more)"),
				EqualFromFrame - MotionFrame, OwnerAfter.NumRowsMoved, ObserverAfter.NumRowsMoved, OwnerAfter.MaxCm, ObserverAfter.MaxCm));
	}
	Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioGameplayFrameSpec::CountImpulseRuns(int32 WorldIndex, int32 ImpulseIndex, int32& OutNumRuns, int32& OutNumResimRuns, int32& OutFirstFrame, int32& OutNamedFrame)
{
	using namespace UE::NetPhysics::Tests;

	OutNumRuns = 0;
	OutNumResimRuns = 0;
	OutFirstFrame = INDEX_NONE;
	OutNamedFrame = INDEX_NONE;
	const TArray<FNetPhysClientImpulseRun> Runs = Fixture.GetHost().GetClientImpulseRuns(WorldIndex);
	for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
	{
		if (Runs[RunIndex].ImpulseIndex == ImpulseIndex)
		{
			OutFirstFrame = OutNumRuns == 0 ? Runs[RunIndex].ServerFrame : OutFirstFrame;
			OutNamedFrame = OutNumRuns == 0 ? Runs[RunIndex].NamedServerFrame : OutNamedFrame;
			++OutNumRuns;
			OutNumResimRuns += Runs[RunIndex].bIsResim ? 1 : 0;
		}
	}
}

void FNetPhysScenarioGameplayFrameSpec::RunWeaponHit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bExpectLate, const FLateHitPins& Pins)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.PrepareClientImpulses(OwnerClient);
	const FNetPhysBodyId Box = Scene.SpawnBox(FVector(200.0, 0.0, RestZ), 50.0f);
	if (!Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Box, TEXT("Box"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const double HitSpeed = 300.0;

	/** The owner's weapon hits the body: the owner applies the push on its next step and sends the server the server frame of that step by a reliable call; the server applies the push on the frame it is told. */
	Scenario.BeginPhase(TEXT("press"));
	if (bExpectLate)
	{
		Fixture.SetLagFrames(OwnerWorld, 15);
	}
	const int32 HitFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 ImpulseIndex = Host.SendClientImpulse(OwnerClient, Box, FVector(HitSpeed, 0.0, 0.0));
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(120);
	Scenario.EndPhase();

	int32 NumRuns[2] = { 0, 0 };
	int32 NumResimRuns[2] = { 0, 0 };
	int32 RunFrames[2] = { INDEX_NONE, INDEX_NONE };
	int32 NamedFrames[2] = { INDEX_NONE, INDEX_NONE };
	for (int32 WorldIndex = 0; WorldIndex < 2; ++WorldIndex)
	{
		CountImpulseRuns(WorldIndex, ImpulseIndex, NumRuns[WorldIndex], NumResimRuns[WorldIndex], RunFrames[WorldIndex], NamedFrames[WorldIndex]);
		LogValue(*FString::Printf(TEXT("World%d.Runs"), WorldIndex), NumRuns[WorldIndex]);
		LogValue(*FString::Printf(TEXT("World%d.ResimRuns"), WorldIndex), NumResimRuns[WorldIndex]);
		LogValue(*FString::Printf(TEXT("World%d.RunFrame"), WorldIndex), RunFrames[WorldIndex] - StartFrame);
	}
	FVector OwnerGain = FVector::ZeroVector;
	FVector ServerGain = FVector::ZeroVector;
	const bool bOwnerGain = MeasureVelocityGain(Recorder, OwnerWorld, Box, HitFrame, ENetPhysPass::First, OwnerGain);
	const bool bServerGain = RunFrames[ServerWorld] != INDEX_NONE && MeasureVelocityGain(Recorder, ServerWorld, Box, RunFrames[ServerWorld], ENetPhysPass::Last, ServerGain);
	const int32 NumOwnerResims = Scene.NumResims(OwnerWorld);
	const int32 NumObserverResims = Scene.NumResims(ObserverWorld);
	LogValue(TEXT("HitFrame"), HitFrame - StartFrame);
	LogValue(TEXT("OwnerGain"), OwnerGain.X);
	LogValue(TEXT("ServerGain"), ServerGain.X);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	const FString RunText = FString::Printf(TEXT("the owner hit before the step of script frame %d and ran the push %d times, first on script frame %d, which gave its body %.1f cm/s; the server ran it %d times, first on script frame %d, which gave its body %.1f cm/s; %d and %d of the runs in a resimulation"),
		HitFrame - StartFrame, NumRuns[OwnerWorld], RunFrames[OwnerWorld] - StartFrame, OwnerGain.X, NumRuns[ServerWorld], RunFrames[ServerWorld] - StartFrame, ServerGain.X, NumResimRuns[OwnerWorld], NumResimRuns[ServerWorld]);
	const bool bOwnerOnce = ImpulseIndex != INDEX_NONE && NumRuns[OwnerWorld] == 1 && NumResimRuns[OwnerWorld] == 0 && RunFrames[OwnerWorld] == HitFrame && bOwnerGain && FMath::Abs(OwnerGain.X - HitSpeed) <= 1.0;
	const bool bServerOnce = NumRuns[ServerWorld] == 1 && NumResimRuns[ServerWorld] == 0 && NamedFrames[ServerWorld] == HitFrame && bServerGain && FMath::Abs(ServerGain.X - HitSpeed) <= 1.0;
	if (!Scene.Check(TEXT("Script"), bOwnerOnce && bServerOnce, FString::Printf(TEXT("%s (one run on each, forward, the owner's on the step it hit before, the server's scheduled for that frame, and %.0f cm/s each expected)"), *RunText, HitSpeed)))
	{
		return;
	}

	if (!bExpectLate)
	{
		Scene.Check(TEXT("1"), RunFrames[ServerWorld] == HitFrame, FString::Printf(TEXT("%s (the server's run on script frame %d, the frame the client sent, expected)"), *RunText, HitFrame - StartFrame));
	}
	else
	{
		const int32 ServerFramesLate = RunFrames[ServerWorld] - HitFrame;
		LogValue(TEXT("ServerFramesLate"), ServerFramesLate);
		if (!Scene.Check(TEXT("Late"), ServerFramesLate > 0, FString::Printf(TEXT("%s (a server run after script frame %d expected: the call reached the server after it simulated the frame)"), *RunText, HitFrame - StartFrame)))
		{
			return;
		}
		/** Characterization: the server runs a push for a frame it already passed on its next step, and the owner, which applied it on the frame it named, is corrected by the server's state. */
		Scene.Check(TEXT("Char1"), ServerFramesLate == Pins.ServerFramesLate, FString::Printf(TEXT("the server ran the push %d frames after the frame the client sent (pinned: %d)"), ServerFramesLate, Pins.ServerFramesLate));
		Scene.Check(TEXT("Char2"), NumOwnerResims == Pins.NumOwnerResims && NumObserverResims == Pins.NumObserverResims,
			FString::Printf(TEXT("the owner resimulated %d times and the observer %d times (pinned: %d and %d)"), NumOwnerResims, NumObserverResims, Pins.NumOwnerResims, Pins.NumObserverResims));
	}
	Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
