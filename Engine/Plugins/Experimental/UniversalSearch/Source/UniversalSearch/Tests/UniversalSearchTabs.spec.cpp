// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "DataStorage/Features.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Docking/WorkspaceItem.h"
#include "Misc/NamePermissionList.h"
#include "Tabs/TabSearchColumns.h"
#include "Tabs/TabSearchIndex.h"
#include "UI/ResultActions.h"
#include "Widgets/Docking/SDockTab.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"

namespace UE::UniversalSearch::Tests
{
	using namespace UE::Editor::DataStorage;

	BEGIN_DEFINE_SPEC(FUniversalSearchTabsSpec,
		"VEI.UniversalSearch.Tabs",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		static inline const FName FrobnicateTab = TEXT("UniversalSearchTest.Frobnicate");
		static inline const FName HiddenTab = TEXT("UniversalSearchTest.Hidden");
		static inline const FName DisallowedTab = TEXT("UniversalSearchTest.Disallowed");
		static inline const FName UnlistedTab = TEXT("UniversalSearchTest.Unlisted");
		static inline const FName LateTab = TEXT("UniversalSearchTest.Late");
		static inline const FName PermissionOwner = TEXT("UniversalSearchTabsSpec");

		ICoreProvider* Storage = nullptr;
		Tabs::FTabIndex* Index = nullptr;
		/** The tab manager of an editor, as a major tab has. */
		TSharedPtr<FTabManager> TabManager;
		TWeakPtr<SDockTab> SpawnedTab;
		int32 SpawnCount = 0;
		bool bCanSpawn = true;

		TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs&)
		{
			++SpawnCount;
			const TSharedRef<SDockTab> Tab = SNew(SDockTab);
			SpawnedTab = Tab;
			return Tab;
		}

		void RegisterTab(FName TabId, const FText& Label, const TSharedPtr<FWorkspaceItem>& Group, FTabSpawnerEntry** OutEntry = nullptr)
		{
			FTabSpawnerEntry& Entry = TabManager->RegisterTabSpawner(TabId, FOnSpawnTab::CreateRaw(this, &FUniversalSearchTabsSpec::SpawnTab),
				FCanSpawnTab::CreateLambda([this](const FSpawnTabArgs&) { return bCanSpawn; }))
				.SetDisplayName(Label)
				.SetIcon(FSlateIcon(FName(TEXT("CoreStyle")), TEXT("Icons.Layout")));
			if (Group)
			{
				Entry.SetGroup(Group.ToSharedRef());
			}
			if (OutEntry)
			{
				*OutEntry = &Entry;
			}
		}

		TArray<RowHandle> Search(const TCHAR* Text)
		{
			TArray<RowHandle> Rows;
			Index->Search(Text, 30, Rows);
			return Rows;
		}

		bool IsReady() const
		{
			return Storage && Index && TabManager;
		}

	END_DEFINE_SPEC(FUniversalSearchTabsSpec)

	void FUniversalSearchTabsSpec::Define()
	{
		BeforeEach([this]()
			{
				SpawnCount = 0;
				bCanSpawn = true;
				Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				Index = Tabs::FTabIndex::Get();
				if (!TestNotNull("Data storage", Storage) || !TestNotNull("Tab index", Index))
				{
					return;
				}

				TabManager = FGlobalTabmanager::Get()->NewTabManager(SNew(SDockTab).TabRole(ETabRole::MajorTab));
				const TSharedRef<FWorkspaceItem> Group = TabManager->AddLocalWorkspaceMenuCategory(INVTEXT("Test Tools"));
				RegisterTab(FrobnicateTab, INVTEXT("Frobnicate Widgets"), Group);

				FTabSpawnerEntry* Hidden = nullptr;
				RegisterTab(HiddenTab, INVTEXT("Hidden Gadgets"), Group, &Hidden);
				Hidden->SetMenuType(ETabSpawnerMenuType::Hidden);

				FTabSpawnerEntry* Unlisted = nullptr;
				RegisterTab(UnlistedTab, INVTEXT("Unlisted Doohickeys"), Group, &Unlisted);
				Unlisted->SetAutoGenerateMenuEntry(false);

				RegisterTab(DisallowedTab, INVTEXT("Disallowed Gizmos"), Group);
				TabManager->GetTabPermissionList()->AddDenyListItem(PermissionOwner, DisallowedTab);

				Index->SetTabManagerOverride(TabManager);
			});

		AfterEach([this]()
			{
				if (const TSharedPtr<SDockTab> Tab = SpawnedTab.Pin())
				{
					Tab->RequestCloseTab();
				}
				SpawnedTab.Reset();
				if (Index)
				{
					Index->SetTabManagerOverride(nullptr);
				}
				if (TabManager)
				{
					TabManager->GetTabPermissionList()->UnregisterOwner(PermissionOwner);
					for (FName TabId : { FrobnicateTab, HiddenTab, UnlistedTab, DisallowedTab, LateTab })
					{
						TabManager->UnregisterTabSpawner(TabId);
					}
				}
				TabManager.Reset();
			});

		It("Finds a tab by its label, with its Window menu group and icon", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const TArray<RowHandle> Rows = Search(TEXT("frobnicate"));
				if (TestEqual("Results", Rows.Num(), 1))
				{
					const FUniversalSearchTabColumn* Tab = Storage->GetColumn<FUniversalSearchTabColumn>(Rows[0]);
					if (TestNotNull("Tab", Tab))
					{
						TestEqual("Label", Tab->Label.ToString(), TEXT("Frobnicate Widgets"));
						TestEqual("Path, without the menu section", Tab->Path.ToString(), TEXT("Window"));
						TestTrue("Icon", Tab->Icon.GetStyleSetName() == TEXT("CoreStyle") && Tab->Icon.GetStyleName() == TEXT("Icons.Layout"));
					}
				}
			});

