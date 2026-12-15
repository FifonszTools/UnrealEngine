// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Algo/Sort.h"
#include "HAL/PlatformTLS.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityCollection.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityUtils.h"
#include "Mass/ExecutionContext.h"
#include "Mass/TestableEnsures.h"
#include "MassArchetypeData.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"
#include "Tests/WarnFilterScope.h"

//-----------------------------------------------------------------------------
// Model-based test of entity collections: of the ranges FMassArchetypeEntityCollection builds from entity handles,
// of the per archetype collections UE::Mass::FEntityCollection groups its handles into and caches, and of what both report as up to date.
// FEntityCollectionModel states, per live entity, its archetype, per archetype, what was done to it,
// and per collection the test keeps, what it was built from.
// FEntityCollectionDriver applies a seeded random sequence of entity creation, destruction, moves between archetypes, compaction,
// collection building and collection use to an entity manager of its own and to two models,
// and reports the first collection, query run or batch operation that disagrees with the model.
// The first model follows the variant under test and says what to expect.
// The second always follows the reference rules and is all the driver goes by, so every variant generates the sequence Reference does.
// The model is given where each archetype keeps its entities, read from the archetype's index of them, and the capacity and number of
// its chunks, and the order a collection of handles stores its handles in, once it stores the handles the model expects.
// It takes nothing else from the entity manager, and never asks a collection what it covers.
// The driver counts the stale handles a collection reports from the warnings the reports are logged as inside a test scope.
//
// The rules the model states, for a collection of one archetype:
// - built from handles, it covers the entities of the archetype that the set handles name by their index, a handle of a destroyed
//   entity whose index another entity of the archetype reuses included, and drops every other handle
// - where DO_ENSURE is set, building it from handles reports every handle of a destroyed entity whose index an entity of the archetype
//   reuses, once each time it is given, and no other handle
// - when duplicates are folded, an entity named more than once is covered once
// - its ranges are the longest runs of entities at consecutive places of one chunk, sorted by chunk and place, none empty
// - built to gather all, it has one range per chunk of the archetype, each open ended
// - appending a collection of other entities of the archetype gives the ranges of both, sorted
// - it is out of date exactly when, since it was built, an entity was removed from its archetype, destroyed or moved out,
//   or a compaction changed where the archetype keeps an entity or how many chunks it has
// - exporting its handles, and a query run over it, give its entities in the order of its ranges,
//   one query visit per range that covers an entity, given the entities of that range
// - a batch destruction or a batch tag change over it touches its entities and no other
// and for a collection of handles:
// - it stores every handle it is given, and the handles of every collection appended to it
// - appending handles drops the cached collections
// - a collection appended to it is cached when the cached collections were up to date, the collection is up to date,
//   and it shares no entity with the cached collection of its archetype, which its ranges are then merged into;
//   otherwise the cached collections are dropped and duplicates are folded from then on;
//   a collection without ranges appended to it changes nothing
// - it is up to date when the cached collections cover the stored handles and each of them is up to date
// - asked for up to date collections, it keeps the cached ones when it is up to date, and otherwise groups the handles of live
//   entities by archetype into one collection each
// - removing duplicates leaves each live entity's handle once, drops the handles of destroyed entities,
//   and reports whether it dropped any handle, which is what the function returns where its documentation names duplicates only;
//   it does nothing when no duplicates are possible and it is not forced
//
// Not covered: collections with a payload, collections of entities without an archetype, ranges given as such,
// the order of the stored handles, the order of the per archetype collections, out of date collections handed to
// a query, a batch operation or an export, or appended without handles, duplicates in a collection declared to have none,
// a collection of handles built from handles that name an entity twice, appended a collection with open ended ranges,
// or appended handles along with a collection without ranges, the overlap test of an open ended range,
// ConsumeArchetypeCollections, parallel execution, archetype groups, shared fragments, sparse elements,
// compactions that run out of time part-way.
//-----------------------------------------------------------------------------
/**
 * Whether the reports of stale handles can be counted, which is when the model is held to them.
 * The report is compiled in where DO_ENSURE is set.
 * Where neither UE_BUILD_SHIPPING nor UE_BUILD_TEST is set, a test scope turns it into a warning per report, which the driver counts.
 * In the other builds it stays an ensure, which reports once per process.
 */
#define UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS (DO_ENSURE && !UE_BUILD_SHIPPING && !UE_BUILD_TEST)
/**
 * Whether the driver builds no collection from a handle the model says is reported as stale.
 * Where the report is compiled in and cannot be counted it is an ensure, which fails the test that raises it.
 * The driver then gives the handle of the entity that reuses the index in its place, which gives the same collection.
 */
#define UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES (DO_ENSURE && !UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS)

namespace UE::Mass::ModelTests::EntityCollectionModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 4000;
constexpr int32 MinVisitedEntitiesPerSeed = 1000;
/** The smallest chunk an archetype can have, so that a few dozen entities take several chunks. */
constexpr int32 ChunkMemorySize = 1024;
constexpr int32 NumTags = 2;
/** One archetype per set of tags: bit N of an archetype's index says whether it has tag N. */
constexpr int32 NumArchetypes = 1 << NumTags;
constexpr int32 AllTags = NumArchetypes - 1;
/**
 * A creation step creates entities below this many live entities only.
 * A batch started below it can end above it, and the entities created to add a chunk to an archetype are not held to it.
 */
constexpr int32 MaxLiveEntities = 240;
constexpr int32 MaxBatchSize = 24;
constexpr int32 MaxHandlesPerInput = 36;
/** The number of handles of destroyed entities the driver keeps to pick from. */
constexpr int32 MaxDestroyedHandles = 64;
/** The collections of one archetype the driver keeps across steps. */
constexpr int32 NumHeldCollections = 4;
/** The collections of handles the driver keeps across steps. */
constexpr int32 NumEntityCollections = 3;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range changes a collection of handles.
 * With no live entity a roll in the Destroy or Move band creates entities,
 * and at MaxLiveEntities or more a roll in the Create band destroys some.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 14;
constexpr int32 StepRollEndDestroy = 22;
constexpr int32 StepRollEndMove = 32;
constexpr int32 StepRollEndCompact = 36;
constexpr int32 StepRollEndBuildHeld = 48;
constexpr int32 StepRollEndUseHeld = 60;

/** A change of a collection of handles rolls a number in [0, 100) as well; the rest of the range replaces the collection by a new one. */
constexpr int32 ChangeRollEndAddHandle = 6;
constexpr int32 ChangeRollEndAppendHandles = 16;
constexpr int32 ChangeRollEndAppendCollection = 34;
constexpr int32 ChangeRollEndAppendHandlesWithCollection = 42;
constexpr int32 ChangeRollEndRemoveDuplicates = 51;
constexpr int32 ChangeRollEndMarkDirty = 54;
constexpr int32 ChangeRollEndQueryUpToDate = 67;
constexpr int32 ChangeRollEndFetch = 86;

/**
 * A use of a held collection that is up to date rolls a number in [0, 100); the rest of the range appends another collection to it.
 * A held collection built from handles that has no ranges is always appended to.
 * A held collection with open ended ranges rolls GrowGatherAllShare first.
 */
constexpr int32 UseRollEndVisit = 30;
constexpr int32 UseRollEndDestroy = 45;
constexpr int32 UseRollEndMove = 60;

/** A new collection of one archetype rolls a number in [0, 100); the rest of the range builds it from an array of handles. */
constexpr int32 BuildRollEndGatherAll = 10;
constexpr int32 BuildRollEndSingleHandle = 30;

/**
 * Each handle of an input rolls a number in [0, 100); the rest of the range gives a handle that is not set.
 * The first band repeats a handle picked before, where the input may name an entity twice, and belongs to the second band otherwise.
 * A band that has nothing to pick from gives its rolls to the next one.
 */
constexpr int32 HandleRollEndRepeat = 12;
constexpr int32 HandleRollEndOfArchetype = 70;
constexpr int32 HandleRollEndLive = 84;
constexpr int32 HandleRollEndDestroyed = 96;

/** The chance, in percent, that an input has no handle. */
constexpr int32 NoHandleShare = 8;
/** The chance, in percent, that an input has one handle. */
constexpr int32 OneHandleShare = 14;
/** The chance, in percent, that a collection built from an array of handles folds duplicates. */
constexpr int32 FoldDuplicatesShare = 55;
/** The chance, in percent, that a step creates, destroys or moves one entity and not a batch. */
constexpr int32 SingleEntityShare = 30;
/** The chance, in percent, that a batch destruction is given handles, and not a collection of one archetype. */
constexpr int32 DestroyByHandlesShare = 45;
/** The chance, in percent, that a collection is handed over by moving it and not by copying it. */
constexpr int32 MoveCollectionShare = 50;
/** The chance, in percent, that a collection appended to a collection of handles is a held one that is up to date, when there is one. */
constexpr int32 AppendHeldShare = 40;
/** The chance, in percent, that a collection appended along with handles is a held one that is out of date, when there is one. */
constexpr int32 AppendOutOfDateShare = 50;
/** The chance, in percent, that a collection appended to a collection of handles is one without an archetype. */
constexpr int32 AppendEmptyShare = 12;
/**
 * The chance, in percent, that a collection of handles is asked for up to date collections right before a collection is appended to it,
 * for the append to find cached collections that are up to date.
 */
constexpr int32 FetchBeforeAppendShare = 50;
/** Like FetchBeforeAppendShare, before the collection of handles is asked whether it is up to date. */
constexpr int32 FetchBeforeQueryShare = 30;
/**
 * The chance, in percent, that a collection of handles is asked for up to date collections right after it merged a collection
 * appended without handles into a cached one, for it to serve cached collections that grouping its handles would not give.
 */
constexpr int32 FetchAfterMergeShare = 100;
/**
 * The chance, in percent, that a step that does nothing but ask for up to date collections
 * picks a collection of handles that would serve such cached ones.
 */
constexpr int32 FetchUncoalescedShare = 80;
/**
 * The chance, in percent, that a duplicate removal picks a collection of handles
 * that can hold no duplicates and stores a handle of no live entity.
 */
constexpr int32 RemovalWithoutDuplicatesShare = 50;
/**
 * The chance, in percent, that the use of a held collection with open ended ranges creates entities of its archetype
 * until the archetype has another chunk, and appends a collection built from handles none of which names an entity it covers.
 */
constexpr int32 GrowGatherAllShare = 90;
/**
 * The chance, in percent, that a collection appended to a collection of handles whose cached collections went out of date
 * is of an archetype none of them is of.
 */
constexpr int32 AppendBesideStaleCacheShare = 60;
/** The chance, in percent, that duplicates are removed by force. */
constexpr int32 ForcedRemovalShare = 40;
/** The chance, in percent, that the collections a collection of handles was asked for are handed to a batch operation. */
constexpr int32 BatchOverFetchedShare = 25;
/** The chance, in percent, that a batch operation over collections destroys the entities and does not move them. */
constexpr int32 BatchDestroysShare = 50;

/**
 * A new collection of handles rolls a number in [0, 100); the rest of the range builds it from handles and their collection.
 * The FromDestroyedHandles band gives it handles of destroyed entities and asks it for up to date collections right away.
 */
constexpr int32 NewRollEndDefault = 15;
constexpr int32 NewRollEndFromCollection = 40;
constexpr int32 NewRollEndFromHandles = 60;
constexpr int32 NewRollEndFromDestroyedHandles = 82;
constexpr int32 MaxDestroyedHandlesPerInput = 4;
/** The chance, in percent, that the handle of a live entity follows the handles of destroyed entities a new collection of handles is given. */
constexpr int32 LiveHandleLastShare = 50;

/** A run of entities in one chunk, as the model states it. */
struct FModelRange
{
	int32 ChunkIndex = 0;
	/** The place in the chunk of the first entity. */
	int32 Start = 0;
	/** The number of entities, or 0 for every entity of the chunk from Start on. */
	int32 Length = 0;

	bool operator==(const FModelRange& Other) const
	{
		return ChunkIndex == Other.ChunkIndex && Start == Other.Start && Length == Other.Length;
	}

	bool operator<(const FModelRange& Other) const
	{
		return ChunkIndex != Other.ChunkIndex ? ChunkIndex < Other.ChunkIndex : (Start != Other.Start ? Start < Other.Start : Length < Other.Length);
	}
};

/** Where an archetype keeps its entities: what the model is given, and all it takes from the entity manager. */
struct FArchetypeLayout
{
	int32 NumEntitiesPerChunk = 1;
	int32 NumChunks = 0;
	/** By the index of an entity's handle, the entity's position: its chunk times NumEntitiesPerChunk plus its place in the chunk. */
	TMap<int32, int32> Positions;
	/** The entity at each position. */
	TMap<int32, FMassEntityHandle> Entities;

	bool IsSameAs(const FArchetypeLayout& Other) const
	{
		return NumChunks == Other.NumChunks && Positions.OrderIndependentCompareEqual(Other.Positions);
	}
};

/** What was done to an archetype since the run started. */
struct FArchetypeHistory
{
	/** Entities destroyed in the archetype or moved out of it. */
	int32 NumRemovals = 0;
	/** Entities created in the archetype or moved into it. */
	int32 NumAdditions = 0;
	/** Compactions that changed where the archetype keeps an entity, or how many chunks it has. */
	int32 NumReorderingCompactions = 0;
};

/** What the model says of one FMassArchetypeEntityCollection. */
struct FModelArchetypeCollection
{
	/** INDEX_NONE for a collection without an archetype. */
	int32 ArchetypeIndex = INDEX_NONE;
	TArray<FModelRange> Ranges;
	/** The entities the collection was built to cover, in the order of Ranges. */
	TArray<FMassEntityHandle> Entities;
	/** The history of the archetype when the collection was built. */
	FArchetypeHistory HistoryAtBuild;
	/** Whether the collection was built to gather all of its archetype, which gives it no range when the archetype has no chunk. */
	bool bBuiltToGatherAll = false;

	/** @return whether a range is open ended, and covers whatever its chunk holds from its start on. */
	bool HasOpenEndedRanges() const
	{
		return Ranges.ContainsByPredicate([](const FModelRange& Range) { return Range.Length == 0; });
	}
};

/** What the model says of one UE::Mass::FEntityCollection. */
struct FModelEntityCollection
{
	TArray<FMassEntityHandle> Handles;
	TArray<FModelArchetypeCollection> Cached;
	bool bCachedCoverHandles = true;
	bool bMayHoldDuplicates = false;
};

enum class EEntityCollectionModelVariant : uint8
{
	Reference,
	/** Known-bad: an entity named twice by the handles a collection is built from is covered twice, whether duplicates are folded or not. */
	FoldKeepsDuplicates,
	/** Known-bad: a range goes on into the next chunk when the entities at the end of one and the start of the next are both covered. */
	RangesCrossChunkEnds,
	/** Known-bad: every covered entity has a range of its own. */
	EveryEntityOwnRange,
	/** The last of the variants that differ from Reference in the ranges of a collection built from handles alone. */
	LastRangeRuleVariant = EveryEntityOwnRange,
	/** Known-bad: removing an entity from an archetype leaves the collections of the archetype up to date. */
	RemovalKeepsCollectionsUpToDate,
	/** Known-bad: adding an entity to an archetype puts the collections of the archetype out of date. */
	AdditionOutdatesCollections,
	/** Known-bad: a compaction that changes where an archetype keeps its entities leaves the collections of the archetype up to date. */
	CompactionKeepsCollectionsUpToDate,
	/** Known-bad: handles appended to a collection of handles that has cached collections leave them cached. */
	AppendedHandlesKeepCache,
	/** Known-bad: a collection of handles asked whether it is up to date does not look at whether its cached collections are. */
	UpToDateIgnoresArchetypes,
	/** Known-bad: a collection of handles asked for up to date collections hands out cached ones that are out of date. */
	FetchServesStaleCache,
	/** Known-bad: grouping the stored handles by archetype covers an entity once per handle that names it. */
	GroupingKeepsDuplicates,
	/** Known-bad: a collection appended to a collection of handles is merged into the cached one of its archetype though they share entities. */
	OverlappingAppendMerged,
	/** Known-bad: any collection appended to a collection of handles drops the cached collections. */
	DisjointAppendDropsCache,
	/** Known-bad: removing duplicates keeps the handles of destroyed entities. */
	UpdateKeepsDeadHandles,
	/**
	 * Differs from what the function returns: removing duplicates reports dropped handles only when an entity was named twice.
	 * The function returns whether it removed any handle, a handle of a destroyed entity included, and the model follows that,
	 * where the function's documentation names duplicates only.
	 */
	UpdateReportsOnlyDuplicates,
	/** Known-bad: a batch destruction over a collection destroys nothing. */
	CollectionDestroyKeepsEntities,
	/** Known-bad: a query run over a collection visits every entity of the collection's archetype. */
	QueryVisitsWholeArchetype,
	/** Known-bad: a query run over a collection hands an entity at the end of one range to the call made for the next range, or the reverse. */
	QueryVisitsSplitElsewhere,
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	/** Known-bad: building a collection from a handle of a destroyed entity whose index an entity of the archetype reuses reports nothing. */
	StaleHandlesGoUnreported,
	/** Known-bad: building a collection reports every handle of a destroyed entity, one whose index names no entity of the archetype included. */
	DroppedHandlesReported,
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	MAX
};

