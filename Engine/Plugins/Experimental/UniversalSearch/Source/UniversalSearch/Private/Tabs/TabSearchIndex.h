// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Delegates/IDelegateInstance.h"
#include "Templates/SharedPointer.h"

class FTabManager;
class SDockTab;
struct FTabSpawnerEntry;

namespace UE::Editor::DataStorage { class ICoreProvider; }

namespace UE::UniversalSearch::Tabs
{
	/**
	 * The tabs the Window and Tools menus of the focused editor list, as TEDS rows to search and open: its tab manager's spawners and the
	 * nomad ones, less those hidden from the menu or not allowed.
	 */
	class FTabIndex final
	{
	public:
		/** Created and destroyed with the tab table. Null outside of that. */
		static FTabIndex* Get();
		static void Startup(UE::Editor::DataStorage::ICoreProvider& Storage);
		static void Shutdown();

		explicit FTabIndex(UE::Editor::DataStorage::ICoreProvider& InStorage);
		~FTabIndex();

		/** Searches this tab manager's tabs instead of the focused editor's, until reset. For tests. */
		void SetTabManagerOverride(const TSharedPtr<FTabManager>& TabManager);

		/** The rows of the tabs that match all words of the text, best first. */
		void Search(FStringView Text, int32 MaxResults, TArray<UE::Editor::DataStorage::RowHandle>& OutRows);

		/** Whether the tab can open now, and what opening it does or why it can't. */
		bool CanOpen(UE::Editor::DataStorage::RowHandle Row, FText& OutDescription) const;
		/** Opens the tab, or brings it to the front if it's open, as the Window menu does. */
		bool Open(UE::Editor::DataStorage::RowHandle Row);

	private:
		struct FItem
		{
			TWeakPtr<FTabSpawnerEntry> Spawner;
			/** Path and label, lowercase, for matching. */
			FString SearchText;
			FString LowerLabel;
		};

		TSharedPtr<FTabManager> FindTabManager() const;
		void OnTabForegrounded(TSharedPtr<SDockTab> NewForegroundTab, TSharedPtr<SDockTab> BackgroundedTab);
		/** Rebuilds the rows if the tab manager or its spawners changed. */
		void Update();
		void RemoveRows();

		UE::Editor::DataStorage::ICoreProvider& Storage;
		TWeakPtr<FTabManager> TabManagerOverride;
		TWeakPtr<FTabManager> IndexedTabManager;
		TArray<TWeakPtr<FTabSpawnerEntry>> IndexedSpawners;
		/** The labels of IndexedSpawners, as a spawner's name can change while it stays registered. */
		TArray<FString> IndexedLabels;
		/** The last major tab brought to the front, as the global tab manager doesn't make major tabs active. */
		TWeakPtr<SDockTab> ForegroundMajorTab;
		double ForegroundMajorTabTime = 0.0;
		FDelegateHandle ForegroundHandle;
		TMap<UE::Editor::DataStorage::RowHandle, FItem> Items;
	};
} // namespace UE::UniversalSearch::Tabs
