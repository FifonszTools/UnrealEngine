// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UIFeatures : ModuleRules
{
	public A2UIFeatures(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				// FEditorDataStorageColumn, which the host scope is.
				"TypedElementFramework",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// The surface provider, its data model and actions, and the panel that draws components.
				"A2UIEditor",
				"A2UISlate",
				// Feature and space files are reloaded when they change on disk.
				"DirectoryWatcher",
				"Engine",
				"Json",
				// FJsonObjectWrapper, which MCP tool results are.
				"JsonUtilities",
				"ModelContextProtocol",
				// Availability is a signal, which the orchestrator re-evaluates.
				"Signals",
				"Slate",
				"SlateCore",
				"TedsFeatureOrchestrator",
				// A feature's links navigate the TEDS navigation context its pane is a view of.
				"TedsNavigationContext",
				// Menus and toolbar entries are contributed as ToolMenus entries.
				"ToolMenus",
			}
			);
	}
}
