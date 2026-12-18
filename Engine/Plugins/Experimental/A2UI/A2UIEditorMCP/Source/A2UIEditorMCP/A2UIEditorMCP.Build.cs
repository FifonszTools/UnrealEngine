// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UIEditorMCP : ModuleRules
{
	public A2UIEditorMCP(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"Json",
				"ModelContextProtocol",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"A2UIEditor",
				"CoreUObject",
				"JsonUtilities",
				"SlateCore",
			}
			);
	}
}
