// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "Async/Async.h"
#include "Harness/TestWorkerThread.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/RunnableThread.h"
#include "HAL/IConsoleManager.h"
#include "HAL/ThreadManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "GrpcCoreNghttp2/GrpcCoreNghttp2Module.h"
#include "Nghttp2/Nghttp2Transport.h"
#include "Threading/GrpcPumpHost.h"
#include "Threading/GrpcTransportSettings.h"
#include "Threading/GrpcTransportThread.h"

#include "Harness/GrpcNghttp2TestUtils.h"

#include <catch2/catch_test_macros.hpp>
#include <limits>

using namespace UE::Grpc;
using namespace UE::Grpc::Nghttp2;
using UE::Grpc::Nghttp2::Test::FTestGate;

namespace
{
	// Blocks the calling thread until Fn() is true or TimeoutSeconds passes.
	template <typename TFn>
	bool WaitUntil(TFn Fn, double TimeoutSeconds = 5.0)
	{
		const double End = FPlatformTime::Seconds() + TimeoutSeconds;
		while (!Fn())
		{
			if (FPlatformTime::Seconds() > End)
			{
				return false;
			}
			FPlatformProcess::Sleep(0.001f);
		}
		return true;
	}
}

TEST_CASE("PumpHost::GameThread host clock follows the wall clock, not large tick deltas (fixed time step)",
	"[GrpcCoreNghttp2][PumpHost][MustPass]")
{
	// -benchmark / UseFixedTimeStep report a fixed DeltaTime regardless of the real frame time: keepalive, connect and
	// idle timers driven by this clock must not fire early.
	TSharedRef<IGrpcPumpHost> Host = MakeGameThreadPumpHost();
	const double RealBefore = FPlatformTime::Seconds();
	FTSTicker::GetCoreTicker().Tick(0.0f);
	const double Before = Host->NowSeconds();
	for (int32 Tick = 0; Tick < 4; ++Tick)
	{
		FTSTicker::GetCoreTicker().Tick(25.0f);
	}
	const double Advanced = Host->NowSeconds() - Before;
	const double RealElapsed = FPlatformTime::Seconds() - RealBefore;
	CHECK(Advanced >= 0.0);
	CHECK(Advanced <= RealElapsed + 0.001);

	// The test seam: with the game-thread test clock on, the clock follows the synthetic deltas exactly.
	{
		FScopedGameThreadTestClock TestClock;
		const double TestBefore = Host->NowSeconds();
		FTSTicker::GetCoreTicker().Tick(25.0f);
		CHECK(Host->NowSeconds() - TestBefore == 25.0);
	}
	// Off again: never backward.
	const double AfterTestClock = Host->NowSeconds();
	FTSTicker::GetCoreTicker().Tick(0.0f);
	CHECK(Host->NowSeconds() >= AfterTestClock);
}

