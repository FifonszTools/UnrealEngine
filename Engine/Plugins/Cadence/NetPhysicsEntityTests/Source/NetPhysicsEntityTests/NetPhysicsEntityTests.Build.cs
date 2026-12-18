// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class NetPhysicsEntityTests : ModuleRules
	{
		public NetPhysicsEntityTests(ReadOnlyTargetRules Target) : base(Target)
		{
			SetupVerse("/UnrealEngine.com/NetPhysicsEntityTests", VerseScope.InternalAPI);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"Chaos",
					"Core",
					"CoreUObject",
					"Engine",
					/** mesh_component, mesh_part, has_dynamics, the rigid body and the physics replication component. */
					"Component",
					"Entity",
					"EntitySimulation",
					/** FSetupEntityNetTests and FEntityAutomationAccess. */
					"EntityTestSuite",
					"IrisCore",
					"NetCore",
					/** The fixture, the host seam and the spec base. */
					"NetPhysicsTestKit",
					"PhysicsCore",
					"Verse",
					/** /Verse.org/Assets: MakeAsset for the box mesh. */
					"VerseAssets",
					"VerseEngine",
					"VerseNative",
					/** IVersePredictsModule: the predicts per-client state is reset between cases. */
					"VersePredicts",
					"VerseSpatialMath",
				}
			);
		}
	}
}
