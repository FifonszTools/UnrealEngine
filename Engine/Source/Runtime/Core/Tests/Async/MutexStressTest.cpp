// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Async/LockTags.h"
#include "Async/Mutex.h"
#include "Async/RecursiveMutex.h"
#include "Async/RecursiveWordMutex.h"
#include "Async/SharedLock.h"
#include "Async/SharedMutex.h"
#include "Async/SharedRecursiveMutex.h"
#include "Async/UniqueLock.h"
#include "Async/WordMutex.h"
#include "Containers/Array.h"
#include "CoreGlobals.h"
#include "GenericPlatform/GenericPlatformAffinity.h"
#include "HAL/Event.h"
#include "HAL/PlatformAffinity.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformMutex.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Thread.h"
#include "Logging/LogMacros.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CommandLine.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"
#include "TestHarness.h"

#include <atomic>
#include <type_traits>

namespace UE
{

enum class EMutexStressFlags : uint8
{
	None = 0,
	/** A thread that holds a lock on the mutex may lock it again in the same mode. */
	Recursive = 1 << 0,
	/** The mutex supports shared locks. */
	Shared = 1 << 1,
};
ENUM_CLASS_FLAGS(EMutexStressFlags);

struct FMutexStressParams
{
	/** Time to spend locking. Raise it to soak. */
	double Seconds = 10.0;
	/** Time that a thread may go without completing a pass before the test reports a hang. */
	double StallSeconds = 60.0;
	/** Thread count, or zero to use ThreadsPerCore. */
	int32 ThreadCount = 0;
	int32 ThreadsPerCore = 4;
	/** Mutex count, or zero to use one for every ThreadsPerMutex threads. */
	int32 MutexCount = 0;
	int32 ThreadsPerMutex = 4;
	/**
	 * Percentage of the time that each thread spends asleep with no locks held.
	 *
	 * Lowering it starves the threads of low priority, which is reported as a hang when it lasts for StallSeconds.
	 */
	int32 SleepPercent = 60;
	uint32 Seed = 0x9e3779b9;
};

static FMutexStressParams ParseMutexStressParams()
{
	FMutexStressParams Params;
	const TCHAR* CommandLine = FCommandLine::Get();
	FParse::Value(CommandLine, TEXT("-MutexStressSeconds="), Params.Seconds);
	FParse::Value(CommandLine, TEXT("-MutexStressStallSeconds="), Params.StallSeconds);
	FParse::Value(CommandLine, TEXT("-MutexStressThreads="), Params.ThreadCount);
	FParse::Value(CommandLine, TEXT("-MutexStressThreadsPerCore="), Params.ThreadsPerCore);
	FParse::Value(CommandLine, TEXT("-MutexStressMutexes="), Params.MutexCount);
	FParse::Value(CommandLine, TEXT("-MutexStressThreadsPerMutex="), Params.ThreadsPerMutex);
	FParse::Value(CommandLine, TEXT("-MutexStressSleepPercent="), Params.SleepPercent);
	FParse::Value(CommandLine, TEXT("-MutexStressSeed="), Params.Seed);
	if (Params.ThreadCount <= 0)
	{
		Params.ThreadCount = Params.ThreadsPerCore * FPlatformMisc::NumberOfCoresIncludingHyperthreads();
	}
	Params.ThreadCount = FMath::Max(Params.ThreadCount, 1);
	if (Params.MutexCount <= 0)
	{
		Params.MutexCount = Params.ThreadCount / FMath::Max(Params.ThreadsPerMutex, 1);
	}
	Params.MutexCount = FMath::Max(Params.MutexCount, 2);
	Params.SleepPercent = FMath::Clamp(Params.SleepPercent, 0, 99);
	return Params;
}

struct FMutexStressPriority
{
	EThreadPriority Priority;
	const ANSICHAR* Name;
};

// Ordered from the priority that is scheduled first to the priority that is scheduled last.
static constexpr FMutexStressPriority MutexStressPriorities[] =
{
	{TPri_TimeCritical, "TimeCritical"},
	{TPri_Highest, "Highest"},
	{TPri_AboveNormal, "AboveNormal"},
	{TPri_Normal, "Normal"},
	{TPri_SlightlyBelowNormal, "SlightlyBelowNormal"},
	{TPri_BelowNormal, "BelowNormal"},
	{TPri_Lowest, "Lowest"},
};

struct FMutexStressRandom
{
	explicit FMutexStressRandom(uint32 Seed)
		: State(Seed | 1)
	{
	}

