// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// End-to-end UNARY RPC over the in-memory loopback transport, driven through the ACTUAL
// protoc-gen-ue generated stub (grpc.test.v1::FEchoServiceStub from Proto/echo.proto).
//
// The whole path is exercised: the stub serializes FEchoRequest and frames it, the loopback
// transport routes the stream to a registered "server" handler (acting as the gRPC server),
// the handler de-frames the request, builds and frames an FEchoResponse, then pushes response
// headers + the message + a grpc-status trailer. The call layer de-frames the response,
// ParseFromArray's it, and resolves the TFuture<FGrpcResult<FEchoResponse>>. Async completion
// is driven by pumping the FTSTicker (the loopback's only "thread"), so the same async / TFuture
// semantics a real backend would use are covered. The error-status path is validated too.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcCallOptions.h"
#include "GrpcCore/GrpcCalls.h"
#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcCoreModule.h"
#include "GrpcCore/GrpcExecutionContextInternal.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcFraming.h"
#include "GrpcCore/GrpcHeaders.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"
#include "GrpcCore/Loopback/GrpcLoopbackTransport.h"

#include "GrpcTestUtils.h"
#include "TestWorkerThread.h"

#include "echo.pb.h"      // messages  (UECpp message mode)
#include "echo.grpc.pb.h" // FEchoServiceStub (UEGrpcCpp grpc mode)

#include <catch2/catch_test_macros.hpp>

using namespace UE::Grpc;

namespace
{
	using grpc::test::v1::FEchoRequest;
	using grpc::test::v1::FEchoResponse;
	using grpc::test::v1::FEchoServiceStub;

	// De-frames exactly one gRPC frame from a framed buffer and parses it into T.
	template <typename T>
	bool ParseFramed(const TArray<uint8>& Framed, T& Out)
	{
		FGrpcFrameReader Reader;
		Reader.Append(MakeArrayView(Framed.GetData(), Framed.Num()));
		FGrpcFrame Frame;
		if (!Reader.NextFrame(Frame))
		{
			return false;
		}
		return Out.ParseFromArray(Frame.Payload);
	}

	// Frames a message ready for FGrpcLoopbackStream::PushResponseMessage.
	template <typename T>
	TArray<uint8> Frame(const T& Message)
	{
		TArray<uint8> Payload;
		Message.SerializeToArray(Payload);
		TArray<uint8> Out;
		UE::Grpc::EncodeFrame(MakeArrayView(Payload.GetData(), Payload.Num()), /*bCompressed*/ false, Out);
		return Out;
	}

	// Trailers carrying an OK status.
	FGrpcMetadata OkTrailers()
	{
		FGrpcMetadata Trailers;
		Trailers.Set(UE::Grpc::Header_GrpcStatus, TEXT("0"));
		return Trailers;
	}

	// A grpc-timeout header value ("10S", "9700000u", ...) in seconds; -1 when malformed.
	double ParseGrpcTimeoutSeconds(const FString& Value)
	{
		if (Value.Len() < 2)
		{
			return -1.0;
		}
		const double Number = FCString::Atod(*Value.LeftChop(1));
		switch (Value[Value.Len() - 1])
		{
		case TEXT('H'): return Number * 3600.0;
		case TEXT('M'): return Number * 60.0;
		case TEXT('S'): return Number;
		case TEXT('m'): return Number / 1000.0;
		case TEXT('u'): return Number / 1000000.0;
		case TEXT('n'): return Number / 1000000000.0;
		default: return -1.0;
		}
	}

