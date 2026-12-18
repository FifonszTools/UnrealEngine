// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System.IO;

namespace UnrealBuildTool.Rules
{
	public class MassEntityTestSuite : ModuleRules
	{
		public MassEntityTestSuite(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Warning;

			PublicDependencyModuleNames.AddRange(
				new string[] {
					"Core",
					"CoreUObject",
					"Engine",
					"AITestSuite",
					"MassCore",
					"MassEntity",
				}
			);

			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"DeveloperSettings",
					"TraceLog",
				}
			);

			if (Target.bBuildEditor || Target.bCompileAgainstEditor)
			{
				PrivateIncludePathModuleNames.AddRange([
					"UnrealEd",
				]);
			}

			// Sacrificial module used by module-unloading tests. Declared as dynamically loaded so it gets
			// built alongside the test suite while never being linked against nor loaded by default; tests
			// load it on demand via FModuleManager.
			DynamicallyLoadedModuleNames.Add("MassUnloadingTestModule");
		}
	}
}