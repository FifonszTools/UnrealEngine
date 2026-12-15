// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditorShowObject.h"

#include "AssetDefinitionRegistry.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "Kismet2/BlueprintGraphBridge.h"
#include "Misc/Optional.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"

namespace UE::Editor::Private
{
	/**
	 * The asset that a path names or is inside of, or an invalid FAssetData if the path is not in
	 * an asset.
	 */
	FAssetData FindAssetToShow(const IAssetRegistry& AssetRegistry,
		const FSoftObjectPath& ObjectPath)
	{
		FAssetData Data = AssetRegistry.GetAssetByObjectPath(ObjectPath.GetWithoutSubPath());
		// The registry also describes loaded objects that aren't assets, such as those in the
		// transient package.
		const UObject* LoadedAsset = Data.FastGetAsset(/*bLoad=*/false);
		return LoadedAsset && !LoadedAsset->IsAsset() ? FAssetData() : Data;
	}

	/**
	 * Finds, without loading anything, the Blueprint whose generated class or class default object
	 * a path names or is inside of. Both are named after the Blueprint, in its package, whether or
	 * not they are loaded.
	 * @return The Blueprint, or an invalid FAssetData if the path is not in a Blueprint's class or
	 * class default object.
	 */
	FAssetData FindBlueprintOfClass(IAssetRegistry& AssetRegistry,
		const FSoftObjectPath& ObjectPath)
	{
		FString BlueprintName = ObjectPath.GetAssetName();
		BlueprintName.RemoveFromStart(DEFAULT_OBJECT_PREFIX);
		if (!BlueprintName.RemoveFromEnd(TEXT("_C")))
		{
			return FAssetData();
		}
		const FTopLevelAssetPath BlueprintPath(ObjectPath.GetLongPackageFName(),
			FName(BlueprintName));
		// A renamed Blueprint's redirector has the Blueprint's old name, not its class's.
		const FSoftObjectPath RedirectedPath =
			AssetRegistry.GetRedirectedObjectPath(FSoftObjectPath(BlueprintPath, FString()));
		FAssetData Data = FindAssetToShow(AssetRegistry, RedirectedPath);
		return Data.IsInstanceOf<UBlueprint>() ? Data : FAssetData();
	}

	/** Whether a path is in a loaded native class or its class default object. */
	bool IsInNativeClass(const FSoftObjectPath& ObjectPath)
	{
		const UObject* Object = ObjectPath.GetWithoutSubPath().ResolveObject();
		const UClass* Class = Object && Object->HasAnyFlags(RF_ClassDefaultObject)
			? Object->GetClass()
			: Cast<UClass>(Object);
		// A cooked Blueprint's class has no Blueprint either, so the class flag is checked
		// rather than the Blueprint.
		return Class && Class->HasAnyClassFlags(CLASS_Native);
	}

	/** The asset that ShowObject shows for a path, and how. */
	struct FShowTarget
	{
		/** The path, redirected. */
		FSoftObjectPath ObjectPath;
		/** The asset that is shown. */
		FAssetData Data;
		/** Whether the path is in the Blueprint's generated class or class default object. */
		bool bIsInBlueprintClass = false;
		/** Whether the asset is revealed in the Content Browser rather than opened in its editor. */
		bool bRevealInContentBrowser = false;
	};

