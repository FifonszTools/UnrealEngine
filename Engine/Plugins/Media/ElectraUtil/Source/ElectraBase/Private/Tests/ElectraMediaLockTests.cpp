// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Async/Async.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "Templates/SharedPointer.h"
#include "Core/MediaLock.h"
#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraMediaLockTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Time a blocked worker gets to (wrongly) get the lock before the test calls it blocked. */
	constexpr uint32 BlockedProbeMs = 100;
	/** Upper bound for a worker to get the lock once it was released. */
	constexpr uint32 ReleaseTimeoutMs = 5000;

	/**
	 * State shared with a worker thread. It is held by a shared pointer so that a worker which stays blocked
	 * (the failure case) never touches freed memory after the test returned.
	 */
	struct FSharedState
	{
		FMediaLockCriticalSection Lock;
		FEvent* WorkerStarted = nullptr;
		FEvent* WorkerAcquired = nullptr;
		std::atomic<bool> bWorkerHoldsLock { false };

		FSharedState()
		{
			WorkerStarted = FPlatformProcess::GetSynchEventFromPool(true);
			WorkerAcquired = FPlatformProcess::GetSynchEventFromPool(true);
		}
		~FSharedState()
		{
			FPlatformProcess::ReturnSynchEventToPool(WorkerStarted);
			FPlatformProcess::ReturnSynchEventToPool(WorkerAcquired);
		}
	};

	/** Starts a thread that takes the lock with Lock(), flags it, then calls Unlock(). */
	inline TFuture<void> StartLockingWorker(const TSharedRef<FSharedState, ESPMode::ThreadSafe>& State)
	{
		return Async(EAsyncExecution::Thread, [State]()
		{
			State->WorkerStarted->Trigger();
			State->Lock.Lock();
			State->bWorkerHoldsLock = true;
			State->WorkerAcquired->Trigger();
			State->Lock.Unlock();
		});
	}
}

/*
	ScopedLock takes the lock in its constructor and releases it in its destructor:
	another thread must wait while the scope is open and get the lock after the scope ends.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaLockScopedLockTest, "Media.Electra.Contract.MediaLock.ScopedLockHoldsUntilScopeEnds", ElectraMediaLockTests::TestFlags)
bool FElectraMediaLockScopedLockTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMediaLockTests;

	TSharedRef<FSharedState, ESPMode::ThreadSafe> State = MakeShared<FSharedState, ESPMode::ThreadSafe>();
	TFuture<void> Worker;
	{
		FMediaLockCriticalSection::ScopedLock Scoped(State->Lock);
		Worker = StartLockingWorker(State);
		const bool bStarted = State->WorkerStarted->Wait(ReleaseTimeoutMs);
		TestTrue(TEXT("Worker thread started"), bStarted);
		const bool bAcquiredInScope = State->WorkerAcquired->Wait(BlockedProbeMs);
		TestFalse(TEXT("Worker does not get the lock while the scoped lock exists"), bAcquiredInScope);
	}
	const bool bAcquiredAfterScope = State->WorkerAcquired->Wait(ReleaseTimeoutMs);
	TestTrue(TEXT("Worker gets the lock after the scoped lock is destroyed"), bAcquiredAfterScope);
	if (bAcquiredAfterScope)
	{
		Worker.Wait();
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
