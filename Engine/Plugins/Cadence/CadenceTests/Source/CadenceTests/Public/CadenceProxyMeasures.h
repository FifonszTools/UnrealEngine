// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceSubsystem.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"

/**
 * What the sim-proxy desync specs measure on an observer client, shared by the C++ pawn spec and the Verse pawn spec: the phases every scenario
 * runs, the ceilings a phase is judged against, the probe over the observer's correction and resim reports, the cvar variants of a matrix run,
 * and the lead error (where the proxy was shown for a server instant against where the server put the pawn at that instant).
 */
namespace UE::Cadence::Tests::Proxy
{
	/** The phases every proxy scenario runs, in order; a scenario may skip some. */
	enum class EPhase : uint8 { Idle, Press, Steady, Change, Changes, Release, Tail, Num };

	inline const TCHAR* PhaseName(EPhase Phase)
	{
		switch (Phase)
		{
		case EPhase::Idle: return TEXT("idle");
		case EPhase::Press: return TEXT("press");
		case EPhase::Steady: return TEXT("steady");
		case EPhase::Change: return TEXT("change");
		case EPhase::Changes: return TEXT("changes");
		case EPhase::Release: return TEXT("release");
		default: return TEXT("tail");
		}
	}

	/** A matrix run (CADENCE_DESYNC_MATRIX in the environment) measures every variant and mode and judges nothing; the regression run judges the shipped defaults. */
	inline bool IsMatrixRun()
	{
		static const bool bMatrix = !FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_DESYNC_MATRIX")).IsEmpty();
		return bMatrix;
	}

	/** Regression ceilings of one phase, in cm: the largest head correction and the largest pull back against the proxy's motion. */
	struct FPhaseCeiling
	{
		double Head = 0.0;
		double Back = 0.0;
		/** The drawn pose's per-frame speed spread, cm/s. */
		double SpeedSd = 0.0;
	};

	/** One scenario's ceilings, indexed by EPhase. */
	struct FProxyCeilings
	{
		FPhaseCeiling Phase[static_cast<int32>(EPhase::Num)];

		const FPhaseCeiling& For(EPhase InPhase) const
		{
			return Phase[static_cast<int32>(InPhase)];
		}
	};

	/** The switches one matrix variant sets; the regression run takes the shipped defaults only. */
	struct FCVarSet
	{
		FString Name;
		TArray<TPair<FString, FString>> CVars;
	};

	/** The proxy-side switches worth comparing: the sim-proxy decay off, the known instant without its advance, other durations, both passes fading (Model 1), the aligned skip, and the render smoothing off or longer. */
	inline TConstArrayView<FCVarSet> GetVariants()
	{
		static const TArray<FCVarSet> Defaults = []()
		{
			FCVarSet Set;
			Set.Name = TEXT("Default");
			return TArray<FCVarSet>{ Set };
		}();
		if (!IsMatrixRun())
		{
			return Defaults;
		}
		static const TArray<FCVarSet> Variants = []()
		{
			TArray<FCVarSet> Sets = Defaults;
			Sets.Add({ TEXT("NoDecay"), { { TEXT("cadence.Input.SimProxyDecay.Enable"), TEXT("0") } } });
			Sets.Add({ TEXT("NoAdvance"), { { TEXT("cadence.Input.SimProxyDecay.KnownAdvance"), TEXT("0") } } });
			for (const TCHAR* Duration : { TEXT("50"), TEXT("200"), TEXT("300") })
			{
				Sets.Add({ FString::Printf(TEXT("Advance%s"), Duration), { { TEXT("cadence.Input.SimProxyDecay.DurationMs"), Duration } } });
			}
			for (const TCHAR* Duration : { TEXT("100"), TEXT("300"), TEXT("500") })
			{
				Sets.Add({ FString::Printf(TEXT("Both%s"), Duration), { { TEXT("cadence.Input.SimProxyDecay.Model"), TEXT("1") }, { TEXT("cadence.Input.SimProxyDecay.DurationMs"), Duration } } });
			}
			Sets.Add({ TEXT("NoSkip"), { { TEXT("cadence.Resim.SkipWithinCm"), TEXT("0") } } });
			Sets.Add({ TEXT("NoSmooth"), { { TEXT("cadence.RenderSmoothing.Enable"), TEXT("0") } } });
			Sets.Add({ TEXT("ExpLong"), { { TEXT("cadence.RenderSmoothing.HalfLife"), TEXT("0.173") }, { TEXT("cadence.RenderSmoothing.AngularHalfLife"), TEXT("0.139") } } });
			return Sets;
		}();
		return Variants;
	}

