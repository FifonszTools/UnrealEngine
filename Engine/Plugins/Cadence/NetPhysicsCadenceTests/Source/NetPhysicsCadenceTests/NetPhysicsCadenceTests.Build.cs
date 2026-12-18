// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class NetPhysicsCadenceTests : ModuleRules
	{
		public NetPhysicsCadenceTests(ReadOnlyTargetRules Target) : base(Target)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					/** The subsystem a case reads frames, engagement and resimulation counts from. */
					"Cadence",
					/** The player input class the Cadence test fixture gives every client. */
					"CadenceInput",
					/** The fixture whose tick the drivers run the worlds through. */
					"CadenceTests",
					"Chaos",
					"Core",
					"CoreUObject",
					"Engine",
					"EnhancedInput",
					"InputCore",
					"IrisCore",
					"NetCore",
					/** The driver seam, the fixture, the host seam and the spec base. */
					"NetPhysicsTestKit",
					"PhysicsCore",
				}
			);
		}
	}
}
