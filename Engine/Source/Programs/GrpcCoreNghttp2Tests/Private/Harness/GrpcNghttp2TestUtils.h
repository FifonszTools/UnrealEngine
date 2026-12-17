// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Shared helpers + a one-call fixture for the nghttp2 in-memory backend tests.
//
// Each test builds an FNghttp2Harness: it creates the duplex pipe, a server-side nghttp2 session
// (FTestGrpcServer) wired to the pipe, an FNghttp2Transport whose byte-transport factory is overridden
// to hand out the in-memory client transport, and an FGrpcChannel over that transport. From there a
// generated FEchoServiceStub drives real RPCs.
//
// MODES: the whole binary runs in one mode per process.
//   GameThread mode (-GrpcTransportThread=0, or a test that asks for EGrpcThreadPolicy::GameThread explicitly
//     when the process does not force a mode): the transport and its connections pump on the FTSTicker. Every event (connect,
//     send, server response, recv, call-layer delegate, TFuture resolution) advances by ticking it; each tick
//     also pumps the server (via FInMemoryByteTransport::Tick).
//   TransportThread mode (default, because FGrpcConnectionPolicy::ThreadPolicy defaults to TransportThread, also on
//     a platform without a socket readiness wait, where the transport thread runs its polling loop;
//     -GrpcTransportThread=1 forces it; resolved by ShouldUseTransportThread): the transport, its connections, the in-memory byte transport and the
//     test server run on the transport thread; game-thread completions arrive through the game-thread context.
//     The harness runs the transport thread in LOCKSTEP with the test (FTransportThreadLockstep):
//       * Clock: the transport-thread host reads a virtual test clock (EnableTransportThreadTestClock) that
//         advances only by the tick deltas, exactly like the game-thread host's virtual clock. Keepalive,
//         idle-timeout, connect-timeout and reconnect-backoff timers therefore see the same synthetic time in
//         both modes, and the tests keep their tolerances.
//       * TickOnce(Delta): advance the test clock by Delta, run one full transport-thread loop pass (every
//         transport and connection pump once, after any queued command), then tick the core ticker
//         (game-thread completions, game-thread deadlines). That is the TransportThread counterpart of one
//         GameThread tick. The transport thread still runs on its own between ticks (real concurrency); only
//         time-based transport work waits for the ticks.
// PumpUntil() ticks until a predicate holds or a budget is hit (mirrors GrpcCoreTests' PumpTickerUntil).

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "HAL/CriticalSection.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcExecutionContextInternal.h"
#include "GrpcCore/GrpcFraming.h"
#include "GrpcCore/IGrpcTransport.h"

#include "ByteTransport/IGrpcByteTransport.h"
#include "Nghttp2/Nghttp2Transport.h"
#include "Threading/GrpcPumpHost.h"
#include "Threading/GrpcTransportSettings.h"
#include "Threading/GrpcTransportThread.h"

#include "Harness/InMemoryBytePipe.h"
#include "Harness/InMemoryByteTransport.h"
#include "Harness/TestGrpcServer.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

