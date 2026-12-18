// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelVM : ModuleRules
{
	public VerseCodeModelVM(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Everything that reads the Verse VM's generated types lives in this module, so that a change to the VM
		// recompiles and breaks here rather than across the code model. It must not depend on VerseCodeModel,
		// which depends on it, and it speaks Verse paths and plain values only: no compiler type crosses its API.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",
			}
			);
	}
}
