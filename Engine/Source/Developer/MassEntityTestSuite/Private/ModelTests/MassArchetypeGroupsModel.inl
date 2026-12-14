// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Logging/LogScopedVerbosityOverride.h"
#include "Mass/ArchetypeGroup.h"
#include "Mass/ArchetypeGroupCommands.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityUtils.h"
#include "Mass/ExecutionContext.h"
#include "MassLogging.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"

//-----------------------------------------------------------------------------
// Model-based test of archetype groups: of UE::Mass::FArchetypeGroups as a value, of FArchetypeGroupHandle,
// and of the groups of entities as FMassEntityManager and FMassEntityQuery go by them.
// FGroupsRules states what an operation makes of a value, FEntityRules what an operation makes of the entities.
// FArchetypeGroupsDriver applies a seeded random sequence of operations to a few values and to an entity manager of its own,
// and reports the first value or entity that disagrees with the rules.
// The model always follows the reference rules, and it is all the driver goes by, so every variant generates the sequence Reference does.
// A variant only changes what is expected of the operation at hand.
// Known-bad variants that share a mismatch label are told from Reference, not from each other: the control shows that the comparison
// named with a variant reports it.
// A run depends on no other test: the driver has an entity manager of its own, and group types are registered per entity manager.
// It silences LogMass while it groups under handles that are not valid, and gives the verbosity back after that step.
//
// Some rules pin what the code does today and are no contract; a change of the engine there is a reason to change the rule:
// - the order of ids as signed numbers, and the hash of a group handle and of a value leaving out the type of an id ordered before 0
// - a value taking a group of the invalid id, whose type then has an id that is not valid
// - everything about a value with a free slot at its end: what removing and shrinking make of it, that it is not shrunk,
//   and that it is not equal to a value of the same ids and other slots, which it hashes like;
//   no operation of a value leaves that state and the driver makes it through the container, so no caller of the operations can see it,
//   and the variants and coverage rows that name a free slot at the end say something of the container alone
//
// The rules of a value, which holds at most one group id per group type, in one slot per type up to the last slot it has:
// - adding a group gives its type that id, whether or not the type had one, and gives the value slots up to that type
// - removing a type that has no id changes nothing; removing one that has frees its slot,
//   and when that was the last slot the value has, the value drops every free slot at its end
// - no operation of a value leaves a free slot at its end, so the driver frees last slots through the container itself;
//   a value with a free slot at its end is not shrunk, and shrinking drops those slots
// - a type has an id when its slot holds one, the invalid id included; a type without one reads as the invalid id
// - two values are equal when they have the same ids for the same types and the same number of slots
// - two values hash alike when they have the same ids for the same types, whatever their slots;
//   an id of FirstIdOrderedAsNegative or more is hashed without its type, so values that only differ in the type of such an id hash alike too;
//   whether other values hash apart is no rule: every seed only has to see values that differ in one id, or in the type of one low id, hash apart
// - the copying forms of adding and removing give what the in place forms make of a copy, and leave the value they are called on as it is
// - a group handle is valid when its type and its id are; handles are ordered by type, then by id,
//   and ids are ordered as signed numbers: one of FirstIdOrderedAsNegative or more comes before 0
//
// The rules of entities:
// - a group type is registered once per name, and types are numbered in the order of registration
// - an entity has at most one group per type; putting it into a group replaces its group of that type and leaves the other types alone
// - a group handle that is not valid groups nothing
// - a flushed command batch gives each entity, per type, the group with the highest id of those it was filed under, ids ordered as signed numbers
// - removing an entity from a type it has no group of changes nothing
// - no change of groups changes the fragment values of an entity, and no change of tags changes its groups
// - two entities share an archetype when they have the same tags and the same groups, and only then;
//   an entity without groups is in the archetype created for its tags
// - a query grouped by one type visits the archetypes in the order of their ids of that type, by default ascending as signed numbers,
//   with an archetype that has no group of the type ordered as the invalid id is: before 0 and after every id of FirstIdOrderedAsNegative or more
//   (FMassEntityQuery::GroupBy and FMassEntityQuery::SortArchetypes; the order among archetypes of one id is not stated)
//
// Not covered: queries grouped by more than one type, FArchetypeGroupHandle::UpdateID, group types that are not valid given to a value,
// commands filed under handles that are not valid or for entities destroyed before the flush, reserved entities, observers,
// the warning logged for a handle that is not valid, entity handles that are not valid or no longer live, archetype handles and
// collections that are not valid, groupings that name no entity, FMassEntityQuery::ResetGrouping.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ArchetypeGroupsModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 4000;

/** The values the driver keeps and compares with each other. */
constexpr int32 NumValues = 5;
/** The group types a value is given ids for: the identifiers from 0 up. */
constexpr int32 MaxGroupTypes = 8;
/**
 * The types a value is asked about: the ones it is given ids for, one past them, which no value has a slot for,
 * and the type that is not valid.
 */
constexpr int32 NumProbedTypes = MaxGroupTypes + 2;
constexpr int32 ProbeOfTypePastSlots = MaxGroupTypes;
constexpr int32 ProbeOfInvalidType = MaxGroupTypes + 1;

/** The id a type without a group reads as, and the identifier of the type that is not valid. */
constexpr uint32 InvalidGroupId = 0xFFFFFFFF;
/** Ids from this one up are ordered before 0, and hashed without their group type. */
constexpr uint32 FirstIdOrderedAsNegative = 0x80000000;
/** How far an id of FirstIdOrderedAsNegative or more is below the number it is made of, in the order of ids. */
constexpr int64 OffsetOfIdsOrderedAsNegative = 0x100000000;
/** The valid ids groups are made of: a few low ones, the last one ordered after 0, the first ordered before it, and the highest. */
constexpr uint32 LastIdOrderedAfterZero = FirstIdOrderedAsNegative - 1;
constexpr uint32 HighestValidGroupId = InvalidGroupId - 1;
constexpr uint32 GroupIdChoices[] = { 0, 1, 2, 77, LastIdOrderedAfterZero, FirstIdOrderedAsNegative, HighestValidGroupId };
/** The ids up to this place of GroupIdChoices are picked more often than the rest, so that groups are shared. */
constexpr int32 NumCommonGroupIds = 3;

/** The group types entities are grouped by. */
constexpr int32 NumEntityGroupTypes = 3;
constexpr const TCHAR* EntityGroupTypeNames[NumEntityGroupTypes] = { TEXT("ArchetypeGroupsModelFirst"), TEXT("ArchetypeGroupsModelSecond")
	, TEXT("ArchetypeGroupsModelThird") };
constexpr int32 NumTags = 2;
/** One archetype without groups per set of tags: bit N of its index says whether it has tag N. */
constexpr int32 NumBaseArchetypes = 1 << NumTags;
constexpr int32 MaxLiveEntities = 60;
constexpr int32 MaxCreatedPerStep = 8;
constexpr int32 MaxDestroyedPerStep = 6;
/** The most entities one grouping names, before handles are repeated. */
constexpr int32 MaxEntitiesPerGrouping = 6;
/** The fewest and the most filings of one command batch. */
constexpr int32 MinFilingsPerFlush = 2;
constexpr int32 MaxFilingsPerFlush = 5;

/**
 * What the bytes of an element of FTestFragment_Large are made of: the token times the first, and the place of the byte times
 * the second plus twice the token over LargeByteHighTokenStep, so that no two places and no two tokens below LargeTokenEnd give the same bytes.
 */
constexpr int32 LargeByteTokenFactor = 7;
constexpr int32 LargeBytePlaceFactor = 13;
constexpr int32 LargeByteHighTokenStep = 256;
constexpr int32 LargeTokenEnd = 32768;
static_assert(MaxEntitiesPerGrouping <= MaxCreatedPerStep && NumStepsPerSeed * MaxCreatedPerStep < LargeTokenEnd
	, "A step makes at most MaxCreatedPerStep tokens, and every token of a run is told from the others by its bytes.");

/** The end of the range every roll is in: a share is a chance in percent. */
constexpr int32 RollEnd = 100;
/** The chance, in percent, that a step works on the values and not on the entities. */
constexpr int32 ValueStepShare = 50;

/**
 * A step on the values rolls a number in [0, RollEnd) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range compares two group handles.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 ValueRollEndAddInPlace = 18;
constexpr int32 ValueRollEndAddCopy = 30;
constexpr int32 ValueRollEndRemoveInPlace = 42;
constexpr int32 ValueRollEndRemoveCopy = 53;
constexpr int32 ValueRollEndShrink = 61;
constexpr int32 ValueRollEndFreeSlot = 70;
constexpr int32 ValueRollEndCopyAssign = 74;
constexpr int32 ValueRollEndMoveAssign = 77;
constexpr int32 ValueRollEndRebuild = 83;
constexpr int32 ValueRollEndRetype = 89;
constexpr int32 ValueRollEndReset = 91;

/** The chance, in percent, that a group is added for a type the value has an id for, when it has one. */
constexpr int32 AddPresentTypeShare = 35;
/** The chance, in percent, that a group added for a type that has an id is of that id. */
constexpr int32 AddSameIdShare = 30;
/** The chance, in percent, that a group a value is given is of the invalid id. */
constexpr int32 AddInvalidIdShare = 6;
/** The chance, in percent, that a removal is of the highest type the value has an id for, when it has one. */
constexpr int32 RemoveHighestTypeShare = 35;
/** The chance, in percent, that a removal is of any type the value has an id for, when it has one. */
constexpr int32 RemovePresentTypeShare = 40;
/** The chance, in percent, that the slot the driver frees is the one of the highest type the value has an id for. */
constexpr int32 FreeHighestSlotShare = 55;
/** The chance, in percent, that the second of two group handles compared is made of the type and the id of the first. */
constexpr int32 SameHandleShare = 25;
/** The chance, in percent, that a group is of one of the first NumCommonGroupIds ids. */
constexpr int32 CommonGroupIdShare = 60;

/**
 * A step on the entities rolls a number in [0, RollEnd) and runs the operation whose band holds it; the rest of the range runs a query.
 * Without entities every band but the first creates some, and at MaxLiveEntities a roll in the first band destroys some.
 */
constexpr int32 EntityRollEndCreate = 9;
constexpr int32 EntityRollEndDestroy = 14;
constexpr int32 EntityRollEndGroup = 44;
constexpr int32 EntityRollEndFlush = 56;
constexpr int32 EntityRollEndGroupInvalid = 60;
constexpr int32 EntityRollEndRemove = 78;
constexpr int32 EntityRollEndToggleTag = 87;
constexpr int32 EntityRollEndSetValue = 91;

/** The chance, in percent, that a grouping repeats handles. */
constexpr int32 RepeatedHandlesShare = 30;
/** The chance, in percent, that a filing of a command batch is of the type and the entities of the one before it, under another id. */
constexpr int32 RefiledShare = 50;
/** The chance, in percent, that a handle that is not valid has an id that is not, with a type that is. */
constexpr int32 InvalidIdShare = 70;
/** The chance, in percent, that a removal is of a type the entity has a group of, when it has one. */
constexpr int32 RemovePresentGroupShare = 75;
/** The chance, in percent, that a query is the one the driver keeps, and not a new one. */
constexpr int32 KeptQueryShare = 40;
/** The chance, in percent, that a new query is in descending order. */
constexpr int32 DescendingQueryShare = 50;

/** What the model says of one value: the id of each type that has one, and how many slots the value has. */
struct FModelGroups
{
	TOptional<uint32> Ids[MaxGroupTypes];
	/** One slot per type from 0 up; a slot of a type without an id is free. */
	int32 NumSlots = 0;

	/** @return the number of slots up to the last one that holds an id. */
	int32 CountUsedSlots() const
	{
		int32 NumUsedSlots = 0;
		for (int32 Type = 0; Type < MaxGroupTypes; ++Type)
		{
			NumUsedSlots = Ids[Type].IsSet() ? Type + 1 : NumUsedSlots;
		}
		return NumUsedSlots;
	}

	int32 CountIds() const
	{
		int32 NumIds = 0;
		for (const TOptional<uint32>& Id : Ids)
		{
			NumIds += Id.IsSet() ? 1 : 0;
		}
		return NumIds;
	}

	bool HasFreeSlotsAtEnd() const
	{
		return NumSlots > CountUsedSlots();
	}

	/** @return whether a slot below the last one that holds an id is free. */
	bool HasFreeSlotsInside() const
	{
		return CountIds() < CountUsedSlots();
	}

	bool HasSameIds(const FModelGroups& Other) const
	{
		for (int32 Type = 0; Type < MaxGroupTypes; ++Type)
		{
			if (Ids[Type] != Other.Ids[Type])
			{
				return false;
			}
		}
		return true;
	}

	bool operator==(const FModelGroups& Other) const
	{
		return NumSlots == Other.NumSlots && HasSameIds(Other);
	}

	FString Describe() const
	{
		FString Description = TEXT("{");
		for (int32 Type = 0; Type < MaxGroupTypes; ++Type)
		{
			if (Ids[Type].IsSet())
			{
				Description += FString::Printf(TEXT(" %d:%u"), Type, *Ids[Type]);
			}
		}
		return Description + FString::Printf(TEXT(" | %d slots }"), NumSlots);
	}
};

enum class EArchetypeGroupsModelVariant : uint8
{
	Reference,
	/** Known-bad: adding a group for a type that has an id keeps the id it has. */
	AddKeepsPresentId,
	/** Known-bad: removing a type leaves the value as it is. */
	RemoveKeepsType,
	/** Known-bad: removing the type of the last slot leaves the free slots at the end. */
	RemoveOfLastKeepsSlots,
	/** Known-bad, of a value with a free slot at its end: removing a type that has an id drops those slots, whichever slot the type had. */
	RemoveAlwaysShrinks,
	/** Known-bad, of a value with a free slot at its end: shrinking leaves those slots. */
	ShrinkKeepsSlots,
	/** Known-bad, of a value with a free slot at its end: values with the same ids are equal whatever their number of slots. */
	EqualityIgnoresSlots,
	/** Known-bad, of a value with a free slot at its end: values with the same ids and other numbers of slots hash apart. */
	HashesDifferWithSlots,
	/** Departs from a pinned rule: values that only differ in the type of an id of FirstIdOrderedAsNegative or more hash apart. */
	HashTellsTypesOfHighIds,
	/** Known-bad: the copying form of adding changes the value it is called on as well. */
	CopyingAddChangesSource,
	/** Departs from a pinned rule: a type whose slot holds the invalid id has no id. */
	TypeWithInvalidIdIsAbsent,
	/** Departs from a pinned rule: group handles of one type are ordered by their ids as unsigned numbers. */
	HandlesOrderIdsUnsigned,
	/** Known-bad: an entity put into a group it was not in loses its groups of other types. */
	GroupingDropsOtherTypes,
	/** Known-bad: a change of tags drops the groups of the entity. */
	TagChangeDropsGroups,
	/** Known-bad: an entity whose groups change has its fragments reset. */
	GroupChangeResetsFragments,
	/** Known-bad: entities with the same tags and groups of the same types share an archetype whatever the ids. */
	ArchetypesIgnoreGroupIds,
	/** Known-bad: an entity whose last group is removed is not in the archetype created for its tags. */
	LastGroupRemovedKeepsOwnArchetype,
	/** Known-bad: grouping under a handle of a valid type and the invalid id removes the entity from its group of that type. */
	GroupingUnderInvalidIdRemovesGroup,
	/** Known-bad: of the ids of one type an entity is filed under in a command batch, the one filed last is kept. */
	CommandAppliesInFilingOrder,
	/** Departs from a pinned rule: of the ids of one type an entity is filed under in a command batch, the highest unsigned one is kept. */
	CommandOrdersIdsUnsigned,
	/** Departs from a pinned rule: a grouped query orders ids as unsigned numbers, with the archetypes without a group of the type last. */
	IterationOrdersIdsUnsigned,
	/** Known-bad: a grouped query given a descending order visits in the ascending one. */
	DescendingOrderIgnored,
	MAX
};
/** The first of the variants that change what is expected of entities; the ones before it change what is expected of values and handles. */
constexpr EArchetypeGroupsModelVariant FirstEntityVariant = EArchetypeGroupsModelVariant::GroupingDropsOtherTypes;

