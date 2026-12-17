// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Algo/Accumulate.h"
#include "Algo/Sort.h"
#include "Async/Fundamental/Scheduler.h"
#include "Async/IntrusiveMutex.h"
#include "Async/Mutex.h"
#include "Async/ParallelFor.h"
#include "Async/RecursiveMutex.h"
#include "Async/SharedMutex.h"
#include "Async/SharedRecursiveMutex.h"
#include "Async/UniqueLock.h"
#include "Async/WordMutex.h"
#include "GenericPlatform/GenericPlatformAffinity.h"
#include "HAL/PlatformAffinity.h"
#include "HAL/PlatformManualResetEvent.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformMutex.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "Tasks/Task.h"
#include "TestHarness.h"

namespace UE
{

/**
 * Returns whether to test on dedicated threads, up to one for each logical processor, in place of workers of the scheduler.
 *
 * The scheduler binds each of its workers to one processor group and does not control which of them run the tasks,
 * which can leave the cores of a processor group idle on a machine that has more than one, and its workers are
 * limited here to one for each core. Dedicated threads alternate between the processor groups at every thread count.
 * Enabled by -LockRateDedicatedThreads in the extra arguments.
 */
static bool UseDedicatedLockRateThreads()
{
	static const bool bUseDedicatedThreads = FParse::Param(FCommandLine::Get(), TEXT("LockRateDedicatedThreads"));
	return bUseDedicatedThreads;
}

template <typename BodyType>
static double TestConcurrency(const int32 TaskCount, BodyType&& Body)
{
	constexpr int32 MaxTaskCount = 256;
	check(TaskCount <= MaxTaskCount);

	LowLevelTasks::FTask Tasks[MaxTaskCount];
	TArray<FThread> Threads;
	std::atomic<int32> StartCount = TaskCount;
	std::atomic<int32> EndCount = TaskCount;

	const auto TaskBody = [&Body, &StartCount, &EndCount](int32 TaskIndex)
	{
		StartCount.fetch_sub(1, std::memory_order_relaxed);
		while (StartCount.load(std::memory_order_relaxed) > 0)
		{
		}
		Invoke(Body, TaskIndex);
		EndCount.fetch_sub(1, std::memory_order_relaxed);
	};

	if (UseDedicatedLockRateThreads())
	{
		const int32 ProcessorGroupCount = FMath::Max<int32>(FPlatformMisc::GetProcessorGroupDesc().NumProcessorGroups, 1);
		Threads.Reserve(TaskCount - 1);
		for (int32 TaskIndex = 1; TaskIndex < TaskCount; ++TaskIndex)
		{
			Threads.Emplace(TEXT("MutexLockRate"), [&TaskBody, TaskIndex] { Invoke(TaskBody, TaskIndex); }, 0, TPri_Normal,
				FThreadAffinity{FPlatformAffinity::GetNoAffinityMask(), uint16(TaskIndex % ProcessorGroupCount)});
		}
	}
	else
	{
		for (int32 TaskIndex = 1; TaskIndex < TaskCount; ++TaskIndex)
		{
			Tasks[TaskIndex].Init(UE_SOURCE_LOCATION, LowLevelTasks::ETaskPriority::Normal, [&TaskBody, TaskIndex]
			{
				Invoke(TaskBody, TaskIndex);
			});
			verify(LowLevelTasks::TryLaunch(Tasks[TaskIndex]));
		}
	}

	while (StartCount.load(std::memory_order_relaxed) > 1)
	{
	}

	const double StartTime = FPlatformTime::Seconds();
	StartCount.fetch_sub(1, std::memory_order_relaxed);
	Invoke(Body, 0);
	while (EndCount.load(std::memory_order_relaxed) > 1)
	{
	}
	const double EndTime = FPlatformTime::Seconds();

	for (FThread& Thread : Threads)
	{
		Thread.Join();
	}

	for (LowLevelTasks::FTask& Task : MakeArrayView(Tasks, TaskCount))
	{
		while (!Task.IsCompleted())
		{
		}
	}

	return EndTime - StartTime;
}

template <typename LockType>
static void TestLockRate(LockType& Mutex, int32 LockTarget, int32 IterationCount)
{
	using namespace UE::Core::Private;

	UE_LOGF(LogCore, Display, "%-8ls %12ls %12ls %12ls", TEXT("Threads"), TEXT("LockRate"), TEXT("Mean"), TEXT("StdDev"));

	static const int32 MinThreadCount = []
	{
		int32 Value = 1;
		FParse::Value(FCommandLine::Get(), TEXT("-MinThreadCount="), Value);
		return Value;
	}();
	static const int32 MaxThreadCount = []
	{
		int32 Value = 1024;
		FParse::Value(FCommandLine::Get(), TEXT("-MaxThreadCount="), Value);
		return Value;
	}();

	struct FIteration
	{
		int64 LockRate = 0;
		int64 LockCount = 0;
		TArray<int64> LockCountByThread;
	};
	TArray<FIteration> Iterations;

	const int32 ThreadLimit = UseDedicatedLockRateThreads()
		? FPlatformMisc::NumberOfCoresIncludingHyperthreads()
		: FMath::Min((int32)LowLevelTasks::FScheduler::Get().GetNumWorkers(), FPlatformMisc::NumberOfCores());
	for (int32 ThreadCount = FPlatformMath::Min(MinThreadCount, ThreadLimit); ThreadCount <= FPlatformMath::Min(MaxThreadCount, ThreadLimit); ++ThreadCount)
	{
		Iterations.Reset(IterationCount);
		for (int32 Iteration = 0; Iteration < IterationCount; ++Iteration)
		{
			TArray<int64> LockCountByThread;
			LockCountByThread.AddZeroed(ThreadCount);
			std::atomic<bool> bStop = false;
			std::atomic<int64> LockCount = 0;
			const double Duration = TestConcurrency(ThreadCount, [&Mutex, &LockCount, &LockCountByThread, LockTarget, &bStop](int32 ThreadIndex)
			{
				int64 ThreadLockCount = 0;
				while (!bStop.load(std::memory_order_relaxed))
				{
					Mutex.Lock();
					Mutex.Unlock();
					if (++ThreadLockCount >= LockTarget && ThreadIndex == 0)
					{
						bStop.store(true, std::memory_order_relaxed);
					}
				}
				LockCount.fetch_add(ThreadLockCount, std::memory_order_relaxed);
				LockCountByThread[ThreadIndex] = ThreadLockCount;
			});
			Iterations.Add({int64(LockCount / Duration), LockCount, MoveTemp(LockCountByThread)});
		}

		Algo::SortBy(Iterations, &FIteration::LockRate);
		const FIteration& Iteration = Iterations.Last();
		const int64 LockRate = Iteration.LockRate;
		const int64 LockCountMean = Iteration.LockCount / ThreadCount;
		const int64 LockCountStdDev =
			int64(FMath::Sqrt(double(Algo::TransformAccumulate(Iteration.LockCountByThread, [LockCountMean](int64 ThreadLockRate)
			{
				return FMath::Square(FMath::Abs(ThreadLockRate - LockCountMean));
			}, int64(0))) / ThreadCount));

		UE_LOGF(LogCore, Display, "%-8d %12" INT64_FMT " %12" INT64_FMT " %12" INT64_FMT, ThreadCount, LockRate, LockCountMean, LockCountStdDev);
	}
}

template <typename LockType>
static void TestLockRate(const ANSICHAR* Name, int32 LockTarget = 24576, int32 IterationCount = 16)
{
	using namespace UE;

	LowLevelTasks::FScheduler::Get().RestartWorkers(0, FPlatformMisc::NumberOfWorkerThreadsToSpawn());
	ON_SCOPE_EXIT { LowLevelTasks::FScheduler::Get().RestartWorkers(); };

	GLog->Flush();
	TGuardValue NoTime(GPrintLogTimes, ELogTimes::None);
	TGuardValue NoCategory(GPrintLogCategory, false);
	TGuardValue NoVerbosity(GPrintLogVerbosity, false);

	FParse::Value(FCommandLine::Get(), TEXT("-LockTarget="), LockTarget);
	FParse::Value(FCommandLine::Get(), TEXT("-Iterations="), IterationCount);

	UE_LOGF(LogCore, Display, "%s", Name);
	TestLockRate(*MakeUnique<LockType>(), LockTarget, IterationCount);

	GLog->Flush();
}

TEST_CASE("Core::Async::MutexLockRate::WordMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FWordMutex>("FWordMutex");
}

TEST_CASE("Core::Async::MutexLockRate::Mutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FMutex>("FMutex");
}

TEST_CASE("Core::Async::MutexLockRate::RecursiveMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FRecursiveMutex>("FRecursiveMutex");
}

TEST_CASE("Core::Async::MutexLockRate::SharedMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FSharedMutex>("FSharedMutex");
}

TEST_CASE("Core::Async::MutexLockRate::SharedRecursiveMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FSharedRecursiveMutex>("FSharedRecursiveMutex");
}

struct FIntrusiveMutexRateTestParams
{
	constexpr static int64 IsLockedFlag = int64(1) << 40;
	constexpr static int64 MayHaveWaitingLockFlag = int64(1) << 50;
};

struct FIntrusiveMutexRateTestType
{
	std::atomic<int64> State = 0;
	void Lock() { TIntrusiveMutex<FIntrusiveMutexRateTestParams>::Lock(State); }
	void Unlock() { TIntrusiveMutex<FIntrusiveMutexRateTestParams>::Unlock(State); }
};

TEST_CASE("Core::Async::MutexLockRate::IntrusiveMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FIntrusiveMutexRateTestType>("TIntrusiveMutex(int64)");
}

TEST_CASE("Core::Async::MutexLockRate::PlatformRecursiveMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FPlatformRecursiveMutex>("FPlatformRecursiveMutex");
}

TEST_CASE("Core::Async::MutexLockRate::PlatformSharedMutex", "[.][Core][Async][Slow]")
{
	TestLockRate<FPlatformSharedMutex>("FPlatformSharedMutex");
}

static uint32 DoLockRateWork(uint32 Value, int32 Count)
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

struct FLockRateWorkCounts
{
	int32 LockedCount = 0;
	int32 UnlockedCount = 0;
};

/**
 * Returns the counts of work that take a fixed amount of time on this machine.
 *
 * Fixing the time and not the count keeps the thread count at which the lock becomes saturated
 * similar between platforms, which allows their tables to be compared.
 */
static FLockRateWorkCounts GetLockRateWorkCounts()
{
	static const FLockRateWorkCounts Counts = []
	{
		constexpr double LockedSeconds = 50e-9;
		constexpr double UnlockedSeconds = 400e-9;
		constexpr int32 CalibrationCount = 1 << 18;
		constexpr int32 CalibrationIterationCount = 16;

		uint32 Value = uint32(FPlatformTime::Cycles64()) | 1;
		double BestSeconds = MAX_dbl;
		for (int32 Iteration = 0; Iteration < CalibrationIterationCount; ++Iteration)
		{
			const double StartTime = FPlatformTime::Seconds();
			Value = DoLockRateWork(Value, CalibrationCount);
			BestSeconds = FMath::Min(BestSeconds, FPlatformTime::Seconds() - StartTime);
		}
		// Using the value keeps the compiler from removing the work.
		CHECK(Value != 0);

		const double WorkSeconds = FMath::Max(BestSeconds / CalibrationCount, 1e-12);
		FLockRateWorkCounts Result;
		Result.LockedCount = FMath::Max(1, FMath::RoundToInt32(LockedSeconds / WorkSeconds));
		Result.UnlockedCount = FMath::Max(1, FMath::RoundToInt32(UnlockedSeconds / WorkSeconds));
		return Result;
	}();
	return Counts;
}

/**
 * Wraps a mutex to do a small amount of work while the lock is held and more work between locks.
 *
 * The lock rate of a mutex on its own rewards a mutex that keeps waiting threads asleep, because that
 * leaves the running threads to lock and unlock without contention. Working between locks keeps each
 * thread away from the mutex for long enough that the lock rate depends on how quickly waiting threads
 * are woken.
 */
template <typename LockType>
struct TWorkingMutex
{
	LockType Mutex;
	const FLockRateWorkCounts WorkCounts = GetLockRateWorkCounts();
	uint32 LockedValue = 1;

