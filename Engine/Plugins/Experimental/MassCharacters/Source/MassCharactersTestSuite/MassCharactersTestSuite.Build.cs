// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class MassCharactersTestSuite : ModuleRules
	{
		public MassCharactersTestSuite(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"Core",
					"CoreUObject",
					"Engine",
					"AITestSuite",
					"MassCore",
					"MassEntity",
					"MassEntityTestSuite",
					"MassCommon",
					"MassLOD",
					"MassMovement",
					"MassNetwork",
					"MassRepresentation",
					"MassSpawner",
					"MassIrisReplication",
					"MassCharactersRuntime",
				}
			);
		}
	}
}
