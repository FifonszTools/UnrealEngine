// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class SceneCaptureToolset : ModuleRules
{
	public SceneCaptureToolset(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Dependencies required by the shared internal capture types.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"RenderCore",
				"ToolsetRegistry",
				"ToolsetCore",
				// The recording tools' async result derives from UAsyncFunctionResult.
				"AsyncFunctionResult",
			}
		);

		// ImageWrapper and CinematicCamera are also used by the automation tests.
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"ImageWrapper",
				"ImageCore",
				"CinematicCamera",
				// FMediaRequestTracker for the recordings' lifecycle; the tests also read recordings back with its video reader.
				"MediaToolsetVideo",
				"Projects",
				"RHI",
				"Renderer",
				"Slate",
				"SlateCore",
			}
		);

		// Viewport recording runs on the Realtime Recorder, which is built only where its plugin's allow lists permit (never in
		// Shipping); elsewhere the recording tools refuse with a reason, and capture works as before.
		bool bWithRealtimeRecorder = Target.Type != TargetType.Server && Target.Configuration != UnrealTargetConfiguration.Shipping
			&& (Target.Platform == UnrealTargetPlatform.Win64
			|| Target.Platform == UnrealTargetPlatform.Linux || Target.Platform == UnrealTargetPlatform.Mac
			|| Target.Platform == UnrealTargetPlatform.Android || Target.Platform == UnrealTargetPlatform.IOS);
		if (bWithRealtimeRecorder)
		{
			PrivateDependencyModuleNames.Add("RealtimeRecorder");
		}
		PrivateDefinitions.Add("WITH_SCENECAPTURE_REALTIME_RECORDER=" + (bWithRealtimeRecorder ? "1" : "0"));

		// Viewport discovery is provided by the recorder's desktop editor module.
		bool bWithRealtimeRecorderEditor = bWithRealtimeRecorder && Target.Type == TargetType.Editor
			&& (Target.Platform == UnrealTargetPlatform.Win64
			|| Target.Platform == UnrealTargetPlatform.Linux || Target.Platform == UnrealTargetPlatform.Mac);
		if (bWithRealtimeRecorderEditor)
		{
			PrivateDependencyModuleNames.Add("RealtimeRecorderEditor");
		}
		PrivateDefinitions.Add("WITH_SCENECAPTURE_REALTIME_RECORDER_EDITOR=" + (bWithRealtimeRecorderEditor ? "1" : "0"));

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"EditorViewport",
					"LevelEditor",
					"UnrealEd",
				}
			);
		}
	}
}
