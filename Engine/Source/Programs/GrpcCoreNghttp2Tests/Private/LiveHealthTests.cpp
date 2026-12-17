// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// OPT-IN live tests: the real FNghttp2Transport + real FSocketByteTransport + real TLS (engine root
// certificate store, normal verification, no custom CA, no pin) against a server YOU configure, using the
// standard gRPC health check grpc.health.v1.Health/Check (no authentication). Hidden from normal runs
// ([.] tag), so a default run never touches the network. With no target configured the tests skip.
//
//   Direct:       calls the target itself. Expects status OK and SERVING. Every response initial-metadata
//                 key/value is logged, so a run shows which build answered.
//   Background:   the direct health check started from a worker thread on a TransportThread-policy
//                 channel with EGrpcCompletionThread::TransportThread. Nothing ticks the game thread while
//                 it runs: the continuation must run on the transport thread.
//   Gateway:      a gateway that does not route Health/Check answers grpc-status 12 UNIMPLEMENTED.
//                 That is the expected result: it proves TLS + ALPN h2 + HTTP/2 + gRPC trailers work
//                 through the gateway. Any transport failure (UNAVAILABLE, connect/TLS error, timeout)
//                 fails the test.
//
// HOW TO RUN (hidden tests run when selected by tag):
//   ./GrpcCoreNghttp2Tests.exe "[Live]"
// Targets (command line is checked first, then the environment variable):
//   -GrpcLiveHealthTarget=host:443    or env GRPCCORE_LIVE_HEALTH_TARGET   (direct and background tests)
//   -GrpcLiveGatewayTarget=host:443   or env GRPCCORE_LIVE_GATEWAY_TARGET  (gateway test)
// Each test first waits (up to 30 s) for DNS to resolve the target host: on some platforms the network is
// not up when the program starts, so name resolution fails for the first seconds.
// Windows binary from WSL: pass the vars through WSLENV, e.g.
//   WSLENV=GRPCCORE_LIVE_HEALTH_TARGET GRPCCORE_LIVE_HEALTH_TARGET=host:443 ./GrpcCoreNghttp2Tests.exe "[Live]"

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcError.h"
#include "GrpcCore/GrpcFraming.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"
#include "GrpcCore/IGrpcTransport.h"

#include "ByteTransport/FSocketByteTransport.h"
#include "Nghttp2/Nghttp2Transport.h"
#include "Threading/GrpcTransportSettings.h"
#include "Threading/GrpcTransportThread.h"

#include "Async/Async.h"
#include "Harness/TestWorkerThread.h"
#include "HAL/PlatformTLS.h"

#include "AddressInfoTypes.h"
#include "HAL/PlatformProcess.h"
#include "SocketSubsystem.h"
#include "HAL/PlatformMisc.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "HAL/PlatformTime.h"
#include "Containers/Ticker.h"

#include "grpc/health/v1/health.pb.h"
#include "grpc/health/v1/health.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

#if PLATFORM_ANDROID
#include <dirent.h>
#include <stdio.h>
#endif

using namespace UE::Grpc;

namespace
{
	using grpc::health::v1::FHealthCheckRequest;
	using grpc::health::v1::FHealthCheckResponse;
	using grpc::health::v1::FHealthStub;

	constexpr double LiveCallTimeoutSeconds = 20.0;

	// Waits until the target host name resolves (on some platforms the network is not up when the program starts).
	bool WaitForDns(const FString& Target, double TimeoutSeconds)
	{
		FString Host = Target;
		int32 ColonIndex = INDEX_NONE;
		if (Target.FindLastChar(TEXT(':'), ColonIndex))
		{
			Host = Target.Left(ColonIndex);
		}

		ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		if (Subsystem == nullptr)
		{
			UE_LOGF(LogTemp, Warning, "No socket subsystem for DNS wait on %ls", *Target);
			return false;
		}

		const double StartTime = FPlatformTime::Seconds();
		int32 LastReturnCode = SE_NO_ERROR;
		do
		{
			const FAddressInfoResult Result = Subsystem->GetAddressInfo(*Host, nullptr, EAddressInfoFlags::Default, NAME_None, ESocketType::SOCKTYPE_Streaming);
			LastReturnCode = int32(Result.ReturnCode);
			if (Result.ReturnCode == SE_NO_ERROR && Result.Results.Num() > 0)
			{
				UE_LOGF(LogTemp, Display, "DNS ready for %ls after %.2fs", *Host, FPlatformTime::Seconds() - StartTime);
				return true;
			}
			FPlatformProcess::Sleep(0.5f);
		}
		while (FPlatformTime::Seconds() - StartTime < TimeoutSeconds);

		UE_LOGF(LogTemp, Warning, "DNS not ready for %ls after %.2fs (last return code %d)", *Host, FPlatformTime::Seconds() - StartTime, LastReturnCode);
		return false;
	}

