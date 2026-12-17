// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadencePerfCounters.h"

#include "Misc/AssertionMacros.h"

CSV_DEFINE_CATEGORY_MODULE(CADENCEINPUT_API, Cadence, true);

DECLARE_CYCLE_STAT(TEXT("Frame"), STAT_Cadence_Frame, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("WorldTick"), STAT_Cadence_WorldTick, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("SyncTracked"), STAT_Cadence_SyncTracked, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Capture"), STAT_Cadence_Capture, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Receive"), STAT_Cadence_Receive, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Judge"), STAT_Cadence_Judge, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Rewind"), STAT_Cadence_Rewind, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("HeadRestore"), STAT_Cadence_HeadRestore, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("AlignmentStep"), STAT_Cadence_AlignmentStep, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("ResimFrame"), STAT_Cadence_ResimFrame, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Recapture"), STAT_Cadence_Recapture, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("PhysicsResim"), STAT_Cadence_PhysicsResim, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("InputSend"), STAT_Cadence_InputSend, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("InputIngest"), STAT_Cadence_InputIngest, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("InputApply"), STAT_Cadence_InputApply, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("InputFanOut"), STAT_Cadence_InputFanOut, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("InputRefire"), STAT_Cadence_InputRefire, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("VerseResim"), STAT_Cadence_VerseResim, STATGROUP_Cadence);
DECLARE_CYCLE_STAT(TEXT("Record"), STAT_Cadence_Record, STATGROUP_Cadence);

namespace UE::Cadence
{
	namespace Private
	{
		struct FPhaseInfo
		{
			const TCHAR* Name;
			const char* AnsiName;
		};

		static const FPhaseInfo GPhaseInfos[] =
		{
			{ TEXT("Frame"), "Frame" },
			{ TEXT("WorldTick"), "WorldTick" },
			{ TEXT("SyncTracked"), "SyncTracked" },
			{ TEXT("Capture"), "Capture" },
			{ TEXT("Receive"), "Receive" },
			{ TEXT("Judge"), "Judge" },
			{ TEXT("Rewind"), "Rewind" },
			{ TEXT("HeadRestore"), "HeadRestore" },
			{ TEXT("AlignmentStep"), "AlignmentStep" },
			{ TEXT("ResimFrame"), "ResimFrame" },
			{ TEXT("Recapture"), "Recapture" },
			{ TEXT("PhysicsResim"), "PhysicsResim" },
			{ TEXT("InputSend"), "InputSend" },
			{ TEXT("InputIngest"), "InputIngest" },
			{ TEXT("InputApply"), "InputApply" },
			{ TEXT("InputFanOut"), "InputFanOut" },
			{ TEXT("InputRefire"), "InputRefire" },
			{ TEXT("VerseResim"), "VerseResim" },
			{ TEXT("Record"), "Record" },
		};
		static_assert(UE_ARRAY_COUNT(GPhaseInfos) == static_cast<int32>(EPerfPhase::Count), "every perf phase needs a name");

#if STATS
		static TStatId GetPhaseStatId(EPerfPhase Phase)
		{
			switch (Phase)
			{
			case EPerfPhase::Frame: return GET_STATID(STAT_Cadence_Frame);
			case EPerfPhase::WorldTick: return GET_STATID(STAT_Cadence_WorldTick);
			case EPerfPhase::SyncTracked: return GET_STATID(STAT_Cadence_SyncTracked);
			case EPerfPhase::Capture: return GET_STATID(STAT_Cadence_Capture);
			case EPerfPhase::Receive: return GET_STATID(STAT_Cadence_Receive);
			case EPerfPhase::Judge: return GET_STATID(STAT_Cadence_Judge);
			case EPerfPhase::Rewind: return GET_STATID(STAT_Cadence_Rewind);
			case EPerfPhase::HeadRestore: return GET_STATID(STAT_Cadence_HeadRestore);
			case EPerfPhase::AlignmentStep: return GET_STATID(STAT_Cadence_AlignmentStep);
			case EPerfPhase::ResimFrame: return GET_STATID(STAT_Cadence_ResimFrame);
			case EPerfPhase::Recapture: return GET_STATID(STAT_Cadence_Recapture);
			case EPerfPhase::PhysicsResim: return GET_STATID(STAT_Cadence_PhysicsResim);
			case EPerfPhase::InputSend: return GET_STATID(STAT_Cadence_InputSend);
			case EPerfPhase::InputIngest: return GET_STATID(STAT_Cadence_InputIngest);
			case EPerfPhase::InputApply: return GET_STATID(STAT_Cadence_InputApply);
			case EPerfPhase::InputFanOut: return GET_STATID(STAT_Cadence_InputFanOut);
			case EPerfPhase::InputRefire: return GET_STATID(STAT_Cadence_InputRefire);
			case EPerfPhase::VerseResim: return GET_STATID(STAT_Cadence_VerseResim);
			case EPerfPhase::Record: return GET_STATID(STAT_Cadence_Record);
			default: return TStatId();
			}
		}
#endif
	}