	/** What the observer reported while a phase ran: every correction it compared and every resim it drove or skipped. */
	struct FProbe
	{
		TArray<FCadenceCorrectionReport> Corrections;
		TArray<FCadenceResimReport> Resims;
		/** Called for a resim that moved the head by more than BigCm, with the report, while set. */
		TFunction<void(const FCadenceResimReport&)> OnBigResim;
		double BigCm = 1.0;

		void Start(const UWorld* InWorld)
		{
			World = InWorld;
			CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
			{
				if (Report.World == World)
				{
					Corrections.Add(Report);
				}
			});
			ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
			{
				if (Report.World == World)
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
			World = nullptr;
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

		double MeanHead() const
		{
			double Sum = 0.0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Sum += Resim.MaxHeadCorrectionCm;
			}
			return Resims.IsEmpty() ? 0.0 : Sum / Resims.Num();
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

		/** The largest aligned error at a rewind slot: how wrong the prediction was where a resim started. */
		double MaxRewindError() const
		{
			double Max = 0.0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Max = FMath::Max(Max, Resim.RewindErrorCm);
			}
			return Max;
		}

		/** The largest pull back against the proxy's motion among the head corrections. */
		double MaxBack() const
		{
			double Max = 0.0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Max = FMath::Max(Max, -Resim.MinAlongHeadingCm);
			}
			/** Plus zero: a negated zero would print as -0.000. */
			return Max + 0.0;
		}

		int32 NumBackAbove(double Cm) const
		{
			int32 Num = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Num += (-Resim.MinAlongHeadingCm > Cm) ? 1 : 0;
			}
			return Num;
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

		int32 NumResimulatedFrames() const
		{
			int32 Num = 0;
			for (const FCadenceResimReport& Resim : Resims)
			{
				Num += Resim.ResimulatedFrames;
			}
			return Num;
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

		int32 NumOpaqueMismatches() const
		{
			int32 Num = 0;
			for (const FCadenceCorrectionReport& Correction : Corrections)
			{
				Num += (Correction.bOpaque && !Correction.bOpaqueMatched) ? 1 : 0;
			}
			return Num;
		}

	private:
		const UWorld* World = nullptr;
		FDelegateHandle CorrectionHandle;
		FDelegateHandle ResimHandle;
	};

	/** Positions sampled against the physics clock on one machine, each tagged with the phase it was taken in. */
	struct FInstantTrace
	{
		struct FSample
		{
			/** Physics steps with their fraction, in the server's frame domain. */
			double Instant = 0.0;
			FVector X = FVector::ZeroVector;
			int32 Tag = 0;
		};
		TArray<FSample> Samples;

		static double StampToSteps(uint64 Stamp)
		{
			int64 Step = 0;
			double Fraction = 0.0;
			UCadenceSubsystem::DecodeStamp(static_cast<int64>(Stamp), Step, Fraction);
			return static_cast<double>(Step) + Fraction;
		}

		void Add(double Instant, const FVector& X, int32 Tag = 0)
		{
			Samples.Add({ Instant, X, Tag });
		}

		/** The position at Instant, interpolated between the samples around it; false outside the sampled span. */
		bool SampleAt(double Instant, FVector& OutX) const
		{
			for (int32 Index = 1; Index < Samples.Num(); ++Index)
			{
				const FSample& A = Samples[Index - 1];
				const FSample& B = Samples[Index];
				if (Instant >= A.Instant && Instant <= B.Instant)
				{
					const double Span = B.Instant - A.Instant;
					OutX = FMath::Lerp(A.X, B.X, Span > 0.0 ? (Instant - A.Instant) / Span : 0.0);
					return true;
				}
			}
			return false;
		}
	};

	/** The lead error of one phase: for each server instant the observer showed the proxy at, its distance from where the server put the pawn at that instant. */
	struct FLeadStats
	{
		double Max = 0.0;
		double Sum = 0.0;
		int32 Num = 0;

		double Mean() const
		{
			return Num > 0 ? Sum / Num : 0.0;
		}
	};