	// Real-time pump: sockets and TLS need wall-clock time to pass.
	bool PumpRealtime(TFunctionRef<bool()> Predicate, double TimeoutSeconds)
	{
		double Last = FPlatformTime::Seconds();
		const double End = Last + TimeoutSeconds;
		while (!Predicate())
		{
			const double Now = FPlatformTime::Seconds();
			if (Now >= End)
			{
				return Predicate();
			}
			FTSTicker::GetCoreTicker().Tick(float(Now - Last));
			Last = Now;
			FPlatformProcess::Sleep(0.001f);
		}
		return true;
	}

	// Command line (-Name=value) first, then the environment variable. Empty when neither is set.
	FString ReadTarget(const TCHAR* CommandLineName, const TCHAR* EnvName)
	{
		FString Value;
		if (FParse::Value(FCommandLine::Get(), CommandLineName, Value) && !Value.IsEmpty())
		{
			return Value;
		}
		return FPlatformMisc::GetEnvironmentVariable(EnvName);
	}

	// A fresh TLS channel over the REAL socket transport, engine default root store.
#if PLATFORM_ANDROID
	// The LowLevelTests APK carries no cacert.pem and the engine's Android root loader only scans
	// /system/etc/security/cacerts through IFileManager, which yields no roots on current devices
	// (Android 14+ serves the trust store from the Conscrypt APEX). Read the device trust store directly
	// and hand it to the transport as extra trusted roots. Each file holds one PEM certificate followed
	// by a text dump; the transport's PEM reader skips the text.
	const FString& GetAndroidSystemCaPem()
	{
		static const FString CachedPem = []()
		{
			const char* Dirs[] = { "/apex/com.android.conscrypt/cacerts", "/system/etc/security/cacerts" };
			for (const char* Dir : Dirs)
			{
				DIR* Handle = opendir(Dir);
				if (Handle == nullptr)
				{
					continue;
				}
				TArray<ANSICHAR> Pem;
				int32 Files = 0;
				while (dirent* Entry = readdir(Handle))
				{
					if (Entry->d_name[0] == '.')
					{
						continue;
					}
					const FString Path = FString::Printf(TEXT("%hs/%hs"), Dir, Entry->d_name);
					if (FILE* File = fopen(TCHAR_TO_UTF8(*Path), "rb"))
					{
						char Buffer[4096];
						size_t Read = 0;
						while ((Read = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
						{
							Pem.Append(Buffer, static_cast<int32>(Read));
						}
						fclose(File);
						Pem.Add('\n');
						++Files;
					}
				}
				closedir(Handle);
				if (Files > 0)
				{
					Pem.Add('\0');
					UE_LOGF(LogTemp, Display, "Loaded %d CA certificates from %s", Files, Dir);
					return FString(UTF8_TO_TCHAR(Pem.GetData()));
				}
			}
			UE_LOGF(LogTemp, Warning, "No Android system CA certificates found");
			return FString();
		}();
		return CachedPem;
	}
#endif

	// OutByteTransports (GameThread policy only: the factory then runs on the game thread) records the socket
	// transports the channel creates, so a test can check what their TLS handshakes did.
	TSharedRef<FGrpcChannel> MakeLiveChannel(const FString& Target, EGrpcThreadPolicy ThreadPolicy = EGrpcThreadPolicy::GameThread,
		TArray<TSharedRef<UE::Grpc::Nghttp2::FSocketByteTransport>>* OutByteTransports = nullptr)
	{
		FGrpcConnectionPolicy Policy;
		Policy.bUsePlaintext = false;
		Policy.ThreadPolicy = ThreadPolicy;
#if PLATFORM_ANDROID
		Policy.TrustedCaCertificatesPem = GetAndroidSystemCaPem();
#endif
		FGrpcChannelParams Params;
		Params.Scheme = TEXT("https");
		Params.ConnectionPolicy = Policy;
		TSharedRef<UE::Grpc::Nghttp2::FNghttp2Transport> Transport = UE::Grpc::Nghttp2::FNghttp2Transport::Create(Policy);
		if (OutByteTransports != nullptr)
		{
			check(ThreadPolicy == EGrpcThreadPolicy::GameThread);
			Transport->SetByteTransportFactory([Policy, OutByteTransports](const FString& Host, uint16 Port, const FString& Authority)
				-> TSharedRef<UE::Grpc::Nghttp2::IGrpcByteTransport>
			{
				TSharedRef<UE::Grpc::Nghttp2::FSocketByteTransport> ByteTransport = StaticCastSharedRef<UE::Grpc::Nghttp2::FSocketByteTransport>(
					UE::Grpc::Nghttp2::FSocketByteTransport::Create(Host, Port, Authority, Policy));
				OutByteTransports->Add(ByteTransport);
				return ByteTransport;
			});
		}
		return FGrpcChannel::CreateWithTransport(Target, Transport, Params);
	}

	FGrpcCallOptions LiveOptions()
	{
		FGrpcCallOptions Options;
		Options.Deadline = FTimespan::FromSeconds(LiveCallTimeoutSeconds);
		return Options;
	}
}

TEST_CASE("GrpcCoreNghttp2Live::Health check (direct target)", "[.][Live][GrpcCoreNghttp2Live]")
{
	const FString Target = ReadTarget(TEXT("GrpcLiveHealthTarget="), TEXT("GRPCCORE_LIVE_HEALTH_TARGET"));
	if (Target.IsEmpty())
	{
		SKIP("No live target: set GRPCCORE_LIVE_HEALTH_TARGET or pass -GrpcLiveHealthTarget=host:443");
	}
	INFO("target: " << TCHAR_TO_UTF8(*Target));
	REQUIRE(WaitForDns(Target, 30.0));
	TArray<TSharedRef<UE::Grpc::Nghttp2::FSocketByteTransport>> ByteTransports;
	TSharedRef<FGrpcChannel> Channel = MakeLiveChannel(Target, EGrpcThreadPolicy::GameThread, &ByteTransports);

	// Raw stream: the typed unary API hides response initial metadata.
	TSharedRef<IGrpcClientStream> Stream = Channel->StartCall(TEXT("/grpc.health.v1.Health/Check"), LiveOptions());
	FGrpcMetadata Headers;
	FGrpcFrameReader Reader;
	bool bHeaders = false, bClosed = false;
	EGrpcStatus Status = EGrpcStatus::Unknown;
	Stream->OnHeaders().BindLambda([&](const FGrpcMetadata& H) { Headers = H; bHeaders = true; });
	Stream->OnMessageBytes().BindLambda([&](TArrayView<const uint8> Bytes) { Reader.Append(Bytes); });
	Stream->OnClosed().BindLambda([&](EGrpcStatus S, const FGrpcMetadata&) { Status = S; bClosed = true; });

	const FHealthCheckRequest Request;
	TArray<uint8> Payload, Framed;
	Request.SerializeToArray(Payload);
	EncodeFrame(MakeArrayView(Payload.GetData(), Payload.Num()), false, Framed);
	Stream->SendMessage(Framed);
	Stream->SendWritesDone();

	REQUIRE(PumpRealtime([&]() { return bClosed; }, LiveCallTimeoutSeconds + 5.0));
	INFO("grpc status: " << int(Status));
	REQUIRE(Status == EGrpcStatus::Ok);

	FGrpcFrame Frame;
	REQUIRE(Reader.NextFrame(Frame));
	FHealthCheckResponse Response;
	REQUIRE(Response.ParseFromArray(Frame.Payload));
	CHECK(Response.Status == grpc::health::v1::EHealthCheckResponse_ServingStatus::Serving);

	CHECK(bHeaders);
	for (const TPair<FString, FString>& Entry : Headers.Entries)
	{
		UE_LOGF(LogTemp, Display, "Response initial metadata: %ls: %ls", *Entry.Key, *Entry.Value);
	}

	// The TLS handshake ran the transport's verify callback (engine certificate manager) for the leaf.
	REQUIRE(ByteTransports.Num() >= 1);
	CHECK(ByteTransports[0]->GetVerifyCallbackCountForTest() >= 1);
}

TEST_CASE("GrpcCoreNghttp2Live::Health check from a background thread with transport-thread completion", "[.][Live][GrpcCoreNghttp2Live]")
{
	if (!UE::Grpc::Nghttp2::ShouldUseTransportThread(EGrpcThreadPolicy::TransportThread))
	{
		SKIP("TransportThread mode is disabled in this process");
	}
	const FString Target = ReadTarget(TEXT("GrpcLiveHealthTarget="), TEXT("GRPCCORE_LIVE_HEALTH_TARGET"));
	if (Target.IsEmpty())
	{
		SKIP("No live target: set GRPCCORE_LIVE_HEALTH_TARGET or pass -GrpcLiveHealthTarget=host:443");
	}
	INFO("target: " << TCHAR_TO_UTF8(*Target));
	REQUIRE(WaitForDns(Target, 30.0));
	TSharedRef<FGrpcChannel> Channel = MakeLiveChannel(Target, EGrpcThreadPolicy::TransportThread);
	REQUIRE(Channel->GetTransport()->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread);

	// The transport thread's id (the channel's transport holds the running thread, so Acquire returns it).
	uint32 TransportThreadId = 0;
	{
		TSharedPtr<UE::Grpc::Nghttp2::FGrpcTransportThread> Thread = UE::Grpc::Nghttp2::FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		TransportThreadId = Thread->GetThreadId();
	}

	// The completion state is shared: the call's continuation may still run on the transport thread after a failed
	// REQUIRE unwinds this scope, so it must not point at locals. The worker (awaited below, joined on a failed REQUIRE
	// too) captures the channel by reference.
	struct FState
	{
		std::atomic<bool> bDone{false};
		std::atomic<int32> Status{-1};
		std::atomic<bool> bServing{false};
		std::atomic<uint32> CompletedOnThreadId{0};
		std::atomic<uint32> WorkerThreadId{0};
	};
	TSharedRef<FState> State = MakeShared<FState>();
	TFuture<void> Worker;
	UE::Grpc::TestThreads::FJoinTestThreadsOnExit JoinWorker(Worker);
	Worker = UE::Grpc::TestThreads::RunOnTestThread([&Channel, State]()
	{
		State->WorkerThreadId = FPlatformTLS::GetCurrentThreadId();
		FGrpcCallOptions Options = LiveOptions();
		Options.CompletionThread = EGrpcCompletionThread::TransportThread;
		FHealthStub Stub(Channel);
		Stub.Check(FHealthCheckRequest(), Options).Next(
			[State](const FGrpcResult<FHealthCheckResponse>& Result)
			{
				State->Status = (int32)Result.GetStatus();
				State->bServing = Result.IsOk() && Result.GetResponse().Status == grpc::health::v1::EHealthCheckResponse_ServingStatus::Serving;
				State->CompletedOnThreadId = FPlatformTLS::GetCurrentThreadId();
				State->bDone = true;
			});
	});
	REQUIRE(Worker.WaitFor(FTimespan::FromSeconds(10.0)));

	// No game-thread tick: the call (TLS connect, request, deadline timer, completion) runs on the transport thread.
	const double End = FPlatformTime::Seconds() + LiveCallTimeoutSeconds + 5.0;
	while (!State->bDone.load() && FPlatformTime::Seconds() < End)
	{
		FPlatformProcess::Sleep(0.005f);
	}
	REQUIRE(State->bDone.load());
	INFO("grpc status: " << State->Status.load());
	CHECK(State->Status.load() == (int32)EGrpcStatus::Ok);
	CHECK(State->bServing.load());
	CHECK(State->CompletedOnThreadId.load() == TransportThreadId);
	CHECK(State->CompletedOnThreadId.load() != State->WorkerThreadId.load());
	CHECK(State->CompletedOnThreadId.load() != FPlatformTLS::GetCurrentThreadId()); // not the game (test) thread
	UE_LOGF(LogTemp, Display, "Background health check: status %d on the transport thread (id %u)", State->Status.load(), State->CompletedOnThreadId.load());
}

TEST_CASE("GrpcCoreNghttp2Live::Gateway routes gRPC (transport smoke)", "[.][Live][GrpcCoreNghttp2Live]")
{
	const FString Target = ReadTarget(TEXT("GrpcLiveGatewayTarget="), TEXT("GRPCCORE_LIVE_GATEWAY_TARGET"));
	if (Target.IsEmpty())
	{
		SKIP("No live target: set GRPCCORE_LIVE_GATEWAY_TARGET or pass -GrpcLiveGatewayTarget=host:443");
	}
	INFO("target: " << TCHAR_TO_UTF8(*Target));
	REQUIRE(WaitForDns(Target, 30.0));
	FHealthStub Stub(MakeLiveChannel(Target));
	TFuture<FGrpcResult<FHealthCheckResponse>> Future = Stub.Check(FHealthCheckRequest(), LiveOptions());
	REQUIRE(PumpRealtime([&Future]() { return Future.IsReady(); }, LiveCallTimeoutSeconds + 5.0));
	const FGrpcResult<FHealthCheckResponse> Result = Future.Get();
	REQUIRE(Result.IsError());
	INFO("error: " << TCHAR_TO_UTF8(*Result.GetError().ToString()));
	// UNIMPLEMENTED proves the call reached the gateway over TLS/h2 and came back with gRPC trailers.
	CHECK(Result.GetError().Status == EGrpcStatus::Unimplemented);
}
