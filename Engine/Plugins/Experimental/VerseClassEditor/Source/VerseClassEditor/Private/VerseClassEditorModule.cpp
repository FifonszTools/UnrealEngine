// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorModule.h"

#include "A2UIFeatures.h"
#include "A2UINavigation.h"
#include "A2UISurfaceProvider.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "DataStorage/Features.h"
#include "Documents/VerseSourceDocumentSubsystem.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Engine.h"
#include "Features/IModularFeatures.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "IA2UIEditorModule.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "SVerseClassEditor.h"
#include "Settings/EditorStyleSettings.h"
#include "TedsNavigationContextController.h"
#include "TedsNavigationContextModule.h"
#include "Templates/UniquePtr.h"
#include "VerseClassEditorComponents.h"
#include "VerseClassEditorData.h"
#include "VerseClassEditorMenus.h"
#include "VerseClassEditorStyle.h"
#include "VerseContentBrowserClassOpener.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"

namespace VerseClassEditorModulePrivate
{
	const FName ModuleName("VerseClassEditor");

	class FContentBrowserClassOpener final : public IVerseContentBrowserClassOpener
	{
	public:
		virtual void OpenClass(const FString& VersePath) override
		{
			FVerseClassEditorModule::Get().OpenEditor(VersePath, UE::VerseClassEditor::EOpenMode::NewTab);
		}
	};

	FContentBrowserClassOpener ContentBrowserClassOpener;

	FName MakeStatusBarName()
	{
		static const FName BaseName("VerseClassEditor.StatusBar");
		static uint32 StatusBarCount = 0;
		return FName(BaseName, ++StatusBarCount);
	}
}

void FVerseClassEditorModule::StartupModule()
{
	FVerseClassEditorStyle::Register();

	// The editor is the surface's features and spaces: a factory per feature file, and the space files as spaces.
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VerseClassEditor")))
	{
		const FString SurfaceDirectory = Plugin->GetBaseDir() / TEXT("Resources/A2UISurfaces/VerseClass");
		UE::A2UIFeatures::RegisterSurface(UE::VerseClassEditor::SurfaceId, SurfaceDirectory / TEXT("Features"), SurfaceDirectory / TEXT("Spaces"));
	}

	// The plugin depends on A2UIEditor, whose module has loaded by now.
	{
		IA2UIEditorModule::Get().SetSurfaceEditorOpener(UE::VerseClassEditor::SurfaceId, [this](const FString& Key)
		{
			OpenEditor(Key);
		});
		IA2UIEditorModule::Get().SetSurfaceComponents(UE::VerseClassEditor::SurfaceId, &UE::VerseClassEditor::RegisterComponents);
	}

	// Links navigate to classes no tab views yet, built or only in the code model.
	ClassTargetProvider = MakeShared<UE::VerseClassEditor::FClassTargetProvider>();
	UE::Editor::DataStorage::NavigationContext::FTedsNavigationContextModule::GetChecked().RegisterTargetProvider(ClassTargetProvider.ToSharedRef());

	IModularFeatures::Get().RegisterModularFeature(IVerseContentBrowserClassOpener::GetModularFeatureName(), &VerseClassEditorModulePrivate::ContentBrowserClassOpener);

	// A navigation no navigation context runs, such as a2ui_action's or a console script's, opens a tab of its own.
	UE::A2UI::RegisterFallbackNavigator(FallbackNavigatorName, [this](const FString& Path, FString& OutError)
	{
		return NavigateInNewEditor(Path, OutError);
	});

	if (GEngine != nullptr && GEngine->IsInitialized())
	{
		WatchCodeModel();
	}
	else
	{
		PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FVerseClassEditorModule::WatchCodeModel);
	}
}

