// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after MassQueryExecutionModel.inl.

#pragma once

#include "MassModelTraceShrink.inl"

//-----------------------------------------------------------------------------
// Turns a failing run of the query execution model into a short list of readable steps.
// The run is cut after the step that mismatched, the steps that do not matter are removed, the ones left are replaced by simpler ones,
// and the result is printed one step per line.
// A candidate counts as failing when its mismatch carries the label of the run's mismatch,
// so the trace cannot drift to a mismatch with another label.
// Every claim about the steps kept rests on a run of the same steps mismatching the same way each time it is replayed.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::QueryExecutionModel
{

/** The labels a mismatch can carry, the more specific ones of a comparison before its general one. */
constexpr const TCHAR* MismatchLabels[] = {
	MismatchExtraEntity, MismatchMissingEntity, MismatchVisitCount, MismatchInVisits, MismatchInChunks, MismatchInChunkFragment
	, MismatchInFragmentValues, MismatchInWorldState, MismatchInDeferred, MismatchInCounts, MismatchInMatchingHandles
	, MismatchInCollectionCount, MismatchInLimitedRun, MismatchInDriver };

/** @return the label of the comparison that reported Mismatch, or nullptr when it carries none. */
inline const TCHAR* FindMismatchLabel(const FString& Mismatch)
{
	for (const TCHAR* Label : MismatchLabels)
	{
		if (IsReportedAs(Mismatch, Label))
		{
			return Label;
		}
	}
	return nullptr;
}

/**
 * @param Ids Entity ids, in the order a step lists them.
 * @return every id, in that order, with a run of consecutive ids written as its first and last: [3 7-9 7].
 */
inline FString DescribeIds(const TConstArrayView<int32> Ids)
{
	FString Description = TEXT("[");
	for (int32 Index = 0; Index < Ids.Num(); ++Index)
	{
		int32 LastOfRun = Index;
		while (LastOfRun + 1 < Ids.Num() && Ids[LastOfRun + 1] == Ids[LastOfRun] + 1)
		{
			++LastOfRun;
		}
		Description += Index > 0 ? TEXT(" ") : TEXT("");
		Description += LastOfRun > Index + 1 ? FString::Printf(TEXT("%d-%d"), Ids[Index], Ids[LastOfRun]) : FString::Printf(TEXT("%d"), Ids[Index]);
		Index = LastOfRun > Index + 1 ? LastOfRun : Index;
	}
	return Description + TEXT("]");
}

/** @return the name of the element of that index, or a placeholder for an index no element has. */
inline const TCHAR* GetElementName(const int32 ElementIndex)
{
	return (ElementIndex >= 0 && ElementIndex < NumElements) ? ElementInfos[ElementIndex].Name : TEXT("an unknown element");
}

/**
 * @param Filters The filters of a ConfigureQuery step.
 * @return the filters with the arguments each one reads, each led by a comma; empty for no filter.
 */
inline FString DescribeFilters(const FFilters& Filters)
{
	FString Description;
	switch (Filters.ChunkFilter)
	{
	case EChunkFilter::HasElement:
		Description += FString::Printf(TEXT(", chunk filter: has %s"), GetElementName(Filters.ChunkFilterElement));
		break;
	case EChunkFilter::SharedValue:
		Description += FString::Printf(TEXT(", chunk filter: %s is %d"), GetElementName(Filters.ChunkFilterElement)
			, MakeSharedValue(Filters.ChunkFilterElement, Filters.ChunkFilterValue));
		break;
	case EChunkFilter::RejectAll:
		Description += TEXT(", chunk filter: reject all");
		break;
	default:
		break;
	}
	switch (Filters.EntityFilter)
	{
	case EEntityFilter::Modulo:
		Description += FString::Printf(TEXT(", entity filter: id %% %d != %d"), Filters.EntityFilterDivisor, Filters.EntityFilterRemainder);
		break;
	case EEntityFilter::Blocks:
		Description += FString::Printf(TEXT(", entity filter: id / %d is %s"), Filters.EntityFilterDivisor
			, Filters.EntityFilterRemainder == 0 ? TEXT("even") : TEXT("odd"));
		break;
	case EEntityFilter::RejectAll:
		Description += TEXT(", entity filter: reject all");
		break;
	default:
		break;
	}
	return Description;
}

/**
 * @param InStep A step, as generated or as changed by a shrink.
 * @return one line with every argument the driver reads for a step of that kind, as the driver takes it, and no other argument.
 */
inline FString DescribeStep(const FStep& InStep)
{
	const FStep Step = FQueryExecutionModel::Normalize(InStep);
	const int32 SharedValue = MakeSharedValue(static_cast<int32>(EElement::SharedInt), Step.SharedValueIndex);
	const int32 ConstSharedValue = MakeSharedValue(static_cast<int32>(EElement::ConstSharedInt), Step.ConstSharedValueIndex);
	switch (Step.Kind)
	{
	case EStepKind::CreateEntities:
	{
		FString Description = FString::Printf(TEXT("create %d entities, ids from %d, of %s"), Step.Count, Step.FirstId
			, *DescribeElements(Step.Composition));
		if ((Step.Composition & SharedIntMask) != 0)
		{
			Description += FString::Printf(TEXT(", shared value %d"), SharedValue);
		}
		if ((Step.Composition & ConstSharedIntMask) != 0)
		{
			Description += FString::Printf(TEXT(", const shared value %d"), ConstSharedValue);
		}
		return Description;
	}
	case EStepKind::DestroyEntities:
		return FString::Printf(TEXT("destroy entities %s"), *DescribeIds(Step.Ids));
	case EStepKind::ChangeElement:
	{
		FString Description = FString::Printf(TEXT("%s %s %s entities %s"), Step.bAdd ? TEXT("add") : TEXT("remove")
			, GetElementName(Step.ElementIndex), Step.bAdd ? TEXT("to") : TEXT("from"), *DescribeIds(Step.Ids));
		if (Step.bAdd && Step.ElementIndex == static_cast<int32>(EElement::SharedInt))
		{
			Description += FString::Printf(TEXT(", value %d"), SharedValue);
		}
		if (Step.bAdd && Step.ElementIndex == static_cast<int32>(EElement::ConstSharedInt))
		{
			Description += FString::Printf(TEXT(", value %d"), ConstSharedValue);
		}
		return Description;
	}
	case EStepKind::Compact:
		return TEXT("compact the archetypes");
	case EStepKind::ConfigureQuery:
	{
		FString Requirements;
		for (const FRequirement& Requirement : Step.Requirements)
		{
			const bool bFragment = Requirement.ElementIndex >= 0 && Requirement.ElementIndex < NumElements
				&& ElementInfos[Requirement.ElementIndex].Kind == EElementKind::Fragment;
			const int32 PresenceIndex = static_cast<int32>(Requirement.Presence);
			Requirements += FString::Printf(TEXT("%s%s %s%s"), Requirements.IsEmpty() ? TEXT("") : TEXT(", ")
				, PresenceIndex < NumPresences ? PresenceNames[PresenceIndex] : TEXT("an unknown presence"), GetElementName(Requirement.ElementIndex)
				, (bFragment && Requirement.bReadWrite) ? TEXT(" (write)") : TEXT(""));
		}
		return FString::Printf(TEXT("configure query %d: %s%s"), Step.QueryIndex, *Requirements, *DescribeFilters(Step.Filters));
	}
	case EStepKind::RunQuery:
	{
		const int32 FormIndex = static_cast<int32>(Step.Form);
		FString Description = FString::Printf(TEXT("run query %d, %s"), Step.QueryIndex
			, FormIndex < NumRunForms ? RunFormNames[FormIndex] : TEXT("an unknown form"));
		if (IsCollectionForm(Step.Form))
		{
			Description += FString::Printf(TEXT(", collections of entities %s and of the archetypes of entities %s"), *DescribeIds(Step.Ids)
				, *DescribeIds(Step.WholeArchetypeIds));
		}
		if (Step.Form == ERunForm::Collections)
		{
			Description += !Step.bSingleCollectionForm ? TEXT(", given as a list")
				: Step.bMoveCollection ? TEXT(", given moved as a single one when there is one, as a list otherwise")
				: TEXT(", given copied as a single one when there is one, as a list otherwise");
		}
		if (IsParallelForm(Step.Form) && Step.bAutoBalance)
		{
			Description += TEXT(", auto balanced");
		}
		if (Step.bWrite)
		{
			Description += FString::Printf(TEXT(", writing stamp %d"), Step.WriteStamp);
		}
		if (Step.DeferKind == EDeferKind::Destroy)
		{
			Description += FString::Printf(TEXT(", deferring destroy for ids %% %d == %d"), Step.DeferDivisor, Step.DeferRemainder);
		}
		else if (Step.DeferKind != EDeferKind::None)
		{
			Description += FString::Printf(TEXT(", deferring %s %s for ids %% %d == %d"), Step.DeferKind == EDeferKind::AddTag ? TEXT("add")
				: TEXT("remove"), GetElementName(Step.DeferElementIndex), Step.DeferDivisor, Step.DeferRemainder);
		}
		Description += FString::Printf(TEXT(", context %s, %s buffer"), Step.bContextFlushes ? TEXT("flushes") : TEXT("holds commands")
			, Step.bManagerBuffer ? TEXT("manager's") : TEXT("own"));
		return Description;
	}
	case EStepKind::RunLimited:
		return FString::Printf(TEXT("run query %d %d times, limited to %d entities per call"), Step.QueryIndex, Step.NumCalls, Step.Limit);
	default:
		return TEXT("an unknown step");
	}
}

/**
 * Lists steps that do less than Step, the one that does least first.
 * Each differs from Step by one argument, and has fewer entities, calls, requirements or options than Step.
 * @param Step The step to simplify.
 * @return the candidates, none for a step that cannot do less.
 */
inline TArray<FStep> MakeSimplerSteps(const FStep& Step)
{
	TArray<FStep> Candidates;
	const auto AddShorterLists = [&Candidates, &Step](TArray<int32> FStep::* List, const bool bCanBeEmpty)
	{
		const TArray<int32>& Ids = Step.*List;
		if (Ids.Num() > 0 && bCanBeEmpty)
		{
			(Candidates.Add_GetRef(Step).*List).Reset();
		}
		if (Ids.Num() > 1)
		{
			(Candidates.Add_GetRef(Step).*List).SetNum(1);
			(Candidates.Add_GetRef(Step).*List).RemoveAt(0, Ids.Num() - 1);
		}
		if (Ids.Num() > 3)
		{
			(Candidates.Add_GetRef(Step).*List).SetNum(Ids.Num() / 2);
			(Candidates.Add_GetRef(Step).*List).RemoveAt(0, Ids.Num() / 2);
		}
		if (Ids.Num() > 2)
		{
			(Candidates.Add_GetRef(Step).*List).SetNum(Ids.Num() - 1);
			(Candidates.Add_GetRef(Step).*List).RemoveAt(0, 1);
		}
	};

	switch (Step.Kind)
	{
	case EStepKind::CreateEntities:
		if (Step.Count > 1)
		{
			Candidates.Add_GetRef(Step).Count = 1;
		}
		if (Step.Count > 3)
		{
			Candidates.Add_GetRef(Step).Count = Step.Count / 2;
		}
		if (Step.Count > 2)
		{
			Candidates.Add_GetRef(Step).Count = Step.Count - 1;
		}
		break;
	case EStepKind::DestroyEntities:
	case EStepKind::ChangeElement:
		AddShorterLists(&FStep::Ids, /*bCanBeEmpty=*/false);
		break;
	case EStepKind::ConfigureQuery:
		if (Step.Filters.ChunkFilter != EChunkFilter::None)
		{
			Candidates.Add_GetRef(Step).Filters.ChunkFilter = EChunkFilter::None;
		}
		if (Step.Filters.EntityFilter != EEntityFilter::None)
		{
			Candidates.Add_GetRef(Step).Filters.EntityFilter = EEntityFilter::None;
		}
		for (int32 Index = Step.Requirements.Num() - 1; Index >= 0 && Step.Requirements.Num() > 1; --Index)
		{
			Candidates.Add_GetRef(Step).Requirements.RemoveAt(Index);
		}
		break;
	case EStepKind::RunQuery:
		if (Step.Form != ERunForm::Plain)
		{
			Candidates.Add_GetRef(Step).Form = ERunForm::Plain;
		}
		if (Step.DeferKind != EDeferKind::None)
		{
			Candidates.Add_GetRef(Step).DeferKind = EDeferKind::None;
		}
		if (Step.bWrite)
		{
			Candidates.Add_GetRef(Step).bWrite = false;
		}
		if (Step.bManagerBuffer)
		{
			Candidates.Add_GetRef(Step).bManagerBuffer = false;
		}
		if (!Step.bContextFlushes)
		{
			Candidates.Add_GetRef(Step).bContextFlushes = true;
		}
		if (Step.bAutoBalance)
		{
			Candidates.Add_GetRef(Step).bAutoBalance = false;
		}
		if (Step.bSingleCollectionForm)
		{
			Candidates.Add_GetRef(Step).bSingleCollectionForm = false;
		}
		if (Step.bMoveCollection)
		{
			Candidates.Add_GetRef(Step).bMoveCollection = false;
		}
		if (IsCollectionForm(Step.Form))
		{
			AddShorterLists(&FStep::WholeArchetypeIds, /*bCanBeEmpty=*/true);
			AddShorterLists(&FStep::Ids, /*bCanBeEmpty=*/true);
		}
		break;
	case EStepKind::RunLimited:
		if (Step.NumCalls > 1)
		{
			Candidates.Add_GetRef(Step).NumCalls = 1;
		}
		if (Step.NumCalls > 2)
		{
			Candidates.Add_GetRef(Step).NumCalls = Step.NumCalls - 1;
		}
		break;
	default:
		break;
	}
	return Candidates;
}

/** What ShrinkFailure found. */
struct FShrunkFailure
{
	/** The mismatch of the whole run; empty when the run agrees with the model, and then nothing else is set. */
	FString Mismatch;
	/** The label of Mismatch that every trace evaluated had to carry to count as failing. */
	const TCHAR* Label = nullptr;
	/** The steps of the run up to the one that mismatched: the trace that was shrunk. */
	int32 NumStepsToMismatch = 0;
	/**
	 * The steps kept, simplified, and how the shrink ended.
	 * The outcome is the one of the shrink that ran last, over the simplified steps, and the evaluations are those of both shrinks.
	 */
	TraceShrink::TTraceShrinkResult<FStep> Shrunk;
	TraceShrink::FTraceSimplifyStats Simplified;
	/** The mismatch the steps kept give. */
	FString ShrunkMismatch;
};

/**
 * Replays steps from a fresh entity manager.
 * @param ManagerOwner The owner of the entity manager.
 * @param Seed Names the run in the mismatch, nothing else.
 * @param Variant The model the run is compared with.
 * @param Steps The steps to replay, in order.
 * @return the result of the run, whose mismatch is empty when the run agrees with the model.
 */
inline FQueryExecutionRunResult ReplaySteps(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EQueryExecutionModelVariant Variant
	, const TConstArrayView<FStep> Steps)
{
	return FQueryExecutionDriver(ManagerOwner, Seed, Variant).Run(Steps);
}

/**
 * Shrinks a run that disagrees with the model to steps that all matter.
 * @param ManagerOwner The owner of the entity managers of the replays.
 * @param Seed Names the run in the mismatches, nothing else: the steps are Steps.
 * @param Variant The model the run is compared with.
 * @param Steps The steps of the run.
 * @param MaxEvaluations The most replays allowed for each pass: removing steps, simplifying the ones left,
 *	and removing steps again when any was simplified.
 */
inline FShrunkFailure ShrinkFailure(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EQueryExecutionModelVariant Variant
	, const TConstArrayView<FStep> Steps, const int32 MaxEvaluations)
{
	FShrunkFailure Failure;
	const FQueryExecutionRunResult WholeRun = ReplaySteps(ManagerOwner, Seed, Variant, Steps);
	if (WholeRun.Mismatch.IsEmpty())
	{
		return Failure;
	}
	Failure.Mismatch = WholeRun.Mismatch;
	Failure.Label = FindMismatchLabel(WholeRun.Mismatch);
	// the run stops at its first mismatch, so the steps after it had no part in it
	Failure.NumStepsToMismatch = FMath::Clamp(WholeRun.MismatchStepIndex + 1, 0, Steps.Num());

	const TCHAR* const Label = Failure.Label;
	const auto Fails = [ManagerOwner, Seed, Variant, Label](const TConstArrayView<FStep> Candidate)
	{
		const FString Mismatch = ReplaySteps(ManagerOwner, Seed, Variant, Candidate).Mismatch;
		return !Mismatch.IsEmpty() && (Label == nullptr || IsReportedAs(Mismatch, Label));
	};
	// the candidates are kept with a copy of the step they are of, and built anew when another step is asked about
	TArray<FStep> Candidates;
	TOptional<FStep> CandidatesOf;
	const auto MakeSimplerStep = [&Candidates, &CandidatesOf](const FStep& Step, const int32 CandidateIndex, FStep& OutCandidate)
	{
		if (!CandidatesOf.IsSet() || !(CandidatesOf.GetValue() == Step))
		{
			Candidates = MakeSimplerSteps(Step);
			CandidatesOf = Step;
		}
		if (!Candidates.IsValidIndex(CandidateIndex))
		{
			return false;
		}
		OutCandidate = Candidates[CandidateIndex];
		return true;
	};

	Failure.Shrunk = TraceShrink::ShrinkTrace<FStep>(Steps.Left(Failure.NumStepsToMismatch), Fails, MaxEvaluations);
	if (Failure.Shrunk.Stats.Outcome != TraceShrink::EShrinkOutcome::InputDoesNotFail && Failure.Shrunk.Stats.NumEvaluations > 0)
	{
		Failure.Simplified = TraceShrink::SimplifyTraceSteps<FStep>(Failure.Shrunk.Steps, MakeSimplerStep, Fails, MaxEvaluations);
		if (Failure.Simplified.NumReplacements > 0)
		{
			// a simpler step can leave another step without a part in the failure
			// only a shrink of the steps as they are now says that each of them matters
			TraceShrink::TTraceShrinkResult<FStep> Again = TraceShrink::ShrinkTrace<FStep>(Failure.Shrunk.Steps, Fails, MaxEvaluations);
			for (int32& OriginalIndex : Again.OriginalIndices)
			{
				OriginalIndex = Failure.Shrunk.OriginalIndices[OriginalIndex];
			}
			Again.Stats.NumInputSteps = Failure.Shrunk.Stats.NumInputSteps;
			Again.Stats.NumEvaluations += Failure.Shrunk.Stats.NumEvaluations;
			Failure.Shrunk = MoveTemp(Again);
		}
	}
	Failure.ShrunkMismatch = ReplaySteps(ManagerOwner, Seed, Variant, Failure.Shrunk.Steps).Mismatch;
	return Failure;
}

/** @return the text for the message of a failed test: the mismatch of the steps kept, then the steps, one per line. */
inline FString DescribeShrunkFailure(const FShrunkFailure& Failure)
{
	if (Failure.Mismatch.IsEmpty())
	{
		return TEXT("the run agrees with the model, nothing to shrink");
	}
	return FString::Printf(TEXT("%s\nmismatched at step %d; the steps that matter give: %s\n%s"), *Failure.Mismatch, Failure.NumStepsToMismatch - 1
		, *Failure.ShrunkMismatch, *TraceShrink::DescribeTrace<FStep>(Failure.Shrunk, DescribeStep));
}

/**
 * Runs the steps of Seed against Variant again and, when the run mismatches again, shrinks it and returns the text.
 * A run that mismatches is replayed up to three times MaxEvaluations.
 * @param Mismatch The mismatch of the run the caller saw, which is returned with a note when the run agrees this time.
 */
inline FString ShrinkAndDescribeFailure(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EQueryExecutionModelVariant Variant
	, const FString& Mismatch, const int32 MaxEvaluations)
{
	const FShrunkFailure Failure = ShrinkFailure(ManagerOwner, Seed, Variant, GenerateSteps(Seed), MaxEvaluations);
	return Failure.Mismatch.IsEmpty() ? Mismatch + TEXT("\nthe run agreed with the model when it was replayed, so it is not shrunk")
		: DescribeShrunkFailure(Failure);
}

/** The known-bad variants and the seeds whose failing runs the tests of both suites shrink. */
constexpr EQueryExecutionModelVariant ShrinkTestVariants[] = {
	EQueryExecutionModelVariant::EntityFilterIgnored, EQueryExecutionModelVariant::CollectionIgnoresRequirements
	, EQueryExecutionModelVariant::WritesLost, EQueryExecutionModelVariant::DeferredNeverApplied
	, EQueryExecutionModelVariant::CountsOfLastRun, EQueryExecutionModelVariant::ChunkFragmentPerArchetype };
constexpr int32 ShrinkTestSeeds[] = { 1, 1337, 3141592 };
/** More replays than the shrink of any of these runs needs, so a shrink that runs out of them is reported. */
constexpr int32 ShrinkTestMaxEvaluations = 4000;
/** The most steps a shrunk run of the tests may keep, twice what the longest of them keeps. */
constexpr int32 ShrinkTestMaxStepsKept = 8;
/** The replays a test that disagrees with the model may spend on each of the up to three passes of the shrink of its run. */
constexpr int32 MaxEvaluationsOnFailure = 2000;

/**
 * Shrinks the run of Seed against a known-bad variant and checks the result by replaying it, not from what the shrink says of itself.
 * @param ManagerOwner The owner of the entity managers of the replays.
 * @param Seed The seed whose steps are run.
 * @param Variant The known-bad variant, with the label its mismatch has to carry.
 * @param OutFailure What the shrink found, for the caller to print.
 * @return what did not hold, or nothing.
 */
inline FString CheckShrunkFailure(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const FKnownBadVariant& Variant
	, FShrunkFailure& OutFailure)
{
	const TArray<FStep> Steps = GenerateSteps(Seed);
	OutFailure = ShrinkFailure(ManagerOwner, Seed, Variant.Variant, Steps, ShrinkTestMaxEvaluations);
	const FShrunkFailure& Failure = OutFailure;
	if (Failure.Label == nullptr || !IsReportedAs(Failure.Mismatch, Variant.ExpectedMismatch))
	{
		return FString::Printf(TEXT("the run is not reported as expected: %s"), *Failure.Mismatch);
	}
	if (Failure.Shrunk.Stats.Outcome != TraceShrink::EShrinkOutcome::OneMinimal)
	{
		return FString::Printf(TEXT("the shrink did not end with every step shown to matter: %s"), *DescribeShrunkFailure(Failure));
	}
	if (Failure.Simplified.bBudgetExhausted)
	{
		return FString::Printf(TEXT("the shrink ran out of replays before it had tried every simpler step: %s"), *DescribeShrunkFailure(Failure));
	}
	const TArray<FStep>& Kept = Failure.Shrunk.Steps;
	if (!IsReportedAs(ReplaySteps(ManagerOwner, Seed, Variant.Variant, Kept).Mismatch, Failure.Label)
		|| !IsReportedAs(Failure.ShrunkMismatch, Variant.ExpectedMismatch))
	{
		return FString::Printf(TEXT("the steps kept are not reported like the run: %s"), *DescribeShrunkFailure(Failure));
	}
	for (int32 RemovedIndex = 0; RemovedIndex < Kept.Num(); ++RemovedIndex)
	{
		TArray<FStep> OneLess = Kept;
		OneLess.RemoveAt(RemovedIndex);
		if (IsReportedAs(ReplaySteps(ManagerOwner, Seed, Variant.Variant, OneLess).Mismatch, Failure.Label))
		{
			return FString::Printf(TEXT("the steps kept still fail without the one at %d: %s"), RemovedIndex, *DescribeShrunkFailure(Failure));
		}
	}
	if (Kept.Num() > ShrinkTestMaxStepsKept || Kept.Num() > Failure.NumStepsToMismatch)
	{
		return FString::Printf(TEXT("%d steps are kept of the %d up to the mismatch: %s"), Kept.Num(), Failure.NumStepsToMismatch
			, *DescribeShrunkFailure(Failure));
	}

	for (const FStep& Step : Kept)
	{
		if (DescribeStep(Step).Contains(TEXT("unknown")))
		{
			return FString::Printf(TEXT("a step kept has no readable form: %s"), *DescribeShrunkFailure(Failure));
		}
	}
	return FString();
}

/** A step, and a change of one argument the driver reads for a step of its kind. */
struct FStepFieldChange
{
	const TCHAR* Field;
	FStep (*MakeStep)();
	void (*Change)(FStep& Step);
};

inline FStep MakeDescribedCreateEntities()
{
	FStep Step;
	Step.Kind = EStepKind::CreateEntities;
	Step.Composition = MakeMask(EElement::FragmentInt) | SharedIntMask | ConstSharedIntMask;
	Step.FirstId = 10;
	Step.Count = 3;
	return Step;
}

inline FStep MakeDescribedDestroyEntities()
{
	FStep Step;
	Step.Kind = EStepKind::DestroyEntities;
	Step.Ids = { 3, 4, 5, 9 };
	return Step;
}

inline FStep MakeDescribedChangeElement()
{
	FStep Step;
	Step.Kind = EStepKind::ChangeElement;
	Step.ElementIndex = static_cast<int32>(EElement::SharedInt);
	Step.bAdd = true;
	Step.Ids = { 1, 2 };
	return Step;
}

inline FStep MakeDescribedAddConstShared()
{
	FStep Step = MakeDescribedChangeElement();
	Step.ElementIndex = static_cast<int32>(EElement::ConstSharedInt);
	return Step;
}

inline FStep MakeDescribedConfigureQuery()
{
	FStep Step;
	Step.Kind = EStepKind::ConfigureQuery;
	Step.QueryIndex = 1;
	Step.Requirements.Add({ static_cast<int32>(EElement::FragmentInt), EPresence::All, /*bReadWrite=*/true });
	Step.Requirements.Add({ static_cast<int32>(EElement::SharedInt), EPresence::All, /*bReadWrite=*/false });
	Step.Filters.ChunkFilter = EChunkFilter::SharedValue;
	Step.Filters.ChunkFilterElement = static_cast<int32>(EElement::SharedInt);
	Step.Filters.EntityFilter = EEntityFilter::Modulo;
	Step.Filters.EntityFilterDivisor = 3;
	Step.Filters.EntityFilterRemainder = 1;
	return Step;
}

inline FStep MakeDescribedRunOverCollections()
{
	FStep Step;
	Step.Kind = EStepKind::RunQuery;
	Step.QueryIndex = 1;
	Step.Form = ERunForm::Collections;
	Step.Ids = { 1, 2, 3 };
	Step.WholeArchetypeIds = { 7 };
	Step.bWrite = true;
	Step.WriteStamp = 5;
	Step.DeferKind = EDeferKind::AddTag;
	Step.DeferDivisor = 3;
	Step.DeferRemainder = 1;
	Step.bContextFlushes = false;
	Step.bManagerBuffer = true;
	Step.bSingleCollectionForm = true;
	Step.bMoveCollection = true;
	return Step;
}

inline FStep MakeDescribedParallelRun()
{
	FStep Step;
	Step.Kind = EStepKind::RunQuery;
	Step.Form = ERunForm::Parallel;
	return Step;
}

inline FStep MakeDescribedRunLimited()
{
	FStep Step;
	Step.Kind = EStepKind::RunLimited;
	Step.QueryIndex = 1;
	Step.Limit = 5;
	Step.NumCalls = 3;
	return Step;
}

/** One row per argument the driver reads, for every step kind that has arguments. */
constexpr FStepFieldChange StepFieldChanges[] = {
	{ TEXT("CreateEntities.Composition"), &MakeDescribedCreateEntities, [](FStep& Step) { Step.Composition |= MakeMask(EElement::TagA); } },
	{ TEXT("CreateEntities.FirstId"), &MakeDescribedCreateEntities, [](FStep& Step) { ++Step.FirstId; } },
	{ TEXT("CreateEntities.Count"), &MakeDescribedCreateEntities, [](FStep& Step) { ++Step.Count; } },
	{ TEXT("CreateEntities.SharedValueIndex"), &MakeDescribedCreateEntities, [](FStep& Step) { ++Step.SharedValueIndex; } },
	{ TEXT("CreateEntities.ConstSharedValueIndex"), &MakeDescribedCreateEntities, [](FStep& Step) { ++Step.ConstSharedValueIndex; } },
	{ TEXT("DestroyEntities.Ids"), &MakeDescribedDestroyEntities, [](FStep& Step) { Step.Ids.Add(20); } },
	{ TEXT("DestroyEntities.Ids, the last of many"), &MakeDescribedDestroyEntities, [](FStep& Step)
		{
			for (int32 Id = 100; Id < 140; ++Id)
			{
				Step.Ids.Add(Id * 2);
			}
			Step.Ids.Last() = 1;
		} },
	{ TEXT("ChangeElement.ElementIndex"), &MakeDescribedChangeElement, [](FStep& Step) { Step.ElementIndex = static_cast<int32>(EElement::TagA); } },
	{ TEXT("ChangeElement.bAdd"), &MakeDescribedChangeElement, [](FStep& Step) { Step.bAdd = false; } },
	{ TEXT("ChangeElement.Ids"), &MakeDescribedChangeElement, [](FStep& Step) { Step.Ids.Add(20); } },
	{ TEXT("ChangeElement.SharedValueIndex"), &MakeDescribedChangeElement, [](FStep& Step) { ++Step.SharedValueIndex; } },
	{ TEXT("ChangeElement.ConstSharedValueIndex"), &MakeDescribedAddConstShared, [](FStep& Step) { ++Step.ConstSharedValueIndex; } },
	{ TEXT("ConfigureQuery.QueryIndex"), &MakeDescribedConfigureQuery, [](FStep& Step) { ++Step.QueryIndex; } },
	{ TEXT("ConfigureQuery.Requirements"), &MakeDescribedConfigureQuery, [](FStep& Step) { Step.Requirements.Pop(); } },
	{ TEXT("ConfigureQuery.Requirements.ElementIndex"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { Step.Requirements[0].ElementIndex = static_cast<int32>(EElement::FragmentFloat); } },
	{ TEXT("ConfigureQuery.Requirements.Presence"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { Step.Requirements[0].Presence = EPresence::Optional; } },
	{ TEXT("ConfigureQuery.Requirements.bReadWrite"), &MakeDescribedConfigureQuery, [](FStep& Step) { Step.Requirements[0].bReadWrite = false; } },
	{ TEXT("ConfigureQuery.Filters.ChunkFilter"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { Step.Filters.ChunkFilter = EChunkFilter::HasElement; } },
	{ TEXT("ConfigureQuery.Filters.ChunkFilterElement"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { Step.Filters.ChunkFilterElement = static_cast<int32>(EElement::ConstSharedInt); } },
	{ TEXT("ConfigureQuery.Filters.ChunkFilterValue"), &MakeDescribedConfigureQuery, [](FStep& Step) { ++Step.Filters.ChunkFilterValue; } },
	{ TEXT("ConfigureQuery.Filters.EntityFilter"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { Step.Filters.EntityFilter = EEntityFilter::Blocks; } },
	{ TEXT("ConfigureQuery.Filters.EntityFilterDivisor"), &MakeDescribedConfigureQuery, [](FStep& Step) { ++Step.Filters.EntityFilterDivisor; } },
	{ TEXT("ConfigureQuery.Filters.EntityFilterRemainder"), &MakeDescribedConfigureQuery
		, [](FStep& Step) { ++Step.Filters.EntityFilterRemainder; } },
	{ TEXT("RunQuery.QueryIndex"), &MakeDescribedRunOverCollections, [](FStep& Step) { ++Step.QueryIndex; } },
	{ TEXT("RunQuery.Form"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.Form = ERunForm::Plain; } },
	{ TEXT("RunQuery.Ids"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.Ids.Add(1); } },
	{ TEXT("RunQuery.WholeArchetypeIds"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.WholeArchetypeIds.Add(8); } },
	{ TEXT("RunQuery.bWrite"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.bWrite = false; } },
	{ TEXT("RunQuery.WriteStamp"), &MakeDescribedRunOverCollections, [](FStep& Step) { ++Step.WriteStamp; } },
	{ TEXT("RunQuery.DeferKind"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.DeferKind = EDeferKind::RemoveTag; } },
	{ TEXT("RunQuery.DeferElementIndex"), &MakeDescribedRunOverCollections, [](FStep& Step) { ++Step.DeferElementIndex; } },
	{ TEXT("RunQuery.DeferDivisor"), &MakeDescribedRunOverCollections, [](FStep& Step) { ++Step.DeferDivisor; } },
	{ TEXT("RunQuery.DeferRemainder"), &MakeDescribedRunOverCollections, [](FStep& Step) { ++Step.DeferRemainder; } },
	{ TEXT("RunQuery.bContextFlushes"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.bContextFlushes = true; } },
	{ TEXT("RunQuery.bManagerBuffer"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.bManagerBuffer = false; } },
	{ TEXT("RunQuery.bSingleCollectionForm"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.bSingleCollectionForm = false; } },
	{ TEXT("RunQuery.bMoveCollection"), &MakeDescribedRunOverCollections, [](FStep& Step) { Step.bMoveCollection = false; } },
	{ TEXT("RunQuery.bAutoBalance"), &MakeDescribedParallelRun, [](FStep& Step) { Step.bAutoBalance = true; } },
	{ TEXT("RunLimited.QueryIndex"), &MakeDescribedRunLimited, [](FStep& Step) { ++Step.QueryIndex; } },
	{ TEXT("RunLimited.Limit"), &MakeDescribedRunLimited, [](FStep& Step) { ++Step.Limit; } },
	{ TEXT("RunLimited.NumCalls"), &MakeDescribedRunLimited, [](FStep& Step) { ++Step.NumCalls; } },
};

/**
 * Checks that a printed step tells apart steps that differ in one argument the driver reads, which is what reproducing a step from its line needs.
 * @return the rows of StepFieldChanges whose change leaves the text of the step as it was, or nothing.
 */
inline FString CheckStepDescriptions()
{
	FString NotTold;
	for (const FStepFieldChange& Row : StepFieldChanges)
	{
		const FStep Step = Row.MakeStep();
		FStep Changed = Step;
		Row.Change(Changed);
		const FString Text = DescribeStep(Step);
		if (Text == DescribeStep(Changed) || Text.Contains(TEXT("unknown")))
		{
			NotTold += FString::Printf(TEXT("%s%s (%s)"), NotTold.IsEmpty() ? TEXT("") : TEXT(", "), Row.Field, *Text);
		}
	}
	return NotTold;
}

} // namespace UE::Mass::ModelTests::QueryExecutionModel
