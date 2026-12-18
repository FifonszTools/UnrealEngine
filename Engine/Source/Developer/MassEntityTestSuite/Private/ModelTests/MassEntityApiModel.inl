// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#pragma once

#include "Logging/LogScopedVerbosityOverride.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityUtils.h"
#include "MassArchetypeData.h"
#include "MassCoreTypes.h"
#include "MassLogging.h"
#include "Math/RandomStream.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructArrayView.h"

//-----------------------------------------------------------------------------
// Model-based test of the synchronous entity API of FMassEntityManager: the calls made on the manager itself, not through a command buffer.
// FEntityApiModel states, per entity the test ever named, whether it is reserved, built or destroyed, and for a built entity
// its composition, the values of its fragments and the values of its shared and const shared fragments.
// GenerateSteps turns a seed into a list of steps, which are plain data: they name entities by an id of the test and never by a handle.
// FEntityApiDriver replays a list of steps against an entity manager of its own and against the model,
// and reports the first return value or observable of the engine that disagrees with the model.
// A step applies to the entities of its list that are in the state its operation needs, and is a no-op for both when none is,
// so any subset of a list of steps can be replayed.
//
// The rules the model states:
// - a reserved entity is valid and not built, has no archetype and no fragment; building it makes it active, releasing it makes it invalid
// - an entity built or created from an archetype has the archetype's elements other than shared fragments, the types of the shared
//   fragment values given, and default fragment values; one built or created from fragment instances has their types and values
// - destroying an entity makes its handle invalid; the batch forms destroy built and reserved entities and skip
//   the entries that are already destroyed or listed twice
// - adding an element an entity has and removing one it lacks change nothing; a fragment added without a value holds the default,
//   a fragment added with an instance or an initializer holds that value, and AddFragmentInstanceListToEntity writes every listed value
// - SwapTagsForEntity removes the first tag and adds the second whichever of them the entity has
// - AddSharedFragmentToEntity and AddConstSharedFragmentToEntity return true when the entity ends up with the value given,
//   false and no change when it has another value of that type; the removals return whether there was a fragment to remove;
//   SwapConstSharedFragmentForEntity adds or replaces
// - the batch composition changes give every listed entity its composition plus the added elements minus the removed ones
// - whatever changes an entity's composition leaves the values of the fragments and shared fragments it keeps as they were
// - MoveEntityToAnotherArchetype gives the entity the target's composition and, when shared fragment values are given, those values
// - entities of equal composition are in one archetype, whose handle never changes, and an archetype counts the entities in it
// - the manager makes no archetype but the ones entities end up in and the ones a call is given;
//   this is compared only where WITH_MASSENTITY_DEBUG gives the number of archetypes, and it counts the archetype an entity is in
//   between the two calls the driver makes to remove shared and const shared fragments in one step
// - GetOrCreateSharedFragment and GetOrCreateConstSharedFragment return the same instance for the same value, however it is given
//
// Where the engine does not do what its documentation says, a constant named bEngine... pins what it does, see below.
//
// Not covered: observers, creation contexts held past the call that returns them, command buffers, processing scopes and other threads,
// which entity index or serial number a reservation gets, sparse elements, archetype groups, relations, chunk fragment values,
// BatchBuildEntities, the AddElementToEntity and RemoveElementFromEntity families, AddCompositionToEntity_GetDelta,
// RemoveCompositionFromEntity and entity compaction.
// Not covered because the engine asserts or ensures on them, so the steps never do them:
// building or releasing a built entity, building or destroying with DestroyEntity an entity that is not in the state named,
// IsEntityBuilt of a destroyed handle, any change of a reserved or destroyed entity, setting the value of a fragment an entity lacks,
// an empty fragment or entity list, BuildEntity with an archetype whose shared fragment types are not those of the values given,
// MoveEntityToAnotherArchetype to the entity's own archetype or, without values, to an archetype with other shared fragment types,
// a batch call that adds a shared fragment type to an entity that has it,
// chunk fragments, shared fragments and sparse elements in the lists of the calls that take fragments or tags,
// batch composition changes and BatchSetEntityFragmentValues over reserved entities, and entity collections that are out of date.
// Not covered although the engine does not do there what its documentation or its other calls say.
// No step can do the first three safely, and no step here can observe the last:
// - IsEntityReserved of a destroyed handle: documented to return whether the handle is valid and reserved, the engine asserts
// - SwapConstSharedFragmentForEntity with the value the entity has: documented to replace the value,
//   the engine ensures when the chunk it finds for the value is the entity's own and moves the entity to another chunk when it is not
// - DoesEntityHaveElement of a chunk fragment type: the engine asserts, with a message that names tags and fragments only
// - the chunk memory size of the archetype an entity is in after a shared or const shared fragment is removed:
//   the calls that remove one do not hand the size of the entity's archetype on, the other calls that change a composition do,
//   and every archetype of this test has the default size, so the two cannot be told apart
// An entity CreateEntity leaves with shared fragment values its composition does not name is only observed and destroyed from then on.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::EntityApiModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make the Model and ModelKnownBadControl tests run that seed alone.
 * The ModelShrink tests run ShrinkTestSeeds whatever this is.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 900;
/** The values of the Float fragment are whole numbers a float holds exactly, which bounds the ids. */
constexpr int32 MaxEntityId = 4095;
/** The generator prefers destroying to creating above this many reserved and built entities. */
constexpr int32 MaxLiveEntities = 120;
constexpr int32 MaxBatchSize = 12;
constexpr int32 NumSharedValues = 3;
constexpr int32 MaxStamp = 1000;
/** The values GetOrCreateShared steps ask for on top of the ones entities are given, which the manager does not hold until one asks. */
constexpr int32 NumExtraSharedValues = 3;

/**
 * AddFragmentToEntity with an initializer has no documentation; "initializer" says it gives the added fragment its first value.
 * The engine also runs it on a fragment the entity already has, which overwrites that fragment's value.
 */
constexpr bool bEngineInitializerRunsOnPresentFragment = true;
/**
 * CreateEntity from fragment instances is documented to associate the shared fragment values given with the entity,
 * as BuildEntity from fragment instances does by putting their types in the entity's archetype.
 * The engine puts the shared fragment types in the entity's archetype too.
 * Set to true, the model expects the archetype of the fragments alone, in a chunk that carries the values:
 * the entity's composition does not name the shared fragments, and reading them through the entity returns the values.
 */
constexpr bool bEngineCreateFromInstancesDropsSharedTypes = false;
/**
 * SwapTagsForEntity is documented to remove the first tag and add the second,
 * so an entity that lacks a tag has it after a swap of that tag for itself.
 * The engine returns before it does anything when the two tags are the same.
 */
constexpr bool bEngineSwapOfOneTagDoesNothing = true;
/**
 * Whether the steps give shared fragment values to CreateEntity from fragment instances.
 * With bEngineCreateFromInstancesDropsSharedTypes set to true,
 * that call fails the checkfSlow of DoesMatchComposition in FMassArchetypeData::AddEntityInternal where DO_GUARD_SLOW is set.
 */
#if DO_GUARD_SLOW
constexpr bool bCreatesFromInstancesWithSharedValues = !bEngineCreateFromInstancesDropsSharedTypes;
#else
constexpr bool bCreatesFromInstancesWithSharedValues = true;
#endif // DO_GUARD_SLOW
/**
 * Whether the handles of destroyed entities are looked at: they have to be invalid and inactive, with no archetype and no fragment.
 * The handles are the ones the manager issued, and which index or serial number a later reservation gets is not looked at.
 * Every one is looked at after every step, so what a replay of some of the steps looks at does not depend on the steps left out.
 */
constexpr bool bComparesDestroyedHandles = true;

enum class EElementKind : uint8
{
	Fragment,
	Tag,
	ChunkFragment,
	SharedFragment,
	ConstSharedFragment,
};

/** The element types the driver builds archetypes and operations from. */
enum class EElement : uint8
{
	FragmentInt,
	FragmentFloat,
	FragmentBool,
	TagA,
	TagB,
	TagC,
	ChunkInt,
	SharedInt,
	SharedFloat,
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
	{ EElementKind::Fragment, TEXT("FragmentInt"), 60 },
	{ EElementKind::Fragment, TEXT("FragmentFloat"), 45 },
	{ EElementKind::Fragment, TEXT("FragmentBool"), 30 },
	{ EElementKind::Tag, TEXT("TagA"), 35 },
	{ EElementKind::Tag, TEXT("TagB"), 30 },
	{ EElementKind::Tag, TEXT("TagC"), 20 },
	{ EElementKind::ChunkFragment, TEXT("ChunkInt"), 25 },
	{ EElementKind::SharedFragment, TEXT("SharedInt"), 30 },
	{ EElementKind::SharedFragment, TEXT("SharedFloat"), 20 },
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
constexpr FElementMask AllElements = MakeMask(NumElements) - 1;
constexpr FElementMask AllFragments = MakeKindMask(EElementKind::Fragment);
constexpr FElementMask AllTags = MakeKindMask(EElementKind::Tag);
constexpr FElementMask AllSharedFragments = MakeKindMask(EElementKind::SharedFragment);
constexpr FElementMask AllConstSharedFragments = MakeKindMask(EElementKind::ConstSharedFragment);
/** The shared and the const shared fragments. */
constexpr FElementMask AllSharedElements = AllSharedFragments | AllConstSharedFragments;
constexpr int32 FirstFragmentIndex = static_cast<int32>(EElement::FragmentInt);
constexpr int32 NumFragments = 3;
constexpr int32 FirstTagIndex = static_cast<int32>(EElement::TagA);
constexpr int32 NumTags = 3;
constexpr int32 FirstSharedIndex = static_cast<int32>(EElement::SharedInt);
/** The shared and the const shared fragments, which follow each other in EElement. */
constexpr int32 NumSharedElements = 3;
constexpr int32 FragmentBoolIndex = static_cast<int32>(EElement::FragmentBool);
static_assert(AllFragments == (MakeMask(FirstFragmentIndex + NumFragments) - MakeMask(FirstFragmentIndex))
	&& AllTags == (MakeMask(FirstTagIndex + NumTags) - MakeMask(FirstTagIndex))
	&& AllSharedElements == (MakeMask(FirstSharedIndex + NumSharedElements) - MakeMask(FirstSharedIndex))
	, "The fragments, the tags and the shared elements each follow each other in EElement.");

/** The value of the shared or const shared fragment of type ElementIndex that the driver creates for ValueIndex. */
constexpr int32 MakeSharedValue(const int32 ElementIndex, const int32 ValueIndex)
{
	return (ElementIndex + 1) * 100 + ValueIndex;
}

/**
 * @return what the fragment of type FragmentIndex of entity Id holds once a step stamped Stamp has written to it, never the default 0
 *	for the Int and the Float fragment.
 */
constexpr int32 MakeFragmentValue(const int32 FragmentIndex, const int32 Id, const int32 Stamp)
{
	return FragmentIndex == FragmentBoolIndex ? ((Id + Stamp) & 1) : Id + (MaxEntityId + 1) * (Stamp % MaxStamp + 1);
}
static_assert(MakeFragmentValue(FirstFragmentIndex, MaxEntityId, MaxStamp - 1) < (1 << 24), "A float holds every value exactly.");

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

/** What a step does: one row per call of the entity manager, or per form of a call. */
enum class EOp : uint8
{
	/** ReserveEntity, once per id. */
	ReserveOne,
	/** BatchReserveEntities(Count, array), which appends. */
	BatchReserveAppend,
	/** BatchReserveEntities(view), which fills. */
	BatchReserveView,
	/** BuildEntity(handle, archetype, shared values). */
	BuildFromArchetype,
	/** BuildEntity(handle, fragment instances, shared values). */
	BuildFromInstances,
	/** BatchCreateReservedEntities. */
	BatchCreateReserved,
	/** CreateEntity(archetype, shared values). */
	CreateFromArchetype,
	/** CreateEntity(fragment instances, shared values). */
	CreateFromInstances,
	/** BatchCreateEntities. */
	BatchCreate,
	DestroyOne,
	ReleaseReserved,
	BatchDestroy,
	BatchDestroyChunks,
	AddFragment,
	AddFragmentWithInitializer,
	AddFragmentList,
	AddFragmentInstances,
	RemoveFragment,
	RemoveFragmentList,
	SetFragmentValues,
	AddTag,
	RemoveTag,
	SwapTags,
	AddShared,
	RemoveShared,
	AddConstShared,
	RemoveConstShared,
	SwapConstShared,
	MoveToArchetype,
	BatchChangeTags,
	BatchChangeFragments,
	BatchChangeComposition,
	BatchAddFragmentInstances,
	BatchAddShared,
	BatchSetFragmentValues,
	BatchRemoveShared,
	GetOrCreateShared,
	MAX
};
constexpr int32 NumOps = static_cast<int32>(EOp::MAX);
constexpr const TCHAR* OpNames[] = {
	TEXT("ReserveOne"), TEXT("BatchReserveAppend"), TEXT("BatchReserveView"), TEXT("BuildFromArchetype"), TEXT("BuildFromInstances")
	, TEXT("BatchCreateReserved"), TEXT("CreateFromArchetype"), TEXT("CreateFromInstances"), TEXT("BatchCreate"), TEXT("DestroyOne")
	, TEXT("ReleaseReserved"), TEXT("BatchDestroy"), TEXT("BatchDestroyChunks"), TEXT("AddFragment"), TEXT("AddFragmentWithInitializer")
	, TEXT("AddFragmentList"), TEXT("AddFragmentInstances"), TEXT("RemoveFragment"), TEXT("RemoveFragmentList"), TEXT("SetFragmentValues")
	, TEXT("AddTag"), TEXT("RemoveTag"), TEXT("SwapTags"), TEXT("AddShared"), TEXT("RemoveShared"), TEXT("AddConstShared")
	, TEXT("RemoveConstShared"), TEXT("SwapConstShared"), TEXT("MoveToArchetype"), TEXT("BatchChangeTags"), TEXT("BatchChangeFragments")
	, TEXT("BatchChangeComposition"), TEXT("BatchAddFragmentInstances"), TEXT("BatchAddShared"), TEXT("BatchSetFragmentValues")
	, TEXT("BatchRemoveShared"), TEXT("GetOrCreateShared") };
static_assert(UE_ARRAY_COUNT(OpNames) == NumOps, "Every operation has a name, in the order of the enum.");

/** @return whether the operation names new entities by FirstId and Count, and not entities there are by Ids. */
constexpr bool IsNamingNewEntities(const EOp Op)
{
	return Op == EOp::ReserveOne || Op == EOp::BatchReserveAppend || Op == EOp::BatchReserveView || Op == EOp::CreateFromArchetype
		|| Op == EOp::CreateFromInstances || Op == EOp::BatchCreate;
}
/** @return whether the operation takes shared fragment values. */
constexpr bool IsTakingSharedValues(const EOp Op)
{
	return Op == EOp::BuildFromArchetype || Op == EOp::BuildFromInstances || Op == EOp::BatchCreateReserved || Op == EOp::CreateFromArchetype
		|| Op == EOp::CreateFromInstances || Op == EOp::BatchCreate || Op == EOp::MoveToArchetype || Op == EOp::BatchChangeComposition
		|| Op == EOp::BatchAddFragmentInstances || Op == EOp::BatchAddShared;
}
/** @return whether the operation is given an archetype, of the composition the step names. */
constexpr bool IsTakingArchetype(const EOp Op)
{
	return Op == EOp::BuildFromArchetype || Op == EOp::BatchCreateReserved || Op == EOp::CreateFromArchetype || Op == EOp::BatchCreate
		|| Op == EOp::MoveToArchetype;
}
/** @return whether the engine call of the operation returns a bool per entity. */
constexpr bool IsReturningBool(const EOp Op)
{
	return Op == EOp::AddShared || Op == EOp::RemoveShared || Op == EOp::AddConstShared || Op == EOp::RemoveConstShared
		|| Op == EOp::SwapConstShared;
}

/** One operation of a run, as data: replaying a list of steps needs nothing but the list. */
struct FStep
{
	bool operator==(const FStep& Other) const = default;

