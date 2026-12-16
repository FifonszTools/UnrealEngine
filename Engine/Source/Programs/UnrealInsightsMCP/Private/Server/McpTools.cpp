// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "McpTools.h"
#include "TraceSession.h"
#include "Aggregation.h"
#include "GpuScopeNames.h"
#include "GpuScopeWalk.h"
#include "McpProgress.h"
#include "McpProtocol.h"
#include "MetricsDisplayInfo.h"
#include "ParentWatch.h"
#include "UnrealInsightsMCP.h"

#include "Algo/BinarySearch.h"
#include "Containers/Set.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "JsonDomBuilder.h"
#include "Logging/LogVerbosity.h"
#include "Misc/Parse.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Tasks/Task.h"

#include <limits>

namespace McpTools
{

static FJsonDomBuilder::FArray MakeTimerArray(const TArray<FTimerAggregation>& Timers)
{
	FJsonDomBuilder::FArray Arr;
	for (const FTimerAggregation& Timer : Timers)
	{
		Arr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Timer.Name)
			.Set(TEXT("timer_id"), static_cast<double>(Timer.TimerId))
			.Set(TEXT("count"), static_cast<double>(Timer.Count))
			.Set(TEXT("total_inclusive_ms"),   FMath::RoundToDouble(Timer.TotalInclusiveTime   * 100.0)  / 100.0)
			.Set(TEXT("avg_inclusive_ms"),     FMath::RoundToDouble(Timer.AvgInclusiveTime     * 1000.0) / 1000.0)
			.Set(TEXT("max_inclusive_ms"),     FMath::RoundToDouble(Timer.MaxInclusiveTime     * 1000.0) / 1000.0)
			.Set(TEXT("median_inclusive_ms"),  FMath::RoundToDouble(Timer.MedianInclusiveTime  * 1000.0) / 1000.0)
			.Set(TEXT("total_exclusive_ms"),   FMath::RoundToDouble(Timer.TotalExclusiveTime   * 100.0)  / 100.0)
			.Set(TEXT("self_time_pct"),        FMath::RoundToDouble(TraceAnalysisCore::ComputeSelfTimePercent(Timer.TotalInclusiveTime, Timer.TotalExclusiveTime) * 100.0) / 100.0));
	}
	return Arr;
}

// Seconds to the nanosecond: the lifetimes and the window are reported to that precision, so that a short one is not
// reported as 0.
static double RoundToNanoseconds(double Seconds)
{
	return FMath::RoundToDouble(Seconds * 1000000000.0) / 1000000000.0;
}

// A tag / group's lifetime summary: its freed allocations' count, mean lifetime and game-frame buckets.
static FJsonDomBuilder::FObject MakeGroupLifetimeObject(const FMemoryGroupLifetime& Lifetime)
{
	const double AvgSeconds = Lifetime.FreedCount > 0
		? Lifetime.TotalLifetimeSeconds / static_cast<double>(Lifetime.FreedCount) : 0.0;
	return FJsonDomBuilder::FObject()
		.Set(TEXT("freed_count"), static_cast<double>(Lifetime.FreedCount))
		.Set(TEXT("avg_lifetime_seconds"), RoundToNanoseconds(AvgSeconds))
		.Set(TEXT("same_frame"), static_cast<double>(Lifetime.FrameBucketCounts[0]))
		.Set(TEXT("frames_1_to_10"), static_cast<double>(Lifetime.FrameBucketCounts[1]))
		.Set(TEXT("frames_over_10"), static_cast<double>(Lifetime.FrameBucketCounts[2]));
}

// The query-wide lifetime histogram, by game frames and by time, with the window's length to derive rates from.
static FJsonDomBuilder::FObject MakeLifetimeHistogramObject(const FMemoryGrowthResult& Growth)
{
	const FMemoryLifetimeHistogram& Lifetime = Growth.Lifetime;
	auto MakeBucket =
		[](uint64 Count, uint64 Bytes)
		{
			return FJsonDomBuilder::FObject()
				.Set(TEXT("count"), static_cast<double>(Count))
				.Set(TEXT("bytes"), static_cast<double>(Bytes));
		};

	static const TCHAR* FrameBucketNames[MemoryLifetimeFrameBucketCount] =
		{ TEXT("same_frame"), TEXT("frames_1_to_10"), TEXT("frames_over_10") };
	static const TCHAR* TimeBucketNames[MemoryLifetimeTimeBucketCount] =
		{ TEXT("under_1ms"), TEXT("1ms_to_10ms"), TEXT("10ms_to_100ms"), TEXT("100ms_to_1s"), TEXT("over_1s") };

	FJsonDomBuilder::FObject Frames;
	for (int32 Bucket = 0; Bucket < MemoryLifetimeFrameBucketCount; ++Bucket)
	{
		Frames.Set(FrameBucketNames[Bucket], MakeBucket(Lifetime.FrameBucketCounts[Bucket], Lifetime.FrameBucketBytes[Bucket]));
	}
	FJsonDomBuilder::FObject Times;
	for (int32 Bucket = 0; Bucket < MemoryLifetimeTimeBucketCount; ++Bucket)
	{
		Times.Set(TimeBucketNames[Bucket], MakeBucket(Lifetime.TimeBucketCounts[Bucket], Lifetime.TimeBucketBytes[Bucket]));
	}

	const double AvgSeconds = Lifetime.FreedCount > 0
		? Lifetime.TotalLifetimeSeconds / static_cast<double>(Lifetime.FreedCount) : 0.0;
	return FJsonDomBuilder::FObject()
		.Set(TEXT("window_seconds"), RoundToNanoseconds(Growth.TimeB - Growth.TimeA))
		.Set(TEXT("window_frames"), static_cast<double>(Growth.WindowFrames))
		.Set(TEXT("freed_count"), static_cast<double>(Lifetime.FreedCount))
		.Set(TEXT("freed_bytes"), static_cast<double>(Lifetime.FreedBytes))
		.Set(TEXT("never_freed_count"), static_cast<double>(Lifetime.NeverFreedCount))
		.Set(TEXT("never_freed_bytes"), static_cast<double>(Lifetime.NeverFreedBytes))
		.Set(TEXT("avg_lifetime_seconds"), RoundToNanoseconds(AvgSeconds))
		.Set(TEXT("frames"), Frames)
		.Set(TEXT("time"), Times);
}

static FJsonDomBuilder::FArray MakeGroupGrowthArray(const TArray<FMemoryGroupGrowth>& Groups, EMemoryGrowthGroupBy GroupBy, bool bIncludeLifetime)
{
	FJsonDomBuilder::FArray Arr;
	for (const FMemoryGroupGrowth& Group : Groups)
	{
		FJsonDomBuilder::FObject GroupObj;
		GroupObj
			.Set(TEXT("key"), Group.Key)
			.Set(TEXT("name"), Group.Name)
			.Set(TEXT("bytes"), static_cast<double>(Group.Bytes))
			.Set(TEXT("alloc_count"), static_cast<double>(Group.AllocCount));
		if (GroupBy == EMemoryGrowthGroupBy::Callstack)
		{
			FJsonDomBuilder::FArray FramesArr;
			for (const FMemoryStackFrame& Frame : Group.Frames)
			{
				FramesArr.Add(FJsonDomBuilder::FObject()
					.Set(TEXT("module"), Frame.Module)
					.Set(TEXT("function"), Frame.Function)
					.Set(TEXT("file"), Frame.File)
					.Set(TEXT("line"), static_cast<double>(Frame.Line)));
			}
			GroupObj
				.Set(TEXT("callstack_id"), static_cast<double>(Group.CallstackId))
				.Set(TEXT("top_tag"), Group.TopTag)
				.Set(TEXT("frames"), FramesArr);
		}
		if (bIncludeLifetime)
		{
			GroupObj.Set(TEXT("lifetime"), MakeGroupLifetimeObject(Group.Lifetime));
		}
		Arr.Add(GroupObj);
	}
	return Arr;
}

static FJsonDomBuilder::FArray MakeTagGrowthArray(const TArray<FTagGrowth>& Tags, bool bIncludeLifetime)
{
	FJsonDomBuilder::FArray Arr;
	for (const FTagGrowth& Tag : Tags)
	{
		FJsonDomBuilder::FArray AllocsArr;
		for (const FAllocationDetail& A : Tag.TopAllocations)
		{
			FJsonDomBuilder::FArray StackArr;
			for (const FString& F : A.Callstack)
			{
				StackArr.Add(F);
			}

			AllocsArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("size"), static_cast<double>(A.Size))
				.Set(TEXT("address"), FString::Printf(TEXT("0x%016llx"), static_cast<uint64>(A.Address)))
				.Set(TEXT("time"), FMath::RoundToDouble(A.StartTime * 1000.0) / 1000.0)
				.Set(TEXT("callstack_id"), static_cast<double>(A.CallstackId))
				.Set(TEXT("callstack"), StackArr));
		}

		FJsonDomBuilder::FObject TagObj;
		TagObj
			.Set(TEXT("tag_path"), Tag.TagPath)
			.Set(TEXT("bytes"), static_cast<double>(Tag.Bytes))
			.Set(TEXT("alloc_count"), static_cast<double>(Tag.AllocCount))
			.Set(TEXT("top_allocations"), AllocsArr);
		if (bIncludeLifetime)
		{
			TagObj.Set(TEXT("lifetime"), MakeGroupLifetimeObject(Tag.Lifetime));
		}
		Arr.Add(TagObj);
	}
	return Arr;
}

// Maps the include_allocs / include_heaps / include_swaps tool options to the allocation kinds
// an allocation query counts.
static EMemoryAllocKinds MakeAllocKinds(bool bIncludeAllocs, bool bIncludeHeaps, bool bIncludeSwaps)
{
	EMemoryAllocKinds Kinds = EMemoryAllocKinds::None;
	if (bIncludeAllocs)
	{
		Kinds |= EMemoryAllocKinds::Allocs;
	}
	if (bIncludeHeaps)
	{
		Kinds |= EMemoryAllocKinds::Heaps;
	}
	if (bIncludeSwaps)
	{
		Kinds |= EMemoryAllocKinds::Swaps;
	}
	return Kinds;
}

/** The error of every net tool for a trace analyzed for net data (include_net) that carried none. */
static const TCHAR* const NoNetDataError = TEXT("This trace contains no net data. Recapture with net tracing enabled (e.g. -trace=net; NetTrace verbosity via -NetTrace=<level>).");

static const TCHAR* const NoAllocKindsError = TEXT("include_allocs, include_heaps and include_swaps are all false; set at least one to true");

// first_frame_s / last_frame_s / covered_s: the time the trace holds frames for, null without frames.
// duration_seconds alone misleads for a tail or late-connect capture: trace times count from process
// launch, so it reports process uptime at the last event.
static void SetCoverageFields(FJsonDomBuilder::FObject& Json, const FSessionMetadata& Meta)
{
	if (Meta.bHasFrames)
	{
		Json.Set(TEXT("first_frame_s"), FMath::RoundToDouble(Meta.FirstFrameSeconds * 100.0) / 100.0)
			.Set(TEXT("last_frame_s"), FMath::RoundToDouble(Meta.LastFrameSeconds * 100.0) / 100.0)
			.Set(TEXT("covered_s"), FMath::RoundToDouble((Meta.LastFrameSeconds - Meta.FirstFrameSeconds) * 100.0) / 100.0);
	}
	else
	{
		Json.Set(TEXT("first_frame_s"), nullptr)
			.Set(TEXT("last_frame_s"), nullptr)
			.Set(TEXT("covered_s"), nullptr);
	}
}

static const TCHAR* GetConfigurationName(const FSessionMetadata& Meta)
{
	static const TCHAR* ConfigNames[] = { TEXT("Unknown"), TEXT("Debug"), TEXT("DebugGame"), TEXT("Development"), TEXT("Shipping"), TEXT("Test") };
	return (Meta.ConfigurationType < UE_ARRAY_COUNT(ConfigNames)) ? ConfigNames[Meta.ConfigurationType] : TEXT("Unknown");
}

// Points out Verse samples that this session did not analyze. Set only when the trace has them, so a
// result for a trace without Verse data keeps its existing key set.
static void SetUnanalyzedVerseHint(FJsonDomBuilder::FObject& Json, const FInsightsTraceSession& Session)
{
	const uint64 Samples = Session.GetVerseSamplesInTrace();
	if (Samples > 0 && !Session.IsVerseModeEnabled())
	{
		Json.Set(TEXT("verse_samples_present"), static_cast<double>(Samples))
			.Set(TEXT("verse_hint"), TEXT("This trace contains Verse sampling. Call trace_open again with include_verse=true to analyze it with the trace-verse tools."));
	}
}

// For GPU queues without GPU scopes (FGpuData::HasNoGpuScopes): the queues, that there is no GPU time, and, for a process
// that ran with -nullrhi, why. Empty for any other GPU data.
static FString MakeNoGpuScopesText(const FInsightsTraceSession& Session)
{
	const FGpuData& GpuData = Session.GetGpuData();
	if (!GpuData.HasNoGpuScopes())
	{
		return FString();
	}

	TArray<FString> QueueNames;
	for (const FGpuQueueInfo& Queue : GpuData.Queues)
	{
		QueueNames.Add(Queue.GetDisplayName());
	}
	FString Text = FString::Printf(TEXT("GPU: the trace declares GPU queues (%s) but has no GPU work, wait or breadcrumb scope on them, so it has no GPU times."),
		*FString::Join(QueueNames, TEXT(", ")));
	if (FParse::Param(*Session.GetSessionMetadata().CommandLine, TEXT("nullrhi")))
	{
		Text += TEXT(" The process ran with -nullrhi: the null RHI declares one graphics queue and sends only frame boundaries. Capture without -nullrhi to measure the GPU.");
	}
	return Text;
}

// For GPU data with no GPU time: queues without GPU scopes (MakeNoGpuScopesText), or no interval kept
// (FGpuData::MakeNoKeptIntervalsWarning). With GPU events dropped while loading, that warning refers to the load
// warnings before it, so they all come, it last. Empty for any other GPU data.
static TArray<FString> MakeNoGpuTimesWarnings(const FInsightsTraceSession& Session)
{
	FString NoGpuScopes = MakeNoGpuScopesText(Session);
	if (!NoGpuScopes.IsEmpty())
	{
		return { MoveTemp(NoGpuScopes) };
	}
	const FGpuData& GpuData = Session.GetGpuData();
	FString NoKeptIntervals = GpuData.MakeNoKeptIntervalsWarning();
	if (NoKeptIntervals.IsEmpty())
	{
		return {};
	}
	return GpuData.HasDroppedGpuEvents() ? GpuData.MakeLoadWarnings() : TArray<FString>{ MoveTemp(NoKeptIntervals) };
}

// The warnings of trace_open about its GPU data, which trace_gpu_overview repeats: the problems found while loading it
// (no interval kept too), then GPU queues without GPU scopes. Empty for good GPU data, and without GPU analysis.
static TArray<FString> MakeGpuLoadWarnings(const FInsightsTraceSession& Session)
{
	TArray<FString> Warnings = Session.GetGpuData().MakeLoadWarnings();
	FString NoGpuScopes = MakeNoGpuScopesText(Session);
	if (!NoGpuScopes.IsEmpty())
	{
		Warnings.Add(MoveTemp(NoGpuScopes));
	}
	return Warnings;
}

static int32 CountCountersWithSamples(const FInsightsTraceSession& Session)
{
	int32 Count = 0;
	for (const TPair<uint32, TArray<FCounterSample>>& Pair : Session.GetCounterSamples())
	{
		if (Pair.Value.Num() > 0)
		{
			++Count;
		}
	}
	return Count;
}

// The process's memory before and after a load or a free, for the log, from FPlatformMemory::GetStats(): resident (the
// working set on Windows, the resident set on Linux, the physical footprint on Mac) and virtual (committed memory on
// Windows, address space on Linux and Mac), with their peaks. A memory regression shows as a growing "after".
static FString DescribeMemoryChange(const FPlatformMemoryStats& Before, const FPlatformMemoryStats& After)
{
	constexpr uint64 MB = 1024 * 1024;
	return FString::Printf(TEXT("resident %llu -> %llu MB (peak %llu MB), virtual %llu -> %llu MB (peak %llu MB)"),
		static_cast<unsigned long long>(Before.UsedPhysical / MB), static_cast<unsigned long long>(After.UsedPhysical / MB),
		static_cast<unsigned long long>(After.PeakUsedPhysical / MB),
		static_cast<unsigned long long>(Before.UsedVirtual / MB), static_cast<unsigned long long>(After.UsedVirtual / MB),
		static_cast<unsigned long long>(After.PeakUsedVirtual / MB));
}

