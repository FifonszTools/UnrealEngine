// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Builds the shader library archives and stable shader key files during a cook. The runtime reader is in RenderCore.
[SupportedPlatforms(UnrealPlatformClass.Desktop)]
[SupportedTargetTypes(TargetType.Editor, TargetType.Program)]
public class ShaderLibraryBuild : ModuleRules
{
	public ShaderLibraryBuild(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
			"RenderCore",
			"RHI",
		]);

		PrivateDependencyModuleNames.AddRange([
			"Json",
			"TargetPlatform",
		]);
	}
}
