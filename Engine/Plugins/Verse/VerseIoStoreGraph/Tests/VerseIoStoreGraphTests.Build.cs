// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class VerseIoStoreGraphTests : TestModuleRules
{
	static VerseIoStoreGraphTests()
	{
		TestMetadata = new Metadata
		{
			TestName = "VerseIoStoreGraph",
			TestShortName = "VerseIoStoreGraph"
		};
	}

	public VerseIoStoreGraphTests(ReadOnlyTargetRules Target) : base(Target)
	{
		OptimizeCode = CodeOptimization.Never;

		// VerseCollapsedReferences.h is header-only over VerseNative's IAssetUsageGraph, which VerseIoStoreGraph itself
		// only depends on in the editor.
		PrivateIncludePathModuleNames.Add("VerseNative");

		// For IIoStoreReferenceEditor, which the injector test fakes. Abstract, so no link dependency.
		PrivateIncludePathModuleNames.Add("IoStoreUtilities");

		PrivateDependencyModuleNames.AddRange([
			"Core",
			"CoreUObject",
			"uLangCore",
			"VerseIoStoreGraph"
		]);
	}
}
