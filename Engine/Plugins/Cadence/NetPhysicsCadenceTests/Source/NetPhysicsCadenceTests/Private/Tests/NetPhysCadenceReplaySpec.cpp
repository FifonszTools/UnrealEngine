// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysCadencePredictedCode.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence: predicted game-thread code that writes to physics on every simulated frame, run forward and replayed with a resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceReplaySpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** A solver command predicted code scheduled for the step of a server frame. */
	struct FScheduledCommand
	{
		int32 CommandId = INDEX_NONE;
		int32 TargetFrame = 0;
		bool bByReplayedCode = false;
	};

	/** What the predicted code of a case wrote, per world. */
	struct FCodeRun
	{
		int32 WorldIndex = 0;
		int32 ServerFrame = 0;
		bool bReplayed = false;
	};

	void RunScheduledCommand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunForceBesideInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** CAD-24 with the driver as it is; CAD-10 runs the same code with Fixed Tick's physics coupling off, the one other set-up of Cadence there is. */
	void RunImpulse(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bCoupled);
	void RunForceAndOtherImpulse(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** The owner's predicted code turns the pawn's compare-state flag on through the component's setter, on a forward frame or on a replayed one. */
	void RunSetter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bOnReplayedFrame);

	/** Sets the fixture up with a floor and one body hung above it without gravity; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpFloatingBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	/** Asks the owner for a resimulation from a server frame and ticks until it ran; false when none ran within 6 engine frames. */
	bool RunOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim);
	/** Ticks one engine frame at a time until the owner is about to simulate ServerFrame; false after 60 frames. */
	bool TickUntilOwnerUpcoming(int32 ServerFrame);
	/** The change of a body's linear velocity in one world from the step of FromFrame to the step of ToFrame, in one pass; false without both rows. */
	bool MeasureVelocityChange(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame, UE::NetPhysics::Tests::ENetPhysPass Pass, FVector& OutChange) const;

	/** Runs of the scheduled commands in the owner's world, in one pass, on the step of Frame. */
	int32 CountCommandRunsOnFrame(int32 Pass, int32 Frame) const;
	/** Runs of the scheduled commands in the owner's world on another step than the one they were scheduled for. */
	int32 CountCommandRunsOffFrame() const;
	int32 CountCommandsScheduled(bool bByReplayedCode) const;
	int32 CountCodeRuns(int32 WorldIndex, bool bReplayed) const;

	TArray<FScheduledCommand> ScheduledCommands;
	TArray<FCodeRun> CodeRuns;

	static constexpr double SameGainCmPerSecond = 0.5;
	/** For a body that slides on the floor while it is pushed: a fifth of what one step's push adds, so a push applied twice or not at all shows. */
	static constexpr double SameSlidingGainCmPerSecond = 20.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceReplaySpec)

void FNetPhysCadenceReplaySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> EveryDriver = CadenceCases::GetEveryDriver();
	ForEachHostAndDriverOf(EveryDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-23 Predicted code schedules a solver command for the step it runs for"), [this, Context]()
		{
			RunScheduledCommand(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-04 Predicted code applies a force to the pawn's body beside the pawn's input"), [this, Context]()
		{
			RunForceBesideInput(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-24 Predicted code applies an impulse to a simulated body on one frame"), [this, Context]()
		{
			RunImpulse(Context, TEXT("CAD-24"), /*bCoupled*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-16b A force from predicted code and an impulse from another path in one frame"), [this, Context]()
		{
			RunForceAndOtherImpulse(Context);
		}, ENetPhysHostCapability::Body);
	});

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachHostAndDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-05a Predicted code calls a setter of the pawn's component on a forward frame"), [this, Context]()
		{
			RunSetter(Context, TEXT("CAD-05a"), /*bOnReplayedFrame*/ false);
		}, ENetPhysHostCapability::Pawn);
	});

	const TArray<FName> FixedDriver = CadenceCases::GetFixedDriver();
	ForEachHostAndDriverOf(FixedDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-05b Predicted code calls a setter of the pawn's component on a replayed frame"), [this, Context]()
		{
			RunSetter(Context, TEXT("CAD-05b"), /*bOnReplayedFrame*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-10 A predicted impulse under Fixed Tick with the physics coupling off"), [this, Context]()
		{
			RunImpulse(Context, TEXT("CAD-10"), /*bCoupled*/ false);
		}, ENetPhysHostCapability::Body);
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysCadenceReplaySpec::SetUpFloatingBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	ScheduledCommands.Reset();
	CodeRuns.Reset();
	if (!Fixture.SetUp(*this, Options))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return FNetPhysBodyId();
	}
	if (IsCadenceDriver(Options.Driver) && !Check(TEXT("Setup.Engaged"), TickUntilEngaged(Fixture), TEXT("Cadence runs in the server world and in every client world within 300 engine frames")))
	{
		return FNetPhysBodyId();
	}
	return Fixture.TickPhysicsFrames(60) ? Body : FNetPhysBodyId();
}

bool FNetPhysCadenceReplaySpec::RunOwnerResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim)
{
	using namespace UE::NetPhysics::Tests;

	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld);
	Fixture.GetRecorder().RequestResim(CadenceCases::OwnerWorld, Body.Index, FromServerFrame);
	const bool bRan = Fixture.TickUntil([this, NumResimsBefore]() { return Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld) > NumResimsBefore; }, 6);
	OutResim = Fixture.GetRecorder().GetResim(CadenceCases::OwnerWorld, NumResimsBefore);
	return bRan;
}

bool FNetPhysCadenceReplaySpec::TickUntilOwnerUpcoming(int32 ServerFrame)
{
	return Fixture.GetUpcomingServerFrame(UE::NetPhysics::Tests::CadenceCases::OwnerWorld) >= ServerFrame
		|| Fixture.TickUntil([this, ServerFrame]() { return Fixture.GetUpcomingServerFrame(UE::NetPhysics::Tests::CadenceCases::OwnerWorld) >= ServerFrame; }, 60);
}

bool FNetPhysCadenceReplaySpec::MeasureVelocityChange(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame, UE::NetPhysics::Tests::ENetPhysPass Pass, FVector& OutChange) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysStateRow FromRow;
	FNetPhysStateRow ToRow;
	if (!Fixture.GetRecorder().FindState(WorldIndex, Body.Index, FromFrame, Pass, FromRow) || !Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ToFrame, Pass, ToRow))
	{
		return false;
	}
	OutChange = ToRow.LinearVelocity - FromRow.LinearVelocity;
	return true;
}

int32 FNetPhysCadenceReplaySpec::CountCommandRunsOnFrame(int32 Pass, int32 Frame) const
{
	using namespace UE::NetPhysics::Tests;

	int32 NumRuns = 0;
	for (int32 CommandIndex = 0; CommandIndex < ScheduledCommands.Num(); ++CommandIndex)
	{
		const TArray<FNetPhysCommandRun> Runs = Fixture.GetRecorder().GetCommandRuns(CadenceCases::OwnerWorld, ScheduledCommands[CommandIndex].CommandId);
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			NumRuns += (Runs[RunIndex].Pass == Pass && Runs[RunIndex].ServerFrame == Frame) ? 1 : 0;
		}
	}
	return NumRuns;
}

int32 FNetPhysCadenceReplaySpec::CountCommandRunsOffFrame() const
{
	using namespace UE::NetPhysics::Tests;

	int32 NumRuns = 0;
	for (int32 CommandIndex = 0; CommandIndex < ScheduledCommands.Num(); ++CommandIndex)
	{
		const TArray<FNetPhysCommandRun> Runs = Fixture.GetRecorder().GetCommandRuns(CadenceCases::OwnerWorld, ScheduledCommands[CommandIndex].CommandId);
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			NumRuns += Runs[RunIndex].ServerFrame != ScheduledCommands[CommandIndex].TargetFrame ? 1 : 0;
		}
	}
	return NumRuns;
}

