// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// The measuring side of the Cadence.Perf specs: the frame budget, the run modes, and the meter that samples every side's per-phase counters into CADENCEPERF records.

#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Cadence/CadenceSubsystem.h"
#include "CadenceMemoryTracker.h"
#include "CadencePerfCounters.h"
#include "CadenceTestWorlds.h"
#include "Containers/ArrayView.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"

namespace UE::Cadence::Tests::Perf
{
	/** Frames per measured window, windows per scenario and warm-up frames; CADENCE_PERF_FRAMES, CADENCE_PERF_REPEATS and CADENCE_PERF_WARMUP in the environment override them. */
	struct FBudget
	{
		int32 Frames = 600;
		int32 Repeats = 3;
		int32 Warmup = 120;

		static FBudget Get()
		{
			FBudget Budget;
			auto ReadEnv = [](const TCHAR* Name, int32& InOut)
			{
				const FString Value = FPlatformMisc::GetEnvironmentVariable(Name);
				if (!Value.IsEmpty() && FCString::Atoi(*Value) > 0)
				{
					InOut = FCString::Atoi(*Value);
				}
			};
			ReadEnv(TEXT("CADENCE_PERF_FRAMES"), Budget.Frames);
			ReadEnv(TEXT("CADENCE_PERF_REPEATS"), Budget.Repeats);
			ReadEnv(TEXT("CADENCE_PERF_WARMUP"), Budget.Warmup);
			return Budget;
		}
	};

	enum class ESide : uint8
	{
		Server,
		Client,
		Observer,
		Count
	};

	inline const TCHAR* SideName(ESide Side)
	{
		switch (Side)
		{
		case ESide::Server: return TEXT("server");
		case ESide::Client: return TEXT("client");
		case ESide::Observer: return TEXT("observer");
		default: return TEXT("unknown");
		}
	}

	/** The frame models each ladder runs under: Fixed Tick with fixed frame times, Variable Tick with independent variable frame times, and the fast client. */
	struct FRunMode
	{
		ECadenceMode CadenceMode;
		FFrameTimes::EMode FrameMode;
		const TCHAR* Name;
	};

	inline TConstArrayView<FRunMode> RunModes()
	{
		static const FRunMode Modes[] =
		{
			{ ECadenceMode::FixedTick, FFrameTimes::EMode::Fixed, TEXT("Fixed") },
			{ ECadenceMode::VariableTick, FFrameTimes::EMode::VariableIndependent, TEXT("Variable") },
			{ ECadenceMode::VariableTick, FFrameTimes::EMode::VariableFast, TEXT("VariableFast") },
		};
		return Modes;
	}

	inline double Percentile(TArray<float>& Sorted, double Fraction)
	{
		if (Sorted.IsEmpty())
		{
			return 0.0;
		}
		const int32 Index = FMath::Clamp(FMath::RoundToInt32(Fraction * (Sorted.Num() - 1)), 0, Sorted.Num() - 1);
		return Sorted[Index];
	}

