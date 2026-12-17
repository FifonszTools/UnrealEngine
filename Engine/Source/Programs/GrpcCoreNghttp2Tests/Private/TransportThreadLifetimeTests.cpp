// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// TransportThread mode lifetime and shutdown (design "Lifetime and races"):
// - the channel destroyed on the game thread with 32 worker-thread calls in flight: each call closes exactly
//   once, Cancelled or Unavailable (Review Focus 1);
// - module shutdown through its seam (FGrpcTransportThread::ShutdownForModule) with 32 calls in flight and
//   game-thread completions queued: the thread loop exits, every call completes once with Unavailable, the
//   queued completions are delivered, nothing is posted to the stopped thread afterwards (Review Focus 3);
// - a TransportThread-mode channel held past module shutdown does not make the shutdown wait (it waits on the
//   loop, not on the thread object the channel still holds);
// - calls started after the stop (StartStream command refused) complete Unavailable instead of hanging;
// - Cancel around the stop: a Cancel the stopped context drops is harmless, and a cancelled call whose close
//   cannot reach its (shut down) context is still completed and freed (no keep-alive leak);
// - releasing an active server-stream or bidi call without Cancel cancels the stream and completes the call
//   Cancelled (both modes);
// - repeated acquire/release of the transport thread leaks no thread.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "Async/Async.h"
#include "Harness/TestWorkerThread.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"

#include "GrpcCore/GrpcCalls.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcExecutionContext.h"
#include "GrpcCore/GrpcExecutionContextInternal.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"

#include "GrpcCoreNghttp2/GrpcCoreNghttp2Module.h"
#include "Harness/GrpcNghttp2TestUtils.h"
#include "Nghttp2/Nghttp2Common.h"
#include "Threading/GrpcTransportSettings.h"
#include "Threading/GrpcTransportThread.h"

#include "echo.pb.h"
#include "echo.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

using namespace UE::Grpc;

namespace
{
	using grpc::test::v1::FEchoRequest;
	using grpc::test::v1::FEchoResponse;

	using namespace UE::Grpc::Nghttp2;
	using namespace UE::Grpc::Nghttp2::Test;

	const TCHAR* const EchoPath = TEXT("/grpc.test.v1.EchoService/Echo");
	const TCHAR* const StreamPath = TEXT("/grpc.test.v1.EchoService/Stream");
	const TCHAR* const PipePath = TEXT("/grpc.test.v1.EchoService/Pipe");

	constexpr int32 NumCalls = 32;
	constexpr int32 NumWorkers = 8;

	FGrpcConnectionPolicy MakeTransportThreadPolicy()
	{
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		return Policy;
	}

	bool TransportThreadModeAvailable()
	{
		return ShouldUseTransportThread(EGrpcThreadPolicy::TransportThread);
	}

	FEchoRequest MakeRequest(const FString& Message)
	{
		FEchoRequest Request;
		Request.Message = Message;
		return Request;
	}