int32 FNetPhysCadenceReplaySpec::CountCommandsScheduled(bool bByReplayedCode) const
{
	int32 NumCommands = 0;
	for (int32 CommandIndex = 0; CommandIndex < ScheduledCommands.Num(); ++CommandIndex)
	{
		NumCommands += ScheduledCommands[CommandIndex].bByReplayedCode == bByReplayedCode ? 1 : 0;
	}
	return NumCommands;
}

int32 FNetPhysCadenceReplaySpec::CountCodeRuns(int32 WorldIndex, bool bReplayed) const
{
	int32 NumRuns = 0;
	for (int32 RunIndex = 0; RunIndex < CodeRuns.Num(); ++RunIndex)
	{
		NumRuns += (CodeRuns[RunIndex].WorldIndex == WorldIndex && CodeRuns[RunIndex].bReplayed == bReplayed) ? 1 : 0;
	}
	return NumRuns;
}

void FNetPhysCadenceReplaySpec::RunScheduledCommand(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Body = SetUpFloatingBody(MakeFixtureOptions(Context));
	if (!Body.IsValid())
	{
		return;
	}

	/** On six frames the owner's predicted code schedules one solver command for the step of the frame it runs for, forward and replayed alike. */
	const int32 FirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	const int32 LastFrame = FirstFrame + 5;
	const int32 NumWindowFrames = LastFrame - FirstFrame + 1;
	FNetPhysPredictedCode OwnerCode;
	OwnerCode.Start(Fixture.GetWorld(OwnerWorld), [this, FirstFrame, LastFrame](int32 ServerFrame, bool bReplayed)
	{
		if (ServerFrame >= FirstFrame && ServerFrame <= LastFrame)
		{
			FScheduledCommand Command;
			Command.CommandId = Fixture.GetRecorder().AddScheduledCommand(CadenceCases::OwnerWorld, ServerFrame);
			Command.TargetFrame = ServerFrame;
			Command.bByReplayedCode = bReplayed;
			ScheduledCommands.Add(Command);
		}
	});
	const bool bWindowRan = TickUntilOwnerUpcoming(LastFrame + 3);
	const int32 NumPassesBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	FNetPhysResimRow Resim;
	const bool bResimRan = bWindowRan && RunOwnerResim(Body, FirstFrame - 2, Resim);
	/** Past the head, so a command a replay left for a later step has run. */
	Fixture.TickFrames(6);
	OwnerCode.Stop();

	const bool bCoversWindow = bResimRan && Resim.StartServerFrame <= FirstFrame && Resim.StartServerFrame + Resim.NumSteps > LastFrame;
	const int32 NumByForwardCode = CountCommandsScheduled(/*bByReplayedCode*/ false);
	const int32 NumByReplayedCode = CountCommandsScheduled(/*bByReplayedCode*/ true);
	LogValue(TEXT("ScheduledByForwardCode"), NumByForwardCode);
	LogValue(TEXT("ScheduledByReplayedCode"), NumByReplayedCode);
	if (!Check(TEXT("CAD-23.Script"), bCoversWindow && NumByForwardCode == NumWindowFrames,
		FString::Printf(TEXT("the forward code scheduled %d commands on the %d frames of the window, and the owner then resimulated %d steps from frame %+d, across the window"), NumByForwardCode, NumWindowFrames, Resim.NumSteps, Resim.StartServerFrame - FirstFrame)))
	{
		return;
	}

	const int32 ResimPass = NumPassesBefore + 1;
	int32 NumFramesWithOneForwardRun = 0;
	int32 NumFramesWithOneResimRun = 0;
	int32 NumResimRuns = 0;
	for (int32 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
	{
		NumFramesWithOneForwardRun += CountCommandRunsOnFrame(0, Frame) == 1 ? 1 : 0;
		NumFramesWithOneResimRun += CountCommandRunsOnFrame(ResimPass, Frame) == 1 ? 1 : 0;
		NumResimRuns += CountCommandRunsOnFrame(ResimPass, Frame);
	}
	const int32 NumRunsOffFrame = CountCommandRunsOffFrame();
	LogValue(TEXT("FramesWithOneForwardRun"), NumFramesWithOneForwardRun);
	LogValue(TEXT("FramesWithOneResimRun"), NumFramesWithOneResimRun);
	LogValue(TEXT("ResimRuns"), NumResimRuns);
	LogValue(TEXT("RunsOffFrame"), NumRunsOffFrame);
	Check(TEXT("CAD-23.1"), NumFramesWithOneForwardRun == NumWindowFrames, FString::Printf(TEXT("on %d of the %d frames of the window the forward pass ran one command on the step it was scheduled for; every frame expected"), NumFramesWithOneForwardRun, NumWindowFrames));
	Check(TEXT("CAD-23.2"), NumFramesWithOneResimRun == NumWindowFrames, FString::Printf(TEXT("on %d of the %d frames of the window the resimulation ran one command on the step (%d runs in all, with %d commands scheduled again by the replayed code); one run per frame expected"), NumFramesWithOneResimRun, NumWindowFrames, NumResimRuns, NumByReplayedCode));
	Check(TEXT("CAD-23.3"), NumRunsOffFrame == 0, FString::Printf(TEXT("%d runs of a command were on another step than the one it was scheduled for (%d commands were scheduled by replayed code); none expected"), NumRunsOffFrame, NumByReplayedCode));

	RecorderHash.Add(NumByForwardCode);
	RecorderHash.Add(NumByReplayedCode);
	RecorderHash.Add(NumFramesWithOneForwardRun);
	RecorderHash.Add(NumFramesWithOneResimRun);
	RecorderHash.Add(NumRunsOffFrame);
	RecorderHash.Add(Resim.NumSteps);
}

void FNetPhysCadenceReplaySpec::RunForceBesideInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	ScheduledCommands.Reset();
	CodeRuns.Reset();
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithChangingInput(Fixture, Pawn, 30);

	/** On six frames the predicted code of every machine pushes the pawn's body sideways with 3000 cm/s^2, 100 cm/s per step before the floor's friction, while the pawn's own input pushes it along X. */
	const FVector Acceleration(0.0, 3000.0, 0.0);
	const int32 FirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	const int32 LastFrame = FirstFrame + 5;
	FNetPhysPredictedCode Code[3];
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Start(Fixture.GetWorld(WorldIndex), [this, Pawn, WorldIndex, Acceleration, FirstFrame, LastFrame](int32 ServerFrame, bool bReplayed)
		{
			if (ServerFrame >= FirstFrame && ServerFrame <= LastFrame)
			{
				Fixture.GetHost().AddBodyForce(Pawn, WorldIndex, Acceleration);
				CodeRuns.Add(FCodeRun{ WorldIndex, ServerFrame, bReplayed });
			}
		});
	}
	for (int32 Index = 0; Index < 60 && Fixture.GetUpcomingServerFrame(OwnerWorld) < LastFrame + 3; ++Index)
	{
		TickWithChangingInput(Fixture, Pawn, 1);
	}
	const bool bWindowRan = Fixture.GetUpcomingServerFrame(OwnerWorld) >= LastFrame + 3;
	const int32 NumPassesBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	FNetPhysResimRow Resim;
	const bool bResimRan = bWindowRan && RunOwnerResim(Pawn, FirstFrame - 2, Resim);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}
	const bool bCoversWindow = bResimRan && Resim.StartServerFrame <= FirstFrame && Resim.StartServerFrame + Resim.NumSteps > LastFrame + 1;
	const int32 NumOwnerForwardRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ false);
	const int32 NumOwnerReplayedRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ true);
	LogValue(TEXT("OwnerForwardCodeRuns"), NumOwnerForwardRuns);
	LogValue(TEXT("OwnerReplayedCodeRuns"), NumOwnerReplayedRuns);
	if (!Check(TEXT("CAD-04.Script"), bCoversWindow && NumOwnerForwardRuns == 6, FString::Printf(TEXT("the owner's forward code pushed on %d frames (6 expected) and the owner then resimulated %d steps from frame %+d, across them"), NumOwnerForwardRuns, Resim.NumSteps, Resim.StartServerFrame - FirstFrame)))
	{
		return;
	}

	/** A state row is what a step starts from, so the push of a frame shows between the row of that frame and the row of the next. */
	FVector ForwardGain = FVector::ZeroVector;
	FVector ReplayedGain = FVector::ZeroVector;
	const bool bHasGains = MeasureVelocityChange(OwnerWorld, Pawn, FirstFrame, LastFrame + 1, ENetPhysPass::First, ForwardGain) && MeasureVelocityChange(OwnerWorld, Pawn, FirstFrame, LastFrame + 1, ENetPhysPass::Last, ReplayedGain);
	LogValue(TEXT("ForwardGainY"), ForwardGain.Y);
	LogValue(TEXT("ReplayedGainY"), ReplayedGain.Y);
	Check(TEXT("CAD-04.1"), bHasGains && ForwardGain.Y > 300.0 && FMath::Abs(ReplayedGain.Y - ForwardGain.Y) <= SameSlidingGainCmPerSecond,
		FString::Printf(TEXT("over the six frames the code's push gave the pawn %.3f cm/s sideways the first time and %.3f cm/s in the resimulation; more than 300 cm/s and within %.0f cm/s of each other expected: every push once per step"), ForwardGain.Y, ReplayedGain.Y, SameSlidingGainCmPerSecond));

	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 ResimPass = NumPassesBefore + 1;
	int32 NumStepsWithOneInput = 0;
	for (int32 Step = Resim.StartLocalFrame; Step < Resim.StartLocalFrame + Resim.NumSteps; ++Step)
	{
		int32 NumInputs = 0;
		for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
		{
			NumInputs += (Rows[RowIndex].Kind == ENetPhysPawnCallback::ApplyInput && Rows[RowIndex].Pass == ResimPass && Rows[RowIndex].LocalFrame == Step) ? 1 : 0;
		}
		NumStepsWithOneInput += NumInputs == 1 ? 1 : 0;
	}
	Check(TEXT("CAD-04.2"), NumStepsWithOneInput == Resim.NumSteps, FString::Printf(TEXT("%d of the %d resimulated steps applied one recorded input of the pawn; every step expected"), NumStepsWithOneInput, Resim.NumSteps));

	RecorderHash.Add(NumOwnerForwardRuns);
	RecorderHash.Add(NumOwnerReplayedRuns);
	RecorderHash.Add(NumStepsWithOneInput);
	RecorderHash.Add(ForwardGain.Y);
	RecorderHash.Add(ReplayedGain.Y);
}

