// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class RealtimeRecorderEditor : ModuleRules
{
	public RealtimeRecorderEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"EditorSubsystem",
			"Engine",
			"RealtimeRecorder",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"AsyncFunctionResult",
			"EditorViewport",
			"LevelEditor",
			// The automation tests read which RHI runs, since hardware session limits differ per RHI.
			"RHI",
			"Slate",
			"SlateCore",
			"UnrealEd",
		});
	}
}
