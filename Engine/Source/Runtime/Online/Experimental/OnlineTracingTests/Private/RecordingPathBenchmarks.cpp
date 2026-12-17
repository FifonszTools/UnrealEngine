// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/Find.h"
#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Logging/StructuredLog.h"
#include "Online/Trace/OnlineTracing.h"
#include "Online/Trace/CurrentSpanContext.h"
#include "Online/Trace/OnlineTracingLog.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TraceIdGenerator.h"
#include "Online/Trace/TraceLogIds.h"
#include "Online/Trace/TracingCounters.h"
#include "Online/Trace/TracingPackedSpan.h"
#include "Online/Trace/TracingLogExporter.h"
#include "Online/Trace/TracingProvider.h"
#include "Online/Trace/TracingReplay.h"
#include "Online/Trace/TracingReplayRing.h"
#include "Online/Trace/TracingSharedWrites.h"
#include "Online/Trace/TracingSpanFormat.h"
#include "Online/Trace/TracingStats.h"
#include "CountingMalloc.h"
#include "LogTestUtils.h"
#include "SpanPoolTestUtils.h"
#include "SpanTestUtils.h"
#include "TestDeclarations.h"
#include "TestHarness.h"
#include "TraceTestValues.h"
#include "Templates/Tuple.h"

THIRD_PARTY_INCLUDES_START
#include "catch2/benchmark/catch_benchmark.hpp"
#include "catch2/benchmark/catch_chronometer.hpp"
#include "catch2/reporters/catch_reporter_event_listener.hpp"
#include "catch2/reporters/catch_reporter_registrars.hpp"
THIRD_PARTY_INCLUDES_END

#include <atomic>

// The recording path's costs against the performance budget, each site logged with its verdict; none fails a run.
// Run by hand in the Test configuration with "[B2]", "[B3]", "[B4]" or "[B5]" and --log.

UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill1, "OnlineTracing.BenchFill1");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill2, "OnlineTracing.BenchFill2");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill3, "OnlineTracing.BenchFill3");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill4, "OnlineTracing.BenchFill4");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill5, "OnlineTracing.BenchFill5");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill6, "OnlineTracing.BenchFill6");
UE_ONLINE_TRACE_DEFINE_SCOPE(OnlineTracingBenchFill7, "OnlineTracing.BenchFill7");

namespace UE::Online::Trace::RecordingBenchmark
{

namespace
{
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(BenchString1, "bench.string1", None, Identifier, 64);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(BenchString2, "bench.string2", None, Identifier, 64);
	UE_ONLINE_TRACE_DECLARE_STRING_ATTRIBUTE(BenchString3, "bench.string3", None, Identifier, 64);
	UE_ONLINE_TRACE_DECLARE_ATTRIBUTE(BenchInt2, Int64, "bench.int2", None);

	/** Operations per measured call, and per timed batch. */
	constexpr int32 NumSitesPerRun = 1000;
	constexpr int32 OpsPerBatch = 16;
	constexpr int32 NumRounds = 5;

	/** What one site measured, beside its time. */
	struct FSiteResult
	{
		FString Name;
		double Ns = 0.0;
		/** The p99; negative, and printed as not measured, at every site that does not measure it. */
		double P99Ns = -1.0;
		double BudgetNs = 0.0;
		/** Shared writes per operation; negative, and printed as not measured, where not measured. */
		double SharedWrites = -1.0;
		double SharedWritesBudget = 0.0;
		/**
		 * Amortised over the spans of a drain and reported apart; negative, printed as not measured, where not
		 * measured.
		 */
		double WakeWrites = -1.0;
		/** Allocations per operation; negative when not measured, as where the allocator cannot be counted. */
		double Allocations = -1.0;
		/** The p99 the site must stay under; 0 for none. */
		double P99BudgetNs = 0.0;
	};

	/** Read once per iteration of a timed loop, so the compiler cannot fold the loop away. */
	volatile int32 GLoopZero = 0;

	TArray<TTuple<FString, double>>& GetMeans()
	{
		static TArray<TTuple<FString, double>> Means;
		return Means;
	}

	class FRecordingMeanListener final : public Catch::EventListenerBase
	{
	public:
		using Catch::EventListenerBase::EventListenerBase;

		virtual void benchmarkEnded(const Catch::BenchmarkStats<>& Stats) override
		{
			GetMeans().Emplace(FString(UTF8_TO_TCHAR(Stats.info.name.c_str())), Stats.mean.point.count());
		}
	};

	const double* FindMean(const FString& Name)
	{
		const TTuple<FString, double>* const Found = Algo::FindByPredicate(GetMeans(), [&Name](const TTuple<FString, double>& Mean) { return Mean.Get<0>() == Name; });
		return Found ? &Found->Get<1>() : nullptr;
	}

	/**
	 * Each module binary has its own counting flag, so where the tests are a separate binary the counts are not
	 * measured.
	 */
	constexpr bool bSharedWritesMeasured = IS_MONOLITHIC != 0;

	/** A count as text: a count below 0 was not measured, and says so, never 0. */
	FString FormatMeasured(const double Value)
	{
		return Value >= 0.0 ? FString::SanitizeFloat(Value) : FString(TEXT("not measured"));
	}