TEST_CASE("TransportThread::Commands from 4 producers all run on the transport thread in per-producer FIFO order",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	constexpr int32 NumProducers = 4;
	constexpr int32 PerProducer = 1000;

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get(); // the commands run on that thread, so it is alive there

	// Shared with the commands (not stack state): a command still queued after a failed wait must not touch a dead
	// frame. Touched only on the transport thread, read after Done.
	struct FState
	{
		TArray<int32> Next;
		int32 Ran = 0;
		bool bOffThread = false;
		bool bOutOfOrder = false;
		TAtomic<int32> Done{0};
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	State->Next.Init(0, NumProducers);

	TArray<TFuture<void>> Producers;
	UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinProducers(Producers);
	for (int32 P = 0; P < NumProducers; ++P)
	{
		Producers.Add(UE::Grpc::TestThreads::RunOnTestThread([Raw, State, P]()
		{
			for (int32 I = 0; I < PerProducer; ++I)
			{
				Raw->Post([Raw, State, P, I]()
				{
					State->bOffThread |= !Raw->IsCurrent();
					State->bOutOfOrder |= (State->Next[P] != I);
					State->Next[P] = I + 1;
					++State->Ran;
					++State->Done;
				});
			}
		}));
	}
	for (TFuture<void>& F : Producers)
	{
		REQUIRE(F.WaitFor(FTimespan::FromSeconds(30.0))); // bounded: a stuck producer fails instead of hanging
	}
	REQUIRE(WaitUntil([&State]() { return State->Done.Load() == NumProducers * PerProducer; }));
	CHECK(State->Ran == NumProducers * PerProducer);
	CHECK_FALSE(State->bOffThread);
	CHECK_FALSE(State->bOutOfOrder);
	CHECK_FALSE(Thread->IsCurrent());
}

TEST_CASE("TransportThread::A pump runs repeatedly and is removed when it returns false",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get();

	const TSharedRef<TAtomic<int32>> Calls = MakeShared<TAtomic<int32>>(0);
	Thread->Post([Raw, Calls]()
	{
		// MarkActive: a pump with no readiness interest otherwise only runs on events or the 1 s safety net.
		Raw->AddPump([Raw, Calls](double Now) { Raw->MarkActive(); return ++(*Calls) < 5; });
	});
	REQUIRE(WaitUntil([&Calls]() { return Calls->Load() == 5; }));
	FPlatformProcess::Sleep(0.15f); // several idle intervals: a removed pump must not run again
	CHECK(Calls->Load() == 5);
}

TEST_CASE("TransportThread::RemovePump stops a pump", "[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get();

	struct FState
	{
		TAtomic<int32> Calls{0};
		TAtomic<bool> bRemoved{false};
		FDelegateHandle Handle; // transport thread only
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	Thread->Post([Raw, State]()
	{
		State->Handle = Raw->AddPump([Raw, State](double) { ++State->Calls; Raw->MarkActive(); return true; });
	});
	REQUIRE(WaitUntil([&State]() { return State->Calls.Load() >= 3; }));
	Thread->Post([Raw, State]() { Raw->RemovePump(State->Handle); State->bRemoved = true; });
	REQUIRE(WaitUntil([&State]() { return State->bRemoved.Load(); }));
	FPlatformProcess::Sleep(0.02f);
	const int32 After = State->Calls.Load();
	FPlatformProcess::Sleep(0.1f);
	CHECK(State->Calls.Load() == After);
}

TEST_CASE("TransportThread::A 20 ms timer fires once and a cancelled timer never fires",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get();

	struct FState
	{
		TAtomic<int32> Fired{0};
		TAtomic<int32> CancelledFired{0};
		TAtomic<double> FiredAt{0.0};
		TAtomic<bool> bCancelIssued{false};
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	const double Start = FPlatformTime::Seconds();

	// Add and cancel in ONE transport-thread command: the timer cannot fire between them, however late the command
	// runs (a separate cancel command could lose the race on a slow device).
	Thread->Post([Raw, State]()
	{
		const FGrpcTimerHandle Cancelled = Raw->AddTimer(0.02, [State]() { ++State->CancelledFired; });
		Raw->CancelTimer(Cancelled);
		State->bCancelIssued = true;
	});
	Thread->AddTimer(0.02, [State]() { State->FiredAt = FPlatformTime::Seconds(); ++State->Fired; });

	REQUIRE(WaitUntil([&State]() { return State->Fired.Load() == 1; }));
	CHECK(State->bCancelIssued.Load());
	const double ElapsedMs = (State->FiredAt.Load() - Start) * 1000.0;
	CHECK(ElapsedMs >= 19.0);
	CHECK(ElapsedMs <= 2000.0); // loose: catches a timer that waits for the 1 s safety net twice, not device jitter

	FPlatformProcess::Sleep(0.15f);
	CHECK(State->Fired.Load() == 1);
	CHECK(State->CancelledFired.Load() == 0);
}

TEST_CASE("TransportThread::Execution context maps Post/AddTimer/IsCurrent to the thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();

	CHECK_FALSE(Context->IsCurrent());
	const TSharedRef<TAtomic<int32>> State = MakeShared<TAtomic<int32>>(0);
	Context->Post([State, Context]() { *State = Context->IsCurrent() ? 1 : -1; });
	REQUIRE(WaitUntil([&State]() { return State->Load() != 0; }));
	CHECK(State->Load() == 1);

	const TSharedRef<TAtomic<int32>> TimerFired = MakeShared<TAtomic<int32>>(0);
	Context->AddTimer(0.01, [TimerFired]() { ++(*TimerFired); });
	REQUIRE(WaitUntil([&TimerFired]() { return TimerFired->Load() == 1; }));
}

TEST_CASE("TransportThread::Stop runs queued commands, including ones they post",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());

	FGrpcTransportThread* Raw = Thread.Get(); // the commands must not own the last reference
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	TAtomic<int32> Ran{0};
	// A blocks until Stop was requested, then posts B and C, which must still run in the final drain.
	Thread->Post([&, Gate]()
	{
		FTestGate::Wait(Gate);
		Raw->Post([&]() { ++Ran; });
		++Ran;
	});
	Thread->Post([&]() { ++Ran; });
	Thread->Stop();
	Gate->Trigger();
	Thread.Reset(); // joins
	CHECK(Ran.Load() == 3);
}

TEST_CASE("TransportThread::Releasing the last reference joins the thread and Acquire starts a fresh one",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TWeakPtr<FGrpcTransportThread> Weak;
	TAtomic<uint32> FirstId{0};
	{
		TSharedPtr<FGrpcTransportThread> A = FGrpcTransportThread::Acquire();
		TSharedPtr<FGrpcTransportThread> B = FGrpcTransportThread::Acquire();
		REQUIRE(A.IsValid());
		CHECK(A == B); // one thread per process
		Weak = A;
		A->Post([&]() { FirstId = FPlatformTLS::GetCurrentThreadId(); });
		REQUIRE(WaitUntil([&]() { return FirstId.Load() != 0; }));
		A.Reset();
		CHECK(Weak.IsValid()); // still held by B
	}
	CHECK_FALSE(Weak.IsValid());

	TSharedPtr<FGrpcTransportThread> C = FGrpcTransportThread::Acquire();
	REQUIRE(C.IsValid());
	TAtomic<int32> Ran{0};
	C->Post([&]() { ++Ran; });
	REQUIRE(WaitUntil([&]() { return Ran.Load() == 1; }));
}

TEST_CASE("TransportThread::Releasing the last reference from a transport-thread command is safe",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TWeakPtr<FGrpcTransportThread> Weak;
	TAtomic<int32> Ran{0};
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		Weak = Thread;
		// The command owns a strong reference; once the test drops its own, the command's closure
		// destruction (on the transport thread) is the last release.
		Thread->Post([Held = Thread, Gate, &Ran]() mutable
		{
			FTestGate::Wait(Gate);
			++Ran;
		});
		Thread.Reset();
		Gate->Trigger();
	}
	REQUIRE(WaitUntil([&]() { return Ran.Load() == 1; }));
	CHECK(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 10.0));
	CHECK_FALSE(Weak.IsValid());

	// A fresh thread works afterwards.
	TSharedPtr<FGrpcTransportThread> Fresh = FGrpcTransportThread::Acquire();
	REQUIRE(Fresh.IsValid());
	TAtomic<int32> FreshRan{0};
	Fresh->Post([&]() { ++FreshRan; });
	CHECK(WaitUntil([&]() { return FreshRan.Load() == 1; }));
}

