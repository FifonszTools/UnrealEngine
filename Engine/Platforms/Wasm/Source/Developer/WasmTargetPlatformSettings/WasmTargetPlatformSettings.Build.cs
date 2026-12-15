// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildBase;
using UnrealBuildTool;
using System;
using System.IO;

public class WasmTargetPlatformSettings : ModuleRules
{
	public WasmTargetPlatformSettings(ReadOnlyTargetRules Target) : base(Target)
	{
		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;

		BinariesSubFolder = "Wasm";
		SDKVersionRelevantPlatforms.Add(UnrealTargetPlatform.Wasm);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"TargetPlatform",
				"DesktopPlatform",
			}
		);

		if (Target.bCompileAgainstEngine)
		{
			PrivateDependencyModuleNames.Add("MeshBuild"); // FStaticMeshLODSettings, held in WasmTargetPlatformSettings.h
			PrivateDependencyModuleNames.Add("Engine");
		}

		// We need to include a header that is in Wasm platform folder
		PublicIncludePaths.Add(Path.Combine(Unreal.EngineDirectory.FullName, "Platforms", "Wasm", "Source", "Runtime", "Core", "Public"));
	}
}
