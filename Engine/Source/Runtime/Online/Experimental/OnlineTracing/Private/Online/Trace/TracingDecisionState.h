// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/PlatformMath.h"
#include "Misc/Optional.h"
#include "Online/Trace/TraceNameRegistry.h"
#include "Online/Trace/TracingSampling.h"
#include "Templates/UniquePtr.h"

#include <atomic>

namespace UE::Online::Trace
{

class FSpanPool;
class FTraceNameRegistry;
class FTraceScope;
struct FTracingProviderConfig;
struct FTracingScopeQuota;

#if UE_ONLINE_TRACING_TEST_SEAMS
/** Defined only by tests; nothing else may define it. */
struct FTracingDecisionStateTestAccess;
/** Defined only by tests; nothing else may define it. */
struct FTracingTokenBucketTestAccess;
#endif

/** A lock-free token bucket (the generic cell rate algorithm) on its own cache line; rate 0 lets none through. */
class alignas(PLATFORM_CACHE_LINE_SIZE) FTracingTokenBucket
{
public:
	/** SecondsPerCycle measures the cycles. */
	FTracingTokenBucket(int32 Rate, double SecondsPerCycle);

	/** False, changing nothing, when the bucket is empty. */
	bool TryTake(uint64 NowCycles);

	/** Only while no other thread takes from it. */
	void Reset()
	{
		NextTokenCycles.store(0, std::memory_order_relaxed);
	}

private:
#if UE_ONLINE_TRACING_TEST_SEAMS
	friend FTracingTokenBucketTestAccess;

	/** Runs once, then clears, before the next compare-exchange; tests only, from the one taking thread. */
	void (*BeforeCompareHookForTest)(void* Context) = nullptr;
	void* BeforeCompareContextForTest = nullptr;
#endif

	/** Cycles between two tokens, and how far ahead of now the next may run: a second's burst less one. */
	uint64 Interval = 0;
	uint64 Tolerance = 0;
	bool bEnabled = false;
	std::atomic<uint64> NextTokenCycles = 0;
};

/** What the provider decides with beyond a span's parent. What starts read shares no cache line with drain writes. */
class FTracingDecisionState
{
public:
	FTracingDecisionState(const FTracingProviderConfig& Config, double SecondsPerCycle);
	~FTracingDecisionState();

	/** In a forked child, before its threads start: fills the buckets the parent's starts drew on. */
	void HandleForkedChild();

	FTracingDecisionState(const FTracingDecisionState&) = delete;
	FTracingDecisionState& operator=(const FTracingDecisionState&) = delete;

	/** Only then does a drain publish flags or a start read them. */
	bool HasQuotas() const
	{
		return bHasQuotas;
	}

	/** Final, so a call on it is direct. */
	const FTraceIdRatioSampler& GetRatioSampler() const
	{
		return RatioSampler;
	}

	/** Only then does a start need its scope's id. */
	bool HasFailureWatch() const
	{
		return !FailureWatchScopes.IsEmpty();
	}

	/** Why a start's quota or the reserve refuses it, if either does. */
	enum class EQuotaRefusal : uint8
	{
		None,
		/** Its scope was at its quota at the last drain. */
		Quota,
		/** Only the reserve was left at the last drain, and its scope is not on the failure watch. */
		Reserve,
	};

	/** Reads relaxed flags; writes only a scope's failure-watch answer, once. */
	EQuotaRefusal GetQuotaRefusal(FScopeNameId ScopeId, const FTraceScope& Scope);

	/** At the end of each drain, under its lock; stores only the flags that changed. Allocates nothing. */
	void PublishQuotaFlags(const FSpanPool& Pool, const FTraceNameRegistry& Registry);

	/** Resolved from the name once per scope id, then one relaxed load; racing first starts store the same answer. */
	bool IsFailureWatchScope(FScopeNameId ScopeId, const FTraceScope& Scope);

	/** For a span recorded unsampled: against the rate, then the limit; bOutRefused when the limit refused. */
	bool RollKept(uint64 Random, uint64 NowCycles, bool& bOutRefused);

	/** The caller counts a refusal. */
	bool TryTakeSampledRoot(uint64 NowCycles);

	/** The caller counts a refusal. */
	bool TryTakeRemoteSampled(uint64 NowCycles);

private:
#if UE_ONLINE_TRACING_TEST_SEAMS
	friend FTracingDecisionStateTestAccess;
#endif

	/** A scope's failure-watch answer, unknown until a start resolves its name. */
	enum class EFailureWatch : uint8
	{
		Unknown,
		No,
		Yes,
	};

	/** Read by starts; indexed by registry id. */
	struct FScopeState
	{
		/** Stored by the drain only when it changes. */
		std::atomic<bool> bOverQuota = false;
		std::atomic<EFailureWatch> FailureWatch = EFailureWatch::Unknown;
	};

	/** Drain only, off the lines starts read. */
	struct FScopeCount
	{
		/** -1 until the drain resolves the name; 0 for none. */
		int32 Quota = -1;
		uint32 NumHeld = 0;
	};

	/** 0 for none. */
	int32 FindQuota(FAnsiStringView ScopeName) const;

	/** Ignoring case. */
	bool MatchesFailureWatch(FAnsiStringView ScopeName) const;

	/** Unset while unknown or for an id beyond the states. */
	TOptional<bool> GetResolvedFailureWatch(FScopeNameId ScopeId) const;

	// Read by the starts that consult them; written only at construction.
	/** A root is kept when its roll's top 63 bits are below this: ErrorKeepRate x 2^63. */
	const uint64 KeepThreshold;
	const FTraceIdRatioSampler RatioSampler;
	/** Made only when quotas, a reserve or a failure watch are set. */
	TUniquePtr<FScopeState[]> ScopeStates;
	int32 NumScopeStates = 0;
	const int32 Reserve;
	const bool bHasQuotas;
	const TArray<FString> FailureWatchScopes;
	// Read by the drain only.
	const TArray<FTracingScopeQuota> ScopeQuotas;
	/** Made only when quotas are configured. */
	TUniquePtr<FScopeCount[]> ScopeCounts;

	// Each bucket is a cache line of its own.
	FTracingTokenBucket SampledRoots;
	FTracingTokenBucket RemoteSampledSpans;
	FTracingTokenBucket KeptRoots;

	/** Stored by the drain only when it changes. */
	alignas(PLATFORM_CACHE_LINE_SIZE) std::atomic<bool> bReserveOnly = false;
};

} // UE::Online::Trace