	EOp Op = EOp::GetOrCreateShared;

	/** The operations that name new entities: the ids FirstId up to FirstId + Count - 1. */
	int32 FirstId = 0;
	int32 Count = 0;
	/** The other operations: the entities, of which the step takes the ones its operation applies to. */
	TArray<int32> Ids;

	/**
	 * The operations given an archetype: its composition; a build or a creation from fragment instances: the fragments;
	 * MoveToArchetype: the target.
	 */
	FElementMask Composition = 0;
	/** The lists of fragments or tags of the operations that take one, and what a batch change adds. */
	FElementMask Elements = 0;
	/** What a batch change removes. */
	FElementMask RemovedElements = 0;
	/** The operations on one element; the tag SwapTags removes; the type of GetOrCreateShared. */
	int32 ElementIndex = 0;
	/** The tag SwapTags adds. */
	int32 SecondElementIndex = 0;
	/**
	 * The operations that take shared fragment values: per shared element, counted from FirstSharedIndex, the index of the value given,
	 * or INDEX_NONE for no value of that type.
	 */
	int32 SharedValueIndices[NumSharedElements] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	/** AddShared, AddConstShared, SwapConstShared, GetOrCreateShared: the index of the value. */
	int32 ValueIndex = 0;
	/** The operations that write fragment values: what MakeFragmentValue makes them from. */
	int32 Stamp = 0;
	/** MoveToArchetype: whether SharedValueIndices are given, as the values that replace the entity's. */
	bool bOverride = false;
	/** BatchDestroyChunks, BatchSetFragmentValues: one call per collection with the form that takes one, and not one call with the list. */
	bool bSingleCollectionForm = false;
	/** GetOrCreateShared: 0 gives an instance, 1 constructor arguments, 2 a script struct and memory. */
	int32 AccessForm = 0;
};
constexpr int32 NumAccessForms = 3;

enum class EEntityApiModelVariant : uint8
{
	Reference,
	/** Known-bad: a reserved entity is built, of no element. */
	ReservedIsBuilt,
	/** Known-bad: ReleaseReservedEntity leaves the entity reserved. */
	ReleaseKeepsReserved,
	/** Known-bad: the batch destroy calls skip reserved entities. */
	BatchDestroySkipsReserved,
	/** Known-bad: an entity built or created from fragment instances holds default values. */
	InitialValuesIgnored,
	/** Known-bad: a change of an entity's composition resets the fragments it keeps to their default. */
	MoveResetsFragments,
	/** Known-bad: adding a fragment an entity has resets it to its default. */
	AddPresentFragmentResets,
	/** Known-bad: AddFragmentInstanceListToEntity leaves the fragments the entity has as they are. */
	AddInstancesSkipsPresent,
	/** Known-bad: SwapTagsForEntity does nothing to an entity that lacks the tag to remove. */
	SwapTagsNeedsFrom,
	/** Known-bad: RemoveFragmentListFromEntity does nothing unless the entity has every listed fragment. */
	RemoveListNeedsAll,
	/** Known-bad: the batch composition changes remove nothing. */
	BatchChangeIgnoresRemove,
	/** Known-bad: an entity created from an archetype has the archetype's shared fragment types, not those of the values given. */
	SuitableArchetypeIgnored,
	/** Known-bad: adding a shared or const shared fragment of another value replaces the value and returns true. */
	AddSharedReplaces,
	/** Known-bad: removing a shared or const shared fragment the entity lacks returns true. */
	RemoveAbsentSharedSucceeds,
	/** Known-bad: MoveEntityToAnotherArchetype ignores the shared fragment values given. */
	MoveIgnoresOverride,
	/** Known-bad: SwapConstSharedFragmentForEntity keeps the value the entity has. */
	SwapConstKeepsOld,
	/** Known-bad: an archetype goes on counting the entities destroyed in it. */
	DestroyedStillCounted,
	/** Known-bad: every call of GetOrCreateSharedFragment returns a new instance. */
	SharedNotDeduplicated,
	MAX
};

struct FKnownBadVariant
{
	EEntityApiModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr const TCHAR* MismatchInReturn = TEXT("return value:");
constexpr const TCHAR* MismatchInState = TEXT("entity state:");
constexpr const TCHAR* MismatchInComposition = TEXT("composition:");
constexpr const TCHAR* MismatchInArchetypeHandle = TEXT("archetype handle:");
constexpr const TCHAR* MismatchInFragmentValues = TEXT("fragment values:");
constexpr const TCHAR* MismatchInSharedValues = TEXT("shared values:");
constexpr const TCHAR* MismatchInCounts = TEXT("counts:");
constexpr const TCHAR* MismatchInSharedInstance = TEXT("shared instance:");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EEntityApiModelVariant::ReservedIsBuilt, TEXT("whose reserved entities are built"), MismatchInState },
	{ EEntityApiModelVariant::ReleaseKeepsReserved, TEXT("whose released entities stay reserved"), MismatchInState },
	{ EEntityApiModelVariant::BatchDestroySkipsReserved, TEXT("whose batch destroy calls skip reserved entities"), MismatchInState },
	{ EEntityApiModelVariant::InitialValuesIgnored, TEXT("ignoring the fragment instances entities are made from"), MismatchInFragmentValues },
	{ EEntityApiModelVariant::MoveResetsFragments, TEXT("resetting the fragments an entity keeps when its composition changes")
		, MismatchInFragmentValues },
	{ EEntityApiModelVariant::AddPresentFragmentResets, TEXT("resetting a fragment that is added again"), MismatchInFragmentValues },
	{ EEntityApiModelVariant::AddInstancesSkipsPresent, TEXT("whose added fragment instances leave the fragments there are")
		, MismatchInFragmentValues },
	{ EEntityApiModelVariant::SwapTagsNeedsFrom, TEXT("whose tag swaps need the tag to remove"), MismatchInComposition },
	{ EEntityApiModelVariant::RemoveListNeedsAll, TEXT("whose fragment list removals need every fragment"), MismatchInComposition },
	{ EEntityApiModelVariant::BatchChangeIgnoresRemove, TEXT("whose batch composition changes remove nothing"), MismatchInComposition },
	{ EEntityApiModelVariant::SuitableArchetypeIgnored, TEXT("creating entities with the shared fragment types of the archetype given")
		, MismatchInComposition },
	{ EEntityApiModelVariant::AddSharedReplaces, TEXT("replacing the value of a shared fragment that is added again"), MismatchInReturn },
	{ EEntityApiModelVariant::RemoveAbsentSharedSucceeds, TEXT("reporting the removal of a shared fragment that is not there")
		, MismatchInReturn },
	{ EEntityApiModelVariant::MoveIgnoresOverride, TEXT("whose moves between archetypes ignore the shared fragment values given")
		, MismatchInSharedValues },
	{ EEntityApiModelVariant::SwapConstKeepsOld, TEXT("whose const shared fragment swaps keep the old value"), MismatchInSharedValues },
	{ EEntityApiModelVariant::DestroyedStillCounted, TEXT("whose archetypes count destroyed entities"), MismatchInCounts },
	{ EEntityApiModelVariant::SharedNotDeduplicated, TEXT("whose shared fragments of one value are several instances")
		, MismatchInSharedInstance },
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
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(EEntityApiModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

/** @return whether Text holds Label, letter case included. */
inline bool IsReportedAs(const FString& Text, const TCHAR* const Label)
{
	return Text.Contains(Label, ESearchCase::CaseSensitive);
}

/** What the generated sequence exercised. */
struct FEntityApiCoverage
{
	/** Steps that changed an entity, by the operation; GetOrCreateShared steps change none and have counters of their own. */
	int32 NumEffectiveSteps[NumOps] = {};
	int32 NumNoOpSteps = 0;
	/** Steps after which a reserved entity is compared. */
	int32 NumStepsWithReservedEntities = 0;
	/** Batch destroy steps that destroy a reserved entity. */
	int32 NumBatchDestroysOfReserved = 0;
	/** BatchDestroy steps that destroy an entity and list a destroyed one. */
	int32 NumBatchDestroysWithStale = 0;
	/** BatchDestroy steps that list twice an entity they destroy. */
	int32 NumBatchDestroysWithDuplicates = 0;
	/** BatchDestroy steps that list twice a reserved entity they destroy. */
	int32 NumBatchDestroysWithReservedDuplicates = 0;
	/** Entities built or created from fragment instances. */
	int32 NumEntitiesFromInstances = 0;
	/** Entities given the archetype of an archetype's elements and the types of the values, because the two differ. */
	int32 NumSuitableArchetypeChanges = 0;
	/** Entities created from fragment instances and shared fragment values. */
	int32 NumCreationsFromInstancesWithShared = 0;
	/** Changes of an entity's composition that keep a fragment whose value is not the default. */
	int32 NumMovesKeepingValues = 0;
	/** Fragments added, without a value, to an entity that holds another value than the default in them. */
	int32 NumAddsOfPresentFragments = 0;
	int32 NumAddsOfPresentTags = 0;
	/** Fragments and tags removed from an entity that lacks them. */
	int32 NumRemovalsOfAbsent = 0;
	/** Initializers given for a fragment the entity has, with another value than it holds. */
	int32 NumInitializersOnPresent = 0;
	/** Fragment instances added to an entity that has the fragment, with another value than it holds. */
	int32 NumInstanceWritesToPresent = 0;
	/** The same, by BatchAddFragmentInstancesForEntities. */
	int32 NumBatchInstanceWritesToPresent = 0;
	/** RemoveFragmentListFromEntity calls for an entity that has some of the listed fragments and not all. */
	int32 NumPartialListRemovals = 0;
	/** Tag swaps for an entity that has neither tag. */
	int32 NumSwapsFromAbsent = 0;
	/** Tag swaps for an entity that has both tags. */
	int32 NumSwapsToPresent = 0;
	/** Swaps of a tag for itself for an entity that lacks the tag. */
	int32 NumSwapsOfOneAbsentTag = 0;
	/** Shared fragments added to an entity that has that value. */
	int32 NumSharedAddsOfSameValue = 0;
	/** Const shared fragments added to an entity that has that value. */
	int32 NumConstSharedAddsOfSameValue = 0;
	/** Shared and const shared fragments added to an entity that has another value of the type. */
	int32 NumSharedAddsOfOtherValue = 0;
	int32 NumSharedRemovalsOfAbsent = 0;
	/** Const shared fragment swaps that replace a value by another. */
	int32 NumConstSwapsReplacing = 0;
	/** Moves between archetypes that give the entity other shared fragment values than it has. */
	int32 NumOverridesChangingValues = 0;
	/** Entities from which a batch composition change removes an element. */
	int32 NumBatchRemovals = 0;
	/** Batch steps over entities of several archetypes. */
	int32 NumBatchStepsOverSeveralArchetypes = 0;
	/** Archetypes an entity was found in after the driver knew their handle, so that the two handles were compared. */
	int32 NumArchetypesMetAgain = 0;
	/** Destroyed entities whose handle was looked at in a later step than the one that destroyed them. */
	int32 NumDestroyedHandlesChecked = 0;
	/** The ones of those whose handle names an entity index that a reserved or built entity holds at that time. */
	int32 NumDestroyedHandlesCheckedWithIndexReused = 0;
	/** GetOrCreateShared steps that ask for a value the manager holds. */
	int32 NumSharedValueLookups = 0;
	/** GetOrCreateShared steps that ask for a value the manager does not hold yet. */
	int32 NumSharedValueCreations = 0;
};

enum class EEntityState : uint8
{
	/** No step named the id. */
	Unused,
	Reserved,
	Built,
	Destroyed,
};
constexpr const TCHAR* EntityStateNames[] = { TEXT("unused"), TEXT("reserved"), TEXT("built"), TEXT("destroyed") };

/** What a step is expected to do. */
struct FStepOutcome
{
	/** Per entity the step applies to, in their order, what the call returns, for the operations that return a bool. */
	TArray<bool> Returns;
	bool bChangedAnEntity = false;
};

struct FEntityApiModel
{
	struct FEntity
	{
		EEntityState State = EEntityState::Unused;
		/** For a destroyed entity, the composition it had. */
		FElementMask Composition = 0;
		/** Per fragment, counted from FirstFragmentIndex; 0, the default, for a fragment the entity lacks. */
		int32 FragmentValues[NumFragments] = { 0, 0, 0 };
		/** Per shared element, counted from FirstSharedIndex, the index of its value, or INDEX_NONE. */
		int32 SharedValueIndices[NumSharedElements] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
		/** The entity carries the values of SharedValueIndices without their types being in Composition. */
		bool bHiddenSharedValues = false;
		bool bBuiltWhenDestroyed = false;
	};

	explicit FEntityApiModel(const EEntityApiModelVariant InVariant)
		: Variant(InVariant)
	{
		Entities.SetNum(MaxEntityId + 1);
		KnownCompositions.Add(0);
	}

	static FElementMask GetValueTypes(const FStep& Step)
	{
		FElementMask Types = 0;
		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			Types |= Step.SharedValueIndices[SharedIndex] != INDEX_NONE ? MakeMask(FirstSharedIndex + SharedIndex) : 0;
		}
		return Types;
	}

	/** @return Step with every argument brought into the range its operation takes, and no shared values for an operation that takes none. */
	static FStep Normalize(const FStep& InStep)
	{
		FStep Step = InStep;
		Step.Op = Step.Op < EOp::MAX ? Step.Op : EOp::GetOrCreateShared;
		Step.ElementIndex = FMath::Clamp(Step.ElementIndex, 0, NumElements - 1);
		Step.SecondElementIndex = FMath::Clamp(Step.SecondElementIndex, 0, NumElements - 1);
		Step.Count = FMath::Clamp(Step.Count, 1, MaxBatchSize);
		Step.Stamp = FMath::Max(Step.Stamp, 0);
		Step.ValueIndex = FMath::Clamp(Step.ValueIndex, 0
			, NumSharedValues - 1 + (Step.Op == EOp::GetOrCreateShared ? NumExtraSharedValues : 0));
		Step.Composition &= AllElements;
		for (int32& SharedValueIndex : Step.SharedValueIndices)
		{
			SharedValueIndex = (SharedValueIndex >= 0 && SharedValueIndex < NumSharedValues) ? SharedValueIndex : INDEX_NONE;
		}
		const auto ClearSharedValues = [&Step]()
		{
			for (int32& SharedValueIndex : Step.SharedValueIndices)
			{
				SharedValueIndex = INDEX_NONE;
			}
		};
		const auto KeepFragments = [](const FElementMask Mask)
		{
			return (Mask & AllFragments) != 0 ? (Mask & AllFragments) : MakeMask(EElement::FragmentInt);
		};
		if (!IsTakingSharedValues(Step.Op))
		{
			ClearSharedValues();
		}

		switch (Step.Op)
		{
		case EOp::BuildFromArchetype:
			// the archetype given has the shared fragment types of the values given
			Step.Composition = (Step.Composition & ~AllSharedElements) | GetValueTypes(Step);
			break;
		case EOp::CreateFromInstances:
			if (!bCreatesFromInstancesWithSharedValues)
			{
				ClearSharedValues();
			}
			Step.Composition = KeepFragments(Step.Composition);
			break;
		case EOp::BuildFromInstances:
			Step.Composition = KeepFragments(Step.Composition);
			break;
		case EOp::AddFragment:
		case EOp::AddFragmentWithInitializer:
		case EOp::RemoveFragment:
			Step.ElementIndex = FMath::Clamp(Step.ElementIndex, FirstFragmentIndex, FirstFragmentIndex + NumFragments - 1);
			break;
		case EOp::AddFragmentList:
		case EOp::AddFragmentInstances:
		case EOp::RemoveFragmentList:
		case EOp::SetFragmentValues:
		case EOp::BatchSetFragmentValues:
			Step.Elements = KeepFragments(Step.Elements);
			break;
		case EOp::AddTag:
		case EOp::RemoveTag:
		case EOp::SwapTags:
			Step.ElementIndex = FMath::Clamp(Step.ElementIndex, FirstTagIndex, FirstTagIndex + NumTags - 1);
			Step.SecondElementIndex = FMath::Clamp(Step.SecondElementIndex, FirstTagIndex, FirstTagIndex + NumTags - 1);
			break;
		case EOp::AddShared:
		case EOp::RemoveShared:
			Step.ElementIndex = FMath::Clamp(Step.ElementIndex, static_cast<int32>(EElement::SharedInt), static_cast<int32>(EElement::SharedFloat));
			break;
		case EOp::AddConstShared:
		case EOp::RemoveConstShared:
		case EOp::SwapConstShared:
			Step.ElementIndex = static_cast<int32>(EElement::ConstSharedInt);
			break;
		case EOp::MoveToArchetype:
			if (Step.bOverride)
			{
				// the values given are those of the target's shared fragment types
				Step.Composition = (Step.Composition & ~AllSharedElements) | GetValueTypes(Step);
			}
			else
			{
				ClearSharedValues();
			}
			break;
		case EOp::BatchChangeTags:
			Step.Elements &= AllTags;
			Step.RemovedElements &= AllTags;
			break;
		case EOp::BatchChangeFragments:
			Step.Elements &= AllFragments;
			Step.RemovedElements &= AllFragments;
			break;
		case EOp::BatchChangeComposition:
			Step.Elements &= AllFragments | AllTags;
			Step.RemovedElements &= (AllFragments | AllTags | AllSharedElements) & ~GetValueTypes(Step);
			break;
		case EOp::BatchAddFragmentInstances:
			Step.Elements = KeepFragments(Step.Elements) | (Step.Elements & AllTags);
			break;
		case EOp::BatchAddShared:
			if (GetValueTypes(Step) == 0)
			{
				Step.SharedValueIndices[0] = 0;
			}
			break;
		case EOp::BatchRemoveShared:
			Step.Elements = (Step.Elements & AllSharedElements) != 0 ? (Step.Elements & AllSharedElements) : MakeMask(EElement::SharedInt);
			break;
		case EOp::GetOrCreateShared:
			Step.ElementIndex = FMath::Clamp(Step.ElementIndex, FirstSharedIndex, FirstSharedIndex + NumSharedElements - 1);
			Step.AccessForm = FMath::Clamp(Step.AccessForm, 0, NumAccessForms - 1);
			break;
		default:
			break;
		}
		return Step;
	}

	bool IsUsed(const int32 Id) const
	{
		return Id >= 1 && Id <= MaxEntityId && Entities[Id].State != EEntityState::Unused;
	}

	/** @return whether a normalized step's operation can be done to Entity. */
	static bool DoesApply(const FStep& Step, const FEntity& Entity)
	{
		const bool bChangeable = Entity.State == EEntityState::Built && !Entity.bHiddenSharedValues;
		switch (Step.Op)
		{
		case EOp::BuildFromArchetype:
		case EOp::BuildFromInstances:
		case EOp::BatchCreateReserved:
		case EOp::ReleaseReserved:
			return Entity.State == EEntityState::Reserved;
		case EOp::DestroyOne:
			return Entity.State == EEntityState::Built;
		case EOp::BatchDestroy:
			return true;
		case EOp::BatchDestroyChunks:
			return Entity.State == EEntityState::Built || Entity.State == EEntityState::Reserved;
		case EOp::SetFragmentValues:
		case EOp::BatchSetFragmentValues:
			return bChangeable && (Entity.Composition & Step.Elements) == Step.Elements;
		case EOp::SwapConstShared:
			// the engine ensures when the value given is the one the entity has
			return bChangeable && ((Entity.Composition & MakeMask(Step.ElementIndex)) == 0
				|| Entity.SharedValueIndices[Step.ElementIndex - FirstSharedIndex] != Step.ValueIndex);
		case EOp::MoveToArchetype:
			return bChangeable && Entity.Composition != Step.Composition
				&& (Step.bOverride || ((Entity.Composition ^ Step.Composition) & AllSharedElements) == 0);
		case EOp::BatchChangeComposition:
		case EOp::BatchAddFragmentInstances:
		case EOp::BatchAddShared:
			return bChangeable && (Entity.Composition & GetValueTypes(Step)) == 0;
		default:
			return bChangeable;
		}
	}

	/**
	 * @return the entities of a normalized step's list that its operation is done to, in the order of the list.
	 *	An id is in it once, except for BatchDestroy, which is given its list as it is.
	 */
	TArray<int32> GetAffectedIds(const FStep& Step) const
	{
		TArray<int32> Ids;
		for (const int32 Id : Step.Ids)
		{
			if (IsUsed(Id) && DoesApply(Step, Entities[Id]) && (Step.Op == EOp::BatchDestroy || !Ids.Contains(Id)))
			{
				Ids.Add(Id);
			}
		}
		return Ids;
	}

	/**
	 * @return whether a normalized step names new entities with unused ids, or an entity in the state its operation needs.
	 * A step that is not valid is skipped by the driver and the model alike.
	 * A valid step whose call changes nothing, such as adding a tag the entity has, is replayed.
	 */
	bool IsValidStep(const FStep& Step) const
	{
		if (Step.Op == EOp::GetOrCreateShared)
		{
			return true;
		}
		if (IsNamingNewEntities(Step.Op))
		{
			if (Step.FirstId < 1 || Step.FirstId + Step.Count - 1 > MaxEntityId)
			{
				return false;
			}
			for (int32 Id = Step.FirstId; Id < Step.FirstId + Step.Count; ++Id)
			{
				if (IsUsed(Id))
				{
					return false;
				}
			}
			return true;
		}
		return GetAffectedIds(Step).Num() > 0;
	}

	/**
	 * Does a normalized, valid step.
	 * @param Ids What GetAffectedIds returned for the step; not read for the operations that name new entities.
	 */
	void Apply(const FStep& Step, const TConstArrayView<int32> Ids, FStepOutcome& Out)
	{
		const FElementMask ValueTypes = GetValueTypes(Step);
		if (IsNamingNewEntities(Step.Op))
		{
			for (int32 Id = Step.FirstId; Id < Step.FirstId + Step.Count; ++Id)
			{
				UsedIds.Add(Id);
				CreateEntity(Step, Id, Entities[Id]);
			}
			Out.bChangedAnEntity = true;
		}
		else if (Step.Op != EOp::GetOrCreateShared)
		{
			TSet<int32> SeenIds;
			TSet<FElementMask> Compositions;
			bool bDestroyedAny = false;
			bool bListedStale = false;
			bool bListedTwice = false;
			bool bDestroyedReserved = false;
			bool bReservedListedTwice = false;
			TSet<int32> IdsDestroyed;
			TSet<int32> ReservedIdsDestroyed;
			for (const int32 Id : Ids)
			{
				FEntity& Entity = Entities[Id];
				const FEntity Before = Entity;
				bool bAlreadySeen = false;
				SeenIds.Add(Id, &bAlreadySeen);
				Compositions.Add(Before.Composition);

				bool bReturn = true;
				ChangeEntity(Step, Id, ValueTypes, Entity, bReturn);
				if (IsReturningBool(Step.Op))
				{
					Out.Returns.Add(bReturn);
				}

				const bool bCompositionChanged = Before.State == EEntityState::Built && Entity.State == EEntityState::Built
					&& Before.Composition != Entity.Composition;
				for (int32 FragmentIndex = 0; FragmentIndex < NumFragments && bCompositionChanged; ++FragmentIndex)
				{
					const bool bKept = (Before.Composition & Entity.Composition & MakeMask(FirstFragmentIndex + FragmentIndex)) != 0;
					int32& Value = Entity.FragmentValues[FragmentIndex];
					if (bKept && Value != 0 && Value == Before.FragmentValues[FragmentIndex])
					{
						++Coverage.NumMovesKeepingValues;
						Value = Variant == EEntityApiModelVariant::MoveResetsFragments ? 0 : Value;
					}
				}
				if (Entity.State == EEntityState::Built)
				{
					KnownCompositions.Add(Entity.Composition);
				}

				const bool bDestroyed = Before.State != EEntityState::Destroyed && Entity.State == EEntityState::Destroyed;
				bDestroyedAny |= bDestroyed;
				bDestroyedReserved |= bDestroyed && Before.State == EEntityState::Reserved;
				bListedStale |= Before.State == EEntityState::Destroyed && !bAlreadySeen;
				bListedTwice |= bAlreadySeen && IdsDestroyed.Contains(Id);
				bReservedListedTwice |= bAlreadySeen && ReservedIdsDestroyed.Contains(Id);
				if (bDestroyed)
				{
					IdsDestroyed.Add(Id);
				}
				if (bDestroyed && Before.State == EEntityState::Reserved)
				{
					ReservedIdsDestroyed.Add(Id);
				}
				Out.bChangedAnEntity |= !AreSame(Before, Entity);
			}
			const bool bBatchDestroy = Step.Op == EOp::BatchDestroy || Step.Op == EOp::BatchDestroyChunks;
			Coverage.NumBatchDestroysOfReserved += (bBatchDestroy && bDestroyedReserved) ? 1 : 0;
			Coverage.NumBatchDestroysWithStale += (Step.Op == EOp::BatchDestroy && bDestroyedAny && bListedStale) ? 1 : 0;
			Coverage.NumBatchDestroysWithDuplicates += (Step.Op == EOp::BatchDestroy && bListedTwice) ? 1 : 0;
			Coverage.NumBatchDestroysWithReservedDuplicates += (Step.Op == EOp::BatchDestroy && bReservedListedTwice) ? 1 : 0;
			Coverage.NumBatchStepsOverSeveralArchetypes += (Step.Op >= EOp::BatchChangeTags && Compositions.Num() > 1) ? 1 : 0;
		}
		else
		{
			bool bAlreadyHeld = Step.ValueIndex < NumSharedValues;
			if (!bAlreadyHeld)
			{
				CreatedExtraSharedValues.Add(MakeSharedValueKey(Step.ElementIndex, Step.ValueIndex), &bAlreadyHeld);
			}
			++(bAlreadyHeld ? Coverage.NumSharedValueLookups : Coverage.NumSharedValueCreations);
		}
		Coverage.NumEffectiveSteps[static_cast<int32>(Step.Op)] += Out.bChangedAnEntity ? 1 : 0;
	}

	/** @return a number that names the value of index ValueIndex of the shared element ElementIndex. */
	static int32 MakeSharedValueKey(const int32 ElementIndex, const int32 ValueIndex)
	{
		return ElementIndex * (NumSharedValues + NumExtraSharedValues) + ValueIndex;
	}

	/** @return whether the manager is expected to hand out one instance per shared fragment value. */
	bool ExpectsDeduplicatedSharedFragments() const
	{
		return Variant != EEntityApiModelVariant::SharedNotDeduplicated;
	}

	/** @return the number of reserved and built entities. */
	int32 CountLiveEntities() const
	{
		int32 NumLive = 0;
		for (const int32 Id : UsedIds)
		{
			NumLive += (Entities[Id].State == EEntityState::Reserved || Entities[Id].State == EEntityState::Built) ? 1 : 0;
		}
		return NumLive;
	}

	/** @return per composition, the number of entities its archetype is expected to count. */
	TMap<FElementMask, int32> CountEntitiesByComposition() const
	{
		TMap<FElementMask, int32> Counts;
		for (const int32 Id : UsedIds)
		{
			const FEntity& Entity = Entities[Id];
			const bool bCountedWhenDestroyed = Variant == EEntityApiModelVariant::DestroyedStillCounted && Entity.State == EEntityState::Destroyed
				&& Entity.bBuiltWhenDestroyed;
			if (Entity.State == EEntityState::Built || bCountedWhenDestroyed)
			{
				++Counts.FindOrAdd(Entity.Composition);
			}
		}
		return Counts;
	}

	/** Indexed by id. */
	TArray<FEntity> Entities;
	/** The ids steps named, in the order they were first named. */
	TArray<int32> UsedIds;
	/** The compositions an archetype is expected to exist for: the ones entities had and the ones of the archetypes given to a call. */
	TSet<FElementMask> KnownCompositions;
	/** The values past the ones entities are given that a GetOrCreateShared step asked for, by MakeSharedValueKey. */
	TSet<int32> CreatedExtraSharedValues;
	FEntityApiCoverage Coverage;
	const EEntityApiModelVariant Variant;

private:
	static bool AreSame(const FEntity& First, const FEntity& Second)
	{
		bool bSame = First.State == Second.State && First.Composition == Second.Composition;
		for (int32 FragmentIndex = 0; FragmentIndex < NumFragments; ++FragmentIndex)
		{
			bSame &= First.FragmentValues[FragmentIndex] == Second.FragmentValues[FragmentIndex];
		}
		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			bSame &= First.SharedValueIndices[SharedIndex] == Second.SharedValueIndices[SharedIndex];
		}
		return bSame;
	}

