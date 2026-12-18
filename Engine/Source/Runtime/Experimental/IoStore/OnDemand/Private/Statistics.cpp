// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Statistics.h"

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Algo/MaxElement.h"
#include "AnalyticsEventAttribute.h"
#include "Containers/StaticArray.h"
#include "Containers/StringView.h"
#include "Experimental/UnifiedError/CoreErrorTypes.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "IO/IoStatus.h"
#include "IO/IoStoreOnDemand.h"
#include "Internationalization/Internationalization.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Optional.h"
#include "Logging/StructuredLog.h"
#include "OnDemandHostGroupRegistry.h"
#include "OnDemandHttpIoDispatcher.h"
#include "Templates/Requires.h"
#include "DownlinkBandwidthAllocatorInterface.h"

LLM_DEFINE_TAG(Ias);

namespace UE::IoStore
{

FOnDemandIoBackendStats* FOnDemandIoBackendStats::Instance = nullptr;

////////////////////////////////////////////////////////////////////////////////

FOnDemandIoBackendStats::FOnDemandIoBackendStats(FBackendStatus& InStatus)
#if IAS_WITH_STATISTICS
	: BackendStatus(InStatus)
#endif // IAS_WITH_STATISTICS
{
	check(Instance == nullptr);
	Instance = this;

#if IAS_WITH_STATISTICS
	Construct();
#endif // IAS_WITH_STATISTICS
}

FOnDemandIoBackendStats::~FOnDemandIoBackendStats()
{
#if IAS_WITH_STATISTICS
	Destruct();
#endif // IAS_WITH_STATISTICS

	check(Instance != nullptr);
	Instance = nullptr;
}

////////////////////////////////////////////////////////////////////////////////

#if IAS_WITH_STATISTICS

#define UE_ENABLE_ANALYTICS_RECORDING 0

bool IsDevModeEnabled();

extern int32 GHttpIoDispatcherMaxRangeKiB;
extern int32 GHttpRequestQueueLength;

int32 CalculateRequestQueueLengthMax();
int32 GetHttpRateLimitKiBPerSecond();

float GIasStatisticsLogInterval = 60.f;
static FAutoConsoleVariableRef CVar_StatisticsLogInterval(
	TEXT("ias.StatisticsLogInterval"),
	GIasStatisticsLogInterval,
	TEXT("Enables and sets interval for periodic logging of statistics"));

bool GIasReportHttpAnalyticsEnabled = true;
static FAutoConsoleVariableRef CVar_ReportHttpAnalytics(
	TEXT("ias.ReportHttpAnalytics"),
	GIasReportHttpAnalyticsEnabled,
	TEXT("Enables reporting statics on our http traffic to the analytics system"));

bool GIasReportCacheAnalyticsEnabled = true;
static FAutoConsoleVariableRef CVar_ReportCacheAnalytics(
	TEXT("ias.ReportCacheAnalytics"),
	GIasReportCacheAnalyticsEnabled,
	TEXT("Enables reporting statics on our file cache usage to the analytics system"));

bool GIadReportAnalyticsEnabled = true;
static FAutoConsoleVariableRef CVar_ReportIadAnalyticsEnabled(
	TEXT("iad.ReportAnalytics"),
	GIadReportAnalyticsEnabled,
	TEXT("Enables reporting analytics for individual asset downloads."));

float GIaxImmediateAnalyticsChance = 1.0f;
static FAutoConsoleVariableRef CVar_ImmediateAnalyticsChance(
	TEXT("iax.ImmediateAnalyticsChance"),
	GIaxImmediateAnalyticsChance,
	TEXT("Chance of sending and immediate analytics event."));

#if UE_BUILD_SHIPPING
bool GIaxCsvStatsVerbose = false;
#else
bool GIaxCsvStatsVerbose = true;
#endif // UE_BUILD_SHIPPING
static FAutoConsoleVariableRef CVar_IaxCsvStatsVerbose(
	TEXT("iax.CsvStats.Verbose"),
	GIaxCsvStatsVerbose,
	TEXT("When true, records the full set of Iax CSV counters."));

#if !UE_BUILD_SHIPPING
FAutoConsoleCommand CmdLogOnDemandContentInstallerStats(
	TEXT("iad.LogStats"), 
	TEXT("Dump IAD content installer stats to log"), 
	FConsoleCommandDelegate::CreateLambda([]()
	{
		FOnDemandContentInstallerStats::LogAnalytics();
	})
);
#endif // !UE_BUILD_SHIPPING

////////////////////////////////////////////////////////////////////////////////
static FOnDemandImmediateAnalyticHandler OnDemandImmediateAnalyticEventHandler;
static TArray<FOnDemandImmediateAnalytic> QueuedOnDemandImmediateAnalyticEventStartupEvents;
static FMutex OnDemandImmediateAnalyticEventHandlerMutex;
void OnDemandSetImmediateAnalyticHandler(FOnDemandImmediateAnalyticHandler&& EventHandler)
{
	TUniqueLock Lock(OnDemandImmediateAnalyticEventHandlerMutex);
	OnDemandImmediateAnalyticEventHandler = MoveTemp(EventHandler);

	if (OnDemandImmediateAnalyticEventHandler.EventHandler)
	{
		if (GIaxImmediateAnalyticsChance > 0.0f && FMath::FRand() <= GIaxImmediateAnalyticsChance)
		{
			for (FOnDemandImmediateAnalytic& QueuedEvent : QueuedOnDemandImmediateAnalyticEventStartupEvents)
			{
				OnDemandImmediateAnalyticEventHandler.EventHandler(MoveTemp(QueuedEvent));
			}
		}

		QueuedOnDemandImmediateAnalyticEventStartupEvents.Empty();
	}
}

static void SendImmediateAnalytic(FOnDemandImmediateAnalytic&& Event)
{
	if (GIaxImmediateAnalyticsChance > 0.0f && FMath::FRand() <= GIaxImmediateAnalyticsChance)
	{
		TUniqueLock Lock(OnDemandImmediateAnalyticEventHandlerMutex);

		if (OnDemandImmediateAnalyticEventHandler.EventHandler)
		{
			OnDemandImmediateAnalyticEventHandler.EventHandler(MoveTemp(Event));
		}
		else
		{
			if (ensure(QueuedOnDemandImmediateAnalyticEventStartupEvents.Num() < 16))
			{
				QueuedOnDemandImmediateAnalyticEventStartupEvents.Add(MoveTemp(Event));
			}
		}
	}
}

FOnDemandImmediateAnalytic MakeAnalyticsEventFromResult(const TCHAR* EventName, const FResult& Result)
{
	FString ErrorCode;
	FString ErrorJson;

	if (!Result.HasError())
	{
		ErrorCode = TEXTVIEW("Success");
		ErrorJson = TEXTVIEW("{\"ErrorCodeString\":\"Success\", \"ModuleIdString\":\"UE::IoStore::OnDemand\"}");
	}
	else
	{
		ErrorCode = FString(Result.GetError().GetModuleIdAndErrorCodeString());
		ErrorJson = Result.GetError().SerializeToJsonForAnalytics();
	}

	return FOnDemandImmediateAnalytic
	{
		.EventName		= EventName,
		.AnalyticsArray	= MakeAnalyticsEventAttributeArray(TEXT("ErrorCode"), ErrorCode, TEXT("ErrorJson"), FJsonFragment(MoveTemp(ErrorJson)))
	};
}

////////////////////////////////////////////////////////////////////////////////
int32 TryGetLineNo(const UE::UnifiedError::FError& Error)
{
	int32 LineNo = -1;
	const UE::IoStore::OnDemand::FInstallCacheErrorContext* ErrorCtx =
		Error.GetErrorContext<UE::IoStore::OnDemand::FInstallCacheErrorContext>();
	if (ErrorCtx)
	{
		LineNo = ErrorCtx->State.LineNo;
	}
	return LineNo;
}

int32 TryGetLineNo(const FResult& Result)
{
	int32 LineNo = -1;
	if (Result.HasError())
	{
		LineNo = TryGetLineNo(Result.GetError());
	}
	return LineNo;
}

////////////////////////////////////////////////////////////////////////////////
static constexpr float InverseKB = 1.f / 1024.f;
static constexpr float InverseMB = 1.f / (1024.f * 1024.f);

static float BytesToKB(uint64 Bytes) { return (float)Bytes * InverseKB; }
static float BytesToMB(uint64 Bytes) { return (float)Bytes * InverseMB; }

/**
* Tracks the per-call delta of monotonically increasing counters.
* Entries are identified by the key built by UE_DELTA_KEY below
*/
class FDeltaTracking
{
public:
	int64 Get(uint64 Key, int64 Value)
	{
		if (int64* PrevValue = IntTotals.Find(Key))
		{
			const int64 Delta = Value - *PrevValue;
			*PrevValue = Value;

			return Delta;
		}
		else
		{
			IntTotals.Add(Key, Value);
			return Value;
		}
	}

	double Get(uint64 Key, double Value)
	{
		if (double* PrevValue = RealTotals.Find(Key))
		{
			const double Delta = Value - *PrevValue;
			*PrevValue = Value;

			return Delta;
		}
		else
		{
			RealTotals.Add(Key, Value);
			return Value;
		}
	}

	void Reset()
	{
		IntTotals.Reset();
		RealTotals.Reset();
	}

private:

	TMap<uint64, int64> IntTotals;
	TMap<uint64, double> RealTotals;

} static GDeltaTracking;

// delta tracking for per-frame csv tracking
static FDeltaTracking GCsvDeltaTracking;

// Per-frame csv delta tracking for the install cache counters, kept apart from GCsvDeltaTracking so it can be cleared
// when a forked server child resets those counters without disturbing the deltas of any other counter
static FDeltaTracking GCsvInstallCacheDeltaTracking;

/**
* Builds a delta-tracking key that is unique per logical counter.
* The key can't be derived from the counter's name because tracking macros stringify their own
* argument, which produces identical text
* High 32 bits come from __COUNTER__, which yields a new value for every expansion and so separates
* counters duplicated by the preprocessor.
* Low 32 bits are a caller-supplied instance id, separating counters duplicated at runtime
*/
#define UE_DELTA_KEY(Instance) ((uint64(uint32(__COUNTER__)) << 32) | uint32(Instance))

#define CSV_TRACK_COUNTER_DELTA(Counter) GCsvDeltaTracking.Get(UE_DELTA_KEY(0), Counter.Get())
#define CSV_TRACK_DELTA(Value) GCsvDeltaTracking.Get(UE_DELTA_KEY(0), Value)
#define CSV_TRACK_COUNTER_DELTA_INT(Counter) int32(CSV_TRACK_COUNTER_DELTA(Counter))
#define CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA(Counter) GCsvInstallCacheDeltaTracking.Get(UE_DELTA_KEY(0), Counter.Get())
#define CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(Counter) int32(CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA(Counter))


class FRollingTimeAverage
{
public:
	FRollingTimeAverage(double InWindowSpanSeconds = 5.0, double InBucketWidthSeconds = 0.050)
		: WindowSpanSeconds(InWindowSpanSeconds)
		, BucketWidthSeconds(InBucketWidthSeconds)
		, LastSampleTime(FPlatformTime::Seconds())
		, NumBuckets(FMath::Max(1, FMath::CeilToInt32(InWindowSpanSeconds / InBucketWidthSeconds)))
	{
		Buckets.SetNumZeroed(NumBuckets);
	}

	void Submit(uint64 Duration)
	{
		TUniqueLock Lock(BucketCS);
		Advance();
		Buckets[HeadSlot].Duration += Duration;
		Buckets[HeadSlot].Count++;
		TotalDuration += Duration;
		TotalCount++;
	}

	double GetAverage()
	{
		TUniqueLock Lock(BucketCS);
		Advance();

		const double Average = TotalCount > 0 ? (double)TotalDuration / (double)TotalCount : 0.0;
		MaxAverage = FMath::Max(MaxAverage, Average);
		MinAverage = FMath::Min(MinAverage, Average);

		return Average;
	}

	double GetMaxAverage() const
	{
		return MaxAverage;
	}

	double GetMinAverage() const
	{
		return MinAverage;
	}

private:
	struct FBucket
	{
		uint64 Duration = 0;
		uint64 Count = 0;
	};

	void Advance()
	{
		const double Now = FPlatformTime::Seconds();
		const double Delta = Now - LastSampleTime;
		LastSampleTime = Now;
		
		if (Delta <= 0.0)
		{
			return;
		}

		TimeAccumulator += Delta;
		if (TimeAccumulator < BucketWidthSeconds)
		{
			return;
		}

		const int64 Steps = static_cast<int64>(TimeAccumulator / BucketWidthSeconds);
		TimeAccumulator -= (double)Steps * BucketWidthSeconds;

		if (Steps >= NumBuckets)
		{
			FMemory::Memzero(Buckets.GetData(), Buckets.Num() * sizeof(FBucket));
			TotalDuration = 0;
			TotalCount = 0;
		}
		else
		{
			for (int I = 0; I < Steps; ++I)
			{
				HeadSlot = (HeadSlot + 1) % NumBuckets;
				TotalDuration -= Buckets[HeadSlot].Duration;
				TotalCount -= Buckets[HeadSlot].Count;
				Buckets[HeadSlot] = FBucket{};
			}
		}
	}

private:
	double WindowSpanSeconds = 0.0;
	double BucketWidthSeconds = 0.0;
	double StartTime = 0.0;
	double MaxAverage = 0.0;
	double MinAverage = DBL_MAX;
	double LastSampleTime = 0.0;
	double TimeAccumulator = 0.0;
	int32 NumBuckets = 0;
	int32 HeadSlot = 0;
	TArray<FBucket> Buckets;
	uint64 TotalDuration = 0;
	uint64 TotalCount = 0;
	FMutex BucketCS;
};

class FDiskWriteRate
{
public:
	FDiskWriteRate(double InWindowSpanSeconds = 5.0, double InBucketWidthSeconds = 0.050)
		: WindowSpan(InWindowSpanSeconds)
		, BucketWidth(InBucketWidthSeconds)
		, StartTime(FPlatformTime::Seconds())
		, NumBuckets(FMath::Max(1, FMath::CeilToInt32(InWindowSpanSeconds / InBucketWidthSeconds)))
	{
		Buckets.SetNumZeroed(NumBuckets);
	}

	void SubmitWrite(uint64 Bytes)
	{
		TUniqueLock Lock(BucketCS);
		const int64 Idx = CurrentIndex();
		Advance(Idx);
		Buckets[Idx % NumBuckets] += Bytes;
		TotalBytes += Bytes;
	}

	double GetBytesPerSecond()
	{
		TUniqueLock Lock(BucketCS);
		Advance(CurrentIndex());
		return static_cast<double>(TotalBytes) / WindowSpan;
	}

	double GetMegabytesPerSecond()
	{
		return GetBytesPerSecond() / (1024.0 * 1024.0);
	}

private:
	int64 CurrentIndex() const
	{
		return static_cast<int64>((FPlatformTime::Seconds() - StartTime) / BucketWidth);
	}

	void Advance(int64 Idx)
	{
		if (Idx <= LastBucketIndex)
		{
			return;
		}

		const int64 Delta = Idx - LastBucketIndex;
		if (Delta >= NumBuckets)
		{
			FMemory::Memzero(Buckets.GetData(), Buckets.Num() * sizeof(Buckets[0]));
			TotalBytes = 0;
		}
		else
		{
			for (int64 i = LastBucketIndex + 1; i <= Idx; ++i)
			{
				const int32 Slot = i % NumBuckets;
				TotalBytes -= Buckets[Slot];
				Buckets[Slot] = 0;
			}
		}

		LastBucketIndex = Idx;
	}

private:
	double WindowSpan;
	double BucketWidth;
	double StartTime;
	int32 NumBuckets;
	int64 LastBucketIndex = 0;
	uint64 TotalBytes = 0;
	TArray<uint64> Buckets;
	FMutex BucketCS;
} static GWriteRate;

FRollingTimeAverage GStreamingRollingAverage30s = { 30.0, 0.05 };
FRollingTimeAverage GInstallRollingAverage30s = { 30.0, 0.05 };
FRollingTimeAverage GInstallerRollingAverage30s = { 30.0, 0.05 };
FRollingTimeAverage GStreamingCacheUnfulfilledRequests30s = { 30.0, 0.05 };
FRollingTimeAverage GInstallCacheUnfulfilledRequests30s = { 30.0, 0.05 };
FRollingTimeAverage GInstallerUnfulfilledRequests30s = { 30.0, 0.05 };

////////////////////////////////////////////////////////////////////////////////
// TRACE STATS

#if COUNTERSTRACE_ENABLED
	using FCounterInt			= FCountersTrace::FCounterInt;
	using FCounterFloat			= FCountersTrace::FCounterFloat;
	using FCounterAtomicInt		= FCountersTrace::FCounterAtomicInt;
	using FCounterAtomicFloat	= FCountersTrace::FCounterAtomicFloat;
#else
	template <typename Type>
	struct TCounterInt
	{
		TCounterInt(...)  {}
		void Set(int64 i) { V = i; }
		void Add(int64 d) { V += d; }
		void Subtract(int64 d) { V -= d; }
		void Increment() { V++; }
		void Decrement() { --V; }
		int64 Get() const { return V;}
		Type V = 0;
	};
	template <typename Type>
	struct TCounterFloat
	{
		TCounterFloat(...) {}
		void Set(Type i) { V = i; }
		void Add(Type d) { V += d; }
		void Increment() { V += 1; }
		void Decrement() { V -= 1; }
		Type Get() const { return V;}
		Type V = 0;
	};

