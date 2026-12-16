// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseInput : ModuleRules
{
	public VerseInput(ReadOnlyTargetRules Target) : base(Target)
	{
		SetupVerse("/Verse.org", VerseScope.PublicAPI);
		
		// Uncomment this line to make for easier debugging 
		//OptimizeCode = CodeOptimization.Never;

		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"CadenceInput",
				"Core",
				"EntitySimulation",
				"Verse",
				"VerseEngine",
				"VerseNative"
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"ApplicationCore",
				"AutoRTFM",
				"CommonInput",
				"CoreUObject",
				"DeveloperSettings",
				"Engine",
				"EnhancedInput",
				"Entity",
				"EpicGamesEngineRestricted",
				"EpicGamesTemporary",
				"InputCore",
				"LocalizableMessage",
				"NetCore",
				"Slate",
				"SlateCore",
				"Solaris",
				"uLangCore",
				"VerseAssets",
				"VersePredicts",
				"VerseRestricted",
				"VerseSimulation",
				"VerseSpatialMath",
			}
		);
		
		// This is required to get the pre/post notifies working on FFastArraySerializer
		SetupIrisSupport(Target);
	}
}