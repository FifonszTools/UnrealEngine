// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class AudioWidgetToolkitTests : ModuleRules
{
	public AudioWidgetToolkitTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange
		(
			new string[]
			{
				"AudioWidgetToolkit",
				"AudioWidgetToolkitCore",
				"Core",
				"CoreUObject",
				"Engine",
				"InputCore",
				"SignalProcessing",
				"Slate",
				"SlateCore",
				"UMG",
			}
		);

		AutoRTFM.DefaultMode = AutoRTFMMode.Uninstrumented;
	}
}