	// Server stream that sends one message and never finishes (the call stays in flight).
	void RegisterEndless(FNghttp2Harness& Harness)
	{
		Harness.Server->SetHandler(StreamPath,
			[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
			{
				FEchoResponse Resp;
				Resp.Message = TEXT("first");
				Responder.PushMessage(Frame(Resp));
			});
	}

	// RunOnTransportThreadAndWait (GrpcNghttp2TestUtils.h) abandons a timed-out command under a lock, so the
	// stack captures below never outlive a failed wait.

	// Server stream count, read on the transport thread (server state lives there in TransportThread mode).
	int32 GetOpenStreamsOnTransportThread(FGrpcTransportThread& Thread, FTestGrpcServer& Server)
	{
		int32 Open = -1;
		RunOnTransportThreadAndWait(Thread, [&Server, &Open]() { Open = Server.GetOpenStreamCount(); });
		return Open;
	}

	bool IsCancelledOrUnavailable(int32 Status)
	{
		return Status == (int32)EGrpcStatus::Cancelled || Status == (int32)EGrpcStatus::Unavailable;
	}

	// Lets later tests start transport threads and use the game-thread context again, even if a REQUIRE
	// in the middle of a shutdown test fails.
	struct FRestoreAfterShutdown
	{
		~FRestoreAfterShutdown()
		{
			FGrpcTransportThread::AllowNewThreads();
			RestartGameThreadExecutionContext();
		}
	};

	// One template server-stream call and what its completion reported.
	struct FStreamCallRecord
	{
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call;
		std::atomic<int32> Completions{0};
		std::atomic<int32> Status{-1};
	};

	// Starts NumCalls endless server-stream calls on NumWorkers worker threads, alternating game-thread and
	// transport-thread completion.
	void StartStreamCallsOnWorkers(const TSharedRef<FGrpcChannel>& Channel, TArray<TUniquePtr<FStreamCallRecord>>& Records)
	{
		for (int32 Index = 0; Index < NumCalls; ++Index)
		{
			Records.Add(MakeUnique<FStreamCallRecord>());
		}
		TArray<TFuture<void>> Workers;
		for (int32 Worker = 0; Worker < NumWorkers; ++Worker)
		{
			// By reference: the captures outlive the worker, which is awaited below.
			Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([&Channel, &Records, Worker]()
			{
				for (int32 Index = Worker; Index < NumCalls; Index += NumWorkers)
				{
					FStreamCallRecord* Record = Records[Index].Get();
					FGrpcCallOptions Options;
					Options.CompletionThread = (Index % 2 == 0) ? EGrpcCompletionThread::GameThread : EGrpcCompletionThread::TransportThread;
					Record->Call = MakeServerStreamCall<FEchoRequest, FEchoResponse>(Channel, StreamPath, MakeRequest(TEXT("endless")), Options);
					Record->Call->OnComplete().Next([Record](FGrpcError Error)
					{
						Record->Status = (int32)Error.Status;
						++Record->Completions;
					});
				}
			}));
		}
		for (TFuture<void>& Worker : Workers)
		{
			Worker.Wait();
		}
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread destroying the channel on the game thread with 32 worker-thread calls in flight closes each call exactly once",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();

	// Raw streams, so OnClosed itself is counted. Declared after the harness: destroyed (and the proxies
	// released) before the harness checks that the transport thread stopped. Shared, not stack state: a posted start
	// that runs after a failed wait (REQUIRE below) still owns its record and channel. OnClosed holds a weak
	// reference (the record owns the stream, the stream owns the delegate).
	struct FRecord
	{
		TSharedPtr<IGrpcClientStream> Stream;
		std::atomic<int32> Closed{0};
		std::atomic<int32> Status{-1};
	};
	using FRecordRef = TSharedRef<FRecord>;
	TArray<FRecordRef> Records;
	for (int32 Index = 0; Index < NumCalls; ++Index)
	{
		Records.Add(MakeShared<FRecord>());
	}

	{
		TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
		auto StartAndBind = [Channel](const FRecordRef& Record, EGrpcCompletionThread CompletionThread)
		{
			FGrpcCallOptions Options;
			Options.CompletionThread = CompletionThread;
			Record->Stream = Channel->StartCall(StreamPath, Options);
			TWeakPtr<FRecord> WeakRecord = Record;
			Record->Stream->OnClosed().BindLambda([WeakRecord](EGrpcStatus Status, const FGrpcMetadata& /*Trailers*/)
			{
				if (TSharedPtr<FRecord> Pinned = WeakRecord.Pin())
				{
					Pinned->Status = (int32)Status;
					++Pinned->Closed;
				}
			});
			Record->Stream->SendMessage(Frame(MakeRequest(TEXT("endless"))));
			Record->Stream->SendWritesDone();
		};

		TArray<TFuture<void>> Workers;
		UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorkers(Workers);
		FGrpcTransportThread* RawThread = Thread.Get(); // posted commands run on that thread, so it is alive there
		for (int32 Worker = 0; Worker < NumWorkers; ++Worker)
		{
			Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([&Records, RawThread, StartAndBind, Worker]()
			{
				for (int32 Index = Worker; Index < NumCalls; Index += NumWorkers)
				{
					const FRecordRef Record = Records[Index];
					if (Index % 2 == 0)
					{
						// Game-thread completion: binding here is safe, the game thread does not tick meanwhile.
						StartAndBind(Record, EGrpcCompletionThread::GameThread);
					}
					else
					{
						// Transport-thread completion: start and bind on the completion context. By value only.
						RawThread->Post([StartAndBind, Record]() { StartAndBind(Record, EGrpcCompletionThread::TransportThread); });
					}
				}
			}));
		}
		for (TFuture<void>& Worker : Workers)
		{
			REQUIRE(Worker.WaitFor(FTimespan::FromSeconds(30.0)));
		}
		REQUIRE(RunOnTransportThreadAndWait(*Thread, []() {})); // the posted starts ran (FIFO)

		// All 32 calls reached the server and are in flight.
		REQUIRE(PumpUntilWallClock([&Thread, &Server]() { return GetOpenStreamsOnTransportThread(*Thread, *Server) == NumCalls; }));
	}

