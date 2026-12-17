// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceAsset.h"

#include "Misc/CoreMiscDefines.h"
#include "RenderResourceAssetBuild.h"
#include "RenderResourceFrameworkPrivate.h"
#include "RenderResourceHandlePrivate.h"
#include "RenderResourceNameTable.h"
#include "RenderResourcePayloadSource.h"
#include "RenderResourceSource.h"
#include "Serialization/DerivedData.h"
#include "UObject/Package.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#include "Cooker/CookEvents.h"
#include "UObject/UnrealType.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(RenderResourceAsset)

namespace UE::RenderResource::Private
{
#if WITH_EDITOR
	/** Strips the UEDPIE_<instance>_ prefix from the package part of a PIE path, as UWorld::RemovePIEPrefix does. */
	static FString RemovePlayInEditorPrefix(const FString& Path)
	{
		const FString Prefix = FString(PLAYWORLD_PACKAGE_PREFIX) + TEXT("_");
		const int32 PrefixStart = Path.Find(Prefix, ESearchCase::CaseSensitive);
		if (PrefixStart == INDEX_NONE)
		{
			return Path;
		}
		int32 InstanceEnd = PrefixStart + Prefix.Len();
		while (InstanceEnd < Path.Len() && FChar::IsDigit(Path[InstanceEnd]))
		{
			++InstanceEnd;
		}
		if (InstanceEnd == PrefixStart + Prefix.Len() || InstanceEnd >= Path.Len() || Path[InstanceEnd] != TEXT('_'))
		{
			return Path;
		}
		return Path.Left(PrefixStart) + Path.RightChop(InstanceEnd + 1);
	}
#endif
}

void URenderResourceAsset::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	// Editor packages hold only the source; the handle is derived on load.
	// Cooked packages, duplicates and transactions carry it, and so does anything saved without the editor, which has no way to derive it.
	bool bHasResource = false;
	bool bWithSourcePath = false;
#if WITH_EDITOR
	bWithSourcePath = (Ar.GetPortFlags() & PPF_Duplicate) != 0 || Ar.IsTransacting();
	if (Ar.IsSaving())
	{
		bHasResource = Ar.IsCooking() || bWithSourcePath;
	}
#else
	bHasResource = Ar.IsSaving();
#endif
	Ar << bHasResource;
	if (!bHasResource)
	{
		return;
	}

	// Cooked: a reference to the payload, which the save stores with the package. A failed build cooks a null reference.
#if WITH_EDITOR
	if (Ar.IsCooking())
	{
		UE::FDerivedData Payload;
		if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
		{
			Payload = Build->GetCookedPayload(*this, Ar.CookingTarget());
		}
		Payload.Serialize(Ar, this);
		return;
	}
#endif
	if (Ar.IsLoadingFromCookedPackage())
	{
		// The handle is the id the reference was given by this load; it resolves while the package stays loaded.
		UE::FDerivedData Payload;
		Payload.Serialize(Ar, this);
		Handle = FRenderResourceHandle();
		UE::RenderResource::Private::GetChunkId(Handle) = Payload.GetChunkId();
		return;
	}

	Ar << Handle;

#if WITH_EDITOR
	if (bWithSourcePath)
	{
		Ar << HandleSourcePath;
	}
#endif
}

void URenderResourceAsset::PostLoad()
{
	Super::PostLoad();

#if WITH_EDITOR
	if (IsTemplate() || IsInCookedPackage())
	{
		return;
	}
	if (IsInPlayInEditorPackage())
	{
		// Loaded from disk for PIE (a streamed level) rather than duplicated: no handle came with it.
		if (!Handle.IsValid())
		{
			DerivePlayInEditorHandle();
		}
		return;
	}
	RefreshHandle();
	UE::RenderResource::FBuildInput Input = MakeBuildInput();
	// IfChanged: a duplicate is post-loaded right after PostDuplicate requested the same build.
	if (PublishDefinition(Input) && ShouldBuild())
	{
		UE::RenderResource::Private::GetAssetBuild()->RequestEditorBuild(*this, MoveTemp(Input), UE::RenderResource::Private::FAssetBuild::EStart::IfChanged);
	}
#endif
}

void URenderResourceAsset::BeginDestroy()
{
#if WITH_EDITOR
	if (HasEditorName())
	{
		WithdrawPublishedName();
		if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
		{
			Build->OnDestroyed(*this);
		}
	}
#endif

	Super::BeginDestroy();
}

#if WITH_EDITOR

void URenderResourceAsset::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// A drag sends an interactive change per tick; the build waits for the value it ends on.
	if (PropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		RequestBuild();
	}
}