	inline FLeadStats ComputeLead(const FInstantTrace& Server, const FInstantTrace& Observer, int32 Tag)
	{
		FLeadStats Stats;
		for (const FInstantTrace::FSample& Sample : Observer.Samples)
		{
			FVector ServerX;
			if (Sample.Tag != Tag || !Server.SampleAt(Sample.Instant, ServerX))
			{
				continue;
			}
			const double Error = FVector::Dist(Sample.X, ServerX);
			Stats.Max = FMath::Max(Stats.Max, Error);
			Stats.Sum += Error;
			++Stats.Num;
		}
		return Stats;
	}

	/** The pose the observer drew and the pose it simulated for a proxy, frame by frame, with the observer's frame time. */
	struct FMotionTrace
	{
		struct FSample
		{
			double Dt = 0.0;
			FVector Drawn = FVector::ZeroVector;
			FVector Simulated = FVector::ZeroVector;
			int32 Tag = 0;
		};
		TArray<FSample> Samples;

		void Add(double Dt, const FVector& Drawn, const FVector& Simulated, int32 Tag)
		{
			Samples.Add({ Dt, Drawn, Simulated, Tag });
		}
	};

	/** How evenly a pose advanced over a phase: its speed per frame, the largest frame-to-frame speed change, and the frames moving against the mean heading, well under or well over the mean speed. */
	struct FMotionStats
	{
		int32 Num = 0;
		double MeanSpeed = 0.0;
		double SpeedStdDev = 0.0;
		double MaxSpeedChange = 0.0;
		int32 Backward = 0;
		int32 Stalls = 0;
		int32 Lurches = 0;
	};

	inline FMotionStats ComputeMotion(const FMotionTrace& Trace, int32 Tag, bool bDrawn)
	{
		FMotionStats Stats;
		TArray<FVector> Steps;
		TArray<double> Dts;
		for (int32 Index = 1; Index < Trace.Samples.Num(); ++Index)
		{
			const FMotionTrace::FSample& A = Trace.Samples[Index - 1];
			const FMotionTrace::FSample& B = Trace.Samples[Index];
			if (A.Tag != Tag || B.Tag != Tag || B.Dt <= 0.0)
			{
				continue;
			}
			Steps.Add((bDrawn ? B.Drawn : B.Simulated) - (bDrawn ? A.Drawn : A.Simulated));
			Dts.Add(B.Dt);
		}
		Stats.Num = Steps.Num();
		if (Stats.Num == 0)
		{
			return Stats;
		}
		FVector Total = FVector::ZeroVector;
		TArray<double> Speeds;
		Speeds.Reserve(Stats.Num);
		for (int32 Index = 0; Index < Stats.Num; ++Index)
		{
			Total += Steps[Index];
			Speeds.Add(Steps[Index].Size() / Dts[Index]);
			Stats.MeanSpeed += Speeds.Last() / Stats.Num;
		}
		const FVector Heading = Total.GetSafeNormal();
		const bool bMoving = Stats.MeanSpeed > 1.0;
		const double BackwardSpeed = FMath::Max(1.0, 0.05 * Stats.MeanSpeed);
		double Variance = 0.0;
		for (int32 Index = 0; Index < Stats.Num; ++Index)
		{
			const double Speed = Speeds[Index];
			Variance += FMath::Square(Speed - Stats.MeanSpeed) / Stats.Num;
			if (Index > 0)
			{
				Stats.MaxSpeedChange = FMath::Max(Stats.MaxSpeedChange, FMath::Abs(Speed - Speeds[Index - 1]));
			}
			if (FVector::DotProduct(Steps[Index], Heading) / Dts[Index] < -BackwardSpeed)
			{
				++Stats.Backward;
			}
			Stats.Stalls += (bMoving && Speed < 0.5 * Stats.MeanSpeed) ? 1 : 0;
			Stats.Lurches += (bMoving && Speed > 1.5 * Stats.MeanSpeed) ? 1 : 0;
		}
		Stats.SpeedStdDev = FMath::Sqrt(Variance);
		return Stats;
	}

