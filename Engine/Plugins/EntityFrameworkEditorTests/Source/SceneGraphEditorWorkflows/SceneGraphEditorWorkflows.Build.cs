// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

namespace UnrealBuildTool.Rules
{
	public class SceneGraphEditorWorkflows : ModuleRules
	{
		public SceneGraphEditorWorkflows(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			SetupVerse("/UnrealEngine.com", VerseScope.InternalAPI);

			PrivateIncludePathModuleNames.AddRange([
				"MainFrame", // IMainFrameModule
			]);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"ApplicationCore",
					"AssetDefinition",
					"AssetRegistry",
					"AssetTools",
					"AutomationDriver",
					"Component",
					"ComponentVisualizers",
					"ContentBrowser",
					"Core",
					"CoreUObject",
					"DetailCustomizations",
					"EditorFramework",
					"Engine",
					"Entity",
					"EntityEditor",
					"EntityLevel",
					"EntityMetaData",
					"EntityMetaDataProxies",
					"EntityTestSuite",
					"EpicGamesTemporary",
					"InputCore",
					"LevelEditor",
					"MassCore",
					"MassEntity",
					// FMassVisualizationMeshFragment, and FMassCustomPrimitiveDataFragment checked absent
					// (EntityMetaData/MeshPackageStructuredMetadataTest.cpp)
					"MassEngine",
					"PackedMesh",
					"PackedMeshEditor",
					"PlacementMode",
					"Projects",
					"EntityPrefabEditor",
					"SubobjectEditor",
					"Execution",
					"PropertyEditor",
					"Slate",
					"SlateCore",
					"Solaris",
					"SolarisEditor",
					"TedsEditorCompatibility",
					"TedsVerseEntityFields",
					"TedsVersePathRegistry",
					"TedsTypeInfo",
					"TypedElementFramework",
					"TypedElementRuntime",
					"uLangCore",
					"UnrealEd",
					"BlueprintGraph",
					"Verse",
					"VerseAssets",
					"VerseColors",
					"VerseNative",
					"VerseSpatialMath",
					"VerseTags",
					"VerseTagsEditor",
					"VerseTagsTestSuite",
				}
			);
		}
	}
}