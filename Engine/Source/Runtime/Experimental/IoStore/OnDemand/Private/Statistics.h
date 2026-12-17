// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CVarUtilities.h"
#include "HAL/LowLevelMemTracker.h"
#include "IO/OnDemandError.h"
#include "IO/IoStoreOnDemand.h"
#include "Misc/CoreDelegates.h"
#include "OnDemandBackendStatus.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"

#if COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS
#	define IAS_WITH_STATISTICS 1
#else
#	define IAS_WITH_STATISTICS 0
#endif

#ifndef UE_TRACK_CDN_HIT_STATUS
	#if UE_BUILD_SHIPPING == 0
		#define UE_TRACK_CDN_HIT_STATUS 1
	#else
		#define UE_TRACK_CDN_HIT_STATUS 0
	#endif
#endif

#define UE_ENABLE_ONSCREEN_STATISTICS !UE_BUILD_SHIPPING

struct FAnalyticsEventAttribute;
class FIoStatus;
enum class EIoErrorCode;

LLM_DECLARE_TAG(Ias);

namespace UE::IoStore
{

class IAnalyticsRecording;
enum class EHttpRequestType : uint8;
enum class EGameState : uint8;
struct FAvailableEndPoints;
struct FOnDemandImmediateAnalyticHandler;

enum class ECacheType : uint8
{
	/* The data was returned immediately from the in memory cache. */
	Memory,
	/* The data was returned at a later point from the disk cache. */
	Disk,
};

#if IAS_WITH_STATISTICS
#	define IAS_STATISTICS_IMPL(...) ;
#else
#	define IAS_STATISTICS_IMPL(...) { return __VA_ARGS__; }
#endif // IAS_WITH_STATISTICS

////////////////////////////////////////////////////////////////////////////////
#if IAS_WITH_STATISTICS
extern void OnDemandSetImmediateAnalyticHandler(FOnDemandImmediateAnalyticHandler&& EventHandler);
#else
inline void OnDemandSetImmediateAnalyticHandler(FOnDemandImmediateAnalyticHandler&& EventHandler) {}
#endif // IAS_WITH_STATISTICS

////////////////////////////////////////////////////////////////////////////////
class FOnDemandIoBackendStats
{
public:
	FOnDemandIoBackendStats(FBackendStatus& InBackendStatus);
	~FOnDemandIoBackendStats();

	static FOnDemandIoBackendStats* Get()
	{
		return Instance;
	}

	/** Report analytics not directly associated with a specific endpoint */
	void ReportGeneralAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const IAS_STATISTICS_IMPL()
	/** Report analytics for the current endpoint */
	void ReportEndPointAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const IAS_STATISTICS_IMPL()

	TUniquePtr<IAnalyticsRecording> StartAnalyticsRecording() const IAS_STATISTICS_IMPL(TUniquePtr<IAnalyticsRecording>())
	void GetIasCacheStats(uint64& OutUsed, uint64& OutMaxSize) const IAS_STATISTICS_IMPL(void(OutUsed = OutMaxSize = 0);) 

	void OnCacheError() IAS_STATISTICS_IMPL()
	void OnCacheDecodeError() IAS_STATISTICS_IMPL()
	void OnCacheGet(uint64 DataSize, ECacheType Type) IAS_STATISTICS_IMPL()
	void OnCachePut() IAS_STATISTICS_IMPL()
	void OnCachePutExisting(uint64 DataSize) IAS_STATISTICS_IMPL()
	void OnCachePutReject(uint64 DataSize) IAS_STATISTICS_IMPL()
	void OnCachePutOversized() IAS_STATISTICS_IMPL()
	void OnCachePendingBytes(uint64 TotalSize) IAS_STATISTICS_IMPL()
	void OnCachePersistedBytes(uint64 TotalSize, int32 NumEntries) IAS_STATISTICS_IMPL()
	void OnCacheWriteBytes(uint64 WriteSize) IAS_STATISTICS_IMPL()
	void OnCacheEvictedBytes(uint64 EvictedSize) IAS_STATISTICS_IMPL()
	void OnCacheSetMaxBytes(uint64 TotalSize) IAS_STATISTICS_IMPL()
	void OnCacheSuspended(double Seconds) IAS_STATISTICS_IMPL()
	void OnCacheJournalWriteBytes(uint64 WriteSize) IAS_STATISTICS_IMPL()

