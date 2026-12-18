// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaces.h"

#include "A2UIBars.h"
#include "A2UICatalog.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonValue.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxDefs.h"
#include "Framework/MultiBox/ToolMenuBase.h"
#include "Interfaces/IMainFrameModule.h"
#include "Internationalization/Text.h"
#include "Kismet2/DebuggerCommands.h"
#include "LevelEditor.h"
#include "Modules/ModuleManager.h"
#include "SA2UIMeshViewport.h"
#include "SA2UISurface.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "ToolMenu.h"
#include "ToolMenuContext.h"
#include "ToolMenuEntry.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "UObject/NameTypes.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::A2UI
{

// The entry is copied into a toolbar of its own, so its bound icon, tooltip and action keep pointing at their owner;
// an icon of its own replaces the bound one, for a source whose icon follows a state the host does not want to show.
static TSharedRef<SWidget> MakeToolMenuEntry(const FA2UIBuildContext& Context)
{
	const FName MenuName(*Context.GetString(TEXT("menu")));
	const FName SectionName(*Context.GetString(TEXT("section")));
	const FName EntryName(*Context.GetString(TEXT("entry")));
	UToolMenus* ToolMenus = UToolMenus::Get();
	UToolMenu* Menu = ToolMenus != nullptr ? ToolMenus->FindMenu(MenuName) : nullptr;
	FToolMenuSection* Section = Menu != nullptr ? Menu->FindSection(SectionName) : nullptr;
	const FToolMenuEntry* Entry = Section != nullptr ? Section->FindEntry(EntryName) : nullptr;
	if (Entry == nullptr)
	{
		return SNew(STextBlock).Text(FText::Format(NSLOCTEXT("A2UIEditor", "MissingToolMenuEntry", "No entry {0} in {1} / {2}"), FText::FromName(EntryName), FText::FromName(MenuName), FText::FromName(SectionName)));
	}

	const FString Style = Context.GetString(TEXT("style"));
	const bool bHasIcon = Context.HasProperty(TEXT("icon"));
	const FString Icon = bHasIcon ? Context.GetString(TEXT("icon")) : FString();
	// A refresh regenerates every widget from the menu registered under its name, so hosts with different overrides need different names.
	const FName HostMenuName(*FString::Printf(TEXT("A2UI.ToolMenuEntry.%s.%s.%s|%s|%d%s"), *MenuName.ToString(), *SectionName.ToString(), *EntryName.ToString(), *Style, bHasIcon ? 1 : 0, *Icon));
	ToolMenus->RemoveMenu(HostMenuName);
	UToolMenu* HostMenu = ToolMenus->RegisterMenu(HostMenuName, NAME_None, Style.IsEmpty() ? Menu->MenuType : EMultiBoxType::SlimHorizontalToolBar, false);
	FToolMenuEntry HostedEntry = *Entry;
	if (!Style.IsEmpty())
	{
		HostMenu->StyleName = FName(*Style);
		HostedEntry.StyleNameOverride = NAME_None;
	}
	if (bHasIcon)
	{
		HostedEntry.Icon = FindSlateIcon(Icon, FSlateIcon());
	}
	HostMenu->AddSection(TEXT("Entry")).AddEntry(HostedEntry);

	FToolMenuContext MenuContext;
	if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
	{
		MenuContext.AppendCommandList(LevelEditor->GetGlobalLevelEditorActions());
	}
	if (FPlayWorldCommands::GlobalPlayWorldActions.IsValid())
	{
		MenuContext.AppendCommandList(FPlayWorldCommands::GlobalPlayWorldActions.ToSharedRef());
	}
	return ToolMenus->GenerateWidget(HostMenuName, MenuContext);
}

static TSharedRef<SWidget> MakeMeshViewport(const FA2UIBuildContext& Context)
{
	TAttribute<TSharedPtr<FJsonValue>> Materials;
	if (Context.HasProperty(TEXT("materials")))
	{
		Materials = TAttribute<TSharedPtr<FJsonValue>>::CreateLambda([Context]()
		{
			return Context.ResolveProperty(TEXT("materials"));
		});
	}
	const FString ToolbarName = Context.GetString(TEXT("toolbar"), TEXT("mesh"));
	EA2UIMeshViewportToolbar Toolbar = EA2UIMeshViewportToolbar::Mesh;
	if (ToolbarName == TEXT("material"))
	{
		Toolbar = EA2UIMeshViewportToolbar::Material;
	}
	else if (ToolbarName == TEXT("skeletalMesh"))
	{
		Toolbar = EA2UIMeshViewportToolbar::SkeletalMesh;
	}
	const TWeakPtr<SA2UISurface> WeakSurface = StaticCastSharedRef<SA2UISurface>(Context.Surface.AsShared());
	const TSharedRef<SWidget> Viewport = SNew(SA2UIMeshViewport)
		.AssetPath(Context.StringAttribute(TEXT("asset")))
		.Materials(Materials)
		.ShowStats(Context.GetBool(TEXT("stats"), true))
		.Toolbar(Toolbar)
		.OnAssetChosen_Lambda([Context, WeakSurface](const FString& InAssetPath)
		{
			return WeakSurface.IsValid() && Context.SetProperty(TEXT("asset"), MakeShared<FJsonValueString>(InAssetPath));
		});
	const double Height = Context.GetNumber(TEXT("height"), 0.0);
	if (Height > 0.0)
	{
		return SNew(SBox).HeightOverride(static_cast<float>(Height))
		[
			Viewport
		];
	}

	return Viewport;
}

void RegisterEditorComponents(FA2UICatalog& Catalog)
{
	Catalog.Register(TEXT("ToolMenuEntry"), &MakeToolMenuEntry);
	Catalog.Register(TEXT("MeshViewport"), &MakeMeshViewport);
	SetToolMenuEntryBuilder(&MakeToolMenuEntry);
	SetToolMenuBuilder([](const FA2UIBuildContext& Menu, const TSharedPtr<FTabManager>& TabManager) -> TSharedRef<SWidget>
	{
		const FString MenuName = Menu.GetString(TEXT("toolMenu"));
		UToolMenus* ToolMenus = UToolMenus::Get();
		if (ToolMenus == nullptr || !ToolMenus->IsMenuRegistered(FName(*MenuName)))
		{
			return SNew(STextBlock).Text(FText::Format(NSLOCTEXT("A2UIEditor", "MissingToolMenu", "No menu {0}"), FText::FromString(MenuName)));
		}

		FToolMenuContext MenuContext;
		if (TabManager.IsValid())
		{
			USlateTabManagerContext* TabManagerContext = NewObject<USlateTabManagerContext>();
			TabManagerContext->TabManager = TabManager;
			MenuContext.AddObject(TabManagerContext);
		}
		if (IMainFrameModule* MainFrame = FModuleManager::GetModulePtr<IMainFrameModule>(TEXT("MainFrame")))
		{
			MenuContext.AppendCommandList(MainFrame->GetMainFrameCommandBindings());
		}
		if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
		{
			MenuContext.AppendCommandList(LevelEditor->GetGlobalLevelEditorActions());
		}
		// A refresh regenerates the menu from its context, so the orphan tabs are hidden by a profile the context
		// activates rather than removed from this generated copy.
		if (!Menu.GetBool(TEXT("orphanTabs"), false))
		{
			const FName NoOrphanTabsProfile(TEXT("A2UI.NoOrphanTabs"));
			if (ToolMenus->FindRuntimeMenuProfile(FName(*MenuName), NoOrphanTabsProfile) == nullptr)
			{
				ToolMenus->AddRuntimeMenuProfile(FName(*MenuName), NoOrphanTabsProfile)->AddSection(NAME_None)->Visibility = ECustomizedToolMenuVisibility::Hidden;
			}
			UToolMenuProfileContext* ProfileContext = NewObject<UToolMenuProfileContext>();
			ProfileContext->ActiveProfiles.Add(NoOrphanTabsProfile);
			MenuContext.AddObject(ProfileContext);
		}
		return ToolMenus->GenerateWidget(ToolMenus->GenerateMenu(FName(*MenuName), MenuContext));
	});
}

} // namespace UE::A2UI
