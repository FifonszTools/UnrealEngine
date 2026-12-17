// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Relations/EditorDataStorageRelationsImplementation.h"
#include "TableManager.h"
#include "Misc/MemStack.h"
#include "Relations/EditorDataStorageRelationColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Mass/EntityManager.h"
#include "Mass/TypeManager.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Editor::DataStorage
{
	// TSet allocator backed by FMemStack. All allocations freed in one shot when FMemMark destructs.
	using FMemStackSetAllocator = TSetAllocator<TSparseArrayAllocator<TMemStackAllocator<>, TMemStackAllocator<>>, TMemStackAllocator<>>;

	// Maximum parent-chain walk depth. Guards against infinite loops from corrupt hierarchy cycles.
	constexpr int32 MaxHierarchyWalkDepth = 65536;

	//
	// Interval encoding (nested set model) for O(1) descendant queries.
	// Each node gets an interval [Left, Right] via DFS. Y is a descendant of X iff X.Left < Y.Left && Y.Right < X.Right.
	//

	// Maximum usable interval value. Half of int64 max to leave headroom for arithmetic.
	constexpr int64 MaxInterval = TNumericLimits<int64>::Max() / 2;

	// Minimum gap between adjacent intervals. Below this, rebalancing is triggered.
	constexpr int64 MinimumIntervalGap = 2;

	// Part of the interval range a rebalance spreads the existing trees over. The rest is left for roots that appear later.
	constexpr int64 RebalancedIntervalRange = MaxInterval / 2;

	// Width of the range reserved for a new root, as a multiple of the type's initial gap. New roots share the half of the range a
	// rebalance leaves free, so a wider range means fewer new roots fit before a rebalance. With the default gap this allows about
	// 33 million direct children per new root and about 34 million new roots between rebalances.
	constexpr int64 NewRootRangeScale = int64(1) << 26;

	struct FIntervalResult
	{
		int64 Left = 0;
		int64 Right = 0;
		bool bNeedsRebalance = false;
	};

	static bool IsIntervalDescendant(int64 TestLeft, int64 TestRight, int64 AncestorLeft, int64 AncestorRight)
	{
		return AncestorLeft < TestLeft && TestRight < AncestorRight;
	}

	static FIntervalResult CalculateDescendantInterval(
		int64 AncestorLeft,
		int64 AncestorRight,
		int64 ExistingSiblingRight,
		int64 InitialGap)
	{
		FIntervalResult Result;

		const int64 AvailableStart = ExistingSiblingRight + 1;
		const int64 AvailableEnd = AncestorRight - 1;
		const int64 AvailableSpace = AvailableEnd - AvailableStart;

		if (AvailableSpace < MinimumIntervalGap * 2 + 1)
		{
			Result.bNeedsRebalance = true;
			Result.Left = AvailableStart;
			Result.Right = AvailableStart + 1;
			return Result;
		}

		// Divide available space into three equal parts (gap before Left, node width, gap after Right).
		const int64 DesiredGap = FMath::Min(InitialGap, AvailableSpace / 3);
		Result.Left = AvailableStart + DesiredGap;
		Result.Right = Result.Left + DesiredGap;

		if (Result.Right >= AvailableEnd)
		{
			Result.bNeedsRebalance = true;
			Result.Left = AvailableStart + 1;
			Result.Right = AvailableEnd - 1;
		}

		return Result;
	}


//
// FTedsRelationAdapter
//

RelationTypeHandle FTedsRelationAdapter::RegisterRelationType(
	FMassEntityManager& EntityManager,
	FTableManager& TableManager,
	const FRelationRegistrationParams& Params)
{
	checkf(!Params.Name.IsNone(), TEXT("Unable to register a relation type without a name."));

	if (const RelationTypeHandle* ExistingHandle = NameToHandle.Find(Params.Name))
	{
		return *ExistingHandle;
	}

	// Create a dynamic UScriptStruct derived from FMassRelation.
	// This follows the DynamicColumnGenerator pattern used elsewhere in TEDS.
	const FName TagName = FName(*FString::Printf(TEXT("TedsRelation_%s"), *Params.Name.ToString()));

	UScriptStruct* NewRelationTag = NewObject<UScriptStruct>(GetTransientPackage(), TagName);
	NewRelationTag->AddToRoot();
	NewRelationTag->SetSuperStruct(FMassRelation::StaticStruct());
	NewRelationTag->Bind();
	NewRelationTag->PrepareCppStructOps();
	NewRelationTag->StaticLink(true);

	UE::Mass::Relations::FRelationTypeTraits MassTraits(NewRelationTag);
	MassTraits.RelationName = Params.Name;
	MassTraits.bHierarchical = (Params.Traits.HierarchyMode != EHierarchyMode::Disabled);
	// TEDS keeps depth in its own hierarchy metadata on the relation row and never reads Mass's depth groups,
	// so there is no reason to have Mass move participant rows between per-depth archetypes.
	MassTraits.bGroupParticipantsByDepth = false;

	auto MapRoleTraits = [](const FTedsRelationRoleTraits& TedsRole) -> UE::Mass::Relations::FRoleTraits
	{
		UE::Mass::Relations::FRoleTraits MassRole;
		MassRole.bExclusive = TedsRole.bExclusive;

		// Mass's observer infrastructure and RoleMap (used by GetRelationSubjects/Objects,
		// GatherHierarchy, etc.) require RequiresExternalMapping = Yes. Without it,
		// observers crash when accessing the RoleMap. A null Element makes Mass fall back to
		// the relation tag, so subject and object rows carry that tag as well. That means a
		// query on the relation's table matches its participants too.
		MassRole.Element = nullptr;
		MassRole.RequiresExternalMapping = UE::Mass::Relations::EExternalMappingRequired::Yes;

		switch (TedsRole.DestructionPolicy)
		{
		case FTedsRelationRoleTraits::EDestructionPolicy::CleanUp:
			MassRole.DestructionPolicy = UE::Mass::Relations::ERemovalPolicy::CleanUp;
			break;
		case FTedsRelationRoleTraits::EDestructionPolicy::Cascade:
			MassRole.DestructionPolicy = UE::Mass::Relations::ERemovalPolicy::Destroy;
			break;
		case FTedsRelationRoleTraits::EDestructionPolicy::Orphan:
			// Orphan uses Custom policy; TEDS handles the observer
			MassRole.DestructionPolicy = UE::Mass::Relations::ERemovalPolicy::Custom;
			break;
		}

		return MassRole;
	};

	MassTraits.RoleTraits[static_cast<uint8>(UE::Mass::Relations::ERelationRole::Subject)] =
		MapRoleTraits(Params.Traits.Subject);
	MassTraits.RoleTraits[static_cast<uint8>(UE::Mass::Relations::ERelationRole::Object)] =
		MapRoleTraits(Params.Traits.Object);

	// When bBuiltInTypesRegistered is true (normal runtime), RegisterType calls
	// OnNewTypeRegistered which populates the RelationsDataMap automatically.
	UE::Mass::FTypeHandle MassHandle = EntityManager.GetTypeManager().RegisterType(MoveTemp(MassTraits));

	const RelationTypeHandle TedsHandle = static_cast<RelationTypeHandle>(RegisteredTypes.Num());

	FRegisteredType& NewType = RegisteredTypes.AddDefaulted_GetRef();
	NewType.Name = Params.Name;
	NewType.TedsTraits = Params.Traits;
	NewType.MassHandle = MassHandle;
	NewType.DynamicRelationTag.Reset(NewRelationTag);

	// Claim the table up front so queries can reference the relation by name before any instance of it exists. Mass builds a relation
	// entity from FMassRelationFragment plus the relation tag, so listing the fragment as this table's only column and using the tag as
	// both identity tags produces that exact composition. Relations without hierarchy metadata therefore land in this table directly;
	// hierarchical ones gain a metadata column on creation and land in a variant of it instead.
	const UScriptStruct* RelationFragment = FMassRelationFragment::StaticStruct();
	TableManager.Register({&RelationFragment, 1}, TagName, {}, ETableType::Relation, NewRelationTag, NewRelationTag);

	NameToHandle.Add(Params.Name, TedsHandle);
	return TedsHandle;
}

RelationTypeHandle FTedsRelationAdapter::FindRelationType(const FName& Name) const
{
	if (const RelationTypeHandle* Handle = NameToHandle.Find(Name))
	{
		return *Handle;
	}
	return InvalidRelationTypeHandle;
}

bool FTedsRelationAdapter::IsValidRelationType(RelationTypeHandle Type) const
{
	return Type != InvalidRelationTypeHandle &&
		   static_cast<int32>(Type) < RegisteredTypes.Num();
}

const FTedsRelationTraits* FTedsRelationAdapter::GetTraits(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return nullptr;
	}
	return &RegisteredTypes[static_cast<int32>(Type)].TedsTraits;
}

