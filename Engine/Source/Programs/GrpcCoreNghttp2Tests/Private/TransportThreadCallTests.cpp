// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// TransportThread mode end to end. The harness transport uses ThreadPolicy = TransportThread, so the
// nghttp2 transport, its connections, the in-memory byte transport and the test server all run on the
// transport thread (the server is pumped from the byte transport's Tick/Write). Calls go through the
// FNghttp2StreamProxy. Covers: completion thread selection, concurrent callers on worker threads, cancel
// racing completion (exactly one OnClosed, Review Focus 2) and a deadline with game-thread completion
// (fires once on the completion context and cancels through the proxy, Review Focus 5). Also: Cancel,
// Write and WritesDone issued on the completion context before a posted call start ran (they queue behind
// it), and WaitForReady in TransportThread mode (resolves once on the game thread, timeout races connect).
// Also: a queued Write is not overtaken by a later inline Write / WritesDone, Write after WritesDone
// fails (inline and queued), and Cancel() plus release of the call on a worker still resets the stream.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "Async/Async.h"
#include "Harness/TestWorkerThread.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"

#include "GrpcCore/GrpcCalls.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcHeaders.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"

#include "Harness/GrpcNghttp2TestUtils.h"
#include "Threading/GrpcTransportSettings.h"
#include "Threading/GrpcTransportThread.h"

#include "echo.pb.h"
#include "echo.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

using namespace UE::Grpc;

using UE::Grpc::Nghttp2::Test::FTestGate;

namespace
{
	using grpc::test::v1::FEchoRequest;
	using grpc::test::v1::FEchoResponse;

	using namespace UE::Grpc::Nghttp2;
	using namespace UE::Grpc::Nghttp2::Test;

	const TCHAR* const EchoPath = TEXT("/grpc.test.v1.EchoService/Echo");
	const TCHAR* const SilentPath = TEXT("/grpc.test.v1.EchoService/Accumulate");
	const TCHAR* const AccumulatePath = TEXT("/grpc.test.v1.EchoService/Accumulate");
	const TCHAR* const PipePath = TEXT("/grpc.test.v1.EchoService/Pipe");
	const TCHAR* const TestAuthority = TEXT("nghttp2.test");

	FGrpcConnectionPolicy MakeTransportThreadPolicy()
	{
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		return Policy;
	}

	// False when the process forces GameThread mode (-GrpcTransportThread=0, cvar, no multithreading).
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