	// A transport that stays Connecting until the test broadcasts a state (WaitForReady then has to wait). Streams
	// go to an inner loopback transport. Game thread only.
	class FNotReadyTransport final : public IGrpcTransport
	{
	public:
		virtual FString GetBackendName() const override { return TEXT("not-ready"); }
		virtual TSharedRef<IGrpcClientStream> StartStream(const FString& Authority, const FString& Scheme, const FString& Path, const FGrpcMetadata& RequestHeaders) override
		{
			return Inner->StartStream(Authority, Scheme, Path, RequestHeaders);
		}
		virtual EGrpcConnectivityState GetConnectivityState() const override { return State; }
		virtual FOnConnectivityStateChanged& OnConnectivityStateChanged() override { return StateChanged; }
		virtual EGrpcThreadPolicy GetThreadPolicy() const override { return EGrpcThreadPolicy::GameThread; }

		void SetState(EGrpcConnectivityState NewState)
		{
			State = NewState;
			StateChanged.Broadcast(NewState);
		}

	private:
		TSharedRef<FGrpcLoopbackTransport> Inner = FGrpcLoopbackTransport::Create();
		EGrpcConnectivityState State = EGrpcConnectivityState::Connecting;
		FOnConnectivityStateChanged StateChanged;
	};
}

TEST_CASE("GrpcCore::Loopback::Unary echo round-trips through the generated stub", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();

	// "Server": echo the request message straight back.
	bool bHandlerRan = false;
	FString SeenRequestMessage;
	Transport->SetHandlerForPath(TEXT("/grpc.test.v1.EchoService/Echo"),
		[&bHandlerRan, &SeenRequestMessage](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			bHandlerRan = true;

			// Standard request headers must have been injected by the channel.
			const FString* ContentType = Headers.Find(UE::Grpc::Header_ContentType);
			CHECK((ContentType != nullptr && *ContentType == UE::Grpc::ContentType_Grpc));

			// One framed request message should have been sent, then a half-close. No REQUIRE here: the handler
			// runs inside a ticker-dispatched call, where a thrown test failure would unwind through the engine
			// ticker. CHECK, then fail the call (the test thread's REQUIRE on the result stops the test).
			const TArray<TArray<uint8>>& Sent = Stream->GetSentMessages();
			CHECK(Sent.Num() == 1);
			CHECK(Stream->DidSendWritesDone());

			FEchoRequest Req;
			const bool bParsed = Sent.Num() == 1 && ParseFramed(Sent[0], Req);
			CHECK(bParsed);
			if (!bParsed)
			{
				FGrpcMetadata Trailers;
				Trailers.Set(UE::Grpc::Header_GrpcStatus, FString::FromInt((int32)EGrpcStatus::Internal));
				Stream->PushClose(EGrpcStatus::Internal, Trailers);
				return;
			}
			SeenRequestMessage = Req.Message;

			FEchoResponse Resp;
			Resp.Message = Req.Message; // echo
			Resp.Index = 0;

			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Frame(Resp));
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);

	FEchoRequest Request;
	Request.Message = TEXT("hello grpc");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);

	REQUIRE(GrpcTest::PumpUntilReady(Future));
	REQUIRE(Future.IsReady());

	const FGrpcResult<FEchoResponse>& Result = Future.Get();
	CHECK(bHandlerRan);
	CHECK(SeenRequestMessage == TEXT("hello grpc"));
	REQUIRE(Result.IsOk());
	CHECK(Result.GetResponse().Message == TEXT("hello grpc"));
	CHECK(Result.GetStatus() == EGrpcStatus::Ok);
}

TEST_CASE("GrpcCore::Loopback::Unary surfaces a non-OK status as an FGrpcError", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();

	// "Server": reject with PERMISSION_DENIED and a (percent-encoded) message, no response body.
	Transport->SetHandlerForPath(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			FGrpcMetadata Trailers;
			Trailers.Set(UE::Grpc::Header_GrpcStatus, FString::FromInt(static_cast<int32>(EGrpcStatus::PermissionDenied)));
			Trailers.Set(UE::Grpc::Header_GrpcMessage, UE::Grpc::PercentEncodeGrpcMessage(TEXT("nope, denied")));

			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushClose(EGrpcStatus::PermissionDenied, Trailers);
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);

	FEchoRequest Request;
	Request.Message = TEXT("please");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(GrpcTest::PumpUntilReady(Future));

	const FGrpcResult<FEchoResponse>& Result = Future.Get();
	REQUIRE(Result.IsError());
	CHECK(Result.GetError().Status == EGrpcStatus::PermissionDenied);
	CHECK(Result.GetError().Message == TEXT("nope, denied"));
	CHECK(Result.GetStatus() == EGrpcStatus::PermissionDenied);
}

