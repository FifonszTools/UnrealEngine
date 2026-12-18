// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderPreloadMissStats.h"
#include "ShaderPreloadMissStatsPrivate.h"

#include "Algo/Sort.h"
#include "Async/Fundamental/Task.h"
#include "Containers/Map.h"
#include "CoreGlobals.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTLS.h"
#include "HAL/ThreadManager.h"
#include "Misc/ScopeLock.h"
#include "ShaderCodeLibrary.h"
#include "Templates/Tuple.h"

namespace UE::ShaderLibrary::Private
{
	thread_local FShaderPreloadWaitRecord GLastShaderPreloadWait;
	static thread_local int32 GAllowPreloadWaitDepth = 0;

	static int32 GShaderPreloadMissStats = 0;
	static FAutoConsoleVariableRef CVarShaderPreloadMissStats(
		TEXT("r.ShaderCodeLibrary.PreloadMissStats"),
		GShaderPreloadMissStats,
		TEXT("If non-zero, count blocking waits for shader preloads and keep a per shader map list of the shaders that waited.\n")
		TEXT("Read with r.ShaderCodeLibrary.DumpPreloadMisses."),
		ECVF_Default);

	static constexpr int32 MaxTrackedShaderPreloadMisses = 256;

	/** Latest span of overlapping waits, so threads blocked on the same read count once (see AddWaitToSpan). */
	struct FShaderPreloadWaitSpan
	{
		uint64 StartUs = 0;
		uint64 EndUs = 0;
	};

	// Wait times count wall time: a wait that overlaps the current span adds only the part outside it, a later one starts a new span.
	// Waits arrive in any order, so an old wait recorded after a newer span started is added in full.
	static uint64 AddWaitToSpan(FShaderPreloadWaitSpan& Span, uint64 StartUs, uint64 EndUs)
	{
		if (StartUs > Span.EndUs || EndUs < Span.StartUs)
		{
			if (StartUs > Span.EndUs)
			{
				Span = { StartUs, EndUs };
			}
			return EndUs - StartUs;
		}
		const uint64 AddedUs = (StartUs < Span.StartUs ? Span.StartUs - StartUs : 0) + (EndUs > Span.EndUs ? EndUs - Span.EndUs : 0);
		Span = { FMath::Min(StartUs, Span.StartUs), FMath::Max(EndUs, Span.EndUs) };
		return AddedUs;
	}

	/** Counters since the last reset. Guarded by GShaderPreloadStatsLock, like the miss table, so a reset clears both at once. */
	struct FShaderPreloadCounters
	{
		uint32 NumWaits = 0;
		uint32 NumColdWaits = 0;
		uint32 NumCritWaits = 0;
		uint32 NumDroppedMisses = 0;
		uint64 TotalWaitUs = 0;
		uint64 CritWaitUs = 0;
		uint64 MaxWaitUs = 0;
		FShaderPreloadWaitSpan Span;
		/** Critical waits only: a critical wait inside a span a non-critical wait already covers still adds critical time. */
		FShaderPreloadWaitSpan CritSpan;
	};

	using FShaderPreloadMissKey = TTuple<FShaderHash, FShaderHash>;

	struct FTrackedShaderPreloadMiss
	{
		FShaderPreloadMiss Miss;
		FShaderPreloadWaitSpan Span;
		FShaderPreloadWaitSpan CritSpan;
	};

	// Only taken after a blocking wait for a preload, or to read the stats.
	static FCriticalSection GShaderPreloadStatsLock;
	static FShaderPreloadCounters GShaderPreloadCounters;
	static TMap<FShaderPreloadMissKey, FTrackedShaderPreloadMiss> GShaderPreloadMisses;

	/** Order of the miss list: critical wait, then total wait. */
	static bool IsWorseMiss(const FShaderPreloadMiss& A, const FShaderPreloadMiss& B)
	{
		if (A.CritWaitMs != B.CritWaitMs)
		{
			return A.CritWaitMs > B.CritWaitMs;
		}
		return A.TotalWaitMs > B.TotalWaitMs;
	}

	void RecordShaderPreloadWait(float WaitMs, bool bCold)
	{
		if (GShaderPreloadMissStats == 0)
		{
			return;
		}

		const uint64 WaitUs = (uint64)(FMath::Max(WaitMs, 0.0f) * 1000.0f);
		const uint64 EndUs = (uint64)(FPlatformTime::Seconds() * 1000000.0);
		const uint64 StartUs = EndUs - FMath::Min(WaitUs, EndUs);
		const bool bCritical = IsShaderPreloadWaitCritical();
		{
			FScopeLock Lock(&GShaderPreloadStatsLock);
			FShaderPreloadCounters& Counters = GShaderPreloadCounters;
			++Counters.NumWaits;
			Counters.NumColdWaits += bCold ? 1 : 0;
			Counters.NumCritWaits += bCritical ? 1 : 0;
			Counters.TotalWaitUs += AddWaitToSpan(Counters.Span, StartUs, EndUs);
			Counters.CritWaitUs += bCritical ? AddWaitToSpan(Counters.CritSpan, StartUs, EndUs) : 0;
			Counters.MaxWaitUs = FMath::Max(Counters.MaxWaitUs, WaitUs);
		}

		GLastShaderPreloadWait = { .WaitMs = WaitMs, .StartUs = StartUs, .EndUs = EndUs, .bWaited = true, .bCold = bCold, .bCritical = bCritical };
	}

