// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class NetPhysicsTestKit : ModuleRules
	{
		public NetPhysicsTestKit(ReadOnlyTargetRules Target) : base(Target)
		{
			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"CoreUObject",
					"Engine",
				}
			);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					/** The solver the fixture waits for after every world tick, and the sim callback the frame reader records with. */
					"Chaos",
					/** The bounds a height field shape is made with. */
					"ChaosCore",
					/** The field system component a host applies a physics field with. */
					"FieldSystemEngine",
					/** The geometry collection a host builds in code and spawns. */
					"GeometryCollectionEngine",
					/** The close result a connection is closed with. */
					"NetCore",
					"PhysicsCore",
					/** The triangle mesh terrain is a dynamic mesh with its triangles as collision. */
					"GeometryCore",
					"GeometryFramework",
				}
			);
		}
	}
}