	const TCHAR* PerfPhaseName(EPerfPhase Phase)
	{
		const int32 Index = static_cast<int32>(Phase);
		return (Index >= 0 && Index < static_cast<int32>(EPerfPhase::Count)) ? Private::GPhaseInfos[Index].Name : TEXT("Unknown");
	}

#if CADENCE_PERF_COUNTERS
	void FCadencePerfCounters::BeginFrame()
	{
		for (FPhase& Phase : Frame)
		{
			Phase = FPhase();
		}
		++NumFrames;
	}

	void FCadencePerfCounters::Reset()
	{
		for (FPhase& Phase : Frame)
		{
			Phase = FPhase();
		}
		for (FPhase& Phase : Total)
		{
			Phase = FPhase();
		}
		NumFrames = 0;
	}

	void FCadencePerfCounters::Add(EPerfPhase Phase, uint64 Cycles)
	{
		const int32 Index = static_cast<int32>(Phase);
		Frame[Index].Cycles += Cycles;
		++Frame[Index].Calls;
		Total[Index].Cycles += Cycles;
		++Total[Index].Calls;
	}
#endif

#if CADENCE_PERF_SCOPES
	FCadencePerfScope::FCadencePerfScope(FCadencePerfCounters* InCounters, EPerfPhase InPhase)
		: Counters(InCounters)
		, Phase(InPhase)
	{
		/** A phase nested in itself is one interval: an inner scope adds to neither the counters nor the stat and CSV scopes. */
		bOutermost = (Counters == nullptr) || (Counters->Depth[static_cast<int32>(Phase)]++ == 0);
		if (!bOutermost)
		{
			return;
		}
#if CADENCE_PERF_COUNTERS
		StartCycles = FPlatformTime::Cycles64();
#endif
#if STATS
		StatScope.Emplace(Private::GetPhaseStatId(InPhase));
#endif
#if CSV_PROFILER
		CsvScope.Emplace(Private::GPhaseInfos[static_cast<int32>(InPhase)].AnsiName, CSV_CATEGORY_INDEX(Cadence));
#endif
	}

	FCadencePerfScope::~FCadencePerfScope()
	{
		if (Counters == nullptr)
		{
			return;
		}
		--Counters->Depth[static_cast<int32>(Phase)];
#if CADENCE_PERF_COUNTERS
		if (bOutermost)
		{
			Counters->Add(Phase, FPlatformTime::Cycles64() - StartCycles);
		}
#endif
	}
#endif

	void FCadenceMemoryFootprint::Add(FName Name, uint64 Bytes, uint64 Count)
	{
		for (FEntry& Entry : Entries)
		{
			if (Entry.Name == Name)
			{
				Entry.Bytes += Bytes;
				Entry.Count += Count;
				return;
			}
		}
		Entries.Add(FEntry{ Name, Bytes, Count });
	}

	uint64 FCadenceMemoryFootprint::TotalBytes() const
	{
		uint64 Total = 0;
		for (const FEntry& Entry : Entries)
		{
			Total += Entry.Bytes;
		}
		return Total;
	}

	const FCadenceMemoryFootprint::FEntry* FCadenceMemoryFootprint::Find(FName Name) const
	{
		return Entries.FindByPredicate([Name](const FEntry& Entry) { return Entry.Name == Name; });
	}
}