struct FKnownBadVariant
{
	EArchetypeGroupsModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch the comparison of what the variant gets wrong reports. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInSource = TEXT("source value: expected ");
constexpr const TCHAR* MismatchInSourceSlots = TEXT("source slots: expected ");
constexpr const TCHAR* MismatchInIds = TEXT("group ids: expected ");
constexpr const TCHAR* MismatchInShrunk = TEXT("shrunk state: expected ");
constexpr const TCHAR* MismatchInEquality = TEXT("equality: expected ");
constexpr const TCHAR* MismatchInHash = TEXT("hash: expected ");
constexpr const TCHAR* MismatchInHandle = TEXT("group handle: expected ");
constexpr const TCHAR* MismatchInLiveEntities = TEXT("live entities: expected ");
constexpr const TCHAR* MismatchInEntityTags = TEXT("entity tags: expected ");
constexpr const TCHAR* MismatchInEntityGroups = TEXT("entity groups: expected ");
constexpr const TCHAR* MismatchInFragmentValues = TEXT("fragment values: expected ");
constexpr const TCHAR* MismatchInArchetypeGroups = TEXT("archetype groups: expected ");
constexpr const TCHAR* MismatchInArchetypeSharing = TEXT("archetype sharing: expected ");
constexpr const TCHAR* MismatchInVisitedEntities = TEXT("visited entities: expected ");
constexpr const TCHAR* MismatchInIterationOrder = TEXT("iteration order: expected ");
constexpr const TCHAR* MismatchInChunks = TEXT("visited chunks: expected ");
constexpr const TCHAR* MismatchInDriver = TEXT("driver bookkeeping: expected ");
constexpr const TCHAR* MismatchInGroupsOfMove = TEXT("groups of a move: expected ");
constexpr const TCHAR* MismatchInGroupTypes = TEXT("registered types: expected ");
constexpr const TCHAR* MismatchInConfiguration = TEXT("configuration: expected ");
constexpr const TCHAR* MismatchInPrecondition = TEXT("precondition: expected ");
constexpr const TCHAR* MismatchInReferenceRules = TEXT("reference rules: expected ");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EArchetypeGroupsModelVariant::AddKeepsPresentId, TEXT("whose added group keeps the id its type has"), MismatchInIds },
	{ EArchetypeGroupsModelVariant::RemoveKeepsType, TEXT("whose removal leaves the type"), MismatchInIds },
	{ EArchetypeGroupsModelVariant::RemoveOfLastKeepsSlots, TEXT("whose removal from the last slot keeps the free slots"), MismatchInShrunk },
	{ EArchetypeGroupsModelVariant::RemoveAlwaysShrinks, TEXT("whose removal from any slot drops the free slots at the end"), MismatchInShrunk },
	{ EArchetypeGroupsModelVariant::ShrinkKeepsSlots, TEXT("whose shrinking keeps the free slots"), MismatchInShrunk },
	{ EArchetypeGroupsModelVariant::EqualityIgnoresSlots, TEXT("whose values are equal whatever their slots"), MismatchInEquality },
	{ EArchetypeGroupsModelVariant::HashesDifferWithSlots, TEXT("whose values hash apart by their slots"), MismatchInHash },
	{ EArchetypeGroupsModelVariant::HashTellsTypesOfHighIds, TEXT("whose hash tells the types of high ids apart"), MismatchInHash },
	{ EArchetypeGroupsModelVariant::CopyingAddChangesSource, TEXT("whose copying addition changes the value it is called on"), MismatchInSource },
	{ EArchetypeGroupsModelVariant::TypeWithInvalidIdIsAbsent, TEXT("whose types holding the invalid id have none"), MismatchInIds },
	{ EArchetypeGroupsModelVariant::HandlesOrderIdsUnsigned, TEXT("ordering the ids of group handles as unsigned numbers"), MismatchInHandle },
	{ EArchetypeGroupsModelVariant::GroupingDropsOtherTypes, TEXT("whose grouping drops the groups of other types"), MismatchInEntityGroups },
	{ EArchetypeGroupsModelVariant::TagChangeDropsGroups, TEXT("whose change of tags drops the groups"), MismatchInEntityGroups },
	{ EArchetypeGroupsModelVariant::GroupChangeResetsFragments, TEXT("whose change of groups resets the fragments"), MismatchInFragmentValues },
	{ EArchetypeGroupsModelVariant::ArchetypesIgnoreGroupIds, TEXT("whose archetypes are shared whatever the group ids")
		, MismatchInArchetypeSharing },
	{ EArchetypeGroupsModelVariant::LastGroupRemovedKeepsOwnArchetype
		, TEXT("whose entities do not return to the archetype without groups"), MismatchInArchetypeSharing },
	{ EArchetypeGroupsModelVariant::GroupingUnderInvalidIdRemovesGroup, TEXT("whose grouping under the invalid id removes the group of the type")
		, MismatchInEntityGroups },
	{ EArchetypeGroupsModelVariant::CommandAppliesInFilingOrder, TEXT("whose command batch keeps the id filed last"), MismatchInEntityGroups },
	{ EArchetypeGroupsModelVariant::CommandOrdersIdsUnsigned, TEXT("whose command batch keeps the highest unsigned id"), MismatchInEntityGroups },
	{ EArchetypeGroupsModelVariant::IterationOrdersIdsUnsigned, TEXT("whose grouped query orders ids as unsigned numbers")
		, MismatchInIterationOrder },
	{ EArchetypeGroupsModelVariant::DescendingOrderIgnored, TEXT("whose grouped query ignores a descending order"), MismatchInIterationOrder },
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
constexpr int32 NumKnownBadVariants = static_cast<int32>(EArchetypeGroupsModelVariant::MAX) - 1;
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == NumKnownBadVariants && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

constexpr const TCHAR* MismatchLabels[] = { MismatchInSource, MismatchInSourceSlots, MismatchInIds, MismatchInShrunk, MismatchInEquality
	, MismatchInHash, MismatchInHandle, MismatchInLiveEntities, MismatchInEntityTags, MismatchInEntityGroups, MismatchInFragmentValues
	, MismatchInArchetypeGroups, MismatchInArchetypeSharing, MismatchInVisitedEntities, MismatchInIterationOrder, MismatchInChunks
	, MismatchInDriver, MismatchInGroupsOfMove, MismatchInGroupTypes, MismatchInConfiguration, MismatchInPrecondition
	, MismatchInReferenceRules };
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

/** @return whether Text holds Label, letter case included. */
inline bool IsReportedAs(const FString& Text, const TCHAR* const Label)
{
	return Text.Contains(Label, ESearchCase::CaseSensitive);
}

/** @return the place of an id in the order of ids: the number it is made of, less OffsetOfIdsOrderedAsNegative from FirstIdOrderedAsNegative up. */
constexpr int64 RankId(const uint32 Id, const bool bAsUnsigned)
{
	return (Id >= FirstIdOrderedAsNegative && !bAsUnsigned) ? static_cast<int64>(Id) - OffsetOfIdsOrderedAsNegative : static_cast<int64>(Id);
}
static_assert(RankId(FirstIdOrderedAsNegative, false) < RankId(InvalidGroupId, false) && RankId(InvalidGroupId, false) < RankId(0, false)
	, "The ids ordered before 0 start with FirstIdOrderedAsNegative and end with the invalid id.");

enum class EHashExpectation : uint8
{
	Alike,
	Apart,
	Unchecked
};

/** What the rules make of a value. */
struct FGroupsRules
{
	static FModelGroups Add(const EArchetypeGroupsModelVariant Variant, FModelGroups Value, const int32 Type, const uint32 Id)
	{
		const bool bKeepsId = Variant == EArchetypeGroupsModelVariant::AddKeepsPresentId && Value.Ids[Type].IsSet();
		if (!bKeepsId)
		{
			Value.Ids[Type] = Id;
		}
		Value.NumSlots = FMath::Max(Value.NumSlots, Type + 1);
		return Value;
	}

	static FModelGroups Remove(const EArchetypeGroupsModelVariant Variant, FModelGroups Value, const int32 Type)
	{
		if (Type >= MaxGroupTypes || !Value.Ids[Type].IsSet() || Variant == EArchetypeGroupsModelVariant::RemoveKeepsType)
		{
			return Value;
		}
		const bool bWasInLastSlot = Type == Value.NumSlots - 1;
		Value.Ids[Type].Reset();
		const bool bDropsFreeSlots = Variant == EArchetypeGroupsModelVariant::RemoveAlwaysShrinks
			|| (bWasInLastSlot && Variant != EArchetypeGroupsModelVariant::RemoveOfLastKeepsSlots);
		if (bDropsFreeSlots)
		{
			Value.NumSlots = Value.CountUsedSlots();
		}
		return Value;
	}

	static FModelGroups Shrink(const EArchetypeGroupsModelVariant Variant, FModelGroups Value)
	{
		if (Variant != EArchetypeGroupsModelVariant::ShrinkKeepsSlots)
		{
			Value.NumSlots = Value.CountUsedSlots();
		}
		return Value;
	}

	/** What the driver's access to the container makes of a value: the slot is freed and every slot stays. */
	static FModelGroups FreeSlot(FModelGroups Value, const int32 Type)
	{
		Value.Ids[Type].Reset();
		return Value;
	}

	/** @param Probe A place of the types a value is asked about: only the first MaxGroupTypes can have an id. */
	static bool HasId(const EArchetypeGroupsModelVariant Variant, const FModelGroups& Value, const int32 Probe)
	{
		if (Probe >= MaxGroupTypes || !Value.Ids[Probe].IsSet())
		{
			return false;
		}
		return Variant != EArchetypeGroupsModelVariant::TypeWithInvalidIdIsAbsent || *Value.Ids[Probe] != InvalidGroupId;
	}

	static uint32 GetId(const FModelGroups& Value, const int32 Probe)
	{
		return (Probe < MaxGroupTypes && Value.Ids[Probe].IsSet()) ? *Value.Ids[Probe] : InvalidGroupId;
	}

	static bool IsShrunk(const FModelGroups& Value)
	{
		return !Value.HasFreeSlotsAtEnd();
	}

	static bool AreEqual(const EArchetypeGroupsModelVariant Variant, const FModelGroups& A, const FModelGroups& B)
	{
		return A.HasSameIds(B) && (A.NumSlots == B.NumSlots || Variant == EArchetypeGroupsModelVariant::EqualityIgnoresSlots);
	}

	/** @return the ids of a value in the order of their types. */
	static TArray<uint32, TInlineAllocator<MaxGroupTypes>> ListIds(const FModelGroups& Value)
	{
		TArray<uint32, TInlineAllocator<MaxGroupTypes>> Ids;
		for (const TOptional<uint32>& Id : Value.Ids)
		{
			if (Id.IsSet())
			{
				Ids.Add(*Id);
			}
		}
		return Ids;
	}

	/** @return whether the ids of A and B, in the order of their types, are the same once the type of every high id is left out. */
	static bool HaveSameIdsButForTypesOfHighIds(const FModelGroups& A, const FModelGroups& B)
	{
		int32 TypeOfA = 0;
		int32 TypeOfB = 0;
		while (true)
		{
			while (TypeOfA < MaxGroupTypes && !A.Ids[TypeOfA].IsSet())
			{
				++TypeOfA;
			}
			while (TypeOfB < MaxGroupTypes && !B.Ids[TypeOfB].IsSet())
			{
				++TypeOfB;
			}
			if (TypeOfA == MaxGroupTypes || TypeOfB == MaxGroupTypes)
			{
				return TypeOfA == TypeOfB;
			}
			const uint32 IdOfA = *A.Ids[TypeOfA];
			if (IdOfA != *B.Ids[TypeOfB] || (TypeOfA != TypeOfB && IdOfA < FirstIdOrderedAsNegative))
			{
				return false;
			}
			++TypeOfA;
			++TypeOfB;
		}
	}

	/** @return what the hashes of A and B have to be: values the rules do not make hash alike are left unchecked. */
	static EHashExpectation ExpectOfHashes(const EArchetypeGroupsModelVariant Variant, const FModelGroups& A, const FModelGroups& B)
	{
		if (!HaveSameIdsButForTypesOfHighIds(A, B))
		{
			return EHashExpectation::Unchecked;
		}
		const bool bHasSameIds = A.HasSameIds(B);
		const bool bApartBySlots = Variant == EArchetypeGroupsModelVariant::HashesDifferWithSlots && bHasSameIds && A.NumSlots != B.NumSlots;
		const bool bApartByTypes = Variant == EArchetypeGroupsModelVariant::HashTellsTypesOfHighIds && !bHasSameIds;
		return (bApartBySlots || bApartByTypes) ? EHashExpectation::Apart : EHashExpectation::Alike;
	}
};

/** A group handle as the model states it: the identifier of its type and its id. */
struct FModelHandle
{
	uint32 Type = InvalidGroupId;
	uint32 Id = InvalidGroupId;

	bool IsValid() const
	{
		return Type != InvalidGroupId && Id != InvalidGroupId;
	}

	bool operator==(const FModelHandle& Other) const
	{
		return Type == Other.Type && Id == Other.Id;
	}

	bool IsBefore(const EArchetypeGroupsModelVariant Variant, const FModelHandle& Other) const
	{
		const bool bAsUnsigned = Variant == EArchetypeGroupsModelVariant::HandlesOrderIdsUnsigned;
		return Type < Other.Type || (Type == Other.Type && RankId(Id, bAsUnsigned) < RankId(Other.Id, bAsUnsigned));
	}
};

enum class EValueOp : uint8
{
	AddInPlace,
	AddCopy,
	RemoveInPlace,
	RemoveCopy,
	Shrink,
	/** The driver frees the slot of a type through the container, which leaves every slot. */
	FreeSlot,
	CopyAssign,
	/** A copy of the source is moved into the target. */
	MoveAssign,
	/** The target is built from nothing by adding the groups of the source in a shuffled order. */
	Rebuild,
	/** The target is a copy of the source with the id of one type moved to a type that has none, between the same neighbours. */
	Retype,
	Reset,
	MAX
};

/** One operation on the values. */
struct FValueOp
{
	EValueOp Kind = EValueOp::Reset;
	/** The value the operation reads, and the one it changes when it is not a copying one. */
	int32 Source = 0;
	/** The value a copying operation writes; never the source. */
	int32 Target = 0;
	int32 Type = 0;
	/** The type Retype moves the id to. */
	int32 OtherType = 0;
	uint32 Id = 0;
	/** The order Rebuild adds the types of the source in. */
	TArray<int32, TInlineAllocator<MaxGroupTypes>> TypeOrder;

	/** @return whether the operation writes Target and has to leave Source as it is. */
	bool IsCopying() const
	{
		switch (Kind)
		{
		case EValueOp::AddCopy:
		case EValueOp::RemoveCopy:
		case EValueOp::CopyAssign:
		case EValueOp::MoveAssign:
		case EValueOp::Rebuild:
		case EValueOp::Retype:
			return true;
		default:
			return false;
		}
	}

	FString Describe() const
	{
		constexpr const TCHAR* Names[] = { TEXT("add in place"), TEXT("copying add"), TEXT("remove in place"), TEXT("copying remove"), TEXT("shrink")
			, TEXT("free slot"), TEXT("copy"), TEXT("move"), TEXT("rebuild"), TEXT("retype"), TEXT("reset") };
		static_assert(UE_ARRAY_COUNT(Names) == static_cast<int32>(EValueOp::MAX), "Every operation has a name.");
		return FString::Printf(TEXT("%s of value %d into %d, type %d, other type %d, id %u"), Names[static_cast<int32>(Kind)], Source, Target, Type
			, OtherType, Id);
	}
};

/** The values the model keeps. */
struct FModelValues
{
	FModelGroups Values[NumValues];

	/** Applies Op by the rules of Variant. */
	void Apply(const EArchetypeGroupsModelVariant Variant, const FValueOp& Op)
	{
		const FModelGroups Source = Values[Op.Source];
		switch (Op.Kind)
		{
		case EValueOp::AddInPlace:
			Values[Op.Source] = FGroupsRules::Add(Variant, Source, Op.Type, Op.Id);
			break;
		case EValueOp::AddCopy:
			Values[Op.Target] = FGroupsRules::Add(Variant, Source, Op.Type, Op.Id);
			if (Variant == EArchetypeGroupsModelVariant::CopyingAddChangesSource)
			{
				Values[Op.Source] = Values[Op.Target];
			}
			break;
		case EValueOp::RemoveInPlace:
			Values[Op.Source] = FGroupsRules::Remove(Variant, Source, Op.Type);
			break;
		case EValueOp::RemoveCopy:
			Values[Op.Target] = FGroupsRules::Remove(Variant, Source, Op.Type);
			break;
		case EValueOp::Shrink:
			Values[Op.Source] = FGroupsRules::Shrink(Variant, Source);
			break;
		case EValueOp::FreeSlot:
			Values[Op.Source] = FGroupsRules::FreeSlot(Source, Op.Type);
			break;
		case EValueOp::CopyAssign:
		case EValueOp::MoveAssign:
			Values[Op.Target] = Source;
			break;
		case EValueOp::Rebuild:
			Values[Op.Target] = FModelGroups();
			for (const int32 Type : Op.TypeOrder)
			{
				Values[Op.Target] = FGroupsRules::Add(Variant, Values[Op.Target], Type, *Source.Ids[Type]);
			}
			break;
		case EValueOp::Retype:
			Values[Op.Target] = FGroupsRules::Add(Variant, FGroupsRules::Remove(Variant, Source, Op.Type), Op.OtherType, Op.Id);
			break;
		case EValueOp::Reset:
			Values[Op.Source] = FModelGroups();
			break;
		default:
			checkNoEntry();
		}
	}
};

/** What one value answers. */
struct FObservedValue
{
	bool bHasId[NumProbedTypes] = {};
	uint32 Ids[NumProbedTypes] = {};
	bool bIsShrunk = false;
	uint32 Hash = 0;
	/** The hash of a copy made of the value. */
	uint32 HashOfCopy = 0;
};

/** What the values answer after an operation. */
struct FObservedValues
{
	FObservedValue Values[NumValues];
	/** Whether the value of the first index says it is equal to the one of the second; a value is compared with a copy made of it. */
	bool bEqual[NumValues][NumValues] = {};
};

