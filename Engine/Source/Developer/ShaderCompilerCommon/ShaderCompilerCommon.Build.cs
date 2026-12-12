// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System.IO;

[FileSetWatch("ShaderCacheCode", "**/*.h", "**/*.cpp", "**/*.inl")]
public class ShaderCompilerCommon : ModuleRules
{
	public ShaderCompilerCommon(ReadOnlyTargetRules Target) : base(Target)
	{
		bRequiresPlatformSDK = true;

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"Json",
				"ShaderPreprocessor",
			}
			);
		PublicDependencyModuleNames.AddRange(
			new string[] {
				"HlslParser",
				// ShaderParameterParser.h includes RenderCore headers.
				"RenderCore",
			}
			);
		PublicIncludePathModuleNames.AddRange(
			new string[] {
				"TargetPlatform",
			}
			);
		if (Target.bCompileAgainstEngine)
		{
			PublicDependencyModuleNames.AddRange(
			new string[] {
				"FileUtilities",
			}
			);
		}

		if (Target.Platform == UnrealTargetPlatform.Mac || Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Linux)
		{
			AddEngineThirdPartyPrivateStaticDependencies(Target, "ShaderConductor");
			AddEngineThirdPartyPrivateStaticDependencies(Target, "SPIRVReflect");
		}

		// We only need a header containing definitions
		PublicSystemIncludePaths.Add(Path.Combine(Target.UEThirdPartySourceDirectory, "SPIRV-Reflect/SPIRV-Reflect"));
		PublicSystemIncludePaths.Add(Path.Combine(Target.UEThirdPartySourceDirectory, "ShaderConductor/ShaderConductor/External/SPIRV-Headers/include"));
	}
}
