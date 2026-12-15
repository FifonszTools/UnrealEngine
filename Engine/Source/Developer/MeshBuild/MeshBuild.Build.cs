// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// The mesh build without Engine, for static and skinned meshes: the mesh builder interface (MeshBuilder implements it)
// and the derived data key inputs. Engine links it wherever editor-only data is built (its mesh build paths are
// WITH_EDITORONLY_DATA). It has no target limit of its own: games reach its headers through MeshBuilder's public include
// path (for example UnrealClient via ChaosDeformableBaseEngine), and its code needs only Core, CoreUObject and
// RenderAssets.
public class MeshBuild : ModuleRules
{
	public MeshBuild(ReadOnlyTargetRules Target) : base(Target)
	{
		// Tests/ belongs to the tests module only
		bForceIncludeTestsFolder = false;

		PublicDependencyModuleNames.Add("Core");

		PrivateDependencyModuleNames.AddRange([
			"CoreUObject",
			"RenderAssets", // FMeshReductionSettings
		]);
	}
}
