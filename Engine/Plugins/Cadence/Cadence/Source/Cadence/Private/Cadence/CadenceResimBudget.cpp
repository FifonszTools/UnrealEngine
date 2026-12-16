// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceResimBudget.h"

#include "Math/UnrealMathUtility.h"

namespace UE::Cadence::ResimBudget
{
	double Pressure(double Level, double Capacity)
	{
		return (Capacity > 0.0) ? FMath::Clamp(Level / Capacity, 0.0, 1.0) : 0.0;
	}

	double MaxStepSecondsFrom(float MaxStepMs)
	{
		return (MaxStepMs > 0.0f) ? static_cast<double>(MaxStepMs) / 1000.0 : TNumericLimits<double>::Max();
	}

	double FrameBudgetSeconds(float FrameBudgetMs)
	{
		return (FrameBudgetMs > 0.0f) ? static_cast<double>(FrameBudgetMs) / 1000.0 : 0.0;
	}

	double ResimBudgetSeconds(double FrameBudgetSeconds, double FrameSpendSeconds, float ReserveMs, float FloorMs)
	{
		const double Left = FrameBudgetSeconds - FMath::Max(FrameSpendSeconds, 0.0) - FMath::Max(static_cast<double>(ReserveMs), 0.0) / 1000.0;
		return FMath::Max(Left, FMath::Max(static_cast<double>(FloorMs), 0.0) / 1000.0);
	}

	int32 GroupFramesFor(double RemainingBudgetSeconds, double LastStepSeconds, uint64 FramesLeft)
	{
		if (FramesLeft <= 1 || LastStepSeconds <= 0.0)
		{
			return 1;
		}
		/** A budget already spent still pays for one step: the rest of the resim folds into it, up to the time cap. */
		const double Affordable = FMath::Max(FMath::Floor(FMath::Max(RemainingBudgetSeconds, 0.0) / LastStepSeconds), 1.0);
		if (Affordable >= static_cast<double>(FramesLeft))
		{
			return 1;
		}
		const double Group = FMath::CeilToDouble(static_cast<double>(FramesLeft) / Affordable);
		return static_cast<int32>(FMath::Clamp(Group, 1.0, static_cast<double>(TNumericLimits<int32>::Max())));
	}

	uint64 LastFrameUnderTimeCap(uint64 First, uint64 Last, TFunctionRef<double(uint64)> FrameDtOf, double MaxStepSeconds, int32 MaxGroupFrames)
	{
		if (Last <= First || MaxStepSeconds <= 0.0)
		{
			return First;
		}
		if (MaxGroupFrames > 0)
		{
			Last = FMath::Min(Last, First + static_cast<uint64>(MaxGroupFrames) - 1);
		}
		double Summed = FMath::Max(FrameDtOf(First), 0.0);
		uint64 Frame = First;
		while (Frame < Last)
		{
			const double Next = FMath::Max(FrameDtOf(Frame + 1), 0.0);
			/** The cap is on the summed dt; a group of one frame stands whatever that frame's dt. */
			if (Summed + Next > MaxStepSeconds + UE_DOUBLE_SMALL_NUMBER)
			{
				break;
			}
			Summed += Next;
			++Frame;
		}
		return Frame;
	}

	int32 FewestSteps(int32 AccurateHeadFrames, uint64 FramesLeft, double RemainingRecordedSeconds, double MaxStepSeconds)
	{
		/** The head never exceeds AccurateHeadFrames, an int32, and the rest is held to what an int32 count of steps still has room for. */
		const int32 HeadSteps = static_cast<int32>(FMath::Min<uint64>(static_cast<uint64>(FMath::Max(AccurateHeadFrames, 0)), FramesLeft));
		const uint64 Rest = FramesLeft - static_cast<uint64>(HeadSteps);
		const int32 RestSteps = static_cast<int32>(FMath::Min<uint64>(Rest, static_cast<uint64>(TNumericLimits<int32>::Max() - HeadSteps)));
		if (RestSteps == 0)
		{
			return HeadSteps;
		}
		if (MaxStepSeconds <= 0.0 || RemainingRecordedSeconds <= 0.0)
		{
			return HeadSteps + 1;
		}
		const double Groups = FMath::CeilToDouble(RemainingRecordedSeconds / MaxStepSeconds);
		return HeadSteps + static_cast<int32>(FMath::Clamp(Groups, 1.0, static_cast<double>(RestSteps)));
	}

