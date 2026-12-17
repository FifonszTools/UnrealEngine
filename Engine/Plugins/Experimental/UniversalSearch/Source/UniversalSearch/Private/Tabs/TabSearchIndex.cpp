// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tabs/TabSearchIndex.h"

#include "Algo/AllOf.h"
#include "Algo/Transform.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "Tabs/TabSearchColumns.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"

#define LOCTEXT_NAMESPACE "UniversalSearchTabs"

namespace UE::UniversalSearch::Tabs
{
	using namespace UE::Editor::DataStorage;

	namespace Private
	{
		static TUniquePtr<FTabIndex> Instance;

		static FText GetLabel(const FTabSpawnerEntry& Spawner)
		{
			return Spawner.GetDisplayName().IsEmpty() ? FText::FromName(Spawner.GetTabType()) : Spawner.GetDisplayName();
		}

		/** The groups above the spawner, from the menu's root (not included) down, and the root. */
		static TArray<TSharedRef<FWorkspaceItem>> GetGroups(const FTabSpawnerEntry& Spawner, TSharedPtr<FWorkspaceItem>& OutRoot)
		{
			TArray<TSharedRef<FWorkspaceItem>> Groups;
			for (TSharedPtr<FWorkspaceItem> Group = Spawner.GetParent(); Group; Group = Group->GetParent())
			{
				if (Group->GetParent())
				{
					Groups.Insert(Group.ToSharedRef(), 0);
				}
				else
				{
					OutRoot = Group;
				}
			}
			return Groups;
		}

		/** The menu and its submenus that lead to the spawner, e.g. "Tools > Debug". */
		static FText GetPath(TConstArrayView<TSharedRef<FWorkspaceItem>> Groups, const TSharedPtr<FWorkspaceItem>& Root)
		{
			FText Path = Root && Root == WorkspaceMenu::GetMenuStructure().GetToolsStructureRoot()
				? LOCTEXT("ToolsMenu", "Tools")
				: LOCTEXT("WindowMenu", "Window");
			// The menus show groups at even depths as sections and odd ones as submenus.
			for (int32 Depth = 1; Depth < Groups.Num(); Depth += 2)
			{
				Path = FText::Format(LOCTEXT("TabPath", "{0} > {1}"), Path, Groups[Depth]->GetDisplayName());
			}
			return Path;
		}

		/** The major tab in front in the window, found through its widgets, as the global tab manager doesn't list them. */
		static TSharedPtr<SDockTab> FindForegroundMajorTab(const TSharedRef<SWidget>& Widget)
		{
			if (Widget->GetType() == TEXT("SDockTab"))
			{
				const TSharedRef<SDockTab> Tab = StaticCastSharedRef<SDockTab>(Widget);
				return Tab->GetVisualTabRole() == ETabRole::MajorTab && Tab->IsForeground() ? Tab.ToSharedPtr() : nullptr;
			}
			FChildren* Children = Widget->GetChildren();
			for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
			{
				if (TSharedPtr<SDockTab> Tab = FindForegroundMajorTab(Children->GetChildAt(Index)))
				{
					return Tab;
				}
			}
			return nullptr;
		}

		static bool IsSameSpawners(TConstArrayView<TWeakPtr<FTabSpawnerEntry>> Lhs, TConstArrayView<TWeakPtr<FTabSpawnerEntry>> Rhs)
		{
			if (Lhs.Num() != Rhs.Num())
			{
				return false;
			}
			for (int32 Index = 0; Index < Lhs.Num(); ++Index)
			{
				if (Lhs[Index].Pin() != Rhs[Index].Pin())
				{
					return false;
				}
			}
			return true;
		}
	}

	FTabIndex* FTabIndex::Get()
	{
		return Private::Instance.Get();
	}

	void FTabIndex::Startup(ICoreProvider& Storage)
	{
		Private::Instance = MakeUnique<FTabIndex>(Storage);
	}

	void FTabIndex::Shutdown()
	{
		Private::Instance.Reset();
	}

	FTabIndex::FTabIndex(ICoreProvider& InStorage)
		: Storage(InStorage)
	{
		ForegroundHandle = FGlobalTabmanager::Get()->OnTabForegrounded_Subscribe(
			FOnActiveTabChanged::FDelegate::CreateRaw(this, &FTabIndex::OnTabForegrounded));
	}

	FTabIndex::~FTabIndex()
	{
		FGlobalTabmanager::Get()->OnTabForegrounded_Unsubscribe(ForegroundHandle);
		RemoveRows();
	}

