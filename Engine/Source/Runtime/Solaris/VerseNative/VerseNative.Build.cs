// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseNative : ModuleRules
{
	public VerseNative(ReadOnlyTargetRules Target) : base(Target)
	{
		IWYUSupport = IWYUSupport.KeepAsIsForNow;

		bTreatAsEngineModule = true;

		SetupVerse("/Verse.org", VerseScope.PublicAPI, VerseVNI.Disabled);

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Json",
				"Projects",
				"uLangUE",
				"uLangCore",
				"VerseCompiler",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"CorePreciseFP",
				"JsonUtilities",
			}
		);

		if (Target.bBuildWithEditorOnlyData || Target.Type == TargetType.Server)
		{
			PublicDefinitions.Add("WITH_VERSE_COMPILER=1");
		}
		else
		{
			PublicDefinitions.Add("WITH_VERSE_COMPILER=0");
		}

		PublicDefinitions.Add("WITH_VERSE_NATIVE=1");

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
