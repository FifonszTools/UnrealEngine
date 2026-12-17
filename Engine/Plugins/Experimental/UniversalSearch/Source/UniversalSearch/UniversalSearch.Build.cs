// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class UniversalSearch : ModuleRules
{
	public UniversalSearch(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		bForceIncludeTestsFolder = true;

		if (Target.bBuildEditor)
		{
			PrivateIncludePathModuleNames.AddRange([
				"MainFrame", // IMainFrameModule
				"LevelEditor",
			]);

			PrivateDependencyModuleNames.Add("Projects"); // IPluginManager, in tests
			PrivateDependencyModuleNames.Add("WorkspaceMenuStructure"); // The Tools menu's root, for panel paths

			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"ContentBrowser",
					"CoreUObject",
					"Engine",
					"InputCore",
					"SceneOutliner",
					"Slate",
					"SlateCore",
					"StatusBar",
					"UniversalSearchActions",
					"TedsOperations",
					"AssetDefinition",
					"TedsAssetData",
					"TedsOutliner",
					"TedsSettings",
					"TedsTableViewer",
					"ToolMenus",
					"ToolWidgets",
					"TypedElementFramework",
					"UnrealEd"
				});
		}

		ShortName = "UniSearch";
	}
}
