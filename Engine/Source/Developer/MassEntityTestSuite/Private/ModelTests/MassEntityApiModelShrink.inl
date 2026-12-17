// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after MassEntityApiModel.inl.

#pragma once

#include "MassModelTraceShrink.inl"

//-----------------------------------------------------------------------------
// Turns a failing run of the entity API model into a short list of readable steps.
// The run is cut after the step that mismatched, the steps that do not matter are removed, the ones left are replaced by simpler ones,
// and the result is printed one step per line.
// A candidate counts as failing when its mismatch carries the label of the run's mismatch,
// so the trace cannot drift to a mismatch with another label.
// Every claim about the steps kept rests on a run of the same steps mismatching the same way each time it is replayed.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::EntityApiModel
{

/** The labels a mismatch can carry. */
constexpr const TCHAR* MismatchLabels[] = {
	MismatchInReturn, MismatchInState, MismatchInComposition, MismatchInArchetypeHandle, MismatchInFragmentValues, MismatchInSharedValues
	, MismatchInCounts, MismatchInSharedInstance };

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

/** @return the shared fragment values a normalized step gives, each led by a comma; empty for none. */
inline FString DescribeSharedValues(const FStep& Step)
{
	FString Description;
	for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
	{
		if (Step.SharedValueIndices[SharedIndex] != INDEX_NONE)
		{
			Description += FString::Printf(TEXT(", %s %d"), ElementInfos[FirstSharedIndex + SharedIndex].Name
				, MakeSharedValue(FirstSharedIndex + SharedIndex, Step.SharedValueIndices[SharedIndex]));
		}
	}
	return Description;
}

/**
 * @param InStep A step, as generated or as changed by a shrink.
 * @return one line with every argument the driver reads for a step of that operation, as the driver takes it, and no other argument.
 */
inline FString DescribeStep(const FStep& InStep)
{
	const FStep Step = FEntityApiModel::Normalize(InStep);
	const TCHAR* const OpName = OpNames[static_cast<int32>(Step.Op)];
	const FString Ids = DescribeIds(Step.Ids);
	const FString NewIds = FString::Printf(TEXT("%d entities, ids from %d"), Step.Count, Step.FirstId);
	const FString SharedValues = DescribeSharedValues(Step);
	const TCHAR* const ElementName = GetElementName(Step.ElementIndex);
	const int32 SharedValue = MakeSharedValue(Step.ElementIndex, Step.ValueIndex);
	switch (Step.Op)
	{
	case EOp::ReserveOne:
	case EOp::BatchReserveAppend:
	case EOp::BatchReserveView:
		return FString::Printf(TEXT("%s: %s"), OpName, *NewIds);
	case EOp::BuildFromArchetype:
	case EOp::BatchCreateReserved:
		return FString::Printf(TEXT("%s: entities %s, archetype of %s%s"), OpName, *Ids, *DescribeElements(Step.Composition), *SharedValues);
	case EOp::BuildFromInstances:
		return FString::Printf(TEXT("%s: entities %s, instances of %s, stamp %d%s"), OpName, *Ids, *DescribeElements(Step.Composition), Step.Stamp
			, *SharedValues);
	case EOp::CreateFromArchetype:
	case EOp::BatchCreate:
		return FString::Printf(TEXT("%s: %s, archetype of %s%s"), OpName, *NewIds, *DescribeElements(Step.Composition), *SharedValues);
	case EOp::CreateFromInstances:
		return FString::Printf(TEXT("%s: %s, instances of %s, stamp %d%s"), OpName, *NewIds, *DescribeElements(Step.Composition), Step.Stamp
			, *SharedValues);
	case EOp::DestroyOne:
	case EOp::ReleaseReserved:
	case EOp::BatchDestroy:
	case EOp::RemoveConstShared:
		return FString::Printf(TEXT("%s: entities %s"), OpName, *Ids);
	case EOp::BatchDestroyChunks:
		return FString::Printf(TEXT("%s: entities %s, %s"), OpName, *Ids
			, Step.bSingleCollectionForm ? TEXT("one call per collection") : TEXT("collections given as a list"));
	case EOp::AddFragment:
	case EOp::RemoveFragment:
	case EOp::AddTag:
	case EOp::RemoveTag:
	case EOp::RemoveShared:
		return FString::Printf(TEXT("%s: entities %s, %s"), OpName, *Ids, ElementName);
	case EOp::AddFragmentWithInitializer:
		return FString::Printf(TEXT("%s: entities %s, %s, stamp %d"), OpName, *Ids, ElementName, Step.Stamp);
	case EOp::AddFragmentList:
	case EOp::RemoveFragmentList:
	case EOp::BatchRemoveShared:
		return FString::Printf(TEXT("%s: entities %s, %s"), OpName, *Ids, *DescribeElements(Step.Elements));
	case EOp::AddFragmentInstances:
	case EOp::SetFragmentValues:
		return FString::Printf(TEXT("%s: entities %s, %s, stamp %d"), OpName, *Ids, *DescribeElements(Step.Elements), Step.Stamp);
	case EOp::SwapTags:
		return FString::Printf(TEXT("%s: entities %s, from %s to %s"), OpName, *Ids, ElementName, GetElementName(Step.SecondElementIndex));
	case EOp::AddShared:
	case EOp::AddConstShared:
	case EOp::SwapConstShared:
		return FString::Printf(TEXT("%s: entities %s, %s %d"), OpName, *Ids, ElementName, SharedValue);
	case EOp::MoveToArchetype:
		return FString::Printf(TEXT("%s: entities %s, to the archetype of %s, %s%s"), OpName, *Ids, *DescribeElements(Step.Composition)
			, Step.bOverride ? TEXT("shared values given") : TEXT("no shared values given"), *SharedValues);
	case EOp::BatchChangeTags:
	case EOp::BatchChangeFragments:
	case EOp::BatchChangeComposition:
		return FString::Printf(TEXT("%s: entities %s, add %s%s, remove %s"), OpName, *Ids, *DescribeElements(Step.Elements), *SharedValues
			, *DescribeElements(Step.RemovedElements));
	case EOp::BatchAddFragmentInstances:
		return FString::Printf(TEXT("%s: entities %s, %s, stamp %d%s"), OpName, *Ids, *DescribeElements(Step.Elements), Step.Stamp, *SharedValues);
	case EOp::BatchAddShared:
		return FString::Printf(TEXT("%s: entities %s%s"), OpName, *Ids, *SharedValues);
	case EOp::BatchSetFragmentValues:
		return FString::Printf(TEXT("%s: entities %s, %s, stamp %d, %s"), OpName, *Ids, *DescribeElements(Step.Elements), Step.Stamp
			, Step.bSingleCollectionForm ? TEXT("one call per collection") : TEXT("collections given as a list"));
	case EOp::GetOrCreateShared:
		return FString::Printf(TEXT("%s: %s %d, given as %s"), OpName, ElementName, SharedValue
			, Step.AccessForm == 0 ? TEXT("an instance") : Step.AccessForm == 1 ? TEXT("constructor arguments") : TEXT("a script struct and memory"));
	default:
		return TEXT("an unknown step");
	}
}

/**
 * Lists steps that do less than Step, the one that does least first.
 * Each differs from Step by one argument, and has fewer entities, elements, values or options than Step.
 * @param Step The step to simplify.
 * @return the candidates, none for a step that cannot do less.
 */
inline TArray<FStep> MakeSimplerSteps(const FStep& Step)
{
	TArray<FStep> Candidates;
	if (IsNamingNewEntities(Step.Op))
	{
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
	}
	else if (Step.Op != EOp::GetOrCreateShared)
	{
		const int32 NumIds = Step.Ids.Num();
		if (NumIds > 1)
		{
			Candidates.Add_GetRef(Step).Ids.SetNum(1);
			Candidates.Add_GetRef(Step).Ids.RemoveAt(0, NumIds - 1);
		}
		if (NumIds > 3)
		{
			Candidates.Add_GetRef(Step).Ids.SetNum(NumIds / 2);
			Candidates.Add_GetRef(Step).Ids.RemoveAt(0, NumIds / 2);
		}
		if (NumIds > 2)
		{
			Candidates.Add_GetRef(Step).Ids.SetNum(NumIds - 1);
			Candidates.Add_GetRef(Step).Ids.RemoveAt(0, 1);
		}
	}

	if (IsTakingSharedValues(Step.Op))
	{
		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			if (Step.SharedValueIndices[SharedIndex] != INDEX_NONE)
			{
				Candidates.Add_GetRef(Step).SharedValueIndices[SharedIndex] = INDEX_NONE;
			}
		}
	}
	// an element less in each of the sets the step names; the normalization of a step keeps the ones its operation cannot do without
	for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		const FElementMask Mask = MakeMask(ElementIndex);
		if ((Step.Composition & Mask) != 0 && FMath::CountBits(Step.Composition) > 1)
		{
			Candidates.Add_GetRef(Step).Composition &= ~Mask;
		}
		if ((Step.Elements & Mask) != 0 && FMath::CountBits(Step.Elements) > 1)
		{
			Candidates.Add_GetRef(Step).Elements &= ~Mask;
		}
		if ((Step.RemovedElements & Mask) != 0)
		{
			Candidates.Add_GetRef(Step).RemovedElements &= ~Mask;
		}
	}
	if (Step.bOverride)
	{
		Candidates.Add_GetRef(Step).bOverride = false;
	}
	if (Step.bSingleCollectionForm)
	{
		Candidates.Add_GetRef(Step).bSingleCollectionForm = false;
	}
	if (Step.AccessForm != 0)
	{
		Candidates.Add_GetRef(Step).AccessForm = 0;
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
inline FEntityApiRunResult ReplaySteps(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EEntityApiModelVariant Variant
	, const TConstArrayView<FStep> Steps)
{
	return FEntityApiDriver(ManagerOwner, Seed, Variant).Run(Steps);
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
inline FShrunkFailure ShrinkFailure(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EEntityApiModelVariant Variant
	, const TConstArrayView<FStep> Steps, const int32 MaxEvaluations)
{
	FShrunkFailure Failure;
	const FEntityApiRunResult WholeRun = ReplaySteps(ManagerOwner, Seed, Variant, Steps);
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
inline FString ShrinkAndDescribeFailure(const TNotNull<UObject*> ManagerOwner, const int32 Seed, const EEntityApiModelVariant Variant
	, const FString& Mismatch, const int32 MaxEvaluations)
{
	const FShrunkFailure Failure = ShrinkFailure(ManagerOwner, Seed, Variant, GenerateSteps(Seed), MaxEvaluations);
	return Failure.Mismatch.IsEmpty() ? Mismatch + TEXT("\nthe run agreed with the model when it was replayed, so it is not shrunk")
		: DescribeShrunkFailure(Failure);
}

/** The known-bad variants and the seeds whose failing runs the tests of both suites shrink. */
constexpr EEntityApiModelVariant ShrinkTestVariants[] = {
	EEntityApiModelVariant::ReleaseKeepsReserved, EEntityApiModelVariant::InitialValuesIgnored, EEntityApiModelVariant::SwapTagsNeedsFrom
	, EEntityApiModelVariant::AddSharedReplaces, EEntityApiModelVariant::MoveIgnoresOverride, EEntityApiModelVariant::DestroyedStillCounted };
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

/** A step, and a change of one argument the driver reads for a step of its operation. */
struct FStepFieldChange
{
	const TCHAR* Field;
	EOp Op;
	void (*Change)(FStep& Step);
	/** Whether the driver reads the argument in this build. */
	bool bRead = true;
};

/** @return a step of Op with a value in every argument its operation reads that every change of StepFieldChanges can change. */
inline FStep MakeDescribedStep(const EOp Op)
{
	FStep Step;
	Step.Op = Op;
	Step.FirstId = 10;
	Step.Count = 3;
	Step.Ids = { 3, 4, 5, 9 };
	Step.Composition = MakeMask(EElement::FragmentInt) | MakeMask(EElement::TagA);
	Step.Elements = Op == EOp::BatchRemoveShared ? MakeMask(EElement::SharedInt)
		: Op == EOp::BatchChangeTags ? MakeMask(EElement::TagA) : MakeMask(EElement::FragmentInt);
	Step.RemovedElements = Op == EOp::BatchChangeTags ? MakeMask(EElement::TagB) : MakeMask(EElement::FragmentFloat);
	Step.ElementIndex = (Op == EOp::AddTag || Op == EOp::RemoveTag || Op == EOp::SwapTags) ? FirstTagIndex
		: (Op == EOp::AddShared || Op == EOp::RemoveShared || Op == EOp::GetOrCreateShared) ? FirstSharedIndex : FirstFragmentIndex;
	Step.SecondElementIndex = FirstTagIndex + 1;
	Step.SharedValueIndices[0] = IsTakingSharedValues(Op) ? 1 : INDEX_NONE;
	Step.ValueIndex = 1;
	Step.Stamp = 7;
	Step.bOverride = true;
	Step.bSingleCollectionForm = true;
	Step.AccessForm = 1;
	return Step;
}

inline void ChangeFirstId(FStep& Step) { ++Step.FirstId; }
inline void ChangeCount(FStep& Step) { ++Step.Count; }
inline void ChangeIds(FStep& Step) { Step.Ids.Add(20); }
inline void ChangeComposition(FStep& Step) { Step.Composition |= MakeMask(EElement::FragmentBool); }
inline void ChangeElements(FStep& Step)
{
	Step.Elements |= MakeMask(EElement::FragmentBool) | MakeMask(EElement::TagC) | MakeMask(EElement::SharedFloat);
}
inline void ChangeRemovedElements(FStep& Step) { Step.RemovedElements |= MakeMask(EElement::FragmentBool) | MakeMask(EElement::TagC); }
inline void ChangeElementIndex(FStep& Step) { ++Step.ElementIndex; }
inline void ChangeSecondElementIndex(FStep& Step) { ++Step.SecondElementIndex; }
inline void ChangeSharedValueIndex(FStep& Step) { ++Step.SharedValueIndices[0]; }
inline void ChangeSharedValueTypes(FStep& Step) { Step.SharedValueIndices[2] = 0; }
inline void ChangeValueIndex(FStep& Step) { ++Step.ValueIndex; }
inline void ChangeStamp(FStep& Step) { ++Step.Stamp; }
inline void ChangeOverride(FStep& Step) { Step.bOverride = false; }
inline void ChangeSingleCollectionForm(FStep& Step) { Step.bSingleCollectionForm = false; }
inline void ChangeAccessForm(FStep& Step) { ++Step.AccessForm; }

/** One row per argument the driver reads, for every operation. */
constexpr FStepFieldChange StepFieldChanges[] = {
	{ TEXT("ReserveOne.FirstId"), EOp::ReserveOne, &ChangeFirstId },
	{ TEXT("ReserveOne.Count"), EOp::ReserveOne, &ChangeCount },
	{ TEXT("BatchReserveAppend.FirstId"), EOp::BatchReserveAppend, &ChangeFirstId },
	{ TEXT("BatchReserveAppend.Count"), EOp::BatchReserveAppend, &ChangeCount },
	{ TEXT("BatchReserveView.FirstId"), EOp::BatchReserveView, &ChangeFirstId },
	{ TEXT("BatchReserveView.Count"), EOp::BatchReserveView, &ChangeCount },
	{ TEXT("BuildFromArchetype.Ids"), EOp::BuildFromArchetype, &ChangeIds },
	{ TEXT("BuildFromArchetype.Composition"), EOp::BuildFromArchetype, &ChangeComposition },
	{ TEXT("BuildFromArchetype.SharedValueIndices"), EOp::BuildFromArchetype, &ChangeSharedValueIndex },
	{ TEXT("BuildFromArchetype.SharedValueIndices, another type"), EOp::BuildFromArchetype, &ChangeSharedValueTypes },
	{ TEXT("BuildFromInstances.Ids"), EOp::BuildFromInstances, &ChangeIds },
	{ TEXT("BuildFromInstances.Composition"), EOp::BuildFromInstances, &ChangeComposition },
	{ TEXT("BuildFromInstances.SharedValueIndices"), EOp::BuildFromInstances, &ChangeSharedValueIndex },
	{ TEXT("BuildFromInstances.Stamp"), EOp::BuildFromInstances, &ChangeStamp },
	{ TEXT("BatchCreateReserved.Ids"), EOp::BatchCreateReserved, &ChangeIds },
	{ TEXT("BatchCreateReserved.Composition"), EOp::BatchCreateReserved, &ChangeComposition },
	{ TEXT("BatchCreateReserved.SharedValueIndices"), EOp::BatchCreateReserved, &ChangeSharedValueIndex },
	{ TEXT("CreateFromArchetype.FirstId"), EOp::CreateFromArchetype, &ChangeFirstId },
	{ TEXT("CreateFromArchetype.Count"), EOp::CreateFromArchetype, &ChangeCount },
	{ TEXT("CreateFromArchetype.Composition"), EOp::CreateFromArchetype, &ChangeComposition },
	{ TEXT("CreateFromArchetype.SharedValueIndices"), EOp::CreateFromArchetype, &ChangeSharedValueIndex },
	{ TEXT("CreateFromInstances.FirstId"), EOp::CreateFromInstances, &ChangeFirstId },
	{ TEXT("CreateFromInstances.Count"), EOp::CreateFromInstances, &ChangeCount },
	{ TEXT("CreateFromInstances.Composition"), EOp::CreateFromInstances, &ChangeComposition },
	{ TEXT("CreateFromInstances.Stamp"), EOp::CreateFromInstances, &ChangeStamp },
	{ TEXT("CreateFromInstances.SharedValueIndices"), EOp::CreateFromInstances, &ChangeSharedValueIndex, bCreatesFromInstancesWithSharedValues },
	{ TEXT("BatchCreate.FirstId"), EOp::BatchCreate, &ChangeFirstId },
	{ TEXT("BatchCreate.Count"), EOp::BatchCreate, &ChangeCount },
	{ TEXT("BatchCreate.Composition"), EOp::BatchCreate, &ChangeComposition },
	{ TEXT("BatchCreate.SharedValueIndices"), EOp::BatchCreate, &ChangeSharedValueIndex },
	{ TEXT("DestroyOne.Ids"), EOp::DestroyOne, &ChangeIds },
	{ TEXT("ReleaseReserved.Ids"), EOp::ReleaseReserved, &ChangeIds },
	{ TEXT("BatchDestroy.Ids"), EOp::BatchDestroy, &ChangeIds },
	{ TEXT("BatchDestroy.Ids, one listed twice"), EOp::BatchDestroy, [](FStep& Step) { Step.Ids.Add(3); } },
	{ TEXT("BatchDestroyChunks.Ids"), EOp::BatchDestroyChunks, &ChangeIds },
	{ TEXT("BatchDestroyChunks.bSingleCollectionForm"), EOp::BatchDestroyChunks, &ChangeSingleCollectionForm },
	{ TEXT("AddFragment.Ids"), EOp::AddFragment, &ChangeIds },
	{ TEXT("AddFragment.ElementIndex"), EOp::AddFragment, &ChangeElementIndex },
	{ TEXT("AddFragmentWithInitializer.Ids"), EOp::AddFragmentWithInitializer, &ChangeIds },
	{ TEXT("AddFragmentWithInitializer.ElementIndex"), EOp::AddFragmentWithInitializer, &ChangeElementIndex },
	{ TEXT("AddFragmentWithInitializer.Stamp"), EOp::AddFragmentWithInitializer, &ChangeStamp },
	{ TEXT("AddFragmentList.Ids"), EOp::AddFragmentList, &ChangeIds },
	{ TEXT("AddFragmentList.Elements"), EOp::AddFragmentList, &ChangeElements },
	{ TEXT("AddFragmentInstances.Ids"), EOp::AddFragmentInstances, &ChangeIds },
	{ TEXT("AddFragmentInstances.Elements"), EOp::AddFragmentInstances, &ChangeElements },
	{ TEXT("AddFragmentInstances.Stamp"), EOp::AddFragmentInstances, &ChangeStamp },
	{ TEXT("RemoveFragment.Ids"), EOp::RemoveFragment, &ChangeIds },
	{ TEXT("RemoveFragment.ElementIndex"), EOp::RemoveFragment, &ChangeElementIndex },
	{ TEXT("RemoveFragmentList.Ids"), EOp::RemoveFragmentList, &ChangeIds },
	{ TEXT("RemoveFragmentList.Elements"), EOp::RemoveFragmentList, &ChangeElements },
	{ TEXT("SetFragmentValues.Ids"), EOp::SetFragmentValues, &ChangeIds },
	{ TEXT("SetFragmentValues.Elements"), EOp::SetFragmentValues, &ChangeElements },
	{ TEXT("SetFragmentValues.Stamp"), EOp::SetFragmentValues, &ChangeStamp },
	{ TEXT("AddTag.Ids"), EOp::AddTag, &ChangeIds },
	{ TEXT("AddTag.ElementIndex"), EOp::AddTag, &ChangeElementIndex },
	{ TEXT("RemoveTag.Ids"), EOp::RemoveTag, &ChangeIds },
	{ TEXT("RemoveTag.ElementIndex"), EOp::RemoveTag, &ChangeElementIndex },
	{ TEXT("SwapTags.Ids"), EOp::SwapTags, &ChangeIds },
	{ TEXT("SwapTags.ElementIndex"), EOp::SwapTags, &ChangeElementIndex },
	{ TEXT("SwapTags.SecondElementIndex"), EOp::SwapTags, &ChangeSecondElementIndex },
	{ TEXT("AddShared.Ids"), EOp::AddShared, &ChangeIds },
	{ TEXT("AddShared.ElementIndex"), EOp::AddShared, &ChangeElementIndex },
	{ TEXT("AddShared.ValueIndex"), EOp::AddShared, &ChangeValueIndex },
	{ TEXT("RemoveShared.Ids"), EOp::RemoveShared, &ChangeIds },
	{ TEXT("RemoveShared.ElementIndex"), EOp::RemoveShared, &ChangeElementIndex },
	{ TEXT("AddConstShared.Ids"), EOp::AddConstShared, &ChangeIds },
	{ TEXT("AddConstShared.ValueIndex"), EOp::AddConstShared, &ChangeValueIndex },
	{ TEXT("RemoveConstShared.Ids"), EOp::RemoveConstShared, &ChangeIds },
	{ TEXT("SwapConstShared.Ids"), EOp::SwapConstShared, &ChangeIds },
	{ TEXT("SwapConstShared.ValueIndex"), EOp::SwapConstShared, &ChangeValueIndex },
	{ TEXT("MoveToArchetype.Ids"), EOp::MoveToArchetype, &ChangeIds },
	{ TEXT("MoveToArchetype.Composition"), EOp::MoveToArchetype, &ChangeComposition },
	{ TEXT("MoveToArchetype.bOverride"), EOp::MoveToArchetype, &ChangeOverride },
	{ TEXT("MoveToArchetype.SharedValueIndices"), EOp::MoveToArchetype, &ChangeSharedValueIndex },
	{ TEXT("BatchChangeTags.Ids"), EOp::BatchChangeTags, &ChangeIds },
	{ TEXT("BatchChangeTags.Elements"), EOp::BatchChangeTags, &ChangeElements },
	{ TEXT("BatchChangeTags.RemovedElements"), EOp::BatchChangeTags, &ChangeRemovedElements },
	{ TEXT("BatchChangeFragments.Ids"), EOp::BatchChangeFragments, &ChangeIds },
	{ TEXT("BatchChangeFragments.Elements"), EOp::BatchChangeFragments, &ChangeElements },
	{ TEXT("BatchChangeFragments.RemovedElements"), EOp::BatchChangeFragments, &ChangeRemovedElements },
	{ TEXT("BatchChangeComposition.Ids"), EOp::BatchChangeComposition, &ChangeIds },
	{ TEXT("BatchChangeComposition.Elements"), EOp::BatchChangeComposition, &ChangeElements },
	{ TEXT("BatchChangeComposition.RemovedElements"), EOp::BatchChangeComposition, &ChangeRemovedElements },
	{ TEXT("BatchChangeComposition.SharedValueIndices"), EOp::BatchChangeComposition, &ChangeSharedValueIndex },
	{ TEXT("BatchAddFragmentInstances.Ids"), EOp::BatchAddFragmentInstances, &ChangeIds },
	{ TEXT("BatchAddFragmentInstances.Elements"), EOp::BatchAddFragmentInstances, &ChangeElements },
	{ TEXT("BatchAddFragmentInstances.SharedValueIndices"), EOp::BatchAddFragmentInstances, &ChangeSharedValueIndex },
	{ TEXT("BatchAddFragmentInstances.Stamp"), EOp::BatchAddFragmentInstances, &ChangeStamp },
	{ TEXT("BatchAddShared.Ids"), EOp::BatchAddShared, &ChangeIds },
	{ TEXT("BatchAddShared.SharedValueIndices"), EOp::BatchAddShared, &ChangeSharedValueIndex },
	{ TEXT("BatchSetFragmentValues.Ids"), EOp::BatchSetFragmentValues, &ChangeIds },
	{ TEXT("BatchSetFragmentValues.Elements"), EOp::BatchSetFragmentValues, &ChangeElements },
	{ TEXT("BatchSetFragmentValues.Stamp"), EOp::BatchSetFragmentValues, &ChangeStamp },
	{ TEXT("BatchSetFragmentValues.bSingleCollectionForm"), EOp::BatchSetFragmentValues, &ChangeSingleCollectionForm },
	{ TEXT("BatchRemoveShared.Ids"), EOp::BatchRemoveShared, &ChangeIds },
	{ TEXT("BatchRemoveShared.Elements"), EOp::BatchRemoveShared, &ChangeElements },
	{ TEXT("GetOrCreateShared.ElementIndex"), EOp::GetOrCreateShared, &ChangeElementIndex },
	{ TEXT("GetOrCreateShared.ValueIndex"), EOp::GetOrCreateShared, &ChangeValueIndex },
	{ TEXT("GetOrCreateShared.AccessForm"), EOp::GetOrCreateShared, &ChangeAccessForm },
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
		const FStep Step = MakeDescribedStep(Row.Op);
		FStep Changed = Step;
		Row.Change(Changed);
		const FString Text = DescribeStep(Step);
		if (Row.bRead && (Text == DescribeStep(Changed) || Text.Contains(TEXT("unknown"))))
		{
			NotTold += FString::Printf(TEXT("%s%s (%s)"), NotTold.IsEmpty() ? TEXT("") : TEXT(", "), Row.Field, *Text);
		}
	}
	return NotTold;
}

} // namespace UE::Mass::ModelTests::EntityApiModel
