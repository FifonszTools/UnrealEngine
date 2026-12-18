// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#pragma once

#include "Containers/SortedMap.h"
#include "HAL/CriticalSection.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityUtils.h"
#include "Mass/ExecutionContext.h"
#include "MassCoreTypes.h"
#include "Math/RandomStream.h"
#include "Misc/ScopeLock.h"

#include <atomic>

//-----------------------------------------------------------------------------
// Model-based test of what running an entity query visits and exposes.
// FQueryExecutionModel states, per live entity, its composition, its shared fragment values and the values of its fragments,
// and per query its requirements and its filters.
// GenerateSteps turns a seed into a list of steps, which are plain data: they name entities by an id of the test and never by a handle.
// FQueryExecutionDriver replays a list of steps against an entity manager of its own and against the model,
// and reports the first observable of the engine that disagrees with the model.
// A step whose precondition does not hold is a no-op for both, so any subset of a list of steps can be replayed.
//
// The rules the model states:
// - a query run visits every live entity that matches the query's requirements and passes its filters exactly once, and no other entity
// - a chunk filter rejects all the entities of a chunk, an entity filter rejects single entities, and a rejected entity is not visited
// - a run limited to entity collections visits the entities of the collections that match and pass, once per collection that holds them;
//   an entity listed several times in a collection built with FoldDuplicates is in it once
// - the parallel forms visit what the serial forms visit
// - a visited chunk lists entities of one archetype: the execution context names that archetype's elements and answers for its tags,
//   the view of a required fragment covers the listed entities in their order and holds their values when the archetype has
//   the fragment, and is empty otherwise, and a required chunk, shared or const shared fragment is bound when the archetype has it
// - the chunk fragment bound in a chunk is the one of the chunk the listed entities are stored in
// - a value written through the view of a fragment required for writing is the value of that entity's fragment from then on,
//   and no other fragment changes
// - a command deferred during a run does not change what the run visits; a context that flushes applies it when the call returns,
//   a context that does not flush holds it until its buffer is flushed
// - the number of matching entities and the handles of the matching entities are those of the live entities that match,
//   and there are matching entities when a live entity matches, whatever the filters, right after any change of the entities
// - a limited run visits whole chunks, in the order of an unlimited run, until it has visited the limit of entities or every chunk once;
//   the next run with the same limiter resumes at the chunk after the last one visited, and goes on from the first chunk past the last
//
// Where the engine does not do what its documentation says, or what the rules above say of a call that has no documentation,
// a constant named bEngine... pins what it does, see below.
//
// Not covered: which archetypes match a query and the query's cache of them, which MassQueryMatchingModel.inl covers,
// sparse elements, archetype groups and GroupBy, subsystem requirements, linked and indirect requirements, queries owned by processors
// and the chunk queue of a processing context, a query with no requirement run over a collection, an archetype match override,
// stale collections and collections whose ranges overlap, which the callers must not pass,
// a limited run after the entities changed, the order chunks are visited in outside limited runs,
// writing shared and chunk fragments through a query, ParallelForEachEntityChunkInCollection with a context that flushes,
// commands deferred to entities other than the visited ones, a run over several collections whose flushed commands remove a chunk
// a later collection lists, a run over collections with a context that flushes to the entity manager's command buffer, and observers.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::QueryExecutionModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 1200;
constexpr int32 NumQueries = 4;
/** Entity creation stops at this many live entities. */
constexpr int32 MaxLiveEntities = 600;
constexpr int32 MaxBatchSize = 64;
constexpr int32 NumSharedValues = 3;
/** The values of the Float fragment are whole numbers a float holds exactly, which bounds the ids. */
constexpr int32 MaxEntityId = 8191;
constexpr int32 MaxWriteStamp = 2000;
/** Small chunks, so that the archetypes of a run have full chunks and several chunks of one set of shared fragment values. */
constexpr int32 ChunkMemorySize = 1024;

/**
 * FMassEntityQuery::SetChunkFilter documents that the chunk filter is not applied when an entity collection is used.
 * The engine applies it to collections too.
 */
constexpr bool bEngineAppliesChunkFilterToCollections = true;
/**
 * GetNumMatchingEntities() is documented to return what the query would process if it ran now.
 * The engine counts the entities the filters reject, as the first line of the same comment says.
 */
constexpr bool bEngineCountsIgnoreFilters = true;
/**
 * GetNumMatchingEntities(collections) is documented as the number of entities the query would process for the collections.
 * The engine counts every entity of a range that stands for a whole chunk, which is every range of a collection made from an archetype.
 * Set to true, the model expects such a range to count no entity.
 */
constexpr bool bEngineCollectionCountSkipsWholeChunks = false;
/**
 * ForEachEntityChunkInCollections and a context that flushes: the engine flushes the deferred commands once, after the last collection,
 * as the rule above says of a deferred command.
 * Set to true, the model expects a flush after each collection, so that a later collection runs over entities the commands of an earlier one changed.
 */
constexpr bool bEngineFlushesBetweenCollections = false;

enum class EElementKind : uint8
{
	Fragment,
	Tag,
	ChunkFragment,
	SharedFragment,
	ConstSharedFragment,
	MAX
};

/** The element types the driver builds archetypes and requirements from. */
enum class EElement : uint8
{
	FragmentInt,
	FragmentFloat,
	TagA,
	TagB,
	TagC,
	ChunkInt,
	SharedInt,
	ConstSharedInt,
	MAX
};
constexpr int32 NumElements = static_cast<int32>(EElement::MAX);

struct FElementInfo
{
	EElementKind Kind;
	const TCHAR* Name;
	/** The chance, in percent, that a random composition has the element. */
	int32 CompositionShare;
};
constexpr FElementInfo ElementInfos[] = {
	{ EElementKind::Fragment, TEXT("FragmentInt"), 70 },
	{ EElementKind::Fragment, TEXT("FragmentFloat"), 50 },
	{ EElementKind::Tag, TEXT("TagA"), 35 },
	{ EElementKind::Tag, TEXT("TagB"), 30 },
	{ EElementKind::Tag, TEXT("TagC"), 20 },
	{ EElementKind::ChunkFragment, TEXT("ChunkInt"), 75 },
	{ EElementKind::SharedFragment, TEXT("SharedInt"), 30 },
	{ EElementKind::ConstSharedFragment, TEXT("ConstSharedInt"), 30 },
};
static_assert(UE_ARRAY_COUNT(ElementInfos) == NumElements, "Every element has a row, in the order of the enum.");

/** A set of elements: bit N stands for the element whose EElement value is N. */
using FElementMask = uint32;

constexpr FElementMask MakeMask(const int32 ElementIndex)
{
	return FElementMask(1) << ElementIndex;
}
constexpr FElementMask MakeMask(const EElement Element)
{
	return MakeMask(static_cast<int32>(Element));
}
constexpr FElementMask MakeKindMask(const EElementKind Kind)
{
	FElementMask Mask = 0;
	for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		Mask |= ElementInfos[ElementIndex].Kind == Kind ? MakeMask(ElementIndex) : 0;
	}
	return Mask;
}
constexpr FElementMask AllFragments = MakeKindMask(EElementKind::Fragment);
constexpr FElementMask AllTags = MakeKindMask(EElementKind::Tag);
constexpr FElementMask AllElements = MakeMask(NumElements) - 1;
constexpr FElementMask ChunkIntMask = MakeMask(EElement::ChunkInt);
constexpr FElementMask SharedIntMask = MakeMask(EElement::SharedInt);
constexpr FElementMask ConstSharedIntMask = MakeMask(EElement::ConstSharedInt);
constexpr int32 FirstTagIndex = static_cast<int32>(EElement::TagA);
constexpr int32 NumTags = 3;

enum class EPresence : uint8
{
	All,
	Any,
	Optional,
	None,
	MAX
};
constexpr int32 NumPresences = static_cast<int32>(EPresence::MAX);
constexpr const TCHAR* PresenceNames[] = { TEXT("All"), TEXT("Any"), TEXT("Optional"), TEXT("None") };
static_assert(UE_ARRAY_COUNT(PresenceNames) == NumPresences, "Every presence has a name, in the order of the enum.");

/** The value of the shared or const shared fragment of type ElementIndex that the driver creates for ValueIndex. */
constexpr int32 MakeSharedValue(const int32 ElementIndex, const int32 ValueIndex)
{
	return (ElementIndex + 1) * 100 + ValueIndex;
}

/** @return what a fragment of entity Id holds once a run stamped WriteStamp has written to it. */
constexpr int32 MakeWrittenPayload(const int32 Id, const int32 WriteStamp)
{
	return Id + (MaxEntityId + 1) * (WriteStamp % MaxWriteStamp + 1);
}
static_assert(MakeWrittenPayload(MaxEntityId, MaxWriteStamp - 1) < (1 << 24), "A float holds every payload exactly.");

static FString DescribeElements(const FElementMask Mask)
{
	FString Description;
	for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		if ((Mask & MakeMask(ElementIndex)) != 0)
		{
			Description += Description.IsEmpty() ? TEXT("") : TEXT("|");
			Description += ElementInfos[ElementIndex].Name;
		}
	}
	return Description.IsEmpty() ? FString(TEXT("nothing")) : Description;
}

enum class EStepKind : uint8
{
	CreateEntities,
	DestroyEntities,
	ChangeElement,
	Compact,
	ConfigureQuery,
	RunQuery,
	RunLimited,
	MAX
};
constexpr const TCHAR* StepKindNames[] = { TEXT("CreateEntities"), TEXT("DestroyEntities"), TEXT("ChangeElement"), TEXT("Compact")
	, TEXT("ConfigureQuery"), TEXT("RunQuery"), TEXT("RunLimited") };
static_assert(UE_ARRAY_COUNT(StepKindNames) == static_cast<int32>(EStepKind::MAX), "Every step kind has a name, in the order of the enum.");

enum class ERunForm : uint8
{
	/** ForEachEntityChunk. */
	Plain,
	/** ParallelForEachEntityChunk. */
	Parallel,
	/** ForEachEntityChunk over one collection, or ForEachEntityChunkInCollections. */
	Collections,
	/** ParallelForEachEntityChunkInCollection. */
	ParallelCollections,
	MAX
};
constexpr int32 NumRunForms = static_cast<int32>(ERunForm::MAX);
constexpr const TCHAR* RunFormNames[] = { TEXT("Plain"), TEXT("Parallel"), TEXT("Collections"), TEXT("ParallelCollections") };
static_assert(UE_ARRAY_COUNT(RunFormNames) == NumRunForms, "Every form has a name, in the order of the enum.");

constexpr bool IsCollectionForm(const ERunForm Form)
{
	return Form == ERunForm::Collections || Form == ERunForm::ParallelCollections;
}
constexpr bool IsParallelForm(const ERunForm Form)
{
	return Form == ERunForm::Parallel || Form == ERunForm::ParallelCollections;
}

enum class EChunkFilter : uint8
{
	None,
	/** Passes the chunks of the archetypes that have Element. */
	HasElement,
	/** Passes the chunks whose shared or const shared fragment Element has the value of index Value. */
	SharedValue,
	RejectAll,
};

enum class EEntityFilter : uint8
{
	None,
	/** Rejects the entities whose id leaves Remainder when divided by Divisor. */
	Modulo,
	/** Passes the entities whose id, divided by Divisor, is even when Remainder is 0 and odd otherwise. */
	Blocks,
	RejectAll,
};

struct FFilters
{
	bool operator==(const FFilters& Other) const = default;

	EChunkFilter ChunkFilter = EChunkFilter::None;
	int32 ChunkFilterElement = 0;
	int32 ChunkFilterValue = 0;
	EEntityFilter EntityFilter = EEntityFilter::None;
	int32 EntityFilterDivisor = 1;
	int32 EntityFilterRemainder = 0;
};

enum class EDeferKind : uint8
{
	None,
	AddTag,
	RemoveTag,
	Destroy,
	MAX
};
constexpr int32 NumDeferKinds = static_cast<int32>(EDeferKind::MAX);

struct FRequirement
{
	bool operator==(const FRequirement& Other) const = default;

	int32 ElementIndex = 0;
	EPresence Presence = EPresence::All;
	/** Counts for fragments alone: the other kinds are required for reading. */
	bool bReadWrite = false;
};

/** One operation of a run, as data: replaying a list of steps needs nothing but the list. */
struct FStep
{
	bool operator==(const FStep& Other) const = default;

	EStepKind Kind = EStepKind::Compact;
	/** ConfigureQuery, RunQuery, RunLimited. */
	int32 QueryIndex = 0;

	/** CreateEntities: the composition, the ids FirstId up to FirstId + Count - 1, and the values of the shared fragments. */
	FElementMask Composition = 0;
	int32 FirstId = 0;
	int32 Count = 0;
	/** CreateEntities, and ChangeElement when it adds a shared or a const shared fragment. */
	int32 SharedValueIndex = 0;
	int32 ConstSharedValueIndex = 0;

	/**
	 * DestroyEntities, ChangeElement: the entities, of which the step takes the ones it applies to.
	 * RunQuery in a collection form: the entities to build one collection per archetype from.
	 */
	TArray<int32> Ids;

	/** ChangeElement. */
	int32 ElementIndex = 0;
	bool bAdd = false;

	/** ConfigureQuery. */
	TArray<FRequirement> Requirements;
	FFilters Filters;

	/** RunQuery. */
	ERunForm Form = ERunForm::Plain;
	/** RunQuery in a collection form: entities whose archetypes get a collection of all their entities each, after the ones of Ids. */
	TArray<int32> WholeArchetypeIds;
	/** Whether the run writes to the fragments the query requires for writing. */
	bool bWrite = false;
	int32 WriteStamp = 0;
	EDeferKind DeferKind = EDeferKind::None;
	/** The tag AddTag and RemoveTag are about. */
	int32 DeferElementIndex = FirstTagIndex;
	/** A command is deferred for the visited entities whose id leaves DeferRemainder when divided by DeferDivisor. */
	int32 DeferDivisor = 1;
	int32 DeferRemainder = 0;
	bool bContextFlushes = true;
	/** Whether the context defers to the entity manager's buffer, or to one of its own. */
	bool bManagerBuffer = false;
	/** Whether a single collection is given to ForEachEntityChunk, or to ForEachEntityChunkInCollections like several are. */
	bool bSingleCollectionForm = false;
	bool bMoveCollection = false;
	bool bAutoBalance = false;

	/** RunLimited. */
	int32 Limit = 0;
	int32 NumCalls = 0;
};

enum class EQueryExecutionModelVariant : uint8
{
	Reference,
	/** Known-bad: a chunk filter rejects nothing. */
	ChunkFilterIgnored,
	/** Known-bad: an entity filter rejects nothing. */
	EntityFilterIgnored,
	/** Known-bad: the parallel forms apply no filter. */
	ParallelSkipsFilters,
	/** Known-bad: a run limited to collections visits every entity the query matches. */
	CollectionVisitsWholeQuery,
	/** Known-bad: a run limited to collections visits their entities whether or not they match the query. */
	CollectionIgnoresRequirements,
	/** Known-bad: an entity listed twice in a collection built with FoldDuplicates is visited twice. */
	DuplicatesVisitedTwice,
	/** Known-bad: what a run writes through a fragment view does not last. */
	WritesLost,
	/** Known-bad: a run writes to the entities its entity filter rejects, too. */
	WritesIgnoreEntityFilter,
	/** Known-bad: the commands deferred during a run are never applied, but for the ones flushed between two of the model's segments. */
	DeferredNeverApplied,
	/** Known-bad: a context that does not flush applies the commands deferred during a run when the run returns. */
	DeferredNotHeld,
	/** Known-bad: the number of matching entities is the one of the query's last run or configuration. */
	CountsOfLastRun,
	/** Known-bad: the number of matching entities of collections counts the entities that do not match. */
	CollectionCountCountsAll,
	/** Known-bad: every chunk of an archetype binds the chunk fragment of the archetype's first chunk. */
	ChunkFragmentPerArchetype,
	/** Known-bad: a limited run visits every chunk. */
	LimiterUnlimited,
	/** Known-bad: every limited run starts at the first chunk. */
	LimiterRestarts,
	/** Known-bad: a run with an entity filter visits nothing. */
	EntityFilterRejectsAll,
	/** Known-bad: an element required with Optional is bound in the chunks of archetypes that lack it. */
	OptionalsBoundWhenAbsent,
	/** Known-bad: the handles of the matching entities are those of the entities the filters pass. */
	MatchingHandlesFiltered,
	MAX
};