	// Unary echo. Runs on the transport thread (the server is pumped there in TransportThread mode).
	void RegisterEcho(FNghttp2Harness& Harness)
	{
		Harness.Server->SetHandler(EchoPath,
			[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
			{
				FEchoResponse Resp;
				FEchoRequest Req;
				if (RequestMessages.Num() > 0 && Req.ParseFromArray(RequestMessages[0]))
				{
					Resp.Message = Req.Message;
				}
				Responder.PushMessage(Frame(Resp));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
	}

	// RunOnTransportThreadAndWait (GrpcNghttp2TestUtils.h) abandons a timed-out command under a lock, so the
	// stack captures below never outlive a failed wait.

	// Polls Predicate ON the transport thread (server state lives there) without ticking the game thread.
	bool WaitOnTransportThread(FGrpcTransportThread& Thread, TFunction<bool()> Predicate, double TimeoutSeconds = 10.0)
	{
		const double End = FPlatformTime::Seconds() + TimeoutSeconds;
		while (FPlatformTime::Seconds() < End)
		{
			bool bResult = false;
			if (!RunOnTransportThreadAndWait(Thread, [&bResult, &Predicate]() { bResult = Predicate(); }))
			{
				return false;
			}
			if (bResult)
			{
				return true;
			}
			FPlatformProcess::Sleep(0.001f);
		}
		return false;
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread unary call from the game thread completes on the game thread",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);

	std::atomic<bool> bOnGameThread{false};
	std::atomic<int32> Continuations{0};
	TFuture<FString> Done = MakeUnaryCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), EchoPath, MakeRequest(TEXT("from game thread")), FGrpcCallOptions())
		.Next([&bOnGameThread, &Continuations](FGrpcResult<FEchoResponse> Result)
		{
			bOnGameThread = IsInGameThread();
			++Continuations;
			return Result.IsOk() ? Result.GetResponse().Message : FString(TEXT("<error>"));
		});

	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get() == TEXT("from game thread"));
	CHECK(bOnGameThread.load());
	CHECK(Continuations.load() == 1);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread unary call from a worker with transport-thread completion completes on the transport thread",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());

	// Hold the transport thread until the continuation is attached, so the call cannot complete first
	// (a continuation attached to a ready future would run on the attaching thread).
	FTestGate GateOwner;
	const UE::Grpc::Nghttp2::Test::FGateEventRef Gate = GateOwner.Get();
	std::atomic<uint32> TransportThreadId{0};
	Thread->Post([Gate, &TransportThreadId]()
	{
		TransportThreadId = FPlatformTLS::GetCurrentThreadId();
		FTestGate::Wait(Gate);
	});

	std::atomic<uint32> CompletedOnThreadId{0};
	std::atomic<uint32> WorkerThreadId{0};
	TFuture<FString> Done;
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	// By reference: the captures outlive the worker, which is awaited below.
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Done, &CompletedOnThreadId, &WorkerThreadId, &Channel]()
	{
		WorkerThreadId = FPlatformTLS::GetCurrentThreadId();
		FGrpcCallOptions Options;
		Options.CompletionThread = EGrpcCompletionThread::TransportThread;
		Done = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("from worker")), Options)
			.Next([&CompletedOnThreadId](FGrpcResult<FEchoResponse> Result)
			{
				CompletedOnThreadId = FPlatformTLS::GetCurrentThreadId();
				return Result.IsOk() ? Result.GetResponse().Message : FString(TEXT("<error>"));
			});
	});
	Worker.Wait();
	Gate->Trigger();

	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get() == TEXT("from worker"));
	CHECK(TransportThreadId.load() != 0);
	CHECK(CompletedOnThreadId.load() == TransportThreadId.load());
	CHECK(CompletedOnThreadId.load() != WorkerThreadId.load());
	CHECK(CompletedOnThreadId.load() != FPlatformTLS::GetCurrentThreadId());
}

