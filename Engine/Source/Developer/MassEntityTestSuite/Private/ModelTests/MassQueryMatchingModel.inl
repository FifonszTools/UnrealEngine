// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Containers/BitArray.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/ExecutionContext.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// Model-based test of the archetypes an entity query matches and of the query's cache of them.
// FQueryMatchingModel states, per query, its requirements, and per live entity its composition and its shared fragment values.
// FQueryMatchingDriver applies a seeded random sequence of archetype and entity creation, entity destruction, composition changes,
// requirement changes and query runs to an entity manager of its own and to the model,
// and reports the first query run or archetype collection that disagrees with the model.
// The model works on bit masks of the element types the driver uses and never asks the entity manager or a query what matches.
//
// The rules the model states:
// - an archetype with any element a query requires with None does not match it
// - otherwise, when the query requires anything with All or Any,
//   the archetype matches when it has every All element and, if there are Any elements, at least one of them
// - otherwise, when the query requires anything with Optional, the archetype matches when it has at least one Optional element
// - otherwise the archetype matches
// - a query lists exactly the matching archetypes, each once, whenever it collects them: that holds for the archetypes created since it
//   last collected them, and after any change of its requirements
// - asked about one archetype, the requirements of a query say it matches exactly when the rules above do
// - a query run visits exactly the live entities of the matching archetypes, each once, and no chunk without entities
// - in a visited chunk, the view of a required fragment covers the chunk's entities in their order when the chunk's archetype has
//   the fragment and is empty otherwise, and a required chunk, shared or const shared fragment is bound when the archetype has it
// - a bound shared or const shared fragment is the one the chunk's entities have
//
// Not covered: sparse elements, which filter chunks and entities and not archetypes, archetype groups and the order archetypes are
// visited in, subsystem requirements, chunk and entity filters, entity collections, execution limiters, parallel execution,
// queries owned by processors, an archetype match override, retired archetypes, linked and indirect requirements,
// a query with no requirement, an element required with two presences at once, the values of chunk fragments,
// what the access mode of a requirement allows, shared fragments required for writing, chunks that are full.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::QueryMatchingModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 1200;
constexpr int32 NumQueries = 4;
/**
 * Entity creation stops at this many live entities.
 * A batch started below it can end above it.
 */
constexpr int32 MaxLiveEntities = 300;
constexpr int32 MaxBatchSize = 12;
/** A query that has this many requirements is given new ones instead of one more. */
constexpr int32 MaxRequirementsPerQuery = 6;
constexpr int32 NumSharedValues = 3;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range runs a query over the entities.
 * With no live entity a roll in the Destroy or ChangeComposition band creates entities,
 * and at MaxLiveEntities or more a roll in the CreateEntities band destroys some.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreateArchetype = 8;
constexpr int32 StepRollEndCreateEntities = 26;
constexpr int32 StepRollEndDestroy = 34;
constexpr int32 StepRollEndChangeComposition = 54;
constexpr int32 StepRollEndChangeRequirements = 68;
constexpr int32 StepRollEndCollectArchetypes = 72;

/**
 * A change of requirements rolls a number in [0, 100) as well.
 * The first band clears the picked query and gives it new requirements, and the last adds one requirement to it.
 * The band between them has ClearTagRequirements clear a tag requirement of whichever query it finds one in, and adds a requirement when it finds none.
 */
constexpr int32 ChangeRollEndNewRequirements = 30;
constexpr int32 ChangeRollEndClearTags = 65;

/** The chance, in percent, that new entities get the composition of an archetype there already is. */
constexpr int32 KnownArchetypeShare = 60;
/**
 * The chance, in percent, that new entities go to an archetype that has never held one and that a query has collected,
 * for the query to visit chunks it had no shared fragments of when it collected the archetype.
 * When no archetype is one, the entities get a composition as they otherwise do.
 */
constexpr int32 ArchetypeCollectedEmptyShare = 20;
/** The chance, in percent, that a step creates one entity and not a batch. */
constexpr int32 SingleEntityCreationShare = 30;
/** The chance, in percent, that a step destroys one entity and not a batch. */
constexpr int32 SingleEntityDestructionShare = 40;
/** The chance, in percent, that a fragment or a tag is added to, or removed from, one entity and not a batch. */
constexpr int32 SingleEntityCompositionChangeShare = 50;
/** The chance, in percent, that a composition change adds its element when the first picked entity leaves the choice. */
constexpr int32 AddElementShare = 50;
/** The chance, in percent, that a requirement on a fragment or a chunk fragment asks for read only access. */
constexpr int32 ReadOnlyAccessShare = 50;
/** The chance, in percent, that a tag is cleared along with the one a clear of tag requirements is there for. */
constexpr int32 ClearedTagShare = 30;

enum class EElementKind : uint8
{
	Fragment,
	Tag,
	ChunkFragment,
	SharedFragment,
	ConstSharedFragment,
	MAX
};
constexpr int32 NumElementKinds = static_cast<int32>(EElementKind::MAX);