	uint32 Next()
	{
		// Xorshift, because the compiler is unable to reduce a loop of these to a constant amount of work.
		State ^= State << 13;
		State ^= State >> 17;
		State ^= State << 5;
		return State;
	}

	/** Returns a value in [0, Count). */
	uint32 Below(uint32 Count)
	{
		return uint32((uint64(Next()) * Count) >> 32);
	}

	/** Returns true once in every Count calls on average. */
	bool OneIn(uint32 Count)
	{
		return Below(Count) == 0;
	}

	void Work(uint32 Count)
	{
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			Next();
		}
	}

	uint32 State;
};

/** Counts values in buckets, with four buckets for every power of two. */
struct FMutexStressHistogram
{
	static constexpr int32 BucketCount = 252;

	static int32 GetBucket(uint64 Value)
	{
		if (Value < 4)
		{
			return int32(Value);
		}
		const int32 Log = int32(FMath::FloorLog2_64(Value));
		return (Log - 1) * 4 + int32((Value >> (Log - 2)) & 3);
	}

	/** Returns the value that every value in the bucket is less than. */
	static uint64 GetBucketLimit(int32 Bucket)
	{
		const int32 NextBucket = Bucket + 1;
		if (NextBucket < 4)
		{
			return uint64(NextBucket);
		}
		if (NextBucket >= BucketCount)
		{
			return MAX_uint64;
		}
		const int32 Log = NextBucket / 4 + 1;
		return uint64(4 + NextBucket % 4) << (Log - 2);
	}

	void Add(uint64 Value)
	{
		++Buckets[GetBucket(Value)];
	}

	void Add(const FMutexStressHistogram& Other)
	{
		for (int32 Bucket = 0; Bucket < BucketCount; ++Bucket)
		{
			Buckets[Bucket] += Other.Buckets[Bucket];
		}
	}

	/** Returns a value that at least Fraction of the values are less than, or zero if there are no values. */
	uint64 GetQuantileLimit(double Fraction) const
	{
		uint64 Total = 0;
		for (const uint64 Count : Buckets)
		{
			Total += Count;
		}
		if (Total == 0)
		{
			return 0;
		}
		const uint64 Target = FMath::Max<uint64>(1, uint64(FMath::CeilToDouble(Fraction * double(Total))));
		uint64 Sum = 0;
		for (int32 Bucket = 0; Bucket < BucketCount; ++Bucket)
		{
			Sum += Buckets[Bucket];
			if (Sum >= Target)
			{
				return GetBucketLimit(Bucket);
			}
		}
		return MAX_uint64;
	}

	uint64 Buckets[BucketCount] = {};
};

/** Stands in for TDynamicSharedLock for a mutex without shared locks, which is never asked for one. */
template <typename MutexType>
struct TMutexStressNoSharedLock
{
	TMutexStressNoSharedLock() = default;

	explicit TMutexStressNoSharedLock(MutexType&, FDeferLock)
	{
	}

	bool TryLock()
	{
		return false;
	}

	void Lock()
	{
	}

	void Unlock()
	{
	}
};

/**
 * Stresses a mutex type with several times more threads than cores, at every thread priority, and
 * with a web of mutexes that are locked in chains.
 *
 * Every thread repeats a pass that locks a chain of up to MaxChainLength mutexes, each of which is held
 * while the next is locked, which leaves threads of every priority waiting for each other. A thread
 * of any priority can be preempted, or give up its processor, while it holds locks that threads of
 * other priorities wait for. Blocking locks are taken in ascending order of index, which means that
 * the test is unable to deadlock on its own, and that a hang is a fault in the mutex or the scheduler.
 *
 * The state guarded by each mutex is checked on every lock and unlock to detect a lock that was granted
 * to a thread that must have been excluded. A watchdog reports a hang if any thread stops completing
 * passes. The time taken to lock is reported by thread priority because locks that take a long time
 * are the early sign of a hang.
 *
 * The tests are hidden and need to be run by name, with any parameters given as extra arguments:
 * FoundationTests "Core::Async::MutexStress::*" --extra-args -MutexStressSeconds=3600
 */