TEST_CASE("TransportThread::Commands behind the self-releasing command still post through the execution context",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TAtomic<int32> Posted{0};
	TAtomic<int32> TimerFired{0};
	TAtomic<int32> ZombieTimerValid{-1};
	TAtomic<int32> Zombie{0};
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		FGrpcTransportThread* Raw = Thread.Get();
		TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();
		// The closure of the first command holds the last reference: it is released on the transport
		// thread right after the command returns, before the second command runs (zombie phase).
		Thread->Post([Held = Thread, Gate]() mutable { FTestGate::Wait(Gate); });
		Thread->Post([Raw, Context, &Posted, &TimerFired, &ZombieTimerValid, &Zombie]()
		{
			Zombie = 1;
			TSharedRef<IGrpcExecutionContext> Fresh = Raw->AsExecutionContext(); // must not call AsShared
			Fresh->Post([&Posted]() { ++Posted; });
			Context->Post([&Posted]() { ++Posted; });
			// The thread is stopping (it could never fire): AddTimer is rejected with an invalid handle.
			ZombieTimerValid = Context->AddTimer(0.0, [&TimerFired]() { ++TimerFired; }).IsValid() ? 1 : 0;
		});
		Thread.Reset();
		Gate->Trigger();
	}
	CHECK(WaitUntil([&]() { return Posted.Load() == 2; }, 10.0));
	CHECK(Zombie.Load() == 1);
	CHECK(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 10.0));
	CHECK(ZombieTimerValid.Load() == 0);
	CHECK(TimerFired.Load() == 0);
}