	/** Logs each site against its budgets, then one summary line; returns how many sites are over a budget. */
	int32 LogSites(const TCHAR* const Bench, const TArray<FSiteResult>& Sites)
	{
		int32 NumOver = 0;
		for (const FSiteResult& Site : Sites)
		{
			// An allocation count not measured is left out, and printed as such, never as 0.
			const bool bAllocationsMeasured = Site.Allocations >= 0.0;
			// So are a shared-write count and a p99 not measured.
			const bool bWithin = Site.Ns <= Site.BudgetNs && (Site.SharedWrites < 0.0 || Site.SharedWrites <= Site.SharedWritesBudget) && (!bAllocationsMeasured || Site.Allocations == 0.0)
				&& (Site.P99BudgetNs <= 0.0 || Site.P99Ns < 0.0 || Site.P99Ns < Site.P99BudgetNs);
			const FString Allocations = FormatMeasured(Site.Allocations);
			UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "bench_site", "Bench=[{bench}], Site=[{site}], Ns=[{ns}], P99Ns=[{p99}], Budget=[{budget}], P99Budget=[{p99_budget}], SharedWrites=[{shared}], SharedWritesBudget=[{shared_budget}], WakeWritesPerOp=[{wake}], Allocations=[{allocations}], Within=[{within}]",
				Bench, Site.Name, Site.Ns, FormatMeasured(Site.P99Ns), Site.BudgetNs, Site.P99BudgetNs, FormatMeasured(Site.SharedWrites), Site.SharedWritesBudget, FormatMeasured(Site.WakeWrites), Allocations, bWithin);
			NumOver += bWithin ? 0 : 1;
		}
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "bench_summary", "Bench=[{bench}], Sites=[{sites}], OverBudget=[{over}]", Bench, Sites.Num(), NumOver);
		return NumOver;
	}

	/** Op's shared-line writes, the wake left out, and allocations, per call over NumOps calls on this thread. */
	template <typename OpType>
	void CountPerOp(const int32 NumOps, OpType&& Op, double& OutSharedWrites, double& OutAllocations, double* const OutWakeWrites = nullptr)
	{
		{
			TestUtils::FScopedSharedWriteCount Count;
			for (int32 Index = 0; Index < NumOps; ++Index)
			{
				Op(Index);
			}
			OutSharedWrites = static_cast<double>(FTracingSharedWrites::GetTotal() - FTracingSharedWrites::Get(ETracingSharedWrite::Wake)) / NumOps;
			if (OutWakeWrites)
			{
				*OutWakeWrites = static_cast<double>(FTracingSharedWrites::Get(ETracingSharedWrite::Wake)) / NumOps;
			}
		}
		if (!bSharedWritesMeasured)
		{
			OutSharedWrites = -1.0;
			if (OutWakeWrites)
			{
				*OutWakeWrites = -1.0;
			}
		}
		// Not measured where the allocator cannot be counted.
		OutAllocations = -1.0;
#if !PLATFORM_USES_FIXED_GMalloc_CLASS
		TestUtils::FCountingMalloc::Get();
		TestUtils::FCountingMalloc::Arm();
		for (int32 Index = 0; Index < NumOps; ++Index)
		{
			Op(Index);
		}
		OutAllocations = static_cast<double>(TestUtils::FCountingMalloc::Disarm()) / NumOps;
#endif
	}

	/** Times NumBatches batches of OpsPerBatch calls of Op into Out, as nanoseconds per operation of each batch. */
	template <typename OpType>
	void TimeBatches(const int32 NumBatches, OpType&& Op, TArray<double>& Out)
	{
		const double NsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1e9;
		int32 Index = 0;
		for (int32 Batch = 0; Batch < NumBatches; ++Batch)
		{
			const uint64 Start = FPlatformTime::Cycles64();
			for (int32 Op_ = 0; Op_ < OpsPerBatch; ++Op_)
			{
				Op(Index++);
			}
			const uint64 End = FPlatformTime::Cycles64();
			Out.Add(static_cast<double>(End - Start) * NsPerCycle / OpsPerBatch);
		}
	}

	/**
	 * Times each call of Op apart into Ticks, made before timing with one element per call: for the tail percentiles.
	 */
	template <typename OpType>
	void TimeOps(TArray<uint64>& Ticks, OpType&& Op)
	{
		for (int32 Index = 0; Index < Ticks.Num(); ++Index)
		{
			const uint64 Start = FPlatformTime::Cycles64();
			Op(Index);
			Ticks[Index] = FPlatformTime::Cycles64() - Start;
		}
	}

	double Percentile(TArray<double> Values, const double Share);

	/** The Share percentile of Ticks, in nanoseconds; one tick is the timer's resolution. */
	double TicksPercentileNs(const TArray<uint64>& Ticks, const double Share)
	{
		const double NsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1e9;
		TArray<double> Ns;
		Ns.Reserve(Ticks.Num());
		for (const uint64 Each : Ticks)
		{
			Ns.Add(static_cast<double>(Each) * NsPerCycle);
		}
		return Percentile(MoveTemp(Ns), Share);
	}

	double Percentile(TArray<double> Values, const double Share)
	{
		if (Values.IsEmpty())
		{
			return 0.0;
		}
		Algo::Sort(Values);
		return Values[FMath::Clamp(static_cast<int32>(Share * (Values.Num() - 1) + 0.5), 0, Values.Num() - 1)];
	}

	double Median(TArray<double> Values)
	{
		return Percentile(MoveTemp(Values), 0.5);
	}

	/** The per-operation cost of timing an empty operation, which every timed batch carries. */
	double MeasureTimingOverheadNs()
	{
		volatile int32 Sink = 0;
		TArray<double> Batches;
		TimeBatches(4000, [&Sink](const int32 Index) { Sink = Index; }, Batches);
		return Percentile(MoveTemp(Batches), 0.5);
	}

	/** The cost of timing one empty operation apart, which every per-operation time carries. */
	double MeasureOpOverheadNs()
	{
		volatile int32 Sink = 0;
		TArray<uint64> Ticks;
		Ticks.SetNumUninitialized(16000);
		TimeOps(Ticks, [&Sink](const int32 Index) { Sink = Index; });
		return TicksPercentileNs(Ticks, 0.5);
	}

	/** Waits, bounded, until the drainer has drained every span that ended. */
	void WaitForDrain(FTracingProvider& Provider)
	{
		const bool bDrained = TestUtils::WaitUntil([&Provider]() { return Provider.GetNumPendingSpans() == 0; });
		REQUIRE(bDrained);
	}

	FSpanContext* volatile GNotRecordingParent = nullptr;
}

} // UE::Online::Trace::RecordingBenchmark

CATCH_REGISTER_LISTENER(UE::Online::Trace::RecordingBenchmark::FRecordingMeanListener)

namespace UE::Online::Trace::RecordingBenchmark
{

TEST_CASE("Benchmarks - a site's shared writes, wake writes, p99 and allocations default to not measured, and print so", "[OnlineTracing][Bench]")
{
	// A site may measure no p99 or no shared writes: what it leaves unset must never read as a measured 0.
	const FSiteResult Site;
	CHECK(Site.SharedWrites < 0.0);
	CHECK(Site.WakeWrites < 0.0);
	CHECK(Site.P99Ns < 0.0);
	CHECK(Site.Allocations < 0.0);
	CHECK(FormatMeasured(Site.P99Ns) == TEXT("not measured"));
	CHECK(FormatMeasured(0.0) == TEXT("0.0"));
}

TEST_CASE("Benchmark - B2: a start and end in an enabled scope that the decision drops, against an empty loop", "[OnlineTracing][Benchmark][B2][.]")
{
	// The provider's own sampler at rate 0, as production samples: a test sampler would record each trace id it is
	// asked.
	const auto Configure = [](const bool bQuotas)
	{
		return [bQuotas](FTracingProviderConfig& Config)
		{
			Config.Boot.SampleRate = 0.0f;
			Config.EnabledScopes = { TEXT("OnlineTracing.Test"), TEXT("OnlineTracing.BenchFill1"), TEXT("OnlineTracing.BenchFill2"), TEXT("OnlineTracing.BenchFill3"),
				TEXT("OnlineTracing.BenchFill4"), TEXT("OnlineTracing.BenchFill5"), TEXT("OnlineTracing.BenchFill6"), TEXT("OnlineTracing.BenchFill7") };
			if (bQuotas)
			{
				Config.ScopeQuotas = { { TEXT("OnlineTracing.Test"), 1000 } };
			}
		};
	};
	// Seven other scopes first, so the measured scope takes the thread's eighth row.
	const auto FillRows = []()
	{
		for (const FTraceScope* const Scope : { &OnlineTracingBenchFill1, &OnlineTracingBenchFill2, &OnlineTracingBenchFill3, &OnlineTracingBenchFill4,
			&OnlineTracingBenchFill5, &OnlineTracingBenchFill6, &OnlineTracingBenchFill7 })
		{
			StartSpan(*Scope, "B2.Fill", { .Parent = FSpanParent::Root() }).End();
		}
	};
	FSpanContext NotRecording = TestUtils::MakeContext(91, ETraceFlags::Sampled, ESpanContextOrigin::Local, ESpanLocalFlags::None);
	GNotRecordingParent = &NotRecording;
	GetMeans().Reset();
	const auto Root = [](const int32 Index)
	{
		FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B2.NotSampled", { .Parent = FSpanParent::Root() });
		Span.End();
		return Span.IsSampled() ? 1 : 0;
	};
	const auto Child = [](const int32 Index)
	{
		FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B2.ParentNotRecording", { .Parent = *GNotRecordingParent });
		Span.End();
		return Span.IsSampled() ? 1 : 0;
	};
	const auto Measure = [](Catch::Benchmark::Chronometer& Meter, auto Site)
	{
		Meter.measure([&Site]()
		{
			int32 Kept = 0;
			for (int32 Index = 0; Index < NumSitesPerRun; ++Index)
			{
				Kept += Site(Index) + GLoopZero;
			}
			return Kept;
		});
	};

	TArray<FSiteResult> Sites;
	const auto AddSite = [&Sites](const TCHAR* const Name, auto Op)
	{
		FSiteResult& Site = Sites.AddDefaulted_GetRef();
		Site.Name = Name;
		Site.BudgetNs = 25.0;
		CountPerOp(1000, Op, Site.SharedWrites, Site.Allocations);
	};

	TestUtils::FScopedPoolProvider Provider(Configure(false));
	BENCHMARK_ADVANCED("empty loop")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, [](const int32 Index) { return Index & 1; });
	};
	BENCHMARK_ADVANCED("not-sampled root, first row")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, Root);
	};
	AddSite(TEXT("not-sampled root, first row"), Root);
	BENCHMARK_ADVANCED("child of a parent not recording, first row")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, Child);
	};
	AddSite(TEXT("child of a parent not recording, first row"), Child);

	Provider.Remake(Configure(true));
	BENCHMARK_ADVANCED("not-sampled root, first row, quotas on")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, Root);
	};
	AddSite(TEXT("not-sampled root, first row, quotas on"), Root);

	Provider.Remake(Configure(false));
	FillRows();
	BENCHMARK_ADVANCED("not-sampled root, eighth row")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, Root);
	};
	AddSite(TEXT("not-sampled root, eighth row"), Root);

	Provider.Remake(Configure(true));
	FillRows();
	BENCHMARK_ADVANCED("not-sampled root, eighth row, quotas on")(Catch::Benchmark::Chronometer Meter)
	{
		Measure(Meter, Root);
	};
	AddSite(TEXT("not-sampled root, eighth row, quotas on"), Root);
	GNotRecordingParent = nullptr;

	if (GetMeans().IsEmpty())
	{
		SKIP("The benchmarks were skipped.");
	}
	const double* const EmptyLoop = FindMean(TEXT("empty loop"));
	REQUIRE(EmptyLoop != nullptr);
	for (FSiteResult& Site : Sites)
	{
		const double* const Mean = FindMean(Site.Name);
		REQUIRE(Mean != nullptr);
		Site.Ns = (*Mean - *EmptyLoop) / NumSitesPerRun;
	}
	LogSites(TEXT("B2"), Sites);
}