template <typename MutexType, EMutexStressFlags Flags>
class TMutexStressTest
{
public:
	explicit TMutexStressTest(const FMutexStressParams& InParams)
		: Params(InParams)
	{
	}

	void Run(const ANSICHAR* Name)
	{
		Nodes.SetNum(Params.MutexCount);
		Threads.SetNum(Params.ThreadCount);

		const int32 ProcessorGroupCount = FMath::Max<int32>(FPlatformMisc::GetProcessorGroupDesc().NumProcessorGroups, 1);

		TArray<FThread> ThreadHandles;
		ThreadHandles.Reserve(Params.ThreadCount);
		for (int32 ThreadIndex = 0; ThreadIndex < Params.ThreadCount; ++ThreadIndex)
		{
			FThreadState& Thread = Threads[ThreadIndex];
			Thread.ThreadIndex = ThreadIndex;
			Thread.PriorityIndex = ThreadIndex % PriorityCount;
			// Threads that mostly lock keep the mutexes contended, and threads that mostly work keep the cores
			// busy, which is what allows a thread to be preempted with locks held. Every priority has both
			// because the count of scales and the count of priorities have no common factor.
			Thread.MaxUnlockedWork = MinUnlockedWork << (UnlockedWorkScaleShift * (ThreadIndex % UnlockedWorkScaleCount));
			// A thread with no processor group stays within the group that the OS places it in, unless the OS lets a
			// thread run in more than one group, which can leave the cores of the other groups idle. Every group has
			// every priority and scale.
			const uint16 ProcessorGroup = uint16(ThreadIndex / (PriorityCount * UnlockedWorkScaleCount) % ProcessorGroupCount);
			ThreadHandles.Emplace(TEXT("MutexStress"), [this, &Thread] { RunThread(Thread); }, 0, MutexStressPriorities[Thread.PriorityIndex].Priority,
				FThreadAffinity{FPlatformAffinity::GetNoAffinityMask(), ProcessorGroup});
		}

		// The watchdog needs to be scheduled ahead of the threads that it watches to be able to report
		// a hang on a platform that does not preempt a thread to run a thread of lower priority.
		FPlatformProcess::SetThreadPriority(TPri_TimeCritical);
		ON_SCOPE_EXIT { FPlatformProcess::SetThreadPriority(FPlatformAffinity::GetGameThreadPriority()); };

		const double StartSeconds = FPlatformTime::Seconds();
		for (FThreadState& Thread : Threads)
		{
			Thread.LastProgressSeconds = StartSeconds;
		}
		StartEvent->Trigger();

		double StopSeconds = 0.0;
		while (FinishedCount.load(std::memory_order_relaxed) < Params.ThreadCount)
		{
			FPlatformProcess::SleepNoStats(0.05f);
			const double NowSeconds = FPlatformTime::Seconds();
			if (StopSeconds == 0.0 && NowSeconds - StartSeconds >= Params.Seconds)
			{
				StopSeconds = NowSeconds;
				bStop.store(true, std::memory_order_relaxed);
			}
			for (FThreadState& Thread : Threads)
			{
				const uint64 PassCount = Thread.PassCount.load(std::memory_order_relaxed);
				if (PassCount != Thread.LastPassCount)
				{
					Thread.LastPassCount = PassCount;
					Thread.LastProgressSeconds = NowSeconds;
				}
				else if (!Thread.bFinished.load(std::memory_order_relaxed) && NowSeconds - Thread.LastProgressSeconds >= Params.StallSeconds)
				{
					ReportHang(Name, NowSeconds);
				}
			}
		}

		for (FThread& ThreadHandle : ThreadHandles)
		{
			ThreadHandle.Join();
		}

		LogStats(Name, StopSeconds - StartSeconds);

		uint64 ExclusiveLockCount = 0;
		for (const FThreadState& Thread : Threads)
		{
			ExclusiveLockCount += Thread.ExclusiveLockCount;
		}
		uint64 ValueTotal = 0;
		for (const FNode& Node : Nodes)
		{
			ValueTotal += Node.Value;
		}
		CHECK(ErrorCount.load(std::memory_order_relaxed) == 0);
		CHECK(ValueTotal == ExclusiveLockCount);
	}

private:
	static constexpr bool bRecursive = EnumHasAnyFlags(Flags, EMutexStressFlags::Recursive);
	static constexpr bool bShared = EnumHasAnyFlags(Flags, EMutexStressFlags::Shared);

