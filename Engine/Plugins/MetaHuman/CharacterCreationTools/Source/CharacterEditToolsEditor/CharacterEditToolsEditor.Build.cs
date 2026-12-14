// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class CharacterEditToolsEditor : ModuleRules
{
	public CharacterEditToolsEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		// This module enables AutoRTFM for callbacks bound to UPackage::PackageMarkedDirtyEvent.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"AsyncFunctionResult", // ScriptRunPipeline returns an async result
			"Core",
			"CoreUObject",
			"DetailCustomizations",
			"DataHierarchyEditor",
			"EditorWidgets",
			"Engine",
			"ImageCore",
			"InteractiveToolsFramework",
			"CharacterEditTools",
			"CharacterEditState",
			"MetaHumanCharacterPalette",
			"UnrealEd",
			"Slate",
			"SlateCore",
			"WidgetRegistration",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"ApplicationCore",
			"DeveloperSettings",
			"Projects",
			"ToolMenus",
			"CommonMenuExtensions",
			"RenderCore",
			"InputCore",
			"PropertyEditor",
			"ToolWidgets",
			"AppFramework",
			"AssetRegistry",
			"AssetTools",
			"ContentBrowser",
			"ContentBrowserData",
			"CharacterEditToolsShaders",
			"StructUtilsEditor",
			"BlueprintGraph",
			"KismetWidgets",
			"MessageLog",
			"RHI",
			"UMG",
			"MaterialBakeTool",
			"TextureSynthesis",
			"TextureSynthesisCore",
			"MeshDescription",
			"SkeletalMeshDescription",
			"StaticMeshDescription",
			"GeometryCore",
		});
	}
}
