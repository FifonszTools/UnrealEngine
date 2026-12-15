// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite.

#pragma once

#include "MassModelTraceShrink.inl"

#include "Containers/StringView.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// The checks of the trace shrinker, shared by the tests of both suites: each returns what did not hold, or nothing.
// Most traces here are made of numbers, with predicates whose shortest failing traces are known.
// What a check says about a result it establishes by calling the predicate itself, not from the statistics the shrinker returns.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::TraceShrinkChecks
{

using namespace UE::Mass::ModelTests::TraceShrink;

using FTrace = TArray<int32>;
using FTraceView = TConstArrayView<int32>;
using FNumberShrinkResult = TTraceShrinkResult<int32>;

/** More evaluations than any shrink here needs. */
constexpr int32 AmpleBudget = 1000000;

/** Keeps the first expectation that did not hold. */
struct FExpectations
{
	void Expect(const bool bHolds, const FStringView What)
	{
		if (!bHolds && Failure.IsEmpty())
		{
			Failure = FString(What);
		}
	}

	FString Failure;
};

/** @return the trace whose step at each index is that index. */
inline FTrace MakeCountingTrace(const int32 NumSteps)
{
	FTrace Trace;
	Trace.Reserve(NumSteps);
	for (int32 Index = 0; Index < NumSteps; ++Index)
	{
		Trace.Add(Index);
	}
	return Trace;
}

/** @return whether removing steps of Trace can leave Needle. */
inline bool HasSubsequence(const FTraceView Trace, const FTraceView Needle)
{
	int32 NumMatched = 0;
	for (const int32 Step : Trace)
	{
		NumMatched += (NumMatched < Needle.Num() && Step == Needle[NumMatched]) ? 1 : 0;
	}
	return NumMatched == Needle.Num();
}

inline bool AreSame(const FTraceView A, const FTraceView B)
{
	bool bSame = A.Num() == B.Num();
	for (int32 Index = 0; bSame && Index < A.Num(); ++Index)
	{
		bSame = A[Index] == B[Index];
	}
	return bSame;
}

inline FString DescribeNumbers(const FTraceView Trace)
{
	FString Text = TEXT("[");
	for (int32 Index = 0; Index < Trace.Num(); ++Index)
	{
		Text += FString::Printf(TEXT("%s%d"), Index > 0 ? TEXT(", ") : TEXT(""), Trace[Index]);
	}
	return Text + TEXT("]");
}

/** @return nothing when Trace fails and no trace made by removing one of its steps does, otherwise which of the two does not hold. */
inline FString DescribeWhyNotOneMinimal(const FTraceView Trace, const TFunctionRef<bool(FTraceView)> Fails)
{
	if (!Fails(Trace))
	{
		return FString::Printf(TEXT("%s does not fail"), *DescribeNumbers(Trace));
	}
	for (int32 Removed = 0; Removed < Trace.Num(); ++Removed)
	{
		FTrace Shorter(Trace);
		Shorter.RemoveAt(Removed);
		if (Fails(Shorter))
		{
			return FString::Printf(TEXT("%s still fails without its step %d"), *DescribeNumbers(Trace), Removed);
		}
	}
	return FString();
}

/** @return nothing when the indices of Result are ascending and name, in Trace, the steps of Result. */
inline FString DescribeWhyNotOfTrace(const FNumberShrinkResult& Result, const FTraceView Trace)
{
	if (Result.OriginalIndices.Num() != Result.Steps.Num() || Result.Stats.NumInputSteps != Trace.Num())
	{
		return FString::Printf(TEXT("%d indices for %d steps, %d input steps for a trace of %d"), Result.OriginalIndices.Num(), Result.Steps.Num()
			, Result.Stats.NumInputSteps, Trace.Num());
	}
	for (int32 Index = 0; Index < Result.Steps.Num(); ++Index)
	{
		const int32 Original = Result.OriginalIndices[Index];
		if (!Trace.IsValidIndex(Original) || (Index > 0 && Result.OriginalIndices[Index - 1] >= Original) || Trace[Original] != Result.Steps[Index])
		{
			return FString::Printf(TEXT("step %d of the result is not the step of the input at index %d, or the indices do not ascend"), Index
				, Original);
		}
	}
	return FString();
}

/** Expects a shrink that ran to its end and kept exactly the steps Expected. */
inline void ExpectShrunkTo(FExpectations& Expectations, const FNumberShrinkResult& Result, const FTraceView Trace, const FTraceView Expected)
{
	Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal, TEXT("the shrink did not report a 1-minimal result"));
	Expectations.Expect(AreSame(Result.Steps, Expected)
		, FString::Printf(TEXT("expected %s, got %s"), *DescribeNumbers(Expected), *DescribeNumbers(Result.Steps)));
	Expectations.Expect(DescribeWhyNotOfTrace(Result, Trace).IsEmpty(), DescribeWhyNotOfTrace(Result, Trace));
}

