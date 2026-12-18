// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"

#include "EntitySyncQueries.generated.h"

UCLASS()
class UEntitySyncQueries : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	~UEntitySyncQueries() override = default;

	virtual void PreRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	void RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility) override;
	void RegisterQueries(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	void RegisterRegistrationFilters(UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility) const override;
	void RegisterDealiaser(UE::Editor::DataStorage::ICompatibilityProvider& DataStorageCompatibility) const override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
private:
	void SetupQueries_AddPrefabInfoIfApplicable(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_AddEntityTagsIfApplicable(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncNameLabel(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncTypeInfoName(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncPrefabOverride(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncParentEntity(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncArchetype(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncParentComponent(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncUninitializedStatus(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncIDOStatus(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncEditorVisibility(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncOverlayColor(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncLevel(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;
	void SetupQueries_SyncWorldColumn(UE::Editor::DataStorage::ICoreProvider& DataStorage);
	void SetupQueries_SyncComponentHierarchy(UE::Editor::DataStorage::ICoreProvider& DataStorage) const;

	void PostEditorDataStorageUpdate();
	void RefreshUserFacingOverrides();

	/* Rows synced this update; their FUserFacingOverrideColumn is rebuilt after the update. Not a dirty tag: Mass flushes
	 * column adds before removes, so a parent's own removal would eat a tag its child set in the same pass. */
	mutable UE::Editor::DataStorage::FRowHandleArray RowsToRefreshOverrides;

	/* A list of entities that need to update their uninitialized property count alert. Currently, the alert lives on both the component row and
	 * the entity row since we don't show component rows in the Outliner. Ideally this would be done using a activable processor or sync tags in the future,
	 * but we cannot iterate child rows to gather the uninitialized count from the child components via a processor right now.
	 */
	mutable UE::Editor::DataStorage::FRowHandleArray EntitiesToUpdateAlerts;

};
