// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelSerialization : ModuleRules
{
	public VerseCodeModelSerialization(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Reaches NessCore's Internal NESS_DEFINE_PRIVATE_MEMBER_PTR, which UBT only shares with engine modules; VerseNess
		// does the same.
		bTreatAsEngineModule = true;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"VerseCodeModel",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"NessCore",
				"Projects",
			}
			);
	}
}
