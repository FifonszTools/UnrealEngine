// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EngineRuntimeScalability.h"
#include "CoreGlobals.h"
#include "GenericPlatform/GenericPlatformSurvey.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Parse.h"
#include "SynthBenchmark.h"

#if !UE_BUILD_SHIPPING

static TAutoConsoleVariable<float> CVarTestCPUPerfIndexOverride(
	TEXT("sg.Test.CPUPerfIndexOverride"), 0.0f,
	TEXT("Custom override for the CPU perf index returned by the GPU benchmark."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarTestGPUPerfIndexOverride(
	TEXT("sg.Test.GPUPerfIndexOverride"), 0.0f,
	TEXT("Custom override for the GPU perf index returned by the GPU benchmark."),
	ECVF_Default);

#endif

Scalability::FQualityLevels Scalability::BenchmarkQualityLevels(uint32 WorkScale, float CPUMultiplier, float GPUMultiplier)
{
	ensure((CPUMultiplier > 0.0f) && (GPUMultiplier > 0.0f));

	// benchmark the system

	TArray<float> CPUBenchmarkSteps;
	TArray<float> GPUBenchmarkSteps;

	FSynthBenchmarkResults SynthBenchmark;
	ISynthBenchmark::Get().Run(SynthBenchmark, true, WorkScale);

	float CPUPerfIndex = SynthBenchmark.ComputeCPUPerfIndex(/*out*/ &CPUBenchmarkSteps) * CPUMultiplier;
	float GPUPerfIndex = SynthBenchmark.ComputeGPUPerfIndex(/*out*/ &GPUBenchmarkSteps) * GPUMultiplier;

#if !UE_BUILD_SHIPPING
	if (CVarTestCPUPerfIndexOverride.GetValueOnAnyThread() > 0.0f)
	{
		CPUPerfIndex = CVarTestCPUPerfIndexOverride.GetValueOnAnyThread();
	}
	if (CVarTestGPUPerfIndexOverride.GetValueOnAnyThread() > 0.0f)
	{
		GPUPerfIndex = CVarTestGPUPerfIndexOverride.GetValueOnAnyThread();
	}
#endif

	// decide on the actual quality needed
	FQualityLevels Results = ComputeQualityLevelsFromPerfIndex(CPUPerfIndex, GPUPerfIndex);
	Results.CPUBenchmarkSteps = MoveTemp(CPUBenchmarkSteps);
	Results.GPUBenchmarkSteps = MoveTemp(GPUBenchmarkSteps);

	return Results;
}

void UE::EngineRuntime::ProcessScalabilityCommand(const TCHAR* Cmd, FOutputDevice& Ar)
{
	const TCHAR* Rest = Cmd;
	FString Token;
	if (FParse::Token(Rest, Token, true) && Token == TEXT("auto"))
	{
		Scalability::FQualityLevels State = Scalability::BenchmarkQualityLevels();
		Scalability::SetQualityLevels(State);
		Scalability::SaveState(GIsEditor ? GEditorSettingsIni : GGameUserSettingsIni);
		Scalability::LogCurrentSettings(State.CPUBenchmarkResults, State.GPUBenchmarkResults);
		return;
	}

	Scalability::ProcessCommand(Cmd, Ar);
}