	// Destroy the channel (and with it the transport) on the game thread.
	Harness.Channel.Reset();
	Harness.Transport.Reset();

	CHECK(PumpUntilWallClock([&Records]()
	{
		for (const FRecordRef& Record : Records)
		{
			if (Record->Closed.load() == 0)
			{
				return false;
			}
		}
		return true;
	}));
	// A few more ticks and a transport-thread round trip: no second close may arrive.
	REQUIRE(RunOnTransportThreadAndWait(*Thread, []() {}));
	for (int32 Tick = 0; Tick < 5; ++Tick)
	{
		TickOnce();
	}
	for (const FRecordRef& Record : Records)
	{
		CHECK(Record->Closed.load() == 1);
		CHECK(IsCancelledOrUnavailable(Record->Status.load()));
	}
	Records.Reset();
	Thread.Reset();
	CHECK(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));
}

TEST_CASE("GrpcCoreNghttp2::TransportThread module shutdown with 32 calls in flight completes every call and delivers queued completions",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();
	TSharedRef<IGrpcExecutionContext> TransportContext = Harness.GetTransport()->GetCompletionContext(EGrpcCompletionThread::TransportThread);

	TArray<TUniquePtr<FStreamCallRecord>> Records;
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	StartStreamCallsOnWorkers(Channel, Records);
	// Game-thread-completion starts are posted to the game-thread context: tick until all 32 are in flight.
	REQUIRE(PumpUntilWallClock([&Thread, &Server]() { return GetOpenStreamsOnTransportThread(*Thread, *Server) == NumCalls; }));
	for (const TUniquePtr<FStreamCallRecord>& Record : Records)
	{
		REQUIRE(Record->Completions.load() == 0);
	}

	// Completions queued on the game thread and not yet delivered (no tick from here on).
	int32 QueuedRan = 0;
	for (int32 Index = 0; Index < 5; ++Index)
	{
		GetGameThreadExecutionContext()->Post([&QueuedRan]() { ++QueuedRan; });
	}

	FRestoreAfterShutdown Restore;
	REQUIRE(FGrpcTransportThread::ShutdownForModule(10.0));

	// The loop exited; nothing more runs on it and it refuses work.
	CHECK(Thread->HasRunFinished());
	TUniqueFunction<void()> Probe = []() {};
	CHECK_FALSE(Thread->TryPost(Probe));
	CHECK_FALSE(TransportContext->IsCurrent());
	CHECK_FALSE(FGrpcTransportThread::Acquire().IsValid()); // refused after module shutdown

	// Queued completions were delivered by the shutdown drain, and every call completed exactly once,
	// without another tick: transport-thread completions inline in the stop hook, game-thread ones in the drain.
	CHECK(QueuedRan == 5);
	for (const TUniquePtr<FStreamCallRecord>& Record : Records)
	{
		CHECK(Record->Completions.load() == 1);
		CHECK(Record->Status.load() == (int32)EGrpcStatus::Unavailable);
	}
	for (int32 Tick = 0; Tick < 5; ++Tick)
	{
		TickOnce();
	}
	for (const TUniquePtr<FStreamCallRecord>& Record : Records)
	{
		CHECK(Record->Completions.load() == 1);
	}

	// The calls are freed once released (no State<->proxy or keep-alive cycle left).
	TArray<TWeakPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>>> WeakCalls;
	for (TUniquePtr<FStreamCallRecord>& Record : Records)
	{
		WeakCalls.Add(Record->Call);
		Record->Call.Reset();
	}
	for (const TWeakPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>>& WeakCall : WeakCalls)
	{
		CHECK_FALSE(WeakCall.IsValid());
	}
	Thread.Reset();
}

