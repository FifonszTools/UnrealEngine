// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaces.h"
#include "A2UIVerseBindings.h"
#include "A2UIVerseLayout.h"
#include "A2UIVerseSurfaceProvider.h"
#include "Containers/Set.h"
#include "DirectoryWatcherModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "IA2UIEditorModule.h"
#include "IDirectoryWatcher.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

#define LOCTEXT_NAMESPACE "A2UIVerseModule"

namespace UE::A2UI::VerseModulePrivate
{

static const FName LayoutSurfaceId = TEXT("verse_layout");

/** The scope a Verse class surface's script actions run in: a manifest names it with "actionScope". */
static const FName ClassActionScopeId = TEXT("verse_class");

static TSharedPtr<FVerseCodeModelTransactionContext> GetEditorTransactions()
{
	const UVerseCodeModelTransactionSubsystem* Subsystem = UVerseCodeModelTransactionSubsystem::Get();
	return Subsystem != nullptr ? Subsystem->GetEditorTransactions().Pin() : nullptr;
}

/** A stock action on any surface: the layout's bindings on a Verse layout surface, else paths and library shapes on the key's class, or on the context's classPath. */
static FString RunStockAction(const FString& ActionName, const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
{
	if (FVerseLayoutSurfaceProvider* VerseProvider = FVerseLayoutSurfaceProvider::FindInstance(Provider))
	{
		return VerseProvider->RunStockAction(Key, ActionName, Context);
	}

	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetEditorTransactions();
	if (!Transactions.IsValid())
	{
		return TEXT("There is no code model to edit.");
	}
	// A surface whose key is not the class edited (the state machine editor's key is the machine) names the class.
	FString ClassPath;
	if (!Context.TryGetStringField(TEXT("classPath"), ClassPath) || ClassPath.IsEmpty())
	{
		ClassPath = Key;
	}
	FVerseLayoutErrors Unshown;
	return FVerseLayoutBindings::RunAction(Transactions.ToSharedRef(), MakeVersePath(ClassPath), nullptr, ActionName, Context, Unshown);
}

static void RunInClassScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action)
{
	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = GetEditorTransactions();
	if (!Transactions.IsValid())
	{
		Action();
		return;
	}

	// A keyless action, such as a menu's open script, is on no class: an empty key is no path to complain about.
	FVerseEditScope Scope(Transactions.ToSharedRef(), Key.IsEmpty() ? UE::Core::FVersePath() : MakeVersePath(Key), Description);
	// A tool call the script catches is refused alone; only the script raising puts the action back.
	Scope.ContainNestedFailures();
	if (!Action())
	{
		Scope.Fail(LOCTEXT("ScriptRaised", "The script raised; its edits were put back."));
	}
}

} // namespace UE::A2UI::VerseModulePrivate

/**
 * Verse for the A2UI editor: the stock `verse.*` actions, the `verse_class` action scope, the relay of the editor's
 * code model events per class, and the `verse_layout` surface drawn from layout files beside the Verse source.
 */
class FA2UIVerseModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		using namespace UE::A2UI;
		using namespace UE::A2UI::VerseModulePrivate;

		for (const FString& ActionName : FVerseLayoutBindings::GetActionNames())
		{
			RegisterNativeAction(ActionName, [ActionName](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
			{
				return RunStockAction(ActionName, Provider, Key, Context);
			});
		}
		RegisterActionScope(ClassActionScopeId, &RunInClassScope);

		if (GEngine != nullptr && GEngine->IsInitialized())
		{
			Start();
		}
		else
		{
			PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FA2UIVerseModule::Start);
		}
		// Not OnEnginePreExit: the editor's subsystems, the code model the relay listens to among them, are gone by then.
		PreExitHandle = FEditorDelegates::OnEditorPreExit.AddRaw(this, &FA2UIVerseModule::Stop);

		OpenCommand = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("A2UIVerse.Open"),
			TEXT("Opens the Verse class layout surface on a class: A2UIVerse.Open /project/module/class"),
			FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				if (IA2UIEditorModule::IsAvailable())
				{
					IA2UIEditorModule::Get().OpenSurface(LayoutSurfaceId, Args.IsEmpty() ? FString() : Args[0]);
				}
			}));
	}

	virtual void ShutdownModule() override
	{
		using namespace UE::A2UI;

		IConsoleManager::Get().UnregisterConsoleObject(OpenCommand);
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		FEditorDelegates::OnEditorPreExit.Remove(PreExitHandle);
		Stop();
		for (const FString& ActionName : FVerseLayoutBindings::GetActionNames())
		{
			UnregisterNativeAction(ActionName);
		}
		UnregisterActionScope(VerseModulePrivate::ClassActionScopeId);
	}