void FNetPhysCadenceReplaySpec::RunImpulse(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bCoupled)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bCoupled)
	{
		Options.CVars.Add({ TEXT("cadence.CoupledPhysics"), TEXT("0") });
	}
	const FNetPhysBodyId Body = SetUpFloatingBody(Options);
	if (!Body.IsValid())
	{
		return;
	}

	/** On one frame the predicted code of every machine gives the body 100 cm/s along X. */
	const FVector Impulse(100.0, 0.0, 0.0);
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	FNetPhysPredictedCode Code[3];
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Start(Fixture.GetWorld(WorldIndex), [this, Body, WorldIndex, Impulse, Frame](int32 ServerFrame, bool bReplayed)
		{
			if (ServerFrame == Frame)
			{
				Fixture.GetHost().AddBodyImpulse(Body, WorldIndex, Impulse);
				CodeRuns.Add(FCodeRun{ WorldIndex, ServerFrame, bReplayed });
			}
		});
	}
	const bool bFrameRan = TickUntilOwnerUpcoming(Frame + 4);
	FNetPhysResimRow Resim;
	const bool bResimRan = bFrameRan && RunOwnerResim(Body, Frame - 2, Resim);
	Fixture.TickFrames(4);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}
	const int32 NumOwnerForwardRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ false);
	const int32 NumOwnerReplayedRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ true);
	LogValue(TEXT("OwnerForwardCodeRuns"), NumOwnerForwardRuns);
	LogValue(TEXT("OwnerReplayedCodeRuns"), NumOwnerReplayedRuns);
	const bool bCoversFrame = bResimRan && Resim.StartServerFrame < Frame && Resim.StartServerFrame + Resim.NumSteps > Frame + 1;
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bCoversFrame && NumOwnerForwardRuns == 1, FString::Printf(TEXT("the owner's forward code gave the impulse %d times (once expected) and the owner then resimulated %d steps from frame %+d, across its frame"), NumOwnerForwardRuns, Resim.NumSteps, Resim.StartServerFrame - Frame)))
	{
		return;
	}

	FVector ForwardGain = FVector::ZeroVector;
	FVector ReplayedGain = FVector::ZeroVector;
	const int32 HeadFrame = Resim.StartServerFrame + Resim.NumSteps;
	const bool bHasGains = MeasureVelocityChange(OwnerWorld, Body, Frame - 1, Frame + 1, ENetPhysPass::First, ForwardGain) && MeasureVelocityChange(OwnerWorld, Body, Frame - 1, HeadFrame + 2, ENetPhysPass::Last, ReplayedGain);
	LogValue(TEXT("ForwardGainX"), ForwardGain.X);
	LogValue(TEXT("GainAfterResimX"), ReplayedGain.X);
	Check(*FString::Printf(TEXT("%s.1"), CaseId), bHasGains && FMath::Abs(ForwardGain.X - Impulse.X) <= SameGainCmPerSecond, FString::Printf(TEXT("the first time the impulse gave the body %.3f cm/s; %.0f expected"), ForwardGain.X, Impulse.X));
	Check(*FString::Printf(TEXT("%s.2"), CaseId), bHasGains && FMath::Abs(ReplayedGain.X - Impulse.X) <= SameGainCmPerSecond,
		FString::Printf(TEXT("from before the impulse to two frames past the resimulation the body gained %.3f cm/s (the code ran %d times replayed); the %.0f cm/s of one impulse expected"), ReplayedGain.X, NumOwnerReplayedRuns, Impulse.X));

	RecorderHash.Add(NumOwnerForwardRuns);
	RecorderHash.Add(NumOwnerReplayedRuns);
	RecorderHash.Add(ForwardGain.X);
	RecorderHash.Add(ReplayedGain.X);
}