TEST_CASE("GrpcCore::Loopback::Unary honors call options (auth + deadline headers)", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();

	FString SeenAuth;
	FString SeenTimeout;
	Transport->SetHandler(
		[&SeenAuth, &SeenTimeout](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			if (const FString* Auth = Headers.Find(UE::Grpc::Header_Authorization)) { SeenAuth = *Auth; }
			if (const FString* Timeout = Headers.Find(UE::Grpc::Header_GrpcTimeout)) { SeenTimeout = *Timeout; }

			FEchoResponse Resp;
			Resp.Message = TEXT("ok");
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Frame(Resp));
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);

	FGrpcCallOptions Options;
	Options.AuthToken = TEXT("tok-xyz");
	Options.Deadline = FTimespan::FromSeconds(10);

	FEchoRequest Request;
	Request.Message = TEXT("hi");

	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request, Options);
	REQUIRE(GrpcTest::PumpUntilReady(Future));

	CHECK(Future.Get().IsOk());
	CHECK(SeenAuth == TEXT("Bearer tok-xyz"));
	CHECK(SeenTimeout == TEXT("10S"));
}

namespace
{
	// A request whose serialization always fails (drives the unary call's local serialization-failure path).
	class FUnserializableRequest : public FProtoMessage
	{
	public:
		virtual bool SerializeTo(FProtoWriter& /*Writer*/) const override { return false; }
		virtual bool MergeFrom(FProtoReader& /*Reader*/) override { return true; }
		virtual int32 GetSerializedSize() const override { return 0; }
	};
}

