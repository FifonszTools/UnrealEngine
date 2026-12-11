// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Compiles shaders through workers, distributed builds and the job cache. Needs no Engine.
[FileSetWatch("ShaderCacheCode", "Public/**/*.h", "Private/**/*.h", "Private/**/*.cpp")]
public class ShaderCompiling : ModuleRules
{
	public ShaderCompiling(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
			"RHI",
			"RenderCore",
		]);

		PrivateDependencyModuleNames.AddRange([
			"Analytics",
			"EngineCore",
			"Json",
			"JsonUtilities",
		]);

		PrivateIncludePathModuleNames.AddRange([
			"DerivedDataCache",
			"DistributedBuildInterface",
			"MaterialShaderQualitySettings",
			"Shaders",
			"TargetPlatform",
		]);

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.Add("DerivedDataCache");
		}
	}

	// The tests compile shaders, in the process Tests/ShaderCompilingTestSetup.cpp starts
	public override void PrepareModuleForImplicitTests(TestModuleRules TestModule)
	{
		TestModule.PrivateDependencyModuleNames.AddRange([
			"ApplicationCore",
			"MainLoop",
			"RenderScene",
			"ShaderFormatD3D",
			"ShaderPreprocessor",
			"TargetPlatform",
		]);

		// The global shader map is compiled for the running target platform
		if (Target.bCompileAgainstEditor && Target.Platform.IsInGroup(UnrealPlatformGroup.Windows))
		{
			TestModule.PrivateDependencyModuleNames.Add("WindowsTargetPlatform");
		}
	}
}
