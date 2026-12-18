// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Editor.h"
#include "EditorModeRegistry.h"
#include "EditorModes.h"
#include "Engine/Selection.h"
#include "Engine/StaticMeshActor.h"
#include "ILevelEditor.h"
#include "LevelEditor.h"
#include "LevelEditorActions.h"
#include "LevelEditorContextMenu.h"
#include "LevelEditorMenuContext.h"
#include "LevelViewportActions.h"
#include "Misc/AutomationTest.h"
#include "SLevelViewport.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolMenus.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::ActorCommands
{
	using namespace UE::EditorFeatureRulesTests;

	static const FName ActorContextMenu(TEXT("LevelEditor.ActorContextMenu"));
	static const FName ElementContextMenu(TEXT("LevelEditor.ElementContextMenu"));
	static const FName SelectMenu(TEXT("LevelEditor.MainMenu.Select"));
	static const FName BuildMenu(TEXT("LevelEditor.MainMenu.Build"));

	// Actor-only entries of LevelEditor.ActorContextMenu.
	static const TCHAR* const HiddenActorEntries[] =
	{
		TEXT("ActorConvert"), TEXT("AddActor"), TEXT("ReplaceActor"), TEXT("ActorAttachToSubMenu"), TEXT("DetachFromParent"),
		TEXT("GroupMenu"), TEXT("RegroupActors"), TEXT("VisibilitySubMenu"), TEXT("LevelSubMenu"), TEXT("MergeActorsSubMenu"),
		TEXT("AssetToolsSubMenu"), TEXT("SelectImmediateChildren"), TEXT("SelectAllDescendants"), TEXT("AddEventSubMenu"), TEXT("JumpEventSubMenu"),
		// Plugin and bulk-edit entries
		TEXT("CorgiOpenLocationIntent"), TEXT("JunoExportSelectionToLxfml"), TEXT("JunoExportSelectionToLxfmlPlain"), TEXT("ScriptedActorActions"),
		TEXT("SaveActor"), TEXT("BulkEditComponentsSubmenu"),
	};

	// Work on entities too (pilot, transform, snap, edit).
	static const TCHAR* const VisibleActorEntries[] =
	{
		TEXT("EditSubMenu"), TEXT("TransformSubMenu"), TEXT("SnapAlignSubMenu"), TEXT("PivotSubMenu"),
		TEXT("PilotSelectedActor"), TEXT("EjectActorPilot"), TEXT("FocusViewportToSelection"), TEXT("PlayFromHere"),
		TEXT("SnapCameraToObject"), TEXT("SnapObjectToCamera"), TEXT("FindInContentBrowser"), TEXT("CopyActorFilePathtoClipboard"),
	};

	// The entries a headless editor generates for one selected static mesh actor; the others depend on the selection, the viewport or a plugin.
	static const TCHAR* const GeneratedViewportEntries[] =
	{
		TEXT("ActorAttachToSubMenu"), TEXT("DetachFromParent"), TEXT("VisibilitySubMenu"), TEXT("LevelSubMenu"), TEXT("EditSubMenu"), TEXT("TransformSubMenu"),
	};
	static const TCHAR* const GeneratedMainMenuEntries[] = { TEXT("ActorConvert"), TEXT("MergeActorsSubMenu"), TEXT("AssetToolsSubMenu") };

	static const TCHAR* const DeniedModes[] =
	{
		TEXT("EM_ModelingToolsEditorMode"), TEXT("EM_Landscape"), TEXT("EM_Foliage"), TEXT("MeshPaintMode"), TEXT("EM_FractureEditorMode"), TEXT("EM_Geometry"),
		TEXT("EM_MeshTerrainMode"),
	};

	TSet<FName> CollectEntries(const UToolMenu* Menu)
	{
		TSet<FName> Names;
		if (Menu)
		{
			for (const FToolMenuSection& Section : Menu->Sections)
			{
				for (const FToolMenuEntry& Entry : Section.Blocks)
				{
					if (!Entry.Name.IsNone())
					{
						Names.Add(Entry.Name);
					}
				}
			}
		}
		return Names;
	}

	TSet<FName> CollectSections(const UToolMenu* Menu)
	{
		TSet<FName> Names;
		if (Menu)
		{
			for (const FToolMenuSection& Section : Menu->Sections)
			{
				Names.Add(Section.Name);
			}
		}
		return Names;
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

	bool IsAllowedByRuntimeCustomization(const FName MenuName, const FName EntryName)
	{
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(MenuName);
		return !Customization || Customization->MenuPermissions.PassesFilter(EntryName);
	}

	bool IsOwnedByProfile(const FName MenuName)
	{
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(MenuName);
		return Customization && Customization->MenuPermissions.GetOwnerNames().Contains(FEditorFeatureRules::OwnerName);
	}

	bool IsSectionShown(const FName MenuName, const FName SectionName)
	{
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(MenuName);
		const FCustomizedToolMenuSection* Section = Customization ? Customization->FindSection(SectionName) : nullptr;
		return !Section || Section->Visibility != ECustomizedToolMenuVisibility::Hidden;
	}

	bool HasEntriesFrom(const TArray<FString>& Entries, const TCHAR* Area)
	{
		return Entries.ContainsByPredicate([Area](const FString& Entry) { return Entry.StartsWith(Area); });
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesActorCommandsSpec, "Editor.FeatureRules.ActorCommands", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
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

	UToolMenu* GenerateLevelEditorContextMenu(const TSharedPtr<ILevelEditor>& LevelEditor, ELevelEditorMenuContext ContextType, FName& OutMenuName)
	{
		FToolMenuContext Context;
		OutMenuName = FLevelEditorContextMenu::InitMenuContext(Context, LevelEditor, ContextType);
		return OutMenuName.IsNone() ? nullptr : UToolMenus::Get()->GenerateMenu(OutMenuName, Context);
	}
END_DEFINE_SPEC(FFeatureRulesActorCommandsSpec)

void FFeatureRulesActorCommandsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::ActorCommands;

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

	It(TEXT("denies the actor-only context menu entries by name and leaves ElementContextMenu alone"), [this]()
	{
		const UEditorFeatureRuleSet& AllRules = GetAllRules();
		for (const TCHAR* Name : HiddenActorEntries)
		{
			TestTrue(FString::Printf(TEXT("DeniedMenuEntries has ActorContextMenu/%s"), Name), HasMenuRule(AllRules.DeniedMenuEntries, ActorContextMenu, Name));
			TestRuled(*this, FString::Printf(TEXT("ActorContextMenu customization allows %s"), Name), IsMenuEntryRuled(ActorContextMenu, Name), IsAllowedByRuntimeCustomization(ActorContextMenu, Name));
		}
		for (const TCHAR* Name : VisibleActorEntries)
		{
			TestTrue(FString::Printf(TEXT("ActorContextMenu customization allows %s"), Name), IsAllowedByRuntimeCustomization(ActorContextMenu, Name));
		}
		TestTrue(TEXT("EntityContextMenuDynamic section shown"), IsSectionShown(ActorContextMenu, TEXT("EntityContextMenuDynamic")));

		const FName OutlinerMenu(TEXT("LevelEditor.LevelEditorSceneOutliner.ContextMenu"));
		TestRuled(*this, TEXT("Outliner menu allows AddActor"), IsMenuEntryRuled(OutlinerMenu, TEXT("AddActor")), IsAllowedByRuntimeCustomization(OutlinerMenu, TEXT("AddActor")));
		TestRuled(*this, TEXT("Select menu allows Hierarchy"), IsMenuEntryRuled(SelectMenu, TEXT("Hierarchy")), IsAllowedByRuntimeCustomization(SelectMenu, TEXT("Hierarchy")));
		TestRuled(*this, TEXT("Select menu ByTypeSection shown"), IsMenuSectionRuled(SelectMenu, TEXT("ByTypeSection")), IsSectionShown(SelectMenu, TEXT("ByTypeSection")));
		for (const TCHAR* Section : { TEXT("LevelEditorWorldPartition"), TEXT("LevelEditorLOD"), TEXT("LevelEditorLandscape"), TEXT("LevelEditorGeometry") })
		{
			TestTrue(FString::Printf(TEXT("HiddenMenuSections has Build/%s"), Section), HasMenuRule(AllRules.HiddenMenuSections, BuildMenu, Section));
			TestRuled(*this, FString::Printf(TEXT("Build menu %s shown"), Section), IsMenuSectionRuled(BuildMenu, Section), IsSectionShown(BuildMenu, Section));
		}
		for (const TCHAR* Section : { TEXT("Level"), TEXT("LevelEditorLighting"), TEXT("LevelEditorNavigation"), TEXT("LevelEditorVerification") })
		{
			TestTrue(FString::Printf(TEXT("Build menu %s shown"), Section), IsSectionShown(BuildMenu, Section));
		}
		for (const TCHAR* Name : { TEXT("SelectAll"), TEXT("SelectNone"), TEXT("InvertSelection"), TEXT("SelectAllActorsOfSameClass") })
		{
			TestTrue(FString::Printf(TEXT("Select menu allows %s"), Name), IsAllowedByRuntimeCustomization(SelectMenu, Name));
		}
		TestFalse(TEXT("ElementContextMenu has no UE6 customization"), IsOwnedByProfile(ElementContextMenu));

		const TArray<FString> Owned = GetFeatureRules().FindOwnedEntries();
		TestEqual(TEXT("ActorCommandRules owns entries"), HasEntriesFrom(Owned, TEXT("ActorCommandRules")), IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring));
	});

	It(TEXT("generates the Select and Build menus without the ruled actor parts"), [this]()
	{
		UToolMenus* ToolMenus = UToolMenus::Get();
		if (!ToolMenus->IsMenuRegistered(SelectMenu) || !ToolMenus->IsMenuRegistered(BuildMenu))
		{
			AddWarning(TEXT("Level editor main menus are not registered; generation checks skipped."));
			return;
		}

		const UToolMenu* Select = ToolMenus->GenerateMenu(SelectMenu, FToolMenuContext());
		TestRuled(*this, TEXT("Select: Hierarchy present"), IsMenuEntryRuled(SelectMenu, TEXT("Hierarchy")), CollectEntries(Select).Contains(TEXT("Hierarchy")));
		TestRuled(*this, TEXT("Select: ByTypeSection present"), IsMenuSectionRuled(SelectMenu, TEXT("ByTypeSection")), CollectSections(Select).Contains(TEXT("ByTypeSection")));

		const TSet<FName> BuildSections = CollectSections(ToolMenus->GenerateMenu(BuildMenu, FToolMenuContext()));
		// LevelEditorWorldPartition and LevelEditorLOD exist on one kind of map each, so they are only checked while ruled.
		for (const TCHAR* Section : { TEXT("LevelEditorWorldPartition"), TEXT("LevelEditorLOD"), TEXT("LevelEditorGeometry") })
		{
			if (IsMenuSectionRuled(BuildMenu, Section))
			{
				TestFalse(FString::Printf(TEXT("Build: %s present"), Section), BuildSections.Contains(Section));
			}
		}
		TestRuled(*this, TEXT("Build: LevelEditorLandscape present"), IsMenuSectionRuled(BuildMenu, TEXT("LevelEditorLandscape")), BuildSections.Contains(TEXT("LevelEditorLandscape")));
	});

	It(TEXT("generates the actor context menu for a selected actor without the ruled entries"), [this]()
	{
		FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		const TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule.GetFirstLevelEditor();
		AActor* Actor = SpawnActor();
		if (!LevelEditor.IsValid() || !Actor)
		{
			AddWarning(TEXT("No level editor or editor world; context menu generation skipped (the customization test still covers the rules)."));
			return;
		}
		Select({ Actor });

		for (const ELevelEditorMenuContext ContextType : { ELevelEditorMenuContext::Viewport, ELevelEditorMenuContext::MainMenu })
		{
			const bool bViewport = ContextType == ELevelEditorMenuContext::Viewport;
			const FString What = bViewport ? TEXT("Viewport") : TEXT("MainMenu");
			FName MenuName;
			const TSet<FName> Entries = CollectEntries(GenerateLevelEditorContextMenu(LevelEditor, ContextType, MenuName));
			if (!TestTrue(FString::Printf(TEXT("%s: actor selection routes to ActorContextMenu (got %s)"), *What, *MenuName.ToString()), MenuName == ActorContextMenu))
			{
				return;
			}
			AddInfo(FString::Printf(TEXT("%s entries: %s"), *What, *JoinNames(Entries)));

			for (const TCHAR* Name : HiddenActorEntries)
			{
				if (IsMenuEntryRuled(ActorContextMenu, Name))
				{
					TestFalse(FString::Printf(TEXT("%s: %s present"), *What, Name), Entries.Contains(Name));
				}
			}
			for (const TCHAR* Name : bViewport ? MakeArrayView(GeneratedViewportEntries) : MakeArrayView(GeneratedMainMenuEntries))
			{
				if (!IsMenuEntryRuled(ActorContextMenu, Name))
				{
					TestTrue(FString::Printf(TEXT("%s: %s present"), *What, Name), Entries.Contains(Name));
				}
			}
		}
	});

	It(TEXT("blocks the group, attach, detach and level commands of the rule set applied at launch, so hotkeys do nothing"), [this]()
	{
		AActor* Parent = SpawnActor();
		AActor* Child = SpawnActor();
		AActor* Other = SpawnActor();
		if (!TestTrue(TEXT("Spawned test actors"), Parent && Child && Other))
		{
			return;
		}
		Child->AttachToActor(Parent, FAttachmentTransformRules::KeepWorldTransform);

		const TSharedRef<FUICommandList> LevelEditorCommands = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetGlobalLevelEditorActions();
		const FLevelEditorCommands& Commands = FLevelEditorCommands::Get();
		const auto CanExecute = [this, LevelEditorCommands](std::initializer_list<AActor*> Selection, const TSharedPtr<FUICommandInfo>& Command)
		{
			Select(Selection);
			return LevelEditorCommands->CanExecuteAction(Command.ToSharedRef());
		};

		const bool bActor = IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring);
		const UEditorFeatureRuleSet& ActorRules = FEditorFeatureRules::GetRules(EEditorFeatureRuleSet::ActorAuthoring);
		for (const TSharedPtr<FUICommandInfo>& Command : { Commands.RegroupActors, Commands.AddActorsToGroup, Commands.UngroupActors, Commands.LockGroup, Commands.UnlockGroup,
			Commands.RemoveActorsFromGroup, Commands.AttachSelectedActors, Commands.AttachActorIteractive, Commands.MakeActorLevelCurrent, Commands.MoveSelectedToCurrentLevel,
			Commands.DetachFromParent })
		{
			const FName Name = Command->GetCommandName();
			TestTrue(FString::Printf(TEXT("DisabledLevelEditorCommands has %s"), *Name.ToString()), ActorRules.DisabledLevelEditorCommands.Contains(Name));
			// Without the rule a command still depends on the selection (a group, a sub-level), so only the ruled side is checked for each.
			if (bActor)
			{
				TestFalse(FString::Printf(TEXT("%s can execute"), *Name.ToString()), CanExecute({ Parent, Other }, Command) || CanExecute({ Child }, Command));
			}
		}
		TestRuled(*this, TEXT("RegroupActors (Ctrl+G) can execute"), bActor, CanExecute({ Parent, Other }, Commands.RegroupActors));
		TestRuled(*this, TEXT("DetachFromParent can execute"), bActor, CanExecute({ Child }, Commands.DetachFromParent));

		// Visibility hotkeys stay for entities.
		TestTrue(TEXT("ShowAll (Ctrl+H) can execute"), CanExecute({ Child }, Commands.ShowAll));
		// The engine enables Show Selected Hierarchy only while a selected actor is hidden.
		Child->SetIsTemporarilyHiddenInEditor(true);
		TestTrue(TEXT("ShowSelectedHierarchy (Shift+H) can execute"), CanExecute({ Child }, Commands.ShowSelectedHierarchy));
		Child->SetIsTemporarilyHiddenInEditor(false);
		// Only the Select Hierarchy menu entries are hidden: selecting creates nothing, so the hotkeys stay (Ctrl+Alt+D, Ctrl+Shift+D).
		TestTrue(TEXT("SelectImmediateChildren can execute"), CanExecute({ Parent }, Commands.SelectImmediateChildren));
		TestTrue(TEXT("SelectAllDescendants can execute"), CanExecute({ Parent }, Commands.SelectAllDescendants));

		// Viewport Ctrl+K (Find in Level Script) needs a selected actor.
		const TSharedPtr<SLevelViewport> Viewport = FModuleManager::GetModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetFirstActiveLevelViewport();
		const TSharedPtr<FUICommandList> ViewportCommands = Viewport ? Viewport->GetCommandList() : nullptr;
		if (TestTrue(TEXT("Active level viewport with a command list"), ViewportCommands.IsValid()))
		{
			Select({ Other });
			TestRuled(*this, TEXT("FindInLevelScriptBlueprint (Ctrl+K) can execute"), IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring),
				ViewportCommands->CanExecuteAction(FLevelViewportCommands::Get().FindInLevelScriptBlueprint.ToSharedRef()));
		}
	});

	It(TEXT("denies the actor-based editor modes"), [this]()
	{
		UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (!TestNotNull(TEXT("AssetEditorSubsystem"), AssetEditorSubsystem))
		{
			return;
		}
		TSet<FName> Listed;
		for (const FEditorModeInfo& Info : AssetEditorSubsystem->GetEditorModeInfoOrderedByPriority())
		{
			Listed.Add(Info.ID);
		}

		const UEditorFeatureRuleSet& AllRules = GetAllRules();
		for (const TCHAR* ModeId : DeniedModes)
		{
			TestTrue(FString::Printf(TEXT("DeniedEditorModes has %s"), ModeId), AllRules.DeniedEditorModes.Contains(ModeId));
			const bool bRuled = IsRuledAtLaunch([ModeId](const UEditorFeatureRuleSet& Rules) { return Rules.DeniedEditorModes.Contains(ModeId); });
			TestRuled(*this, FString::Printf(TEXT("IsEditorModeAllowed(%s)"), ModeId), bRuled, AssetEditorSubsystem->GetAllowedEditorModes().PassesFilter(ModeId));
			// Not every mode is registered in every editor, so the Modes menu is only checked while ruled.
			if (bRuled)
			{
				TestFalse(FString::Printf(TEXT("%s listed in the Modes menu"), ModeId), Listed.Contains(ModeId));
			}
		}
		TestTrue(TEXT("IsEditorModeAllowed(EM_Default)"), AssetEditorSubsystem->GetAllowedEditorModes().PassesFilter(FBuiltinEditorModes::EM_Default));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
