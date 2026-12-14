// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class ToolsetRegistryEditor : ModuleRules
{
	public ToolsetRegistryEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		IWYUSupport = IWYUSupport.Full;
		bUseUnity = true;


		PublicDefinitions.Add("WITH_AIASSISTANT_EPIC_INTERNAL=1");


		PrivateIncludePaths.Add(System.IO.Path.Combine(ModuleDirectory, "Private"));

		// Cross-module access to core's private headers + test fixtures, so editor-side
		// production code and tests can include "ToolsetRegistry/Foo.h" and "Tests/Bar.h"
		// without forcing those headers into the public API surface.
		PrivateIncludePaths.Add(System.IO.Path.Combine(ModuleDirectory, "..", "ToolsetRegistry", "Private"));


		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"ToolsetRegistry",
				"AsyncFunctionResult",
				// AgentUndoSubsystem.h derives from UEditorSubsystem.
				"EditorSubsystem",
			}
			);


		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AgentCapability",
				"AssetRegistry",
				"AssetTools",
				// Agent undo specs only: they install capture buffers as a tool call would.
				"AsyncFunctionResultEditor",
				"BlueprintEditorLibrary",
				"ClassViewer",
				"ContentBrowserData",
				"CoreUObject",
				"DataValidation",
				"DeveloperSettings",
				"EditorFramework",
				"EditorScriptingUtilities",
				"Engine",
				"FileSandboxCore",
				"InterchangeEngine",
				"Json",
				"JsonUtilities",
				"JsonUtilitiesEditor",
				"Kismet",
				"BlueprintGraph",
				// Agent undo specs only: they edit actors in a level.
				"LevelEditor",
				"Projects",
				"PropertyEditor",
				"PythonScriptPlugin",
				"SourceControl",
				"SubobjectDataInterface",
				"ToolsetCore",
				"ToolsetRegistryEngine",
				"Cooker",
				"UnrealEd",
			}
			);
	}
}
