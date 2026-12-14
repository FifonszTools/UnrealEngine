// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Algo/Reverse.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityManager.h"
#include "MassArchetypeData.h"
#include "MassLogging.h"
#include "Math/RandomStream.h"
#include "StructUtils/StructArrayView.h"

//-----------------------------------------------------------------------------
// Model-based test of entity collections with a payload: of the per archetype collections
// FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload groups entity handles into,
// and of the payload arrays it rearranges so that each collection has a slice of them.
// FPayloadCollectionModel states which entities there are, the archetype of each and the payload last applied to it.
// FPayloadCollectionDriver applies a seeded random sequence of entity creation, destruction, reservation and moves between
// archetypes to an entity manager of its own and to the model, groups handle lists of many shapes,
// hands some of the grouped collections to FMassEntityManager::BatchAddFragmentInstancesForEntities,
// and reports the first grouping or entity that disagrees with the model.
// The model always follows the reference rules, and it is all the driver goes by, so every variant generates the sequence Reference does.
// A variant only changes what the model expects of a grouping or of its application.
// The model is given where each archetype keeps its entities, read from the archetype's index of them, and the capacity of its chunks.
// It takes nothing else from the entity manager.
//
// The rules the model states, for the handles and the payload arrays one call is given:
// - a handle names an entity when an entity that was created or reserved, and not destroyed or released since, has that handle;
//   every other handle is dropped: one that is not set, and one of a destroyed entity or of a released reservation,
//   whether or not another entity reuses its index
// - there is one collection per archetype of a named entity,
//   and one without an archetype for the named entities that are reserved and not built;
//   the collections are in the reverse of the order their first handles are in
// - a collection covers each of its entities once, however many handles name it
// - the ranges of a collection are the longest runs of entities at consecutive places of one chunk, sorted by chunk and place;
//   an entity without an archetype has the index of its handle for a place, in one chunk without an end
// - the collections are appended to the ones the call is given
// - every payload array is rearranged the same way, and holds every element it was given once:
//   the slice of the first collection starts each array, the slice of each next one follows,
//   and the elements given along with dropped handles and with the handles of an entity that are not used come after all slices
// - the slice of a collection has one element per covered entity, in the order of the ranges,
//   and it is the element given at the place of a handle that names the entity, the same place in every array;
//   which of several such places is not stated: the model takes the one the slice holds, as long as it is one of them
// - applying the collections builds the reserved entities among them into the archetype of the payload's fragments alone,
//   gives every covered entity the elements of its place in the slice, and changes no other entity
//
// Not covered: handle lists that name an entity twice, or hold two handles that are dropped, declared free of duplicates,
// the warning logged per dropped handle, payloads of one array or of sparse fragments, shared fragments and tags added along,
// observers, a call given collections it then appends to that are used afterwards, collections applied after the entities changed,
// collections applied to entities whose archetype lacks a fragment of the payload, which moves them to another archetype,
// a slice that reaches past the end of its payload array, which a check of the array view stops before the comparison.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::PayloadCollectionModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 2500;
constexpr int32 MinGroupedEntitiesPerSeed = 20000;
constexpr int32 NumTags = 2;
/** One archetype per set of tags: bit N of an archetype's index says whether it has tag N. */
constexpr int32 NumArchetypes = 1 << NumTags;
/** The group of the entities that are reserved and not built, which have no archetype. */
constexpr int32 ArchetypeLess = NumArchetypes;
/** The archetype a reserved entity is built into when a payload is applied to it: the one without tags. */
constexpr int32 ArchetypeOfPayloadAlone = 0;
/**
 * The chunk memory of each archetype, the smallest an archetype can have and twice that,
 * so that a few dozen entities take several chunks and the archetypes differ in how many entities a chunk holds.
 */
constexpr int32 ChunkMemorySizes[NumArchetypes] = { 1024, 1024, 2048, 2048 };
/**
 * The payload arrays a call is given: one of FTestFragment_Int, one of FTestFragment_Large and one of FTestFragment_EntityHandle.
 * The element each array is given at a place of the handle list holds a token no other place has, so that every element tells where it was given.
 */
constexpr int32 NumPayloadArrays = 3;
/** The serial number of the handle an element of FTestFragment_EntityHandle holds; the index of that handle is the token. */
constexpr int32 SerialNumberOfHandleElements = 0x5EED;
/** What the bytes of an element of FTestFragment_Large that follow the token are made of: these times the token and the place of the byte. */
constexpr int32 LargeByteTokenFactor = 7;
constexpr int32 LargeBytePlaceFactor = 13;
static_assert(sizeof(FTestFragment_Int) != sizeof(FTestFragment_Large) && sizeof(FTestFragment_Int) != sizeof(FTestFragment_EntityHandle)
	&& sizeof(FTestFragment_Large) != sizeof(FTestFragment_EntityHandle), "The payload arrays differ in the size of their elements.");
/**
 * A creation step creates entities below this many built entities only.
 * A batch started below it can end above it.
 */
constexpr int32 MaxBuiltEntities = 160;
constexpr int32 MaxReservedEntities = 12;
constexpr int32 MaxCreatedPerStep = 16;
constexpr int32 MaxDestroyedPerStep = 10;
constexpr int32 MaxMovedPerStep = 8;
constexpr int32 MaxReservedPerStep = 4;
/** The number of handles of destroyed entities the driver keeps to pick from. */
constexpr int32 MaxDestroyedHandles = 64;
/** The most entities a handle list is made of, before handles are repeated and handles to drop are added. */
constexpr int32 MaxEntitiesPerList = 40;
/**
 * Handle lists up to this long are sorted by another part of the engine's sort than longer ones.
 * The driver has to group lists on both sides of it.
 */
constexpr int32 MaxHandlesOfShortList = 8;

/** The end of the range every roll is in: a share is a chance in percent. */
constexpr int32 RollEnd = 100;
/**
 * Folding the handles of one entity moves the payload elements of all but one of them to the end of each array through a buffer.
 * Up to this many elements of FTestFragment_Int, the array the driver gives first, fit the inline part of the buffer, which is of 16 bytes.
 * More do not, and the buffer stays out of line for the arrays that follow.
 * The driver has to name an entity often enough for both.
 */
constexpr int32 MaxElementsMovedInline = 4;
static_assert(sizeof(FTestFragment_Int) * MaxElementsMovedInline == 16 && sizeof(FTestFragment_Large) > 16
	, "The elements of the first payload array fit the inline part of the buffer up to the stated count, those of the second never do.");
/** A list repeats handles in up to this many runs, of up to MaxCopiesPerRun more handles of one entity each. */
constexpr int32 MaxRunsPerList = 4;
constexpr int32 MaxCopiesPerRun = 6;
static_assert(MaxCopiesPerRun > MaxElementsMovedInline, "A run can be of more handles than fit the inline part of the buffer.");
/** The most handles a list repeats at random places. */
constexpr int32 MaxScatteredCopies = 6;
/** The most handles a list repeats of the entity its last collection ends with. */
constexpr int32 MaxCopiesOfLastEntity = 2;
/** The most handles to drop a list is given at one of its ends, or in its middle. */
constexpr int32 MaxDroppedHandlesPerEnd = 2;
/** The most handles of a list that names no entity. */
constexpr int32 MaxHandlesWithoutLiveEntity = 10;

/**
 * A step rolls a number in [0, RollEnd) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range groups a handle list.
 * At MaxBuiltEntities or more a roll in the Create band destroys entities,
 * and at MaxReservedEntities or more a roll in the Reserve band releases one;
 * with nothing to destroy, move or release, a roll in that band creates entities.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 9;
constexpr int32 StepRollEndDestroy = 17;
constexpr int32 StepRollEndMove = 23;
constexpr int32 StepRollEndReserve = 30;
constexpr int32 StepRollEndRelease = 32;

/**
 * A handle list rolls a number in [0, RollEnd) for the entities it is made of; the rest of the range picks entities of any archetype in any order.
 * The InPlaceOrder and ReversePlaceOrder bands sort the picked entities by archetype and by their place in it.
 */
constexpr int32 ListRollEndEmpty = 4;
constexpr int32 ListRollEndSingle = 12;
constexpr int32 ListRollEndNoLiveEntity = 18;
constexpr int32 ListRollEndOneArchetype = 38;
constexpr int32 ListRollEndInPlaceOrder = 54;
constexpr int32 ListRollEndReversePlaceOrder = 66;

/**
 * A handle list whose duplicates are folded rolls a number in [0, RollEnd) for the handles it repeats;
 * the rest of the range repeats the handle of the entity the last collection ends with, and adds no handle to drop.
 */
constexpr int32 RepeatRollEndNone = 30;
constexpr int32 RepeatRollEndAdjacentRuns = 55;
constexpr int32 RepeatRollEndScattered = 85;

/** A handle to drop rolls a number in [0, RollEnd); the rest of the range gives a handle of a destroyed entity whose index is in use again. */
constexpr int32 DroppedRollEndUnset = 25;
constexpr int32 DroppedRollEndReleased = 45;
constexpr int32 DroppedRollEndDestroyed = 70;

/** The chance, in percent, that a call folds duplicates. */
constexpr int32 FoldDuplicatesShare = 70;
/** The chance, in percent, that the grouped collections are applied to the entities. */
constexpr int32 ApplyShare = 60;
/** The chance, in percent, that a call is given a collection to append to. */
constexpr int32 AppendShare = 25;
/** The chance, in percent, that a step creates, destroys or moves one entity and not a batch. */
constexpr int32 SingleEntityShare = 30;
/** The chance, in percent, that the one handle of a list names an entity. */
constexpr int32 SingleHandleNamesEntityShare = 60;
/** The chance, in percent, that a list of one handle that names an entity, grouped to fold duplicates, repeats the handle. */
constexpr int32 SingleEntityRepeatedShare = 40;
/** The chance, in percent, that a list of entities of one archetype is of the reserved ones, when there are some. */
constexpr int32 ReservedAloneShare = 20;
/** The chance, in percent, that a list sorted by place is of one archetype. */
constexpr int32 SortedOfOneArchetypeShare = 50;
/** The chance, in percent and per end, that handles to drop are put at the start, in the middle, or at the end of a list that folds duplicates. */
constexpr int32 DroppedHandlesShare = 30;
/** The chance, in percent, that a list declared free of duplicates is given its one handle to drop. */
constexpr int32 SingleDroppedHandleShare = 40;

/** What a handle is to the entity manager. */
enum class EHandleKind : uint8
{
	/** Of an entity that has an archetype. */
	Built,
	/** Of an entity that is reserved and not built. */
	Reserved,
	Unset,
	/** Of a released reservation, whether or not another entity uses its index. */
	Released,
	/** Of a destroyed entity whose index no entity uses. */
	Destroyed,
	/** Of a destroyed entity whose index another entity uses. */
	DestroyedIndexReused,
	MAX
};

/** A run of entities in one chunk, as the model states it. */
struct FModelRange
{
	int32 ChunkIndex = 0;
	/** The place in the chunk of the first entity. */
	int32 Start = 0;
	int32 Length = 0;

	bool operator==(const FModelRange& Other) const
	{
		return ChunkIndex == Other.ChunkIndex && Start == Other.Start && Length == Other.Length;
	}
};

/** Where an archetype keeps its entities: what the model is given, and all it takes from the entity manager. */
struct FArchetypeLayout
{
	int32 NumEntitiesPerChunk = 1;
	/** By the index of an entity's handle, the entity's position: its chunk times NumEntitiesPerChunk plus its place in the chunk. */
	TMap<int32, int32> Positions;
};

/** What the model says of one entity. */
struct FModelEntity
{
	/** The index of its archetype, or ArchetypeLess. */
	int32 Group = ArchetypeLess;
	/** The token of the payload elements last applied to it, or 0 for the values an entity is created with. */
	int32 Token = 0;

	bool operator==(const FModelEntity& Other) const
	{
		return Group == Other.Group && Token == Other.Token;
	}
};

/** One element of a collection's payload slice, as the model states it. */
struct FModelElement
{
	/** The entity the element is for. */
	FMassEntityHandle Entity;
	/** The places in the handle list the element may have been given at. */
	TArray<int32, TInlineAllocator<4>> InputPositions;
};

/** What the model says of one collection a grouping gives. */
struct FModelCollection
{
	/** The index of its archetype, or ArchetypeLess. */
	int32 Group = ArchetypeLess;
	TArray<FModelRange> Ranges;
	/** One per covered entity, in the order of Ranges. */
	TArray<FModelElement> Elements;
	/** Where its slice starts in every payload array. */
	int32 PayloadStart = 0;
};

