// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class NetPhysicsConsumerTests : ModuleRules
	{
		public NetPhysicsConsumerTests(ReadOnlyTargetRules Target) : base(Target)
		{
			/** ChaosVehicles and ChaosModularVehicleEngine both define EChaosAsyncVehicleDataType and FPhysicsVehicleOutput, so their headers cannot share a unity file. */
			bUseUnity = false;

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"Chaos",
					/** The modular vehicle component and its sim module components. */
					"ChaosModularVehicleEngine",
					/** The Chaos backend of the mover, its character component and modes, and pathed movement. */
					"ChaosMover",
					/** The network data types of the wheeled vehicle. */
					"ChaosVehicles",
					/** The sim modules and their inputs. */
					"ChaosVehiclesCore",
					"Core",
					"CoreUObject",
					"Engine",
					"GameplayTags",
					"IrisCore",
					/** The mover component, its input and state types, layered moves and instant effects. */
					"Mover",
					"NetCore",
					/** The fixture, the host seam and the spec base. */
					"NetPhysicsTestKit",
					"PhysicsCore",
				}
			);
		}
	}
}