	static constexpr int32 MaxChainLength = 4;
	// Every lock in the chain may be locked recursively, and one more lock may be taken out of order.
	static constexpr int32 MaxHeldCount = MaxChainLength * 2 + 1;
	static constexpr int32 PriorityCount = int32(UE_ARRAY_COUNT(MutexStressPriorities));
	static constexpr uint32 MaxLockedWork = 64;
	static constexpr uint32 MinUnlockedWork = 1024;
	static constexpr int32 UnlockedWorkScaleCount = 4;
	static constexpr int32 UnlockedWorkScaleShift = 4;
	static constexpr uint64 MaxLoggedErrorCount = 16;

	using FSharedLockType = std::conditional_t<bShared, TDynamicSharedLock<MutexType>, TMutexStressNoSharedLock<MutexType>>;

	enum class ELockMode : uint8
	{
		Exclusive,
		Shared,
	};

	enum class ELockDepth : uint8
	{
		/** The thread does not hold a lock on the mutex. */
		First,
		/** The thread holds a lock on the mutex in the same mode. */
		Recursive,
	};

	enum class ELockMethod : uint8
	{
		Lock,
		TryLock,
		TryLockThenLock,
	};

	struct alignas(PLATFORM_CACHE_LINE_SIZE) FNode
	{
		MutexType Mutex;

		// Written only with an exclusive lock, and differs from InverseValue for as long as that lock is held,
		// which allows any other thread that is granted a lock in that time to detect it.
		uint64 Value = 0;
		uint64 InverseValue = ~uint64(0);

		// Relaxed, to avoid adding any synchronization that hides a fault in the mutex.
		std::atomic<int32> ExclusiveThreadIndex = INDEX_NONE;
		std::atomic<int32> SharedCount = 0;
	};

	struct alignas(PLATFORM_CACHE_LINE_SIZE) FThreadState
	{
		int32 ThreadIndex = 0;
		int32 PriorityIndex = 0;
		uint32 MaxUnlockedWork = 0;

		// Written by the thread and read by the watchdog.
		std::atomic<uint64> PassCount = 0;
		std::atomic<int32> WaitingNodeIndex = INDEX_NONE;
		std::atomic<ELockMode> WaitingMode = ELockMode::Exclusive;
		std::atomic<bool> bFinished = false;

		// Used only by the watchdog.
		uint64 LastPassCount = 0;
		double LastProgressSeconds = 0.0;

		// Written by the thread and read once it has finished.
		uint64 LockCount = 0;
		uint64 ExclusiveLockCount = 0;
		uint64 MaxLockCycles = 0;
		uint64 MaxPassCycles = 0;
		FMutexStressHistogram LockCycles;
	};

	struct FHeldLock
	{
		FNode* Node = nullptr;
		ELockMode Mode = ELockMode::Exclusive;
		ELockDepth Depth = ELockDepth::First;
		TDynamicUniqueLock<MutexType> Lock;
		FSharedLockType SharedLock;
	};

	struct FStats
	{
		int32 ThreadCount = 0;
		uint64 PassCount = 0;
		uint64 LockCount = 0;
		uint64 MaxLockCycles = 0;
		uint64 MaxPassCycles = 0;
		FMutexStressHistogram LockCycles;

