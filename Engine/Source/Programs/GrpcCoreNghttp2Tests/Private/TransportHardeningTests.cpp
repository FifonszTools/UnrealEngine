// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// nghttp2 transport hardening (review-panel Unit 4), over the in-memory byte transport unless noted:
// - received header list limit: a response header block over 16 KiB (name + value + 32 per field) or over 256
//   fields resets the stream and completes the call RESOURCE_EXHAUSTED;
// - a non-gRPC answer (HTTP :status without grpc-status) maps per gRPC http-grpc-status-mapping (503 Unavailable,
//   401 Unauthenticated, 404 Unimplemented), and its body (an error page) is not read as gRPC messages;
// - 1xx informational responses (100, 103) before the final response are skipped;
// - Cancel() while the connection is still connecting completes the call Cancelled at once (not after the
//   connect timeout, and not as Unavailable);
// - the socket byte transport tries every resolved address (real loopback sockets, addresses injected through
//   the resolver seam);
// - receive backpressure: data posted to a completion context that does not drain stays bounded by the HTTP/2
//   receive window, and flows again once it drains;
// - pump fairness: a connection that keeps receiving (window refilled inline) yields after its per-pass read
//   budget, so another connection on the same thread still makes progress.
// Runs in the process's thread mode (default TransportThread; the GameThread run uses -GrpcTransportThread=0).

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcCalls.h"
#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"

#include "ByteTransport/FSocketByteTransport.h"
#include "ByteTransport/IGrpcByteTransport.h"
#include "Nghttp2/Nghttp2Common.h"
#include "Nghttp2/Nghttp2Transport.h"

#include "IPAddress.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"