		It("Shows a Tools menu tab's path as the menu and its submenus", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				// Instrumentation (a section) > Debug (a submenu) > Debug (a section).
				const TSharedRef<FWorkspaceItem> Group = WorkspaceMenu::GetMenuStructure().GetDeveloperToolsDebugCategory();
				FTabSpawnerEntry* Late = nullptr;
				RegisterTab(LateTab, INVTEXT("Late Arrivals"), Group, &Late);
				const TArray<RowHandle> Rows = Search(TEXT("instrumentation late"));
				Group->RemoveItem(Late->AsShared());
				if (TestEqual("Found by its section", Rows.Num(), 1))
				{
					const FUniversalSearchTabColumn* Tab = Storage->GetColumn<FUniversalSearchTabColumn>(Rows[0]);
					TestTrue("Path", Tab && Tab->Path.ToString() == TEXT("Tools > Debug"));
				}
			});

		It("Finds a tab by its group and label together", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				TestEqual("Results", Search(TEXT("test frob")).Num(), 1);
				TestEqual("No results for words that aren't there", Search(TEXT("test frobz")).Num(), 0);
			});

		It("Leaves out tabs the Window menu doesn't list", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				TestEqual("Hidden", Search(TEXT("hidden gadgets")).Num(), 0);
				TestEqual("Not auto-generated", Search(TEXT("unlisted doohickeys")).Num(), 0);
				TestEqual("Not allowed", Search(TEXT("disallowed gizmos")).Num(), 0);
			});

		It("Finds a tab registered after the last search", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				TestEqual("Before", Search(TEXT("late arrivals")).Num(), 0);
				RegisterTab(LateTab, INVTEXT("Late Arrivals"), nullptr);
				TestEqual("After", Search(TEXT("late arrivals")).Num(), 1);
			});

		It("Finds a tab by its new label after it changes", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				FTabSpawnerEntry* Late = nullptr;
				RegisterTab(LateTab, INVTEXT("Late Arrivals"), nullptr, &Late);
				TestEqual("Before", Search(TEXT("late arrivals")).Num(), 1);
				Late->SetDisplayName(INVTEXT("Renamed Arrivals"));
				TestEqual("The new label", Search(TEXT("renamed arrivals")).Num(), 1);
				TestEqual("Not the old one", Search(TEXT("late arrivals")).Num(), 0);
			});

		It("Opens a tab with the default action", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const TArray<RowHandle> Rows = Search(TEXT("frobnicate"));
				if (!TestEqual("Results", Rows.Num(), 1))
				{
					return;
				}
				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Rows[0]);
				if (TestTrue("Has actions", !Entries.IsEmpty()))
				{
					TestTrue("Open is the default", Entries[0].bIsDefault);
					TestTrue("Open can run", Entries[0].bCanRun);
					TestTrue("Opened", UI::ResultActions::Run(*Storage, Entries[0].Action, Rows[0]));
					TestEqual("Tab spawned", SpawnCount, 1);
				}
			});

		It("Doesn't open a tab unregistered since the search", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const TArray<RowHandle> Rows = Search(TEXT("frobnicate"));
				if (!TestEqual("Results", Rows.Num(), 1))
				{
					return;
				}
				// Another owner keeps the spawner alive after it's unregistered.
				TSharedPtr<FTabSpawnerEntry> Spawner;
				for (const TWeakPtr<FTabSpawnerEntry>& Entry : TabManager->CollectSpawners())
				{
					if (const TSharedPtr<FTabSpawnerEntry> Pinned = Entry.Pin(); Pinned && Pinned->GetTabType() == FrobnicateTab)
					{
						Spawner = Pinned;
					}
				}
				if (!TestNotNull("Spawner", Spawner.Get()))
				{
					return;
				}
				TabManager->UnregisterTabSpawner(FrobnicateTab);
				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Rows[0]);
				if (TestTrue("Has actions", !Entries.IsEmpty()))
				{
					TestFalse("Open can't run", Entries[0].bCanRun);
					TestFalse("Didn't open", UI::ResultActions::Run(*Storage, Entries[0].Action, Rows[0]));
				}
			});

		It("Doesn't open a tab disallowed since the search", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const TArray<RowHandle> Rows = Search(TEXT("frobnicate"));
				if (!TestEqual("Results", Rows.Num(), 1))
				{
					return;
				}
				TabManager->GetTabPermissionList()->AddDenyListItem(PermissionOwner, FrobnicateTab);
				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Rows[0]);
				if (TestTrue("Has actions", !Entries.IsEmpty()))
				{
					TestFalse("Open can't run", Entries[0].bCanRun);
					TestFalse("Didn't open", UI::ResultActions::Run(*Storage, Entries[0].Action, Rows[0]));
					TestEqual("No tab spawned", SpawnCount, 0);
				}
			});

		It("Doesn't open a tab that can't open now", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const TArray<RowHandle> Rows = Search(TEXT("frobnicate"));
				if (!TestEqual("Results", Rows.Num(), 1))
				{
					return;
				}
				bCanSpawn = false;
				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Rows[0]);
				if (TestTrue("Has actions", !Entries.IsEmpty()))
				{
					TestFalse("Open can't run", Entries[0].bCanRun);
					TestFalse("Didn't open", UI::ResultActions::Run(*Storage, Entries[0].Action, Rows[0]));
					TestEqual("No tab spawned", SpawnCount, 0);
				}
			});
	}
} // namespace UE::UniversalSearch::Tests


#endif // WITH_AUTOMATION_TESTS
