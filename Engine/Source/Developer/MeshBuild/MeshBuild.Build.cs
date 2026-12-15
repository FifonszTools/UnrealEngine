// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// The mesh build without Engine, for static and skinned meshes: the mesh builder interface (MeshBuilder implements it),
// the mesh reduction interface, the derived data key inputs and the index buffer cache optimization. Engine links it
// wherever editor-only data is built (its mesh build paths are WITH_EDITORONLY_DATA). It has no target limit of its own:
// games reach its headers through MeshBuilder's public include path (for example UnrealClient via
// ChaosDeformableBaseEngine), and its code needs only Core, CoreUObject, RenderAssets, the mesh description modules and
// the two triangle order libraries. Those have libraries for Win64, Mac and Unix only; Engine links this module only
// where editor-only data is built.
public class MeshBuild : ModuleRules
{
	public MeshBuild(ReadOnlyTargetRules Target) : base(Target)
	{
		// Tests/ belongs to the tests module only
		bForceIncludeTestsFolder = false;

		PublicDependencyModuleNames.AddRange([
			"Core",
			"MeshDescription", // MeshTypes.h (Streaming/UVChannelDensity.h), FPolygonGroupID (IMeshReduction.h)
		]);

		PrivateDependencyModuleNames.AddRange([
			"CoreUObject",
			"RenderAssets", // FMeshReductionSettings
			"StaticMeshDescription", // FStaticMeshAttributes (UVChannelDensity.cpp)
		]);

		// CacheOptimizeIndexBuffer (IndexBufferOptimization.cpp)
		AddEngineThirdPartyPrivateStaticDependencies(Target, "nvTriStrip", "ForsythTriOptimizer");
	}
}