	void FTabIndex::OnTabForegrounded(TSharedPtr<SDockTab> NewForegroundTab, TSharedPtr<SDockTab>)
	{
		if (NewForegroundTab && NewForegroundTab->GetVisualTabRole() == ETabRole::MajorTab && FSlateApplication::IsInitialized())
		{
			ForegroundMajorTab = NewForegroundTab;
			ForegroundMajorTabTime = FSlateApplication::Get().GetCurrentTime();
		}
	}

	void FTabIndex::SetTabManagerOverride(const TSharedPtr<FTabManager>& TabManager)
	{
		TabManagerOverride = TabManager;
	}

	TSharedPtr<FTabManager> FTabIndex::FindTabManager() const
	{
		if (const TSharedPtr<FTabManager> Override = TabManagerOverride.Pin())
		{
			return Override;
		}
		// The tab manager of the editor in the active window that the last focused tab is in, as the Window menu of that editor uses.
		// Major tabs are never active, so an editor brought to the front since, whose tabs weren't focused yet, wins.
		const TSharedRef<FGlobalTabmanager> Global = FGlobalTabmanager::Get();
		const TSharedPtr<SWindow> Window = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetActiveTopLevelRegularWindow() : nullptr;
		const auto IsInWindow = [&Window](const TSharedPtr<SDockTab>& Tab) { return Tab && (!Window || Tab->GetParentWindow() == Window); };
		const TSharedPtr<SDockTab> Foreground = ForegroundMajorTab.Pin();
		TSharedPtr<SDockTab> ActiveTab = Global->GetActiveTab();
		const bool bActiveInWindow = IsInWindow(ActiveTab);
		if (Foreground && Foreground->IsForeground() && IsInWindow(Foreground)
			&& (!bActiveInWindow || ActiveTab->GetLastActivationTime() < ForegroundMajorTabTime))
		{
			ActiveTab = Foreground;
		}
		else if (!bActiveInWindow && Window)
		{
			// A window activated without a tab focused or brought to the front in it.
			if (const TSharedPtr<SDockTab> WindowMajorTab = Private::FindForegroundMajorTab(Window.ToSharedRef()))
			{
				ActiveTab = WindowMajorTab;
			}
		}
		TSharedPtr<FTabManager> TabManager = ActiveTab ? ActiveTab->GetTabManagerPtr() : nullptr;
		if (ActiveTab && TabManager == Global)
		{
			// A major tab: the tab manager of the tabs inside it.
			if (const TSharedPtr<FTabManager> Inner = Global->GetTabManagerForMajorTab(ActiveTab))
			{
				TabManager = Inner;
			}
		}
		return TabManager ? TabManager : StaticCastSharedRef<FTabManager>(Global);
	}

	void FTabIndex::RemoveRows()
	{
		for (const TPair<RowHandle, FItem>& Item : Items)
		{
			Storage.RemoveRow(Item.Key);
		}
		Items.Reset();
		IndexedSpawners.Reset();
		IndexedLabels.Reset();
	}

	void FTabIndex::Update()
	{
		const TSharedPtr<FTabManager> TabManager = FindTabManager();
		// The spawners the Window and Tools menus list: allowed and auto-generated.
		TArray<TWeakPtr<FTabSpawnerEntry>> Spawners = TabManager->CollectSpawners();
		Spawners.RemoveAll([](const TWeakPtr<FTabSpawnerEntry>& Spawner)
			{
				const TSharedPtr<FTabSpawnerEntry> Pinned = Spawner.Pin();
				return !Pinned || Pinned->IsHidden();
			});
		TArray<FString> Labels;
		Algo::Transform(Spawners, Labels, [](const TWeakPtr<FTabSpawnerEntry>& Spawner) { return Private::GetLabel(*Spawner.Pin()).ToString(); });
		if (IndexedTabManager.Pin() == TabManager && Private::IsSameSpawners(Spawners, IndexedSpawners) && Labels == IndexedLabels)
		{
			return;
		}

		RemoveRows();
		IndexedTabManager = TabManager;
		IndexedSpawners = Spawners;
		IndexedLabels = MoveTemp(Labels);
		const TableHandle Table = Storage.FindTable(TabTableName);
		if (Table == InvalidTableHandle)
		{
			return;
		}
		for (const TWeakPtr<FTabSpawnerEntry>& WeakSpawner : Spawners)
		{
			const TSharedPtr<FTabSpawnerEntry> Spawner = WeakSpawner.Pin();
			const FText Label = Private::GetLabel(*Spawner);
			TSharedPtr<FWorkspaceItem> Root;
			const TArray<TSharedRef<FWorkspaceItem>> Groups = Private::GetGroups(*Spawner, Root);
			const FText Path = Private::GetPath(Groups, Root);
			const RowHandle Row = Storage.AddRow(Table, [this, &Spawner, &Label, &Path](RowHandle Row)
				{
					Storage.AddColumn(Row, FUniversalSearchTabColumn{ .Label = Label, .Path = Path, .ToolTip = Spawner->GetTooltipText(), .Icon = Spawner->GetIcon() });
				});
			FItem& Item = Items.Add(Row, FItem{ .Spawner = Spawner });
			Item.LowerLabel = Label.ToString().ToLower();
			// The section names too, as the menus show them.
			Item.SearchText = Path.ToString();
			for (const TSharedRef<FWorkspaceItem>& Group : Groups)
			{
				Item.SearchText += TEXT(" ") + Group->GetDisplayName().ToString();
			}
			Item.SearchText = (Item.SearchText + TEXT(" ") + Item.LowerLabel).ToLower();
		}
	}

