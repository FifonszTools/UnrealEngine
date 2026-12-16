// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class CadenceSceneGraph : ModuleRules
	{
		public CadenceSceneGraph(ReadOnlyTargetRules Target) : base(Target)
		{
			SetupVerse("/UnrealEngine.com/Cadence", VerseScope.InternalAPI);

			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"ActorEntity",
					"Core",
					"CoreUObject",
					"Engine",
					"EnhancedInput",
					"Cadence",
					"CadenceInput",
					"Component",
					"Entity",
					"EntitySimulation",
					"Execution",
					"NetCore",
					"PhysicsCore",
					"Verse",
					"VerseEngine",
					"VerseInput",
					"VerseNative",
					"VersePredicts",
					"VerseSpatialMath"
				}
			);

			SetupIrisSupport(Target);
		}
	}
}
