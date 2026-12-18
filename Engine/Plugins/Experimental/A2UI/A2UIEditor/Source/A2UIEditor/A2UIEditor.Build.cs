// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UIEditor : ModuleRules
{
	public A2UIEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"A2UISlate",
				"Core",
				"CoreUObject",
				"Json",
				"Slate",
				"SlateCore",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// The surface harness drags with the pointer through its window.
				"A2UITestSupport",
				"AdvancedPreviewScene",
				"ApplicationCore",
				"DirectoryWatcher",
				"EditorStyle",
				"EditorViewport",
				"InputCore",
				"Engine",
				"JsonUtilities",
				"LevelEditor",
				"MainFrame",
				"MaterialEditor",
				"Projects",
				"ToolMenus",
				"UnrealEd",
			}
			);

		// Only the interface, reached through the module manager at run time, so the editor loads with the plugin disabled.
		PrivateIncludePathModuleNames.Add("PythonScriptPlugin");
	}
}
