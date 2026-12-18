// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
using UnrealBuildTool;

public class FoundationTests : TestModuleRules
{
	static FoundationTests()
	{
		if (InTestMode)
		{
			TestMetadata = new Metadata
			{
				TestName = "Foundation",
				TestShortName = "Foundation",
				ReportType = "testdata"
			};
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Linux);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Mac);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Android);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.IOS);

			TestMetadata.ModularLinkingPlatforms.Add(UnrealTargetPlatform.Win64);

			string PlatformCompilationArgs;
			foreach (var Platform in UnrealTargetPlatform.GetValidPlatforms())
			{
				if (Platform == UnrealTargetPlatform.Android)
				{
					PlatformCompilationArgs = "-allmodules -architectures=arm64";
				}
				else
				{
					PlatformCompilationArgs = "-allmodules";
				}
				TestMetadata.PlatformCompilationExtraArgs.Add(Platform, PlatformCompilationArgs);
			}

			// Platform-specific tags
			TestMetadata.PlatformTags.Add(UnrealTargetPlatform.Linux, "~[.]~[Slow]");
			TestMetadata.PlatformTags.Add(UnrealTargetPlatform.Android, "~[Perf]~[Slow]~[AndroidSkip]");

			// Allow Android run for this test
			// Will remove Android from PlatformsRunUnsupported as more diverse types of tests can run on this platform
			TestMetadata.PlatformsRunUnsupported.Remove(UnrealTargetPlatform.Android);
		}
	}
	public FoundationTests(ReadOnlyTargetRules Target) : base(Target, true)
	{
		bAllowUETypesInNamespaces = true;

		// The VersePathRegistry tests exercise AssetRegistry types declared under its Internal/ folder.
		// Internal include paths are only exposed to same-scope or engine modules, so opt in as an engine
		// test module (matches other LowLevelTests programs such as ChaosPhysicsTests).
		bTreatAsEngineModule = true;

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"Cbor",
				"CoreUObject",
				"TelemetryUtils",
				"AssetRegistry",
				"Serialization",
				"Sockets",
				"PakFile",
				"FoundationTestsEditorOnly", // A module whose reflected types are all inside #if WITH_EDITOR
				"FoundationTestsPartialOwner", // Classes with partials in this module
				"FoundationTestsPartialOnly" // A module whose only reflected type is a partial
			});

		// ZenOplogUtils relies on BuildServerInterface which only runs on desktop platforms
		if (Target.Platform.IsInGroup(UnrealPlatformGroup.Desktop))
		{
			PrivateDependencyModuleNames.Add("ZenOplogUtils");
		}

		PrivateIncludePathModuleNames.AddRange(new string[] { 
			"NetCore"
		});

		if (Target.bBuildWithEditorOnlyData)
		{
			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"DerivedDataCache",
					"DesktopPlatform",
					"NetworkCacheStores",
					"ShaderBuild",
					"ShaderPreprocessor"
				});
		}

		if (Target.bCompileAgainstEngine)
		{
			PrivateIncludePathModuleNames.AddRange(new string[]{ "SlateCore" });
		}

		if (Target.bBuildWithEditorOnlyData &&
			(Target.Platform == UnrealTargetPlatform.Mac ||
			 Target.Platform == UnrealTargetPlatform.Win64 ||
			 Target.Platform == UnrealTargetPlatform.Linux))
		{
			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"ShaderCompilerCommon",
				});
		}
	}
}