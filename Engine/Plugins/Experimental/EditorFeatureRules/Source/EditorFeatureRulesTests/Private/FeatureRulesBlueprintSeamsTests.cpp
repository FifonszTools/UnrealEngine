// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentBrowserDelegates.h"
#include "ContentBrowserModule.h"
#include "CreateBlueprintFromActorDialog.h"
#include "Editor.h"
#include "Engine/StaticMeshActor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "IDetailTreeNode.h"
#include "ILevelEditor.h"
#include "IDetailsView.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/World.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEditor.h"
#include "LevelEditorContextMenu.h"
#include "LevelEditorMenuContext.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "SSubobjectInstanceEditor.h"
#include "Types/ISlateMetaData.h"
#include "Types/SlateAttributeMetaData.h"
#include "EditorFeatureRulesSettings.h"
#include "FeatureRulesTestState.h"
#include "UObject/Package.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::FeatureRulesBlueprintSeamsTests
{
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

	/** Labels of the real viewport context menu (LevelEditor.ActorContextMenu with the viewport extenders) for the selected actors. */
	TArray<FString> GetViewportMenuLabels(const TArray<AActor*>& Actors)
	{
		GEditor->SelectNone(false, true, false);
		for (AActor* Actor : Actors)
		{
			GEditor->SelectActor(Actor, true, true, true);
		}
		GEditor->NoteSelectionChange();

		const TSharedPtr<ILevelEditor> LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor").GetFirstLevelEditor();
		TArray<FString> Texts;
		if (LevelEditor.IsValid())
		{
			CollectTexts(FLevelEditorContextMenu::BuildMenuWidget(LevelEditor, ELevelEditorMenuContext::Viewport), Texts);
		}
		return Texts;
	}

	/** Labels the Kismet viewport extender adds to its LevelViewportEdit hook, with that section supplied here (no menu in this sync defines it). */
	TArray<FString> GetKismetExtenderLabels(const TArray<AActor*>& Actors)
	{
		FLevelEditorModule& LevelEditorModule = FModuleManager::LoadModuleChecked<FLevelEditorModule>("LevelEditor");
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
		MenuBuilder.BeginSection("LevelViewportEdit");
		MenuBuilder.EndSection();

		TArray<FString> Texts;
		CollectTexts(MenuBuilder.MakeWidget(), Texts);
		return Texts;
	}

	/** The Edit Blueprint combo builds its menu on open; this reads the same content without opening a popup. */
	struct FMenuAnchorAccess : SMenuAnchor
	{
		static TSharedPtr<SWidget> GetMenuContent(SMenuAnchor& Anchor)
		{
			FOnGetContent& OnGetContent = Anchor.*(&FMenuAnchorAccess::OnGetMenuContent);
			return OnGetContent.IsBound() ? OnGetContent.Execute() : Anchor.*(&FMenuAnchorAccess::MenuContent);
		}
	};

	/** Filter strings of every row a details view builds for Object (FActorDetails needs a details view). */
	TArray<FString> GetDetailRowFilterStrings(UObject* Object)
	{
		FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		const TSharedRef<IDetailsView> DetailsView = PropertyEditor.CreateDetailView(FDetailsViewArgs());
		DetailsView->SetObject(Object, /*bForceRefresh*/ true);

		TArray<FString> Strings;
		TArray<TSharedRef<IDetailTreeNode>> Nodes = DetailsView->GetRootTreeNodes();
		while (!Nodes.IsEmpty())
		{
			const TSharedRef<IDetailTreeNode> Node = Nodes.Pop();
			Node->GetFilterStrings(Strings);
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility*/ true);
			Nodes.Append(Children);
		}
		return Strings;
	}

	const FString& CreateBlueprintLabel()
	{
		static const FString Label = NSLOCTEXT("LevelViewportContextMenuBlueprints", "CreateBlueprint", "Create Blueprint...").ToString();
		return Label;
	}

	const FString& EditBlueprintLabel()
	{
		static const FString Label = NSLOCTEXT("LevelViewportContextMenuBlueprints", "EditBlueprint", "Edit Blueprint").ToString();
		return Label;
	}
}