TEST_CASE("Benchmark - B3: a recorded span's start and end with a real drainer thread, and one scalar attribute, by percentile", "[OnlineTracing][Benchmark][B3][.]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("This platform runs no other threads.");
	}
	const double OverheadNs = MeasureTimingOverheadNs();
	const double OpOverheadNs = MeasureOpOverheadNs();
	UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b3_timing", "TimerHz=[{hz}], OpsPerBatch=[{ops}], OverheadNsPerOp=[{overhead}], OverheadNsPerTimedOp=[{op_overhead}]", 1.0 / FPlatformTime::GetSecondsPerCycle64(), OpsPerBatch,
		OverheadNs, OpOverheadNs);
	TArray<FSiteResult> Sites;
	const auto RunCase = [&Sites, OverheadNs, OpOverheadNs](const TCHAR* const Name, const double BudgetNs, const double SharedBudget, const bool bSample, const bool bWatch,
		const bool bSteadyDrain, auto&& MakeOp)
	{
		TestUtils::FScopedPoolProvider Provider([bSample, bWatch, bSteadyDrain](FTracingProviderConfig& Config)
		{
			// Every cap at its top, so no timed start is refused a slot or a sampled bit.
			Config.Boot.MaxLiveSpans = FTracingBootConfig::LiveSpansRange.Max;
			Config.Boot.MaxKeptRootsPerSecond = FTracingBootConfig::KeptRootsPerSecondRange.Max;
			Config.Boot.MaxSampledRootsPerSecond = FTracingBootConfig::SampledPerSecondRange.Max;
			Config.Boot.SampleRate = bSample ? 1.0f : 0.0f;
			if (bWatch)
			{
				Config.FailureWatchScopes = { TEXT("OnlineTracing.Test") };
			}
			if (bSteadyDrain)
			{
				// The drainer drains while the producer is timed.
				Config.DrainInterval = FTimespan::FromMilliseconds(1);
			}
		});
		FTracingProviderTestAccess::StartDrainer(Provider.Get(), /*bOwnThread*/ true);
		FOwnedSpan Held = StartSpan(OnlineTracingTestScope, "B3.Held", { .Parent = FSpanParent::Root() });
		REQUIRE(Held.IsRecording());
		auto Op = MakeOp(Held);
		TArray<double> P50s;
		TArray<double> P99s;
		TArray<uint64> Ticks;
		Ticks.SetNumUninitialized(4000);
		const FTracingCounterTotals Before = Provider.Get().GetCounterTotals();
		for (int32 Round = 0; Round < NumRounds; ++Round)
		{
			TArray<double> Batches;
			Batches.Reserve(1000);
			TimeBatches(1000, Op, Batches);
			P50s.Add(Percentile(Batches, 0.5) - OverheadNs);
			TimeOps(Ticks, Op);
			P99s.Add(TicksPercentileNs(Ticks, 0.99) - OpOverheadNs);
			// Within a round the drainer drains as the producer runs; between rounds every span drains, so no start
			// finds the pool full.
			WaitForDrain(Provider.Get());
		}
		const FTracingCounterTotals After = Provider.Get().GetCounterTotals();
		const uint64 Started = After.Get(ETracingCounter::Started) - Before.Get(ETracingCounter::Started);
		const uint64 Recorded = After.Get(ETracingCounter::Recorded) - Before.Get(ETracingCounter::Recorded);
		const uint64 KeepRefused = After.Get(ETracingCounter::KeepRefused) - Before.Get(ETracingCounter::KeepRefused);
		// Every timed start recorded: none was refused a slot or a sampled bit.
		CHECK(Recorded == Started);
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b3_detail", "Site=[{site}], TimedStarts=[{started}], Recorded=[{recorded}], KeepRefused=[{refused}], KeepRefusedShare=[{share}]", Name, Started, Recorded,
			KeepRefused, Started > 0 ? static_cast<double>(KeepRefused) / Started : 0.0);
		FSiteResult& Site = Sites.AddDefaulted_GetRef();
		Site.Name = Name;
		Site.Ns = Median(P50s);
		Site.P99Ns = Median(P99s);
		Site.BudgetNs = BudgetNs;
		Site.SharedWritesBudget = SharedBudget;
		CountPerOp(1000, Op, Site.SharedWrites, Site.Allocations, &Site.WakeWrites);
		WaitForDrain(Provider.Get());
		Held.End();
		FTracingProviderTestAccess::StopDrainer(Provider.Get());
	};
	const auto ChildOp = [](FOwnedSpan& Parent)
	{
		return [&Parent](const int32 Index)
		{
			FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B3.Child", { .Parent = Parent });
			Span.End();
		};
	};
	const auto RootOp = [](FOwnedSpan& Parent)
	{
		return [](const int32 Index)
		{
			FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B3.Root", { .Parent = FSpanParent::Root() });
			Span.End();
		};
	};
	const auto AttributeOp = [](FOwnedSpan& Span)
	{
		return [&Span](const int32 Index)
		{
			UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Count, static_cast<int64>(Index));
		};
	};
	RunCase(TEXT("child of a local parent"), 150.0, 2.0, true, false, false, ChildOp);
	RunCase(TEXT("child of a local parent, the drainer draining as it runs"), 150.0, 2.0, true, false, true, ChildOp);
	RunCase(TEXT("sampled root"), 150.0, 3.0, true, false, false, RootOp);
	RunCase(TEXT("unsampled recorded root, failure watch"), 150.0, 3.0, false, true, false, RootOp);
	RunCase(TEXT("one scalar attribute with a declared key"), 30.0, 0.0, true, false, false, AttributeOp);
	LogSites(TEXT("B3"), Sites);
}

