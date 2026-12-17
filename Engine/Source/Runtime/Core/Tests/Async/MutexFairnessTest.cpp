// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Async/Mutex.h"
#include "Async/RecursiveMutex.h"
#include "Async/WordMutex.h"
#include "Containers/Array.h"
#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformMutex.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Thread.h"
#include "Logging/LogMacros.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CommandLine.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Templates/UnrealTemplate.h"
#include "TestHarness.h"

#include <atomic>

namespace UE
{

static uint32 DoMutexFairnessWork(uint32 Value, int32 Count)
{
	for (int32 Index = 0; Index < Count; ++Index)
	{
		// Xorshift, because the compiler is unable to reduce a loop of these to a constant amount of work.
		Value ^= Value << 13;
		Value ^= Value >> 17;
		Value ^= Value << 5;
	}
	return Value;
}

/** Returns the time taken by one count of work on this machine. */
static double GetMutexFairnessWorkSeconds()
{
	static const double WorkSeconds = []
	{
		constexpr int32 CalibrationCount = 1 << 18;
		constexpr int32 CalibrationIterationCount = 16;

		uint32 Value = uint32(FPlatformTime::Cycles64()) | 1;
		double BestSeconds = MAX_dbl;
		for (int32 Iteration = 0; Iteration < CalibrationIterationCount; ++Iteration)
		{
			const double StartTime = FPlatformTime::Seconds();
			Value = DoMutexFairnessWork(Value, CalibrationCount);
			BestSeconds = FMath::Min(BestSeconds, FPlatformTime::Seconds() - StartTime);
		}
		// Using the value keeps the compiler from removing the work.
		CHECK(Value != 0);
		return FMath::Max(BestSeconds / CalibrationCount, 1e-12);
	}();
	return WorkSeconds;
}

/**
 * Measures how long threads wait for a mutex that every thread locks again as soon as it has unlocked it.
 *
 * A thread that unlocks a mutex that is not fair can lock it again before the thread that it woke has
 * been scheduled, and the longer the mutex is held, the more likely that the woken thread finds it locked
 * and waits again. A thread can fail to lock the mutex for as long as the other threads keep locking it.
 * The lock rate is highest when one thread keeps the mutex, which is why the longest wait and the share
 * of the locks taken by the thread that took the fewest are reported with it.
 *
 * The tests are hidden and need to be run by name, with any parameters given as extra arguments:
 * FoundationTests "Core::Async::MutexFairness::*" --extra-args -MutexFairnessSeconds=10
 */
template <typename LockType>
static void TestMutexFairness(const ANSICHAR* Name)
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		return;
	}

	double Seconds = 1.0;
	FParse::Value(FCommandLine::Get(), TEXT("-MutexFairnessSeconds="), Seconds);

	GLog->Flush();
	TGuardValue NoTime(GPrintLogTimes, ELogTimes::None);
	TGuardValue NoCategory(GPrintLogCategory, false);
	TGuardValue NoVerbosity(GPrintLogVerbosity, false);

	UE_LOGF(LogCore, Display, "%s", Name);
	UE_LOGF(LogCore, Display, "%-8s %8s %12s %10s %10s %12s %10s",
		"HoldUs", "Threads", "LockRate", "MinShare%", "MaxWaitMs", "AvgMaxWaitMs", "LongWaits");

	struct alignas(PLATFORM_CACHE_LINE_SIZE) FThreadState
	{
		uint64 LockCount = 0;
		uint64 MaxWaitCycles = 0;
		uint64 LongWaitCount = 0;
	};

	constexpr double HoldMicroseconds[] = {0.1, 1.0, 10.0, 100.0};
	constexpr int32 ThreadCounts[] = {2, 4, 16};
	constexpr double LongWaitSeconds = 0.001;

	const uint64 LongWaitCycles = uint64(LongWaitSeconds / FPlatformTime::GetSecondsPerCycle64());

	for (const double HoldMicrosecondCount : HoldMicroseconds)
	{
		const int32 HoldWorkCount = FMath::Max(1, FMath::RoundToInt32(HoldMicrosecondCount * 1e-6 / GetMutexFairnessWorkSeconds()));

		for (const int32 ThreadCount : ThreadCounts)
		{
			if (ThreadCount > FPlatformMisc::NumberOfCores())
			{
				continue;
			}

			LockType Mutex;
			uint32 LockedValue = 1;
			std::atomic<bool> bStart = false;
			std::atomic<bool> bStop = false;
			TArray<FThreadState> States;
			States.SetNum(ThreadCount);

			TArray<FThread> Threads;
			Threads.Reserve(ThreadCount);
			for (FThreadState& State : States)
			{
				Threads.Emplace(TEXT("MutexFairness"), [&Mutex, &LockedValue, &bStart, &bStop, &State, HoldWorkCount, LongWaitCycles]
				{
					while (!bStart.load(std::memory_order_relaxed))
					{
						FPlatformProcess::Yield();
					}
					while (!bStop.load(std::memory_order_relaxed))
					{
						const uint64 StartCycles = FPlatformTime::Cycles64();
						Mutex.Lock();
						const uint64 WaitCycles = FPlatformTime::Cycles64() - StartCycles;
						LockedValue = DoMutexFairnessWork(LockedValue, HoldWorkCount);
						Mutex.Unlock();

						++State.LockCount;
						State.MaxWaitCycles = FMath::Max(State.MaxWaitCycles, WaitCycles);
						State.LongWaitCount += WaitCycles >= LongWaitCycles ? 1 : 0;
					}
				});
			}

			const double StartTime = FPlatformTime::Seconds();
			bStart.store(true, std::memory_order_relaxed);
			FPlatformProcess::SleepNoStats(float(Seconds));
			bStop.store(true, std::memory_order_relaxed);
			const double Duration = FPlatformTime::Seconds() - StartTime;
			for (FThread& Thread : Threads)
			{
				Thread.Join();
			}

			uint64 LockCount = 0;
			uint64 MinLockCount = MAX_uint64;
			uint64 MaxWaitCycles = 0;
			uint64 TotalMaxWaitCycles = 0;
			uint64 LongWaitCount = 0;
			for (const FThreadState& State : States)
			{
				LockCount += State.LockCount;
				MinLockCount = FMath::Min(MinLockCount, State.LockCount);
				MaxWaitCycles = FMath::Max(MaxWaitCycles, State.MaxWaitCycles);
				TotalMaxWaitCycles += State.MaxWaitCycles;
				LongWaitCount += State.LongWaitCount;
			}

			const double MillisecondsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1'000.0;
			UE_LOGF(LogCore, Display, "%-8.1f %8d %12" INT64_FMT " %10.1f %10.1f %12.1f %10" UINT64_FMT,
				HoldMicrosecondCount, ThreadCount, int64(double(LockCount) / Duration),
				100.0 * double(MinLockCount) * ThreadCount / double(FMath::Max<uint64>(LockCount, 1)),
				double(MaxWaitCycles) * MillisecondsPerCycle,
				double(TotalMaxWaitCycles) * MillisecondsPerCycle / ThreadCount,
				LongWaitCount);
		}
	}

	GLog->Flush();
}

TEST_CASE("Core::Async::MutexFairness::Mutex", "[.][Core][Async][Slow]")
{
	TestMutexFairness<FMutex>("FMutex");
}

TEST_CASE("Core::Async::MutexFairness::RecursiveMutex", "[.][Core][Async][Slow]")
{
	TestMutexFairness<FRecursiveMutex>("FRecursiveMutex");
}

TEST_CASE("Core::Async::MutexFairness::WordMutex", "[.][Core][Async][Slow]")
{
	TestMutexFairness<FWordMutex>("FWordMutex");
}

TEST_CASE("Core::Async::MutexFairness::PlatformRecursiveMutex", "[.][Core][Async][Slow]")
{
	TestMutexFairness<FPlatformRecursiveMutex>("FPlatformRecursiveMutex");
}

} // UE

#endif // WITH_LOW_LEVEL_TESTS
