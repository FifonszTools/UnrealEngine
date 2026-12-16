// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DiskCacheGovernor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IO/IoStoreOnDemand.h"
#include "Misc/ScopeExit.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Statistics.h"
#include "Modules/ModuleManager.h"
#include "PlatformWriteMonitorModule.h"

float GIasCacheSuspendTimeoutFactor = 0.0f;
static FAutoConsoleVariableRef CVar_IasCacheSuspendTimeoutFactor(
	TEXT("ias.CacheSuspendTimeoutFactor"),
	GIasCacheSuspendTimeoutFactor,
	TEXT("Factor between 0 - 1 for adjusting the streaming cache suspend timeout"));

namespace UE::IoStore
{
////////////////////////////////////////////////////////////////////////////////
// IDiskCacheGovernor implementation that paces writes by honoring the live
// FPlatformWriteInfo budget reported by IPlatformWriteMonitorModule each frame.
//
// Manages both IAS (streaming cache) and IAD (install cache) write bandwidth.
class FPlatformWriteMonitorGovernor : public IDiskCacheGovernor
{
public:
	FPlatformWriteMonitorGovernor();
	~FPlatformWriteMonitorGovernor();
	UE_NONCOPYABLE(FPlatformWriteMonitorGovernor);

	void	ConfigureStreamingCache(const FConfig& InConfig) override;
	int32	TryBeginWriteToStreamingCache(uint32 InDemandPercent, uint32 InMinAllowanceBytes, uint32 InMaxAllowanceBytes) override;
	int32	EndWriteToStreamingCache(uint32 InUnusedAllowance, uint32 InPostFlushDemand, uint32 InFlushJournalBytes = 0) override;
	void	OnInstallCacheFlushed(uint64 InByteCount, uint32 InOpCount) override {}
	int32	TryBeginWriteToInstallCache(uint32 InDemandPercent, uint32 InMinAllowanceBytes, uint32 InMaxAllowanceBytes) override;
	int32	EndWriteToInstallCache(uint32 InUnusedAllowance, uint32 InPostFlushDemand, uint32 FlushJournalBytes = 0) override;

private:
	IPlatformWriteMonitorModule::EWriteUrgency ToUrgency(uint32 DemandPercent) const;

	static const uint32 IasOpsPerFlush = 3; // WriteFile .jrn + CreateFile .jrn reopen + CreateFile .bin reopen

	IPlatformWriteMonitorModule::FSubscriberHandle IasHandle = IPlatformWriteMonitorModule::InvalidSubscriberHandle;
	IPlatformWriteMonitorModule::FSubscriberHandle IadHandle = IPlatformWriteMonitorModule::InvalidSubscriberHandle;
	uint32					    IasOpCount = 0;
	uint32					    IasMaxWritesBeforeFlush = 1;
	uint32						IasLastAllowedBytes = 0;
	uint32						IadLastAllowedBytes = 0;
	int32						IasIdleWaitCycles = 0;