	bool IsShaderPreloadWaitCritical()
	{
		// Main threads also wait on workers (RDG parallel execute), so the waiting thread alone doesn't tell; only work
		// known to be off the frame is excluded. IsInAsyncLoadingThread() would also match PostLoad on the game thread.
		return GAllowPreloadWaitDepth == 0 && !IsInActualLoadingThread() && !IsInParallelLoadingThread();
	}

	FString GetShaderPreloadWaitContext()
	{
		const LowLevelTasks::FSchedulableTask* ActiveTask = LowLevelTasks::FSchedulableTask::GetActiveTask();
		const TCHAR* TaskName = ActiveTask ? ActiveTask->GetDebugName() : nullptr;
		return FString::Printf(TEXT("Thread: '%s', Task: '%s' (%s)")
			, *FThreadManager::GetThreadName(FPlatformTLS::GetCurrentThreadId())
			, TaskName ? TaskName : TEXT("")
			, ActiveTask ? LowLevelTasks::ToString(ActiveTask->GetPriority()) : TEXT("no task"));
	}

	void RecordShaderPreloadMiss(const FShaderHash& ShaderMapHash, const FShaderHash& ShaderHash, const FShaderPreloadWaitRecord& Wait)
	{
		const FShaderPreloadMissKey Key(ShaderMapHash, ShaderHash);

		FScopeLock Lock(&GShaderPreloadStatsLock);
		if (FTrackedShaderPreloadMiss* Tracked = GShaderPreloadMisses.Find(Key))
		{
			Tracked->Miss.TotalWaitMs += (float)AddWaitToSpan(Tracked->Span, Wait.StartUs, Wait.EndUs) / 1000.0f;
			if (Wait.bCritical)
			{
				Tracked->Miss.CritWaitMs += (float)AddWaitToSpan(Tracked->CritSpan, Wait.StartUs, Wait.EndUs) / 1000.0f;
			}
			Tracked->Miss.bCold |= Wait.bCold;
			return;
		}

		FTrackedShaderPreloadMiss NewTracked;
		NewTracked.Span = { Wait.StartUs, Wait.EndUs };
		if (Wait.bCritical)
		{
			NewTracked.CritSpan = NewTracked.Span;
		}
		FShaderPreloadMiss& NewMiss = NewTracked.Miss;
		NewMiss.ShaderMapHash = ShaderMapHash;
		NewMiss.ShaderHash = ShaderHash;
		NewMiss.TotalWaitMs = Wait.WaitMs;
		NewMiss.CritWaitMs = Wait.bCritical ? Wait.WaitMs : 0.0f;
		NewMiss.bCold = Wait.bCold;

		if (GShaderPreloadMisses.Num() >= MaxTrackedShaderPreloadMisses)
		{
			// Keep the worst misses so the top of the list stays right: the new miss replaces the least bad entry if it's worse.
			// Only runs once the table is full, after a blocking wait.
			const TPair<FShaderPreloadMissKey, FTrackedShaderPreloadMiss>* LeastBad = nullptr;
			for (const TPair<FShaderPreloadMissKey, FTrackedShaderPreloadMiss>& Pair : GShaderPreloadMisses)
			{
				if (!LeastBad || IsWorseMiss(LeastBad->Value.Miss, Pair.Value.Miss))
				{
					LeastBad = &Pair;
				}
			}

			++GShaderPreloadCounters.NumDroppedMisses;
			// LeastBad is never null here (the table is full); the check is for static analysis.
			if (!LeastBad || !IsWorseMiss(NewMiss, LeastBad->Value.Miss))
			{
				return;
			}
			const FShaderPreloadMissKey LeastBadKey = LeastBad->Key;
			GShaderPreloadMisses.Remove(LeastBadKey);
		}

		GShaderPreloadMisses.Add(Key, NewTracked);
	}

	static void DumpShaderPreloadMisses()
	{
		FShaderPreloadMissStats Stats;
		GetShaderPreloadMissStats(Stats, 50, false);

		UE_LOGF(LogShaderLibrary, Display, "Shader preload misses (enabled=%d): NumWaits=%u, NumColdWaits=%u, NumCritWaits=%u, TotalWait=%.2f ms, CritWait=%.2f ms, MaxWait=%.2f ms, DroppedMisses=%u"
			, Stats.bEnabled, Stats.NumWaits, Stats.NumColdWaits, Stats.NumCritWaits, Stats.TotalWaitMs, Stats.CritWaitMs, Stats.MaxWaitMs, Stats.NumDroppedMisses);

		for (const FShaderPreloadMiss& Miss : Stats.Misses)
		{
			UE_LOGF(LogShaderLibrary, Display, "  ShaderMapHash=%ls, ShaderHash=%ls, TotalWait=%.2f ms, CritWait=%.2f ms, %ls"
				, *LexToString(Miss.ShaderMapHash), *LexToString(Miss.ShaderHash), Miss.TotalWaitMs, Miss.CritWaitMs
				, Miss.bCold ? TEXT("cold") : TEXT("late"));
		}
	}

