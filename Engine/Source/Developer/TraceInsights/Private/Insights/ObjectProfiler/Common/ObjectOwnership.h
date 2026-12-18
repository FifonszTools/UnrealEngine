// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"

// TraceServices
#include "TraceServices/Model/ObjectContentRule.h"

/**
 * Pure helpers behind the UEFN "Hide External" filter: which snapshot objects belong to the open project, how they
 * split into the Metrics panel's Project rows, the Show-only filter side effects and the banner choice. Kept free of
 * widget and asset registry state so the unit tests can run them outside simplified mode.
 */
namespace UE::Insights::ObjectProfiler::ObjectOwnership
{

/** Whether Insights.MemorySnapshot.UsePackageOwnership is on: ownership from each object's package mount point. */
bool IsPackageOwnershipEnabled();

/** The mount point name ownership is decided by: the first segment of a package path ("/MyPlugin/Maps/Island" -> "MyPlugin"). */
FStringView GetOwnershipMountName(FStringView PackagePath);

/** Whether a package only exists at runtime: /Engine/Transient, /Transient, /Temp or /Memory. */
bool IsRuntimeOnlyPackageName(FStringView PackagePath);

/**
 * Remembers the provider's ownership answer per mount point, so it is asked once per mount instead of once per package.
 * Relies on the provider deciding by mount point, as IAssetInfoProvider::IsAssetOwnedByCurrentProject implementations do.
 */
class FPackageOwnershipCache
{
public:
	/** @param AskProvider Called with PackagePath itself (a real package path, never the bare mount) the first time its mount is seen. */
	bool IsOwned(FStringView PackagePath, TFunctionRef<bool(FStringView PackagePath)> AskProvider);

	int32 GetNumMountsAsked() const { return OwnedByMount.Num(); }
	int32 GetNumMountsOwned() const;

private:
	TMap<FString, bool> OwnedByMount;
};

/** Where an object sits in its outer chain, for the views that show top-level objects by their total. */
enum class EOuterRole : uint8
{
	/** A package, or an object without an outer; with EOuterMissingRole::Root, also an object whose outer is missing. */
	Root,
	/** An object whose outer is a root; with EOuterMissingRole::TopLevel, also an object whose outer is missing. */
	TopLevel,
	/** Any other object: its size is in a top-level object's total. */
	SubObject,
};

struct FOuterLink
{
	/** Whether the object is flagged TraceServices::EObjectInfoFlags::IsOuterMissing. */
	bool bIsOuterMissing = false;
	/** Whether the object's outer node exists: false for a package and for an object whose outer is not in the snapshot. */
	bool bHasOuter = false;
};

/** How an object whose outer is missing from the snapshot is placed. */
enum class EOuterMissingRole : uint8
{
	/** Top-level: the inclusive sizes count it as a root of its own. */
	TopLevel,
	/** A root, like a package: while traced totals are shown, an ancestor's traced total can already hold it, through its untraced outer. */
	Root,
};

/** @param Outer Ignored when Object.bHasOuter is false. */
EOuterRole GetOuterRole(FOuterLink Object, FOuterLink Outer, EOuterMissingRole OuterMissingRole);

/** Which of its sizes an object adds to the Project rows, so they add up to what the Assets view preset's All row adds. */
enum class ESummarySize : uint8
{
	/** Snapshots without total sizes: the preset shows every object, by its exclusive size. */
	Exclusive,
	/** Snapshots with total sizes: the preset hides packages and sub-objects and shows top-level objects by their total. */
	TopLevelTotal,
};

/**
 * The bytes one object adds to its Project row.
 * @param bIsTopLevel Whether the object's outer role is EOuterRole::TopLevel.
 */
uint64 GetSummaryBytes(ESummarySize SummarySize, bool bIsTopLevel, uint64 ExclusiveBytes, uint64 TotalBytes);

/** One snapshot object, indexed by object id. */
struct FObjectOwnershipInput
{
	static constexpr uint32 InvalidObjectId = uint32(-1);

	/** The converted (editor) package path for packages, empty for every other object. */
	FStringView PackagePath;
	/** What the object adds to its bucket, from GetSummaryBytes. */
	uint64 SummaryBytes = 0;
	uint32 OuterId = InvalidObjectId;
	bool bIsValid = false;
	/** How many actors reference the object (FObjectNode::GetNumReferences()). */
	uint32 NumReferencingActors = 0;
};

struct FObjectOwnershipResult
{
	/** Indexed by object id; false for invalid ids and for objects whose outer chain doesn't end at a package. */
	TArray<bool> IsOwned;

