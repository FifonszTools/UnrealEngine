// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysScenarioGameplayStand.h"
#include "NetPhysScenarioParity.h"
#include "NetPhysTestPlatformTypes.h"
#include "NetPhysTestSafeTypes.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Gameplay, devices that are synced by the server frame: a kinematic platform that is a function of the frame and an impulse device whose execute frame the server replicates. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayDevicesSpec, "Scenario.Gameplay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float YawDegreesPerSecond);

	/** What a late impulse device measured in its first clean run: how many frames after the execute frame each client ran the command, and how often each client resimulated. */
	struct FLatePins
	{
		int32 OwnerFramesLate = 0;
		int32 ObserverFramesLate = 0;
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
	};
	/** The server names an execute frame LeadFrames ahead; bExpectLate: the lead is shorter than the way to the clients, and what they then do is pinned. */
	void RunImpulseDevice(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 LeadFrames, bool bExpectLate, const FLatePins& Pins);
	/** The runs of one command in one world: how many, how many of them in a resimulation, and the frame of the first. */
	void CountCommandRuns(int32 WorldIndex, int32 CommandIndex, int32& OutNumRuns, int32& OutNumResimRuns, int32& OutFirstFrame);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioGameplayDevicesSpec)

void FNetPhysScenarioGameplayDevicesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-GPL-02a Kinematic platform that travels as a function of the server frame"), [this, Context]()
		{
			RunPlatform(Context, TEXT("SC-GPL-02a"), 0.0f);
		}, ENetPhysHostCapability::Body);

		if (ScenarioParity::IsComparedDriver(Context))
		{
			Case(TEXT("SC-PAR-01c Kinematic platform that travels as a function of the server frame and the server trajectory is the one under Stock"), [this, Context]()
			{
				{
					/** The scene's own checks belong to the scene's case under each driver; here only the server's rows are compared. */
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunPlatform(ScenarioParity::MakeReferenceContext(Context), TEXT("SC-GPL-02a"), 0.0f);
				}
				const TArray<FNetPhysScenarioTrajectoryRow> Reference = ScenarioParity::ReadServerRows(Fixture);
				Fixture.TearDown();
				{
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunPlatform(Context, TEXT("SC-GPL-02a"), 0.0f);
				}
				const ScenarioParity::FParity Parity = ScenarioParity::CheckSameServerRows(*this, TEXT("SC-PAR-01c"), Context.Driver, Reference, ScenarioParity::ReadServerRows(Fixture));
				LogValue(TEXT("ParityRowsCompared"), Parity.Best.NumRowsCompared);
				LogValue(TEXT("ParityFrameShift"), Parity.Best.FrameShift);
				LogValue(TEXT("ParityMaxDistanceCm"), Parity.Best.MaxDistanceCm);
				LogValue(TEXT("ParityMaxDistanceUnshiftedCm"), Parity.Unshifted.MaxDistanceCm);
			}, ENetPhysHostCapability::Body);
		}

		Case(TEXT("SC-GPL-02b Kinematic platform that travels and turns as a function of the server frame"), [this, Context]()
		{
			RunPlatform(Context, TEXT("SC-GPL-02b"), 45.0f);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-09a Impulse device whose execute frame is ahead of every client"), [this, Context]()
		{
			RunImpulseDevice(Context, TEXT("SC-GPL-09a"), 15, /*bExpectLate*/ false, FLatePins());
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SC-GPL-09b Impulse device whose execute frame reaches the clients late"), [this, Context]()
		{
			/** Characterization: with the 200 ms lead of the game's devices at 100 ms of lag each way the clients get the frame 4 frames after they simulated it, run the launch then, and are corrected once. */
			RunImpulseDevice(Context, TEXT("SC-GPL-09b"), 6, /*bExpectLate*/ true, FLatePins{ 4, 4, 1, 1 });
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysScenarioGameplayDevicesSpec::RunPlatform(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, float YawDegreesPerSecond)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The platform swings 4 m out and back once in 4 s, from a server frame the scene reaches after its set-up; nothing of it is networked but the actor. */
	const FVector PlatformRest(0.0, 0.0, 100.0);
	const int32 MotionFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 100;
	FNetPhysPlatformParams PlatformParams;
	PlatformParams.Drive = ENetPhysPlatformDrive::ServerFrame;
	PlatformParams.Location = PlatformRest;
	PlatformParams.Travel = FVector(400.0, 0.0, 0.0);
	PlatformParams.TravelPeriodSeconds = 4.0f;
	PlatformParams.NumPeriods = 1;
	PlatformParams.YawDegreesPerSecond = YawDegreesPerSecond;
	PlatformParams.StartServerFrame = MotionFrame;
	const FNetPhysBodyId Platform = Host.SpawnPlatform(PlatformParams);
	/** A box rides the platform: the body whose correction makes a client resimulate the platform's steps. */
	const FNetPhysBodyId Rider = Scene.SpawnBox(PlatformRest + FVector(0.0, 0.0, 25.0 + RestZ), 50.0f);
	if (!Scene.Check(TEXT("Spawn"), Platform.IsValid() && Rider.IsValid(), TEXT("the host spawned the platform and its rider")) || !Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Platform, TEXT("Platform"));
	Scenario.Track(Rider, TEXT("Rider"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	Scenario.BeginPhase(TEXT("rest"));
	const bool bReachedMotion = StartFrame <= MotionFrame - 5 && Scene.TickUntilUpcoming(Scenario, ServerWorld, MotionFrame);
	Scenario.BeginPhase(TEXT("travel"));
	Scene.Tick(Scenario, 40);
	/** A third of the way through the swing the owner alone has the rider 60 cm to the side: the server's state corrects it with a resimulation. */
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Rider, OwnerClient, FVector(0.0, 60.0, 0.0));
	Scenario.BeginPhase(TEXT("correct"));
	Scene.Tick(Scenario, 80);
	Scenario.BeginPhase(TEXT("tail"));
	Scene.Tick(Scenario, 90);
	Scenario.EndPhase();

	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Platform.Index);
	const double ServerTravelCm = MeasureMaxDistanceFrom(Recorder, ServerWorld, Platform, PlatformRest, StartFrame, LastFrame, ENetPhysPass::Last);
	const int32 NumOwnerResims = Scene.NumResims(OwnerWorld);
	const int32 NumObserverResims = Scene.NumResims(ObserverWorld);
	LogValue(TEXT("MotionFrame"), MotionFrame - StartFrame);
	LogValue(TEXT("DisplaceFrame"), DisplaceFrame - StartFrame);
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	if (!Scene.Check(TEXT("Script"), bReachedMotion && ServerTravelCm >= 390.0 && NumOwnerResims >= 1,
		FString::Printf(TEXT("the scene was set up %d frames before the motion began; the server's platform travelled %.1f cm and the owner resimulated %d times for its displaced rider (set up in time, 390 cm or more and at least one resimulation expected)"), MotionFrame - StartFrame, ServerTravelCm, NumOwnerResims)))
	{
		return;
	}

	/** Every step a client simulated, forward or in a resimulation, against the server's step of the same server frame. */
	const FPoseDifference OwnerAll = MeasurePoseDifference(Recorder, OwnerWorld, Platform, StartFrame, LastFrame, 0, Recorder.NumResims(OwnerWorld), PlatformRest, 50.0);
	const FPoseDifference ObserverAll = MeasurePoseDifference(Recorder, ObserverWorld, Platform, StartFrame, LastFrame, 0, Recorder.NumResims(ObserverWorld), PlatformRest, 50.0);
	LogValue(TEXT("OwnerPlatformMaxCm"), OwnerAll.MaxCm);
	LogValue(TEXT("OwnerPlatformMaxDegrees"), OwnerAll.MaxDegrees);
	LogValue(TEXT("ObserverPlatformMaxCm"), ObserverAll.MaxCm);
	LogValue(TEXT("ObserverPlatformMaxDegrees"), ObserverAll.MaxDegrees);
	Scene.Check(TEXT("1"), OwnerAll.NumRowsMoved >= 60 && ObserverAll.NumRowsMoved >= 60 && FMath::Max(OwnerAll.MaxCm, ObserverAll.MaxCm) <= 0.01 && FMath::Max(OwnerAll.MaxDegrees, ObserverAll.MaxDegrees) <= 0.01,
		FString::Printf(TEXT("over %d and %d steps, %d and %d of them with the platform away from its rest, the owner's platform is at most %.5f cm and %.5f degrees from the server's at the same server frame, the observer's %.5f cm and %.5f degrees (0.01 cm and 0.01 degrees at most expected, over 60 steps or more with the platform away from its rest)"),
			OwnerAll.NumRows, ObserverAll.NumRows, OwnerAll.NumRowsMoved, ObserverAll.NumRowsMoved, OwnerAll.MaxCm, OwnerAll.MaxDegrees, ObserverAll.MaxCm, ObserverAll.MaxDegrees));

	const FPoseDifference OwnerResim = MeasurePoseDifference(Recorder, OwnerWorld, Platform, StartFrame, LastFrame, 1, Recorder.NumResims(OwnerWorld), PlatformRest, 50.0);
	int32 NumFollowerRows = 0;
	int32 NumResimRows = 0;
	for (int32 ServerFrame = StartFrame; ServerFrame <= LastFrame; ++ServerFrame)
	{
		for (int32 Pass = 1; Pass <= Recorder.NumResims(OwnerWorld); ++Pass)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindStateInPass(OwnerWorld, Platform.Index, ServerFrame, Pass, Row))
			{
				++NumResimRows;
				NumFollowerRows += Row.ResimType == 1 ? 1 : 0;
			}
		}
	}
	LogValue(TEXT("OwnerPlatformResimSteps"), OwnerResim.NumRows);
	LogValue(TEXT("OwnerPlatformResimStepsMoved"), OwnerResim.NumRowsMoved);
	LogValue(TEXT("OwnerPlatformResimMaxCm"), OwnerResim.MaxCm);
	LogValue(TEXT("OwnerPlatformFollowerSteps"), NumFollowerRows);
	Scene.Check(TEXT("2"), OwnerResim.NumRowsMoved >= 5 && OwnerResim.MaxCm <= 0.01 && OwnerResim.MaxDegrees <= 0.01,
		FString::Printf(TEXT("in %d resimulated steps of the owner, %d of them with the platform away from its rest, its platform is at most %.5f cm and %.5f degrees from the server's at the same server frame (0.01 at most expected over 5 such steps or more); the platform was a resimulation follower in %d of %d resimulated steps"),
			OwnerResim.NumRows, OwnerResim.NumRowsMoved, OwnerResim.MaxCm, OwnerResim.MaxDegrees, NumFollowerRows, NumResimRows));
	Scene.Check(TEXT("3"), NumObserverResims == 0, FString::Printf(TEXT("the observer, whose rider nothing displaced, resimulated %d times while the platform carried the rider (none expected: the platform causes no correction)"), NumObserverResims));
	Scenario.CheckConverged(*Scene.Id(TEXT("4")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioGameplayDevicesSpec::CountCommandRuns(int32 WorldIndex, int32 CommandIndex, int32& OutNumRuns, int32& OutNumResimRuns, int32& OutFirstFrame)
{
	using namespace UE::NetPhysics::Tests;

	OutNumRuns = 0;
	OutNumResimRuns = 0;
	OutFirstFrame = INDEX_NONE;
	const TArray<FNetPhysBodyCommandRun> Runs = Fixture.GetHost().GetBodyCommandRuns(WorldIndex);
	for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
	{
		if (Runs[RunIndex].CommandIndex == CommandIndex)
		{
			OutFirstFrame = OutNumRuns == 0 ? Runs[RunIndex].ServerFrame : OutFirstFrame;
			++OutNumRuns;
			OutNumResimRuns += Runs[RunIndex].bIsResim ? 1 : 0;
		}
	}
}

void FNetPhysScenarioGameplayDevicesSpec::RunImpulseDevice(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, int32 LeadFrames, bool bExpectLate, const FLatePins& Pins)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::GameplayStand;

	FGameplayScene Scene(*this, CaseId);
	if (!Scene.SetUp(MakeFixtureOptions(Context), /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.PrepareBodyCommands();
	const FNetPhysBodyId Box = Scene.SpawnBox(FVector(0.0, 0.0, RestZ), 50.0f);
	if (!Scene.Finish())
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Box, TEXT("Box"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The device is game code of the server: it names the frame LeadFrames ahead of its own, replicates it as a property, and every machine schedules the launch as a solver command on that frame. */
	Scenario.BeginPhase(TEXT("press"));
	const int32 ExecuteFrame = StartFrame + LeadFrames;
	const double LaunchSpeed = 300.0;
	FNetPhysBodyCommand Command;
	Command.ServerFrame = ExecuteFrame;
	Command.VelocityChange = FVector(LaunchSpeed, 0.0, 0.0);
	Command.Transport = ENetPhysCommandTransport::ReplicatedProperty;
	const int32 CommandIndex = Host.SendBodyCommand(Box, Command);
	Scenario.Tick(30);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Scenario.EndPhase();

	int32 NumRuns[3] = { 0, 0, 0 };
	int32 NumResimRuns[3] = { 0, 0, 0 };
	int32 RunFrames[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	bool bOnceForward = CommandIndex != INDEX_NONE && Fixture.NumWorlds() == 3;
	for (int32 WorldIndex = 0; WorldIndex < FMath::Min(Fixture.NumWorlds(), 3); ++WorldIndex)
	{
		CountCommandRuns(WorldIndex, CommandIndex, NumRuns[WorldIndex], NumResimRuns[WorldIndex], RunFrames[WorldIndex]);
		bOnceForward &= NumRuns[WorldIndex] == 1 && NumResimRuns[WorldIndex] == 0;
		LogValue(*FString::Printf(TEXT("World%d.Runs"), WorldIndex), NumRuns[WorldIndex]);
		LogValue(*FString::Printf(TEXT("World%d.ResimRuns"), WorldIndex), NumResimRuns[WorldIndex]);
		LogValue(*FString::Printf(TEXT("World%d.RunFrame"), WorldIndex), RunFrames[WorldIndex] - StartFrame);
	}
	const int32 NumOwnerResims = Scene.NumResims(OwnerWorld);
	const int32 NumObserverResims = Scene.NumResims(ObserverWorld);
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Box.Index);
	FVector ServerGain = FVector::ZeroVector;
	const bool bServerGain = MeasureVelocityGain(Recorder, ServerWorld, Box, ExecuteFrame, ENetPhysPass::Last, ServerGain);
	LogValue(TEXT("ExecuteFrame"), ExecuteFrame - StartFrame);
	LogValue(TEXT("ServerGain"), ServerGain.X);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerFirstBeliefErrorCm"), MeasureErrorToServer(Recorder, OwnerWorld, Box, StartFrame, LastFrame, ENetPhysPass::First));
	LogValue(TEXT("ObserverFirstBeliefErrorCm"), MeasureErrorToServer(Recorder, ObserverWorld, Box, StartFrame, LastFrame, ENetPhysPass::First));
	const FString RunText = FString::Printf(TEXT("the server ran the command %d times, first on script frame %d, the owner %d times, first on %d, the observer %d times, first on %d; %d, %d and %d of the runs in a resimulation"),
		NumRuns[0], RunFrames[0] - StartFrame, NumRuns[1], RunFrames[1] - StartFrame, NumRuns[2], RunFrames[2] - StartFrame, NumResimRuns[0], NumResimRuns[1], NumResimRuns[2]);
	if (!Scene.Check(TEXT("Script"), NumRuns[0] == 1 && RunFrames[0] == ExecuteFrame && bServerGain && ServerGain.X >= LaunchSpeed - 40.0 && ServerGain.X <= LaunchSpeed + 1.0,
		FString::Printf(TEXT("the execute frame is script frame %d; %s; the step gave the server's body %.1f cm/s (one run on the execute frame and %.0f cm/s expected)"), ExecuteFrame - StartFrame, *RunText, ServerGain.X, LaunchSpeed)))
	{
		return;
	}

	if (!bExpectLate)
	{
		Scene.Check(TEXT("1"), bOnceForward && RunFrames[1] == ExecuteFrame && RunFrames[2] == ExecuteFrame,
			FString::Printf(TEXT("%s (once on script frame %d on every machine, in a forward step, expected)"), *RunText, ExecuteFrame - StartFrame));
	}
	else
	{
		const int32 OwnerFramesLate = RunFrames[1] - ExecuteFrame;
		const int32 ObserverFramesLate = RunFrames[2] - ExecuteFrame;
		LogValue(TEXT("OwnerFramesLate"), OwnerFramesLate);
		LogValue(TEXT("ObserverFramesLate"), ObserverFramesLate);
		if (!Scene.Check(TEXT("Late"), NumRuns[1] >= 1 && NumRuns[2] >= 1 && OwnerFramesLate > 0 && ObserverFramesLate > 0,
			FString::Printf(TEXT("%s (a first run after script frame %d on both clients expected: the execute frame reached them late)"), *RunText, ExecuteFrame - StartFrame)))
		{
			return;
		}
		/** Characterization: a command that arrives after its frame runs once, on the client's next step, and no resimulation runs it again on its frame. */
		Scene.Check(TEXT("Char1"), bOnceForward && OwnerFramesLate == Pins.OwnerFramesLate && ObserverFramesLate == Pins.ObserverFramesLate,
			FString::Printf(TEXT("%s: %d and %d frames after the execute frame (pinned: once each, forward, %d and %d frames late)"), *RunText, OwnerFramesLate, ObserverFramesLate, Pins.OwnerFramesLate, Pins.ObserverFramesLate));
		Scene.Check(TEXT("Char2"), NumOwnerResims == Pins.NumOwnerResims && NumObserverResims == Pins.NumObserverResims,
			FString::Printf(TEXT("the owner resimulated %d times and the observer %d times for the launch they ran late (pinned: %d and %d)"), NumOwnerResims, NumObserverResims, Pins.NumOwnerResims, Pins.NumObserverResims));
	}
	Scenario.CheckConverged(*Scene.Id(TEXT("2")), ConvergedCm);
	Scene.Judge(Scenario);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
