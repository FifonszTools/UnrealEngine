// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// The phases of a Cadence frame timed into per-world counters, stat Cadence and the Cadence CSV category, and the bytes Cadence owns by structure.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "HAL/PlatformTime.h"
#include "Misc/Optional.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Stats/Stats.h"
#include "UObject/NameTypes.h"

#define UE_API CADENCEINPUT_API

/** The per-phase counters are development tooling, compiled out of shipping builds; a scope there keeps its CSV stat alone, where the profiler is built in. */
#ifndef CADENCE_PERF_COUNTERS
#define CADENCE_PERF_COUNTERS (!UE_BUILD_SHIPPING)
#endif
/** Whether a perf scope has anything to emit, the counters, stat Cadence or the CSV stat; none of it compiles otherwise. */
#define CADENCE_PERF_SCOPES (CADENCE_PERF_COUNTERS || STATS || CSV_PROFILER)

DECLARE_STATS_GROUP(TEXT("Cadence"), STATGROUP_Cadence, STATCAT_Advanced);
CSV_DECLARE_CATEGORY_MODULE_EXTERN(CADENCEINPUT_API, Cadence);

namespace UE::Cadence
{
	/** The timed phases of a Cadence frame; Frame holds every other one, WorldTick is the engine's tick inside it. */
	enum class EPerfPhase : uint8
	{
		Frame,
		WorldTick,
		SyncTracked,
		Capture,
		Receive,
		Judge,
		Rewind,
		HeadRestore,
		AlignmentStep,
		ResimFrame,
		Recapture,
		PhysicsResim,
		InputSend,
		InputIngest,
		InputApply,
		InputFanOut,
		InputRefire,
		VerseResim,
		Record,
		Count
	};

	UE_API const TCHAR* PerfPhaseName(EPerfPhase Phase);

	/** Cycles and calls per phase for the current outer frame and since the last reset; a phase nested in itself counts once. */
	struct FCadencePerfCounters
	{
#if CADENCE_PERF_COUNTERS
		struct FPhase
		{
			uint64 Cycles = 0;
			uint64 Calls = 0;
		};

		FPhase Frame[static_cast<int32>(EPerfPhase::Count)];
		FPhase Total[static_cast<int32>(EPerfPhase::Count)];
		uint64 NumFrames = 0;

		/** Starts an outer frame: the frame's phases begin at zero. */
		UE_API void BeginFrame();
		UE_API void Reset();
		UE_API void Add(EPerfPhase Phase, uint64 Cycles);

		static double CyclesToMilliseconds(uint64 Cycles)
		{
			return FPlatformTime::ToMilliseconds64(Cycles);
		}
#else
		/** Shipping: the same calls with nothing behind them, so every site compiles to nothing. */
		void BeginFrame() {}
		void Reset() {}
#endif

#if CADENCE_PERF_SCOPES
		/** Nesting depth per phase, so an inner scope of the same phase adds nothing. */
		uint8 Depth[static_cast<int32>(EPerfPhase::Count)] = {};
#endif
	};

	/** Times one phase into Counters (null times nothing) and emits the phase's stat Cadence cycle counter and Cadence CSV stat, from the outermost scope of a phase alone. */
	class FCadencePerfScope
	{
	public:
#if CADENCE_PERF_SCOPES
		UE_API FCadencePerfScope(FCadencePerfCounters* InCounters, EPerfPhase InPhase);
		UE_API ~FCadencePerfScope();
#else
		FCadencePerfScope(FCadencePerfCounters*, EPerfPhase) {}
#endif

		FCadencePerfScope(const FCadencePerfScope&) = delete;
		FCadencePerfScope& operator=(const FCadencePerfScope&) = delete;

#if CADENCE_PERF_SCOPES
	private:
		FCadencePerfCounters* Counters;
		EPerfPhase Phase;
		bool bOutermost = false;
#if CADENCE_PERF_COUNTERS
		uint64 StartCycles = 0;
#endif
#if STATS
		TOptional<FScopeCycleCounter> StatScope;
#endif
#if CSV_PROFILER
		TOptional<FScopedCsvStat> CsvScope;
#endif
#endif
	};

	/** Bytes Cadence owns by structure, with the count of what each holds: what a perf spec compares between runs and cadence.Debug.DumpMemory prints. */
	struct FCadenceMemoryFootprint
	{
		struct FEntry
		{
			FName Name;
			uint64 Bytes = 0;
			uint64 Count = 0;
		};

		TArray<FEntry> Entries;

		/** Adds to Name's entry, creating it on first use. */
		UE_API void Add(FName Name, uint64 Bytes, uint64 Count = 0);
		UE_API uint64 TotalBytes() const;
		UE_API const FEntry* Find(FName Name) const;
	};
}

#undef UE_API