namespace UE::Grpc::Nghttp2::Test
{

// True when transports created with the default FGrpcConnectionPolicy run in TransportThread mode in this
// process: the product default is TransportThread (on every platform, polling loop where there is no socket
// readiness wait); -GrpcTransportThread=0 / Grpc.TransportThread=0 or no multithreading select GameThread.
inline bool IsTransportThreadProcess()
{
	return ShouldUseTransportThread(FGrpcConnectionPolicy().ThreadPolicy);
}

// The EGrpcThreadPolicy a transport created with the default policy reports in this process.
inline EGrpcThreadPolicy GetDefaultTransportThreadPolicy()
{
	return IsTransportThreadProcess() ? EGrpcThreadPolicy::TransportThread : EGrpcThreadPolicy::GameThread;
}

// A policy for a test (or section) that must run in GameThread mode. The default policy is TransportThread, so a
// GameThread section must ask for it explicitly, and REQUIRE that it got it (see IsGameThreadModeAvailable).
inline FGrpcConnectionPolicy MakeGameThreadTestPolicy()
{
	FGrpcConnectionPolicy Policy;
	Policy.ThreadPolicy = EGrpcThreadPolicy::GameThread;
	return Policy;
}

// False when the process forces TransportThread mode (-GrpcTransportThread=1 or Grpc.TransportThread=1): an explicit
// GameThread policy is then not honored, and a GameThread-only test must SKIP.
inline bool IsGameThreadModeAvailable()
{
	return !ShouldUseTransportThread(EGrpcThreadPolicy::GameThread);
}

// False when the process forces GameThread mode (-GrpcTransportThread=0, the console variable, or no multithreading).
inline bool IsTransportThreadModeAvailable()
{
	return ShouldUseTransportThread(EGrpcThreadPolicy::TransportThread);
}

// Silences a log category below Fatal for a scope, then restores its verbosity: for a test that triggers an Error log
// on purpose (the product keeps logging it at Error). Horde marks a step failed on any "Error:" line in the log, even
// when every test passes. Keep the scope to the deliberate failure.
class FScopedLogSuppression
{
public:
	explicit FScopedLogSuppression(FLogCategoryBase& InCategory)
		: Category(InCategory)
		, PreviousVerbosity(InCategory.GetVerbosity())
	{
		Category.SetVerbosity(ELogVerbosity::Fatal);
	}
	~FScopedLogSuppression()
	{
		Category.SetVerbosity(PreviousVerbosity);
	}
	UE_NONCOPYABLE(FScopedLogSuppression);

private:
	FLogCategoryBase& Category;
	ELogVerbosity::Type PreviousVerbosity;
};

// A byte transport whose connect attempt always fails (the first Tick reports an error).
class FFailingByteTransport : public IGrpcByteTransport
{
public:
	virtual void Connect(const FString&, uint16, const FString&) override { State = EGrpcByteConnState::Connecting; }
	virtual FGrpcByteResult Tick() override
	{
		State = EGrpcByteConnState::Failed;
		return FGrpcByteResult::MakeError(TEXT("injected connect failure"));
	}
	virtual FGrpcByteResult Write(TArrayView<const uint8>) override { return FGrpcByteResult::Closed(); }
	virtual FGrpcByteResult Read(TArrayView<uint8>) override { return FGrpcByteResult::Closed(); }
	virtual void Close() override { State = EGrpcByteConnState::Closed; }
	virtual EGrpcByteConnState GetState() const override { return State; }
	virtual FString GetNegotiatedAlpn() const override { return FString(); }

private:
	EGrpcByteConnState State = EGrpcByteConnState::Idle;
};

// Records every log line (category, verbosity, message) written while it is alive, from any thread. Count flushes
// the global log first so lines logged on the transport thread are visible.
class FScopedLogCapture : public FOutputDevice
{
public:
	struct FEntry
	{
		FName Category;
		ELogVerbosity::Type Verbosity;
		FString Message;
	};

	FScopedLogCapture() { GLog->AddOutputDevice(this); }
	~FScopedLogCapture() { GLog->RemoveOutputDevice(this); }
	UE_NONCOPYABLE(FScopedLogCapture);

	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }
	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		FScopeLock Lock(&Mutex);
		Entries.Add({ Category, Verbosity, FString(Message) });
	}

	// Number of entries in Category at Verbosity whose message contains Substring.
	int32 Count(FName Category, ELogVerbosity::Type Verbosity, const TCHAR* Substring)
	{
		GLog->Flush();
		FScopeLock Lock(&Mutex);
		int32 Result = 0;
		for (const FEntry& Entry : Entries)
		{
			Result += (Entry.Category == Category && Entry.Verbosity == Verbosity && Entry.Message.Contains(Substring)) ? 1 : 0;
		}
		return Result;
	}

private:
	FCriticalSection Mutex;
	TArray<FEntry> Entries;
};