TEST_CASE("GrpcCore::Loopback::Unary serialization failure resolves Internal and frees the stream", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	TWeakPtr<FGrpcLoopbackStream> WeakStream;
	bool bSawCancelled = false;
	Transport->SetHandler(
		[&WeakStream, &bSawCancelled](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			WeakStream = Stream;
			bSawCancelled = Stream->WasCancelled();
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FGrpcCallOptions Options;
	Options.Deadline = FTimespan::FromSeconds(10); // also arms a deadline timer that must not keep the call alive

	TFuture<FGrpcResult<FEchoResponse>> Future =
		MakeUnaryCall<FUnserializableRequest, FEchoResponse>(Channel, TEXT("/grpc.test.v1.EchoService/Echo"), FUnserializableRequest(), Options);
	REQUIRE(GrpcTest::PumpUntilReady(Future));
	REQUIRE(Future.Get().IsError());
	CHECK(Future.Get().GetError().Status == EGrpcStatus::Internal);

	// Let the handler run and the Cancelled close be delivered (ignored: the call already resolved).
	for (int32 Tick = 0; Tick < 8; ++Tick)
	{
		GrpcTest::TickOnce();
	}
	CHECK(bSawCancelled);
	// No State<->Stream cycle left: nothing holds the stream once the call resolved and the close was delivered.
	CHECK_FALSE(WeakStream.IsValid());
}

TEST_CASE("GrpcCore::Loopback::Registry resolves the loopback factory by name", "[GrpcCore][Loopback][Registry][MustPass]")
{
	// Tests do not rely on module-startup registration (LowLevelTests may not load modules), so
	// register the loopback factory explicitly, then resolve it through the registry the way a
	// production channel would when no caller-supplied transport is provided.
	FGrpcTransportRegistry& Registry = FGrpcTransportRegistry::Get();
	Registry.RegisterFactory(FGrpcLoopbackTransportFactory::Create());

	REQUIRE(Registry.HasAnyFactory());
	TSharedPtr<IGrpcTransportFactory> Factory = Registry.FindFactory(TEXT("loopback"));
	REQUIRE(Factory.IsValid());
	CHECK(Factory->GetBackendName() == TEXT("loopback"));

	TSharedPtr<IGrpcTransport> Transport = Registry.CreateTransport(TEXT("loopback"));
	REQUIRE(Transport.IsValid());
	CHECK(Transport->GetBackendName() == TEXT("loopback"));
	CHECK(Transport->GetThreadPolicy() == EGrpcThreadPolicy::GameThread);

	Registry.UnregisterFactory(TEXT("loopback"));
}

TEST_CASE("GrpcCore::Loopback::Registry never picks the loopback for an empty backend name", "[GrpcCore][Loopback][Registry][MustPass]")
{
	// GrpcCoreTests registers no other backend, so only the loopback is registered here.
	FGrpcTransportRegistry& Registry = FGrpcTransportRegistry::Get();
	Registry.RegisterFactory(FGrpcLoopbackTransportFactory::Create());

	CHECK_FALSE(Registry.FindFactory(FString()).IsValid());
	CHECK(Registry.FindFactory(TEXT("loopback")).IsValid());
	{
		GrpcTest::FScopedLogSuppression QuietNoFactory(LogGrpcCore); // "no factory" is logged at Warning on purpose
		CHECK_FALSE(Registry.CreateTransport(FString()).IsValid());
		CHECK_FALSE(Registry.CreateTransport(TEXT("no-such-backend")).IsValid());
	}

	Registry.UnregisterFactory(TEXT("loopback"));
}

TEST_CASE("GrpcCore::Loopback::Channel without a matching backend completes calls Unavailable", "[GrpcCore][Loopback][Registry][MustPass]")
{
	FGrpcTransportRegistry& Registry = FGrpcTransportRegistry::Get();
	Registry.RegisterFactory(FGrpcLoopbackTransportFactory::Create());

	TArray<TSharedRef<FGrpcChannel>> Channels;
	{
		GrpcTest::FScopedLogSuppression QuietNoFactory(LogGrpcCore); // "no factory" is logged at Warning on purpose
		Channels.Add(FGrpcChannel::Create(TEXT("default.test"))); // empty BackendName: the loopback is not picked
		FGrpcChannelParams Params;
		Params.BackendName = TEXT("no-such-backend");
		Channels.Add(FGrpcChannel::Create(TEXT("named.test"), Params));
	}

	for (const TSharedRef<FGrpcChannel>& Channel : Channels)
	{
		CHECK(Channel->GetTransport()->GetBackendName() != TEXT("loopback"));
		CHECK(Channel->GetConnectivityState() == EGrpcConnectivityState::Shutdown);
		TFuture<bool> Ready = Channel->WaitForReady(/*TimeoutSeconds*/ 5.0);
		REQUIRE(Ready.IsReady());
		CHECK_FALSE(Ready.Get());

		FEchoServiceStub Stub(Channel);
		FEchoRequest Request;
		TFuture<FGrpcResult<FEchoResponse>> Unary = Stub.Echo(Request);
		TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> StreamCall = Stub.Stream(Request);
		REQUIRE(StreamCall.IsValid());
		TFuture<FGrpcError> StreamDone = StreamCall->OnComplete();
		TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> BidiCall =
			MakeBidiStreamCall<FEchoRequest, FEchoResponse>(Channel, TEXT("/grpc.test.v1.EchoService/Pipe"), FGrpcCallOptions());
		REQUIRE(BidiCall.IsValid());
		TFuture<FGrpcError> BidiDone = BidiCall->OnComplete();

		REQUIRE(GrpcTest::PumpUntilReady(Unary));
		REQUIRE(GrpcTest::PumpUntilReady(StreamDone));
		REQUIRE(GrpcTest::PumpUntilReady(BidiDone));
		REQUIRE(Unary.Get().IsError());
		CHECK(Unary.Get().GetError().Status == EGrpcStatus::Unavailable);
		CHECK(Unary.Get().GetError().Message.Contains(TEXT("no gRPC transport backend registered")));
		CHECK(StreamDone.Get().Status == EGrpcStatus::Unavailable);
		CHECK(BidiDone.Get().Status == EGrpcStatus::Unavailable);
	}

	Registry.UnregisterFactory(TEXT("loopback"));
}

TEST_CASE("GrpcCore::Loopback::Channel without a backend closes the stream even when the game-thread context drops the close task", "[GrpcCore][Loopback][Registry][MustPass]")
{
	struct FRestart
	{
		~FRestart() { UE::Grpc::RestartGameThreadExecutionContext(); }
	} Restart;

	TSharedPtr<FGrpcChannel> Channel;
	{
		GrpcTest::FScopedLogSuppression QuietNoFactory(LogGrpcCore); // "no factory" is logged at Warning on purpose
		FGrpcChannelParams Params;
		Params.BackendName = TEXT("no-such-backend");
		Channel = FGrpcChannel::Create(TEXT("dropped.test"), Params);
	}

	// After shutdown the context destroys a posted task at once. The unavailable transport's close task must
	// still close its stream (its Dropped path), not leave it open forever.
	UE::Grpc::ShutdownGameThreadExecutionContext();
	TSharedRef<IGrpcClientStream> Stream = Channel->GetTransport()->StartStream(TEXT("dropped.test"), TEXT("https"), TEXT("/grpc.test.v1.EchoService/Echo"), FGrpcMetadata());
	CHECK_FALSE(Stream->IsOpen());
}

TEST_CASE("GrpcCore::Loopback::Channel reports connectivity and WaitForReady", "[GrpcCore][Loopback][Connectivity][MustPass]")
{
	// The loopback backend is always Ready (no real connection), so a channel over it reports Ready and
	// WaitForReady resolves true immediately. This exercises the connection-state surface that the real
	// nghttp2/console backends use to expose reuse/multiplexing connection health.
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);

	CHECK(Channel->GetConnectivityState() == EGrpcConnectivityState::Ready);

	TFuture<bool> Ready = Channel->WaitForReady(/*TimeoutSeconds*/ 5.0);
	REQUIRE(Ready.IsReady()); // already Ready -> resolved synchronously, no ticking required
	CHECK(Ready.Get());
}

TEST_CASE("GrpcCore::Loopback::Unary bCompress is reserved: requests carry compressed flag 0", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	int32 SeenCount = 0;
	int32 SeenFlag = -1;
	Transport->SetHandler(
		[&SeenCount, &SeenFlag](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			const TArray<TArray<uint8>>& Sent = Stream->GetSentMessages();
			SeenCount = Sent.Num();
			if (Sent.Num() > 0 && Sent[0].Num() > 0)
			{
				SeenFlag = Sent[0][0];
			}
			FEchoResponse Resp;
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Frame(Resp));
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);
	FGrpcCallOptions Options;
	Options.bCompress = true; // no codec: ignored
	FEchoRequest Request;
	Request.Message = TEXT("not compressed");
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request, Options);
	REQUIRE(GrpcTest::PumpUntilReady(Future));
	CHECK(Future.Get().IsOk());
	CHECK(SeenCount == 1);
	CHECK(SeenFlag == 0);
}