//-----------------------------------------------------------------------------
// Known answers
//-----------------------------------------------------------------------------
inline FString CheckSingleCulprit()
{
	const FTrace Trace = MakeCountingTrace(400);
	const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, [](const FTraceView Steps) { return Steps.Contains(137); }, AmpleBudget);

	FExpectations Expectations;
	const int32 Expected[] = { 137 };
	ExpectShrunkTo(Expectations, Result, Trace, Expected);
	Expectations.Expect(Result.OriginalIndices == FTrace({ 137 }), TEXT("the step kept is not reported as step 137 of the input"));
	// two for the whole and the empty trace, two per halving, and the single steps of the last few
	Expectations.Expect(Result.Stats.NumEvaluations <= 32
		, FString::Printf(TEXT("%d evaluations to find one step among 400, expected 32 at most"), Result.Stats.NumEvaluations));
	return Expectations.Failure;
}

inline FString CheckTwoStepsFarApart()
{
	const FTrace Trace = MakeCountingTrace(400);
	const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace
		, [](const FTraceView Steps) { return Steps.Contains(3) && Steps.Contains(391); }, AmpleBudget);

	FExpectations Expectations;
	const int32 Expected[] = { 3, 391 };
	ExpectShrunkTo(Expectations, Result, Trace, Expected);
	Expectations.Expect(Result.Stats.NumEvaluations < Trace.Num()
		, FString::Printf(TEXT("%d evaluations, expected fewer than one per step of the input"), Result.Stats.NumEvaluations));
	return Expectations.Failure;
}

inline FString CheckOrderDependentPair()
{
	// every 2 comes before every 7 but the last 2, so only a 7 followed by that 2 fails
	constexpr int32 IndexOfLateTwo = 350;
	constexpr int32 IndexOfFirstSeven = 100;
	FTrace Trace;
	for (int32 Index = 0; Index < 400; ++Index)
	{
		Trace.Add((Index < IndexOfFirstSeven || Index == IndexOfLateTwo) ? 2 : 7);
	}
	const int32 Needle[] = { 7, 2 };
	const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, [&Needle](const FTraceView Steps) { return HasSubsequence(Steps, Needle); }
		, AmpleBudget);

	FExpectations Expectations;
	ExpectShrunkTo(Expectations, Result, Trace, Needle);
	Expectations.Expect(Result.OriginalIndices.Num() == 2 && Result.OriginalIndices[0] >= IndexOfFirstSeven
		&& Result.OriginalIndices[0] < IndexOfLateTwo && Result.OriginalIndices[1] == IndexOfLateTwo
		, TEXT("the steps kept are not a 7 of the input followed by its last 2"));
	return Expectations.Failure;
}

inline FString CheckKOfN()
{
	constexpr int32 NumNeeded = 5;
	auto Fails = [](const FTraceView Steps)
	{
		int32 NumMarked = 0;
		for (const int32 Step : Steps)
		{
			NumMarked += (Step % 10 == 0) ? 1 : 0;
		}
		return NumMarked >= NumNeeded;
	};
	const FTrace Trace = MakeCountingTrace(400);
	const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);

	FExpectations Expectations;
	Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal, TEXT("the shrink did not report a 1-minimal result"));
	Expectations.Expect(Result.Steps.Num() == NumNeeded
		, FString::Printf(TEXT("expected %d of the 40 marked steps, got %s"), NumNeeded, *DescribeNumbers(Result.Steps)));
	for (const int32 Step : Result.Steps)
	{
		Expectations.Expect(Step % 10 == 0, FString::Printf(TEXT("step %d is kept and is not a marked one"), Step));
	}
	Expectations.Expect(DescribeWhyNotOfTrace(Result, Trace).IsEmpty(), DescribeWhyNotOfTrace(Result, Trace));
	return Expectations.Failure;
}

inline FString CheckDegenerateInputs()
{
	FExpectations Expectations;
	const FTrace Trace = MakeCountingTrace(3);
	const FTrace NoSteps;
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, [](const FTraceView) { return false; }, AmpleBudget);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::InputDoesNotFail && Result.Steps == Trace && Result.Stats.NumEvaluations == 1
			, TEXT("a trace that does not fail is not returned as given, after one evaluation, as not failing"));
	}
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, [](const FTraceView) { return true; }, AmpleBudget);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal && Result.Steps.IsEmpty() && Result.OriginalIndices.IsEmpty()
			&& Result.Stats.NumEvaluations == 2, TEXT("a failure that needs no step is not shrunk to the empty trace in two evaluations"));
	}
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(NoSteps, [](const FTraceView) { return true; }, AmpleBudget);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal && Result.Steps.IsEmpty() && Result.Stats.NumEvaluations == 1
			, TEXT("an empty trace that fails is not reported 1-minimal after one evaluation"));
	}
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(NoSteps, [](const FTraceView) { return false; }, AmpleBudget);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::InputDoesNotFail && Result.Steps.IsEmpty()
			, TEXT("an empty trace that does not fail is not reported as not failing"));
	}
	{
		const FTrace OneStep({ 42 });
		const FNumberShrinkResult Result = ShrinkTrace<int32>(OneStep, [](const FTraceView Steps) { return Steps.Num() == 1; }, AmpleBudget);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal && Result.Steps == OneStep && Result.Stats.NumEvaluations == 2
			, TEXT("a trace of one needed step is not kept, as 1-minimal, after evaluating it and the empty trace"));
	}
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// 1-minimality, checked by evaluating every removal
//-----------------------------------------------------------------------------
/**
 * Random predicates over traces of 1 to 10 distinct steps: a table says, for every set of steps, whether it fails.
 * Nothing makes such a predicate monotone: a set can pass while one of its subsets fails.
 */