TEST_CASE("GrpcCoreNghttp2::TransportThread 64 concurrent calls from 8 worker threads all succeed",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);

	constexpr int32 NumWorkers = 8;
	constexpr int32 CallsPerWorker = 8;

	FCriticalSection Lock;
	TArray<TFuture<FGrpcResult<FEchoResponse>>> Futures; // guarded by Lock until the workers finish
	TArray<FString> Expected;                            // guarded by Lock until the workers finish
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();

	TArray<TFuture<void>> Workers;
	// By reference: the captures outlive the workers, which are awaited below and joined on a failed REQUIRE too.
	UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorkers(Workers);
	for (int32 W = 0; W < NumWorkers; ++W)
	{
		Workers.Add(UE::Grpc::TestThreads::RunOnTestThread([&Lock, &Futures, &Expected, &Channel, W]()
		{
			for (int32 C = 0; C < CallsPerWorker; ++C)
			{
				// Even workers complete on the transport thread, odd ones on the game thread.
				FGrpcCallOptions Options;
				Options.CompletionThread = (W % 2 == 0) ? EGrpcCompletionThread::TransportThread : EGrpcCompletionThread::GameThread;
				const FString Message = FString::Printf(TEXT("w%d-c%d"), W, C);
				TFuture<FGrpcResult<FEchoResponse>> Future = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(Message), Options);
				FScopeLock ScopeLock(&Lock);
				Futures.Add(MoveTemp(Future));
				Expected.Add(Message);
			}
		}));
	}

	// Game-thread completions need the game thread to tick while the workers run.
	REQUIRE(PumpUntilWallClock([&Workers]()
	{
		for (const TFuture<void>& Worker : Workers)
		{
			if (!Worker.IsReady())
			{
				return false;
			}
		}
		return true;
	}));
	REQUIRE(Futures.Num() == NumWorkers * CallsPerWorker);

	REQUIRE(PumpUntilWallClock([&Futures]()
	{
		for (const TFuture<FGrpcResult<FEchoResponse>>& Future : Futures)
		{
			if (!Future.IsReady())
			{
				return false;
			}
		}
		return true;
	}, 30.0));

	int32 Failures = 0;
	for (int32 Index = 0; Index < Futures.Num(); ++Index)
	{
		const FGrpcResult<FEchoResponse>& Result = Futures[Index].Get();
		if (!Result.IsOk() || Result.GetResponse().Message != Expected[Index])
		{
			++Failures;
		}
	}
	CHECK(Failures == 0);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread cancel racing completion yields exactly one OnClosed per call (1000x)",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());

	// Warm up: the channel pins the authority/scheme and the connection becomes Ready.
	{
		TFuture<FGrpcResult<FEchoResponse>> Warm = MakeUnaryCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), EchoPath, MakeRequest(TEXT("warm")), FGrpcCallOptions());
		REQUIRE(PumpUntilWallClock([&Warm]() { return Warm.IsReady(); }));
		REQUIRE(Warm.Get().IsOk());
	}

	struct FRaceCall
	{
		TSharedPtr<IGrpcClientStream> Stream; // published by bPublished
		std::atomic<bool> bPublished{false};
		std::atomic<int32> Closes{0};
		std::atomic<int32> Status{-1};
	};

	FGrpcMetadata Headers;
	UE::Grpc::BuildRequestHeaders(TestAuthority, EchoPath, FGrpcCallOptions(), Headers);
	const TArray<uint8> Framed = Frame(MakeRequest(TEXT("race")));
	TSharedRef<IGrpcTransport> Transport = Harness.GetTransport();

	constexpr int32 Iterations = 1000;
	int32 WrongCloseCount = 0;
	int32 UnexpectedStatus = 0;
	int32 OkCount = 0;
	int32 CancelledCount = 0;
	for (int32 Iteration = 0; Iteration < Iterations; ++Iteration)
	{
		TSharedRef<FRaceCall> Call = MakeShared<FRaceCall>();
		// Even: delegates fire inline on the transport thread while the game thread cancels.
		// Odd: delegates fire on the game thread; the cancel command races the server's response.
		const bool bTransportCompletion = (Iteration % 2) == 0;
		const EGrpcCompletionThread Completion = bTransportCompletion ? EGrpcCompletionThread::TransportThread : EGrpcCompletionThread::GameThread;

		// Start and bind on the completion context, so no event can run before OnClosed is bound.
		auto StartCall = [Transport, Call, Headers, Framed, Completion]()
		{
			TSharedRef<IGrpcClientStream> Stream = Transport->StartStream(TestAuthority, TEXT("https"), EchoPath, Headers, Completion);
			Stream->OnClosed().BindLambda([Call](EGrpcStatus Status, const FGrpcMetadata& /*Trailers*/)
			{
				Call->Status = (int32)Status;
				++Call->Closes;
			});
			Stream->SendMessage(TArray<uint8>(Framed));
			Stream->SendWritesDone();
			Call->Stream = Stream;
			Call->bPublished = true;
		};
		if (bTransportCompletion)
		{
			Thread->Post(MoveTemp(StartCall));
			const double End = FPlatformTime::Seconds() + 10.0;
			while (!Call->bPublished.load() && FPlatformTime::Seconds() < End)
			{
				FPlatformProcess::YieldThread();
			}
			REQUIRE(Call->bPublished.load());
		}
		else
		{
			StartCall();
		}

		// Vary the cancel point so it lands before, during and after the server's response.
		const int32 Delay = (Iteration * 7) % 41;
		for (int32 Spin = 0; Spin < Delay; ++Spin)
		{
			if (!bTransportCompletion && (Spin % 8) == 0)
			{
				TickOnce();
			}
			if ((Spin % 16) == 15)
			{
				FPlatformProcess::Sleep(0.001f); // lets some responses finish before the cancel
			}
			FPlatformProcess::YieldThread();
		}
		Call->Stream->Cancel();

		REQUIRE(PumpUntilWallClock([&Call]() { return Call->Closes.load() >= 1; }));
		// Give a wrong second close every chance to arrive: drain the transport thread, then the game
		// thread context.
		REQUIRE(RunOnTransportThreadAndWait(*Thread, []() {}));
		TickOnce();
		TickOnce();

		if (Call->Closes.load() != 1)
		{
			++WrongCloseCount;
		}
		const EGrpcStatus Status = (EGrpcStatus)Call->Status.load();
		if (Status == EGrpcStatus::Ok)
		{
			++OkCount;
		}
		else if (Status == EGrpcStatus::Cancelled)
		{
			++CancelledCount;
		}
		else
		{
			++UnexpectedStatus;
		}
		Call->Stream.Reset(); // breaks the Call <-> stream delegate cycle
	}

	UE_LOGF(LogTemp, Display, "Cancel race: %d completed Ok, %d Cancelled", OkCount, CancelledCount);
	INFO("Ok=" << OkCount << " Cancelled=" << CancelledCount);
	CHECK(WrongCloseCount == 0);
	CHECK(UnexpectedStatus == 0);
	// The race is only exercised when the cancel landed on both sides of the response. Either outcome alone is
	// correct behavior (a slow or fast device can push every iteration one way), so a one-sided run warns instead
	// of failing: it means this run did not cover the race.
	if (OkCount == 0 || CancelledCount == 0)
	{
		WARN("Cancel race covered only one outcome this run (Ok=" << OkCount << ", Cancelled=" << CancelledCount << "): the race itself was not exercised");
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread 50 ms deadline with game-thread completion fires once and cancels through the proxy",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	// Never responds: only the deadline can end the call.
	Harness.Server->SetHandler(SilentPath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& /*Responder*/)
		{
		});

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();

	FGrpcCallOptions Options;
	Options.Deadline = FTimespan::FromMilliseconds(50);
	std::atomic<int32> Continuations{0};
	std::atomic<bool> bOnGameThread{false};
	TFuture<EGrpcStatus> Done = MakeUnaryCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), SilentPath, MakeRequest(TEXT("slow")), Options)
		.Next([&Continuations, &bOnGameThread](FGrpcResult<FEchoResponse> Result)
		{
			++Continuations;
			bOnGameThread = IsInGameThread();
			return Result.GetStatus();
		});

	// The game-thread deadline only ages when the game thread ticks: let the request reach the server
	// first (without ticking), so the cancel has a live HTTP/2 stream to reset.
	REQUIRE(WaitOnTransportThread(*Thread, [Server]() { return Server->GetSeenStreamIds().Num() >= 1; }));
	CHECK_FALSE(Done.IsReady());

	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get() == EGrpcStatus::DeadlineExceeded);
	CHECK(bOnGameThread.load());

	// The deadline cancelled the stream through the proxy: the server saw RST_STREAM.
	CHECK(WaitOnTransportThread(*Thread, [Server]() { return Server->DidObserveRstStream(); }));

	// Well past the deadline: still exactly one completion.
	for (int32 Tick = 0; Tick < 20; ++Tick)
	{
		TickOnce();
	}
	CHECK(Continuations.load() == 1);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread bidi call started on a worker is cancelled by the game thread before its start runs",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	// Never responds (the server runs handlers on END_STREAM, which this call never sends).
	Harness.Server->SetHandler(PipePath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& /*Responder*/)
		{
		});

	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call;
	// By reference: the captures outlive the worker, which is awaited below.
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call, &Channel]()
	{
		// Game-thread completion: the start is posted to the game thread. No deadline: it is virtual time
		// (0.01 s per tick) and would race a cold transport thread; a lost cancel fails the wall-clock pump.
		FGrpcCallOptions Options;
		Call = MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Channel, PipePath, Options);
	});
	Worker.Wait();
	REQUIRE(Call.IsValid());

	// No tick yet: the posted start has not run. The cancel must still reach the stream.
	Call->Cancel();
	TFuture<FGrpcError> Done = Call->OnComplete();
	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get().Status == EGrpcStatus::Cancelled);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread client-stream call started on a worker gets game-thread Write and WritesDone issued before its start runs",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	// Runs on END_STREAM (the half-close): replies with the concatenated request messages.
	Harness.Server->SetHandler(AccumulatePath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			for (const TArray<uint8>& Message : RequestMessages)
			{
				FEchoRequest Req;
				if (Req.ParseFromArray(Message))
				{
					Resp.Message += Req.Message;
				}
			}
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call, &Channel]()
	{
		// Game-thread completion. No deadline (virtual time, see above); a lost half-close fails the
		// wall-clock pump.
		FGrpcCallOptions Options;
		Call = MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Channel, AccumulatePath, Options);
	});
	Worker.Wait();
	REQUIRE(Call.IsValid());

	TArray<FString> Received; // game thread only
	Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp.Message); });

	// No tick yet: the posted start has not run. Both must queue behind it.
	CHECK(Call->Write(MakeRequest(TEXT("early"))));
	Call->WritesDone();
	TFuture<FGrpcError> Done = Call->OnComplete();
	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get().Status == EGrpcStatus::Ok);
	REQUIRE(Received.Num() == 1);
	CHECK(Received[0] == TEXT("early"));
}

