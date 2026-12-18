// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelToolset : ModuleRules
{
	public VerseCodeModelToolset(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"ToolsetCore",
				"VerseCodeModel",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",        // the tests register the .verse file they write
				"Engine",
				"Projects",
				"Solaris",              // the tests rebuild the editor's program
				"SolarisEditor",
				"SolarisLoadCompiler",
				"SourceControl",        // SaveModule checks out the files it writes
				"VerseCodeModelTransactions",
				"VerseCodeModelUtilities",
			}
			);
	}
}
