// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "A2UIManifestSurfaceProvider.h"
#include "A2UINavigation.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaceTabs.h"
#include "A2UISurfaces.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "DirectoryWatcherModule.h"
#include "Editor.h"
#include "HAL/IConsoleManager.h"
#include "IA2UIEditorModule.h"
#include "IDirectoryWatcher.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FA2UIEditorModule : public IA2UIEditorModule
{
public:
	virtual void StartupModule() override
	{
		UE::A2UI::FA2UIDataModel::RegisterFunction(TEXT("python"), &UE::A2UI::EvaluatePythonFunction);
		UE::A2UI::RegisterNavigateAction();
		PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FA2UIEditorModule::Start);
		ProviderRegisteredHandle = UE::A2UI::OnSurfaceProviderRegistered().AddRaw(this, &FA2UIEditorModule::HandleProviderRegistered);
		ProviderUnregisteredHandle = UE::A2UI::OnSurfaceProviderUnregistered().AddRaw(this, &FA2UIEditorModule::HandleProviderUnregistered);
	}

	virtual void ShutdownModule() override
	{
		UE::A2UI::FA2UIDataModel::UnregisterFunction(TEXT("python"));
		UE::A2UI::UnregisterNavigateAction();
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		FEditorDelegates::PostUndoRedo.Remove(UndoRedoHandle);
		UE::A2UI::OnSurfaceProviderRegistered().Remove(ProviderRegisteredHandle);
		UE::A2UI::OnSurfaceProviderUnregistered().Remove(ProviderUnregisteredHandle);
		Tabs.Stop();
		for (const TSharedRef<UE::A2UI::FA2UIManifestSurfaceProvider>& Provider : ManifestProviders)
		{
			UE::A2UI::UnregisterSurfaceProvider(Provider->GetSurfaceId());
		}
		ManifestProviders.Reset();
		for (IConsoleObject* Command : ManifestCommands)
		{
			IConsoleManager::Get().UnregisterConsoleObject(Command);
		}
		ManifestCommands.Reset();
		if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
		{
			for (const TPair<FName, FLayoutWatch>& Watch : LayoutWatches)
			{
				DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Watch.Value.Directory, Watch.Value.Handle);
			}
		}
		LayoutWatches.Reset();
	}

	virtual void RegisterSurfaceProvider(const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider) override
	{
		UE::A2UI::RegisterSurfaceProvider(Provider);
	}

	virtual void UnregisterSurfaceProvider(FName SurfaceId) override
	{
		UE::A2UI::UnregisterSurfaceProvider(SurfaceId);
	}

	virtual TSharedPtr<UE::A2UI::IA2UISurfaceProvider> FindSurfaceProvider(FName SurfaceId) const override
	{
		return UE::A2UI::FindSurfaceProvider(SurfaceId);
	}

	virtual TArray<TSharedRef<UE::A2UI::IA2UISurfaceProvider>> GetSurfaceProviders() const override
	{
		return UE::A2UI::GetSurfaceProviders();
	}

	virtual void NotifySurfaceDataChanged() override
	{
		UE::A2UI::NotifySurfaceDataChanged();
	}

	virtual void NotifyKeysChanged(const TArray<FString>& Keys) override
	{
		UE::A2UI::NotifyKeysChanged(Keys);
	}

	virtual void OpenSurface(FName SurfaceId, const FString& Key) override
	{
		Tabs.OpenEditor(SurfaceId, Key);
	}

	virtual void SetSurfaceEditorOpener(FName SurfaceId, FSurfaceEditorOpener Opener) override
	{
		Tabs.SetEditorOpener(SurfaceId, MoveTemp(Opener));
	}

	virtual void RegisterComponent(FName ComponentType, UE::A2UI::FA2UIComponentBuilder Builder) override
	{
		RegisteredComponents.Add(ComponentType, MoveTemp(Builder));
	}

	virtual void UnregisterComponent(FName ComponentType) override
	{
		RegisteredComponents.Remove(ComponentType);
	}

	virtual void SetSurfaceComponents(FName SurfaceId, FSurfaceComponentRegistrar Registrar) override
	{
		if (Registrar)
		{
			SurfaceComponentRegistrars.Add(SurfaceId, MoveTemp(Registrar));
		}
		else
		{
			SurfaceComponentRegistrars.Remove(SurfaceId);
		}
	}

	virtual void BuildSurfaceCatalog(UE::A2UI::FA2UICatalog& Catalog, const UE::A2UI::IA2UISurfaceProvider* Provider) const override
	{
		UE::A2UI::FA2UICatalog::RegisterBasicComponents(Catalog);
		UE::A2UI::RegisterEditorComponents(Catalog);
		for (const TPair<FName, UE::A2UI::FA2UIComponentBuilder>& Component : RegisteredComponents)
		{
			Catalog.Register(Component.Key, Component.Value);
		}
		if (Provider != nullptr)
		{
			Provider->RegisterComponents(Catalog);
			if (const FSurfaceComponentRegistrar* Registrar = SurfaceComponentRegistrars.Find(Provider->GetSurfaceId()))
			{
				(*Registrar)(Catalog);
			}
		}
	}

	virtual uint64 GetRevision() const override
	{
		return UE::A2UI::GetModelRevision();
	}

	virtual FSimpleMulticastDelegate& OnSurfaceLayoutChanged() override
	{
		return UE::A2UI::OnSurfaceLayoutChanged();
	}

	virtual FSimpleMulticastDelegate& OnSurfaceDataChanged() override
	{
		return UE::A2UI::OnSurfaceDataChanged();
	}