FString TraceOpen(FInsightsTraceSession& Session, const FString& SessionId, TArray<FMcpEvictedSession>& Evicted, const TFunction<void (TArray<FMcpEvictedSession>&)>& ApplySessionCaps, const FString& FilePath, bool bIncludeMemory, bool bIncludeAssetLoading, bool bIncludeNet, bool bIncludeCsvFrames, bool bIncludeObjects, bool bIncludeVerse, bool bIncludeGpu, bool& bOutIsError)
{
	bOutIsError = false;

	auto EvictedArray = [&Evicted]() -> FJsonDomBuilder::FArray
	{
		FJsonDomBuilder::FArray EvictedArr;
		for (const FMcpEvictedSession& Freed : Evicted)
		{
			EvictedArr.Add(FJsonDomBuilder::FObject().Set(TEXT("session_id"), Freed.Id).Set(TEXT("file"), Freed.File));
		}
		return EvictedArr;
	};

	const FPlatformMemoryStats MemoryBefore = FPlatformMemory::GetStats();
	const double StartSeconds = FPlatformTime::Seconds();
	FString Error = Session.LoadTrace(FilePath, bIncludeMemory, bIncludeAssetLoading, bIncludeNet, bIncludeCsvFrames, bIncludeObjects, bIncludeVerse, bIncludeGpu);
	McpLog(FString::Printf(TEXT("trace_open %s: %s %s in %.1f s; memory %s"), *SessionId, *FilePath,
		Error.IsEmpty() ? TEXT("loaded") : TEXT("failed to load"), FPlatformTime::Seconds() - StartSeconds,
		*DescribeMemoryChange(MemoryBefore, FPlatformMemory::GetStats())));
	if (!Error.IsEmpty())
	{
		bOutIsError = true;
		FJsonDomBuilder::FObject ErrorResult;
		ErrorResult.Set(TEXT("error"), Error);
		// The traces freed to make room are gone whether or not the load succeeded: the caller has to know.
		if (Evicted.Num() > 0)
		{
			ErrorResult.Set(TEXT("evicted"), EvictedArray());
		}
		return ErrorResult.ToString<TCondensedJsonPrintPolicy>();
	}

	// The caps once more, now that the loaded trace's memory counts; never this trace, the caller's current one.
	if (ApplySessionCaps)
	{
		ApplySessionCaps(Evicted);
	}

	const FSessionMetadata& Meta = Session.GetSessionMetadata();
	int32 TimerCount = Session.GetTimerInfoMap().Num();
	int32 CounterCount = Session.GetCounterInfoMap().Num();

	// Frames, not frame starts (one more than the frames), and per type: the counts the frame tools report.
	const int32 GameFrameCount = Session.GetFrameCount(0);
	const int32 RenderFrameCount = Session.GetFrameCount(1);

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("status"), TEXT("ok"))
		.Set(TEXT("session_id"), SessionId)
		.Set(TEXT("file"), FilePath)
		.Set(TEXT("project_name"), Meta.ProjectName)
		.Set(TEXT("platform"), Meta.Platform)
		.Set(TEXT("duration_seconds"), FMath::RoundToDouble(Meta.TraceDurationSeconds * 100.0) / 100.0);
	SetCoverageFields(Result, Meta);
	Result
		.Set(TEXT("timer_count"), TimerCount)
		.Set(TEXT("game_frame_count"), GameFrameCount)
		.Set(TEXT("render_frame_count"), RenderFrameCount)
		.Set(TEXT("counter_count"), CounterCount)
		.Set(TEXT("include_memory"), bIncludeMemory)
		.Set(TEXT("has_memory_data"), Session.HasMemoryData())
		.Set(TEXT("include_asset_loading"), bIncludeAssetLoading)
		.Set(TEXT("has_asset_loading_data"), Session.HasAssetLoadingData())
		.Set(TEXT("include_net"), bIncludeNet)
		.Set(TEXT("has_net_data"), Session.HasNetData())
		.Set(TEXT("include_objects"), bIncludeObjects)
		.Set(TEXT("has_object_data"), Session.HasObjectData());

	// Withheld unless the caller opted in, so the default result keeps its existing key set.
	if (bIncludeCsvFrames)
	{
		Result
			.Set(TEXT("include_csv_frames"), true)
			.Set(TEXT("has_csv_frame_data"), Session.HasCsvFrameData());
	}

	if (bIncludeVerse)
	{
		Result
			.Set(TEXT("include_verse"), true)
			.Set(TEXT("has_verse_data"), Session.HasVerseData())
			.Set(TEXT("verse_sample_count"), static_cast<double>(Session.GetVerseSampleCount()));
	}
	else
	{
		SetUnanalyzedVerseHint(Result, Session);
	}

	if (bIncludeGpu)
	{
		Result
			.Set(TEXT("include_gpu"), true)
			.Set(TEXT("has_gpu_data"), Session.HasGpuData());
	}
	if (Evicted.Num() > 0)
	{
		Result.Set(TEXT("evicted"), EvictedArray());
	}

	// Set only when the analysis reported errors or warnings, or the GPU data has problems, so the result for a good trace
	// keeps its key set.
	TArray<FString> Warnings;
	for (const FInsightsTraceSession::FAnalysisMessage& AnalysisMessage : Session.GetAnalysisMessages())
	{
		Warnings.Add(FString::Printf(TEXT("The trace analysis reported %s, so the trace's data may be incomplete: %s"),
			AnalysisMessage.bIsError ? TEXT("an error") : TEXT("a warning"), *AnalysisMessage.Text));
	}
	Warnings.Append(MakeGpuLoadWarnings(Session));
	if (!Warnings.IsEmpty())
	{
		FJsonDomBuilder::FArray WarningsArr;
		for (const FString& Warning : Warnings)
		{
			WarningsArr.Add(Warning);
		}
		Result.Set(TEXT("warnings"), WarningsArr);
	}

	// In tool-search mode the model can call only the tools it has heard of.
	Result.Set(TEXT("close_with"), TEXT("trace_close (toolset trace-session) frees the trace when you are done with it; trace_sessions lists the loaded traces"));

	return Result.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceSessionInfo(const FInsightsTraceSession& Session, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	const FSessionMetadata& Meta = Session.GetSessionMetadata();

	static const TCHAR* TargetNames[] = { TEXT("Unknown"), TEXT("Game"), TEXT("Server"), TEXT("Client"), TEXT("Editor"), TEXT("Program") };

	const TCHAR* ConfigName = GetConfigurationName(Meta);
	const TCHAR* TargetName = (Meta.TargetType < UE_ARRAY_COUNT(TargetNames)) ? TargetNames[Meta.TargetType] : TEXT("Unknown");

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("platform"), Meta.Platform)
		.Set(TEXT("app_name"), Meta.AppName)
		.Set(TEXT("project_name"), Meta.ProjectName)
		.Set(TEXT("branch"), Meta.Branch)
		.Set(TEXT("build_version"), Meta.BuildVersion)
		.Set(TEXT("command_line"), Meta.CommandLine)
		.Set(TEXT("changelist"), Meta.Changelist)
		.Set(TEXT("configuration"), FString(ConfigName))
		.Set(TEXT("target_type"), FString(TargetName))
		.Set(TEXT("trace_duration_seconds"), FMath::RoundToDouble(Meta.TraceDurationSeconds * 100.0) / 100.0);
	SetCoverageFields(Json, Meta);
	return Json.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceOverview(const FInsightsTraceSession& Session, double HitchThresholdMs, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	const FSessionMetadata& Meta = Session.GetSessionMetadata();
	const TCHAR* ConfigName = GetConfigurationName(Meta);

	FFrameStats GameFrames = Session.GetFrameStats(0, HitchThresholdMs);
	TArray<FTimerAggregation> TopTimers = Session.GetTimerAggregations(5, TEXT("total_inclusive"), FString());

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("duration_seconds"), FMath::RoundToDouble(Meta.TraceDurationSeconds * 100.0) / 100.0);
	SetCoverageFields(Json, Meta);
	Json.Set(TEXT("platform"), Meta.Platform)
		.Set(TEXT("configuration"), FString(ConfigName))
		.Set(TEXT("frame_count"), GameFrames.Count);

	if (GameFrames.Count > 0)
	{
		double MinFps = (GameFrames.MaxMs > 0.0) ? (1000.0 / GameFrames.MaxMs) : 0.0;
		double MaxFps = (GameFrames.MinMs > 0.0) ? (1000.0 / GameFrames.MinMs) : 0.0;
		double HitchPct = 100.0 * GameFrames.HitchCount / GameFrames.Count;

		FJsonDomBuilder::FObject Fps;
		Fps.Set(TEXT("avg"), FMath::RoundToDouble(GameFrames.AvgFps * 100.0) / 100.0)
			.Set(TEXT("min"), FMath::RoundToDouble(MinFps * 100.0) / 100.0)
			.Set(TEXT("max"), FMath::RoundToDouble(MaxFps * 100.0) / 100.0);

		FJsonDomBuilder::FObject FrameTime;
		FrameTime.Set(TEXT("p50"), FMath::RoundToDouble(GameFrames.P50Ms * 100.0) / 100.0)
			.Set(TEXT("p95"), FMath::RoundToDouble(GameFrames.P95Ms * 100.0) / 100.0)
			.Set(TEXT("p99"), FMath::RoundToDouble(GameFrames.P99Ms * 100.0) / 100.0);

		Json.Set(TEXT("fps"), Fps)
			.Set(TEXT("hitch_threshold_ms"), HitchThresholdMs)
			.Set(TEXT("hitch_count"), GameFrames.HitchCount)
			.Set(TEXT("hitch_pct"), FMath::RoundToDouble(HitchPct * 100.0) / 100.0)
			.Set(TEXT("frame_time_ms"), FrameTime);
	}

	SetUnanalyzedVerseHint(Json, Session);

	return Json
		.Set(TEXT("top_timers"), MakeTimerArray(TopTimers))
		.Set(TEXT("counter_count"), Session.GetCounterInfoMap().Num())
		.Set(TEXT("counters_with_samples"), CountCountersWithSamples(Session))
		.Set(TEXT("timer_count"), Session.GetTimerInfoMap().Num())
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceTimingSummary(
	const FInsightsTraceSession& Session,
	int32 TopN,
	const FString& SortBy,
	const FString& Filter,
	bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	TArray<FTimerAggregation> Timers = Session.GetTimerAggregations(TopN, SortBy, Filter);

	return FJsonDomBuilder::FObject()
		.Set(TEXT("total_timers"), Session.GetTimerInfoMap().Num())
		.Set(TEXT("returned"), Timers.Num())
		.Set(TEXT("sort_by"), SortBy)
		.Set(TEXT("filter"), Filter)
		.Set(TEXT("timers"), MakeTimerArray(Timers))
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceFrameSummary(
	const FInsightsTraceSession& Session,
	const FString& FrameType,
	double HitchThresholdMs,
	bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	uint8 FrameTypeId = (FrameType == TEXT("render")) ? 1 : 0;
	FFrameStats Stats = Session.GetFrameStats(FrameTypeId, HitchThresholdMs);
	double HitchPct = (Stats.Count > 0) ? (100.0 * Stats.HitchCount / Stats.Count) : 0.0;

	return FJsonDomBuilder::FObject()
		.Set(TEXT("frame_type"), FrameType.IsEmpty() ? FString(TEXT("game")) : FrameType)
		.Set(TEXT("frame_count"), Stats.Count)
		.Set(TEXT("min_ms"), FMath::RoundToDouble(Stats.MinMs * 100.0) / 100.0)
		.Set(TEXT("max_ms"), FMath::RoundToDouble(Stats.MaxMs * 100.0) / 100.0)
		.Set(TEXT("avg_ms"), FMath::RoundToDouble(Stats.AvgMs * 100.0) / 100.0)
		.Set(TEXT("p50_ms"), FMath::RoundToDouble(Stats.P50Ms * 100.0) / 100.0)
		.Set(TEXT("p95_ms"), FMath::RoundToDouble(Stats.P95Ms * 100.0) / 100.0)
		.Set(TEXT("p99_ms"), FMath::RoundToDouble(Stats.P99Ms * 100.0) / 100.0)
		.Set(TEXT("avg_fps"), FMath::RoundToDouble(Stats.AvgFps * 100.0) / 100.0)
		.Set(TEXT("hitch_threshold_ms"), HitchThresholdMs)
		.Set(TEXT("hitch_count"), Stats.HitchCount)
		.Set(TEXT("hitch_pct"), FMath::RoundToDouble(HitchPct * 100.0) / 100.0)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceTimingCalltree(
	const FInsightsTraceSession& Session,
	const FString& TimerName,
	TOptional<uint32> TimerId,
	const FString& Direction,
	int32 TopN,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	const TMap<uint32, TArray<FScopeEvent>>& AllScopeEvents = Session.GetScopeEvents();
	const TMap<uint32, FTimerInfo>& TimerInfoMap = Session.GetTimerInfoMap();

	// The timers the call is about: the one of timer_id, else the timers of that exact name, else those whose name
	// contains it. Several timers can share a name, such as the game thread's Frame and the RHI's Frame breadcrumb;
	// the tree is of the one with the most inclusive time, and the others are listed so that a call can pick one.
	struct FCandidate
	{
		uint32 TimerId = 0;
		uint64 Count = 0;
		double TotalInclusiveMs = 0.0;
	};
	TArray<FCandidate> Candidates;
	auto AddCandidate = [&Candidates, &AllScopeEvents](uint32 Id)
	{
		FCandidate& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.TimerId = Id;
		if (const TArray<FScopeEvent>* Events = AllScopeEvents.Find(Id))
		{
			Candidate.Count = Events->Num();
			for (const FScopeEvent& Ev : *Events)
			{
				const double Ms = Ev.Duration * 1000.0;
				if (FMath::IsFinite(Ms) && Ms >= 0.0)
				{
					Candidate.TotalInclusiveMs += Ms;
				}
			}
		}
	};
	if (TimerId.IsSet())
	{
		// A timer without a name has scopes only; the timer rows list it as Timer_<id>.
		if (!TimerInfoMap.Contains(TimerId.GetValue()) && !AllScopeEvents.Contains(TimerId.GetValue()))
		{
			bOutIsError = true;
			return FJsonDomBuilder::FObject().Set(TEXT("error"), FString::Printf(TEXT("Timer id not found: %u"), TimerId.GetValue())).ToString<TCondensedJsonPrintPolicy>();
		}
		AddCandidate(TimerId.GetValue());
	}
	else
	{
		for (const TPair<uint32, FTimerInfo>& Pair : TimerInfoMap)
		{
			if (Pair.Value.Name.Equals(TimerName, ESearchCase::IgnoreCase))
			{
				AddCandidate(Pair.Key);
			}
		}
		if (Candidates.IsEmpty())
		{
			for (const TPair<uint32, FTimerInfo>& Pair : TimerInfoMap)
			{
				if (Pair.Value.Name.Contains(TimerName, ESearchCase::IgnoreCase))
				{
					AddCandidate(Pair.Key);
				}
			}
		}
		if (Candidates.IsEmpty())
		{
			bOutIsError = true;
			return FJsonDomBuilder::FObject().Set(TEXT("error"), FString::Printf(TEXT("Timer not found: %s"), *TimerName)).ToString<TCondensedJsonPrintPolicy>();
		}
	}
	Candidates.Sort([](const FCandidate& A, const FCandidate& B)
	{
		return A.TotalInclusiveMs != B.TotalInclusiveMs ? A.TotalInclusiveMs > B.TotalInclusiveMs
			: (A.Count != B.Count ? A.Count > B.Count : A.TimerId < B.TimerId);
	});
	auto NameOf = [&TimerInfoMap](uint32 Id)
	{
		const FTimerInfo* Info = TimerInfoMap.Find(Id);
		return Info ? Info->Name : FString::Printf(TEXT("Timer_%u"), Id);
	};
	const uint32 TargetTimerId = Candidates[0].TimerId;
	const FString ResolvedName = NameOf(TargetTimerId);

	bool bShowCallers = (Direction == TEXT("callers") || Direction == TEXT("both"));
	bool bShowCallees = (Direction == TEXT("callees") || Direction == TEXT("both"));

	FJsonDomBuilder::FArray CallerArr;
	if (bShowCallers)
	{
		// A root scope (Depth 0) has ParentTimerId 0, which is also a timer's id: roots go under an id no timer has.
		constexpr uint32 RootCallerId = ~0u;
		struct FCallerStats
		{
			uint32 ParentId = 0;
			uint64 Count = 0;
			double TotalInclusiveMs = 0.0;
		};
		TMap<uint32, FCallerStats> CallerMap;

		const TArray<FScopeEvent>* TargetEvents = AllScopeEvents.Find(TargetTimerId);
		if (TargetEvents)
		{
			for (const FScopeEvent& Ev : *TargetEvents)
			{
				const uint32 ParentId = Ev.Depth == 0 ? RootCallerId : Ev.ParentTimerId;
				FCallerStats& Stats = CallerMap.FindOrAdd(ParentId);
				Stats.ParentId = ParentId;
				Stats.Count++;
				double Ms = Ev.Duration * 1000.0;
				if (FMath::IsFinite(Ms) && Ms >= 0.0)
				{
					Stats.TotalInclusiveMs += Ms;
				}
			}
		}

		TArray<FCallerStats> CallerList;
		CallerMap.GenerateValueArray(CallerList);
		CallerList.Sort([](const FCallerStats& A, const FCallerStats& B)
		{
			return A.TotalInclusiveMs > B.TotalInclusiveMs;
		});
		if (TopN > 0 && CallerList.Num() > TopN)
		{
			CallerList.SetNum(TopN);
		}

		for (const FCallerStats& Caller : CallerList)
		{
			FString ParentName = (Caller.ParentId == RootCallerId) ? FString(TEXT("<root>"))
				: (TimerInfoMap.Find(Caller.ParentId)
					? TimerInfoMap.Find(Caller.ParentId)->Name
					: FString::Printf(TEXT("Timer_%u"), Caller.ParentId));
			double Avg = (Caller.Count > 0) ? (Caller.TotalInclusiveMs / Caller.Count) : 0.0;

			FJsonDomBuilder::FObject Row;
			Row.Set(TEXT("name"), ParentName);
			if (Caller.ParentId != RootCallerId)
			{
				Row.Set(TEXT("timer_id"), static_cast<double>(Caller.ParentId));
			}
			CallerArr.Add(Row
				.Set(TEXT("count"), static_cast<double>(Caller.Count))
				.Set(TEXT("total_inclusive_ms"), FMath::RoundToDouble(Caller.TotalInclusiveMs * 100.0) / 100.0)
				.Set(TEXT("avg_inclusive_ms"),   FMath::RoundToDouble(Avg                    * 1000.0) / 1000.0));
		}
	}

	FJsonDomBuilder::FArray CalleeArr;
	if (bShowCallees)
	{
		struct FCalleeStats
		{
			uint32 ChildId = 0;
			uint64 Count = 0;
			double TotalInclusiveMs = 0.0;
		};
		TMap<uint32, FCalleeStats> CalleeMap;

		for (const TPair<uint32, TArray<FScopeEvent>>& Pair : AllScopeEvents)
		{
			uint32 ChildTimerId = Pair.Key;
			for (const FScopeEvent& Ev : Pair.Value)
			{
				// A root scope's ParentTimerId 0 names no parent, also when the target is timer 0.
				if (Ev.Depth > 0 && Ev.ParentTimerId == TargetTimerId)
				{
					FCalleeStats& Stats = CalleeMap.FindOrAdd(ChildTimerId);
					Stats.ChildId = ChildTimerId;
					Stats.Count++;
					double Ms = Ev.Duration * 1000.0;
					if (FMath::IsFinite(Ms) && Ms >= 0.0)
					{
						Stats.TotalInclusiveMs += Ms;
					}
				}
			}
		}

		TArray<FCalleeStats> CalleeList;
		CalleeMap.GenerateValueArray(CalleeList);
		CalleeList.Sort([](const FCalleeStats& A, const FCalleeStats& B)
		{
			return A.TotalInclusiveMs > B.TotalInclusiveMs;
		});
		if (TopN > 0 && CalleeList.Num() > TopN)
		{
			CalleeList.SetNum(TopN);
		}

		for (const FCalleeStats& Callee : CalleeList)
		{
			const FTimerInfo* Info = TimerInfoMap.Find(Callee.ChildId);
			FString ChildName = Info ? Info->Name : FString::Printf(TEXT("Timer_%u"), Callee.ChildId);
			double Avg = (Callee.Count > 0) ? (Callee.TotalInclusiveMs / Callee.Count) : 0.0;

			CalleeArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), ChildName)
				.Set(TEXT("timer_id"), static_cast<double>(Callee.ChildId))
				.Set(TEXT("count"), static_cast<double>(Callee.Count))
				.Set(TEXT("total_inclusive_ms"), FMath::RoundToDouble(Callee.TotalInclusiveMs * 100.0) / 100.0)
				.Set(TEXT("avg_inclusive_ms"),   FMath::RoundToDouble(Avg                    * 1000.0) / 1000.0));
		}
	}

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("timer"), ResolvedName)
		.Set(TEXT("timer_id"), static_cast<double>(TargetTimerId))
		.Set(TEXT("direction"), Direction)
		.Set(TEXT("top_n"), TopN);
	if (Candidates.Num() > 1)
	{
		FJsonDomBuilder::FArray CandidateArr;
		for (int32 Index = 0; Index < Candidates.Num() && (TopN <= 0 || Index < TopN); ++Index)
		{
			const FCandidate& Candidate = Candidates[Index];
			CandidateArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("timer_id"), static_cast<double>(Candidate.TimerId))
				.Set(TEXT("name"), NameOf(Candidate.TimerId))
				.Set(TEXT("count"), static_cast<double>(Candidate.Count))
				.Set(TEXT("total_inclusive_ms"), FMath::RoundToDouble(Candidate.TotalInclusiveMs * 100.0) / 100.0));
		}
		Json.Set(TEXT("candidate_count"), Candidates.Num())
			.Set(TEXT("candidates"), CandidateArr);
	}
	return Json
		.Set(TEXT("callers"), CallerArr)
		.Set(TEXT("callees"), CalleeArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

/**
 * The error for a frame range the trace does not have, or empty when [StartFrame, EndFrame] lies within the frames
 * of the type, or when the type has no frames at all (the caller's no-frame-data error then applies).
 */
static FString FrameRangeError(const FInsightsTraceSession& Session, uint8 FrameTypeId, int32 StartFrame, int32 EndFrame)
{
	const int32 FrameCount = Session.GetFrameCount(FrameTypeId);
	if (FrameCount <= 0)
	{
		return FString();
	}
	if (StartFrame < 0 || EndFrame < StartFrame)
	{
		return FString::Printf(TEXT("Invalid frame range %d to %d: the start must be 0 or greater and not exceed the end."), StartFrame, EndFrame);
	}
	if (EndFrame >= FrameCount)
	{
		// The label follows the id, which selected the frames that were counted, not the argument's spelling.
		return FString::Printf(TEXT("Frame %d is out of range: this trace has %d %s frames, 0 to %d."),
			EndFrame, FrameCount, FrameTypeId == 1 ? TEXT("render") : TEXT("game"), FrameCount - 1);
	}
	return FString();
}

FString TraceFrameDetails(
	const FInsightsTraceSession& Session,
	int32 FrameIndex, int32 StartFrame, int32 EndFrame,
	const FString& FrameType, const FString& Thread, int32 TopN,
	bool bHasFrameIndex, bool bHasRange,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	uint8 FrameTypeId = (FrameType == TEXT("render")) ? 1 : 0;

	int32 EffectiveStartFrame, EffectiveEndFrame;
	if (bHasFrameIndex)
	{
		EffectiveStartFrame = FrameIndex;
		EffectiveEndFrame = FrameIndex;
	}
	else if (bHasRange)
	{
		EffectiveStartFrame = StartFrame;
		EffectiveEndFrame = EndFrame;
	}
	else
	{
		EffectiveStartFrame = 0;
		EffectiveEndFrame = 0;
	}

	// Never clamped: a frame the trace does not have is an error that names the valid range, since the response
	// echoes the frames and a silently moved window would describe other frames than the ones asked for.
	const FString RangeError = FrameRangeError(Session, FrameTypeId, EffectiveStartFrame, EffectiveEndFrame);
	if (!RangeError.IsEmpty())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), RangeError).ToString<TCondensedJsonPrintPolicy>();
	}

	double WindowStartTime = 0.0, WindowEndTime = 0.0;
	if (!Session.GetFrameTimeWindow(FrameTypeId, EffectiveStartFrame, EffectiveEndFrame, WindowStartTime, WindowEndTime))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No frame data available for the specified frame type.")).ToString<TCondensedJsonPrintPolicy>();
	}

	FThreadSelection Threads;
	FString ThreadError;
	if (!Session.SelectThreads(Thread, FrameTypeId, Threads, ThreadError))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), ThreadError).ToString<TCondensedJsonPrintPolicy>();
	}

	double WindowDurationMs = (WindowEndTime - WindowStartTime) * 1000.0;
	TArray<FTimerAggregation> Timers = Session.GetTimerAggregationsInWindow(WindowStartTime, WindowEndTime, TopN, Threads.GetFilter());

	return FJsonDomBuilder::FObject()
		.Set(TEXT("frame_type"), FrameType.IsEmpty() ? FString(TEXT("game")) : FrameType)
		.Set(TEXT("thread"), Threads.Name)
		.Set(TEXT("start_frame"), EffectiveStartFrame)
		.Set(TEXT("end_frame"), EffectiveEndFrame)
		.Set(TEXT("window_duration_ms"), FMath::RoundToDouble(WindowDurationMs * 100.0) / 100.0)
		.Set(TEXT("timers"), MakeTimerArray(Timers))
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceHitchAnalysis(
	const FInsightsTraceSession& Session,
	double HitchThresholdMs,
	const FString& FrameType,
	const FString& Thread,
	int32 TopN,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	uint8 FrameTypeId = (FrameType == TEXT("render")) ? 1 : 0;
	const TArray<double>* StartTimes = Session.GetFrameData().FrameStartTimes.Find(FrameTypeId);
	if (!StartTimes || StartTimes->Num() < 2)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No frame data available for the specified frame type.")).ToString<TCondensedJsonPrintPolicy>();
	}
	FThreadSelection Threads;
	FString ThreadError;
	if (!Session.SelectThreads(Thread, FrameTypeId, Threads, ThreadError))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), ThreadError).ToString<TCondensedJsonPrintPolicy>();
	}
	const TSet<uint32>* ThreadFilter = Threads.GetFilter();

	struct FHitchFrame
	{
		int32 Index = 0;
		double DurationMs = 0.0;
		double Start = 0.0;
		double End = 0.0;
	};
	TArray<FHitchFrame> Hitches;
	int32 WorstFrameIndex = INDEX_NONE;
	double WorstMs = 0.0;

	for (int32 i = 1; i < StartTimes->Num(); ++i)
	{
		double DeltaMs = ((*StartTimes)[i] - (*StartTimes)[i - 1]) * 1000.0;
		if (DeltaMs > HitchThresholdMs)
		{
			FHitchFrame Hitch;
			Hitch.Index = i - 1;
			Hitch.DurationMs = DeltaMs;
			Hitch.Start = (*StartTimes)[i - 1];
			Hitch.End = (*StartTimes)[i];
			Hitches.Add(Hitch);
			if (DeltaMs > WorstMs)
			{
				WorstMs = DeltaMs;
				WorstFrameIndex = i - 1;
			}
		}
	}

	int32 TotalFrames = StartTimes->Num() - 1;
	double HitchPct = (TotalFrames > 0) ? (100.0 * Hitches.Num() / TotalFrames) : 0.0;

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("hitch_threshold_ms"), HitchThresholdMs)
		.Set(TEXT("frame_type"), FrameType.IsEmpty() ? FString(TEXT("game")) : FrameType)
		.Set(TEXT("thread"), Threads.Name)
		.Set(TEXT("total_frames"), TotalFrames)
		.Set(TEXT("hitch_count"), Hitches.Num())
		.Set(TEXT("hitch_pct"), FMath::RoundToDouble(HitchPct * 100.0) / 100.0);

	if (Hitches.Num() == 0)
	{
		Json.Set(TEXT("worst_frame"), nullptr)
			.Set(TEXT("top_timers"), FJsonDomBuilder::FArray())
			.Set(TEXT("worst_frame_top_timers"), FJsonDomBuilder::FArray());
		return Json.ToString<TCondensedJsonPrintPolicy>();
	}

	// Hitches were built from chronologically-ordered frame start times, so
	// `Hitches` is already sorted by `Start` and the windows are non-overlapping
	// (each Hitch.End is the next frame's start time, which is <= the next hitch's
	// Start). That lets us binary-search per event instead of linear-scanning
	// every hitch -- collapses the inner factor from O(|hitches|) to O(log|hitches|).
	const TMap<uint32, TArray<FScopeEvent>>& AllScopeEvents = Session.GetScopeEvents();
	const TMap<uint32, FTimerInfo>& TimerInfoMap = Session.GetTimerInfoMap();
	TMap<uint32, TArray<FScopeEvent>> HitchEvents;

	for (const TPair<uint32, TArray<FScopeEvent>>& TimerPair : AllScopeEvents)
	{
		uint32 TimerId = TimerPair.Key;
		for (const FScopeEvent& Ev : TimerPair.Value)
		{
			if (ThreadFilter && !ThreadFilter->Contains(Ev.ThreadId))
			{
				continue;
			}
			const int32 Upper = Algo::UpperBound(Hitches, Ev.StartTime,
				[](double EventStart, const FHitchFrame& Hitch) { return EventStart < Hitch.Start; });
			if (Upper == 0)
			{
				continue;
			}
			const FHitchFrame& Candidate = Hitches[Upper - 1];
			if (Ev.StartTime >= Candidate.Start && Ev.StartTime < Candidate.End)
			{
				HitchEvents.FindOrAdd(TimerId).Add(Ev);
			}
		}
	}

	TArray<FTimerAggregation> HitchTimers;
	for (const TPair<uint32, TArray<FScopeEvent>>& Pair : HitchEvents)
	{
		const FTimerInfo* Info = TimerInfoMap.Find(Pair.Key);
		FString Name = Info ? Info->Name : FString::Printf(TEXT("Timer_%u"), Pair.Key);
		HitchTimers.Add(TraceAnalysisCore::AggregateTimer(Pair.Key, Name, Pair.Value));
	}

	HitchTimers.Sort([](const FTimerAggregation& A, const FTimerAggregation& B)
	{
		return A.TotalInclusiveTime > B.TotalInclusiveTime;
	});
	if (TopN > 0 && HitchTimers.Num() > TopN)
	{
		HitchTimers.SetNum(TopN);
	}

	double WorstStart = (*StartTimes)[WorstFrameIndex];
	double WorstEnd = (*StartTimes)[WorstFrameIndex + 1];
	TArray<FTimerAggregation> WorstTimers = Session.GetTimerAggregationsInWindow(WorstStart, WorstEnd, 10, ThreadFilter);

	return Json
		.Set(TEXT("worst_frame"), FJsonDomBuilder::FObject()
			.Set(TEXT("index"), WorstFrameIndex)
			.Set(TEXT("duration_ms"), FMath::RoundToDouble(WorstMs * 100.0) / 100.0))
		.Set(TEXT("top_timers"), MakeTimerArray(HitchTimers))
		.Set(TEXT("worst_frame_top_timers"), MakeTimerArray(WorstTimers))
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceCompareFrames(
	const FInsightsTraceSession& SessionA, const FString& SessionIdA,
	const FInsightsTraceSession& SessionB, const FString& SessionIdB,
	int32 RangeAStart, int32 RangeAEnd,
	int32 RangeBStart, int32 RangeBEnd,
	const FString& FrameType, const FString& Thread, int32 TopN,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!SessionA.IsLoaded() || !SessionB.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	const bool bCrossSession = &SessionA != &SessionB;

	uint8 FrameTypeId = (FrameType == TEXT("render")) ? 1 : 0;
	// As TraceFrameDetails: a range past a trace's frames is an error, never a clamped window, since the response
	// echoes the ranges and counts their frames.
	const FString RangeAError = FrameRangeError(SessionA, FrameTypeId, RangeAStart, RangeAEnd);
	if (!RangeAError.IsEmpty())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Range A: ") + RangeAError).ToString<TCondensedJsonPrintPolicy>();
	}
	const FString RangeBError = FrameRangeError(SessionB, FrameTypeId, RangeBStart, RangeBEnd);
	if (!RangeBError.IsEmpty())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Range B: ") + RangeBError).ToString<TCondensedJsonPrintPolicy>();
	}
	double WindowAStart = 0.0;
	double WindowAEnd = 0.0;
	double WindowBStart = 0.0;
	double WindowBEnd = 0.0;
	if (!SessionA.GetFrameTimeWindow(FrameTypeId, RangeAStart, RangeAEnd, WindowAStart, WindowAEnd))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Range A: no frame data available.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!SessionB.GetFrameTimeWindow(FrameTypeId, RangeBStart, RangeBEnd, WindowBStart, WindowBEnd))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Range B: no frame data available.")).ToString<TCondensedJsonPrintPolicy>();
	}

	// Each trace selects its own threads by the name: their ids are per trace.
	FThreadSelection ThreadsA;
	FThreadSelection ThreadsB;
	FString ThreadError;
	if (!SessionA.SelectThreads(Thread, FrameTypeId, ThreadsA, ThreadError))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), (bCrossSession ? TEXT("Range A: ") : TEXT("")) + ThreadError).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!SessionB.SelectThreads(Thread, FrameTypeId, ThreadsB, ThreadError))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Range B: ") + ThreadError).ToString<TCondensedJsonPrintPolicy>();
	}

	TArray<FTimerAggregation> AggsA = SessionA.GetTimerAggregationsInWindow(WindowAStart, WindowAEnd, 0, ThreadsA.GetFilter());
	TArray<FTimerAggregation> AggsB = SessionB.GetTimerAggregationsInWindow(WindowBStart, WindowBEnd, 0, ThreadsB.GetFilter());

	// Within one trace timers match by id; across traces by name, since ids are per trace. A timer without
	// metadata has no name to match by: across traces its key names its trace too, so it never meets the
	// other trace's unnamed timers. The timers of one name (possible across traces) add up.
	const TMap<uint32, FTimerInfo>& TimerInfoMapA = SessionA.GetTimerInfoMap();
	const TMap<uint32, FTimerInfo>& TimerInfoMapB = SessionB.GetTimerInfoMap();
	auto NameOf = [](const TMap<uint32, FTimerInfo>& Infos, uint32 Id) -> FString
	{
		const FTimerInfo* Info = Infos.Find(Id);
		return Info ? Info->Name : FString::Printf(TEXT("Timer_%u"), Id);
	};
	auto KeyOf = [bCrossSession](const TMap<uint32, FTimerInfo>& Infos, uint32 Id, const FString& SessionId) -> FString
	{
		if (!bCrossSession)
		{
			return FString::Printf(TEXT("%u"), Id);
		}
		const FTimerInfo* Info = Infos.Find(Id);
		return Info ? Info->Name : FString::Printf(TEXT("Timer_%u (%s)"), Id, *SessionId);
	};

	// One side of a comparison: the inclusive time and the event count of the timers behind one key.
	struct FSide
	{
		double Total = 0.0;
		uint64 Count = 0;
	};
	TMap<FString, FSide> MapA;
	TMap<FString, FSide> MapB;
	for (const FTimerAggregation& A : AggsA)
	{
		FSide& Side = MapA.FindOrAdd(KeyOf(TimerInfoMapA, A.TimerId, SessionIdA));
		Side.Total += A.TotalInclusiveTime;
		Side.Count += A.Count;
	}
	for (const FTimerAggregation& B : AggsB)
	{
		FSide& Side = MapB.FindOrAdd(KeyOf(TimerInfoMapB, B.TimerId, SessionIdB));
		Side.Total += B.TotalInclusiveTime;
		Side.Count += B.Count;
	}

	TSet<FString> AllKeys;
	for (const TPair<FString, FSide>& A : MapA)
	{
		AllKeys.Add(A.Key);
	}
	for (const TPair<FString, FSide>& B : MapB)
	{
		AllKeys.Add(B.Key);
	}

	struct FEntry
	{
		FString Key;
		FString Name;
		double TotalA = 0.0;
		double TotalB = 0.0;
		double Delta = 0.0;
		double AvgA = 0.0;
		double AvgB = 0.0;
	};

	TArray<FEntry> Entries;

	for (const FString& Key : AllKeys)
	{
		FEntry Entry;
		Entry.Key = Key;
		Entry.Name = bCrossSession
			? Key
			: NameOf(TimerInfoMapA, static_cast<uint32>(FCString::Strtoui64(*Key, nullptr, 10)));

		if (const FSide* FoundA = MapA.Find(Key))
		{
			Entry.TotalA = FoundA->Total;
			Entry.AvgA = FoundA->Count > 0 ? FoundA->Total / static_cast<double>(FoundA->Count) : 0.0;
		}
		if (const FSide* FoundB = MapB.Find(Key))
		{
			Entry.TotalB = FoundB->Total;
			Entry.AvgB = FoundB->Count > 0 ? FoundB->Total / static_cast<double>(FoundB->Count) : 0.0;
		}
		Entry.Delta = Entry.TotalB - Entry.TotalA;
		Entries.Add(MoveTemp(Entry));
	}

	Entries.Sort([](const FEntry& A, const FEntry& B)
	{
		return FMath::Abs(A.Delta) > FMath::Abs(B.Delta);
	});
	if (TopN > 0 && Entries.Num() > TopN)
	{
		Entries.SetNum(TopN);
	}

	FJsonDomBuilder::FArray TimerArr;
	for (const FEntry& Entry : Entries)
	{
		FJsonDomBuilder::FObject Row;
		Row.Set(TEXT("name"), Entry.Name);
		if (!bCrossSession)
		{
			// Within one trace the key is the timer id, which tells apart the timers that share a name.
			Row.Set(TEXT("timer_id"), static_cast<double>(FCString::Strtoui64(*Entry.Key, nullptr, 10)));
		}
		TimerArr.Add(Row
			.Set(TEXT("total_a_ms"), FMath::RoundToDouble(Entry.TotalA * 100.0) / 100.0)
			.Set(TEXT("total_b_ms"), FMath::RoundToDouble(Entry.TotalB * 100.0) / 100.0)
			.Set(TEXT("delta_ms"),   FMath::RoundToDouble(Entry.Delta  * 100.0) / 100.0)
			.Set(TEXT("avg_a_ms"),   FMath::RoundToDouble(Entry.AvgA   * 1000.0) / 1000.0)
			.Set(TEXT("avg_b_ms"),   FMath::RoundToDouble(Entry.AvgB   * 1000.0) / 1000.0));
	}

	double WindowADurationMs = (WindowAEnd - WindowAStart) * 1000.0;
	double WindowBDurationMs = (WindowBEnd - WindowBStart) * 1000.0;

	FJsonDomBuilder::FObject Result;
	if (bCrossSession)
	{
		Result.Set(TEXT("session_id_a"), SessionIdA).Set(TEXT("session_id_b"), SessionIdB);
	}
	Result.Set(TEXT("frame_type"), FrameType.IsEmpty() ? FString(TEXT("game")) : FrameType)
		.Set(TEXT("thread"), ThreadsA.Name);
	if (!ThreadsB.Name.Equals(ThreadsA.Name, ESearchCase::CaseSensitive))
	{
		Result.Set(TEXT("thread_b"), ThreadsB.Name);
	}
	return Result
		.Set(TEXT("range_a"), FJsonDomBuilder::FObject()
			.Set(TEXT("start"), RangeAStart)
			.Set(TEXT("end"), RangeAEnd)
			.Set(TEXT("frame_count"), RangeAEnd - RangeAStart + 1)
			.Set(TEXT("duration_ms"), FMath::RoundToDouble(WindowADurationMs * 100.0) / 100.0))
		.Set(TEXT("range_b"), FJsonDomBuilder::FObject()
			.Set(TEXT("start"), RangeBStart)
			.Set(TEXT("end"), RangeBEnd)
			.Set(TEXT("frame_count"), RangeBEnd - RangeBStart + 1)
			.Set(TEXT("duration_ms"), FMath::RoundToDouble(WindowBDurationMs * 100.0) / 100.0))
		.Set(TEXT("timers"), TimerArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceCounterValues(
	const FInsightsTraceSession& Session,
	const FString& CounterName,
	int32 MaxSamples,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	const TMap<uint32, FCounterInfo>& CounterInfoMap = Session.GetCounterInfoMap();
	const TMap<uint32, TArray<FCounterSample>>& CounterSamplesMap = Session.GetCounterSamples();

	const int32 CountersWithSamples = CountCountersWithSamples(Session);

	if (CountersWithSamples == 0)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(
				TEXT("This trace recorded no counter data: %d counters are declared but none carry samples. ")
				TEXT("Counter values need the stats or counters trace channel, which a UEFN timing capture does not enable. ")
				TEXT("Retrying with other counter names will fail the same way."),
				CounterInfoMap.Num()))
			.Set(TEXT("declared_counters"), CounterInfoMap.Num())
			.Set(TEXT("counters_with_samples"), 0)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	uint32 FoundId = 0;
	FString FoundName;
	bool bFound = false;
	// The first match without samples, answered when no match has samples. 0 is a counter id like any other, so a flag
	// tells whether there is one.
	bool bHasFallback = false;
	uint32 FallbackId = 0;
	FString FallbackName;

	for (const TPair<uint32, FCounterInfo>& Pair : CounterInfoMap)
	{
		if (Pair.Value.Name.Contains(CounterName))
		{
			const TArray<FCounterSample>* Samples = CounterSamplesMap.Find(Pair.Key);
			if (Samples && Samples->Num() > 0)
			{
				FoundId = Pair.Key;
				FoundName = Pair.Value.Name;
				bFound = true;
				break;
			}
			else if (!bHasFallback)
			{
				bHasFallback = true;
				FallbackId = Pair.Key;
				FallbackName = Pair.Value.Name;
			}
		}
	}

	if (!bFound && bHasFallback)
	{
		FoundId = FallbackId;
		FoundName = FallbackName;
		bFound = true;
	}

	if (!bFound)
	{
		// Error JSON carries a sample of available counter names so the caller
		// can correct its query without a separate listing call.
		FJsonDomBuilder::FArray Names;
		int32 Count = 0;
		for (const TPair<uint32, FCounterInfo>& Pair : CounterInfoMap)
		{
			if (Count++ >= 30)
			{
				break;
			}
			Names.Add(Pair.Value.Name);
		}

		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("Counter not found: \"%s\""), *CounterName))
			.Set(TEXT("available_count"), CounterInfoMap.Num())
			.Set(TEXT("sample_names"), Names)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const TArray<FCounterSample>* Samples = CounterSamplesMap.Find(FoundId);
	if (!Samples || Samples->Num() == 0)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(
				TEXT("Counter \"%s\", matched by substring on \"%s\", has no samples. %d of %d counters in this trace do carry samples, so refine the query rather than assuming the metric was not recorded."),
				*FoundName, *CounterName, CountersWithSamples, CounterInfoMap.Num()))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const FCounterInfo& Info = CounterInfoMap.FindChecked(FoundId);

	TArray<double> Times;
	TArray<double> Values;
	TraceAnalysisCore::LTTBDownsample(*Samples, MaxSamples, Times, Values);

	FJsonDomBuilder::FArray TimeArr;
	FJsonDomBuilder::FArray ValueArr;
	for (int32 i = 0; i < Times.Num(); ++i)
	{
		TimeArr.Add(Times[i]);
		ValueArr.Add(Values[i]);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("name"), FoundName)
		.Set(TEXT("group"), Info.Group)
		.Set(TEXT("is_float"), Info.bIsFloat)
		.Set(TEXT("total_samples"), Samples->Num())
		.Set(TEXT("returned_samples"), Times.Num())
		.Set(TEXT("times"), TimeArr)
		.Set(TEXT("values"), ValueArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceRegions(
	const FInsightsTraceSession& Session,
	double StartTime,
	double EndTime,
	const FString& NameFilter,
	int32 TopN,
	const FString& SortBy,
	bool bGroupByName,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	const TArray<FRegionRecord>& AllRegions = Session.GetRegions();
	const bool bByDuration = SortBy == TEXT("duration");

	TArray<const FRegionRecord*> Matched;
	for (const FRegionRecord& Region : AllRegions)
	{
		if (!NameFilter.IsEmpty() && !Region.Name.Contains(NameFilter))
		{
			continue;
		}

		// An unterminated region (EndTime -1.0) runs to the end of the trace, so it must never
		// fail the ends-before-window-start test. Do not substitute duration_seconds here: it is
		// frame-derived, undershoots the true end, and drops open regions from tail windows.
		const bool bOpen = Region.EndTime < 0.0;
		if (!bOpen && StartTime >= 0.0 && Region.EndTime < StartTime)
		{
			continue;
		}
		if (EndTime >= 0.0 && Region.BeginTime > EndTime)
		{
			continue;
		}
		Matched.Add(&Region);
	}

	FJsonDomBuilder::FObject Result;
	Result.Set(TEXT("start_time"), StartTime)
		.Set(TEXT("end_time"), EndTime)
		.Set(TEXT("name_filter"), NameFilter)
		.Set(TEXT("sort_by"), bByDuration ? TEXT("duration") : TEXT("begin_time"))
		.Set(TEXT("group_by_name"), bGroupByName)
		.Set(TEXT("total_regions"), AllRegions.Num())
		.Set(TEXT("matched"), Matched.Num());

	if (bGroupByName)
	{
		// One row per name: a trace with thousands of <SlowTask> regions becomes one line.
		struct FGroup
		{
			FString Name;
			int32 Count = 0;
			int32 Unterminated = 0;
			double TotalSeconds = 0.0;
			double MaxSeconds = 0.0;
			double FirstBegin = std::numeric_limits<double>::max();
		};
		TArray<FGroup> Groups;
		TMap<FString, int32> GroupIndex;
		for (const FRegionRecord* Region : Matched)
		{
			int32* Index = GroupIndex.Find(Region->Name);
			if (Index == nullptr)
			{
				Index = &GroupIndex.Add(Region->Name, Groups.Num());
				Groups.AddDefaulted_GetRef().Name = Region->Name;
			}
			FGroup& Group = Groups[*Index];
			++Group.Count;
			if (Region->EndTime < 0.0)
			{
				++Group.Unterminated;
			}
			else
			{
				const double Seconds = Region->EndTime - Region->BeginTime;
				Group.TotalSeconds += Seconds;
				Group.MaxSeconds = FMath::Max(Group.MaxSeconds, Seconds);
			}
			Group.FirstBegin = FMath::Min(Group.FirstBegin, Region->BeginTime);
		}
		Groups.StableSort([bByDuration](const FGroup& A, const FGroup& B)
		{
			return bByDuration ? A.TotalSeconds > B.TotalSeconds : A.FirstBegin < B.FirstBegin;
		});
		if (TopN > 0 && Groups.Num() > TopN)
		{
			Groups.SetNum(TopN);
		}
		FJsonDomBuilder::FArray GroupArr;
		for (const FGroup& Group : Groups)
		{
			GroupArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), Group.Name)
				.Set(TEXT("count"), Group.Count)
				.Set(TEXT("unterminated"), Group.Unterminated)
				.Set(TEXT("total_s"), Group.TotalSeconds)
				.Set(TEXT("max_s"), Group.MaxSeconds)
				.Set(TEXT("first_begin_s"), Group.FirstBegin));
		}
		return Result
			.Set(TEXT("returned"), Groups.Num())
			.Set(TEXT("groups"), GroupArr)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	// By begin time, or by duration with the unterminated regions (of unknown duration) last. The predicate takes the
	// records: TArray::StableSort dereferences pointer elements for it (TDereferenceWrapper).
	Matched.StableSort([bByDuration](const FRegionRecord& A, const FRegionRecord& B)
	{
		if (!bByDuration)
		{
			return A.BeginTime < B.BeginTime;
		}
		const bool bOpenA = A.EndTime < 0.0;
		const bool bOpenB = B.EndTime < 0.0;
		if (bOpenA != bOpenB)
		{
			return !bOpenA;
		}
		return (A.EndTime - A.BeginTime) > (B.EndTime - B.BeginTime);
	});
	if (TopN > 0 && Matched.Num() > TopN)
	{
		Matched.SetNum(TopN);
	}

	FJsonDomBuilder::FArray RegionArr;
	for (const FRegionRecord* Region : Matched)
	{
		// duration_s carries the -1.0 sentinel for an open region -- never a computed value,
		// since the end is genuinely unknown.
		const bool bOpen = Region->EndTime < 0.0;
		RegionArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Region->Name)
			.Set(TEXT("begin_s"), Region->BeginTime)
			.Set(TEXT("end_s"), Region->EndTime)
			.Set(TEXT("duration_s"), bOpen ? -1.0 : (Region->EndTime - Region->BeginTime)));
	}

	return Result
		.Set(TEXT("returned"), Matched.Num())
		.Set(TEXT("regions"), RegionArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceCsvFrames(
	const FInsightsTraceSession& Session,
	double StartTime,
	double EndTime,
	int32 MaxSamples,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsCsvFramesModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without CSV frame analysis. Call trace_open again with include_csv_frames=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasCsvFrameData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no CSV frame-number data. The 'Frame' timer carries no CSV frame breadcrumb (requires a capture taken with the cpu channel while the CSV profiler is running).")).ToString<TCondensedJsonPrintPolicy>();
	}

	// Window filter: pairs whose time falls INSIDE [StartTime, EndTime]; a negative bound is
	// unbounded. A point sequence has no extent, so there are no overlap semantics here
	// (contrast trace_regions). Reuses FCounterSample so the LTTB cap below is literally the
	// trace_counter_values convention; csv_frame promotes int64 -> double exactly like counter
	// values do (SessionRecords.h).
	const TArray<TPair<double, int64>>& Pairs = Session.GetCsvFrameNumbers();
	TArray<FCounterSample> Windowed;
	Windowed.Reserve(Pairs.Num());
	for (const TPair<double, int64>& Pair : Pairs)
	{
		if (StartTime >= 0.0 && Pair.Key < StartTime)
		{
			continue;
		}
		if (EndTime >= 0.0 && Pair.Key > EndTime)
		{
			continue;
		}
		Windowed.Add({ Pair.Key, static_cast<double>(Pair.Value) });
	}

	TArray<double> Times;
	TArray<double> Values;
	TraceAnalysisCore::LTTBDownsample(Windowed, MaxSamples, Times, Values);

	FJsonDomBuilder::FArray TimeArr;
	FJsonDomBuilder::FArray FrameArr;
	for (int32 i = 0; i < Times.Num(); ++i)
	{
		TimeArr.Add(Times[i]);
		FrameArr.Add(Values[i]);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("start_time"), StartTime)
		.Set(TEXT("end_time"), EndTime)
		.Set(TEXT("total_samples"), Windowed.Num())
		.Set(TEXT("returned_samples"), Times.Num())
		.Set(TEXT("times"), TimeArr)
		.Set(TEXT("csv_frames"), FrameArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

namespace
{
	const TCHAR* const NoGpuDataError = TEXT("This trace contains no GPU data. Recapture with the gpu trace channel (-trace=gpu, or -trace=default which includes it). If the trace is from an older engine version, its GPU data may be in the old GPU profiler format.");
	const TCHAR* const NoGpuWorkError = TEXT("This trace has GPU queues but no GpuWork events, so GPU frame time is not available. The platform RHI may not send GPU work events.");
	const TCHAR* const DefaultBudgetWarning = TEXT("budget_ms not given: the default 33.3 ms is used.");
	const TCHAR* const DrawEventsWarning = TEXT("Draw events are on: GPU times can be inflated.");

	// The not-loaded / not-enabled preconditions shared by the GPU tools. With bNeedsGpuData, a trace with no GPU
	// queue is an error too. With bNeedsGpuWork, a trace with no GPU queue and a trace with queues but no GpuWork
	// events are errors; for queues without any GPU scope or with no interval kept, the error says so, with the load
	// warnings for dropped events (MakeNoGpuTimesWarnings, joined), and names -nullrhi when it applies.
	bool CheckGpuSession(const FInsightsTraceSession& Session, bool bNeedsGpuData, bool bNeedsGpuWork, FString& OutErrorJson)
	{
		const TCHAR* Error = nullptr;
		FString NoGpuTimes; // owns the text Error points to
		if (!Session.IsLoaded())
		{
			Error = TEXT("No trace loaded. Use trace_open first.");
		}
		else if (!Session.IsGpuModeEnabled())
		{
			Error = TEXT("Trace was opened without GPU analysis. Call trace_open again with include_gpu=true.");
		}
		else if ((bNeedsGpuData || bNeedsGpuWork) && Session.GetGpuData().Queues.IsEmpty())
		{
			Error = NoGpuDataError;
		}
		else if (bNeedsGpuWork && !Session.GetGpuData().HasGpuWork())
		{
			NoGpuTimes = FString::Join(MakeNoGpuTimesWarnings(Session), TEXT(" "));
			Error = NoGpuTimes.IsEmpty() ? NoGpuWorkError : *NoGpuTimes;
		}
		if (Error != nullptr)
		{
			OutErrorJson = FJsonDomBuilder::FObject().Set(TEXT("error"), Error).ToString<TCondensedJsonPrintPolicy>();
			return false;
		}
		return true;
	}

	// Rounds to 2 decimals.
	double Round2(double Value)
	{
		return FMath::RoundToDouble(Value * 100.0) / 100.0;
	}

	// Rounds to 3 decimals.
	double Round3(double Value)
	{
		return FMath::RoundToDouble(Value * 1000.0) / 1000.0;
	}

	// One queue's values over a time window, not rounded: idle and the percentages come from the unrounded values.
	struct FGpuQueueValues
	{
		FGpuQueueWindowStats Stats;
		double BusyMs = 0.0;
		double WaitMs = 0.0;
		double IdleMs = 0.0;
		double BusyPct = 0.0;
		double WaitPct = 0.0;
		double IdlePct = 0.0;
		double AvgBusyMsPerFrame = 0.0;
	};

	struct FGpuQueueWindowValues
	{
		double RangeStart = 0.0;
		double RangeEnd = 0.0;
		double RangeMs = 0.0;
		TArray<FGpuQueueValues> Queues; // one entry per FGpuData::Queues entry, in the same order
	};

	// The window decides which intervals count: the ones that start in [StartTime, EndTime). An omitted (negative)
	// start is the start of the GPU data. An omitted end sets no limit, so an interval that starts at the end of the GPU
	// data still counts. The range is the part of the window inside the GPU data, from the first interval start to the
	// last interval end, so time before or after them is not idle. It is 0 to 0 when the window is outside the GPU data,
	// and with no interval.
	FGpuQueueWindowValues ComputeGpuQueueValues(const FGpuData& GpuData, double StartTime, double EndTime)
	{
		double DataStart = 0.0;
		double DataEnd = 0.0;
		GpuData.GetTimeSpan(DataStart, DataEnd);
		const double WindowStart = StartTime >= 0.0 ? StartTime : DataStart;
		const double WindowEnd = EndTime >= 0.0 ? EndTime : std::numeric_limits<double>::max();

		FGpuQueueWindowValues Result;
		Result.RangeStart = FMath::Max(WindowStart, DataStart);
		Result.RangeEnd = FMath::Min(WindowEnd, DataEnd);
		if (Result.RangeStart > Result.RangeEnd)
		{
			Result.RangeStart = Result.RangeEnd = 0.0;
		}
		Result.RangeMs = (Result.RangeEnd - Result.RangeStart) * 1000.0;
		const double PctPerMs = Result.RangeMs > 0.0 ? 100.0 / Result.RangeMs : 0.0;

		for (const FGpuQueueWindowStats& Stats : GpuData.ComputeQueueWindowStats(WindowStart, WindowEnd))
		{
			FGpuQueueValues& Values = Result.Queues.AddDefaulted_GetRef();
			Values.Stats = Stats;
			Values.BusyMs = Stats.BusySeconds * 1000.0;
			Values.WaitMs = Stats.WaitSeconds * 1000.0;
			// An interval that starts in the window counts whole, so busy + wait can pass the range: idle is then 0.
			Values.IdleMs = FMath::Max(0.0, Result.RangeMs - Values.BusyMs - Values.WaitMs);
			Values.BusyPct = Values.BusyMs * PctPerMs;
			Values.WaitPct = Values.WaitMs * PctPerMs;
			Values.IdlePct = Values.IdleMs * PctPerMs;
			Values.AvgBusyMsPerFrame = Stats.NumFramesWithWork > 0 ? Values.BusyMs / Stats.NumFramesWithWork : 0.0;
		}
		return Result;
	}

	// min, avg and p50 of sorted values that are not empty; with bFull also p95, p99 and max.
	FJsonDomBuilder::FObject MakeDistribution(const TArray<double>& SortedValues, bool bFull)
	{
		double Sum = 0.0;
		for (double Value : SortedValues)
		{
			Sum += Value;
		}
		FJsonDomBuilder::FObject Distribution;
		Distribution.Set(TEXT("min"), Round2(SortedValues[0]))
			.Set(TEXT("avg"), Round2(Sum / SortedValues.Num()))
			.Set(TEXT("p50"), Round2(TraceAnalysisCore::ComputePercentile(SortedValues, 50.0)));
		if (bFull)
		{
			Distribution.Set(TEXT("p95"), Round2(TraceAnalysisCore::ComputePercentile(SortedValues, 95.0)))
				.Set(TEXT("p99"), Round2(TraceAnalysisCore::ComputePercentile(SortedValues, 99.0)))
				.Set(TEXT("max"), Round2(SortedValues.Last()));
		}
		return Distribution;
	}

	// The budget keys of the GPU frame tools, in their order.
	void SetBudgetValues(FJsonDomBuilder::FObject& Json, const FGpuFrameSummary& Summary, double BudgetMs, bool bBudgetGiven)
	{
		const double PctPerFrame = Summary.NumFrames > 0 ? 100.0 / Summary.NumFrames : 0.0;
		Json.Set(TEXT("budget_ms"), BudgetMs)
			.Set(TEXT("budget_source"), bBudgetGiven ? TEXT("argument") : TEXT("default"))
			.Set(TEXT("over_budget_count"), Summary.OverBudgetCount)
			.Set(TEXT("over_budget_pct"), Round2(Summary.OverBudgetCount * PctPerFrame))
			.Set(TEXT("max_queue_over_budget_count"), Summary.MaxQueueOverBudgetCount)
			.Set(TEXT("max_queue_over_budget_pct"), Round2(Summary.MaxQueueOverBudgetCount * PctPerFrame));
	}
}

FString TraceGpuQueues(const FInsightsTraceSession& Session, double StartTime, double EndTime, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckGpuSession(Session, /*bNeedsGpuData*/ true, /*bNeedsGpuWork*/ false, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FGpuData& GpuData = Session.GetGpuData();
	const FGpuQueueWindowValues Window = ComputeGpuQueueValues(GpuData, StartTime, EndTime);
	FJsonDomBuilder::FArray QueueArr;
	for (int32 Index = 0; Index < GpuData.Queues.Num(); ++Index)
	{
		const FGpuQueueInfo& Queue = GpuData.Queues[Index];
		const FGpuQueueValues& Values = Window.Queues[Index];
		QueueArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Queue.GetDisplayName())
			.Set(TEXT("gpu"), static_cast<int32>(Queue.Gpu))
			.Set(TEXT("type"), Queue.Name)
			.Set(TEXT("index"), static_cast<int32>(Queue.Index))
			.Set(TEXT("work_count"), Values.Stats.WorkCount)
			.Set(TEXT("zero_length_work_count"), Values.Stats.ZeroLengthWorkCount)
			.Set(TEXT("busy_ms"), Round2(Values.BusyMs))
			.Set(TEXT("wait_ms"), Round2(Values.WaitMs))
			.Set(TEXT("idle_ms"), Round2(Values.IdleMs))
			.Set(TEXT("busy_pct"), Round2(Values.BusyPct))
			.Set(TEXT("wait_pct"), Round2(Values.WaitPct))
			.Set(TEXT("idle_pct"), Round2(Values.IdlePct))
			.Set(TEXT("avg_busy_ms_per_frame"), Round2(Values.AvgBusyMsPerFrame)));
	}

	// A caller can pass the range back as a time window, so the bounds are not rounded.
	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("range"), FJsonDomBuilder::FObject()
			.Set(TEXT("start_s"), Window.RangeStart)
			.Set(TEXT("end_s"), Window.RangeEnd)
			.Set(TEXT("range_ms"), Round2(Window.RangeMs)))
		.Set(TEXT("queue_count"), GpuData.Queues.Num())
		.Set(TEXT("queues"), QueueArr);

	// Set only for GPU data with no GPU time (queues without GPU scopes, no interval kept), whose values are all 0, so
	// the result for a trace with GPU times keeps its key set.
	const TArray<FString> NoGpuTimes = MakeNoGpuTimesWarnings(Session);
	if (!NoGpuTimes.IsEmpty())
	{
		FJsonDomBuilder::FArray NoGpuTimesArr;
		for (const FString& Warning : NoGpuTimes)
		{
			NoGpuTimesArr.Add(Warning);
		}
		Json.Set(TEXT("warnings"), NoGpuTimesArr);
	}

	return Json.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceGpuFrameSummary(const FInsightsTraceSession& Session, double BudgetMs, bool bBudgetGiven, double StartTime, double EndTime, int32 TopN, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckGpuSession(Session, /*bNeedsGpuData*/ true, /*bNeedsGpuWork*/ true, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FGpuData& GpuData = Session.GetGpuData();
	const FGpuFrames& FrameList = GpuData.FrameList;
	const FGpuFrameSummary Summary = FrameList.ComputeFrameSummary(StartTime, EndTime, BudgetMs, TopN);
	const bool bHasFrames = Summary.NumFrames > 0;

	// With no frame in the range there is nothing to distribute: no frame times and no distributions.
	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("metric"), TEXT("gpuwork_union"))
		.Set(TEXT("gpu_frame_count"), Summary.NumFrames);
	if (bHasFrames)
	{
		Json.Set(TEXT("first_frame_s"), Round3(FrameList.Frames[Summary.FirstFrame].StartTime))
			.Set(TEXT("last_frame_s"), Round3(FrameList.Frames[Summary.FirstFrame + Summary.NumFrames - 1].StartTime))
			.Set(TEXT("gpu_time_ms"), MakeDistribution(Summary.GpuTimeMs, true))
			.Set(TEXT("max_queue_busy_ms"), MakeDistribution(Summary.MaxQueueBusyMs, true))
			.Set(TEXT("idle_ms"), MakeDistribution(Summary.IdleMs, false));
	}
	SetBudgetValues(Json, Summary, BudgetMs, bBudgetGiven);

	FJsonDomBuilder::FArray QueueArr;
	for (int32 QueueIndex = 0; QueueIndex < GpuData.Queues.Num(); ++QueueIndex)
	{
		const FGpuFrameSummary::FQueue& Queue = Summary.Queues[QueueIndex];
		FJsonDomBuilder::FObject QueueJson;
		QueueJson.Set(TEXT("name"), GpuData.Queues[QueueIndex].GetDisplayName())
			.Set(TEXT("frames_with_work"), Queue.NumFramesWithWork);
		if (bHasFrames)
		{
			QueueJson.Set(TEXT("busy_ms"), MakeDistribution(Queue.BusyMs, true))
				.Set(TEXT("wait_ms"), MakeDistribution(Queue.WaitMs, true));
		}
		QueueArr.Add(QueueJson);
	}
	Json.Set(TEXT("queues"), QueueArr)
		.Set(TEXT("top_n"), TopN);

	FJsonDomBuilder::FArray WorstArr;
	for (int32 FrameIndex : Summary.WorstFrames)
	{
		const FGpuFrame& Frame = FrameList.Frames[FrameIndex];
		FJsonDomBuilder::FObject BusyJson;
		FJsonDomBuilder::FObject WaitJson;
		for (int32 QueueIndex = 0; QueueIndex < GpuData.Queues.Num(); ++QueueIndex)
		{
			const FString QueueName = GpuData.Queues[QueueIndex].GetDisplayName();
			const FGpuFrameQueueValues& Values = FrameList.GetFrameQueue(FrameIndex, QueueIndex);
			BusyJson.Set(QueueName, Round2(Values.BusySeconds * 1000.0));
			WaitJson.Set(QueueName, Round2(Values.WaitSeconds * 1000.0));
		}
		WorstArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("gpu_frame"), Frame.Frame)
			.Set(TEXT("start_s"), Round3(Frame.StartTime))
			.Set(TEXT("gpu_time_ms"), Round2(Frame.UnionSeconds * 1000.0))
			.Set(TEXT("max_queue_busy_ms"), Round2(FrameList.GetFrameMaxQueueBusySeconds(FrameIndex) * 1000.0))
			.Set(TEXT("span_ms"), Round2(FrameList.GetFrameSpanSeconds(FrameIndex) * 1000.0))
			.Set(TEXT("busy_ms"), BusyJson)
			.Set(TEXT("wait_ms"), WaitJson));
	}
	Json.Set(TEXT("worst_frames"), WorstArr);

	FJsonDomBuilder::FArray WarningsArr;
	if (!bBudgetGiven)
	{
		WarningsArr.Add(DefaultBudgetWarning);
	}
	if (GpuData.NumDrawEventScopes > 0)
	{
		WarningsArr.Add(DrawEventsWarning);
	}
	if (!bHasFrames)
	{
		WarningsArr.Add(TEXT("No GPU frame starts in [start_time, end_time)."));
	}
	// Set only when there is a warning, like trace_open.
	if (WarningsArr.Num() > 0)
	{
		Json.Set(TEXT("warnings"), WarningsArr);
	}

	return Json.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceGpuOverview(const FInsightsTraceSession& Session, double BudgetMs, bool bBudgetGiven, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckGpuSession(Session, /*bNeedsGpuData*/ false, /*bNeedsGpuWork*/ false, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	// This tool says which GPU data the trace has, so missing data is an answer, not an error. The trace_open warnings
	// come too: GPU events on queues the trace never declares were dropped, and leave no queue.
	const FGpuData& GpuData = Session.GetGpuData();
	if (GpuData.Queues.IsEmpty())
	{
		FJsonDomBuilder::FArray NoQueueWarnings;
		NoQueueWarnings.Add(NoGpuDataError);
		for (const FString& Warning : MakeGpuLoadWarnings(Session))
		{
			NoQueueWarnings.Add(Warning);
		}
		return FJsonDomBuilder::FObject()
			.Set(TEXT("gpu_data"), TEXT("none"))
			.Set(TEXT("warnings"), NoQueueWarnings)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const FSessionMetadata& Meta = Session.GetSessionMetadata();
	const TCHAR* ConfigName = GetConfigurationName(Meta);

	// The same values as trace_gpu_queues with no window.
	const FGpuQueueWindowValues Window = ComputeGpuQueueValues(GpuData, -1.0, -1.0);
	FJsonDomBuilder::FArray QueueArr;
	for (int32 Index = 0; Index < GpuData.Queues.Num(); ++Index)
	{
		const FGpuQueueValues& Values = Window.Queues[Index];
		QueueArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), GpuData.Queues[Index].GetDisplayName())
			.Set(TEXT("avg_busy_ms_per_frame"), Round2(Values.AvgBusyMsPerFrame))
			.Set(TEXT("busy_pct"), Round2(Values.BusyPct)));
	}

	// "empty": the trace declares GPU queues, but there is no GPU scope on them (a -nullrhi run).
	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("gpu_data"), GpuData.HasNoGpuScopes() ? TEXT("empty") : TEXT("available"))
		.Set(TEXT("configuration"), FString(ConfigName))
		.Set(TEXT("capabilities"), FJsonDomBuilder::FObject()
			.Set(TEXT("gpu_work"), GpuData.HasGpuWork())
			.Set(TEXT("gpu_wait"), GpuData.HasGpuWait())
			.Set(TEXT("breadcrumbs"), GpuData.NumBreadcrumbs > 0)
			.Set(TEXT("rdg_pass_name_scopes"), static_cast<double>(GpuData.NumRdgPassNameScopes))
			.Set(TEXT("draw_scopes"), static_cast<double>(GpuData.NumDrawEventScopes)));
	if (!GpuData.FrameList.FrameRanges.IsEmpty())
	{
		FJsonDomBuilder::FArray RegionArr;
		// A caller can pass a region as a time window, so the bounds are not rounded.
		for (const FGpuFrameRange& Range : GpuData.FrameList.FrameRanges)
		{
			RegionArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("start_time"), Range.StartTime)
				.Set(TEXT("end_time"), Range.EndTime)
				.Set(TEXT("start_frame"), Range.StartFrame)
				.Set(TEXT("num_frames"), Range.NumFrames));
		}
		Json.Set(TEXT("regions"), RegionArr);
	}
	Json.Set(TEXT("queues"), QueueArr);

	// GPU frame time needs GpuWork. The budget and draw-event warnings qualify the frame values, so they come with them.
	FJsonDomBuilder::FArray WarningsArr;
	if (GpuData.HasGpuWork())
	{
		// The same values as trace_gpu_frame_summary with no range.
		const FGpuFrameSummary Summary = GpuData.FrameList.ComputeFrameSummary(-1.0, -1.0, BudgetMs, 0);
		const bool bHasFrames = Summary.NumFrames > 0;
		Json.Set(TEXT("gpu_frame_count"), Summary.NumFrames);
		Json.Set(TEXT("metric"), TEXT("gpuwork_union"));
		if (bHasFrames)
		{
			Json.Set(TEXT("gpu_time_ms"), MakeDistribution(Summary.GpuTimeMs, true))
				.Set(TEXT("max_queue_busy_ms"), MakeDistribution(Summary.MaxQueueBusyMs, true));
		}
		SetBudgetValues(Json, Summary, BudgetMs, bBudgetGiven);

		if (!bBudgetGiven)
		{
			WarningsArr.Add(DefaultBudgetWarning);
		}
		if (GpuData.NumDrawEventScopes > 0)
		{
			WarningsArr.Add(DrawEventsWarning);
		}
	}

	// A TMap has no order: sort by counter id, the order in which the analyzer creates the counters.
	TArray<const FCounterInfo*> GpuCounters;
	for (const TPair<uint32, FCounterInfo>& Pair : Session.GetCounterInfoMap())
	{
		const FString& Name = Pair.Value.Name;
		if (Name.StartsWith(TEXT("NumDraws_GPU"), ESearchCase::CaseSensitive) || Name.StartsWith(TEXT("NumPrimitives_GPU"), ESearchCase::CaseSensitive))
		{
			GpuCounters.Add(&Pair.Value);
		}
	}
	// TArray::Sort dereferences pointer elements for the predicate.
	GpuCounters.Sort([](const FCounterInfo& A, const FCounterInfo& B)
	{
		return A.CounterId < B.CounterId;
	});
	FJsonDomBuilder::FArray CounterArr;
	for (const FCounterInfo* Counter : GpuCounters)
	{
		CounterArr.Add(Counter->Name);
	}
	Json.Set(TEXT("gpu_counters"), CounterArr);

	for (const FString& Warning : MakeGpuLoadWarnings(Session))
	{
		WarningsArr.Add(Warning);
	}
	// Set only when there is a warning, like trace_open.
	if (WarningsArr.Num() > 0)
	{
		Json.Set(TEXT("warnings"), WarningsArr);
	}

	return Json.ToString<TCondensedJsonPrintPolicy>();
}