/** What the model says of one entity. */
struct FModelEntity
{
	/** Bit N says whether the entity has tag N. */
	int32 TagMask = 0;
	TOptional<uint32> Groups[NumEntityGroupTypes];
	/** The token its fragments hold; 0 is the one GroupChangeResetsFragments expects after a change of groups. */
	int32 Token = 0;
	/** Set by a known-bad variant alone: the entity is expected in another archetype than the one created for its tags. */
	bool bKeptOutOfBaseArchetype = false;

	bool HasGroups() const
	{
		for (const TOptional<uint32>& Group : Groups)
		{
			if (Group.IsSet())
			{
				return true;
			}
		}
		return false;
	}

	/** @return the id the entity is ordered by for a type: the one of its group, or the invalid one without a group. */
	uint32 GetOrderedId(const int32 TypeIndex) const
	{
		return Groups[TypeIndex].IsSet() ? *Groups[TypeIndex] : InvalidGroupId;
	}

	bool HasSameGroups(const FModelEntity& Other) const
	{
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			if (Groups[TypeIndex] != Other.Groups[TypeIndex])
			{
				return false;
			}
		}
		return true;
	}

	FString Describe() const
	{
		FString Description = FString::Printf(TEXT("tags %d, token %d, groups"), TagMask, Token);
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			Description += Groups[TypeIndex].IsSet() ? FString::Printf(TEXT(" %d:%u"), TypeIndex, *Groups[TypeIndex]) : FString();
		}
		return Description;
	}
};

/** What tells the archetype of an entity from every other, by the rules of a variant. */
struct FArchetypeKey
{
	int32 TagMask = 0;
	bool bHasGroup[NumEntityGroupTypes] = {};
	uint32 Ids[NumEntityGroupTypes] = {};
	bool bKeptOutOfBaseArchetype = false;

	FArchetypeKey() = default;

	FArchetypeKey(const EArchetypeGroupsModelVariant Variant, const FModelEntity& Entity)
		: TagMask(Entity.TagMask)
		, bKeptOutOfBaseArchetype(Entity.bKeptOutOfBaseArchetype)
	{
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			bHasGroup[TypeIndex] = Entity.Groups[TypeIndex].IsSet();
			const bool bTellsId = bHasGroup[TypeIndex] && Variant != EArchetypeGroupsModelVariant::ArchetypesIgnoreGroupIds;
			Ids[TypeIndex] = bTellsId ? *Entity.Groups[TypeIndex] : 0;
		}
	}

	bool operator==(const FArchetypeKey& Other) const
	{
		bool bSame = TagMask == Other.TagMask && bKeptOutOfBaseArchetype == Other.bKeptOutOfBaseArchetype;
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			bSame &= bHasGroup[TypeIndex] == Other.bHasGroup[TypeIndex] && Ids[TypeIndex] == Other.Ids[TypeIndex];
		}
		return bSame;
	}

	friend uint32 GetTypeHash(const FArchetypeKey& Key)
	{
		uint32 Hash = HashCombine(::GetTypeHash(Key.TagMask), ::GetTypeHash(Key.bKeptOutOfBaseArchetype));
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			Hash = HashCombine(Hash, HashCombine(::GetTypeHash(Key.bHasGroup[TypeIndex]), ::GetTypeHash(Key.Ids[TypeIndex])));
		}
		return Hash;
	}

	FString Describe() const
	{
		FString Description = FString::Printf(TEXT("tags %d, groups"), TagMask);
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			Description += bHasGroup[TypeIndex] ? FString::Printf(TEXT(" %d:%u"), TypeIndex, Ids[TypeIndex]) : FString();
		}
		return Description + (bKeptOutOfBaseArchetype ? TEXT(", kept out of the archetype of its tags") : TEXT(""));
	}
};

enum class EEntityOp : uint8
{
	Create,
	Destroy,
	/** Entities are put into one group by a call of the entity manager. */
	Group,
	/** Entities are filed under groups in a command batch, which is flushed. */
	Flush,
	/** Entities are put into a group whose handle is not valid. */
	GroupInvalid,
	Remove,
	ToggleTag,
	SetValue,
	Visit,
	MAX
};

/** How a grouping names its entities. */
enum class EGroupingForm : uint8
{
	/** One call per handle, each given a view of that one handle. */
	HandleByHandle,
	/** One call given all handles. */
	Handles,
	/** One call given the collections the handles are sorted into. */
	Collections,
	MAX
};

/** A group and the entities filed under it. */
struct FFiling
{
	int32 TypeIndex = 0;
	uint32 Id = 0;
	TArray<FMassEntityHandle> Entities;
};

/** One operation on the entities. */
struct FEntityOp
{
	EEntityOp Kind = EEntityOp::Visit;
	/** The entities the operation names; for Create, the ones it made. */
	TArray<FMassEntityHandle> Entities;
	int32 TypeIndex = 0;
	uint32 Id = 0;
	/** For GroupInvalid, whether the type of the handle is the part that is not valid; the id is otherwise. */
	bool bInvalidType = false;
	EGroupingForm Form = EGroupingForm::Handles;
	/** The tag ToggleTag toggles, and the tags Create creates with. */
	int32 TagIndex = 0;
	int32 TagMask = 0;
	/** The token of the first entity created or given a value; each next one has the next token. */
	int32 FirstToken = 0;
	TArray<FFiling> Filings;
	/** For Visit: whether the query is the one the driver keeps, and whether it is in descending order. */
	bool bKeptQuery = false;
	bool bDescending = false;

	FString Describe() const
	{
		constexpr const TCHAR* Names[] = { TEXT("a creation"), TEXT("a destruction"), TEXT("a grouping"), TEXT("a flush"), TEXT("an invalid grouping")
			, TEXT("a removal"), TEXT("a tag change"), TEXT("a value change"), TEXT("a query") };
		static_assert(UE_ARRAY_COUNT(Names) == static_cast<int32>(EEntityOp::MAX), "Every operation has a name.");
		FString Description = FString::Printf(TEXT("%s of %d entities, type %d, id %u, form %d, tag %d, filings"), Names[static_cast<int32>(Kind)]
			, Entities.Num(), TypeIndex, Id, static_cast<int32>(Form), TagIndex);
		for (const FFiling& Filing : Filings)
		{
			Description += FString::Printf(TEXT(" %d:%u x%d"), Filing.TypeIndex, Filing.Id, Filing.Entities.Num());
		}
		return Description;
	}
};

/** What the rules make of the entities. */
struct FEntityRules
{
	static void Group(const EArchetypeGroupsModelVariant Variant, FModelEntity& Entity, const int32 TypeIndex, const uint32 Id)
	{
		const bool bChangesGroup = Entity.Groups[TypeIndex] != Id;
		if (!bChangesGroup)
		{
			return;
		}
		if (Variant == EArchetypeGroupsModelVariant::GroupingDropsOtherTypes)
		{
			for (TOptional<uint32>& Group : Entity.Groups)
			{
				Group.Reset();
			}
		}
		Entity.Groups[TypeIndex] = Id;
		if (Variant == EArchetypeGroupsModelVariant::GroupChangeResetsFragments)
		{
			Entity.Token = 0;
		}
	}

	/** @return whether a command batch keeps Id over IdKept, which was filed before it. */
	static bool IsKeptOverEarlierId(const EArchetypeGroupsModelVariant Variant, const uint32 Id, const uint32 IdKept)
	{
		if (Variant == EArchetypeGroupsModelVariant::CommandAppliesInFilingOrder)
		{
			return true;
		}
		const bool bAsUnsigned = Variant == EArchetypeGroupsModelVariant::CommandOrdersIdsUnsigned;
		return RankId(Id, bAsUnsigned) > RankId(IdKept, bAsUnsigned);
	}

	/** @return the entities Op leaves, by the rules of Variant. */
	static TMap<FMassEntityHandle, FModelEntity> Apply(const EArchetypeGroupsModelVariant Variant, TMap<FMassEntityHandle, FModelEntity> Entities
		, const FEntityOp& Op)
	{
		switch (Op.Kind)
		{
		case EEntityOp::Create:
			for (int32 Index = 0; Index < Op.Entities.Num(); ++Index)
			{
				FModelEntity& Entity = Entities.Add(Op.Entities[Index]);
				Entity.TagMask = Op.TagMask;
				Entity.Token = Op.FirstToken + Index;
			}
			break;
		case EEntityOp::Destroy:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				Entities.Remove(Handle);
			}
			break;
		case EEntityOp::Group:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				Group(Variant, Entities.FindChecked(Handle), Op.TypeIndex, Op.Id);
			}
			break;
		case EEntityOp::Flush:
			for (TPair<FMassEntityHandle, FModelEntity>& Pair : Entities)
			{
				for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
				{
					TOptional<uint32> IdKept;
					for (const FFiling& Filing : Op.Filings)
					{
						if (Filing.TypeIndex == TypeIndex && Filing.Entities.Contains(Pair.Key)
							&& (!IdKept.IsSet() || IsKeptOverEarlierId(Variant, Filing.Id, *IdKept)))
						{
							IdKept = Filing.Id;
						}
					}
					if (IdKept.IsSet())
					{
						Group(Variant, Pair.Value, TypeIndex, *IdKept);
					}
				}
			}
			break;
		case EEntityOp::GroupInvalid:
			if (Variant == EArchetypeGroupsModelVariant::GroupingUnderInvalidIdRemovesGroup && !Op.bInvalidType)
			{
				for (const FMassEntityHandle Handle : Op.Entities)
				{
					Entities.FindChecked(Handle).Groups[Op.TypeIndex].Reset();
				}
			}
			break;
		case EEntityOp::Remove:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				FModelEntity& Entity = Entities.FindChecked(Handle);
				if (!Entity.Groups[Op.TypeIndex].IsSet())
				{
					continue;
				}
				Entity.Groups[Op.TypeIndex].Reset();
				if (Variant == EArchetypeGroupsModelVariant::GroupChangeResetsFragments)
				{
					Entity.Token = 0;
				}
				Entity.bKeptOutOfBaseArchetype = Variant == EArchetypeGroupsModelVariant::LastGroupRemovedKeepsOwnArchetype && !Entity.HasGroups();
			}
			break;
		case EEntityOp::ToggleTag:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				FModelEntity& Entity = Entities.FindChecked(Handle);
				Entity.TagMask ^= 1 << Op.TagIndex;
				if (Variant == EArchetypeGroupsModelVariant::TagChangeDropsGroups)
				{
					for (TOptional<uint32>& Group : Entity.Groups)
					{
						Group.Reset();
					}
				}
			}
			break;
		case EEntityOp::SetValue:
			for (int32 Index = 0; Index < Op.Entities.Num(); ++Index)
			{
				Entities.FindChecked(Op.Entities[Index]).Token = Op.FirstToken + Index;
			}
			break;
		case EEntityOp::Visit:
			break;
		default:
			checkNoEntry();
		}
		return Entities;
	}

	/** @return whether a grouped query visits an archetype of IdOfNext before one of IdOfPrevious. */
	static bool IsVisitedBefore(const EArchetypeGroupsModelVariant Variant, const bool bDescending, const uint32 IdOfNext, const uint32 IdOfPrevious)
	{
		const bool bAsUnsigned = Variant == EArchetypeGroupsModelVariant::IterationOrdersIdsUnsigned;
		const int64 RankOfNext = RankId(IdOfNext, bAsUnsigned);
		const int64 RankOfPrevious = RankId(IdOfPrevious, bAsUnsigned);
		const bool bVisitsDescending = bDescending && Variant != EArchetypeGroupsModelVariant::DescendingOrderIgnored;
		return bVisitsDescending ? RankOfNext > RankOfPrevious : RankOfNext < RankOfPrevious;
	}
};

/** What the entity manager says of one handle. */
struct FObservedEntity
{
	bool bIsValid = false;
	FMassArchetypeHandle Archetype;
	bool bHasTag[NumTags] = {};
	/** Per group type, the handle the entity manager gives for the entity: whether it is of the type asked for, and its id. */
	bool bGroupIsOfType[NumEntityGroupTypes] = {};
	uint32 GroupIds[NumEntityGroupTypes] = {};
	/** Per group type, what the groups of the entity's archetype say. */
	bool bArchetypeHasGroup[NumEntityGroupTypes] = {};
	uint32 ArchetypeGroupIds[NumEntityGroupTypes] = {};
	bool bArchetypeGroupsAreShrunk = false;
	int32 Token = 0;
	FTestFragment_Large Large;
};

/** What a query visited: the entities of each chunk, in the order of the visit. */
struct FObservedVisit
{
	TArray<TArray<FMassEntityHandle>> Chunks;
};

/** What the generated sequence exercised: every count is of cases in which the engine and the model agreed. */
struct FArchetypeGroupsCoverage
{
	/**
	 * Per known-bad variant, indexed by the variant less one, the operations
	 * for which what the variant expects is reported as the mismatch named with it.
	 */
	int32 NumToldApart[NumKnownBadVariants] = {};
	/**
	 * The counts of additions and removals are indexed by whether the operation is the copying form.
	 * Additions for a type without an id whose slot is past the last one the value has.
	 */
	int32 NumAddsPastLastSlot[2] = {};
	/** Additions for a type without an id whose slot the value has. */
	int32 NumAddsIntoFreeSlot[2] = {};
	/** Additions for a type that has the id added. */
	int32 NumAddsOfPresentId[2] = {};
	/** Additions for a type that has another id. */
	int32 NumAddsOverOtherId[2] = {};
	int32 NumAddsOfInvalidId = 0;
	/** Removals of a type without an id whose slot the value has. */
	int32 NumRemovesOfFreeSlot[2] = {};
	/** Removals of a type whose slot is past the last one the value has. */
	int32 NumRemovesPastLastSlot[2] = {};
	/** Removals from the last slot of a value whose slot below it holds an id. */
	int32 NumRemovesFromLastSlot[2] = {};
	/** Removals from the last slot that drop a free slot below it as well. */
	int32 NumRemovesFromLastSlotAboveFreeSlot[2] = {};
	/** Removals of the only id of a value. */
	int32 NumRemovesOfOnlyId[2] = {};
	/** Removals of the only id of a value from a slot below the last one, which leave the value with slots and no id. */
	int32 NumRemovesOfOnlyIdBelowFreeSlots[2] = {};
	/** Removals from a slot below the last one of a value without free slots at its end. */
	int32 NumRemovesLeavingFreeSlot[2] = {};
	/** Removals of an id from a value with free slots at its end. */
	int32 NumRemovesBelowFreeSlotsAtEnd[2] = {};
	/** Shrinking of a value without a free slot. */
	int32 NumShrinksWithoutFreeSlots = 0;
	/** Shrinking of a value whose free slots are all below one that holds an id. */
	int32 NumShrinksWithFreeSlotsInsideAlone = 0;
	/** Shrinking of a value that has ids and free slots at its end. */
	int32 NumShrinksDroppingSlots = 0;
	/** Shrinking of a value that has free slots at its end and a free slot below one that holds an id. */
	int32 NumShrinksDroppingSlotsAboveFreeSlotInside = 0;
	/** Shrinking of a value that has two free slots or more at its end. */
	int32 NumShrinksDroppingSeveralSlots = 0;
	/** Shrinking of a value that has slots and no id. */
	int32 NumShrinksToNoSlots = 0;
	/** Slots the driver freed at the end of a value, and below a slot that holds an id. */
	int32 NumSlotsFreedAtEnd = 0;
	int32 NumSlotsFreedInside = 0;
	/** Copies, indexed by whether they move, of a value with a free slot at its end, and of one with a free slot below one that holds an id. */
	int32 NumCopiesWithFreeSlotsAtEnd[2] = {};
	int32 NumCopiesWithFreeSlotsInside[2] = {};
	/** Pairs of values without ids that have the same number of slots, one or more, and that have other numbers of slots. */
	int32 NumEqualPairsWithoutIds = 0;
	int32 NumPairsWithoutIdsDifferingInSlots = 0;
	/** Values rebuilt from two ids or more added in another order than that of their types, equal to their source. */
	int32 NumRebuildsInOtherOrder = 0;
	/** Values rebuilt from a source with a free slot below one that holds an id, equal to their source. */
	int32 NumRebuildsWithFreeSlotsInside = 0;
	/** Pairs of values that are equal and have an id. */
	int32 NumEqualPairs = 0;
	/** Pairs of equal values with a free slot below one that holds an id. */
	int32 NumEqualPairsWithFreeSlotsInside = 0;
	/** Pairs of equal values with a free slot at their end. */
	int32 NumEqualPairsWithFreeSlotsAtEnd = 0;
	/** Pairs of values that have the same ids, at least one, and other numbers of slots: not equal, hashing alike. */
	int32 NumPairsDifferingInSlotsAlone = 0;
	/** Pairs of values that differ in one id, and in the type of one id below FirstIdOrderedAsNegative, whose hashes differ. */
	int32 NumPairsDifferingInOneIdHashedApart = 0;
	int32 NumPairsDifferingInTypeOfLowIdHashedApart = 0;
	/** Pairs of values of the same types that differ in one id: not equal, hashing apart. */
	int32 NumPairsDifferingInOneId = 0;
	/** Pairs of values that only differ in the type of one id below FirstIdOrderedAsNegative: hashing apart. */
	int32 NumPairsDifferingInTypeOfLowId = 0;
	/** Pairs of values that only differ in the type of one id of FirstIdOrderedAsNegative or more: not equal, hashing alike. */
	int32 NumPairsDifferingInTypeOfHighId = 0;
	/** Pairs of group handles that are equal, of other types, and of one type with other ids. */
	int32 NumHandlePairsEqual = 0;
	int32 NumHandlePairsOfOtherTypes = 0;
	int32 NumHandlePairsOfOtherIds = 0;
	/** Pairs of group handles with a type or an id that is not valid. */
	int32 NumHandlePairsNotValid = 0;