struct FKnownBadVariant
{
	EEntityCollectionModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch the comparison of what the variant gets wrong reports. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInRanges = TEXT(": expected ranges ");
constexpr const TCHAR* MismatchInBuiltRanges = TEXT("built collection: expected ranges ");
constexpr const TCHAR* MismatchUnexpectedlyOutOfDate = TEXT("to be up to date: 1, got 0");
constexpr const TCHAR* MismatchUnexpectedlyUpToDate = TEXT("to be up to date: 0, got 1");
constexpr const TCHAR* MismatchNoneCached = TEXT("cached collections: there are none, the model expects");
constexpr const TCHAR* MismatchSomeCached = TEXT("cached collections: the model expects none, there are");
constexpr const TCHAR* MismatchInUpToDateQuery = TEXT("up to date query: expected 1, got 0");
constexpr const TCHAR* MismatchInGrouping = TEXT("grouped collections: ");
constexpr const TCHAR* MismatchInStoredHandles = TEXT("stored handles: ");
constexpr const TCHAR* MismatchInRemovalReport = TEXT("duplicate removal: expected it to report dropped handles: 0, got 1");
constexpr const TCHAR* MismatchDestroyedEntity = TEXT("entity state: expected a live entity");
constexpr const TCHAR* MismatchExtraVisit = TEXT("visited entities: visits an entity the model does not expect");
constexpr const TCHAR* MismatchMissingVisit = TEXT("visited entities: does not visit an entity the model expects");
constexpr const TCHAR* MismatchInVisitSplit = TEXT("visited entities: expected call ");
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
constexpr const TCHAR* MismatchUnexpectedStaleReports = TEXT("stale handle reports: more than the model expects");
constexpr const TCHAR* MismatchMissingStaleReports = TEXT("stale handle reports: fewer than the model expects");
/** How the report of a stale handle starts. */
constexpr const TCHAR* StaleHandleReportStart = TEXT("Building an entity collection from a stale entity handle");
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EEntityCollectionModelVariant::FoldKeepsDuplicates, TEXT("covering an entity once per handle that names it"), MismatchInBuiltRanges },
	{ EEntityCollectionModelVariant::RangesCrossChunkEnds, TEXT("whose ranges go on into the next chunk"), MismatchInBuiltRanges },
	{ EEntityCollectionModelVariant::EveryEntityOwnRange, TEXT("giving every entity a range of its own"), MismatchInBuiltRanges },
	{ EEntityCollectionModelVariant::RemovalKeepsCollectionsUpToDate, TEXT("whose collections stay up to date when an entity is removed")
		, MismatchUnexpectedlyOutOfDate },
	{ EEntityCollectionModelVariant::AdditionOutdatesCollections, TEXT("whose collections go out of date when an entity is added")
		, MismatchUnexpectedlyUpToDate },
	{ EEntityCollectionModelVariant::CompactionKeepsCollectionsUpToDate, TEXT("whose collections stay up to date when a compaction moves entities")
		, MismatchUnexpectedlyOutOfDate },
	{ EEntityCollectionModelVariant::AppendedHandlesKeepCache, TEXT("keeping the cached collections when handles are appended")
		, MismatchNoneCached },
	{ EEntityCollectionModelVariant::UpToDateIgnoresArchetypes, TEXT("reporting cached collections that are out of date as up to date")
		, MismatchInUpToDateQuery },
	{ EEntityCollectionModelVariant::FetchServesStaleCache, TEXT("handing out cached collections that are out of date"), MismatchInGrouping },
	{ EEntityCollectionModelVariant::GroupingKeepsDuplicates, TEXT("grouping an entity once per stored handle that names it")
		, MismatchInGrouping },
	{ EEntityCollectionModelVariant::OverlappingAppendMerged, TEXT("merging an appended collection that shares entities with the cached one")
		, MismatchNoneCached },
	{ EEntityCollectionModelVariant::DisjointAppendDropsCache, TEXT("dropping the cached collections at every appended collection")
		, MismatchSomeCached },
	{ EEntityCollectionModelVariant::UpdateKeepsDeadHandles, TEXT("keeping the handles of destroyed entities when duplicates are removed")
		, MismatchInStoredHandles },
	{ EEntityCollectionModelVariant::UpdateReportsOnlyDuplicates, TEXT("reporting no dropped handle when only destroyed entities were dropped")
		, MismatchInRemovalReport },
	{ EEntityCollectionModelVariant::CollectionDestroyKeepsEntities, TEXT("whose batch destruction over a collection destroys nothing")
		, MismatchDestroyedEntity },
	{ EEntityCollectionModelVariant::QueryVisitsWholeArchetype, TEXT("whose query runs over a collection visit the whole archetype")
		, MismatchMissingVisit },
	{ EEntityCollectionModelVariant::QueryVisitsSplitElsewhere, TEXT("whose query runs split the entities between their calls elsewhere")
		, MismatchInVisitSplit },
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	{ EEntityCollectionModelVariant::StaleHandlesGoUnreported, TEXT("reporting no handle of a destroyed entity whose index is reused")
		, MismatchUnexpectedStaleReports },
	{ EEntityCollectionModelVariant::DroppedHandlesReported, TEXT("reporting the handles of destroyed entities whose index names no entity")
		, MismatchMissingStaleReports },
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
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
constexpr int32 NumRangeRuleVariants = static_cast<int32>(EEntityCollectionModelVariant::LastRangeRuleVariant);
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(EEntityCollectionModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

/** What the generated sequence exercised: every count is of cases in which the entity manager and the model agreed. */
struct FEntityCollectionCoverage
{
	/**
	 * Per known-bad variant up to LastRangeRuleVariant, indexed by the variant less one,
	 * the collections built from handles for which its rules give other ranges than those of Reference.
	 */
	int32 NumBuildsToldApart[NumRangeRuleVariants] = {};
	/**
	 * Collections built from one handle, by a constructor that takes one, that cover its entity.
	 * Indexed by whether the constructor was given the archetype handle to move from.
	 */
	int32 NumSingleHandleBuildsKept[2] = {};
	/** Like NumSingleHandleBuildsKept, for a handle the collection drops. */
	int32 NumSingleHandleBuildsDropped[2] = {};
	int32 NumArrayBuildsOfNoHandle = 0;
	/** Collections built from an array of one handle that cover its entity. */
	int32 NumArrayBuildsOfOneHandleKept = 0;
	/** Like NumArrayBuildsOfOneHandleKept, for a handle the collection drops. */
	int32 NumArrayBuildsOfOneHandleDropped = 0;
	/** Collections built from several handles declared free of duplicates. */
	int32 NumBuildsWithoutDuplicates = 0;
	/** Collections built from handles that name an entity twice. */
	int32 NumBuildsFoldingDuplicates = 0;
	/** Collections built from handles that name an entity three times or more. */
	int32 NumBuildsFoldingRepeatedDuplicates = 0;
	/** Collections built from several handles that include one of a live entity of another archetype. */
	int32 NumBuildsDroppingForeignHandles = 0;
	/** Collections built from several handles that include one of a destroyed entity whose index names no entity of the archetype. */
	int32 NumBuildsDroppingDestroyedHandles = 0;
	/** Collections built from several handles that include one that is not set. */
	int32 NumBuildsDroppingUnsetHandles = 0;
	/**
	 * Entities of its archetype that a collection covers for handles of destroyed entities whose index they reuse,
	 * with no handle of their own among the handles it was built from.
	 */
	int32 NumDestroyedHandlesNamingAnotherEntity = 0;
	/**
	 * Collections built from one handle, by a constructor that takes one or from an array of one,
	 * which is of a destroyed entity whose index an entity of the archetype reuses.
	 */
	int32 NumBuildsOfOneStaleHandle = 0;
	/** Collections built from several handles of which one or more are of destroyed entities whose index an entity of the archetype reuses. */
	int32 NumBuildsOfSeveralHandlesWithStale = 0;
	/** Like NumBuildsOfSeveralHandlesWithStale, for two such handles or more. */
	int32 NumBuildsWithSeveralStaleHandles = 0;
	/** Collections built from handles that cover an entity, with no handle of a destroyed entity whose index an entity of the archetype reuses. */
	int32 NumBuildsCoveringWithoutStaleHandle = 0;
	/** Collections built to gather all of an archetype that has entities. */
	int32 NumGatherAllBuilds = 0;
	/** Collections appended to a collection of the same archetype that has ranges. */
	int32 NumRangeAppends = 0;
	/** Collections with ranges appended to a collection of the same archetype that has open ended ranges. */
	int32 NumRangeAppendsToGatherAll = 0;
	/** Collections with ranges appended to a collection of the same archetype that has none. */
	int32 NumRangeAppendsToNoRanges = 0;
	/** Held collections that were up to date and went out of date when an entity was removed from their archetype. */
	int32 NumHeldOutdatedByRemoval = 0;
	/** Held collections that stayed up to date when entities were added to their archetype. */
	int32 NumHeldKeptThroughAdditions = 0;
	/** Held collections that were up to date and went out of date at a compaction. */
	int32 NumHeldOutdatedByCompaction = 0;
	/** Held collections that stayed up to date at a compaction. */
	int32 NumHeldKeptThroughCompaction = 0;
	/** Handles appended to a collection of handles that had cached collections. */
	int32 NumAppendsOverCachedCollections = 0;
	/** Collections of handles asked whether they are up to date when a cached collection had gone out of date. */
	int32 NumUpToDateQueriesAfterArchetypeChange = 0;
	/** Collections of handles asked whether they are up to date that had cached collections and were. */
	int32 NumUpToDateQueriesOfValidCache = 0;
	/** Collections of handles asked for up to date collections when a cached collection had gone out of date. */
	int32 NumFetchesAfterArchetypeChange = 0;
	/** Collections of handles asked for up to date collections that served cached ones grouping their handles would not give. */
	int32 NumFetchesServedFromCache = 0;
	/** Groupings of stored handles that name an entity twice. */
	int32 NumGroupingsFoldingDuplicates = 0;
	/** Groupings of stored handles none of which is of a live entity. */
	int32 NumGroupingsWithoutLiveEntity = 0;
	/** Groupings of several stored handles of which only the last is of a live entity. */
	int32 NumGroupingsOfLastHandleAlone = 0;
	int32 NumGroupingsOfSeveralArchetypes = 0;
	/**
	 * Groupings of stored handles that, in their order,
	 * have two handles of live entities of one archetype with no handle of a live entity between them.
	 */
	int32 NumGroupingsStayingInArchetype = 0;
	/** Groupings of stored handles that, in their order, come back to an archetype after handles of another. */
	int32 NumGroupingsReturningToArchetype = 0;
	/** Collections appended to a collection of handles that cached them, with no cached collection of their archetype. */
	int32 NumCollectionsStored = 0;
	/** Collections appended to a collection of handles that merged them into the cached collection of their archetype. */
	int32 NumCollectionsMerged = 0;
	/** Collections appended to a collection of handles that share entities with the cached collection of their archetype. */
	int32 NumOverlappingAppends = 0;
	/**
	 * Up to date collections appended to a collection of handles whose cached collections covered its handles and had gone out of date,
	 * none of them of the archetype of the appended one.
	 */
	int32 NumAppendsOverStaleCache = 0;
	/** Collections without an archetype appended to a collection of handles, which takes nothing from them. */
	int32 NumAppendsWithoutArchetype = 0;
	/** Collections of an archetype that have no ranges appended to a collection of handles, which takes nothing from them. */
	int32 NumAppendsWithoutRanges = 0;
	/** Collections appended along with their handles that were cached. */
	int32 NumAppendsWithHandlesCached = 0;
	/** Collections appended along with handles that were out of date. */
	int32 NumAppendsWithHandlesOutOfDate = 0;
	/** Duplicate removals that dropped a handle of an entity named twice. */
	int32 NumRemovalsOfDuplicates = 0;
	/** Duplicate removals that dropped a handle of a destroyed entity. */
	int32 NumRemovalsOfDestroyedHandles = 0;
	/** Duplicate removals that dropped handles of destroyed entities and no other. */
	int32 NumRemovalsOfDestroyedHandlesAlone = 0;
	/** Duplicate removals that dropped a handle of a destroyed entity along with a duplicate or a handle that is not set. */
	int32 NumRemovalsOfDestroyedHandlesWithOthers = 0;
	/** Duplicate removals that dropped a handle that is not set. */
	int32 NumRemovalsOfUnsetHandles = 0;
	/** Duplicate removals that did nothing, for no duplicates were possible, though a stored handle named no live entity. */
	int32 NumRemovalsSkipped = 0;
	/** Duplicate removals that ran by force alone and dropped a handle. */
	int32 NumRemovalsForced = 0;
	/** Batch destructions over collections that cover an entity. */
	int32 NumCollectionDestructions = 0;
	/** Batch tag changes over collections that moved an entity. */
	int32 NumCollectionMoves = 0;
	/** Query runs over a collection that covers some entities of its archetype and not others. */
	int32 NumPartialVisits = 0;
	/** Query runs over a collection that make two calls in a row of which one is given more than one entity. */
	int32 NumVisitsThatCanTradeEntity = 0;
	int32 NumVisitedEntities = 0;
};

struct FEntityCollectionModel
{
	struct FArchetype
	{
		FArchetypeLayout Layout;
		FArchetypeHistory History;
	};

	/** What grouping the stored handles of a collection of handles went through. */
	struct FGroupingInfo
	{
		bool bGrouped = false;
		int32 NumArchetypes = 0;
		int32 NumLiveHandles = 0;
		bool bOnlyLastHandleIsLive = false;
		bool bReturnsToArchetype = false;
		bool bStaysInArchetype = false;
		bool bNamesEntityTwice = false;
	};

	/** What a duplicate removal dropped. */
	struct FRemovalInfo
	{
		bool bRan = false;
		int32 NumDuplicates = 0;
		int32 NumDeadHandles = 0;
		int32 NumDestroyedHandles = 0;
	};

	enum class EAppendOutcome : uint8
	{
		Ignored,
		Stored,
		Merged,
		DroppedForSharedEntities,
		DroppedForStaleCache,
		DroppedForOutOfDateCollection
	};

	FArchetype Archetypes[NumArchetypes];
	/** The archetype index of every live entity. */
	TMap<FMassEntityHandle, int32> LiveEntities;
	FModelArchetypeCollection HeldCollections[NumHeldCollections];
	FModelEntityCollection EntityCollections[NumEntityCollections];
	const EEntityCollectionModelVariant Variant = EEntityCollectionModelVariant::Reference;

	explicit FEntityCollectionModel(const EEntityCollectionModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	/**
	 * @param Positions The positions of the entities to cover, sorted.
	 * @return the ranges of a collection that covers them, by the rules of RuleVariant.
	 */
	static TArray<FModelRange> MakeRanges(const TConstArrayView<int32> Positions, const int32 NumEntitiesPerChunk, const bool bFoldDuplicates
		, const EEntityCollectionModelVariant RuleVariant)
	{
		TArray<FModelRange> Ranges;
		int32 PreviousPosition = INDEX_NONE;
		for (const int32 Position : Positions)
		{
			if (Position == PreviousPosition && bFoldDuplicates && RuleVariant != EEntityCollectionModelVariant::FoldKeepsDuplicates)
			{
				continue;
			}
			const int32 ChunkIndex = Position / NumEntitiesPerChunk;
			const bool bFollows = Ranges.Num() > 0 && Position == PreviousPosition + 1;
			const bool bSameChunk = bFollows && ChunkIndex == PreviousPosition / NumEntitiesPerChunk;
			if (bFollows && (bSameChunk || RuleVariant == EEntityCollectionModelVariant::RangesCrossChunkEnds)
				&& RuleVariant != EEntityCollectionModelVariant::EveryEntityOwnRange)
			{
				++Ranges.Last().Length;
			}
			else
			{
				Ranges.Add({ ChunkIndex, Position - ChunkIndex * NumEntitiesPerChunk, 1 });
			}
			PreviousPosition = Position;
		}
		return Ranges;
	}

	/** @return the entities at the places Ranges list in the archetype, in the order of Ranges. */
	TArray<FMassEntityHandle> ResolveRanges(const int32 ArchetypeIndex, const TConstArrayView<FModelRange> Ranges) const
	{
		const FArchetypeLayout& Layout = Archetypes[ArchetypeIndex].Layout;
		TArray<FMassEntityHandle> Entities;
		for (const FModelRange& Range : Ranges)
		{
			const int32 FirstPosition = Range.ChunkIndex * Layout.NumEntitiesPerChunk + Range.Start;
			const int32 EndPosition = Range.Length > 0 ? FirstPosition + Range.Length : (Range.ChunkIndex + 1) * Layout.NumEntitiesPerChunk;
			for (int32 Position = FirstPosition; Position < EndPosition; ++Position)
			{
				if (const FMassEntityHandle* Entity = Layout.Entities.Find(Position))
				{
					Entities.Add(*Entity);
				}
			}
		}
		return Entities;
	}

	/** @return the collection of the archetype built from Handles, by the rules of RuleVariant. */
	FModelArchetypeCollection MakeCollection(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles
		, const bool bFoldDuplicates, const EEntityCollectionModelVariant RuleVariant) const
	{
		const FArchetype& Archetype = Archetypes[ArchetypeIndex];
		TArray<int32> Positions;
		for (const FMassEntityHandle Handle : Handles)
		{
			const int32* Position = Handle.IsSet() ? Archetype.Layout.Positions.Find(Handle.Index) : nullptr;
			if (Position)
			{
				Positions.Add(*Position);
			}
		}
		Positions.Sort();

		FModelArchetypeCollection Collection;
		Collection.ArchetypeIndex = ArchetypeIndex;
		Collection.Ranges = MakeRanges(Positions, Archetype.Layout.NumEntitiesPerChunk, bFoldDuplicates, RuleVariant);
		Collection.Entities = ResolveRanges(ArchetypeIndex, Collection.Ranges);
		Collection.HistoryAtBuild = Archetype.History;
		return Collection;
	}

	FModelArchetypeCollection MakeCollection(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles
		, const bool bFoldDuplicates) const
	{
		return MakeCollection(ArchetypeIndex, Handles, bFoldDuplicates, Variant);
	}

	/**
	 * @return the number of handles that building a collection of the archetype from Handles reports as stale, by the rules of RuleVariant:
	 *	a handle given more than once counts each time.
	 */
	int32 CountStaleHandles(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles
		, const EEntityCollectionModelVariant RuleVariant) const
	{
		bool bReportsReusedIndices = true;
		bool bReportsDroppedHandles = false;
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		bReportsReusedIndices = RuleVariant != EEntityCollectionModelVariant::StaleHandlesGoUnreported;
		bReportsDroppedHandles = RuleVariant == EEntityCollectionModelVariant::DroppedHandlesReported;
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		int32 NumStaleHandles = 0;
		for (const FMassEntityHandle Handle : Handles)
		{
			if (Handle.IsSet() && !LiveEntities.Contains(Handle))
			{
				const bool bIndexIsReused = Archetypes[ArchetypeIndex].Layout.Positions.Contains(Handle.Index);
				NumStaleHandles += (bIndexIsReused ? bReportsReusedIndices : bReportsDroppedHandles) ? 1 : 0;
			}
		}
		return NumStaleHandles;
	}

	int32 CountStaleHandles(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles) const
	{
		return CountStaleHandles(ArchetypeIndex, Handles, Variant);
	}

	/** @return the collection built to gather all of the archetype. */
	FModelArchetypeCollection MakeGatherAllCollection(const int32 ArchetypeIndex) const
	{
		FModelArchetypeCollection Collection;
		Collection.ArchetypeIndex = ArchetypeIndex;
		for (int32 ChunkIndex = 0; ChunkIndex < Archetypes[ArchetypeIndex].Layout.NumChunks; ++ChunkIndex)
		{
			Collection.Ranges.Add({ ChunkIndex, 0, 0 });
		}
		Collection.HistoryAtBuild = Archetypes[ArchetypeIndex].History;
		Collection.bBuiltToGatherAll = true;
		return Collection;
	}

	bool IsUpToDate(const FModelArchetypeCollection& Collection) const
	{
		if (Collection.ArchetypeIndex == INDEX_NONE)
		{
			return true;
		}
		const FArchetypeHistory& History = Archetypes[Collection.ArchetypeIndex].History;
		const bool bRemoved = History.NumRemovals != Collection.HistoryAtBuild.NumRemovals
			&& Variant != EEntityCollectionModelVariant::RemovalKeepsCollectionsUpToDate;
		const bool bCompacted = History.NumReorderingCompactions != Collection.HistoryAtBuild.NumReorderingCompactions
			&& Variant != EEntityCollectionModelVariant::CompactionKeepsCollectionsUpToDate;
		const bool bAdded = History.NumAdditions != Collection.HistoryAtBuild.NumAdditions
			&& Variant == EEntityCollectionModelVariant::AdditionOutdatesCollections;
		return !bRemoved && !bCompacted && !bAdded;
	}

	/** @return the entities an up to date collection covers, in the order of its ranges. */
	TArray<FMassEntityHandle> GetEntities(const FModelArchetypeCollection& Collection) const
	{
		return Collection.HasOpenEndedRanges() ? ResolveRanges(Collection.ArchetypeIndex, Collection.Ranges) : Collection.Entities;
	}

	/** @return the entities each range of an up to date collection covers, in the order of its ranges, without the ranges that cover none. */
	TArray<TArray<FMassEntityHandle>> GetEntitiesPerRange(const FModelArchetypeCollection& Collection) const
	{
		TArray<TArray<FMassEntityHandle>> EntitiesPerRange;
		for (const FModelRange& Range : Collection.Ranges)
		{
			TArray<FMassEntityHandle> EntitiesOfRange = ResolveRanges(Collection.ArchetypeIndex, MakeArrayView(&Range, 1));
			if (EntitiesOfRange.Num() > 0)
			{
				EntitiesPerRange.Add(MoveTemp(EntitiesOfRange));
			}
		}
		return EntitiesPerRange;
	}

	/** @return the first of two calls in a row of which one is given more than one entity, or INDEX_NONE. */
	static int32 FindCallsThatCanTradeEntity(const TConstArrayView<TArray<FMassEntityHandle>> Calls)
	{
		for (int32 CallIndex = 0; CallIndex + 1 < Calls.Num(); ++CallIndex)
		{
			if (Calls[CallIndex].Num() > 1 || Calls[CallIndex + 1].Num() > 1)
			{
				return CallIndex;
			}
		}
		return INDEX_NONE;
	}

	/** @return the entities each call of a query run over an up to date collection is given, in the order of the calls. */
	TArray<TArray<FMassEntityHandle>> GetQueryCalls(const FModelArchetypeCollection& Collection) const
	{
		TArray<TArray<FMassEntityHandle>> Calls = GetEntitiesPerRange(Variant == EEntityCollectionModelVariant::QueryVisitsWholeArchetype
			? MakeGatherAllCollection(Collection.ArchetypeIndex) : Collection);
		const int32 CallIndex = FindCallsThatCanTradeEntity(Calls);
		if (Variant == EEntityCollectionModelVariant::QueryVisitsSplitElsewhere && CallIndex != INDEX_NONE)
		{
			if (Calls[CallIndex].Num() > 1)
			{
				Calls[CallIndex + 1].Insert(Calls[CallIndex].Pop(), 0);
			}
			else
			{
				Calls[CallIndex].Add(Calls[CallIndex + 1][0]);
				Calls[CallIndex + 1].RemoveAt(0);
			}
		}
		return Calls;
	}

	/** Appends Other, an up to date collection of the archetype of Collection, which is up to date as well. */
	void AppendRanges(FModelArchetypeCollection& Collection, const FModelArchetypeCollection& Other) const
	{
		Collection.Ranges.Append(Other.Ranges);
		Collection.Ranges.Sort();
		Collection.Entities = Collection.HasOpenEndedRanges() ? TArray<FMassEntityHandle>()
			: ResolveRanges(Collection.ArchetypeIndex, Collection.Ranges);
	}

	bool DoShareEntities(const FModelArchetypeCollection& CollectionA, const FModelArchetypeCollection& CollectionB) const
	{
		const TSet<FMassEntityHandle> EntitiesOfA(GetEntities(CollectionA));
		for (const FMassEntityHandle Entity : GetEntities(CollectionB))
		{
			if (EntitiesOfA.Contains(Entity))
			{
				return true;
			}
		}
		return false;
	}

	/** @return the live entities the stored handles of the collection name, each once. */
	TArray<FMassEntityHandle> GetGroupedEntities(const FModelEntityCollection& Collection) const
	{
		TSet<FMassEntityHandle> Entities;
		for (const FMassEntityHandle Handle : Collection.Handles)
		{
			if (LiveEntities.Contains(Handle))
			{
				Entities.Add(Handle);
			}
		}
		return Entities.Array();
	}

	bool AreCachedCollectionsUpToDate(const FModelEntityCollection& Collection) const
	{
		for (const FModelArchetypeCollection& Cached : Collection.Cached)
		{
			if (!IsUpToDate(Cached))
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * Says whether the collection is up to date, and drops its cached collections when it is not.
	 * @param bAsked Whether the collection was asked, or has to know for another operation.
	 */
	bool UpdateUpToDate(FModelEntityCollection& Collection, const bool bAsked) const
	{
		if (!Collection.bCachedCoverHandles)
		{
			Collection.Cached.Reset();
			return false;
		}
		if (!(bAsked && Variant == EEntityCollectionModelVariant::UpToDateIgnoresArchetypes) && !AreCachedCollectionsUpToDate(Collection))
		{
			Collection.Cached.Reset();
			Collection.bCachedCoverHandles = false;
			return false;
		}
		return true;
	}

	void MarkDirty(FModelEntityCollection& Collection) const
	{
		Collection.Cached.Reset();
		Collection.bCachedCoverHandles = Collection.Handles.IsEmpty();
	}

	void AppendHandles(FModelEntityCollection& Collection, const TConstArrayView<FMassEntityHandle> Handles) const
	{
		Collection.Handles.Append(Handles);
		if (Variant == EEntityCollectionModelVariant::AppendedHandlesKeepCache && Collection.Cached.Num() > 0)
		{
			return;
		}
		Collection.bMayHoldDuplicates = true;
		MarkDirty(Collection);
	}

	/** Appends an up to date collection of one archetype. */
	EAppendOutcome AppendCollection(FModelEntityCollection& Collection, const FModelArchetypeCollection& Incoming) const
	{
		if (Incoming.Ranges.IsEmpty())
		{
			return EAppendOutcome::Ignored;
		}
		Collection.Handles.Append(GetEntities(Incoming));
		return CacheCollection(Collection, Incoming);
	}

	/** Appends handles along with a collection of one archetype that has ranges. */
	EAppendOutcome AppendHandlesWithCollection(FModelEntityCollection& Collection, const TConstArrayView<FMassEntityHandle> Handles
		, const FModelArchetypeCollection& Incoming) const
	{
		Collection.Handles.Append(Handles);
		return CacheCollection(Collection, Incoming);
	}

	/** Groups the stored handles of live entities by archetype, into the cached collections. */
	FGroupingInfo Group(FModelEntityCollection& Collection, const bool bFoldDuplicates) const
	{
		FGroupingInfo Info;
		Info.bGrouped = true;
		TArray<FMassEntityHandle> HandlesOfArchetypes[NumArchetypes];
		int32 PreviousArchetypeIndex = INDEX_NONE;
		for (int32 HandleIndex = 0; HandleIndex < Collection.Handles.Num(); ++HandleIndex)
		{
			const FMassEntityHandle Handle = Collection.Handles[HandleIndex];
			if (const int32* FoundArchetypeIndex = LiveEntities.Find(Handle))
			{
				const int32 ArchetypeIndex = *FoundArchetypeIndex;
				checkf(ArchetypeIndex >= 0 && ArchetypeIndex < NumArchetypes, TEXT("Live entity maps to archetype index %d, outside [0, %d)")
					, ArchetypeIndex, NumArchetypes);
				Info.bOnlyLastHandleIsLive = Info.NumLiveHandles == 0 && HandleIndex > 0 && HandleIndex == Collection.Handles.Num() - 1;
				++Info.NumLiveHandles;
				Info.bReturnsToArchetype |= ArchetypeIndex != PreviousArchetypeIndex && HandlesOfArchetypes[ArchetypeIndex].Num() > 0;
				Info.bStaysInArchetype |= ArchetypeIndex == PreviousArchetypeIndex;
				Info.bNamesEntityTwice |= HandlesOfArchetypes[ArchetypeIndex].Contains(Handle);
				HandlesOfArchetypes[ArchetypeIndex].Add(Handle);
				PreviousArchetypeIndex = ArchetypeIndex;
			}
		}

		Collection.Cached.Reset();
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			if (HandlesOfArchetypes[ArchetypeIndex].Num() > 0)
			{
				Collection.Cached.Add(MakeCollection(ArchetypeIndex, HandlesOfArchetypes[ArchetypeIndex], bFoldDuplicates
					, EEntityCollectionModelVariant::Reference));
				++Info.NumArchetypes;
			}
		}
		Collection.bCachedCoverHandles = true;
		return Info;
	}

	/** Has the collection make its cached collections up to date. */
	FGroupingInfo Fetch(FModelEntityCollection& Collection) const
	{
		const bool bKeepsCached = Variant == EEntityCollectionModelVariant::FetchServesStaleCache ? Collection.bCachedCoverHandles
			: UpdateUpToDate(Collection, /*bAsked=*/false);
		if (bKeepsCached)
		{
			return FGroupingInfo();
		}
		return Group(Collection, Collection.bMayHoldDuplicates && Variant != EEntityCollectionModelVariant::GroupingKeepsDuplicates);
	}

	/** @return whether grouping the stored handles would give other collections than the cached ones. */
	bool WouldGroupingChangeCached(const FModelEntityCollection& Collection) const
	{
		FModelEntityCollection Grouped = Collection;
		Group(Grouped, Collection.bMayHoldDuplicates);
		if (Grouped.Cached.Num() != Collection.Cached.Num())
		{
			return true;
		}
		for (const FModelArchetypeCollection& Cached : Collection.Cached)
		{
			const FModelArchetypeCollection* GroupedOfArchetype = Grouped.Cached.FindByPredicate(
				[&Cached](const FModelArchetypeCollection& Other) { return Other.ArchetypeIndex == Cached.ArchetypeIndex; });
			if (GroupedOfArchetype == nullptr || GroupedOfArchetype->Ranges != Cached.Ranges)
			{
				return true;
			}
		}
		return false;
	}

	/** @return whether the removal reports that it dropped handles. */
	bool RemoveDuplicates(FModelEntityCollection& Collection, const bool bForce, FRemovalInfo& OutInfo) const
	{
		if (!bForce && !Collection.bMayHoldDuplicates)
		{
			return false;
		}
		const int32 NumHandlesBefore = Collection.Handles.Num();
		TArray<FMassEntityHandle> DeadHandles;
		for (const FMassEntityHandle Handle : Collection.Handles)
		{
			if (!LiveEntities.Contains(Handle))
			{
				OutInfo.NumDestroyedHandles += Handle.IsSet() ? 1 : 0;
				DeadHandles.Add(Handle);
			}
		}

		Group(Collection, /*bFoldDuplicates=*/true);
		Collection.Handles.Reset();
		for (const FModelArchetypeCollection& Cached : Collection.Cached)
		{
			Collection.Handles.Append(Cached.Entities);
		}
		OutInfo.bRan = true;
		OutInfo.NumDeadHandles = DeadHandles.Num();
		OutInfo.NumDuplicates = NumHandlesBefore - DeadHandles.Num() - Collection.Handles.Num();
		if (Variant == EEntityCollectionModelVariant::UpdateKeepsDeadHandles)
		{
			Collection.Handles.Append(DeadHandles);
		}
		Collection.bMayHoldDuplicates = false;
		return Variant == EEntityCollectionModelVariant::UpdateReportsOnlyDuplicates ? OutInfo.NumDuplicates > 0
			: NumHandlesBefore != Collection.Handles.Num();
	}

	void OnEntityCreated(const FMassEntityHandle Handle, const int32 ArchetypeIndex)
	{
		LiveEntities.Add(Handle, ArchetypeIndex);
		++Archetypes[ArchetypeIndex].History.NumAdditions;
	}

	/** @param bByCollection Whether a batch destruction over a collection destroyed the entity. */
	void OnEntityDestroyed(const FMassEntityHandle Handle, const bool bByCollection)
	{
		if (bByCollection && Variant == EEntityCollectionModelVariant::CollectionDestroyKeepsEntities)
		{
			return;
		}
		int32 ArchetypeIndex = INDEX_NONE;
		if (LiveEntities.RemoveAndCopyValue(Handle, ArchetypeIndex))
		{
			++Archetypes[ArchetypeIndex].History.NumRemovals;
		}
	}

	/** @return whether the entity changed archetype. */
	bool OnTagsChanged(const FMassEntityHandle Handle, const int32 TagsToAdd, const int32 TagsToRemove)
	{
		int32* ArchetypeIndex = LiveEntities.Find(Handle);
		const int32 NewArchetypeIndex = ArchetypeIndex ? ((*ArchetypeIndex | TagsToAdd) & ~TagsToRemove) : INDEX_NONE;
		if (ArchetypeIndex == nullptr || *ArchetypeIndex == NewArchetypeIndex)
		{
			return false;
		}
		++Archetypes[*ArchetypeIndex].History.NumRemovals;
		++Archetypes[NewArchetypeIndex].History.NumAdditions;
		*ArchetypeIndex = NewArchetypeIndex;
		return true;
	}

	/** @param bCompacted Whether the layout is read after a compaction, and after nothing else. */
	void OnLayoutRead(const int32 ArchetypeIndex, const FArchetypeLayout& Layout, const bool bCompacted)
	{
		FArchetype& Archetype = Archetypes[ArchetypeIndex];
		if (bCompacted && !Archetype.Layout.IsSameAs(Layout))
		{
			++Archetype.History.NumReorderingCompactions;
		}
		Archetype.Layout = Layout;
	}

private:
	EAppendOutcome CacheCollection(FModelEntityCollection& Collection, const FModelArchetypeCollection& Incoming) const
	{
		EAppendOutcome Outcome = EAppendOutcome::DroppedForStaleCache;
		if (UpdateUpToDate(Collection, /*bAsked=*/false))
		{
			Outcome = EAppendOutcome::DroppedForOutOfDateCollection;
			if (IsUpToDate(Incoming) && Variant != EEntityCollectionModelVariant::DisjointAppendDropsCache)
			{
				FModelArchetypeCollection* CachedOfArchetype = Collection.Cached.FindByPredicate(
					[&Incoming](const FModelArchetypeCollection& Cached) { return Cached.ArchetypeIndex == Incoming.ArchetypeIndex; });
				if (CachedOfArchetype == nullptr)
				{
					Collection.Cached.Add(Incoming);
					return EAppendOutcome::Stored;
				}
				if (!DoShareEntities(*CachedOfArchetype, Incoming) || Variant == EEntityCollectionModelVariant::OverlappingAppendMerged)
				{
					AppendRanges(*CachedOfArchetype, Incoming);
					return EAppendOutcome::Merged;
				}
				Outcome = EAppendOutcome::DroppedForSharedEntities;
			}
		}
		Collection.bMayHoldDuplicates = true;
		MarkDirty(Collection);
		return Outcome;
	}
};

struct FEntityCollectionRunResult
{
	/** Empty when the entity manager and its collections agreed with the model. */
	FString Mismatch;
	FEntityCollectionCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FEntityCollectionRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("has every wrong range rule of the known-bad variants give other ranges than the model does")
		, [](const FEntityCollectionRunResult& Result)
		{
			for (const int32 NumBuilds : Result.Coverage.NumBuildsToldApart)
			{
				if (NumBuilds == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("builds a collection from one handle that it keeps, and one from a handle that it drops")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumSingleHandleBuildsKept[0] > 0 && Result.Coverage.NumSingleHandleBuildsDropped[0] > 0;
		} },
	{ TEXT("builds a collection from one handle and an archetype handle to move from, that it keeps, and one from a handle that it drops")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumSingleHandleBuildsKept[1] > 0 && Result.Coverage.NumSingleHandleBuildsDropped[1] > 0;
		} },
	{ TEXT("builds a collection from an array of no handle")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumArrayBuildsOfNoHandle > 0; } },
	{ TEXT("builds a collection from an array of one handle that it keeps, and one from an array of one handle that it drops")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumArrayBuildsOfOneHandleKept > 0 && Result.Coverage.NumArrayBuildsOfOneHandleDropped > 0;
		} },
	{ TEXT("builds a collection from several handles declared free of duplicates")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumBuildsWithoutDuplicates > 0; } },
	{ TEXT("builds a collection from handles that name an entity twice")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumBuildsFoldingDuplicates > 0; } },
	{ TEXT("builds a collection from handles that name an entity three times or more")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumBuildsFoldingRepeatedDuplicates > 0; } },
