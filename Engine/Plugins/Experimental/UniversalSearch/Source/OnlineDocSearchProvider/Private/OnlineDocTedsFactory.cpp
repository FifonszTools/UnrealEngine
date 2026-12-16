// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineDocTedsFactory.h"

#include "Elements/Interfaces/TypedElementQueryStorageInterfaces.h"
#include "OnlineDocColumns.h"

void UOnlineDocTedsFactory::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	OnlineDocTable = DataStorage.RegisterTable(
		TTypedElementColumnTypeList<FOnlineDocLinkColumn, FOnlineDocTag>(),
		FName("OnlineDoc"));
}

UE::Editor::DataStorage::TableHandle UOnlineDocTedsFactory::GetOnlineDocTable() const
{
	return OnlineDocTable;
}