UE::Mass::FTypeHandle FTedsRelationAdapter::GetMassHandle(RelationTypeHandle TedsHandle) const
{
	if (!IsValidRelationType(TedsHandle))
	{
		return UE::Mass::FTypeHandle();
	}
	return RegisteredTypes[static_cast<int32>(TedsHandle)].MassHandle;
}

const UScriptStruct* FTedsRelationAdapter::GetSubjectChangedColumn(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return nullptr;
	}
	return RegisteredTypes[static_cast<int32>(Type)].SubjectChangedColumn;
}

const UScriptStruct* FTedsRelationAdapter::GetObjectChangedColumn(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return nullptr;
	}
	return RegisteredTypes[static_cast<int32>(Type)].ObjectChangedColumn;
}

void FTedsRelationAdapter::SetChangedColumns(RelationTypeHandle Type, const UScriptStruct* SubjectChanged, const UScriptStruct* ObjectChanged)
{
	if (!IsValidRelationType(Type))
	{
		return;
	}
	FRegisteredType& Entry = RegisteredTypes[static_cast<int32>(Type)];
	Entry.SubjectChangedColumn = SubjectChanged;
	Entry.ObjectChangedColumn = ObjectChanged;
}

FName FTedsRelationAdapter::GetTypeName(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return NAME_None;
	}
	return RegisteredTypes[static_cast<int32>(Type)].Name;
}

bool FTedsRelationAdapter::IsHierarchical(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return false;
	}
	return RegisteredTypes[static_cast<int32>(Type)].TedsTraits.HierarchyMode != EHierarchyMode::Disabled;
}

bool FTedsRelationAdapter::HasExclusiveObject(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return false;
	}
	return RegisteredTypes[static_cast<int32>(Type)].TedsTraits.Object.bExclusive;
}


const UScriptStruct* FTedsRelationAdapter::GetRelationTag(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return nullptr;
	}
	return RegisteredTypes[static_cast<int32>(Type)].DynamicRelationTag.Get();
}

bool FTedsRelationAdapter::HasMassRelationData(RelationTypeHandle Type) const
{
	if (!IsValidRelationType(Type))
	{
		return false;
	}
	return RegisteredTypes[static_cast<int32>(Type)].bHasMassRelationData;
}

void FTedsRelationAdapter::SetHasMassRelationData(RelationTypeHandle Type)
{
	if (IsValidRelationType(Type))
	{
		RegisteredTypes[static_cast<int32>(Type)].bHasMassRelationData = true;
	}
}

void FTedsRelationAdapter::ListTypes(TFunctionRef<void(RelationTypeHandle, const FName&)> Callback) const
{
	for (int32 Index = 0; Index < RegisteredTypes.Num(); ++Index)
	{
		Callback(static_cast<RelationTypeHandle>(Index), RegisteredTypes[Index].Name);
	}
}

//
// FTedsHierarchicalRelationManager
//

void FTedsHierarchicalRelationManager::RegisterHierarchyMode(
	RelationTypeHandle Type, EHierarchyMode Mode, int64 InitialGap, bool bExclusiveObject, const UScriptStruct* RelationTag)
{
	TypeSettings.Add(Type, { Mode, InitialGap, bExclusiveObject });
	if (Mode == EHierarchyMode::IntervalEncoded)
	{
		TypeVersions.Add(Type, 1u);  // Start at 1; 0 means "never stamped"
		IntervalEncodedTypeTags.Add({ RelationTag, Type });
	}
	else if (Mode == EHierarchyMode::WalkOnly)
	{
		WalkOnlyTypeTags.Add({ RelationTag, Type });
	}
}

bool FTedsHierarchicalRelationManager::ClaimRemovalObserver(EHierarchyMode Mode)
{
	bool* bClaimed = (Mode == EHierarchyMode::IntervalEncoded) ? &bIntervalEncodedRemovalObserverClaimed
		: (Mode == EHierarchyMode::WalkOnly) ? &bWalkOnlyRemovalObserverClaimed
		: nullptr;
	if (!bClaimed || *bClaimed)
	{
		return false;
	}
	*bClaimed = true;
	return true;
}

