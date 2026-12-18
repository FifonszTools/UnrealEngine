// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaceTabs.h"

#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Internationalization/Text.h"
#include "Misc/Attribute.h"
#include "SA2UISurfaceEditor.h"
#include "Settings/EditorStyleSettings.h"
#include "Templates/UniquePtr.h"
#include "ToolMenu.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "A2UISurfaceTabs"

namespace UE::A2UI
{

void FA2UISurfaceTabs::Start()
{
	if (!FSlateApplication::IsInitialized())
	{
		return;
	}

	bStarted = true;
	AliveToken = MakeShared<bool>(true);
	for (const TSharedRef<IA2UISurfaceProvider>& Provider : GetSurfaceProviders())
	{
		AddProvider(Provider);
	}
	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FA2UISurfaceTabs::RegisterMenus));
}

void FA2UISurfaceTabs::Stop()
{
	if (!bStarted)
	{
		return;
	}

	UToolMenus::UnRegisterStartupCallback(this);
	UToolMenus::UnregisterOwner(this);
	// Closing a tab calls back into OnTabClosed synchronously, so the windows are taken out of Entries first.
	const TMap<FName, FEntry> ClosingEntries = MoveTemp(Entries);
	Entries.Reset();
	AliveToken.Reset();
	bStarted = false;
	for (const TPair<FName, FEntry>& Entry : ClosingEntries)
	{
		CloseWindows(Entry.Value.OpenWindows);
	}
}

void FA2UISurfaceTabs::CloseWindows(const TArray<FOpenWindow>& OpenWindows)
{
	for (const FOpenWindow& OpenWindow : OpenWindows)
	{
		if (const TSharedPtr<SDockTab> OpenTab = OpenWindow.MajorTab.Pin())
		{
			OpenTab->RequestCloseTab();
		}
	}
}

void FA2UISurfaceTabs::AddProvider(const TSharedRef<IA2UISurfaceProvider>& Provider)
{
	const FName SurfaceId = Provider->GetSurfaceId();
	if (!bStarted || Entries.Contains(SurfaceId))
	{
		return;
	}

	Entries.Add(SurfaceId, FEntry{ Provider, FName(*(TEXT("A2UI.") + SurfaceId.ToString())) });
	if (UToolMenus::IsToolMenuUIEnabled() && UToolMenus::TryGet() != nullptr)
	{
		RegisterMenus();
	}
}

void FA2UISurfaceTabs::RemoveProvider(FName SurfaceId)
{
	FEntry* Entry = Entries.Find(SurfaceId);
	if (Entry == nullptr)
	{
		return;
	}

	if (Entry->bMenuRegistered)
	{
		if (UToolMenus* ToolMenus = UToolMenus::TryGet())
		{
			ToolMenus->RemoveEntry(Entry->Provider->GetMenuName(), Entry->Provider->GetMenuSection(), Entry->TabName);
		}
	}
	const TArray<FOpenWindow> OpenWindows = MoveTemp(Entry->OpenWindows);
	Entries.Remove(SurfaceId);
	CloseWindows(OpenWindows);
}

void FA2UISurfaceTabs::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);
	for (TPair<FName, FEntry>& Pair : Entries)
	{
		FEntry& Entry = Pair.Value;
		if (Entry.bMenuRegistered)
		{
			continue;
		}

		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(Entry.Provider->GetMenuName());
		if (Menu == nullptr)
		{
			continue;
		}

		const FName SurfaceId = Pair.Key;
		FToolMenuSection& Section = Menu->FindOrAddSection(Entry.Provider->GetMenuSection(), FText::FromName(Entry.Provider->GetMenuSection()));
		Section.AddMenuEntry(
			Entry.TabName,
			Entry.Provider->GetDisplayName(),
			FText::Format(LOCTEXT("MenuEntryToolTip", "Open the {0}, drawn natively from its A2UI layout"), Entry.Provider->GetDisplayName()),
			Entry.Provider->GetIcon(),
			FUIAction(FExecuteAction::CreateLambda([this, SurfaceId, WeakAlive = TWeakPtr<bool>(AliveToken)]()
			{
				if (WeakAlive.IsValid())
				{
					OpenEditor(SurfaceId);
				}
			})));
		Entry.bMenuRegistered = true;
	}
}

