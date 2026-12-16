// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Templates/Function.h"

/** The frame budget a game-thread resim fits into (cadence.Perf.FrameBudgetMs) and the sizing of a coalesced resim's steps against it (cadence.Resim.Coalescing.*): pure functions, tested on their own. */
namespace UE::Cadence::ResimBudget
{
	/** The predicts circuit breaker's abort bucket pressure in 0..1: its level over its capacity; 0 without a capacity. For the budget log: no resim is sized by it. */
	CADENCE_API double Pressure(double Level, double Capacity);

	/** The time cap in seconds from cadence.Resim.Coalescing.MaxStepMs; the double's largest value at 0 or below, no cap. */
	CADENCE_API double MaxStepSecondsFrom(float MaxStepMs);

	/** The frame budget in seconds from cadence.Perf.FrameBudgetMs; 0 at 0 or below, meaning no frame budget. */
	CADENCE_API double FrameBudgetSeconds(float FrameBudgetMs);

	/** What a resim starting now may spend: the frame budget less what the frame has spent and the reserve kept for the frame's tail, never below FloorMs. */
	CADENCE_API double ResimBudgetSeconds(double FrameBudgetSeconds, double FrameSpendSeconds, float ReserveMs, float FloorMs);

	/** The frames the next step folds: 1 while the steps the remaining budget pays for at the last step's cost cover every frame left, else the fewest that fit the remainder; never below 1. */
	CADENCE_API int32 GroupFramesFor(double RemainingBudgetSeconds, double LastStepSeconds, uint64 FramesLeft);

	/** The last frame of First..Last a group may fold without its summed dt (FrameDtOf per frame) passing MaxStepSeconds or its frames passing MaxGroupFrames (0 = no frame cap); First itself always. */
	CADENCE_API uint64 LastFrameUnderTimeCap(uint64 First, uint64 Last, TFunctionRef<double(uint64)> FrameDtOf, double MaxStepSeconds, int32 MaxGroupFrames = 0);

	/** A lower bound on the steps a resim can take: the accurate head's frames one by one, then the remaining recorded seconds in groups of MaxStepSeconds, as if a group could split a frame. */
	CADENCE_API int32 FewestSteps(int32 AccurateHeadFrames, uint64 FramesLeft, double RemainingRecordedSeconds, double MaxStepSeconds);

	/** The fewest steps a resim of First..Last can take with groups of whole frames: the accurate head's frames one by one, then the frames packed in order under MaxStepSeconds (a frame longer than the cap is a group of its own) and MaxGroupFrames (0 = no frame cap); no cap folds the rest into one. */
	CADENCE_API int32 FewestStepsPacked(int32 AccurateHeadFrames, uint64 First, uint64 Last, TFunctionRef<double(uint64)> FrameDtOf, double MaxStepSeconds, int32 MaxGroupFrames = 0);

	/** The wall time one slice of a ResimSpread may spend (cadence.Resim.ResimSpread.SliceFrameFraction): Fraction of BaseFrameSeconds, not below FloorMs, and never above CapSeconds when that is positive: the cap wins over the floor. */
	CADENCE_API double SliceAllowanceSeconds(double BaseFrameSeconds, float Fraction, double CapSeconds, float FloorMs);

	/** The slices a ResimSpread may take: by time (what SlicesLeftBeforeDeadline leaves at its start, MinFrames at least), by frames (MaxFrames), by history (HistoryCapSeconds over the base frame), a limit at 0 or below being absent; the lowest present, 1 at least. */
	CADENCE_API int32 SlicesAllowed(float MaxMs, int32 MaxFrames, double BaseFrameSeconds, double HistoryCapSeconds, int32 MinFrames = 0);

