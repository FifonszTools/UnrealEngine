// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class UniversalSearchOperations : ModuleRules
{
	public UniversalSearchOperations(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		bForceIncludeTestsFolder = true;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",
				"ContentBrowser",
				"Core",
				"CoreUObject",
				"Engine",
				"Projects", // IPluginManager, in tests
				"SlateCore",
				"SolarisBridge", // ISolarisIde
				"SolarisEditor",
				"SolarisLoadCompiler",
				"TedsAssetData",
				"TedsOperations",
				"TedsTypeInfo",
				"TedsVersePathRegistry",
				"TypedElementFramework",
				"UniversalSearchActions",
				"UnrealEd",
				"uLangCore",
				"uLangUE",
				"VerseCompiler",
				"VerseTedsContentBrowser",
			});
	}
}