TConstArrayView<FTedsHierarchicalRelationManager::FTypeTag> FTedsHierarchicalRelationManager::GetTypeTags(EHierarchyMode Mode) const
{
	return (Mode == EHierarchyMode::IntervalEncoded) ? IntervalEncodedTypeTags : WalkOnlyTypeTags;
}

RowHandle FTedsHierarchicalRelationManager::FindRelationRow(RelationTypeHandle Type, RowHandle Subject) const
{
	if (const TMap<RowHandle, RowHandle>* TypeMap = SubjectToRelationRow.Find(Type))
	{
		if (const RowHandle* FoundRelationRow = TypeMap->Find(Subject))
		{
			return *FoundRelationRow;
		}
	}
	return InvalidRowHandle;
}

int32 FTedsHierarchicalRelationManager::ReadDepth(
	const ICoreProvider& Provider, RelationTypeHandle Type, RowHandle RelationRow) const
{
	const FHierarchySettings* SettingsPtr = TypeSettings.Find(Type);
	if (!SettingsPtr)
	{
		return 0;
	}
	const FHierarchySettings& Settings = *SettingsPtr;
	const EHierarchyMode Mode = Settings.Mode;
	if (Mode == EHierarchyMode::IntervalEncoded)
	{
		if (const auto* Metadata = static_cast<const FIntervalEncodedHierarchyMetadata*>(
				Provider.GetColumnData(RelationRow, FIntervalEncodedHierarchyMetadata::StaticStruct())))
		{
			return Metadata->Depth;
		}
	}
	else
	{
		if (const auto* Metadata = static_cast<const FWalkOnlyHierarchyMetadata*>(
				Provider.GetColumnData(RelationRow, FWalkOnlyHierarchyMetadata::StaticStruct())))
		{
			return Metadata->Depth;
		}
	}
	return 0;
}

RowHandle FTedsHierarchicalRelationManager::ReadRoot(
	const ICoreProvider& Provider, RelationTypeHandle Type, RowHandle RelationRow) const
{
	const FHierarchySettings* SettingsPtr = TypeSettings.Find(Type);
	if (!SettingsPtr)
	{
		return InvalidRowHandle;
	}
	const FHierarchySettings& Settings = *SettingsPtr;
	const EHierarchyMode Mode = Settings.Mode;
	if (Mode == EHierarchyMode::IntervalEncoded)
	{
		if (const auto* Metadata = static_cast<const FIntervalEncodedHierarchyMetadata*>(
				Provider.GetColumnData(RelationRow, FIntervalEncodedHierarchyMetadata::StaticStruct())))
		{
			return Metadata->Root;
		}
	}
	else
	{
		if (const auto* Metadata = static_cast<const FWalkOnlyHierarchyMetadata*>(
				Provider.GetColumnData(RelationRow, FWalkOnlyHierarchyMetadata::StaticStruct())))
		{
			return Metadata->Root;
		}
	}
	return InvalidRowHandle;
}

const FIntervalEncodedHierarchyMetadata* FTedsHierarchicalRelationManager::ReadIntervalMetadata(
	const ICoreProvider& Provider, RowHandle RelationRow) const
{
	return static_cast<const FIntervalEncodedHierarchyMetadata*>(
		Provider.GetColumnData(RelationRow, FIntervalEncodedHierarchyMetadata::StaticStruct()));
}

FIntervalEncodedHierarchyMetadata* FTedsHierarchicalRelationManager::ReadIntervalMetadataMutable(
	ICoreProvider& Provider, RowHandle RelationRow) const
{
	return static_cast<FIntervalEncodedHierarchyMetadata*>(
		Provider.GetColumnData(RelationRow, FIntervalEncodedHierarchyMetadata::StaticStruct()));
}

FWalkOnlyHierarchyMetadata* FTedsHierarchicalRelationManager::ReadWalkOnlyMetadataMutable(
	ICoreProvider& Provider, RowHandle RelationRow) const
{
	return static_cast<FWalkOnlyHierarchyMetadata*>(
		Provider.GetColumnData(RelationRow, FWalkOnlyHierarchyMetadata::StaticStruct()));
}

