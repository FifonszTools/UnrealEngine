// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseClassEditor : ModuleRules
{
	public VerseClassEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// The surface's provider. The window is this module's own.
				"A2UIEditor",
				// The surface's features and spaces, as files.
				"A2UIFeatures",
				"A2UISlate",
				"Core",
				"CoreUObject",
				// UEditorStyleSettings, which says where a document tab opens.
				"EditorStyle",
				"Engine",
				"InputCore",
				"Json",
				// The OpenTabs icon is an SVG under the plugin's content directory.
				"Projects",
				// Feature changes are signals, which panel availability reads from.
				"Signals",
				"Slate",
				"SlateCore",
				// The content under the toolbar: the panes the surface's features fill, and the toolbar they add to.
				"TedsFeatureOrchestrator",
				// Each document tab is a navigation context, and every class it shows is a target it views.
				"TedsNavigationContext",
				// The Open operation that shows a class here.
				"TedsOperations",
				// FDataStorageTypeInfoVersePathColumn, which is what gives a class target its path.
				"TedsTypeInfo",
				// The kind, parent and path of the Verse path row to open. In the EntityFramework plugin.
				"TedsVersePathRegistry",
				"ToolMenus",
				"TypedElementFramework",
				"UnrealEd",
				"VerseCodeModel",
				// The Code tab is a view of the class's source document.
				"VerseCodeModelTextEditor",
			}
			);

		PrivateIncludePathModuleNames.Add("VerseTedsContentBrowser");
	}
}
