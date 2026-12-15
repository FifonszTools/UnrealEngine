// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

/**
 * The Solaris plugin's module above Engine: whatever lower level modules like Solaris and BPVerseInterop need from the Engine module and from
 * engine plugins, which they do not depend on so that they can sit below Engine.
 */
public class SolarisEngine : ModuleRules
{
	public SolarisEngine(ReadOnlyTargetRules Target) : base(Target)
	{
		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"BPVerseInterop",
				"Core",
				"CoreUObject",
				"Engine",
				"GameFeatures",
				"Solaris",
				"VerseNative",
			}
		);

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
