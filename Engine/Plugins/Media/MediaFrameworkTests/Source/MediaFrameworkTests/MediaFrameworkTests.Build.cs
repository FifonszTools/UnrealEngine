// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class MediaFrameworkTests : ModuleRules
{
	public MediaFrameworkTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Analytics",
				"AnalyticsET",
				"Core",
				"CoreUObject",
				"ElectraBase",
				"ElectraHTTPStream",
				"ElectraPlayerRuntime",
				"Engine",
				"HTTP",
				"LevelSequence",
				"Media",
				"MediaAssets",
				"MediaCompositing",
				"MediaTestSupport",
				"MediaUtils",
				"MovieScene",
				"MovieSceneTracks",
				"RenderCore",
				"Sockets",
			});
	}
}