void FNetPhysCadenceReplaySpec::RunSetter(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bOnReplayedFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	ScheduledCommands.Reset();
	CodeRuns.Reset();
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	TickWithChangingInput(Fixture, Pawn, 30);

	const int32 SetFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	FNetPhysPredictedCode OwnerCode;
	OwnerCode.Start(Fixture.GetWorld(OwnerWorld), [this, Pawn, SetFrame, bOnReplayedFrame](int32 ServerFrame, bool bReplayed)
	{
		if (ServerFrame == SetFrame && bReplayed == bOnReplayedFrame)
		{
			Fixture.GetHost().SetPawnCompareFlags(Pawn, CadenceCases::OwnerWorld, /*bCompareInput*/ false, /*bCompareState*/ true, /*bCompareStateIncludeSimProxies*/ false);
			CodeRuns.Add(FCodeRun{ CadenceCases::OwnerWorld, ServerFrame, bReplayed });
		}
	});
	for (int32 Index = 0; Index < 60 && Fixture.GetUpcomingServerFrame(OwnerWorld) < SetFrame + 3; ++Index)
	{
		TickWithChangingInput(Fixture, Pawn, 1);
	}
	FNetPhysResimRow Resim;
	const bool bResimRan = RunOwnerResim(Pawn, SetFrame - 2, Resim);
	OwnerCode.Stop();
	const int32 NumSetterCalls = CountCodeRuns(OwnerWorld, bOnReplayedFrame);
	LogValue(TEXT("SetterCalls"), NumSetterCalls);
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bResimRan && Resim.StartServerFrame <= SetFrame && Resim.StartServerFrame + Resim.NumSteps > SetFrame && NumSetterCalls == 1,
		FString::Printf(TEXT("the owner's code called the setter %d times on a %s frame (once expected) and the owner resimulated %d steps from frame %+d, across that frame"), NumSetterCalls, bOnReplayedFrame ? TEXT("replayed") : TEXT("forward"), Resim.NumSteps, Resim.StartServerFrame - SetFrame)))
	{
		return;
	}

	/** A client builds a state of its own on a step exactly when the compare-state flag of the physics thread half is on. */
	TickWithChangingInput(Fixture, Pawn, 10);
	const int32 FromFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	TickWithChangingInput(Fixture, Pawn, 30);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;
	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	int32 NumStatesBuilt = 0;
	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		NumStatesBuilt += (Rows[RowIndex].Kind == ENetPhysPawnCallback::BuildState && !Rows[RowIndex].bIsResim && Rows[RowIndex].ServerFrame >= FromFrame && Rows[RowIndex].ServerFrame <= ToFrame) ? 1 : 0;
	}
	const int32 NumFrames = ToFrame - FromFrame + 1;
	LogValue(TEXT("Frames"), NumFrames);
	LogValue(TEXT("StatesBuilt"), NumStatesBuilt);
	Check(*FString::Printf(TEXT("%s.1"), CaseId), NumFrames > 0 && NumStatesBuilt == NumFrames,
		FString::Printf(TEXT("from ten frames after the setter was called on a %s frame the owner's physics thread built a state to compare on %d of %d steps; every step expected: the value set reaches the physics thread half and stays"), bOnReplayedFrame ? TEXT("replayed") : TEXT("forward"), NumStatesBuilt, NumFrames));

	RecorderHash.Add(NumSetterCalls);
	RecorderHash.Add(NumStatesBuilt - NumFrames);
}

