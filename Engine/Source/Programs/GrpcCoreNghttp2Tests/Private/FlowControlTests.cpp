// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// HTTP/2 flow control and interleaving over the real nghttp2 backend (in-memory harness), in GameThread and
// TransportThread mode (sections; a mode the process forces off is skipped):
//   * client -> server: a 256 KiB request under a 16 KiB server SETTINGS_INITIAL_WINDOW_SIZE (the server's
//     connection window is the 65535-byte HTTP/2 default), while the client byte transport takes at most 8 KiB per
//     Write and returns Waiting on every other Write (a full socket send buffer). The request can only complete
//     through the server's WINDOW_UPDATEs and the connection's partial / blocked write retries;
//   * server -> client: a 2.5 MiB response, larger than the client's 1 MiB stream receive window, so the client
//     must consume (acknowledge) DATA chunk by chunk before the message is complete;
//   * interleaved bidi (ping-pong): the server replies to each request message as it arrives (reply-per-message
//     mode), and the client writes the next message only after the previous reply, including one 100 KiB round
//     under the same small window and write limits.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"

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

constexpr int32 GSmallServerWindow = 16 * 1024;
constexpr int32 GMaxClientWriteBytes = 8 * 1024;
constexpr int32 GRequestChars = 256 * 1024;
constexpr int32 GResponseChars = 2560 * 1024; // 2.5 MiB: more than the client's 1 MiB stream window
constexpr int32 GTickBudget = 4000;

// Runs Check(Policy) in a GameThread section and a TransportThread section, each with an explicit policy.
template <typename TCheck>
void ForEachThreadMode(TCheck Check)
{
	SECTION("GameThread mode")
	{
		if (!IsGameThreadModeAvailable())
		{
			SKIP("This process forces TransportThread mode");
		}
		Check(MakeGameThreadTestPolicy(), EGrpcThreadPolicy::GameThread);
	}
	SECTION("TransportThread mode")
	{
		if (!IsTransportThreadModeAvailable())
		{
			SKIP("TransportThread mode is disabled in this process");
		}
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		Check(Policy, EGrpcThreadPolicy::TransportThread);
	}
}

// Small server window and limited client writes on every connection of the harness.
void ConstrainFlowControl(FNghttp2Harness& Harness)
{
	Harness.SetServerInitialWindowSize(GSmallServerWindow);
	Harness.SetClientWriteLimits(GMaxClientWriteBytes, /*bAlternateWaiting*/ true);
}

bool IsAll(const FString& Text, TCHAR Char)
{
	for (const TCHAR C : Text)
	{
		if (C != Char)
		{
			return false;
		}
	}
	return true;
}
}

TEST_CASE("GrpcCoreNghttp2::Flow control: a 256 KiB request under a 16 KiB server window and a 2.5 MiB response both complete",
	"[GrpcCoreNghttp2][FlowControl][MustPass]")
{
	ForEachThreadMode([](const FGrpcConnectionPolicy& Policy, EGrpcThreadPolicy Mode)
	{
		FNghttp2Harness Harness(Policy);
		REQUIRE(Harness.GetTransport()->GetThreadPolicy() == Mode);
		ConstrainFlowControl(Harness);

		// The handler runs on the pumping thread: publish what it saw atomically.
		const TSharedRef<std::atomic<int32>> SeenRequestChars = MakeShared<std::atomic<int32>>(-1);
		const TSharedRef<std::atomic<bool>> bSeenRequestIntact = MakeShared<std::atomic<bool>>(false);
		Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
			[SeenRequestChars, bSeenRequestIntact](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/,
				const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
			{
				FEchoRequest Req;
				if (RequestMessages.Num() == 1 && ParseUnframed(RequestMessages[0], Req))
				{
					bSeenRequestIntact->store(IsAll(Req.Message, TEXT('q')));
					SeenRequestChars->store(Req.Message.Len());
				}
				FEchoResponse Resp;
				Resp.Message = FString::ChrN(GResponseChars, TEXT('r'));
				Responder.PushMessage(Frame(Resp));
				Responder.Finish((int32)EGrpcStatus::Ok);
			});

		FEchoServiceStub Stub(Harness.GetChannel());
		FEchoRequest Request;
		Request.Message = FString::ChrN(GRequestChars, TEXT('q'));
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
		REQUIRE(PumpUntilReady(Future, GTickBudget));

		const FGrpcResult<FEchoResponse>& Result = Future.Get();
		INFO("status " << (int32)Result.GetStatus() << ": " << (Result.IsError() ? TCHAR_TO_UTF8(*Result.GetError().Message) : ""));
		REQUIRE(Result.IsOk());
		CHECK(SeenRequestChars->load() == GRequestChars);
		CHECK(bSeenRequestIntact->load());
		CHECK(Result.GetResponse().Message.Len() == GResponseChars);
		CHECK(IsAll(Result.GetResponse().Message, TEXT('r')));

		// The constraints were in effect: the client waited for WINDOW_UPDATEs and retried short and blocked writes.
		CHECK(Harness.GetServer()->GetWindowUpdatesSent() > 0);
		CHECK(Harness.GetClientShortWrites() > 0);
		CHECK(Harness.GetClientWaitingWrites() > 0);
		CHECK(Harness.GetConnectionsCreated() == 1);
	});
}

