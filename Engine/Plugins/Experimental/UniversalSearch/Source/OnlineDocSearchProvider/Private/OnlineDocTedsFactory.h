// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"

#include "OnlineDocTedsFactory.generated.h"

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
} // namespace UE::Editor::DataStorage

UCLASS()
class UOnlineDocTedsFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual ~UOnlineDocTedsFactory() override = default;

	virtual void RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

	UE::Editor::DataStorage::TableHandle GetOnlineDocTable() const;

private:
	UE::Editor::DataStorage::TableHandle OnlineDocTable = UE::Editor::DataStorage::InvalidTableHandle;
};
