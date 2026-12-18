// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Coalescing: a client resimulation that groups frames into longer steps, with a budget so small that every resimulation groups as much as it may. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowCoalescingSpec, "Flow.Coalescing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FCoalescingSettings
	{
		bool bCoalescing = true;
		int32 HeadFrames = 1;
		int32 MaxMultiplier = 3;
		/** p.Resim.WriteCoalescedFrameHistory; not set, the engine's default stays. */
		TOptional<bool> WriteHistory;
	};

	/** What one run of a script measured on the owner, with frames relative to the frame the body was displaced on. */
	struct FRun
	{
		int32 DisplaceFrame = 0;
		int32 NumOwnerResims = 0;
		UE::NetPhysics::Tests::FNetPhysResimRow Resim;
		int32 Pass = 0;
		/** The body's rows in the first resimulation, one per solver step, in step order. */
		TArray<UE::NetPhysics::Tests::FNetPhysStateRow> ResimRows;
		/** The body's forward row per server frame from the displaced frame on: where the owner had the body when it first reached the frame. A row without a body index for a frame the owner did not record. */
		TArray<UE::NetPhysics::Tests::FNetPhysStateRow> OwnerRows;
		/** The distance of the owner's forward rows from the server's rows of the same server frames, over the last frames both recorded. */
		double ErrorToServerCm = 0.0;
		/** Ids and server frames of the solver commands the run scheduled. */
		TArray<int32> CommandIds;
		TArray<int32> CommandFrames;
		/** The owner's second resimulation since the displacement; no head frame when there was none. */
		UE::NetPhysics::Tests::FNetPhysResimRow LaterResim;
		/** How many of the owner's resimulations since the displacement started in the last 30 frames. */
		int32 NumLateResims = 0;

		int32 GetNumFrames() const
		{
			return Resim.HeadLocalFrame != INDEX_NONE ? Resim.HeadLocalFrame - Resim.StartLocalFrame : 0;
		}

		int32 GetStartOffset() const
		{
			return Resim.StartServerFrame - DisplaceFrame;
		}
	};

	enum class EBodyScript : uint8
	{
		/** Displace, then tick until the correction is over. */
		Plain,
		/** As Plain, with a solver command scheduled on each of the ten frames after the displaced one. */
		ScheduledCommands,
		/** Displace, wait for the correction to end, turn coalescing off and ask for a second resimulation that starts on a frame the first one skipped. */
		LaterResim,
	};

	UE::NetPhysics::Tests::FNetPhysFixtureOptions MakeCoalescingOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings) const;
	/** How many solver steps a resimulation of NumFrames frames takes under Settings when every group is as long as it may be. */
	static int32 GetExpectedNumSteps(const FCoalescingSettings& Settings, int32 NumFrames);
	/** Reads what the owner recorded of the body since it was displaced. */
	void CollectRun(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 DisplaceFrame, int32 NumResimsBefore, FRun& OutRun);
	/** A body without gravity under a scripted acceleration in every world, displaced 50 cm on the owner while it accelerates. False when the script did not run. */
	bool RunFreeBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings, EBodyScript Script, FRun& OutRun);
	/** A pawn whose owner changes its input on every frame, displaced 50 cm on the owner. False when the script did not run. */
	bool RunPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings, FRun& OutRun, TArray<FNetPhysPawnCallbackRow>& OutOwnerRows);
	/** The largest distance between the owner's positions of two runs at the same frames after their resimulation, over NumFrames frames. */
	static double MeasureRunDifference(const FRun& RunA, const FRun& RunB, int32 NumFrames, int32& OutNumFramesCompared);

	void RunFewerSteps(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCoalescing);
	void RunEndState(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPawn);
	void RunPawnInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCoalescing);
	void RunScheduledCommands(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLaterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOneCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, TOptional<bool> WriteHistory);

	/** The move input the owner feeds on the frame of an index: a falling sawtooth, so the largest input of a group of frames is its first and not its last. */
	static float GetMoveInput(int32 FrameIndex)
	{
		return 1.0f - 0.07f * static_cast<float>(FrameIndex % 8);
	}

	static constexpr int32 OwnerClient = 0;
	static constexpr double ToleranceCm = 2.0;
	static constexpr int32 NumFramesKept = 60;
	/** In cm/s^2: a group of three frames stepped as one moves the body 2 cm further than three single steps do. */
	static constexpr double ScriptedAcceleration = 600.0;
	/** COA-02a: the free body's largest distance from the uncoalesced run over 40 frames after the resimulation measured 4.667 cm in the first clean run; 1.5 times that. */
	static constexpr double MaxBodyDifferenceCm = 7.0;
	/** COA-02b: the pawn's, measured 43.553 cm in the first clean run; 1.5 times that. */
	static constexpr double MaxPawnDifferenceCm = 65.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowCoalescingSpec)

void FNetPhysFlowCoalescingSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability PawnNeeds = ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn;

		Case(TEXT("COA-01 Tiny budget, head 1, multiplier 3"), [this, Context]()
		{
			RunFewerSteps(Context, /*bCoalescing*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("COA-01"), { TEXT("COA-01.2"), TEXT("COA-01.3") }, [this, Context]()
		{
			RunFewerSteps(Context, /*bCoalescing*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("COA-02a End state against the uncoalesced run, free body"), [this, Context]()
		{
			RunEndState(Context, /*bPawn*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("COA-02b End state against the uncoalesced run, pawn with input"), [this, Context]()
		{
			RunEndState(Context, /*bPawn*/ true);
		}, PawnNeeds);

		Case(TEXT("COA-03 Pawn input across skipped frames"), [this, Context]()
		{
			RunPawnInput(Context, /*bCoalescing*/ true);
		}, PawnNeeds);

		Control(TEXT("COA-03"), { TEXT("COA-03.1"), TEXT("COA-03.3"), TEXT("COA-03.4") }, [this, Context]()
		{
			RunPawnInput(Context, /*bCoalescing*/ false);
		}, PawnNeeds);

		/** No control: a scheduled command runs once in a resimulation with and without coalescing. */
		Case(TEXT("COA-04 Scheduled command on a skipped frame"), [this, Context]()
		{
			RunScheduledCommands(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("COA-05a Later resimulation into coalesced frames with their history written"), [this, Context]()
		{
			RunLaterResim(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("COA-05c One divergence, one resimulation, with the engine's default for the history of coalesced frames"), [this, Context]()
		{
			RunOneCorrection(Context, TEXT("COA-05c"), TOptional<bool>());
		}, ENetPhysHostCapability::Body);

		/** Without the history of the coalesced frames the server's states of those frames read as new divergences. */
		Control(TEXT("COA-05c"), { TEXT("COA-05c.2") }, [this, Context]()
		{
			RunOneCorrection(Context, TEXT("COA-05c"), false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("COA-05d One divergence, one resimulation, with the history of coalesced frames written"), [this, Context]()
		{
			RunOneCorrection(Context, TEXT("COA-05d"), true);
		}, ENetPhysHostCapability::Body);
	});
}

UE::NetPhysics::Tests::FNetPhysFixtureOptions FNetPhysFlowCoalescingSpec::MakeCoalescingOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("p.Resim.EnableAdaptiveCoalescing"), Settings.bCoalescing ? TEXT("1") : TEXT("0") });
	/** A ten-thousandth of a step, a few microseconds: every resimulation projects over it after its first step, so the grouping does not depend on how fast the machine is. */
	Options.CVars.Add({ TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.0001") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingAccurateHeadFrames"), FString::FromInt(Settings.HeadFrames) });
	Options.CVars.Add({ TEXT("p.Resim.MaxCoalesceMultiplier"), FString::FromInt(Settings.MaxMultiplier) });
	if (Settings.WriteHistory.IsSet())
	{
		Options.CVars.Add({ TEXT("p.Resim.WriteCoalescedFrameHistory"), Settings.WriteHistory.GetValue() ? TEXT("1") : TEXT("0") });
	}
	return Options;
}

int32 FNetPhysFlowCoalescingSpec::GetExpectedNumSteps(const FCoalescingSettings& Settings, int32 NumFrames)
{
	if (!Settings.bCoalescing)
	{
		return NumFrames;
	}
	const int32 NumHeadSteps = FMath::Min(FMath::Max(Settings.HeadFrames, 1), NumFrames);
	return NumHeadSteps + FMath::DivideAndRoundUp(NumFrames - NumHeadSteps, FMath::Max(Settings.MaxMultiplier, 1));
}

void FNetPhysFlowCoalescingSpec::CollectRun(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 DisplaceFrame, int32 NumResimsBefore, FRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	OutRun.DisplaceFrame = DisplaceFrame;
	OutRun.NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	OutRun.Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	OutRun.Pass = NumResimsBefore + 1;

	OutRun.ResimRows.Reset();
	const int32 NumFrames = OutRun.GetNumFrames();
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindStateInPass(OwnerWorld, Body.Index, OutRun.Resim.StartServerFrame + FrameIndex, OutRun.Pass, Row))
		{
			OutRun.ResimRows.Add(Row);
		}
	}

	/** A coalesced step's row carries the frame the step ends on and the state the step starts from, frames earlier; only a forward row is the body at its own frame. */
	OutRun.OwnerRows.Reset();
	for (int32 FrameIndex = 0; FrameIndex < NumFramesKept; ++FrameIndex)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindStateInPass(OwnerWorld, Body.Index, DisplaceFrame + FrameIndex, 0, Row))
		{
			Row = FNetPhysStateRow();
		}
		OutRun.OwnerRows.Add(Row);
	}

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::First, NumFramesCompared);
	OutRun.ErrorToServerCm = NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();

	OutRun.LaterResim = Recorder.GetResim(OwnerWorld, NumResimsBefore + 1);
	OutRun.NumLateResims = 0;
	for (int32 ResimIndex = NumResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		OutRun.NumLateResims += Recorder.GetResim(OwnerWorld, ResimIndex).StartServerFrame >= DisplaceFrame + NumFramesKept - 30 ? 1 : 0;
	}
}

