// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Failure-streak logging of a connection: the first failed attempt of a streak logs a Warning, later consecutive
// failed attempts log at Log, and a connection that reached Ready starts a new streak (its failure logs a Warning).

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/IGrpcTransport.h"

#include "Nghttp2/Nghttp2Transport.h"

#include "Harness/GrpcNghttp2TestUtils.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

using namespace UE::Grpc;

namespace
{
	using namespace UE::Grpc::Nghttp2::Test;
}

TEST_CASE("GrpcCoreNghttp2::Failure streak logs one Warning per streak, including after a Ready connection fails", "[GrpcCoreNghttp2][Connectivity][MustPass]")
{
	FGrpcConnectionPolicy Policy;
	Policy.InitialReconnectBackoffSeconds = 1.0;
	Policy.ReconnectBackoffMultiplier = 1.6;
	Policy.ReconnectBackoffJitter = 0.0;
	Policy.KeepAliveIntervalSeconds = 1.0;
	Policy.KeepAliveTimeoutSeconds = 1.0;
	Policy.bKeepAliveWithoutCalls = true;
	Policy.IdleTimeoutSeconds = 0.0;
	const FName Category(TEXT("LogGrpcNghttp2"));

	FTransportThreadStopCheck StopCheck; // destroyed after the transport: waits for the transport thread to stop
	TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
	FTransportThreadLockstep Lockstep(*Transport);
	// Attempts 1 and 2 fail to connect; attempt 3 reaches a server that never acks PINGs (keepalive then fails it).
	TSharedRef<FInMemoryBytePipe> Pipe = MakeShared<FInMemoryBytePipe>();
	TSharedRef<FTestGrpcServer> Server = FTestGrpcServer::Create(Pipe, 100, /*bInAutoPingAck*/ false);
	std::atomic<int32> Attempts{0};
	Transport->SetByteTransportFactory([&Attempts, Pipe, Server](const FString&, uint16, const FString&)
		-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
	{
		if (Attempts.fetch_add(1) < 2)
		{
			return MakeShared<FFailingByteTransport>();
		}
		return MakeShared<FInMemoryByteTransport>(Pipe, Server);
	});

	FScopedLogCapture Logs;
	const TCHAR* FailedInState = TEXT("failed in state");
	const TCHAR* FailedAgain = TEXT("failed again");

	TSharedRef<IGrpcClientStream> Stream = Transport->StartStream(TEXT("nghttp2.test"), TEXT("https"), TEXT("/test"), FGrpcMetadata());
	FlushTransportThread();
	TickOnce(0.01f); // attempt 1 fails: the opening failure of the streak
	CHECK(Transport->GetConnectivityState() == EGrpcConnectivityState::TransientFailure);
	CHECK(Logs.Count(Category, ELogVerbosity::Warning, FailedInState) == 1);
	CHECK(Logs.Count(Category, ELogVerbosity::Log, FailedAgain) == 0);

	TickOnce(0.01f); // schedule retry (1 second)
	TickOnce(1.01f);
	REQUIRE(Attempts.load() == 2);
	TickOnce(0.01f); // attempt 2 fails: same streak
	CHECK(Logs.Count(Category, ELogVerbosity::Warning, FailedInState) == 1);
	CHECK(Logs.Count(Category, ELogVerbosity::Log, FailedAgain) == 1);
	CHECK(Logs.Count(Category, ELogVerbosity::Warning, FailedAgain) == 0);

	TickOnce(0.01f); // schedule retry (1.6 seconds)
	TickOnce(1.7f);
	REQUIRE(PumpUntil([&Transport]() { return Transport->GetConnectivityState() == EGrpcConnectivityState::Ready; }));
	CHECK(Attempts.load() == 3);

	// The connection that reached Ready fails later (unacknowledged keepalive PING): a new streak, so a Warning.
	TickOnce(2.0f); // send the PING
	REQUIRE(PumpUntil([&Server]() { return Server->GetPingsReceived() >= 1; }));
	TickOnce(2.0f); // no PONG within the timeout
	REQUIRE(Transport->GetConnectivityState() == EGrpcConnectivityState::TransientFailure);
	CHECK(Logs.Count(Category, ELogVerbosity::Warning, FailedInState) == 2);
	CHECK(Logs.Count(Category, ELogVerbosity::Log, FailedAgain) == 1);
}