TEST_CASE("GrpcCoreNghttp2::TransportThread module shutdown does not wait for a channel that outlives it",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	// The harness (channel + TransportThread-mode transport) is held past the simulated module shutdown: the
	// transport keeps a reference to the thread object, so the instance stays alive although its loop exits.
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();

	// A stream in flight, so a client nghttp2 session (with its copy of the callbacks) exists at shutdown.
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call =
		MakeServerStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), StreamPath, MakeRequest(TEXT("endless")), FGrpcCallOptions());
	TFuture<FGrpcError> Done = Call->OnComplete();
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		REQUIRE(PumpUntilWallClock([&Thread, &Server]() { return GetOpenStreamsOnTransportThread(*Thread, *Server) == 1; }));
	}

	// The same sequence as FGrpcCoreNghttp2Module::ShutdownModule.
	FRestoreAfterShutdown Restore;
	const double Start = FPlatformTime::Seconds();
	REQUIRE(FGrpcTransportThread::ShutdownForModule(5.0));
	const bool bLoopsFinished = FGrpcTransportThread::WaitForAllLoopsFinished(5.0);
	const double Elapsed = FPlatformTime::Seconds() - Start;
	CHECK(bLoopsFinished);
	CHECK(Elapsed < 1.0);
	ReleaseClientCallbacks();

	// The instance is still alive (the transport holds it), so waiting for destruction would have stalled.
	CHECK(FGrpcTransportThread::HasLiveInstanceForTesting());

	// The stop closed the stream; the drain delivered the game-thread completion.
	REQUIRE(Done.IsReady());
	CHECK(Done.Get().Status == EGrpcStatus::Unavailable);
	Call.Reset();

	// The held channel is released after the callbacks were freed (sessions own a copy): no crash. The harness
	// destructor then checks the thread stops.
}

TEST_CASE("GrpcCoreNghttp2::TransportThread calls started after the transport thread stopped complete Unavailable",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();

	FRestoreAfterShutdown Restore;
	REQUIRE(FGrpcTransportThread::ShutdownForModule(10.0));

	// Game-thread completion, started on the game thread: the StartStream command is refused at once. The
	// call must complete on the game thread after its delegates were bound, not hang.
	bool bUnaryOnGameThread = false;
	TFuture<EGrpcStatus> Unary = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("late")), FGrpcCallOptions())
		.Next([&bUnaryOnGameThread](FGrpcResult<FEchoResponse> Result)
		{
			bUnaryOnGameThread = IsInGameThread();
			return Result.GetStatus();
		});
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Stream =
		MakeServerStreamCall<FEchoRequest, FEchoResponse>(Channel, StreamPath, MakeRequest(TEXT("late")), FGrpcCallOptions());
	TFuture<FGrpcError> StreamDone = Stream->OnComplete();

	// Transport-thread completion, raw stream started on the game thread: its context is gone too.
	FGrpcCallOptions TransportOptions;
	TransportOptions.CompletionThread = EGrpcCompletionThread::TransportThread;
	TSharedRef<IGrpcClientStream> Raw = Channel->StartCall(StreamPath, TransportOptions);
	std::atomic<int32> RawClosed{0};
	std::atomic<int32> RawStatus{-1};
	Raw->OnClosed().BindLambda([&RawClosed, &RawStatus](EGrpcStatus Status, const FGrpcMetadata& /*Trailers*/)
	{
		RawStatus = (int32)Status;
		++RawClosed;
	});

	// Transport-thread completion, unary from a worker: the posted start is refused by the stopped context.
	TFuture<FGrpcResult<FEchoResponse>> WorkerUnary;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&WorkerUnary, &Channel, &TransportOptions]()
	{
		WorkerUnary = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("late worker")), TransportOptions);
	});
	Worker.Wait();

	CHECK(PumpUntilWallClock([&Unary, &StreamDone, &RawClosed, &WorkerUnary]()
	{
		return Unary.IsReady() && StreamDone.IsReady() && RawClosed.load() > 0 && WorkerUnary.IsReady();
	}, 5.0));
	REQUIRE(Unary.IsReady());
	CHECK(Unary.Get() == EGrpcStatus::Unavailable);
	CHECK(bUnaryOnGameThread);
	REQUIRE(StreamDone.IsReady());
	CHECK(StreamDone.Get().Status == EGrpcStatus::Unavailable);
	CHECK(RawClosed.load() == 1);
	CHECK(RawStatus.load() == (int32)EGrpcStatus::Unavailable);
	REQUIRE(WorkerUnary.IsReady());
	CHECK(WorkerUnary.Get().GetStatus() == EGrpcStatus::Unavailable);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread a Cancel dropped by the stopped context is harmless and the call is freed",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	UE::Grpc::Nghttp2::Test::FScopedLogSuppression QuietDroppedCommands(LogGrpcNghttp2); // the race drops posts after the stop on purpose
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();

	// Transport-thread completion, in flight on the server.
	FGrpcCallOptions Options;
	Options.CompletionThread = EGrpcCompletionThread::TransportThread;
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call =
		MakeServerStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), StreamPath, MakeRequest(TEXT("endless")), Options);
	std::atomic<int32> Completions{0};
	std::atomic<int32> Status{-1};
	Call->OnComplete().Next([&Completions, &Status](FGrpcError Error)
	{
		Status = (int32)Error.Status;
		++Completions;
	});
	REQUIRE(PumpUntilWallClock([&Thread, &Server]() { return GetOpenStreamsOnTransportThread(*Thread, *Server) == 1; }));

	FRestoreAfterShutdown Restore;
	REQUIRE(FGrpcTransportThread::ShutdownForModule(10.0));

	// The stop closed the stream: the call completed even though nothing will ever run on its context again.
	CHECK(Completions.load() == 1);
	CHECK(Status.load() == (int32)EGrpcStatus::Unavailable);

	// Cancel now posts to the stopped context and is dropped: harmless, and nothing keeps the call alive.
	Call->Cancel();
	TWeakPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> WeakCall = Call;
	Call.Reset();
	CHECK_FALSE(WeakCall.IsValid());
	CHECK(Completions.load() == 1);
	Thread.Reset();
}

