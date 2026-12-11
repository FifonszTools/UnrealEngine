// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Font data, loading, shaping, glyph rasterization and the font atlas cache, shared by every text renderer.
// It sits below SlateCore and Engine and knows neither.
public class FontCore : ModuleRules
{
	public FontCore(ReadOnlyTargetRules Target) : base(Target)
	{
		// Tests/ belongs to the tests module only: it declares a test font face UCLASS that must not register in FontCore
		bForceIncludeTestsFolder = false;

		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
		]);

		// The font atlas trace channel
		PrivateDependencyModuleNames.Add("TraceLog");

		if (Target.Type != TargetType.Server)
		{
			// WITH_FREETYPE is public: the font headers and their includers check it.
			if (Target.bCompileFreeType)
			{
				AddEngineThirdPartyPrivateStaticDependencies(Target, "FreeType2");
				PublicDefinitions.Add("WITH_FREETYPE=1");
			}
			else
			{
				PublicDefinitions.Add("WITH_FREETYPE=0");
			}

			if (Target.bCompileICU)
			{
				AddEngineThirdPartyPrivateStaticDependencies(Target, "ICU");
			}

			AddEngineThirdPartyPrivateStaticDependencies(Target, "HarfBuzz");
		}
		else
		{
			PublicDefinitions.Add("WITH_FREETYPE=0");
		}
	}

	// The tests create objects, in the process Tests/FontCoreTestSetup.cpp starts
	public override void PrepareModuleForImplicitTests(TestModuleRules TestModule)
	{
		TestModule.PrivateDependencyModuleNames.AddRange(["ApplicationCore", "MainLoop"]);
	}
}
