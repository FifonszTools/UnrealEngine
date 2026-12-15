// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;

namespace UnrealBuildTool;

/// <summary>
/// Selects how AutoRTFM handles an internal abort.
/// The build passes these member names to C++, so they must match AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState.
/// </summary>
public enum AutoRTFMInternalAbortAction
{
	/// <summary>
	/// Crash the process on an internal AutoRTFM abort.
	/// </summary>
	Crash,

	/// <summary>
	/// Abort the active transaction and let the runtime recover.
	/// </summary>
	Abort,

	/// <summary>
	/// Unwind all transactions on the current thread, disable AutoRTFM for the process,
	/// and retry the outermost scoped transaction uninstrumented.
	/// Not supported on server or Verse BPVM targets.
	/// </summary>
	Fallback,
}

/// <summary>
/// The AutoRTFM settings for one target, reached through TargetRules.AutoRTFM.
/// </summary>
[EpicGames.SourceGenerators.Annotations.ReadOnlyWrapper]
public partial class AutoRTFMTargetSettings
{
	/// <summary>
	/// When true, publishes each module's AutoRTFM.DefaultMode to the compiler through the generated .adm
	/// files and the -autortfm-module-defaults switch.
	///
	/// Temporary. It is only here so that targets can be moved over one at a time, and it goes away once
	/// every AutoRTFM target sets it.
	/// See Engine/Source/Runtime/AutoRTFM/Documentation/ModuleDefaults.md.
	/// </summary>
	[RequiresUniqueBuildEnvironment]
	[CommandLine("-AutoRTFMModuleDefaults", Value = "true")]
	[CommandLine("-NoAutoRTFMModuleDefaults", Value = "false")]
	public bool EnableModuleDefaults { get; set; } = false;

	/// <summary>
	/// Sets the initial action for internal AutoRTFM aborts.
	/// The AutoRTFMInternalAbortAction console variable can override it at runtime.
	/// </summary>
	[RequiresUniqueBuildEnvironment]
	[CommandLine("-AutoRTFMDefaultInternalAbortAction=")]
	public AutoRTFMInternalAbortAction DefaultInternalAbortAction { get; set; } = AutoRTFMInternalAbortAction.Crash;
}