void FVerseClassEditorModule::ShutdownModule()
{
	IModularFeatures::Get().UnregisterModularFeature(IVerseContentBrowserClassOpener::GetModularFeatureName(), &VerseClassEditorModulePrivate::ContentBrowserClassOpener);
	UE::A2UI::UnregisterFallbackNavigator(FallbackNavigatorName);
	if (ClassTargetProvider.IsValid())
	{
		if (UE::Editor::DataStorage::NavigationContext::FTedsNavigationContextModule* NavigationModule = FModuleManager::GetModulePtr<UE::Editor::DataStorage::NavigationContext::FTedsNavigationContextModule>(TEXT("TedsNavigationContext")))
		{
			NavigationModule->UnregisterTargetProvider(ClassTargetProvider.ToSharedRef());
		}
		ClassTargetProvider.Reset();
	}

	FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
	if (UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
		CodeModel.Event().OnModelChanged().Remove(ModelChangedHandle);
		CodeModel.Event().OnModelEdited().Remove(ClassEditedHandle);
		CodeModel.Event().OnClassSaved().Remove(ClassSavedHandle);
	}

	// Closing a tab calls back into OnTabClosed, so the tabs are taken out of the list first.
	const TArray<FOpenEditor> Closing = MoveTemp(Editors);
	Editors.Reset();
	for (const FOpenEditor& Editor : Closing)
	{
		if (const TSharedPtr<SDockTab> Tab = Editor.MajorTab.Pin())
		{
			Tab->RequestCloseTab();
		}
	}

	if (IA2UIEditorModule::IsAvailable())
	{
		IA2UIEditorModule::Get().SetSurfaceEditorOpener(UE::VerseClassEditor::SurfaceId, nullptr);
		IA2UIEditorModule::Get().SetSurfaceComponents(UE::VerseClassEditor::SurfaceId, nullptr);
	}

	UE::A2UIFeatures::UnregisterSurface(UE::VerseClassEditor::SurfaceId);
	UE::VerseClassEditor::Menus::UnregisterMenus();

	FVerseClassEditorStyle::Unregister();
}

FVerseClassEditorModule& FVerseClassEditorModule::Get()
{
	return FModuleManager::GetModuleChecked<FVerseClassEditorModule>(VerseClassEditorModulePrivate::ModuleName);
}

bool FVerseClassEditorModule::IsAvailable()
{
	return FModuleManager::Get().IsModuleLoaded(VerseClassEditorModulePrivate::ModuleName);
}

void FVerseClassEditorModule::NotifySurfaceDataChanged()
{
	if (IA2UIEditorModule::IsAvailable())
	{
		IA2UIEditorModule::Get().NotifySurfaceDataChanged();
	}
}

void FVerseClassEditorModule::WatchCodeModel()
{
	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (Subsystem == nullptr)
	{
		return;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();

	ModelChangedHandle = CodeModel.Event().OnModelChanged().AddStatic(&FVerseClassEditorModule::NotifySurfaceDataChanged);
	ClassEditedHandle = CodeModel.Event().OnModelEdited().AddLambda([](const UE::Core::FVersePath&)
	{
		NotifySurfaceDataChanged();
	});
	ClassSavedHandle = CodeModel.Event().OnClassSaved().AddLambda([](const UE::Core::FVersePath& VersePath)
	{
		// A save from the model writes the class's file under the document the Code tab shows.
		const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		UVerseSourceDocumentSubsystem* Documents = UVerseSourceDocumentSubsystem::Get();
		if (CodeModelSubsystem != nullptr && Documents != nullptr)
		{
			const FString FilePath = CodeModelSubsystem->GetCodeModel().Source().GetClassSourceFilePath(VersePath);
			if (!FilePath.IsEmpty())
			{
				Documents->NotifyFileWritten(FilePath);
			}
		}
		NotifySurfaceDataChanged();
	});
}

TSharedPtr<SVerseClassEditor> FVerseClassEditorModule::FindEditorToShowIn() const
{
	const TSharedPtr<SWindow> ActiveWindow = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetActiveTopLevelWindow() : nullptr;
	TSharedPtr<SVerseClassEditor> Fallback;
	for (const FOpenEditor& Open : Editors)
	{
		const TSharedPtr<SVerseClassEditor> Editor = Open.Editor.Pin();
		const TSharedPtr<SDockTab> Tab = Open.MajorTab.Pin();
		if (!Editor.IsValid() || !Tab.IsValid())
		{
			continue;
		}

		if (ActiveWindow.IsValid() && Tab->IsForeground() && Tab->GetParentWindow() == ActiveWindow)
		{
			return Editor;
		}
		Fallback = Editor;
	}
	return Fallback;
}

void FVerseClassEditorModule::OpenEditor(const FString& Key, UE::VerseClassEditor::EOpenMode Mode)
{
	Editors.RemoveAll([](const FOpenEditor& Open)
	{
		return !Open.Editor.IsValid() || !Open.MajorTab.IsValid();
	});

	TSharedPtr<SVerseClassEditor> Editor = Mode == UE::VerseClassEditor::EOpenMode::ReuseTab ? FindEditorToShowIn() : nullptr;
	if (!Editor.IsValid())
	{
		Editor = OpenNewEditor();
		if (!Editor.IsValid())
		{
			return;
		}
	}

	if (!Key.IsEmpty())
	{
		Editor->ShowClass(Key);
	}

	BringToFront(Editor.ToSharedRef());
}

bool FVerseClassEditorModule::NavigateInNewEditor(const FString& Path, FString& OutError)
{
	using namespace UE::Editor::DataStorage;

	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!Storage)
	{
		OutError = TEXT("The editor data storage is not available.");
		return false;
	}

	const RowHandle TargetRow = NavigationContext::ResolveTarget(Storage, InvalidRowHandle, NavigationContext::GetPathInfo(Path));
	if (!Storage->IsRowAvailable(TargetRow))
	{
		OutError = FString::Printf(TEXT("Nothing is at '%s' to navigate to."), *Path);
		return false;
	}

	Editors.RemoveAll([](const FOpenEditor& Open)
	{
		return !Open.Editor.IsValid() || !Open.MajorTab.IsValid();
	});
	const TSharedPtr<SVerseClassEditor> Editor = OpenNewEditor();
	if (!Editor.IsValid() || !Storage->IsRowAvailable(Editor->GetContextRow()))
	{
		OutError = TEXT("Could not open a Verse Class Editor tab.");
		return false;
	}

	NavigationContext::FNavigationController Controller(Storage, Editor->GetContextRow());
	if (!Storage->IsRowAvailable(Controller.NavigateTo(NavigationContext::FNavigateArgs{ .TargetRow = TargetRow })))
	{
		OutError = FString::Printf(TEXT("Could not navigate to '%s'."), *Path);
		return false;
	}
	BringToFront(Editor.ToSharedRef());
	return true;
}

