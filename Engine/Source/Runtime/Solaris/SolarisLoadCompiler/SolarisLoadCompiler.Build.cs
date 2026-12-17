// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System.IO; // for Path

public class SolarisLoadCompiler : ModuleRules
{
	public SolarisLoadCompiler(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"SolarisBridge",
				"Solaris",
				// SolarisLoadCompilerModule.h exposes ISolarisRuntime and UE::VersePackage::IAssetUsageGraph.
				"VerseNative",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AutoRTFM",
				"Projects",
				"AssetRegistry",
				"VerseCompiler",
				"uLangCore",
				"VerseVMCodeGen",
				"ProtoLem"
			}
		);

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"TargetPlatform",
				}
			);
		}

		CppCompileWarningSettings.SwitchUnhandledEnumeratorWarningLevel = WarningLevel.Error;
		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
