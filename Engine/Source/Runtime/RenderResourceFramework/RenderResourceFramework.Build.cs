// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class RenderResourceFramework : ModuleRules
{
	public RenderResourceFramework(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
			});

		// Change notices are render commands.
		PrivateDependencyModuleNames.Add("RenderCore");

		if (Target.bBuildEditor)
		{
			// TRenderResourceCreation is a header template over the DDC record API.
			PublicDependencyModuleNames.Add("DerivedDataCache");
			PrivateIncludePathModuleNames.Add("TargetPlatform");
		}
	}
}
