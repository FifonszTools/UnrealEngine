// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceHistoryBudget.h"
#include "Cadence/CadenceSubsystem.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence: which resimulation a client runs when requests, history and the solver's own resimulation options meet a driver that steps the resimulation itself. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceResimSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunTwoCorrectionsInOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunHistorySizes(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunBubbleResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunAdaptiveCoalescing(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Sets the fixture up with a floor and one body at rest on it; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpRestingBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);

	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceResimSpec)

void FNetPhysCadenceResimSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> EveryDriver = CadenceCases::GetEveryDriver();
	ForEachHostAndDriverOf(EveryDriver, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-21 Two corrections detected in one game frame of three steps"), [this, Context]()
		{
			RunTwoCorrectionsInOneFrame(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-14a Bubble resimulation turned on"), [this, Context]()
		{
			RunBubbleResim(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CAD-14b Adaptive coalescing turned on"), [this, Context]()
		{
			RunAdaptiveCoalescing(Context);
		}, ENetPhysHostCapability::Body);
	});

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachHostAndDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CAD-15 History sizes after a re-engage with another budget"), [this, Context]()
		{
			RunHistorySizes(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysCadenceResimSpec::SetUpRestingBody(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	if (!Fixture.SetUp(*this, Options))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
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

void FNetPhysCadenceResimSpec::RunTwoCorrectionsInOneFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Body = SetUpRestingBody(MakeFixtureOptions(Context));
	if (!Body.IsValid())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

	/** The owner's next game frame runs three steps. Its first step finds a correction for a frame eight back, its third another for a frame two back. */
	const int32 FirstStepFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 OlderFrame = FirstStepFrame - 8;
	const int32 NewerFrame = FirstStepFrame - 2;
	FNetPhysScriptedAction OlderCorrection;
	OlderCorrection.WorldIndex = OwnerWorld;
	OlderCorrection.BodyIndex = Body.Index;
	OlderCorrection.ServerFrame = FirstStepFrame;
	OlderCorrection.RequestResimFromServerFrame = OlderFrame;
	Fixture.GetRecorder().AddScriptedAction(OlderCorrection);
	FNetPhysScriptedAction NewerCorrection = OlderCorrection;
	NewerCorrection.ServerFrame = FirstStepFrame + 2;
	NewerCorrection.RequestResimFromServerFrame = NewerFrame;
	Fixture.GetRecorder().AddScriptedAction(NewerCorrection);

	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const float StepSeconds = Fixture.GetStepSeconds();
	/** Both clients take the long frame: a driver may give every client one frame time. */
	Fixture.SetFrameSeconds(OwnerWorld, 3.0f * StepSeconds);
	Fixture.SetFrameSeconds(ObserverWorld, 3.0f * StepSeconds);
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(OwnerWorld, StepSeconds);
	Fixture.SetFrameSeconds(ObserverWorld, StepSeconds);
	const int32 NumStepsInFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - FirstStepFrame;
	Fixture.TickFrames(6);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	int32 EarliestStart = MAX_int32;
	FString Starts;
	for (int32 ResimIndex = NumResimsBefore; ResimIndex < NumResimsBefore + NumResims; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		EarliestStart = FMath::Min(EarliestStart, Resim.StartServerFrame);
		Starts += FString::Printf(TEXT(" %+d (%d steps)"), Resim.StartServerFrame - FirstStepFrame, Resim.NumSteps);
	}
	LogValue(TEXT("StepsInFrame"), NumStepsInFrame);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("EarliestStartFromFirstStep"), NumResims > 0 ? EarliestStart - FirstStepFrame : 0);
	if (!Check(TEXT("CAD-21.Script"), NumStepsInFrame == 3, FString::Printf(TEXT("the owner's game frame of three steps' time ran %d steps; three expected"), NumStepsInFrame)))
	{
		return;
	}
	Check(TEXT("CAD-21.1"), NumResims >= 1 && EarliestStart <= OlderFrame,
		FString::Printf(TEXT("the owner ran %d resimulations, starting at frames%s relative to the first step; one that starts at or before the older correction's frame %+d expected (the newer correction is for frame %+d)"),
			NumResims, Starts.IsEmpty() ? TEXT(" none") : *Starts, OlderFrame - FirstStepFrame, NewerFrame - FirstStepFrame));

	RecorderHash.Add(NumStepsInFrame);
	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumResims > 0 ? EarliestStart - FirstStepFrame : 0);
}

void FNetPhysCadenceResimSpec::RunBubbleResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Chaos.BubbleResim.Enable"), TEXT("1") });
	/** The solver says so once per process when it refuses a resimulation a driver asked it to begin while bubble resimulation is on. */
	AddExpectedMessagePlain(TEXT("p.Chaos.BubbleResim.Enable is not supported with an external resim driver"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const FNetPhysBodyId Body = SetUpRestingBody(Options);
	if (!Body.IsValid())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const bool bSupportsBubble = Fixture.GetDriverCapabilities().bSupportsBubbleResim;
	const UCadenceSubsystem* OwnerCadence = UCadenceSubsystem::GetActiveFor(Fixture.GetWorld(OwnerWorld));
	const uint64 NumDrivenBefore = OwnerCadence ? OwnerCadence->GetDriverStats().TotalPhysicsResims : 0;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const uint64 NumDriven = (OwnerCadence ? OwnerCadence->GetDriverStats().TotalPhysicsResims : 0) - NumDrivenBefore;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, LatestServerFrame - 10, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("DrivenResims"), static_cast<double>(NumDriven));
	LogValue(TEXT("ErrorAfterTwoSecondsCm"), ErrorCm);
	if (bSupportsBubble)
	{
		Check(TEXT("CAD-14a.1"), NumResims == 1 && NumFramesCompared > 0 && ErrorCm <= ToleranceCm,
			FString::Printf(TEXT("with bubble resimulation on the owner corrected the displacement with %d resimulations and is %.3f cm from the server two seconds on; one resimulation and at most %.1f cm expected"), NumResims, ErrorCm, ToleranceCm));
	}
	else
	{
		/** Under a driver that steps the resimulation the solver refuses every one while bubble resimulation is on: read from the driver's own count and the recorder, not from the warning. */
		Check(TEXT("CAD-14a.1"), NumResims == 0 && NumDriven == 0,
			FString::Printf(TEXT("with bubble resimulation on the solver ran %d resimulations and the driver counts %llu; refused, so none of either expected"), NumResims, NumDriven));
		/** Characterization: nothing else corrects the body, so it stays where the owner alone moved it. */
		Check(TEXT("CAD-14a.2"), NumFramesCompared > 0 && FMath::Abs(ErrorCm - 50.0) <= ToleranceCm,
			FString::Printf(TEXT("two seconds on the owner has the body %.3f cm from the server; pinned at the 50 cm of the displacement, which nothing corrects"), ErrorCm));
	}

	RecorderHash.Add(NumResims);
	RecorderHash.Add(static_cast<int32>(NumDriven));
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysCadenceResimSpec::RunAdaptiveCoalescing(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	/** A budget no resimulation fits, so the solver's own loop folds every step past the first into groups of three. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.0001") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3") });
	const FNetPhysBodyId Body = SetUpRestingBody(Options);
	if (!Body.IsValid())
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const bool bSupportsCoalescing = Fixture.GetDriverCapabilities().bSupportsAdaptiveCoalescing;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 ResimDepth = 10;
	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.RequestResim(Body, OwnerClient, ResimDepth);
	Fixture.TickFrames(6);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const int32 NumFramesRewound = Resim.HeadLocalFrame - Resim.StartLocalFrame;
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("FramesRewound"), NumFramesRewound);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	if (!Check(TEXT("CAD-14b.Script"), NumResims == 1 && Resim.HeadLocalFrame != INDEX_NONE && NumFramesRewound >= ResimDepth, FString::Printf(TEXT("the owner ran %d resimulations over %d frames for one request %d frames deep"), NumResims, NumFramesRewound, ResimDepth)))
	{
		return;
	}
	if (bSupportsCoalescing)
	{
		/** One accurate step, then groups of three. */
		const int32 ExpectedSteps = 1 + FMath::DivideAndRoundUp(NumFramesRewound - 1, 3);
		Check(TEXT("CAD-14b.1"), Resim.NumSteps == ExpectedSteps, FString::Printf(TEXT("the resimulation of %d frames ran %d steps; %d expected with every step past the first folded in threes"), NumFramesRewound, Resim.NumSteps, ExpectedSteps));
	}
	else
	{
		Check(TEXT("CAD-14b.1"), Resim.NumSteps == NumFramesRewound, FString::Printf(TEXT("the resimulation of %d frames ran %d steps; one step per frame expected under a driver that steps the resimulation"), NumFramesRewound, Resim.NumSteps));
	}

	RecorderHash.Add(NumFramesRewound);
	RecorderHash.Add(Resim.NumSteps);
	RecorderHash.Add(Resim.StartServerFrame - RequestFrame);
}

void FNetPhysCadenceResimSpec::RunHistorySizes(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	const FNetPhysBodyId Pawn = SetUpPawn(*this, MakeFixtureOptions(Context), FNetPhysPawnParams());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The history a pawn's network physics component keeps for resimulations is as long as the solver's rewind history where it has one. */
	const int32 CapacityAtFirstEngage = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));
	const int32 HistoryAtFirstEngage = Host.GetPawnStatus(Pawn, OwnerWorld).InputHistorySize;
	const UCadenceSubsystem* OwnerCadence = UCadenceSubsystem::GetActiveFor(Fixture.GetWorld(OwnerWorld));
	const int32 BudgetAtFirstEngage = OwnerCadence ? OwnerCadence->GetHistoryBudget().StepRecords : 0;
	LogValue(TEXT("RewindCapacityAtFirstEngage"), CapacityAtFirstEngage);
	LogValue(TEXT("PawnHistoryAtFirstEngage"), HistoryAtFirstEngage);
	LogValue(TEXT("CadenceStepRecordsAtFirstEngage"), BudgetAtFirstEngage);
	Check(TEXT("CAD-15.1"), CapacityAtFirstEngage > 0 && HistoryAtFirstEngage == CapacityAtFirstEngage,
		FString::Printf(TEXT("at the first engage the owner's solver keeps %d frames of rewind history and the pawn's input history %d; the same expected (Cadence's budget is %d step records)"), CapacityAtFirstEngage, HistoryAtFirstEngage, BudgetAtFirstEngage));

	/** Cadence goes off, comes back with twice the depth of history, and every world engages again. */
	ExpectEnableMismatch(*this);
	Fixture.GetSettings().SetInt(TEXT("cadence.Enable"), 0);
	Fixture.TickFrames(10);
	bool bDisengaged = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bDisengaged &= !UCadenceSubsystem::IsRunning(Fixture.GetWorld(WorldIndex));
	}
	Fixture.GetSettings().SetFloat(TEXT("cadence.History.MaxResimDepthTime"), 2.0f);
	Fixture.GetSettings().SetInt(TEXT("cadence.Enable"), 1);
	const bool bEngagedAgain = TickUntilEngaged(Fixture);
	if (!Check(TEXT("CAD-15.Script"), bDisengaged && bEngagedAgain, FString::Printf(TEXT("Cadence stopped in every world (%d) and runs in every world again (%d)"), bDisengaged ? 1 : 0, bEngagedAgain ? 1 : 0)))
	{
		return;
	}
	TickWithChangingInput(Fixture, Pawn, 60);

	const int32 CapacityAfter = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));
	const int32 HistoryAfter = Host.GetPawnStatus(Pawn, OwnerWorld).InputHistorySize;
	const UCadenceSubsystem* OwnerCadenceAfter = UCadenceSubsystem::GetActiveFor(Fixture.GetWorld(OwnerWorld));
	const int32 BudgetAfter = OwnerCadenceAfter ? OwnerCadenceAfter->GetHistoryBudget().StepRecords : 0;
	LogValue(TEXT("RewindCapacityAfterReengage"), CapacityAfter);
	LogValue(TEXT("PawnHistoryAfterReengage"), HistoryAfter);
	LogValue(TEXT("CadenceStepRecordsAfterReengage"), BudgetAfter);
	Check(TEXT("CAD-15.2"), CapacityAfter > 0 && HistoryAfter == CapacityAfter,
		FString::Printf(TEXT("after the re-engage with twice the depth the owner's solver keeps %d frames of rewind history and the pawn's input history %d; the same expected (Cadence's budget went from %d to %d step records, the rewind history from %d to %d frames)"),
			CapacityAfter, HistoryAfter, BudgetAtFirstEngage, BudgetAfter, CapacityAtFirstEngage, CapacityAfter));

	RecorderHash.Add(CapacityAtFirstEngage);
	RecorderHash.Add(HistoryAtFirstEngage);
	RecorderHash.Add(CapacityAfter);
	RecorderHash.Add(HistoryAfter);
	RecorderHash.Add(BudgetAfter);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
