// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysPacing.h"
#include "NetPhysRobustScenes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Robust, the sweep: the pawn drive scene and the push scene across lag, loss, jitter and frame-time mode under both async physics pacings, one case per scene, mode and pacing with one fixture per cell. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustSweepSpec, "Robust", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	enum class EScene : uint8
	{
		PawnHold,
		PushBox,
	};

	/** One cell of the grid. */
	struct FCell
	{
		int32 LagFrames = 3;
		int32 LossPercent = 0;
		bool bJitter = false;
		/** The frame ratio of both clients. */
		int32 Ratio = 1;
	};

	/** Which cells of a mode's part of the grid a case runs. */
	enum class ECellSet : uint8
	{
		/** The cells whose clients converge. */
		Converging,
		/** The cells the first clean run found not to converge: cases of their own, so the others keep gating. */
		NotConverging,
	};

	static FString GetCellKey(const FCell& Cell);
	/** True for a cell whose clients did not converge with the server in the first clean run under that pacing. */
	static bool IsKnownNotToConverge(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, const FCell& Cell);
	/** The cells a case of one scene, frame-time mode and pacing runs. */
	static TArray<FCell> GetCells(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet);
	/** Defines the case when it has a cell to run. */
	void DefineSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet = ECellSet::Converging);
	/** Runs the scene once per cell, each on a fixture of its own: the script ran, the clients converged, and the cell's numbers are logged under its key. */
	void RunSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, TConstArrayView<FCell> Cells);
	/** True for a cell with both clients at frame ratio 2 whose clients did not converge with the server in the first clean run. */
	static bool IsKnownNotToConvergeAtRatio(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, const FCell& Cell);
	/** The cells a case of one scene, frame-time mode and pacing runs with both clients at frame ratio 2: one cell a lag. */
	static TArray<FCell> GetRatioCells(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet);
	/** Defines the case at frame ratio 2 when it has a cell to run. */
	void DefineRatioSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysRobustSweepSpec)

void FNetPhysRobustSweepSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using Pacing::EPacing;
	using RobustScenes::EFrameTimes;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		static const EFrameTimes Modes[] = { EFrameTimes::Fixed, EFrameTimes::VariableIndependent, EFrameTimes::VariableFast, EFrameTimes::VariableSlow, EFrameTimes::HitchClient, EFrameTimes::HitchServer, EFrameTimes::ConstantSlow };
		static const TCHAR* const PawnCaseIds[] = { TEXT("ROB-01a"), TEXT("ROB-01b"), TEXT("ROB-01c"), TEXT("ROB-01d"), TEXT("ROB-01e"), TEXT("ROB-01f"), TEXT("ROB-01g") };
		static const TCHAR* const BoxCaseIds[] = { TEXT("ROB-01h"), TEXT("ROB-01i"), TEXT("ROB-01j"), TEXT("ROB-01k"), TEXT("ROB-01l"), TEXT("ROB-01m"), TEXT("ROB-01n") };
		/** The same sweep under the blocking pacing has the id of its case under the baseline with a second letter b. */
		static const EPacing Pacings[] = { EPacing::NotBlocking, EPacing::Blocking };
		for (const EPacing SweepPacing : Pacings)
		{
			const TCHAR* IdSuffix = SweepPacing == EPacing::Blocking ? TEXT("b") : TEXT("");
			for (int32 ModeIndex = 0; ModeIndex < static_cast<int32>(UE_ARRAY_COUNT(Modes)); ++ModeIndex)
			{
				DefineSweep(Context, FString(PawnCaseIds[ModeIndex]) + IdSuffix, EScene::PawnHold, Modes[ModeIndex], SweepPacing);
				DefineSweep(Context, FString(BoxCaseIds[ModeIndex]) + IdSuffix, EScene::PushBox, Modes[ModeIndex], SweepPacing);
			}
		}
		DefineSweep(Context, TEXT("ROB-01o"), EScene::PawnHold, EFrameTimes::HitchClient, EPacing::NotBlocking, ECellSet::NotConverging);
		DefineSweep(Context, TEXT("ROB-01p"), EScene::PushBox, EFrameTimes::HitchClient, EPacing::NotBlocking, ECellSet::NotConverging);
		DefineSweep(Context, TEXT("ROB-01q"), EScene::PawnHold, EFrameTimes::HitchServer, EPacing::NotBlocking, ECellSet::NotConverging);
		/** Under the blocking pacing the cells of a case that do not converge are the case with a third letter x. */
		for (int32 ModeIndex = 0; ModeIndex < static_cast<int32>(UE_ARRAY_COUNT(Modes)); ++ModeIndex)
		{
			DefineSweep(Context, FString(PawnCaseIds[ModeIndex]) + TEXT("bx"), EScene::PawnHold, Modes[ModeIndex], EPacing::Blocking, ECellSet::NotConverging);
			DefineSweep(Context, FString(BoxCaseIds[ModeIndex]) + TEXT("bx"), EScene::PushBox, Modes[ModeIndex], EPacing::Blocking, ECellSet::NotConverging);
		}
		/** With both clients at frame ratio 2 a case has the id of its case at ratio 1 with a 2 after it, and its cells that do not converge that id with an x. */
		for (int32 ModeIndex = 0; ModeIndex < static_cast<int32>(UE_ARRAY_COUNT(Modes)); ++ModeIndex)
		{
			/** Ten client ticks to a server frame make the fast-client mode the slowest to run: it is left out at ratio 2 to keep the group's run time. */
			if (Modes[ModeIndex] == EFrameTimes::VariableFast)
			{
				continue;
			}
			DefineRatioSweep(Context, FString(PawnCaseIds[ModeIndex]) + TEXT("2"), EScene::PawnHold, Modes[ModeIndex], EPacing::NotBlocking, ECellSet::Converging);
			DefineRatioSweep(Context, FString(BoxCaseIds[ModeIndex]) + TEXT("2"), EScene::PushBox, Modes[ModeIndex], EPacing::NotBlocking, ECellSet::Converging);
			DefineRatioSweep(Context, FString(PawnCaseIds[ModeIndex]) + TEXT("2x"), EScene::PawnHold, Modes[ModeIndex], EPacing::NotBlocking, ECellSet::NotConverging);
			DefineRatioSweep(Context, FString(BoxCaseIds[ModeIndex]) + TEXT("2x"), EScene::PushBox, Modes[ModeIndex], EPacing::NotBlocking, ECellSet::NotConverging);
		}
		DefineRatioSweep(Context, TEXT("ROB-01ab2"), EScene::PawnHold, EFrameTimes::Fixed, EPacing::Blocking, ECellSet::Converging);
		DefineRatioSweep(Context, TEXT("ROB-01hb2"), EScene::PushBox, EFrameTimes::Fixed, EPacing::Blocking, ECellSet::Converging);
		DefineRatioSweep(Context, TEXT("ROB-01ab2x"), EScene::PawnHold, EFrameTimes::Fixed, EPacing::Blocking, ECellSet::NotConverging);
		DefineRatioSweep(Context, TEXT("ROB-01hb2x"), EScene::PushBox, EFrameTimes::Fixed, EPacing::Blocking, ECellSet::NotConverging);
	});
}

FString FNetPhysRobustSweepSpec::GetCellKey(const FCell& Cell)
{
	if (Cell.Ratio > 1)
	{
		return FString::Printf(TEXT("L%d.P%d.J%d.R%d"), Cell.LagFrames, Cell.LossPercent, Cell.bJitter ? 1 : 0, Cell.Ratio);
	}
	return FString::Printf(TEXT("L%d.P%d.J%d"), Cell.LagFrames, Cell.LossPercent, Cell.bJitter ? 1 : 0);
}

bool FNetPhysRobustSweepSpec::IsKnownNotToConverge(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, const FCell& Cell)
{
	using UE::NetPhysics::Tests::RobustScenes::EFrameTimes;

	if (AsyncPacing == UE::NetPhysics::Tests::Pacing::EPacing::Blocking)
	{
		/** As measured under the blocking pacing: a hitching client lacks the server's last frames at the end at every lag but 8, a slow client at lag 15 ends metres off, and pushed boxes rest 2 to 8 cm off in the cells named. */
		struct FBlockingCell
		{
			EScene Scene;
			EFrameTimes FrameTimes;
			FCell Cell;
		};
		static const FBlockingCell Cells[] = {
			{ EScene::PawnHold, EFrameTimes::ConstantSlow, { 15, 0, false } },
			{ EScene::PushBox, EFrameTimes::Fixed, { 0, 0, true } }, { EScene::PushBox, EFrameTimes::Fixed, { 3, 0, true } },
			{ EScene::PushBox, EFrameTimes::VariableIndependent, { 0, 5, false } }, { EScene::PushBox, EFrameTimes::VariableIndependent, { 8, 5, false } },
			{ EScene::PushBox, EFrameTimes::VariableSlow, { 0, 0, false } }, { EScene::PushBox, EFrameTimes::VariableSlow, { 3, 0, false } },
			{ EScene::PushBox, EFrameTimes::HitchClient, { 8, 5, true } },
			{ EScene::PushBox, EFrameTimes::HitchServer, { 0, 5, true } }, { EScene::PushBox, EFrameTimes::HitchServer, { 3, 0, false } },
			{ EScene::PushBox, EFrameTimes::ConstantSlow, { 0, 0, false } }, { EScene::PushBox, EFrameTimes::ConstantSlow, { 3, 0, false } }, { EScene::PushBox, EFrameTimes::ConstantSlow, { 15, 0, false } },
		};
		for (const FBlockingCell& Known : Cells)
		{
			if (Known.Scene == Scene && Known.FrameTimes == FrameTimes && Known.Cell.LagFrames == Cell.LagFrames && Known.Cell.LossPercent == Cell.LossPercent && Known.Cell.bJitter == Cell.bJitter)
			{
				return true;
			}
		}
		return FrameTimes == EFrameTimes::HitchClient && Cell.LagFrames != 8;
	}
	/** A client that hitches is behind the server at the end at lag 0 and 3; a hitching server leaves the pawn's owner 61 cm off in the worst cell of the grid. */
	return (FrameTimes == EFrameTimes::HitchClient && Cell.LagFrames <= 3)
		|| (FrameTimes == EFrameTimes::HitchServer && Scene == EScene::PawnHold && Cell.LagFrames == 15 && Cell.LossPercent == 5 && Cell.bJitter);
}

