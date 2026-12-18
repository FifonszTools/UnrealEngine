// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentBrowserDataMenuContexts.h"
#include "ContentBrowserMenuContexts.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/Selection.h"
#include "Engine/StaticMeshActor.h"
#include "ILevelEditor.h"
#include "LevelEditor.h"
#include "LevelEditorContextMenu.h"
#include "LevelEditorMenuContext.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"

#if WITH_DEV_AUTOMATION_TESTS

DEFINE_LOG_CATEGORY_STATIC(LogFeatureRulesMenuDataTests, Log, All);

namespace UE::EditorFeatureRulesTests::MenuData
{
	using namespace UE::EditorFeatureRulesTests;

	static const FName ActorContextMenu(TEXT("LevelEditor.ActorContextMenu"));
	static const FName OutlinerContextMenu(TEXT("LevelEditor.LevelEditorSceneOutliner.ContextMenu"));
	static const FName EmptySelectionContextMenu(TEXT("LevelEditor.EmptySelectionContextMenu"));
	static const FName BlueprintAssetContextMenu(TEXT("ContentBrowser.AssetContextMenu.Blueprint"));
	static const FName AssetContextMenuBase(TEXT("ContentBrowser.AssetContextMenu"));
	static const FName OutlinerContextMenuBase(TEXT("SceneOutliner.DefaultContextMenuBase"));

	// Rows whose entry exists only in a context a headless run cannot build. Each name was checked in source.
	struct FConditionalRow
	{
		const TCHAR* Menu;
		const TCHAR* Name;
		const TCHAR* Why;
	};

