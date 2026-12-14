// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class AIAssistantEditor : ModuleRules
{
	public AIAssistantEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		// This module subscribes to FCoreUObjectDelegates::OnObjectPropertyChanged, which can be broadcast inside an AutoRTFM transaction.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		IWYUSupport = IWYUSupport.Full;
		bUseUnity = true;

		PublicDefinitions.Add("WITH_AIASSISTANT_EPIC_INTERNAL=1");

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"AIAssistant",
				"AsyncFunctionResult",
				"Core",
				"CoreUObject",
				"ToolsetRegistry",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Analytics",
				"AnalyticsET",
				"ApplicationCore",
				"AssetRegistry",
				"AsyncFunctionResultEditor",
				"BlueprintGraph",
				"ContentBrowser",
				"ContentBrowserData",
				"DeveloperSettings",
				"EditorFramework",
				"EditorScriptingUtilities",
				"EditorSubsystem",
				"Engine",
				"EngineSettings",
				"FileSandboxCore",
				"GraphEditor",
				"HTTP",
				"InputCore",
				"Json",
				"JsonUtilities",
				"JsonUtilitiesEditor",
				"Kismet",
				"LevelEditor",
				"ModelContextProtocol",
				"PlatformCrypto",
				"PlatformCryptoContext",
				"Projects",
				"PropertyEditor",
				"PythonScriptPlugin",
				"Settings",
				"SettingsEditor",
				"Slate",
				"SlateCore",
				"SourceCodeAccess",
				"SourceControl",
				"StatusBar",
				"ToolMenus",
				"ToolsetRegistryEditor",
				"ToolWidgets",
				"TypedElementFramework",
				"TypedElementRuntime",
				"UMG",
				"UMGEditor",
				"UnrealEd",
			}
		);

		PrivateIncludePathModuleNames.Add("MainFrame");
	}
}