	int32 NumEntitiesDestroyed = 0;
	/** Groupings by each form that changed the group of an entity. */
	int32 NumGroupings[static_cast<int32>(EGroupingForm::MAX)] = {};
	/** Groupings of an entity that is in the group already. */
	int32 NumGroupingsOfMember = 0;
	/** Groupings of an entity that has another group of the type. */
	int32 NumGroupingsOverOtherId = 0;
	/** Groupings of an entity that has groups of other types alone. */
	int32 NumGroupingsBesideOtherTypes = 0;
	/** Groupings of entities with other tags or groups in one call. */
	int32 NumGroupingsAcrossArchetypes = 0;
	/** Groupings by a list of handles that names an entity more than once. */
	int32 NumGroupingsWithRepeatedHandles = 0;
	/** Groupings under an id of FirstIdOrderedAsNegative or more. */
	int32 NumGroupingsUnderHighId = 0;
	/** Flushes that changed the group of an entity. */
	int32 NumFlushes = 0;
	/** Flushes with an entity filed under several ids of one type. */
	int32 NumFlushesFilingSeveralIds = 0;
	/** Flushes with an entity filed under groups of several types. */
	int32 NumFlushesFilingSeveralTypes = 0;
	/** Groupings under a handle whose id, and whose type, is not valid. */
	int32 NumGroupingsUnderInvalidId = 0;
	int32 NumGroupingsUnderInvalidType = 0;
	/** Removals from a type the entity has no group of. */
	int32 NumRemovalsOfAbsentGroup = 0;
	/** Removals of the only group of an entity. */
	int32 NumRemovalsOfLastGroup = 0;
	/** Removals of the group of the highest type of an entity that has more groups. */
	int32 NumRemovalsOfHighestType = 0;
	/** Removals of a group of an entity that has a group of a higher type. */
	int32 NumRemovalsBelowOtherType = 0;
	/** Operations that moved an entity into an archetype some entity was in earlier, and into one no entity was in. */
	int32 NumMovesIntoKnownArchetype = 0;
	int32 NumMovesIntoNewArchetype = 0;
	/** Operations that left an entity without a group of a type while it has one of a higher type, in an archetype some entity was in earlier. */
	int32 NumMovesIntoKnownArchetypeWithFreeSlot = 0;
	/** Tag changes of an entity that has groups. */
	int32 NumTagChangesOfGroupedEntity = 0;
	/** Value changes of an entity that has groups. */
	int32 NumValueChangesOfGroupedEntity = 0;
	/** Command batches that file entities under one group twice. */
	int32 NumFlushesFilingOneGroupTwice = 0;
	/** Queries, indexed by whether they are in descending order, that visited archetypes of three ids or more of the type they are grouped by. */
	int32 NumVisitsOfSeveralIds[2] = {};
	/** Queries that visited entities with an id below and with one from FirstIdOrderedAsNegative up, and entities without a group of the type. */
	int32 NumVisitsOfLowAndHighIds = 0;
	int32 NumVisitsOfEntitiesWithoutGroup = 0;
	/** Visits of the query the driver keeps after archetypes were added since its last visit. */
	int32 NumVisitsOfKeptQueryAfterNewArchetypes = 0;
	/** Queries that visited several archetypes of one id of the type they are grouped by. */
	int32 NumVisitsOfSeveralArchetypesOfOneId = 0;
};

struct FArchetypeGroupsRunResult
{
	/** Empty when the values and the entity manager agreed with the model. */
	FString Mismatch;
	FArchetypeGroupsCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FArchetypeGroupsRunResult&);
};
/** @return whether the copying form and the in place form were both counted. */
constexpr bool AreBothFormsCounted(const int32 Counts[2])
{
	return Counts[0] > 0 && Counts[1] > 0;
}
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("has what every known-bad variant expects reported as the mismatch named with the variant")
		, [](const FArchetypeGroupsRunResult& Result)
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
	{ TEXT("adds a group past the last slot and into a free slot, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumAddsPastLastSlot) && AreBothFormsCounted(Result.Coverage.NumAddsIntoFreeSlot);
		} },
	{ TEXT("adds a group for a type that has the same id and one that has another, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumAddsOfPresentId) && AreBothFormsCounted(Result.Coverage.NumAddsOverOtherId);
		} },
	{ TEXT("adds a group of the invalid id")
		, [](const FArchetypeGroupsRunResult& Result) { return Result.Coverage.NumAddsOfInvalidId > 0; } },
	{ TEXT("removes a type without an id, in a free slot and past the last slot, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumRemovesOfFreeSlot) && AreBothFormsCounted(Result.Coverage.NumRemovesPastLastSlot);
		} },
	{ TEXT("removes from the last slot, with and without a free slot below it, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumRemovesFromLastSlot)
				&& AreBothFormsCounted(Result.Coverage.NumRemovesFromLastSlotAboveFreeSlot);
		} },
	{ TEXT("removes the only id of a value, from its last slot and from one below it, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumRemovesOfOnlyId) && AreBothFormsCounted(Result.Coverage.NumRemovesOfOnlyIdBelowFreeSlots);
		} },
	{ TEXT("removes from a slot below the last, of a value with and without free slots at its end, in place and copying")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumRemovesLeavingFreeSlot)
				&& AreBothFormsCounted(Result.Coverage.NumRemovesBelowFreeSlotsAtEnd);
		} },
	{ TEXT("shrinks a value without free slots, one with free slots inside alone, one with free slots at its end and one without ids")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumShrinksWithoutFreeSlots > 0 && Result.Coverage.NumShrinksWithFreeSlotsInsideAlone > 0
				&& Result.Coverage.NumShrinksDroppingSlots > 0 && Result.Coverage.NumShrinksToNoSlots > 0;
		} },
	{ TEXT("shrinks a value with free slots at its end and inside, and one with several free slots at its end")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumShrinksDroppingSlotsAboveFreeSlotInside > 0 && Result.Coverage.NumShrinksDroppingSeveralSlots > 0;
		} },
	{ TEXT("frees a slot at the end of a value and one inside")
		, [](const FArchetypeGroupsRunResult& Result) { return Result.Coverage.NumSlotsFreedAtEnd > 0 && Result.Coverage.NumSlotsFreedInside > 0; } },
	{ TEXT("copies and moves a value with a free slot at its end, and one with a free slot inside")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return AreBothFormsCounted(Result.Coverage.NumCopiesWithFreeSlotsAtEnd)
				&& AreBothFormsCounted(Result.Coverage.NumCopiesWithFreeSlotsInside);
		} },
	{ TEXT("rebuilds a value in another order of its types, and one with a free slot inside, equal to their sources")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumRebuildsInOtherOrder > 0 && Result.Coverage.NumRebuildsWithFreeSlotsInside > 0;
		} },
	{ TEXT("compares equal values, some with a free slot inside and some with one at their end")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumEqualPairs > 0 && Result.Coverage.NumEqualPairsWithFreeSlotsInside > 0
				&& Result.Coverage.NumEqualPairsWithFreeSlotsAtEnd > 0;
		} },
	{ TEXT("compares values that have slots and no ids, of the same number of slots and of other numbers")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumEqualPairsWithoutIds > 0 && Result.Coverage.NumPairsWithoutIdsDifferingInSlots > 0;
		} },
	{ TEXT("compares values that differ in their slots alone, and values that differ in one id")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumPairsDifferingInSlotsAlone > 0 && Result.Coverage.NumPairsDifferingInOneId > 0;
		} },
	{ TEXT("compares values that differ in the type of one id, below FirstIdOrderedAsNegative and from it up")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumPairsDifferingInTypeOfLowId > 0 && Result.Coverage.NumPairsDifferingInTypeOfHighId > 0;
		} },
	{ TEXT("sees values that differ in one id hash apart, and values that differ in the type of one id below FirstIdOrderedAsNegative")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumPairsDifferingInOneIdHashedApart > 0 && Result.Coverage.NumPairsDifferingInTypeOfLowIdHashedApart > 0;
		} },
	{ TEXT("compares group handles that are equal, of other types, of other ids, and not valid")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumHandlePairsEqual > 0 && Result.Coverage.NumHandlePairsOfOtherTypes > 0
				&& Result.Coverage.NumHandlePairsOfOtherIds > 0 && Result.Coverage.NumHandlePairsNotValid > 0;
		} },
	{ TEXT("destroys entities")
		, [](const FArchetypeGroupsRunResult& Result) { return Result.Coverage.NumEntitiesDestroyed > 0; } },
	{ TEXT("groups entities handle by handle, by a list of handles and by collections")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			for (const int32 NumGroupings : Result.Coverage.NumGroupings)
			{
				if (NumGroupings == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("groups an entity that is in the group, one that has another group of the type, and one that has groups of other types alone")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumGroupingsOfMember > 0 && Result.Coverage.NumGroupingsOverOtherId > 0
				&& Result.Coverage.NumGroupingsBesideOtherTypes > 0;
		} },
	{ TEXT("groups entities of several archetypes in one call, repeats a handle in a list of handles, groups under an id ordered before 0")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumGroupingsAcrossArchetypes > 0 && Result.Coverage.NumGroupingsWithRepeatedHandles > 0
				&& Result.Coverage.NumGroupingsUnderHighId > 0;
		} },
	{ TEXT("flushes command batches, some filing an entity under several ids of one type, some under several types, some under one group twice")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumFlushes > 0 && Result.Coverage.NumFlushesFilingSeveralIds > 0
				&& Result.Coverage.NumFlushesFilingSeveralTypes > 0 && Result.Coverage.NumFlushesFilingOneGroupTwice > 0;
		} },
	{ TEXT("groups under a handle whose id is not valid, and under one whose type is not")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumGroupingsUnderInvalidId > 0 && Result.Coverage.NumGroupingsUnderInvalidType > 0;
		} },
	{ TEXT("removes an entity from a type it has no group of, from its only group, from its highest type and from a type below another")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumRemovalsOfAbsentGroup > 0 && Result.Coverage.NumRemovalsOfLastGroup > 0
				&& Result.Coverage.NumRemovalsOfHighestType > 0 && Result.Coverage.NumRemovalsBelowOtherType > 0;
		} },
	{ TEXT("moves entities into archetypes used earlier, some with a type without a group below one with a group, and into new ones")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumMovesIntoKnownArchetype > 0 && Result.Coverage.NumMovesIntoNewArchetype > 0
				&& Result.Coverage.NumMovesIntoKnownArchetypeWithFreeSlot > 0;
		} },
	{ TEXT("changes the tags and the values of entities that have groups")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumTagChangesOfGroupedEntity > 0 && Result.Coverage.NumValueChangesOfGroupedEntity > 0;
		} },
	{ TEXT("runs grouped queries over archetypes of three ids or more, ascending and descending")
		, [](const FArchetypeGroupsRunResult& Result) { return AreBothFormsCounted(Result.Coverage.NumVisitsOfSeveralIds); } },
	{ TEXT("runs grouped queries over ids on both sides of FirstIdOrderedAsNegative, and over entities without a group of the type")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumVisitsOfLowAndHighIds > 0 && Result.Coverage.NumVisitsOfEntitiesWithoutGroup > 0;
		} },
	{ TEXT("runs the kept query again after archetypes were added since its last run, and a query over several archetypes of one id")
		, [](const FArchetypeGroupsRunResult& Result)
		{
			return Result.Coverage.NumVisitsOfKeptQueryAfterNewArchetypes > 0 && Result.Coverage.NumVisitsOfSeveralArchetypesOfOneId > 0;
		} },
};

/** Applies one seeded operation sequence to values, to an entity manager and to the model. */
struct FArchetypeGroupsDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FArchetypeGroupsDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EArchetypeGroupsModelVariant InVariant)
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

		for (int32 TagMask = 0; TagMask < NumBaseArchetypes; ++TagMask)
		{
			TArray<const UScriptStruct*, TInlineAllocator<2 + NumTags>> Types;
			Types.Add(FTestFragment_Int::StaticStruct());
			Types.Add(FTestFragment_Large::StaticStruct());
			for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
			{
				if ((TagMask & (1 << TagIndex)) != 0)
				{
					Types.Add(TagTypes[TagIndex]);
				}
			}
			BaseArchetypes[TagMask] = EntityManager->CreateArchetype(Types);
		}

		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
		{
			GroupTypes[TypeIndex] = EntityManager->FindOrAddArchetypeGroupType(EntityGroupTypeNames[TypeIndex]);
		}

		KeptQuery.Initialize(EntityManager);
		KeptQuery.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);
		KeptQuery.GroupBy(GroupTypes[KeptQueryTypeIndex]);
	}

	~FArchetypeGroupsDriver()
	{
		EntityManager->Deinitialize();
	}

	FArchetypeGroupsRunResult Run()
	{
		CompareConfiguration();
		CompareGroupTypes();
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && !HasFailed(); ++StepIndex)
		{
			if (Draw(RollEnd) < ValueStepShare)
			{
				StepValues();
			}
			else
			{
				StepEntities();
			}
		}
		Result.Coverage = Coverage;
		return Result;
	}