void FTedsHierarchicalRelationManager::InitializeHierarchyMetadata(
	ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle RelationRow,
	RowHandle Subject,
	RowHandle Object)
{
	// Self-relations would corrupt hierarchy metadata: FindRelationRow(Type, Object)
	// would return the freshly-inserted but uninitialized row for the subject itself.
	if (Subject == Object)
	{
		ensureMsgf(false, TEXT("InitializeHierarchyMetadata: self-relation (Subject == Object) is not supported for hierarchical types."));
		return;
	}

	SubjectToRelationRow.FindOrAdd(Type).Add(Subject, RelationRow);

	const FHierarchySettings* SettingsPtr = TypeSettings.Find(Type);
	if (!SettingsPtr)
	{
		return;
	}
	const EHierarchyMode Mode = SettingsPtr->Mode;

	// Look up the ancestor's (Object's) hierarchy metadata to compute descendant depth and root.
	// The ancestor's relation row is the one where the ancestor is the Subject (ancestor-to-root edge).
	int32 AncestorDepth = 0;
	RowHandle Root = Object;

	const RowHandle AncestorRelationRow = FindRelationRow(Type, Object);
	if (AncestorRelationRow != InvalidRowHandle)
	{
		AncestorDepth = ReadDepth(Provider, Type, AncestorRelationRow);
		RowHandle AncestorRoot = ReadRoot(Provider, Type, AncestorRelationRow);
		if (AncestorRoot != InvalidRowHandle)
		{
			Root = AncestorRoot;
		}
	}

	if (Mode == EHierarchyMode::WalkOnly)
	{
		FWalkOnlyHierarchyMetadata* Metadata = ReadWalkOnlyMetadataMutable(Provider, RelationRow);
		if (!Metadata)
		{
			return;
		}
		Metadata->Depth = AncestorDepth + 1;
		Metadata->Root = Root;
		return;
	}

	// IntervalEncoded path
	FIntervalEncodedHierarchyMetadata* Metadata = ReadIntervalMetadataMutable(Provider, RelationRow);
	if (!Metadata)
	{
		return;
	}

	Metadata->Depth = AncestorDepth + 1;
	Metadata->Root = Root;

	// Subject is no longer a root, so it gives up the range reserved for its tree. Only a root with children has one, apart from a
	// root that got a parent before the removal of its last child was handled, which keeps it until the next rebalance.
	const bool bHasDescendants = Provider.HasRelationSubjects(Type, Subject);
	if (bHasDescendants)
	{
		if (FTypeRootRanges* TypeRootRanges = RootRanges.Find(Type))
		{
			TypeRootRanges->Ranges.Remove(Subject);
		}
	}

	int64 AncestorLeft = 0;
	int64 AncestorRight = MaxInterval;

	// A root's range is always current. A parent with a relation row may still wait for the rebalance after a move.
	bool bAncestorIntervalCurrent = AncestorRelationRow == InvalidRowHandle;
	if (AncestorRelationRow != InvalidRowHandle)
	{
		if (const FIntervalEncodedHierarchyMetadata* AncestorIntervalMeta = ReadIntervalMetadata(Provider, AncestorRelationRow))
		{
			AncestorLeft = AncestorIntervalMeta->IntervalLeft;
			AncestorRight = AncestorIntervalMeta->IntervalRight;
			bAncestorIntervalCurrent = AncestorIntervalMeta->IntervalVersion == TypeVersions.FindRef(Type);
		}
	}
	else
	{
		const FRootRange Range = FindOrAddRootRange(Type, Object, SettingsPtr->InitialGap);
		AncestorLeft = Range.Left;
		AncestorRight = Range.Right;
	}

	// Find the rightmost existing sibling's interval to place the new descendant after it.
	int64 MaxSiblingRight = AncestorLeft;
	Provider.ForEachRelationSubject(Type, Object, [&](RowHandle SiblingRow)
	{
		if (SiblingRow == Subject)
		{
			return;
		}
		const RowHandle SiblingRelationRow = FindRelationRow(Type, SiblingRow);
		if (SiblingRelationRow != InvalidRowHandle)
		{
			if (const FIntervalEncodedHierarchyMetadata* SiblingMetadata = ReadIntervalMetadata(Provider, SiblingRelationRow))
			{
				MaxSiblingRight = FMath::Max(MaxSiblingRight, SiblingMetadata->IntervalRight);
			}
		}
	});

	FIntervalResult Interval = CalculateDescendantInterval(
		AncestorLeft, AncestorRight, MaxSiblingRight, SettingsPtr->InitialGap);

	Metadata->IntervalLeft = Interval.Left;
	Metadata->IntervalRight = Interval.Right;

	// Non-leaf reparent: existing children's intervals are stale relative to the new
	// parent interval. Advance the type version so IsDescendantOf falls back to tree walk
	// for stale rows until ProcessRebalancing restamps them at FrameEnd.
	if (bHasDescendants)
	{
		++TypeVersions.FindOrAdd(Type);
		MarkForRebalance(Type);
	}
	// An interval inside a parent's stale interval is stale too, so the row stays unstamped and walks until the rebalance numbers it.
	Metadata->IntervalVersion = bAncestorIntervalCurrent ? TypeVersions.FindRef(Type) : 0;

	if (Interval.bNeedsRebalance)
	{
		// The emergency interval may violate strict containment (Right == AncestorRight).
		// Bump the type version so TryIntervalDescendantCheck sees a mismatch and falls
		// back to the parent-chain walk for this node until ProcessRebalancing corrects it.
		++TypeVersions.FindOrAdd(Type);
		MarkForRebalance(Type);
	}
}

void FTedsHierarchicalRelationManager::RemoveHierarchyMetadata(
	ICoreProvider& Provider, RelationTypeHandle Type, RowHandle Subject, RowHandle Object)
{
	if (TMap<RowHandle, RowHandle>* TypeMap = SubjectToRelationRow.Find(Type))
	{
		if (TypeMap->Contains(Subject))
		{
			RemapOrDetachSubject(Provider, Type, *TypeMap, Subject, Object);
		}
	}
}

void FTedsHierarchicalRelationManager::HandleRelationRowRemoved(
	ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Subject,
	RowHandle Object,
	RowHandle RelationRow)
{
	// Runs for every removal path, including DestroyRelation, so this is where a root's range goes once its last child is gone.
	if (FTypeRootRanges* TypeRootRanges = RootRanges.Find(Type))
	{
		if (TypeRootRanges->Ranges.Contains(Object) && !Provider.HasRelationSubjects(Type, Object))
		{
			TypeRootRanges->Ranges.Remove(Object);
		}
	}

	if (TMap<RowHandle, RowHandle>* TypeMap = SubjectToRelationRow.Find(Type))
	{
		// The entry is already gone after DestroyRelation, or belongs to a newer relation if Subject got a new parent since.
		const RowHandle* MappedRelationRow = TypeMap->Find(Subject);
		if (MappedRelationRow && *MappedRelationRow == RelationRow)
		{
			RemapOrDetachSubject(Provider, Type, *TypeMap, Subject, Object);
		}
	}
}

/**
 * Shared interval-based fast path for IsDescendantOf.
 *
 * Attempts the O(1) interval containment check when intervals are valid and version
 * stamps match. Returns an optional: set to true/false if the interval check was
 * conclusive, or unset if a parent-chain walk fallback is needed.
 *
 * @param ReadMetadataFunction Callable: (RowHandle RelationRow) -> const FIntervalEncodedHierarchyMetadata*
 */