TEST_CASE("GrpcCore::Loopback::Unary oversized response resolves ResourceExhausted at once and cancels the stream", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	TSharedPtr<FGrpcLoopbackStream> HeldStream; // the test's own ref, so the stream can be inspected after the call
	Transport->SetHandler(
		[&HeldStream](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			HeldStream = Stream;
			// A header announcing 4 MiB + 1 (over the default receive cap), then a few payload bytes. The
			// "server" never closes: only the client's cancel can end the stream.
			const uint8 Oversized[] = { 0, 0x00, 0x40, 0x00, 0x01, 1, 2, 3 };
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(MakeArrayView(Oversized, UE_ARRAY_COUNT(Oversized)));
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);
	FEchoRequest Request;
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(GrpcTest::PumpUntilReady(Future));
	REQUIRE(Future.Get().IsError());
	CHECK(Future.Get().GetError().Status == EGrpcStatus::ResourceExhausted);
	REQUIRE(HeldStream.IsValid());
	CHECK(HeldStream->WasCancelled());

	// The Cancelled close is ignored (the promise is set once); then only the test holds the stream.
	for (int32 Tick = 0; Tick < 8; ++Tick)
	{
		GrpcTest::TickOnce();
	}
	CHECK(Future.Get().GetError().Status == EGrpcStatus::ResourceExhausted);
	TWeakPtr<FGrpcLoopbackStream> WeakStream = HeldStream;
	HeldStream.Reset();
	CHECK_FALSE(WeakStream.IsValid());
}

TEST_CASE("GrpcCore::Loopback::Channel WaitForReady leaves no connectivity binding behind", "[GrpcCore][Loopback][Connectivity][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	CHECK(Transport->ConnectIfIdle(TEXT("loopback.test"), TEXT("https"))); // nothing to connect: always Ready
	for (int32 Index = 0; Index < 4; ++Index)
	{
		TFuture<bool> Ready = Channel->WaitForReady(/*TimeoutSeconds*/ 5.0);
		REQUIRE(Ready.IsReady());
		CHECK(Ready.Get());
	}
	CHECK_FALSE(Transport->OnConnectivityStateChanged().IsBound());
}

TEST_CASE("GrpcCore::Loopback::Channel WaitForReady without a timeout resolves false when the transport shuts down", "[GrpcCore][Loopback][Connectivity][MustPass]")
{
	TSharedRef<FNotReadyTransport> Transport = MakeShared<FNotReadyTransport>();
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("not-ready.test"), Transport);
	TFuture<bool> Ready = Channel->WaitForReady(); // no timeout
	GrpcTest::TickOnce();
	CHECK_FALSE(Ready.IsReady());

	Transport->SetState(EGrpcConnectivityState::TransientFailure); // not terminal: still waiting
	CHECK_FALSE(Ready.IsReady());
	Transport->SetState(EGrpcConnectivityState::Shutdown);
	REQUIRE(Ready.IsReady());
	CHECK_FALSE(Ready.Get());

	// The binding is removed (deferred to the game-thread context).
	GrpcTest::PumpTickerUntil([&Transport]() { return !Transport->OnConnectivityStateChanged().IsBound(); });
	CHECK_FALSE(Transport->OnConnectivityStateChanged().IsBound());
}

