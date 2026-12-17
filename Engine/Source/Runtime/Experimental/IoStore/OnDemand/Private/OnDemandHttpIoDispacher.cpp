// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandHttpIoDispatcher.h"

#include "Algo/Heapify.h"
#include "Algo/HeapPop.h"
#include "Algo/HeapPush.h"
#include "Algo/HeapRemoveAt.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "AtomicFlags.h"
#include "Containers/AnsiString.h"
#include "Containers/StaticArray.h"
#include "CVarUtilities.h"
#include "DownlinkBandwidthAllocatorInterface.h"
#include "Experimental/ConcurrentLinearAllocator.h"
#include "HAL/Platform.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "IO/HttpIoDispatcher.h"
#include "IO/HttpIoDispatcherInternal.h"
#include "IO/IoContainers.h"
#include "IO/IoDispatcherPrioritizer.h"
#include "IO/IoStoreChunkLifecycle.h"     // backend-generic NotifyChunkCompleted
#include "IO/IoStoreChunkMetadata.h"      // still needed for the !UE_BUILD_SHIPPING display path
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandDebugEvents.h"
#include "IO/Serialization/OnDemandContainerToc.h"
#include "IasCache.h"
#include "LatencyTesting.h"
#include "Logging/LogVerbosity.h"
#include "Logging/StructuredLog.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DelayedAutoRegister.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Fork.h"
#include "Misc/SingleThreadRunnable.h"
#include "OnDemandConfig.h"
#include "OnDemandHostGroupRegistry.h"
#include "OnDemandHttpClient.h"
#include "OnDemandMisc.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "ProfilingDebugging/HttpTrace.h"
#include "Statistics.h"
#include "Templates/Dereference.h"

#include <atomic>

#if UE_TRACE_HTTP_ENABLED
#include "IO/IoChunkId.h"
#endif

#if UE_TRACE_HTTP_METADATA_ENABLED
#include "IO/IoDispatcherInternal.h"
#include "IO/PackageId.h"
#include "Misc/PackageName.h"
#endif

// When enabled it will be possible to induce errors to requests in FHttpDispatcher for testing.
#define UE_ALLOW_ERROR_SIMULATION (1 && !NO_CVARS && !UE_BUILD_SHIPPING)
// When enabled it is possible to poison data loaded from the IAS cache via the cvar 'ias.PoisonCache'
#define UE_ALLOW_CACHE_POISONING !UE_BUILD_SHIPPING
// When enabled it is possible to pause the http requests via the cvar 'iax.HttpPause'
#define UE_ALLOW_HTTP_PAUSE (1 && !NO_CVARS && !UE_BUILD_SHIPPING)
// When enabled it is possible to disable all http bandwidth limits via the 'iax.HttpNoRateLimits' cvar
#define UE_ALLOW_DISABLE_HTTP_LIMITS !UE_BUILD_SHIPPING

/** Wrapper around FOutputDevice so we can use LogHttpIoDispatcher category when logging is enabled */
#if NO_LOGGING
	#define UE_CVAR_ERROR_LOG(Msg) Ar.Log(Msg);
#else
	#define UE_CVAR_ERROR_LOG(Msg) Ar.Log(LogHttpIoDispatcher.GetCategoryName(), ELogVerbosity::Error, Msg);
#endif // NO_LOGGING

////////////////////////////////////////////////////////////////////////////////
const TCHAR* LexToString(EThreadPriority Priority)
{
	switch (Priority)
	{
		case EThreadPriority::TPri_Normal:
			return TEXT("TPri_Normal");
		case EThreadPriority::TPri_AboveNormal:
			return TEXT("TPri_AboveNormal");
		case EThreadPriority::TPri_BelowNormal:
			return TEXT("TPri_BelowNormal");
		case EThreadPriority::TPri_Highest:
			return TEXT("TPri_Highest");
		case EThreadPriority::TPri_Lowest:
			return TEXT("TPri_Lowest");
		case EThreadPriority::TPri_SlightlyBelowNormal:
			return TEXT("TPri_SlightlyBelowNormal");
		case EThreadPriority::TPri_TimeCritical:
			return TEXT("TPri_TimeCritical");
		case EThreadPriority::TPri_Num:
		default:
			return TEXT("TPri_Undefined");
	};
}

////////////////////////////////////////////////////////////////////////////////
#if UE_ALLOW_HTTP_PAUSE || UE_ALLOW_ERROR_SIMULATION
void FConsoleCommandUnregister::operator()(IConsoleCommand* ConsoleCommandPtr) const
{
	IConsoleManager::Get().UnregisterConsoleObject(ConsoleCommandPtr);
};
#endif // UE_ALLOW_HTTP_PAUSE || UE_ALLOW_ERROR_SIMULATION

////////////////////////////////////////////////////////////////////////////////
namespace UE::IoStore
{

/** Allows requests to be filtered by type */
enum class EHttpRequestTypeFilter : uint8
{
	None  = 0,

	Streaming = 1 << 0,	/** IAS */
	Installed = 1 << 1,	/** IAD */

