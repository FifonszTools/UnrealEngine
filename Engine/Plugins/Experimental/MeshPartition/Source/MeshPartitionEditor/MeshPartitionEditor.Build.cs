// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class MeshPartitionEditor : ModuleRules
{
	public MeshPartitionEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		// Callbacks bound to UEngine::OnLevelActorDeleted require AutoRTFM instrumentation.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		bAllowUETypesInNamespaces = true;

		PublicIncludePaths.AddRange(
			new string[] {
			}
			);
		
		PrivateIncludePaths.AddRange(
			new string[] {
			}
			);
		
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"EditorSubsystem",
				"ModelingComponents", // IMeshSculptLayersManager
				"MeshPartition",
				"ToolsetCore", // IToolsetProvider, FToolsetRegistration
			}
			);
			
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"ActionableMessage",
				"CoreUObject",
				"DynamicMesh",
				"EditorFramework",
				"Engine",
				"GeometryCore",
				"GeometryFramework",
				"GeometryAlgorithms",
				"GeometryScriptingEditor",
				"ImageCore",
				"InputCore",
				"MeshPartitionCompute",
				"MeshConversion",
				"MeshConversionEngineTypes",
				"MeshDescription",
				"ModelingOperators",
				"ModelingComponentsEditorOnly",
				"ModelingToolsEditorMode",
				"NaniteUtilities",
				"PhysicsCore",
				"RenderCooker",
				"RenderCore",
				"Renderer",
				"RHI",
				"ToolMenus",
				"Slate",
				"SlateCore",
				"SourceControl",
				"StaticMeshDescription",
				"TypedElementFramework",
				"TypedElementRuntime",
				"UnrealEd",
				"BlueprintGraph",
				"Projects",
				"LevelEditor",
				"SceneOutliner",
				"DerivedDataCache",
				"CQTest",
				"Foliage",
				"VEUVCore",
				"JOULECore",
				"JOULEViz",
			}
			);

		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
			}
			);
	}
}