void FA2UISurfaceTabs::OpenEditor(FName SurfaceId, const FString& Key)
{
	FEntry* Entry = Entries.Find(SurfaceId);
	if (Entry == nullptr)
	{
		return;
	}

	const FString OpenScript = Entry->Provider->GetOpenScript();
	if (Key.IsEmpty() && !OpenScript.IsEmpty())
	{
		const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
		Context->SetStringField(TEXT("script"), OpenScript);
		FString Message;
		FString NewFieldName;
		RunSurfaceAction(*Entry->Provider, RunPythonActionName, *Context, Message, NewFieldName);
		UE_CLOGF(!Message.IsEmpty(), LogA2UIEditor, Warning, "%ls: %ls", *OpenScript, *Message);
		return;
	}

	if (const TFunction<void(const FString&)>* Opener = EditorOpeners.Find(SurfaceId); Opener && *Opener)
	{
		(*Opener)(Key);
		return;
	}

	Entry->OpenWindows.RemoveAll([](const FOpenWindow& OpenWindow)
	{
		return !OpenWindow.MajorTab.IsValid() || !OpenWindow.Editor.IsValid();
	});
	const FOpenWindow* Shown = Key.IsEmpty()
		? (Entry->OpenWindows.IsEmpty() ? nullptr : &Entry->OpenWindows.Last())
		: Entry->OpenWindows.FindByPredicate([&Key](const FOpenWindow& OpenWindow)
		{
			return OpenWindow.Editor.Pin()->GetShownKey() == Key;
		});
	if (Shown != nullptr)
	{
		const TSharedPtr<SDockTab> ShownTab = Shown->MajorTab.Pin();
		ShownTab->DrawAttention();
		if (const TSharedPtr<SWindow> ShownWindow = ShownTab->GetParentWindow())
		{
			ShownWindow->BringToFront();
		}
		return;
	}

	const TSharedRef<SDockTab> Tab = SNew(SDockTab)
		.TabRole(ETabRole::MajorTab)
		.ContentPadding(0.0f)
		.OnTabClosed_Lambda([this, SurfaceId, WeakAlive = TWeakPtr<bool>(AliveToken)](TSharedRef<SDockTab> ClosedTab)
		{
			if (!WeakAlive.IsValid())
			{
				return;
			}

			if (FEntry* ClosedEntry = Entries.Find(SurfaceId))
			{
				ClosedEntry->OpenWindows.RemoveAll([&ClosedTab](const FOpenWindow& OpenWindow)
				{
					return !OpenWindow.MajorTab.IsValid() || OpenWindow.MajorTab.Pin() == ClosedTab;
				});
			}
		});
	Tab->SetTabIcon(Entry->Provider->GetIcon().GetIcon());

	FName PlaceholderId = TEXT("StandaloneToolkit");
	TUniquePtr<FTabManager::FSearchPreference> SearchPreference;
	switch (GetDefault<UEditorStyleSettings>()->AssetEditorOpenLocation)
	{
	case EAssetEditorOpenLocation::NewWindow:
		SearchPreference = MakeUnique<FTabManager::FRequireClosedTab>();
		break;
	case EAssetEditorOpenLocation::MainWindow:
		PlaceholderId = TEXT("DockedToolkit");
		SearchPreference = MakeUnique<FTabManager::FLiveTabSearch>(TEXT("LevelEditor"));
		break;
	case EAssetEditorOpenLocation::ContentBrowser:
		PlaceholderId = TEXT("DockedToolkit");
		SearchPreference = MakeUnique<FTabManager::FLiveTabSearch>(TEXT("ContentBrowserTab1"));
		break;
	case EAssetEditorOpenLocation::LastDockedWindowOrMainWindow:
		SearchPreference = MakeUnique<FTabManager::FLastMajorOrNomadTab>(TEXT("LevelEditor"));
		break;
	case EAssetEditorOpenLocation::LastDockedWindowOrContentBrowser:
		SearchPreference = MakeUnique<FTabManager::FLastMajorOrNomadTab>(TEXT("ContentBrowserTab1"));
		break;
	default:
		SearchPreference = MakeUnique<FTabManager::FLastMajorOrNomadTab>(NAME_None);
		break;
	}
	FGlobalTabmanager::Get()->InsertNewDocumentTab(PlaceholderId, *SearchPreference, Tab);
	if (const TSharedPtr<SWindow> ParentWindow = Tab->GetParentWindow())
	{
		ParentWindow->BringToFront();
	}

	Entry = Entries.Find(SurfaceId);
	if (Entry == nullptr)
	{
		Tab->RequestCloseTab();
		return;
	}

	const TSharedRef<SA2UISurfaceEditor> Editor = SNew(SA2UISurfaceEditor, Tab, Tab->GetParentWindow())
		.Provider(Entry->Provider.ToSharedPtr())
		.Key(Key);
	Tab->SetLabel(TAttribute<FText>::CreateSP(&Editor.Get(), &SA2UISurfaceEditor::GetTitle));
	Tab->SetContent(Editor);
	Entry->OpenWindows.Add(FOpenWindow{ Editor, Tab });
}

void FA2UISurfaceTabs::SetEditorOpener(FName SurfaceId, TFunction<void(const FString&)> Opener)
{
	if (Opener)
	{
		EditorOpeners.Add(SurfaceId, MoveTemp(Opener));
	}
	else
	{
		EditorOpeners.Remove(SurfaceId);
	}
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
