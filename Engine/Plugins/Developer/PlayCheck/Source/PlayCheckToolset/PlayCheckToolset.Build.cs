// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class PlayCheckToolset : ModuleRules
{
	public PlayCheckToolset(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		IWYUSupport = IWYUSupport.Full;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
			}
		);

		// UE 6.0 and later only: ToolsetCore, AIRuntimeCallable and AsyncFunctionResult have no 5.x form. The
		// runtime PlayCheck module keeps its UE_VERSION gates so it alone can still be carried back to 5.x.
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AsyncFunctionResult",
				"CoreUObject",
				"Engine",
				"EnhancedInput",
				"ImageCore",
				"ImageWrapper",
				"InputCore",
				"Json",
				"PlayCheck",
				// GetPlayWorld and FindViewingPlayerController live there.
				"PlayCheckScene",
				// RaiseToolError lives there, shared with the scene query toolset.
				"PlayCheckSceneToolset",
				// The tests find the skill bundles through IPluginManager.
				"Projects",
				"ToolsetCore",
				"ToolsetRegistry",
			}
		);
	}
}