TEST_CASE("Benchmark - B4: B3's child on 1, 4 and 16 threads at once, and a 65th thread on the shared counter block", "[OnlineTracing][Benchmark][B4][.]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("This platform runs no other threads.");
	}
	const double OverheadNs = MeasureTimingOverheadNs();
	const double OpOverheadNs = MeasureOpOverheadNs();
	constexpr int32 BatchesPerThread = 250;
	constexpr int32 TimedOpsPerThread = 1000;
	UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b4_host", "HardwareThreads=[{threads}], Cores=[{cores}]", FPlatformMisc::NumberOfCoresIncludingHyperthreads(), FPlatformMisc::NumberOfCores());
	TArray<FSiteResult> Sites;
	double OneThreadP50 = 0.0;
	bool bMagazinesNeeded = false;
	FString Where;
	for (const int32 NumThreads : { 1, 4, 16 })
	{
		TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config)
		{
			Config.Boot.MaxLiveSpans = FTracingBootConfig::LiveSpansRange.Max;
		});
		FTracingProviderTestAccess::StartDrainer(Provider.Get(), /*bOwnThread*/ true);
		// Each round fits the slots its threads find free: nothing frees a slot inside a round, which ends before the
		// drainer's 100 ms flush, so a round past them would time the pool-full path. Each thread's parent holds one.
		const int32 MaxOpsPerThread = (FTracingBootConfig::LiveSpansRange.Max - NumThreads) / NumThreads;
		const int32 RoundBatches = FMath::Min(BatchesPerThread, (MaxOpsPerThread - TimedOpsPerThread) / OpsPerBatch);
		REQUIRE(RoundBatches > 0);
		TArray<double> P50s;
		TArray<double> P99s;
		TArray<TArray<double>> PerThread;
		PerThread.SetNum(NumThreads);
		// Made before timing, so nothing grows while a thread is timed.
		TArray<TArray<uint64>> PerThreadTicks;
		PerThreadTicks.SetNum(NumThreads);
		for (int32 Thread = 0; Thread < NumThreads; ++Thread)
		{
			PerThread[Thread].Reserve(RoundBatches);
			PerThreadTicks[Thread].SetNumUninitialized(TimedOpsPerThread);
		}
		TArray<double> WakePerOp;
		WakePerOp.SetNumZeroed(NumThreads);
		// Per thread: shared writes per operation, and its free-list and export-list exchanges per operation.
		TArray<double> SharedPerOp;
		TArray<double> PopsPerOp;
		TArray<double> PushesPerOp;
		SharedPerOp.SetNumZeroed(NumThreads);
		PopsPerOp.SetNumZeroed(NumThreads);
		PushesPerOp.SetNumZeroed(NumThreads);
		// The threads start once and run every round, so each keeps its own counter block: none counts on the shared
		// overflow block. Each round starts when this thread releases it, and ends when every thread has run it.
		std::atomic<int32> NextRound = 0;
		std::atomic<int32> NumRoundsRun = 0;
		// Each thread counts itself in as it waits for a round, so a round starts with every thread at its start line.
		std::atomic<int32> NumReady = 0;
		std::atomic<bool> bTimedOut = false;
		// The counters around the timed rounds only: from after every parent started to before the counted round.
		FTracingCounterTotals Before = Provider.Get().GetCounterTotals();
		FTracingCounterTotals AfterTimed = Before;
		{
			TArray<TestUtils::FJoinedThread> Threads;
			for (int32 Thread = 0; Thread < NumThreads; ++Thread)
			{
				Threads.Emplace([&, Thread]()
				{
					FOwnedSpan Parent = StartSpan(OnlineTracingTestScope, "B4.Parent", { .Parent = FSpanParent::Root() });
					const auto Op = [&Parent](const int32 Index)
					{
						FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B4.Child", { .Parent = Parent });
						Span.End();
					};
					for (int32 Round = 0; Round <= NumRounds; ++Round)
					{
						NumReady.fetch_add(1, std::memory_order_release);
						const double GiveUpAt = FPlatformTime::Seconds() + TestUtils::MaxWait.GetTotalSeconds();
						while (NextRound.load(std::memory_order_acquire) <= Round && !bTimedOut.load())
						{
							if (FPlatformTime::Seconds() > GiveUpAt)
							{
								bTimedOut.store(true);
							}
							FPlatformProcess::Yield();
						}
						if (bTimedOut.load())
						{
							break;
						}
						// The last round counts, untimed.
						const bool bCounted = Round == NumRounds;
						FTracingSharedWrites::Reset();
						PerThread[Thread].Reset();
						TimeBatches(RoundBatches, Op, PerThread[Thread]);
						TimeOps(PerThreadTicks[Thread], Op);
						if (bCounted)
						{
							const double NumOps = RoundBatches * OpsPerBatch + TimedOpsPerThread;
							SharedPerOp[Thread] = (FTracingSharedWrites::GetTotal() - FTracingSharedWrites::Get(ETracingSharedWrite::Wake)) / NumOps;
							WakePerOp[Thread] = FTracingSharedWrites::Get(ETracingSharedWrite::Wake) / NumOps;
							PopsPerOp[Thread] = FTracingSharedWrites::Get(ETracingSharedWrite::FreeListPop) / NumOps;
							PushesPerOp[Thread] = FTracingSharedWrites::Get(ETracingSharedWrite::ExportPush) / NumOps;
						}
						NumRoundsRun.fetch_add(1, std::memory_order_release);
					}
					Parent.End();
				});
			}
			for (int32 Round = 0; Round <= NumRounds && !bTimedOut.load(); ++Round)
			{
				const bool bCounted = Round == NumRounds;
				// The ready barrier: every thread waits at this round's start before it is released.
				if (!TestUtils::WaitUntil([&NumReady, &bTimedOut, Round, NumThreads]() { return NumReady.load(std::memory_order_acquire) >= NumThreads * (Round + 1) || bTimedOut.load(); }))
				{
					bTimedOut.store(true);
					break;
				}
				if (Round == 0)
				{
					Before = Provider.Get().GetCounterTotals();
				}
				else if (bCounted)
				{
					AfterTimed = Provider.Get().GetCounterTotals();
				}
				GTracingCountSharedWrites.store(bCounted, std::memory_order_relaxed);
				NextRound.store(Round + 1, std::memory_order_release);
				const bool bRan = TestUtils::WaitUntil([&NumRoundsRun, &bTimedOut, Round, NumThreads]()
				{
					return NumRoundsRun.load(std::memory_order_acquire) >= NumThreads * (Round + 1) || bTimedOut.load();
				});
				GTracingCountSharedWrites.store(false, std::memory_order_relaxed);
				if (!bRan || bTimedOut.load())
				{
					bTimedOut.store(true);
					break;
				}
				WaitForDrain(Provider.Get());
				if (bCounted)
				{
					continue;
				}
				TArray<double> All;
				TArray<uint64> AllTicks;
				for (int32 Thread = 0; Thread < NumThreads; ++Thread)
				{
					All.Append(PerThread[Thread]);
					AllTicks.Append(PerThreadTicks[Thread]);
				}
				P50s.Add(Percentile(All, 0.5) - OverheadNs);
				P99s.Add(TicksPercentileNs(AllTicks, 0.99) - OpOverheadNs);
			}
		}
		REQUIRE_FALSE(bTimedOut.load());
		WaitForDrain(Provider.Get());
		const FTracingCounterTotals After = Provider.Get().GetCounterTotals();
		// Every timed start recorded, as the budget requires, and no thread counted on the shared overflow block.
		const uint64 TimedStarted = AfterTimed.Get(ETracingCounter::Started) - Before.Get(ETracingCounter::Started);
		const uint64 TimedRecorded = AfterTimed.Get(ETracingCounter::Recorded) - Before.Get(ETracingCounter::Recorded);
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b4_starts", "Threads=[{threads}], RoundBatches=[{batches}], OpsPerThreadPerRound=[{ops}], TimedStarts=[{started}], TimedRecorded=[{recorded}]",
			NumThreads, RoundBatches, RoundBatches * OpsPerBatch + TimedOpsPerThread, TimedStarted, TimedRecorded);
		CHECK(TimedStarted == static_cast<uint64>(NumRounds) * NumThreads * (RoundBatches * OpsPerBatch + TimedOpsPerThread));
		CHECK(TimedRecorded == TimedStarted);
		CHECK(After.NumOverflowThreads == 0);
		FTracingProviderTestAccess::StopDrainer(Provider.Get());
		FSiteResult& Site = Sites.AddDefaulted_GetRef();
		Site.Name = FString::Printf(TEXT("child of a local parent, %d threads"), NumThreads);
		Site.Ns = Median(P50s);
		Site.P99Ns = Median(P99s);
		if (NumThreads == 1)
		{
			OneThreadP50 = Site.Ns;
		}
		Site.BudgetNs = NumThreads == 1 ? 150.0 : 2.0 * OneThreadP50;
		Site.SharedWritesBudget = 2.0;
		// The p99 the verdict below judges, so a site over it is not Within.
		Site.P99BudgetNs = NumThreads > 1 ? 1000.0 : 0.0;
		Site.SharedWrites = bSharedWritesMeasured ? FMath::Max(SharedPerOp) : -1.0;
		Site.WakeWrites = bSharedWritesMeasured ? FMath::Max(WakePerOp) : -1.0;
		const double Pops = bSharedWritesMeasured ? FMath::Max(PopsPerOp) : -1.0;
		const double Pushes = bSharedWritesMeasured ? FMath::Max(PushesPerOp) : -1.0;
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b4_detail", "Threads=[{threads}], P50Ns=[{p50}], P99Ns=[{p99}], P50RatioToOneThread=[{ratio}], MaxSharedWritesPerOp=[{shared}], MaxFreeListPopsPerOp=[{pops}], MaxExportPushesPerOp=[{pushes}]",
			NumThreads, Site.Ns, Site.P99Ns, OneThreadP50 > 0.0 ? Site.Ns / OneThreadP50 : 0.0, FormatMeasured(Site.SharedWrites), FormatMeasured(Pops), FormatMeasured(Pushes));
		const bool bP50Miss = Site.Ns > Site.BudgetNs;
		const bool bP99Miss = Site.P99Ns >= 1000.0;
		// A count not measured is left out of the verdict.
		const bool bSharedMiss = bSharedWritesMeasured && Site.SharedWrites > 2.0;
		// One thread's own p50 is the budget: the verdict is on scaling, so it judges the threads beside it.
		if (NumThreads > 1 && (bP50Miss || bP99Miss || bSharedMiss))
		{
			bMagazinesNeeded = true;
			Where += FString::Printf(TEXT("%d threads: %s%s%s free-list pops %s, export pushes %s per op; "), NumThreads, bP50Miss ? TEXT("p50 ") : TEXT(""),
				bP99Miss ? TEXT("p99 ") : TEXT(""), bSharedMiss ? TEXT("shared writes ") : TEXT(""), *FormatMeasured(Pops), *FormatMeasured(Pushes));
		}
	}
	// A 65th thread: past the per-thread counter blocks, a thread counts in the shared overflow block.
	{
		TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config)
		{
			Config.Boot.MaxLiveSpans = FTracingBootConfig::LiveSpansRange.Max;
		});
		constexpr int32 NumThreads = FTracingCounters::NumBlocks + 1;
		constexpr int32 OpsPerThread = 200;
		TArray<double> SharedPerOp;
		TArray<double> OverflowPerOp;
		SharedPerOp.SetNumZeroed(NumThreads);
		OverflowPerOp.SetNumZeroed(NumThreads);
		TestUtils::FStartBarrier Barrier(NumThreads);
		GTracingCountSharedWrites.store(true, std::memory_order_relaxed);
		{
			TArray<TestUtils::FJoinedThread> Threads;
			for (int32 Thread = 0; Thread < NumThreads; ++Thread)
			{
				Threads.Emplace([&, Thread]()
				{
					Barrier.Arrive();
					FOwnedSpan Parent = StartSpan(OnlineTracingTestScope, "B4.Parent", { .Parent = FSpanParent::Root() });
					FTracingSharedWrites::Reset();
					for (int32 Index = 0; Index < OpsPerThread; ++Index)
					{
						FOwnedSpan Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "B4.Child", { .Parent = Parent });
						Span.End();
					}
					SharedPerOp[Thread] = (FTracingSharedWrites::GetTotal() - FTracingSharedWrites::Get(ETracingSharedWrite::Wake)) / static_cast<double>(OpsPerThread);
					OverflowPerOp[Thread] = (FTracingSharedWrites::Get(ETracingSharedWrite::OverflowBlock) + FTracingSharedWrites::Get(ETracingSharedWrite::OverflowRowClaim)
						+ FTracingSharedWrites::Get(ETracingSharedWrite::OverflowThreadCount)) / static_cast<double>(OpsPerThread);
					Parent.End();
				});
			}
		}
		GTracingCountSharedWrites.store(false, std::memory_order_relaxed);
		REQUIRE(Barrier.AllArrived());
		Provider.Pump();
		const int32 NumOverflowThreads = Algo::CountIf(OverflowPerOp, [](const double Each) { return Each > 0.0; });
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b4_detail", "Threads=[{threads}], OverflowThreads=[{overflow}], MaxSharedWritesPerOp=[{shared}], MaxOverflowBlockWritesPerOp=[{overflow_writes}]",
			NumThreads, bSharedWritesMeasured ? FString::FromInt(NumOverflowThreads) : FString(TEXT("not measured")), FormatMeasured(bSharedWritesMeasured ? FMath::Max(SharedPerOp) : -1.0),
			FormatMeasured(bSharedWritesMeasured ? FMath::Max(OverflowPerOp) : -1.0));
	}
	LogSites(TEXT("B4"), Sites);
	UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b4_verdict", "MagazinesNeeded=[{needed}], Where=[{where}]", bMagazinesNeeded, Where.IsEmpty() ? TEXT("none") : *Where);
}

