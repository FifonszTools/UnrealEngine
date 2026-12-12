// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

[SupportedPlatforms(UnrealPlatformClass.Desktop)]
[SupportedTargetTypes(TargetType.Editor, TargetType.Program)]
public class IoStoreUtilities : ModuleRules
{
	public IoStoreUtilities (ReadOnlyTargetRules Target) : base(Target)
	{
		PrivateIncludePathModuleNames.AddRange(new string[] {
			"StorageServerClient",
			"TargetPlatform",
		});

		PublicDependencyModuleNames.AddRange([
			"Core",
		]);

		PrivateDependencyModuleNames.AddRange(new string[] {
			"AssetRegistry",
			"CookMetadata",
			"CoreUObject",
			"DerivedDataCache",
			"DeveloperToolSettings",
			"DevHttp",
			"Json",
			"PakFile",
			"Projects",
			"RenderCore",
			"RSA",
			"SandboxFile",
			"ShaderLibraryBuild",
			"Sockets",
			"StudioTelemetry",
			"ShaderRuntime",
			"RHI",
			"Zen",
		});

		PublicIncludePathModuleNames.AddRange(new string[] {
			"Zen",
			"CoreUObject",
		});

		// Loaded by name to read the cook artifacts of a Zen store.
		DynamicallyLoadedModuleNames.Add("StorageServerClient");
	}
}