	/** Adds elements, the fragments with their default value. */
	static void AddElements(FEntity& Entity, const FElementMask Mask)
	{
		Entity.Composition |= Mask;
	}

	/** Removes elements, and with them the values of the fragments and the shared fragments among them. */
	static void RemoveElements(FEntity& Entity, const FElementMask Mask)
	{
		Entity.Composition &= ~Mask;
		for (int32 FragmentIndex = 0; FragmentIndex < NumFragments; ++FragmentIndex)
		{
			if ((Mask & MakeMask(FirstFragmentIndex + FragmentIndex)) != 0)
			{
				Entity.FragmentValues[FragmentIndex] = 0;
			}
		}
		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			if ((Mask & MakeMask(FirstSharedIndex + SharedIndex)) != 0)
			{
				Entity.SharedValueIndices[SharedIndex] = INDEX_NONE;
			}
		}
	}

	static void SetSharedValues(FEntity& Entity, const FStep& Step)
	{
		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			if (Step.SharedValueIndices[SharedIndex] != INDEX_NONE)
			{
				Entity.SharedValueIndices[SharedIndex] = Step.SharedValueIndices[SharedIndex];
			}
		}
	}

	/** Gives the fragments of Mask the values a step stamped Stamp writes for entity Id. */
	static void WriteFragments(FEntity& Entity, const FElementMask Mask, const int32 Id, const int32 Stamp)
	{
		for (int32 FragmentIndex = 0; FragmentIndex < NumFragments; ++FragmentIndex)
		{
			if ((Mask & MakeMask(FirstFragmentIndex + FragmentIndex)) != 0)
			{
				Entity.FragmentValues[FragmentIndex] = MakeFragmentValue(FirstFragmentIndex + FragmentIndex, Id, Stamp);
			}
		}
	}

	/** Makes a built entity of Entity. */
	void BuildEntity(const FStep& Step, const int32 Id, const FElementMask Composition, const bool bFromInstances, FEntity& Entity)
	{
		Entity = FEntity();
		Entity.State = EEntityState::Built;
		Entity.Composition = Composition;
		SetSharedValues(Entity, Step);
		if (bFromInstances)
		{
			++Coverage.NumEntitiesFromInstances;
			if (Variant != EEntityApiModelVariant::InitialValuesIgnored)
			{
				WriteFragments(Entity, Composition & AllFragments, Id, Step.Stamp);
			}
		}
		KnownCompositions.Add(Composition);
	}

	/** @return the composition of an entity made from the archetype and the shared fragment values of Step. */
	FElementMask GetSuitableComposition(const FStep& Step)
	{
		const FElementMask ValueTypes = GetValueTypes(Step);
		KnownCompositions.Add(Step.Composition);
		Coverage.NumSuitableArchetypeChanges += (Step.Composition & AllSharedElements) != ValueTypes ? 1 : 0;
		return Variant == EEntityApiModelVariant::SuitableArchetypeIgnored ? Step.Composition
			: ((Step.Composition & ~AllSharedElements) | ValueTypes);
	}

	/** The operations that name new entities. */
	void CreateEntity(const FStep& Step, const int32 Id, FEntity& Entity)
	{
		const FElementMask ValueTypes = GetValueTypes(Step);
		switch (Step.Op)
		{
		case EOp::CreateFromArchetype:
		case EOp::BatchCreate:
			BuildEntity(Step, Id, GetSuitableComposition(Step), /*bFromInstances=*/false, Entity);
			break;
		case EOp::CreateFromInstances:
		{
			const bool bHidden = bEngineCreateFromInstancesDropsSharedTypes && ValueTypes != 0;
			BuildEntity(Step, Id, Step.Composition | (bHidden ? 0 : ValueTypes), /*bFromInstances=*/true, Entity);
			Entity.bHiddenSharedValues = bHidden;
			Coverage.NumCreationsFromInstancesWithShared += ValueTypes != 0 ? 1 : 0;
			break;
		}
		default:
			Entity = FEntity();
			Entity.State = Variant == EEntityApiModelVariant::ReservedIsBuilt ? EEntityState::Built : EEntityState::Reserved;
			break;
		}
	}

	static void DestroyEntity(FEntity& Entity)
	{
		Entity.bBuiltWhenDestroyed = Entity.State == EEntityState::Built;
		Entity.State = EEntityState::Destroyed;
	}

	/** Adds a fragment without a value. */
	void AddFragment(FEntity& Entity, const int32 FragmentIndex)
	{
		int32& Value = Entity.FragmentValues[FragmentIndex];
		if ((Entity.Composition & MakeMask(FirstFragmentIndex + FragmentIndex)) != 0)
		{
			Coverage.NumAddsOfPresentFragments += Value != 0 ? 1 : 0;
			Value = Variant == EEntityApiModelVariant::AddPresentFragmentResets ? 0 : Value;
		}
		AddElements(Entity, MakeMask(FirstFragmentIndex + FragmentIndex));
	}

	/** Adds a shared or const shared fragment the way AddSharedFragmentToEntity is documented to; @return what the call returns. */
	bool AddShared(FEntity& Entity, const FStep& Step)
	{
		int32& ValueIndex = Entity.SharedValueIndices[Step.ElementIndex - FirstSharedIndex];
		if ((Entity.Composition & MakeMask(Step.ElementIndex)) == 0)
		{
			AddElements(Entity, MakeMask(Step.ElementIndex));
			ValueIndex = Step.ValueIndex;
			return true;
		}
		if (ValueIndex == Step.ValueIndex)
		{
			++(Step.Op == EOp::AddConstShared ? Coverage.NumConstSharedAddsOfSameValue : Coverage.NumSharedAddsOfSameValue);
			return true;
		}
		++Coverage.NumSharedAddsOfOtherValue;
		if (Variant == EEntityApiModelVariant::AddSharedReplaces)
		{
			ValueIndex = Step.ValueIndex;
			return true;
		}
		return false;
	}

	/** The operations on entities there are. */
	void ChangeEntity(const FStep& Step, const int32 Id, const FElementMask ValueTypes, FEntity& Entity, bool& bOutReturn)
	{
		const FElementMask ElementMask = MakeMask(Step.ElementIndex);
		const bool bHasElement = (Entity.Composition & ElementMask) != 0;
		const int32 FragmentIndex = FMath::Clamp(Step.ElementIndex - FirstFragmentIndex, 0, NumFragments - 1);
		const int32 SharedIndex = FMath::Clamp(Step.ElementIndex - FirstSharedIndex, 0, NumSharedElements - 1);
		switch (Step.Op)
		{
		case EOp::BuildFromArchetype:
			BuildEntity(Step, Id, Step.Composition, /*bFromInstances=*/false, Entity);
			break;
		case EOp::BuildFromInstances:
			BuildEntity(Step, Id, Step.Composition | ValueTypes, /*bFromInstances=*/true, Entity);
			break;
		case EOp::BatchCreateReserved:
			BuildEntity(Step, Id, GetSuitableComposition(Step), /*bFromInstances=*/false, Entity);
			break;
		case EOp::DestroyOne:
			DestroyEntity(Entity);
			break;
		case EOp::ReleaseReserved:
			if (Variant != EEntityApiModelVariant::ReleaseKeepsReserved)
			{
				DestroyEntity(Entity);
			}
			break;
		case EOp::BatchDestroy:
		case EOp::BatchDestroyChunks:
			if (Entity.State == EEntityState::Built
				|| (Entity.State == EEntityState::Reserved && Variant != EEntityApiModelVariant::BatchDestroySkipsReserved))
			{
				DestroyEntity(Entity);
			}
			break;
		case EOp::AddFragment:
			AddFragment(Entity, FragmentIndex);
			break;
		case EOp::AddFragmentWithInitializer:
		{
			const int32 NewValue = MakeFragmentValue(Step.ElementIndex, Id, Step.Stamp);
			if (bHasElement)
			{
				Coverage.NumInitializersOnPresent += Entity.FragmentValues[FragmentIndex] != NewValue ? 1 : 0;
			}
			if (!bHasElement || bEngineInitializerRunsOnPresentFragment)
			{
				Entity.FragmentValues[FragmentIndex] = NewValue;
			}
			AddElements(Entity, ElementMask);
			break;
		}
		case EOp::AddFragmentList:
			for (int32 ListedIndex = 0; ListedIndex < NumFragments; ++ListedIndex)
			{
				if ((Step.Elements & MakeMask(FirstFragmentIndex + ListedIndex)) != 0)
				{
					AddFragment(Entity, ListedIndex);
				}
			}
			break;
		case EOp::AddFragmentInstances:
		case EOp::BatchAddFragmentInstances:
			for (int32 ListedIndex = 0; ListedIndex < NumFragments; ++ListedIndex)
			{
				const FElementMask ListedMask = MakeMask(FirstFragmentIndex + ListedIndex);
				if ((Step.Elements & ListedMask) == 0)
				{
					continue;
				}
				const int32 NewValue = MakeFragmentValue(FirstFragmentIndex + ListedIndex, Id, Step.Stamp);
				const bool bPresent = (Entity.Composition & ListedMask) != 0;
				const bool bSingle = Step.Op == EOp::AddFragmentInstances;
				if (bPresent && Entity.FragmentValues[ListedIndex] != NewValue)
				{
					++(bSingle ? Coverage.NumInstanceWritesToPresent : Coverage.NumBatchInstanceWritesToPresent);
				}
				if (!bPresent || !bSingle || Variant != EEntityApiModelVariant::AddInstancesSkipsPresent)
				{
					Entity.FragmentValues[ListedIndex] = NewValue;
				}
			}
			AddElements(Entity, Step.Elements | ValueTypes);
			SetSharedValues(Entity, Step);
			break;
		case EOp::RemoveFragment:
		case EOp::RemoveTag:
			Coverage.NumRemovalsOfAbsent += bHasElement ? 0 : 1;
			RemoveElements(Entity, ElementMask);
			break;
		case EOp::RemoveFragmentList:
		{
			const FElementMask Present = Entity.Composition & Step.Elements;
			Coverage.NumPartialListRemovals += (Present != 0 && Present != Step.Elements) ? 1 : 0;
			if (Present == Step.Elements || Variant != EEntityApiModelVariant::RemoveListNeedsAll)
			{
				RemoveElements(Entity, Present);
			}
			break;
		}
		case EOp::SetFragmentValues:
			WriteFragments(Entity, Step.Elements, Id, Step.Stamp);
			break;
		case EOp::BatchSetFragmentValues:
			// one value per fragment type for every entity of the call
			WriteFragments(Entity, Step.Elements, 0, Step.Stamp);
			break;
		case EOp::AddTag:
			Coverage.NumAddsOfPresentTags += bHasElement ? 1 : 0;
			AddElements(Entity, ElementMask);
			break;
		case EOp::SwapTags:
		{
			const FElementMask ToMask = MakeMask(Step.SecondElementIndex);
			const bool bHasTo = (Entity.Composition & ToMask) != 0;
			if (ToMask == ElementMask)
			{
				Coverage.NumSwapsOfOneAbsentTag += bHasElement ? 0 : 1;
				if (!bEngineSwapOfOneTagDoesNothing)
				{
					AddElements(Entity, ToMask);
				}
				break;
			}
			Coverage.NumSwapsFromAbsent += (!bHasElement && !bHasTo) ? 1 : 0;
			Coverage.NumSwapsToPresent += (bHasElement && bHasTo) ? 1 : 0;
			if (bHasElement || Variant != EEntityApiModelVariant::SwapTagsNeedsFrom)
			{
				RemoveElements(Entity, ElementMask);
				AddElements(Entity, ToMask);
			}
			break;
		}
		case EOp::AddShared:
		case EOp::AddConstShared:
			bOutReturn = AddShared(Entity, Step);
			break;
		case EOp::RemoveShared:
		case EOp::RemoveConstShared:
			Coverage.NumSharedRemovalsOfAbsent += bHasElement ? 0 : 1;
			bOutReturn = bHasElement || Variant == EEntityApiModelVariant::RemoveAbsentSharedSucceeds;
			RemoveElements(Entity, ElementMask);
			break;
		case EOp::SwapConstShared:
			if (bHasElement && Entity.SharedValueIndices[SharedIndex] != Step.ValueIndex)
			{
				++Coverage.NumConstSwapsReplacing;
			}
			if (!bHasElement || Variant != EEntityApiModelVariant::SwapConstKeepsOld)
			{
				Entity.SharedValueIndices[SharedIndex] = Step.ValueIndex;
			}
			AddElements(Entity, ElementMask);
			break;
		case EOp::MoveToArchetype:
		{
			bool bOtherValues = false;
			for (int32 ListedIndex = 0; ListedIndex < NumSharedElements && Step.bOverride; ++ListedIndex)
			{
				const bool bInTarget = (Step.Composition & MakeMask(FirstSharedIndex + ListedIndex)) != 0;
				bOtherValues |= bInTarget && Step.SharedValueIndices[ListedIndex] != Entity.SharedValueIndices[ListedIndex];
				Entity.SharedValueIndices[ListedIndex] = Variant != EEntityApiModelVariant::MoveIgnoresOverride ? Step.SharedValueIndices[ListedIndex]
					: bInTarget ? Entity.SharedValueIndices[ListedIndex] : INDEX_NONE;
			}
			Coverage.NumOverridesChangingValues += bOtherValues ? 1 : 0;
			RemoveElements(Entity, Entity.Composition & ~Step.Composition & ~AllSharedElements);
			Entity.Composition = Step.Composition;
			KnownCompositions.Add(Step.Composition);
			break;
		}
		case EOp::BatchChangeTags:
		case EOp::BatchChangeFragments:
		case EOp::BatchChangeComposition:
		{
			const FElementMask WithAdded = Entity.Composition | Step.Elements | ValueTypes;
			const FElementMask NewComposition = Variant == EEntityApiModelVariant::BatchChangeIgnoresRemove ? WithAdded
				: (WithAdded & ~Step.RemovedElements);
			Coverage.NumBatchRemovals += (WithAdded & Step.RemovedElements) != 0 ? 1 : 0;
			RemoveElements(Entity, Entity.Composition & ~NewComposition);
			AddElements(Entity, NewComposition);
			SetSharedValues(Entity, Step);
			break;
		}
		case EOp::BatchAddShared:
			AddElements(Entity, ValueTypes);
			SetSharedValues(Entity, Step);
			break;
		case EOp::BatchRemoveShared:
			if ((Step.Elements & AllSharedFragments) != 0 && (Step.Elements & AllConstSharedFragments) != 0)
			{
				// two calls, the one for the shared fragments first, so the entity is in an archetype of its own between them
				KnownCompositions.Add(Entity.Composition & ~(Step.Elements & AllSharedFragments));
			}
			RemoveElements(Entity, Entity.Composition & Step.Elements);
			break;
		default:
			break;
		}
	}
};

