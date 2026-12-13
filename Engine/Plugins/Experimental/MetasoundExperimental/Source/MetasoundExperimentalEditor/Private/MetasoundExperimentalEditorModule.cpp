// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetDefinitions/AssetDefinition_CatSoundWaveContainer.h"
#include "HAL/IConsoleManager.h"
#include "IMetaSoundGraphPanelPinFactory.h"
#include "MetasoundConfigurableMathNodeDetailsCustomization.h"
#include "MetasoundConfigurableMathNodeOptions.h"
#include "MetasoundEditorModule.h"
#include "MetasoundExampleNodeConfiguration.h"
#include "MetasoundExampleNodeDetailsCustomization.h"
#include "MetasoundMappingFunctionNode.h"
#include "MetasoundMappingFunctionDetailsCustomization.h"
#include "MetasoundGranulatorNode.h"
#include "MetasoundGranularNodeDetailsCustomization.h"
#include "MetasoundNodeInterface.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"

#define LOCTEXT_NAMESPACE "MetasoundExperimentalEditor"

namespace MetasoundExperimentalEditorModulePrivate
{
	// Matches the class name the WidgetExample node registers with.
	FName GetWidgetExampleNodeClassName()
	{
		return Metasound::FNodeClassName::FormatFullName("Experimental", "WidgetConfigurableOperator", FName());
	}
}

class FMetasoundExperimentalEditorModule : public IModuleInterface
{
public:
	//~ Begin IModuleInterface API
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
	//~ End IModuleInterface API

private:
	void RegisterMenus();
};

void FMetasoundExperimentalEditorModule::StartupModule()
{
	using namespace Metasound::Editor;

	// Enabling this plugin opts in to Experimental nodes. A project setting, ini, device profile or the console can still
	// turn them off, and is left alone rather than overridden, which would log a warning for some sources.
	IConsoleVariable* ShowExperimentalNodes = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.ShowExperimentalNodes"));
	if (ShowExperimentalNodes && (ShowExperimentalNodes->GetFlags() & ECVF_SetByMask) < ECVF_SetByProjectSetting)
	{
		ShowExperimentalNodes->Set(true, ECVF_SetByProjectSetting);
	}

	IMetasoundEditorModule& MetasoundEditorModule = FModuleManager::GetModuleChecked<IMetasoundEditorModule>(IMetasoundEditorModule::ModuleName);
	MetasoundEditorModule.RegisterCustomNodeConfigurationDetailsCustomization(
		FMetaSoundWidgetExampleNodeConfiguration::StaticStruct()->GetFName(),
		[](TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode)
		{
			return MakeShareable(new FExampleWidgetNodeConfigurationCustomization(InStructProperty, InNode));
		});
	MetasoundEditorModule.RegisterGraphNodeVisualization(
		MetasoundExperimentalEditorModulePrivate::GetWidgetExampleNodeClassName(),
		Metasound::Editor::FOnCreateGraphNodeVisualizationWidget::CreateStatic(&CreateExampleWidgetGraphNodeVisualizationWidget));
	MetasoundEditorModule.RegisterCustomNodeConfigurationDetailsCustomization(
		FMetaSoundMappingFunctionNodeConfiguration::StaticStruct()->GetFName(),
		[](TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode)
		{
			return MakeShareable(new FMappingFunctionNodeConfigurationCustomization(InStructProperty, InNode));
		});
	MetasoundEditorModule.RegisterCustomNodeConfigurationDetailsCustomization(
		FMetaSoundGranulatorNodeConfiguration::StaticStruct()->GetFName(),
		[](TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode)
		{
			return MakeShareable(new FGranularNodeConfigurationCustomization(InStructProperty, InNode));
		});
	for (const UScriptStruct* Struct : Metasound::Experimental::ConfigurableMathNodeOptions::GetConfigurationStructs())
	{
		MetasoundEditorModule.RegisterCustomNodeConfigurationDetailsCustomization(
			Struct->GetFName(),
			[](TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode)
			{
				return MakeShareable(new FConfigurableMathNodeConfigurationCustomization(InStructProperty, InNode));
			});
	}

	TSharedRef<IMetaSoundGraphPanelPinFactory> PinFactory = MetasoundEditorModule.GetGraphPanelPinFactory();
	PinFactory->RegisterPin("Enum:CurveFunction", FGraphPinParams { .PinCategory = "Int32" });

	PinFactory->RegisterPin("CatExperimental::SoundWaveContainerAsset");

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FMetasoundExperimentalEditorModule::RegisterMenus));
}

void FMetasoundExperimentalEditorModule::RegisterMenus()
{
	FToolMenuOwnerScoped MenuOwner(this);
	FCatSoundWaveContainerExtension::RegisterMenus();
}

void FMetasoundExperimentalEditorModule::ShutdownModule()
{
	using namespace Metasound::Editor;
	// UnloadModulesAtShutdown runs after the UObject graph has been purged, so StaticStruct()
	// returns a destroyed object and must not be dereferenced here.
	if (UObjectInitialized() && !IsEngineExitRequested() && FModuleManager::Get().IsModuleLoaded(IMetasoundEditorModule::ModuleName))
	{
		IMetasoundEditorModule& MetasoundEditorModule = FModuleManager::GetModuleChecked<IMetasoundEditorModule>(IMetasoundEditorModule::ModuleName);
		MetasoundEditorModule.UnregisterCustomNodeConfigurationDetailsCustomization(FMetaSoundWidgetExampleNodeConfiguration::StaticStruct()->GetFName());
		MetasoundEditorModule.UnregisterGraphNodeVisualization(MetasoundExperimentalEditorModulePrivate::GetWidgetExampleNodeClassName());
		MetasoundEditorModule.UnregisterCustomNodeConfigurationDetailsCustomization(FMetaSoundMappingFunctionNodeConfiguration::StaticStruct()->GetFName());
		MetasoundEditorModule.UnregisterCustomNodeConfigurationDetailsCustomization(FMetaSoundGranulatorNodeConfiguration::StaticStruct()->GetFName());
		for (const UScriptStruct* Struct : Metasound::Experimental::ConfigurableMathNodeOptions::GetConfigurationStructs())
		{
			MetasoundEditorModule.UnregisterCustomNodeConfigurationDetailsCustomization(Struct->GetFName());
		}
		TSharedRef<IMetaSoundGraphPanelPinFactory> PinFactory = MetasoundEditorModule.GetGraphPanelPinFactory();
		PinFactory->UnregisterPin("Enum:CurveFunction");
		PinFactory->UnregisterPin("CatExperimental::SoundWaveContainerAsset");
	}

	UToolMenus::UnRegisterStartupCallback(this);
	UToolMenus::UnregisterOwner(this);
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FMetasoundExperimentalEditorModule, MetasoundExperimentalEditor)