TEST_CASE("GrpcCoreNghttp2::TransportThread WaitForReady from the game thread resolves Ready once, on the game thread",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	CHECK(Channel->GetConnectivityState() == EGrpcConnectivityState::Idle);

	// Attached before any connection exists, so the continuation runs where the promise is resolved.
	std::atomic<int32> Continuations{0};
	std::atomic<bool> bOnGameThread{false};
	TFuture<bool> Ready = Channel->WaitForReady(10.0).Next([&Continuations, &bOnGameThread](bool bReady)
	{
		bOnGameThread = IsInGameThread();
		++Continuations;
		return bReady;
	});

	// The first call creates the connection on the transport thread.
	TFuture<FGrpcResult<FEchoResponse>> First = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("first")), FGrpcCallOptions());
	REQUIRE(PumpUntilWallClock([&Ready, &First]() { return Ready.IsReady() && First.IsReady(); }));
	CHECK(Ready.Get());
	CHECK(First.Get().IsOk());
	CHECK(bOnGameThread.load());
	CHECK(Channel->GetConnectivityState() == EGrpcConnectivityState::Ready);

	for (int32 Tick = 0; Tick < 20; ++Tick)
	{
		TickOnce();
	}
	CHECK(Continuations.load() == 1);
}

TEST_CASE("GrpcCoreNghttp2::TransportThread WaitForReady timeout racing the connect resolves once (200x)",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	constexpr int32 Iterations = 200;
	int32 ReadyCount = 0;
	int32 TimeoutCount = 0;
	int32 WrongContinuationCount = 0;
	int32 FailedCalls = 0;
	for (int32 Iteration = 0; Iteration < Iterations; ++Iteration)
	{
		FNghttp2Harness Harness(MakeTransportThreadPolicy());
		REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
		RegisterEcho(Harness);
		TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();

		// The 1 ms timeout fires on the first game-thread tick (10 ms tick delta).
		std::atomic<int32> Continuations{0};
		TFuture<bool> Ready = Channel->WaitForReady(0.001).Next([&Continuations](bool bReady)
		{
			++Continuations;
			return bReady;
		});
		TFuture<FGrpcResult<FEchoResponse>> Call = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("race")), FGrpcCallOptions());

		// Read the connectivity state while the transport thread connects, for a varying time (0 to 120 us,
		// about the in-memory connect time), then tick (fires the timeout) somewhere in the connect.
		const double SpinUntil = FPlatformTime::Seconds() + 0.000003 * (Iteration % 41);
		while (FPlatformTime::Seconds() < SpinUntil)
		{
			(void)Channel->GetConnectivityState();
			FPlatformProcess::YieldThread();
		}
		REQUIRE(PumpUntilWallClock([&Ready, &Call]() { return Ready.IsReady() && Call.IsReady(); }));
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			TickOnce();
		}

		if (Continuations.load() != 1)
		{
			++WrongContinuationCount;
		}
		if (!Call.Get().IsOk())
		{
			++FailedCalls;
		}
		if (Ready.Get())
		{
			++ReadyCount;
		}
		else
		{
			++TimeoutCount;
		}
	}

	UE_LOGF(LogTemp, Display, "WaitForReady race: %d Ready, %d timed out", ReadyCount, TimeoutCount);
	INFO("Ready=" << ReadyCount << " TimedOut=" << TimeoutCount);
	CHECK(WrongContinuationCount == 0);
	CHECK(FailedCalls == 0);
	// Both outcomes are correct; the race is only covered when both occurred (see the cancel race above).
	if (ReadyCount == 0 || TimeoutCount == 0)
	{
		WARN("WaitForReady race covered only one outcome this run (Ready=" << ReadyCount << ", TimedOut=" << TimeoutCount << "): the race itself was not exercised");
	}
}

