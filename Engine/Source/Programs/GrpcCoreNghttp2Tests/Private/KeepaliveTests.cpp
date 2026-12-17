// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// HTTP/2 PING keepalive over the real nghttp2 backend (in-memory byte transport). With a short
// KeepAliveInterval and bKeepAliveWithoutCalls, the connection sends a PING once the idle interval
// elapses; the server (nghttp2 auto-ack) echoes it as a PING+ACK, which keeps the connection Ready.
//
// Timers accumulate FTSTicker delta, so the test fast-forwards "virtual" time by pumping the ticker
// with a large delta instead of sleeping.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"
#include "GrpcCore/IGrpcTransport.h"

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
}

TEST_CASE("GrpcCoreNghttp2::Keepalive PING is sent and acked, keeping the connection Ready", "[GrpcCoreNghttp2][Keepalive][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.KeepAliveIntervalSeconds = 1.0;     // ping after 1s of inbound silence
	Policy.KeepAliveTimeoutSeconds = 100.0;    // generous: the ack arrives well within this
	Policy.bKeepAliveWithoutCalls = true;      // keep pinging after the RPC completes (no active streams)

	FNghttp2Harness Harness(Policy);

	Harness.Server->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Resp.Message = TEXT("pong");
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	// Establish the connection with one unary RPC.
	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request;
	Request.Message = TEXT("ping");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(Future));
	REQUIRE(Future.Get().IsOk());

	REQUIRE(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);
	CHECK(Harness.GetServer()->GetPingsReceived() == 0); // none yet — the RPC was faster than the interval

	// Fast-forward past the keepalive interval (virtual time) to trigger a PING, then pump until the
	// server observes it (and the client processes the auto-ack).
	TickOnce(2.0f);
	REQUIRE(PumpUntil([&Harness]() { return Harness.GetServer()->GetPingsReceived() >= 1; }));

	// The ack kept the connection alive — it must still be Ready (not TransientFailure from a timeout).
	CHECK(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);
}

TEST_CASE("GrpcCoreNghttp2::Keepalive PING with no PONG fails the connection (TransientFailure)", "[GrpcCoreNghttp2][Keepalive][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.KeepAliveIntervalSeconds = 1.0;
	Policy.KeepAliveTimeoutSeconds = 1.0;   // short: a missing PONG trips quickly
	Policy.bKeepAliveWithoutCalls = true;
	Policy.IdleTimeoutSeconds = 0.0;
	Policy.ReconnectBackoffJitter = 0.0;

	// Server with auto-ping-ack DISABLED: it receives the PING but never sends a PONG.
	FNghttp2Harness Harness(Policy, /*ServerMaxConcurrentStreams*/ 100, /*bServerAutoPingAck*/ false);

	// Register on every server (current + future): the reconnect gets a fresh server from the factory.
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			FEchoResponse Resp; Resp.Message = TEXT("ok");
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	// Establish the connection.
	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request; Request.Message = TEXT("hi");
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(Future));
	REQUIRE(Future.Get().IsOk());
	REQUIRE(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);

	// Fast-forward past the interval to send a PING; the server receives it but does not ack.
	TickOnce(2.0f);
	REQUIRE(PumpUntil([&Harness]() { return Harness.GetServer()->GetPingsReceived() >= 1; }));

	// Fast-forward past the keepalive timeout with no PONG: the connection is declared dead.
	TickOnce(2.0f);
	REQUIRE(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::TransientFailure);
	CHECK(Harness.GetConnectionsCreated() == 1);

	// A new call during backoff fails fast; it must not defeat the retry timer by opening a socket.
	TFuture<FGrpcResult<FEchoResponse>> DuringBackoff = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(DuringBackoff, 2));
	CHECK(DuringBackoff.Get().GetStatus() == EGrpcStatus::Unavailable);
	CHECK(Harness.GetConnectionsCreated() == 1);

	TFuture<bool> Ready = Harness.GetChannel()->WaitForReady(10.0);
	TickOnce(2.0f); // exceed the deterministic 1-second retry delay
	REQUIRE(PumpUntilReady(Ready));
	CHECK(Ready.Get());
	CHECK(Harness.GetConnectionsCreated() == 2);
	TFuture<FGrpcResult<FEchoResponse>> AfterReconnect = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(AfterReconnect));
	CHECK(AfterReconnect.Get().IsOk());
}