	All = Streaming | Installed
};
ENUM_CLASS_FLAGS(EHttpRequestTypeFilter);

////////////////////////////////////////////////////////////////////////////////
DECLARE_MULTICAST_DELEGATE(FOnRecreateHttpClient);
FOnRecreateHttpClient OnRecreateHttpClient;

///////////////////////////////////////////////////////////////////////////////
void OnHttpClientCVarChanged(IConsoleVariable* CVar)
{
	if (ensure(CVar != nullptr))
	{
		const FString CVarName = IConsoleManager::Get().FindConsoleObjectName(CVar);
		UE_LOGFMT(LogIas, Log, "Existing http client config invalidated as cvar '{CVarName}' has changed", CVarName);

		OnRecreateHttpClient.Broadcast();
	}
}

////////////////////////////////////////////////////////////////////////////////
int32 GHttpIoDispatcherMaxRangeKiB = 4096;
static FAutoConsoleVariableRef CVar_HttpIoDispatcherMaxRangeKiB(
	TEXT("iax.HttpIoDispatcherMaxRangeKiB"),
	GHttpIoDispatcherMaxRangeKiB,
	TEXT("Sets the max HTTP range request range according to:\n")
	TEXT("	- a negative value merges all currently queued request(s) for a given resource\n")
	TEXT("	- a zero or positive value will merge requests for a given resource up until the total range goes above this value."),
	ECVF_Default
);

int32 GHttpIoDispatcherMaxMergeGapKiB = 128;
static FAutoConsoleVariableRef CVar_HttpIoDispatcherMaxMergeGapKiB(
	TEXT("iax.HttpIoDispatcherMaxMergeGapKiB"),
	GHttpIoDispatcherMaxMergeGapKiB,
	TEXT("Maximum gap (in KiB) between two chunk ranges before they are no longer eligible to be merged into a single HTTP request.\n")
	TEXT("	- a zero or negative value disables the gap limit (any gap is allowed up to iax.HttpIoDispatcherMaxRangeKiB)."),
	ECVF_Default
);

int32 GIaxHttpSortRequestsByType = -1;
static FAutoConsoleVariableRef CVar_IaxHttpSortRequestsByType(
	TEXT("iax.HttpSortRequestsByType"),
	GIaxHttpSortRequestsByType,
	TEXT("-1 = Favor IAS Request, 0 = Treat all requests equally, 1 = Favor IAD requests")
);

float GHttpIoDispatcherShutdownTimeoutSeconds = 5.0;
static FAutoConsoleVariableRef CVar_HttpIoDispatcherShutdownTimeoutSeconds(
	TEXT("iax.HttpIoDispatcherShutdownTimeoutSeconds"),
	GHttpIoDispatcherShutdownTimeoutSeconds,
	TEXT("Sets the maximum time the dispatcher will wait for outstanding request(s) when shutting down."),
	ECVF_Default
);

int32 GIasHttpTimeOutMs = 10 * 1000;
static FAutoConsoleVariableRef CVar_IasHttpTimeOutMs(
	TEXT("ias.HttpTimeOutMs"),
	GIasHttpTimeOutMs,
	TEXT("Time out value for HTTP requests in milliseconds")
);

bool GIasHttpEnabled = true;
static FAutoConsoleVariableRef CVar_IasHttpEnabled(
	TEXT("ias.HttpEnabled"),
	GIasHttpEnabled,
	TEXT("Enables individual asset streaming via HTTP")
);

bool GIasHttpOptionalBulkDataEnabled = true;
static FAutoConsoleVariableRef CVar_IasHttpOptionalBulkDataEnabled(
	TEXT("ias.HttpOptionalBulkDataEnabled"),
	GIasHttpOptionalBulkDataEnabled,
	TEXT("Enables optional bulk data via HTTP")
);

#if UE_ALLOW_CACHE_POISONING
bool GIasPoisonCache = false;
static FAutoConsoleVariableRef CVar_IasPoisonCache(
	TEXT("ias.PoisonCache"),
	GIasPoisonCache,
	TEXT("Fills all data materialized from the cache with 0x4d")
);
#endif // UE_ALLOW_CACHE_POISONING

int32 GIasHttpHealthCheckWaitTime = 3000;
static FAutoConsoleVariableRef CVar_IasHttpHealthCheckWaitTime(
	TEXT("ias.HttpHealthCheckWaitTime"),
	GIasHttpHealthCheckWaitTime,
	TEXT("Number of milliseconds to wait before reconnecting to avaiable endpoint(s)")
);

int32 GOnDemandBackendThreadPriorityIndex = 4; // EThreadPriority::TPri_AboveNormal
FAutoConsoleVariableRef CVarOnDemandBackendThreadPriority(
	TEXT("ias.onDemandBackendThreadPriority"),
	GOnDemandBackendThreadPriorityIndex,
	TEXT("Thread priority of the on demand backend thread: 0=Lowest, 1=BelowNormal, 2=SlightlyBelowNormal, 3=Normal, 4=AboveNormal\n")
	TEXT("Note that this is switchable at runtime"),
	ECVF_Default);

int32 GIaxHttpVersion = 2;
static FAutoConsoleVariableRef CVar_IaxHttpVersion(
	TEXT("iax.HttpVersion"),
	GIaxHttpVersion,
	TEXT("Protocol version to prefer, either '1' or '2'. The latter requires https."),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpConnectionCount = 4;
static FAutoConsoleVariableRef CVar_IasHttpConnectionCount(
	TEXT("ias.HttpConnectionCount"),
	GIasHttpConnectionCount,
	TEXT("Number of open HTTP connections to the on demand endpoint(s)."),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

/* Note that the value of this cvar does not affect throttling. Setting it too low
 * will prevent the CDN peer from reordering cache hits ahead of misses. Latency
 * will also start to become apparent and negatively effect user experience. */
int32 GIaxHttpMaxInflight = 8;
static FAutoConsoleVariableRef CVar_IaxHttpMaxInflight(
	TEXT("iax.HttpMaxInflight"),
	GIaxHttpMaxInflight,
	TEXT("Number of requests to issue at once"),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

/* IAS and IAD can each be given a minimum share of the http download slots while they have pending work. These are not reservations:
 * a type with nothing queued leaves its slots to the other. If a type has both a slot count and a share, the larger applies.
 * Shares are fractions (0-1), scaled down if they add up to more than 1, so 0.7 and 0.3 give a 70/30 split, and 0.3 on its own gives IAD 30%. */
int32 GIaxHttpMinInflightIAD = 0;
static FAutoConsoleVariableRef CVar_IaxHttpMinInflightIAD(
	TEXT("iax.HttpMinInflightIAD"),
	GIaxHttpMinInflightIAD,
	TEXT("Gives IAD priority for a number of http download slots while it has pending work. Not a reservation. 0 = disabled (default).")
);

int32 GIaxHttpMinInflightIAS = 0;
static FAutoConsoleVariableRef CVar_IaxHttpMinInflightIAS(
	TEXT("iax.HttpMinInflightIAS"),
	GIaxHttpMinInflightIAS,
	TEXT("Gives IAS priority for a number of http download slots while it has pending work. Not a reservation. 0 = disabled (default).")
);

float GIaxHttpMinInflightFractionIAD = 0.0f;
static FAutoConsoleVariableRef CVar_IaxHttpMinInflightFractionIAD(
	TEXT("iax.HttpMinInflightFractionIAD"),
	GIaxHttpMinInflightFractionIAD,
	TEXT("Share of the http download slots given to IAD while it has pending work, weighed against iax.HttpMinInflightFractionIAS. 0 = disabled (default).")
);

float GIaxHttpMinInflightFractionIAS = 0.0f;
static FAutoConsoleVariableRef CVar_IaxHttpMinInflightFractionIAS(
	TEXT("iax.HttpMinInflightFractionIAS"),
	GIaxHttpMinInflightFractionIAS,
	TEXT("Share of the http download slots given to IAS while it has pending work, weighed against iax.HttpMinInflightFractionIAD. 0 = disabled (default).")
);

/** Experimental */
int32 GIaxHttpMaxInflightIdle = -1;
static FAutoConsoleVariableRef CVar_IaxHttpMaxInflightIdle(
	TEXT("iax.HttpMaxInflightIdle"),
	GIaxHttpMaxInflightIdle,
	TEXT("Number of requests to issue at once but only when gameplay is not active")
);

/** Experimental */
int32 GIaxHttpMaxInflightGameplay = -1;
static FAutoConsoleVariableRef CVar_IaxHttpMaxInflightGameplay(
	TEXT("iax.HttpMaxInflightGameplay"),
	GIaxHttpMaxInflightGameplay,
	TEXT("Number of requests to issue at once but only when gameplay is active")
);

int32 GIaxHttpMaxInflightKiB = 0;
static FAutoConsoleVariableRef CVar_IaxHttpMaxInflightKiB(
	TEXT("iax.HttpMaxInflightKiB"),
	GIaxHttpMaxInflightKiB,
	TEXT("Max number of KiB in flight at once, a value of zero or less disables the limit")
);

int32 GIaxHttpOneRequestsPerConnection = 1;
static FAutoConsoleVariableRef CVar_IaxHttpOneRequestsPerConnection(
	TEXT("iax.Http1RequestPerConnection"),
	GIaxHttpOneRequestsPerConnection,
	TEXT("The number of requests to allow on each connection when GIaxHttpVersion == 1"),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpRecvBufKiB = -1;
static FAutoConsoleVariableRef CVar_GIasHttpRecvBufKiB(
	TEXT("ias.HttpRecvBufKiB"),
	GIasHttpRecvBufKiB,
	TEXT("Recv buffer size"),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpSendBufKiB = -1;
static FAutoConsoleVariableRef CVar_GIasHttpSendBufKiB(
	TEXT("ias.HttpSendBufKiB"),
	GIasHttpSendBufKiB,
	TEXT("Send buffer size"),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpRetryCount = -1;
static FAutoConsoleVariableRef CVar_IasHttpRetryCount(
	TEXT("ias.HttpRetryCount"),
	GIasHttpRetryCount,
	TEXT("Number of times that a request should be retried before being considered failed. A negative value will use the default behaviour, which is one retry per host url provided."),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpFailTimeOutMs = 4 * 1000;
static FAutoConsoleVariableRef CVar_IasHttpFailTimeOutMs(
	TEXT("ias.HttpFailTimeOutMs"),
	GIasHttpFailTimeOutMs,
	TEXT("Fail infinite network waits that take longer than this (in ms, a value of zero will use the default)"),
	FConsoleVariableDelegate::CreateStatic(&OnHttpClientCVarChanged)
);

int32 GIasHttpRateLimitKiBPerSecond = 0;
static FAutoConsoleVariableRef CVar_GIasHttpRateLimitKiBPerSecond(
	TEXT("ias.HttpRateLimitKiBPerSecond"),
	GIasHttpRateLimitKiBPerSecond,
	TEXT("Http throttle limit in KiBPerSecond")
);

#if UE_ALLOW_DISABLE_HTTP_LIMITS
bool GIasHttpNoRateLimits = false;
static FAutoConsoleVariableRef CVar_GIasHttpNoRateLimit(
	TEXT("iax.HttpNoRateLimits"),
	GIasHttpNoRateLimits,
	TEXT("When true, we ignore all bandwidth limits and completely unthrottle the connection. Not avaliable in UE_BUILD_SHIPPING.")
);
#endif // UE_ALLOW_DISABLE_HTTP_LIMITS

int32 GIasHttpPollTimeoutMs = 17;
static FAutoConsoleVariableRef CVar_GIasHttpPollTimeoutMs(
	TEXT("ias.HttpPollTimeoutMs"),
	GIasHttpPollTimeoutMs,
	TEXT("Http tick poll timeout in milliseconds")
);

bool GIaxHttpEnableInflightCancellation = true;
static FAutoConsoleVariableRef CVar_IaxHttpEnableInflightCancellation(
	TEXT("iax.HttpEnableInflightCancellation"),
	GIaxHttpEnableInflightCancellation,
	TEXT("When enabled the system will attempt to cancel inflight http requests")
);

bool GHttpCacheEnabled = true;
static FAutoConsoleVariableRef CVar_HttpCacheEnabled(
	TEXT("iax.HttpCacheEnabled"),
	GHttpCacheEnabled,
	TEXT("When set to false the IAS cache will be ignored. No new data will be written to it and no data will be read from it.")
);

int32 GIasHttpCacheJournalMagic = 0;
static FAutoConsoleVariableRef CVar_IasHttpCacheJournalMagic(
	TEXT("ias.HttpCacheJournalMagic"),
	GIasHttpCacheJournalMagic,
	TEXT("A value used to mark entries in the IAS cache. Change the value to invalidate existing entries without deleting the cache on disk.")
);

/** Note that this will most likely be used before config hotfixs are applied */
bool GIaxHttpForceInitialConnectionCheck = true;
static FAutoConsoleVariableRef CVar_IaxHttpForceInitialConnectionCheck(
	TEXT("ias.IaxHttpForceInitialConnectionCheck"),
	GIaxHttpForceInitialConnectionCheck,
	TEXT("When true the IAX dispatcher will be forced to attempt to connect to at least one hostgroup before servicing requests")
);

bool GUseDownlinkBandwidthManager = true;
static FAutoConsoleVariableRef CVar_UseDLBWManager(
	TEXT("iax.UseDLBWManager"),
	GUseDownlinkBandwidthManager,
	TEXT("Toggle state for whether or not the HttpDispatcher will use the Downlink Bandwidth Manager.")
);

static TAutoConsoleVariable<int32> CVar_DLBWBandwidthOverride(
	TEXT("iax.DLBWBandwidthOverride"),
	0,
	TEXT("Value to set and apply an override for bandwidth allocation from the Downlink Bandwidth Manager. This is designed as a testing and safety value for IAX release and is not something to be supported by the end product.")
);

int32 GIaxMinimumBandwidthInKiBPerSecond = 256;
static FAutoConsoleVariableRef CVar_IaxMinimumBandwidthInKiBPerSecond(
	TEXT("iax.DLBWMinimumBandwidthInKiBPerSecond"),
	GIaxMinimumBandwidthInKiBPerSecond,
	TEXT("When using the Bandwidth Allocator to provide bandwidth values, guarantee a minimum of at least this value in Kibibytes/second (after conversion from Kilobits/second). Outside of gameplay, iax.DLBWMinimumBandwidthFrontEndInKiBPerSecond applies instead.")
);

int32 GIaxMinimumBandwidthFrontEndInKiBPerSecond = 256;
static FAutoConsoleVariableRef CVar_IaxMinimumBandwidthFrontEndInKiBPerSecond(
	TEXT("iax.DLBWMinimumBandwidthFrontEndInKiBPerSecond"),
	GIaxMinimumBandwidthFrontEndInKiBPerSecond,
	TEXT("Replaces iax.DLBWMinimumBandwidthInKiBPerSecond while the Bandwidth Allocator is in IdleGameplay, such as the FrontEnd. Value is in Kibibytes/second.")
);

bool GAllowOverSubscriptionOfBandwidthForDLBW = true;
static FAutoConsoleVariableRef CVar_AllowOverSubscriptionOfBandwidthForDLBW(
	TEXT("iax.EnableOverSubscriptionToDLBW"),
	GAllowOverSubscriptionOfBandwidthForDLBW,
	TEXT("This acts as a development rollback state for managing oversubscription of bandwidth from BA and should be removed from the final product.")
);

bool GAllowUnlimitedIasHttpRateLimitForDLBW = false;
static FAutoConsoleVariableRef CVar_DLBWAllowUnlimitedIasHttpRateLimit(
	TEXT("iax.AllowUnlimitedIasHttpRateLimitForDLBW"),
	GAllowUnlimitedIasHttpRateLimitForDLBW,
	TEXT("If true, and EnableOverSubscriptionToDLBW is also true, then a value of 0 is respected as 'unlimited' rather than 'zero'")
);

////////////////////////////////////////////////////////////////////////////////

// 1 Kilobit is equal to (1000 / 8 / 1024) kibibytes
static constexpr float KilobitToKibibyte = (1000.0f / 8.0f) / 1024.0f;

////////////////////////////////////////////////////////////////////////////////

// TODO: Should be a member of FHttpDispatcher but needs to be global so that we can expose GetHttpRateLimitKiBPerSecond to FOnDemandIoBackendStats for now
std::atomic<int32> DLBWHttpRateLimitKiBPerSecond = 0;

int32 GetHttpRateLimitKiBPerSecond()
{
#if UE_ALLOW_DISABLE_HTTP_LIMITS
	if (GIasHttpNoRateLimits)
	{
		return 0;
	}
#endif // UE_ALLOW_DISABLE_HTTP_LIMITS

	const int32 DLBWRate = DLBWHttpRateLimitKiBPerSecond.load();
	return (GUseDownlinkBandwidthManager && DLBWRate > 0) ? DLBWRate : GIasHttpRateLimitKiBPerSecond;
}

#if UE_ENABLE_ONSCREEN_STATISTICS

/**
 * Used to pass the max number of requests to the statistics system. Would be nice to have a cleaner way
 * to get this value there but that will have to wait until we get to a proper clean up pass.
 */
int32 GHttpRequestQueueLength = 0;

#endif // UE_ENABLE_ONSCREEN_STATISTICS

////////////////////////////////////////////////////////////////////////////////
static constexpr int32 GThreadPriorities[5] =
{
	EThreadPriority::TPri_Lowest,
	EThreadPriority::TPri_BelowNormal,
	EThreadPriority::TPri_SlightlyBelowNormal,
	EThreadPriority::TPri_Normal,
	EThreadPriority::TPri_AboveNormal
};

////////////////////////////////////////////////////////////////////////////////
namespace HttpIoDispatcher
{

#if UE_ALLOW_ERROR_SIMULATION

/** Used to help induce errors into our system for testing purposes */
class FRequestErrorSimulator
{
public:
	FRequestErrorSimulator()
	{
		SimulateError.Bind(TEXT("iax.HttpErrorChance"), TEXT("Chance that a request will fail with an error (0-100%) and optional request type filter [IAD/IAS/All]. By default the request filter will be set to All."));
		SimulateInvalidUrl.Bind(TEXT("iax.InvalidUrlChance"), TEXT("Chance that a url for a GET request will be invalid (0-100%) and optional request type filter [IAD/IAS/All]. By default the request filter will be set to All."));
	}

	~FRequestErrorSimulator() = default;

	bool ShouldSimulateError(EHttpRequestType RequestType)
	{
		return SimulateError.TriggerForRequestType(RequestType);
	}

	bool ShouldSimulateInvalidUrl(EHttpRequestType RequestType)
	{
		return SimulateInvalidUrl.TriggerForRequestType(RequestType);
	}

private:

	struct FChance
	{
		void Bind(const TCHAR* Name, const TCHAR* HelpTip)
		{
			ConsoleCommandHandle = FConsoleCommandPtr(IConsoleManager::Get().RegisterConsoleCommand(
				Name, HelpTip,
				FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateRaw(this, &FChance::OnSet),
				ECVF_Default));
		}

		bool TriggerForRequestType(EHttpRequestType RequestType)
		{
			if (Chance <= 0.0f)
			{
				return false;
			}

			if (!EnumHasAnyFlags(Filter, ToFilter(RequestType)))
			{
				return false;
			}

			return (FMath::FRand() * 100.0f) < Chance;
		}

		enum class ERequestFilter : uint8
		{
			Invalid = 0, // We must have at least one request type, so this is our error state
			Installed = 1 << 0,
			Streaming = 1 << 1,

			All = Installed | Streaming
		};

	private:
		ERequestFilter ToFilter(EHttpRequestType Type)
		{
			switch (Type)
			{
				case EHttpRequestType::Installed:
					return ERequestFilter::Installed;
				case EHttpRequestType::Streaming:
					return ERequestFilter::Streaming;
				default:
					checkNoEntry();
					return ERequestFilter::All;
			}
		}

		void OnSet(const TArray<FString>& Args, FOutputDevice& Ar)
		{
			if (Args.Num() < 1 || Args.Num() > 2)
			{
				UE_CVAR_ERROR_LOG(TEXT("Invalid args! Expected '<command> [chance (float)] [IAD/IAS/All (string)]'"));
				return;
			}

			float ParsedChance = 0.0f;
			if (!LexTryParseString(ParsedChance, *Args[0]) || ParsedChance < 0.0f || ParsedChance > 100.0f)
			{
				UE_CVAR_ERROR_LOG(TEXT("Invalid arg!, first arg should be a number between 0.0 and 100.0"));
				return;
			}

			ERequestFilter ParsedFilter = ParseFilter(Args, Ar);
			if (ParsedFilter == ERequestFilter::Invalid)
			{
				return;
			}

			Chance = ParsedChance;
			Filter = ParsedFilter;
		}

		ERequestFilter ParseFilter(const TArray<FString>& Args, FOutputDevice& Ar)
		{
			if (Args.Num() == 2)
			{
				if (Args[1] == TEXT("IAD"))
				{
					return ERequestFilter::Installed;
				}
				else if (Args[1] == TEXT("IAS"))
				{
					return ERequestFilter::Streaming;
				}
				else if (Args[1] == TEXT("All"))
				{
					return ERequestFilter::All;
				}
				else
				{
					UE_CVAR_ERROR_LOG(TEXT("Unrecognized arg!, filter arg should be [IAD/IAS/All]"));
					return ERequestFilter::Invalid;
				}
			}

			return ERequestFilter::All;
		}

		FConsoleCommandPtr	ConsoleCommandHandle;
		float				Chance = 0.0f;
		ERequestFilter		Filter = ERequestFilter::All;
	};

	FChance SimulateError;
	FChance SimulateInvalidUrl;
};

#endif // UE_ALLOW_ERROR_SIMULATION

/**
 * Tracks the lifespan of a http request for as long as we want to keep it active. When the token is
 * destroyed we will try to cancel the request if it is still in progress.
 */
class FCancellationToken
{
public:
	FCancellationToken(FMultiEndpointHttpClient& InClient, FMultiEndpointHttpClient::FHttpTicketId InTicketId)
		: Client(InClient)
		, TicketId(InTicketId)
	{
	}

	~FCancellationToken()
	{
		if (TicketId != 0)
		{
			Client.CancelRequest(TicketId);
		}
	}

	void OnRequestCompleted()
	{
		TicketId = 0;
	}

private:
	FMultiEndpointHttpClient& Client;
	FMultiEndpointHttpClient::FHttpTicketId TicketId;
};

////////////////////////////////////////////////////////////////////////////////
static FIoHash GetCacheKey(const FIoHash& ChunkHash, const FIoHttpRange& Range)
{
	FIoHashBuilder HashBuilder;
	HashBuilder.Update(ChunkHash.GetBytes(), sizeof(FIoHash::ByteArray));
	HashBuilder.Update(&Range, sizeof(FIoHttpRange));

	return HashBuilder.Finalize();
}

////////////////////////////////////////////////////////////////////////////////
static FIoHash GetCacheKey(const FName& HostGroup, const FIoRelativeUrl Url, const FIoHttpHeaders& Headers, const FIoHttpOptions& Options)
{
	FIoHashBuilder HashBuilder;

	TCHAR NameString[NAME_SIZE];
	const uint32 NameLength = HostGroup.GetPlainNameString(NameString);
	HashBuilder.Update(NameString, NameLength * sizeof(TCHAR));
	HashBuilder.Update(Url.ToString(), Url.Len() * sizeof(FIoRelativeUrl::ElementType));

	TConstArrayView<FAnsiString> HeadersView = Headers.ToArrayView();
	check(HeadersView.IsEmpty() || ((HeadersView.Num() % 2) == 0));
	for (int32 Idx = 0; Idx < HeadersView.Num(); Idx += 2)
	{
		const FAnsiString Name	= HeadersView[Idx];
		const FAnsiString Value = HeadersView[Idx + 1];
		HashBuilder.Update(*Name, Name.Len());
		HashBuilder.Update(*Value, Value.Len());
	}

	HashBuilder.Update(&Options.GetRange(), sizeof(FIoHttpRange));
	return HashBuilder.Finalize();
}

////////////////////////////////////////////////////////////////////////////////
static void AppendPartitionUrl(FAnsiStringBuilderBase& Url, const FIoRelativeUrl& RelativeUrl, const FIoHash& ChunkHash)
{
	TAnsiStringBuilder<41> HashString;
	HashString << ChunkHash;
	Url << *RelativeUrl
		<< "/" << HashString.ToView().Left(2)
		<< "/" << HashString
		<< UE::IoStore::Serialization::FOnDemandFileExt::Partition;
}

////////////////////////////////////////////////////////////////////////////////
struct FHttpRequestBlockAllocationTag : FDefaultBlockAllocationTag
{
	static constexpr uint32			BlockSize = 4 * 1024;
	static constexpr bool			AllowOversizedBlocks = false;
	static constexpr bool			RequiresAccurateSize = false;
	static constexpr bool			InlineBlockAllocation = true;
	static constexpr const char*	TagName = "IoHttpRequestLinear";

	using Allocator = TBlockAllocationCache<BlockSize, FAlignedAllocator>;
};

////////////////////////////////////////////////////////////////////////////////
enum class EHttpRequestFlags : uint32
{
	None				= 0,
	Issued				= (1 << 0),
	CacheInflight		= (1 << 1),
	HttpQueued			= (1 << 2),
	HttpInflight		= (1 << 3),
	CancelRequested		= (1 << 4),
	Completing			= (1 << 5),
	Completed			= (1 << 6),
	// EIoHttpFlags::AllowBackgroundDownload, kept here as well because it can be added after the request was created
	AllowBackgroundDownload	= (1 << 7),
	// Its download was cancelled by Suspend, so it is queued again instead of completed
	SuspendAborted			= (1 << 8),
	// Counted as requested, so queueing it again after a pause or a failed download does not count it twice
	CountedAsRequested		= (1 << 9),
	// Set on the first request of a batch in flight when the dispatcher was suspended. A failure is queued again
	// without counting against the host group, even when reported after the dispatcher resumed.
	InflightAtSuspend		= (1 << 10)
};
ENUM_CLASS_FLAGS(EHttpRequestFlags);

////////////////////////////////////////////////////////////////////////////////
struct FHttpRequest final
	: TConcurrentLinearObject<FHttpRequest, FHttpRequestBlockAllocationTag>
	, TIntrusiveListElement<FHttpRequest>
	, IIoHttpRequestHandle
{
	using FRefCountValue			= FReturnedRefCountValue;
	using FFlags					= TAtomicFlags<EHttpRequestFlags>;
	static uint32					NextSeqNo;

	EHttpRequestType				GetHttpRequestType() const		{ return Options.GetCategory() == 1 ? EHttpRequestType::Installed : EHttpRequestType::Streaming; }
	virtual EIoErrorCode			GetStatus() const override		{ return CompletionStatus.load(std::memory_order_acquire); }
	uint32							GetRangeSize() const			{ return Options.GetRange().IsValid() ? Options.GetRange().GetSize() : 0; }

	virtual void					AddRef() const override			{ RefCount.fetch_add(1, std::memory_order_acq_rel); }
	virtual FRefCountValue			GetRefCount() const override	{ return FRefCountValue(RefCount.load(std::memory_order_relaxed)); }
	virtual inline FRefCountValue	Release() const override;

	FIoHash							ChunkHash;
	FIoHttpRequestCompleted 		OnCompleted;
	FIoHttpHeaders					Headers;
	FIoHttpOptions					Options;
	FIoBuffer						Buffer;
	FIoRelativeUrl					RelativeUrl;
	FHttpRequest*					Next = nullptr;
	uint64							TotalRangeSize = 0;
	FName							HostGroupName;
	EIoErrorCode					CacheStatus = EIoErrorCode::Unknown;
	FFlags							Flags;
	mutable std::atomic<int32>		RefCount{0};
	std::atomic<EIoErrorCode>		CompletionStatus{EIoErrorCode::Unknown};
	uint32							SeqNo = ++NextSeqNo;

	TSharedPtr<FCancellationToken>	CancellationToken;
};
using FHttpRequestList = TIntrusiveList<FHttpRequest>;

////////////////////////////////////////////////////////////////////////////////
FReturnedRefCountValue FHttpRequest::Release() const
{
	const int32 PrevRefs = RefCount.fetch_sub(1, std::memory_order_acq_rel);
	if (PrevRefs == 1)
	{
		ensureMsgf(Next == nullptr, TEXT("The HTTP request must not be released while in a batch"));
#if !UE_BUILD_SHIPPING 
		const EHttpRequestFlags CurrentFlags = Flags.Get(std::memory_order_acq_rel);
		ensureMsgf(CurrentFlags == EHttpRequestFlags::None || EnumHasAnyFlags(CurrentFlags, EHttpRequestFlags::Completing | EHttpRequestFlags::Completed),
			TEXT("The HTTP request handle must not be released before the completion callback has been triggered."));
#endif
		delete this;
	}

	check(PrevRefs > 0);
	return FReturnedRefCountValue(PrevRefs - 1);
}

////////////////////////////////////////////////////////////////////////////////
static bool HttpRequestSortPredicate(const FHttpRequest& LHS, const FHttpRequest& RHS)
{
	// 'iax.HttpSortRequestsByType' must be enabled and the requests need to be of different types
	// Note this assumes that all requests in the chain have the same type which is currently true.
	if (GIaxHttpSortRequestsByType != 0 && LHS.GetHttpRequestType() != RHS.GetHttpRequestType())
	{
		if (GIaxHttpSortRequestsByType < 0) // Negative value favors streaming (IAS)
		{
			return LHS.GetHttpRequestType() == EHttpRequestType::Streaming;
		}

		if (GIaxHttpSortRequestsByType > 0) // Positive value favors installed (IAD)
		{
			return LHS.GetHttpRequestType() == EHttpRequestType::Installed;
		}
	}

	if (LHS.Options.GetPriority() == RHS.Options.GetPriority())
	{
		return LHS.SeqNo < RHS.SeqNo;
	}

	return LHS.Options.GetPriority() > RHS.Options.GetPriority();
}

uint32 FHttpRequest::NextSeqNo = 0;

////////////////////////////////////////////////////////////////////////////////
TArray<FIoOffsetAndLength> GetTotalRange(FHttpRequest* Request)
{
	TArray<FIoOffsetAndLength> Ranges;

	if (GHttpIoDispatcherMaxRangeKiB < 0)
	{
		// If GHttpIoDispatcherMaxRangeKiB is negative then we will make multipart range request
		// covering each request in the list. We can rely on the lower level systems to optimize
		// the requests later.
		for (FHttpRequest* It = Request; It != nullptr; It = It->Next)
		{
			// If the range is invalid we fetch the entire resource
			if (It->Options.GetRange().IsValid() == false)
			{
				return TArray<FIoOffsetAndLength>();
			}

			Ranges.Add(It->Options.GetRange().ToOffsetAndLength());
		}
	}
	else
	{
		// If GHttpIoDispatcherMaxRangeKiB is 0 or positive then we want to make a partial range request
		// and should only produce a single range to read.
		FIoHttpRange TotalRange;
		for (FHttpRequest* It = Request; It != nullptr; It = It->Next)
		{
			// If the range is invalid we fetch the entire resource
			if (It->Options.GetRange().IsValid() == false)
			{
				return TArray<FIoOffsetAndLength>();
			}
			TotalRange += It->Options.GetRange();
		}

		Ranges.Add(TotalRange.ToOffsetAndLength());
	}

	return Ranges;
}

////////////////////////////////////////////////////////////////////////////////
static bool AllowsBackgroundDownload(const FHttpRequest& Batch)
{
	for (const FHttpRequest* It = &Batch; It != nullptr; It = It->Next)
	{
		if (EnumHasAnyFlags(It->Flags.Get(), EHttpRequestFlags::AllowBackgroundDownload))
		{
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////
// Per-type inflight counts, indexed by EHttpRequestType.
using FInflightCountsByType = TStaticArray<int32, (int32)EHttpRequestType::NUM_SOURCES>;

////////////////////////////////////////////////////////////////////////////////
class FHttpFlowController
{
public:
	void							SetMaxInflight(int32 InMaxCount, uint64 InMaxBytes);
	int32							GetInflightCount(EHttpRequestType RequestType) const	{ return InflightCountsByType[(int32)RequestType]; }
	int32							GetMaxInflightCount() const								{ return MaxInflightCount; }
	bool							IsIdle() const											{ return InflightCount == 0; }
	bool							IsSaturated() const;
	void							OnRequestStarted(FHttpRequest& Request);
	/** bRequeued counts a failed request that will be sent again as cancelled rather than as an error */
	void							OnRequestCompleted(const FHttpRequest& Request, const FMultiEndpointHttpClientResponse& Response, bool bRequeued);

	static FHttpRequestList			CreateBatch(
										FHttpRequest& Request,
										uint32 MaxRangeSize,
										uint32 MaxGapSize,
										FHttpRequestList&& List,
										FHttpRequestList& OutRemaining);

private:
	static uint64					GetTotalRangeSize(const FHttpRequest& Request);

	FInflightCountsByType			InflightCountsByType{InPlace, 0};
	uint64							InflightBytes = 0;
	uint64							MaxInflightBytes = 0;
	int32							InflightCount = 0;
	int32							MaxInflightCount = 1;
};

////////////////////////////////////////////////////////////////////////////////
void FHttpFlowController::SetMaxInflight(int32 InMaxCount, uint64 InMaxBytes)
{
	MaxInflightCount	= FMath::Clamp(InMaxCount, 1, int32(HTTP::FEventLoop::MaxActiveTickets));
	MaxInflightBytes	= InMaxBytes;
}

bool FHttpFlowController::IsSaturated() const
{
	return InflightCount >= MaxInflightCount || (MaxInflightBytes > 0 && InflightBytes >= MaxInflightBytes);
}

void FHttpFlowController::OnRequestStarted(FHttpRequest& Request)
{
	InflightCount++;
	InflightCountsByType[(int32)Request.GetHttpRequestType()]++;
	Request.TotalRangeSize = GetTotalRangeSize(Request);
	InflightBytes += Request.TotalRangeSize;

	FOnDemandIoBackendStats::Get()->OnHttpStarted(Request.GetHttpRequestType(), Request.TotalRangeSize);
}

void FHttpFlowController::OnRequestCompleted(const FHttpRequest& Request, const FMultiEndpointHttpClientResponse& Response, bool bRequeued)
{
	const EHttpRequestType RequestType	= Request.GetHttpRequestType();
	ensure(InflightCount > 0 && InflightCountsByType[(int32)RequestType] > 0 && InflightBytes >= Request.TotalRangeSize);
	InflightCount--;
	InflightCountsByType[(int32)RequestType]--;
	InflightBytes -= Request.TotalRangeSize;

	FOnDemandIoBackendStats::Get()->OnHttpCompleted(
		RequestType,
		Response.StatusCode,
		Response.Body.GetSize(),
		Response.Sample.GetTotalMs(),
		Response.RetryCount,
		Response.CDNCacheStatus,
		Response.IsCanceled() || bRequeued,
		Request.TotalRangeSize);
}

uint64 FHttpFlowController::GetTotalRangeSize(const FHttpRequest& Request)
{
	FIoHttpRange TotalRange;
	for (const FHttpRequest* It = &Request; It != nullptr; It = It->Next)
	{
		if (It->Options.GetRange().IsValid() == false)
		{
			return 0;
		}
		TotalRange += It->Options.GetRange();
	}

	return TotalRange.GetSize();
}

FHttpRequestList FHttpFlowController::CreateBatch(
	FHttpRequest& Request,
	uint32 MaxRangeSize,
	uint32 MaxGapSize,
	FHttpRequestList&& List,
	FHttpRequestList& OutRemaining)
{
	// If any request didn't specify a range we fetch the whole resource 
	for (const FHttpRequest& Existing : List)
	{
		if (Existing.Options.GetRange().IsValid() == false)
		{
			return MoveTemp(List);
		}
	}

	auto AddRange = [](const FIoHttpRange& Lhs, const FIoHttpRange& Rhs, uint32& OutGap) -> FIoHttpRange
	{
		const FIoHttpRange Sum	= Lhs + Rhs;
		const uint32 Growth		= Sum.GetSize() - Lhs.GetSize();
		const uint32 Useful		= Rhs.GetSize();
		OutGap					= Growth > Useful ? Growth - Useful : 0;

		return Sum;
	};

	OutRemaining = MoveTemp(List);

	TArray<FHttpRequest*, TInlineAllocator<32>> SortedRequests;
	for (FHttpRequest& R : OutRemaining)
	{
		SortedRequests.Add(&R);
	}
	SortedRequests.Sort([](const FHttpRequest& Lhs, const FHttpRequest& Rhs)
	{
		return Lhs.Options.GetRange().GetMin() < Rhs.Options.GetRange().GetMin();
	});

	const bool bRemoved = OutRemaining.Remove(&Request);
	check(bRemoved);

	FHttpRequestList	Batch(&Request);
	FIoHttpRange		Range = Request.Options.GetRange();

	const int32 Count	= SortedRequests.Num();
	const int32 Index	= SortedRequests.Find(&Request);
	int32 LhsIdx		= Index - 1;
	int32 RhsIdx		= Index + 1;

	for (;;)
	{
		FHttpRequest* Lhs		= LhsIdx > INDEX_NONE ? SortedRequests[LhsIdx] : nullptr;
		FHttpRequest* Rhs		= RhsIdx < Count ? SortedRequests[RhsIdx] : nullptr;
		FHttpRequest* Candidate	= nullptr;

		if (Lhs == nullptr)
		{
			Candidate = Rhs;
		}
		else if (Rhs == nullptr)
		{
			Candidate = Lhs;
		}
		else
		{
			uint32 LhsGap = 0;
			uint32 RhsGap = 0;
			const FIoHttpRange LhsRange = AddRange(Range, Lhs->Options.GetRange(), LhsGap);
			const FIoHttpRange RhsRange = AddRange(Range, Rhs->Options.GetRange(), RhsGap);

			const bool bLhsValid = LhsRange.GetSize() <= MaxRangeSize && (MaxGapSize == MAX_uint32 || LhsGap <= MaxGapSize);
			const bool bRhsValid = RhsRange.GetSize() <= MaxRangeSize && (MaxGapSize == MAX_uint32 || RhsGap <= MaxGapSize);

			if (!bLhsValid && !bRhsValid)
			{
				Candidate = nullptr;
			}
			else if (!bLhsValid)
			{
				Candidate = Rhs;
			}
			else if (!bRhsValid)
			{
				Candidate = Lhs;
			}
			else
			{
				if (LhsGap != RhsGap)
				{
					Candidate = LhsGap < RhsGap ? Lhs : Rhs;
				}
				else
				{
					Candidate = LhsRange.GetSize() < RhsRange.GetSize() ? Lhs : Rhs;
				}
			}
		}

		if (Candidate == nullptr)
		{
			break;
		}

		uint32 Gap = 0;
		const FIoHttpRange NextRange = AddRange(Range, Candidate->Options.GetRange(), Gap);
		if ((NextRange.GetSize() > MaxRangeSize) || (MaxGapSize < MAX_uint32 && Gap > MaxGapSize))
		{
			break;
		}

		Range = NextRange;
		OutRemaining.Remove(Candidate);
		Batch.AddTail(Candidate);

		if (Candidate == Lhs)
		{
			LhsIdx--;
		}
		else
		{
			RhsIdx++;
		}
	}

	return Batch;
}

////////////////////////////////////////////////////////////////////////////////
#if UE_TRACE_HTTP_ENABLED

class FTraceContext
{
public:
	void					Init(void* Dispatcher);
	void					TraceRequestStarted(FHttpRequest* Request, const ANSICHAR* Url);
	void					TraceRequestCompleted(
								const FHttpRequest* Request,
								const FMultiEndpointHttpClientResponse& Response,
								const FOnDemandHostGroup& HostGroup);
	void					TracePackageName(const FIoChunkId& ChunkId);
	static FTraceContext&	Get();

private:
	struct FPackageNameCache
	{
		static constexpr int32 Slack = 256;

		void Reset()
		{
			PackageName.Reset();
			Filename.Reset();
		}

		TUtf8StringBuilder<Slack>	Filename;
		TStringBuilder<Slack>		PackageName;
	};

	uint64				Dispatcher = 0;
	FPackageNameCache	PackageNameCache;
};

////////////////////////////////////////////////////////////////////////////////
void FTraceContext::Init(void* InDispatcher)
{
	Get().Dispatcher = uint64(InDispatcher);
	TRACE_HTTP_DISPATCHER_CREATED(uint64(InDispatcher), "HttpIoDispatcher");
	TRACE_HTTP_CATEGORY_CREATED(uint8(EHttpRequestType::Streaming), "Streaming");
	TRACE_HTTP_CATEGORY_CREATED(uint8(EHttpRequestType::Installed), "Install");
}

FTraceContext& FTraceContext::Get()
{
	static FTraceContext Ctx;
	return Ctx;
}

void FTraceContext::TraceRequestStarted(FHttpRequest* Request, const ANSICHAR* Url)
{
	TRACE_HTTP_REQUEST_STARTED(Dispatcher, uint64(Request), Url, Request->Options.GetPriority(), Request->Options.GetCategory());

	if (Request->ChunkHash.IsZero())
	{
		// Generic HTTP request
		return;
	}

	for (const FHttpRequest* It = Request; It != nullptr; It = It->Next)
	{
		const FIoChunkId&	ChunkId	= It->Options.GetMetadata().GetChunkId();
		const FIoHttpRange	Range	= It->Options.GetRange();
		TracePackageName(ChunkId);
		TRACE_HTTP_CHUNK_RANGE_ADDED(uint64(Request), ChunkId, Range.GetMin(), Range.GetMax());
	}
}

void FTraceContext::TraceRequestCompleted(
	const FHttpRequest* Request,
	const FMultiEndpointHttpClientResponse& Response,
	const FOnDemandHostGroup& HostGroup)
{
	FAnsiStringView Host = HostGroup.GetUrl(Response.HostIndex != INDEX_NONE ? Response.HostIndex : HostGroup.GetPrimaryIndex());
	TRACE_HTTP_REQUEST_COMPLETED(uint64(Request), Host.GetData(), Response.StatusCode, uint32(Response.Body.GetSize()));
}

void FTraceContext::TracePackageName(const FIoChunkId& ChunkId)
{
#if UE_TRACE_HTTP_METADATA_ENABLED
	const bool bTraceHttpChannelEnabled = UE_TRACE_CHANNELEXPR_IS_ENABLED(HttpChannel);
	if (bTraceHttpChannelEnabled == false)
	{
		return;
	}

	PackageNameCache.Reset();
	if (FStringView PackageName = UE::IoStore::TryConvertChunkIdToPackageName(
		ChunkId,
		PackageNameCache.Filename,
		PackageNameCache.PackageName); !PackageName.IsEmpty())
	{
		FPackageId PackageId;
		FMemory::Memcpy(&PackageId, &ChunkId, sizeof(FPackageId));
		UE_TRACE_PACKAGE_NAME(PackageId, FName(PackageNameCache.PackageName));
	}

#endif // UE_TRACE_HTTP_METADATA_ENABLED
}

#define TRACE_INIT(Dispatcher) \
	FTraceContext::Get().Init(Dispatcher)
#define TRACE_REQUEST_STARTED(Request, Url) \
	FTraceContext::Get().TraceRequestStarted(Request, Url)
#define TRACE_REQUEST_COMPLETED(Request, Response, HostGroup) \
	FTraceContext::Get().TraceRequestCompleted(Request, Response, HostGroup)

////////////////////////////////////////////////////////////////////////////////
#else

#define TRACE_INIT(...)
#define TRACE_REQUEST_STARTED(...)
#define TRACE_REQUEST_COMPLETED(...)

#endif // UE_TRACE_HTTP_ENABLED

////////////////////////////////////////////////////////////////////////////////
class FHttpQueue
{
public:
	explicit FHttpQueue(FHttpFlowController& InFlowController);
	~FHttpQueue() = default;

	void			Reprioritize(FHttpRequest* Request, int32 NewPriority);
	bool			Cancel(FHttpRequest* Request);
	void			Enqueue(FHttpRequest* Request);
	FHttpRequest*	Dequeue();

	/**
	 * Walk every chunk-bound request in the queue under the lock, calling the
	 * supplied functor with (ChunkId, current priority) and applying the returned
	 * priority. Marks the heap dirty if any priority changed so the next Dequeue()
	 * reheapifies. Generic HTTP requests (no chunk hash) are skipped - they're not
	 * eligible for chunk-priority rules.
	 */
	void			RecomputePriorities(TFunctionRef<int32(const FIoChunkId&, int32)> Functor);

#if !UE_BUILD_SHIPPING
	/**
	 * Snapshot of one batch head (or generic request) for the on-screen debug
	 * display. Carries every field HttpRequestSortPredicate consults, so the
	 * display can sort with the exact same ordering the queue uses for
	 * dequeue. Debug-only - gated to !UE_BUILD_SHIPPING.
	 */
	struct FQueuedRequestSnapshot
	{
		FIoChunkId			ChunkId;
		int32				Priority;
		uint32				RangeSize;
		uint32				SeqNo;
		EHttpRequestType	RequestType;
		int32				BatchSize;	// 1 for generic requests, head+tail count for chunk batches
	};

	/**
	 * Walk the heap (batch heads + generic requests) under the mutex and
	 * append one entry per scheduled item to OutSnapshot. The heap is what
	 * Dequeue() pops from, so this matches the granularity of actual
	 * downloads - tails ride with their batch's head and are not surfaced
	 * individually. Returns the total scheduled item count.
	 */
	int32			SnapshotForDisplay(TArray<FQueuedRequestSnapshot, TInlineAllocator<32>>& OutSnapshot);
#endif // !UE_BUILD_SHIPPING

	void			OnTogglePause(bool bPause, EHttpRequestTypeFilter Filter);
	bool			IsPaused(FHttpRequest* Request) const;

	/** Pauses every request, see FHttpIoDispatcher::Suspend. */
	void			Suspend();
	/** Ends the suspension and returns the requests that are no longer paused, for the caller to enqueue or complete. */
	void			Resume(TArray<FHttpRequest*>& OutReleased);
	bool			IsSuspended() const
	{
		return bSuspended.load(std::memory_order_relaxed);
	}
	/** Queues an in-flight request again, paused if requests are paused. Returns false if it was cancelled, for the caller to complete. */
	bool			Requeue(FHttpRequest* Request);
	/** Calls Visitor under the lock for every paused request while suspended. */
	void			ForEachSuspendedRequest(TFunctionRef<void(const FHttpRequest&)> Visitor);

private:

	void			EnqueueInternal(FHttpRequest* Request);
	void			PauseQueuedRequests();
	void			UnpauseRequests(TArray<FHttpRequest*>* OutReleased);

	TArray<FHttpRequest*>			Heap;
	TMap<FIoHash, FHttpRequestList>	ByChunkKey;
	FHttpFlowController&			FlowController;
	FMutex							Mutex;
	EHttpRequestTypeFilter			PauseFilter = EHttpRequestTypeFilter::None;
	TArray<FHttpRequest*>			PausedRequests;
	std::atomic<bool>				bSuspended = false;
	bool							bReprioritize = false;

	/** Slack to leave in containers when emptying them */
	static constexpr int32			ContainerSlackSize = 16;
};

////////////////////////////////////////////////////////////////////////////////

FHttpQueue::FHttpQueue(FHttpFlowController& InFlowController)
	: FlowController(InFlowController)
{
	Heap.Reserve(ContainerSlackSize);
	ByChunkKey.Reserve(ContainerSlackSize);
}

void FHttpQueue::Reprioritize(FHttpRequest* Request, int32 NewPriority)
{
	TUniqueLock Lock(Mutex);

	if (IsPaused(Request))
	{
		Request->Options.SetPriority(NewPriority);
		return;
	}

	const bool bGenericHttpRequest = Request->ChunkHash.IsZero();
	if (bGenericHttpRequest)
	{
		if (int32 Index = Heap.Find(Request); Index != INDEX_NONE)
		{
			Request->Options.SetPriority(NewPriority);
			bReprioritize = true;
		}
		return;
	}

	FHttpRequestList* List = ByChunkKey.Find(Request->ChunkHash);
	if (List == nullptr)
	{
		ensure(Heap.Find(Request) == INDEX_NONE);
		return;
	}

	for (FHttpRequest& Existing : *List)
	{
		if (NewPriority > Existing.Options.GetPriority())
		{
			Existing.Options.SetPriority(NewPriority);
			bReprioritize = true;
		}
	}
}

void FHttpQueue::RecomputePriorities(TFunctionRef<int32(const FIoChunkId&, int32)> Functor)
{
	// Snapshot-then-apply pattern. Functor is potentially CPU-heavy (rule
	// evaluation, registry lookups, expression parsing) and may itself acquire
	// other locks; we don't want to hold the queue mutex across that work
	// because Enqueue / Dequeue / Cancel run on hot paths.
	//
	// Step 1: under the lock, snapshot (chunk hash, head ChunkId, current
	// priority) for every chunk batch.
	// Step 2: drop the lock and evaluate Functor for each entry.
	// Step 3: re-acquire the lock and apply changes - re-find each batch by
	// chunk hash since requests can be cancelled / dequeued between snapshot
	// and apply (we just skip entries that disappeared).
	struct FEntry
	{
		FIoHash		ChunkHash;
		FIoChunkId	ChunkId;
		int32		CurrentPriority;
		int32		NewPriority;
	};
	TArray<FEntry, TInlineAllocator<16>> Snapshot;

	{
		TUniqueLock Lock(Mutex);
		Snapshot.Reserve(ByChunkKey.Num());
		for (TPair<FIoHash, FHttpRequestList>& Pair : ByChunkKey)
		{
			// ByChunkKey only contains non-empty lists - Cancel and Dequeue
			// remove entries when the list goes empty.
			FHttpRequest* Head = Pair.Value.PeekHead();
			ensure(Head != nullptr);
			if (!Head)
			{
				continue;
			}
			FEntry& Out				= Snapshot.AddDefaulted_GetRef();
			Out.ChunkHash			= Pair.Key;
			Out.ChunkId				= Head->Options.GetMetadata().GetChunkId();
			Out.CurrentPriority		= Head->Options.GetPriority();
			Out.NewPriority			= Out.CurrentPriority;
		}
	}

	// Outside the lock - Functor may take other locks and do heavy work.
	bool bAnyChanged = false;
	for (FEntry& Entry : Snapshot)
	{
		Entry.NewPriority = Functor(Entry.ChunkId, Entry.CurrentPriority);
		bAnyChanged = bAnyChanged || (Entry.NewPriority != Entry.CurrentPriority);
	}

	if (!bAnyChanged)
	{
		return;
	}

	// Apply phase. Each chunk batch may have been mutated since the snapshot
	// (cancelled, dequeued, or had requests added). We re-find by chunk hash
	// and silently skip anything that's gone. Why head-driven, why apply to
	// every member: only the head's priority drives heap ordering today, but
	// EnqueueInternal does NOT retroactively coerce existing tails to a newly-
	// raised head. After a partial dequeue (CreateBatch can split a batch) a
	// stale tail can become the new head - applying uniformly avoids that
	// leak. Unlike Reprioritize() (which only raises on behalf of game
	// callers), this method writes the rule-driven priority unconditionally,
	// including down-moves - rule output is the absolute new priority.
	{
		TUniqueLock Lock(Mutex);
		bool bAppliedAny = false;
		for (const FEntry& Entry : Snapshot)
		{
			if (Entry.NewPriority == Entry.CurrentPriority)
			{
				continue;
			}
			if (FHttpRequestList* List = ByChunkKey.Find(Entry.ChunkHash))
			{
				for (FHttpRequest& Request : *List)
				{
					Request.Options.SetPriority(Entry.NewPriority);
				}
				bAppliedAny = true;
			}
		}
		if (bAppliedAny)
		{
			bReprioritize = true;
		}
	}
}

#if !UE_BUILD_SHIPPING
int32 FHttpQueue::SnapshotForDisplay(TArray<FQueuedRequestSnapshot, TInlineAllocator<32>>& OutSnapshot)
{
	TUniqueLock Lock(Mutex);

	// Iterate Heap (the actual scheduling structure) instead of ByChunkKey so
	// each entry corresponds to one Dequeue() candidate - i.e., one HTTP
	// download. For chunk batches the heap holds the batch's head; tails ride
	// with their head and aren't independently scheduled, so we surface a
	// BatchSize count rather than separate rows.
	for (const FHttpRequest* Head : Heap)
	{
		FQueuedRequestSnapshot& Out = OutSnapshot.AddDefaulted_GetRef();
		Out.ChunkId		= Head->Options.GetMetadata().GetChunkId();
		Out.Priority	= Head->Options.GetPriority();
		Out.RangeSize	= Head->GetRangeSize();
		Out.SeqNo		= Head->SeqNo;
		Out.RequestType	= Head->GetHttpRequestType();
		Out.BatchSize	= 1;

		// For chunk requests the head's ChunkHash keys into ByChunkKey, where
		// the full batch list lives. Walk it once to total range size and
		// count tails so the display can show "+N tails" alongside the head.
		if (!Head->ChunkHash.IsZero())
		{
			if (const FHttpRequestList* List = ByChunkKey.Find(Head->ChunkHash))
			{
				Out.BatchSize = 0;
				for (const FHttpRequest& Member : *List)
				{
					++Out.BatchSize;
					if (&Member != Head)
					{
						Out.RangeSize += Member.GetRangeSize();
					}
				}
			}
		}
	}
	return Heap.Num();
}
#endif // !UE_BUILD_SHIPPING

static void ReportEnqueued(FHttpRequest& Request, uint64 RangeSize)
{
	const EHttpRequestFlags PreviousFlags = Request.Flags.Add(EHttpRequestFlags::CountedAsRequested);
	if (EnumHasAnyFlags(PreviousFlags, EHttpRequestFlags::CountedAsRequested))
	{
		FOnDemandIoBackendStats::Get()->OnHttpRequeued(Request.GetHttpRequestType(), RangeSize);
	}
	else
	{
		FOnDemandIoBackendStats::Get()->OnHttpEnqueued(Request.GetHttpRequestType(), RangeSize);
	}
}

bool FHttpQueue::Cancel(FHttpRequest* Request)
{
	TUniqueLock Lock(Mutex);

	if (IsPaused(Request))
	{
		if(PausedRequests.Remove(Request) != 0)
		{
			// Cancel stats assume that the request was enqueued, so we have to add that back
			ReportEnqueued(*Request, 0);
			FOnDemandIoBackendStats::Get()->OnHttpDequeued(Request->GetHttpRequestType(), 0, /*bWasCanceled=*/true);
			FOnDemandIoBackendStats::Get()->OnHttpUnpaused(Request->GetHttpRequestType());
			return true;
		}
	}

	const bool bGenericHttpRequest = Request->ChunkHash.IsZero();
	if (bGenericHttpRequest)
	{
		ensure(Request->Next == nullptr);
		if (int32 Index = Heap.Find(Request); Index != INDEX_NONE)
		{
			Algo::HeapRemoveAtBy(Heap, Index, UE::Dereference, HttpRequestSortPredicate);
			Heap.Pop();
			const bool bWasCanceled = true;
			FOnDemandIoBackendStats::Get()->OnHttpDequeued(Request->GetHttpRequestType(), Request->GetRangeSize(), bWasCanceled);
			return true;
		}
		return false;
	}

	// Note: Even if a batch exists for the given chunk hash, it doesn't necessarily mean this request is included in that batch.
	FHttpRequestList* List = ByChunkKey.Find(Request->ChunkHash);
	if ((List == nullptr) || (List->Remove(Request) == false))
	{
		ensure(Heap.Find(Request) == INDEX_NONE);
		return false;
	}

	// If the request was the first for this chunk we push any of the remaining requests to the heap
	if (int32 Index = Heap.Find(Request); Index != INDEX_NONE)
	{
		Algo::HeapRemoveAtBy(Heap, Index, UE::Dereference, HttpRequestSortPredicate);
		Heap.Pop();

		if (!List->IsEmpty())
		{
			FHttpRequest* Head = List->PeekHead();
			ensure(Heap.Find(Head) == INDEX_NONE);
			Heap.Add(Head);
			Algo::HeapPushBy(Heap, UE::Dereference, HttpRequestSortPredicate);
		}
	}

	if (List->IsEmpty())
	{
		ByChunkKey.Remove(Request->ChunkHash);
	}

	const bool bWasCanceled = true;
	FOnDemandIoBackendStats::Get()->OnHttpDequeued(Request->GetHttpRequestType(), Request->GetRangeSize(), bWasCanceled);

	return true;
}

void FHttpQueue::Enqueue(FHttpRequest* Request)
{
	TUniqueLock Lock(Mutex);

	if (IsPaused(Request))
	{
		PausedRequests.Add(Request);
		FOnDemandIoBackendStats::Get()->OnHttpPaused(Request->GetHttpRequestType());

		return;
	}

	EnqueueInternal(Request);
}

void FHttpQueue::EnqueueInternal(FHttpRequest* Request)
{
	check(Request->Next == nullptr);

	Request->Flags.Remove(EHttpRequestFlags::CacheInflight);
	ReportEnqueued(*Request, Request->GetRangeSize());

	const bool bGenericHttpRequest = Request->ChunkHash.IsZero();
	if (bGenericHttpRequest)
	{
		Heap.Add(Request);
		Algo::HeapPushBy(Heap, UE::Dereference, HttpRequestSortPredicate);
		Request->Flags.Add(EHttpRequestFlags::HttpQueued);
		return;
	}

	if (FHttpRequestList* List = ByChunkKey.Find(Request->ChunkHash))
	{
		ensure(List->IsEmpty() == false);
		FHttpRequest& Head = *List->PeekHead();
		if (Request->Options.GetPriority() > Head.Options.GetPriority())
		{
			Head.Options.SetPriority(Request->Options.GetPriority());
			bReprioritize = true;
		}
		else
		{
			Request->Options.SetPriority(Head.Options.GetPriority());
		}

		List->AddTail(Request);
	}
	else
	{
		Heap.Add(Request);
		Algo::HeapPushBy(Heap, UE::Dereference, HttpRequestSortPredicate);
		ByChunkKey.Add(Request->ChunkHash, FHttpRequestList(Request));
	}

	Request->Flags.Add(EHttpRequestFlags::HttpQueued);
}

FHttpRequest* FHttpQueue::Dequeue()
{
	TUniqueLock Lock(Mutex);

	if (Heap.IsEmpty())
	{
		ensure(ByChunkKey.IsEmpty());
		return nullptr;
	}

	if (bReprioritize)
	{
		bReprioritize = false;
		Algo::HeapifyBy(Heap, UE::Dereference, HttpRequestSortPredicate);
	}

	FHttpRequest* Next = nullptr;

	// Each type's minimum number of slots (see iax.HttpMinInflightIAD/IAS and iax.HttpMinInflightFractionIAD/IAS)
	const float FractionIAD = FMath::Clamp(GIaxHttpMinInflightFractionIAD, 0.0f, 1.0f);
	const float FractionIAS = FMath::Clamp(GIaxHttpMinInflightFractionIAS, 0.0f, 1.0f);
	const float FractionScale = 1.0f / FMath::Max(FractionIAD + FractionIAS, 1.0f);
	const int32 MaxInflightCount = FlowController.GetMaxInflightCount();
	int32 MinInflightIAD = FMath::Max(GIaxHttpMinInflightIAD, FMath::CeilToInt32(FractionIAD * FractionScale * float(MaxInflightCount)));
	int32 MinInflightIAS = FMath::Max(GIaxHttpMinInflightIAS, FMath::CeilToInt32(FractionIAS * FractionScale * float(MaxInflightCount)));
	if (MinInflightIAD + MinInflightIAS > MaxInflightCount)
	{
		// Rounding up, or large slot counts, can ask for more slots than there are: the larger minimum gives up the excess, and each keeps at least one slot
		int32& LargerMin = MinInflightIAS >= MinInflightIAD ? MinInflightIAS : MinInflightIAD;
		int32& SmallerMin = MinInflightIAS >= MinInflightIAD ? MinInflightIAD : MinInflightIAS;
		SmallerMin = FMath::Min(SmallerMin, MaxInflightCount - 1);
		LargerMin = FMath::Max(MaxInflightCount - SmallerMin, 1);
	}

	// When both types are below their minimum, the one with less of its minimum in flight goes first, IAS on a tie
	const int64 InflightIAD = FlowController.GetInflightCount(EHttpRequestType::Installed);
	const int64 InflightIAS = FlowController.GetInflightCount(EHttpRequestType::Streaming);
	const bool bIASFirst = (InflightIAS*MinInflightIAD) <= (InflightIAD*MinInflightIAS); // aka InflightIAS/MinInflightIAS <= InflightIAD/MinInflightIAD, cross-multiplied to avoid dividing by zero

	// Takes the highest priority request of the given type while it has fewer in flight than its minimum
	auto DequeueIfBelowMinimum = [this](const EHttpRequestType RequestType, const int32 MinInflight) -> FHttpRequest*
	{
		if (FlowController.GetInflightCount(RequestType) >= MinInflight)
		{
			return nullptr;
		}

		// TODO: track the queued count per type, so this scan is skipped when the type has nothing queued
		int32 BestIndex = INDEX_NONE;
		for (int32 Index = 0; Index < Heap.Num(); ++Index) // O(n); type-aware heap walk could prune this, but this is relatively cheap even at thousands of entries
		{
			if (Heap[Index]->GetHttpRequestType() != RequestType)
			{
				continue;
			}

			if (BestIndex == INDEX_NONE || HttpRequestSortPredicate(*Heap[Index], *Heap[BestIndex]))
			{
				BestIndex = Index;
			}
		}

		if (BestIndex != INDEX_NONE)
		{
			FHttpRequest* Request = Heap[BestIndex];
			Algo::HeapRemoveAtBy(Heap, BestIndex, UE::Dereference, HttpRequestSortPredicate);
			Heap.Pop();
			return Request;
		}

		return nullptr;
	};

	// A type below its minimum goes first
	if (bIASFirst)
	{
		Next = DequeueIfBelowMinimum(EHttpRequestType::Streaming, MinInflightIAS);
	}
	if (Next == nullptr)
	{
		Next = DequeueIfBelowMinimum(EHttpRequestType::Installed, MinInflightIAD);
	}
	if (Next == nullptr && !bIASFirst)
	{
		Next = DequeueIfBelowMinimum(EHttpRequestType::Streaming, MinInflightIAS);
	}

	if (Next == nullptr)
	{
		Algo::HeapPopBy(Heap, UE::Dereference, HttpRequestSortPredicate);
		Next = Heap.Pop(EAllowShrinking::No);
	}

	if (Heap.IsEmpty())
	{
		Heap.Empty(ContainerSlackSize);
	}

	if (Next == nullptr)
	{
		return Next;
	}

	if (FHttpRequestList* List = ByChunkKey.Find(Next->ChunkHash))
	{
		// The request on the heap is expected to be the first in the list
		ensure(Next == List->PeekHead());

		if (GHttpIoDispatcherMaxRangeKiB < 0)
		{
			// Fetch the entire batch
			Next = List->PeekHead();
			ByChunkKey.Remove(Next->ChunkHash);
		}
		else
		{
			FHttpRequestList	Requests(MoveTemp(*List));
			*List								= FHttpRequestList();
			const uint32		MaxRangeSize	= uint32(GHttpIoDispatcherMaxRangeKiB) << 10;
			const uint32		MaxGapSize		= GHttpIoDispatcherMaxMergeGapKiB > 0 ? uint32(GHttpIoDispatcherMaxMergeGapKiB) << 10 : MAX_uint32;
			FHttpRequestList	Batch			= FHttpFlowController::CreateBatch(*Next, MaxRangeSize, MaxGapSize, MoveTemp(Requests), *List);

			if (List->IsEmpty())
			{
				ByChunkKey.Remove(Next->ChunkHash);
			}
			else
			{
				// Push the first request in the remaining list to the heap when there's more requests for the same chunk hash
				FHttpRequest* Head = List->PeekHead();
				ensure(Heap.Find(Head) == INDEX_NONE);
				Heap.Add(Head);
				Algo::HeapPushBy(Heap, UE::Dereference, HttpRequestSortPredicate);
			}

			Next = Batch.PeekHead();
		}
	}

	if (ByChunkKey.IsEmpty())
	{
		ByChunkKey.Empty(ContainerSlackSize);
	}

	for (FHttpRequest* It = Next; It != nullptr; It = It->Next)
	{
		It->Flags.Add(EHttpRequestFlags::HttpInflight);
		It->Flags.Remove(EHttpRequestFlags::HttpQueued);
		bool bWasCanceled = false;
		FOnDemandIoBackendStats::Get()->OnHttpDequeued(It->GetHttpRequestType(), It->GetRangeSize(), bWasCanceled);
	}

	return Next;
}

void FHttpQueue::OnTogglePause(bool bPause, EHttpRequestTypeFilter Filter)
{
	UE::TUniqueLock _(Mutex);

	if (bPause)
	{
		EnumAddFlags(PauseFilter, Filter);
		PauseQueuedRequests();
	}
	else
	{
		EnumRemoveFlags(PauseFilter, Filter);
		UnpauseRequests(nullptr);
	}
}

void FHttpQueue::Suspend()
{
	UE::TUniqueLock _(Mutex);

	bSuspended.store(true, std::memory_order_relaxed);
	PauseQueuedRequests();
}

void FHttpQueue::Resume(TArray<FHttpRequest*>& OutReleased)
{
	UE::TUniqueLock _(Mutex);

	bSuspended.store(false, std::memory_order_relaxed);
	UnpauseRequests(&OutReleased);
}

bool FHttpQueue::Requeue(FHttpRequest* Request)
{
	check(Request->Next == nullptr);
	UE::TUniqueLock _(Mutex);

	Request->Flags.Remove(EHttpRequestFlags::HttpInflight);

	// Checked under the lock: FHttpQueue::Cancel runs after the flag is set, so a cancel either sees the request here or the flag stops it
	if (Request->Flags.HasAny(EHttpRequestFlags::CancelRequested))
	{
		return false;
	}

	if (IsPaused(Request))
	{
		PausedRequests.Add(Request);
		FOnDemandIoBackendStats::Get()->OnHttpPaused(Request->GetHttpRequestType());
	}
	else
	{
		EnqueueInternal(Request);
	}

	return true;
}

void FHttpQueue::ForEachSuspendedRequest(TFunctionRef<void(const FHttpRequest&)> Visitor)
{
	UE::TUniqueLock _(Mutex);

	if (!IsSuspended())
	{
		return;
	}

	for (const FHttpRequest* Request : PausedRequests)
	{
		Visitor(*Request);
	}
}

void FHttpQueue::PauseQueuedRequests()
{
	// Remove any queued requests which now be paused
	TArray<FHttpRequest*> NewHeap;
	for (FHttpRequest* HeadRequest :Heap)
	{
		if (FHttpRequestList* List = ByChunkKey.Find(HeadRequest->ChunkHash))
		{
			bool bRemovedHeadRequest = false;

			// Strip paused requests from the list
			FHttpRequest* Iterator = List->PeekHead();
			while (Iterator != nullptr)
			{
				FHttpRequest* ListRequest = Iterator;
				Iterator = ListRequest->Next;

				if (IsPaused(ListRequest))
				{
					if (ListRequest == HeadRequest)
					{
						bRemovedHeadRequest = true;
					}

					List->Remove(ListRequest);

					check(ListRequest->Next == nullptr);
					PausedRequests.Add(ListRequest);
					FOnDemandIoBackendStats::Get()->OnHttpDequeued(ListRequest->GetHttpRequestType(), ListRequest->GetRangeSize(), /*bWasCanceled*/ false);
					FOnDemandIoBackendStats::Get()->OnHttpPaused(ListRequest->GetHttpRequestType());
				}
			}

			// If the list is now empty we can remove the entire request from Heap
			if (List->IsEmpty())
			{
				ByChunkKey.Remove(HeadRequest->ChunkHash);
			}
			// If we removed the head request we need to replace it in Heap with a non paused request
			else if (bRemovedHeadRequest)
			{
				NewHeap.Add(List->PeekHead());
				Algo::HeapPushBy(NewHeap, UE::Dereference, HttpRequestSortPredicate);
			}
			else
			{
				NewHeap.Add(HeadRequest);
				Algo::HeapPushBy(NewHeap, UE::Dereference, HttpRequestSortPredicate);
			}
		}
		else if (IsPaused(HeadRequest))
		{
			check(HeadRequest->Next == nullptr);
			PausedRequests.Add(HeadRequest);

			FOnDemandIoBackendStats::Get()->OnHttpDequeued(HeadRequest->GetHttpRequestType(), HeadRequest->GetRangeSize(), /*bWasCanceled*/ false);
			FOnDemandIoBackendStats::Get()->OnHttpPaused(HeadRequest->GetHttpRequestType());
		}
		else
		{
			NewHeap.Add(HeadRequest);
			Algo::HeapPushBy(NewHeap, UE::Dereference, HttpRequestSortPredicate);
		}
	}

	Heap = MoveTemp(NewHeap);
}

void FHttpQueue::UnpauseRequests(TArray<FHttpRequest*>* OutReleased)
{
	TArray<FHttpRequest*> StillPaused;
	for (FHttpRequest* Request : PausedRequests)
	{
		if (IsPaused(Request))
		{
			StillPaused.Add(Request);
			continue;
		}

		if (OutReleased != nullptr)
		{
			OutReleased->Add(Request);
		}
		else
		{
			// Add the newly unpaused request back to the queue
			EnqueueInternal(Request);
		}
		FOnDemandIoBackendStats::Get()->OnHttpUnpaused(Request->GetHttpRequestType());
	}

	PausedRequests = MoveTemp(StillPaused);
}

bool FHttpQueue::IsPaused(FHttpRequest* Request) const
{
	check(Request != nullptr);

	if (IsSuspended())
	{
		return true;
	}

	// Only iax.HttpPause sets the filter, so in Shipping this returns here
	if (PauseFilter == EHttpRequestTypeFilter::None)
	{
		return false;
	}

	switch (Request->GetHttpRequestType())
	{
		case EHttpRequestType::Installed:
		{
			return EnumHasAnyFlags(PauseFilter, EHttpRequestTypeFilter::Installed);
		}
		case EHttpRequestType::Streaming:
		{
			return EnumHasAnyFlags(PauseFilter, EHttpRequestTypeFilter::Streaming);
		}
		default:
		{
			checkNoEntry();
			return false;
		}
	}
}

////////////////////////////////////////////////////////////////////////////////
class FHttpDispatcher final
	: public FRunnable
	, public FSingleThreadRunnable
	, public IOnDemandHttpIoDispatcher
{
public:
									FHttpDispatcher(TUniquePtr<IIasCache>&& Cache);
									~FHttpDispatcher();

private:
	// FRunnable
	virtual bool					Init() override;
	virtual uint32					Run() override;
	virtual void					Stop() override;
	virtual void					Exit() override;
	virtual FSingleThreadRunnable*	GetSingleThreadInterface() override
	{
		return this;
	}

	//FSingleThreadRunnable
	virtual void					Tick() override;
	// IHttpIoDispatcher
	virtual void					Shutdown() override;
	virtual void					GetHttpStats(FOnDemandHttpStats& Out) const override;
	virtual FIoStatus				RegisterHostGroup(FOnDemandRegisterHostGroupArgs&& Args) override;
	virtual bool					IsHostGroupRegistered(const FName& HostGroup) const override;
	virtual FIoHttpRequest			CreateRequest(
										IIoHttpRequestHandle*& First,
										IIoHttpRequestHandle*& Last,
										const FName& HostGroupName,
										const FIoRelativeUrl& RelativeUrl,
										const FIoHttpOptions& Options,
										FIoHttpHeaders&& Headers,
										FIoHttpRequestCompleted&& OnCompleted,
										const FIoHash* ChunkHash) override;
	virtual void					IssueRequest(IIoHttpRequestHandle& Handle) override;
	virtual void					CancelRequest(FIoHttpRequest Handle) override;
	virtual void					UpdateRequestPriority(FIoHttpRequest Handle, int32 NewPriority) override;
	virtual void					AllowBackgroundDownload(FIoHttpRequest Handle) override;

	virtual FIoStatus				CacheResponse(const FIoHttpResponse& Response) override;
	virtual FIoStatus				EvictFromCache(const FIoHttpResponse& Response) override;

	virtual uint32					Suspend(FIoHttpBackgroundDownloads& OutDownloads) override;
	virtual void					Resume(uint32 SuspensionId) override;

	// IOnDemandHttpIoDispatcher
#if UE_IAS_CACHE_LAYOUT_DEBUG
	virtual bool					GetCacheDebugLayout(FOnDemandStreamingCacheLayout& OutLayout, int32 NumRegions) const override;
#endif

	void							PerformInitialConnectionCheck();
	void							UpdateThreadPriorityIfNeeded();

	static TUniquePtr<FMultiEndpointHttpClient> CreateHttpClient();
	void							RecreateHttpClientIfNeeded();

	bool							TryReadFromCache(FHttpRequest* Request);
	bool							TryReadFromLocalSource(const TSharedPtr<IIoHttpLocalChunkSource>& LocalSource, FHttpRequest* Request);
	/** Queues the requests of an unfinished batch again, paused while suspended, completing any that were cancelled. */
	void							RequeueSuspendedRequests(FHttpRequest* RequestChain);
	/** Lists the suspended requests that allow a background download. */
	void							GetBackgroundDownloads(FIoHttpBackgroundDownloads& OutDownloads);
	
	bool							ProcessHttpRequests();
	void							CancelRemainingHttpRequests();
	void							WaitOnRemainingHttpRequests();

	FHttpRequest*					DequeueHttpRequests();
	void							CompleteHttpRequest(FHttpRequest& Request, FMultiEndpointHttpClientResponse&& HttpResponse);
	void							CompleteRequest(FHttpRequest& Request, TArray<FAnsiString>&& Headers, const FResponseBody& Data, uint32 StatusCode, bool bCached);
	void							CompleteRequest(FHttpRequest& Request, const FIoBuffer& Body, uint32 StatusCode, bool bCached)
									{
										CompleteRequest(Request, TArray<FAnsiString>(), FResponseBody(Body), StatusCode, bCached);
									}

	void							RecomputeRequestPriorities();

	int32							CalculateRequestQueueLengthMax() const;

	void							ApplyCancellationToken(FHttpRequest* RequestChain, FMultiEndpointHttpClient::FHttpTicketId TicketId);
	void							CompleteCancellationToken(FHttpRequest* RequestChain);

	void							UpdateHostGroup(FOnDemandHostGroup& HostGroup, const FMultiEndpointHttpClientResponse& Response) const;
	int32							TestHostGroupConnection(TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError);

	void							SubscribeToBandwidthManager(const FName& FeatureName, IModularFeature* InFeature);
	void							UnsubscribeFromBandwidthManager();
	/** Applies an allocation from the Bandwidth Allocator to DLBWHttpRateLimitKiBPerSecond, in gameplay and outside of it */
	void							OnBandwidthAllocationChanged(int32 AllottedBandwidthKbps, bool bIsEnforcing);
	bool							ShouldSimulateError(EHttpRequestType RequestType);
	static bool						HasConditionalHeaders(FHttpRequest& Request);
	static void						TryStripConditionalHeaders(FHttpRequest& Request);

#if UE_ALLOW_HTTP_PAUSE
	void							OnPauseCommand(bool bShouldPause, const TArray<FString>& Args, FOutputDevice& Ar);
#endif //UE_ALLOW_HTTP_PAUSE

#if !UE_BUILD_SHIPPING
	/** OnGetOnScreenMessages handler - populates the on-screen debug overlay
	 *  with the current HTTP queue's chunk requests, sorted by priority. */
	void							DisplayActiveRequests(FCoreDelegates::FSeverityMessageMap& OutMessages);
	FDelegateHandle					DisplayActiveRequestsHandle;
#endif

	TUniquePtr<IIasCache>					Cache;
	TUniquePtr<FMultiEndpointHttpClient>	HttpClient;
	TUniquePtr<FRunnableThread>				Thread;
	EThreadPriority							ThreadPriority = EThreadPriority::TPri_Normal;
	FHttpFlowController						FlowController;
	FHttpQueue								HttpQueue{FlowController};
	FEventRef								WakeUp;
	/** Keeps assignment of the CancellationToken safe between ::CancelRequest and ::ProcessHttpRequests */
	FMutex									CancellationMutex;
	/** The first request of every batch taken from the queue, until its HTTP request completes */
	TArray<FHttpRequest*>					InflightBatches;
	/** Taken before the queue's lock and CancellationMutex */
	FMutex									InflightBatchesMutex;
	/** The suspensions not resumed yet. The queue is suspended while there is any. */
	TArray<uint32>							ActiveSuspensions;
	uint32									NextSuspensionId = 0;
	/** Taken before InflightBatchesMutex */
	FMutex									SuspensionMutex;
	/** Guards HttpClient recreation and access from other threads. */
	mutable FMutex							HttpClientMutex;
	FDelegateHandle							OnRecreateHttpClientHandle;
	FDelegateHandle							OnConfigSectionsChangedHandle;
	FDelegateHandle							OnHostGroupRegisteredHandle;
#if !NO_CVARS
	FDelegateHandle							OnJournalMagicChangedHandle;
#endif // !NO_CVARS
	std::atomic_bool						bRecreateHttpClient = false;
	std::atomic_bool						bStopRequested = false;
	std::atomic_int32_t						InflightRequestCount{0};
	
	FDelegateHandle							OnBandwidthPriorityStateChangeHandle;
	FDelegateHandle							OnBandwidthInterfaceRegistrationHandle;
	bool									bRestrictBandwidthOverSubscriptionLogSpam = false;
	FDelegateHandle                         OnBandwidthAllocatorReadyHandle;
	std::atomic<bool>                       bGuranteedBandwidthValueSet = false;

	/** Tracks the current state of the game, as provided by IDownlinkBandwidthAllocatorInterface */
	std::atomic<EGameState>					GameState = EGameState::Idle;
	/** State management to prevent multiple subscriptions to  the bandwidth allocator */
	std::atomic<bool>						bHasSubscribedToBandwidthAllocator = false;
	/** The allocator this dispatcher subscribed to. Allocator callbacks run under the allocator's lock, so they use this rather than the modular feature lookup */
	std::atomic<IDownlinkBandwidthAllocatorInterface*>	SubscribedBandwidthAllocator = nullptr;
	/** Shared with the deferred EndOfEngineInit registration, which cannot be unregistered */
	TSharedRef<std::atomic<bool>>           bIsAlive = MakeShared<std::atomic<bool>>(true);

#if UE_ALLOW_HTTP_PAUSE
	FConsoleCommandPtr						PauseCommand;
	FConsoleCommandPtr						UnpauseCommand;
#endif // UE_ALLOW_HTTP_PAUSE

#if UE_ALLOW_DROP_CACHE
	FConsoleCommandPtr						DropCacheCommand;
#endif // UE_ALLOW_DROP_CACHE

#if UE_ALLOW_ERROR_SIMULATION
	FRequestErrorSimulator					RequestErrorSimulator;
#endif // UE_ALLOW_ERROR_SIMULATION
};

////////////////////////////////////////////////////////////////////////////////
FHttpDispatcher::FHttpDispatcher(TUniquePtr<IIasCache>&& InCache)
	: Cache(MoveTemp(InCache))
{
	if (Cache)
	{
		// Hotfixes to [Ias] re-apply the streaming cache write limits.
		OnConfigSectionsChangedHandle = FCoreDelegates::TSOnConfigSectionsChanged().AddLambda([this](const FString& IniFilename, const TSet<FString>& SectionNames)
			{
				if (IniFilename == GEngineIni && SectionNames.Contains(TEXT("Ias")))
				{
					const FIasCacheConfig CacheConfig = Config::GetStreamingCacheConfig(FCommandLine::Get());
					Cache->UpdateWriteRate(CacheConfig.WriteRate, CacheConfig.Demand);
				}
			});
	}

	// Wakes ::Run() if it is waiting on FOnDemandHostGroupRegistry::ResolveInitialConnection
	OnHostGroupRegisteredHandle = FOnDemandHostGroupRegistry::Get().OnHostGroupRegistered().AddLambda([this](const FName&)
		{
			WakeUp->Trigger();
		});

#if !NO_CVARS
	if (Cache)
	{
		OnJournalMagicChangedHandle = CVar_IasHttpCacheJournalMagic->OnChangedDelegate().AddLambda([this](IConsoleVariable* Cvar)
			{
				Cache->UpdateMagicValue(GIasHttpCacheJournalMagic);
			});
	}
#endif // !NO_CVARS

#if UE_ALLOW_HTTP_PAUSE
	PauseCommand = FConsoleCommandPtr(IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("iax.HttpPause"),
		TEXT("Pause all http requests. Passing in 'IAD' or 'IAS' as an arg to only pause requests of that type"),
		FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateLambda([this](const TArray<FString>& Args, FOutputDevice& Ar) -> void
			{
				OnPauseCommand(/*bShouldPause*/ true, Args, Ar);
			}),
		ECVF_Default));

	UnpauseCommand = FConsoleCommandPtr(IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("iax.HttpUnpause"),
		TEXT("Unpause all http requests. Passing in 'IAD' or 'IAS' as an arg to only unpause requests of that type"),
		FConsoleCommandWithArgsAndOutputDeviceDelegate::CreateLambda([this](const TArray<FString>& Args, FOutputDevice& Ar) -> void
			{
				OnPauseCommand(/*bShouldPause*/ false, Args, Ar);
			}),
		ECVF_Default));
#endif // UE_ALLOW_HTTP_PAUSE

#if UE_ALLOW_DROP_CACHE
	DropCacheCommand = FConsoleCommandPtr(IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("ias.DropCache"),
		TEXT("Resets the IAS cache and deletes the data from disk."),
		FConsoleCommandDelegate::CreateLambda([this]() -> void
			{
				if (Cache)
				{
					Cache->Drop();
				}
			}),
		ECVF_Default));
#endif // UE_ALLOW_DROP_CACHE

	const int32 ThreadPriorityIndex			= FMath::Clamp(GOnDemandBackendThreadPriorityIndex, 0, (int32)UE_ARRAY_COUNT(GThreadPriorities) - 1);
	EThreadPriority DesiredThreadPriority	= (EThreadPriority)GThreadPriorities[ThreadPriorityIndex];
	ThreadPriority							= DesiredThreadPriority;

	const uint32 StackSize					= 0; // Use default stack size
	const uint64 ThreadAffinityMask			= FGenericPlatformAffinity::GetNoAffinityMask();
	const EThreadCreateFlags CreateFlags	= EThreadCreateFlags::None;
	const bool bAllowPreFork				= FParse::Param(FCommandLine::IsInitialized() ? FCommandLine::Get() : TEXT(""), TEXT("-Ias.EnableHttpThreadPreFork"));

	Thread.Reset(FForkProcessHelper::CreateForkableThread(this, TEXT("IoService.Http"), StackSize, ThreadPriority, ThreadAffinityMask, CreateFlags, bAllowPreFork));
	TRACE_INIT(this);

#if !UE_BUILD_SHIPPING
	DisplayActiveRequestsHandle = FCoreDelegates::OnGetOnScreenMessages.AddRaw(this, &FHttpDispatcher::DisplayActiveRequests);
#endif


#if !UE_SERVER
	FDelayedAutoRegisterHelper(EDelayedRegisterRunPhase::EndOfEngineInit, [this, bAlive = bIsAlive]()
		{
			if (!bAlive->load())
			{
				return;
			}

			IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface();
			if (BAInterface)
			{
				SubscribeToBandwidthManager(IDownlinkBandwidthAllocatorInterface::GetModularFeatureName(), BAInterface);
			}
			else
			{
				OnBandwidthInterfaceRegistrationHandle = IDownlinkBandwidthAllocatorInterface::ListenForInterfaceCreation([this](const FName& FeatureName, IModularFeature* InFeature)
					{
						if (!bHasSubscribedToBandwidthAllocator.load())
						{
							SubscribeToBandwidthManager(FeatureName, InFeature);
						}
					});
			}
		});
#endif // !UE_SERVER
};

FHttpDispatcher::~FHttpDispatcher()
{
	bIsAlive->store(false);
	FOnDemandHostGroupRegistry::Get().OnHostGroupRegistered().Remove(OnHostGroupRegisteredHandle);

#if !UE_BUILD_SHIPPING
	FCoreDelegates::OnGetOnScreenMessages.Remove(DisplayActiveRequestsHandle);
#endif

	if (OnRecreateHttpClientHandle.IsValid())
	{
		OnRecreateHttpClient.Remove(OnRecreateHttpClientHandle);
		OnRecreateHttpClientHandle.Reset();
	}

	FCoreDelegates::TSOnConfigSectionsChanged().Remove(OnConfigSectionsChangedHandle);

#if !NO_CVARS
	if (OnJournalMagicChangedHandle.IsValid())
	{
		CVar_IasHttpCacheJournalMagic->OnChangedDelegate().Remove(OnJournalMagicChangedHandle);
		OnJournalMagicChangedHandle.Reset();
	}
#endif // !NO_CVARS

	CVar_DLBWBandwidthOverride->ClearOnChangedCallback();

	IDownlinkBandwidthAllocatorInterface::UnBindFromInterfaceCreationCheck(OnBandwidthInterfaceRegistrationHandle);
	OnBandwidthInterfaceRegistrationHandle.Reset();

	// Exit() is skipped when Init() fails, so make sure the allocator no longer references this
	UnsubscribeFromBandwidthManager();

	Thread.Reset();
}

bool FHttpDispatcher::Init()
{
	OnRecreateHttpClientHandle = OnRecreateHttpClient.AddLambda([this]()
		{
			bRecreateHttpClient = true;
			WakeUp->Trigger();
		});

	// Sets an initial value in case of delay for bandwidth manager registration
	DLBWHttpRateLimitKiBPerSecond = static_cast<int32>(GIasHttpRateLimitKiBPerSecond);

	TUniquePtr<FMultiEndpointHttpClient> NewHttpClient = CreateHttpClient();

	{
		TUniqueLock _(HttpClientMutex);
		HttpClient = MoveTemp(NewHttpClient);
	}

	return HttpClient.IsValid();
}

void FHttpDispatcher::SubscribeToBandwidthManager(const FName& FeatureName, IModularFeature* InFeature)
{
	IDownlinkBandwidthAllocatorInterface* BAInterface = static_cast<IDownlinkBandwidthAllocatorInterface*>(InFeature);

	if (FeatureName != IDownlinkBandwidthAllocatorInterface::GetModularFeatureName() || !BAInterface)
	{
		// Function called with inapproriate Feature pointer
		return;
	}

	SubscribedBandwidthAllocator.store(BAInterface);

	CVar_DLBWBandwidthOverride->SetOnChangedCallback(FConsoleVariableDelegate::CreateLambda(
		[this](IConsoleVariable* ConsoleVariable)
		{
			if (IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface())
			{
				int32 NewMin;
				ConsoleVariable->GetValue(NewMin);
				NewMin = FMath::Max(NewMin, 0);

				const FString ServiceName = TEXT("HttpDispatcher");
				BAInterface->ChangeServiceGuaranteedBandwidth(ServiceName, NewMin);
			}
		}));

	const FString ServiceName = TEXT("HttpDispatcher");
	OnBandwidthAllocatorReadyHandle = BAInterface->IsBandwidthAllocatorReady([this, ServiceName](const bool bIsReady)
		{
			if (!bIsReady)
			{
				// Allocator torn down (e.g. PIE ended); re-apply the guarantee on the next ready transition
				bGuranteedBandwidthValueSet = false;

				// The allocator resets to IdleGameplay on teardown without broadcasting a state change
				GameState = EGameState::Idle;
#if UE_ENABLE_ONSCREEN_STATISTICS
				FOnDemandIoBackendStats::Get()->OnGameplayStateChanged(GameState);
#endif // UE_ENABLE_ONSCREEN_STATISTICS
				return;
			}

			IDownlinkBandwidthAllocatorInterface* BAInterface = SubscribedBandwidthAllocator.load();
			if (BAInterface && !bGuranteedBandwidthValueSet.exchange(true))
			{
				BAInterface->ChangeServiceGuaranteedBandwidth(ServiceName, static_cast<int32>((float)GIasHttpRateLimitKiBPerSecond / UE::IoStore::KilobitToKibibyte));
			}
		});

	BAInterface->SetServiceCallback(ServiceName,
		[this](int32 AllottedBandwidthKbps, bool bIsEnforcing)
		{
			OnBandwidthAllocationChanged(AllottedBandwidthKbps, bIsEnforcing);
		});

	OnBandwidthPriorityStateChangeHandle = BAInterface->ListenToAllocatorStateChange(
		[this](UE::BandwidthAllocatorInterface::EBandwidthDistributionPriorityState PriorityState)
		{
			switch (PriorityState)
			{
			case UE::BandwidthAllocatorInterface::EBandwidthDistributionPriorityState::IdleGameplay:
				GameState = EGameState::Idle;
				break;
			case UE::BandwidthAllocatorInterface::EBandwidthDistributionPriorityState::InGameplay:
				GameState = EGameState::Gameplay;
				break;
			default:
				checkNoEntry();
			}

#if UE_ENABLE_ONSCREEN_STATISTICS
			FOnDemandIoBackendStats::Get()->OnGameplayStateChanged(GameState);
#endif // UE_ENABLE_ONSCREEN_STATISTICS
		});

	bHasSubscribedToBandwidthAllocator.store(true);
}

void FHttpDispatcher::UnsubscribeFromBandwidthManager()
{
#if !UE_SERVER
	if (!bHasSubscribedToBandwidthAllocator.exchange(false))
	{
		return;
	}

	if (IDownlinkBandwidthAllocatorInterface* BAInterface = IDownlinkBandwidthAllocatorInterface::GetInterface())
	{
		BAInterface->UnregisterFromBandwidthAllocator(TEXT("HttpDispatcher"));

		BAInterface->UnBindFromAllocatorStateChange(OnBandwidthPriorityStateChangeHandle);
		OnBandwidthPriorityStateChangeHandle.Reset();

		BAInterface->UnBindFromAllocatorIsReady(OnBandwidthAllocatorReadyHandle);
		OnBandwidthAllocatorReadyHandle.Reset();
	}

	SubscribedBandwidthAllocator.store(nullptr);
#endif // !UE_SERVER
}

void FHttpDispatcher::OnBandwidthAllocationChanged(int32 AllottedBandwidthKbps, bool bIsEnforcing)
{
	IDownlinkBandwidthAllocatorInterface* BAInterface = SubscribedBandwidthAllocator.load();
	if (!BAInterface)
	{
		return;
	}

	if (!bIsEnforcing)
	{
		DLBWHttpRateLimitKiBPerSecond = GIasHttpRateLimitKiBPerSecond;
		UE_LOGF(LogHttpIoDispatcher, Log, "Bandwidth Allocator is not enforcing, setting DLBWHttpRateLimitKiBPerSecond: %i", DLBWHttpRateLimitKiBPerSecond.load());
		return;
	}

	const int32 AllottedKiBPerSecond = static_cast<int32>((float)AllottedBandwidthKbps * UE::IoStore::KilobitToKibibyte);

	const bool bIsInGameplay = GameState == EGameState::Gameplay;
	const int32 ConfiguredMinimumKiBPerSecond = bIsInGameplay ? GIaxMinimumBandwidthInKiBPerSecond : GIaxMinimumBandwidthFrontEndInKiBPerSecond;
	const bool bUseUnlimitedRate = GAllowOverSubscriptionOfBandwidthForDLBW && ConfiguredMinimumKiBPerSecond == 0 && GAllowUnlimitedIasHttpRateLimitForDLBW;

	int32 NewRateLimitKiBPerSecond = 0;
	if (!bUseUnlimitedRate)
	{
		// The minimum is applied in KiB so that rounding 1 Kilobit down to 0 KiB cannot defeat it
		const int32 MinimumKiBPerSecond = GAllowOverSubscriptionOfBandwidthForDLBW ? ConfiguredMinimumKiBPerSecond : 0;
		NewRateLimitKiBPerSecond = FMath::Max3(UE::BandwidthAllocatorInterface::MinimumEnforcementBandwidthKbps, MinimumKiBPerSecond, AllottedKiBPerSecond);
	}

	DLBWHttpRateLimitKiBPerSecond = NewRateLimitKiBPerSecond;

	const bool bIsOverSubscribed = NewRateLimitKiBPerSecond > AllottedKiBPerSecond;
	if (bIsOverSubscribed && !bRestrictBandwidthOverSubscriptionLogSpam)
	{
		UE_LOGF(LogHttpIoDispatcher, Warning, "FHttpDispatcher has entered an over subscription state with DLBW! Actual Allocation: %i KiBps from AllottedBandwidth: %i KiBps", NewRateLimitKiBPerSecond, AllottedKiBPerSecond);
		BAInterface->TrackAllocatorErrors();
	}
	bRestrictBandwidthOverSubscriptionLogSpam = bIsOverSubscribed;

	UE_LOGF(LogHttpIoDispatcher, Verbose, "Setting %ls DLBWHttpRateLimitKiBPerSecond: %i", bIsInGameplay ? TEXT("Gameplay") : TEXT("Idle"), NewRateLimitKiBPerSecond);
}

uint32 FHttpDispatcher::Run()
{
	check(HttpClient.IsValid());

	PerformInitialConnectionCheck();

	for (;;)
	{
		UpdateThreadPriorityIfNeeded();

		Tick();

		if (bStopRequested.load(std::memory_order_relaxed))
		{
			break;
		}

		WakeUp->Wait(FOnDemandHostGroupRegistry::Get().GetNumDisconnectedHostGroups() > 0 ? GIasHttpHealthCheckWaitTime : MAX_uint32);
	}

	CancelRemainingHttpRequests();
	WaitOnRemainingHttpRequests();

	return 0;
}

void FHttpDispatcher::Stop()
{
	bool bExpected = false;
	if (bStopRequested.compare_exchange_strong(bExpected, true))
	{
		WakeUp->Trigger();
	}
}

void FHttpDispatcher::Exit()
{
	UnsubscribeFromBandwidthManager();
}

void FHttpDispatcher::Tick()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::Tick);

	const int32 NumReconnected = FOnDemandHostGroupRegistry::Get().Tick(
		[this](TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError)
		{
			return TestHostGroupConnection(Urls, TestPath, OutError);
		});

	if (FOnDemandIoBackendStats* Stats = FOnDemandIoBackendStats::Get())
	{
		for (int32 Index = 0; Index < NumReconnected; ++Index)
		{
			Stats->OnHttpConnected();
		}
	}

	// TODO: It would be better to only update connections as they need it, consider doing this on
	// hostgroup connect/disconnect events.
	HttpClient->UpdateConnections();

	RecomputeRequestPriorities();
	ProcessHttpRequests();
}

#if !UE_BUILD_SHIPPING

#include "Internationalization/Text.h"

static bool GDisplayActiveHttpRequests = false;
static FAutoConsoleVariableRef CVar_IoStoreDisplayActiveRequests(
	TEXT("IoStore.DisplayActiveRequests"),
	GDisplayActiveHttpRequests,
	TEXT("On-screen display of active HTTP IoStore requests with priority and chunk metadata."));

static int32 GDisplayActiveHttpRequestsMaxEntries = 15;
static FAutoConsoleVariableRef CVar_IoStoreDisplayActiveRequestsMaxEntries(
	TEXT("IoStore.DisplayActiveRequestsMaxEntries"),
	GDisplayActiveHttpRequestsMaxEntries,
	TEXT("Maximum number of active HTTP requests to display on screen (0 = all)."));

void FHttpDispatcher::DisplayActiveRequests(FCoreDelegates::FSeverityMessageMap& OutMessages)
{
	if (!GDisplayActiveHttpRequests)
	{
		return;
	}

	// Snapshot the queue's heap (one entry per scheduled HTTP download -
	// batches show as their head with a tail count) under its mutex so we
	// don't dereference freed pointers if a request completes mid-display.
	// The TInlineAllocator keeps the common case (small queue) heap-allocation-
	// free. The whole feature, including this storage, compiles out in Shipping.
	TArray<FHttpQueue::FQueuedRequestSnapshot, TInlineAllocator<32>> Snapshot;
	const int32 TotalCount = HttpQueue.SnapshotForDisplay(Snapshot);

	// Sort with the same predicate the queue uses for Dequeue() so the
	// display order matches the actual download order.
	const int32 SortByType = GIaxHttpSortRequestsByType;
	Snapshot.Sort([SortByType](const FHttpQueue::FQueuedRequestSnapshot& A, const FHttpQueue::FQueuedRequestSnapshot& B)
	{
		if (SortByType != 0 && A.RequestType != B.RequestType)
		{
			if (SortByType < 0) // Favor streaming (IAS)
			{
				return A.RequestType == EHttpRequestType::Streaming;
			}
			// Favor installed (IAD)
			return A.RequestType == EHttpRequestType::Installed;
		}
		if (A.Priority == B.Priority)
		{
			return A.SeqNo < B.SeqNo; // FIFO tie-break
		}
		return A.Priority > B.Priority;
	});

	OutMessages.Add(FCoreDelegates::EOnScreenMessageSeverity::Info,
		FText::FromString(FString::Printf(TEXT("=== Active HTTP IoStore Requests: %d (in download order) ==="), TotalCount)));

	const int32 MaxDisplay = (GDisplayActiveHttpRequestsMaxEntries > 0)
		? FMath::Min(GDisplayActiveHttpRequestsMaxEntries, Snapshot.Num())
		: Snapshot.Num();

	TMap<FName, FChunkMetadataValue> Metadata;
	for (int32 i = 0; i < MaxDisplay; ++i)
	{
		const FHttpQueue::FQueuedRequestSnapshot& Entry = Snapshot[i];

		Metadata.Reset();
		const bool bHasRegistryMetadata = UE::IoStore::GetChunkMetadata(Entry.ChunkId, Metadata);

		FString ChunkIdStr;
		Entry.ChunkId.ToString(ChunkIdStr);

		// Always show ChunkType + total batch range size so every row carries
		// the basics even when no producer registered streaming metadata.
		// BatchSize > 1 means this is a coalesced batch - head + (BatchSize - 1)
		// tails ship together as one HTTP call.
		FString Line = FString::Printf(TEXT("[%d] Pri:%d SeqNo:%u Type:%s SizeKB:%u Batch:%d ChunkId:%s"),
			i + 1, Entry.Priority, Entry.SeqNo,
			*LexToString(Entry.ChunkId.GetChunkType()),
			Entry.RangeSize / 1024, Entry.BatchSize, *ChunkIdStr);

		if (bHasRegistryMetadata)
		{
			for (const TPair<FName, FChunkMetadataValue>& KV : Metadata)
			{
				if (const double* AsDouble = KV.Value.TryGet<double>())
				{
					Line += FString::Printf(TEXT(" %s:%g"), *KV.Key.ToString(), *AsDouble);
				}
				else if (const FName* AsName = KV.Value.TryGet<FName>())
				{
					Line += FString::Printf(TEXT(" %s:%s"), *KV.Key.ToString(), *AsName->ToString());
				}
			}
		}
		OutMessages.Add(FCoreDelegates::EOnScreenMessageSeverity::Info, FText::FromString(Line));
	}

	if (Snapshot.Num() > MaxDisplay)
	{
		OutMessages.Add(FCoreDelegates::EOnScreenMessageSeverity::Info,
			FText::FromString(FString::Printf(TEXT("... and %d more"), Snapshot.Num() - MaxDisplay)));
	}
}

#endif // !UE_BUILD_SHIPPING

void FHttpDispatcher::Shutdown()
{
	bool bExpected = false;
	if (bStopRequested.compare_exchange_strong(bExpected, true))
	{
		WakeUp->Trigger();
	}
}

void FHttpDispatcher::GetHttpStats(FOnDemandHttpStats& Out) const
{
	TUniqueLock _(HttpClientMutex);

	if (HttpClient.IsValid())
	{
		HttpClient->GetHttpStats(Out);
	}
}

int32 FHttpDispatcher::TestHostGroupConnection(TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError)
{
	return ConnectionTest(Urls, TestPath, GIasHttpTimeOutMs, bStopRequested, OutError);
}

FIoHttpRequest FHttpDispatcher::CreateRequest(
	IIoHttpRequestHandle*& First,
	IIoHttpRequestHandle*& Last,
	const FName& HostGroupName,
	const FIoRelativeUrl& RelativeUrl,
	const FIoHttpOptions& Options,
	FIoHttpHeaders&& Headers,
	FIoHttpRequestCompleted&& OnCompleted,
	const FIoHash* ChunkHash)
	
{
	FHttpRequest* Request	= new FHttpRequest();
	Request->OnCompleted	= MoveTemp(OnCompleted);
	Request->Headers		= MoveTemp(Headers);
	Request->Options		= Options;
	Request->RelativeUrl	= RelativeUrl;
	Request->HostGroupName	= HostGroupName;
	check(Request->Next == nullptr);

	if (EnumHasAnyFlags(Options.GetFlags(), EIoHttpFlags::AllowBackgroundDownload))
	{
		Request->Flags.Add(EHttpRequestFlags::AllowBackgroundDownload);
	}

	if (ChunkHash != nullptr)
	{
		Request->ChunkHash = *ChunkHash;
		if (Options.GetCacheKey().IsZero())
		{
			Request->Options.SetCacheKey(GetCacheKey(*ChunkHash, Options.GetRange()));
		}
	}
	else
	{
		Request->ChunkHash = FIoHash::Zero;
		if (Options.GetCacheKey().IsZero())
		{
			Request->Options.SetCacheKey(GetCacheKey(HostGroupName, Request->RelativeUrl, Request->Headers, Request->Options));
		}
	}

	if (Last == nullptr)
	{
		ensure(First == nullptr);
		First = Request;
	}
	else
	{
		static_cast<FHttpRequest*>(Last)->Next = Request;
	}
	Last = Request;

	return FIoHttpRequest(Request);
}

/**
 * Reports that the IAS requests in a dequeued list are being sent, as one HTTP request identified by the first
 * request's sequence number. Only the chunk id and range are known here, so listeners match them to the IAS backend's
 * Issued events.
 */
#if UE_IAX_DEBUG_EVENTS_ENABLED
static void BroadcastStreamingRequestsSending(const FHttpRequest* Requests)
{
	if (!HasOnDemandDebugStreamingRequestListeners())
	{
		return;
	}

	for (const FHttpRequest* It = Requests; It != nullptr; It = It->Next)
	{
		const FIoChunkId& ChunkId = It->Options.GetMetadata().GetChunkId();
		const FIoHttpRange& Range = It->Options.GetRange();
		if (It->GetHttpRequestType() != EHttpRequestType::Streaming || !ChunkId.IsValid() || !Range.IsValid())
		{
			continue;
		}

		// SeqNo comes from a plain counter, so a rare duplicate only merges two downloads' lanes in the debug display.
		FOnDemandDebugStreamingRequestParams Event;
		Event.ChunkId		= ChunkId;
		Event.HttpRequestId	= Requests->SeqNo;
		Event.HttpRangeMin	= Range.GetMin();
		Event.HttpRangeMax	= Range.GetMax();
		Event.Status		= EOnDemandDebugStreamingStatus::SendingHttp;
		BroadcastOnDemandDebugStreamingRequest(Event);
	}
}
#endif // UE_IAX_DEBUG_EVENTS_ENABLED

void FHttpDispatcher::IssueRequest(IIoHttpRequestHandle& Handle)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::IssueRequest);

	bool bWakeUp				= false;
	FHttpRequest* NextRequest	= static_cast<FHttpRequest*>(&Handle);

	// Resolve the prioritizer once for the whole chain - empty TSharedPtr is
	// the common case (no prioritization plugin loaded) and we want it cheap.
	// We deliberately snapshot here rather than re-fetching per request: the
	// TSharedPtr keeps the prioritizer alive across the loop, and any
	// SetPrioritizer(nullptr) that lands mid-chain takes effect on the NEXT
	// IssueRequest, not this one - which is the right granularity since all
	// requests in a chain are part of the same dispatch decision.
	TSharedPtr<IIoDispatcherPrioritizer> Prioritizer = FHttpIoDispatcher::GetPrioritizer();
	TSharedPtr<IIoHttpLocalChunkSource> LocalSource;
	if (UE::HttpIoDispatcher::Private::HasLocalChunkSource())
	{
		LocalSource = UE::HttpIoDispatcher::Private::GetLocalChunkSource();
	}

	while (NextRequest != nullptr)
	{
		FHttpRequest* Request	= NextRequest;
		NextRequest				= Request->Next;
		Request->Next			= nullptr;

		// The dispatcher holds a reference to the request until completed
		Request->AddRef();
		Request->Flags.Add(EHttpRequestFlags::Issued);

		// Apply rule-driven initial priority before the request enters the queue.
		// Generic HTTP requests have no ChunkId and aren't prioritizable; for
		// chunk requests the ChunkId is set in metadata by the producer
		// alongside ChunkHash (see existing trace path that dereferences
		// GetChunkId() on the same precondition).
		if (Prioritizer && !Request->ChunkHash.IsZero())
		{
			const FIoChunkId& ChunkId = Request->Options.GetMetadata().GetChunkId();
			Request->Options.SetPriority(
				Prioritizer->GetPriority(ChunkId, Request->Options.GetPriority()));
		}

		if (TryReadFromLocalSource(LocalSource, Request))
		{
			continue;
		}

		if (TryReadFromCache(Request) == false)
		{
			HttpQueue.Enqueue(Request);
			bWakeUp = true;
		}
	}

	if (bWakeUp)
	{
		WakeUp->Trigger();
	}
}

void FHttpDispatcher::CancelRequest(FIoHttpRequest Handle)
{
	FHttpRequest* Request = static_cast<FHttpRequest*>(Handle.GetHandle());
	if (Request == nullptr)
	{
		return;
	}

	const EHttpRequestFlags CurrentFlags = Request->Flags.Get();
	if (EnumHasAnyFlags(CurrentFlags, EHttpRequestFlags::CancelRequested | EHttpRequestFlags::Completing | EHttpRequestFlags::Completed))
	{
		return;
	}
	Request->Flags.Add(EHttpRequestFlags::CancelRequested);

	//UE_LOGF(LogHttpIoDispatcher, Verbose, "Cancelling request, SeqNo=%u", Request->SeqNo);

	if (EnumHasAnyFlags(CurrentFlags, EHttpRequestFlags::CacheInflight))
	{
		Cache->Cancel(Request->Buffer);
	}

	if (HttpQueue.Cancel(Request))
	{
		InflightRequestCount.fetch_add(1, std::memory_order_relaxed);
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Request]
		{
			CompleteRequest(*Request, Request->Buffer, 0, false);
		}, UE::Tasks::ETaskPriority::BackgroundLow);
	}

	if (GIaxHttpEnableInflightCancellation)
	{
		TUniqueLock _(CancellationMutex);
		Request->CancellationToken.Reset();
	}
}

void FHttpDispatcher::UpdateRequestPriority(FIoHttpRequest Handle, int32 NewPriority)
{
	FHttpRequest* Request = static_cast<FHttpRequest*>(Handle.GetHandle());
	if (Request == nullptr)
	{
		return;
	}

	UE_LOGF(LogHttpIoDispatcher, Verbose, "Updating request priority, SeqNo=%u, Priority=%d, NewPriority=%d",
		Request->SeqNo, Request->Options.GetPriority(), NewPriority);
	HttpQueue.Reprioritize(Request, NewPriority);
}

FIoStatus FHttpDispatcher::RegisterHostGroup(FOnDemandRegisterHostGroupArgs&& Args)
{
	return FOnDemandHostGroupRegistry::Get().Register(Args);
}

bool FHttpDispatcher::IsHostGroupRegistered(const FName& HostGroup) const
{
	return FOnDemandHostGroupRegistry::Get().IsRegistered(HostGroup);
}

void FHttpDispatcher::AllowBackgroundDownload(FIoHttpRequest Handle)
{
	if (FHttpRequest* Request = static_cast<FHttpRequest*>(Handle.GetHandle()))
	{
		Request->Flags.Add(EHttpRequestFlags::AllowBackgroundDownload);
	}
}

FIoStatus FHttpDispatcher::CacheResponse(const FIoHttpResponse& Response)
{
	if (Response.IsCached())
	{
		return EIoErrorCode::Ok;
	}

	// If the cache is disabled we consider the caching to be a success, otherwise the calling code will
	// have to special case this.
	if (!GHttpCacheEnabled || !Cache.IsValid())
	{
		return EIoErrorCode::Ok;
	}

	if (Response.GetErrorCode() != EIoErrorCode::Ok || Response.GetCacheKey().IsZero() || Response.GetBody().GetSize() == 0)
	{
		return EIoErrorCode::InvalidParameter;
	}

	FIoBuffer Copy(Response.GetBody());
	return Cache->Put(Response.GetCacheKey(), Copy);
}

void FHttpDispatcher::PerformInitialConnectionCheck()
{
	if (!GIaxHttpForceInitialConnectionCheck)
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::Tick);
	bool bFirstAttempt = false;
	if (FIoStatus CertStatus = LoadDefaultHttpCertificates(bFirstAttempt); !CertStatus.IsOk())
	{
		UE_LOGF(LogHttpIoDispatcher, Error, "Failed to load certificates, reason '%ls'", *CertStatus.ToString());
	}

	for (;;)
	{
		int32 NumReconnected = 0;
		const bool bHasHostGroups = FOnDemandHostGroupRegistry::Get().ResolveInitialConnection(
			[this](TConstArrayView<FAnsiString> Urls, FAnsiStringView TestPath, FOnDemandHostGroupConnectionError& OutError)
			{
				return TestHostGroupConnection(Urls, TestPath, OutError);
			},
			bStopRequested,
			NumReconnected);

		if (FOnDemandIoBackendStats* Stats = FOnDemandIoBackendStats::Get())
		{
			for (int32 Index = 0; Index < NumReconnected; ++Index)
			{
				Stats->OnHttpConnected();
			}
		}

		if (bHasHostGroups)
		{
			break;
		}

		if (bStopRequested.load(std::memory_order_relaxed))
		{
			break;
		}

		WakeUp->Wait(GIasHttpHealthCheckWaitTime);
	}
}

void FHttpDispatcher::UpdateThreadPriorityIfNeeded()
{
	// TODO - We should wake up the thread when 'ias.onDemandBackendThreadPriority' is updated
	int32 ThreadPriorityIndex = FMath::Clamp(GOnDemandBackendThreadPriorityIndex, 0, (int32)UE_ARRAY_COUNT(GThreadPriorities) - 1);
	EThreadPriority DesiredThreadPriority = (EThreadPriority)GThreadPriorities[ThreadPriorityIndex];
	if (DesiredThreadPriority != ThreadPriority)
	{
		UE_LOGFMT(LogHttpIoDispatcher, Log, "Updated IoService.Http thread priority to '{ThreadPriority}'", LexToString(DesiredThreadPriority));

		FPlatformProcess::SetThreadPriority(DesiredThreadPriority);
		ThreadPriority = DesiredThreadPriority;
	}
}

TUniquePtr<FMultiEndpointHttpClient> FHttpDispatcher::CreateHttpClient()
{
	// Make sure that 'ias.HttpConnectionCount' is within a range that the client will accept
	const int32 MaxNumberOfConnections = FMath::Clamp(GIasHttpConnectionCount, 1, (int32)MAX_uint16);
	UE_CLOGF(MaxNumberOfConnections != GIasHttpConnectionCount, LogHttpIoDispatcher, Error, "ias.HttpConnectionCount (%d) outside of valid range 1-%d", GIasHttpConnectionCount, MAX_uint16);

	return FMultiEndpointHttpClient::Create(FMultiEndpointHttpClientConfig
		{
			.MaxConnectionCount = MaxNumberOfConnections,
			.ReceiveBufferSize = GIasHttpRecvBufKiB >= 0 ? GIasHttpRecvBufKiB << 10 : -1,
			.SendBufferSize = GIasHttpSendBufKiB >= 0 ? GIasHttpSendBufKiB << 10 : -1,
			.MaxRetryCount = GIasHttpRetryCount,
			.TimeoutMs = GIasHttpFailTimeOutMs,
			.Redirects = EHttpRedirects::Follow,
			.bAllowChunkedTransfer = true
		});
}

void FHttpDispatcher::RecreateHttpClientIfNeeded()
{
	if (bRecreateHttpClient.exchange(false))
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::RecreateHttpClientIfNeeded);

		TUniquePtr<FMultiEndpointHttpClient> NewHttpClient = CreateHttpClient();
		if (NewHttpClient.IsValid())
		{
			TUniquePtr<FMultiEndpointHttpClient> OldHttpClient;
			{
				TUniqueLock _(HttpClientMutex);
				OldHttpClient = MoveTemp(HttpClient);
				HttpClient = MoveTemp(NewHttpClient);
			}

			OldHttpClient.Reset();
			UE_LOGFMT(LogIas, Display, "FHttpDispatcher: Successfully created a new http client for use");
		}
		else
		{
			UE_LOGFMT(LogIas, Warning, "FHttpDispatcher: Failed to create a new http client, the existing client will continue to be used");
		}
	}
}

