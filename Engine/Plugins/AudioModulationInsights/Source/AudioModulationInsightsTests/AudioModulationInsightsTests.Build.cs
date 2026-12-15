// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class AudioModulationInsightsTests : ModuleRules
{
	public AudioModulationInsightsTests(ReadOnlyTargetRules Target) : base(Target)
	{
		// This module enables AutoRTFM for callbacks bound to FBlueprintCoreDelegates::OnScriptException.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange
		(
			new string[]
			{
				"AudioInsights",
				"AudioInsightsEditor",
				"AudioMixerCore",
				"AudioModulationInsights",
				"Core",
				"CoreUObject",
				"Engine",
				"Slate",
				"TraceAnalysis",
				"UnrealEd",
			}
		);
	}
}
