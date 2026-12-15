// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

/**
 * The BPVerse dialect's engine interop, shared by the Verse backends: a backend-neutral description of every crossing
 * between Verse and UE reflection (the binding rules, the call, override and property plans, the conversion table)
 * and the runtime services around those crossings (per-actor content scopes, the dialect entry thunk and its error
 * policy, the latent call bridge). Each backend lowers the description: the Blueprint VM backend in Solaris emits
 * bytecode from it. Nothing here depends on the Verse compiler, so it is usable at run time in a cooked game.
 */
public class BPVerseInterop : ModuleRules
{
	public BPVerseInterop(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				// verse::MakeContentScope and the verse::string conversions; kept out of the public headers.
				"SolarisCore",
				"VerseNative",
			}
		);

		// As Solaris: the tLangVPL and VerseTestScriptCmd programs build without the Engine module.
		if (Target.bCompileAgainstEngine)
		{
			PrivateDependencyModuleNames.Add("Engine");
		}

		// As Solaris gets from SetupVerse(): the conversions moved here from Solaris keep its floating point semantics.
		FPSemantics = FPSemanticsMode.Precise;

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;
	}
}