template<typename ReadMetadataFunctionType>
static TOptional<bool> TryIntervalDescendantCheck(
	RowHandle DescendantRelationRow,
	RowHandle AncestorRelationRow,
	EHierarchyMode Mode,
	uint32 CurrentTypeVersion,
	ReadMetadataFunctionType&& ReadMetadataFunction)
{
	if (Mode != EHierarchyMode::IntervalEncoded)
	{
		// Interval data is only maintained for IntervalEncoded relations.
		// For WalkOnly (and any future non-interval mode), skip to the parent-chain walk.
		return {};
	}

	if (DescendantRelationRow == InvalidRowHandle)
	{
		return false;
	}

	const FIntervalEncodedHierarchyMetadata* DescendantMetadata = ReadMetadataFunction(DescendantRelationRow);
	if (!DescendantMetadata)
	{
		return false;
	}

	const FIntervalEncodedHierarchyMetadata* AncestorMetadata = (AncestorRelationRow != InvalidRowHandle)
		? ReadMetadataFunction(AncestorRelationRow)
		: nullptr;

	// A relation row without metadata was removed and its cleanup hasn't run yet. The walk reads the relations as they are now.
	if (AncestorRelationRow != InvalidRowHandle && !AncestorMetadata)
	{
		return {};
	}

	// Attempt O(1) interval containment when both version stamps match the current type version.
	// Root ancestors (no relation row, so no metadata) always require the parent-chain walk.
	if (Mode == EHierarchyMode::IntervalEncoded && AncestorMetadata != nullptr)
	{
		const bool bDescendantValid =
			DescendantMetadata->IntervalLeft != 0 &&
			DescendantMetadata->IntervalVersion == CurrentTypeVersion;
		const bool bAncestorValid =
			AncestorMetadata->IntervalLeft != 0 &&
			AncestorMetadata->IntervalVersion == CurrentTypeVersion;

		if (bDescendantValid && bAncestorValid)
		{
			return IsIntervalDescendant(
				DescendantMetadata->IntervalLeft, DescendantMetadata->IntervalRight,
				AncestorMetadata->IntervalLeft,   AncestorMetadata->IntervalRight);
		}
	}

	// Interval check was not conclusive; caller must walk the parent chain.
	return {};
}

/**
 * Shared upward walk for IsDescendantOf.
 *
 * Follows every Object edge from Descendant until Ancestor is reached or no unvisited row
 * remains. A row reachable through several objects is expanded once.
 *
 * @param ForEachObjectFunction Callable: (RowHandle Subject, TFunctionRef<void(RowHandle Object)> Callback)
 */
template<typename ForEachObjectFunctionType>
static bool WalkObjectsToAncestor(RowHandle Descendant, RowHandle Ancestor, bool bAssertOnRevisit, ForEachObjectFunctionType&& ForEachObjectFunction)
{
	FMemMark Mark(FMemStack::Get());
	TSet<RowHandle, DefaultKeyFuncs<RowHandle>, FMemStackSetAllocator> VisitedRows;
	VisitedRows.Add(Descendant);
	// Intentionally not an FRowHandleArray: this is a scratch stack that needs Pop and inline storage, not sorted-set tracking.
	TArray<RowHandle, TInlineAllocator<64>> Stack;
	Stack.Push(Descendant);

	bool bReachedAncestor = false;
	while (!bReachedAncestor && !Stack.IsEmpty())
	{
		const RowHandle CurrentRow = Stack.Pop();
		ForEachObjectFunction(CurrentRow, [Ancestor, bAssertOnRevisit, &VisitedRows, &Stack, &bReachedAncestor](RowHandle ObjectRow)
		{
			if (ObjectRow == Ancestor)
			{
				bReachedAncestor = true;
			}
			else if (VisitedRows.Contains(ObjectRow))
			{
				ensureMsgf(!bAssertOnRevisit, TEXT("IsDescendantOf: cycle detected in hierarchy"));
			}
			else
			{
				VisitedRows.Add(ObjectRow);
				Stack.Push(ObjectRow);
			}
		});
	}
	return bReachedAncestor;
}

bool FTedsHierarchicalRelationManager::IsDescendantOf(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Descendant,
	RowHandle Ancestor,
	bool bIncludeSelf,
	bool bExclusiveObject) const
{
	if (Ancestor == InvalidRowHandle || Descendant == InvalidRowHandle)
	{
		return false;
	}

	if (Descendant == Ancestor)
	{
		return bIncludeSelf;
	}

	// Intervals describe a single parent per row, so they only answer for exclusive-Object types.
	const FHierarchySettings* Settings = bExclusiveObject ? TypeSettings.Find(Type) : nullptr;
	if (Settings)
	{
		auto ReadMetadataViaProvider = [this, &Provider](RowHandle RelationRow) -> const FIntervalEncodedHierarchyMetadata*
		{
			return ReadIntervalMetadata(Provider, RelationRow);
		};

		TOptional<bool> IntervalResult = TryIntervalDescendantCheck(
			FindRelationRow(Type, Descendant),
			FindRelationRow(Type, Ancestor),
			Settings->Mode, TypeVersions.FindRef(Type), ReadMetadataViaProvider);

		if (IntervalResult.IsSet())
		{
			return IntervalResult.GetValue();
		}
	}

	return WalkObjectsToAncestor(Descendant, Ancestor, bExclusiveObject,
		[&Provider, Type](RowHandle Subject, TFunctionRef<void(RowHandle)> Callback)
		{
			Provider.ForEachRelationObject(Type, Subject, Callback);
		});
}

bool FTedsHierarchicalRelationManager::IsDescendantOf(
	FMassEntityManager& EntityManager,
	const FTedsRelationAdapter& RelationAdapter,
	RelationTypeHandle Type,
	RowHandle Descendant,
	RowHandle Ancestor,
	bool bIncludeSelf) const
{
	if (Ancestor == InvalidRowHandle || Descendant == InvalidRowHandle)
	{
		return false;
	}

	if (Descendant == Ancestor)
	{
		return bIncludeSelf;
	}

	// Mass only allocates relation data on the first edge, so a type without it has nothing to reach.
	if (!RelationAdapter.HasMassRelationData(Type))
	{
		return false;
	}

	// Intervals describe a single parent per row, so they only answer for exclusive-Object types.
	const bool bExclusiveObject = RelationAdapter.HasExclusiveObject(Type);
	const FHierarchySettings* Settings = bExclusiveObject ? TypeSettings.Find(Type) : nullptr;
	if (Settings)
	{
		// Read FIntervalEncodedHierarchyMetadata via Mass fragment access (no ICoreProvider needed)
		auto ReadMetadataFromMass = [&EntityManager](RowHandle RelationRow) -> const FIntervalEncodedHierarchyMetadata*
		{
			const FMassEntityHandle Entity = FMassEntityHandle::FromNumber(RelationRow.AsNumber());
			if (!EntityManager.IsEntityActive(Entity))
			{
				return nullptr;
			}
			FStructView View = EntityManager.GetFragmentDataStruct(Entity, FIntervalEncodedHierarchyMetadata::StaticStruct());
			if (!View.IsValid())
			{
				return nullptr;
			}
			return reinterpret_cast<const FIntervalEncodedHierarchyMetadata*>(View.GetMemory());
		};

		TOptional<bool> IntervalResult = TryIntervalDescendantCheck(
			FindRelationRow(Type, Descendant),
			FindRelationRow(Type, Ancestor),
			Settings->Mode, TypeVersions.FindRef(Type), ReadMetadataFromMass);

		if (IntervalResult.IsSet())
		{
			return IntervalResult.GetValue();
		}
	}

	const UE::Mass::FTypeHandle MassHandle = RelationAdapter.GetMassHandle(Type);
	return WalkObjectsToAncestor(Descendant, Ancestor, bExclusiveObject,
		[&EntityManager, MassHandle](RowHandle Subject, TFunctionRef<void(RowHandle)> Callback)
		{
			EntityManager.GetRelationManager().ForEachRelationObject(MassHandle, FMassEntityHandle::FromNumber(Subject.AsNumber()),
				[&Callback](FMassEntityHandle Object)
				{
					Callback(FTedsRowHandle{ Object.AsNumber() });
				});
		});
}