namespace
{
	const TCHAR* const StreamPath = TEXT("/grpc.test.v1.EchoService/Stream");

	// Runs on END_STREAM (the half-close): replies with the concatenated request messages, in order.
	void RegisterAccumulate(FNghttp2Harness& Harness)
	{
		Harness.Server->SetHandler(AccumulatePath,
			[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
			{
				FEchoResponse Resp;
				for (const TArray<uint8>& Message : RequestMessages)
				{
					FEchoRequest Req;
					if (Req.ParseFromArray(Message))
					{
						Resp.Message += Req.Message;
					}
				}
				Responder.PushMessage(Frame(Resp));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread a Write queued on the game thread before the start is not overtaken by a later Write and WritesDone",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterAccumulate(Harness);

	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call, &Channel]()
	{
		// Game-thread completion: the start is posted to the game-thread context.
		FGrpcCallOptions Options;
		Call = MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Channel, AccumulatePath, Options);
	});
	Worker.Wait();
	REQUIRE(Call.IsValid());

	TArray<FString> Received; // game thread only
	Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp.Message); });

	// Context queue: [start, LaterTask, queued Write(A)]. LaterTask runs after the start (the call is started
	// by then) but before Write(A)'s queued send. Its Write(B) and WritesDone must queue behind Write(A).
	TSharedRef<IGrpcExecutionContext> GameContext = Harness.GetTransport()->GetCompletionContext(EGrpcCompletionThread::GameThread);
	REQUIRE(GameContext->IsCurrent());
	bool bLaterRan = false;
	bool bLaterWriteOk = false;
	GameContext->Post([Call, &bLaterRan, &bLaterWriteOk]()
	{
		bLaterWriteOk = Call->Write(MakeRequest(TEXT("B")));
		Call->WritesDone();
		bLaterRan = true;
	});
	CHECK(Call->Write(MakeRequest(TEXT("A"))));

	TFuture<FGrpcError> Done = Call->OnComplete();
	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(bLaterRan);
	CHECK(bLaterWriteOk);
	CHECK(Done.Get().Status == EGrpcStatus::Ok);
	REQUIRE(Received.Num() == 1);
	CHECK(Received[0] == TEXT("AB"));
}