TArray<FNetPhysRobustSweepSpec::FCell> FNetPhysRobustSweepSpec::GetCells(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet)
{
	using UE::NetPhysics::Tests::RobustScenes::EFrameTimes;

	/** The whole grid is 24 cells a mode. It runs under fixed frame times; the other modes run the part of it that keeps the group near ten minutes, every lag in each. */
	static constexpr int32 Lags[] = { 0, 3, 8, 15 };
	static constexpr int32 Losses[] = { 0, 1, 5 };
	TArray<FCell> Cells;
	if (FrameTimes == EFrameTimes::VariableFast)
	{
		/** A client frame of 2 to 5 ms is ten ticks to a server frame: one cell a lag. */
		Cells.Add(FCell{ 0, 0, false });
		Cells.Add(FCell{ 3, 1, true });
		Cells.Add(FCell{ 8, 5, true });
		Cells.Add(FCell{ 15, 0, false });
	}
	for (int32 LagIndex = 0; LagIndex < static_cast<int32>(UE_ARRAY_COUNT(Lags)) && FrameTimes != EFrameTimes::VariableFast; ++LagIndex)
	{
		if (FrameTimes == EFrameTimes::Fixed)
		{
			for (int32 LossIndex = 0; LossIndex < static_cast<int32>(UE_ARRAY_COUNT(Losses)); ++LossIndex)
			{
				Cells.Add(FCell{ Lags[LagIndex], Losses[LossIndex], false });
				Cells.Add(FCell{ Lags[LagIndex], Losses[LossIndex], true });
			}
		}
		else if (FrameTimes == EFrameTimes::VariableIndependent)
		{
			/** Every lag with every loss, jitter on every other cell. */
			for (int32 LossIndex = 0; LossIndex < static_cast<int32>(UE_ARRAY_COUNT(Losses)); ++LossIndex)
			{
				Cells.Add(FCell{ Lags[LagIndex], Losses[LossIndex], (LagIndex + LossIndex) % 2 == 1 });
			}
		}
		else
		{
			/** Every lag on a clean network and on the worst of the grid. */
			Cells.Add(FCell{ Lags[LagIndex], 0, false });
			Cells.Add(FCell{ Lags[LagIndex], 5, true });
		}
	}
	TArray<FCell> Selected;
	for (int32 CellIndex = 0; CellIndex < Cells.Num(); ++CellIndex)
	{
		if (IsKnownNotToConverge(Scene, FrameTimes, AsyncPacing, Cells[CellIndex]) == (CellSet == ECellSet::NotConverging))
		{
			Selected.Add(Cells[CellIndex]);
		}
	}
	return Selected;
}

void FNetPhysRobustSweepSpec::DefineSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet)
{
	using namespace UE::NetPhysics::Tests;

	if (GetCells(Scene, FrameTimes, AsyncPacing, CellSet).IsEmpty())
	{
		return;
	}
	const FString Name = FString::Printf(TEXT("%s %s across the lags, losses and jitter of the grid, %s frame times%s%s"), *CaseId, Scene == EScene::PawnHold ? TEXT("Pawn holds a direction and releases") : TEXT("Pawn pushes one box"), RobustScenes::GetName(FrameTimes),
		AsyncPacing == Pacing::EPacing::Blocking ? TEXT(", async physics blocking") : TEXT(""), CellSet == ECellSet::NotConverging ? TEXT(", the cells that do not converge") : TEXT(""));
	Case(Name, [this, Context, CaseId, Scene, FrameTimes, AsyncPacing, CellSet]()
	{
		const TArray<FCell> Cells = GetCells(Scene, FrameTimes, AsyncPacing, CellSet);
		RunSweep(Context, CaseId, Scene, FrameTimes, AsyncPacing, Cells);
	}, ENetPhysHostCapability::Pawn);
}

