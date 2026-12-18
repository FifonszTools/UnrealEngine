// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, the solver and resimulation variables: whether a run repeats under each combination of them, and what a network run does with a fault lever pulled. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLeversSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What a lever case pins of the scene it ran: the owner's and the observer's resimulations and how far the clients rest from the server. */
	struct FLeverPins
	{
		int32 NumOwnerResims = 0;
		int32 NumObserverResims = 0;
		/** True: the clients end within the convergence bound; false: the worst client rests RestCm from the server, within a factor of 1.5. */
		bool bConverges = true;
		double RestCm = 0.0;
	};

	UE::NetPhysics::Tests::RobustScenes::FSceneOptions MakeSceneOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars) const;
	/** The push scene with the box moved 50 cm aside on the owner, run twice on the given variables: the two runs give the same recorder rows and the clients converge. bSameAsDefaults pins whether those rows are the rows of a run with every variable at its default. */
	void RunRepeatsUnder(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, bool bSameAsDefaults);
	/** Defines the case and, when its bodies do not rest where the server has them, the case "<id>r" that judges the rest too; Body is given the id it runs as. */
	void CaseWithRest(const TCHAR* CaseId, const FString& Title, TFunction<void(const TCHAR*)> Body);
	/** The hold scene with the pawn moved 50 cm aside on the owner, run on the given levers and held against the pins. */
	void RunLever(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, const FLeverPins& Pins);
	void RunAsyncForcedOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	static FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix);

	static constexpr double DisplacementCm = 50.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustLeversSpec)

void FNetPhysRobustLeversSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		/** The six combinations of the solver's determinism switch and the parallel mode of its constraint groups (the variable the island groups' parallel mode was renamed to). */
		static const TCHAR* const SolverCaseIds[] = { TEXT("ROB-12a"), TEXT("ROB-12b"), TEXT("ROB-12c"), TEXT("ROB-12d"), TEXT("ROB-12e"), TEXT("ROB-12f") };
		for (int32 Deterministic = 0; Deterministic < 2; ++Deterministic)
		{
			for (int32 ParallelMode = 0; ParallelMode < 3; ++ParallelMode)
			{
				CaseWithRest(SolverCaseIds[Deterministic * 3 + ParallelMode], FString::Printf(TEXT("A run repeats with solver determinism %d and constraint group parallel mode %d"), Deterministic, ParallelMode), [this, Context, Deterministic, ParallelMode](const TCHAR* CaseId)
				{
					const FNetPhysCVarOverride CVars[] =
					{
						{ TEXT("p.Chaos.Solver.Deterministic"), FString::FromInt(Deterministic) },
						{ TEXT("p.Chaos.Solver.ConstraintGroups.ParallelMode"), FString::FromInt(ParallelMode) },
					};
					RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
				});
			}
		}

		CaseWithRest(TEXT("ROB-12g"), TEXT("A run repeats with the rewind data optimization off"), [this, Context](const TCHAR* CaseId)
		{
			/** Characterization: without the optimization the owner corrects the moved box in two resimulations instead of one and rests 0.5 cm from the server instead of 5.7 cm. */
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.RewindDataOptimization"), TEXT("0") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ false);
		});

		CaseWithRest(TEXT("ROB-12h"), TEXT("A run repeats with unchanged properties skipped in the rewind for followers"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.RewindSkipUnchangedProperties"), TEXT("1") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12i"), TEXT("A run repeats with unchanged properties skipped in the rewind for every particle"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.RewindSkipUnchangedProperties"), TEXT("2") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12j"), TEXT("A run repeats with unchanged non-frequent data skipped in the rewind"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.RewindSkipUnchangedProperties"), TEXT("2") }, { TEXT("p.Resim.RewindSkipUnchangedNonFrequentData"), TEXT("1") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12k"), TEXT("A run repeats with particles marked dirty in the rewind only on a change"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.RewindSkipUnchangedProperties"), TEXT("2") }, { TEXT("p.Resim.RewindMarkDirtyOnlyOnChange"), TEXT("1") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12l"), TEXT("A run repeats with empty object state updates skipped"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.SkipEmptyObjectStateUpdate"), TEXT("1") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12m"), TEXT("A run repeats with particle view updates deferred"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.DeferParticleViewUpdates"), TEXT("1") } };
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		CaseWithRest(TEXT("ROB-12n"), TEXT("A run repeats with every opt-in rewind optimization on"), [this, Context](const TCHAR* CaseId)
		{
			const FNetPhysCVarOverride CVars[] =
			{
				{ TEXT("p.Resim.RewindSkipUnchangedProperties"), TEXT("2") },
				{ TEXT("p.Resim.RewindSkipUnchangedNonFrequentData"), TEXT("1") },
				{ TEXT("p.Resim.RewindMarkDirtyOnlyOnChange"), TEXT("1") },
				{ TEXT("p.Resim.SkipEmptyObjectStateUpdate"), TEXT("1") },
				{ TEXT("p.Resim.DeferParticleViewUpdates"), TEXT("1") },
			};
			RunRepeatsUnder(Context, CaseId, CVars, /*bSameAsDefaults*/ true);
		});

		Case(TEXT("ROB-13 A divergence is corrected with no fault lever pulled"), [this, Context]()
		{
			RunLever(Context, TEXT("ROB-13"), TConstArrayView<FNetPhysCVarOverride>(), FLeverPins{ 1, 2, true, 0.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13a Resimulation skipped by the fault lever"), [this, Context]()
		{
			/** Characterization: nothing corrects a Resimulation body while resimulation is skipped; the pawn moved 50 cm aside on its owner stays there. */
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.ForceSkipResim"), TEXT("1") } };
			RunLever(Context, TEXT("ROB-13a"), CVars, FLeverPins{ 0, 0, false, 50.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13b The desync test skipped"), [this, Context]()
		{
			/** The body a target replaced on the first step of a resimulation is recorded again without the test, so one and two resimulations do as with the test on. */
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.SkipDesyncTest"), TEXT("1") } };
			RunLever(Context, TEXT("ROB-13b"), CVars, FLeverPins{ 1, 2, true, 0.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13c No resimulation from an incomplete history"), [this, Context]()
		{
			/** Characterization: with the server's states in the history the lever changes nothing. */
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.IncompleteHistory"), TEXT("0") } };
			RunLever(Context, TEXT("ROB-13c"), CVars, FLeverPins{ 1, 2, true, 0.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13d Resimulation skipped and the desync test skipped"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.ForceSkipResim"), TEXT("1") }, { TEXT("p.SkipDesyncTest"), TEXT("1") } };
			RunLever(Context, TEXT("ROB-13d"), CVars, FLeverPins{ 0, 0, false, 50.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13e The desync test skipped and no resimulation from an incomplete history"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.SkipDesyncTest"), TEXT("1") }, { TEXT("p.Resim.IncompleteHistory"), TEXT("0") } };
			RunLever(Context, TEXT("ROB-13e"), CVars, FLeverPins{ 1, 2, true, 0.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13f All three resimulation levers pulled"), [this, Context]()
		{
			const FNetPhysCVarOverride CVars[] = { { TEXT("p.Resim.ForceSkipResim"), TEXT("1") }, { TEXT("p.SkipDesyncTest"), TEXT("1") }, { TEXT("p.Resim.IncompleteHistory"), TEXT("0") } };
			RunLever(Context, TEXT("ROB-13f"), CVars, FLeverPins{ 0, 0, false, 50.0 });
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-13g Async physics forced off during play and on again"), [this, Context]()
		{
			RunAsyncForcedOff(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysRobustLeversSpec::CaseWithRest(const TCHAR* CaseId, const FString& Title, TFunction<void(const TCHAR*)> Body)
{
	using namespace UE::NetPhysics::Tests;

	Case(FString::Printf(TEXT("%s %s"), CaseId, *Title), [Body, CaseId]() { Body(CaseId); }, ENetPhysHostCapability::Pawn);
	if (RestRule::HasRestCaseOfItsOwn(CaseId))
	{
		const FString RestId = FString(CaseId) + TEXT("r");
		Case(FString::Printf(TEXT("%s %s, the bodies rest where the server has them"), *RestId, *Title), [Body, RestId]() { Body(*RestId); }, ENetPhysHostCapability::Pawn);
	}
}

FString FNetPhysRobustLeversSpec::MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

UE::NetPhysics::Tests::RobustScenes::FSceneOptions FNetPhysRobustLeversSpec::MakeSceneOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars) const
{
	UE::NetPhysics::Tests::RobustScenes::FSceneOptions Options;
	Options.Fixture = MakeFixtureOptions(Context);
	Options.Fixture.CVars.Append(CVars.GetData(), CVars.Num());
	Options.RowPath = GetTestFullName();
	Options.NumWarmUpSteps = 0;
	Options.OwnerDisplacementCm = DisplacementCm;
	return Options;
}

void FNetPhysRobustLeversSpec::RunRepeatsUnder(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, bool bSameAsDefaults)
{
	using namespace UE::NetPhysics::Tests;

	RobustScenes::FSceneOptions DefaultOptions = MakeSceneOptions(Context, TConstArrayView<FNetPhysCVarOverride>());
	DefaultOptions.NumTailSteps = 60;
	const RobustScenes::FSceneResult Defaults = RobustScenes::RunPushBox(Fixture, *this, DefaultOptions);
	Fixture.TearDown();
	RobustScenes::FSceneOptions Options = MakeSceneOptions(Context, CVars);
	Options.NumTailSteps = 60;
	const RobustScenes::FRepeatResult Repeat = RobustScenes::RunRepeated(Fixture, 2, [this, &Options]()
	{
		return RobustScenes::RunPushBox(Fixture, *this, Options);
	});
	const RobustScenes::FSceneResult& First = Repeat.First;
	LogValue(TEXT("RunsDifferentFromFirst"), Repeat.NumDifferent);
	LogValue(TEXT("OwnerResims"), First.NumResims[RobustScenes::OwnerClient]);
	LogValue(TEXT("ObserverResims"), First.NumResims[RobustScenes::ObserverClient]);
	LogValue(TEXT("WorstRestCm"), First.WorstRestCm);
	LogValue(TEXT("OwnerMaxFirstBeliefCm"), First.MaxFirstBeliefCm[RobustScenes::OwnerClient]);
	LogValue(TEXT("ServerBoxTravelCm"), First.ServerTravelCm);
	if (!Check(*MakeId(CaseId, TEXT("Script")), Defaults.bSetUp && Repeat.NumRan == 2 && First.ServerTravelCm > 100.0 && First.NumResims[RobustScenes::OwnerClient] >= 1,
		FString::Printf(TEXT("the scene ran %d of 2 times; in the first run the server's box went %.1f cm (more than 100 cm expected) and the owner resimulated %d times for a box moved %.0f cm aside on it (at least once expected)"), Repeat.NumRan, First.ServerTravelCm, First.NumResims[RobustScenes::OwnerClient], DisplacementCm)))
	{
		return;
	}
	Check(*MakeId(CaseId, TEXT("1")), First.NumHashedRows > 0 && Repeat.NumDifferent == 0,
		FString::Printf(TEXT("the second run gave %s recorder rows than the first (the same expected); hash, rows, owner and observer resims per run: %s"), Repeat.NumDifferent == 0 ? TEXT("the same") : TEXT("other"), *Repeat.Runs));
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*MakeId(CaseId, TEXT("2")), First.bConverged,
			FString::Printf(TEXT("over the last %d server frames the clients are at most %.3f cm from the server (every frame compared: %d; bound %.1f cm)"), RobustScenes::NumConvergedFrames, First.WorstRestCm, First.bAllFramesCompared ? 1 : 0, First.RestBoundCm));
	}
	/** Characterization: which of the variables change what a run gives, and which leave every recorded row as it is. */
	const bool bIsSameAsDefaults = First.Hash == Defaults.Hash && First.NumHashedRows == Defaults.NumHashedRows;
	LogValue(TEXT("SameRowsAsDefaults"), bIsSameAsDefaults ? 1.0 : 0.0);
	LogValue(TEXT("DefaultsOwnerResims"), Defaults.NumResims[RobustScenes::OwnerClient]);
	LogValue(TEXT("DefaultsWorstRestCm"), Defaults.WorstRestCm);
	Check(*MakeId(CaseId, TEXT("3")), bIsSameAsDefaults == bSameAsDefaults,
		FString::Printf(TEXT("the rows are %s the rows of a run with every variable at its default (pinned: %s); owner resims %d against %d, clients at rest %.3f cm against %.3f cm from the server"), bIsSameAsDefaults ? TEXT("the same as") : TEXT("other than"), bSameAsDefaults ? TEXT("the same") : TEXT("other"),
			First.NumResims[RobustScenes::OwnerClient], Defaults.NumResims[RobustScenes::OwnerClient], First.WorstRestCm, Defaults.WorstRestCm));
	RecorderHash.Add(First.NumHashedRows);
	RecorderHash.Add(static_cast<double>(First.Hash >> 11));
}

void FNetPhysRobustLeversSpec::RunLever(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, const FLeverPins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	const RobustScenes::FSceneOptions Options = MakeSceneOptions(Context, CVars);
	const RobustScenes::FSceneResult Result = RobustScenes::RunPawnHold(Fixture, *this, Options);
	if (!Result.bSetUp)
	{
		return;
	}
	LogValue(TEXT("OwnerResims"), Result.NumResims[RobustScenes::OwnerClient]);
	LogValue(TEXT("ObserverResims"), Result.NumResims[RobustScenes::ObserverClient]);
	LogValue(TEXT("WorstRestCm"), Result.WorstRestCm);
	LogValue(TEXT("AllFramesCompared"), Result.bAllFramesCompared ? 1.0 : 0.0);
	LogValue(TEXT("OwnerMaxFirstBeliefCm"), Result.MaxFirstBeliefCm[RobustScenes::OwnerClient]);
	LogValue(TEXT("ObserverMaxFirstBeliefCm"), Result.MaxFirstBeliefCm[RobustScenes::ObserverClient]);
	LogValue(TEXT("OwnerMaxHeadCorrectionCm"), Result.MaxHeadCorrectionCm[RobustScenes::OwnerClient]);
	LogValue(TEXT("ServerPawnTravelCm"), Result.ServerTravelCm);
	if (!Check(*MakeId(CaseId, TEXT("Script")), Result.ServerTravelCm > 500.0, FString::Printf(TEXT("on the server the pawn went %.1f cm along its input (more than 500 cm expected)"), Result.ServerTravelCm)))
	{
		return;
	}
	/** Characterization: the counts and the rest distance are pinned as the first clean run measured them. */
	Check(*MakeId(CaseId, TEXT("1")), Result.NumResims[RobustScenes::OwnerClient] == Pins.NumOwnerResims && Result.NumResims[RobustScenes::ObserverClient] == Pins.NumObserverResims,
		FString::Printf(TEXT("for a pawn moved %.0f cm aside on its owner the owner resimulated %d times and the observer %d times (pinned: %d and %d)"), DisplacementCm, Result.NumResims[RobustScenes::OwnerClient], Result.NumResims[RobustScenes::ObserverClient], Pins.NumOwnerResims, Pins.NumObserverResims));
	if (Pins.bConverges)
	{
		Check(*MakeId(CaseId, TEXT("2")), Result.bConverged,
			FString::Printf(TEXT("over the last %d server frames the clients are at most %.3f cm from the server (every frame compared: %d; bound %.1f cm)"), RobustScenes::NumConvergedFrames, Result.WorstRestCm, Result.bAllFramesCompared ? 1 : 0, Result.RestBoundCm));
	}
	else
	{
		Check(*MakeId(CaseId, TEXT("2")), Result.bAllFramesCompared && Result.WorstRestCm >= Pins.RestCm / 1.5 && Result.WorstRestCm <= Pins.RestCm * 1.5,
			FString::Printf(TEXT("over the last %d server frames the farthest client is %.3f cm from the server (pinned at %.1f cm, within a factor of 1.5: the divergence is never corrected)"), RobustScenes::NumConvergedFrames, Result.WorstRestCm, Pins.RestCm));
	}
	RecorderHash.Add(Result.NumHashedRows);
	RecorderHash.Add(static_cast<double>(Result.Hash >> 11));
}

void FNetPhysRobustLeversSpec::RunAsyncForcedOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(-1000.0, 0.0, RobustScenes::RestZ);
	PawnParams.OwnerClient = RobustScenes::OwnerClient;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!RobustScenes::Private::FinishSetUp(Fixture, *this, Pawn))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(RobustScenes::ObserverClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const double StartX = RobustScenes::Private::GetServerX(Recorder, Pawn);

	Host.SetPawnMoveInput(Pawn, FVector2D(0.5, 0.0));
	Fixture.TickFrames(30);
	const double XBeforeOff = RobustScenes::Private::GetServerX(Recorder, Pawn);
	const int32 ResimsBeforeOff[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	Fixture.GetSettings().SetInt(TEXT("p.ForceDisableAsyncPhysics"), 1);
	Fixture.ResetStatusSummaries();
	Fixture.TickFrames(60);
	int32 NumWorldsOnFixedStepWhileOff = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumWorldsOnFixedStepWhileOff += FNetPhysFixture::UsesFixedStep(Fixture.GetWorld(WorldIndex)) ? 1 : 0;
	}
	const double XWhileOff = RobustScenes::Private::GetServerX(Recorder, Pawn);
	const FNetPhysBodyStatusSummary OwnerSummary = Fixture.GetStatusSummary(Pawn, RobustScenes::OwnerClient);
	const int32 ResimsWhileOff[2] = { Recorder.NumResims(OwnerWorld) - ResimsBeforeOff[0], Recorder.NumResims(ObserverWorld) - ResimsBeforeOff[1] };
	LogValue(TEXT("WorldsOnFixedStepWhileOff"), NumWorldsOnFixedStepWhileOff);
	LogValue(TEXT("ServerTravelBeforeOffCm"), XBeforeOff - StartX);
	LogValue(TEXT("ServerTravelWhileOffCm"), XWhileOff - XBeforeOff);
	LogValue(TEXT("OwnerResimsWhileOff"), ResimsWhileOff[0]);
	LogValue(TEXT("ObserverResimsWhileOff"), ResimsWhileOff[1]);
	LogValue(TEXT("OwnerFallbackReasonsSeenWhileOff"), OwnerSummary.FallbackReasonsSeen);
	LogValue(TEXT("OwnerEffectiveModesSeenWhileOff"), OwnerSummary.EffectiveModesSeen);
	LogValue(TEXT("OwnerOffsetAssignedWhileOff"), Fixture.IsTickOffsetAssigned(RobustScenes::OwnerClient) ? 1.0 : 0.0);

	Fixture.GetSettings().SetInt(TEXT("p.ForceDisableAsyncPhysics"), 0);
	Fixture.TickFrames(30);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickFrames(150);
	int32 NumWorldsOnFixedStepAfter = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumWorldsOnFixedStepAfter += FNetPhysFixture::UsesFixedStep(Fixture.GetWorld(WorldIndex)) ? 1 : 0;
	}
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
	int32 NumOwnerFrames = 0;
	const double OwnerErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumOwnerFrames);
	int32 NumObserverFrames = 0;
	const double ObserverErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Pawn.Index, LastServerFrame - RobustScenes::NumConvergedFrames + 1, LastServerFrame, ENetPhysPass::Last, NumObserverFrames);
	LogValue(TEXT("WorldsOnFixedStepAfter"), NumWorldsOnFixedStepAfter);
	LogValue(TEXT("ServerTravelCm"), RobustScenes::Private::GetServerX(Recorder, Pawn) - StartX);
	LogValue(TEXT("ServerFramesInAll"), LastServerFrame - StartFrame + 1);
	LogValue(TEXT("OwnerErrorAfterCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorAfterCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerFramesComparedAfter"), NumOwnerFrames);
	LogValue(TEXT("ObserverFramesComparedAfter"), NumObserverFrames);
	LogValue(TEXT("OwnerResimsInAll"), Recorder.NumResims(OwnerWorld) - ResimsBeforeOff[0]);
	LogValue(TEXT("ObserverResimsInAll"), Recorder.NumResims(ObserverWorld) - ResimsBeforeOff[1]);
	if (!Check(TEXT("ROB-13g.Script"), XBeforeOff - StartX > 50.0 && XWhileOff - XBeforeOff > 200.0, FString::Printf(TEXT("on the server the pawn went %.1f cm in the second before async physics was forced off and %.1f cm in the two seconds it was off (more than 50 cm and 200 cm expected)"), XBeforeOff - StartX, XWhileOff - XBeforeOff)))
	{
		return;
	}
	/** Characterization: the lever takes effect during play, in every world, and is undone by setting it back. */
	Check(TEXT("ROB-13g.1"), NumWorldsOnFixedStepWhileOff == 0 && NumWorldsOnFixedStepAfter == Fixture.NumWorlds(),
		FString::Printf(TEXT("with async physics forced off %d of %d solvers step with a fixed step, and %d after it is allowed again (pinned: none, then all)"), NumWorldsOnFixedStepWhileOff, Fixture.NumWorlds(), NumWorldsOnFixedStepAfter));
	/** Characterization: while no solver has a fixed step no client resimulates, and the owner's status goes on reading Resimulation with no fallback reason. */
	Check(TEXT("ROB-13g.2"), ResimsWhileOff[0] == 0 && ResimsWhileOff[1] == 0 && OwnerSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation) && OwnerSummary.FallbackReasonsSeen == (1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None)),
		FString::Printf(TEXT("while async physics is forced off the owner resimulated %d times and the observer %d times, and the owner's status of the pawn read effective modes 0x%x and fallback reasons 0x%x (pinned: no resimulation, Resimulation alone, no reason)"), ResimsWhileOff[0], ResimsWhileOff[1], OwnerSummary.EffectiveModesSeen, OwnerSummary.FallbackReasonsSeen));
	Check(TEXT("ROB-13g.3"), NumOwnerFrames == RobustScenes::NumConvergedFrames && NumObserverFrames == RobustScenes::NumConvergedFrames && OwnerErrorCm <= RobustScenes::ConvergedCm && ObserverErrorCm <= RobustScenes::ConvergedCm,
		FString::Printf(TEXT("five seconds after async physics is allowed again the owner is at most %.3f cm and the observer %.3f cm from the server over the last %d server frames (%d and %d frames compared; bound %.1f cm)"), OwnerErrorCm, ObserverErrorCm, RobustScenes::NumConvergedFrames, NumOwnerFrames, NumObserverFrames, RobustScenes::ConvergedCm));
	RecorderHash.Add(NumWorldsOnFixedStepWhileOff);
	RecorderHash.Add(NumWorldsOnFixedStepAfter);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
