// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Connectivity-state transitions over the real nghttp2 backend (with the in-memory byte transport).
// Before the first RPC the transport is Idle (the connection is created lazily). On the first
// StartCall the byte transport reports Connecting then (next tick, no TLS) Connected, which the
// connection maps to EGrpcConnectivityState Connecting -> Ready, broadcast via
// OnConnectivityStateChanged. FGrpcChannel::WaitForReady then resolves true. Pumped via the FTSTicker.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"
#include "GrpcCore/IGrpcTransport.h"

#include "GrpcCoreNghttp2/GrpcCoreNghttp2Module.h"
#include "Nghttp2/Nghttp2TransportFactory.h"
#include "Nghttp2/Nghttp2Transport.h"
#include "ByteTransport/IGrpcByteTransport.h"
#include "ByteTransport/FSocketByteTransport.h"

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

	using namespace UE::Grpc::Nghttp2::Test;
}

TEST_CASE("GrpcCoreNghttp2::Socket transport resolves asynchronously before connecting", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(Subsystem != nullptr);
	FSocket* Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcAsyncResolveTest"), false);
	REQUIRE(Listener != nullptr);
	ON_SCOPE_EXIT { Listener->Close(); Subsystem->DestroySocket(Listener); };

	TSharedRef<FInternetAddr> BindAddress = Subsystem->CreateInternetAddr();
	BindAddress->SetIp(0x7f000001); // 127.0.0.1; avoid dependence on localhost's IPv4/IPv6 order.
	BindAddress->SetPort(0);
	REQUIRE(Listener->Bind(*BindAddress));
	REQUIRE(Listener->Listen(1));

	FGrpcConnectionPolicy Policy;
	Policy.bUsePlaintext = true;
	TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport> Transport =
		UE::Grpc::Nghttp2::FSocketByteTransport::Create(TEXT("127.0.0.1"), uint16(Listener->GetPortNo()), TEXT("127.0.0.1"), Policy);
	Transport->Connect(TEXT("127.0.0.1"), uint16(Listener->GetPortNo()), TEXT("127.0.0.1"));
	CHECK(Transport->GetState() == UE::Grpc::Nghttp2::EGrpcByteConnState::Connecting);

	const double Deadline = FPlatformTime::Seconds() + 5.0;
	while (Transport->GetState() == UE::Grpc::Nghttp2::EGrpcByteConnState::Connecting && FPlatformTime::Seconds() < Deadline)
	{
		Transport->Tick();
		FPlatformProcess::Sleep(0.005f);
	}
	CHECK(Transport->GetState() == UE::Grpc::Nghttp2::EGrpcByteConnState::Connected);
	Transport->Close();
}

TEST_CASE("GrpcCoreNghttp2::Connectivity goes Idle -> Connecting -> Ready and WaitForReady resolves", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FNghttp2Harness Harness;

	Harness.Server->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Resp.Message = TEXT("ready");
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	// Observe state changes broadcast by the transport.
	TArray<EGrpcConnectivityState> Observed;
	FDelegateHandle StateHandle = Harness.GetTransport()->OnConnectivityStateChanged().AddLambda(
		[&Observed](EGrpcConnectivityState NewState) { Observed.Add(NewState); });

	// Before the first RPC: the connection is not yet created, so the transport reports Idle.
	CHECK(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Idle);

	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request;
	Request.Message = TEXT("ping");

	// The first call creates the connection (Idle -> Connecting). WaitForReady gates on Ready.
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);

	TFuture<bool> Ready = Harness.GetChannel()->WaitForReady(/*TimeoutSeconds*/ 5.0);
	REQUIRE(PumpUntilReady(Ready));
	CHECK(Ready.Get());

	CHECK(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);

	// The RPC itself still completes OK over the now-Ready connection.
	REQUIRE(PumpUntilReady(Future));
	CHECK(Future.Get().IsOk());

	// We must have observed a Connecting and a Ready transition (Idle is the initial state, not broadcast).
	CHECK(Observed.Contains(EGrpcConnectivityState::Connecting));
	CHECK(Observed.Contains(EGrpcConnectivityState::Ready));
	Harness.GetTransport()->OnConnectivityStateChanged().Remove(StateHandle);
}

