// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class MetaHumanTechLandmarkTracking : ModuleRules
{
	public MetaHumanTechLandmarkTracking(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"Slate",
			"SlateCore",
			"InputCore",
			"MetaHumanTechEditState",
			"MetaHumanCoreTech",
			"NNE",
			"MetaHumanPipelineCore",
			"MetaHumanImageViewer"
		});
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Projects",
			"Json",
			"RHI",
			"RenderCore",
			"GeometryCore",
			"MetaHumanPipelineNodes"
		});
	}
}