	/** The PROXYMOTION row of one phase: the drawn pose first, then the simulated pose it smooths. */
	inline FString MotionLine(const TCHAR* Scenario, const FString& Variant, const TCHAR* Mode, EPhase Phase, const FMotionStats& Drawn, const FMotionStats& Simulated)
	{
		return FString::Printf(TEXT("PROXYMOTION|scenario=%s|variant=%s|mode=%s|phase=%s|frames=%d|meanV=%.1f|sdV=%.1f|maxDv=%.1f|back=%d|stalls=%d|lurches=%d|simSdV=%.1f|simMaxDv=%.1f|simBack=%d|simStalls=%d|simLurches=%d"),
			Scenario, *Variant, Mode, PhaseName(Phase), Drawn.Num, Drawn.MeanSpeed, Drawn.SpeedStdDev, Drawn.MaxSpeedChange, Drawn.Backward, Drawn.Stalls, Drawn.Lurches,
			Simulated.SpeedStdDev, Simulated.MaxSpeedChange, Simulated.Backward, Simulated.Stalls, Simulated.Lurches);
	}

	/** The PROXY row the report scripts read, one per phase; Extra is appended as further |key=value fields. */
	inline FString ReportLine(const TCHAR* Scenario, const FString& Variant, const TCHAR* Mode, EPhase Phase, int32 Frames, const FProbe& Probe, const FString& Extra)
	{
		return FString::Printf(TEXT("PROXY|scenario=%s|variant=%s|mode=%s|phase=%s|frames=%d|resims=%d|corrections=%d|maxPos=%.3f|maxRewind=%.3f|maxHead=%.3f|meanHead=%.3f|maxBack=%.3f|backAbove1cm=%d|headAbove1cm=%d|maxHeadFrame=%llu|opaqueMismatches=%d|skipped=%d|replayed=%d%s"),
			Scenario, *Variant, Mode, PhaseName(Phase), Frames, Probe.Resims.Num(), Probe.Corrections.Num(), Probe.MaxPosErr(), Probe.MaxRewindError(), Probe.MaxHead(), Probe.MeanHead(), Probe.MaxBack(),
			Probe.NumBackAbove(1.0), Probe.NumHeadAbove(1.0), static_cast<unsigned long long>(Probe.MaxHeadFrame()), Probe.NumOpaqueMismatches(), Probe.NumSkipped(), Probe.NumResimulatedFrames(), *Extra);
	}

	/** The PROXYLEAD row of one phase, or under another row name the same for a different pose. */
	inline FString LeadLine(const TCHAR* Scenario, const FString& Variant, const TCHAR* Mode, EPhase Phase, const FLeadStats& Lead, const TCHAR* Row = TEXT("PROXYLEAD"))
	{
		return FString::Printf(TEXT("%s|scenario=%s|variant=%s|mode=%s|phase=%s|samples=%d|maxLead=%.3f|meanLead=%.3f"), Row, Scenario, *Variant, Mode, PhaseName(Phase), Lead.Num, Lead.Max, Lead.Mean());
	}

	/** Judges a phase's head correction, pull-back and drawn speed spread against its ceilings, or only reports them in a matrix run. */
	inline void Judge(FAutomationTestBase& Test, const TCHAR* Scenario, EPhase Phase, double HeadCm, double BackCm, double SpeedSdCmPerS, const FPhaseCeiling& Ceiling)
	{
		if (IsMatrixRun())
		{
			Test.AddInfo(FString::Printf(TEXT("%s %s: the proxy's head corrected by %.3f cm, pulled back by %.3f cm, drawn speed spread %.1f cm/s"), Scenario, PhaseName(Phase), HeadCm, BackCm, SpeedSdCmPerS));
			return;
		}
		Test.TestTrue(FString::Printf(TEXT("%s %s: the proxy's head is corrected by under %.2f cm (%.3f)"), Scenario, PhaseName(Phase), Ceiling.Head, HeadCm), HeadCm < Ceiling.Head);
		Test.TestTrue(FString::Printf(TEXT("%s %s: the proxy is pulled back against its motion by under %.2f cm (%.3f)"), Scenario, PhaseName(Phase), Ceiling.Back, BackCm), BackCm < Ceiling.Back);
		Test.TestTrue(FString::Printf(TEXT("%s %s: the drawn pose's per-frame speed spreads by under %.1f cm/s (%.1f)"), Scenario, PhaseName(Phase), Ceiling.SpeedSd, SpeedSdCmPerS), SpeedSdCmPerS < Ceiling.SpeedSd);
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