/** What the model says one call gives. */
struct FModelGrouping
{
	TArray<FModelCollection> Collections;
	/** Whether each place of the slices is expected to hold the element of FTestFragment_Large given at that place of the handle list. */
	bool bLargePayloadInInputOrder = false;
	/** Like bLargePayloadInInputOrder, for the array of FTestFragment_EntityHandle. */
	bool bHandlePayloadInInputOrder = false;
	/**
	 * Whether the slice of an entity several handles name is expected to hold the element of FTestFragment_EntityHandle
	 * given at another of those handles than the element of FTestFragment_Int it holds.
	 */
	bool bHandlePayloadOfOtherHandle = false;

	int32 CountElements() const
	{
		int32 NumElements = 0;
		for (const FModelCollection& Collection : Collections)
		{
			NumElements += Collection.Elements.Num();
		}
		return NumElements;
	}
};

enum class EPayloadCollectionModelVariant : uint8
{
	Reference,
	/** Known-bad: a handle of a destroyed entity names the entity that uses its index now. */
	StaleHandlesNameEntities,
	/** Known-bad: a handle of a reserved entity is dropped. */
	ReservedEntitiesDropped,
	/** Known-bad: an entity is covered once per handle that names it. */
	FoldKeepsDuplicates,
	/** Known-bad: a range goes on into the next chunk when the entities at the end of one and the start of the next are both covered. */
	RangesCrossChunkEnds,
	/** Known-bad: every covered entity has a range of its own. */
	EveryEntityOwnRange,
	/** Known-bad: the collections are in the order their first handles are in. */
	CollectionsInFirstSeenOrder,
	/** Known-bad: every run of handles of one archetype in the list has a collection of its own. */
	CollectionPerHandleRun,
	/** Known-bad: the slice of every collection starts where the payload arrays start. */
	SlicesStartAtZero,
	/** Known-bad: the payload arrays are left as they were given. */
	PayloadInInputOrder,
	/** Known-bad: the array of FTestFragment_Large is left as it was given while the others are rearranged. */
	LargePayloadInInputOrder,
	/** Known-bad: the array of FTestFragment_EntityHandle is left as it was given while the others are rearranged. */
	HandlePayloadInInputOrder,
	/** Known-bad: of the handles that name one entity, the array of FTestFragment_EntityHandle keeps the element of another than the others do. */
	HandlePayloadOfOtherHandle,
	/** Known-bad: applying the collections leaves the reserved entities among them reserved. */
	ApplicationSkipsReservedEntities,
	MAX
};

struct FKnownBadVariant
{
	EPayloadCollectionModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch the comparison of what the variant gets wrong reports. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInCollections = TEXT("collections: expected ");
constexpr const TCHAR* MismatchInCoveredEntities = TEXT("covered entities: expected ");
constexpr const TCHAR* MismatchInSlices = TEXT("payload slices: expected ");
constexpr const TCHAR* MismatchInTokenElements = TEXT("token payload: expected ");
constexpr const TCHAR* MismatchInLargeElements = TEXT("large payload: expected ");
constexpr const TCHAR* MismatchInHandleElements = TEXT("handle payload: expected ");
constexpr const TCHAR* MismatchInRest = TEXT("payload rest: expected ");
constexpr const TCHAR* MismatchInKeptCollection = TEXT("kept collection: expected ");
constexpr const TCHAR* MismatchInReservedEntity = TEXT("reserved entity: expected ");
constexpr const TCHAR* MismatchInEntityState = TEXT("entity state: expected ");
constexpr const TCHAR* MismatchInLiveHandle = TEXT("live handle: expected ");
constexpr const TCHAR* MismatchInDeadHandle = TEXT("dead handle: expected ");
constexpr const TCHAR* MismatchInArchetypeIndex = TEXT("archetype index: expected ");
constexpr const TCHAR* MismatchInArchetypeSizes = TEXT("archetype sizes: expected ");
constexpr const TCHAR* MismatchInConfiguration = TEXT("configuration: expected ");
constexpr const TCHAR* MismatchInCollectionToAppendTo = TEXT("collection to append to: expected ");
constexpr const TCHAR* MismatchInReferenceRules = TEXT("reference rules: expected ");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EPayloadCollectionModelVariant::StaleHandlesNameEntities, TEXT("whose handles of destroyed entities name the entities that reuse their index")
		, MismatchInCollections },
	{ EPayloadCollectionModelVariant::ReservedEntitiesDropped, TEXT("dropping the handles of reserved entities"), MismatchInCollections },
	{ EPayloadCollectionModelVariant::FoldKeepsDuplicates, TEXT("covering an entity once per handle that names it"), MismatchInCollections },
	{ EPayloadCollectionModelVariant::RangesCrossChunkEnds, TEXT("whose ranges go on into the next chunk"), MismatchInCollections },
	{ EPayloadCollectionModelVariant::EveryEntityOwnRange, TEXT("giving every entity a range of its own"), MismatchInCollections },
	{ EPayloadCollectionModelVariant::CollectionsInFirstSeenOrder, TEXT("listing the collections in the order of their first handles")
		, MismatchInCollections },
	{ EPayloadCollectionModelVariant::CollectionPerHandleRun, TEXT("giving every run of handles of one archetype a collection")
		, MismatchInCollections },
	{ EPayloadCollectionModelVariant::SlicesStartAtZero, TEXT("whose slices all start where the payload starts"), MismatchInSlices },
	{ EPayloadCollectionModelVariant::PayloadInInputOrder, TEXT("leaving the payload arrays as they were given"), MismatchInTokenElements },
	{ EPayloadCollectionModelVariant::LargePayloadInInputOrder, TEXT("leaving the array of large elements as it was given")
		, MismatchInLargeElements },
	{ EPayloadCollectionModelVariant::HandlePayloadInInputOrder, TEXT("leaving the array of handles as it was given"), MismatchInHandleElements },
	{ EPayloadCollectionModelVariant::HandlePayloadOfOtherHandle
		, TEXT("whose array of handles keeps the element of another handle of an entity than the other arrays"), MismatchInHandleElements },
	{ EPayloadCollectionModelVariant::ApplicationSkipsReservedEntities, TEXT("whose applied collections leave reserved entities reserved")
		, MismatchInReservedEntity },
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
constexpr int32 NumKnownBadVariants = static_cast<int32>(EPayloadCollectionModelVariant::MAX) - 1;
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == NumKnownBadVariants && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

constexpr const TCHAR* MismatchLabels[] = { MismatchInCollections, MismatchInCoveredEntities, MismatchInSlices, MismatchInTokenElements
	, MismatchInLargeElements, MismatchInHandleElements, MismatchInRest, MismatchInKeptCollection, MismatchInReservedEntity, MismatchInEntityState
	, MismatchInLiveHandle, MismatchInDeadHandle, MismatchInArchetypeIndex, MismatchInArchetypeSizes, MismatchInConfiguration
	, MismatchInCollectionToAppendTo, MismatchInReferenceRules };
constexpr bool IsPartOf(const TCHAR* const Part, const TCHAR* const Whole)
{
	for (const TCHAR* Start = Whole; *Start != 0; ++Start)
	{
		int32 Length = 0;
		while (Part[Length] != 0 && Part[Length] == Start[Length])
		{
			++Length;
		}
		if (Part[Length] == 0)
		{
			return true;
		}
	}
	return false;
}
constexpr bool IsEveryMismatchLabelItsOwn()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(MismatchLabels); ++Index)
	{
		for (int32 OtherIndex = 0; OtherIndex < UE_ARRAY_COUNT(MismatchLabels); ++OtherIndex)
		{
			if (Index != OtherIndex && IsPartOf(MismatchLabels[Index], MismatchLabels[OtherIndex]))
			{
				return false;
			}
		}
	}
	return true;
}
static_assert(IsEveryMismatchLabelItsOwn(), "No mismatch of one comparison can be taken for that of another by its label.");

/** What the generated sequence exercised: every count is of cases in which the entity manager and the model agreed. */
struct FPayloadCollectionCoverage
{
	/**
	 * Per known-bad variant, indexed by the variant less one, the groupings and applications
	 * for which what the variant expects is reported as the mismatch named with it.
	 */
	int32 NumToldApart[NumKnownBadVariants] = {};
	int32 NumEmptyLists = 0;
	/** Lists of one handle that names an entity. */
	int32 NumSingleHandlesKept = 0;
	/** Lists of one handle that is dropped. */
	int32 NumSingleHandlesDropped = 0;
	/** Lists of several handles none of which names an entity. */
	int32 NumListsWithoutLiveEntity = 0;
	/** Lists that name several entities and give one collection: the entities are of one archetype, or all reserved. */
	int32 NumListsOfOneArchetype = 0;
	/** Lists that give several collections: of several archetypes, or of one archetype or more and of the reserved entities. */
	int32 NumListsOfSeveralArchetypes = 0;
	/** Lists that name reserved entities and no other. */
	int32 NumListsOfReservedAlone = 0;
	/** Lists that name reserved entities and entities of an archetype. */
	int32 NumListsOfReservedAndBuilt = 0;
	/**
	 * Lists that name no entity twice, three of one collection or more,
	 * the entities of each collection next to each other and in the order of their places.
	 * Indexed by whether the list gives several collections.
	 */
	int32 NumListsInPlaceOrder[2] = {};
	/** Like NumListsInPlaceOrder, for the reverse of the order of their places. */
	int32 NumListsInReversePlaceOrder[2] = {};
	/** Lists that come back to an archetype after a handle of an entity of another. */
	int32 NumListsReturningToArchetype = 0;
	/** Lists that hold a handle of each kind, along with a handle that names an entity. */
	int32 NumListsDropping[static_cast<int32>(EHandleKind::MAX)] = {};
	/** Lists that start with a dropped handle and name an entity later. */
	int32 NumListsDroppingAtStart = 0;
	/** Lists with a dropped handle between two handles that name entities. */
	int32 NumListsDroppingInMiddle = 0;
	/** Lists that end with a dropped handle and name an entity earlier. */
	int32 NumListsDroppingAtEnd = 0;
	/** Lists that name several entities, declared free of duplicates. */
	int32 NumListsDeclaredFreeOfDuplicates = 0;
	/** Lists that name several entities, none twice, with fewer than two dropped handles, grouped to fold duplicates. */
	int32 NumListsFoldedWithoutDuplicates = 0;
	/** Lists that name entities, none twice, and hold two dropped handles or more, grouped to fold duplicates. */
	int32 NumListsFoldedForDroppedHandlesAlone = 0;
	/** Lists in which two entities of one archetype or more are each named by handles that are next to each other. */
	int32 NumListsWithDuplicateRuns = 0;
	/** Lists in which an entity is named by handles that are not next to each other. */
	int32 NumListsWithScatteredDuplicates = 0;
	/** Lists that name an entity three times or more. */
	int32 NumListsNamingEntityThreeTimes = 0;
	/**
	 * Lists that name an entity twice to MaxElementsMovedInline + 1 times,
	 * with other handles after those of the entity or spare elements of an earlier entity moved to the end already.
	 */
	int32 NumListsMovingElementsInline = 0;
	/** Like NumListsMovingElementsInline, for an entity named more than MaxElementsMovedInline + 1 times. */
	int32 NumListsMovingElementsOutOfLine = 0;
	/** Lists of several handles that all name one entity. */
	int32 NumListsOfOneEntityAlone = 0;
	/** Lists that name a reserved entity more than once. */
	int32 NumListsNamingReservedEntityTwice = 0;
	/** Lists without a dropped handle in which the entity the last collection ends with is the only one named more than once. */
	int32 NumListsFoldingLastElementsAlone = 0;
	/** Lists that name an entity more than once and hold a dropped handle. */
	int32 NumListsFoldingBeforeDroppedHandles = 0;
	/** Lists of two to MaxHandlesOfShortList handles. */
	int32 NumShortLists = 0;
	/** Lists of more than MaxHandlesOfShortList handles. */
	int32 NumLongLists = 0;
	/** Collections without an archetype that have a range of several entities. */
	int32 NumRangesMergedWithoutArchetype = 0;
	/** Collections of an archetype that have several ranges, one of them of several entities. */
	int32 NumCollectionsOfSeveralRanges = 0;
	/** Collections with ranges in several chunks. */
	int32 NumCollectionsOfSeveralChunks = 0;
	/** Calls given a collection of an entity, with a payload, to append to, that add a collection. */
	int32 NumGroupingsAppended = 0;
	/** Applications of collections that cover an entity. */
	int32 NumApplications = 0;
	/** Applications that built a reserved entity. */
	int32 NumApplicationsBuildingReserved = 0;
	/** Applications of collections of an entity named more than once. */
	int32 NumApplicationsOfFoldedDuplicates = 0;
	/** Applications that left an entity no handle named as it was, in an archetype of an entity they gave a payload. */
	int32 NumApplicationsLeavingEntities = 0;
	int32 NumGroupedEntities = 0;
};

/** Which entities there are, what the model says of each, and what it says a call gives. */
struct FPayloadCollectionModel
{
	TMap<FMassEntityHandle, FModelEntity> Entities;
	/** The entity that uses each handle index. */
	TMap<int32, FMassEntityHandle> EntitiesByIndex;
	/** The handles of the reservations that were released. */
	TSet<FMassEntityHandle> ReleasedReservations;
	FArchetypeLayout Layouts[NumArchetypes];

