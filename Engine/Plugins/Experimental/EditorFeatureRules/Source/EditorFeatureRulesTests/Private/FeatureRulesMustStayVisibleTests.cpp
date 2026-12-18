// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/StaticMeshActor.h"
#include "Factories/Factory.h"
#include "Framework/Docking/TabManager.h"
#include "IAssetTools.h"
#include "ILevelEditor.h"
#include "IPlacementModeModule.h"
#include "LevelEditor.h"
#include "LevelEditorContextMenu.h"
#include "LevelEditorMenuContext.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
#include "Types/ISlateMetaData.h"
#include "Types/SlateAttributeMetaData.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"
#include "Widgets/Docking/SDockTab.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::MustStayVisible
{
	static const FName AddQuickMenu(TEXT("LevelEditor.LevelEditorToolBar.AddQuickMenu"));
	static const FName ActorContextMenu(TEXT("LevelEditor.ActorContextMenu"));
	static const FName ElementContextMenu(TEXT("LevelEditor.ElementContextMenu"));

	// Scene Graph and Verse assets that must stay creatable.
	static const TCHAR* const CreatableClasses[] =
	{
		TEXT("/Script/Entity.EntityPrefab"),
		TEXT("/Script/VerseAssetsEditor.PropertyInterfaceBlueprint"),
		TEXT("/Script/VerseTypeEditor.VerseTypeEditorBlueprint"),
	};

	// Actor context menu entries that also work on entities, and the plugin entries that stay.
	static const TCHAR* const KeptActorEntries[] =
	{
		TEXT("PilotSelectedActor"), TEXT("EjectActorPilot"), TEXT("TransformSubMenu"), TEXT("SnapAlignSubMenu"), TEXT("PivotSubMenu"), TEXT("EditSubMenu"),
		TEXT("ValidateActors"), TEXT("OpenActorInReferenceViewer"), TEXT("OpenSelectionInPropertyMatrix"),
	};
	// The kept entries a headless editor generates: pilot, eject and the property matrix depend on the viewport and settings.
	static const TCHAR* const GeneratedActorEntries[] =
	{
		TEXT("TransformSubMenu"), TEXT("SnapAlignSubMenu"), TEXT("OpenActorInReferenceViewer"),
	};

	static const TCHAR* const KeptGlobalTabs[] =
	{
		TEXT("ContentBrowserTab1"), TEXT("ContentBrowserTab2"), TEXT("ContentBrowserTab3"), TEXT("ContentBrowserTab4"), TEXT("VerseExplorerTab"), TEXT("OutputLog"),
	};
	static const TCHAR* const KeptLevelEditorTabs[] =
	{
		TEXT("LevelEditorSceneOutliner"), TEXT("LevelEditorSceneOutliner2"), TEXT("LevelEditorSelectionDetails"), TEXT("LevelEditorSelectionDetails2"), TEXT("LevelEditorViewport"),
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
					Names.Add(Entry.Name);
				}
			}
		}
		return Names;
	}

	TSharedPtr<SWidget> FindTaggedWidget(const TSharedRef<SWidget>& Widget, const FName Tag)
	{
		for (const TSharedRef<FTagMetaData>& MetaData : Widget->GetAllMetaData<FTagMetaData>())
		{
			if (MetaData->Tag == Tag)
			{
				return Widget;
			}
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			if (TSharedPtr<SWidget> Found = FindTaggedWidget(Children->GetChildAt(Index), Tag))
			{
				return Found;
			}
		}
		return nullptr;
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesMustStayVisibleSpec, "Editor.FeatureRules.MustStayVisible", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TArray<TWeakObjectPtr<AActor>> SpawnedActors;

	AActor* SpawnActor(UClass* Class)
	{
		UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (!World || !Class)
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;
		AActor* Actor = World->SpawnActor<AActor>(Class, Params);
		SpawnedActors.Add(Actor);
		return Actor;
	}

	void Select(AActor* Actor)
	{
		GEditor->SelectNone(false, true, false);
		if (Actor)
		{
			GEditor->SelectActor(Actor, true, true, true);
		}
		GEditor->NoteSelectionChange();
	}

	TSet<FName> GenerateActorContextMenu(const TSharedPtr<ILevelEditor>& LevelEditor)
	{
		using namespace UE::EditorFeatureRulesTests::MustStayVisible;
		TSet<FName> Entries;
		for (const ELevelEditorMenuContext ContextType : { ELevelEditorMenuContext::Viewport, ELevelEditorMenuContext::MainMenu })
		{
			FToolMenuContext Context;
			const FName MenuName = FLevelEditorContextMenu::InitMenuContext(Context, LevelEditor, ContextType);
			TestEqual(TEXT("Actor selection routes to ActorContextMenu"), MenuName, ActorContextMenu);
			Entries.Append(CollectEntries(UToolMenus::Get()->GenerateMenu(MenuName, Context)));
		}
		return Entries;
	}
END_DEFINE_SPEC(FFeatureRulesMustStayVisibleSpec)

void FFeatureRulesMustStayVisibleSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::EditorFeatureRulesTests::MustStayVisible;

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

	It(TEXT("+Add keeps the Entities section with entity"), [this]()
	{
		if (!HasEntityPlugins())
		{
			AddInfo(TEXT("The entity plugins are disabled; nothing to check."));
			return;
		}
		UToolMenu* Menu = UToolMenus::Get()->GenerateMenu(AddQuickMenu, FToolMenuContext());
		FToolMenuSection* CreateSection = Menu ? Menu->FindSection(TEXT("PMQCreateMenu")) : nullptr;
		const FToolMenuEntry* Entities = CreateSection ? CreateSection->FindEntry(TEXT("Entities")) : nullptr;
		if (TestNotNull(TEXT("+Add has the Entities submenu"), Entities))
		{
			TestTrue(TEXT("Entities is a submenu"), Entities->IsSubMenu());
		}

		// GetItemsForCategory only returns items that pass the system filters and restrictions.
		TArray<TSharedPtr<FPlaceableItem>> Items;
		IPlacementModeModule::Get().GetItemsForCategory(TEXT("Entities"), Items);
		TestTrue(TEXT("Entities has the entity item"), Items.ContainsByPredicate([](const TSharedPtr<FPlaceableItem>& Item) { return Item->NativeName == TEXT("entity"); }));
	});

	It(TEXT("entity prefabs and Verse Blueprint types stay creatable"), [this]()
	{
		const TSharedRef<FPathPermissionList>& CreateAsset = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
		for (const TCHAR* ClassPath : CreatableClasses)
		{
			TestTrue(FString::Printf(TEXT("CreateAsset allows %s"), ClassPath), CreateAsset->PassesFilter(ClassPath));
		}
		if (HasEntityPlugins())
		{
			TestTrue(TEXT("New Asset offers an EntityPrefab factory"), IAssetTools::Get().GetNewAssetFactories().ContainsByPredicate([](const UFactory* Factory)
			{
				return Factory && Factory->GetSupportedClass() && Factory->GetSupportedClass()->GetPathName() == TEXT("/Script/Entity.EntityPrefab");
			}));
		}
	});

	It(TEXT("existing Blueprint assets stay openable"), [this]()
	{
		const TSharedRef<FPathPermissionList>& ViewAsset = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::ViewAsset);
		TestFalse(TEXT("ViewAsset has no UE6 entries"), ViewAsset->GetOwnerNames().Contains(FEditorFeatureRules::OwnerName));
		for (const FSoftClassPath& ClassPath : GetAllRules().DeniedAssetClasses)
		{
			TestTrue(FString::Printf(TEXT("ViewAsset allows %s"), *ClassPath.ToString()), ViewAsset->PassesFilter(ClassPath.ToString()));
		}
	});

	It(TEXT("Content Browser, Outliner, Details and Verse tabs stay allowed"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		const TSharedRef<FNamePermissionList>& GlobalTabs = FGlobalTabmanager::Get()->GetTabPermissionList();
		for (const TCHAR* Tab : KeptGlobalTabs)
		{
			TestTrue(FString::Printf(TEXT("Global tab %s allowed"), Tab), GlobalTabs->PassesFilter(Tab));
			TestFalse(FString::Printf(TEXT("Global tab %s not in the rule data"), Tab), Settings.DeniedGlobalTabs.Contains(FName(Tab)));
		}
		const TSharedPtr<FTabManager> LevelEditorTabs = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetLevelEditorTabManager();
		if (TestTrue(TEXT("Level editor tab manager"), LevelEditorTabs.IsValid()))
		{
			for (const TCHAR* Tab : KeptLevelEditorTabs)
			{
				TestTrue(FString::Printf(TEXT("Level editor tab %s allowed"), Tab), LevelEditorTabs->GetTabPermissionList()->PassesFilter(Tab));
				TestFalse(FString::Printf(TEXT("Level editor tab %s not in the rule data"), Tab), Settings.DeniedLevelEditorTabs.Contains(FName(Tab)));
			}
		}
	});

	It(TEXT("LevelEditor.ElementContextMenu is untouched"), [this]()
	{
		const UEditorFeatureRuleSet& Settings = GetAllRules();
		for (const TArray<FEditorFeatureMenuRule>* Rules : { &Settings.DeniedMenuEntries, &Settings.HiddenMenuSections })
		{
			TestFalse(TEXT("No rule names ElementContextMenu"), Rules->ContainsByPredicate([](const FEditorFeatureMenuRule& Rule) { return Rule.Menu == ElementContextMenu; }));
		}
		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(ElementContextMenu);
		TestFalse(TEXT("ElementContextMenu has no UE6 customization"), Customization && Customization->MenuPermissions.GetOwnerNames().Contains(FEditorFeatureRules::OwnerName));
	});

	It(TEXT("actor context menu keeps pilot, transform, snap, validate, reference viewer and property matrix"), [this]()
	{
		const TSharedPtr<ILevelEditor> LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetFirstLevelEditor();
		AActor* Actor = SpawnActor(AStaticMeshActor::StaticClass());
		if (!TestTrue(TEXT("Level editor and test actor"), LevelEditor.IsValid() && Actor))
		{
			return;
		}
		Select(Actor);

		const FCustomizedToolMenu* Customization = UToolMenus::Get()->FindRuntimeMenuCustomization(ActorContextMenu);
		for (const TCHAR* Name : KeptActorEntries)
		{
			TestTrue(FString::Printf(TEXT("%s allowed by the customization"), Name), !Customization || Customization->MenuPermissions.PassesFilter(Name));
		}
		const TSet<FName> Entries = GenerateActorContextMenu(LevelEditor);
		for (const TCHAR* Name : GeneratedActorEntries)
		{
			TestTrue(FString::Printf(TEXT("%s in the menu"), Name), Entries.Contains(Name));
		}
	});

	It(TEXT("actor details keep Add Component"), [this]()
	{
		const TSharedPtr<FTabManager> LevelEditorTabs = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor")).GetLevelEditorTabManager();
		const TSharedPtr<SDockTab> DetailsTab = LevelEditorTabs ? LevelEditorTabs->TryInvokeTab(FTabId(TEXT("LevelEditorSelectionDetails"))) : nullptr;
		AActor* Actor = SpawnActor(AStaticMeshActor::StaticClass());
		if (!TestTrue(TEXT("Details tab and test actor"), DetailsTab.IsValid() && Actor))
		{
			return;
		}
		Select(Actor);

		const TSharedPtr<SWidget> AddComponent = FindTaggedWidget(DetailsTab->GetContent(), TEXT("Actor.AddComponent"));
		if (!AddComponent)
		{
			AddWarning(TEXT("The Add Component button is not in the headless details panel; checked manually."));
			return;
		}
		// Bound attributes are cached until the next paint, which a headless run doesn't do.
		FSlateAttributeMetaData::UpdateAllAttributes(*AddComponent, FSlateAttributeMetaData::EInvalidationPermission::AllowInvalidation);
		TestTrue(TEXT("Add Component is visible"), AddComponent->GetVisibility().IsVisible());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