#if !UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
	{ TEXT("builds a collection from a handle of a destroyed entity whose index an entity of the archetype reuses, and no handle of that entity")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumDestroyedHandlesNamingAnotherEntity > 0; } },
#endif // !UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	{ TEXT("builds a collection from one handle that it reports as stale, and one from several handles, one or more of which it reports as stale")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumBuildsOfOneStaleHandle > 0 && Result.Coverage.NumBuildsOfSeveralHandlesWithStale > 0;
		} },
	{ TEXT("builds a collection from handles of which it reports several as stale, and one that covers an entity and reports no handle")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumBuildsWithSeveralStaleHandles > 0 && Result.Coverage.NumBuildsCoveringWithoutStaleHandle > 0;
		} },
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	{ TEXT("builds collections from handles of another archetype, of destroyed entities, and handles that are not set, along with others")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumBuildsDroppingForeignHandles > 0 && Result.Coverage.NumBuildsDroppingDestroyedHandles > 0
				&& Result.Coverage.NumBuildsDroppingUnsetHandles > 0;
		} },
	{ TEXT("builds a collection that gathers all of an archetype that has entities")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumGatherAllBuilds > 0; } },
	{ TEXT("appends a collection to one that has ranges, and one to a collection that has none")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumRangeAppends > 0 && Result.Coverage.NumRangeAppendsToNoRanges > 0;
		} },
	{ TEXT("appends a collection to one that has open ended ranges")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumRangeAppendsToGatherAll > 0; } },
	{ TEXT("has a held collection go out of date when an entity is removed from its archetype")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumHeldOutdatedByRemoval > 0; } },
	{ TEXT("has a held collection stay up to date when entities are added to its archetype")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumHeldKeptThroughAdditions > 0; } },
	{ TEXT("has a held collection go out of date at a compaction, and one stay up to date at a compaction")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumHeldOutdatedByCompaction > 0 && Result.Coverage.NumHeldKeptThroughCompaction > 0;
		} },
	{ TEXT("appends handles to a collection of handles that has cached collections")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumAppendsOverCachedCollections > 0; } },
	{ TEXT("asks a collection of handles whether it is up to date after a cached collection went out of date, and when all are up to date")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumUpToDateQueriesAfterArchetypeChange > 0 && Result.Coverage.NumUpToDateQueriesOfValidCache > 0;
		} },
	{ TEXT("asks a collection of handles for up to date collections after a cached one went out of date, and has one serve cached ones")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumFetchesAfterArchetypeChange > 0 && Result.Coverage.NumFetchesServedFromCache > 0;
		} },
	{ TEXT("groups stored handles that name an entity twice")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumGroupingsFoldingDuplicates > 0; } },
	{ TEXT("groups stored handles none of which is of a live entity, and several handles of which only the last is")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumGroupingsWithoutLiveEntity > 0 && Result.Coverage.NumGroupingsOfLastHandleAlone > 0;
		} },
	{ TEXT("groups stored handles of several archetypes, and handles that come back to an archetype after those of another")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumGroupingsOfSeveralArchetypes > 0 && Result.Coverage.NumGroupingsReturningToArchetype > 0;
		} },
	{ TEXT("groups stored handles that have two handles of live entities of one archetype with no handle of a live entity between them")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumGroupingsStayingInArchetype > 0; } },
	{ TEXT("appends collections that a collection of handles caches as they are, and collections it merges into a cached one")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumCollectionsStored > 0 && Result.Coverage.NumCollectionsMerged > 0;
		} },
	{ TEXT("appends a collection that shares entities with a cached one, and one only cached collections that went out of date keep out")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumOverlappingAppends > 0 && Result.Coverage.NumAppendsOverStaleCache > 0;
		} },
	{ TEXT("appends a collection without an archetype, and one of an archetype without ranges, to a collection of handles")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumAppendsWithoutArchetype > 0 && Result.Coverage.NumAppendsWithoutRanges > 0;
		} },
	{ TEXT("appends handles along with a collection that gets cached, and along with one that is out of date")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumAppendsWithHandlesCached > 0 && Result.Coverage.NumAppendsWithHandlesOutOfDate > 0;
		} },
	{ TEXT("removes duplicates that are there, and handles of destroyed entities with and without other handles to drop")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumRemovalsOfDuplicates > 0 && Result.Coverage.NumRemovalsOfDestroyedHandles > 0
				&& Result.Coverage.NumRemovalsOfDestroyedHandlesAlone > 0 && Result.Coverage.NumRemovalsOfDestroyedHandlesWithOthers > 0;
		} },
	{ TEXT("removes duplicates from stored handles that hold one that is not set")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumRemovalsOfUnsetHandles > 0; } },
	{ TEXT("removes duplicates where none are possible and a stored handle names no live entity, with and without force")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumRemovalsSkipped > 0 && Result.Coverage.NumRemovalsForced > 0;
		} },
	{ TEXT("destroys entities, and moves entities, by a batch operation over collections")
		, [](const FEntityCollectionRunResult& Result)
		{
			return Result.Coverage.NumCollectionDestructions > 0 && Result.Coverage.NumCollectionMoves > 0;
		} },
	{ TEXT("runs a query over a collection that covers some entities of its archetype and not others")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumPartialVisits > 0; } },
	{ TEXT("runs a query over a collection that makes two calls in a row of which one is given more than one entity")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumVisitsThatCanTradeEntity > 0; } },
	{ TEXT("has its query runs over collections visit MinVisitedEntitiesPerSeed entities")
		, [](const FEntityCollectionRunResult& Result) { return Result.Coverage.NumVisitedEntities >= MinVisitedEntitiesPerSeed; } },
};

