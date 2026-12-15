// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityClassTypeActions.h"

#include "Engine/BlueprintGeneratedClass.h"
#include "Entity.h"
#include "EntityPrefabEditor.h"
#include "Misc/MessageDialog.h"
#include "SceneGraphEditorUtil.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenuSection.h"

#define LOCTEXT_NAMESPACE "EntityClassTypeActions"

UClass* FEntityClassTypeActions::GetSupportedClass() const
{
	return verse::entity::StaticClass();
}

TSharedPtr<SWidget> FEntityClassTypeActions::GetThumbnailOverlay(const FAssetData& AssetData) const
{
	return nullptr;
}

EAssetCommandResult FEntityClassTypeActions::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();

	TArray<FAssetData> AssetsThatFailedToLoad;
	const TArray<UBlueprintGeneratedClass*> LoadedClasses = OpenArgs.LoadObjects<UBlueprintGeneratedClass>({}, &AssetsThatFailedToLoad);

	for (UBlueprintGeneratedClass* GeneratedClass : LoadedClasses)
	{
		UEntityPrefabEditor* AssetEditor = NewObject<UEntityPrefabEditor>(AssetEditorSubsystem, NAME_None, RF_Transient);
		AssetEditor->SetObjectToEdit(GeneratedClass);
		AssetEditor->Initialize();
	}

	for (const FAssetData& FailedAsset : AssetsThatFailedToLoad)
	{
		if (FailedAsset.IsInstanceOf(UBlueprintGeneratedClass::StaticClass()))
		{
			FMessageDialog::Open(EAppMsgType::Ok, FText::Format(
				LOCTEXT("FailedToLoadEntityPrefab", "'{0}' could not be loaded."), GetAssetItemDisplayName(FailedAsset)));
		}
	}

	return LoadedClasses.Num() > 0 ? EAssetCommandResult::Handled : EAssetCommandResult::Unhandled;
}

void FEntityClassTypeActions::CustomizeAssetContextMenu(FToolMenuSection& Section, const FAssetData& AssetData) const
{
	// Remove the generic "create child Blueprint" entries added by the default BPGC/Class definitions. Prefabs don't
	// support the common Blueprint class actions
	Section.Blocks.RemoveAll([](const FToolMenuEntry& Entry)
	{
		return Entry.Name == "BlueprintGeneratedClass_NewDerivedBlueprint" || Entry.Name == "NewDerivedBlueprintClass";
	});
}

FText FEntityClassTypeActions::GetAssetItemDisplayName(const FAssetData& AssetData) const
{
	// Name only, since this can run off the game thread
	return UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(AssetData.AssetName);
}

#undef LOCTEXT_NAMESPACE