TEST_CASE("GrpcCoreNghttp2::TransportThread a cancelled call whose close cannot reach its shut-down context is completed and freed",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEndless(Harness);
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();

	// Game-thread completion, started on the game thread (inline start), in flight on the server.
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call =
		MakeServerStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), StreamPath, MakeRequest(TEXT("endless")), FGrpcCallOptions());
	std::atomic<int32> Completions{0};
	std::atomic<int32> Status{-1};
	Call->OnComplete().Next([&Completions, &Status](FGrpcError Error)
	{
		Status = (int32)Error.Status;
		++Completions;
	});
	REQUIRE(PumpUntilWallClock([&Thread, &Server]() { return GetOpenStreamsOnTransportThread(*Thread, *Server) == 1; }));

	// Hold the transport thread so the cancel's close is produced only after the game-thread context shut down.
	// Bounded wait, and the gate opens on every exit path: a failing REQUIRE below must not leave the transport
	// thread blocked (the run would hang). The event goes back to the pool only once the command is done with it.
	FEvent* Gate = FPlatformProcess::GetSynchEventFromPool(true);
	TSharedRef<std::atomic<bool>> bGateCommandDone = MakeShared<std::atomic<bool>>(false);
	Thread->Post([Gate, bGateCommandDone]()
	{
		Gate->Wait(FTimespan::FromSeconds(30.0));
		bGateCommandDone->store(true);
	});
	ON_SCOPE_EXIT
	{
		Gate->Trigger();
		if (bGateCommandDone->load())
		{
			FPlatformProcess::ReturnSynchEventToPool(Gate);
		}
	};

	FRestoreAfterShutdown Restore;
	Call->Cancel(); // inline on the game-thread context: keeps the call alive until its close arrives
	TWeakPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> WeakCall = Call;
	Call.Reset();
	REQUIRE(WeakCall.IsValid()); // the cancel keep-alive holds it
	ShutdownGameThreadExecutionContext();
	Gate->Trigger();

	// The close is refused by the game-thread context: it must still complete the call (Cancelled) and
	// release the keep-alive. No tick: the context is shut down.
	const double End = FPlatformTime::Seconds() + 10.0;
	while ((Completions.load() == 0 || WeakCall.IsValid()) && FPlatformTime::Seconds() < End)
	{
		FPlatformProcess::Sleep(0.001f);
	}
	CHECK(Completions.load() == 1);
	CHECK(Status.load() == (int32)EGrpcStatus::Cancelled);
	CHECK_FALSE(WeakCall.IsValid());

	REQUIRE(RunOnTransportThreadAndWait(*Thread, []() {}));
	Thread.Reset();
}

