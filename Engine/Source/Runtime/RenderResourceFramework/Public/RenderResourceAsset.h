// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderResourceHandle.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectSaveContext.h"

#include "Misc/EnumClassFlags.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#include "Delegates/Delegate.h"
#endif

#include "RenderResourceAsset.generated.h"

class IRenderResourceSource;
class ITargetPlatform;

/** What URenderResourceAsset::OnChanged reports. */
enum class ERenderResourceAssetChange : uint8
{
	None = 0,
	/** The handle names another resource (a rename, or a save into another package), or none (a sub-id collision), broadcast as the name changes, before its build. */
	Handle = 1 << 0,
	/** A completed build published the payload's location. */
	Built = 1 << 1,
};
ENUM_CLASS_FLAGS(ERenderResourceAssetChange);

namespace UE::RenderResource
{
	struct FBuildInput;
}

namespace UE::RenderResource::Private
{
	class FAssetBuild;
}

/**
 * Base of assets whose runtime data is one render resource, named by a handle.
 * In the editor the handle is named from the asset's path, and the asset publishes its build definition to the name table under it; an edit that changes the DDC key poisons the name at once, and the build that follows publishes the payload's location.
 * A cooked package carries a reference to the payload, which is saved with the package; the handle is the id that reference gets when the package loads, and resolves while the asset stays loaded.
 * Kinds supply the source as a UPARTIAL implementing IRenderResourceSource.
 */
UCLASS(Abstract)
class RENDERRESOURCEFRAMEWORK_API URenderResourceAsset : public UObject
{
	GENERATED_BODY()

public:
	/** Default slot of the asset's resource in its path identity. */
	static constexpr uint8 ResourceSlot = 0;

	/** The slot the handle is derived with. A kind overrides it so its handles never alias another kind's at the same path. */
	virtual uint8 GetResourceSlot() const
	{
		return ResourceSlot;
	}

	/** Invalid while the name the asset's path derives belongs to another object's path (a sub-id collision), until a rename or that object's removal frees it. */
	const FRenderResourceHandle& GetRenderResourceHandle() const
	{
		return Handle;
	}

	virtual void Serialize(FArchive& Ar) override;
	virtual void PostLoad() override;
	virtual void BeginDestroy() override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void PostDuplicate(bool bDuplicateForPIE) override;
	virtual void PostRename(UObject* OldOuter, const FName OldName) override;
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;
	virtual void BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) override;
	virtual bool IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform) override;
	virtual void ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform) override;
	virtual void ClearAllCachedCookedPlatformData() override;
	virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;

	/**
	 * Brings the handle, the published definition and the payload up to date with the current path and source; nothing when the latest request already covers them.
	 * For new objects (factory, tests) and edits.
	 */
	void RequestBuild();

	/** The full object path the handle was derived from. */
	const FString& GetHandleSourcePath() const
	{
		return HandleSourcePath;
	}

	/** The kind's source partial; null when its module is not loaded. */
	const IRenderResourceSource* GetSource() const;

	/** Broadcast on the game thread with what changed: Handle when the handle's name changes, Built once per completed build, after its payload's location was published. */
	DECLARE_EVENT_OneParam(URenderResourceAsset, FOnChanged, ERenderResourceAssetChange);
	FOnChanged& OnChanged()
	{
		return Changed;
	}
#endif

private:
#if WITH_EDITOR
	/** PIE copies and templates keep the stored handle and never publish; the cooker builds per target in BeginCache. */
	bool ShouldBuild() const;
	bool IsInPlayInEditorPackage() const;

	/** Loaded from cooked data: the handle is the one its package load gave it, and the asset has no source to publish or build. */
	bool IsInCookedPackage() const;

	/** Whether the handle is named from the asset's path and the asset publishes it: not a template, a PIE object or a cooked asset. */
	bool HasEditorName() const;

	/**
	 * Re-derives the handle's name from the current path and makes the asset its owner in the name table, withdrawing a name it owned before. True when it changed, after broadcasting OnChanged with Handle.
	 * The name is owned before the broadcast, so nothing a follower does in response can take it.
	 * A name another object's path owns is never taken: the handle becomes invalid instead.
	 * A name other than the one owned so far counts as a change, so an undo that restored the stored handle still rebinds.
	 */
	bool RefreshHandle();

	/** After a rename or a save into another package: publishes and builds under the new name. */
	void RebindIfHandleChanged();

	/**
	 * The build input of the current source, unset without one.
	 * Also has the source update the asset (IRenderResourceSource::UpdateOwner), so it matches the recipe whenever a definition is published.
	 */
	UE::RenderResource::FBuildInput MakeBuildInput();

	/**
	 * Publishes Input's definition under the handle's name, withdrawing a previously published name.
	 * A changed DDC key poisons the name: its location is cleared and the renderer is told.
	 * False when the asset does not publish the name, so it must not build under it: no editor name, or another object's path owns the name (a sub-id collision).
	 */
	bool PublishDefinition(const UE::RenderResource::FBuildInput& Input);
	void WithdrawPublishedName();

	/**
	 * The name of the editor object this PIE object was loaded for, derived from the package name without the PIE prefix.
	 * Never builds or publishes: the payload is the editor object's.
	 */
	void DerivePlayInEditorHandle();

	FString HandleSourcePath;
	FOnChanged Changed;

	/** The name the asset owns in the name table. */
	FRenderResourceHandle PublishedName;
#endif

	FRenderResourceHandle Handle;

	friend class UE::RenderResource::Private::FAssetBuild;
};

/**
 * Follows the OnChanged of the one asset an owner names, so it can resend its binding on a rename and refresh what it reads from the asset after a build.
 * Game thread. Outside the editor assets never change and it does nothing.
 */
class FRenderResourceAssetSubscription
{
public:
	/** Subscribes Handler to Asset in place of the asset followed so far; nothing when it already follows Asset; null unsubscribes. */
	template<typename OwnerType>
	void Follow(URenderResourceAsset* Asset, OwnerType* Owner, void (OwnerType::*Handler)(ERenderResourceAssetChange))
	{
#if WITH_EDITOR
		if (Followed.Get() == Asset)
		{
			return;
		}
		Reset();
		if (Asset != nullptr)
		{
			Handle = Asset->OnChanged().AddUObject(Owner, Handler);
			Followed = Asset;
		}
#endif
	}

	RENDERRESOURCEFRAMEWORK_API void Reset();

private:
#if WITH_EDITOR
	TWeakObjectPtr<URenderResourceAsset> Followed;
	FDelegateHandle Handle;
#endif
};
