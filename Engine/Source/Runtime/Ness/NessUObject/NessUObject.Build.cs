// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class NessUObject : ModuleRules
{
	public NessUObject(ReadOnlyTargetRules Target) : base(Target)
	{
		bValidateInternalApi = false; // for UE_INTERNAL FLinkerLoad::ResolveResource access

		bForceIncludeTestsFolder = true;

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"CoreUObject",
				"CorePreciseFP",
				"NessCore"
		});

		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.Add("JsonObjectGraph");	// for UE::JsonObjectGraph::Stringify for debugging
		}
	}
}
