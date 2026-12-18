// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class DataflowSkeletonNodes : ModuleRules
{
	public DataflowSkeletonNodes(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			// the skeleton edit nodes expose the bone selection delegate of the skeleton debug draw
			"DataflowNodes",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"DataflowCore",
			"DataflowEngine",
			// EditMeshSkeleton reads and writes the bone attributes of an FDynamicMesh3.
			"GeometryCore",
			// CombineSkeletons reads an FDataflowMedialSkeleton input.
			"DataflowMedialSkeleton",
		});
	}
}