bool FNetPhysFlowCoalescingSpec::RunFreeBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings, EBodyScript Script, FRun& OutRun)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeCoalescingOptions(Context, Settings)))
	{
		return false;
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
		return false;
	}
	Fixture.TickPhysicsFrames(30);

	/** The acceleration starts at a server frame no world has simulated yet and lasts past everything the case judges. */
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Body.Index;
	Push.Acceleration = FVector(ScriptedAcceleration, 0.0, 0.0);
	Push.StartServerFrame = ScriptStartFrame;
	Push.EndServerFrame = ScriptStartFrame + 150;
	Recorder.AddScriptedForce(Push);
	Fixture.TickPhysicsFrames(50);

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	if (Script == EBodyScript::ScheduledCommands)
	{
		for (int32 FrameIndex = 1; FrameIndex <= 10; ++FrameIndex)
		{
			OutRun.CommandFrames.Add(DisplaceFrame + FrameIndex);
			OutRun.CommandIds.Add(Recorder.AddScheduledCommand(OwnerWorld, DisplaceFrame + FrameIndex));
		}
	}
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(0.0, 50.0, 0.0));

	if (Script != EBodyScript::LaterResim)
	{
		Fixture.TickPhysicsFrames(NumFramesKept);
		CollectRun(Body, DisplaceFrame, NumResimsBefore, OutRun);
		Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
		return true;
	}

	/** With the history of the coalesced frames written the one resimulation ends the correction; a few frames on, the second one is the case's own. */
	Fixture.TickPhysicsFrames(20);
	const int32 NumResimsAtRequest = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow FirstResim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	if (!Check(TEXT("COA-05a.1"), NumResimsAtRequest == 1 && FirstResim.HeadLocalFrame != INDEX_NONE, FString::Printf(TEXT("the owner resimulated %d times in the 20 frames after the displacement, once expected"), NumResimsAtRequest)))
	{
		return false;
	}

	/** The later resimulation steps every frame, so what it leaves is what it read of the coalesced frames and not an error of its own. */
	Fixture.GetSettings().SetInt(TEXT("p.Resim.EnableAdaptiveCoalescing"), 0);
	const int32 LaterStartFrame = FirstResim.StartServerFrame + 2;
	Fixture.RequestResim(Body, OwnerClient, Fixture.GetUpcomingServerFrame(OwnerWorld) - LaterStartFrame);
	Fixture.TickPhysicsFrames(NumFramesKept - 20);
	CollectRun(Body, DisplaceFrame, NumResimsBefore, OutRun);
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	return true;
}