// Runs Fn on Thread and waits for it (bounded). Returns false on timeout or when the thread refused the command
// (stopped). Fn may capture the caller's stack: on timeout the waiter marks the command abandoned under a lock, so a
// command that runs later skips Fn, and a timeout racing a running Fn waits until Fn returns. Never call it on the
// transport thread itself.
inline bool RunOnTransportThreadAndWait(FGrpcTransportThread& Thread, TFunction<void()> Fn, double TimeoutSeconds = 10.0)
{
	struct FState
	{
		FCriticalSection Lock;
		bool bAbandoned = false; // guarded by Lock
		std::atomic<bool> bDone{false};
	};
	const TSharedRef<FState> State = MakeShared<FState>();
	TUniqueFunction<void()> Command = [Fn = MoveTemp(Fn), State]()
	{
		FScopeLock Lock(&State->Lock);
		if (!State->bAbandoned)
		{
			Fn();
			State->bDone.store(true);
		}
	};
	if (!Thread.TryPost(Command))
	{
		return false;
	}
	const double End = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!State->bDone.load())
	{
		if (FPlatformTime::Seconds() > End)
		{
			FScopeLock Lock(&State->Lock);
			State->bAbandoned = true;
			return State->bDone.load();
		}
		FPlatformProcess::Sleep(0.0005f);
	}
	return true;
}

namespace LockstepDetail
{
	// Game thread only. Users > 0 while at least one FTransportThreadLockstep is alive.
	struct FLockstepState
	{
		int32 Users = 0;
		TWeakPtr<FGrpcTransportThread> Thread;
		// Set by the first RunTransportThreadPass timeout: later passes return at once, so a stuck transport thread
		// fails the test once instead of costing every tick the full timeout. Cleared when the last lockstep ends.
		bool bBroken = false;
	};

	inline FLockstepState& GetLockstepState()
	{
		static FLockstepState State;
		return State;
	}
}

// True while a lockstep scope is alive (TickOnce then drives the transport thread too).
inline bool IsTransportThreadLockstepActive()
{
	return LockstepDetail::GetLockstepState().Users > 0;
}

// Runs one full transport-thread loop pass and waits for it (bounded): a command adds a one-shot pump, which
// runs after every pump registered before it in the same pass (pumps run in registration order), so when it
// fires every transport and connection pump has run once, after any command queued before this call. Returns
// false when no lockstep thread exists or it refused the command (stopped). A timed-out wait (a test holds the
// thread) is reported as a test failure (FAIL_CHECK) and also returns false. Game thread only.
inline bool RunTransportThreadPass(double TimeoutSeconds = 10.0)
{
	LockstepDetail::FLockstepState& State = LockstepDetail::GetLockstepState();
	TSharedPtr<FGrpcTransportThread> Thread = State.Thread.Pin();
	if (!Thread.IsValid() || State.bBroken)
	{
		return false;
	}
	TSharedRef<std::atomic<bool>> bPassDone = MakeShared<std::atomic<bool>>(false);
	FGrpcTransportThread* Raw = Thread.Get(); // the command runs on that thread, so the object is alive there
	TUniqueFunction<void()> Command = [Raw, bPassDone]()
	{
		Raw->AddPump([bPassDone](double /*Now*/)
		{
			bPassDone->store(true);
			return false; // one-shot
		});
	};
	if (!Thread->TryPost(Command))
	{
		return false;
	}
	const double End = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!bPassDone->load())
	{
		// A command accepted by the final drain of a stopping thread adds a pump that never runs.
		if (Thread->HasRunFinished())
		{
			return bPassDone->load();
		}
		if (FPlatformTime::Seconds() > End)
		{
			if (!bPassDone->load())
			{
				State.bBroken = true;
				FAIL_CHECK("The transport thread did not finish a lockstep pass in time (stuck or held); later passes are skipped");
			}
			return bPassDone->load();
		}
		FPlatformProcess::YieldThread();
	}
	return true;
}

// TransportThread mode: runs one transport-thread pass with no clock change, so a test can observe what
// GameThread mode does synchronously (a call's StartStream ran, a connection was created). No-op otherwise.
inline void FlushTransportThread()
{
	if (IsTransportThreadLockstepActive())
	{
		RunTransportThreadPass();
	}
}

