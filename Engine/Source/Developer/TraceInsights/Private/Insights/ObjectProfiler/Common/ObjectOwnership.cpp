// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ObjectOwnership.h"

#include "HAL/IConsoleManager.h"
#include "Misc/PackageName.h"
#include "Misc/PathViews.h"
#include "Misc/StringBuilder.h"

namespace UE::Insights::ObjectProfiler::ObjectOwnership
{

static bool GUsePackageOwnership = true;
static FAutoConsoleVariableRef CVarUsePackageOwnership(
	TEXT("Insights.MemorySnapshot.UsePackageOwnership"),
	GUsePackageOwnership,
	TEXT("In UEFN simplified mode, an object belongs to the open project when its package is under one of the project's mount points,")
	TEXT(" and such objects are shown even when no actor references them. In every mode, World Partition streaming cell worlds are")
	TEXT(" labeled and matched to their source map. Disable to go back to deciding ownership from each object's matched editor asset")
	TEXT(" and to unlabeled cells. Takes effect the next time a snapshot is loaded."),
	ECVF_Default);

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsPackageOwnershipEnabled()
{
	return GUsePackageOwnership;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FStringView GetOwnershipMountName(FStringView PackagePath)
{
	// The same call the Valkyrie bridge makes, so a cache keyed on it gives the bridge's answers.
	return FPathViews::GetMountPointNameFromPath(PackagePath);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsRuntimeOnlyPackageName(FStringView PackagePath)
{
	constexpr FStringView TransientRoot = TEXTVIEW("/Transient");
	const bool bIsUnderTransientRoot = PackagePath.StartsWith(TransientRoot, ESearchCase::IgnoreCase)
		&& (PackagePath.Len() == TransientRoot.Len() || PackagePath[TransientRoot.Len()] == TEXT('/'));

	return bIsUnderTransientRoot
		|| FPackageName::IsInEngineTransientPackages(PackagePath)
		|| FPackageName::IsTempPackage(PackagePath)
		|| FPackageName::IsMemoryPackage(PackagePath);
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FPackageOwnershipCache
////////////////////////////////////////////////////////////////////////////////////////////////////

bool FPackageOwnershipCache::IsOwned(FStringView PackagePath, TFunctionRef<bool(FStringView PackagePath)> AskProvider)
{
	const FStringView MountName = GetOwnershipMountName(PackagePath);
	const uint32 MountNameHash = GetTypeHash(MountName);
	if (const bool* bFoundIsOwned = OwnedByMount.FindByHash(MountNameHash, MountName))
	{
		return *bFoundIsOwned;
	}

	const bool bIsOwned = AskProvider(PackagePath);
	OwnedByMount.AddByHash(MountNameHash, FString(MountName), bIsOwned);
	return bIsOwned;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

int32 FPackageOwnershipCache::GetNumMountsOwned() const
{
	int32 NumMountsOwned = 0;
	for (const TPair<FString, bool>& Entry : OwnedByMount)
	{
		if (Entry.Value)
		{
			++NumMountsOwned;
		}
	}
	return NumMountsOwned;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectOwnershipResult ClassifyObjects(TConstArrayView<FObjectOwnershipInput> Objects, TFunctionRef<bool(FStringView PackagePath)> AskProvider)
{
	FObjectOwnershipResult Result;

	const int32 NumObjects = Objects.Num();
	Result.IsOwned.SetNumZeroed(NumObjects);
	Result.IsInOtherPackage.SetNumZeroed(NumObjects);

	constexpr int32 UnresolvedRoot = -2;
	constexpr int32 NoRootPackage = -1;
	TArray<int32> RootPackageIds;
	RootPackageIds.Init(UnresolvedRoot, NumObjects);

	// Find the package at the root of each object's outer chain, sharing the walk between objects of the same chain.
	TArray<int32> Chain;
	for (int32 ObjectId = 0; ObjectId < NumObjects; ++ObjectId)
	{
		if (!Objects[ObjectId].bIsValid)
		{
			continue;
		}

		Chain.Reset();
		int32 RootPackageId = NoRootPackage;
		int32 CurrentId = ObjectId;
		while (true)
		{
			if (RootPackageIds[CurrentId] != UnresolvedRoot)
			{
				RootPackageId = RootPackageIds[CurrentId];
				break;
			}

			Chain.Add(CurrentId);

			const FObjectOwnershipInput& Current = Objects[CurrentId];
			if (!Current.PackagePath.IsEmpty())
			{
				RootPackageId = CurrentId;
				break;
			}

			const uint32 OuterId = Current.OuterId;
			if (OuterId >= uint32(NumObjects) || !Objects[OuterId].bIsValid)
			{
				break;
			}

			// A chain longer than the object count can only be a cycle.
			if (Chain.Num() > NumObjects)
			{
				break;
			}

			CurrentId = int32(OuterId);
		}

		for (const int32 ChainObjectId : Chain)
		{
			RootPackageIds[ChainObjectId] = RootPackageId;
		}
	}

	constexpr uint8 PackageClassified = 1 << 0;
	constexpr uint8 PackageOwned = 1 << 1;
	constexpr uint8 PackageRuntimeOnly = 1 << 2;
	TArray<uint8> PackageFlags;
	PackageFlags.SetNumZeroed(NumObjects);

	FPackageOwnershipCache Cache;
	for (int32 ObjectId = 0; ObjectId < NumObjects; ++ObjectId)
	{
		const FObjectOwnershipInput& Object = Objects[ObjectId];
		if (!Object.bIsValid)
		{
			continue;
		}

		const int32 RootPackageId = RootPackageIds[ObjectId];
		if (RootPackageId == NoRootPackage)
		{
			Result.OtherBytes += Object.SummaryBytes;
			continue;
		}

		uint8& Flags = PackageFlags[RootPackageId];
		if ((Flags & PackageClassified) == 0)
		{
			const FStringView PackagePath = Objects[RootPackageId].PackagePath;
			Flags = PackageClassified;
			if (Cache.IsOwned(PackagePath, AskProvider))
			{
				Flags |= PackageOwned;
				++Result.NumOwnedPackages;
			}
			if (IsRuntimeOnlyPackageName(PackagePath))
			{
				Flags |= PackageRuntimeOnly;
			}
		}

		if ((Flags & PackageOwned) != 0)
		{
			Result.IsOwned[ObjectId] = true;
			++Result.NumOwnedObjects;
			Result.OwnedBytes += Object.SummaryBytes;
		}
		else if ((Flags & PackageRuntimeOnly) != 0)
		{
			Result.RuntimeBytes += Object.SummaryBytes;
		}
		else
		{
			Result.IsInOtherPackage[ObjectId] = true;
			Result.OtherBytes += Object.SummaryBytes;
			if (IsUsedExternalContent(Result.IsInOtherPackage[ObjectId], Object.NumReferencingActors))
			{
				Result.UsedBytes += Object.SummaryBytes;
			}
		}
	}

	Result.NumMountsAsked = Cache.GetNumMountsAsked();
	Result.NumMountsOwned = Cache.GetNumMountsOwned();
	return Result;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static bool IsRootLink(FOuterLink Link)
{
	return !Link.bIsOuterMissing && !Link.bHasOuter;
}

EOuterRole GetOuterRole(FOuterLink Object, FOuterLink Outer, EOuterMissingRole OuterMissingRole)
{
	if (OuterMissingRole == EOuterMissingRole::Root)
	{
		Object.bIsOuterMissing = false;
		Outer.bIsOuterMissing = false;
	}

	if (IsRootLink(Object))
	{
		return EOuterRole::Root;
	}
	if (Object.bIsOuterMissing || IsRootLink(Outer))
	{
		return EOuterRole::TopLevel;
	}
	return EOuterRole::SubObject;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

uint64 GetSummaryBytes(ESummarySize SummarySize, bool bIsTopLevel, uint64 ExclusiveBytes, uint64 TotalBytes)
{
	if (SummarySize == ESummarySize::Exclusive)
	{
		return ExclusiveBytes;
	}
	return bIsTopLevel ? TotalBytes : 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsExemptFromReferencingActorsFilter(bool bUsePackageOwnership, bool bIsOwnedByCurrentProject)
{
	return bUsePackageOwnership && bIsOwnedByCurrentProject;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsUsedExternalContent(bool bIsInOtherPackage, uint32 NumReferencingActors, bool bHeldOnlyByContent)
{
	return bIsInOtherPackage && (NumReferencingActors > 0 || bHeldOnlyByContent);
}

bool IsShownByLivenessFilter(bool bHasReferenceData, TraceServices::EObjectLiveness Liveness, TraceServices::EObjectLiveness Filter)
{
	return Filter == TraceServices::EObjectLiveness::None || (bHasReferenceData && Liveness == Filter);
}

bool IsHideExternalApplied(bool bHideExternal, TraceServices::EObjectLiveness LivenessFilter)
{
	return bHideExternal && LivenessFilter == TraceServices::EObjectLiveness::None;
}

TArray<TraceServices::EObjectLiveness> GetShowOnlyLivenesses(bool bHasContentRule)
{
	using TraceServices::EObjectLiveness;
	TArray<EObjectLiveness> Livenesses;
	if (bHasContentRule)
	{
		Livenesses.Append({ EObjectLiveness::HeldOnlyByContent, EObjectLiveness::HeldAnyway, EObjectLiveness::Content });
	}
	Livenesses.Append({ EObjectLiveness::PendingGC, EObjectLiveness::Permanent });
	return Livenesses;
}

EUsedContentSubGroup GetUsedContentSubGroup(TraceServices::EObjectLiveness Liveness, uint32 NumReferencingActors)
{
	switch (Liveness)
	{
	case TraceServices::EObjectLiveness::HeldOnlyByContent:
		return NumReferencingActors > 0 ? EUsedContentSubGroup::Freed : EUsedContentSubGroup::FreedNotInEditor;
	case TraceServices::EObjectLiveness::HeldAnyway:
	case TraceServices::EObjectLiveness::Permanent:
		return EUsedContentSubGroup::StillLoaded;
	default:
		return EUsedContentSubGroup::None;
	}
}

FUsedContentSummary ComputeUsedContentSummary(TConstArrayView<FObjectOwnershipInput> Objects, TConstArrayView<bool> IsInOtherPackage, TConstArrayView<TraceServices::EObjectLiveness> Liveness)
{
	FUsedContentSummary Summary;
	for (int32 ObjectId = 0; ObjectId < Objects.Num(); ++ObjectId)
	{
		const FObjectOwnershipInput& Object = Objects[ObjectId];
		const TraceServices::EObjectLiveness ObjectLiveness = Liveness.IsValidIndex(ObjectId) ? Liveness[ObjectId] : TraceServices::EObjectLiveness::None;
		const bool bHeldOnlyByContent = ObjectLiveness == TraceServices::EObjectLiveness::HeldOnlyByContent;
		if (!Object.bIsValid || !IsInOtherPackage.IsValidIndex(ObjectId) || !IsUsedExternalContent(IsInOtherPackage[ObjectId], Object.NumReferencingActors, bHeldOnlyByContent))
		{
			continue;
		}
		Summary.GroupBytes += Object.SummaryBytes;
		const EUsedContentSubGroup SubGroup = GetUsedContentSubGroup(ObjectLiveness, Object.NumReferencingActors);
		if (SubGroup != EUsedContentSubGroup::None)
		{
			Summary.SubGroupBytes[int32(SubGroup)] += Object.SummaryBytes;
		}
	}
	return Summary;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool IsInNativeTypePackage(FStringView ObjectPath)
{
	return FPackageName::IsScriptPackage(ObjectPath) || ObjectPath.Contains(TEXTVIEW("/_Verse/VNI/"));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool ShouldMaskIdentity(const FMaskIdentityInputs& Inputs, TFunctionRef<bool()> ShouldMaskMatchedAsset)
{
	// Native types are code, not assets.
	if (Inputs.bIsField && Inputs.bIsInNativeTypePackage)
	{
		return false;
	}
	if (Inputs.bIsOwnedByCurrentProject)
	{
		return false;
	}
	if (Inputs.bHasMatchedAsset)
	{
		return ShouldMaskMatchedAsset();
	}
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void ApplyShowOnlyTransition(bool bFilterTurnedOn, bool bWasAnyShowOnlyOn, bool bIsAnyShowOnlyOn, TOptional<bool> HideSubObjectsByPreset, FShowOnlyFilterFlags& InOutFlags, FSavedShowOnlyFilterFlags& InOutSaved)
{
	if (bFilterTurnedOn)
	{
		if (!bWasAnyShowOnlyOn)
		{
			InOutSaved.bIsSaved = true;
			InOutSaved.bHideObjectsExternalToProject = InOutFlags.bHideObjectsExternalToProject;
			InOutSaved.bHideObjectsWithZeroReferencingActors = InOutFlags.bHideObjectsWithZeroReferencingActors;
		}

		InOutFlags.bHideObjectsExternalToProject = false;
		InOutFlags.bHideObjectsWithZeroReferencingActors = false;
		InOutFlags.bHideSubObjects = false;
		return;
	}

	if (!bWasAnyShowOnlyOn || bIsAnyShowOnlyOn)
	{
		return;
	}

	if (InOutSaved.bIsSaved)
	{
		InOutFlags.bHideObjectsExternalToProject = InOutSaved.bHideObjectsExternalToProject;
		InOutFlags.bHideObjectsWithZeroReferencingActors = InOutSaved.bHideObjectsWithZeroReferencingActors;
		InOutSaved = FSavedShowOnlyFilterFlags();
	}
	if (HideSubObjectsByPreset.IsSet())
	{
		InOutFlags.bHideSubObjects = HideSubObjectsByPreset.GetValue();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EObjectTableBanner ChooseBanner(const FBannerInputs& Inputs)
{
	if (!Inputs.bAllRowsFilteredOut)
	{
		return EObjectTableBanner::Default;
	}

	if (Inputs.LivenessFilter != TraceServices::EObjectLiveness::None)
	{
		return Inputs.bHasFilterConfiguratorConditions ? EObjectTableBanner::Default : EObjectTableBanner::LivenessRowsFilteredOut;
	}

	if (Inputs.bHideObjectsExternalToProject)
	{
		if (!Inputs.bUsePackageOwnership)
		{
			return EObjectTableBanner::ExternalObjectsFilteredOut;
		}
		return Inputs.NumOwnedObjects == 0 ? EObjectTableBanner::NoProjectObjects : EObjectTableBanner::ProjectObjectsFilteredOut;
	}

	if (Inputs.bShowOnlySceneGraphObjects)
	{
		return EObjectTableBanner::NoSceneGraphObjects;
	}

	if (Inputs.bShowOnlyPersistentLevelObjects)
	{
		return EObjectTableBanner::NoPersistentLevelObjects;
	}

	if (Inputs.bUsePackageOwnership && Inputs.bHideObjectsWithZeroReferencingActors)
	{
		// Owned objects are exempt from that filter, so with any owned object another filter removed them.
		return Inputs.NumOwnedObjects == 0 ? EObjectTableBanner::ReferencingActorsFilteredOut : EObjectTableBanner::ProjectObjectsFilteredOut;
	}

	return EObjectTableBanner::Default;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool TryGetStreamingCellSourceWorldPath(FStringView ObjectPath, FStringView ObjectName, FStringBuilderBase& OutSourceWorldPath)
{
	constexpr FStringView GeneratedFolder = TEXTVIEW("/_Generated_/");
	const int32 GeneratedPos = ObjectPath.Find(GeneratedFolder);
	if (GeneratedPos == INDEX_NONE || ObjectName.IsEmpty())
	{
		return false;
	}

	const int32 CellStart = GeneratedPos + GeneratedFolder.Len();
	const int32 DotPos = ObjectPath.Find(TEXTVIEW("."), CellStart);
	if (DotPos == INDEX_NONE || DotPos == CellStart)
	{
		return false;
	}

	// A subobject path ("<Map>:PersistentLevel.Actor") never equals the object name, so only top-level objects pass.
	const FStringView AssetName = ObjectPath.RightChop(DotPos + 1);
	if (!AssetName.Equals(ObjectName, ESearchCase::IgnoreCase))
	{
		return false;
	}

	const FStringView MapPackagePath = ObjectPath.Left(GeneratedPos);
	int32 LastSlashPos = INDEX_NONE;
	const FStringView MapName = MapPackagePath.FindLastChar(TEXT('/'), LastSlashPos) ? MapPackagePath.RightChop(LastSlashPos + 1) : MapPackagePath;
	if (!MapName.Equals(ObjectName, ESearchCase::IgnoreCase))
	{
		return false;
	}

	OutSourceWorldPath.Reset();
	OutSourceWorldPath << MapPackagePath << TEXT('.') << ObjectName;
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FStringView GetStreamingCellName(FStringView ObjectPath)
{
	constexpr FStringView GeneratedFolder = TEXTVIEW("/_Generated_/");
	const int32 GeneratedPos = ObjectPath.Find(GeneratedFolder);
	if (GeneratedPos == INDEX_NONE)
	{
		return FStringView();
	}

	const FStringView Cell = ObjectPath.RightChop(GeneratedPos + GeneratedFolder.Len());
	const int32 DotPos = Cell.Find(TEXTVIEW("."));
	return DotPos == INDEX_NONE ? Cell : Cell.Left(DotPos);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler::ObjectOwnership