	int32 FewestStepsPacked(int32 AccurateHeadFrames, uint64 First, uint64 Last, TFunctionRef<double(uint64)> FrameDtOf, double MaxStepSeconds, int32 MaxGroupFrames)
	{
		if (Last < First)
		{
			return 0;
		}
		const uint64 FramesLeft = Last - First + 1;
		const int32 HeadSteps = static_cast<int32>(FMath::Min<uint64>(static_cast<uint64>(FMath::Max(AccurateHeadFrames, 0)), FramesLeft));
		uint64 Frame = First + static_cast<uint64>(HeadSteps);
		if (Frame > Last)
		{
			return HeadSteps;
		}
		if (MaxStepSeconds <= 0.0)
		{
			return HeadSteps + 1;
		}
		/** Each group runs to the last frame the cap admits, so the count is what the resim will take, frame by frame where the frames are long. */
		int32 Steps = HeadSteps;
		while (Frame <= Last && Steps < TNumericLimits<int32>::Max())
		{
			const uint64 GroupLast = LastFrameUnderTimeCap(Frame, Last, FrameDtOf, MaxStepSeconds, MaxGroupFrames);
			++Steps;
			if (GroupLast >= Last)
			{
				break;
			}
			Frame = GroupLast + 1;
		}
		return Steps;
	}

	double SliceAllowanceSeconds(double BaseFrameSeconds, float Fraction, double CapSeconds, float FloorMs)
	{
		const double Fractioned = FMath::Max(BaseFrameSeconds, 0.0) * FMath::Max(static_cast<double>(Fraction), 0.0);
		const double Allowance = FMath::Max(Fractioned, FMath::Max(static_cast<double>(FloorMs), 0.0) / 1000.0);
		return (CapSeconds > 0.0) ? FMath::Min(Allowance, CapSeconds) : Allowance;
	}

	int32 SlicesAllowed(float MaxMs, int32 MaxFrames, double BaseFrameSeconds, double HistoryCapSeconds, int32 MinFrames)
	{
		if (BaseFrameSeconds <= 0.0)
		{
			return 1;
		}
		double Allowed = static_cast<double>(TNumericLimits<int32>::Max());
		if (MaxMs > 0.0f)
		{
			/** Counted as the slices left at the start are, so a ResimSpread is never planned more slices than its time limit then leaves it. */
			Allowed = FMath::Min(Allowed, static_cast<double>(SlicesLeftBeforeDeadline(0.0, MaxMs, BaseFrameSeconds, MinFrames)));
		}
		if (MaxFrames > 0)
		{
			Allowed = FMath::Min(Allowed, static_cast<double>(MaxFrames));
		}
		if (HistoryCapSeconds > 0.0)
		{
			Allowed = FMath::Min(Allowed, FMath::FloorToDouble(HistoryCapSeconds / BaseFrameSeconds));
		}
		return static_cast<int32>(FMath::Clamp(Allowed, 1.0, static_cast<double>(TNumericLimits<int32>::Max())));
	}

	int32 SlicesLeftBeforeDeadline(double ElapsedSeconds, float MaxMs, double BaseFrameSeconds, int32 MinFrames, int32 FramesUsed)
	{
		if (MaxMs <= 0.0f || BaseFrameSeconds <= 0.0)
		{
			return TNumericLimits<int32>::Max();
		}
		/** Slices start a base frame apart, the last one a base frame before the limit at the latest: 5 percent of a frame is taken as frame time jitter. */
		const double LastSliceStartSeconds = static_cast<double>(MaxMs) / 1000.0 - BaseFrameSeconds;
		const double LaterSlices = FMath::FloorToDouble((LastSliceStartSeconds - FMath::Max(ElapsedSeconds, 0.0)) / BaseFrameSeconds + 0.05);
		const int32 SlicesLeftByTime = 1 + static_cast<int32>(FMath::Clamp(LaterSlices, 0.0, static_cast<double>(TNumericLimits<int32>::Max() - 1)));
		/** A flight has MinFrames engine frames whatever they take: a slow frame rate, or one that fell in flight, still leaves the frames up to that count. */
		return FMath::Max(SlicesLeftByTime, MinFrames - FMath::Max(FramesUsed, 1) + 1);
	}

	int32 StepsAffordable(double BudgetSeconds, double StepCostSeconds, int32 MaxSteps)
	{
		/** Nothing left pays no step, whatever a step costs: an unmeasured cost with no budget is not every step. */
		if (BudgetSeconds <= 0.0)
		{
			return 0;
		}
		if (StepCostSeconds <= 0.0)
		{
			return MaxSteps;
		}
		const double Steps = FMath::FloorToDouble((FMath::Max(BudgetSeconds, 0.0) + UE_DOUBLE_SMALL_NUMBER) / StepCostSeconds);
		return static_cast<int32>(FMath::Clamp(Steps, 0.0, static_cast<double>(FMath::Max(MaxSteps, 0))));
	}