TEST_CASE("GrpcCoreNghttp2::Registry resolves the nghttp2 factory at priority 100 (> loopback 0)", "[GrpcCoreNghttp2][Registry][MustPass]")
{
	// LowLevelTests may not auto-load modules, so register the factory explicitly (mirrors GrpcCoreTests'
	// Registry test) and verify name + priority.
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2TransportFactory> Factory = UE::Grpc::Nghttp2::FNghttp2TransportFactory::Create();
	CHECK(Factory->GetBackendName() == TEXT("nghttp2"));
	CHECK(Factory->GetPriority() == 100);
	CHECK(Factory->GetPriority() > 0); // strictly beats the loopback factory's priority 0

	TSharedRef<IGrpcTransport> Transport = Factory->CreateTransport(FGrpcConnectionPolicy());
	CHECK(Transport->GetBackendName() == TEXT("nghttp2"));
	// The default policy is TransportThread; a process launched with -GrpcTransportThread=0 forces GameThread.
	CHECK(Transport->GetThreadPolicy() == GetDefaultTransportThreadPolicy());
}

TEST_CASE("GrpcCoreNghttp2::Failed connections retry with exponential ticker backoff", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.InitialReconnectBackoffSeconds = 1.0;
	Policy.ReconnectBackoffMultiplier = 1.6;
	Policy.ReconnectBackoffJitter = 0.0;
	FTransportThreadStopCheck StopCheck; // destroyed after the transport: waits for the transport thread to stop
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
	// TransportThread mode: the factory runs on the transport thread, which TickOnce drives in lockstep.
	FTransportThreadLockstep Lockstep(*Transport);
	std::atomic<int32> Attempts{0};
	Transport->SetByteTransportFactory([&Attempts](const FString&, uint16, const FString&)
		-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
	{
		++Attempts;
		return MakeShared<FFailingByteTransport>();
	});
	TArray<EGrpcConnectivityState> Observed;
	FDelegateHandle StateHandle = Transport->OnConnectivityStateChanged().AddLambda([&Observed](EGrpcConnectivityState State) { Observed.Add(State); });
	Transport->StartStream(TEXT("nghttp2.test"), TEXT("https"), TEXT("/test"), FGrpcMetadata());
	FlushTransportThread(); // TransportThread mode: the start (and so the first connect) runs on that thread
	CHECK(Attempts.load() == 1);
	TickOnce(0.01f); // first connect fails
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::TransientFailure);
	TickOnce(0.01f); // schedule retry (1 second)
	TickOnce(0.5f);
	CHECK(Attempts.load() == 1);
	TickOnce(0.51f);
	CHECK(Attempts.load() == 2);
	TickOnce(0.01f); // second connect fails
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::TransientFailure);
	TickOnce(0.01f); // next retry waits 1.6 seconds
	TickOnce(1.5f);
	CHECK(Attempts.load() == 2);
	TickOnce(0.11f);
	CHECK(Attempts.load() == 3);
	CHECK(Observed.Contains(EGrpcConnectivityState::Connecting));
	CHECK(Observed.Contains(EGrpcConnectivityState::TransientFailure));
	Transport->OnConnectivityStateChanged().Remove(StateHandle);
}

TEST_CASE("GrpcCoreNghttp2::Scheme and plaintext policy mismatch fails the call instead of crashing", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FScopedLogSuppression QuietMismatchError(LogGrpcNghttp2); // the mismatch is logged at Error on purpose
	FGrpcConnectionPolicy Policy;
	Policy.bUsePlaintext = true; // plaintext policy, but the call asks for https
	FTransportThreadStopCheck StopCheck;
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
	FTransportThreadLockstep Lockstep(*Transport);
	std::atomic<int32> Attempts{0};
	Transport->SetByteTransportFactory([&Attempts](const FString&, uint16, const FString&)
		-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
	{
		++Attempts;
		return MakeShared<FFailingByteTransport>();
	});
	TSharedRef<IGrpcClientStream> Stream = Transport->StartStream(TEXT("nghttp2.test"), TEXT("https"), TEXT("/test"), FGrpcMetadata());
	int32 Closed = 0;
	EGrpcStatus ClosedStatus = EGrpcStatus::Ok;
	Stream->OnClosed().BindLambda([&Closed, &ClosedStatus](EGrpcStatus Status, const FGrpcMetadata&) { ++Closed; ClosedStatus = Status; });
	FlushTransportThread();
	for (int32 Pass = 0; Pass < 5; ++Pass)
	{
		TickOnce(0.01f);
	}
	CHECK(Closed == 1);
	CHECK(ClosedStatus == EGrpcStatus::Unavailable);
	CHECK(Attempts.load() == 0); // nothing pinned, no connection attempted
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::Idle);
}