	FDemand	Demand;
};

////////////////////////////////////////////////////////////////////////////////
TUniquePtr<IDiskCacheGovernor> IDiskCacheGovernor::MakeDiskCacheGovernor()
{
	bool bUsePlatformWriteMonitor = false;
	GConfig->GetBool(TEXT("OnDemandInstall"), TEXT("PlatformWriteGov.Enabled"), bUsePlatformWriteMonitor, GEngineIni);

#if !UE_BUILD_SHIPPING
	// force the platform governor on when using the mock platform write monitor
	if (!bUsePlatformWriteMonitor)
	{
		int32 Unused = 0;
		bUsePlatformWriteMonitor = FParse::Param(FCommandLine::Get(), TEXT("MockWriteMonitor")) || FParse::Value(FCommandLine::Get(), TEXT("MockWriteMonitor="), Unused);
	}
#endif

	if (bUsePlatformWriteMonitor)
	{
		IPlatformWriteMonitorModule* PlatformWriteMonitor = FModuleManager::LoadModulePtr<IPlatformWriteMonitorModule>("PlatformWriteMonitor");
		if (PlatformWriteMonitor != nullptr && PlatformWriteMonitor->GetProvider() != nullptr)
		{
			return MakeUnique<FPlatformWriteMonitorGovernor>();
		}
	}

	return MakeUnique<FDiskCacheGovernor>();
}

////////////////////////////////////////////////////////////////////////////////
FDiskCacheGovernor::FDiskCacheGovernor()
{
	FConfig Cfg;
	ConfigureStreamingCache(Cfg);
}

////////////////////////////////////////////////////////////////////////////////
void FDiskCacheGovernor::ConfigureStreamingCache(const IDiskCacheGovernor::FConfig& Config)
{
	Configure(StreamingCacheState, Config);
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::TryBeginWriteToStreamingCache(uint32 DemandPercent, uint32 /*MinAllowanceBytes*/, uint32 /*MaxAllowanceBytes*/)
{
	return TryBeginWrite(StreamingCacheState, DemandPercent);
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::EndWriteToStreamingCache(uint32 UnusedAllowance, uint32 /*PostFlushDemand*/, uint32 /*FlushJournalBytes*/)
{
	return EndWrite(StreamingCacheState, UnusedAllowance);
}

////////////////////////////////////////////////////////////////////////////////
void FDiskCacheGovernor::Configure(FDiskCacheGovernor::FCacheState& CacheState, const IDiskCacheGovernor::FConfig& Config)
{
	const int64 CycleFreq		= int64(1.0 / FPlatformTime::GetSecondsPerCycle64());
	const FAllowance& Allowance	= Config.Allowance;

	// Hotfixable values; anything the pacing math cannot honor is rejected and the previous limits are kept.
	if (Allowance.Ops == 0 || Allowance.Seconds == 0)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Ignoring streaming cache write limits, OpsPerPeriod=%u and Period=%us must be non-zero", Allowance.Ops, Allowance.Seconds);
		return;
	}

	uint32 OpAllowance	= 0;
	int64 OpInterval	= 0;
	uint32 MaxOpCount	= 0;
	if (Config.CommitBufferSize == 0)
	{
		OpAllowance	= Allowance.Bytes / Allowance.Ops;
		OpInterval	= (CycleFreq * Allowance.Seconds) / Allowance.Ops;
		MaxOpCount	= 4;
	}
	// A small commit buffer will make us op bound
	else if (uint64(Config.CommitBufferSize) * Allowance.Ops < Allowance.Bytes)
	{
		OpAllowance	= Config.CommitBufferSize;
		OpInterval	= (Allowance.Seconds * CycleFreq * 3) / Allowance.Ops;
		MaxOpCount	= 1;
	}
	// Allowance bound; the period's ops must also cover the journal commits.
	else
	{
		const int32 BlockCount		= FMath::Max<int32>(1, Allowance.Bytes / Config.CommitBufferSize);
		const uint32 CommitOpCost	= uint32(BlockCount) * 3;
		const uint32 OpBudget		= Allowance.Ops > CommitOpCost ? Allowance.Ops - CommitOpCost : 0;
		MaxOpCount = OpBudget / uint32(BlockCount);
		if (MaxOpCount < 2)
		{
			UE_LOGF(LogIoStoreOnDemand, Warning, "Ignoring streaming cache write limits, OpsPerPeriod=%u cannot cover %u commit ops for BytesPerPeriod=%u", Allowance.Ops, CommitOpCost, Allowance.Bytes);
			return;
		}
		OpAllowance	= Config.CommitBufferSize / MaxOpCount;
		OpInterval	= (Allowance.Seconds * CycleFreq) / (BlockCount * (MaxOpCount - 1));
	}

	// TryBeginWrite() returns the allowance (up to MaxOpCount * OpAllowance with runoff) and the wait (OpInterval/4)
	// through a signed int32; zero either way is a stall.
	const int64 MaxWaitCycles = OpInterval >> 2;
	if (MaxWaitCycles <= 0 || MaxWaitCycles >= MAX_int32 || OpAllowance == 0 || uint64(OpAllowance) * MaxOpCount > MAX_int32)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "Ignoring streaming cache write limits, BytesPerPeriod=%u, OpsPerPeriod=%u, Period=%us give an unusable BytesPerOp=%u or OpInterval=%lld cycles", Allowance.Bytes, Allowance.Ops, Allowance.Seconds, OpAllowance, OpInterval);
		return;
	}