	template<typename Type>
	struct TCounterFloat<std::atomic<Type>>
	{
		TCounterFloat(...) {}
		void Set(Type i) { V.store(i , std::memory_order_relaxed); }
		void Add(Type d) { V.fetch_add(d, std::memory_order_relaxed); }
		void Increment() { V.fetch_add(1, std::memory_order_relaxed); }
		void Decrement() { V.fetch_add(-1, std::memory_order_relaxed); }
		Type Get() const { return V.load(std::memory_order_relaxed); }
		std::atomic<Type> V{ Type(0) };
	};
	using FCounterInt		= TCounterInt<int64>;
	using FCounterFloat		= TCounterFloat<double>;
	using FCounterAtomicInt = TCounterInt<std::atomic<int64>>;
	using FCounterAtomicFloat = TCounterFloat<std::atomic<double>>;
#endif

#define UE_IAX_COUNTER(Name, Type) Type G##Name[(uint8)EHttpRequestType::NUM_SOURCES] = {{TEXT(UE_STRINGIZE(Ias/Name)), TraceCounterDisplayHint_None}, {TEXT(UE_STRINGIZE(Iad/Name)), TraceCounterDisplayHint_None}};
#define UE_IAX_MEMORY_COUNTER(Name, Type) Type G##Name[(uint8)EHttpRequestType::NUM_SOURCES] = {{TEXT(UE_STRINGIZE(Ias/Name)), TraceCounterDisplayHint_None}, {TEXT(UE_STRINGIZE(Iad/Name)), TraceCounterDisplayHint_Memory}};

// cache stats
FCounterAtomicInt		GCacheErrorCount(TEXT("Iax/StreamingCache/CacheErrorCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheDecodeErrorCount(TEXT("Iax/StreamingCache/DecodeErrorCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheGetCount(TEXT("Iax/StreamingCache/GetCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCachePutCount(TEXT("Iax/StreamingCache/PutCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCachePutExistingCount(TEXT("Iax/StreamingCache/PutExistingCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCachePutRejectCount(TEXT("Iax/StreamingCache/PutRejectCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCachePutOversizedCount(TEXT("Iax/StreamingCache/PutOversizedCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheCachedBytes(TEXT("Iax/StreamingCache/CachedBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheCachedEntries(TEXT("Iax/StreamingCache/CachedEntries"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheWriteCount(TEXT("Iax/StreamingCache/WriteCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheWrittenBytes(TEXT("Iax/StreamingCache/WriteBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheEvictedBytes(TEXT("Iax/StreamingCache/EvictedBytes"), TraceCounterDisplayHint_Memory);
FCounterFloat			GCacheSuspendedSeconds(TEXT("Iax/StreamingCache/SuspendedSeconds"), TraceCounterDisplayHint_None);
int64					GCacheMaxBytes = 0;
FCounterAtomicInt		GCachePendingBytes(TEXT("Iax/StreamingCache/PendingBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheReadBytes(TEXT("Iax/StreamingCache/ReadBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheReadMemory(TEXT("Iax/StreamingCache/ReadMemoryBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheReadDisk(TEXT("Iax/StreamingCache/ReadDiskBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GCacheRejectBytes(TEXT("Iax/StreamingCache/PutRejectBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicFloat		GCacheWriteRate(TEXT("Iax/DiskWriteMegabytesPerSecond"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheTotalResolveCount(TEXT("Iax/StreamingCache/TotalResolveCount"), TraceCounterDisplayHint_None);

FCounterAtomicInt		GCacheJournalWriteCount(TEXT("Iax/StreamingCache/JournalWriteCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GCacheJournalWriteBytes(TEXT("Iax/StreamingCache/JournalWriteBytes"), TraceCounterDisplayHint_Memory);

FCounterAtomicFloat		GCacheInstallDurationAverage30s(TEXT("Iax/InstallCache/DurationAverage30s"), TraceCounterDisplayHint_None);
FCounterAtomicFloat		GCacheStreamingDurationAverage30s(TEXT("Iax/StreamingCache/DurationAverage30s"), TraceCounterDisplayHint_None);
FCounterAtomicFloat		GInstallerDurationAverage30s(TEXT("Iax/Installer/DurationAverage30s"), TraceCounterDisplayHint_None);
// general stats
double					GAnalyticsStartTiming = 0.0;
// http stats
int64					GAppResumeCount = 0;
FCounterAtomicInt		GHttpConnectCount(TEXT("Ias/HttpConnectCount"), TraceCounterDisplayHint_None);
FCounterInt				GHttpDisconnectCount(TEXT("Ias/HttpDisconnectCount"), TraceCounterDisplayHint_None);
FCounterAtomicInt		GHttpThroughputBytes(TEXT("Iax/HttpThroughputBytes"), TraceCounterDisplayHint_Memory);
FCounterAtomicInt		GHttpThroughputTimeMs(TEXT("Iax/HttpThroughputTimeMs"), TraceCounterDisplayHint_None);
// Highest throughput since the last analytics report, bytes per second. Reset when reported.
int64					GHttpThroughputRatePeakBPS = 0;
double					GHttpActiveRatePeakBPS = 0.0;
double					GHttpActiveRateMBps = 0.0;
UE_IAX_COUNTER(HttpGetCount, FCounterAtomicInt);
UE_IAX_COUNTER(HttpErrorCount, FCounterAtomicInt);
UE_IAX_COUNTER(HttpDecodeErrorCount, FCounterAtomicInt);
UE_IAX_COUNTER(HttpRetryCount, FCounterAtomicInt);
UE_IAX_COUNTER(HttpCancelCount, FCounterAtomicInt);
UE_IAX_COUNTER(HttpPendingCount, FCounterAtomicInt);
UE_IAX_MEMORY_COUNTER(HttpPendingBytes, FCounterAtomicInt);
UE_IAX_COUNTER(HttpInflightCount, FCounterInt);
UE_IAX_MEMORY_COUNTER(HttpInflightBytes, FCounterInt);
UE_IAX_MEMORY_COUNTER(HttpDownloadedBytes, FCounterAtomicInt);
UE_IAX_COUNTER(HttpLocalSourceCount, FCounterAtomicInt);
UE_IAX_MEMORY_COUNTER(HttpLocalSourceBytes, FCounterAtomicInt);
UE_IAX_COUNTER(HttpDurationMs, FCounterInt);
UE_IAX_COUNTER(HttpBandwidthMbps, FCounterFloat);
UE_IAX_COUNTER(TotalResolveCount, FCounterAtomicInt);
UE_IAX_COUNTER(TotalRequestedCount, FCounterAtomicInt);
UE_IAX_COUNTER(TotalCompleteCount, FCounterAtomicInt);

std::atomic<double> GHttpDurationMsAvg[(uint8)EHttpRequestType::NUM_SOURCES] = {};
std::atomic<int32> GHttpDurationMsMax[(uint8)EHttpRequestType::NUM_SOURCES] = {};
std::atomic<int64> GHttpDurationMsSum[(uint8)EHttpRequestType::NUM_SOURCES] = {};
std::atomic<uint32> GHttpNumPausedRequests[(uint8)EHttpRequestType::NUM_SOURCES] = {};
std::atomic<uint32> GHttpNumConcurrentRequests = 0;
std::atomic<EGameState> GGameState = EGameState::Idle;

struct FHttpRecentHistoryStatistics
{
	static const int64 HistoryCount = 16;

	int64			Duration[HistoryCount] = {};
	int64			Bytes[HistoryCount] = {};
	int64			TotalDuration = 0;
	int64			TotalBytes = 0;
	int64 			Index = 0;

	void OnGet(uint64 SizeBytes, uint64 DurationMs)
	{
		int64 OldDuration = Duration[Index];
		int64 NewDuration = (int64)DurationMs;

		TotalDuration -= OldDuration;
		TotalDuration += NewDuration;
		Duration[Index] = NewDuration;

		TotalBytes -= Bytes[Index];
		TotalBytes += SizeBytes;
		Bytes[Index] = SizeBytes;

		Index = (Index + 1) % HistoryCount;
	}

	double GetBandwidthMbps() const
	{
		return double(TotalBytes * 8) / double(TotalDuration + 1) / 1000.0;
	}

	double GetAverage() const
	{
		return static_cast<double>(TotalDuration) / static_cast<double>(HistoryCount);
	}
};

FHttpRecentHistoryStatistics GHttpHistory[(uint8)EHttpRequestType::NUM_SOURCES];

// Experimental Http Stats
static std::atomic<uint32>	GHttpCdnCacheHit = 0;
static std::atomic<uint32>	GHttpCdnCacheMiss = 0;
static std::atomic<uint32>	GHttpCdnCacheUnknown = 0;

////////////////////////////////////////////////////////////////////////////////
// IAX CSV Counters
CSV_DEFINE_CATEGORY(Iax, true);

CSV_DEFINE_STAT(Iax, HttpGetCount);
CSV_DEFINE_STAT(Iax, HttpGetBytes);
CSV_DEFINE_STAT(Iax, HttpRetryCount);
CSV_DEFINE_STAT(Iax, HttpErrorCount);
CSV_DEFINE_STAT(Iax, HttpDurationAvgMs);
CSV_DEFINE_STAT(Iax, HttpActiveRateMBps);

CSV_DEFINE_STAT(Iax, InstallerInstallCount);
CSV_DEFINE_STAT(Iax, InstallerInflightCount);
CSV_DEFINE_STAT(Iax, InstallerDownloadedBytes);
CSV_DEFINE_STAT(Iax, InstallerDurationAvgMs);
CSV_DEFINE_STAT(Iax, InstallerAvgCacheHitPct);

#define DEFINE_CAS_STATS_FOR_CSV(CasType) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCachePurgeCount) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheDefragCount) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheWriteCount) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheWriteBytes) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheDecodeErrorCount) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheReadBytes) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheReadCount) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheEvictedKB) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheCompletionRatio) \
	CSV_DEFINE_STAT(Iax, CasType##_InstallCacheInMemoryBytes)

ON_DEMAND_INSTALL_CAS_TYPE_LIST(DEFINE_CAS_STATS_FOR_CSV)
#undef DEFINE_CAS_STATS_FOR_CSV

CSV_DEFINE_STAT(Iax, StreamingCachePendingBytes);
CSV_DEFINE_STAT(Iax, StreamingCacheWriteCount);
CSV_DEFINE_STAT(Iax, StreamingCacheWriteBytes);
CSV_DEFINE_STAT(Iax, StreamingCacheDecodeErrorCount);
CSV_DEFINE_STAT(Iax, StreamingCacheReadDiskBytes);
CSV_DEFINE_STAT(Iax, StreamingCacheReadMemoryBytes);
CSV_DEFINE_STAT(Iax, StreamingCacheReadBytes);
CSV_DEFINE_STAT(Iax, StreamingCacheReadCount);

CSV_DEFINE_STAT(Iax, DiskWriteRateMBps);

CSV_DEFINE_STAT(Iax, StreamingTotalLoadCount);
CSV_DEFINE_STAT(Iax, StreamingTotalRequestedCount);
CSV_DEFINE_STAT(Iax, StreamingCompletedCount);
CSV_DEFINE_STAT(Iax, StreamingCompletionRatio);

CSV_DEFINE_STAT(Iax, StreamingUnfulfilledCountWorst30s);
CSV_DEFINE_STAT(Iax, InstallUnfulfilledCountWorst30s);
CSV_DEFINE_STAT(Iax, StreamingCompletionTimeAvg30s);
CSV_DEFINE_STAT(Iax, StreamingCompletionTimeWorst30s);

CSV_DEFINE_STAT(Iax, InstallAverageCompletionTimeWorst30s);
CSV_DEFINE_STAT(Iax, InstallerCompletionTimeAvg30s);
CSV_DEFINE_STAT(Iax, InstallerCompletionTimeWorst30s);
CSV_DEFINE_STAT(Iax, InstallerUnfulfilledCountAvg30s);
CSV_DEFINE_STAT(Iax, InstallerUnfulfilledCountWorst30s);

////////////////////////////////////////////////////////////////////////////////
struct FHttpCounters
{
	FHttpCounters()
		: GetCount(TEXT("Iax/Http/GetCount"), TraceCounterDisplayHint_None)
		, GetBytes(TEXT("Iax/Http/GetBytes"), TraceCounterDisplayHint_Memory)
		, CancelCount(TEXT("Iax/Http/CancelCount"), TraceCounterDisplayHint_None)
		, RetryCount(TEXT("Iax/Http/RetryCount"), TraceCounterDisplayHint_None)
		, ErrorCount(TEXT("Iax/Http/ErrorCount"), TraceCounterDisplayHint_None)
		, DurationTotalMs(TEXT("Iax/Http/DurationTotalMs"), TraceCounterDisplayHint_None)
		, DurationAvgMs(TEXT("Iax/Http/DurationAvgMs"), TraceCounterDisplayHint_None)
	{ }

	FCounterAtomicInt		GetCount;
	FCounterAtomicInt 		GetBytes;
	FCounterAtomicInt 		CancelCount;
	FCounterAtomicInt 		RetryCount;
	FCounterAtomicInt 		ErrorCount;
	FCounterAtomicInt 		DurationTotalMs;
	FCounterAtomicInt 		DurationAvgMs;
};
FHttpCounters HttpCounters;

////////////////////////////////////////////////////////////////////////////////
struct FInstallerCounters
{
	FInstallerCounters()
		: InstallCount(TEXT("Iax/Installer/InstallCount"), TraceCounterDisplayHint_None)
		, InflightCount(TEXT("Iax/Installer/InflightCount"), TraceCounterDisplayHint_None)
		, DownloadedBytes(TEXT("Iax/Installer/DownloadedBytes"), TraceCounterDisplayHint_Memory)
		, DurationAvgMs(TEXT("Iax/Installer/DurationAvgMs"), TraceCounterDisplayHint_None)
		, CacheHitAvgPct(TEXT("Iax/Installer/CacheHitAvgPct."), TraceCounterDisplayHint_None)
		, PendingDownloadBytes(TEXT("Iax/Installer/PendingDownloadBytes"), TraceCounterDisplayHint_Memory)
	{ }

	FCounterAtomicInt 		InstallCount;
	FCounterAtomicInt 		InflightCount;
	FCounterAtomicInt 		DownloadedBytes;
	std::atomic_uint64_t	DurationTotalMs{0};
	FCounterAtomicInt 		DurationAvgMs;
	FCounterAtomicInt 		CacheHitAvgPct;
	std::atomic_uint64_t	CacheHitTotalPct{0};
	FCounterAtomicInt 		PendingDownloadBytes;
};
FInstallerCounters InstallerCounters;
static std::atomic<EOnDemandInstallPressure> GInstallPressure{EOnDemandInstallPressure::Normal};

////////////////////////////////////////////////////////////////////////////////
struct FInstallerAnalytics
{
	void Lock()		{ Mutex.Lock(); }
	void Unlock()	{ Mutex.Unlock(); }
	static FMutex Mutex; 

	uint64 InstallCount = 0;
	uint64 InstallErrorCount = 0;
	uint64 InstallCacheMissCount = 0;
	uint64 DownloadedBytes = 0;
	uint64 TotalInstallDurationMs = 0;
	double TotalCacheHitRatio = 0.0;
};
FMutex FInstallerAnalytics::Mutex;
static FInstallerAnalytics InstallerAnalytics;

////////////////////////////////////////////////////////////////////////////////
struct FInstallCacheAnalytics
{
	static FMutex Mutex; 

	// Stats not associated with a particular CAS
	struct FShared
	{
		uint64 ResolveErrorCount = 0;
	};

	static FShared Shared;

	// CAS specific stats
	uint64 VerificationRemovedBlockCount = 0;
	uint64 FlushCount = 0;
	uint64 FlushErrorCount = 0;
	uint64 FlushedBytes = 0;
	uint64 DefragFlushCount = 0;
	uint64 DefragFlushErrorCount = 0;
	uint64 DefragFlushedBytes = 0;
	uint64 PurgedBytes = 0;
	uint64 PurgeCount = 0;
	uint64 PurgeErrorCount = 0;
	uint64 DefragCount = 0;
	uint64 DefragErrorCount = 0;
	uint64 EvictedBytes = 0;
	uint64 JournalCommitCount = 0;
	uint64 JournalCommitErrorCount = 0;
	uint64 ReadCount = 0;
	uint64 ReadErrorCount = 0;
	uint64 MaxCacheSize = 0;
	uint64 MaxCacheUsageSize = 0;
	uint64 MaxReferencedBlockSize = 0;
	uint64 MaxReferencedSize = 0;
	uint64 MaxFragmentedSize = 0;

	double TotalFragmentionRatio = 0.0;
	double DefraggedBlockFragmentionRatio = 0.0;

	FOnDemandInstallCacheStats::FChunkAgeBucketTracker RemovedChunkCreationTicks;

	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;

	void Reset()
	{
		EOnDemandInstallCasType LocalCasType = CasType;
		*this = FInstallCacheAnalytics{ .CasType = LocalCasType };
	}

	static TStaticArray<TOptional<FInstallCacheAnalytics>, EOnDemandInstallCasType::Count> ByCasType;

	// Returns null for a CAS type that is not configured or not valid, see FOnDemandInstallCacheStats::OnCasConfigured
	static FInstallCacheAnalytics* Get(EOnDemandInstallCasType CasType)
	{
		return CasType < EOnDemandInstallCasType::Count ? ByCasType[CasType].GetPtrOrNull() : nullptr;
	}
};
FMutex FInstallCacheAnalytics::Mutex;
FInstallCacheAnalytics::FShared FInstallCacheAnalytics::Shared;
TStaticArray<TOptional<FInstallCacheAnalytics>, EOnDemandInstallCasType::Count> FInstallCacheAnalytics::ByCasType;

////////////////////////////////////////////////////////////////////////////////
struct FInstallCacheCounters
{
	FInstallCacheCounters(EOnDemandInstallCasType InCasType)
		: MaxCacheSize(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/MaxCacheSize"),			LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, CacheSize(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/CacheSize"),				LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, FlushedBytes(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/WriteBytes"),			LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, FlushCount(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/WriteCount"),			LexToString(InCasType)), TraceCounterDisplayHint_None)
		, InMemoryBytes(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/InMemoryBytes"),			LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, InMemoryCount(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/InMemoryCount"),			LexToString(InCasType)), TraceCounterDisplayHint_None)
		, ReadBytes(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/ReadBytes"),				LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, ReadCount(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/ReadCount"),				LexToString(InCasType)), TraceCounterDisplayHint_None)
		, PurgeCount(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/PurgeCount"),			LexToString(InCasType)), TraceCounterDisplayHint_None)
		, DefragCount(TraceCounterNameType_Dynamic,				*FString::Printf(TEXT("Iax/InstallCache/%s/DefragCount"),			LexToString(InCasType)), TraceCounterDisplayHint_None)
		, EvictedBytes(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/EvictedBytes"),			LexToString(InCasType)), TraceCounterDisplayHint_Memory)
		, ReadErrorCount(TraceCounterNameType_Dynamic,			*FString::Printf(TEXT("Iax/InstallCache/%s/ReadErrorCount"),		LexToString(InCasType)), TraceCounterDisplayHint_None)
		, ReadDecodeErrorCount(TraceCounterNameType_Dynamic,	*FString::Printf(TEXT("Iax/InstallCache/%s/ReadDecodeErrorCount"),	LexToString(InCasType)), TraceCounterDisplayHint_None)
		, RemovedChunkCreationTicks(LexToString(InCasType))
		, CasType(InCasType)
	{ }

	FCounterAtomicInt MaxCacheSize;
	FCounterAtomicInt CacheSize;
	FCounterAtomicInt FlushedBytes;
	FCounterAtomicInt FlushCount;
	FCounterAtomicInt InMemoryBytes;
	FCounterAtomicInt InMemoryCount;
	FCounterAtomicInt ReadBytes;
	FCounterAtomicInt ReadCount;
	FCounterAtomicInt PurgeCount;
	FCounterAtomicInt DefragCount;
	FCounterAtomicInt EvictedBytes;
	FCounterAtomicInt ReadErrorCount;
	FCounterAtomicInt ReadDecodeErrorCount;

	struct FCounterAtomicChunkAgeBucket : FOnDemandChunkAgeBucketBase
	{
		FCounterAtomicInt Count;
#if CSV_PROFILER_STATS
		FCsvDeclaredStat CsvDeclaredStat;
#endif

		FCounterAtomicChunkAgeBucket(const TCHAR* CasTypeStr, FTimespan InMax)
			: FOnDemandChunkAgeBucketBase(CasTypeStr, InMax)
			, Count(TraceCounterNameType_Dynamic, *FString::Printf(TEXT("Iax/InstallCache/%s/Evicted%s"), CasTypeStr, *GetNameString()), TraceCounterDisplayHint_None)
#if CSV_PROFILER_STATS
			, CsvDeclaredStat(*FString::Printf(TEXT("%s_Evicted%s"), CasTypeStr, *GetNameString()), CSV_CATEGORY_INDEX(Iax))
#endif
		{}

		void UpdateCsv() const
		{
#if CSV_PROFILER_STATS
			FCsvProfiler::RecordCustomStat(CsvDeclaredStat.Name, CsvDeclaredStat.CategoryIndex, static_cast<int32>(Count.Get()), ECsvCustomStatOp::Set);
#endif
		}

		int64 GetCount() const { return Count.Get(); }
		void SetCount(int64 InCount) { Count.Set(InCount); }
		void AddCount(int64 InCount) { Count.Add(InCount); }
	};

	using FCounterAtomicChunkAgeBucketTracker = TOnDemandChunkAgeBucketTracker<FCounterAtomicChunkAgeBucket>;
	FCounterAtomicChunkAgeBucketTracker RemovedChunkCreationTicks;

	void Reset()
	{
		for (FCounterAtomicInt* Counter : { &MaxCacheSize, &CacheSize, &FlushedBytes, &FlushCount, &InMemoryBytes, &InMemoryCount, &ReadBytes,
			&ReadCount, &PurgeCount, &DefragCount, &EvictedBytes, &ReadErrorCount, &ReadDecodeErrorCount })
		{
			Counter->Set(0);
		}

		for (FCounterAtomicChunkAgeBucket& Bucket : RemovedChunkCreationTicks.Buckets)
		{
			Bucket.SetCount(0);
		}
	}

	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;

	// Stats not associated with a particular CAS
	struct FShared
	{
		FCounterAtomicInt ResolveErrorCount{ TEXT("Iax/InstallCache/Shared/ResolveErrorCount"), TraceCounterDisplayHint_None };
	};

	static FShared Shared;

	static TStaticArray<TOptional<FInstallCacheCounters>, EOnDemandInstallCasType::Count> ByCasType;

	// Returns null for a CAS type that is not configured or not valid, see FOnDemandInstallCacheStats::OnCasConfigured
	static FInstallCacheCounters* Get(EOnDemandInstallCasType CasType)
	{
		return CasType < EOnDemandInstallCasType::Count ? ByCasType[CasType].GetPtrOrNull() : nullptr;
	}
};
FInstallCacheCounters::FShared FInstallCacheCounters::Shared;
TStaticArray<TOptional<FInstallCacheCounters>, EOnDemandInstallCasType::Count> FInstallCacheCounters::ByCasType;

////////////////////////////////////////////////////////////////////////////////

void FOnDemandIoBackendStats::Construct()
{
	GAnalyticsStartTiming = FPlatformTime::Seconds();

	OnApplicationResumeHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddRaw(this, &FOnDemandIoBackendStats::OnApplicationResume);

	EndFrameDelegateHandle = FCoreDelegates::OnEndFrame.AddLambda([this]()
		{
			UpdatePerFrameStats();
			UpdateCSVValues();
			PrintPeriodicLogging();
		});

#if UE_ENABLE_ONSCREEN_STATISTICS
	ResetStatisticsCommand = FConsoleCommandPtr(IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("iax.ResetOnScreenStatistics"),
		TEXT("Resets the values shown by the IAX debug hud."),
		FConsoleCommandDelegate::CreateLambda([this]() -> void
			{
				ResetOnScreenStatistics();
			}),
		ECVF_Default));
#endif // UE_ENABLE_ONSCREEN_STATISTICS
#if CSV_PROFILER_STATS
	CSVProfileEndRequestedHandle = FCsvProfiler::Get()->OnCSVProfileEndRequested().AddRaw(this, &FOnDemandIoBackendStats::OnCSVProfileEndRequested);
#endif
}

void FOnDemandIoBackendStats::Destruct()
{
	FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(OnApplicationResumeHandle);
	FCoreDelegates::OnEndFrame.Remove(EndFrameDelegateHandle);
#if CSV_PROFILER_STATS
	FCsvProfiler::Get()->OnCSVProfileEndRequested().Remove(CSVProfileEndRequestedHandle);
#endif
}

void FOnDemandIoBackendStats::UpdateCSVValues()
{
	// Always-on minimal Iax CSV counters.
	CSV_CUSTOM_STAT_DEFINED(DiskWriteRateMBps, GCacheWriteRate.Get(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT_DEFINED(HttpGetBytes, CSV_TRACK_COUNTER_DELTA_INT(HttpCounters.GetBytes), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT_DEFINED(HttpDurationAvgMs, int32(HttpCounters.DurationAvgMs.Get()), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT_DEFINED(HttpActiveRateMBps, GHttpActiveRateMBps, ECsvCustomStatOp::Set);

	// Diagnostic gated behind iax.CsvStats.Verbose
	if (!GIaxCsvStatsVerbose)
	{
		return;
	}

	CSV_CUSTOM_STAT_DEFINED(InstallAverageCompletionTimeWorst30s, GCacheInstallDurationAverage30s.Get(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT_DEFINED(InstallUnfulfilledCountWorst30s, GInstallCacheUnfulfilledRequests30s.GetAverage(), ECsvCustomStatOp::Set);

	// Streaming cache stats
	{
		constexpr uint8 RequestType = (uint8)EHttpRequestType::Streaming;
		const int64 RequestCompletedCount = GTotalCompleteCount[RequestType].Get();
		const int64 RequestedCount = GTotalResolveCount[RequestType].Get();
		const double StreamingCacheCompletionRatio = RequestedCount != 0 ? (double)RequestCompletedCount / (double)RequestedCount : 0.0;

		CSV_CUSTOM_STAT_DEFINED(StreamingCacheWriteCount, CSV_TRACK_COUNTER_DELTA_INT(GCacheWriteCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCacheWriteBytes, CSV_TRACK_COUNTER_DELTA_INT(GCacheWrittenBytes), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCacheDecodeErrorCount, CSV_TRACK_COUNTER_DELTA_INT(GCacheDecodeErrorCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCacheReadBytes, CSV_TRACK_COUNTER_DELTA_INT(GCacheReadBytes), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCacheReadMemoryBytes, CSV_TRACK_COUNTER_DELTA_INT(GCacheReadMemory), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCacheReadDiskBytes, CSV_TRACK_COUNTER_DELTA_INT(GCacheReadDisk), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCompletionRatio, StreamingCacheCompletionRatio, ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCompletionTimeAvg30s, GCacheStreamingDurationAverage30s.Get(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCompletionTimeWorst30s, GStreamingRollingAverage30s.GetMaxAverage(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingUnfulfilledCountWorst30s, GStreamingCacheUnfulfilledRequests30s.GetAverage(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingCachePendingBytes, (int32)GCachePendingBytes.Get(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingTotalRequestedCount, (int32)GTotalRequestedCount[RequestType].Get(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(StreamingTotalLoadCount, (int32)RequestedCount, ECsvCustomStatOp::Set);
	}

	// Install cache stats
	{
		constexpr uint8 RequestType = (uint8)EHttpRequestType::Installed;
		#define DEFINE_CUSTOM_CAS_STATS_FOR_CSV(InCasType) \
			{ \
				FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(EOnDemandInstallCasType::InCasType); \
				const int64 RequestedCount = GTotalResolveCount[RequestType].Get(); \
				const double InstallCacheCompletionRatio = RequestedCount != 0 ? (double)GTotalCompleteCount[RequestType].Get() / (double)GTotalResolveCount[RequestType].Get() : 0.0; \
				if (InstallCacheCounters) \
				{ \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCachePurgeCount, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->PurgeCount), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheDefragCount, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->DefragCount), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheWriteCount, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->FlushCount), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheWriteBytes, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->FlushedBytes), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheDecodeErrorCount, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->ReadDecodeErrorCount), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheReadBytes, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->ReadBytes), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheReadCount, CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT(InstallCacheCounters->ReadCount), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheEvictedKB, BytesToKB(CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA(InstallCacheCounters->EvictedBytes)), ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheCompletionRatio, InstallCacheCompletionRatio, ECsvCustomStatOp::Set) \
					CSV_CUSTOM_STAT_DEFINED(InCasType##_InstallCacheInMemoryBytes, (int32)InstallCacheCounters->InMemoryBytes.Get(), ECsvCustomStatOp::Set) \
					for (const FInstallCacheCounters::FCounterAtomicChunkAgeBucketTracker::FAgeBucket& Bucket : InstallCacheCounters->RemovedChunkCreationTicks.Buckets) \
					{ \
						Bucket.UpdateCsv(); \
					} \
				} \
			}

		ON_DEMAND_INSTALL_CAS_TYPE_LIST(DEFINE_CUSTOM_CAS_STATS_FOR_CSV)
		#undef DEFINE_CUSTOM_CAS_STATS_FOR_CSV
	}

	// Installer stats
	{
		const int64 InstallCount		= InstallerCounters.InstallCount.Get();
		const uint64 DurationTotalMs	= InstallerCounters.DurationTotalMs;
		const double DurationAvgMs		= InstallCount > 0 ? double(DurationTotalMs) / double(InstallCount) : 0;
		const int64 CacheHitTotalPct 	= InstallerCounters.CacheHitTotalPct;
		const double CacheHitAvgPct		= InstallCount > 0 ? double(CacheHitTotalPct) / double(InstallCount) : 0;
		CSV_CUSTOM_STAT_DEFINED(InstallerInstallCount, CSV_TRACK_COUNTER_DELTA_INT(InstallerCounters.InstallCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerInflightCount, CSV_TRACK_COUNTER_DELTA_INT(InstallerCounters.InflightCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerDownloadedBytes, CSV_TRACK_COUNTER_DELTA_INT(InstallerCounters.DownloadedBytes), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerDurationAvgMs, int32(FMath::RoundToInt64(DurationAvgMs)), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerAvgCacheHitPct, int32(FMath::RoundToInt64(CacheHitAvgPct)), ECsvCustomStatOp::Set);

		CSV_CUSTOM_STAT_DEFINED(InstallerCompletionTimeAvg30s, GInstallerDurationAverage30s.Get(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerCompletionTimeWorst30s, GInstallerRollingAverage30s.GetMaxAverage(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerUnfulfilledCountAvg30s, GInstallerUnfulfilledRequests30s.GetAverage(), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(InstallerUnfulfilledCountWorst30s, GInstallerUnfulfilledRequests30s.GetMaxAverage(), ECsvCustomStatOp::Set);
	}

	// HTTP stats
	{
		// HttpGetBytes and HttpDurationAvgMs are always-on and recorded at the top of UpdateCSVValues().
		CSV_CUSTOM_STAT_DEFINED(HttpGetCount, CSV_TRACK_COUNTER_DELTA_INT(HttpCounters.GetCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(HttpRetryCount, CSV_TRACK_COUNTER_DELTA_INT(HttpCounters.RetryCount), ECsvCustomStatOp::Set);
		CSV_CUSTOM_STAT_DEFINED(HttpErrorCount, CSV_TRACK_COUNTER_DELTA_INT(HttpCounters.ErrorCount), ECsvCustomStatOp::Set);
	}
}

void FOnDemandIoBackendStats::UpdatePerFrameStats()
{
	GCacheWriteRate.Set(GWriteRate.GetMegabytesPerSecond());

	GCacheInstallDurationAverage30s.Set(GInstallRollingAverage30s.GetAverage());
	GCacheStreamingDurationAverage30s.Set(GStreamingRollingAverage30s.GetAverage());
	GInstallerDurationAverage30s.Set(GInstallerRollingAverage30s.GetAverage());

	auto ResolveDelta = [](uint8 Idx) -> int64
	{
		return GTotalResolveCount[Idx].Get() - GTotalCompleteCount[Idx].Get();
	};

	int64 StreamingResolvedDelta = ResolveDelta((uint8)EHttpRequestType::Streaming);
	int64 InstallResolvedDelta = ResolveDelta((uint8)EHttpRequestType::Installed);
	GStreamingCacheUnfulfilledRequests30s.Submit(StreamingResolvedDelta);
	GInstallCacheUnfulfilledRequests30s.Submit(InstallResolvedDelta);
	GInstallerUnfulfilledRequests30s.Submit(InstallerCounters.InflightCount.Get());

	UpdateHttpThroughputStats();
	UpdateHttpActiveStats();
}

void FOnDemandIoBackendStats::UpdateHttpActiveStats()
{
	IOnDemandIoStore* Store = TryGetOnDemandIoStore();
	if (Store == nullptr)
	{
		return;
	}

	// The amount of active time each current throughput value is measured over
	constexpr uint32 HttpActiveRateWindowMs = 1000;

	static FOnDemandHttpStats Stats;
	static uint32 LastPeriodCount = 0;
	static uint32 WindowStartKiB = 0;
	static uint32 WindowStartMs = 0;

	Store->GetHttpStats(Stats);

	FOnDemandHttpActiveStats Active;
	Stats.GetActiveStats(Active);

	// Only active time counts towards the window so a long period of no requests does not dilute the rate
	const uint32 TotalRecvKiB = Stats.GetTotalRecvKiB();
	const uint32 WindowMs = Active.ActiveMs - WindowStartMs;
	if (WindowMs >= HttpActiveRateWindowMs)
	{
		const uint32 WindowKiB = TotalRecvKiB - WindowStartKiB;
		GHttpActiveRateMBps = (static_cast<double>(WindowKiB) / 1024.0) / (static_cast<double>(WindowMs) / 1000.0);

		WindowStartKiB = TotalRecvKiB;
		WindowStartMs = Active.ActiveMs;
	}

	// The http client only keeps the most recent period. Two completing within one frame are both too short to be the peak.
	if (Active.PeriodCount == LastPeriodCount || Active.LastPeriodMs == 0)
	{
		LastPeriodCount = Active.PeriodCount;
		return;
	}

	LastPeriodCount = Active.PeriodCount;

	const double RateBPS = static_cast<double>(uint64(Active.LastPeriodKiB) << 10) / (static_cast<double>(Active.LastPeriodMs) / 1000.0);
	GHttpActiveRatePeakBPS = FMath::Max(GHttpActiveRatePeakBPS, RateBPS);
}

/**
 * Do be aware that if the client stalls for long enough we can start to 'miss' buckets and their data will not be recorded.
 * However if the client is stalling for that long we have bigger problems than missing throughput data so this is probably
 * fine. If we ever do want to harden against this then we should look at pushing the update data from the 'IoService.Http'
 * thread instead.
 */
void FOnDemandIoBackendStats::UpdateHttpThroughputStats()
{
	IOnDemandIoStore* Store = TryGetOnDemandIoStore();
	if (Store == nullptr)
	{
		return;
	}

	// The length of time each bucket from the internal http client represents. We should consider surfacing this value
	// from the http client rather than hard coding.
	constexpr int64 HttpThroughputBucketMs = 1000;

	static FOnDemandHttpStats Stats;
	static uint32 LastMarker = 0;

	Store->GetHttpStats(Stats);

	// A LastMarker of zero makes the first call treat every bucket still held by the ring as new, which
	// is what we want because nothing has been counted yet. The clamp below caps it at the ring size.
	const uint32 Marker = Stats.GetRecvSampleMarker();

	// Early out if we have no new buckets to inspect
	const uint32 ElapsedBuckets = Marker - LastMarker;
	if (ElapsedBuckets == 0)
	{
		return;
	}

	LastMarker = Marker;

	const uint32 NewBucketCount = FMath::Min(ElapsedBuckets, uint32(FOnDemandHttpStats::SAMPLE_COUNT));

	uint32 Samples[FOnDemandHttpStats::SAMPLE_COUNT] = {};
	Stats.GetRecvKiBps(Samples);

	int64 Bytes = 0;
	int64 TimeMs = 0;

	for (uint32 Index = 0; Index < NewBucketCount; ++Index)
	{
		if (Samples[Index] == 0)
		{
			continue; // Skip buckets where no data transfer occurred
		}

		Bytes += int64(Samples[Index]) << 10;
		TimeMs += HttpThroughputBucketMs;
		GHttpThroughputRatePeakBPS = FMath::Max(GHttpThroughputRatePeakBPS, int64(Samples[Index]) << 10);
	}

	GHttpThroughputBytes.Add(Bytes);
	GHttpThroughputTimeMs.Add(TimeMs);

#if !UE_SERVER
	if (IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface())
	{
		const double ThroughputRateBPS = TimeMs > 0 ? static_cast<double>(Bytes) / (static_cast<double>(TimeMs) / 1000.0) : 0.0;
		const int32 ThroughputRateKbps = FMath::RoundToInt32(ThroughputRateBPS / UE::BandwidthAllocatorInterface::KilobitsToBytesConversionValue);
		BAInterface->ReportBandwidthUtilizationKbps(TEXT("HttpDispatcher"), ThroughputRateKbps);
	}
#endif // !UE_SERVER
}

void FOnDemandIoBackendStats::PrintPeriodicLogging()
{
	if (GIasStatisticsLogInterval <= 0.f)
	{
		return;
	}

	static double LastLogTime = 0.0;
	if (double Time = FPlatformTime::Seconds(); Time - LastLogTime > (double)GIasStatisticsLogInterval)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Stats:");
		UE_LOGF(LogIoStoreOnDemand, Log, "===============");

		static constexpr float OneOver1024 = 1.0f / 1024.0f;

		int32 CGetCount = int32(GCacheGetCount.Get());
		int32 CErrorCount = int32(GCacheErrorCount.Get());
		int32 CPutCount = int32(GCachePutCount.Get());
		int32 CPutExistingCount = int32(GCachePutExistingCount.Get());
		int32 CPutRejectCount = int32(GCachePutRejectCount.Get());

		float CCachedKiB = (float)GCacheCachedBytes.Get() * OneOver1024;
		float CWrittenKiB = (float)GCacheWrittenBytes.Get() * OneOver1024;
		float CEvictedKiB = (float)GCacheEvictedBytes.Get() * OneOver1024;
		float CReadKiB = (float)GCacheReadBytes.Get() * OneOver1024;
		float CRejectedKiB = (float)GCacheRejectBytes.Get() * OneOver1024;

		if (BackendStatus.IsCacheEnabled())
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "StreamingCache: Count=%d, CachedKiB=%d, WrittenKiB=%d, ReadKiB=%d, EvictedKiB=%d, RejectedKiB=%d, Get=%d, Error=%d, Put=%d, PutReject=%d, PutExisting=%d",
				(int32)GCacheCachedEntries.Get(), (int32)CCachedKiB, (int32)CWrittenKiB, (int32)CReadKiB,
				(int32)CEvictedKiB, (int32)CRejectedKiB, CGetCount, CErrorCount, CPutCount, CPutRejectCount, CPutExistingCount);
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "StreamingCache: Disabled");
		}

		auto HttpLog = [](const TCHAR* Title, EHttpRequestType Type)
			{
				UE_LOGF(LogIoStoreOnDemand, Log, "Http: Category: %ls, DownloadedKiB=%d, Get=%d, Retry=%d, Cancel=%d, Error=%d, CurPending=%d, CurDurationMsAvg=%d, CurDurationMsMax=%d, LocalSourceKiB=%d, LocalSourceGet=%d",
					Title,
					(int32)((float)GHttpDownloadedBytes[(uint8)Type].Get() * OneOver1024),
					(int32)GHttpGetCount[(uint8)Type].Get(),
					(int32)GHttpRetryCount[(uint8)Type].Get(),
					(int32)GHttpCancelCount[(uint8)Type].Get(),
					(int32)GHttpErrorCount[(uint8)Type].Get(),
					(int32)GHttpPendingCount[(uint8)Type].Get(),
					(int32)GHttpDurationMsAvg[(uint8)Type].load(std::memory_order_relaxed),
					GHttpDurationMsMax[(uint8)Type].load(std::memory_order_relaxed),
					(int32)((float)GHttpLocalSourceBytes[(uint8)Type].Get() * OneOver1024),
					(int32)GHttpLocalSourceCount[(uint8)Type].Get());
			};

		HttpLog(TEXT("Streaming"), EHttpRequestType::Streaming);
		HttpLog(TEXT("Install"), EHttpRequestType::Installed);

		{
			const int64 InstallCount		= InstallerCounters.InstallCount.Get();
			const uint64 DurationTotalMs	= InstallerCounters.DurationTotalMs;
			const double DurationAvgMs		= InstallCount > 0 ? double(DurationTotalMs) / double(InstallCount) : 0;
			const int64 CacheHitTotalPct 	= InstallerCounters.CacheHitTotalPct;
			const double CacheHitAvgPct		= InstallCount > 0 ? double(CacheHitTotalPct) / double(InstallCount) : 0;

			UE_LOGF(LogIoStoreOnDemand, Log, "Installer: InstallCount=%lld, AvgDuration: %d, AvgCacheHitPct=%.2lf",
				InstallCount, int32(DurationAvgMs), CacheHitAvgPct);
		}

		for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
		{
			if (const FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType))
			{
				const int64 WriteCount = InstallCacheCounters->FlushCount.Get();
				const int64 WriteBytes = InstallCacheCounters->FlushedBytes.Get();
				const int64 EvictionBytes = InstallCacheCounters->EvictedBytes.Get();
				UE_LOGF(LogIoStoreOnDemand, Log, "%ls InstallCache: WriteCount=%lld, WriteBytes=%.2lf MiB, EvictedBytes=%.2lf MiB",
					LexToString(CasType), WriteCount, double(WriteBytes) / 1024.0 / 1024.0, double(EvictionBytes) / 1024.0 / 1024.0);
			}
		}

		LastLogTime = Time;
	}
}

void FOnDemandIoBackendStats::ResetOnScreenStatistics()
{
#if UE_ENABLE_ONSCREEN_STATISTICS

#define UE_IAX_RESET_COUNTER(Counter) {for(auto& Value:Counter){Value.Set(0);}}	
#define UE_IAX_RESET_VALUE(Counter) {for(auto& Value:Counter){Value.store(0, std::memory_order_relaxed);}}

	UE_IAX_RESET_COUNTER(GHttpDownloadedBytes);
	UE_IAX_RESET_COUNTER(GHttpGetCount);
	UE_IAX_RESET_VALUE(GHttpDurationMsAvg);
	UE_IAX_RESET_COUNTER(GHttpRetryCount);

	GHttpCdnCacheHit.store(0, std::memory_order_relaxed);
	GHttpCdnCacheMiss.store(0, std::memory_order_relaxed);
	GHttpCdnCacheUnknown.store(0, std::memory_order_relaxed);

	GCacheRejectBytes.Set(0);
	GCacheReadBytes.Set(0);
	GCacheWrittenBytes.Set(0);
	GCacheGetCount.Set(0);
	GCacheEvictedBytes.Set(0);

	GCacheDecodeErrorCount.Set(0);

	UE_IAX_RESET_COUNTER(GHttpDecodeErrorCount);
	UE_IAX_RESET_COUNTER(GHttpErrorCount);

	bValuesValidForAnalytics = false;

#undef UE_IAX_RESET_COUNTER

#endif // UE_ENABLE_ONSCREEN_STATISTICS
}

#if UE_ENABLE_ONSCREEN_STATISTICS

/** Strips a leading 'http://' or 'https://'. */
static FAnsiStringView StripUrlScheme(FAnsiStringView Url)
{
	const FAnsiStringView HttpsScheme = ANSITEXTVIEW("https://");
	if (Url.StartsWith(HttpsScheme, ESearchCase::IgnoreCase))
	{
		return Url.RightChop(HttpsScheme.Len());
	}

	const FAnsiStringView HttpScheme = ANSITEXTVIEW("http://");
	if (Url.StartsWith(HttpScheme, ESearchCase::IgnoreCase))
	{
		return Url.RightChop(HttpScheme.Len());
	}

	return Url;
}

/** One host group reduced to the entries the hud draws for it. */
struct FHostGroupStatRow
{
	FString Name;
	/** Empty when the group has no host in use. */
	FString Url;
	/** Which host of how many is in use, or why the group is not usable. */
	FString Status;
	const TCHAR* Glyph = nullptr;
	EIaxStatLineType Type = EIaxStatLineType::Info;
	bool bConnected = false;
};

#endif // UE_ENABLE_ONSCREEN_STATISTICS

void GetIaxHttpDownloadedBytes(uint64& OutIasBytes, uint64& OutIadBytes)
{
	OutIasBytes = uint64(GHttpDownloadedBytes[(uint8)EHttpRequestType::Streaming].Get());
	OutIadBytes = uint64(GHttpDownloadedBytes[(uint8)EHttpRequestType::Installed].Get());
}

bool GatherIaxOnScreenStatLines(TArray<FIaxStatLine>& OutLines, const FIaxStatLineOptions& Options)
{
#if UE_ENABLE_ONSCREEN_STATISTICS
	if (FOnDemandIoBackendStats::Get() == nullptr)
	{
		OutLines.Reset();
		return false;
	}

	const bool bExtendedInstallCache = Options.InstallCacheDetail == EIaxStatDetail::Extended;

	// 1 backend status + 1 host group summary + 1 IAX Http summary + 1 IAS Http + 1 IAD Http
	// + 1 CDN cache + 1 streaming cache + 1 streaming cache errors + 1 shared install cache
	const int32 NumFixedLines = 9;
	// Per install CAS, extended emits usage, writes, reads, analytics totals, peaks, evicted chunk ages
	// and errors, while condensed emits a single summary line plus errors
	const int32 NumLinesPerInstallCas = bExtendedInstallCache ? 7 : 2;
	OutLines.Reset(NumFixedLines + (NumLinesPerInstallCas * EOnDemandInstallCasType::Count) + FOnDemandHostGroupRegistry::Get().GetNumHostGroups());

	const FBackendStatus* BackendStatus = FOnDemandIoBackendStats::Get()->GetBackendStatus();

	auto AddInfo = [&OutLines](FString Text) { OutLines.Emplace(MoveTemp(Text), EIaxStatLineType::Info); };
	auto AddError = [&OutLines](FString Text) { OutLines.Emplace(MoveTemp(Text), EIaxStatLineType::Error); };

	// Backend status
	{
		TStringBuilder<256> BackendStatusText;
		BackendStatusText << TEXT("IAS Status: ");
		BackendStatus->ToString(BackendStatusText);

		{
			BackendStatusText.Append(" | HttpMaxRange: ");

			const int32 MaxRange = GHttpIoDispatcherMaxRangeKiB;
			if (MaxRange < 0)
			{
				BackendStatusText.Append("Unlimited");
			}
			else if (MaxRange == 0)
			{
				BackendStatusText.Append("Single");
			}
			else
			{
				BackendStatusText.Appendf(TEXT("%d KiB"), MaxRange);
			}

			BackendStatusText.Append(" | DevMode: ");
			BackendStatusText.Append(IsDevModeEnabled() ? TEXT("Enabled") : TEXT("Disabled"));
		}

		AddInfo(FString(BackendStatusText.ToView()));
	}

	// A line per group crowds out the rest of the hud, so connected groups are folded into the summary line and
	// only the ones needing attention are listed.
	{
		const bool bExtendedHostGroups = Options.HostGroupDetail == EIaxStatDetail::Extended;

		TArray<FHostGroupStatRow> Rows;
		int32 NumConnected = 0;
		int32 NumOnFallback = 0;
		int32 NumDown = 0;

		FOnDemandHostGroupRegistry::Get().ForEachHostGroup([&Rows, &NumConnected, &NumOnFallback, &NumDown](TConstArrayView<FName> Names, const FOnDemandHostGroup& HostGroup)
			{
				FHostGroupStatRow& Row = Rows.AddDefaulted_GetRef();

				static constexpr int32 MaxNamesLength = 64;
				static constexpr FStringView Ellipsis = TEXTVIEW("...");

				TStringBuilder<128> JoinedNames;
				JoinedNames.Join(Names, TEXT(", "));
				if (JoinedNames.Len() > MaxNamesLength)
				{
					JoinedNames.RemoveSuffix(JoinedNames.Len() - (MaxNamesLength - Ellipsis.Len()));
					JoinedNames << Ellipsis;
				}

				Row.Name = FString(JoinedNames.ToView());

				const int32 PrimaryIndex = HostGroup.GetPrimaryIndex();
				if (PrimaryIndex == INDEX_NONE)
				{
					++NumDown;
					Row.Glyph = TEXT("!");
					Row.Status = TEXT("down");
					Row.Type = EIaxStatLineType::Error;
					return;
				}

				Row.Status = FString::Printf(TEXT("host %d/%d"), PrimaryIndex + 1, HostGroup.GetUrls().Num());

				TStringBuilder<128> UrlText;
				UrlText << StripUrlScheme(HostGroup.GetUrl(PrimaryIndex));
				Row.Url = FString(UrlText.ToView());

				if (PrimaryIndex == 0)
				{
					++NumConnected;
					Row.bConnected = true;
					Row.Glyph = TEXT("+");
				}
				else
				{
					++NumOnFallback;
					Row.Glyph = TEXT("~");
					Row.Type = EIaxStatLineType::Warning;
				}
			});

		if (!Rows.IsEmpty())
		{
			TStringBuilder<128> Summary;
			Summary << TEXT("HostGroups: ") << Rows.Num() << TEXT(" - ");

			if (NumConnected == Rows.Num())
			{
				Summary << TEXT("all connected");
			}
			else
			{
				bool bNeedsSeparator = false;
				auto AppendCount = [&Summary, &bNeedsSeparator](int32 Count, const TCHAR* Label)
					{
						if (Count == 0)
						{
							return;
						}

						if (bNeedsSeparator)
						{
							Summary << TEXT(", ");
						}

						Summary << Count << TEXT(" ") << Label;
						bNeedsSeparator = true;
					};

				AppendCount(NumConnected, TEXT("connected"));
				AppendCount(NumOnFallback, TEXT("on fallback"));
				AppendCount(NumDown, TEXT("down"));
			}

			AddInfo(FString(Summary.ToView()));

			// Rows is scratch that dies with this block, so its strings are moved into the lines rather than copied.
			for (FHostGroupStatRow& Row : Rows)
			{
				if (Row.bConnected && !bExtendedHostGroups)
				{
					continue;
				}

				FIaxStatLine::FCells Cells;
				Cells.Emplace(Row.Glyph);
				Cells.Emplace(MoveTemp(Row.Name));
				Cells.Emplace(MoveTemp(Row.Status));

				// The url goes last because its width changes as groups roll over or drop, and from the last
				// column that cannot shift the columns before it.
				if (bExtendedHostGroups && !Row.Url.IsEmpty())
				{
					Cells.Emplace(MoveTemp(Row.Url));
				}

				OutLines.Emplace(MoveTemp(Cells), Row.Type);
			}
		}
	}

	// Overall IAX http stats
	{
		static uint32 DownKiB = 0;
		static uint32 TtfbMs = 0;
		static uint32 RttMs = 0;
		if (IOnDemandIoStore* Store = TryGetOnDemandIoStore(); Store != nullptr)
		{
			double Time = FPlatformTime::Seconds();
			if (static double LastSampleTime = Time; Time - LastSampleTime > 0.5)
			{
				LastSampleTime -= 0.5;
				if (LastSampleTime > 0.5)
				{
					LastSampleTime = Time;
				}

				static FOnDemandHttpStats Stats;
				Store->GetHttpStats(Stats);
				DownKiB = Stats.GetTotalRecvKiB();
				TtfbMs = Stats.GetTimeToFirstByteMs();
				RttMs = Stats.GetRoundTripTimeMs();
			}
		}

		TStringBuilder<256> Builder;
		Builder << TEXT("IAX Http:");
		Builder << TEXT(" Downloaded: ") << FText::AsMemory(uint64(DownKiB) << 10).ToString();
		Builder << TEXT(" - TTFB: ") << TtfbMs << TEXT("ms");
		Builder << TEXT(" - RTT: ") << RttMs << TEXT("ms");

		const int32 NumConcurrentRequests = GHttpNumConcurrentRequests;
		const int32 MaxConcurrentRequests = GHttpRequestQueueLength;
		Builder << TEXT(" - Pending: ") << FText::AsMemory(uint64(InstallerCounters.PendingDownloadBytes.Get())).ToString();
		Builder << TEXT(" - Queue: ") << NumConcurrentRequests << TEXT("/") << MaxConcurrentRequests;

		Builder << TEXT(" (GameState: ") << LexToString(GGameState.load()) << TEXT(")");

		AddInfo(FString(Builder.ToView()));
	}

	// IAX CDN cache rates
#if UE_TRACK_CDN_HIT_STATUS
	{
		TStringBuilder<256> Builder;
		Builder << TEXT("IAX CDN: Hit/Miss/??: ");

		const uint32 CdnCacheHit = GHttpCdnCacheHit.load(std::memory_order_relaxed);
		const uint32 CdnCacheMiss = GHttpCdnCacheMiss.load(std::memory_order_relaxed);
		const uint32 CdnCacheUnknown = GHttpCdnCacheUnknown.load(std::memory_order_relaxed);

		Builder << CdnCacheHit;
		Builder << TEXT("/") << CdnCacheMiss;
		Builder << TEXT("/") << CdnCacheUnknown;

		if (uint32 Total = CdnCacheHit + CdnCacheMiss + CdnCacheUnknown; Total)
		{
			auto AsPercent = [Total](uint32 Value) { return (Value * 100 + (Total >> 1)) / Total; };
			Builder << TEXT(" - ") << AsPercent(CdnCacheHit);
			Builder << TEXT("%/") << AsPercent(CdnCacheMiss);
			Builder << TEXT("%/") << AsPercent(CdnCacheUnknown);
			Builder << TEXT("%");
		}

		AddInfo(FString(Builder.ToView()));
	}
#endif // UE_TRACK_CDN_HIT_STATUS

	// Http stats per request type
	{
		auto HttpStats = [&AddInfo](const TCHAR* Title, EHttpRequestType Type)
			{
				TStringBuilder<256> Builder;
				Builder.Appendf(
					TEXT("%s Http: Downloaded: %s (%d) Avg %d ms | Retries: %d | Pending: %d"),
					Title,
					*FText::AsMemory(GHttpDownloadedBytes[(uint8)Type].Get()).ToString(),
					GHttpGetCount[(uint8)Type].Get(),
					(int32)GHttpDurationMsAvg[(uint8)Type].load(std::memory_order_relaxed),
					GHttpRetryCount[(uint8)Type].Get(),
					GHttpPendingCount[(uint8)Type].Get()
				);

				uint32 NumPaused = GHttpNumPausedRequests[(uint8)Type];
				if (NumPaused > 0)
				{
					Builder.Appendf(TEXT(" | Paused: %d"), NumPaused);
				}

				AddInfo(FString(Builder.ToView()));
			};

		HttpStats(TEXT("IAS"), EHttpRequestType::Streaming);
		HttpStats(TEXT("IAD"), EHttpRequestType::Installed);
	}

	// Install pressure (only shown when not Normal)
	{
		const EOnDemandInstallPressure Pressure = GInstallPressure.load(std::memory_order_relaxed);
		if (Pressure == EOnDemandInstallPressure::Elevated)
		{
			AddInfo(FString::Printf(TEXT("IAD Install Pressure: %s"), LexToString(Pressure)));
		}
		else if (Pressure == EOnDemandInstallPressure::Critical)
		{
			AddError(FString::Printf(TEXT("IAD Install Pressure: %s"), LexToString(Pressure)));
		}
	}

	// Streaming cache
	{
		TStringBuilder<256> CachingText;
		CachingText << TEXT("Streaming Cache: ");
		if (BackendStatus->IsCacheEnabled())
		{
			const float CacheUsagePercent = GCacheMaxBytes > 0 ? 100.f * (float(GCacheCachedBytes.Get()) / float(GCacheMaxBytes)) : 0.f;
			CachingText.Appendf(TEXT(" (%.1f%%) "), CacheUsagePercent);
			CachingText << FText::AsMemory(GCacheCachedBytes.Get()).ToString();
			CachingText << TEXT(" (") << GCacheGetCount.Get() << TEXT(")");
			CachingText << TEXT(" | Write: ") << FText::AsMemory(GCacheWrittenBytes.Get()).ToString();
			CachingText << TEXT(" | Read: ") << FText::AsMemory(GCacheReadBytes.Get()).ToString();
			CachingText << TEXT(" | Evict: ") << FText::AsMemory(GCacheEvictedBytes.Get()).ToString();
			if (GCacheRejectBytes.Get() > 0)
			{
				CachingText << TEXT(" | Rejected: ") << FText::AsMemory(GCacheRejectBytes.Get()).ToString();
			}
			const double SuspendedSeconds = GCacheSuspendedSeconds.Get();
			if (SuspendedSeconds > 0.0)
			{
				CachingText.Appendf(TEXT(" (Suspended: %.2lfs)"), SuspendedSeconds);
			}
		}
		else
		{
			CachingText << TEXTVIEW("Disabled");
		}

		AddInfo(FString(CachingText.ToView()));
	}

	// Streaming cache errors
	if (GHttpDecodeErrorCount[(uint8)EHttpRequestType::Streaming].Get() > 0 || GCacheDecodeErrorCount.Get() > 0 || GHttpErrorCount[(uint8)EHttpRequestType::Streaming].Get() > 0)
	{
		TStringBuilder<256> Builder;
		Builder.Appendf(TEXT("Streaming Cache Errors: Cache Decode: %d | Http Decode: %d | Http: %d"),
			GCacheDecodeErrorCount.Get(),
			GHttpDecodeErrorCount[(uint8)EHttpRequestType::Streaming].Get(),
			GHttpErrorCount[(uint8)EHttpRequestType::Streaming].Get()
		);
		AddError(FString(Builder.ToView()));
	}

	// Install cache
	//
	// The extended detail level reports everything FOnDemandInstallCacheStats tracks, while condensed keeps a
	// single summary line per CAS plus any errors.
	//
	// FOnDemandInstallCacheStats feeds two backing stores and both are reported here:
	// FInstallCacheCounters holds session totals, while FInstallCacheAnalytics accumulates values that are
	// reset every time analytics are reported, so anything sourced from the latter is labeled as such.
	// FInstallCacheAnalytics::MaxCacheSize and RemovedChunkCreationTicks mirror the counters, so those two
	// are only displayed from the counters.
	auto ChunkAgeLabel = [](FTimespan Max) -> FString
	{
		if (Max == FTimespan::MaxValue())
		{
			return TEXT("Max");
		}
		if (Max < FTimespan{ 0, 0, 1, 0 })
		{
			return FString::Printf(TEXT("%ds"), int32(Max.GetTotalSeconds()));
		}
		if (Max < FTimespan{ 0, 1, 0, 0 })
		{
			return FString::Printf(TEXT("%dm"), int32(Max.GetTotalMinutes()));
		}
		if (Max < FTimespan{ 1, 0, 0, 0 })
		{
			return FString::Printf(TEXT("%dh"), int32(Max.GetTotalHours()));
		}
		return FString::Printf(TEXT("%dd"), int32(Max.GetTotalDays()));
	};

	for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
	{
		const FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
		if (InstallCacheCounters == nullptr)
		{
			continue;
		}

		FInstallCacheAnalytics Analytics{ .CasType = CasType };
		{
			TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
			if (const FInstallCacheAnalytics* CurrentAnalytics = FInstallCacheAnalytics::Get(CasType))
			{
				Analytics = *CurrentAnalytics;
			}
		}

		const TCHAR* CasTypeStr = LexToString(CasType);
		const int64 MaxCacheSize = InstallCacheCounters->MaxCacheSize.Get();
		const int64 CacheSize = InstallCacheCounters->CacheSize.Get();

		// Both detail levels open with the same usage summary, then diverge
		TStringBuilder<256> UsageSb;
		UsageSb << CasTypeStr;
		UsageSb << TEXT(" Install Cache: ");
		if (MaxCacheSize > 0)
		{
			const float CacheUsagePercent = 100.f * (float(CacheSize) / float(MaxCacheSize));
			UsageSb.Appendf(TEXT("(%.1f%%) "), CacheUsagePercent);
		}
		UsageSb << FText::AsMemory(CacheSize).ToString();
		UsageSb << TEXT(" / ") << FText::AsMemory(MaxCacheSize).ToString();

		if (bExtendedInstallCache == false)
		{
			// Condensed: fold the write, read and eviction totals into the usage line
			UsageSb << TEXT(" | Write: ") << FText::AsMemory(InstallCacheCounters->FlushedBytes.Get()).ToString();
			UsageSb << TEXT(" (") << InstallCacheCounters->FlushCount.Get() << TEXT(")");
			UsageSb << TEXT(" | Read: ") << FText::AsMemory(InstallCacheCounters->ReadBytes.Get()).ToString();
			UsageSb << TEXT(" | Evicted: ") << FText::AsMemory(InstallCacheCounters->EvictedBytes.Get()).ToString();
			AddInfo(FString(UsageSb.ToView()));
		}
		else
		{
			// Usage
			{
				UsageSb << TEXT(" | Pending: ") << FText::AsMemory(InstallCacheCounters->InMemoryBytes.Get()).ToString();
				UsageSb << TEXT(" (") << InstallCacheCounters->InMemoryCount.Get() << TEXT(")");
				AddInfo(FString(UsageSb.ToView()));
			}

			// Writes and evictions
			{
				TStringBuilder<256> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache Writes: ") << FText::AsMemory(InstallCacheCounters->FlushedBytes.Get()).ToString();
				Sb << TEXT(" (") << InstallCacheCounters->FlushCount.Get() << TEXT(")");
				Sb << TEXT(" | Evicted: ") << FText::AsMemory(InstallCacheCounters->EvictedBytes.Get()).ToString();
				Sb << TEXT(" | Purge: ") << InstallCacheCounters->PurgeCount.Get();
				Sb << TEXT(" | Defrag: ") << InstallCacheCounters->DefragCount.Get();
				AddInfo(FString(Sb.ToView()));
			}

			// Reads
			{
				TStringBuilder<256> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache Reads: ") << FText::AsMemory(InstallCacheCounters->ReadBytes.Get()).ToString();
				Sb << TEXT(" (") << InstallCacheCounters->ReadCount.Get() << TEXT(")");
				AddInfo(FString(Sb.ToView()));
			}

			// Totals accumulated since the last analytics report
			{
				TStringBuilder<384> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache (since last report):");
				Sb << TEXT(" Flush: ") << FText::AsMemory(Analytics.FlushedBytes).ToString();
				Sb << TEXT(" (") << Analytics.FlushCount << TEXT(")");
				Sb << TEXT(" | DefragFlush: ") << FText::AsMemory(Analytics.DefragFlushedBytes).ToString();
				Sb << TEXT(" (") << Analytics.DefragFlushCount << TEXT(")");
				Sb << TEXT(" | Purged: ") << FText::AsMemory(Analytics.PurgedBytes).ToString();
				Sb << TEXT(" (") << Analytics.PurgeCount << TEXT(")");
				Sb << TEXT(" | Defrag: ") << Analytics.DefragCount;
				Sb << TEXT(" | Evicted: ") << FText::AsMemory(Analytics.EvictedBytes).ToString();
				Sb << TEXT(" | Journal: ") << Analytics.JournalCommitCount;
				Sb << TEXT(" | Reads: ") << Analytics.ReadCount;
				AddInfo(FString(Sb.ToView()));
			}

			// Peak sizes and fragmentation, also since the last analytics report
			{
				const double AvgTotalFragmentationRatio = Analytics.DefragCount > 0
					? Analytics.TotalFragmentionRatio / double(Analytics.DefragCount)
					: 0.0;
				const double AvgDefraggedBlockFragmentationRatio = Analytics.DefragCount > 0
					? Analytics.DefraggedBlockFragmentionRatio / double(Analytics.DefragCount)
					: 0.0;

				TStringBuilder<384> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache Peaks (since last report):");
				Sb << TEXT(" Usage: ") << FText::AsMemory(Analytics.MaxCacheUsageSize).ToString();
				Sb << TEXT(" | Referenced: ") << FText::AsMemory(Analytics.MaxReferencedSize).ToString();
				Sb << TEXT(" (blocks ") << FText::AsMemory(Analytics.MaxReferencedBlockSize).ToString() << TEXT(")");
				Sb << TEXT(" | Fragmented: ") << FText::AsMemory(Analytics.MaxFragmentedSize).ToString();
				Sb.Appendf(TEXT(" | Frag avg: %.1f%% (defragged blocks %.1f%%)"),
					100.0 * AvgTotalFragmentationRatio,
					100.0 * AvgDefraggedBlockFragmentationRatio);
				AddInfo(FString(Sb.ToView()));
			}

			// Age of the chunks removed when evicting blocks
			{
				TStringBuilder<384> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache Evicted Chunk Ages:");
				for (const FInstallCacheCounters::FCounterAtomicChunkAgeBucketTracker::FAgeBucket& Bucket : InstallCacheCounters->RemovedChunkCreationTicks.Buckets)
				{
					Sb << TEXT(" ") << ChunkAgeLabel(Bucket.Max) << TEXT(":") << Bucket.GetCount();
				}
				AddInfo(FString(Sb.ToView()));
			}
		}

		// Errors, shown at both detail levels
		{
			const int64 ReadErrorCount = InstallCacheCounters->ReadErrorCount.Get();
			const int64 ReadDecodeErrorCount = InstallCacheCounters->ReadDecodeErrorCount.Get();
			const uint64 ReportedErrorCount =
				Analytics.FlushErrorCount +
				Analytics.DefragFlushErrorCount +
				Analytics.PurgeErrorCount +
				Analytics.DefragErrorCount +
				Analytics.JournalCommitErrorCount +
				Analytics.VerificationRemovedBlockCount;

			if (ReadErrorCount > 0 || ReadDecodeErrorCount > 0 || ReportedErrorCount > 0)
			{
				TStringBuilder<384> Sb;
				Sb << CasTypeStr;
				Sb << TEXT(" Install Cache Errors: Read: ") << ReadErrorCount;
				Sb << TEXT(" | Read Decode: ") << ReadDecodeErrorCount;
				Sb << TEXT(" | Flush: ") << Analytics.FlushErrorCount;
				Sb << TEXT(" | DefragFlush: ") << Analytics.DefragFlushErrorCount;
				Sb << TEXT(" | Purge: ") << Analytics.PurgeErrorCount;
				Sb << TEXT(" | Defrag: ") << Analytics.DefragErrorCount;
				Sb << TEXT(" | Journal: ") << Analytics.JournalCommitErrorCount;
				Sb << TEXT(" | Verification removed blocks: ") << Analytics.VerificationRemovedBlockCount;
				AddError(FString(Sb.ToView()));
			}
		}
	}

	// Install cache stats not associated with a particular CAS
	{
		const int64 UnresolvedReadCount = FInstallCacheCounters::Shared.ResolveErrorCount.Get();

		uint64 ResolveErrorCount = 0;
		{
			TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
			ResolveErrorCount = FInstallCacheAnalytics::Shared.ResolveErrorCount;
		}

		if (UnresolvedReadCount > 0 || ResolveErrorCount > 0)
		{
			TStringBuilder<256> Sb;
			Sb << TEXT("Install Cache: Unresolved reads: ") << UnresolvedReadCount;
			Sb << TEXT(" | Resolve errors (since last report): ") << ResolveErrorCount;

			if (ResolveErrorCount > 0)
			{
				AddError(FString(Sb.ToView()));
			}
			else
			{
				AddInfo(FString(Sb.ToView()));
			}
		}
	}

	return true;
#else
	OutLines.Reset();
	return false;
#endif // UE_ENABLE_ONSCREEN_STATISTICS
}

void FOnDemandIoBackendStats::ReportGeneralAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const
{
	const double CurrentTime = FPlatformTime::Seconds();
	const int64 TimeSpent = FMath::RoundToInt64(CurrentTime - GAnalyticsStartTiming);
	GAnalyticsStartTiming = CurrentTime;

	AppendAnalyticsEventAttributeArray(OutAnalyticsArray
		, TEXT("IaxTimeSpent"), TimeSpent
		, TEXT("IasAppResumeCount"), GAppResumeCount
		, TEXT("IasHttpHasEverConnected"), GHttpConnectCount.Get() > 0 // Report if the system has ever actually managed to make a connection
	);

	GAppResumeCount = 0;
}

void FOnDemandIoBackendStats::ReportEndPointAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const
{
	if (GIasReportHttpAnalyticsEnabled && bValuesValidForAnalytics)
	{
		auto ReportHttpStats = [&OutAnalyticsArray](const TCHAR* Prefix, EHttpRequestType Type)
		{
#define UE_PREFIX(Name) WriteToString<128>(Prefix, Name)
#define UE_TRACK_DELTA(Name, Value) *Name, GDeltaTracking.Get(UE_DELTA_KEY(Type), Value)

			const int64 ByteCount = GDeltaTracking.Get(UE_DELTA_KEY(Type), GHttpDownloadedBytes[(uint8)Type].Get());
			const int64 GetCount = GDeltaTracking.Get(UE_DELTA_KEY(Type), GHttpGetCount[(uint8)Type].Get());

			// Only analytics uses the sum, so read and reset it in one step to keep durations that complete during the report
			const int64 DurationMsSum = GHttpDurationMsSum[(uint8)Type].exchange(0, std::memory_order_relaxed);
			const double DataRateBPS = DurationMsSum > 0 ? static_cast<double>(ByteCount) / (static_cast<double>(DurationMsSum) / 1000.0) : 0.0;
			const double DurationMean = GetCount ? static_cast<double>(DurationMsSum) / static_cast<double>(GetCount) : 0.0;

			AppendAnalyticsEventAttributeArray(OutAnalyticsArray
				, UE_TRACK_DELTA(UE_PREFIX("HttpErrorCount"), GHttpErrorCount[(uint8)Type].Get())
				, UE_TRACK_DELTA(UE_PREFIX("HttpDecodeErrors"), GHttpDecodeErrorCount[(uint8)Type].Get())
				, UE_TRACK_DELTA(UE_PREFIX("HttpRetryCount"), GHttpRetryCount[(uint8)Type].Get())
				, UE_TRACK_DELTA(UE_PREFIX("HttpLocalSourceCount"), GHttpLocalSourceCount[(uint8)Type].Get())
				, UE_TRACK_DELTA(UE_PREFIX("HttpLocalSourceBytes"), GHttpLocalSourceBytes[(uint8)Type].Get())
				, *UE_PREFIX(TEXT("HttpGetCount")), GetCount
				, *UE_PREFIX(TEXT("HttpDownloadedBytes")), ByteCount
				, *UE_PREFIX(TEXT("HttpDurationMean")), DurationMean
				, *UE_PREFIX(TEXT("HttpDurationSum")), DurationMsSum
				, *UE_PREFIX(TEXT("HttpDataRateMean")), DataRateBPS
			);
#undef UE_TRACK_DELTA
#undef UE_PREFIX
		};

		uint32 TtfbMs = 0;
		uint32 RttMs = 0;
		int64 ActiveBytes = 0;
		int64 ActiveTimeMs = 0;
		if (IOnDemandIoStore* Store = TryGetOnDemandIoStore(); Store != nullptr)
		{
			FOnDemandHttpStats Stats;
			Store->GetHttpStats(Stats);

			TtfbMs = Stats.GetTimeToFirstByteMs();
			RttMs = Stats.GetRoundTripTimeMs();

			FOnDemandHttpActiveStats Active;
			Stats.GetActiveStats(Active);

			ActiveBytes = GDeltaTracking.Get(UE_DELTA_KEY(0), int64(Stats.GetTotalRecvKiB()) << 10);
			ActiveTimeMs = GDeltaTracking.Get(UE_DELTA_KEY(0), int64(Active.ActiveMs));
		}

		AppendAnalyticsEventAttributeArray(OutAnalyticsArray, TEXT("IaxTtfbMs"), TtfbMs);
		AppendAnalyticsEventAttributeArray(OutAnalyticsArray, TEXT("IaxRttMs"), RttMs);

		// Throughput over only the time the http client had requests in flight, so idle time does not dilute it
		const double ActiveRateBPS = ActiveTimeMs > 0 ? static_cast<double>(ActiveBytes) / (static_cast<double>(ActiveTimeMs) / 1000.0) : 0.0;

		AppendAnalyticsEventAttributeArray(OutAnalyticsArray
			, TEXT("IaxHttpActiveBytes"), ActiveBytes
			, TEXT("IaxHttpActiveTimeMs"), ActiveTimeMs
			, TEXT("IaxHttpActiveRateMean"), ActiveRateBPS
			, TEXT("IaxHttpActiveRatePeak"), GHttpActiveRatePeakBPS
		);

		// Only used for analytics so it can be reset here
		GHttpActiveRatePeakBPS = 0.0;

		const int64 ThroughputBytes = GDeltaTracking.Get(UE_DELTA_KEY(0), GHttpThroughputBytes.Get());
		const int64 ThroughputTimeMs = GDeltaTracking.Get(UE_DELTA_KEY(0), GHttpThroughputTimeMs.Get());

		const double ThroughputRateBPS = ThroughputTimeMs > 0 ? static_cast<double>(ThroughputBytes) / (static_cast<double>(ThroughputTimeMs) / 1000.0) : 0.0;

		AppendAnalyticsEventAttributeArray(OutAnalyticsArray
			, TEXT("IaxHttpThroughputBytes"), ThroughputBytes
			, TEXT("IaxHttpThroughputTimeMs"), ThroughputTimeMs
			, TEXT("IaxHttpThroughputRateMean"), ThroughputRateBPS
			, TEXT("IaxHttpThroughputRatePeak"), GHttpThroughputRatePeakBPS
		);

		// Only used for analytics so it can be reset here
		GHttpThroughputRatePeakBPS = 0;

		ReportHttpStats(TEXT("Ias"), EHttpRequestType::Streaming);
		ReportHttpStats(TEXT("Iad"), EHttpRequestType::Installed);
	}

	if (GIasReportCacheAnalyticsEnabled)
	{
#define UE_TRACK_DELTA(Name, Value) TEXT(Name), GDeltaTracking.Get(UE_DELTA_KEY(0), Value)
		const float CacheUsagePercent = GCacheMaxBytes > 0 ? 100.f * (float(GCacheCachedBytes.Get()) / float(GCacheMaxBytes)) : 0.f;

		// Percentage of IAS reads (http gets + cache gets) that were served by the cache
		const int64 CacheGetCount = GDeltaTracking.Get(UE_DELTA_KEY(0), GCacheGetCount.Get());
		const int64 HttpGetCount = GDeltaTracking.Get(UE_DELTA_KEY(0), GHttpGetCount[(uint8)EHttpRequestType::Streaming].Get());
		const int64 TotalGetCount = CacheGetCount + HttpGetCount;
		const float CacheHitPercent = TotalGetCount > 0 ? 100.0f * (float(CacheGetCount) / float(TotalGetCount)) : 0.0f;

		AppendAnalyticsEventAttributeArray(OutAnalyticsArray

			, TEXT("IasCacheEnabled"), BackendStatus.IsCacheEnabled()

			, UE_TRACK_DELTA("IasCacheErrorCount", GCacheErrorCount.Get())
			, UE_TRACK_DELTA("IasCacheDecodeErrors", GCacheDecodeErrorCount.Get())
			, TEXT("IasCacheGetCount"), CacheGetCount
			, UE_TRACK_DELTA("IasCachePutCount", GCachePutCount.Get())

			, TEXT("IasCacheCachedBytes"), GCacheCachedBytes.Get()
			, TEXT("IasCacheCachedEntries"), GCacheCachedEntries.Get()
			, TEXT("IasCacheMaxBytes"), GCacheMaxBytes
			, TEXT("IasCacheUsagePercent"), CacheUsagePercent
			, TEXT("IasCacheHitPercent"), CacheHitPercent

			, UE_TRACK_DELTA("IasCacheJournalWriteCount", GCacheJournalWriteCount.Get())
			, UE_TRACK_DELTA("IasCacheJournalWriteBytes", GCacheJournalWriteBytes.Get())

			, UE_TRACK_DELTA("IasCacheWriteCount", GCacheWriteCount.Get())
			, UE_TRACK_DELTA("IasCacheWriteBytes", GCacheWrittenBytes.Get())
			, UE_TRACK_DELTA("IasCacheEvictedBytes", GCacheEvictedBytes.Get())
			, UE_TRACK_DELTA("IasCacheReadBytes", GCacheReadBytes.Get())
			, UE_TRACK_DELTA("IasCacheReadMemoryBytes", GCacheReadMemory.Get())
			, UE_TRACK_DELTA("IasCacheReadDiskBytes", GCacheReadDisk.Get())
			, UE_TRACK_DELTA("IasCacheRejectBytes", GCacheRejectBytes.Get())
			, UE_TRACK_DELTA("IasCachePutOversizedCount", GCachePutOversizedCount.Get())
		);
#undef UE_TRACK_DELTA
	}
}

#if UE_ENABLE_ANALYTICS_RECORDING

class FAnalyticsRecording : public IAnalyticsRecording
{
public:
	FAnalyticsRecording() = delete;

	FAnalyticsRecording(const FBackendStatus& InBackendStatus)
		: BackendStatus(InBackendStatus)
	{

	}

	virtual ~FAnalyticsRecording() = default;

private:

	void StopRecording() override
	{
		if (!bRecording)
		{
			return;
		}
	
		Http.ErrorCount.Stop();
		Http.DecodeErrorCount.Stop();
		Http.RetryCount.Stop();
		Http.GetCount.Stop();
		Http.DownloadedBytes.Stop();
		Http.TotalDuration.Stop();
		
		Cache.ErrorCount.Stop();
		Cache.DecodeErrorCount.Stop();
		Cache.GetCount.Stop();
		Cache.PutCount.Stop();

		Cache.WrittenBytes.Stop();
		Cache.ReadBytes.Stop();
		Cache.RejectBytes.Stop();

		bRecording = false;
	}

	void Report(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const override
	{
		// Report if the system has ever actually managed to make a connection
		AppendAnalyticsEventAttributeArray(OutAnalyticsArray
			,TEXT("IasHttpHasEverConnected"), GHttpConnectCount.Get() > 0
		);

		if (GIasReportHttpAnalyticsEnabled)
		{
			const double DataRateBPS = Http.TotalDuration.GetValue() > 0 ? static_cast<double>(Http.DownloadedBytes.GetValue()) / (static_cast<double>(Http.TotalDuration.GetValue()) / 1000.0) : 0.0;
			const double DurationMean = Http.GetCount.GetValue() ? static_cast<double>(Http.TotalDuration.GetValue()) / static_cast<double>(Http.GetCount.GetValue()) : 0.0;

			AppendAnalyticsEventAttributeArray(OutAnalyticsArray
				, TEXT("IasHttpErrorCount"), Http.ErrorCount.GetValue()
				, TEXT("IasHttpDecodeErrorCount"), Http.DecodeErrorCount.GetValue()
				, TEXT("IasHttpRetryCount"), Http.RetryCount.GetValue()
				, TEXT("IasHttpGetCount"), Http.GetCount.GetValue()
				, TEXT("IasHttpDownloadedBytes"), Http.DownloadedBytes.GetValue()
				, TEXT("IasHttpDurationMean"), DurationMean
				, TEXT("IasHttpDurationSum"), Http.TotalDuration.GetValue()
				, TEXT("IasHttpDataRateMean"), DataRateBPS
			);
		}

		if (GIasReportCacheAnalyticsEnabled)
		{
			const float CacheUsagePercent = GCacheMaxBytes > 0 ? 100.f * (float(GCacheCachedBytes.Get()) / float(GCacheMaxBytes)) : 0.f;

			/** Percentage of IAS reads (http gets + cache gets) that were served by the cache */
			const int64 TotalGetCount = Cache.GetCount.GetValue() + Http.GetCount.GetValue();
			const float CacheHitPercent = TotalGetCount > 0 ? 100.0f * (float(Cache.GetCount.GetValue()) / float(TotalGetCount)) : 0.0f;

			AppendAnalyticsEventAttributeArray(OutAnalyticsArray

				, TEXT("IasCacheEnabled"), this->BackendStatus.IsCacheEnabled()
				, TEXT("IasCacheMaxBytes"), GCacheMaxBytes
				, TEXT("IasCacheCachedBytes"), GCacheCachedBytes.Get()
				, TEXT("IasCacheUsagePercent"), CacheUsagePercent
				, TEXT("IasCacheHitPercent"), CacheHitPercent

				, TEXT("IasCacheErrorCount"), Cache.ErrorCount.GetValue()
				, TEXT("IasCacheDecodeErrorCount"), Cache.DecodeErrorCount.GetValue()
				, TEXT("IasCacheGetCount"), Cache.GetCount.GetValue()
				, TEXT("IasCachePutCount"), Cache.PutCount.GetValue()

				, TEXT("IasCacheWriteBytes"), Cache.WrittenBytes.GetValue()
				, TEXT("IasCacheEvictedBytes"), Cache.EvictedBytes.GetValue()
				, TEXT("IasCacheReadBytes"), Cache.ReadBytes.GetValue()
				, TEXT("IasCacheReadMemoryBytes"), Cache.ReadMemoryBytes.GetValue()
				, TEXT("IasCacheReadDiskBytes"), Cache.ReadDiskBytes.GetValue()
				, TEXT("IasCacheRejectBytes"), Cache.RejectBytes.GetValue()
				, TEXT("IasCachePutOversizedCount"), Cache.PutOversizedCount.GetValue()
			);
		}
	}

private:

	/** This wrapper class allows us to treat raw integer types and FCounter types  as the same thing */
	//template<typename CounterType, CounterType& Counter, int32 INDEX = -1>
	template<typename CounterType, const CounterType& Counter, int32 INDEX = -1>
	struct TTrackedValue
	{
		TTrackedValue()
		{
			Value = GetCurrentValue();
		}

		void Stop()
		{
			Value = GetCurrentValue() - Value;
			bRecording = false;
		}

		int64 GetValue() const
		{
			if (bRecording)
			{
				return GetCurrentValue() - Value;
			}
			else
			{
				return Value;
			}
		}

	private:
		int64 GetCurrentValue() const
		{
			if constexpr (std::is_integral_v<CounterType>)
			{
				return Counter;
			}
			else if constexpr (std::is_same_v<CounterType, std::atomic<int64>>)
			{
				return Counter.load(std::memory_order_relaxed);
			}
			else
			{
				return Counter.Get();
			}
		}

		int64 Value;
		bool bRecording = true;
	};

	/** Http Stats */
	struct FHttpStats
	{
		TTrackedValue<FCounterAtomicInt, GHttpErrorCount[0]>		ErrorCount;
		TTrackedValue<FCounterAtomicInt, GHttpDecodeErrorCount[0]>	DecodeErrorCount;
		TTrackedValue<FCounterAtomicInt, GHttpRetryCount[0]>		RetryCount;
		TTrackedValue<FCounterAtomicInt, GHttpGetCount[0]>			GetCount;
		TTrackedValue<FCounterAtomicInt, GHttpDownloadedBytes[0]>	DownloadedBytes;
		TTrackedValue<std::atomic<int64>, GHttpDurationMsSum[0]>	TotalDuration;
		
	} Http;

	/** Cache Stats */
	struct FCacheStats
	{
		TTrackedValue<FCounterAtomicInt, GCacheErrorCount>			ErrorCount;
		TTrackedValue<FCounterAtomicInt, GCacheDecodeErrorCount>	DecodeErrorCount;
		TTrackedValue<FCounterAtomicInt, GCacheGetCount>			GetCount;
		TTrackedValue<FCounterAtomicInt, GCachePutCount>			PutCount;

		TTrackedValue<FCounterAtomicInt, GCacheWrittenBytes>		WrittenBytes;
		TTrackedValue<FCounterAtomicInt, GCacheEvictedBytes>		EvictedBytes;
		TTrackedValue<FCounterAtomicInt, GCacheReadBytes>			ReadBytes;
		TTrackedValue<FCounterAtomicInt, GCacheReadMemory>			ReadMemoryBytes;
		TTrackedValue<FCounterAtomicInt, GCacheReadDisk>			ReadDiskBytes;
		TTrackedValue<FCounterAtomicInt, GCacheRejectBytes>			RejectBytes;
		TTrackedValue<FCounterAtomicInt, GCachePutOversizedCount>	PutOversizedCount;
	} Cache;

	const FBackendStatus& BackendStatus;
	bool bRecording = true;
};

#endif //UE_ENABLE_ANALYTICS_RECORDING

TUniquePtr<IAnalyticsRecording> FOnDemandIoBackendStats::StartAnalyticsRecording() const
{
#if UE_ENABLE_ANALYTICS_RECORDING
	TUniquePtr<FAnalyticsRecording> Recording = MakeUnique<FAnalyticsRecording>(BackendStatus);
	return Recording;
#else
	return nullptr;
#endif // UE_ENABLE_ANALYTICS_RECORDING
}

void FOnDemandIoBackendStats::GetIasCacheStats(uint64& OutUsed, uint64& OutMaxSize) const
{
	OutUsed = GCacheCachedBytes.Get();
	OutMaxSize = GCacheMaxBytes;
}

void FOnDemandIoBackendStats::OnCacheError()
{
	GCacheErrorCount.Increment();
}

void FOnDemandIoBackendStats::OnCacheDecodeError()
{
	GCacheDecodeErrorCount.Increment();
}

void FOnDemandIoBackendStats::OnCacheGet(uint64 DataSize, ECacheType Type)
{
	GCacheGetCount.Increment();
	GCacheReadBytes.Add(DataSize);

	switch(Type)
	{
	case ECacheType::Memory:
		GCacheReadMemory.Add(DataSize);
		break;
	case ECacheType::Disk:
		GCacheReadDisk.Add(DataSize);
		break;
	default:
		checkNoEntry();
	}
}

void FOnDemandIoBackendStats::OnCachePut()
{
	GCachePutCount.Increment();
}

void FOnDemandIoBackendStats::OnCachePutExisting(uint64 /*DataSize*/)
{
	GCachePutExistingCount.Increment();
}

void FOnDemandIoBackendStats::OnCachePutReject(uint64 DataSize)
{
	GCachePutRejectCount.Increment();
	GCacheRejectBytes.Add(DataSize);
}

void FOnDemandIoBackendStats::OnCachePutOversized()
{
	GCachePutOversizedCount.Increment();
}

void FOnDemandIoBackendStats::OnCachePendingBytes(uint64 TotalSize)
{
	GCachePendingBytes.Set(TotalSize);
}

void FOnDemandIoBackendStats::OnCachePersistedBytes(uint64 TotalSize, int32 NumEntries)
{
	GCacheCachedBytes.Set(TotalSize);
	GCacheCachedEntries.Set(NumEntries);
}

void FOnDemandIoBackendStats::OnCacheWriteBytes(uint64 WriteSize)
{
	GCacheWriteCount.Increment();
	GCacheWrittenBytes.Add(WriteSize);
	GWriteRate.SubmitWrite(WriteSize);
}

void FOnDemandIoBackendStats::OnCacheEvictedBytes(uint64 EvictedSize)
{
	GCacheEvictedBytes.Add(EvictedSize);
}

void FOnDemandIoBackendStats::OnCacheSetMaxBytes(uint64 TotalSize)
{
	GCacheMaxBytes = TotalSize;
}

void FOnDemandIoBackendStats::OnCacheSuspended(double Seconds)
{
	GCacheSuspendedSeconds.Set(Seconds);
}

void FOnDemandIoBackendStats::OnCacheJournalWriteBytes(uint64 WriteSize)
{
	GCacheJournalWriteCount.Increment();
	GCacheJournalWriteBytes.Add(WriteSize);
}

void FOnDemandIoBackendStats::OnResolveRequest(EHttpRequestType Type, uint32 RequestCount)
{
	GCacheTotalResolveCount.Add(RequestCount);
	GTotalResolveCount[(uint32)Type].Add(RequestCount);
}

void FOnDemandIoBackendStats::OnCompleteRequest(EHttpRequestType Type, uint64 DurationMs)
{
	//const double Seconds = (double)DurationMs * 1e-3;

	if (Type == EHttpRequestType::Installed)
	{
		GInstallRollingAverage30s.Submit(DurationMs);
	}
	else
	{
		GStreamingRollingAverage30s.Submit(DurationMs);
	}

	GTotalCompleteCount[(uint8)Type].Increment();
}

void FOnDemandIoBackendStats::OnHttpConnected()
{
	GHttpConnectCount.Increment();
}

void FOnDemandIoBackendStats::OnHttpDisconnected()
{
	GHttpDisconnectCount.Increment();
}

void FOnDemandIoBackendStats::OnHttpEnqueued(EHttpRequestType Type, uint64 RangeSize)
{
	GHttpPendingCount[(uint8)Type].Increment();
	GHttpPendingBytes[(uint8)Type].Add(RangeSize);
	GTotalRequestedCount[(uint8)Type].Increment();
}

void FOnDemandIoBackendStats::OnHttpRequeued(EHttpRequestType Type, uint64 RangeSize)
{
	GHttpPendingCount[(uint8)Type].Increment();
	GHttpPendingBytes[(uint8)Type].Add(RangeSize);
}

void FOnDemandIoBackendStats::OnHttpLocalSourceRead(EHttpRequestType Type, uint64 SizeBytes)
{
	GHttpLocalSourceCount[(uint8)Type].Increment();
	GHttpLocalSourceBytes[(uint8)Type].Add(SizeBytes);
}

void FOnDemandIoBackendStats::OnHttpDequeued(EHttpRequestType Type, uint64 RangeSize, bool bWasCanceled)
{
	const uint8 Index = (uint8)Type;
	if (bWasCanceled)
	{
		GHttpCancelCount[Index].Increment();
	}
	GHttpPendingCount[Index].Decrement();
	GHttpPendingBytes[(uint8)Type].Subtract(RangeSize);
}

void FOnDemandIoBackendStats::OnHttpDecodeError(EHttpRequestType Type)
{
	GHttpDecodeErrorCount[(uint8)Type].Increment();
}

void FOnDemandIoBackendStats::OnHttpStarted(EHttpRequestType Type, uint64 RangeSize)
{
	++GHttpNumConcurrentRequests;
	GHttpInflightCount[uint8(Type)].Increment();
	GHttpInflightBytes[uint8(Type)].Add(RangeSize);
}

void FOnDemandIoBackendStats::OnHttpCompleted(
	EHttpRequestType Type,
	uint32 StatusCode,
	uint64 SizeBytes,
	uint64 DurationMs,
	uint32 RetryCount,
	int8 CDNCacheStatus,
	bool bCanceled,
	uint64 RangeSize)
{
	const uint8 Index	= (uint8)Type;
	const bool bHttpOk	= (StatusCode >= 200 && StatusCode < 300) || (StatusCode == 304);

	--GHttpNumConcurrentRequests;
	GHttpInflightCount[Index].Decrement();
	GHttpInflightBytes[Index].Subtract(RangeSize);

	if (RetryCount > 0)
	{
		HttpCounters.RetryCount.Add(RetryCount);
		GHttpRetryCount[Index].Increment();
	}

	if (bHttpOk)
	{
		HttpCounters.GetCount.Increment();
		HttpCounters.GetBytes.Add(SizeBytes);
		HttpCounters.DurationTotalMs.Add(DurationMs);
		HttpCounters.DurationAvgMs.Set(int64(double(HttpCounters.DurationTotalMs.Get()) / double(HttpCounters.GetCount.Get())));

		GHttpGetCount[Index].Increment();
		GHttpDownloadedBytes[Index].Add(SizeBytes);
		GHttpDurationMsSum[Index].fetch_add(DurationMs, std::memory_order_relaxed);
		GHttpDurationMs[Index].Set(DurationMs);

		GHttpHistory[Index].OnGet(SizeBytes, DurationMs);

		GHttpBandwidthMbps[Index].Set(GHttpHistory[Index].GetBandwidthMbps());
		GHttpDurationMsAvg[Index].store(GHttpHistory[Index].GetAverage(), std::memory_order_relaxed);

		// Only this thread writes the max, so a load and a store do not lose updates
		const int32 DurationMsMax = FMath::Max(GHttpDurationMsMax[Index].load(std::memory_order_relaxed), (int32)DurationMs);
		GHttpDurationMsMax[Index].store(DurationMsMax, std::memory_order_relaxed);

		switch (CDNCacheStatus)
		{
		case -1:
			GHttpCdnCacheUnknown.fetch_add(1, std::memory_order_relaxed);
			break;
		case 0:
			GHttpCdnCacheMiss.fetch_add(1, std::memory_order_relaxed);
			break;
		default:
			GHttpCdnCacheHit.fetch_add(1, std::memory_order_relaxed);
			break;
		}
	}
	else if (bCanceled)
	{
		HttpCounters.CancelCount.Increment();
		GHttpCancelCount[Index].Increment();
	}
	else
	{
		HttpCounters.ErrorCount.Increment();
		GHttpErrorCount[Index].Increment();
	}
}

void FOnDemandIoBackendStats::OnHttpPaused(EHttpRequestType Type)
{
	++GHttpNumPausedRequests[(uint8)Type];
}

void FOnDemandIoBackendStats::OnHttpUnpaused(EHttpRequestType Type)
{
	--GHttpNumPausedRequests[(uint8)Type];
}

void FOnDemandIoBackendStats::OnGameplayStateChanged(EGameState State)
{
	GGameState = State;
}

const FBackendStatus* FOnDemandIoBackendStats::GetBackendStatus() const
{
	return &BackendStatus;
}

void FOnDemandIoBackendStats::OnApplicationResume()
{
	++GAppResumeCount;
}

void FOnDemandIoBackendStats::OnCSVProfileEndRequested()
{
#if CSV_PROFILER_STATS
	CSV_METADATA(TEXT("IaxDevMode"), IsDevModeEnabled() ? TEXT("1") : TEXT("0"));
#endif
}

////////////////////////////////////////////////////////////////////////////////
void FOnDemandContentInstallerStats::OnInstallPressureChanged(EOnDemandInstallPressure NewPressure)
{
	GInstallPressure.store(NewPressure, std::memory_order_relaxed);
	UE_LOGF(LogIoStoreOnDemand, Log, "[IoStore] InstallPressure -> %ls", LexToString(NewPressure));
}

void FOnDemandContentInstallerStats::OnPendingDownloadBytesChanged(uint64 NewPendingDownloadBytes)
{
	InstallerCounters.PendingDownloadBytes.Set(int64(NewPendingDownloadBytes));
}

void FOnDemandContentInstallerStats::OnRequestEnqueued()
{
	InstallerCounters.InflightCount.Increment();
}

void FOnDemandContentInstallerStats::OnRequestCompleted(
		const FResult& Result,
		uint64 RequestedChunkCount,
		uint64 RequestedBytes,
		uint64 DownloadedChunkCount,
		uint64 DownloadedBytes,
		double CacheHitRatio,
		uint64 DurationCycles) 
{
	InstallerCounters.InflightCount.Decrement();

	if (RequestedChunkCount == 0)
	{
		return;
	}

	{
		const uint64 DurationMs = (uint64)FPlatformTime::ToMilliseconds64(DurationCycles);
		InstallerCounters.InstallCount.Increment();
		const int64 CurrentInstallCount = InstallerCounters.InstallCount.Get();
		InstallerCounters.DownloadedBytes.Add(DownloadedBytes);
		InstallerCounters.DurationTotalMs.fetch_add(DurationMs);
		InstallerCounters.DurationAvgMs.Set(
			int64(double(InstallerCounters.DurationTotalMs) / double(CurrentInstallCount)));
		const int64 CacheHitPct = FMath::RoundToInt64(100.0 * CacheHitRatio);
		const int64 TotalCacheHitPct = CacheHitPct + InstallerCounters.CacheHitTotalPct.fetch_add(CacheHitPct);
		const double AvgCacheHitPec = double(TotalCacheHitPct) / double(CurrentInstallCount);
		InstallerCounters.CacheHitAvgPct.Set(FMath::Clamp(FMath::RoundToInt64(AvgCacheHitPec), 0, 100));

		GInstallerRollingAverage30s.Submit(DurationMs);
	}

	{
		TUniqueLock Lock(InstallerAnalytics);
		
		InstallerAnalytics.InstallCount++;
		if (Result.HasError() && !UE::Core::IsCancellationError(Result.GetError()))
		{
			InstallerAnalytics.InstallErrorCount++;
		}
		if (CacheHitRatio != 1.0)
		{
			InstallerAnalytics.InstallCacheMissCount++;
		}
		InstallerAnalytics.DownloadedBytes += DownloadedBytes;
		InstallerAnalytics.TotalInstallDurationMs += uint64(FPlatformTime::ToMilliseconds64(DurationCycles));
		InstallerAnalytics.TotalCacheHitRatio += CacheHitRatio;
	}
}

static void LogOrReportContentInstallerAnalytics(bool bReport, bool bLog, TArray<FAnalyticsEventAttribute>& OutAnalyticsArray)
{
	if (GIadReportAnalyticsEnabled == false)
	{
		bReport = false;
	}

	if (bReport == false && bLog == false)
	{
		return;
	}

	FInstallerAnalytics CurrentInstallerAnalytics;
	{
		TUniqueLock Lock(InstallerAnalytics);
		CurrentInstallerAnalytics = InstallerAnalytics;
		InstallerAnalytics = FInstallerAnalytics();
	}

	FInstallCacheAnalytics::FShared CurrentSharedInstallCacheAnalytics;
	TArray<FInstallCacheAnalytics, TInlineAllocator<EOnDemandInstallCasType::Count>> CurrentInstallCacheAnalytics;
	{
		TUniqueLock Lock(FInstallCacheAnalytics::Mutex);

		CurrentSharedInstallCacheAnalytics = FInstallCacheAnalytics::Shared;
		FInstallCacheAnalytics::Shared = FInstallCacheAnalytics::FShared();

		for (EOnDemandInstallCasType CasType : TEnumRange<EOnDemandInstallCasType>())
		{
			FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
			if (InstallCacheAnalytics)
			{
				CurrentInstallCacheAnalytics.Add(*InstallCacheAnalytics);
				InstallCacheAnalytics->Reset();
			}
		}
	}

	const double AvgInstallDurationMs = CurrentInstallerAnalytics.InstallCount > 0 ? (double)CurrentInstallerAnalytics.TotalInstallDurationMs / (double)CurrentInstallerAnalytics.InstallCount : 0.0;
	const double AvgCacheHitRatio = CurrentInstallerAnalytics.InstallCount > 0 ? CurrentInstallerAnalytics.TotalCacheHitRatio / (double)CurrentInstallerAnalytics.InstallCount : 1.0;

	#define INSTALLER_ANALYTICS_LIST(XANALYTIC) \
		XANALYTIC(IadTotalInstallCount, CurrentInstallerAnalytics.InstallCount) \
		XANALYTIC(IadTotalInstallErrorCount, CurrentInstallerAnalytics.InstallErrorCount) \
		XANALYTIC(IadTotalInstallCacheMissCount, CurrentInstallerAnalytics.InstallCacheMissCount) \
		XANALYTIC(IadTotalDownloadedBytes, CurrentInstallerAnalytics.DownloadedBytes) \
		XANALYTIC(IadTotalInstallDurationMs, CurrentInstallerAnalytics.TotalInstallDurationMs) \
		XANALYTIC(IadAvgInstallDurationMs, AvgInstallDurationMs) \
		XANALYTIC(IadAvgCacheHitRatio, AvgCacheHitRatio)

	#define SHARED_INSTALL_CACHE_ANALYTICS_LIST(XANALYTIC) \
		XANALYTIC(IadInstallCacheResolveErrorCount, CurrentSharedInstallCacheAnalytics.ResolveErrorCount)

	TArray<double, TInlineAllocator<EOnDemandInstallCasType::Count>> AvgTotalFragmentationRatio;
	TArray<double, TInlineAllocator<EOnDemandInstallCasType::Count>> AvgDefraggedBlockFragmentationRatio;
	for (FInstallCacheAnalytics& InstallCacheAnalytics : CurrentInstallCacheAnalytics)
	{
		AvgTotalFragmentationRatio.Emplace_GetRef() = InstallCacheAnalytics.DefragCount > 0 ? InstallCacheAnalytics.TotalFragmentionRatio / (double)InstallCacheAnalytics.DefragCount : 0.0;
		AvgDefraggedBlockFragmentationRatio.Emplace_GetRef() = InstallCacheAnalytics.DefragCount > 0 ? InstallCacheAnalytics.DefraggedBlockFragmentionRatio / (double)InstallCacheAnalytics.DefragCount : 0.0;
	}

	#define INSTALL_CACHE_ANALYTICS_LIST(XANALYTIC) \
		XANALYTIC(IadAvgTotalFragmentationRatio, AvgTotalFragmentationRatio[Index]) \
		XANALYTIC(IadAvgDefraggedBlockFragmentationRatio, AvgDefraggedBlockFragmentationRatio[Index]) \
		XANALYTIC(IadInstallCacheVerificationRemovedBlockCount, CurrentInstallCacheAnalytics[Index].VerificationRemovedBlockCount) \
		XANALYTIC(IadInstallCacheFlushCount, CurrentInstallCacheAnalytics[Index].FlushCount) \
		XANALYTIC(IadInstallCacheFlushErrorCount, CurrentInstallCacheAnalytics[Index].FlushErrorCount) \
		XANALYTIC(IadInstallCacheFlushedBytes, CurrentInstallCacheAnalytics[Index].FlushedBytes) \
		XANALYTIC(IadInstallCacheDefragFlushCount, CurrentInstallCacheAnalytics[Index].DefragFlushCount) \
		XANALYTIC(IadInstallCacheDefragFlushErrorCount, CurrentInstallCacheAnalytics[Index].DefragFlushErrorCount) \
		XANALYTIC(IadInstallCacheDefragFlushedBytes, CurrentInstallCacheAnalytics[Index].DefragFlushedBytes) \
		XANALYTIC(IadInstallCachePurgeCount, CurrentInstallCacheAnalytics[Index].PurgeCount) \
		XANALYTIC(IadInstallCachePurgeErrorCount, CurrentInstallCacheAnalytics[Index].PurgeErrorCount) \
		XANALYTIC(IadInstallCacheDefragCount, CurrentInstallCacheAnalytics[Index].DefragCount) \
		XANALYTIC(IadInstallCacheDefragErrorCount, CurrentInstallCacheAnalytics[Index].DefragErrorCount) \
		XANALYTIC(IadInstallCacheEvictedBytes, CurrentInstallCacheAnalytics[Index].EvictedBytes) \
		XANALYTIC(IadInstallCacheJournalCommitCount, CurrentInstallCacheAnalytics[Index].JournalCommitCount) \
		XANALYTIC(IadInstallCacheJournalCommitErrorCount, CurrentInstallCacheAnalytics[Index].JournalCommitErrorCount) \
		XANALYTIC(IadInstallCacheMaxSize, CurrentInstallCacheAnalytics[Index].MaxCacheSize) \
		XANALYTIC(IadInstallCacheMaxUsageSize, CurrentInstallCacheAnalytics[Index].MaxCacheUsageSize) \
		XANALYTIC(IadInstallCacheMaxReferencedBlockSize, CurrentInstallCacheAnalytics[Index].MaxReferencedBlockSize) \
		XANALYTIC(IadInstallCacheMaxReferencedSize, CurrentInstallCacheAnalytics[Index].MaxReferencedSize) \
		XANALYTIC(IadInstallCacheMaxFragmentedSize, CurrentInstallCacheAnalytics[Index].MaxFragmentedSize) \
		XANALYTIC(IadInstallCacheReadCount, CurrentInstallCacheAnalytics[Index].ReadCount) \
		XANALYTIC(IadInstallCacheReadErrorCount, CurrentInstallCacheAnalytics[Index].ReadErrorCount)

	if (bReport)
	{
		#define COUNT_ANALYTIC(inName, inValue) ++AnalyticCount;
		int32 AnalyticCount = 0;
		INSTALLER_ANALYTICS_LIST(COUNT_ANALYTIC)
		SHARED_INSTALL_CACHE_ANALYTICS_LIST(COUNT_ANALYTIC)
		for (FInstallCacheAnalytics& InstallCacheAnalytics : CurrentInstallCacheAnalytics)
		{
			INSTALL_CACHE_ANALYTICS_LIST(COUNT_ANALYTIC)
			AnalyticCount += UE_ARRAY_COUNT(InstallCacheAnalytics.RemovedChunkCreationTicks.Buckets);
		}
		OutAnalyticsArray.Reserve(AnalyticCount);
		#undef COUNT_ANALYTIC
		

		#define REPORT_ANALYTIC(inName, inValue) , TEXT(#inName), inValue
		AppendAnalyticsEventAttributeArray(OutAnalyticsArray
			INSTALLER_ANALYTICS_LIST(REPORT_ANALYTIC)
		);
		#undef REPORT_ANALYTIC

		#define REPORT_ANALYTIC(inName, inValue) , FString::Printf(TEXT("%s%s%s"), PrefixStr, DotStr, TEXT(#inName)), inValue
		{
			const TCHAR* PrefixStr = TEXT("Shared");
			const TCHAR* DotStr = TEXT(".");
			AppendAnalyticsEventAttributeArray(OutAnalyticsArray
				SHARED_INSTALL_CACHE_ANALYTICS_LIST(REPORT_ANALYTIC)
			);
		}
		for (int32 Index = 0; Index < CurrentInstallCacheAnalytics.Num(); ++Index)
		{
			FInstallCacheAnalytics& InstallCacheAnalytics = CurrentInstallCacheAnalytics[Index];
			const TCHAR* PrefixStr = TEXT("");
			const TCHAR* DotStr = TEXT("");
			if (InstallCacheAnalytics.CasType != EOnDemandInstallCasType::General)
			{
				PrefixStr = LexToString(InstallCacheAnalytics.CasType);
				DotStr = TEXT(".");
			}

			AppendAnalyticsEventAttributeArray(OutAnalyticsArray
				INSTALL_CACHE_ANALYTICS_LIST(REPORT_ANALYTIC)
			);

			for (const FOnDemandInstallCacheStats::FChunkAgeBucketTracker::FAgeBucket& Bucket : InstallCacheAnalytics.RemovedChunkCreationTicks.Buckets)
			{
				OutAnalyticsArray.Emplace(FString::Printf(TEXT("%s%sEvicted%s"), PrefixStr, DotStr, *Bucket.GetNameString()), Bucket.Count);
			}
		}
		#undef REPORT_ANALYTIC
	}

	if (bLog)
	{
		#define ANALYTIC_LOG_FORMAT(inName, inValue) "stat:\t" #inName " {"#inName"}\n"
		#define ANALYTIC_LOG_VALUE(inName, inValue) , UE_LOGFMT_FIELD(#inName, inValue)

		UE_LOGFMT_EX(LogIoStoreOnDemand, Log, "IAD Installer Stats:\n" INSTALLER_ANALYTICS_LIST(ANALYTIC_LOG_FORMAT) INSTALLER_ANALYTICS_LIST(ANALYTIC_LOG_VALUE));

		UE_LOGFMT_EX(LogIoStoreOnDemand, Log, "IAD Shared Cache Stats:\n" SHARED_INSTALL_CACHE_ANALYTICS_LIST(ANALYTIC_LOG_FORMAT) SHARED_INSTALL_CACHE_ANALYTICS_LIST(ANALYTIC_LOG_VALUE));
		
		for (int32 Index = 0; Index < CurrentInstallCacheAnalytics.Num(); ++Index)
		{
			FInstallCacheAnalytics& InstallCacheAnalytics = CurrentInstallCacheAnalytics[Index];
			UE_LOGFMT_EX(LogIoStoreOnDemand, Log, "IAD {CasType} Cache Stats:\n" INSTALL_CACHE_ANALYTICS_LIST(ANALYTIC_LOG_FORMAT), UE_LOGFMT_FIELD("CasType", LexToString(InstallCacheAnalytics.CasType)) INSTALL_CACHE_ANALYTICS_LIST(ANALYTIC_LOG_VALUE));

			UE_LOGFMT(LogIoStoreOnDemand, Log, "IAD {CasType} Cache Persistence Stats:", LexToString(InstallCacheAnalytics.CasType));
			for (const FOnDemandInstallCacheStats::FChunkAgeBucketTracker::FAgeBucket& Bucket : InstallCacheAnalytics.RemovedChunkCreationTicks.Buckets)
			{
				UE_LOGFMT(LogIoStoreOnDemand, Log, "stat:\t{BucketName} {BucketCount}", Bucket.GetNameString(), Bucket.Count);
			}
			UE_LOGFMT(LogIoStoreOnDemand, Log, "\n");
		}

		#undef ANALYTIC_LOG_FORMAT
		#undef ANALYTIC_LOG_VALUE
	}

	#undef INSTALLER_ANALYTICS_LIST
	#undef SHARED_INSTALL_CACHE_ANALYTICS_LIST
	#undef INSTALL_CACHE_ANALYTICS_LIST
}

void FOnDemandContentInstallerStats::ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray)
{
	const bool bReportTrue = true;
	const bool bLogFalse = false;
	LogOrReportContentInstallerAnalytics(bReportTrue, bLogFalse, OutAnalyticsArray);
}

void FOnDemandContentInstallerStats::LogAnalytics()
{
	const bool bReportFalse = false;
	const bool bLogTrue = true;
	TArray<FAnalyticsEventAttribute> UnusedAnalyticsArray;
	LogOrReportContentInstallerAnalytics(bReportFalse, bLogTrue, UnusedAnalyticsArray);
}

////////////////////////////////////////////////////////////////////////////////
FString FOnDemandChunkAgeBucketBase::GetNameString() const
{
	const FTimespan OneMinute{ 0, 0, 1, 0 };

	if (Max < OneMinute)
	{
		return TEXT("ChunkAge") + Max.ToString(TEXT("%dd_%hh_%mm_%ss"));
	}

	if (Max < FTimespan::MaxValue())
	{
		return TEXT("ChunkAge") + Max.ToString(TEXT("%dd_%hh_%mm"));
	}

	return TEXT("ChunkAgeMax");
}

////////////////////////////////////////////////////////////////////////////////
void FOnDemandInstallCacheStats::OnStartupError(const FResult& Result)
{
	FOnDemandImmediateAnalytic Event = MakeAnalyticsEventFromResult(TEXT("IadStartupError"), Result);
	SendImmediateAnalytic(MoveTemp(Event));
}

void FOnDemandInstallCacheStats::OnInstallCacheInitialize()
{
	// A forked child process initializes a new install cache, which resets the stats inherited from the parent
	FInstallCacheCounters::Shared.ResolveErrorCount.Set(0);

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics::Shared = FInstallCacheAnalytics::FShared();
}

void FOnDemandInstallCacheStats::OnCasConfigured(EOnDemandInstallCasType CasType)
{
	check(CasType < EOnDemandInstallCasType::Count);

	// A forked child process configures its CAS types again, which resets the stats inherited from the parent. They are
	// reset in place rather than emplaced again, as the parent's install cache can still report stats in the child.
	TOptional<FInstallCacheCounters>& InstallCacheCounters = FInstallCacheCounters::ByCasType[CasType];
	if (InstallCacheCounters.IsSet())
	{
		InstallCacheCounters->Reset();
		GCsvInstallCacheDeltaTracking.Reset();
	}
	else
	{
		InstallCacheCounters.Emplace(CasType);
	}

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	TOptional<FInstallCacheAnalytics>& InstallCacheAnalytics = FInstallCacheAnalytics::ByCasType[CasType];
	if (InstallCacheAnalytics.IsSet())
	{
		InstallCacheAnalytics->Reset();
	}
	else
	{
		InstallCacheAnalytics.Emplace().CasType = CasType;
	}
}

void FOnDemandInstallCacheStats::OnPutChunk(EOnDemandInstallCasType CasType, uint64 ByteCount)
{
	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->InMemoryBytes.Add(ByteCount);
	InstallCacheCounters->InMemoryCount.Increment();
}

void FOnDemandInstallCacheStats::OnFlush(EOnDemandInstallCasType CasType, const FResult& Result, int64 ByteCount, bool bFromDefrag)
{
	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->InMemoryBytes.Set(0);
	InstallCacheCounters->InMemoryCount.Set(0);

	if (Result.HasError() && UE::Core::IsCancellationError(Result.GetError()))
	{
		return;
	}

	InstallCacheCounters->FlushedBytes.Add(ByteCount);
	InstallCacheCounters->FlushCount.Increment();

	GWriteRate.SubmitWrite(ByteCount);

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
	if (InstallCacheAnalytics == nullptr)
	{
		return;
	}

	if (bFromDefrag)
	{
		if (Result.HasError())
		{
			InstallCacheAnalytics->DefragFlushErrorCount++;
		}
		InstallCacheAnalytics->DefragFlushCount++;
		InstallCacheAnalytics->DefragFlushedBytes += ByteCount;
	}
	else
	{
		if (Result.HasError())
		{
			InstallCacheAnalytics->FlushErrorCount++;
		}
		InstallCacheAnalytics->FlushCount++;
		InstallCacheAnalytics->FlushedBytes += ByteCount;
	}
}

void FOnDemandInstallCacheStats::OnJournalCommit(EOnDemandInstallCasType CasType, const FResult& Result, int64 ByteCount)
{
	if (Result.HasError() && UE::Core::IsCancellationError(Result.GetError()))
	{
		return;
	}

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
	if (InstallCacheAnalytics == nullptr)
	{
		return;
	}

	if (Result.HasError())
	{
		InstallCacheAnalytics->JournalCommitErrorCount++;
	}
	InstallCacheAnalytics->JournalCommitCount++;
}

void FOnDemandInstallCacheStats::OnCasVerification(EOnDemandInstallCasType CasType, const FResult& Result, int32 RemovedChunkCount, uint64 BlockBytesOverBudget)
{
	FOnDemandImmediateAnalytic Event = MakeAnalyticsEventFromResult(TEXT("IadCasVerification"), Result);
	AppendAnalyticsEventAttributeArray(Event.AnalyticsArray,
		TEXT("RemovedChunkCount"), RemovedChunkCount,
		TEXT("BlockBytesOverBudget"), BlockBytesOverBudget,
		TEXT("CasType"), LexToString(CasType));
	SendImmediateAnalytic(MoveTemp(Event));

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
	if (InstallCacheAnalytics == nullptr)
	{
		return;
	}
	InstallCacheAnalytics->VerificationRemovedBlockCount += RemovedChunkCount;
}

void FOnDemandInstallCacheStats::OnPurge(
	EOnDemandInstallCasType CasType,
	const FResult& Result,
	uint64 MaxCacheSize,
	uint64 NewCacheSize,
	uint64 BytesToPurge,
	uint64 PurgedBytes)
{
	if (Result.HasError() && UE::Core::IsCancellationError(Result.GetError()))
	{
		return;
	}

	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->PurgeCount.Increment();

	{
		UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
		FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
		if (InstallCacheAnalytics == nullptr)
		{
			return;
		}
		if (Result.HasError())
		{
			InstallCacheAnalytics->PurgeErrorCount++;
		}
		InstallCacheAnalytics->PurgeCount++;
		InstallCacheAnalytics->PurgedBytes += PurgedBytes;
	}

	const int32 LineNo = TryGetLineNo(Result);

	FOnDemandImmediateAnalytic Event = MakeAnalyticsEventFromResult(TEXT("IadCachePurge"), Result);
	AppendAnalyticsEventAttributeArray(Event.AnalyticsArray, 
		TEXT("PurgedBytes"), PurgedBytes,
		TEXT("LineNo"), LineNo,
		TEXT("CasType"), LexToString(CasType));
	SendImmediateAnalytic(MoveTemp(Event));
}

void FOnDemandInstallCacheStats::OnDefrag(
	EOnDemandInstallCasType CasType,
	const FResult& Result, 
	uint64 TotalFragmentedBytes,
	uint64 TotalCachedBytes,
	uint64 BlocksToDefragFragmentedSize, 
	uint64 BlocksToDefragTotalSize)
{
	if (Result.HasError() && UE::Core::IsCancellationError(Result.GetError()))
	{
		return;
	}

	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->DefragCount.Increment();

	const double TotalFragmentionRatio = TotalCachedBytes > 0
		? double(TotalFragmentedBytes) / double(TotalCachedBytes)
		: 0.0;

	const double BlocksToDefragFragmentionRatio = BlocksToDefragTotalSize > 0
		? double(BlocksToDefragFragmentedSize) / double(BlocksToDefragTotalSize)
		: 0.0;

	{
		UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
		FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
		if (InstallCacheAnalytics == nullptr)
		{
			return;
		}
		if (Result.HasError())
		{
			InstallCacheAnalytics->DefragErrorCount++;
		}
		InstallCacheAnalytics->DefragCount++;

		InstallCacheAnalytics->TotalFragmentionRatio += TotalFragmentionRatio;
		InstallCacheAnalytics->DefraggedBlockFragmentionRatio += BlocksToDefragFragmentionRatio;
	}

	const int32 LineNo = TryGetLineNo(Result);

	FOnDemandImmediateAnalytic Event = MakeAnalyticsEventFromResult(TEXT("IadCacheDefrag"), Result);
	AppendAnalyticsEventAttributeArray(Event.AnalyticsArray, 
		TEXT("TotalFragmentedBytes"), TotalFragmentedBytes,
		TEXT("TotalCachedBytes"), TotalCachedBytes,
		TEXT("TotalFragmentionRatio"), TotalFragmentionRatio,
		TEXT("DefraggedBlocksFragmentedSize"), BlocksToDefragFragmentedSize,
		TEXT("DefraggedBlocksTotalSize"), BlocksToDefragTotalSize,
		TEXT("DefraggedBlocksFragmentionRatio"), BlocksToDefragFragmentionRatio,
		TEXT("LineNo"), LineNo,
		TEXT("CasType"), LexToString(CasType));
	SendImmediateAnalytic(MoveTemp(Event));
}

void FOnDemandInstallCacheStats::OnBlockDeleted(
	EOnDemandInstallCasType CasType, 
	int64 LastModificationTicks, 
	const FChunkAgeBucketTracker& RemovedChunkCreationTicks,
	uint64 TotalEvictedChunkSize,
	bool bFromDefrag)
{
	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->EvictedBytes.Add(TotalEvictedChunkSize);
	InstallCacheCounters->RemovedChunkCreationTicks += RemovedChunkCreationTicks;

	{
		UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
		FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
		if (InstallCacheAnalytics == nullptr)
		{
			return;
		}
		InstallCacheAnalytics->EvictedBytes += TotalEvictedChunkSize;
		InstallCacheAnalytics->RemovedChunkCreationTicks += RemovedChunkCreationTicks;
	}

	const FDateTime Now = FDateTime::UtcNow();
	const FDateTime BlockModification(LastModificationTicks);

	// Theoretically all of the following checks shouldn't be necessary, as they should be 
	// impossible. Emperical data is not fun :(
	FTimespan BlockModAge = FTimespan::MaxValue();
	if (ensure(BlockModification.GetTicks() >= 0) &&
		ensure(Now.GetTicks() >= 0) &&
		ensure(Now >= BlockModification))
	{
		BlockModAge = Now - BlockModification;
	}

	FOnDemandImmediateAnalytic Event{ TEXT("IadCacheBlockDeleted") };

	Event.AnalyticsArray.Reserve(3 + UE_ARRAY_COUNT(RemovedChunkCreationTicks.Buckets));
	AppendAnalyticsEventAttributeArray(Event.AnalyticsArray,
		TEXT("BlockModAgeMinutes"), BlockModAge.GetTotalMinutes(),
		TEXT("FromDefrag"), bFromDefrag,
		TEXT("CasType"), LexToString(CasType)
	);

	for (const FChunkAgeBucketTracker::FAgeBucket& Bucket : RemovedChunkCreationTicks.Buckets)
	{
		Event.AnalyticsArray.Emplace(Bucket.GetNameString(), Bucket.Count);
	}

	SendImmediateAnalytic(MoveTemp(Event));
}

void FOnDemandInstallCacheStats::OnCacheUsage(
	EOnDemandInstallCasType CasType,
	uint64 MaxCacheSize,
	uint64 CacheSize,
	uint64 ReferencedBlockSize,
	uint64 ReferencedSize,
	uint64 FragmentedSize)
{
	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->MaxCacheSize.Set(MaxCacheSize);
	InstallCacheCounters->CacheSize.Set(CacheSize);

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
	if (InstallCacheAnalytics == nullptr)
	{
		return;
	}

	InstallCacheAnalytics->MaxCacheSize				= MaxCacheSize; 
	InstallCacheAnalytics->MaxCacheUsageSize			= FMath::Max(InstallCacheAnalytics->MaxCacheUsageSize, CacheSize);
	InstallCacheAnalytics->MaxReferencedBlockSize	= FMath::Max(InstallCacheAnalytics->MaxReferencedBlockSize, ReferencedBlockSize);
	InstallCacheAnalytics->MaxReferencedSize			= FMath::Max(InstallCacheAnalytics->MaxReferencedSize, ReferencedSize);
	InstallCacheAnalytics->MaxFragmentedSize			= FMath::Max(InstallCacheAnalytics->MaxFragmentedSize, FragmentedSize);
}

void FOnDemandInstallCacheStats::OnCacheSize(EOnDemandInstallCasType CasType, uint64 MaxCacheSize, uint64 CacheSize)
{
	FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
	if (InstallCacheCounters == nullptr)
	{
		return;
	}
	InstallCacheCounters->MaxCacheSize.Set(MaxCacheSize);
	InstallCacheCounters->CacheSize.Set(CacheSize);

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);
	FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
	if (InstallCacheAnalytics == nullptr)
	{
		return;
	}

	InstallCacheAnalytics->MaxCacheSize			= MaxCacheSize;
	InstallCacheAnalytics->MaxCacheUsageSize	= FMath::Max(InstallCacheAnalytics->MaxCacheUsageSize, CacheSize);
}

void FOnDemandInstallCacheStats::OnReadCompleted(EOnDemandInstallCasType CasType, EIoErrorCode ErrorCode, uint64 EncodedSize)
{
	if (ErrorCode == EIoErrorCode::Cancelled)
	{
		return;
	}

	if (CasType == EOnDemandInstallCasType::None)
	{
		FInstallCacheCounters::Shared.ResolveErrorCount.Increment();
	}
	else
	{
		FInstallCacheCounters* InstallCacheCounters = FInstallCacheCounters::Get(CasType);
		if (InstallCacheCounters == nullptr)
		{
			return;
		}
		
		if (ErrorCode != EIoErrorCode::Ok)
		{
			InstallCacheCounters->ReadErrorCount.Increment();
			if (ErrorCode == EIoErrorCode::CompressionError)
			{
				InstallCacheCounters->ReadDecodeErrorCount.Increment();
			}
		}
		else
		{
			InstallCacheCounters->ReadBytes.Add(EncodedSize);
		}
		InstallCacheCounters->ReadCount.Increment();
	}

	UE::TUniqueLock Lock(FInstallCacheAnalytics::Mutex);

	if (CasType == EOnDemandInstallCasType::None)
	{
		if (ErrorCode != EIoErrorCode::Ok)
		{
			++FInstallCacheAnalytics::Shared.ResolveErrorCount;
		}
	}
	else
	{
		FInstallCacheAnalytics* InstallCacheAnalytics = FInstallCacheAnalytics::Get(CasType);
		if (InstallCacheAnalytics == nullptr)
		{
			return;
		}

		if (ErrorCode != EIoErrorCode::Ok)
		{
			++InstallCacheAnalytics->ReadErrorCount;
		}
		++InstallCacheAnalytics->ReadCount;
	}
}

#undef UE_ENABLE_ONSCREEN_STATISTICS

#undef CSV_TRACK_COUNTER_DELTA_INT
#undef CSV_TRACK_DELTA
#undef CSV_TRACK_COUNTER_DELTA
#undef CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA_INT
#undef CSV_TRACK_INSTALL_CACHE_COUNTER_DELTA
#undef UE_DELTA_KEY

#endif // IAS_WITH_STATISTICS

} // namespace UE::IoStore
