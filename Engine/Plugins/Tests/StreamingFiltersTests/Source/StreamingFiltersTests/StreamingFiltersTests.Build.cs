// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class StreamingFiltersTests : ModuleRules
	{
		public StreamingFiltersTests(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"CoreUObject",
					"EditorSubsystem",
					"Engine",
					"Entity",
					"EntityDataLayers",
					"EntityEditor",
					"EntityLevel",
					"EntityStreaming",
					"LevelEditor",
					"Slate",
					"SlateCore",
					"StreamingFiltersEditor",
					"ToolMenus",
					"TypedElementFramework",
					"TypedElementRuntime",
					"UnrealEd",
					"VerseNative",
					"WorkspaceMenuStructure",
				}
			);
		}
	}
}
