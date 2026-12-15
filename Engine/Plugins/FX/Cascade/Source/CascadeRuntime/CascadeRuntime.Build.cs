// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class CascadeRuntime : ModuleRules
{
	public CascadeRuntime(ReadOnlyTargetRules Target) : base(Target)
	{
		//PublicIncludePathModuleNames.AddRange(
		//	new string[] {
		//		"DistCurveEditor",
		//		"UnrealEd",
		//	}
		//);

		PublicDependencyModuleNames.AddRange(
			new string[] {
				"CascadeVertexFactories",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"AppFramework",
				"Core",
				"CoreUObject",
				"DeveloperSettings",
				"InputCore",
				"Engine",
				"MovieScene",
				"MovieSceneTracks",
				"StateStream",
				//"Slate",
				//"SlateCore",
				//"DistCurveEditor",
				//"EditorFramework",
				//"ApplicationCore",
				//"UnrealEd",
				//"ToolMenus",
				"RHI",
				"RenderCore",
				"PhysicsCore"
			}
		);

		if (Target.Type != TargetType.Server)
		{
			PrivateDependencyModuleNames.Add("Renderer");

			// SceneExtensions.h
			PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Private"));
			PrivateDefinitions.Add("WITH_CASCADE_SCENE_EXTENSION=1");
		}
		else
		{
			PrivateDefinitions.Add("WITH_CASCADE_SCENE_EXTENSION=0");
		}

		// DerivedDataCache usage in ParticleModulesBase.cpp and SubUVAnimation.cpp is wrapped in
		// WITH_EDITORONLY_DATA, and DerivedDataCache isn't supported on console platforms (PS4 etc.) —
		// keep this dep limited to targets with editor-only data so the consoles don't try to compile DDC into their UnrealGame builds.
		if (Target.bBuildWithEditorOnlyData)
		{
			PrivateDependencyModuleNames.Add("DerivedDataCache");
		}

		PrivateIncludePaths.Add(System.IO.Path.Combine(EngineDirectory, "Source/Runtime/MovieSceneTracks/Private"));

		//DynamicallyLoadedModuleNames.AddRange(
		//	new string[] {
		//		"MainFrame",
		//		"PropertyEditor"
		//	}
		//);
	}
}