	int32 ResimSpreadGroupFrames(const FCadenceSliceSteps& Steps, uint64 FramesLeft, bool bStepRunsUnpaid)
	{
		if (FramesLeft <= 1)
		{
			return 1;
		}
		const int64 LaterSlices = FMath::Max(Steps.SlicesLeft - 1, 0);
		const int64 StepsNow = FMath::Max<int64>(Steps.StepsNow, bStepRunsUnpaid ? 1 : 0);
		/** A later slice runs one step whatever its budget pays, so a resim no budget pays for is still shared out over the slices left, never folded into this one. */
		const int64 StepsAhead = FMath::Max<int64>(StepsNow + LaterSlices * FMath::Max(Steps.StepsPerLaterSlice, 1), 1);
		const uint64 FramesAhead = FramesLeft + static_cast<uint64>(LaterSlices);
		if (static_cast<uint64>(StepsAhead) >= FramesAhead)
		{
			return 1;
		}
		const uint64 Group = (FramesAhead + static_cast<uint64>(StepsAhead) - 1) / static_cast<uint64>(StepsAhead);
		return static_cast<int32>(FMath::Min<uint64>(FMath::Min(Group, FramesLeft), static_cast<uint64>(TNumericLimits<int32>::Max())));
	}

	bool ShouldEndSlice(const FCadenceSliceSteps& Steps, int32 StepsThisSlice, uint64 FramesThisSlice, uint64 MinFrames, bool bNextFrameResumable)
	{
		return Steps.SlicesLeft > 1 && StepsThisSlice >= 1 && FramesThisSlice >= MinFrames && Steps.StepsNow < 1 && bNextFrameResumable;
	}

	uint64 FramesBeforeSliceEnd(uint64 FramesPlanned)
	{
		return FMath::Max<uint64>(FramesPlanned, 2);
	}

	uint64 FramesPlannedByStep(const FCadenceSliceSteps& Steps, uint64 FramesLeft, uint64 FramesOwed, bool bSharedOut, uint64 SizedGroupFrames)
	{
		if (!bSharedOut || FramesOwed == 0)
		{
			return SizedGroupFrames;
		}
		return (FramesLeft > FramesOwed) ? static_cast<uint64>(ResimSpreadGroupFrames(Steps, FramesLeft - FramesOwed, /*bStepRunsUnpaid*/ true)) : 0;
	}

	bool HonoursAccurateHead(int32 StepsDoneInResim, int32 AccurateHeadFrames, int32 StepsNow)
	{
		return StepsDoneInResim < AccurateHeadFrames && StepsNow >= (AccurateHeadFrames - StepsDoneInResim) + 1;
	}

	double UpdateBaseFrameSeconds(double PreviousSeconds, double FrameSeconds, double ResimSeconds, double IdleSeconds, double Weight)
	{
		/** A frame that still waited for its cap had the resim inside that wait: taking the resim out would read it shorter than the cap ever lets it be. */
		const double WithoutResimSeconds = (IdleSeconds > 0.0) ? FrameSeconds : FrameSeconds - FMath::Max(ResimSeconds, 0.0);
		const double Sample = FMath::Clamp(WithoutResimSeconds, 0.001, 0.25);
		return (PreviousSeconds > 0.0) ? PreviousSeconds + FMath::Clamp(Weight, 0.0, 1.0) * (Sample - PreviousSeconds) : Sample;
	}

	bool ResimSpreadIsWorthIt(const FCadenceResimSpreadCosts& Costs, int32 StepsOneFrame, int32 StepsPerSlice, int32 StepsSpread, float SameCostTolerance)
	{
		if (Costs.StepSeconds <= 0.0)
		{
			return true;
		}
		const double RewindSeconds = FMath::Max(Costs.RewindSeconds, 0.0);
		const double OneFrameSeconds = RewindSeconds + static_cast<double>(FMath::Max(StepsOneFrame, 1)) * Costs.StepSeconds;
		const double SliceSeconds = RewindSeconds + FMath::Max(Costs.HeadRestoreSeconds, 0.0) + static_cast<double>(FMath::Max(StepsPerSlice, 1)) * Costs.StepSeconds;
		if (SliceSeconds < OneFrameSeconds)
		{
			return true;
		}
		/** At the same cost the slices win only by folding less: more steps over the same frames. */
		return StepsSpread > StepsOneFrame && SliceSeconds <= OneFrameSeconds * (1.0 + FMath::Max(static_cast<double>(SameCostTolerance), 0.0)) + UE_DOUBLE_SMALL_NUMBER;
	}
}
