// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System;
using System.IO; // for Path
using EpicGames.Core;
using Microsoft.Extensions.Logging;

public class VerseVMCodeGen : ModuleRules
{
	public VerseVMCodeGen(ReadOnlyTargetRules Target) : base(Target)
	{
		FPSemantics = FPSemanticsMode.Precise;
		PCHUsage = PCHUsageMode.NoPCHs;
		bRequiresImplementModule = false;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"uLangUE",
				"VerseCompiler",
				"uLangCore",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",
			}
		);

		SetupVerse();

		if (Target.bBuildWithEditorOnlyData || Target.Type == TargetType.Server)
		{
			PublicDefinitions.Add("WITH_VERSE_COMPILER=1");
		}
		else
		{
			PublicDefinitions.Add("WITH_VERSE_COMPILER=0");
		}

		// uLang is built and placed in Engine/Binaries/<Platform>/NotForLicensees. We need to check this location for runtime depends
		string EngineDir = Path.GetFullPath(Target.RelativeEnginePath);
		if (Target.IsInPlatformGroup(UnrealPlatformGroup.Unix))
		{
			PrivateRuntimeLibraryPaths.Add(Path.Combine(EngineDir, "Restricted/NotForLicensees/Binaries", Target.Platform.ToString()));
		}

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;

		AutoRTFM.DefaultMode = AutoRTFMMode.Disabled;
	}
}