		void Add(const FThreadState& Thread)
		{
			++ThreadCount;
			PassCount += Thread.PassCount.load(std::memory_order_relaxed);
			LockCount += Thread.LockCount;
			MaxLockCycles = FMath::Max(MaxLockCycles, Thread.MaxLockCycles);
			MaxPassCycles = FMath::Max(MaxPassCycles, Thread.MaxPassCycles);
			LockCycles.Add(Thread.LockCycles);
		}
	};

	void RunThread(FThreadState& Thread)
	{
		FMutexStressRandom Random(Params.Seed + uint32(Thread.ThreadIndex) * 0x9e3779b9);
		FHeldLock HeldLocks[MaxHeldCount];
		uint64 PassCount = 0;

		StartEvent->Wait();

		const uint64 ThreadStartCycles = FPlatformTime::Cycles64();
		uint64 SleepCycles = 0;

		while (!bStop.load(std::memory_order_relaxed))
		{
			const uint64 PassStartCycles = FPlatformTime::Cycles64();
			int32 HeldCount = 0;

			// Favoring the low indices makes those mutexes hot, and they are held while waiting for the others
			// because locks are taken in ascending order, which builds long chains of waiting threads.
			const int32 FirstNodeIndex = int32(Random.Below(Random.Below(uint32(Nodes.Num())) + 1));
			const int32 ChainLength = 1 + int32(Random.Below(MaxChainLength));
			int32 NodeIndex = FirstNodeIndex;
			for (int32 ChainIndex = 0; ChainIndex < ChainLength && NodeIndex < Nodes.Num(); ++ChainIndex)
			{
				const ELockMode Mode = GetRandomMode(Random);
				Lock(Thread, HeldLocks[HeldCount++], NodeIndex, Mode, ELockDepth::First, Random.OneIn(8) ? ELockMethod::TryLockThenLock : ELockMethod::Lock);

				if (bRecursive && Random.OneIn(4))
				{
					if (Lock(Thread, HeldLocks[HeldCount], NodeIndex, Mode, ELockDepth::Recursive, Random.OneIn(2) ? ELockMethod::TryLock : ELockMethod::Lock))
					{
						++HeldCount;
					}
					else
					{
						ReportError(Thread, Nodes[NodeIndex], "when a recursive TryLock failed");
					}
				}

				Random.Work(Random.Below(MaxLockedWork));

				// Giving up the processor with locks held leaves every thread that waits for those locks
				// dependent on this thread being scheduled again, whatever its priority.
				if (Random.OneIn(1024))
				{
					FPlatformProcess::YieldThread();
				}

				NodeIndex += 1 + int32(Random.Below(3));
			}

			// A lock taken out of order is only safe from deadlock when it never waits.
			if (FirstNodeIndex > 0 && Random.OneIn(8))
			{
				const int32 LowerNodeIndex = int32(Random.Below(uint32(FirstNodeIndex)));
				if (Lock(Thread, HeldLocks[HeldCount], LowerNodeIndex, GetRandomMode(Random), ELockDepth::First, ELockMethod::TryLock))
				{
					++HeldCount;
					Random.Work(Random.Below(MaxLockedWork));
				}
			}

			while (HeldCount > 0)
			{
				Unlock(Thread, HeldLocks[--HeldCount]);
			}

			const uint64 PassEndCycles = FPlatformTime::Cycles64();
			Thread.MaxPassCycles = FMath::Max(Thread.MaxPassCycles, PassEndCycles - PassStartCycles);
			Thread.PassCount.store(++PassCount, std::memory_order_relaxed);

			Random.Work(Random.Below(Thread.MaxUnlockedWork));

			// Sleeping keeps the threads of high priority from occupying every core for the whole test on
			// a platform that does not preempt a thread to run a thread of lower priority. The sleep is
			// held to a fraction of the time, and not of the passes, because the shortest sleep can be
			// more than ten times longer on one platform than on another.
			if (SleepCycles * 100 < (PassEndCycles - ThreadStartCycles) * uint64(Params.SleepPercent) && Random.OneIn(16))
			{
				const uint64 SleepStartCycles = FPlatformTime::Cycles64();
				FPlatformProcess::SleepNoStats(0.001f);
				SleepCycles += FPlatformTime::Cycles64() - SleepStartCycles;
			}
		}

		Thread.bFinished.store(true, std::memory_order_relaxed);
		FinishedCount.fetch_add(1, std::memory_order_relaxed);
	}