void FNetPhysRobustSweepSpec::RunSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, TConstArrayView<FCell> Cells)
{
	using namespace UE::NetPhysics::Tests;

	const double CaseStartSeconds = FPlatformTime::Seconds();
	int32 NumCellsRun = 0;
	int32 NumCellsConverged = 0;
	for (int32 CellIndex = 0; CellIndex < Cells.Num(); ++CellIndex)
	{
		const FCell& Cell = Cells[CellIndex];
		const FString Key = GetCellKey(Cell);
		RobustScenes::FSceneOptions Options;
		Options.Fixture = MakeFixtureOptions(Context);
		Pacing::Apply(Options.Fixture, AsyncPacing);
		Options.Conditions.LagFrames = Cell.LagFrames;
		Options.Conditions.LossPercent = Cell.LossPercent;
		Options.Conditions.bJitter = Cell.bJitter;
		Options.Conditions.FrameTimes = FrameTimes;
		if (Cell.Ratio > 1)
		{
			Options.Fixture.ClientFrameRatios.Add(Cell.Ratio);
			Options.Fixture.ClientFrameRatios.Add(Cell.Ratio);
		}
		Options.RowPath = FString::Printf(TEXT("%s/%s"), *GetTestFullName(), *Key);
		Options.ConvergedCheckId = FString::Printf(TEXT("%s.%s"), *CaseId, *Key);

		const RobustScenes::FSceneResult Result = Scene == EScene::PawnHold ? RobustScenes::RunPawnHold(Fixture, *this, Options) : RobustScenes::RunPushBox(Fixture, *this, Options);
		Fixture.TearDown();
		const double MinTravelCm = Scene == EScene::PawnHold ? 500.0 : 100.0;
		if (!Check(*FString::Printf(TEXT("%s.%s.Script"), *CaseId, *Key), Result.bSetUp && Result.ServerTravelCm > MinTravelCm,
			FString::Printf(TEXT("cell %s: the scene was set up (%d) and the server moved the %s %.1f cm along the input (more than %.0f cm expected)"), *Key, Result.bSetUp ? 1 : 0, Scene == EScene::PawnHold ? TEXT("pawn") : TEXT("box"), Result.ServerTravelCm, MinTravelCm)))
		{
			continue;
		}
		++NumCellsRun;
		NumCellsConverged += Result.bConverged ? 1 : 0;
		LogValue(*(Key + TEXT(".WorstRestCm")), Result.WorstRestCm);
		LogValue(*(Key + TEXT(".AllFramesCompared")), Result.bAllFramesCompared ? 1.0 : 0.0);
		LogValue(*(Key + TEXT(".OwnerResims")), Result.NumResims[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".ObserverResims")), Result.NumResims[RobustScenes::ObserverClient]);
		LogValue(*(Key + TEXT(".OwnerMaxResimDepth")), Result.MaxResimDepth[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".ObserverMaxResimDepth")), Result.MaxResimDepth[RobustScenes::ObserverClient]);
		LogValue(*(Key + TEXT(".OwnerMaxFirstBeliefCm")), Result.MaxFirstBeliefCm[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".ObserverMaxFirstBeliefCm")), Result.MaxFirstBeliefCm[RobustScenes::ObserverClient]);
		LogValue(*(Key + TEXT(".OwnerMaxHeadCorrectionCm")), Result.MaxHeadCorrectionCm[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".ObserverMaxHeadCorrectionCm")), Result.MaxHeadCorrectionCm[RobustScenes::ObserverClient]);
		LogValue(*(Key + TEXT(".OwnerMinLead")), Result.MinLead[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".OwnerMaxLead")), Result.MaxLead[RobustScenes::OwnerClient]);
		LogValue(*(Key + TEXT(".ServerTravelCm")), Result.ServerTravelCm);
		LogValue(*(Key + TEXT(".ServerTicks")), Result.NumTicks[FNetPhysFixture::ServerWorldIndex]);
		LogValue(*(Key + TEXT(".OwnerTicks")), Result.NumTicks[FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient)]);
		LogValue(*(Key + TEXT(".ServerDroppedTicks")), Result.NumDroppedTicks[FNetPhysFixture::ServerWorldIndex]);
		LogValue(*(Key + TEXT(".OwnerDroppedTicks")), Result.NumDroppedTicks[FNetPhysFixture::GetClientWorldIndex(RobustScenes::OwnerClient)]);
		LogValue(*(Key + TEXT(".ClientEffectiveModesSeen")), Result.ClientEffectiveModesSeen);
		LogValue(*(Key + TEXT(".ClientFallbackReasonsSeen")), Result.ClientFallbackReasonsSeen);
		/** Where a client's status named a fallback (at a lag of 15 frames the server's states are older than the rewind history) the server's rows alone are hashed. */
		const bool bClientRowsRepeat = Result.DoClientRowsRepeat();
		RecorderHash.Add(bClientRowsRepeat ? Result.NumHashedRows : Result.NumServerHashedRows);
		RecorderHash.Add(static_cast<double>((bClientRowsRepeat ? Result.Hash : Result.ServerHash) >> 11));
	}
	LogValue(TEXT("Cells"), Cells.Num());
	LogValue(TEXT("CellsRun"), NumCellsRun);
	LogValue(TEXT("CellsConverged"), NumCellsConverged);
	LogValue(TEXT("WallSeconds"), FPlatformTime::Seconds() - CaseStartSeconds);
}

