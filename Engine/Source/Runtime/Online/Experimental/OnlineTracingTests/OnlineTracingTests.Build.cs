// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.IO;
using UnrealBuildTool;

public class OnlineTracingTests : TestModuleRules
{
	static OnlineTracingTests()
	{
		TestMetadata = new Metadata();
		TestMetadata.TestName = "OnlineTracing";
		TestMetadata.TestShortName = "OnlineTracing";
	}

	public OnlineTracingTests(ReadOnlyTargetRules Target) : base(Target)
	{
		// Optimized as instrumented game code is, so the benchmarks measure real call sites; Debug stays unoptimized.
		OptimizeCode = CodeOptimization.InNonDebugBuilds;

		// TestModuleRules already turns unity and precompiled headers off; this keeps unity off, because
		// MacroCompiledOutTests.cpp sets UE_ONLINE_TRACING_ENABLED to 0 for itself and must never share a unity file
		// or a precompiled header with another file.
		bUseUnity = false;

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"EventLoop",
				"Json",
				"OnlineTracing",
				"OnlineTracingInterface",
				"OnlineTracingTestSupport"
			});

		// The span pool's types are private to OnlineTracing; its tests reach them through its private headers.
		PrivateIncludePaths.Add(Path.Combine(GetModuleDirectory("OnlineTracing"), "Private"));
	}
}
