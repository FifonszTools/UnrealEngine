// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseRuntimeTestsVMTarget : VerseRuntimeTestsTarget
{
	public VerseRuntimeTestsVMTarget(TargetInfo Target) : base(Target)
	{
		bUseVerseBPVM = false;
		bUseAutoRTFMCompiler = true;
		AutoRTFM.EnableModuleDefaults = true;

		// Enable low-level memory tracking for testing purposes.
		GlobalDefinitions.Add("LLM_ENABLED_IN_CONFIG=1");
		GlobalDefinitions.Add("LLM_AUTO_ENABLE=1");

		// Force libpas to always log on an assert to better find issues.
		GlobalDefinitions.Add("PAS_LOG_VERBOSE=1");
		if (Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Linux || Target.Platform == UnrealTargetPlatform.LinuxArm64)
		{
			GlobalDefinitions.Add("WITH_VERSE_VM_JIT=1");
		}
	}
}
