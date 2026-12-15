// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class PackedMesh : ModuleRules
{
	public PackedMesh(ReadOnlyTargetRules Target) : base(Target)
	{
		SetupVerse("/Verse.org", VerseScope.PublicAPI);

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"VerseAssets",
				"VerseNative",
				"Solaris",		// Verse::AssetReflection::FRegistrar and the reflection base classes
				"uLangCore",	// uLang::CUTF8String in the reflector's public surface
			});

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Component",
				"Entity",
				"RenderCore",
				"RHI",
				"StateStream",
			});

		SetupModulePhysicsSupport(Target);
	}
}