/** The element types the driver builds archetypes and requirements from. */
enum class EElement : uint8
{
	FragmentInt,
	FragmentFloat,
	FragmentBool,
	FragmentLarge,
	TagA,
	TagB,
	TagC,
	TagD,
	ChunkInt,
	ChunkFloat,
	SharedInt,
	SharedFloat,
	ConstSharedInt,
	ConstSharedFloat,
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
	{ EElementKind::Fragment, TEXT("FragmentInt"), 45 },
	{ EElementKind::Fragment, TEXT("FragmentFloat"), 45 },
	{ EElementKind::Fragment, TEXT("FragmentBool"), 45 },
	{ EElementKind::Fragment, TEXT("FragmentLarge"), 45 },
	{ EElementKind::Tag, TEXT("TagA"), 30 },
	{ EElementKind::Tag, TEXT("TagB"), 30 },
	{ EElementKind::Tag, TEXT("TagC"), 30 },
	{ EElementKind::Tag, TEXT("TagD"), 30 },
	{ EElementKind::ChunkFragment, TEXT("ChunkInt"), 25 },
	{ EElementKind::ChunkFragment, TEXT("ChunkFloat"), 25 },
	{ EElementKind::SharedFragment, TEXT("SharedInt"), 30 },
	{ EElementKind::SharedFragment, TEXT("SharedFloat"), 30 },
	{ EElementKind::ConstSharedFragment, TEXT("ConstSharedInt"), 25 },
	{ EElementKind::ConstSharedFragment, TEXT("ConstSharedFloat"), 25 },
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
constexpr FElementMask AllTags = MakeKindMask(EElementKind::Tag);
constexpr FElementMask AllSharedElements = MakeKindMask(EElementKind::SharedFragment) | MakeKindMask(EElementKind::ConstSharedFragment);
constexpr FElementMask AllElements = MakeMask(NumElements) - 1;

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

/** A query takes Any for fragments and tags only. */
constexpr bool IsPresenceSupported(const EElementKind Kind, const EPresence Presence)
{
	return Presence != EPresence::Any || Kind == EElementKind::Fragment || Kind == EElementKind::Tag;
}
constexpr FElementMask AllAnyElements = MakeKindMask(EElementKind::Fragment) | MakeKindMask(EElementKind::Tag);

constexpr uint32 MakePresenceMask(const EPresence Presence)
{
	return 1u << static_cast<int32>(Presence);
}
constexpr uint32 EveryPresence = (1u << NumPresences) - 1;

/** The requirements a query that is given new ones gets after its first. */
struct FFurtherRequirements
{
	int32 MinCount;
	int32 MaxCount;
	/** The presences to pick from, as a mask of the EPresence values. */
	uint32 Presences;
};
/** Indexed by the presence of the first requirement: unless that is All, the query is one of that presence alone. */
constexpr FFurtherRequirements FurtherRequirements[] = {
	{ 0, 3, EveryPresence },
	{ 1, 2, MakePresenceMask(EPresence::Any) },
	{ 0, 3, MakePresenceMask(EPresence::Optional) },
	{ 0, 1, MakePresenceMask(EPresence::None) },
};
static_assert(UE_ARRAY_COUNT(FurtherRequirements) == NumPresences, "Every presence has a row, in the order of the enum.");

/** The value of the shared or const shared fragment of type ElementIndex that the driver creates for ValueIndex. */
constexpr int32 MakeSharedValue(const int32 ElementIndex, const int32 ValueIndex)
{
	return (ElementIndex + 1) * 100 + ValueIndex;
}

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

enum class EQueryMatchingModelVariant : uint8
{
	Reference,
	/** Known-bad: an archetype that has an element required with None matches. */
	NoneIgnored,
	/** Known-bad: an archetype that has one of the elements required with All matches. */
	AllActsAsAny,
	/** Known-bad: an archetype that has none of the elements required with Any matches. */
	AnyAlwaysSatisfied,
	/** Known-bad: an archetype has to have every element required with Optional. */
	OptionalRequired,
	/** Known-bad: a query that requires elements with Optional alone, or with Optional and None, matches without any of the Optional ones. */
	OptionalOnlyMatchesAll,
	/** Known-bad: a query that requires elements with None alone matches no archetype. */
	NoneOnlyMatchesNothing,
	/** Known-bad: requirements on fragments do not count. */
	FragmentsIgnored,
	/** Known-bad: requirements on tags do not count. */
	TagsIgnored,
	/** Known-bad: requirements on chunk fragments do not count. */
	ChunkFragmentsIgnored,
	/** Known-bad: requirements on shared fragments do not count. */
	SharedFragmentsIgnored,
	/** Known-bad: requirements on const shared fragments do not count. */
	ConstSharedFragmentsIgnored,
	/** The last of the variants that differ from Reference in FQueryMatchingModel::DoesMatch alone. */
	LastMatchingRuleVariant = ConstSharedFragmentsIgnored,
	/** Known-bad: a query does not list the archetypes created since it last collected all archetypes. */
	CacheMissesNewArchetypes,
	/** Known-bad: a query that has collected archetypes keeps matching by the requirements it had then, until it is cleared. */
	CacheKeepsOldRequirements,
	/** Known-bad: a query run visits destroyed entities. */
	DestroyedEntitiesStayMatched,
	/** Known-bad: no query run visits an entity whose composition has changed. */
	MovedEntitiesLeaveQueries,
	/** Known-bad: a query run does not visit the entities of the archetypes created since the query last collected all archetypes. */
	NewArchetypesNotVisited,
	/** Known-bad: a fragment, chunk fragment, shared or const shared fragment required with Optional is bound in every visited chunk. */
	OptionalsAlwaysBound,
	/** Known-bad: a fragment, chunk fragment, shared or const shared fragment required with Optional is bound in no visited chunk. */
	OptionalsNeverBound,
	/** Known-bad: a fragment required with Any is bound in every visited chunk. */
	AnyFragmentsAlwaysBound,
	/** Known-bad: every chunk of an archetype binds the shared and const shared fragments of the archetype's first visited chunk. */
	SharedValuesOfFirstChunk,
	/** Known-bad: a fragment view lists the fragments in the reverse of the order of the chunk's entities. */
	FragmentViewsInReverseOrder,
	MAX
};

struct FKnownBadVariant
{
	EQueryMatchingModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInListedArchetypes = TEXT("an archetype the model");
constexpr const TCHAR* MismatchExtraArchetype = TEXT("query archetypes: lists an archetype the model does not match");
constexpr const TCHAR* MismatchMissingArchetype = TEXT("query archetypes: does not list an archetype the model matches");
constexpr const TCHAR* MismatchExtraEntity = TEXT("visited entities: visits an entity the model does not expect");
constexpr const TCHAR* MismatchMissingEntity = TEXT("visited entities: does not visit an entity the model expects");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EQueryMatchingModelVariant::NoneIgnored, TEXT("ignoring the None requirements"), MismatchMissingArchetype },
	{ EQueryMatchingModelVariant::AllActsAsAny, TEXT("content with one of the All elements"), MismatchMissingArchetype },
	{ EQueryMatchingModelVariant::AnyAlwaysSatisfied, TEXT("ignoring the Any requirements"), MismatchMissingArchetype },
	{ EQueryMatchingModelVariant::OptionalRequired, TEXT("requiring every Optional element"), MismatchExtraArchetype },
	{ EQueryMatchingModelVariant::OptionalOnlyMatchesAll, TEXT("whose queries of Optional requirements match without any of them")
		, MismatchMissingArchetype },
	{ EQueryMatchingModelVariant::NoneOnlyMatchesNothing, TEXT("whose queries of None requirements match nothing"), MismatchExtraArchetype },
	{ EQueryMatchingModelVariant::FragmentsIgnored, TEXT("ignoring the requirements on fragments"), MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::TagsIgnored, TEXT("ignoring the requirements on tags"), MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::ChunkFragmentsIgnored, TEXT("ignoring the requirements on chunk fragments"), MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::SharedFragmentsIgnored, TEXT("ignoring the requirements on shared fragments"), MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::ConstSharedFragmentsIgnored, TEXT("ignoring the requirements on const shared fragments")
		, MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::CacheMissesNewArchetypes, TEXT("whose queries miss the archetypes created after they collected theirs")
		, MismatchExtraArchetype },
	{ EQueryMatchingModelVariant::CacheKeepsOldRequirements, TEXT("whose queries keep matching by the requirements they first collected with")
		, MismatchInListedArchetypes },
	{ EQueryMatchingModelVariant::DestroyedEntitiesStayMatched, TEXT("whose queries visit destroyed entities"), MismatchMissingEntity },
	{ EQueryMatchingModelVariant::MovedEntitiesLeaveQueries, TEXT("whose queries skip the entities that changed composition")
		, MismatchExtraEntity },
	{ EQueryMatchingModelVariant::NewArchetypesNotVisited
		, TEXT("whose queries do not visit the archetypes created after they last collected all archetypes"), MismatchExtraEntity },
	{ EQueryMatchingModelVariant::OptionalsAlwaysBound, TEXT("binding every Optional requirement in every chunk")
		, TEXT("to be bound: 1, got 0") },
	{ EQueryMatchingModelVariant::OptionalsNeverBound, TEXT("binding no Optional requirement"), TEXT("to be bound: 0, got 1") },
	{ EQueryMatchingModelVariant::AnyFragmentsAlwaysBound, TEXT("binding every Any fragment in every chunk"), TEXT("to be bound: 1, got 0") },
	{ EQueryMatchingModelVariant::SharedValuesOfFirstChunk, TEXT("binding the shared fragments of an archetype's first chunk in all its chunks")
		, TEXT("chunk views: expected the bound") },
	{ EQueryMatchingModelVariant::FragmentViewsInReverseOrder, TEXT("whose fragment views are in reverse order")
		, TEXT("to hold the value of entity") },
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
constexpr int32 NumMatchingRuleVariants = static_cast<int32>(EQueryMatchingModelVariant::LastMatchingRuleVariant);
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(EQueryMatchingModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FQueryMatchingModel
{
	struct FRequirements
	{
		/** The elements required with each presence, indexed by EPresence. */
		FElementMask Masks[NumPresences] = {};

		FElementMask Get(const EPresence Presence) const
		{
			return Masks[static_cast<int32>(Presence)];
		}

		/** @return the elements required with any presence. */
		FElementMask GetAll() const
		{
			return Masks[0] | Masks[1] | Masks[2] | Masks[3];
		}

		/** @return the elements a query run has a view or a pointer for, when they are not tags. */
		FElementMask GetBound() const
		{
			return (Get(EPresence::All) | Get(EPresence::Any) | Get(EPresence::Optional)) & ~AllTags;
		}
	};
	static_assert(NumPresences == 4, "FRequirements::GetAll names every presence.");

	/**
	 * What was done to the requirements of a query that has collected archetypes, since it last collected them:
	 * Clear when the query was cleared, whatever followed, and the last change otherwise.
	 */
	enum class ERequirementChange : uint8
	{
		None,
		Add,
		ClearTags,
		Clear,
		MAX
	};

	struct FQuery
	{
		FRequirements Requirements;
		/** What Requirements were when the query first collected archetypes after it was last cleared. */
		FRequirements FirstCollectedRequirements;
		/**
		 * The requirements the query last collected archetypes with that it has had ever since.
		 * Empty until it collects archetypes, and once it is cleared.
		 */
		FRequirements CollectedRequirements;
		/** The tag requirements of CollectedRequirements cleared since the query last collected archetypes, by the presence they had. */
		FRequirements ClearedTagRequirements;
		/** The number of archetypes there were when the query last collected all archetypes. */
		int32 NumArchetypesAtFullCollection = 0;
		/** The number of archetypes there were when the query last collected archetypes. */
		int32 NumArchetypesAtCollection = 0;
		/** The requirements changed since the query last collected archetypes, or it never did: it has to collect all of them next. */
		bool bCollectsAllNext = true;
		bool bHasCollectedSinceClear = false;
		bool bHasCollected = false;
		ERequirementChange PendingChange = ERequirementChange::None;
	};

	struct FEntity
	{
		/** Unique in a run, and what the values of the entity's fragments derive from. */
		int32 Id = 0;
		FElementMask Composition = 0;
		/** Per shared or const shared fragment of Composition, indexed by EElement, which of the driver's values the entity has. */
		int8 SharedValueIndices[NumElements] = {};
		bool bCompositionChanged = false;
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		/** Requirements of the queries that were run, by the kind of their element and their presence. */
		int32 NumRequirementsRun[NumElementKinds][NumPresences] = {};
		/**
		 * Collections with an archetype that DoesMatchWithoutCell and Reference disagree on, by the kind and the presence it leaves out.
		 * The archetypes the query lists, and what its requirements say of each archetype, are both compared with the model at each of them.
		 */
		int32 NumCollectionsDecidedByCell[NumElementKinds][NumPresences] = {};
		/** Collections that would list other archetypes with the tag requirements of one presence in FQuery::ClearedTagRequirements. */
		int32 NumCollectionsDecidedByTagClear[NumPresences] = {};
		/** Runs of a query that matches some archetypes and not others and requires elements with Any alone. */
		int32 NumSelectiveAnyOnlyRuns = 0;
		/** Like NumSelectiveAnyOnlyRuns, for Optional. */
		int32 NumSelectiveOptionalOnlyRuns = 0;
		/** Like NumSelectiveAnyOnlyRuns, for None. */
		int32 NumSelectiveNoneOnlyRuns = 0;
		int32 NumRunsMatchingNoArchetype = 0;
		/**
		 * Per known-bad variant up to LastMatchingRuleVariant, indexed by the variant less one,
		 * the collections in which its matching rules list other archetypes than those of Reference.
		 */
		int32 NumCollectionsToldApart[NumMatchingRuleVariants] = {};
		/** Collections that list other archetypes than the requirements the query first collected with would. */
		int32 NumCollectionsChangedByRequirements = 0;
		/** Runs of a query that lists an archetype an entity was destroyed in. */
		int32 NumRunsOverDestroyedEntities = 0;
		/** Visits of entities whose composition has changed. */
		int32 NumVisitsOfMovedEntities = 0;
		/** Archetypes created after a query collected archetypes that it matches the next time, its requirements unchanged. */
		int32 NumArchetypesMatchedIncrementally = 0;
		/** Like NumArchetypesMatchedIncrementally, for the archetypes it does not match. */
		int32 NumArchetypesRejectedIncrementally = 0;
		/** Visits of entities of an archetype created after the query last collected all archetypes. */
		int32 NumVisitsInNewArchetypes = 0;
		/**
		 * Bound fragments, chunk, shared and const shared fragments, by their kind, that agreed with the model
		 * in the visited chunks of an archetype created after the query last collected all archetypes.
		 */
		int32 NumBoundInNewArchetypes[NumElementKinds] = {};
		/**
		 * Bound shared and const shared fragments, by their kind,
		 * in the visited chunks of an archetype that had never held an entity when the query collected it.
		 */
		int32 NumBoundInArchetypesCollectedEmpty[NumElementKinds] = {};
		/** Collections by a query that had collected archetypes before, by what happened to its requirements in between. */
		int32 NumCollectionsAfterChange[static_cast<int32>(ERequirementChange::MAX)] = {};
		int32 NumCollectionsWithoutRun = 0;
		/** Visited chunks with an Optional requirement bound, by the kind of its element. */
		int32 NumOptionalsBound[NumElementKinds] = {};
		/** Visited chunks with an Optional requirement not bound, by the kind of its element. */
		int32 NumOptionalsNotBound[NumElementKinds] = {};
		int32 NumAnyFragmentsNotBound = 0;
		/** Visited chunks that bind another shared or const shared fragment, by its kind, than the first visited chunk of their archetype. */
		int32 NumChunksOfOtherSharedValues[NumElementKinds] = {};
		/** Fragment views of more than one entity, the Bool fragment left out as its value is one of two. */
		int32 NumViewsOfSeveralEntities = 0;
		int32 NumVisitedEntities = 0;
		int32 NumDestroySteps = 0;
		int32 NumCompositionChanges = 0;
		int32 MaxNumArchetypes = 0;
	};

	TMap<FMassEntityHandle, FEntity> Entities;
	/** The compositions entities had when they were destroyed. */
	TSet<FElementMask> DestroyedCompositions;
	FQuery Queries[NumQueries];
	FCoverage Coverage;
	const EQueryMatchingModelVariant Variant = EQueryMatchingModelVariant::Reference;

	explicit FQueryMatchingModel(const EQueryMatchingModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	/** @return whether an archetype of Composition matches Requirements. */
	bool DoesMatch(const FElementMask Composition, const FRequirements& Requirements) const
	{
		return DoesMatch(Variant, Composition, Requirements);
	}

	/** @return whether an archetype of Composition matches Requirements by the matching rules of Variant. */
	static bool DoesMatch(const EQueryMatchingModelVariant Variant, const FElementMask Composition, const FRequirements& Requirements)
	{
		FElementMask Counted = ~FElementMask(0);
		switch (Variant)
		{
		case EQueryMatchingModelVariant::FragmentsIgnored:
			Counted = ~MakeKindMask(EElementKind::Fragment);
			break;
		case EQueryMatchingModelVariant::TagsIgnored:
			Counted = ~MakeKindMask(EElementKind::Tag);
			break;
		case EQueryMatchingModelVariant::ChunkFragmentsIgnored:
			Counted = ~MakeKindMask(EElementKind::ChunkFragment);
			break;
		case EQueryMatchingModelVariant::SharedFragmentsIgnored:
			Counted = ~MakeKindMask(EElementKind::SharedFragment);
			break;
		case EQueryMatchingModelVariant::ConstSharedFragmentsIgnored:
			Counted = ~MakeKindMask(EElementKind::ConstSharedFragment);
			break;
		default:
			break;
		}
		const FElementMask Optional = Requirements.Get(EPresence::Optional) & Counted;
		const FElementMask All = (Requirements.Get(EPresence::All) & Counted)
			| (Variant == EQueryMatchingModelVariant::OptionalRequired ? Optional : 0);
		const FElementMask Any = Requirements.Get(EPresence::Any) & Counted;
		const FElementMask None = Requirements.Get(EPresence::None) & Counted;

		if ((Composition & None) != 0 && Variant != EQueryMatchingModelVariant::NoneIgnored)
		{
			return false;
		}
		if ((All | Any) != 0)
		{
			const bool bHasAll = Variant == EQueryMatchingModelVariant::AllActsAsAny ? (All == 0 || (Composition & All) != 0)
				: (Composition & All) == All;
			const bool bHasAny = Any == 0 || (Composition & Any) != 0 || Variant == EQueryMatchingModelVariant::AnyAlwaysSatisfied;
			return bHasAll && bHasAny;
		}
		if (Optional != 0)
		{
			return (Composition & Optional) != 0 || Variant == EQueryMatchingModelVariant::OptionalOnlyMatchesAll;
		}
		return Variant != EQueryMatchingModelVariant::NoneOnlyMatchesNothing;
	}

	/**
	 * @return whether an archetype of Composition matches Requirements by rules that leave the elements of Kind out of
	 * what they test for Presence, and are those of Reference otherwise.
	 * Which of the rules applies is decided by all the requirements, the ones left out included.
	 */
	static bool DoesMatchWithoutCell(const FElementMask Composition, const FRequirements& Requirements, const EElementKind Kind
		, const EPresence Presence)
	{
		FRequirements Tested = Requirements;
		Tested.Masks[static_cast<int32>(Presence)] &= ~MakeKindMask(Kind);
		if ((Composition & Tested.Get(EPresence::None)) != 0)
		{
			return false;
		}
		if ((Requirements.Get(EPresence::All) | Requirements.Get(EPresence::Any)) != 0)
		{
			return (Composition & Tested.Get(EPresence::All)) == Tested.Get(EPresence::All)
				&& (Requirements.Get(EPresence::Any) == 0 || (Composition & Tested.Get(EPresence::Any)) != 0);
		}
		if (Requirements.Get(EPresence::Optional) != 0)
		{
			return (Composition & Tested.Get(EPresence::Optional)) != 0;
		}
		return true;
	}

	/**
	 * To call when the query collects archetypes, before asking what it lists.
	 * @param NumArchetypes The number of archetypes there are.
	 */
	void OnArchetypesCollected(FQuery& Query, const int32 NumArchetypes)
	{
		if (Query.bCollectsAllNext)
		{
			Query.NumArchetypesAtFullCollection = NumArchetypes;
			Query.bCollectsAllNext = false;
		}
		if (!Query.bHasCollectedSinceClear)
		{
			Query.FirstCollectedRequirements = Query.Requirements;
			Query.bHasCollectedSinceClear = true;
		}
		Query.NumArchetypesAtCollection = NumArchetypes;
		Query.CollectedRequirements = Query.Requirements;
		Query.ClearedTagRequirements = FRequirements();
		Query.bHasCollected = true;
		Query.PendingChange = ERequirementChange::None;
	}

	/**
	 * @param ArchetypeIndex The number of archetypes created before the archetype.
	 * @return whether a query that has just collected archetypes lists the archetype of Composition.
	 */
	bool DoesListArchetype(const FQuery& Query, const int32 ArchetypeIndex, const FElementMask Composition) const
	{
		if (Variant == EQueryMatchingModelVariant::CacheMissesNewArchetypes && ArchetypeIndex >= Query.NumArchetypesAtFullCollection)
		{
			return false;
		}
		return DoesMatch(Composition, Variant == EQueryMatchingModelVariant::CacheKeepsOldRequirements ? Query.FirstCollectedRequirements
			: Query.Requirements);
	}

	/**
	 * @param ArchetypeIndex The number of archetypes created before the entity's archetype.
	 * @return whether a run of a query that lists the entity's archetype visits the entity.
	 */
	bool DoesVisitEntityOfListedArchetype(const FQuery& Query, const int32 ArchetypeIndex, const FEntity& Entity) const
	{
		if (Variant == EQueryMatchingModelVariant::NewArchetypesNotVisited && ArchetypeIndex >= Query.NumArchetypesAtFullCollection)
		{
			return false;
		}
		return !Entity.bCompositionChanged || Variant != EQueryMatchingModelVariant::MovedEntitiesLeaveQueries;
	}

	/**
	 * @param ElementIndex A fragment, chunk fragment, shared or const shared fragment the query requires with All, Any or Optional.
	 * @return whether a visited chunk of an archetype of Composition has a view of the fragment, or the chunk or shared fragment itself.
	 */
	bool IsBound(const FQuery& Query, const int32 ElementIndex, const FElementMask Composition) const
	{
		const FElementMask Element = MakeMask(ElementIndex);
		if ((Query.Requirements.Get(EPresence::Optional) & Element) != 0)
		{
			if (Variant == EQueryMatchingModelVariant::OptionalsAlwaysBound)
			{
				return true;
			}
			if (Variant == EQueryMatchingModelVariant::OptionalsNeverBound)
			{
				return false;
			}
		}
		if ((Query.Requirements.Get(EPresence::Any) & Element) != 0 && Variant == EQueryMatchingModelVariant::AnyFragmentsAlwaysBound)
		{
			return true;
		}
		return (Composition & Element) != 0;
	}

	/** @return the index, in a visited chunk of NumEntities, of the entity whose fragment is at ViewIndex of a fragment view. */
	int32 GetEntityIndexOfViewElement(const int32 ViewIndex, const int32 NumEntities) const
	{
		return Variant == EQueryMatchingModelVariant::FragmentViewsInReverseOrder ? NumEntities - 1 - ViewIndex : ViewIndex;
	}

	void OnRequirementAdded(FQuery& Query, const int32 ElementIndex, const EPresence Presence)
	{
		Query.Requirements.Masks[static_cast<int32>(Presence)] |= MakeMask(ElementIndex);
		for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
		{
			Query.CollectedRequirements.Masks[PresenceIndex] &= ~MakeMask(ElementIndex);
			Query.ClearedTagRequirements.Masks[PresenceIndex] &= ~MakeMask(ElementIndex);
		}
		OnRequirementsChanged(Query, ERequirementChange::Add);
	}

	void OnTagRequirementsCleared(FQuery& Query, const FElementMask Tags)
	{
		for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
		{
			Query.ClearedTagRequirements.Masks[PresenceIndex] |= Query.CollectedRequirements.Masks[PresenceIndex] & Tags;
			Query.CollectedRequirements.Masks[PresenceIndex] &= ~Tags;
			Query.Requirements.Masks[PresenceIndex] &= ~Tags;
		}
		OnRequirementsChanged(Query, ERequirementChange::ClearTags);
	}

	void OnCleared(FQuery& Query)
	{
		Query.Requirements = FRequirements();
		Query.CollectedRequirements = FRequirements();
		Query.ClearedTagRequirements = FRequirements();
		Query.bHasCollectedSinceClear = false;
		OnRequirementsChanged(Query, ERequirementChange::Clear);
	}

	void OnEntityDestroyed(const FMassEntityHandle Handle)
	{
		DestroyedCompositions.Add(Entities.FindChecked(Handle).Composition);
		if (Variant != EQueryMatchingModelVariant::DestroyedEntitiesStayMatched)
		{
			Entities.Remove(Handle);
		}
	}

	void OnCompositionChanged(FEntity& Entity, const FElementMask NewComposition)
	{
		++Coverage.NumCompositionChanges;
		Entity.Composition = NewComposition;
		Entity.bCompositionChanged = true;
	}

private:
	void OnRequirementsChanged(FQuery& Query, const ERequirementChange Change)
	{
		// a clear followed by the new requirements counts as the clear
		if (Query.bHasCollected && Query.PendingChange != ERequirementChange::Clear)
		{
			Query.PendingChange = Change;
		}
		Query.bCollectsAllNext = true;
	}
};

struct FQueryMatchingRunResult
{
	/** Empty when every query agreed with the model. */
	FString Mismatch;
	FQueryMatchingModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FQueryMatchingRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("runs queries that require an element of every kind with every presence the kind takes")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
				{
					if (IsPresenceSupported(static_cast<EElementKind>(KindIndex), static_cast<EPresence>(PresenceIndex))
						&& Result.Coverage.NumRequirementsRun[KindIndex][PresenceIndex] == 0)
					{
						return false;
					}
				}
			}
			return true;
		} },
	{ TEXT("has the requirements of every presence on every kind that takes it decide whether an archetype matches a query")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
				{
					if (IsPresenceSupported(static_cast<EElementKind>(KindIndex), static_cast<EPresence>(PresenceIndex))
						&& Result.Coverage.NumCollectionsDecidedByCell[KindIndex][PresenceIndex] == 0)
					{
						return false;
					}
				}
			}
			return true;
		} },
	{ TEXT("runs a query of Any requirements that matches some archetypes and not others")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumSelectiveAnyOnlyRuns > 0; } },
	{ TEXT("runs a query of Optional requirements that matches some archetypes and not others")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumSelectiveOptionalOnlyRuns > 0; } },
	{ TEXT("runs a query of None requirements that matches some archetypes and not others")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumSelectiveNoneOnlyRuns > 0; } },
	{ TEXT("runs a query that matches no archetype")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumRunsMatchingNoArchetype > 0; } },
	{ TEXT("has every wrong matching rule of the known-bad variants list other archetypes than the model does")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (const int32 NumCollections : Result.Coverage.NumCollectionsToldApart)
			{
				if (NumCollections == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("has a change of requirements change the archetypes a query lists")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumCollectionsChangedByRequirements > 0; } },
	{ TEXT("runs a query that lists an archetype an entity was destroyed in")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumRunsOverDestroyedEntities > 0; } },
	{ TEXT("visits entities whose composition has changed")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumVisitsOfMovedEntities > 0; } },
	{ TEXT("has a query match an archetype created after the query collected its archetypes")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumArchetypesMatchedIncrementally > 0; } },
	{ TEXT("has a query not match an archetype created after the query collected its archetypes")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumArchetypesRejectedIncrementally > 0; } },
	{ TEXT("visits entities of an archetype created after the query last collected all archetypes")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumVisitsInNewArchetypes > 0; } },
	{ TEXT("binds an element of every kind but tags in a chunk of an archetype created after the query last collected all archetypes")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				if (static_cast<EElementKind>(KindIndex) != EElementKind::Tag && Result.Coverage.NumBoundInNewArchetypes[KindIndex] == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("visits chunks that bind a shared, and chunks that bind a const shared fragment, of an archetype the query collected without entities")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumBoundInArchetypesCollectedEmpty[static_cast<int32>(EElementKind::SharedFragment)] > 0
				&& Result.Coverage.NumBoundInArchetypesCollectedEmpty[static_cast<int32>(EElementKind::ConstSharedFragment)] > 0;
		} },
	{ TEXT("has a query collect archetypes again with its requirements unchanged")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumCollectionsAfterChange[static_cast<int32>(FQueryMatchingModel::ERequirementChange::None)] > 0;
		} },
	{ TEXT("adds a requirement to a query that has collected archetypes, and has it collect them again")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumCollectionsAfterChange[static_cast<int32>(FQueryMatchingModel::ERequirementChange::Add)] > 0;
		} },
	{ TEXT("clears tag requirements of a query that has collected archetypes, and has it collect them again")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumCollectionsAfterChange[static_cast<int32>(FQueryMatchingModel::ERequirementChange::ClearTags)] > 0;
		} },
	{ TEXT("has the clearing of a tag requirement a query collected archetypes with, of every presence, change the archetypes it lists")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (const int32 NumCollections : Result.Coverage.NumCollectionsDecidedByTagClear)
			{
				if (NumCollections == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("clears a query that has collected archetypes, and has it collect them again")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumCollectionsAfterChange[static_cast<int32>(FQueryMatchingModel::ERequirementChange::Clear)] > 0;
		} },
	{ TEXT("has a query collect archetypes without running")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumCollectionsWithoutRun > 0; } },
	{ TEXT("visits chunks that have, and chunks that lack, an Optional element of every kind but tags")
		, [](const FQueryMatchingRunResult& Result)
		{
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				if (static_cast<EElementKind>(KindIndex) != EElementKind::Tag
					&& (Result.Coverage.NumOptionalsBound[KindIndex] == 0 || Result.Coverage.NumOptionalsNotBound[KindIndex] == 0))
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("visits a chunk that lacks a fragment required with Any")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumAnyFragmentsNotBound > 0; } },
	{ TEXT("visits chunks of one archetype that differ in a shared fragment, and chunks that differ in a const shared fragment, in one run")
		, [](const FQueryMatchingRunResult& Result)
		{
			return Result.Coverage.NumChunksOfOtherSharedValues[static_cast<int32>(EElementKind::SharedFragment)] > 0
				&& Result.Coverage.NumChunksOfOtherSharedValues[static_cast<int32>(EElementKind::ConstSharedFragment)] > 0;
		} },
	{ TEXT("visits chunks of several entities with a view of a fragment other than Bool")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumViewsOfSeveralEntities > 0; } },
	{ TEXT("has its query runs visit 1000 entities")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumVisitedEntities >= 1000; } },
	{ TEXT("destroys entities")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumDestroySteps > 0; } },
	{ TEXT("changes the composition of entities")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.NumCompositionChanges > 0; } },
	{ TEXT("creates 40 archetypes")
		, [](const FQueryMatchingRunResult& Result) { return Result.Coverage.MaxNumArchetypes >= 40; } },
};