void FNetPhysCadenceReplaySpec::RunForceAndOtherImpulse(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Body = SetUpFloatingBody(MakeFixtureOptions(Context));
	if (!Body.IsValid())
	{
		return;
	}

	/** On six frames the predicted code of every machine pushes the body sideways; on the third of them every machine also gives it 100 cm/s along X from code that runs on the forward tick alone. */
	const FVector Acceleration(0.0, 600.0, 0.0);
	const FVector Impulse(100.0, 0.0, 0.0);
	const int32 FirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 4;
	const int32 LastFrame = FirstFrame + 5;
	const int32 ImpulseFrame = FirstFrame + 2;
	FNetPhysPredictedCode Code[3];
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds() && WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Start(Fixture.GetWorld(WorldIndex), [this, Body, WorldIndex, Acceleration, Impulse, FirstFrame, LastFrame, ImpulseFrame](int32 ServerFrame, bool bReplayed)
		{
			if (ServerFrame >= FirstFrame && ServerFrame <= LastFrame)
			{
				Fixture.GetHost().AddBodyForce(Body, WorldIndex, Acceleration);
				CodeRuns.Add(FCodeRun{ WorldIndex, ServerFrame, bReplayed });
			}
			if (ServerFrame == ImpulseFrame && !bReplayed)
			{
				Fixture.GetHost().AddBodyImpulse(Body, WorldIndex, Impulse);
			}
		});
	}
	const bool bWindowRan = TickUntilOwnerUpcoming(LastFrame + 3);
	FNetPhysResimRow Resim;
	const bool bResimRan = bWindowRan && RunOwnerResim(Body, FirstFrame - 2, Resim);
	Fixture.TickFrames(2);
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Code[WorldIndex].Stop();
	}
	const int32 NumOwnerForwardRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ false);
	const int32 NumOwnerReplayedRuns = CountCodeRuns(OwnerWorld, /*bReplayed*/ true);
	LogValue(TEXT("OwnerForwardCodeRuns"), NumOwnerForwardRuns);
	LogValue(TEXT("OwnerReplayedCodeRuns"), NumOwnerReplayedRuns);
	const bool bCoversWindow = bResimRan && Resim.StartServerFrame <= FirstFrame && Resim.StartServerFrame + Resim.NumSteps > LastFrame + 1;
	if (!Check(TEXT("SAF-16b.Script"), bCoversWindow && NumOwnerForwardRuns == 6, FString::Printf(TEXT("the owner's forward code pushed on %d frames (6 expected) and the owner then resimulated %d steps from frame %+d, across them"), NumOwnerForwardRuns, Resim.NumSteps, Resim.StartServerFrame - FirstFrame)))
	{
		return;
	}

	FVector ForwardGain = FVector::ZeroVector;
	FVector ReplayedGain = FVector::ZeroVector;
	const bool bHasGains = MeasureVelocityChange(OwnerWorld, Body, FirstFrame, LastFrame + 1, ENetPhysPass::First, ForwardGain) && MeasureVelocityChange(OwnerWorld, Body, FirstFrame, LastFrame + 1, ENetPhysPass::Last, ReplayedGain);
	LogValue(TEXT("ForwardGainX"), ForwardGain.X);
	LogValue(TEXT("ForwardGainY"), ForwardGain.Y);
	LogValue(TEXT("ReplayedGainX"), ReplayedGain.X);
	LogValue(TEXT("ReplayedGainY"), ReplayedGain.Y);
	Check(TEXT("SAF-16b.1"), bHasGains && FMath::Abs(ForwardGain.X - Impulse.X) <= SameGainCmPerSecond && FMath::Abs(ForwardGain.Y - 120.0) <= SameGainCmPerSecond,
		FString::Printf(TEXT("the first time the body gained (%.3f, %.3f) cm/s over the six frames; the impulse's %.0f along X and the force's 120 along Y expected"), ForwardGain.X, ForwardGain.Y, Impulse.X));
	Check(TEXT("SAF-16b.2"), bHasGains && FMath::Abs(ReplayedGain.Y - ForwardGain.Y) <= SameGainCmPerSecond,
		FString::Printf(TEXT("in the resimulation the force gave the body %.3f cm/s along Y, %.3f the first time; the same expected"), ReplayedGain.Y, ForwardGain.Y));
	Check(TEXT("SAF-16b.3"), bHasGains && FMath::Abs(ReplayedGain.X - ForwardGain.X) <= SameGainCmPerSecond,
		FString::Printf(TEXT("in the resimulation the impulse gave the body %.3f cm/s along X, %.3f the first time; the same expected: the write the replay does not make again is in the recorded data"), ReplayedGain.X, ForwardGain.X));

	RecorderHash.Add(NumOwnerForwardRuns);
	RecorderHash.Add(NumOwnerReplayedRuns);
	RecorderHash.Add(ForwardGain.X);
	RecorderHash.Add(ForwardGain.Y);
	RecorderHash.Add(ReplayedGain.X);
	RecorderHash.Add(ReplayedGain.Y);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, FirstFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