TEST_CASE("GrpcCoreNghttp2::TransportThread a Write queued from a worker is not overtaken by a game-thread Write and WritesDone after a non-context handoff",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterAccumulate(Harness);

	// Game-thread completion, started on the game thread: the start runs inline, so the call is started.
	TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call =
		MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), AccumulatePath, FGrpcCallOptions());
	REQUIRE(Call.IsValid());
	TArray<FString> Received; // game thread only
	Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp.Message); });

	// Worker: Write(A) is off the context, so its send is posted to the game-thread context.
	bool bWriteAOk = false;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call, &bWriteAOk]()
	{
		bWriteAOk = Call->Write(MakeRequest(TEXT("A")));
	});
	// Hand-off outside the context queue (no tick in between): Write(B) and WritesDone must queue behind A.
	Worker.Wait();
	CHECK(bWriteAOk);
	CHECK(Call->Write(MakeRequest(TEXT("B"))));
	Call->WritesDone();

	TFuture<FGrpcError> Done = Call->OnComplete();
	REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
	CHECK(Done.Get().Status == EGrpcStatus::Ok);
	REQUIRE(Received.Num() == 1);
	CHECK(Received[0] == TEXT("AB"));
}

TEST_CASE("GrpcCoreNghttp2::TransportThread Write after WritesDone returns false, inline and queued",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	// Inline: GameThread mode (explicit policy: the default is TransportThread), called on the game thread after the
	// start ran. A process that forces TransportThread mode cannot run this half.
	if (!IsGameThreadModeAvailable())
	{
		WARN("This process forces TransportThread mode; the inline (GameThread mode) half does not run");
	}
	else
	{
		FNghttp2Harness Harness(MakeGameThreadTestPolicy());
		REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::GameThread);
		RegisterAccumulate(Harness);
		TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call =
			MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), AccumulatePath, FGrpcCallOptions());
		REQUIRE(Call.IsValid());
		TArray<FString> Received;
		Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp.Message); });

		Call->WritesDone();
		CHECK_FALSE(Call->Write(MakeRequest(TEXT("late"))));

		TFuture<FGrpcError> Done = Call->OnComplete();
		REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
		CHECK(Done.Get().Status == EGrpcStatus::Ok);
		REQUIRE(Received.Num() == 1);
		CHECK(Received[0].IsEmpty());
	}

	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process; the inline half ran, the queued half needs it");
	}

	// Queued: TransportThread mode, started on a worker, called on the game thread before the start ran.
	{
		FNghttp2Harness Harness(MakeTransportThreadPolicy());
		REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
		RegisterAccumulate(Harness);
		TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
		TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call;
		TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call, &Channel]()
		{
			FGrpcCallOptions Options;
			Call = MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Channel, AccumulatePath, Options);
		});
		Worker.Wait();
		REQUIRE(Call.IsValid());
		TArray<FString> Received;
		Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp.Message); });

		Call->WritesDone();
		CHECK_FALSE(Call->Write(MakeRequest(TEXT("late"))));

		TFuture<FGrpcError> Done = Call->OnComplete();
		REQUIRE(PumpUntilWallClock([&Done]() { return Done.IsReady(); }));
		CHECK(Done.Get().Status == EGrpcStatus::Ok);
		REQUIRE(Received.Num() == 1);
		CHECK(Received[0].IsEmpty());
	}
}