bool FNetPhysFlowCoalescingSpec::RunPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FCoalescingSettings& Settings, FRun& OutRun, TArray<FNetPhysPawnCallbackRow>& OutOwnerRows)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeCoalescingOptions(Context, Settings)))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return false;
	}
	Fixture.TickPhysicsFrames(30);

	/** One engine frame is one physics step, so every step of the owner builds another input. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumInputFrames = 50;
	const int32 DisplaceAtIndex = 25;
	int32 NumResimsBefore = 0;
	int32 DisplaceFrame = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumInputFrames; ++FrameIndex)
	{
		if (FrameIndex == DisplaceAtIndex)
		{
			NumResimsBefore = Recorder.NumResims(OwnerWorld);
			DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			Fixture.DisplaceOnClient(Pawn, OwnerClient, FVector(0.0, 50.0, 0.0));
		}
		Host.SetPawnMoveInput(Pawn, FVector2D(GetMoveInput(FrameIndex), 0.0));
		Fixture.TickFrames(1);
	}
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(NumFramesKept - (NumInputFrames - DisplaceAtIndex));

	CollectRun(Pawn, DisplaceFrame, NumResimsBefore, OutRun);
	OutOwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	for (const FNetPhysPawnCallbackRow& Row : OutOwnerRows)
	{
		if (Row.ServerFrame >= DisplaceFrame)
		{
			RecorderHash.Add(static_cast<int32>(Row.Kind));
			RecorderHash.Add(Row.ServerFrame - DisplaceFrame);
			RecorderHash.Add(Row.Pass);
			RecorderHash.Add(static_cast<double>(Row.Value));
		}
	}
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
	return true;
}

double FNetPhysFlowCoalescingSpec::MeasureRunDifference(const FRun& RunA, const FRun& RunB, int32 NumFrames, int32& OutNumFramesCompared)
{
	OutNumFramesCompared = 0;
	double MaxDifferenceCm = 0.0;
	const int32 FromIndex = RunA.GetStartOffset() + RunA.GetNumFrames();
	for (int32 FrameIndex = FromIndex; FrameIndex < FromIndex + NumFrames; ++FrameIndex)
	{
		if (RunA.OwnerRows.IsValidIndex(FrameIndex) && RunB.OwnerRows.IsValidIndex(FrameIndex) && RunA.OwnerRows[FrameIndex].BodyIndex != INDEX_NONE && RunB.OwnerRows[FrameIndex].BodyIndex != INDEX_NONE)
		{
			++OutNumFramesCompared;
			MaxDifferenceCm = FMath::Max(MaxDifferenceCm, FVector::Dist(RunA.OwnerRows[FrameIndex].Position, RunB.OwnerRows[FrameIndex].Position));
		}
	}
	return MaxDifferenceCm;
}

void FNetPhysFlowCoalescingSpec::RunFewerSteps(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCoalescing)
{
	using namespace UE::NetPhysics::Tests;

	FCoalescingSettings Settings;
	Settings.bCoalescing = bCoalescing;
	FRun Coalesced;
	if (!RunFreeBody(Context, Settings, EBodyScript::Plain, Coalesced))
	{
		return;
	}
	Fixture.TearDown();
	FCoalescingSettings ExactSettings;
	ExactSettings.bCoalescing = false;
	FRun Exact;
	if (!RunFreeBody(Context, ExactSettings, EBodyScript::Plain, Exact))
	{
		return;
	}

	const int32 NumFrames = Coalesced.GetNumFrames();
	LogValue(TEXT("ResimFrames"), NumFrames);
	LogValue(TEXT("ResimSteps"), Coalesced.Resim.NumSteps);
	LogValue(TEXT("UncoalescedResimSteps"), Exact.Resim.NumSteps);
	const bool bSameResim = Coalesced.NumOwnerResims >= 1 && Exact.NumOwnerResims == 1 && NumFrames >= 5 && Exact.GetNumFrames() == NumFrames && Exact.GetStartOffset() == Coalesced.GetStartOffset() && Exact.Resim.NumSteps == NumFrames;
	if (!Check(TEXT("COA-01.1"), bSameResim, FString::Printf(TEXT("both runs resimulate the same frames first: %d and %d resimulations, the first of %d and %d frames, starting %d and %d frames after the displaced one; the uncoalesced one takes %d steps"),
		Coalesced.NumOwnerResims, Exact.NumOwnerResims, NumFrames, Exact.GetNumFrames(), Coalesced.GetStartOffset(), Exact.GetStartOffset(), Exact.Resim.NumSteps)))
	{
		return;
	}

	FCoalescingSettings ExpectedSettings;
	const int32 ExpectedNumSteps = GetExpectedNumSteps(ExpectedSettings, NumFrames);
	Check(TEXT("COA-01.2"), Coalesced.Resim.NumSteps == ExpectedNumSteps && Coalesced.Resim.NumSteps < NumFrames && Coalesced.ResimRows.Num() == Coalesced.Resim.NumSteps,
		FString::Printf(TEXT("the resimulation of %d frames takes %d solver steps (%d rows), expected %d: one for the head frame and one for each group of up to three frames after it"), NumFrames, Coalesced.Resim.NumSteps, Coalesced.ResimRows.Num(), ExpectedNumSteps));

	/** The head frame is exact when the body enters it as in the uncoalesced run and leaves it as there: what the second solver step starts from is what the uncoalesced run has at the second frame. */
	const bool bHasRows = Coalesced.ResimRows.Num() >= 2 && Exact.ResimRows.Num() >= 2;
	const bool bSameStart = bHasRows && Coalesced.ResimRows[0].ServerFrame - Coalesced.DisplaceFrame == Exact.ResimRows[0].ServerFrame - Exact.DisplaceFrame
		&& Coalesced.ResimRows[0].Position == Exact.ResimRows[0].Position && Coalesced.ResimRows[0].LinearVelocity == Exact.ResimRows[0].LinearVelocity;
	const bool bSameAfterHead = bHasRows && Coalesced.ResimRows[1].Position == Exact.ResimRows[1].Position && Coalesced.ResimRows[1].LinearVelocity == Exact.ResimRows[1].LinearVelocity;
	const double AfterHeadDifferenceCm = bHasRows ? FVector::Dist(Coalesced.ResimRows[1].Position, Exact.ResimRows[1].Position) : TNumericLimits<double>::Max();
	const int32 SecondStepFrame = bHasRows ? Coalesced.ResimRows[1].ServerFrame - Coalesced.Resim.StartServerFrame : 0;
	LogValue(TEXT("AfterHeadDifferenceCm"), AfterHeadDifferenceCm);
	LogValue(TEXT("SecondStepFrameInResim"), SecondStepFrame);
	Check(TEXT("COA-01.3"), bSameStart && bSameAfterHead && SecondStepFrame > 1,
		FString::Printf(TEXT("the head frame is exact: the body starts the resimulation as in the uncoalesced run (%d) and the second solver step, which the coalesced run takes for frame %d of the resimulation, starts from the uncoalesced run's state after one frame bit for bit (%d, %.6f cm apart); a frame above 1 expected"),
			bSameStart ? 1 : 0, SecondStepFrame, bSameAfterHead ? 1 : 0, AfterHeadDifferenceCm));
}

