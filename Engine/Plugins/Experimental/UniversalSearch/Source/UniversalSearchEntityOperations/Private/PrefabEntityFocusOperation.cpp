// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PrefabEntityFocusOperation.h"

#include "Columns/EntityIdentificationColumns.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Entity.h"
#include "EntityPrefab.h"
#include "EntityPrefabToolkit.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PrefabEntityFocusOperation)

#define LOCTEXT_NAMESPACE "PrefabEntityFocusOperation"

namespace UE::EntityPrefabEditor::Private
{
	using namespace UE::Editor::DataStorage;

	static verse::entity* GetEntity(const ICoreProvider& Storage, RowHandle Input)
	{
		const RowHandle Source = Operations::Utilities::GetSourceRow(Storage, Input);
		const FTypedElementUObjectColumn* Object = Storage.HasColumns<FEntityTag>(Source) ? Storage.GetColumn<FTypedElementUObjectColumn>(Source) : nullptr;
		return Object ? Cast<verse::entity>(Object->Object.Get()) : nullptr;
	}

	/** The open prefab editor whose world has the entity. */
	static FEntityPrefabToolkit* FindToolkit(const verse::entity& Entity)
	{
		const UWorld* World = Entity.GetWorld();
		UAssetEditorSubsystem* AssetEditors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
		if (!World || !AssetEditors)
		{
			return nullptr;
		}
		static const FName ToolkitName(TEXT("EntityPrefabToolkit"));
		for (UObject* Asset : AssetEditors->GetAllEditedAssets())
		{
			if (!Cast<UEntityPrefab>(Asset))
			{
				continue;
			}
			IAssetEditorInstance* Editor = AssetEditors->FindEditorForAsset(Asset, /*bFocusIfOpen=*/ false);
			if (Editor && Editor->GetEditorName() == ToolkitName)
			{
				FEntityPrefabToolkit* Toolkit = static_cast<FEntityPrefabToolkit*>(Editor);
				if (Toolkit->GetWorld() == World)
				{
					return Toolkit;
				}
			}
		}
		return nullptr;
	}

	static bool Probe(const ICoreProvider& Storage, RowHandle Input)
	{
		const verse::entity* Entity = GetEntity(Storage, Input);
		return Entity && FindToolkit(*Entity);
	}

	static bool Test(ICoreProvider& Storage, RowHandle Input)
	{
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = LOCTEXT("FocusInPrefabEditor", "Select and frame the entity in its prefab editor.");
		}
		return Probe(Storage, Input);
	}

	static TOptional<Operations::FResult> Apply(ICoreProvider& Storage, RowHandle Input)
	{
		verse::entity* Entity = GetEntity(Storage, Input);
		FEntityPrefabToolkit* Toolkit = Entity ? FindToolkit(*Entity) : nullptr;
		if (!Toolkit)
		{
			return {};
		}
		Toolkit->BringToolkitToFront();
		Toolkit->SelectEntity(Entity);
		Toolkit->FocusOnSelection();
		return Operations::FResult();
	}
}

void UEntityPrefabActionOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::EntityPrefabEditor::Private;

	if (UFocusOperationSystem* System = DataStorage.FindFactory<UFocusOperationSystem>())
	{
		FocusRow = System->AddOperation(TEXT("FocusEntityInPrefabEditor"), &Apply, &Test, &Probe, UOperationSystem::DefaultPriority + 1);
		if (DataStorage.IsRowAvailable(FocusRow))
		{
			DataStorage.AddColumn(FocusRow, Operations::FLabelColumn{ .Value = NSLOCTEXT("PrefabEntityFocusOperation", "PrefabEditorLabel", "Prefab Editor") });
		}
	}
}

void UEntityPrefabActionOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	if (DataStorage.IsRowAvailable(FocusRow))
	{
		DataStorage.RemoveRow(FocusRow);
	}
	FocusRow = UE::Editor::DataStorage::InvalidRowHandle;
}

#undef LOCTEXT_NAMESPACE
