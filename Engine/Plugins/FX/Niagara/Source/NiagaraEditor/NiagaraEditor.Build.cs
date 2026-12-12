// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class NiagaraEditor : ModuleRules
{
	public NiagaraEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PrivateDependencyModuleNames.AddRange(
			new string[] {
                "RHI",
                "Core",
				"CoreUObject",
				"TraceLog",
				"CurveEditor",
				"AssetRegistry",
				"DerivedDataCache",
				"ApplicationCore",
                "InputCore",
				"RenderCooker",
				"RenderCore",
				"Json",
				"Slate",
				"SlateCore",
				"PhysicsCore",
				"Kismet",
                "EditorStyle",
				"VectorVM",
                "MovieScene",
				"SequencerCore",
				"Sequencer",
				"TimeManagement",
				"PropertyEditor",
				"GraphEditor",
				"BlueprintGraph",
                "ShaderFormatVectorVM",
                "TargetPlatform",
                "DesktopPlatform",
				"MovieSceneTools",
                "MovieSceneTracks",
                "AdvancedPreviewScene",
				"Projects",
                "MainFrame",
				"MeshDescription",
				"StaticMeshDescription",
				"ToolMenus",
				"Renderer",
				"EditorWidgets",
				"Renderer",
				"DeveloperSettings",
				"EditorSubsystem",
				"PropertyBindingUtils",
				"PythonScriptPlugin",
				"ImageWrapper",
				"AssetDefinition",
				"ContentBrowser",
				"ContentBrowserData",
				"AssetTools",
				"CQTest",
				"LevelSequence",
				"SparseVolumeTexture",
				"PlacementMode",
				"EngineSettings",
				"EditorConfig",
				"EditorViewport",
				"MaterialEditor",
				"JsonUtilities",
			}
		);

		if (Target.bBuildTargetDeveloperTools)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"SessionServices",
					"SessionFrontend"
				}
			);
		}

		PrivateIncludePathModuleNames.AddRange(
			new string[] {
				"MessageLog",
				"Messaging",
                "LevelEditor",
				"SlateNullRenderer",
				"WorkspaceMenuStructure"
			}
        );

		PublicDependencyModuleNames.AddRange(
            new string[] {
                "NiagaraCore",
                "NiagaraShader",
                "Engine",
                "NiagaraCore",
                "Niagara",
				"EditorFramework",
                "UnrealEd",
                "AppFramework",
				"ToolWidgets",
				"Sequencer",
				"DataHierarchyEditor",
				"MediaAssets",
				"UserAssetTagsEditor",
				"ToolsetRegistryEditor",
            }
        );

		PublicIncludePathModuleNames.AddRange(
            new string[] {
				"Engine",
				"Niagara"
			}
		);

        DynamicallyLoadedModuleNames.AddRange(
            new string[] {
                "SlateNullRenderer",
                "WorkspaceMenuStructure",
                }
            );

		// Reached transactionally while adding a Scene Graph particle-system component.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
	}
}
