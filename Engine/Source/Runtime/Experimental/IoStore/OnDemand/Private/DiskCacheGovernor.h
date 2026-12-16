// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"
#include "Templates/UniquePtr.h"
#include <atomic>

namespace UE::IoStore
{

////////////////////////////////////////////////////////////////////////////////
class IDiskCacheGovernor
{
public:
	struct FAllowance
	{
		uint32	Bytes = 16 << 20;
		uint32	Ops = 32;
		uint32	Seconds = 60;
	};

	struct FDemand
	{
		uint8	Threshold = 30;
		uint8	Boost = 60;
		uint8	SuperBoost = 87;
	};

	struct FConfig
	{
		FAllowance	Allowance;
		FDemand		Demand;
		uint32		CommitBufferSize = 0;
	};

	virtual				~IDiskCacheGovernor() = default;
	virtual void		ConfigureStreamingCache(const FConfig& Config) = 0;
	virtual int32		TryBeginWriteToStreamingCache(uint32 DemandPercent, uint32 MinAllowanceBytes = 0, uint32 MaxAllowanceBytes = 0) = 0;
	virtual int32		EndWriteToStreamingCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes = 0) = 0;
	virtual void		OnInstallCacheFlushed(uint64 ByteCount, uint32 OpCount) = 0;
	virtual int32		TryBeginWriteToInstallCache(uint32 DemandPercent, uint32 MinAllowanceBytes = 0, uint32 MaxAllowanceBytes = 0) = 0;
	virtual int32		EndWriteToInstallCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes = 0) = 0;

	static TUniquePtr<IDiskCacheGovernor> MakeDiskCacheGovernor();
};


////////////////////////////////////////////////////////////////////////////////
class FDiskCacheGovernor : public IDiskCacheGovernor
{
public:
			FDiskCacheGovernor();
			UE_NONCOPYABLE(FDiskCacheGovernor);

	void	ConfigureStreamingCache(const FConfig& Config) override;
	int32	TryBeginWriteToStreamingCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override;
	int32	EndWriteToStreamingCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes = 0) override;
	void	OnInstallCacheFlushed(uint64 ByteCount, uint32 OpCount) override;

	int32	TryBeginWriteToInstallCache(uint32 DemandPercent, uint32 MinAllowanceBytes, uint32 MaxAllowanceBytes) override { return MAX_int32; } // no throttling
	int32	EndWriteToInstallCache(uint32 UnusedAllowance, uint32 PostFlushDemand, uint32 FlushJournalBytes = 0) override { return 0; }

private:
	struct FCacheState;

	static void		Configure(FCacheState& CacheState, const FConfig& Config);
	static int32	TryBeginWrite(FCacheState& CacheState, uint32 DemandPercent, int64 Cycles);
	static int32	TryBeginWrite(FCacheState& CacheState, uint32 DemandPercent);
	static int32	EndWrite(struct FCacheState& CacheState, uint32 UnusedAllowance);
	static int32	GetMaxWaitCycles(FCacheState& CacheState);

	struct FCacheState
	{
		enum class EState : uint8
		{
			Waiting,
			Rolling,
		};

		int64				OpInterval = 0;
		int64				PrevCycles = 0;
		uint32				RunOff = 0;
		uint32				OpCount = 0;
		uint32				MaxOpCount = 0;
		uint32				OpAllowance = 0;
		std::atomic_int64_t	CyclesSuspended{0};
		std::atomic<double>	CyclesPerByte{0.0}; // OpInterval / OpAllowance as one value, read by OnInstallCacheFlushed() off the service thread
		FDemand				Demand;
		EState				State = EState::Waiting;
	};

	FCacheState StreamingCacheState;
};

} // namespace UE::IoStore