inline FString CheckOneMinimalAgainstEveryRemoval()
{
	FExpectations Expectations;
	int32 NumResultsBySize[4] = {};
	int32 NumNotMonotone = 0;

	for (int32 Seed = 1; Seed <= 400 && Expectations.Failure.IsEmpty(); ++Seed)
	{
		FRandomStream RandomStream(Seed);
		const int32 NumSteps = RandomStream.RandRange(1, 10);
		const int32 NumSets = 1 << NumSteps;
		// a low share of failing sets leaves long results, a high one short results
		const int32 PercentFailing = RandomStream.RandRange(5, 60);
		TArray<bool> FailsBySet;
		FailsBySet.Reserve(NumSets);
		for (int32 Set = 0; Set < NumSets; ++Set)
		{
			FailsBySet.Add(RandomStream.RandRange(0, 99) < PercentFailing);
		}
		FailsBySet[NumSets - 1] = true;

		auto Fails = [&FailsBySet](const FTraceView Steps)
		{
			int32 Set = 0;
			for (const int32 Step : Steps)
			{
				Set |= 1 << Step;
			}
			return FailsBySet[Set];
		};
		const FTrace Trace = MakeCountingTrace(NumSteps);
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);

		const FString Where = FString::Printf(TEXT("seed %d: "), Seed);
		Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal, Where + TEXT("the shrink did not report a 1-minimal result"));
		Expectations.Expect(DescribeWhyNotOneMinimal(Result.Steps, Fails).IsEmpty(), Where + DescribeWhyNotOneMinimal(Result.Steps, Fails));
		Expectations.Expect(DescribeWhyNotOfTrace(Result, Trace).IsEmpty(), Where + DescribeWhyNotOfTrace(Result, Trace));

		++NumResultsBySize[FMath::Min(Result.Steps.Num(), 3)];
		// a monotone predicate fails on every trace that holds a failing one: count the results that have a passing trace holding them
		int32 ResultSet = 0;
		for (const int32 Step : Result.Steps)
		{
			ResultSet |= 1 << Step;
		}
		bool bPassingSetHoldsResult = false;
		for (int32 Set = 0; Set < NumSets; ++Set)
		{
			bPassingSetHoldsResult |= (Set & ResultSet) == ResultSet && !FailsBySet[Set];
		}
		NumNotMonotone += bPassingSetHoldsResult ? 1 : 0;
	}

	Expectations.Expect(NumResultsBySize[0] >= 10 && NumResultsBySize[1] >= 10 && NumResultsBySize[2] >= 10 && NumResultsBySize[3] >= 10
		, FString::Printf(TEXT("expected 10 results or more of each of 0, 1, 2 and 3 or more steps, got %d, %d, %d, %d"), NumResultsBySize[0]
			, NumResultsBySize[1], NumResultsBySize[2], NumResultsBySize[3]));
	Expectations.Expect(NumNotMonotone >= 10
		, FString::Printf(TEXT("expected 10 results or more held by a trace that passes, got %d"), NumNotMonotone));
	return Expectations.Failure;
}

/**
 * A failure that needs three steps, and either no other step or five more.
 * The shortest failing trace is the three steps.
 * Every trace of four to seven steps passes, so removing one step at a time cannot get from eight steps to three:
 * the result is 1-minimal and is not the shortest failing trace.
 */