void FNetPhysFlowCoalescingSpec::RunEndState(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPawn)
{
	using namespace UE::NetPhysics::Tests;

	FCoalescingSettings ExactSettings;
	ExactSettings.bCoalescing = false;
	FRun Coalesced;
	FRun Exact;
	TArray<FNetPhysPawnCallbackRow> PawnRows;
	const bool bRanCoalesced = bPawn ? RunPawn(Context, FCoalescingSettings(), Coalesced, PawnRows) : RunFreeBody(Context, FCoalescingSettings(), EBodyScript::Plain, Coalesced);
	if (!bRanCoalesced)
	{
		return;
	}
	Fixture.TearDown();
	const bool bRanExact = bPawn ? RunPawn(Context, ExactSettings, Exact, PawnRows) : RunFreeBody(Context, ExactSettings, EBodyScript::Plain, Exact);
	if (!bRanExact)
	{
		return;
	}

	const TCHAR* SetupCheckId = bPawn ? TEXT("COA-02b.1") : TEXT("COA-02a.1");
	const TCHAR* CeilingCheckId = bPawn ? TEXT("COA-02b.2") : TEXT("COA-02a.2");
	LogValue(TEXT("CoalescedResims"), Coalesced.NumOwnerResims);
	LogValue(TEXT("UncoalescedResims"), Exact.NumOwnerResims);
	LogValue(TEXT("CoalescedResimSteps"), Coalesced.Resim.NumSteps);
	LogValue(TEXT("CoalescedErrorToServerCm"), Coalesced.ErrorToServerCm);
	LogValue(TEXT("UncoalescedErrorToServerCm"), Exact.ErrorToServerCm);
	const bool bComparable = Coalesced.NumOwnerResims >= 1 && Exact.NumOwnerResims >= 1 && Coalesced.GetNumFrames() == Exact.GetNumFrames() && Coalesced.GetStartOffset() == Exact.GetStartOffset() && Coalesced.Resim.NumSteps < Exact.Resim.NumSteps;
	if (!Check(SetupCheckId, bComparable, FString::Printf(TEXT("both runs resimulate the same frames first, the coalesced one in fewer steps: %d and %d frames starting %d and %d frames after the displaced one, in %d and %d steps"),
		Coalesced.GetNumFrames(), Exact.GetNumFrames(), Coalesced.GetStartOffset(), Exact.GetStartOffset(), Coalesced.Resim.NumSteps, Exact.Resim.NumSteps)))
	{
		return;
	}

	const int32 NumFramesJudged = 40;
	int32 NumFramesCompared = 0;
	const double DifferenceCm = MeasureRunDifference(Coalesced, Exact, NumFramesJudged, NumFramesCompared);
	const double CeilingCm = bPawn ? MaxPawnDifferenceCm : MaxBodyDifferenceCm;
	LogValue(TEXT("DifferenceToUncoalescedCm"), DifferenceCm);
	LogValue(TEXT("FramesCompared"), NumFramesCompared);
	Check(CeilingCheckId, NumFramesCompared == NumFramesJudged && DifferenceCm <= CeilingCm,
		FString::Printf(TEXT("over the %d frames after the resimulation the owner is at most %.3f cm from where the uncoalesced run has it at the same frames (%d compared); ceiling %.2f cm"), NumFramesJudged, DifferenceCm, NumFramesCompared, CeilingCm));
}