	void OnResolveRequest(EHttpRequestType Type, uint32 RequestCount = 1) IAS_STATISTICS_IMPL()
	void OnCompleteRequest(EHttpRequestType Type, uint64 DurationMs) IAS_STATISTICS_IMPL()

	// Per hostgroup
	void OnHttpConnected() IAS_STATISTICS_IMPL()
	void OnHttpDisconnected() IAS_STATISTICS_IMPL()

	// From HTTP I/O dispatcher
	void OnHttpEnqueued(EHttpRequestType Type, uint64 RangeSize) IAS_STATISTICS_IMPL()
	/** A request queued again after a pause or a failed download, counted as pending but not as a new request */
	void OnHttpRequeued(EHttpRequestType Type, uint64 RangeSize) IAS_STATISTICS_IMPL()
	/** A request served by the local chunk source instead of HTTP, see IIoHttpLocalChunkSource */
	void OnHttpLocalSourceRead(EHttpRequestType Type, uint64 SizeBytes) IAS_STATISTICS_IMPL()
	void OnHttpDequeued(EHttpRequestType Type, uint64 RangeSize, bool bWasCanceled) IAS_STATISTICS_IMPL()
	void OnHttpStarted(EHttpRequestType Type, uint64 RangeSize = 0) IAS_STATISTICS_IMPL()
	void OnHttpCompleted(EHttpRequestType Type, uint32 StatusCode, uint64 BodySize, uint64 DurationMs, uint32 RetryCount, int8 CDNCacheStatus, bool bCanceled, uint64 RangeSize = 0) IAS_STATISTICS_IMPL()
	void OnHttpDecodeError(EHttpRequestType Type) IAS_STATISTICS_IMPL()
	void OnHttpPaused(EHttpRequestType Type) IAS_STATISTICS_IMPL()
	void OnHttpUnpaused(EHttpRequestType Type) IAS_STATISTICS_IMPL()

	void OnGameplayStateChanged(EGameState State)  IAS_STATISTICS_IMPL()

	const FBackendStatus* GetBackendStatus() const IAS_STATISTICS_IMPL(nullptr)

private:

	static FOnDemandIoBackendStats* Instance;

#if IAS_WITH_STATISTICS
	void Construct();
	void Destruct();

	void OnApplicationResume();
	void OnCSVProfileEndRequested();

	void UpdateCSVValues();
	void PrintPeriodicLogging();
	void UpdatePerFrameStats();
	void UpdateHttpThroughputStats();
	void UpdateHttpActiveStats();

	void ResetOnScreenStatistics();

	FDelegateHandle OnApplicationResumeHandle;
	FDelegateHandle EndFrameDelegateHandle;
	FDelegateHandle CSVProfileEndRequestedHandle;

#if UE_ENABLE_ONSCREEN_STATISTICS
	FConsoleCommandPtr ResetStatisticsCommand;
#endif // UE_ENABLE_ONSCREEN_STATISTICS

	const FBackendStatus& BackendStatus;

	bool bValuesValidForAnalytics = true;
#endif //IAS_WITH_STATISTICS
};

////////////////////////////////////////////////////////////////////////////////
class FOnDemandContentInstallerStats
{
public:
	static void OnRequestEnqueued() IAS_STATISTICS_IMPL()
	static void OnInstallPressureChanged(EOnDemandInstallPressure NewPressure) IAS_STATISTICS_IMPL()
	static void OnPendingDownloadBytesChanged(uint64 NewPendingDownloadBytes) IAS_STATISTICS_IMPL()
	static void OnRequestCompleted(
		const FResult& Result,
		uint64 RequestedChunkCount,
		uint64 RequestedBytes,
		uint64 DownloadedChunkCount,
		uint64 DownloadedBytes,
		double CacheHitRatio,
		uint64 DurationCycles) IAS_STATISTICS_IMPL()
	static void ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) IAS_STATISTICS_IMPL()
	static void LogAnalytics() IAS_STATISTICS_IMPL()
};

