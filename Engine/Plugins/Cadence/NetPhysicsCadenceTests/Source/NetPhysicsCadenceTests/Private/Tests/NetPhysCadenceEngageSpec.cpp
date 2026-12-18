// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence: Cadence engaged over a world with a networked physics pawn, and a resimulation it steps reaching the pawn's callbacks. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceEngageSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunEngage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** The control of CAD-01: with Physics Prediction off Cadence refuses to engage and says so. */
	void RunRefusedEngage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunResimReachesCallbacks(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunResimAppliesAction(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Rows of one kind and pass of the pawn on the local frames [FromLocalFrame, ToLocalFrame]. */
	static int32 CountRows(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, int32 Pass, int32 FromLocalFrame, int32 ToLocalFrame);
	/** The server frame of the pawn's forward step of a local frame; INDEX_NONE when the pawn logged no forward callback on it. */
	static int32 FindForwardServerFrame(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 LocalFrame);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceEngageSpec)

void FNetPhysCadenceEngageSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachHostAndDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-01 Engage with a pawn in the world"), [this, Context]()
		{
			RunEngage(Context);
		}, ENetPhysHostCapability::Pawn);

		Control(TEXT("CAD-01"), { TEXT("CAD-01.Engaged") }, [this, Context]()
		{
			RunRefusedEngage(Context);
		}, ENetPhysHostCapability::Pawn);
	});

	const TArray<FName> EveryDriver = CadenceCases::GetEveryDriver();
	ForEachHostAndDriverOf(EveryDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-02 A resimulation reaches the pawn's callbacks"), [this, Context]()
		{
			RunResimReachesCallbacks(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CAD-02b A resimulation applies an unconfirmed action on its frame"), [this, Context]()
		{
			RunResimAppliesAction(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysCadenceEngageSpec::RunRefusedEngage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = false;
	/** Every world says that it refuses and why; a client world may add that its Resimulation body cannot run. */
	AddExpectedMessagePlain(TEXT("cadence.Enable=1 but the physics config is invalid"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("PhysicsPrediction.bEnablePhysicsPrediction must be on"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("Resimulation physics replication can't run for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	/** The pawn's component says so as it sets up in each of the three worlds. */
	AddExpectedMessagePlain(TEXT("'Project Settings -> Physics -> Physics Prediction' is not enabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Host.SpawnPawn(PawnParams);
	Check(TEXT("CAD-01.Engaged"), TickUntilEngaged(Fixture, 60), TEXT("Cadence runs in the server world and in every client world within 60 engine frames"));
}

int32 FNetPhysCadenceEngageSpec::CountRows(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, int32 Pass, int32 FromLocalFrame, int32 ToLocalFrame)
{
	int32 NumRows = 0;
	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		NumRows += (Row.Kind == Kind && Row.Pass == Pass && Row.LocalFrame >= FromLocalFrame && Row.LocalFrame <= ToLocalFrame) ? 1 : 0;
	}
	return NumRows;
}

int32 FNetPhysCadenceEngageSpec::FindForwardServerFrame(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 LocalFrame)
{
	for (int32 RowIndex = Rows.Num() - 1; RowIndex >= 0; --RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::Simulate && !Row.bIsResim && Row.LocalFrame == LocalFrame)
		{
			return Row.ServerFrame;
		}
	}
	return INDEX_NONE;
}

void FNetPhysCadenceEngageSpec::RunEngage(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const bool bFixedTick = Fixture.GetDriverCapabilities().bSolverOnGameThread;
	const ECadenceFrameModel ExpectedModel = bFixedTick ? ECadenceFrameModel::FixedSubTick : ECadenceFrameModel::VariableFrame;

	bool bEngagedInModel = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.GetWorld(WorldIndex));
		bEngagedInModel &= Cadence != nullptr && Cadence->GetFrameModel() == ExpectedModel;
	}
	if (!Check(TEXT("CAD-01.1"), bEngagedInModel, FString::Printf(TEXT("Cadence runs in every world with the frame model of the driver (%s)"), bFixedTick ? TEXT("fixed sub-ticks") : TEXT("variable frame"))))
	{
		return;
	}

	/** After every engine frame, per world: what the frame did to the solver and what Cadence names the frame it ended on. */
	struct FFrameRow
	{
		int32 SubTicks = 0;
		int32 SolverFrameBefore = 0;
		int32 SolverFrameAfter = 0;
		int64 CadenceFrame = 0;
		int64 CadenceServerFrame = 0;
	};
	const int32 NumFrames = 120;
	TArray<TArray<FFrameRow>> RowsPerWorld;
	RowsPerWorld.SetNum(Fixture.NumWorlds());
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		TArray<int32, TInlineAllocator<3>> SolverFramesBefore;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			SolverFramesBefore.Add(FNetPhysFixture::GetSolverFrame(Fixture.GetWorld(WorldIndex)));
		}
		TickWithChangingInput(Fixture, Pawn, 1);
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const UWorld* World = Fixture.GetWorld(WorldIndex);
			const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
			FFrameRow Row;
			Row.SubTicks = Cadence ? Cadence->GetDriverStats().SubTicks : INDEX_NONE;
			Row.SolverFrameBefore = SolverFramesBefore[WorldIndex];
			Row.SolverFrameAfter = FNetPhysFixture::GetSolverFrame(World);
			Row.CadenceFrame = Cadence ? static_cast<int64>(Cadence->GetCadenceFrameNumber()) : -1;
			Row.CadenceServerFrame = static_cast<int64>(UCadenceSubsystem::GetCadenceServerFrameNumber(World));
			RowsPerWorld[WorldIndex].Add(Row);
		}
	}

	int32 NumFramesNotPaired = 0;
	int32 NumFramesWithoutOneStep = 0;
	int32 NumStepsCompared = 0;
	int32 NumStepsWithOtherFrame = 0;
	FString FirstMismatch;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const TArray<FNetPhysPawnCallbackRow> PawnRows = Host.GetPawnCallbackRows(Pawn, WorldIndex);
		const TArray<FFrameRow>& FrameRows = RowsPerWorld[WorldIndex];
		for (int32 FrameIndex = 0; FrameIndex < FrameRows.Num(); ++FrameIndex)
		{
			const FFrameRow& Row = FrameRows[FrameIndex];
			const int32 NumSteps = Row.SolverFrameAfter - Row.SolverFrameBefore;
			NumFramesWithoutOneStep += NumSteps != 1 ? 1 : 0;
			if (bFixedTick)
			{
				/** One sub-tick is one step, and after the sub-ticks Cadence's frame is the last step simulated. */
				const bool bPaired = Row.SubTicks == NumSteps && (NumSteps == 0 || Row.CadenceFrame == static_cast<int64>(Row.SolverFrameAfter) - 1);
				NumFramesNotPaired += bPaired ? 0 : 1;
			}
			if (NumSteps <= 0)
			{
				continue;
			}
			/** Fixed Tick names the last frame simulated, Variable Tick the frame the state is at, which is the next step's. */
			const int64 ExpectedServerFrame = bFixedTick ? Row.CadenceServerFrame : Row.CadenceServerFrame - 1;
			const int32 PawnServerFrame = FindForwardServerFrame(PawnRows, Row.SolverFrameAfter - 1);
			++NumStepsCompared;
			if (static_cast<int64>(PawnServerFrame) != ExpectedServerFrame)
			{
				++NumStepsWithOtherFrame;
				if (FirstMismatch.IsEmpty())
				{
					FirstMismatch = FString::Printf(TEXT("world %d, engine frame %d: the pawn's step of local frame %d has server frame %d, Cadence names %lld"), WorldIndex, FrameIndex, Row.SolverFrameAfter - 1, PawnServerFrame, ExpectedServerFrame);
				}
			}
		}
	}
	LogValue(TEXT("FramesWithoutOneStep"), NumFramesWithoutOneStep);
	LogValue(TEXT("StepsCompared"), NumStepsCompared);
	if (bFixedTick)
	{
		Check(TEXT("CAD-01.2"), NumFramesNotPaired == 0, FString::Printf(TEXT("on %d of %d world frames the sub-ticks Cadence ran, the steps the solver ran and Cadence's frame number do not pair one to one to one"), NumFramesNotPaired, NumFrames * Fixture.NumWorlds()));
	}
	Check(TEXT("CAD-01.3"), NumStepsCompared >= NumFrames && NumStepsWithOtherFrame == 0,
		FString::Printf(TEXT("on %d of %d steps the server frame of the pawn's callbacks is not the frame Cadence names for the step; first: %s"), NumStepsWithOtherFrame, NumStepsCompared, FirstMismatch.IsEmpty() ? TEXT("none") : *FirstMismatch));

	RecorderHash.Add(NumFramesNotPaired);
	RecorderHash.Add(NumStepsWithOtherFrame);
	RecorderHash.Add(NumFramesWithoutOneStep);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(ServerWorld) - NumFrames);
}

void FNetPhysCadenceEngageSpec::RunResimReachesCallbacks(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	TickWithChangingInput(Fixture, Pawn, 60);

	const int32 ResimDepth = 8;
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumHooksBefore = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld);
	Fixture.RequestResim(Pawn, OwnerClient, ResimDepth);
	TickWithChangingInput(Fixture, Pawn, 4);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 NumHooks = Host.GetPawnNumFirstResimSteps(Pawn, OwnerWorld) - NumHooksBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("FirstStepHooks"), NumHooks);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("ResimStartBeforeRequest"), BaseFrame - Resim.StartServerFrame);
	if (!Check(TEXT("CAD-02.1"), NumResims == 1 && NumHooks == 1 && Resim.NumSteps >= ResimDepth,
		FString::Printf(TEXT("the owner ran %d resimulations of %d steps for one request %d frames deep, and the pawn's first-step hook ran %d times; one resimulation, one hook expected"), NumResims, Resim.NumSteps, ResimDepth, NumHooks)))
	{
		return;
	}

	const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const int32 Pass = NumResimsBefore + 1;
	const int32 FirstStep = Resim.StartLocalFrame;
	const int32 LastStep = Resim.StartLocalFrame + Resim.NumSteps - 1;
	const int32 NumStatesInPass = CountRows(Rows, ENetPhysPawnCallback::ApplyState, Pass, MIN_int32, MAX_int32);
	const int32 NumStatesOnFirstStep = CountRows(Rows, ENetPhysPawnCallback::ApplyState, Pass, FirstStep, FirstStep);
	Check(TEXT("CAD-02.2"), NumStatesInPass == 1 && NumStatesOnFirstStep == 1,
		FString::Printf(TEXT("the resimulation applied the pawn's state %d times, %d of them on its first step; once, on the first step expected"), NumStatesInPass, NumStatesOnFirstStep));

	int32 NumStepsWithOneInput = 0;
	for (int32 Step = FirstStep; Step <= LastStep; ++Step)
	{
		NumStepsWithOneInput += CountRows(Rows, ENetPhysPawnCallback::ApplyInput, Pass, Step, Step) == 1 ? 1 : 0;
	}
	const int32 NumInputsInPass = CountRows(Rows, ENetPhysPawnCallback::ApplyInput, Pass, MIN_int32, MAX_int32);
	const int32 NumSimulatesInPass = CountRows(Rows, ENetPhysPawnCallback::Simulate, Pass, FirstStep, LastStep);
	const int32 NumBuildsInPass = CountRows(Rows, ENetPhysPawnCallback::BuildInput, Pass, MIN_int32, MAX_int32);
	Check(TEXT("CAD-02.3"), NumStepsWithOneInput == Resim.NumSteps && NumInputsInPass == Resim.NumSteps && NumSimulatesInPass == Resim.NumSteps && NumBuildsInPass == 0,
		FString::Printf(TEXT("of the %d resimulated steps %d applied one recorded input; the pass applied %d inputs, simulated %d steps and built %d inputs; one input and one simulate per step and no build expected"),
			Resim.NumSteps, NumStepsWithOneInput, NumInputsInPass, NumSimulatesInPass, NumBuildsInPass));

	for (int32 RowIndex = 0; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		if (Row.Pass == Pass)
		{
			RecorderHash.Add(static_cast<int32>(Row.Kind));
			RecorderHash.Add(Row.ServerFrame - BaseFrame);
			RecorderHash.Add(static_cast<double>(Row.Value));
		}
	}
	RecorderHash.Add(Resim.NumSteps);
}