namespace
{
	/** An Otlp sink that only receives, so the pool makes a second redacted copy. */
	struct FOtlpCopySink final : ISpanSnapshotSink
	{
		virtual ETracingSink GetSink() const override
		{
			return ETracingSink::Otlp;
		}

		virtual void ReceiveSnapshots(TConstArrayView<FSpanSnapshot> Snapshots) override
		{
			NumSpans += Snapshots.Num();
		}

		int64 NumSpans = 0;
	};

	/** NumSpans spans in logins of SpansPerLogin spans in the failure-watch scope, each root ending with Status. */
	void EndLogins(const int32 NumSpans, const int32 SpansPerLogin, const ESpanStatus Status)
	{
		for (int32 Done = 0; Done < NumSpans; Done += SpansPerLogin)
		{
			FOwnedSpan Root = StartSpan(OnlineTracingTestScope, "B5.Login", { .Parent = FSpanParent::Root() });
			for (int32 Index = 1; Index < SpansPerLogin; ++Index)
			{
				StartSpan(OnlineTracingTestScope, "B5.LoginStep", { .Parent = Root }).End();
			}
			if (Status == ESpanStatus::Error)
			{
				UE_ONLINE_TRACE_SET_ERROR(Root, "b5_failed");
			}
			else
			{
				UE_ONLINE_TRACE_SET_OK(Root);
			}
		}
	}
	/** NumSpans ended spans with eight attributes, half strings, one Sensitive, and one event. */
	void EndBenchSpans(const int32 NumSpans)
	{
		for (int32 Index = 0; Index < NumSpans; ++Index)
		{
			FOwnedSpan Span = StartSpan(OnlineTracingTestScope, "B5.Span", { .Parent = FSpanParent::Root() });
			UE_ONLINE_TRACE_SET_ATTR(Span, BenchString1, TEXT("value-0000000001"));
			UE_ONLINE_TRACE_SET_ATTR(Span, BenchString2, TEXT("value-0000000002"));
			UE_ONLINE_TRACE_SET_ATTR(Span, BenchString3, TEXT("value-0000000003"));
			UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Label, TEXT("secret-000000004"));
			UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Count, static_cast<int64>(Index));
			UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Flag, true);
			UE_ONLINE_TRACE_SET_ATTR(Span, TestAttributes::Ratio, 0.5);
			UE_ONLINE_TRACE_SET_ATTR(Span, BenchInt2, static_cast<int64>(Index * 2));
			UE_ONLINE_TRACE_ADD_EVENT(Span, "b5.event");
		}
	}
}