	inline double MedianOf(TArray<double> Values)
	{
		if (Values.IsEmpty())
		{
			return 0.0;
		}
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	/** Per side and phase, the milliseconds of every measured frame, summarised per window and reduced across windows by the median. */
	class FMeter
	{
	public:
		static constexpr int32 NumPhases = static_cast<int32>(EPerfPhase::Count);
		static constexpr int32 NumSides = static_cast<int32>(ESide::Count);

		void BeginWindow(TConstArrayView<const UCadenceSubsystem*> Cadences)
		{
			FWindow& Window = Windows.AddDefaulted_GetRef();
			for (int32 Side = 0; Side < NumSides; ++Side)
			{
				const UCadenceSubsystem* Cadence = Cadences.IsValidIndex(Side) ? Cadences[Side] : nullptr;
				Window.Sides[Side].bPresent = Cadence != nullptr;
				if (Cadence != nullptr)
				{
					Window.Sides[Side].Start = ReadTotals(*Cadence);
				}
			}
		}

		void Sample(TConstArrayView<const UCadenceSubsystem*> Cadences)
		{
			FWindow& Window = Windows.Last();
			++Window.Frames;
			for (int32 Side = 0; Side < NumSides; ++Side)
			{
				const UCadenceSubsystem* Cadence = Cadences.IsValidIndex(Side) ? Cadences[Side] : nullptr;
				if (Cadence == nullptr)
				{
					continue;
				}
				FSideWindow& SideWindow = Window.Sides[Side];
				const FCadencePerfCounters& Counters = Cadence->GetPerfCounters();
				for (int32 Phase = 0; Phase < NumPhases; ++Phase)
				{
					SideWindow.Ms[Phase].Add(static_cast<float>(FCadencePerfCounters::CyclesToMilliseconds(Counters.Frame[Phase].Cycles)));
					SideWindow.Calls[Phase] += Counters.Frame[Phase].Calls;
				}
				const UCadenceSubsystem::FCadenceDriverStats& Stats = Cadence->GetDriverStats();
				if (Stats.GameThreadResims > 0 || Stats.PhysicsResims > 0)
				{
					SideWindow.Spans.Add(static_cast<float>(Stats.LastResimSpanFrames));
				}
				/** One sample per fixture tick, as the phases above: under VariableFast a tick holds several client frames and this reads the last one's, so a resim on an earlier frame of the tick is in the totals and not in this series. */
				SideWindow.ResimMs.Add(static_cast<float>(Stats.LastResimWallSeconds * 1000.0));
			}
		}

		void EndWindow(TConstArrayView<const UCadenceSubsystem*> Cadences)
		{
			FWindow& Window = Windows.Last();
			for (int32 Side = 0; Side < NumSides; ++Side)
			{
				const UCadenceSubsystem* Cadence = Cadences.IsValidIndex(Side) ? Cadences[Side] : nullptr;
				if (Cadence != nullptr)
				{
					Window.Sides[Side].End = ReadTotals(*Cadence);
				}
			}
		}

		/** One CADENCEPERF line per side and phase that ran, and one per resim count; every value is the median over the windows of the window's own statistic. */
		void Report(FAutomationTestBase& Test, const FString& Prefix) const
		{
			for (int32 Side = 0; Side < NumSides; ++Side)
			{
				if (Windows.IsEmpty() || !Windows[0].Sides[Side].bPresent)
				{
					continue;
				}
				const FString SidePrefix = FString::Printf(TEXT("%s|side=%s"), *Prefix, SideName(static_cast<ESide>(Side)));
				for (int32 Phase = 0; Phase < NumPhases; ++Phase)
				{
					TArray<double> Means;
					TArray<double> Medians;
					TArray<double> P95s;
					TArray<double> P99s;
					TArray<double> Maxes;
					TArray<double> Calls;
					uint64 TotalCalls = 0;
					for (const FWindow& Window : Windows)
					{
						const FSideWindow& SideWindow = Window.Sides[Side];
						TArray<float> Sorted = SideWindow.Ms[Phase];
						Sorted.Sort();
						double Sum = 0.0;
						for (const float Ms : Sorted)
						{
							Sum += Ms;
						}
						const int32 Frames = FMath::Max(1, Window.Frames);
						Means.Add(Sum / Frames);
						Medians.Add(Percentile(Sorted, 0.5));
						P95s.Add(Percentile(Sorted, 0.95));
						P99s.Add(Percentile(Sorted, 0.99));
						Maxes.Add(Sorted.IsEmpty() ? 0.0 : Sorted.Last());
						Calls.Add(static_cast<double>(SideWindow.Calls[Phase]) / Frames);
						TotalCalls += SideWindow.Calls[Phase];
					}
					if (TotalCalls == 0)
					{
						continue;
					}
					Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|phase=%s|mean=%.5f|median=%.5f|p95=%.5f|p99=%.5f|max=%.5f|calls=%.3f|frames=%d|repeats=%d"),
						*SidePrefix, PerfPhaseName(static_cast<EPerfPhase>(Phase)), MedianOf(Means), MedianOf(Medians), MedianOf(P95s), MedianOf(P99s), MedianOf(Maxes), MedianOf(Calls),
						Windows[0].Frames, Windows.Num()));
				}

				TArray<double> GTResims;
				TArray<double> HeadResims;
				TArray<double> GTResimFrames;
				TArray<double> PhysicsResims;
				TArray<double> Coalesced;
				TArray<double> SpanMeans;
				TArray<double> SpanMaxes;
				TArray<double> ResimSpreads;
				TArray<double> ResimSlices;
				TArray<double> ResimSpreadsAborted;
				TArray<double> TargetsAbsorbed;
				TArray<double> TargetsHeld;
				TArray<double> ResimMsMeans;
				TArray<double> ResimMsP99s;
				TArray<double> ResimMsMaxes;
				TArray<double> ResimFrames;
				TArray<double> BaseFrameMs;
				TArray<double> SliceAllowanceMs;
				for (const FWindow& Window : Windows)
				{
					const FSideWindow& SideWindow = Window.Sides[Side];
					ResimSpreads.Add(static_cast<double>(SideWindow.End.ResimSpreads - SideWindow.Start.ResimSpreads));
					ResimSlices.Add(static_cast<double>(SideWindow.End.ResimSlices - SideWindow.Start.ResimSlices));
					ResimSpreadsAborted.Add(static_cast<double>(SideWindow.End.ResimSpreadsAborted - SideWindow.Start.ResimSpreadsAborted));
					TargetsAbsorbed.Add(static_cast<double>(SideWindow.End.TargetsAbsorbed - SideWindow.Start.TargetsAbsorbed));
					TargetsHeld.Add(static_cast<double>(SideWindow.End.TargetsHeld - SideWindow.Start.TargetsHeld));
					BaseFrameMs.Add(SideWindow.End.BaseFrameMs);
					SliceAllowanceMs.Add(SideWindow.End.SliceAllowanceMs);
					TArray<float> SortedResimMs = SideWindow.ResimMs;
					SortedResimMs.Sort();
					double ResimMsSum = 0.0;
					int32 FramesWithResim = 0;
					for (const float Ms : SortedResimMs)
					{
						ResimMsSum += Ms;
						FramesWithResim += (Ms > 0.0f) ? 1 : 0;
					}
					ResimMsMeans.Add(ResimMsSum / FMath::Max(1, Window.Frames));
					ResimMsP99s.Add(Percentile(SortedResimMs, 0.99));
					ResimMsMaxes.Add(SortedResimMs.IsEmpty() ? 0.0 : SortedResimMs.Last());
					ResimFrames.Add(static_cast<double>(FramesWithResim));
					Coalesced.Add(static_cast<double>(SideWindow.End.CoalescedFrames - SideWindow.Start.CoalescedFrames));
					GTResims.Add(static_cast<double>(SideWindow.End.GTResims - SideWindow.Start.GTResims));
					HeadResims.Add(static_cast<double>(SideWindow.End.HeadResims - SideWindow.Start.HeadResims));
					GTResimFrames.Add(static_cast<double>(SideWindow.End.GTResimFrames - SideWindow.Start.GTResimFrames));
					PhysicsResims.Add(static_cast<double>(SideWindow.End.PhysicsResims - SideWindow.Start.PhysicsResims));
					double SpanSum = 0.0;
					double SpanMax = 0.0;
					for (const float Span : SideWindow.Spans)
					{
						SpanSum += Span;
						SpanMax = FMath::Max(SpanMax, static_cast<double>(Span));
					}
					SpanMeans.Add(SideWindow.Spans.IsEmpty() ? 0.0 : SpanSum / SideWindow.Spans.Num());
					SpanMaxes.Add(SpanMax);
				}
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=GTResims|value=%.1f"), *SidePrefix, MedianOf(GTResims)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=HeadResims|value=%.1f"), *SidePrefix, MedianOf(HeadResims)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=GTResimFrames|value=%.1f"), *SidePrefix, MedianOf(GTResimFrames)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=PhysicsResims|value=%.1f"), *SidePrefix, MedianOf(PhysicsResims)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=CoalescedFrames|value=%.1f"), *SidePrefix, MedianOf(Coalesced)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimSpanMean|value=%.2f"), *SidePrefix, MedianOf(SpanMeans)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimSpanMax|value=%.1f"), *SidePrefix, MedianOf(SpanMaxes)));
				/** The game thread's resim time of every frame, frames without one counted as 0: what a ResimSpread trades, a lower worst frame for more frames with a resim in them. */
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimMsMean|value=%.4f"), *SidePrefix, MedianOf(ResimMsMeans)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimMsP99|value=%.4f"), *SidePrefix, MedianOf(ResimMsP99s)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimMsMax|value=%.4f"), *SidePrefix, MedianOf(ResimMsMaxes)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimFrames|value=%.1f"), *SidePrefix, MedianOf(ResimFrames)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimSpreads|value=%.1f"), *SidePrefix, MedianOf(ResimSpreads)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimSlices|value=%.1f"), *SidePrefix, MedianOf(ResimSlices)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=ResimSpreadsAborted|value=%.1f"), *SidePrefix, MedianOf(ResimSpreadsAborted)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=TargetsAbsorbed|value=%.1f"), *SidePrefix, MedianOf(TargetsAbsorbed)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=TargetsHeld|value=%.1f"), *SidePrefix, MedianOf(TargetsHeld)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=BaseFrameMs|value=%.3f"), *SidePrefix, MedianOf(BaseFrameMs)));
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|stat=SliceAllowanceMs|value=%.3f"), *SidePrefix, MedianOf(SliceAllowanceMs)));
			}
		}

	private:
		struct FTotals
		{
			uint64 GTResims = 0;
			uint64 HeadResims = 0;
			uint64 GTResimFrames = 0;
			uint64 PhysicsResims = 0;
			uint64 CoalescedFrames = 0;
			uint64 ResimSpreads = 0;
			uint64 ResimSlices = 0;
			uint64 ResimSpreadsAborted = 0;
			uint64 TargetsAbsorbed = 0;
			uint64 TargetsHeld = 0;
			double BaseFrameMs = 0.0;
			double SliceAllowanceMs = 0.0;
		};

		struct FSideWindow
		{
			bool bPresent = false;
			TArray<float> Ms[NumPhases];
			uint64 Calls[NumPhases] = {};
			TArray<float> Spans;
			TArray<float> ResimMs;
			FTotals Start;
			FTotals End;
		};

		struct FWindow
		{
			FSideWindow Sides[NumSides];
			int32 Frames = 0;
		};

		static FTotals ReadTotals(const UCadenceSubsystem& Cadence)
		{
			const UCadenceSubsystem::FCadenceDriverStats& Stats = Cadence.GetDriverStats();
			FTotals Totals;
			Totals.GTResims = Stats.TotalGameThreadResims;
			Totals.HeadResims = Stats.TotalHeadGameThreadResims;
			Totals.GTResimFrames = Stats.TotalGTResimFrames;
			Totals.PhysicsResims = Stats.TotalPhysicsResims;
			Totals.CoalescedFrames = Stats.TotalCoalescedFrames;
			Totals.ResimSpreads = Stats.TotalResimSpreads;
			Totals.ResimSlices = Stats.TotalResimSlices;
			Totals.ResimSpreadsAborted = Stats.TotalResimSpreadAborted;
			Totals.TargetsAbsorbed = Stats.TotalTargetsAbsorbed;
			Totals.TargetsHeld = Stats.TotalTargetsHeld;
			Totals.BaseFrameMs = Stats.BaseFrameSeconds * 1000.0;
			Totals.SliceAllowanceMs = Stats.LastSliceAllowanceSeconds * 1000.0;
			return Totals;
		}

		TArray<FWindow> Windows;
	};

	/** The server's, client's and observer's Cadence subsystems of a fixture, null where a side is absent, in ESide order. */
	inline void GatherCadences(const FFixture& Fixture, TArray<const UCadenceSubsystem*>& OutCadences)
	{
		OutCadences.Reset();
		OutCadences.Add(UCadenceSubsystem::GetActiveFor(Fixture.ServerContext.World));
		OutCadences.Add(UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World));
		OutCadences.Add(Fixture.ObserverId != INDEX_NONE ? UCadenceSubsystem::GetActiveFor(Fixture.ObserverContext.World) : nullptr);
	}

	/** One CADENCEPERF memory line per side and structure, and the LLM tag's total when the tracker runs. */
	inline void ReportMemory(FAutomationTestBase& Test, const FString& Prefix, TConstArrayView<const UCadenceSubsystem*> Cadences)
	{
		for (int32 Side = 0; Side < Cadences.Num(); ++Side)
		{
			if (Cadences[Side] == nullptr)
			{
				continue;
			}
			FCadenceMemoryFootprint Footprint;
			Cadences[Side]->GetMemoryFootprint(Footprint);
			for (const FCadenceMemoryFootprint::FEntry& Entry : Footprint.Entries)
			{
				Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|side=%s|mem=%s|bytes=%llu|count=%llu"), *Prefix, SideName(static_cast<ESide>(Side)), *Entry.Name.ToString(),
					static_cast<unsigned long long>(Entry.Bytes), static_cast<unsigned long long>(Entry.Count)));
			}
			Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|side=%s|mem=Total|bytes=%llu|count=%d"), *Prefix, SideName(static_cast<ESide>(Side)),
				static_cast<unsigned long long>(Footprint.TotalBytes()), Footprint.Entries.Num()));
		}
#if ENABLE_LOW_LEVEL_MEM_TRACKER
		if (FLowLevelMemTracker::IsEnabled())
		{
			const int64 LLMBytes = FLowLevelMemTracker::Get().GetTagAmountForTracker(ELLMTracker::Default, LLM_TAG_NAME(Cadence), ELLMTagSet::None);
			Test.AddInfo(FString::Printf(TEXT("CADENCEPERF|%s|side=process|mem=LLM.Cadence|bytes=%lld|count=0"), *Prefix, static_cast<long long>(LLMBytes)));
		}
#endif
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
