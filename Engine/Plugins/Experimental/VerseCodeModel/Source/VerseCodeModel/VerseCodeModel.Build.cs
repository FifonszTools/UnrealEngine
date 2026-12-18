// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModel : ModuleRules
{
	public VerseCodeModel(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"EditorSubsystem",
				"Engine",
				"Projects",
			}
			);

		// The Verse compiler and its Solaris hosting are private on purpose: it is what stops a uLang or
		// Verse::Vst type from reaching this module's public headers, and so from reaching its consumers.
		// Adding one of these to the public list would silently retire that guarantee. VerseCodeModelVM is
		// private too: how values are read from and written to the running program is this module's
		// business, not its consumers'.
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",
				"SolarisBridge",
				"SolarisEditor",
				"SolarisLoadCompiler",
				"uLangCore",
				"uLangUE",
				"UnrealEd",
				"VerseCodeModelVM",
				"VerseCompiler",
				"VerseNative",
			}
			);
	}
}