	/**
	 * Finds, without loading anything, what ShowObject shows for a path.
	 * @param OutFailureReason If not null, set to the reason when the path is not in an asset.
	 * @return The target, or unset if the path is not in an asset.
	 */
	TOptional<FShowTarget> FindShowTarget(const FSoftObjectPath& LinkedPath,
		FString* OutFailureReason)
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		FShowTarget Target;
		// A path can name an asset that has since been renamed or moved.
		Target.ObjectPath = AssetRegistry.GetRedirectedObjectPath(LinkedPath);
		Target.Data = FindAssetToShow(AssetRegistry, Target.ObjectPath);
		// A loaded generated class already resolved to its Blueprint above. A class default
		// object, an unloaded class, and what they own hold the Blueprint's defaults, which its
		// editor shows.
		if (!Target.Data.IsValid())
		{
			Target.Data = FindBlueprintOfClass(AssetRegistry, Target.ObjectPath);
			Target.bIsInBlueprintClass = Target.Data.IsValid();
		}
		if (!Target.Data.IsValid())
		{
			if (OutFailureReason)
			{
				*OutFailureReason = IsInNativeClass(Target.ObjectPath)
					? FString::Printf(TEXT("%s is part of a native class, which has no editor."),
						*Target.ObjectPath.ToString())
					: FString::Printf(TEXT("Asset not found at path: %s"), *Target.ObjectPath.ToString());
			}
			return {};
		}
		const bool bShowsWholeAsset = Target.bIsInBlueprintClass
			|| Target.ObjectPath.GetSubPathString().IsEmpty();
		// Opening a map reloads the level without asking to save it, so a map is only revealed,
		// as is any other asset that isn't a Blueprint. A Blueprint opens its editor, as
		// double-clicking it in the Content Browser does.
		Target.bRevealInContentBrowser = Target.Data.IsInstanceOf<UWorld>()
			|| (bShowsWholeAsset && !Target.Data.IsInstanceOf<UBlueprint>());
		return Target;
	}

	/**
	 * Opens the editor of a target that ShowObject opens, and focuses in it the object the target names.
	 * @param OutFailureReason If not null, set to the reason when the editor could not be opened or
	 * the object was not found in it.
	 */
	bool OpenTargetEditor(const FShowTarget& Target, FString* OutFailureReason)
	{
		auto Fail = [OutFailureReason](FString&& Reason)
		{
			if (OutFailureReason)
			{
				*OutFailureReason = MoveTemp(Reason);
			}
			return false;
		};
		const FSoftObjectPath& ObjectPath = Target.ObjectPath;
		const FAssetData& Data = Target.Data;
		// Loading the asset to open its editor also lets the subobject be resolved.
		UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		UObject* Asset = Data.GetAsset();
		// Opening can be refused, for example for an asset that can't be edited, while its editor is already open.
		if (!Asset || (!AssetEditorSubsystem->OpenEditorForAsset(Asset) && !AssetEditorSubsystem->FindEditorForAsset(Asset, /*bFocusIfOpen=*/true)))
		{
			return Fail(FString::Printf(TEXT("Failed to open editor for asset: %s"),
				*Data.GetObjectPathString()));
		}
		if (ObjectPath.GetSubPathString().IsEmpty())
		{
			return true;
		}
		// Loading the Blueprint loaded its class and default object too.
		const UObject* Subobject = ObjectPath.ResolveObject();
		if (!Subobject)
		{
			return Fail(FString::Printf(TEXT("Subobject not found, so only its asset is open: %s"),
				*ObjectPath.ToString()));
		}
		// Focuses a Blueprint graph or node, as a Find in Blueprints result does. Other assets ignore
		// it. What a class or default object owns is shown by the Blueprint's editor as a whole.
		if (!Target.bIsInBlueprintClass)
		{
			GetBlueprintGraphBridge().BringKismetToFocusAttentionOnObject(Subobject);
		}
		return true;
	}

	/**
	 * Opens an asset's editor, or opens it read-only if it can't be edited, as the Recent Assets menu
	 * does, without the notification OpenEditorForAsset shows when it refuses. An editor already open
	 * for the asset is focused instead.
	 * @return False if the asset can be opened neither way.
	 */
	bool OpenEditorForAssetOrReadOnly(UObject& Asset)
	{
		UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (AssetEditorSubsystem->FindEditorForAsset(&Asset, /*bFocusIfOpen=*/true))
		{
			return true;
		}
		for (const EAssetTypeActivationOpenedMethod OpenedMethod : { EAssetTypeActivationOpenedMethod::Edit, EAssetTypeActivationOpenedMethod::View })
		{
			if (AssetEditorSubsystem->CanOpenEditorForAsset(&Asset, OpenedMethod, /*OutErrorMsg=*/nullptr))
			{
				return AssetEditorSubsystem->OpenEditorForAsset(&Asset, EToolkitMode::Standalone,
					/*OpenedFromLevelEditor=*/nullptr, /*bShowProgressWindow=*/true, OpenedMethod);
			}
		}
		return false;
	}

	/** Whether the Content Browser shows an asset, which it doesn't when its permission lists hide the asset's folder, package or class. */
	bool IsShownInContentBrowser(const FAssetData& Data)
	{
		return FAssetToolsModule::GetModule().Get().IsAssetVisible(Data);
	}

	/**
	 * Selects a target's asset in the Content Browser, without loading it.
	 * @param OutFailureReason If not null, set to the reason when the Content Browser hides the asset.
	 */
	bool SyncBrowserToTarget(const FShowTarget& Target, FString* OutFailureReason)
	{
		if (!IsShownInContentBrowser(Target.Data))
		{
			if (OutFailureReason)
			{
				*OutFailureReason = FString::Printf(TEXT("The Content Browser hides %s, so it can't be shown to the user; refer to it by path instead."), *Target.Data.GetObjectPathString());
			}
			return false;
		}
		// Syncing from FAssetData does not load the asset.
		GEditor->SyncBrowserToObject(Target.Data);
		return true;
	}
}

