// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Framework/Docking/TabManager.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SBox.h"

/** Helpers shared by the Slate docking automation tests (SlateDockTabSidebarTest.cpp, SlateDockingTabWellTest.cpp, SlateDockingLayoutTest.cpp). */
namespace UE::Slate::Test::DockingHelpers
{
	/**
	 * A tab manager whose tabs each hold an SBox, and the layout of one primary area with one stack restored from it.
	 * Register the tabs, adjust TabManager if needed, then call Restore. The destructor closes the areas, unregisters the tabs
	 * and restores the global active tab, which restoring and activating test tabs changes.
	 */
	struct FTestDockingLayout
	{
		explicit FTestDockingLayout(TConstArrayView<FName> TabIds)
			: OwnerTab(SNew(SDockTab).TabRole(ETabRole::MajorTab))
			, TabManager(FGlobalTabmanager::Get()->NewTabManager(OwnerTab))
			, PreviousActiveTab(FGlobalTabmanager::Get()->GetActiveTab())
		{
			for (const FName TabId : TabIds)
			{
				const TSharedRef<SWidget> Content = SNew(SBox);
				TabContents.Add(TabId, Content);
				TabManager->RegisterTabSpawner(TabId, FOnSpawnTab::CreateLambda([Content](const FSpawnTabArgs&)
				{
					return SNew(SDockTab).TabRole(ETabRole::PanelTab)[Content];
				}));
			}
		}

		~FTestDockingLayout()
		{
			TabManager->CloseAllAreas();
			TabManager->UnregisterAllTabSpawners();
			FGlobalTabmanager::Get()->SetActiveTab(PreviousActiveTab);
		}

		/** Restores a primary area holding Stack. Returns false if the layout could not be restored. */
		bool Restore(const TSharedRef<FTabManager::FStack>& Stack)
		{
			const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("SlateDockingTestHelpers_Layout"))
				->AddArea(FTabManager::NewPrimaryArea()->Split(Stack));
			RestoredContent = TabManager->RestoreFrom(Layout, TSharedPtr<SWindow>());
			return RestoredContent.IsValid();
		}

		TSharedPtr<SDockTab> FindTab(const FName TabId) const
		{
			return TabManager->FindExistingLiveTab(FTabId(TabId));
		}

		TSharedRef<SDockTab> OwnerTab;
		TSharedRef<FTabManager> TabManager;
		TMap<FName, TSharedRef<SWidget>> TabContents;
		TSharedPtr<SWidget> RestoredContent;
		TSharedPtr<SDockTab> PreviousActiveTab;
	};
}
