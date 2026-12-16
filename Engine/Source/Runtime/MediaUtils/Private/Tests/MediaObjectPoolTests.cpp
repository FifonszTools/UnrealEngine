// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Containers/Array.h"
#include "HAL/PlatformTime.h"
#include "MediaObjectPool.h"
#include "MediaSampleQueue.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include <atomic>

namespace UE::MediaObjectPoolTests
{
	/** Live object counters shared by all instances of the poolable test object. */
	struct FPoolCounters
	{
		static std::atomic<int32> Live;
		static std::atomic<int32> Created;
		static std::atomic<int32> Destroyed;

		static void Reset()
		{
			Live = 0;
			Created = 0;
			Destroyed = 0;
		}
	};
	std::atomic<int32> FPoolCounters::Live { 0 };
	std::atomic<int32> FPoolCounters::Created { 0 };
	std::atomic<int32> FPoolCounters::Destroyed { 0 };

	/** Poolable object that records how the pool drives it. */
	class FTestPoolable : public IMediaPoolable
	{
	public:
		FTestPoolable()
		{
			++FPoolCounters::Live;
			++FPoolCounters::Created;
		}

		virtual ~FTestPoolable()
		{
			--FPoolCounters::Live;
			++FPoolCounters::Destroyed;
		}

		virtual void InitializePoolable() override
		{
			++NumInitialize;
			bInUse = true;
		}

		virtual void ShutdownPoolable() override
		{
			++NumShutdown;
			bInUse = false;
		}

		virtual bool IsReadyForReuse() override
		{
			return bReadyForReuse;
		}

		int32 NumInitialize = 0;
		int32 NumShutdown = 0;
		bool bInUse = false;
		bool bReadyForReuse = true;
	};

	using FTestPool = TMediaObjectPool<FTestPoolable>;
}

using namespace UE::MediaObjectPoolTests;