struct FKnownBadVariant
{
	EQueryExecutionModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInVisits = TEXT("visited entities:");
constexpr const TCHAR* MismatchExtraEntity = TEXT("visited entities: visits an entity the model does not expect");
constexpr const TCHAR* MismatchMissingEntity = TEXT("visited entities: does not visit an entity the model expects");
constexpr const TCHAR* MismatchVisitCount = TEXT("visited entities: expected the number of visits");
constexpr const TCHAR* MismatchInChunks = TEXT("chunk views:");
constexpr const TCHAR* MismatchInChunkFragment = TEXT("chunk fragment:");
constexpr const TCHAR* MismatchInFragmentValues = TEXT("fragment values:");
constexpr const TCHAR* MismatchInWorldState = TEXT("world state:");
constexpr const TCHAR* MismatchInDeferred = TEXT("deferred commands:");
constexpr const TCHAR* MismatchInCounts = TEXT("counts:");
constexpr const TCHAR* MismatchInMatchingHandles = TEXT("matching handles:");
constexpr const TCHAR* MismatchInCollectionCount = TEXT("collection count:");
constexpr const TCHAR* MismatchInLimitedRun = TEXT("limited run:");
constexpr const TCHAR* MismatchInDriver = TEXT("driver:");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EQueryExecutionModelVariant::ChunkFilterIgnored, TEXT("ignoring the chunk filters"), MismatchMissingEntity },
	{ EQueryExecutionModelVariant::EntityFilterIgnored, TEXT("ignoring the entity filters"), MismatchMissingEntity },
	{ EQueryExecutionModelVariant::ParallelSkipsFilters, TEXT("whose parallel runs apply no filter"), MismatchMissingEntity },
	{ EQueryExecutionModelVariant::CollectionVisitsWholeQuery, TEXT("whose runs over collections visit all the query matches")
		, MismatchInVisits },
	{ EQueryExecutionModelVariant::CollectionIgnoresRequirements, TEXT("whose runs over collections visit entities that do not match")
		, MismatchMissingEntity },
	{ EQueryExecutionModelVariant::DuplicatesVisitedTwice, TEXT("visiting an entity listed twice in a collection twice"), MismatchVisitCount },
	{ EQueryExecutionModelVariant::WritesLost, TEXT("whose writes through fragment views do not last"), MismatchInFragmentValues },
	{ EQueryExecutionModelVariant::WritesIgnoreEntityFilter, TEXT("whose runs write to the entities the entity filter rejects")
		, MismatchInFragmentValues },
	{ EQueryExecutionModelVariant::DeferredNeverApplied, TEXT("never applying the commands deferred during a run"), MismatchInWorldState },
	{ EQueryExecutionModelVariant::DeferredNotHeld, TEXT("whose contexts that do not flush apply the deferred commands at once")
		, MismatchInDeferred },
	{ EQueryExecutionModelVariant::CountsOfLastRun, TEXT("counting the matching entities of the query's last run"), MismatchInCounts },
	{ EQueryExecutionModelVariant::CollectionCountCountsAll, TEXT("counting the entities of collections that do not match")
		, MismatchInCollectionCount },
	{ EQueryExecutionModelVariant::ChunkFragmentPerArchetype, TEXT("binding the chunk fragment of an archetype's first chunk in all its chunks")
		, MismatchInChunkFragment },
	{ EQueryExecutionModelVariant::LimiterUnlimited, TEXT("whose limited runs visit every chunk"), MismatchInLimitedRun },
	{ EQueryExecutionModelVariant::LimiterRestarts, TEXT("whose limited runs start at the first chunk"), MismatchInLimitedRun },
	{ EQueryExecutionModelVariant::EntityFilterRejectsAll, TEXT("whose runs with an entity filter visit nothing"), MismatchExtraEntity },
	{ EQueryExecutionModelVariant::OptionalsBoundWhenAbsent, TEXT("binding Optional elements in the chunks that lack them"), MismatchInChunks },
	{ EQueryExecutionModelVariant::MatchingHandlesFiltered, TEXT("whose matching entity handles leave out the entities the filters reject")
		, MismatchInMatchingHandles },
};
constexpr bool AreKnownBadVariantsInEnumOrder()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(KnownBadVariants); ++Index)
	{
		if (static_cast<int32>(KnownBadVariants[Index].Variant) != Index + 1)
		{
			return false;
		}
	}
	return true;
}
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(EQueryExecutionModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

/** @return whether Text holds Label, letter case included. */
inline bool IsReportedAs(const FString& Text, const TCHAR* const Label)
{
	return Text.Contains(Label, ESearchCase::CaseSensitive);
}

/** What the generated sequence exercised. */
struct FQueryExecutionCoverage
{
	int32 NumRuns[NumRunForms] = {};
	int32 NumVisitedEntities[NumRunForms] = {};
	/** Runs in which the chunk filter rejects an entity that matches and that the entity filter passes, by the form. */
	int32 NumRunsChunkFilterRejects[NumRunForms] = {};
	/** Runs in which the entity filter rejects an entity that matches and whose chunk passes, by the form. */
	int32 NumRunsEntityFilterRejects[NumRunForms] = {};
	/** Runs over collections that hold an entity the query does not match and the filters pass, by the form. */
	int32 NumCollectionRunsWithNonMatching[NumRunForms] = {};
	/** Runs over collections that leave out an entity the query would visit, by the form. */
	int32 NumCollectionRunsNotCoveringQuery[NumRunForms] = {};
	/** Runs over a collection built from a list that names twice an entity the run visits. */
	int32 NumCollectionRunsWithDuplicates = 0;
	/** Runs with an entity filter that passes an entity the run visits. */
	int32 NumRunsEntityFilterPasses = 0;
	int32 NumRunsOverSeveralCollections = 0;
	int32 NumRunsOverOneCollectionCopied = 0;
	int32 NumRunsOverOneCollectionMoved = 0;
	/** Runs that visit an entity through two collections. */
	int32 NumRunsVisitingAnEntityTwice = 0;
	/** Runs that change the value of a fragment, by the form. */
	int32 NumWritingRuns[NumRunForms] = {};
	/** Writing runs whose entity filter rejects an entity that has a fragment the run writes. */
	int32 NumWritingRunsWithRejectedEntities = 0;
	/** Runs whose deferred commands change an entity, by the kind of command and by the form. */
	int32 NumDeferringRuns[NumDeferKinds][NumRunForms] = {};
	/** Runs whose deferred commands change an entity and whose context does not flush. */
	int32 NumRunsHoldingCommands = 0;
	/** Runs whose commands the engine applies between two collections and that change an entity. */
	int32 NumRunsFlushedBetweenCollections = 0;
	/** Entities visited again after a flush between two collections moved them into a collection's archetype. */
	int32 NumRevisitsOfMovedEntities = 0;
	/** Chunks whose shared values were compared and whose listed entities the run's commands all destroyed. */
	int32 NumSharedValueChecksOfDestroyedChunks = 0;
	/** Limited runs of a query that matches entities and whose unlimited run visits no chunk. */
	int32 NumLimitedRunsOverNothingMatching = 0;
	/** Counts of collections that hold matching entities in ranges that stand for whole chunks. */
	int32 NumCollectionCountsOfWholeChunks = 0;
	/** Counts of collections that hold both matching and non-matching entities in ranges of their own. */
	int32 NumCollectionCountsDecidedByMatch = 0;
	/** Checks of a query's number of matching entities that its filters would change. */
	int32 NumCountsDecidedByFilters = 0;
	/** Checks of a query's number of matching entities that differs from the one of the query's last run. */
	int32 NumCountsChangedSinceLastRun = 0;
	/** Checks of the handles of the matching entities of a query that matches some entities and not others. */
	int32 NumSelectiveHandleChecks = 0;
	/** Checks of the handles of the matching entities of a query whose filters reject some of them. */
	int32 NumHandleChecksDecidedByFilters = 0;
	/** Visited chunks that bind a chunk fragment other than the one of the first chunk of their archetype. */
	int32 NumChunkFragmentsOfLaterChunks = 0;
	int32 NumOptionalsBound = 0;
	int32 NumOptionalsNotBound = 0;
	/** Calls of an entity filter with more entities than a word of the result has bits, that pass some and reject others. */
	int32 NumMixedFilterBatchesOverAWord = 0;
	/** Chunk function calls that list fewer entities than their chunk holds. */
	int32 NumPartialChunkCalls = 0;
	int32 NumLimitedCalls = 0;
	int32 NumLimitedCallsStoppedByLimit = 0;
	/** Limited calls that start past the first chunk. */
	int32 NumLimitedCallsResumed = 0;
	/** Limited calls that go past the last chunk and on from the first. */
	int32 NumLimitedCallsWrapping = 0;
	/** Limited calls that visit every chunk without starting at the first. */
	int32 NumLimitedCallsCyclingFromMiddle = 0;
	/** Limited calls that resume at a chunk of the archetype the call before stopped in. */
	int32 NumLimitedResumesInsideArchetype = 0;
	/** Compactions after which an entity is in another chunk. */
	int32 NumCompactionsMovingEntities = 0;
	int32 NumDestroySteps = 0;
	int32 NumCompositionChanges = 0;
	int32 NumNoOpSteps = 0;
};

struct FQueryExecutionModel
{
	struct FEntity
	{
		int32 Id = 0;
		FElementMask Composition = 0;
		/** Which of the driver's values the entity's shared and const shared fragment have, when Composition has them. */
		int32 SharedValueIndex = 0;
		int32 ConstSharedValueIndex = 0;
		/** What the entity's Int and Float fragments hold, when Composition has them. */
		int32 IntPayload = 0;
		int32 FloatPayload = 0;
	};

	struct FQuery
	{
		/** The elements required with each presence, indexed by EPresence. */
		FElementMask Masks[NumPresences] = {};
		/** The fragments required for writing. */
		FElementMask ReadWrite = 0;
		FFilters Filters;
		/** The number of matching entities when the query was last configured or run. */
		int32 CountAtLastRun = 0;
		bool bConfigured = false;

		FElementMask Get(const EPresence Presence) const
		{
			return Masks[static_cast<int32>(Presence)];
		}

		/** @return the elements a run has a view or a pointer for, when they are not tags. */
		FElementMask GetBound() const
		{
			return (Get(EPresence::All) | Get(EPresence::Any) | Get(EPresence::Optional)) & ~AllTags;
		}

		FElementMask GetWritable() const
		{
			return ReadWrite & GetBound() & AllFragments;
		}
	};
	static_assert(NumPresences == 4, "FQuery::GetBound names every presence that binds.");

	/** What a deferred command does to an entity. */
	struct FDeferredChange
	{
		FElementMask CompositionBefore = 0;
		/** 0 when the entity is destroyed. */
		FElementMask CompositionAfter = 0;
		/** The values the entity had before the change, which no command of a run changes. */
		int32 SharedValueIndex = 0;
		int32 ConstSharedValueIndex = 0;
	};

	/** What the model says of one run. */
	struct FRunExpectation
	{
		struct FVisits
		{
			int32 Min = 0;
			int32 Max = 0;
		};
		/** Per entity id, the number of times the run visits it. */
		TSortedMap<int32, FVisits> Visits;
		/** Per entity id, what the commands deferred during the run do to it. */
		TSortedMap<int32, FDeferredChange> Changes;
		/** The compositions the collections of whole archetypes are of, in their order. */
		TArray<FElementMask> WholeCompositions;
		/** Whether the commands are still pending when the call returns. */
		bool bHeld = false;
		/** Whether commands were applied between two of the model's segments of the run: the listed entities are one segment. */
		bool bFlushedDuringRun = false;
		/** What GetNumMatchingEntities says of the run's collections. */
		int32 CollectionCount = 0;
	};

	TSortedMap<int32, FEntity> Entities;
	/** Every id an entity was created with. */
	TSet<int32> UsedIds;
	FQuery Queries[NumQueries];
	FQueryExecutionCoverage Coverage;
	const EQueryExecutionModelVariant Variant = EQueryExecutionModelVariant::Reference;

	explicit FQueryExecutionModel(const EQueryExecutionModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	/** @return whether an archetype of Composition matches the query's requirements. */
	static bool DoesMatch(const FElementMask Composition, const FQuery& Query)
	{
		if ((Composition & Query.Get(EPresence::None)) != 0)
		{
			return false;
		}
		const FElementMask All = Query.Get(EPresence::All);
		const FElementMask Any = Query.Get(EPresence::Any);
		if ((All | Any) != 0)
		{
			return (Composition & All) == All && (Any == 0 || (Composition & Any) != 0);
		}
		const FElementMask Optional = Query.Get(EPresence::Optional);
		return Optional == 0 || (Composition & Optional) != 0;
	}

	/** @return whether a chunk of an archetype of Composition, with the given shared fragment values, passes the chunk filter. */
	static bool PassesChunkFilter(const FFilters& Filters, const FElementMask Composition, const int32 SharedValueIndex
		, const int32 ConstSharedValueIndex)
	{
		const FElementMask Element = MakeMask(Filters.ChunkFilterElement);
		switch (Filters.ChunkFilter)
		{
		case EChunkFilter::HasElement:
			return (Composition & Element) != 0;
		case EChunkFilter::SharedValue:
			return (Composition & Element) != 0
				&& (Element == SharedIntMask ? SharedValueIndex : ConstSharedValueIndex) == Filters.ChunkFilterValue;
		case EChunkFilter::RejectAll:
			return false;
		default:
			return true;
		}
	}

	static bool PassesEntityFilter(const FFilters& Filters, const int32 Id)
	{
		switch (Filters.EntityFilter)
		{
		case EEntityFilter::Modulo:
			return Id % Filters.EntityFilterDivisor != Filters.EntityFilterRemainder;
		case EEntityFilter::Blocks:
			return (Id / Filters.EntityFilterDivisor) % 2 == Filters.EntityFilterRemainder;
		case EEntityFilter::RejectAll:
			return false;
		default:
			return true;
		}
	}

	/** @return whether a command of the step is deferred for a visited entity of Composition. */
	static bool IsDeferredFor(const FStep& Step, const int32 Id, const FElementMask Composition)
	{
		const FElementMask Tag = MakeMask(Step.DeferElementIndex);
		if (Id % Step.DeferDivisor != Step.DeferRemainder)
		{
			return false;
		}
		switch (Step.DeferKind)
		{
		case EDeferKind::AddTag:
			return (Composition & Tag) == 0;
		case EDeferKind::RemoveTag:
			// an entity keeps at least one element
			return (Composition & Tag) != 0 && (Composition & ~Tag) != 0;
		case EDeferKind::Destroy:
			return true;
		default:
			return false;
		}
	}

	/** @return the step as both the engine and the model take it. */
	static FStep Normalize(const FStep& InStep)
	{
		FStep Step = InStep;
		if (Step.Kind != EStepKind::RunQuery)
		{
			return Step;
		}
		if (Step.Form == ERunForm::ParallelCollections)
		{
			// each job of the parallel form flushes when its own run ends, off the game thread,
			// where the entity manager cancels the commands of the buffer the jobs share: the context must not flush
			// the jobs may run two collections at once, which must then not hold the same entities
			Step.bContextFlushes = false;
			Step.bManagerBuffer = false;
			if (Step.Ids.Num() > 0)
			{
				Step.WholeArchetypeIds.Reset();
			}
		}
		if (Step.Form == ERunForm::Collections && Step.bContextFlushes)
		{
			// a context of FMassEntityManager::CreateExecutionContext defers to the manager's buffer that was open at its creation,
			// which the context's first flush closes: a run that flushes more than once is not covered
			// how many collections the step gives is known when it runs, so every flushing run over collections gets a buffer of its own
			Step.bManagerBuffer = false;
		}
		if (!IsCollectionForm(Step.Form))
		{
			Step.Ids.Reset();
			Step.WholeArchetypeIds.Reset();
		}
		return Step;
	}

	/**
	 * @return whether the commands of the step's listed entities, flushed before the collection of their whole archetype runs,
	 *	can remove a chunk that collection lists, which the engine reports as a stale collection.
	 */
	bool DoesFlushEmptyChunksOfLaterCollection(const FStep& Step) const
	{
		if (Step.Form != ERunForm::Collections || !Step.bContextFlushes || Step.DeferKind == EDeferKind::None)
		{
			return false;
		}
		for (const int32 WholeId : Step.WholeArchetypeIds)
		{
			const FEntity* WholeEntity = Entities.Find(WholeId);
			for (const int32 Id : Step.Ids)
			{
				const FEntity* Entity = Entities.Find(Id);
				if (WholeEntity != nullptr && Entity != nullptr && Entity->Composition == WholeEntity->Composition)
				{
					return true;
				}
			}
		}
		return false;
	}

	bool IsValidStep(const FStep& Step) const
	{
		const bool bValidQuery = Step.QueryIndex >= 0 && Step.QueryIndex < NumQueries;
		switch (Step.Kind)
		{
		case EStepKind::CreateEntities:
		{
			if (Step.Composition == 0 || (Step.Composition & ~AllElements) != 0 || Step.Count <= 0 || Step.FirstId <= 0
				|| Step.FirstId + Step.Count - 1 > MaxEntityId)
			{
				return false;
			}
			for (int32 Id = Step.FirstId; Id < Step.FirstId + Step.Count; ++Id)
			{
				if (UsedIds.Contains(Id))
				{
					return false;
				}
			}
			return true;
		}
		case EStepKind::ChangeElement:
			return Step.ElementIndex >= 0 && Step.ElementIndex < NumElements
				&& ElementInfos[Step.ElementIndex].Kind != EElementKind::ChunkFragment;
		case EStepKind::ConfigureQuery:
		{
			FElementMask Required = 0;
			FElementMask Bound = 0;
			for (const FRequirement& Requirement : Step.Requirements)
			{
				const FElementMask Element = MakeMask(Requirement.ElementIndex);
				const EElementKind Kind = ElementInfos[Requirement.ElementIndex].Kind;
				// a query takes Any for fragments and tags only, and an element once
				if ((Required & Element) != 0 || (Requirement.Presence == EPresence::Any && Kind != EElementKind::Fragment
					&& Kind != EElementKind::Tag))
				{
					return false;
				}
				Required |= Element;
				Bound |= Requirement.Presence != EPresence::None ? Element : 0;
			}
			// the filter reads the shared fragment through the context, which takes a requirement
			const bool bFilterCanRead = Step.Filters.ChunkFilter != EChunkFilter::SharedValue
				|| (Bound & MakeMask(Step.Filters.ChunkFilterElement) & (SharedIntMask | ConstSharedIntMask)) != 0;
			return bValidQuery && Required != 0 && bFilterCanRead && Step.Filters.EntityFilterDivisor > 0;
		}
		case EStepKind::RunQuery:
			return bValidQuery && Queries[Step.QueryIndex].bConfigured && Step.DeferDivisor > 0
				&& Step.DeferElementIndex >= FirstTagIndex && Step.DeferElementIndex < FirstTagIndex + NumTags
				&& !DoesFlushEmptyChunksOfLaterCollection(Step);
		case EStepKind::RunLimited:
			// with an entity filter the chunk function is called per run of passing entities, and the model of a limited run counts chunks
			return bValidQuery && Queries[Step.QueryIndex].bConfigured && Step.Limit > 0 && Step.NumCalls > 0
				&& Queries[Step.QueryIndex].Filters.EntityFilter == EEntityFilter::None;
		default:
			return true;
		}
	}

	/** @return the ids of the created entities. */
	TArray<int32> CreateEntities(const FStep& Step)
	{
		TArray<int32> Ids;
		for (int32 Id = Step.FirstId; Id < Step.FirstId + Step.Count; ++Id)
		{
			FEntity Entity;
			Entity.Id = Id;
			Entity.Composition = Step.Composition;
			Entity.SharedValueIndex = Step.SharedValueIndex;
			Entity.ConstSharedValueIndex = Step.ConstSharedValueIndex;
			Entity.IntPayload = Id;
			Entity.FloatPayload = Id;
			Entities.Add(Id, Entity);
			UsedIds.Add(Id);
			Ids.Add(Id);
		}
		return Ids;
	}

	/** @return the ids of the destroyed entities. */
	TArray<int32> DestroyEntities(const FStep& Step)
	{
		TArray<int32> Ids;
		for (const int32 Id : Step.Ids)
		{
			if (Entities.Remove(Id) > 0)
			{
				Ids.Add(Id);
			}
		}
		Coverage.NumDestroySteps += Ids.Num() > 0 ? 1 : 0;
		return Ids;
	}

	/** @return the ids of the entities the element was added to, or removed from. */
	TArray<int32> ChangeElement(const FStep& Step)
	{
		const FElementMask Element = MakeMask(Step.ElementIndex);
		const EElementKind Kind = ElementInfos[Step.ElementIndex].Kind;
		TArray<int32> Ids;
		for (const int32 Id : Step.Ids)
		{
			FEntity* Entity = Entities.Find(Id);
			// an entity keeps at least one element
			if (Entity == nullptr || Ids.Contains(Id) || (Step.bAdd ? (Entity->Composition & Element) != 0
				: ((Entity->Composition & Element) == 0 || (Entity->Composition & ~Element) == 0)))
			{
				continue;
			}
			Entity->Composition = Step.bAdd ? (Entity->Composition | Element) : (Entity->Composition & ~Element);
			if (Step.bAdd)
			{
				// a fragment an entity is given starts with the value the driver gives new fragments
				Entity->IntPayload = Element == MakeMask(EElement::FragmentInt) ? Id : Entity->IntPayload;
				Entity->FloatPayload = Element == MakeMask(EElement::FragmentFloat) ? Id : Entity->FloatPayload;
				Entity->SharedValueIndex = Element == SharedIntMask ? Step.SharedValueIndex : Entity->SharedValueIndex;
				Entity->ConstSharedValueIndex = Element == ConstSharedIntMask ? Step.ConstSharedValueIndex : Entity->ConstSharedValueIndex;
			}
			Ids.Add(Id);
			// the entity manager adds and removes a shared fragment for one entity at a time
			if (Kind == EElementKind::SharedFragment || Kind == EElementKind::ConstSharedFragment)
			{
				break;
			}
		}
		Coverage.NumCompositionChanges += Ids.Num();
		return Ids;
	}

	void ConfigureQuery(const FStep& Step)
	{
		FQuery& Query = Queries[Step.QueryIndex];
		Query = FQuery();
		for (const FRequirement& Requirement : Step.Requirements)
		{
			const FElementMask Element = MakeMask(Requirement.ElementIndex);
			Query.Masks[static_cast<int32>(Requirement.Presence)] |= Element;
			Query.ReadWrite |= (Requirement.bReadWrite && ElementInfos[Requirement.ElementIndex].Kind == EElementKind::Fragment) ? Element : 0;
		}
		Query.Filters = Step.Filters;
		Query.bConfigured = true;
		Query.CountAtLastRun = CountMatching(Step.QueryIndex, /*bFiltered=*/!bEngineCountsIgnoreFilters);
	}

	/** @return the number of live entities the query matches, and with bFiltered of those its filters pass. */
	int32 CountMatching(const int32 QueryIndex, const bool bFiltered) const
	{
		const FQuery& Query = Queries[QueryIndex];
		int32 Count = 0;
		for (const TPair<int32, FEntity>& Pair : Entities)
		{
			const FEntity& Entity = Pair.Value;
			Count += (DoesMatch(Entity.Composition, Query) && (!bFiltered || (PassesEntityFilter(Query.Filters, Entity.Id)
				&& PassesChunkFilter(Query.Filters, Entity.Composition, Entity.SharedValueIndex, Entity.ConstSharedValueIndex)))) ? 1 : 0;
		}
		return Count;
	}

	/** @return the number of handles the query gives as those of its matching entities. */
	int32 GetExpectedNumMatchingHandles(const int32 QueryIndex) const
	{
		return CountMatching(QueryIndex, /*bFiltered=*/Variant == EQueryExecutionModelVariant::MatchingHandlesFiltered);
	}

	/** @return the elements a chunk of an archetype of Composition binds of the ones the query binds. */
	FElementMask GetExpectedBound(const FElementMask Bound, const FElementMask Optional, const FElementMask Composition) const
	{
		return Bound & (Composition | (Variant == EQueryExecutionModelVariant::OptionalsBoundWhenAbsent ? Optional : 0));
	}

	/** @return what GetNumMatchingEntities says of the query. */
	int32 GetExpectedCount(const int32 QueryIndex) const
	{
		return Variant == EQueryExecutionModelVariant::CountsOfLastRun ? Queries[QueryIndex].CountAtLastRun
			: CountMatching(QueryIndex, /*bFiltered=*/!bEngineCountsIgnoreFilters);
	}

	/**
	 * @return the stamp of the chunk fragment bound in a visited chunk.
	 * @param StampOfOwnChunk The stamp of the chunk the listed entities are stored in.
	 * @param StampOfFirstChunk The stamp of the first chunk of their archetype.
	 */
	int32 GetExpectedChunkStamp(const int32 StampOfOwnChunk, const int32 StampOfFirstChunk) const
	{
		return Variant == EQueryExecutionModelVariant::ChunkFragmentPerArchetype ? StampOfFirstChunk : StampOfOwnChunk;
	}

	/** Has the query remember its number of matching entities, as it is after a run. */
	void OnQueryRun(const int32 QueryIndex)
	{
		Queries[QueryIndex].CountAtLastRun = CountMatching(QueryIndex, /*bFiltered=*/!bEngineCountsIgnoreFilters);
	}

	/**
	 * States what the run of a normalized RunQuery step visits, and applies what the run writes and defers.
	 * The entities are as they are before the run when this is called, and as they are once the run's commands are flushed when it returns.
	 */
	void ComputeRun(const FStep& Step, FRunExpectation& Out)
	{
		const FQuery Query = Queries[Step.QueryIndex];
		const int32 FormIndex = static_cast<int32>(Step.Form);
		const bool bFiltersApply = !(Variant == EQueryExecutionModelVariant::ParallelSkipsFilters && IsParallelForm(Step.Form));
		const bool bChunkFilterApplies = bFiltersApply && Variant != EQueryExecutionModelVariant::ChunkFilterIgnored
			&& (!IsCollectionForm(Step.Form) || bEngineAppliesChunkFilterToCollections);
		const bool bEntityFilterApplies = bFiltersApply && Variant != EQueryExecutionModelVariant::EntityFilterIgnored;
		const bool bMatchApplies = !(Variant == EQueryExecutionModelVariant::CollectionIgnoresRequirements && IsCollectionForm(Step.Form));
		const bool bFlushPerCollection = bEngineFlushesBetweenCollections && Step.Form == ERunForm::Collections && Step.bContextFlushes;
		const bool bCollections = IsCollectionForm(Step.Form) && Variant != EQueryExecutionModelVariant::CollectionVisitsWholeQuery;

		// the entities of the first segment, and the compositions of the archetypes of the further ones
		TArray<int32> FirstSegment;
		TSet<int32> ListedTwice;
		if (bCollections)
		{
			for (const int32 Id : Step.Ids)
			{
				if (Entities.Contains(Id))
				{
					const bool bListed = FirstSegment.Contains(Id);
					if (bListed)
					{
						ListedTwice.Add(Id);
					}
					if (!bListed || Variant == EQueryExecutionModelVariant::DuplicatesVisitedTwice)
					{
						FirstSegment.Add(Id);
					}
				}
			}
			for (const int32 Id : Step.WholeArchetypeIds)
			{
				if (const FEntity* Entity = Entities.Find(Id))
				{
					Out.WholeCompositions.AddUnique(Entity->Composition);
				}
			}
		}
		else
		{
			Entities.GenerateKeyArray(FirstSegment);
		}

		// the count of the collections is taken before the run
		int32 NumMatchingOfOwnRanges = 0;
		int32 NumNonMatchingOfOwnRanges = 0;
		int32 NumMatchingOfWholeChunks = 0;
		if (IsCollectionForm(Step.Form))
		{
			TArray<int32> Listed;
			for (const int32 Id : Step.Ids)
			{
				if (const FEntity* Entity = Entities.Find(Id); Entity != nullptr && !Listed.Contains(Id))
				{
					Listed.Add(Id);
					const bool bMatches = DoesMatch(Entity->Composition, Query);
					NumMatchingOfOwnRanges += bMatches ? 1 : 0;
					NumNonMatchingOfOwnRanges += bMatches ? 0 : 1;
				}
			}
			// a variant can leave Out.WholeCompositions empty to change what the run visits, which must not change the count
			TArray<FElementMask> CountedWholeCompositions;
			for (const int32 Id : Step.WholeArchetypeIds)
			{
				if (const FEntity* Entity = Entities.Find(Id))
				{
					CountedWholeCompositions.AddUnique(Entity->Composition);
				}
			}
			for (const TPair<int32, FEntity>& Pair : Entities)
			{
				NumMatchingOfWholeChunks += (CountedWholeCompositions.Contains(Pair.Value.Composition) && DoesMatch(Pair.Value.Composition, Query))
					? 1 : 0;
			}
			Out.CollectionCount = NumMatchingOfOwnRanges + (bEngineCollectionCountSkipsWholeChunks ? 0 : NumMatchingOfWholeChunks)
				+ (Variant == EQueryExecutionModelVariant::CollectionCountCountsAll ? NumNonMatchingOfOwnRanges : 0);
			Coverage.NumCollectionCountsOfWholeChunks += NumMatchingOfWholeChunks > 0 ? 1 : 0;
			Coverage.NumCollectionCountsDecidedByMatch += (NumMatchingOfOwnRanges > 0 && NumNonMatchingOfOwnRanges > 0) ? 1 : 0;
		}
		const int32 NumQueryWouldVisit = CountMatching(Step.QueryIndex, /*bFiltered=*/true);

		bool bChunkFilterRejects = false;
		bool bEntityFilterRejects = false;
		bool bHasNonMatching = false;
		bool bWrites = false;
		bool bWriteRejected = false;
		bool bChangedByCommands = false;
		bool bChangedBetweenCollections = false;
		bool bVisitsTwice = false;
		bool bVisitsListedTwice = false;
		bool bEntityFilterPasses = false;
		int32 NumDistinctVisited = 0;
		// the entities whose commands are pending, and the ones a flush between two collections has moved to another archetype
		TArray<int32> Pending;
		TSet<int32> Moved;

		const int32 NumSegments = bCollections ? 1 + Out.WholeCompositions.Num() : 1;
		for (int32 SegmentIndex = 0; SegmentIndex < NumSegments; ++SegmentIndex)
		{
			TArray<int32> Segment;
			if (SegmentIndex == 0)
			{
				Segment = FirstSegment;
			}
			else
			{
				for (const TPair<int32, FEntity>& Pair : Entities)
				{
					if (Pair.Value.Composition == Out.WholeCompositions[SegmentIndex - 1])
					{
						Segment.Add(Pair.Key);
					}
				}
			}

			for (const int32 Id : Segment)
			{
				FEntity* Entity = Entities.Find(Id);
				if (Entity == nullptr)
				{
					continue;
				}
				FRunExpectation::FVisits& Visits = Out.Visits.FindOrAdd(Id);
				const bool bMatches = DoesMatch(Entity->Composition, Query);
				const bool bChunkPasses = PassesChunkFilter(Query.Filters, Entity->Composition, Entity->SharedValueIndex
					, Entity->ConstSharedValueIndex);
				const bool bHasEntityFilter = Query.Filters.EntityFilter != EEntityFilter::None;
				const bool bEntityPasses = PassesEntityFilter(Query.Filters, Id)
					&& !(bHasEntityFilter && Variant == EQueryExecutionModelVariant::EntityFilterRejectsAll);
				const bool bFiltersPass = (bChunkPasses || !bChunkFilterApplies) && (bEntityPasses || !bEntityFilterApplies);
				if (Moved.Contains(Id))
				{
					// the entity is in this collection's archetype since a flush: whether it is in a chunk the collection lists is the engine's,
					// and it can be visited there only as an entity that matches and that the filters pass
					Visits.Max += ((bMatches || !bMatchApplies) && bFiltersPass) ? 1 : 0;
					continue;
				}
				bHasNonMatching |= !bMatches && bFiltersPass;
				bChunkFilterRejects |= bMatches && !bChunkPasses && bChunkFilterApplies && (bEntityPasses || !bEntityFilterApplies);
				bEntityFilterRejects |= bMatches && (bChunkPasses || !bChunkFilterApplies) && !bEntityPasses;
				const bool bInChunkRun = (bMatches || !bMatchApplies) && (bChunkPasses || !bChunkFilterApplies);
				const bool bVisited = bInChunkRun && (bEntityPasses || !bEntityFilterApplies);
				const FElementMask Writable = Query.GetWritable() & Entity->Composition;
				bWriteRejected |= Step.bWrite && bInChunkRun && !bVisited && Writable != 0;
				if (Step.bWrite && Variant != EQueryExecutionModelVariant::WritesLost
					&& (bVisited || (bInChunkRun && Variant == EQueryExecutionModelVariant::WritesIgnoreEntityFilter)))
				{
					const int32 Payload = MakeWrittenPayload(Id, Step.WriteStamp);
					bWrites |= Writable != 0;
					Entity->IntPayload = (Writable & MakeMask(EElement::FragmentInt)) != 0 ? Payload : Entity->IntPayload;
					Entity->FloatPayload = (Writable & MakeMask(EElement::FragmentFloat)) != 0 ? Payload : Entity->FloatPayload;
				}
				if (!bVisited)
				{
					continue;
				}
				bVisitsListedTwice |= SegmentIndex == 0 && ListedTwice.Contains(Id);
				bEntityFilterPasses |= bHasEntityFilter && bEntityFilterApplies;
				NumDistinctVisited += Visits.Min == 0 ? 1 : 0;
				bVisitsTwice |= Visits.Min > 0;
				++Visits.Min;
				++Visits.Max;
				if (IsDeferredFor(Step, Id, Entity->Composition))
				{
					Pending.AddUnique(Id);
				}
			}

			if (bFlushPerCollection)
			{
				const bool bChanged = ApplyDeferred(Step, Pending, Out, SegmentIndex + 1 < NumSegments ? &Moved : nullptr);
				bChangedByCommands |= bChanged;
				bChangedBetweenCollections |= bChanged && SegmentIndex + 1 < NumSegments;
				Pending.Reset();
			}
		}
		Out.bHeld = !Step.bContextFlushes && Variant != EQueryExecutionModelVariant::DeferredNotHeld;
		Out.bFlushedDuringRun = bChangedBetweenCollections;
		bChangedByCommands |= ApplyDeferred(Step, Pending, Out, nullptr);

		++Coverage.NumRuns[FormIndex];
		Coverage.NumRunsChunkFilterRejects[FormIndex] += bChunkFilterRejects ? 1 : 0;
		Coverage.NumRunsEntityFilterRejects[FormIndex] += bEntityFilterRejects ? 1 : 0;
		if (IsCollectionForm(Step.Form))
		{
			Coverage.NumCollectionRunsWithNonMatching[FormIndex] += bHasNonMatching ? 1 : 0;
			Coverage.NumCollectionRunsNotCoveringQuery[FormIndex] += NumDistinctVisited < NumQueryWouldVisit ? 1 : 0;
			Coverage.NumCollectionRunsWithDuplicates += bVisitsListedTwice ? 1 : 0;
		}
		Coverage.NumRunsVisitingAnEntityTwice += bVisitsTwice ? 1 : 0;
		Coverage.NumRunsEntityFilterPasses += bEntityFilterPasses ? 1 : 0;
		Coverage.NumWritingRuns[FormIndex] += bWrites ? 1 : 0;
		Coverage.NumWritingRunsWithRejectedEntities += bWriteRejected ? 1 : 0;
		Coverage.NumDeferringRuns[static_cast<int32>(Step.DeferKind)][FormIndex] += bChangedByCommands ? 1 : 0;
		Coverage.NumRunsHoldingCommands += (bChangedByCommands && !Step.bContextFlushes) ? 1 : 0;
		Coverage.NumRunsFlushedBetweenCollections += bChangedBetweenCollections ? 1 : 0;
		OnQueryRun(Step.QueryIndex);
	}

	struct FLimitedCall
	{
		int32 FirstChunk = 0;
		int32 NumChunks = 0;
		int32 NumEntities = 0;
	};

	/**
	 * @return the chunks a limited run visits.
	 * @param ChunkCounts The number of entities of each chunk, in the order of an unlimited run.
	 * @param Cursor The chunk after the last one the limited run before this one visited, or 0.
	 */
	FLimitedCall ExpectLimitedCall(const TConstArrayView<int32> ChunkCounts, const int32 Cursor, const int32 Limit) const
	{
		FLimitedCall Call;
		Call.FirstChunk = Variant == EQueryExecutionModelVariant::LimiterRestarts ? 0 : Cursor;
		const int32 EffectiveLimit = Variant == EQueryExecutionModelVariant::LimiterUnlimited ? MAX_int32 : Limit;
		while (Call.NumChunks < ChunkCounts.Num() && Call.NumEntities < EffectiveLimit)
		{
			Call.NumEntities += ChunkCounts[(Call.FirstChunk + Call.NumChunks) % ChunkCounts.Num()];
			++Call.NumChunks;
		}
		return Call;
	}

private:
	/**
	 * Applies the commands deferred for the entities of Ids.
	 * @param OutMoved When set, the entities the commands move to another archetype are added to it.
	 * @return whether an entity changed.
	 */
	bool ApplyDeferred(const FStep& Step, const TConstArrayView<int32> Ids, FRunExpectation& Out, TSet<int32>* OutMoved)
	{
		// the commands flushed between two of the model's segments decide what the run visits, which is not what this variant is to get wrong
		if (Variant == EQueryExecutionModelVariant::DeferredNeverApplied && OutMoved == nullptr)
		{
			return false;
		}
		const FElementMask Tag = MakeMask(Step.DeferElementIndex);
		bool bChanged = false;
		for (const int32 Id : Ids)
		{
			FEntity* Entity = Entities.Find(Id);
			if (Entity == nullptr)
			{
				continue;
			}
			FDeferredChange* Change = Out.Changes.Find(Id);
			if (Change == nullptr)
			{
				Change = &Out.Changes.Add(Id);
				Change->CompositionBefore = Entity->Composition;
				Change->SharedValueIndex = Entity->SharedValueIndex;
				Change->ConstSharedValueIndex = Entity->ConstSharedValueIndex;
			}
			bChanged = true;
			if (Step.DeferKind == EDeferKind::Destroy)
			{
				Change->CompositionAfter = 0;
				Entities.Remove(Id);
				continue;
			}
			Entity->Composition = Step.DeferKind == EDeferKind::AddTag ? (Entity->Composition | Tag) : (Entity->Composition & ~Tag);
			Change->CompositionAfter = Entity->Composition;
			if (OutMoved != nullptr)
			{
				OutMoved->Add(Id);
			}
		}
		return bChanged;
	}
};

struct FQueryExecutionRunResult
{
	/** Empty when the engine agreed with the model. */
	FString Mismatch;
	/** The index, in the replayed list, of the step the mismatch was reported at, or INDEX_NONE. */
	int32 MismatchStepIndex = INDEX_NONE;
	FQueryExecutionCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FQueryExecutionRunResult&);
};
constexpr bool IsEveryFormCounted(const int32 Counts[NumRunForms], const int32 MinCount = 1)
{
	for (int32 FormIndex = 0; FormIndex < NumRunForms; ++FormIndex)
	{
		if (Counts[FormIndex] < MinCount)
		{
			return false;
		}
	}
	return true;
}
constexpr bool IsEveryWholeQueryFormCounted(const int32 Counts[NumRunForms])
{
	return Counts[static_cast<int32>(ERunForm::Plain)] > 0 && Counts[static_cast<int32>(ERunForm::Parallel)] > 0;
}
constexpr bool IsEveryCollectionFormCounted(const int32 Counts[NumRunForms])
{
	return Counts[static_cast<int32>(ERunForm::Collections)] > 0 && Counts[static_cast<int32>(ERunForm::ParallelCollections)] > 0;
}
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("runs queries in every form 20 times")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryFormCounted(Result.Coverage.NumRuns, 20); } },
	{ TEXT("visits 300 entities in every form")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryFormCounted(Result.Coverage.NumVisitedEntities, 300); } },
	{ TEXT("has a chunk filter reject entities that match in every form it applies to")
		, [](const FQueryExecutionRunResult& Result)
		{
			return bEngineAppliesChunkFilterToCollections ? IsEveryFormCounted(Result.Coverage.NumRunsChunkFilterRejects)
				: IsEveryWholeQueryFormCounted(Result.Coverage.NumRunsChunkFilterRejects);
		} },
	{ TEXT("has an entity filter reject entities that match in every form")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryFormCounted(Result.Coverage.NumRunsEntityFilterRejects); } },
	{ TEXT("runs a query over collections that hold entities it does not match, serially and in parallel")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryCollectionFormCounted(Result.Coverage.NumCollectionRunsWithNonMatching); } },
	{ TEXT("runs a query over collections that leave out entities it would visit, serially and in parallel")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryCollectionFormCounted(Result.Coverage.NumCollectionRunsNotCoveringQuery); } },
	{ TEXT("has an entity filter pass entities a run visits")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumRunsEntityFilterPasses > 0; } },
	{ TEXT("runs a query over a collection built from a list that names twice an entity the run visits")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCollectionRunsWithDuplicates > 0; } },
	{ TEXT("runs a query over several collections, over one that is copied and over one that is moved")
		, [](const FQueryExecutionRunResult& Result)
		{
			return Result.Coverage.NumRunsOverSeveralCollections > 0 && Result.Coverage.NumRunsOverOneCollectionCopied > 0
				&& Result.Coverage.NumRunsOverOneCollectionMoved > 0;
		} },
	{ TEXT("visits an entity through two collections of one run")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumRunsVisitingAnEntityTwice > 0; } },
	{ TEXT("changes fragment values through views in every form")
		, [](const FQueryExecutionRunResult& Result) { return IsEveryFormCounted(Result.Coverage.NumWritingRuns); } },
	{ TEXT("has an entity filter keep a writing run from entities whose fragments it would write")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumWritingRunsWithRejectedEntities > 0; } },
	{ TEXT("has runs of every form defer commands of every kind that change entities")
		, [](const FQueryExecutionRunResult& Result)
		{
			for (int32 KindIndex = static_cast<int32>(EDeferKind::AddTag); KindIndex < NumDeferKinds; ++KindIndex)
			{
				if (!IsEveryFormCounted(Result.Coverage.NumDeferringRuns[KindIndex]))
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("defers commands that change entities through a context that does not flush")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumRunsHoldingCommands > 0; } },
	{ TEXT("has commands applied between two collections of a run change entities")
		, [](const FQueryExecutionRunResult& Result)
		{
			return !bEngineFlushesBetweenCollections || Result.Coverage.NumRunsFlushedBetweenCollections > 0;
		} },
	{ TEXT("compares the shared values of a chunk whose listed entities the run's commands all destroyed")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumSharedValueChecksOfDestroyedChunks > 0; } },
	{ TEXT("runs a limited query that matches entities and whose unlimited run visits no chunk")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumLimitedRunsOverNothingMatching > 0; } },
	{ TEXT("visits an entity again that a flush between two collections moved")
		, [](const FQueryExecutionRunResult& Result)
		{
			return !bEngineFlushesBetweenCollections || Result.Coverage.NumRevisitsOfMovedEntities > 0;
		} },
	{ TEXT("counts the matching entities of collections whose ranges stand for whole chunks")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCollectionCountsOfWholeChunks > 0; } },
	{ TEXT("counts the matching entities of collections that hold entities that match and entities that do not")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCollectionCountsDecidedByMatch > 0; } },
	{ TEXT("checks the number of matching entities of a query whose filters reject some of them")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCountsDecidedByFilters > 0; } },
	{ TEXT("checks the number of matching entities of a query 100 times after it changed without the query running")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCountsChangedSinceLastRun >= 100; } },
	{ TEXT("checks the handles of the matching entities of a query that matches some entities and not others")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumSelectiveHandleChecks > 0; } },
	{ TEXT("checks the handles of the matching entities of a query whose filters reject some of them")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumHandleChecksDecidedByFilters > 0; } },
	{ TEXT("visits chunks that bind another chunk fragment than the first chunk of their archetype")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumChunkFragmentsOfLaterChunks > 0; } },
	{ TEXT("visits chunks that have, and chunks that lack, an element required with Optional")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumOptionalsBound > 0 && Result.Coverage.NumOptionalsNotBound > 0; } },
	{ TEXT("has an entity filter pass some and reject others of more entities than a word of its result has bits")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumMixedFilterBatchesOverAWord > 0; } },
	{ TEXT("has the chunk function called for a part of a chunk")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumPartialChunkCalls > 0; } },
	{ TEXT("has limited runs stop at the limit, resume past the first chunk, and go on from the first chunk past the last")
		, [](const FQueryExecutionRunResult& Result)
		{
			return Result.Coverage.NumLimitedCallsStoppedByLimit > 0 && Result.Coverage.NumLimitedCallsResumed > 0
				&& Result.Coverage.NumLimitedCallsWrapping > 0;
		} },
	{ TEXT("has a limited run visit every chunk without starting at the first")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumLimitedCallsCyclingFromMiddle > 0; } },
	{ TEXT("has a limited run resume inside an archetype")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumLimitedResumesInsideArchetype > 0; } },
	{ TEXT("has a compaction move entities to another chunk")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumCompactionsMovingEntities > 0; } },
	{ TEXT("destroys entities and changes the composition of entities")
		, [](const FQueryExecutionRunResult& Result) { return Result.Coverage.NumDestroySteps > 0 && Result.Coverage.NumCompositionChanges > 0; } },
};