struct FEntityApiRunResult
{
	/** Empty when the engine agreed with the model. */
	FString Mismatch;
	/** The index, in the replayed list, of the step the mismatch was reported at, or INDEX_NONE. */
	int32 MismatchStepIndex = INDEX_NONE;
	FEntityApiCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...", with "enough" standing for MinCount. */
	const TCHAR* Description;
	int32 (*GetCount)(const FEntityApiCoverage&);
	int32 MinCount;
};
constexpr int32 GetMinEffectiveSteps(const FEntityApiCoverage& Coverage)
{
	int32 MinCount = MAX_int32;
	for (int32 OpIndex = 0; OpIndex < NumOps; ++OpIndex)
	{
		const bool bChangesEntities = OpIndex != static_cast<int32>(EOp::GetOrCreateShared);
		MinCount = (bChangesEntities && Coverage.NumEffectiveSteps[OpIndex] < MinCount) ? Coverage.NumEffectiveSteps[OpIndex] : MinCount;
	}
	return MinCount;
}
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("has every operation on entities change one in enough steps"), &GetMinEffectiveSteps, 3 },
	{ TEXT("compares reserved entities after enough steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumStepsWithReservedEntities; }, 250 },
	{ TEXT("releases reserved entities in enough steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumEffectiveSteps[static_cast<int32>(EOp::ReleaseReserved)]; }, 5 },
	{ TEXT("destroys reserved entities in enough batch steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchDestroysOfReserved; }, 15 },
	{ TEXT("lists destroyed entities in enough batch destroy steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchDestroysWithStale; }, 4 },
	{ TEXT("lists an entity twice in enough batch destroy steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchDestroysWithDuplicates; }, 3 },
	{ TEXT("lists a reserved entity twice in enough batch destroy steps")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchDestroysWithReservedDuplicates; }, 1 },
	{ TEXT("makes enough entities from fragment instances")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumEntitiesFromInstances; }, 40 },
	{ TEXT("makes enough entities from an archetype whose shared fragment types are not those of the values")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSuitableArchetypeChanges; }, 60 },
	{ TEXT("creates enough entities from fragment instances and shared fragment values")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumCreationsFromInstancesWithShared; }
		, bCreatesFromInstancesWithSharedValues ? 12 : 0 },
	{ TEXT("has enough composition changes keep a fragment value")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumMovesKeepingValues; }, 300 },
	{ TEXT("adds enough fragments to entities that hold a value in them")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumAddsOfPresentFragments; }, 12 },
	{ TEXT("adds enough tags to entities that have them"), [](const FEntityApiCoverage& Coverage) { return Coverage.NumAddsOfPresentTags; }, 3 },
	{ TEXT("removes enough fragments and tags from entities that lack them")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumRemovalsOfAbsent; }, 18 },
	{ TEXT("gives enough initializers for fragments the entity has")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumInitializersOnPresent; }, 4 },
	{ TEXT("adds enough fragment instances to entities that have the fragment")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumInstanceWritesToPresent; }, 9 },
	{ TEXT("adds enough fragment instances in batches to entities that have the fragment")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchInstanceWritesToPresent; }, 40 },
	{ TEXT("removes enough fragment lists from entities that have a part of them")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumPartialListRemovals; }, 3 },
	{ TEXT("swaps tags enough times for entities that have neither")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSwapsFromAbsent; }, 3 },
	{ TEXT("swaps tags enough times for entities that have both"), [](const FEntityApiCoverage& Coverage) { return Coverage.NumSwapsToPresent; }, 4 },
	{ TEXT("swaps a tag for itself enough times for entities that lack it")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSwapsOfOneAbsentTag; }, 1 },
	{ TEXT("adds enough shared fragments to entities that have that value")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSharedAddsOfSameValue; }, 3 },
	{ TEXT("adds enough const shared fragments to entities that have that value")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumConstSharedAddsOfSameValue; }, 3 },
	{ TEXT("adds enough shared fragments to entities that have another value")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSharedAddsOfOtherValue; }, 12 },
	{ TEXT("removes enough shared fragments from entities that lack them")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSharedRemovalsOfAbsent; }, 20 },
	{ TEXT("replaces enough const shared fragment values by a swap")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumConstSwapsReplacing; }, 2 },
	{ TEXT("gives enough entities other shared fragment values by a move")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumOverridesChangingValues; }, 2 },
	{ TEXT("removes elements from enough entities by batch composition changes")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchRemovals; }, 120 },
	{ TEXT("runs enough batch steps over entities of several archetypes")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumBatchStepsOverSeveralArchetypes; }, 60 },
	{ TEXT("finds entities in enough archetypes whose handle was known before")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumArchetypesMetAgain; }, 250 },
	{ TEXT("looks at enough handles of entities destroyed in an earlier step")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumDestroyedHandlesChecked; }, bComparesDestroyedHandles ? 50000 : 0 },
	{ TEXT("looks at enough handles of destroyed entities whose entity index a live entity holds")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumDestroyedHandlesCheckedWithIndexReused; }
		, bComparesDestroyedHandles ? 40000 : 0 },
	{ TEXT("asks enough times for a shared fragment value the manager holds")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSharedValueLookups; }, 6 },
	{ TEXT("asks enough times for a shared fragment value the manager does not hold yet")
		, [](const FEntityApiCoverage& Coverage) { return Coverage.NumSharedValueCreations; }, 2 },
};

