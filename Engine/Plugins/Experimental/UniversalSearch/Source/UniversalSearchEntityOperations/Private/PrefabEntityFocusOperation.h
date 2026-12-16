// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"

#include "PrefabEntityFocusOperation.generated.h"

/**
 * Registers the TEDS Focus operation for entities in an open prefab editor: it brings the editor forward, selects the entity and frames
 * it. It takes priority over the level's Focus, which only moves the level viewports.
 */
UCLASS()
class UEntityPrefabActionOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	UE::Editor::DataStorage::RowHandle FocusRow;
};