TEST_CASE("GrpcCoreNghttp2::Flow control: interleaved bidi ping-pong under a small window, each write after the previous reply",
	"[GrpcCoreNghttp2][FlowControl][Bidi][MustPass]")
{
	ForEachThreadMode([](const FGrpcConnectionPolicy& Policy, EGrpcThreadPolicy Mode)
	{
		FNghttp2Harness Harness(Policy);
		REQUIRE(Harness.GetTransport()->GetThreadPolicy() == Mode);
		ConstrainFlowControl(Harness);

		// Reply-per-message: each request is answered as soon as it is complete; the half-close finishes with OK.
		const TSharedRef<std::atomic<int32>> MessagesSeen = MakeShared<std::atomic<int32>>(0);
		Harness.SetMessageHandler(TEXT("/grpc.test.v1.EchoService/Pipe"),
			[MessagesSeen](const TArray<uint8>& RequestMessage, int32 MessageIndex, FServerResponder& Responder)
			{
				FEchoRequest Req;
				FEchoResponse Resp;
				if (ParseUnframed(RequestMessage, Req))
				{
					Resp.Message = TEXT("pong:") + Req.Message;
				}
				Resp.Index = MessageIndex;
				MessagesSeen->fetch_add(1);
				Responder.PushMessage(Frame(Resp));
			});

		FEchoServiceStub Stub(Harness.GetChannel());
		TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> Call = Stub.Pipe();
		REQUIRE(Call.IsValid());
		TArray<FEchoResponse> Received; // game thread only (game-thread completion)
		Call->OnMessage().AddLambda([&Received](const FEchoResponse& Resp) { Received.Add(Resp); });
		TFuture<FGrpcError> Complete = Call->OnComplete();

		constexpr int32 Rounds = 8;
		constexpr int32 LargeRound = 5;
		constexpr int32 LargeChars = 100 * 1024; // more than the 16 KiB stream window and the 64 KiB connection window
		for (int32 Round = 0; Round < Rounds; ++Round)
		{
			INFO("round " << Round);
			FEchoRequest Req;
			Req.Message = (Round == LargeRound) ? FString::ChrN(LargeChars, TEXT('x')) : FString::Printf(TEXT("ping%d"), Round);
			REQUIRE(Call->Write(Req));
			REQUIRE(PumpUntil([&Received, Round]() { return Received.Num() == Round + 1; }, GTickBudget));
			// Interleaved: the server answered this message before the client sent the next one or half-closed.
			CHECK(MessagesSeen->load() == Round + 1);
			CHECK_FALSE(Complete.IsReady());
			CHECK(Received[Round].Index == Round);
			CHECK(Received[Round].Message == TEXT("pong:") + Req.Message);
		}
		Call->WritesDone();
		REQUIRE(PumpUntilReady(Complete, GTickBudget));
		CHECK(Complete.Get().Status == EGrpcStatus::Ok);
		CHECK(Received.Num() == Rounds);
		CHECK(Harness.GetServer()->GetWindowUpdatesSent() > 0);
	});
}