namespace
{
	const TCHAR* const NoBreadcrumbsError = TEXT("This trace has GPU queues but no GPU breadcrumbs (pass scopes), so GPU pass times are not available. The build may have RHI breadcrumbs turned off.");
	const TCHAR* const NoScopeInRangeWarning = TEXT("No GPU breadcrumb in the GPU frames of [start_time, end_time).");
	const TCHAR* const NoDrawEventsWarning = TEXT("This trace has no draw events (MaterialDrawEvent). Recapture with r.RHISetGPUCaptureOptions 1.");
	const TCHAR* const NoDrawEventsInRangeWarning = TEXT("No draw events in [start_time, end_time); the trace has draw events in other parts.");

	// The preconditions shared by the GPU pass tools: those of the GPU frame tools, and a trace with breadcrumbs.
	bool CheckGpuPassSession(const FInsightsTraceSession& Session, FGpuPassResult& OutResult)
	{
		FString ErrorJson;
		if (!CheckGpuSession(Session, /*bNeedsGpuData*/ true, /*bNeedsGpuWork*/ true, ErrorJson))
		{
			OutResult = { ErrorJson, /*bIsError*/ true };
			return false;
		}
		if (Session.GetGpuData().NumBreadcrumbs == 0)
		{
			OutResult = { FJsonDomBuilder::FObject().Set(TEXT("error"), NoBreadcrumbsError).ToString<TCondensedJsonPrintPolicy>(), /*bIsError*/ true };
			return false;
		}
		return true;
	}