FIoStatus FHttpDispatcher::EvictFromCache(const FIoHttpResponse& Response)
{
	// If the cache is disabled we consider the eviction to be a success, otherwise the calling code will
	// have to special case this.
	if (!GHttpCacheEnabled || !Cache.IsValid())
	{
		return EIoErrorCode::Ok;
	}

	if (Response.GetErrorCode() != EIoErrorCode::Ok || Response.GetCacheKey().IsZero())
	{
		return EIoErrorCode::InvalidParameter;
	}

	return Cache->Evict(Response.GetCacheKey());
}

#if UE_IAS_CACHE_LAYOUT_DEBUG
bool FHttpDispatcher::GetCacheDebugLayout(FOnDemandStreamingCacheLayout& OutLayout, int32 NumRegions) const
{
	if (!Cache.IsValid())
	{
		OutLayout = FOnDemandStreamingCacheLayout();
		return false;
	}

	Cache->GetDebugLayout(OutLayout, NumRegions);
	return true;
}
#endif // UE_IAS_CACHE_LAYOUT_DEBUG

bool FHttpDispatcher::TryReadFromCache(FHttpRequest* Request)
{
	// NOTE: Conditional headers such as 'If-None-Match' or 'If-Modified-Since'
	// control whether a locally cached response is still valid. When any of these
	// headers are present and there's a valid cached response, the payload is stored
	// in the request and we enqueue an HTTP request by returning false.
	// If the headers are present but the response is missing from the local cache,
	// we conditionally strip them to prevent a 304 response.

	if (!GHttpCacheEnabled || !Cache.IsValid())
	{
		TryStripConditionalHeaders(*Request);
		Request->CacheStatus = EIoErrorCode::NotFound;
		return false;
	}

	if (EnumHasAnyFlags(Request->Options.GetFlags(), EIoHttpFlags::ReadCache) == false)
	{
		TryStripConditionalHeaders(*Request);
		Request->CacheStatus = EIoErrorCode::NotFound;
		return false;
	}

	Request->Flags.Add(EHttpRequestFlags::CacheInflight);
	const EIoErrorCode CacheStatus = Cache->Get(Request->Options.GetCacheKey(), Request->Buffer);
	if (CacheStatus == EIoErrorCode::Ok)
	{
		Request->CacheStatus = EIoErrorCode::Ok;
		if (HasConditionalHeaders(*Request))
		{
			return false;
		}

		InflightRequestCount.fetch_add(1, std::memory_order_relaxed);

		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Request]
		{
			CompleteRequest(*Request, Request->Buffer, 200, true);
		}, UE::Tasks::ETaskPriority::BackgroundLow);

		return true;
	}

	if (CacheStatus == EIoErrorCode::FileNotOpen)
	{
		InflightRequestCount.fetch_add(1, std::memory_order_relaxed);
		UE::Tasks::FTaskEvent OnReadyEvent(TEXT("HttpCacheReadComplete"));

		Launch(UE_SOURCE_LOCATION, [this, Request]
		{
			if (Request->CacheStatus == EIoErrorCode::Ok && !HasConditionalHeaders(*Request))
			{
				CompleteRequest(*Request, Request->Buffer, 200, true);
			}
			else if ((Request->CacheStatus == EIoErrorCode::Cancelled) || Request->Flags.HasAny(EHttpRequestFlags::CancelRequested) || bStopRequested.load(std::memory_order_relaxed))
			{
				CompleteRequest(*Request, Request->Buffer, 0, false);
			}
			else
			{
				if (Request->CacheStatus == EIoErrorCode::ReadError)
				{
					FOnDemandIoBackendStats::Get()->OnCacheError();
				}

				if (Request->CacheStatus != EIoErrorCode::Ok)
				{
					TryStripConditionalHeaders(*Request);
				}

				ensure(InflightRequestCount.fetch_sub(1, std::memory_order_relaxed) > 0);
				HttpQueue.Enqueue(Request);
				WakeUp->Trigger();
			}
		}, OnReadyEvent, UE::Tasks::ETaskPriority::BackgroundLow);

		Cache->Materialize(Request->Options.GetCacheKey(), Request->Buffer, Request->CacheStatus, MoveTemp(OnReadyEvent));

		return true;
	}

	TryStripConditionalHeaders(*Request);
	return false;
}