/** Applies one seeded operation sequence to an entity manager, to collections of its entities and to the models. */
struct FEntityCollectionDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FEntityCollectionDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EEntityCollectionModelVariant Variant)
		: EntityManager(MakeShared<FMassEntityManager>(ManagerOwner))
		, Models{ FEntityCollectionModel(Variant), FEntityCollectionModel(EEntityCollectionModelVariant::Reference) }
		, RandomStream(InSeed)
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

		TagTypes[0] = FTestTag_A::StaticStruct();
		TagTypes[1] = FTestTag_B::StaticStruct();
		static_assert(NumTags == 2, "Every tag has a type.");

		FMassArchetypeCreationParams CreationParams;
		CreationParams.ChunkMemorySize = ChunkMemorySize;
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			TArray<const UScriptStruct*, TInlineAllocator<2 + NumTags>> Types;
			Types.Add(FTestFragment_Int::StaticStruct());
			Types.Add(FTestFragment_Large::StaticStruct());
			for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
			{
				if ((ArchetypeIndex & (1 << TagIndex)) != 0)
				{
					Types.Add(TagTypes[TagIndex]);
				}
			}
			Archetypes[ArchetypeIndex] = EntityManager->CreateArchetype(Types, CreationParams);
		}

		Query.Initialize(EntityManager);
		Query.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);
	}

	~FEntityCollectionDriver()
	{
		for (FMassArchetypeEntityCollection& Collection : HeldCollections)
		{
			Collection.Reset();
		}
		for (UE::Mass::FEntityCollection& Collection : EntityCollections)
		{
			Collection = UE::Mass::FEntityCollection();
		}
		EntityManager->Deinitialize();
	}

	FEntityCollectionRunResult Run()
	{
		ReadLayouts(/*bCompacted=*/false);
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && !HasFailed(); ++StepIndex)
		{
			Step();
		}

		// the coverage is that of the steps
		Result.Coverage = Coverage;

		// every kept collection that names an entity has to notice that all of them are gone
		if (!HasFailed() && LiveHandles.Num() > 0)
		{
			RememberHeldCollections();
			StepName = TEXT("the cleanup");
			const TArray<FMassEntityHandle> Handles = LiveHandles;
			EntityManager->BatchDestroyEntities(Handles);
			DestroyInModels(Handles, /*bByCollection=*/false);
			CompareAfterMutation(/*bCompacted=*/false);
		}
		return Result;
	}