private:
	struct FLayoutWatch
	{
		FString Directory;
		FDelegateHandle Handle;
	};

	void Start()
	{
		bStarted = true;
		UndoRedoHandle = FEditorDelegates::PostUndoRedo.AddLambda([](TConstArrayView<UObject*>)
		{
			UE::A2UI::NotifySurfaceDataChanged();
		});
		Tabs.Start();
		for (const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider : UE::A2UI::GetSurfaceProviders())
		{
			PrepareProvider(*Provider);
		}
		LoadManifestSurfaces();
	}

	// [A2UIEditor] +Surfaces=(Plugin="Name",Path="Relative/Folder") in the Editor ini; Path is relative to the plugin, or to the project when Plugin is absent.
	void LoadManifestSurfaces()
	{
		TArray<FString> Entries;
		GConfig->GetArray(TEXT("A2UIEditor"), TEXT("Surfaces"), Entries, GEditorIni);
		for (const FString& Entry : Entries)
		{
			FString PluginName;
			FString Path;
			FParse::Value(*Entry, TEXT("Plugin="), PluginName);
			FParse::Value(*Entry, TEXT("Path="), Path);
			FString Directory;
			if (PluginName.IsEmpty())
			{
				Directory = FPaths::ProjectDir() / Path;
			}
			else if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName))
			{
				Directory = Plugin->GetBaseDir() / Path;
			}
			else
			{
				UE_LOGF(LogA2UIEditor, Warning, "A2UI surface entry '%ls' names a plugin that is not enabled.", *Entry);
				continue;
			}

			FString Error;
			const TSharedPtr<UE::A2UI::FA2UIManifestSurfaceProvider> Provider = UE::A2UI::FA2UIManifestSurfaceProvider::Load(Directory, Error);
			if (!Provider.IsValid())
			{
				UE_LOGF(LogA2UIEditor, Warning, "A2UI surface entry '%ls' was not loaded: %ls", *Entry, *Error);
				continue;
			}
			if (UE::A2UI::FindSurfaceProvider(Provider->GetSurfaceId()).IsValid())
			{
				UE_LOGF(LogA2UIEditor, Warning, "A2UI surface '%ls' from '%ls' is already registered; skipped.", *Provider->GetSurfaceId().ToString(), *Entry);
				continue;
			}

			ManifestProviders.Add(Provider.ToSharedRef());
			UE::A2UI::RegisterSurfaceProvider(Provider.ToSharedRef());
			RegisterOpenCommand(*Provider);
		}
	}

	void RegisterOpenCommand(const UE::A2UI::FA2UIManifestSurfaceProvider& Provider)
	{
		const FString& CommandName = Provider.GetConsoleCommand();
		if (CommandName.IsEmpty())
		{
			return;
		}
		if (IConsoleManager::Get().FindConsoleObject(*CommandName) != nullptr)
		{
			UE_LOGF(LogA2UIEditor, Warning, "A2UI surface '%ls' names console command '%ls', which is already registered; skipped.", *Provider.GetSurfaceId().ToString(), *CommandName);
			return;
		}

		const FName SurfaceId = Provider.GetSurfaceId();
		ManifestCommands.Add(IConsoleManager::Get().RegisterConsoleCommand(
			*CommandName,
			*FString::Printf(TEXT("Opens the %s on a key: %s <%s>"), *Provider.GetDisplayName().ToString(), *CommandName, *Provider.GetKeyField()),
			FConsoleCommandWithArgsDelegate::CreateLambda([SurfaceId](const TArray<FString>& Args)
			{
				if (IA2UIEditorModule::IsAvailable())
				{
					IA2UIEditorModule::Get().OpenSurface(SurfaceId, Args.IsEmpty() ? FString() : Args[0]);
				}
			})));
	}

	void PrepareProvider(const UE::A2UI::IA2UISurfaceProvider& Provider)
	{
		UE::A2UI::LoadPersistedSurfaces(Provider, UE::A2UI::GetPersistedSurfaceDirectory(Provider.GetSurfaceId()));
		WatchDefaultLayout(Provider);
	}

	void HandleProviderRegistered(const TSharedRef<UE::A2UI::IA2UISurfaceProvider>& Provider)
	{
		if (bStarted)
		{
			PrepareProvider(*Provider);
			Tabs.AddProvider(Provider);
		}
	}

	void HandleProviderUnregistered(FName SurfaceId)
	{
		Tabs.RemoveProvider(SurfaceId);
		FLayoutWatch Watch;
		if (LayoutWatches.RemoveAndCopyValue(SurfaceId, Watch))
		{
			if (FDirectoryWatcherModule* DirectoryWatcher = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher")))
			{
				DirectoryWatcher->Get()->UnregisterDirectoryChangedCallback_Handle(Watch.Directory, Watch.Handle);
			}
		}
	}

	void WatchDefaultLayout(const UE::A2UI::IA2UISurfaceProvider& Provider)
	{
		const FString Filename = Provider.GetDefaultLayoutFilename();
		if (Filename.IsEmpty() || LayoutWatches.Contains(Provider.GetSurfaceId()))
		{
			return;
		}

		const FName SurfaceId = Provider.GetSurfaceId();
		FLayoutWatch& Watch = LayoutWatches.Add(SurfaceId);
		Watch.Directory = FPaths::GetPath(Filename);
		FDirectoryWatcherModule& DirectoryWatcher = FModuleManager::LoadModuleChecked<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
		DirectoryWatcher.Get()->RegisterDirectoryChangedCallback_Handle(Watch.Directory, IDirectoryWatcher::FDirectoryChanged::CreateLambda([Filename, SurfaceId](const TArray<FFileChangeData>& Changes)
		{
			for (const FFileChangeData& Change : Changes)
			{
				if (FPaths::IsSamePath(Change.Filename, Filename))
				{
					if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId))
					{
						UE::A2UI::ReloadDefaultLayout(*Provider);
					}
					return;
				}
			}
		}), Watch.Handle);
	}

	TArray<TSharedRef<UE::A2UI::FA2UIManifestSurfaceProvider>> ManifestProviders;
	TArray<IConsoleObject*> ManifestCommands;
	UE::A2UI::FA2UISurfaceTabs Tabs;
	TMap<FName, FLayoutWatch> LayoutWatches;
	FDelegateHandle PostEngineInitHandle;
	FDelegateHandle UndoRedoHandle;
	FDelegateHandle ProviderRegisteredHandle;
	FDelegateHandle ProviderUnregisteredHandle;
	TMap<FName, UE::A2UI::FA2UIComponentBuilder> RegisteredComponents;
	TMap<FName, FSurfaceComponentRegistrar> SurfaceComponentRegistrars;
	bool bStarted = false;
};

IMPLEMENT_MODULE(FA2UIEditorModule, A2UIEditor)
