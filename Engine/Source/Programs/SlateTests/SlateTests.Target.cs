// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

[SupportedPlatforms(UnrealPlatformClass.All)]
public class SlateTestsTarget : TestTargetRules
{
	public SlateTestsTarget(TargetInfo Target) : base(Target)
	{
		bCompileAgainstApplicationCore = true;
		bCompileAgainstCoreUObject = true;

		// Covers the paint paths that only the editor compiles in by default.
		GlobalDefinitions.Add("UE_SLATE_WITH_FORCED_GLOBAL_INVALIDATION=1");

		bBuildWithEditorOnlyData = Target.Platform.IsInGroup(UnrealPlatformGroup.Desktop)
			&& (Target.Configuration == UnrealTargetConfiguration.Debug || Target.Configuration == UnrealTargetConfiguration.DebugGame || Target.Configuration == UnrealTargetConfiguration.Development);
	}
}
