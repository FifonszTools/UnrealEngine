// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// The render side's types for scene content: what the game side fills in and the renderer draws.
// The local vertex factory decides which shader permutations compile and with what defines, so local edits to it sandbox the shader cache.
[FileSetWatch("ShaderCacheCode", "Public/LocalVertexFactory.h", "Private/LocalVertexFactory.cpp")]
public class RenderScene : ModuleRules
{
	public RenderScene(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange([
			"Core",
			"RHI",
			"RenderCore",
			"RenderAssets",
			"StateStream",
		]);

		// Material names in the missing parameter collection error, and the generated code of the reflected view types in Engine/SceneViewTypes.h.
		PrivateDependencyModuleNames.Add("CoreUObject");

		// SkinningCacheDefinitions.h, shared with the shaders, for the local vertex factory's skin cache bindings.
		PrivateIncludePathModuleNames.Add("Shaders");
	}
}