	static const FConditionalRow ConditionalRows[] =
	{
		{ TEXT("LevelEditor.LevelEditorSceneOutliner.ContextMenu"), TEXT("OpenWorldSettings"), TEXT("world row only, needs a live outliner (WorldTreeItem.cpp)") },
		{ TEXT("LevelEditor.TedsOutliner.ContextMenu"), TEXT("OpenWorldSettings"), TEXT("world row only, needs a live TEDS outliner (TedsOutlinerContextMenuHelpers.cpp)") },
		{ TEXT("LevelEditor.LevelEditorToolBar.OpenBlueprint"), TEXT("SubLevels"), TEXT("only when the world has sub-levels (LevelEditorToolBar.cpp)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("ScriptedActorActions"), TEXT("only with an actor action utility for the selected class (BlutilityMenuExtensions.cpp)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("CorgiOpenLocationIntent"), TEXT("added by the BabyCorgi Python script (register_menu.py)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("JunoExportSelectionToLxfml"), TEXT("added by the Juno Python script (lxfml_menu.py)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("JunoExportSelectionToLxfmlPlain"), TEXT("added by the Juno Python script (lxfml_menu.py)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("BulkEditComponentsSubmenu"), TEXT("only when the property matrix is enabled (LevelEditorContextMenu.cpp)") },
		{ TEXT("LevelEditor.ActorContextMenu"), TEXT("GroupMenu"), TEXT("only when the selection holds an actor group; RegroupActors is shown otherwise (LevelEditorContextMenu.cpp BuildGroupMenu)") },
		{ TEXT("LevelEditor.MainMenu.Build"), TEXT("LevelEditorWorldPartition"), TEXT("only on World Partition maps (LevelEditorMenu.cpp WorldPartitionBuildTypes)") },
		{ TEXT("LevelEditor.MainMenu.Build"), TEXT("LevelEditorLOD"), TEXT("only on maps without World Partition (LevelEditorMenu.cpp NonWorldPartitionBuildTypes)") },
	};

	const FConditionalRow* FindConditionalRow(const FEditorFeatureMenuRule& Rule)
	{
		for (const FConditionalRow& Row : ConditionalRows)
		{
			if (Rule.Menu == Row.Menu && Rule.Name == Row.Name)
			{
				return &Row;
			}
		}
		return nullptr;
	}

	struct FGeneratedMenu
	{
		bool bRegistered = false;
		bool bGenerated = false;
		// Differs from the requested name when another owner substitutes the menu during generation.
		FName GeneratedName;
		TSet<FName> Entries;
		TSet<FName> Sections;
		// Every generated block in order as "Section/Entry", duplicates kept.
		TArray<FString> Ordered;
		TMap<FName, int32> EntryCounts;
	};

	void CollectMenu(const UToolMenu* Menu, FGeneratedMenu& Out)
	{
		if (!Menu)
		{
			return;
		}
		Out.bGenerated = true;
		Out.GeneratedName = Menu->MenuName;
		// Counted per generated menu; a menu generated in two contexts keeps the larger count.
		TMap<FName, int32> Counts;
		ON_SCOPE_EXIT
		{
			for (const TPair<FName, int32>& Pair : Counts)
			{
				int32& Count = Out.EntryCounts.FindOrAdd(Pair.Key);
				Count = FMath::Max(Count, Pair.Value);
			}
		};
		for (const FToolMenuSection& Section : Menu->Sections)
		{
			Out.Sections.Add(Section.Name);
			Out.Ordered.Add(Section.Name.ToString() + TEXT("/"));
			for (const FToolMenuEntry& Entry : Section.Blocks)
			{
				Out.Entries.Add(Entry.Name);
				Out.Ordered.Add(Section.Name.ToString() + TEXT("/") + Entry.Name.ToString());
				if (!Entry.Name.IsNone())
				{
					++Counts.FindOrAdd(Entry.Name);
				}
			}
		}
	}

	FString JoinNames(const TSet<FName>& Names)
	{
		TArray<FString> Strings;
		for (const FName Name : Names)
		{
			Strings.Add(Name.ToString());
		}
		Strings.Sort();
		return FString::Join(Strings, TEXT(", "));
	}

	FString RuleString(const FEditorFeatureMenuRule& Rule)
	{
		return FString::Printf(TEXT("(%s, %s)"), *Rule.Menu.ToString(), *Rule.Name.ToString());
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesMenuDataSpec, "Editor.FeatureRules.MenuData", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	using FGeneratedMenu = UE::EditorFeatureRulesTests::MenuData::FGeneratedMenu;

	TArray<TWeakObjectPtr<AActor>> SpawnedActors;

	AActor* SpawnActor()
	{
		UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (!World)
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;
		AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Params);
		SpawnedActors.Add(Actor);
		return Actor;
	}

	void Select(std::initializer_list<AActor*> Actors)
	{
		GEditor->SelectNone(false, true, false);
		for (AActor* Actor : Actors)
		{
			GEditor->SelectActor(Actor, true, true, true);
		}
		GEditor->NoteSelectionChange();
	}

	UToolMenu* GenerateLevelEditorContextMenu(const TSharedPtr<ILevelEditor>& LevelEditor, ELevelEditorMenuContext ContextType, FName MenuName = NAME_None)
	{
		FToolMenuContext Context;
		const FName ContextMenuName = FLevelEditorContextMenu::InitMenuContext(Context, LevelEditor, ContextType);
		return UToolMenus::Get()->GenerateMenu(MenuName.IsNone() ? ContextMenuName : MenuName, Context);
	}

	// Builds every menu the rows name, with the context the editor would give it.
	FGeneratedMenu Generate(const FName MenuName, const TSharedPtr<ILevelEditor>& LevelEditor, AActor* Parent, AActor* Child)
	{
		using namespace UE::EditorFeatureRulesTests::MenuData;

		UToolMenus* ToolMenus = UToolMenus::Get();
		FGeneratedMenu Out;
		if (MenuName == ActorContextMenu)
		{
			// The parent has an attached child, so the select-children entries are added.
			Select({ Parent });
			CollectMenu(GenerateLevelEditorContextMenu(LevelEditor, ELevelEditorMenuContext::Viewport), Out);
			CollectMenu(GenerateLevelEditorContextMenu(LevelEditor, ELevelEditorMenuContext::MainMenu), Out);
		}
		else if (MenuName == OutlinerContextMenu)
		{
			// The base menu is registered when the first actor outliner is built, which a headless run never does.
			const bool bAddBase = !ToolMenus->IsMenuRegistered(OutlinerContextMenuBase);
			if (bAddBase)
			{
				// The level editor sections insert before MainSection.
				ToolMenus->RegisterMenu(OutlinerContextMenuBase)->AddSection(TEXT("MainSection"));
			}
			Select({ Parent });
			CollectMenu(GenerateLevelEditorContextMenu(LevelEditor, ELevelEditorMenuContext::SceneOutliner, OutlinerContextMenu), Out);
			if (bAddBase)
			{
				ToolMenus->RemoveMenu(OutlinerContextMenuBase);
			}
		}
		else if (MenuName == EmptySelectionContextMenu)
		{
			Select({});
			CollectMenu(GenerateLevelEditorContextMenu(LevelEditor, ELevelEditorMenuContext::Viewport), Out);
		}
		else if (MenuName == BlueprintAssetContextMenu)
		{
			// The Content Browser registers this menu on the first right-click of a Blueprint.
			if (!ToolMenus->IsMenuRegistered(MenuName))
			{
				ToolMenus->RegisterMenu(MenuName, ToolMenus->IsMenuRegistered(AssetContextMenuBase) ? AssetContextMenuBase : NAME_None);
			}
			UContentBrowserAssetContextMenuContext* AssetContext = NewObject<UContentBrowserAssetContextMenuContext>();
			AssetContext->SelectedAssets.Add(FAssetData(TEXT("/Game/UE6MenuDataTest/BP_Test"), TEXT("/Game/UE6MenuDataTest/BP_Test.BP_Test"), UBlueprint::StaticClass()->GetClassPathName()));
			FToolMenuContext Context(AssetContext);
			Context.AddObject(NewObject<UContentBrowserDataMenuContext_FileMenu>());
			CollectMenu(ToolMenus->GenerateMenu(MenuName, Context), Out);
		}
		else if (ToolMenus->IsMenuRegistered(MenuName))
		{
			Select({ Parent });
			CollectMenu(ToolMenus->GenerateMenu(MenuName, FToolMenuContext(LevelEditor->GetLevelEditorActions())), Out);
		}
		Out.bRegistered = ToolMenus->IsMenuRegistered(MenuName);
		return Out;
	}

	TMap<FName, FGeneratedMenu> GenerateAll(const TSet<FName>& MenuNames)
	{
		TMap<FName, FGeneratedMenu> Menus;
		const TSharedPtr<ILevelEditor> LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetFirstLevelEditor();
		AActor* Parent = SpawnActor();
		AActor* Child = SpawnActor();
		if (!TestTrue(TEXT("Level editor and test actors"), LevelEditor.IsValid() && Parent && Child))
		{
			return Menus;
		}
		Child->AttachToActor(Parent, FAttachmentTransformRules::KeepWorldTransform);

		for (const FName MenuName : MenuNames)
		{
			Menus.Add(MenuName, Generate(MenuName, LevelEditor, Parent, Child));
		}
		Select({});
		return Menus;
	}

	void TestRows(bool bSections)
	{
		using namespace UE::EditorFeatureRulesTests;
		using namespace UE::EditorFeatureRulesTests::MenuData;

		const TArray<FEditorFeatureMenuRule>& Rules = bSections ? GetAllRules().HiddenMenuSections : GetAllRules().DeniedMenuEntries;
		TSet<FName> MenuNames;
		for (const FEditorFeatureMenuRule& Rule : Rules)
		{
			MenuNames.Add(Rule.Menu);
		}
		const TMap<FName, FGeneratedMenu> Menus = GenerateAll(MenuNames);
		if (Menus.IsEmpty())
		{
			return;
		}

		for (const FName MenuName : MenuNames)
		{
			const FGeneratedMenu& Menu = Menus[MenuName];
			AddInfo(FString::Printf(TEXT("%s: registered %d, generated %d; sections: %s; entries: %s"), *MenuName.ToString(), Menu.bRegistered, Menu.bGenerated,
				*JoinNames(Menu.Sections), *JoinNames(Menu.Entries)));
		}

		int32 NumRuled = 0;
		int32 NumVerified = 0;
		int32 NumConditional = 0;
		for (const FEditorFeatureMenuRule& Rule : Rules)
		{
			const FString What = RuleString(Rule);
			const FGeneratedMenu& Menu = Menus[Rule.Menu];
			const bool bExists = bSections ? Menu.Sections.Contains(Rule.Name) : Menu.Entries.Contains(Rule.Name);

			if (bSections ? IsMenuSectionRuled(Rule.Menu, Rule.Name) : IsMenuEntryRuled(Rule.Menu, Rule.Name))
			{
				TestFalse(FString::Printf(TEXT("%s generated (a rule set applied at launch hides it)"), *What), bExists);
				++NumRuled;
			}
			// A row with no rule applied must name a block of the generated menu, which catches a renamed entry or section.
			else if (bExists)
			{
				++NumVerified;
			}
			else if (const FConditionalRow* Conditional = FindConditionalRow(Rule))
			{
				AddInfo(FString::Printf(TEXT("%s not generated headless: %s"), *What, Conditional->Why));
				++NumConditional;
			}
			else
			{
				AddError(FString::Printf(TEXT("%s names nothing in the generated menu (registered: %d, generated: %d)"), *What, Menu.bRegistered, Menu.bGenerated));
			}
		}
		AddInfo(FString::Printf(TEXT("%d rows: %d hidden by a rule set applied at launch, %d named in the generated menu, %d conditional"), Rules.Num(), NumRuled, NumVerified, NumConditional));
	}

	TSet<FName> GetRuledMenuNames() const
	{
		const UEditorFeatureRuleSet& Settings = UE::EditorFeatureRulesTests::GetAllRules();
		TSet<FName> MenuNames;
		for (const TArray<FEditorFeatureMenuRule>* Rules : { &Settings.DeniedMenuEntries, &Settings.HiddenMenuSections })
		{
			for (const FEditorFeatureMenuRule& Rule : *Rules)
			{
				MenuNames.Add(Rule.Menu);
			}
		}
		return MenuNames;
	}

	/** Generates the menus without any runtime customization, from the rules or another owner. */
	TMap<FName, FGeneratedMenu> GenerateWithoutRuntimeCustomizations(const TSet<FName>& MenuNames)
	{
		// ToolMenus has no API to remove a runtime customization, so they are renamed for the duration.
		TArray<TPair<FCustomizedToolMenu*, FName>> Hidden;
		for (const FName MenuName : MenuNames)
		{
			if (FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(MenuName))
			{
				Customization->Name = NAME_None;
				Hidden.Emplace(Customization, MenuName);
			}
		}
		TMap<FName, FGeneratedMenu> Menus = GenerateAll(MenuNames);
		for (const TPair<FCustomizedToolMenu*, FName>& Pair : Hidden)
		{
			Pair.Key->Name = Pair.Value;
		}
		return Menus;
	}
END_DEFINE_SPEC(FFeatureRulesMenuDataSpec)

void FFeatureRulesMenuDataSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::MenuData;

	AfterEach([this]()
	{
		if (GEditor)
		{
			GEditor->SelectNone(false, true, false);
		}
		for (const TWeakObjectPtr<AActor>& Actor : SpawnedActors)
		{
			if (AActor* Resolved = Actor.Get())
			{
				Resolved->GetWorld()->EditorDestroyActor(Resolved, true);
			}
		}
		SpawnedActors.Reset();
	});

	It(TEXT("every menu row of a rule set applied at launch, and no other, reaches the runtime customization"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		TestTrue(TEXT("Rule data has DeniedMenuEntries"), Settings.DeniedMenuEntries.Num() > 0);
		TestTrue(TEXT("Rule data has HiddenMenuSections"), Settings.HiddenMenuSections.Num() > 0);

		TSet<FString> Seen;
		for (const TArray<FEditorFeatureMenuRule>* Rules : { &Settings.DeniedMenuEntries, &Settings.HiddenMenuSections })
		{
			for (const FEditorFeatureMenuRule& Rule : *Rules)
			{
				const FString Key = (Rules == &Settings.DeniedMenuEntries ? TEXT("entry ") : TEXT("section ")) + RuleString(Rule);
				TestFalse(FString::Printf(TEXT("%s is listed once"), *Key), Seen.Contains(Key));
				Seen.Add(Key);
			}
		}

		for (const FEditorFeatureMenuRule& Rule : Settings.DeniedMenuEntries)
		{
			const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(Rule.Menu);
			TestRuled(*this, FString::Printf(TEXT("Entry %s allowed"), *RuleString(Rule)), IsMenuEntryRuled(Rule.Menu, Rule.Name), !Customization || Customization->MenuPermissions.PassesFilter(Rule.Name));
		}
		for (const FEditorFeatureMenuRule& Rule : Settings.HiddenMenuSections)
		{
			const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(Rule.Menu);
			TestRuled(*this, FString::Printf(TEXT("Section %s shown"), *RuleString(Rule)), IsMenuSectionRuled(Rule.Menu, Rule.Name), !Customization || !Customization->IsSectionHidden(Rule.Name));
		}
	});

	It(TEXT("every DeniedMenuEntries row names a generated entry, hidden if its rule set is applied at launch"), [this]()
	{
		TestRows(false);
	});

	It(TEXT("every HiddenMenuSections row names a generated section, hidden if its rule set is applied at launch"), [this]()
	{
		TestRows(true);
	});

	// Disabled: ToolMenus drops the second same-name entry of a customized menu (PlayFromHere in LevelEditor.ActorContextMenu),
	// so this fails whenever a rule set is applied at launch. Re-enable with the ToolMenus fix (UE-417991).
	xIt(TEXT("lists duplicate entry names in the ruled menus and keeps every allowed duplicate"), [this]()
	{
		const TSet<FName> MenuNames = GetRuledMenuNames();
		const TMap<FName, FGeneratedMenu> Clean = GenerateWithoutRuntimeCustomizations(MenuNames);
		const TMap<FName, FGeneratedMenu> Menus = GenerateAll(MenuNames);
		if (Clean.IsEmpty() || Menus.IsEmpty())
		{
			return;
		}

		int32 NumDuplicates = 0;
		for (const FName MenuName : MenuNames)
		{
			for (const TPair<FName, int32>& Pair : Clean[MenuName].EntryCounts)
			{
				if (Pair.Value < 2)
				{
					continue;
				}
				++NumDuplicates;
				const bool bRuled = IsMenuEntryRuled(MenuName, Pair.Key);
				const int32 Count = Menus[MenuName].EntryCounts.FindRef(Pair.Key);
				UE_LOGF(LogFeatureRulesMenuDataTests, Display, "Duplicate entry name: %ls / %ls x%d (with the customizations: x%d%ls)", *MenuName.ToString(), *Pair.Key.ToString(), Pair.Value, Count, bRuled ? TEXT(", denied") : TEXT(""));
				if (!bRuled)
				{
					TestEqual(FString::Printf(TEXT("%s / %s: every duplicate stays"), *MenuName.ToString(), *Pair.Key.ToString()), Count, Pair.Value);
				}
			}
		}
		UE_LOGF(LogFeatureRulesMenuDataTests, Display, "%d duplicate entry names across %d ruled menus", NumDuplicates, MenuNames.Num());
		for (const FName MenuName : MenuNames)
		{
			UE_LOGF(LogFeatureRulesMenuDataTests, Display, "Scanned %ls: generated %d, %d blocks", *MenuName.ToString(), Clean[MenuName].bGenerated, Clean[MenuName].Ordered.Num());
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
