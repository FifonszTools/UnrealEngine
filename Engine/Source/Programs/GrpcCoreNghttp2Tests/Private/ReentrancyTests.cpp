// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// RE-ENTRANCY: user completion callbacks (TFuture continuations resolved from OnClosed) run synchronously
// INSIDE nghttp2_session_mem_recv2. Starting, cancelling or chaining calls from them must not re-enter the
// nghttp2 session (mem_send2 / mem_recv2 are not re-entrant). Each test drives real RPCs over the
// in-memory pipe and pumps the FTSTicker.
//
// TRANSPORT-THREAD COMPLETIONS: the tests above use game-thread completions, so in a TransportThread process
// their continuations run on the game thread, outside nghttp2. The "Transport-thread completion" tests use
// FGrpcCallOptions::CompletionThread = TransportThread on a TransportThread-policy transport: continuations run
// inline on the transport thread, inside the nghttp2 callback that closed the stream (mem_recv2). They force
// the TransportThread policy, so they run the same way in both processes, and skip when the process disables
// TransportThread mode (-GrpcTransportThread=0), where CompletionThread = TransportThread would fall back to
// the game thread. Every call and continuation is started from a transport-thread command, so no completion
// can run on the test thread.
//
// Not covered: these tests do not exercise the DeferredStreams path. Starts and cancels from a transport-thread
// completion always post (FNghttp2StreamProxy::Start/Cancel) and run at SessionCallDepth 0, so tests (a), (b)
// and (d) guard against Start/Cancel being made inline, not against the deferred path itself.

#include "CoreMinimal.h"
#include "TestHarness.h"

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

namespace
{
	using grpc::test::v1::FEchoRequest;
	using grpc::test::v1::FEchoResponse;
	using grpc::test::v1::FEchoServiceStub;

	using namespace UE::Grpc::Nghttp2;
	using namespace UE::Grpc::Nghttp2::Test;

	const TCHAR* const EchoPath = TEXT("/grpc.test.v1.EchoService/Echo");
	const TCHAR* const HangPath = TEXT("/grpc.test.v1.EchoService/Stream");
	const TCHAR* const TestAuthority = TEXT("nghttp2.test");

