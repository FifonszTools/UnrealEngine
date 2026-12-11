// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class Text3D : ModuleRules
{
	public Text3D(ReadOnlyTargetRules Target) : base(Target)
	{
		bEnableExceptions = true;
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[] 
		{
			"Core",
			"CoreUObject",
			"Engine",
		});

		PrivateDependencyModuleNames.AddRange(new string[] 
		{
			"DeveloperSettings",
			"FontCore",
			"GeometryAlgorithms",
			"GeometryCore",
			"GeometryFramework",
			"GeometryScriptingCore",
            "ICU",
            "MeshDescription",
            "Slate",
			"SlateCore",
			"StateStream",
			"StaticMeshDescription",
		});

		if (Target.Type != TargetType.Server)
		{
			if (Target.bCompileFreeType)
			{
				PrivateDependencyModuleNames.Add("FreeType2");
			}

			PrivateDependencyModuleNames.Add("HarfBuzz");
		}

		if (Target.Type == TargetType.Editor)
		{
			PrivateDependencyModuleNames.Add("MeshMergeUtilities");
			PrivateDependencyModuleNames.Add("UnrealEd");
		}

		PrivateIncludePathModuleNames.AddRange(new string[]
		{
			"Settings",
		});
	}
}