bool FHttpDispatcher::TryReadFromLocalSource(const TSharedPtr<IIoHttpLocalChunkSource>& LocalSource, FHttpRequest* Request)
{
	const FIoHttpRange& Range = Request->Options.GetRange();
	if (!LocalSource.IsValid() || Request->ChunkHash.IsZero() || !Range.IsValid() || Range.GetSize() == 0
		|| !LocalSource->Contains(Request->ChunkHash, Range))
	{
		return false;
	}

	Request->Flags.Remove(EHttpRequestFlags::HttpQueued);
	InflightRequestCount.fetch_add(1, std::memory_order_relaxed);

	UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Request, LocalSource]
	{
		const FIoHttpRange& RequestRange = Request->Options.GetRange();
		const bool bCancelled = Request->Flags.HasAny(EHttpRequestFlags::CancelRequested);
		FIoBuffer Data = bCancelled ? FIoBuffer() : LocalSource->Read(Request->ChunkHash, RequestRange);

		if (bCancelled || Data.GetSize() == RequestRange.GetSize())
		{
			if (!bCancelled)
			{
				FOnDemandIoBackendStats::Get()->OnHttpLocalSourceRead(Request->GetHttpRequestType(), Data.GetSize());
				UE::HttpIoDispatcher::Private::UnregisterLocalChunkSourceIfEmpty(*LocalSource);
			}
			CompleteRequest(*Request, TArray<FAnsiString>(), FResponseBody(MoveTemp(Data), RequestRange.ToOffsetAndLength()), 200, false);
			return;
		}

		UE_LOGF(LogHttpIoDispatcher, Warning, "Local chunk source returned %llu of %u bytes, downloading instead, ChunkHash=%ls",
			Data.GetSize(), RequestRange.GetSize(), *LexToString(Request->ChunkHash));
		UE::HttpIoDispatcher::Private::UnregisterLocalChunkSourceIfEmpty(*LocalSource);
		ensure(InflightRequestCount.fetch_sub(1, std::memory_order_relaxed) > 0);
		HttpQueue.Enqueue(Request);
		WakeUp->Trigger();
	}, UE::Tasks::ETaskPriority::BackgroundLow);

	return true;
}

