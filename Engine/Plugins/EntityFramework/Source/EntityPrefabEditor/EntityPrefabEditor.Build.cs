// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class EntityPrefabEditor : ModuleRules
	{
		public EntityPrefabEditor(ReadOnlyTargetRules Target) : base(Target)
		{
			PublicIncludePaths.AddRange(
			new string[] {
			}
			);

			PublicDependencyModuleNames.AddRange(
			new string[] {
				"AdvancedPreviewScene",
				"AssetTools",
				"Component",  // EntityFramework/Component
				"Core",
				"CoreUObject",
				"EditorFramework",
				"Engine",
				"Entity",
				"EntityEditor",
				"EntityLevel",
				"InputCore",
				"Kismet",
				"PropertyEditor",
				"Slate",
				"SlateCore",
				"SourceControl",
				"TedsOutliner",
				"TedsTypeInfo",
				"ToolWidgets",
				"TypedElementFramework",
				"TypedElementRuntime",
				"UnrealEd",
				"VerseNative",
				"WidgetRegistration",
				"EditorInteractiveToolsFramework",
			}
			);

			PrivateDependencyModuleNames.AddRange(
			new string[] {
				"ApplicationCore",
				"AssetDefinition",
				"AssetRegistry",
				"SolarisEditor",
				"Component",
				"ContentBrowser",
				"ContentBrowserData",
				"DataValidation",
				"DeveloperSettings",
				"EditorSubsystem",
				"EditorViewport",
				"EngineAssetDefinitions",
				"EpicGamesTemporary",
				"LevelEditor",
				"MassCore",
				"MassEntity",
				"RenderCore",
				"SceneOutliner",
				"SubobjectDataInterface",
				"SubobjectEditor",
				"TedsAlerts",
				"TedsEditorCompatibility",
				"TedsOperations",
				"TedsQueryStack",
				"TedsTableViewer",
				"TedsVersePathRegistry",
				"TedsVerseEntityFields",
				"ToolMenus",
				"Verse",
				"BlueprintGraph",
			"VerseTags",
			}
			);

			// Hit in a transaction during from `FCoreUObjectDelegates::OnObjectPropertyChanged`.
			AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
		}

	}
}