TEST_CASE("Benchmark - B5: the drain per recorded span to packed form with the module's sinks, quotas, copies and a publish", "[OnlineTracing][Benchmark][B5][.]")
{
	// The engine's log call alone, at Verbose, with a record of the exporter's size: its allocations are taken off the
	// exporter's Verbose case, which leaves the exporter's own.
	// Below 0 until measured: where the counting proxy cannot be installed, it stays not measured.
	double LogAllocationsPerCall = -1.0;
	{
		TestUtils::FScopedLogVerbosity Verbose(LogOnlineTracing, ELogVerbosity::Verbose);
		const FString Record = FString::ChrN(700, TEXT('x'));
		const FTCHARToUTF8 Utf8(*Record);
		const FAnsiStringView View(reinterpret_cast<const ANSICHAR*>(Utf8.Get()), Utf8.Length());
		const FTraceLogIds Ids(TestUtils::MakeContext(92, ETraceFlags::Sampled));
		constexpr int32 NumCalls = 200;
		const uint64 Start = FPlatformTime::Cycles64();
		for (int32 Index = 0; Index < NumCalls; ++Index)
		{
			UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Verbose, "b5_engine_log_call", "trace_id={trace_id} span_id={span_id} {record}", Ids.GetTraceId(), Ids.GetSpanId(), View);
		}
		const double Ns = static_cast<double>(FPlatformTime::Cycles64() - Start) * FPlatformTime::GetSecondsPerCycle64() * 1e9 / NumCalls;
#if !PLATFORM_USES_FIXED_GMalloc_CLASS
		TestUtils::FCountingMalloc::Get();
		TestUtils::FCountingMalloc::Arm();
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Verbose, "b5_engine_log_call", "trace_id={trace_id} span_id={span_id} {record}", Ids.GetTraceId(), Ids.GetSpanId(), View);
		LogAllocationsPerCall = static_cast<double>(TestUtils::FCountingMalloc::Disarm());