// Scope that puts a transport in lockstep with the test (see the header comment). In both modes it enables the
// game-thread test clock (FScopedGameThreadTestClock): game-thread deadlines and the GameThread pump host clock
// follow the synthetic tick deltas (production follows the wall clock). For a TransportThread-mode transport it
// also enables the transport-thread test clock and records the thread TickOnce drives. FNghttp2Harness owns one;
// tests that build a transport without the harness create their own. Game thread only. Nests.
class FTransportThreadLockstep
{
public:
	explicit FTransportThreadLockstep(const IGrpcTransport& Transport)
	{
		if (Transport.GetThreadPolicy() != EGrpcThreadPolicy::TransportThread)
		{
			return;
		}
		bEnabled = true;
		LockstepDetail::FLockstepState& State = LockstepDetail::GetLockstepState();
		++State.Users;
		// The running singleton, which the transport holds (Acquire hands out the existing thread).
		State.Thread = FGrpcTransportThread::Acquire();
		EnableTransportThreadTestClock();
	}

	~FTransportThreadLockstep()
	{
		if (!bEnabled)
		{
			return;
		}
		DisableTransportThreadTestClock();
		LockstepDetail::FLockstepState& State = LockstepDetail::GetLockstepState();
		if (--State.Users == 0)
		{
			State.Thread.Reset();
			State.bBroken = false;
		}
	}

	bool IsEnabled() const { return bEnabled; }

	FTransportThreadLockstep(const FTransportThreadLockstep&) = delete;
	FTransportThreadLockstep& operator=(const FTransportThreadLockstep&) = delete;

private:
	FScopedGameThreadTestClock GameThreadTestClock;
	bool bEnabled = false;
};

// For tests that create a transport without FNghttp2Harness. Declare it BEFORE the transport: on destruction (after
// the transport is gone) it waits for the transport thread to stop, as the harness does, so the next test starts
// with no live thread. In TransportThread mode a released transport's connections shut down in a transport-thread
// command that still holds the thread for a moment. No-op when no transport thread is alive.
class FTransportThreadStopCheck
{
public:
	FTransportThreadStopCheck() = default;
	~FTransportThreadStopCheck()
	{
		const bool bTransportThreadStopped = FGrpcTransportThread::WaitForAllInstancesStopped(10.0);
		CHECK(bTransportThreadStopped);
	}

	FTransportThreadStopCheck(const FTransportThreadStopCheck&) = delete;
	FTransportThreadStopCheck& operator=(const FTransportThreadStopCheck&) = delete;
};

// Pooled event shared between FTestGate and the gated commands. Commands capture the shared reference by value,
// so the last reference (the test scope or a still-queued command) returns the event to the pool, never earlier.
class FGateEvent
{
public:
	FGateEvent() : Event(FPlatformProcess::GetSynchEventFromPool(true)) {}
	~FGateEvent() { FPlatformProcess::ReturnSynchEventToPool(Event); }

	void Trigger() const { Event->Trigger(); }

	// Bounded wait for the gated command: a failing test must not hang the run.
	bool Wait(double TimeoutSeconds = 10.0) const { return Event->Wait(FTimespan::FromSeconds(TimeoutSeconds)); }

	FGateEvent(const FGateEvent&) = delete;
	FGateEvent& operator=(const FGateEvent&) = delete;

private:
	FEvent* Event;
};

using FGateEventRef = TSharedRef<FGateEvent>;

// Gate for a command that blocks the transport thread until the test releases it. The command captures Get() by
// value and calls Wait() (bounded). The destructor triggers the gate, so a REQUIRE that throws before the test's
// own Trigger() cannot leave the transport thread blocked. It does not return the event itself: a command that
// has not run yet still holds a reference, and the last reference returns the event to the pool.
class FTestGate
{
public:
	FTestGate() : Event(MakeShared<FGateEvent>()) {}
	~FTestGate() { Event->Trigger(); }

	// The shared event; capture it by value in gated commands.
	FGateEventRef Get() const { return Event; }
	void Trigger() const { Event->Trigger(); }

	static bool Wait(const FGateEventRef& Gate, double TimeoutSeconds = 10.0) { return Gate->Wait(TimeoutSeconds); }

	FTestGate(const FTestGate&) = delete;
	FTestGate& operator=(const FTestGate&) = delete;

private:
	FGateEventRef Event;
};