#include "Harness/GrpcNghttp2TestUtils.h"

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
	const TCHAR* const StreamPath = TEXT("/grpc.test.v1.EchoService/Stream");

	FEchoResponse MakeResponse(int32 PayloadChars)
	{
		FEchoResponse Response;
		Response.Message = FString::ChrN(PayloadChars, TEXT('x'));
		return Response;
	}

	// Unary call whose response HEADERS carry Extra; completes with the call's status.
	EGrpcStatus RunUnaryWithResponseHeaders(const FGrpcMetadata& Extra, FNghttp2Harness& Harness)
	{
		Harness.Server->SetHandler(EchoPath,
			[Extra](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
			{
				Responder.SetResponseHeaders(Extra);
				FEchoResponse Response;
				Response.Message = TEXT("ok");
				Responder.PushMessage(Frame(Response));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
		FEchoServiceStub Stub(Harness.GetChannel());
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(FEchoRequest());
		if (!PumpUntilReady(Future))
		{
			FAIL_CHECK("unary call did not complete");
			return EGrpcStatus::Unknown;
		}
		return Future.Get().IsOk() ? EGrpcStatus::Ok : Future.Get().GetError().Status;
	}

	EGrpcStatus RunUnaryWithHttpStatus(int32 HttpStatus, FString* OutMessage = nullptr, const FString& Body = FString(),
		const FString& ContentType = TEXT("text/plain"))
	{
		FNghttp2Harness Harness;
		Harness.Server->SetHandler(EchoPath,
			[HttpStatus, Body, ContentType](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
			{
				Responder.FinishWithHttpStatus(HttpStatus, Body, ContentType);
			});
		FEchoServiceStub Stub(Harness.GetChannel());
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(FEchoRequest());
		if (!PumpUntilReady(Future))
		{
			FAIL_CHECK("unary call did not complete");
			return EGrpcStatus::Unknown;
		}
		if (Future.Get().IsOk())
		{
			return EGrpcStatus::Ok;
		}
		if (OutMessage != nullptr)
		{
			*OutMessage = Future.Get().GetError().Message;
		}
		return Future.Get().GetError().Status;
	}

	// A byte transport that never finishes connecting (a black-holed address).
	class FStuckConnectingByteTransport : public IGrpcByteTransport
	{
	public:
		virtual void Connect(const FString&, uint16, const FString&) override { State = EGrpcByteConnState::Connecting; }
		virtual FGrpcByteResult Tick() override
		{
			return State == EGrpcByteConnState::Closed ? FGrpcByteResult::Closed() : FGrpcByteResult::Waiting();
		}
		virtual FGrpcByteResult Write(TArrayView<const uint8>) override { return FGrpcByteResult::MakeError(TEXT("not connected")); }
		virtual FGrpcByteResult Read(TArrayView<uint8>) override { return FGrpcByteResult::MakeError(TEXT("not connected")); }
		virtual void Close() override { State = EGrpcByteConnState::Closed; }
		virtual EGrpcByteConnState GetState() const override { return State; }
		virtual FString GetNegotiatedAlpn() const override { return FString(); }

	private:
		EGrpcByteConnState State = EGrpcByteConnState::Idle;
	};

	// A loopback port nothing listens on: bound and never listened on, and kept bound by the caller for the whole
	// test so no other socket can take the port (a connect to it is refused, or on some platforms unanswered; the
	// per-address timeout covers both). Where sockets poll with select() (Android and platforms without poll()) the refused connect
	// polls writable with no error state: the transport must not take it for connected (ProbeWritableConnect). Returns 0 and no socket when it cannot be bound.
	uint16 BindClosedLoopbackPort(ISocketSubsystem* Subsystem, FSocket*& OutHeld)
	{
		OutHeld = nullptr;
		FSocket* Temp = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcClosedPort"), false);
		if (Temp == nullptr)
		{
			return 0;
		}
		TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr();
		Addr->SetIp(0x7f000001);
		Addr->SetPort(0);
		if (!Temp->Bind(*Addr))
		{
			Temp->Close();
			Subsystem->DestroySocket(Temp);
			return 0;
		}
		OutHeld = Temp;
		return uint16(Temp->GetPortNo());
	}

	TSharedRef<FInternetAddr> MakeLoopbackAddr(ISocketSubsystem* Subsystem, uint16 Port)
	{
		TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr();
		Addr->SetIp(0x7f000001);
		Addr->SetPort(Port);
		return Addr;
	}

	// Ticks the socket transport (as its connection would) until it leaves Connecting or the timeout passes.
	EGrpcByteConnState DriveConnect(IGrpcByteTransport& Transport, double TimeoutSeconds)
	{
		const double End = FPlatformTime::Seconds() + TimeoutSeconds;
		while (Transport.GetState() == EGrpcByteConnState::Connecting && FPlatformTime::Seconds() < End)
		{
			Transport.Tick();
			FPlatformProcess::Sleep(0.002f);
		}
		return Transport.GetState();
	}
}

TEST_CASE("GrpcCoreNghttp2::A response header block over the size limit resets the stream as ResourceExhausted", "[GrpcCoreNghttp2][Hardening][HeaderLimit][MustPass]")
{
	FNghttp2Harness Harness;
	// 20 fields of ~1 KiB: about 21 KiB by the RFC 9113 accounting, over the 16 KiB limit.
	FGrpcMetadata Bomb;
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Bomb.Add(FString::Printf(TEXT("x-bomb-%02d"), Index), FString::ChrN(1024, TEXT('b')));
	}
	CHECK(RunUnaryWithResponseHeaders(Bomb, Harness) == EGrpcStatus::ResourceExhausted);
	// The client reset the stream (the server no longer tracks it).
	CHECK(PumpUntil([&Harness]() { return Harness.Server->GetOpenStreamCount() == 0; }));

	// The connection survives: a following call with normal headers succeeds.
	FGrpcMetadata Small;
	Small.Add(TEXT("x-small"), TEXT("fine"));
	CHECK(RunUnaryWithResponseHeaders(Small, Harness) == EGrpcStatus::Ok);
	CHECK(Harness.GetConnectionsCreated() == 1);
}

TEST_CASE("GrpcCoreNghttp2::A response header block over the field count limit resets the stream as ResourceExhausted", "[GrpcCoreNghttp2][Hardening][HeaderLimit][MustPass]")
{
	{
		FNghttp2Harness Harness;
		// 300 tiny fields: under 16 KiB (300 * 40 bytes) but over the 256-field limit.
		FGrpcMetadata Bomb;
		for (int32 Index = 0; Index < 300; ++Index)
		{
			Bomb.Add(FString::Printf(TEXT("x-%03d"), Index), TEXT("v"));
		}
		CHECK(RunUnaryWithResponseHeaders(Bomb, Harness) == EGrpcStatus::ResourceExhausted);
	}
	{
		// Under both limits is accepted (one harness at a time: each waits for the transport thread to stop).
		FNghttp2Harness Harness;
		FGrpcMetadata Fits;
		for (int32 Index = 0; Index < 200; ++Index)
		{
			Fits.Add(FString::Printf(TEXT("x-%03d"), Index), TEXT("v"));
		}
		CHECK(RunUnaryWithResponseHeaders(Fits, Harness) == EGrpcStatus::Ok);
	}
}

TEST_CASE("GrpcCoreNghttp2::An HTTP status without grpc-status maps to the gRPC status", "[GrpcCoreNghttp2][Hardening][HttpStatus][MustPass]")
{
	FString Message;
	CHECK(RunUnaryWithHttpStatus(503, &Message) == EGrpcStatus::Unavailable);
	CHECK(Message.Contains(TEXT("503")));
	CHECK(RunUnaryWithHttpStatus(401) == EGrpcStatus::Unauthenticated);
	CHECK(RunUnaryWithHttpStatus(403) == EGrpcStatus::PermissionDenied);
	CHECK(RunUnaryWithHttpStatus(404) == EGrpcStatus::Unimplemented);
	CHECK(RunUnaryWithHttpStatus(400) == EGrpcStatus::Internal);
	CHECK(RunUnaryWithHttpStatus(418) == EGrpcStatus::Unknown);
}

TEST_CASE("GrpcCoreNghttp2::A non-gRPC response body is not read as gRPC messages", "[GrpcCoreNghttp2][Hardening][HttpStatus][MustPass]")
{
	// What a proxy sends: an error page. Read as gRPC frames it would complete the call Internal (malformed frame)
	// or ResourceExhausted (a huge "length"), hiding the HTTP status.
	const FString HtmlPage = TEXT("<html><head><title>503 Service Temporarily Unavailable</title></head><body>")
		+ FString::ChrN(4096, TEXT('.')) + TEXT("</body></html>");
	FString Message;
	CHECK(RunUnaryWithHttpStatus(503, &Message, HtmlPage, TEXT("text/html")) == EGrpcStatus::Unavailable);
	CHECK(Message.Contains(TEXT("503")));
	CHECK(RunUnaryWithHttpStatus(401, nullptr, TEXT("Unauthorized"), TEXT("text/plain")) == EGrpcStatus::Unauthenticated);
	CHECK(RunUnaryWithHttpStatus(502, nullptr, TEXT("Bad Gateway"), TEXT("text/plain")) == EGrpcStatus::Unavailable);
	// 200 with a non-gRPC content-type (gRPC spec: the HTTP status maps, and 200 maps to Unknown).
	Message.Reset();
	CHECK(RunUnaryWithHttpStatus(200, &Message, HtmlPage, TEXT("text/html")) == EGrpcStatus::Unknown);
	CHECK(Message.Contains(TEXT("text/html")));
}

TEST_CASE("GrpcCoreNghttp2::1xx informational responses before the final response are ignored", "[GrpcCoreNghttp2][Hardening][HttpStatus][MustPass]")
{
	// Interim responses (100 Continue, 103 Early Hints) precede the final :status 200. They are not the response:
	// read as one, the 200 block would be taken for trailers and the gRPC messages dropped as a non-gRPC body.
	auto RunWithInformational = [](TArray<int32> InformationalStatuses, bool bFinalIsHttp503, FString* OutMessage) -> EGrpcStatus
	{
		FNghttp2Harness Harness;
		Harness.Server->SetHandler(EchoPath,
			[InformationalStatuses, bFinalIsHttp503](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
			{
				for (int32 Status : InformationalStatuses)
				{
					FGrpcMetadata Hints;
					Hints.Add(TEXT("link"), TEXT("</early.css>; rel=preload"));
					Responder.SendInformational(Status, Hints);
				}
				if (bFinalIsHttp503)
				{
					Responder.FinishWithHttpStatus(503);
					return;
				}
				FEchoResponse Response;
				Response.Message = TEXT("after-interim");
				Responder.PushMessage(Frame(Response));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
		FEchoServiceStub Stub(Harness.GetChannel());
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(FEchoRequest());
		if (!PumpUntilReady(Future))
		{
			FAIL_CHECK("unary call did not complete");
			return EGrpcStatus::Unknown;
		}
		if (Future.Get().IsOk())
		{
			*OutMessage = Future.Get().GetResponse().Message;
			return EGrpcStatus::Ok;
		}
		*OutMessage = Future.Get().GetError().Message;
		return Future.Get().GetError().Status;
	};

	FString Message;
	CHECK(RunWithInformational({ 103 }, false, &Message) == EGrpcStatus::Ok);
	CHECK(Message == TEXT("after-interim"));
	Message.Reset();
	CHECK(RunWithInformational({ 100, 103 }, false, &Message) == EGrpcStatus::Ok);
	CHECK(Message == TEXT("after-interim"));
	// The final status, not the interim one, decides a non-gRPC answer.
	Message.Reset();
	CHECK(RunWithInformational({ 100 }, true, &Message) == EGrpcStatus::Unavailable);
	CHECK(Message.Contains(TEXT("503")));
}

TEST_CASE("GrpcCoreNghttp2::Cancel while the connection is connecting completes Cancelled at once", "[GrpcCoreNghttp2][Hardening][Cancel][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.MinConnectTimeoutSeconds = 100.0; // the connect never times out during the test
	Policy.InitialReconnectBackoffSeconds = 100.0;
	FTransportThreadStopCheck StopCheck;
	TSharedRef<FNghttp2Transport> Transport = FNghttp2Transport::Create(Policy);
	FTransportThreadLockstep Lockstep(*Transport);
	Transport->SetByteTransportFactory([](const FString&, uint16, const FString&) -> TSharedRef<IGrpcByteTransport>
	{
		return MakeShared<FStuckConnectingByteTransport>();
	});
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("nghttp2.test"), Transport);

	FEchoServiceStub Stub(Channel);
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call = Stub.Stream(FEchoRequest());
	REQUIRE(Call.IsValid());
	TFuture<FGrpcError> Complete = Call->OnComplete();
	// The stream is submitted to the (still connecting) session.
	for (int32 Tick = 0; Tick < 4; ++Tick)
	{
		TickOnce();
	}
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::Connecting);
	CHECK_FALSE(Complete.IsReady());

	Call->Cancel();
	REQUIRE(PumpUntil([&Complete]() { return Complete.IsReady(); }, 8));
	CHECK(Complete.Get().Status == EGrpcStatus::Cancelled);
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::Connecting); // unrelated to the connect
}

TEST_CASE("GrpcCoreNghttp2::Socket transport falls back to the next resolved address", "[GrpcCoreNghttp2][Hardening][Connectivity][MustPass]")
{
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(Subsystem != nullptr);
	FSocket* Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcFallbackTest"), false);
	REQUIRE(Listener != nullptr);
	ON_SCOPE_EXIT { Listener->Close(); Subsystem->DestroySocket(Listener); };
	REQUIRE(Listener->Bind(*MakeLoopbackAddr(Subsystem, 0)));
	REQUIRE(Listener->Listen(4));
	const uint16 ListenPort = uint16(Listener->GetPortNo());
	FSocket* ClosedPortHolder = nullptr;
	const uint16 ClosedPort = BindClosedLoopbackPort(Subsystem, ClosedPortHolder);
	ON_SCOPE_EXIT { if (ClosedPortHolder != nullptr) { ClosedPortHolder->Close(); Subsystem->DestroySocket(ClosedPortHolder); } };
	REQUIRE(ClosedPort != 0);
	REQUIRE(ClosedPort != ListenPort);

	FGrpcConnectionPolicy Policy;
	Policy.bUsePlaintext = true;

	SECTION("a refused (or unanswered) address is skipped")
	{
		TSharedRef<FSocketByteTransport> Transport = StaticCastSharedRef<FSocketByteTransport>(
			FSocketByteTransport::Create(TEXT("grpc.test"), ListenPort, TEXT("grpc.test"), Policy));
		// The per-address timeout bounds the attempt where a platform reports a refused loopback connect late.
		Transport->SetResolvedAddressesForTest({ MakeLoopbackAddr(Subsystem, ClosedPort), MakeLoopbackAddr(Subsystem, ListenPort) }, 0.25);
		Transport->Connect(TEXT("grpc.test"), ListenPort, TEXT("grpc.test"));
		CHECK(DriveConnect(*Transport, 10.0) == EGrpcByteConnState::Connected);
		CHECK(Transport->GetConnectAttemptsForTest() == 2);
		Transport->Close();
	}

	SECTION("the connect fails once every address failed")
	{
		TSharedRef<FSocketByteTransport> Transport = StaticCastSharedRef<FSocketByteTransport>(
			FSocketByteTransport::Create(TEXT("grpc.test"), ClosedPort, TEXT("grpc.test"), Policy));
		Transport->SetResolvedAddressesForTest({ MakeLoopbackAddr(Subsystem, ClosedPort), MakeLoopbackAddr(Subsystem, ClosedPort) }, 0.25);
		Transport->Connect(TEXT("grpc.test"), ClosedPort, TEXT("grpc.test"));
		CHECK(DriveConnect(*Transport, 10.0) == EGrpcByteConnState::Failed);
		CHECK(Transport->GetConnectAttemptsForTest() == 2);
	}
}

TEST_CASE("GrpcCoreNghttp2::Received data waiting for an undrained completion context stays within the receive window", "[GrpcCoreNghttp2][Hardening][Backpressure][MustPass]")
{
	FNghttp2Harness Harness;
	constexpr int32 PayloadChars = 64 * 1024;
	constexpr int32 Count = 128; // about 8 MiB in total, eight times the stream window
	Harness.Server->SetHandler(StreamPath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			Responder.PushRepeated(Frame(MakeResponse(PayloadChars)), Count);
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	FEchoServiceStub Stub(Harness.GetChannel());
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Call = Stub.Stream(FEchoRequest()); // game-thread completion
	REQUIRE(Call.IsValid());
	int32 Received = 0;
	Call->OnMessage().AddLambda([&Received](const FEchoResponse& Response)
	{
		CHECK(Response.Message.Len() == PayloadChars);
		++Received;
	});
	TFuture<FGrpcError> Complete = Call->OnComplete();

	if (Harness.IsTransportThreadMode())
	{
		// Run the transport thread only: the game-thread completion context does not drain, so every chunk the
		// client receives waits there. The server may only send what the stream window allows.
		const double End = FPlatformTime::Seconds() + 10.0;
		int64 SentBefore = -1;
		int32 StablePasses = 0;
		while (FPlatformTime::Seconds() < End && StablePasses < 20)
		{
			REQUIRE(RunTransportThreadPass());
			const int64 Sent = Harness.Server->GetDataBytesSent();
			StablePasses = (Sent == SentBefore && Sent > 0) ? StablePasses + 1 : 0;
			SentBefore = Sent;
		}
		const int64 Stalled = Harness.Server->GetDataBytesSent();
		CHECK(Stalled > 0);
		CHECK(Stalled <= (int64)GrpcRecvWindowSize);
		CHECK(Received == 0);
		CHECK_FALSE(Complete.IsReady());
	}

	// Draining the completion context acknowledges the data; the window reopens and the stream completes.
	REQUIRE(PumpUntil([&Complete]() { return Complete.IsReady(); }, 2048));
	CHECK(Complete.Get().Status == EGrpcStatus::Ok);
	CHECK(Received == Count);
	CHECK(Harness.Server->GetDataBytesSent() >= (int64)Count * PayloadChars);
}

TEST_CASE("GrpcCoreNghttp2::A flooding connection yields its pump so another connection progresses", "[GrpcCoreNghttp2][Hardening][Fairness][MustPass]")
{
	FNghttp2Harness Harness; // the flooding connection
	constexpr int32 PayloadChars = 16 * 1024;
	constexpr int32 Count = 16384; // about 256 MiB if nothing stopped it
	const int64 TotalBytes = (int64)Count * PayloadChars;
	Harness.Server->SetHandler(StreamPath,
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			Responder.PushRepeated(Frame(MakeResponse(PayloadChars)), Count);
			Responder.Finish((int32)EGrpcStatus::Ok);
		});
	TSharedRef<FTestGrpcServer> FloodServer = Harness.GetServer();

	std::atomic<int64> FloodSentAtOtherDispatch{-1};
	{
		// The other connection: its own transport (same transport thread in TransportThread mode) and server.
		TSharedRef<FInMemoryBytePipe> OtherPipe = MakeShared<FInMemoryBytePipe>();
		TSharedRef<FTestGrpcServer> OtherServer = FTestGrpcServer::Create(OtherPipe);
		OtherServer->SetHandler(EchoPath,
			[FloodServer, &FloodSentAtOtherDispatch](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
			{
				FloodSentAtOtherDispatch.store(FloodServer->GetDataBytesSent());
				FEchoResponse Response;
				Response.Message = TEXT("other");
				Responder.PushMessage(Frame(Response));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
		TSharedRef<FNghttp2Transport> OtherTransport = FNghttp2Transport::Create(FGrpcConnectionPolicy());
		OtherTransport->SetByteTransportFactory([OtherPipe, OtherServer](const FString&, uint16, const FString&) -> TSharedRef<IGrpcByteTransport>
		{
			return MakeShared<FInMemoryByteTransport>(OtherPipe, OtherServer);
		});
		TSharedRef<FGrpcChannel> OtherChannel = FGrpcChannel::CreateWithTransport(TEXT("nghttp2.other"), OtherTransport);

		// The flood refills its window inline (transport-thread completion: no game-thread hop throttles it).
		FGrpcCallOptions FloodOptions;
		FloodOptions.CompletionThread = EGrpcCompletionThread::TransportThread;
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Flood =
			MakeServerStreamCall<FEchoRequest, FEchoResponse>(Harness.GetChannel(), StreamPath, FEchoRequest(), FloodOptions);
		REQUIRE(Flood.IsValid());
		TFuture<FGrpcError> FloodComplete = Flood->OnComplete();
		REQUIRE(PumpUntil([&FloodServer]() { return FloodServer->GetDataBytesSent() > 0; }));

		FEchoServiceStub OtherStub(OtherChannel);
		TFuture<FGrpcResult<FEchoResponse>> Other = OtherStub.Echo(FEchoRequest());
		REQUIRE(PumpUntilReady(Other));
		CHECK(Other.Get().IsOk());
		// The other request reached its server long before the flood could finish.
		const int64 FloodSent = FloodSentAtOtherDispatch.load();
		CHECK(FloodSent >= 0);
		CHECK(FloodSent < TotalBytes / 4);
		CHECK_FALSE(FloodComplete.IsReady());

		Flood->Cancel();
		REQUIRE(PumpUntilWallClock([&FloodComplete]() { return FloodComplete.IsReady(); }));
		CHECK(FloodComplete.Get().Status == EGrpcStatus::Cancelled);
	}
}