	static FAutoConsoleCommand CmdDumpShaderPreloadMisses(
		TEXT("r.ShaderCodeLibrary.DumpPreloadMisses"),
		TEXT("Logs the shader preload wait counters and the top 50 tracked shaders by critical, then total, wait time (see r.ShaderCodeLibrary.PreloadMissStats). ")
		TEXT("Up to 256 shaders are tracked, keeping the worst waits; DroppedMisses counts the ones left out. Everything covers the time since the last reset (GetShaderPreloadMissStats with bReset)."),
		FConsoleCommandDelegate::CreateStatic(&DumpShaderPreloadMisses));
}

namespace UE::ShaderLibrary
{
	FAllowPreloadWaitScope::FAllowPreloadWaitScope()
	{
		++Private::GAllowPreloadWaitDepth;
	}

	FAllowPreloadWaitScope::~FAllowPreloadWaitScope()
	{
		--Private::GAllowPreloadWaitDepth;
	}

	void GetShaderPreloadMissStats(FShaderPreloadMissStats& OutStats, int32 MaxMisses, bool bReset)
	{
		using namespace UE::ShaderLibrary::Private;

		OutStats.bEnabled = GShaderPreloadMissStats != 0;
		OutStats.Misses.Reset();
		{
			FScopeLock Lock(&GShaderPreloadStatsLock);
			const FShaderPreloadCounters& Counters = GShaderPreloadCounters;
			OutStats.NumWaits = Counters.NumWaits;
			OutStats.NumColdWaits = Counters.NumColdWaits;
			OutStats.NumCritWaits = Counters.NumCritWaits;
			OutStats.TotalWaitMs = (float)((double)Counters.TotalWaitUs / 1000.0);
			OutStats.CritWaitMs = (float)((double)Counters.CritWaitUs / 1000.0);
			OutStats.MaxWaitMs = (float)((double)Counters.MaxWaitUs / 1000.0);
			OutStats.NumDroppedMisses = Counters.NumDroppedMisses;

			if (MaxMisses > 0)
			{
				OutStats.Misses.Reserve(GShaderPreloadMisses.Num());
				for (const TPair<FShaderPreloadMissKey, FTrackedShaderPreloadMiss>& Pair : GShaderPreloadMisses)
				{
					OutStats.Misses.Add(Pair.Value.Miss);
				}
			}
			if (bReset)
			{
				GShaderPreloadCounters = {};
				GShaderPreloadMisses.Reset();
			}
		}

		Algo::Sort(OutStats.Misses, &IsWorseMiss);

		if (OutStats.Misses.Num() > MaxMisses)
		{
			OutStats.Misses.SetNum(FMath::Max(MaxMisses, 0));
		}
	}

	void MergeShaderPreloadMissStats(FShaderPreloadMissStats& Total, const FShaderPreloadMissStats& Stats)
	{
		Total.bEnabled |= Stats.bEnabled;
		Total.NumWaits += Stats.NumWaits;
		Total.NumColdWaits += Stats.NumColdWaits;
		Total.NumCritWaits += Stats.NumCritWaits;
		// Each wait counts in the window where it ends, so the wall times add up. A wait that overlaps one ended in the previous window counts in full here, since the reset clears the overlap span.
		Total.TotalWaitMs += Stats.TotalWaitMs;
		Total.CritWaitMs += Stats.CritWaitMs;
		Total.MaxWaitMs = FMath::Max(Total.MaxWaitMs, Stats.MaxWaitMs);
		Total.NumDroppedMisses += Stats.NumDroppedMisses;

		for (const FShaderPreloadMiss& Miss : Stats.Misses)
		{
			FShaderPreloadMiss* Entry = Total.Misses.FindByPredicate([&Miss](const FShaderPreloadMiss& Other)
			{
				return Other.ShaderMapHash == Miss.ShaderMapHash && Other.ShaderHash == Miss.ShaderHash;
			});
			if (Entry)
			{
				Entry->TotalWaitMs += Miss.TotalWaitMs;
				Entry->CritWaitMs += Miss.CritWaitMs;
				Entry->bCold |= Miss.bCold;
			}
			else
			{
				Total.Misses.Add(Miss);
			}
		}

		Algo::Sort(Total.Misses, &Private::IsWorseMiss);
		if (Total.Misses.Num() > Private::MaxTrackedShaderPreloadMisses)
		{
			Total.NumDroppedMisses += Total.Misses.Num() - Private::MaxTrackedShaderPreloadMisses;
			Total.Misses.SetNum(Private::MaxTrackedShaderPreloadMisses);
		}
	}
}
