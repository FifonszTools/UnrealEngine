// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class RL5Lib_Wasm : RL5Lib
	{
		// trimd probes CPU features on x86 and ARM only; Wasm takes the scalar kernels, as RigLogicLib_Wasm does
		protected override bool bDetectInstructionSets => false;

		public RL5Lib_Wasm(ReadOnlyTargetRules Target) : base(Target)
		{
		}
	}
}
