// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class OnlineTracing : ModuleRules
{
	public OnlineTracing(ReadOnlyTargetRules Target) : base(Target)
	{
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"EventLoop",
				"OnlineTracingInterface"
			});

		// The public headers include the interface's headers.
		PublicIncludePathModuleNames.AddRange(
			new string[]
			{
				"Core",
				"OnlineTracingInterface"
			});

		// Not instrumented: the interface's inline wrappers run its entry points open from closed code.
		AutoRTFM.DefaultMode = AutoRTFMMode.Disabled;
	}
}