	/** The slices a ResimSpread ElapsedSeconds past its first slice's start still has by its time limit, this one counted: the slice that starts within one base frame of MaxMs is the last, unless that leaves the flight, in its engine frame FramesUsed, short of MinFrames frames; no limit (MaxMs or the base frame at 0 or below) is the int32's largest value. */
	CADENCE_API int32 SlicesLeftBeforeDeadline(double ElapsedSeconds, float MaxMs, double BaseFrameSeconds, int32 MinFrames = 0, int32 FramesUsed = 1);

	/** Whole steps BudgetSeconds pays for at StepCostSeconds: none without a budget, MaxSteps when there is one and the cost is not positive. */
	CADENCE_API int32 StepsAffordable(double BudgetSeconds, double StepCostSeconds, int32 MaxSteps = 1 << 20);

	/** A ResimSpread's budget in whole steps: what this slice can still pay, what each later slice pays (a later slice runs one step whatever it pays), and the slices left with this one. */
	struct FCadenceSliceSteps
	{
		int32 StepsNow = 0;
		int32 StepsPerLaterSlice = 1;
		int32 SlicesLeft = 1;
	};

	/** The frames the next step of a ResimSpread folds: 1 while the steps ahead cover the frames ahead (one more frame per later slice, as the head moves), else the fewest that fit; never below 1. bStepRunsUnpaid: the step runs whether the slice pays for it or not, as a slice's first does and one that makes up for a group cut short. */
	CADENCE_API int32 ResimSpreadGroupFrames(const FCadenceSliceSteps& Steps, uint64 FramesLeft, bool bStepRunsUnpaid);

	/** Whether a slice ends before its next step: a later slice is allowed, the slice ran a step and covered MinFrames (what its paid steps planned to cover, and two at least so it gains on the head), nothing pays for another step, and the next frame can be resumed from. */
	CADENCE_API bool ShouldEndSlice(const FCadenceSliceSteps& Steps, int32 StepsThisSlice, uint64 FramesThisSlice, uint64 MinFrames, bool bNextFrameResumable);

	/** The frames a slice covers before its budget may end it: what its paid steps planned to cover, two at least. */
	CADENCE_API uint64 FramesBeforeSliceEnd(uint64 FramesPlanned);

	/** What a slice's first step or a paid step adds to the frames the slice owes: the group as it was sized, or for a shared-out group while frames are owed, a share of the frames past those, so no frame is counted twice. */
	CADENCE_API uint64 FramesPlannedByStep(const FCadenceSliceSteps& Steps, uint64 FramesLeft, uint64 FramesOwed, bool bSharedOut, uint64 SizedGroupFrames);

	/** Whether the accurate head still applies to the next step: frames of it remain and the slice pays for them and one step more. */
	CADENCE_API bool HonoursAccurateHead(int32 StepsDoneInResim, int32 AccurateHeadFrames, int32 StepsNow);

	/** The base frame time after one more frame: the running average of the frame's length without its resim, the newest weighted by Weight, the first sample as it is; each sample held to 1..250 ms. A frame that waited IdleSeconds for its frame rate cap was as long as the cap made it, resim or not; any other is shorter by ResimSeconds without it. */
	CADENCE_API double UpdateBaseFrameSeconds(double PreviousSeconds, double FrameSeconds, double ResimSeconds, double IdleSeconds, double Weight);

	/** What a ResimSpread is weighed with, in wall seconds: the rewind every resim pays, the head restore only a slice that ends short of the head pays, and one resimulated step. */
	struct FCadenceResimSpreadCosts
	{
		double RewindSeconds = 0.0;
		double HeadRestoreSeconds = 0.0;
		double StepSeconds = 0.0;
	};

	/** Whether slices beat the resim in one frame: a slice of StepsPerSlice steps costs its frame less than the StepsOneFrame the one frame folds to, or as much within SameCostTolerance while the StepsSpread of all slices fold less; always without a step cost. */
	CADENCE_API bool ResimSpreadIsWorthIt(const FCadenceResimSpreadCosts& Costs, int32 StepsOneFrame, int32 StepsPerSlice, int32 StepsSpread, float SameCostTolerance);
}
