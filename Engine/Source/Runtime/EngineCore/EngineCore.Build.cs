// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Low-level engine features that both rendering and other code need; see README.md.
public class EngineCore : ModuleRules
{
	public EngineCore(ReadOnlyTargetRules Target) : base(Target)
	{
		// Tests/ belongs to the tests module only: its low-level tests compile to nothing elsewhere
		bForceIncludeTestsFolder = false;

		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
		]);

		// Only for the EShaderPlatform type (RHIShaderPlatform.h, included by Scalability.cpp and the editor-only
		// IDeviceProfileSelectorModule.h): EngineCore sits below RHI and links nothing of it
		PublicIncludePathModuleNames.Add("RHI");

		// Scalability::BenchmarkQualityLevels reads FSynthBenchmarkResults (GenericPlatformSurvey.h)
		PrivateDependencyModuleNames.Add("ApplicationCore");

		PrivateIncludePathModuleNames.AddRange(["TargetPlatform", "SynthBenchmark"]);
		DynamicallyLoadedModuleNames.Add("SynthBenchmark");
	}

	// The tests create objects, in the process Tests/EngineCoreTestSetup.cpp starts
	public override void PrepareModuleForImplicitTests(TestModuleRules TestModule)
	{
		TestModule.PrivateDependencyModuleNames.AddRange(["ApplicationCore", "MainLoop"]);
	}
}
