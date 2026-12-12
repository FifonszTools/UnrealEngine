// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Cooks rendering resources. Plugs itself into the cook steps of the Cooker module when it is loaded.
[SupportedPlatforms(UnrealPlatformClass.Desktop)]
[SupportedTargetTypes(TargetType.Editor, TargetType.Program)]
public class RenderCooker : ModuleRules
{
	public RenderCooker(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
			"RenderAssets",
		]);

		if (Target.bBuildWithEditorOnlyData)
		{
			PublicDependencyModuleNames.Add("MaterialBuild");
		}

		PrivateDependencyModuleNames.AddRange([
			"AssetRegistry",
			"BuildSettings",
			"Cooker",
			"CookOnTheFly",
			"CookOnTheFlyNetServer",
			"Curves",
			"DerivedDataCache",
			"DeveloperSettings",
			"DeveloperToolSettings",
			"EngineCore",
			"ImageCore",
			"IoStoreUtilities",
			"Json",
			"MainLoop",
			"Projects",
			"RenderCore",
			"RenderScene",
			"RHI",
			"SandboxFile",
			"ShaderCompiling",
			"ShaderLibraryBuild",
			"TargetPlatform",
			"TextureBuildUtilities",
			"TextureCompressor",
			"TextureFormat",
			"Zen",
		]);

		PrivateIncludePathModuleNames.Add("ImageWrapper");
		DynamicallyLoadedModuleNames.Add("ImageWrapper");

		// AutoRTFM needs a closed clone of the ConstructPartial callback for FMaterialInterfaceCookData
		// when a transaction constructs a UMaterialInterface.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
	}

	// The tests cook in the process Tests/RenderCookerTestSetup.cpp starts, with the shader and texture formats it builds for
	public override void PrepareModuleForImplicitTests(TestModuleRules TestModule)
	{
		TestModule.PrivateDependencyModuleNames.AddRange(["ApplicationCore", "ShaderFormatD3D", "ShaderPreprocessor", "TextureFormatUncompressed", "WindowsTargetPlatform"]);
	}
}