// TransportThread mode: holds the lockstep transport thread inside a blocking command until Release() (or
// destruction), so commands posted meanwhile run back to back in one drain before any pump, the way GameThread
// mode runs calls issued without ticking in between. No-op otherwise. Game thread only.
class FTransportThreadHold
{
public:
	FTransportThreadHold()
	{
		TSharedPtr<FGrpcTransportThread> Thread = LockstepDetail::GetLockstepState().Thread.Pin();
		if (!IsTransportThreadLockstepActive() || !Thread.IsValid())
		{
			return;
		}
		Gate = FPlatformProcess::GetSynchEventFromPool(true);
		FEvent* LocalGate = Gate;
		TSharedRef<std::atomic<int32>> LocalStage = Stage;
		TUniqueFunction<void()> Command = [LocalGate, LocalStage]()
		{
			LocalStage->store(1);
			LocalGate->Wait(FTimespan::FromSeconds(30.0)); // bounded: a failing test must not hang the run
			LocalStage->store(2);
		};
		if (!Thread->TryPost(Command))
		{
			FPlatformProcess::ReturnSynchEventToPool(Gate);
			Gate = nullptr;
			return;
		}
		const double End = FPlatformTime::Seconds() + 10.0;
		while (Stage->load() == 0 && FPlatformTime::Seconds() < End)
		{
			FPlatformProcess::YieldThread();
		}
	}

	~FTransportThreadHold() { Release(); }

	void Release()
	{
		if (Gate == nullptr)
		{
			return;
		}
		Gate->Trigger();
		const double End = FPlatformTime::Seconds() + 10.0;
		while (Stage->load() == 1 && FPlatformTime::Seconds() < End)
		{
			FPlatformProcess::YieldThread();
		}
		if (Stage->load() == 2)
		{
			FPlatformProcess::ReturnSynchEventToPool(Gate);
		}
		// Otherwise the command still uses the event (never ran or still waiting): leak it.
		Gate = nullptr;
	}

	FTransportThreadHold(const FTransportThreadHold&) = delete;
	FTransportThreadHold& operator=(const FTransportThreadHold&) = delete;

private:
	FEvent* Gate = nullptr;
	TSharedRef<std::atomic<int32>> Stage = MakeShared<std::atomic<int32>>(0);
};

// One tick. GameThread mode: advances the FTSTicker once (the connection pump runs there; it pulls
// byte-transport->Tick, which pumps the server, then PumpSend/PumpRecv, then the call-layer delegates resolve).
// TransportThread lockstep: advances the transport-thread test clock by DeltaSeconds and runs one transport-thread
// pass first, then ticks the FTSTicker (game-thread completions and deadlines).
inline void TickOnce(float DeltaSeconds = 0.01f)
{
	if (IsTransportThreadLockstepActive())
	{
		AdvanceTransportThreadTestClock(DeltaSeconds);
		RunTransportThreadPass();
	}
	FTSTicker::GetCoreTicker().Tick(DeltaSeconds);
}

// Ticks until Predicate() is true or MaxTicks is reached. Returns the final predicate value. A generous
// budget covers the deepest sequence (connect -> request flush -> server dispatch -> N responses ->
// trailers -> call-layer resolution), each a tick or two apart.
inline bool PumpUntil(TFunctionRef<bool()> Predicate, int32 MaxTicks = 256)
{
	for (int32 Tick = 0; Tick < MaxTicks; ++Tick)
	{
		if (Predicate())
		{
			return true;
		}
		TickOnce();
	}
	return Predicate();
}

template <typename T>
bool PumpUntilReady(const TFuture<T>& Future, int32 MaxTicks = 256)
{
	return PumpUntil([&Future]() { return Future.IsReady(); }, MaxTicks);
}