	void RegisterEcho(FNghttp2Harness& Harness)
	{
		Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
			[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
			{
				FEchoResponse Resp;
				if (RequestMessages.Num() > 0)
				{
					FEchoRequest Req;
					if (Req.ParseFromArray(RequestMessages[0])) { Resp.Message = Req.Message; }
				}
				Responder.PushMessage(Frame(Resp));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
	}

	// One sequential chain: each call is started from the previous call's completion continuation.
	struct FChain : TSharedFromThis<FChain>
	{
		TSharedPtr<FEchoServiceStub> Stub;
		int32 Id = 0;
		int32 Total = 0;
		int32 PayloadPad = 0;
		bool bCheckPayload = true;
		int32 Started = 0;
		int32 Succeeded = 0;
		int32 Failed = 0;
		bool bDone = false;

		void StartNext()
		{
			if (Started >= Total)
			{
				bDone = true;
				return;
			}
			FEchoRequest Req;
			Req.Message = FString::Printf(TEXT("c%d-%d-"), Id, Started) + FString::ChrN(PayloadPad, TEXT('x'));
			const FString Expected = Req.Message;
			++Started;
			TSharedRef<FChain> Self = AsShared();
			Stub->Echo(Req).Next([Self, Expected](const FGrpcResult<FEchoResponse>& Result)
			{
				if (Result.IsOk() && (!Self->bCheckPayload || Result.GetResponse().Message == Expected)) { ++Self->Succeeded; }
				else { ++Self->Failed; }
				Self->StartNext(); // new call from inside the completion callback
			});
		}
	};

	// False when the process disables TransportThread mode (-GrpcTransportThread=0, cvar, no multithreading).
	bool TransportThreadModeAvailable()
	{
		return ShouldUseTransportThread(EGrpcThreadPolicy::TransportThread);
	}

	// Runs Fn when it goes out of scope unless dismissed. Used to break reference cycles when a REQUIRE throws.
	template <typename FuncType>
	struct TFailureGuard
	{
		FuncType Fn;
		bool bActive = true;
		explicit TFailureGuard(FuncType&& InFn) : Fn(MoveTemp(InFn)) {}
		~TFailureGuard() { if (bActive) { Fn(); } }
		void Dismiss() { bActive = false; }
	};

	FGrpcConnectionPolicy MakeTransportThreadPolicy()
	{
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		return Policy;
	}

	FGrpcCallOptions MakeTransportCompletionOptions()
	{
		FGrpcCallOptions Options;
		Options.CompletionThread = EGrpcCompletionThread::TransportThread;
		return Options;
	}

	FEchoRequest MakeRequest(const FString& Message)
	{
		FEchoRequest Request;
		Request.Message = Message;
		return Request;
	}

	// One sequential chain with transport-thread completion: each call starts inline from the previous call's
	// continuation, which runs on the transport thread inside the nghttp2 callback that closed the stream. Chain
	// state is touched only on the transport thread (the first StartNext runs in a transport-thread command); the
	// test thread reads only the atomics.
	struct FTransportChain : TSharedFromThis<FTransportChain>
	{
		TSharedPtr<FGrpcChannel> Channel;
		TSharedPtr<IGrpcExecutionContext> TransportContext;
		int32 Id = 0;
		int32 Total = 0;
		int32 Started = 0; // transport thread only
		std::atomic<int32> Succeeded{0};
		std::atomic<int32> Failed{0};
		std::atomic<int32> OffTransportThread{0};
		std::atomic<bool> bDone{false};

		void StartNext()
		{
			if (!TransportContext->IsCurrent())
			{
				++OffTransportThread;
			}
			if (Started >= Total)
			{
				bDone = true;
				return;
			}
			const FString Expected = FString::Printf(TEXT("t%d-%d"), Id, Started);
			++Started;
			TSharedRef<FTransportChain> Self = AsShared();
			MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel.ToSharedRef(), EchoPath, MakeRequest(Expected), MakeTransportCompletionOptions())
				.Next([Self, Expected](const FGrpcResult<FEchoResponse>& Result)
				{
					if (Result.IsOk() && Result.GetResponse().Message == Expected) { ++Self->Succeeded; }
					else { ++Self->Failed; }
					Self->StartNext(); // new call from inside the transport-thread completion
				});
		}
	};

	// Runs NumChains x CallsPerChain transport-thread-completion chains to completion and checks every call.
	void RunTransportChains(int32 NumChains, int32 CallsPerChain)
	{
		FNghttp2Harness Harness(MakeTransportThreadPolicy());
		REQUIRE(Harness.IsTransportThreadMode());
		RegisterEcho(Harness);
		TSharedRef<IGrpcExecutionContext> Context = Harness.GetTransport()->GetCompletionContext(EGrpcCompletionThread::TransportThread);
		REQUIRE_FALSE(Context->IsCurrent());

		TArray<TSharedRef<FTransportChain>> Chains;
		for (int32 i = 0; i < NumChains; ++i)
		{
			TSharedRef<FTransportChain> Chain = MakeShared<FTransportChain>();
			Chain->Channel = Harness.GetChannel();
			Chain->TransportContext = Context;
			Chain->Id = i;
			Chain->Total = CallsPerChain;
			Chains.Add(Chain);
		}
		// Failure path: a chain's continuation holds the chain, which holds the channel. Stop the chains on the
		// transport thread so no new call starts and the cycle ends.
		TFailureGuard StopChains([Chains, Context]()
		{
			for (const TSharedRef<FTransportChain>& Chain : Chains)
			{
				Context->Post([Chain]() { Chain->Total = 0; Chain->Channel.Reset(); });
			}
		});
		for (const TSharedRef<FTransportChain>& Chain : Chains)
		{
			Context->Post([Chain]() { Chain->StartNext(); });
		}

		REQUIRE(PumpUntil([&]()
		{
			for (const TSharedRef<FTransportChain>& Chain : Chains) { if (!Chain->bDone.load()) { return false; } }
			return true;
		}, 20000));

		int32 Succeeded = 0;
		int32 Failed = 0;
		int32 OffTransportThread = 0;
		for (const TSharedRef<FTransportChain>& Chain : Chains)
		{
			Succeeded += Chain->Succeeded.load();
			Failed += Chain->Failed.load();
			OffTransportThread += Chain->OffTransportThread.load();
		}
		CHECK(Succeeded == NumChains * CallsPerChain);
		CHECK(Failed == 0);
		CHECK(OffTransportThread == 0); // every start and continuation ran on the transport thread
		StopChains.Dismiss();
	}
}

TEST_CASE("Nghttp2::Unary call started from a completion callback succeeds", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	FNghttp2Harness Harness;
	RegisterEcho(Harness);

	TSharedRef<FChain> Chain = MakeShared<FChain>();
	Chain->Stub = MakeShared<FEchoServiceStub>(Harness.GetChannel());
	Chain->Total = 200;
	Chain->StartNext();

	REQUIRE(PumpUntil([&]() { return Chain->bDone; }, 20000));
	CHECK(Chain->Succeeded == 200);
	CHECK(Chain->Failed == 0);
}

TEST_CASE("Nghttp2::Many concurrent chains started from completions", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	FNghttp2Harness Harness;
	RegisterEcho(Harness);

	TSharedRef<FEchoServiceStub> Stub = MakeShared<FEchoServiceStub>(Harness.GetChannel());
	TArray<TSharedRef<FChain>> Chains;
	for (int32 i = 0; i < 64; ++i)
	{
		TSharedRef<FChain> Chain = MakeShared<FChain>();
		Chain->Stub = Stub;
		Chain->Id = i;
		Chain->Total = 20;
		Chains.Add(Chain);
	}
	for (const TSharedRef<FChain>& Chain : Chains)
	{
		Chain->StartNext();
	}

	REQUIRE(PumpUntil([&]()
	{
		for (const TSharedRef<FChain>& Chain : Chains) { if (!Chain->bDone) { return false; } }
		return true;
	}, 20000));

	int32 Succeeded = 0;
	int32 Failed = 0;
	for (const TSharedRef<FChain>& Chain : Chains) { Succeeded += Chain->Succeeded; Failed += Chain->Failed; }
	CHECK(Succeeded == 64 * 20);
	CHECK(Failed == 0);
}

TEST_CASE("Nghttp2::Cancel and new call from inside OnClosed", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	FNghttp2Harness Harness;
	RegisterEcho(Harness);
	// Stream handler never responds: that call stays in flight until cancelled.
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Stream"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder&) {});

	FEchoServiceStub Stub(Harness.GetChannel());

	constexpr int32 Rounds = 20;
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		FEchoRequest HangReq;
		HangReq.Message = TEXT("hang");
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Hung = Stub.Stream(HangReq);
		REQUIRE(Hung.IsValid());
		TFuture<FGrpcError> HungComplete = Hung->OnComplete();

		// The trigger call's completion cancels the hung call and starts a new call.
		TSharedRef<TFuture<FGrpcResult<FEchoResponse>>> Second = MakeShared<TFuture<FGrpcResult<FEchoResponse>>>();
		TSharedRef<bool> bSecondStarted = MakeShared<bool>(false);
		FEchoRequest TriggerReq;
		TriggerReq.Message = TEXT("trigger");
		TFuture<FGrpcResult<FEchoResponse>> Trigger = Stub.Echo(TriggerReq);
		TFuture<int32> Done = Trigger.Next([&Stub, Hung, Second, bSecondStarted](const FGrpcResult<FEchoResponse>& /*Result*/)
		{
			Hung->Cancel();
			FEchoRequest Req;
			Req.Message = TEXT("second");
			*Second = Stub.Echo(Req);
			*bSecondStarted = true;
			return 0;
		});

		REQUIRE(PumpUntil([&]() { return Done.IsReady() && *bSecondStarted && Second->IsReady() && HungComplete.IsReady(); }));
		CHECK(HungComplete.Get().Status == EGrpcStatus::Cancelled);
		const FGrpcResult<FEchoResponse>& SecondResult = Second->Get();
		CHECK(SecondResult.IsOk());
		if (SecondResult.IsOk()) { CHECK(SecondResult.GetResponse().Message == TEXT("second")); }
	}
}

