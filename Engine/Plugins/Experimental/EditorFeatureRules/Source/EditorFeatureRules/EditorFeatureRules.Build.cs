// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class EditorFeatureRules : ModuleRules
{
	public EditorFeatureRules(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",
				"AssetTools",
				"ClassViewer",
				"EditorFramework",
				"EditorSubsystem",
				"Engine",
				"Kismet",
				"LevelEditor",
				"PlacementMode",
				"Slate",
				"SlateCore",
				"ToolMenus",
				"ToolsetRegistry",
				"UnrealEd",
			}
		);
	}
}