TEST_CASE("GrpcCore::Loopback::Channel WaitForReady without a timeout resolves false when the channel and transport are released", "[GrpcCore][Loopback][Connectivity][MustPass]")
{
	TFuture<bool> Ready;
	TWeakPtr<IGrpcTransport> WeakTransport;
	{
		TSharedRef<FNotReadyTransport> Transport = MakeShared<FNotReadyTransport>();
		WeakTransport = Transport;
		TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("not-ready.test"), Transport);
		Ready = Channel->WaitForReady(); // no timeout: only the transport's connectivity binding holds the wait
		GrpcTest::TickOnce();
		CHECK_FALSE(Ready.IsReady());
	}
	// Releasing the last references destroys the transport and its binding: the wait resolves false (it used to
	// destroy the unset promise, a broken-promise assert).
	CHECK_FALSE(WeakTransport.IsValid());
	REQUIRE(Ready.IsReady());
	CHECK_FALSE(Ready.Get());
}

TEST_CASE("GrpcCore::Loopback::Unary a whole response followed by a truncated message resolves Internal", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	Transport->SetHandler(
		[](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			FEchoResponse Resp;
			Resp.Message = TEXT("whole");
			// A header announcing 10 payload bytes followed by only 3 of them.
			const uint8 Truncated[] = { 0, 0x00, 0x00, 0x00, 0x0A, 1, 2, 3 };
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Frame(Resp));
			Stream->PushResponseMessage(MakeArrayView(Truncated, UE_ARRAY_COUNT(Truncated)));
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);
	FEchoRequest Request;
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(GrpcTest::PumpUntilReady(Future));
	REQUIRE(Future.Get().IsError());
	CHECK(Future.Get().GetError().Status == EGrpcStatus::Internal);
	CHECK(Future.Get().GetError().Message == TEXT("stream ended with an incomplete message"));
}