TEST_CASE("Nghttp2::Call started from the completion of a cancelled call", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// Cancel() submits RST_STREAM; the stream closes while nghttp2 is SENDING it (inside mem_send2), so
	// the OnClosed continuation below runs inside mem_send2 and starts a new call from there.
	FNghttp2Harness Harness;
	RegisterEcho(Harness);
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Stream"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder&) {});

	FEchoServiceStub Stub(Harness.GetChannel());

	constexpr int32 Rounds = 20;
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		const int32 SeenBefore = Harness.Server->GetSeenStreamIds().Num();
		FEchoRequest HangReq;
		HangReq.Message = TEXT("hang");
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Hung = Stub.Stream(HangReq);
		REQUIRE(Hung.IsValid());

		TSharedRef<TFuture<FGrpcResult<FEchoResponse>>> Next = MakeShared<TFuture<FGrpcResult<FEchoResponse>>>();
		TSharedRef<EGrpcStatus> HungStatus = MakeShared<EGrpcStatus>(EGrpcStatus::Ok);
		TSharedRef<bool> bStarted = MakeShared<bool>(false);
		TFuture<int32> Chained = Hung->OnComplete().Next([&Stub, Next, HungStatus, bStarted](const FGrpcError& Error)
		{
			*HungStatus = Error.Status;
			FEchoRequest Req;
			Req.Message = TEXT("after-cancel");
			*Next = Stub.Echo(Req);
			*bStarted = true;
			return 0;
		});

		REQUIRE(PumpUntil([&]() { return Harness.Server->GetSeenStreamIds().Num() >= SeenBefore + 1; }));
		Hung->Cancel();

		REQUIRE(PumpUntil([&]() { return Chained.IsReady() && *bStarted && Next->IsReady(); }));
		CHECK(*HungStatus == EGrpcStatus::Cancelled);
		const FGrpcResult<FEchoResponse>& Result = Next->Get();
		CHECK(Result.IsOk());
		if (Result.IsOk()) { CHECK(Result.GetResponse().Message == TEXT("after-cancel")); }
	}
}

