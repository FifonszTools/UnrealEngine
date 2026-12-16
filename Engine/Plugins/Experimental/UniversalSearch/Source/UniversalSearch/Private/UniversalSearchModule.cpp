// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UniversalSearchModule.h"

#include "UniversalSearchSettings.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Interfaces/IMainFrameModule.h"
#include "ISettingsModule.h"
#include "SearchProviderFactory.h"
#include "Framework/Application/SlateApplication.h"
#include "UI/SearchPalette.h"
#include "UniversalSearchCommands.h"

#define LOCTEXT_NAMESPACE "UniversalSearchModule"

void USearchProviderContainer::Initialize()
{
	UClass* BaseFactoryType = UUniversalSearchProviderFactory::StaticClass();
	TArray<UClass*> SearchProviderClasses;
	GetDerivedClasses(BaseFactoryType, SearchProviderClasses);
	SearchProviders.Reserve(SearchProviderClasses.Num());

	for (UClass* SearchProviderClass : SearchProviderClasses)
	{
		UClass* FactoryClass = Cast<UClass>(SearchProviderClass);
		if (!FactoryClass->HasAnyClassFlags(CLASS_Abstract) && FactoryClass->IsChildOf(BaseFactoryType)
			&& FactoryClass->GetDefaultObject<UUniversalSearchProviderFactory>()->IsEnabled())
		{
			UUniversalSearchProviderFactory* SearchProvider = NewObject<UUniversalSearchProviderFactory>(
				this, FactoryClass, FName(TEXT("UniversalSearch_SearchProvider"), SearchProviders.Num()), EObjectFlags::RF_Transient);
			SearchProvider->Initialize();
			SearchProviders.Emplace(SearchProvider);
		}
	}
}

TArrayView<TObjectPtr<UUniversalSearchProviderFactory>> USearchProviderContainer::GetProviders()
{
	return SearchProviders;
}

void FUniversalSearchModule::StartupModule()
{
	// Load the dependent TypedElementFramework module (holding TypedElementRegistry) here so that it is guaranteed to be available in Shutdown
	// and it is shutdown AFTER FUniversalSearchModule
	FModuleManager::Get().LoadModule(TEXT("TypedElementFramework"));

	IMainFrameModule::Get().OnMainFrameCreationFinished().AddRaw(this, &FUniversalSearchModule::SetupMainWindowIntegrations);

	// Setup the editor settings;
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
	{
		// automation
		SettingsModule->RegisterSettings("Editor", "Plugins", "Universal Search",
			LOCTEXT("SettingsName", "Universal Search"),
			LOCTEXT("SettingsDescription", "Configuration options for the universal search."),
			GetMutableDefault<UUniversalSearchSettings>()
		);
	}

	PaletteCommand = MakeUnique<FAutoConsoleCommand>(
		TEXT("UniversalSearch.Palette"),
		TEXT("Opens or closes the Universal Search palette."),
		FConsoleCommandDelegate::CreateLambda([this]() { TogglePalette(); }));

	// The main frame's list handles the keys nothing else did, in every editor window.
	UE::UniversalSearch::FUniversalSearchCommands::Register();
	IMainFrameModule::Get().GetMainFrameCommandBindings()->MapAction(
		UE::UniversalSearch::FUniversalSearchCommands::Get().OpenSearch,
		FExecuteAction::CreateLambda([this]() { TogglePalette(); }),
		FCanExecuteAction::CreateLambda([this]() { return SearchProviders != nullptr; }));

	bInitialized = true;
}

void FUniversalSearchModule::ShutdownModule()
{
	if (bInitialized)
	{
		bInitialized = false;

		ToolbarIntegration.Shutdown();
		PaletteCommand.Reset();

		if (UE::UniversalSearch::FUniversalSearchCommands::IsRegistered())
		{
			if (IMainFrameModule* MainFrameModule = FModuleManager::GetModulePtr<IMainFrameModule>("MainFrame"))
			{
				MainFrameModule->GetMainFrameCommandBindings()->UnmapAction(UE::UniversalSearch::FUniversalSearchCommands::Get().OpenSearch);
			}
			UE::UniversalSearch::FUniversalSearchCommands::Unregister();
		}

		if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings"))
		{
			SettingsModule->UnregisterSettings("Editor", "Plugins", "Universal Search");
		}
	}
}

void FUniversalSearchModule::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(SearchProviders);
}

FString FUniversalSearchModule::GetReferencerName() const
{
	return TEXT("Universal Search");
}

void FUniversalSearchModule::SetupMainWindowIntegrations(TSharedPtr<SWindow> ParentWindow, bool bIsRunningStartupDialog)
{
	SearchProviders = NewObject<USearchProviderContainer>();
	SearchProviders->Initialize();

	ToolbarIntegration.Initialize();
}

bool FUniversalSearchModule::TogglePalette()
{
	if (!SearchProviders)
	{
		return false;
	}
	return UE::UniversalSearch::UI::SSearchPalette::Toggle(SearchProviders->GetProviders());
}

#undef LOCTEXT_NAMESPACE
	
IMPLEMENT_MODULE(FUniversalSearchModule, UniversalSearch)