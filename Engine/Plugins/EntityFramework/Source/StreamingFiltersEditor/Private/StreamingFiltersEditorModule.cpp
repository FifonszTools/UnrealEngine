// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFiltersEditorModule.h"

#include "CoreGlobals.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "SStreamingFiltersBrowser.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

IMPLEMENT_MODULE(FStreamingFiltersEditorModule, StreamingFiltersEditor)

const FName FStreamingFiltersEditorModule::TabId(TEXT("StreamingFiltersBrowser"));
const FName FStreamingFiltersEditorModule::WorldCategoryName(TEXT("World"));

TSharedRef<FWorkspaceItem> FStreamingFiltersEditorModule::GetOrAddWorldCategory()
{
	const TSharedRef<FWorkspaceItem> LevelEditorCategory = WorkspaceMenu::GetMenuStructure().GetLevelEditorCategory();
	for (const TSharedRef<FWorkspaceItem>& Child : LevelEditorCategory->GetChildItems())
	{
		if (Child->GetFName() == WorldCategoryName)
		{
			return Child;
		}
	}
	return LevelEditorCategory->AddGroup(WorldCategoryName, LOCTEXT("WorldCategory", "World"), LOCTEXT("WorldCategoryTooltip", "Open a World tab."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.World"), /*bSortChildren*/ true);
}

void FStreamingFiltersEditorModule::StartupModule()
{
	if (!GIsEditor || IsRunningCommandlet())
	{
		return;
	}

	FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
	LevelEditorModule.OnRegisterTabs().AddRaw(this, &FStreamingFiltersEditorModule::RegisterTabs);

	// The level editor broadcasts OnRegisterTabs once, when it builds its tab manager: catch up if that already happened.
	if (TSharedPtr<FTabManager> TabManager = LevelEditorModule.GetLevelEditorTabManager())
	{
		RegisterTabs(TabManager);
	}
}

void FStreamingFiltersEditorModule::ShutdownModule()
{
	if (FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>("LevelEditor"))
	{
		LevelEditorModule->OnRegisterTabs().RemoveAll(this);
		if (TSharedPtr<FTabManager> TabManager = LevelEditorModule->GetLevelEditorTabManager())
		{
			TabManager->UnregisterTabSpawner(TabId);
		}
	}

	// The World group is created by this module: remove it with the tab unless another tool registered a tab in it.
	// Without the menu module loaded there is no group to remove, and loading it while shutting down is not allowed.
	if (!FModuleManager::Get().IsModuleLoaded("WorkspaceMenuStructure"))
	{
		return;
	}
	const TSharedRef<FWorkspaceItem> LevelEditorCategory = WorkspaceMenu::GetMenuStructure().GetLevelEditorCategory();
	TSharedPtr<FWorkspaceItem> WorldCategory;
	for (const TSharedRef<FWorkspaceItem>& Child : LevelEditorCategory->GetChildItems())
	{
		if (Child->GetFName() == WorldCategoryName && Child->GetChildItems().Num() <= 1)
		{
			WorldCategory = Child;
			break;
		}
	}
	// RemoveItem removes from the array GetChildItems returns, so it must not be given a reference into that array.
	if (WorldCategory)
	{
		LevelEditorCategory->RemoveItem(WorldCategory.ToSharedRef());
	}
}

void FStreamingFiltersEditorModule::RegisterTabs(TSharedPtr<FTabManager> TabManager)
{
	if (!TabManager || TabManager->HasTabSpawner(TabId))
	{
		return;
	}

	TabManager->RegisterTabSpawner(TabId, FOnSpawnTab::CreateRaw(this, &FStreamingFiltersEditorModule::SpawnTab))
		.SetDisplayName(LOCTEXT("StreamingFiltersTabMenuLabel", "Streaming Filters"))
		.SetTooltipText(LOCTEXT("StreamingFiltersTabTooltip", "Open the Streaming Filters editor: the Scene Graph streaming filters and data layers, and the entities that list them."))
		.SetGroup(GetOrAddWorldCategory())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.DataLayers"));
}

TSharedRef<SDockTab> FStreamingFiltersEditorModule::SpawnTab(const FSpawnTabArgs& Args)
{
	TSharedRef<SStreamingFiltersBrowser> NewBrowser = SNew(SStreamingFiltersBrowser);
	Browser = NewBrowser;
	return SNew(SDockTab)
		.Label(LOCTEXT("StreamingFiltersTabTitle", "Streaming Filters"))
		[
			NewBrowser
		];
}

void FStreamingFiltersEditorModule::SyncToFilter(const UClass* FilterClass)
{
	if (FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>("LevelEditor"))
	{
		if (TSharedPtr<FTabManager> TabManager = LevelEditorModule->GetLevelEditorTabManager())
		{
			TabManager->TryInvokeTab(TabId);
		}
	}
	if (TSharedPtr<SStreamingFiltersBrowser> PinnedBrowser = Browser.Pin())
	{
		PinnedBrowser->SyncToFilter(FilterClass);
	}
}

#undef LOCTEXT_NAMESPACE