	void Lock()
	{
		Mutex.Lock();
		LockedValue = DoLockRateWork(LockedValue, WorkCounts.LockedCount);
	}

	void Unlock()
	{
		Mutex.Unlock();
		static thread_local uint32 UnlockedValue = 1;
		UnlockedValue = DoLockRateWork(UnlockedValue, WorkCounts.UnlockedCount);
	}
};

template <typename LockType>
static void TestLockRateWithWork(const ANSICHAR* Name)
{
	const FLockRateWorkCounts WorkCounts = GetLockRateWorkCounts();
	UE_LOGF(LogCore, Display, "Work: %d locked, %d unlocked", WorkCounts.LockedCount, WorkCounts.UnlockedCount);
	TestLockRate<TWorkingMutex<LockType>>(Name, 4096, 8);
}

TEST_CASE("Core::Async::MutexLockRate::WordMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FWordMutex>("FWordMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::MutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FMutex>("FMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::RecursiveMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FRecursiveMutex>("FRecursiveMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::SharedMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FSharedMutex>("FSharedMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::SharedRecursiveMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FSharedRecursiveMutex>("FSharedRecursiveMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::IntrusiveMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FIntrusiveMutexRateTestType>("TIntrusiveMutex(int64) with work");
}

TEST_CASE("Core::Async::MutexLockRate::PlatformRecursiveMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FPlatformRecursiveMutex>("FPlatformRecursiveMutex with work");
}

TEST_CASE("Core::Async::MutexLockRate::PlatformSharedMutexWithWork", "[.][Core][Async][Slow]")
{
	TestLockRateWithWork<FPlatformSharedMutex>("FPlatformSharedMutex with work");
}

/** Measures how quickly pairs of threads can wake each other, where each thread sleeps until woken by the other. */
TEST_CASE("Core::Async::MutexLockRate::PlatformManualResetEvent", "[.][Core][Async][Slow]")
{
	GLog->Flush();
	TGuardValue NoTime(GPrintLogTimes, ELogTimes::None);
	TGuardValue NoCategory(GPrintLogCategory, false);
	TGuardValue NoVerbosity(GPrintLogVerbosity, false);

	constexpr int32 RoundTripCount = 16384;
	constexpr int32 IterationCount = 8;

	struct FPair
	{
		FPlatformManualResetEvent PingEvent;
		FPlatformManualResetEvent PongEvent;
		bool bStop = false;
		double Duration = 0.0;
	};

	UE_LOGF(LogCore, Display, "FPlatformManualResetEvent");
	UE_LOGF(LogCore, Display, "%-8ls %12ls %12ls", TEXT("Pairs"), TEXT("WakeRate"), TEXT("WakeNs"));

	// Limited to one thread per core because platforms without preemption between threads of equal priority
	// will otherwise have some pairs finish before others have started.
	const int32 MaxPairCount = FMath::Max(1, FPlatformMisc::NumberOfCores() / 2);
	for (int32 PairCount = 1; PairCount <= FMath::Min(MaxPairCount, 8); PairCount *= 2)
	{
		double BestWakeRate = 0.0;
		for (int32 Iteration = 0; Iteration < IterationCount; ++Iteration)
		{
			TArray<TUniquePtr<FPair>> Pairs;
			TArray<FThread> Threads;
			std::atomic<bool> bStart = false;
			for (int32 PairIndex = 0; PairIndex < PairCount; ++PairIndex)
			{
				FPair* Pair = Pairs.Add_GetRef(MakeUnique<FPair>()).Get();
				Threads.Emplace(TEXT("EventPong"), [Pair]
				{
					for (;;)
					{
						Pair->PingEvent.Wait();
						Pair->PingEvent.Reset();
						if (Pair->bStop)
						{
							return;
						}
						Pair->PongEvent.Notify();
					}
				});
				Threads.Emplace(TEXT("EventPing"), [Pair, &bStart]
				{
					while (!bStart.load(std::memory_order_relaxed))
					{
						FPlatformProcess::Yield();
					}
					const double StartTime = FPlatformTime::Seconds();
					for (int32 RoundTrip = 0; RoundTrip < RoundTripCount; ++RoundTrip)
					{
						Pair->PingEvent.Notify();
						Pair->PongEvent.Wait();
						Pair->PongEvent.Reset();
					}
					Pair->Duration = FPlatformTime::Seconds() - StartTime;
					Pair->bStop = true;
					Pair->PingEvent.Notify();
				});
			}
			bStart.store(true, std::memory_order_relaxed);
			for (FThread& Thread : Threads)
			{
				Thread.Join();
			}

			// Every round trip wakes two threads.
			double WakeRate = 0.0;
			for (const TUniquePtr<FPair>& Pair : Pairs)
			{
				WakeRate += 2.0 * RoundTripCount / Pair->Duration;
			}
			BestWakeRate = FMath::Max(BestWakeRate, WakeRate);
		}

		UE_LOGF(LogCore, Display, "%-8d %12" INT64_FMT " %12" INT64_FMT, PairCount, int64(BestWakeRate), int64(PairCount * 1'000'000'000.0 / BestWakeRate));
	}

	GLog->Flush();
}

} // UE

#endif // WITH_LOW_LEVEL_TESTS