void FNetPhysFlowCoalescingSpec::RunPawnInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bCoalescing)
{
	using namespace UE::NetPhysics::Tests;

	FCoalescingSettings Settings;
	Settings.bCoalescing = bCoalescing;
	FRun Run;
	TArray<FNetPhysPawnCallbackRow> OwnerRows;
	if (!RunPawn(Context, Settings, Run, OwnerRows))
	{
		return;
	}
	const int32 NumFrames = Run.GetNumFrames();
	LogValue(TEXT("OwnerResims"), Run.NumOwnerResims);
	LogValue(TEXT("ResimFrames"), NumFrames);
	LogValue(TEXT("ResimSteps"), Run.Resim.NumSteps);
	const int32 ExpectedNumSteps = GetExpectedNumSteps(FCoalescingSettings(), NumFrames);
	Check(TEXT("COA-03.1"), Run.NumOwnerResims >= 1 && NumFrames >= 5 && Run.Resim.NumSteps == ExpectedNumSteps && Run.ResimRows.Num() == Run.Resim.NumSteps,
		FString::Printf(TEXT("the owner's first resimulation of %d frames takes %d solver steps (%d rows), expected %d"), NumFrames, Run.Resim.NumSteps, Run.ResimRows.Num(), ExpectedNumSteps));
	if (Run.ResimRows.Num() == 0)
	{
		return;
	}

	/** What the owner built for each frame of the resimulation when it first simulated it, and what the resimulation applied on each of its steps. */
	TArray<float> BuiltByFrame;
	BuiltByFrame.Init(0.0f, NumFrames);
	TArray<int32> NumBuiltByFrame;
	NumBuiltByFrame.Init(0, NumFrames);
	TArray<float> AppliedByFrame;
	AppliedByFrame.Init(0.0f, NumFrames);
	TArray<int32> NumAppliedByFrame;
	NumAppliedByFrame.Init(0, NumFrames);
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		const int32 FrameIndex = Row.ServerFrame - Run.Resim.StartServerFrame;
		if (FrameIndex < 0 || FrameIndex >= NumFrames)
		{
			continue;
		}
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim)
		{
			BuiltByFrame[FrameIndex] = Row.Value;
			++NumBuiltByFrame[FrameIndex];
		}
		if (Row.Kind == ENetPhysPawnCallback::ApplyInput && Row.bIsResim && Row.Pass == Run.Pass)
		{
			AppliedByFrame[FrameIndex] = Row.Value;
			++NumAppliedByFrame[FrameIndex];
		}
	}

	int32 NumStepsWithOneInput = 0;
	int32 NumInputsOffSteps = 0;
	int32 NumStepsWithMergedInput = 0;
	int32 NumStepsWhereMergeShows = 0;
	int32 NumStepsWithScaledTime = 0;
	int32 NumStepsLongerThanAFrame = 0;
	int32 NumFramesWithoutBuiltInput = 0;
	int32 PreviousFrameIndex = -1;
	TArray<bool> bIsStepFrame;
	bIsStepFrame.Init(false, NumFrames);
	for (int32 StepIndex = 0; StepIndex < Run.ResimRows.Num(); ++StepIndex)
	{
		const FNetPhysStateRow& StepRow = Run.ResimRows[StepIndex];
		const int32 FrameIndex = StepRow.ServerFrame - Run.Resim.StartServerFrame;
		bIsStepFrame[FrameIndex] = true;
		NumStepsWithOneInput += NumAppliedByFrame[FrameIndex] == 1 ? 1 : 0;

		/** The step stands for the frames after the previous step's up to its own: its input is the merge of theirs, which for the pawn's input is the largest. */
		float LargestBuilt = 0.0f;
		for (int32 MergedIndex = PreviousFrameIndex + 1; MergedIndex <= FrameIndex; ++MergedIndex)
		{
			LargestBuilt = FMath::Max(LargestBuilt, BuiltByFrame[MergedIndex]);
			NumFramesWithoutBuiltInput += NumBuiltByFrame[MergedIndex] == 1 ? 0 : 1;
		}
		NumStepsWithMergedInput += (NumAppliedByFrame[FrameIndex] == 1 && AppliedByFrame[FrameIndex] == LargestBuilt) ? 1 : 0;
		NumStepsWhereMergeShows += LargestBuilt != BuiltByFrame[FrameIndex] ? 1 : 0;

		const int32 NumFramesInStep = FrameIndex - PreviousFrameIndex;
		const float ExpectedStepSeconds = Fixture.GetStepSeconds() * static_cast<float>(NumFramesInStep);
		NumStepsWithScaledTime += FMath::IsNearlyEqual(StepRow.StepSeconds, ExpectedStepSeconds, 1.0e-6f) ? 1 : 0;
		NumStepsLongerThanAFrame += NumFramesInStep > 1 ? 1 : 0;
		PreviousFrameIndex = FrameIndex;
	}
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		NumInputsOffSteps += bIsStepFrame[FrameIndex] ? 0 : NumAppliedByFrame[FrameIndex];
	}
	LogValue(TEXT("StepsWhereMergeShows"), NumStepsWhereMergeShows);
	LogValue(TEXT("StepsLongerThanAFrame"), NumStepsLongerThanAFrame);

	const int32 NumSteps = Run.ResimRows.Num();
	Check(TEXT("COA-03.2"), NumStepsWithOneInput == NumSteps && NumInputsOffSteps == 0 && NumFramesWithoutBuiltInput == 0,
		FString::Printf(TEXT("the resimulation applies one input on %d of its %d solver steps and %d on frames it skips, expected one on every step and none on a skipped frame; %d of its frames have no single forward-built input to compare with"), NumStepsWithOneInput, NumSteps, NumInputsOffSteps, NumFramesWithoutBuiltInput));
	Check(TEXT("COA-03.3"), NumStepsWithMergedInput == NumSteps && NumStepsWhereMergeShows >= 1,
		FString::Printf(TEXT("on %d of the %d solver steps the input applied is the merge of the inputs the owner built for the frames the step stands for, expected every step; on %d steps that merge is not the step frame's own input, at least one expected"), NumStepsWithMergedInput, NumSteps, NumStepsWhereMergeShows));
	Check(TEXT("COA-03.4"), NumStepsWithScaledTime == NumSteps && NumStepsLongerThanAFrame >= 1,
		FString::Printf(TEXT("on %d of the %d solver steps a sim callback is given the fixed step times the number of frames the step stands for, expected every step; %d steps stand for more than one frame, at least one expected"), NumStepsWithScaledTime, NumSteps, NumStepsLongerThanAFrame));
}

