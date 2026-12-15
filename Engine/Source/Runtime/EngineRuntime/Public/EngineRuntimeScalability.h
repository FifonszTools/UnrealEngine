// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Scalability.h"

#define UE_API ENGINERUNTIME_API

class FOutputDevice;

namespace Scalability
{
	/**
	 * Runs the synthetic benchmark (SynthBenchmark) and turns its CPU and GPU perf indices into quality levels with
	 * ComputeQualityLevelsFromPerfIndex. Outside Shipping, sg.Test.CPUPerfIndexOverride and sg.Test.GPUPerfIndexOverride
	 * replace the measured indices when above 0.
	 */
	UE_API FQualityLevels BenchmarkQualityLevels(uint32 WorkScale = 10, float CPUMultiplier = 1.0f, float GPUMultiplier = 1.0f);
}

namespace UE::EngineRuntime
{
	/**
	 * The "scalability" console command. "auto" benchmarks, applies and saves the levels, then logs them with the
	 * benchmark values; every other token goes to Scalability::ProcessCommand.
	 */
	UE_API void ProcessScalabilityCommand(const TCHAR* Cmd, FOutputDevice& Ar);
}

#undef UE_API
