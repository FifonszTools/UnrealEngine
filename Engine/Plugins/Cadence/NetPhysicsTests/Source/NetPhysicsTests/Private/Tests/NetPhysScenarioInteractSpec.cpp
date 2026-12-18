// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysRestRule.h"
#include "NetPhysScenarioFrameRatio.h"
#include "NetPhysScenarioInteractCeilings.h"
#include "NetPhysScenarioParity.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Interact: a player's pawn against simulated bodies, the whole flow from the owner's input to what a second client sees. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioInteractSpec, "Scenario.Interact", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up with a floor; false when the fixture could not run the case. */
	bool SetUpFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	/** Ticks until every client is synced, every body is in every world and every pawn is controlled by its owner, then lets the scene settle. */
	bool FinishSetUp(TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Pawns);
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnBox(const FVector& Location, const FVector& HalfExtent, float MassKg, EPhysicsReplicationMode Mode);
	/** A box that is not simulated: a wall or a pivot. */
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnFixedBox(const FVector& Location, const FVector& HalfExtent);
	/** The phases press, steady, release and tail, with each pawn's input held through the first two. */
	void RunDrivePhases(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Pawns, TConstArrayView<FVector2D> Inputs, int32 TailFrames);
	/** The first server frame in the range on which one world had the body DistanceCm or more from RestPosition, measured along the floor; INDEX_NONE without one. */
	int32 FindFirstMoveFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::ENetPhysPass Pass, const FVector& RestPosition, double DistanceCm, int32 FromServerFrame, int32 ToServerFrame) const;
	/** The first server frame in the range on which one world had the body awake; INDEX_NONE without one. */
	int32 FindFirstAwakeFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::ENetPhysPass Pass, int32 FromServerFrame, int32 ToServerFrame) const;
	/** The server's newest row of a body; false without one. */
	bool FindLatestServerState(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const;
	bool IsAsleepEverywhere(UE::NetPhysics::Tests::FNetPhysBodyId Body) const;
	/** Judges the scenario against the case's ceilings table and feeds the recorder hash: every row of a repeatable scene, the server's rows of the bodies alone otherwise. */
	void JudgeAndHash(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, int32 BaseServerFrame, bool bRepeatable);
	void HashRows(int32 BaseServerFrame, bool bRepeatable);
	/** Judges where the tracked bodies rest, every one of AllLabels by the wider bound when BoxMode corrects the boxes by the measured ping, which the pawn that touches them then follows; true when the running case is an "<id>r", which ends here with its rows hashed. */
	bool JudgeRest(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, const TCHAR* Suffix, int32 BaseServerFrame, EPhysicsReplicationMode BoxMode = EPhysicsReplicationMode::Resimulation, TConstArrayView<const TCHAR*> AllLabels = TConstArrayView<const TCHAR*>());
	static FString MakeId(const TCHAR* CaseId, const TCHAR* Suffix);
	/** Logs every resimulation of one world from FirstResim on: its first frame, its steps and how far it moved each body's head. */
	void LogResims(const TCHAR* Who, int32 WorldIndex, int32 FirstResim, int32 FirstHead, int32 BaseServerFrame);

	/** What a mixed-mode scene (LM-01) measured in its first clean run: how far the owner's first simulation had the interpolated body from the server's at most, and how often the owner resimulated. */
	struct FMixedModePins
	{
		double BeliefErrorCm = 0.0;
		int32 NumOwnerResims = 0;
	};
	/** Logs the two numbers for every scene and, for a scene with interpolated boxes, pins each within a factor of 1.5 of Pins. */
	void CharacterizeMixedModes(const UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, const TCHAR* Body, int32 NumOwnerResims, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins);

	/** With OutServerTrajectory set the scene is run for the server's trajectory alone and judged by the caller. */
	void RunPushBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins, TArray<UE::NetPhysics::Tests::FNetPhysScenarioTrajectoryRow>* OutServerTrajectory = nullptr);
	void RunPushIntoStack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins);
	void RunTwoPlayers(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins);
	void RunSeesaw(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);
	void RunSleepingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SC-INT-06 with resimulation as given (its control runs it with p.Resim.ForceSkipResim 1); SC-INT-06b judges the number of corrections alone. */
	void RunServerDrivenHit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bResimAllowed, bool bJudgeNumCorrections);
	void RunBall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId);
	void RunChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins);
	void RunProjectile(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bUseCCD);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr int32 NumSettleFrames = 30;
	static constexpr int32 NumPressFrames = 30;
	static constexpr int32 NumSteadyFrames = 60;
	static constexpr int32 NumReleaseFrames = 30;
	static constexpr int32 NumTailFrames = 90;
	/** The centre of a 100 cm cube dropped from 1 cm above the floor. */
	static constexpr double RestZ = 51.0;
	static constexpr float LightBoxKg = 50.0f;
	/** Which clients of the running case step their physics slower than the server; none unless a case sets it for its own length. */
	UE::NetPhysics::Tests::FrameRatioScenes::FMix Mix;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioInteractSpec)

void FNetPhysScenarioInteractSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SC-INT-01 Pawn pushes one box"), [this, Context]()
		{
			RunPushBox(Context, TEXT("SC-INT-01"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
		}, ENetPhysHostCapability::Pawn);

		/** SC-FRT-01: the same push with clients that step their physics at half the server's rate. */
		for (int32 MixIndex = 0; MixIndex < FrameRatioScenes::NumMixes; ++MixIndex)
		{
			const TCHAR* MixIds[] = { TEXT("SC-FRT-01d"), TEXT("SC-FRT-01e"), TEXT("SC-FRT-01f") };
			const TCHAR* MixId = MixIds[MixIndex];
			Case(FString::Printf(TEXT("%s Pawn pushes one box, %s"), MixId, FrameRatioScenes::GetMix(MixIndex, TEXT("")).Title), [this, Context, MixId, MixIndex]()
			{
				TGuardValue<FrameRatioScenes::FMix> MixGuard(Mix, FrameRatioScenes::GetMix(MixIndex, TEXT("SC-INT-01")));
				RunPushBox(Context, MixId, EPhysicsReplicationMode::Resimulation, FMixedModePins());
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-01b The same push run twice gives the same server trajectory"), [this, Context]()
		{
			TArray<FNetPhysScenarioTrajectoryRow> FirstRun;
			TArray<FNetPhysScenarioTrajectoryRow> SecondRun;
			RunPushBox(Context, TEXT("SC-INT-01b"), EPhysicsReplicationMode::Resimulation, FMixedModePins(), &FirstRun);
			Fixture.TearDown();
			RunPushBox(Context, TEXT("SC-INT-01b"), EPhysicsReplicationMode::Resimulation, FMixedModePins(), &SecondRun);
			int32 NumRowsCompared = 0;
			const double MaxDistanceCm = FNetPhysScenario::CompareTrajectories(FirstRun, SecondRun, NumRowsCompared);
			LogValue(TEXT("TrajectoryRowsCompared"), NumRowsCompared);
			LogValue(TEXT("MaxTrajectoryDistanceCm"), MaxDistanceCm);
			Check(TEXT("SC-INT-01b.1"), NumRowsCompared > 0 && NumRowsCompared == FirstRun.Num() && NumRowsCompared == SecondRun.Num() && MaxDistanceCm == 0.0,
				FString::Printf(TEXT("two runs of the script have %d and %d server rows of the pawn and the box, %d on the same frames, at most %.6f cm apart (the same rows expected, bit for bit)"), FirstRun.Num(), SecondRun.Num(), NumRowsCompared, MaxDistanceCm));
			RecorderHash.Add(NumRowsCompared);
			RecorderHash.Add(MaxDistanceCm);
		}, ENetPhysHostCapability::Pawn);

		if (ScenarioParity::IsComparedDriver(Context))
		{
			Case(TEXT("SC-PAR-01b Pawn pushes one box and the server trajectory is the one under Stock"), [this, Context]()
			{
				{
					/** The scene's own checks belong to the scene's case under each driver; here only the server's rows are compared. */
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunPushBox(ScenarioParity::MakeReferenceContext(Context), TEXT("SC-INT-01"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
				}
				const TArray<FNetPhysScenarioTrajectoryRow> Reference = ScenarioParity::ReadServerRows(Fixture);
				Fixture.TearDown();
				{
					FScopedUnjudgedChecks SceneNotJudged(*this);
					RunPushBox(Context, TEXT("SC-INT-01"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
				}
				const ScenarioParity::FParity Parity = ScenarioParity::CheckSameServerRows(*this, TEXT("SC-PAR-01b"), Context.Driver, Reference, ScenarioParity::ReadServerRows(Fixture));
				LogValue(TEXT("ParityRowsCompared"), Parity.Best.NumRowsCompared);
				LogValue(TEXT("ParityFrameShift"), Parity.Best.FrameShift);
				LogValue(TEXT("ParityMaxDistanceCm"), Parity.Best.MaxDistanceCm);
				LogValue(TEXT("ParityMaxDistanceUnshiftedCm"), Parity.Unshifted.MaxDistanceCm);
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-02 Pawn pushes a box into a stack that topples"), [this, Context]()
		{
			RunPushIntoStack(Context, TEXT("SC-INT-02"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-02")))
		{
			Case(TEXT("SC-INT-02r Pawn pushes a box into a stack that topples, every body rests where the server has it"), [this, Context]()
			{
				RunPushIntoStack(Context, TEXT("SC-INT-02r"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-03 Two players push one box from opposite sides"), [this, Context]()
		{
			RunTwoPlayers(Context, TEXT("SC-INT-03"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
		}, ENetPhysHostCapability::Pawn);

		/** SC-FRT-02: two players of different frame ratios push one box from opposite sides. */
		for (int32 MixIndex = 0; MixIndex < 2; ++MixIndex)
		{
			const TCHAR* MixIds[] = { TEXT("SC-FRT-02a"), TEXT("SC-FRT-02b") };
			const TCHAR* MixId = MixIds[MixIndex];
			Case(FString::Printf(TEXT("%s Two players push one box from opposite sides, %s"), MixId, FrameRatioScenes::GetMix(MixIndex, TEXT("")).Title), [this, Context, MixId, MixIndex]()
			{
				TGuardValue<FrameRatioScenes::FMix> MixGuard(Mix, FrameRatioScenes::GetMix(MixIndex, TEXT("SC-INT-03")));
				RunTwoPlayers(Context, MixId, EPhysicsReplicationMode::Resimulation, FMixedModePins());
			}, ENetPhysHostCapability::Pawn);
		}

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-03")))
		{
			Case(TEXT("SC-INT-03r Two players push one box from opposite sides, every body rests where the server has it"), [this, Context]()
			{
				RunTwoPlayers(Context, TEXT("SC-INT-03r"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-04 Seesaw with a pawn on each end"), [this, Context]()
		{
			RunSeesaw(Context, TEXT("SC-INT-04"));
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-04")))
		{
			Case(TEXT("SC-INT-04r Seesaw with a pawn on each end, every body rests where the server has it"), [this, Context]()
			{
				RunSeesaw(Context, TEXT("SC-INT-04r"));
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-05 Pawn pushes a sleeping box"), [this, Context]()
		{
			RunSleepingBox(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-INT-06 A fast server-driven body hits the pawn"), [this, Context]()
		{
			RunServerDrivenHit(Context, TEXT("SC-INT-06"), /*bResimAllowed*/ true, /*bJudgeNumCorrections*/ false);
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-06")))
		{
			Case(TEXT("SC-INT-06r A fast server-driven body hits the pawn, every body rests where the server has it"), [this, Context]()
			{
				RunServerDrivenHit(Context, TEXT("SC-INT-06r"), /*bResimAllowed*/ true, /*bJudgeNumCorrections*/ false);
			}, ENetPhysHostCapability::Pawn);
		}

		/** The control goes with the case that judges where the bodies rest. */
		const TCHAR* HitRestId = RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-06")) ? TEXT("SC-INT-06r") : TEXT("SC-INT-06");
		Control(HitRestId, { *MakeId(HitRestId, TEXT("1")) }, [this, Context, HitRestId]()
		{
			RunServerDrivenHit(Context, HitRestId, /*bResimAllowed*/ false, /*bJudgeNumCorrections*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-INT-06b One correction for the hit of a fast server-driven body"), [this, Context]()
		{
			RunServerDrivenHit(Context, TEXT("SC-INT-06b"), /*bResimAllowed*/ true, /*bJudgeNumCorrections*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-INT-07 Pawn drives a ball into a second pawn"), [this, Context]()
		{
			RunBall(Context, TEXT("SC-INT-07"));
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-07")))
		{
			Case(TEXT("SC-INT-07r Pawn drives a ball into a second pawn, every body rests where the server has it"), [this, Context]()
			{
				RunBall(Context, TEXT("SC-INT-07r"));
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-08 Chain of four boxes pushed from one end"), [this, Context]()
		{
			RunChain(Context, TEXT("SC-INT-08"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("SC-INT-08")))
		{
			Case(TEXT("SC-INT-08r Chain of four boxes pushed from one end, every body rests where the server has it"), [this, Context]()
			{
				RunChain(Context, TEXT("SC-INT-08r"), EPhysicsReplicationMode::Resimulation, FMixedModePins());
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("SC-INT-09a Projectile with CCD at a thin wall in front of the pawn"), [this, Context]()
		{
			RunProjectile(Context, TEXT("SC-INT-09a"), /*bUseCCD*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-INT-09b Projectile without CCD through a thin wall into the pawn"), [this, Context]()
		{
			RunProjectile(Context, TEXT("SC-INT-09b"), /*bUseCCD*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("SC-INT-10a Pawn pushes one box in PredictiveInterpolation"), [this, Context]()
		{
			/** Characterization: the box trails by 123.8 cm on the owner, which resimulates 7 times; with the box in Resimulation 0.06 cm and never. */
			RunPushBox(Context, TEXT("SC-INT-10a"), EPhysicsReplicationMode::PredictiveInterpolation, FMixedModePins{ 123.8, 7 });
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("SC-INT-10b Pawn pushes a box into a stack, boxes in PredictiveInterpolation"), [this, Context]()
		{
			/** Characterization: the box trails by 56.2 cm on the owner, which resimulates 7 times; with the boxes in Resimulation 5.4 cm and never. */
			RunPushIntoStack(Context, TEXT("SC-INT-10b"), EPhysicsReplicationMode::PredictiveInterpolation, FMixedModePins{ 56.2, 7 });
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("SC-INT-10c Two players push one box in PredictiveInterpolation"), [this, Context]()
		{
			/** Characterization: the contended box is 9.4 cm off on the first player's client, which resimulates twice; with the box in Resimulation 11.7 cm and once. */
			RunTwoPlayers(Context, TEXT("SC-INT-10c"), EPhysicsReplicationMode::PredictiveInterpolation, FMixedModePins{ 9.4, 2 });
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("SC-INT-10d Chain of four boxes in PredictiveInterpolation"), [this, Context]()
		{
			/** Characterization: the first box of the chain trails by 245 cm on the owner, which resimulates 10 times; with the boxes in Resimulation 2.6 cm and never. */
			RunChain(Context, TEXT("SC-INT-10d"), EPhysicsReplicationMode::PredictiveInterpolation, FMixedModePins{ 245.0, 10 });
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);
	});
}

FString FNetPhysScenarioInteractSpec::MakeId(const TCHAR* CaseId, const TCHAR* Suffix)
{
	return FString::Printf(TEXT("%s.%s"), CaseId, Suffix);
}

void FNetPhysScenarioInteractSpec::LogResims(const TCHAR* Who, int32 WorldIndex, int32 FirstResim, int32 FirstHead, int32 BaseServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResims = Recorder.NumResims(WorldIndex);
	const int32 NumHeads = Recorder.NumResimHeads(WorldIndex);
	for (int32 ResimIndex = FirstResim; ResimIndex < NumResims; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
		const FString Prefix = FString::Printf(TEXT("%sResim%d"), Who, ResimIndex - FirstResim);
		LogValue(*(Prefix + TEXT(".StartFrame")), Resim.StartServerFrame - BaseServerFrame);
		LogValue(*(Prefix + TEXT(".Steps")), Resim.NumSteps);
		for (int32 HeadIndex = FirstHead; HeadIndex < NumHeads; ++HeadIndex)
		{
			const FNetPhysResimHeadRow Head = Recorder.GetResimHead(WorldIndex, HeadIndex);
			if (Head.ResimIndex == ResimIndex)
			{
				LogValue(*FString::Printf(TEXT("%s.HeadCm.Body%d"), *Prefix, Head.BodyIndex), FVector::Dist(Head.PositionAfter, Head.PositionBefore));
			}
		}
	}
}

bool FNetPhysScenarioInteractSpec::SetUpFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	if (!UE::NetPhysics::Tests::FrameRatioScenes::SetUpFixture(*this, Options, Mix))
	{
		return false;
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

bool FNetPhysScenarioInteractSpec::FinishSetUp(TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Pawns)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	for (int32 PawnIndex = 0; PawnIndex < Pawns.Num(); ++PawnIndex)
	{
		const FNetPhysBodyId Pawn = Pawns[PawnIndex];
		const bool bControlled = Fixture.GetHost().IsPawnControlledByOwner(Pawn) || Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
		if (!Check(TEXT("Setup.Pawn"), bControlled, FString::Printf(TEXT("the owner of pawn %d controls it locally within 120 engine frames"), PawnIndex)))
		{
			return false;
		}
	}
	return Fixture.TickPhysicsFrames(NumSettleFrames);
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysScenarioInteractSpec::SpawnBox(const FVector& Location, const FVector& HalfExtent, float MassKg, EPhysicsReplicationMode Mode)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams Params;
	Params.Location = Location;
	Params.HalfExtent = HalfExtent;
	Params.MassKg = MassKg;
	Params.Mode = Mode;
	return Fixture.GetHost().SpawnBody(Params);
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysScenarioInteractSpec::SpawnFixedBox(const FVector& Location, const FVector& HalfExtent)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams Params;
	Params.Location = Location;
	Params.HalfExtent = HalfExtent;
	Params.bSimulatePhysics = false;
	return Fixture.GetHost().SpawnBody(Params);
}

void FNetPhysScenarioInteractSpec::RunDrivePhases(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Pawns, TConstArrayView<FVector2D> Inputs, int32 TailFrames)
{
	UE::NetPhysics::Tests::IHost& Host = Fixture.GetHost();
	Scenario.BeginPhase(TEXT("press"));
	for (int32 PawnIndex = 0; PawnIndex < Pawns.Num(); ++PawnIndex)
	{
		Host.SetPawnMoveInput(Pawns[PawnIndex], Inputs[PawnIndex]);
	}
	Scenario.Tick(NumPressFrames);
	Scenario.BeginPhase(TEXT("steady"));
	Scenario.Tick(NumSteadyFrames);
	Scenario.BeginPhase(TEXT("release"));
	for (int32 PawnIndex = 0; PawnIndex < Pawns.Num(); ++PawnIndex)
	{
		Host.SetPawnMoveInput(Pawns[PawnIndex], FVector2D::ZeroVector);
	}
	Scenario.Tick(NumReleaseFrames);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(TailFrames);
	Scenario.EndPhase();
}

int32 FNetPhysScenarioInteractSpec::FindFirstMoveFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::ENetPhysPass Pass, const FVector& RestPosition, double DistanceCm, int32 FromServerFrame, int32 ToServerFrame) const
{
	const UE::NetPhysics::Tests::FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		UE::NetPhysics::Tests::FNetPhysStateRow Row;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && FVector::Dist2D(Row.Position, RestPosition) >= DistanceCm)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

int32 FNetPhysScenarioInteractSpec::FindFirstAwakeFrame(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::ENetPhysPass Pass, int32 FromServerFrame, int32 ToServerFrame) const
{
	const UE::NetPhysics::Tests::FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		UE::NetPhysics::Tests::FNetPhysStateRow Row;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, Pass, Row) && !Row.bSleeping)
		{
			return ServerFrame;
		}
	}
	return INDEX_NONE;
}

bool FNetPhysScenarioInteractSpec::FindLatestServerState(UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	return Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, OutRow);
}

bool FNetPhysScenarioInteractSpec::IsAsleepEverywhere(UE::NetPhysics::Tests::FNetPhysBodyId Body) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	bool bAsleep = Fixture.NumWorlds() > 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		FNetPhysStateRow Row;
		bAsleep &= Recorder.FindState(WorldIndex, Body.Index, Recorder.GetLatestServerFrame(WorldIndex, Body.Index), ENetPhysPass::Last, Row) && Row.bSleeping;
	}
	return bAsleep;
}

void FNetPhysScenarioInteractSpec::JudgeAndHash(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, int32 BaseServerFrame, bool bRepeatable)
{
	using namespace UE::NetPhysics::Tests;

	if (Mix.IsMixed())
	{
		FrameRatioScenes::Judge(*this, Scenario, CaseId, InteractCeilings::Find(Mix.SceneCaseId), Mix);
		HashRows(BaseServerFrame, bRepeatable);
		return;
	}
	const TConstArrayView<FNetPhysScenarioCeiling> Ceilings = InteractCeilings::Find(CaseId);
	Check(*MakeId(CaseId, TEXT("Ceilings")), Ceilings.Num() > 0, TEXT("the case has a ceilings table for this driver"));
	Scenario.Judge(CaseId, Ceilings);
	HashRows(BaseServerFrame, bRepeatable);
}

bool FNetPhysScenarioInteractSpec::JudgeRest(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, const TCHAR* Suffix, int32 BaseServerFrame, EPhysicsReplicationMode BoxMode, TConstArrayView<const TCHAR*> AllLabels)
{
	using namespace UE::NetPhysics::Tests;

	const bool bBoxesPredicted = BoxMode == EPhysicsReplicationMode::Resimulation;
	if (!RestRule::Judge(Scenario, CaseId, *MakeId(CaseId, Suffix), bBoxesPredicted ? TConstArrayView<const TCHAR*>() : AllLabels))
	{
		return false;
	}
	HashRows(BaseServerFrame, bBoxesPredicted);
	return true;
}

void FNetPhysScenarioInteractSpec::HashRows(int32 BaseServerFrame, bool bRepeatable)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	if (bRepeatable)
	{
		Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		return;
	}
	/** A client that corrects a body by its measured ping does not repeat, and neither does what it resimulates for the bodies that touch it; the server does. */
	for (int32 BodyIndex = 0; BodyIndex < Fixture.GetHost().NumBodies(); ++BodyIndex)
	{
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, BodyIndex);
		for (int32 ServerFrame = BaseServerFrame; ServerFrame <= LatestServerFrame; ++ServerFrame)
		{
			FNetPhysStateRow Row;
			if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, BodyIndex, ServerFrame, ENetPhysPass::Last, Row))
			{
				RecorderHash.Add(BodyIndex);
				RecorderHash.Add(ServerFrame - BaseServerFrame);
				RecorderHash.Add(Row.Position.X);
				RecorderHash.Add(Row.Position.Y);
				RecorderHash.Add(Row.Position.Z);
			}
		}
	}
}

void FNetPhysScenarioInteractSpec::CharacterizeMixedModes(const UE::NetPhysics::Tests::FNetPhysScenario& Scenario, const TCHAR* CaseId, const TCHAR* Body, int32 NumOwnerResims, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	double BeliefErrorCm = 0.0;
	for (const TCHAR* Phase : { TEXT("press"), TEXT("steady"), TEXT("release"), TEXT("tail") })
	{
		BeliefErrorCm = FMath::Max(BeliefErrorCm, Scenario.GetMeasure(Phase, Body, OwnerClient, ENetPhysScenarioMeasure::FirstBeliefError));
	}
	LogValue(TEXT("OwnerMaxFirstBeliefErrorCm"), BeliefErrorCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	if (BoxMode == EPhysicsReplicationMode::Resimulation)
	{
		return;
	}
	/** Characterization: an interpolated body in contact with a predicted pawn is on another timeline (LM-01); these two numbers are what that costs today. */
	Check(*MakeId(CaseId, TEXT("Char1")), BeliefErrorCm >= Pins.BeliefErrorCm / 1.5 && BeliefErrorCm <= Pins.BeliefErrorCm * 1.5,
		FString::Printf(TEXT("the owner's first simulation has %s up to %.2f cm from the server's (pinned at %.1f cm, within a factor of 1.5)"), Body, BeliefErrorCm, Pins.BeliefErrorCm));
	Check(*MakeId(CaseId, TEXT("Char2")), NumOwnerResims >= FMath::CeilToInt32(Pins.NumOwnerResims / 1.5) && NumOwnerResims <= FMath::FloorToInt32(Pins.NumOwnerResims * 1.5),
		FString::Printf(TEXT("the owner resimulated %d times over the scene (pinned at %d, within a factor of 1.5)"), NumOwnerResims, Pins.NumOwnerResims));
}

void FNetPhysScenarioInteractSpec::RunPushBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins, TArray<UE::NetPhysics::Tests::FNetPhysScenarioTrajectoryRow>* OutServerTrajectory)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	/** 60 cm between the faces: the pawn is moving when it meets the box. */
	const FNetPhysBodyId Box = SpawnBox(FVector(160.0, 0.0, RestZ), FVector(50.0), LightBoxKg, BoxMode);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Box, TEXT("Box"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	FNetPhysStateRow RestRow;
	FindLatestServerState(Box, RestRow);
	const FVector2D Inputs[] = { FVector2D(0.6, 0.0) };
	RunDrivePhases(Scenario, Pawns, Inputs, NumTailFrames);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Box.Index);
	FNetPhysStateRow EndRow;
	const bool bPushed = FindLatestServerState(Box, EndRow) && EndRow.Position.X > RestRow.Position.X + 100.0;
	if (!Check(*MakeId(CaseId, TEXT("Script")), bPushed, FString::Printf(TEXT("on the server the pawn pushed the box from x %.1f to x %.1f (more than 100 cm expected)"), RestRow.Position.X, EndRow.Position.X)))
	{
		return;
	}

	if (OutServerTrajectory != nullptr)
	{
		*OutServerTrajectory = Scenario.GetServerTrajectory();
		return;
	}

	const int32 ServerMoveFrame = FindFirstMoveFrame(FNetPhysFixture::ServerWorldIndex, Box, ENetPhysPass::Last, RestRow.Position, 1.0, StartFrame, LastFrame);
	const int32 OwnerMoveFrame = FindFirstMoveFrame(OwnerWorld, Box, ENetPhysPass::First, RestRow.Position, 1.0, StartFrame, LastFrame);
	LogValue(TEXT("ServerBoxMoveFrame"), ServerMoveFrame - StartFrame);
	LogValue(TEXT("OwnerBoxMoveFrame"), OwnerMoveFrame - StartFrame);
	if (BoxMode == EPhysicsReplicationMode::Resimulation)
	{
		Check(*MakeId(CaseId, TEXT("1")), ServerMoveFrame != INDEX_NONE && OwnerMoveFrame != INDEX_NONE && FMath::Abs(OwnerMoveFrame - ServerMoveFrame) <= 1,
			FString::Printf(TEXT("the box first moved in the owner's first simulation of script frame %d and on the server on script frame %d (at most one frame apart expected: the owner moves the box with its own push and does not wait for the server's)"), OwnerMoveFrame - StartFrame, ServerMoveFrame - StartFrame));
	}
	if (JudgeRest(Scenario, CaseId, TEXT("2"), StartFrame, BoxMode, { TEXT("Pawn"), TEXT("Box") }))
	{
		return;
	}
	CharacterizeMixedModes(Scenario, CaseId, TEXT("Box"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) - NumOwnerResimsBefore, BoxMode, Pins);
	JudgeAndHash(Scenario, CaseId, StartFrame, BoxMode == EPhysicsReplicationMode::Resimulation);
}

void FNetPhysScenarioInteractSpec::RunPushIntoStack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	const FNetPhysBodyId Box = SpawnBox(FVector(160.0, 0.0, RestZ), FVector(50.0), LightBoxKg, BoxMode);
	/** Three slabs of 15 kg, 80 cm high and 20 cm deep, standing 90 cm in front of the box: the box takes the lowest from under the others. */
	const FVector SlabHalfExtent(10.0, 50.0, 40.0);
	const double SlabX = 310.0;
	SpawnBox(FVector(SlabX, 0.0, 41.0), SlabHalfExtent, 15.0f, BoxMode);
	SpawnBox(FVector(SlabX, 0.0, 122.0), SlabHalfExtent, 15.0f, BoxMode);
	const FNetPhysBodyId Top = SpawnBox(FVector(SlabX, 0.0, 203.0), SlabHalfExtent, 15.0f, BoxMode);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Box, TEXT("Box"));
	Scenario.Track(Top, TEXT("Top"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	FNetPhysStateRow TopRestRow;
	FindLatestServerState(Top, TopRestRow);
	const FVector2D Inputs[] = { FVector2D(0.6, 0.0) };
	/** The slabs tumble for a while after the pawn stopped. */
	RunDrivePhases(Scenario, Pawns, Inputs, 150);

	FNetPhysStateRow TopEndRow;
	const bool bToppled = FindLatestServerState(Top, TopEndRow) && TopEndRow.Position.Z < TopRestRow.Position.Z - 30.0;
	LogValue(TEXT("TopFellCm"), TopRestRow.Position.Z - TopEndRow.Position.Z);
	if (!Check(*MakeId(CaseId, TEXT("Script")), bToppled, FString::Printf(TEXT("on the server the top slab came down from z %.1f to z %.1f (more than 30 cm expected: the stack toppled)"), TopRestRow.Position.Z, TopEndRow.Position.Z)))
	{
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame, BoxMode, { TEXT("Pawn"), TEXT("Box"), TEXT("Top") }))
	{
		return;
	}
	CharacterizeMixedModes(Scenario, CaseId, TEXT("Box"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) - NumOwnerResimsBefore, BoxMode, Pins);
	JudgeAndHash(Scenario, CaseId, StartFrame, BoxMode == EPhysicsReplicationMode::Resimulation);
}

void FNetPhysScenarioInteractSpec::RunTwoPlayers(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId PawnA = Host.SpawnPawn(FVector(-160.0, 0.0, RestZ), OwnerClient);
	const FNetPhysBodyId PawnB = Host.SpawnPawn(FVector(160.0, 0.0, RestZ), ObserverClient);
	const FNetPhysBodyId Box = SpawnBox(FVector(0.0, 0.0, RestZ), FVector(50.0), LightBoxKg, BoxMode);
	const FNetPhysBodyId Pawns[] = { PawnA, PawnB };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(PawnA, TEXT("PawnA"));
	Scenario.Track(PawnB, TEXT("PawnB"));
	Scenario.Track(Box, TEXT("Box"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	FNetPhysStateRow PawnARestRow;
	FNetPhysStateRow PawnBRestRow;
	FindLatestServerState(PawnA, PawnARestRow);
	FindLatestServerState(PawnB, PawnBRestRow);
	/** The first player pushes harder than the second, each toward the box. */
	const FVector2D Inputs[] = { FVector2D(0.8, 0.0), FVector2D(-0.6, 0.0) };
	RunDrivePhases(Scenario, Pawns, Inputs, NumTailFrames);

	FNetPhysStateRow PawnAEndRow;
	FNetPhysStateRow PawnBEndRow;
	const bool bBothPushed = FindLatestServerState(PawnA, PawnAEndRow) && FindLatestServerState(PawnB, PawnBEndRow) && PawnAEndRow.Position.X > PawnARestRow.Position.X + 30.0 && PawnBEndRow.Position.X < PawnBRestRow.Position.X - 30.0;
	if (!Check(*MakeId(CaseId, TEXT("Script")), bBothPushed, FString::Printf(TEXT("on the server the first pawn went from x %.1f to x %.1f and the second from x %.1f to x %.1f (each more than 30 cm toward the box expected)"), PawnARestRow.Position.X, PawnAEndRow.Position.X, PawnBRestRow.Position.X, PawnBEndRow.Position.X)))
	{
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame, BoxMode, { TEXT("PawnA"), TEXT("PawnB"), TEXT("Box") }))
	{
		return;
	}
	CharacterizeMixedModes(Scenario, CaseId, TEXT("Box"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) - NumOwnerResimsBefore, BoxMode, Pins);
	JudgeAndHash(Scenario, CaseId, StartFrame, BoxMode == EPhysicsReplicationMode::Resimulation);
}

void FNetPhysScenarioInteractSpec::RunSeesaw(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A plank 6 m long on a pivot 40 cm high, a pawn 2 m to each side of the pivot. */
	SpawnFixedBox(FVector(0.0, 0.0, 20.0), FVector(10.0, 60.0, 20.0));
	const FNetPhysBodyId Plank = SpawnBox(FVector(0.0, 0.0, 51.0), FVector(300.0, 60.0, 10.0), LightBoxKg, EPhysicsReplicationMode::Resimulation);
	const FNetPhysBodyId PawnA = Host.SpawnPawn(FVector(-200.0, 0.0, 112.0), OwnerClient);
	const FNetPhysBodyId PawnB = Host.SpawnPawn(FVector(200.0, 0.0, 112.0), ObserverClient);
	const FNetPhysBodyId Pawns[] = { PawnA, PawnB };
	if (!FinishSetUp(Pawns))
	{
		return;
	}
	Fixture.TickPhysicsFrames(NumSettleFrames);

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(PawnA, TEXT("PawnA"));
	Scenario.Track(PawnB, TEXT("PawnB"));
	Scenario.Track(Plank, TEXT("Plank"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** The first pawn steps outward and its end goes down; then it walks back in past the balance and the other end goes down. */
	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(PawnA, FVector2D(-0.5, 0.0));
	Scenario.Tick(8);
	Scenario.BeginPhase(TEXT("steady"));
	Host.SetPawnMoveInput(PawnA, FVector2D::ZeroVector);
	Scenario.Tick(60);
	const int32 FirstTiltFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	FNetPhysStateRow PawnATiltRow;
	FindLatestServerState(PawnA, PawnATiltRow);
	LogValue(TEXT("FirstPawnXAfterItsStep"), PawnATiltRow.Position.X);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(PawnA, FVector2D(0.6, 0.0));
	Scenario.Tick(20);
	Scenario.BeginPhase(TEXT("tail"));
	Host.SetPawnMoveInput(PawnA, FVector2D::ZeroVector);
	Scenario.Tick(120);
	Scenario.EndPhase();

	FNetPhysStateRow FirstTiltRow;
	FNetPhysStateRow SecondTiltRow;
	const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Plank.Index, FirstTiltFrame, ENetPhysPass::Last, FirstTiltRow) && FindLatestServerState(Plank, SecondTiltRow);
	const double FirstPitch = FirstTiltRow.Rotation.Rotator().Pitch;
	const double SecondPitch = SecondTiltRow.Rotation.Rotator().Pitch;
	LogValue(TEXT("PlankPitchAfterFirstPawn"), FirstPitch);
	LogValue(TEXT("PlankPitchAfterWalkBack"), SecondPitch);
	FNetPhysStateRow PawnAEndRow;
	FNetPhysStateRow PawnBEndRow;
	FindLatestServerState(PawnA, PawnAEndRow);
	FindLatestServerState(PawnB, PawnBEndRow);
	LogValue(TEXT("FirstPawnEndX"), PawnAEndRow.Position.X);
	LogValue(TEXT("SecondPawnEndX"), PawnBEndRow.Position.X);
	if (!Check(*MakeId(CaseId, TEXT("Script")), bHasRows && FMath::Abs(FirstPitch) > 1.0 && FMath::Abs(SecondPitch) > 1.0 && FirstPitch * SecondPitch < 0.0,
		FString::Printf(TEXT("on the server the plank's pitch is %.2f degrees after the first pawn stepped out and %.2f degrees after it walked back in (over 1 degree each way expected: the seesaw tipped over and back)"), FirstPitch, SecondPitch)))
	{
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame))
	{
		return;
	}
	JudgeAndHash(Scenario, CaseId, StartFrame, /*bRepeatable*/ true);
}

void FNetPhysScenarioInteractSpec::RunSleepingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const TCHAR* CaseId = TEXT("SC-INT-05");
	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	FNetPhysBodyParams BoxParams;
	BoxParams.Location = FVector(160.0, 0.0, RestZ);
	BoxParams.MassKg = LightBoxKg;
	BoxParams.bAllowSleep = true;
	const FNetPhysBodyId Box = Host.SpawnBody(BoxParams);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}
	const bool bAsleep = IsAsleepEverywhere(Box) || Fixture.TickUntil([this, Box]() { return IsAsleepEverywhere(Box); }, 600);
	if (!Check(*MakeId(CaseId, TEXT("Asleep")), bAsleep, TEXT("left alone, the box is asleep on the server, the owner and the observer within 600 engine frames")))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Box, TEXT("Box"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysStateRow RestRow;
	FindLatestServerState(Box, RestRow);
	const FVector2D Inputs[] = { FVector2D(0.6, 0.0) };
	RunDrivePhases(Scenario, Pawns, Inputs, NumTailFrames);

	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Box.Index);
	FNetPhysStateRow EndRow;
	const bool bPushed = FindLatestServerState(Box, EndRow) && EndRow.Position.X > RestRow.Position.X + 100.0;
	if (!Check(*MakeId(CaseId, TEXT("Script")), bPushed, FString::Printf(TEXT("on the server the pawn pushed the box from x %.1f to x %.1f (more than 100 cm expected)"), RestRow.Position.X, EndRow.Position.X)))
	{
		return;
	}

	const int32 ServerWakeFrame = FindFirstAwakeFrame(FNetPhysFixture::ServerWorldIndex, Box, ENetPhysPass::Last, StartFrame, LastFrame);
	const int32 OwnerWakeFrame = FindFirstAwakeFrame(OwnerWorld, Box, ENetPhysPass::First, StartFrame, LastFrame);
	LogValue(TEXT("ServerBoxWakeFrame"), ServerWakeFrame - StartFrame);
	LogValue(TEXT("OwnerBoxWakeFrame"), OwnerWakeFrame - StartFrame);
	Check(*MakeId(CaseId, TEXT("1")), ServerWakeFrame != INDEX_NONE && OwnerWakeFrame != INDEX_NONE && FMath::Abs(OwnerWakeFrame - ServerWakeFrame) <= 1,
		FString::Printf(TEXT("the box woke in the owner's first simulation of script frame %d and on the server on script frame %d (at most one frame apart expected: the owner wakes the box with its own push)"), OwnerWakeFrame - StartFrame, ServerWakeFrame - StartFrame));

	/** Kept: while the pawn pushes, no state from the server that still says asleep puts the owner's box back to sleep. */
	const int32 PushEndFrame = StartFrame + NumPressFrames + NumSteadyFrames;
	int32 NumAsleepRows = 0;
	int32 FirstAsleepFrame = INDEX_NONE;
	for (int32 ServerFrame = FMath::Max(OwnerWakeFrame, StartFrame); OwnerWakeFrame != INDEX_NONE && ServerFrame < PushEndFrame; ++ServerFrame)
	{
		FNetPhysStateRow FirstRow;
		FNetPhysStateRow LastRow;
		const bool bAsleepRow = (Recorder.FindState(OwnerWorld, Box.Index, ServerFrame, ENetPhysPass::First, FirstRow) && FirstRow.bSleeping) || (Recorder.FindState(OwnerWorld, Box.Index, ServerFrame, ENetPhysPass::Last, LastRow) && LastRow.bSleeping);
		NumAsleepRows += bAsleepRow ? 1 : 0;
		FirstAsleepFrame = (bAsleepRow && FirstAsleepFrame == INDEX_NONE) ? ServerFrame : FirstAsleepFrame;
	}
	LogValue(TEXT("OwnerAsleepFramesWhilePushed"), NumAsleepRows);
	Check(*MakeId(CaseId, TEXT("2")), OwnerWakeFrame != INDEX_NONE && NumAsleepRows == 0,
		FString::Printf(TEXT("from its wake to the end of the push the owner has the box asleep on %d frames, first on script frame %d (none expected: the predicted wake is kept)"), NumAsleepRows, FirstAsleepFrame - StartFrame));
	if (JudgeRest(Scenario, CaseId, TEXT("3"), StartFrame))
	{
		return;
	}
	JudgeAndHash(Scenario, CaseId, StartFrame, /*bRepeatable*/ true);
}

void FNetPhysScenarioInteractSpec::RunServerDrivenHit(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bResimAllowed, bool bJudgeNumCorrections)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bResimAllowed)
	{
		Options.CVars.Add({ TEXT("p.Resim.ForceSkipResim"), TEXT("1") });
	}
	if (!SetUpFloor(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	/** 150 cm between the faces: at 1500 cm/s the body is at the pawn three steps after the server launched it, before any client knows of the launch. */
	const FNetPhysBodyId Body = SpawnBox(FVector(-250.0, 0.0, RestZ), FVector(50.0), LightBoxKg, EPhysicsReplicationMode::Resimulation);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Body, TEXT("Body"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 NumOwnerHeadsBefore = Recorder.NumResimHeads(OwnerWorld);
	FNetPhysStateRow PawnRestRow;
	FindLatestServerState(Pawn, PawnRestRow);

	Scenario.BeginPhase(TEXT("press"));
	Host.AddBodyImpulse(Body, FNetPhysFixture::ServerWorldIndex, FVector(1500.0, 0.0, 0.0));
	Scenario.Tick(NumPressFrames);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(NumTailFrames);
	Scenario.EndPhase();

	FNetPhysStateRow PawnEndRow;
	const bool bHit = FindLatestServerState(Pawn, PawnEndRow) && PawnEndRow.Position.X > PawnRestRow.Position.X + 50.0;
	if (!Check(*MakeId(CaseId, TEXT("Script")), bHit, FString::Printf(TEXT("on the server the body knocked the pawn from x %.1f to x %.1f (more than 50 cm expected)"), PawnRestRow.Position.X, PawnEndRow.Position.X)))
	{
		return;
	}
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogResims(TEXT("Owner"), OwnerWorld, NumOwnerResimsBefore, NumOwnerHeadsBefore, StartFrame);
	if (bJudgeNumCorrections)
	{
		Check(*MakeId(CaseId, TEXT("1")), NumOwnerResims == 1, FString::Printf(TEXT("the owner resimulated %d times for the hit it could not predict (one correction expected); the observer %d times"), NumOwnerResims, NumObserverResims));
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame))
	{
		return;
	}
	if (bResimAllowed)
	{
		JudgeAndHash(Scenario, CaseId, StartFrame, /*bRepeatable*/ true);
	}
}

void FNetPhysScenarioInteractSpec::RunBall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId PawnA = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	const FNetPhysBodyId PawnB = Host.SpawnPawn(FVector(600.0, 0.0, RestZ), ObserverClient);
	/** A ball of 40 cm radius 10 cm in front of the first pawn; the damping stops it rolling for ever. */
	FNetPhysBodyParams BallParams;
	BallParams.Shape = ENetPhysBodyShape::Sphere;
	BallParams.HalfExtent = FVector(40.0);
	BallParams.MassKg = 20.0f;
	BallParams.Location = FVector(100.0, 0.0, 41.0);
	BallParams.LinearDamping = 0.2f;
	BallParams.AngularDamping = 0.5f;
	const FNetPhysBodyId Ball = Host.SpawnBody(BallParams);
	const FNetPhysBodyId Pawns[] = { PawnA, PawnB };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(PawnA, TEXT("PawnA"));
	Scenario.Track(Ball, TEXT("Ball"));
	Scenario.Track(PawnB, TEXT("PawnB"));
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysStateRow PawnBRestRow;
	FindLatestServerState(PawnB, PawnBRestRow);
	/** Only the first player drives; the second stands where the ball is going. */
	const FNetPhysBodyId Drivers[] = { PawnA };
	const FVector2D Inputs[] = { FVector2D(0.6, 0.0) };
	RunDrivePhases(Scenario, Drivers, Inputs, 120);

	const int32 LastFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, PawnB.Index);
	const int32 HitFrame = FindFirstMoveFrame(FNetPhysFixture::ServerWorldIndex, PawnB, ENetPhysPass::Last, PawnBRestRow.Position, 0.5, StartFrame, LastFrame);
	LogValue(TEXT("BallHitsSecondPawnFrame"), HitFrame - StartFrame);
	if (!Check(*MakeId(CaseId, TEXT("Script")), HitFrame != INDEX_NONE, TEXT("on the server the ball reached the second pawn and moved it by half a centimetre or more")))
	{
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame))
	{
		return;
	}
	JudgeAndHash(Scenario, CaseId, StartFrame, /*bRepeatable*/ true);
}

void FNetPhysScenarioInteractSpec::RunChain(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode BoxMode, const FMixedModePins& Pins)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	/** Four boxes of 20 kg in a row, 1 cm apart, the first 10 cm in front of the pawn. */
	const FNetPhysBodyId FirstBox = SpawnBox(FVector(110.0, 0.0, RestZ), FVector(50.0), 20.0f, BoxMode);
	SpawnBox(FVector(211.0, 0.0, RestZ), FVector(50.0), 20.0f, BoxMode);
	SpawnBox(FVector(312.0, 0.0, RestZ), FVector(50.0), 20.0f, BoxMode);
	const FNetPhysBodyId LastBox = SpawnBox(FVector(413.0, 0.0, RestZ), FVector(50.0), 20.0f, BoxMode);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(FirstBox, TEXT("First"));
	Scenario.Track(LastBox, TEXT("Last"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	FNetPhysStateRow RestRow;
	FindLatestServerState(LastBox, RestRow);
	const FVector2D Inputs[] = { FVector2D(0.8, 0.0) };
	RunDrivePhases(Scenario, Pawns, Inputs, NumTailFrames);

	FNetPhysStateRow EndRow;
	const bool bPushed = FindLatestServerState(LastBox, EndRow) && EndRow.Position.X > RestRow.Position.X + 100.0;
	if (!Check(*MakeId(CaseId, TEXT("Script")), bPushed, FString::Printf(TEXT("on the server the last box of the chain went from x %.1f to x %.1f (more than 100 cm expected)"), RestRow.Position.X, EndRow.Position.X)))
	{
		return;
	}
	if (JudgeRest(Scenario, CaseId, TEXT("1"), StartFrame, BoxMode, { TEXT("Pawn"), TEXT("First"), TEXT("Last") }))
	{
		return;
	}
	CharacterizeMixedModes(Scenario, CaseId, TEXT("First"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) - NumOwnerResimsBefore, BoxMode, Pins);
	JudgeAndHash(Scenario, CaseId, StartFrame, BoxMode == EPhysicsReplicationMode::Resimulation);
}

void FNetPhysScenarioInteractSpec::RunProjectile(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bUseCCD)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, RestZ), OwnerClient);
	/** A wall 4 cm thick, 150 cm in front of the pawn's face. */
	const double WallX = -200.0;
	SpawnFixedBox(FVector(WallX, 0.0, 100.0), FVector(2.0, 150.0, 100.0));
	/** A 20 cm cube without gravity that covers 100 cm a step once launched: its steps start 50 cm before and 50 cm behind the wall. */
	FNetPhysBodyParams ProjectileParams;
	ProjectileParams.Location = FVector(-450.0, 0.0, RestZ);
	ProjectileParams.HalfExtent = FVector(10.0);
	ProjectileParams.MassKg = 5.0f;
	ProjectileParams.bEnableGravity = false;
	ProjectileParams.bUseCCD = bUseCCD;
	const FNetPhysBodyId Projectile = Host.SpawnBody(ProjectileParams);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!FinishSetUp(Pawns))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	Scenario.Track(Projectile, TEXT("Projectile"));
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysStateRow PawnRestRow;
	FindLatestServerState(Pawn, PawnRestRow);

	/** Launched in every world on a server frame no world has simulated yet: every machine can predict the shot. */
	const int32 LaunchFrame = StartFrame + 20;
	FNetPhysScriptedForce Launch;
	Launch.BodyIndex = Projectile.Index;
	Launch.Acceleration = FVector(3000.0 / Fixture.GetStepSeconds(), 0.0, 0.0);
	Launch.StartServerFrame = LaunchFrame;
	Launch.EndServerFrame = LaunchFrame + 1;
	Recorder.AddScriptedForce(Launch);

	Scenario.BeginPhase(TEXT("press"));
	Scenario.Tick(50);
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(NumTailFrames);
	Scenario.EndPhase();

	/** Through: at its newest frame the world has the projectile behind the wall. */
	bool bThrough[3] = { false, false, false };
	double EndX[3] = { 0.0, 0.0, 0.0 };
	bool bHasRows = Fixture.NumWorlds() == 3;
	for (int32 WorldIndex = 0; WorldIndex < 3 && bHasRows; ++WorldIndex)
	{
		FNetPhysStateRow Row;
		bHasRows &= Recorder.FindState(WorldIndex, Projectile.Index, Recorder.GetLatestServerFrame(WorldIndex, Projectile.Index), ENetPhysPass::Last, Row);
		EndX[WorldIndex] = Row.Position.X;
		bThrough[WorldIndex] = Row.Position.X > WallX + 20.0;
	}
	FNetPhysStateRow PawnEndRow;
	FindLatestServerState(Pawn, PawnEndRow);
	const double PawnMovedCm = FVector::Dist2D(PawnEndRow.Position, PawnRestRow.Position);
	LogValue(TEXT("ServerProjectileThroughWall"), bThrough[0] ? 1.0 : 0.0);
	LogValue(TEXT("ServerPawnMovedCm"), PawnMovedCm);
	const bool bAsScripted = bHasRows && (bUseCCD ? (!bThrough[0] && PawnMovedCm < 0.5) : (bThrough[0] && PawnMovedCm > 0.5));
	if (!Check(*MakeId(CaseId, TEXT("Script")), bAsScripted, FString::Printf(TEXT("on the server the projectile ends at x %.1f (the wall is at x %.1f) and the pawn moved %.2f cm; expected with CCD %d: %s"), EndX[0], WallX, PawnMovedCm, bUseCCD ? 1 : 0,
		bUseCCD ? TEXT("stopped by the wall, the pawn untouched") : TEXT("through the wall and into the pawn"))))
	{
		return;
	}
	Check(*MakeId(CaseId, TEXT("1")), bThrough[1] == bThrough[0] && bThrough[2] == bThrough[0], FString::Printf(TEXT("the projectile is through the wall on the server %d, on the owner %d and on the observer %d (the same on all three expected); it ends at x %.1f, %.1f and %.1f"),
		bThrough[0] ? 1 : 0, bThrough[1] ? 1 : 0, bThrough[2] ? 1 : 0, EndX[0], EndX[1], EndX[2]));
	if (JudgeRest(Scenario, CaseId, TEXT("2"), StartFrame))
	{
		return;
	}
	JudgeAndHash(Scenario, CaseId, StartFrame, /*bRepeatable*/ true);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