TEST_CASE("GrpcCore::Loopback::Unary a compressed response frame resolves Internal and cancels the stream", "[GrpcCore][Loopback][Unary][MustPass]")
{
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	TSharedPtr<FGrpcLoopbackStream> HeldStream;
	Transport->SetHandler(
		[&HeldStream](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			HeldStream = Stream;
			FEchoResponse Resp;
			Resp.Message = TEXT("looks compressed");
			TArray<uint8> Payload;
			Resp.SerializeToArray(Payload);
			TArray<uint8> Framed;
			UE::Grpc::EncodeFrame(MakeArrayView(Payload.GetData(), Payload.Num()), /*bCompressed*/ true, Framed);
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Framed);
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});

	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);
	FEchoRequest Request;
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(GrpcTest::PumpUntilReady(Future));
	REQUIRE(Future.Get().IsError());
	CHECK(Future.Get().GetError().Status == EGrpcStatus::Internal);
	CHECK(Future.Get().GetError().Message == TEXT("compressed message received without grpc-encoding"));
	REQUIRE(HeldStream.IsValid());
	CHECK(HeldStream->WasCancelled());
	HeldStream.Reset();
}

TEST_CASE("GrpcCore::Loopback::Unary deadline counts from the invocation when the start is posted to the completion context", "[GrpcCore][Loopback][Unary][MustPass]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("needs a worker thread");
	}
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	FString SeenTimeout;
	Transport->SetHandlerForPath(TEXT("/grpc.test.v1.EchoService/Echo"),
		[&SeenTimeout](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			if (const FString* Timeout = Headers.Find(UE::Grpc::Header_GrpcTimeout)) { SeenTimeout = *Timeout; }
			Stream->PushResponseHeaders(FGrpcMetadata());
			Stream->PushResponseMessage(Frame(FEchoResponse()));
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});
	// "Hang": never answers, so only the local deadline timer completes the call.
	Transport->SetHandlerForPath(TEXT("/grpc.test.v1.EchoService/Stream"),
		[](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			Stream->PushResponseHeaders(FGrpcMetadata());
		});
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);

	// Invoked on a worker: the start is posted to the game-thread context, which drains 0.3 s later.
	FGrpcCallOptions EchoOptions;
	EchoOptions.Deadline = FTimespan::FromSeconds(10);
	FGrpcCallOptions HangOptions;
	HangOptions.Deadline = FTimespan::FromSeconds(1);
	TFuture<FGrpcResult<FEchoResponse>> Echo;
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> Hang;
	double InvokedAt = 0.0;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Stub, &EchoOptions, &HangOptions, &Echo, &Hang, &InvokedAt]()
	{
		InvokedAt = FPlatformTime::Seconds();
		Echo = Stub.Echo(FEchoRequest(), EchoOptions);
		Hang = Stub.Stream(FEchoRequest(), HangOptions);
	});
	Worker.Wait();
	REQUIRE(Hang.IsValid());
	TFuture<FGrpcError> HangDone = Hang->OnComplete();
	FPlatformProcess::Sleep(0.3f);

	// The header carries the time left, not the full 10 s.
	REQUIRE(GrpcTest::PumpUntilReady(Echo));
	CHECK(Echo.Get().IsOk());
	const double SentSeconds = ParseGrpcTimeoutSeconds(SeenTimeout);
	INFO("grpc-timeout sent: " << TCHAR_TO_UTF8(*SeenTimeout));
	CHECK(SentSeconds > 5.0);
	CHECK(SentSeconds <= 9.75);

	// The local timer fires 1 s after the invocation, not 1 s after the late start.
	const double PumpEnd = FPlatformTime::Seconds() + 5.0;
	while (!HangDone.IsReady() && FPlatformTime::Seconds() < PumpEnd)
	{
		GrpcTest::TickOnce();
		FPlatformProcess::Sleep(0.001f);
	}
	const double CompletedAfter = FPlatformTime::Seconds() - InvokedAt;
	REQUIRE(HangDone.IsReady());
	CHECK(HangDone.Get().Status == EGrpcStatus::DeadlineExceeded);
	CHECK(CompletedAfter < 1.25);
}