void FHttpDispatcher::RequeueSuspendedRequests(FHttpRequest* RequestChain)
{
	FHttpRequest* CancelledHead = nullptr;
	FHttpRequest* CancelledTail = nullptr;
	int32 RequeuedCount = 0;

	while (RequestChain != nullptr)
	{
		FHttpRequest* Request	= RequestChain;
		RequestChain			= Request->Next;
		Request->Next			= nullptr;
		Request->Flags.Remove(EHttpRequestFlags::SuspendAborted | EHttpRequestFlags::InflightAtSuspend);

		if (HttpQueue.Requeue(Request))
		{
			++RequeuedCount;
			continue;
		}

		if (CancelledTail != nullptr)
		{
			CancelledTail->Next = Request;
		}
		else
		{
			CancelledHead = Request;
		}
		CancelledTail = Request;
	}

	UE_LOGF(LogHttpIoDispatcher, Log, "Requeued %d request(s) of an unfinished batch", RequeuedCount);

	if (RequeuedCount > 0)
	{
		// The HTTP client can be idle now, and the suspension may have ended already
		WakeUp->Trigger();
	}

	if (CancelledHead != nullptr)
	{
		// Takes over the inflight count of the failed batch
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, CancelledHead]
		{
			CompleteRequest(*CancelledHead, FIoBuffer(), 0, false);
		}, UE::Tasks::ETaskPriority::BackgroundLow);
	}
	else
	{
		ensure(InflightRequestCount.fetch_sub(1, std::memory_order_relaxed) > 0);
	}
}