namespace UE::Editor
{
	bool ShowsObjectInContentBrowser(const FSoftObjectPath& ObjectPath)
	{
		const TOptional<Private::FShowTarget> Target = Private::FindShowTarget(ObjectPath, /*OutFailureReason=*/nullptr);
		return Target && Target->bRevealInContentBrowser && Private::IsShownInContentBrowser(Target->Data);
	}

	bool RevealObjectInContentBrowser(const FSoftObjectPath& ObjectPath, FString* OutFailureReason)
	{
		if (!GEditor)
		{
			if (OutFailureReason)
			{
				*OutFailureReason = TEXT("Editor not found.");
			}
			return false;
		}
		const TOptional<Private::FShowTarget> Target = Private::FindShowTarget(ObjectPath, OutFailureReason);
		if (!Target)
		{
			return false;
		}
		return Private::SyncBrowserToTarget(*Target, OutFailureReason);
	}

	bool ShowObject(const FSoftObjectPath& LinkedPath, FString* OutFailureReason)
	{
		auto Fail = [OutFailureReason](FString&& Reason)
		{
			if (OutFailureReason)
			{
				*OutFailureReason = MoveTemp(Reason);
			}
			return false;
		};
		if (!GEditor)
		{
			return Fail(TEXT("Editor not found."));
		}
		FString FailureReason;
		const TOptional<Private::FShowTarget> Target = Private::FindShowTarget(LinkedPath, &FailureReason);
		if (!Target)
		{
			return Fail(MoveTemp(FailureReason));
		}
		if (Target->bRevealInContentBrowser)
		{
			return Private::SyncBrowserToTarget(*Target, OutFailureReason);
		}
		return Private::OpenTargetEditor(*Target, OutFailureReason);
	}

	bool OpenObjectEditor(const FSoftObjectPath& ObjectPath, FString* OutFailureReason)
	{
		if (!GEditor)
		{
			if (OutFailureReason)
			{
				*OutFailureReason = TEXT("Editor not found.");
			}
			return false;
		}
		const TOptional<Private::FShowTarget> Target = Private::FindShowTarget(ObjectPath, OutFailureReason);
		if (!Target)
		{
			return false;
		}
		if (!Target->bRevealInContentBrowser)
		{
			return Private::OpenTargetEditor(*Target, OutFailureReason);
		}
		if (!Target->Data.IsInstanceOf<UWorld>())
		{
			if (UObject* Asset = Target->Data.GetAsset(); Asset && Private::OpenEditorForAssetOrReadOnly(*Asset))
			{
				return true;
			}
		}
		return Private::SyncBrowserToTarget(*Target, OutFailureReason);
	}

	TOptional<FText> GetObjectEditorName(const FSoftObjectPath& ObjectPath)
	{
		const TOptional<Private::FShowTarget> Target = Private::FindShowTarget(ObjectPath, /*OutFailureReason=*/nullptr);
		if (!Target || Target->Data.IsInstanceOf<UWorld>())
		{
			return {};
		}
		// The definition is found from the asset's native class, which is loaded even when the asset isn't.
		const UAssetDefinition* AssetDefinition = UAssetDefinitionRegistry::Get()->GetAssetDefinitionForAsset(Target->Data);
		if (!AssetDefinition)
		{
			return FText::GetEmpty();
		}
		const FText AssetName = AssetDefinition->GetAssetDisplayName(Target->Data);
		return AssetName.IsEmpty() ? AssetDefinition->GetAssetDisplayName() : AssetName;
	}
}
