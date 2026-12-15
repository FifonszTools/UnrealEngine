// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class ChaosDeformableBaseEngine : ModuleRules
{
	public ChaosDeformableBaseEngine(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"CoreUObject",
				"Engine",
				"DataflowEngine",
				"DataflowSimulation",
				"ClothingSystemRuntimeCommon",
				"ClothingSystemRuntimeInterface"
			}
		);

		// Cycle guard: never add ChaosClothAsset* or ChaosOutfitAsset* modules here - they depend on this base plugin
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Chaos",
				"ChaosCore",  // TAABB symbols used by the clothing mesh utils deformer mapping generation (DeformableSKMClothingAssetBase.cpp)
				"ChaosCloth",  // Only for the physics asset and aggregate geometry collision extraction (CollisionSources.cpp)
				"Core",
				"RenderCore",
				"RHI"
			}
		);

		PrivateIncludePathModuleNames.AddRange(
			new string[]
			{
				"DerivedDataCache",
				"MeshBuild", // PointsEqual (DeformableRenderDataMerge.cpp)
				"MeshBuilder"
			}
		);

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"DerivedDataCache",
					"Slate",
					"SlateCore"
				}
			);
		}
	}
}