	// The range of a GPU pass tool call: the bounds in the answer, and the GPU frames whose start is in the window.
	struct FGpuPassRange
	{
		double RangeStart = 0.0; // clamped to the GPU data
		double RangeEnd = 0.0;
		int32 FrameBegin = 0;    // index range into FGpuFrames::Frames
		int32 FrameEnd = 0;
		int32 NumFrames = 0;
		bool bCutToFirstRegion = false; // the GPU data has gaps, and the window as given goes past its first region
	};

	FGpuPassRange MakeGpuPassRange(const FGpuData& GpuData, double StartTime, double EndTime)
	{
		// The bounds: the same clamp as ComputeGpuQueueValues. A negative edge means omitted.
		double DataStart = 0.0;
		double DataEnd = 0.0;
		GpuData.GetTimeSpan(DataStart, DataEnd);

		// With gaps in the GPU data, only its first region is used: the breadcrumbs after a gap are not reliable.
		FGpuPassRange Range;
		const TArray<FGpuFrameRange>& Regions = GpuData.FrameList.FrameRanges;
		if (Regions.Num() > 1)
		{
			DataEnd = Regions[0].EndTime;
			Range.bCutToFirstRegion = EndTime < 0.0 || EndTime > DataEnd;
			EndTime = Range.bCutToFirstRegion ? DataEnd : EndTime;
		}

		Range.RangeStart = FMath::Max(StartTime >= 0.0 ? StartTime : DataStart, DataStart);
		Range.RangeEnd = FMath::Min(EndTime >= 0.0 ? EndTime : DataEnd, DataEnd);
		if (Range.RangeStart > Range.RangeEnd)
		{
			Range.RangeStart = Range.RangeEnd = 0.0;
		}

		// The frames come from the edges as given, like trace_gpu_frame_summary. A frame of the first region starts
		// before the end of the region, so a window cut to that end has only its frames.
		GpuData.FrameList.GetFrameIndexRange(StartTime, EndTime, Range.FrameBegin, Range.FrameEnd);
		Range.NumFrames = Range.FrameEnd - Range.FrameBegin;
		return Range;
	}

	// For a window cut to the first region.
	FString MakeBreadcrumbsRegionWarning(const FGpuData& GpuData)
	{
		return FString::Printf(TEXT("The GPU data has gaps: the range is cut to its first region, which ends at %.3f s. The breadcrumbs after a gap are not reliable."),
			GpuData.FrameList.FrameRanges[0].EndTime);
	}

	FJsonDomBuilder::FObject MakeRangeJson(const FGpuPassRange& Range)
	{
		// A caller can pass the range back as a time window, so the bounds are not rounded.
		return FJsonDomBuilder::FObject()
			.Set(TEXT("start_s"), Range.RangeStart)
			.Set(TEXT("end_s"), Range.RangeEnd);
	}

	// The queues that the queue argument selects, as FGpuData::Queues indexes: all of them, those of a queue type
	// ("graphics") or the one with a queue name ("GPU0-Compute0"). False with an error that lists the queues when it selects none.
	bool SelectGpuQueues(const FGpuData& GpuData, const FString& QueueArg, TArray<int32>& OutQueueIndexes, FGpuPassResult& OutResult)
	{
		const bool bAll = QueueArg.IsEmpty() || QueueArg.Equals(TEXT("all"), ESearchCase::IgnoreCase);
		TArray<FString> QueueNames;
		for (int32 QueueIndex = 0; QueueIndex < GpuData.Queues.Num(); ++QueueIndex)
		{
			const FGpuQueueInfo& Queue = GpuData.Queues[QueueIndex];
			QueueNames.Add(Queue.GetDisplayName());
			if (bAll || Queue.Name.Equals(QueueArg, ESearchCase::IgnoreCase) || QueueNames.Last().Equals(QueueArg, ESearchCase::IgnoreCase))
			{
				OutQueueIndexes.Add(QueueIndex);
			}
		}
		if (OutQueueIndexes.IsEmpty())
		{
			const FString Error = FString::Printf(TEXT("Unknown queue '%s'. Queues: %s"), *QueueArg, *FString::Join(QueueNames, TEXT(", ")));
			OutResult = { FJsonDomBuilder::FObject().Set(TEXT("error"), Error).ToString<TCondensedJsonPrintPolicy>(), /*bIsError*/ true };
			return false;
		}
		return true;
	}