#endif
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b5_detail", "Site=[the engine's log call alone, Verbose, 700-byte record], NsPerCall=[{ns}], AllocationsPerCall=[{allocations}]", Ns,
			FormatMeasured(LogAllocationsPerCall));
	}

	enum class EShape : uint8
	{
		/** Unrelated roots with eight attributes and an event. */
		Plain,
		/** 100-span watched logins whose root succeeds. */
		LoginsOk,
		/** 100-span watched logins whose root fails. */
		LoginsFailed,
		/** 2-span failed logins, more than the protected table holds, so each evicts a protected trace. */
		FullTable,
	};
	struct FCase
	{
		const TCHAR* Name;
		bool bRing = true;
		bool bExporter = false;
		bool bVerbose = false;
		bool bSkipLogCall = false;
		bool bQuotas = false;
		bool bOtlpSink = false;
		bool bPublish = false;
		int32 NumSpans = 1000;
		EShape Shape = EShape::Plain;
		bool bBigRingSmallCaps = false;
	};
	const FCase Cases[] =
	{
		{ .Name = TEXT("pool only, no sink"), .bRing = false },
		{ .Name = TEXT("the ring alone") },
		{ .Name = TEXT("the ring alone, quotas on"), .bQuotas = true },
		{ .Name = TEXT("the ring, 100-span watched logins that succeed"), .Shape = EShape::LoginsOk },
		{ .Name = TEXT("the ring, 100-span watched logins that fail"), .Shape = EShape::LoginsFailed },
		{ .Name = TEXT("the ring, its protected table full of failed 2-span logins"), .Shape = EShape::FullTable },
		{ .Name = TEXT("a 1 MiB ring with the per-span caps at their least"), .bBigRingSmallCaps = true },
		{ .Name = TEXT("the ring and the log exporter, Verbose not active"), .bExporter = true },
		{ .Name = TEXT("the ring and the log exporter, Verbose active"), .bExporter = true, .bVerbose = true, .NumSpans = 200 },
		{ .Name = TEXT("the ring and the log exporter's own work, Verbose active, the log call skipped"), .bExporter = true, .bVerbose = true, .bSkipLogCall = true },
		{ .Name = TEXT("the ring and a test Otlp sink: two copies"), .bOtlpSink = true },
		{ .Name = TEXT("the ring, with a Sum and a publish each drain"), .bPublish = true },
	};
	TArray<FSiteResult> Sites;
	for (const FCase& Case : Cases)
	{
		TestUtils::FScopedPoolProvider Provider([&Case](FTracingProviderConfig& Config)
		{
			Config.Boot.MaxLiveSpans = FTracingBootConfig().MaxLiveSpans;
			Config.FailureWatchScopes = { TEXT("OnlineTracing.Test") };
			Config.Boot.ReplayBufferBytes = Case.bRing ? FTracingBootConfig().ReplayBufferBytes : 0;
			if (Case.bBigRingSmallCaps)
			{
				Config.Boot.ReplayBufferBytes = FTracingBootConfig::ReplayBufferBytesRange.Max;
				Config.Boot.MaxAttributesPerSpan = FTracingBootConfig::AttributesPerSpanRange.Min;
				Config.Boot.MaxEventsPerSpan = FTracingBootConfig::EventsPerSpanRange.Min;
				Config.Boot.MaxValueBytesPerSpan = FTracingBootConfig::ValueBytesPerSpanRange.Min;
			}
			Config.bLogExport = Case.bExporter;
			Config.StatsInterval = FTimespan::Zero();
			if (Case.bQuotas)
			{
				Config.ScopeQuotas = { { TEXT("OnlineTracing.Test"), 4096 } };
			}
		});
		TOptional<TestUtils::FScopedLogVerbosity> Verbose;
		if (Case.bVerbose)
		{
			Verbose.Emplace(LogOnlineTracing, ELogVerbosity::Verbose);
		}
		else
		{
			// At Log, so a command line that raises the category cannot make a case labelled not Verbose write records.
			Verbose.Emplace(LogOnlineTracing, ELogVerbosity::Log);
		}
		FTracingLogExporter* const Exporter = FTracingProviderTestAccess::GetLogExporter(Provider.Get());
		if (Exporter)
		{
			Exporter->SetSkipLogCallForTests(Case.bSkipLogCall);
		}
		FOtlpCopySink Otlp;
		TOptional<TestUtils::FScopedSnapshotSink> OtlpRegistration;
		if (Case.bOtlpSink)
		{
			OtlpRegistration.Emplace(Provider.GetPool(), Otlp);
		}
		int32 NumPublished = 0;
		const FDelegateHandle Listener = Provider.Get().OnStats().AddLambda([&NumPublished](const FTracingStats& Stats) { ++NumPublished; });
		const double NsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1e9;
		TArray<double> PerSpan;
		double Allocations = -1.0;
		const auto EndSpans = [&Case]()
		{
			switch (Case.Shape)
			{
			case EShape::LoginsOk:
				EndLogins(Case.NumSpans, 100, ESpanStatus::Ok);
				break;
			case EShape::LoginsFailed:
				EndLogins(Case.NumSpans, 100, ESpanStatus::Error);
				break;
			case EShape::FullTable:
				EndLogins(Case.NumSpans, 2, ESpanStatus::Error);
				break;
			default:
				EndBenchSpans(Case.NumSpans);
				break;
			}
		};
		// A first round warms every buffer; the last counts allocations, untimed.
		for (int32 Round = 0; Round <= NumRounds + 1; ++Round)
		{
			EndSpans();
			if (Case.bPublish)
			{
				FTracingProviderTestAccess::RequestStatsSummary(Provider.Get(), ETracingStatsReason::ConfigChange, false);
			}
			if (Round == NumRounds + 1)
			{
#if !PLATFORM_USES_FIXED_GMalloc_CLASS
				TestUtils::FCountingMalloc::Get();
				TestUtils::FCountingMalloc::Arm();
				Provider.Pump();
				Allocations = static_cast<double>(TestUtils::FCountingMalloc::Disarm()) / Case.NumSpans;
#else
				Provider.Pump();
#endif
				continue;
			}
			const uint64 Start = FPlatformTime::Cycles64();
			const int32 NumDrained = Provider.Pump();
			const uint64 End = FPlatformTime::Cycles64();
			REQUIRE(NumDrained == Case.NumSpans);
			if (Round > 0)
			{
				PerSpan.Add(static_cast<double>(End - Start) * NsPerCycle / Case.NumSpans);
			}
		}
		if (Exporter)
		{
			Exporter->SetSkipLogCallForTests(false);
		}
		Provider.Get().OnStats().Remove(Listener);
		if (const FTracingReplayRing* const Ring = FTracingProviderTestAccess::GetRing(Provider.Get()))
		{
			UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b5_detail", "Site=[{site}], RingEntries=[{entries}], Held=[{held}], Protected=[{protected}], EvictedProtected=[{evicted}]", Case.Name,
				Ring->GetNumEntries(), Ring->GetNumHeld(), Ring->GetNumProtected(), Provider.Get().GetCounterTotals().Get(ETracingDrainCounter::RingEvictedProtected));
		}
		FSiteResult& Site = Sites.AddDefaulted_GetRef();
		Site.Name = Case.Name;
		Site.Ns = Median(PerSpan);
		Site.BudgetNs = 2000.0;
		// The engine's log call allocates: one call per span is taken off, so the exporter's own allocations remain.
		const bool bLogCalls = Case.bVerbose && !Case.bSkipLogCall;
		// Not measured when either count was not: the log call's own cannot be taken off a count it was not measured
		// for.
		Site.Allocations = Allocations < 0.0 ? Allocations : !bLogCalls ? Allocations : LogAllocationsPerCall < 0.0 ? -1.0 : FMath::Max(0.0, Allocations - LogAllocationsPerCall);
		if (bLogCalls)
		{
			UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b5_detail", "Site=[{site}], AllocationsPerSpan=[{allocations}], EngineLogCallAllocationsPerCall=[{log_allocations}]", Case.Name, FormatMeasured(Allocations),
				FormatMeasured(LogAllocationsPerCall));
		}
		if (Case.bPublish)
		{
			CHECK(NumPublished >= NumRounds);
		}
	}

	// A record cut to fit, measured once, against the same record written whole.
	{
		TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config) { Config.Boot.ReplayBufferBytes = 64 * 1024; });
		EndBenchSpans(1);
		Provider.Pump();
		const FTracingReplayRing* const Ring = FTracingProviderTestAccess::GetRing(Provider.Get());
		REQUIRE(Ring != nullptr);
		TArray<FRingEntryRef> Refs;
		Ring->CollectEntries(ERingSelection::All, {}, Refs);
		REQUIRE(Refs.Num() == 1);
		TArray<uint8> Entry;
		Entry.SetNumZeroed(Ring->GetLayout().GetEntryBytes());
		REQUIRE(Ring->CopyEntry(Refs[0], Entry.GetData()));
		TArray<ANSICHAR> Buffer;
		Buffer.SetNumZeroed(GetTracingRecordBufferBytes(Provider.Get().GetBootConfig()));
		FTracingRecordOutcome Outcome;
		const int32 Whole = WriteTracingSpanRecord(Ring->GetLayout(), Entry.GetData(), Provider.GetRegistry(), true, Buffer.GetData(), Buffer.Num(), Outcome);
		const auto TimeRecord = [&Ring, &Entry, &Provider, &Buffer, &Outcome](const int32 Capacity)
		{
			constexpr int32 NumCalls = 2000;
			const uint64 Start = FPlatformTime::Cycles64();
			for (int32 Index = 0; Index < NumCalls; ++Index)
			{
				WriteTracingSpanRecord(Ring->GetLayout(), Entry.GetData(), Provider.GetRegistry(), true, Buffer.GetData(), Capacity, Outcome);
			}
			return static_cast<double>(FPlatformTime::Cycles64() - Start) * FPlatformTime::GetSecondsPerCycle64() * 1e9 / NumCalls;
		};
		const double WholeNs = TimeRecord(Buffer.Num());
		const double CutNs = TimeRecord(Whole / 2);
		CHECK(Outcome.bCut);
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b5_detail", "Site=[a record cut to fit half its length, measured once], WholeBytes=[{whole}], WholeNs=[{whole_ns}], CutNs=[{cut_ns}]", Whole, WholeNs, CutNs);
	}

	// Failure replay at the defaults with a 100-span failed login: its time and its allocations per call, on the
	// caller.
	{
		// Sampled, so the backlog's free never takes a span of the login before it drains.
		TestUtils::FFixedSampler Always(true);
		TestUtils::FScopedPoolProvider Provider([&Always](FTracingProviderConfig& Config)
		{
			Config.Sampler = &Always;
			Config.Boot.MaxLiveSpans = FTracingBootConfig().MaxLiveSpans;
			Config.FailureWatchScopes = { TEXT("OnlineTracing.Test") };
			Config.Boot.ReplayBufferBytes = FTracingBootConfig().ReplayBufferBytes;
		});
		EndLogins(100, 100, ESpanStatus::Error);
		Provider.Pump();
		TArray<double> PerCall;
		FTracingReplayResult Result;
		for (int32 Round = 0; Round <= NumRounds; ++Round)
		{
			const uint64 Start = FPlatformTime::Cycles64();
			Result = Provider.Get().FlushFailureReplay(FTracingReplayFilter(), 64 * 1024);
			const uint64 End = FPlatformTime::Cycles64();
			if (Round > 0)
			{
				PerCall.Add(static_cast<double>(End - Start) * FPlatformTime::GetSecondsPerCycle64() * 1e9);
			}
		}
		double ReplayAllocations = -1.0;
#if !PLATFORM_USES_FIXED_GMalloc_CLASS
		TestUtils::FCountingMalloc::Get();
		TestUtils::FCountingMalloc::Arm();
		Provider.Get().FlushFailureReplay(FTracingReplayFilter(), 64 * 1024);
		ReplayAllocations = static_cast<double>(TestUtils::FCountingMalloc::Disarm());
#endif
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "b5_detail", "Site=[failure replay, defaults, a 100-span failed login], Spans=[{spans}], LeftOut=[{left_out}], Bytes=[{bytes}], RingHeld=[{held}], RingProtected=[{protected}], NsPerCall=[{ns}], AllocationsPerCall=[{allocations}]",
			Result.NumSpans, Result.NumLeftOut, Result.NumBytes, FTracingProviderTestAccess::GetRing(Provider.Get())->GetNumHeld(), FTracingProviderTestAccess::GetRing(Provider.Get())->GetNumProtected(),
			Median(PerCall), FormatMeasured(ReplayAllocations));
	}
	LogSites(TEXT("B5"), Sites);
}