TEST_CASE("GrpcCoreNghttp2::Keepalive does not ping without calls unless permitted", "[GrpcCoreNghttp2][Keepalive][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.KeepAliveIntervalSeconds = 1.0;
	Policy.KeepAliveTimeoutSeconds = 1.0;
	Policy.IdleTimeoutSeconds = 0.0;
	Policy.bKeepAliveWithoutCalls = false;
	FNghttp2Harness Harness(Policy, /*ServerMaxConcurrentStreams*/ 100, /*bServerAutoPingAck*/ false);
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});
	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request;
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(Future));
	REQUIRE(Future.Get().IsOk());
	TickOnce(3.0f);
	CHECK(Harness.Server->GetPingsReceived() == 0);
	CHECK(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);
}

TEST_CASE("GrpcCoreNghttp2::Keepalive interval doubles after GOAWAY too_many_pings and persists across reconnects", "[GrpcCoreNghttp2][Keepalive][Goaway][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.KeepAliveIntervalSeconds = 1.0;
	Policy.KeepAliveTimeoutSeconds = 100.0;
	Policy.bKeepAliveWithoutCalls = true;
	Policy.IdleTimeoutSeconds = 0.0;
	FNghttp2Harness Harness(Policy);
	// The GOAWAYs below carry ENHANCE_YOUR_CALM on purpose: the harness teardown must not report them.
	Harness.ExpectServerProtocolErrors();
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>&, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});
	FEchoServiceStub Stub(Harness.GetChannel());

	// Opens connection ConnIndex with one RPC, then checks its keepalive interval: no PING before
	// ExpectedInterval - 0.5 s of silence, a PING once ExpectedInterval has passed.
	auto ConnectAndCheckInterval = [&Harness, &Stub](int32 ConnIndex, float ExpectedInterval)
	{
		FEchoRequest Request;
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
		REQUIRE(PumpUntilReady(Future));
		REQUIRE(Future.Get().IsOk());
		REQUIRE(Harness.GetConnectionsCreated() == ConnIndex + 1);
		const TSharedRef<FTestGrpcServer> Server = Harness.GetServer(ConnIndex);
		CHECK(Server->GetPingsReceived() == 0);

		TickOnce(ExpectedInterval - 0.5f);
		for (int32 Tick = 0; Tick < 8; ++Tick)
		{
			TickOnce();
		}
		CHECK(Server->GetPingsReceived() == 0);

		TickOnce(0.6f);
		REQUIRE(PumpUntil([Server]() { return Server->GetPingsReceived() >= 1; }));
	};
	auto GoawayAndDrain = [&Harness](int32 ConnIndex, const ANSICHAR* DebugData)
	{
		Harness.GetServer(ConnIndex)->SendGoaway(-1, NGHTTP2_ENHANCE_YOUR_CALM, DebugData);
		REQUIRE(PumpUntil([&Harness]() { return Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Idle; }));
	};

	ConnectAndCheckInterval(0, 1.0f);

	// ENHANCE_YOUR_CALM with other debug data is not a keepalive complaint: the interval stays.
	GoawayAndDrain(0, "something_else");
	ConnectAndCheckInterval(1, 1.0f);

	// too_many_pings doubles the interval for the next connection, and again for the one after.
	GoawayAndDrain(1, "too_many_pings");
	ConnectAndCheckInterval(2, 2.0f);
	GoawayAndDrain(2, "too_many_pings");
	ConnectAndCheckInterval(3, 4.0f);
}