	void FTabIndex::Search(FStringView Text, int32 MaxResults, TArray<RowHandle>& OutRows)
	{
		Update();

		TArray<FString> Words;
		FString(Text).ToLower().ParseIntoArrayWS(Words);
		if (Words.IsEmpty())
		{
			return;
		}

		struct FMatch
		{
			RowHandle Row;
			int32 Rank;
			int32 LabelLength;
		};
		TArray<FMatch> Matches;
		for (const TPair<RowHandle, FItem>& Item : Items)
		{
			if (Algo::AllOf(Words, [&Item](const FString& Word) { return Item.Value.SearchText.Contains(Word); }))
			{
				// Labels that start with the text first, then labels that hold it, then tabs found by their group.
				const FString& Label = Item.Value.LowerLabel;
				const int32 Rank = Label.StartsWith(Words[0]) ? 0 : (Label.Contains(Words[0]) ? 1 : 2);
				Matches.Add(FMatch{ Item.Key, Rank, Label.Len() });
			}
		}
		Matches.Sort([](const FMatch& Lhs, const FMatch& Rhs)
			{
				return Lhs.Rank != Rhs.Rank ? Lhs.Rank < Rhs.Rank : Lhs.LabelLength < Rhs.LabelLength;
			});
		for (int32 Index = 0; Index < Matches.Num() && Index < MaxResults; ++Index)
		{
			OutRows.Add(Matches[Index].Row);
		}
	}

	bool FTabIndex::CanOpen(RowHandle Row, FText& OutDescription) const
	{
		const FItem* Item = Items.Find(Row);
		const TSharedPtr<FTabSpawnerEntry> Spawner = Item ? Item->Spawner.Pin() : nullptr;
		const TSharedPtr<FTabManager> TabManager = IndexedTabManager.Pin();
		// Still in the menus: the spawner can outlive its registration, and a tab can be disallowed since the search.
		if (!Spawner || !TabManager || !TabManager->CollectSpawners().ContainsByPredicate(
			[&Spawner](const TWeakPtr<FTabSpawnerEntry>& Entry) { return Entry.Pin() == Spawner; }))
		{
			OutDescription = LOCTEXT("TabGone", "The panel is no longer available.");
			return false;
		}
		if (!TabManager->GetUIActionForTabSpawnerMenuEntry(Spawner).CanExecute())
		{
			OutDescription = LOCTEXT("CantOpenNow", "The panel can't be opened right now.");
			return false;
		}
		// A nomad tab can be open in a window of the global tab manager, where the menu action brings it to the front.
		const FTabId TabId(Spawner->GetTabType());
		OutDescription = TabManager->FindExistingLiveTab(TabId) || FGlobalTabmanager::Get()->FindExistingLiveTab(TabId)
			? LOCTEXT("ShowTab", "Show the panel.")
			: LOCTEXT("OpenTab", "Open the panel.");
		return true;
	}

	bool FTabIndex::Open(RowHandle Row)
	{
		FText Description;
		if (!CanOpen(Row, Description))
		{
			return false;
		}
		IndexedTabManager.Pin()->GetUIActionForTabSpawnerMenuEntry(Items[Row].Spawner.Pin()).Execute();
		return true;
	}
} // namespace UE::UniversalSearch::Tabs

#undef LOCTEXT_NAMESPACE
