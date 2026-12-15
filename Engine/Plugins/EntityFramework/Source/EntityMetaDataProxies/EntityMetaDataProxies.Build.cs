// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class EntityMetaDataProxies : ModuleRules
	{
		public EntityMetaDataProxies(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"CoreUObject",
					"Engine",
					"EntityMetaData",
					"MassCore",
				});

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"Component", // The mesh component values the tree reads, and what Mass and physics present for them
					"Entity", // Detached Mass entities, and the loaded entities the proxies are relative to
					"MassEngine",
					"MassEntity",
					"PackedMesh", // Detached packed mesh render & static physics presentation
					"VerseNative", // Entity's public headers expand Verse interop macros that call VERSENATIVE_API functions
				});

			SetupModulePhysicsSupport(Target);
		}
	}
}