TEST_CASE("GrpcCoreNghttp2::TransportThread releasing an active server-stream or bidi call without Cancel cancels it",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	auto RunScenario = [](bool bTransportThread)
	{
		// Explicit policy for both sections: the default policy is TransportThread, so the GameThread section must ask
		// for GameThread mode and check it got it.
		TUniquePtr<FNghttp2Harness> HarnessOwner = MakeUnique<FNghttp2Harness>(bTransportThread ? MakeTransportThreadPolicy() : MakeGameThreadTestPolicy());
		FNghttp2Harness& Harness = *HarnessOwner;
		RegisterEndless(Harness);
		TSharedPtr<FGrpcTransportThread> Thread;
		if (bTransportThread)
		{
			REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
			Thread = FGrpcTransportThread::Acquire();
			REQUIRE(Thread.IsValid());
		}
		else
		{
			REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::GameThread);
		}
		TSharedRef<FTestGrpcServer> Server = Harness.GetServer();
		auto Pump = [bTransportThread](TFunctionRef<bool()> Predicate)
		{
			return bTransportThread ? PumpUntilWallClock(Predicate) : PumpUntil(Predicate, 512);
		};
		auto OpenStreams = [&Thread, &Server]()
		{
			return Thread.IsValid() ? GetOpenStreamsOnTransportThread(*Thread, *Server) : Server->GetOpenStreamCount();
		};

		// Server stream, in flight (first message received).
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> StreamCall =
			MakeServerStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), StreamPath, MakeRequest(TEXT("endless")), FGrpcCallOptions());
		int32 Messages = 0;
		StreamCall->OnMessage().AddLambda([&Messages](const FEchoResponse& /*Resp*/) { ++Messages; });
		TFuture<FGrpcError> StreamDone = StreamCall->OnComplete();

		// Bidi, open (no WritesDone, so the server never answers).
		TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> BidiCall =
			MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), PipePath, FGrpcCallOptions());
		CHECK(BidiCall->Write(MakeRequest(TEXT("open"))));
		TFuture<FGrpcError> BidiDone = BidiCall->OnComplete();

		REQUIRE(Pump([&Messages, &OpenStreams]() { return Messages >= 1 && OpenStreams() == 2; }));

		// Release both without Cancel: no broken promise, both complete Cancelled and the streams are reset.
		StreamCall.Reset();
		BidiCall.Reset();
		CHECK(StreamDone.IsReady());
		CHECK(BidiDone.IsReady());
		CHECK(Pump([&StreamDone, &BidiDone, &OpenStreams]() { return StreamDone.IsReady() && BidiDone.IsReady() && OpenStreams() == 0; }));
		REQUIRE(StreamDone.IsReady());
		REQUIRE(BidiDone.IsReady());
		CHECK(StreamDone.Get().Status == EGrpcStatus::Cancelled);
		CHECK(BidiDone.Get().Status == EGrpcStatus::Cancelled);
		Thread.Reset();
	};

	SECTION("GameThread mode")
	{
		if (!IsGameThreadModeAvailable())
		{
			SKIP("This process forces TransportThread mode");
		}
		RunScenario(false);
	}
	SECTION("TransportThread mode")
	{
		if (!TransportThreadModeAvailable())
		{
			SKIP("TransportThread mode is disabled in this process");
		}
		RunScenario(true);
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread repeated acquire and release of the transport thread leaks no thread",
	"[GrpcCoreNghttp2][TransportThreadLifetime][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	REQUIRE(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));

	for (int32 Round = 0; Round < 100; ++Round)
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		REQUIRE(RunOnTransportThreadAndWait(*Thread, []() {}));
		Thread.Reset();
	}
	CHECK(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));

	// Through transports: each TransportThread-mode transport acquires the thread and releases it.
	for (int32 Round = 0; Round < 100; ++Round)
	{
		TSharedPtr<FNghttp2Transport> Transport = FNghttp2Transport::Create(MakeTransportThreadPolicy());
		REQUIRE(Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
		Transport.Reset();
	}
	CHECK(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));
	CHECK_FALSE(FGrpcTransportThread::HasLiveInstanceForTesting());
}