/** Applies one seeded operation sequence to an entity manager, to queries on it and to the model. */
struct FQueryMatchingDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FQueryMatchingDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EQueryMatchingModelVariant Variant)
		: EntityManager(MakeShared<FMassEntityManager>(ManagerOwner))
		, Model(Variant)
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

		const UScriptStruct* Types[] = {
			FTestFragment_Int::StaticStruct(),
			FTestFragment_Float::StaticStruct(),
			FTestFragment_Bool::StaticStruct(),
			FTestFragment_Large::StaticStruct(),
			FTestTag_A::StaticStruct(),
			FTestTag_B::StaticStruct(),
			FTestTag_C::StaticStruct(),
			FTestTag_D::StaticStruct(),
			FTestChunkFragment_Int::StaticStruct(),
			FTestChunkFragment_Float::StaticStruct(),
			FTestSharedFragment_Int::StaticStruct(),
			FTestSharedFragment_Float::StaticStruct(),
			FTestConstSharedFragment_Int::StaticStruct(),
			FTestConstSharedFragment_Float::StaticStruct(),
		};
		static_assert(UE_ARRAY_COUNT(Types) == NumElements, "Every element has a type, in the order of the enum.");
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			ElementTypes[ElementIndex] = Types[ElementIndex];
		}

		for (int32 ValueIndex = 0; ValueIndex < NumSharedValues; ++ValueIndex)
		{
			const int32 SharedInt = static_cast<int32>(EElement::SharedInt);
			const int32 SharedFloat = static_cast<int32>(EElement::SharedFloat);
			const int32 ConstSharedInt = static_cast<int32>(EElement::ConstSharedInt);
			const int32 ConstSharedFloat = static_cast<int32>(EElement::ConstSharedFloat);
			SharedFragments[SharedInt][ValueIndex] = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(
				MakeSharedValue(SharedInt, ValueIndex));
			SharedFragments[SharedFloat][ValueIndex] = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Float>(
				static_cast<float>(MakeSharedValue(SharedFloat, ValueIndex)));
			ConstSharedFragments[ConstSharedInt][ValueIndex] = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(
				MakeSharedValue(ConstSharedInt, ValueIndex));
			ConstSharedFragments[ConstSharedFloat][ValueIndex] = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Float>(
				static_cast<float>(MakeSharedValue(ConstSharedFloat, ValueIndex)));
		}

		for (FMassEntityQuery& Query : Queries)
		{
			Query.Initialize(EntityManager);
		}
	}

	~FQueryMatchingDriver()
	{
		EntityManager->Deinitialize();
	}

	FQueryMatchingRunResult Run()
	{
		if (EntityManager->GetArchetypeDataVersion() != 0)
		{
			Fail(INDEX_NONE, TEXT("a new entity manager has archetypes, the driver takes the ones it creates for all there are"));
		}
		for (int32 QueryIndex = 0; QueryIndex < NumQueries; ++QueryIndex)
		{
			GiveNewRequirements(QueryIndex);
		}

		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
			CompareArchetypeCount();
		}

		// the coverage is that of the steps
		Result.Coverage = Model.Coverage;

		// no query has anything to visit once every entity of the run is destroyed
		if (LiveHandles.Num() > 0)
		{
			EntityManager->BatchDestroyEntities(LiveHandles);
		}
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			Model.OnEntityDestroyed(Handle);
		}
		LiveHandles.Reset();
		bCleanedUp = true;
		for (int32 QueryIndex = 0; QueryIndex < NumQueries && Result.Mismatch.IsEmpty(); ++QueryIndex)
		{
			RunQuery(QueryIndex, /*bExecute=*/true);
		}
		return Result;
	}

