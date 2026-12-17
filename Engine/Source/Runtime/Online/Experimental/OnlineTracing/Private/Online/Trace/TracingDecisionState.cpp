// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Online/Trace/TracingDecisionState.h"
#include "Online/Trace/TracingSharedWrites.h"

#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Logging/StructuredLog.h"
#include "Math/UnrealMathUtility.h"
#include "Online/Trace/OnlineTracingLog.h"
#include "Online/Trace/SpanPool.h"
#include "Online/Trace/TraceNameRegistry.h"
#include "Online/Trace/TraceScope.h"
#include "Online/Trace/TracingProvider.h"

#include <atomic>

// FTracingDecisionState: who records, and the scope quotas.
#define UE_ONLINE_TRACE_SAMPLING_LOGFMT(Level, EventName, Fmt, ...) \
	UE_ONLINE_TRACE_LOGFMT_IMPL(Level, "Sampling", EventName, Fmt, ##__VA_ARGS__)

namespace UE::Online::Trace
{

FTracingTokenBucket::FTracingTokenBucket(const int32 Rate, const double SecondsPerCycle)
{
	if (Rate > 0 && SecondsPerCycle > 0.0)
	{
		// Rounded up, so a coarse counter never lets a cap through faster than its rate.
		Interval = FMath::Max<uint64>(1, static_cast<uint64>(FMath::CeilToDouble(1.0 / (SecondsPerCycle * Rate))));
		Tolerance = Interval * static_cast<uint64>(Rate - 1);
		bEnabled = true;
	}
}

bool FTracingTokenBucket::TryTake(const uint64 NowCycles)
{
	if (!bEnabled)
	{
		return false;
	}
	// Relaxed: the word orders nothing else, and a lost race only retries.
	uint64 Next = NextTokenCycles.load(std::memory_order_relaxed);
	for (;;)
	{
		// A stale or retried time never moves the stored one back, so a bucket at its cap admits nothing past its rate.
		const uint64 Due = FMath::Max(Next, NowCycles);
		if (Due - NowCycles > Tolerance)
		{
			return false;
		}
		UE_ONLINE_TRACING_NOTE_SHARED_WRITE(TokenBucket);
#if UE_ONLINE_TRACING_TEST_SEAMS
		if (BeforeCompareHookForTest)
		{
			// Cleared first, so the hook may take from this bucket itself.
			void (*const Hook)(void*) = BeforeCompareHookForTest;
			BeforeCompareHookForTest = nullptr;
			Hook(BeforeCompareContextForTest);
		}
#endif
		if (NextTokenCycles.compare_exchange_weak(Next, Due + Interval, std::memory_order_relaxed, std::memory_order_relaxed))
		{
			return true;
		}
	}
}

FTracingDecisionState::FTracingDecisionState(const FTracingProviderConfig& Config, const double SecondsPerCycle)
	// Exact at both ends: rate 1 keeps every roll, rate 0 none.
	: KeepThreshold(Config.Boot.ErrorKeepRate >= 1.0f ? uint64(1) << 63 : Config.Boot.ErrorKeepRate > 0.0f ? static_cast<uint64>(static_cast<double>(Config.Boot.ErrorKeepRate) * 9223372036854775808.0) : 0)
	, RatioSampler(Config.Boot.SampleRate)
	, Reserve(FMath::Max(Config.FailureWatchReserve, 0))
	, bHasQuotas(!Config.ScopeQuotas.IsEmpty() || Config.FailureWatchReserve > 0)
	, FailureWatchScopes(Config.FailureWatchScopes)
	, ScopeQuotas(Config.ScopeQuotas)
	, SampledRoots(Config.Boot.MaxSampledRootsPerSecond, SecondsPerCycle)
	, RemoteSampledSpans(Config.Boot.MaxRemoteSampledSpansPerSecond, SecondsPerCycle)
	, KeptRoots(Config.Boot.MaxKeptRootsPerSecond, SecondsPerCycle)
{
	if ((bHasQuotas || !FailureWatchScopes.IsEmpty()) && Config.Registry)
	{
		// Made once, so neither a start nor a drain allocates.
		NumScopeStates = Config.Registry->GetMaxEntries(ETraceNamePartition::ScopeName) + 1;
		ScopeStates = MakeUnique<FScopeState[]>(NumScopeStates);
		if (!ScopeQuotas.IsEmpty())
		{
			ScopeCounts = MakeUnique<FScopeCount[]>(NumScopeStates);
		}
	}
	if (!ScopeQuotas.IsEmpty() && Config.Registry)
	{
		// Before any span starts: a scope with no id would count under no id, whose quota is none, and never be over
		// quota.
		int32 NumRefused = 0;
		for (const FTracingScopeQuota& Quota : ScopeQuotas)
		{
			// It sets no quota, so its name would only take an id a scope with a quota may need.
			if (Quota.MaxLiveSpans <= 0)
			{
				continue;
			}
			const auto Name = StringCast<ANSICHAR>(*Quota.Scope, Quota.Scope.Len());
			NumRefused += Config.Registry->RegisterScopeName(FAnsiStringView(Name.Get(), Name.Length())).IsValid() ? 0 : 1;
		}
		if (NumRefused > 0)
		{
			// The registry's own Warning for the full partition is the one this raises.
			UE_ONLINE_TRACE_SAMPLING_LOGFMT(Log, "quota_scope_names_refused", "NumQuotas=[{num_quotas}], NumRefused=[{num_refused}]",
				ScopeQuotas.Num(), NumRefused);
		}
	}
}

FTracingDecisionState::~FTracingDecisionState() = default;

void FTracingDecisionState::HandleForkedChild()
{
	SampledRoots.Reset();
	RemoteSampledSpans.Reset();
	KeptRoots.Reset();
}

int32 FTracingDecisionState::FindQuota(const FAnsiStringView ScopeName) const
{
	// Every scope without an id resolves to the empty name, and no scope is named empty.
	if (ScopeName.IsEmpty())
	{
		return 0;
	}
	const FTracingScopeQuota* const Found = ScopeQuotas.FindByPredicate([ScopeName](const FTracingScopeQuota& Quota)
	{
		return ScopeName.Equals(FStringView(Quota.Scope), ESearchCase::IgnoreCase);
	});
	return Found ? FMath::Max(Found->MaxLiveSpans, 0) : 0;
}

bool FTracingDecisionState::MatchesFailureWatch(const FAnsiStringView ScopeName) const
{
	return FailureWatchScopes.ContainsByPredicate([ScopeName](const FString& Watched)
	{
		return ScopeName.Equals(FStringView(Watched), ESearchCase::IgnoreCase);
	});
}

TOptional<bool> FTracingDecisionState::GetResolvedFailureWatch(const FScopeNameId ScopeId) const
{
	const int32 Index = ScopeId.GetValue();
	if (!ScopeStates || Index >= NumScopeStates)
	{
		return {};
	}
	const EFailureWatch Known = ScopeStates[Index].FailureWatch.load(std::memory_order_relaxed);
	if (Known == EFailureWatch::Unknown)
	{
		return {};
	}
	return Known == EFailureWatch::Yes;
}

FTracingDecisionState::EQuotaRefusal FTracingDecisionState::GetQuotaRefusal(const FScopeNameId ScopeId, const FTraceScope& Scope)
{
	if (ScopeCounts && ScopeId.GetValue() < NumScopeStates && ScopeStates[ScopeId.GetValue()].bOverQuota.load(std::memory_order_relaxed))
	{
		return EQuotaRefusal::Quota;
	}
	return bReserveOnly.load(std::memory_order_relaxed) && !IsFailureWatchScope(ScopeId, Scope) ? EQuotaRefusal::Reserve : EQuotaRefusal::None;
}

void FTracingDecisionState::PublishQuotaFlags(const FSpanPool& Pool, const FTraceNameRegistry& Registry)
{
	if (!bHasQuotas)
	{
		return;
	}
	if (ScopeCounts)
	{
		for (int32 Index = 0; Index < NumScopeStates; ++Index)
		{
			ScopeCounts[Index].NumHeld = 0;
		}
	}
	// The identity is published as Building under the record lock.
	const uint32 NumFree = Pool.VisitHeldSlots([this, &Registry](const FScopeNameId Scope)
	{
		const int32 Index = Scope.GetValue();
		if (!ScopeCounts || Index >= NumScopeStates)
		{
			return;
		}
		FScopeCount& Count = ScopeCounts[Index];
		if (Count.Quota < 0)
		{
			Count.Quota = FindQuota(Registry.Resolve(Scope));
		}
		++Count.NumHeld;
	});
	// Relaxed: starts read them as advice, a drain late. Stored only on change, so an idle drain writes no line starts
	// read.
	if (ScopeCounts)
	{
		for (int32 Index = 0; Index < NumScopeStates; ++Index)
		{
			const FScopeCount& Count = ScopeCounts[Index];
			const bool bOver = Count.Quota > 0 && Count.NumHeld >= static_cast<uint32>(Count.Quota);
			if (ScopeStates[Index].bOverQuota.load(std::memory_order_relaxed) != bOver)
			{
				ScopeStates[Index].bOverQuota.store(bOver, std::memory_order_relaxed);
			}
		}
	}
	const bool bReserveNow = Reserve > 0 && NumFree <= static_cast<uint32>(Reserve);
	if (bReserveOnly.load(std::memory_order_relaxed) != bReserveNow)
	{
		bReserveOnly.store(bReserveNow, std::memory_order_relaxed);
	}
}

bool FTracingDecisionState::IsFailureWatchScope(const FScopeNameId ScopeId, const FTraceScope& Scope)
{
	if (FailureWatchScopes.IsEmpty())
	{
		return false;
	}
	const int32 Index = ScopeId.GetValue();
	if (!ScopeStates || !ScopeId.IsValid() || Index >= NumScopeStates)
	{
		// No id, as when its partition is full: resolved by name each time.
		return MatchesFailureWatch(Scope.GetName());
	}
	std::atomic<EFailureWatch>& State = ScopeStates[Index].FailureWatch;
	EFailureWatch Known = State.load(std::memory_order_relaxed);
	if (Known == EFailureWatch::Unknown)
	{
		Known = MatchesFailureWatch(Scope.GetName()) ? EFailureWatch::Yes : EFailureWatch::No;
		State.store(Known, std::memory_order_relaxed);
	}
	return Known == EFailureWatch::Yes;
}

bool FTracingDecisionState::RollKept(const uint64 Random, const uint64 NowCycles, bool& bOutRefused)
{
	bOutRefused = false;
	if ((Random >> 1) >= KeepThreshold)
	{
		return false;
	}
	bOutRefused = !KeptRoots.TryTake(NowCycles);
	return !bOutRefused;
}

bool FTracingDecisionState::TryTakeSampledRoot(const uint64 NowCycles)
{
	return SampledRoots.TryTake(NowCycles);
}

bool FTracingDecisionState::TryTakeRemoteSampled(const uint64 NowCycles)
{
	return RemoteSampledSpans.TryTake(NowCycles);
}

} // UE::Online::Trace

#undef UE_ONLINE_TRACE_SAMPLING_LOGFMT