TEST_CASE("TransportThread::A stale execution context is inert after the join and never matches a new thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<IGrpcExecutionContext> Old;
	{
		TSharedPtr<FGrpcTransportThread> First = FGrpcTransportThread::Acquire();
		REQUIRE(First.IsValid());
		Old = First->AsExecutionContext();
	}
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting()); // released + joined inline

	TSharedPtr<FGrpcTransportThread> Second = FGrpcTransportThread::Acquire();
	REQUIRE(Second.IsValid());
	TAtomic<int32> OldIsCurrent{-1};
	TAtomic<int32> NewIsCurrent{-1};
	TSharedRef<IGrpcExecutionContext> New = Second->AsExecutionContext();
	Second->Post([&]()
	{
		OldIsCurrent = Old->IsCurrent() ? 1 : 0;
		NewIsCurrent = New->IsCurrent() ? 1 : 0;
	});
	REQUIRE(WaitUntil([&]() { return NewIsCurrent.Load() != -1; }));
	CHECK(OldIsCurrent.Load() == 0);
	CHECK(NewIsCurrent.Load() == 1);

	// Post drops (logged), timers are not created.
	TAtomic<int32> Ran{0};
	Old->Post([&]() { ++Ran; });
	CHECK_FALSE(Old->AddTimer(0.0, [&]() { ++Ran; }).IsValid());
	FPlatformProcess::Sleep(0.1f);
	CHECK(Ran.Load() == 0);
}

TEST_CASE("TransportThread::WaitForAllInstancesStopped returns after the last reference is released on the transport thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		Thread->Post([Held = Thread, Gate]() mutable { FTestGate::Wait(Gate); });
		Thread.Reset();
		Gate->Trigger();
	}
	CHECK(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));
	CHECK_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
}

TEST_CASE("TransportThread::A last release on the transport thread starts no helper thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	// Regression: the deleter used to hand the join to the engine's async thread helper. That helper frees its own
	// FRunnableThread through a task-graph task, which runs inline on the helper itself when the task graph has
	// no workers: a self-join (EDEADLK and use-after-free on POSIX, a parked thread on Windows). The release must
	// start no thread at all; the exited transport thread is joined later by Acquire / the wait functions.
	{
		INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
		REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	}
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	TAtomic<int32> Ran{0};
	int32 AsyncIndexBefore = 0;
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		// Every engine async thread helper takes the next index for its name ("TAsync <n>").
		AsyncIndexBefore = FAsyncThreadIndex::GetNext();
		Thread->Post([Held = Thread, Gate, &Ran]() mutable
		{
			FTestGate::Wait(Gate);
			++Ran;
		});
		Thread.Reset();
		Gate->Trigger();
	}
	REQUIRE(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));
	CHECK(Ran.Load() == 1);
	const int32 AsyncIndexAfter = FAsyncThreadIndex::GetNext();
	CHECK(AsyncIndexAfter == AsyncIndexBefore + 1);

	int32 Lingering = 0;
	FThreadManager::Get().ForEachThread([&Lingering](uint32 ThreadId, FRunnableThread* Runnable)
	{
		if (Runnable && Runnable->GetThreadName() == TEXT("GrpcTransportThread"))
		{
			++Lingering;
		}
	});
	CHECK(Lingering == 0);
}

TEST_CASE("TransportThread::Concurrent Acquire and release never yields a dead thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	TAtomic<int32> Failures{0};
	TArray<TFuture<void>> Workers;
	UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorkers(Workers);
	for (int32 W = 0; W < 4; ++W)
	{
		Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([&Failures]()
		{
			for (int32 I = 0; I < 25; ++I)
			{
				TSharedPtr<FGrpcTransportThread> T = FGrpcTransportThread::Acquire();
				if (!T.IsValid())
				{
					++Failures;
					continue;
				}
				// Shared: a command that runs after a timed-out wait still holds the event.
				const UE::Grpc::Nghttp2::Test::FGateEventRef Ran = MakeShared<UE::Grpc::Nghttp2::Test::FGateEvent>();
				T->Post([Ran]() { Ran->Trigger(); });
				if (!Ran->Wait(5.0))
				{
					++Failures;
				}
			}
		}));
	}
	for (TFuture<void>& F : Workers)
	{
		REQUIRE(F.WaitFor(FTimespan::FromSeconds(60.0))); // bounded: a stuck worker fails instead of hanging
	}
	CHECK(Failures.Load() == 0);
}

