// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetActionOperations.h"

#include "ContentBrowserModule.h"
#include "Editor.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "IContentBrowserSingleton.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "TedsAssetDataColumns.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetActionOperations)

#define LOCTEXT_NAMESPACE "AssetActionOperations"

namespace UE::Editor::AssetData::Private
{
	using namespace UE::Editor::DataStorage;

	static void SetDescription(ICoreProvider& Storage, RowHandle Input, FText Text)
	{
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = MoveTemp(Text);
		}
	}

	static const FAssetData* GetAssetData(const ICoreProvider& Storage, RowHandle Input)
	{
		const FAssetDataColumn_Experimental* Column =
			Storage.GetColumn<FAssetDataColumn_Experimental>(Operations::Utilities::GetSourceRow(Storage, Input));
		return Column && Column->AssetData.IsValid() ? &Column->AssetData : nullptr;
	}

	static bool ProbeBrowse(const ICoreProvider& Storage, RowHandle Input)
	{
		return Storage.HasColumns<FAssetDataColumn_Experimental>(Operations::Utilities::GetSourceRow(Storage, Input));
	}

	static bool TestBrowse(ICoreProvider& Storage, RowHandle Input)
	{
		if (!GetAssetData(Storage, Input))
		{
			SetDescription(Storage, Input, LOCTEXT("NoAssetData", "The asset can't be found."));
			return false;
		}
		if (!FModuleManager::Get().IsModuleLoaded("ContentBrowser"))
		{
			SetDescription(Storage, Input, LOCTEXT("NoContentBrowser", "The Content Browser isn't available."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("BrowseAsset", "Select the asset in the Content Browser."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyBrowse(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestBrowse(Storage, Input))
		{
			return {};
		}
		IContentBrowserSingleton::Get().SyncBrowserToAssets({ *GetAssetData(Storage, Input) });
		return Operations::FResult();
	}

	static bool TestOpen(ICoreProvider& Storage, RowHandle Input)
	{
		if (!GetAssetData(Storage, Input))
		{
			SetDescription(Storage, Input, LOCTEXT("NoAssetData", "The asset can't be found."));
			return false;
		}
		if (!GEditor || !GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			SetDescription(Storage, Input, LOCTEXT("NoAssetEditors", "Asset editors aren't available."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("OpenAsset", "Open the asset's editor."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyOpen(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestOpen(Storage, Input))
		{
			return {};
		}
		UObject* Asset = GetAssetData(Storage, Input)->GetAsset();
		if (!Asset || !GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Asset))
		{
			SetDescription(Storage, Input, LOCTEXT("OpenAssetFailed", "The asset could not be opened."));
			return {};
		}
		return Operations::FResult();
	}
}

void UAssetActionOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::AssetData::Private;

	if (UBrowseOperationSystem* Browse = DataStorage.FindFactory<UBrowseOperationSystem>())
	{
		BrowseRow = Browse->AddOperation(BrowseOperationName, &ApplyBrowse, &TestBrowse, &ProbeBrowse);
		if (DataStorage.IsRowAvailable(BrowseRow))
		{
			DataStorage.AddColumn(BrowseRow, Operations::FLabelColumn{ .Value = NSLOCTEXT("AssetActionOperations", "ContentBrowserLabel", "Content Browser") });
		}
	}
	if (UOpenOperationSystem* Open = DataStorage.FindFactory<UOpenOperationSystem>())
	{
		OpenRow = Open->AddOperation(OpenOperationName, &ApplyOpen, &TestOpen, &ProbeBrowse);
		if (DataStorage.IsRowAvailable(OpenRow))
		{
			DataStorage.AddColumn(OpenRow, Operations::FLabelColumn{ .Value = NSLOCTEXT("AssetActionOperations", "AssetEditorLabel", "Asset Editor") });
		}
	}
}

void UAssetActionOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	if (DataStorage.IsRowAvailable(BrowseRow))
	{
		DataStorage.RemoveRow(BrowseRow);
	}
	BrowseRow = UE::Editor::DataStorage::InvalidRowHandle;
	if (DataStorage.IsRowAvailable(OpenRow))
	{
		DataStorage.RemoveRow(OpenRow);
	}
	OpenRow = UE::Editor::DataStorage::InvalidRowHandle;
}

#undef LOCTEXT_NAMESPACE
