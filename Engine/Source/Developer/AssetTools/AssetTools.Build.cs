// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class AssetTools : ModuleRules
{
	public AssetTools(ReadOnlyTargetRules Target) : base(Target)
	{
		// Script-facing function descriptions are the tool schema, so keep them in Shipping editors.
		bForcePreserveMetaDataInShippingEditor = true;

		PublicDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"CoreUObject",
				"SlateCore",
				"EditorFramework",
				"ToolsetCore",
			}
		);

		PublicIncludePathModuleNames.AddRange(
			new string[] {
				"AssetDefinition",
				"Merge",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"UnrealEd",
				"BlueprintGraph",
				"ContentBrowserData",
				"AssetDefinition",
				"Engine",
                "InputCore",
				"ApplicationCore",
				"Slate",
				"SourceControl",
				"PropertyEditor",
				"Kismet",
				"Landscape",
                "Foliage",
                "Projects",
				"RHI",
				"ToolMenus",
				"ToolWidgets",
				"PhysicsCore",
				"DeveloperSettings",
				"DeveloperToolSettings",
				"ClassViewer",
				"EngineSettings",
				"InterchangeCore",
				"InterchangeEngine",
				"PhysicsUtilities",
				"AssetRegistry"
			}
		);

		PrivateIncludePathModuleNames.AddRange(
			new string[] {
				"Analytics",
				"ContentBrowser",
				"CollectionManager",
				"DesktopPlatform",
				"EditorWidgets",
				"MainFrame",
				"MessageLog",
				"PackagesDialog",
				"Persona",
                "AnimationEditor",
				"VirtualTexturingEditor"
			}
		);

		DynamicallyLoadedModuleNames.AddRange(
			new string[] {
				"ContentBrowser",
				"CollectionManager",
				"CurveTableEditor",
				"DataTableEditor",
				"DesktopPlatform",
				"EditorWidgets",
				"GameProjectGeneration",
                "ActorPickerMode",
				"MainFrame",
				"MessageLog",
				"PackagesDialog",
				"Persona",
				"FontEditor",
                "AudioEditor",
                "SkeletonEditor",
                "SkeletalMeshEditor",
                "AnimationEditor",
                "AnimationBlueprintEditor",
                "AnimationModifiers",
                "VirtualTexturingEditor"
            }
		);

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