TEST_CASE("TransportThread::Contexts survive the last release racing with concurrent Post",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	for (int32 Round = 0; Round < 50; ++Round)
	{
		REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();

		TAtomic<bool> bStop{false};
		TAtomic<int32> Started{0};
		TArray<TFuture<void>> Workers;
		// A failed REQUIRE below throws while the workers still loop on this round's stack state: stop and join them first.
		UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorkers(Workers, [&bStop]() { bStop = true; });
		for (int32 W = 0; W < 4; ++W)
		{
			Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([&]()
			{
				++Started;
				while (!bStop)
				{
					Context->Post([]() {});
				}
			}));
		}
		REQUIRE(WaitUntil([&]() { return Started.Load() == 4; }));

		// The last reference is released on the transport thread while the workers hammer Post.
		TAtomic<int32> Released{0};
		Thread->Post([Held = MoveTemp(Thread), &Released]() mutable
		{
			Held.Reset();
			++Released;
		});
		REQUIRE(WaitUntil([&]() { return Released.Load() == 1; }));
		REQUIRE(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 10.0));
		bStop = true;
		for (TFuture<void>& F : Workers)
		{
			REQUIRE(F.WaitFor(FTimespan::FromSeconds(30.0))); // bounded: a stuck worker fails instead of hanging
		}

		// Afterwards the context drops posts and is inert.
		TAtomic<int32> Late{0};
		Context->Post([&]() { ++Late; });
		CHECK_FALSE(Context->IsCurrent());
		CHECK_FALSE(Context->AddTimer(0.0, []() {}).IsValid());
		FPlatformProcess::Sleep(0.01f);
		CHECK(Late.Load() == 0);
	}
}

TEST_CASE("TransportThread::Once stopping, posts from other threads are refused and queued commands still run",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	// Regression (seen on a platform): posts from other threads were accepted until after the final drain, and each drain runs until
	// the queue is empty, so producers that kept posting kept a stopping thread alive. Declared before the thread: the
	// commands use them until the join.
	TAtomic<int32> Stage{0};
	TAtomic<int32> Ran{0};
	TAtomic<int32> Late{0};
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get();
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	// A blocks the thread until the stop was requested, then posts from the thread itself: that still runs.
	Thread->Post([&, Raw, Gate]()
	{
		Stage = 1;
		FTestGate::Wait(Gate);
		Raw->Post([&]() { ++Ran; });
		++Ran;
	});
	Thread->Post([&]() { ++Ran; }); // queued before the stop: runs
	REQUIRE(WaitUntil([&]() { return Stage.Load() == 1; }));

	Thread->Stop();
	TUniqueFunction<void()> LateCommand = [&Late]() { ++Late; };
	CHECK_FALSE(Raw->TryPost(LateCommand));
	CHECK(static_cast<bool>(LateCommand)); // a rejected command is left to the caller
	Thread->AsExecutionContext()->Post([&Late]() { ++Late; }); // dropped (logged)

	Gate->Trigger();
	Thread.Reset(); // joins
	CHECK(Ran.Load() == 3);
	CHECK(Late.Load() == 0);
}

TEST_CASE("TransportThread::A last release stops the thread while other threads keep posting faster than it runs commands",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	// A failure on a platform of "Contexts survive the last release racing with concurrent Post", made deterministic: each
	// command costs the thread about 100 us while 4 producers post one every 20 us, so the queue never empties while
	// they run. The thread must still stop: once it is stopping, their posts are refused.
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	struct FState
	{
		TAtomic<bool> bStop{false};
		TAtomic<int32> Posted{0};
		TAtomic<int32> Released{0};
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	const TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	// The gated command holds the last reference and releases it on the thread once the producers are running.
	Thread->Post([Held = MoveTemp(Thread), Gate, State]() mutable
	{
		FTestGate::Wait(Gate);
		Held.Reset();
		++State->Released;
	});

	TArray<TFuture<void>> Workers;
	UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorkers(Workers, [State]() { State->bStop = true; });
	for (int32 W = 0; W < 4; ++W)
	{
		Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([State, Context]()
		{
			while (!State->bStop)
			{
				Context->Post([State]()
				{
					// Cheap once the producers stopped, so the backlog drains quickly after a failure.
					const double End = FPlatformTime::Seconds() + 100e-6;
					while (!State->bStop && FPlatformTime::Seconds() < End)
					{
					}
				});
				++State->Posted;
				const double Next = FPlatformTime::Seconds() + 20e-6;
				while (FPlatformTime::Seconds() < Next)
				{
				}
			}
		}));
	}
	REQUIRE(WaitUntil([&]() { return State->Posted.Load() >= 100; }));
	Gate->Trigger();
	REQUIRE(WaitUntil([&]() { return State->Released.Load() == 1; }));
	CHECK(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 5.0));
	CHECK_FALSE(Context->IsCurrent());
}

