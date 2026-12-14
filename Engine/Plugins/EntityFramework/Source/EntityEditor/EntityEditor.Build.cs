// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class EntityEditor : ModuleRules
	{
		public EntityEditor(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			PublicIncludePaths.AddRange(
			new string[] {
			}
			);

			PublicDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"CoreUObject",
				"Engine",
				"InputCore",
				"AssetTools",
				"UnrealEd",
				"Slate",
				"SlateCore",
				"PropertyEditor",
				"PropertyEditorToolkit",
				"Entity",
				"Component",
				"DetailCustomizations",
				"ComponentVisualizers",
				"InteractiveToolsFramework",
				"TypedElementFramework",
				"EpicGamesTemporary",
				"WidgetRegistration",
				"TedsOutliner",
				"EditorSubsystem",
				"TedsEverythingPicker",
				"TedsVersePathRegistry"
			}
			);

			PrivateDependencyModuleNames.AddRange(
			new string[] {
				"AssetDefinition",
				"AssetRegistry",
				"AutoRTFM",
				"ContentBrowser",
				"ContentBrowserData",
				"ClassViewer",
				"DeveloperSettings",
				"EditorFramework", // ITypedElementDetailsInterface
				"EditorStyle",
				"EditorWidgets",
				"RenderCore",
				"GraphEditor",
				"JsonUtilities",
				"KismetWidgets",
				"MassCore",
				"MassEntity",
				"Niagara",
				"ToolMenus",
				"BlueprintGraph",
				"Solaris",
				"SolarisLoadCompiler",
				"SolarisEditor",
				"SubobjectEditor",
				"Kismet",
				"EntityLevel",
				"EntityMetaData", // The Entity Metadata viewer tab
				"EntityStreaming",
				"VerseAssets",
				"VerseAssetsEditor",
				"VerseNative",
				"VerseColors",
				"VerseSpatialMath",
				"VerseTags",
				"VerseTagsEditor",
				"PlacementMode",
				"TedsAlerts",
				"TedsPropertyEditor",
				"TedsTypedElementBridge",
				"ToolWidgets",
				"ToolsetCore",
				"TypedElementRuntime",
				"GameProjectGeneration",
				"Projects",
				"GameFeatures",
				"Verse",
				"ApplicationCore",
				"AdvancedRenamer",

				// Needed for the TEDS-Outliner integration, can probably be removed once that is moved into an engine module
				"LevelEditor",
				"SceneOutliner",
				"WorkspaceMenuStructure",
				"SourceControl",
				"TedsCore",
				"TedsTableViewer",
				"TedsEverythingPicker",
				"TedsSpreadsheet",
				"TedsQueryStack",
				"TedsTypeInfo",
				"SubobjectDataInterface",
				"TedsAssetData",
				"TedsOperations",
				"TedsActorCompatibility",
				"TedsEditorCompatibility",
				"uLangCore",
				"TedsVerseEntityFields",
				"VerseEditor"
			}
			);

			// This module needs AutoRTFM so disable the auto disable since its in a plugin.
			// The call to `ICompatibilityProvider::AddCompatibleObject` calls into here.
			AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
		}
	}
}