TEST_CASE("GrpcCoreNghttp2::TransportThread endless server stream cancelled and released on a worker resets the stream and frees its slot",
	"[GrpcCoreNghttp2][TransportThreadCall][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	// One connection that allows one stream: a later call can only start once the cancelled stream freed
	// its slot on the client connection.
	FGrpcConnectionPolicy Policy = MakeTransportThreadPolicy();
	Policy.MaxConnections = 1;
	FNghttp2Harness Harness(Policy, /*InServerMaxConcurrentStreams=*/1);
	REQUIRE(Harness.GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);
	RegisterEcho(Harness);
	// Endless: one message, never finishes.
	Harness.Server->SetHandler(StreamPath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Resp.Message = TEXT("first");
			Responder.PushMessage(Frame(Resp));
		});

	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	TSharedRef<FTestGrpcServer> Server = Harness.GetServer();
	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();

	// Game-thread completion, started on the game thread (inline start).
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call =
		MakeServerStreamCall<FEchoRequest, FEchoResponse>(Channel, StreamPath, MakeRequest(TEXT("endless")), FGrpcCallOptions());
	REQUIRE(Call.IsValid());
	int32 Messages = 0; // game thread only
	Call->OnMessage().AddLambda([&Messages](const FEchoResponse& /*Resp*/) { ++Messages; });
	REQUIRE(PumpUntilWallClock([&Messages]() { return Messages >= 1; }));

	// Off the completion context: Cancel() posts to the game-thread context, then the only reference goes.
	TWeakPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> WeakCall = Call;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Call]()
	{
		Call->Cancel();
		Call.Reset();
	});
	Worker.Wait();
	REQUIRE_FALSE(Call.IsValid());

	// The posted cancel runs on the next game-thread tick; the server must see RST_STREAM.
	bool bRstSeen = false;
	CHECK(PumpUntilWallClock([&Thread, &Server, &bRstSeen]()
	{
		RunOnTransportThreadAndWait(*Thread, [&Server, &bRstSeen]() { bRstSeen = Server->DidObserveRstStream(); });
		return bRstSeen;
	}));
	int32 OpenStreams = -1;
	REQUIRE(RunOnTransportThreadAndWait(*Thread, [&Server, &OpenStreams]() { OpenStreams = Server->GetOpenStreamCount(); }));
	CHECK(OpenStreams == 0);

	// The call is freed once its close was delivered (the cancel keep-alive is released in Complete).
	CHECK(PumpUntilWallClock([&WeakCall]() { return !WeakCall.IsValid(); }));

	// The client slot is free again: a new call on the single one-stream connection completes.
	TFuture<FGrpcResult<FEchoResponse>> Next = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("next")), FGrpcCallOptions());
	REQUIRE(PumpUntilWallClock([&Next]() { return Next.IsReady(); }));
	CHECK(Next.Get().GetStatus() == EGrpcStatus::Ok);
}
