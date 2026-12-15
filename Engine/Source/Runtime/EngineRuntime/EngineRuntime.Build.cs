// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// The runtime that puts the lower modules together into a running engine; see README.md.
public class EngineRuntime : ModuleRules
{
	public EngineRuntime(ReadOnlyTargetRules Target) : base(Target)
	{
		// Tests/ belongs to the tests module only: its low-level tests compile to nothing elsewhere
		bForceIncludeTestsFolder = false;

		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
			"EngineCore",
			"InputCore",
			"MainLoop",
			"RenderCore",
			"RHI",
		]);

		// The cooked global shader map loader plugs into the global shader map compile
		PrivateDependencyModuleNames.Add("ShaderCompiling");

		// Scalability::BenchmarkQualityLevels runs SynthBenchmark (loaded by name) and reads its FSynthBenchmarkResults
		PrivateDependencyModuleNames.Add("ApplicationCore");
		PrivateIncludePathModuleNames.Add("SynthBenchmark");
		DynamicallyLoadedModuleNames.Add("SynthBenchmark");
	}

	// The tests read shader platform data, in the process Tests/EngineRuntimeTestSetup.cpp starts
	public override void PrepareModuleForImplicitTests(TestModuleRules TestModule)
	{
		TestModule.PrivateDependencyModuleNames.AddRange(["ApplicationCore", "MainLoop"]);
	}
}