private:
	static constexpr int32 NumModels = 2;
	/** The model that follows the variant under test: what the entity manager and the collections are compared with. */
	static constexpr int32 ExpectingModelIndex = 0;
	/** The model that follows Reference: what the driver generates the sequence from, and counts the coverage by. */
	static constexpr int32 SteeringModelIndex = 1;

	enum class EBuildKind : uint8
	{
		GatherAll,
		SingleHandle,
		HandleArray
	};

	/** A collection of one archetype and what each model says of it. */
	struct FBuiltCollection
	{
		FMassArchetypeEntityCollection Collection;
		FModelArchetypeCollection Expected[NumModels];
	};

	const FEntityCollectionModel& GetExpectingModel() const
	{
		return Models[ExpectingModelIndex];
	}

	const FEntityCollectionModel& GetSteeringModel() const
	{
		return Models[SteeringModelIndex];
	}

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, 99) < Percent;
	}

	FMassEntityHandle PickLive()
	{
		return LiveHandles[RandomStream.RandRange(0, LiveHandles.Num() - 1)];
	}

	int32 PickHandleCount()
	{
		const int32 CountRoll = RandomStream.RandRange(0, 99);
		if (CountRoll < NoHandleShare)
		{
			return 0;
		}
		return CountRoll < NoHandleShare + OneHandleShare ? 1 : RandomStream.RandRange(2, MaxHandlesPerInput);
	}

	TArray<FMassEntityHandle> ListLiveOfArchetype(const int32 ArchetypeIndex) const
	{
		TArray<FMassEntityHandle> Handles;
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			if (GetSteeringModel().LiveEntities.FindChecked(Handle) == ArchetypeIndex)
			{
				Handles.Add(Handle);
			}
		}
		return Handles;
	}

	/**
	 * @param ArchetypeIndex The archetype most of the handles are to be of, or INDEX_NONE.
	 * @param bMayRepeat Whether two of the handles may name one entity.
	 *	When not, no two handles that are set have the same index.
	 * @param ExcludedIndices Handle indices not to pick.
	 */
	TArray<FMassEntityHandle> PickHandles(const int32 ArchetypeIndex, const bool bMayRepeat, const int32 Count
		, const TSet<int32>& ExcludedIndices = TSet<int32>())
	{
		const TArray<FMassEntityHandle> HandlesOfArchetype = ArchetypeIndex != INDEX_NONE ? ListLiveOfArchetype(ArchetypeIndex)
			: TArray<FMassEntityHandle>();
		TArray<FMassEntityHandle> Handles;
		TSet<int32> UsedIndices = ExcludedIndices;
		for (int32 PickIndex = 0; PickIndex < Count; ++PickIndex)
		{
			FMassEntityHandle Handle;
			const int32 HandleRoll = RandomStream.RandRange(0, 99);
			if (HandleRoll < HandleRollEndRepeat && bMayRepeat && Handles.Num() > 0)
			{
				Handle = Handles[RandomStream.RandRange(0, Handles.Num() - 1)];
			}
			else if (HandleRoll < HandleRollEndOfArchetype && HandlesOfArchetype.Num() > 0)
			{
				Handle = HandlesOfArchetype[RandomStream.RandRange(0, HandlesOfArchetype.Num() - 1)];
			}
			else if (HandleRoll < HandleRollEndLive && LiveHandles.Num() > 0)
			{
				Handle = PickLive();
			}
			else if (HandleRoll < HandleRollEndDestroyed && DestroyedHandles.Num() > 0)
			{
				Handle = DestroyedHandles[RandomStream.RandRange(0, DestroyedHandles.Num() - 1)];
			}

			if (Handle.IsSet() && (!bMayRepeat || ExcludedIndices.Num() > 0))
			{
				bool bIsUsed = ExcludedIndices.Contains(Handle.Index);
				if (!bMayRepeat && !bIsUsed)
				{
					UsedIndices.Add(Handle.Index, &bIsUsed);
				}
				if (bIsUsed)
				{
					continue;
				}
			}
			Handles.Add(Handle);
		}
		return Handles;
	}

	FMassTagBitSet MakeTags(const int32 Tags) const
	{
		FMassTagBitSet BitSet;
		for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
		{
			if ((Tags & (1 << TagIndex)) != 0)
			{
				BitSet += FMassTagBitSet(TagTypes[TagIndex]);
			}
		}
		return BitSet;
	}

	int32 FindArchetypeIndex(const FMassArchetypeHandle& Handle) const
	{
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			if (Archetypes[ArchetypeIndex] == Handle)
			{
				return ArchetypeIndex;
			}
		}
		return INDEX_NONE;
	}

	static FString DescribeRanges(const TConstArrayView<FModelRange> Ranges)
	{
		FString Description;
		for (const FModelRange& Range : Ranges)
		{
			Description += FString::Printf(TEXT("%s%d:%d+%d"), Description.IsEmpty() ? TEXT("") : TEXT(" "), Range.ChunkIndex, Range.Start
				, Range.Length);
		}
		return Description.IsEmpty() ? FString(TEXT("none")) : Description;
	}

	void DestroyInModels(const TConstArrayView<FMassEntityHandle> Handles, const bool bByCollection)
	{
		for (const FMassEntityHandle Handle : Handles)
		{
			if (LiveHandles.RemoveSingleSwap(Handle) == 0)
			{
				continue;
			}
			for (FEntityCollectionModel& Model : Models)
			{
				Model.OnEntityDestroyed(Handle, bByCollection);
			}
			if (DestroyedHandles.Num() >= MaxDestroyedHandles)
			{
				DestroyedHandles.RemoveAtSwap(RandomStream.RandRange(0, DestroyedHandles.Num() - 1));
			}
			DestroyedHandles.Add(Handle);
		}
	}

	/** @return the number of entities that changed archetype. */
	int32 ChangeTagsInModels(const TConstArrayView<FMassEntityHandle> Handles, const int32 TagsToAdd, const int32 TagsToRemove)
	{
		int32 NumMoved = 0;
		for (const FMassEntityHandle Handle : Handles)
		{
			for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
			{
				const bool bMoved = Models[ModelIndex].OnTagsChanged(Handle, TagsToAdd, TagsToRemove);
				NumMoved += (bMoved && ModelIndex == SteeringModelIndex) ? 1 : 0;
			}
		}
		return NumMoved;
	}

	/** Gives the models where each archetype keeps its entities now. */
	void ReadLayouts(const bool bCompacted)
	{
		FArchetypeLayout Layouts[NumArchetypes];
		const FMassArchetypeData* ArchetypeData[NumArchetypes];
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			ArchetypeData[ArchetypeIndex] = &FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[ArchetypeIndex]);
			Layouts[ArchetypeIndex].NumEntitiesPerChunk = ArchetypeData[ArchetypeIndex]->GetNumEntitiesPerChunk();
			Layouts[ArchetypeIndex].NumChunks = ArchetypeData[ArchetypeIndex]->GetChunkCount();
		}
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			const int32 ArchetypeIndex = GetSteeringModel().LiveEntities.FindChecked(Handle);
			const int32* Position = ArchetypeData[ArchetypeIndex]->GetInternalIndexForEntity(Handle.Index);
			if (Position == nullptr)
			{
				Fail(FString::Printf(TEXT("entity state: archetype %d does not index %s"), ArchetypeIndex, *Handle.DebugGetDescription()));
				return;
			}
			Layouts[ArchetypeIndex].Positions.Add(Handle.Index, *Position);
			Layouts[ArchetypeIndex].Entities.Add(*Position, Handle);
		}
		for (FEntityCollectionModel& Model : Models)
		{
			for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
			{
				Model.OnLayoutRead(ArchetypeIndex, Layouts[ArchetypeIndex], bCompacted);
			}
		}
	}

	/** Compares which entities there are, and the archetype of each, with the model. */
	void CompareEntityStates()
	{
		int32 NumEntitiesOfArchetypes[NumArchetypes] = {};
		for (const TPair<FMassEntityHandle, int32>& Pair : GetExpectingModel().LiveEntities)
		{
			if (!EntityManager->IsEntityValid(Pair.Key))
			{
				Fail(FString::Printf(TEXT("%s, %s is destroyed"), MismatchDestroyedEntity, *Pair.Key.DebugGetDescription()));
				return;
			}
			if (EntityManager->GetArchetypeForEntity(Pair.Key) != Archetypes[Pair.Value])
			{
				Fail(FString::Printf(TEXT("entity state: expected %s in archetype %d"), *Pair.Key.DebugGetDescription(), Pair.Value));
				return;
			}
			++NumEntitiesOfArchetypes[Pair.Value];
		}
		for (const FMassEntityHandle Handle : DestroyedHandles)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("entity state: expected %s to be destroyed"), *Handle.DebugGetDescription()));
				return;
			}
		}
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			const int32 NumEntities = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[ArchetypeIndex]).GetNumEntities();
			if (NumEntities != NumEntitiesOfArchetypes[ArchetypeIndex])
			{
				Fail(FString::Printf(TEXT("entity state: expected archetype %d to hold %d entities, got %d"), ArchetypeIndex
					, NumEntitiesOfArchetypes[ArchetypeIndex], NumEntities));
				return;
			}
		}
	}

	/** @return whether the ranges are the ones the model states. */
	bool CompareRanges(const TCHAR* What, const FMassArchetypeEntityCollection& Collection, const FModelArchetypeCollection& Expected)
	{
		TArray<FModelRange> Ranges;
		for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Range : Collection.GetRanges())
		{
			Ranges.Add({ Range.ChunkIndex, Range.SubchunkStart, Range.Length });
		}
		if (Ranges != Expected.Ranges)
		{
			Fail(FString::Printf(TEXT("%s%s%s of archetype %d, got %s"), What, MismatchInRanges, *DescribeRanges(Expected.Ranges)
				, Expected.ArchetypeIndex, *DescribeRanges(Ranges)));
			return false;
		}
		return true;
	}

	/** @return whether the collection reports being up to date as the model states. */
	bool CompareUpToDate(const TCHAR* What, const FMassArchetypeEntityCollection& Collection, const FModelArchetypeCollection& Expected)
	{
		const bool bExpectUpToDate = GetExpectingModel().IsUpToDate(Expected);
		if (Collection.IsUpToDate() != bExpectUpToDate)
		{
			Fail(FString::Printf(TEXT("%s: expected the collection of archetype %d to be up to date: %d, got %d"), What
				, Expected.ArchetypeIndex, bExpectUpToDate, Collection.IsUpToDate()));
			return false;
		}
		return true;
	}

	/** @return whether the collections are of the archetypes, and have the ranges, the model states, in any order. */
	bool CompareCollections(const TCHAR* What, const TConstArrayView<FMassArchetypeEntityCollection> Collections
		, const TConstArrayView<FModelArchetypeCollection> Expected)
	{
		if (Collections.Num() != Expected.Num())
		{
			if (Collections.Num() == 0)
			{
				Fail(FString::Printf(TEXT("%s: there are none, the model expects %d"), What, Expected.Num()));
			}
			else if (Expected.Num() == 0)
			{
				Fail(FString::Printf(TEXT("%s: the model expects none, there are %d"), What, Collections.Num()));
			}
			else
			{
				Fail(FString::Printf(TEXT("%s: the model expects %d, there are %d"), What, Expected.Num(), Collections.Num()));
			}
			return false;
		}

		bool bSeenArchetypes[NumArchetypes] = {};
		for (const FMassArchetypeEntityCollection& Collection : Collections)
		{
			const int32 ArchetypeIndex = FindArchetypeIndex(Collection.GetArchetype());
			const FModelArchetypeCollection* ExpectedCollection = Expected.FindByPredicate(
				[ArchetypeIndex](const FModelArchetypeCollection& Candidate) { return Candidate.ArchetypeIndex == ArchetypeIndex; });
			if (ExpectedCollection == nullptr || bSeenArchetypes[ArchetypeIndex])
			{
				Fail(FString::Printf(TEXT("%s: there is one of archetype %d, which the model does not expect"), What, ArchetypeIndex));
				return false;
			}
			bSeenArchetypes[ArchetypeIndex] = true;
			if (!CompareRanges(What, Collection, *ExpectedCollection) || !CompareUpToDate(What, Collection, *ExpectedCollection))
			{
				return false;
			}
		}
		return true;
	}

	/** @return the entities of each call a run of the query over the collections makes. */
	TArray<TArray<FMassEntityHandle>> VisitCollections(const TConstArrayView<FMassArchetypeEntityCollection> Collections)
	{
		TArray<TArray<FMassEntityHandle>> Visits;
		FMassExecutionContext ExecutionContext(*EntityManager);
		Query.ForEachEntityChunkInCollections(Collections, ExecutionContext, [&Visits](FMassExecutionContext& Context)
			{
				Visits.Emplace(Context.GetEntities());
			});
		return Visits;
	}

	/**
	 * @param ExpectedVisits The entities the model says each call of the run is given, in the order of the calls.
	 * @return whether the query run made the calls the model states.
	 */
	bool CompareVisits(const TConstArrayView<TArray<FMassEntityHandle>> Visits, const TConstArrayView<TArray<FMassEntityHandle>> ExpectedVisits)
	{
		TArray<FMassEntityHandle> Expected;
		for (const TArray<FMassEntityHandle>& ExpectedVisit : ExpectedVisits)
		{
			Expected.Append(ExpectedVisit);
		}
		const TSet<FMassEntityHandle> ExpectedSet(Expected);
		TSet<FMassEntityHandle> VisitedSet;
		TArray<FMassEntityHandle> Visited;
		for (const TArray<FMassEntityHandle>& Visit : Visits)
		{
			// no known-bad variant reaches this one: the model has no say in how the driver's chunk function is called
			if (Visit.Num() == 0)
			{
				Fail(TEXT("visited entities: visits a chunk without entities"));
				return false;
			}
			for (const FMassEntityHandle Handle : Visit)
			{
				if (!ExpectedSet.Contains(Handle))
				{
					Fail(FString::Printf(TEXT("%s, %s"), MismatchExtraVisit, *Handle.DebugGetDescription()));
					return false;
				}
				bool bAlreadyVisited = false;
				VisitedSet.Add(Handle, &bAlreadyVisited);
				if (bAlreadyVisited)
				{
					Fail(FString::Printf(TEXT("visited entities: visits %s twice"), *Handle.DebugGetDescription()));
					return false;
				}
			}
			Visited.Append(Visit);
		}
		for (const FMassEntityHandle Handle : Expected)
		{
			if (!VisitedSet.Contains(Handle))
			{
				Fail(FString::Printf(TEXT("%s, %s"), MismatchMissingVisit, *Handle.DebugGetDescription()));
				return false;
			}
		}
		if (Visited != Expected)
		{
			Fail(TEXT("visited entities: visits the entities in another order than the ranges list them in"));
			return false;
		}
		if (Visits.Num() != ExpectedVisits.Num())
		{
			Fail(FString::Printf(TEXT("visited entities: expected %d visits, one per range that covers an entity, got %d")
				, ExpectedVisits.Num(), Visits.Num()));
			return false;
		}
		for (int32 VisitIndex = 0; VisitIndex < Visits.Num(); ++VisitIndex)
		{
			if (Visits[VisitIndex] != ExpectedVisits[VisitIndex])
			{
				Fail(FString::Printf(TEXT("%s%d to be given %d entities, the ones of its range, got %d"), MismatchInVisitSplit, VisitIndex
					, ExpectedVisits[VisitIndex].Num(), Visits[VisitIndex].Num()));
				return false;
			}
		}
		return true;
	}

	/** Compares the handles an up to date collection that has an archetype exports, and what a query run over it visits, with the model. */
	void CompareUse(const FBuiltCollection& Built)
	{
		const FModelArchetypeCollection& Expected = Built.Expected[ExpectingModelIndex];
		const TArray<FMassEntityHandle> ExpectedEntities = GetExpectingModel().GetEntities(Expected);
		TArray<FMassEntityHandle> Exported;
		const bool bExported = Built.Collection.ExportEntityHandles(Exported);
		if (Exported != ExpectedEntities || bExported != (ExpectedEntities.Num() > 0))
		{
			Fail(FString::Printf(TEXT("exported handles: expected the %d entities of ranges %s of archetype %d in their order, got %d handles")
				, ExpectedEntities.Num(), *DescribeRanges(Expected.Ranges), Expected.ArchetypeIndex, Exported.Num()));
			return;
		}

		const TArray<TArray<FMassEntityHandle>> Visits = VisitCollections(MakeArrayView(&Built.Collection, 1));
		if (!CompareVisits(Visits, GetExpectingModel().GetQueryCalls(Expected)))
		{
			return;
		}
		const FModelArchetypeCollection& Steering = Built.Expected[SteeringModelIndex];
		Coverage.NumVisitsThatCanTradeEntity
			+= FEntityCollectionModel::FindCallsThatCanTradeEntity(GetSteeringModel().GetQueryCalls(Steering)) != INDEX_NONE ? 1 : 0;
		const int32 NumEntities = GetSteeringModel().GetEntities(Steering).Num();
		Coverage.NumVisitedEntities += NumEntities;
		Coverage.NumPartialVisits
			+= (NumEntities > 0 && NumEntities < GetSteeringModel().Archetypes[Steering.ArchetypeIndex].Layout.Positions.Num()) ? 1 : 0;
	}

#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	/** @return whether building the collection reported as many stale handles as the model states. */
	bool CompareStaleHandleReports(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles, const int32 NumReported)
	{
		const int32 NumExpected = GetExpectingModel().CountStaleHandles(ArchetypeIndex, Handles);
		if (NumReported != NumExpected)
		{
			Fail(FString::Printf(TEXT("%s, %d against %d, for a collection of archetype %d built from %d handles")
				, NumReported > NumExpected ? MismatchUnexpectedStaleReports : MismatchMissingStaleReports, NumReported, NumExpected
				, ArchetypeIndex, Handles.Num()));
			return false;
		}
		return true;
	}
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS

#if UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
	/** @return Handles with every handle the model says a build reports as stale replaced by the handle of the entity that reuses its index. */
	TArray<FMassEntityHandle> ReplaceStaleHandles(const int32 ArchetypeIndex, const TConstArrayView<FMassEntityHandle> Handles) const
	{
		const FArchetypeLayout& Layout = GetSteeringModel().Archetypes[ArchetypeIndex].Layout;
		TArray<FMassEntityHandle> LiveHandlesOfIndices(Handles);
		for (FMassEntityHandle& Handle : LiveHandlesOfIndices)
		{
			if (GetSteeringModel().CountStaleHandles(ArchetypeIndex, MakeArrayView(&Handle, 1)) > 0)
			{
				Handle = Layout.Entities.FindChecked(Layout.Positions.FindChecked(Handle.Index));
			}
		}
		return LiveHandlesOfIndices;
	}
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES

	/** Builds a collection of the archetype and compares its ranges, and the stale handles it reports, with the model. */
	FBuiltCollection BuildCollection(const int32 ArchetypeIndex, const EBuildKind Kind, const TConstArrayView<FMassEntityHandle> InHandles
		, const bool bFoldDuplicates)
	{
#if UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
		// the collection and both models are given the same handles, so everything but the report is compared as elsewhere
		const TArray<FMassEntityHandle> HandlesWithoutStale = ReplaceStaleHandles(ArchetypeIndex, InHandles);
		const TConstArrayView<FMassEntityHandle> Handles = HandlesWithoutStale;
#else
		const TConstArrayView<FMassEntityHandle> Handles = InHandles;
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
		FBuiltCollection Built;
		const FMassArchetypeHandle& Archetype = Archetypes[ArchetypeIndex];
		bool bMovedArchetype = false;
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		// a report counted before the build was made outside the building of a collection, where the model expects none
		const int32 NumReportedOutsideBuild = StaleReportCapture.TakeNumReported();
		if (NumReportedOutsideBuild != 0)
		{
			Fail(FString::Printf(TEXT("stale handle reports: %d made outside the building of a collection"), NumReportedOutsideBuild));
			return Built;
		}
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		{
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
			// the report of a stale handle is a warning, which StaleReportCapture counts, only inside a test scope
			const UE::Mass::Test::FInProgressTestScope ReportByWarning;
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
			switch (Kind)
			{
			case EBuildKind::GatherAll:
				Built.Collection = FMassArchetypeEntityCollection(Archetype);
				break;
			case EBuildKind::SingleHandle:
				bMovedArchetype = Roll(MoveCollectionShare);
				Built.Collection = bMovedArchetype ? FMassArchetypeEntityCollection(FMassArchetypeHandle(Archetype), Handles[0])
					: FMassArchetypeEntityCollection(Archetype, Handles[0]);
				break;
			default:
				Built.Collection = FMassArchetypeEntityCollection(Archetype, Handles, bFoldDuplicates
					? FMassArchetypeEntityCollection::FoldDuplicates : FMassArchetypeEntityCollection::NoDuplicates);
				break;
			}
		}
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		const int32 NumStaleHandlesReported = StaleReportCapture.TakeNumReported();
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Built.Expected[ModelIndex] = Kind == EBuildKind::GatherAll ? Models[ModelIndex].MakeGatherAllCollection(ArchetypeIndex)
				: Models[ModelIndex].MakeCollection(ArchetypeIndex, Handles, bFoldDuplicates);
		}

		if (Built.Collection.GetArchetype() != Archetype || Built.Collection.IsEmpty())
		{
			Fail(FString::Printf(TEXT("built collection: expected a collection of archetype %d"), ArchetypeIndex));
			return Built;
		}
		if (!CompareRanges(TEXT("built collection"), Built.Collection, Built.Expected[ExpectingModelIndex])
			|| !CompareUpToDate(TEXT("built collection"), Built.Collection, Built.Expected[ExpectingModelIndex]))
		{
			return Built;
		}