TEST_CASE("GrpcCoreNghttp2::WaitForReady before any RPC connects and reaches Ready", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FNghttp2Harness Harness;
	Harness.Server->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
			const TArray<TArray<uint8>>& /*RequestMessages*/, FServerResponder& Responder)
		{
			FEchoResponse Resp;
			Resp.Message = TEXT("after ready");
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	REQUIRE(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Idle);
	CHECK_FALSE(Harness.GetTransport()->OnConnectivityStateChanged().IsBound());

	// No RPC: the waits themselves must connect the idle transport (one connection for all of them).
	TArray<TFuture<bool>> Waits;
	for (int32 Index = 0; Index < 3; ++Index)
	{
		Waits.Add(Harness.GetChannel()->WaitForReady(/*TimeoutSeconds*/ 5.0));
	}
	REQUIRE(PumpUntil([&Waits]() { return Waits[0].IsReady() && Waits[1].IsReady() && Waits[2].IsReady(); }));
	for (TFuture<bool>& Wait : Waits)
	{
		CHECK(Wait.Get());
	}
	CHECK(Harness.GetChannel()->GetConnectivityState() == EGrpcConnectivityState::Ready);
	CHECK(Harness.GetConnectionsCreated() == 1);
	CHECK(Harness.GetServer()->GetSeenStreamIds().Num() == 0); // connected without a stream

	// Every wait removed its connectivity binding (deferred to the game-thread context).
	CHECK(PumpUntil([&Harness]() { return !Harness.GetTransport()->OnConnectivityStateChanged().IsBound(); }, 16));
	for (int32 Index = 0; Index < 3; ++Index)
	{
		TFuture<bool> Again = Harness.GetChannel()->WaitForReady(/*TimeoutSeconds*/ 5.0);
		REQUIRE(Again.IsReady()); // already Ready: resolved at once, nothing bound
		CHECK(Again.Get());
	}
	CHECK_FALSE(Harness.GetTransport()->OnConnectivityStateChanged().IsBound());

	// The first RPC reuses the connection the wait opened.
	FEchoServiceStub Stub(Harness.GetChannel());
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(FEchoRequest());
	REQUIRE(PumpUntilReady(Future));
	CHECK(Future.Get().IsOk());
	CHECK(Harness.GetConnectionsCreated() == 1);
}

TEST_CASE("GrpcCoreNghttp2::WaitForReady timeout removes its binding and a scheme mismatch does not connect", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.InitialReconnectBackoffSeconds = 100.0; // no reconnect during the test
	Policy.ReconnectBackoffJitter = 0.0;
	FTransportThreadStopCheck StopCheck;
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
	FTransportThreadLockstep Lockstep(*Transport);
	std::atomic<int32> Attempts{0};
	Transport->SetByteTransportFactory([&Attempts](const FString&, uint16, const FString&)
		-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
	{
		++Attempts;
		return MakeShared<FFailingByteTransport>();
	});

	// A scheme the policy forbids (TLS policy, http scheme) is rejected without pinning or connecting.
	{
		FScopedLogSuppression QuietMismatchError(LogGrpcNghttp2); // the mismatch is logged at Error on purpose
		CHECK_FALSE(Transport->ConnectIfIdle(TEXT("nghttp2.test"), TEXT("http")));
	}

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("nghttp2.test"), Transport);
	TFuture<bool> Ready = Channel->WaitForReady(/*TimeoutSeconds*/ 0.5);
	FlushTransportThread();
	CHECK(Attempts.load() == 1); // the wait started the (failing) connection attempt
	TickOnce(0.1f);
	CHECK_FALSE(Ready.IsReady());
	TickOnce(0.5f); // past the timeout
	REQUIRE(PumpUntil([&Ready]() { return Ready.IsReady(); }, 16));
	CHECK_FALSE(Ready.Get());
	CHECK(PumpUntil([&Transport]() { return !Transport->OnConnectivityStateChanged().IsBound(); }, 16));
}

TEST_CASE("GrpcCoreNghttp2::WaitForReady resolves false at once when the transport rejects the channel's scheme", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FScopedLogSuppression QuietMismatchError(LogGrpcNghttp2); // the mismatch is logged at Error on purpose
	FGrpcConnectionPolicy Policy; // TLS policy
	FTransportThreadStopCheck StopCheck;
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
	FTransportThreadLockstep Lockstep(*Transport);
	std::atomic<int32> Attempts{0};
	Transport->SetByteTransportFactory([&Attempts](const FString&, uint16, const FString&)
		-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
	{
		++Attempts;
		return MakeShared<FFailingByteTransport>();
	});

	FGrpcChannelParams Params;
	Params.Scheme = TEXT("http"); // forbidden by the TLS policy: ConnectIfIdle rejects it
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("nghttp2.test"), Transport, Params);
	TFuture<bool> Ready = Channel->WaitForReady(/*TimeoutSeconds*/ 0.0); // no timeout: used to wait forever
	CHECK(Ready.IsReady());
	CHECK_FALSE(Ready.Get());
	FlushTransportThread();
	CHECK(Attempts.load() == 0);
	CHECK(PumpUntil([&Transport]() { return !Transport->OnConnectivityStateChanged().IsBound(); }, 16));
}