private:
	/** Reaches the container of a value, to free a slot and leave every slot the value has. */
	struct FGroupsWithFreeSlots : FArchetypeGroups
	{
		void FreeSlot(const FArchetypeGroupType GroupType)
		{
			IDContainer.RemoveAtUninitialized(static_cast<int32>(GroupType));
		}
	};

	/** The archetypes the entities of the model are in, by what tells them apart. */
	struct FArchetypeIndex
	{
		TMap<FArchetypeKey, FMassArchetypeHandle> ArchetypeOfKey;
		TMap<FMassArchetypeHandle, FArchetypeKey> KeyOfArchetype;
	};

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	/** @return a number in [0, Num). */
	int32 Draw(const int32 Num)
	{
		return RandomStream.RandRange(0, Num - 1);
	}

	static uint32 ReadId(const FArchetypeGroupID Id)
	{
		return static_cast<uint32>(static_cast<int32>(Id));
	}

	static uint32 ReadType(const FArchetypeGroupType Type)
	{
		return static_cast<uint32>(static_cast<int32>(Type));
	}

	/** @return the type a value is asked about at a place of the probed types. */
	static FArchetypeGroupType MakeProbedType(const int32 Probe)
	{
		return Probe == ProbeOfInvalidType ? FArchetypeGroupType() : FArchetypeGroupType(static_cast<uint32>(Probe));
	}

	static FArchetypeGroupHandle MakeHandle(const int32 Type, const uint32 Id)
	{
		return FArchetypeGroupHandle(FArchetypeGroupType(static_cast<uint32>(Type)), FArchetypeGroupID(Id));
	}

	/** @return the elements of FTestFragment_Large that go with a token: no two places hold the same byte. */
	static FTestFragment_Large MakeLarge(const int32 Token)
	{
		FTestFragment_Large Large;
		for (int32 ByteIndex = 0; ByteIndex < UE_ARRAY_COUNT(Large.Value); ++ByteIndex)
		{
			Large.Value[ByteIndex] = static_cast<uint8>(Token * LargeByteTokenFactor
				+ ByteIndex * (LargeBytePlaceFactor + 2 * (Token / LargeByteHighTokenStep)));
		}
		return Large;
	}

	/** @return a valid id, more often than not one of the first NumCommonGroupIds. */
	uint32 DrawGroupId()
	{
		const int32 Roll = Draw(RollEnd);
		const int32 Choice = Draw(UE_ARRAY_COUNT(GroupIdChoices));
		return GroupIdChoices[Roll < CommonGroupIdShare ? Choice % NumCommonGroupIds : Choice];
	}

	//-----------------------------------------------------------------------------
	// The values
	//-----------------------------------------------------------------------------
	FArchetypeGroups& GetValue(const int32 ValueIndex)
	{
		return EngineValues[ValueIndex];
	}

	/** @return the operation of this step, or nothing when the step compares two group handles. */
	TOptional<FValueOp> MakeValueOp()
	{
		const int32 KindRoll = Draw(RollEnd);
		const int32 TargetOffset = 1 + Draw(NumValues - 1);
		const int32 TypeRoll = Draw(RollEnd);
		const int32 TypeChoice = Draw(MaxGroupTypes);
		const int32 IdRoll = Draw(RollEnd);
		const uint32 IdChoice = DrawGroupId();

		FValueOp Op;
		Op.Source = Draw(NumValues);
		Op.Target = (Op.Source + TargetOffset) % NumValues;
		const FModelGroups& Source = Model.Values[Op.Source];
		TArray<int32, TInlineAllocator<MaxGroupTypes>> TypesWithId;
		for (int32 Type = 0; Type < MaxGroupTypes; ++Type)
		{
			if (Source.Ids[Type].IsSet())
			{
				TypesWithId.Add(Type);
			}
		}
		const bool bHasIds = TypesWithId.Num() > 0;

		if (KindRoll < ValueRollEndAddCopy)
		{
			Op.Kind = KindRoll < ValueRollEndAddInPlace ? EValueOp::AddInPlace : EValueOp::AddCopy;
			Op.Type = (bHasIds && TypeRoll < AddPresentTypeShare) ? TypesWithId[TypeChoice % TypesWithId.Num()] : TypeChoice;
			Op.Id = IdRoll < AddInvalidIdShare ? InvalidGroupId : IdChoice;
			if (Source.Ids[Op.Type].IsSet() && IdRoll >= RollEnd - AddSameIdShare)
			{
				Op.Id = *Source.Ids[Op.Type];
			}
		}
		else if (KindRoll < ValueRollEndRemoveCopy)
		{
			Op.Kind = KindRoll < ValueRollEndRemoveInPlace ? EValueOp::RemoveInPlace : EValueOp::RemoveCopy;
			if (bHasIds && TypeRoll < RemoveHighestTypeShare)
			{
				Op.Type = TypesWithId.Last();
			}
			else if (bHasIds && TypeRoll < RemoveHighestTypeShare + RemovePresentTypeShare)
			{
				Op.Type = TypesWithId[TypeChoice % TypesWithId.Num()];
			}
			else
			{
				Op.Type = TypeChoice;
			}
		}
		else if (KindRoll < ValueRollEndShrink)
		{
			Op.Kind = EValueOp::Shrink;
		}
		else if (KindRoll < ValueRollEndFreeSlot)
		{
			// a value without ids has no slot to free, and is given a group
			Op.Kind = bHasIds ? EValueOp::FreeSlot : EValueOp::AddInPlace;
			Op.Type = !bHasIds ? TypeChoice : (TypeRoll < FreeHighestSlotShare ? TypesWithId.Last() : TypesWithId[TypeChoice % TypesWithId.Num()]);
			Op.Id = IdChoice;
		}
		else if (KindRoll < ValueRollEndMoveAssign)
		{
			Op.Kind = KindRoll < ValueRollEndCopyAssign ? EValueOp::CopyAssign : EValueOp::MoveAssign;
		}
		else if (KindRoll < ValueRollEndRebuild)
		{
			Op.Kind = EValueOp::Rebuild;
			Op.TypeOrder = TypesWithId;
			for (int32 Place = Op.TypeOrder.Num() - 1; Place > 0; --Place)
			{
				Op.TypeOrder.Swap(Place, Draw(Place + 1));
			}
		}
		else if (KindRoll < ValueRollEndRetype)
		{
			// the id moves to a type without one that no type with an id is between, so that the ids stay in the order they are in
			Op.Kind = EValueOp::CopyAssign;
			if (bHasIds)
			{
				const int32 Place = TypeChoice % TypesWithId.Num();
				Op.Type = TypesWithId[Place];
				Op.Id = *Source.Ids[Op.Type];
				const int32 FirstCandidate = Place > 0 ? TypesWithId[Place - 1] + 1 : 0;
				const int32 EndOfCandidates = Place + 1 < TypesWithId.Num() ? TypesWithId[Place + 1] : MaxGroupTypes;
				const int32 NumCandidates = EndOfCandidates - FirstCandidate - 1;
				if (NumCandidates > 0)
				{
					const int32 Candidate = FirstCandidate + IdRoll % NumCandidates;
					Op.OtherType = Candidate >= Op.Type ? Candidate + 1 : Candidate;
					Op.Kind = EValueOp::Retype;
				}
			}
		}
		else if (KindRoll < ValueRollEndReset)
		{
			Op.Kind = EValueOp::Reset;
		}
		else
		{
			return {};
		}
		return Op;
	}

	/** Applies Op to the values of the engine. */
	void ApplyToValues(const FValueOp& Op)
	{
		FArchetypeGroups& Source = GetValue(Op.Source);
		const FArchetypeGroups& ConstSource = Source;
		FArchetypeGroups& Target = GetValue(Op.Target);
		switch (Op.Kind)
		{
		case EValueOp::AddInPlace:
			Source.Add(MakeHandle(Op.Type, Op.Id));
			break;
		case EValueOp::AddCopy:
			Target = ConstSource.Add(MakeHandle(Op.Type, Op.Id));
			break;
		case EValueOp::RemoveInPlace:
			Source.Remove(FArchetypeGroupType(static_cast<uint32>(Op.Type)));
			break;
		case EValueOp::RemoveCopy:
			Target = ConstSource.Remove(FArchetypeGroupType(static_cast<uint32>(Op.Type)));
			break;
		case EValueOp::Shrink:
			Source.Shrink();
			break;
		case EValueOp::FreeSlot:
			// freeing a slot that holds no id is stopped by a check of the container
			if (!ConstSource.ContainsType(FArchetypeGroupType(static_cast<uint32>(Op.Type))))
			{
				Fail(FString::Printf(TEXT("%stype %d of value %d to have an id before its slot is freed, it has none"), MismatchInPrecondition
					, Op.Type, Op.Source));
				return;
			}
			EngineValues[Op.Source].FreeSlot(FArchetypeGroupType(static_cast<uint32>(Op.Type)));
			break;
		case EValueOp::CopyAssign:
			Target = ConstSource;
			break;
		case EValueOp::MoveAssign:
		{
			FArchetypeGroups Copy(ConstSource);
			Target = MoveTemp(Copy);
			break;
		}
		case EValueOp::Rebuild:
		{
			FArchetypeGroups Rebuilt;
			for (const int32 Type : Op.TypeOrder)
			{
				Rebuilt.Add(MakeHandle(Type, *Model.Values[Op.Source].Ids[Type]));
			}
			Target = MoveTemp(Rebuilt);
			break;
		}
		case EValueOp::Retype:
			Target = ConstSource;
			Target.Remove(FArchetypeGroupType(static_cast<uint32>(Op.Type)));
			Target.Add(MakeHandle(Op.OtherType, Op.Id));
			break;
		case EValueOp::Reset:
			Source = FArchetypeGroups();
			break;
		default:
			checkNoEntry();
		}
	}

	FObservedValues ObserveValues() const
	{
		FObservedValues Observed;
		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			const FArchetypeGroups& Value = EngineValues[ValueIndex];
			FObservedValue& ObservedValue = Observed.Values[ValueIndex];
			for (int32 Probe = 0; Probe < NumProbedTypes; ++Probe)
			{
				ObservedValue.bHasId[Probe] = Value.ContainsType(MakeProbedType(Probe));
				ObservedValue.Ids[Probe] = ReadId(Value.GetID(MakeProbedType(Probe)));
			}
			ObservedValue.bIsShrunk = Value.IsShrunk();
			ObservedValue.Hash = GetTypeHash(Value);
			const FArchetypeGroups Copy(Value);
			ObservedValue.HashOfCopy = GetTypeHash(Copy);
			for (int32 OtherIndex = 0; OtherIndex < NumValues; ++OtherIndex)
			{
				const FArchetypeGroups& Other = OtherIndex == ValueIndex ? Copy : static_cast<const FArchetypeGroups&>(EngineValues[OtherIndex]);
				Observed.bEqual[ValueIndex][OtherIndex] = Value == Other;
			}
		}
		return Observed;
	}

	/**
	 * @param Expected What the rules of Variant make of the values.
	 * @return the first difference between what the values answer and Expected, or nothing.
	 */
	static FString FindValueMismatch(const EArchetypeGroupsModelVariant Variant, const FModelValues& Expected, const FObservedValues& Observed
		, const FValueOp& Op)
	{
		const auto FindContentMismatch = [Variant, &Expected, &Observed](const int32 ValueIndex, const TCHAR* const Label)
			{
				const FModelGroups& ExpectedValue = Expected.Values[ValueIndex];
				const FObservedValue& ObservedValue = Observed.Values[ValueIndex];
				for (int32 Probe = 0; Probe < NumProbedTypes; ++Probe)
				{
					const bool bExpectedHasId = FGroupsRules::HasId(Variant, ExpectedValue, Probe);
					const uint32 ExpectedId = FGroupsRules::GetId(ExpectedValue, Probe);
					if (ObservedValue.bHasId[Probe] != bExpectedHasId || ObservedValue.Ids[Probe] != ExpectedId)
					{
						return FString::Printf(TEXT("%svalue %d to be %s with probed type %d %s id %u, it %s id %u"), Label, ValueIndex
							, *ExpectedValue.Describe(), Probe, bExpectedHasId ? TEXT("having") : TEXT("not having"), ExpectedId
							, ObservedValue.bHasId[Probe] ? TEXT("has") : TEXT("does not have"), ObservedValue.Ids[Probe]);
					}
				}
				return FString();
			};
		const auto FindShrunkMismatch = [&Expected, &Observed](const int32 ValueIndex, const TCHAR* const Label)
			{
				const bool bExpectedShrunk = FGroupsRules::IsShrunk(Expected.Values[ValueIndex]);
				return Observed.Values[ValueIndex].bIsShrunk == bExpectedShrunk ? FString()
					: FString::Printf(TEXT("%svalue %d, %s, to be %s"), Label, ValueIndex, *Expected.Values[ValueIndex].Describe()
						, bExpectedShrunk ? TEXT("shrunk, it is not") : TEXT("not shrunk, it is"));
			};

		const int32 SourceOfCopy = Op.IsCopying() ? Op.Source : INDEX_NONE;
		if (SourceOfCopy != INDEX_NONE)
		{
			FString Mismatch = FindContentMismatch(SourceOfCopy, MismatchInSource);
			Mismatch = Mismatch.IsEmpty() ? FindShrunkMismatch(SourceOfCopy, MismatchInSourceSlots) : Mismatch;
			if (!Mismatch.IsEmpty())
			{
				return Mismatch;
			}
		}
		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			const FString Mismatch = ValueIndex == SourceOfCopy ? FString() : FindContentMismatch(ValueIndex, MismatchInIds);
			if (!Mismatch.IsEmpty())
			{
				return Mismatch;
			}
		}
		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			const FString Mismatch = ValueIndex == SourceOfCopy ? FString() : FindShrunkMismatch(ValueIndex, MismatchInShrunk);
			if (!Mismatch.IsEmpty())
			{
				return Mismatch;
			}
		}
		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			for (int32 OtherIndex = 0; OtherIndex < NumValues; ++OtherIndex)
			{
				const bool bExpectedEqual = FGroupsRules::AreEqual(Variant, Expected.Values[ValueIndex], Expected.Values[OtherIndex]);
				if (Observed.bEqual[ValueIndex][OtherIndex] != bExpectedEqual)
				{
					return FString::Printf(TEXT("%svalue %d, %s, to be %s value %d, %s, it is not"), MismatchInEquality, ValueIndex
						, *Expected.Values[ValueIndex].Describe(), bExpectedEqual ? TEXT("equal to") : TEXT("not equal to"), OtherIndex
						, *Expected.Values[OtherIndex].Describe());
				}
			}
		}
		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			for (int32 OtherIndex = ValueIndex; OtherIndex < NumValues; ++OtherIndex)
			{
				const EHashExpectation Expectation = FGroupsRules::ExpectOfHashes(Variant, Expected.Values[ValueIndex], Expected.Values[OtherIndex]);
				const bool bExpectedAlike = Expectation == EHashExpectation::Alike;
				const uint32 OtherHash = OtherIndex == ValueIndex ? Observed.Values[ValueIndex].HashOfCopy : Observed.Values[OtherIndex].Hash;
				if (Expectation != EHashExpectation::Unchecked && (Observed.Values[ValueIndex].Hash == OtherHash) != bExpectedAlike)
				{
					return FString::Printf(TEXT("%svalue %d, %s, to hash %s value %d, %s, the hashes are %u and %u"), MismatchInHash, ValueIndex
						, *Expected.Values[ValueIndex].Describe(), bExpectedAlike ? TEXT("like") : TEXT("apart from"), OtherIndex
						, *Expected.Values[OtherIndex].Describe(), Observed.Values[ValueIndex].Hash, OtherHash);
				}
			}
		}
		return FString();
	}

	/** Counts what Op reached, by what the reference rules say of the values before and after it. */
	void CountValueOp(const FValueOp& Op, const FModelValues& Before, const FObservedValues& Observed)
	{
		const FModelGroups& Source = Before.Values[Op.Source];
		const int32 Form = Op.IsCopying() ? 1 : 0;
		const bool bTypeHasId = Source.Ids[Op.Type].IsSet();
		const bool bTypeHasSlot = Op.Type < Source.NumSlots;
		switch (Op.Kind)
		{
		case EValueOp::AddInPlace:
		case EValueOp::AddCopy:
			Coverage.NumAddsPastLastSlot[Form] += !bTypeHasSlot ? 1 : 0;
			Coverage.NumAddsIntoFreeSlot[Form] += (bTypeHasSlot && !bTypeHasId) ? 1 : 0;
			Coverage.NumAddsOfPresentId[Form] += (bTypeHasId && *Source.Ids[Op.Type] == Op.Id) ? 1 : 0;
			Coverage.NumAddsOverOtherId[Form] += (bTypeHasId && *Source.Ids[Op.Type] != Op.Id) ? 1 : 0;
			Coverage.NumAddsOfInvalidId += Op.Id == InvalidGroupId ? 1 : 0;
			break;
		case EValueOp::RemoveInPlace:
		case EValueOp::RemoveCopy:
		{
			const bool bIsInLastSlot = bTypeHasId && Op.Type == Source.NumSlots - 1;
			const bool bIsOnlyId = bTypeHasId && Source.CountIds() == 1;
			const FModelGroups After = FGroupsRules::Remove(EArchetypeGroupsModelVariant::Reference, Source, Op.Type);
			Coverage.NumRemovesOfFreeSlot[Form] += (bTypeHasSlot && !bTypeHasId) ? 1 : 0;
			Coverage.NumRemovesPastLastSlot[Form] += !bTypeHasSlot ? 1 : 0;
			Coverage.NumRemovesFromLastSlot[Form] += (bIsInLastSlot && !bIsOnlyId && After.NumSlots == Source.NumSlots - 1) ? 1 : 0;
			Coverage.NumRemovesFromLastSlotAboveFreeSlot[Form] += (bIsInLastSlot && !bIsOnlyId && After.NumSlots < Source.NumSlots - 1) ? 1 : 0;
			Coverage.NumRemovesOfOnlyId[Form] += (bIsInLastSlot && bIsOnlyId) ? 1 : 0;
			Coverage.NumRemovesOfOnlyIdBelowFreeSlots[Form] += (!bIsInLastSlot && bIsOnlyId) ? 1 : 0;
			Coverage.NumRemovesLeavingFreeSlot[Form] += (bTypeHasId && !bIsInLastSlot && !Source.HasFreeSlotsAtEnd()) ? 1 : 0;
			Coverage.NumRemovesBelowFreeSlotsAtEnd[Form] += (bTypeHasId && Source.HasFreeSlotsAtEnd()) ? 1 : 0;
			break;
		}
		case EValueOp::Shrink:
			Coverage.NumShrinksWithoutFreeSlots += (!Source.HasFreeSlotsAtEnd() && !Source.HasFreeSlotsInside()) ? 1 : 0;
			Coverage.NumShrinksWithFreeSlotsInsideAlone += (!Source.HasFreeSlotsAtEnd() && Source.HasFreeSlotsInside()) ? 1 : 0;
			Coverage.NumShrinksDroppingSlots += (Source.HasFreeSlotsAtEnd() && Source.CountIds() > 0) ? 1 : 0;
			Coverage.NumShrinksDroppingSlotsAboveFreeSlotInside += (Source.HasFreeSlotsAtEnd() && Source.HasFreeSlotsInside()) ? 1 : 0;
			Coverage.NumShrinksDroppingSeveralSlots += Source.NumSlots - Source.CountUsedSlots() > 1 ? 1 : 0;
			Coverage.NumShrinksToNoSlots += (Source.HasFreeSlotsAtEnd() && Source.CountIds() == 0) ? 1 : 0;
			break;
		case EValueOp::FreeSlot:
			Coverage.NumSlotsFreedAtEnd += Op.Type == Source.CountUsedSlots() - 1 ? 1 : 0;
			Coverage.NumSlotsFreedInside += Op.Type < Source.CountUsedSlots() - 1 ? 1 : 0;
			break;
		case EValueOp::CopyAssign:
		case EValueOp::MoveAssign:
			Coverage.NumCopiesWithFreeSlotsAtEnd[Op.Kind == EValueOp::MoveAssign ? 1 : 0] += Source.HasFreeSlotsAtEnd() ? 1 : 0;
			Coverage.NumCopiesWithFreeSlotsInside[Op.Kind == EValueOp::MoveAssign ? 1 : 0] += Source.HasFreeSlotsInside() ? 1 : 0;
			break;
		case EValueOp::Rebuild:
		{
			bool bInOrderOfTypes = true;
			for (int32 Place = 1; Place < Op.TypeOrder.Num(); ++Place)
			{
				bInOrderOfTypes &= Op.TypeOrder[Place - 1] < Op.TypeOrder[Place];
			}
			const bool bEqualToSource = Model.Values[Op.Target] == Source;
			Coverage.NumRebuildsInOtherOrder += (bEqualToSource && !bInOrderOfTypes) ? 1 : 0;
			Coverage.NumRebuildsWithFreeSlotsInside += (bEqualToSource && Source.HasFreeSlotsInside()) ? 1 : 0;
			break;
		}
		default:
			break;
		}

		for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
		{
			for (int32 OtherIndex = ValueIndex + 1; OtherIndex < NumValues; ++OtherIndex)
			{
				const FModelGroups& A = Model.Values[ValueIndex];
				const FModelGroups& B = Model.Values[OtherIndex];
				const bool bBothWithoutIds = A.CountIds() == 0 && B.CountIds() == 0;
				Coverage.NumEqualPairsWithoutIds += (bBothWithoutIds && A.NumSlots == B.NumSlots && A.NumSlots > 0) ? 1 : 0;
				Coverage.NumPairsWithoutIdsDifferingInSlots += (bBothWithoutIds && A.NumSlots != B.NumSlots) ? 1 : 0;
				if (A.CountIds() == 0 || A.CountIds() != B.CountIds())
				{
					continue;
				}
				const bool bSameIds = A.HasSameIds(B);
				const bool bEqual = A == B;
				Coverage.NumEqualPairs += bEqual ? 1 : 0;
				Coverage.NumEqualPairsWithFreeSlotsInside += (bEqual && A.HasFreeSlotsInside()) ? 1 : 0;
				Coverage.NumEqualPairsWithFreeSlotsAtEnd += (bEqual && A.HasFreeSlotsAtEnd()) ? 1 : 0;
				Coverage.NumPairsDifferingInSlotsAlone += (bSameIds && !bEqual) ? 1 : 0;

				// the types that have an id in one value alone, and the types that have other ids in the two
				int32 NumTypesOfOneValue = 0;
				int32 NumOtherIds = 0;
				uint32 IdOfTypeOfOneValue = 0;
				for (int32 Type = 0; Type < MaxGroupTypes; ++Type)
				{
					const bool bInOneValueAlone = A.Ids[Type].IsSet() != B.Ids[Type].IsSet();
					NumTypesOfOneValue += bInOneValueAlone ? 1 : 0;
					NumOtherIds += (!bInOneValueAlone && A.Ids[Type] != B.Ids[Type]) ? 1 : 0;
					IdOfTypeOfOneValue = (bInOneValueAlone && A.Ids[Type].IsSet()) ? *A.Ids[Type] : IdOfTypeOfOneValue;
				}
				const bool bHashedApart = Observed.Values[ValueIndex].Hash != Observed.Values[OtherIndex].Hash;
				Coverage.NumPairsDifferingInOneId += (NumTypesOfOneValue == 0 && NumOtherIds == 1) ? 1 : 0;
				Coverage.NumPairsDifferingInOneIdHashedApart += (NumTypesOfOneValue == 0 && NumOtherIds == 1 && bHashedApart) ? 1 : 0;
				// one id is of another type in the two values, and of the same place among the ids
				const bool bDiffersInTypeOfOneId = NumTypesOfOneValue == 2 && NumOtherIds == 0
					&& FGroupsRules::ListIds(A) == FGroupsRules::ListIds(B);
				Coverage.NumPairsDifferingInTypeOfLowId += (bDiffersInTypeOfOneId && IdOfTypeOfOneValue < FirstIdOrderedAsNegative) ? 1 : 0;
				Coverage.NumPairsDifferingInTypeOfLowIdHashedApart += (bDiffersInTypeOfOneId && IdOfTypeOfOneValue < FirstIdOrderedAsNegative
					&& bHashedApart) ? 1 : 0;
				Coverage.NumPairsDifferingInTypeOfHighId += (bDiffersInTypeOfOneId && IdOfTypeOfOneValue >= FirstIdOrderedAsNegative) ? 1 : 0;
			}
		}
	}

	/** Compares two group handles made of the types and ids the driver picks, in every way a handle compares. */
	void CompareHandles()
	{
		constexpr uint32 TypeChoices[] = { 0, 1, MaxGroupTypes, InvalidGroupId };
		constexpr uint32 IdChoices[] = { 0, 1, LastIdOrderedAfterZero, FirstIdOrderedAsNegative, HighestValidGroupId, InvalidGroupId };
		FModelHandle Handles[2];
		for (FModelHandle& Handle : Handles)
		{
			Handle.Type = TypeChoices[Draw(UE_ARRAY_COUNT(TypeChoices))];
			Handle.Id = IdChoices[Draw(UE_ARRAY_COUNT(IdChoices))];
		}
		if (Draw(RollEnd) < SameHandleShare)
		{
			Handles[1] = Handles[0];
		}
		StepName = TEXT("a comparison of handles");
		const FArchetypeGroupHandle A(FArchetypeGroupType(Handles[0].Type), FArchetypeGroupID(Handles[0].Id));
		const FArchetypeGroupHandle B(FArchetypeGroupType(Handles[1].Type), FArchetypeGroupID(Handles[1].Id));
		const bool bObservedValid = A.IsValid();
		const bool bObservedEqual = A == B;
		const bool bObservedUnequal = A != B;
		const bool bObservedBefore = A < B;
		const bool bObservedAfter = B < A;
		const bool bObservedParts = ReadType(A.GetGroupType()) == Handles[0].Type && ReadId(A.GetGroupID()) == Handles[0].Id;
		const bool bObservedHashAlike = GetTypeHash(A) == GetTypeHash(B);

		const auto FindMismatch = [&](const EArchetypeGroupsModelVariant VariantOfRules)
			{
				const bool bExpectedEqual = Handles[0] == Handles[1];
				const bool bExpectedBefore = Handles[0].IsBefore(VariantOfRules, Handles[1]);
				const bool bExpectedAfter = Handles[1].IsBefore(VariantOfRules, Handles[0]);
				const bool bAgrees = bObservedValid == Handles[0].IsValid() && bObservedEqual == bExpectedEqual && bObservedUnequal != bExpectedEqual
					&& bObservedBefore == bExpectedBefore && bObservedAfter == bExpectedAfter && bObservedParts
					&& (bObservedHashAlike || !bExpectedEqual);
				return bAgrees ? FString() : FString::Printf(TEXT("%shandle (%u, %u) to be valid %d, equal to (%u, %u) %d, before it %d, after it %d")
					TEXT(", got valid %d, equal %d, not equal %d, before %d, after %d, parts read back %d, hashes alike %d"), MismatchInHandle
					, Handles[0].Type, Handles[0].Id, Handles[0].IsValid() ? 1 : 0, Handles[1].Type, Handles[1].Id, bExpectedEqual ? 1 : 0
					, bExpectedBefore ? 1 : 0, bExpectedAfter ? 1 : 0, bObservedValid ? 1 : 0, bObservedEqual ? 1 : 0, bObservedUnequal ? 1 : 0
					, bObservedBefore ? 1 : 0, bObservedAfter ? 1 : 0, bObservedParts ? 1 : 0, bObservedHashAlike ? 1 : 0);
			};
		const FString Mismatch = FindMismatch(Variant);
		if (!Mismatch.IsEmpty())
		{
			Fail(Mismatch);
			return;
		}
		if (!FindMismatch(EArchetypeGroupsModelVariant::Reference).IsEmpty())
		{
			FailReferenceRules();
			return;
		}
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			if (KnownBad.Variant < FirstEntityVariant)
			{
				CountToldApart(KnownBad, FindMismatch(KnownBad.Variant));
			}
		}
		const bool bBothValid = Handles[0].IsValid() && Handles[1].IsValid();
		Coverage.NumHandlePairsEqual += (bBothValid && Handles[0] == Handles[1]) ? 1 : 0;
		Coverage.NumHandlePairsOfOtherTypes += (bBothValid && Handles[0].Type != Handles[1].Type) ? 1 : 0;
		Coverage.NumHandlePairsOfOtherIds += (bBothValid && Handles[0].Type == Handles[1].Type && Handles[0].Id != Handles[1].Id) ? 1 : 0;
		Coverage.NumHandlePairsNotValid += !bBothValid ? 1 : 0;
	}

	void StepValues()
	{
		const TOptional<FValueOp> OpOfStep = MakeValueOp();
		if (!OpOfStep.IsSet())
		{
			CompareHandles();
			return;
		}
		const FValueOp& Op = *OpOfStep;
		StepName = TEXT("an operation on the values");
		ApplyToValues(Op);
		if (HasFailed())
		{
			return;
		}

		const FModelValues Before = Model;
		const auto Expect = [&Before, &Op](const EArchetypeGroupsModelVariant VariantOfRules)
			{
				FModelValues Expected = Before;
				Expected.Apply(VariantOfRules, Op);
				return Expected;
			};
		const FObservedValues Observed = ObserveValues();
		const FString Mismatch = FindValueMismatch(Variant, Expect(Variant), Observed, Op);
		if (!Mismatch.IsEmpty())
		{
			Fail(FString::Printf(TEXT("%s (%s)"), *Mismatch, *Op.Describe()));
			return;
		}

		// the values agreed with what the variant under test expects: count what the operation reaches by the reference rules
		Model = Expect(EArchetypeGroupsModelVariant::Reference);
		if (!FindValueMismatch(EArchetypeGroupsModelVariant::Reference, Model, Observed, Op).IsEmpty())
		{
			FailReferenceRules();
			return;
		}
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			if (KnownBad.Variant < FirstEntityVariant)
			{
				CountToldApart(KnownBad, FindValueMismatch(KnownBad.Variant, Expect(KnownBad.Variant), Observed, Op));
			}
		}
		CountValueOp(Op, Before, Observed);
	}

	//-----------------------------------------------------------------------------
	// The entities
	//-----------------------------------------------------------------------------
	/** @return up to MaxCount live entities, none twice. */
	TArray<FMassEntityHandle> DrawEntities(const int32 MaxCount)
	{
		const int32 Count = FMath::Min(1 + Draw(MaxCount), LiveHandles.Num());
		TArray<FMassEntityHandle> Drawn;
		const int32 First = Draw(LiveHandles.Num());
		const int32 Stride = 1 + Draw(LiveHandles.Num());
		for (int32 Index = 0; Drawn.Num() < Count && Index < LiveHandles.Num(); ++Index)
		{
			Drawn.AddUnique(LiveHandles[(First + Index * Stride) % LiveHandles.Num()]);
		}
		return Drawn;
	}

	FEntityOp MakeEntityOp()
	{
		const int32 KindRoll = Draw(RollEnd);
		const int32 DetailRoll = Draw(RollEnd);
		const int32 OtherRoll = Draw(RollEnd);
		const uint32 IdChoice = DrawGroupId();

		FEntityOp Op;
		Op.TypeIndex = Draw(NumEntityGroupTypes);
		Op.TagIndex = Draw(NumTags);
		Op.TagMask = Draw(NumBaseArchetypes);
		Op.Id = IdChoice;
		Op.Form = static_cast<EGroupingForm>(Draw(static_cast<int32>(EGroupingForm::MAX)));

		const bool bCreates = LiveHandles.Num() == 0 || (KindRoll < EntityRollEndCreate && LiveHandles.Num() < MaxLiveEntities);
		if (bCreates)
		{
			Op.Kind = EEntityOp::Create;
		}
		else if (KindRoll < EntityRollEndDestroy)
		{
			Op.Kind = EEntityOp::Destroy;
			Op.Entities = DrawEntities(MaxDestroyedPerStep);
		}
		else if (KindRoll < EntityRollEndGroup)
		{
			Op.Kind = EEntityOp::Group;
			Op.Entities = DrawEntities(MaxEntitiesPerGrouping);
			if (DetailRoll < RepeatedHandlesShare)
			{
				const int32 NumRepeated = 1 + Draw(Op.Entities.Num());
				for (int32 Index = 0; Index < NumRepeated; ++Index)
				{
					Op.Entities.Add(FMassEntityHandle(Op.Entities[Index]));
				}
			}
		}
		else if (KindRoll < EntityRollEndFlush)
		{
			Op.Kind = EEntityOp::Flush;
			const int32 NumFilings = MinFilingsPerFlush + Draw(MaxFilingsPerFlush - MinFilingsPerFlush + 1);
			for (int32 FilingIndex = 0; FilingIndex < NumFilings; ++FilingIndex)
			{
				const int32 RefiledRoll = Draw(RollEnd);
				FFiling Filing;
				Filing.TypeIndex = Draw(NumEntityGroupTypes);
				Filing.Id = DrawGroupId();
				Filing.Entities = DrawEntities(MaxEntitiesPerGrouping);
				if (FilingIndex > 0 && RefiledRoll < RefiledShare)
				{
					Filing.TypeIndex = Op.Filings.Last().TypeIndex;
					Filing.Entities = Op.Filings.Last().Entities;
				}
				Op.Filings.Add(MoveTemp(Filing));
			}
		}
		else if (KindRoll < EntityRollEndGroupInvalid)
		{
			Op.Kind = EEntityOp::GroupInvalid;
			Op.bInvalidType = DetailRoll >= InvalidIdShare;
			Op.Entities = DrawEntities(MaxEntitiesPerGrouping);
		}
		else if (KindRoll < EntityRollEndRemove)
		{
			Op.Kind = EEntityOp::Remove;
			Op.Entities = DrawEntities(1);
			const FModelEntity& Entity = Entities.FindChecked(Op.Entities[0]);
			if (DetailRoll < RemovePresentGroupShare)
			{
				// the first type from the drawn one on that the entity has a group of, when it has one
				for (int32 Offset = 0; Offset < NumEntityGroupTypes && !Entity.Groups[Op.TypeIndex].IsSet(); ++Offset)
				{
					Op.TypeIndex = (Op.TypeIndex + 1) % NumEntityGroupTypes;
				}
			}
		}
		else if (KindRoll < EntityRollEndToggleTag)
		{
			Op.Kind = EEntityOp::ToggleTag;
			Op.Entities = DrawEntities(1);
		}
		else if (KindRoll < EntityRollEndSetValue)
		{
			Op.Kind = EEntityOp::SetValue;
			Op.Entities = DrawEntities(MaxEntitiesPerGrouping);
		}
		else
		{
			Op.Kind = EEntityOp::Visit;
			Op.bKeptQuery = DetailRoll < KeptQueryShare;
			Op.bDescending = !Op.bKeptQuery && OtherRoll < DescendingQueryShare;
			Op.TypeIndex = Op.bKeptQuery ? KeptQueryTypeIndex : Op.TypeIndex;
		}
		return Op;
	}

	/**
	 * Compares what adding a group makes of the groups of an archetype with what the entity manager needs of it to move an entity.
	 * @param Groups the groups before the addition
	 * @return the groups after it
	 */
	FArchetypeGroups CheckGroupsOfGrouping(const FArchetypeGroups& Groups, const int32 TypeIndex, const uint32 Id)
	{
		const FArchetypeGroupHandle GroupHandle(GroupTypes[TypeIndex], FArchetypeGroupID(Id));
		FArchetypeGroups Grouped = Groups;
		Grouped.Add(GroupHandle);
		const bool bWasInGroup = Groups.ContainsType(GroupTypes[TypeIndex]) && ReadId(Groups.GetID(GroupTypes[TypeIndex])) == Id;
		CheckGroupsOfMove(Groups, Grouped, TypeIndex, Id, bWasInGroup);
		return Grouped;
	}

	/**
	 * Fails the run unless Moved is Groups with the id of one type changed, is shrunk, and equals Groups exactly when nothing changed.
	 * The entity manager asserts on groups that are not shrunk, and moves an entity whose groups compare equal into its own archetype.
	 */
	void CheckGroupsOfMove(const FArchetypeGroups& Groups, const FArchetypeGroups& Moved, const int32 TypeIndex, const uint32 ExpectedId
		, const bool bExpectedEqual)
	{
		bool bOtherTypesAgree = true;
		for (uint32 Type = 0; Type <= ReadType(GroupTypes[NumEntityGroupTypes - 1]); ++Type)
		{
			const FArchetypeGroupType OtherType(Type);
			bOtherTypesAgree &= OtherType == GroupTypes[TypeIndex]
				|| (Moved.ContainsType(OtherType) == Groups.ContainsType(OtherType) && Moved.GetID(OtherType) == Groups.GetID(OtherType));
		}
		const bool bIdAgrees = ReadId(Moved.GetID(GroupTypes[TypeIndex])) == ExpectedId
			&& Moved.ContainsType(GroupTypes[TypeIndex]) == (ExpectedId != InvalidGroupId);
		const bool bEqual = Moved == Groups;
		if (!bOtherTypesAgree || !bIdAgrees || !Moved.IsShrunk() || bEqual != bExpectedEqual)
		{
			Fail(FString::Printf(TEXT("%stype %d to have id %u, the other types to keep theirs, the groups to be shrunk and to be equal to the ones")
				TEXT(" before %d, got id %u, other types kept %d, shrunk %d, equal %d"), MismatchInGroupsOfMove, TypeIndex, ExpectedId
				, bExpectedEqual ? 1 : 0, ReadId(Moved.GetID(GroupTypes[TypeIndex])), bOtherTypesAgree ? 1 : 0, Moved.IsShrunk() ? 1 : 0
				, bEqual ? 1 : 0));
		}
	}

	/**
	 * Runs, on the groups of the archetypes of the entities Op names, the value operations the entity manager runs to move them.
	 * A value operation that goes wrong is reported here, before the entity manager asserts on what it made.
	 */
	void CheckGroupsOfMoves(const FEntityOp& Op)
	{
		const auto GetGroups = [this](const FMassEntityHandle Handle) -> const FArchetypeGroups&
			{
				return EntityManager->GetGroupsForArchetype(EntityManager->GetArchetypeForEntity(Handle));
			};
		switch (Op.Kind)
		{
		case EEntityOp::Group:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				CheckGroupsOfGrouping(GetGroups(Handle), Op.TypeIndex, Op.Id);
			}
			break;
		case EEntityOp::Flush:
			for (const FMassEntityHandle Handle : LiveHandles)
			{
				// one group after another, in the order of filing: the flush applies them in its own order, one by one as well
				FArchetypeGroups Groups = GetGroups(Handle);
				for (const FFiling& Filing : Op.Filings)
				{
					if (Filing.Entities.Contains(Handle) && !HasFailed())
					{
						Groups = CheckGroupsOfGrouping(Groups, Filing.TypeIndex, Filing.Id);
					}
				}
			}
			break;
		case EEntityOp::Remove:
		{
			const FArchetypeGroups& Groups = GetGroups(Op.Entities[0]);
			CheckGroupsOfMove(Groups, Groups.Remove(GroupTypes[Op.TypeIndex]), Op.TypeIndex, InvalidGroupId
				, !Groups.ContainsType(GroupTypes[Op.TypeIndex]));
			break;
		}
		default:
			break;
		}
	}

	void SetValues(const FEntityOp& Op)
	{
		for (int32 Index = 0; Index < Op.Entities.Num(); ++Index)
		{
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Op.Entities[Index]).Value = Op.FirstToken + Index;
			EntityManager->GetFragmentDataChecked<FTestFragment_Large>(Op.Entities[Index]) = MakeLarge(Op.FirstToken + Index);
		}
	}

	/**
	 * Applies Op to the entity manager.
	 * A creation has the entities it made added to Op.
	 */
	void ApplyToEntities(FEntityOp& Op)
	{
		switch (Op.Kind)
		{
		case EEntityOp::Create:
		{
			const int32 Count = 1 + Draw(MaxCreatedPerStep);
			EntityManager->BatchCreateEntities(BaseArchetypes[Op.TagMask], Count, Op.Entities);
			Op.FirstToken = NextToken;
			NextToken += Count;
			SetValues(Op);
			LiveHandles.Append(Op.Entities);
			break;
		}
		case EEntityOp::Destroy:
			EntityManager->BatchDestroyEntities(Op.Entities);
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				LiveHandles.RemoveSingleSwap(Handle);
			}
			break;
		case EEntityOp::Group:
		{
			const FArchetypeGroupHandle GroupHandle(GroupTypes[Op.TypeIndex], FArchetypeGroupID(Op.Id));
			if (Op.Form == EGroupingForm::HandleByHandle)
			{
				for (const FMassEntityHandle& Handle : Op.Entities)
				{
					EntityManager->BatchGroupEntities(GroupHandle, MakeArrayView(&Handle, 1));
				}
			}
			else if (Op.Form == EGroupingForm::Handles)
			{
				EntityManager->BatchGroupEntities(GroupHandle, MakeArrayView(Op.Entities));
			}
			else
			{
				TArray<FMassArchetypeEntityCollection> Collections;
				UE::Mass::Utils::CreateEntityCollections(*EntityManager, Op.Entities, FMassArchetypeEntityCollection::FoldDuplicates, Collections);
				EntityManager->BatchGroupEntities(GroupHandle, MakeArrayView(Collections));
			}
			break;
		}
		case EEntityOp::Flush:
			for (const FFiling& Filing : Op.Filings)
			{
				EntityManager->Defer().PushCommand<UE::Mass::Command::FGroupEntities>(
					FArchetypeGroupHandle(GroupTypes[Filing.TypeIndex], FArchetypeGroupID(Filing.Id)), TArray<FMassEntityHandle>(Filing.Entities));
			}
			EntityManager->FlushCommands();
			break;
		case EEntityOp::GroupInvalid:
		{
			const FArchetypeGroupHandle GroupHandle = Op.bInvalidType ? FArchetypeGroupHandle(FArchetypeGroupType(), FArchetypeGroupID(Op.Id))
				: FArchetypeGroupHandle(GroupTypes[Op.TypeIndex], FArchetypeGroupID(InvalidGroupId));
			// unless NO_LOGGING is set the call warns of the handle, which the sequence gives on purpose
			const FExpectedInvalidHandleWarning ExpectedWarning;
			EntityManager->BatchGroupEntities(GroupHandle, MakeArrayView(Op.Entities));
			break;
		}
		case EEntityOp::Remove:
			EntityManager->RemoveEntityFromGroupType(Op.Entities[0], GroupTypes[Op.TypeIndex]);
			break;
		case EEntityOp::ToggleTag:
			if ((Entities.FindChecked(Op.Entities[0]).TagMask & (1 << Op.TagIndex)) != 0)
			{
				EntityManager->RemoveTagFromEntity(Op.Entities[0], TagTypes[Op.TagIndex]);
			}
			else
			{
				EntityManager->AddTagToEntity(Op.Entities[0], TagTypes[Op.TagIndex]);
			}
			break;
		case EEntityOp::SetValue:
			Op.FirstToken = NextToken;
			NextToken += Op.Entities.Num();
			SetValues(Op);
			break;
		default:
			checkNoEntry();
		}
	}

	/** @return what the entity manager says of the live entities and of the ones Op names. */
	TMap<FMassEntityHandle, FObservedEntity> ObserveEntities(const FEntityOp& Op) const
	{
		TMap<FMassEntityHandle, FObservedEntity> Observed;
		const auto Observe = [this, &Observed](const FMassEntityHandle Handle)
			{
				if (Observed.Contains(Handle))
				{
					return;
				}
				FObservedEntity& Entity = Observed.Add(Handle);
				Entity.bIsValid = EntityManager->IsEntityValid(Handle);
				if (!Entity.bIsValid)
				{
					return;
				}
				Entity.Archetype = EntityManager->GetArchetypeForEntity(Handle);
				for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
				{
					Entity.bHasTag[TagIndex] = EntityManager->DoesEntityHaveElement(Handle, TagTypes[TagIndex]);
				}
				const FArchetypeGroups& ArchetypeGroups = EntityManager->GetGroupsForArchetype(Entity.Archetype);
				for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
				{
					const FArchetypeGroupHandle GroupHandle = EntityManager->GetGroupForEntity(Handle, GroupTypes[TypeIndex]);
					Entity.bGroupIsOfType[TypeIndex] = GroupHandle.GetGroupType() == GroupTypes[TypeIndex];
					Entity.GroupIds[TypeIndex] = ReadId(GroupHandle.GetGroupID());
					Entity.bArchetypeHasGroup[TypeIndex] = ArchetypeGroups.ContainsType(GroupTypes[TypeIndex]);
					Entity.ArchetypeGroupIds[TypeIndex] = ReadId(ArchetypeGroups.GetID(GroupTypes[TypeIndex]));
				}
				Entity.bArchetypeGroupsAreShrunk = ArchetypeGroups.IsShrunk();
				Entity.Token = EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value;
				Entity.Large = EntityManager->GetFragmentDataChecked<FTestFragment_Large>(Handle);
			};
		for (const FMassEntityHandle Handle : LiveHandles)
		{
			Observe(Handle);
		}
		for (const FMassEntityHandle Handle : Op.Entities)
		{
			Observe(Handle);
		}
		return Observed;
	}

	/**
	 * @param Expected What the rules of VariantOfRules make of the entities.
	 * @param ArchetypesKnown The archetypes entities were in earlier, by the rules of VariantOfRules.
	 *	Without them the entities at hand are compared alone.
	 * @return the first difference between what the entity manager says and Expected, or nothing.
	 */
	FString FindEntityMismatch(const EArchetypeGroupsModelVariant VariantOfRules, const TMap<FMassEntityHandle, FModelEntity>& Expected
		, const TMap<FMassEntityHandle, FObservedEntity>& Observed, const FArchetypeIndex* const ArchetypesKnown) const
	{
		for (const TPair<FMassEntityHandle, FObservedEntity>& Pair : Observed)
		{
			if (Pair.Value.bIsValid != Expected.Contains(Pair.Key))
			{
				return FString::Printf(TEXT("%sentity %d to be %s"), MismatchInLiveEntities, Pair.Key.Index
					, Pair.Value.bIsValid ? TEXT("destroyed, its handle is valid") : TEXT("live, its handle is not valid"));
			}
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			if (!Observed.Contains(Pair.Key))
			{
				return FString::Printf(TEXT("%sentity %d to be among the entities the driver keeps"), MismatchInDriver, Pair.Key.Index);
			}
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FObservedEntity& Entity = Observed.FindChecked(Pair.Key);
			for (int32 TagIndex = 0; TagIndex < NumTags; ++TagIndex)
			{
				if (Entity.bHasTag[TagIndex] != ((Pair.Value.TagMask & (1 << TagIndex)) != 0))
				{
					return FString::Printf(TEXT("%sentity %d (%s) to have tag %d as its tags say, it has %d"), MismatchInEntityTags, Pair.Key.Index
						, *Pair.Value.Describe(), TagIndex, Entity.bHasTag[TagIndex] ? 1 : 0);
				}
			}
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FObservedEntity& Entity = Observed.FindChecked(Pair.Key);
			for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
			{
				if (!Entity.bGroupIsOfType[TypeIndex] || Entity.GroupIds[TypeIndex] != Pair.Value.GetOrderedId(TypeIndex))
				{
					return FString::Printf(TEXT("%sentity %d (%s) to have id %u for type %d, got %u, of the type asked for %d")
						, MismatchInEntityGroups, Pair.Key.Index, *Pair.Value.Describe(), Pair.Value.GetOrderedId(TypeIndex), TypeIndex
						, Entity.GroupIds[TypeIndex], Entity.bGroupIsOfType[TypeIndex] ? 1 : 0);
				}
			}
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FObservedEntity& Entity = Observed.FindChecked(Pair.Key);
			const FTestFragment_Large ExpectedLarge = MakeLarge(Pair.Value.Token);
			const bool bLargeAgrees = FMemory::Memcmp(Entity.Large.Value, ExpectedLarge.Value, sizeof(ExpectedLarge.Value)) == 0;
			if (Entity.Token != Pair.Value.Token || !bLargeAgrees)
			{
				return FString::Printf(TEXT("%sentity %d (%s) to hold its token, got %d, large fragment agrees %d"), MismatchInFragmentValues
					, Pair.Key.Index, *Pair.Value.Describe(), Entity.Token, bLargeAgrees ? 1 : 0);
			}
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FObservedEntity& Entity = Observed.FindChecked(Pair.Key);
			bool bAgrees = Entity.bArchetypeGroupsAreShrunk;
			for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
			{
				bAgrees &= Entity.bArchetypeHasGroup[TypeIndex] == Pair.Value.Groups[TypeIndex].IsSet()
					&& Entity.ArchetypeGroupIds[TypeIndex] == Pair.Value.GetOrderedId(TypeIndex);
			}
			if (!bAgrees)
			{
				return FString::Printf(TEXT("%sthe archetype of entity %d (%s) to have its groups in shrunk form, got has %d %d %d, ids %u %u %u")
					TEXT(", shrunk %d"), MismatchInArchetypeGroups, Pair.Key.Index, *Pair.Value.Describe(), Entity.bArchetypeHasGroup[0] ? 1 : 0
					, Entity.bArchetypeHasGroup[1] ? 1 : 0, Entity.bArchetypeHasGroup[2] ? 1 : 0, Entity.ArchetypeGroupIds[0]
					, Entity.ArchetypeGroupIds[1], Entity.ArchetypeGroupIds[2], Entity.bArchetypeGroupsAreShrunk ? 1 : 0);
				static_assert(NumEntityGroupTypes == 3, "The mismatch lists every type.");
			}
		}

		// an archetype per key and a key per archetype, among the archetypes created for the tags, the ones known and the ones of the entities
		FArchetypeIndex Archetypes;
		for (int32 TagMask = 0; TagMask < NumBaseArchetypes; ++TagMask)
		{
			FArchetypeKey Key;
			Key.TagMask = TagMask;
			Archetypes.ArchetypeOfKey.Add(Key, BaseArchetypes[TagMask]);
			Archetypes.KeyOfArchetype.Add(BaseArchetypes[TagMask], Key);
		}
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FArchetypeKey Key(VariantOfRules, Pair.Value);
			const FMassArchetypeHandle& Archetype = Observed.FindChecked(Pair.Key).Archetype;
			const FMassArchetypeHandle* ArchetypeOfKey = Archetypes.ArchetypeOfKey.Find(Key);
			const FArchetypeKey* KeyOfArchetype = Archetypes.KeyOfArchetype.Find(Archetype);
			if (ArchetypesKnown != nullptr)
			{
				ArchetypeOfKey = ArchetypeOfKey != nullptr ? ArchetypeOfKey : ArchetypesKnown->ArchetypeOfKey.Find(Key);
				KeyOfArchetype = KeyOfArchetype != nullptr ? KeyOfArchetype : ArchetypesKnown->KeyOfArchetype.Find(Archetype);
			}
			if (ArchetypeOfKey != nullptr && *ArchetypeOfKey != Archetype)
			{
				return FString::Printf(TEXT("%sentity %d (%s) to be in the archetype of the entities like it, it is in another")
					, MismatchInArchetypeSharing, Pair.Key.Index, *Key.Describe());
			}
			if (KeyOfArchetype != nullptr && !(*KeyOfArchetype == Key))
			{
				return FString::Printf(TEXT("%sentity %d (%s) to be in another archetype than the entities of (%s), it shares theirs")
					, MismatchInArchetypeSharing, Pair.Key.Index, *Key.Describe(), *KeyOfArchetype->Describe());
			}
			Archetypes.ArchetypeOfKey.Add(Key, Archetype);
			Archetypes.KeyOfArchetype.Add(Archetype, Key);
		}
		return FString();
	}

	/** Runs the query Op names and records what it visits. */
	FObservedVisit RunQuery(const FEntityOp& Op)
	{
		FObservedVisit Visit;
		const auto RecordChunk = [&Visit](FMassExecutionContext& Context)
			{
				Visit.Chunks.Emplace(Context.GetEntities());
			};
		FMassExecutionContext ExecutionContext(*EntityManager);
		if (Op.bKeptQuery)
		{
			KeptQuery.ForEachEntityChunk(ExecutionContext, RecordChunk);
			return Visit;
		}
		FMassEntityQuery Query(EntityManager.ToSharedPtr());
		Query.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);
		if (Op.bDescending)
		{
			Query.GroupBy(GroupTypes[Op.TypeIndex], [](const FArchetypeGroupID A, const FArchetypeGroupID B) { return B < A; });
		}
		else
		{
			Query.GroupBy(GroupTypes[Op.TypeIndex]);
		}
		Query.ForEachEntityChunk(ExecutionContext, RecordChunk);
		return Visit;
	}

	/** @return the first difference between what the query of Op visited and what the rules of VariantOfRules say, or nothing. */
	FString FindVisitMismatch(const EArchetypeGroupsModelVariant VariantOfRules, const FEntityOp& Op, const FObservedVisit& Visit) const
	{
		TSet<FMassEntityHandle> Visited;
		for (const TArray<FMassEntityHandle>& Chunk : Visit.Chunks)
		{
			for (const FMassEntityHandle Handle : Chunk)
			{
				bool bVisitedBefore = false;
				Visited.Add(Handle, &bVisitedBefore);
				if (bVisitedBefore || !Entities.Contains(Handle))
				{
					return FString::Printf(TEXT("%sentity %d to be visited %s"), MismatchInVisitedEntities, Handle.Index
						, bVisitedBefore ? TEXT("once, it is visited again") : TEXT("only while it is live, it is not"));
				}
			}
		}
		if (Visited.Num() != Entities.Num())
		{
			return FString::Printf(TEXT("%s%d entities to be visited, %d are"), MismatchInVisitedEntities, Entities.Num(), Visited.Num());
		}

		TOptional<uint32> IdOfPreviousChunk;
		for (const TArray<FMassEntityHandle>& Chunk : Visit.Chunks)
		{
			const uint32 IdOfChunk = Entities.FindChecked(Chunk[0]).GetOrderedId(Op.TypeIndex);
			for (const FMassEntityHandle Handle : Chunk)
			{
				if (Entities.FindChecked(Handle).GetOrderedId(Op.TypeIndex) != IdOfChunk)
				{
					return FString::Printf(TEXT("%sthe entities of one chunk to have one id of type %d, entity %d has another than %u")
						, MismatchInChunks, Op.TypeIndex, Handle.Index, IdOfChunk);
				}
			}
			if (IdOfPreviousChunk.IsSet() && FEntityRules::IsVisitedBefore(VariantOfRules, Op.bDescending, IdOfChunk, *IdOfPreviousChunk))
			{
				return FString::Printf(TEXT("%sid %u of type %d to be visited before id %u, it is visited after it"), MismatchInIterationOrder
					, IdOfChunk, Op.TypeIndex, *IdOfPreviousChunk);
			}
			IdOfPreviousChunk = IdOfChunk;
		}
		return FString();
	}

	/** Counts what the query of Op reached, by what the reference rules say of the entities. */
	void CountVisit(const FEntityOp& Op)
	{
		TSet<uint32> Ids;
		TSet<FArchetypeKey> Keys;
		bool bHasLowId = false;
		bool bHasHighId = false;
		bool bHasEntityWithoutGroup = false;
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Entities)
		{
			const TOptional<uint32>& Group = Pair.Value.Groups[Op.TypeIndex];
			Ids.Add(Pair.Value.GetOrderedId(Op.TypeIndex));
			Keys.Add(FArchetypeKey(EArchetypeGroupsModelVariant::Reference, Pair.Value));
			bHasLowId |= Group.IsSet() && *Group < FirstIdOrderedAsNegative;
			bHasHighId |= Group.IsSet() && *Group >= FirstIdOrderedAsNegative;
			bHasEntityWithoutGroup |= !Group.IsSet();
		}
		constexpr int32 MinIdsOfOrderedVisit = 3;
		Coverage.NumVisitsOfSeveralIds[Op.bDescending ? 1 : 0] += Ids.Num() >= MinIdsOfOrderedVisit ? 1 : 0;
		Coverage.NumVisitsOfLowAndHighIds += (bHasLowId && bHasHighId) ? 1 : 0;
		Coverage.NumVisitsOfEntitiesWithoutGroup += (bHasEntityWithoutGroup && bHasLowId && bHasHighId) ? 1 : 0;
		Coverage.NumVisitsOfSeveralArchetypesOfOneId += Keys.Num() > Ids.Num() ? 1 : 0;
		if (Op.bKeptQuery)
		{
			// a later visit of the kept query reads the ids of the archetypes added since the one before it
			const uint32 ArchetypeDataVersion = EntityManager->GetArchetypeDataVersion();
			const bool bHasNewArchetypes = ArchetypeDataVersionAtLastKeptVisit.IsSet() && ArchetypeDataVersion > *ArchetypeDataVersionAtLastKeptVisit;
			Coverage.NumVisitsOfKeptQueryAfterNewArchetypes += bHasNewArchetypes ? 1 : 0;
			ArchetypeDataVersionAtLastKeptVisit = ArchetypeDataVersion;
		}
	}

	/** Counts what Op reached, by what the reference rules say of the entities before and after it. */
	void CountEntityOp(const FEntityOp& Op, const TMap<FMassEntityHandle, FModelEntity>& Before)
	{
		int32 NumRegrouped = 0;
		int32 NumIntoKnown = 0;
		int32 NumIntoNew = 0;
		int32 NumIntoKnownWithFreeSlot = 0;
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Entities)
		{
			const FModelEntity* const EntityBefore = Before.Find(Pair.Key);
			if (EntityBefore == nullptr)
			{
				continue;
			}
			const bool bRegrouped = !EntityBefore->HasSameGroups(Pair.Value);
			NumRegrouped += bRegrouped ? 1 : 0;
			if (bRegrouped || EntityBefore->TagMask != Pair.Value.TagMask)
			{
				const bool bIsKnown = KnownArchetypes.ArchetypeOfKey.Contains(FArchetypeKey(EArchetypeGroupsModelVariant::Reference, Pair.Value));
				bool bHasFreeSlot = false;
				for (int32 TypeIndex = 0; TypeIndex + 1 < NumEntityGroupTypes; ++TypeIndex)
				{
					bHasFreeSlot |= !Pair.Value.Groups[TypeIndex].IsSet() && Pair.Value.Groups[TypeIndex + 1].IsSet();
				}
				NumIntoKnown += bIsKnown ? 1 : 0;
				NumIntoNew += !bIsKnown ? 1 : 0;
				NumIntoKnownWithFreeSlot += (bIsKnown && bHasFreeSlot) ? 1 : 0;
			}
		}
		Coverage.NumMovesIntoKnownArchetype += NumIntoKnown > 0 ? 1 : 0;
		Coverage.NumMovesIntoNewArchetype += NumIntoNew > 0 ? 1 : 0;
		Coverage.NumMovesIntoKnownArchetypeWithFreeSlot += NumIntoKnownWithFreeSlot > 0 ? 1 : 0;

		switch (Op.Kind)
		{
		case EEntityOp::Destroy:
			Coverage.NumEntitiesDestroyed += Op.Entities.Num();
			break;
		case EEntityOp::Group:
		{
			TSet<FMassEntityHandle> Named;
			TSet<FArchetypeKey> Keys;
			bool bNamesMember = false;
			bool bNamesEntityOfOtherId = false;
			bool bNamesEntityOfOtherTypesAlone = false;
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				const FModelEntity& Entity = Before.FindChecked(Handle);
				Named.Add(Handle);
				Keys.Add(FArchetypeKey(EArchetypeGroupsModelVariant::Reference, Entity));
				bNamesMember |= Entity.Groups[Op.TypeIndex] == Op.Id;
				bNamesEntityOfOtherId |= Entity.Groups[Op.TypeIndex].IsSet() && *Entity.Groups[Op.TypeIndex] != Op.Id;
				bNamesEntityOfOtherTypesAlone |= !Entity.Groups[Op.TypeIndex].IsSet() && Entity.HasGroups();
			}
			Coverage.NumGroupings[static_cast<int32>(Op.Form)] += NumRegrouped > 0 ? 1 : 0;
			Coverage.NumGroupingsOfMember += bNamesMember ? 1 : 0;
			Coverage.NumGroupingsOverOtherId += bNamesEntityOfOtherId ? 1 : 0;
			Coverage.NumGroupingsBesideOtherTypes += bNamesEntityOfOtherTypesAlone ? 1 : 0;
			Coverage.NumGroupingsAcrossArchetypes += (Keys.Num() > 1 && Op.Form != EGroupingForm::HandleByHandle) ? 1 : 0;
			Coverage.NumGroupingsWithRepeatedHandles += (Named.Num() < Op.Entities.Num() && Op.Form == EGroupingForm::Handles) ? 1 : 0;
			Coverage.NumGroupingsUnderHighId += (NumRegrouped > 0 && Op.Id >= FirstIdOrderedAsNegative) ? 1 : 0;
			break;
		}
		case EEntityOp::Flush:
		{
			bool bFilesSeveralIds = false;
			bool bFilesSeveralTypes = false;
			bool bFilesOneGroupTwice = false;
			for (int32 FilingIndex = 0; FilingIndex < Op.Filings.Num(); ++FilingIndex)
			{
				const FFiling& Filing = Op.Filings[FilingIndex];
				for (int32 OtherIndex = FilingIndex + 1; OtherIndex < Op.Filings.Num(); ++OtherIndex)
				{
					const FFiling& Other = Op.Filings[OtherIndex];
					const bool bShareEntity = Filing.Entities.ContainsByPredicate([&Other](const FMassEntityHandle Handle)
						{
							return Other.Entities.Contains(Handle);
						});
					bFilesSeveralIds |= bShareEntity && Filing.TypeIndex == Other.TypeIndex && Filing.Id != Other.Id;
					bFilesSeveralTypes |= bShareEntity && Filing.TypeIndex != Other.TypeIndex;
					bFilesOneGroupTwice |= Filing.TypeIndex == Other.TypeIndex && Filing.Id == Other.Id;
				}
			}
			Coverage.NumFlushes += NumRegrouped > 0 ? 1 : 0;
			Coverage.NumFlushesFilingSeveralIds += bFilesSeveralIds ? 1 : 0;
			Coverage.NumFlushesFilingSeveralTypes += bFilesSeveralTypes ? 1 : 0;
			Coverage.NumFlushesFilingOneGroupTwice += bFilesOneGroupTwice ? 1 : 0;
			break;
		}
		case EEntityOp::GroupInvalid:
			Coverage.NumGroupingsUnderInvalidId += !Op.bInvalidType ? 1 : 0;
			Coverage.NumGroupingsUnderInvalidType += Op.bInvalidType ? 1 : 0;
			break;
		case EEntityOp::Remove:
		{
			const FModelEntity& Entity = Before.FindChecked(Op.Entities[0]);
			const bool bHadGroup = Entity.Groups[Op.TypeIndex].IsSet();
			bool bHasHigherType = false;
			for (int32 TypeIndex = Op.TypeIndex + 1; TypeIndex < NumEntityGroupTypes; ++TypeIndex)
			{
				bHasHigherType |= Entity.Groups[TypeIndex].IsSet();
			}
			const bool bLeavesGroups = Entities.FindChecked(Op.Entities[0]).HasGroups();
			Coverage.NumRemovalsOfAbsentGroup += !bHadGroup ? 1 : 0;
			Coverage.NumRemovalsOfLastGroup += (bHadGroup && !bLeavesGroups) ? 1 : 0;
			Coverage.NumRemovalsOfHighestType += (bHadGroup && bLeavesGroups && !bHasHigherType) ? 1 : 0;
			Coverage.NumRemovalsBelowOtherType += (bHadGroup && bHasHigherType) ? 1 : 0;
			break;
		}
		case EEntityOp::ToggleTag:
			Coverage.NumTagChangesOfGroupedEntity += Before.FindChecked(Op.Entities[0]).HasGroups() ? 1 : 0;
			break;
		case EEntityOp::SetValue:
			for (const FMassEntityHandle Handle : Op.Entities)
			{
				Coverage.NumValueChangesOfGroupedEntity += Before.FindChecked(Handle).HasGroups() ? 1 : 0;
			}
			break;
		default:
			break;
		}
	}

	void StepEntities()
	{
		FEntityOp Op = MakeEntityOp();
		if (Op.Kind == EEntityOp::Visit)
		{
			StepName = TEXT("a query");
			CompareGroupTypes();
			if (HasFailed())
			{
				return;
			}
			const FObservedVisit Visit = RunQuery(Op);
			const FString Mismatch = FindVisitMismatch(Variant, Op, Visit);
			if (!Mismatch.IsEmpty())
			{
				Fail(FString::Printf(TEXT("%s (%s)"), *Mismatch, *Op.Describe()));
				return;
			}
			if (!FindVisitMismatch(EArchetypeGroupsModelVariant::Reference, Op, Visit).IsEmpty())
			{
				FailReferenceRules();
				return;
			}
			for (const FKnownBadVariant& KnownBad : KnownBadVariants)
			{
				if (KnownBad.Variant >= FirstEntityVariant)
				{
					CountToldApart(KnownBad, FindVisitMismatch(KnownBad.Variant, Op, Visit));
				}
			}
			CountVisit(Op);
			return;
		}

		StepName = TEXT("an operation on the entities");
		CheckGroupsOfMoves(Op);
		if (HasFailed())
		{
			return;
		}
		ApplyToEntities(Op);
		const TMap<FMassEntityHandle, FModelEntity> Before = Entities;
		const TMap<FMassEntityHandle, FObservedEntity> Observed = ObserveEntities(Op);
		const TMap<FMassEntityHandle, FModelEntity> Expected = FEntityRules::Apply(Variant, Before, Op);
		const FString Mismatch = FindEntityMismatch(Variant, Expected, Observed, &KnownArchetypes);
		if (!Mismatch.IsEmpty())
		{
			Fail(FString::Printf(TEXT("%s (%s)"), *Mismatch, *Op.Describe()));
			return;
		}

		// the entities agreed with what the variant under test expects: count what the operation reaches by the reference rules
		Entities = FEntityRules::Apply(EArchetypeGroupsModelVariant::Reference, Before, Op);
		if (!FindEntityMismatch(EArchetypeGroupsModelVariant::Reference, Entities, Observed, nullptr).IsEmpty())
		{
			FailReferenceRules();
			return;
		}
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			if (KnownBad.Variant >= FirstEntityVariant)
			{
				CountToldApart(KnownBad, FindEntityMismatch(KnownBad.Variant, FEntityRules::Apply(KnownBad.Variant, Before, Op), Observed, nullptr));
			}
		}
		CountEntityOp(Op, Before);
		for (const TPair<FMassEntityHandle, FModelEntity>& Pair : Expected)
		{
			const FArchetypeKey Key(Variant, Pair.Value);
			const FMassArchetypeHandle& Archetype = Observed.FindChecked(Pair.Key).Archetype;
			KnownArchetypes.ArchetypeOfKey.Add(Key, Archetype);
			KnownArchetypes.KeyOfArchetype.Add(Archetype, Key);
		}
	}

	/** Compares what the group types and ids say of themselves with the constants the model pins. */
	void CompareConfiguration()
	{
		const bool bInvalidIdAgrees = !FArchetypeGroupID().IsValid() && ReadId(FArchetypeGroupID()) == InvalidGroupId
			&& !FArchetypeGroupID(InvalidGroupId).IsValid() && FArchetypeGroupID(InvalidGroupId - 1).IsValid();
		const bool bInvalidTypeAgrees = !FArchetypeGroupType().IsValid() && ReadType(FArchetypeGroupType()) == InvalidGroupId
			&& FArchetypeGroupType(InvalidGroupId - 1).IsValid();
		const bool bFirstIdAgrees = ReadId(FArchetypeGroupID::First()) == 0 && ReadId(FArchetypeGroupID::First().Next()) == 1;
		if (!bInvalidIdAgrees || !bInvalidTypeAgrees || !bFirstIdAgrees || FArchetypeGroupHandle().IsValid())
		{
			Fail(FString::Printf(TEXT("%sthe id and the type that are not valid to be made of %u, ids to start at 0")
				TEXT(", and a handle made of nothing not to be valid: %d %d %d %d"), MismatchInConfiguration, InvalidGroupId, bInvalidIdAgrees ? 1 : 0
				, bInvalidTypeAgrees ? 1 : 0, bFirstIdAgrees ? 1 : 0, FArchetypeGroupHandle().IsValid() ? 0 : 1));
		}
	}

	/** Compares the group types the entity manager gives for the names of the driver with the ones it gave first. */
	void CompareGroupTypes()
	{
		for (int32 TypeIndex = 0; TypeIndex < NumEntityGroupTypes && !HasFailed(); ++TypeIndex)
		{
			const FArchetypeGroupType Type = EntityManager->FindOrAddArchetypeGroupType(EntityGroupTypeNames[TypeIndex]);
			// built-in relation types may be registered first, so the first type of the driver need not be type 0
			const uint32 ExpectedType = ReadType(GroupTypes[0]) + TypeIndex;
			if (!(Type == GroupTypes[TypeIndex]) || !Type.IsValid() || ReadType(Type) != ExpectedType)
			{
				Fail(FString::Printf(TEXT("%sname %d to give type %u every time, got %u, and %u first"), MismatchInGroupTypes, TypeIndex, ExpectedType
					, ReadType(Type), ReadType(GroupTypes[TypeIndex])));
			}
		}
	}

	/** Counts the operation at hand for a known-bad variant when what the variant expects of it is reported as the mismatch named with it. */
	void CountToldApart(const FKnownBadVariant& KnownBad, const FString& MismatchOfVariant)
	{
		Coverage.NumToldApart[static_cast<int32>(KnownBad.Variant) - 1] += IsReportedAs(MismatchOfVariant, KnownBad.ExpectedMismatch) ? 1 : 0;
	}

	/** The mismatch of Reference is left out: its label could be taken for the one the variant is to be reported with. */
	void FailReferenceRules()
	{
		Fail(FString::Printf(TEXT("%sthe engine to agree with them where it agrees with the rules of the variant, it does not")
			, MismatchInReferenceRules));
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, %s: %s"), Seed, StepIndex, StepName, *Description);
		}
	}

	/**
	 * Silences the warning BatchGroupEntities logs for a handle that is not valid.
	 * Every other LogMass message below Error is silenced with it for as long as an instance lives.
	 */