inline FString CheckNonMonotonePredicate()
{
	const int32 Shortest[] = { 10, 200, 300 };
	auto Fails = [&Shortest](const FTraceView Steps)
	{
		return HasSubsequence(Steps, Shortest) && (Steps.Num() == 3 || Steps.Num() >= 8);
	};
	const FTrace Trace = MakeCountingTrace(400);
	const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);

	FExpectations Expectations;
	Expectations.Expect(Fails(Shortest), TEXT("the three steps do not fail on their own"));
	Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal, TEXT("the shrink did not report a 1-minimal result"));
	Expectations.Expect(DescribeWhyNotOneMinimal(Result.Steps, Fails).IsEmpty(), DescribeWhyNotOneMinimal(Result.Steps, Fails));
	Expectations.Expect(Result.Steps.Num() > 3
		, FString::Printf(TEXT("%d steps are kept, expected more than the 3 of the shortest failing trace"), Result.Steps.Num()));
	Expectations.Expect(DescribeWhyNotOfTrace(Result, Trace).IsEmpty(), DescribeWhyNotOfTrace(Result, Trace));
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// Property: a failure that is "the trace contains this subsequence" shrinks to that subsequence
//-----------------------------------------------------------------------------
inline FString CheckShrinksToTheSubsequence()
{
	FExpectations Expectations;
	int32 NumNotContained = 0;
	int32 NumContainedOfSeveralSteps = 0;
	int32 NumEmptyNeedles = 0;

	for (int32 Seed = 1; Seed <= 300 && Expectations.Failure.IsEmpty(); ++Seed)
	{
		FRandomStream RandomStream(Seed);
		const FString Where = FString::Printf(TEXT("seed %d: "), Seed);

		// distinct steps: the needle is a random choice of up to six of them, possibly none
		{
			const FTrace Trace = MakeCountingTrace(RandomStream.RandRange(1, 120));
			FTrace Needle;
			const int32 NumWanted = RandomStream.RandRange(0, FMath::Min(6, Trace.Num()));
			for (int32 Index = 0; Index < Trace.Num(); ++Index)
			{
				// takes each step with the chance that leaves exactly NumWanted taken at the end
				if (RandomStream.RandRange(0, Trace.Num() - Index - 1) < NumWanted - Needle.Num())
				{
					Needle.Add(Trace[Index]);
				}
			}
			NumEmptyNeedles += Needle.IsEmpty() ? 1 : 0;
			const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace
				, [&Needle](const FTraceView Steps) { return HasSubsequence(Steps, Needle); }, AmpleBudget);
			ExpectShrunkTo(Expectations, Result, Trace, Needle);
			Expectations.Expect(Result.OriginalIndices == Needle, Where + TEXT("the steps kept are not reported at their indices in the input"));
		}

		// five values repeated all over the trace: the needle can be matched in many places, or in none
		{
			FTrace Trace;
			const int32 NumSteps = RandomStream.RandRange(1, 80);
			for (int32 Index = 0; Index < NumSteps; ++Index)
			{
				Trace.Add(RandomStream.RandRange(0, 4));
			}
			FTrace Needle;
			const int32 NumNeedleSteps = RandomStream.RandRange(1, 8);
			for (int32 Index = 0; Index < NumNeedleSteps; ++Index)
			{
				Needle.Add(RandomStream.RandRange(0, 4));
			}
			const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace
				, [&Needle](const FTraceView Steps) { return HasSubsequence(Steps, Needle); }, AmpleBudget);
			if (HasSubsequence(Trace, Needle))
			{
				NumContainedOfSeveralSteps += Needle.Num() > 1 ? 1 : 0;
				ExpectShrunkTo(Expectations, Result, Trace, Needle);
			}
			else
			{
				++NumNotContained;
				Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::InputDoesNotFail && Result.Steps == Trace
					, Where + TEXT("a trace without the subsequence is not returned as given, as not failing"));
			}
		}
		if (!Expectations.Failure.IsEmpty() && !Expectations.Failure.StartsWith(TEXT("seed")))
		{
			Expectations.Failure = Where + Expectations.Failure;
		}
	}

	Expectations.Expect(NumNotContained >= 20 && NumContainedOfSeveralSteps >= 100 && NumEmptyNeedles >= 5
		, FString::Printf(TEXT("expected 20 traces or more without the subsequence, 100 or more with one of several steps and 5 or more empty")
			TEXT(" subsequences, got %d, %d and %d"), NumNotContained, NumContainedOfSeveralSteps, NumEmptyNeedles));
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// Budget and determinism
//-----------------------------------------------------------------------------
/** Runs the same shrink under every budget from none to more than it needs. */
inline FString CheckBudget()
{
	const FTrace Trace = MakeCountingTrace(400);
	int32 NumCalls = 0;
	auto FailsUncounted = [](const FTraceView Steps) { return Steps.Contains(3) && Steps.Contains(391); };
	auto Fails = [&NumCalls, &FailsUncounted](const FTraceView Steps)
	{
		++NumCalls;
		return FailsUncounted(Steps);
	};

	const FNumberShrinkResult Unbounded = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);
	const int32 NumNeeded = Unbounded.Stats.NumEvaluations;

	FExpectations Expectations;
	Expectations.Expect(NumNeeded == NumCalls && NumNeeded > 10 && Unbounded.Stats.Outcome == EShrinkOutcome::OneMinimal
		, TEXT("the shrink without a budget to speak of did not end 1-minimal, or does not report the calls it made"));

	int32 NumStepsUnderSmallerBudget = Trace.Num();
	for (int32 Budget = -1; Budget <= NumNeeded + 1 && Expectations.Failure.IsEmpty(); ++Budget)
	{
		NumCalls = 0;
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, Budget);
		const FString Where = FString::Printf(TEXT("budget %d of the %d needed: "), Budget, NumNeeded);

		Expectations.Expect(Result.Stats.NumEvaluations == NumCalls && NumCalls == FMath::Clamp(Budget, 0, NumNeeded)
			, Where + FString::Printf(TEXT("%d calls reported, %d made"), Result.Stats.NumEvaluations, NumCalls));
		Expectations.Expect((Result.Stats.Outcome == EShrinkOutcome::OneMinimal) == (Budget >= NumNeeded)
			&& (Result.Stats.Outcome == EShrinkOutcome::BudgetExhausted) == (Budget < NumNeeded)
			, Where + TEXT("the outcome does not say whether the budget ran out"));
		Expectations.Expect(FailsUncounted(Result.Steps), Where + TEXT("the result does not fail"));
		Expectations.Expect(Result.Steps.Num() <= NumStepsUnderSmallerBudget, Where + TEXT("the result is longer than under a smaller budget"));
		Expectations.Expect(Budget < NumNeeded || Result.Steps == Unbounded.Steps, Where + TEXT("the result is not the one of the full shrink"));
		Expectations.Expect(DescribeWhyNotOfTrace(Result, Trace).IsEmpty(), Where + DescribeWhyNotOfTrace(Result, Trace));
		NumStepsUnderSmallerBudget = Result.Steps.Num();
	}
	return Expectations.Failure;
}

