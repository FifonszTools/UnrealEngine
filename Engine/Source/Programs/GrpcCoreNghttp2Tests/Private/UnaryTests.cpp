// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// End-to-end UNARY RPC over the REAL nghttp2 backend (FNghttp2Transport/FNghttp2Connection/
// FNghttp2Stream + all nghttp2 callbacks + mem_send2/mem_recv2), driven through the generated
// grpc.test.v1::FEchoServiceStub. No sockets, no TLS: the byte-transport seam is an in-memory duplex
// pipe wired to a server-side nghttp2 session (FTestGrpcServer). The whole client path is exercised:
// the stub serializes + frames the request, the connection submits an HTTP/2 stream, the server
// de-frames the request, echoes a framed response and grpc-status trailer, and the call layer resolves
// the TFuture<FGrpcResult<FEchoResponse>>. Pumping the FTSTicker advances the entire round-trip.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcHeaders.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"

#include "Harness/GrpcNghttp2TestUtils.h"

#include "echo.pb.h"
#include "echo.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

using namespace UE::Grpc;

namespace
{
	using grpc::test::v1::FEchoRequest;
	using grpc::test::v1::FEchoResponse;
	using grpc::test::v1::FEchoServiceStub;

	using namespace UE::Grpc::Nghttp2::Test;

	// Registers a unary echo handler: one request message in, one echoed response, grpc-status 0.
	void RegisterEchoHandler(FTestGrpcServer& Server, FString* OutSeenContentType = nullptr)
	{
		Server.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
			[OutSeenContentType](const FString& /*Path*/, const FGrpcMetadata& Headers,
				const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
			{
				if (OutSeenContentType)
				{
					if (const FString* Ct = Headers.Find(UE::Grpc::Header_ContentType))
					{
						*OutSeenContentType = *Ct;
					}
				}

				FEchoResponse Resp;
				if (RequestMessages.Num() > 0)
				{
					FEchoRequest Req;
					if (Req.ParseFromArray(RequestMessages[0]))
					{
						Resp.Message = Req.Message; // echo
					}
				}
				Resp.Index = 0;

				Responder.PushMessage(Frame(Resp));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});
	}
}

TEST_CASE("GrpcCoreNghttp2::Unary echo round-trips through the real backend", "[GrpcCoreNghttp2][Unary][MustPass]")
{
	FNghttp2Harness Harness;
	FString SeenContentType;
	RegisterEchoHandler(*Harness.Server, &SeenContentType);

	FEchoServiceStub Stub(Harness.GetChannel());

	FEchoRequest Request;
	Request.Message = TEXT("hello nghttp2");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);

	REQUIRE(PumpUntilReady(Future));
	REQUIRE(Future.IsReady());

	const FGrpcResult<FEchoResponse>& Result = Future.Get();
	REQUIRE(Result.IsOk());
	CHECK(Result.GetResponse().Message == TEXT("hello nghttp2"));
	CHECK(Result.GetStatus() == EGrpcStatus::Ok);

	// The channel must have injected the standard content-type header, carried over real HTTP/2 HPACK.
	CHECK(SeenContentType == UE::Grpc::ContentType_Grpc);
}

TEST_CASE("GrpcCoreNghttp2::Unary honors call options (auth + deadline headers reach the server)", "[GrpcCoreNghttp2][Unary][MustPass]")
{
	FNghttp2Harness Harness;

	FString SeenAuth;
	FString SeenTimeout;
	Harness.Server->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[&SeenAuth, &SeenTimeout](const FString& /*Path*/, const FGrpcMetadata& Headers,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			if (const FString* Auth = Headers.Find(UE::Grpc::Header_Authorization)) { SeenAuth = *Auth; }
			if (const FString* Timeout = Headers.Find(UE::Grpc::Header_GrpcTimeout)) { SeenTimeout = *Timeout; }

			FEchoResponse Resp;
			Resp.Message = TEXT("ok");
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	FEchoServiceStub Stub(Harness.GetChannel());

	FGrpcCallOptions Options;
	Options.AuthToken = TEXT("tok-xyz");
	Options.Deadline = FTimespan::FromSeconds(10);

	FEchoRequest Request;
	Request.Message = TEXT("hi");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request, Options);
	REQUIRE(PumpUntilReady(Future));

	CHECK(Future.Get().IsOk());
	CHECK(SeenAuth == TEXT("Bearer tok-xyz"));
	CHECK(SeenTimeout == TEXT("10S"));
}

TEST_CASE("GrpcCoreNghttp2::Unary locally enforces the deadline and cancels the wire stream", "[GrpcCoreNghttp2][Unary][Deadline][MustPass]")
{
	FNghttp2Harness Harness;
	// The handler runs on the pumping thread (the transport thread in TransportThread mode): publish what it saw
	// under a lock and flag completion atomically. The server records the stream id at the request HEADERS, before
	// the handler runs at END_STREAM, so the test waits for the handler itself.
	struct FSeen
	{
		FCriticalSection Lock;
		FString Timeout; // guarded by Lock
		std::atomic<bool> bHandlerRan{false};
	};
	const TSharedRef<FSeen> Seen = MakeShared<FSeen>();
	Harness.Server->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[Seen](const FString&, const FGrpcMetadata& Headers,
			const TArray<TArray<uint8>>&, FServerResponder&)
		{
			{
				FScopeLock Lock(&Seen->Lock);
				if (const FString* Timeout = Headers.Find(UE::Grpc::Header_GrpcTimeout))
				{
					Seen->Timeout = *Timeout;
				}
			}
			Seen->bHandlerRan.store(true);
			// Intentionally do not respond: only the local deadline can finish this call.
		});

	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request;
	FGrpcCallOptions Options;
	Options.Deadline = FTimespan::FromSeconds(1);
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request, Options);
	REQUIRE(PumpUntil([&Seen]() { return Seen->bHandlerRan.load(); }));
	{
		FScopeLock Lock(&Seen->Lock);
		CHECK(Seen->Timeout == TEXT("1S"));
	}
	CHECK_FALSE(Future.IsReady());

	TickOnce(2.0f);
	REQUIRE(Future.IsReady());
	CHECK(Future.Get().GetStatus() == EGrpcStatus::DeadlineExceeded);
	REQUIRE(PumpUntil([&Harness]() { return Harness.Server->DidObserveRstStream(); }));
}
