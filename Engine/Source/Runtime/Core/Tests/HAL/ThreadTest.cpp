// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AssertionMacros.h"
#include "Tests/TestHarnessAdapter.h"

#if WITH_TESTS

#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "HAL/ThreadSafeBool.h"
#include "HAL/ThreadSafeCounter.h"
#include "HAL/ThreadSingleton.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "Containers/Queue.h"
#include "Containers/StringConv.h"

#if PLATFORM_WINDOWS
#include "Containers/Array.h"
#include "HAL/PlatformAffinity.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Windows/WindowsHWrapper.h"
#include <atomic>
#endif

namespace
{
	void TestIsJoinableAfterCreation()
	{
		FThread Thread(TEXT("Test.Thread.TestIsJoinableAfterCreation"), []() { /*NOOP*/ });
		CHECK_MESSAGE(TEXT("FThread must be joinable after construction"), Thread.IsJoinable());
		Thread.Join();
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

	void TestIsJoinableAfterCompletion()
	{
		FThreadSafeBool bDone = false;
		FThread Thread(TEXT("Test.Thread.TestIsJoinableAfterCompletion"), [&bDone]() { bDone = true; });
		while (!bDone); // wait for completion //-V529
		CHECK_MESSAGE(TEXT("FThread must still be joinable after completion"), Thread.IsJoinable());
		Thread.Join();
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

	void TestIsNotJoinableAfterJoining()
	{
		FThread Thread(TEXT("Test.Thread.TestIsNotJoinableAfterJoining"), []() { /*NOOP*/ });
		Thread.Join();
		CHECK_FALSE_MESSAGE(TEXT("FThread must not be joinable after joining"), Thread.IsJoinable());
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

#if 0 // detaching is not implemented
	void TestIsNotJoinableAfterDetaching()
	{
		// two cases: it's either the calling thread detaches from the thread before the thread is completed
		{
			TAtomic<bool> bReady{ false };
			FThread Thread(TEXT("Test.Thread"), [&bReady]()
				{
					while (!bReady) {}
				});
			Thread.Detach();
			bReady = true; // make sure `Detach` is called before thread function exit
			CHECK_FALSE_MESSAGE(TEXT("FThread must not be joinable after detaching"), Thread.IsJoinable());
		}
		// or thread function is completed fast and `FThreadImpl` releases the reference to itself before
		// `Detach` call
		{
			TAtomic<bool> bReady{ false };
			FThread Thread(TEXT("Test.Thread"), [&bReady]() { /*NOOP*/});
			FPlatformProcess::Sleep(0.1); // let the thread exit before detaching
			Thread.Detach();
			bReady = true; // make sure `Detach` is called before thread function exit
			CHECK_FALSE_MESSAGE(TEXT("FThread must not be joinable after detaching"), Thread.IsJoinable());
		}
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}
#endif

	void TestAssertIfNotJoinedOrDetached()
	{
		// this does fails the `check`, but it seems there's no way to test this by UE4 Automation Testing, so commented out
		FThread Thread(TEXT("Test.Thread.TestAssertIfNotJoinedOrDetached"), []() { /*NOOP*/ });
		// should assert in the destructor
	}

	void TestDefaultConstruction()
	{
		{
			FThread Thread;
			CHECK_FALSE_MESSAGE(TEXT("Default-constructed FThread must be not joinable"), Thread.IsJoinable());
		}
		{	// check that default constructed thread can be "upgraded" to joinable thread
			FThread Thread;
			Thread = FThread(TEXT("Test.Thread.TestDefaultConstruction"), []() { /* NOOP */ });
			CHECK_MESSAGE(TEXT("Move-constructed FThread from joinable thread must be joinable"), Thread.IsJoinable());
			Thread.Join();
		}
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

	void TestThreadSingleton()
	{
		{	// check that ThreadSingleton instances in different threads are isolated from each other
			class FThreadSingletonTest : public TThreadSingleton<FThreadSingletonTest>
			{
			public:
				void SetTestField(int NewValue) { TestField = NewValue; }
				int GetTestField() const { return TestField; }
			private:
				int TestField{ 0 };
			};
			FThreadSingletonTest::Get().SetTestField(1);
			FThread Thread;
			TAtomic<bool> bDefaultValuePass{ false };
			Thread = FThread(TEXT("Test.Thread.TestThreadSingleton"),
				[&bDefaultValuePass]()
				{
					bDefaultValuePass = FThreadSingletonTest::TryGet() == nullptr;
					bDefaultValuePass = bDefaultValuePass && (FThreadSingletonTest::Get().GetTestField() == 0);
					FThreadSingletonTest::Get().SetTestField(2);
				});
			Thread.Join();
			CHECK_MESSAGE(TEXT("Thread singleton should be uninitialized by default"), bDefaultValuePass);
			CHECK_MESSAGE(TEXT("Thread singletons in different threads should be isolated"), FThreadSingletonTest::Get().GetTestField() == 1);
		}
		{	// check that ThreadSingleton entries don't point to invalid memory after cleanup, and that destruction occurs in the reverse order of construction.
			class FThreadSingletonSecond : public TThreadSingleton<FThreadSingletonSecond>
			{
			};
			class FThreadSingletonFirst : public TThreadSingleton<FThreadSingletonFirst>
			{
				virtual ~FThreadSingletonFirst()
				{
					// By the time we reach this destructor, the second singleton's destructor should have been executed already.
					check(FThreadSingletonSecond::TryGet() == nullptr);
				}
			};
			FThread Thread;
			Thread = FThread(TEXT("Test.Thread.TestThreadSingleton"),
				[]()
				{
					FThreadSingletonFirst::Get();
					FThreadSingletonSecond::Get();
				});
			Thread.Join();
			CHECK_MESSAGE(TEXT("Thread singletons should be uninitialized by default"), FThreadSingletonFirst::TryGet() == nullptr);
			CHECK_MESSAGE(TEXT("Thread singletons should be uninitialized by default"), FThreadSingletonSecond::TryGet() == nullptr);
		}
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

	void TestMovability()
	{
		{	// move constructor with default-constructed thread
			FThread Src;
			FThread Dst(MoveTemp(Src));
			CHECK_FALSE_MESSAGE(TEXT("Default-constructed thread must stay not joinable after moving out"), Src.IsJoinable());
			CHECK_FALSE_MESSAGE(TEXT("Move-constructed thread from not joinable thread must be not joinable"), Dst.IsJoinable());
		}
		{	// move constructor with joinable thread
			FThread Src(TEXT("Test.Thread.TestMovability.1"), []() { /* NOOP */ });
			FThread Dst(MoveTemp(Src));
			CHECK_FALSE_MESSAGE(TEXT("Moved out thread must be not joinable"), Src.IsJoinable());
			CHECK_MESSAGE(TEXT("Move-constructed thread from joinable thread must be joinable"), Dst.IsJoinable());
			Dst.Join();
		}
		{	// move assignment operator
			FThread Src(TEXT("Test.Thread.TestMovability.2"), []() { /* NOOP */ });
			FThread Dst;
			Dst = MoveTemp(Src);
			CHECK_FALSE_MESSAGE(TEXT("Moved out thread must be not joinable"), Src.IsJoinable());
			CHECK_MESSAGE(TEXT("Move-assigned thread from joinable thread must be joinable"), Dst.IsJoinable());
			Dst.Join();
		}
		{	// Failure test for move assignment operator of joinable thread
			//FThread Src(TEXT("Test.Thread"), []() { /* NOOP */ });
			//FThread Dst(TEXT("Test.Thread"), []() { /* NOOP */ });
			//Dst = MoveTemp(Src); // must assert that joinable thread wasn't joined before move-assignment, no way to test this
			//Dst.Join();
		}
		{	// Move assignment operator of thread that has been joined
			FThread Src(TEXT("Test.Thread.TestMovability.3"), []() { /* NOOP */ });
			FThread Dst(TEXT("Test.Thread.TestMovability.4"), []() { /* NOOP */ });
			Dst.Join();
			Dst = MoveTemp(Src);
			Dst.Join();
		}
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}

	// An example of possible implementation of Consumer/Producer idiom
	void TestTypicalUseCase()
	{
		FThreadSafeBool bQuitRequested = false;
		using FWork = uint32;
		TQueue<FWork> WorkQueue;
		FEvent* WorkQueuedEvent = FPlatformProcess::GetSynchEventFromPool();

		FThread WorkerThread(TEXT("Test.Thread.TestTypicalUseCase"), [&bQuitRequested, &WorkQueue, WorkQueuedEvent]() 
		{
			while (!bQuitRequested)
			{
				// get work
				FWork Work;
				if (!WorkQueue.Dequeue(Work))
				{
					WorkQueuedEvent->Wait();
					// first check if quitting requested
					continue;
				}

				// do work
				UE_LOGF(LogTemp, Log, "Work #%d consumed", Work);
			}

			UE_LOGF(LogTemp, Log, "Quit");
		});

		// produce work
		const int WorkNum = 3;
		for (FWork Work = 0; Work != WorkNum; ++Work)
		{
			WorkQueue.Enqueue(Work);
			WorkQueuedEvent->Trigger();
			UE_LOGF(LogTemp, Log, "Work #%d produced", Work);
		}

		UE_LOGF(LogTemp, Log, "Request to quit");
		bQuitRequested = true;
		// the thread can be blocked waiting for work, unblock it
		WorkQueuedEvent->Trigger();
		WorkerThread.Join();

		FPlatformProcess::ReturnSynchEventToPool(WorkQueuedEvent);

		// example of output:
		// Work #0 produced
		//	Work #0 consumed
		//	Work #1 produced
		//	Work #1 consumed
		//	Work #2 produced
		//	Work #2 consumed
		//	Request to quit
		//	The thread 0x96e0 has exited with code 0 (0x0).
		//	Quit
	
		UE_LOGF(LogTemp, Log, "%s completed", __FUNCTION__);
	}
}

TEST_CASE_NAMED(FThreadTest, "System::Core::HAL::Thread::Basic", "[ApplicationContextMask][EngineFilter]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		return;
	}

	UE_LOGF(LogTemp, Log, "%s", __FUNCTION__);

	TestIsJoinableAfterCreation();
	TestIsJoinableAfterCompletion();
	TestIsNotJoinableAfterJoining();
	
#if 0 // detaching is not implemented
	TestIsNotJoinableAfterDetaching();
#endif

	//TestAssertIfNotJoinedOrDetached();

	TestDefaultConstruction();
	TestMovability();

	TestTypicalUseCase();
	TestThreadSingleton();
}

#if PLATFORM_WINDOWS

TEST_CASE_NAMED(FThreadProcessorGroupTest, "System::Core::HAL::Thread::ProcessorGroup", "[ApplicationContextMask][EngineFilter]")
{
	// A thread can only run in more than one processor group from Windows 11 and Windows Server 2022.
	const FProcessorGroupDesc& ProcessorGroups = FPlatformMisc::GetProcessorGroupDesc();
	if (!FPlatformProcess::SupportsMultithreading() || FPlatformProcess::IsProcessAffinitySet() ||
		ProcessorGroups.NumProcessorGroups < 2 || !FPlatformMisc::VerifyWindowsVersion(10, 0, 20348))
	{
		return;
	}

	struct FProcessorsSeen
	{
		std::atomic<uint32> Groups = 0;
		std::atomic<uint64> Processors = 0;
	};

	// Keeps every thread busy for long enough that the OS spreads the threads over the processors that they can run on.
	const auto RunThreads = [](int32 ThreadCount, FThreadAffinity Affinity, FProcessorsSeen& Seen)
	{
		// FThread applies the processor group from the creating thread, which can be after the new thread starts.
		std::atomic<bool> bStart = false;
		TArray<FThread> Threads;
		Threads.Reserve(ThreadCount);
		for (int32 ThreadIndex = 0; ThreadIndex < ThreadCount; ++ThreadIndex)
		{
			Threads.Emplace(TEXT("Test.Thread.ProcessorGroup"), [&Seen, &bStart]
			{
				while (!bStart.load(std::memory_order_relaxed))
				{
					FPlatformProcess::Yield();
				}
				const double EndTime = FPlatformTime::Seconds() + 0.25;
				do
				{
					PROCESSOR_NUMBER Processor;
					GetCurrentProcessorNumberEx(&Processor);
					Seen.Groups.fetch_or(uint32(1) << Processor.Group, std::memory_order_relaxed);
					Seen.Processors.fetch_or(uint64(1) << Processor.Number, std::memory_order_relaxed);
				}
				while (FPlatformTime::Seconds() < EndTime);
			}, 0, TPri_Normal, Affinity);
		}
		bStart.store(true, std::memory_order_relaxed);
		for (FThread& Thread : Threads)
		{
			Thread.Join();
		}
	};

	SECTION("Default")
	{
		FProcessorsSeen Seen;
		RunThreads(FPlatformMisc::NumberOfCoresIncludingHyperthreads(), FThreadAffinity(), Seen);
		CHECK(FMath::CountBits(Seen.Groups.load()) > 1);
	}

	SECTION("Group")
	{
		const uint16 ProcessorGroup = ProcessorGroups.NumProcessorGroups - 1;
		FProcessorsSeen Seen;
		RunThreads(4, FThreadAffinity{FPlatformAffinity::GetNoAffinityMask(), ProcessorGroup}, Seen);
		CHECK(Seen.Groups.load() == uint32(1) << ProcessorGroup);
	}

	SECTION("Mask")
	{
		const uint64 Mask = 0b10;
		FProcessorsSeen Seen;
		RunThreads(4, FThreadAffinity{Mask}, Seen);
		CHECK(FMath::CountBits(Seen.Groups.load()) == 1);
		CHECK(Seen.Processors.load() == Mask);
	}
}

#endif // PLATFORM_WINDOWS

#endif //WITH_TESTS