TEST_CASE("TransportThread::Cancelling a timer that holds the last reference does not deadlock with a busy transport thread",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();

	// The transport thread keeps calling into the context (takes the context lock) for 2 s.
	TAtomic<bool> bSpinning{false};
	Thread->Post([Context, &bSpinning]()
	{
		bSpinning = true;
		const double End = FPlatformTime::Seconds() + 2.0;
		while (FPlatformTime::Seconds() < End)
		{
			(void)Context->IsCurrent();
		}
	});
	// The timer closure holds the last strong reference once the test drops its own.
	const FGrpcTimerHandle Handle = Context->AddTimer(60.0, [Held = Thread]() {});
	REQUIRE(Handle.IsValid());
	Thread.Reset();
	REQUIRE(WaitUntil([&]() { return bSpinning.Load(); }));

	// Cancelling from another thread destroys the closure: last release, delete + join on that thread.
	// Shared, not on the stack: the worker may still run after a failed REQUIRE below.
	const TSharedRef<TAtomic<bool>> bCancelled = MakeShared<TAtomic<bool>>(false);
	UE::Grpc::TestThreads::RunOnTestThread([Context, Handle, bCancelled]()
	{
		Context->CancelTimer(Handle);
		*bCancelled = true;
	});
	REQUIRE(WaitUntil([&]() { return bCancelled->Load(); }, 10.0));
	CHECK(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 10.0));
	CHECK_FALSE(Context->IsCurrent());
}

TEST_CASE("TransportThread::After an explicit Stop, AddTimer is rejected and rejected closures holding the last reference are safe",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<IGrpcExecutionContext> Context = Thread->AsExecutionContext();
	TAtomic<int32> Ran{0};
	Thread->Post([&]() { ++Ran; });
	REQUIRE(WaitUntil([&]() { return Ran.Load() == 1; }));

	Thread->Stop();
	CHECK_FALSE(Thread->AddTimer(0.0, [&]() { ++Ran; }).IsValid());
	CHECK_FALSE(Context->AddTimer(0.0, [&]() { ++Ran; }).IsValid());
	FGrpcTransportThread* Raw = Thread.Get();
	REQUIRE(WaitUntil([Raw]() { return Raw->HasRunFinished(); })); // Run() has drained and returned

	// The old context is still alive (Thread is held), so only bRunning and the thread id gate IsCurrent.
	// Ask from a command on a fresh transport thread: it must not match the stopped thread's context.
	{
		TSharedPtr<FGrpcTransportThread> Fresh = FGrpcTransportThread::Acquire();
		REQUIRE(Fresh.IsValid());
		REQUIRE(Fresh != Thread); // the stopped instance is never handed out again
		TSharedRef<IGrpcExecutionContext> FreshContext = Fresh->AsExecutionContext();
		TAtomic<int32> OldIsCurrent{-1};
		TAtomic<int32> FreshIsCurrent{-1};
		Fresh->Post([&]()
		{
			OldIsCurrent = Context->IsCurrent() ? 1 : 0;
			FreshIsCurrent = FreshContext->IsCurrent() ? 1 : 0;
		});
		REQUIRE(WaitUntil([&]() { return FreshIsCurrent.Load() != -1; }));
		INFO("Old thread id " << Thread->GetThreadId() << ", fresh thread id " << Fresh->GetThreadId());
		CHECK(OldIsCurrent.Load() == 0);
		CHECK(FreshIsCurrent.Load() == 1);
	} // joins the fresh thread
	CHECK_FALSE(Context->IsCurrent());

	// Rejected closures own the last reference: they are destroyed outside the context lock, so the
	// delete + join on this thread completes.
	TSharedPtr<FGrpcTransportThread> Second = Thread;
	CHECK_FALSE(Context->AddTimer(0.0, [Held = MoveTemp(Second)]() {}).IsValid());
	// Shared, not on the stack: the worker may still run after a failed REQUIRE below.
	const TSharedRef<TAtomic<bool>> bPosted = MakeShared<TAtomic<bool>>(false);
	UE::Grpc::TestThreads::RunOnTestThread([Context, Held = MoveTemp(Thread), bPosted]() mutable
	{
		Context->Post([Inner = MoveTemp(Held)]() {});
		*bPosted = true;
	});
	REQUIRE(WaitUntil([&]() { return bPosted->Load(); }, 10.0));
	CHECK(WaitUntil([&]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }, 10.0));
	CHECK(Ran.Load() == 1);
}

