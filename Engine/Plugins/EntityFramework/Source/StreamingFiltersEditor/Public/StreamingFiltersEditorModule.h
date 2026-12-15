// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/Docking/TabManager.h"
#include "Modules/ModuleInterface.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API STREAMINGFILTERSEDITOR_API

class FWorkspaceItem;
class SDockTab;
class SStreamingFiltersBrowser;

/** The Streaming Filters editor: the Scene Graph counterpart of the actor Data Layers Outliner. */
class FStreamingFiltersEditorModule : public IModuleInterface
{
public:
	static UE_API const FName TabId;

	/** Name of the "World" group of the level editor's Window menu, next to "World Partition", that holds the tab. */
	static UE_API const FName WorldCategoryName;

	/** The "World" group of the level editor's Window menu, created the first time it is asked for. */
	static UE_API TSharedRef<FWorkspaceItem> GetOrAddWorldCategory();

	UE_API virtual void StartupModule() override;
	UE_API virtual void ShutdownModule() override;

	/** Opens the Streaming Filters tab (if needed) and selects the row of a filter class, e.g. from an entity's details. */
	UE_API void SyncToFilter(const UClass* FilterClass);

private:
	void RegisterTabs(TSharedPtr<FTabManager> TabManager);
	TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& Args);

	TWeakPtr<SStreamingFiltersBrowser> Browser;
};

#undef UE_API