void FNetPhysFlowCoalescingSpec::RunScheduledCommands(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FRun Run;
	if (!RunFreeBody(Context, FCoalescingSettings(), EBodyScript::ScheduledCommands, Run))
	{
		return;
	}
	const int32 NumFrames = Run.GetNumFrames();
	const int32 ExpectedNumSteps = GetExpectedNumSteps(FCoalescingSettings(), NumFrames);
	LogValue(TEXT("OwnerResims"), Run.NumOwnerResims);
	if (!Check(TEXT("COA-04.1"), Run.NumOwnerResims >= 1 && NumFrames >= 5 && Run.Resim.NumSteps == ExpectedNumSteps && Run.ResimRows.Num() == Run.Resim.NumSteps,
		FString::Printf(TEXT("the owner's first resimulation of %d frames takes %d solver steps, expected %d"), NumFrames, Run.Resim.NumSteps, ExpectedNumSteps)))
	{
		return;
	}

	TArray<bool> bIsStepFrame;
	bIsStepFrame.Init(false, NumFrames);
	for (const FNetPhysStateRow& StepRow : Run.ResimRows)
	{
		bIsStepFrame[StepRow.ServerFrame - Run.Resim.StartServerFrame] = true;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	int32 NumCommandsOnSkippedFrames = 0;
	int32 NumCommandsOnStepFrames = 0;
	int32 NumRunForwardOnce = 0;
	int32 NumSkippedRunOnceInResim = 0;
	int32 NumStepRunOnceInResim = 0;
	int32 NumOutsideRunInResim = 0;
	for (int32 CommandIndex = 0; CommandIndex < Run.CommandIds.Num(); ++CommandIndex)
	{
		const int32 CommandFrame = Run.CommandFrames[CommandIndex];
		const TArray<FNetPhysCommandRun> Runs = Recorder.GetCommandRuns(OwnerWorld, Run.CommandIds[CommandIndex]);
		int32 NumForwardOnFrame = 0;
		int32 NumForwardElsewhere = 0;
		int32 NumResimOnFrame = 0;
		int32 NumResimElsewhere = 0;
		for (const FNetPhysCommandRun& CommandRun : Runs)
		{
			/** The runs judged are those of the forward pass and of the first resimulation; a later resimulation over the frame is another pass with a run of its own. */
			const bool bOnFrame = CommandRun.ServerFrame == CommandFrame;
			const bool bInFirstResim = CommandRun.bDuringResim && CommandRun.Pass == Run.Pass;
			NumForwardOnFrame += (!CommandRun.bDuringResim && bOnFrame) ? 1 : 0;
			NumForwardElsewhere += (!CommandRun.bDuringResim && !bOnFrame) ? 1 : 0;
			NumResimOnFrame += (bInFirstResim && bOnFrame) ? 1 : 0;
			NumResimElsewhere += (bInFirstResim && !bOnFrame) ? 1 : 0;
			RecorderHash.Add(CommandIndex);
			RecorderHash.Add(CommandRun.ServerFrame - Run.DisplaceFrame);
			RecorderHash.Add(CommandRun.Pass);
		}
		NumRunForwardOnce += (NumForwardOnFrame == 1 && NumForwardElsewhere == 0) ? 1 : 0;
		const int32 FrameIndex = CommandFrame - Run.Resim.StartServerFrame;
		const bool bRanOnceInResim = NumResimOnFrame == 1 && NumResimElsewhere == 0;
		if (FrameIndex < 0 || FrameIndex >= NumFrames)
		{
			NumOutsideRunInResim += (NumResimOnFrame + NumResimElsewhere) > 0 ? 1 : 0;
		}
		else if (bIsStepFrame[FrameIndex])
		{
			++NumCommandsOnStepFrames;
			NumStepRunOnceInResim += bRanOnceInResim ? 1 : 0;
		}
		else
		{
			++NumCommandsOnSkippedFrames;
			NumSkippedRunOnceInResim += bRanOnceInResim ? 1 : 0;
		}
	}
	LogValue(TEXT("CommandsOnSkippedFrames"), NumCommandsOnSkippedFrames);
	LogValue(TEXT("CommandsOnStepFrames"), NumCommandsOnStepFrames);

	Check(TEXT("COA-04.2"), NumRunForwardOnce == Run.CommandIds.Num(), FString::Printf(TEXT("%d of the %d scheduled commands ran once, on their frame, when the owner first simulated it; every one expected"), NumRunForwardOnce, Run.CommandIds.Num()));
	Check(TEXT("COA-04.3"), NumCommandsOnSkippedFrames >= 4 && NumSkippedRunOnceInResim == NumCommandsOnSkippedFrames,
		FString::Printf(TEXT("%d of the %d commands scheduled on frames the resimulation skipped ran once in it, on their own frame; every one expected, of at least four"), NumSkippedRunOnceInResim, NumCommandsOnSkippedFrames));
	Check(TEXT("COA-04.4"), NumStepRunOnceInResim == NumCommandsOnStepFrames && NumOutsideRunInResim == 0,
		FString::Printf(TEXT("%d of the %d commands scheduled on frames the resimulation solved ran once in it, every one expected; %d commands of frames outside it ran in it, none expected"), NumStepRunOnceInResim, NumCommandsOnStepFrames, NumOutsideRunInResim));
}

void FNetPhysFlowCoalescingSpec::RunLaterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FCoalescingSettings Settings;
	Settings.WriteHistory = true;
	FRun Run;
	if (!RunFreeBody(Context, Settings, EBodyScript::LaterResim, Run))
	{
		return;
	}
	const int32 NumFrames = Run.GetNumFrames();
	const int32 ExpectedNumSteps = GetExpectedNumSteps(Settings, NumFrames);
	LogValue(TEXT("OwnerResims"), Run.NumOwnerResims);
	LogValue(TEXT("ErrorToServerCm"), Run.ErrorToServerCm);
	Check(TEXT("COA-05a.2"), NumFrames >= 5 && Run.Resim.NumSteps == ExpectedNumSteps, FString::Printf(TEXT("the first resimulation of %d frames takes %d solver steps, expected %d"), NumFrames, Run.Resim.NumSteps, ExpectedNumSteps));

	const int32 LaterStartInFirst = Run.LaterResim.StartServerFrame - Run.Resim.StartServerFrame;
	const int32 LaterNumFrames = Run.LaterResim.HeadLocalFrame != INDEX_NONE ? Run.LaterResim.HeadLocalFrame - Run.LaterResim.StartLocalFrame : 0;
	LogValue(TEXT("LaterResimStartInFirst"), LaterStartInFirst);
	LogValue(TEXT("LaterResimSteps"), Run.LaterResim.NumSteps);
	Check(TEXT("COA-05a.3"), Run.NumOwnerResims == 2 && LaterStartInFirst == 2 && LaterNumFrames > NumFrames && Run.LaterResim.NumSteps == LaterNumFrames,
		FString::Printf(TEXT("the owner resimulated %d times, twice expected; the later resimulation starts on frame %d of the first, a frame the first skipped (2 expected), and steps every one of its %d frames in %d steps"), Run.NumOwnerResims, LaterStartInFirst, LaterNumFrames, Run.LaterResim.NumSteps));
	Check(TEXT("COA-05a.4"), Run.ErrorToServerCm <= ToleranceCm, FString::Printf(TEXT("after the later resimulation the owner is %.3f cm from the server at the same server frame; tolerance %.1f cm"), Run.ErrorToServerCm, ToleranceCm));
}