constexpr EAutomationTestFlags MediaObjectPoolTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
constexpr EAutomationTestFlags MediaObjectPoolStressFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::StressFilter;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolAcquireReleaseTest, "Media.Samples.Contract.Pool.AcquireReleaseReuse", MediaObjectPoolTestFlags)
bool FMediaSamplesPoolAcquireReleaseTest::RunTest(const FString& Parameters)
{
	FPoolCounters::Reset();
	{
		FTestPool Pool;
		TestEqual(TEXT("A new pool holds no objects"), Pool.Num(), 0);
		TestNull(TEXT("Acquire(false) on an empty pool returns null"), Pool.Acquire(false));
		TestFalse(TEXT("AcquireShared(false) on an empty pool returns null"), Pool.AcquireShared(false).IsValid());
		TestEqual(TEXT("Nothing was allocated"), FPoolCounters::Created.load(), 0);

		FTestPoolable* First = Pool.Acquire();
		TestNotNull(TEXT("Acquire allocates"), First);
		TestEqual(TEXT("One object allocated"), FPoolCounters::Created.load(), 1);
		TestEqual(TEXT("An acquired object is not in the pool"), Pool.Num(), 0);

		Pool.Release(First);
		TestEqual(TEXT("A released object is back in the pool"), Pool.Num(), 1);
		TestEqual(TEXT("Release shuts the object down"), First->NumShutdown, 1);
		Pool.Release(nullptr);
		TestEqual(TEXT("Release(nullptr) is ignored"), Pool.Num(), 1);

		FTestPoolable* Second = Pool.Acquire(false);
		TestTrue(TEXT("The released object is reused"), Second == First);
		TestEqual(TEXT("Reuse does not allocate"), FPoolCounters::Created.load(), 1);
		Pool.Release(Second);
	}
	TestEqual(TEXT("Destroying the pool frees pooled objects"), FPoolCounters::Live.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolInitializeOnReuseTest, "Media.Samples.Contract.Pool.InitializeOnReuse", MediaObjectPoolTestFlags)
bool FMediaSamplesPoolInitializeOnReuseTest::RunTest(const FString& Parameters)
{
	// The interface promises: InitializePoolable is "called when the object is removed from the pool".
	FPoolCounters::Reset();
	FTestPool Pool;
	FTestPoolable* Object = Pool.Acquire();
	TestEqual(TEXT("A new object is initialized once"), Object->NumInitialize, 1);
	TestTrue(TEXT("A new object is in use"), Object->bInUse);
	Pool.Release(Object);
	TestFalse(TEXT("A released object is shut down"), Object->bInUse);

	FTestPoolable* Reused = Pool.Acquire();
	TestTrue(TEXT("Same object reused"), Reused == Object);
	TestEqual(TEXT("A reused object is initialized again"), Reused->NumInitialize, 2);
	TestTrue(TEXT("A reused object is in use"), Reused->bInUse);
	Pool.Release(Reused);

	// Objects made by Reserve are in the pool and must be initialized when they leave it.
	FTestPool Reserved(1);
	FTestPoolable* FromReserve = Reserved.Acquire(false);
	TestNotNull(TEXT("Reserved object available"), FromReserve);
	if (FromReserve)
	{
		TestEqual(TEXT("A reserved object is initialized when acquired"), FromReserve->NumInitialize, 1);
		Reserved.Release(FromReserve);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolSharedLifetimeTest, "Media.Samples.Contract.Pool.SharedSampleOutlivesPool", MediaObjectPoolTestFlags)
bool FMediaSamplesPoolSharedLifetimeTest::RunTest(const FString& Parameters)
{
	FPoolCounters::Reset();
	TUniquePtr<FTestPool> Pool = MakeUnique<FTestPool>();
	TSharedPtr<FTestPoolable, ESPMode::ThreadSafe> Held;
	FTestPoolable* HeldRaw = nullptr;
	{
		TSharedRef<FTestPoolable, ESPMode::ThreadSafe> Shared = Pool->AcquireShared();
		HeldRaw = &Shared.Get();
	}
	TestEqual(TEXT("A dropped shared object returns to the pool"), Pool->Num(), 1);
	Held = Pool->AcquireShared();
	TestTrue(TEXT("The shared object is reused"), Held.Get() == HeldRaw);
	TSharedPtr<FTestPoolable, ESPMode::ThreadSafe> Second = Pool->AcquireShared();
	TestEqual(TEXT("Two objects exist"), FPoolCounters::Live.load(), 2);

	// The player is closed while the renderer still holds two samples.
	Pool.Reset();
	TestEqual(TEXT("Pool shutdown does not free samples still held by a consumer"), FPoolCounters::Live.load(), 2);
	TestEqual(TEXT("Held sample is still usable"), Held->NumShutdown, 1);

	Held.Reset();
	TestEqual(TEXT("A sample released after the pool is gone is deleted"), FPoolCounters::Live.load(), 1);
	Second.Reset();
	TestEqual(TEXT("No sample leaks after pool shutdown"), FPoolCounters::Live.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolDeferredReuseTest, "Media.Samples.Contract.Pool.DeferredReuse", MediaObjectPoolTestFlags)
bool FMediaSamplesPoolDeferredReuseTest::RunTest(const FString& Parameters)
{
	FPoolCounters::Reset();
	{
		FTestPool Pool;
		FTestPoolable* A = Pool.Acquire();
		FTestPoolable* B = Pool.Acquire();
		// The GPU still reads both: they are not ready for reuse when released.
		A->bReadyForReuse = false;
		B->bReadyForReuse = false;
		Pool.Release(A);
		Pool.Release(B);
		TestEqual(TEXT("Objects still in use are not in the free list"), Pool.Num(), 0);
		TestNull(TEXT("Acquire(false) does not hand out a busy object"), Pool.Acquire(false));
		Pool.Tick();
		TestEqual(TEXT("Tick keeps busy objects waiting"), Pool.Num(), 0);
		TestEqual(TEXT("Busy objects are not shut down yet"), A->NumShutdown, 0);

		A->bReadyForReuse = true;
		B->bReadyForReuse = true;
		FTestPoolable* Got = Pool.Acquire(false);
		TestTrue(TEXT("Acquire takes the first object that became ready"), Got == A);
		TestEqual(TEXT("The other ready object moves to the free list"), Pool.Num(), 1);
		TestEqual(TEXT("Both were shut down on the way"), A->NumShutdown + B->NumShutdown, 2);
		TestEqual(TEXT("No new allocation"), FPoolCounters::Created.load(), 2);

		if (TestNotNull(TEXT("Acquire returns an object"), Got))
		{
			Got->bReadyForReuse = false;
			Pool.Release(Got);
			Got->bReadyForReuse = true;
			Pool.Tick();
			TestEqual(TEXT("Tick moves ready objects to the free list"), Pool.Num(), 2);
		}

		// One object is still busy when the pool goes away.
		FTestPoolable* C = Pool.Acquire();
		C->bReadyForReuse = false;
		Pool.Release(C);
	}
	TestEqual(TEXT("Pool destruction frees busy and free objects"), FPoolCounters::Live.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolReserveTest, "Media.Samples.Contract.Pool.ReserveAndGrowth", MediaObjectPoolTestFlags)
bool FMediaSamplesPoolReserveTest::RunTest(const FString& Parameters)
{
	FPoolCounters::Reset();
	{
		FTestPool Pool(3);
		TestEqual(TEXT("Reserve fills the pool"), Pool.Num(), 3);
		Pool.Reset(1);
		TestEqual(TEXT("Reset shrinks the pool"), Pool.Num(), 1);
		TestEqual(TEXT("Shrinking deletes the objects"), FPoolCounters::Live.load(), 1);
		Pool.Reset();
		TestEqual(TEXT("Reset() empties the pool"), Pool.Num(), 0);

		TArray<FTestPoolable*> Objects;
		for (int32 Index = 0; Index < 5; ++Index)
		{
			Objects.Add(Pool.Acquire());
		}
		TestEqual(TEXT("The pool grows on demand"), FPoolCounters::Live.load(), 5);
		for (FTestPoolable* Object : Objects)
		{
			Pool.Release(Object);
		}
		TestEqual(TEXT("All grown objects are kept for reuse"), Pool.Num(), 5);
	}
	TestEqual(TEXT("No leak"), FPoolCounters::Live.load(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaSamplesPoolStressTest, "Media.Samples.Contract.Pool.Stress.ConcurrentAcquireRelease", MediaObjectPoolStressFlags)
bool FMediaSamplesPoolStressTest::RunTest(const FString& Parameters)
{
	FPoolCounters::Reset();
	TUniquePtr<FTestPool> Pool = MakeUnique<FTestPool>();
	constexpr int32 NumWorkers = 4;
	constexpr double RunSeconds = 2.0;
	std::atomic<int32> Failures { 0 };
	TArray<TFuture<void>> Workers;
	for (int32 Worker = 0; Worker < NumWorkers; ++Worker)
	{
		Workers.Add(Async(EAsyncExecution::Thread, [&Pool, &Failures, Worker]()
		{
			const double EndTime = FPlatformTime::Seconds() + RunSeconds;
			TArray<TSharedRef<FTestPoolable, ESPMode::ThreadSafe>> Held;
			int32 Step = 0;
			while (FPlatformTime::Seconds() < EndTime)
			{
				TSharedRef<FTestPoolable, ESPMode::ThreadSafe> Object = Pool->AcquireShared();
				// An object must never be handed to two owners at once: only this worker holds a reference to it now.
				if (Object.GetSharedReferenceCount() != 1)
				{
					++Failures;
				}
				Held.Add(MoveTemp(Object));
				if (Held.Num() > 1 + ((Step + Worker) % 4))
				{
					Held.RemoveAt(0);
				}
				++Step;
			}
		}));
	}
	for (TFuture<void>& Future : Workers)
	{
		Future.Wait();
	}
	TestEqual(TEXT("No worker failed"), Failures.load(), 0);
	TestEqual(TEXT("Every object is back in the pool after all owners let go"), Pool->Num(), FPoolCounters::Live.load());
	Pool.Reset();
	TestEqual(TEXT("No leak after concurrent use"), FPoolCounters::Live.load(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
