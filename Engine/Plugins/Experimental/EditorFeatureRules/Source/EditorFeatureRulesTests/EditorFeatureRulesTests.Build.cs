// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class EditorFeatureRulesTests : ModuleRules
{
	public EditorFeatureRulesTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetTools",
				"BlueprintGraph",
				"ClassViewer",
				"ContentBrowser",
				"ContentBrowserData",
				"Core",
				"CoreUObject",
				"EditorFramework",
				"Engine",
				"KismetWidgets",
				"LevelEditor",
				"PlacementMode",
				"PropertyEditor",
				"Slate",
				"SlateCore",
				"SubobjectEditor",
				"ToolMenus",
				"ToolsetRegistry",
				"EditorFeatureRules",
				"UnrealEd",
			}
		);
	}
}
