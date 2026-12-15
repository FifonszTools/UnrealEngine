// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class WaterAdvanced : ModuleRules
{
	public WaterAdvanced(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		
		PrivateIncludePaths.AddRange(
			new string[] {
				// ... add other private include paths required here ...
			}
			);
			
		
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"Buoyancy"
			}
			);
			
		
		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"RenderCore",
				"RHI",
				"ImageCore",
				"Niagara",
				"Water",
				"DeveloperSettings",
				"Projects",
				"GameplayTags",
				"Landscape"
			}
		);

		if (Target.bBuildEditor == true)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[] {
				"TargetPlatform",
				"DerivedDataCache",
				"EditorFramework",
				"Foliage",
				"UnrealEd",
				"SlateCore",
				"Slate"
			});
		}


		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
				// ... add any modules that your module loads dynamically here ...
			}
			);

		SetupModulePhysicsSupport(Target);
	}
}
