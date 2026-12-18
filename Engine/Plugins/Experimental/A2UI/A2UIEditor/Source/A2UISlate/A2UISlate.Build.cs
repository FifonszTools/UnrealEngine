// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UISlate : ModuleRules
{
	public A2UISlate(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"InputCore",
				"Json",
				"Slate",
				"SlateCore",
				"UnrealEd",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// The tests send pointer input through its window.
				"A2UITestSupport",
				"AppFramework",
				"ApplicationCore",
				"ToolWidgets",
			}
			);
	}
}
