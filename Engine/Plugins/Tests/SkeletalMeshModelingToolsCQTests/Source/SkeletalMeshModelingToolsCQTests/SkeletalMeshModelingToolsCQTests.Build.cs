// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class SkeletalMeshModelingToolsCQTests : ModuleRules
{
	public SkeletalMeshModelingToolsCQTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"CQTest",
			"UnrealEd",
			"ApplicationCore",      // clipboard read-back of the copied weights
			"Json",
			"EditorFramework",      // UEdMode / FEditorModeTools
			"InteractiveToolsFramework",
			"GeometryCore",
			"ModelingComponents",   // UDynamicMeshElementSelectionMechanic
			"MeshModelingToolsEditorOnly", // USkinWeightsPaintTool
			"SkeletalMeshUtilitiesCommon", // ISkeletalMeshNotifier
		});
	}
}