/** The same input and predicate give the same candidates in the same order, and so the same result. */
inline FString CheckDeterminism()
{
	const FTrace Trace = MakeCountingTrace(200);
	FTrace Evaluated[2];
	FNumberShrinkResult Results[2];
	for (int32 Run = 0; Run < 2; ++Run)
	{
		FTrace& Log = Evaluated[Run];
		// needs three steps of each third of the trace, so that many removals depend on earlier ones
		auto Fails = [&Log](const FTraceView Steps)
		{
			Log.Append(Steps);
			Log.Add(INDEX_NONE);
			int32 NumPerThird[3] = {};
			for (const int32 Step : Steps)
			{
				NumPerThird[Step * 3 / 200] += (Step % 7 == 0) ? 1 : 0;
			}
			return NumPerThird[0] >= 3 && NumPerThird[1] >= 3 && NumPerThird[2] >= 3;
		};
		Results[Run] = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);
	}

	FExpectations Expectations;
	Expectations.Expect(Results[0].Stats.Outcome == EShrinkOutcome::OneMinimal && Results[0].Steps.Num() == 9
		, FString::Printf(TEXT("expected 9 steps, 3 of each third, got %s"), *DescribeNumbers(Results[0].Steps)));
	Expectations.Expect(Evaluated[0] == Evaluated[1], TEXT("the two runs did not evaluate the same candidates in the same order"));
	Expectations.Expect(Results[0].Steps == Results[1].Steps && Results[0].OriginalIndices == Results[1].OriginalIndices
		&& Results[0].Stats.NumEvaluations == Results[1].Stats.NumEvaluations && Results[0].Stats.Outcome == Results[1].Stats.Outcome
		, TEXT("the two runs did not return the same result"));
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// Step simplification
//-----------------------------------------------------------------------------
/** The candidates of a number: 0, its half, and the number below it, as far as they are smaller than it and differ. */
inline bool MakeSmallerNumber(const int32& Step, const int32 CandidateIndex, int32& OutCandidate)
{
	const int32 Candidates[] = { 0, Step / 2, Step - 1 };
	const bool bIsCandidate[] = { Step > 0, Step / 2 > 0, Step - 1 > Step / 2 };
	int32 NumToSkip = CandidateIndex;
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Candidates); ++Index)
	{
		if (bIsCandidate[Index] && NumToSkip-- == 0)
		{
			OutCandidate = Candidates[Index];
			return true;
		}
	}
	return false;
}

/** @return nothing when Trace fails and replacing any one step by any of its candidates gives a trace that does not. */
inline FString DescribeWhyNotSimplest(const FTraceView Trace, const TFunctionRef<bool(FTraceView)> Fails)
{
	if (!Fails(Trace))
	{
		return FString::Printf(TEXT("%s does not fail"), *DescribeNumbers(Trace));
	}
	for (int32 StepIndex = 0; StepIndex < Trace.Num(); ++StepIndex)
	{
		FTrace Simpler(Trace);
		for (int32 CandidateIndex = 0; MakeSmallerNumber(Trace[StepIndex], CandidateIndex, Simpler[StepIndex]); ++CandidateIndex)
		{
			if (Fails(Simpler))
			{
				return FString::Printf(TEXT("%s still fails with %d as its step %d"), *DescribeNumbers(Trace), Simpler[StepIndex], StepIndex);
			}
		}
	}
	return FString();
}

