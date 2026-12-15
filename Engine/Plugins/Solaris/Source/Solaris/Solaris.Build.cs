// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;
using System.IO; // for Path

public class Solaris : ModuleRules
{
	public Solaris(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"AssetRegistry",
				"Core",
				"CorePreciseFP",
				"CoreUObject",
				"Projects",
				"VerseInterface",
				"uLangCore",
				// NOTE: We explicitly exclude the Engine module, to facilitate the tLangVPL program dependency
				//"Engine",
				"VerseNative",
				"SolarisCore",
				"VerseVMCodeGen",
				"SolarisBridge",
				"VersePredicts",
				"VerseCompiler",
				// SolarisLatentTask.h: the latent call task is the BPVerse latent bridge's waiter.
				"BPVerseInterop"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Json",
				"SolarisBridge",
				"uLangJSON",
				"uLangUE"
			}
		);

		if (Target.bCompileAgainstEngine)
		{
			PublicDependencyModuleNames.Add("GameFeatures");
			PrivateDependencyModuleNames.Add("Engine");
		}

		if (Target.bBuildWithEditorOnlyData)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"uLangIdeSupport",
					"uLangDigests",
					"VerseCompiler"
				}
			);

			// DerivedDataCache only supports desktop platforms. Solaris only uses it under WITH_EDITORONLY_DATA,
			// which is 0 on platforms that can't support editor-only data, even when the target builds with it.
			if (Target.Platform.IsInGroup(UnrealPlatformGroup.Desktop))
			{
				PrivateDependencyModuleNames.Add("DerivedDataCache");
			}

			PublicDefinitions.Add("WITH_VERSE_COMPILER=1");
		}
		else
		{
			if (Target.Type == TargetType.Server)
			{
				// Allow servers to compile Verse
				PrivateDependencyModuleNames.AddRange(
					new string[]
					{
						"uLangIdeSupport",
						"uLangDigests",
						"VerseCompiler"
					}
				);

				PublicDefinitions.Add("WITH_VERSE_COMPILER=1");
			}
			else
			{
				PublicDefinitions.Add("WITH_VERSE_COMPILER=0");
			}
			PrivateDependencyModuleNames.Add("AssetRegistry");
		}

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[]
				{
					"TargetPlatform",
				}
			);
		}

		SetupVerse();

		if (Target.Type == TargetType.Program)
		{
			PublicDefinitions.Add("WITH_SOL_REFLECTION=0");
		}
		else
		{
			PublicDefinitions.Add("WITH_SOL_REFLECTION=1");
		}

		if (Target.Configuration != UnrealTargetConfiguration.Shipping)
		{
			PublicDefinitions.Add("WITH_SOL_DISASSEMBLY=1");
			PrivateDependencyModuleNames.Add("ScriptDisassembler");
		}
		else
		{
			PublicDefinitions.Add("WITH_SOL_DISASSEMBLY=0");
		}

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