uint32 FHttpDispatcher::Suspend(FIoHttpBackgroundDownloads& OutDownloads)
{
	uint32 SuspensionId = 0;
	int32 SuspensionCount = 0;
	int32 CancelledCount = 0;
	int32 InflightCount = 0;
	{
		TUniqueLock SuspensionLock(SuspensionMutex);

		SuspensionId = ++NextSuspensionId;
		if (SuspensionId == 0)
		{
			SuspensionId = ++NextSuspensionId;
		}
		ActiveSuspensions.Add(SuspensionId);
		SuspensionCount = ActiveSuspensions.Num();

		if (SuspensionCount == 1)
		{
			// Every batch taken from the queue before the suspension is in InflightBatches
			TUniqueLock InflightLock(InflightBatchesMutex);
			HttpQueue.Suspend();
			InflightCount = InflightBatches.Num();

			TUniqueLock CancellationLock(CancellationMutex);
			for (FHttpRequest* Batch : InflightBatches)
			{
				Batch->Flags.Add(EHttpRequestFlags::InflightAtSuspend);

				// A download in flight rarely survives in the background and starts over afterwards, so it waits for the background downloader as well
				if (!GIaxHttpEnableInflightCancellation || !AllowsBackgroundDownload(*Batch) || Batch->Flags.HasAny(EHttpRequestFlags::SuspendAborted))
				{
					continue;
				}

				for (FHttpRequest* It = Batch; It != nullptr; It = It->Next)
				{
					It->Flags.Add(EHttpRequestFlags::SuspendAborted);
					It->CancellationToken.Reset();
				}
				++CancelledCount;
			}
		}
	}

	GetBackgroundDownloads(OutDownloads);

	UE_LOGF(LogHttpIoDispatcher, Log, "Suspended HTTP requests, SuspensionId=%u, Suspensions=%d, cancelled %d of %d download(s) in flight, %d request(s) may be downloaded in the background",
		SuspensionId, SuspensionCount, CancelledCount, InflightCount, OutDownloads.Requests.Num());

	return SuspensionId;
}