void URenderResourceAsset::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	// A PIE copy names the same resource as its source and never publishes.
	// A non-PIE duplicate is a new asset with a name of its own; its identical source makes it a cache hit.
	if (!bDuplicateForPIE && HasEditorName())
	{
		// A copied transient name is the original's; the duplicate takes one of its own.
		if (UE::RenderResource::IsTransientHandle(Handle))
		{
			Handle = FRenderResourceHandle();
		}
		RefreshHandle();
		UE::RenderResource::FBuildInput Input = MakeBuildInput();
		if (PublishDefinition(Input) && ShouldBuild())
		{
			UE::RenderResource::Private::GetAssetBuild()->RequestEditorBuild(*this, MoveTemp(Input), UE::RenderResource::Private::FAssetBuild::EStart::Always);
		}
	}
}

void URenderResourceAsset::PostRename(UObject* OldOuter, const FName OldName)
{
	Super::PostRename(OldOuter, OldName);

	UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild();
	if (!HasEditorName() || Build == nullptr)
	{
		return;
	}
	if (GetPackage() == GetTransientPackage())
	{
		// Renamed away for deletion or replacement: the asset no longer names anything, and renaming back is a change.
		Build->OnDestroyed(*this);
		WithdrawPublishedName();
		Handle = FRenderResourceHandle();
		return;
	}
	RebindIfHandleChanged();
}

void URenderResourceAsset::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	// The guarantee behind PostDuplicate and PostRename: a stored handle whose package id is not the owning package's is re-derived.
	if (!HasEditorName())
	{
		return;
	}
	if (!SaveContext.IsCooking())
	{
		RebindIfHandleChanged();
	}
}

void URenderResourceAsset::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	Super::BeginCacheForCookedPlatformData(TargetPlatform);
	if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
	{
		Build->BeginCache(*this, TargetPlatform);
	}
}

bool URenderResourceAsset::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
{
	UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild();
	return Build == nullptr || Build->IsCached(*this, TargetPlatform);
}

void URenderResourceAsset::ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
	{
		Build->ClearCache(*this, TargetPlatform);
	}
	Super::ClearCachedCookedPlatformData(TargetPlatform);
}

void URenderResourceAsset::ClearAllCachedCookedPlatformData()
{
	if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
	{
		Build->ClearCache(*this);
	}
	Super::ClearAllCachedCookedPlatformData();
}

void URenderResourceAsset::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);
	if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
	{
		if (UE::RenderResource::Private::FAssetBuild* Build = UE::RenderResource::Private::GetAssetBuild())
		{
			Build->AddCookDependencies(*this, CookContext);
		}
	}
}

void URenderResourceAsset::RequestBuild()
{
	using UE::RenderResource::Private::FAssetBuild;

	if (!HasEditorName())
	{
		return;
	}

	const bool bHandleChanged = RefreshHandle();
	UE::RenderResource::FBuildInput Input = MakeBuildInput();
	if (PublishDefinition(Input) && ShouldBuild())
	{
		UE::RenderResource::Private::GetAssetBuild()->RequestEditorBuild(*this, MoveTemp(Input), bHandleChanged ? FAssetBuild::EStart::Always : FAssetBuild::EStart::IfChanged);
	}
}

const IRenderResourceSource* URenderResourceAsset::GetSource() const
{
	return Cast<IRenderResourceSource>(this);
}

UE::RenderResource::FBuildInput URenderResourceAsset::MakeBuildInput()
{
	UE::RenderResource::FBuildInput Input;
	if (IRenderResourceSource* Source = Cast<IRenderResourceSource>(this))
	{
		Source->UpdateOwner();
		Input = UE::RenderResource::MakeBuildInput(*Source, nullptr);
	}
	return Input;
}

bool URenderResourceAsset::PublishDefinition(const UE::RenderResource::FBuildInput& Input)
{
	using namespace UE::RenderResource::Private;

	if (!HasEditorName())
	{
		return false;
	}
	if (PublishedName.IsValid() && PublishedName != Handle)
	{
		WithdrawPublishedName();
	}
	if (!Handle.IsValid())
	{
		return false;
	}
	const EPublishResult Result = PublishName(Handle, Input.Definition, this, HandleSourcePath);
	if (Result == EPublishResult::Refused)
	{
		return false;
	}
	PublishedName = Handle;
	if (Result == EPublishResult::KeyChanged)
	{
		// Before the rebuild: nothing built from the previous definition stays loadable, and the renderer hears of it once.
		TArray<FRenderResourceHandle> Cleared;
		ClearLocations(MakeArrayView(&Handle, 1), Cleared);
		if (!Cleared.IsEmpty())
		{
			UE::RenderResource::NotifyChanged(Cleared);
		}
	}
	return true;
}

