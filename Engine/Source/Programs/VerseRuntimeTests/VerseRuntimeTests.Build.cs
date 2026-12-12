// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class VerseRuntimeTests : ModuleRules
{
	public VerseRuntimeTests(ReadOnlyTargetRules Target) : base(Target)
	{
		SetupVerse("/Verse.org/Tests/VerseRuntimeTests", VerseScope.InternalAPI);

		PrivateIncludePaths.Add(Path.Combine(EngineDirectory, "Plugins/Solaris/Source/Solaris/Private")); // HACK to be able to test Solaris plugin private systems
		PrivateIncludePaths.Add(Path.Combine(EngineDirectory, "Source/Runtime/CoreUObject/Private")); // VerseVM/Assembler headers are private to CoreUObject
		// The tests drive CoreUObject's Internal APIs (VerseVM/VVMExecutionBlock.h).
		// Program modules are outside the engine scope, so UBT does not pass them CoreUObject's Internal include path.
		PrivateIncludePaths.Add(Path.Combine(GetModuleDirectory("CoreUObject"), "Internal"));

		PrivateDependencyModuleNames.AddRange(new string[]{
			"VerseProgramHostServices",

			"ApplicationCore",
			"MainLoop",
			"Core",
			"CoreUObject",
			"Projects",
			"Solaris",
			"VerseCompiler",
			"uLangCore",
			"uLangUE",
			"VerseNative",
			"VerseVMCodeGen",
			"SolarisBridge",
			"SolarisTestUtils",
		});

		CppCompileWarningSettings.SwitchUnhandledEnumeratorWarningLevel = WarningLevel.Error;
		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
