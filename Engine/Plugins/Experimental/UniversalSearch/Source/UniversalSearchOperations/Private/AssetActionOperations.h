// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"

#include "AssetActionOperations.generated.h"

/**
 * Registers the TEDS operations for asset rows: Open opens the asset's editor, and is their default action. Browse selects the asset
 * in the Content Browser.
 */
UCLASS()
class UAssetActionOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	static constexpr const TCHAR* BrowseOperationName = TEXT("BrowseAsset");
	static constexpr const TCHAR* OpenOperationName = TEXT("OpenAsset");

	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	UE::Editor::DataStorage::RowHandle BrowseRow;
	UE::Editor::DataStorage::RowHandle OpenRow;
};