////////////////////////////////////////////////////////////////////////////////
struct FOnDemandChunkAgeBucketBase
{
	const FTimespan Max = FTimespan::MaxValue();

	FString GetNameString() const IAS_STATISTICS_IMPL(FString())

	FOnDemandChunkAgeBucketBase(const TCHAR* NameSpace, FTimespan InMax)
		: Max(InMax) 
	{}
};

template<typename AgeBucketType>
class TOnDemandChunkAgeBucketTracker
{
public:
	using FAgeBucket = AgeBucketType;

	FDateTime Now;
	FAgeBucket Buckets[14];

	TOnDemandChunkAgeBucketTracker(const TCHAR* NameSpace = TEXT(""))
		: Now(FDateTime::UtcNow())
		, Buckets{
			// Days, Hours, Minutes, Seconds
			FAgeBucket{NameSpace, FTimespan{ 0, 0,  0, 10}},
			FAgeBucket{NameSpace, FTimespan{ 0, 0,  0, 30}},
			FAgeBucket{NameSpace, FTimespan{ 0, 0,  1, 0}},
			FAgeBucket{NameSpace, FTimespan{ 0, 0,  5, 0}},
			FAgeBucket{NameSpace, FTimespan{ 0, 0, 10, 0}},
			FAgeBucket{NameSpace, FTimespan{ 0, 1,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{ 0, 8,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{ 1, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{ 7, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{14, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{21, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{28, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan{35, 0,  0, 0}},
			FAgeBucket{NameSpace, FTimespan::MaxValue()}
		}
	{
		static_assert(UE_ARRAY_COUNT(Buckets) == 14);
	}

	template<typename OtherAgeBucketType>
	TOnDemandChunkAgeBucketTracker& Copy(const TOnDemandChunkAgeBucketTracker<OtherAgeBucketType>& Other)
	{
		Now = Other.Now;
		const size_t Count = UE_ARRAY_COUNT(Buckets);
		for (size_t i = 0; i < Count; ++i)
		{
			Buckets[i].SetCount(Other.Buckets[i].GetCount());
		}

		return *this;
	}

	template<typename OtherAgeBucketType>
	TOnDemandChunkAgeBucketTracker(const TOnDemandChunkAgeBucketTracker<OtherAgeBucketType>& Other)
	{
		Copy(Other);
	}

	template<typename OtherAgeBucketType>
	TOnDemandChunkAgeBucketTracker& operator=(const TOnDemandChunkAgeBucketTracker<OtherAgeBucketType>& Other)
	{
		return Copy(Other);
	}

	TOnDemandChunkAgeBucketTracker& operator=(const TOnDemandChunkAgeBucketTracker& Other)
	{
		return Copy(Other);
	}

	template<typename OtherAgeBucketType>
	TOnDemandChunkAgeBucketTracker& operator+=(const TOnDemandChunkAgeBucketTracker<OtherAgeBucketType>& Other)
	{
		const size_t Count = UE_ARRAY_COUNT(Buckets);
		for (size_t i = 0; i < Count; ++i)
		{
			Buckets[i].AddCount(Other.Buckets[i].GetCount());
		}

		return *this;
	}

	void OnChunkRemoved(int64 ChunkCreationTicks)
	{
		const FTimespan Age = Now - FDateTime(ChunkCreationTicks);
		for (FAgeBucket& Bucket : Buckets)
		{
			if (Age < Bucket.Max)
			{
				Bucket.AddCount(1);
				break;
			}
		}
	}
};

////////////////////////////////////////////////////////////////////////////////
class FOnDemandInstallCacheStats
{
public:
	struct FChunkAgeBucket : FOnDemandChunkAgeBucketBase
	{
		FChunkAgeBucket(const TCHAR* NameSpace, FTimespan InMax)
			: FOnDemandChunkAgeBucketBase(NameSpace, InMax)
		{}

		int32 Count{ 0 };
		int32 GetCount() const { return Count; }
		void SetCount(int32 InCount) { Count = InCount; }
		void AddCount(int32 InCount) { Count += InCount; }
	};

	using FChunkAgeBucketTracker = TOnDemandChunkAgeBucketTracker<FChunkAgeBucket>;

	static void OnStartupError(const FResult& Result) IAS_STATISTICS_IMPL()
	/** Called at startup before the install cache CAS types are configured. Resets stats not associated with a particular CAS. */
	static void OnInstallCacheInitialize() IAS_STATISTICS_IMPL()
	/** Called at startup for each configured CAS. Stats are only recorded for configured CAS types. */
	static void OnCasConfigured(EOnDemandInstallCasType CasType) IAS_STATISTICS_IMPL()
	static void OnPutChunk(EOnDemandInstallCasType CasType, uint64 ChunkSize) IAS_STATISTICS_IMPL()
	static void OnFlush(EOnDemandInstallCasType CasType, const FResult& Result, int64 ByteCount, bool bFromDefrag) IAS_STATISTICS_IMPL()
	static void OnJournalCommit(EOnDemandInstallCasType CasType, const FResult& Result, int64 ByteCount) IAS_STATISTICS_IMPL()
	static void OnCasVerification(EOnDemandInstallCasType CasType, const FResult& Result, int32 RemovedChunkCount, uint64 BlockBytesOverBudget) IAS_STATISTICS_IMPL()
	static void OnPurge(
		EOnDemandInstallCasType CasType,
		const FResult& Result,	
		uint64 MaxCacheSize,
		uint64 NewCacheSize,
		uint64 BytesToPurge,
		uint64 PurgedBytes) IAS_STATISTICS_IMPL()
	static void OnDefrag(
		EOnDemandInstallCasType CasType,
		const FResult& Result,
		uint64 TotalFragmentedBytes,
		uint64 TotalCachedBytes,
		uint64 BlocksToDefragFragmentedSize, 
		uint64 BlocksToDefragTotalSize) IAS_STATISTICS_IMPL()
	static void OnBlockDeleted(
		EOnDemandInstallCasType CasType, 
		int64 LastModificationTicks,
		const FChunkAgeBucketTracker& RemovedChunkCreationTicks,
		uint64 TotalEvictedChunkSize,
		bool bFromDefrag) IAS_STATISTICS_IMPL()
	static void OnCacheUsage(
		EOnDemandInstallCasType CasType,
		uint64 MaxCacheSize,
		uint64 CacheSize,
		uint64 ReferencedBlockSize,
		uint64 ReferencedSize,
		uint64 FragmentedSize) IAS_STATISTICS_IMPL()
	/** Cache size alone, which is cheap to get whenever blocks are written or deleted */
	static void OnCacheSize(EOnDemandInstallCasType CasType, uint64 MaxCacheSize, uint64 CacheSize) IAS_STATISTICS_IMPL()
	static void OnReadCompleted(EOnDemandInstallCasType CasType, EIoErrorCode ErrorCode, uint64 EncodedSize) IAS_STATISTICS_IMPL()
};

#undef IAS_STATISTICS_IMPL

#if IAS_WITH_STATISTICS
/**
 * Clears OutLines and populates it with the current IAX statistics formatted for on-screen display.
 * Options selects how much of each section is emitted.
 * Returns false if statistics are unavailable (e.g. the backend has not been initialized),
 * in which case OutLines is left empty.
 */
bool GatherIaxOnScreenStatLines(TArray<FIaxStatLine>& OutLines, const FIaxStatLineOptions& Options);

/** Bytes downloaded over HTTP so far by IAS (streaming) and IAD (installed) requests. */
void GetIaxHttpDownloadedBytes(uint64& OutIasBytes, uint64& OutIadBytes);
#endif // IAS_WITH_STATISTICS

} // namespace UE::IoStore