TEST_CASE("Benchmark - B2 and B3 broken down: the steps of a start and an end, each timed apart", "[OnlineTracing][Benchmark][Breakdown][.]")
{
	const double OverheadNs = MeasureTimingOverheadNs();
	const auto PerOpNs = [OverheadNs](auto&& Op)
	{
		TArray<double> Batches;
		Batches.Reserve(4000);
		TimeBatches(4000, Op, Batches);
		return Percentile(MoveTemp(Batches), 0.5) - OverheadNs;
	};
	TestUtils::FScopedPoolProvider Provider([](FTracingProviderConfig& Config)
	{
		Config.Boot.SampleRate = 0.0f;
		Config.Boot.MaxLiveSpans = FTracingBootConfig::LiveSpansRange.Max;
		Config.Boot.MaxSampledRootsPerSecond = FTracingBootConfig::SampledPerSecondRange.Max;
	});
	FTracingCounters& Counters = Provider.GetPool().GetCounters();
	volatile uint64 Sink = 0;
	const auto Log = [](const TCHAR* const Path, const TCHAR* const Step, const double Ns)
	{
		UE_ONLINE_TRACE_BENCHMARK_LOGFMT(Display, "breakdown", "Path=[{path}], Step=[{step}], Ns=[{ns}]", Path, Step, Ns);
	};
	// The unsampled path: a root the sampler drops, then its parts.
	Log(TEXT("B2"), TEXT("whole: a root start and end, not sampled"), PerOpNs([](const int32 Index)
	{
		UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "Breakdown.Root", { .Parent = FSpanParent::Root() }).End();
	}));
	Log(TEXT("B2"), TEXT("the macro and the handle, scope not enabled"), PerOpNs([](const int32 Index)
	{
		UE_ONLINE_TRACE_START_SPAN(OnlineTracingOtherTestScope, "Breakdown.Disabled", { .Parent = FSpanParent::Root() }).End();
	}));
	Log(TEXT("B2"), TEXT("ids: three draws, a trace id and a span id"), PerOpNs([&Sink](const int32 Index)
	{
		FTraceIdGenerator& Generator = GetThreadTraceIdGenerator();
		Sink = Generator.Next(0, 0) ^ Generator.Next(0, 0) ^ Generator.Next(0, 0);
	}));
	Log(TEXT("B2"), TEXT("the counter block: the thread's block and two adds"), PerOpNs([&Counters](const int32 Index)
	{
		FTracingCounterBlock& Block = Counters.GetThreadBlock();
		Block.Add(ETracingCounter::Started);
		Block.Add(ETracingCounter::NotSampled);
	}));
	Log(TEXT("B2"), TEXT("the context: the current one read and a new one made"), PerOpNs([&Sink](const int32 Index)
	{
		const FSpanContext Current = GetCurrentSpanContext();
		const FSpanContext Made(TestValues::MakeExampleTraceId(), TestValues::MakeExampleSpanId(), ETraceFlags::None);
		Sink = Current.IsValid() ? 1 : static_cast<uint64>(Made.IsValid());
	}));
	// The recorded path: a recorded child and a sampled root, the start and the end apart, sixteen at a time.
	Provider.Remake([](FTracingProviderConfig& Config)
	{
		Config.Boot.SampleRate = 1.0f;
		Config.Boot.MaxLiveSpans = FTracingBootConfig::LiveSpansRange.Max;
		Config.Boot.MaxSampledRootsPerSecond = FTracingBootConfig::SampledPerSecondRange.Max;
	});
	FOwnedSpan Parent = StartSpan(OnlineTracingTestScope, "Breakdown.Parent", { .Parent = FSpanParent::Root() });
	REQUIRE(Parent.IsRecording());
	const double NsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1e9;
	for (const bool bRoot : { false, true })
	{
		TArray<double> Starts;
		TArray<double> Ends;
		Starts.Reserve(1000);
		Ends.Reserve(1000);
		FOwnedSpan Spans[OpsPerBatch];
		for (int32 Batch = 0; Batch < 1000; ++Batch)
		{
			const uint64 T0 = FPlatformTime::Cycles64();
			for (FOwnedSpan& Span : Spans)
			{
				Span = UE_ONLINE_TRACE_START_SPAN(OnlineTracingTestScope, "Breakdown.Recorded", { .Parent = bRoot ? FSpanParent::Root() : FSpanParent(Parent) });
			}
			const uint64 T1 = FPlatformTime::Cycles64();
			for (FOwnedSpan& Span : Spans)
			{
				Span.End();
			}
			const uint64 T2 = FPlatformTime::Cycles64();
			Starts.Add(static_cast<double>(T1 - T0) * NsPerCycle / OpsPerBatch - OverheadNs);
			Ends.Add(static_cast<double>(T2 - T1) * NsPerCycle / OpsPerBatch - OverheadNs);
			if (Batch % 64 == 63)
			{
				Provider.Pump();
			}
		}
		Log(bRoot ? TEXT("B3 sampled root") : TEXT("B3 child"), TEXT("the start"), Percentile(MoveTemp(Starts), 0.5));
		Log(bRoot ? TEXT("B3 sampled root") : TEXT("B3 child"), TEXT("the end"), Percentile(MoveTemp(Ends), 0.5));
		Provider.Pump();
	}
	Parent.End();
	Provider.Pump();
}
} // UE::Online::Trace::RecordingBenchmark