RowHandle FTedsHierarchicalRelationManager::GetHierarchyRoot(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row) const
{


	// Root nodes have no relation row; they ARE the root.
	const RowHandle RelationRow = FindRelationRow(Type, Row);
	if (RelationRow == InvalidRowHandle)
	{
		return Row;
	}

	const RowHandle Root = ReadRoot(Provider, Type, RelationRow);
	if (Root != InvalidRowHandle)
	{
		return Root;
	}

	// Fallback: walk ancestor chain to the root (with cycle guard).
	RowHandle CurrentRow = Row;
	RowHandle AncestorRow = Provider.GetRelationObject(Type, CurrentRow);
	int32 WalkDepth = 0;
	while (AncestorRow != InvalidRowHandle && ++WalkDepth < MaxHierarchyWalkDepth)
	{
		CurrentRow = AncestorRow;
		AncestorRow = Provider.GetRelationObject(Type, CurrentRow);
	}
	ensureMsgf(WalkDepth < MaxHierarchyWalkDepth,
		TEXT("GetHierarchyRoot: ancestor-chain depth exceeded limit, possible hierarchy cycle"));
	return CurrentRow;
}

int32 FTedsHierarchicalRelationManager::GetHierarchyDepth(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row) const
{


	const RowHandle RelationRow = FindRelationRow(Type, Row);
	if (RelationRow == InvalidRowHandle)
	{
		return 0;
	}

	return ReadDepth(Provider, Type, RelationRow);
}

int32 FTedsHierarchicalRelationManager::CountDescendants(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row,
	bool bAssertOnRevisit) const
{
	int32 Count = 0;
	auto CountRow = [&Count](RowHandle, RowHandle, int32)
	{
		++Count;
	};
	ICoreProvider::FRelationTraversalCallback Callback(CountRow);
	TraversePreOrder(Provider, Type, Row, TNumericLimits<int32>::Max(), bAssertOnRevisit, Callback);
	return Count;
}

void FTedsHierarchicalRelationManager::GetDescendants(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row,
	bool bAssertOnRevisit,
	TArray<RowHandle>& OutDescendants) const
{
	OutDescendants.Reset();

	// Iterative DFS with FMemStack-backed allocations (freed in one shot when Mark destructs).
	FMemMark Mark(FMemStack::Get());
	TSet<RowHandle, DefaultKeyFuncs<RowHandle>, FMemStackSetAllocator> VisitedRows;
	TArray<RowHandle, TMemStackAllocator<>> WorkStack;
	VisitedRows.Add(Row);
	Provider.ForEachRelationSubject(Type, Row, [&WorkStack](RowHandle DescendantRow) { WorkStack.Add(DescendantRow); });

	while (!WorkStack.IsEmpty())
	{
		const RowHandle CurrentRow = WorkStack.Pop();
		if (VisitedRows.Contains(CurrentRow))
		{
			ensureMsgf(!bAssertOnRevisit, TEXT("GetDescendants: cycle detected in hierarchy"));
			continue;
		}
		VisitedRows.Add(CurrentRow);
		OutDescendants.Add(CurrentRow);

		Provider.ForEachRelationSubject(Type, CurrentRow, [&WorkStack](RowHandle DescendantRow) { WorkStack.Add(DescendantRow); });
	}
}

void FTedsHierarchicalRelationManager::GetAncestors(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row,
	TArray<RowHandle>& OutAncestors) const
{

	OutAncestors.Reset();

	RowHandle CurrentRow = Provider.GetRelationObject(Type, Row);
	int32 WalkDepth = 0;
	while (CurrentRow != InvalidRowHandle && ++WalkDepth < MaxHierarchyWalkDepth)
	{
		OutAncestors.Add(CurrentRow);
		CurrentRow = Provider.GetRelationObject(Type, CurrentRow);
	}
	ensureMsgf(WalkDepth < MaxHierarchyWalkDepth,
		TEXT("GetAncestors: parent-chain depth exceeded limit, possible hierarchy cycle"));
}

void FTedsHierarchicalRelationManager::TraverseDescendants(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row,
	bool bAssertOnRevisit,
	ICoreProvider::FRelationTraversalCallback Callback,
	ICoreProvider::ETraversalOrder Order,
	int32 MaxDepth) const
{
	if (Order == ICoreProvider::ETraversalOrder::PreOrder)
	{
		TraversePreOrder(Provider, Type, Row, MaxDepth, bAssertOnRevisit, Callback);
	}
	else
	{
		TraversePostOrder(Provider, Type, Row, MaxDepth, bAssertOnRevisit, Callback);
	}
}

void FTedsHierarchicalRelationManager::TraversePreOrder(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle StartRow,
	int32 MaxDepth,
	bool bAssertOnRevisit,
	ICoreProvider::FRelationTraversalCallback& Callback) const
{
	struct FTraversalEntry
	{
		RowHandle Row;
		RowHandle AncestorRow;
		int32 Depth;
	};

	TSet<RowHandle> VisitedRows;
	VisitedRows.Add(StartRow);
	TArray<FTraversalEntry, TInlineAllocator<64>> Stack;
	Stack.Push({StartRow, InvalidRowHandle, 0});

	while (!Stack.IsEmpty())
	{
		const FTraversalEntry Entry = Stack.Pop();

		if (Entry.Depth > 0)
		{
			if (VisitedRows.Contains(Entry.Row))
			{
				ensureMsgf(!bAssertOnRevisit, TEXT("TraversePreOrder: cycle detected in hierarchy"));
				continue;
			}
			VisitedRows.Add(Entry.Row);
			Callback(Entry.Row, Entry.AncestorRow, Entry.Depth);
		}

		if (Entry.Depth < MaxDepth)
		{
			Provider.ForEachRelationSubject(Type, Entry.Row, [&Stack, &Entry](RowHandle DescendantRow)
			{
				Stack.Push({DescendantRow, Entry.Row, Entry.Depth + 1});
			});
		}
	}
}

