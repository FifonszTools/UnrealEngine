// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerbToolset : ModuleRules
{
	public VerbToolset(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// ToolsetCore is the engine module that registers a toolset with the registry when one is loaded.
		// No ToolsetRegistry plugin dependency: without a registry the registration is simply never made.
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"Verb",
				"ToolsetCore",
			}
		);
	}
}