#if !NO_LOGGING
	struct FExpectedInvalidHandleWarning
	{
		FLogScopedVerbosityOverride Override{ &LogMass, ELogVerbosity::Error };
	};
#else
	struct FExpectedInvalidHandleWarning
	{
		FExpectedInvalidHandleWarning()
		{
		}
	};
#endif // !NO_LOGGING

	/** The type the query the driver keeps is grouped by. */
	static constexpr int32 KeptQueryTypeIndex = 0;

	const TSharedRef<FMassEntityManager> EntityManager;
	const UScriptStruct* TagTypes[NumTags];
	/** The archetype without groups of each set of tags, indexed by the set as a mask of tag indices. */
	FMassArchetypeHandle BaseArchetypes[NumBaseArchetypes];
	FArchetypeGroupType GroupTypes[NumEntityGroupTypes];
	/** A query grouped by one type in the default order, kept so that it sorts archetypes added since it last ran. */
	FMassEntityQuery KeptQuery;
	FGroupsWithFreeSlots EngineValues[NumValues];
	FModelValues Model;
	/** What the model says of each live entity. */
	TMap<FMassEntityHandle, FModelEntity> Entities;
	/** The archetypes entities were in after an operation the engine and the model agreed on, by the rules of the variant under test. */
	FArchetypeIndex KnownArchetypes;
	FRandomStream RandomStream;
	TArray<FMassEntityHandle> LiveHandles;
	FArchetypeGroupsCoverage Coverage;
	FArchetypeGroupsRunResult Result;
	const TCHAR* StepName = TEXT("the start");
	/** What the model expects follows this variant; the sequence never does. */
	const EArchetypeGroupsModelVariant Variant = EArchetypeGroupsModelVariant::Reference;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	/** Unset until the kept query has run once. */
	TOptional<uint32> ArchetypeDataVersionAtLastKeptVisit;
	/**
	 * The token of the next fragment values the driver makes.
	 * Every entity and every value change has one of its own, and none has 0.
	 */
	int32 NextToken = 1;
};

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::ArchetypeGroupsModel
