// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	/** Editor toolset that loads Chaos Visual Debugger recordings and answers agent queries about them. */
	public class ChaosVDToolset : ModuleRules
	{
		public ChaosVDToolset(ReadOnlyTargetRules Target) : base(Target)
		{
			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"EditorSubsystem",
					"ToolsetCore",
					"ToolsetRegistry",
					"ToolsetRegistryEditor",
				}
			);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"ChaosVD",
					"ChaosVDData",
					"ChaosVDRuntime",
					"Core",
					"CoreUObject",
					"Engine",
					"Json",
					"JsonUtilities",
					"Mover",
					"PropertyEditor",
					"Slate",
					"SlateCore",
					"TraceBasedDebuggers",
					"TraceBasedDebuggersAnalysis",
					"TraceServices",
					"TypedElementFramework",
					"UnrealEd",
				}
			);

			SetupModulePhysicsSupport(Target);
			SetupModuleChaosVisualDebuggerSupport(Target);
		}
	}
}