/** Turns a seed into a list of steps, with a model of its own to know what there is to run over. */
struct FQueryExecutionStepGenerator
{
	explicit FQueryExecutionStepGenerator(const int32 Seed)
		: Model(EQueryExecutionModelVariant::Reference)
		, RandomStream(Seed)
	{
	}

	TArray<FStep> Generate(const int32 NumSteps)
	{
		TArray<FStep> Steps;
		for (int32 QueryIndex = 0; QueryIndex < NumQueries; ++QueryIndex)
		{
			Steps.Add(MakeConfigureQuery(QueryIndex));
			Apply(Steps.Last());
		}
		while (Steps.Num() < NumSteps)
		{
			FStep Step = MakeStep();
			Step.WriteStamp = Steps.Num();
			Steps.Add(Step);
			Apply(Steps.Last());
			LastKind = Step.Kind;
		}
		return Steps;
	}

private:
	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, 99) < Percent;
	}

	void Apply(const FStep& InStep)
	{
		const FStep Step = FQueryExecutionModel::Normalize(InStep);
		if (!Model.IsValidStep(Step))
		{
			return;
		}
		switch (Step.Kind)
		{
		case EStepKind::CreateEntities:
			Model.CreateEntities(Step);
			break;
		case EStepKind::DestroyEntities:
			Model.DestroyEntities(Step);
			break;
		case EStepKind::ChangeElement:
			Model.ChangeElement(Step);
			break;
		case EStepKind::ConfigureQuery:
			Model.ConfigureQuery(Step);
			break;
		case EStepKind::RunQuery:
		{
			FQueryExecutionModel::FRunExpectation Expectation;
			Model.ComputeRun(Step, Expectation);
			break;
		}
		default:
			break;
		}
	}

	TArray<int32> GetLiveIds() const
	{
		TArray<int32> Ids;
		Model.Entities.GenerateKeyArray(Ids);
		return Ids;
	}

	/** @return up to MaxCount distinct live entities, in random order. */
	TArray<int32> PickLiveSubset(const int32 MaxCount)
	{
		TArray<int32> Subset = GetLiveIds();
		const int32 Count = FMath::Min(Subset.Num(), RandomStream.RandRange(1, MaxCount));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Subset.Swap(Index, RandomStream.RandRange(Index, Subset.Num() - 1));
		}
		Subset.SetNum(Count);
		return Subset;
	}

	FElementMask MakeComposition()
	{
		FElementMask Composition = 0;
		while (Composition == 0)
		{
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				Composition |= Roll(ElementInfos[ElementIndex].CompositionShare) ? MakeMask(ElementIndex) : 0;
			}
		}
		return Composition;
	}

	FStep MakeCreateEntities()
	{
		const TArray<int32> LiveIds = GetLiveIds();
		FStep Step;
		Step.Kind = EStepKind::CreateEntities;
		Step.Composition = MakeComposition();
		Step.FirstId = NextId;
		Step.Count = Roll(25) ? 1 : RandomStream.RandRange(2, MaxBatchSize);
		Step.SharedValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		Step.ConstSharedValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		// most entities join an archetype there is, mostly with the shared values of an entity in it,
		// so that archetypes grow past one chunk of one set of shared values
		if (LiveIds.Num() > 0 && Roll(75))
		{
			const FQueryExecutionModel::FEntity& Joined = Model.Entities.FindChecked(LiveIds[RandomStream.RandRange(0, LiveIds.Num() - 1)]);
			Step.Composition = Joined.Composition;
			if (Roll(70))
			{
				Step.SharedValueIndex = Joined.SharedValueIndex;
				Step.ConstSharedValueIndex = Joined.ConstSharedValueIndex;
			}
		}
		NextId += Step.Count;
		return Step;
	}

	FStep MakeDestroyEntities(const int32 MaxCount)
	{
		FStep Step;
		Step.Kind = EStepKind::DestroyEntities;
		Step.Ids = PickLiveSubset(Roll(35) ? 1 : MaxCount);
		return Step;
	}

	FStep MakeChangeElement()
	{
		FStep Step;
		Step.Kind = EStepKind::ChangeElement;
		do
		{
			Step.ElementIndex = RandomStream.RandRange(0, NumElements - 1);
		} while (ElementInfos[Step.ElementIndex].Kind == EElementKind::ChunkFragment);
		Step.bAdd = Roll(50);
		Step.Ids = PickLiveSubset(Roll(40) ? 1 : 24);
		Step.SharedValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		Step.ConstSharedValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		return Step;
	}

	FStep MakeConfigureQuery(const int32 QueryIndex)
	{
		FStep Step;
		Step.Kind = EStepKind::ConfigureQuery;
		Step.QueryIndex = QueryIndex;

		FElementMask Required = 0;
		FElementMask Bound = 0;
		const int32 FirstRoll = RandomStream.RandRange(0, 99);
		const EPresence FirstPresence = FirstRoll < 55 ? EPresence::All : FirstRoll < 70 ? EPresence::Any : FirstRoll < 90 ? EPresence::Optional
			: EPresence::None;
		const int32 NumRequirements = RandomStream.RandRange(1, 4);
		while (Step.Requirements.Num() < NumRequirements)
		{
			FRequirement Requirement;
			Requirement.ElementIndex = RandomStream.RandRange(0, NumElements - 1);
			// a query that starts with All takes any presence after it, any other is of its first presence alone, as queries commonly are
			Requirement.Presence = (Step.Requirements.Num() == 0 || FirstPresence != EPresence::All) ? FirstPresence
				: static_cast<EPresence>(RandomStream.RandRange(0, NumPresences - 1));
			Requirement.bReadWrite = Roll(60);
			const EElementKind Kind = ElementInfos[Requirement.ElementIndex].Kind;
			const bool bTakesAny = Kind == EElementKind::Fragment || Kind == EElementKind::Tag;
			if ((Required & MakeMask(Requirement.ElementIndex)) != 0 || (Requirement.Presence == EPresence::Any && !bTakesAny))
			{
				continue;
			}
			Required |= MakeMask(Requirement.ElementIndex);
			Bound |= Requirement.Presence != EPresence::None ? MakeMask(Requirement.ElementIndex) : 0;
			Step.Requirements.Add(Requirement);
		}
		// chunk fragments are what tells the chunks of an archetype apart, so many queries bind one
		if (FirstPresence == EPresence::All && (Required & ChunkIntMask) == 0 && Roll(40))
		{
			FRequirement Requirement;
			Requirement.ElementIndex = static_cast<int32>(EElement::ChunkInt);
			Requirement.Presence = EPresence::Optional;
			Requirement.bReadWrite = Roll(50);
			Required |= ChunkIntMask;
			Bound |= ChunkIntMask;
			Step.Requirements.Add(Requirement);
		}

		if (Roll(45))
		{
			const FElementMask ReadableShared = Bound & (SharedIntMask | ConstSharedIntMask);
			const int32 FilterRoll = RandomStream.RandRange(0, 99);
			if (FilterRoll < 8)
			{
				Step.Filters.ChunkFilter = EChunkFilter::RejectAll;
			}
			else if (FilterRoll < 50 && ReadableShared != 0)
			{
				Step.Filters.ChunkFilter = EChunkFilter::SharedValue;
				Step.Filters.ChunkFilterElement = static_cast<int32>((ReadableShared & SharedIntMask) != 0 ? EElement::SharedInt
					: EElement::ConstSharedInt);
				Step.Filters.ChunkFilterValue = RandomStream.RandRange(0, NumSharedValues - 1);
			}
			else
			{
				Step.Filters.ChunkFilter = EChunkFilter::HasElement;
				Step.Filters.ChunkFilterElement = RandomStream.RandRange(0, NumElements - 1);
			}
		}
		if (Roll(45))
		{
			const int32 FilterRoll = RandomStream.RandRange(0, 99);
			Step.Filters.EntityFilter = FilterRoll < 8 ? EEntityFilter::RejectAll : FilterRoll < 55 ? EEntityFilter::Modulo : EEntityFilter::Blocks;
			Step.Filters.EntityFilterDivisor = Step.Filters.EntityFilter == EEntityFilter::Blocks ? RandomStream.RandRange(3, 40)
				: RandomStream.RandRange(2, 7);
			Step.Filters.EntityFilterRemainder = Step.Filters.EntityFilter == EEntityFilter::Blocks ? RandomStream.RandRange(0, 1)
				: RandomStream.RandRange(0, Step.Filters.EntityFilterDivisor - 1);
		}
		return Step;
	}

	/**
	 * Looks for two live entities, the second of the archetype the first moves to when the step's deferred tag command is applied to it,
	 * that the query both visits: with a collection of all the entities of each archetype, in this order,
	 * a flush between the two collections puts the first entity in the archetype of the second collection.
	 */
	bool FindMoveBetweenCollections(const FStep& Step, int32& OutFirstId, int32& OutSecondId) const
	{
		const FQueryExecutionModel::FQuery& Query = Model.Queries[Step.QueryIndex];
		const FElementMask Tag = MakeMask(Step.DeferElementIndex);
		const auto IsVisited = [&Query](const FQueryExecutionModel::FEntity& Entity)
		{
			return FQueryExecutionModel::DoesMatch(Entity.Composition, Query) && FQueryExecutionModel::PassesEntityFilter(Query.Filters, Entity.Id)
				&& FQueryExecutionModel::PassesChunkFilter(Query.Filters, Entity.Composition, Entity.SharedValueIndex, Entity.ConstSharedValueIndex);
		};
		for (const TPair<int32, FQueryExecutionModel::FEntity>& First : Model.Entities)
		{
			if (!IsVisited(First.Value) || !FQueryExecutionModel::IsDeferredFor(Step, First.Key, First.Value.Composition))
			{
				continue;
			}
			const FElementMask Target = Step.DeferKind == EDeferKind::AddTag ? (First.Value.Composition | Tag) : (First.Value.Composition & ~Tag);
			for (const TPair<int32, FQueryExecutionModel::FEntity>& Second : Model.Entities)
			{
				// of the same shared values, so that the moved entity can join the second entity's chunk
				if (Second.Value.Composition == Target && IsVisited(Second.Value) && Second.Value.SharedValueIndex == First.Value.SharedValueIndex
					&& Second.Value.ConstSharedValueIndex == First.Value.ConstSharedValueIndex)
				{
					OutFirstId = First.Key;
					OutSecondId = Second.Key;
					return true;
				}
			}
		}
		return false;
	}

	/** @return a run that visits entities, and writes and defers with an effect when it is to, if a few tries find one. */
	FStep MakeRunQuery()
	{
		FStep Step;
		for (int32 Try = 0; Try < 12; ++Try)
		{
			Step = MakeRunQueryCandidate();
			const FStep Normalized = FQueryExecutionModel::Normalize(Step);
			if (!Model.IsValidStep(Normalized))
			{
				continue;
			}
			FQueryExecutionModel Trial = Model;
			FQueryExecutionModel::FRunExpectation Expectation;
			Trial.ComputeRun(Normalized, Expectation);
			const int32 FormIndex = static_cast<int32>(Normalized.Form);
			const int32 KindIndex = static_cast<int32>(Normalized.DeferKind);
			const bool bDefers = Trial.Coverage.NumDeferringRuns[KindIndex][FormIndex] > Model.Coverage.NumDeferringRuns[KindIndex][FormIndex];
			const bool bWrites = Trial.Coverage.NumWritingRuns[FormIndex] > Model.Coverage.NumWritingRuns[FormIndex];
			if (Expectation.Visits.Num() > 0 && (bDefers || Normalized.DeferKind == EDeferKind::None) && (bWrites || !Normalized.bWrite))
			{
				break;
			}
		}
		return Step;
	}

	FStep MakeRunQueryCandidate()
	{
		FStep Step;
		Step.Kind = EStepKind::RunQuery;
		Step.QueryIndex = RandomStream.RandRange(0, NumQueries - 1);
		const int32 FormRoll = RandomStream.RandRange(0, 99);
		Step.Form = FormRoll < 20 ? ERunForm::Plain : FormRoll < 40 ? ERunForm::Parallel : FormRoll < 72 ? ERunForm::Collections
			: ERunForm::ParallelCollections;
		Step.bWrite = Roll(50);
		Step.bContextFlushes = Roll(65);
		Step.bManagerBuffer = Roll(50);
		Step.bSingleCollectionForm = Roll(70);
		Step.bMoveCollection = Roll(50);
		Step.bAutoBalance = Roll(30);
		if (Roll(45))
		{
			Step.DeferKind = static_cast<EDeferKind>(RandomStream.RandRange(static_cast<int32>(EDeferKind::AddTag), NumDeferKinds - 1));
			Step.DeferElementIndex = FirstTagIndex + RandomStream.RandRange(0, NumTags - 1);
			Step.DeferDivisor = RandomStream.RandRange(1, 5);
			Step.DeferRemainder = RandomStream.RandRange(0, Step.DeferDivisor - 1);
		}

		if (IsCollectionForm(Step.Form))
		{
			const int32 SpecRoll = RandomStream.RandRange(0, 99);
			const bool bBoth = Step.Form == ERunForm::Collections && SpecRoll < 30;
			if (bBoth || SpecRoll < 70)
			{
				Step.Ids = PickLiveSubset(SpecRoll < 10 ? 1 : 80);
				if (Roll(30) && Step.Ids.Num() > 0)
				{
					for (int32 Count = RandomStream.RandRange(1, 4); Count > 0; --Count)
					{
						const int32 Repeated = Step.Ids[RandomStream.RandRange(0, Step.Ids.Num() - 1)];
						Step.Ids.Add(Repeated);
					}
				}
			}
			if (bBoth || SpecRoll >= 70)
			{
				Step.WholeArchetypeIds = PickLiveSubset(Roll(35) ? 1 : 4);
			}

			int32 FirstId = 0;
			int32 SecondId = 0;
			if (Step.Form == ERunForm::Collections && Step.bContextFlushes
				&& (Step.DeferKind == EDeferKind::AddTag || Step.DeferKind == EDeferKind::RemoveTag) && Roll(90)
				&& FindMoveBetweenCollections(Step, FirstId, SecondId))
			{
				Step.Ids.Reset();
				Step.WholeArchetypeIds = { FirstId, SecondId };
			}
			if (Model.DoesFlushEmptyChunksOfLaterCollection(FQueryExecutionModel::Normalize(Step)))
			{
				Step.Ids.Reset();
			}
		}
		return Step;
	}

	FStep MakeRunLimited()
	{
		FStep Step;
		Step.Kind = EStepKind::RunLimited;
		Step.QueryIndex = RandomStream.RandRange(0, NumQueries - 1);
		// a query without an entity filter, if there is one
		for (int32 Offset = 0; Offset < NumQueries; ++Offset)
		{
			const int32 QueryIndex = (Step.QueryIndex + Offset) % NumQueries;
			if (Model.Queries[QueryIndex].Filters.EntityFilter == EEntityFilter::None)
			{
				Step.QueryIndex = QueryIndex;
				break;
			}
		}
		const int32 NumMatching = Model.CountMatching(Step.QueryIndex, /*bFiltered=*/true);
		// a limit close to the number of entities has a call stop near the last chunk, and the next one go around to where it started
		const int32 LimitRoll = RandomStream.RandRange(0, 99);
		Step.Limit = LimitRoll < 15 ? NumMatching + RandomStream.RandRange(1, 10)
			: LimitRoll < 45 ? FMath::Max(1, NumMatching - RandomStream.RandRange(0, 12))
			: RandomStream.RandRange(1, FMath::Max(1, NumMatching / 2));
		Step.NumCalls = RandomStream.RandRange(2, 7);
		return Step;
	}

	FStep MakeStep()
	{
		const int32 NumLive = Model.Entities.Num();
		const int32 StepRoll = RandomStream.RandRange(0, 99);
		// entities that left their chunks are what a compaction has to move
		if ((LastKind == EStepKind::DestroyEntities || LastKind == EStepKind::ChangeElement) && Roll(50))
		{
			FStep Step;
			Step.Kind = EStepKind::Compact;
			return Step;
		}
		if (StepRoll < 15 || NumLive == 0)
		{
			return NumLive < MaxLiveEntities ? MakeCreateEntities() : MakeDestroyEntities(MaxBatchSize);
		}
		if (StepRoll < 22)
		{
			return MakeDestroyEntities(24);
		}
		if (StepRoll < 35)
		{
			return MakeChangeElement();
		}
		if (StepRoll < 41)
		{
			FStep Step;
			Step.Kind = EStepKind::Compact;
			return Step;
		}
		if (StepRoll < 48)
		{
			// mostly queries that visit entities
			FStep Step;
			for (int32 Try = 0; Try < 6; ++Try)
			{
				Step = MakeConfigureQuery(RandomStream.RandRange(0, NumQueries - 1));
				FQueryExecutionModel Trial = Model;
				bool bVisits = false;
				if (Trial.IsValidStep(Step))
				{
					Trial.ConfigureQuery(Step);
					bVisits = Trial.CountMatching(Step.QueryIndex, /*bFiltered=*/true) > 0;
				}
				if (bVisits || Roll(15))
				{
					break;
				}
			}
			return Step;
		}
		if (StepRoll < 58)
		{
			return MakeRunLimited();
		}
		return MakeRunQuery();
	}

	FQueryExecutionModel Model;
	FRandomStream RandomStream;
	int32 NextId = 1;
	EStepKind LastKind = EStepKind::ConfigureQuery;
};

