// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class StreamingFiltersEditor : ModuleRules
	{
		public StreamingFiltersEditor(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"CoreUObject",
					"EditorSubsystem",
					"Slate",
					"UnrealEd",
				}
			);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"EditorFramework",
					"Engine",
					"Entity",
					"EntityDataLayers",
					"EntityEditor",
					"EntityLevel",
					"EntityStreaming",
					"InputCore",
					"LevelEditor",
					"Projects",
					"PropertyEditor",
					"SceneOutliner",
					"SlateCore",
					"SolarisEditor",
					"TedsOperations",
					"TedsTypeInfo",
					"ToolMenus",
					"TypedElementFramework",
					"TypedElementRuntime",
					"VerseNative",
					"WorkspaceMenuStructure",
				}
			);

			// Editor modules in a plugin are uninstrumented by default. This one binds UObject methods to transactionally-safe
			// delegates (FCoreUObjectDelegates::OnObjectPropertyChanged and others), which requires AutoRTFM instrumentation.
			AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
		}
	}
}
