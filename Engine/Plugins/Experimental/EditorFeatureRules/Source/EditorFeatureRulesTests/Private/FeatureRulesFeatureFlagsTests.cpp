// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/AnyOf.h"
#include "Editor.h"
#include "Editor/EditorFeatures.h"
#include "EditorModes.h"
#include "Engine/StaticMeshActor.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "Framework/Docking/TabManager.h"
#include "IAssetTools.h"
#include "IPlacementModeModule.h"
#include "LevelEditor.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/PlacementSubsystem.h"
#include "ToolMenus.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"
#include "Widgets/Text/STextBlock.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::FeatureFlags
{
	static const TCHAR* const ActorAreas[] = { TEXT("AssetRules"), TEXT("TabRules"), TEXT("LevelEditorTabRules"), TEXT("MenuRules"), TEXT("PlacementRules"), TEXT("ActorCommandRules") };
	static const TCHAR* const BlueprintAreas[] = { TEXT("AssetRules"), TEXT("ClassFilterRules"), TEXT("ScsRules"), TEXT("TabRules"), TEXT("LevelEditorTabRules"), TEXT("MenuRules") };
	static const TCHAR* const PresentationAreas[] = { TEXT("LevelEditorTabRules"), TEXT("MenuRules") };
	static const TCHAR* const AllAreas[] =
	{
		TEXT("AssetRules"), TEXT("ClassFilterRules"), TEXT("ScsRules"), TEXT("TabRules"), TEXT("LevelEditorTabRules"),
		TEXT("MenuRules"), TEXT("PlacementRules"), TEXT("ActorCommandRules"),
	};

	TArrayView<const TCHAR* const> GetAreas(EEditorFeatureRuleSet RuleSet)
	{
		switch (RuleSet)
		{
		case EEditorFeatureRuleSet::ActorAuthoring:
			return ActorAreas;
		case EEditorFeatureRuleSet::BlueprintAuthoring:
			return BlueprintAreas;
		default:
			return PresentationAreas;
		}
	}

	bool MenuEntryAllowed(const FName Menu, const FName Name)
	{
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(Menu);
		return !Customization || Customization->MenuPermissions.PassesFilter(Name);
	}

	bool MenuSectionShown(const FName Menu, const FName Section)
	{
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(Menu);
		const FCustomizedToolMenuSection* Found = Customization ? Customization->FindSection(Section) : nullptr;
		return !Found || Found->Visibility != ECustomizedToolMenuVisibility::Hidden;
	}

	bool LevelEditorTabAllowed(const FName TabId)
	{
		const FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor"));
		const TSharedPtr<FTabManager> TabManager = LevelEditor ? LevelEditor->GetLevelEditorTabManager() : nullptr;
		return !TabManager.IsValid() || TabManager->GetTabPermissionList()->PassesFilter(TabId);
	}

	bool HasEntriesFrom(const TArray<FString>& Entries, const TCHAR* Area)
	{
		const FString Prefix = FString::Printf(TEXT("%s: "), Area);
		return Entries.ContainsByPredicate([&Prefix](const FString& Entry) { return Entry.StartsWith(Prefix); });
	}

	void CollectTexts(const TSharedRef<SWidget>& Widget, TArray<FString>& OutTexts)
	{
		if (Widget->GetType() == STextBlock::StaticWidgetClass().GetWidgetType())
		{
			OutTexts.Add(StaticCastSharedRef<STextBlock>(Widget)->GetText().ToString());
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			CollectTexts(Children->GetChildAt(Index), OutTexts);
		}
	}

	/** Labels the level viewport extenders add to the ActorUETools hook (supplied here) for the actors. */
	TArray<FString> GetActorUEToolsLabels(const TArray<AActor*>& Actors)
	{
		FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		const TSharedRef<FUICommandList> CommandList = MakeShared<FUICommandList>();
		TArray<TSharedPtr<FExtender>> Extenders;
		for (const FLevelEditorModule::FLevelViewportMenuExtender_SelectedActors& Delegate : LevelEditorModule.GetAllLevelViewportContextMenuExtenders())
		{
			if (Delegate.IsBound())
			{
				Extenders.Add(Delegate.Execute(CommandList, Actors));
			}
		}
		FMenuBuilder MenuBuilder(true, CommandList, FExtender::Combine(Extenders));
		MenuBuilder.BeginSection(TEXT("ActorUETools"));
		MenuBuilder.EndSection();
		TArray<FString> Texts;
		CollectTexts(MenuBuilder.MakeWidget(), Texts);
		return Texts;
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesFeatureFlagsSpec, "Editor.FeatureRules.FeatureFlags", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FFeatureRulesFeatureFlagsSpec)

void FFeatureRulesFeatureFlagsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::FeatureFlags;

	It(TEXT("keeps each ini row in the rule set of its flag"), [this]()
	{
		const UEditorFeatureRuleSet& ActorRules = FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::ActorAuthoring);
		const UEditorFeatureRuleSet& BlueprintRules = FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::BlueprintAuthoring);
		const UEditorFeatureRuleSet& PresentationRules = FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::Presentation);

		TestTrue(TEXT("Actor: DeniedEditorModes has EM_Landscape"), ActorRules.DeniedEditorModes.Contains(FBuiltinEditorModes::EM_Landscape));
		TestTrue(TEXT("Actor: DisabledLevelEditorCommands has RegroupActors"), ActorRules.DisabledLevelEditorCommands.Contains(TEXT("RegroupActors")));
		TestTrue(TEXT("Actor: DeniedLevelEditorTabs has PlacementBrowser"), ActorRules.DeniedLevelEditorTabs.Contains(TEXT("PlacementBrowser")));
		TestTrue(TEXT("Actor: DeniedAssetClasses has FoliageType_Actor"), ActorRules.DeniedAssetClasses.Contains(FSoftClassPath(TEXT("/Script/Foliage.FoliageType_Actor"))));
		TestTrue(TEXT("Actor: DeniedMenuEntries has ActorContextMenu/AddActor"), HasMenuRule(ActorRules.DeniedMenuEntries, TEXT("LevelEditor.ActorContextMenu"), TEXT("AddActor")));
		TestFalse(TEXT("Actor: PlacementFactoryAllowList is not empty"), ActorRules.PlacementFactoryAllowList.IsEmpty());
		TestFalse(TEXT("Actor: no Blueprint class filter"), ActorRules.bFilterBlueprintClasses);

		TestTrue(TEXT("Blueprint: DeniedAssetClasses has Blueprint"), BlueprintRules.DeniedAssetClasses.Contains(FSoftClassPath(TEXT("/Script/Engine.Blueprint"))));
		TestTrue(TEXT("Blueprint: DeniedGlobalTabs has BlueprintDebugger"), BlueprintRules.DeniedGlobalTabs.Contains(TEXT("BlueprintDebugger")));
		TestTrue(TEXT("Blueprint: DeniedMenuEntries has AssetsToolBar/OpenBlueprint"), HasMenuRule(BlueprintRules.DeniedMenuEntries, TEXT("LevelEditor.LevelEditorToolBar.AssetsToolBar"), TEXT("OpenBlueprint")));
		TestTrue(TEXT("Blueprint: filters Blueprint classes"), BlueprintRules.bFilterBlueprintClasses);
		TestTrue(TEXT("Blueprint: hides Add Script"), BlueprintRules.bHideAddScriptButton);
		TestTrue(TEXT("Blueprint: no editor modes or disabled commands"), BlueprintRules.DeniedEditorModes.IsEmpty() && BlueprintRules.DisabledLevelEditorCommands.IsEmpty());
		TestTrue(TEXT("Blueprint: no placement rules"), BlueprintRules.PlacementFactoryAllowList.IsEmpty() && BlueprintRules.DeniedPlacementCategories.IsEmpty());

		TestTrue(TEXT("Presentation: DeniedLevelEditorTabs has WorldSettingsTab"), PresentationRules.DeniedLevelEditorTabs.Contains(TEXT("WorldSettingsTab")));
		TestTrue(TEXT("Presentation: no asset rules"), PresentationRules.DeniedAssetClasses.IsEmpty());
		TestFalse(TEXT("Actor: no World Settings tab"), ActorRules.DeniedLevelEditorTabs.Contains(TEXT("WorldSettingsTab")));
	});

	It(TEXT("the UE6 profile starts the editor with both features off"), [this]()
	{
		if (UE::Editor::Features::IsUE6ProfileRequested())
		{
			TestFalse(TEXT("IsActorAuthoringEnabled()"), UE::Editor::Features::IsActorAuthoringEnabled());
			TestFalse(TEXT("IsBlueprintAuthoringEnabled()"), UE::Editor::Features::IsBlueprintAuthoringEnabled());
		}
		else
		{
			AddInfo(TEXT("Started without the UE6 profile; nothing to check."));
		}
	});

	It(TEXT("applies exactly the rule sets of the launch"), [this]()
	{
		for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
		{
			const EEditorFeatureRuleSet RuleSet = (EEditorFeatureRuleSet)Set;
			TestEqual(FString::Printf(TEXT("%s rules applied"), LexToString(RuleSet)), GetFeatureRules().IsApplied(RuleSet), IsRuleSetApplied(RuleSet));
		}

		const TArray<FString> Owned = GetFeatureRules().FindOwnedEntries();
		for (const TCHAR* Area : AllAreas)
		{
			bool bExpected = false;
			for (int32 Set = 0; Set < (int32)EEditorFeatureRuleSet::Num; ++Set)
			{
				const EEditorFeatureRuleSet RuleSet = (EEditorFeatureRuleSet)Set;
				bExpected |= IsRuleSetApplied(RuleSet) && Algo::AnyOf(GetAreas(RuleSet), [Area](const TCHAR* SetArea) { return FCString::Strcmp(SetArea, Area) == 0; });
			}
			TestEqual(FString::Printf(TEXT("%s owns entries (found: %s)"), Area, *FString::Join(Owned, TEXT(", "))), HasEntriesFrom(Owned, Area), bExpected);
		}
	});

	It(TEXT("each rule area follows the rule set of its rows (spot check per area)"), [this]()
	{
		const TSharedRef<FPathPermissionList> CreateList = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
		const TSharedRef<FNamePermissionList> GlobalTabs = FGlobalTabmanager::Get()->GetTabPermissionList();
		const FNamePermissionList& Modes = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->GetAllowedEditorModes();
		const TSharedRef<FNamePermissionList> Categories = IPlacementModeModule::Get().GetCategoryPermissionList();
		const UPlacementSubsystem* PlacementSubsystem = GEditor->GetEditorSubsystem<UPlacementSubsystem>();
		const TArray<FString> Owned = GetFeatureRules().FindOwnedEntries();

		const bool bActor = IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring);
		TestRuled(*this, TEXT("CreateAsset FoliageType_Actor"), bActor, CreateList->PassesFilter(TEXT("/Script/Foliage.FoliageType_Actor")));
		TestRuled(*this, TEXT("Global tab MergeActors"), bActor, GlobalTabs->PassesFilter(TEXT("MergeActors")));
		TestRuled(*this, TEXT("Level editor tab PlacementBrowser"), bActor, LevelEditorTabAllowed(TEXT("PlacementBrowser")));
		TestRuled(*this, TEXT("ActorContextMenu AddActor"), bActor, MenuEntryAllowed(TEXT("LevelEditor.ActorContextMenu"), TEXT("AddActor")));
		TestRuled(*this, TEXT("ActorContextMenu GroupMenu"), bActor, MenuEntryAllowed(TEXT("LevelEditor.ActorContextMenu"), TEXT("GroupMenu")));
		TestRuled(*this, TEXT("AddQuickMenu Lights"), bActor, MenuEntryAllowed(TEXT("LevelEditor.LevelEditorToolBar.AddQuickMenu"), TEXT("Lights")));
		TestRuled(*this, TEXT("Build menu LevelEditorLandscape section"), bActor, MenuSectionShown(TEXT("LevelEditor.MainMenu.Build"), TEXT("LevelEditorLandscape")));
		TestRuled(*this, TEXT("Editor mode EM_Landscape"), bActor, Modes.PassesFilter(FBuiltinEditorModes::EM_Landscape));
		TestRuled(*this, TEXT("Editor mode EM_Foliage"), bActor, Modes.PassesFilter(FBuiltinEditorModes::EM_Foliage));
		TestRuled(*this, TEXT("Placement category Lights"), bActor, Categories->PassesFilter(FBuiltInPlacementCategories::Lights()));
		TestRuled(*this, TEXT("No placeable item restriction"), bActor, !Owned.Contains(TEXT("PlacementRules: PlacementMode PlaceableItemRestriction")));
		// EntityEditor registers that restriction.
		TestRuled(*this, TEXT("AStaticMeshActor class passes the placement restrictions"), bActor && UE::EditorFeatureRulesTests::HasEntityPlugins(),
			PlacementSubsystem && PlacementSubsystem->PassesPlacementRestrictions(FAssetData(AStaticMeshActor::StaticClass())));

		const bool bBlueprint = IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring);
		TestRuled(*this, TEXT("CreateAsset Blueprint"), bBlueprint, CreateList->PassesFilter(TEXT("/Script/Engine.Blueprint")));
		TestRuled(*this, TEXT("CreateAsset UserDefinedEnum"), bBlueprint, CreateList->PassesFilter(TEXT("/Script/Engine.UserDefinedEnum")));
		TestRuled(*this, TEXT("CreateAsset WidgetBlueprint"), bBlueprint, CreateList->PassesFilter(TEXT("/Script/UMGEditor.WidgetBlueprint")));
		TestRuled(*this, TEXT("Global tab BlueprintDebugger"), bBlueprint, GlobalTabs->PassesFilter(TEXT("BlueprintDebugger")));
		TestRuled(*this, TEXT("Global tab ClassViewerApp"), bBlueprint, GlobalTabs->PassesFilter(TEXT("ClassViewerApp")));
		TestRuled(*this, TEXT("AssetsToolBar OpenBlueprint"), bBlueprint, MenuEntryAllowed(TEXT("LevelEditor.LevelEditorToolBar.AssetsToolBar"), TEXT("OpenBlueprint")));
		TestRuled(*this, TEXT("Content Browser CreateChildBlueprintClass"), bBlueprint, MenuEntryAllowed(TEXT("ContentBrowser.AssetContextMenu.Blueprint"), TEXT("CreateChildBlueprintClass")));
		TestRuled(*this, TEXT("ActorContextMenu AddEventSubMenu"), bBlueprint, MenuEntryAllowed(TEXT("LevelEditor.ActorContextMenu"), TEXT("AddEventSubMenu")));
		TestRuled(*this, TEXT("No class viewer filter"), bBlueprint, !HasEntriesFrom(Owned, TEXT("ClassFilterRules")));
		TestRuled(*this, TEXT("No Add Script customization"), bBlueprint, !HasEntriesFrom(Owned, TEXT("ScsRules")));

		const bool bPresentation = IsRuleSetApplied(EEditorFeatureRuleSet::Presentation);
		TestRuled(*this, TEXT("Level editor tab WorldSettingsTab"), bPresentation, LevelEditorTabAllowed(TEXT("WorldSettingsTab")));
		TestRuled(*this, TEXT("Toolbar WorldProperties"), bPresentation, MenuEntryAllowed(TEXT("LevelEditor.LevelEditorToolBar.LevelToolbarQuickSettings"), TEXT("WorldProperties")));
		TestRuled(*this, TEXT("Outliner OpenWorldSettings"), bPresentation, MenuEntryAllowed(TEXT("LevelEditor.LevelEditorSceneOutliner.ContextMenu"), TEXT("OpenWorldSettings")));

		// Kept by every set
		TestTrue(TEXT("CreateAsset EntityPrefab"), CreateList->PassesFilter(TEXT("/Script/Entity.EntityPrefab")));
		TestTrue(TEXT("Placement category Entities"), Categories->PassesFilter(TEXT("Entities")));
		TestTrue(TEXT("ActorContextMenu EditSubMenu"), MenuEntryAllowed(TEXT("LevelEditor.ActorContextMenu"), TEXT("EditSubMenu")));
	});

	It(TEXT("offers the Actor > Chaos submenu only with actor authoring"), [this]()
	{
		if (!FModuleManager::Get().IsModuleLoaded(TEXT("ChaosCachingEditor")))
		{
			AddInfo(TEXT("ChaosCachingEditor is not loaded in this editor."));
			return;
		}
		UWorld* World = GEditor->GetEditorWorldContext().World();
		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;
		AActor* Actor = World ? World->SpawnActor<AStaticMeshActor>(Params) : nullptr;
		if (!TestNotNull(TEXT("Spawned a test actor"), Actor))
		{
			return;
		}
		const bool bNow = GetActorUEToolsLabels({ Actor }).Contains(NSLOCTEXT("CacheEditorPlugin", "ChaosSectionLabel", "Chaos").ToString());
		World->EditorDestroyActor(Actor, false);
		TestRuled(*this, TEXT("Actor > Chaos submenu"), IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring), bNow);
	});

	It(TEXT("titles the +Add create section by actor authoring"), [this]()
	{
		UToolMenu* Menu = UToolMenus::Get()->GenerateMenu(TEXT("LevelEditor.LevelEditorToolBar.AddQuickMenu"), FToolMenuContext());
		const FToolMenuSection* Section = Menu ? Menu->FindSection(TEXT("PMQCreateMenu")) : nullptr;
		if (!Section)
		{
			AddInfo(TEXT("+Add has no PMQCreateMenu section here (no placeable items); label not checked."));
			return;
		}
		TestEqual(TEXT("PMQCreateMenu label"), Section->Label.Get().ToString(), IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring)
			? NSLOCTEXT("PlacementMode", "PMQCreateMenuEntities", "Place").ToString()
			: NSLOCTEXT("PlacementMode", "PMQCreateMenu", "Place Actors").ToString());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