void FNetPhysFlowCoalescingSpec::RunOneCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, TOptional<bool> WriteHistory)
{
	using namespace UE::NetPhysics::Tests;

	FCoalescingSettings Settings;
	Settings.WriteHistory = WriteHistory;
	FRun Run;
	if (!RunFreeBody(Context, Settings, EBodyScript::Plain, Run))
	{
		return;
	}
	const FString FirstCheckId = FString::Printf(TEXT("%s.1"), IdPrefix);
	const FString CountCheckId = FString::Printf(TEXT("%s.2"), IdPrefix);
	const int32 NumFrames = Run.GetNumFrames();
	const int32 ExpectedNumSteps = GetExpectedNumSteps(Settings, NumFrames);
	LogValue(TEXT("OwnerResims"), Run.NumOwnerResims);
	LogValue(TEXT("OwnerResimsInLast30Frames"), Run.NumLateResims);
	LogValue(TEXT("ErrorToServerCm"), Run.ErrorToServerCm);
	Check(*FirstCheckId, NumFrames >= 5 && Run.Resim.NumSteps == ExpectedNumSteps, FString::Printf(TEXT("the first resimulation of %d frames takes %d solver steps, expected %d"), NumFrames, Run.Resim.NumSteps, ExpectedNumSteps));
	/** The body is displaced once and nothing else diverges: what a coalesced resimulation leaves in the history must not read as a new divergence when the server's states of those frames arrive. */
	Check(*CountCheckId, Run.NumOwnerResims == 1 && Run.NumLateResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times in the %d frames after one displacement, %d of them in the last 30 frames; one resimulation expected and none that late"), Run.NumOwnerResims, NumFramesKept, Run.NumLateResims));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