void FTedsHierarchicalRelationManager::TraversePostOrder(
	const ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle StartRow,
	int32 MaxDepth,
	bool bAssertOnRevisit,
	ICoreProvider::FRelationTraversalCallback& Callback) const
{
	// Uses enter/exit markers: descendants are visited before their ancestor.
	struct FTraversalEntry
	{
		RowHandle Row;
		RowHandle AncestorRow;
		int32 Depth;
		bool bExiting;
	};

	TSet<RowHandle> VisitedRows;
	VisitedRows.Add(StartRow);
	TArray<FTraversalEntry, TInlineAllocator<64>> Stack;
	Stack.Push({StartRow, InvalidRowHandle, 0, false});

	while (!Stack.IsEmpty())
	{
		const FTraversalEntry Entry = Stack.Pop();

		if (Entry.bExiting)
		{
			if (Entry.Depth > 0)
			{
				Callback(Entry.Row, Entry.AncestorRow, Entry.Depth);
			}
			continue;
		}

		if (Entry.Depth > 0)
		{
			if (VisitedRows.Contains(Entry.Row))
			{
				ensureMsgf(!bAssertOnRevisit, TEXT("TraversePostOrder: cycle detected in hierarchy"));
				continue;
			}
			VisitedRows.Add(Entry.Row);
		}

		// Push exit marker (processed after all descendants)
		Stack.Push({Entry.Row, Entry.AncestorRow, Entry.Depth, true});

		if (Entry.Depth < MaxDepth)
		{
			Provider.ForEachRelationSubject(Type, Entry.Row, [&Stack, &Entry](RowHandle DescendantRow)
			{
				Stack.Push({DescendantRow, Entry.Row, Entry.Depth + 1, false});
			});
		}
	}
}

void FTedsHierarchicalRelationManager::MarkForRebalance(RelationTypeHandle Type)
{
	TypesNeedingRebalance.Add(Type);
}

void FTedsHierarchicalRelationManager::ProcessRebalancing(ICoreProvider& Provider)
{


	if (TypesNeedingRebalance.IsEmpty())
	{
		return;
	}

	for (RelationTypeHandle Type : TypesNeedingRebalance)
	{
		// IsDescendantOf only uses intervals when a row has a single parent. With several parents a row can be reached twice, which
		// the traversal would report as a cycle.
		const FHierarchySettings* SettingsPtr = TypeSettings.Find(Type);
		if (!SettingsPtr || !SettingsPtr->bExclusiveObject)
		{
			continue;
		}

		// Rows the rebalance doesn't reach, such as an orphaned subtree whose cleanup command hasn't run yet, walk until renumbered.
		++TypeVersions.FindOrAdd(Type);

		// Collect all unique hierarchy roots for this type by scanning all known subjects.
		TSet<RowHandle> RootsToRebalance;

		if (const TMap<RowHandle, RowHandle>* SubjectMap = SubjectToRelationRow.Find(Type))
		{
			for (const auto& [SubjectRow, SubjectRelationRow] : *SubjectMap)
			{
				if (!Provider.IsRowAvailable(SubjectRow))
				{
					continue;
				}
				// A subject whose object has no relation row is a child of a root. The recorded Root can't be used here,
				// since rows under a detached subtree still record the root of the tree they left.
				const FMassRelationFragment* Relation = static_cast<const FMassRelationFragment*>(
					Provider.GetColumnData(SubjectRelationRow, FMassRelationFragment::StaticStruct()));
				const RowHandle ObjectRow = Relation ? RowHandle{ Relation->Object.AsNumber() } : InvalidRowHandle;
				const bool bObjectIsRoot = ObjectRow != InvalidRowHandle && FindRelationRow(Type, ObjectRow) == InvalidRowHandle;
				if (bObjectIsRoot && Provider.IsRowAvailable(ObjectRow))
				{
					RootsToRebalance.Add(ObjectRow);
				}
			}
		}

		TArray<RowHandle, TInlineAllocator<16>> RootsWithDescendants;
		int64 TotalDescendantCount = 0;
		for (RowHandle RootRow : RootsToRebalance)
		{
			// Only types with a single parent per row get here, so a revisit is a genuine cycle.
			const int32 DescendantCount = CountDescendants(Provider, Type, RootRow, /*bAssertOnRevisit*/ true);
			if (DescendantCount > 0)
			{
				RootsWithDescendants.Add(RootRow);
				TotalDescendantCount += DescendantCount;
			}
		}

		// Number all trees of the type in one sequence, so rows of different trees never share an interval.
		// Every row takes two gaps and every tree one more to close its range.
		const int64 GapCount = FMath::Max<int64>(1, TotalDescendantCount * 2 + RootsWithDescendants.Num());
		const int64 Gap = FMath::Max<int64>(MinimumIntervalGap, RebalancedIntervalRange / GapCount);

		FTypeRootRanges& TypeRootRanges = RootRanges.FindOrAdd(Type);
		TypeRootRanges.Ranges.Reset();
		int64 RangeStart = 0;
		for (RowHandle RootRow : RootsWithDescendants)
		{
			const int64 RangeEnd = AssignIntervals(Provider, Type, RootRow, RangeStart, Gap) + Gap;
			TypeRootRanges.Ranges.Add(RootRow, FRootRange{ RangeStart, RangeEnd });
			RangeStart = RangeEnd;
		}
		TypeRootRanges.NextRangeStart = RangeStart;
	}

	TypesNeedingRebalance.Empty();
}