/** Turns a seed into a list of steps, with a model of its own to know what entities there are. */
struct FEntityApiStepGenerator
{
	explicit FEntityApiStepGenerator(const int32 Seed)
		: Model(EEntityApiModelVariant::Reference)
		, RandomStream(Seed)
	{
	}

	TArray<FStep> Generate(const int32 NumSteps)
	{
		TArray<FStep> Steps;
		while (Steps.Num() < NumSteps)
		{
			FStep Step = MakeStep();
			Step.Stamp = Steps.Num();
			Steps.Add(Step);

			const FStep Normalized = FEntityApiModel::Normalize(Step);
			if (Model.IsValidStep(Normalized))
			{
				FStepOutcome Outcome;
				Model.Apply(Normalized, Model.GetAffectedIds(Normalized), Outcome);
			}
			NextId += IsNamingNewEntities(Step.Op) ? Normalized.Count : 0;
		}
		return Steps;
	}

private:
	using FEntity = FEntityApiModel::FEntity;

	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, 99) < Percent;
	}

	FElementMask MakeSubset(const FElementMask Of, const int32 Percent)
	{
		FElementMask Mask = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Mask |= ((Of & MakeMask(ElementIndex)) != 0 && Roll(Percent)) ? MakeMask(ElementIndex) : 0;
		}
		return Mask;
	}

	FElementMask MakeComposition()
	{
		FElementMask Mask = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Mask |= Roll(ElementInfos[ElementIndex].CompositionShare) ? MakeMask(ElementIndex) : 0;
		}
		return Mask;
	}

	/** Gives Step a value for each shared element with the chance Percent. */
	void RollSharedValues(FStep& Step, const int32 Percent)
	{
		for (int32& SharedValueIndex : Step.SharedValueIndices)
		{
			SharedValueIndex = Roll(Percent) ? RandomStream.RandRange(0, NumSharedValues - 1) : INDEX_NONE;
		}
	}

	/** Appends to Step.Ids up to MaxCount ids of the entities Predicate accepts, each once. */
	void PickIds(FStep& Step, const int32 MaxCount, const TFunctionRef<bool(const FEntity&)> Predicate)
	{
		TArray<int32> Candidates;
		for (const int32 Id : Model.UsedIds)
		{
			if (Predicate(Model.Entities[Id]))
			{
				Candidates.Add(Id);
			}
		}
		const int32 Count = FMath::Min(RandomStream.RandRange(1, MaxCount), Candidates.Num());
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const int32 CandidateIndex = RandomStream.RandRange(0, Candidates.Num() - 1);
			Step.Ids.Add(Candidates[CandidateIndex]);
			Candidates.RemoveAtSwap(CandidateIndex);
		}
	}

	void PickInState(FStep& Step, const int32 MaxCount, const EEntityState State)
	{
		PickIds(Step, MaxCount, [State](const FEntity& Entity) { return Entity.State == State; });
	}

	void PickChangeable(FStep& Step, const int32 MaxCount)
	{
		PickIds(Step, MaxCount, [](const FEntity& Entity) { return Entity.State == EEntityState::Built && !Entity.bHiddenSharedValues; });
	}

	EOp PickOp()
	{
		const int32 NumLive = Model.CountLiveEntities();
		if (NumLive < 12)
		{
			return static_cast<EOp>(RandomStream.RandRange(static_cast<int32>(EOp::ReserveOne), static_cast<int32>(EOp::BatchCreate)));
		}
		if (NumLive > MaxLiveEntities)
		{
			return static_cast<EOp>(RandomStream.RandRange(static_cast<int32>(EOp::DestroyOne), static_cast<int32>(EOp::BatchDestroyChunks)));
		}
		return static_cast<EOp>(RandomStream.RandRange(0, NumOps - 1));
	}

	FStep MakeStep()
	{
		FStep Step;
		Step.Op = PickOp();
		Step.FirstId = NextId;
		Step.Count = RandomStream.RandRange(1, 5);
		Step.ElementIndex = RandomStream.RandRange(0, NumElements - 1);
		Step.SecondElementIndex = RandomStream.RandRange(0, NumElements - 1);
		Step.ValueIndex = RandomStream.RandRange(0, NumSharedValues - 1 + (Step.Op == EOp::GetOrCreateShared ? NumExtraSharedValues : 0));
		Step.bSingleCollectionForm = Roll(50);
		Step.AccessForm = RandomStream.RandRange(0, NumAccessForms - 1);

		switch (Step.Op)
		{
		case EOp::BuildFromArchetype:
		case EOp::BuildFromInstances:
		case EOp::BatchCreateReserved:
			PickInState(Step, 4, EEntityState::Reserved);
			Step.Composition = MakeComposition();
			RollSharedValues(Step, 30);
			break;
		case EOp::CreateFromArchetype:
		case EOp::CreateFromInstances:
		case EOp::BatchCreate:
			Step.Composition = MakeComposition();
			RollSharedValues(Step, 30);
			break;
		case EOp::DestroyOne:
			PickInState(Step, 3, EEntityState::Built);
			break;
		case EOp::ReleaseReserved:
			PickInState(Step, 2, EEntityState::Reserved);
			break;
		case EOp::BatchDestroy:
			PickInState(Step, 4, EEntityState::Built);
			PickInState(Step, 2, EEntityState::Reserved);
			if (Roll(60))
			{
				PickInState(Step, 2, EEntityState::Destroyed);
			}
			if (Roll(50) && Step.Ids.Num() > 0)
			{
				const int32 ListedTwice = Step.Ids[RandomStream.RandRange(0, Step.Ids.Num() - 1)];
				Step.Ids.Add(ListedTwice);
			}
			break;
		case EOp::BatchDestroyChunks:
			PickInState(Step, 5, EEntityState::Built);
			PickInState(Step, 2, EEntityState::Reserved);
			break;
		case EOp::AddFragmentList:
		case EOp::AddFragmentInstances:
		case EOp::RemoveFragmentList:
			PickChangeable(Step, 4);
			Step.Elements = MakeSubset(AllFragments, 55);
			break;
		case EOp::SetFragmentValues:
		case EOp::BatchSetFragmentValues:
		{
			Step.Elements = MakeMask(FirstFragmentIndex + RandomStream.RandRange(0, NumFragments - 1)) | MakeSubset(AllFragments, 25);
			const FElementMask Needed = Step.Elements;
			PickIds(Step, Step.Op == EOp::SetFragmentValues ? 4 : MaxBatchSize, [Needed](const FEntity& Entity)
				{
					return Entity.State == EEntityState::Built && !Entity.bHiddenSharedValues && (Entity.Composition & Needed) == Needed;
				});
			break;
		}
		case EOp::MoveToArchetype:
			PickChangeable(Step, 3);
			Step.bOverride = Roll(50);
			Step.Composition = MakeComposition() & ~AllSharedElements;
			if (Step.bOverride)
			{
				RollSharedValues(Step, 40);
			}
			else if (Step.Ids.Num() > 0)
			{
				// a move without values needs a target with the shared fragment types of the entity
				Step.Composition |= Model.Entities[Step.Ids[0]].Composition & AllSharedElements;
			}
			break;
		case EOp::BatchChangeTags:
		case EOp::BatchChangeFragments:
			PickChangeable(Step, MaxBatchSize);
			Step.Elements = MakeSubset(AllElements, 40);
			Step.RemovedElements = MakeSubset(AllElements, 40);
			break;
		case EOp::BatchChangeComposition:
			RollSharedValues(Step, 15);
			Step.Elements = MakeSubset(AllElements, 25);
			Step.RemovedElements = MakeSubset(AllElements, 25);
			PickWithoutValueTypes(Step);
			break;
		case EOp::BatchAddFragmentInstances:
			RollSharedValues(Step, 15);
			Step.Elements = MakeSubset(AllFragments, 55) | MakeSubset(AllTags, 25);
			// half the batches go to entities that hold a listed fragment, whose value the batch then overwrites
			PickWithoutValueTypes(Step, Roll(50) ? FEntityApiModel::Normalize(Step).Elements & AllFragments : 0);
			break;
		case EOp::BatchAddShared:
			RollSharedValues(Step, 40);
			PickWithoutValueTypes(Step);
			break;
		case EOp::BatchRemoveShared:
			PickChangeable(Step, MaxBatchSize);
			Step.Elements = MakeSubset(AllSharedElements, 50);
			break;
		case EOp::AddShared:
		case EOp::AddConstShared:
			PickChangeable(Step, 4);
			if (Roll(35) && Step.Ids.Num() > 0)
			{
				// the value the first entity has, when it has one
				const int32 SharedIndex = FEntityApiModel::Normalize(Step).ElementIndex - FirstSharedIndex;
				const int32 ValueIndex = Model.Entities[Step.Ids[0]].SharedValueIndices[SharedIndex];
				Step.ValueIndex = ValueIndex != INDEX_NONE ? ValueIndex : Step.ValueIndex;
			}
			break;
		case EOp::SwapTags:
			PickChangeable(Step, 4);
			if (Roll(40))
			{
				// an entity that has both tags of the swap
				FStep WithBoth;
				PickIds(WithBoth, 1, [](const FEntity& Entity)
					{
						return Entity.State == EEntityState::Built && !Entity.bHiddenSharedValues
							&& FMath::CountBits(Entity.Composition & AllTags) > 1;
					});
				for (int32 TagIndex = FirstTagIndex; TagIndex < FirstTagIndex + NumTags && WithBoth.Ids.Num() > 0; ++TagIndex)
				{
					if ((Model.Entities[WithBoth.Ids[0]].Composition & MakeMask(TagIndex)) != 0)
					{
						Step.ElementIndex = Step.SecondElementIndex;
						Step.SecondElementIndex = TagIndex;
					}
				}
				Step.Ids.Append(WithBoth.Ids);
			}
			else if (Roll(25))
			{
				// a swap of a tag for itself
				Step.SecondElementIndex = Step.ElementIndex;
			}
			break;
		default:
			if (!IsNamingNewEntities(Step.Op) && Step.Op != EOp::GetOrCreateShared)
			{
				PickChangeable(Step, 4);
			}
			break;
		}
		// any used entity on top: the step has to leave it alone when the operation does not apply to it
		if (!IsNamingNewEntities(Step.Op) && Step.Op != EOp::BatchDestroy && Model.UsedIds.Num() > 0 && Roll(20))
		{
			Step.Ids.Add(Model.UsedIds[RandomStream.RandRange(0, Model.UsedIds.Num() - 1)]);
		}
		return Step;
	}

	/**
	 * Picks entities that have none of the shared fragment types Step gives values for.
	 * @param HeldAnyOf When not 0, only entities that have at least one of these elements are picked.
	 */
	void PickWithoutValueTypes(FStep& Step, const FElementMask HeldAnyOf = 0)
	{
		const FElementMask ValueTypes = FEntityApiModel::GetValueTypes(FEntityApiModel::Normalize(Step));
		PickIds(Step, MaxBatchSize, [ValueTypes, HeldAnyOf](const FEntity& Entity)
			{
				return Entity.State == EEntityState::Built && !Entity.bHiddenSharedValues && (Entity.Composition & ValueTypes) == 0
					&& (HeldAnyOf == 0 || (Entity.Composition & HeldAnyOf) != 0);
			});
	}

	FEntityApiModel Model;
	FRandomStream RandomStream;
	int32 NextId = 1;
};