// For tests that drive the transport thread themselves (worker threads, gates, waits on the transport thread):
// progress takes wall-clock time. Ticks the core ticker (game-thread completions and deadlines) with a short
// sleep between ticks until Predicate() is true or TimeoutSeconds passes. Under lockstep each tick also advances
// the transport-thread test clock by the same delta (as TickOnce does) but does NOT wait for a transport-thread
// pass, so it never blocks on a thread the test is holding. The delta is the real time elapsed since the previous
// tick, capped at 10 ms: virtual time never runs ahead of the wall clock, so a transport-thread timer (keepalive,
// a transport-thread deadline) cannot fire before the work it races had real time to happen.
inline bool PumpUntilWallClock(TFunctionRef<bool()> Predicate, double TimeoutSeconds = 10.0)
{
	constexpr double MaxDeltaSeconds = 0.01;
	const double End = FPlatformTime::Seconds() + TimeoutSeconds;
	double LastTick = FPlatformTime::Seconds();
	while (!Predicate())
	{
		const double Now = FPlatformTime::Seconds();
		if (Now > End)
		{
			return Predicate();
		}
		const float DeltaSeconds = (float)FMath::Clamp(Now - LastTick, 0.0, MaxDeltaSeconds);
		LastTick = Now;
		if (IsTransportThreadLockstepActive() && DeltaSeconds > 0.0f)
		{
			AdvanceTransportThreadTestClock(DeltaSeconds);
		}
		FTSTicker::GetCoreTicker().Tick(DeltaSeconds);
		FPlatformProcess::Sleep(0.0005f);
	}
	return true;
}

// gRPC framing helpers shared by the tests / server handlers.
template <typename T>
TArray<uint8> Frame(const T& Message)
{
	TArray<uint8> Payload;
	Message.SerializeToArray(Payload);
	TArray<uint8> Out;
	UE::Grpc::EncodeFrame(MakeArrayView(Payload.GetData(), Payload.Num()), /*bCompressed*/ false, Out);
	return Out;
}

template <typename T>
bool ParseUnframed(const TArray<uint8>& Payload, T& Out)
{
	return Out.ParseFromArray(Payload);
}

// The full in-memory backend fixture. Construct one per test; it keeps the pipe/server/transport/channel
// alive. Register server handlers via Server before issuing RPCs through Channel.
//
// TransportThread mode (policy ThreadPolicy = TransportThread, or the process forces it): the transport
// creates connections, and so calls the byte-transport factory below, on the transport thread; the in-memory
// byte transport then pumps the server there too. The harness state the factory touches is locked, the
// connection counter is atomic and the server's public members are locked, so tests may read them from the
// game thread. Handlers run on the transport thread. The harness owns an FTransportThreadLockstep, so TickOnce /
// PumpUntil drive the transport thread as described in the header comment.
class FNghttp2Harness
{
public:
	FNghttp2Harness() : FNghttp2Harness(FGrpcConnectionPolicy()) {}

	// InServerMaxConcurrentStreams is the SETTINGS_MAX_CONCURRENT_STREAMS every server (current + future)
	// advertises; a low value drives client subchannel-pool growth.
	explicit FNghttp2Harness(const FGrpcConnectionPolicy& InPolicy, int32 InServerMaxConcurrentStreams = 100, bool bInServerAutoPingAck = true)
		: ServerMaxConcurrentStreams(InServerMaxConcurrentStreams)
		, bServerAutoPingAck(bInServerAutoPingAck)
	{
		// Eagerly create the first pipe + server so single-connection tests can register handlers via
		// `Harness.Server->SetHandler(...)` before the first RPC. Subsequent connections (idle-recreate,
		// GOAWAY reconnect, pool growth) get a FRESH pipe + server from the factory.
		Pipes.Add(MakeShared<FInMemoryBytePipe>());
		Servers.Add(FTestGrpcServer::Create(Pipes[0].ToSharedRef(), ServerMaxConcurrentStreams, bServerAutoPingAck));
		Server = Servers[0]; // back-compat: single-connection tests use Harness.Server->SetHandler(...)

		Transport = FNghttp2Transport::Create(InPolicy);
		bTransportThreadMode = Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread;

		// Runs on the owning thread of the transport (the transport thread in TransportThread mode).
		Transport->SetByteTransportFactory(
			[this](const FString& /*Host*/, uint16 /*Port*/, const FString& /*Authority*/)
				-> TSharedRef<IGrpcByteTransport>
			{
				const int32 Index = ConnectionsCreated.fetch_add(1);
				FScopeLock Lock(&Mutex);
				TSharedRef<FInMemoryBytePipe> P = (Index == 0)
					? Pipes[0].ToSharedRef()
					: MakeShared<FInMemoryBytePipe>();
				TSharedRef<FTestGrpcServer> S = (Index == 0)
					? Servers[0].ToSharedRef()
					: FTestGrpcServer::Create(P, ServerMaxConcurrentStreams, bServerAutoPingAck);
				if (Index != 0)
				{
					ApplyHandlers(S);
					ApplyPipeAndServerOptions(P, S);
					Pipes.Add(P);
					Servers.Add(S);
				}
				return MakeShared<FInMemoryByteTransport>(P, S);
			});

		Channel = FGrpcChannel::CreateWithTransport(TEXT("nghttp2.test"), Transport.ToSharedRef());
		Lockstep = MakeUnique<FTransportThreadLockstep>(*Transport);
	}