TEST_CASE("Nghttp2::Chains from completions when the server replies before the request body is sent", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// The server answers on HEADERS while large request bodies are still queued behind flow control, so the
	// client stream closes (inside mem_recv2) with its own DATA item still pending in nghttp2.
	FNghttp2Harness Harness;
	RegisterEcho(Harness);
	Harness.Server->SetRespondOnHeaders(TEXT("/grpc.test.v1.EchoService/Echo"));

	TSharedRef<FEchoServiceStub> Stub = MakeShared<FEchoServiceStub>(Harness.GetChannel());
	TArray<TSharedRef<FChain>> Chains;
	for (int32 i = 0; i < 32; ++i)
	{
		TSharedRef<FChain> Chain = MakeShared<FChain>();
		Chain->Stub = Stub;
		Chain->Id = i;
		Chain->Total = 10;
		Chain->PayloadPad = 300 * 1024;
		Chain->bCheckPayload = false;
		Chains.Add(Chain);
	}
	for (const TSharedRef<FChain>& Chain : Chains)
	{
		Chain->StartNext();
	}

	REQUIRE(PumpUntil([&]()
	{
		for (const TSharedRef<FChain>& Chain : Chains) { if (!Chain->bDone) { return false; } }
		return true;
	}, 50000));

	int32 Succeeded = 0;
	int32 Failed = 0;
	for (const TSharedRef<FChain>& Chain : Chains) { Succeeded += Chain->Succeeded; Failed += Chain->Failed; }
	CHECK(Succeeded == 32 * 10);
	CHECK(Failed == 0);
}