bool FNetPhysRobustSweepSpec::IsKnownNotToConvergeAtRatio(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, const FCell& Cell)
{
	using UE::NetPhysics::Tests::RobustScenes::EFrameTimes;

	/** A client that hitches lacks the server's last frames at the end at every lag, in both scenes (at ratio 1 at lag 0 and 3 alone). */
	if (FrameTimes == EFrameTimes::HitchClient)
	{
		return true;
	}
	if (Scene != EScene::PawnHold || Cell.LagFrames != 15)
	{
		return false;
	}
	/** At 15 frames of lag the pawn's owner ends 101.6 cm from the server under fixed frame times, under either pacing, and 12.1 cm, over the 11 cm of one correction, with a hitching server. */
	return FrameTimes == EFrameTimes::Fixed || (FrameTimes == EFrameTimes::HitchServer && AsyncPacing == UE::NetPhysics::Tests::Pacing::EPacing::NotBlocking);
}

TArray<FNetPhysRobustSweepSpec::FCell> FNetPhysRobustSweepSpec::GetRatioCells(EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet)
{
	/** The diagonal of the grid, the cells the fast-client mode runs: every lag once. */
	static const FCell Diagonal[] = { { 0, 0, false, 2 }, { 3, 1, true, 2 }, { 8, 5, true, 2 }, { 15, 0, false, 2 } };
	TArray<FCell> Selected;
	for (int32 CellIndex = 0; CellIndex < static_cast<int32>(UE_ARRAY_COUNT(Diagonal)); ++CellIndex)
	{
		if (IsKnownNotToConvergeAtRatio(Scene, FrameTimes, AsyncPacing, Diagonal[CellIndex]) == (CellSet == ECellSet::NotConverging))
		{
			Selected.Add(Diagonal[CellIndex]);
		}
	}
	return Selected;
}

void FNetPhysRobustSweepSpec::DefineRatioSweep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, EScene Scene, UE::NetPhysics::Tests::RobustScenes::EFrameTimes FrameTimes, UE::NetPhysics::Tests::Pacing::EPacing AsyncPacing, ECellSet CellSet)
{
	using namespace UE::NetPhysics::Tests;

	if (GetRatioCells(Scene, FrameTimes, AsyncPacing, CellSet).IsEmpty())
	{
		return;
	}
	const FString Name = FString::Printf(TEXT("%s %s across the lags of the grid with both clients at frame ratio 2, %s frame times%s%s"), *CaseId, Scene == EScene::PawnHold ? TEXT("Pawn holds a direction and releases") : TEXT("Pawn pushes one box"), RobustScenes::GetName(FrameTimes),
		AsyncPacing == Pacing::EPacing::Blocking ? TEXT(", async physics blocking") : TEXT(""), CellSet == ECellSet::NotConverging ? TEXT(", the cells that do not converge") : TEXT(""));
	Case(Name, [this, Context, CaseId, Scene, FrameTimes, AsyncPacing, CellSet]()
	{
		const TArray<FCell> Cells = GetRatioCells(Scene, FrameTimes, AsyncPacing, CellSet);
		RunSweep(Context, CaseId, Scene, FrameTimes, AsyncPacing, Cells);
	}, ENetPhysHostCapability::Pawn);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