#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		if (!CompareStaleHandleReports(ArchetypeIndex, Handles, NumStaleHandlesReported))
		{
			return Built;
		}
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
		CountBuild(ArchetypeIndex, Kind, bMovedArchetype, Handles, bFoldDuplicates, Built.Expected[SteeringModelIndex]);
		return Built;
	}

	void CountBuild(const int32 ArchetypeIndex, const EBuildKind Kind, const bool bMovedArchetype
		, const TConstArrayView<FMassEntityHandle> Handles, const bool bFoldDuplicates, const FModelArchetypeCollection& Expected)
	{
		const FEntityCollectionModel& Model = GetSteeringModel();
		if (Kind == EBuildKind::GatherAll)
		{
			Coverage.NumGatherAllBuilds += Expected.Ranges.Num() > 0 ? 1 : 0;
			return;
		}

		for (int32 VariantIndex = 0; VariantIndex < NumRangeRuleVariants; ++VariantIndex)
		{
			const EEntityCollectionModelVariant RuleVariant = static_cast<EEntityCollectionModelVariant>(VariantIndex + 1);
			Coverage.NumBuildsToldApart[VariantIndex]
				+= Model.MakeCollection(ArchetypeIndex, Handles, bFoldDuplicates, RuleVariant).Ranges != Expected.Ranges ? 1 : 0;
		}

		int32 NumOfArchetype = 0;
		int32 NumForeign = 0;
		int32 NumDestroyed = 0;
		int32 NumUnset = 0;
		TMap<int32, int32> NumHandlesOfIndex;
		bool bNamesEntityRepeatedly = false;
		TSet<int32> IndicesOfLiveHandles;
		TSet<int32> IndicesOfDestroyedHandles;
		for (const FMassEntityHandle Handle : Handles)
		{
			const int32* LiveArchetypeIndex = Model.LiveEntities.Find(Handle);
			const bool bNamesEntity = Handle.IsSet() && Model.Archetypes[ArchetypeIndex].Layout.Positions.Contains(Handle.Index);
			NumOfArchetype += bNamesEntity ? 1 : 0;
			bNamesEntityRepeatedly |= bNamesEntity && ++NumHandlesOfIndex.FindOrAdd(Handle.Index) > 2;
			NumForeign += (LiveArchetypeIndex && !bNamesEntity) ? 1 : 0;
			NumDestroyed += (Handle.IsSet() && LiveArchetypeIndex == nullptr && !bNamesEntity) ? 1 : 0;
			NumUnset += Handle.IsSet() ? 0 : 1;
			if (bNamesEntity)
			{
				(LiveArchetypeIndex ? IndicesOfLiveHandles : IndicesOfDestroyedHandles).Add(Handle.Index);
			}
		}
		Coverage.NumDestroyedHandlesNamingAnotherEntity += IndicesOfDestroyedHandles.Difference(IndicesOfLiveHandles).Num();
		const int32 NumStaleHandles = Model.CountStaleHandles(ArchetypeIndex, Handles);
		Coverage.NumBuildsOfOneStaleHandle += (Handles.Num() == 1 && NumStaleHandles == 1) ? 1 : 0;
		Coverage.NumBuildsOfSeveralHandlesWithStale += (Handles.Num() > 1 && NumStaleHandles > 0) ? 1 : 0;
		Coverage.NumBuildsWithSeveralStaleHandles += NumStaleHandles > 1 ? 1 : 0;
		Coverage.NumBuildsCoveringWithoutStaleHandle += (Expected.Entities.Num() > 0 && NumStaleHandles == 0) ? 1 : 0;
		if (Kind == EBuildKind::SingleHandle)
		{
			Coverage.NumSingleHandleBuildsKept[bMovedArchetype ? 1 : 0] += Expected.Ranges.Num();
			Coverage.NumSingleHandleBuildsDropped[bMovedArchetype ? 1 : 0] += 1 - Expected.Ranges.Num();
			return;
		}
		Coverage.NumArrayBuildsOfNoHandle += Handles.Num() == 0 ? 1 : 0;
		if (Handles.Num() == 1)
		{
			Coverage.NumArrayBuildsOfOneHandleKept += Expected.Ranges.Num();
			Coverage.NumArrayBuildsOfOneHandleDropped += 1 - Expected.Ranges.Num();
		}
		if (Handles.Num() > 1)
		{
			Coverage.NumBuildsWithoutDuplicates += bFoldDuplicates ? 0 : 1;
			Coverage.NumBuildsFoldingDuplicates += NumOfArchetype > Expected.Entities.Num() ? 1 : 0;
			Coverage.NumBuildsFoldingRepeatedDuplicates += (bFoldDuplicates && bNamesEntityRepeatedly) ? 1 : 0;
			Coverage.NumBuildsDroppingForeignHandles += NumForeign > 0 ? 1 : 0;
			Coverage.NumBuildsDroppingDestroyedHandles += NumDestroyed > 0 ? 1 : 0;
			Coverage.NumBuildsDroppingUnsetHandles += NumUnset > 0 ? 1 : 0;
		}
	}

	/** @param bMayGatherAll Whether the collection may have open ended ranges. */
	FBuiltCollection BuildRandomCollection(const int32 ArchetypeIndex, const bool bMayGatherAll)
	{
		const int32 BuildRoll = RandomStream.RandRange(0, 99);
		if (BuildRoll < BuildRollEndGatherAll && bMayGatherAll)
		{
			return BuildCollection(ArchetypeIndex, EBuildKind::GatherAll, TConstArrayView<FMassEntityHandle>(), /*bFoldDuplicates=*/false);
		}
		if (BuildRoll < BuildRollEndSingleHandle)
		{
			return BuildCollection(ArchetypeIndex, EBuildKind::SingleHandle, PickHandles(ArchetypeIndex, /*bMayRepeat=*/false, 1)
				, /*bFoldDuplicates=*/false);
		}
		const bool bFoldDuplicates = Roll(FoldDuplicatesShare);
		return BuildCollection(ArchetypeIndex, EBuildKind::HandleArray, PickHandles(ArchetypeIndex, bFoldDuplicates, PickHandleCount())
			, bFoldDuplicates);
	}

	/** Remembers which held collections are up to date, and what was done to the archetypes, for CompareAfterMutation to count by. */
	void RememberHeldCollections()
	{
		for (int32 SlotIndex = 0; SlotIndex < NumHeldCollections; ++SlotIndex)
		{
			const FModelArchetypeCollection& Held = GetSteeringModel().HeldCollections[SlotIndex];
			bHeldWereUpToDate[SlotIndex] = Held.ArchetypeIndex != INDEX_NONE && GetSteeringModel().IsUpToDate(Held);
		}
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			HistoriesBeforeStep[ArchetypeIndex] = GetSteeringModel().Archetypes[ArchetypeIndex].History;
		}
	}

	/**
	 * Compares the cached collections, the stored handles and the emptiness of a collection of handles with the model.
	 * The models do not state the order of the stored handles: they take it from a collection that agrees with them.
	 */
	void CompareEntityCollection(const int32 SlotIndex)
	{
		const UE::Mass::FEntityCollection& Collection = EntityCollections[SlotIndex];
		const FModelEntityCollection& Expected = GetExpectingModel().EntityCollections[SlotIndex];
		const auto IsBefore = [](const FMassEntityHandle A, const FMassEntityHandle B)
			{
				return A.Index != B.Index ? A.Index < B.Index : A.SerialNumber < B.SerialNumber;
			};
		TArray<FMassEntityHandle> Handles(Collection.GetEntityHandlesView());
		TArray<FMassEntityHandle> ExpectedHandles = Expected.Handles;
		Algo::Sort(Handles, IsBefore);
		Algo::Sort(ExpectedHandles, IsBefore);
		if (Handles != ExpectedHandles)
		{
			Fail(FString::Printf(TEXT("%sexpected collection %d to store %d handles, got %d, or others"), MismatchInStoredHandles, SlotIndex
				, ExpectedHandles.Num(), Handles.Num()));
			return;
		}
		if (Collection.IsEmpty() != Expected.Handles.IsEmpty())
		{
			Fail(FString::Printf(TEXT("emptiness: expected collection %d to be empty: %d"), SlotIndex, Expected.Handles.IsEmpty()));
			return;
		}
		if (CompareCollections(TEXT("cached collections"), Collection.GetCachedPerArchetypeCollections(), Expected.Cached))
		{
			for (FEntityCollectionModel& Model : Models)
			{
				Model.EntityCollections[SlotIndex].Handles = Collection.GetEntityHandlesView();
			}
		}
	}

	/** Compares the entities, and every collection the driver keeps, with the model after a change of the entities. */
	void CompareAfterMutation(const bool bCompacted)
	{
		CompareEntityStates();
		if (HasFailed())
		{
			return;
		}
		ReadLayouts(bCompacted);
		for (int32 SlotIndex = 0; SlotIndex < NumHeldCollections && !HasFailed(); ++SlotIndex)
		{
			CompareUpToDate(TEXT("held collections"), HeldCollections[SlotIndex], GetExpectingModel().HeldCollections[SlotIndex]);
		}
		for (int32 SlotIndex = 0; SlotIndex < NumEntityCollections && !HasFailed(); ++SlotIndex)
		{
			CompareEntityCollection(SlotIndex);
		}
		if (HasFailed())
		{
			return;
		}

		for (int32 SlotIndex = 0; SlotIndex < NumHeldCollections; ++SlotIndex)
		{
			if (!bHeldWereUpToDate[SlotIndex])
			{
				continue;
			}
			const int32 ArchetypeIndex = GetSteeringModel().HeldCollections[SlotIndex].ArchetypeIndex;
			const FArchetypeHistory& Before = HistoriesBeforeStep[ArchetypeIndex];
			const FArchetypeHistory& After = GetSteeringModel().Archetypes[ArchetypeIndex].History;
			if (After.NumRemovals != Before.NumRemovals)
			{
				++Coverage.NumHeldOutdatedByRemoval;
			}
			else if (After.NumReorderingCompactions != Before.NumReorderingCompactions)
			{
				++Coverage.NumHeldOutdatedByCompaction;
			}
			else
			{
				Coverage.NumHeldKeptThroughAdditions += After.NumAdditions != Before.NumAdditions ? 1 : 0;
				Coverage.NumHeldKeptThroughCompaction += bCompacted ? 1 : 0;
			}
		}
	}

	void CreateEntities()
	{
		StepName = TEXT("a creation");
		const int32 ArchetypeIndex = RandomStream.RandRange(0, NumArchetypes - 1);
		TArray<FMassEntityHandle> NewHandles;
		if (Roll(SingleEntityShare))
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetypes[ArchetypeIndex]));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetypes[ArchetypeIndex], RandomStream.RandRange(2, MaxBatchSize), NewHandles);
		}
		OnEntitiesCreated(NewHandles, ArchetypeIndex);
	}

	void OnEntitiesCreated(const TConstArrayView<FMassEntityHandle> NewHandles, const int32 ArchetypeIndex)
	{
		for (const FMassEntityHandle Handle : NewHandles)
		{
			LiveHandles.Add(Handle);
			for (FEntityCollectionModel& Model : Models)
			{
				Model.OnEntityCreated(Handle, ArchetypeIndex);
			}
		}
		CompareAfterMutation(/*bCompacted=*/false);
	}

	void DestroyEntities()
	{
		StepName = TEXT("a destruction");
		if (Roll(SingleEntityShare))
		{
			const FMassEntityHandle Handle = PickLive();
			EntityManager->DestroyEntity(Handle);
			DestroyInModels(MakeArrayView(&Handle, 1), /*bByCollection=*/false);
		}
		else if (Roll(DestroyByHandlesShare))
		{
			const TArray<FMassEntityHandle> Handles = PickHandles(INDEX_NONE, /*bMayRepeat=*/true, PickHandleCount());
			EntityManager->BatchDestroyEntities(Handles);
			DestroyInModels(Handles, /*bByCollection=*/false);
		}
		else
		{
			const FBuiltCollection Built = BuildRandomCollection(RandomStream.RandRange(0, NumArchetypes - 1), /*bMayGatherAll=*/true);
			if (HasFailed())
			{
				return;
			}
			DestroyByCollections(MakeArrayView(&Built.Collection, 1), GetSteeringModel().GetEntities(Built.Expected[SteeringModelIndex]));
			return;
		}
		CompareAfterMutation(/*bCompacted=*/false);
	}

	/** @param Entities The entities the reference rules say the collections cover. */
	void DestroyByCollections(const TConstArrayView<FMassArchetypeEntityCollection> Collections, const TArray<FMassEntityHandle>& Entities)
	{
		EntityManager->BatchDestroyEntityChunks(Collections);
		DestroyInModels(Entities, /*bByCollection=*/true);
		CompareAfterMutation(/*bCompacted=*/false);
		Coverage.NumCollectionDestructions += (!HasFailed() && Entities.Num() > 0) ? 1 : 0;
	}

	/** @param Entities Handles, which may repeat or name no live entity, of the entities the reference rules say the collections cover. */
	void ChangeTagsByCollections(const TConstArrayView<FMassArchetypeEntityCollection> Collections, const TArray<FMassEntityHandle>& Entities)
	{
		const int32 TagsToAdd = RandomStream.RandRange(0, AllTags);
		const int32 TagsToRemove = RandomStream.RandRange(0, AllTags) & ~TagsToAdd;
		EntityManager->BatchChangeTagsForEntities(Collections, MakeTags(TagsToAdd), MakeTags(TagsToRemove));
		const int32 NumMoved = ChangeTagsInModels(Entities, TagsToAdd, TagsToRemove);
		CompareAfterMutation(/*bCompacted=*/false);
		Coverage.NumCollectionMoves += (!HasFailed() && NumMoved > 0) ? 1 : 0;
	}

	void MoveEntities()
	{
		StepName = TEXT("a move");
		if (Roll(SingleEntityShare))
		{
			const FMassEntityHandle Handle = PickLive();
			const int32 Tag = 1 << RandomStream.RandRange(0, NumTags - 1);
			const bool bHasTag = (GetSteeringModel().LiveEntities.FindChecked(Handle) & Tag) != 0;
			if (bHasTag)
			{
				EntityManager->RemoveTagFromEntity(Handle, TagTypes[FMath::FloorLog2(Tag)]);
			}
			else
			{
				EntityManager->AddTagToEntity(Handle, TagTypes[FMath::FloorLog2(Tag)]);
			}
			ChangeTagsInModels(MakeArrayView(&Handle, 1), bHasTag ? 0 : Tag, bHasTag ? Tag : 0);
			CompareAfterMutation(/*bCompacted=*/false);
			return;
		}

		const TArray<FMassEntityHandle> Handles = PickHandles(INDEX_NONE, /*bMayRepeat=*/true, PickHandleCount());
		TArray<FMassArchetypeEntityCollection> Collections;
		UE::Mass::Utils::CreateEntityCollections(*EntityManager, Handles, FMassArchetypeEntityCollection::FoldDuplicates, Collections);
		ChangeTagsByCollections(Collections, Handles);
	}

	void Compact()
	{
		StepName = TEXT("a compaction");
		EntityManager->DoEntityCompaction(TNumericLimits<double>::Max());
		CompareAfterMutation(/*bCompacted=*/true);
	}

	void SetHeld(const int32 SlotIndex, const FBuiltCollection& Built)
	{
		HeldCollections[SlotIndex] = Built.Collection;
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Models[ModelIndex].HeldCollections[SlotIndex] = Built.Expected[ModelIndex];
		}
	}

	FBuiltCollection GetHeld(const int32 SlotIndex) const
	{
		FBuiltCollection Built;
		Built.Collection = HeldCollections[SlotIndex];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Built.Expected[ModelIndex] = Models[ModelIndex].HeldCollections[SlotIndex];
		}
		return Built;
	}

	bool IsHeldUsable(const int32 SlotIndex) const
	{
		const FModelArchetypeCollection& Held = GetSteeringModel().HeldCollections[SlotIndex];
		return Held.ArchetypeIndex != INDEX_NONE && GetSteeringModel().IsUpToDate(Held);
	}

	void BuildHeld(const int32 SlotIndex)
	{
		StepName = TEXT("a held collection built");
		const FBuiltCollection Built = BuildRandomCollection(RandomStream.RandRange(0, NumArchetypes - 1), /*bMayGatherAll=*/true);
		if (HasFailed())
		{
			return;
		}
		SetHeld(SlotIndex, Built);
		CompareUse(Built);
	}

	void UseHeld(const int32 SlotIndex)
	{
		if (!IsHeldUsable(SlotIndex))
		{
			BuildHeld(SlotIndex);
			return;
		}
		StepName = TEXT("a held collection used");
		const FBuiltCollection Held = GetHeld(SlotIndex);
		const FModelArchetypeCollection& Steering = Held.Expected[SteeringModelIndex];
		const TArray<FMassEntityHandle> Entities = GetSteeringModel().GetEntities(Steering);
		const int32 UseRoll = RandomStream.RandRange(0, 99);
		if (Steering.HasOpenEndedRanges() && Roll(GrowGatherAllShare))
		{
			const FArchetypeLayout& Layout = GetSteeringModel().Archetypes[Steering.ArchetypeIndex].Layout;
			TArray<FMassEntityHandle> NewHandles;
			EntityManager->BatchCreateEntities(Archetypes[Steering.ArchetypeIndex]
				, Layout.NumChunks * Layout.NumEntitiesPerChunk - Layout.Positions.Num() + RandomStream.RandRange(1, MaxBatchSize), NewHandles);
			OnEntitiesCreated(NewHandles, Steering.ArchetypeIndex);
			if (!HasFailed())
			{
				AppendToHeld(SlotIndex, GetSteeringModel().GetEntities(GetSteeringModel().HeldCollections[SlotIndex]));
			}
		}
		else if (Steering.Ranges.Num() == 0 && !Steering.bBuiltToGatherAll)
		{
			AppendToHeld(SlotIndex, Entities);
		}
		else if (UseRoll < UseRollEndVisit)
		{
			CompareUse(Held);
		}
		else if (UseRoll < UseRollEndDestroy)
		{
			DestroyByCollections(MakeArrayView(&HeldCollections[SlotIndex], 1), Entities);
		}
		else if (UseRoll < UseRollEndMove)
		{
			ChangeTagsByCollections(MakeArrayView(&HeldCollections[SlotIndex], 1), Entities);
		}
		else
		{
			AppendToHeld(SlotIndex, Entities);
		}
	}

	/** @param Entities The entities the reference rules say the held collection covers. */
	void AppendToHeld(const int32 SlotIndex, const TArray<FMassEntityHandle>& Entities)
	{
		const int32 ArchetypeIndex = GetSteeringModel().HeldCollections[SlotIndex].ArchetypeIndex;
		// by index, so that no handle of a destroyed entity names a covered entity that reuses its index
		TSet<int32> CoveredIndices;
		for (const FMassEntityHandle Entity : Entities)
		{
			CoveredIndices.Add(Entity.Index);
		}
		const bool bFoldDuplicates = Roll(FoldDuplicatesShare);
		const FBuiltCollection Other = BuildCollection(ArchetypeIndex, EBuildKind::HandleArray
			, PickHandles(ArchetypeIndex, bFoldDuplicates, PickHandleCount(), CoveredIndices), bFoldDuplicates);
		if (HasFailed())
		{
			return;
		}

		const bool bHadRanges = GetSteeringModel().HeldCollections[SlotIndex].Ranges.Num() > 0;
		const bool bHadOpenEndedRanges = GetSteeringModel().HeldCollections[SlotIndex].HasOpenEndedRanges();
		if (Roll(MoveCollectionShare))
		{
			HeldCollections[SlotIndex].Append(FMassArchetypeEntityCollection(Other.Collection));
		}
		else
		{
			HeldCollections[SlotIndex].Append(Other.Collection);
		}
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Models[ModelIndex].AppendRanges(Models[ModelIndex].HeldCollections[SlotIndex], Other.Expected[ModelIndex]);
		}

		const FBuiltCollection Held = GetHeld(SlotIndex);
		if (!CompareRanges(TEXT("appended collection"), Held.Collection, Held.Expected[ExpectingModelIndex])
			|| !CompareUpToDate(TEXT("appended collection"), Held.Collection, Held.Expected[ExpectingModelIndex]))
		{
			return;
		}
		CompareUse(Held);
		if (!HasFailed() && Other.Expected[SteeringModelIndex].Ranges.Num() > 0)
		{
			Coverage.NumRangeAppends += bHadRanges ? 1 : 0;
			Coverage.NumRangeAppendsToNoRanges += bHadRanges ? 0 : 1;
			Coverage.NumRangeAppendsToGatherAll += bHadOpenEndedRanges ? 1 : 0;
		}
	}

	/**
	 * @param PreferredArchetypeIndex The archetype of the collection, or INDEX_NONE for that of a random live entity.
	 * @return a collection built from handles of live entities of one archetype, without ranges when the archetype has no entity.
	 */
	FBuiltCollection BuildCollectionWithRanges(const int32 PreferredArchetypeIndex = INDEX_NONE)
	{
		const int32 ArchetypeIndex = PreferredArchetypeIndex != INDEX_NONE ? PreferredArchetypeIndex
			: LiveHandles.Num() > 0 ? GetSteeringModel().LiveEntities.FindChecked(PickLive())
			: RandomStream.RandRange(0, NumArchetypes - 1);
		TArray<FMassEntityHandle> Handles = PickHandles(ArchetypeIndex, /*bMayRepeat=*/false, RandomStream.RandRange(1, MaxHandlesPerInput));
		Handles.RemoveAll([this, ArchetypeIndex](const FMassEntityHandle Handle)
			{
				const int32* LiveArchetypeIndex = GetSteeringModel().LiveEntities.Find(Handle);
				return LiveArchetypeIndex == nullptr || *LiveArchetypeIndex != ArchetypeIndex;
			});
		return BuildCollection(ArchetypeIndex, EBuildKind::HandleArray, Handles, /*bFoldDuplicates=*/false);
	}

	/** @return whether the cached collections of the collection of handles cover its handles and one of them is out of date. */
	bool HasCachedGoneOutOfDate(const int32 SlotIndex) const
	{
		const FModelEntityCollection& Steering = GetSteeringModel().EntityCollections[SlotIndex];
		return Steering.bCachedCoverHandles && !GetSteeringModel().AreCachedCollectionsUpToDate(Steering);
	}

	/**
	 * @return whether, by the reference rules, the collection is up to date, has ranges and is of an archetype no cached collection
	 *	of the collection of handles is of, while those cover its handles and one of them is out of date.
	 */
	bool DoesStaleCacheAloneKeepOut(const int32 SlotIndex, const FModelArchetypeCollection& Incoming) const
	{
		return HasCachedGoneOutOfDate(SlotIndex) && Incoming.Ranges.Num() > 0 && GetSteeringModel().IsUpToDate(Incoming)
			&& !GetSteeringModel().EntityCollections[SlotIndex].Cached.ContainsByPredicate(
				[&Incoming](const FModelArchetypeCollection& Cached) { return Cached.ArchetypeIndex == Incoming.ArchetypeIndex; });
	}

	/** @return an archetype that has entities and that no cached collection of the collection of handles is of, or INDEX_NONE. */
	int32 PickArchetypeNotCached(const int32 SlotIndex)
	{
		TArray<int32, TInlineAllocator<NumArchetypes>> ArchetypeIndices;
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			if (GetSteeringModel().Archetypes[ArchetypeIndex].Layout.Positions.Num() > 0
				&& !GetSteeringModel().EntityCollections[SlotIndex].Cached.ContainsByPredicate(
					[ArchetypeIndex](const FModelArchetypeCollection& Cached) { return Cached.ArchetypeIndex == ArchetypeIndex; }))
			{
				ArchetypeIndices.Add(ArchetypeIndex);
			}
		}
		return ArchetypeIndices.Num() > 0 ? ArchetypeIndices[RandomStream.RandRange(0, ArchetypeIndices.Num() - 1)] : INDEX_NONE;
	}

	void CountAppendOutcome(const FEntityCollectionModel::EAppendOutcome Outcome, const bool bWithHandles, const bool bStaleCacheAloneKeptOut)
	{
		const bool bCached = Outcome == FEntityCollectionModel::EAppendOutcome::Stored || Outcome == FEntityCollectionModel::EAppendOutcome::Merged;
		Coverage.NumCollectionsStored += Outcome == FEntityCollectionModel::EAppendOutcome::Stored ? 1 : 0;
		Coverage.NumCollectionsMerged += Outcome == FEntityCollectionModel::EAppendOutcome::Merged ? 1 : 0;
		Coverage.NumOverlappingAppends += Outcome == FEntityCollectionModel::EAppendOutcome::DroppedForSharedEntities ? 1 : 0;
		Coverage.NumAppendsOverStaleCache
			+= (Outcome == FEntityCollectionModel::EAppendOutcome::DroppedForStaleCache && bStaleCacheAloneKeptOut) ? 1 : 0;
		Coverage.NumAppendsWithHandlesCached += (bWithHandles && bCached) ? 1 : 0;
		Coverage.NumAppendsWithHandlesOutOfDate
			+= (bWithHandles && Outcome == FEntityCollectionModel::EAppendOutcome::DroppedForOutOfDateCollection) ? 1 : 0;
	}

	void AppendHandlesToEntityCollection(const int32 SlotIndex, const TArray<FMassEntityHandle>& Handles, const bool bOneByOne)
	{
		UE::Mass::FEntityCollection& Collection = EntityCollections[SlotIndex];
		const bool bHadCached = GetSteeringModel().EntityCollections[SlotIndex].Cached.Num() > 0;
		if (bOneByOne)
		{
			for (const FMassEntityHandle Handle : Handles)
			{
				Collection.AddHandle(Handle);
			}
		}
		else if (Roll(MoveCollectionShare))
		{
			Collection.AppendHandles(TArray<FMassEntityHandle>(Handles));
		}
		else
		{
			Collection.AppendHandles(MakeArrayView(Handles));
		}
		for (FEntityCollectionModel& Model : Models)
		{
			Model.AppendHandles(Model.EntityCollections[SlotIndex], Handles);
		}
		CompareEntityCollection(SlotIndex);
		Coverage.NumAppendsOverCachedCollections += (!HasFailed() && bHadCached) ? 1 : 0;
	}

	void AppendCollectionToEntityCollection(const int32 SlotIndex)
	{
		if (Roll(FetchBeforeAppendShare))
		{
			Fetch(SlotIndex);
			if (HasFailed())
			{
				return;
			}
		}
		FBuiltCollection Incoming;
		// a cached collection with open ended ranges comes to cover entities that are not among the stored handles, so none is appended
		TArray<int32> UsableSlots;
		for (int32 HeldIndex = 0; HeldIndex < NumHeldCollections; ++HeldIndex)
		{
			if (IsHeldUsable(HeldIndex) && !GetSteeringModel().HeldCollections[HeldIndex].HasOpenEndedRanges())
			{
				UsableSlots.Add(HeldIndex);
			}
		}
		const int32 ArchetypeNotCached = HasCachedGoneOutOfDate(SlotIndex) ? PickArchetypeNotCached(SlotIndex) : INDEX_NONE;
		if (ArchetypeNotCached != INDEX_NONE && Roll(AppendBesideStaleCacheShare))
		{
			Incoming = BuildCollectionWithRanges(ArchetypeNotCached);
			if (HasFailed())
			{
				return;
			}
		}
		else if (Roll(AppendHeldShare) && UsableSlots.Num() > 0)
		{
			Incoming = GetHeld(UsableSlots[RandomStream.RandRange(0, UsableSlots.Num() - 1)]);
		}
		else if (!Roll(AppendEmptyShare))
		{
			Incoming = BuildRandomCollection(RandomStream.RandRange(0, NumArchetypes - 1), /*bMayGatherAll=*/false);
			if (HasFailed())
			{
				return;
			}
		}

		const bool bStaleCacheAloneKeepsOut = DoesStaleCacheAloneKeepOut(SlotIndex, Incoming.Expected[SteeringModelIndex]);
		if (Roll(MoveCollectionShare))
		{
			EntityCollections[SlotIndex].AppendCollection(FMassArchetypeEntityCollection(Incoming.Collection));
		}
		else
		{
			EntityCollections[SlotIndex].AppendCollection(Incoming.Collection);
		}
		FEntityCollectionModel::EAppendOutcome Outcomes[NumModels];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Outcomes[ModelIndex] = Models[ModelIndex].AppendCollection(Models[ModelIndex].EntityCollections[SlotIndex]
				, Incoming.Expected[ModelIndex]);
		}
		CompareEntityCollection(SlotIndex);
		if (!HasFailed())
		{
			CountAppendOutcome(Outcomes[SteeringModelIndex], /*bWithHandles=*/false, bStaleCacheAloneKeepsOut);
			const FModelArchetypeCollection& Steering = Incoming.Expected[SteeringModelIndex];
			Coverage.NumAppendsWithoutArchetype += Steering.ArchetypeIndex == INDEX_NONE ? 1 : 0;
			Coverage.NumAppendsWithoutRanges += (Steering.ArchetypeIndex != INDEX_NONE && Steering.Ranges.Num() == 0) ? 1 : 0;
			if (Outcomes[SteeringModelIndex] == FEntityCollectionModel::EAppendOutcome::Merged && Roll(FetchAfterMergeShare))
			{
				Fetch(SlotIndex);
			}
		}
	}

	void AppendHandlesWithCollectionToEntityCollection(const int32 SlotIndex)
	{
		if (Roll(FetchBeforeAppendShare))
		{
			Fetch(SlotIndex);
			if (HasFailed())
			{
				return;
			}
		}
		FBuiltCollection Incoming;
		TArray<int32> OutOfDateSlots;
		for (int32 HeldIndex = 0; HeldIndex < NumHeldCollections; ++HeldIndex)
		{
			const FModelArchetypeCollection& Held = GetSteeringModel().HeldCollections[HeldIndex];
			if (Held.ArchetypeIndex != INDEX_NONE && !Held.HasOpenEndedRanges() && Held.Ranges.Num() > 0 && !GetSteeringModel().IsUpToDate(Held))
			{
				OutOfDateSlots.Add(HeldIndex);
			}
		}
		if (Roll(AppendOutOfDateShare) && OutOfDateSlots.Num() > 0)
		{
			Incoming = GetHeld(OutOfDateSlots[RandomStream.RandRange(0, OutOfDateSlots.Num() - 1)]);
		}
		else
		{
			Incoming = BuildCollectionWithRanges();
			if (HasFailed())
			{
				return;
			}
		}
		const FModelArchetypeCollection& Steering = Incoming.Expected[SteeringModelIndex];
		if (Steering.Ranges.Num() == 0)
		{
			// a collection without ranges would be cached all the same, also by a collection of handles that stores none
			return;
		}

		const bool bStaleCacheAloneKeepsOut = DoesStaleCacheAloneKeepOut(SlotIndex, Steering);
		EntityCollections[SlotIndex].AppendHandles(Steering.Entities, FMassArchetypeEntityCollection(Incoming.Collection));
		FEntityCollectionModel::EAppendOutcome Outcomes[NumModels];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Outcomes[ModelIndex] = Models[ModelIndex].AppendHandlesWithCollection(Models[ModelIndex].EntityCollections[SlotIndex]
				, Steering.Entities, Incoming.Expected[ModelIndex]);
		}
		CompareEntityCollection(SlotIndex);
		if (!HasFailed())
		{
			CountAppendOutcome(Outcomes[SteeringModelIndex], /*bWithHandles=*/true, bStaleCacheAloneKeepsOut);
		}
	}

	void RemoveDuplicatesOfEntityCollection(const int32 SlotIndex)
	{
		const bool bForce = Roll(ForcedRemovalShare);
		const FEntityCollectionModel& SteeringModel = GetSteeringModel();
		const bool bMayHoldDuplicates = SteeringModel.EntityCollections[SlotIndex].bMayHoldDuplicates;
		const bool bHeldHandleOfNoLiveEntity = SteeringModel.EntityCollections[SlotIndex].Handles.ContainsByPredicate(
			[&SteeringModel](const FMassEntityHandle Handle) { return !SteeringModel.LiveEntities.Contains(Handle); });
		const bool bReported = EntityCollections[SlotIndex].UpdateAndRemoveDuplicates(*EntityManager, bForce);
		bool bExpectReports[NumModels];
		FEntityCollectionModel::FRemovalInfo Infos[NumModels];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			bExpectReports[ModelIndex] = Models[ModelIndex].RemoveDuplicates(Models[ModelIndex].EntityCollections[SlotIndex], bForce
				, Infos[ModelIndex]);
		}
		const bool bExpectReport = bExpectReports[ExpectingModelIndex];
		const FEntityCollectionModel::FRemovalInfo& Info = Infos[SteeringModelIndex];
		CompareEntityCollection(SlotIndex);
		if (HasFailed())
		{
			return;
		}
		if (bReported != bExpectReport)
		{
			Fail(FString::Printf(TEXT("duplicate removal: expected it to report dropped handles: %d, got %d"), bExpectReport, bReported));
			return;
		}
		Coverage.NumRemovalsOfDuplicates += Info.NumDuplicates > 0 ? 1 : 0;
		const int32 NumUnsetHandles = Info.NumDeadHandles - Info.NumDestroyedHandles;
		Coverage.NumRemovalsOfDestroyedHandles += Info.NumDestroyedHandles > 0 ? 1 : 0;
		Coverage.NumRemovalsOfDestroyedHandlesAlone += (Info.NumDestroyedHandles > 0 && Info.NumDuplicates == 0 && NumUnsetHandles == 0) ? 1 : 0;
		Coverage.NumRemovalsOfDestroyedHandlesWithOthers
			+= (Info.NumDestroyedHandles > 0 && (Info.NumDuplicates > 0 || NumUnsetHandles > 0)) ? 1 : 0;
		Coverage.NumRemovalsOfUnsetHandles += NumUnsetHandles > 0 ? 1 : 0;
		Coverage.NumRemovalsSkipped += (!Info.bRan && bHeldHandleOfNoLiveEntity) ? 1 : 0;
		Coverage.NumRemovalsForced += (Info.bRan && !bMayHoldDuplicates && Info.NumDeadHandles + Info.NumDuplicates > 0) ? 1 : 0;
	}

	void QueryUpToDate(const int32 SlotIndex)
	{
		if (Roll(FetchBeforeQueryShare))
		{
			Fetch(SlotIndex);
			if (HasFailed())
			{
				return;
			}
		}
		const FModelEntityCollection& Steering = GetSteeringModel().EntityCollections[SlotIndex];
		const bool bCoversHandles = Steering.bCachedCoverHandles;
		const bool bHadCached = Steering.Cached.Num() > 0;
		const bool bCachedWereUpToDate = GetSteeringModel().AreCachedCollectionsUpToDate(Steering);

		const bool bUpToDate = EntityCollections[SlotIndex].IsUpToDate();
		bool bExpectUpToDates[NumModels];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			bExpectUpToDates[ModelIndex] = Models[ModelIndex].UpdateUpToDate(Models[ModelIndex].EntityCollections[SlotIndex], /*bAsked=*/true);
		}
		const bool bExpectUpToDate = bExpectUpToDates[ExpectingModelIndex];
		if (bUpToDate != bExpectUpToDate)
		{
			Fail(FString::Printf(TEXT("up to date query: expected %d, got %d"), bExpectUpToDate, bUpToDate));
			return;
		}
		CompareEntityCollection(SlotIndex);
		if (!HasFailed() && bCoversHandles)
		{
			Coverage.NumUpToDateQueriesAfterArchetypeChange += bCachedWereUpToDate ? 0 : 1;
			Coverage.NumUpToDateQueriesOfValidCache += (bCachedWereUpToDate && bHadCached) ? 1 : 0;
		}
	}

	void Fetch(const int32 SlotIndex)
	{
		const FModelEntityCollection& Steering = GetSteeringModel().EntityCollections[SlotIndex];
		const bool bCoversHandles = Steering.bCachedCoverHandles;
		const bool bHadCached = Steering.Cached.Num() > 0;
		const bool bCachedWereUpToDate = GetSteeringModel().AreCachedCollectionsUpToDate(Steering);
		const bool bGroupingWouldChangeCached = GetSteeringModel().WouldGroupingChangeCached(Steering);

		const TConstArrayView<FMassArchetypeEntityCollection> Collections
			= EntityCollections[SlotIndex].GetUpToDatePerArchetypeCollections(*EntityManager);
		FEntityCollectionModel::FGroupingInfo Infos[NumModels];
		for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
		{
			Infos[ModelIndex] = Models[ModelIndex].Fetch(Models[ModelIndex].EntityCollections[SlotIndex]);
		}
		const FEntityCollectionModel::FGroupingInfo& Info = Infos[SteeringModelIndex];
		if (!CompareCollections(TEXT("grouped collections"), Collections, GetExpectingModel().EntityCollections[SlotIndex].Cached))
		{
			return;
		}
		const TArray<FMassEntityHandle> Entities = GetSteeringModel().GetGroupedEntities(Steering);
		// the model does not state the order of the collections, so the calls it expects follow the order they come in
		TArray<TArray<FMassEntityHandle>> ExpectedVisits;
		for (const FMassArchetypeEntityCollection& Collection : Collections)
		{
			const int32 ArchetypeIndex = FindArchetypeIndex(Collection.GetArchetype());
			ExpectedVisits.Append(GetExpectingModel().GetEntitiesPerRange(*GetExpectingModel().EntityCollections[SlotIndex].Cached.FindByPredicate(
				[ArchetypeIndex](const FModelArchetypeCollection& Cached) { return Cached.ArchetypeIndex == ArchetypeIndex; })));
		}
		if (!CompareVisits(VisitCollections(Collections), ExpectedVisits))
		{
			return;
		}
		CompareEntityCollection(SlotIndex);
		if (HasFailed())
		{
			return;
		}

		Coverage.NumVisitedEntities += Entities.Num();
		Coverage.NumFetchesAfterArchetypeChange += (bCoversHandles && !bCachedWereUpToDate) ? 1 : 0;
		Coverage.NumFetchesServedFromCache += (!Info.bGrouped && bHadCached && bGroupingWouldChangeCached) ? 1 : 0;
		if (Info.bGrouped)
		{
			Coverage.NumGroupingsFoldingDuplicates += Info.bNamesEntityTwice ? 1 : 0;
			Coverage.NumGroupingsWithoutLiveEntity += (Info.NumLiveHandles == 0 && Steering.Handles.Num() > 0) ? 1 : 0;
			Coverage.NumGroupingsOfLastHandleAlone += Info.bOnlyLastHandleIsLive ? 1 : 0;
			Coverage.NumGroupingsOfSeveralArchetypes += Info.NumArchetypes > 1 ? 1 : 0;
			Coverage.NumGroupingsStayingInArchetype += Info.bStaysInArchetype ? 1 : 0;
			Coverage.NumGroupingsReturningToArchetype += Info.bReturnsToArchetype ? 1 : 0;
		}

		if (Roll(BatchOverFetchedShare))
		{
			if (Roll(BatchDestroysShare))
			{
				DestroyByCollections(Collections, Entities);
			}
			else
			{
				ChangeTagsByCollections(Collections, Entities);
			}
		}
	}

	void ReplaceEntityCollection(const int32 SlotIndex)
	{
		UE::Mass::FEntityCollection& Collection = EntityCollections[SlotIndex];
		const int32 NewRoll = RandomStream.RandRange(0, 99);
		if (NewRoll < NewRollEndDefault)
		{
			Collection = UE::Mass::FEntityCollection();
			for (FEntityCollectionModel& Model : Models)
			{
				Model.EntityCollections[SlotIndex] = FModelEntityCollection();
			}
		}
		else if (NewRoll < NewRollEndFromCollection)
		{
			const FBuiltCollection Built = BuildRandomCollection(RandomStream.RandRange(0, NumArchetypes - 1), /*bMayGatherAll=*/false);
			if (HasFailed())
			{
				return;
			}
			Collection = Roll(MoveCollectionShare) ? UE::Mass::FEntityCollection(FMassArchetypeEntityCollection(Built.Collection))
				: UE::Mass::FEntityCollection(Built.Collection);
			for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
			{
				Models[ModelIndex].EntityCollections[SlotIndex] = FModelEntityCollection();
				Models[ModelIndex].AppendCollection(Models[ModelIndex].EntityCollections[SlotIndex], Built.Expected[ModelIndex]);
			}
		}
		else if (NewRoll < NewRollEndFromHandles)
		{
			// the constructor declares its handles free of duplicates, unlike the handles appended later
			const TArray<FMassEntityHandle> Handles = PickHandles(INDEX_NONE, /*bMayRepeat=*/false, PickHandleCount());
			Collection = UE::Mass::FEntityCollection(MakeArrayView(Handles));
			for (FEntityCollectionModel& Model : Models)
			{
				FModelEntityCollection& ModelCollection = Model.EntityCollections[SlotIndex];
				ModelCollection = FModelEntityCollection();
				ModelCollection.Handles = Handles;
				ModelCollection.bCachedCoverHandles = Handles.IsEmpty();
			}
		}
		else if (NewRoll < NewRollEndFromDestroyedHandles)
		{
			TArray<FMassEntityHandle> Handles;
			for (int32 Count = RandomStream.RandRange(1, MaxDestroyedHandlesPerInput); Count > 0; --Count)
			{
				Handles.Add(DestroyedHandles.Num() > 0 ? DestroyedHandles[RandomStream.RandRange(0, DestroyedHandles.Num() - 1)]
					: FMassEntityHandle());
			}
			if (Roll(LiveHandleLastShare) && LiveHandles.Num() > 0)
			{
				Handles.Add(PickLive());
			}
			Collection = UE::Mass::FEntityCollection();
			Collection.AppendHandles(MakeArrayView(Handles));
			for (FEntityCollectionModel& Model : Models)
			{
				Model.EntityCollections[SlotIndex] = FModelEntityCollection();
				Model.AppendHandles(Model.EntityCollections[SlotIndex], Handles);
			}
			CompareEntityCollection(SlotIndex);
			if (!HasFailed())
			{
				Fetch(SlotIndex);
			}
			return;
		}
		else
		{
			const FBuiltCollection Built = BuildCollectionWithRanges();
			if (HasFailed() || Built.Expected[SteeringModelIndex].Ranges.Num() == 0)
			{
				return;
			}
			const TArray<FMassEntityHandle>& Handles = Built.Expected[SteeringModelIndex].Entities;
			Collection = UE::Mass::FEntityCollection(MakeArrayView(Handles), FMassArchetypeEntityCollection(Built.Collection));
			for (int32 ModelIndex = 0; ModelIndex < NumModels; ++ModelIndex)
			{
				FModelEntityCollection& ModelCollection = Models[ModelIndex].EntityCollections[SlotIndex];
				ModelCollection = FModelEntityCollection();
				ModelCollection.Handles = Handles;
				ModelCollection.Cached.Add(Built.Expected[ModelIndex]);
			}
		}
		CompareEntityCollection(SlotIndex);
	}

	/** @return SlotIndex, or with a chance of Share percent a collection of handles Predicate holds for by the reference rules, if any. */
	template<typename TPredicate>
	int32 PreferEntityCollection(const int32 SlotIndex, const int32 Share, TPredicate&& Predicate)
	{
		if (!Roll(Share))
		{
			return SlotIndex;
		}
		TArray<int32, TInlineAllocator<NumEntityCollections>> Slots;
		for (int32 Index = 0; Index < NumEntityCollections; ++Index)
		{
			if (Predicate(GetSteeringModel().EntityCollections[Index]))
			{
				Slots.Add(Index);
			}
		}
		return Slots.Num() > 0 ? Slots[RandomStream.RandRange(0, Slots.Num() - 1)] : SlotIndex;
	}

	void ChangeEntityCollection(const int32 SlotIndex)
	{
		const FEntityCollectionModel& SteeringModel = GetSteeringModel();
		StepName = TEXT("a collection of handles changed");
		const int32 ChangeRoll = RandomStream.RandRange(0, 99);
		if (ChangeRoll < ChangeRollEndAddHandle)
		{
			AppendHandlesToEntityCollection(SlotIndex, PickHandles(INDEX_NONE, /*bMayRepeat=*/true, 1), /*bOneByOne=*/true);
		}
		else if (ChangeRoll < ChangeRollEndAppendHandles)
		{
			AppendHandlesToEntityCollection(SlotIndex, PickHandles(INDEX_NONE, /*bMayRepeat=*/true, PickHandleCount()), /*bOneByOne=*/false);
		}
		else if (ChangeRoll < ChangeRollEndAppendCollection)
		{
			AppendCollectionToEntityCollection(SlotIndex);
		}
		else if (ChangeRoll < ChangeRollEndAppendHandlesWithCollection)
		{
			AppendHandlesWithCollectionToEntityCollection(SlotIndex);
		}
		else if (ChangeRoll < ChangeRollEndRemoveDuplicates)
		{
			RemoveDuplicatesOfEntityCollection(PreferEntityCollection(SlotIndex, RemovalWithoutDuplicatesShare
				, [&SteeringModel](const FModelEntityCollection& Collection)
				{
					return !Collection.bMayHoldDuplicates && Collection.Handles.ContainsByPredicate(
						[&SteeringModel](const FMassEntityHandle Handle) { return !SteeringModel.LiveEntities.Contains(Handle); });
				}));
		}
		else if (ChangeRoll < ChangeRollEndMarkDirty)
		{
			EntityCollections[SlotIndex].MarkDirty();
			for (FEntityCollectionModel& Model : Models)
			{
				Model.MarkDirty(Model.EntityCollections[SlotIndex]);
			}
			CompareEntityCollection(SlotIndex);
		}
		else if (ChangeRoll < ChangeRollEndQueryUpToDate)
		{
			QueryUpToDate(SlotIndex);
		}
		else if (ChangeRoll < ChangeRollEndFetch)
		{
			Fetch(PreferEntityCollection(SlotIndex, FetchUncoalescedShare
				, [&SteeringModel](const FModelEntityCollection& Collection)
				{
					return Collection.Cached.Num() > 0 && Collection.bCachedCoverHandles
						&& SteeringModel.AreCachedCollectionsUpToDate(Collection) && SteeringModel.WouldGroupingChangeCached(Collection);
				}));
		}
		else
		{
			ReplaceEntityCollection(SlotIndex);
		}
	}

	void Step()
	{
		RememberHeldCollections();
		const int32 StepRoll = RandomStream.RandRange(0, 99);
		const bool bNeedsEntities = StepRoll >= StepRollEndCreate && StepRoll < StepRollEndMove && LiveHandles.Num() == 0;
		if (bNeedsEntities || (StepRoll < StepRollEndCreate && LiveHandles.Num() < MaxLiveEntities))
		{
			CreateEntities();
		}
		else if (StepRoll < StepRollEndDestroy)
		{
			DestroyEntities();
		}
		else if (StepRoll < StepRollEndMove)
		{
			MoveEntities();
		}
		else if (StepRoll < StepRollEndCompact)
		{
			Compact();
		}
		else if (StepRoll < StepRollEndBuildHeld)
		{
			BuildHeld(RandomStream.RandRange(0, NumHeldCollections - 1));
		}
		else if (StepRoll < StepRollEndUseHeld)
		{
			UseHeld(RandomStream.RandRange(0, NumHeldCollections - 1));
		}
		else
		{
			ChangeEntityCollection(RandomStream.RandRange(0, NumEntityCollections - 1));
		}
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, %s: %s"), Seed, StepIndex, StepName, *Description);
		}
	}