	CacheState.Demand		= Config.Demand;
	CacheState.OpAllowance	= OpAllowance;
	CacheState.OpInterval	= OpInterval;
	CacheState.MaxOpCount	= MaxOpCount;
	CacheState.RunOff		= 0;
	CacheState.CyclesPerByte.store(double(OpInterval) / double(OpAllowance), std::memory_order_relaxed);

	UE_LOGF(LogIoStoreOnDemand, Log, "Streaming cache write limits, BytesPerPeriod=%u, OpsPerPeriod=%u, Period=%us, Factor=%.2f, BytesPerOp=%u, OpInterval=%ums, MaxOps=%u",
		Allowance.Bytes, Allowance.Ops, Allowance.Seconds, GIasCacheSuspendTimeoutFactor,
		OpAllowance, uint32(FPlatformTime::ToMilliseconds64(OpInterval)), MaxOpCount);
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::TryBeginWrite(FDiskCacheGovernor::FCacheState& CacheState, uint32 DemandPercent, int64 Cycles)
{
	int64 Interval = CacheState.OpInterval;
	Interval >>= int32(DemandPercent >= CacheState.Demand.Boost);
	Interval >>= int32(DemandPercent >= CacheState.Demand.SuperBoost);
	Interval <<= int32(DemandPercent <= CacheState.Demand.Threshold);

	const int64 Delta = Cycles - CacheState.PrevCycles;
	bool bNotYet = (Delta < Interval);

	// Calculate how much time we are into the shortest poll interval
	int64 Remainder = Delta;
	Interval = GetMaxWaitCycles(CacheState);
	for (; Remainder > Interval; Remainder -= Interval);

	if (bNotYet)
	{
		// We haven't hit the current interval length but might be drawn in if
		// demand increases. So we return a wait that takes us to that.
		return int32(Remainder - Interval);
	}

	// PrevCycles is adjusted so we do not lose any left over time
	CacheState.PrevCycles = Cycles - Remainder;
	CacheState.OpCount++;

	return CacheState.OpAllowance + CacheState.RunOff;
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::TryBeginWrite(FDiskCacheGovernor::FCacheState& CacheState, uint32 DemandPercent)
{
	// A return of >=0 is the allowance of bytes that can be read. Otherwise the
	// value is number of cycles to wait until allowance may be ready.

	if (CacheState.State == FCacheState::EState::Rolling)
	{
		const int64 Cycles = FPlatformTime::Cycles64();
		return TryBeginWrite(CacheState, DemandPercent, Cycles);
	}

	// Check if the cache has been suspended
	if (int64 CyclesSuspended = CacheState.CyclesSuspended.load(std::memory_order_relaxed); CyclesSuspended > 0)
	{
		const int64 Cycles		= FPlatformTime::Cycles64();
		const int64 Delta		= Cycles - CacheState.PrevCycles;
		const int64 Remainder	= CyclesSuspended - Delta;
		const int64 Consumed	= Remainder >= 0 ? Delta : CyclesSuspended;
		CacheState.PrevCycles	= Cycles;

		check(Consumed >= 0);
		CacheState.CyclesSuspended.fetch_sub(Consumed);
		FOnDemandIoBackendStats::Get()->OnCacheSuspended(
			FPlatformTime::ToSeconds64(CacheState.CyclesSuspended.load(std::memory_order_relaxed)));

		if (Remainder > 0)
		{
			return 0 - FMath::Min(int32(Remainder), GetMaxWaitCycles(CacheState));
		}
	}

	// Wait until the demand gets above this threshold
	if (DemandPercent < CacheState.Demand.Threshold)
	{
		return 0 - GetMaxWaitCycles(CacheState);
	}

	CacheState.State		= FCacheState::EState::Rolling;
	CacheState.PrevCycles	= FPlatformTime::Cycles64();
	CacheState.OpCount		= 1;
	CacheState.RunOff		= 0;

	return CacheState.OpAllowance;
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::EndWrite(FDiskCacheGovernor::FCacheState& CacheState, uint32 UnusedAllowance)
{
	CacheState.RunOff = UnusedAllowance;

	// Suspend writing if we have exceeded the max op count or if the install cache has been flushed to disk
	if (CacheState.OpCount >= CacheState.MaxOpCount || CacheState.CyclesSuspended.load(std::memory_order_relaxed) > 0)
	{
		CacheState.State = FCacheState::EState::Waiting;
		return 0 - GetMaxWaitCycles(CacheState);
	}

	return GetMaxWaitCycles(CacheState);
}

////////////////////////////////////////////////////////////////////////////////
int32 FDiskCacheGovernor::GetMaxWaitCycles(FDiskCacheGovernor::FCacheState& CacheState)
{
	// ">> 2" so we check at four times the speed in case of a S.U.P.E.R BOOST
	return int32(CacheState.OpInterval >> 2);
}

////////////////////////////////////////////////////////////////////////////////
void FDiskCacheGovernor::OnInstallCacheFlushed(uint64 ByteCount, uint32 OpCount_Unused)
{
	const double Factor = FMath::Max(0.0, FMath::Min(1.0, double(GIasCacheSuspendTimeoutFactor)));
	const double CyclesPerByte = StreamingCacheState.CyclesPerByte.load(std::memory_order_relaxed);
	if (ByteCount == 0 || Factor <= 0.0 || CyclesPerByte <= 0.0)
	{
		return;
	}

	// Suspend the streaming cache by computing the number of cycles to wait before the next write
	if (int64 Cycles = int64(double(ByteCount) * CyclesPerByte * Factor); Cycles > 0)
	{
		StreamingCacheState.CyclesSuspended.fetch_add(Cycles);
	}
}

////////////////////////////////////////////////////////////////////////////////
FPlatformWriteMonitorGovernor::FPlatformWriteMonitorGovernor()
{
	IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();

	bool bUsePlatformWriteIas = true;
	GConfig->GetBool(TEXT("OnDemandInstall"), TEXT("PlatformWriteGov.Ias.Enabled"), bUsePlatformWriteIas, GEngineIni);

	bool bUsePlatformWriteIad = true;
	GConfig->GetBool(TEXT("OnDemandInstall"), TEXT("PlatformWriteGov.Iad.Enabled"), bUsePlatformWriteIad, GEngineIni);

	float IasIdlePollSeconds = 0.5f;
	GConfig->GetFloat(TEXT("OnDemandInstall"), TEXT("PlatformWriteGov.Ias.IdlePollSeconds"), IasIdlePollSeconds, GEngineIni);
	IasIdlePollSeconds = FMath::Max(IasIdlePollSeconds, 0.01f); // 0 is interpreted as 'retry immediately' which causes a busy loop

	const int64 IasIdlePollCycles = int64(FPlatformTime::SecondsToCycles64(IasIdlePollSeconds));
	IasIdleWaitCycles = int32(FMath::Min(IasIdlePollCycles, int64(MAX_int32 - 1))); // MAX_int32 is interpreted as 'wait forever'

	// reads the optional per-subscriber PlatformWriteGov.<SubscriberName>.Fixed* ini overrides into Config
	auto ReadSubscriberConfig = [](const TCHAR* SubscriberName, IPlatformWriteMonitorModule::FSubscriberConfig& Config)
	{
		float FixedWriteRateMiBPerMin = 0.0f;
		if (GConfig->GetFloat(TEXT("OnDemandInstall"), *FString::Printf(TEXT("PlatformWriteGov.%s.FixedWriteRateMiBPerMin"), SubscriberName), FixedWriteRateMiBPerMin, GEngineIni) && FixedWriteRateMiBPerMin > 0.0f)
		{
			Config.FixedWriteBytesPerSec = uint64(double(FixedWriteRateMiBPerMin) * 1024.0 * 1024.0 / 60.0);
		}

		int32 FixedOpsRatePerMin = 0;
		if (GConfig->GetInt(TEXT("OnDemandInstall"), *FString::Printf(TEXT("PlatformWriteGov.%s.FixedOpsRatePerMin"), SubscriberName), FixedOpsRatePerMin, GEngineIni) && FixedOpsRatePerMin > 0)
		{
			Config.FixedOpsPerMin = uint32(FixedOpsRatePerMin);
		}
	};

	if (bUsePlatformWriteIas)
	{
		IPlatformWriteMonitorModule::FSubscriberConfig IasConfig;
		ReadSubscriberConfig(TEXT("Ias"), IasConfig);
		IasHandle = WriteMonitor.RegisterWriteSubscriber(TEXT("IAS"), IasConfig);
	}

	if (bUsePlatformWriteIad)
	{
		IPlatformWriteMonitorModule::FSubscriberConfig IadConfig;
		ReadSubscriberConfig(TEXT("Iad"), IadConfig);
		IadHandle = WriteMonitor.RegisterWriteSubscriber(TEXT("IAD"), IadConfig);
	}
}

////////////////////////////////////////////////////////////////////////////////
FPlatformWriteMonitorGovernor::~FPlatformWriteMonitorGovernor()
{
	if (IPlatformWriteMonitorModule::IsAvailable())
	{
		IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();
		if (IasHandle != IPlatformWriteMonitorModule::InvalidSubscriberHandle)
		{
			WriteMonitor.UnregisterWriteSubscriber(IasHandle);
		}
		if (IadHandle != IPlatformWriteMonitorModule::InvalidSubscriberHandle)
		{
			WriteMonitor.UnregisterWriteSubscriber(IadHandle);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////
void FPlatformWriteMonitorGovernor::ConfigureStreamingCache(const FConfig& InConfig)
{
	Demand = InConfig.Demand;
	IasMaxWritesBeforeFlush = FMath::Max(1u, InConfig.Allowance.Ops / IasOpsPerFlush);

	UE_LOGF(LogIoStoreOnDemand, Log, "Ias streaming cache write limits driven by PlatformWriteMonitor, MaxWritesBeforeFlush=%u", IasMaxWritesBeforeFlush);
}


////////////////////////////////////////////////////////////////////////////////
int32 FPlatformWriteMonitorGovernor::TryBeginWriteToStreamingCache(uint32 InDemandPercent, uint32 InMinAllowanceBytes, uint32 InMaxAllowanceBytes)
{
	// nothing to write, also when unthrottled: returning 0 here would spin the service thread
	if (InMaxAllowanceBytes == 0)
	{
		return -IasIdleWaitCycles;
	}

	// unthrottled if requested
	if (IasHandle == IPlatformWriteMonitorModule::InvalidSubscriberHandle)
	{
		return MAX_int32;
	}

	IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();
	WriteMonitor.UpdateDemand(IasHandle, ToUrgency(InDemandPercent));

	const IPlatformWriteMonitorModule::FWritePermission Permission = WriteMonitor.TryBeginWrite(IasHandle, InMinAllowanceBytes, InMaxAllowanceBytes);

	if (Permission.AllowedBytes > 0)
	{
		IasLastAllowedBytes = Permission.AllowedBytes;
		return int32(Permission.AllowedBytes);
	}

	// a refusal with no deferral (for example an unregistered handle) must still wait
	if (Permission.DeferMs == 0)
	{
		return -IasIdleWaitCycles;
	}

	const int64 DeferredCycles = int64(FPlatformTime::SecondsToCycles64(double(Permission.DeferMs) / 1000.0));
	return -int32(FMath::Min(DeferredCycles, int64(MAX_int32 - 1))); // must not return MAX_int32 because IAS cache code special-cases it as 'wait forever'
}

////////////////////////////////////////////////////////////////////////////////
int32 FPlatformWriteMonitorGovernor::EndWriteToStreamingCache(uint32 InUnusedAllowance, uint32 InPostFlushDemand, uint32 InFlushJournalBytes)
{
	// unthrottled if requested
	if (IasHandle == IPlatformWriteMonitorModule::InvalidSubscriberHandle)
	{
		return 0;
	}

	IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();
	WriteMonitor.UpdateDemand(IasHandle, ToUrgency(InPostFlushDemand));
	
	const bool bDoFlush      = (++IasOpCount >= IasMaxWritesBeforeFlush);
	const uint32 ActualBytes = IasLastAllowedBytes - InUnusedAllowance;

	uint32 FlushJournalBytes = 0;
	if (bDoFlush)
	{
		FlushJournalBytes = InFlushJournalBytes;
	}

	const uint32 NextDelayMs = WriteMonitor.EndWrite(IasHandle, ActualBytes, FlushJournalBytes);

	const int64 WaitCycles = int64(FPlatformTime::SecondsToCycles64(double(NextDelayMs) / 1000.0));
	if (bDoFlush)
	{
		IasOpCount = 0;
		UE_LOGF(LogIoStoreOnDemand, Verbose, "PlatformWriteMonitorGovernor (IAS). requesting cache flush after %u writes", IasMaxWritesBeforeFlush);
		return -int32(FMath::Min(WaitCycles, int64(MAX_int32 - 1))); // must not return MAX_int32 because IAS cache code special-cases it as 'wait forever'
	}
	return int32(FMath::Min(WaitCycles, int64(MAX_int32 - 1))); // must not return MAX_int32 because IAS cache code special-cases it as 'wait forever'
}

////////////////////////////////////////////////////////////////////////////////
int32 FPlatformWriteMonitorGovernor::TryBeginWriteToInstallCache(uint32 InDemandPercent, uint32 InMinAllowanceBytes, uint32 InMaxAllowanceBytes)
{
	// unthrottled if requested
	if (IadHandle == IPlatformWriteMonitorModule::InvalidSubscriberHandle)
	{
		return MAX_int32;
	}

	// early out if there's nothing to write
	if (InMaxAllowanceBytes == 0)
	{
		return 0;
	}

	IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();
	WriteMonitor.UpdateDemand(IadHandle, ToUrgency(InDemandPercent));

	const IPlatformWriteMonitorModule::FWritePermission Permission = WriteMonitor.TryBeginWrite(IadHandle, InMinAllowanceBytes, InMaxAllowanceBytes);

	if (Permission.AllowedBytes > 0)
	{
		IadLastAllowedBytes = Permission.AllowedBytes;
		return int32(Permission.AllowedBytes);
	}

	const int64 DeferredCycles = int64(FPlatformTime::SecondsToCycles64(double(Permission.DeferMs) / 1000.0));
	return -int32(FMath::Min(DeferredCycles, int64(MAX_int32)));
}

////////////////////////////////////////////////////////////////////////////////
int32 FPlatformWriteMonitorGovernor::EndWriteToInstallCache(uint32 InUnusedAllowance, uint32 InPostFlushDemand, uint32 InFlushJournalBytes)
{
	// unthrottled if requested
	if (IadHandle == IPlatformWriteMonitorModule::InvalidSubscriberHandle)
	{
		return 0;
	}

	IPlatformWriteMonitorModule& WriteMonitor = IPlatformWriteMonitorModule::Get();
	WriteMonitor.UpdateDemand(IadHandle, ToUrgency(InPostFlushDemand));
	
	const uint32 ActualBytes = IadLastAllowedBytes - InUnusedAllowance;
	const uint32 NextDelayMs = WriteMonitor.EndWrite(IadHandle, ActualBytes, InFlushJournalBytes);

	return int32(FMath::Min(int64(FPlatformTime::SecondsToCycles64(double(NextDelayMs) / 1000.0)), int64(MAX_int32)));
}

////////////////////////////////////////////////////////////////////////////////
IPlatformWriteMonitorModule::EWriteUrgency FPlatformWriteMonitorGovernor::ToUrgency(uint32 DemandPercent) const
{
	if (DemandPercent >= Demand.SuperBoost) return IPlatformWriteMonitorModule::EWriteUrgency::Burst;
	if (DemandPercent >= Demand.Boost)      return IPlatformWriteMonitorModule::EWriteUrgency::Normal;
	return IPlatformWriteMonitorModule::EWriteUrgency::Idle;
}

} // namespace UE::IoStore
