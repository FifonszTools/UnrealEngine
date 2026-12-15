// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

[SupportedPlatforms(UnrealPlatformClass.All)]
public class ChaosTestHarnessTarget : TestTargetRules
{
	/// <summary>
	/// The modules whose Tests folders Chaos test targets compile. -allmodules would otherwise compile the tests of
	/// every module the engine pulls in, and the [@ChaosTests] filter never runs those.
	/// </summary>
	public static readonly string[] ChaosTestModuleNames = ["ChaosCore", "Chaos", "ChaosSpatialPartitions"];

	public ChaosTestHarnessTarget(TargetInfo Target) : base(Target)
	{
		bCompileAgainstEngine = true;
		bCompileAgainstCoreUObject = true;
		bCompileAgainstApplicationCore = true;
		bMockEngineDefaults = true;
		bUsePlatformFileStub = true;

		bWithLowLevelTestsOverride = true;

		// Respect an explicit -SelectModules or -ExclusiveTestModules on the command line
		if (ExclusiveTestModuleNames.Count == 0)
		{
			ExclusiveTestModuleNames = [.. ChaosTestModuleNames];
		}

		GlobalDefinitions.Add("CATCH_CONFIG_ENABLE_BENCHMARKING=1");

		bWarningsAsErrors = true;
	}
}