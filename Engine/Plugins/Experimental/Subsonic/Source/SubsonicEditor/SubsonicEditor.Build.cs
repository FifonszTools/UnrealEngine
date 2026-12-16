// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class SubsonicEditor : ModuleRules
{
	public SubsonicEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		// This module subscribes to FCoreUObjectDelegates::OnObjectPropertyChanged, which can be broadcast inside an AutoRTFM transaction.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AdvancedPreviewScene",
				"ApplicationCore",
				"AssetDefinition",
				"AssetRegistry",
				"AssetTools",
				"AudioEditor",
				"AudioExtensions",
				"AudioMixer",
				"AudioModulation",
				"AudioWidgets",
				"AudioWidgetToolkitCore",
				"BlueprintGraph",
				"ComponentVisualizers",
				"ContentBrowser",
				"ContentBrowserData",
				"CQTest",
				"EditorConfig",
				"EditorFramework",
				"EditorSubsystem",
				"EditorViewport",
				"EditorWidgets",
				"Engine",
				"GraphEditor",
				"InputCore",
				"MetasoundEditor",
				"MetasoundEngine",
				"MetasoundFrontend",
				"MetasoundGraphCore",
				"Projects",
				"PropertyBindingUtils",
				"PropertyBindingUtilsEditor",
				"PropertyEditor",
				"SignalProcessing",
				"Slate",
				"SlateCore",
				"SoundContainer",
				"SoundContainerEditor",
				"SourceControl",
				"StructUtilsEditor",
				"SubsonicCore",
				"SubsonicEngine",
				"ToolWidgets",
				"UnrealEd"
			}
		);

		bAllowUETypesInNamespaces = true;
	}
}