	void OnEntityAdded(const FMassEntityHandle Handle, const int32 Group)
	{
		Entities.Add(Handle, { Group, 0 });
		EntitiesByIndex.Add(Handle.Index, Handle);
	}

	void OnEntityRemoved(const FMassEntityHandle Handle)
	{
		const FModelEntity* const Entity = Entities.Find(Handle);
		if (Entity != nullptr && Entity->Group == ArchetypeLess)
		{
			ReleasedReservations.Add(Handle);
		}
		Entities.Remove(Handle);
		EntitiesByIndex.Remove(Handle.Index);
	}

	void OnTagToggled(const FMassEntityHandle Handle, const int32 TagIndex)
	{
		Entities.FindChecked(Handle).Group ^= 1 << TagIndex;
	}

	EHandleKind Classify(const FMassEntityHandle Handle) const
	{
		if (!Handle.IsSet())
		{
			return EHandleKind::Unset;
		}
		if (const FModelEntity* Entity = Entities.Find(Handle))
		{
			return Entity->Group == ArchetypeLess ? EHandleKind::Reserved : EHandleKind::Built;
		}
		if (ReleasedReservations.Contains(Handle))
		{
			return EHandleKind::Released;
		}
		return EntitiesByIndex.Contains(Handle.Index) ? EHandleKind::DestroyedIndexReused : EHandleKind::Destroyed;
	}

	bool IsNamingEntity(const FMassEntityHandle Handle) const
	{
		return Entities.Contains(Handle);
	}

	/** @return the place of the entity among those of its archetype, or the index of its handle when it has none. */
	int32 GetPlace(const FMassEntityHandle Entity) const
	{
		const int32 Group = Entities.FindChecked(Entity).Group;
		return Group == ArchetypeLess ? Entity.Index : Layouts[Group].Positions.FindChecked(Entity.Index);
	}

	/** @return what a call given Handles gives, by the rules of Variant. */
	FModelGrouping Group(const EPayloadCollectionModelVariant Variant, const TConstArrayView<FMassEntityHandle> Handles) const
	{
		struct FDraft
		{
			int32 Group = ArchetypeLess;
			TArray<FModelElement> Elements;
		};
		TArray<FDraft> Drafts;
		for (int32 InputPosition = 0; InputPosition < Handles.Num(); ++InputPosition)
		{
			const TOptional<FMassEntityHandle> Entity = FindNamedEntity(Variant, Handles[InputPosition]);
			if (!Entity.IsSet())
			{
				continue;
			}
			const int32 GroupOfEntity = Entities.FindChecked(*Entity).Group;
			if (GroupOfEntity == ArchetypeLess && Variant == EPayloadCollectionModelVariant::ReservedEntitiesDropped)
			{
				continue;
			}

			FDraft* Draft = nullptr;
			if (Variant == EPayloadCollectionModelVariant::CollectionPerHandleRun)
			{
				Draft = (Drafts.Num() > 0 && Drafts.Last().Group == GroupOfEntity) ? &Drafts.Last() : nullptr;
			}
			else
			{
				Draft = Drafts.FindByPredicate([GroupOfEntity](const FDraft& Candidate) { return Candidate.Group == GroupOfEntity; });
			}
			if (Draft == nullptr)
			{
				Draft = &Drafts.AddDefaulted_GetRef();
				Draft->Group = GroupOfEntity;
			}

			FModelElement* Element = nullptr;
			if (Variant != EPayloadCollectionModelVariant::FoldKeepsDuplicates)
			{
				Element = Draft->Elements.FindByPredicate([&Entity](const FModelElement& Candidate) { return Candidate.Entity == *Entity; });
			}
			if (Element == nullptr)
			{
				Element = &Draft->Elements.AddDefaulted_GetRef();
				Element->Entity = *Entity;
			}
			Element->InputPositions.Add(InputPosition);
		}
		if (Variant != EPayloadCollectionModelVariant::CollectionsInFirstSeenOrder)
		{
			Algo::Reverse(Drafts);
		}

		FModelGrouping Grouping;
		Grouping.bLargePayloadInInputOrder = Variant == EPayloadCollectionModelVariant::LargePayloadInInputOrder;
		Grouping.bHandlePayloadInInputOrder = Variant == EPayloadCollectionModelVariant::HandlePayloadInInputOrder;
		Grouping.bHandlePayloadOfOtherHandle = Variant == EPayloadCollectionModelVariant::HandlePayloadOfOtherHandle;
		int32 NumEarlierElements = 0;
		for (FDraft& Draft : Drafts)
		{
			Draft.Elements.StableSort([this](const FModelElement& A, const FModelElement& B) { return GetPlace(A.Entity) < GetPlace(B.Entity); });

			FModelCollection& Collection = Grouping.Collections.AddDefaulted_GetRef();
			Collection.Group = Draft.Group;
			Collection.PayloadStart = Variant == EPayloadCollectionModelVariant::SlicesStartAtZero ? 0 : NumEarlierElements;

			int32 PreviousPlace = INDEX_NONE;
			int32 PreviousChunk = INDEX_NONE;
			for (const FModelElement& Element : Draft.Elements)
			{
				const int32 Place = GetPlace(Element.Entity);
				const int32 Chunk = Draft.Group == ArchetypeLess ? 0 : Place / Layouts[Draft.Group].NumEntitiesPerChunk;
				const bool bFollowsPrevious = Collection.Ranges.Num() > 0 && Place == PreviousPlace + 1;
				const bool bStaysInChunk = Chunk == PreviousChunk || Variant == EPayloadCollectionModelVariant::RangesCrossChunkEnds;
				if (bFollowsPrevious && bStaysInChunk && Variant != EPayloadCollectionModelVariant::EveryEntityOwnRange)
				{
					++Collection.Ranges.Last().Length;
				}
				else
				{
					const int32 PlaceInChunk = Draft.Group == ArchetypeLess ? Place : Place % Layouts[Draft.Group].NumEntitiesPerChunk;
					Collection.Ranges.Add({ Chunk, PlaceInChunk, 1 });
				}
				PreviousPlace = Place;
				PreviousChunk = Chunk;
			}

			if (Variant == EPayloadCollectionModelVariant::PayloadInInputOrder)
			{
				for (int32 ElementIndex = 0; ElementIndex < Draft.Elements.Num(); ++ElementIndex)
				{
					Draft.Elements[ElementIndex].InputPositions.Reset();
					Draft.Elements[ElementIndex].InputPositions.Add(NumEarlierElements + ElementIndex);
				}
			}
			NumEarlierElements += Draft.Elements.Num();
			Collection.Elements = MoveTemp(Draft.Elements);
		}
		return Grouping;
	}

	/**
	 * Applies the collections of a grouping by the reference rules.
	 * @param PayloadPositions By place in the payload arrays after the call, the place in the handle list the element there was given at.
	 * @param FirstToken The token of the elements given at the start of the handle list; each next place has the next token.
	 * @return the reserved entities the application built.
	 */
	TArray<FMassEntityHandle> Apply(const FModelGrouping& Grouping, const TConstArrayView<int32> PayloadPositions, const int32 FirstToken)
	{
		TArray<FMassEntityHandle> BuiltEntities;
		for (const FModelCollection& Collection : Grouping.Collections)
		{
			for (int32 ElementIndex = 0; ElementIndex < Collection.Elements.Num(); ++ElementIndex)
			{
				const FMassEntityHandle Handle = Collection.Elements[ElementIndex].Entity;
				FModelEntity& Entity = Entities.FindChecked(Handle);
				Entity.Token = FirstToken + PayloadPositions[Collection.PayloadStart + ElementIndex];
				if (Entity.Group == ArchetypeLess)
				{
					Entity.Group = ArchetypeOfPayloadAlone;
					BuiltEntities.Add(Handle);
				}
			}
		}
		return BuiltEntities;
	}

	/**
	 * @param EntitiesBuiltLast The reserved entities the last application built.
	 * @return what every entity is expected to be, by the rules of Variant.
	 */
	TMap<FMassEntityHandle, FModelEntity> ExpectEntities(const EPayloadCollectionModelVariant Variant
		, const TConstArrayView<FMassEntityHandle> EntitiesBuiltLast) const
	{
		TMap<FMassEntityHandle, FModelEntity> Expected = Entities;
		if (Variant == EPayloadCollectionModelVariant::ApplicationSkipsReservedEntities)
		{
			for (const FMassEntityHandle Handle : EntitiesBuiltLast)
			{
				Expected.Add(Handle, FModelEntity());
			}
		}
		return Expected;
	}

private:
	TOptional<FMassEntityHandle> FindNamedEntity(const EPayloadCollectionModelVariant Variant, const FMassEntityHandle Handle) const
	{
		if (Entities.Contains(Handle))
		{
			return Handle;
		}
		if (Variant == EPayloadCollectionModelVariant::StaleHandlesNameEntities && Handle.IsSet())
		{
			if (const FMassEntityHandle* EntityOfIndex = EntitiesByIndex.Find(Handle.Index))
			{
				return *EntityOfIndex;
			}
		}
		return TOptional<FMassEntityHandle>();
	}
};

/** What one collection the entity manager gave is, read from it. */
struct FObservedCollection
{
	/** The index of its archetype, ArchetypeLess when it has none, or INDEX_NONE for an archetype the driver did not create. */
	int32 Group = INDEX_NONE;
	TArray<FModelRange> Ranges;
	/**
	 * The handles it exports.
	 * Empty for a collection without an archetype, which cannot export any.
	 */
	TArray<FMassEntityHandle> ExportedHandles;
	/** The number of arrays its slice is of. */
	int32 NumSliceArrays = 0;
	bool bIsPayloadEmpty = true;
	/** Per payload array, where its slice starts in the array, or INDEX_NONE when it does not view the array. */
	int32 SliceStarts[NumPayloadArrays] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	int32 SliceCounts[NumPayloadArrays] = {};
};

/** What one call gave, read from the collections and the payload arrays. */
struct FObservedGrouping
{
	TArray<FObservedCollection> Collections;
	/**
	 * By place in the array of FTestFragment_Int after the call, the place in the handle list the element there was given at,
	 * or INDEX_NONE for an element that was not given.
	 */
	TArray<int32> TokenPositions;
	/** Like TokenPositions, for the array of FTestFragment_Large. */
	TArray<int32> LargePositions;
	/** Like TokenPositions, for the array of FTestFragment_EntityHandle. */
	TArray<int32> HandlePositions;
	/** Whether the collection the call was given to append to is still first, with the archetype, the ranges and the payload slice it had. */
	bool bKeptEarlierCollections = true;
};

/** What one entity is, read from the entity manager. */
struct FObservedEntity
{
	bool bIsValid = false;
	/** Whether the index of its archetype holds it: its fragments are read only when it does. */
	bool bIsInArchetypeIndex = true;
	/**
	 * Its group and token.
	 * The token is INDEX_NONE when its fragments are not all those of one token.
	 */
	FModelEntity State;
};

