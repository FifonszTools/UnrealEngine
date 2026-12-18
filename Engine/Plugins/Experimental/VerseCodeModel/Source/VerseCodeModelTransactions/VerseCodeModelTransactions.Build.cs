// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelTransactions : ModuleRules
{
	public VerseCodeModelTransactions(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"EditorSubsystem",
				"Engine",
				"VerseCodeModel",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// IPluginManager, for the tests' host plugin.
				"Projects",
				// GEditor, FScopedTransaction and the transaction buffer the scopes record into.
				"UnrealEd",
				"VerseCodeModelSerialization",
			}
			);
	}
}