#if UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	/**
	 * Counts the stale handles reported on this thread from the warnings the reports are logged as inside a test scope,
	 * and keeps those warnings out of the log output.
	 * A warning is counted on the thread that logs it, before the call that logs it returns.
	 */
	struct FStaleHandleReportCapture
	{
		FStaleHandleReportCapture()
			: ThreadId(FPlatformTLS::GetCurrentThreadId())
			, PreviousVerbosity(LogMassTestableEnsures.GetVerbosity())
		{
			// the low-level tests run with the category below Warning, which drops the report before anything can count it
			if (PreviousVerbosity < ELogVerbosity::Warning)
			{
				LogMassTestableEnsures.SetVerbosity(ELogVerbosity::Warning);
			}
			Filter.Emplace([this](const TCHAR* Message, const ELogVerbosity::Type Verbosity, const FName& Category)
				{
					// a warning another thread logs is not about the driver's collections
					if (Category != LogMassTestableEnsures.GetCategoryName() || FPlatformTLS::GetCurrentThreadId() != ThreadId
						|| FCString::Strstr(Message, StaleHandleReportStart) == nullptr)
					{
						return false;
					}
					++NumReported;
					return true;
				});
		}

		~FStaleHandleReportCapture()
		{
			Filter.Reset();
			// setting a verbosity clears the category's break-on-log request, so it is set only to undo the constructor's change
			if (LogMassTestableEnsures.GetVerbosity() != PreviousVerbosity)
			{
				LogMassTestableEnsures.SetVerbosity(PreviousVerbosity);
			}
		}

		/** @return the number of stale handles reported since the last call. */
		int32 TakeNumReported()
		{
			const int32 NumTaken = NumReported;
			NumReported = 0;
			return NumTaken;
		}

	private:
		TOptional<FWarnFilterScope> Filter;
		/** The thread the capture was made on, the only one whose warnings it counts and keeps out of the log output. */
		const uint32 ThreadId;
		int32 NumReported = 0;
		const ELogVerbosity::Type PreviousVerbosity;
	};

	FStaleHandleReportCapture StaleReportCapture;