struct FPayloadCollectionRunResult
{
	/** Empty when the entity manager and its collections agreed with the model. */
	FString Mismatch;
	FPayloadCollectionCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FPayloadCollectionRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("has what every known-bad variant expects reported as the mismatch named with the variant")
		, [](const FPayloadCollectionRunResult& Result)
		{
			for (const int32 NumToldApart : Result.Coverage.NumToldApart)
			{
				if (NumToldApart == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("groups a list without handles")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumEmptyLists > 0; } },
	{ TEXT("groups a list of one handle that names an entity, and one of a handle that is dropped")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumSingleHandlesKept > 0 && Result.Coverage.NumSingleHandlesDropped > 0;
		} },
	{ TEXT("groups a list of several handles none of which names an entity")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsWithoutLiveEntity > 0; } },
	{ TEXT("groups lists of several entities into one collection, and into several")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsOfOneArchetype > 0 && Result.Coverage.NumListsOfSeveralArchetypes > 0;
		} },
	{ TEXT("groups a list of reserved entities alone, and one of reserved entities and entities of an archetype")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsOfReservedAlone > 0 && Result.Coverage.NumListsOfReservedAndBuilt > 0;
		} },
	{ TEXT("groups lists whose entities are in the order of their places in each collection, of one collection and of several")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsInPlaceOrder[0] > 0 && Result.Coverage.NumListsInPlaceOrder[1] > 0;
		} },
	{ TEXT("groups lists whose entities are in the reverse of the order of their places in each collection, of one collection and of several")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsInReversePlaceOrder[0] > 0 && Result.Coverage.NumListsInReversePlaceOrder[1] > 0;
		} },
	{ TEXT("groups a list that comes back to an archetype after a handle of another")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsReturningToArchetype > 0; } },
	{ TEXT("groups lists that name entities and hold a handle that is not set, one of a released reservation, one of a destroyed entity")
		TEXT(", and one whose index is in use again")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsDropping[static_cast<int32>(EHandleKind::Unset)] > 0
				&& Result.Coverage.NumListsDropping[static_cast<int32>(EHandleKind::Released)] > 0
				&& Result.Coverage.NumListsDropping[static_cast<int32>(EHandleKind::Destroyed)] > 0
				&& Result.Coverage.NumListsDropping[static_cast<int32>(EHandleKind::DestroyedIndexReused)] > 0;
		} },
	{ TEXT("groups lists with a dropped handle at the start, between handles that name entities, and at the end")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsDroppingAtStart > 0 && Result.Coverage.NumListsDroppingInMiddle > 0
				&& Result.Coverage.NumListsDroppingAtEnd > 0;
		} },
	{ TEXT("groups a list of several entities declared free of duplicates")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsDeclaredFreeOfDuplicates > 0; } },
	{ TEXT("folds duplicates in a list that names no entity twice, with fewer than two dropped handles, and with two or more")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsFoldedWithoutDuplicates > 0 && Result.Coverage.NumListsFoldedForDroppedHandlesAlone > 0;
		} },
	{ TEXT("groups a list with several runs of handles of one entity each, of one archetype")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsWithDuplicateRuns > 0; } },
	{ TEXT("groups a list that names an entity by handles apart from each other, and one that names an entity three times or more")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsWithScatteredDuplicates > 0 && Result.Coverage.NumListsNamingEntityThreeTimes > 0;
		} },
	{ TEXT("folds up to MaxElementsMovedInline spare handles of an entity whose elements are not the last of the payload, and more")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsMovingElementsInline > 0 && Result.Coverage.NumListsMovingElementsOutOfLine > 0;
		} },
	{ TEXT("groups a list of several handles of one entity alone, and one that names a reserved entity more than once")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumListsOfOneEntityAlone > 0 && Result.Coverage.NumListsNamingReservedEntityTwice > 0;
		} },
	{ TEXT("groups a list whose only duplicates are of the entity the last collection ends with, without dropped handles")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsFoldingLastElementsAlone > 0; } },
	{ TEXT("groups a list that names an entity more than once and holds a dropped handle")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumListsFoldingBeforeDroppedHandles > 0; } },
	{ TEXT("groups lists of up to MaxHandlesOfShortList handles, and longer ones")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumShortLists > 0 && Result.Coverage.NumLongLists > 0; } },
	{ TEXT("has a collection without an archetype get a range of several entities")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumRangesMergedWithoutArchetype > 0; } },
	{ TEXT("has a collection of an archetype get several ranges, one of several entities, and one get ranges in several chunks")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumCollectionsOfSeveralRanges > 0 && Result.Coverage.NumCollectionsOfSeveralChunks > 0;
		} },
	{ TEXT("groups a list into collections appended to one of an entity, with a payload, that the call is given")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumGroupingsAppended > 0; } },
	{ TEXT("applies collections, some that build a reserved entity, and some of an entity named more than once")
		, [](const FPayloadCollectionRunResult& Result)
		{
			return Result.Coverage.NumApplications > 0 && Result.Coverage.NumApplicationsBuildingReserved > 0
				&& Result.Coverage.NumApplicationsOfFoldedDuplicates > 0;
		} },
	{ TEXT("applies collections while an entity no handle named stays as it was in an archetype of an entity given a payload")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumApplicationsLeavingEntities > 0; } },
	{ TEXT("has its groupings cover MinGroupedEntitiesPerSeed entities")
		, [](const FPayloadCollectionRunResult& Result) { return Result.Coverage.NumGroupedEntities >= MinGroupedEntitiesPerSeed; } },
};

/** Applies one seeded operation sequence to an entity manager, to handle lists of its entities and to the model. */
struct FPayloadCollectionDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FPayloadCollectionDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EPayloadCollectionModelVariant InVariant)
		: EntityManager(MakeShared<FMassEntityManager>(ManagerOwner))
		, RandomStream(InSeed)
		, Variant(InVariant)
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

		PayloadFragments += FMassFragmentBitSet(FTestFragment_Int::StaticStruct());
		PayloadFragments += FMassFragmentBitSet(FTestFragment_Large::StaticStruct());
		PayloadFragments += FMassFragmentBitSet(FTestFragment_EntityHandle::StaticStruct());

		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			TArray<const UScriptStruct*, TInlineAllocator<NumPayloadArrays + NumTags>> Types;
			Types.Add(FTestFragment_Int::StaticStruct());
			Types.Add(FTestFragment_Large::StaticStruct());
			Types.Add(FTestFragment_EntityHandle::StaticStruct());
			for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
			{
				if ((ArchetypeIndex & (1 << TagIndex)) != 0)
				{
					Types.Add(TagTypes[TagIndex]);
				}
			}
			FMassArchetypeCreationParams CreationParams;
			CreationParams.ChunkMemorySize = ChunkMemorySizes[ArchetypeIndex];
			Archetypes[ArchetypeIndex] = EntityManager->CreateArchetype(Types, CreationParams);
		}
	}

	~FPayloadCollectionDriver()
	{
		EntityManager->Deinitialize();
	}

	FPayloadCollectionRunResult Run()
	{
		ReadLayouts();
		CompareChunkCapacities();
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && !HasFailed(); ++StepIndex)
		{
			Step();
		}
		Result.Coverage = Coverage;
		return Result;
	}