private:
	void Start()
	{
		using namespace UE::A2UI;
		using namespace UE::A2UI::VerseModulePrivate;

		UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("A2UIEditor"));
		if (Subsystem == nullptr || !Plugin.IsValid())
		{
			return;
		}

		Store = MakeShared<FVerseLayoutStore>(IVerseLayoutFiles::MakeDisk());
		Relay = MakeUnique<FVerseSurfaceRelay>(Subsystem->GetMutableCodeModel(), Store);
		Provider = MakeShared<FVerseLayoutSurfaceProvider>(LayoutSurfaceId, &GetEditorTransactions, Store.ToSharedRef(), Plugin->GetBaseDir() / TEXT("Resources/VerseLayout"));
		UE::A2UI::RegisterSurfaceProvider(Provider.ToSharedRef());
		DataChangedHandle = OnSurfaceDataChanged().AddRaw(this, &FA2UIVerseModule::WatchLayoutDirectories);
	}

	void Stop()
	{
		UE::A2UI::OnSurfaceDataChanged().Remove(DataChangedHandle);
		UnwatchLayoutDirectories();
		if (Provider.IsValid())
		{
			UE::A2UI::UnregisterSurfaceProvider(Provider->GetSurfaceId());
			Provider.Reset();
		}
		Relay.Reset();
		Store.Reset();
	}

	// A layout file reloads on save: the folders of the classes with an open surface are watched, so a new file is seen too.
	void WatchLayoutDirectories()
	{
		const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = UE::A2UI::VerseModulePrivate::GetEditorTransactions();
		FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
		if (!Transactions.IsValid() || DirectoryWatcher == nullptr || DirectoryWatcher->Get() == nullptr)
		{
			return;
		}

		for (const FString& Directory : CollectSourceDirectories(Transactions->GetCodeModel()))
		{
			if (WatchedDirectories.Contains(Directory) || !FPaths::DirectoryExists(Directory))
			{
				continue;
			}
			FDelegateHandle& Handle = WatchedDirectories.Add(Directory);
			DirectoryWatcher->Get()->RegisterDirectoryChangedCallback_Handle(Directory, IDirectoryWatcher::FDirectoryChanged::CreateLambda([](const TArray<FFileChangeData>& Changes)
			{
				for (const FFileChangeData& Change : Changes)
				{
					if (Change.Filename.EndsWith(UE::A2UI::FVerseLayoutStore::Extension))
					{
						UE::A2UI::NotifySurfaceDataChanged();
						return;
					}
				}
			}), Handle);
		}
	}

	TSet<FString> CollectSourceDirectories(const FVerseCodeModel& CodeModel) const
	{
		TSet<FString> Directories;
		for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Registered : UE::A2UI::GetSurfaceProviders())
		{
			if (UE::A2UI::FVerseLayoutSurfaceProvider::FindInstance(*Registered) == nullptr)
			{
				continue;
			}
			// The keys with a cached model are the classes open now; their folders and their supertypes' hold the files.
			TArray<FString> Keys;
			UE::A2UI::GetCachedKeys(Registered->GetSurfaceId(), Keys);
			TArray<UE::Core::FVersePath> Pending;
			for (const FString& Key : Keys)
			{
				Pending.Add(MakeVersePath(Key));
			}
			TSet<FString> Seen;
			while (!Pending.IsEmpty())
			{
				const UE::Core::FVersePath VersePath = Pending.Pop();
				bool bSeen = false;
				Seen.Add(VersePath.ToString(), &bSeen);
				const TSharedPtr<FVerseCodeModelClass> Class = bSeen ? nullptr : CodeModel.FindClass(VersePath).Pin();
				if (!Class.IsValid())
				{
					continue;
				}
				Directories.Add(FPaths::GetPath(UE::A2UI::FVerseLayoutStore::GetLayoutFilename(*Class)));
				for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
				{
					Pending.Add(Supertype.GetVersePath());
				}
			}
		}
		return Directories;
	}

	void UnwatchLayoutDirectories()
	{
		FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
		if (DirectoryWatcher != nullptr && DirectoryWatcher->Get() != nullptr)
		{
			for (const TPair<FString, FDelegateHandle>& Watch : WatchedDirectories)
			{
				DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Watch.Key, Watch.Value);
			}
		}
		WatchedDirectories.Reset();
	}

	TSharedPtr<UE::A2UI::FVerseLayoutStore> Store;
	TUniquePtr<UE::A2UI::FVerseSurfaceRelay> Relay;
	TSharedPtr<UE::A2UI::FVerseLayoutSurfaceProvider> Provider;
	TMap<FString, FDelegateHandle> WatchedDirectories;
	IConsoleObject* OpenCommand = nullptr;
	FDelegateHandle PostEngineInitHandle;
	FDelegateHandle PreExitHandle;
	FDelegateHandle DataChangedHandle;
};

IMPLEMENT_MODULE(FA2UIVerseModule, A2UIVerse)

#undef LOCTEXT_NAMESPACE