	static ELockMode GetRandomMode(FMutexStressRandom& Random)
	{
		return bShared && !Random.OneIn(4) ? ELockMode::Shared : ELockMode::Exclusive;
	}

	/** Returns false only if the method is TryLock and it failed. */
	bool Lock(FThreadState& Thread, FHeldLock& Held, int32 NodeIndex, ELockMode Mode, ELockDepth Depth, ELockMethod Method)
	{
		FNode& Node = Nodes[NodeIndex];
		Held.Node = &Node;
		Held.Mode = Mode;
		Held.Depth = Depth;

		if (Mode == ELockMode::Shared)
		{
			Held.SharedLock = FSharedLockType(Node.Mutex, DeferLock);
			if (!LockWith(Thread, Held.SharedLock, NodeIndex, Mode, Method))
			{
				return false;
			}
			if (Depth == ELockDepth::First)
			{
				Node.SharedCount.fetch_add(1, std::memory_order_relaxed);
				if (Node.ExclusiveThreadIndex.load(std::memory_order_relaxed) != INDEX_NONE || Node.InverseValue != ~Node.Value)
				{
					ReportError(Thread, Node, "after taking a shared lock");
				}
			}
		}
		else
		{
			Held.Lock = TDynamicUniqueLock<MutexType>(Node.Mutex, DeferLock);
			if (!LockWith(Thread, Held.Lock, NodeIndex, Mode, Method))
			{
				return false;
			}
			if (Depth == ELockDepth::First)
			{
				if (Node.ExclusiveThreadIndex.exchange(Thread.ThreadIndex, std::memory_order_relaxed) != INDEX_NONE ||
					Node.SharedCount.load(std::memory_order_relaxed) != 0 ||
					Node.InverseValue != ~Node.Value)
				{
					ReportError(Thread, Node, "after taking an exclusive lock");
				}
				++Node.Value;
				++Thread.ExclusiveLockCount;
			}
		}

		++Thread.LockCount;
		return true;
	}

	template <typename LockType>
	bool LockWith(FThreadState& Thread, LockType& Lock, int32 NodeIndex, ELockMode Mode, ELockMethod Method)
	{
		if (Method != ELockMethod::Lock && Lock.TryLock())
		{
			return true;
		}
		if (Method == ELockMethod::TryLock)
		{
			return false;
		}

		Thread.WaitingMode.store(Mode, std::memory_order_relaxed);
		Thread.WaitingNodeIndex.store(NodeIndex, std::memory_order_relaxed);
		const uint64 StartCycles = FPlatformTime::Cycles64();
		Lock.Lock();
		const uint64 LockCycles = FPlatformTime::Cycles64() - StartCycles;
		Thread.WaitingNodeIndex.store(INDEX_NONE, std::memory_order_relaxed);

		Thread.LockCycles.Add(LockCycles);
		Thread.MaxLockCycles = FMath::Max(Thread.MaxLockCycles, LockCycles);
		return true;
	}

	void Unlock(FThreadState& Thread, FHeldLock& Held)
	{
		FNode& Node = *Held.Node;
		if (Held.Mode == ELockMode::Shared)
		{
			if (Held.Depth == ELockDepth::First)
			{
				if (Node.ExclusiveThreadIndex.load(std::memory_order_relaxed) != INDEX_NONE || Node.InverseValue != ~Node.Value)
				{
					ReportError(Thread, Node, "before releasing a shared lock");
				}
				Node.SharedCount.fetch_sub(1, std::memory_order_relaxed);
			}
			Held.SharedLock.Unlock();
		}
		else
		{
			if (Held.Depth == ELockDepth::First)
			{
				Node.InverseValue = ~Node.Value;
				if (Node.ExclusiveThreadIndex.exchange(INDEX_NONE, std::memory_order_relaxed) != Thread.ThreadIndex ||
					Node.SharedCount.load(std::memory_order_relaxed) != 0)
				{
					ReportError(Thread, Node, "before releasing an exclusive lock");
				}
			}
			Held.Lock.Unlock();
		}
	}