BEGIN_DEFINE_SPEC(FFeatureRulesBlueprintSeamsSpec, "Editor.FeatureRules.BlueprintSeams", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TWeakObjectPtr<AActor> NativeActor;
	TWeakObjectPtr<AActor> BlueprintActor;
	TWeakObjectPtr<UBlueprint> Blueprint;

	UWorld* GetEditorWorld() const
	{
		return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	}

	AActor* SpawnTransientActor(UClass* Class)
	{
		UWorld* World = GetEditorWorld();
		if (!World || !Class)
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;
		Params.Name = MakeUniqueObjectName(World->PersistentLevel, Class, TEXT("UE6BlueprintSeamsTest"));
		return World->SpawnActor<AActor>(Class, Params);
	}
END_DEFINE_SPEC(FFeatureRulesBlueprintSeamsSpec)

void FFeatureRulesBlueprintSeamsSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests;
	using namespace UE::FeatureRulesBlueprintSeamsTests;

	BeforeEach([this]()
	{
		NativeActor = SpawnTransientActor(AActor::StaticClass());

		const FName BlueprintName = MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("UE6BlueprintSeamsTestBP"));
		Blueprint = FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), GetTransientPackage(), BlueprintName, BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		BlueprintActor = SpawnTransientActor(Blueprint.IsValid() ? Blueprint->GeneratedClass.Get() : nullptr);
	});

	AfterEach([this]()
	{
		if (GEditor)
		{
			GEditor->SelectNone(false, true, false);
		}
		for (const TWeakObjectPtr<AActor>& Actor : { NativeActor, BlueprintActor })
		{
			if (Actor.IsValid() && GetEditorWorld())
			{
				GetEditorWorld()->EditorDestroyActor(Actor.Get(), false);
			}
		}
		if (Blueprint.IsValid())
		{
			Blueprint->MarkAsGarbage();
		}
		NativeActor.Reset();
		BlueprintActor.Reset();
		Blueprint.Reset();
	});

	It(TEXT("profile ini denies the Content Browser Create Child Blueprint Class entry"), [this]()
	{
		const UEditorFeatureRuleSet* Settings = &UE::EditorFeatureRulesTests::GetAllRules();
		const bool bFound = Settings->DeniedMenuEntries.ContainsByPredicate([](const FEditorFeatureMenuRule& Rule)
		{
			return Rule.Menu == TEXT("ContentBrowser.AssetContextMenu.Blueprint") && Rule.Name == TEXT("CreateChildBlueprintClass");
		});
		TestTrue(TEXT("DeniedMenuEntries has ContentBrowser.AssetContextMenu.Blueprint/CreateChildBlueprintClass"), bFound);
	});

	It(TEXT("Convert Selection to Blueprint offers creation modes only with Blueprint authoring"), [this]()
	{
		if (!TestTrue(TEXT("Spawned a native test actor"), NativeActor.IsValid()))
		{
			return;
		}
		GEditor->SelectNone(false, true, false);
		GEditor->SelectActor(NativeActor.Get(), true, false, true);
		if (!TestEqual(TEXT("One actor selected"), GEditor->GetSelectedActorCount(), 1))
		{
			return;
		}

		TestRuled(*this, TEXT("GetValidCreationMethods() offers a mode"), IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring),
			FCreateBlueprintFromActorDialog::GetValidCreationMethods() != ECreateBlueprintFromActorMode::None);
	});

	It(TEXT("Create Blueprint dialog does not open from any caller without Blueprint authoring"), [this]()
	{
		if (!IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring))
		{
			// The dialog is modal: with Blueprint authoring it opens and waits for input.
			AddInfo(TEXT("Started with Blueprint authoring; nothing to check."));
			return;
		}
		if (!TestTrue(TEXT("Spawned a native test actor"), NativeActor.IsValid()) || !FSlateApplication::IsInitialized())
		{
			return;
		}
		// Closes the modal picker if it opens, so a missing gate fails instead of blocking the run.
		bool bOpened = false;
		const FDelegateHandle Handle = FSlateApplication::Get().GetOnModalLoopTickEvent().AddLambda([&bOpened](float)
		{
			bOpened = true;
			if (const TSharedPtr<SWindow> Modal = FSlateApplication::Get().GetActiveModalWindow())
			{
				Modal->RequestDestroyWindow();
			}
		});
		FCreateBlueprintFromActorDialog::OpenDialog(ECreateBlueprintFromActorMode::Harvest, NativeActor.Get());
		FSlateApplication::Get().GetOnModalLoopTickEvent().Remove(Handle);
		TestFalse(TEXT("OpenDialog opened no window"), bOpened);
	});

	It(TEXT("real viewport context menu has no Create Blueprint without Blueprint authoring"), [this]()
	{
		if (!TestTrue(TEXT("Spawned a native test actor"), NativeActor.IsValid())
			|| !TestTrue(TEXT("Spawned a Blueprint test actor"), BlueprintActor.IsValid()))
		{
			return;
		}

		const TArray<FString> NativeLabels = GetViewportMenuLabels({ NativeActor.Get() });
		const TArray<FString> BlueprintLabels = GetViewportMenuLabels({ BlueprintActor.Get() });
		if (!TestTrue(TEXT("Real viewport menu generated"), !BlueprintLabels.IsEmpty()))
		{
			return;
		}
		if (IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring))
		{
			TestFalse(TEXT("No 'Create Blueprint...' for a native actor"), NativeLabels.Contains(CreateBlueprintLabel()));
		}
		TestFalse(TEXT("No 'Create Blueprint...' for a Blueprint actor"), BlueprintLabels.Contains(CreateBlueprintLabel()));
		if (!BlueprintLabels.Contains(EditBlueprintLabel()))
		{
			AddInfo(TEXT("'Edit Blueprint' is absent: the Kismet extender hooks LevelViewportEdit, which no menu defines (pre-existing engine bug)."));
		}
	});

	It(TEXT("Kismet viewport extender offers Create Blueprint only with Blueprint authoring and keeps Edit Blueprint"), [this]()
	{
		if (!TestTrue(TEXT("Spawned a native test actor"), NativeActor.IsValid())
			|| !TestTrue(TEXT("Spawned a Blueprint test actor"), BlueprintActor.IsValid()))
		{
			return;
		}

		TestRuled(*this, TEXT("Extender: 'Create Blueprint...' for a native actor"), IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring),
			GetKismetExtenderLabels({ NativeActor.Get() }).Contains(CreateBlueprintLabel()));
		TestTrue(TEXT("Extender: 'Edit Blueprint' for a Blueprint actor"), GetKismetExtenderLabels({ BlueprintActor.Get() }).Contains(EditBlueprintLabel()));
	});

	It(TEXT("actor details Edit Blueprint combo offers Create Child Blueprint Class only with Blueprint authoring"), [this]()
	{
		if (!TestTrue(TEXT("Spawned a Blueprint test actor"), BlueprintActor.IsValid()))
		{
			return;
		}
		// The level editor's actor details host this widget; the selection only reaches it on a painted frame.
		const TSharedRef<SSubobjectInstanceEditor> Editor = SNew(SSubobjectInstanceEditor).ObjectContext(BlueprintActor.Get());
		const TSharedPtr<SWidget> Buttons = Editor->GetToolButtonsBox();
		const TSharedPtr<SWidget> Combo = Buttons ? FindTaggedWidget(Buttons.ToSharedRef(), TEXT("Actor.EditBlueprint")) : nullptr;
		if (!TestTrue(TEXT("Edit Blueprint combo"), Combo.IsValid()))
		{
			return;
		}

		TArray<FString> Texts;
		const TSharedPtr<SWidget> MenuContent = FMenuAnchorAccess::GetMenuContent(*StaticCastSharedPtr<SMenuAnchor>(Combo));
		if (!TestTrue(TEXT("Edit Blueprint menu content"), MenuContent.IsValid()))
		{
			return;
		}
		CollectTexts(MenuContent.ToSharedRef(), Texts);
		TestTrue(TEXT("Menu has Open Blueprint Editor"), Texts.Contains(NSLOCTEXT("SSubobjectEditor", "OpenBlueprintEditor", "Open Blueprint Editor").ToString()));
		TestTrue(TEXT("Menu has Apply Instance Changes"), Texts.Contains(NSLOCTEXT("SSubobjectInstanceEditor", "PushChangesToBlueprint", "Apply Instance Changes to Blueprint").ToString()));
		TestRuled(*this, TEXT("Menu has Create Child Blueprint Class"), IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring),
			Texts.Contains(NSLOCTEXT("SSubobjectInstanceEditor", "CreateChildBlueprint", "Create Child Blueprint Class").ToString()));
	});

	It(TEXT("Content Browser offers Preview Equivalent C++ Header on a Blueprint only with Blueprint authoring"), [this]()
	{
		if (!FModuleManager::Get().IsModuleLoaded("BlueprintHeaderView"))
		{
			AddInfo(TEXT("BlueprintHeaderView is not loaded in this editor."));
			return;
		}
		const TArray<FAssetData> Assets = { FAssetData(TEXT("/Game/UE6SeamsTest/BP_Test"), TEXT("/Game/UE6SeamsTest/BP_Test.BP_Test"), UBlueprint::StaticClass()->GetClassPathName()) };
		TArray<TSharedPtr<FExtender>> Extenders;
		for (const FContentBrowserMenuExtender_SelectedAssets& Delegate : FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").GetAllAssetViewContextMenuExtenders())
		{
			if (Delegate.IsBound())
			{
				Extenders.Add(Delegate.Execute(Assets));
			}
		}
		FMenuBuilder MenuBuilder(true, nullptr, FExtender::Combine(Extenders));
		MenuBuilder.BeginSection("GetAssetActions");
		MenuBuilder.EndSection();
		TArray<FString> Texts;
		CollectTexts(MenuBuilder.MakeWidget(), Texts);
		TestRuled(*this, TEXT("'Preview Equivalent C++ Header'"), IsRuleSetApplied(EEditorFeatureRuleSet::BlueprintAuthoring),
			Texts.Contains(NSLOCTEXT("BlueprintHeaderViewApp", "OpenHeaderView", "Preview Equivalent C++ Header").ToString()));
	});

	It(TEXT("actor details offer the Convert Actor row only with actor authoring"), [this]()
	{
		AActor* MeshActor = SpawnTransientActor(AStaticMeshActor::StaticClass());
		if (!TestNotNull(TEXT("Spawned a static mesh actor"), MeshActor))
		{
			return;
		}
		const TArray<FString> Rows = GetDetailRowFilterStrings(MeshActor);
		GetEditorWorld()->EditorDestroyActor(MeshActor, false);
		TestTrue(TEXT("Details rows generated"), !Rows.IsEmpty());
		TestRuled(*this, TEXT("Convert Actor row"), IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring), Rows.Contains(NSLOCTEXT("ActorDetails", "ConvertMenu", "Convert").ToString()));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