void URenderResourceAsset::WithdrawPublishedName()
{
	using namespace UE::RenderResource::Private;

	if (!PublishedName.IsValid())
	{
		return;
	}
	const FRenderResourceHandle Name = PublishedName;
	PublishedName = FRenderResourceHandle();
	if (WithdrawName(Name, this))
	{
		UE::RenderResource::NotifyChanged(MakeArrayView(&Name, 1));
	}
}

bool URenderResourceAsset::ShouldBuild() const
{
	return HasEditorName()
		&& !IsRunningCookCommandlet()
		&& UE::RenderResource::Private::GetAssetBuild() != nullptr;
}

bool URenderResourceAsset::IsInPlayInEditorPackage() const
{
	const UPackage* Package = GetPackage();
	return Package != nullptr && Package->HasAnyPackageFlags(PKG_PlayInEditor);
}

bool URenderResourceAsset::IsInCookedPackage() const
{
	// The flag that makes the package's export archive load as cooked, so it matches the branch Serialize took.
	const UPackage* Package = GetPackage();
	return Package != nullptr && Package->HasAnyPackageFlags(PKG_Cooked);
}

bool URenderResourceAsset::HasEditorName() const
{
	return !IsTemplate() && !IsInPlayInEditorPackage() && !IsInCookedPackage();
}

void URenderResourceAsset::RebindIfHandleChanged()
{
	if (!RefreshHandle())
	{
		return;
	}
	UE::RenderResource::FBuildInput Input = MakeBuildInput();
	if (PublishDefinition(Input) && ShouldBuild())
	{
		UE::RenderResource::Private::GetAssetBuild()->RequestEditorBuild(*this, MoveTemp(Input), UE::RenderResource::Private::FAssetBuild::EStart::Always);
	}
}

void URenderResourceAsset::DerivePlayInEditorHandle()
{
	using UE::RenderResource::Private::RemovePlayInEditorPrefix;

	const UPackage* Package = GetPackage();
	const FString EditorPackageName = RemovePlayInEditorPrefix(Package->GetName());
	HandleSourcePath = RemovePlayInEditorPrefix(GetPathName());
	const FString EditorPathInPackage = RemovePlayInEditorPrefix(GetPathName(Package));
	const FRenderResourceHandle EditorName = UE::RenderResource::MakeHandle(FPackageId::FromName(FName(*EditorPackageName)), EditorPathInPackage, GetResourceSlot());
	// As for its editor object: a name another object's path owns would draw that object's payload.
	Handle = UE::RenderResource::Private::CanTakeName(EditorName, this, HandleSourcePath) ? EditorName : FRenderResourceHandle();
}

bool URenderResourceAsset::RefreshHandle()
{
	// Transient objects have no stable path; they keep the session-unique name they were given first.
	const bool bIsTransient = GetPackage() == GetTransientPackage();
	if (bIsTransient && UE::RenderResource::IsTransientHandle(Handle))
	{
		return false;
	}

	FString SourcePath;
	FRenderResourceHandle NewHandle = UE::RenderResource::MakeHandleForObject(*this, GetResourceSlot(), &SourcePath);
	HandleSourcePath = MoveTemp(SourcePath);
	const bool bOwnedAnother = PublishedName.IsValid() && PublishedName != NewHandle;
	if (bOwnedAnother)
	{
		WithdrawPublishedName();
	}
	if (NewHandle.IsValid())
	{
		// Claimed before followers hear of the name, so nothing they do in response takes it first.
		// A name another object's path owns would draw that object's payload.
		if (UE::RenderResource::Private::ClaimName(NewHandle, this, HandleSourcePath))
		{
			PublishedName = NewHandle;
		}
		else
		{
			NewHandle = FRenderResourceHandle();
		}
	}
	if (NewHandle == Handle && !bOwnedAnother)
	{
		return false;
	}
	Handle = NewHandle;
	Changed.Broadcast(ERenderResourceAssetChange::Handle);
	return true;
}

#endif

void FRenderResourceAssetSubscription::Reset()
{
#if WITH_EDITOR
	if (URenderResourceAsset* Previous = Followed.Get(/*bEvenIfPendingKill*/ true))
	{
		Previous->OnChanged().Remove(Handle);
	}
	Followed.Reset();
	Handle.Reset();
#endif
}
