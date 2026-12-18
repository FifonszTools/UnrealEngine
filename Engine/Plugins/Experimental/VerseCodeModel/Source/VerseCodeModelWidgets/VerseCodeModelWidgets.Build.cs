// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseCodeModelWidgets : ModuleRules
{
	public VerseCodeModelWidgets(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// The widgets' public headers derive from Slate types and take them as arguments.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"Slate",
				"SlateCore",
				// The definition picker's listed section, a listing of the code model.
				"VerseCodeModel",
				// FVerseNamedColor, which the named-colour widgets hand to their events.
				"VerseCodeModelUtilities",
			}
			);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// OpenColorPicker, which lives here rather than in Slate.
				"AppFramework",
				// Not used directly: instantiating the Slate widget templates reaches TObjectPtr's reachability marking.
				"CoreUObject",
				// EKeys, for the Escape that closes the list of named colours.
				"InputCore",
			}
			);
	}
}
