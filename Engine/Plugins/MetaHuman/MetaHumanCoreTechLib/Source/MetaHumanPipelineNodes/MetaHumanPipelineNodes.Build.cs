// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class MetaHumanPipelineNodes : ModuleRules
{
	public MetaHumanPipelineNodes(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(new string[] {
			"Core",
			"CoreUObject",
			"Engine",
			"MetaHumanPipelineCore",
			"Eigen",
			"NNE",
			"AudioPlatformConfiguration",
			"MetaHumanCoreTech",
		});

		PrivateDependencyModuleNames.AddRange(new string[] {
			"SpeechAnimationSolver",
			"CaptureDataCore",
			"MetaHumanCaptureData",
			"Projects",
			"ImageWrapper",
		});

		if (Target.Type == TargetType.Editor)
		{
			PrivateDependencyModuleNames.Add("UnrealEd");
		}

		bool bUseOpenCV = false;
		if (bUseOpenCV)
		{
			PrivateDefinitions.Add("USE_OPENCV");
			PrivateDependencyModuleNames.Add("OpenCVHelper");
			PrivateDependencyModuleNames.Add("OpenCV");
		}
	}
}