private:
	/** The handles one call is given, and what is done with what it gives. */
	struct FGroupingInput
	{
		TArray<FMassEntityHandle> Handles;
		bool bFoldDuplicates = false;
		bool bApply = false;
		/** Whether the call is given a collection to append to. */
		bool bAppend = false;
	};

	/** The payload arrays one call is given. */
	struct FPayloadArrays
	{
		TArray<FTestFragment_Int> Tokens;
		TArray<FTestFragment_Large> Larges;
		TArray<FTestFragment_EntityHandle> Handles;
	};

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, RollEnd - 1) < Percent;
	}

	/** @return the elements of FTestFragment_Large that go with a token: the token, then bytes that depend on it and on their place. */
	static FTestFragment_Large MakeLarge(const int32 Token)
	{
		FTestFragment_Large Large;
		for (int32 ByteIndex = 0; ByteIndex < UE_ARRAY_COUNT(Large.Value); ++ByteIndex)
		{
			Large.Value[ByteIndex] = ByteIndex < static_cast<int32>(sizeof(int32))
				? static_cast<uint8>(static_cast<uint32>(Token) >> (8 * ByteIndex))
				: static_cast<uint8>(Token * LargeByteTokenFactor + ByteIndex * LargeBytePlaceFactor);
		}
		return Large;
	}

	/** @return the token Large was made for, 0 for the value an entity is created with, or INDEX_NONE for any other value. */
	static int32 ReadTokenOfLarge(const FTestFragment_Large& Large)
	{
		uint32 Token = 0;
		for (int32 ByteIndex = 0; ByteIndex < static_cast<int32>(sizeof(int32)); ++ByteIndex)
		{
			Token |= static_cast<uint32>(Large.Value[ByteIndex]) << (8 * ByteIndex);
		}
		const FTestFragment_Large Expected = Token == 0 ? FTestFragment_Large() : MakeLarge(static_cast<int32>(Token));
		return FMemory::Memcmp(Large.Value, Expected.Value, sizeof(Large.Value)) == 0 ? static_cast<int32>(Token) : INDEX_NONE;
	}

	static FTestFragment_EntityHandle MakeHandleElement(const int32 Token)
	{
		return FTestFragment_EntityHandle(FMassEntityHandle(Token, SerialNumberOfHandleElements));
	}

	/** @return the token Element was made for, 0 for the value an entity is created with, or INDEX_NONE for any other value. */
	static int32 ReadTokenOfHandleElement(const FTestFragment_EntityHandle& Element)
	{
		if (Element.Value == FMassEntityHandle())
		{
			return 0;
		}
		return Element.Value.SerialNumber == SerialNumberOfHandleElements ? Element.Value.Index : INDEX_NONE;
	}

	int32 FindArchetypeIndex(const FMassArchetypeHandle& Handle) const
	{
		if (!Handle.IsValid())
		{
			return ArchetypeLess;
		}
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			if (Archetypes[ArchetypeIndex] == Handle)
			{
				return ArchetypeIndex;
			}
		}
		return INDEX_NONE;
	}

	static FString DescribeGroup(const int32 Group)
	{
		return Group == ArchetypeLess ? FString(TEXT("none")) : FString::FromInt(Group);
	}

	static FString DescribeCollection(const int32 Group, const TConstArrayView<FModelRange> Ranges)
	{
		FString Description = DescribeGroup(Group) + TEXT("{");
		for (const FModelRange& Range : Ranges)
		{
			Description += FString::Printf(TEXT("%s%d:%d+%d"), Description.EndsWith(TEXT("{")) ? TEXT("") : TEXT(" "), Range.ChunkIndex, Range.Start
				, Range.Length);
		}
		return Description + TEXT("}");
	}

	FString DescribeInput(const FGroupingInput& Input) const
	{
		static constexpr const TCHAR* KindNames[] = { TEXT("built"), TEXT("reserved"), TEXT("unset"), TEXT("released"), TEXT("destroyed")
			, TEXT("reused") };
		static_assert(UE_ARRAY_COUNT(KindNames) == static_cast<int32>(EHandleKind::MAX), "Every kind of handle has a name.");
		FString Description = Input.bFoldDuplicates ? TEXT("folding duplicates, handles") : TEXT("declared free of duplicates, handles");
		for (const FMassEntityHandle Handle : Input.Handles)
		{
			Description += FString::Printf(TEXT(" %d/%d:%s"), Handle.Index, Handle.SerialNumber
				, KindNames[static_cast<int32>(Model.Classify(Handle))]);
		}
		return Description;
	}

	static FString DescribeEntity(const FModelEntity& Entity)
	{
		return Entity.Group == ArchetypeLess ? FString(TEXT("reserved"))
			: FString::Printf(TEXT("in archetype %d with the payload of token %d"), Entity.Group, Entity.Token);
	}

	/** Gives the model where each archetype keeps its entities now. */
	void ReadLayouts()
	{
		const FMassArchetypeData* ArchetypeData[NumArchetypes];
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			ArchetypeData[ArchetypeIndex] = &FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[ArchetypeIndex]);
			Model.Layouts[ArchetypeIndex].NumEntitiesPerChunk = ArchetypeData[ArchetypeIndex]->GetNumEntitiesPerChunk();
			Model.Layouts[ArchetypeIndex].Positions.Reset();
		}
		for (const FMassEntityHandle Handle : BuiltHandles)
		{
			const int32 ArchetypeIndex = Model.Entities.FindChecked(Handle).Group;
			const int32* Position = ArchetypeData[ArchetypeIndex]->GetInternalIndexForEntity(Handle.Index);
			checkf(Position != nullptr, TEXT("The comparison of the entities that ended the last step found each in the index of its archetype."));
			Model.Layouts[ArchetypeIndex].Positions.Add(Handle.Index, *Position);
		}
	}

	/** Reports chunk capacities with which the sequence cannot tell an archetype's chunks from another's. */
	void CompareChunkCapacities()
	{
		const int32 SmallCapacity = Model.Layouts[0].NumEntitiesPerChunk;
		const int32 LargeCapacity = Model.Layouts[NumArchetypes - 1].NumEntitiesPerChunk;
		if (SmallCapacity < 2 || SmallCapacity >= LargeCapacity || SmallCapacity * 3 > MaxBuiltEntities)
		{
			Fail(FString::Printf(TEXT("%sarchetypes of several chunks that differ, got chunks of %d and of %d entities"), MismatchInConfiguration
				, SmallCapacity, LargeCapacity));
		}
	}

	/** @return what every entity of the model, and every handle of a destroyed entity the driver kept, is to the entity manager. */
	TMap<FMassEntityHandle, FObservedEntity> ObserveEntities() const
	{
		TMap<FMassEntityHandle, FObservedEntity> Observed;
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Model.Entities)
		{
			const FMassEntityHandle Handle = Pair.Key;
			FObservedEntity& Entity = Observed.Add(Handle);
			Entity.bIsValid = EntityManager->IsEntityValid(Handle);
			if (!Entity.bIsValid || !EntityManager->IsEntityBuilt(Handle))
			{
				continue;
			}
			Entity.State.Group = FindArchetypeIndex(EntityManager->GetArchetypeForEntity(Handle));
			if (Entity.State.Group == INDEX_NONE || Entity.State.Group == ArchetypeLess)
			{
				continue;
			}
			Entity.bIsInArchetypeIndex = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[Entity.State.Group])
				.GetInternalIndexForEntity(Handle.Index) != nullptr;
			if (!Entity.bIsInArchetypeIndex)
			{
				continue;
			}
			const int32 Token = EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value;
			const int32 TokenOfLarge = ReadTokenOfLarge(EntityManager->GetFragmentDataChecked<FTestFragment_Large>(Handle));
			const int32 TokenOfHandle = ReadTokenOfHandleElement(EntityManager->GetFragmentDataChecked<FTestFragment_EntityHandle>(Handle));
			const bool bIsOfOneToken = Token == TokenOfLarge && Token == TokenOfHandle;
			Entity.State.Token = bIsOfOneToken ? Token : INDEX_NONE;
		}
		for (const FMassEntityHandle Handle : DestroyedHandles)
		{
			Observed.Add(Handle).bIsValid = EntityManager->IsEntityValid(Handle);
		}
		return Observed;
	}

	/** @return the first entity that is not what Expected says, described, or an empty string. */
	FString FindEntityMismatch(const TMap<FMassEntityHandle, FModelEntity>& Expected, const TMap<FMassEntityHandle, FObservedEntity>& Observed) const
	{
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FObservedEntity& Entity = Observed.FindChecked(Pair.Key);
			if (!Entity.bIsValid)
			{
				return FString::Printf(TEXT("%s%s to name an entity, it does not"), MismatchInLiveHandle, *Pair.Key.DebugGetDescription());
			}
			if (!Entity.bIsInArchetypeIndex)
			{
				return FString::Printf(TEXT("%s%s in the index of archetype %d, which it is of, the index does not hold it"), MismatchInArchetypeIndex
					, *Pair.Key.DebugGetDescription(), Entity.State.Group);
			}
			if (!(Entity.State == Pair.Value))
			{
				return FString::Printf(TEXT("%s%s %s, it is %s"), Pair.Value.Group == ArchetypeLess ? MismatchInReservedEntity : MismatchInEntityState
					, *Pair.Key.DebugGetDescription(), *DescribeEntity(Pair.Value), *DescribeEntity(Entity.State));
			}
		}
		for (const FMassEntityHandle Handle : DestroyedHandles)
		{
			if (Observed.FindChecked(Handle).bIsValid)
			{
				return FString::Printf(TEXT("%s%s to name no entity, it does"), MismatchInDeadHandle, *Handle.DebugGetDescription());
			}
		}
		return FString();
	}

	/** Compares every entity, and the number of entities of every archetype, with the model. */
	void CompareEntities()
	{
		const FString Mismatch = FindEntityMismatch(Model.ExpectEntities(Variant, EntitiesBuiltLast), ObserveEntities());
		if (!Mismatch.IsEmpty())
		{
			Fail(Mismatch);
			return;
		}

		int32 NumEntitiesOfArchetypes[NumArchetypes] = {};
		for (const FMassEntityHandle Handle : BuiltHandles)
		{
			++NumEntitiesOfArchetypes[Model.Entities.FindChecked(Handle).Group];
		}
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < NumArchetypes; ++ArchetypeIndex)
		{
			const int32 NumEntities = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Archetypes[ArchetypeIndex]).GetNumEntities();
			if (NumEntities != NumEntitiesOfArchetypes[ArchetypeIndex])
			{
				Fail(FString::Printf(TEXT("%s%d entities in archetype %d, it holds %d"), MismatchInArchetypeSizes
					, NumEntitiesOfArchetypes[ArchetypeIndex], ArchetypeIndex, NumEntities));
				return;
			}
		}
	}

	void RememberDestroyed(const FMassEntityHandle Handle)
	{
		if (DestroyedHandles.Num() >= MaxDestroyedHandles)
		{
			DestroyedHandles.RemoveAtSwap(RandomStream.RandRange(0, DestroyedHandles.Num() - 1));
		}
		DestroyedHandles.Add(Handle);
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
			EntityManager->BatchCreateEntities(Archetypes[ArchetypeIndex], RandomStream.RandRange(2, MaxCreatedPerStep), NewHandles);
		}
		for (const FMassEntityHandle Handle : NewHandles)
		{
			// an entity the entity manager gives twice is reported by the comparison of the entities
			if (!Model.IsNamingEntity(Handle))
			{
				BuiltHandles.Add(Handle);
			}
			Model.OnEntityAdded(Handle, ArchetypeIndex);
		}
	}

	void DestroyEntities()
	{
		StepName = TEXT("a destruction");
		const int32 Count = Roll(SingleEntityShare) ? 1 : RandomStream.RandRange(2, MaxDestroyedPerStep);
		TArray<FMassEntityHandle> Handles;
		for (int32 PickIndex = 0; PickIndex < Count && BuiltHandles.Num() > 0; ++PickIndex)
		{
			const int32 HandleIndex = RandomStream.RandRange(0, BuiltHandles.Num() - 1);
			Handles.Add(BuiltHandles[HandleIndex]);
			BuiltHandles.RemoveAtSwap(HandleIndex);
		}
		if (Handles.Num() == 1)
		{
			EntityManager->DestroyEntity(Handles[0]);
		}
		else
		{
			EntityManager->BatchDestroyEntities(Handles);
		}
		for (const FMassEntityHandle Handle : Handles)
		{
			Model.OnEntityRemoved(Handle);
			RememberDestroyed(Handle);
		}
	}

	void MoveEntities()
	{
		StepName = TEXT("a move");
		const int32 Count = Roll(SingleEntityShare) ? 1 : RandomStream.RandRange(2, MaxMovedPerStep);
		for (int32 PickIndex = 0; PickIndex < Count; ++PickIndex)
		{
			const FMassEntityHandle Handle = BuiltHandles[RandomStream.RandRange(0, BuiltHandles.Num() - 1)];
			const int32 TagIndex = RandomStream.RandRange(0, NumTags - 1);
			if ((Model.Entities.FindChecked(Handle).Group & (1 << TagIndex)) != 0)
			{
				EntityManager->RemoveTagFromEntity(Handle, TagTypes[TagIndex]);
			}
			else
			{
				EntityManager->AddTagToEntity(Handle, TagTypes[TagIndex]);
			}
			Model.OnTagToggled(Handle, TagIndex);
		}
	}

	void ReserveEntities()
	{
		StepName = TEXT("a reservation");
		const int32 Count = RandomStream.RandRange(1, MaxReservedPerStep);
		for (int32 ReservationIndex = 0; ReservationIndex < Count; ++ReservationIndex)
		{
			const FMassEntityHandle Handle = EntityManager->ReserveEntity();
			if (!Model.IsNamingEntity(Handle))
			{
				ReservedHandles.Add(Handle);
			}
			Model.OnEntityAdded(Handle, ArchetypeLess);
		}
	}

	void ReleaseReservation()
	{
		StepName = TEXT("a release");
		const int32 HandleIndex = RandomStream.RandRange(0, ReservedHandles.Num() - 1);
		const FMassEntityHandle Handle = ReservedHandles[HandleIndex];
		ReservedHandles.RemoveAtSwap(HandleIndex);
		EntityManager->ReleaseReservedEntity(Handle);
		Model.OnEntityRemoved(Handle);
		RememberDestroyed(Handle);
	}

	/** @return up to Count entities of Group, or of any group when Group is INDEX_NONE, none twice, in a random order. */
	TArray<FMassEntityHandle> PickEntities(const int32 Group, const int32 Count)
	{
		TArray<FMassEntityHandle> Candidates;
		if (Group == INDEX_NONE || Group == ArchetypeLess)
		{
			Candidates.Append(ReservedHandles);
		}
		for (const FMassEntityHandle Handle : BuiltHandles)
		{
			if (Group == INDEX_NONE || Model.Entities.FindChecked(Handle).Group == Group)
			{
				Candidates.Add(Handle);
			}
		}
		const int32 NumPicked = FMath::Min(Count, Candidates.Num());
		for (int32 PickIndex = 0; PickIndex < NumPicked; ++PickIndex)
		{
			Candidates.Swap(PickIndex, RandomStream.RandRange(PickIndex, Candidates.Num() - 1));
		}
		Candidates.SetNum(NumPicked);
		return Candidates;
	}

	/** @return a group that has entities, picked at random, or INDEX_NONE when there is no entity. */
	int32 PickGroupWithEntities()
	{
		int32 NumEntitiesOfGroups[NumArchetypes + 1] = {};
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Model.Entities)
		{
			++NumEntitiesOfGroups[Pair.Value.Group];
		}
		const int32 FirstGroup = RandomStream.RandRange(0, NumArchetypes - 1);
		if (NumEntitiesOfGroups[ArchetypeLess] > 0 && Roll(ReservedAloneShare))
		{
			return ArchetypeLess;
		}
		for (int32 Offset = 0; Offset <= NumArchetypes; ++Offset)
		{
			const int32 Group = (FirstGroup + Offset) % (NumArchetypes + 1);
			if (NumEntitiesOfGroups[Group] > 0)
			{
				return Group;
			}
		}
		return INDEX_NONE;
	}

	/** @return a handle that names no entity. */
	FMassEntityHandle PickDroppedHandle()
	{
		const int32 KindRoll = RandomStream.RandRange(0, RollEnd - 1);
		if (KindRoll < DroppedRollEndUnset || DestroyedHandles.Num() == 0)
		{
			return FMassEntityHandle();
		}
		const EHandleKind WantedKind = KindRoll < DroppedRollEndReleased ? EHandleKind::Released
			: (KindRoll < DroppedRollEndDestroyed ? EHandleKind::Destroyed : EHandleKind::DestroyedIndexReused);
		const int32 FirstIndex = RandomStream.RandRange(0, DestroyedHandles.Num() - 1);
		for (int32 Offset = 0; Offset < DestroyedHandles.Num(); ++Offset)
		{
			const FMassEntityHandle Handle = DestroyedHandles[(FirstIndex + Offset) % DestroyedHandles.Num()];
			if (Model.Classify(Handle) == WantedKind)
			{
				return Handle;
			}
		}
		return DestroyedHandles[FirstIndex];
	}

	void SortByGroupAndPlace(TArray<FMassEntityHandle>& Handles) const
	{
		Handles.Sort([this](const FMassEntityHandle A, const FMassEntityHandle B)
			{
				const int32 GroupOfA = Model.Entities.FindChecked(A).Group;
				const int32 GroupOfB = Model.Entities.FindChecked(B).Group;
				return GroupOfA != GroupOfB ? GroupOfA < GroupOfB : Model.GetPlace(A) < Model.GetPlace(B);
			});
	}

	/** Which handles of a list are repeated. */
	enum class ERepeatedHandles : uint8
	{
		None,
		/** Handles of entities of one archetype, each repeated next to itself. */
		AdjacentRuns,
		/** Handles of any entity, repeated at any place. */
		Scattered,
		/** The handle of the entity the last collection ends with. */
		OfLastEntity
	};

	/**
	 * Repeats handles of Handles, which name an entity each and none twice.
	 * @return which handles it repeated.
	 */
	ERepeatedHandles RepeatHandles(TArray<FMassEntityHandle>& Handles)
	{
		const int32 RepeatRoll = RandomStream.RandRange(0, RollEnd - 1);
		if (RepeatRoll < RepeatRollEndNone)
		{
			return ERepeatedHandles::None;
		}
		if (RepeatRoll < RepeatRollEndAdjacentRuns)
		{
			// runs of handles of one entity each, of the entities of one archetype where the list has several
			const int32 GroupOfRuns = Model.Entities.FindChecked(Handles[RandomStream.RandRange(0, Handles.Num() - 1)]).Group;
			const TArray<FMassEntityHandle> Candidates = Handles.FilterByPredicate([this, GroupOfRuns](const FMassEntityHandle Handle)
				{
					return Model.Entities.FindChecked(Handle).Group == GroupOfRuns;
				});
			const int32 NumRuns = RandomStream.RandRange(2, MaxRunsPerList);
			for (int32 RunIndex = 0; RunIndex < NumRuns; ++RunIndex)
			{
				const FMassEntityHandle Repeated = Candidates[RandomStream.RandRange(0, Candidates.Num() - 1)];
				const int32 NumCopies = RandomStream.RandRange(1, MaxCopiesPerRun);
				const int32 InsertAt = Handles.IndexOfByKey(Repeated) + 1;
				for (int32 CopyIndex = 0; CopyIndex < NumCopies; ++CopyIndex)
				{
					Handles.Insert(Repeated, InsertAt);
				}
			}
			return ERepeatedHandles::AdjacentRuns;
		}
		if (RepeatRoll < RepeatRollEndScattered)
		{
			const int32 NumCopies = RandomStream.RandRange(1, MaxScatteredCopies);
			for (int32 CopyIndex = 0; CopyIndex < NumCopies; ++CopyIndex)
			{
				const FMassEntityHandle Repeated = Handles[RandomStream.RandRange(0, Handles.Num() - 1)];
				Handles.Insert(Repeated, RandomStream.RandRange(0, Handles.Num()));
			}
			return ERepeatedHandles::Scattered;
		}

		// the entity the last collection ends with: the one at the last place among those of the archetype of the first handle
		const int32 GroupOfFirst = Model.Entities.FindChecked(Handles[0]).Group;
		FMassEntityHandle Last = Handles[0];
		for (const FMassEntityHandle Handle : Handles)
		{
			if (Model.Entities.FindChecked(Handle).Group == GroupOfFirst && Model.GetPlace(Handle) > Model.GetPlace(Last))
			{
				Last = Handle;
			}
		}
		const int32 NumCopies = RandomStream.RandRange(1, MaxCopiesOfLastEntity);
		for (int32 CopyIndex = 0; CopyIndex < NumCopies; ++CopyIndex)
		{
			Handles.Insert(Last, RandomStream.RandRange(1, Handles.Num()));
		}
		return ERepeatedHandles::OfLastEntity;
	}

	void AddDroppedHandles(FGroupingInput& Input)
	{
		enum class EEnd : uint8
		{
			Start,
			Middle,
			End,
			MAX
		};
		const auto AddAt = [this, &Input](const EEnd End)
			{
				const FMassEntityHandle Handle = PickDroppedHandle();
				if (End == EEnd::Start)
				{
					Input.Handles.Insert(Handle, 0);
				}
				else if (End == EEnd::End || Input.Handles.Num() < 2)
				{
					Input.Handles.Add(Handle);
				}
				else
				{
					Input.Handles.Insert(Handle, RandomStream.RandRange(1, Input.Handles.Num() - 1));
				}
			};

		if (!Input.bFoldDuplicates)
		{
			// the call takes two dropped handles for duplicates of each other,
			// and where DO_ENSURE is set an ensure reports duplicates in a list declared free of them
			if (Roll(SingleDroppedHandleShare))
			{
				AddAt(static_cast<EEnd>(RandomStream.RandRange(0, static_cast<int32>(EEnd::MAX) - 1)));
			}
			return;
		}
		for (int32 EndIndex = 0; EndIndex < static_cast<int32>(EEnd::MAX); ++EndIndex)
		{
			if (Roll(DroppedHandlesShare))
			{
				const int32 Count = RandomStream.RandRange(1, MaxDroppedHandlesPerEnd);
				for (int32 HandleIndex = 0; HandleIndex < Count; ++HandleIndex)
				{
					AddAt(static_cast<EEnd>(EndIndex));
				}
			}
		}
	}

	FGroupingInput MakeInput()
	{
		FGroupingInput Input;
		const int32 ListRoll = RandomStream.RandRange(0, RollEnd - 1);
		Input.bFoldDuplicates = Roll(FoldDuplicatesShare);
		Input.bApply = Roll(ApplyShare);
		Input.bAppend = Roll(AppendShare);

		if (ListRoll < ListRollEndEmpty)
		{
			return Input;
		}
		if (ListRoll < ListRollEndSingle)
		{
			const bool bRepeats = Roll(SingleEntityRepeatedShare);
			const int32 NumCopies = RandomStream.RandRange(1, MaxCopiesPerRun);
			if (Roll(SingleHandleNamesEntityShare))
			{
				Input.Handles = PickEntities(INDEX_NONE, 1);
				if (bRepeats && Input.bFoldDuplicates && Input.Handles.Num() > 0)
				{
					Input.Handles.Init(FMassEntityHandle(Input.Handles[0]), NumCopies + 1);
				}
			}
			else
			{
				Input.Handles.Add(PickDroppedHandle());
			}
			return Input;
		}
		if (ListRoll < ListRollEndNoLiveEntity)
		{
			// the call takes two dropped handles for duplicates of each other, which a list declared free of duplicates must not hold
			Input.bFoldDuplicates = true;
			const int32 Count = RandomStream.RandRange(2, MaxHandlesWithoutLiveEntity);
			for (int32 HandleIndex = 0; HandleIndex < Count; ++HandleIndex)
			{
				Input.Handles.Add(PickDroppedHandle());
			}
			return Input;
		}

		const int32 Count = RandomStream.RandRange(2, MaxEntitiesPerList);
		if (ListRoll < ListRollEndOneArchetype)
		{
			Input.Handles = PickEntities(PickGroupWithEntities(), Count);
		}
		else if (ListRoll < ListRollEndReversePlaceOrder)
		{
			const bool bOfOneArchetype = Roll(SortedOfOneArchetypeShare);
			Input.Handles = PickEntities(bOfOneArchetype ? PickGroupWithEntities() : INDEX_NONE, Count);
			SortByGroupAndPlace(Input.Handles);
			if (ListRoll >= ListRollEndInPlaceOrder)
			{
				Algo::Reverse(Input.Handles);
			}
		}
		else
		{
			Input.Handles = PickEntities(INDEX_NONE, Count);
		}

		const ERepeatedHandles Repeated = (Input.bFoldDuplicates && Input.Handles.Num() > 0) ? RepeatHandles(Input.Handles) : ERepeatedHandles::None;
		// a list that repeats the handle of the last entity alone is to end with the elements the fold leaves where they are
		if (Repeated != ERepeatedHandles::OfLastEntity)
		{
			AddDroppedHandles(Input);
		}
		return Input;
	}

	static bool IsSameCollection(const FMassArchetypeEntityCollectionWithPayload& A, const FMassArchetypeEntityCollectionWithPayload& B)
	{
		const TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> RangesOfA = A.GetEntityCollection().GetRanges();
		const TConstArrayView<FMassArchetypeEntityCollection::FArchetypeEntityRange> RangesOfB = B.GetEntityCollection().GetRanges();
		bool bIsSame = A.GetEntityCollection().GetArchetype() == B.GetEntityCollection().GetArchetype() && RangesOfA.Num() == RangesOfB.Num()
			&& A.GetPayload().Num() == B.GetPayload().Num();
		for (int32 RangeIndex = 0; bIsSame && RangeIndex < RangesOfA.Num(); ++RangeIndex)
		{
			bIsSame = RangesOfA[RangeIndex] == RangesOfB[RangeIndex];
		}
		for (int32 ArrayIndex = 0; bIsSame && ArrayIndex < A.GetPayload().Num(); ++ArrayIndex)
		{
			const FStructArrayView ViewOfA = A.GetPayload()[ArrayIndex];
			const FStructArrayView ViewOfB = B.GetPayload()[ArrayIndex];
			bIsSame = ViewOfA.GetData() == ViewOfB.GetData() && ViewOfA.Num() == ViewOfB.Num() && ViewOfA.GetTypeSize() == ViewOfB.GetTypeSize();
		}
		return bIsSame;
	}

	/**
	 * @param EarlierCollections What the call was given to append to, as it was before the call.
	 * @return what the call gave, read from the collections that follow as many as it was given and from the payload arrays.
	 */
	FObservedGrouping ObserveGrouping(const TConstArrayView<FMassArchetypeEntityCollectionWithPayload> Collections
		, const TConstArrayView<FMassArchetypeEntityCollectionWithPayload> EarlierCollections, const FPayloadArrays& Payload
		, const int32 FirstToken) const
	{
		FObservedGrouping Observed;
		const int32 NumEarlierCollections = EarlierCollections.Num();
		Observed.bKeptEarlierCollections = Collections.Num() >= NumEarlierCollections;
		for (int32 CollectionIndex = 0; Observed.bKeptEarlierCollections && CollectionIndex < NumEarlierCollections; ++CollectionIndex)
		{
			Observed.bKeptEarlierCollections = IsSameCollection(Collections[CollectionIndex], EarlierCollections[CollectionIndex]);
		}

		const uint8* const ArrayStarts[NumPayloadArrays] = { reinterpret_cast<const uint8*>(Payload.Tokens.GetData())
			, reinterpret_cast<const uint8*>(Payload.Larges.GetData()), reinterpret_cast<const uint8*>(Payload.Handles.GetData()) };
		const int32 ElementSizes[NumPayloadArrays] = { sizeof(FTestFragment_Int), sizeof(FTestFragment_Large), sizeof(FTestFragment_EntityHandle) };
		const int32 NumElements = Payload.Tokens.Num();
		for (int32 CollectionIndex = NumEarlierCollections; CollectionIndex < Collections.Num(); ++CollectionIndex)
		{
			const FMassArchetypeEntityCollection& Collection = Collections[CollectionIndex].GetEntityCollection();
			FObservedCollection& ObservedCollection = Observed.Collections.AddDefaulted_GetRef();
			ObservedCollection.Group = FindArchetypeIndex(Collection.GetArchetype());
			for (const FMassArchetypeEntityCollection::FArchetypeEntityRange& Range : Collection.GetRanges())
			{
				ObservedCollection.Ranges.Add({ Range.ChunkIndex, Range.SubchunkStart, Range.Length });
			}
			if (ObservedCollection.Group != ArchetypeLess)
			{
				Collection.ExportEntityHandles(ObservedCollection.ExportedHandles);
			}

			const FMassGenericPayloadViewSlice& Slice = Collections[CollectionIndex].GetPayload();
			ObservedCollection.NumSliceArrays = Slice.Num();
			ObservedCollection.bIsPayloadEmpty = Slice.IsEmpty();
			for (int32 ArrayIndex = 0; ArrayIndex < FMath::Min(Slice.Num(), NumPayloadArrays); ++ArrayIndex)
			{
				const FStructArrayView View = Slice[ArrayIndex];
				ObservedCollection.SliceCounts[ArrayIndex] = View.Num();
				// as integers, since a wrong view may be of another allocation
				const int64 Offset = static_cast<int64>(reinterpret_cast<UPTRINT>(View.GetData()))
					- static_cast<int64>(reinterpret_cast<UPTRINT>(ArrayStarts[ArrayIndex]));
				const bool bViewsArray = View.GetTypeSize() == ElementSizes[ArrayIndex] && Offset >= 0
					&& Offset % ElementSizes[ArrayIndex] == 0 && Offset / ElementSizes[ArrayIndex] + View.Num() <= NumElements;
				ObservedCollection.SliceStarts[ArrayIndex] = bViewsArray ? static_cast<int32>(Offset / ElementSizes[ArrayIndex]) : INDEX_NONE;
			}
		}

		for (int32 Place = 0; Place < NumElements; ++Place)
		{
			const int32 TokenPosition = Payload.Tokens[Place].Value - FirstToken;
			Observed.TokenPositions.Add((TokenPosition >= 0 && TokenPosition < NumElements) ? TokenPosition : INDEX_NONE);
			const int32 TokenOfLarge = ReadTokenOfLarge(Payload.Larges[Place]);
			const bool bIsGivenLarge = TokenOfLarge >= FirstToken && TokenOfLarge - FirstToken < NumElements;
			Observed.LargePositions.Add(bIsGivenLarge ? TokenOfLarge - FirstToken : INDEX_NONE);
			const int32 TokenOfHandle = ReadTokenOfHandleElement(Payload.Handles[Place]);
			const bool bIsGivenHandle = TokenOfHandle >= FirstToken && TokenOfHandle - FirstToken < NumElements;
			Observed.HandlePositions.Add(bIsGivenHandle ? TokenOfHandle - FirstToken : INDEX_NONE);
		}
		return Observed;
	}

	/**
	 * Every comparison of a grouping, in a fixed order.
	 * @return the first difference between what Expected says and what Observed is, described, or an empty string.
	 */
	FString FindGroupingMismatch(const FModelGrouping& Expected, const FObservedGrouping& Observed
		, const TConstArrayView<FMassEntityHandle> Handles) const
	{
		// first, so that collections put ahead of the one the call was given are not taken for wrong collections
		if (!Observed.bKeptEarlierCollections)
		{
			return FString::Printf(TEXT("%sthe collection the call was given to stay first and as it was"), MismatchInKeptCollection);
		}

		bool bSameCollections = Expected.Collections.Num() == Observed.Collections.Num();
		for (int32 CollectionIndex = 0; bSameCollections && CollectionIndex < Expected.Collections.Num(); ++CollectionIndex)
		{
			bSameCollections = Expected.Collections[CollectionIndex].Group == Observed.Collections[CollectionIndex].Group
				&& Expected.Collections[CollectionIndex].Ranges == Observed.Collections[CollectionIndex].Ranges;
		}
		if (!bSameCollections)
		{
			FString ExpectedDescription;
			for (const FModelCollection& Collection : Expected.Collections)
			{
				ExpectedDescription += TEXT(" ") + DescribeCollection(Collection.Group, Collection.Ranges);
			}
			FString ObservedDescription;
			for (const FObservedCollection& Collection : Observed.Collections)
			{
				ObservedDescription += TEXT(" ") + (Collection.Group == INDEX_NONE ? FString(TEXT("an archetype of its own"))
					: DescribeCollection(Collection.Group, Collection.Ranges));
			}
			return FString::Printf(TEXT("%s%d:%s, got %d:%s"), MismatchInCollections, Expected.Collections.Num(), *ExpectedDescription
				, Observed.Collections.Num(), *ObservedDescription);
		}

		for (int32 CollectionIndex = 0; CollectionIndex < Expected.Collections.Num(); ++CollectionIndex)
		{
			const FModelCollection& Collection = Expected.Collections[CollectionIndex];
			if (Collection.Group == ArchetypeLess)
			{
				continue;
			}
			const TArray<FMassEntityHandle>& Exported = Observed.Collections[CollectionIndex].ExportedHandles;
			bool bSameEntities = Exported.Num() == Collection.Elements.Num();
			for (int32 ElementIndex = 0; bSameEntities && ElementIndex < Exported.Num(); ++ElementIndex)
			{
				bSameEntities = Exported[ElementIndex] == Collection.Elements[ElementIndex].Entity;
			}
			if (!bSameEntities)
			{
				return FString::Printf(TEXT("%scollection %d to export the %d entities the model lists, it exports %d, or others")
					, MismatchInCoveredEntities, CollectionIndex, Collection.Elements.Num(), Exported.Num());
			}
		}

		for (int32 CollectionIndex = 0; CollectionIndex < Expected.Collections.Num(); ++CollectionIndex)
		{
			const FModelCollection& Collection = Expected.Collections[CollectionIndex];
			const FObservedCollection& ObservedCollection = Observed.Collections[CollectionIndex];
			bool bSameSlices = ObservedCollection.NumSliceArrays == NumPayloadArrays && !ObservedCollection.bIsPayloadEmpty;
			for (int32 ArrayIndex = 0; ArrayIndex < NumPayloadArrays; ++ArrayIndex)
			{
				bSameSlices &= ObservedCollection.SliceStarts[ArrayIndex] == Collection.PayloadStart
					&& ObservedCollection.SliceCounts[ArrayIndex] == Collection.Elements.Num();
			}
			if (!bSameSlices)
			{
				return FString::Printf(TEXT("%scollection %d to have %d elements from %d on of each of %d arrays, got %d from %d, %d from %d")
					TEXT(" and %d from %d of %d arrays"), MismatchInSlices, CollectionIndex, Collection.Elements.Num(), Collection.PayloadStart
					, NumPayloadArrays, ObservedCollection.SliceCounts[0], ObservedCollection.SliceStarts[0], ObservedCollection.SliceCounts[1]
					, ObservedCollection.SliceStarts[1], ObservedCollection.SliceCounts[2], ObservedCollection.SliceStarts[2]
					, ObservedCollection.NumSliceArrays);
			}
		}

		for (int32 CollectionIndex = 0; CollectionIndex < Expected.Collections.Num(); ++CollectionIndex)
		{
			const FModelCollection& Collection = Expected.Collections[CollectionIndex];
			for (int32 ElementIndex = 0; ElementIndex < Collection.Elements.Num(); ++ElementIndex)
			{
				const int32 InputPosition = Observed.TokenPositions[Collection.PayloadStart + ElementIndex];
				if (!Collection.Elements[ElementIndex].InputPositions.Contains(InputPosition))
				{
					return FString::Printf(TEXT("%selement %d of collection %d to be the one given at %d, or at another handle of its entity")
						TEXT(", got the one given at %d"), MismatchInTokenElements, ElementIndex, CollectionIndex
						, Collection.Elements[ElementIndex].InputPositions[0], InputPosition);
				}
			}
		}

		const int32 NumExpectedElements = Expected.CountElements();
		for (int32 Place = 0; Place < NumExpectedElements; ++Place)
		{
			const int32 ExpectedPosition = Expected.bLargePayloadInInputOrder ? Place : Observed.TokenPositions[Place];
			if (Observed.LargePositions[Place] != ExpectedPosition)
			{
				return FString::Printf(TEXT("%sthe element given at %d at place %d of the slices, got the one given at %d"), MismatchInLargeElements
					, ExpectedPosition, Place, Observed.LargePositions[Place]);
			}
		}
		int32 SlicePlace = 0;
		for (const FModelCollection& Collection : Expected.Collections)
		{
			for (const FModelElement& Element : Collection.Elements)
			{
				const int32 Place = SlicePlace++;
				const int32 TokenPosition = Observed.TokenPositions[Place];
				const int32 HandlePosition = Observed.HandlePositions[Place];
				if (Expected.bHandlePayloadOfOtherHandle && Element.InputPositions.Num() > 1)
				{
					if (HandlePosition == TokenPosition)
					{
						return FString::Printf(TEXT("%sthe element given at another handle of the entity than %d at place %d of the slices")
							TEXT(", got the one given at %d"), MismatchInHandleElements, TokenPosition, Place, HandlePosition);
					}
				}
				else if (HandlePosition != (Expected.bHandlePayloadInInputOrder ? Place : TokenPosition))
				{
					return FString::Printf(TEXT("%sthe element given at %d at place %d of the slices, got the one given at %d")
						, MismatchInHandleElements, Expected.bHandlePayloadInInputOrder ? Place : TokenPosition, Place, HandlePosition);
				}
			}
		}

		TBitArray<> IsPositionFound(false, Handles.Num());
		for (int32 Place = 0; Place < Handles.Num(); ++Place)
		{
			const int32 InputPosition = Observed.TokenPositions[Place];
			const bool bIsNewPosition = InputPosition != INDEX_NONE && !IsPositionFound[InputPosition];
			if (!bIsNewPosition || Observed.LargePositions[Place] != InputPosition || Observed.HandlePositions[Place] != InputPosition)
			{
				return FString::Printf(TEXT("%splace %d of every array to hold an element given at one place that no other place holds")
					TEXT(", the arrays hold those given at %d, %d and %d"), MismatchInRest, Place, InputPosition, Observed.LargePositions[Place]
					, Observed.HandlePositions[Place]);
			}
			IsPositionFound[InputPosition] = true;
		}
		return FString();
	}

	/** Counts what the list and the collections it was grouped into exercise, once the grouping agreed with the model. */
	void CountGrouping(const FGroupingInput& Input, const FModelGrouping& Grouping)
	{
		const int32 NumHandles = Input.Handles.Num();
		bool bHasKind[static_cast<int32>(EHandleKind::MAX)] = {};
		int32 FirstNamingPosition = INDEX_NONE;
		int32 LastNamingPosition = INDEX_NONE;
		int32 NumDroppedHandles = 0;
		for (int32 InputPosition = 0; InputPosition < NumHandles; ++InputPosition)
		{
			bHasKind[static_cast<int32>(Model.Classify(Input.Handles[InputPosition]))] = true;
			if (Model.IsNamingEntity(Input.Handles[InputPosition]))
			{
				FirstNamingPosition = FirstNamingPosition == INDEX_NONE ? InputPosition : FirstNamingPosition;
				LastNamingPosition = InputPosition;
			}
			else
			{
				++NumDroppedHandles;
			}
		}
		const int32 NumNamingHandles = NumHandles - NumDroppedHandles;
		const int32 NumEntities = Grouping.CountElements();

		Coverage.NumEmptyLists += NumHandles == 0 ? 1 : 0;
		Coverage.NumSingleHandlesKept += (NumHandles == 1 && NumEntities == 1) ? 1 : 0;
		Coverage.NumSingleHandlesDropped += (NumHandles == 1 && NumEntities == 0) ? 1 : 0;
		Coverage.NumListsWithoutLiveEntity += (NumHandles > 1 && NumEntities == 0) ? 1 : 0;
		Coverage.NumShortLists += (NumHandles > 1 && NumHandles <= MaxHandlesOfShortList) ? 1 : 0;
		Coverage.NumLongLists += NumHandles > MaxHandlesOfShortList ? 1 : 0;
		Coverage.NumGroupedEntities += NumEntities;
		Coverage.NumListsOfOneEntityAlone += (NumHandles > 1 && NumEntities == 1 && NumDroppedHandles == 0) ? 1 : 0;
		if (NumEntities == 0)
		{
			return;
		}
		Coverage.NumGroupingsAppended += (Input.bAppend && BuiltHandles.Num() > 0) ? 1 : 0;

		for (int32 KindIndex = 0; KindIndex < static_cast<int32>(EHandleKind::MAX); ++KindIndex)
		{
			Coverage.NumListsDropping[KindIndex] += bHasKind[KindIndex] ? 1 : 0;
		}
		Coverage.NumListsDroppingAtStart += FirstNamingPosition > 0 ? 1 : 0;
		Coverage.NumListsDroppingAtEnd += LastNamingPosition < NumHandles - 1 ? 1 : 0;
		// the handles between the first and the last that name an entity are more than those that name one
		Coverage.NumListsDroppingInMiddle += LastNamingPosition - FirstNamingPosition + 1 > NumNamingHandles ? 1 : 0;

		const bool bHasReserved = Grouping.Collections.ContainsByPredicate([](const FModelCollection& Collection)
			{
				return Collection.Group == ArchetypeLess;
			});
		const int32 NumCollections = Grouping.Collections.Num();
		Coverage.NumListsOfOneArchetype += (NumCollections == 1 && NumEntities > 1) ? 1 : 0;
		Coverage.NumListsOfSeveralArchetypes += NumCollections > 1 ? 1 : 0;
		Coverage.NumListsOfReservedAlone += (bHasReserved && NumCollections == 1) ? 1 : 0;
		Coverage.NumListsOfReservedAndBuilt += (bHasReserved && NumCollections > 1) ? 1 : 0;

		// the order of the handles that name entities: by group, and by place among the handles of a group
		bool bGroupsStayTogether = true;
		bool bIsInPlaceOrder = true;
		bool bIsInReversePlaceOrder = true;
		{
			TArray<int32> GroupsSeen;
			int32 PreviousPlaces[NumArchetypes + 1];
			for (int32& PreviousPlace : PreviousPlaces)
			{
				PreviousPlace = INDEX_NONE;
			}
			for (const FMassEntityHandle Handle : Input.Handles)
			{
				if (!Model.IsNamingEntity(Handle))
				{
					continue;
				}
				const int32 GroupOfHandle = Model.Entities.FindChecked(Handle).Group;
				if (GroupsSeen.Num() == 0 || GroupsSeen.Last() != GroupOfHandle)
				{
					bGroupsStayTogether &= !GroupsSeen.Contains(GroupOfHandle);
					GroupsSeen.Add(GroupOfHandle);
				}
				const int32 Place = Model.GetPlace(Handle);
				if (PreviousPlaces[GroupOfHandle] != INDEX_NONE)
				{
					bIsInPlaceOrder &= Place > PreviousPlaces[GroupOfHandle];
					bIsInReversePlaceOrder &= Place < PreviousPlaces[GroupOfHandle];
				}
				PreviousPlaces[GroupOfHandle] = Place;
			}
		}
		Coverage.NumListsReturningToArchetype += bGroupsStayTogether ? 0 : 1;

		int32 NumEntitiesNamedTwice = 0;
		int32 MaxElementsOfCollection = 0;
		int32 MaxAdjacentRunsOfCollection = 0;
		bool bNamesReservedEntityTwice = false;
		// the spare elements of an entity are moved unless they are the last of the arrays already,
		// which those of an entity are that no handle follows and no spare element moved earlier
		bool bMovesElementsInline = false;
		bool bMovesElementsOutOfLine = false;
		int32 NumHandlesFromElementOn = NumHandles;
		bool bHasScatteredDuplicates = false;
		bool bNamesEntityThreeTimes = false;
		for (const FModelCollection& Collection : Grouping.Collections)
		{
			int32 NumAdjacentRuns = 0;
			MaxElementsOfCollection = FMath::Max(MaxElementsOfCollection, Collection.Elements.Num());
			for (const FModelElement& Element : Collection.Elements)
			{
				const int32 NumNames = Element.InputPositions.Num();
				const bool bMovesSpareElements = NumHandlesFromElementOn > NumNames || NumEntitiesNamedTwice > 0;
				NumHandlesFromElementOn -= NumNames;
				if (NumNames < 2)
				{
					continue;
				}
				++NumEntitiesNamedTwice;
				bNamesReservedEntityTwice |= Collection.Group == ArchetypeLess;
				bMovesElementsInline |= bMovesSpareElements && NumNames - 1 <= MaxElementsMovedInline;
				bMovesElementsOutOfLine |= bMovesSpareElements && NumNames - 1 > MaxElementsMovedInline;
				bNamesEntityThreeTimes |= NumNames > 2;
				// the places are in rising order, so they are next to each other when the last is as far from the first as there are more
				const bool bIsAdjacentRun = Element.InputPositions.Last() - Element.InputPositions[0] == NumNames - 1;
				NumAdjacentRuns += bIsAdjacentRun ? 1 : 0;
				bHasScatteredDuplicates |= !bIsAdjacentRun;
			}
			MaxAdjacentRunsOfCollection = FMath::Max(MaxAdjacentRunsOfCollection, NumAdjacentRuns);

			int32 NumLongRanges = 0;
			for (const FModelRange& Range : Collection.Ranges)
			{
				NumLongRanges += Range.Length > 1 ? 1 : 0;
			}
			if (Collection.Group == ArchetypeLess)
			{
				Coverage.NumRangesMergedWithoutArchetype += NumLongRanges > 0 ? 1 : 0;
			}
			else
			{
				Coverage.NumCollectionsOfSeveralRanges += (Collection.Ranges.Num() > 1 && NumLongRanges > 0) ? 1 : 0;
				Coverage.NumCollectionsOfSeveralChunks += Collection.Ranges.Last().ChunkIndex != Collection.Ranges[0].ChunkIndex ? 1 : 0;
			}
		}

		if (NumEntitiesNamedTwice == 0 && MaxElementsOfCollection > 2 && bGroupsStayTogether)
		{
			Coverage.NumListsInPlaceOrder[NumCollections > 1 ? 1 : 0] += bIsInPlaceOrder ? 1 : 0;
			Coverage.NumListsInReversePlaceOrder[NumCollections > 1 ? 1 : 0] += bIsInReversePlaceOrder ? 1 : 0;
		}
		if (NumEntitiesNamedTwice == 0)
		{
			Coverage.NumListsDeclaredFreeOfDuplicates += (!Input.bFoldDuplicates && NumEntities > 1) ? 1 : 0;
			Coverage.NumListsFoldedWithoutDuplicates += (Input.bFoldDuplicates && NumEntities > 1 && NumDroppedHandles < 2) ? 1 : 0;
			Coverage.NumListsFoldedForDroppedHandlesAlone += (Input.bFoldDuplicates && NumDroppedHandles > 1) ? 1 : 0;
			return;
		}
		Coverage.NumListsWithDuplicateRuns += MaxAdjacentRunsOfCollection > 1 ? 1 : 0;
		Coverage.NumListsWithScatteredDuplicates += bHasScatteredDuplicates ? 1 : 0;
		Coverage.NumListsNamingEntityThreeTimes += bNamesEntityThreeTimes ? 1 : 0;
		Coverage.NumListsMovingElementsInline += bMovesElementsInline ? 1 : 0;
		Coverage.NumListsMovingElementsOutOfLine += bMovesElementsOutOfLine ? 1 : 0;
		Coverage.NumListsNamingReservedEntityTwice += bNamesReservedEntityTwice ? 1 : 0;
		Coverage.NumListsFoldingBeforeDroppedHandles += NumDroppedHandles > 0 ? 1 : 0;
		const bool bLastElementIsNamedTwice = Grouping.Collections.Last().Elements.Last().InputPositions.Num() > 1;
		Coverage.NumListsFoldingLastElementsAlone += (NumEntitiesNamedTwice == 1 && bLastElementIsNamedTwice && NumDroppedHandles == 0) ? 1 : 0;
	}

	void GroupHandles()
	{
		StepName = TEXT("a grouping");
		ReadLayouts();
		if (HasFailed())
		{
			return;
		}
		const FGroupingInput Input = MakeInput();

		const int32 FirstToken = NextToken;
		NextToken += Input.Handles.Num();
		FPayloadArrays Payload;
		for (int32 InputPosition = 0; InputPosition < Input.Handles.Num(); ++InputPosition)
		{
			Payload.Tokens.Add(FTestFragment_Int(FirstToken + InputPosition));
			Payload.Larges.Add(MakeLarge(FirstToken + InputPosition));
			Payload.Handles.Add(MakeHandleElement(FirstToken + InputPosition));
		}
		TArray<FStructArrayView, TInlineAllocator<NumPayloadArrays>> PayloadViews;
		PayloadViews.Add(FStructArrayView(Payload.Tokens));
		PayloadViews.Add(FStructArrayView(Payload.Larges));
		PayloadViews.Add(FStructArrayView(Payload.Handles));

		// the collection to append to is one of an entity, with a payload of its own, wherever there is an entity that has an archetype
		TArray<FMassArchetypeEntityCollectionWithPayload> Collections;
		FPayloadArrays EarlierPayload;
		TArray<FStructArrayView, TInlineAllocator<NumPayloadArrays>> EarlierPayloadViews;
		if (Input.bAppend && BuiltHandles.Num() > 0)
		{
			const FMassEntityHandle EarlierEntity = BuiltHandles.Last();
			const int32 EarlierToken = NextToken++;
			EarlierPayload.Tokens.Add(FTestFragment_Int(EarlierToken));
			EarlierPayload.Larges.Add(MakeLarge(EarlierToken));
			EarlierPayload.Handles.Add(MakeHandleElement(EarlierToken));
			EarlierPayloadViews.Add(FStructArrayView(EarlierPayload.Tokens));
			EarlierPayloadViews.Add(FStructArrayView(EarlierPayload.Larges));
			EarlierPayloadViews.Add(FStructArrayView(EarlierPayload.Handles));
			FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload(*EntityManager, MakeArrayView(&EarlierEntity, 1)
				, FMassArchetypeEntityCollection::NoDuplicates, FMassGenericPayloadView(EarlierPayloadViews), Collections);
			if (Collections.Num() != 1)
			{
				Fail(FString::Printf(TEXT("%sone collection of the one entity, got %d"), MismatchInCollectionToAppendTo, Collections.Num()));
				return;
			}
		}
		else if (Input.bAppend)
		{
			Collections.Add(FMassArchetypeEntityCollectionWithPayload(FMassArchetypeEntityCollection()));
		}
		const TArray<FMassArchetypeEntityCollectionWithPayload> EarlierCollections = Collections;
		const int32 NumEarlierCollections = EarlierCollections.Num();
		{
			// unless NO_LOGGING is set the call warns once per dropped handle, which the sequence causes on purpose
			const FExpectedDroppedHandleWarnings ExpectedWarnings;
			FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload(*EntityManager, Input.Handles
				, Input.bFoldDuplicates ? FMassArchetypeEntityCollection::FoldDuplicates : FMassArchetypeEntityCollection::NoDuplicates
				, FMassGenericPayloadView(PayloadViews), Collections);
		}

		const FObservedGrouping Observed = ObserveGrouping(Collections, EarlierCollections, Payload, FirstToken);
		const FString Mismatch = FindGroupingMismatch(Model.Group(Variant, Input.Handles), Observed, Input.Handles);
		if (!Mismatch.IsEmpty())
		{
			Fail(FString::Printf(TEXT("%s (%s)"), *Mismatch, *DescribeInput(Input)));
			return;
		}

		// the grouping agreed with what the variant under test expects: count what it reaches by the reference rules
		const FModelGrouping Grouping = Model.Group(EPayloadCollectionModelVariant::Reference, Input.Handles);
		if (!FindGroupingMismatch(Grouping, Observed, Input.Handles).IsEmpty())
		{
			// the mismatch of Reference is left out: its label could be taken for the one the variant is to be reported with
			Fail(FString::Printf(TEXT("%sthe grouping to agree with them where it agrees with the rules of the variant, it does not")
				, MismatchInReferenceRules));
			return;
		}
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			const FString MismatchOfVariant = FindGroupingMismatch(Model.Group(KnownBad.Variant, Input.Handles), Observed, Input.Handles);
			Coverage.NumToldApart[static_cast<int32>(KnownBad.Variant) - 1] += MismatchOfVariant.Contains(KnownBad.ExpectedMismatch) ? 1 : 0;
		}
		CountGrouping(Input, Grouping);

		if (!Input.bApply)
		{
			return;
		}
		StepName = TEXT("an application");
		const TMap<FMassEntityHandle, FModelEntity> EntitiesBefore = Model.Entities;
		EntityManager->BatchAddFragmentInstancesForEntities(MakeArrayView(Collections).RightChop(NumEarlierCollections), PayloadFragments);
		EntitiesBuiltLast = Model.Apply(Grouping, Observed.TokenPositions, FirstToken);
		for (const FMassEntityHandle Handle : EntitiesBuiltLast)
		{
			ReservedHandles.RemoveSingleSwap(Handle);
			BuiltHandles.Add(Handle);
		}
		CompareEntities();
		if (HasFailed())
		{
			return;
		}

		const TMap<FMassEntityHandle, FObservedEntity> ObservedEntities = ObserveEntities();
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			const FString MismatchOfVariant = FindEntityMismatch(Model.ExpectEntities(KnownBad.Variant, EntitiesBuiltLast), ObservedEntities);
			Coverage.NumToldApart[static_cast<int32>(KnownBad.Variant) - 1] += MismatchOfVariant.Contains(KnownBad.ExpectedMismatch) ? 1 : 0;
		}
		const int32 NumEntities = Grouping.CountElements();
		bool bFoldedDuplicates = false;
		for (const FModelCollection& Collection : Grouping.Collections)
		{
			bFoldedDuplicates |= Collection.Elements.ContainsByPredicate([](const FModelElement& Element)
				{
					return Element.InputPositions.Num() > 1;
				});
		}
		// an entity that was left alone is one whose state the application did not change: a payload always changes the token
		int32 NumEntitiesLeft = 0;
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : EntitiesBefore)
		{
			const int32 GroupBefore = Pair.Value.Group;
			const bool bIsAmongCovered = GroupBefore != ArchetypeLess && Grouping.Collections.ContainsByPredicate(
				[GroupBefore](const FModelCollection& Collection) { return Collection.Group == GroupBefore; });
			NumEntitiesLeft += (bIsAmongCovered && Model.Entities.FindChecked(Pair.Key) == Pair.Value) ? 1 : 0;
		}
		Coverage.NumApplications += NumEntities > 0 ? 1 : 0;
		Coverage.NumApplicationsBuildingReserved += EntitiesBuiltLast.Num() > 0 ? 1 : 0;
		Coverage.NumApplicationsOfFoldedDuplicates += bFoldedDuplicates ? 1 : 0;
		Coverage.NumApplicationsLeavingEntities += (NumEntities > 0 && NumEntitiesLeft > 0) ? 1 : 0;
	}

	void Step()
	{
		const int32 StepRoll = RandomStream.RandRange(0, RollEnd - 1);
		EntitiesBuiltLast.Reset();
		if (StepRoll >= StepRollEndRelease)
		{
			GroupHandles();
			return;
		}

		if (StepRoll < StepRollEndCreate)
		{
			if (BuiltHandles.Num() < MaxBuiltEntities)
			{
				CreateEntities();
			}
			else
			{
				DestroyEntities();
			}
		}
		else if (StepRoll < StepRollEndMove)
		{
			if (BuiltHandles.Num() == 0)
			{
				CreateEntities();
			}
			else if (StepRoll < StepRollEndDestroy)
			{
				DestroyEntities();
			}
			else
			{
				MoveEntities();
			}
		}
		else if (StepRoll < StepRollEndReserve)
		{
			if (ReservedHandles.Num() < MaxReservedEntities)
			{
				ReserveEntities();
			}
			else
			{
				ReleaseReservation();
			}
		}
		else if (ReservedHandles.Num() > 0)
		{
			ReleaseReservation();
		}
		else
		{
			CreateEntities();
		}
		CompareEntities();
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, %s: %s"), Seed, StepIndex, StepName, *Description);
		}
	}

	/**
	 * Silences the warning CreateEntityRangesWithPayload logs per dropped handle.
	 * Every other LogMass message below Error is silenced with it for as long as an instance lives.
	 */