inline TArray<FStep> GenerateSteps(const int32 Seed, const int32 NumSteps = NumStepsPerSeed)
{
	return FEntityApiStepGenerator(Seed).Generate(NumSteps);
}

/** Replays a list of steps against an entity manager and the model. */
struct FEntityApiDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates, which the manager's observers need. */
	FEntityApiDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const EEntityApiModelVariant Variant)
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
			FTestFragment_Bool::StaticStruct(),
			FTestTag_A::StaticStruct(),
			FTestTag_B::StaticStruct(),
			FTestTag_C::StaticStruct(),
			FTestChunkFragment_Int::StaticStruct(),
			FTestSharedFragment_Int::StaticStruct(),
			FTestSharedFragment_Float::StaticStruct(),
			FTestConstSharedFragment_Int::StaticStruct(),
		};
		static_assert(UE_ARRAY_COUNT(Types) == NumElements, "Every element has a type, in the order of the enum.");
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			ElementTypes[ElementIndex] = Types[ElementIndex];
		}
		for (int32 ValueIndex = 0; ValueIndex < NumSharedValues; ++ValueIndex)
		{
			SharedInts[ValueIndex] = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(
				MakeSharedValue(static_cast<int32>(EElement::SharedInt), ValueIndex));
			SharedFloats[ValueIndex] = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Float>(
				static_cast<float>(MakeSharedValue(static_cast<int32>(EElement::SharedFloat), ValueIndex)));
			ConstSharedInts[ValueIndex] = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(
				MakeSharedValue(static_cast<int32>(EElement::ConstSharedInt), ValueIndex));
		}

		// the archetype of no element, so that the number of archetypes there are before the first step is known
		ArchetypesByComposition.Add(0, EntityManager->CreateArchetype(FMassElementBitSet()));
#if WITH_MASSENTITY_DEBUG
		NumArchetypesAtStart = EntityManager->DebugGetArchetypesCount();
#endif // WITH_MASSENTITY_DEBUG
		HandlesById.SetNum(MaxEntityId + 1);
	}

	~FEntityApiDriver()
	{
		EntityManager->Deinitialize();
	}

	/** Generates the steps of the driver's seed and replays them. */
	FEntityApiRunResult Run()
	{
		return Run(GenerateSteps(Seed));
	}

	/** Replays Steps, which can be any subset, in order, of a generated list. */
	FEntityApiRunResult Run(const TConstArrayView<FStep> Steps)
	{
		for (StepIndex = 0; StepIndex < Steps.Num() && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			const FStep Step = FEntityApiModel::Normalize(Steps[StepIndex]);
			StepName = OpNames[static_cast<int32>(Step.Op)];
			if (!Model.IsValidStep(Step))
			{
				++Model.Coverage.NumNoOpSteps;
				continue;
			}
			const TArray<int32> Ids = Model.GetAffectedIds(Step);
			TArray<bool> Returns;
			ApplyStep(Step, Ids, Returns);

			FStepOutcome Outcome;
			Model.Apply(Step, Ids, Outcome);
			for (int32 Index = 0; Index < Outcome.Returns.Num() && Result.Mismatch.IsEmpty(); ++Index)
			{
				if (!Returns.IsValidIndex(Index) || Returns[Index] != Outcome.Returns[Index])
				{
					Fail(FString::Printf(TEXT("%s expected the call for entity %d to return %s, got %s"), MismatchInReturn, Ids[Index]
						, Outcome.Returns[Index] ? TEXT("true") : TEXT("false")
						, !Returns.IsValidIndex(Index) ? TEXT("nothing") : Returns[Index] ? TEXT("true") : TEXT("false")));
				}
			}
			CompareAfterStep(Ids);
		}
		Model.Coverage.NumArchetypesMetAgain = ArchetypesMetAgain.Num();
		Result.Coverage = Model.Coverage;
		return Result;
	}

