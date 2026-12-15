// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	// DNA3Tools' library compiled from source at the revision DNA3VendoredRevisions.h records.
	// Editor-only: conversion happens at import, never at runtime. RDF and RAF, which its converters and
	// comparisons read, are the DNACalib2 and GeneSplicer plugins', compiled into their library modules.
	public class DNA3ToolsLib : ModuleRules
	{
		public DNA3ToolsLib(ReadOnlyTargetRules Target) : base(Target)
		{
			Type = ModuleType.CPlusPlus;
			IWYUSupport = IWYUSupport.None;
			PCHUsage = PCHUsageMode.NoPCHs;
			bUseUnity = false;
			bDisableStaticAnalysis = true;

			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"RigLogicLib",
					"DNA3Lib",
					"DNACalib2Lib",
					"GeneSplicerLib"
				}
			);

			// The format-order extension is authored against DNA3's extension tier, which DNA3Lib's Internal gives every module
			// of the plugin that depends on it; its headers refuse a translation unit without this define.
			PrivateDefinitions.Add("DNA3_EXTENSION_AUTHOR=1");

			if (Target.LinkType != TargetLinkType.Monolithic)
			{
				PrivateDefinitions.Add("DNA3TOOLS_BUILD_SHARED");
				PublicDefinitions.Add("DNA3TOOLS_SHARED");
			}
		}
	}
}