TEST_CASE("GrpcCore::Loopback calls whose deadline passed before the posted start ran complete DeadlineExceeded without a stream", "[GrpcCore][Loopback][Unary][MustPass]")
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		SKIP("needs a worker thread");
	}
	TSharedRef<FGrpcLoopbackTransport> Transport = FGrpcLoopbackTransport::Create();
	int32 StreamsStarted = 0;
	Transport->SetHandler(
		[&StreamsStarted](const FString& Path, const FGrpcMetadata& Headers, TSharedRef<FGrpcLoopbackStream> Stream)
		{
			++StreamsStarted;
			Stream->PushClose(EGrpcStatus::Ok, OkTrailers());
		});
	TSharedRef<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(TEXT("loopback.test"), Transport);
	FEchoServiceStub Stub(Channel);

	FGrpcCallOptions Options;
	Options.Deadline = FTimespan::FromMilliseconds(100);
	TFuture<FGrpcResult<FEchoResponse>> Unary;
	TSharedPtr<FGrpcServerStreamCall<FEchoRequest, FEchoResponse>> StreamCall;
	TSharedPtr<FGrpcBidiStreamCall<FEchoRequest, FEchoResponse>> BidiCall;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([&Stub, &Options, &Unary, &StreamCall, &BidiCall]()
	{
		Unary = Stub.Echo(FEchoRequest(), Options);
		StreamCall = Stub.Stream(FEchoRequest(), Options);
		BidiCall = Stub.Pipe(Options);
		BidiCall->Write(FEchoRequest()); // queued behind the start; dropped with it
	});
	Worker.Wait();
	REQUIRE(StreamCall.IsValid());
	REQUIRE(BidiCall.IsValid());
	TFuture<FGrpcError> StreamDone = StreamCall->OnComplete();
	TFuture<FGrpcError> BidiDone = BidiCall->OnComplete();
	FPlatformProcess::Sleep(0.2f); // the deadline passes before the context drains

	GrpcTest::TickOnce(); // runs the posted starts
	REQUIRE(Unary.IsReady());
	REQUIRE(StreamDone.IsReady());
	REQUIRE(BidiDone.IsReady());
	REQUIRE(Unary.Get().IsError());
	CHECK(Unary.Get().GetError().Status == EGrpcStatus::DeadlineExceeded);
	CHECK(StreamDone.Get().Status == EGrpcStatus::DeadlineExceeded);
	CHECK(BidiDone.Get().Status == EGrpcStatus::DeadlineExceeded);
	CHECK_FALSE(BidiCall->Write(FEchoRequest()));
	for (int32 Tick = 0; Tick < 8; ++Tick)
	{
		GrpcTest::TickOnce();
	}
	CHECK(StreamsStarted == 0);
}
