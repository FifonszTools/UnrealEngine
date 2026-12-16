// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class OnlineTracingInterface : ModuleRules
{
	public OnlineTracingInterface(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.Add("Core");

		// Test-only seams compile into every low-level test target. WITH_LOW_LEVEL_TESTS alone is not enough: it is 0
		// in an explicit test target such as OnlineTracingTests.
		PublicDefinitions.Add("UE_ONLINE_TRACING_TEST_SEAMS=" + (Target.WithLowLevelTests || Target.ExplicitTestsTarget ? "1" : "0"));
	}
}