	// Release the transport (whose factory captures this harness) before the pipes and servers. In
	// TransportThread mode the connections shut down in a transport-thread command that holds the thread,
	// so wait for the thread to stop (it does once nothing else holds it) to keep tests independent. A
	// thread still held after 10 s (a leak) fails the test that owns this harness. The mode is the one
	// recorded at construction, so a test that already released the transport still waits.
	// Then checks every server saw a clean protocol exchange (no receive error, no RST_STREAM / GOAWAY sent with an
	// error code) unless the test declared them expected (ExpectServerProtocolErrors).
	~FNghttp2Harness()
	{
		Channel.Reset();
		Transport.Reset();
		Lockstep.Reset();
		if (bTransportThreadMode)
		{
			const bool bTransportThreadStopped = FGrpcTransportThread::WaitForAllInstancesStopped(10.0);
			CHECK(bTransportThreadStopped);
		}
		FScopeLock Lock(&Mutex);
		for (int32 Index = 0; Index < Servers.Num(); ++Index)
		{
			const TSharedPtr<FTestGrpcServer>& S = Servers[Index];
			if (bServerProtocolErrorsExpected || S->AreProtocolErrorsExpected())
			{
				continue;
			}
			const bool bCleanProtocol = !S->HasProtocolErrors();
			INFO("Test server " << Index << " protocol errors: " << TCHAR_TO_UTF8(*S->DescribeProtocolErrors()));
			CHECK(bCleanProtocol);
		}
	}

	// The test causes server-side protocol errors on purpose (a GOAWAY with an error code, malformed client input):
	// skip the clean-protocol check at teardown for every server.
	void ExpectServerProtocolErrors()
	{
		FScopeLock Lock(&Mutex);
		bServerProtocolErrorsExpected = true;
	}

	// Every server (existing + future) advertises SETTINGS_INITIAL_WINDOW_SIZE = Bytes (FTestGrpcServer::SetInitialWindowSize).
	void SetServerInitialWindowSize(int32 Bytes)
	{
		FScopeLock Lock(&Mutex);
		ServerInitialWindowSize = Bytes;
		for (const TSharedPtr<FTestGrpcServer>& S : Servers)
		{
			S->SetInitialWindowSize(Bytes);
		}
	}

	// Client write limits on every pipe (existing + future): see FInMemoryBytePipe::MaxClientWriteBytes and
	// bClientWriteAlternateWaiting.
	void SetClientWriteLimits(int32 MaxBytesPerWrite, bool bAlternateWaiting)
	{
		FScopeLock Lock(&Mutex);
		ClientMaxWriteBytes = MaxBytesPerWrite;
		bClientAlternateWaiting = bAlternateWaiting;
		for (const TSharedPtr<FInMemoryBytePipe>& P : Pipes)
		{
			P->MaxClientWriteBytes.store(MaxBytesPerWrite);
			P->bClientWriteAlternateWaiting.store(bAlternateWaiting);
		}
	}

	// Short and Waiting client writes so far, over every pipe.
	int32 GetClientShortWrites() const
	{
		FScopeLock Lock(&Mutex);
		int32 Total = 0;
		for (const TSharedPtr<FInMemoryBytePipe>& P : Pipes)
		{
			Total += P->ClientShortWrites.load();
		}
		return Total;
	}
	int32 GetClientWaitingWrites() const
	{
		FScopeLock Lock(&Mutex);
		int32 Total = 0;
		for (const TSharedPtr<FInMemoryBytePipe>& P : Pipes)
		{
			Total += P->ClientWaitingWrites.load();
		}
		return Total;
	}