int64 FTedsHierarchicalRelationManager::AssignIntervals(
	ICoreProvider& Provider,
	RelationTypeHandle Type,
	RowHandle Row,
	int64 StartInterval,
	int64 Gap)
{
	// Iterative DFS with two-phase (Enter/Exit) processing:
	//   Enter: assign IntervalLeft, push children
	//   Exit:  assign IntervalRight and version stamp
	struct FIntervalEntry
	{
		RowHandle Row;
		int32 Depth;
		bool bExiting;
	};

	// Cache the version pointer once (nullptr for WalkOnly types, valid for IntervalEncoded).
	const uint32* TypeVersion = TypeVersions.Find(Type);

	int64 CurrentInterval = StartInterval;
	FMemMark Mark(FMemStack::Get());
	TSet<RowHandle, DefaultKeyFuncs<RowHandle>, FMemStackSetAllocator> VisitedRows;
	TArray<FIntervalEntry, TMemStackAllocator<>> Stack;
	Stack.Push({Row, 0, false});

	while (!Stack.IsEmpty())
	{
		const auto [CurrentRow, CurrentDepth, bExiting] = Stack.Pop();

		// On exit, assign IntervalRight (only for non-root rows that have metadata).
		if (bExiting)
		{
			const RowHandle RelationRow = FindRelationRow(Type, CurrentRow);
			if (RelationRow != InvalidRowHandle)
			{
				if (FIntervalEncodedHierarchyMetadata* Metadata = ReadIntervalMetadataMutable(Provider, RelationRow))
				{
					CurrentInterval += Gap;
					Metadata->IntervalRight = CurrentInterval;

					if (TypeVersion)
					{
						Metadata->IntervalVersion = *TypeVersion;
					}
				}
			}
			continue;
		}

		// Cycle detection (shared for both root and non-root nodes).
		if (VisitedRows.Contains(CurrentRow))
		{
			ensureMsgf(false, TEXT("AssignIntervals: cycle detected in hierarchy"));
			continue;
		}
		VisitedRows.Add(CurrentRow);

		// Assign IntervalLeft for non-root rows that have metadata.
		const RowHandle RelationRow = FindRelationRow(Type, CurrentRow);
		if (RelationRow != InvalidRowHandle)
		{
			if (FIntervalEncodedHierarchyMetadata* Metadata = ReadIntervalMetadataMutable(Provider, RelationRow))
			{
				CurrentInterval += Gap;
				Metadata->IntervalLeft = CurrentInterval;
				// Every row of the tree records the root it is numbered under and its depth below it.
				Metadata->Root = Row;
				Metadata->Depth = CurrentDepth;
			}
		}

		// Push exit marker, then descendants in reverse order for left-to-right DFS.
		Stack.Push({CurrentRow, CurrentDepth, true});

		TArray<RowHandle, TInlineAllocator<16>> DescendantRows;
		Provider.ForEachRelationSubject(Type, CurrentRow, [&DescendantRows](RowHandle DescendantRow) { DescendantRows.Add(DescendantRow); });
		for (int32 Index = DescendantRows.Num() - 1; Index >= 0; --Index)
		{
			Stack.Push({DescendantRows[Index], CurrentDepth + 1, false});
		}
	}

	return CurrentInterval;
}

FTedsHierarchicalRelationManager::FRootRange FTedsHierarchicalRelationManager::FindOrAddRootRange(
	RelationTypeHandle Type,
	RowHandle Root,
	int64 InitialGap)
{
	FTypeRootRanges& TypeRootRanges = RootRanges.FindOrAdd(Type);
	FRootRange* Range = TypeRootRanges.Ranges.Find(Root);
	if (!Range)
	{
		// Clamped so a large IntervalGap can't overflow the multiplication.
		const int64 Width = FMath::Min(InitialGap, MaxInterval / NewRootRangeScale) * NewRootRangeScale;
		const bool bFits = TypeRootRanges.NextRangeStart < MaxInterval - Width;
		const int64 Right = bFits ? TypeRootRanges.NextRangeStart + Width : MaxInterval;
		if (!bFits)
		{
			// The root gets whatever space is left, and a rebalance makes room for the roots after it.
			MarkForRebalance(Type);
		}
		Range = &TypeRootRanges.Ranges.Add(Root, FRootRange{ TypeRootRanges.NextRangeStart, Right });
		TypeRootRanges.NextRangeStart = Right;
	}
	return *Range;
}

void FTedsHierarchicalRelationManager::RemapOrDetachSubject(
	ICoreProvider& Provider, RelationTypeHandle Type, TMap<RowHandle, RowHandle>& TypeMap, RowHandle Subject, RowHandle RemovedObject)
{
	// With several parents Subject can still have another one, which then holds its hierarchy metadata.
	const FHierarchySettings* SettingsPtr = TypeSettings.Find(Type);
	if (SettingsPtr && !SettingsPtr->bExclusiveObject)
	{
		RowHandle RemainingRelationRow = InvalidRowHandle;
		Provider.ForEachRelationBySubject(Type, Subject,
			[RemovedObject, &RemainingRelationRow](RowHandle RelationRow, RowHandle Object)
			{
				if (Object != RemovedObject)
				{
					RemainingRelationRow = RelationRow;
				}
			});
		if (RemainingRelationRow != InvalidRowHandle)
		{
			TypeMap.Add(Subject, RemainingRelationRow);
			return;
		}
	}

	TypeMap.Remove(Subject);
	RenumberDetachedSubtree(Provider, Type, Subject, SettingsPtr);
}

void FTedsHierarchicalRelationManager::RenumberDetachedSubtree(
	ICoreProvider& Provider, RelationTypeHandle Type, RowHandle Subject, const FHierarchySettings* SettingsPtr)
{
	// IsDescendantOf only uses intervals when a row has a single parent. With several parents a row can be reached twice, which
	// the traversal would report as a cycle.
	const bool bUsesIntervals = SettingsPtr && SettingsPtr->Mode == EHierarchyMode::IntervalEncoded && SettingsPtr->bExclusiveObject;
	if (!bUsesIntervals || !Provider.IsRowAvailable(Subject) || !Provider.HasRelationSubjects(Type, Subject))
	{
		return;
	}

	// Descendants of the detached row keep intervals inside its old parent's interval. Subject is a root now, so its subtree
	// is spread over a range of its own, which leaves the rest of the type's intervals valid.
	const int32 DescendantCount = CountDescendants(Provider, Type, Subject, /*bAssertOnRevisit*/ true);
	const FRootRange Range = FindOrAddRootRange(Type, Subject, SettingsPtr->InitialGap);
	const int64 Gap = (Range.Right - Range.Left) / (int64(DescendantCount) * 2 + 1);
	if (Gap >= MinimumIntervalGap)
	{
		AssignIntervals(Provider, Type, Subject, Range.Left, Gap);
	}
	else
	{
		// The subtree doesn't fit the range, so its rows walk until the rebalance renumbers the whole type.
		++TypeVersions.FindOrAdd(Type);
		MarkForRebalance(Type);
	}
}

} // namespace UE::Editor::DataStorage