	// The first TopN rows of a trace_gpu_pass_summary list. NumFrames: the GPU frames of the range.
	FJsonDomBuilder::FArray MakePassRowsJson(const FGpuData& GpuData, const TArray<FGpuPassRow>& Rows, int32 NumFrames, int32 TopN)
	{
		FJsonDomBuilder::FArray RowArr;
		for (int32 RowIndex = 0; RowIndex < FMath::Min(TopN, Rows.Num()); ++RowIndex)
		{
			// A row exists only when it has an instance, so it has at least one frame.
			const FGpuPassRow& Row = Rows[RowIndex];
			const double TotalMs = Row.TotalSeconds * 1000.0;
			RowArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), GpuData.ScopeNames.DisplayNames[Row.DisplayId])
				.Set(TEXT("frame_count"), Row.TimePerFrame.NumFrames)
				.Set(TEXT("total_ms"), Round2(TotalMs))
				.Set(TEXT("ms_per_frame"), Round2(NumFrames > 0 ? TotalMs / NumFrames : 0.0))
				.Set(TEXT("time_ms"), FJsonDomBuilder::FObject()
					.Set(TEXT("min"), Round2(Row.TimePerFrame.MinSeconds * 1000.0))
					.Set(TEXT("avg"), Round2(TotalMs / Row.TimePerFrame.NumFrames))
					.Set(TEXT("max"), Round2(Row.TimePerFrame.MaxSeconds * 1000.0)))
				.Set(TEXT("busy_ms"), Round2(Row.BusySeconds * 1000.0))
				.Set(TEXT("wait_ms"), Round2(Row.WaitSeconds * 1000.0))
				.Set(TEXT("draw_count"), static_cast<double>(Row.DrawCount)));
		}
		return RowArr;
	}

	// One queue of trace_gpu_pass_summary. NumFrames: the GPU frames of the range.
	FJsonDomBuilder::FObject MakePassQueueJson(const FGpuData& GpuData, int32 QueueIndex, const FGpuPassQueueSummary& Summary, int32 NumFrames, int32 TopN)
	{
		const FGpuQueueInfo& Queue = GpuData.Queues[QueueIndex];
		FJsonDomBuilder::FObject QueueJson;
		QueueJson.Set(TEXT("name"), Queue.GetDisplayName());
		if (Summary.bHasScopes)
		{
			QueueJson.Set(TEXT("pass_parent"), Queue.PassParentName);
		}
		QueueJson.Set(TEXT("pass_count"), Summary.Rows.Num());
		if (Summary.bHasScopes)
		{
			QueueJson.Set(TEXT("passes"), MakePassRowsJson(GpuData, Summary.Rows, NumFrames, TopN));
		}
		QueueJson.Set(TEXT("outside_scope_count"), Summary.OutsideRows.Num());
		if (Summary.bHasScopes)
		{
			QueueJson.Set(TEXT("outside_scopes"), MakePassRowsJson(GpuData, Summary.OutsideRows, NumFrames, TopN));
		}
		return QueueJson;
	}

	// Sets "warnings" only when there is one.
	void SetWarnings(FJsonDomBuilder::FObject& Json, const TArray<FString>& Warnings)
	{
		if (Warnings.IsEmpty())
		{
			return;
		}
		FJsonDomBuilder::FArray WarningsArr;
		for (const FString& Warning : Warnings)
		{
			WarningsArr.Add(Warning);
		}
		Json.Set(TEXT("warnings"), WarningsArr);
	}

	// The warnings of trace_gpu_pass_summary. bAnyScope: a selected queue has a breadcrumb in the frames of the range.
	void SetPassWarnings(FJsonDomBuilder::FObject& Json, const FGpuData& GpuData, TConstArrayView<int32> QueueIndexes, const FGpuPassRange& Range, bool bAnyScope)
	{
		TArray<FString> Warnings;
		if (Range.bCutToFirstRegion)
		{
			Warnings.Add(MakeBreadcrumbsRegionWarning(GpuData));
		}
		if (GpuData.NumDrawEventScopes > 0)
		{
			Warnings.Add(DrawEventsWarning);
		}
		for (const int32 QueueIndex : QueueIndexes)
		{
			const FGpuQueueInfo& Queue = GpuData.Queues[QueueIndex];
			if (Queue.PassParentName.Equals(TraceAnalysisCore::GpuFrameTimerName, ESearchCase::CaseSensitive))
			{
				Warnings.Add(FString::Printf(TEXT("No scene scope on %s: passes are the children of Frame."), *Queue.GetDisplayName()));
			}
		}
		if (!bAnyScope)
		{
			Warnings.Add(NoScopeInRangeWarning);
		}
		SetWarnings(Json, Warnings);
	}

	// The draws of one material, one mesh, or one pair, under the instances of an entry
	struct FGpuDrawGroup
	{
		uint64 DrawCount = 0;
		uint64 InstanceCount = 0;
		double TotalSeconds = 0.0;
		double MaxSeconds = 0.0; // the longest draw
	};

	// One entry of trace_gpu_pass_breakdown: a requested name on one queue
	struct FGpuBreakdownEntry
	{
		FString Name; // as the caller gave it
		int32 QueueIndex = INDEX_NONE;
		double TotalSeconds = 0.0;
		double BusySeconds = 0.0;
		double WaitSeconds = 0.0;
		FGpuTimePerFrame TimePerFrame; // of the instances; only NumFrames is used
		uint64 DrawCount = 0;
		double DrawSeconds = 0.0;
		TMap<uint64, FGpuDrawGroup> Groups; // by MakeDrawGroupKey
	};

	// The group of a draw: the material id, the mesh id, or both.
	uint64 MakeDrawGroupKey(const FGpuDrawFields& Draw, EGpuDrawGroupBy GroupBy)
	{
		switch (GroupBy)
		{
		case EGpuDrawGroupBy::Material:
			return uint32(Draw.MaterialId);
		case EGpuDrawGroupBy::Mesh:
			return uint32(Draw.MeshId);
		default:
			return (uint64(uint32(Draw.MaterialId)) << 32) | uint32(Draw.MeshId);
		}
	}

	// The walk state of a record, one bit per pass name
	struct FBreakdownWalkState
	{
		uint32 OpenEntries = 0;  // the entries whose counted instance holds the record
		uint32 NamedEntries = 0; // the entries with a scope of their name around the record, counted or not
	};

	// Fills the entries of one queue: InOutEntries[N] is the entry of the name with bit N in EntryBitsByDisplayId.
	// bInOutHasScopes: a breadcrumb in the frames of the range. bInOutRangeHasDraws: a draw in them, in an entry or not.
	void ComputePassBreakdown(const FGpuData& GpuData, int32 QueueIndex, const FGpuPassRange& Range, const TMap<uint32, uint32>& EntryBitsByDisplayId,
		EGpuDrawGroupBy GroupBy, TArray<FGpuBreakdownEntry>& InOutEntries, bool& bInOutHasScopes, bool& bInOutRangeHasDraws)
	{
		const FGpuQueueInfo& Queue = GpuData.Queues[QueueIndex];
		const FGpuScopeNames& Names = GpuData.ScopeNames;
		FGpuIntervalCursor Cursor(GpuData.WorkIntervals.Find(Queue.QueueId));

		auto Visit = [&Names, &EntryBitsByDisplayId, GroupBy, &Cursor, &InOutEntries, &bInOutHasScopes, &bInOutRangeHasDraws]
			(int32 Index, const FGpuBreadcrumb& Record, int32 FrameIndex, const FBreakdownWalkState* Parent)
		{
			FBreakdownWalkState State = Parent ? *Parent : FBreakdownWalkState();
			const bool bInFrames = FrameIndex != INDEX_NONE;
			const bool bIsDraw = Names.GetKind(Record.NameId) == EGpuScopeKind::Draw;
			const double Seconds = Record.EndTime - Record.StartTime;
			bInOutHasScopes |= bInFrames;
			bInOutRangeHasDraws |= bInFrames && bIsDraw;

			// A draw under counted instances: the draw totals and the group of each entry. In any frame.
			if (bIsDraw && State.OpenEntries != 0)
			{
				const FGpuDrawFields& Draw = Names.DrawFields[Record.NameId];
				const uint64 Key = MakeDrawGroupKey(Draw, GroupBy);
				for (uint32 Bits = State.OpenEntries; Bits != 0; Bits &= Bits - 1)
				{
					FGpuBreakdownEntry& Entry = InOutEntries[FMath::CountTrailingZeros(Bits)];
					++Entry.DrawCount;
					Entry.DrawSeconds += Seconds;
					FGpuDrawGroup& Group = Entry.Groups.FindOrAdd(Key);
					++Group.DrawCount;
					Group.InstanceCount += Draw.Instances;
					Group.TotalSeconds += Seconds;
					Group.MaxSeconds = FMath::Max(Group.MaxSeconds, Seconds);
				}
			}

			// An instance of a requested name, counted by its own frame. A scope inside a scope of the same name is no
			// instance, also when the outer one began before the frames of the range.
			const uint32 NameBits = EntryBitsByDisplayId.FindRef(Names.Names[Record.NameId].DisplayId);
			const uint32 NewBits = NameBits & ~State.NamedEntries;
			State.NamedEntries |= NameBits;
			if (NewBits != 0 && bInFrames)
			{
				double BusySeconds = 0.0;
				double WaitSeconds = 0.0;
				Cursor.AddOverlap(Record.StartTime, Record.EndTime, BusySeconds, WaitSeconds);
				for (uint32 Bits = NewBits; Bits != 0; Bits &= Bits - 1)
				{
					FGpuBreakdownEntry& Entry = InOutEntries[FMath::CountTrailingZeros(Bits)];
					Entry.TotalSeconds += Seconds;
					Entry.BusySeconds += BusySeconds;
					Entry.WaitSeconds += WaitSeconds;
					Entry.TimePerFrame.Add(FrameIndex, Seconds);
				}
				State.OpenEntries |= NewBits;
			}
			return State;
		};
		WalkGpuScopes<FBreakdownWalkState>(GpuData, Queue.QueueId, Range.FrameBegin, Range.FrameEnd, Visit);

		for (FGpuBreakdownEntry& Entry : InOutEntries)
		{
			Entry.TimePerFrame.CloseFrame();
		}
	}

	// The first TopN draw groups of an entry, by time. NumFrames: the GPU frames of the range. TotalMs: the entry's time.
	FJsonDomBuilder::FArray MakeDrawGroupsJson(const FGpuScopeNames& Names, const FGpuBreakdownEntry& Entry, EGpuDrawGroupBy GroupBy, int32 TopN, int32 NumFrames, double TotalMs)
	{
		struct FSortedGroup
		{
			const FGpuDrawGroup* Group = nullptr;
			const TCHAR* Material = nullptr; // nullptr when the groups are by mesh
			const TCHAR* Mesh = nullptr;     // nullptr when the groups are by material
		};
		TArray<FSortedGroup> Sorted;
		Sorted.Reserve(Entry.Groups.Num());
		for (const TPair<uint64, FGpuDrawGroup>& Pair : Entry.Groups)
		{
			// The key holds the ids as MakeDrawGroupKey packed them.
			FSortedGroup& Item = Sorted.AddDefaulted_GetRef();
			Item.Group = &Pair.Value;
			switch (GroupBy)
			{
			case EGpuDrawGroupBy::Material:
				Item.Material = Names.DrawStrings[uint32(Pair.Key)];
				break;
			case EGpuDrawGroupBy::Mesh:
				Item.Mesh = Names.DrawStrings[uint32(Pair.Key)];
				break;
			default:
				Item.Material = Names.DrawStrings[uint32(Pair.Key >> 32)];
				Item.Mesh = Names.DrawStrings[uint32(Pair.Key)];
				break;
			}
		}
		// By time, then by key text, so equal times keep a fixed order.
		Sorted.Sort([](const FSortedGroup& A, const FSortedGroup& B)
		{
			if (A.Group->TotalSeconds != B.Group->TotalSeconds)
			{
				return A.Group->TotalSeconds > B.Group->TotalSeconds;
			}
			const int32 ByMaterial = A.Material ? FCString::Strcmp(A.Material, B.Material) : 0;
			return ByMaterial != 0 ? ByMaterial < 0 : (A.Mesh && FCString::Strcmp(A.Mesh, B.Mesh) < 0);
		});

		FJsonDomBuilder::FArray GroupArr;
		for (int32 Index = 0; Index < FMath::Min(TopN, Sorted.Num()); ++Index)
		{
			const FSortedGroup& Item = Sorted[Index];
			const double GroupMs = Item.Group->TotalSeconds * 1000.0;
			FJsonDomBuilder::FObject GroupJson;
			if (Item.Material)
			{
				GroupJson.Set(TEXT("material"), Item.Material);
			}
			if (Item.Mesh)
			{
				GroupJson.Set(TEXT("mesh"), Item.Mesh);
			}
			GroupJson.Set(TEXT("draw_count"), static_cast<double>(Item.Group->DrawCount))
				.Set(TEXT("instance_count"), static_cast<double>(Item.Group->InstanceCount))
				.Set(TEXT("total_ms"), Round2(GroupMs))
				.Set(TEXT("ms_per_frame"), Round2(NumFrames > 0 ? GroupMs / NumFrames : 0.0))
				.Set(TEXT("max_ms"), Round2(Item.Group->MaxSeconds * 1000.0))
				.Set(TEXT("pct_of_pass"), Round2(TotalMs > 0.0 ? GroupMs / TotalMs * 100.0 : 0.0));
			GroupArr.Add(GroupJson);
		}
		return GroupArr;
	}

	// One entry of trace_gpu_pass_breakdown. NumFrames: the GPU frames of the range.
	FJsonDomBuilder::FObject MakeBreakdownEntryJson(const FGpuData& GpuData, const FGpuBreakdownEntry& Entry, EGpuDrawGroupBy GroupBy, int32 TopN, int32 NumFrames)
	{
		const double TotalMs = Entry.TotalSeconds * 1000.0;
		FJsonDomBuilder::FObject EntryJson;
		EntryJson.Set(TEXT("pass"), Entry.Name)
			.Set(TEXT("queue"), GpuData.Queues[Entry.QueueIndex].GetDisplayName())
			.Set(TEXT("frame_count"), Entry.TimePerFrame.NumFrames)
			.Set(TEXT("total_ms"), Round2(TotalMs))
			.Set(TEXT("ms_per_frame"), Round2(NumFrames > 0 ? TotalMs / NumFrames : 0.0))
			.Set(TEXT("busy_ms"), Round2(Entry.BusySeconds * 1000.0))
			.Set(TEXT("wait_ms"), Round2(Entry.WaitSeconds * 1000.0))
			.Set(TEXT("draw_count"), static_cast<double>(Entry.DrawCount))
			.Set(TEXT("draw_ms"), Round2(Entry.DrawSeconds * 1000.0));
		if (Entry.DrawCount > 0)
		{
			EntryJson.Set(TEXT("group_count"), Entry.Groups.Num())
				.Set(TEXT("groups"), MakeDrawGroupsJson(GpuData.ScopeNames, Entry, GroupBy, TopN, NumFrames, TotalMs));
		}
		return EntryJson;
	}
}

FGpuPassResult TraceGpuPassSummary(const FInsightsTraceSession& Session, const FGpuPassArgs& Args, int32 TopN)
{
	FGpuPassResult Result;
	if (!CheckGpuPassSession(Session, Result))
	{
		return Result;
	}

	const FGpuData& GpuData = Session.GetGpuData();
	TArray<int32> QueueIndexes;
	if (!SelectGpuQueues(GpuData, Args.Queue, QueueIndexes, Result))
	{
		return Result;
	}

	const FGpuPassRange Range = MakeGpuPassRange(GpuData, Args.StartTime, Args.EndTime);
	FJsonDomBuilder::FArray QueueArr;
	bool bAnyScope = false;
	for (const int32 QueueIndex : QueueIndexes)
	{
		const FGpuPassQueueSummary Summary = ComputePassSummary(GpuData, QueueIndex, Range.FrameBegin, Range.FrameEnd, Args.Filter);
		bAnyScope |= Summary.bHasScopes;
		QueueArr.Add(MakePassQueueJson(GpuData, QueueIndex, Summary, Range.NumFrames, TopN));
	}

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("range"), MakeRangeJson(Range))
		.Set(TEXT("gpu_frame_count"), Range.NumFrames)
		.Set(TEXT("top_n"), TopN)
		.Set(TEXT("queues"), QueueArr);
	SetPassWarnings(Json, GpuData, QueueIndexes, Range, bAnyScope);
	Result.Text = Json.ToString<TCondensedJsonPrintPolicy>();
	return Result;
}

FGpuPassResult TraceGpuPassBreakdown(const FInsightsTraceSession& Session, const FGpuPassArgs& Args, const TArray<FString>& PassNames, EGpuDrawGroupBy GroupBy, int32 TopN)
{
	FGpuPassResult Result;
	if (!CheckGpuPassSession(Session, Result))
	{
		return Result;
	}

	const FGpuData& GpuData = Session.GetGpuData();
	TArray<int32> QueueIndexes;
	if (!SelectGpuQueues(GpuData, Args.Queue, QueueIndexes, Result))
	{
		return Result;
	}

	// One bit per requested name, on the display name with the same text.
	const FGpuScopeNames& Names = GpuData.ScopeNames;
	TMap<uint32, uint32> EntryBitsByDisplayId;
	for (int32 DisplayId = 0; DisplayId < Names.DisplayNames.Num(); ++DisplayId)
	{
		for (int32 NameIndex = 0; NameIndex < PassNames.Num(); ++NameIndex)
		{
			if (FCString::Strcmp(Names.DisplayNames[DisplayId], *PassNames[NameIndex]) == 0)
			{
				EntryBitsByDisplayId.FindOrAdd(DisplayId) |= 1u << NameIndex;
			}
		}
	}

	const FGpuPassRange Range = MakeGpuPassRange(GpuData, Args.StartTime, Args.EndTime);
	TArray<TArray<FGpuBreakdownEntry>> EntriesByQueue; // [selected queue][pass name]
	bool bAnyScope = false;
	bool bRangeHasDraws = false;
	for (const int32 QueueIndex : QueueIndexes)
	{
		TArray<FGpuBreakdownEntry>& Entries = EntriesByQueue.AddDefaulted_GetRef();
		Entries.SetNum(PassNames.Num());
		for (int32 NameIndex = 0; NameIndex < PassNames.Num(); ++NameIndex)
		{
			Entries[NameIndex].Name = PassNames[NameIndex];
			Entries[NameIndex].QueueIndex = QueueIndex;
		}
		ComputePassBreakdown(GpuData, QueueIndex, Range, EntryBitsByDisplayId, GroupBy, Entries, bAnyScope, bRangeHasDraws);
	}

	// The entries in the order of the pass names, then of the queues.
	FJsonDomBuilder::FArray PassArr;
	for (int32 NameIndex = 0; NameIndex < PassNames.Num(); ++NameIndex)
	{
		bool bFound = false;
		for (const TArray<FGpuBreakdownEntry>& Entries : EntriesByQueue)
		{
			const FGpuBreakdownEntry& Entry = Entries[NameIndex];
			if (Entry.TimePerFrame.NumFrames > 0)
			{
				bFound = true;
				PassArr.Add(MakeBreakdownEntryJson(GpuData, Entry, GroupBy, TopN, Range.NumFrames));
			}
		}
		if (!bFound)
		{
			PassArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("pass"), PassNames[NameIndex])
				.Set(TEXT("queue"), nullptr)
				.Set(TEXT("frame_count"), 0));
		}
	}

	static const TCHAR* const GroupByNames[] = { TEXT("material"), TEXT("mesh"), TEXT("material_mesh") };
	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("range"), MakeRangeJson(Range))
		.Set(TEXT("gpu_frame_count"), Range.NumFrames)
		.Set(TEXT("group_by"), GroupByNames[static_cast<int32>(GroupBy)])
		.Set(TEXT("top_n"), TopN)
		.Set(TEXT("passes"), PassArr);

	TArray<FString> Warnings;
	if (Range.bCutToFirstRegion)
	{
		Warnings.Add(MakeBreadcrumbsRegionWarning(GpuData));
	}
	Warnings.Add(GpuData.NumDrawEventScopes > 0 ? DrawEventsWarning : NoDrawEventsWarning);
	if (GpuData.NumDrawEventScopes > 0 && !bRangeHasDraws)
	{
		Warnings.Add(NoDrawEventsInRangeWarning);
	}
	if (!bAnyScope)
	{
		Warnings.Add(NoScopeInRangeWarning);
	}
	SetWarnings(Json, Warnings);
	Result.Text = Json.ToString<TCondensedJsonPrintPolicy>();
	return Result;
}

static uint8 ParseVerbosity(const FString& VerbosityStr)
{
	return static_cast<uint8>(ParseLogVerbosityFromString(VerbosityStr));
}

static const TCHAR* VerbosityToString(uint8 V)
{
	return ::ToString(static_cast<ELogVerbosity::Type>(V));
}

/** The label both log tools give a message without a category; a category filter matches it too. */
static FString LogCategoryLabel(const FString& Category)
{
	return Category.IsEmpty() ? FString(TEXT("<uncategorized>")) : Category;
}

