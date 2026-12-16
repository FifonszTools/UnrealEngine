// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UniversalSearchWorlds.h"

#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "Subsystems/AssetEditorSubsystem.h"

#define LOCTEXT_NAMESPACE "UniversalSearchWorlds"

namespace UE::UniversalSearch
{
	bool IsEditorLevelWorld(const UWorld* World)
	{
		return World && GEditor && World == GEditor->GetEditorWorldContext().World();
	}

	FText GetEditorWorldDisplayName(const UWorld* World)
	{
		if (!World || !GEditor)
		{
			return FText::GetEmpty();
		}
		if (IsEditorLevelWorld(World))
		{
			return FText::FromString(World->GetMapName());
		}
		// A prefab editor puts the prefab's class default entity in its world.
		if (UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			for (UObject* Asset : AssetEditors->GetAllEditedAssets())
			{
				// A cooked prefab is edited through its generated class.
				const UBlueprint* Blueprint = Cast<UBlueprint>(Asset);
				const UClass* Class = Blueprint ? Blueprint->GeneratedClass.Get() : Cast<UClass>(Asset);
				const UObject* Default = Class ? Class->GetDefaultObject(false) : nullptr;
				if (Default && Default->GetWorld() == World)
				{
					return FText::Format(LOCTEXT("AssetEditorWorld", "{0} editor"), FText::FromString(FPackageName::GetShortName(Asset->GetPackage()->GetName())));
				}
			}
		}
		return FText::GetEmpty();
	}
}

#undef LOCTEXT_NAMESPACE
