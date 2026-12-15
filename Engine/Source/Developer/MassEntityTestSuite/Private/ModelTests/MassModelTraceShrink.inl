// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/Function.h"

//-----------------------------------------------------------------------------
// Trace shrinking for model-based tests.
// A model-based test that fails after several hundred random steps names a trace nobody can read.
// ShrinkTrace reduces such a trace to steps that all matter: it removes steps while the trace keeps failing,
// SimplifyTraceSteps then replaces the remaining steps by simpler ones, and DescribeTrace prints the result one step per line.
//
// Nothing here knows a model.
// The caller gives the steps as data and a predicate that replays a candidate trace from a fresh state and says whether it still fails.
// The predicate has to answer the same for the same trace every time: every claim made about a result rests on its earlier answers.
// A candidate keeps the order of the steps it retains, it never reorders or duplicates them.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::TraceShrink
{

/** How a shrink ended. */
enum class EShrinkOutcome : uint8
{
	/**
	 * The result failed when evaluated, and each trace made by removing one of its steps did not.
	 * A shorter failing trace can still exist where the predicate is not monotone,
	 * that is where removing a step can turn a passing trace into a failing one.
	 */
	OneMinimal,
	/**
	 * The evaluations ran out before every removal of one step was ruled out.
	 * The result is the shortest failing trace found by then.
	 * With a budget below 1 nothing was evaluated: the result is the input, not shown to fail, and the number of evaluations is 0.
	 */
	BudgetExhausted,
	/** The predicate did not fail on the whole input: the result is the input. */
	InputDoesNotFail,
};

/** What a call of ShrinkTrace or ShrinkTraceIndices did. */
struct FTraceShrinkStats
{
	/** The length of the trace given. */
	int32 NumInputSteps = 0;
	/** The number of times the predicate was called; never more than the budget. */
	int32 NumEvaluations = 0;
	EShrinkOutcome Outcome = EShrinkOutcome::InputDoesNotFail;
};

/** The result of ShrinkTrace. */
template<typename TStep>
struct TTraceShrinkResult
{
	/** The steps kept, in the order they had in the input. */
	TArray<TStep> Steps;
	/** For each of Steps, its index in the input; ascending. */
	TArray<int32> OriginalIndices;
	FTraceShrinkStats Stats;
};

/** What a call of SimplifyTraceSteps did. */
struct FTraceSimplifyStats
{
	/** The number of times the predicate was called; never more than the budget. */
	int32 NumEvaluations = 0;
	/** The number of times a step was replaced by one of its candidates. */
	int32 NumReplacements = 0;
	/**
	 * When false, every candidate of every step of the result was evaluated in its place and did not fail.
	 * When true the evaluations ran out before that was established.
	 */
	bool bBudgetExhausted = false;
};

namespace Private
{

/** Counts the calls of a predicate and refuses the ones over the budget. */
template<typename TCandidate>
struct TBudgetedPredicate
{
	TBudgetedPredicate(const TFunctionRef<bool(TCandidate)> InFails, const int32 InMaxEvaluations)
		: Fails(InFails)
		, MaxEvaluations(InMaxEvaluations)
	{
	}

	/** @return whether Candidate fails; false, with bExhausted set and the predicate not called, once the budget is used up. */
	bool Evaluate(TCandidate Candidate)
	{
		if (NumEvaluations >= MaxEvaluations)
		{
			bExhausted = true;
			return false;
		}
		++NumEvaluations;
		return Fails(Candidate);
	}

	const TFunctionRef<bool(TCandidate)> Fails;
	const int32 MaxEvaluations;
	int32 NumEvaluations = 0;
	bool bExhausted = false;
};

} // namespace Private

/**
 * Shrinks a failing trace, given as the indices of its steps, to a failing subsequence that no single removal keeps failing.
 * It first removes chunks of steps, halving the chunk size whenever no chunk can go (delta debugging, "ddmin"),
 * then removes single steps until one full round over the trace removes none.
 * The predicate is called once for the whole trace and once for the empty one, then once per candidate, with no candidate remembered:
 * a trace of N steps of which K matter costs in the order of K * log2(N) evaluations when the K steps fail wherever the others are,
 * and up to the order of N * N when most removals depend on each other.
 * The same input, predicate answers and budget always give the same result.
 * All memory is allocated before the first evaluation: two arrays of NumSteps indices.
 *
 * @param NumSteps the length of the trace; the trace is the indices 0 to NumSteps - 1
 * @param Fails says whether the subsequence made of the steps at the given ascending indices still fails; has to be deterministic
 * @param MaxEvaluations the most calls of Fails allowed; below 1 the trace is returned as given, without having been evaluated
 * @param OutStats what was done, and whether the result is 1-minimal
 * @return the indices kept, ascending; every index when the trace does not fail or MaxEvaluations is below 1, none when the empty trace fails
 */
inline TArray<int32> ShrinkTraceIndices(const int32 NumSteps, const TFunctionRef<bool(TConstArrayView<int32>)> Fails, const int32 MaxEvaluations
	, FTraceShrinkStats& OutStats)
{
	Private::TBudgetedPredicate<TConstArrayView<int32>> Predicate(Fails, MaxEvaluations);

	TArray<int32> Current;
	Current.Reserve(NumSteps);
	for (int32 Index = 0; Index < NumSteps; ++Index)
	{
		Current.Add(Index);
	}
	TArray<int32> Candidate;
	Candidate.Reserve(NumSteps);

	auto Finish = [&Predicate, &OutStats, NumSteps](const EShrinkOutcome Outcome)
	{
		OutStats.NumInputSteps = NumSteps;
		OutStats.NumEvaluations = Predicate.NumEvaluations;
		OutStats.Outcome = Outcome;
	};

	if (!Predicate.Evaluate(Current))
	{
		Finish(Predicate.bExhausted ? EShrinkOutcome::BudgetExhausted : EShrinkOutcome::InputDoesNotFail);
		return Current;
	}
	if (NumSteps == 0)
	{
		Finish(EShrinkOutcome::OneMinimal);
		return Current;
	}
	// the single steps pass never proposes the empty trace, so a trace of one step is known to be 1-minimal only by this evaluation
	if (Predicate.Evaluate(TConstArrayView<int32>()))
	{
		Current.Reset();
		Finish(EShrinkOutcome::OneMinimal);
		return Current;
	}

	// chunks of two steps or more; the single steps are left to the pass below, which also proves the result
	int32 NumChunks = 2;
	while (NumChunks * 2 <= Current.Num() && !Predicate.bExhausted)
	{
		const int32 NumCurrent = Current.Num();
		bool bReduced = false;
		for (int32 ChunkIndex = 0; ChunkIndex < NumChunks && !bReduced && !Predicate.bExhausted; ++ChunkIndex)
		{
			const int32 Begin = static_cast<int32>(static_cast<int64>(NumCurrent) * ChunkIndex / NumChunks);
			const int32 End = static_cast<int32>(static_cast<int64>(NumCurrent) * (ChunkIndex + 1) / NumChunks);
			Candidate.Reset();
			Candidate.Append(MakeArrayView(Current).Slice(Begin, End - Begin));
			if (Predicate.Evaluate(Candidate))
			{
				Swap(Current, Candidate);
				NumChunks = 2;
				bReduced = true;
			}
		}
		// with two chunks the complement of one is the other, which the loop above evaluated
		for (int32 ChunkIndex = 0; NumChunks > 2 && ChunkIndex < NumChunks && !bReduced && !Predicate.bExhausted; ++ChunkIndex)
		{
			const int32 Begin = static_cast<int32>(static_cast<int64>(NumCurrent) * ChunkIndex / NumChunks);
			const int32 End = static_cast<int32>(static_cast<int64>(NumCurrent) * (ChunkIndex + 1) / NumChunks);
			Candidate.Reset();
			Candidate.Append(MakeArrayView(Current).Left(Begin));
			Candidate.Append(MakeArrayView(Current).RightChop(End));
			if (Predicate.Evaluate(Candidate))
			{
				Swap(Current, Candidate);
				--NumChunks;
				bReduced = true;
			}
		}
		if (!bReduced)
		{
			NumChunks *= 2;
		}
	}

	// single steps, going round until as many removals in a row as the trace has steps were evaluated and did not fail:
	// those are then the removals of every step of the trace as it is, which is what 1-minimal means
	int32 Index = 0;
	int32 NumKeptInARow = 0;
	while (Current.Num() > 1 && NumKeptInARow < Current.Num() && !Predicate.bExhausted)
	{
		Index = Index < Current.Num() ? Index : 0;
		Candidate.Reset();
		Candidate.Append(MakeArrayView(Current).Left(Index));
		Candidate.Append(MakeArrayView(Current).RightChop(Index + 1));
		if (Predicate.Evaluate(Candidate))
		{
			Current.RemoveAt(Index, EAllowShrinking::No);
			NumKeptInARow = 0;
		}
		else
		{
			++Index;
			++NumKeptInARow;
		}
	}

	Finish(Predicate.bExhausted ? EShrinkOutcome::BudgetExhausted : EShrinkOutcome::OneMinimal);
	return Current;
}

/**
 * Shrinks a failing trace to a failing subsequence that no single removal keeps failing; see ShrinkTraceIndices for the method and its cost.
 * TStep is not deduced, name it: ShrinkTrace<FMyStep>(Steps, Fails, 2000).
 * Steps are copied into the candidate handed to Fails, so TStep has to be copyable and a step must not refer to another step.
 * The candidates share one array reserved before the first evaluation, so an evaluation costs, on top of Fails, the copies of its steps.
 *
 * @param Trace the steps of a run that failed
 * @param Fails replays the given steps from a fresh state and says whether the run still fails; has to be deterministic.
 *	Count as failing only the failure being chased, for instance by comparing the label of the mismatch,
 *	otherwise the trace can shrink to one that fails for another reason
 * @param MaxEvaluations the most calls of Fails allowed; below 1 the trace is returned as given, without having been evaluated
 * @return the steps kept, their indices in Trace, and what was done; check Stats.Outcome before calling the result minimal.
 *	With Stats.NumEvaluations at 0 the steps are the input and were not shown to fail
 */
template<typename TStep>
TTraceShrinkResult<TStep> ShrinkTrace(const TConstArrayView<TStep> Trace, const TFunctionRef<bool(TConstArrayView<TStep>)> Fails
	, const int32 MaxEvaluations)
{
	TTraceShrinkResult<TStep> Result;
	Result.Steps.Reserve(Trace.Num());

	TArray<TStep>& Candidate = Result.Steps;
	auto CopySteps = [&Candidate, Trace](const TConstArrayView<int32> Indices)
	{
		Candidate.Reset();
		for (const int32 Index : Indices)
		{
			Candidate.Add(Trace[Index]);
		}
	};
	auto FailsWithIndices = [&CopySteps, &Candidate, Fails](const TConstArrayView<int32> Indices)
	{
		CopySteps(Indices);
		return Fails(Candidate);
	};

	Result.OriginalIndices = ShrinkTraceIndices(Trace.Num(), FailsWithIndices, MaxEvaluations, Result.Stats);
	CopySteps(Result.OriginalIndices);
	return Result;
}

/**
 * Replaces steps of a failing trace by simpler ones for as long as the trace keeps failing, without changing its length.
 * Each step in turn is replaced by the first of its candidates that keeps the trace failing, then by the first candidate of that one,
 * until none does; the rounds over the trace end with the first one that replaces nothing.
 * Run it on the result of ShrinkTrace: it evaluates the whole trace once per candidate tried.
 * The trace given is not evaluated, it is taken to fail.
 * TStep has to be default constructible and swappable.
 *
 * @param InOutTrace a failing trace; on return a failing trace of the same length
 * @param MakeSimplerStep (Step, CandidateIndex, OutCandidate) writes to OutCandidate the candidate of that index for Step and returns true,
 *	or returns false when Step has no candidate of that index or above.
 *	Every candidate has to be simpler than Step by one measure that cannot decrease forever, for instance a smaller argument:
 *	candidates that lead back to a step already tried only stop with the budget.
 *	List the simplest candidate first, the first one that keeps the trace failing is taken
 * @param Fails as for ShrinkTrace
 * @param MaxEvaluations the most calls of Fails allowed
 * @return what was done; bBudgetExhausted says whether candidates were left untried
 */
template<typename TStep>
FTraceSimplifyStats SimplifyTraceSteps(TArray<TStep>& InOutTrace, const TFunctionRef<bool(const TStep&, int32, TStep&)> MakeSimplerStep
	, const TFunctionRef<bool(TConstArrayView<TStep>)> Fails, const int32 MaxEvaluations)
{
	Private::TBudgetedPredicate<TConstArrayView<TStep>> Predicate(Fails, MaxEvaluations);
	FTraceSimplifyStats Stats;

	bool bReplacedAny = true;
	while (bReplacedAny && !Predicate.bExhausted)
	{
		bReplacedAny = false;
		for (int32 StepIndex = 0; StepIndex < InOutTrace.Num() && !Predicate.bExhausted; ++StepIndex)
		{
			TStep Candidate;
			int32 CandidateIndex = 0;
			while (!Predicate.bExhausted && MakeSimplerStep(InOutTrace[StepIndex], CandidateIndex, Candidate))
			{
				Swap(InOutTrace[StepIndex], Candidate);
				if (Predicate.Evaluate(InOutTrace))
				{
					CandidateIndex = 0;
					bReplacedAny = true;
					++Stats.NumReplacements;
				}
				else
				{
					Swap(InOutTrace[StepIndex], Candidate);
					++CandidateIndex;
				}
			}
		}
	}

	Stats.NumEvaluations = Predicate.NumEvaluations;
	Stats.bBudgetExhausted = Predicate.bExhausted;
	return Stats;
}

/**
 * Prints a shrunk trace for a failure message: one line saying what the shrink did, then one line per step kept.
 * A step line reads "  step <index in the input>: <description>".
 * The lines are separated by a line feed and the last one has none.
 * No step is printed for a trace that did not fail or was not evaluated: the input is all there is to it, and it is not known to fail.
 *
 * @param Result what ShrinkTrace returned; where SimplifyTraceSteps changed its Steps since, 1-minimal describes them as they were before
 * @param DescribeStep the readable form of one step, without a line break
 * @param MaxStepsPrinted the most step lines printed, none when below 1; the steps over it are replaced by one line giving their number
 * @return the text
 */
template<typename TStep>
FString DescribeTrace(const TTraceShrinkResult<TStep>& Result, const TFunctionRef<FString(const TStep&)> DescribeStep
	, const int32 MaxStepsPrinted = 32)
{
	const FTraceShrinkStats& Stats = Result.Stats;
	if (Stats.Outcome == EShrinkOutcome::InputDoesNotFail)
	{
		return FString::Printf(TEXT("the %d steps do not fail, nothing to shrink"), Stats.NumInputSteps);
	}
	if (Stats.NumEvaluations == 0)
	{
		return FString::Printf(TEXT("the %d steps were not evaluated, the budget allows no evaluation"), Stats.NumInputSteps);
	}

	FString Text = Stats.Outcome == EShrinkOutcome::OneMinimal
		? FString::Printf(TEXT("shrunk %d steps to %d in %d evaluations (1-minimal)"), Stats.NumInputSteps, Result.Steps.Num(), Stats.NumEvaluations)
		: FString::Printf(TEXT("budget exhausted after %d evaluations, %d of %d steps are left and more may be removable"), Stats.NumEvaluations
			, Result.Steps.Num(), Stats.NumInputSteps);
	const int32 NumPrinted = FMath::Clamp(MaxStepsPrinted, 0, Result.Steps.Num());
	for (int32 Index = 0; Index < NumPrinted; ++Index)
	{
		Text += FString::Printf(TEXT("\n  step %d: %s"), Result.OriginalIndices[Index], *DescribeStep(Result.Steps[Index]));
	}
	if (NumPrinted < Result.Steps.Num())
	{
		Text += FString::Printf(TEXT("\n  and %d more steps"), Result.Steps.Num() - NumPrinted);
	}
	return Text;
}

} // namespace UE::Mass::ModelTests::TraceShrink