private:
	struct FArchetype
	{
		FMassArchetypeHandle Handle;
		FElementMask Composition = 0;
		bool bHasHeldEntities = false;
	};

	/** What a query run observed in one call of its chunk function. */
	struct FVisitedChunk
	{
		FVisitedChunk()
		{
			for (int32& ViewIndex : FirstWrongViewIndices)
			{
				ViewIndex = INDEX_NONE;
			}
		}

		TArray<FMassEntityHandle> Entities;
		/** The elements the execution context says the chunk's archetype has. */
		FElementMask Composition = 0;
		/** The elements the query binds whose view is not empty, or whose pointer is set. */
		FElementMask BoundElements = 0;
		/** Per fragment the query binds, indexed by EElement, the number of elements of its view. */
		int32 ViewNums[NumElements] = {};
		/**
		 * Per fragment the query binds, indexed by EElement, the first index of its view at which the fragment
		 * is not the one of the entity the model places there, or INDEX_NONE.
		 */
		int32 FirstWrongViewIndices[NumElements];
		/** Per bound shared and const shared fragment, indexed by EElement, its value. */
		int32 SharedValues[NumElements] = {};
	};

	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, 99) < Percent;
	}

	FMassEntityHandle PickLive()
	{
		return LiveHandles[RandomStream.RandRange(0, LiveHandles.Num() - 1)];
	}

	/** @return up to MaxCount distinct live entities, in random order. */
	TArray<FMassEntityHandle> PickLiveSubset(const int32 MaxCount)
	{
		TArray<FMassEntityHandle> Subset = LiveHandles;
		const int32 Count = FMath::Min(Subset.Num(), RandomStream.RandRange(1, MaxCount));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Subset.Swap(Index, RandomStream.RandRange(Index, Subset.Num() - 1));
		}
		Subset.SetNum(Count);
		return Subset;
	}

	/** @return a random element of Mask, which has to have one. */
	int32 PickElement(const FElementMask Mask)
	{
		int32 Skipped = RandomStream.RandRange(0, FMath::CountBits64(static_cast<uint64>(Mask)) - 1);
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Mask & MakeMask(ElementIndex)) != 0 && Skipped-- == 0)
			{
				return ElementIndex;
			}
		}
		checkNoEntry();
		return 0;
	}

	/** @return a random composition of at least one element. */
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

	FElementMask ReadComposition(const FMassElementBitSet& BitSet) const
	{
		FElementMask Composition = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Composition |= BitSet.Contains(ElementTypes[ElementIndex]) ? MakeMask(ElementIndex) : 0;
		}
		return Composition;
	}

	/**
	 * Lists the archetype with the ones the driver knows, if it is not there yet.
	 * The archetypes are listed in the order they are created in, since the driver lists every archetype in the step that creates it.
	 * @param Composition The composition the model gives the archetype.
	 */
	void RegisterArchetype(const FMassArchetypeHandle& Handle, const FElementMask Composition)
	{
		const FElementMask ActualComposition = ReadComposition(EntityManager->GetArchetypeComposition(Handle).GetElementsBitSet());
		if (ActualComposition != Composition)
		{
			Fail(INDEX_NONE, FString::Printf(TEXT("expected an archetype of %s, got one of %s"), *DescribeElements(Composition)
				, *DescribeElements(ActualComposition)));
			return;
		}
		const int32* ArchetypeIndex = ArchetypeIndices.Find(Composition);
		if (ArchetypeIndex == nullptr)
		{
			ArchetypeIndices.Add(Composition, Archetypes.Num());
			Archetypes.Add({ Handle, Composition });
			Model.Coverage.MaxNumArchetypes = Archetypes.Num();
		}
		else if (Archetypes[*ArchetypeIndex].Handle != Handle)
		{
			Fail(INDEX_NONE, FString::Printf(TEXT("there are two archetypes of %s"), *DescribeElements(Composition)));
		}
	}

	/** @return the archetype of Composition, created if there is none. */
	FMassArchetypeHandle FindOrCreateArchetype(const FElementMask Composition)
	{
		if (const int32* ArchetypeIndex = ArchetypeIndices.Find(Composition))
		{
			return Archetypes[*ArchetypeIndex].Handle;
		}
		FMassElementBitSet BitSet;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Composition & MakeMask(ElementIndex)) != 0)
			{
				BitSet.Add(ElementTypes[ElementIndex]);
			}
		}
		const FMassArchetypeHandle Handle = EntityManager->CreateArchetype(BitSet);
		RegisterArchetype(Handle, Composition);
		return Handle;
	}

	void WriteFragment(const FMassEntityHandle Handle, const int32 ElementIndex, const int32 EntityId)
	{
		switch (static_cast<EElement>(ElementIndex))
		{
		case EElement::FragmentInt:
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value = EntityId;
			break;
		case EElement::FragmentFloat:
			EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value = static_cast<float>(EntityId);
			break;
		case EElement::FragmentBool:
			EntityManager->GetFragmentDataChecked<FTestFragment_Bool>(Handle).bValue = (EntityId & 1) != 0;
			break;
		case EElement::FragmentLarge:
			EntityManager->GetFragmentDataChecked<FTestFragment_Large>(Handle) = MakeLargeFragment(EntityId);
			break;
		default:
			break;
		}
	}

	/**
	 * @return the Large fragment of an entity: its id in the leading bytes and, in the others, a fill that is never 0,
	 * which is what a default constructed Large fragment is filled with.
	 */
	static FTestFragment_Large MakeLargeFragment(const int32 EntityId)
	{
		FTestFragment_Large Fragment(static_cast<uint8>(EntityId % MAX_uint8 + 1));
		static_assert(sizeof(EntityId) < sizeof(Fragment.Value), "The fill is left in some bytes.");
		FMemory::Memcpy(Fragment.Value, &EntityId, sizeof(EntityId));
		return Fragment;
	}

	/** @return whether the fragment at Index of the view of ElementIndex that starts at ViewData is the one WriteFragment writes for EntityId. */
	static bool IsFragmentOf(const int32 ElementIndex, const FMassFragment* ViewData, const int32 Index, const int32 EntityId)
	{
		switch (static_cast<EElement>(ElementIndex))
		{
		case EElement::FragmentInt:
			return static_cast<const FTestFragment_Int*>(ViewData)[Index].Value == EntityId;
		case EElement::FragmentFloat:
			return static_cast<const FTestFragment_Float*>(ViewData)[Index].Value == static_cast<float>(EntityId);
		case EElement::FragmentBool:
			return static_cast<const FTestFragment_Bool*>(ViewData)[Index].bValue == ((EntityId & 1) != 0);
		case EElement::FragmentLarge:
		{
			const FTestFragment_Large& Fragment = static_cast<const FTestFragment_Large*>(ViewData)[Index];
			return FMemory::Memcmp(Fragment.Value, MakeLargeFragment(EntityId).Value, sizeof(Fragment.Value)) == 0;
		}
		default:
			checkNoEntry();
			return false;
		}
	}

	/**
	 * @return the composition of an archetype that has never held an entity and that a query, which lists it, collected and binds a shared
	 * or a const shared fragment of, or 0 when there is none: a kind no such fragment has been bound of so far goes first.
	 * @param OutQueryToRun Set to the query when no such fragment of the kind has been bound so far, and to INDEX_NONE otherwise.
	 */
	FElementMask FindArchetypeCollectedEmpty(int32& OutQueryToRun) const
	{
		OutQueryToRun = INDEX_NONE;
		const int32* NumBound = Model.Coverage.NumBoundInArchetypesCollectedEmpty;
		const EElementKind SharedKind = EElementKind::SharedFragment;
		const EElementKind ConstSharedKind = EElementKind::ConstSharedFragment;
		const bool bSharedFirst = NumBound[static_cast<int32>(SharedKind)] == 0 || NumBound[static_cast<int32>(ConstSharedKind)] != 0;
		for (const EElementKind Kind : { bSharedFirst ? SharedKind : ConstSharedKind, bSharedFirst ? ConstSharedKind : SharedKind })
		{
			for (int32 ArchetypeIndex = 0; ArchetypeIndex < Archetypes.Num(); ++ArchetypeIndex)
			{
				const FArchetype& Archetype = Archetypes[ArchetypeIndex];
				for (int32 QueryIndex = 0; QueryIndex < NumQueries && !Archetype.bHasHeldEntities; ++QueryIndex)
				{
					const FQueryMatchingModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
					if (!ModelQuery.bCollectsAllNext && ArchetypesCollectedEmpty[QueryIndex].IsValidIndex(ArchetypeIndex)
						&& ArchetypesCollectedEmpty[QueryIndex][ArchetypeIndex]
						&& (Archetype.Composition & ModelQuery.Requirements.GetBound() & MakeKindMask(Kind)) != 0
						&& FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Archetype.Composition, ModelQuery.Requirements))
					{
						OutQueryToRun = NumBound[static_cast<int32>(Kind)] == 0 ? QueryIndex : INDEX_NONE;
						return Archetype.Composition;
					}
				}
			}
		}
		return 0;
	}

	void CreateEntities()
	{
		int32 QueryToRun = INDEX_NONE;
		const FElementMask CollectedEmpty = Roll(ArchetypeCollectedEmptyShare) ? FindArchetypeCollectedEmpty(QueryToRun) : 0;
		const FElementMask Composition = CollectedEmpty != 0 ? CollectedEmpty
			: (Archetypes.Num() > 0 && Roll(KnownArchetypeShare)) ? Archetypes[RandomStream.RandRange(0, Archetypes.Num() - 1)].Composition
			: MakeComposition();
		const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Composition);
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}
		Archetypes[ArchetypeIndices.FindChecked(Composition)].bHasHeldEntities = true;

		// each batch draws its own shared fragments, so that the chunks of an archetype differ in them
		FQueryMatchingModel::FEntity NewEntity;
		NewEntity.Composition = Composition;
		FMassArchetypeSharedFragmentValues SharedFragmentValues;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Composition & MakeMask(ElementIndex)) == 0)
			{
				continue;
			}
			const int32 ValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
			NewEntity.SharedValueIndices[ElementIndex] = static_cast<int8>(ValueIndex);
			if (ElementInfos[ElementIndex].Kind == EElementKind::SharedFragment)
			{
				SharedFragmentValues.Add(SharedFragments[ElementIndex][ValueIndex]);
			}
			else if (ElementInfos[ElementIndex].Kind == EElementKind::ConstSharedFragment)
			{
				SharedFragmentValues.Add(ConstSharedFragments[ElementIndex][ValueIndex]);
			}
		}
		SharedFragmentValues.Sort();

		TArray<FMassEntityHandle> NewHandles;
		if (Roll(SingleEntityCreationShare))
		{
			NewHandles.Add(EntityManager->CreateEntity(Archetype, SharedFragmentValues));
		}
		else
		{
			EntityManager->BatchCreateEntities(Archetype, SharedFragmentValues, RandomStream.RandRange(2, MaxBatchSize), NewHandles);
		}
		for (const FMassEntityHandle Handle : NewHandles)
		{
			NewEntity.Id = ++LastEntityId;
			Model.Entities.Add(Handle, NewEntity);
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				if ((Composition & MakeMask(ElementIndex)) != 0)
				{
					WriteFragment(Handle, ElementIndex, NewEntity.Id);
				}
			}
		}
		LiveHandles.Append(NewHandles);

		// the first chunks of each kind are visited before the query's requirements can change, the later ones when the query next runs
		if (QueryToRun != INDEX_NONE)
		{
			RunQuery(QueryToRun, /*bExecute=*/true);
		}
	}

	void Destroy(const TConstArrayView<FMassEntityHandle> Handles)
	{
		++Model.Coverage.NumDestroySteps;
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
			Model.OnEntityDestroyed(Handle);
			LiveHandles.RemoveSingleSwap(Handle, EAllowShrinking::No);
		}
	}

	/** Tells the model that the entity, which the entity manager has just moved, has NewComposition. */
	void OnCompositionChanged(const FMassEntityHandle Handle, const FElementMask NewComposition)
	{
		FQueryMatchingModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
		const FElementMask Added = NewComposition & ~Entity.Composition;
		Model.OnCompositionChanged(Entity, NewComposition);
		RegisterArchetype(EntityManager->GetArchetypeForEntity(Handle), NewComposition);
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}
		Archetypes[ArchetypeIndices.FindChecked(NewComposition)].bHasHeldEntities = true;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Added & MakeMask(ElementIndex)) != 0)
			{
				WriteFragment(Handle, ElementIndex, Entity.Id);
			}
		}
	}

	/** Adds a fragment, a tag, a shared or a const shared fragment to entities that lack it, or removes it from entities that have it. */
	void ChangeComposition()
	{
		const int32 ElementIndex = PickElement(AllElements & ~MakeKindMask(EElementKind::ChunkFragment));
		const FElementMask Element = MakeMask(ElementIndex);
		const EElementKind Kind = ElementInfos[ElementIndex].Kind;
		const bool bOneEntity = (Kind != EElementKind::Fragment && Kind != EElementKind::Tag)
			|| Roll(SingleEntityCompositionChangeShare);
		const TArray<FMassEntityHandle> Picked = bOneEntity ? TArray<FMassEntityHandle>({ PickLive() }) : PickLiveSubset(MaxBatchSize);

		// an entity keeps at least one element
		const bool bAdd = (Model.Entities.FindChecked(Picked[0]).Composition & ~Element) == 0 || Roll(AddElementShare);
		TArray<FMassEntityHandle> Changed;
		for (const FMassEntityHandle Handle : Picked)
		{
			const FElementMask Composition = Model.Entities.FindChecked(Handle).Composition;
			if (bAdd ? (Composition & Element) == 0 : ((Composition & Element) != 0 && (Composition & ~Element) != 0))
			{
				Changed.Add(Handle);
			}
		}
		if (Changed.Num() == 0)
		{
			return;
		}

		const int32 ValueIndex = RandomStream.RandRange(0, NumSharedValues - 1);
		const UScriptStruct* Type = ElementTypes[ElementIndex];
		if (Kind == EElementKind::SharedFragment)
		{
			const bool bChanged = bAdd ? EntityManager->AddSharedFragmentToEntity(Changed[0], SharedFragments[ElementIndex][ValueIndex])
				: EntityManager->RemoveSharedFragmentFromEntity(Changed[0], Type);
			if (!bChanged)
			{
				Fail(INDEX_NONE, TEXT("the entity manager did not add or remove a shared fragment"));
				return;
			}
		}
		else if (Kind == EElementKind::ConstSharedFragment)
		{
			const bool bChanged = bAdd ? EntityManager->AddConstSharedFragmentToEntity(Changed[0], ConstSharedFragments[ElementIndex][ValueIndex])
				: EntityManager->RemoveConstSharedFragmentFromEntity(Changed[0], Type);
			if (!bChanged)
			{
				Fail(INDEX_NONE, TEXT("the entity manager did not add or remove a const shared fragment"));
				return;
			}
		}
		else if (Changed.Num() == 1)
		{
			if (bAdd)
			{
				EntityManager->AddElementToEntity(Changed[0], Type);
			}
			else
			{
				EntityManager->RemoveElementFromEntity(Changed[0], Type);
			}
		}
		else if (bAdd)
		{
			EntityManager->BatchAddElementToEntities(Changed, Type);
		}
		else
		{
			EntityManager->BatchRemoveElementFromEntities(Changed, Type);
		}

		for (const FMassEntityHandle Handle : Changed)
		{
			FQueryMatchingModel::FEntity& Entity = Model.Entities.FindChecked(Handle);
			Entity.SharedValueIndices[ElementIndex] = static_cast<int8>(ValueIndex);
			OnCompositionChanged(Handle, bAdd ? (Entity.Composition | Element) : (Entity.Composition & ~Element));
		}
	}

	void AddRequirement(const int32 QueryIndex, const int32 ElementIndex, const EPresence Presence)
	{
		static constexpr EMassFragmentPresence EnginePresences[] = {
			EMassFragmentPresence::All,
			EMassFragmentPresence::Any,
			EMassFragmentPresence::Optional,
			EMassFragmentPresence::None,
		};
		static_assert(UE_ARRAY_COUNT(EnginePresences) == NumPresences, "Every presence has its counterpart, in the order of the enum.");
		const EMassFragmentPresence EnginePresence = EnginePresences[static_cast<int32>(Presence)];
		const EMassFragmentAccess Access = Roll(ReadOnlyAccessShare) ? EMassFragmentAccess::ReadOnly : EMassFragmentAccess::ReadWrite;
		const UScriptStruct* Type = ElementTypes[ElementIndex];
		FMassEntityQuery& Query = Queries[QueryIndex];
		switch (ElementInfos[ElementIndex].Kind)
		{
		case EElementKind::Fragment:
			Query.AddRequirement(Type, Access, EnginePresence);
			break;
		case EElementKind::Tag:
			Query.AddTagRequirement(Type, EnginePresence);
			break;
		case EElementKind::ChunkFragment:
			Query.AddChunkRequirement(Type, Access, EnginePresence);
			break;
		case EElementKind::SharedFragment:
			Query.AddSharedRequirement(Type, EMassFragmentAccess::ReadOnly, EnginePresence);
			break;
		case EElementKind::ConstSharedFragment:
			Query.AddConstSharedRequirement(Type, EnginePresence);
			break;
		default:
			checkNoEntry();
			break;
		}
		Model.OnRequirementAdded(Model.Queries[QueryIndex], ElementIndex, Presence);
	}

	/**
	 * Adds a requirement on a random element the query does not require yet.
	 * @param Presences The presences to pick from, as a mask of the EPresence values.
	 */
	void AddRandomRequirement(const int32 QueryIndex, const uint32 Presences)
	{
		EPresence Presence = EPresence::MAX;
		while (Presence == EPresence::MAX)
		{
			const EPresence Candidate = static_cast<EPresence>(RandomStream.RandRange(0, NumPresences - 1));
			Presence = (Presences & MakePresenceMask(Candidate)) != 0 ? Candidate : EPresence::MAX;
		}
		const FElementMask Candidates = (Presence == EPresence::Any ? AllAnyElements : AllElements)
			& ~Model.Queries[QueryIndex].Requirements.GetAll();
		AddRequirement(QueryIndex, PickElement(Candidates), Presence);
	}

	/**
	 * @return whether the rules of Reference list other archetypes for a query of Requirements than for one of OtherRequirements.
	 * The generator goes by it, so it must not depend on the model's variant: every variant has to generate the sequence Reference does.
	 */
	bool DoListedArchetypesDiffer(const FQueryMatchingModel::FRequirements& Requirements
		, const FQueryMatchingModel::FRequirements& OtherRequirements) const
	{
		for (const FArchetype& Archetype : Archetypes)
		{
			if (FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Archetype.Composition, Requirements)
				!= FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Archetype.Composition, OtherRequirements))
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * Clears the query and gives it new requirements.
	 * The first is of each presence, on an element of each kind, in turn.
	 * A presence on a kind that has no collection in NumCollectionsDecidedByCell yet goes before the others,
	 * so that every seed gets to each of them.
	 */
	void GiveNewRequirements(const int32 QueryIndex)
	{
		Queries[QueryIndex].Clear();
		Model.OnCleared(Model.Queries[QueryIndex]);

		constexpr int32 NumCells = NumElementKinds * NumPresences;
		int32 CellIndex = INDEX_NONE;
		bool bHasDecidedCollection = true;
		for (int32 Offset = 0; Offset < NumCells && bHasDecidedCollection; ++Offset)
		{
			const int32 Candidate = (NextCellIndex + Offset) % NumCells;
			if (IsPresenceSupported(static_cast<EElementKind>(Candidate / NumPresences), static_cast<EPresence>(Candidate % NumPresences)))
			{
				bHasDecidedCollection = Model.Coverage.NumCollectionsDecidedByCell[Candidate / NumPresences][Candidate % NumPresences] > 0;
				CellIndex = (CellIndex == INDEX_NONE || !bHasDecidedCollection) ? Candidate : CellIndex;
			}
		}
		NextCellIndex = (CellIndex + 1) % NumCells;

		const EPresence Presence = static_cast<EPresence>(CellIndex % NumPresences);
		AddRequirement(QueryIndex, PickElement(MakeKindMask(static_cast<EElementKind>(CellIndex / NumPresences))), Presence);
		const FFurtherRequirements& Further = FurtherRequirements[static_cast<int32>(Presence)];
		for (int32 Count = RandomStream.RandRange(Further.MinCount, Further.MaxCount); Count > 0; --Count)
		{
			AddRandomRequirement(QueryIndex, Further.Presences);
		}
	}

	/**
	 * Clears a tag requirement its query has collected archetypes with, and without which the model lists other archetypes for the query,
	 * and other tags along with it.
	 * Of such requirements, it takes one of the presence whose clearing has changed the listed archetypes of the fewest collections so far.
	 * @return whether a query has such a requirement.
	 */
	bool ClearTagRequirements()
	{
		int32 ClearedQueryIndex = INDEX_NONE;
		int32 ClearedElementIndex = INDEX_NONE;
		int32 NumCollectionsDecided = MAX_int32;
		const int32 FirstQueryIndex = RandomStream.RandRange(0, NumQueries - 1);
		for (int32 Offset = 0; Offset < NumQueries; ++Offset)
		{
			const int32 QueryIndex = (FirstQueryIndex + Offset) % NumQueries;
			const FQueryMatchingModel::FRequirements& Requirements = Model.Queries[QueryIndex].Requirements;
			for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
			{
				for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
				{
					const FElementMask Tag = MakeMask(ElementIndex) & AllTags & Model.Queries[QueryIndex].CollectedRequirements.Masks[PresenceIndex];
					FQueryMatchingModel::FRequirements RequirementsWithoutTag = Requirements;
					RequirementsWithoutTag.Masks[PresenceIndex] &= ~Tag;
					if (Tag != 0 && Model.Coverage.NumCollectionsDecidedByTagClear[PresenceIndex] < NumCollectionsDecided
						&& DoListedArchetypesDiffer(Requirements, RequirementsWithoutTag))
					{
						ClearedQueryIndex = QueryIndex;
						ClearedElementIndex = ElementIndex;
						NumCollectionsDecided = Model.Coverage.NumCollectionsDecidedByTagClear[PresenceIndex];
					}
				}
			}
		}
		if (ClearedQueryIndex == INDEX_NONE)
		{
			return false;
		}

		FElementMask Tags = 0;
		FMassTagBitSet TagBitSet;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if (ElementIndex == ClearedElementIndex || (ElementInfos[ElementIndex].Kind == EElementKind::Tag && Roll(ClearedTagShare)))
			{
				Tags |= MakeMask(ElementIndex);
				TagBitSet.Add(ElementTypes[ElementIndex]);
			}
		}
		Queries[ClearedQueryIndex].ClearTagRequirements(TagBitSet);
		Model.OnTagRequirementsCleared(Model.Queries[ClearedQueryIndex], Tags);
		// a query with no requirement is not one the model covers
		if (Model.Queries[ClearedQueryIndex].Requirements.GetAll() == 0)
		{
			AddRandomRequirement(ClearedQueryIndex, EveryPresence);
		}
		return true;
	}

	void ChangeRequirements()
	{
		const int32 QueryIndex = RandomStream.RandRange(0, NumQueries - 1);
		const int32 NumRequirements = FMath::CountBits64(static_cast<uint64>(Model.Queries[QueryIndex].Requirements.GetAll()));
		const int32 ChangeRoll = RandomStream.RandRange(0, 99);
		if (ChangeRoll < ChangeRollEndNewRequirements || NumRequirements >= MaxRequirementsPerQuery)
		{
			GiveNewRequirements(QueryIndex);
		}
		else if (ChangeRoll >= ChangeRollEndClearTags || !ClearTagRequirements())
		{
			AddRandomRequirement(QueryIndex, EveryPresence);
		}
	}

	/** Records what the execution context of a query run gives the query's chunk function. */
	void RecordChunk(const FMassExecutionContext& Context, const FQueryMatchingModel::FQuery& ModelQuery, FVisitedChunk& Chunk) const
	{
		Chunk.Entities.Append(Context.GetEntities());
		Chunk.Composition = ReadComposition(Context.GetCurrentArchetypeCompositionBitSet());
		const int32 NumEntities = Chunk.Entities.Num();
		const FElementMask Bound = ModelQuery.Requirements.GetBound();
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Bound & MakeMask(ElementIndex)) == 0)
			{
				continue;
			}
			bool bBound = false;
			switch (static_cast<EElement>(ElementIndex))
			{
			case EElement::ChunkInt:
				bBound = Context.GetChunkFragmentPtr<FTestChunkFragment_Int>() != nullptr;
				break;
			case EElement::ChunkFloat:
				bBound = Context.GetChunkFragmentPtr<FTestChunkFragment_Float>() != nullptr;
				break;
			case EElement::SharedInt:
				if (const FTestSharedFragment_Int* Fragment = Context.GetSharedFragmentPtr<FTestSharedFragment_Int>())
				{
					bBound = true;
					Chunk.SharedValues[ElementIndex] = Fragment->Value;
				}
				break;
			case EElement::SharedFloat:
				if (const FTestSharedFragment_Float* Fragment = Context.GetSharedFragmentPtr<FTestSharedFragment_Float>())
				{
					bBound = true;
					Chunk.SharedValues[ElementIndex] = static_cast<int32>(Fragment->Value);
				}
				break;
			case EElement::ConstSharedInt:
				if (const FTestConstSharedFragment_Int* Fragment = Context.GetConstSharedFragmentPtr<FTestConstSharedFragment_Int>())
				{
					bBound = true;
					Chunk.SharedValues[ElementIndex] = Fragment->Value;
				}
				break;
			case EElement::ConstSharedFloat:
				if (const FTestConstSharedFragment_Float* Fragment = Context.GetConstSharedFragmentPtr<FTestConstSharedFragment_Float>())
				{
					bBound = true;
					Chunk.SharedValues[ElementIndex] = static_cast<int32>(Fragment->Value);
				}
				break;
			default:
			{
				const TConstArrayView<FMassFragment> View = Context.GetFragmentView(ElementTypes[ElementIndex]);
				bBound = View.Num() > 0;
				Chunk.ViewNums[ElementIndex] = View.Num();
				for (int32 ViewIndex = 0; ViewIndex < FMath::Min(View.Num(), NumEntities); ++ViewIndex)
				{
					const FQueryMatchingModel::FEntity* Entity = Model.Entities.Find(
						Chunk.Entities[Model.GetEntityIndexOfViewElement(ViewIndex, NumEntities)]);
					// an entity the model does not have is reported when the visited entities are compared
					if (Entity != nullptr && !IsFragmentOf(ElementIndex, View.GetData(), ViewIndex, Entity->Id))
					{
						Chunk.FirstWrongViewIndices[ElementIndex] = ViewIndex;
						break;
					}
				}
				break;
			}
			}
			Chunk.BoundElements |= bBound ? MakeMask(ElementIndex) : 0;
		}
	}

	/** Compares the archetypes the query lists with the ones the model says it lists, and counts what the collection covered. */
	void CompareArchetypes(const int32 QueryIndex, const bool bExecuted)
	{
		FQueryMatchingModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
		FQueryMatchingModel::FCoverage& Coverage = Model.Coverage;
		const bool bCollectedAll = ModelQuery.bCollectsAllNext;
		const int32 NumArchetypesAtLastCollection = ModelQuery.NumArchetypesAtCollection;
		if (ModelQuery.bHasCollected)
		{
			++Coverage.NumCollectionsAfterChange[static_cast<int32>(ModelQuery.PendingChange)];
		}
		Coverage.NumCollectionsWithoutRun += bExecuted ? 0 : 1;
		const FQueryMatchingModel::FRequirements ClearedTagRequirements = ModelQuery.ClearedTagRequirements;
		Model.OnArchetypesCollected(ModelQuery, Archetypes.Num());

		TBitArray<> Listed(false, Archetypes.Num());
		for (const FMassArchetypeHandle& Handle : Queries[QueryIndex].GetArchetypes())
		{
			const int32 ArchetypeIndex = Archetypes.IndexOfByPredicate([&Handle](const FArchetype& Archetype) { return Archetype.Handle == Handle; });
			if (ArchetypeIndex == INDEX_NONE)
			{
				Fail(QueryIndex, TEXT("query archetypes: lists an archetype the driver did not create"));
				return;
			}
			if (Listed[ArchetypeIndex])
			{
				Fail(QueryIndex, FString::Printf(TEXT("query archetypes: lists the archetype of %s twice")
					, *DescribeElements(Archetypes[ArchetypeIndex].Composition)));
				return;
			}
			Listed[ArchetypeIndex] = true;
		}

		ArchetypesCollectedEmpty[QueryIndex].SetNum(Archetypes.Num(), false);
		int32 NumMatched = 0;
		bool bToldApart[NumMatchingRuleVariants] = {};
		bool bChangedByRequirements = false;
		bool bListsArchetypeOfDestroyed = false;
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < Archetypes.Num(); ++ArchetypeIndex)
		{
			const FElementMask Composition = Archetypes[ArchetypeIndex].Composition;
			const bool bExpected = Model.DoesListArchetype(ModelQuery, ArchetypeIndex, Composition);
			const bool bMatches = FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Composition, ModelQuery.Requirements);
			for (int32 VariantIndex = 0; VariantIndex < NumMatchingRuleVariants; ++VariantIndex)
			{
				bToldApart[VariantIndex] |= bMatches != FQueryMatchingModel::DoesMatch(static_cast<EQueryMatchingModelVariant>(VariantIndex + 1)
					, Composition, ModelQuery.Requirements);
			}
			bChangedByRequirements |= bMatches != FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Composition
				, ModelQuery.FirstCollectedRequirements);
			bListsArchetypeOfDestroyed |= bMatches && Model.DestroyedCompositions.Contains(Composition);
			if (bExpected != Listed[ArchetypeIndex])
			{
				Fail(QueryIndex, FString::Printf(TEXT("%s, archetype %d of %s"), bExpected ? MismatchMissingArchetype : MismatchExtraArchetype
					, ArchetypeIndex, *DescribeElements(Composition)));
				return;
			}
			NumMatched += bExpected ? 1 : 0;
			if (bCollectedAll || ArchetypeIndex >= NumArchetypesAtLastCollection)
			{
				ArchetypesCollectedEmpty[QueryIndex][ArchetypeIndex] = !Archetypes[ArchetypeIndex].bHasHeldEntities;
			}
			if (!bCollectedAll && ArchetypeIndex >= NumArchetypesAtLastCollection)
			{
				Coverage.NumArchetypesMatchedIncrementally += bExpected ? 1 : 0;
				Coverage.NumArchetypesRejectedIncrementally += bExpected ? 0 : 1;
			}
		}

		// the query lists archetypes through a filter on the elements it requires with All, which its requirements are asked without here
		for (int32 ArchetypeIndex = 0; ArchetypeIndex < Archetypes.Num(); ++ArchetypeIndex)
		{
			const FElementMask Composition = Archetypes[ArchetypeIndex].Composition;
			const bool bExpected = Model.DoesMatch(Composition, ModelQuery.Requirements);
			if (Queries[QueryIndex].DoesArchetypeMatchRequirements(Archetypes[ArchetypeIndex].Handle) != bExpected)
			{
				Fail(QueryIndex, FString::Printf(TEXT("direct match: expected the requirements to match archetype %d of %s: %d, got %d")
					, ArchetypeIndex, *DescribeElements(Composition), bExpected, !bExpected));
				return;
			}
		}

		for (int32 VariantIndex = 0; VariantIndex < NumMatchingRuleVariants; ++VariantIndex)
		{
			Coverage.NumCollectionsToldApart[VariantIndex] += bToldApart[VariantIndex] ? 1 : 0;
		}
		Coverage.NumCollectionsChangedByRequirements += bChangedByRequirements ? 1 : 0;
		for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
		{
			FQueryMatchingModel::FRequirements RequirementsBeforeClear = ModelQuery.Requirements;
			RequirementsBeforeClear.Masks[PresenceIndex] |= ClearedTagRequirements.Masks[PresenceIndex];
			Coverage.NumCollectionsDecidedByTagClear[PresenceIndex]
				+= DoListedArchetypesDiffer(ModelQuery.Requirements, RequirementsBeforeClear) ? 1 : 0;
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				const bool bDecidedByCell = Archetypes.ContainsByPredicate([&ModelQuery, KindIndex, PresenceIndex](const FArchetype& Archetype)
					{
						return FQueryMatchingModel::DoesMatch(EQueryMatchingModelVariant::Reference, Archetype.Composition, ModelQuery.Requirements)
							!= FQueryMatchingModel::DoesMatchWithoutCell(Archetype.Composition, ModelQuery.Requirements
								, static_cast<EElementKind>(KindIndex), static_cast<EPresence>(PresenceIndex));
					});
				Coverage.NumCollectionsDecidedByCell[KindIndex][PresenceIndex] += bDecidedByCell ? 1 : 0;
			}
		}
		Coverage.NumRunsOverDestroyedEntities += (bExecuted && bListsArchetypeOfDestroyed) ? 1 : 0;

		if (bExecuted)
		{
			const FQueryMatchingModel::FRequirements& Requirements = ModelQuery.Requirements;
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
				{
					Coverage.NumRequirementsRun[static_cast<int32>(ElementInfos[ElementIndex].Kind)][PresenceIndex]
						+= (Requirements.Masks[PresenceIndex] & MakeMask(ElementIndex)) != 0 ? 1 : 0;
				}
			}
			const bool bSelective = NumMatched > 0 && NumMatched < Archetypes.Num();
			const FElementMask Any = Requirements.Get(EPresence::Any);
			const FElementMask Optional = Requirements.Get(EPresence::Optional);
			const FElementMask None = Requirements.Get(EPresence::None);
			Coverage.NumSelectiveAnyOnlyRuns += (bSelective && Requirements.GetAll() == Any) ? 1 : 0;
			Coverage.NumSelectiveOptionalOnlyRuns += (bSelective && Requirements.GetAll() == Optional) ? 1 : 0;
			Coverage.NumSelectiveNoneOnlyRuns += (bSelective && Requirements.GetAll() == None) ? 1 : 0;
			Coverage.NumRunsMatchingNoArchetype += (NumMatched == 0 && Archetypes.Num() > 0) ? 1 : 0;
		}
	}

	/** Compares the entities a query run visited with the ones the model says it visits. */
	void CompareVisitedEntities(const int32 QueryIndex, const TConstArrayView<FVisitedChunk> Chunks)
	{
		const FQueryMatchingModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
		const auto IsExpected = [this, &ModelQuery](const FQueryMatchingModel::FEntity& Entity)
		{
			const int32 ArchetypeIndex = ArchetypeIndices.FindChecked(Entity.Composition);
			return Model.DoesListArchetype(ModelQuery, ArchetypeIndex, Entity.Composition)
				&& Model.DoesVisitEntityOfListedArchetype(ModelQuery, ArchetypeIndex, Entity);
		};

		TSet<FMassEntityHandle> Visited;
		for (const FVisitedChunk& Chunk : Chunks)
		{
			for (const FMassEntityHandle Handle : Chunk.Entities)
			{
				const FQueryMatchingModel::FEntity* Entity = Model.Entities.Find(Handle);
				if (Entity == nullptr || !IsExpected(*Entity))
				{
					Fail(QueryIndex, FString::Printf(TEXT("%s, %s of %s"), MismatchExtraEntity, *Handle.DebugGetDescription()
						, Entity ? *DescribeElements(Entity->Composition) : TEXT("no model entity")));
					return;
				}
				Model.Coverage.NumVisitsOfMovedEntities += Entity->bCompositionChanged ? 1 : 0;
				Model.Coverage.NumVisitsInNewArchetypes
					+= ArchetypeIndices.FindChecked(Entity->Composition) >= ModelQuery.NumArchetypesAtFullCollection ? 1 : 0;
				bool bAlreadyVisited = false;
				Visited.Add(Handle, &bAlreadyVisited);
				if (bAlreadyVisited)
				{
					Fail(QueryIndex, FString::Printf(TEXT("visited entities: visits %s twice"), *Handle.DebugGetDescription()));
					return;
				}
			}
		}
		for (const TPair<FMassEntityHandle, FQueryMatchingModel::FEntity>& Pair : Model.Entities)
		{
			if (IsExpected(Pair.Value) && !Visited.Contains(Pair.Key))
			{
				Fail(QueryIndex, FString::Printf(TEXT("%s, %s of %s"), MismatchMissingEntity, *Pair.Key.DebugGetDescription()
					, *DescribeElements(Pair.Value.Composition)));
				return;
			}
		}
		Model.Coverage.NumVisitedEntities += Visited.Num();
	}

	/** Compares what a query run bound in each visited chunk with what the model says it binds, and counts what the chunks covered. */
	void CompareChunkViews(const int32 QueryIndex, const TConstArrayView<FVisitedChunk> Chunks)
	{
		const FQueryMatchingModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
		FQueryMatchingModel::FCoverage& Coverage = Model.Coverage;
		const FElementMask Bound = ModelQuery.Requirements.GetBound();
		// the first visited chunk of each archetype, by the archetype's composition
		TMap<FElementMask, int32> FirstChunkIndices;
		for (int32 ChunkIndex = 0; ChunkIndex < Chunks.Num(); ++ChunkIndex)
		{
			const FVisitedChunk& Chunk = Chunks[ChunkIndex];
			const int32 NumEntities = Chunk.Entities.Num();
			// no known-bad variant reaches this one and the next: the model has no say in how the driver's chunk function is called
			if (NumEntities == 0)
			{
				Fail(QueryIndex, TEXT("chunk views: visits a chunk without entities"));
				return;
			}
			for (const FMassEntityHandle Handle : Chunk.Entities)
			{
				const FElementMask Composition = Model.Entities.FindChecked(Handle).Composition;
				if (Composition != Chunk.Composition)
				{
					Fail(QueryIndex, FString::Printf(TEXT("chunk views: %s of %s is visited in a chunk of %s"), *Handle.DebugGetDescription()
						, *DescribeElements(Composition), *DescribeElements(Chunk.Composition)));
					return;
				}
			}
			const FQueryMatchingModel::FEntity& FirstEntity = Model.Entities.FindChecked(Chunk.Entities[0]);
			const int32 FirstChunkIndex = FirstChunkIndices.FindOrAdd(Chunk.Composition, ChunkIndex);
			const FQueryMatchingModel::FEntity& FirstEntityOfArchetype = Model.Entities.FindChecked(Chunks[FirstChunkIndex].Entities[0]);
			const int32 ArchetypeIndex = ArchetypeIndices.FindChecked(Chunk.Composition);
			const bool bCollectedEmpty = ArchetypesCollectedEmpty[QueryIndex][ArchetypeIndex];
			const bool bNewArchetype = ArchetypeIndex >= ModelQuery.NumArchetypesAtFullCollection;
			bool bOtherSharedValues[NumElementKinds] = {};

			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				const FElementMask Element = MakeMask(ElementIndex);
				if ((Bound & Element) == 0)
				{
					continue;
				}
				const TCHAR* Name = ElementInfos[ElementIndex].Name;
				const int32 KindIndex = static_cast<int32>(ElementInfos[ElementIndex].Kind);
				const bool bHasElement = (Chunk.Composition & Element) != 0;
				const bool bExpectBound = Model.IsBound(ModelQuery, ElementIndex, Chunk.Composition);
				const bool bBound = (Chunk.BoundElements & Element) != 0;
				if (bBound != bExpectBound)
				{
					Fail(QueryIndex, FString::Printf(TEXT("chunk views: expected %s of a chunk of %s to be bound: %d, got %d"), Name
						, *DescribeElements(Chunk.Composition), bExpectBound, bBound));
					return;
				}
				if ((ModelQuery.Requirements.Get(EPresence::Optional) & Element) != 0)
				{
					Coverage.NumOptionalsBound[KindIndex] += bHasElement ? 1 : 0;
					Coverage.NumOptionalsNotBound[KindIndex] += bHasElement ? 0 : 1;
				}
				Coverage.NumAnyFragmentsNotBound += ((ModelQuery.Requirements.Get(EPresence::Any) & Element) != 0 && !bHasElement) ? 1 : 0;
				if (!bBound)
				{
					continue;
				}

				if (ElementInfos[ElementIndex].Kind == EElementKind::Fragment)
				{
					// no known-bad variant reaches this one: a view the model wrongly takes for empty is reported as bound above
					if (Chunk.ViewNums[ElementIndex] != NumEntities)
					{
						Fail(QueryIndex, FString::Printf(TEXT("chunk views: expected the view of %s to have %d elements, got %d"), Name, NumEntities
							, Chunk.ViewNums[ElementIndex]));
						return;
					}
					const int32 WrongViewIndex = Chunk.FirstWrongViewIndices[ElementIndex];
					if (WrongViewIndex != INDEX_NONE)
					{
						const int32 EntityIndex = Model.GetEntityIndexOfViewElement(WrongViewIndex, NumEntities);
						Fail(QueryIndex, FString::Printf(TEXT("chunk views: expected element %d of %d of the view of %s")
							TEXT(" to hold the value of entity %s"), WrongViewIndex, NumEntities, Name
							, *Chunk.Entities[EntityIndex].DebugGetDescription()));
						return;
					}
					Coverage.NumViewsOfSeveralEntities += (NumEntities > 1 && ElementIndex != static_cast<int32>(EElement::FragmentBool)) ? 1 : 0;
				}
				else if ((AllSharedElements & Element) != 0)
				{
					// no known-bad variant reaches this one: a chunk whose entities the model gives different shared fragments
					for (const FMassEntityHandle Handle : Chunk.Entities)
					{
						if (Model.Entities.FindChecked(Handle).SharedValueIndices[ElementIndex] != FirstEntity.SharedValueIndices[ElementIndex])
						{
							Fail(QueryIndex, FString::Printf(TEXT("chunk views: a chunk holds entities that differ in %s"), Name));
							return;
						}
					}
					const int32 ValueIndex = FirstEntity.SharedValueIndices[ElementIndex];
					const int32 ValueIndexOfFirstChunk = FirstEntityOfArchetype.SharedValueIndices[ElementIndex];
					bOtherSharedValues[KindIndex] |= ValueIndex != ValueIndexOfFirstChunk;
					const int32 ExpectedValue = MakeSharedValue(ElementIndex
						, Model.Variant == EQueryMatchingModelVariant::SharedValuesOfFirstChunk ? ValueIndexOfFirstChunk : ValueIndex);
					if (Chunk.SharedValues[ElementIndex] != ExpectedValue)
					{
						Fail(QueryIndex, FString::Printf(TEXT("chunk views: expected the bound %s to have value %d, got %d"), Name, ExpectedValue
							, Chunk.SharedValues[ElementIndex]));
						return;
					}
					Coverage.NumBoundInArchetypesCollectedEmpty[KindIndex] += bCollectedEmpty ? 1 : 0;
				}
				Coverage.NumBoundInNewArchetypes[KindIndex] += bNewArchetype ? 1 : 0;
			}
			for (int32 KindIndex = 0; KindIndex < NumElementKinds; ++KindIndex)
			{
				Coverage.NumChunksOfOtherSharedValues[KindIndex] += bOtherSharedValues[KindIndex] ? 1 : 0;
			}
		}
	}

	/**
	 * Has the query collect archetypes and compares it with the model.
	 * @param bExecute Whether to run the query over the entities, or to only have it collect archetypes.
	 */
	void RunQuery(const int32 QueryIndex, const bool bExecute)
	{
		TArray<FVisitedChunk> Chunks;
		if (bExecute)
		{
			FMassExecutionContext ExecutionContext(*EntityManager);
			const FQueryMatchingModel::FQuery& ModelQuery = Model.Queries[QueryIndex];
			Queries[QueryIndex].ForEachEntityChunk(ExecutionContext, [this, &ModelQuery, &Chunks](FMassExecutionContext& Context)
				{
					RecordChunk(Context, ModelQuery, Chunks.AddDefaulted_GetRef());
				});
		}
		else
		{
			Queries[QueryIndex].CacheArchetypes();
		}

		CompareArchetypes(QueryIndex, bExecute);
		if (bExecute && Result.Mismatch.IsEmpty())
		{
			CompareVisitedEntities(QueryIndex, Chunks);
		}
		if (bExecute && Result.Mismatch.IsEmpty())
		{
			CompareChunkViews(QueryIndex, Chunks);
		}
	}

	void Step()
	{
		const int32 StepRoll = RandomStream.RandRange(0, 99);
		const bool bNeedsEntities = StepRoll >= StepRollEndCreateEntities && StepRoll < StepRollEndChangeComposition && LiveHandles.Num() == 0;
		if (StepRoll < StepRollEndCreateArchetype)
		{
			FindOrCreateArchetype(MakeComposition());
		}
		else if (bNeedsEntities || (StepRoll < StepRollEndCreateEntities && LiveHandles.Num() < MaxLiveEntities))
		{
			CreateEntities();
		}
		else if (StepRoll < StepRollEndDestroy)
		{
			Destroy(Roll(SingleEntityDestructionShare) ? TArray<FMassEntityHandle>({ PickLive() }) : PickLiveSubset(MaxBatchSize));
		}
		else if (StepRoll < StepRollEndChangeComposition)
		{
			ChangeComposition();
		}
		else if (StepRoll < StepRollEndChangeRequirements)
		{
			ChangeRequirements();
		}
		else
		{
			RunQuery(RandomStream.RandRange(0, NumQueries - 1), /*bExecute=*/StepRoll >= StepRollEndCollectArchetypes);
		}
	}

	/** The archetypes the driver lists are all there are: a query cannot list one the comparison does not know. */
	void CompareArchetypeCount()
	{
		if (Result.Mismatch.IsEmpty() && EntityManager->GetArchetypeDataVersion() != static_cast<uint32>(Archetypes.Num()))
		{
			Fail(INDEX_NONE, FString::Printf(TEXT("the entity manager has created %u archetypes, the driver knows %d")
				, EntityManager->GetArchetypeDataVersion(), Archetypes.Num()));
		}
	}

	FString DescribeRequirements(const int32 QueryIndex) const
	{
		FString Description;
		for (int32 PresenceIndex = 0; PresenceIndex < NumPresences; ++PresenceIndex)
		{
			Description += FString::Printf(TEXT("%s%s %s"), PresenceIndex == 0 ? TEXT("") : TEXT(", "), PresenceNames[PresenceIndex]
				, *DescribeElements(Model.Queries[QueryIndex].Requirements.Masks[PresenceIndex]));
		}
		return Description;
	}

	/** @param QueryIndex The query the mismatch is about, or INDEX_NONE. */
	void Fail(const int32 QueryIndex, const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			const FString Where = bCleanedUp ? FString(TEXT("after the cleanup")) : FString::Printf(TEXT("step %d"), StepIndex);
			const FString Query = QueryIndex == INDEX_NONE ? FString()
				: FString::Printf(TEXT(", query %d (%s)"), QueryIndex, *DescribeRequirements(QueryIndex));
			Result.Mismatch = FString::Printf(TEXT("seed %d, %s%s: %s"), Seed, *Where, *Query, *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	const UScriptStruct* ElementTypes[NumElements];
	/** The shared fragments entities are given, indexed by EElement and by value. */
	FSharedStruct SharedFragments[NumElements][NumSharedValues];
	/** The const shared fragments entities are given, indexed by EElement and by value. */
	FConstSharedStruct ConstSharedFragments[NumElements][NumSharedValues];
	FMassEntityQuery Queries[NumQueries];
	/** Every archetype of the entity manager, in the order they were created in. */
	TArray<FArchetype> Archetypes;
	/** The index in Archetypes of the archetype of each composition. */
	TMap<FElementMask, int32> ArchetypeIndices;
	/** Per query, by the index in Archetypes, whether the archetype had never held an entity when the query collected it. */
	TBitArray<> ArchetypesCollectedEmpty[NumQueries];
	FQueryMatchingModel Model;
	FRandomStream RandomStream;
	/** The entities that are not destroyed, for picking by index. */
	TArray<FMassEntityHandle> LiveHandles;
	FQueryMatchingRunResult Result;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastEntityId = 0;
	/** The (kind, presence) cell, as the kind times NumPresences plus the presence, that GiveNewRequirements starts its search at. */
	int32 NextCellIndex = 0;
	bool bCleanedUp = false;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::QueryMatchingModel