inline TArray<FStep> GenerateSteps(const int32 Seed, const int32 NumSteps = NumStepsPerSeed)
{
	return FQueryExecutionStepGenerator(Seed).Generate(NumSteps);
}

/** Replays a list of steps against an entity manager, queries on it and the model. */
struct FQueryExecutionDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FQueryExecutionDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EQueryExecutionModelVariant Variant)
		: EntityManager(MakeShared<FMassEntityManager>(ManagerOwner))
		, Model(Variant)
		, Seed(InSeed)
	{
		FMassEntityManagerStorageInitParams InitializationParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		EntityManager->Initialize(InitializationParams);
		EntityManager->PostInitialize();

		const UScriptStruct* Types[] = {
			FTestFragment_Int::StaticStruct(),
			FTestFragment_Float::StaticStruct(),
			FTestTag_A::StaticStruct(),
			FTestTag_B::StaticStruct(),
			FTestTag_C::StaticStruct(),
			FTestChunkFragment_Int::StaticStruct(),
			FTestSharedFragment_Int::StaticStruct(),
			FTestConstSharedFragment_Int::StaticStruct(),
		};
		static_assert(UE_ARRAY_COUNT(Types) == NumElements, "Every element has a type, in the order of the enum.");
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			ElementTypes[ElementIndex] = Types[ElementIndex];
		}
		for (int32 ValueIndex = 0; ValueIndex < NumSharedValues; ++ValueIndex)
		{
			SharedFragments[ValueIndex] = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(
				MakeSharedValue(static_cast<int32>(EElement::SharedInt), ValueIndex));
			ConstSharedFragments[ValueIndex] = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(
				MakeSharedValue(static_cast<int32>(EElement::ConstSharedInt), ValueIndex));
		}

		for (FMassEntityQuery& Query : Queries)
		{
			Query.Initialize(EntityManager);
		}
		StampQuery.Initialize(EntityManager);
		StampQuery.AddChunkRequirement(FTestChunkFragment_Int::StaticStruct(), EMassFragmentAccess::ReadWrite, EMassFragmentPresence::All);
		HandlesById.SetNum(MaxEntityId + 1);
	}

	~FQueryExecutionDriver()
	{
		EntityManager->Deinitialize();
	}

	/** Generates the steps of the driver's seed and replays them. */
	FQueryExecutionRunResult Run()
	{
		return Run(GenerateSteps(Seed));
	}

	/** Replays Steps, which can be any subset, in order, of a generated list. */
	FQueryExecutionRunResult Run(const TConstArrayView<FStep> Steps)
	{
		for (StepIndex = 0; StepIndex < Steps.Num() && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			const FStep Step = FQueryExecutionModel::Normalize(Steps[StepIndex]);
			StepName = StepKindNames[static_cast<int32>(Step.Kind)];
			if (!Model.IsValidStep(Step))
			{
				++Model.Coverage.NumNoOpSteps;
				continue;
			}
			ApplyStep(Step);
			CompareAfterStep();
		}
		Result.Coverage = Model.Coverage;
		Result.Coverage.NumMixedFilterBatchesOverAWord = NumMixedFilterBatchesOverAWord.load();
		return Result;
	}