TEST_CASE("Nghttp2::More calls than the pending-queue cap started from one completion", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// Calls started inside a callback are deferred and are NOT subject to MaxPendingStreamsPerConnection;
	// the transport sees them as load, so the subchannel pool grows past one connection.
	// TransportThread mode: the completion runs on the game thread and each start is a posted command. A free
	// transport thread would drain those commands while the burst is still being posted and pump in between,
	// so early calls can finish before later ones are admitted and the load never reaches the 100-stream cap
	// (the pool then correctly stays at one connection). Holding the thread queues the whole burst so it runs
	// back to back in one drain before any pump, as the deferred starts do in GameThread mode.
	for (const int32 MaxPending : { 0, 1, 100 })
	{
		FGrpcConnectionPolicy Policy;
		Policy.MaxPendingStreamsPerConnection = MaxPending;
		Policy.KeepAliveIntervalSeconds = 0.0;
		FNghttp2Harness Harness(Policy);
		RegisterEcho(Harness);
		FEchoServiceStub Stub(Harness.GetChannel());

		constexpr int32 NumCalls = 150;
		TSharedRef<TArray<TFuture<FGrpcResult<FEchoResponse>>>> Calls = MakeShared<TArray<TFuture<FGrpcResult<FEchoResponse>>>>();
		TSharedRef<bool> bStarted = MakeShared<bool>(false);
		FEchoRequest TriggerReq;
		TriggerReq.Message = TEXT("trigger");
		TFuture<int32> Done = Stub.Echo(TriggerReq).Next([&Stub, Calls, bStarted](const FGrpcResult<FEchoResponse>& /*Result*/)
		{
			FTransportThreadHold Hold; // no-op in GameThread mode; game-thread completion, so holding cannot deadlock
			for (int32 i = 0; i < NumCalls; ++i)
			{
				FEchoRequest Req;
				Req.Message = FString::Printf(TEXT("m%d"), i);
				Calls->Add(Stub.Echo(Req));
			}
			*bStarted = true;
			return 0;
		});

		REQUIRE(PumpUntil([&]() { return Done.IsReady() && *bStarted; }));
		REQUIRE(PumpUntil([&]()
		{
			for (const TFuture<FGrpcResult<FEchoResponse>>& Call : *Calls) { if (!Call.IsReady()) { return false; } }
			return true;
		}, 5000));

		int32 Succeeded = 0;
		for (int32 i = 0; i < Calls->Num(); ++i)
		{
			const FGrpcResult<FEchoResponse>& Result = (*Calls)[i].Get();
			if (Result.IsOk() && Result.GetResponse().Message == FString::Printf(TEXT("m%d"), i)) { ++Succeeded; }
		}
		CHECK(Succeeded == NumCalls);
		// 150 loads exceed one connection's 100-stream cap, so the pool must have grown.
		CHECK(Harness.GetConnectionsCreated() > 1);
	}
}

