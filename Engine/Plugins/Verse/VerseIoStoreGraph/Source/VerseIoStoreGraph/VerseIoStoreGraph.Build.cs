// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// This module only ever runs in the editor (cook) or in UnrealPak (container build).
[SupportedPlatformGroups("Desktop")]
public class VerseIoStoreGraph : ModuleRules
{
	public VerseIoStoreGraph(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange([
			"Core"
		]);

		PrivateDependencyModuleNames.AddRange([
			"CoreUObject",
			"Projects",
		]);

		// Include path only: IIoStoreMiddleware is abstract and its one non-virtual member is inline.
		PrivateIncludePathModuleNames.Add("IoStoreUtilities");

		// The cook-time manifest writer (WITH_EDITOR only). Kept out of non-editor targets so UnrealPak, which sets
		// bCompileAgainstEngine = false, can still load this module.
		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange([
				"Engine",
				"Solaris",
				"SolarisLoadCompiler",
				"uLangCore",
				"uLangUE",
				"VerseNative"
			]);

			// Include paths only: uLang::VersePathUtils::ReplaceSeparators is inline, and ITargetPlatform is only called
			// through its vtable.
			PrivateIncludePathModuleNames.AddRange([
				"TargetPlatform",
				"VerseCompiler",
			]);
		}
	}
}