	void ReportError(const FThreadState& Thread, const FNode& Node, const ANSICHAR* When)
	{
		if (ErrorCount.fetch_add(1, std::memory_order_relaxed) < MaxLoggedErrorCount)
		{
			UE_LOGF(LogCore, Error, "MutexStress: Thread %d found mutex %d in an invalid state %s: "
				"exclusive thread %d, shared count %d, value %" UINT64_FMT ", value at last unlock %" UINT64_FMT ".",
				Thread.ThreadIndex, int32(&Node - Nodes.GetData()), When,
				Node.ExclusiveThreadIndex.load(std::memory_order_relaxed), Node.SharedCount.load(std::memory_order_relaxed),
				Node.Value, ~Node.InverseValue);
		}
	}

	void ReportHang(const ANSICHAR* Name, double NowSeconds)
	{
		UE_LOGF(LogCore, Error, "MutexStress: %s has a thread that has not completed a pass in %.1f seconds.", Name, Params.StallSeconds);
		for (const FThreadState& Thread : Threads)
		{
			// Threads that have stalled for less time are included because the hung thread may wait for a lock that they hold.
			const double StallSeconds = NowSeconds - Thread.LastProgressSeconds;
			if (Thread.bFinished.load(std::memory_order_relaxed) || StallSeconds < Params.StallSeconds / 2)
			{
				continue;
			}
			const int32 WaitingNodeIndex = Thread.WaitingNodeIndex.load(std::memory_order_relaxed);
			if (WaitingNodeIndex == INDEX_NONE)
			{
				UE_LOGF(LogCore, Error, "  Thread %d (%s) has been stalled for %.1f seconds and is not waiting for a lock.",
					Thread.ThreadIndex, MutexStressPriorities[Thread.PriorityIndex].Name, StallSeconds);
			}
			else
			{
				UE_LOGF(LogCore, Error, "  Thread %d (%s) has been stalled for %.1f seconds and is waiting for %s lock on mutex %d.",
					Thread.ThreadIndex, MutexStressPriorities[Thread.PriorityIndex].Name, StallSeconds,
					Thread.WaitingMode.load(std::memory_order_relaxed) == ELockMode::Shared ? "a shared" : "an exclusive", WaitingNodeIndex);
			}
		}
		// A thread that waits for a mutex that is not listed here has missed its wake, unless it has since been
		// woken and has yet to be scheduled.
		for (const FNode& Node : Nodes)
		{
			const int32 ExclusiveThreadIndex = Node.ExclusiveThreadIndex.load(std::memory_order_relaxed);
			const int32 SharedCount = Node.SharedCount.load(std::memory_order_relaxed);
			if (ExclusiveThreadIndex != INDEX_NONE || SharedCount != 0)
			{
				UE_LOGF(LogCore, Error, "  Mutex %d has an exclusive lock held by thread %d and %d shared locks.",
					int32(&Node - Nodes.GetData()), ExclusiveThreadIndex, SharedCount);
			}
		}
		GLog->Flush();
		// Fatal, because the threads that hang can never be joined, and because a crash captures their stacks.
		UE_LOGF(LogCore, Fatal, "MutexStress: %s hung.", Name);
	}