FString TraceLogSummary(
	const FInsightsTraceSession& Session,
	const FString& MinVerbosity,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	uint8 MinVerbosityLevel = ParseVerbosity(MinVerbosity);
	const TArray<FLogEntry>& Logs = Session.GetLogMessages();

	TMap<uint8, int32> VerbosityCounts;
	TMap<FString, int32> CategoryCounts;
	int32 FilteredCount = 0;

	for (const FLogEntry& Entry : Logs)
	{
		VerbosityCounts.FindOrAdd(Entry.Verbosity)++;
		if (Entry.Verbosity <= MinVerbosityLevel)
		{
			FilteredCount++;
			CategoryCounts.FindOrAdd(Entry.Category)++;
		}
	}

	// Always emit all 7 known verbosity levels so callers get a stable shape.
	FJsonDomBuilder::FObject ByVerb;
	for (uint8 V = 1; V <= 7; ++V)
	{
		int32* Count = VerbosityCounts.Find(V);
		ByVerb.Set(FString(VerbosityToString(V)), Count ? *Count : 0);
	}

	TArray<TPair<FString, int32>> SortedCats;
	for (const TPair<FString, int32>& Pair : CategoryCounts)
	{
		SortedCats.Add(TPair<FString, int32>(Pair.Key, Pair.Value));
	}
	SortedCats.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B)
	{
		return A.Value > B.Value;
	});

	FJsonDomBuilder::FArray CatArr;
	int32 Shown = 0;
	for (const TPair<FString, int32>& Cat : SortedCats)
	{
		if (Shown++ >= 20)
		{
			break;
		}
		CatArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("category"), LogCategoryLabel(Cat.Key))
			.Set(TEXT("count"), Cat.Value));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("total_messages"), Logs.Num())
		.Set(TEXT("by_verbosity"), ByVerb)
		.Set(TEXT("min_verbosity"), FString(VerbosityToString(MinVerbosityLevel)))
		.Set(TEXT("filtered_count"), FilteredCount)
		.Set(TEXT("top_categories"), CatArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceLogMessages(
	const FInsightsTraceSession& Session,
	const FString& MinVerbosity,
	const FString& Category,
	double StartTime,
	double EndTime,
	int32 MaxMessages,
	bool& bOutIsError)
{
	bOutIsError = false;
	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	uint8 MinVerbosityLevel = ParseVerbosity(MinVerbosity);
	const TArray<FLogEntry>& Logs = Session.GetLogMessages();

	FJsonDomBuilder::FArray MsgArr;
	int32 Returned = 0;
	int32 TotalMatched = 0;

	for (const FLogEntry& Entry : Logs)
	{
		if (Entry.Verbosity > MinVerbosityLevel)
		{
			continue;
		}
		const FString CategoryLabel = LogCategoryLabel(Entry.Category);
		if (!Category.IsEmpty() && !CategoryLabel.Contains(Category))
		{
			continue;
		}
		if (StartTime >= 0.0 && Entry.Time < StartTime)
		{
			continue;
		}
		if (EndTime >= 0.0 && Entry.Time > EndTime)
		{
			continue;
		}

		TotalMatched++;
		if (Returned < MaxMessages)
		{
			// Microseconds, as the CLI's log records have, so the two outputs can be joined on time.
			MsgArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("time"), FMath::RoundToDouble(Entry.Time * 1000000.0) / 1000000.0)
				.Set(TEXT("verbosity"), FString(VerbosityToString(Entry.Verbosity)))
				.Set(TEXT("category"), CategoryLabel)
				.Set(TEXT("message"), Entry.Message));
			Returned++;
		}
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("min_verbosity"), FString(VerbosityToString(MinVerbosityLevel)))
		.Set(TEXT("category"), Category)
		.Set(TEXT("start_time"), StartTime)
		.Set(TEXT("end_time"), EndTime)
		.Set(TEXT("total_matched"), TotalMatched)
		.Set(TEXT("returned"), Returned)
		.Set(TEXT("messages"), MsgArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceObjectOverview(const FInsightsTraceSession& Session, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.IsObjectsModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Trace was opened without object analysis. Call trace_open again with include_objects=true."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const FObjectSnapshotOverview& Overview = Session.GetObjectSnapshotOverview();
	if (!Overview.bHasObjectData)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("This trace contains no UObject snapshot. A UEFN memory snapshot carries one; a timing capture does not."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("snapshot_count"), static_cast<int64>(Overview.SnapshotCount))
		.Set(TEXT("snapshot_time_seconds"), FMath::RoundToDouble(Overview.SnapshotTime * 100.0) / 100.0)
		.Set(TEXT("object_count"), static_cast<int64>(Overview.ObjectCount))
		.Set(TEXT("class_count"), Overview.ClassCount)
		.Set(TEXT("reference_count"), static_cast<int64>(Overview.ReferenceCount))
		.Set(TEXT("traced_object_array_num"), static_cast<int64>(Overview.TracedObjectArrayNum))
		.Set(TEXT("has_total_memory_sizes"), Overview.bHasTotalMemorySizes)
		.Set(TEXT("has_traced_total_memory_sizes"), Overview.bHasTracedTotalMemorySizes)
		.Set(TEXT("total_system_memory_bytes"), static_cast<int64>(Overview.TotalSystemMemoryBytes))
		.Set(TEXT("total_video_memory_bytes"), static_cast<int64>(Overview.TotalVideoMemoryBytes))
		.Set(TEXT("outer_missing_object_count"), static_cast<int64>(Overview.OuterMissingObjectCount))
		.Set(TEXT("outer_missing_system_bytes"), static_cast<int64>(Overview.OuterMissingSystemMemoryBytes))
		.Set(TEXT("outer_missing_video_bytes"), static_cast<int64>(Overview.OuterMissingVideoMemoryBytes));

	const TArray<FObjectTotalsCheck>& TotalsChecks = Session.GetObjectTotalsChecks();
	if (!TotalsChecks.IsEmpty())
	{
		FJsonDomBuilder::FArray Checks;
		for (const FObjectTotalsCheck& Check : TotalsChecks)
		{
			FJsonDomBuilder::FArray Classes;
			for (const FObjectTotalsCheckClass& Class : Check.Classes)
			{
				FJsonDomBuilder::FArray Largest;
				for (const FObjectTotalsCheckObject& Object : Class.LargestDifferences)
				{
					Largest.Add(FJsonDomBuilder::FObject()
						.Set(TEXT("name"), Object.Name)
						.Set(TEXT("system_difference_bytes"), Object.SystemMemoryBytes)
						.Set(TEXT("video_difference_bytes"), Object.VideoMemoryBytes));
				}
				Classes.Add(FJsonDomBuilder::FObject()
					.Set(TEXT("class_name"), Class.ClassName)
					.Set(TEXT("compared_object_count"), static_cast<int64>(Class.ComparedObjectCount))
					.Set(TEXT("different_object_count"), static_cast<int64>(Class.DifferentObjectCount))
					.Set(TEXT("traced_above_bytes"), static_cast<int64>(Class.TracedAboveBytes))
					.Set(TEXT("inclusive_above_bytes"), static_cast<int64>(Class.InclusiveAboveBytes))
					.Set(TEXT("largest_differences"), Largest));
			}
			Checks.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("snapshot_id"), static_cast<int64>(Check.SnapshotId))
				.Set(TEXT("compared_object_count"), static_cast<int64>(Check.ComparedObjectCount))
				.Set(TEXT("different_object_count"), static_cast<int64>(Check.DifferentObjectCount))
				.Set(TEXT("traced_above_bytes"), static_cast<int64>(Check.TracedAboveBytes))
				.Set(TEXT("inclusive_above_bytes"), static_cast<int64>(Check.InclusiveAboveBytes))
				.Set(TEXT("outer_missing_traced_bytes"), static_cast<int64>(Check.OuterMissingTracedBytes))
				.Set(TEXT("classes"), Classes));
		}
		Result.Set(TEXT("totals_check"), Checks);
	}

	return Result.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceObjectClasses(const FInsightsTraceSession& Session, int32 TopN, const FString& SortBy, const FString& NameFilter, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.IsObjectsModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Trace was opened without object analysis. Call trace_open again with include_objects=true."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const FObjectSnapshotOverview& Overview = Session.GetObjectSnapshotOverview();
	if (!Overview.bHasObjectData)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("This trace contains no UObject snapshot. A UEFN memory snapshot carries one; a timing capture does not."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	if (!SortBy.IsEmpty() && SortBy != TEXT("instance_count") && SortBy != TEXT("system_bytes") && SortBy != TEXT("video_bytes"))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("unknown sort_by '%s'; valid: instance_count, system_bytes, video_bytes"), *SortBy))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const TArray<FObjectClassAggregate> Aggregates = Session.GetObjectClassAggregates(TopN, SortBy, NameFilter);

	FJsonDomBuilder::FArray Classes;
	for (const FObjectClassAggregate& Aggregate : Aggregates)
	{
		Classes.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("class_name"), Aggregate.ClassName)
			.Set(TEXT("instance_count"), static_cast<int64>(Aggregate.InstanceCount))
			.Set(TEXT("system_bytes"), static_cast<int64>(Aggregate.SystemMemoryBytes))
			.Set(TEXT("video_bytes"), static_cast<int64>(Aggregate.VideoMemoryBytes)));
	}

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("total_classes"), Overview.ClassCount)
		.Set(TEXT("returned"), Aggregates.Num())
		.Set(TEXT("sort_by"), SortBy.IsEmpty() ? TEXT("instance_count") : SortBy)
		.Set(TEXT("filter"), NameFilter)
		.Set(TEXT("classes"), Classes);

	return Result.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceObjectInstances(const FInsightsTraceSession& Session, int32 TopN, const FString& SortBy, const FString& ClassFilter, const FString& NameFilter, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.IsObjectsModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Trace was opened without object analysis. Call trace_open again with include_objects=true."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.GetObjectSnapshotOverview().bHasObjectData)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("This trace contains no UObject snapshot. A UEFN memory snapshot carries one; a timing capture does not."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	if (!SortBy.IsEmpty() && SortBy != TEXT("system_bytes") && SortBy != TEXT("video_bytes"))
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("unknown sort_by '%s'; valid: system_bytes, video_bytes"), *SortBy))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const TArray<FObjectInstance> Instances = Session.GetObjectInstances(TopN, SortBy, ClassFilter, NameFilter);

	FJsonDomBuilder::FArray Objects;
	for (const FObjectInstance& Instance : Instances)
	{
		Objects.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Instance.Name)
			.Set(TEXT("class_name"), Instance.ClassName)
			.Set(TEXT("package_path"), Instance.PackagePath)
			.Set(TEXT("system_bytes"), static_cast<int64>(Instance.SystemMemoryBytes))
			.Set(TEXT("video_bytes"), static_cast<int64>(Instance.VideoMemoryBytes))
			.Set(TEXT("inclusive_system_bytes"), static_cast<int64>(Instance.InclusiveSystemMemoryBytes))
			.Set(TEXT("inclusive_video_bytes"), static_cast<int64>(Instance.InclusiveVideoMemoryBytes)));
	}

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("returned"), Instances.Num())
		.Set(TEXT("sort_by"), SortBy.IsEmpty() ? TEXT("system_bytes") : SortBy)
		.Set(TEXT("class_filter"), ClassFilter)
		.Set(TEXT("name_filter"), NameFilter)
		.Set(TEXT("objects"), Objects);

	return Result.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceObjectMetrics(const FInsightsTraceSession& Session, TOptional<uint32> SnapshotId, const FString& Filter, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.IsObjectsModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Trace was opened without object analysis. Call trace_open again with include_objects=true."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	// Not bHasObjectData, which needs objects: a snapshot without objects still has its metrics.
	const FObjectSnapshotOverview& Overview = Session.GetObjectSnapshotOverview();
	if (Overview.SnapshotCount == 0)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("This trace contains no UObject snapshot. A UEFN memory snapshot carries one; a timing capture does not."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	TArray<FObjectSnapshotMetrics> Snapshots;
	if (!Session.GetObjectSnapshotMetrics(SnapshotId, Filter, Snapshots))
	{
		TArray<FString> Ids;
		for (const uint32 Id : Session.GetObjectSnapshotIds())
		{
			Ids.Add(FString::Printf(TEXT("%u"), Id));
		}
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("No snapshot with that snapshot_id in this trace. Its snapshot ids are: %s"), *FString::Join(Ids, TEXT(", "))))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const UE::InsightsMCP::FMetricsDisplayInfo& DisplayInfo = UE::InsightsMCP::FMetricsDisplayInfo::Get();

	FJsonDomBuilder::FObject DisplayInfoJson;
	TSet<FString> NamesWithDisplayInfo;

	FJsonDomBuilder::FArray SnapshotsJson;
	for (const FObjectSnapshotMetrics& Snapshot : Snapshots)
	{
		FJsonDomBuilder::FArray MetricsJson;
		for (const FSnapshotMetric& Metric : Snapshot.Metrics)
		{
			FJsonDomBuilder::FObject MetricJson;
			MetricJson.Set(TEXT("name"), Metric.Name);
			switch (Metric.Unit)
			{
			case ESnapshotMetricUnit::Count:
			case ESnapshotMetricUnit::Bytes:
			case ESnapshotMetricUnit::Enum:
				MetricJson.Set(TEXT("value"), Metric.IntValue);
				break;
			case ESnapshotMetricUnit::Text:
				MetricJson.Set(TEXT("value"), Metric.TextValue);
				break;
			case ESnapshotMetricUnit::Seconds:
				MetricJson.Set(TEXT("value"), FMath::RoundToDouble(Metric.SecondsValue * 1000.0) / 1000.0);
				break;
			}
			MetricJson.Set(TEXT("unit"), LexToString(Metric.Unit));

			const bool bIsEnum = Metric.Unit == ESnapshotMetricUnit::Enum;
			if (bIsEnum)
			{
				if (const FString* EnumName = DisplayInfo.FindEnumName(Metric.Name, Metric.IntValue))
				{
					MetricJson.Set(TEXT("enum_name"), *EnumName);
				}
			}
			if (Metric.bComputed)
			{
				MetricJson.Set(TEXT("computed"), true);
			}
			MetricsJson.Add(MetricJson);

			const UE::InsightsMCP::FMetricDescriptor* Info = DisplayInfo.Find(Metric.Name);
			if (Info && !NamesWithDisplayInfo.Contains(Metric.Name))
			{
				FJsonDomBuilder::FObject InfoJson;
				if (!Info->Label.IsEmpty())
				{
					InfoJson.Set(TEXT("label"), Info->Label);
				}
				if (!Info->Description.IsEmpty())
				{
					InfoJson.Set(TEXT("description"), Info->Description);
				}
				if (bIsEnum && !Info->EnumNames.IsEmpty())
				{
					FJsonDomBuilder::FArray EnumNames;
					for (const FString& EnumName : Info->EnumNames)
					{
						EnumNames.Add(EnumName);
					}
					InfoJson.Set(TEXT("enum_names"), EnumNames);
				}
				if (InfoJson.Num() > 0)
				{
					NamesWithDisplayInfo.Add(Metric.Name);
					DisplayInfoJson.Set(Metric.Name, InfoJson);
				}
			}
		}

		FJsonDomBuilder::FObject SnapshotJson;
		SnapshotJson
			.Set(TEXT("snapshot_id"), static_cast<int64>(Snapshot.SnapshotId))
			.Set(TEXT("snapshot_time_seconds"), FMath::RoundToDouble(Snapshot.StartTime * 100.0) / 100.0)
			.Set(TEXT("metrics_collection_id"), static_cast<int64>(Snapshot.MetricsCollectionId))
			.Set(TEXT("collection_status"), LexToString(Snapshot.CollectionStatus));
		if (Snapshot.CollectionStatus == ESnapshotMetricsCollectionStatus::Found)
		{
			SnapshotJson.Set(TEXT("collection_reason"), Snapshot.CollectionReason);
		}
		SnapshotJson.Set(TEXT("metrics"), MetricsJson);
		SnapshotsJson.Add(SnapshotJson);
	}

	TArray<FString> NoteParts;
	if (Snapshots.ContainsByPredicate([](const FObjectSnapshotMetrics& Snapshot) { return Snapshot.CollectionStatus == ESnapshotMetricsCollectionStatus::None; }))
	{
		NoteParts.Add(TEXT("collection_status none: the runtime traced no metrics collection with that snapshot, so only its Snapshot.* values are listed."));
	}
	if (Snapshots.ContainsByPredicate([](const FObjectSnapshotMetrics& Snapshot) { return Snapshot.CollectionStatus == ESnapshotMetricsCollectionStatus::NotFound; }))
	{
		NoteParts.Add(TEXT("collection_status not_found: that snapshot's metrics collection was cut short and discarded, so only its Snapshot.* values are listed."));
	}
	if (!DisplayInfo.HasDisplayInfo())
	{
		NoteParts.Add(TEXT("No labels, descriptions or enum names: this program could not read UnrealInsightsMetrics.ini."));
	}

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("snapshot_count"), static_cast<int64>(Overview.SnapshotCount))
		.Set(TEXT("returned"), Snapshots.Num())
		.Set(TEXT("filter"), Filter)
		.Set(TEXT("has_display_info"), DisplayInfo.HasDisplayInfo());
	if (!NoteParts.IsEmpty())
	{
		Result.Set(TEXT("note"), FString::Join(NoteParts, TEXT(" ")));
	}
	Result
		.Set(TEXT("snapshots"), SnapshotsJson)
		.Set(TEXT("display_info"), DisplayInfoJson);

	return Result.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceMemoryOverview(const FInsightsTraceSession& Session, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsMemoryModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without memory analysis. Call trace_open again with include_memory=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasMemoryData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no memory data. Recapture with memory tracing enabled (e.g. -trace=memalloc,memtag, or the -trace=memory preset; can be combined with other channels like cpu).")).ToString<TCondensedJsonPrintPolicy>();
	}

	FMemoryOverview Mem = Session.GetMemoryOverview();

	FJsonDomBuilder::FArray RootHeaps;
	for (const FString& Heap : Mem.RootHeaps)
	{
		RootHeaps.Add(Heap);
	}

	FJsonDomBuilder::FArray TagPaths;
	for (const FString& TagPath : Mem.TagPaths)
	{
		TagPaths.Add(TagPath);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("has_memory_data"), Mem.bHasMemoryData)
		.Set(TEXT("alloc_event_count"), static_cast<double>(Mem.AllocEventCount))
		.Set(TEXT("free_event_count"), static_cast<double>(Mem.FreeEventCount))
		.Set(TEXT("peak_total_bytes"), static_cast<double>(Mem.PeakTotalBytes))
		.Set(TEXT("peak_total_bytes_time"), FMath::RoundToDouble(Mem.PeakTotalBytesTime * 100.0) / 100.0)
		.Set(TEXT("peak_live_allocations"), static_cast<double>(Mem.PeakLiveAllocations))
		.Set(TEXT("tag_count"), Mem.TagCount)
		.Set(TEXT("root_heaps"), RootHeaps)
		.Set(TEXT("tag_paths"), TagPaths)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceMemoryTimeline(const FInsightsTraceSession& Session, const FString& MetricArg, int32 MaxSamples, const FString& TagFilter,
	bool bIncludeAllocs, bool bIncludeHeaps, bool bIncludeSwaps, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsMemoryModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without memory analysis. Call trace_open again with include_memory=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasMemoryData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no memory data. Recapture with memory tracing enabled (e.g. -trace=memalloc,memtag, or the -trace=memory preset; can be combined with other channels like cpu).")).ToString<TCondensedJsonPrintPolicy>();
	}

	// Empty defaults to max_total_bytes; an unrecognized non-empty value is an error so
	// typos surface instead of silently returning a different metric labeled as the typo.
	const FString Metric = MetricArg.IsEmpty() ? FString(TEXT("max_total_bytes")) : MetricArg;
	EMemoryTimelineMetric MetricEnum;
	if (Metric == TEXT("max_total_bytes"))
	{
		MetricEnum = EMemoryTimelineMetric::MaxTotalBytes;
	}
	else if (Metric == TEXT("max_live_allocs"))
	{
		MetricEnum = EMemoryTimelineMetric::MaxLiveAllocs;
	}
	else
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"),
			FString::Printf(TEXT("unknown metric '%s'; valid: max_total_bytes, max_live_allocs"), *Metric))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const EMemoryAllocKinds Kinds = MakeAllocKinds(bIncludeAllocs, bIncludeHeaps, bIncludeSwaps);
	if (Kinds == EMemoryAllocKinds::None)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoAllocKindsError).ToString<TCondensedJsonPrintPolicy>();
	}

	TArray<double> Times;
	TArray<double> Values;
	// The provider's precomputed timeline counts regular allocations only; other kinds need the
	// allocation query, which an empty TagFilter runs over every tag.
	if (TagFilter.IsEmpty() && Kinds == EMemoryAllocKinds::Allocs)
	{
		Session.GetMemoryTimeline(MetricEnum, Times, Values);
	}
	else
	{
		FString TagQueryError;
		if (!Session.GetMemoryTimelineForTag(MetricEnum, TagFilter, Kinds, Times, Values, TagQueryError)
			&& !TagQueryError.IsEmpty())
		{
			bOutIsError = true;
			return FJsonDomBuilder::FObject().Set(TEXT("error"), TagQueryError).ToString<TCondensedJsonPrintPolicy>();
		}
	}

	const int32 Total = Times.Num();
	const int32 Target = (MaxSamples > 0) ? MaxSamples : 500;

	TArray<FCounterSample> Samples;
	Samples.Reserve(Total);
	for (int32 i = 0; i < Total; ++i)
	{
		Samples.Add({ Times[i], Values[i] });
	}

	TArray<double> OutTimes;
	TArray<double> OutValues;
	TraceAnalysisCore::LTTBDownsample(Samples, Target, OutTimes, OutValues);

	FJsonDomBuilder::FArray TimesArr;
	FJsonDomBuilder::FArray ValuesArr;
	for (double Time : OutTimes)
	{
		TimesArr.Add(FMath::RoundToDouble(Time * 1000.0) / 1000.0);
	}
	for (double Value : OutValues)
	{
		ValuesArr.Add(Value);
	}

	FJsonDomBuilder::FObject Out;
	Out.Set(TEXT("metric"), Metric);
	// Echoed only when a filter is active; existing consumers depend on the unfiltered key set.
	if (!TagFilter.IsEmpty())
	{
		Out.Set(TEXT("tag_filter"), TagFilter);
	}
	Out.Set(TEXT("total_samples"), Total);
	Out.Set(TEXT("returned_samples"), OutTimes.Num());
	Out.Set(TEXT("times"), TimesArr);
	Out.Set(TEXT("values"), ValuesArr);
	return Out.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceMemoryGrowth(const FInsightsTraceSession& Session,
	const FString& Rule,
	double TimeA, double TimeB, double TimeC, double TimeD,
	const FString& TagFilter,
	bool bIncludeAllocs, bool bIncludeHeaps, bool bIncludeSwaps,
	int32 TopTagsN, int32 TopCallstacksPerTagN, int32 TimeoutMs,
	const FMemoryGrowthOptions& Options,
	bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsMemoryModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without memory analysis. Call trace_open again with include_memory=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasMemoryData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no memory data. Recapture with memory tracing enabled (e.g. -trace=memalloc,memtag, or the -trace=memory preset; can be combined with other channels like cpu).")).ToString<TCondensedJsonPrintPolicy>();
	}

	const EMemoryAllocKinds Kinds = MakeAllocKinds(bIncludeAllocs, bIncludeHeaps, bIncludeSwaps);
	if (Kinds == EMemoryAllocKinds::None)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoAllocKindsError).ToString<TCondensedJsonPrintPolicy>();
	}

	FMemoryGrowthResult Growth = Session.RunMemoryGrowthQuery(Rule, TimeA, TimeB, TimeC, TimeD, TagFilter, Kinds, TopTagsN, TopCallstacksPerTagN, TimeoutMs, Options);

	if (!Growth.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Growth.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray WarningsArr;
	for (const FString& Warning : Growth.Warnings)
	{
		WarningsArr.Add(Warning);
	}

	FJsonDomBuilder::FObject Out;
	Out.Set(TEXT("rule"), Growth.Rule)
		.Set(TEXT("time_a"), FMath::RoundToDouble(Growth.TimeA * 1000.0) / 1000.0)
		.Set(TEXT("time_b"), FMath::RoundToDouble(Growth.TimeB * 1000.0) / 1000.0)
		.Set(TEXT("time_c"), FMath::RoundToDouble(Growth.TimeC * 1000.0) / 1000.0)
		.Set(TEXT("time_d"), FMath::RoundToDouble(Growth.TimeD * 1000.0) / 1000.0)
		.Set(TEXT("total_growth_bytes"), static_cast<double>(Growth.TotalGrowthBytes))
		.Set(TEXT("alloc_count_grown"), static_cast<double>(Growth.AllocCountGrown))
		.Set(TEXT("warnings"), WarningsArr);
	// The new keys appear only when asked for, so the default answer keeps its existing key set.
	if (Growth.SymbolsPending != INDEX_NONE)
	{
		Out.Set(TEXT("symbols_pending"), Growth.SymbolsPending);
	}
	if (Growth.bHasLifetime)
	{
		Out.Set(TEXT("lifetime"), MakeLifetimeHistogramObject(Growth));
	}
	if (Growth.GroupBy == EMemoryGrowthGroupBy::Tag)
	{
		Out.Set(TEXT("tags"), MakeTagGrowthArray(Growth.Tags, Growth.bHasLifetime));
	}
	else
	{
		Out.Set(TEXT("group_by"), Growth.GroupBy == EMemoryGrowthGroupBy::RootHeap ? TEXT("root_heap") : TEXT("callstack"))
			.Set(TEXT("group_count"), Growth.GroupCount)
			.Set(TEXT("groups"), MakeGroupGrowthArray(Growth.Groups, Growth.GroupBy, Growth.bHasLifetime));
	}
	return Out.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceMemoryByPackage(const FInsightsTraceSession& Session, double Time, const FString& PackageFilter, int32 TopN, int32 TimeoutMs, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsMemoryModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without memory analysis. Call trace_open again with include_memory=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasMemoryData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no memory data. Recapture with memory tracing enabled (e.g. -trace=memalloc,memtag, or the -trace=memory preset; can be combined with other channels like cpu).")).ToString<TCondensedJsonPrintPolicy>();
	}

	const FPackageMemoryResult Result = Session.RunPackageMemoryQuery(Time, PackageFilter, TopN, TimeoutMs);

	if (!Result.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Result.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray PackagesArr;
	for (const FPackageMemory& Package : Result.Packages)
	{
		PackagesArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("package"), Package.Package)
			.Set(TEXT("bytes"), static_cast<double>(Package.Bytes))
			.Set(TEXT("alloc_count"), static_cast<double>(Package.AllocCount)));
	}

	FJsonDomBuilder::FArray WarningsArr;
	for (const FString& Warning : Result.Warnings)
	{
		WarningsArr.Add(Warning);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("time"), FMath::RoundToDouble(Result.TimeA * 1000.0) / 1000.0)
		.Set(TEXT("package_filter"), Result.PackageFilter)
		.Set(TEXT("total_bytes"), static_cast<double>(Result.TotalBytes))
		.Set(TEXT("total_mb"), FMath::RoundToDouble(static_cast<double>(Result.TotalBytes) / 1048576.0 * 1000.0) / 1000.0)
		.Set(TEXT("match_alloc_count"), static_cast<double>(Result.MatchAllocCount))
		.Set(TEXT("package_count"), static_cast<double>(Result.Packages.Num()))
		.Set(TEXT("warnings"), WarningsArr)
		.Set(TEXT("packages"), PackagesArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceMemoryByPackageSeries(const FInsightsTraceSession& Session, const FPackageSeriesRequest& Request, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsMemoryModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without memory analysis. Call trace_open again with include_memory=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasMemoryData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("This trace contains no memory data. Recapture with memory tracing enabled (e.g. -trace=memalloc,memtag, or the -trace=memory preset; can be combined with other channels like cpu).")).ToString<TCondensedJsonPrintPolicy>();
	}

	auto Fail = [&bOutIsError](const FString& Message)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Message).ToString<TCondensedJsonPrintPolicy>();
	};

	FPackageMemorySeriesParams Params;
	Params.PackageFilter = Request.PackageFilter;
	Params.TopN = Request.TopN;
	Params.SeriesTopN = Request.SeriesTopN;
	Params.TimeoutMs = Request.TimeoutMs;

	if (Request.GroupBy.Equals(TEXT("mount"), ESearchCase::IgnoreCase))
	{
		Params.Grouping = EPackageGrouping::Mount;
	}
	else if (!Request.GroupBy.IsEmpty() && !Request.GroupBy.Equals(TEXT("package"), ESearchCase::IgnoreCase))
	{
		return Fail(FString::Printf(TEXT("unknown group_by '%s'; expected 'package' or 'mount'"), *Request.GroupBy));
	}

	if (Request.Mode.Equals(TEXT("sampled"), ESearchCase::IgnoreCase))
	{
		Params.Mode = EPackageSeriesMode::Sampled;
	}
	else if (Request.Mode.Equals(TEXT("lifetime"), ESearchCase::IgnoreCase))
	{
		Params.Mode = EPackageSeriesMode::Lifetime;
	}
	else if (!Request.Mode.IsEmpty() && !Request.Mode.Equals(TEXT("auto"), ESearchCase::IgnoreCase))
	{
		return Fail(FString::Printf(TEXT("unknown mode '%s'; expected 'auto', 'lifetime' or 'sampled'"), *Request.Mode));
	}

	if (Request.ExplicitTimes.Num() > 0)
	{
		// RunPackageMemorySeriesQuery's interval mapping needs strictly ascending times.
		Params.Times = Request.ExplicitTimes;
		Params.Times.Sort();
		for (int32 Index = Params.Times.Num() - 1; Index > 0; --Index)
		{
			if (Params.Times[Index] == Params.Times[Index - 1])
			{
				Params.Times.RemoveAt(Index, EAllowShrinking::No);
			}
		}

		// The same ceiling the grid path enforces below. Explicit times skip the grid
		// arithmetic but size the output identically -- Times, TotalBytes, TotalAllocCounts
		// and every emitted curve are all per-sample -- so the bound has to apply here too.
		// Counted after the dedup, since duplicates cost the caller nothing.
		if (Params.Times.Num() > UE::InsightsMCP::MemoryDefaults::MaxSeriesSampleCount)
		{
			return Fail(FString::Printf(
				TEXT("%d sample times exceeds the %d-sample ceiling; pass fewer times"),
				Params.Times.Num(), UE::InsightsMCP::MemoryDefaults::MaxSeriesSampleCount));
		}
	}
	else
	{
		double TraceStart = 0.0;
		double TraceEnd = 0.0;
		if (!Session.GetMemoryTimeRange(TraceStart, TraceEnd))
		{
			return Fail(TEXT("could not determine the trace's memory time range"));
		}

		const double RangeStart = Request.TimeStart >= 0.0 ? Request.TimeStart : TraceStart;
		const double RangeEnd = Request.TimeEnd >= 0.0 ? Request.TimeEnd : TraceEnd;
		if (RangeEnd < RangeStart)
		{
			return Fail(FString::Printf(TEXT("time_end (%.3f) is before time_start (%.3f)"), RangeEnd, RangeStart));
		}

		const double GridStep = (Request.SampleStep <= 0.0 && Request.SampleCount <= 0)
			? UE::InsightsMCP::MemoryDefaults::SeriesSampleStep
			: Request.SampleStep;

		// Counted in double and bounds-checked before narrowing. FMath::FloorToInt32 is a raw
		// (int32) cast, so a fine enough sample_step over a long range (1e-6 over an hour is
		// already 3.6e9) would wrap to INT_MIN, and the FMath::Max(1, ...) below would turn
		// the ceiling error into a silent single sample at RangeStart. An infinite quotient
		// from a denormal step fails the same check.
		const double RequestedCount = GridStep > 0.0
			? FMath::FloorToDouble((RangeEnd - RangeStart) / GridStep) + 1.0
			: static_cast<double>(Request.SampleCount);

		if (RequestedCount > static_cast<double>(UE::InsightsMCP::MemoryDefaults::MaxSeriesSampleCount))
		{
			return Fail(FString::Printf(
				TEXT("%.0f samples exceeds the %d-sample ceiling; use a coarser sample_step, a smaller range, or an explicit times list within that ceiling"),
				RequestedCount, UE::InsightsMCP::MemoryDefaults::MaxSeriesSampleCount));
		}

		const int32 Count = FMath::Max(1, static_cast<int32>(RequestedCount));

		Params.Times.Reserve(Count);
		if (Count == 1)
		{
			Params.Times.Add(RangeStart);
		}
		else
		{
			const double Step = GridStep > 0.0 ? GridStep : (RangeEnd - RangeStart) / (Count - 1);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Params.Times.Add(RangeStart + Step * Index);
			}
		}
	}

	const FPackageMemorySeriesResult Result = Session.RunPackageMemorySeriesQuery(Params);
	if (!Result.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Result.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	auto RoundMs = [](double Seconds) { return FMath::RoundToDouble(Seconds * 1000.0) / 1000.0; };
	auto ToMb = [](uint64 Bytes) { return FMath::RoundToDouble(static_cast<double>(Bytes) / 1048576.0 * 1000.0) / 1000.0; };

	FJsonDomBuilder::FArray TimesArr;
	for (double Time : Result.Times)
	{
		TimesArr.Add(RoundMs(Time));
	}

	FJsonDomBuilder::FArray TotalBytesArr;
	for (uint64 Bytes : Result.TotalBytes)
	{
		TotalBytesArr.Add(static_cast<double>(Bytes));
	}

	FJsonDomBuilder::FArray TotalAllocCountsArr;
	for (uint64 Count : Result.TotalAllocCounts)
	{
		TotalAllocCountsArr.Add(static_cast<double>(Count));
	}

	FJsonDomBuilder::FArray GroupsArr;
	for (const FPackageMemoryGroupSeries& Group : Result.Groups)
	{
		FJsonDomBuilder::FObject GroupObj = FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Group.Name)
			.Set(TEXT("peak_bytes"), static_cast<double>(Group.PeakBytes))
			.Set(TEXT("peak_mb"), ToMb(Group.PeakBytes))
			.Set(TEXT("peak_time"), RoundMs(Group.PeakTime))
			.Set(TEXT("peak_alloc_count"), static_cast<double>(Group.PeakAllocCount))
			.Set(TEXT("has_series"), Group.bHasSeries);

		if (Group.bHasSeries)
		{
			FJsonDomBuilder::FArray BytesArr;
			for (uint64 Bytes : Group.Bytes)
			{
				BytesArr.Add(static_cast<double>(Bytes));
			}
			GroupObj.Set(TEXT("bytes"), BytesArr);
		}
		GroupsArr.Add(GroupObj);
	}

	FJsonDomBuilder::FArray WarningsArr;
	for (const FString& Warning : Result.Warnings)
	{
		WarningsArr.Add(Warning);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("package_filter"), Result.PackageFilter)
		.Set(TEXT("group_by"), Result.Grouping == EPackageGrouping::Mount ? TEXT("mount") : TEXT("package"))
		.Set(TEXT("mode"), Result.Mode == EPackageSeriesMode::Sampled ? TEXT("sampled") : TEXT("lifetime"))
		.Set(TEXT("sample_count"), static_cast<double>(Result.Times.Num()))
		.Set(TEXT("time_start"), RoundMs(Result.Times.Num() > 0 ? Result.Times[0] : 0.0))
		.Set(TEXT("time_end"), RoundMs(Result.Times.Num() > 0 ? Result.Times.Last() : 0.0))
		.Set(TEXT("peak_time"), RoundMs(Result.PeakTotalTime))
		.Set(TEXT("peak_bytes"), static_cast<double>(Result.PeakTotalBytes))
		.Set(TEXT("peak_mb"), ToMb(Result.PeakTotalBytes))
		.Set(TEXT("group_count"), static_cast<double>(Result.GroupCount))
		.Set(TEXT("scanned_alloc_count"), static_cast<double>(Result.ScannedAllocCount))
		.Set(TEXT("matched_alloc_count"), static_cast<double>(Result.MatchedAllocCount))
		.Set(TEXT("elapsed_ms"), FMath::RoundToDouble(Result.ElapsedSeconds * 1000.0))
		.Set(TEXT("times"), TimesArr)
		.Set(TEXT("total_bytes"), TotalBytesArr)
		.Set(TEXT("total_alloc_counts"), TotalAllocCountsArr)
		.Set(TEXT("warnings"), WarningsArr)
		.Set(TEXT("groups"), GroupsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceAssetLoadRequests(const FInsightsTraceSession& Session,
	double StartTime, double EndTime, int32 TopN, const FString& SortBy,
	const FString& PackageNameFilter, int32 MaxPackagesPerRequest,
	bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	if (!Session.IsAssetLoadingModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"),
			TEXT("Asset-loading data not enabled. Reopen with trace_open include_asset_loading=true."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	// Mode was requested, but the trace itself carried no asset-load events (e.g. captured
	// without the loadtime channel). Return a distinct error rather than an empty result so
	// the caller can tell "no data in this window" apart from "channel never captured".
	if (!Session.HasAssetLoadingData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"),
			TEXT("This trace contains no asset-loading data (the loadtime channel was not captured). Re-record the trace with -trace=...,loadtime to capture asset-load requests."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	const FAssetLoadRequestResult Result = Session.GetAssetLoadRequests(
		StartTime, EndTime, TopN, SortBy, PackageNameFilter, MaxPackagesPerRequest);

	FJsonDomBuilder::FArray RequestsArr;
	for (const FAssetLoadRequest& Req : Result.Requests)
	{
		// A request that never finished has no duration: -1 and unterminated true, as trace_regions reports an open
		// region (inf is not JSON).
		FJsonDomBuilder::FObject RequestJson;
		RequestJson
			.Set(TEXT("id"), static_cast<double>(Req.Id))
			.Set(TEXT("name"), Req.Name)
			.Set(TEXT("start_time"), FMath::RoundToDouble(Req.StartTime * 1000.0) / 1000.0)
			.Set(TEXT("duration_ms"), Req.bUnterminated ? -1.0 : FMath::RoundToDouble(Req.Duration * 1000.0 * 1000.0) / 1000.0)
			.Set(TEXT("unterminated"), Req.bUnterminated)
			.Set(TEXT("package_count"), static_cast<double>(Req.PackageCount))
			.Set(TEXT("serialized_size"), static_cast<double>(Req.SerializedSize))
			.Set(TEXT("first_package"), Req.FirstPackage);

		// Per-package detail only when asked for: an empty packages array would say nothing.
		if (MaxPackagesPerRequest > 0)
		{
			FJsonDomBuilder::FArray PackagesArr;
			for (const FAssetLoadPackage& Pkg : Req.Packages)
			{
				PackagesArr.Add(FJsonDomBuilder::FObject()
					.Set(TEXT("name"), Pkg.Name)
					.Set(TEXT("serialized_size"), static_cast<double>(Pkg.SerializedSize)));
			}
			RequestJson.Set(TEXT("packages"), PackagesArr);
		}
		RequestsArr.Add(RequestJson);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("start_time"), FMath::RoundToDouble(StartTime * 1000.0) / 1000.0)
		.Set(TEXT("end_time"), FMath::RoundToDouble(EndTime * 1000.0) / 1000.0)
		.Set(TEXT("sort_by"), SortBy)
		.Set(TEXT("package_name_filter"), PackageNameFilter)
		.Set(TEXT("total_matched"), Result.TotalMatched)
		.Set(TEXT("returned"), Result.Requests.Num())
		.Set(TEXT("requests"), RequestsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetStats(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, int32 TopN, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetStatsResult Stats = Session.GetNetStats(ConnectionIndex, Mode, TopN);
	if (!Stats.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Stats.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray GameInstancesArr;
	for (const FNetGameInstanceInfo& GameInstance : Stats.GameInstances)
	{
		GameInstancesArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("index"), static_cast<double>(GameInstance.Index))
			.Set(TEXT("name"), GameInstance.Name)
			.Set(TEXT("is_server"), GameInstance.bIsServer)
			.Set(TEXT("is_iris"), GameInstance.bIsIrisReplication));
	}

	FJsonDomBuilder::FArray ConnectionsArr;
	for (const FNetConnectionInfo& Connection : Stats.Connections)
	{
		ConnectionsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("index"), static_cast<double>(Connection.Index))
			.Set(TEXT("game_instance_index"), static_cast<double>(Connection.GameInstanceIndex))
			.Set(TEXT("name"), Connection.Name)
			.Set(TEXT("address"), Connection.Address)
			.Set(TEXT("has_incoming"), Connection.bHasIncoming)
			.Set(TEXT("has_outgoing"), Connection.bHasOutgoing)
			.Set(TEXT("incoming_packets"), static_cast<double>(Connection.IncomingPacketCount))
			.Set(TEXT("outgoing_packets"), static_cast<double>(Connection.OutgoingPacketCount)));
	}

	FJsonDomBuilder::FArray EventsArr;
	for (const FNetEventTypeStat& EventType : Stats.TopEventTypes)
	{
		EventsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), EventType.Name)
			.Set(TEXT("instance_count"), static_cast<double>(EventType.InstanceCount))
			.Set(TEXT("total_bits"), static_cast<double>(EventType.TotalBits))
			.Set(TEXT("total_bytes"), static_cast<double>(EventType.TotalBits) / 8.0)
			.Set(TEXT("max_bits"), static_cast<double>(EventType.MaxBits)));
	}

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("net_trace_version"), static_cast<double>(Stats.NetTraceVersion))
		.Set(TEXT("game_instances"), GameInstancesArr)
		.Set(TEXT("connections"), ConnectionsArr);

	if (Stats.bHasSelection)
	{
		Json.Set(TEXT("selection"), FJsonDomBuilder::FObject()
			.Set(TEXT("connection_index"), static_cast<double>(Stats.SelectedConnectionIndex))
			.Set(TEXT("mode"), Stats.SelectedMode)
			.Set(TEXT("packet_count"), static_cast<double>(Stats.SelectedPacketCount))
			.Set(TEXT("wire_bytes"), static_cast<double>(Stats.SelectedWireBytes))
			.Set(TEXT("content_bits"), static_cast<double>(Stats.SelectedContentBits))
			.Set(TEXT("content_bytes"), static_cast<double>(Stats.SelectedContentBits) / 8.0));
	}
	else
	{
		Json.Set(TEXT("selection"), nullptr);
	}

	return Json
		.Set(TEXT("top_events"), EventsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetHitches(const FInsightsTraceSession& Session, const FString& Mode, double BinMs, int32 TopPacketsN, int32 TopWriteEventsN, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetHitchesResult Hitches = Session.GetNetHitches(Mode, BinMs, TopPacketsN, TopWriteEventsN);
	if (!Hitches.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Hitches.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray ConnectionsArr;
	for (const FNetConnectionHitches& ConnectionHitches : Hitches.Connections)
	{
		FJsonDomBuilder::FArray SpikesArr;
		for (const FNetPacketSpike& Spike : ConnectionHitches.TopPackets)
		{
			SpikesArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("time"), FMath::RoundToDouble(Spike.Time * 1000.0) / 1000.0)
				.Set(TEXT("sequence"), static_cast<double>(Spike.Sequence))
				.Set(TEXT("wire_bytes"), static_cast<double>(Spike.WireBytes))
				.Set(TEXT("content_bits"), static_cast<double>(Spike.ContentBits))
				.Set(TEXT("delivery"), Spike.Delivery));
		}

		FJsonDomBuilder::FArray WindowsArr;
		for (const FNetBandwidthWindow& PeakWindow : ConnectionHitches.PeakWindows)
		{
			WindowsArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("start"), FMath::RoundToDouble(PeakWindow.StartTime * 1000.0) / 1000.0)
				.Set(TEXT("end"), FMath::RoundToDouble(PeakWindow.EndTime * 1000.0) / 1000.0)
				.Set(TEXT("bytes"), static_cast<double>(PeakWindow.Bytes))
				.Set(TEXT("bytes_per_sec"), FMath::RoundToDouble(PeakWindow.BytesPerSec))
				.Set(TEXT("packets"), static_cast<double>(PeakWindow.PacketCount)));
		}

		FJsonDomBuilder::FArray WriteEventsArr;
		for (const FNetEventTypeStat& WriteEvent : ConnectionHitches.TopWriteEvents)
		{
			WriteEventsArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), WriteEvent.Name)
				.Set(TEXT("instance_count"), static_cast<double>(WriteEvent.InstanceCount))
				.Set(TEXT("max_bits"), static_cast<double>(WriteEvent.MaxBits))
				.Set(TEXT("total_bytes"), static_cast<double>(WriteEvent.TotalBits) / 8.0));
		}

		ConnectionsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("index"), static_cast<double>(ConnectionHitches.ConnectionIndex))
			.Set(TEXT("game_instance_index"), static_cast<double>(ConnectionHitches.GameInstanceIndex))
			.Set(TEXT("name"), ConnectionHitches.Name)
			.Set(TEXT("address"), ConnectionHitches.Address)
			.Set(TEXT("packet_count"), static_cast<double>(ConnectionHitches.PacketCount))
			.Set(TEXT("wire_bytes"), static_cast<double>(ConnectionHitches.WireBytes))
			.Set(TEXT("size_bytes"), FJsonDomBuilder::FObject()
				.Set(TEXT("p50"), static_cast<double>(ConnectionHitches.P50Bytes))
				.Set(TEXT("p95"), static_cast<double>(ConnectionHitches.P95Bytes))
				.Set(TEXT("p99"), static_cast<double>(ConnectionHitches.P99Bytes))
				.Set(TEXT("max"), static_cast<double>(ConnectionHitches.MaxBytes))
				.Set(TEXT("avg"), FMath::RoundToDouble(ConnectionHitches.AvgBytes * 100.0) / 100.0))
			.Set(TEXT("dropped"), static_cast<double>(ConnectionHitches.DroppedCount))
			.Set(TEXT("unknown_delivery"), static_cast<double>(ConnectionHitches.UnknownCount))
			.Set(TEXT("top_packets"), SpikesArr)
			.Set(TEXT("peak_windows"), WindowsArr)
			.Set(TEXT("top_write_events"), WriteEventsArr));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("net_trace_version"), static_cast<double>(Hitches.NetTraceVersion))
		.Set(TEXT("mode"), Hitches.Mode)
		.Set(TEXT("bin_ms"), Hitches.BinMs)
		.Set(TEXT("connections"), ConnectionsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetObjectCosts(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, int32 TopN, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetObjectCostsResult Costs = Session.GetNetObjectCosts(ConnectionIndex, Mode, TopN);
	if (!Costs.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Costs.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray ClassesArr;
	for (const FNetTypeStat& TypeStat : Costs.Types)
	{
		const double AvgWriteBytes = (TypeStat.WriteCount > 0) ? (static_cast<double>(TypeStat.WriteBits) / 8.0 / TypeStat.WriteCount) : 0.0;
		ClassesArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), TypeStat.Name)
			.Set(TEXT("write_count"), static_cast<double>(TypeStat.WriteCount))
			.Set(TEXT("write_bytes"), static_cast<double>(TypeStat.WriteBits) / 8.0)
			.Set(TEXT("write_bits"), static_cast<double>(TypeStat.WriteBits))
			.Set(TEXT("waste_bytes"), static_cast<double>(TypeStat.WriteWasteBits) / 8.0)
			.Set(TEXT("poll_count"), static_cast<double>(TypeStat.PollCount))
			.Set(TEXT("avg_write_bytes"), FMath::RoundToDouble(AvgWriteBytes * 100.0) / 100.0));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("net_trace_version"), static_cast<double>(Costs.NetTraceVersion))
		.Set(TEXT("mode"), Costs.Mode)
		.Set(TEXT("connection_index"), static_cast<double>(Costs.ConnectionIndex))
		.Set(TEXT("packet_count"), static_cast<double>(Costs.PacketCount))
		.Set(TEXT("classes"), ClassesArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetHugeObjects(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, int32 TopN, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetHugeObjectsResult HugeObjects = Session.GetNetHugeObjects(ConnectionIndex, Mode, TopN);
	if (!HugeObjects.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), HugeObjects.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray ObjectsArr;
	for (const FNetHugeObjectStat& HugeObject : HugeObjects.Objects)
	{
		FJsonDomBuilder::FArray NetIdsArr;
		for (uint64 NetId : HugeObject.SampleNetIds)
		{
			NetIdsArr.Add(static_cast<double>(NetId));
		}
		ObjectsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), HugeObject.Name)
			.Set(TEXT("huge_event_count"), static_cast<double>(HugeObject.HugeEventCount))
			.Set(TEXT("huge_bytes"), static_cast<double>(HugeObject.HugeBits) / 8.0)
			.Set(TEXT("max_bytes"), static_cast<double>(HugeObject.MaxBits) / 8.0)
			.Set(TEXT("distinct_net_ids"), HugeObject.DistinctNetIds)
			.Set(TEXT("sample_net_ids"), NetIdsArr));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("net_trace_version"), static_cast<double>(HugeObjects.NetTraceVersion))
		.Set(TEXT("mode"), HugeObjects.Mode)
		.Set(TEXT("connection_index"), static_cast<double>(HugeObjects.ConnectionIndex))
		.Set(TEXT("packet_count"), static_cast<double>(HugeObjects.PacketCount))
		.Set(TEXT("total_huge_events"), static_cast<double>(HugeObjects.TotalHugeEvents))
		.Set(TEXT("total_huge_bytes"), static_cast<double>(HugeObjects.TotalHugeBits) / 8.0)
		.Set(TEXT("unattributed_huge_events"), static_cast<double>(HugeObjects.UnattributedHugeEvents))
		.Set(TEXT("objects"), ObjectsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetHugeObjectBreakdown(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, int32 TopTypesN, int32 TopComponentsN, int32 Depth, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetHugeBreakdownResult Breakdown = Session.GetNetHugeObjectBreakdown(ConnectionIndex, Mode, TopTypesN, TopComponentsN, Depth);
	if (!Breakdown.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Breakdown.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray TypesArr;
	for (const FNetHugeTypeBreakdown& TypeBreakdown : Breakdown.Types)
	{
		const double TypeBytes = static_cast<double>(TypeBreakdown.TotalBits) / 8.0;
		FJsonDomBuilder::FArray CompArr;
		for (const FNetHugeComponentStat& ComponentStat : TypeBreakdown.Components)
		{
			const double CompBytes = static_cast<double>(ComponentStat.Bits) / 8.0;
			const double Pct = (TypeBreakdown.TotalBits > 0) ? (100.0 * ComponentStat.Bits / TypeBreakdown.TotalBits) : 0.0;
			CompArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), ComponentStat.Name)
				.Set(TEXT("bytes"), CompBytes)
				.Set(TEXT("count"), static_cast<double>(ComponentStat.Count))
				.Set(TEXT("pct"), FMath::RoundToDouble(Pct * 10.0) / 10.0));
		}
		TypesArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), TypeBreakdown.ObjectName)
			.Set(TEXT("huge_instance_count"), static_cast<double>(TypeBreakdown.HugeInstanceCount))
			.Set(TEXT("total_bytes"), TypeBytes)
			.Set(TEXT("components"), CompArr));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("net_trace_version"), static_cast<double>(Breakdown.NetTraceVersion))
		.Set(TEXT("mode"), Breakdown.Mode)
		.Set(TEXT("connection_index"), static_cast<double>(Breakdown.ConnectionIndex))
		.Set(TEXT("packet_count"), static_cast<double>(Breakdown.PacketCount))
		.Set(TEXT("depth"), Depth)
		.Set(TEXT("logical_huge_objects"), static_cast<double>(Breakdown.LogicalHugeObjects))
		.Set(TEXT("types"), TypesArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetEventTimeline(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, const FString& Filter, double BinSeconds, int32 TopTypesN, bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.IsNetModeEnabled())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.")).ToString<TCondensedJsonPrintPolicy>();
	}
	if (!Session.HasNetData())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), NoNetDataError).ToString<TCondensedJsonPrintPolicy>();
	}

	FNetEventTimelineResult Timeline = Session.GetNetEventTimeline(ConnectionIndex, Mode, Filter, BinSeconds, TopTypesN);
	if (!Timeline.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Timeline.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray TypesArr;
	for (const FNetEventTypeStat& TypeStat : Timeline.Types)
	{
		TypesArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), TypeStat.Name)
			.Set(TEXT("instance_count"), static_cast<double>(TypeStat.InstanceCount))
			.Set(TEXT("total_bytes"), static_cast<double>(TypeStat.TotalBits) / 8.0)
			.Set(TEXT("max_bytes"), static_cast<double>(TypeStat.MaxBits) / 8.0));
	}

	FJsonDomBuilder::FArray BinsArr;
	const double BinSecondsUsed = (Timeline.BinSeconds > 0.0) ? Timeline.BinSeconds : 1.0;
	for (const FNetEventTimelineBin& B : Timeline.Bins)
	{
		const double Bytes = static_cast<double>(B.Bits) / 8.0;
		BinsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("start"), FMath::RoundToDouble(B.StartTime * 1000.0) / 1000.0)
			.Set(TEXT("count"), static_cast<double>(B.Count))
			.Set(TEXT("bytes"), Bytes)
			.Set(TEXT("bytes_per_sec"), FMath::RoundToDouble(Bytes / BinSecondsUsed)));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("net_trace_version"), static_cast<double>(Timeline.NetTraceVersion))
		.Set(TEXT("mode"), Timeline.Mode)
		.Set(TEXT("connection_index"), static_cast<double>(Timeline.ConnectionIndex))
		.Set(TEXT("packet_count"), static_cast<double>(Timeline.PacketCount))
		.Set(TEXT("filter"), Timeline.Filter)
		.Set(TEXT("bin_seconds"), Timeline.BinSeconds)
		.Set(TEXT("start_time"), FMath::RoundToDouble(Timeline.StartTime * 1000.0) / 1000.0)
		.Set(TEXT("end_time"), FMath::RoundToDouble(Timeline.EndTime * 1000.0) / 1000.0)
		.Set(TEXT("total_count"), static_cast<double>(Timeline.TotalCount))
		.Set(TEXT("total_bytes"), static_cast<double>(Timeline.TotalBits) / 8.0)
		.Set(TEXT("types"), TypesArr)
		.Set(TEXT("bins"), BinsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

namespace
{
	// The not-loaded / not-enabled / no-data preconditions shared by the net tools.
	bool CheckNetSession(const FInsightsTraceSession& Session, FString& OutErrorJson)
	{
		const TCHAR* Error = nullptr;
		if (!Session.IsLoaded())
		{
			Error = TEXT("No trace loaded. Use trace_open first.");
		}
		else if (!Session.IsNetModeEnabled())
		{
			Error = TEXT("Trace was opened without net analysis. Call trace_open again with include_net=true.");
		}
		else if (!Session.HasNetData())
		{
			Error = NoNetDataError;
		}
		if (Error)
		{
			OutErrorJson = FJsonDomBuilder::FObject().Set(TEXT("error"), Error).ToString<TCondensedJsonPrintPolicy>();
		}
		return Error == nullptr;
	}

	// Waste / Total in percent with one decimal, as the Network Waste view shows it; the field is left out when Total is 0.
	void SetWastePct(FJsonDomBuilder::FObject& Json, const TCHAR* Field, uint64 Waste, uint64 Total)
	{
		if (Total > 0)
		{
			Json.Set(Field, FMath::RoundToDouble(1000.0 * static_cast<double>(Waste) / static_cast<double>(Total)) / 10.0);
		}
	}

	FJsonDomBuilder::FObject MakeNetWasteJson(const FNetWasteTypeStat& Stat)
	{
		FJsonDomBuilder::FObject Json;
		Json.Set(TEXT("name"), Stat.Name)
			.Set(TEXT("poll_count"), static_cast<double>(Stat.PollCount))
			.Set(TEXT("poll_waste_count"), static_cast<double>(Stat.PollWasteCount))
			.Set(TEXT("write_count"), static_cast<double>(Stat.WriteCount))
			.Set(TEXT("write_waste_count"), static_cast<double>(Stat.WriteWasteCount))
			.Set(TEXT("write_bytes"), static_cast<double>((Stat.WriteBits + 7) / 8))
			.Set(TEXT("write_waste_bytes"), static_cast<double>((Stat.WriteWasteBits + 7) / 8));
		SetWastePct(Json, TEXT("poll_waste_pct"), Stat.PollWasteCount, Stat.PollCount);
		SetWastePct(Json, TEXT("send_waste_pct"), Stat.WriteWasteCount, Stat.WriteCount);
		SetWastePct(Json, TEXT("bandwidth_waste_pct"), Stat.WriteWasteBits, Stat.WriteBits);
		return Json;
	}

	FJsonDomBuilder::FArray MakeNetReplicationOwnersJson(const TArray<FNetReplicationOwnerStat>& Owners)
	{
		FJsonDomBuilder::FArray OwnersArr;
		for (const FNetReplicationOwnerStat& Owner : Owners)
		{
			FJsonDomBuilder::FArray MembersArr;
			for (const FNetReplicationMemberStat& Member : Owner.Members)
			{
				const double AvgBytes = Member.Count > 0 ? static_cast<double>(Member.TotalBits) / 8.0 / static_cast<double>(Member.Count) : 0.0;
				MembersArr.Add(FJsonDomBuilder::FObject()
					.Set(TEXT("name"), Member.Name)
					.Set(TEXT("count"), static_cast<double>(Member.Count))
					.Set(TEXT("total_bytes"), static_cast<double>(Member.TotalBits) / 8.0)
					.Set(TEXT("max_bytes"), static_cast<double>(Member.MaxBits) / 8.0)
					.Set(TEXT("avg_bytes"), FMath::RoundToDouble(AvgBytes * 100.0) / 100.0)
					.Set(TEXT("pct_of_type"), Owner.TotalBits > 0 ? FMath::RoundToDouble(1000.0 * static_cast<double>(Member.TotalBits) / static_cast<double>(Owner.TotalBits)) / 10.0 : 0.0));
			}
			OwnersArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("name"), Owner.Name)
				.Set(TEXT("protocol_id"), static_cast<double>(Owner.TypeId))
				.Set(TEXT("count"), static_cast<double>(Owner.Count))
				.Set(TEXT("total_bytes"), static_cast<double>(Owner.TotalBits) / 8.0)
				.Set(TEXT("members"), MembersArr));
		}
		return OwnersArr;
	}
}