private:
	/** What a query run observed in one call of its chunk function. */
	struct FVisitedChunk
	{
		TArray<FMassEntityHandle> Entities;
		/** The elements the execution context says the chunk's archetype has. */
		FElementMask Composition = 0;
		/** The tags the execution context answers for. */
		FElementMask TagAnswers = 0;
		/** The elements the query binds whose view is not empty, or whose pointer is set. */
		FElementMask BoundElements = 0;
		/** Per fragment the query binds, indexed by EElement, the number of elements of its view. */
		int32 ViewNums[NumElements] = {};
		/** Per fragment the query binds, the first index of its view at which the value is not the one of the listed entity, or INDEX_NONE. */
		int32 FirstWrongViewIndices[NumElements] = {};
		int32 SharedValue = 0;
		int32 ConstSharedValue = 0;
		int32 ChunkStamp = 0;
		/** The number of entities the context's entity iterator went over, or INDEX_NONE when it did not go over them in order. */
		int32 NumIterated = 0;
	};

	/** What the chunk function of a run needs of the step and of the query. */
	struct FRunPlan
	{
		FStep Step;
		FElementMask Bound = 0;
		FElementMask Writable = 0;
	};

	FElementMask ReadComposition(const FMassElementBitSet& BitSet) const
	{
		FElementMask Composition = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Composition |= BitSet.Contains(ElementTypes[ElementIndex]) ? MakeMask(ElementIndex) : 0;
		}
		return Composition;
	}

	/** @return the archetype of Composition, created with small chunks if there is none. */
	FMassArchetypeHandle FindOrCreateArchetype(const FElementMask Composition)
	{
		if (const FMassArchetypeHandle* Handle = Archetypes.Find(Composition))
		{
			return *Handle;
		}
		FMassElementBitSet BitSet;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Composition & MakeMask(ElementIndex)) != 0)
			{
				BitSet.Add(ElementTypes[ElementIndex]);
			}
		}
		FMassArchetypeCreationParams CreationParams;
		CreationParams.ChunkMemorySize = ChunkMemorySize;
		return Archetypes.Add(Composition, EntityManager->CreateArchetype(BitSet, CreationParams));
	}

	int32 FindId(const FMassEntityHandle Handle) const
	{
		const int32* Id = IdsByHandle.Find(Handle);
		return Id ? *Id : INDEX_NONE;
	}

	void WriteFragments(const FMassEntityHandle Handle, const FElementMask Elements, const int32 Payload)
	{
		if ((Elements & MakeMask(EElement::FragmentInt)) != 0)
		{
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value = Payload;
		}
		if ((Elements & MakeMask(EElement::FragmentFloat)) != 0)
		{
			EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value = static_cast<float>(Payload);
		}
	}

	void CreateEntities(const FStep& Step)
	{
		const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Step.Composition);
		FMassArchetypeSharedFragmentValues SharedFragmentValues;
		if ((Step.Composition & SharedIntMask) != 0)
		{
			SharedFragmentValues.Add(SharedFragments[Step.SharedValueIndex]);
		}
		if ((Step.Composition & ConstSharedIntMask) != 0)
		{
			SharedFragmentValues.Add(ConstSharedFragments[Step.ConstSharedValueIndex]);
		}
		SharedFragmentValues.Sort();

		TArray<FMassEntityHandle> NewHandles;
		if (Step.Count == 1)
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetype, SharedFragmentValues));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetype, SharedFragmentValues, Step.Count, NewHandles);
		}
		const TArray<int32> Ids = Model.CreateEntities(Step);
		if (NewHandles.Num() != Ids.Num())
		{
			Fail(FString::Printf(TEXT("%s asked for %d entities, got %d"), MismatchInDriver, Ids.Num(), NewHandles.Num()));
			return;
		}
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			HandlesById[Ids[Index]] = NewHandles[Index];
			IdsByHandle.Add(NewHandles[Index], Ids[Index]);
			WriteFragments(NewHandles[Index], Step.Composition, Ids[Index]);
		}
		MaxCreatedId = FMath::Max(MaxCreatedId, Step.FirstId + Step.Count - 1);
	}

	TArray<FMassEntityHandle> GetHandles(const TConstArrayView<int32> Ids) const
	{
		TArray<FMassEntityHandle> Handles;
		for (const int32 Id : Ids)
		{
			Handles.Add(HandlesById[Id]);
		}
		return Handles;
	}

	void DestroyEntities(const FStep& Step)
	{
		const TArray<FMassEntityHandle> Handles = GetHandles(Model.DestroyEntities(Step));
		if (Handles.Num() == 1)
		{
			EntityManager->DestroyEntity(Handles[0]);
		}
		else if (Handles.Num() > 1)
		{
			EntityManager->BatchDestroyEntities(Handles);
		}
	}

	void ChangeElement(const FStep& Step)
	{
		const FElementMask Element = MakeMask(Step.ElementIndex);
		const EElementKind Kind = ElementInfos[Step.ElementIndex].Kind;
		const UScriptStruct* Type = ElementTypes[Step.ElementIndex];
		const TArray<int32> Ids = Model.ChangeElement(Step);
		if (Ids.Num() == 0)
		{
			return;
		}
		// the archetypes the entities move to get the small chunks of the ones the driver creates
		for (const int32 Id : Ids)
		{
			FindOrCreateArchetype(Model.Entities.FindChecked(Id).Composition);
		}
		const TArray<FMassEntityHandle> Handles = GetHandles(Ids);
		bool bChanged = true;
		if (Kind == EElementKind::SharedFragment)
		{
			bChanged = Step.bAdd ? EntityManager->AddSharedFragmentToEntity(Handles[0], SharedFragments[Step.SharedValueIndex])
				: EntityManager->RemoveSharedFragmentFromEntity(Handles[0], Type);
		}
		else if (Kind == EElementKind::ConstSharedFragment)
		{
			bChanged = Step.bAdd ? EntityManager->AddConstSharedFragmentToEntity(Handles[0], ConstSharedFragments[Step.ConstSharedValueIndex])
				: EntityManager->RemoveConstSharedFragmentFromEntity(Handles[0], Type);
		}
		else if (Handles.Num() == 1)
		{
			if (Step.bAdd)
			{
				EntityManager->AddElementToEntity(Handles[0], Type);
			}
			else
			{
				EntityManager->RemoveElementFromEntity(Handles[0], Type);
			}
		}
		else if (Step.bAdd)
		{
			EntityManager->BatchAddElementToEntities(Handles, Type);
		}
		else
		{
			EntityManager->BatchRemoveElementFromEntities(Handles, Type);
		}
		if (!bChanged)
		{
			Fail(FString::Printf(TEXT("%s the entity manager did not add or remove a shared fragment"), MismatchInDriver));
			return;
		}
		if (Step.bAdd)
		{
			for (int32 Index = 0; Index < Ids.Num(); ++Index)
			{
				WriteFragments(Handles[Index], Element, Ids[Index]);
			}
		}
	}

	void ConfigureQuery(const FStep& Step)
	{
		static constexpr EMassFragmentPresence EnginePresences[] = {
			EMassFragmentPresence::All,
			EMassFragmentPresence::Any,
			EMassFragmentPresence::Optional,
			EMassFragmentPresence::None,
		};
		static_assert(UE_ARRAY_COUNT(EnginePresences) == NumPresences, "Every presence has its counterpart, in the order of the enum.");
		FMassEntityQuery& Query = Queries[Step.QueryIndex];
		Query.Clear();
		for (const FRequirement& Requirement : Step.Requirements)
		{
			const EMassFragmentPresence Presence = EnginePresences[static_cast<int32>(Requirement.Presence)];
			const EMassFragmentAccess Access = Requirement.bReadWrite ? EMassFragmentAccess::ReadWrite : EMassFragmentAccess::ReadOnly;
			const UScriptStruct* Type = ElementTypes[Requirement.ElementIndex];
			switch (ElementInfos[Requirement.ElementIndex].Kind)
			{
			case EElementKind::Fragment:
				Query.AddRequirement(Type, Access, Presence);
				break;
			case EElementKind::Tag:
				Query.AddTagRequirement(Type, Presence);
				break;
			case EElementKind::ChunkFragment:
				Query.AddChunkRequirement(Type, EMassFragmentAccess::ReadOnly, Presence);
				break;
			case EElementKind::SharedFragment:
				Query.AddSharedRequirement(Type, EMassFragmentAccess::ReadOnly, Presence);
				break;
			case EElementKind::ConstSharedFragment:
				Query.AddConstSharedRequirement(Type, Presence);
				break;
			default:
				checkNoEntry();
				break;
			}
		}

		Query.ClearChunkFilter();
		Query.ClearEntityFilter();
		const FFilters Filters = Step.Filters;
		if (Filters.ChunkFilter != EChunkFilter::None)
		{
			Query.SetChunkFilter([this, Filters](const FMassExecutionContext& Context)
				{
					int32 SharedValueIndex = INDEX_NONE;
					int32 ConstSharedValueIndex = INDEX_NONE;
					if (Filters.ChunkFilter == EChunkFilter::SharedValue)
					{
						if (Filters.ChunkFilterElement == static_cast<int32>(EElement::SharedInt))
						{
							const FTestSharedFragment_Int* Fragment = Context.GetSharedFragmentPtr<FTestSharedFragment_Int>();
							SharedValueIndex = Fragment ? Fragment->Value - MakeSharedValue(Filters.ChunkFilterElement, 0) : INDEX_NONE;
						}
						else
						{
							const FTestConstSharedFragment_Int* Fragment = Context.GetConstSharedFragmentPtr<FTestConstSharedFragment_Int>();
							ConstSharedValueIndex = Fragment ? Fragment->Value - MakeSharedValue(Filters.ChunkFilterElement, 0) : INDEX_NONE;
						}
					}
					return FQueryExecutionModel::PassesChunkFilter(Filters, ReadComposition(Context.GetCurrentArchetypeCompositionBitSet())
						, SharedValueIndex, ConstSharedValueIndex);
				});
		}
		if (Filters.EntityFilter != EEntityFilter::None)
		{
			Query.SetEntityFilter([this, Filters](const TConstArrayView<FMassEntityHandle> Entities, FMassEntityFilterBitArray& OutPasses)
				{
					int32 NumPassed = 0;
					for (int32 Index = 0; Index < Entities.Num(); ++Index)
					{
						const bool bPasses = FQueryExecutionModel::PassesEntityFilter(Filters, FindId(Entities[Index]));
						OutPasses[Index] = bPasses;
						NumPassed += bPasses ? 1 : 0;
					}
					if (Entities.Num() > static_cast<int32>(NumBitsPerDWORD) && NumPassed > 0 && NumPassed < Entities.Num())
					{
						++NumMixedFilterBatchesOverAWord;
					}
				});
		}
		Model.ConfigureQuery(Step);
	}

	/**
	 * Has every chunk with a chunk fragment hold a number of its own, and lists the entities of each.
	 * @return the number of chunks.
	 */
	int32 StampChunks()
	{
		StampedChunks.Reset();
		StampsByEntity.Reset();
		FirstStampsByComposition.Reset();
		FMassExecutionContext Context(*EntityManager);
		StampQuery.ForEachEntityChunk(Context, [this](FMassExecutionContext& ChunkContext)
			{
				const int32 Stamp = ++LastChunkStamp;
				ChunkContext.GetMutableChunkFragment<FTestChunkFragment_Int>().Value = Stamp;
				StampedChunks.Add(Stamp, TSet<FMassEntityHandle>(ChunkContext.GetEntities()));
				for (const FMassEntityHandle Handle : ChunkContext.GetEntities())
				{
					StampsByEntity.Add(Handle, Stamp);
				}
				FirstStampsByComposition.FindOrAdd(ReadComposition(ChunkContext.GetCurrentArchetypeCompositionBitSet()), Stamp);
			});
		return StampedChunks.Num();
	}

	/** Records what the execution context of a query run gives the query's chunk function, then writes and defers as the step says. */
	void VisitChunk(FMassExecutionContext& Context, const FRunPlan& Plan, TArray<FVisitedChunk>& OutChunks)
	{
		FVisitedChunk Chunk;
		Chunk.Entities.Append(Context.GetEntities());
		Chunk.Composition = ReadComposition(Context.GetCurrentArchetypeCompositionBitSet());
		Chunk.TagAnswers |= Context.DoesArchetypeHaveTag<FTestTag_A>() ? MakeMask(EElement::TagA) : 0;
		Chunk.TagAnswers |= Context.DoesArchetypeHaveTag<FTestTag_B>() ? MakeMask(EElement::TagB) : 0;
		Chunk.TagAnswers |= Context.DoesArchetypeHaveTag(FTestTag_C::StaticStruct()) ? MakeMask(EElement::TagC) : 0;
		const int32 NumEntities = Chunk.Entities.Num();

		Context.ForEachEntityInChunk([&Chunk](FMassExecutionContext&, const int32 EntityIndex)
			{
				Chunk.NumIterated = (Chunk.NumIterated == EntityIndex) ? Chunk.NumIterated + 1 : INDEX_NONE;
			});

		TArray<int32, TInlineAllocator<128>> Ids;
		for (const FMassEntityHandle Handle : Chunk.Entities)
		{
			Ids.Add(FindId(Handle));
		}

		if ((Plan.Bound & ChunkIntMask) != 0)
		{
			if (const FTestChunkFragment_Int* Fragment = Context.GetChunkFragmentPtr<FTestChunkFragment_Int>())
			{
				Chunk.BoundElements |= ChunkIntMask;
				Chunk.ChunkStamp = Fragment->Value;
			}
		}
		if ((Plan.Bound & SharedIntMask) != 0)
		{
			if (const FTestSharedFragment_Int* Fragment = Context.GetSharedFragmentPtr<FTestSharedFragment_Int>())
			{
				Chunk.BoundElements |= SharedIntMask;
				Chunk.SharedValue = Fragment->Value;
			}
		}
		if ((Plan.Bound & ConstSharedIntMask) != 0)
		{
			if (const FTestConstSharedFragment_Int* Fragment = Context.GetConstSharedFragmentPtr<FTestConstSharedFragment_Int>())
			{
				Chunk.BoundElements |= ConstSharedIntMask;
				Chunk.ConstSharedValue = Fragment->Value;
			}
		}
		for (const EElement Element : { EElement::FragmentInt, EElement::FragmentFloat })
		{
			const int32 ElementIndex = static_cast<int32>(Element);
			Chunk.FirstWrongViewIndices[ElementIndex] = INDEX_NONE;
			if ((Plan.Bound & MakeMask(Element)) == 0)
			{
				continue;
			}
			const TConstArrayView<FMassFragment> View = Context.GetFragmentView(ElementTypes[ElementIndex]);
			Chunk.ViewNums[ElementIndex] = View.Num();
			Chunk.BoundElements |= View.Num() > 0 ? MakeMask(Element) : 0;
			for (int32 ViewIndex = 0; ViewIndex < FMath::Min(View.Num(), NumEntities); ++ViewIndex)
			{
				// an entity the model does not have is reported when the visited entities are compared
				const FQueryExecutionModel::FEntity* Entity = Model.Entities.Find(Ids[ViewIndex]);
				if (Entity == nullptr)
				{
					continue;
				}
				const int32 Payload = Element == EElement::FragmentInt ? static_cast<const FTestFragment_Int*>(View.GetData())[ViewIndex].Value
					: static_cast<int32>(static_cast<const FTestFragment_Float*>(View.GetData())[ViewIndex].Value);
				const int32 ExpectedPayload = Element == EElement::FragmentInt ? Entity->IntPayload : Entity->FloatPayload;
				// a run that visits an entity through two collections finds what it wrote the first time
				const bool bWrittenByThisRun = Plan.Step.bWrite && (Plan.Writable & MakeMask(Element)) != 0
					&& Payload == MakeWrittenPayload(Entity->Id, Plan.Step.WriteStamp);
				const bool bWholeValue = Element == EElement::FragmentInt
					|| static_cast<const FTestFragment_Float*>(View.GetData())[ViewIndex].Value == static_cast<float>(Payload);
				if ((Payload != ExpectedPayload && !bWrittenByThisRun) || !bWholeValue)
				{
					Chunk.FirstWrongViewIndices[ElementIndex] = ViewIndex;
					break;
				}
			}
		}

		if (Plan.Step.bWrite)
		{
			if ((Plan.Writable & Chunk.Composition & MakeMask(EElement::FragmentInt)) != 0)
			{
				const TArrayView<FMassFragment> View = Context.GetMutableFragmentView(ElementTypes[static_cast<int32>(EElement::FragmentInt)]);
				for (int32 ViewIndex = 0; ViewIndex < FMath::Min(View.Num(), NumEntities); ++ViewIndex)
				{
					static_cast<FTestFragment_Int*>(View.GetData())[ViewIndex].Value = MakeWrittenPayload(Ids[ViewIndex], Plan.Step.WriteStamp);
				}
			}
			if ((Plan.Writable & Chunk.Composition & MakeMask(EElement::FragmentFloat)) != 0)
			{
				const TArrayView<FMassFragment> View = Context.GetMutableFragmentView(ElementTypes[static_cast<int32>(EElement::FragmentFloat)]);
				for (int32 ViewIndex = 0; ViewIndex < FMath::Min(View.Num(), NumEntities); ++ViewIndex)
				{
					static_cast<FTestFragment_Float*>(View.GetData())[ViewIndex].Value
						= static_cast<float>(MakeWrittenPayload(Ids[ViewIndex], Plan.Step.WriteStamp));
				}
			}
		}

		if (Plan.Step.DeferKind != EDeferKind::None)
		{
			for (int32 Index = 0; Index < NumEntities; ++Index)
			{
				if (Ids[Index] != INDEX_NONE && FQueryExecutionModel::IsDeferredFor(Plan.Step, Ids[Index], Chunk.Composition))
				{
					Defer(Context.Defer(), Plan.Step, Chunk.Entities[Index]);
				}
			}
		}

		FScopeLock Lock(&VisitedChunksLock);
		OutChunks.Add(MoveTemp(Chunk));
	}

	static void Defer(FMassCommandBuffer& CommandBuffer, const FStep& Step, const FMassEntityHandle Handle)
	{
		if (Step.DeferKind == EDeferKind::Destroy)
		{
			CommandBuffer.DestroyEntity(Handle);
			return;
		}
		const bool bAdd = Step.DeferKind == EDeferKind::AddTag;
		switch (static_cast<EElement>(Step.DeferElementIndex))
		{
		case EElement::TagA:
			bAdd ? CommandBuffer.AddTag<FTestTag_A>(Handle) : CommandBuffer.RemoveTag<FTestTag_A>(Handle);
			break;
		case EElement::TagB:
			bAdd ? CommandBuffer.AddTag<FTestTag_B>(Handle) : CommandBuffer.RemoveTag<FTestTag_B>(Handle);
			break;
		case EElement::TagC:
			bAdd ? CommandBuffer.AddTag<FTestTag_C>(Handle) : CommandBuffer.RemoveTag<FTestTag_C>(Handle);
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	FRunPlan MakePlan(const FStep& Step) const
	{
		FRunPlan Plan;
		Plan.Step = Step;
		Plan.Bound = Model.Queries[Step.QueryIndex].GetBound();
		Plan.Writable = Model.Queries[Step.QueryIndex].GetWritable();
		return Plan;
	}

	/** Compares the handles the query says match with the entities the model says match. */
	void CompareMatchingHandles(const int32 QueryIndex)
	{
		const FQueryExecutionModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
		TArray<FMassEntityHandle> FromCollections;
		const TArray<FMassArchetypeEntityCollection> Collections = Queries[QueryIndex].CreateMatchingEntitiesCollection();
		for (const FMassArchetypeEntityCollection& Collection : Collections)
		{
			Collection.ExportEntityHandles(FromCollections);
		}
		int32 NumExpected = 0;
		for (const TArray<FMassEntityHandle>& Handles : { Queries[QueryIndex].GetMatchingEntityHandles(), FromCollections })
		{
			TSet<int32> Listed;
			for (const FMassEntityHandle Handle : Handles)
			{
				const int32 Id = FindId(Handle);
				const FQueryExecutionModel::FEntity* Entity = Model.Entities.Find(Id);
				bool bAlreadyListed = false;
				Listed.Add(Id, &bAlreadyListed);
				if (Entity == nullptr || bAlreadyListed || !FQueryExecutionModel::DoesMatch(Entity->Composition, ModelQuery))
				{
					Fail(FString::Printf(TEXT("%s lists entity %d, which the model does not match, or twice"), MismatchInMatchingHandles, Id));
					return;
				}
			}
			NumExpected = Model.GetExpectedNumMatchingHandles(QueryIndex);
			if (Listed.Num() != NumExpected)
			{
				Fail(FString::Printf(TEXT("%s expected %d entities, got %d"), MismatchInMatchingHandles, NumExpected, Listed.Num()));
				return;
			}
		}
		Model.Coverage.NumSelectiveHandleChecks += (NumExpected > 0 && NumExpected < Model.Entities.Num()) ? 1 : 0;
		Model.Coverage.NumHandleChecksDecidedByFilters += Model.CountMatching(QueryIndex, /*bFiltered=*/true) != NumExpected ? 1 : 0;
	}

	/** Runs the query as the step says, and @return what its chunk function was called with. */
	TArray<FVisitedChunk> ExecuteRun(const FStep& Step, int32& OutCollectionCount, TSharedPtr<FMassCommandBuffer>& OutOwnBuffer)
	{
		TArray<FVisitedChunk> Chunks;
		const FRunPlan Plan = MakePlan(Step);
		FMassEntityQuery& Query = Queries[Step.QueryIndex];
		const FMassExecuteFunction ChunkFunction = [this, &Plan, &Chunks](FMassExecutionContext& Context)
		{
			VisitChunk(Context, Plan, Chunks);
		};

		TArray<FMassArchetypeEntityCollection> Collections;
		if (IsCollectionForm(Step.Form))
		{
			TArray<FMassEntityHandle> Handles;
			bool bHasDuplicates = false;
			for (const int32 Id : Step.Ids)
			{
				if (Model.Entities.Contains(Id))
				{
					bHasDuplicates |= Handles.Contains(HandlesById[Id]);
					Handles.Add(HandlesById[Id]);
				}
			}
			if (Handles.Num() > 0)
			{
				UE::Mass::Utils::CreateEntityCollections(*EntityManager, Handles, bHasDuplicates ? FMassArchetypeEntityCollection::FoldDuplicates
					: FMassArchetypeEntityCollection::NoDuplicates, Collections);
			}
			TArray<FElementMask> WholeCompositions;
			for (const int32 Id : Step.WholeArchetypeIds)
			{
				const FQueryExecutionModel::FEntity* Entity = Model.Entities.Find(Id);
				if (Entity != nullptr && !WholeCompositions.Contains(Entity->Composition))
				{
					WholeCompositions.Add(Entity->Composition);
					Collections.Emplace(EntityManager->GetArchetypeForEntity(HandlesById[Id]));
				}
			}
			OutCollectionCount = Query.GetNumMatchingEntities(Collections);
		}

		FMassExecutionContext Context = Step.bManagerBuffer ? EntityManager->CreateExecutionContext(0.f) : FMassExecutionContext(*EntityManager);
		if (!Step.bManagerBuffer)
		{
			OutOwnBuffer = MakeShared<FMassCommandBuffer>();
			Context.SetDeferredCommandBuffer(OutOwnBuffer);
		}
		Context.SetFlushDeferredCommands(Step.bContextFlushes);
		const FMassEntityQuery::EParallelExecutionFlags Flags = FMassEntityQuery::EParallelExecutionFlags::Force
			| (Step.bAutoBalance ? FMassEntityQuery::EParallelExecutionFlags::AutoBalance : FMassEntityQuery::EParallelExecutionFlags::Default);

		switch (Step.Form)
		{
		case ERunForm::Plain:
			Query.ForEachEntityChunk(Context, ChunkFunction);
			break;
		case ERunForm::Parallel:
			Query.ParallelForEachEntityChunk(Context, ChunkFunction, Flags);
			break;
		case ERunForm::Collections:
			if (Collections.Num() == 1 && Step.bSingleCollectionForm)
			{
				if (Step.bMoveCollection)
				{
					++Model.Coverage.NumRunsOverOneCollectionMoved;
					Query.ForEachEntityChunk(MoveTemp(Collections[0]), Context, ChunkFunction);
				}
				else
				{
					++Model.Coverage.NumRunsOverOneCollectionCopied;
					Query.ForEachEntityChunk(Collections[0], Context, ChunkFunction);
				}
			}
			else
			{
				Model.Coverage.NumRunsOverSeveralCollections += Collections.Num() > 1 ? 1 : 0;
				Query.ForEachEntityChunkInCollections(Collections, Context, ChunkFunction);
			}
			break;
		case ERunForm::ParallelCollections:
			Query.ParallelForEachEntityChunkInCollection(Collections, Context, ChunkFunction, Flags);
			break;
		default:
			checkNoEntry();
			break;
		}
		return Chunks;
	}

	/** @return the elements of a live entity, or 0 when the entity manager does not have it. */
	FElementMask ReadEntityComposition(const int32 Id) const
	{
		const FMassEntityHandle Handle = HandlesById[Id];
		return EntityManager->IsEntityValid(Handle)
			? ReadComposition(EntityManager->GetArchetypeComposition(EntityManager->GetArchetypeForEntity(Handle)).GetElementsBitSet()) : 0;
	}

	/** Compares the entities a run visited with the ones the model says it visits. */
	void CompareVisits(const FStep& Step, const TConstArrayView<FVisitedChunk> Chunks, const FQueryExecutionModel::FRunExpectation& Expectation)
	{
		const int32 FormIndex = static_cast<int32>(Step.Form);
		FQueryExecutionCoverage& Coverage = Model.Coverage;
		TMap<int32, int32> NumVisits;
		for (const FVisitedChunk& Chunk : Chunks)
		{
			for (const FMassEntityHandle Handle : Chunk.Entities)
			{
				const int32 Id = FindId(Handle);
				const FQueryExecutionModel::FRunExpectation::FVisits* Visits = Expectation.Visits.Find(Id);
				if (Visits == nullptr || Visits->Max == 0)
				{
					Fail(FString::Printf(TEXT("%s, entity %d (%s)"), MismatchExtraEntity, Id, *Handle.DebugGetDescription()));
					return;
				}
				++NumVisits.FindOrAdd(Id);
			}
		}
		for (const TPair<int32, FQueryExecutionModel::FRunExpectation::FVisits>& Pair : Expectation.Visits)
		{
			const int32 Num = NumVisits.FindRef(Pair.Key);
			if (Num == 0 && Pair.Value.Min > 0)
			{
				Fail(FString::Printf(TEXT("%s, entity %d"), MismatchMissingEntity, Pair.Key));
				return;
			}
			if (Num < Pair.Value.Min || Num > Pair.Value.Max)
			{
				Fail(FString::Printf(TEXT("%s of entity %d to be %d to %d, got %d"), MismatchVisitCount, Pair.Key, Pair.Value.Min, Pair.Value.Max
					, Num));
				return;
			}
			Coverage.NumRevisitsOfMovedEntities += Num > Pair.Value.Min ? 1 : 0;
			Coverage.NumVisitedEntities[FormIndex] += Num;
		}
	}

	/**
	 * Compares what each chunk of a run exposed with what the model says.
	 * @param Expectation What the model says of the run, or of the unlimited run of the query for a limited run.
	 */
	void CompareChunks(const TConstArrayView<FVisitedChunk> Chunks, const FQueryExecutionModel::FRunExpectation& Expectation
		, const FElementMask Bound, const FElementMask Optional)
	{
		FQueryExecutionCoverage& Coverage = Model.Coverage;
		for (const FVisitedChunk& Chunk : Chunks)
		{
			const int32 NumEntities = Chunk.Entities.Num();
			if (NumEntities == 0)
			{
				Fail(FString::Printf(TEXT("%s visits a chunk without entities"), MismatchInChunks));
				return;
			}
			if (Chunk.NumIterated != NumEntities)
			{
				Fail(FString::Printf(TEXT("%s the entity iterator does not go over the %d entities in order"), MismatchInChunks, NumEntities));
				return;
			}
			if (Chunk.TagAnswers != (Chunk.Composition & AllTags))
			{
				Fail(FString::Printf(TEXT("%s the context answers for tags %s in a chunk of %s"), MismatchInChunks
					, *DescribeElements(Chunk.TagAnswers), *DescribeElements(Chunk.Composition)));
				return;
			}
			bool bListsFlushedEntity = false;
			bool bListsLiveEntity = false;
			bool bListsDestroyedEntity = false;
			for (const FMassEntityHandle Handle : Chunk.Entities)
			{
				const int32 Id = FindId(Handle);
				const FQueryExecutionModel::FDeferredChange* Change = Expectation.Changes.Find(Id);
				const FQueryExecutionModel::FEntity* Entity = Model.Entities.Find(Id);
				// an entity the run's commands changed is visited as it was, or as it is when the commands were applied during the run
				const bool bAsItWas = Change ? Chunk.Composition == Change->CompositionBefore : (Entity && Chunk.Composition == Entity->Composition);
				const bool bAsItIs = Change && Expectation.bFlushedDuringRun && Chunk.Composition == Change->CompositionAfter;
				bListsFlushedEntity |= !bAsItWas && bAsItIs;
				if (!bAsItWas && !bAsItIs)
				{
					Fail(FString::Printf(TEXT("%s entity %d is visited in a chunk of %s"), MismatchInChunks, Id
						, *DescribeElements(Chunk.Composition)));
					return;
				}
				// an entity the run's commands destroyed is not the model's any more: its values are the ones kept with its change
				const bool bKnown = Entity != nullptr || Change != nullptr;
				const int32 SharedValueIndex = Entity ? Entity->SharedValueIndex : Change ? Change->SharedValueIndex : 0;
				const int32 ConstSharedValueIndex = Entity ? Entity->ConstSharedValueIndex : Change ? Change->ConstSharedValueIndex : 0;
				bListsLiveEntity |= Entity != nullptr;
				bListsDestroyedEntity |= Entity == nullptr && Change != nullptr;
				if (bKnown && (((Chunk.BoundElements & SharedIntMask) != 0
						&& Chunk.SharedValue != MakeSharedValue(static_cast<int32>(EElement::SharedInt), SharedValueIndex))
					|| ((Chunk.BoundElements & ConstSharedIntMask) != 0
						&& Chunk.ConstSharedValue != MakeSharedValue(static_cast<int32>(EElement::ConstSharedInt), ConstSharedValueIndex))))
				{
					Fail(FString::Printf(TEXT("%s the chunk of entity %d binds the shared value %d and the const shared value %d")
						, MismatchInChunks, Id, Chunk.SharedValue, Chunk.ConstSharedValue));
					return;
				}
			}
			Coverage.NumSharedValueChecksOfDestroyedChunks += (!bListsLiveEntity && bListsDestroyedEntity
				&& (Chunk.BoundElements & (SharedIntMask | ConstSharedIntMask)) != 0) ? 1 : 0;
			if (Chunk.BoundElements != Model.GetExpectedBound(Bound, Optional, Chunk.Composition))
			{
				Fail(FString::Printf(TEXT("%s expected %s of a chunk of %s to be bound, got %s"), MismatchInChunks
					, *DescribeElements(Model.GetExpectedBound(Bound, Optional, Chunk.Composition)), *DescribeElements(Chunk.Composition)
					, *DescribeElements(Chunk.BoundElements)));
				return;
			}
			Coverage.NumOptionalsBound += (Optional & Bound & Chunk.Composition) != 0 ? 1 : 0;
			Coverage.NumOptionalsNotBound += (Optional & Bound & ~Chunk.Composition) != 0 ? 1 : 0;
			for (const EElement Element : { EElement::FragmentInt, EElement::FragmentFloat })
			{
				const int32 ElementIndex = static_cast<int32>(Element);
				if ((Chunk.BoundElements & MakeMask(Element)) == 0)
				{
					continue;
				}
				if (Chunk.ViewNums[ElementIndex] != NumEntities)
				{
					Fail(FString::Printf(TEXT("%s expected the view of %s to have %d elements, got %d"), MismatchInChunks
						, ElementInfos[ElementIndex].Name, NumEntities, Chunk.ViewNums[ElementIndex]));
					return;
				}
				if (Chunk.FirstWrongViewIndices[ElementIndex] != INDEX_NONE)
				{
					Fail(FString::Printf(TEXT("%s element %d of %d of the view of %s does not hold the value of entity %d"), MismatchInChunks
						, Chunk.FirstWrongViewIndices[ElementIndex], NumEntities, ElementInfos[ElementIndex].Name
						, FindId(Chunk.Entities[Chunk.FirstWrongViewIndices[ElementIndex]])));
					return;
				}
			}

			// a chunk that lists an entity as a flush during the run left it holds entities that flush moved in: it is not a stamped one any more
			if ((Chunk.BoundElements & ChunkIntMask) != 0 && !bListsFlushedEntity)
			{
				const int32 FirstStamp = FirstStampsByComposition.FindRef(Chunk.Composition);
				const int32 OwnStamp = StampsByEntity.FindRef(Chunk.Entities[0]);
				const int32 ExpectedStamp = Model.GetExpectedChunkStamp(OwnStamp, FirstStamp);
				const TSet<FMassEntityHandle>* StampedEntities = StampedChunks.Find(ExpectedStamp);
				const bool bListsStampedEntities = StampedEntities != nullptr
					&& !Chunk.Entities.ContainsByPredicate([StampedEntities](const FMassEntityHandle Handle)
						{
							return !StampedEntities->Contains(Handle);
						});
				if (Chunk.ChunkStamp != ExpectedStamp || !bListsStampedEntities)
				{
					Fail(FString::Printf(TEXT("%s a chunk of %s that lists entity %d binds the chunk fragment stamped %d"), MismatchInChunkFragment
						, *DescribeElements(Chunk.Composition), FindId(Chunk.Entities[0]), Chunk.ChunkStamp));
					return;
				}
				Coverage.NumChunkFragmentsOfLaterChunks += OwnStamp != FirstStamp ? 1 : 0;
				Coverage.NumPartialChunkCalls += NumEntities < StampedEntities->Num() ? 1 : 0;
			}
		}
	}

	void RunQuery(const FStep& Step)
	{
		StampChunks();
		const FElementMask Bound = Model.Queries[Step.QueryIndex].GetBound();
		const FElementMask Optional = Model.Queries[Step.QueryIndex].Get(EPresence::Optional);

		int32 CollectionCount = 0;
		TSharedPtr<FMassCommandBuffer> OwnBuffer;
		const TArray<FVisitedChunk> Chunks = ExecuteRun(Step, CollectionCount, OwnBuffer);

		FQueryExecutionModel::FRunExpectation Expectation;
		Model.ComputeRun(Step, Expectation);

		// what the entities the commands change are before the buffer is flushed, which it has to be before the driver returns
		TArray<FElementMask, TInlineAllocator<64>> CompositionsBeforeFlush;
		for (const TPair<int32, FQueryExecutionModel::FDeferredChange>& Pair : Expectation.Changes)
		{
			CompositionsBeforeFlush.Add(ReadEntityComposition(Pair.Key));
		}
		if (OwnBuffer.IsValid())
		{
			EntityManager->FlushCommands(OwnBuffer);
		}
		else
		{
			EntityManager->FlushCommands();
		}

		CompareVisits(Step, Chunks, Expectation);
		if (Result.Mismatch.IsEmpty())
		{
			CompareChunks(Chunks, Expectation, Bound, Optional);
		}
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}
		if (IsCollectionForm(Step.Form) && CollectionCount != Expectation.CollectionCount)
		{
			Fail(FString::Printf(TEXT("%s expected %d matching entities in the collections, got %d"), MismatchInCollectionCount
				, Expectation.CollectionCount, CollectionCount));
			return;
		}
		int32 ChangeIndex = 0;
		for (const TPair<int32, FQueryExecutionModel::FDeferredChange>& Pair : Expectation.Changes)
		{
			const FElementMask Expected = Expectation.bHeld ? Pair.Value.CompositionBefore : Pair.Value.CompositionAfter;
			if (CompositionsBeforeFlush[ChangeIndex] != Expected)
			{
				Fail(FString::Printf(TEXT("%s expected entity %d to be of %s when the run returns, as its command is %s, got %s")
					, MismatchInDeferred, Pair.Key, *DescribeElements(Expected), Expectation.bHeld ? TEXT("held") : TEXT("applied")
					, *DescribeElements(CompositionsBeforeFlush[ChangeIndex])));
				return;
			}
			++ChangeIndex;
		}
	}

	void RunLimited(const FStep& Step)
	{
		// the order of the chunks is the one of an unlimited run, which is compared with the model like any other
		FStep UnlimitedStep;
		UnlimitedStep.Kind = EStepKind::RunQuery;
		UnlimitedStep.QueryIndex = Step.QueryIndex;
		StampChunks();
		int32 CollectionCount = 0;
		TSharedPtr<FMassCommandBuffer> OwnBuffer;
		const TArray<FVisitedChunk> Order = ExecuteRun(UnlimitedStep, CollectionCount, OwnBuffer);
		FQueryExecutionModel::FRunExpectation Expectation;
		Model.ComputeRun(UnlimitedStep, Expectation);
		const FElementMask Bound = Model.Queries[Step.QueryIndex].GetBound();
		const FElementMask Optional = Model.Queries[Step.QueryIndex].Get(EPresence::Optional);
		CompareVisits(UnlimitedStep, Order, Expectation);
		if (Result.Mismatch.IsEmpty())
		{
			CompareChunks(Order, Expectation, Bound, Optional);
		}
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}
		if (Order.Num() == 0)
		{
			// the unlimited run visits no chunk, so no limited call may visit one
			const FRunPlan EmptyPlan = MakePlan(UnlimitedStep);
			UE::Mass::FExecutionLimiter EmptyLimiter(Step.Limit);
			for (int32 CallIndex = 0; CallIndex < Step.NumCalls; ++CallIndex)
			{
				TArray<FVisitedChunk> Chunks;
				FMassExecutionContext Context(*EntityManager);
				Queries[Step.QueryIndex].ForEachEntityChunk(Context, EmptyLimiter, [this, &EmptyPlan, &Chunks](FMassExecutionContext& ChunkContext)
					{
						VisitChunk(ChunkContext, EmptyPlan, Chunks);
					});
				if (Chunks.Num() > 0)
				{
					Fail(FString::Printf(TEXT("%s expected call %d of %d, limited to %d entities, to visit no chunk like the unlimited run")
						TEXT(", got %d chunks")
						, MismatchInLimitedRun, CallIndex, Step.NumCalls, Step.Limit, Chunks.Num()));
					return;
				}
			}
			Model.Coverage.NumLimitedRunsOverNothingMatching += Model.CountMatching(Step.QueryIndex, /*bFiltered=*/false) > 0 ? 1 : 0;
			return;
		}

		TArray<int32> ChunkCounts;
		TMap<FMassEntityHandle, int32> ChunkIndices;
		for (int32 ChunkIndex = 0; ChunkIndex < Order.Num(); ++ChunkIndex)
		{
			ChunkCounts.Add(Order[ChunkIndex].Entities.Num());
			ChunkIndices.Add(Order[ChunkIndex].Entities[0], ChunkIndex);
		}
		const int32 NumChunks = Order.Num();
		// chunks that follow each other and are of one composition are of one archetype
		const auto IsInArchetypeOfPrevious = [&Order](const int32 ChunkIndex)
		{
			return ChunkIndex > 0 && Order[ChunkIndex].Composition == Order[ChunkIndex - 1].Composition;
		};

		const FRunPlan Plan = MakePlan(UnlimitedStep);
		FQueryExecutionCoverage& Coverage = Model.Coverage;
		UE::Mass::FExecutionLimiter Limiter(Step.Limit);
		int32 Cursor = 0;
		for (int32 CallIndex = 0; CallIndex < Step.NumCalls; ++CallIndex)
		{
			TArray<FVisitedChunk> Chunks;
			FMassExecutionContext Context(*EntityManager);
			Queries[Step.QueryIndex].ForEachEntityChunk(Context, Limiter, [this, &Plan, &Chunks](FMassExecutionContext& ChunkContext)
				{
					VisitChunk(ChunkContext, Plan, Chunks);
				});
			CompareChunks(Chunks, Expectation, Bound, Optional);
			if (!Result.Mismatch.IsEmpty())
			{
				return;
			}

			const FQueryExecutionModel::FLimitedCall Call = Model.ExpectLimitedCall(ChunkCounts, Cursor, Step.Limit);
			const int32* FirstVisited = Chunks.Num() > 0 ? ChunkIndices.Find(Chunks[0].Entities[0]) : nullptr;
			const bool bResumesInside = CallIndex > 0 && NumChunks > 1 && IsInArchetypeOfPrevious(Call.FirstChunk);
			Coverage.NumLimitedResumesInsideArchetype += bResumesInside ? 1 : 0;
			bool bAsExpected = Chunks.Num() == Call.NumChunks;
			for (int32 Index = 0; Index < Call.NumChunks && bAsExpected; ++Index)
			{
				const FVisitedChunk& Expected = Order[(Call.FirstChunk + Index) % NumChunks];
				bAsExpected = Chunks[Index].Entities == Expected.Entities;
			}
			if (!bAsExpected)
			{
				Fail(FString::Printf(TEXT("%s expected call %d of %d, limited to %d entities, to visit %d of the %d chunks from chunk %d on")
					TEXT(", got %d chunks from chunk %d on"), MismatchInLimitedRun, CallIndex, Step.NumCalls, Step.Limit, Call.NumChunks, NumChunks
					, Call.FirstChunk, Chunks.Num(), FirstVisited ? *FirstVisited : INDEX_NONE));
				return;
			}
			++Coverage.NumLimitedCalls;
			Coverage.NumLimitedCallsStoppedByLimit += Call.NumChunks < NumChunks ? 1 : 0;
			Coverage.NumLimitedCallsResumed += Call.FirstChunk > 0 ? 1 : 0;
			Coverage.NumLimitedCallsWrapping += Call.FirstChunk + Call.NumChunks > NumChunks ? 1 : 0;
			Coverage.NumLimitedCallsCyclingFromMiddle += (Call.FirstChunk > 0 && Call.NumChunks == NumChunks) ? 1 : 0;
			Cursor = (Call.FirstChunk + Call.NumChunks) % NumChunks;
		}
	}

	void Compact()
	{
		// the collection of one entity names the chunk the entity is in
		const auto GetChunkIndices = [this]()
		{
			TArray<int32> ChunkIndices;
			for (const TPair<int32, FQueryExecutionModel::FEntity>& Pair : Model.Entities)
			{
				const FMassEntityHandle Handle = HandlesById[Pair.Key];
				const FMassArchetypeEntityCollection Collection(EntityManager->GetArchetypeForEntity(Handle), MakeArrayView(&Handle, 1)
					, FMassArchetypeEntityCollection::NoDuplicates);
				ChunkIndices.Add(Collection.GetRanges()[0].ChunkIndex);
			}
			return ChunkIndices;
		};
		const TArray<int32> ChunkIndicesBefore = GetChunkIndices();
		EntityManager->DoEntityCompaction(/*TimeAllowed=*/60.);
		Model.Coverage.NumCompactionsMovingEntities += GetChunkIndices() != ChunkIndicesBefore ? 1 : 0;
		StampChunks();
	}

	void ApplyStep(const FStep& Step)
	{
		switch (Step.Kind)
		{
		case EStepKind::CreateEntities:
			CreateEntities(Step);
			break;
		case EStepKind::DestroyEntities:
			DestroyEntities(Step);
			break;
		case EStepKind::ChangeElement:
			ChangeElement(Step);
			break;
		case EStepKind::Compact:
			Compact();
			break;
		case EStepKind::ConfigureQuery:
			ConfigureQuery(Step);
			break;
		case EStepKind::RunQuery:
			RunQuery(Step);
			break;
		case EStepKind::RunLimited:
			RunLimited(Step);
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	/** Compares, after every step, the entities, their fragments and what every query says of its matching entities with the model. */
	void CompareAfterStep()
	{
		for (int32 Id = 1; Id <= MaxCreatedId && Result.Mismatch.IsEmpty(); ++Id)
		{
			if (!HandlesById[Id].IsSet())
			{
				continue;
			}
			const FQueryExecutionModel::FEntity* Entity = Model.Entities.Find(Id);
			const FElementMask Composition = ReadEntityComposition(Id);
			if (Composition != (Entity ? Entity->Composition : 0))
			{
				Fail(FString::Printf(TEXT("%s expected entity %d to be of %s, got %s"), MismatchInWorldState, Id
					, *DescribeElements(Entity ? Entity->Composition : 0), *DescribeElements(Composition)));
			}
		}
		for (const TPair<int32, FQueryExecutionModel::FEntity>& Pair : Model.Entities)
		{
			if (!Result.Mismatch.IsEmpty())
			{
				return;
			}
			const FQueryExecutionModel::FEntity& Entity = Pair.Value;
			const FMassEntityHandle Handle = HandlesById[Pair.Key];
			if ((Entity.Composition & MakeMask(EElement::FragmentInt)) != 0
				&& EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value != Entity.IntPayload)
			{
				Fail(FString::Printf(TEXT("%s expected the Int fragment of entity %d to hold %d, got %d"), MismatchInFragmentValues, Pair.Key
					, Entity.IntPayload, EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value));
			}
			else if ((Entity.Composition & MakeMask(EElement::FragmentFloat)) != 0
				&& EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value != static_cast<float>(Entity.FloatPayload))
			{
				Fail(FString::Printf(TEXT("%s expected the Float fragment of entity %d to hold %d, got %f"), MismatchInFragmentValues, Pair.Key
					, Entity.FloatPayload, EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value));
			}
		}
		for (int32 QueryIndex = 0; QueryIndex < NumQueries && Result.Mismatch.IsEmpty(); ++QueryIndex)
		{
			if (!Model.Queries[QueryIndex].bConfigured)
			{
				continue;
			}
			const int32 ExpectedCount = Model.GetExpectedCount(QueryIndex);
			const int32 Count = Queries[QueryIndex].GetNumMatchingEntities();
			const bool bHasMatching = Queries[QueryIndex].HasMatchingEntities();
			// HasMatchingEntities is documented to tell whether a matching archetype has entities, whatever the filters
			if (Count != ExpectedCount || bHasMatching != (Model.CountMatching(QueryIndex, /*bFiltered=*/false) > 0))
			{
				Fail(FString::Printf(TEXT("%s expected query %d to have %d matching entities, got %d, and HasMatchingEntities says %d")
					, MismatchInCounts, QueryIndex, ExpectedCount, Count, bHasMatching));
			}
			const int32 FreshCount = Model.CountMatching(QueryIndex, /*bFiltered=*/false);
			Model.Coverage.NumCountsDecidedByFilters += Model.CountMatching(QueryIndex, /*bFiltered=*/true) != FreshCount ? 1 : 0;
			Model.Coverage.NumCountsChangedSinceLastRun += Model.Queries[QueryIndex].CountAtLastRun != FreshCount ? 1 : 0;
			if (Result.Mismatch.IsEmpty())
			{
				CompareMatchingHandles(QueryIndex);
			}
		}
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, %s: %s"), Seed, StepIndex, StepName, *Description);
			Result.MismatchStepIndex = StepIndex;
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	const UScriptStruct* ElementTypes[NumElements];
	/** The shared and the const shared fragments entities are given, indexed by value. */
	FSharedStruct SharedFragments[NumSharedValues];
	FConstSharedStruct ConstSharedFragments[NumSharedValues];
	FMassEntityQuery Queries[NumQueries];
	/** Visits every chunk that has a chunk fragment, to write to it. */
	FMassEntityQuery StampQuery;
	/** The archetypes the driver created, by their composition. */
	TMap<FElementMask, FMassArchetypeHandle> Archetypes;
	/** The handle of every entity the driver created, indexed by the entity's id. */
	TArray<FMassEntityHandle> HandlesById;
	TMap<FMassEntityHandle, int32> IdsByHandle;
	/** The entities of every chunk that has a chunk fragment, by the number StampChunks last wrote to the fragment. */
	TMap<int32, TSet<FMassEntityHandle>> StampedChunks;
	/** The number StampChunks last wrote to the chunk fragment of the chunk each entity is stored in. */
	TMap<FMassEntityHandle, int32> StampsByEntity;
	/** The number StampChunks last wrote to the first chunk it visited of each archetype, by the archetype's composition. */
	TMap<FElementMask, int32> FirstStampsByComposition;
	FQueryExecutionModel Model;
	FQueryExecutionRunResult Result;
	/** Guards the chunks a parallel run records. */
	FCriticalSection VisitedChunksLock;
	std::atomic<int32> NumMixedFilterBatchesOverAWord{ 0 };
	const TCHAR* StepName = TEXT("");
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 MaxCreatedId = 0;
	int32 LastChunkStamp = 0;
};

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::QueryExecutionModel
