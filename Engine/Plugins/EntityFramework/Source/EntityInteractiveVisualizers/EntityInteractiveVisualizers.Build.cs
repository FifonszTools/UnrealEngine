// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class EntityInteractiveVisualizers : ModuleRules
	{
		public EntityInteractiveVisualizers(ReadOnlyTargetRules Target) : base(Target)
		{
			// Callbacks bound to UEngine::OnLevelActorAdded and UEngine::OnLevelActorDeleted require AutoRTFM instrumentation.
			AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			// Public because VerseComponentVisualizerProvider.h and ComponentIconVisualizer.h expose these modules' types.
			PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"ComponentVisualizerFramework",
				"Engine",
				"Entity",
				"EntityLevel",
			}
			);

			PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"ClassViewer",
				"EntityEditor",
				"EpicGamesTemporary",
				"RenderCore",
				"InputCore",
				"InteractiveToolsFramework",
				"InteractiveVisualizers",
				"PropertyEditor",
				"Slate",
				"SlateCore",
				"TedsEditorCompatibility",
				"TypedElementFramework",
				"TypedElementRuntime",
				"UnrealEd",
				"Component",
				"Verse",
				"VerseAssets",
				"VerseEngine",
				"VerseNative",
				"VerseSpatialMath",
				"uLangCore",
			}
			);

			// Editor modules in a plugin are uninstrumented by default. This one needs AutoRTFM: Verse spawning or
			// destroying an actor inside a transaction broadcasts GEngine's OnLevelActorAdded/Deleted, which
			// FDefaultComponentIconReconciler listens to.
			AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;
		}
	}
}