inline FString CheckStepSimplification()
{
	FExpectations Expectations;
	int32 NumCalls = 0;

	// steps that fail on their own: each ends as the smallest number that still does what it did
	{
		auto FailsUncounted = [](const FTraceView Steps)
		{
			return Steps.ContainsByPredicate([](const int32 Step) { return Step >= 7; });
		};
		auto Fails = [&NumCalls, &FailsUncounted](const FTraceView Steps)
		{
			++NumCalls;
			return FailsUncounted(Steps);
		};
		FTrace Trace({ 9, 20, 3 });
		const FTraceSimplifyStats Stats = SimplifyTraceSteps<int32>(Trace, &MakeSmallerNumber, Fails, AmpleBudget);
		Expectations.Expect(Trace == FTrace({ 0, 7, 0 }), FString::Printf(TEXT("expected [0, 7, 0], got %s"), *DescribeNumbers(Trace)));
		// 9 to 0, 20 to 10, 9, 8 and 7, 3 to 0
		Expectations.Expect(Stats.NumReplacements == 6 && !Stats.bBudgetExhausted && Stats.NumEvaluations == NumCalls
			, FString::Printf(TEXT("expected 6 replacements, no budget stop and %d evaluations, got %d, %d and %d"), NumCalls
				, Stats.NumReplacements, Stats.bBudgetExhausted, Stats.NumEvaluations));
		Expectations.Expect(DescribeWhyNotSimplest(Trace, FailsUncounted).IsEmpty(), DescribeWhyNotSimplest(Trace, FailsUncounted));

		// the same under a budget that ends it early
		NumCalls = 0;
		FTrace CutShort({ 9, 20, 3 });
		const FTraceSimplifyStats CutShortStats = SimplifyTraceSteps<int32>(CutShort, &MakeSmallerNumber, Fails, 3);
		Expectations.Expect(CutShortStats.bBudgetExhausted && CutShortStats.NumEvaluations == 3 && NumCalls == 3
			, TEXT("a budget of 3 evaluations is not reported as used up after 3 calls"));
		Expectations.Expect(FailsUncounted(CutShort) && CutShort.Num() == 3, TEXT("the trace left by a budget stop does not fail"));
	}

	// steps that fail together: what one step can give up depends on what the others kept
	{
		auto Fails = [](const FTraceView Steps)
		{
			int32 Sum = 0;
			for (const int32 Step : Steps)
			{
				Sum += Step;
			}
			return Sum >= 10;
		};
		FTrace Trace({ 9, 20, 3 });
		const FTraceSimplifyStats Stats = SimplifyTraceSteps<int32>(Trace, &MakeSmallerNumber, Fails, AmpleBudget);
		Expectations.Expect(!Stats.bBudgetExhausted && Trace.Num() == 3 && Trace[0] + Trace[1] + Trace[2] == 10
			, FString::Printf(TEXT("expected three steps that add up to 10, got %s"), *DescribeNumbers(Trace)));
		Expectations.Expect(DescribeWhyNotSimplest(Trace, Fails).IsEmpty(), DescribeWhyNotSimplest(Trace, Fails));
	}
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// What a failure message gets
//-----------------------------------------------------------------------------
inline FString CheckDescribeTrace()
{
	FExpectations Expectations;
	auto DescribeStep = [](const int32& Step) { return FString::FromInt(Step); };
	auto Fails = [](const FTraceView Steps) { return Steps.Contains(137); };
	const FTrace Trace = MakeCountingTrace(400);
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, AmpleBudget);
		const FString Text = DescribeTrace<int32>(Result, DescribeStep);
		Expectations.Expect(Text == FString::Printf(TEXT("shrunk 400 steps to 1 in %d evaluations (1-minimal)\n  step 137: 137")
			, Result.Stats.NumEvaluations), Text);
		// no step line fits: the one step is counted, not printed
		const FString TextWithoutSteps = DescribeTrace<int32>(Result, DescribeStep, -5);
		Expectations.Expect(TextWithoutSteps == FString::Printf(TEXT("shrunk 400 steps to 1 in %d evaluations (1-minimal)\n  and 1 more steps")
			, Result.Stats.NumEvaluations), TextWithoutSteps);
	}
	{
		// one evaluation is the whole trace, so all of it is left
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, 1);
		const FString Text = DescribeTrace<int32>(Result, DescribeStep, 2);
		Expectations.Expect(Text == TEXT("budget exhausted after 1 evaluations, 400 of 400 steps are left and more may be removable")
			TEXT("\n  step 0: 0\n  step 1: 1\n  and 398 more steps"), Text);
	}
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, Fails, 0);
		const FString Text = DescribeTrace<int32>(Result, DescribeStep);
		Expectations.Expect(Text == TEXT("the 400 steps were not evaluated, the budget allows no evaluation"), Text);
	}
	{
		const FNumberShrinkResult Result = ShrinkTrace<int32>(Trace, [](const FTraceView) { return false; }, AmpleBudget);
		const FString Text = DescribeTrace<int32>(Result, DescribeStep);
		Expectations.Expect(Text == TEXT("the 400 steps do not fail, nothing to shrink"), Text);
	}
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// End to end: a toy model, an implementation with a defect, a run that fails near its end because of steps near its start,
// and what is left of it
//-----------------------------------------------------------------------------
namespace Toy
{

enum class EOp : uint8
{
	Add,
	Double,
	Reset,
	Save,
	Restore,
};

struct FStep
{
	EOp Op = EOp::Reset;
	/** EOp::Add: the number added. */
	uint32 Amount = 0;
};

/** The rules: a number that starts at 0, with arithmetic that wraps, and one saved copy of it. */
struct FModel
{
	void Apply(const FStep& Step)
	{
		switch (Step.Op)
		{
		case EOp::Add:
			Value += Step.Amount;
			break;
		case EOp::Double:
			Value *= 2;
			break;
		case EOp::Reset:
			Value = 0;
			break;
		case EOp::Save:
			Saved = Value;
			break;
		default:
			Value = Saved;
			break;
		}
	}

