// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RHIDefinitions.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "HAL/CriticalSection.h"
#include "Templates/SharedPointer.h"
#include "Templates/TypeHash.h"

#if HAS_GPU_STATS
#include "GPUProfiler.h"
#include "RenderGraphEvent.h"
#include "RHIGlobals.h"
#endif

class FWaterInputProxy;
class UCanvas;
class UWorld;

/** The pipeline and FFT categories follow their display order. */
enum class EWaterProfilingCategory : uint8
{
	UncategorizedInput,
	WaterDisplacements,
	PageTableUpdate,
	PageRequests,
	WaterInputs,
	CullInputsCPU,
	AtlasClear,
	InputCull,
	WaterQueries,
	FFTSpectrum,
	FFTSpectrumInit,
	FFTInverse,
	FFTMips,
	FFTVariance,
	WaveInputShape,
	WaveInputNormals,
	HeightfieldUpdate,
	HeightfieldInput,
	FoamUpdate,
	FoamInput
};

struct FWaterProfilingId
{
	EWaterProfilingCategory Category = EWaterProfilingCategory::UncategorizedInput;
	FString Label;
	int32 ViewIndex = 0;

	bool operator==(const FWaterProfilingId&) const = default;

	friend uint32 GetTypeHash(const FWaterProfilingId& Id)
	{
		return HashCombineFast(HashCombineFast(GetTypeHash(Id.Category), GetTypeHash(Id.Label)), GetTypeHash(Id.ViewIndex));
	}
};

/** Per-scene measurements. The GPU profiler may deliver results on a worker after scene destruction. */
class FWaterProfilingCollector
{
public:
	struct FEntry
	{
		FWaterProfilingId Id;
		double BusyMs = 0.0;
		double SmoothedMs = 0.0;
		uint64 Frame = 0;
		double LastUpdateSeconds = 0.0;
	};

	/** Combine repeated dispatches across views and simulation steps within one render frame. */
	void ReportTiming(const FWaterProfilingId& Id, double BusyMs, uint64 Frame);
	TArray<FEntry> GetEntries(double NowSeconds);

	/** Game-thread output for the owning world. */
	void LogTimings(const UWorld& World);
	void DrawTimings(UCanvas& Canvas);

private:
	FCriticalSection Lock;
	TMap<FWaterProfilingId, FEntry> Entries;
	double NextLogTime = 0.0;
	int32 PreviousInterval = -1;
};

namespace WaterProfiling
{
	bool IsEnabled();
	bool IsOverlayEnabled();
	bool IsLoggingEnabled();
	FString InputLabel(const FWaterInputProxy& Input);
}

#if HAS_GPU_STATS && RDG_EVENTS

namespace WaterProfiling
{
	void AddTimingMarker(FRDGBuilder& GraphBuilder);
}

/** The RHI owns the stat until the final timing callback. */
struct FWaterProfilingGPUStat final : UE::RHI::GPUProfiler::FGPUStat
{
	FWaterProfilingGPUStat(TSharedPtr<FWaterProfilingCollector> InCollector, FWaterProfilingId InId);
	virtual EOnTimingResultsAction OnTimingResults(UE::RHI::GPUProfiler::FQueue Queue, double BusyMs, double IdleMs, double WaitMs) override;

private:
	TSharedPtr<FWaterProfilingCollector> Collector;
	FWaterProfilingId Id;
	uint64 Frame;
};

// Keep label formatting inside the conditional so disabled instrumentation allocates nothing.
#define WATER_GPU_PROFILING_SCOPE(GraphBuilder, Collector, ...) \
	TOptional<TRDGEventScopeGuard<FRDGScope_RHI>> UE_JOIN(WaterTimingScope_, __LINE__); \
	RDG_EVENT_SCOPE_CONSTRUCT(UE_JOIN(WaterTimingScope_, __LINE__), GraphBuilder, (Collector) && GSupportsTimestampRenderQueries && WaterProfiling::IsEnabled(), \
		ERDGScopeFlags::Stat | ERDGScopeFlags::AlwaysEnable, \
		static_cast<UE::RHI::GPUProfiler::FGPUStat*>(new FWaterProfilingGPUStat(Collector, FWaterProfilingId{__VA_ARGS__})), TEXT("WaterProfiling"), nullptr); \
	if (UE_JOIN(WaterTimingScope_, __LINE__).IsSet()) \
	{ \
		WaterProfiling::AddTimingMarker(GraphBuilder); \
	}
#else
#define WATER_GPU_PROFILING_SCOPE(GraphBuilder, Collector, ...)
#endif