	// Registers a reply-per-message handler on EVERY server (existing + future): FTestGrpcServer::SetMessageHandler.
	void SetMessageHandler(const FString& Path, FServerMessageHandler Handler)
	{
		FScopeLock Lock(&Mutex);
		MessageHandlerRegistry.Add({ Path, Handler });
		for (const TSharedPtr<FTestGrpcServer>& S : Servers)
		{
			S->SetMessageHandler(Path, Handler);
		}
	}

	// Registers a handler on EVERY server (existing + future). Multi-connection tests (idle/GOAWAY/pool)
	// must use this rather than Server->SetHandler so each connection's server has the handler.
	void SetHandler(const FString& Path, FServerHandler Handler)
	{
		FScopeLock Lock(&Mutex);
		HandlerRegistry.Add({ Path, Handler });
		for (const TSharedPtr<FTestGrpcServer>& S : Servers)
		{
			S->SetHandler(Path, Handler);
		}
	}

	TSharedRef<FGrpcChannel> GetChannel() const { return Channel.ToSharedRef(); }
	TSharedRef<FTestGrpcServer> GetServer() const { return GetServer(0); }
	TSharedRef<FNghttp2Transport> GetTransport() const { return Transport.ToSharedRef(); }

	// Whether the transport runs on the transport thread (fixed at construction).
	bool IsTransportThreadMode() const { return bTransportThreadMode; }

	// Number of byte-transport connections the transport has created (proves idle-recreate / pool growth).
	int32 GetConnectionsCreated() const { return ConnectionsCreated.load(); }
	int32 GetServerCount() const
	{
		FScopeLock Lock(&Mutex);
		return Servers.Num();
	}
	TSharedRef<FTestGrpcServer> GetServer(int32 Index) const
	{
		FScopeLock Lock(&Mutex);
		return Servers[Index].ToSharedRef();
	}

	// The first (eagerly-created) server: back-compat for single-connection tests.
	TSharedPtr<FTestGrpcServer> Server;
	TSharedPtr<FNghttp2Transport> Transport;
	TSharedPtr<FGrpcChannel> Channel;

private:
	// Called with Mutex held.
	void ApplyHandlers(const TSharedRef<FTestGrpcServer>& S)
	{
		for (const TPair<FString, FServerHandler>& Entry : HandlerRegistry)
		{
			S->SetHandler(Entry.Key, Entry.Value);
		}
		for (const TPair<FString, FServerMessageHandler>& Entry : MessageHandlerRegistry)
		{
			S->SetMessageHandler(Entry.Key, Entry.Value);
		}
	}

	// Called with Mutex held: the options set so far apply to a new connection's pipe and server too.
	void ApplyPipeAndServerOptions(const TSharedRef<FInMemoryBytePipe>& P, const TSharedRef<FTestGrpcServer>& S)
	{
		if (ServerInitialWindowSize > 0)
		{
			S->SetInitialWindowSize(ServerInitialWindowSize);
		}
		P->MaxClientWriteBytes.store(ClientMaxWriteBytes);
		P->bClientWriteAlternateWaiting.store(bClientAlternateWaiting);
	}

	// Guards Pipes, Servers and HandlerRegistry (the factory runs on the transport thread in TransportThread mode).
	mutable FCriticalSection Mutex;
	TArray<TSharedPtr<FInMemoryBytePipe>> Pipes;
	TArray<TSharedPtr<FTestGrpcServer>> Servers;
	TArray<TPair<FString, FServerHandler>> HandlerRegistry;
	TArray<TPair<FString, FServerMessageHandler>> MessageHandlerRegistry;
	int32 ServerInitialWindowSize = 0; // 0: the server default
	int32 ClientMaxWriteBytes = 0;
	bool bClientAlternateWaiting = false;
	bool bServerProtocolErrorsExpected = false;
	std::atomic<int32> ConnectionsCreated{0};
	int32 ServerMaxConcurrentStreams = 100;
	bool bServerAutoPingAck = true;
	bool bTransportThreadMode = false;
	TUniquePtr<FTransportThreadLockstep> Lockstep;
};

} // namespace UE::Grpc::Nghttp2::Test
