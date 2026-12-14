// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System;
using System.IO;

public class EntitySkeletalAnimation : ModuleRules
{
	public EntitySkeletalAnimation(ReadOnlyTargetRules Target) : base(Target)
	{
		SetupVerse("/Verse.org/SceneGraph", VerseScope.PublicAPI);

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Component", 
				"Core",
				"CoreUObject",
				"ControlRig",
				"Engine",
				"Entity",
				"Execution",
				"MassCore",
				"MassEntity",
				"NetCore",
				"RenderCore",
				"RHI",
				"RigVM",
				"uLangCore",
				"VerseAssets",
				"VerseEngine",
				"VerseNative",
				"VersePredicts",
				"VerseSimulation",
				"VerseSpatialMath",
			});

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"ControlRigDeveloper",
				});
		}
		
		PublicDependencyModuleNames.AddRange(
			new string[] {
				"UAF",
				"UAFAnimNode",
				"UAFControlRig",
				"Verse",
				"EntityModifiers", 
				"VerseModifier",
				"MassCore",
				"MassEntity",
			});
	}
}