// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UIVerse : ModuleRules
{
	public A2UIVerse(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"A2UIEditor",
				"Core",
				"CoreUObject",
				"Json",
				"VerseCodeModel",
				"VerseCodeModelTransactions",
				// FVerseShape reaches dependents through A2UIVerseLayout.h.
				"VerseCodeModelUtilities",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"A2UISlate",
				// The tests send pointer input through its window.
				"A2UITestSupport",
				"DirectoryWatcher",
				"Engine",
				"Projects",
				"Slate",
				"SlateCore",
				"UnrealEd",
				// The tests point the tools a script calls at their own code model.
				"VerseCodeModelToolset",
			}
			);
	}
}