void FNetPhysCadenceEngageSpec::RunResimAppliesAction(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysPawnParams PawnParams;
	PawnParams.Actions.bEnabled = true;
	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), PawnParams);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** The owner proposes an action for its next step and asks for it to replay while unconfirmed; the server, which trails the owner, makes the same action for the same frame. */
	const int32 OwnerTag = 1;
	const int32 ServerTag = 2;
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OwnerRequest;
	OwnerRequest.Style = FNetworkPhysicsActionPayload::Proposed;
	OwnerRequest.Tag = OwnerTag;
	OwnerRequest.Value = 1.0f;
	OwnerRequest.Kick = 100.0f;
	OwnerRequest.bReplays = true;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	FNetPhysActionRequest ServerRequest = OwnerRequest;
	ServerRequest.Tag = ServerTag;
	ServerRequest.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	ServerRequest.OnServerFrame = Frame - 1;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);

	/** The confirmation is still on its way when the owner resimulates from before the frame of the action. */
	Fixture.TickFrames(3);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumPawnResimsBefore = Host.GetPawnActionLog(Pawn, OwnerWorld).NumResims;
	Fixture.GetRecorder().RequestResim(OwnerWorld, Pawn.Index, Frame - 3);
	const bool bResimRan = Fixture.TickUntil([this, NumResimsBefore]() { return Fixture.GetRecorder().NumResims(CadenceCases::OwnerWorld) > NumResimsBefore; }, 4);
	const FNetPhysPawnActionLog OwnerLog = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const bool bCoversFrame = bResimRan && Resim.StartServerFrame < Frame && Resim.StartServerFrame + Resim.NumSteps > Frame;
	if (!Check(TEXT("CAD-02b.Script"), bCoversFrame && OwnerLog.Received.Num() == 0,
		FString::Printf(TEXT("the owner resimulated %d steps from frame %+d, across the frame of the action, before a confirmation arrived (%d received)"), Resim.NumSteps, Resim.StartServerFrame - Frame, OwnerLog.Received.Num())))
	{
		return;
	}

	const int32 Pass = NumPawnResimsBefore + 1;
	int32 NumForwardOnFrame = 0;
	int32 NumInPassOnFrame = 0;
	int32 NumInPass = 0;
	int32 NumForward = 0;
	for (int32 RowIndex = 0; RowIndex < OwnerLog.Applied.Num(); ++RowIndex)
	{
		const FNetPhysActionRow& Row = OwnerLog.Applied[RowIndex];
		NumForward += Row.Pass == 0 ? 1 : 0;
		NumForwardOnFrame += (Row.Pass == 0 && Row.ServerFrame == Frame && Row.Tag == OwnerTag) ? 1 : 0;
		NumInPass += Row.Pass == Pass ? 1 : 0;
		NumInPassOnFrame += (Row.Pass == Pass && Row.ServerFrame == Frame && Row.Tag == OwnerTag) ? 1 : 0;
	}
	LogValue(TEXT("AppliedForward"), NumForward);
	LogValue(TEXT("AppliedInResim"), NumInPass);
	Check(TEXT("CAD-02b.1"), NumForward == 1 && NumForwardOnFrame == 1, FString::Printf(TEXT("the forward pass applied the action %d times, %d of them on its frame; once, on its frame expected"), NumForward, NumForwardOnFrame));
	Check(TEXT("CAD-02b.2"), NumInPass == 1 && NumInPassOnFrame == 1, FString::Printf(TEXT("the resimulation applied the unconfirmed action %d times, %d of them on its frame; once, on its frame expected"), NumInPass, NumInPassOnFrame));

	Fixture.TickPhysicsFrames(30);
	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	Check(TEXT("CAD-02b.3"), ServerLog.Received.Num() == 1 && ServerLog.Applied.Num() == 1 && ServerLog.Applied[0].ServerFrame == Frame,
		FString::Printf(TEXT("the server got %d proposals and applied %d actions; one proposal and one action on the frame expected"), ServerLog.Received.Num(), ServerLog.Applied.Num()));

	RecorderHash.Add(NumForward);
	RecorderHash.Add(NumInPass);
	RecorderHash.Add(NumInPassOnFrame);
	RecorderHash.Add(Resim.NumSteps);
	RecorderHash.Add(ServerLog.Applied.Num());
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
