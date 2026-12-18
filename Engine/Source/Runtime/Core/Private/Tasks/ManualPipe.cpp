// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tasks/ManualPipe.h"

#include "Misc/ScopeExit.h"
#include "Tasks/TaskPrivate.h"

namespace UE::Tasks
{
	uint64 FManualPipe::PumpImpl(uint64 MaxTasks, UE::FTimeout Timeout)
	{
		// Single-consumer contract: TryLock fails iff another thread is already inside
		// the pump, or this thread re-entered Pump from inside a task body. checkf fires
		// fatally in dev. In shipping (checkf compiled out) we fall through to Lock() so
		// the pumps serialize instead of corrupting MpscQueue / TaskCount state.
		const bool bAcquiredImmediately = PumpLock.TryLock();
		checkf(bAcquiredImmediately,
			TEXT("FManualPipe '%s': concurrent or recursive Pump detected. FManualPipe is single-consumer."),
			DebugName);
		if (!bAcquiredImmediately)
		{
			PumpLock.Lock();
		}
		ON_SCOPE_EXIT { PumpLock.Unlock(); };

		uint64 Count = 0;
		LowLevelTasks::FSchedulableTask* Task = nullptr;
		// Timeout.IsExpired() short-circuits cheaply for FTimeout::Never() (see Timeout.h),
		// so the no-deadline pump path doesn't pay for FPlatformTime::Cycles64 per iteration.
		while (Count < MaxTasks && !Timeout.IsExpired() && ReadyQueue.Dequeue(Task))
		{
			// Run the task on the calling thread. The function of the low-level task runs the task body and
			// releases the internal scheduler reference, the same as when a worker thread executes it.
			verifyf(Task->TryExecute(), TEXT("A task queued to a manual pipe was cancelled or executed while it was queued"));
			TaskCount.fetch_sub(1, std::memory_order_release);
			++Count;
		}
		return Count;
	}

	uint64 FManualPipe::PumpUntilIdle()
	{
		return PumpImpl(TNumericLimits<uint64>::Max(), UE::FTimeout::Never());
	}

	uint64 FManualPipe::Pump(int32 MaxTasks)
	{
		const uint64 Limit = (MaxTasks < 0) ? TNumericLimits<uint64>::Max() : static_cast<uint64>(MaxTasks);
		return PumpImpl(Limit, UE::FTimeout::Never());
	}

	uint64 FManualPipe::Pump(UE::FTimeout Timeout)
	{
		return PumpImpl(TNumericLimits<uint64>::Max(), Timeout);
	}
}
