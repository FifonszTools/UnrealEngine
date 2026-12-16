// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityActionOperations.h"

#include "AssetRegistry/AssetIdentifier.h"
#include "Columns/EntityIdentificationColumns.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Entity.h"
#include "HAL/PlatformApplicationMisc.h"
#include "LevelEditor.h"
#include "LevelEditorSubsystem.h"
#include "LevelEntity.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphUtil.h"
#include "Styling/AppStyle.h"
#include "TedsActionSystem.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsStandardActions.h"
#include "Widgets/Docking/SDockTab.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EntityActionOperations)

#define LOCTEXT_NAMESPACE "EntityActionOperations"

namespace UE::UniversalSearch::EntityOperations::Private
{
	using namespace UE::Editor::DataStorage;

	static void SetDescription(ICoreProvider& Storage, RowHandle Input, FText Text)
	{
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = MoveTemp(Text);
		}
	}

	static bool ProbeEntity(const ICoreProvider& Storage, RowHandle Input)
	{
		return Storage.HasColumns<FEntityTag>(Operations::Utilities::GetSourceRow(Storage, Input));
	}

	static verse::entity* GetEntity(const ICoreProvider& Storage, RowHandle Input)
	{
		const FTypedElementUObjectColumn* Column = Storage.GetColumn<FTypedElementUObjectColumn>(Operations::Utilities::GetSourceRow(Storage, Input));
		return Column ? Cast<verse::entity>(Column->Object) : nullptr;
	}

	/** The entity, or null with the reason as description. */
	static verse::entity* GetValidEntity(ICoreProvider& Storage, RowHandle Input)
	{
		verse::entity* Entity = GetEntity(Storage, Input);
		if (!Entity)
		{
			SetDescription(Storage, Input, LOCTEXT("InvalidEntity", "Entity is invalid."));
		}
		return Entity;
	}

	/** Whether the entity is in the level editor's world, not in a prefab editor or other preview world. */
	static bool IsInEditorWorld(ICoreProvider& Storage, RowHandle Input, const verse::entity& Entity)
	{
		const UWorld* World = Entity.GetWorld();
		if (!World || !GEditor || World != GEditor->GetEditorWorldContext().World())
		{
			SetDescription(Storage, Input, LOCTEXT("NotInLevel", "The entity isn't in a level."));
			return false;
		}
		return true;
	}

	//
	// Focus
	//

	/** Bounds as the F key frames them: owned entities and transform components included. */
	static bool GetFocusBounds(ICoreProvider& Storage, RowHandle Input, FBoxSphereBounds& OutBounds)
	{
		const verse::entity* Entity = GetValidEntity(Storage, Input);
		if (!Entity || !IsInEditorWorld(Storage, Input, *Entity))
		{
			return false;
		}
		UE::SceneGraphUtil::FGetEntityBoundsOptions Options;
		Options.bIncludeTransformComponents = true;
		if (!UE::SceneGraphUtil::GetEntityBounds(Entity, OutBounds, Options))
		{
			SetDescription(Storage, Input, LOCTEXT("NoBounds", "Entity has nothing to frame."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("FocusEntity", "Focus the viewport on the entity."));
		return true;
	}

	static bool TestFocus(ICoreProvider& Storage, RowHandle Input)
	{
		FBoxSphereBounds Bounds;
		return GEditor && GetFocusBounds(Storage, Input, Bounds);
	}

	static TOptional<Operations::FResult> ApplyFocus(ICoreProvider& Storage, RowHandle Input)
	{
		FBoxSphereBounds Bounds;
		if (!GEditor || !GetFocusBounds(Storage, Input, Bounds))
		{
			return {};
		}
		// Another editor, such as a prefab editor, may be in front of the level.
		if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
		{
			if (const TSharedPtr<SDockTab> Tab = LevelEditor->GetLevelEditorTab())
			{
				Tab->ActivateInParent(ETabActivationCause::SetDirectly);
			}
		}
		GEditor->MoveViewportCamerasToBox(Bounds.GetBox(), /*bActiveViewportOnly=*/ true);
		return Operations::FResult();
	}

	//
	// Select
	//

	static UTypedElementSelectionSet* GetLevelEditorSelection()
	{
		ULevelEditorSubsystem* LevelEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
		return LevelEditorSubsystem ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
	}

	static verse::entity* GetSelectableEntity(ICoreProvider& Storage, RowHandle Input)
	{
		verse::entity* Entity = GetValidEntity(Storage, Input);
		if (!Entity || !IsInEditorWorld(Storage, Input, *Entity))
		{
			return nullptr;
		}
		if (!GetLevelEditorSelection())
		{
			SetDescription(Storage, Input, LOCTEXT("NoSelection", "The Level Editor isn't open."));
			return nullptr;
		}
		SetDescription(Storage, Input, LOCTEXT("SelectEntity", "Select the entity in the level."));
		return Entity;
	}

	static bool TestSelect(ICoreProvider& Storage, RowHandle Input)
	{
		return GetSelectableEntity(Storage, Input) != nullptr;
	}

	static TOptional<Operations::FResult> ApplySelect(ICoreProvider& Storage, RowHandle Input)
	{
		verse::entity* Entity = GetSelectableEntity(Storage, Input);
		if (!Entity)
		{
			return {};
		}
		GetLevelEditorSelection()->ClearSelection(FTypedElementSelectionOptions());
		UE::SceneGraphEditorUtil::AddEntityToLevelEditorSelection(Entity);
		return Operations::FResult();
	}

	//
	// Copy File Path, Copy Object Path, Reference Viewer: as the entity's context menu does them.
	//

	static const UPackage* GetPackage(ICoreProvider& Storage, RowHandle Input)
	{
		const verse::entity* Entity = GetValidEntity(Storage, Input);
		const UPackage* Package = Entity ? Entity->GetPackage() : nullptr;
		if (Entity && !Package)
		{
			SetDescription(Storage, Input, LOCTEXT("NoPackage", "The entity isn't in a package."));
		}
		return Package;
	}

	static bool TestCopyFilePath(ICoreProvider& Storage, RowHandle Input)
	{
		const UPackage* Package = GetPackage(Storage, Input);
		if (!Package)
		{
			return false;
		}
		if (Package->GetLoadedPath().IsEmpty())
		{
			SetDescription(Storage, Input, LOCTEXT("NoFile", "The entity's package hasn't been saved to a file."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("CopyFilePathDescription", "Copy the entity's file path."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyCopyFilePath(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestCopyFilePath(Storage, Input))
		{
			return {};
		}
		const UPackage* Package = GetPackage(Storage, Input);
		FString LocalFullPath = FPaths::ConvertRelativePathToFull(Package->GetLoadedPath().GetLocalFullPath());
		FPaths::MakePlatformFilename(LocalFullPath);
		FPlatformApplicationMisc::ClipboardCopy(*LocalFullPath);
		return Operations::FResult();
	}

	static bool TestCopyObjectPath(ICoreProvider& Storage, RowHandle Input)
	{
		if (!GetValidEntity(Storage, Input))
		{
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("CopyObjectPathDescription", "Copy the entity's object path."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyCopyObjectPath(ICoreProvider& Storage, RowHandle Input)
	{
		const verse::entity* Entity = GetValidEntity(Storage, Input);
		if (!Entity)
		{
			return {};
		}
		FPlatformApplicationMisc::ClipboardCopy(*Entity->GetPathName());
		return Operations::FResult();
	}

	static bool TestReferenceViewer(ICoreProvider& Storage, RowHandle Input)
	{
		if (!GetPackage(Storage, Input))
		{
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("ReferenceViewerDescription", "Show the references of the entity's package."));
		return true;
	}

	/** Adds an entity operation to the operation system, with the label users pick it by when it's one of several. */
	template<typename SystemType>
	static RowHandle AddOperation(ICoreProvider& Storage, FName Name, Operations::FApplyCallback Apply, Operations::FTestCallback Test,
		FText Label = FText())
	{
		SystemType* System = Storage.FindFactory<SystemType>();
		const RowHandle Row = System ? System->AddOperation(Name, MoveTemp(Apply), MoveTemp(Test), &ProbeEntity) : InvalidRowHandle;
		if (Storage.IsRowAvailable(Row) && !Label.IsEmpty())
		{
			Storage.AddColumn(Row, Operations::FLabelColumn{ .Value = MoveTemp(Label) });
		}
		return Row;
	}

	static TOptional<Operations::FResult> ApplyReferenceViewer(ICoreProvider& Storage, RowHandle Input)
	{
		const UPackage* Package = GetPackage(Storage, Input);
		if (!Package)
		{
			return {};
		}
		FEditorDelegates::OnOpenReferenceViewer.Broadcast({ FAssetIdentifier(Package->GetFName()) }, FReferenceViewerParams());
		return Operations::FResult();
	}
}

void UEntityActionOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::UniversalSearch::EntityOperations::Private;

	OperationRows.Add(AddOperation<UFocusOperationSystem>(DataStorage, TEXT("FocusEntity"), &ApplyFocus, &TestFocus,
		LOCTEXT("LevelViewportLabel", "Level Viewport")));
	OperationRows.Add(AddOperation<USelectOperationSystem>(DataStorage, TEXT("SelectEntity"), &ApplySelect, &TestSelect,
		LOCTEXT("LevelLabel", "Level")));
	OperationRows.Add(AddOperation<UEntityCopyFilePathOperationSystem>(DataStorage, TEXT("CopyEntityFilePath"), &ApplyCopyFilePath,
		&TestCopyFilePath));
	OperationRows.Add(AddOperation<UEntityCopyObjectPathOperationSystem>(DataStorage, TEXT("CopyEntityObjectPath"), &ApplyCopyObjectPath,
		&TestCopyObjectPath));
	OperationRows.Add(AddOperation<UEntityReferenceViewerOperationSystem>(DataStorage, TEXT("OpenEntityInReferenceViewer"),
		&ApplyReferenceViewer, &TestReferenceViewer));

	UActionSystem* ActionSystem = DataStorage.FindFactory<UActionSystem>();
	if (!ActionSystem)
	{
		return;
	}
	ActionSystem->RegisterAction(Actions::FActionDescription{
		.Name = Actions::Entity::CopyFilePath,
		.OperationSystem = UEntityCopyFilePathOperationSystem::StaticClass(),
		.Label = LOCTEXT("CopyFilePathLabel", "Copy File Path"),
		.Tooltip = LOCTEXT("CopyFilePathTooltip", "Copy the file path of the package the entity is saved in to the clipboard."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy") });
	ActionSystem->RegisterAction(Actions::FActionDescription{
		.Name = Actions::Entity::CopyObjectPath,
		.OperationSystem = UEntityCopyObjectPathOperationSystem::StaticClass(),
		.Label = LOCTEXT("CopyObjectPathLabel", "Copy Object Path"),
		.Tooltip = LOCTEXT("CopyObjectPathTooltip", "Copy the object path of the entity to the clipboard."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy") });
	ActionSystem->RegisterAction(Actions::FActionDescription{
		.Name = Actions::Entity::ReferenceViewer,
		.OperationSystem = UEntityReferenceViewerOperationSystem::StaticClass(),
		.Label = LOCTEXT("ReferenceViewerLabel", "Open in Reference Viewer..."),
		.Tooltip = LOCTEXT("ReferenceViewerTooltip", "Show the references of the entity's package in the Reference Viewer."),
		.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "ContentBrowser.ReferenceViewer") });
}

void UEntityActionOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;

	for (RowHandle Row : OperationRows)
	{
		if (DataStorage.IsRowAvailable(Row))
		{
			DataStorage.RemoveRow(Row);
		}
	}
	OperationRows.Reset();
	if (UActionSystem* ActionSystem = DataStorage.FindFactory<UActionSystem>())
	{
		ActionSystem->UnregisterAction(Actions::Entity::CopyFilePath);
		ActionSystem->UnregisterAction(Actions::Entity::CopyObjectPath);
		ActionSystem->UnregisterAction(Actions::Entity::ReferenceViewer);
	}
}

#undef LOCTEXT_NAMESPACE