	uint32 Value = 0;
	uint32 Saved = 0;
};

/**
 * The implementation: it puts a doubling off until the next step that needs the number.
 * The defect: saving is not such a step, it copies the number without the doubling that is due.
 * Nothing shows until the copy is restored.
 */
struct FLazyCounter
{
	void Apply(const FStep& Step)
	{
		switch (Step.Op)
		{
		case EOp::Add:
			Value = Read() + Step.Amount;
			bDoublingDue = false;
			break;
		case EOp::Double:
			Value = Read();
			bDoublingDue = true;
			break;
		case EOp::Reset:
			Value = 0;
			bDoublingDue = false;
			break;
		case EOp::Save:
			Saved = Value;
			break;
		default:
			Value = Saved;
			bDoublingDue = false;
			break;
		}
	}

	uint32 Read() const
	{
		return bDoublingDue ? Value * 2 : Value;
	}

	uint32 Value = 0;
	uint32 Saved = 0;
	bool bDoublingDue = false;
};

/** @return the index of the first of Steps after which the implementation and the model, both started afresh, disagree; INDEX_NONE if none. */
inline int32 FindFirstDisagreement(const TConstArrayView<FStep> Steps)
{
	FModel Model;
	FLazyCounter Counter;
	for (int32 Index = 0; Index < Steps.Num(); ++Index)
	{
		Model.Apply(Steps[Index]);
		Counter.Apply(Steps[Index]);
		if (Counter.Read() != Model.Value)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

inline bool Disagree(const TConstArrayView<FStep> Steps)
{
	return FindFirstDisagreement(Steps) != INDEX_NONE;
}

inline FString DescribeStep(const FStep& Step)
{
	switch (Step.Op)
	{
	case EOp::Add:
		return FString::Printf(TEXT("add %u"), Step.Amount);
	case EOp::Double:
		return TEXT("double");
	case EOp::Reset:
		return TEXT("reset");
	case EOp::Save:
		return TEXT("save");
	default:
		return TEXT("restore");
	}
}

/** The candidate of an addition of more than 1 is the addition of 1; the other steps have none. */
inline bool MakeSimplerStep(const FStep& Step, const int32 CandidateIndex, FStep& OutCandidate)
{
	if (Step.Op != EOp::Add || Step.Amount <= 1 || CandidateIndex > 0)
	{
		return false;
	}
	OutCandidate = Step;
	OutCandidate.Amount = 1;
	return true;
}

} // namespace Toy

/**
 * A run of 400 steps: random additions of 2 to 9, doublings and resets, none of which the implementation gets wrong,
 * with a reset, an addition, a doubling and a save put at steps 19 to 22 and a restore at step 385.
 * The 362 steps between the save and the restore all change the number, and none of them matters.
 */
inline FString CheckToyModelEndToEnd()
{
	constexpr int32 NumSteps = 400;
	constexpr int32 IndexOfSave = 22;
	constexpr int32 IndexOfRestore = 385;
	FRandomStream RandomStream(1337);
	TArray<Toy::FStep> Trace;
	for (int32 Index = 0; Index < NumSteps; ++Index)
	{
		Toy::FStep Step;
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (Roll < 50)
		{
			Step.Op = Toy::EOp::Add;
			Step.Amount = static_cast<uint32>(RandomStream.RandRange(2, 9));
		}
		else if (Roll < 85)
		{
			Step.Op = Toy::EOp::Double;
		}
		Trace.Add(Step);
	}
	Trace[IndexOfSave - 3] = Toy::FStep{ Toy::EOp::Reset, 0 };
	Trace[IndexOfSave - 2] = Toy::FStep{ Toy::EOp::Add, 7 };
	Trace[IndexOfSave - 1] = Toy::FStep{ Toy::EOp::Double, 0 };
	Trace[IndexOfSave] = Toy::FStep{ Toy::EOp::Save, 0 };
	Trace[IndexOfRestore] = Toy::FStep{ Toy::EOp::Restore, 0 };

	FExpectations Expectations;
	Expectations.Expect(Toy::FindFirstDisagreement(Trace) == IndexOfRestore
		, FString::Printf(TEXT("expected the run to fail first at step %d, got %d"), IndexOfRestore, Toy::FindFirstDisagreement(Trace)));

	TTraceShrinkResult<Toy::FStep> Result = ShrinkTrace<Toy::FStep>(Trace, &Toy::Disagree, AmpleBudget);
	Expectations.Expect(Result.Stats.Outcome == EShrinkOutcome::OneMinimal, TEXT("the shrink did not end 1-minimal"));
	Expectations.Expect(Result.Steps.Num() == 4 && Result.Steps[0].Op == Toy::EOp::Add && Result.Steps[1].Op == Toy::EOp::Double
		&& Result.Steps[2].Op == Toy::EOp::Save && Result.Steps[3].Op == Toy::EOp::Restore
		, FString::Printf(TEXT("expected an addition, a doubling, the save and the restore to be left, got %d steps"), Result.Steps.Num()));
	if (!Expectations.Failure.IsEmpty())
	{
		return Expectations.Failure;
	}
	// the first three steps kept are in the first tenth of the run and the last one in its last tenth
	Expectations.Expect(Result.OriginalIndices[0] < Result.OriginalIndices[1] && Result.OriginalIndices[1] < IndexOfSave
		&& Result.OriginalIndices[2] == IndexOfSave && Result.OriginalIndices[3] == IndexOfRestore
		, FString::Printf(TEXT("expected steps before step %d, then steps %d and %d, got %d, %d, %d and %d"), IndexOfSave, IndexOfSave, IndexOfRestore
			, Result.OriginalIndices[0], Result.OriginalIndices[1], Result.OriginalIndices[2], Result.OriginalIndices[3]));
	Expectations.Expect(Result.Stats.NumEvaluations < NumSteps
		, FString::Printf(TEXT("%d evaluations, expected fewer than one per step of the run"), Result.Stats.NumEvaluations));

	const FTraceSimplifyStats SimplifyStats = SimplifyTraceSteps<Toy::FStep>(Result.Steps, &Toy::MakeSimplerStep, &Toy::Disagree, AmpleBudget);
	Expectations.Expect(SimplifyStats.NumReplacements == 1 && !SimplifyStats.bBudgetExhausted
		, FString::Printf(TEXT("expected the addition to be replaced once, got %d replacements"), SimplifyStats.NumReplacements));

	const FString Text = DescribeTrace<Toy::FStep>(Result, &Toy::DescribeStep);
	const FString Expected = FString::Printf(TEXT("shrunk 400 steps to 4 in %d evaluations (1-minimal)\n  step %d: add 1\n  step %d: double")
		TEXT("\n  step 22: save\n  step 385: restore"), Result.Stats.NumEvaluations, Result.OriginalIndices[0], Result.OriginalIndices[1]);
	Expectations.Expect(Text == Expected, FString::Printf(TEXT("expected the trace to read\n%s\ngot\n%s"), *Expected, *Text));
	return Expectations.Failure;
}

//-----------------------------------------------------------------------------
// The table the tests of both suites run
//-----------------------------------------------------------------------------
struct FTraceShrinkCheck
{
	/** Completes "The trace shrinker ...". */
	const TCHAR* Description;
	/** @return what did not hold, or nothing. */
	FString (*Run)();
};

inline const FTraceShrinkCheck TraceShrinkChecks[] = {
	{ TEXT("finds the one step of 400 that fails, in a few dozen evaluations"), &CheckSingleCulprit },
	{ TEXT("finds two steps that fail together, 388 steps apart"), &CheckTwoStepsFarApart },
	{ TEXT("keeps a pair that fails in one order only, in that order"), &CheckOrderDependentPair },
	{ TEXT("keeps exactly 5 of 40 steps where any 5 of them fail"), &CheckKOfN },
	{ TEXT("handles traces that do not fail, fail without a step, or are empty"), &CheckDegenerateInputs },
	{ TEXT("returns 1-minimal traces for random predicates, checked by evaluating every removal"), &CheckOneMinimalAgainstEveryRemoval },
	{ TEXT("returns a 1-minimal trace that is not the shortest failing one where every trace between the two passes"), &CheckNonMonotonePredicate },
	{ TEXT("shrinks a trace that contains a subsequence to that subsequence"), &CheckShrinksToTheSubsequence },
	{ TEXT("stops at its budget, says so, and returns a failing trace"), &CheckBudget },
	{ TEXT("evaluates the same candidates and returns the same result when run again"), &CheckDeterminism },
	{ TEXT("simplifies steps as far as the trace keeps failing"), &CheckStepSimplification },
	{ TEXT("prints what each outcome is, and a bounded number of steps"), &CheckDescribeTrace },
	{ TEXT("shrinks a 400 step run of a toy model that fails at step 385 to the 4 steps that matter and prints them"), &CheckToyModelEndToEnd },
};

} // namespace UE::Mass::ModelTests::TraceShrinkChecks
