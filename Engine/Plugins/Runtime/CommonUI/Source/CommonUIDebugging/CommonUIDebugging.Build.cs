// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
using UnrealBuildTool;

public class CommonUIDebugging : ModuleRules
{
	public CommonUIDebugging(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"SlateCore",
			"InputCore",
			"CommonUI",
			"CommonInput",
			"ToolsetCore",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"EditorSubsystem",
			"UnrealEd",
			"AssetTools",
			"AsyncFunctionResult",
			"DeveloperSettings",
			"EnhancedInput",
			"Slate",
			"UMG",
			"GameplayTags",
			"WorkspaceMenuStructure",
			"PropertyEditor",
		});
	}
}