TEST_CASE("TransportThread::Raw Post of a closure holding the last reference after an explicit Stop is safe",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FGrpcTransportThread* Raw = Thread.Get();
	Thread->Stop();
	REQUIRE(WaitUntil([Raw]() { return Raw->HasRunFinished(); })); // Run() has drained and returned

	// No context exists, so the liveness block dies with the thread. The rejected closure owns the last
	// reference: destroying it inside Post deletes and joins the thread inline on this thread, and Post
	// must not touch the object afterwards.
	Raw->Post([Held = MoveTemp(Thread)]() {});
	CHECK_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
}

TEST_CASE("TransportThread::ShouldUseTransportThread resolves policy, console variable and command line",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	const EGrpcThreadPolicy GameP = EGrpcThreadPolicy::GameThread;
	const EGrpcThreadPolicy TransP = EGrpcThreadPolicy::TransportThread;

	// Default (-1): channel policy decides.
	CHECK_FALSE(ShouldUseTransportThread(GameP, TEXT(""), true, -1));
	CHECK(ShouldUseTransportThread(TransP, TEXT(""), true, -1));
	// Console variable forces.
	CHECK_FALSE(ShouldUseTransportThread(TransP, TEXT(""), true, 0));
	CHECK(ShouldUseTransportThread(GameP, TEXT(""), true, 1));
	// Command line forces and beats the console variable.
	CHECK_FALSE(ShouldUseTransportThread(TransP, TEXT("-GrpcTransportThread=0"), true, -1));
	CHECK(ShouldUseTransportThread(GameP, TEXT("-GrpcTransportThread=1"), true, -1));
	CHECK(ShouldUseTransportThread(GameP, TEXT("-Foo -GrpcTransportThread=1 -Bar"), true, 0));
	CHECK_FALSE(ShouldUseTransportThread(TransP, TEXT("-GrpcTransportThread=0"), true, 1));
	// Unrelated command line does not interfere.
	CHECK(ShouldUseTransportThread(GameP, TEXT("-Other=0"), true, 1));
	// No multithreading: always false.
	CHECK_FALSE(ShouldUseTransportThread(TransP, TEXT("-GrpcTransportThread=1"), false, 1));
	CHECK_FALSE(ShouldUseTransportThread(TransP, TEXT(""), false, -1));
}