void FVerseClassEditorModule::BringToFront(const TSharedRef<SVerseClassEditor>& Editor)
{
	// Used last from now on.
	const int32 Index = Editors.IndexOfByPredicate([&Editor](const FOpenEditor& Open) { return Open.Editor == Editor; });
	if (Index == INDEX_NONE)
	{
		return;
	}

	if (Index != Editors.Num() - 1)
	{
		const FOpenEditor Moved = Editors[Index];
		Editors.RemoveAt(Index);
		Editors.Add(Moved);
	}

	if (const TSharedPtr<SDockTab> Tab = Editors.Last().MajorTab.Pin())
	{
		Tab->ActivateInParent(ETabActivationCause::SetDirectly);
		Tab->DrawAttention();
		if (const TSharedPtr<SWindow> Window = Tab->GetParentWindow())
		{
			Window->BringToFront();
		}
	}
}

TSharedPtr<SVerseClassEditor> FVerseClassEditorModule::OpenNewEditor()
{
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = IA2UIEditorModule::IsAvailable()
		? IA2UIEditorModule::Get().FindSurfaceProvider(UE::VerseClassEditor::SurfaceId)
		: nullptr;
	if (!Provider.IsValid())
	{
		return nullptr;
	}

	const TSharedRef<SDockTab> Tab = SNew(SDockTab)
		.TabRole(ETabRole::MajorTab)
		.ContentPadding(0.0f)
		.OnTabClosed_Lambda([this](TSharedRef<SDockTab> ClosedTab)
		{
			Editors.RemoveAll([&ClosedTab](const FOpenEditor& Open)
			{
				return !Open.MajorTab.IsValid() || Open.MajorTab.Pin() == ClosedTab;
			});
		});
	Tab->SetTabIcon(Provider->GetIcon().GetIcon());
	FGlobalTabmanager::Get()->SetStatusBarNameForTab(Tab, VerseClassEditorModulePrivate::MakeStatusBarName());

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

	// Made once the tab is in its window, so the panes' floating tabs have a window to belong to.
	const TSharedRef<SVerseClassEditor> Editor = SNew(SVerseClassEditor, Tab).Provider(Provider);
	Tab->SetLabel(TAttribute<FText>::CreateSP(&Editor.Get(), &SVerseClassEditor::GetTitle));
	Tab->SetContent(Editor);
	Editors.Add(FOpenEditor{ Editor, Tab });
	return Editor;
}

IMPLEMENT_MODULE(FVerseClassEditorModule, VerseClassEditor)