TEST_CASE("Nghttp2::Releasing the channel from inside OnMessageBytes does not crash", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// A user message handler drops the stub, channel and transport mid-callback (inside mem_recv2). The
	// transport destructor shuts the connection down and fails the stream while its data callback is live.
	FNghttp2Harness Harness;
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Stream"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder& Responder)
		{
			for (int32 i = 0; i < 3; ++i)
			{
				FEchoResponse Resp;
				Resp.Message = TEXT("x");
				Resp.Index = i;
				Responder.PushMessage(Frame(Resp));
			}
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	TSharedPtr<FEchoServiceStub> Stub = MakeShared<FEchoServiceStub>(Harness.GetChannel());
	FEchoRequest Req;
	Req.Message = TEXT("s");
	Req.Repeat = 3;
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call = Stub->Stream(Req);
	REQUIRE(Call.IsValid());
	TFuture<FGrpcError> Complete = Call->OnComplete();

	int32 Messages = 0;
	Call->OnMessage().AddLambda([&](const FEchoResponse& /*Resp*/)
	{
		++Messages;
		Stub.Reset();
		Harness.Channel.Reset();
		Harness.Transport.Reset();
	});

	const bool bTransportThreadMode = Harness.IsTransportThreadMode();
	REQUIRE(PumpUntilReady(Complete));
	CHECK(Messages >= 1);
	const EGrpcStatus Status = Complete.Get().Status;
	if (!bTransportThreadMode)
	{
		// GameThread mode: the handler runs inside mem_recv2 before the trailers in the same buffer are
		// processed, so shutdown fails the in-flight stream as client-cancelled.
		CHECK(Status == EGrpcStatus::Cancelled);
	}
	else
	{
		// TransportThread mode: messages reach the game thread through posted closures, so the transport thread
		// has usually processed the trailers (close Ok already queued) before the handler releases the transport.
		// Either the queued Ok or the shutdown's Cancelled is correct; the point is no crash and one completion.
		CHECK((Status == EGrpcStatus::Cancelled || Status == EGrpcStatus::Ok));
	}
}

TEST_CASE("Nghttp2::Chains from completions on a saturated pool do not spuriously fail", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// One connection, 2 submit slots, a 2-deep queue. Four chains keep it full; each completion (inside
	// mem_recv2) starts the next call. The freed slot must go to a queued stream first, so no call is rejected.
	FGrpcConnectionPolicy Policy;
	Policy.MaxConnections = 1;
	Policy.MaxConcurrentStreamsPerConnection = 2;
	Policy.MaxPendingStreamsPerConnection = 2;
	Policy.KeepAliveIntervalSeconds = 0.0;
	FNghttp2Harness Harness(Policy);
	RegisterEcho(Harness);

	TSharedRef<FEchoServiceStub> Stub = MakeShared<FEchoServiceStub>(Harness.GetChannel());
	TArray<TSharedRef<FChain>> Chains;
	for (int32 i = 0; i < 4; ++i)
	{
		TSharedRef<FChain> Chain = MakeShared<FChain>();
		Chain->Stub = Stub;
		Chain->Id = i;
		Chain->Total = 50;
		Chains.Add(Chain);
	}
	for (const TSharedRef<FChain>& Chain : Chains)
	{
		Chain->StartNext();
	}

	REQUIRE(PumpUntil([&]()
	{
		for (const TSharedRef<FChain>& Chain : Chains) { if (!Chain->bDone) { return false; } }
		return true;
	}, 20000));

	int32 Succeeded = 0;
	int32 Failed = 0;
	for (const TSharedRef<FChain>& Chain : Chains) { Succeeded += Chain->Succeeded; Failed += Chain->Failed; }
	CHECK(Succeeded == 4 * 50);
	CHECK(Failed == 0);
}

TEST_CASE("Nghttp2::Transport-thread completion: chain of unary calls each started from the previous completion", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	RunTransportChains(1, 200);
}

TEST_CASE("Nghttp2::Transport-thread completion: many concurrent chains", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	RunTransportChains(64, 20);
}

TEST_CASE("Nghttp2::Transport-thread completion: releasing the channel and transport from inside it does not crash", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	// A transport-thread continuation drops the last channel and transport references while it runs inside
	// mem_recv2 (the trigger call's stream close). The transport destructor then runs on the transport thread and
	// takes its synchronous branch: Conn->Shutdown() inline, inside the session callback, which closes the other
	// in-flight streams (their transport-thread completions run nested in this one). The test thread pins the
	// transport thread while it waits, so the instance is reaped only once that pin is released.
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}

	// Raw stream with transport-thread completion. Started and bound on the transport thread. The close handler
	// releases the stream (breaking the Call <-> proxy delegate cycle) only after two more transport-thread
	// passes. The proxy is the stream's only strong reference: it must outlive the inline shutdown, FailAllStreams
	// and the session deletion, so a duplicate close would still reach it and be counted (a dead proxy drops it
	// silently). A live proxy keeps the transport thread running, so it cannot be held until after the wait.
	struct FHungCall
	{
		TSharedPtr<IGrpcClientStream> Stream; // transport thread only
		std::atomic<int32> Closes{0};
		std::atomic<int32> Status{-1};
	};
	struct FReleaseState
	{
		// The only channel / transport references once the test hands them over.
		TSharedPtr<FGrpcChannel> Channel;
		TSharedPtr<FNghttp2Transport> Transport;
		TWeakPtr<FNghttp2Transport> WeakTransport;
		std::atomic<int32> TriggerCompletions{0};
		std::atomic<int32> TriggerStatus{-1};
		std::atomic<bool> bOnTransportThread{false};
		std::atomic<bool> bTransportDestroyedInline{false};
	};

	constexpr int32 Rounds = 5;
	constexpr int32 NumHung = 8;
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		FNghttp2Harness Harness(MakeTransportThreadPolicy());
		REQUIRE(Harness.IsTransportThreadMode());
		RegisterEcho(Harness);
		// Never responds: those streams stay in flight until the shutdown closes them.
		Harness.SetHandler(HangPath, [](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder&) {});

		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		TSharedRef<IGrpcExecutionContext> Context = Harness.GetTransport()->GetCompletionContext(EGrpcCompletionThread::TransportThread);

		TArray<TSharedRef<FHungCall>> Hung;
		for (int32 i = 0; i < NumHung; ++i)
		{
			Hung.Add(MakeShared<FHungCall>());
		}
		{
			FGrpcMetadata Headers;
			UE::Grpc::BuildRequestHeaders(TestAuthority, HangPath, FGrpcCallOptions(), Headers);
			const TArray<uint8> Framed = Frame(MakeRequest(TEXT("hang")));
			TSharedRef<IGrpcTransport> Transport = Harness.GetTransport();
			Thread->Post([Transport, Hung, Headers, Framed, Context]()
			{
				for (const TSharedRef<FHungCall>& Call : Hung)
				{
					TSharedRef<IGrpcClientStream> Stream = Transport->StartStream(TestAuthority, TEXT("https"), HangPath, Headers, EGrpcCompletionThread::TransportThread);
					Stream->OnClosed().BindLambda([Call, Context](EGrpcStatus Status, const FGrpcMetadata& /*Trailers*/)
					{
						Call->Status = (int32)Status;
						++Call->Closes;
						Context->Post([Call, Context]() { Context->Post([Call]() { Call->Stream.Reset(); }); });
					});
					Stream->SendMessage(TArray<uint8>(Framed));
					Stream->SendWritesDone();
					Call->Stream = Stream;
				}
			});
		}
		// Failure path: break the Call <-> proxy delegate cycle on the transport thread.
		TFailureGuard ReleaseStreams([Hung, Context]()
		{
			Context->Post([Hung]() { for (const TSharedRef<FHungCall>& Call : Hung) { Call->Stream.Reset(); } });
		});
		REQUIRE(PumpUntil([&]() { return Harness.Server->GetSeenStreamIds().Num() >= NumHung; }));

		// Hand the last references over, then start the trigger call on the transport thread (inline: its
		// completion context is current there), so the test thread holds nothing when it completes.
		TSharedRef<FReleaseState> Release = MakeShared<FReleaseState>();
		Release->Channel = Harness.Channel;
		Release->Transport = Harness.Transport;
		Release->WeakTransport = Harness.Transport;
		Harness.Channel.Reset();
		Harness.Transport.Reset();
		// Failure path: the trigger may not have run, so drop the channel and transport ourselves.
		TFailureGuard ReleaseTransport([Release, Context]()
		{
			Context->Post([Release]() { Release->Channel.Reset(); Release->Transport.Reset(); });
		});
		Thread->Post([Release, Context]()
		{
			TSharedRef<FGrpcChannel> Channel = Release->Channel.ToSharedRef();
			MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("trigger")), MakeTransportCompletionOptions())
				.Next([Release, Context](const FGrpcResult<FEchoResponse>& Result)
				{
					Release->bOnTransportThread = Context->IsCurrent();
					Release->TriggerStatus = (int32)Result.GetStatus();
					Release->Channel.Reset();
					Release->Transport.Reset();
					Release->bTransportDestroyedInline = !Release->WeakTransport.IsValid();
					++Release->TriggerCompletions;
				});
		});
		Thread.Reset();

		REQUIRE(PumpUntil([&]()
		{
			if (Release->TriggerCompletions.load() < 1) { return false; }
			for (const TSharedRef<FHungCall>& Call : Hung) { if (Call->Closes.load() < 1) { return false; } }
			return true;
		}, 2000));
		// Once the thread is gone nothing else can be delivered, so a wrong second close would show up now.
		const bool bTransportThreadStopped = FGrpcTransportThread::WaitForAllInstancesStopped(10.0);
		CHECK(bTransportThreadStopped);
		TickOnce();
		TickOnce();
		CHECK(Release->TriggerCompletions.load() == 1);
		CHECK(Release->TriggerStatus.load() == (int32)EGrpcStatus::Ok);
		CHECK(Release->bOnTransportThread.load());
		CHECK(Release->bTransportDestroyedInline.load()); // the destructor ran inside the completion
		int32 WrongCloseCount = 0;
		int32 NotCancelled = 0;
		for (const TSharedRef<FHungCall>& Call : Hung)
		{
			WrongCloseCount += (Call->Closes.load() != 1) ? 1 : 0;
			NotCancelled += (Call->Status.load() != (int32)EGrpcStatus::Cancelled) ? 1 : 0;
		}
		CHECK(WrongCloseCount == 0);
		CHECK(NotCancelled == 0);
		ReleaseStreams.Dismiss();
		ReleaseTransport.Dismiss();
	}
}

