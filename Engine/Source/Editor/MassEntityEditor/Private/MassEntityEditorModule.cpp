// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityEditorModule.h"

#include "Features/IModularFeatures.h"
#include "IRewindDebuggerTrackCreator.h"
#include "MassEditorStyle.h"
#include "MassSettings.h"
#include "MassSettingsDetails.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorDelegates.h"
#include "PropertyEditorModule.h"
#include "Trace/MassEntitiesContainerTrack.h"
#include "Trace/MassEntityTrack.h"
#if WITH_UNREAL_DEVELOPER_TOOLS
#include "Engine/World.h"
#include "Logging/MessageLog.h"
#include "Mass/Debugger.h"
#include "MassEntityEditor.h"
#include "MessageLogModule.h"
#endif // WITH_UNREAL_DEVELOPER_TOOLS

#define LOCTEXT_NAMESPACE "Mass"

IMPLEMENT_MODULE(FMassEntityEditorModule, MassEntityEditor)

void FMassEntityEditorModule::StartupModule()
{
	using namespace UE::Mass;

	MenuExtensibilityManager = MakeShareable(new FExtensibilityManager);
	ToolBarExtensibilityManager = MakeShareable(new FExtensibilityManager);

	FMassEntityEditorStyle::Initialize();

	SettingsClassName = UMassSettings::StaticClass()->GetFName();
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");

	// FMassSettingsDetails is the single layout for the aggregate Mass settings page; RegisterCustomClassLayout
	// keeps one callback per class name, so a competing registration would replace it without a diagnostic.
	// Mass modules extend the page through their UMassModuleSettings entry and property metadata (see
	// UE::Mass::ProcessorListMetadataKey) rather than registering their own UMassSettings layout.
	if (ensureMsgf(PropertyModule.GetClassNameToDetailLayoutNameMap().Contains(SettingsClassName) == false
		, TEXT("A details customization for %s is already registered; leaving it in place."), *SettingsClassName.ToString()))
	{
		PropertyModule.RegisterCustomClassLayout(SettingsClassName
			, FOnGetDetailCustomizationInstance::CreateStatic(&FMassSettingsDetails::MakeInstance));

		const FDetailLayoutCallback* RegisteredCallback = PropertyModule.GetClassNameToDetailLayoutNameMap().Find(SettingsClassName);
		if (ensureMsgf(RegisteredCallback != nullptr
			, TEXT("The %s layout is missing from the class layout map right after registration; the registration appears to have failed."), *SettingsClassName.ToString()))
		{
			RegisteredSettingsLayoutHandle = RegisteredCallback->DetailLayoutDelegate.GetHandle();
		}

		// rebuild any live details views so an already-open Mass settings page picks up the customization
		// (on reload, the previous shutdown's notify reverted such pages to the default presentation)
		PropertyModule.NotifyCustomizationModuleChanged();
	}

#if WITH_UNREAL_DEVELOPER_TOOLS
	FMessageLogModule& MessageLogModule = FModuleManager::LoadModuleChecked<FMessageLogModule>("MessageLog");
	FMessageLogInitializationOptions InitOptions;
	InitOptions.bShowPages = true;
	InitOptions.bShowFilters = true;
	MessageLogModule.RegisterLogListing(Editor::MessageLogPageName
		, FText::FromName(Editor::MessageLogPageName), InitOptions);

	OnWorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddStatic(&FMassEntityEditorModule::OnWorldCleanup);

	FModuleManager::Get().LoadModule("MassEntityDebugger");
	FModuleManager::Get().LoadModule("MassDeveloper");
#endif // WITH_UNREAL_DEVELOPER_TOOLS

	// RewindDebugger integration
	const TSharedRef<Trace::FEntityEventCache> SharedEntityCache = MakeShared<Trace::FEntityEventCache>();
	EntityTrackCreator = MakeUnique<Trace::FEntityTrackCreator>(SharedEntityCache);
	EntitiesTrackCreator = MakeUnique<Trace::FEntitiesContainerTrackCreator>(
		FName("MassEntitySubsystem"), FName("MassEntities"), SharedEntityCache);
	EditorEntitiesTrackCreator = MakeUnique<Trace::FEntitiesContainerTrackCreator>(
		FName("MassEntityEditorSubsystem"), FName("MassEditorEntities"), SharedEntityCache);

	IModularFeatures& ModularFeatures = IModularFeatures::Get();
	ModularFeatures.RegisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EntitiesTrackCreator.Get());
	ModularFeatures.RegisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EditorEntitiesTrackCreator.Get());
	ModularFeatures.RegisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EntityTrackCreator.Get());
}

void FMassEntityEditorModule::ShutdownModule()
{
	if (FPropertyEditorModule* PropertyModule = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
	{
		// unregistering goes by class name alone, so make sure the entry is still ours before removing it -
		// blindly unregistering would tear down whatever layout replaced this one. The stored handle needs its
		// own validity check: if this module never registered, invalid == invalid would match an unbound entry
		const FDetailLayoutCallback* RegisteredCallback = PropertyModule->GetClassNameToDetailLayoutNameMap().Find(SettingsClassName);
		if (RegisteredSettingsLayoutHandle.IsValid() && RegisteredCallback && RegisteredCallback->DetailLayoutDelegate.GetHandle() == RegisteredSettingsLayoutHandle)
		{
			PropertyModule->UnregisterCustomClassLayout(SettingsClassName);
		}

		// open views keep customization instances produced while our registration was live until they rebuild -
		// a hazard of this module unloading, not of who owns the map entry now (a later registration replaces
		// the entry without invalidating them) - so force the rebuild whenever this module ever registered
		if (RegisteredSettingsLayoutHandle.IsValid())
		{
			PropertyModule->NotifyCustomizationModuleChanged();
		}
	}

	IModularFeatures& ModularFeatures = IModularFeatures::Get();

	if (EntitiesTrackCreator.IsValid())
	{
		ModularFeatures.UnregisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EntitiesTrackCreator.Get());
	}

	if (EditorEntitiesTrackCreator.IsValid())
	{
		ModularFeatures.UnregisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EditorEntitiesTrackCreator.Get());
	}

	if (EntityTrackCreator.IsValid())
	{
		ModularFeatures.UnregisterModularFeature(RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName, EntityTrackCreator.Get());
	}

	EntitiesTrackCreator.Reset();
	EditorEntitiesTrackCreator.Reset();
	EntityTrackCreator.Reset();

	ProcessorClassCache.Reset();
	MenuExtensibilityManager.Reset();
	ToolBarExtensibilityManager.Reset();

	FMassEntityEditorStyle::Shutdown();

#if WITH_UNREAL_DEVELOPER_TOOLS
	FWorldDelegates::OnWorldCleanup.Remove(OnWorldCleanupHandle);
#endif // WITH_UNREAL_DEVELOPER_TOOLS
}

#if WITH_UNREAL_DEVELOPER_TOOLS
void FMassEntityEditorModule::OnWorldCleanup(UWorld* /*World*/, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
{
	// clearing out messages from the world being cleaned up
	FMessageLog(UE::Mass::Editor::MessageLogPageName).NewPage(FText::FromName(UE::Mass::Editor::MessageLogPageName));
}
#endif // WITH_UNREAL_DEVELOPER_TOOLS

#undef LOCTEXT_NAMESPACE