void FHttpDispatcher::Resume(uint32 SuspensionId)
{
	TUniqueLock SuspensionLock(SuspensionMutex);

	if (ActiveSuspensions.RemoveSingleSwap(SuspensionId, EAllowShrinking::No) == 0)
	{
		UE_LOGF(LogHttpIoDispatcher, Warning, "Resuming an unknown HTTP suspension, SuspensionId=%u", SuspensionId);
		return;
	}

	if (!ActiveSuspensions.IsEmpty())
	{
		UE_LOGF(LogHttpIoDispatcher, Log, "Resumed HTTP suspension, SuspensionId=%u, %d suspension(s) left", SuspensionId, ActiveSuspensions.Num());
		return;
	}

	TArray<FHttpRequest*> Released;
	HttpQueue.Resume(Released);

	TSharedPtr<IIoHttpLocalChunkSource> LocalSource;
	if (UE::HttpIoDispatcher::Private::HasLocalChunkSource())
	{
		LocalSource = UE::HttpIoDispatcher::Private::GetLocalChunkSource();
	}

	// Queued under SuspensionMutex, so a new suspension lists every released request
	int32 LocalCount = 0;
	for (FHttpRequest* Request : Released)
	{
		if (TryReadFromLocalSource(LocalSource, Request))
		{
			++LocalCount;
		}
		else
		{
			HttpQueue.Enqueue(Request);
		}
	}

	UE_LOGF(LogHttpIoDispatcher, Log, "Resumed HTTP requests, SuspensionId=%u, released %d request(s), %d served from the local chunk source, %d queued for download",
		SuspensionId, Released.Num(), LocalCount, Released.Num() - LocalCount);

	WakeUp->Trigger();
}

void FHttpDispatcher::GetBackgroundDownloads(FIoHttpBackgroundDownloads& OutDownloads)
{
	struct FSuspendedRequest
	{
		FIoHash			ChunkHash;
		FIoRelativeUrl	RelativeUrl;
		FName			HostGroupName;
		FIoHttpRange	Range;
		int32			Priority = 0;
	};

	TArray<FSuspendedRequest> Suspended;
	auto AddRequest = [&Suspended](const FHttpRequest& Request)
	{
		const EHttpRequestFlags Flags = Request.Flags.Get();
		if (Request.GetHttpRequestType() != EHttpRequestType::Installed || Request.ChunkHash.IsZero() || !Request.Options.GetRange().IsValid()
			|| !EnumHasAnyFlags(Flags, EHttpRequestFlags::AllowBackgroundDownload) || EnumHasAnyFlags(Flags, EHttpRequestFlags::CancelRequested))
		{
			return;
		}

		Suspended.Add(FSuspendedRequest
		{
			.ChunkHash		= Request.ChunkHash,
			.RelativeUrl	= Request.RelativeUrl,
			.HostGroupName	= Request.HostGroupName,
			.Range			= Request.Options.GetRange(),
			.Priority		= Request.Options.GetPriority()
		});
	};

	{
		// Locked so that no batch cancelled by Suspend is missed while it moves to the suspended requests
		TUniqueLock InflightLock(InflightBatchesMutex);
		if (HttpQueue.IsSuspended())
		{
			for (const FHttpRequest* Batch : InflightBatches)
			{
				if (EnumHasAnyFlags(Batch->Flags.Get(), EHttpRequestFlags::SuspendAborted))
				{
					for (const FHttpRequest* It = Batch; It != nullptr; It = It->Next)
					{
						AddRequest(*It);
					}
				}
			}
		}
		HttpQueue.ForEachSuspendedRequest(AddRequest);
	}

	// Strings are built outside the locks, once per remote file and once per host
	TMap<FIoHash, int32> FileIndices;
	TMap<FName, int32> HostSetIndices;
	TAnsiStringBuilder<256> RelativeUrl;
	OutDownloads.Requests.Reserve(OutDownloads.Requests.Num() + Suspended.Num());

	for (const FSuspendedRequest& Request : Suspended)
	{
		int32 FileIndex = INDEX_NONE;
		if (const int32* ExistingFileIndex = FileIndices.Find(Request.ChunkHash))
		{
			FileIndex = *ExistingFileIndex;
		}
		else
		{
			int32 HostSetIndex = INDEX_NONE;
			if (const int32* ExistingHostSetIndex = HostSetIndices.Find(Request.HostGroupName))
			{
				HostSetIndex = *ExistingHostSetIndex;
			}
			else
			{
				const FSharedOnDemandHostGroup HostGroup	= FOnDemandHostGroupRegistry::Get().Find(Request.HostGroupName);
				const TConstArrayView<FAnsiString> HostUrls	= HostGroup.IsValid() ? HostGroup->GetUrls() : TConstArrayView<FAnsiString>();
				const int32 PrimaryIndex					= HostGroup.IsValid() ? HostGroup->GetPrimaryIndex() : INDEX_NONE;

				HostSetIndex = OutDownloads.HostSets.Num();
				HostSetIndices.Add(Request.HostGroupName, HostSetIndex);

				TArray<FAnsiString>& HostSet = OutDownloads.HostSets.AddDefaulted_GetRef();
				HostSet.Reserve(HostUrls.Num());
				if (HostUrls.IsValidIndex(PrimaryIndex))
				{
					HostSet.Add(HostUrls[PrimaryIndex]);
				}
				for (int32 HostIndex = 0; HostIndex < HostUrls.Num(); ++HostIndex)
				{
					if (HostIndex != PrimaryIndex)
					{
						HostSet.Add(HostUrls[HostIndex]);
					}
				}
			}

			RelativeUrl.Reset();
			AppendPartitionUrl(RelativeUrl, Request.RelativeUrl, Request.ChunkHash);

			FileIndex = OutDownloads.Files.Num();
			FileIndices.Add(Request.ChunkHash, FileIndex);
			OutDownloads.Files.Add(FIoHttpBackgroundFile
			{
				.ChunkHash		= Request.ChunkHash,
				.HostSetIndex	= HostSetIndex,
				.RelativeUrl	= FAnsiString(RelativeUrl.ToView())
			});
		}

		OutDownloads.Requests.Add(FIoHttpBackgroundRequest
		{
			.FileIndex	= FileIndex,
			.Range		= Request.Range,
			.Priority	= Request.Priority
		});
	}
}