TEST_CASE("Nghttp2::Transport-thread completion: cancel another call and start a new one from inside it", "[GrpcCoreNghttp2][Reentrancy][MustPass]")
{
	if (!TransportThreadModeAvailable())
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	FNghttp2Harness Harness(MakeTransportThreadPolicy());
	REQUIRE(Harness.IsTransportThreadMode());
	RegisterEcho(Harness);
	// Stream handler never responds: that call stays in flight until cancelled.
	Harness.SetHandler(HangPath, [](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder&) {});

	TSharedRef<FGrpcChannel> Channel = Harness.GetChannel();
	TSharedRef<IGrpcExecutionContext> Context = Harness.GetTransport()->GetCompletionContext(EGrpcCompletionThread::TransportThread);

	struct FRound
	{
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Hung; // set before the trigger is posted
		TFuture<FGrpcResult<FEchoResponse>> Second; // published by bSecondStarted
		std::atomic<bool> bSecondStarted{false};
		std::atomic<int32> TriggerCompletions{0};
		std::atomic<bool> bOnTransportThread{false};
	};

	constexpr int32 Rounds = 20;
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		const int32 SeenBefore = Harness.Server->GetSeenStreamIds().Num();
		TSharedRef<FRound> State = MakeShared<FRound>();
		State->Hung = MakeServerStreamCall<FEchoRequest, FEchoResponse>(Channel, HangPath, MakeRequest(TEXT("hang")), MakeTransportCompletionOptions());
		REQUIRE(State->Hung.IsValid());
		TFuture<FGrpcError> HungComplete = State->Hung->OnComplete();
		// Failure path: State holds the hung call and the trigger continuation holds State. Drop the call on the
		// transport thread so the cycle ends.
		TFailureGuard ReleaseHung([State, Context]() { Context->Post([State]() { State->Hung.Reset(); }); });
		REQUIRE(PumpUntil([&]() { return Harness.Server->GetSeenStreamIds().Num() >= SeenBefore + 1; }));

		// The trigger starts on the transport thread, so its continuation is attached before it can complete and
		// runs inline there, inside mem_recv2: it cancels the hung call and starts a new call.
		Context->Post([State, Channel, Context]()
		{
			MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("trigger")), MakeTransportCompletionOptions())
				.Next([State, Channel, Context](const FGrpcResult<FEchoResponse>& /*Result*/)
				{
					State->bOnTransportThread = Context->IsCurrent();
					State->Hung->Cancel();
					State->Second = MakeUnaryCall<FEchoRequest, FEchoResponse>(Channel, EchoPath, MakeRequest(TEXT("second")), MakeTransportCompletionOptions());
					State->bSecondStarted = true;
					++State->TriggerCompletions;
				});
		});

		REQUIRE(PumpUntil([&]() { return State->bSecondStarted.load() && State->Second.IsReady() && HungComplete.IsReady(); }));
		CHECK(State->TriggerCompletions.load() == 1);
		CHECK(State->bOnTransportThread.load());
		CHECK(HungComplete.Get().Status == EGrpcStatus::Cancelled);
		const FGrpcResult<FEchoResponse>& SecondResult = State->Second.Get();
		CHECK(SecondResult.IsOk());
		if (SecondResult.IsOk()) { CHECK(SecondResult.GetResponse().Message == TEXT("second")); }
		State->Hung.Reset();
		ReleaseHung.Dismiss();
	}
}
