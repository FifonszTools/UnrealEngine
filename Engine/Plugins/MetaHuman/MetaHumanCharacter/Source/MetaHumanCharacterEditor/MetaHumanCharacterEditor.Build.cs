// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class MetaHumanCharacterEditor : ModuleRules
{
	public MetaHumanCharacterEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateIncludePathModuleNames.AddRange(
			new string[]
			{
				"Settings",
			}
		);

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"MetaHumanCoreTechLib",
			"RigLogicModule",
			"MetaHumanSDKEditor",
			"MetaHumanCoreTech",
			"MetaHumanCharacter",
			"MetaHumanCollectionUtils",
			"ScriptableToolsFramework",
			"InteractiveToolsFramework"
		});


		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"ApplicationCore",
			"UnrealEd",
			"Engine",
			"EngineSettings",
			"SlateCore",
			"Slate",
			"InputCore",
			"Projects",
			"AppFramework",
			"AssetDefinition",
			"AssetTools",
			"AssetRegistry",
			"AnimGraph",
			"AnimGraphRuntime",
			"DataflowEngine",
			"BlueprintGraph",
			"EditorFramework",
			"EditorInteractiveToolsFramework",
			"EditorViewport",
			"ToolMenus",
			"ToolWidgets",
			"StatusBar",
			"ModelingComponents",
			"ModelingComponentsEditorOnly",
			"GeometryCore",
			"EditorScriptingUtilities",
			"EditorSubsystem",
			"PropertyEditor",
			"ImageCore",
			"RigLogicLib",
			"WidgetRegistration",
			"DeveloperSettings",
			"GeometryFramework",
			"ContentBrowser",
			"ContentBrowserData",
			"Kismet",
			"EditorWidgets",
			"DesktopWidgets",
			"KismetWidgets",
			"ClassViewer",
			"SkeletalMeshDescription",
			"SkeletalMeshUtilitiesCommon",
			"DNACalibModule",
			"PerformanceCaptureCore",
			"IKRig",
			"RigVM",
			"RigVMEditor",
			"RigVMDeveloper",
			"ControlRigDeveloper",
			"ControlRigEditor",
			"ControlRig",
			"DirectoryWatcher",
			"HairStrandsCore",
			"ChaosClothAssetEngine",
			"ChaosDeformableBaseEngine",
			"ChaosOutfitAssetEngine",
			"MeshDescription",
			"MessageLog",
			"DerivedDataCache",
			"Json",
			"TextureUtilitiesCommon",
			"StaticMeshDescription",
			"MetaHumanIdentity",
			"MetaHumanConfig",
			"MetaHumanCore",
			"MetaHumanPipeline",
			"MetaHumanPipelineCore",
			"MetaHumanPipelineNodes",
			"MetaHumanFaceContourTracker",
			"MetaHumanCharacterPalette",
			"MetaHumanCharacterPaletteEditor",
			"MetaHumanDefaultPipeline",
			"MetaHumanSDKEditor",
			"InterchangeDNA",
			"HTTP",
			"MetaHumanSDKRuntime",
			"PhysicsCore",
			"LiveLinkInterface",
			"AnimGraphRuntime",
			"GeometryScriptingCore",
			"GeometryScriptingEditor",
			"RenderCore",
			"TargetPlatform",
			"RHI",
			"CommonMenuExtensions",
			"ControlRigDeveloper",
			"LauncherPlatform",
			"TextureGraph",
			"FileUtilities",
			"JsonUtilities",
			"RigLogicLib",
			"MeshConversion",
			"LevelSequence",
			"LevelSequenceEditor",
			"StructUtilsEditor",
			"MetaHumanImageViewerEditor",
			"MetaHumanImageViewer",
			"SourceControl",
			"CharacterEditToolsEditor",
		});
	}
}