#if !NO_LOGGING
	struct FExpectedDroppedHandleWarnings
	{
		FLogScopedVerbosityOverride Override{ &LogMass, ELogVerbosity::Error };
	};
#else
	struct FExpectedDroppedHandleWarnings
	{
		FExpectedDroppedHandleWarnings()
		{
		}
	};
#endif // !NO_LOGGING

	const TSharedRef<FMassEntityManager> EntityManager;
	const UScriptStruct* TagTypes[NumTags];
	/** The archetype of each set of tags, indexed by the set as a mask of tag indices. */
	FMassArchetypeHandle Archetypes[NumArchetypes];
	/** The fragments the payload arrays are of. */
	FMassFragmentBitSet PayloadFragments;
	FPayloadCollectionModel Model;
	FRandomStream RandomStream;
	/** The entities that have an archetype. */
	TArray<FMassEntityHandle> BuiltHandles;
	/** The entities that are reserved and not built. */
	TArray<FMassEntityHandle> ReservedHandles;
	/** Handles of destroyed entities and of released reservations. */
	TArray<FMassEntityHandle> DestroyedHandles;
	/** The reserved entities the last step built, when it was an application. */
	TArray<FMassEntityHandle> EntitiesBuiltLast;
	FPayloadCollectionCoverage Coverage;
	FPayloadCollectionRunResult Result;
	const TCHAR* StepName = TEXT("the start");
	/** What the model expects follows this variant; the sequence never does. */
	const EPayloadCollectionModelVariant Variant = EPayloadCollectionModelVariant::Reference;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	/**
	 * The token of the next payload element the driver makes.
	 * Every element has one of its own, and none has 0.
	 */
	int32 NextToken = 1;
};

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::PayloadCollectionModel
