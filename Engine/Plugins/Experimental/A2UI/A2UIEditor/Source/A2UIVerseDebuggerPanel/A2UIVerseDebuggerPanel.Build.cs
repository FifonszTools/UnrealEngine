// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class A2UIVerseDebuggerPanel : ModuleRules
{
	public A2UIVerseDebuggerPanel(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// MakeSurfaceWidget, which draws the verse_layout surface for the class view.
				"A2UIEditor",
				// SA2UISurface, whose built components and data model the tests read.
				"A2UISlate",
				// The layout store that says whether a class has a layout file.
				"A2UIVerse",
				"Core",
				"CoreUObject",
				"Json",
				"Slate",
				"SlateCore",
				"VerseCodeModel",
				// The class view the surface is registered with as an extension.
				"VerseCodeModelDebugger",
			}
			);
	}
}
