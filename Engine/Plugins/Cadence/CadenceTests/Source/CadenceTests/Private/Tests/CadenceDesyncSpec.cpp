// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceNetInput.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::DesyncSpec
{
	/** A matrix run (CADENCE_DESYNC_MATRIX in the environment) measures every variant and mode and judges nothing; the regression run judges the shipped defaults. */
	static bool IsMatrixRun()
	{
		static const bool bMatrix = !FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_DESYNC_MATRIX")).IsEmpty();
		return bMatrix;
	}

	/** Regression ceilings in cm per phase: the shipped defaults' maxHead measured on 2026-10-31 plus half again, so a change that moves a local player's correction fails here first. */
	struct FHeadCeilings
	{
		double Press = 0.0;
		double Steady = 0.0;
		double Release = 0.0;
		double Tail = 0.0;
	};

	static FHeadCeilings CeilingsFor(const TCHAR* Scenario, FFrameTimes::EMode Mode)
	{
		/** The fast client is reported, not judged: its rows are their own baseline until a run improves them. */
		if (Mode == FFrameTimes::EMode::VariableFast)
		{
			return FHeadCeilings{ 99.0, 99.0, 99.0, 99.0 };
		}
		const bool bIndependent = (Mode == FFrameTimes::EMode::VariableIndependent);
		if (FCString::Strcmp(Scenario, TEXT("HeldLinear")) == 0)
		{
			return bIndependent ? FHeadCeilings{ 0.12, 0.12, 0.13, 0.05 } : FHeadCeilings{ 0.18, 0.05, 0.14, 0.05 };
		}
		if (FCString::Strcmp(Scenario, TEXT("HeldVehicle")) == 0)
		{
			return bIndependent ? FHeadCeilings{ 0.23, 0.18, 0.89, 0.12 } : FHeadCeilings{ 0.14, 0.09, 0.53, 0.09 };
		}
		if (FCString::Strcmp(Scenario, TEXT("Pulses")) == 0)
		{
			return bIndependent ? FHeadCeilings{ 0.13, 0.00, 0.00, 0.00 } : FHeadCeilings{ 0.18, 0.00, 0.00, 0.00 };
		}
		if (FCString::Strcmp(Scenario, TEXT("Dilation")) == 0)
		{
			return bIndependent ? FHeadCeilings{ 0.10, 0.12, 0.00, 0.00 } : FHeadCeilings{ 0.19, 0.05, 0.00, 0.00 };
		}
		return FHeadCeilings{ 99.0, 99.0, 99.0, 99.0 };
	}

	/** The switches a variant sets; a matrix run takes every scenario through each variant, so the table shows what each change buys. */
	struct FVariantFlags
	{
		int32 SubStepInput = 0;
		int32 SubStepWeightLevels = 0;
		int32 StampFractionBits = 6;
		int32 StepWithPhysicsClock = 0;
		float SkipResimWithinCm = 0.0f;
		/** Whether the test pawn's push to its owner carries the held stick and velocity; the pawn's own switch, not a cvar. */
		bool bPushOpaque = false;
	};

	struct FCVarSet
	{
		FString Name;
		TArray<TPair<FString, FString>> CVars;
		bool bPushOpaque = false;
	};

	static FCVarSet MakeVariant(const TCHAR* Name, const FVariantFlags& Flags)
	{
		FCVarSet Set;
		Set.Name = Name;
		Set.bPushOpaque = Flags.bPushOpaque;
		Set.CVars = {
			{ TEXT("cadence.VariableFrame.SubStepInput"), FString::FromInt(Flags.SubStepInput) },
			{ TEXT("cadence.VariableFrame.SubStepWeightLevels"), FString::FromInt(Flags.SubStepWeightLevels) },
			{ TEXT("cadence.VariableFrame.StampFractionBits"), FString::FromInt(Flags.StampFractionBits) },
			{ TEXT("cadence.VariableFrame.StepWithPhysicsClock"), FString::FromInt(Flags.StepWithPhysicsClock) },
			{ TEXT("cadence.Resim.SkipWithinCm"), FString::SanitizeFloat(Flags.SkipResimWithinCm) },
			{ TEXT("cadence.Resim.SkipWithinDeg"), TEXT("1.0") },
		};
		return Set;
	}

	/** The cumulative ladder first, then the swaps on the full set, then each change alone on stock. */
	static TConstArrayView<FCVarSet> GetVariants()
	{
		/** The regression run: the shipped defaults, no switch set, the pawn pushing its held stick and velocity. */
		static const TArray<FCVarSet> Defaults = []()
		{
			FCVarSet Set;
			Set.Name = TEXT("Default");
			Set.bPushOpaque = true;
			return TArray<FCVarSet>{ Set };
		}();
		if (!IsMatrixRun())
		{
			return Defaults;
		}
		static const TArray<FCVarSet> Variants = []()
		{
			TArray<FCVarSet> Sets;
			FVariantFlags Flags;
			Sets.Add(MakeVariant(TEXT("Stock"), Flags));
			Flags.SubStepInput = 1;
			Sets.Add(MakeVariant(TEXT("SubStep"), Flags));
			Flags.StampFractionBits = 10;
			Sets.Add(MakeVariant(TEXT("Stamp"), Flags));
			Flags.StepWithPhysicsClock = 1;
			Sets.Add(MakeVariant(TEXT("Clock"), Flags));
			Flags.bPushOpaque = true;
			const FVariantFlags All = Flags;
			Sets.Add(MakeVariant(TEXT("All"), All));
			Flags = All;
			Flags.SkipResimWithinCm = 0.5f;
			Sets.Add(MakeVariant(TEXT("Skip"), Flags));
			Flags = All;
			Flags.SubStepWeightLevels = 1;
			Sets.Add(MakeVariant(TEXT("Weighted"), Flags));
			Flags.SkipResimWithinCm = 0.5f;
			Sets.Add(MakeVariant(TEXT("WeightedSkip"), Flags));
			Flags = FVariantFlags();
			Flags.SubStepInput = 1;
			Flags.SubStepWeightLevels = 1;
			Sets.Add(MakeVariant(TEXT("OnlyWeighted"), Flags));
			Flags = FVariantFlags();
			Flags.bPushOpaque = true;
			Sets.Add(MakeVariant(TEXT("OnlyOpaque"), Flags));
			Flags = FVariantFlags();
			Flags.StampFractionBits = 10;
			Sets.Add(MakeVariant(TEXT("OnlyStamp"), Flags));
			Flags = FVariantFlags();
			Flags.StepWithPhysicsClock = 1;
			Sets.Add(MakeVariant(TEXT("OnlyClock"), Flags));
			return Sets;
		}();
		return Variants;
	}

	static const FCVarSet& FindVariant(const TCHAR* Name)
	{
		for (const FCVarSet& Variant : GetVariants())
		{
			if (Variant.Name == Name)
			{
				return Variant;
			}
		}
		return GetVariants()[0];
	}

	static TConstArrayView<FFrameTimes::EMode> GetModes()
	{
		/** Independent first: it is the only mode that measures success, since outside PIE the two sides never share frame times; shared frame times are a matrix-only reference. */
		static const FFrameTimes::EMode Modes[] = { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableFast, FFrameTimes::EMode::VariableShared };
		return IsMatrixRun() ? TConstArrayView<FFrameTimes::EMode>(Modes) : TConstArrayView<FFrameTimes::EMode>(Modes, 3);
	}

	static const TCHAR* ModeName(FFrameTimes::EMode Mode)
	{
		switch (Mode)
		{
		case FFrameTimes::EMode::VariableShared: return TEXT("VariableShared");
		case FFrameTimes::EMode::VariableIndependent: return TEXT("VariableIndependent");
		case FFrameTimes::EMode::VariableJitter: return TEXT("VariableJitter");
		case FFrameTimes::EMode::VariableFast: return TEXT("VariableFast");
		case FFrameTimes::EMode::VariableSlow: return TEXT("VariableSlow");
		case FFrameTimes::EMode::HitchClient: return TEXT("HitchClient");
		case FFrameTimes::EMode::HitchServer: return TEXT("HitchServer");
		case FFrameTimes::EMode::ConstantSlow: return TEXT("ConstantSlow");
		default: return TEXT("Fixed");
		}
	}

	/** A physics pacing the fixture's worlds run under: the blocking modes dispatch every step, DoNoBlock (p.AsyncPhysicsBlockMode 2) at most p.MaxPhysicsStepsPerGameTick per frame. */
	struct FPacing
	{
		const TCHAR* Name;
		const TCHAR* BlockMode;
		const TCHAR* MaxSteps;
	};

	static TConstArrayView<FPacing> GetPacings()
	{
		static const FPacing Pacings[] = { { TEXT("Blocking"), TEXT("1"), TEXT("3") }, { TEXT("DoNoBlock3"), TEXT("2"), TEXT("3") }, { TEXT("DoNoBlock6"), TEXT("2"), TEXT("6") } };
		return Pacings;
	}

	static bool IsCappedPacing(const FPacing& Pacing)
	{
		return FCString::Strcmp(Pacing.BlockMode, TEXT("2")) == 0;
	}

	/** The press-after-hitch scenario: frames between the hitch frame and the press, and frames the stick is then held. */
	static constexpr int32 FramesPastHitch = 3;
	static constexpr int32 HeldFramesAfterHitch = 30;

	/** The tap-in-hitch scenario: frames the stick is held, then rested, before the tap, so the server has applied frames of the player's input. */
	static constexpr int32 FramesOfEarlierInput = 10;

	/** The cases that land an entry on the server themselves: steps late inside and past cadence.Input.MaxHeldForwardFrames (8), and frames that outlast a level held forward that long (a step is two Fixed frames). */
	static constexpr int32 LateStepsInsideBound = 3;
	/** A client hitch frame longer than the one second of input history the worlds run with. */
	static constexpr float LongHitchSeconds = 1.5f;
	static constexpr int32 LateStepsPastBound = 12;
	static constexpr int32 FramesPastHoldForward = 24;
	/** Frames in a row the server may fire no event of a stick that is held, after a client hitch. */
	static constexpr int32 MaxIdleFramesAfterHitch = 12;
	/** Frames enough for the server to run more steps than its input rings hold. */
	static constexpr int32 FramesPastInputHistory = 150;
	static const TPair<const TCHAR*, const TCHAR*> HoldForwardBoundCVars[] = { { TEXT("cadence.Input.MaxHeldForwardFrames"), TEXT("8") } };

	/** The stick level of the press that follows the late release, apart from the full stick held before it. */
	static constexpr double RepressedStick = 0.5;

	/** How far a stopped pawn may still move, and the two sides stand apart, in cm. */
	static constexpr double StoppedCm = 1.0;

	/** One ceilings row of the pacing scenarios, keyed by scenario, pacing and frame mode. */
	struct FPacingCeilingsRow
	{
		const TCHAR* Scenario;
		const TCHAR* Pacing;
		const TCHAR* Mode;
		FHeadCeilings Ceilings;
	};

	/** Pacing ceilings, filled by fill_pacing_ceilings.js from a clean run: begin. */
	static const FPacingCeilingsRow PacingCeilingsRows[] = {
		{ TEXT("ConstantSlow"), TEXT("Blocking"), TEXT("ConstantSlow"), { 0.05, 107.96, 0.05, 149.91 } },
		{ TEXT("ConstantSlow"), TEXT("DoNoBlock3"), TEXT("ConstantSlow"), { 0.05, 180.05, 0.05, 180.07 } },
		{ TEXT("HitchRelease"), TEXT("Blocking"), TEXT("HitchClient"), { 0.11, 0.10, 370.98, 0.05 } },
		{ TEXT("HitchRelease"), TEXT("Default"), TEXT("HitchClient"), { 0.11, 0.10, 370.98, 0.05 } },
		{ TEXT("HitchRelease"), TEXT("DoNoBlock3"), TEXT("HitchClient"), { 0.11, 0.10, 190.53, 0.05 } },
		{ TEXT("HitchRelease"), TEXT("DoNoBlock6"), TEXT("HitchClient"), { 0.11, 0.10, 190.98, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("Fixed"), { 0.18, 0.05, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("HitchClient"), { 0.06, 0.11, 0.18, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("HitchServer"), { 0.06, 0.11, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("VariableIndependent"), { 0.11, 0.11, 0.12, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("VariableSlow"), { 61.54, 59.98, 289.31, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("Fixed"), { 0.18, 0.05, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("HitchClient"), { 0.06, 89.61, 101.15, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("HitchServer"), { 0.06, 0.11, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("VariableIndependent"), { 0.11, 0.11, 0.12, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("VariableSlow"), { 61.54, 59.98, 289.31, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("Fixed"), { 0.18, 0.05, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("HitchClient"), { 0.06, 13.55, 149.14, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("HitchServer"), { 0.06, 0.11, 0.07, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("VariableIndependent"), { 0.11, 0.11, 0.12, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("VariableSlow"), { 61.54, 59.98, 289.31, 0.05 } },
	};
	/** Pacing ceilings: end. */

	/** The rows that measure higher with the client taking each server state at its own instant, as it does under the variable frame model: its own maxHeads times 1.5. */
	static const FPacingCeilingsRow FromClientStatePacingCeilingsRows[] = {
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("HitchClient"), { 0.11, 0.11, 0.18, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("Blocking"), TEXT("HitchServer"), { 0.11, 0.11, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("HitchClient"), { 0.11, 89.61, 101.15, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock3"), TEXT("HitchServer"), { 0.11, 0.11, 0.05, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("HitchClient"), { 0.11, 13.55, 149.14, 0.05 } },
		{ TEXT("HeldLinear"), TEXT("DoNoBlock6"), TEXT("HitchServer"), { 0.11, 0.11, 0.07, 0.05 } },
	};

	static const FPacingCeilingsRow* FindPacingCeilingsRow(TConstArrayView<FPacingCeilingsRow> Rows, const TCHAR* Scenario, const TCHAR* Pacing, FFrameTimes::EMode Mode)
	{
		return Rows.FindByPredicate([Scenario, Pacing, Mode](const FPacingCeilingsRow& Row)
		{
			return FCString::Strcmp(Row.Scenario, Scenario) == 0 && FCString::Strcmp(Row.Pacing, Pacing) == 0 && FCString::Strcmp(Row.Mode, ModeName(Mode)) == 0;
		});
	}

	static FHeadCeilings PacingCeilingsFor(const TCHAR* Scenario, const TCHAR* Pacing, FFrameTimes::EMode Mode)
	{
		const FPacingCeilingsRow* FromClientStateRow = FindPacingCeilingsRow(FromClientStatePacingCeilingsRows, Scenario, Pacing, Mode);
		const FPacingCeilingsRow* Row = (FromClientStateRow != nullptr) ? FromClientStateRow : FindPacingCeilingsRow(PacingCeilingsRows, Scenario, Pacing, Mode);
		return (Row != nullptr) ? Row->Ceilings : FHeadCeilings{ 99.0, 99.0, 99.0, 99.0 };
	}

	/** The driver counters of one side, read at a phase boundary so the phase's deltas can be reported and judged. */
	struct FDriverCounters
	{
		uint64 StampOvershootFrames = 0;
		int32 MaxStampOvershootSteps = 0;
		uint64 StampUndershootFrames = 0;
		uint64 StampDilationSlipFrames = 0;
		uint64 DroppedSteps = 0;
		uint64 OffsetMoves = 0;
		int32 MaxOffsetMoveSteps = 0;
		uint64 RejectedByGuard = 0;
		uint64 RejectedByCooldown = 0;
		uint64 SlowModeFrames = 0;
		uint64 GameThreadResims = 0;

		static FDriverCounters Read(const UWorld* World)
		{
			FDriverCounters Counters;
			if (const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World))
			{
				const UCadenceSubsystem::FCadenceDriverStats& Stats = Cadence->GetDriverStats();
				Counters.StampOvershootFrames = Stats.TotalStampOvershootFrames;
				Counters.MaxStampOvershootSteps = Stats.MaxStampOvershootSteps;
				Counters.StampUndershootFrames = Stats.TotalStampUndershootFrames;
				Counters.StampDilationSlipFrames = Stats.TotalStampDilationSlipFrames;
				Counters.DroppedSteps = Stats.TotalDroppedStepsSeen;
				Counters.OffsetMoves = Stats.TotalOffsetMoves;
				Counters.MaxOffsetMoveSteps = Stats.MaxOffsetMoveSteps;
				Counters.RejectedByGuard = Stats.TotalResimRejectedByGuard;
				Counters.RejectedByCooldown = Stats.TotalResimRejectedByCooldown;
				Counters.SlowModeFrames = Stats.TotalSlowModeFrames;
				Counters.GameThreadResims = Stats.TotalGameThreadResims;
			}
			return Counters;
		}

		FDriverCounters Since(const FDriverCounters& Earlier) const
		{
			FDriverCounters Delta = *this;
			Delta.StampOvershootFrames -= Earlier.StampOvershootFrames;
			Delta.StampUndershootFrames -= Earlier.StampUndershootFrames;
			Delta.StampDilationSlipFrames -= Earlier.StampDilationSlipFrames;
			Delta.DroppedSteps -= Earlier.DroppedSteps;
			Delta.OffsetMoves -= Earlier.OffsetMoves;
			Delta.RejectedByGuard -= Earlier.RejectedByGuard;
			Delta.RejectedByCooldown -= Earlier.RejectedByCooldown;
			Delta.SlowModeFrames -= Earlier.SlowModeFrames;
			Delta.GameThreadResims -= Earlier.GameThreadResims;
			return Delta;
		}
	};

	/** What the client reported while a phase ran: every correction it compared and every resim it drove or skipped. */
	struct FProbe
	{
		TArray<FCadenceCorrectionReport> Corrections;
		TArray<FCadenceResimReport> Resims;
		/** Called for a resim that moved the head by more than BigCm, with the report, while set. */
		TFunction<void(const FCadenceResimReport&)> OnBigResim;
		double BigCm = 1.0;

		void Start(const UWorld* InClientWorld)
		{
			ClientWorld = InClientWorld;
			CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
			{
				if (Report.World == ClientWorld)
				{
					Corrections.Add(Report);
				}
			});
			ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
			{
				if (Report.World == ClientWorld)
				{
					Resims.Add(Report);
					if (OnBigResim && Report.MaxHeadCorrectionCm > BigCm)
					{
						OnBigResim(Report);
					}
				}
			});
		}

		void Stop()
		{
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
			UE::Cadence::Reports::OnResim().Remove(ResimHandle);
			CorrectionHandle.Reset();
			ResimHandle.Reset();
			ClientWorld = nullptr;
			OnBigResim = nullptr;
			Reset();
		}

		void Reset()
		{
			Corrections.Reset();
			Resims.Reset();
		}

		double MaxHead() const
		{
			double Max = 0.0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Max = FMath::Max(Max, Resim.MaxHeadCorrectionCm);
			}
			return Max;
		}

		uint64 MaxHeadFrame() const
		{
			const FCadenceResimReport* Worst = nullptr;
			for (const FCadenceResimReport& Resim : Resims)
			{
				if (Worst == nullptr || Resim.MaxHeadCorrectionCm > Worst->MaxHeadCorrectionCm)
				{
					Worst = &Resim;
				}
			}
			return Worst ? Worst->HeadFrame : 0;
		}

		double MeanHead() const
		{
			double Sum = 0.0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Sum += Resim.MaxHeadCorrectionCm;
			}
			return Resims.IsEmpty() ? 0.0 : Sum / Resims.Num();
		}

		double MaxPosErr() const
		{
			double Max = 0.0;
			for (const FCadenceCorrectionReport& Correction : Corrections)
			{
				Max = FMath::Max(Max, Correction.PosErrCm);
			}
			return Max;
		}

		double MeanPosErr() const
		{
			double Sum = 0.0;
			for (const FCadenceCorrectionReport& Correction : Corrections)
			{
				Sum += Correction.PosErrCm;
			}
			return Corrections.IsEmpty() ? 0.0 : Sum / Corrections.Num();
		}

		int32 NumHeadAbove(double Cm) const
		{
			int32 Num = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Num += (Resim.MaxHeadCorrectionCm > Cm) ? 1 : 0;
			}
			return Num;
		}

		int32 NumSkipped() const
		{
			int32 Num = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Num += Resim.bSkipped ? 1 : 0;
			}
			return Num;
		}

		/** The deepest resim of the phase, in recorded frames. */
		int32 MaxResimulatedFrames() const
		{
			int32 Max = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Max = FMath::Max(Max, Resim.ResimulatedFrames);
			}
			return Max;
		}

		int32 NumResimulatedFrames() const
		{
			int32 Num = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Num += Resim.ResimulatedFrames;
			}
			return Num;
		}

	private:
		const UWorld* ClientWorld = nullptr;
		FDelegateHandle CorrectionHandle;
		FDelegateHandle ResimHandle;
	};

	/** One frame of both sides, kept for the dump that follows a large correction. */
	struct FTimelineRecord
	{
		uint64 ClientFrame = 0;
		uint64 ClientStamp = 0;
		double ClientX = 0.0;
		double ClientStick = 0.0;
		uint64 ServerStamp = 0;
		double ServerX = 0.0;
		double ServerStick = 0.0;
	};
}

/** Where a client's prediction of its own kinematic pawn departs from the server's under the variable frame, per cause. */
BEGIN_DEFINE_SPEC(FCadenceDesyncSpec, "Cadence.Tests.VariableFrame.Desync", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Private::DesyncSpec::FProbe Probe;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ClientPawn;
	UEnhancedInputLocalPlayerSubsystem* ClientInput = nullptr;
	/** The stick the client injects before every frame; zero injects nothing, which releases the action. */
	FVector2D Stick = FVector2D::ZeroVector;
	/** The button is pressed for the next Run frame only: a tap. */
	bool bButtonTap = false;
	FString ScenarioName;
	FString VariantName;
	FString ModeLabel;
	FString PhaseLabel;
	UE::Cadence::Tests::Private::DesyncSpec::FDriverCounters ServerCountersAtPhase;
	UE::Cadence::Tests::Private::DesyncSpec::FDriverCounters ClientCountersAtPhase;
	TArray<UE::Cadence::Tests::Private::DesyncSpec::FTimelineRecord> Timeline;
	int32 NumDumps = 0;

	/** Cvars, worlds, Cadence engaged and a pawn possessed and enrolled on both sides; false (with an error) if any fails. */
	/** Judges a phase's head correction against its ceiling, or only reports it in a matrix run. */
	void Judge(const TCHAR* What, double HeadCm, double CeilingCm);

	/** Tests that the stick is released on both sides, that the server pawn has not moved since ServerXAtStop and that the owner stands where it does. */
	void JudgeStopped(double ServerXAtStop);

	/** Server: lands an entry of the client's stamped Frame as its input message would, so a case chooses exactly how late the entry is. */
	void ArriveOnServer(const UInputAction* Action, uint64 Frame, ETriggerEvent Events, const FVector& Value);

	/** The physics step the server is at. */
	uint64 ServerStep() const;

	bool SetUpScenario(const TCHAR* Scenario, const UE::Cadence::Tests::Private::DesyncSpec::FCVarSet& Variant, UE::Cadence::Tests::FFrameTimes::EMode Mode, const FCadenceTestPawnParams& Params, TConstArrayView<TPair<const TCHAR*, const TCHAR*>> ExtraCVars = {}, UE::Cadence::Tests::ECadenceTestProfile Profile = UE::Cadence::Tests::ECadenceTestProfile::AsConfigured);

	/** NumFrames frames, injecting the stick before each and recording both sides after each. */
	void Run(int32 NumFrames);

	/** Starts a phase: clears the probe and names the phase for the dumps. */
	void BeginPhase(const TCHAR* Phase);

	/** Logs one machine-readable line for the phase and returns the probe's largest head correction. */
	double Report(int32 Frames);

	/** Logs the PACING line: the driver counters each side accumulated over the phase. */
	void ReportPacing();

	/** The counters one side accumulated since the phase began. */
	UE::Cadence::Tests::Private::DesyncSpec::FDriverCounters CountersDelta(bool bServer) const;

	/** Logs the last frames of both sides and the last corrections, once a large correction happened. */
	void DumpTimeline(const FCadenceResimReport& Resim);
END_DEFINE_SPEC(FCadenceDesyncSpec)

bool FCadenceDesyncSpec::SetUpScenario(const TCHAR* Scenario, const UE::Cadence::Tests::Private::DesyncSpec::FCVarSet& Variant, UE::Cadence::Tests::FFrameTimes::EMode Mode, const FCadenceTestPawnParams& Params, TConstArrayView<TPair<const TCHAR*, const TCHAR*>> ExtraCVars, UE::Cadence::Tests::ECadenceTestProfile Profile)
{
	using namespace UE::Cadence::Tests;
	ScenarioName = Scenario;
	VariantName = Variant.Name;
	ModeLabel = Private::DesyncSpec::ModeName(Mode);
	PhaseLabel = TEXT("setup");
	FCadenceTestPawnParams PawnParams = Params;
	PawnParams.bPushOpaque = Variant.bPushOpaque;
	ACadenceTestPawn::NextParams = PawnParams;
	Stick = FVector2D::ZeroVector;
	bButtonTap = false;
	Timeline.Reset();
	NumDumps = 0;

	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	for (const TPair<FString, FString>& CVar : Variant.CVars)
	{
		Fixture.CVars.SetString(*CVar.Key, *CVar.Value);
	}
	for (const TPair<const TCHAR*, const TCHAR*>& CVar : ExtraCVars)
	{
		Fixture.CVars.SetString(CVar.Key, CVar.Value);
	}
	Fixture.LagFrames = 3;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.Profile = Profile;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UWorld* ClientWorld = Fixture.ClientContext.World;
	const bool bEngaged = Fixture.TickUntil([ServerWorld, ClientWorld]()
	{
		return UCadenceSubsystem::GetActiveFor(ServerWorld) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
	}, 300);
	if (!bEngaged)
	{
		AddError(TEXT("Cadence didn't engage on both sides within 300 ticks"));
		return false;
	}

	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Client = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ServerPawn = Server;
		ClientPawn = Client;
		return Server != nullptr && Client != nullptr && Server->IsEnrolled() && Client->IsEnrolled();
	}, 300);
	if (!bPawns)
	{
		AddError(FString::Printf(TEXT("No enrolled test pawn on both sides within 300 ticks (server %s, client %s)"),
			ServerPawn.IsValid() ? (ServerPawn->IsEnrolled() ? TEXT("enrolled") : TEXT("not enrolled")) : TEXT("none"),
			ClientPawn.IsValid() ? (ClientPawn->IsEnrolled() ? TEXT("enrolled") : TEXT("not enrolled")) : TEXT("none")));
		return false;
	}

	ClientInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(ClientWorld->GetFirstLocalPlayerFromController());
	if (ClientInput == nullptr)
	{
		AddError(TEXT("The client has no Enhanced Input local player subsystem"));
		return false;
	}
	/** A fast client runs several frames per tick and holds the stick through each of them, as the other modes hold it through the tick. */
	Fixture.BeforeFastClientFrame = [this]()
	{
		if (ClientInput != nullptr && !Stick.IsNearlyZero())
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
	};

	Probe.Start(ClientWorld);
	Probe.OnBigResim = [this](const FCadenceResimReport& Resim) { DumpTimeline(Resim); };
	return true;
}

void FCadenceDesyncSpec::Run(int32 NumFrames)
{
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		if (ClientInput != nullptr && !Stick.IsNearlyZero())
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		if (ClientInput != nullptr && bButtonTap)
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetButtonAction(), FInputActionValue(true), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
			bButtonTap = false;
		}
		Fixture.Tick(1);

		UE::Cadence::Tests::Private::DesyncSpec::FTimelineRecord Record;
		if (const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World))
		{
			Record.ClientFrame = ClientCadence->GetCadenceFrameNumber();
			Record.ClientStamp = ClientCadence->GetPhysicsStateFrame();
		}
		if (const UCadenceSubsystem* ServerCadence = UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World))
		{
			Record.ServerStamp = ServerCadence->GetPhysicsStateFrame();
		}
		if (ClientPawn.IsValid())
		{
			Record.ClientX = ClientPawn->GetActorLocation().X;
			Record.ClientStick = ClientPawn->HeldInput.X;
		}
		if (ServerPawn.IsValid())
		{
			Record.ServerX = ServerPawn->GetActorLocation().X;
			Record.ServerStick = ServerPawn->HeldInput.X;
		}
		Timeline.Add(Record);
		if (Timeline.Num() > 48)
		{
			Timeline.RemoveAt(0, Timeline.Num() - 48, EAllowShrinking::No);
		}
	}
}

void FCadenceDesyncSpec::BeginPhase(const TCHAR* Phase)
{
	using namespace UE::Cadence::Tests::Private::DesyncSpec;
	PhaseLabel = Phase;
	Probe.Reset();
	ServerCountersAtPhase = FDriverCounters::Read(Fixture.ServerContext.World);
	ClientCountersAtPhase = FDriverCounters::Read(Fixture.ClientContext.World);
}

UE::Cadence::Tests::Private::DesyncSpec::FDriverCounters FCadenceDesyncSpec::CountersDelta(bool bServer) const
{
	using namespace UE::Cadence::Tests::Private::DesyncSpec;
	return bServer ? FDriverCounters::Read(Fixture.ServerContext.World).Since(ServerCountersAtPhase) : FDriverCounters::Read(Fixture.ClientContext.World).Since(ClientCountersAtPhase);
}

void FCadenceDesyncSpec::ReportPacing()
{
	using namespace UE::Cadence::Tests::Private::DesyncSpec;
	const FDriverCounters Server = CountersDelta(true);
	const FDriverCounters Client = CountersDelta(false);
	AddInfo(FString::Printf(TEXT("PACING|scenario=%s|variant=%s|mode=%s|phase=%s|serverOvershootFrames=%llu|serverMaxOvershootSteps=%d|serverSlipFrames=%llu|serverDroppedSteps=%llu|clientOvershootFrames=%llu|clientMaxOvershootSteps=%d|clientSlipFrames=%llu|clientDroppedSteps=%llu|offsetMoves=%llu|maxOffsetMoveSteps=%d|rejectedGuard=%llu|rejectedCooldown=%llu|slowModeFrames=%llu|gtResims=%llu"),
		*ScenarioName, *VariantName, *ModeLabel, *PhaseLabel,
		static_cast<unsigned long long>(Server.StampOvershootFrames), Server.MaxStampOvershootSteps, static_cast<unsigned long long>(Server.StampDilationSlipFrames), static_cast<unsigned long long>(Server.DroppedSteps),
		static_cast<unsigned long long>(Client.StampOvershootFrames), Client.MaxStampOvershootSteps, static_cast<unsigned long long>(Client.StampDilationSlipFrames), static_cast<unsigned long long>(Client.DroppedSteps),
		static_cast<unsigned long long>(Client.OffsetMoves), Client.MaxOffsetMoveSteps, static_cast<unsigned long long>(Client.RejectedByGuard), static_cast<unsigned long long>(Client.RejectedByCooldown),
		static_cast<unsigned long long>(Client.SlowModeFrames), static_cast<unsigned long long>(Client.GameThreadResims)));
}

double FCadenceDesyncSpec::Report(int32 Frames)
{
	const double MaxHead = Probe.MaxHead();
	AddInfo(FString::Printf(TEXT("DESYNC|scenario=%s|variant=%s|mode=%s|phase=%s|frames=%d|resims=%d|corrections=%d|maxPos=%.3f|meanPos=%.3f|maxHead=%.3f|meanHead=%.3f|headAbove1cm=%d|maxHeadFrame=%llu|serverX=%.1f|clientX=%.1f|skipped=%d|replayed=%d"),
		*ScenarioName, *VariantName, *ModeLabel, *PhaseLabel, Frames, Probe.Resims.Num(), Probe.Corrections.Num(), Probe.MaxPosErr(), Probe.MeanPosErr(), MaxHead, Probe.MeanHead(), Probe.NumHeadAbove(1.0),
		static_cast<unsigned long long>(Probe.MaxHeadFrame()), ServerPawn.IsValid() ? ServerPawn->GetActorLocation().X : 0.0, ClientPawn.IsValid() ? ClientPawn->GetActorLocation().X : 0.0,
		Probe.NumSkipped(), Probe.NumResimulatedFrames()));
	return MaxHead;
}

void FCadenceDesyncSpec::DumpTimeline(const FCadenceResimReport& Resim)
{
	/** The first two per scenario are enough to see the pattern; CADENCE_DESYNC_DUMPS in the environment asks for more. */
	static const int32 MaxDumps = FMath::Max(2, FCString::Atoi(*FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_DESYNC_DUMPS"))));
	if (NumDumps >= MaxDumps || PhaseLabel == TEXT("setup"))
	{
		return;
	}
	++NumDumps;
	AddInfo(FString::Printf(TEXT("TIMELINE|%s|%s|%s|%s|resim rewind=%llu head=%llu replayed=%d maxHead=%.3f"), *ScenarioName, *VariantName, *ModeLabel, *PhaseLabel,
		static_cast<unsigned long long>(Resim.RewindFrame), static_cast<unsigned long long>(Resim.HeadFrame), Resim.ResimulatedFrames, Resim.MaxHeadCorrectionCm));
	const int32 First = FMath::Max(0, Timeline.Num() - 12);
	for (int32 Index = First; Index < Timeline.Num(); ++Index)
	{
		const UE::Cadence::Tests::Private::DesyncSpec::FTimelineRecord& Record = Timeline[Index];
		int64 ClientStep = 0;
		double ClientFraction = 0.0;
		int64 ServerStep = 0;
		double ServerFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(static_cast<int64>(Record.ClientStamp), ClientStep, ClientFraction);
		UCadenceSubsystem::DecodeStamp(static_cast<int64>(Record.ServerStamp), ServerStep, ServerFraction);
		AddInfo(FString::Printf(TEXT("TIMELINE|  lf=%llu client %lld+%.3f x=%.2f stick=%.1f | server %lld+%.3f x=%.2f stick=%.1f"),
			static_cast<unsigned long long>(Record.ClientFrame), static_cast<long long>(ClientStep), ClientFraction, Record.ClientX, Record.ClientStick,
			static_cast<long long>(ServerStep), ServerFraction, Record.ServerX, Record.ServerStick));
	}
	const int32 FirstCorrection = FMath::Max(0, Probe.Corrections.Num() - 4);
	for (int32 Index = FirstCorrection; Index < Probe.Corrections.Num(); ++Index)
	{
		const FCadenceCorrectionReport& Correction = Probe.Corrections[Index];
		int64 ServerStep = 0;
		double ServerFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(static_cast<int64>(Correction.ServerFrame), ServerStep, ServerFraction);
		AddInfo(FString::Printf(TEXT("TIMELINE|  correction sf=%lld+%.3f lf=%llu posErr=%.3f"), static_cast<long long>(ServerStep), ServerFraction, static_cast<unsigned long long>(Correction.LocalFrame), Correction.PosErrCm));
	}
}

void FCadenceDesyncSpec::Judge(const TCHAR* What, double HeadCm, double CeilingCm)
{
	/** A matrix run measures and reports; the regression run judges. */
	if (UE::Cadence::Tests::Private::DesyncSpec::IsMatrixRun())
	{
		AddInfo(FString::Printf(TEXT("%s: corrected by %.3f cm"), What, HeadCm));
		return;
	}
	TestTrue(FString::Printf(TEXT("%s is corrected by under %.2f cm (%.3f)"), What, CeilingCm, HeadCm), HeadCm < CeilingCm);
}

void FCadenceDesyncSpec::ArriveOnServer(const UInputAction* Action, uint64 Frame, ETriggerEvent Events, const FVector& Value)
{
	FCadenceNetInputEntry Entry;
	Entry.Frame = static_cast<uint32>(Frame);
	Entry.ValueType = static_cast<uint8>(Action->ValueType);
	Entry.Value = Value;
	Entry.TriggerEventMask = static_cast<uint8>(Events);
	UCadenceInputSubsystem::IngestReplicatedServerInput(Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId), Action, Frame, Entry);
}

uint64 FCadenceDesyncSpec::ServerStep() const
{
	return UCadenceSubsystem::GetCadenceServerFrameNumber(Fixture.ServerContext.World);
}

void FCadenceDesyncSpec::JudgeStopped(double ServerXAtStop)
{
	using namespace UE::Cadence::Tests::Private::DesyncSpec;
	if (!ServerPawn.IsValid() || !ClientPawn.IsValid())
	{
		AddError(TEXT("A pawn went away before it could be judged as stopped"));
		return;
	}
	const double ServerX = ServerPawn->GetActorLocation().X;
	const double ClientX = ClientPawn->GetActorLocation().X;
	const double ServerMovedCm = FMath::Abs(ServerX - ServerXAtStop);
	const double ApartCm = FMath::Abs(ClientX - ServerX);
	AddInfo(FString::Printf(TEXT("STOPPED|scenario=%s|variant=%s|mode=%s|phase=%s|serverMoved=%.3f|apart=%.3f|serverStick=%.2f|clientStick=%.2f"),
		*ScenarioName, *VariantName, *ModeLabel, *PhaseLabel, ServerMovedCm, ApartCm, ServerPawn->HeldInput.X, ClientPawn->HeldInput.X));
	TestTrue(FString::Printf(TEXT("the server's stick is released (%.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.IsNearlyZero());
	TestTrue(FString::Printf(TEXT("the owner's stick is released (%.2f)"), ClientPawn->HeldInput.X), ClientPawn->HeldInput.IsNearlyZero());
	TestTrue(FString::Printf(TEXT("the server pawn stood still once the stick was released (moved %.1f cm)"), ServerMovedCm), ServerMovedCm < StoppedCm);
	TestTrue(FString::Printf(TEXT("the owner stands where the server stopped (%.1f cm apart)"), ApartCm), ApartCm < StoppedCm);
}

void FCadenceDesyncSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::DesyncSpec;

	AfterEach([this]()
	{
		Probe.Stop();
		ClientInput = nullptr;
		ServerPawn.Reset();
		ClientPawn.Reset();
		Fixture.TearDown();
	});

	for (const FCVarSet& Variant : GetVariants())
	{
		for (const FFrameTimes::EMode Mode : GetModes())
		{
			const FString Suffix = FString::Printf(TEXT(" (%s, %s)"), *Variant.Name, ModeName(Mode));

			It(*(TEXT("a held stick on a linear pawn: press, steady and release corrections") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("HeldLinear"), Variant, Mode, Params))
				{
					return;
				}
				Run(30);

				/** 30 frames cover the round trip, so the press's correction lands in its own phase. */
				BeginPhase(TEXT("press"));
				Stick = FVector2D(1.0, 0.0);
				Run(30);
				const double PressHead = Report(30);

				BeginPhase(TEXT("steady"));
				Run(60);
				const double SteadyHead = Report(60);
				TestTrue(TEXT("The server corrected the client at least once while it moved"), Probe.Resims.Num() > 0);

				BeginPhase(TEXT("release"));
				Stick = FVector2D::ZeroVector;
				Run(30);
				const double ReleaseHead = Report(30);

				BeginPhase(TEXT("tail"));
				Run(30);
				const double TailHead = Report(30);

				const FHeadCeilings Ceilings = CeilingsFor(TEXT("HeldLinear"), Mode);
				Judge(TEXT("Steady motion"), SteadyHead, Ceilings.Steady);
				Judge(TEXT("The press"), PressHead, Ceilings.Press);
				Judge(TEXT("The release"), ReleaseHead, Ceilings.Release);
				Judge(TEXT("The tail"), TailHead, Ceilings.Tail);
			});

			It(*(TEXT("a held stick on a vehicle pawn: acceleration, drag and steering under the frame cuts") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Vehicle;
				if (!SetUpScenario(TEXT("HeldVehicle"), Variant, Mode, Params))
				{
					return;
				}
				Run(30);

				BeginPhase(TEXT("press"));
				Stick = FVector2D(1.0, 0.5);
				Run(30);
				const double PressHead = Report(30);

				BeginPhase(TEXT("steady"));
				Run(90);
				const double SteadyHead = Report(90);
				TestTrue(TEXT("The server corrected the client at least once while it drove"), Probe.Resims.Num() > 0);

				BeginPhase(TEXT("release"));
				Stick = FVector2D::ZeroVector;
				Run(30);
				const double ReleaseHead = Report(30);

				BeginPhase(TEXT("tail"));
				Run(45);
				const double TailHead = Report(45);

				const FHeadCeilings Ceilings = CeilingsFor(TEXT("HeldVehicle"), Mode);
				Judge(TEXT("Driving"), SteadyHead, Ceilings.Steady);
				Judge(TEXT("The press"), PressHead, Ceilings.Press);
				Judge(TEXT("The release"), ReleaseHead, Ceilings.Release);
				Judge(TEXT("The tail"), TailHead, Ceilings.Tail);
			});

			It(*(TEXT("stick pulses on a linear pawn: every press and release edge") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("Pulses"), Variant, Mode, Params))
				{
					return;
				}
				Run(30);
				BeginPhase(TEXT("pulses"));
				for (int32 Pulse = 0; Pulse < 6; ++Pulse)
				{
					Stick = FVector2D(1.0, 0.0);
					Run(8);
					Stick = FVector2D::ZeroVector;
					Run(8);
				}
				Run(24);
				const double PulseHead = Report(120);
				Judge(TEXT("Pulses"), PulseHead, CeilingsFor(TEXT("Pulses"), Mode).Press);
			});
		}
	}

	/** Source 5: network time dilation moves the client's physics clock, not the dt its predicted ticks integrate. */
	TArray<const FCVarSet*> DilationVariants;
	if (IsMatrixRun())
	{
		for (const TCHAR* Name : { TEXT("Stock"), TEXT("OnlyClock"), TEXT("All"), TEXT("Skip"), TEXT("Weighted"), TEXT("WeightedSkip") })
		{
			DilationVariants.Add(&FindVariant(Name));
		}
	}
	else
	{
		for (const FCVarSet& Variant : GetVariants())
		{
			DilationVariants.Add(&Variant);
		}
	}
	for (const FCVarSet* VariantPtr : DilationVariants)
	{
		for (const FFrameTimes::EMode Mode : GetModes())
		{
			const FCVarSet& Variant = *VariantPtr;
			const FString Suffix = FString::Printf(TEXT(" (%s, %s)"), *Variant.Name, ModeName(Mode));
			It(*(TEXT("a held stick on a linear pawn while the client's physics clock runs 5 percent fast") + Suffix), [this, &Variant, Mode]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				/** The forced dilation is the clock under test, not a client falling behind, so the slow-client relaxation stays out of it. */
				const TPair<const TCHAR*, const TCHAR*> Dilation[] = { { TEXT("np2.TimeDilationMin"), TEXT("1.05") }, { TEXT("np2.TimeDilationMax"), TEXT("1.05") }, { TEXT("cadence.Perf.PinnedDilationSeconds"), TEXT("0") } };
				if (!SetUpScenario(TEXT("Dilation"), Variant, Mode, Params, Dilation))
				{
					return;
				}
				Run(60);

				BeginPhase(TEXT("press"));
				Stick = FVector2D(1.0, 0.0);
				Run(30);
				const double PressHead = Report(30);

				BeginPhase(TEXT("steady"));
				Run(90);
				const double SteadyHead = Report(90);
				TestTrue(TEXT("The server corrected the client at least once while it moved"), Probe.Resims.Num() > 0);
				const FHeadCeilings Ceilings = CeilingsFor(TEXT("Dilation"), Mode);
				Judge(TEXT("Steady motion under dilation"), SteadyHead, Ceilings.Steady);
				Judge(TEXT("The press under dilation"), PressHead, Ceilings.Press);
			});
		}
	}

	/** The shipped pacing: p.AsyncPhysicsBlockMode 2 caps the steps a frame dispatches, and slow or hitching frames meet the cap. One ceilings row per scenario, pacing and mode; the matrix run keeps to the variants above. */
	if (!IsMatrixRun())
	{
		for (const FPacing& Pacing : GetPacings())
		{
			for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableSlow, FFrameTimes::EMode::HitchClient, FFrameTimes::EMode::HitchServer })
			{
				const FString Suffix = FString::Printf(TEXT(" (%s pacing, %s)"), Pacing.Name, ModeName(Mode));
				It(*(TEXT("a held stick on a linear pawn under a physics pacing: corrections, frame-end stamps and dropped steps") + Suffix), [this, &Pacing, Mode]()
				{
					FCadenceTestPawnParams Params;
					Params.Model = ECadenceTestPawnModel::Linear;
					const TPair<const TCHAR*, const TCHAR*> PacingCVars[] = { { TEXT("p.AsyncPhysicsBlockMode"), Pacing.BlockMode }, { TEXT("p.MaxPhysicsStepsPerGameTick"), Pacing.MaxSteps } };
					/** A hitch under a capped pacing drops steps, which moves the tick offset past the input send window: Cadence warns of that. */
					if (IsCappedPacing(Pacing) && (Mode == FFrameTimes::EMode::HitchClient || Mode == FFrameTimes::EMode::HitchServer))
					{
						AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
					}
					if (!SetUpScenario(TEXT("HeldLinear"), GetVariants()[0], Mode, Params, PacingCVars))
					{
						return;
					}
					VariantName = Pacing.Name;
					Run(30);
					/** The counters from here: the engage frames before the pawn is enrolled are not the pacing's. */
					const FDriverCounters ServerAtStart = FDriverCounters::Read(Fixture.ServerContext.World);
					const FDriverCounters ClientAtStart = FDriverCounters::Read(Fixture.ClientContext.World);

					BeginPhase(TEXT("press"));
					Stick = FVector2D(1.0, 0.0);
					Run(30);
					const double PressHead = Report(30);
					ReportPacing();

					BeginPhase(TEXT("steady"));
					Run(90);
					const double SteadyHead = Report(90);
					ReportPacing();
					/** The fixed model resims on the physics thread, where the probe sees the reports; the variable frame resims frames the probe counts. */
					TestTrue(Mode == FFrameTimes::EMode::Fixed ? TEXT("the client was corrected while the stick was held") : TEXT("the client resimulated frames while the stick was held"),
						Mode == FFrameTimes::EMode::Fixed ? Probe.Resims.Num() > 0 : Probe.NumResimulatedFrames() > 0);

					BeginPhase(TEXT("release"));
					Stick = FVector2D::ZeroVector;
					Run(30);
					const double ReleaseHead = Report(30);
					ReportPacing();

					BeginPhase(TEXT("tail"));
					Run(90);
					const double TailHead = Report(90);
					ReportPacing();

					const FHeadCeilings Ceilings = PacingCeilingsFor(TEXT("HeldLinear"), Pacing.Name, Mode);
					Judge(TEXT("Steady motion"), SteadyHead, Ceilings.Steady);
					Judge(TEXT("The press"), PressHead, Ceilings.Press);
					Judge(TEXT("The release"), ReleaseHead, Ceilings.Release);
					Judge(TEXT("The tail"), TailHead, Ceilings.Tail);

					/** The frame-end stamps never run past the steps the solver dispatched, cap or no cap. */
					const FDriverCounters ServerTotals = FDriverCounters::Read(Fixture.ServerContext.World).Since(ServerAtStart);
					const FDriverCounters ClientTotals = FDriverCounters::Read(Fixture.ClientContext.World).Since(ClientAtStart);
					TestEqual(TEXT("server frames whose frame-end stamp ran past the clock"), static_cast<int32>(ServerTotals.StampOvershootFrames), 0);
					TestEqual(TEXT("client frames whose frame-end stamp ran past the clock"), static_cast<int32>(ClientTotals.StampOvershootFrames), 0);
					/** The fixture waits each solver out, so the cap sampled before the tick is exact and no stamp stops short of the clock either. */
					TestEqual(TEXT("server frames whose frame-end stamp stopped short of the clock"), static_cast<int32>(ServerTotals.StampUndershootFrames), 0);
					TestEqual(TEXT("client frames whose frame-end stamp stopped short of the clock"), static_cast<int32>(ClientTotals.StampUndershootFrames), 0);
					const bool bHitch = (Mode == FFrameTimes::EMode::HitchClient || Mode == FFrameTimes::EMode::HitchServer);
					if (IsCappedPacing(Pacing) && bHitch)
					{
						TestTrue(FString::Printf(TEXT("the capped pacing dropped steps on the hitches (server %llu, client %llu)"), static_cast<unsigned long long>(ServerTotals.DroppedSteps), static_cast<unsigned long long>(ClientTotals.DroppedSteps)), ServerTotals.DroppedSteps + ClientTotals.DroppedSteps > 0);
					}
					if (!IsCappedPacing(Pacing))
					{
						TestEqual(TEXT("steps dropped under a blocking pacing"), static_cast<int32>(ServerTotals.DroppedSteps + ClientTotals.DroppedSteps), 0);
					}
				});
			}
		}

		/** A client at 120 ms frames: under the cap it falls behind simulated time, the dilation pins, the server moves the tick offset; under a blocking pacing none of that. */
		for (const FPacing& Pacing : GetPacings())
		{
			if (FCString::Strcmp(Pacing.Name, TEXT("DoNoBlock6")) == 0)
			{
				continue;
			}
			It(*FString::Printf(TEXT("a client at 120 ms frames under the %s pacing: the tick offset, the dilation pin and the slow-client relaxation"), Pacing.Name), [this, &Pacing]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				const TPair<const TCHAR*, const TCHAR*> CVars[] = { { TEXT("p.AsyncPhysicsBlockMode"), Pacing.BlockMode }, { TEXT("p.MaxPhysicsStepsPerGameTick"), Pacing.MaxSteps }, { TEXT("np2.TickOffsetCorrectionTimeLimit"), TEXT("1000") } };
				/** The tick offset moves past the input send window as the client falls behind or recovers, which Cadence warns of. */
				AddExpectedMessagePlain(TEXT("Network physics tick offset moved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
				if (!SetUpScenario(TEXT("ConstantSlow"), GetVariants()[0], FFrameTimes::EMode::ConstantSlow, Params, CVars))
				{
					return;
				}
				VariantName = Pacing.Name;
				Run(30);

				BeginPhase(TEXT("slow"));
				Stick = FVector2D(1.0, 0.0);
				Run(240);
				const double SlowHead = Report(240);
				ReportPacing();
				TestTrue(TEXT("the client resimulated frames while it ran at 120 ms frames"), Probe.NumResimulatedFrames() > 0);
				const FDriverCounters ClientSlow = CountersDelta(false);

				/** The client recovers its frame rate: the offset settles and the corrections return to the usual size. */
				BeginPhase(TEXT("recover"));
				Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
				Run(120);
				const double RecoverHead = Report(120);
				ReportPacing();
				const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
				TestTrue(TEXT("the slow-client relaxation released during the recovery"), ClientCadence != nullptr && !ClientCadence->GetDriverStats().bSlowMode);

				const FHeadCeilings Ceilings = PacingCeilingsFor(TEXT("ConstantSlow"), Pacing.Name, FFrameTimes::EMode::ConstantSlow);
				Judge(TEXT("The slow phase"), SlowHead, Ceilings.Steady);
				Judge(TEXT("The recovery"), RecoverHead, Ceilings.Tail);
				if (IsCappedPacing(Pacing))
				{
					TestTrue(FString::Printf(TEXT("the server moved the tick offset while the client fell behind (%llu move(s), the largest %d steps)"), static_cast<unsigned long long>(ClientSlow.OffsetMoves), ClientSlow.MaxOffsetMoveSteps), ClientSlow.OffsetMoves > 0);
					TestTrue(TEXT("the slow-client relaxation engaged while the client fell behind"), ClientSlow.SlowModeFrames > 0);
				}
				else
				{
					TestEqual(TEXT("tick offset moves under a blocking pacing"), static_cast<int32>(ClientSlow.OffsetMoves), 0);
				}
			});
		}

		/** A release inside a client hitch frame reaches the server a hitch late and must still end the stick there; a null pacing is the engine's own p.AsyncPhysicsBlockMode 0. */
		const auto DefineReleaseInHitch = [this](const FPacing* Pacing)
		{
			const FString TestName = (Pacing != nullptr)
				? FString::Printf(TEXT("a release inside a client hitch frame stops the pawn on the server and on the owner (%s pacing, HitchClient)"), Pacing->Name)
				: FString(TEXT("a release inside a client hitch frame stops the pawn on the server and on the owner (HitchClient)"));
			It(*TestName, [this, Pacing]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				TArray<TPair<const TCHAR*, const TCHAR*>> PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), TEXT("0") } };
				if (Pacing != nullptr)
				{
					PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), Pacing->BlockMode }, { TEXT("p.MaxPhysicsStepsPerGameTick"), Pacing->MaxSteps } };
				}
				if (!SetUpScenario(TEXT("HitchRelease"), GetVariants()[0], FFrameTimes::EMode::HitchClient, Params, PacingCVars))
				{
					return;
				}
				if (Pacing != nullptr)
				{
					VariantName = Pacing->Name;
				}
				Run(30);
				BeginPhase(TEXT("press"));
				Stick = FVector2D(1.0, 0.0);
				Run(30);
				Report(30);

				/** The next hitch frame takes the release: the steady phase runs to the frame before it. */
				BeginPhase(TEXT("steady"));
				int32 SteadyFrames = 0;
				while (Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames != FFrameTimes::HitchEveryFrames - 1 && SteadyFrames < FFrameTimes::HitchEveryFrames)
				{
					Run(1);
					++SteadyFrames;
				}
				const double SteadyHead = Report(SteadyFrames);
				TestTrue(TEXT("the client resimulated frames while the stick was held"), Probe.NumResimulatedFrames() > 0);
				TestEqual(TEXT("the next frame is the client's hitch frame"), Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames, FFrameTimes::HitchEveryFrames - 1);
				TestTrue(TEXT("the server holds the stick before the release"), ServerPawn.IsValid() && ServerPawn->HeldInput.X > 0.5);

				BeginPhase(TEXT("release"));
				Stick = FVector2D::ZeroVector;
				Run(30);
				const double ReleaseHead = Report(30);
				TestTrue(TEXT("the release in the hitch frame was resimulated"), Probe.NumResimulatedFrames() > 0);
				if (Pacing != nullptr && IsCappedPacing(*Pacing))
				{
					const FDriverCounters ClientRelease = CountersDelta(false);
					TestTrue(FString::Printf(TEXT("the hitch frame dropped client steps (%llu)"), static_cast<unsigned long long>(ClientRelease.DroppedSteps)), ClientRelease.DroppedSteps > 0);
				}
				if (!ServerPawn.IsValid() || !ClientPawn.IsValid())
				{
					AddError(TEXT("A pawn went away during the release"));
					return;
				}
				TestTrue(FString::Printf(TEXT("the server ended the stick within 30 frames of the release (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.IsNearlyZero());
				const double ServerXAfterRelease = ServerPawn->GetActorLocation().X;

				BeginPhase(TEXT("tail"));
				Run(90);
				const double TailHead = Report(90);
				JudgeStopped(ServerXAfterRelease);

				const FHeadCeilings Ceilings = PacingCeilingsFor(TEXT("HitchRelease"), (Pacing != nullptr) ? Pacing->Name : TEXT("Default"), FFrameTimes::EMode::HitchClient);
				Judge(TEXT("Steady motion"), SteadyHead, Ceilings.Steady);
				Judge(TEXT("The release in the hitch frame"), ReleaseHead, Ceilings.Release);
				Judge(TEXT("The tail"), TailHead, Ceilings.Tail);
			});
		};
		DefineReleaseInHitch(nullptr);
		for (const FPacing& Pacing : GetPacings())
		{
			DefineReleaseInHitch(&Pacing);
		}

		It(TEXT("the built-in actor source refuses the owning client's autonomous pawn, which no server state would reach (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("ActorSourceRefusal"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params))
			{
				return;
			}
			UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (!TestNotNull(TEXT("The client has a state cache"), StateCache) || !TestTrue(TEXT("The client's pawn is an autonomous proxy"), ClientPawn->GetLocalRole() == ROLE_AutonomousProxy))
			{
				return;
			}
			AddExpectedMessagePlain(TEXT("RegisterActorSource refused"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TestEqual(TEXT("RegisterActorSource refuses the autonomous pawn"), StateCache->RegisterActorSource(ClientPawn.Get()), static_cast<int32>(INDEX_NONE));
			TestTrue(TEXT("The pawn stays tracked through its own source"), StateCache->IsTracked(ClientPawn.Get()));
		});

		It(TEXT("a stick held through a client hitch keeps firing on the server after the hitch (HitchClient)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			const TPair<const TCHAR*, const TCHAR*> PacingCVars[] = { { TEXT("p.AsyncPhysicsBlockMode"), TEXT("0") } };
			if (!SetUpScenario(TEXT("HeldThroughHitch"), GetVariants()[0], FFrameTimes::EMode::HitchClient, Params, PacingCVars))
			{
				return;
			}
			Run(30);
			Stick = FVector2D(1.0, 0.0);
			Run(10);
			/** Frames in a row in which the server fired no stick event, and how many frames had none: once over the steady frames before the hitch, once over the frames after it. */
			const auto CountIdleFrames = [this](int32 NumFrames, int32& OutLongestRun)
			{
				int32 NumIdle = 0;
				int32 IdleRun = 0;
				OutLongestRun = 0;
				for (int32 Frame = 0; Frame < NumFrames && ServerPawn.IsValid(); ++Frame)
				{
					const int32 Before = ServerPawn->NumInputEvents;
					Run(1);
					const bool bIdle = ServerPawn.IsValid() && ServerPawn->NumInputEvents == Before;
					IdleRun = bIdle ? IdleRun + 1 : 0;
					NumIdle += bIdle ? 1 : 0;
					OutLongestRun = FMath::Max(OutLongestRun, IdleRun);
				}
				return NumIdle;
			};
			int32 SteadyFrames = 0;
			while (Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames != FFrameTimes::HitchEveryFrames - 41 && SteadyFrames < 2 * FFrameTimes::HitchEveryFrames)
			{
				Run(1);
				++SteadyFrames;
			}
			int32 SteadyLongest = 0;
			const int32 SteadyIdle = CountIdleFrames(40, SteadyLongest);
			TestEqual(TEXT("the next frame is the client's hitch frame"), Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames, FFrameTimes::HitchEveryFrames - 1);
			Run(1);
			int32 AfterLongest = 0;
			const int32 AfterIdle = CountIdleFrames(80, AfterLongest);
			AddInfo(FString::Printf(TEXT("HELDHITCH|steadyIdle=%d of 40|steadyLongestRun=%d|afterIdle=%d of 80|afterLongestRun=%d"), SteadyIdle, SteadyLongest, AfterIdle, AfterLongest));
			/** The hitch costs the held stick a few frames once (7 measured); a level that lapses at the hold-forward bound and comes back, over and over, would show runs about twice that. */
			TestTrue(FString::Printf(TEXT("the server never went %d frames in a row without the held stick after the hitch (longest %d)"), MaxIdleFramesAfterHitch, AfterLongest), AfterLongest < MaxIdleFramesAfterHitch);
		});

		It(TEXT("a release inside a client hitch longer than the input history stops the pawn on the server and on the owner (HitchClient)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			const TPair<const TCHAR*, const TCHAR*> PacingCVars[] = { { TEXT("p.AsyncPhysicsBlockMode"), TEXT("0") } };
			if (!SetUpScenario(TEXT("LongHitchRelease"), GetVariants()[0], FFrameTimes::EMode::HitchClient, Params, PacingCVars))
			{
				return;
			}
			Run(30);
			Stick = FVector2D(1.0, 0.0);
			int32 HeldFrames = 0;
			while (Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames != FFrameTimes::HitchEveryFrames - 1 && HeldFrames < 2 * FFrameTimes::HitchEveryFrames)
			{
				Run(1);
				++HeldFrames;
			}
			TestEqual(TEXT("the next frame is the client's hitch frame"), Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames, FFrameTimes::HitchEveryFrames - 1);
			TestTrue(TEXT("the server holds the stick before the release"), ServerPawn.IsValid() && ServerPawn->HeldInput.X > 0.5);

			/** One client frame of a second and a half, in which the server runs past its whole input history: the release of that frame is stamped for a step older than any ring holds. */
			Stick = FVector2D::ZeroVector;
			{
				TGuardValue<float> LongHitch(FFrameTimes::HitchOverrideSeconds, LongHitchSeconds);
				Run(1);
			}
			Run(60);
			if (!ServerPawn.IsValid() || !ClientPawn.IsValid())
			{
				AddError(TEXT("A pawn went away during the release"));
				return;
			}
			TestTrue(FString::Printf(TEXT("the server ended the stick within 60 frames of the release (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.IsNearlyZero());
			const double ServerXAfterRelease = ServerPawn->GetActorLocation().X;
			Run(90);
			JudgeStopped(ServerXAfterRelease);
		});

		/** A stick pressed just after a client hitch: under a capped pacing the hitch left the client steps behind, so its input reaches the server late and must still move the pawn there. */
		const auto DefinePressAfterHitch = [this](const FPacing* Pacing)
		{
			const FString TestName = (Pacing != nullptr)
				? FString::Printf(TEXT("a stick pressed after a client hitch moves the pawn on the server and its release stops it (%s pacing, HitchClient)"), Pacing->Name)
				: FString(TEXT("a stick pressed after a client hitch moves the pawn on the server and its release stops it (HitchClient)"));
			It(*TestName, [this, Pacing]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				TArray<TPair<const TCHAR*, const TCHAR*>> PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), TEXT("0") } };
				if (Pacing != nullptr)
				{
					PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), Pacing->BlockMode }, { TEXT("p.MaxPhysicsStepsPerGameTick"), Pacing->MaxSteps } };
				}
				if (!SetUpScenario(TEXT("HitchPress"), GetVariants()[0], FFrameTimes::EMode::HitchClient, Params, PacingCVars))
				{
					return;
				}
				if (Pacing != nullptr)
				{
					VariantName = Pacing->Name;
				}
				Run(30);

				/** Idle through the client's next hitch frame and a few frames past it. */
				BeginPhase(TEXT("hitch"));
				int32 IdleFrames = 0;
				while (Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames != FFrameTimes::HitchEveryFrames - 1 && IdleFrames < FFrameTimes::HitchEveryFrames)
				{
					Run(1);
					++IdleFrames;
				}
				Run(1 + FramesPastHitch);
				Report(IdleFrames + 1 + FramesPastHitch);
				ReportPacing();
				if (!ServerPawn.IsValid() || !ClientPawn.IsValid())
				{
					AddError(TEXT("A pawn went away during the hitch"));
					return;
				}
				const double ServerXBeforePress = ServerPawn->GetActorLocation().X;
				const double ClientXBeforePress = ClientPawn->GetActorLocation().X;

				BeginPhase(TEXT("press"));
				Stick = FVector2D(1.0, 0.0);
				Run(HeldFramesAfterHitch);
				Report(HeldFramesAfterHitch);
				ReportPacing();
				const double ServerTravelCm = ServerPawn->GetActorLocation().X - ServerXBeforePress;
				const double ClientTravelCm = ClientPawn->GetActorLocation().X - ClientXBeforePress;
				TestTrue(FString::Printf(TEXT("the server pawn moved while the stick was held (%.1f cm, the owner %.1f cm)"), ServerTravelCm, ClientTravelCm), ServerTravelCm > 0.5 * Params.MaxSpeed * HeldFramesAfterHitch * FFrameTimes::MinSeconds);

				BeginPhase(TEXT("release"));
				Stick = FVector2D::ZeroVector;
				Run(30);
				Report(30);
				TestTrue(FString::Printf(TEXT("the server ended the stick within 30 frames of the release (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.IsNearlyZero());
				const double ServerXAfterRelease = ServerPawn->GetActorLocation().X;

				BeginPhase(TEXT("tail"));
				Run(60);
				Report(60);
				JudgeStopped(ServerXAfterRelease);
			});
		};
		DefinePressAfterHitch(nullptr);
		for (const FPacing& Pacing : GetPacings())
		{
			DefinePressAfterHitch(&Pacing);
		}

		/** A button tapped inside a client hitch frame: its press reaches the server a hitch late and must still fire there, as a jump would; as the player's first input the server has applied no frame of theirs to be late against. */
		const auto DefineTapInHitch = [this](const FPacing* Pacing, bool bFirstInput)
		{
			const TCHAR* What = bFirstInput ? TEXT("a button tapped inside a client hitch frame as the player's first input is pressed on the server") : TEXT("a button tapped inside a client hitch frame is pressed on the server");
			const FString TestName = (Pacing != nullptr) ? FString::Printf(TEXT("%s (%s pacing, HitchClient)"), What, Pacing->Name) : FString::Printf(TEXT("%s (HitchClient)"), What);
			It(*TestName, [this, Pacing, bFirstInput]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				TArray<TPair<const TCHAR*, const TCHAR*>> PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), TEXT("0") } };
				if (Pacing != nullptr)
				{
					PacingCVars = { { TEXT("p.AsyncPhysicsBlockMode"), Pacing->BlockMode }, { TEXT("p.MaxPhysicsStepsPerGameTick"), Pacing->MaxSteps } };
				}
				if (!SetUpScenario(TEXT("HitchTap"), GetVariants()[0], FFrameTimes::EMode::HitchClient, Params, PacingCVars))
				{
					return;
				}
				if (Pacing != nullptr)
				{
					VariantName = Pacing->Name;
				}
				Run(30);
				if (!bFirstInput)
				{
					Stick = FVector2D(1.0, 0.0);
					Run(FramesOfEarlierInput);
					Stick = FVector2D::ZeroVector;
					Run(FramesOfEarlierInput);
				}

				BeginPhase(TEXT("idle"));
				int32 IdleFrames = 0;
				while (Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames != FFrameTimes::HitchEveryFrames - 1 && IdleFrames < FFrameTimes::HitchEveryFrames)
				{
					Run(1);
					++IdleFrames;
				}
				Report(IdleFrames);
				if (!ServerPawn.IsValid() || !ClientPawn.IsValid())
				{
					AddError(TEXT("A pawn went away before the tap"));
					return;
				}
				TestEqual(TEXT("the next frame is the client's hitch frame"), Fixture.FrameTimes.FramesDrawn % FFrameTimes::HitchEveryFrames, FFrameTimes::HitchEveryFrames - 1);
				/** What the case is named for: the server has, or has not, applied input of this player before the tap. */
				TestEqual(TEXT("whether the server applied stick input of the player before the tap"), ServerPawn->NumInputEvents > 0, !bFirstInput);
				const int32 ServerPressesBefore = ServerPawn->NumButtonEvents;
				const int32 ServerStartsBefore = ServerPawn->NumButtonStarts;
				const int32 ServerEndsBefore = ServerPawn->NumButtonEnds;
				const int32 ClientPressesBefore = ClientPawn->NumButtonEvents;

				BeginPhase(TEXT("tap"));
				bButtonTap = true;
				Run(30);
				Report(30);
				const int32 ServerPresses = ServerPawn->NumButtonEvents - ServerPressesBefore;
				const int32 ClientPresses = ClientPawn->NumButtonEvents - ClientPressesBefore;
				TestTrue(FString::Printf(TEXT("the owner pressed the button in the hitch frame (%d press event(s))"), ClientPresses), ClientPresses > 0);
				/** The level fires once a server step while it is held, so only the edges are counted exactly. */
				TestTrue(FString::Printf(TEXT("the server pressed the button within 30 frames of the tap (%d press event(s))"), ServerPresses), ServerPresses > 0);
				TestEqual(TEXT("presses started on the server by the one tap"), ServerPawn->NumButtonStarts - ServerStartsBefore, 1);
				TestEqual(TEXT("releases on the server by the one tap"), ServerPawn->NumButtonEnds - ServerEndsBefore, 1);
			});
		};
		DefineTapInHitch(nullptr, /*bFirstInput*/ false);
		DefineTapInHitch(nullptr, /*bFirstInput*/ true);
		for (const FPacing& Pacing : GetPacings())
		{
			DefineTapInHitch(&Pacing, /*bFirstInput*/ false);
			DefineTapInHitch(&Pacing, /*bFirstInput*/ true);
		}

		/** Entries landed on the server under a chosen stamp: how late input is applied, judged by exact event counts with the re-sends a client makes. */
		const auto DefineLateTapOnServer = [this](int32 LateSteps, bool bFirstInput, bool bResendsInsideBound)
		{
			It(*FString::Printf(TEXT("a button tap that reaches the server %d steps late%s fires one press and one release there, %s (Fixed)"), LateSteps, bFirstInput ? TEXT(" as the player's first input") : TEXT(""), bResendsInsideBound ? TEXT("re-sent or not") : TEXT("re-sent only past the hold-forward bound")), [this, LateSteps, bFirstInput, bResendsInsideBound]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("LateTap"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
				{
					return;
				}
				Run(30);
				if (!bFirstInput)
				{
					Stick = FVector2D(1.0, 0.0);
					Run(FramesOfEarlierInput);
					Stick = FVector2D::ZeroVector;
					Run(FramesOfEarlierInput);
				}
				if (!ServerPawn.IsValid())
				{
					AddError(TEXT("The server pawn went away before the tap"));
					return;
				}
				TestEqual(TEXT("whether the server applied stick input of the player before the tap"), ServerPawn->NumInputEvents > 0, !bFirstInput);
				const int32 StartsBefore = ServerPawn->NumButtonStarts;
				const int32 PressesBefore = ServerPawn->NumButtonEvents;
				const int32 EndsBefore = ServerPawn->NumButtonEnds;

				const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
				const ETriggerEvent Tap = ETriggerEvent::Started | ETriggerEvent::Triggered | ETriggerEvent::Completed;
				const uint64 Stamp = ServerStep() - static_cast<uint64>(LateSteps);
				ArriveOnServer(Button, Stamp, Tap, FVector(1.0, 0.0, 0.0));
				Run(4);
				TestEqual(TEXT("presses started on the server once the tap arrived"), ServerPawn->NumButtonStarts - StartsBefore, 1);
				TestEqual(TEXT("releases on the server once the tap arrived"), ServerPawn->NumButtonEnds - EndsBefore, 1);

				/** A client sends its recent frames again with every send: the same entry twice more, then past the hold-forward bound. */
				if (bResendsInsideBound)
				{
					ArriveOnServer(Button, Stamp, Tap, FVector(1.0, 0.0, 0.0));
					Run(2);
					ArriveOnServer(Button, Stamp, Tap, FVector(1.0, 0.0, 0.0));
				}
				Run(FramesPastHoldForward);
				/** And once more now that the stamp is past the bound whatever it was at first: an entry whose edges were carried must not be taken for new. */
				ArriveOnServer(Button, Stamp, Tap, FVector(1.0, 0.0, 0.0));
				Run(FramesPastHoldForward);
				TestEqual(TEXT("presses started on the server after the re-sends"), ServerPawn->NumButtonStarts - StartsBefore, 1);
				TestEqual(TEXT("releases on the server after the re-sends"), ServerPawn->NumButtonEnds - EndsBefore, 1);
				/** Past the hold-forward bound the tap is applied whole, level included; inside it only its edges are carried, as before this case existed. */
				const int32 Presses = ServerPawn->NumButtonEvents - PressesBefore;
				AddInfo(FString::Printf(TEXT("LATETAP|lateSteps=%d|firstInput=%d|levelEvents=%d"), LateSteps, bFirstInput ? 1 : 0, Presses));
				if (LateSteps > LateStepsInsideBound)
				{
					TestEqual(TEXT("level events of the tap on the server, re-sends included"), Presses, 1);
				}
				/** A re-send taken for new input lands as a held level and fires on every step it is held for. */
				TestTrue(TEXT("the tap fires no more level events on the server than its one frame, re-sends included"), Presses <= 1);
			});
		};
		for (const int32 LateSteps : { LateStepsInsideBound, LateStepsPastBound })
		{
			DefineLateTapOnServer(LateSteps, /*bFirstInput*/ false, /*bResendsInsideBound*/ true);
			DefineLateTapOnServer(LateSteps, /*bFirstInput*/ true, /*bResendsInsideBound*/ true);
		}
		/** The button's first entry makes its ring inside the bound: the re-send that comes only once the stamp is past the bound must still be known. */
		DefineLateTapOnServer(LateStepsInsideBound, /*bFirstInput*/ false, /*bResendsInsideBound*/ false);
		DefineLateTapOnServer(LateStepsInsideBound, /*bFirstInput*/ true, /*bResendsInsideBound*/ false);

		It(TEXT("a late button press whose release joins its stamp with the next send fires no second level event on the server (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("LateSplitTap"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(30);
			if (!ServerPawn.IsValid())
			{
				AddError(TEXT("The server pawn went away before the tap"));
				return;
			}
			const int32 StartsBefore = ServerPawn->NumButtonStarts;
			const int32 PressesBefore = ServerPawn->NumButtonEvents;
			const int32 EndsBefore = ServerPawn->NumButtonEnds;

			/** Two client frames of one server step: the press is sent, lands, and only then the send that has the release merged into the same stamp arrives. */
			const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
			const uint64 Stamp = ServerStep() - static_cast<uint64>(LateStepsPastBound);
			ArriveOnServer(Button, Stamp, ETriggerEvent::Started | ETriggerEvent::Triggered, FVector(1.0, 0.0, 0.0));
			Run(2);
			TestEqual(TEXT("presses started on the server once the press arrived"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			const int32 PressesOfThePress = ServerPawn->NumButtonEvents - PressesBefore;
			TestTrue(TEXT("the press fired its level on the server once it arrived"), PressesOfThePress > 0);
			ArriveOnServer(Button, Stamp, ETriggerEvent::Started | ETriggerEvent::Triggered | ETriggerEvent::Completed, FVector(1.0, 0.0, 0.0));
			Run(FramesPastHoldForward);
			TestEqual(TEXT("presses started on the server after the release joined"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			TestEqual(TEXT("releases on the server after the release joined"), ServerPawn->NumButtonEnds - EndsBefore, 1);
			/** The level of the stamp was taken with the press: the send that adds the release must bring the release alone. */
			TestEqual(TEXT("level events on the server after the release joined, against those the press alone fired"), ServerPawn->NumButtonEvents - PressesBefore, PressesOfThePress);
		});

		It(TEXT("a press applied in time whose release joins its stamp with a send that arrives late fires no second level event on the server (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("InTimeSplitTap"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(30);
			if (!ServerPawn.IsValid())
			{
				AddError(TEXT("The server pawn went away before the press"));
				return;
			}
			const int32 StartsBefore = ServerPawn->NumButtonStarts;
			const int32 PressesBefore = ServerPawn->NumButtonEvents;
			const int32 EndsBefore = ServerPawn->NumButtonEnds;
			const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
			const ETriggerEvent Press = ETriggerEvent::Started | ETriggerEvent::Triggered;

			/** The press reaches the server in time and is applied at its stamp; the server then runs past the hold-forward bound before the send that has the release merged into that stamp arrives. */
			const uint64 Stamp = ServerStep() + 2;
			ArriveOnServer(Button, Stamp, Press, FVector(1.0, 0.0, 0.0));
			Run(2 * FramesPastHoldForward);
			TestEqual(TEXT("presses started on the server by the press in time"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			const int32 PressesOfThePress = ServerPawn->NumButtonEvents - PressesBefore;
			TestTrue(TEXT("the press fired its level on the server"), PressesOfThePress > 0);
			ArriveOnServer(Button, Stamp, Press | ETriggerEvent::Completed, FVector(1.0, 0.0, 0.0));
			Run(FramesPastHoldForward);
			TestEqual(TEXT("presses started on the server after the release joined"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			TestEqual(TEXT("releases on the server after the release joined"), ServerPawn->NumButtonEnds - EndsBefore, 1);
			/** The server fired the level of the stamp when it applied it: the late send brings the release alone. */
			TestEqual(TEXT("level events on the server after the release joined, against those the press fired"), ServerPawn->NumButtonEvents - PressesBefore, PressesOfThePress);
		});

		/** Two late entries of one action in one server step that cannot share a frame: each has to fire, in the order the player made them. */
		const auto DefineTwoLateEntriesInOneStep = [this](bool bSecondTap)
		{
			It(bSecondTap ? TEXT("two late button taps that reach the server in one step fire two presses and two releases there (Fixed)") : TEXT("a late button release and a later late press that reach the server in one step fire the release and then the press (Fixed)"), [this, bSecondTap]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("LateTwoEntries"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
				{
					return;
				}
				Run(30);
				if (!ServerPawn.IsValid())
				{
					AddError(TEXT("The server pawn went away before the input"));
					return;
				}
				const int32 StartsBefore = ServerPawn->NumButtonStarts;
				const int32 EndsBefore = ServerPawn->NumButtonEnds;
				const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
				const ETriggerEvent Press = ETriggerEvent::Started | ETriggerEvent::Triggered;
				const ETriggerEvent Tap = Press | ETriggerEvent::Completed;

				/** For the release: a press that lands late and is held first, which also makes the server take the late entries after it inside the hold-forward bound. */
				if (!bSecondTap)
				{
					ArriveOnServer(Button, ServerStep() - static_cast<uint64>(LateStepsPastBound), Press, FVector(1.0, 0.0, 0.0));
					Run(2);
					TestEqual(TEXT("presses started on the server once the held press arrived"), ServerPawn->NumButtonStarts - StartsBefore, 1);
				}

				/** Both between two server steps, as a client with more frames than the server has steps sends them, or a burst after a stall delivers them. */
				const uint64 Step = ServerStep();
				const uint64 LateSteps = static_cast<uint64>(bSecondTap ? LateStepsPastBound : LateStepsInsideBound);
				ArriveOnServer(Button, Step - LateSteps - 1, bSecondTap ? Tap : ETriggerEvent::Completed, bSecondTap ? FVector(1.0, 0.0, 0.0) : FVector::ZeroVector);
				ArriveOnServer(Button, Step - LateSteps, bSecondTap ? Tap : Press, FVector(1.0, 0.0, 0.0));
				Run(FramesPastHoldForward);
				const int32 Starts = ServerPawn->NumButtonStarts - StartsBefore;
				const int32 Ends = ServerPawn->NumButtonEnds - EndsBefore;
				AddInfo(FString::Printf(TEXT("LATETWO|secondTap=%d|starts=%d|ends=%d"), bSecondTap ? 1 : 0, Starts, Ends));
				/** Two whole taps, or the held press, its release and the new press. */
				TestEqual(TEXT("presses started on the server"), Starts, 2);
				TestEqual(TEXT("releases on the server"), Ends, bSecondTap ? 2 : 1);
			});
		};
		DefineTwoLateEntriesInOneStep(/*bSecondTap*/ false);
		DefineTwoLateEntriesInOneStep(/*bSecondTap*/ true);

		/** One late tap, or two with the second waiting for a frame of its own: neither may end, or press again after, the newer press that is in time. */
		const auto DefineLateBeforeOwnEntry = [this](bool bTwoLateTaps)
		{
			It(bTwoLateTaps ? TEXT("two late button taps kept while a press in time arrives for the step they would land in leave that press held on the server (Fixed)") : TEXT("a late button tap kept while a press in time arrives for the step it would land in leaves that press held on the server (Fixed)"), [this, bTwoLateTaps]()
			{
				FCadenceTestPawnParams Params;
				Params.Model = ECadenceTestPawnModel::Linear;
				if (!SetUpScenario(TEXT("LateBeforeOwnEntry"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
				{
					return;
				}
				Run(30);
				if (!ServerPawn.IsValid())
				{
					AddError(TEXT("The server pawn went away before the input"));
					return;
				}
				const int32 StartsBefore = ServerPawn->NumButtonStarts;
				const int32 PressesBefore = ServerPawn->NumButtonEvents;
				const int32 EndsBefore = ServerPawn->NumButtonEnds;
				const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
				const ETriggerEvent Press = ETriggerEvent::Started | ETriggerEvent::Triggered;

				/** The frame the late tap would land in has the player's own newer entry: that entry's level stands, and the tap's end must not end the press it holds. */
				const uint64 Step = ServerStep();
				ArriveOnServer(Button, Step - static_cast<uint64>(LateStepsPastBound), Press | ETriggerEvent::Completed, FVector(1.0, 0.0, 0.0));
				if (bTwoLateTaps)
				{
					ArriveOnServer(Button, Step - static_cast<uint64>(LateStepsPastBound) + 1, Press | ETriggerEvent::Completed, FVector(1.0, 0.0, 0.0));
				}
				ArriveOnServer(Button, Step + 1, Press, FVector(1.0, 0.0, 0.0));
				Run(3);
				const int32 PressesEarly = ServerPawn->NumButtonEvents - PressesBefore;
				Run(3);
				const int32 PressesLater = ServerPawn->NumButtonEvents - PressesBefore;
				AddInfo(FString::Printf(TEXT("LATEOWN|starts=%d|ends=%d|levelEvents=%d then %d"), ServerPawn->NumButtonStarts - StartsBefore, ServerPawn->NumButtonEnds - EndsBefore, PressesEarly, PressesLater));
				TestTrue(TEXT("a press started on the server"), ServerPawn->NumButtonStarts - StartsBefore >= 1);
				TestTrue(FString::Printf(TEXT("the press in time is still held, its level keeps firing (%d level events, then %d)"), PressesEarly, PressesLater), PressesLater > PressesEarly);
				TestEqual(TEXT("releases on the server while the press in time is held"), ServerPawn->NumButtonEnds - EndsBefore, 0);
			});
		};
		DefineLateBeforeOwnEntry(/*bTwoLateTaps*/ false);
		DefineLateBeforeOwnEntry(/*bTwoLateTaps*/ true);

		It(TEXT("a press the server applied in time is not fired again when its stamp arrives again after a stall longer than the input rings (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("OverAgeResend"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(30);
			UCadenceInputSubsystem* ServerInput = Fixture.ServerContext.World->GetSubsystem<UCadenceInputSubsystem>();
			if (!ServerPawn.IsValid() || ServerInput == nullptr)
			{
				AddError(TEXT("The server pawn or its input subsystem went away before the press"));
				return;
			}
			const int32 StartsBefore = ServerPawn->NumButtonStarts;
			const int32 EndsBefore = ServerPawn->NumButtonEnds;
			const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
			const ETriggerEvent Press = ETriggerEvent::Started | ETriggerEvent::Triggered;

			/** The player's last frame before a stall: a press that reaches the server in time and is applied there. */
			const uint64 Stamp = ServerStep() + 2;
			ArriveOnServer(Button, Stamp, Press, FVector(1.0, 0.0, 0.0));
			Run(8);
			TestEqual(TEXT("presses started on the server by the press in time"), ServerPawn->NumButtonStarts - StartsBefore, 1);

			/** The server runs on past all its input rings hold, so no applied record of that stamp is left; then the client's window arrives with the stamp again. */
			Run(2 * FramesPastInputHistory);
			if (!TestTrue(TEXT("the server ran more steps than twice its input lead since the press"), ServerStep() > Stamp + 2 * static_cast<uint64>(ServerInput->GetMaxInputFrameLead()) + 4))
			{
				return;
			}
			FCadenceNetInputEntry Entry;
			Entry.Frame = static_cast<uint32>(Stamp);
			Entry.ValueType = static_cast<uint8>(Button->ValueType);
			Entry.Value = FVector(1.0, 0.0, 0.0);
			Entry.TriggerEventMask = static_cast<uint8>(Press);
			APlayerController* ServerController = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
			UCadenceInputSubsystem::IngestOverAgeServerInput(ServerController, Button, Stamp, Entry);
			Run(4);
			TestEqual(TEXT("presses started on the server after the stamp arrived again"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			TestEqual(TEXT("releases on the server before the release arrived"), ServerPawn->NumButtonEnds - EndsBefore, 0);

			/** The release made in the stall joins the same stamp: it is new and has to end the press, once. */
			Entry.TriggerEventMask = static_cast<uint8>(Press | ETriggerEvent::Completed);
			UCadenceInputSubsystem::IngestOverAgeServerInput(ServerController, Button, Stamp, Entry);
			Run(2);
			UCadenceInputSubsystem::IngestOverAgeServerInput(ServerController, Button, Stamp, Entry);
			Run(FramesPastHoldForward);
			TestEqual(TEXT("presses started on the server in all"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			TestEqual(TEXT("releases on the server in all"), ServerPawn->NumButtonEnds - EndsBefore, 1);
		});

		It(TEXT("a button tap stamped older than the input history fires one press and one release on the server, re-sent or not (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("OverAgeTap"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(FramesPastInputHistory);
			UCadenceInputSubsystem* ServerInput = Fixture.ServerContext.World->GetSubsystem<UCadenceInputSubsystem>();
			if (!ServerPawn.IsValid() || ServerInput == nullptr)
			{
				AddError(TEXT("The server pawn or its input subsystem went away before the tap"));
				return;
			}
			const int32 StartsBefore = ServerPawn->NumButtonStarts;
			const int32 EndsBefore = ServerPawn->NumButtonEnds;
			const UInputAction* Button = ACadenceTestPawn::GetButtonAction();
			const uint64 OverAgeSteps = static_cast<uint64>(ServerInput->GetMaxInputFrameLead()) + 4;
			if (!TestTrue(TEXT("the server has run more steps than the input history holds"), ServerStep() > OverAgeSteps + 4))
			{
				return;
			}

			/** As the server's receive hands on an entry behind its stamp bound: the press, then the send that has the release merged into the stamp, each twice. */
			FCadenceNetInputEntry Entry;
			Entry.Frame = static_cast<uint32>(ServerStep() - OverAgeSteps);
			Entry.ValueType = static_cast<uint8>(Button->ValueType);
			Entry.Value = FVector(1.0, 0.0, 0.0);
			APlayerController* ServerController = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
			for (const ETriggerEvent Events : { ETriggerEvent::Started | ETriggerEvent::Triggered, ETriggerEvent::Started | ETriggerEvent::Triggered | ETriggerEvent::Completed })
			{
				Entry.TriggerEventMask = static_cast<uint8>(Events);
				TestTrue(TEXT("the server takes an entry older than its rings"), UCadenceInputSubsystem::IngestOverAgeServerInput(ServerController, Button, Entry.Frame, Entry));
				Run(2);
				UCadenceInputSubsystem::IngestOverAgeServerInput(ServerController, Button, Entry.Frame, Entry);
				Run(2);
			}
			Run(FramesPastHoldForward);
			TestEqual(TEXT("presses started on the server by the one tap"), ServerPawn->NumButtonStarts - StartsBefore, 1);
			TestEqual(TEXT("releases on the server by the one tap"), ServerPawn->NumButtonEnds - EndsBefore, 1);
		});

		It(TEXT("a release that reaches the server late, after a held level that landed late, ends the stick and it stays ended (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("LateRelease"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(30);
			if (!ServerPawn.IsValid())
			{
				AddError(TEXT("The server pawn went away before the input"));
				return;
			}
			const UInputAction* Move = ACadenceTestPawn::GetMoveAction();
			ArriveOnServer(Move, ServerStep() - static_cast<uint64>(LateStepsPastBound), ETriggerEvent::Triggered, FVector(1.0, 0.0, 0.0));
			Run(4);
			TestTrue(FString::Printf(TEXT("the held level that arrived late is held on the server (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.X > 0.5);

			/** The client catches up: its release is late by less than the hold-forward bound, while the level before it was late by more. */
			ArriveOnServer(Move, ServerStep() - static_cast<uint64>(LateStepsInsideBound), ETriggerEvent::Completed, FVector::ZeroVector);
			Run(4);
			TestTrue(FString::Printf(TEXT("the release ended the stick on the server (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.IsNearlyZero());
			const double ServerXAfterRelease = ServerPawn->GetActorLocation().X;
			Run(FramesPastHoldForward);
			const double ServerMovedCm = FMath::Abs(ServerPawn->GetActorLocation().X - ServerXAfterRelease);
			TestTrue(FString::Printf(TEXT("the stick stays ended once the level held forward before it has run out (stick %.2f, moved %.1f cm)"), ServerPawn->HeldInput.X, ServerMovedCm), ServerPawn->HeldInput.IsNearlyZero() && ServerMovedCm < StoppedCm);
		});

		It(TEXT("a late release followed by a later late press leaves the stick held on the server (Fixed)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			if (!SetUpScenario(TEXT("LateRepress"), GetVariants()[0], FFrameTimes::EMode::Fixed, Params, HoldForwardBoundCVars))
			{
				return;
			}
			Run(30);
			if (!ServerPawn.IsValid())
			{
				AddError(TEXT("The server pawn went away before the input"));
				return;
			}
			const UInputAction* Move = ACadenceTestPawn::GetMoveAction();
			ArriveOnServer(Move, ServerStep() - static_cast<uint64>(LateStepsPastBound), ETriggerEvent::Triggered, FVector(1.0, 0.0, 0.0));
			Run(4);
			TestTrue(FString::Printf(TEXT("the held level that arrived late is held on the server (stick %.2f)"), ServerPawn->HeldInput.X), ServerPawn->HeldInput.X > 0.5);

			/** Both in one packet, oldest first: the release, then the press of the step after it. */
			const uint64 Step = ServerStep();
			ArriveOnServer(Move, Step - static_cast<uint64>(LateStepsInsideBound) - 1, ETriggerEvent::Completed, FVector::ZeroVector);
			ArriveOnServer(Move, Step - static_cast<uint64>(LateStepsInsideBound), ETriggerEvent::Started | ETriggerEvent::Triggered, FVector(RepressedStick, 0.0, 0.0));
			Run(4);
			/** The new press at its own level: neither the level held before the release nor a released stick. */
			TestTrue(FString::Printf(TEXT("the stick is held on the server at the level of the new press (stick %.2f of %.2f)"), ServerPawn->HeldInput.X, RepressedStick), FMath::IsNearlyEqual(ServerPawn->HeldInput.X, RepressedStick, 0.01));
		});

		/** The resim guard: an expensive resim defers the next ones by its excess, and cheap resims run freely. */
		It(TEXT("an expensive resim engages the performance guard (VariableIndependent)"), [this]()
		{
			FCadenceTestPawnParams Params;
			Params.Model = ECadenceTestPawnModel::Linear;
			/** Does not pass with the settings as configured, so it runs Isolated and does not count as end-to-end coverage. */
			if (!SetUpScenario(TEXT("Guard"), GetVariants()[0], FFrameTimes::EMode::VariableIndependent, Params, {}, ECadenceTestProfile::Isolated))
			{
				return;
			}
			Run(30);
			Stick = FVector2D(1.0, 0.0);

			BeginPhase(TEXT("steady"));
			Run(60);
			Report(60);
			ReportPacing();
			const FDriverCounters Cheap = CountersDelta(false);
			const int32 FreeMaxDepth = Probe.MaxResimulatedFrames();
			TestEqual(TEXT("resims deferred by the guard while resims are cheap"), static_cast<int32>(Cheap.RejectedByGuard), 0);
			TestTrue(TEXT("resims ran while the stick was held"), Cheap.GameThreadResims > 0);

			BeginPhase(TEXT("expensive"));
			Fixture.CVars.SetInt(TEXT("cadence.Debug.ResimSleepMs"), 30);
			Run(60);
			Report(60);
			ReportPacing();
			const FDriverCounters Expensive = CountersDelta(false);
			const int32 ServedWhileExpensive = Probe.Resims.Num();
			/** A deferred divergence re-queues at its newest server state, so the resim that serves it is no deeper than one that ran freely. */
			TestTrue(FString::Printf(TEXT("the guard does not deepen the resims (deepest %d frames, %d while free)"), Probe.MaxResimulatedFrames(), FreeMaxDepth), Probe.MaxResimulatedFrames() <= FreeMaxDepth + 2);
			TestTrue(FString::Printf(TEXT("the guard deferred resims while each cost more than a frame (%llu deferred, %llu ran)"), static_cast<unsigned long long>(Expensive.RejectedByGuard), static_cast<unsigned long long>(Expensive.GameThreadResims)), Expensive.RejectedByGuard > 0);
			TestTrue(TEXT("resims still ran between the guard's cooldowns"), Expensive.GameThreadResims > 0);

			Fixture.CVars.SetInt(TEXT("cadence.Debug.ResimSleepMs"), 0);
			/** The last cooldown runs out in real time, the sleep times the resim depth: frames run until thirty in a row defer nothing, so a loaded machine only waits longer. */
			for (int32 Quiet = 0, Waited = 0; Quiet < 30 && Waited < 900; ++Waited)
			{
				const uint64 RejectedBefore = FDriverCounters::Read(Fixture.ClientContext.World).RejectedByGuard;
				Run(1);
				Quiet = (FDriverCounters::Read(Fixture.ClientContext.World).RejectedByGuard == RejectedBefore) ? Quiet + 1 : 0;
			}
			BeginPhase(TEXT("after"));
			Run(60);
			Report(60);
			ReportPacing();
			const FDriverCounters After = CountersDelta(false);
			TestEqual(TEXT("resims deferred by the guard once resims are cheap again"), static_cast<int32>(After.RejectedByGuard), 0);
			/** A held stick mispredicts by chance alone, so no replay is owed here: the proof is every correction served again, judged a match or replayed. */
			TestTrue(FString::Printf(TEXT("the guard holds no resim back once resims are cheap (%d served in 60 frames, %d while each was expensive, %llu of them replayed)"), Probe.Resims.Num(), ServedWhileExpensive, static_cast<unsigned long long>(After.GameThreadResims)), Probe.Resims.Num() > ServedWhileExpensive);
		});
	}

	/** The replay alone: a server state equal to the client's prediction may move the head only by the stamp's rounding. */
	TArray<const FCVarSet*> ResimVariants;
	if (IsMatrixRun())
	{
		for (const TCHAR* Name : { TEXT("Stock"), TEXT("OnlyStamp"), TEXT("All") })
		{
			ResimVariants.Add(&FindVariant(Name));
		}
	}
	else
	{
		for (const FCVarSet& Variant : GetVariants())
		{
			ResimVariants.Add(&Variant);
		}
	}
	for (const ECadenceTestPawnModel Model : { ECadenceTestPawnModel::Linear, ECadenceTestPawnModel::Vehicle })
	{
		for (const FCVarSet* VariantPtr : ResimVariants)
		{
			for (const FFrameTimes::EMode Mode : GetModes())
			{
				/** Frames shorter than the capture spacing share a slot, so a slot's stamp does not name its frame there. */
				if (Mode == FFrameTimes::EMode::VariableFast)
				{
					continue;
				}
				const FCVarSet& Variant = *VariantPtr;
				const TCHAR* ModelName = (Model == ECadenceTestPawnModel::Vehicle) ? TEXT("vehicle") : TEXT("linear");
				const FString Suffix = FString::Printf(TEXT(" on a %s pawn (%s, %s)"), ModelName, *Variant.Name, ModeName(Mode));
				It(*(TEXT("replaying the client's own prediction from a stamped slot moves it by no more than the stamp's rounding") + Suffix), [this, &Variant, Mode, Model]()
				{
					FCadenceTestPawnParams Params;
					Params.Model = Model;
					/** No server state reaches the client, so the one consumed below is the only correction. */
					Params.bPushToOwner = false;
					if (!SetUpScenario(TEXT("ReplayIdempotence"), Variant, Mode, Params))
					{
						return;
					}
					UWorld* ClientWorld = Fixture.ClientContext.World;
					UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
					if (StateCache == nullptr)
					{
						AddError(TEXT("No client state cache"));
						return;
					}
					Run(20);
					Stick = (Model == ECadenceTestPawnModel::Vehicle) ? FVector2D(1.0, 0.5) : FVector2D(1.0, 0.0);

					/** Slot N + 1 holds the state frame N ended with. */
					TMap<uint64, TPair<FVector, FQuat>> Slots;
					for (int32 Index = 0; Index < 40; ++Index)
					{
						Run(1);
						Slots.Add(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, { ClientPawn->GetActorLocation(), ClientPawn->GetActorQuat() });
					}
					BeginPhase(TEXT("replay"));
					TestEqual(TEXT("No server state reached the client while the pawn pushed nothing"), Probe.Corrections.Num(), 0);

					const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
					const uint64 Slot = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) - 5;
					const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Slot);
					const TPair<FVector, FQuat>* Stored = Slots.Find(Slot);
					if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || Stored == nullptr || StepSeconds <= 0.0)
					{
						AddError(FString::Printf(TEXT("Slot %llu has no stamp or no recorded pose"), static_cast<unsigned long long>(Slot)));
						return;
					}
					const int64 ServerFrame = UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds);
					uint64 Mapped = 0;
					if (!StateCache->MapServerFrameToLocal(ServerFrame, Mapped) || Mapped != Slot)
					{
						AddError(FString::Printf(TEXT("Server frame %lld maps to slot %llu, not %llu"), static_cast<long long>(ServerFrame), static_cast<unsigned long long>(Mapped), static_cast<unsigned long long>(Slot)));
						return;
					}

					/** The stamp floors the instant to 1/2^bits of a step, so the alignment advances the restored state by up to that. */
					const double SpeedCmPerSecond = (Model == ECadenceTestPawnModel::Vehicle) ? FMath::Abs(ClientPawn->Velocity) : Params.MaxSpeed;
					const double RoundingCm = SpeedCmPerSecond * StepSeconds / static_cast<double>(int64(1) << UCadenceSubsystem::GetStampFractionBits());
					const FVector Before = ClientPawn->GetActorLocation();
					StateCache->TryConsumeAuthoritativeState(ClientPawn.Get(), static_cast<int32>(ServerFrame), Stored->Key, Stored->Value, nullptr, nullptr, nullptr, nullptr);
					Run(1);
					const double Head = Report(1);
					TestEqual(TEXT("One resim ran"), Probe.Resims.Num(), 1);
					TestTrue(FString::Printf(TEXT("The replay moved the head by %.4f cm, within the stamp's rounding of %.4f cm"), Head, RoundingCm), Head <= RoundingCm + 0.01);
					if (Model == ECadenceTestPawnModel::Linear)
					{
						/** The frame's recorded delta: the physics clock's advance under StepWithPhysicsClock, else the world delta. */
						const FCadenceFrameMeta* LastMeta = StateCache->FindFrameMeta(UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld));
						const double FrameDt = (LastMeta != nullptr && LastMeta->FrameDt > 0.0) ? LastMeta->FrameDt : ClientWorld->GetDeltaSeconds();
						const double Expected = Before.X + Params.MaxSpeed * FrameDt;
						TestEqual(TEXT("The pawn is where the forward pass would have put it, within the stamp's rounding (cm)"), ClientPawn->GetActorLocation().X, Expected, RoundingCm + 0.01);
					}
				});
			}
		}
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
