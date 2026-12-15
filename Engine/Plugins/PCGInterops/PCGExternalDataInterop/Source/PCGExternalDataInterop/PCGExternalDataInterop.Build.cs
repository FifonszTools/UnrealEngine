// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class PCGExternalDataInterop : ModuleRules
	{
		public PCGExternalDataInterop(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

			PublicDependencyModuleNames.AddRange(
				new string[] {
					"Core",
					"CoreUObject",
					"Engine",
					"Projects",
					"PCG"
				});

			if (Target.bBuildEditor == true)
			{
				// The Alembic SDK uses C++ exceptions for errors, and its header templates catch these exceptions.
				// Because these templates compile into this module, this module must set bEnableExceptions.
				bEnableExceptions = true;

				PrivateDependencyModuleNames.AddRange(
					new string[]
					{
						"UnrealEd",
						"AlembicLib",
						"AlembicLibrary"
					}
				);
			}
		}
	}
}
