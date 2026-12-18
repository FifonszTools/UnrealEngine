// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ActorFactories/ActorFactoryBasicShape.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Framework/Docking/TabManager.h"
#include "IPlacementModeModule.h"
#include "LevelEditor.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#include "ToolMenus.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::Placement
{
	static const FName AddQuickMenuName(TEXT("LevelEditor.LevelEditorToolBar.AddQuickMenu"));
	static const FName CreateSectionName(TEXT("PMQCreateMenu"));
	static const FName BrowserSectionName(TEXT("PlacementBrowserMenuSection"));
	static const FName OpenPlaceActorsName(TEXT("OpenPlaceActors"));
	static const FName EntitiesCategory(TEXT("Entities"));

	static TArray<FName> GetEntryNames(const FToolMenuSection* Section)
	{
		TArray<FName> Names;
		if (Section)
		{
			for (const FToolMenuEntry& Entry : Section->Blocks)
			{
				Names.Add(Entry.Name);
			}
		}
		return Names;
	}

	static FString JoinNames(const TArray<FName>& Names)
	{
		return FString::JoinBy(Names, TEXT(", "), [](const FName& Name) { return Name.ToString(); });
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesPlacementSpec, "Editor.FeatureRules.Placement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UToolMenu* GenerateAddQuickMenu()
	{
		using namespace UE::EditorFeatureRulesTests::Placement;
		UToolMenus* ToolMenus = UToolMenus::Get();
		if (!TestNotNull(TEXT("ToolMenus"), ToolMenus) || !TestTrue(TEXT("+Add menu is registered"), ToolMenus->IsMenuRegistered(AddQuickMenuName)))
		{
			return nullptr;
		}
		FToolMenuContext MenuContext;
		UToolMenu* Menu = ToolMenus->GenerateMenu(AddQuickMenuName, MenuContext);
		TestNotNull(TEXT("+Add menu generated"), Menu);
		return Menu;
	}

	TArray<FName> GetSubMenuEntryNames(const FToolMenuEntry& SubMenuEntry)
	{
		UToolMenu* SubMenu = NewObject<UToolMenu>();
		SubMenuEntry.SubMenuData.ConstructMenu.NewToolMenu.ExecuteIfBound(SubMenu);
		return UE::EditorFeatureRulesTests::Placement::GetEntryNames(SubMenu->FindSection(SubMenuEntry.Name));
	}
END_DEFINE_SPEC(FFeatureRulesPlacementSpec)

void FFeatureRulesPlacementSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::Placement;

	It(TEXT("registers its owner entries only without actor authoring"), [this]()
	{
		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring);
		const TArray<FString> Entries = GetFeatureRules().FindOwnedEntries();
		TestEqual(TEXT("Category deny is owned"), Entries.Contains(TEXT("PlacementRules: PlacementMode CategoryPermissionList")), bRuled);
		TestEqual(TEXT("Item restriction is owned"), Entries.Contains(TEXT("PlacementRules: PlacementMode PlaceableItemRestriction")), bRuled);

		const UEditorFeatureRuleSet& Settings = FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::ActorAuthoring);
		TestTrue(TEXT("Rule data denies the Lights category"), Settings.DeniedPlacementCategories.Contains(FName(TEXT("Lights"))));
		TestFalse(TEXT("Rule data keeps the Entities category"), Settings.DeniedPlacementCategories.Contains(EntitiesCategory));
		TestFalse(TEXT("Rule data has a placement factory allow list"), Settings.PlacementFactoryAllowList.IsEmpty());
	});

	It(TEXT("hides every actor placement category without actor authoring and keeps Entities in the panel data"), [this]()
	{
		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring);
		IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
		TArray<FPlacementCategoryInfo> SortedCategories;
		PlacementModeModule.GetSortedCategories(SortedCategories);
		TArray<FName> CategoryIds;
		for (const FPlacementCategoryInfo& Info : SortedCategories)
		{
			CategoryIds.Add(Info.UniqueHandle);
		}
		AddInfo(FString::Printf(TEXT("Shown placement categories: %s"), *JoinNames(CategoryIds)));
		const auto HasItem = [&PlacementModeModule](FName Category, const TCHAR* NativeName)
		{
			TArray<TSharedPtr<FPlaceableItem>> Items;
			PlacementModeModule.GetItemsForCategory(Category, Items);
			return NativeName ? Items.ContainsByPredicate([NativeName](const TSharedPtr<FPlaceableItem>& Item) { return Item->NativeName == NativeName; }) : !Items.IsEmpty();
		};

		for (const FName Denied : FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::ActorAuthoring).DeniedPlacementCategories)
		{
			if (PlacementModeModule.GetRegisteredPlacementCategory(Denied))
			{
				TestRuled(*this, FString::Printf(TEXT("Category %s shown"), *Denied.ToString()), bRuled, CategoryIds.Contains(Denied));
			}
		}
		TestRuled(*this, TEXT("Category permission list passes Lights"), bRuled, PlacementModeModule.GetCategoryPermissionList()->PassesFilter(FBuiltInPlacementCategories::Lights()));
		TestTrue(TEXT("Category permission list passes Entities"), PlacementModeModule.GetCategoryPermissionList()->PassesFilter(EntitiesCategory));
		TestRuled(*this, TEXT("Basic actor items pass the system filters"), bRuled, HasItem(FBuiltInPlacementCategories::Basic(), nullptr));
		if (HasEntityPlugins())
		{
			TestTrue(TEXT("Entities category is shown"), CategoryIds.Contains(EntitiesCategory));
			TestTrue(TEXT("Entities has the entity item"), HasItem(EntitiesCategory, TEXT("entity")));
			TestTrue(TEXT("Entities has the CubeEntity item"), HasItem(EntitiesCategory, TEXT("CubeEntity")));
		}
	});

	// Same +Add assertions as Editor.SceneGraph.Entity (SceneGraphEditorWorkflows.cpp), which is NonNullRHI.
	It(TEXT("+Add keeps Entities with entity and drops the actor categories without actor authoring"), [this]()
	{
		const bool bRuled = IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring);
		UToolMenu* AddQuickMenu = GenerateAddQuickMenu();
		FToolMenuSection* CreateSection = AddQuickMenu ? AddQuickMenu->FindSection(CreateSectionName) : nullptr;
		if (!TestNotNull(TEXT("PMQCreateMenu section"), CreateSection))
		{
			return;
		}
		const TArray<FName> CreateEntries = GetEntryNames(CreateSection);
		AddInfo(FString::Printf(TEXT("PMQCreateMenu entries: %s"), *JoinNames(CreateEntries)));

		for (const FName Category : { FBuiltInPlacementCategories::Basic(), FBuiltInPlacementCategories::Lights(), FBuiltInPlacementCategories::Shapes(), FBuiltInPlacementCategories::Visual(), FBuiltInPlacementCategories::Volumes(), FBuiltInPlacementCategories::AllClasses() })
		{
			TestRuled(*this, FString::Printf(TEXT("+Add has %s"), *Category.ToString()), bRuled, CreateEntries.Contains(Category));
		}
		FToolMenuEntry* BasicEntry = CreateSection->FindEntry(FBuiltInPlacementCategories::Basic());
		TestRuled(*this, TEXT("Basic is the first +Add category and lists the point light"), bRuled,
			BasicEntry && CreateEntries.IndexOfByKey(FBuiltInPlacementCategories::Basic()) == 0 && GetSubMenuEntryNames(*BasicEntry).Contains(FName(TEXT("PointLight"))));
		if (bRuled)
		{
			for (const FName Denied : FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::ActorAuthoring).DeniedPlacementCategories)
			{
				TestFalse(FString::Printf(TEXT("+Add has denied category %s"), *Denied.ToString()), CreateEntries.Contains(Denied));
			}
		}

		if (HasEntityPlugins())
		{
			FToolMenuEntry* EntitiesEntry = CreateSection->FindEntry(EntitiesCategory);
			TestTrue(TEXT("+Add Entities submenu has entity"), EntitiesEntry && EntitiesEntry->IsSubMenu() && GetSubMenuEntryNames(*EntitiesEntry).Contains(FName(TEXT("entity"))));
		}
	});

	It(TEXT("+Add offers Open Place Actors only while the PlacementBrowser tab is allowed"), [this]()
	{
		const FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
		const TSharedPtr<FTabManager> TabManager = LevelEditorModule ? LevelEditorModule->GetLevelEditorTabManager() : nullptr;
		if (!TabManager.IsValid())
		{
			AddWarning(TEXT("No level editor tab manager; Open Place Actors visibility not checked"));
			return;
		}

		UToolMenu* AddQuickMenu = GenerateAddQuickMenu();
		TestEqual(TEXT("+Add has OpenPlaceActors"), AddQuickMenu && GetEntryNames(AddQuickMenu->FindSection(BrowserSectionName)).Contains(OpenPlaceActorsName),
			TabManager->GetTabPermissionList()->PassesFilter(LevelEditorTabIds::PlacementBrowser));
	});

	It(TEXT("+Add recently placed shows only items that pass the restriction"), [this]()
	{
		IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
		UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, *UActorFactoryBasicShape::BasicCube.ToString());
		const TScriptInterface<IAssetFactoryInterface> ActorFactory(GEditor ? GEditor->FindActorFactoryByClass(UActorFactoryBasicShape::StaticClass()) : nullptr);
		if (!TestNotNull(TEXT("Cube mesh"), CubeMesh) || !TestNotNull(TEXT("Actor basic shape factory"), ActorFactory.GetObject()))
		{
			return;
		}

		// AddToRecentlyPlaced writes the per-project user ini; put the saved list back afterwards.
		TArray<FString> SavedRecents;
		GConfig->GetArray(TEXT("PlacementMode"), TEXT("RecentlyPlaced"), SavedRecents, GEditorPerProjectIni);
		ON_SCOPE_EXIT
		{
			GConfig->SetArray(TEXT("PlacementMode"), TEXT("RecentlyPlaced"), SavedRecents, GEditorPerProjectIni);
		};
		PlacementModeModule.AddToRecentlyPlaced(CubeMesh, ActorFactory);

		// Recents are keyed by object path only, so use the entity item rather than the entity cube (same mesh as the actor cube).
		if (HasEntityPlugins())
		{
			TArray<TSharedPtr<FPlaceableItem>> EntityItems;
			PlacementModeModule.GetItemsForCategory(EntitiesCategory, EntityItems);
			const TSharedPtr<FPlaceableItem>* EntityItem = EntityItems.FindByPredicate([](const TSharedPtr<FPlaceableItem>& Item) { return Item->NativeName == TEXT("entity"); });
			UObject* EntityAsset = EntityItem ? (*EntityItem)->AssetData.GetAsset() : nullptr;
			if (!TestNotNull(TEXT("entity item asset"), EntityAsset))
			{
				return;
			}
			PlacementModeModule.AddToRecentlyPlaced(EntityAsset, (*EntityItem)->AssetFactory);
		}

		UToolMenu* AddQuickMenu = GenerateAddQuickMenu();
		const TArray<FName> RecentEntries = AddQuickMenu ? GetEntryNames(AddQuickMenu->FindSection(FBuiltInPlacementCategories::RecentlyPlaced())) : TArray<FName>();
		AddInfo(FString::Printf(TEXT("RecentlyPlaced entries: %s"), *JoinNames(RecentEntries)));
		TestRuled(*this, TEXT("Recents has the actor cube"), IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring), RecentEntries.Contains(FName(TEXT("Cube"))));
		if (HasEntityPlugins())
		{
			TestTrue(TEXT("Recents has the entity"), RecentEntries.Contains(FName(TEXT("entity"))));
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