#endif // UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
	const TSharedRef<FMassEntityManager> EntityManager;
	const UScriptStruct* TagTypes[NumTags];
	/** The archetype of each set of tags, indexed by the set as a mask of tag indices. */
	FMassArchetypeHandle Archetypes[NumArchetypes];
	/** Matches every archetype of the driver. */
	FMassEntityQuery Query;
	FMassArchetypeEntityCollection HeldCollections[NumHeldCollections];
	UE::Mass::FEntityCollection EntityCollections[NumEntityCollections];
	FEntityCollectionModel Models[NumModels];
	FRandomStream RandomStream;
	/** The entities that are not destroyed, for picking by index. */
	TArray<FMassEntityHandle> LiveHandles;
	/** Handles of some of the destroyed entities, for picking by index. */
	TArray<FMassEntityHandle> DestroyedHandles;
	/** Per held collection, whether the reference rules had it up to date when the step started. */
	bool bHeldWereUpToDate[NumHeldCollections] = {};
	/** What was done to each archetype before the step started. */
	FArchetypeHistory HistoriesBeforeStep[NumArchetypes];
	FEntityCollectionCoverage Coverage;
	FEntityCollectionRunResult Result;
	const TCHAR* StepName = TEXT("the start");
	const int32 Seed = 0;
	int32 StepIndex = 0;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::EntityCollectionModel

#undef UE_MASS_ENTITY_COLLECTION_MODEL_REPLACES_STALE_HANDLES
#undef UE_MASS_ENTITY_COLLECTION_MODEL_COUNTS_STALE_REPORTS
