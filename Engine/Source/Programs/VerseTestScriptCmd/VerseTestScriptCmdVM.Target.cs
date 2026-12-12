// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using UnrealBuildTool;

public class VerseTestScriptCmdVMTarget : VerseTestScriptCmdTarget
{
	public VerseTestScriptCmdVMTarget(TargetInfo Target) : base(Target)
	{
		// Use the new VM (= don't use the BPVM)
		bUseVerseBPVM = false;
		bUseAutoRTFMCompiler = true;
		AutoRTFM.EnableModuleDefaults = true;

		bEnableTrace = true;
		// Trace is here for the Verse sampling profiler's channel. Callstack tracing scans the executable's unwind tables at
		// startup, and the control listener starts a thread and prints its port to stdout, on every run.
		GlobalDefinitions.Add("UE_CALLSTACK_TRACE_ENABLED=0");
		GlobalDefinitions.Add("UE_TRACE_ALLOW_TCP_CONTROL=0");

		// Force libpas to always log on an assert to better find issues.
		GlobalDefinitions.Add("PAS_LOG_VERBOSE=1");
		if (Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Linux || Target.Platform == UnrealTargetPlatform.LinuxArm64)
		{
			GlobalDefinitions.Add("WITH_VERSE_VM_JIT=1");
		}
	}
}