FString TraceNetWaste(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, const FString& SortBy, int32 TopN, const FString& PropertyType, bool& bOutIsError)
{
	bOutIsError = false;

	FString ErrorJson;
	if (!CheckNetSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	FNetWasteResult Waste = Session.GetNetWaste(ConnectionIndex, Mode, SortBy, TopN, PropertyType);
	if (!Waste.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Waste.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray TypesArr;
	for (const FNetWasteTypeStat& Stat : Waste.Types)
	{
		TypesArr.Add(MakeNetWasteJson(Stat));
	}

	FJsonDomBuilder::FObject Totals = MakeNetWasteJson(Waste.Totals);
	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("net_trace_version"), static_cast<double>(Waste.NetTraceVersion))
		.Set(TEXT("mode"), Waste.Mode)
		.Set(TEXT("scope"), Waste.ConnectionIndex >= 0 ? TEXT("connection") : TEXT("all_connections"))
		.Set(TEXT("connection_count"), static_cast<double>(Waste.ConnectionCount))
		.Set(TEXT("packet_count"), static_cast<double>(Waste.PacketCount))
		.Set(TEXT("sort_by"), Waste.SortBy)
		.Set(TEXT("totals"), Totals)
		.Set(TEXT("types"), TypesArr);
	if (Waste.ConnectionIndex >= 0)
	{
		Json.Set(TEXT("connection_index"), static_cast<double>(Waste.ConnectionIndex));
	}
	if (Waste.Types.IsEmpty())
	{
		Json.Set(TEXT("note"), TEXT("The trace has no Iris type stats for these frames. They are traced by a process that replicates with Iris while NetTrace is on (-NetTrace=<level>), usually the server."));
	}
	if (!Waste.PropertyType.IsEmpty())
	{
		FJsonDomBuilder::FArray PropertiesArr;
		for (const FNetWastePropertyStat& Property : Waste.Properties)
		{
			PropertiesArr.Add(FJsonDomBuilder::FObject()
				.Set(TEXT("state"), Property.State)
				.Set(TEXT("property"), Property.Property)
				.Set(TEXT("poll_count"), static_cast<double>(Property.PollCount)));
		}
		Json.Set(TEXT("type"), Waste.PropertyType)
			.Set(TEXT("properties"), PropertiesArr);
		if (!Waste.bPropertyTypeFound)
		{
			Json.Set(TEXT("properties_note"), TEXT("No type-stats category has this name. Use a name from types (top_n 0 lists all)."));
		}
		else if (Waste.Properties.IsEmpty())
		{
			Json.Set(TEXT("properties_note"), TEXT("No property poll counts for this type. Capture with net.Iris.Stats.RecordPropertyPollStats=1 to record them."));
		}
	}
	return Json.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceNetReplicationBreakdown(const FInsightsTraceSession& Session, int32 ConnectionIndex, const FString& Mode, const FString& Filter, int32 TopOwnersN, int32 TopMembersN, bool& bOutIsError)
{
	bOutIsError = false;

	FString ErrorJson;
	if (!CheckNetSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	FNetReplicationBreakdownResult Breakdown = Session.GetNetReplicationBreakdown(ConnectionIndex, Mode, Filter, TopOwnersN, TopMembersN);
	if (!Breakdown.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Breakdown.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("net_trace_version"), static_cast<double>(Breakdown.NetTraceVersion))
		.Set(TEXT("mode"), Breakdown.Mode)
		.Set(TEXT("connection_index"), static_cast<double>(Breakdown.ConnectionIndex))
		.Set(TEXT("packet_count"), static_cast<double>(Breakdown.PacketCount))
		.Set(TEXT("filter"), Breakdown.Filter)
		.Set(TEXT("property_bytes"), static_cast<double>(Breakdown.PropertyBits) / 8.0)
		.Set(TEXT("rpc_bytes"), static_cast<double>(Breakdown.RPCBits) / 8.0)
		.Set(TEXT("object_types"), MakeNetReplicationOwnersJson(Breakdown.ObjectTypes))
		.Set(TEXT("rpcs"), MakeNetReplicationOwnersJson(Breakdown.RPCs));
	// Properties are found only through the Iris replication-state scopes, so a trace from the legacy replication system gives RPCs only.
	if (Breakdown.PropertyBits == 0)
	{
		Json.Set(TEXT("note"), TEXT("No Iris replication states (<Type>_State scopes) in these packets, so there is no property breakdown. Traces from the legacy replication system give RPCs only. For legacy property costs use trace_net_event_timeline with a property name as the filter."));
	}
	return Json.ToString<TCondensedJsonPrintPolicy>();
}

namespace
{
	double RoundVerseValue(double Ms)
	{
		return FMath::RoundToDouble(Ms * 1000.0) / 1000.0;
	}

	// The not-loaded / not-enabled / no-data preconditions shared by the Verse tools.
	bool CheckVerseSession(const FInsightsTraceSession& Session, FString& OutErrorJson)
	{
		const TCHAR* Error = nullptr;
		if (!Session.IsLoaded())
		{
			Error = TEXT("No trace loaded. Use trace_open first.");
		}
		else if (!Session.IsVerseModeEnabled())
		{
			Error = UE::InsightsMCP::VerseErrors::NotEnabled;
		}
		else if (!Session.HasVerseData())
		{
			Error = UE::InsightsMCP::VerseErrors::NoSamples;
		}
		if (Error != nullptr)
		{
			OutErrorJson = FJsonDomBuilder::FObject().Set(TEXT("error"), Error).ToString<TCondensedJsonPrintPolicy>();
			return false;
		}
		return true;
	}

	FJsonDomBuilder::FArray VerseCallTreeArray(const TArray<FVerseCallTreeEntry>& Entries)
	{
		FJsonDomBuilder::FArray Arr;
		for (const FVerseCallTreeEntry& Entry : Entries)
		{
			FJsonDomBuilder::FObject EntryObject;
			EntryObject
				.Set(TEXT("name"), Entry.Name)
				.Set(TEXT("file"), Entry.File)
				.Set(TEXT("definition_line"), static_cast<double>(Entry.DefinitionLine))
				.Set(TEXT("count"), static_cast<double>(Entry.Count))
				.Set(TEXT("inclusive_ms"), RoundVerseValue(Entry.InclusiveMs));
			if (!Entry.CallLines.IsEmpty())
			{
				FJsonDomBuilder::FArray CallLinesArr;
				for (const FVerseCallLine& CallLine : Entry.CallLines)
				{
					CallLinesArr.Add(FJsonDomBuilder::FObject()
						.Set(TEXT("line"), static_cast<double>(CallLine.Line))
						.Set(TEXT("samples"), static_cast<double>(CallLine.SampleCount)));
				}
				EntryObject.Set(TEXT("call_lines"), CallLinesArr);
			}
			Arr.Add(EntryObject);
		}
		return Arr;
	}
}

FString TraceVerseSummary(const FInsightsTraceSession& Session, double StartTime, double EndTime, int32 TopN, const FString& SortBy, const FString& Filter, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckVerseSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FVerseSummaryResult Summary = Session.GetVerseSummary(StartTime, EndTime, TopN, SortBy, Filter);
	if (!Summary.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Summary.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray FunctionsArr;
	for (const FVerseFunctionStat& Stat : Summary.Functions)
	{
		FunctionsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("name"), Stat.Name)
			.Set(TEXT("file"), Stat.File)
			.Set(TEXT("definition_line"), static_cast<double>(Stat.DefinitionLine))
			.Set(TEXT("count"), static_cast<double>(Stat.InstanceCount))
			.Set(TEXT("total_inclusive_ms"), RoundVerseValue(Stat.TotalInclusiveMs))
			.Set(TEXT("total_exclusive_ms"), RoundVerseValue(Stat.TotalExclusiveMs))
			.Set(TEXT("max_inclusive_ms"), RoundVerseValue(Stat.MaxInclusiveMs))
			.Set(TEXT("avg_inclusive_ms"), RoundVerseValue(Stat.AvgInclusiveMs))
			.Set(TEXT("bytecode_samples"), static_cast<double>(Stat.BytecodeSampleCount))
			.Set(TEXT("native_samples"), static_cast<double>(Stat.NativeSampleCount)));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("start_time"), RoundVerseValue(Summary.StartTime))
		.Set(TEXT("end_time"), RoundVerseValue(Summary.EndTime))
		.Set(TEXT("sample_count"), static_cast<double>(Summary.SampleCount))
		.Set(TEXT("bytecode_samples"), static_cast<double>(Summary.BytecodeSampleCount))
		.Set(TEXT("native_samples"), static_cast<double>(Summary.NativeSampleCount))
		.Set(TEXT("function_count"), Summary.FunctionCount)
		.Set(TEXT("returned"), Summary.Functions.Num())
		.Set(TEXT("note"), TEXT("Times are sampling estimates. A sample ends at its own time and reaches back to the previous sample while its context keeps running Verse, so a sample taken when a long native call returns covers the call. After the context re-enters Verse, its first sample reaches back to that entry or one sampler sleep (about a millisecond), whichever is earlier, but not past the previous sample; time outside Verse stays empty. In older traces (no RunningSince field), a sample spans 1 ms either side, split at the midpoint with a closer neighbour. exclusive_ms is the time in a function's own bytecode and native samples."))
		.Set(TEXT("functions"), FunctionsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceVerseCallTree(const FInsightsTraceSession& Session, const FString& FunctionName, const FString& File, int32 DefinitionLine, double StartTime, double EndTime, int32 TopN, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckVerseSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FVerseCallTreeResult Tree = Session.GetVerseCallTree(FunctionName, File, DefinitionLine, StartTime, EndTime, TopN);
	if (!Tree.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Tree.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("function"), Tree.Function)
		.Set(TEXT("file"), Tree.File)
		.Set(TEXT("definition_line"), static_cast<double>(Tree.DefinitionLine))
		.Set(TEXT("candidate_count"), Tree.CandidateCount)
		.Set(TEXT("start_time"), RoundVerseValue(Tree.StartTime))
		.Set(TEXT("end_time"), RoundVerseValue(Tree.EndTime))
		.Set(TEXT("count"), static_cast<double>(Tree.Count))
		.Set(TEXT("inclusive_ms"), RoundVerseValue(Tree.InclusiveMs))
		.Set(TEXT("exclusive_ms"), RoundVerseValue(Tree.ExclusiveMs))
		.Set(TEXT("bytecode_samples"), static_cast<double>(Tree.BytecodeSampleCount))
		.Set(TEXT("native_samples"), static_cast<double>(Tree.NativeSampleCount))
		.Set(TEXT("callers"), VerseCallTreeArray(Tree.Callers))
		.Set(TEXT("callees"), VerseCallTreeArray(Tree.Callees))
		.Set(TEXT("candidates"), VerseCallTreeArray(Tree.Candidates))
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceVerseTimeline(const FInsightsTraceSession& Session, double StartTime, double EndTime, double BinSeconds, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckVerseSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FVerseTimelineResult Timeline = Session.GetVerseTimeline(StartTime, EndTime, BinSeconds);
	if (!Timeline.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Timeline.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray BinsArr;
	for (const FVerseTimelineBin& Bin : Timeline.Bins)
	{
		BinsArr.Add(FJsonDomBuilder::FObject()
			.Set(TEXT("start"), RoundVerseValue(Bin.StartTime))
			.Set(TEXT("samples"), static_cast<double>(Bin.SampleCount))
			.Set(TEXT("bytecode"), static_cast<double>(Bin.BytecodeSampleCount))
			.Set(TEXT("native"), static_cast<double>(Bin.NativeSampleCount)));
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("bin_seconds"), Timeline.BinSeconds)
		.Set(TEXT("start_time"), RoundVerseValue(Timeline.StartTime))
		.Set(TEXT("end_time"), RoundVerseValue(Timeline.EndTime))
		.Set(TEXT("sample_count"), static_cast<double>(Timeline.SampleCount))
		.Set(TEXT("bins"), BinsArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceVerseLines(const FInsightsTraceSession& Session, double StartTime, double EndTime, int32 TopN, const FString& FunctionName, bool& bOutIsError)
{
	bOutIsError = false;
	FString ErrorJson;
	if (!CheckVerseSession(Session, ErrorJson))
	{
		bOutIsError = true;
		return ErrorJson;
	}

	const FVerseLinesResult Lines = Session.GetVerseLines(StartTime, EndTime, TopN, FunctionName);
	if (!Lines.bSuccess)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), Lines.ErrorMessage).ToString<TCondensedJsonPrintPolicy>();
	}

	FJsonDomBuilder::FArray LinesArr;
	for (const FVerseLineStat& Stat : Lines.Lines)
	{
		FJsonDomBuilder::FObject LineObject;
		LineObject
			.Set(TEXT("function"), Stat.Function)
			.Set(TEXT("file"), Stat.File)
			.Set(TEXT("definition_line"), static_cast<double>(Stat.DefinitionLine))
			.Set(TEXT("line"), Stat.Line)
			.Set(TEXT("samples"), static_cast<double>(Stat.SampleCount))
			.Set(TEXT("time_ms"), RoundVerseValue(Stat.TimeMs));
		if (!Stat.NativeCalls.IsEmpty())
		{
			FJsonDomBuilder::FArray NativeCallsArr;
			for (const FVerseNativeCallStat& NativeCall : Stat.NativeCalls)
			{
				NativeCallsArr.Add(FJsonDomBuilder::FObject()
					.Set(TEXT("function"), NativeCall.Function)
					.Set(TEXT("samples"), static_cast<double>(NativeCall.SampleCount)));
			}
			LineObject.Set(TEXT("native_calls"), NativeCallsArr);
		}
		LinesArr.Add(LineObject);
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("start_time"), RoundVerseValue(Lines.StartTime))
		.Set(TEXT("end_time"), RoundVerseValue(Lines.EndTime))
		.Set(TEXT("bytecode_samples"), static_cast<double>(Lines.BytecodeSampleCount))
		.Set(TEXT("native_samples"), static_cast<double>(Lines.NativeSampleCount))
		.Set(TEXT("line_count"), Lines.LineCount)
		.Set(TEXT("returned"), Lines.Lines.Num())
		.Set(TEXT("note"), TEXT("Bytecode samples, plus native samples carrying the line of the Verse call into the native function; each line is attributed to the Verse function executing it (for a native call, the function making the call). native_samples counts only the native samples with a line. A native call's time counts on the calling line here, but as the native function's total_exclusive_ms in trace_verse_summary (exclusive_ms in trace_verse_calltree), so a function's lines can add up to more than its exclusive time."))
		.Set(TEXT("lines"), LinesArr)
		.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceExportStream(const FInsightsTraceSession& Session,
	const TArray<FString>& CliFlags,
	const FString& OutputPath,
	TUniquePtr<IFileHandle> OutputFile,
	bool& bOutIsError)
{
	bOutIsError = false;

	if (!Session.IsLoaded())
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject().Set(TEXT("error"), TEXT("No trace loaded. Use trace_open first.")).ToString<TCondensedJsonPrintPolicy>();
	}

	// Child command line: positional trace path first, then the pre-validated flag tokens.
	// argv presence selects one-shot CLI mode in the child, so it pays no MCP/server init.
	FString Parms = FString::Printf(TEXT("\"%s\""), *Session.GetLoadedFilePath());
	// The child ends its export once this process is gone. A crashed or killed server leaves it running otherwise, and
	// on Linux it holds every descriptor it inherited, the daemon's single-instance lock among them, so no new daemon
	// could start until the export ended. Before the flags: a quoted flag that ends in a backslash would take in what
	// follows it on Windows, and the Mac launcher drops the arguments past its limit. A file path never ends in one.
	// The start time tells this process from one that gets its pid once it exits (Windows).
	Parms += FString::Printf(TEXT(" -mcp-parent=%u:%llu"), FPlatformProcess::GetCurrentProcessId(),
		McpHost::FParentWatch::GetThisProcessStartTime());
	for (const FString& Flag : CliFlags)
	{
		Parms += TEXT(" ");
		if (Flag.Contains(TEXT(" ")))
		{
			Parms += FString::Printf(TEXT("\"%s\""), *Flag);
		}
		else
		{
			Parms += Flag;
		}
	}

	void* StdOutRead = nullptr;
	void* StdOutWrite = nullptr;
	void* StdErrRead = nullptr;
	void* StdErrWrite = nullptr;
	if (!FPlatformProcess::CreatePipe(StdOutRead, StdOutWrite) ||
		!FPlatformProcess::CreatePipe(StdErrRead, StdErrWrite))
	{
		if (StdOutRead != nullptr || StdOutWrite != nullptr)
		{
			FPlatformProcess::ClosePipe(StdOutRead, StdOutWrite);
		}
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Failed to create stdio pipes for the export child process."))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	FProcHandle Child = FPlatformProcess::CreateProc(
		FPlatformProcess::ExecutablePath(), *Parms,
		/*bLaunchDetached*/ false, /*bLaunchHidden*/ true, /*bLaunchReallyHidden*/ true,
		/*OutProcessID*/ nullptr, /*PriorityModifier*/ 0, /*OptionalWorkingDirectory*/ nullptr,
		/*PipeWriteChild (child stdout)*/ StdOutWrite, /*PipeReadChild (child stdin)*/ nullptr,
		/*PipeStdErrChild*/ StdErrWrite);

	if (!Child.IsValid())
	{
		FPlatformProcess::ClosePipe(StdOutRead, StdOutWrite);
		FPlatformProcess::ClosePipe(StdErrRead, StdErrWrite);
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Failed to spawn the export child process."))
			.Set(TEXT("output_path"), OutputPath)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	// Drain both pipes while the child runs: stdout as raw bytes into the output file
	// (redirection changes the destination, not the bytes -- the CLI byte contract reaches
	// the file unmodified), stderr as text for failure diagnostics. Draining mid-run is
	// required: a large export would otherwise fill the pipe buffer and stall the child.
	uint64 BytesWritten = 0;
	uint64 RecordCount = 0;
	FString StdErrText;
	TArray<uint8> Chunk;
	bool bWriteFailed = false;

	// Returns whether either pipe had output. Reports the bytes written to the request's progress (FMcpProgress) as it
	// writes them, since it reads on for as long as the child refills the pipe: all along when the output file takes the
	// bytes slower than the child writes them.
	auto DrainPipes = [StdOutRead, StdErrRead, &OutputFile, &Chunk, &BytesWritten, &RecordCount, &bWriteFailed, &StdErrText]()
	{
		bool bReadAny = false;
		Chunk.Reset();
		while (FPlatformProcess::ReadPipeToArray(StdOutRead, Chunk))
		{
			bReadAny = true;
			if (!bWriteFailed)
			{
				if (OutputFile->Write(Chunk.GetData(), Chunk.Num()))
				{
					BytesWritten += Chunk.Num();
					for (const uint8 Byte : Chunk)
					{
						if (Byte == '\n')
						{
							++RecordCount;
						}
					}
					FMcpProgressScope::Report(static_cast<double>(BytesWritten), 0.0, [&BytesWritten, &RecordCount]()
					{
						return FString::Printf(TEXT("Export: %s written, %llu %s"), *FormatProgressBytes(BytesWritten),
							static_cast<unsigned long long>(RecordCount), RecordCount == 1 ? TEXT("record") : TEXT("records"));
					});
				}
				else
				{
					bWriteFailed = true;
				}
			}
			Chunk.Reset();
		}
		const FString StdErrChunk = FPlatformProcess::ReadPipe(StdErrRead);
		StdErrText += StdErrChunk;
		return bReadAny || !StdErrChunk.IsEmpty();
	};

	bool bCancelled = false;
	double LastOutputSeconds = FPlatformTime::Seconds();
	while (FPlatformProcess::IsProcRunning(Child))
	{
		// True once the client cancels the MCP request (FMcpServer).
		if (UE::Tasks::FCancellationTokenScope::IsCurrentWorkCanceled())
		{
			FPlatformProcess::TerminateProc(Child, /*KillTree*/ true);
			bCancelled = true;
			break;
		}
		// The child blocks whenever the pipe's small buffer is full, so this loop must not sleep while it writes:
		// a 10 ms sleep after every drain (a 15.6 ms timer tick on Windows) ran an 879 MB export at 1.5 MB/s on
		// Windows and 9 MB/s on Linux, where the CLI writes the same file at 26 and 35 MB/s. Right after a drain
		// the pipe is usually empty while the child formats its next records, so the loop yields until the child
		// has been quiet for 100 ms, and only then sleeps.
		if (DrainPipes())
		{
			LastOutputSeconds = FPlatformTime::Seconds();
		}
		else if (FPlatformTime::Seconds() - LastOutputSeconds < 0.1)
		{
			FPlatformProcess::YieldThread();
		}
		else
		{
			FPlatformProcess::Sleep(0.01f);
		}
	}
	if (!bCancelled)
	{
		DrainPipes();
	}

	int32 ExitCode = -1;
	const bool bGotExitCode = FPlatformProcess::GetProcReturnCode(Child, &ExitCode);
	FPlatformProcess::CloseProc(Child);
	FPlatformProcess::ClosePipe(StdOutRead, StdOutWrite);
	FPlatformProcess::ClosePipe(StdErrRead, StdErrWrite);

	// Close (flushes) before reporting so a success summary always describes a complete file.
	OutputFile.Reset();

	// A cancel that arrived after the child exited still counts.
	// FMcpServer has logged the request as cancelled and sends no response, so the file goes
	// like that of any cancelled export.
	bCancelled = bCancelled || UE::Tasks::FCancellationTokenScope::IsCurrentWorkCanceled();
	if (bCancelled)
	{
		// A cancelled request gets no response, so nothing would tell a later reader that the file is incomplete.
		IPlatformFile::GetPlatformPhysical().DeleteFile(*OutputPath);
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), TEXT("Export cancelled; the partial output file was deleted."))
			.Set(TEXT("output_path"), OutputPath)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	if (bWriteFailed)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("Failed writing export output file: %s"), *OutputPath))
			.Set(TEXT("output_path"), OutputPath)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	if (!bGotExitCode || ExitCode != 0)
	{
		bOutIsError = true;
		return FJsonDomBuilder::FObject()
			.Set(TEXT("error"), FString::Printf(TEXT("Export child process failed with exit code %d."), ExitCode))
			.Set(TEXT("exit_code"), static_cast<double>(ExitCode))
			.Set(TEXT("stderr"), StdErrText.Left(2000))
			.Set(TEXT("output_path"), OutputPath)
			.ToString<TCondensedJsonPrintPolicy>();
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("status"), TEXT("ok"))
		.Set(TEXT("output_path"), OutputPath)
		.Set(TEXT("record_count"), static_cast<double>(RecordCount))
		.Set(TEXT("bytes_written"), static_cast<double>(BytesWritten))
		.Set(TEXT("exit_code"), 0)
		.ToString<TCondensedJsonPrintPolicy>();
}


FString TraceClose(const FInsightsTraceSession* Session, const FString& SessionId, TFunctionRef<void()> CloseSession)
{
	// Read before CloseSession, which frees the session. A session whose trace_open failed is freed too.
	const bool bWasLoaded = Session != nullptr && Session->IsLoaded();
	const FString ClosedFile = bWasLoaded ? Session->GetLoadedFilePath() : FString();
	const FPlatformMemoryStats StatsBefore = FPlatformMemory::GetStats();
	const uint64 MemoryBefore = StatsBefore.UsedPhysical;
	CloseSession();
	// The allocator (mimalloc in programs) keeps freed pages for reuse, and an idle server never gets them back to the OS.
	FMemory::Trim(/*bTrimThreadCaches*/ true);
	const FPlatformMemoryStats StatsAfter = FPlatformMemory::GetStats();
	const uint64 MemoryAfter = StatsAfter.UsedPhysical;
	if (Session != nullptr)
	{
		McpLog(FString::Printf(TEXT("trace_close %s: %s freed; memory %s"), *SessionId,
			bWasLoaded ? *ClosedFile : TEXT("(no trace loaded)"), *DescribeMemoryChange(StatsBefore, StatsAfter)));
	}

	if (!bWasLoaded)
	{
		return FJsonDomBuilder::FObject()
			.Set(TEXT("status"), TEXT("not_loaded"))
			.Set(TEXT("message"), TEXT("No trace was loaded; nothing to close."))
			.Set(TEXT("memory_bytes"), static_cast<double>(MemoryAfter))
			.ToString<TCondensedJsonPrintPolicy>();
	}

	return FJsonDomBuilder::FObject()
		.Set(TEXT("status"), TEXT("closed"))
		.Set(TEXT("session_id"), SessionId)
		.Set(TEXT("file"), ClosedFile)
		.Set(TEXT("memory_before_bytes"), static_cast<double>(MemoryBefore))
		.Set(TEXT("memory_after_bytes"), static_cast<double>(MemoryAfter))
		.Set(TEXT("released_bytes"), static_cast<double>(MemoryBefore > MemoryAfter ? MemoryBefore - MemoryAfter : 0))
		.ToString<TCondensedJsonPrintPolicy>();
}

FString ServerInfo(const FInsightsTraceSession* Session, const FString& SessionId, const TCHAR* ModeName, int32 NumLoadedTraces)
{
	const FMcpBuildInfo Build = GetMcpBuildInfo();
	const FPlatformMemoryStats Memory = FPlatformMemory::GetStats();

	FJsonDomBuilder::FObject Json;
	Json.Set(TEXT("name"), TEXT("UnrealInsightsMCP"))
		.Set(TEXT("version"), McpServerVersion)
		.Set(TEXT("protocol_version"), McpProtocolVersion)
		.Set(TEXT("changelist"), static_cast<double>(Build.Changelist))
		.Set(TEXT("branch"), Build.Branch)
		.Set(TEXT("configuration"), Build.Configuration)
		.Set(TEXT("executable"), Build.ExecutablePath);
	if (Build.ExecutableTime != FDateTime::MinValue())
	{
		Json.Set(TEXT("executable_time"), Build.ExecutableTime.ToIso8601());
	}
	else
	{
		Json.Set(TEXT("executable_time"), nullptr);
	}
	Json.Set(TEXT("build_id"), Build.BuildId)
		.Set(TEXT("mode"), ModeName)
		.Set(TEXT("process_id"), static_cast<double>(FPlatformProcess::GetCurrentProcessId()))
		.Set(TEXT("memory_used_bytes"), static_cast<double>(Memory.UsedPhysical))
		.Set(TEXT("memory_peak_bytes"), static_cast<double>(Memory.PeakUsedPhysical))
		.Set(TEXT("loaded_traces"), NumLoadedTraces);
	if (Session != nullptr && Session->IsLoaded())
	{
		Json.Set(TEXT("session_id"), SessionId).Set(TEXT("trace_file"), Session->GetLoadedFilePath());
	}
	else
	{
		Json.Set(TEXT("session_id"), nullptr).Set(TEXT("trace_file"), nullptr);
	}
	return Json.ToString<TCondensedJsonPrintPolicy>();
}

FString TraceSessions(const TArray<FMcpSessionListing>& Listings, const FString& WorkspaceKey, bool bAllWorkspaces)
{
	FJsonDomBuilder::FArray Sessions;
	FString CurrentId;
	for (const FMcpSessionListing& Listing : Listings)
	{
		const FInsightsTraceSession& Session = *Listing.Session;
		const FSessionMetadata& Meta = Session.GetSessionMetadata();
		FJsonDomBuilder::FObject Entry;
		Entry
			.Set(TEXT("session_id"), Listing.Id)
			.Set(TEXT("file"), Session.GetLoadedFilePath())
			.Set(TEXT("current"), Listing.bCurrent)
			.Set(TEXT("workspace"), Listing.WorkspaceKey)
			.Set(TEXT("opened_seconds_ago"), FMath::RoundToDouble(Listing.AgeSeconds))
			.Set(TEXT("project_name"), Meta.ProjectName)
			.Set(TEXT("platform"), Meta.Platform)
			.Set(TEXT("duration_seconds"), FMath::RoundToDouble(Meta.TraceDurationSeconds * 100.0) / 100.0);
		SetCoverageFields(Entry, Meta);
		Entry
			.Set(TEXT("include_memory"), Session.IsMemoryModeEnabled())
			.Set(TEXT("include_asset_loading"), Session.IsAssetLoadingModeEnabled())
			.Set(TEXT("include_net"), Session.IsNetModeEnabled())
			.Set(TEXT("include_csv_frames"), Session.IsCsvFramesModeEnabled())
			.Set(TEXT("include_objects"), Session.IsObjectsModeEnabled())
			.Set(TEXT("include_verse"), Session.IsVerseModeEnabled())
			.Set(TEXT("include_gpu"), Session.IsGpuModeEnabled());
		if (Listing.bCurrent)
		{
			CurrentId = Listing.Id;
		}
		Sessions.Add(Entry);
	}

	FJsonDomBuilder::FObject Result;
	Result
		.Set(TEXT("sessions"), Sessions)
		.Set(TEXT("count"), Listings.Num())
		.Set(TEXT("all_workspaces"), bAllWorkspaces)
		.Set(TEXT("workspace"), WorkspaceKey);
	if (CurrentId.IsEmpty())
	{
		Result.Set(TEXT("current_session_id"), nullptr);
	}
	else
	{
		Result.Set(TEXT("current_session_id"), CurrentId);
	}
	return Result.ToString<TCondensedJsonPrintPolicy>();
}

} // namespace McpTools
