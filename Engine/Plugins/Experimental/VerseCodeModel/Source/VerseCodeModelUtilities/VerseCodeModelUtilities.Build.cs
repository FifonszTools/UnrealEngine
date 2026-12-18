// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelUtilities : ModuleRules
{
	public VerseCodeModelUtilities(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"VerseCodeModel",
				// FVerseShapeEdits writes into an FVerseEditScope or a transaction context its caller passes.
				"VerseCodeModelTransactions",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Engine",
				"Json",
				// Finds the plugin whose Verse source declares the named colours.
				"Projects",
				// USourceControlHelpers, which SaveThroughSourceControl checks files out and adds them through.
				"SourceControl",
				// GEditor and the transaction buffer, for the tests of the shape edits.
				"UnrealEd",
			}
			);
	}
}