private:
	using FEntity = FEntityApiModel::FEntity;

	FElementMask ReadComposition(const FMassElementBitSet& BitSet) const
	{
		FElementMask Composition = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Composition |= BitSet.Contains(ElementTypes[ElementIndex]) ? MakeMask(ElementIndex) : 0;
		}
		return Composition;
	}

	FMassElementBitSet MakeBitSet(const FElementMask Mask) const
	{
		FMassElementBitSet BitSet;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Mask & MakeMask(ElementIndex)) != 0)
			{
				BitSet.Add(ElementTypes[ElementIndex]);
			}
		}
		return BitSet;
	}

	template<typename TBitSet>
	TBitSet MakeBitSetOf(const FElementMask Mask) const
	{
		TBitSet BitSet;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Mask & MakeMask(ElementIndex)) != 0)
			{
				BitSet += TBitSet(ElementTypes[ElementIndex]);
			}
		}
		return BitSet;
	}

	TArray<const UScriptStruct*> MakeTypeList(const FElementMask Mask) const
	{
		TArray<const UScriptStruct*> Types;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Mask & MakeMask(ElementIndex)) != 0)
			{
				Types.Add(ElementTypes[ElementIndex]);
			}
		}
		return Types;
	}

	/** @return the archetype of Composition, created if no entity was found in one and no step asked for one. */
	FMassArchetypeHandle FindOrCreateArchetype(const FElementMask Composition)
	{
		if (const FMassArchetypeHandle* Handle = ArchetypesByComposition.Find(Composition))
		{
			return *Handle;
		}
		return ArchetypesByComposition.Add(Composition, EntityManager->CreateArchetype(MakeBitSet(Composition)));
	}

	FMassArchetypeSharedFragmentValues MakeSharedValues(const FStep& Step) const
	{
		FMassArchetypeSharedFragmentValues Values;
		if (Step.SharedValueIndices[0] != INDEX_NONE)
		{
			Values.Add(SharedInts[Step.SharedValueIndices[0]]);
		}
		if (Step.SharedValueIndices[1] != INDEX_NONE)
		{
			Values.Add(SharedFloats[Step.SharedValueIndices[1]]);
		}
		if (Step.SharedValueIndices[2] != INDEX_NONE)
		{
			Values.Add(ConstSharedInts[Step.SharedValueIndices[2]]);
		}
		Values.Sort();
		return Values;
	}

	/** @return an instance of every fragment of Fragments, with the value a step stamped Stamp writes for entity Id. */
	static TArray<FInstancedStruct> MakeInstances(const FElementMask Fragments, const int32 Id, const int32 Stamp)
	{
		TArray<FInstancedStruct> Instances;
		if ((Fragments & MakeMask(EElement::FragmentInt)) != 0)
		{
			Instances.Add(FInstancedStruct::Make<FTestFragment_Int>(MakeFragmentValue(static_cast<int32>(EElement::FragmentInt), Id, Stamp)));
		}
		if ((Fragments & MakeMask(EElement::FragmentFloat)) != 0)
		{
			Instances.Add(FInstancedStruct::Make<FTestFragment_Float>(
				static_cast<float>(MakeFragmentValue(static_cast<int32>(EElement::FragmentFloat), Id, Stamp))));
		}
		if ((Fragments & MakeMask(EElement::FragmentBool)) != 0)
		{
			Instances.Add(FInstancedStruct::Make<FTestFragment_Bool>(MakeFragmentValue(FragmentBoolIndex, Id, Stamp) != 0));
		}
		return Instances;
	}

	static void WriteFragment(void* const Memory, const int32 ElementIndex, const int32 Value)
	{
		switch (static_cast<EElement>(ElementIndex))
		{
		case EElement::FragmentInt:
			static_cast<FTestFragment_Int*>(Memory)->Value = Value;
			break;
		case EElement::FragmentFloat:
			static_cast<FTestFragment_Float*>(Memory)->Value = static_cast<float>(Value);
			break;
		default:
			static_cast<FTestFragment_Bool*>(Memory)->bValue = Value != 0;
			break;
		}
	}

	/** @return the value of a fragment as the number the model keeps for it, or MIN_int32 for a float that is not a whole number. */
	static int32 ReadFragment(const void* const Memory, const int32 ElementIndex)
	{
		switch (static_cast<EElement>(ElementIndex))
		{
		case EElement::FragmentInt:
			return static_cast<const FTestFragment_Int*>(Memory)->Value;
		case EElement::FragmentFloat:
		{
			const float Value = static_cast<const FTestFragment_Float*>(Memory)->Value;
			const int32 Whole = (Value > -16777216.f && Value < 16777216.f) ? static_cast<int32>(Value) : MIN_int32;
			return static_cast<float>(Whole) == Value ? Whole : MIN_int32;
		}
		default:
			return static_cast<const FTestFragment_Bool*>(Memory)->bValue ? 1 : 0;
		}
	}

	/** @return whether the instance at Memory of a shared element holds the value of ValueIndex. */
	static bool HoldsSharedValue(const uint8* const Memory, const int32 SharedIndex, const int32 ValueIndex)
	{
		const int32 Value = MakeSharedValue(FirstSharedIndex + SharedIndex, ValueIndex);
		return SharedIndex == 0 ? reinterpret_cast<const FTestSharedFragment_Int*>(Memory)->Value == Value
			: SharedIndex == 1 ? reinterpret_cast<const FTestSharedFragment_Float*>(Memory)->Value == static_cast<float>(Value)
			: reinterpret_cast<const FTestConstSharedFragment_Int*>(Memory)->Value == Value;
	}

	/** @return the memory of the instance the driver holds of the value of a shared element, for comparing instances. */
	const uint8* GetSharedMemory(const int32 SharedIndex, const int32 ValueIndex) const
	{
		return SharedIndex == 0 ? SharedInts[ValueIndex].GetMemory() : SharedIndex == 1 ? SharedFloats[ValueIndex].GetMemory()
			: ConstSharedInts[ValueIndex].GetMemory();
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

	/** Takes the handles the manager returned for the new entities of a step; every one has to be set and no handle of a live entity. */
	void RegisterHandles(const FStep& Step, const TConstArrayView<FMassEntityHandle> Handles)
	{
		if (Handles.Num() != Step.Count)
		{
			Fail(FString::Printf(TEXT("%s asked for %d entities, got %d"), MismatchInReturn, Step.Count, Handles.Num()));
			return;
		}
		for (int32 Index = 0; Index < Handles.Num(); ++Index)
		{
			const FMassEntityHandle Handle = Handles[Index];
			if (!Handle.IsSet() || LiveIdsByHandle.Contains(Handle))
			{
				// entity 0 stands for no entity: the ids start at 1
				Fail(FString::Printf(TEXT("%s expected a handle no live entity has for entity %d, got (%d, %d), the handle of entity %d")
					, MismatchInReturn, Step.FirstId + Index, Handle.Index, Handle.SerialNumber, LiveIdsByHandle.FindRef(Handle)));
				return;
			}
			HandlesById[Step.FirstId + Index] = Handle;
			LiveIdsByHandle.Add(Handle, Step.FirstId + Index);
			LiveEntityIndices.Add(Handle.Index);
		}
	}

	TArray<FMassArchetypeEntityCollection> MakeCollections(const TConstArrayView<int32> Ids) const
	{
		TArray<FMassArchetypeEntityCollection> Collections;
		UE::Mass::Utils::CreateEntityCollections(*EntityManager, GetHandles(Ids), FMassArchetypeEntityCollection::FoldDuplicates, Collections);
		return Collections;
	}

	void ReserveEntities(const FStep& Step)
	{
		// a handle no entity has, to see that the calls leave what is in the array alone
		const FMassEntityHandle Sentinel(MAX_int32 - 1, 1);
		TArray<FMassEntityHandle> Handles;
		switch (Step.Op)
		{
		case EOp::ReserveOne:
			for (int32 Index = 0; Index < Step.Count; ++Index)
			{
				Handles.Add(EntityManager->ReserveEntity());
			}
			break;
		case EOp::BatchReserveAppend:
		{
			Handles.Add(Sentinel);
			const TConstArrayView<FMassEntityHandle> Reserved = EntityManager->BatchReserveEntities(Step.Count, Handles);
			if (Handles.Num() != Step.Count + 1 || Handles[0] != Sentinel || Reserved.Num() != Step.Count
				|| Reserved.GetData() != Handles.GetData() + 1)
			{
				Fail(FString::Printf(TEXT("%s expected %d handles appended to the array and returned as a view, got an array of %d and a view of %d")
					, MismatchInReturn, Step.Count, Handles.Num(), Reserved.Num()));
				return;
			}
			Handles.RemoveAt(0);
			break;
		}
		default:
		{
			Handles.SetNum(Step.Count);
			const int32 NumReserved = EntityManager->BatchReserveEntities(MakeArrayView(Handles));
			if (NumReserved != Step.Count)
			{
				Fail(FString::Printf(TEXT("%s expected %d entities reserved, got %d"), MismatchInReturn, Step.Count, NumReserved));
				return;
			}
			break;
		}
		}
		RegisterHandles(Step, Handles);
	}

	void CreateEntities(const FStep& Step)
	{
		const FMassArchetypeSharedFragmentValues Values = MakeSharedValues(Step);
		const FMassEntityHandle Sentinel(MAX_int32 - 1, 1);
		TArray<FMassEntityHandle> Handles;
		switch (Step.Op)
		{
		case EOp::CreateFromArchetype:
		{
			const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Step.Composition);
			for (int32 Index = 0; Index < Step.Count; ++Index)
			{
				Handles.Add(Values.IsEmpty() ? EntityManager->CreateEntity(Archetype) : EntityManager->CreateEntity(Archetype, Values));
			}
			break;
		}
		case EOp::CreateFromInstances:
			for (int32 Index = 0; Index < Step.Count; ++Index)
			{
				Handles.Add(EntityManager->CreateEntity(MakeInstances(Step.Composition, Step.FirstId + Index, Step.Stamp), Values));
			}
			break;
		default:
		{
			const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Step.Composition);
			Handles.Add(Sentinel);
			if (Values.IsEmpty())
			{
				EntityManager->BatchCreateEntities(Archetype, Step.Count, Handles);
			}
			else
			{
				EntityManager->BatchCreateEntities(Archetype, Values, Step.Count, Handles);
			}
			if (Handles.Num() != Step.Count + 1 || Handles[0] != Sentinel)
			{
				Fail(FString::Printf(TEXT("%s expected %d handles appended to the array, got an array of %d"), MismatchInReturn, Step.Count
					, Handles.Num()));
				return;
			}
			Handles.RemoveAt(0);
			break;
		}
		}
		RegisterHandles(Step, Handles);
	}

	void BuildEntities(const FStep& Step, const TConstArrayView<int32> Ids)
	{
		const FMassArchetypeSharedFragmentValues Values = MakeSharedValues(Step);
		switch (Step.Op)
		{
		case EOp::BuildFromArchetype:
		{
			const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Step.Composition);
			for (const int32 Id : Ids)
			{
				EntityManager->BuildEntity(HandlesById[Id], Archetype, Values);
			}
			break;
		}
		case EOp::BuildFromInstances:
			for (const int32 Id : Ids)
			{
				EntityManager->BuildEntity(HandlesById[Id], MakeInstances(Step.Composition, Id, Step.Stamp), Values);
			}
			break;
		default:
		{
			const FMassArchetypeHandle Archetype = FindOrCreateArchetype(Step.Composition);
			const TArray<FMassEntityHandle> Handles = GetHandles(Ids);
			if (Values.IsEmpty())
			{
				EntityManager->BatchCreateReservedEntities(Archetype, Handles);
			}
			else
			{
				EntityManager->BatchCreateReservedEntities(Archetype, Values, Handles);
			}
			break;
		}
		}
	}

	void DestroyEntities(const FStep& Step, const TConstArrayView<int32> Ids)
	{
		switch (Step.Op)
		{
		case EOp::DestroyOne:
			for (const int32 Id : Ids)
			{
				EntityManager->DestroyEntity(HandlesById[Id]);
			}
			break;
		case EOp::ReleaseReserved:
			for (const int32 Id : Ids)
			{
				EntityManager->ReleaseReservedEntity(HandlesById[Id]);
			}
			break;
		case EOp::BatchDestroy:
			EntityManager->BatchDestroyEntities(GetHandles(Ids));
			break;
		default:
		{
			const TArray<FMassArchetypeEntityCollection> Collections = MakeCollections(Ids);
			if (Step.bSingleCollectionForm)
			{
				for (const FMassArchetypeEntityCollection& Collection : Collections)
				{
					EntityManager->BatchDestroyEntityChunks(Collection);
				}
			}
			else
			{
				EntityManager->BatchDestroyEntityChunks(Collections);
			}
			break;
		}
		}
	}

	/** The operations on one entity. */
	void ChangeEntity(const FStep& Step, const int32 Id, TArray<bool>& OutReturns)
	{
		const FMassEntityHandle Handle = HandlesById[Id];
		const UScriptStruct* const ElementType = ElementTypes[Step.ElementIndex];
		const int32 SharedIndex = FMath::Clamp(Step.ElementIndex - FirstSharedIndex, 0, NumSharedElements - 1);
		switch (Step.Op)
		{
		case EOp::AddFragment:
			EntityManager->AddFragmentToEntity(Handle, ElementType);
			break;
		case EOp::AddFragmentWithInitializer:
		{
			const int32 ElementIndex = Step.ElementIndex;
			const int32 Value = MakeFragmentValue(ElementIndex, Id, Step.Stamp);
			EntityManager->AddFragmentToEntity(Handle, ElementType, [ElementIndex, Value](void* Fragment, const UScriptStruct&)
				{
					WriteFragment(Fragment, ElementIndex, Value);
				});
			break;
		}
		case EOp::AddFragmentList:
			EntityManager->AddFragmentListToEntity(Handle, MakeTypeList(Step.Elements));
			break;
		case EOp::AddFragmentInstances:
			EntityManager->AddFragmentInstanceListToEntity(Handle, MakeInstances(Step.Elements, Id, Step.Stamp));
			break;
		case EOp::RemoveFragment:
			EntityManager->RemoveFragmentFromEntity(Handle, ElementType);
			break;
		case EOp::RemoveFragmentList:
			EntityManager->RemoveFragmentListFromEntity(Handle, MakeTypeList(Step.Elements));
			break;
		case EOp::SetFragmentValues:
		{
			const TArray<FInstancedStruct> Instances = MakeInstances(Step.Elements, Id, Step.Stamp);
			EntityManager->SetEntityFragmentValues(Handle, TArrayView<const FInstancedStruct>(Instances));
			break;
		}
		case EOp::AddTag:
			EntityManager->AddTagToEntity(Handle, ElementType);
			break;
		case EOp::RemoveTag:
			EntityManager->RemoveTagFromEntity(Handle, ElementType);
			break;
		case EOp::SwapTags:
			EntityManager->SwapTagsForEntity(Handle, ElementType, ElementTypes[Step.SecondElementIndex]);
			break;
		case EOp::AddShared:
		{
			// the call warns when it refuses to change a value, which the sequence makes it do on purpose
			LOG_SCOPE_VERBOSITY_OVERRIDE(LogMass, ELogVerbosity::Error);
			const FSharedStruct& Value = SharedIndex == 0 ? SharedInts[Step.ValueIndex] : SharedFloats[Step.ValueIndex];
			OutReturns.Add(EntityManager->AddSharedFragmentToEntity(Handle, Value));
			break;
		}
		case EOp::RemoveShared:
			OutReturns.Add(EntityManager->RemoveSharedFragmentFromEntity(Handle, ElementType));
			break;
		case EOp::AddConstShared:
		{
			LOG_SCOPE_VERBOSITY_OVERRIDE(LogMass, ELogVerbosity::Error);
			OutReturns.Add(EntityManager->AddConstSharedFragmentToEntity(Handle, ConstSharedInts[Step.ValueIndex]));
			break;
		}
		case EOp::RemoveConstShared:
			OutReturns.Add(EntityManager->RemoveConstSharedFragmentFromEntity(Handle, ElementType));
			break;
		case EOp::SwapConstShared:
			OutReturns.Add(EntityManager->SwapConstSharedFragmentForEntity(Handle, ConstSharedInts[Step.ValueIndex]));
			break;
		case EOp::MoveToArchetype:
		{
			const FMassArchetypeSharedFragmentValues Values = MakeSharedValues(Step);
			EntityManager->MoveEntityToAnotherArchetype(Handle, FindOrCreateArchetype(Step.Composition), Step.bOverride ? &Values : nullptr);
			break;
		}
		default:
			checkNoEntry();
			break;
		}
	}

	void BatchAddFragmentInstances(const FStep& Step, const TConstArrayView<int32> Ids)
	{
		TArray<FTestFragment_Int> Ints;
		TArray<FTestFragment_Float> Floats;
		TArray<FTestFragment_Bool> Bools;
		for (const int32 Id : Ids)
		{
			Ints.Add(FTestFragment_Int(MakeFragmentValue(static_cast<int32>(EElement::FragmentInt), Id, Step.Stamp)));
			Floats.Add(FTestFragment_Float(static_cast<float>(MakeFragmentValue(static_cast<int32>(EElement::FragmentFloat), Id, Step.Stamp))));
			Bools.Add(FTestFragment_Bool(MakeFragmentValue(FragmentBoolIndex, Id, Step.Stamp) != 0));
		}
		TArray<FStructArrayView, TInlineAllocator<NumFragments>> PayloadViews;
		if ((Step.Elements & MakeMask(EElement::FragmentInt)) != 0)
		{
			PayloadViews.Add(FStructArrayView(Ints));
		}
		if ((Step.Elements & MakeMask(EElement::FragmentFloat)) != 0)
		{
			PayloadViews.Add(FStructArrayView(Floats));
		}
		if ((Step.Elements & MakeMask(EElement::FragmentBool)) != 0)
		{
			PayloadViews.Add(FStructArrayView(Bools));
		}
		TArray<FMassArchetypeEntityCollectionWithPayload> Collections;
		FMassArchetypeEntityCollectionWithPayload::CreateEntityRangesWithPayload(*EntityManager, GetHandles(Ids)
			, FMassArchetypeEntityCollection::NoDuplicates, FMassGenericPayloadView(PayloadViews), Collections);

		const FMassFragmentBitSet Fragments = MakeBitSetOf<FMassFragmentBitSet>(Step.Elements & AllFragments);
		const FMassTagBitSet Tags = MakeBitSetOf<FMassTagBitSet>(Step.Elements & AllTags);
		const FMassArchetypeSharedFragmentValues Values = MakeSharedValues(Step);
		if (Values.IsEmpty())
		{
			if ((Step.Elements & AllTags) == 0)
			{
				EntityManager->BatchAddFragmentInstancesForEntities(Collections, Fragments);
			}
			else
			{
				EntityManager->BatchAddFragmentInstancesForEntities(Collections, Fragments, Tags);
			}
		}
		else if ((Step.Elements & AllTags) == 0)
		{
			EntityManager->BatchAddFragmentInstancesForEntities(Collections, Fragments, Values);
		}
		else
		{
			EntityManager->BatchAddFragmentInstancesForEntities(Collections, Fragments, Tags, Values);
		}
	}

	/** The operations on entity collections. */
	void ChangeEntities(const FStep& Step, const TConstArrayView<int32> Ids)
	{
		const TArray<FMassArchetypeEntityCollection> Collections = MakeCollections(Ids);
		const FMassArchetypeSharedFragmentValues Values = MakeSharedValues(Step);
		switch (Step.Op)
		{
		case EOp::BatchChangeTags:
			EntityManager->BatchChangeTagsForEntities(Collections, MakeBitSetOf<FMassTagBitSet>(Step.Elements)
				, MakeBitSetOf<FMassTagBitSet>(Step.RemovedElements));
			break;
		case EOp::BatchChangeFragments:
			EntityManager->BatchChangeFragmentCompositionForEntities(Collections, MakeBitSetOf<FMassFragmentBitSet>(Step.Elements)
				, MakeBitSetOf<FMassFragmentBitSet>(Step.RemovedElements));
			break;
		case EOp::BatchChangeComposition:
			if (Values.IsEmpty())
			{
				EntityManager->BatchChangeCompositionForEntities(Collections, MakeBitSet(Step.Elements), MakeBitSet(Step.RemovedElements));
			}
			else
			{
				EntityManager->BatchChangeCompositionForEntities(Collections, MakeBitSet(Step.Elements | FEntityApiModel::GetValueTypes(Step))
					, MakeBitSet(Step.RemovedElements), Values);
			}
			break;
		case EOp::BatchAddFragmentInstances:
			BatchAddFragmentInstances(Step, Ids);
			break;
		case EOp::BatchAddShared:
			EntityManager->BatchAddSharedFragmentsForEntities(Collections, Values);
			break;
		case EOp::BatchSetFragmentValues:
		{
			const TArray<FInstancedStruct> Instances = MakeInstances(Step.Elements, 0, Step.Stamp);
			const TArrayView<const FInstancedStruct> InstancesView(Instances);
			if (Step.bSingleCollectionForm)
			{
				for (const FMassArchetypeEntityCollection& Collection : Collections)
				{
					EntityManager->BatchSetEntityFragmentValues(Collection, InstancesView);
				}
			}
			else
			{
				EntityManager->BatchSetEntityFragmentValues(MakeArrayView(Collections), InstancesView);
			}
			break;
		}
		case EOp::BatchRemoveShared:
			if ((Step.Elements & AllSharedFragments) != 0)
			{
				EntityManager->BatchRemoveSharedFragmentFromEntities(Collections
					, MakeBitSetOf<FMassSharedFragmentBitSet>(Step.Elements & AllSharedFragments));
			}
			if ((Step.Elements & AllConstSharedFragments) != 0)
			{
				// the first call moved entities, so the collections made before it are out of date
				EntityManager->BatchRemoveConstSharedFragmentFromEntities(MakeCollections(Ids)
					, MakeBitSetOf<FMassConstSharedFragmentBitSet>(Step.Elements & AllConstSharedFragments));
			}
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	/** Asks the manager for the shared fragment of a value the driver holds an instance of, and compares the two instances. */
	void GetOrCreateShared(const FStep& Step)
	{
		const int32 SharedIndex = Step.ElementIndex - FirstSharedIndex;
		const int32 Value = MakeSharedValue(Step.ElementIndex, Step.ValueIndex);
		const uint8* Memory = nullptr;
		if (SharedIndex == 0)
		{
			const FTestSharedFragment_Int Instance(Value);
			Memory = Step.AccessForm == 0 ? EntityManager->GetOrCreateSharedFragment(Instance).GetMemory()
				: Step.AccessForm == 1 ? EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(Value).GetMemory()
				: EntityManager->GetOrCreateSharedFragment(*FTestSharedFragment_Int::StaticStruct()
					, reinterpret_cast<const uint8*>(&Instance)).GetMemory();
		}
		else if (SharedIndex == 1)
		{
			const FTestSharedFragment_Float Instance(static_cast<float>(Value));
			Memory = Step.AccessForm == 0 ? EntityManager->GetOrCreateSharedFragment(Instance).GetMemory()
				: Step.AccessForm == 1 ? EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Float>(static_cast<float>(Value)).GetMemory()
				: EntityManager->GetOrCreateSharedFragment(*FTestSharedFragment_Float::StaticStruct()
					, reinterpret_cast<const uint8*>(&Instance)).GetMemory();
		}
		else
		{
			const FTestConstSharedFragment_Int Instance(Value);
			Memory = Step.AccessForm == 0 ? EntityManager->GetOrCreateConstSharedFragment(Instance).GetMemory()
				: Step.AccessForm == 1 ? EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(Value).GetMemory()
				: EntityManager->GetOrCreateConstSharedFragment(*FTestConstSharedFragment_Int::StaticStruct()
					, reinterpret_cast<const uint8*>(&Instance)).GetMemory();
		}
		const int32 Key = FEntityApiModel::MakeSharedValueKey(Step.ElementIndex, Step.ValueIndex);
		const uint8* const Known = Step.ValueIndex < NumSharedValues ? GetSharedMemory(SharedIndex, Step.ValueIndex) : ExtraSharedMemory.FindRef(Key);
		if (Known == nullptr)
		{
			// the first time the value is asked for: the manager has to make an instance no other value has
			bool bNewInstance = Memory != nullptr;
			for (int32 ValueIndex = 0; ValueIndex < NumSharedValues; ++ValueIndex)
			{
				bNewInstance &= Memory != GetSharedMemory(SharedIndex, ValueIndex);
			}
			for (const TPair<int32, const uint8*>& Pair : ExtraSharedMemory)
			{
				bNewInstance &= Memory != Pair.Value;
			}
			if (!bNewInstance)
			{
				Fail(FString::Printf(TEXT("%s expected an instance of its own for %s of value %d, asked for in form %d"), MismatchInSharedInstance
					, ElementInfos[Step.ElementIndex].Name, Value, Step.AccessForm));
			}
			ExtraSharedMemory.Add(Key, Memory);
			return;
		}
		const bool bSameInstance = Memory == Known;
		if (bSameInstance != Model.ExpectsDeduplicatedSharedFragments())
		{
			Fail(FString::Printf(TEXT("%s expected %s of %s of value %d, asked for in form %d"), MismatchInSharedInstance
				, bSameInstance ? TEXT("another instance than the first") : TEXT("the instance first returned"), ElementInfos[Step.ElementIndex].Name
				, Value, Step.AccessForm));
		}
	}

	void ApplyStep(const FStep& Step, const TConstArrayView<int32> Ids, TArray<bool>& OutReturns)
	{
		if (Step.Op <= EOp::BatchReserveView)
		{
			ReserveEntities(Step);
		}
		else if (Step.Op <= EOp::BatchCreateReserved)
		{
			BuildEntities(Step, Ids);
		}
		else if (Step.Op <= EOp::BatchCreate)
		{
			CreateEntities(Step);
		}
		else if (Step.Op <= EOp::BatchDestroyChunks)
		{
			DestroyEntities(Step, Ids);
		}
		else if (Step.Op <= EOp::MoveToArchetype)
		{
			for (const int32 Id : Ids)
			{
				ChangeEntity(Step, Id, OutReturns);
			}
		}
		else if (Step.Op <= EOp::BatchRemoveShared)
		{
			ChangeEntities(Step, Ids);
		}
		else
		{
			GetOrCreateShared(Step);
		}
	}

	/** @return the state the manager's predicates give for Handle, or Unused when they contradict each other. */
	EEntityState ReadState(const FMassEntityHandle Handle) const
	{
		const bool bValid = EntityManager->IsEntityValid(Handle);
		const bool bActive = EntityManager->IsEntityActive(Handle);
		const bool bHasArchetype = EntityManager->GetArchetypeForEntity(Handle).IsValid();
		const bool bHasFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(Handle) != nullptr
			|| EntityManager->GetFragmentDataPtr<FTestFragment_Float>(Handle) != nullptr
			|| EntityManager->GetFragmentDataPtr<FTestFragment_Bool>(Handle) != nullptr;
		if (!bValid)
		{
			return (bActive || bHasArchetype || bHasFragment) ? EEntityState::Unused : EEntityState::Destroyed;
		}
		// asserted for a handle that is not valid, so only asked here
		const bool bBuilt = EntityManager->IsEntityBuilt(Handle);
		const bool bReserved = EntityManager->IsEntityReserved(Handle);
		if (bBuilt == bReserved || bActive != bBuilt || bHasArchetype != bBuilt || (bHasFragment && !bBuilt))
		{
			return EEntityState::Unused;
		}
		return bBuilt ? EEntityState::Built : EEntityState::Reserved;
	}

	/** Compares what the manager says of a built entity with the model. */
	void CompareBuiltEntity(const int32 Id, const FEntity& Entity)
	{
		const FMassEntityHandle Handle = HandlesById[Id];
		const FMassArchetypeHandle Archetype = EntityManager->GetArchetypeForEntity(Handle);
		const FMassArchetypeCompositionDescriptor ArchetypeDescriptor = EntityManager->GetArchetypeComposition(Archetype);
		const FMassElementBitSet& ArchetypeElements = ArchetypeDescriptor.GetElementsBitSet();
		const FElementMask Composition = ReadComposition(ArchetypeElements);
		if (!ArchetypeElements.IsEquivalent(MakeBitSet(Composition)))
		{
			Fail(FString::Printf(TEXT("%s the archetype of entity %d has an element that is none of the test's"), MismatchInComposition, Id));
			return;
		}
		FElementMask Answered = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			// asserted for a chunk fragment type, so not asked for one
			const bool bAsked = ElementInfos[ElementIndex].Kind != EElementKind::ChunkFragment;
			Answered |= (bAsked && EntityManager->DoesEntityHaveElement(Handle, ElementTypes[ElementIndex])) ? MakeMask(ElementIndex) : 0;
		}
		if (Composition != Entity.Composition || Answered != (Entity.Composition & ~MakeKindMask(EElementKind::ChunkFragment)))
		{
			Fail(FString::Printf(TEXT("%s expected entity %d to be of %s, its archetype is of %s and DoesEntityHaveElement says %s")
				, MismatchInComposition, Id, *DescribeElements(Entity.Composition), *DescribeElements(Composition), *DescribeElements(Answered)));
			return;
		}

		if (const FMassArchetypeHandle* Known = ArchetypesByComposition.Find(Composition))
		{
			if (*Known != Archetype)
			{
				Fail(FString::Printf(TEXT("%s expected entity %d in the archetype first met for %s, it is in another of that composition")
					, MismatchInArchetypeHandle, Id, *DescribeElements(Composition)));
				return;
			}
			ArchetypesMetAgain.Add(Composition);
		}
		else
		{
			ArchetypesByComposition.Add(Composition, Archetype);
		}

		for (int32 FragmentIndex = 0; FragmentIndex < NumFragments; ++FragmentIndex)
		{
			const int32 ElementIndex = FirstFragmentIndex + FragmentIndex;
			const FStructView View = EntityManager->GetFragmentDataStruct(Handle, ElementTypes[ElementIndex]);
			const bool bExpected = (Entity.Composition & MakeMask(ElementIndex)) != 0;
			if (View.IsValid() != bExpected)
			{
				Fail(FString::Printf(TEXT("%s expected entity %d to %s, GetFragmentDataStruct says otherwise"), MismatchInComposition, Id
					, bExpected ? TEXT("have a fragment") : TEXT("lack a fragment")));
				return;
			}
			if (bExpected && ReadFragment(View.GetMemory(), ElementIndex) != Entity.FragmentValues[FragmentIndex])
			{
				Fail(FString::Printf(TEXT("%s expected %s of entity %d to hold %d, got %d"), MismatchInFragmentValues, ElementInfos[ElementIndex].Name
					, Id, Entity.FragmentValues[FragmentIndex], ReadFragment(View.GetMemory(), ElementIndex)));
				return;
			}
		}

		for (int32 SharedIndex = 0; SharedIndex < NumSharedElements; ++SharedIndex)
		{
			const int32 ElementIndex = FirstSharedIndex + SharedIndex;
			const FConstStructView View = ElementInfos[ElementIndex].Kind == EElementKind::SharedFragment
				? EntityManager->GetSharedFragmentDataStruct(Handle, ElementTypes[ElementIndex])
				: EntityManager->GetConstSharedFragmentDataStruct(Handle, ElementTypes[ElementIndex]);
			const int32 ValueIndex = Entity.SharedValueIndices[SharedIndex];
			const bool bExpected = ValueIndex != INDEX_NONE && ((Entity.Composition & MakeMask(ElementIndex)) != 0 || Entity.bHiddenSharedValues);
			if (View.IsValid() != bExpected || (bExpected && (View.GetMemory() != GetSharedMemory(SharedIndex, ValueIndex)
				|| !HoldsSharedValue(View.GetMemory(), SharedIndex, ValueIndex))))
			{
				Fail(FString::Printf(TEXT("%s expected entity %d to have %s of %s, it has %s"), MismatchInSharedValues, Id
					, bExpected ? *FString::Printf(TEXT("the value %d"), MakeSharedValue(ElementIndex, ValueIndex)) : TEXT("no value")
					, ElementInfos[ElementIndex].Name, View.IsValid() ? TEXT("another instance or value") : TEXT("none")));
				return;
			}
		}
	}

	/** Compares, after every step, every entity a step named and the counts. */
	void CompareAfterStep(const TConstArrayView<int32> TouchedIds)
	{
		bool bComparedReserved = false;
		for (int32 UsedIndex = 0; UsedIndex < Model.UsedIds.Num() && Result.Mismatch.IsEmpty(); ++UsedIndex)
		{
			const int32 Id = Model.UsedIds[UsedIndex];
			const FEntity& Entity = Model.Entities[Id];
			const FMassEntityHandle Handle = HandlesById[Id];
			if (Entity.State == EEntityState::Destroyed)
			{
				if (LiveIdsByHandle.Remove(Handle) > 0)
				{
					LiveEntityIndices.Remove(Handle.Index);
				}
				if (!bComparesDestroyedHandles)
				{
					continue;
				}
				const bool bDestroyedNow = TouchedIds.Contains(Id);
				Model.Coverage.NumDestroyedHandlesChecked += bDestroyedNow ? 0 : 1;
				Model.Coverage.NumDestroyedHandlesCheckedWithIndexReused += (!bDestroyedNow && LiveEntityIndices.Contains(Handle.Index)) ? 1 : 0;
			}
			if (!Handle.IsSet())
			{
				// a step that failed to get the handle has reported it
				continue;
			}
			const EEntityState State = ReadState(Handle);
			if (State != Entity.State)
			{
				Fail(FString::Printf(TEXT("%s expected entity %d to be %s, the manager's predicates say %s"), MismatchInState, Id
					, EntityStateNames[static_cast<int32>(Entity.State)]
					, State == EEntityState::Unused ? TEXT("things that contradict each other") : EntityStateNames[static_cast<int32>(State)]));
				return;
			}
			bComparedReserved |= State == EEntityState::Reserved;
			if (State == EEntityState::Built)
			{
				CompareBuiltEntity(Id, Entity);
			}
		}
		Model.Coverage.NumStepsWithReservedEntities += bComparedReserved ? 1 : 0;
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}

		const TMap<FElementMask, int32> ExpectedCounts = Model.CountEntitiesByComposition();
		for (const TPair<FElementMask, FMassArchetypeHandle>& Pair : ArchetypesByComposition)
		{
			const int32 Count = FMassArchetypeHelper::ArchetypeDataFromHandleChecked(Pair.Value).GetNumEntities();
			if (Count != ExpectedCounts.FindRef(Pair.Key))
			{
				Fail(FString::Printf(TEXT("%s expected the archetype of %s to have %d entities, got %d"), MismatchInCounts
					, *DescribeElements(Pair.Key), ExpectedCounts.FindRef(Pair.Key), Count));
				return;
			}
		}
#if WITH_MASSENTITY_DEBUG
		const int32 NumEntities = EntityManager->DebugGetEntityCount();
		const int32 NumArchetypes = EntityManager->DebugGetArchetypesCount() - NumArchetypesAtStart;
		// the archetype of no element was there at the start
		if (NumEntities != Model.CountLiveEntities() || NumArchetypes != Model.KnownCompositions.Num() - 1)
		{
			Fail(FString::Printf(TEXT("%s expected %d entities and %d archetypes made since the start, got %d and %d"), MismatchInCounts
				, Model.CountLiveEntities(), Model.KnownCompositions.Num() - 1, NumEntities, NumArchetypes));
		}
#endif // WITH_MASSENTITY_DEBUG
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
	FSharedStruct SharedInts[NumSharedValues];
	FSharedStruct SharedFloats[NumSharedValues];
	FConstSharedStruct ConstSharedInts[NumSharedValues];
	/** The archetype of each composition: the one the driver asked for, or the one an entity of that composition was first found in. */
	TMap<FElementMask, FMassArchetypeHandle> ArchetypesByComposition;
	/** The handle of every entity a step named, indexed by the entity's id; kept when the entity is destroyed. */
	TArray<FMassEntityHandle> HandlesById;
	/** The reserved and the built entities. */
	TMap<FMassEntityHandle, int32> LiveIdsByHandle;
	/** The entity indices of their handles. */
	TSet<int32> LiveEntityIndices;
	/** The archetypes an entity was found in after the driver knew their handle, by composition. */
	TSet<FElementMask> ArchetypesMetAgain;
	/** The instances the manager returned for the values GetOrCreateShared steps asked for first, by FEntityApiModel::MakeSharedValueKey. */
	TMap<int32, const uint8*> ExtraSharedMemory;
	FEntityApiModel Model;
	FEntityApiRunResult Result;
	const TCHAR* StepName = TEXT("");
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 NumArchetypesAtStart = 0;
};

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::EntityApiModel