	void LogStats(const ANSICHAR* Name, double Seconds) const
	{
		GLog->Flush();
		TGuardValue NoTime(GPrintLogTimes, ELogTimes::None);
		TGuardValue NoCategory(GPrintLogCategory, false);
		TGuardValue NoVerbosity(GPrintLogVerbosity, false);

		UE_LOGF(LogCore, Display, "%s: %d threads on %d cores, %d mutexes, %.1f seconds, seed %u",
			Name, Params.ThreadCount, FPlatformMisc::NumberOfCoresIncludingHyperthreads(), Params.MutexCount, Seconds, Params.Seed);
		UE_LOGF(LogCore, Display, "%-20s %8s %12s %12s %10s %10s %10s %10s %10s",
			"Priority", "Threads", "Passes/s", "Locks/s", "LockP50us", "LockP99us", "LockP999us", "LockMaxMs", "PassMaxMs");

		FStats Total;
		for (int32 PriorityIndex = 0; PriorityIndex < PriorityCount; ++PriorityIndex)
		{
			FStats Stats;
			for (const FThreadState& Thread : Threads)
			{
				if (Thread.PriorityIndex == PriorityIndex)
				{
					Stats.Add(Thread);
					Total.Add(Thread);
				}
			}
			if (Stats.ThreadCount > 0)
			{
				LogStats(MutexStressPriorities[PriorityIndex].Name, Stats, Seconds);
			}
		}
		LogStats("Total", Total, Seconds);

		GLog->Flush();
	}

	static void LogStats(const ANSICHAR* Name, const FStats& Stats, double Seconds)
	{
		const double MicrosecondsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1'000'000.0;
		const double MillisecondsPerCycle = FPlatformTime::GetSecondsPerCycle64() * 1'000.0;
		UE_LOGF(LogCore, Display, "%-20s %8d %12" INT64_FMT " %12" INT64_FMT " %10.1f %10.1f %10.1f %10.1f %10.1f",
			Name, Stats.ThreadCount, int64(double(Stats.PassCount) / Seconds), int64(double(Stats.LockCount) / Seconds),
			double(Stats.LockCycles.GetQuantileLimit(0.5)) * MicrosecondsPerCycle,
			double(Stats.LockCycles.GetQuantileLimit(0.99)) * MicrosecondsPerCycle,
			double(Stats.LockCycles.GetQuantileLimit(0.999)) * MicrosecondsPerCycle,
			double(Stats.MaxLockCycles) * MillisecondsPerCycle,
			double(Stats.MaxPassCycles) * MillisecondsPerCycle);
	}

	const FMutexStressParams Params;
	TArray<FNode> Nodes;
	TArray<FThreadState> Threads;
	FEventRef StartEvent{EEventMode::ManualReset};
	std::atomic<bool> bStop = false;
	std::atomic<int32> FinishedCount = 0;
	std::atomic<uint64> ErrorCount = 0;
};

template <typename MutexType, EMutexStressFlags Flags>
static void TestMutexStress(const ANSICHAR* Name)
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		return;
	}

	TMutexStressTest<MutexType, Flags>(ParseMutexStressParams()).Run(Name);
}

TEST_CASE("Core::Async::MutexStress::Mutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FMutex, EMutexStressFlags::None>("FMutex");
}

TEST_CASE("Core::Async::MutexStress::RecursiveMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FRecursiveMutex, EMutexStressFlags::Recursive>("FRecursiveMutex");
}

TEST_CASE("Core::Async::MutexStress::SharedMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FSharedMutex, EMutexStressFlags::Shared>("FSharedMutex");
}

TEST_CASE("Core::Async::MutexStress::SharedRecursiveMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FSharedRecursiveMutex, EMutexStressFlags::Recursive | EMutexStressFlags::Shared>("FSharedRecursiveMutex");
}

TEST_CASE("Core::Async::MutexStress::WordMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FWordMutex, EMutexStressFlags::None>("FWordMutex");
}

TEST_CASE("Core::Async::MutexStress::RecursiveWordMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FRecursiveWordMutex, EMutexStressFlags::Recursive>("FRecursiveWordMutex");
}

TEST_CASE("Core::Async::MutexStress::PlatformRecursiveMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FPlatformRecursiveMutex, EMutexStressFlags::Recursive>("FPlatformRecursiveMutex");
}

TEST_CASE("Core::Async::MutexStress::PlatformSharedMutex", "[.][Core][Async][Slow]")
{
	TestMutexStress<FPlatformSharedMutex, EMutexStressFlags::Shared>("FPlatformSharedMutex");
}

} // UE

#endif // WITH_LOW_LEVEL_TESTS
