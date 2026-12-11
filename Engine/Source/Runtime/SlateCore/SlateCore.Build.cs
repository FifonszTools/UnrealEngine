// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class SlateCore : ModuleRules
{
	public SlateCore(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"CoreUObject",
				"DeveloperSettings",
				"FontCore",
				"InputCore",
				"Json",
				"TraceLog",
			});

		// UBT links only direct dependencies; this also links FontCore into every module that depends on SlateCore,
		// so code that uses font types through SlateCore headers links without listing FontCore itself.
		PublicLinkDependencyModuleNames.Add("FontCore");

		PrivateDependencyModuleNames.AddRange([
			"ImageCore",
		]);

		// FSlateDrawResult owns a render frame composite; only its destructor needs the type.
		PrivateIncludePathModuleNames.Add("RenderCore");

		if (Target.bCompileAgainstApplicationCore)
		{
			PublicDependencyModuleNames.Add("ApplicationCore");
		}

		if (Target.Type != TargetType.Server)
		{
			AddEngineThirdPartyPrivateStaticDependencies(Target, "Nanosvg");
		}

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			AddEngineThirdPartyPrivateStaticDependencies(Target, "XInput");
		}
	}
}
