// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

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