	/** Indexed by object id; true for objects whose outer chain ends at a package outside the project that isn't runtime-only (IsRuntimeOnlyPackageName). */
	TArray<bool> IsInOtherPackage;

	int32 NumOwnedPackages = 0;
	int32 NumOwnedObjects = 0;
	int32 NumMountsAsked = 0;
	int32 NumMountsOwned = 0;

	/** Summary bytes of owned objects, of objects in runtime-only packages, and of everything else. */
	uint64 OwnedBytes = 0;
	uint64 RuntimeBytes = 0;
	uint64 OtherBytes = 0;

	/** The part of OtherBytes from the objects IsUsedExternalContent picks: in another package, with referencing actors. */
	uint64 UsedBytes = 0;
};

/**
 * Gives every object the ownership of the package at the root of its outer chain, and sums the objects' SummaryBytes per bucket.
 * @param AskProvider Called once per mount point with a package path from that mount.
 */
FObjectOwnershipResult ClassifyObjects(TConstArrayView<FObjectOwnershipInput> Objects, TFunctionRef<bool(FStringView PackagePath)> AskProvider);

/** Whether "Hide objects with No Referencing Actors" lets an object through regardless of its actors. Project objects have none when they are the editor's own world. */
bool IsExemptFromReferencingActorsFilter(bool bUsePackageOwnership, bool bIsOwnedByCurrentProject);

/**
 * Whether an object goes in the used-content group (FUsedContentGroupNode), when the view has it: it is in another package
 * (FObjectOwnershipResult::IsInOtherPackage), and at least one of the project's actors references it or, by the snapshot's
 * runtime references, only the project's content keeps it loaded (bHeldOnlyByContent). FObjectOwnershipResult::UsedBytes
 * counts the first case only; ComputeUsedContentSummary counts both.
 */
bool IsUsedExternalContent(bool bIsInOtherPackage, uint32 NumReferencingActors, bool bHeldOnlyByContent = false);

/** Whether a row passes the "Show only" liveness filter, which overrides the other filters. */
bool IsShownByLivenessFilter(bool bHasReferenceData, TraceServices::EObjectLiveness Liveness, TraceServices::EObjectLiveness Filter);

/** Whether Hide External shapes the table: a liveness filter overrides it. */
bool IsHideExternalApplied(bool bHideExternal, TraceServices::EObjectLiveness LivenessFilter);

/** The livenesses the Filters menu offers a "Show only" entry for: the content buckets need the content rule. */
TArray<TraceServices::EObjectLiveness> GetShowOnlyLivenesses(bool bHasContentRule);

/** The sub-group of the used-content group a row goes in, by its runtime references; the values index FUsedContentGroupText's sub-groups. */
enum class EUsedContentSubGroup : uint8
{
	/** Only the project's content keeps it loaded, and a project actor references it. */
	Freed,
	/** It stays loaded without the project's content, or was loaded at engine startup. */
	StillLoaded,
	/** Only the project's content keeps it loaded, though no project actor references it in the editor. */
	FreedNotInEditor,
	/** In no sub-group: the row sits in the group itself. */
	None,
};
constexpr int32 NumUsedContentSubGroups = int32(EUsedContentSubGroup::None);

EUsedContentSubGroup GetUsedContentSubGroup(TraceServices::EObjectLiveness Liveness, uint32 NumReferencingActors);

/** The used-content group's summary bytes, and each of its sub-groups'. */
struct FUsedContentSummary
{
	uint64 GroupBytes = 0;
	uint64 SubGroupBytes[NumUsedContentSubGroups] = {};
};

/**
 * Sums the summary bytes of the objects IsUsedExternalContent picks, per sub-group, as FObjectGroupingFlat builds the group.
 * @param Liveness The runtime references' liveness per object; empty without them.
 */
FUsedContentSummary ComputeUsedContentSummary(TConstArrayView<FObjectOwnershipInput> Objects, TConstArrayView<bool> IsInOtherPackage, TConstArrayView<TraceServices::EObjectLiveness> Liveness);

/**
 * Whether an object is in a package of native types: /Script/, or a Verse native (VNI) package such as
 * /EntityFramework/_Verse/VNI/Component. Takes the object's path; a package name works too.
 */
bool IsInNativeTypePackage(FStringView ObjectPath);

/** One object's inputs to the identity masking decision, made only with Insights.MaskAssetNames on. */
struct FMaskIdentityInputs
{
	/** A UField: class, struct, enum or function. */
	bool bIsField = false;
	/** IsInNativeTypePackage. */
	bool bIsInNativeTypePackage = false;
	/** From the object's package with package ownership on, otherwise from its matched asset. */
	bool bIsOwnedByCurrentProject = false;
	bool bHasMatchedAsset = false;
};

/**
 * Whether an object's name and path are masked. Native types, every UField without package ownership, and with package
 * ownership the project's objects never are; a matched object is masked when the provider says so for its asset; anything else is masked.
 * @param ShouldMaskMatchedAsset Called only for a matched object: IAssetInfoProvider::ShouldMaskAssetIdentity for its asset.
 */
bool ShouldMaskIdentity(const FMaskIdentityInputs& Inputs, TFunctionRef<bool()> ShouldMaskMatchedAsset);

/** The filters the "Show only Persistent Level / Scene Graph" toggles turn off while they are on. */
struct FShowOnlyFilterFlags
{
	bool bHideObjectsExternalToProject = false;
	bool bHideObjectsWithZeroReferencingActors = false;
	bool bHideSubObjects = false;
};

/** The values saved when the first Show-only toggle was turned on. */
struct FSavedShowOnlyFilterFlags
{
	bool bIsSaved = false;
	bool bHideObjectsExternalToProject = false;
	bool bHideObjectsWithZeroReferencingActors = false;
};

/**
 * Applies the side effects of one Show-only toggle changing.
 * Turning a toggle on clears the flags, saving them first if no toggle was on. Turning the last one off restores the
 * saved values; a user change to either flag while a toggle is on is expected to be written into InOutSaved as well.
 * @param HideSubObjectsByPreset What the view preset wants for bHideSubObjects once the last toggle is off, when the user
 *        has no control of its own over it (simplified mode); the snapshot mode may have changed meanwhile. Unset keeps
 *        the current value.
 */
void ApplyShowOnlyTransition(bool bFilterTurnedOn, bool bWasAnyShowOnlyOn, bool bIsAnyShowOnlyOn, TOptional<bool> HideSubObjectsByPreset, FShowOnlyFilterFlags& InOutFlags, FSavedShowOnlyFilterFlags& InOutSaved);

enum class EObjectTableBanner : uint8
{
	/** Not one of the object table's own cases; use the base table banner. */
	Default,
	NoProjectObjects,
	ProjectObjectsFilteredOut,
	ExternalObjectsFilteredOut,
	NoSceneGraphObjects,
	NoPersistentLevelObjects,
	ReferencingActorsFilteredOut,
	/** The snapshot has no objects of the "Show only" liveness filter's kind. */
	LivenessRowsFilteredOut,
};

struct FBannerInputs
{
	/** The custom filters and the filter configurator removed every row; the search filters later. */
	bool bAllRowsFilteredOut = false;
	bool bUsePackageOwnership = false;
	bool bHideObjectsExternalToProject = false;
	bool bHideObjectsWithZeroReferencingActors = false;
	bool bShowOnlySceneGraphObjects = false;
	bool bShowOnlyPersistentLevelObjects = false;
	int32 NumOwnedObjects = 0;
	TraceServices::EObjectLiveness LivenessFilter = TraceServices::EObjectLiveness::None;
	/** The filter configurator, which the liveness filter doesn't override, has conditions. */
	bool bHasFilterConfiguratorConditions = false;
};

/** Which banner explains an empty object table. */
EObjectTableBanner ChooseBanner(const FBannerInputs& Inputs);

/**
 * Maps a World Partition streaming cell's world to the world it was generated from:
 * /<Mount>/<Map>/_Generated_/<Cell>.<Map> -> /<Mount>/<Map>.<Map>.
 * Only a top-level object named like the map qualifies, so other generated packages (for example
 * /ToolsetRegistry/ToolsetManifestSeed/_Generated_/GameplayCaptureCore.ToolsetManifest) are left alone.
 */
bool TryGetStreamingCellSourceWorldPath(FStringView ObjectPath, FStringView ObjectName, FStringBuilderBase& OutSourceWorldPath);

/** The cell part of a streaming cell object path (<Cell> above), or empty. Doesn't validate: use it on paths TryGetStreamingCellSourceWorldPath accepts. */
FStringView GetStreamingCellName(FStringView ObjectPath);

} // namespace UE::Insights::ObjectProfiler::ObjectOwnership