bool FHttpDispatcher::ProcessHttpRequests()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::ProcessHttpRequests);

	RecreateHttpClientIfNeeded();

	const uint64 MaxInflightBytes = GIaxHttpMaxInflightKiB > 0 ? uint64(GIaxHttpMaxInflightKiB) << 10 : 0;
	FlowController.SetMaxInflight(CalculateRequestQueueLengthMax(), MaxInflightBytes);

	FHttpRequest* NextHttpRequest = DequeueHttpRequests();
	if (NextHttpRequest == nullptr)
	{
		return false;
	}

	TAnsiStringBuilder<128> Url;

	while (NextHttpRequest)
	{
		while (NextHttpRequest)
		{
			FHttpRequest* HttpRequest	= NextHttpRequest;
			NextHttpRequest				= nullptr;

			ensure(!HttpRequest->Flags.HasAny(EHttpRequestFlags::HttpQueued | EHttpRequestFlags::CacheInflight));
			FSharedOnDemandHostGroup HostGroup = FOnDemandHostGroupRegistry::Get().Find(HttpRequest->HostGroupName);
			const bool bHostGroupConnected = HostGroup.IsValid() && HostGroup->IsConnected();
			if (!bHostGroupConnected || ShouldSimulateError(HttpRequest->GetHttpRequestType()))
			{
				// If the hostgroup is disconnected then we are canceling the request as we cannot process it. If the hostgroup is connected
				// then we are simulating an error.
				const bool bWasCanceled = !bHostGroupConnected;
				FOnDemandIoBackendStats::Get()->OnHttpStarted(HttpRequest->GetHttpRequestType());
				FOnDemandIoBackendStats::Get()->OnHttpCompleted(HttpRequest->GetHttpRequestType(), 0, 0, 0, 0, 0, bWasCanceled);
				{
					TUniqueLock InflightLock(InflightBatchesMutex);
					InflightBatches.RemoveSingleSwap(HttpRequest, EAllowShrinking::No);
				}
				CompleteRequest(*HttpRequest, HttpRequest->Buffer, 0, false);

				check(NextHttpRequest == nullptr);
				NextHttpRequest = DequeueHttpRequests();
				continue;
			}

			Url.Reset();

			TArray<FAnsiString> Headers;
			TArray<FIoOffsetAndLength> Ranges;

			const bool bGenericHttpRequest = HttpRequest->ChunkHash.IsZero();
			if (bGenericHttpRequest)
			{
				ensure(HttpRequest->Next == nullptr);
				Url << *HttpRequest->RelativeUrl;
				Headers = MoveTemp(HttpRequest->Headers).ToArray();
			}
			else
			{
				// I/O store chunk request 
				AppendPartitionUrl(Url, HttpRequest->RelativeUrl, HttpRequest->ChunkHash);
				Ranges = GetTotalRange(HttpRequest);
			}

#if UE_ALLOW_ERROR_SIMULATION
			if (RequestErrorSimulator.ShouldSimulateInvalidUrl(HttpRequest->GetHttpRequestType()))
			{
				Url << "-DebugInvalidUrl";
			}
#endif // UE_ALLOW_ERROR_SIMULATION

			FlowController.OnRequestStarted(*HttpRequest);
			EMultiEndpointRequestFlags Flags = EnumHasAnyFlags(HttpRequest->Options.GetFlags(), EIoHttpFlags::ResponseHeaders)
				? EMultiEndpointRequestFlags::ResponseHeaders
				: EMultiEndpointRequestFlags::None;

			// Note that the requests issued here must be completed before this method can return so the capturing of locals is safe.
			TRACE_REQUEST_STARTED(HttpRequest, Url.ToString());
			FMultiEndpointHttpClient::FHttpTicketId TicketId = HttpClient->Get(HostGroup, Url, MoveTemp(Ranges), MoveTemp(Headers), Flags,
				[this, HttpRequest, HostGroup]
				(FMultiEndpointHttpClientResponse&& HttpResponse) mutable
				{
					TRACE_REQUEST_COMPLETED(HttpRequest, HttpResponse, *HostGroup);

					{
						TUniqueLock InflightLock(InflightBatchesMutex);
						InflightBatches.RemoveSingleSwap(HttpRequest, EAllowShrinking::No);

						// Failures of a batch in flight when suspended are usually the network going away, not the hosts
						const EHttpRequestFlags Flags	= HttpRequest->Flags.Get();
						const bool bSuspendAborted		= EnumHasAnyFlags(Flags, EHttpRequestFlags::SuspendAborted);
						const bool bInflightAtSuspend	= EnumHasAnyFlags(Flags, EHttpRequestFlags::InflightAtSuspend);
						// A response cancelled after its headers arrived keeps their status code but has a partial body
						const bool bCompleteBody		= HttpResponse.IsOk() && !HttpResponse.IsCanceled();
						const bool bRequeue				= !bCompleteBody && (bSuspendAborted || (bInflightAtSuspend && !HttpResponse.IsCanceled()));
						FlowController.OnRequestCompleted(*HttpRequest, HttpResponse, bRequeue);
						CompleteCancellationToken(HttpRequest);

						if (bRequeue)
						{
							RequeueSuspendedRequests(HttpRequest);
							return;
						}
					}

					UpdateHostGroup(*HostGroup, HttpResponse);

					UE::Tasks::Launch(
						UE_SOURCE_LOCATION,
						[this, HttpRequest, HttpResponse = MoveTemp(HttpResponse)]() mutable
						{
							CompleteHttpRequest(*HttpRequest, MoveTemp(HttpResponse));
						}, UE::Tasks::ETaskPriority::BackgroundLow);
				});

			ApplyCancellationToken(HttpRequest, TicketId);

			if (FlowController.IsSaturated())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::TickHttpSaturated);

				while (FlowController.IsSaturated()) //-V654
				{
					HttpClient->Tick(MAX_uint32, GetHttpRateLimitKiBPerSecond());
				}
			}

			check(NextHttpRequest == nullptr);
			NextHttpRequest = DequeueHttpRequests();
		} // Inner

		{
			check(NextHttpRequest == nullptr);

			// Keep processing pending connections until all requests are completed or a new one is issued
			TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::TickHttp);
			while (NextHttpRequest == nullptr && HttpClient->Tick(GIasHttpPollTimeoutMs, GetHttpRateLimitKiBPerSecond()))
			{
				NextHttpRequest = DequeueHttpRequests();
			}
		}
	} // Outer

	// All requests from HttpClient should be completed at this point and all callbacks processed!.
	check(FlowController.IsIdle());

	return true;
}

void FHttpDispatcher::CancelRemainingHttpRequests()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::CancelRemainingHttpRequests);

	while (FHttpRequest* Requests = HttpQueue.Dequeue())
	{
		for (FHttpRequest* It = Requests; It != nullptr; It = It->Next)
		{
			It->Flags.Add(EHttpRequestFlags::CancelRequested);
		}

		InflightRequestCount.fetch_add(1, std::memory_order_relaxed);
		FIoBuffer Buffer;
		CompleteRequest(*Requests, Buffer, 0, false);
	}
}

void FHttpDispatcher::WaitOnRemainingHttpRequests()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::WaitOnRemainingHttpRequests);

	const float SleepTimeSeconds = 0.5f;
	const double WaitTimeoutSeconds = GHttpIoDispatcherShutdownTimeoutSeconds;
	const double StartTimeSeconds = FPlatformTime::Seconds();
	int32 Remaining = InflightRequestCount.load(std::memory_order_seq_cst);

	UE_CLOGF(Remaining > 0, LogHttpIoDispatcher, Log, "Waiting on %d request(s) before shutting down...", Remaining);

	while (Remaining > 0)
	{
		if ((FPlatformTime::Seconds() - StartTimeSeconds) > WaitTimeoutSeconds)
		{
			UE_LOGF(LogHttpIoDispatcher, Warning, "Shutting down with %d inflight request(s) after waiting %.2lf second(s)", Remaining, WaitTimeoutSeconds);
			break;
		}

		FPlatformProcess::SleepNoStats(SleepTimeSeconds);
		Remaining = InflightRequestCount.load(std::memory_order_seq_cst);
	}
}

FHttpRequest* FHttpDispatcher::DequeueHttpRequests()
{
	// Return nullptr to break the process loop if we need to re-create the HTTP client or we are shutting down
	if (bRecreateHttpClient.load(std::memory_order_relaxed) || bStopRequested.load(std::memory_order_relaxed))
	{
		return nullptr;
	}

	FHttpRequest* Requests = nullptr;
	{
		// Locked with the dequeue so that Suspend finds every batch taken from the queue before the suspension
		TUniqueLock InflightLock(InflightBatchesMutex);
		Requests = HttpQueue.Dequeue();
		if (Requests != nullptr)
		{
			InflightBatches.Add(Requests);
		}
	}

	if (Requests != nullptr)
	{
		InflightRequestCount.fetch_add(1, std::memory_order_relaxed);
#if UE_IAX_DEBUG_EVENTS_ENABLED
		BroadcastStreamingRequestsSending(Requests);
#endif
		return Requests;
	}

	return nullptr;
}

void FHttpDispatcher::CompleteHttpRequest(FHttpRequest& Request, FMultiEndpointHttpClientResponse&& HttpResponse)
{
	CompleteRequest(Request, MoveTemp(HttpResponse.Headers), HttpResponse.Body, HttpResponse.StatusCode, false);
}

void FHttpDispatcher::CompleteRequest(FHttpRequest& Request, TArray<FAnsiString>&& Headers, const FResponseBody& ResponseBody, const uint32 StatusCode, bool bCached)
{
#if UE_ALLOW_CACHE_POISONING
	if (GIasPoisonCache && bCached)
	{
		FIoBuffer Body = ResponseBody.GetBody();
		for (uint64 Index = 0; Index < Body.GetSize(); Index++)
		{
			Body.GetData()[Index] = 0x4d;
		}
	}
#endif // UE_ALLOW_CACHE_POISONING

	// Capture the chunk identity BEFORE the loop. The loop's ToComplete->Release()
	// can delete the request on the first iteration when it was the dispatcher's
	// last strong ref - accessing &Request after the loop would be use-after-free.
	// We snapshot both the ChunkHash (used to discriminate chunk vs generic HTTP
	// requests - the existing convention everywhere else in this file, e.g.
	// TraceRequestStarted, IssueRequest, FHttpQueue::Enqueue/Reprioritize/Cancel
	// all gate on `ChunkHash.IsZero()`) and the ChunkId (the value the lifecycle
	// hook needs).
	const FIoHash	 BatchChunkHash = Request.ChunkHash;
	const FIoChunkId BatchChunkId   = Request.Options.GetMetadata().GetChunkId();

	FHttpRequest* NextRequest = &Request;

	while (NextRequest != nullptr)
	{
		FHttpRequest* ToComplete	= NextRequest;
		NextRequest					= ToComplete->Next;
		ToComplete->Next			= nullptr;

		ensure(!ToComplete->Flags.HasAny(EHttpRequestFlags::Completing | EHttpRequestFlags::Completed));
		ToComplete->Flags.Add(EHttpRequestFlags::Completing);
		ToComplete->Flags.Remove(EHttpRequestFlags::CacheInflight | EHttpRequestFlags::HttpInflight);

		uint32 ResponseStatusCode			= StatusCode; // The status code may be modified per request, so take a copy.
		EIoHttpResponseFlags ResponseFlags	= bCached ? EIoHttpResponseFlags::Cached : EIoHttpResponseFlags::None;
		EIoErrorCode ResponseStatus			= IsHttpStatusOk(StatusCode) ? EIoErrorCode::Ok : EIoErrorCode::ReadError;
		const FIoHttpRange& Range			= ToComplete->Options.GetRange();
		
		FIoBuffer Body;

		if (ToComplete->Flags.HasAny(EHttpRequestFlags::CancelRequested))
		{
			ResponseStatus		= EIoErrorCode::Cancelled;
			ResponseStatusCode	= 0; // Mark as a none http response related error
		}
		else if (bCached)
		{
			Body = ResponseBody.GetData(FIoOffsetAndLength());
		}
		else if (StatusCode == 304 && ToComplete->CacheStatus == EIoErrorCode::Ok)
		{
			Body			= ToComplete->Buffer;
			ResponseFlags	= EIoHttpResponseFlags::Cached;
		}
		else
		{
			Body = ResponseBody.GetData(Range.ToOffsetAndLength());
		}

		FIoHttpRequestCompleted OnCompleted = MoveTemp(ToComplete->OnCompleted);
		TArray<FAnsiString> HeadersCopy		= Headers; // TODO: Only used for generic HTTP request but still bad 

		OnCompleted(FIoHttpResponse(
			ToComplete->Options.GetCacheKey(),
			FIoHttpHeaders::Create(MoveTemp(HeadersCopy)),
			MoveTemp(Body),
			ResponseStatus,
			ResponseStatusCode,
			ResponseFlags));

		ToComplete->Flags.Add(EHttpRequestFlags::Completed);
		ToComplete->CompletionStatus.store(ResponseStatus, std::memory_order_seq_cst);
		ToComplete->Release();
	}

	// Notify any registered lifecycle subscriber that this chunk's I/O is done.
	// The HTTP backend does not (and should not) know what subscribers do with
	// the signal - today's only subscriber, the IoStorePrioritization plugin,
	// uses it to drop the chunk's metadata from its registry; future subscribers
	// (analytics, debug overlays) plug in the same way. We use the values
	// captured before the loop because Request may have been deleted by the
	// loop's Release() call. Skip generic HTTP requests (ChunkHash.IsZero) -
	// there's no chunk to associate the completion with.
	if (!BatchChunkHash.IsZero())
	{
		UE::IoStore::NotifyChunkCompleted(BatchChunkId);
	}

	ensure(InflightRequestCount.fetch_sub(1, std::memory_order_relaxed) > 0);
}

void FHttpDispatcher::RecomputeRequestPriorities()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FHttpDispatcher::RecomputeRequestPriorities);

	// If an external prioritizer asked us to re-evaluate priorities, walk the
	// queue and apply the new priorities. Cadence is bounded by whatever drives
	// the flag (the IoStorePrioritization plugin's tick is ~10 Hz today), and
	// we do nothing when the flag is clear.
	//
	// GetPrioritizer returns a TSharedPtr by value, so the local handle keeps
	// the prioritizer alive for the duration of RecomputePriorities even if
	// the registering plugin tries to shut down concurrently.
	if (IIoDispatcherPrioritizer::ConsumePriorityUpdateRequest())
	{
		if (TSharedPtr<IIoDispatcherPrioritizer> Prioritizer = FHttpIoDispatcher::GetPrioritizer())
		{
			HttpQueue.RecomputePriorities([&Prioritizer](const FIoChunkId& ChunkId, int32 Current)
				{
					return Prioritizer->GetPriority(ChunkId, Current);
				});
		}
	}
}

int32 FHttpDispatcher::CalculateRequestQueueLengthMax() const
{
	// Keeping the loop loaded with work to do is important to cover round-trip
	// latency and the effect of CDN cache misses. Reducing what is in the queue
	// DOES NOT have any effect on throughput throttling.
	int32 ConnNum = (GIaxHttpVersion == 2) ? 1 : GIasHttpConnectionCount;
	int32 InflightNum = (GIaxHttpVersion == 2) ? GIaxHttpMaxInflight : GIaxHttpOneRequestsPerConnection;

	if (GIaxHttpVersion == 2 && GIaxHttpMaxInflightIdle > 0 && GameState == EGameState::Idle)
	{
		InflightNum = GIaxHttpMaxInflightIdle;
	}
	else if (GIaxHttpVersion == 2 && GIaxHttpMaxInflightGameplay > 0 && GameState == EGameState::Gameplay)
	{
		InflightNum = GIaxHttpMaxInflightGameplay;
	}

	// Add +2 to the count to avoid under saturation
	const int32 Total = FMath::Max((ConnNum * InflightNum) + 2, 1);

	// Make sure that the final total is within the valid range. We must allow at least 1 request and cannot exceed the max limit
	const int32 ClampedTotal = FMath::Clamp(Total, 1, int32(HTTP::FEventLoop::MaxActiveTickets));
	
#if UE_ENABLE_ONSCREEN_STATISTICS
	GHttpRequestQueueLength = ClampedTotal;
#endif // UE_ENABLE_ONSCREEN_STATISTICS

	return ClampedTotal;
}

#if UE_ALLOW_HTTP_PAUSE

void FHttpDispatcher::OnPauseCommand(bool bShouldPause, const TArray<FString>& Args, FOutputDevice& Ar)
{
	if (Args.Num() > 1)
	{
		UE_CVAR_ERROR_LOG(TEXT("Too many args for command, either 0 (all) or 1 (IAD/IAS) expected"));
		return;
	}

	EHttpRequestTypeFilter Filter = EHttpRequestTypeFilter::All;

	if (!Args.IsEmpty())
	{
		if (Args[0] == TEXT("IAD"))
		{
			Filter = EHttpRequestTypeFilter::Installed;
		}
		else if (Args[0] == TEXT("IAS"))
		{
			Filter = EHttpRequestTypeFilter::Streaming;
		}
		else
		{
			UE_CVAR_ERROR_LOG(TEXT("Invalid arg for command, expecting 'IAD' or 'IAS'"));
			return;
		}
	}

	HttpQueue.OnTogglePause(bShouldPause, Filter);

	if (!bShouldPause)
	{
		// Since we are un-pausing we might have moved previously paused requests back to the active queue
		// so we need the thread to start running again.
		WakeUp->Trigger();
	}
}

#endif // UE_ALLOW_HTTP_PAUSE

bool FHttpDispatcher::ShouldSimulateError(EHttpRequestType RequestType)
{
#if UE_ALLOW_ERROR_SIMULATION
	return RequestErrorSimulator.ShouldSimulateError(RequestType);
#else
	return false;
#endif
}

bool FHttpDispatcher::HasConditionalHeaders(FHttpRequest& Request)
{
	return !Request.Headers.Get(ANSITEXTVIEW("if-none-match")).IsEmpty() ||
		!Request.Headers.Get(ANSITEXTVIEW("if-modified-since")).IsEmpty();
}

void FHttpDispatcher::TryStripConditionalHeaders(FHttpRequest& Request)
{
	if (EnumHasAnyFlags(Request.Options.GetFlags(), EIoHttpFlags::StripConditionalHeadersOnCacheMiss))
	{
		Request.Headers.Remove(ANSITEXTVIEW("if-none-match"));
		Request.Headers.Remove(ANSITEXTVIEW("if-modified-since"));
	}
}

void FHttpDispatcher::ApplyCancellationToken(FHttpRequest* RequestChain, FMultiEndpointHttpClient::FHttpTicketId TicketId)
{
	TUniqueLock _(CancellationMutex);

	TSharedPtr<FCancellationToken> Token = MakeShared<FCancellationToken>(*HttpClient.Get(), TicketId);

	while (RequestChain != nullptr)
	{
		// Without a request keeping the token, it cancels the HTTP request when it goes out of scope
		if (!RequestChain->Flags.HasAny(EHttpRequestFlags::CancelRequested | EHttpRequestFlags::SuspendAborted))
		{
			RequestChain->CancellationToken = Token;
		}

		RequestChain = RequestChain->Next;
	}
}

void FHttpDispatcher::CompleteCancellationToken(FHttpRequest* RequestChain)
{
	TUniqueLock _(CancellationMutex);

	while (RequestChain != nullptr)
	{
		if (RequestChain->CancellationToken)
		{
			RequestChain->CancellationToken->OnRequestCompleted();
			// Every request in the chain shares the same token (unless null) so we can early out at this point
			return;
		}

		RequestChain = RequestChain->Next;
	}
}

void FHttpDispatcher::UpdateHostGroup(FOnDemandHostGroup& HostGroup, const FMultiEndpointHttpClientResponse& Response) const
{
	if (Response.IsOk())
	{
		HostGroup.OnSuccessfulResponse();
	}
	else if (!Response.IsCanceled())
	{
		if (HostGroup.OnFailedResponse())
		{
			FOnDemandIoBackendStats::Get()->OnHttpDisconnected(); // A disconnect was triggered
		}
	}
}

} // namespace UE::IoStore::HttpIoDispatcher

///////////////////////////////////////////////////////////////////////////////
TSharedPtr<IOnDemandHttpIoDispatcher> MakeOnDemanHttpIoDispatcher(TUniquePtr<class IIasCache>&& Cache)
{
	return MakeShared<HttpIoDispatcher::FHttpDispatcher>(MoveTemp(Cache));
}

} // UE::IoStore

#undef UE_CVAR_ERROR_LOG

#undef UE_ALLOW_DISABLE_HTTP_LIMITS
#undef UE_ALLOW_HTTP_PAUSE
#undef UE_ALLOW_CACHE_POISONING
#undef UE_ALLOW_ERROR_SIMULATION

#undef TRACE_INIT
#undef TRACE_REQUEST_STARTED
#undef TRACE_REQUEST_COMPLETED