TEST_CASE("TransportThread::Without a socket readiness wait the TransportThread policy stays TransportThread (polling loop)",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	const EGrpcThreadPolicy GameP = EGrpcThreadPolicy::GameThread;
	const EGrpcThreadPolicy TransP = EGrpcThreadPolicy::TransportThread;

	// Pure decision. No readiness wait (a platform without poll()/select()): the policy keeps TransportThread (it polls), with its own reason.
	FTransportThreadDecision Decision = ResolveTransportThread(TransP, TEXT(""), true, -1, false);
	CHECK(Decision.bUseTransportThread);
	CHECK(Decision.Reason == ETransportThreadReason::PolicyPolling);
	CHECK_FALSE(ResolveTransportThread(GameP, TEXT(""), true, -1, false).bUseTransportThread);
	// The console variable and the switch still force either mode there.
	Decision = ResolveTransportThread(TransP, TEXT(""), true, 1, false);
	CHECK(Decision.bUseTransportThread);
	CHECK(Decision.Reason == ETransportThreadReason::ConsoleVariable);
	Decision = ResolveTransportThread(GameP, TEXT("-GrpcTransportThread=1"), true, -1, false);
	CHECK(Decision.bUseTransportThread);
	CHECK(Decision.Reason == ETransportThreadReason::CommandLine);
	CHECK_FALSE(ResolveTransportThread(TransP, TEXT("-GrpcTransportThread=0"), true, 1, false).bUseTransportThread);
	CHECK_FALSE(ResolveTransportThread(TransP, TEXT(""), true, 0, false).bUseTransportThread); // Grpc.TransportThread=0
	CHECK_FALSE(ResolveTransportThread(TransP, TEXT("-GrpcTransportThread=1"), false, 1, false).bUseTransportThread);
	CHECK(ResolveTransportThread(TransP, TEXT(""), false, -1, false).Reason == ETransportThreadReason::NoMultithreading);
	// With the readiness wait the policy decides.
	Decision = ResolveTransportThread(TransP, TEXT(""), true, -1, true);
	CHECK(Decision.bUseTransportThread);
	CHECK(Decision.Reason == ETransportThreadReason::Policy);

	// The polling interval clamps to 1-50 ms (NaN: the platform default).
	CHECK(ClampPollIntervalMs(0.0) == 1.0);
	CHECK(ClampPollIntervalMs(-3.0) == 1.0);
	CHECK(ClampPollIntervalMs(5.0) == 5.0);
	CHECK(ClampPollIntervalMs(500.0) == 50.0);
	CHECK(ClampPollIntervalMs(std::numeric_limits<double>::quiet_NaN()) == FGrpcTransportThread::DefaultPollIntervalMs);

	// End to end through the seam: a default-policy transport on a platform without the readiness wait.
	SetPlatformHasSocketWaitOverrideForTesting(false);
	ON_SCOPE_EXIT { SetPlatformHasSocketWaitOverrideForTesting(TOptional<bool>()); };
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Grpc.TransportThread"));
	REQUIRE(CVar != nullptr);
	const bool bExpected = ResolveTransportThread(FGrpcConnectionPolicy().ThreadPolicy, FCommandLine::Get(),
		FPlatformProcess::SupportsMultithreading(), CVar->GetInt(), false).bUseTransportThread;
	int32 ThreadSwitch = 0;
	if (!FParse::Value(FCommandLine::Get(), TEXT("GrpcTransportThread="), ThreadSwitch) && CVar->GetInt() < 0)
	{
		CHECK(bExpected == FPlatformProcess::SupportsMultithreading()); // nothing forces it in this process: TransportThread
	}
	CHECK(ShouldUseTransportThread(FGrpcConnectionPolicy().ThreadPolicy) == bExpected);
	CHECK(UE::Grpc::Nghttp2::Test::IsTransportThreadProcess() == bExpected); // the harness follows the product
	{
		Test::FTransportThreadStopCheck StopCheck;
		TSharedPtr<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(FGrpcConnectionPolicy());
		CHECK(Transport->GetThreadPolicy() == (bExpected ? TransP : GameP));
		Transport.Reset();
	}
}

TEST_CASE("TransportThread::A TransportThread-policy transport pumps on the transport thread and shuts down cleanly",
	"[GrpcCoreNghttp2][TransportThread][MustPass]")
{
	INFO("A previous test leaked a reference to the transport thread (a holder is still alive)");
	REQUIRE_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
	{
		// Host level: a registered pump runs on the transport thread, and removal stops it.
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		TSharedRef<IGrpcPumpHost> Host = MakeTransportThreadPumpHost(Thread.ToSharedRef());
		TAtomic<int32> OnThread{0};
		TAtomic<int32> OffThread{0};
		const FDelegateHandle Handle = Host->AddPump([&](double) { (Host->IsCurrent() ? OnThread : OffThread)++; return true; });
		REQUIRE(WaitUntil([&]() { return OnThread.Load() >= 2; }));
		CHECK(OffThread.Load() == 0);
		CHECK_FALSE(Host->IsCurrent());
		Host->RemovePump(Handle);
		TAtomic<bool> bSynced{false};
		Host->Post([&]() { bSynced = true; });
		REQUIRE(WaitUntil([&]() { return bSynced.Load(); }));
		const int32 After = OnThread.Load();
		FPlatformProcess::Sleep(0.1f);
		CHECK(OnThread.Load() == After);
	}
	CHECK(WaitUntil([]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }));

	// Transport level: policy TransportThread (no command-line override) selects the transport thread.
	if (ShouldUseTransportThread(EGrpcThreadPolicy::TransportThread))
	{
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		TSharedPtr<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
		CHECK(Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
		CHECK(FGrpcTransportThread::HasLiveInstanceForTesting());
		Transport.Reset();
		CHECK(WaitUntil([]() { return !FGrpcTransportThread::HasLiveInstanceForTesting(); }));
	}
}
