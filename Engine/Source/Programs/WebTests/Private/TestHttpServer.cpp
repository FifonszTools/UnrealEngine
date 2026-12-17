// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if UE_HTTP_SUPPORT_LOCAL_SERVER

#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "HttpConstants.h"
#include "HttpConnection.h"
#include "HttpRouter.h"
#include "HttpServerConfig.h"
#include "HttpPath.h"
#include "HttpRouteHandle.h"
#include "IHttpRouter.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "HttpServerModule.h"
#include "HttpServerConstantsPrivate.h"
#include "HttpServerFieldSyntax.h"
#include "HttpConnectionResponseWriteContext.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/JsonSerializerMacros.h"
#include "Templates/Function.h"
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#include "WebTestFixtures.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "BSDSockets/SocketSubsystemBSDPrivate.h"
#include "IPAddress.h"
#include "catch2/generators/catch_generators.hpp"

#if PLATFORM_LINUX
#include <errno.h>
#include <signal.h>
#endif

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <sdkddkver.h>
#pragma push_macro("NTDDI_VERSION")
#if !defined(NTDDI_VERSION) || (NTDDI_VERSION < NTDDI_WIN10_RS2)
#undef NTDDI_VERSION
#define NTDDI_VERSION NTDDI_WIN10_RS2
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#undef NTDDI_VERSION
#pragma pop_macro("NTDDI_VERSION")
#if !defined(SIO_TCP_INFO)
#define SIO_TCP_INFO _WSAIORW(IOC_VENDOR, 39)
struct TCP_INFO_v0
{
	uint32 State;
	uint32 Mss;
	uint64 ConnectionTimeMs;
	uint8 TimestampsEnabled;
	uint32 RttUs;
	uint32 MinRttUs;
	uint32 BytesInFlight;
	uint32 Cwnd;
	uint32 SndWnd;
	uint32 RcvWnd;
	uint32 RcvBuf;
	uint64 BytesOut;
	uint64 BytesIn;
	uint32 BytesReordered;
	uint32 BytesRetrans;
	uint32 FastRetrans;
	uint32 DupAcksIn;
	uint32 TimeoutEpisodes;
	uint8 SynRetrans;
};
#endif
#include "Windows/HideWindowsPlatformTypes.h"
#else
#include <cerrno>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/**
 *  HTTP Local Server Tests
 *  -----------------------------------------------------------------------
 *
 *  Integration tests for FHttpServerModule functionality.
 *  Tests local HTTP server hosting, streaming responses, and SSE patterns.
 *
 *  -----------------------------------------------------------------------
 */


class FLocalHttpServerFixture : public FWaitUntilCompleteHttpFixture
{
public:
	FLocalHttpServerFixture()
	{
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });
		HttpServerModule = new FHttpServerModule();
		HttpServerModule->StartupModule();
		HttpRouter = HttpServerModule->GetHttpRouter(LocalHttpServerPort);
		CHECK(HttpRouter.IsValid());
	}

	void StartServerWithHandler(const FHttpPath& HttpPath, EHttpServerRequestVerbs Verb, FHttpRequestHandler RequestHandler)
	{
		CHECK(HttpRouteHandle == nullptr);
		HttpRouteHandle = HttpRouter->BindRoute(HttpPath, Verb, RequestHandler);
		HttpServerModule->StartAllListeners();
	}

	void StartServerWithHandler(const FHttpPath& HttpPath, EHttpServerRequestVerbs Verb, FHttpRequestHandler RequestHandler, const FHttpRouteOptions& Options)
	{
		CHECK(HttpRouteHandle == nullptr);
		HttpRouteHandle = HttpRouter->BindRoute(HttpPath, Verb, RequestHandler, Options);
		HttpServerModule->StartAllListeners();
	}

	FSocket* ConnectTestClient();

	/** Ticks the server and the client until no request is in flight. Returns false if TimeoutSeconds passes first. */
	bool TickUntilAllHttpRequestsComplete(double TimeoutSeconds = TNumericLimits<double>::Max())
	{
		const double StartSeconds = FPlatformTime::Seconds();
		while (HasOngoingRequest())
		{
			if (FPlatformTime::Seconds() - StartSeconds > TimeoutSeconds)
			{
				return false;
			}
			HttpServerModule->Tick(TickFrequency);
			HttpModule->GetHttpManager().Tick(TickFrequency);
			FPlatformProcess::Sleep(TickFrequency);
		}
		return true;
	}

	~FLocalHttpServerFixture()
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		for (FSocket* ClientSocket : ClientSockets)
		{
			SocketSubsystem->DestroySocket(ClientSocket);
		}

		TickUntilAllHttpRequestsComplete();

		HttpRouter->UnbindRoute(HttpRouteHandle);
		HttpRouter.Reset();

		HttpServerModule->ShutdownModule();
		delete HttpServerModule;
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });
	}

	FScopedCVar<bool> ReuseAddressAndPort{ TEXT("HTTPServer.DefaultReuseAddressAndPortEnabled"), true };
	TSharedPtr<IHttpRouter> HttpRouter;
	FHttpRouteHandle HttpRouteHandle;
	FHttpServerModule* HttpServerModule = nullptr;
	uint32 LocalHttpServerPort = 9000;
	TArray<FSocket*> ClientSockets;
};

namespace SseTestHelpers
{
	static FSocket* ConnectClient(ISocketSubsystem* SocketSubsystem, uint32 Port)
	{
		FSocket* ClientSocket = SocketSubsystem->CreateSocket(NAME_Stream, TEXT("SSETestClient"), false);
		if (!ClientSocket)
		{
			return nullptr;
		}

		TSharedRef<FInternetAddr> Addr = SocketSubsystem->CreateInternetAddr();
		Addr->SetIp(0x7F000001); // 127.0.0.1
		Addr->SetPort(Port);
		if (!ClientSocket->Connect(*Addr) || !ClientSocket->SetNonBlocking(true))
		{
			SocketSubsystem->DestroySocket(ClientSocket);
			return nullptr;
		}
		return ClientSocket;
	}

	static void SendRequest(FSocket* Socket, const FString& Request)
	{
		FTCHARToUTF8 Utf8(*Request);
		const uint8* Data = reinterpret_cast<const uint8*>(Utf8.Get());
		const double DeadlineSeconds = FPlatformTime::Seconds() + 5.0;
		int32 TotalBytesSent = 0;
		while (TotalBytesSent < Utf8.Length())
		{
			int32 BytesSent = 0;
			if (!Socket->Send(Data + TotalBytesSent, Utf8.Length() - TotalBytesSent, BytesSent))
			{
				const ESocketErrors Error = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode();
				REQUIRE((Error == SE_EWOULDBLOCK || Error == SE_TRY_AGAIN));
				BytesSent = 0;
			}
			TotalBytesSent += BytesSent;
			if (TotalBytesSent < Utf8.Length())
			{
				REQUIRE(FPlatformTime::Seconds() < DeadlineSeconds);
				Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::FromMilliseconds(10));
			}
		}
	}

	static FString ReadAvailable(FSocket* Socket, float WaitSeconds)
	{
		Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(WaitSeconds));

		TArray<uint8> Buffer;
		uint8 ReadBuf[4096];
		int32 BytesRead = 0;
		while (Socket->Recv(ReadBuf, sizeof(ReadBuf), BytesRead))
		{
			if (BytesRead <= 0)
			{
				break;
			}
			Buffer.Append(ReadBuf, BytesRead);
		}
		FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Buffer.GetData()), Buffer.Num());
		return FString::ConstructFromPtrSize(Converter.Get(), Converter.Length());
	}

	template <typename PredicateType>
	static void TickUntil(FHttpServerModule* Module, float TickFrequency, int32 MaxIterations, PredicateType&& Predicate)
	{
		for (int32 i = 0; i < MaxIterations && !Predicate(); ++i)
		{
			Module->Tick(TickFrequency);
			FPlatformProcess::Sleep(TickFrequency);
		}
	}

	static FString SendRequestAndReadResponse(FHttpServerModule* Module, float TickFrequency, uint32 Port, const FString& RequestText, const TCHAR* ExpectedBody = nullptr)
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		REQUIRE(SocketSubsystem != nullptr);
		FSocket* ClientSocket = ConnectClient(SocketSubsystem, Port);
		REQUIRE(ClientSocket != nullptr);
		ON_SCOPE_EXIT{ SocketSubsystem->DestroySocket(ClientSocket); };
		SendRequest(ClientSocket, RequestText);
		FString Output;
		TickUntil(Module, TickFrequency, 180, [&]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.Contains(TEXT("\r\n\r\n")) && (ExpectedBody == nullptr || Output.Contains(ExpectedBody));
		});
		return Output;
	}

	// Wait for a disconnect, including an abort. Tests requiring orderly EOF use the strict readers below.
	// Tick the connection while waiting so its close can progress.
	static bool WaitForServerClose(FSocket* Socket, FHttpServerModule* Module, float TickFrequency, int32 MaxIterations)
	{
		uint8 Probe[64];
		for (int32 i = 0; i < MaxIterations; ++i)
		{
			Module->Tick(TickFrequency);
			Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(TickFrequency));
			int32 BytesRead = 0;
			const bool bRecvOk = Socket->Recv(Probe, sizeof(Probe), BytesRead);
			if (!bRecvOk)
			{
				return true;
			}
			if (BytesRead == 0)
			{
				// A zero-byte read can mean either a graceful close or a non-blocking
				// "no data right now"; fall back to the connection-state check to disambiguate.
				if (Socket->GetConnectionState() != SCS_Connected)
				{
					return true;
				}
			}
			FPlatformProcess::Sleep(TickFrequency);
		}
		return false;
	}
}

FSocket* FLocalHttpServerFixture::ConnectTestClient()
{
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = SseTestHelpers::ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ClientSockets.Add(ClientSocket);
	return ClientSocket;
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server preserves request header field lines", HTTP_TAG)
{
	using namespace SseTestHelpers;
	TMap<FString, TArray<FString>> CapturedHeaders;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/headers")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		CapturedHeaders = Request.Headers;
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /headers HTTP/1.1\r\nHost: localhost\r\nX-Empty:\r\nX-Whitespace: \t \r\nX-Empty-First:\r\nX-Empty-First: value\r\nX-Empty-Last: value\r\nX-Empty-Last:\r\nX-Repeated: first\r\nX-Repeated: second,third\r\nX-Commas: , ,\r\nConnection: keep-alive, close\r\nDate: Sat, 04 May 1996\r\nX-Uri: \"http://example.com/a,b\"\r\nX-Token!#$%&'*+-.^_`|~: token\r\nX-Mixed-Case: MiXeD, CaSe\r\n\r\n"), TEXT("ok"));
	REQUIRE(Output.StartsWith(TEXT("HTTP/1.1 200")));
	REQUIRE(HandledRequests == 1);
	const TMap<FString, TArray<FString>> ExpectedHeaders = {
		{TEXT("host"), {TEXT("localhost")}},
		{TEXT("x-empty"), {TEXT("")}},
		{TEXT("x-whitespace"), {TEXT("")}},
		{TEXT("x-empty-first"), {TEXT(""), TEXT("value")}},
		{TEXT("x-empty-last"), {TEXT("value"), TEXT("")}},
		{TEXT("x-repeated"), {TEXT("first"), TEXT("second,third")}},
		{TEXT("x-commas"), {TEXT(", ,")}},
		{TEXT("connection"), {TEXT("keep-alive, close")}},
		{TEXT("date"), {TEXT("Sat, 04 May 1996")}},
		{TEXT("x-uri"), {TEXT("\"http://example.com/a,b\"")}},
		{TEXT("x-token!#$%&'*+-.^_`|~"), {TEXT("token")}},
		{TEXT("x-mixed-case"), {TEXT("MiXeD, CaSe")}},
	};
	for (const TPair<FString, TArray<FString>>& ExpectedHeader : ExpectedHeaders)
	{
		INFO(TCHAR_TO_UTF8(*ExpectedHeader.Key));
		const TArray<FString>* Values = CapturedHeaders.Find(ExpectedHeader.Key);
		REQUIRE(Values != nullptr);
		CHECK(*Values == ExpectedHeader.Value);
	}
	for (const TPair<FString, TArray<FString>>& Header : CapturedHeaders)
	{
		CHECK(Header.Key.Equals(Header.Key.ToLower(), ESearchCase::CaseSensitive));
	}
	CHECK(!CapturedHeaders.Contains(TEXT("x-absent")));
	CHECK(CapturedHeaders.Num() == ExpectedHeaders.Num());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server validates request Content-Length", HTTP_TAG)
{
	using namespace SseTestHelpers;
	TArray<uint8> CapturedBody;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/length")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		CapturedBody = Request.Body;
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	const TCHAR* InvalidRequests[] = {
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length:\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: \t \r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\nContent-Length: 7\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5, 7\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: ,\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5abc\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\u0665\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\u00a0\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: -5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: +5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2147483648\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 9999999999999999999999999\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length : 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length\t: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length\v: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length\f: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\n Content-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\nX-No-Colon\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nX-Foo: a\rContent-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nX-Foo: a\nContent-Length: 5\r\n\r\n"),
		TEXT("GET /length HTTP/1.1\r\nHost: localhost\r\nContent-Length:\r\n\r\n"),
		TEXT("GET /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: , ,\r\n\r\n"),
	};
	for (const TCHAR* RequestText : InvalidRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText);
		CHECK(Output.Contains(TEXT(" 400 \r\n")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}
	struct FValidRequest
	{
		const TCHAR* RequestText;
		int32 BodyBytes;
	};
	const FValidRequest ValidRequests[] = {
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"), 0},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5, 5\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5, ,5,\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5, 005\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length:\r\nContent-Length: 005\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\nhello"), 5},
		{TEXT("GET /length HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"), 0},
	};
	for (const FValidRequest& ValidRequest : ValidRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(ValidRequest.RequestText).ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, ValidRequest.RequestText, TEXT("ok"));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
		REQUIRE(HandledRequests == PreviousHandledRequests + 1);
		REQUIRE(CapturedBody.Num() == ValidRequest.BodyBytes);
		if (ValidRequest.BodyBytes > 0)
		{
			CHECK(FMemory::Memcmp(CapturedBody.GetData(), "hello", 5) == 0);
		}
	}
	{
		CHECK(SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("POST /length HTTP/1.1\r\nHost: localhost\r\n\r\n")).StartsWith(TEXT("HTTP/1.1 411")));
	}
	CHECK(SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /length HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("ok")).StartsWith(TEXT("HTTP/1.1 200")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects conflicting request framing and closes the connection", HTTP_TAG)
{
	using namespace SseTestHelpers;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/framing")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));

	for (const TCHAR* Version : {TEXT("HTTP/1.0"), TEXT("HTTP/1.1")})
	{
		INFO(TCHAR_TO_UTF8(Version));
		FSocket* Client = ConnectTestClient();
		SendRequest(Client, FString::Printf(TEXT("POST /framing %s\r\nHost: localhost\r\nConnection: keep-alive\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n"), Version));

		FString Response;
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Response += ReadAvailable(Client, 0.01f);
			return Response.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request_header"));
		});
		CHECK(Response.StartsWith(FString::Printf(TEXT("%s 400 \r\n"), Version)));
		CHECK(Response.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request_header")));
		CHECK(HandledRequests == 0);

		bool bClosed = false;
		TickUntil(HttpServerModule, TickFrequency, 60, [&]() {
			if (Client->Wait(ESocketWaitConditions::WaitForRead, FTimespan::Zero()))
			{
				uint8 Byte;
				int32 BytesRead = 0;
				bClosed = !Client->Recv(&Byte, sizeof(Byte), BytesRead) && BytesRead == 0;
			}
			return bClosed;
		});
		CHECK(bClosed);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects malformed request header fields", HTTP_TAG)
{
	using namespace SseTestHelpers;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/malformed")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	const TCHAR* InvalidRequests[] = {
		TEXT("GET /malformed HTTP/1.1\r\nHost : localhost\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\r\nHost\t: localhost\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\r\n Host: localhost\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\r\nHost\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\r\nHost: localhost\rX-Injected: value\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\r\nHost: localhost\nX-Injected: value\r\n\r\n"),
		TEXT("GET /malformed HTTP/1.1\nHost: localhost\n\n"),
		TEXT("GET /malformed HTTP/1.1\r\nX-Control\v: value\r\n\r\n"),
	};
	for (const TCHAR* RequestText : InvalidRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText);
		CHECK(Output.Contains(TEXT(" 400 \r\n")));
		CHECK(HandledRequests == 0);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server follows Connection options across HTTP versions", HTTP_TAG)
{
	using namespace SseTestHelpers;

	struct FConnectionTest
	{
		const TCHAR* RequestText;
		bool bExpectedKeepAlive;
	};
	const FConnectionTest ConnectionTests[] = {
		{TEXT("GET /connection_options HTTP/1.1\r\nHost: localhost\r\n\r\n"), true},
		{TEXT("GET /connection_options HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), false},
		{TEXT("GET /connection_options HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive, close\r\n\r\n"), false},
		{TEXT("GET /connection_options HTTP/1.0\r\nHost: localhost\r\n\r\n"), false},
		{TEXT("GET /connection_options HTTP/1.0\r\nHost: localhost\r\nConnection: Keep-Alive\r\n\r\n"), true},
		{TEXT("GET /connection_options HTTP/1.0\r\nHost: localhost\r\nConnection: , keep-alive,\r\n\r\n"), true},
		{TEXT("GET /connection_options HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\nConnection: CLOSE\r\n\r\n"), false},
	};

	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/connection_options")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d"), ++HandledRequests), TEXT("text/plain")));
		return true;
	}));

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	for (const FConnectionTest& ConnectionTest : ConnectionTests)
	{
		INFO(TCHAR_TO_UTF8(*FString(ConnectionTest.RequestText).ReplaceCharWithEscapedChar()));
		HandledRequests = 0;
		FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
		REQUIRE(ClientSocket != nullptr);
		ON_SCOPE_EXIT{ SocketSubsystem->DestroySocket(ClientSocket); };

		SendRequest(ClientSocket, ConnectionTest.RequestText);
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.Contains(TEXT("\r\n\r\nresponse-1"));
		});
		REQUIRE(Output.Contains(TEXT("\r\n\r\nresponse-1")));
		CHECK(HandledRequests == 1);
		CHECK(Output.Contains(TEXT("content-length: 10")));
		CHECK(Output.Contains(TEXT("keep-alive: timeout")) == ConnectionTest.bExpectedKeepAlive);
		CHECK(Output.Contains(TEXT("\r\nconnection: keep-alive\r\n")) == ConnectionTest.bExpectedKeepAlive);

		if (ConnectionTest.bExpectedKeepAlive)
		{
			SendRequest(ClientSocket, TEXT("GET /connection_options HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
			FString FollowupOutput;
			TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
				FollowupOutput += ReadAvailable(ClientSocket, 0.01f);
				return FollowupOutput.Contains(TEXT("\r\n\r\nresponse-2"));
			});
			CHECK(FollowupOutput.StartsWith(TEXT("HTTP/1.1 200")));
			CHECK(FollowupOutput.Contains(TEXT("\r\n\r\nresponse-2")));
			CHECK(HandledRequests == 2);
		}
		CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60));
	}
}

namespace HttpConformanceTestHelpers
{
	// Reads until the server closes the connection, keeping every byte so a test can check what follows the response head.
	static bool ReadUntilServerClose(FSocket* Socket, FHttpServerModule* Module, float TickFrequency, int32 MaxIterations, FString& OutReceived)
	{
		TArray<uint8> Received;
		bool bClosed = false;
		for (int32 Iteration = 0; Iteration < MaxIterations && !bClosed; ++Iteration)
		{
			Module->Tick(TickFrequency);
			if (Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(TickFrequency)))
			{
				uint8 Buffer[4096];
				int32 BytesRead = 0;
#if PLATFORM_WINDOWS
				WSASetLastError(0);
#else
				errno = 0;
#endif
				if (!Socket->Recv(Buffer, sizeof(Buffer), BytesRead))
				{
					const ESocketErrors Error = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode();
					bClosed = Error == SE_NO_ERROR;
					if (!bClosed && Error != SE_EINTR && Error != SE_EWOULDBLOCK && Error != SE_TRY_AGAIN)
					{
						break;
					}
				}
				else if (BytesRead > 0)
				{
					Received.Append(Buffer, BytesRead);
				}
			}
		}
		const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Received.GetData()), Received.Num());
		OutReceived = FString::ConstructFromPtrSize(Text.Get(), Text.Length());
		return bClosed;
	}

	static int32 CountFieldLines(const FString& Output, const TCHAR* FieldName)
	{
		const int32 HeadEnd = Output.Find(TEXT("\r\n\r\n"), ESearchCase::CaseSensitive);
		const FString Head = HeadEnd == INDEX_NONE ? Output : Output.Left(HeadEnd + 2);
		const FString Needle = FString::Printf(TEXT("\r\n%s:"), FieldName);
		int32 Count = 0;
		for (int32 Index = Head.Find(Needle, ESearchCase::IgnoreCase); Index != INDEX_NONE; Index = Head.Find(Needle, ESearchCase::IgnoreCase, ESearchDir::FromStart, Index + Needle.Len()))
		{
			++Count;
		}
		return Count;
	}

	static FString GetFieldValue(const FString& Output, const TCHAR* FieldName)
	{
		const FString Needle = FString::Printf(TEXT("\r\n%s:"), FieldName);
		const int32 Start = Output.Find(Needle, ESearchCase::IgnoreCase);
		if (Start == INDEX_NONE)
		{
			return FString();
		}
		const int32 ValueStart = Start + Needle.Len();
		const int32 ValueEnd = Output.Find(TEXT("\r\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, ValueStart);
		return Output.Mid(ValueStart, ValueEnd == INDEX_NONE ? MAX_int32 : ValueEnd - ValueStart).TrimStartAndEnd();
	}
}

// RFC 9112 section 9.6: a server that sends the close connection option must close the connection after that response.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server closes the connection after a handler response sends Connection close", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const bool bHandlerClose = GENERATE(false, true);
	CAPTURE(bHandlerClose);

	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/handler_close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString::Printf(TEXT("response-%d"), ++HandledRequests), TEXT("text/plain"));
		if (bHandlerClose)
		{
			Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));

	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("GET /handler_close HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\nresponse-1"));
	});
	REQUIRE(Output.Contains(TEXT("\r\n\r\nresponse-1")));
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200 \r\n"), ESearchCase::CaseSensitive));
	CHECK(HandledRequests == 1);
	CHECK(Output.Contains(TEXT("\r\nConnection: close\r\n")) == bHandlerClose);
	CHECK(Output.Contains(TEXT("\r\nkeep-alive:")) == !bHandlerClose);

	// A simple follow-up request on the same connection. The persistent control serves it; the handler close does not.
	SendRequest(ClientSocket, TEXT("GET /handler_close HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	if (bHandlerClose)
	{
		FString AfterClose;
		CHECK(HttpConformanceTestHelpers::ReadUntilServerClose(ClientSocket, HttpServerModule, TickFrequency, 120, AfterClose));
		CHECK(AfterClose.IsEmpty());
		CHECK(HandledRequests == 1);
	}
	else
	{
		FString FollowupOutput;
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			FollowupOutput += ReadAvailable(ClientSocket, 0.01f);
			return FollowupOutput.Contains(TEXT("\r\n\r\nresponse-2"));
		});
		CHECK(FollowupOutput.StartsWith(TEXT("HTTP/1.1 200 \r\n"), ESearchCase::CaseSensitive));
		CHECK(FollowupOutput.Contains(TEXT("\r\n\r\nresponse-2")));
		CHECK(HandledRequests == 2);
		CHECK_FALSE(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 30));
	}
}

// An interim response does not end the exchange, and a stream opener that sends Connection: close keeps its continuations until the terminator.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server closes a handler-closed stream after its terminator and not after an interim response", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const bool bCloseInInterim = GENERATE(false, true);
	CAPTURE(bCloseInInterim);
	FHttpResultCallback Callback;
	StartServerWithHandler(FHttpPath(TEXT("/handler_close_stream")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Interim = MakeUnique<FHttpServerResponse>();
		Interim->Code = static_cast<EHttpServerResponseCodes>(103);
		Interim->Headers.Add(TEXT("Link"), { TEXT("</style.css>; rel=preload") });
		if (bCloseInInterim)
		{
			Interim->Headers.Add(TEXT("Connection"), { TEXT("ClOsE, x-control") });
		}
		OnComplete(MoveTemp(Interim));
		return true;
	}));

	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("GET /handler_close_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString InterimOutput;
	TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
		InterimOutput += ReadAvailable(ClientSocket, 0.01f);
		return static_cast<bool>(Callback) && InterimOutput.EndsWith(TEXT("\r\n\r\n"));
	});
	REQUIRE(static_cast<bool>(Callback));
	CHECK(InterimOutput.StartsWith(TEXT("HTTP/1.1 103 \r\n"), ESearchCase::CaseSensitive));
	CHECK_FALSE(InterimOutput.Contains(TEXT("\r\nConnection: close\r\n")));
	CHECK(InterimOutput.Contains(TEXT("\r\nConnection: x-control\r\n")) == bCloseInInterim);
	CHECK(InterimOutput.Contains(TEXT("\r\nkeep-alive:")) != bCloseInInterim);
	CHECK_FALSE(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 10));

	TUniquePtr<FHttpServerResponse> Opener = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
	Opener->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
	if (!bCloseInInterim)
	{
		Opener->Headers.Add(TEXT("Connection"), { TEXT("close, keep-alive") });
	}
	Opener->Headers.Add(TEXT("Keep-Alive"), { TEXT("timeout=5") });
	Callback(MoveTemp(Opener));
	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.EndsWith(TEXT("\r\n\r\n"));
	});
	REQUIRE(OpenOutput.StartsWith(TEXT("HTTP/1.1 200 \r\n"), ESearchCase::CaseSensitive));
	CHECK(OpenOutput.Contains(TEXT("\r\nConnection: close\r\n")));
	CHECK(!OpenOutput.Contains(TEXT("\r\nkeep-alive:")));

	TUniquePtr<FHttpServerResponse> Middle = MakeUnique<FHttpServerResponse>();
	Middle->Code = EHttpServerResponseCodes::Ok;
	Middle->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite | EHttpServerResponseFlags::HasAdditionalWrites;
	Middle->Body.Append(reinterpret_cast<const uint8*>("data: one\n\n"), 11);
	Callback(MoveTemp(Middle));
	FString MiddleOutput;
	TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
		MiddleOutput += ReadAvailable(ClientSocket, 0.01f);
		return MiddleOutput.Contains(TEXT("data: one\n\n\r\n"));
	});
	CHECK(MiddleOutput.Contains(TEXT("data: one\n\n\r\n")));
	CHECK_FALSE(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 10));

	TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
	Final->Code = EHttpServerResponseCodes::Ok;
	Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
	Final->Body.Append(reinterpret_cast<const uint8*>("data: bye\n\n"), 11);
	Callback(MoveTemp(Final));
	FString FinalOutput;
	const bool bClosed = HttpConformanceTestHelpers::ReadUntilServerClose(ClientSocket, HttpServerModule, TickFrequency, 180, FinalOutput);
	CHECK(FinalOutput.Contains(TEXT("data: bye\n\n\r\n")));
	CHECK(FinalOutput.EndsWith(TEXT("\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	CHECK(bClosed);
}

// RFC 9110 section 9.3.2: a HEAD response has no content, including an error response to a recognized HEAD request.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server sends no content in a request-read error response to HEAD", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const FString Method = GENERATE(FString(TEXT("HEAD")), FString(TEXT("GET")));
	CAPTURE(Method);
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/head_read_error")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));

	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, FString::Printf(TEXT("%s /head_read_error HTTP/1.1\r\nHost: localhost\r\nContent-Length: invalid\r\n\r\n"), *Method));
	FString Output;
	const bool bClosed = HttpConformanceTestHelpers::ReadUntilServerClose(ClientSocket, HttpServerModule, TickFrequency, 180, Output);
	CHECK(bClosed);
	CHECK(HandledRequests == 0);
	REQUIRE(Output.StartsWith(TEXT("HTTP/1.1 400 \r\n"), ESearchCase::CaseSensitive));
	const int32 HeadEnd = Output.Find(TEXT("\r\n\r\n"), ESearchCase::CaseSensitive);
	REQUIRE(HeadEnd != INDEX_NONE);
	const FString Content = Output.Mid(HeadEnd + 4);
	if (Method == TEXT("HEAD"))
	{
		CHECK(Content.IsEmpty());
	}
	else
	{
		// The GET control shows that the same rejection otherwise carries content.
		CHECK(!Content.IsEmpty());
	}
}

// RFC 9112 sections 2.3 and 4: an error response uses a valid HTTP-version, and the parser accepts no internal version label.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server error responses use a valid HTTP version", HTTP_TAG)
{
	using namespace SseTestHelpers;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/version_error")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	struct FVersionCase
	{
		const TCHAR* RequestText;
		const TCHAR* ExpectedStatusLine;
	};
	const FVersionCase Cases[] = {
		{ TEXT("GET /version_error Unknown\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400 \r\n") },
		{ TEXT("GET /version_error HTTP/2.0\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 505 \r\n") },
		{ TEXT("GET /version_error HTTP/1.10\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400 \r\n") },
		{ TEXT("GET /version_error http/1.2\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400 \r\n") },
		{ TEXT("CUSTOM /version_error HTTP/x.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400 \r\n") },
		{ TEXT("GET /version_error HTTP/1.1\r\nHost : localhost\r\n\r\n"), TEXT("HTTP/1.1 400 \r\n") },
		{ TEXT("GET /version_error HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 200 \r\n") },
		{ TEXT("GET /version_error HTTP/1.2\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 200 \r\n") },
		{ TEXT("GET /version_error HTTP/1.9\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 200 \r\n") },
	};
	for (const FVersionCase& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(*FString(Case.RequestText).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Case.RequestText);
		CHECK(Output.StartsWith(Case.ExpectedStatusLine, ESearchCase::CaseSensitive));
		CHECK(!Output.StartsWith(TEXT("Unknown"), ESearchCase::CaseSensitive));
	}
	CHECK(HandledRequests == 3);
}

// RFC 9110 sections 9.1 and 15.5.6: an unrecognized method gets 501, because 405 requires an Allow field.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server answers an unrecognized method with 501", HTTP_TAG)
{
	using namespace SseTestHelpers;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/unknown_method")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("BREW /unknown_method HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 501 \r\n"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(TEXT(" 405 \r\n")));
	CHECK(HandledRequests == 0);
}

// RFC 9110 section 6.6.1: an origin server with a clock generates Date in 2xx, 3xx, and 4xx responses.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server adds one Date field to final responses", HTTP_TAG)
{
	using namespace SseTestHelpers;
	StartServerWithHandler(FHttpPath(TEXT("/date")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("dated")), TEXT("text/plain"));
		if (Request.QueryParams.Contains(TEXT("own")))
		{
			Response->Headers.Add(TEXT("Date"), { TEXT("Sun, 06 Nov 1994 08:49:37 GMT") });
		}
		else if (Request.QueryParams.Contains(TEXT("wrong-weekday")))
		{
			Response->Headers.Add(TEXT("Date"), { TEXT("Mon, 06 Nov 1994 08:49:37 GMT") });
		}
		else if (Request.QueryParams.Contains(TEXT("empty")))
		{
			Response->Headers.FindOrAdd(TEXT("Date"));
		}
		else if (Request.QueryParams.Contains(TEXT("leap-second")))
		{
			Response->Headers.Add(TEXT("Date"), { TEXT("Sat, 31 Dec 2016 23:59:60 GMT") });
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));

	const FDateTime Before = FDateTime::UtcNow() - FTimespan::FromSeconds(2);
	const FString Default = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /date HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), TEXT("dated"));
	const FDateTime After = FDateTime::UtcNow() + FTimespan::FromSeconds(2);
	CHECK(Default.StartsWith(TEXT("HTTP/1.1 200 \r\n"), ESearchCase::CaseSensitive));
	CHECK(HttpConformanceTestHelpers::CountFieldLines(Default, TEXT("date")) == 1);
	FDateTime Parsed;
	const FString DefaultDate = HttpConformanceTestHelpers::GetFieldValue(Default, TEXT("date"));
	INFO(TCHAR_TO_UTF8(*DefaultDate));
	CHECK(DefaultDate.EndsWith(TEXT(" GMT"), ESearchCase::CaseSensitive));
	CHECK(DefaultDate.Len() == 29);
	REQUIRE(FDateTime::ParseHttpDate(DefaultDate, Parsed));
	CHECK(Parsed >= Before);
	CHECK(Parsed <= After);

	const FString Own = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /date?own=1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), TEXT("dated"));
	CHECK(HttpConformanceTestHelpers::CountFieldLines(Own, TEXT("date")) == 1);
	CHECK(HttpConformanceTestHelpers::GetFieldValue(Own, TEXT("date")) == TEXT("Sun, 06 Nov 1994 08:49:37 GMT"));

	for (const TCHAR* Query : { TEXT("wrong-weekday"), TEXT("empty") })
	{
		const FString Request = FString::Printf(TEXT("GET /date?%s=1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), Query);
		const FDateTime Earliest = FDateTime::UtcNow() - FTimespan::FromSeconds(2);
		const FString Response = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Request, TEXT("dated"));
		const FDateTime Latest = FDateTime::UtcNow() + FTimespan::FromSeconds(2);
		CHECK(Response.StartsWith(TEXT("HTTP/1.1 200 \r\n"), ESearchCase::CaseSensitive));
		CHECK(HttpConformanceTestHelpers::CountFieldLines(Response, TEXT("date")) == 1);
		const FString Date = HttpConformanceTestHelpers::GetFieldValue(Response, TEXT("date"));
		REQUIRE(FDateTime::ParseHttpDate(Date, Parsed));
		CHECK(Date.Equals(Parsed.ToHttpDate(), ESearchCase::CaseSensitive));
		CHECK(Parsed >= Earliest);
		CHECK(Parsed <= Latest);
	}

	const FString LeapSecond = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /date?leap-second=1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), TEXT("dated"));
	CHECK(HttpConformanceTestHelpers::CountFieldLines(LeapSecond, TEXT("date")) == 1);
	CHECK(HttpConformanceTestHelpers::GetFieldValue(LeapSecond, TEXT("date")) == TEXT("Sat, 31 Dec 2016 23:59:60 GMT"));

	const FString NotFound = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /date_missing HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), TEXT("}"));
	CHECK(NotFound.StartsWith(TEXT("HTTP/1.1 404 \r\n"), ESearchCase::CaseSensitive));
	CHECK(HttpConformanceTestHelpers::CountFieldLines(NotFound, TEXT("date")) == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server can serve large file", HTTP_TAG)
{
	const uint32 FileSize = 100 * 1024 * 1024;
	StartServerWithHandler(FHttpPath(TEXT("/large_file")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([FileSize](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TArray<uint8> ResultData;
		ResultData.SetNum(FileSize);
		FMemory::Memset(ResultData.GetData(), 'd', FileSize);
		OnComplete(FHttpServerResponse::Create(MoveTemp(ResultData), TEXT("text/text")));
		return true;
	}));

	TSharedRef<IHttpRequest> HttpRequest = CreateRequest();
	HttpRequest->SetURL(FString::Format(TEXT("http://localhost:{0}/large_file"), {LocalHttpServerPort}));
	HttpRequest->SetVerb(TEXT("GET"));
	HttpRequest->OnProcessRequestComplete().BindLambda([FileSize](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded) {
		CHECK(bSucceeded);
		REQUIRE(HttpResponse != nullptr);
		CHECK(HttpResponse->GetContentLength() == FileSize);
	});
	HttpRequest->ProcessRequest();
}

namespace BodyStreamTestHelpers
{
	// Mixes in bits above 64 KiB too, so every 64 KiB chunk of a body differs and a repeated or reordered chunk is caught.
	static uint8 GetPatternByte(int64 Offset)
	{
		return static_cast<uint8>((Offset * 31) ^ (Offset >> 8) ^ (Offset >> 16) ^ (Offset >> 24));
	}

	// Generates its bytes as they are read, so the test streams a body that nothing holds in memory.
	class FPatternArchive final : public FArchive
	{
	public:
		explicit FPatternArchive(int64 InSize, int64 InFailAtOffset = INDEX_NONE)
			: Size(InSize)
			, FailAtOffset(InFailAtOffset)
		{
			SetIsLoading(true);
		}

		virtual void Serialize(void* Data, int64 Length) override
		{
			LargestRead = FMath::Max(LargestRead, Length);
			if (Position == MoveAtOffset)
			{
				// As if another reader had read a byte from the shared archive.
				++Position;
			}
			if (Position + Length > Size || (FailAtOffset != INDEX_NONE && Position + Length > FailAtOffset))
			{
				SetError();
				return;
			}

			uint8* Bytes = static_cast<uint8*>(Data);
			for (int64 Index = 0; Index < Length; ++Index)
			{
				Bytes[Index] = GetPatternByte(Position + Index);
			}
			Position += Length;
		}

		virtual void Seek(int64 InPosition) override
		{
			Position = InPosition;
		}

		virtual int64 Tell() override
		{
			return Position;
		}

		virtual int64 TotalSize() override
		{
			return Size;
		}

		int64 Size = 0;
		int64 FailAtOffset = INDEX_NONE;
		int64 MoveAtOffset = INDEX_NONE;
		int64 Position = 0;
		int64 LargestRead = 0;
	};

	// Appends the bytes the socket has received. Returns false once the server has closed the connection.
	static bool ReadAvailableBytes(FSocket* Socket, TArray<uint8>& OutBytes)
	{
		uint8 ReadBuffer[16 * 1024];
		int32 BytesRead = 0;
		while (Socket->Recv(ReadBuffer, sizeof(ReadBuffer), BytesRead))
		{
			if (BytesRead <= 0)
			{
				return true;
			}
			OutBytes.Append(ReadBuffer, BytesRead);
		}
		return false;
	}

	// Returns the offset of the body in a received response, or INDEX_NONE if its headers are incomplete.
	static int32 FindBodyStart(const TArray<uint8>& Bytes)
	{
		constexpr uint8 HeaderTerminator[] = { '\r', '\n', '\r', '\n' };
		constexpr int32 HeaderTerminatorLength = static_cast<int32>(UE_ARRAY_COUNT(HeaderTerminator));
		for (int32 Index = 0; Index + HeaderTerminatorLength <= Bytes.Num(); ++Index)
		{
			if (FMemory::Memcmp(Bytes.GetData() + Index, HeaderTerminator, HeaderTerminatorLength) == 0)
			{
				return Index + HeaderTerminatorLength;
			}
		}
		return INDEX_NONE;
	}

	static FString GetHeaders(const TArray<uint8>& Bytes, int32 BodyStart)
	{
		FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), BodyStart);
		return FString::ConstructFromPtrSize(Converter.Get(), Converter.Length());
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server streams a response body from an archive", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;

	// Larger than the socket buffers, so the body takes many writes.
	static constexpr int64 ArchiveSize = 8 * 1024 * 1024 + 123;
	static constexpr int64 StartOffset = 100;
	static constexpr int64 ExpectedBodySize = ArchiveSize - StartOffset;

	TSharedPtr<FPatternArchive> Archive;
	StartServerWithHandler(FHttpPath(TEXT("/archive")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&Archive](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Archive = MakeShared<FPatternArchive>(ArchiveSize);
		Archive->Seek(StartOffset);
		OnComplete(FHttpServerResponse::Create(Archive.ToSharedRef(), TEXT("application/octet-stream")));
		return true;
	}));

	bool bRequestCompleted = false;
	TSharedRef<IHttpRequest> HttpRequest = CreateRequest();
	HttpRequest->SetURL(FString::Format(TEXT("http://localhost:{0}/archive"), { LocalHttpServerPort }));
	HttpRequest->SetVerb(TEXT("GET"));
	HttpRequest->OnProcessRequestComplete().BindLambda([&bRequestCompleted](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded) {
		bRequestCompleted = true;
		CHECK(bSucceeded);
		// CHECK and return rather than REQUIRE: an exception thrown here would skip the HTTP manager's
		// completion broadcast, and the fixture would wait for the request forever.
		CHECK(HttpResponse != nullptr);
		if (!HttpResponse)
		{
			return;
		}
		CHECK(HttpResponse->GetResponseCode() == EHttpResponseCodes::Ok);
		CHECK(HttpResponse->GetHeader(TEXT("Transfer-Encoding")).IsEmpty());
		CHECK(HttpResponse->GetContentLength() == ExpectedBodySize);

		const TArray<uint8>& Content = HttpResponse->GetContent();
		CHECK(Content.Num() == ExpectedBodySize);
		if (Content.Num() != ExpectedBodySize)
		{
			return;
		}
		int64 FirstMismatch = INDEX_NONE;
		for (int64 Index = 0; Index < Content.Num(); ++Index)
		{
			if (Content[Index] != GetPatternByte(StartOffset + Index))
			{
				FirstMismatch = Index;
				break;
			}
		}
		CHECK(FirstMismatch == INDEX_NONE);
	});
	HttpRequest->ProcessRequest();
	const bool bAllRequestsCompleted = TickUntilAllHttpRequestsComplete(60.0);
	if (!bAllRequestsCompleted)
	{
		// The cancel completes during fixture teardown, after this test's locals are gone.
		HttpRequest->OnProcessRequestComplete().Unbind();
		HttpRequest->CancelRequest();
	}
	REQUIRE(bAllRequestsCompleted);

	REQUIRE(bRequestCompleted);
	REQUIRE(Archive.IsValid());
	CHECK(Archive->Tell() == ArchiveSize);
	CHECK(Archive->LargestRead <= 64 * 1024);
	// The server releases the archive once the body is written, so a file it reads from is closed.
	CHECK(Archive.GetSharedReferenceCount() == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server bounds archive read-ahead for a non-reading client", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;
	using namespace SseTestHelpers;

	// The archive generates bytes on demand so the stall check does not allocate the full body.
	static constexpr int64 ArchiveSize = 1024LL * 1024 * 1024;
	static constexpr int32 StalledTicks = 30;

	TSharedPtr<FPatternArchive> Archive;
	StartServerWithHandler(FHttpPath(TEXT("/archive")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&Archive](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Archive = MakeShared<FPatternArchive>(ArchiveSize);
		OnComplete(FHttpServerResponse::Create(Archive.ToSharedRef(), TEXT("application/octet-stream")));
		return true;
	}));

	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("GET /archive HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	// The writer reads the next chunk only after the socket accepts the last one, so a cursor at rest across many ticks marks the stalled socket however large its buffers are.
	int64 LastTell = 0;
	int32 UnchangedTicks = 0;
	TickUntil(HttpServerModule, TickFrequency, 3600, [&]() {
		const int64 Tell = Archive.IsValid() ? Archive->Tell() : 0;
		UnchangedTicks = (Tell > 0 && Tell == LastTell) ? UnchangedTicks + 1 : 0;
		LastTell = Tell;
		return UnchangedTicks >= StalledTicks || Tell == ArchiveSize;
	});
	REQUIRE(Archive.IsValid());
	CHECK(Archive->Tell() < ArchiveSize);
	CHECK(Archive->LargestRead <= 64 * 1024);
	REQUIRE(UnchangedTicks >= StalledTicks);
	REQUIRE(Archive.GetSharedReferenceCount() > 1);

	// Closing the client fails the write, and the server must release the archive along with the connection.
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);
		ClientSockets.Remove(ClientSocket);
		ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(ClientSocket);
		TickUntil(HttpServerModule, TickFrequency, 60, [&Archive]() { return Archive.GetSharedReferenceCount() == 1; });
	}
	CHECK(Archive.GetSharedReferenceCount() == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server closes the connection when a response body archive fails to read", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;
	using namespace SseTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);

	static constexpr int64 ArchiveSize = 1024 * 1024;
	// A whole number of reads, so the server sends exactly this much of the body before the failed read.
	static constexpr int64 FailAtOffset = 256 * 1024;

	bool bMoveInsteadOfFail = false;
	SECTION("The read sets the archive error")
	{
	}
	SECTION("Another reader moves the archive")
	{
		bMoveInsteadOfFail = true;
	}

	TSharedPtr<FPatternArchive> Archive;
	StartServerWithHandler(FHttpPath(TEXT("/failing_archive")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&Archive, bMoveInsteadOfFail](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Archive = MakeShared<FPatternArchive>(ArchiveSize);
		if (bMoveInsteadOfFail)
		{
			Archive->MoveAtOffset = FailAtOffset;
		}
		else
		{
			Archive->FailAtOffset = FailAtOffset;
		}
		OnComplete(FHttpServerResponse::Create(Archive.ToSharedRef(), TEXT("application/octet-stream")));
		return true;
	}));

	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("GET /failing_archive HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	TArray<uint8> Received;
	bool bServerClosed = false;
	TickUntil(HttpServerModule, TickFrequency, 600, [ClientSocket, &Received, &bServerClosed]() {
		bServerClosed = !ReadAvailableBytes(ClientSocket, Received);
		return bServerClosed;
	});
	CHECK(bServerClosed);

	const int32 BodyStart = FindBodyStart(Received);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(GetHeaders(Received, BodyStart).Contains(FString::Printf(TEXT("content-length: %lld\r\n"), ArchiveSize)));
	// The connection closes before the promised Content-Length, which is how the client learns the body is incomplete.
	CHECK(Received.Num() - BodyStart == FailAtOffset);

	TickUntil(HttpServerModule, TickFrequency, 60, [&Archive]() { return Archive.GetSharedReferenceCount() == 1; });
	CHECK(Archive.GetSharedReferenceCount() == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server frames an archive response body with Content-Length across HTTP versions", HTTP_TAG)
{
	using namespace SseTestHelpers;

	const FString BodyText = TEXT("archive body");
	const FTCHARToUTF8 BodyUtf8(*BodyText);
	const TArray<uint8> BodyBytes(reinterpret_cast<const uint8*>(BodyUtf8.Get()), BodyUtf8.Length());
	const TArray<uint8> EmptyBytes;
	const FString ExpectedContentLength = FString::Printf(TEXT("content-length: %d\r\n"), BodyBytes.Num());

	StartServerWithHandler(FHttpPath(TEXT("/archive")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([&BodyBytes, &EmptyBytes](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		const bool bEmptyBody = Request.Headers.Contains(TEXT("x-empty-body"));
		OnComplete(FHttpServerResponse::Create(MakeShared<FMemoryReader>(bEmptyBody ? EmptyBytes : BodyBytes), TEXT("text/plain")));
		return true;
	}));

	SECTION("HTTP/1.1 keeps the connection alive for the next request")
	{
		FSocket* ClientSocket = ConnectTestClient();

		SendRequest(ClientSocket, TEXT("GET /archive HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&Output, ClientSocket, &BodyText]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.EndsWith(BodyText);
		});
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(Output.Contains(ExpectedContentLength));
		CHECK(!Output.Contains(TEXT("transfer-encoding")));
		CHECK(Output.Contains(TEXT("keep-alive: timeout")));
		CHECK(Output.EndsWith(TEXT("\r\n\r\n") + BodyText));

		// HEAD sends the Content-Length that GET would, and no body.
		SendRequest(ClientSocket, TEXT("HEAD /archive HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		FString HeadOutput;
		TickUntil(HttpServerModule, TickFrequency, 180, [&HeadOutput, ClientSocket]() {
			HeadOutput += ReadAvailable(ClientSocket, 0.01f);
			return HeadOutput.EndsWith(TEXT("\r\n\r\n"));
		});
		CHECK(HeadOutput.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(HeadOutput.Contains(ExpectedContentLength));
		CHECK(HeadOutput.EndsWith(TEXT("\r\n\r\n")));

		SendRequest(ClientSocket, TEXT("GET /archive HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
		FString FollowupOutput;
		TickUntil(HttpServerModule, TickFrequency, 180, [&FollowupOutput, ClientSocket, &BodyText]() {
			FollowupOutput += ReadAvailable(ClientSocket, 0.01f);
			return FollowupOutput.EndsWith(BodyText);
		});
		CHECK(FollowupOutput.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(FollowupOutput.EndsWith(TEXT("\r\n\r\n") + BodyText));
		CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60));
	}

	SECTION("HTTP/1.0 sends Content-Length instead of close-delimited framing")
	{
		FSocket* ClientSocket = ConnectTestClient();

		SendRequest(ClientSocket, TEXT("GET /archive HTTP/1.0\r\nHost: localhost\r\n\r\n"));
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&Output, ClientSocket, &BodyText]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.EndsWith(BodyText);
		});
		CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
		CHECK(Output.Contains(ExpectedContentLength));
		CHECK(!Output.Contains(TEXT("transfer-encoding")));
		CHECK(Output.EndsWith(TEXT("\r\n\r\n") + BodyText));
		CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60));
	}

	SECTION("An empty archive sends an empty body")
	{
		FSocket* ClientSocket = ConnectTestClient();

		SendRequest(ClientSocket, TEXT("GET /archive HTTP/1.1\r\nHost: localhost\r\nX-Empty-Body: 1\r\n\r\n"));
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&Output, ClientSocket]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.EndsWith(TEXT("\r\n\r\n"));
		});
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(Output.Contains(TEXT("content-length: 0\r\n")));
		CHECK(Output.EndsWith(TEXT("\r\n\r\n")));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects an archive response body it cannot send", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;
	using namespace SseTestHelpers;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);

	// Responses are built by hand, as Create already turns an unreadable archive into an error response.
	StartServerWithHandler(FHttpPath(TEXT("/bad_archive")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		const TArray<FString>* CaseValues = Request.Headers.Find(TEXT("x-case"));
		const FString Case = CaseValues && !CaseValues->IsEmpty() ? (*CaseValues)[0] : FString();

		TSharedRef<FPatternArchive> Archive = MakeShared<FPatternArchive>(16);
		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = EHttpServerResponseCodes::Ok;
		if (Case == TEXT("past-end"))
		{
			Archive->Seek(17);
		}
		else if (Case == TEXT("in-error"))
		{
			Archive->SetError();
		}
		else if (Case == TEXT("with-flags"))
		{
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
		}
		else if (Case == TEXT("with-body"))
		{
			Response->Body = { 'b', 'o', 'd', 'y' };
		}
		Response->BodyStream = Archive;
		OnComplete(MoveTemp(Response));
		return true;
	}));

	SECTION("An archive positioned past its end gets a 500 before anything is sent")
	{
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /bad_archive HTTP/1.1\r\nHost: localhost\r\nX-Case: past-end\r\n\r\n"), TEXT("invalid_body_stream"));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 500")));
		CHECK(Output.Contains(TEXT("invalid_body_stream")));
	}

	SECTION("An archive already in error gets a 500 before anything is sent")
	{
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /bad_archive HTTP/1.1\r\nHost: localhost\r\nX-Case: in-error\r\n\r\n"), TEXT("invalid_body_stream"));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 500")));
		CHECK(Output.Contains(TEXT("invalid_body_stream")));
	}

	SECTION("An archive combined with streaming flags closes the connection without a response")
	{
		FSocket* ClientSocket = ConnectTestClient();
		SendRequest(ClientSocket, TEXT("GET /bad_archive HTTP/1.1\r\nHost: localhost\r\nX-Case: with-flags\r\n\r\n"));

		TArray<uint8> Received;
		bool bServerClosed = false;
		TickUntil(HttpServerModule, TickFrequency, 180, [ClientSocket, &Received, &bServerClosed]() {
			bServerClosed = !ReadAvailableBytes(ClientSocket, Received);
			return bServerClosed;
		});
		CHECK(bServerClosed);
		CHECK(Received.IsEmpty());
	}

	SECTION("HEAD for an archive positioned past its end gets a 500 with no body")
	{
		FSocket* ClientSocket = ConnectTestClient();
		SendRequest(ClientSocket, TEXT("HEAD /bad_archive HTTP/1.1\r\nHost: localhost\r\nX-Case: past-end\r\n\r\n"));

		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&Output, ClientSocket]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.Contains(TEXT("\r\n\r\n"));
		});
		// Give any body the server wrongly sends after the headers time to arrive.
		TickUntil(HttpServerModule, TickFrequency, 10, [&Output, ClientSocket]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return false;
		});
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 500")));
		CHECK(Output.EndsWith(TEXT("\r\n\r\n")));
	}

	SECTION("HEAD for an archive combined with a body closes the connection without a response, as GET does")
	{
		for (const TCHAR* Verb : { TEXT("GET"), TEXT("HEAD") })
		{
			INFO(TCHAR_TO_UTF8(Verb));
			FSocket* ClientSocket = ConnectTestClient();
			SendRequest(ClientSocket, FString::Printf(TEXT("%s /bad_archive HTTP/1.1\r\nHost: localhost\r\nX-Case: with-body\r\n\r\n"), Verb));

			TArray<uint8> Received;
			bool bServerClosed = false;
			TickUntil(HttpServerModule, TickFrequency, 180, [ClientSocket, &Received, &bServerClosed]() {
				bServerClosed = !ReadAvailableBytes(ClientSocket, Received);
				return bServerClosed;
			});
			CHECK(bServerClosed);
			CHECK(Received.IsEmpty());
		}
	}
}

TEST_CASE("Http server response rejects an archive it cannot stream", HTTP_TAG)
{
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);
	TArray<uint8> Bytes;

	TUniquePtr<FHttpServerResponse> SavingArchiveResponse = FHttpServerResponse::Create(MakeShared<FMemoryWriter>(Bytes), TEXT("application/octet-stream"));
	REQUIRE(SavingArchiveResponse.IsValid());
	CHECK(SavingArchiveResponse->Code == EHttpServerResponseCodes::ServerError);
	CHECK(!SavingArchiveResponse->BodyStream.IsValid());

	TSharedRef<FMemoryReader> ErrorArchive = MakeShared<FMemoryReader>(Bytes);
	ErrorArchive->SetError();
	TUniquePtr<FHttpServerResponse> ErrorArchiveResponse = FHttpServerResponse::Create(ErrorArchive, TEXT("application/octet-stream"));
	REQUIRE(ErrorArchiveResponse.IsValid());
	CHECK(ErrorArchiveResponse->Code == EHttpServerResponseCodes::ServerError);
	CHECK(!ErrorArchiveResponse->BodyStream.IsValid());

	TUniquePtr<FHttpServerResponse> ReaderResponse = FHttpServerResponse::Create(MakeShared<FMemoryReader>(Bytes), TEXT("application/octet-stream"));
	REQUIRE(ReaderResponse.IsValid());
	CHECK(ReaderResponse->Code == EHttpServerResponseCodes::Ok);
	CHECK(ReaderResponse->BodyStream.IsValid());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server can handle post request", HTTP_TAG)
{
	StartServerWithHandler(FHttpPath(TEXT("/post_path")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		FString JsonString;
		TSharedRef<TJsonWriter<>> JsonWriter = TJsonWriterFactory<>::Create(&JsonString);
		JsonWriter->WriteObjectStart();
		JsonWriter->WriteValue("success", false);
		JsonWriter->WriteObjectEnd();
		JsonWriter->Close();

		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(JsonString, TEXT("application/json"));
		OnComplete(MoveTemp(Response));

		return true;
	}));

	uint32 ChunkSize = 128;
	TArray<uint8> DataChunk;
	DataChunk.SetNum(ChunkSize);
	FMemory::Memset(DataChunk.GetData(), 'd', ChunkSize);

	TSharedRef<IHttpRequest> HttpRequest = CreateRequest();
	HttpRequest->SetURL(FString::Format(TEXT("http://localhost:{0}/post_path"), {LocalHttpServerPort}));
	HttpRequest->SetVerb(FHttpConstants::VERB_POST);
	HttpRequest->SetContent(DataChunk);
	HttpRequest->OnProcessRequestComplete().BindLambda([](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded) {
		CHECK(bSucceeded);
		REQUIRE(HttpResponse != nullptr);
	});
	HttpRequest->ProcessRequest();
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE open emits headers without content-length", HTTP_TAG)
{
	using namespace SseTestHelpers;

	StartServerWithHandler(FHttpPath(TEXT("/sse_open")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Connection"), { TEXT("keep-alive") });
			Response->Headers.Add(TEXT("Cache-Control"), { TEXT("no-cache") });
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_open HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\n"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("content-type: text/event-stream")));
	CHECK(Output.Contains(TEXT("connection: keep-alive")));
	CHECK(Output.Contains(TEXT("cache-control: no-cache")));
	CHECK(!Output.Contains(TEXT("content-length")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE mid-stream frame omits headers", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_mid")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_mid HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	REQUIRE(OpenOutput.Contains(TEXT("HTTP/1.1 200")));

	{
		TUniquePtr<FHttpServerResponse> Mid = MakeUnique<FHttpServerResponse>();
		Mid->Code = EHttpServerResponseCodes::Ok;
		Mid->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Mid->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: mid-chunk\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Mid->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Mid));
	}

	FString MidOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		MidOutput += ReadAvailable(ClientSocket, 0.01f);
		return MidOutput.Contains(TEXT("mid-chunk"));
	});
	CHECK(!MidOutput.StartsWith(TEXT("HTTP/")));
	CHECK(!MidOutput.Contains(TEXT("content-length")));
	CHECK(MidOutput.Contains(TEXT("data: mid-chunk")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE final frame closes stream without HAW", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_final")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_final HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));

	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: final-chunk\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	FString FinalOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		FinalOutput += ReadAvailable(ClientSocket, 0.01f);
		return FinalOutput.Contains(TEXT("final-chunk"));
	});
	CHECK(!FinalOutput.StartsWith(TEXT("HTTP/")));
	CHECK(FinalOutput.Contains(TEXT("data: final-chunk")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE callback re-invocation delivers full lifecycle", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const EHttpServerResponseCodes MidFrameCode = GENERATE(EHttpServerResponseCodes::Ok, EHttpServerResponseCodes::NoContent);
	CAPTURE(static_cast<uint16>(MidFrameCode));

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_full")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Connection"), { TEXT("keep-alive") });
			Response->Headers.Add(TEXT("Cache-Control"), { TEXT("no-cache") });
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_full HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString Accumulated;

	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Accumulated += ReadAvailable(ClientSocket, 0.01f);
		return Accumulated.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	CHECK(Accumulated.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Accumulated.Contains(TEXT("content-type: text/event-stream")));
	CHECK(!Accumulated.Contains(TEXT("content-length")));

	auto EmitMidFrame = [&](const TCHAR* Payload) {
		TUniquePtr<FHttpServerResponse> Mid = MakeUnique<FHttpServerResponse>();
		Mid->Code = MidFrameCode;
		Mid->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Mid->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites | EHttpServerResponseFlags::SkipHeaderWrite;
		FTCHARToUTF8 Utf8(Payload);
		Mid->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Mid));
	};

	EmitMidFrame(TEXT("data: first\n\n"));
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Accumulated += ReadAvailable(ClientSocket, 0.01f);
		return Accumulated.Contains(TEXT("data: first"));
	});

	EmitMidFrame(TEXT("data: second\n\n"));
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Accumulated += ReadAvailable(ClientSocket, 0.01f);
		return Accumulated.Contains(TEXT("data: second"));
	});

	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: final\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Accumulated += ReadAvailable(ClientSocket, 0.01f);
		return Accumulated.EndsWith(TEXT("data: final\n\n\r\n0\r\n\r\n"));
	});

	const int32 FirstIdx = Accumulated.Find(TEXT("data: first"));
	const int32 SecondIdx = Accumulated.Find(TEXT("data: second"));
	const int32 FinalIdx = Accumulated.Find(TEXT("data: final"));
	CHECK(FirstIdx != INDEX_NONE);
	CHECK(SecondIdx > FirstIdx);
	CHECK(FinalIdx > SecondIdx);
	CHECK(Accumulated.EndsWith(TEXT("data: final\n\n\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	CHECK(Accumulated.Find(TEXT("\r\n0\r\n\r\n")) == Accumulated.Len() - 7);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server queues a synchronous OnComplete that arrives while a previous response is mid-Writing", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> FirstStreamingBodyQueue =
		MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	TSharedPtr<TAtomic<bool>> FirstStreamingBodyComplete = MakeShared<TAtomic<bool>>(false);

	std::atomic<bool> bFirstOnCompleteReturned = false;
	std::atomic<bool> bSecondOnCompleteReturned = false;

	StartServerWithHandler(FHttpPath(TEXT("/sse_reentry_during_write")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda(
			[&bFirstOnCompleteReturned, &bSecondOnCompleteReturned, FirstStreamingBodyQueue, FirstStreamingBodyComplete]
			(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) -> bool
			{
				TUniquePtr<FHttpServerResponse> First = MakeUnique<FHttpServerResponse>();
				First->Code = EHttpServerResponseCodes::Ok;
				First->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
				First->Headers.Add(TEXT("Content-Type"), { TEXT("text/event-stream") });
				First->Headers.Add(TEXT("Cache-Control"), { TEXT("no-cache") });
				First->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
				First->StreamingBodyQueue = FirstStreamingBodyQueue;
				First->StreamingBodyComplete = FirstStreamingBodyComplete;
				OnComplete(MoveTemp(First));
				bFirstOnCompleteReturned = true;

				TUniquePtr<FHttpServerResponse> Second = MakeUnique<FHttpServerResponse>();
				Second->Code = EHttpServerResponseCodes::Ok;
				Second->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
				Second->Flags = EHttpServerResponseFlags::MultipleWriteStream
					| EHttpServerResponseFlags::HasAdditionalWrites
					| EHttpServerResponseFlags::SkipHeaderWrite;
				const FString Chunk = TEXT("data: tool-result\n\n");
				FTCHARToUTF8 Utf8(*Chunk);
				Second->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
				OnComplete(MoveTemp(Second));
				bSecondOnCompleteReturned = true;

				return true;
			}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_reentry_during_write HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return bSecondOnCompleteReturned.load(); });
	REQUIRE(bSecondOnCompleteReturned.load());
	CHECK(bFirstOnCompleteReturned.load());

	const FString FirstChunkText = TEXT("data: first-frame\n\n");
	FTCHARToUTF8 FirstUtf8(*FirstChunkText);
	TArray<uint8> FirstChunkBytes;
	FirstChunkBytes.Append(reinterpret_cast<const uint8*>(FirstUtf8.Get()), FirstUtf8.Length());
	FirstStreamingBodyQueue->Enqueue(MoveTemp(FirstChunkBytes));
	FirstStreamingBodyComplete->Store(true);

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("data: first-frame")) && Output.Contains(TEXT("data: tool-result"));
	});
	CHECK(Output.Contains(TEXT("data: first-frame")));
	CHECK(Output.Contains(TEXT("data: tool-result")));
}

// Streaming responses (`MultipleWriteStream`) emit `Transfer-Encoding: chunked` framing so HTTP/1.1
// clients can detect end-of-message via the chunked terminator without waiting for socket close.
// This exercises the opening empty write, an intermediate chunk, and the terminal write - each
// asserted as a well-formed chunked envelope on the wire - then verifies the connection stays
// alive afterwards, so the same socket can carry follow-up requests under `Connection: keep-alive`.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE response uses chunked transfer encoding", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_chunked")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Connection"), { TEXT("keep-alive") });
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_chunked HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	REQUIRE(OpenOutput.Contains(TEXT("HTTP/1.1 200")));
	REQUIRE(OpenOutput.Contains(TEXT("transfer-encoding: chunked")));
	REQUIRE(!OpenOutput.Contains(TEXT("content-length")));

	// Intermediate write: a non-empty chunk that is not the terminal. The body must arrive wrapped
	// as `<hex-len>\r\n<bytes>\r\n` with no terminator.
	{
		TUniquePtr<FHttpServerResponse> Intermediate = MakeUnique<FHttpServerResponse>();
		Intermediate->Code = EHttpServerResponseCodes::Ok;
		Intermediate->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Intermediate->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite | EHttpServerResponseFlags::HasAdditionalWrites;
		const FString Chunk = TEXT("data: middle\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Intermediate->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Intermediate));
	}

	FString IntermediateOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		IntermediateOutput += ReadAvailable(ClientSocket, 0.01f);
		return IntermediateOutput.Contains(TEXT("middle"));
	});
	// `data: middle\n\n` is 14 bytes = 0xE; chunked frame is `E\r\ndata: middle\n\n\r\n`.
	CHECK(IntermediateOutput.Contains(TEXT("E\r\ndata: middle\n\n\r\n")));
	CHECK(!IntermediateOutput.Contains(TEXT("0\r\n\r\n")));

	// Terminal write: final SSE event with no `HasAdditionalWrites`. The writer must append the
	// chunked terminator `0\r\n\r\n` and the connection must stay alive for further requests.
	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: terminal\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	FString FinalOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		FinalOutput += ReadAvailable(ClientSocket, 0.01f);
		return FinalOutput.Contains(TEXT("0\r\n\r\n"));
	});
	// `data: terminal\n\n` is 16 bytes = 0x10; framed as `10\r\ndata: terminal\n\n\r\n` then the
	// `0\r\n\r\n` terminator. The terminator is the load-bearing assertion here - without it the
	// chunked body is unterminated and a strict HTTP/1.1 client can never decide it is complete.
	CHECK(FinalOutput.Contains(TEXT("10\r\ndata: terminal\n\n\r\n")));
	CHECK(FinalOutput.Contains(TEXT("0\r\n\r\n")));

	// Keep-alive is preserved: the socket must NOT close after the final write. 60 ticks at 1/60s
	// is ~1s budget, two orders of magnitude below `FHttpConnection::ConnectionKeepAliveTimeout`,
	// so a `WaitForServerClose` returning true here would indicate the server is forcing close.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK_FALSE(bSocketClosed);
}

// RFC 9112 section 6.1 forbids `Transfer-Encoding: chunked` below HTTP/1.1. A streaming response to an
// HTTP/1.0 client falls back to close-delimited framing (RFC 9112 section 6.3 rule 8): no `Transfer-Encoding`,
// no `Content-Length`, and a `Connection: close` header so the client treats the EOF as end-of-message.
// `FHttpConnection::BeginWrite` couples the framing decision to `bKeepAlive`, so the server must also
// close its end of the socket promptly after the final write - the assertion below catches the
// state-machine inconsistency where the wire says "close" but the server holds the socket open.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE response on HTTP/1.0 uses close-delimited framing and tears down promptly", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_http10")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = Request.HttpVersion; // inherits HTTP/1.0 from the request
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			Response->Headers.Add(TEXT("connection"), { TEXT("x-control") });
			Response->Headers.Add(TEXT("X-Control"), { TEXT("stream") });
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	// HTTP/1.0 + `Connection: Keep-Alive` is the load-bearing combination: pre-fix, `ResolveKeepAlive`
	// would have set `bKeepAlive=true` and the server would have held the socket for 15s after a
	// CloseDelimited response. The fix flips `bKeepAlive=false` in `BeginWrite` when the response
	// forces a close, so the server tears down promptly.
	SendRequest(ClientSocket, TEXT("GET /sse_http10 HTTP/1.0\r\nHost: localhost\r\nConnection: Keep-Alive\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	REQUIRE(OpenOutput.Contains(TEXT("HTTP/1.0 200")));
	// Spec-compliant close-delimited framing:
	REQUIRE(OpenOutput.Contains(TEXT("connection: close")));
	CHECK(OpenOutput.Contains(TEXT("\r\nconnection: x-control\r\n")));
	CHECK(OpenOutput.Contains(TEXT("\r\nX-Control: stream\r\n")));
	REQUIRE(!OpenOutput.Contains(TEXT("transfer-encoding")));
	REQUIRE(!OpenOutput.Contains(TEXT("content-length")));
	// And `Keep-Alive: timeout=...` must NOT be present despite the request asking for keep-alive
	// - this is the wire-side proof that `BeginWrite`'s `bKeepAlive=false` override fired.
	REQUIRE(!OpenOutput.Contains(TEXT("keep-alive: timeout")));
	REQUIRE(!OpenOutput.Contains(TEXT("Keep-Alive: timeout")));

	// Terminal write: no `HasAdditionalWrites`, body goes raw (CloseDelimited skips chunk wrapping).
	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_0;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Body = TEXT("data: terminal\n\n");
		FTCHARToUTF8 Utf8(*Body);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	FString FinalOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		FinalOutput += ReadAvailable(ClientSocket, 0.01f);
		return FinalOutput.Contains(TEXT("data: terminal\n\n"));
	});
	// Raw body (no chunk envelope, no terminator).
	CHECK(FinalOutput.Contains(TEXT("data: terminal\n\n")));
	CHECK(!FinalOutput.Contains(TEXT("0\r\n\r\n")));

	// The hard assertion: the server must tear down the socket promptly after the final write. 60
	// ticks at 1/60s == ~1s budget, two orders of magnitude below `ConnectionKeepAliveTimeout` (15s).
	// A `WaitForServerClose` returning false here would mean `bKeepAlive` was not overridden and the
	// server is sitting in `AwaitingRead` despite advertising `Connection: close` - the state-machine
	// inconsistency this CL fixes.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

// `StreamingBodyQueue` producers signal end-of-stream via `StreamingBodyComplete` rather than a
// final `OnComplete(Response without HasAdditionalWrites)`. If the producer flips the atomic to
// `true` without ever enqueuing a chunk, `WriteStream` must still serialize headers and append the
// chunked terminator so the response flushes cleanly - otherwise the connection idles until the
// 15s keep-alive timeout. This pins the deferred-headers branch that fires on observed-complete-
// with-empty-queue.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server streaming queue completes with empty queue flushes headers and chunked terminator", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> StreamingBodyQueue =
		MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	TSharedPtr<TAtomic<bool>> StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);

	StartServerWithHandler(FHttpPath(TEXT("/sse_empty_complete")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StreamingBodyQueue, StreamingBodyComplete](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/event-stream") });
			Response->StreamingBodyQueue = StreamingBodyQueue;
			Response->StreamingBodyComplete = StreamingBodyComplete;
			// Producer signals end-of-stream BEFORE handoff to the connection - the first write
			// attempt will observe `Complete=true` with an empty queue. Pre-fix this stranded the
			// response with headers never serialized.
			StreamingBodyComplete->Store(true);
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_empty_complete HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("0\r\n\r\n"));
	});
	// Headers serialized despite the queue having never carried a chunk.
	REQUIRE(Output.Contains(TEXT("HTTP/1.1 200")));
	REQUIRE(Output.Contains(TEXT("transfer-encoding: chunked")));
	// Empty body + terminator: nothing between the header block and `0\r\n\r\n`.
	CHECK(Output.Contains(TEXT("0\r\n\r\n")));

	// HTTP/1.1 chunked preserves keep-alive: the socket must NOT close after the terminator.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK_FALSE(bSocketClosed);
}

// HTTP/1.0 streaming via the producer-side `StreamingBodyQueue` API. The multi-`OnComplete` path
// is already pinned by the SSE-on-HTTP/1.0 test above; this test exercises the queue path, which
// runs through a different writer branch. The contract is the same: close-delimited framing
// (no `Transfer-Encoding`, no `Content-Length`, `Connection: close`), chunks emitted raw with no
// wrapper, and a hard teardown when `StreamingBodyComplete` is observed by the writer.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server streaming queue on HTTP/1.0 uses close-delimited framing and tears down", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> StreamingBodyQueue =
		MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	TSharedPtr<TAtomic<bool>> StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);

	StartServerWithHandler(FHttpPath(TEXT("/queue_http10")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StreamingBodyQueue, StreamingBodyComplete](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = Request.HttpVersion; // HTTP/1.0
			Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/plain") });
			Response->StreamingBodyQueue = StreamingBodyQueue;
			Response->StreamingBodyComplete = StreamingBodyComplete;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	// HTTP/1.0 request: even if the client asked for Keep-Alive, the close-delimited streaming
	// framing forces `Connection: close` on the response and matching teardown after EOF.
	SendRequest(ClientSocket, TEXT("GET /queue_http10 HTTP/1.0\r\nHost: localhost\r\nConnection: Keep-Alive\r\n\r\n"));

	// Enqueue a chunk then signal end-of-stream. The writer should drain the queue, then close.
	{
		const FString Chunk = TEXT("queue-payload");
		FTCHARToUTF8 Utf8(*Chunk);
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		StreamingBodyQueue->Enqueue(MoveTemp(Bytes));
	}
	StreamingBodyComplete->Store(true);

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("queue-payload"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200 \r\n")));
	CHECK(Output.Contains(TEXT("connection: close")));
	CHECK(!Output.Contains(TEXT("transfer-encoding")));
	CHECK(!Output.Contains(TEXT("content-length")));
	CHECK(!Output.Contains(TEXT("keep-alive: timeout")));
	CHECK(!Output.Contains(TEXT("Keep-Alive: timeout")));
	// Raw body, no chunk envelope (close-delimited has no wrapper).
	CHECK(Output.Contains(TEXT("queue-payload")));
	CHECK(!Output.Contains(TEXT("0\r\n\r\n")));

	// Wire promised close; the server-side teardown decision MUST match.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

// HTTP/1.0 streaming via the queue API where the producer never enqueues a single chunk and just
// flips `StreamingBodyComplete=true`. The close-delimited path must still serialize headers and
// then tear down. This mirrors the HTTP/1.1 empty-completion test but on the close-delimited
// branch where the wire-promise-vs-teardown coupling lives.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server streaming queue on HTTP/1.0 empty completion flushes headers and tears down", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> StreamingBodyQueue =
		MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	TSharedPtr<TAtomic<bool>> StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);

	StartServerWithHandler(FHttpPath(TEXT("/queue_http10_empty")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StreamingBodyQueue, StreamingBodyComplete](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = Request.HttpVersion; // HTTP/1.0
			Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/plain") });
			Response->StreamingBodyQueue = StreamingBodyQueue;
			Response->StreamingBodyComplete = StreamingBodyComplete;
			// Pre-flip: writer's first observation is empty-queue + complete=true.
			StreamingBodyComplete->Store(true);
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /queue_http10_empty HTTP/1.0\r\nHost: localhost\r\nConnection: Keep-Alive\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\n"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
	CHECK(Output.Contains(TEXT("connection: close")));
	CHECK(!Output.Contains(TEXT("transfer-encoding")));
	CHECK(!Output.Contains(TEXT("content-length")));

	// Prompt teardown is the load-bearing assertion: close-delimited empty body means EOF == body.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

// HTTP/1.1 streaming via the queue API: producer enqueues multiple chunks before flipping
// complete. Each chunk must be wrapped `<hex-len>\r\n<bytes>\r\n` and the terminator `0\r\n\r\n`
// appended. Chunk ordering must match enqueue order. Keep-alive preserved.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server streaming queue on HTTP/1.1 wraps every dequeued chunk and appends terminator", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> StreamingBodyQueue =
		MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	TSharedPtr<TAtomic<bool>> StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);

	StartServerWithHandler(FHttpPath(TEXT("/queue_http11_multi")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StreamingBodyQueue, StreamingBodyComplete](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/event-stream") });
			Response->StreamingBodyQueue = StreamingBodyQueue;
			Response->StreamingBodyComplete = StreamingBodyComplete;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /queue_http11_multi HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	auto EnqueueChunk = [&](const TCHAR* Payload) {
		FTCHARToUTF8 Utf8(Payload);
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		StreamingBodyQueue->Enqueue(MoveTemp(Bytes));
	};

	// Pre-fill the queue and signal completion before reading anything from the wire. This sidesteps
	// the header-emission-timing question (which is its own test) and isolates the chunk-wrapping
	// invariant: whatever order the writer serializes, each chunk must be wrapped and the terminator
	// must follow.
	EnqueueChunk(TEXT("alpha"));   // 5 bytes => "5"
	EnqueueChunk(TEXT("bravo"));   // 5 bytes => "5"
	EnqueueChunk(TEXT("charlie")); // 7 bytes => "7"
	StreamingBodyComplete->Store(true);

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("0\r\n\r\n"));
	});
	REQUIRE(Output.Contains(TEXT("HTTP/1.1 200")));
	REQUIRE(Output.Contains(TEXT("transfer-encoding: chunked")));

	// Each chunk must be wrapped as `<hex-len>\r\n<bytes>\r\n`. With a TCP receive that can
	// coalesce multiple chunks into one read, the substring assertion is unambiguous: the wrapper
	// must appear literally.
	CHECK(Output.Contains(TEXT("5\r\nalpha\r\n")));
	CHECK(Output.Contains(TEXT("5\r\nbravo\r\n")));
	CHECK(Output.Contains(TEXT("7\r\ncharlie\r\n")));
	CHECK(Output.Contains(TEXT("0\r\n\r\n")));

	// Chunk ordering: substring positions must match enqueue order.
	const int32 AlphaIdx = Output.Find(TEXT("5\r\nalpha\r\n"));
	const int32 BravoIdx = Output.Find(TEXT("5\r\nbravo\r\n"));
	const int32 CharlieIdx = Output.Find(TEXT("7\r\ncharlie\r\n"));
	const int32 TerminatorIdx = Output.Find(TEXT("0\r\n\r\n"));
	CHECK(AlphaIdx != INDEX_NONE);
	CHECK(BravoIdx > AlphaIdx);
	CHECK(CharlieIdx > BravoIdx);
	CHECK(TerminatorIdx > CharlieIdx);

	// HTTP/1.1 chunked preserves keep-alive: the socket must NOT close after the terminator.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK_FALSE(bSocketClosed);
}

// HTTP/1.1 streaming response where the FIRST and ONLY write is the terminal (no
// `HasAdditionalWrites`). The contract says the chunked terminator `0\r\n\r\n` must still appear
// and keep-alive is preserved. Exercises the writer's combined opener-plus-terminator path.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE single terminal write emits chunked terminator and keeps connection alive", HTTP_TAG)
{
	using namespace SseTestHelpers;

	StartServerWithHandler(FHttpPath(TEXT("/sse_single_terminal")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("data: only\n\n")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			// MultipleWriteStream set but no HasAdditionalWrites - this IS the terminal.
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_single_terminal HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("0\r\n\r\n"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("transfer-encoding: chunked")));
	CHECK(!Output.Contains(TEXT("content-length")));
	// `data: only\n\n` is 12 bytes = 0xC; framed as `C\r\ndata: only\n\n\r\n`.
	CHECK(Output.Contains(TEXT("C\r\ndata: only\n\n\r\n")));
	CHECK(Output.Contains(TEXT("0\r\n\r\n")));

	// Keep-alive preserved on HTTP/1.1 chunked terminator.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK_FALSE(bSocketClosed);
}

// HTTP/1.1 + client `Connection: close` + streaming chunked. RFC 9112 says the server MUST honor
// the client's close request. The chunked terminator must appear (so the client can detect end-of-
// message), and then the server MUST tear down the socket. Wire promise (`Connection: close`) and
// teardown must agree.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server SSE response honors client Connection close on HTTP/1.1 and tears down after terminator", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_client_close")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	// Client explicitly asks for close.
	SendRequest(ClientSocket, TEXT("GET /sse_client_close HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	REQUIRE(OpenOutput.Contains(TEXT("HTTP/1.1 200")));

	CHECK(OpenOutput.Contains(TEXT("\r\nConnection: close\r\n")));
	CHECK(!OpenOutput.Contains(TEXT("keep-alive: timeout")));
	CHECK(!OpenOutput.Contains(TEXT("Keep-Alive: timeout")));

	// Terminal write.
	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: bye\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	FString FinalOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		FinalOutput += ReadAvailable(ClientSocket, 0.01f);
		return FinalOutput.Contains(TEXT("0\r\n\r\n"));
	});
	CHECK(FinalOutput.Contains(TEXT("0\r\n\r\n")));

	// Hard assertion: server MUST tear down after the terminator because the client asked for close.
	// Holding the socket open would idle until the 15s keep-alive timeout.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

// HTTP/1.1 + client `Connection: close` + non-streaming (unary) response. Server should emit a
// `Content-Length`-framed body and then tear down. The wire promise to the client was "close",
// so an idle-then-keep-alive server state here is a bug.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server unary response honors client Connection close on HTTP/1.1 and tears down after body", HTTP_TAG)
{
	using namespace SseTestHelpers;

	StartServerWithHandler(FHttpPath(TEXT("/unary_client_close")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			OnComplete(FHttpServerResponse::Create(FString(TEXT("hello-world")), TEXT("text/plain")));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /unary_client_close HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("hello-world"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("content-length: 11")));
	CHECK(!Output.Contains(TEXT("transfer-encoding")));
	CHECK(Output.Contains(TEXT("\r\nConnection: close\r\n")));
	CHECK(!Output.Contains(TEXT("keep-alive: timeout")));
	CHECK(!Output.Contains(TEXT("Keep-Alive: timeout")));
	CHECK(Output.Contains(TEXT("hello-world")));

	// Server must tear down because the client asked for close.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

// HTTP/1.0 non-streaming (unary) response with `Connection: Keep-Alive`. Because this is NOT
// streaming, close-delimited framing is irrelevant - the response carries a `Content-Length`, so
// the framing is self-describing. The state-machine invariant here is that the wire promise and
// the teardown decision agree: if the server advertises keep-alive, it must remain idle on the
// socket; if it advertises close (or omits the keep-alive header), it must tear down promptly.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server unary response on HTTP/1.0 wire promise matches teardown", HTTP_TAG)
{
	using namespace SseTestHelpers;

	StartServerWithHandler(FHttpPath(TEXT("/unary_http10")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("payload")), TEXT("text/plain"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = Request.HttpVersion; // HTTP/1.0
			OnComplete(MoveTemp(Response));
			return true;
		}));

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /unary_http10 HTTP/1.0\r\nHost: localhost\r\nConnection: Keep-Alive\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("payload"));
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
	CHECK(Output.Contains(TEXT("content-length: 7")));
	CHECK(!Output.Contains(TEXT("transfer-encoding")));

	// State-machine invariant: the wire and the server state machine must agree. Two acceptable
	// regimes for HTTP/1.0 + client Keep-Alive:
	//   (a) Advertise `keep-alive` and stay idle on the socket.
	//   (b) Advertise `close` (or omit `keep-alive`) and tear down promptly.
	// Anything else is a state-machine inconsistency.
	const bool bAdvertisedKeepAlive = Output.Contains(TEXT("connection: keep-alive"))
		|| Output.Contains(TEXT("Connection: Keep-Alive"))
		|| Output.Contains(TEXT("keep-alive: timeout"));
	const bool bAdvertisedClose = Output.Contains(TEXT("connection: close"));

	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);

	if (bAdvertisedKeepAlive)
	{
		CHECK_FALSE(bSocketClosed);
	}
	else if (bAdvertisedClose)
	{
		CHECK(bSocketClosed);
	}
	else
	{
		// No explicit `Connection:` header. HTTP/1.0 default is close; teardown is required.
		CHECK(bSocketClosed);
	}
}

// Pipelining on the same connection: an HTTP/1.1 streaming response (chunked) followed by a
// second request on the SAME socket. The state-machine invariant is that after the streaming
// response's terminator and the `Writing -> AwaitingRead` transition, the connection accepts a
// follow-up request and serves it. This catches a bug where the streaming-completed teardown
// hook fires regardless of keep-alive.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server keeps connection alive across streaming-then-unary pipeline on HTTP/1.1", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();

	StartServerWithHandler(FHttpPath(TEXT("/sse_pipeline_stream")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([StashedCallback](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			*StashedCallback = OnComplete;
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Connection"), { TEXT("keep-alive") });
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		}));

	// Second route - regular unary response.
	FHttpRouteHandle UnaryHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/unary_pipeline_followup")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			OnComplete(FHttpServerResponse::Create(FString(TEXT("followup-body")), TEXT("text/plain")));
			return true;
		}));
	ON_SCOPE_EXIT{ HttpRouter->UnbindRoute(UnaryHandle); };

	FSocket* ClientSocket = ConnectTestClient();

	SendRequest(ClientSocket, TEXT("GET /sse_pipeline_stream HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));

	// Close the streaming response with a terminal write.
	{
		TUniquePtr<FHttpServerResponse> Final = MakeUnique<FHttpServerResponse>();
		Final->Code = EHttpServerResponseCodes::Ok;
		Final->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Final->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		const FString Chunk = TEXT("data: stream-end\n\n");
		FTCHARToUTF8 Utf8(*Chunk);
		Final->Body.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		(*StashedCallback)(MoveTemp(Final));
	}

	FString StreamOutput = OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		StreamOutput += ReadAvailable(ClientSocket, 0.01f);
		return StreamOutput.Contains(TEXT("0\r\n\r\n"));
	});
	REQUIRE(StreamOutput.Contains(TEXT("0\r\n\r\n")));

	// Now send a follow-up request on the same socket; the connection must be in `AwaitingRead`.
	SendRequest(ClientSocket, TEXT("GET /unary_pipeline_followup HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));

	FString FollowupOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		FollowupOutput += ReadAvailable(ClientSocket, 0.01f);
		return FollowupOutput.Contains(TEXT("followup-body"));
	});

	// The follow-up must have been served. If the server forced close after the streaming
	// terminator, this assertion fails because the socket would be dead before the second request.
	CHECK(FollowupOutput.Contains(TEXT("HTTP/1.1 200")));
	CHECK(FollowupOutput.Contains(TEXT("content-length: 13")));
	CHECK(FollowupOutput.Contains(TEXT("followup-body")));

	// Follow-up requested close, so the server must tear down after it.
	const bool bSocketClosed = WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60);
	CHECK(bSocketClosed);
}

namespace ConnectionTimeoutTestHelpers
{
	static const TCHAR* const KeepAliveRequestText = TEXT("GET /keep_alive_timeout_frame HTTP/1.1\r\nHost: localhost\r\n\r\n");

	// The read and write timeout expires only once it is exceeded, hence the margin.
	static float GetFramePastConnectionTimeout()
	{
		return FHttpServerConfig::GetConnectionConfig().ConnectionTimeoutSeconds + 1.0f;
	}

	// The token outlives each request on a keep-alive connection, and only its expiry tells a timeout close apart from an earlier close for another reason.
	static FHttpRequestHandler MakeKeepAliveHandler(const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>>& CapturedLiveness)
	{
		return FHttpRequestHandler::CreateLambda([CapturedLiveness](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			if (Request.ConnectionLiveness.IsSet())
			{
				*CapturedLiveness = Request.ConnectionLiveness.GetValue();
			}
			OnComplete(FHttpServerResponse::Create(FString(TEXT("keep-alive-body")), TEXT("text/plain")));
			return true;
		});
	}

	// Returns the keep-alive timeout the server advertised on the first response, or 0 if the request was not served or the response had no keep-alive timeout.
	static float ServeFirstKeepAliveRequest(FHttpServerModule* Module, float TickFrequency, FSocket* ClientSocket)
	{
		using namespace SseTestHelpers;

		SendRequest(ClientSocket, KeepAliveRequestText);

		FString Output;
		TickUntil(Module, TickFrequency, 600, [&]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.Contains(TEXT("keep-alive-body"));
		});

		const TCHAR* const KeepAliveTimeoutField = TEXT("keep-alive: timeout=");
		const int32 KeepAliveTimeoutIndex = Output.Find(KeepAliveTimeoutField);
		if (!Output.Contains(TEXT("keep-alive-body")) || KeepAliveTimeoutIndex == INDEX_NONE)
		{
			return 0.0f;
		}
		return FCString::Atof(*Output.Mid(KeepAliveTimeoutIndex + FCString::Strlen(KeepAliveTimeoutField)));
	}

	// A peek fails on both end-of-file and reset, while an open idle socket answers `SE_EWOULDBLOCK`.
	static bool HasServerClosed(FSocket* ClientSocket)
	{
		uint8 PeekedByte = 0;
		int32 PeekedBytesRead = 0;
		return !ClientSocket->Recv(&PeekedByte, 1, PeekedBytesRead, ESocketReceiveFlags::Peek);
	}

	static const TCHAR* const StreamRequestText = TEXT("GET /stream_timeout_frame HTTP/1.1\r\nHost: localhost\r\n\r\n");

	// Windows accepts two non-blocking loopback sends of this size whole and stalls on the third; elsewhere the first send already stalls.
	static constexpr int32 StreamChunkSize = 16 * 1024 * 1024;
	static constexpr int32 StreamChunkCount = 3;

	struct FStreamingBody
	{
		TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
		TSharedPtr<TAtomic<bool>> StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);
		TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> CapturedLiveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	};

	static FHttpRequestHandler MakeStreamHandler(const FStreamingBody& StreamingBody)
	{
		return FHttpRequestHandler::CreateLambda([StreamingBody](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			REQUIRE(Request.ConnectionLiveness.IsSet());
			*StreamingBody.CapturedLiveness = Request.ConnectionLiveness.GetValue();
			TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/plain") });
			Response->StreamingBodyQueue = StreamingBody.Queue;
			Response->StreamingBodyComplete = StreamingBody.StreamingBodyComplete;
			OnComplete(MoveTemp(Response));
			return true;
		});
	}

	static void StallStreamInWriting(FHttpServerModule* Module, float TickFrequency, FSocket* ClientSocket, const FStreamingBody& StreamingBody)
	{
		using namespace SseTestHelpers;

		const auto EnqueueChunk = [&StreamingBody]()
		{
			TArray<uint8> Chunk;
			Chunk.SetNumUninitialized(StreamChunkSize);
			FMemory::Memset(Chunk.GetData(), 'd', StreamChunkSize);
			StreamingBody.Queue->Enqueue(MoveTemp(Chunk));
		};

		// Waits for the first chunk to reach the client without reading it, so the next chunk cannot join the same send.
		SendRequest(ClientSocket, StreamRequestText);
		EnqueueChunk();
		uint32 PendingDataSize = 0;
		TickUntil(Module, TickFrequency, 600, [&]() { return ClientSocket->HasPendingData(PendingDataSize); });
		REQUIRE(PendingDataSize > 0);

		for (int32 Index = 1; Index < StreamChunkCount; ++Index)
		{
			EnqueueChunk();
			Module->Tick(TickFrequency);
		}
	}

	// Reads until the socket goes quiet or the server closes it; returns true on a close, after the server's queued bytes drained.
	static bool DrainUntilIdleOrClosed(FSocket* ClientSocket, int64& OutBytesRead)
	{
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(64 * 1024);
		while (ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100)))
		{
			int32 BytesRead = 0;
			if (!ClientSocket->Recv(Buffer.GetData(), Buffer.Num(), BytesRead))
			{
				return true;
			}
			OutBytesRead += BytesRead;
		}
		return false;
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server closes an idle keep-alive connection in the frame its timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));

	FSocket* ClientSocket = ConnectTestClient();

	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);

	// The first idle tick only starts the readable-socket clock, so the long frame must come second.
	HttpServerModule->Tick(TickFrequency);
	REQUIRE(Liveness->IsValid());
	HttpServerModule->Tick(KeepAliveTimeout);
	CHECK(!Liveness->IsValid());

	// A connection kept past this frame is one a client can still write a request into, which the next tick then discards with a reset.
	ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100));
	CHECK(HasServerClosed(ClientSocket));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server closes an idle keep-alive connection as soon as the client closes it", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));

	FSocket* ClientSocket = ConnectTestClient();

	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);
	REQUIRE(Liveness->IsValid());

	// Kept until the keep-alive timeout instead, the client's socket stays half-closed that long, and a client that
	// opens many connections runs out of sockets.
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil(HttpServerModule, TickFrequency, 60, [&Liveness]() { return !Liveness->IsValid(); });
	CHECK(!Liveness->IsValid());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server serves a keep-alive request that arrives in the frame its timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));

	FSocket* ClientSocket = ConnectTestClient();

	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);

	HttpServerModule->Tick(TickFrequency);

	// Sent before the long frame, so a timeout charged before the read would close the connection with this request unread.
	SendRequest(ClientSocket, KeepAliveRequestText);
	HttpServerModule->Tick(KeepAliveTimeout);

	FString Output;
	bool bServerClosed = false;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		bServerClosed = HasServerClosed(ClientSocket);
		return Output.Contains(TEXT("keep-alive-body")) || bServerClosed;
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("keep-alive-body")));
	CHECK(!bServerClosed);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server reads request bytes that arrive in the frame its read timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));

	FSocket* ClientSocket = ConnectTestClient();

	// Nagle holds the rest of the request until the server acknowledges the first part, and a delayed acknowledgement on Linux postpones that past the long frame.
	REQUIRE(ClientSocket->SetNoDelay(true));

	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);

	SendRequest(ClientSocket, TEXT("GET /keep_alive_timeout_frame HTTP/1.1\r\nHost: loc"));
	HttpServerModule->Tick(TickFrequency);

	// Sent before the long frame, so a timeout charged before the read would close the connection with the rest of this request unread.
	SendRequest(ClientSocket, TEXT("alhost\r\n\r\n"));
	HttpServerModule->Tick(GetFramePastConnectionTimeout());

	FString Output;
	bool bServerClosed = false;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		bServerClosed = HasServerClosed(ClientSocket);
		return Output.Contains(TEXT("keep-alive-body")) || bServerClosed;
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("keep-alive-body")));
	CHECK(!bServerClosed);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server writes response bytes that drain in the frame its write timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	bool bCompleteProducer = false;
	SECTION("Open producer")
	{
		bCompleteProducer = false;
	}
	SECTION("Completed producer")
	{
		bCompleteProducer = true;
	}

	const FStreamingBody StreamingBody;
	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));
	const FHttpRouteHandle StreamHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	ON_SCOPE_EXIT{ HttpRouter->UnbindRoute(StreamHandle); };

	FSocket* ClientSocket = ConnectTestClient();

	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);

	StallStreamInWriting(HttpServerModule, TickFrequency, ClientSocket, StreamingBody);
	REQUIRE(!StreamingBody.StreamingBodyComplete->Load());
	if (bCompleteProducer)
	{
		StreamingBody.StreamingBodyComplete->Store(true);
	}

	// Drained before the long frame, so a timeout charged before the write would close the connection although the socket has room again.
	int64 BytesReadBeforeFrame = 0;
	REQUIRE(!DrainUntilIdleOrClosed(ClientSocket, BytesReadBeforeFrame));
	REQUIRE(BytesReadBeforeFrame > 0);
	HttpServerModule->Tick(GetFramePastConnectionTimeout());

	int64 BytesReadAfterFrame = 0;
	CHECK(!DrainUntilIdleOrClosed(ClientSocket, BytesReadAfterFrame));
	CHECK(BytesReadAfterFrame > 0);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server keeps queued producer waits open past the write timeout", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	bool bSendFirstChunk = false;
	SECTION("Before the first chunk")
	{
		bSendFirstChunk = false;
	}
	SECTION("After a drained chunk")
	{
		bSendFirstChunk = true;
	}

	const FStreamingBody StreamingBody;
	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	StartServerWithHandler(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));
	const FHttpRouteHandle StreamHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	ON_SCOPE_EXIT{ HttpRouter->UnbindRoute(StreamHandle); };
	FSocket* ClientSocket = ConnectTestClient();
	const float KeepAliveTimeout = ServeFirstKeepAliveRequest(HttpServerModule, TickFrequency, ClientSocket);
	REQUIRE(KeepAliveTimeout > 0.0f);
	SendRequest(ClientSocket, StreamRequestText);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return StreamingBody.CapturedLiveness->IsValid(); });
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());

	FString Output;
	if (bSendFirstChunk)
	{
		StreamingBody.Queue->Enqueue(TArray<uint8>{ 'a' });
		TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
			Output += ReadAvailable(ClientSocket, 0.01f);
			return Output.Contains(TEXT("1\r\na\r\n"));
		});
		REQUIRE(Output.Contains(TEXT("1\r\na\r\n")));
		REQUIRE(StreamingBody.Queue->IsEmpty());
	}
	else
	{
		CHECK(ReadAvailable(ClientSocket, 0.01f).IsEmpty());
	}

	HttpServerModule->Tick(GetFramePastConnectionTimeout() + 1.0f);
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());
	REQUIRE(!StreamingBody.StreamingBodyComplete->Load());
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'b' });
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("1\r\nb\r\n"));
	});
	CHECK(Output.Contains(TEXT("1\r\nb\r\n")));
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	CHECK(!Output.Mid(HeaderEnd + 4).Contains(TEXT("0\r\n\r\n")));
	StreamingBody.StreamingBodyComplete->Store(true);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("0\r\n\r\n"));
	});
	CHECK(Output.EndsWith(TEXT("0\r\n\r\n")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server sends a queued response initial body before producer data", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	bool bHttp11 = true;
	SECTION("HTTP/1.1")
	{
		bHttp11 = true;
	}
	SECTION("HTTP/1.0")
	{
		bHttp11 = false;
	}
	const FStreamingBody StreamingBody;
	StartServerWithHandler(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([StreamingBody](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = EHttpServerResponseCodes::Ok;
		Response->HttpVersion = Request.HttpVersion;
		Response->Body.Add('i');
		Response->StreamingBodyQueue = StreamingBody.Queue;
		Response->StreamingBodyComplete = StreamingBody.StreamingBodyComplete;
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, bHttp11 ? TEXT("GET /stream_timeout_frame HTTP/1.1\r\nHost: localhost\r\n\r\n") : TEXT("GET /stream_timeout_frame HTTP/1.0\r\nHost: localhost\r\n\r\n"));
	FString Output;
	const FString InitialSuffix = bHttp11 ? TEXT("1\r\ni\r\n") : TEXT("\r\n\r\ni");
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.EndsWith(InitialSuffix);
	});
	REQUIRE(Output.EndsWith(InitialSuffix, ESearchCase::CaseSensitive));
	CHECK(Output.StartsWith(bHttp11 ? TEXT("HTTP/1.1 200") : TEXT("HTTP/1.0 200")));
	REQUIRE(!StreamingBody.StreamingBodyComplete->Load());
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'q' });
	StreamingBody.StreamingBodyComplete->Store(true);
	const FString FinalSuffix = bHttp11 ? TEXT("1\r\ni\r\n1\r\nq\r\n0\r\n\r\n") : TEXT("\r\n\r\niq");
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.EndsWith(FinalSuffix);
	});
	CHECK(Output.EndsWith(FinalSuffix, ESearchCase::CaseSensitive));
	if (!bHttp11)
	{
		CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server drains a healthy queued burst in one tick", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const FStreamingBody StreamingBody;
	StartServerWithHandler(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, StreamRequestText);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return StreamingBody.CapturedLiveness->IsValid(); });
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());

	FString ExpectedBody;
	for (int32 Index = 0; Index < 64; ++Index)
	{
		StreamingBody.Queue->Enqueue(TArray<uint8>());
		const uint8 Byte = static_cast<uint8>('a' + Index % 26);
		StreamingBody.Queue->Enqueue(TArray<uint8>{ Byte });
		ExpectedBody += FString::Printf(TEXT("1\r\n%c\r\n"), static_cast<TCHAR>(Byte));
	}
	StreamingBody.StreamingBodyComplete->Store(true);
	ExpectedBody += TEXT("0\r\n\r\n");
	HttpServerModule->Tick(0.0f);
	CHECK(StreamingBody.Queue->IsEmpty());
	FString Output;
	for (int32 Index = 0; Index < 100 && !Output.EndsWith(ExpectedBody); ++Index)
	{
		Output += ReadAvailable(ClientSocket, 0.01f);
	}
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.EndsWith(ExpectedBody, ESearchCase::CaseSensitive));
}

namespace DisconnectTestHelpers
{
	// The token is the only oracle once the client is gone, because `WaitForServerClose` probes the client end that these tests destroy.
	static FHttpRequestHandler MakeParkingHandler(const TSharedPtr<FHttpResultCallback>& StashedCallback, const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>>& CapturedLiveness, const TSharedPtr<bool>& bLivenessWasSet)
	{
		return FHttpRequestHandler::CreateLambda([StashedCallback, CapturedLiveness, bLivenessWasSet](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			*StashedCallback = OnComplete;

			*bLivenessWasSet = Request.ConnectionLiveness.IsSet();
			if (*bLivenessWasSet)
			{
				*CapturedLiveness = Request.ConnectionLiveness.GetValue();
			}

			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("")), TEXT("text/event-stream"));
			Response->Code = EHttpServerResponseCodes::Ok;
			Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			OnComplete(MoveTemp(Response));
			return true;
		});
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server expires the liveness token when an opted-in route's client disconnects", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace DisconnectTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();
	TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> CapturedLiveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	TSharedPtr<bool> bLivenessWasSet = MakeShared<bool>(false);

	FHttpRouteOptions RouteOptions;
	RouteOptions.bDetectClientDisconnect = true;

	StartServerWithHandler(FHttpPath(TEXT("/disconnect_optin")), EHttpServerRequestVerbs::VERB_GET, MakeParkingHandler(StashedCallback, CapturedLiveness, bLivenessWasSet), RouteOptions);

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ON_SCOPE_EXIT{ if (ClientSocket != nullptr) { SocketSubsystem->DestroySocket(ClientSocket); } };

	SendRequest(ClientSocket, TEXT("GET /disconnect_optin HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	REQUIRE(OpenOutput.Contains(TEXT("HTTP/1.1 200")));
	CHECK(*bLivenessWasSet);
	REQUIRE(CapturedLiveness->IsValid());

	// Nothing is written after this, so a failed write cannot reveal the departure and only the tick can.
	SocketSubsystem->DestroySocket(ClientSocket);
	ClientSocket = nullptr;

	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		return !CapturedLiveness->IsValid();
	});

	CHECK(!CapturedLiveness->IsValid());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server keeps a parked connection when the route did not opt in", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace DisconnectTestHelpers;

	TSharedPtr<FHttpResultCallback> StashedCallback = MakeShared<FHttpResultCallback>();
	TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> CapturedLiveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	TSharedPtr<bool> bLivenessWasSet = MakeShared<bool>(false);

	// No options, so the binding takes the three-argument overload every existing consumer already calls.
	StartServerWithHandler(FHttpPath(TEXT("/disconnect_default")), EHttpServerRequestVerbs::VERB_GET, MakeParkingHandler(StashedCallback, CapturedLiveness, bLivenessWasSet));

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ON_SCOPE_EXIT{ if (ClientSocket != nullptr) { SocketSubsystem->DestroySocket(ClientSocket); } };

	SendRequest(ClientSocket, TEXT("GET /disconnect_default HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString OpenOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		OpenOutput += ReadAvailable(ClientSocket, 0.01f);
		return OpenOutput.Contains(TEXT("\r\n\r\n")) && static_cast<bool>(*StashedCallback);
	});
	REQUIRE(static_cast<bool>(*StashedCallback));
	CHECK(*bLivenessWasSet);
	REQUIRE(CapturedLiveness->IsValid());

	SocketSubsystem->DestroySocket(ClientSocket);
	ClientSocket = nullptr;

	// Ticked well past what the opted-in route needs, so a pass is the absence of detection rather than an unresolved race.
	for (int32 Index = 0; Index < 120; ++Index)
	{
		HttpServerModule->Tick(TickFrequency);
		FPlatformProcess::Sleep(TickFrequency);
	}

	CHECK(CapturedLiveness->IsValid());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server survives reaping one connection while ticking another", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace DisconnectTestHelpers;

	// A parks on an opted-in route and loses its client, so a tick destroys it and the reap that follows removes it.
	TSharedPtr<FHttpResultCallback> ParkedCallback = MakeShared<FHttpResultCallback>();
	TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> ParkedLiveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	TSharedPtr<bool> bParkedLivenessSet = MakeShared<bool>(false);

	FHttpRouteOptions RouteOptions;
	RouteOptions.bDetectClientDisconnect = true;

	StartServerWithHandler(FHttpPath(TEXT("/nested_park")), EHttpServerRequestVerbs::VERB_GET, MakeParkingHandler(ParkedCallback, ParkedLiveness, bParkedLivenessSet), RouteOptions);

	// Destroying the parked connection inside the pump checks that removal waits until the outer connection walk finishes.
	TSharedPtr<int32> NestedPumpCount = MakeShared<int32>(0);
	TSharedPtr<bool> bParkedAliveAtPumpEntry = MakeShared<bool>(false);
	TSharedPtr<FSocket*> ParkedClientSlot = MakeShared<FSocket*>(nullptr);
	ISocketSubsystem* SubsystemCapture = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	FHttpServerModule* ModuleCapture = HttpServerModule;
	const float NestedTickFrequency = TickFrequency;
	FHttpRouteHandle NestedRoute = HttpRouter->BindRoute(FHttpPath(TEXT("/nested_pump")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([ModuleCapture, NestedPumpCount, NestedTickFrequency, ParkedLiveness, bParkedAliveAtPumpEntry, ParkedClientSlot, SubsystemCapture](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		// A is killed from in here, so it cannot have been reaped before the pump and the destroyed-but-unreaped interleave is forced rather than hoped for.
		*bParkedAliveAtPumpEntry = ParkedLiveness->IsValid();
		if (*ParkedClientSlot != nullptr)
		{
			SubsystemCapture->DestroySocket(*ParkedClientSlot);
			*ParkedClientSlot = nullptr;
		}

		for (int32 Index = 0; Index < 60 && ParkedLiveness->IsValid(); ++Index)
		{
			++(*NestedPumpCount);
			ModuleCapture->Tick(NestedTickFrequency);
			FPlatformProcess::Sleep(NestedTickFrequency);
		}

		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(NestedRoute.IsValid());
	ON_SCOPE_EXIT{ if (NestedRoute.IsValid()) { HttpRouter->UnbindRoute(NestedRoute); } };

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	*ParkedClientSlot = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(*ParkedClientSlot != nullptr);
	ON_SCOPE_EXIT
	{
		if (*ParkedClientSlot != nullptr)
		{
			SocketSubsystem->DestroySocket(*ParkedClientSlot);
			*ParkedClientSlot = nullptr;
		}
	};

	SendRequest(*ParkedClientSlot, TEXT("GET /nested_park HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString ParkedOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		ParkedOutput += ReadAvailable(*ParkedClientSlot, 0.01f);
		return static_cast<bool>(*ParkedCallback);
	});
	REQUIRE(static_cast<bool>(*ParkedCallback));
	REQUIRE(ParkedLiveness->IsValid());

	// A stays connected and parked, accepted before B, so the pool's accept order reaches it first.
	FSocket* PumpClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(PumpClient != nullptr);
	ON_SCOPE_EXIT{ if (PumpClient != nullptr) { SocketSubsystem->DestroySocket(PumpClient); } };

	SendRequest(PumpClient, TEXT("GET /nested_pump HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString PumpOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		PumpOutput += ReadAvailable(PumpClient, 0.01f);
		return PumpOutput.Contains(TEXT("ok"));
	});

	CHECK(*NestedPumpCount > 0);
	CHECK(PumpOutput.Contains(TEXT("ok")));

	// A was alive entering the pump and dead leaving it, so the nested tick is what destroyed it and the outer walk was mid-flight when it did.
	CHECK(*bParkedAliveAtPumpEntry);
	CHECK(!ParkedLiveness->IsValid());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server serves a second connection while a handler pumps the engine loop", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<bool> bSecondHandlerRan = MakeShared<bool>(false);
	TSharedPtr<bool> bSecondHandlerRanDuringPump = MakeShared<bool>(false);
	TSharedPtr<int32> PumpIterations = MakeShared<int32>(0);

	FHttpServerModule* ModuleCapture = HttpServerModule;
	const float NestedTickFrequency = TickFrequency;

	// Stands in for a tool that runs slow work and drives the module tick itself.
	StartServerWithHandler(FHttpPath(TEXT("/pumping")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([ModuleCapture, NestedTickFrequency, PumpIterations, bSecondHandlerRan, bSecondHandlerRanDuringPump](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		// Cleared here so a second connection served BEFORE this handler ran cannot satisfy the assertion below.
		*bSecondHandlerRan = false;

		for (int32 Index = 0; Index < 120; ++Index)
		{
			++(*PumpIterations);
			ModuleCapture->Tick(NestedTickFrequency);
			FPlatformProcess::Sleep(NestedTickFrequency);
		}

		// Sampling before return proves that the second connection was served while this handler was still running.
		*bSecondHandlerRanDuringPump = *bSecondHandlerRan;

		OnComplete(FHttpServerResponse::Create(FString(TEXT("pumped")), TEXT("text/plain")));
		return true;
	}));

	FHttpRouteHandle SecondRoute = HttpRouter->BindRoute(FHttpPath(TEXT("/served")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([bSecondHandlerRan](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bSecondHandlerRan = true;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("served")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(SecondRoute.IsValid());
	ON_SCOPE_EXIT{ if (SecondRoute.IsValid()) { HttpRouter->UnbindRoute(SecondRoute); } };

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	FSocket* PumpingClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(PumpingClient != nullptr);
	ON_SCOPE_EXIT{ if (PumpingClient != nullptr) { SocketSubsystem->DestroySocket(PumpingClient); } };

	FSocket* SecondClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(SecondClient != nullptr);
	ON_SCOPE_EXIT{ if (SecondClient != nullptr) { SocketSubsystem->DestroySocket(SecondClient); } };

	// Both requests must be on the wire before ticking so the nested pump can serve the second connection.
	SendRequest(PumpingClient, TEXT("GET /pumping HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	SendRequest(SecondClient, TEXT("GET /served HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString PumpingOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		PumpingOutput += ReadAvailable(PumpingClient, 0.01f);
		return PumpingOutput.Contains(TEXT("pumped"));
	});

	REQUIRE(*PumpIterations > 0);
	REQUIRE(PumpingOutput.Contains(TEXT("pumped")));

	FString SecondOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		SecondOutput += ReadAvailable(SecondClient, 0.01f);
		return SecondOutput.Contains(TEXT("served"));
	});
	CHECK(SecondOutput.Contains(TEXT("served")));

	// The point of the test: a handler pumping the loop must not starve another connection of service.
	CHECK(*bSecondHandlerRanDuringPump);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server survives a handler that binds a new port while ticking", HTTP_TAG)
{
	using namespace SseTestHelpers;

	TSharedPtr<bool> bRouterCreated = MakeShared<bool>(false);
	FHttpServerModule* ModuleCapture = HttpServerModule;
	const uint32 OtherPort = LocalHttpServerPort + 1;

	// Binding a fresh port inside this handler changes the listener map while the module is walking it.
	StartServerWithHandler(FHttpPath(TEXT("/new_listener")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([ModuleCapture, OtherPort, bRouterCreated](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bRouterCreated = ModuleCapture->GetHttpRouter(OtherPort).IsValid();

		OnComplete(FHttpServerResponse::Create(FString(TEXT("bound")), TEXT("text/plain")));
		return true;
	}));

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ON_SCOPE_EXIT{ if (ClientSocket != nullptr) { SocketSubsystem->DestroySocket(ClientSocket); } };

	SendRequest(ClientSocket, TEXT("GET /new_listener HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("bound"));
	});

	CHECK(*bRouterCreated);
	CHECK(Output.Contains(TEXT("bound")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server unwinds when a declining handler loses its connection", HTTP_TAG)
{
	using namespace SseTestHelpers;

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	TSharedPtr<FSocket*> ClientSlot = MakeShared<FSocket*>(nullptr);
	TSharedPtr<bool> bHandlerInvoked = MakeShared<bool>(false);
	TSharedPtr<bool> bLivenessValidAtEntry = MakeShared<bool>(false);
	TSharedPtr<bool> bDestroyedBeforeDecline = MakeShared<bool>(false);
	TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();

	FHttpServerModule* ModuleCapture = HttpServerModule;
	const float NestedTickFrequency = TickFrequency;

	FHttpRouteOptions RouteOptions;
	RouteOptions.bDetectClientDisconnect = true;

	// Declining after its own connection died is the one path `ProcessRequest`'s Destroyed check exists for, because an accepting handler breaks out of the loop before reaching it.
	StartServerWithHandler(FHttpPath(TEXT("/decline")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([SocketSubsystem, ClientSlot, bHandlerInvoked, bLivenessValidAtEntry, bDestroyedBeforeDecline, Liveness, ModuleCapture, NestedTickFrequency](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bHandlerInvoked = true;
		*Liveness = Request.ConnectionLiveness.Get(TWeakPtr<const FHttpConnectionLiveness>());

		// Without this an unstamped token reads as expired and the decline assertion below passes for the wrong reason.
		*bLivenessValidAtEntry = Liveness->IsValid();

		if (*ClientSlot != nullptr)
		{
			SocketSubsystem->DestroySocket(*ClientSlot);
			*ClientSlot = nullptr;
		}

		for (int32 Index = 0; Index < 60; ++Index)
		{
			ModuleCapture->Tick(NestedTickFrequency);
			FPlatformProcess::Sleep(NestedTickFrequency);
		}

		*bDestroyedBeforeDecline = !Liveness->IsValid();

		return false;
	}), RouteOptions);

	*ClientSlot = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(*ClientSlot != nullptr);
	ON_SCOPE_EXIT
	{
		if (*ClientSlot != nullptr)
		{
			SocketSubsystem->DestroySocket(*ClientSlot);
			*ClientSlot = nullptr;
		}
	};

	SendRequest(*ClientSlot, TEXT("GET /decline HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		return *bHandlerInvoked;
	});

	CHECK(*bHandlerInvoked);
	CHECK(*bLivenessValidAtEntry);

	// Without this the handler declined on a live connection, which the accepting path already covers.
	CHECK(*bDestroyedBeforeDecline);

	// Reaching here at all is the assertion: without the guard the decline path asserts the parked state.
	for (int32 Index = 0; Index < 10; ++Index)
	{
		HttpServerModule->Tick(TickFrequency);
	}
}

// These tests exercise the internal FHttpServerModule::TickListener API directly.
PRAGMA_DISABLE_INTERNAL_WARNINGS

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server explicit listener lifecycle keeps routes and serves both tick paths", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const uint32 OtherPort = LocalHttpServerPort + 1;
	const TSharedPtr<IHttpRouter> OtherRouter = HttpServerModule->GetHttpRouter(OtherPort);
	REQUIRE(OtherRouter.IsValid());
	HttpRouteHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/explicit-listener")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString(TEXT("explicit-listener")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(HttpRouteHandle.IsValid());
	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
	for (const bool bTickOnlyListener : { false, true })
	{
		REQUIRE(HttpServerModule->StartListener(LocalHttpServerPort) == HttpRouter);
		CHECK(HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
		CHECK(!HttpServerModule->IsListening(OtherPort, OtherRouter));
		CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, OtherRouter));
		FSocket* const Client = ConnectClient(SocketSubsystem, LocalHttpServerPort);
		REQUIRE(Client != nullptr);
		ON_SCOPE_EXIT { SocketSubsystem->DestroySocket(Client); };
		SendRequest(Client, TEXT("GET /explicit-listener HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
		FString Output;
		for (int32 Index = 0; Index < 600 && !Output.Contains(TEXT("explicit-listener")); ++Index)
		{
			if (bTickOnlyListener)
			{
				HttpServerModule->TickListener(LocalHttpServerPort, TickFrequency);
			}
			else
			{
				HttpServerModule->Tick(TickFrequency);
			}
			Output += ReadAvailable(Client, 0.01f);
		}
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(Output.Contains(TEXT("explicit-listener")));
		HttpServerModule->StopListener(LocalHttpServerPort);
		HttpServerModule->StopListener(LocalHttpServerPort);
		CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
		CHECK(HttpServerModule->GetHttpRouter(LocalHttpServerPort, true) == HttpRouter);
		CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
	}
	REQUIRE(HttpServerModule->StartListener(LocalHttpServerPort) == HttpRouter);
	HttpServerModule->StopAllListeners();
	CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
	HttpServerModule->StartAllListeners();
	CHECK(HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
	CHECK(HttpServerModule->IsListening(OtherPort, OtherRouter));
	CHECK(HttpServerModule->GetHttpRouter(LocalHttpServerPort, true) == HttpRouter);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server individual stop closes pending connections and permits late responses", HTTP_TAG)
{
	using namespace SseTestHelpers;
	bool bStopInsideHandler = false;
	bool bHandlerRan = false;
	TWeakPtr<const FHttpConnectionLiveness> ConnectionLiveness;
	FHttpResultCallback DeferredResponse;
	HttpRouteHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/stop-pending")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		bHandlerRan = true;
		CHECK(Request.ConnectionLiveness.IsSet());
		if (!Request.ConnectionLiveness.IsSet())
		{
			return false;
		}
		ConnectionLiveness = Request.ConnectionLiveness.GetValue();
		DeferredResponse = OnComplete;
		CHECK(ConnectionLiveness.IsValid());
		if (bStopInsideHandler)
		{
			HttpServerModule->StopListener(LocalHttpServerPort);
			CHECK(!ConnectionLiveness.IsValid());
			DeferredResponse(FHttpServerResponse::Ok());
		}
		return true;
	}));
	REQUIRE(HttpRouteHandle.IsValid());
	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	enum class EStopMode { AfterHandler, InsideHandler, AfterGlobalStop };
	for (const EStopMode StopMode : { EStopMode::AfterHandler, EStopMode::InsideHandler, EStopMode::AfterGlobalStop })
	{
		bStopInsideHandler = StopMode == EStopMode::InsideHandler;
		bHandlerRan = false;
		ConnectionLiveness.Reset();
		DeferredResponse = nullptr;
		REQUIRE(HttpServerModule->StartListener(LocalHttpServerPort) == HttpRouter);
		FSocket* const Client = ConnectClient(SocketSubsystem, LocalHttpServerPort);
		REQUIRE(Client != nullptr);
		ON_SCOPE_EXIT { SocketSubsystem->DestroySocket(Client); };
		SendRequest(Client, TEXT("GET /stop-pending HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		TickUntil(HttpServerModule, TickFrequency, 600, [&bHandlerRan]() { return bHandlerRan; });
		REQUIRE(bHandlerRan);
		if (!bStopInsideHandler)
		{
			if (StopMode == EStopMode::AfterGlobalStop)
			{
				HttpServerModule->StopAllListeners();
				CHECK(ConnectionLiveness.IsValid());
				CHECK(HttpServerModule->HasPendingListeners());
			}
			HttpServerModule->StopListener(LocalHttpServerPort);
		}
		CHECK(!ConnectionLiveness.IsValid());
		CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
		CHECK(!HttpServerModule->HasPendingListeners());
		REQUIRE(DeferredResponse);
		DeferredResponse(FHttpServerResponse::Ok());
		CHECK(WaitForServerClose(Client, HttpServerModule, TickFrequency, 60));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server TickListener serves only the selected port", HTTP_TAG)
{
	using namespace SseTestHelpers;

	const uint32 OtherPort = LocalHttpServerPort + 1;
	TSharedPtr<bool> bOtherHandlerRan = MakeShared<bool>(false);

	// Bound before the listeners start so both ports accept from the first tick.
	TSharedPtr<IHttpRouter> OtherRouter = HttpServerModule->GetHttpRouter(OtherPort);
	REQUIRE(OtherRouter.IsValid());
	FHttpRouteHandle OtherRoute = OtherRouter->BindRoute(FHttpPath(TEXT("/other")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([bOtherHandlerRan](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bOtherHandlerRan = true;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("other")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(OtherRoute.IsValid());
	ON_SCOPE_EXIT
	{
		OtherRouter->UnbindRoute(OtherRoute);
	};

	StartServerWithHandler(FHttpPath(TEXT("/selected")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		CHECK(IsInGameThread());
		OnComplete(FHttpServerResponse::Create(FString(TEXT("selected")), TEXT("text/plain")));
		return true;
	}));

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	FSocket* SelectedClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(SelectedClient != nullptr);
	ON_SCOPE_EXIT
	{
		if (SelectedClient != nullptr)
		{
			SocketSubsystem->DestroySocket(SelectedClient);
		}
	};

	FSocket* OtherClient = ConnectClient(SocketSubsystem, OtherPort);
	REQUIRE(OtherClient != nullptr);
	ON_SCOPE_EXIT
	{
		if (OtherClient != nullptr)
		{
			SocketSubsystem->DestroySocket(OtherClient);
		}
	};

	SendRequest(SelectedClient, TEXT("GET /selected HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	SendRequest(OtherClient, TEXT("GET /other HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	// A port with no listener is a no-op.
	HttpServerModule->TickListener(OtherPort + 1, TickFrequency);

	FString SelectedOutput;
	FString OtherOutput;
	for (int32 Index = 0; Index < 600 && !SelectedOutput.Contains(TEXT("selected")); ++Index)
	{
		HttpServerModule->TickListener(LocalHttpServerPort, TickFrequency);
		SelectedOutput += ReadAvailable(SelectedClient, 0.01f);
	}
	CHECK(SelectedOutput.Contains(TEXT("selected")));

	// Keep ticking only the selected port long enough that the other request would have been served by a module tick.
	for (int32 Index = 0; Index < 60; ++Index)
	{
		HttpServerModule->TickListener(LocalHttpServerPort, TickFrequency);
		OtherOutput += ReadAvailable(OtherClient, 0.01f);
	}
	CHECK(!*bOtherHandlerRan);
	CHECK(OtherOutput.IsEmpty());

	// The ordinary module tick still serves the port TickListener skipped.
	TickUntil(HttpServerModule, TickFrequency, 600, [&OtherOutput, OtherClient]()
	{
		OtherOutput += ReadAvailable(OtherClient, 0.01f);
		return OtherOutput.Contains(TEXT("other"));
	});
	CHECK(*bOtherHandlerRan);
	CHECK(OtherOutput.Contains(TEXT("other")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server TickListener nested in a handler serves its own port only", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const bool bStopDuringNestedTick = GENERATE(false, true);
	TWeakPtr<const FHttpConnectionLiveness> PumpingConnectionLiveness;

	const uint32 OtherPort = LocalHttpServerPort + 1;
	TSharedPtr<bool> bSecondHandlerRan = MakeShared<bool>(false);
	TSharedPtr<bool> bSecondHandlerRanDuringPump = MakeShared<bool>(false);
	TSharedPtr<bool> bOtherHandlerRan = MakeShared<bool>(false);
	TSharedPtr<bool> bOtherHandlerRanDuringPump = MakeShared<bool>(false);

	TSharedPtr<IHttpRouter> OtherRouter = HttpServerModule->GetHttpRouter(OtherPort);
	REQUIRE(OtherRouter.IsValid());
	FHttpRouteHandle OtherRoute = OtherRouter->BindRoute(FHttpPath(TEXT("/other")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([bOtherHandlerRan](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bOtherHandlerRan = true;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("other")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(OtherRoute.IsValid());
	ON_SCOPE_EXIT
	{
		OtherRouter->UnbindRoute(OtherRoute);
	};

	FHttpServerModule* ModuleCapture = HttpServerModule;
	const uint32 SelectedPort = LocalHttpServerPort;
	const float NestedTickFrequency = TickFrequency;

	// Stands in for a handler that opens a blocking UI loop and keeps only its own port serviced.
	StartServerWithHandler(FHttpPath(TEXT("/pumping")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([ModuleCapture, SelectedPort, NestedTickFrequency, bSecondHandlerRan, bSecondHandlerRanDuringPump, bOtherHandlerRan, bOtherHandlerRanDuringPump, bStopDuringNestedTick, &PumpingConnectionLiveness](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		CHECK(Request.ConnectionLiveness.IsSet());
		if (!Request.ConnectionLiveness.IsSet())
		{
			return false;
		}
		PumpingConnectionLiveness = Request.ConnectionLiveness.GetValue();
		// Cleared here so a second connection served BEFORE this handler ran cannot satisfy the assertion below.
		*bSecondHandlerRan = false;

		for (int32 Index = 0; Index < 120 && !*bSecondHandlerRan; ++Index)
		{
			ModuleCapture->TickListener(SelectedPort, NestedTickFrequency);
			FPlatformProcess::Sleep(NestedTickFrequency);
		}

		*bSecondHandlerRanDuringPump = *bSecondHandlerRan;
		*bOtherHandlerRanDuringPump = *bOtherHandlerRan;
		if (bStopDuringNestedTick)
		{
			CHECK(!PumpingConnectionLiveness.IsValid());
		}

		OnComplete(FHttpServerResponse::Create(FString(TEXT("pumped")), TEXT("text/plain")));
		return true;
	}));

	FHttpRouteHandle SecondRoute = HttpRouter->BindRoute(FHttpPath(TEXT("/served")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([bSecondHandlerRan, bStopDuringNestedTick, ModuleCapture, SelectedPort, &PumpingConnectionLiveness](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		*bSecondHandlerRan = true;
		if (bStopDuringNestedTick)
		{
			CHECK(PumpingConnectionLiveness.IsValid());
			CHECK(Request.ConnectionLiveness.IsSet());
			if (!PumpingConnectionLiveness.IsValid() || !Request.ConnectionLiveness.IsSet())
			{
				return false;
			}
			ModuleCapture->StopListener(SelectedPort);
			CHECK(!PumpingConnectionLiveness.IsValid());
			CHECK(!Request.ConnectionLiveness.GetValue().IsValid());
		}
		OnComplete(FHttpServerResponse::Create(FString(TEXT("served")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(SecondRoute.IsValid());
	ON_SCOPE_EXIT
	{
		if (SecondRoute.IsValid())
		{
			HttpRouter->UnbindRoute(SecondRoute);
		}
	};

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	FSocket* PumpingClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(PumpingClient != nullptr);
	ON_SCOPE_EXIT
	{
		if (PumpingClient != nullptr)
		{
			SocketSubsystem->DestroySocket(PumpingClient);
		}
	};

	FSocket* SecondClient = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(SecondClient != nullptr);
	ON_SCOPE_EXIT
	{
		if (SecondClient != nullptr)
		{
			SocketSubsystem->DestroySocket(SecondClient);
		}
	};

	FSocket* OtherClient = ConnectClient(SocketSubsystem, OtherPort);
	REQUIRE(OtherClient != nullptr);
	ON_SCOPE_EXIT
	{
		if (OtherClient != nullptr)
		{
			SocketSubsystem->DestroySocket(OtherClient);
		}
	};

	// All requests are on the wire before the first tick so the nested pump has both to choose from.
	SendRequest(PumpingClient, TEXT("GET /pumping HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	SendRequest(SecondClient, TEXT("GET /served HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	SendRequest(OtherClient, TEXT("GET /other HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	// The outer tick is selective too, so the other port is never ticked until the module tick below.
	FString PumpingOutput;
	for (int32 Index = 0; Index < 600 && (bStopDuringNestedTick ? !*bSecondHandlerRanDuringPump : !PumpingOutput.Contains(TEXT("pumped"))); ++Index)
	{
		HttpServerModule->TickListener(LocalHttpServerPort, TickFrequency);
		PumpingOutput += ReadAvailable(PumpingClient, 0.01f);
	}
	if (bStopDuringNestedTick)
	{
		CHECK(!HttpServerModule->IsListening(LocalHttpServerPort, HttpRouter));
		CHECK(WaitForServerClose(PumpingClient, HttpServerModule, TickFrequency, 60));
		CHECK(WaitForServerClose(SecondClient, HttpServerModule, TickFrequency, 60));
	}
	else
	{
		REQUIRE(PumpingOutput.Contains(TEXT("pumped")));
	}

	CHECK(*bSecondHandlerRanDuringPump);
	CHECK(!*bOtherHandlerRanDuringPump);

	FString OtherOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&OtherOutput, OtherClient]()
	{
		OtherOutput += ReadAvailable(OtherClient, 0.01f);
		return OtherOutput.Contains(TEXT("other"));
	});
	CHECK(OtherOutput.Contains(TEXT("other")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server response framing removes conflicting handler headers", HTTP_TAG)
{
	using namespace SseTestHelpers;
	bool bStreaming = true;
	bool bHttp10 = false;
	SECTION("HTTP/1.1 chunked")
	{
	}
	SECTION("HTTP/1.0 close-delimited")
	{
		bHttp10 = true;
	}
	SECTION("Content-Length")
	{
		bStreaming = false;
	}

	StartServerWithHandler(FHttpPath(TEXT("/framing_headers")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([bStreaming](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("abc")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("cOnTeNt-LeNgTh"), { TEXT("999") });
		Response->Headers.Add(TEXT("tRaNsFeR-EnCoDiNg"), { TEXT("gzip") });
		if (bStreaming)
		{
			Response->StreamingBodyQueue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
			Response->StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);
			Response->StreamingBodyQueue->Enqueue(TArray<uint8>{ 'd', 'e', 'f' });
			Response->StreamingBodyComplete->Store(true);
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, bHttp10 ? TEXT("GET /framing_headers HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n") : TEXT("GET /framing_headers HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
	FString Output;
	const FString ExpectedBody = bStreaming ? (bHttp10 ? TEXT("abcdef") : TEXT("3\r\nabc\r\n3\r\ndef\r\n0\r\n\r\n")) : TEXT("abc");
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\n")) && Output.EndsWith(ExpectedBody);
	});
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	const FString Headers = Output.Left(HeaderEnd).ToLower();
	CHECK(Output.Mid(HeaderEnd + 4).Equals(ExpectedBody, ESearchCase::CaseSensitive));
	if (bStreaming && !bHttp10)
	{
		CHECK((Headers + TEXT("\r\n")).Contains(TEXT("\r\ntransfer-encoding: chunked\r\n")));
		CHECK(!Headers.Contains(TEXT("gzip")));
		CHECK(!Headers.Contains(TEXT("content-length")));
	}
	else
	{
		CHECK(!Headers.Contains(TEXT("transfer-encoding")));
		if (bStreaming)
		{
			CHECK(!Headers.Contains(TEXT("content-length")));
		}
		else
		{
			CHECK((Headers + TEXT("\r\n")).Contains(TEXT("\r\ncontent-length: 3\r\n")));
		}
	}
	CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 600));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server HEAD responses suppress queued and callback bytes and permit connection reuse", HTTP_TAG)
{
	using namespace SseTestHelpers;
	bool bQueue = false;
	bool bCallbackStream = false;
	bool bHttp10 = false;
	bool bExplicitLength = false;
	bool bMetadataOnly = false;
	SECTION("Initial body")
	{
	}
	SECTION("Open queue")
	{
		bQueue = true;
	}
	SECTION("Callback stream")
	{
		bCallbackStream = true;
	}
	SECTION("Initial body with conflicting length")
	{
		bExplicitLength = true;
	}
	SECTION("Length metadata without a body")
	{
		bMetadataOnly = true;
	}
	SECTION("Open queue HTTP/1.0")
	{
		bQueue = true;
		bHttp10 = true;
	}

	const TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	const TSharedPtr<TAtomic<bool>> Complete = MakeShared<TAtomic<bool>>(false);
	FHttpResultCallback HeadCallback;
	StartServerWithHandler(FHttpPath(TEXT("/head_stream")), EHttpServerRequestVerbs::VERB_HEAD | EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		if (Request.Verb == EHttpServerRequestVerbs::VERB_GET)
		{
			OnComplete(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
			return true;
		}
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("head-body")), TEXT("text/plain"));
		if (bExplicitLength)
		{
			Response->Headers.Add(TEXT("Content-Length"), { TEXT("999") });
		}
		if (bMetadataOnly)
		{
			Response->Body.Empty();
			Response->Headers.Add(TEXT("Content-Length"), { TEXT("9") });
		}
		if (bQueue)
		{
			Queue->Enqueue(TArray<uint8>{ 'q', 'u', 'e', 'u', 'e', 'd' });
			Response->StreamingBodyQueue = Queue;
			Response->StreamingBodyComplete = Complete;
		}
		if (bCallbackStream)
		{
			Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
			HeadCallback = OnComplete;
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, bHttp10 ? TEXT("HEAD /head_stream HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n") : TEXT("HEAD /head_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\n"));
	});
	REQUIRE(Output.StartsWith(bHttp10 ? TEXT("HTTP/1.0 200") : TEXT("HTTP/1.1 200")));
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	CHECK(Output.Mid(HeaderEnd + 4).IsEmpty());
	if (!bQueue && !bCallbackStream)
	{
		CHECK(Output.Left(HeaderEnd + 2).Contains(TEXT("content-length: 9\r\n")));
	}
	else
	{
		CHECK(!Output.Left(HeaderEnd).Contains(TEXT("content-length")));
	}
	Queue->Enqueue(TArray<uint8>{ 'l', 'a', 't', 'e' });
	Complete->Store(true);
	if (bCallbackStream)
	{
		TUniquePtr<FHttpServerResponse> Continuation = FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain"));
		Continuation->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		HeadCallback(MoveTemp(Continuation));
	}
	SendRequest(ClientSocket, TEXT("GET /head_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString NextOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		NextOutput += ReadAvailable(ClientSocket, 0.01f);
		return NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(TEXT("HTTP/1.1 200")));
	const int32 NextHeaderEnd = NextOutput.Find(TEXT("\r\n\r\n"));
	REQUIRE(NextHeaderEnd != INDEX_NONE);
	CHECK(NextOutput.Mid(NextHeaderEnd + 4).Equals(TEXT("next"), ESearchCase::CaseSensitive));
	CHECK(!NextOutput.Contains(TEXT("late")));
	CHECK(!NextOutput.Contains(TEXT("queued")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server bodyless status responses suppress streaming bytes and preserve final response framing", HTTP_TAG)
{
	using namespace SseTestHelpers;
	EHttpServerResponseCodes ResponseCode = EHttpServerResponseCodes::NoContent;
	bool bLengthAllowed = false;
	SECTION("No Content")
	{
	}
	SECTION("Reset Content")
	{
		ResponseCode = EHttpServerResponseCodes::ResetContent;
		bLengthAllowed = true;
	}
	SECTION("Not Modified")
	{
		ResponseCode = EHttpServerResponseCodes::NotModified;
		bLengthAllowed = true;
	}
	SECTION("Continue")
	{
		ResponseCode = EHttpServerResponseCodes::Continue;
	}
	SECTION("Early Hints")
	{
		ResponseCode = static_cast<EHttpServerResponseCodes>(103);
	}

	const bool bInformational = static_cast<uint16>(ResponseCode) < 200;
	FHttpResultCallback FinalCallback;
	int32 Requests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/bodyless_status")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++Requests;
		if (Requests > 1)
		{
			OnComplete(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
			return true;
		}
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("forbidden")), TEXT("text/plain"));
		Response->Code = ResponseCode;
		Response->Headers.Add(TEXT("Content-Length"), { TEXT("4") });
		Response->Headers.Add(TEXT("Transfer-Encoding"), { TEXT("gzip") });
		Response->StreamingBodyQueue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
		Response->StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);
		Response->StreamingBodyQueue->Enqueue(TArray<uint8>{ 'q', 'u', 'e', 'u', 'e', 'd' });
		FinalCallback = OnComplete;
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("GET /bodyless_status HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("\r\n\r\n"));
	});
	REQUIRE(Output.StartsWith(FString::Printf(TEXT("HTTP/1.1 %d"), static_cast<int32>(ResponseCode))));
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	const FString Headers = Output.Left(HeaderEnd).ToLower();
	CHECK(!Headers.Contains(TEXT("transfer-encoding")));
	if (bLengthAllowed)
	{
		CHECK((Headers + TEXT("\r\n")).Contains(ResponseCode == EHttpServerResponseCodes::ResetContent ? TEXT("\r\ncontent-length: 0\r\n") : TEXT("\r\ncontent-length: 4\r\n")));
	}
	else
	{
		CHECK(!Headers.Contains(TEXT("content-length")));
	}
	CHECK(Output.Mid(HeaderEnd + 4).IsEmpty());
	if (bInformational)
	{
		FinalCallback(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
	}
	else
	{
		SendRequest(ClientSocket, TEXT("GET /bodyless_status HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	}
	FString NextOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		NextOutput += ReadAvailable(ClientSocket, 0.01f);
		return NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(TEXT("HTTP/1.1 200")));
	const int32 NextHeaderEnd = NextOutput.Find(TEXT("\r\n\r\n"));
	REQUIRE(NextHeaderEnd != INDEX_NONE);
	CHECK(NextOutput.Mid(NextHeaderEnd + 4).Equals(TEXT("next"), ESearchCase::CaseSensitive));
	CHECK(!NextOutput.Contains(TEXT("forbidden")));
	CHECK(!NextOutput.Contains(TEXT("queued")));
}

class FHttpConnectionCloseTestStream final : public IHttpConnectionStream
{
public:
	virtual EHttpConnectionStreamReadState PollRead(FTimespan WaitTime) override { return EHttpConnectionStreamReadState::DataAvailable; }
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead) override
	{
		static const ANSICHAR Request[] = "GET /close HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
		OutBytesRead = FMath::Min(BufferSize, static_cast<int32>(UE_ARRAY_COUNT(Request) - 1) - RequestBytesRead);
		FMemory::Memcpy(Data, Request + RequestBytesRead, OutBytesRead);
		RequestBytesRead += OutBytesRead;
		return true;
	}
	virtual bool Send(const uint8* Data, int32 Count, int32& OutBytesSent) override
	{
		ResponseBytes.Append(Data, Count);
		OutBytesSent = Count;
		return true;
	}
	virtual bool Flush() override
	{
		if (bAllowCloseFlush)
		{
			PendingSendSize = 0;
		}
		return true;
	}
	virtual int32 GetPendingSendSize() const override { return PendingSendSize; }
	virtual bool HasPeerClosed() override { return false; }
	virtual bool GetPeerAddress(FInternetAddr& OutAddress) const override { return false; }
	virtual bool IsSecure() const override { return true; }
	virtual void Close() override
	{
		bClosed = true;
		PendingSendSize = 1;
	}
	virtual void Abort() override { bAborted = true; }

	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	bool bAborted = false;
	bool bAllowCloseFlush = false;

private:
	int32 RequestBytesRead = 0;
	int32 PendingSendSize = 0;
};

TEST_CASE("Local http server keeps pending stream closure bytes when write shutdown is unsupported", HTTP_TAG)
{
	TUniquePtr<FHttpConnectionCloseTestStream> Stream = MakeUnique<FHttpConnectionCloseTestStream>();
	FHttpConnectionCloseTestStream* const ObservedStream = Stream.Get();
	const TSharedRef<FHttpRouter> Router = MakeShared<FHttpRouter>();
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString(TEXT("complete-response")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	const TSharedRef<FHttpConnection> Connection = MakeShared<FHttpConnection>(MoveTemp(Stream), Router, 0, 0);
	ON_SCOPE_EXIT
	{
		Connection->RequestDestroy(false);
	};

	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(ObservedStream->bClosed);
	CHECK(!ObservedStream->bAborted);
	const FUTF8ToTCHAR ResponseText(reinterpret_cast<const ANSICHAR*>(ObservedStream->ResponseBytes.GetData()), ObservedStream->ResponseBytes.Num());
	CHECK(FString(ResponseText.Length(), ResponseText.Get()).EndsWith(TEXT("\r\n\r\ncomplete-response"), ESearchCase::CaseSensitive));
	REQUIRE(ObservedStream->GetPendingSendSize() == 1);

	TUniquePtr<IHttpConnectionStream> ClosingStream = Connection->ReleaseStreamForLingeringClose();
	REQUIRE(ClosingStream.Get() == ObservedStream);
	CHECK(ClosingStream->Flush());
	CHECK(ClosingStream->GetPendingSendSize() == 1);
	ObservedStream->bAllowCloseFlush = true;
	CHECK(ClosingStream->Flush());
	CHECK(ClosingStream->GetPendingSendSize() == 0);
}

struct FHttpConnectionSendFailure
{
	int32 NativeError = 0;

	ESocketErrors GetError() const
	{
		return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->TranslateErrorCode(NativeError);
	}
};

class FHttpConnectionTestSocket : public FSocket
{
public:
	explicit FHttpConnectionTestSocket(FUniqueSocket InSocket)
		: FSocket(InSocket->GetSocketType(), InSocket->GetDescription(), InSocket->GetProtocol())
		, Socket(MoveTemp(InSocket))
	{
	}

	virtual ~FHttpConnectionTestSocket() override
	{
		if (OnDestroyed)
		{
			OnDestroyed();
		}
	}

	virtual bool Send(const uint8* Data, int32 Count, int32& BytesSent) override
	{
		// Loopback buffers can drain without a client read, so hold writes until the test releases them.
		if (bWritesBlocked || WriteBytesRemaining == 0)
		{
			BytesSent = 0;
			if (OnSendAttempt)
			{
				OnSendAttempt(Data, Count, 0, true);
			}
			return true;
		}
		const bool bSent = Socket->Send(Data, WriteBytesRemaining < 0 ? Count : FMath::Min(Count, WriteBytesRemaining), BytesSent);
		if (!bSent)
		{
#if PLATFORM_HAS_BSD_SOCKET_FEATURE_WINSOCKETS
			LastSendFailure->NativeError = WSAGetLastError();
#else
			LastSendFailure->NativeError = errno;
#endif
		}
		else
		{
			TotalBytesSent += BytesSent;
		}
		if (WriteBytesRemaining > 0 && BytesSent > 0)
		{
			WriteBytesRemaining -= BytesSent;
		}
		if (OnSendAttempt)
		{
			OnSendAttempt(Data, Count, BytesSent, bSent);
		}
		return bSent;
	}

	virtual bool Shutdown(ESocketShutdownMode Mode) override
	{
		const bool bResult = Socket->Shutdown(Mode);
		if (OnShutdown)
		{
			OnShutdown(Mode, bResult);
		}
		return bResult;
	}
	virtual bool Close() override { return Socket->Close(); }
	virtual bool Bind(const FInternetAddr& Address) override { return Socket->Bind(Address); }
	virtual bool Connect(const FInternetAddr& Address) override { return Socket->Connect(Address); }
	virtual bool Listen(int32 MaxBacklog) override { return Socket->Listen(MaxBacklog); }
	virtual bool WaitForPendingConnection(bool& bHasPendingConnection, const FTimespan& WaitTime) override { return Socket->WaitForPendingConnection(bHasPendingConnection, WaitTime); }
	virtual bool HasPendingData(uint32& PendingDataSize) override { return Socket->HasPendingData(PendingDataSize); }
	virtual FSocket* Accept(const FString& Description) override { return Socket->Accept(Description); }
	virtual FSocket* Accept(FInternetAddr& Address, const FString& Description) override { return Socket->Accept(Address, Description); }
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& BytesRead, ESocketReceiveFlags::Type Flags = ESocketReceiveFlags::None) override
	{
		if (Flags == ESocketReceiveFlags::None && MinimumReadSize > 0)
		{
			uint32 PendingBytes = 0;
			if (!Socket->HasPendingData(PendingBytes) || PendingBytes < static_cast<uint32>(MinimumReadSize))
			{
				BytesRead = 0;
				return true;
			}
		}
		const bool bRead = Socket->Recv(Data, FMath::Min(BufferSize, MaximumReadSize), BytesRead, Flags);
		if (bRead && BytesRead > 0 && Flags == ESocketReceiveFlags::None)
		{
			MinimumReadSize = 0;
			if (ReceiveSizes)
			{
				ReceiveSizes->Add(BytesRead);
			}
		}
		return bRead;
	}
	virtual bool Wait(ESocketWaitConditions::Type Condition, FTimespan WaitTime) override { return Socket->Wait(Condition, WaitTime); }
	virtual ESocketConnectionState GetConnectionState() override { return Socket->GetConnectionState(); }
	virtual void GetAddress(FInternetAddr& Address) override { Socket->GetAddress(Address); }
	virtual bool GetPeerAddress(FInternetAddr& Address) override { return Socket->GetPeerAddress(Address); }
	virtual bool SetNonBlocking(bool bIsNonBlocking = true) override { return Socket->SetNonBlocking(bIsNonBlocking); }
	virtual bool SetBroadcast(bool bAllowBroadcast = true) override { return Socket->SetBroadcast(bAllowBroadcast); }
	virtual bool SetNoDelay(bool bIsNoDelay = true) override { return Socket->SetNoDelay(bIsNoDelay); }
	virtual bool SetSendFlags(ESocketSendFlags Flags) override { return Socket->SetSendFlags(Flags); }
	virtual bool ClearSendFlags(ESocketSendFlags Flags) override { return Socket->ClearSendFlags(Flags); }
	virtual bool JoinMulticastGroup(const FInternetAddr& GroupAddress) override { return Socket->JoinMulticastGroup(GroupAddress); }
	virtual bool JoinMulticastGroup(const FInternetAddr& GroupAddress, const FInternetAddr& InterfaceAddress) override { return Socket->JoinMulticastGroup(GroupAddress, InterfaceAddress); }
	virtual bool LeaveMulticastGroup(const FInternetAddr& GroupAddress) override { return Socket->LeaveMulticastGroup(GroupAddress); }
	virtual bool LeaveMulticastGroup(const FInternetAddr& GroupAddress, const FInternetAddr& InterfaceAddress) override { return Socket->LeaveMulticastGroup(GroupAddress, InterfaceAddress); }
	virtual bool SetMulticastLoopback(bool bLoopback) override { return Socket->SetMulticastLoopback(bLoopback); }
	virtual bool SetMulticastTtl(uint8 TimeToLive) override { return Socket->SetMulticastTtl(TimeToLive); }
	virtual bool SetMulticastInterface(const FInternetAddr& InterfaceAddress) override { return Socket->SetMulticastInterface(InterfaceAddress); }
	virtual bool SetReuseAddr(bool bAllowReuse = true) override { return Socket->SetReuseAddr(bAllowReuse); }
	virtual bool SetLinger(bool bShouldLinger = true, int32 Timeout = 0) override { return Socket->SetLinger(bShouldLinger, Timeout); }
	virtual bool SetRecvErr(bool bUseErrorQueue = true) override { return Socket->SetRecvErr(bUseErrorQueue); }
	virtual bool SetSendBufferSize(int32 Size, int32& NewSize) override { return Socket->SetSendBufferSize(Size, NewSize); }
	virtual bool SetReceiveBufferSize(int32 Size, int32& NewSize) override { return Socket->SetReceiveBufferSize(Size, NewSize); }
	virtual int32 GetPortNo() override { return Socket->GetPortNo(); }

	bool bWritesBlocked = false;
	int64 TotalBytesSent = 0;
	// Shared because the connection destroys this socket on the terminal error that a test wants to inspect.
	const TSharedRef<FHttpConnectionSendFailure> LastSendFailure = MakeShared<FHttpConnectionSendFailure>();
	int32 WriteBytesRemaining = -1;
	int32 MaximumReadSize = MAX_int32;
	int32 MinimumReadSize = 0;
	TArray<int32>* ReceiveSizes = nullptr;
	TFunction<void(const uint8*, int32, int32, bool)> OnSendAttempt;
	TFunction<void(ESocketShutdownMode, bool)> OnShutdown;
	TFunction<void()> OnDestroyed;

private:
	FUniqueSocket Socket;
};

class FHttpConnectionFixture
{
public:
	FHttpConnectionFixture()
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		REQUIRE(SocketSubsystem != nullptr);
		FUniqueSocket Listener = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("HttpConnectionTestListener"));
		REQUIRE(Listener.IsValid());
		TSharedRef<FInternetAddr> Address = SocketSubsystem->CreateInternetAddr();
		Address->SetIp(0x7F000001);
		Address->SetPort(0);
		REQUIRE(Listener->Bind(*Address));
		REQUIRE(Listener->Listen(1));
		Listener->GetAddress(*Address);
		REQUIRE(Address->GetPort() != 0);
		ClientSocket = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("HttpConnectionTestClient"));
		REQUIRE(ClientSocket.IsValid());
		REQUIRE(ClientSocket->Connect(*Address));
		bool bHasPendingConnection = false;
		REQUIRE(Listener->WaitForPendingConnection(bHasPendingConnection, FTimespan::FromSeconds(2.0)));
		REQUIRE(bHasPendingConnection);
		FUniqueSocket AcceptedSocket(Listener->Accept(TEXT("HttpConnectionTestServer")), FSocketDeleter(SocketSubsystem));
		REQUIRE(AcceptedSocket.IsValid());
		REQUIRE(AcceptedSocket->SetNonBlocking(true));
		REQUIRE(ClientSocket->SetNonBlocking(true));
		Router = MakeShared<FHttpRouter>();
		ServerSocket = new FHttpConnectionTestSocket(MoveTemp(AcceptedSocket));
		LastSendFailure = ServerSocket->LastSendFailure;
		Connection = MakeShared<FHttpConnection>(ServerSocket, Router, 0, 0);
	}

	~FHttpConnectionFixture()
	{
		Connection->RequestDestroy(false);
	}

	void BlockSocketWrites()
	{
		ServerSocket->bWritesBlocked = true;
	}

	void ReadResponse(FString& Output)
	{
		if (Connection->GetState() != EHttpConnectionState::Destroyed)
		{
			ServerSocket->bWritesBlocked = false;
		}
		Output += SseTestHelpers::ReadAvailable(ClientSocket.Get(), 0.001f);
	}

	template <typename PredicateType>
	void TickUntil(PredicateType&& Predicate)
	{
		for (int32 Index = 0; Index < 600 && !Predicate(); ++Index)
		{
			if (Connection->GetState() != EHttpConnectionState::Destroyed)
			{
				Connection->Tick(0.0f);
			}
			FPlatformProcess::Sleep(0.001f);
		}
	}

	static bool IsTerminalSendError(ESocketErrors Error)
	{
		return Error != SE_NO_ERROR && Error != SE_EWOULDBLOCK && Error != SE_TRY_AGAIN;
	}

	bool WaitForServerReadableBytes(int32 ExpectedBytes, double TimeoutSeconds = 2.0) const
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		uint32 PendingBytes = 0;
		while (FPlatformTime::Seconds() < Deadline)
		{
			if (ServerSocket->HasPendingData(PendingBytes) && PendingBytes >= static_cast<uint32>(ExpectedBytes))
			{
				return true;
			}
			ServerSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(1));
		}
		return ServerSocket->HasPendingData(PendingBytes) && PendingBytes >= static_cast<uint32>(ExpectedBytes);
	}

	FUniqueSocket ClientSocket;
	FHttpConnectionTestSocket* ServerSocket = nullptr;
	TSharedPtr<FHttpConnectionSendFailure> LastSendFailure;
	TSharedPtr<FHttpRouter> Router;
	TSharedPtr<FHttpConnection> Connection;
};

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server can close immediately instead of draining", HTTP_TAG)
{
	const bool bClosingEnabled = GENERATE(true, false);
	CAPTURE(bClosingEnabled);
	FScopedCVar<bool> ClosingEnabled(TEXT("HTTPServer.ClosingEnabled"), bClosingEnabled);
	Connection->RequestDestroy(true);
	CHECK(Connection->GetState() == (bClosingEnabled ? EHttpConnectionState::Closing : EHttpConnectionState::Destroyed));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server closes a stalled response write in the frame its timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	bool bCompleteProducer = false;
	SECTION("Open producer")
	{
		bCompleteProducer = false;
	}
	SECTION("Completed producer")
	{
		bCompleteProducer = true;
	}

	const FStreamingBody StreamingBody;
	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	const FHttpRouteHandle KeepAliveHandle = Router->BindRoute(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));
	REQUIRE(KeepAliveHandle.IsValid());
	const FHttpRouteHandle StreamHandle = Router->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	REQUIRE(StreamHandle.IsValid());
	ON_SCOPE_EXIT{ Router->UnbindRoute(StreamHandle); };

	SendRequest(ClientSocket.Get(), KeepAliveRequestText);
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Output.Contains(TEXT("keep-alive-body"));
	});
	REQUIRE(Output.Contains(TEXT("keep-alive-body")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);

	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'a' });
	SendRequest(ClientSocket.Get(), StreamRequestText);
	TickUntil([&]() {
		ReadResponse(Output);
		return Output.Contains(TEXT("\r\n1\r\na\r\n"));
	});
	REQUIRE(Output.Contains(TEXT("\r\n1\r\na\r\n")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	REQUIRE(!StreamingBody.StreamingBodyComplete->Load());

	// Native acknowledgements can reopen a full send buffer before the long frame, so the fixture holds this write stall.
	BlockSocketWrites();
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'b' });
	Connection->Tick(0.0f);
	REQUIRE(StreamingBody.Queue->IsEmpty());
	if (bCompleteProducer)
	{
		StreamingBody.StreamingBodyComplete->Store(true);
	}
	REQUIRE(Liveness->IsValid());
	Connection->Tick(GetFramePastConnectionTimeout());
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(!Liveness->IsValid());
	CHECK(!IsTerminalSendError(LastSendFailure->GetError()));

	// Checking client closure before another tick detects delayed socket cleanup.
	int64 BytesRead = 0;
	CHECK(DrainUntilIdleOrClosed(ClientSocket.Get(), BytesRead));
	CHECK(BytesRead == 0);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server holds archive reads while writes to a non-reading client stall", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;
	using namespace SseTestHelpers;

	static constexpr int64 ArchiveSize = 1024LL * 1024 * 1024;

	TSharedPtr<FPatternArchive> Archive;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/archive")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&Archive](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Archive = MakeShared<FPatternArchive>(ArchiveSize);
		OnComplete(FHttpServerResponse::Create(Archive.ToSharedRef(), TEXT("application/octet-stream")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /archive HTTP/1.1\r\nHost: localhost\r\n\r\n"));

	TickUntil([&]() { return LastSendFailure->GetError() == SE_EWOULDBLOCK || LastSendFailure->GetError() == SE_TRY_AGAIN; });
	REQUIRE((LastSendFailure->GetError() == SE_EWOULDBLOCK || LastSendFailure->GetError() == SE_TRY_AGAIN));
	REQUIRE(Archive.IsValid());
	CHECK(Archive->Tell() > 0);
	CHECK(Archive->Tell() <= ServerSocket->TotalBytesSent + 64 * 1024);
	CHECK(Archive->LargestRead <= 64 * 1024);

	// Acknowledgements that arrive after a would-block can reopen the native buffers, so the test holds the stall itself.
	BlockSocketWrites();
	const int64 StalledTell = Archive->Tell();
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Connection->Tick(0.0f);
	}
	CHECK(Archive->Tell() == StalledTell);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	REQUIRE(Archive.GetSharedReferenceCount() > 1);

	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);
	ServerSocket->bWritesBlocked = false;
	ClientSocket.Reset();
	TickUntil([&]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(IsTerminalSendError(LastSendFailure->GetError()));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server preserves half-closed queued responses and detects failed writes", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	bool bDetectClientDisconnect = true;
	bool bHalfCloseClient = false;
	SECTION("Client closes with opt-in")
	{
		bDetectClientDisconnect = true;
	}
	SECTION("Client half-closes with opt-in")
	{
		bHalfCloseClient = true;
	}
	SECTION("Client closes without opt-in")
	{
		bDetectClientDisconnect = false;
	}
	SECTION("Client half-closes without opt-in")
	{
		bDetectClientDisconnect = false;
		bHalfCloseClient = true;
	}

	const FStreamingBody StreamingBody;
	FHttpRouteOptions RouteOptions;
	RouteOptions.bDetectClientDisconnect = bDetectClientDisconnect;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody), RouteOptions);
	REQUIRE(Route.IsValid());
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'a' });
	SendRequest(ClientSocket.Get(), StreamRequestText);
	FString Output;
	TickUntil([&]() {
		Output += ReadAvailable(ClientSocket.Get(), 0.01f);
		return Output.Contains(TEXT("1\r\na\r\n"));
	});
	REQUIRE(Output.Contains(TEXT("1\r\na\r\n")));
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());
	REQUIRE(!StreamingBody.StreamingBodyComplete->Load());
	REQUIRE(StreamingBody.Queue->IsEmpty());
	if (bHalfCloseClient)
	{
		REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	}
	else
	{
		ClientSocket.Reset();
	}

	// Zero-length ticks keep timeout expiry out of this disconnect check.
	Connection->Tick(0.0f);
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	if (bHalfCloseClient)
	{
		StreamingBody.Queue->Enqueue(TArray<uint8>{ 'b' });
		StreamingBody.StreamingBodyComplete->Store(true);
		TickUntil([&]() {
			Output += ReadAvailable(ClientSocket.Get(), 0.01f);
			return Output.EndsWith(TEXT("1\r\nb\r\n0\r\n\r\n"));
		});
		REQUIRE(Output.EndsWith(TEXT("1\r\na\r\n1\r\nb\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
		const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
		REQUIRE(HeaderEnd != INDEX_NONE);
		CHECK(Output.Mid(HeaderEnd + 4).Equals(TEXT("1\r\na\r\n1\r\nb\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
		CHECK(!IsTerminalSendError(LastSendFailure->GetError()));
	}
	else
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);
		TickUntil([&]() {
			if (StreamingBody.Queue->IsEmpty())
			{
				StreamingBody.Queue->Enqueue(TArray<uint8>{ 'b' });
			}
			return Connection->GetState() == EHttpConnectionState::Destroyed;
		});
		REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
		CHECK(IsTerminalSendError(LastSendFailure->GetError()));
		CHECK(!StreamingBody.CapturedLiveness->IsValid());
	}
}

#if PLATFORM_LINUX
namespace SigPipeTestHelpers
{
	static const TCHAR* const ChildParameter = TEXT("http_server_sigpipe_child=");
	static const TCHAR* const ChildDoneMarker = TEXT("HttpServerSigPipeChildDone");
	static constexpr double ChildTimeoutSeconds = 120.0;

	static bool IsChildProcess()
	{
		bool bChild = false;
		FParse::Bool(FCommandLine::Get(), ChildParameter, bChild);
		return bChild;
	}

	static bool IsSigPipeDefaultAndUnblocked()
	{
		struct sigaction Action = {};
		sigset_t Blocked;
		sigemptyset(&Blocked);
		return sigaction(SIGPIPE, nullptr, &Action) == 0 && (Action.sa_flags & SA_SIGINFO) == 0 && Action.sa_handler == SIG_DFL && pthread_sigmask(SIG_BLOCK, nullptr, &Blocked) == 0 && sigismember(&Blocked, SIGPIPE) == 0;
	}

	// An ignored disposition survives exec, so the child sets its own instead of inheriting one that would hide the signal.
	static bool SetSigPipeDefaultAndUnblocked()
	{
		struct sigaction Action = {};
		Action.sa_handler = SIG_DFL;
		sigemptyset(&Action.sa_mask);
		sigset_t SigPipe;
		sigemptyset(&SigPipe);
		sigaddset(&SigPipe, SIGPIPE);
		return sigaction(SIGPIPE, &Action, nullptr) == 0 && pthread_sigmask(SIG_UNBLOCK, &SigPipe, nullptr) == 0 && IsSigPipeDefaultAndUnblocked();
	}
}

TEST_CASE("Local http server survives sends to a closed connection with default SIGPIPE", HTTP_TAG "[SigPipe]")
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;
	using namespace SigPipeTestHelpers;

	if (!IsChildProcess())
	{
		// The child owns the signal policy change, and a signal death ends only the child.
		void* ReadPipe = nullptr;
		void* WritePipe = nullptr;
		REQUIRE(FPlatformProcess::CreatePipe(ReadPipe, WritePipe));
		ON_SCOPE_EXIT{ FPlatformProcess::ClosePipe(ReadPipe, WritePipe); };
		const FString Parameters = FString::Printf(TEXT("[SigPipe] --extra-args -%strue"), ChildParameter);
		uint32 ChildProcessId = 0;
		FProcHandle Child = FPlatformProcess::CreateProc(FPlatformProcess::ExecutablePath(), *Parameters, false, true, true, &ChildProcessId, 0, nullptr, WritePipe);
		REQUIRE(Child.IsValid());
		FString ChildOutput;
		bool bTimedOut = false;
		const double StartSeconds = FPlatformTime::Seconds();
		while (FPlatformProcess::IsProcRunning(Child))
		{
			ChildOutput += FPlatformProcess::ReadPipe(ReadPipe);
			if (FPlatformTime::Seconds() - StartSeconds > ChildTimeoutSeconds)
			{
				bTimedOut = true;
				// An inherited signal policy can block or ignore SIGTERM, so timeout cleanup uses SIGKILL.
				CHECK((kill(static_cast<pid_t>(ChildProcessId), SIGKILL) == 0 || errno == ESRCH));
				break;
			}
			FPlatformProcess::Sleep(0.01f);
		}
		FPlatformProcess::WaitForProc(Child);
		FString RemainingOutput = FPlatformProcess::ReadPipe(ReadPipe);
		while (!RemainingOutput.IsEmpty())
		{
			ChildOutput += RemainingOutput;
			RemainingOutput = FPlatformProcess::ReadPipe(ReadPipe);
		}
		int32 ReturnCode = -1;
		const bool bExited = FPlatformProcess::GetProcReturnCode(Child, &ReturnCode);
		FPlatformProcess::CloseProc(Child);
		INFO(ChildOutput);
		CHECK(!bTimedOut);
		CHECK(bExited);
		CHECK(ReturnCode == 0);
		CHECK(ChildOutput.Contains(FString::Printf(TEXT("%s peer "), ChildDoneMarker)));
		CHECK(ChildOutput.Contains(FString::Printf(TEXT("%s local native=%d"), ChildDoneMarker, EPIPE)));
		return;
	}

	bool bPeerCloses = true;
	SECTION("Peer closes")
	{
		bPeerCloses = true;
	}
	SECTION("Server shuts down its write side")
	{
		bPeerCloses = false;
	}

	REQUIRE(SetSigPipeDefaultAndUnblocked());
	FHttpConnectionFixture Fixture;
	const FStreamingBody StreamingBody;
	const FHttpRouteHandle Route = Fixture.Router->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	REQUIRE(Route.IsValid());
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'a' });
	SendRequest(Fixture.ClientSocket.Get(), StreamRequestText);
	FString Output;
	Fixture.TickUntil([&]() {
		Output += ReadAvailable(Fixture.ClientSocket.Get(), 0.01f);
		return Output.Contains(TEXT("1\r\na\r\n"));
	});
	REQUIRE(Output.Contains(TEXT("1\r\na\r\n")));
	REQUIRE(Fixture.Connection->GetState() == EHttpConnectionState::Writing);
	if (bPeerCloses)
	{
		Fixture.ClientSocket.Reset();
	}
	else
	{
		// Sends after a local write shutdown fail with EPIPE at once, whereas a peer reset can surface as ECONNRESET instead.
		REQUIRE(Fixture.ServerSocket->Shutdown(ESocketShutdownMode::Write));
	}
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnectionResponseWriteContext, ELogVerbosity::Fatal);
		Fixture.TickUntil([&]() {
			if (StreamingBody.Queue->IsEmpty())
			{
				StreamingBody.Queue->Enqueue(TArray<uint8>{ 'b' });
			}
			return Fixture.Connection->GetState() == EHttpConnectionState::Destroyed;
		});
	}
	REQUIRE(Fixture.Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(!StreamingBody.CapturedLiveness->IsValid());
	CHECK(FHttpConnectionFixture::IsTerminalSendError(Fixture.LastSendFailure->GetError()));
	if (!bPeerCloses)
	{
		CHECK(Fixture.LastSendFailure->NativeError == EPIPE);
	}
	CHECK(IsSigPipeDefaultAndUnblocked());
	FPlatformMisc::LocalPrint(*FString::Printf(TEXT("%s %s native=%d\n"), ChildDoneMarker, bPeerCloses ? TEXT("peer") : TEXT("local"), Fixture.LastSendFailure->NativeError));
}
#endif

namespace RequestOctetTestHelpers
{
	static void SendOctets(FSocket* Socket, const TArray<uint8>& Octets)
	{
		int32 Offset = 0;
		const double Deadline = FPlatformTime::Seconds() + 5.0;
		while (Offset < Octets.Num() && FPlatformTime::Seconds() < Deadline)
		{
			int32 BytesSent = 0;
			if (!Socket->Send(Octets.GetData() + Offset, Octets.Num() - Offset, BytesSent))
			{
				const ESocketErrors Error = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLastErrorCode();
				REQUIRE((Error == SE_EWOULDBLOCK || Error == SE_TRY_AGAIN));
			}
			if (BytesSent > 0)
			{
				Offset += BytesSent;
			}
			else
			{
				FPlatformProcess::Sleep(0.001f);
			}
		}
		REQUIRE(Offset == Octets.Num());
	}

	/** Builds request octets from ASCII text, with each `Octets` entry replacing one '#' placeholder. */
	static TArray<uint8> MakeRequestOctets(const ANSICHAR* Text, std::initializer_list<uint8> Octets)
	{
		TArray<uint8> Result;
		const uint8* Next = Octets.begin();
		for (const ANSICHAR* Character = Text; *Character; ++Character)
		{
			if (*Character == '#' && Next != Octets.end())
			{
				Result.Add(*Next++);
			}
			else
			{
				Result.Add(static_cast<uint8>(*Character));
			}
		}
		return Result;
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server suppresses malformed HEAD response content across header receive boundaries", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	const bool bHead = GENERATE(false, true);
	const bool bLeadingEmptyLine = GENERATE(false, true);
	const bool bBytewise = GENERATE(false, true);
	const int32 MalformedFieldIndex = GENERATE(0, 1, 2);
	const TCHAR* MalformedFields[] = { TEXT("X-Test: a#b\r\n\r\n"), TEXT("X-Test: a\rb"), TEXT("X-Test: a\n") };
	CAPTURE(bHead, bLeadingEmptyLine, bBytewise, MalformedFieldIndex);

	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/head_validation")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendOctets(ClientSocket.Get(), MakeRequestOctets("HEAD /head_validation HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));
	FString InitialOutput;
	TickUntil([&]() {
		ReadResponse(InitialOutput);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && InitialOutput.Contains(TEXT("\r\n\r\n"));
	});
	REQUIRE(HandledRequests == 1);
	REQUIRE(InitialOutput.StartsWith(TEXT("HTTP/1.1 200 ")));
	REQUIRE(InitialOutput.Find(TEXT("\r\n\r\n")) == InitialOutput.Len() - 4);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);

	const FString RequestText = FString::Printf(TEXT("%s%s /head_validation HTTP/1.1\r\nHost: localhost\r\n%s"), bLeadingEmptyLine ? TEXT("\r\n") : TEXT(""), bHead ? TEXT("HEAD") : TEXT("GET"), MalformedFields[MalformedFieldIndex]);
	const FTCHARToUTF8 RequestUtf8(*RequestText);
	const TArray<uint8> RequestBytes = MakeRequestOctets(RequestUtf8.Get(), { 0 });
	ServerSocket->MaximumReadSize = bBytewise ? 1 : MAX_int32;
	ServerSocket->MinimumReadSize = bBytewise ? 0 : RequestBytes.Num();
	SendOctets(ClientSocket.Get(), RequestBytes);
	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(TEXT("HTTP/1.1 400 ")));
	CHECK(HandledRequests == 1);
	CHECK((ResponseBytes.Num() == BodyStart) == bHead);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server validates unknown method request headers before selecting the error status", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	struct FUnknownMethodCase
	{
		const ANSICHAR* Request;
		const TCHAR* ExpectedStatus;
	};
	const FUnknownMethodCase Cases[] = {
		{ "BREW /unknown HTTP/1.1\r\n\r\n", TEXT("HTTP/1.1 400 ") },
		{ "BREW /unknown HTTP/1.1\r\nHost: localhost\r\nHost: localhost\r\n\r\n", TEXT("HTTP/1.1 400 ") },
		{ "BREW /unknown HTTP/1.1\r\nHost: invalid host\r\n\r\n", TEXT("HTTP/1.1 400 ") },
		{ "BREW /unknown HTTP/1.1\r\nHost: localhost\r\nContent-Length: invalid\r\n\r\n", TEXT("HTTP/1.1 400 ") },
		{ "BREW /unknown HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n", TEXT("HTTP/1.1 400 ") },
		{ "BREW /unknown HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n", TEXT("HTTP/1.1 501 ") },
		{ "BREW /unknown HTTP/2.0\r\nHost: localhost\r\n\r\n", TEXT("HTTP/1.1 505 ") },
	};
	const int32 CaseIndex = GENERATE(0, 1, 2, 3, 4, 5, 6);
	CAPTURE(CaseIndex);
	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/unknown")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendOctets(ClientSocket.Get(), MakeRequestOctets(Cases[CaseIndex].Request, {}));
	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(Cases[CaseIndex].ExpectedStatus));
	CHECK(HandledRequests == 0);
}

TEST_CASE("Local http server sends 100 Continue after chunk framing without content", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	const int32 PrefixIndex = GENERATE(0, 1, 2, 3);
	const bool bPartialInterimWrite = GENERATE(false, true);
	const bool bBytewiseBody = GENERATE(false, true);
	CAPTURE(PrefixIndex, bPartialInterimWrite, bBytewiseBody);
	const TCHAR* Prefixes[] = { TEXT("7\r\n"), TEXT("7;name=value\r\n"), TEXT("7"), TEXT("7;name=\"") };
	const TCHAR* Remainders[] = { TEXT("payload\r\n0\r\n\r\n"), TEXT("payload\r\n0\r\n\r\n"), TEXT("\r\npayload\r\n0\r\n\r\n"), TEXT("value\"\r\npayload\r\n0\r\n\r\n") };
	TArray<int32> ReceiveSizes;
	FHttpConnectionFixture Fixture;
	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Fixture.Router->BindRoute(FHttpPath(TEXT("/framing_expect")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(TArray<uint8>(Request.Body), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	const FString Prefix = FString(TEXT("POST /framing_expect HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nExpect: 100-continue\r\nConnection: close\r\n\r\n")) + Prefixes[PrefixIndex];
	const FTCHARToUTF8 PrefixUtf8(*Prefix);
	const TArray<uint8> PrefixBytes = MakeRequestOctets(PrefixUtf8.Get(), {});
	Fixture.ServerSocket->MinimumReadSize = PrefixBytes.Num();
	Fixture.ServerSocket->ReceiveSizes = &ReceiveSizes;
	Fixture.ServerSocket->WriteBytesRemaining = bPartialInterimWrite ? 8 : -1;
	SendOctets(Fixture.ClientSocket.Get(), PrefixBytes);
	TArray<uint8> ResponseBytes;
	if (bPartialInterimWrite)
	{
		Fixture.TickUntil([&]() {
			BodyStreamTestHelpers::ReadAvailableBytes(Fixture.ClientSocket.Get(), ResponseBytes);
			return ResponseBytes.Num() >= 8;
		});
		REQUIRE(ResponseBytes == MakeRequestOctets("HTTP/1.1", {}));
		REQUIRE(HandledRequests == 0);
		REQUIRE(Fixture.Connection->GetState() != EHttpConnectionState::Destroyed);
		Fixture.ServerSocket->WriteBytesRemaining = -1;
	}
	const TArray<uint8> ContinueBytes = MakeRequestOctets("HTTP/1.1 100 Continue\r\n\r\n", {});
	Fixture.TickUntil([&]() {
		BodyStreamTestHelpers::ReadAvailableBytes(Fixture.ClientSocket.Get(), ResponseBytes);
		return ResponseBytes.Num() >= ContinueBytes.Num();
	});
	REQUIRE(ResponseBytes == ContinueBytes);
	REQUIRE(HandledRequests == 0);
	REQUIRE(ReceiveSizes == TArray<int32>{ PrefixBytes.Num() });
	REQUIRE(Fixture.Connection->GetState() != EHttpConnectionState::Destroyed);
	Fixture.ServerSocket->MaximumReadSize = bBytewiseBody ? 1 : MAX_int32;
	const FTCHARToUTF8 RemainderUtf8(Remainders[PrefixIndex]);
	const TArray<uint8> RemainderBytes = MakeRequestOctets(RemainderUtf8.Get(), {});
	SendOctets(Fixture.ClientSocket.Get(), RemainderBytes);
	bool bClosed = false;
	Fixture.TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(Fixture.ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	REQUIRE(HandledRequests == 1);
	const FUTF8ToTCHAR ResponseText(reinterpret_cast<const ANSICHAR*>(ResponseBytes.GetData()), ResponseBytes.Num());
	const FString Output = FString::ConstructFromPtrSize(ResponseText.Get(), ResponseText.Length());
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 ")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\npayload")));
	if (bBytewiseBody)
	{
		REQUIRE(ReceiveSizes.Num() == RemainderBytes.Num() + 1);
		for (int32 Index = 1; Index < ReceiveSizes.Num(); ++Index)
		{
			CHECK(ReceiveSizes[Index] == 1);
		}
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server parses the request header section as octets before decoding its elements", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	int32 HandledRequests = 0;
	FString HandledPath;
	TMap<FString, FString> HandledQuery;
	TMap<FString, TArray<FString>> HandledHeaders;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/octets")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		HandledPath = Request.FullPath.GetPath();
		HandledQuery = Request.QueryParams;
		HandledHeaders = Request.Headers;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	FString Output;
	auto SendAndRead = [&](const TArray<uint8>& Octets, const EHttpConnectionState ExpectedState = EHttpConnectionState::AwaitingRead)
	{
		Output.Reset();
		SendOctets(ClientSocket.Get(), Octets);
		TickUntil([&]() {
			ReadResponse(Output);
			return Connection->GetState() == ExpectedState && Output.Contains(TEXT("\r\n\r\n")) && (Output.EndsWith(TEXT("}")) || Output.EndsWith(TEXT("handled")));
		});
		ReadResponse(Output);
		INFO(TCHAR_TO_UTF8(*Output.Left(512).ReplaceCharWithEscapedChar()));
		REQUIRE(Connection->GetState() == ExpectedState);
	};

	SECTION("Percent-encoded query text and raw UTF-8 field values are decoded after octet parsing")
	{
		SendAndRead(MakeRequestOctets("GET /octets?name=Gr%C3%BC%C3%9Fe&enc=%C3%BC HTTP/1.1\r\nHost: localhost\r\nX-Text: Gr####e \t\r\nX-Next: n\r\n\r\n", { 0xC3, 0xBC, 0xC3, 0x9F }));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
		REQUIRE(HandledRequests == 1);
		CHECK(HandledPath == TEXT("/octets"));
		CHECK(HandledQuery.FindRef(TEXT("name")).Equals(TEXT("Gr\u00FC\u00DFe"), ESearchCase::CaseSensitive));
		CHECK(HandledQuery.FindRef(TEXT("enc")).Equals(TEXT("\u00FC"), ESearchCase::CaseSensitive));
		REQUIRE(HandledHeaders.Contains(TEXT("x-text")));
		CHECK(HandledHeaders[TEXT("x-text")] == TArray<FString>{ TEXT("Gr\u00FC\u00DFe") });
		CHECK(HandledHeaders.FindRef(TEXT("x-next")) == TArray<FString>{ TEXT("n") });
	}

	SECTION("The query rejects raw UTF-8 octets")
	{
		SendAndRead(MakeRequestOctets("GET /octets?name=Gr####e&enc=%C3%BC HTTP/1.1\r\nHost: localhost\r\n\r\n", { 0xC3, 0xBC, 0xC3, 0x9F }), EHttpConnectionState::Closing);
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 400 "), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == 0);
	}

	SECTION("An octet that is not valid UTF-8 does not become a query delimiter")
	{
		SendAndRead(MakeRequestOctets("GET /octets#x=1 HTTP/1.1\r\nHost: localhost\r\n\r\n", { 0xFF }), EHttpConnectionState::Closing);
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 400 "), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == 0);
	}

	SECTION("The path rejects a raw Unicode space")
	{
		// U+2003 EM SPACE, which locale-dependent whitespace trimming of decoded text can remove.
		SendAndRead(MakeRequestOctets("GET /octets### HTTP/1.1\r\nHost: localhost\r\n\r\n", { 0xE2, 0x80, 0x83 }), EHttpConnectionState::Closing);
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 400 "), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == 0);
	}

	SECTION("A field value octet that is not valid UTF-8 stays within its own field value")
	{
		SendAndRead(MakeRequestOctets("GET /octets?k=v HTTP/1.1\r\nHost: localhost\r\nX-Value: a#b\r\nX-Next: n\r\n\r\n", { 0xE2 }));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
		REQUIRE(HandledRequests == 1);
		CHECK(HandledQuery.FindRef(TEXT("k")) == TEXT("v"));
		REQUIRE(HandledHeaders.FindRef(TEXT("x-value")).Num() == 1);
		const FString Value = HandledHeaders[TEXT("x-value")][0];
		CHECK(Value.StartsWith(TEXT("a"), ESearchCase::CaseSensitive));
		CHECK(Value.EndsWith(TEXT("b"), ESearchCase::CaseSensitive));
		CHECK(HandledHeaders.FindRef(TEXT("x-next")) == TArray<FString>{ TEXT("n") });
	}

	SECTION("A NUL octet in a field line is still rejected")
	{
		SendAndRead(MakeRequestOctets("GET /octets HTTP/1.1\r\nHost: localhost\r\nX-Value: a#b\r\n\r\n", { 0x00 }), EHttpConnectionState::Closing);
		INFO(TCHAR_TO_UTF8(*Output.Left(512).ReplaceCharWithEscapedChar()));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 400 \r\n"), ESearchCase::CaseSensitive));
		CHECK(Output.Contains(TEXT("malformed_request_header"), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == 0);
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server HEAD final responses survive blocked informational headers", HTTP_TAG)
{
	using namespace SseTestHelpers;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/head_informational")), EHttpServerRequestVerbs::VERB_HEAD | EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		if (Request.Verb == EHttpServerRequestVerbs::VERB_GET)
		{
			OnComplete(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
			return true;
		}
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		OnComplete(MoveTemp(Informational));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("HEAD /head_informational HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	Callback(FHttpServerResponse::Create(FString(TEXT("head-body")), TEXT("text/plain")));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	Callback(FHttpServerResponse::Create(FString(TEXT("late-final")), TEXT("text/plain")));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.Contains(TEXT("HTTP/1.1 200")) && Output.EndsWith(TEXT("\r\n\r\n"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	REQUIRE(Output.StartsWith(TEXT("HTTP/1.1 103 \r\n")));
	const int32 FirstHeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(FirstHeaderEnd != INDEX_NONE);
	const FString FinalResponse = Output.Mid(FirstHeaderEnd + 4);
	REQUIRE(FinalResponse.StartsWith(TEXT("HTTP/1.1 200 \r\n")));
	CHECK(FinalResponse.Contains(TEXT("content-length: 9\r\n")));
	CHECK(FinalResponse.EndsWith(TEXT("\r\n\r\n")));
	CHECK(FinalResponse.Find(TEXT("\r\n\r\n")) == FinalResponse.Len() - 4);
	CHECK(FinalResponse.Find(TEXT("HTTP/1.1 "), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) == INDEX_NONE);
	CHECK(!FinalResponse.Contains(TEXT("head-body")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Callback(FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain")));
	SendRequest(ClientSocket.Get(), TEXT("GET /head_informational HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString NextOutput;
	TickUntil([&]() {
		ReadResponse(NextOutput);
		return NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
	CHECK(!NextOutput.Contains(TEXT("late")));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server bodyless callback continuations cannot corrupt current or subsequent responses", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const EHttpServerResponseCodes ResponseCode = GENERATE(EHttpServerResponseCodes::NoContent, EHttpServerResponseCodes::ResetContent, EHttpServerResponseCodes::NotModified, static_cast<EHttpServerResponseCodes>(103));
	const bool bBlockedHeaders = GENERATE(false, true);
	const EHttpServerResponseCodes FinalResponseCode = GENERATE(EHttpServerResponseCodes::Ok, EHttpServerResponseCodes::NoContent, EHttpServerResponseCodes::ResetContent, EHttpServerResponseCodes::NotModified);
	CAPTURE(static_cast<uint16>(ResponseCode), bBlockedHeaders, static_cast<uint16>(FinalResponseCode));
	const bool bInformational = static_cast<uint16>(ResponseCode) < 200;
	if (!bInformational && FinalResponseCode != EHttpServerResponseCodes::Ok)
	{
		return;
	}
	FHttpResultCallback FirstCallback;
	FHttpResultCallback NextCallback;
	int32 Requests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/bodyless_callbacks")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++Requests;
		if (Requests > 1)
		{
			NextCallback = OnComplete;
			return true;
		}
		FirstCallback = OnComplete;
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("forbidden")), TEXT("text/plain"));
		Response->Code = ResponseCode;
		Response->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
		OnComplete(MoveTemp(Response));
		return true;
	}));
	REQUIRE(Route.IsValid());
	if (bBlockedHeaders)
	{
		BlockSocketWrites();
	}
	SendRequest(ClientSocket.Get(), TEXT("GET /bodyless_callbacks HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(FirstCallback); });
	REQUIRE(static_cast<bool>(FirstCallback));
	REQUIRE(Connection->GetState() == (bBlockedHeaders ? EHttpConnectionState::Writing : (bInformational ? EHttpConnectionState::AwaitingProcessing : EHttpConnectionState::AwaitingRead)));
	const auto SendContinuation = [&]() {
		TUniquePtr<FHttpServerResponse> Continuation = FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain"));
		Continuation->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		FirstCallback(MoveTemp(Continuation));
	};
	SendContinuation();
	if (bInformational)
	{
		TUniquePtr<FHttpServerResponse> FinalResponse = FHttpServerResponse::Create(FString(TEXT("final")), TEXT("text/plain"));
		FinalResponse->Code = FinalResponseCode;
		if (FinalResponseCode != EHttpServerResponseCodes::Ok)
		{
			FinalResponse->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
		}
		FirstCallback(MoveTemp(FinalResponse));
		if (bBlockedHeaders)
		{
			Connection->Tick(0.0f);
			REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
			FirstCallback(FHttpServerResponse::Create(FString(TEXT("late-final")), TEXT("text/plain")));
		}
	}
	const FString ExpectedEnd = bInformational && FinalResponseCode == EHttpServerResponseCodes::Ok ? TEXT("\r\n\r\nfinal") : TEXT("\r\n\r\n");
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(ExpectedEnd);
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	REQUIRE(Output.StartsWith(FString::Printf(TEXT("HTTP/1.1 %d"), static_cast<int32>(ResponseCode))));
	REQUIRE(Output.EndsWith(ExpectedEnd, ESearchCase::CaseSensitive));
	if (bInformational)
	{
		const int32 FirstHeaderEnd = Output.Find(TEXT("\r\n\r\n"));
		REQUIRE(FirstHeaderEnd != INDEX_NONE);
		CHECK(Output.Mid(FirstHeaderEnd + 4).StartsWith(FString::Printf(TEXT("HTTP/1.1 %d"), static_cast<int32>(FinalResponseCode))));
	}
	CHECK(!Output.Contains(TEXT("forbidden")));
	CHECK(!Output.Contains(TEXT("late")));
	SendContinuation();
	SendRequest(ClientSocket.Get(), TEXT("GET /bodyless_callbacks HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(NextCallback); });
	REQUIRE(static_cast<bool>(NextCallback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	SendContinuation();
	NextCallback(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
	FString NextOutput;
	TickUntil([&]() {
		ReadResponse(NextOutput);
		return NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
	CHECK(!NextOutput.Contains(TEXT("late")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server HEAD preserves unknown and supplied representation length", HTTP_TAG)
{
	using namespace SseTestHelpers;
	bool bNotModified = false;
	bool bExplicitLength = false;
	bool bAccidentalBody = false;
	SECTION("Ordinary HEAD with unknown length")
	{
	}
	SECTION("Ordinary HEAD with explicit zero length")
	{
		bExplicitLength = true;
	}
	SECTION("Not Modified with unknown length")
	{
		bNotModified = true;
	}
	SECTION("Not Modified with supplied length and accidental body")
	{
		bNotModified = true;
		bExplicitLength = true;
		bAccidentalBody = true;
	}
	StartServerWithHandler(FHttpPath(TEXT("/head_metadata")), EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(bAccidentalBody ? TEXT("forbidden") : TEXT("")), TEXT("text/plain"));
		if (bNotModified)
		{
			Response->Code = EHttpServerResponseCodes::NotModified;
		}
		if (bExplicitLength)
		{
			Response->Headers.Add(TEXT("Content-Length"), { bNotModified ? TEXT("123") : TEXT("0") });
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	SendRequest(ClientSocket, TEXT("HEAD /head_metadata HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
	// The server closes only after its last write, so reading until the close keeps any forbidden body bytes in the checked output.
	TArray<uint8> ReceivedBytes;
	bool bServerClosed = false;
	for (int32 Index = 0; Index < 600 && !bServerClosed; ++Index)
	{
		HttpServerModule->Tick(TickFrequency);
		if (!ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(TickFrequency)))
		{
			continue;
		}
		uint8 Buffer[4096];
		int32 BytesRead = 0;
		bServerClosed = !ClientSocket->Recv(Buffer, sizeof(Buffer), BytesRead) || BytesRead == 0;
		ReceivedBytes.Append(Buffer, BytesRead);
	}
	REQUIRE(bServerClosed);
	const FString Output(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(ReceivedBytes.GetData()), ReceivedBytes.Num()));
	REQUIRE(Output.StartsWith(bNotModified ? TEXT("HTTP/1.1 304") : TEXT("HTTP/1.1 200")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\n")));
	if (bExplicitLength)
	{
		CHECK(Output.Contains(bNotModified ? TEXT("content-length: 123\r\n") : TEXT("content-length: 0\r\n")));
	}
	else
	{
		CHECK(!Output.Contains(TEXT("content-length")));
	}
	CHECK(!Output.Contains(TEXT("forbidden")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server suppresses informational responses for non-HTTP/1.1 clients", HTTP_TAG)
{
	using namespace SseTestHelpers;
	// The literal Unknown is not an HTTP-version, so the error response version test covers its rejection.
	const FString Version = GENERATE(FString(TEXT("HTTP/1.0")));
	CAPTURE(Version);
	EHttpServerResponseCodes ResponseCode = EHttpServerResponseCodes::Continue;
	SECTION("Continue")
	{
	}
	SECTION("Early Hints")
	{
		ResponseCode = static_cast<EHttpServerResponseCodes>(103);
	}
	SECTION("Switching Protocols")
	{
		ResponseCode = EHttpServerResponseCodes::SwitchProtocol;
	}
	FHttpResultCallback Callback;
	StartServerWithHandler(FHttpPath(TEXT("/http10_informational")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = ResponseCode;
		OnComplete(MoveTemp(Informational));
		return true;
	}));
	FSocket* ClientSocket = ConnectTestClient();
	const TCHAR* RequestFields = ResponseCode == EHttpServerResponseCodes::SwitchProtocol ? TEXT("Connection: keep-alive, upgrade\r\nUpgrade: test/1\r\n") : TEXT("Connection: keep-alive\r\n");
	SendRequest(ClientSocket, FString::Printf(TEXT("GET /http10_informational %s\r\nHost: localhost\r\n%s\r\n"), *Version, RequestFields));
	{
		TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(Callback); });
	}
	if (ResponseCode == EHttpServerResponseCodes::SwitchProtocol)
	{
		FString Rejected;
		TickUntil(HttpServerModule, TickFrequency, 600, [&]()
		{
			Rejected += ReadAvailable(ClientSocket, 0.01f);
			return Rejected.Contains(TEXT("\r\n\r\n"), ESearchCase::CaseSensitive);
		});
		CHECK(Rejected.StartsWith(TEXT("HTTP/1.0 500 "), ESearchCase::CaseSensitive));
		return;
	}
	REQUIRE(static_cast<bool>(Callback));
	CHECK(ReadAvailable(ClientSocket, 0.01f).IsEmpty());
	Callback(FHttpServerResponse::Create(FString(TEXT("final")), TEXT("text/plain")));
	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.EndsWith(TEXT("\r\n\r\nfinal"));
	});
	REQUIRE(Output.StartsWith(Version + TEXT(" 200")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\nfinal"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(FString::Printf(TEXT("%s %d"), *Version, static_cast<int32>(ResponseCode))));
	SendRequest(ClientSocket, FString::Printf(TEXT("GET /http10_informational %s\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"), *Version));
	Callback = FHttpResultCallback();
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	Callback(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
	FString NextOutput;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		NextOutput += ReadAvailable(ClientSocket, 0.01f);
		return NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(Version + TEXT(" 200")));
	CHECK(NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server queue completion during backpressure preserves chunks and one terminator", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	const TSharedPtr<TAtomic<bool>> Complete = MakeShared<TAtomic<bool>>(false);
	TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
	Response->Code = EHttpServerResponseCodes::Ok;
	Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
	Response->StreamingBodyQueue = Queue;
	Response->StreamingBodyComplete = Complete;
	const FHttpServerResponse* RetainedResponse = Response.Get();
	FHttpConnectionResponseWriteContext Writer(ServerSocket);
	Writer.ResetContext(MoveTemp(Response));
	constexpr int32 ChunkSize = 16 * 1024 * 1024;
	int32 ChunkCount = 0;
	for (int32 Index = 0; Index < 16; ++Index)
	{
		TArray<uint8> Chunk;
		Chunk.Init('a', ChunkSize);
		Queue->Enqueue(MoveTemp(Chunk));
		++ChunkCount;
		REQUIRE(Writer.WriteStream(0.0f) == EHttpConnectionContextState::Continue);
		if (!RetainedResponse->Body.IsEmpty())
		{
			break;
		}
	}
	REQUIRE(!RetainedResponse->Body.IsEmpty());
	Queue->Enqueue(TArray<uint8>{ 't', 'a', 'i', 'l' });
	REQUIRE(Writer.WriteStream(0.0f) == EHttpConnectionContextState::Continue);
	REQUIRE(!Queue->IsEmpty());
	FString Output = ReadAvailable(ClientSocket.Get(), 0.01f);
	Complete->Store(true);
	EHttpConnectionContextState WriteState = EHttpConnectionContextState::Continue;
	for (int32 Index = 0; Index < 600 && WriteState != EHttpConnectionContextState::Done; ++Index)
	{
		WriteState = Writer.WriteStream(0.0f);
		REQUIRE(WriteState != EHttpConnectionContextState::Error);
		Output += ReadAvailable(ClientSocket.Get(), 0.001f);
	}
	// A completed write only means the local socket accepted the bytes, so keep reading until the terminator arrives.
	for (int32 Index = 0; Index < 600 && !Output.EndsWith(TEXT("\r\n0\r\n\r\n")); ++Index)
	{
		Output += ReadAvailable(ClientSocket.Get(), 0.01f);
	}
	REQUIRE(WriteState == EHttpConnectionContextState::Done);
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	int32 ChunkOffset = HeaderEnd + 4;
	const FString ExpectedChunk = FString(TEXT("1000000\r\n")) + FString::ChrN(ChunkSize, TEXT('a')) + TEXT("\r\n");
	for (int32 Index = 0; Index < ChunkCount; ++Index)
	{
		REQUIRE(Output.Mid(ChunkOffset, ExpectedChunk.Len()).Equals(ExpectedChunk, ESearchCase::CaseSensitive));
		ChunkOffset += ExpectedChunk.Len();
	}
	CHECK(Output.Mid(ChunkOffset).Equals(TEXT("4\r\ntail\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	CHECK(Queue->IsEmpty());
	REQUIRE(Writer.WriteStream(0.0f) == EHttpConnectionContextState::Done);
	CHECK(ReadAvailable(ClientSocket.Get(), 0.01f).IsEmpty());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server sends one queued batch for each write call and delivers every chunk", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const bool bEmptyChunks = GENERATE(false, true);
	CAPTURE(bEmptyChunks);
	constexpr int32 BatchTargetBytes = 64 * 1024;
	constexpr int32 DataChunkCount = 40;
	constexpr int32 DataChunkSize = 4096;
	const TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	const TSharedPtr<TAtomic<bool>> Complete = MakeShared<TAtomic<bool>>(false);
	TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
	Response->Code = EHttpServerResponseCodes::Ok;
	Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
	Response->StreamingBodyQueue = Queue;
	Response->StreamingBodyComplete = Complete;
	FHttpConnectionResponseWriteContext Writer(ServerSocket);
	Writer.ResetContext(MoveTemp(Response));
	FString ExpectedBody;
	if (bEmptyChunks)
	{
		for (int32 Index = 0; Index < BatchTargetBytes * 2; ++Index)
		{
			Queue->Enqueue(TArray<uint8>());
		}
		Queue->Enqueue(TArray<uint8>{ 'e', 'n', 'd' });
		ExpectedBody = TEXT("3\r\nend\r\n");
	}
	else
	{
		for (int32 Index = 0; Index < DataChunkCount; ++Index)
		{
			TArray<uint8> Chunk;
			Chunk.Init(static_cast<uint8>('A' + Index % 26), DataChunkSize);
			Queue->Enqueue(MoveTemp(Chunk));
			ExpectedBody += FString(TEXT("1000\r\n")) + FString::ChrN(DataChunkSize, static_cast<TCHAR>('A' + Index % 26)) + TEXT("\r\n");
		}
	}
	Complete->Store(true);
	REQUIRE(Writer.WriteStream(0.0f) == EHttpConnectionContextState::Continue);
	CHECK(!Queue->IsEmpty());
	FString Output = ReadAvailable(ClientSocket.Get(), 0.01f);
	int32 WriteCalls = 1;
	EHttpConnectionContextState WriteState = EHttpConnectionContextState::Continue;
	while (WriteCalls < 600 && WriteState != EHttpConnectionContextState::Done)
	{
		WriteState = Writer.WriteStream(0.0f);
		REQUIRE(WriteState != EHttpConnectionContextState::Error);
		++WriteCalls;
		Output += ReadAvailable(ClientSocket.Get(), 0.001f);
	}
	// A completed write only means the local socket accepted the bytes, so keep reading until the terminator arrives.
	for (int32 Index = 0; Index < 600 && !Output.EndsWith(TEXT("\r\n0\r\n\r\n")); ++Index)
	{
		Output += ReadAvailable(ClientSocket.Get(), 0.01f);
	}
	REQUIRE(WriteState == EHttpConnectionContextState::Done);
	CHECK(WriteCalls >= 3);
	CHECK(Queue->IsEmpty());
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	CHECK(Output.Mid(HeaderEnd + 4).Equals(ExpectedBody + TEXT("0\r\n\r\n"), ESearchCase::CaseSensitive));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server keeps one framed batch of small queued chunks during backpressure", HTTP_TAG)
{
	using namespace SseTestHelpers;
	constexpr int32 BatchTargetBytes = 64 * 1024;
	constexpr int32 MaxSmallFramedChunkBytes = 6;
	constexpr int32 ChunkCount = 70000;
	const TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	const TSharedPtr<TAtomic<bool>> Complete = MakeShared<TAtomic<bool>>(false);
	TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
	Response->Code = EHttpServerResponseCodes::Ok;
	Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
	Response->StreamingBodyQueue = Queue;
	Response->StreamingBodyComplete = Complete;
	const FHttpServerResponse* RetainedResponse = Response.Get();
	FHttpConnectionResponseWriteContext Writer(ServerSocket);
	Writer.ResetContext(MoveTemp(Response));
	BlockSocketWrites();
	FString ExpectedBody;
	for (int32 Index = 0; Index < ChunkCount; ++Index)
	{
		const uint8 Byte = static_cast<uint8>('a' + Index % 26);
		Queue->Enqueue(TArray<uint8>{ Byte });
		ExpectedBody += TEXT("1\r\n");
		ExpectedBody.AppendChar(static_cast<TCHAR>(Byte));
		ExpectedBody += TEXT("\r\n");
	}
	REQUIRE(Writer.WriteStream(0.0f) == EHttpConnectionContextState::Continue);
	CHECK(!RetainedResponse->Body.IsEmpty());
	CHECK(RetainedResponse->Body.Num() <= BatchTargetBytes + MaxSmallFramedChunkBytes);
	CHECK(!Queue->IsEmpty());
	Complete->Store(true);
	FString Output;
	EHttpConnectionContextState WriteState = EHttpConnectionContextState::Continue;
	for (int32 Index = 0; Index < 5000 && WriteState != EHttpConnectionContextState::Done; ++Index)
	{
		ReadResponse(Output);
		WriteState = Writer.WriteStream(0.0f);
		REQUIRE(WriteState != EHttpConnectionContextState::Error);
		CHECK(RetainedResponse->Body.Num() <= BatchTargetBytes + MaxSmallFramedChunkBytes);
		FPlatformProcess::Sleep(0.001f);
	}
	// A completed write only means the local socket accepted the bytes, so keep reading until the terminator arrives.
	for (int32 Index = 0; Index < 600 && !Output.EndsWith(TEXT("\r\n0\r\n\r\n")); ++Index)
	{
		ReadResponse(Output);
	}
	REQUIRE(WriteState == EHttpConnectionContextState::Done);
	const int32 HeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	CHECK(Output.Mid(HeaderEnd + 4).Equals(ExpectedBody + TEXT("0\r\n\r\n"), ESearchCase::CaseSensitive));
}

namespace PendingResponseTestHelpers
{
	static TUniquePtr<FHttpServerResponse> MakeContinuation(const TCHAR* Payload, bool bMoreWrites, EHttpServerResponseCodes Code = EHttpServerResponseCodes::Ok)
	{
		TUniquePtr<FHttpServerResponse> Continuation = FHttpServerResponse::Create(FString(Payload), TEXT("text/plain"));
		Continuation->Code = Code;
		Continuation->Flags = bMoreWrites ? EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites | EHttpServerResponseFlags::SkipHeaderWrite : EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::SkipHeaderWrite;
		return Continuation;
	}

	static TUniquePtr<FHttpServerResponse> MakeStreamOpener(const TCHAR* Payload)
	{
		TUniquePtr<FHttpServerResponse> Opener = FHttpServerResponse::Create(FString(Payload), TEXT("text/plain"));
		Opener->Flags = EHttpServerResponseFlags::MultipleWriteStream | EHttpServerResponseFlags::HasAdditionalWrites;
		return Opener;
	}

	static int32 CountOccurrences(const FString& Output, const TCHAR* Text)
	{
		int32 Count = 0;
		for (int32 Index = Output.Find(Text, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Output.Find(Text, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server keeps cross-tick stream callbacks in order while a write is blocked", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/ordered_stream")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("GET /ordered_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	Callback(MakeContinuation(TEXT("first"), true, EHttpServerResponseCodes::NoContent));
	Connection->Tick(0.0f);
	Callback(MakeContinuation(TEXT("second"), true));
	Connection->Tick(0.0f);
	Callback(MakeContinuation(TEXT("third"), false));
	Callback(MakeContinuation(TEXT("late"), false));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(TEXT("\r\n0\r\n\r\n"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 1);
	const int32 OpenIndex = Output.Find(TEXT("\r\n4\r\nopen\r\n"));
	const int32 FirstIndex = Output.Find(TEXT("\r\n5\r\nfirst\r\n"));
	const int32 SecondIndex = Output.Find(TEXT("\r\n6\r\nsecond\r\n"));
	const int32 ThirdIndex = Output.Find(TEXT("\r\n5\r\nthird\r\n0\r\n\r\n"));
	CHECK(OpenIndex != INDEX_NONE);
	CHECK(FirstIndex > OpenIndex);
	CHECK(SecondIndex > FirstIndex);
	CHECK(ThirdIndex > SecondIndex);
	CHECK(CountOccurrences(Output, TEXT("\r\n0\r\n\r\n")) == 1);
	CHECK(!Output.Contains(TEXT("late")));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server replaces invalid queued informational archives with only one final response", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace BodyStreamTestHelpers;
	using namespace PendingResponseTestHelpers;
	const bool bQueuedStream = GENERATE(false, true);
	CAPTURE(bQueuedStream);
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/invalid_informational")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		OnComplete(MoveTemp(Informational));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("GET /invalid_informational HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	TUniquePtr<FHttpServerResponse> InvalidInformational = MakeUnique<FHttpServerResponse>();
	InvalidInformational->Code = static_cast<EHttpServerResponseCodes>(103);
	TSharedRef<FPatternArchive> InvalidArchive = MakeShared<FPatternArchive>(4);
	InvalidArchive->SetError();
	InvalidInformational->BodyStream = InvalidArchive;
	Callback(MoveTemp(InvalidInformational));
	TUniquePtr<FHttpServerResponse> Final = FHttpServerResponse::Create(FString(TEXT("forbidden")), TEXT("text/plain"));
	TWeakPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> DiscardedQueue;
	if (bQueuedStream)
	{
		Final->StreamingBodyQueue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
		Final->StreamingBodyComplete = MakeShared<TAtomic<bool>>(true);
		DiscardedQueue = Final->StreamingBodyQueue;
	}
	Callback(MoveTemp(Final));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.Contains(TEXT("HTTP/1.1 500"), ESearchCase::CaseSensitive);
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(1024)));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 103")) == 1);
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 500")) == 1);
	CHECK(!Output.Contains(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(TEXT("forbidden"), ESearchCase::CaseSensitive));
	CHECK(!DiscardedQueue.IsValid());
	Callback(FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain")));
	CHECK(ReadAvailable(ClientSocket.Get(), 0.01f).IsEmpty());
	Callback = FHttpResultCallback();
	SendRequest(ClientSocket.Get(), TEXT("GET /invalid_informational HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	Callback(FHttpServerResponse::Create(FString(TEXT("next")), TEXT("text/plain")));
	FString NextOutput;
	TickUntil([&]() {
		ReadResponse(NextOutput);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(CountOccurrences(NextOutput, TEXT("HTTP/1.1 200")) == 1);
	CHECK(!NextOutput.Contains(TEXT("HTTP/1.1 500"), ESearchCase::CaseSensitive));
	CHECK(NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server queues informational then final stream and continuation callbacks while headers are blocked", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/ordered_informational")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		OnComplete(MoveTemp(Informational));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("GET /ordered_informational HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	TUniquePtr<FHttpServerResponse> SecondInformational = MakeUnique<FHttpServerResponse>();
	SecondInformational->Code = static_cast<EHttpServerResponseCodes>(103);
	Callback(MoveTemp(SecondInformational));
	Callback(MakeContinuation(TEXT("orphan"), true));
	Connection->Tick(0.0f);
	Callback(MakeStreamOpener(TEXT("open")));
	Callback(MakeContinuation(TEXT("mid"), true, EHttpServerResponseCodes::NoContent));
	Connection->Tick(0.0f);
	Callback(MakeContinuation(TEXT("end"), false));
	Callback(MakeContinuation(TEXT("late"), false));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(TEXT("\r\n0\r\n\r\n"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(512)));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 103")));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 103")) == 2);
	const int32 FinalIndex = Output.Find(TEXT("HTTP/1.1 200"));
	CHECK(FinalIndex > Output.Find(TEXT("HTTP/1.1 103"), ESearchCase::CaseSensitive, ESearchDir::FromEnd));
	const int32 OpenIndex = Output.Find(TEXT("\r\n4\r\nopen\r\n"));
	const int32 MidIndex = Output.Find(TEXT("\r\n3\r\nmid\r\n"));
	const int32 EndIndex = Output.Find(TEXT("\r\n3\r\nend\r\n0\r\n\r\n"));
	CHECK(OpenIndex > FinalIndex);
	CHECK(MidIndex > OpenIndex);
	CHECK(EndIndex > MidIndex);
	CHECK(CountOccurrences(Output, TEXT("\r\n0\r\n\r\n")) == 1);
	CHECK(!Output.Contains(TEXT("orphan")));
	CHECK(!Output.Contains(TEXT("late")));
	CHECK(!Output.Contains(TEXT("intruder")));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 200")) == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server releases queued callbacks when a blocked connection is destroyed", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/destroy_queued")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("GET /destroy_queued HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	Callback(MakeContinuation(TEXT("first"), true));
	TWeakPtr<TAtomic<bool>> QueuedResponseMarker;
	{
		TUniquePtr<FHttpServerResponse> TrackedResponse = MakeContinuation(TEXT("second"), true);
		TrackedResponse->StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);
		QueuedResponseMarker = TrackedResponse->StreamingBodyComplete;
		Callback(MoveTemp(TrackedResponse));
	}
	REQUIRE(QueuedResponseMarker.IsValid());
	Connection->RequestDestroy(false);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(!QueuedResponseMarker.IsValid());
	Callback(MakeContinuation(TEXT("after"), false));
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server drains a large queued continuation backlog without nesting", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	constexpr int32 ContinuationCount = 20000;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/backlog")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	BlockSocketWrites();
	SendRequest(ClientSocket.Get(), TEXT("GET /backlog HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	for (int32 Index = 0; Index < ContinuationCount; ++Index)
	{
		Callback(MakeContinuation(TEXT("x"), true));
	}
	Callback(MakeContinuation(TEXT("end"), false));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(TEXT("\r\n0\r\n\r\n"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("\r\n\r\n4\r\nopen\r\n1\r\nx\r\n")));
	CHECK(Output.EndsWith(TEXT("\r\n1\r\nx\r\n3\r\nend\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	CHECK(CountOccurrences(Output, TEXT("\r\n1\r\nx\r\n")) == ContinuationCount);
	CHECK(CountOccurrences(Output, TEXT("\r\n0\r\n\r\n")) == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server keeps a stalled request read open until its timeout is exceeded", HTTP_TAG)
{
	using namespace SseTestHelpers;

	// Incomplete headers leave the connection in `Reading`. The ticks that wait for it pass no time, so the idle time
	// below starts from zero.
	SendRequest(ClientSocket.Get(), TEXT("GET /stalled_read HTTP/1.1\r\nHost: loc"));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Reading; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);

	const float ConnectionTimeoutSeconds = FHttpServerConfig::GetConnectionConfig().ConnectionTimeoutSeconds;
	Connection->Tick(ConnectionTimeoutSeconds * 0.5f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	Connection->Tick(ConnectionTimeoutSeconds);
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server closes a stalled request read in the frame its timeout expires", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	// Incomplete headers leave the connection in `Reading`. The ticks that wait for it pass no time, so the frame
	// below is the first to count against the timeout.
	SendRequest(ClientSocket.Get(), TEXT("GET /stalled_read HTTP/1.1\r\nHost: loc"));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Reading; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);

	Connection->Tick(GetFramePastConnectionTimeout());
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);

	// A connection kept past this frame is one a client can still write the rest of its request into, which the next tick then discards with a reset.
	ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100));
	CHECK(HasServerClosed(ClientSocket.Get()));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server serves a keep-alive request ready before the timeout frame", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));
	REQUIRE(Route.IsValid());
	ON_SCOPE_EXIT
	{
		Router->UnbindRoute(Route);
	};

	SendRequest(ClientSocket.Get(), KeepAliveRequestText);
	FString FirstOutput;
	TickUntil([&]()
	{
		ReadResponse(FirstOutput);
		return FirstOutput.Contains(TEXT("keep-alive-body")) && Connection->GetState() == EHttpConnectionState::AwaitingRead;
	});
	const TCHAR* const KeepAliveTimeoutField = TEXT("keep-alive: timeout=");
	const int32 KeepAliveTimeoutIndex = FirstOutput.Find(KeepAliveTimeoutField);
	REQUIRE(FirstOutput.Contains(TEXT("keep-alive-body")));
	REQUIRE(KeepAliveTimeoutIndex != INDEX_NONE);
	const float KeepAliveTimeout = FCString::Atof(*FirstOutput.Mid(KeepAliveTimeoutIndex + FCString::Strlen(KeepAliveTimeoutField)));
	REQUIRE(KeepAliveTimeout > 0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);

	Connection->Tick(0.01f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	REQUIRE(Liveness->IsValid());

	const FTCHARToUTF8 SecondRequestUtf8(KeepAliveRequestText);
	SendRequest(ClientSocket.Get(), KeepAliveRequestText);
	REQUIRE(WaitForServerReadableBytes(SecondRequestUtf8.Length()));

	Connection->Tick(KeepAliveTimeout);

	FString Output;
	bool bServerClosed = false;
	TickUntil([&]()
	{
		ReadResponse(Output);
		bServerClosed = HasServerClosed(ClientSocket.Get());
		return Output.Contains(TEXT("keep-alive-body")) || bServerClosed;
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("keep-alive-body")));
	CHECK(!bServerClosed);
	CHECK(Liveness->IsValid());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server reads request bytes ready before the timeout frame", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	REQUIRE(ClientSocket->SetNoDelay(true));

	const TSharedPtr<TWeakPtr<const FHttpConnectionLiveness>> Liveness = MakeShared<TWeakPtr<const FHttpConnectionLiveness>>();
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/keep_alive_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeKeepAliveHandler(Liveness));
	REQUIRE(Route.IsValid());
	ON_SCOPE_EXIT
	{
		Router->UnbindRoute(Route);
	};

	SendRequest(ClientSocket.Get(), KeepAliveRequestText);
	FString FirstOutput;
	TickUntil([&]()
	{
		ReadResponse(FirstOutput);
		return FirstOutput.Contains(TEXT("keep-alive-body")) && Connection->GetState() == EHttpConnectionState::AwaitingRead;
	});
	REQUIRE(FirstOutput.Contains(TEXT("keep-alive-body")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);

	const TCHAR* const FirstHalfText = TEXT("GET /keep_alive_timeout_frame HTTP/1.1\r\nHost: loc");
	const FTCHARToUTF8 FirstHalfUtf8(FirstHalfText);
	SendRequest(ClientSocket.Get(), FirstHalfText);
	REQUIRE(WaitForServerReadableBytes(FirstHalfUtf8.Length()));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Reading; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);

	const TCHAR* const SecondHalfText = TEXT("alhost\r\n\r\n");
	const FTCHARToUTF8 SecondHalfUtf8(SecondHalfText);
	SendRequest(ClientSocket.Get(), SecondHalfText);
	REQUIRE(WaitForServerReadableBytes(SecondHalfUtf8.Length()));

	Connection->Tick(GetFramePastConnectionTimeout());

	FString Output;
	bool bServerClosed = false;
	TickUntil([&]()
	{
		ReadResponse(Output);
		bServerClosed = HasServerClosed(ClientSocket.Get());
		return Output.Contains(TEXT("keep-alive-body")) || bServerClosed;
	});

	CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
	CHECK(Output.Contains(TEXT("keep-alive-body")));
	CHECK(!bServerClosed);
	CHECK(Liveness->IsValid());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server closes a blocked response write after its timeout", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace ConnectionTimeoutTestHelpers;

	const bool bCompleteProducer = GENERATE(false, true);
	CAPTURE(bCompleteProducer);

	const FStreamingBody StreamingBody;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/stream_timeout_frame")), EHttpServerRequestVerbs::VERB_GET, MakeStreamHandler(StreamingBody));
	REQUIRE(Route.IsValid());

	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'f', 'i', 'r', 's', 't' });
	SendRequest(ClientSocket.Get(), StreamRequestText);
	FString Output;
	TickUntil([&]()
	{
		ReadResponse(Output);
		return Output.EndsWith(TEXT("\r\n5\r\nfirst\r\n"), ESearchCase::CaseSensitive);
	});
	REQUIRE(Output.EndsWith(TEXT("\r\n5\r\nfirst\r\n"), ESearchCase::CaseSensitive));
	REQUIRE(StreamingBody.CapturedLiveness->IsValid());

	// A loopback socket can make progress without a client read.
	BlockSocketWrites();
	StreamingBody.Queue->Enqueue(TArray<uint8>{ 'n', 'e', 'x', 't' });
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	REQUIRE(StreamingBody.Queue->IsEmpty());

	StreamingBody.StreamingBodyComplete->Store(bCompleteProducer);
	Connection->Tick(GetFramePastConnectionTimeout());
	CHECK(!StreamingBody.CapturedLiveness->IsValid());
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100)));
	CHECK(HasServerClosed(ClientSocket.Get()));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server does not charge a producer wait to a chunk that the socket blocks", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	const TSharedPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> Queue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
	const TSharedPtr<TAtomic<bool>> Complete = MakeShared<TAtomic<bool>>(false);
	bool bHandlerInvoked = false;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/producer_wait")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		bHandlerInvoked = true;
		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = EHttpServerResponseCodes::Ok;
		Response->StreamingBodyQueue = Queue;
		Response->StreamingBodyComplete = Complete;
		Queue->Enqueue(TArray<uint8>{ 'f', 'i', 'r', 's', 't' });
		OnComplete(MoveTemp(Response));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /producer_wait HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return bHandlerInvoked && Output.Contains(TEXT("\r\n5\r\nfirst\r\n"));
	});
	REQUIRE(Output.Contains(TEXT("\r\n5\r\nfirst\r\n")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	BlockSocketWrites();
	// Larger than any loopback send and receive buffer pair, so the chunk keeps socket bytes pending across both ticks.
	TArray<uint8> Chunk;
	Chunk.Init('b', 64 * 1024 * 1024);
	Queue->Enqueue(MoveTemp(Chunk));
	// A delayed tick longer than the write timeout starts with nothing pending, so only the blocked chunk's own wait may count.
	const float PastWriteTimeout = ConnectionTimeoutTestHelpers::GetFramePastConnectionTimeout();
	Connection->Tick(PastWriteTimeout);
	CHECK(Connection->GetState() == EHttpConnectionState::Writing);
	Connection->Tick(PastWriteTimeout);
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server closes when headers arrive inside an open stream", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	const bool bBlockedOpener = GENERATE(false, true);
	const bool bQueuedOpener = GENERATE(false, true);
	if (bQueuedOpener && !bBlockedOpener)
	{
		return;
	}
	CAPTURE(bBlockedOpener, bQueuedOpener);
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/stream_headers")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		if (bQueuedOpener)
		{
			TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
			Informational->Code = static_cast<EHttpServerResponseCodes>(103);
			OnComplete(MoveTemp(Informational));
		}
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	if (bBlockedOpener)
	{
		BlockSocketWrites();
	}
	SendRequest(ClientSocket.Get(), TEXT("GET /stream_headers HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback) && Connection->GetState() == (bBlockedOpener ? EHttpConnectionState::Writing : EHttpConnectionState::AwaitingProcessing); });
	REQUIRE(Connection->GetState() == (bBlockedOpener ? EHttpConnectionState::Writing : EHttpConnectionState::AwaitingProcessing));
	Callback(FHttpServerResponse::Create(FString(TEXT("intruder")), TEXT("text/plain")));
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	FString Output;
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	CHECK(!Output.Contains(TEXT("intruder"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(TEXT("\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	if (!bBlockedOpener)
	{
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
		CHECK(Output.EndsWith(TEXT("\r\n\r\n4\r\nopen\r\n"), ESearchCase::CaseSensitive));
	}
	Callback(MakeContinuation(TEXT("late"), false));
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server drops a continuation without an open stream from its own request", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback SecondCallback;
	int32 Requests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/orphan_continuation")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++Requests;
		if (Requests == 1)
		{
			OnComplete(FHttpServerResponse::Create(FString(TEXT("first")), TEXT("text/plain")));
			return true;
		}
		SecondCallback = OnComplete;
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		OnComplete(MoveTemp(Informational));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /orphan_continuation HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString FirstOutput;
	TickUntil([&]() {
		ReadResponse(FirstOutput);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && FirstOutput.EndsWith(TEXT("\r\n\r\nfirst"));
	});
	REQUIRE(FirstOutput.EndsWith(TEXT("\r\n\r\nfirst"), ESearchCase::CaseSensitive));
	SendRequest(ClientSocket.Get(), TEXT("GET /orphan_continuation HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(SecondCallback); });
	REQUIRE(static_cast<bool>(SecondCallback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	SecondCallback(MakeContinuation(TEXT("orphan"), true));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	SecondCallback(FHttpServerResponse::Create(FString(TEXT("final")), TEXT("text/plain")));
	FString SecondOutput;
	TickUntil([&]() {
		ReadResponse(SecondOutput);
		return SecondOutput.EndsWith(TEXT("\r\n\r\nfinal"));
	});
	ReadResponse(SecondOutput);
	INFO(TCHAR_TO_UTF8(*SecondOutput.Left(256)));
	CHECK(SecondOutput.StartsWith(TEXT("HTTP/1.0 200")));
	CHECK(SecondOutput.EndsWith(TEXT("\r\n\r\nfinal"), ESearchCase::CaseSensitive));
	CHECK(!SecondOutput.Contains(TEXT("orphan")));
	CHECK(!SecondOutput.Contains(TEXT("103")));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server keeps HTTP/1.0 stream continuations whose unsent status is informational", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/http10_continuation")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /http10_continuation HTTP/1.0\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback) && Connection->GetState() == EHttpConnectionState::AwaitingProcessing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	Callback(MakeContinuation(TEXT("mid"), true, static_cast<EHttpServerResponseCodes>(103)));
	TickUntil([&]() { return Connection->GetState() == EHttpConnectionState::AwaitingProcessing; });
	Callback(MakeContinuation(TEXT("end"), false, EHttpServerResponseCodes::Continue));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::Closing && Output.EndsWith(TEXT("end"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
	CHECK(Output.Contains(TEXT("connection: close")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\nopenmidend"), ESearchCase::CaseSensitive));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.0 ")) == 1);
}

namespace RequestBodyTestHelpers
{
	static int32 CountText(const FString& Output, const TCHAR* Text)
	{
		int32 Count = 0;
		for (int32 Index = Output.Find(Text, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Output.Find(Text, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}

}

// RFC 9112 Sections 6.1, 6.3 and 7.1: a recipient decodes chunked request content, whatever the receive boundaries.
TEST_CASE("Local http server decodes chunked request content across receive boundaries", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace RequestBodyTestHelpers;

	struct FCapturedRequest
	{
		TArray<uint8> Body;
		TMap<FString, TArray<FString>> Headers;
	};
	struct FChunkedCase
	{
		const TCHAR* Name;
		const TCHAR* Method;
		const TCHAR* TransferEncoding;
		const TCHAR* Body;
		const TCHAR* Expected;
	};
	const FChunkedCase Cases[] = {
		{ TEXT("two chunks"), TEXT("POST"), TEXT("chunked"), TEXT("5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n"), TEXT("hello world") },
		{ TEXT("extensions and trailer"), TEXT("POST"), TEXT("chunked"), TEXT("5;name=value\r\nhello\r\n6 ; quoted=\"a;b\"\r\n world\r\n0;last\r\nX-Checksum: 1234\r\nX-Other: two\r\n\r\n"), TEXT("hello world") },
		{ TEXT("uppercase hex, leading zeros, coding case"), TEXT("PUT"), TEXT("Chunked"), TEXT("000B\r\nhello world\r\n000\r\n\r\n"), TEXT("hello world") },
		{ TEXT("list form with empty members"), TEXT("POST"), TEXT(" , chunked ,"), TEXT("1\r\nx\r\n0\r\n\r\n"), TEXT("x") },
		{ TEXT("chunk data containing CRLF and digits"), TEXT("POST"), TEXT("chunked"), TEXT("7\r\n0\r\n\r\n12\r\n0\r\n\r\n"), TEXT("0\r\n\r\n12") },
		{ TEXT("empty POST content"), TEXT("POST"), TEXT("chunked"), TEXT("0\r\n\r\n"), TEXT("") },
		{ TEXT("empty GET content"), TEXT("GET"), TEXT("chunked"), TEXT("0\r\n\r\n"), TEXT("") },
	};

	for (const bool bBytewise : { false, true })
	{
		for (const FChunkedCase& Case : Cases)
		{
			INFO((bBytewise ? "bytewise: " : "single send: ") << TCHAR_TO_UTF8(Case.Name));
			TArray<FCapturedRequest> Captured;
			TArray<int32> ReceiveSizes;
			FHttpConnectionFixture Fixture;
			Fixture.ServerSocket->MaximumReadSize = bBytewise ? 1 : MAX_int32;
			Fixture.ServerSocket->ReceiveSizes = &ReceiveSizes;
			const FHttpRouteHandle Route = Fixture.Router->BindRoute(FHttpPath(TEXT("/chunked")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST | EHttpServerRequestVerbs::VERB_PUT, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
				Captured.Add({ Request.Body, Request.Headers });
				TArray<uint8> Echo = Request.Body;
				OnComplete(FHttpServerResponse::Create(MoveTemp(Echo), TEXT("text/plain")));
				return true;
			}));
			REQUIRE(Route.IsValid());
			FSocket* Client = Fixture.ClientSocket.Get();
			const TCHAR* TrailerField = FCString::Strcmp(Case.Name, TEXT("extensions and trailer")) == 0 ? TEXT("Trailer: X-Checksum, X-Other\r\n") : TEXT("");
			const FString RequestText = FString::Printf(TEXT("%s /chunked HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: %s\r\n%s\r\n%s"), Case.Method, Case.TransferEncoding, TrailerField, Case.Body);
			if (bBytewise)
			{
				const FString HeaderSection = RequestText.Left(RequestText.Find(TEXT("\r\n\r\n")) + 4);
				SendRequest(Client, HeaderSection);
				Fixture.TickUntil([&]() { return ReceiveSizes.Num() == HeaderSection.Len(); });
				REQUIRE(ReceiveSizes.Num() == HeaderSection.Len());
				// The chunked framing has not ended, so the handler must wait for the rest of the content.
				CHECK(Captured.Num() == 0);
				SendRequest(Client, RequestText.Mid(HeaderSection.Len()));
			}
			else
			{
				SendRequest(Client, RequestText);
			}

			const FString ExpectedEnding = FString(TEXT("\r\n\r\n")) + Case.Expected;
			FString Output;
			Fixture.TickUntil([&]() {
				Fixture.ReadResponse(Output);
				return Output.Contains(TEXT("\r\n\r\n")) && Output.EndsWith(ExpectedEnding, ESearchCase::CaseSensitive);
			});
			if (bBytewise)
			{
				REQUIRE(ReceiveSizes.Num() == RequestText.Len());
				for (const int32 ReceiveSize : ReceiveSizes)
				{
					CHECK(ReceiveSize == 1);
				}
			}
			CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
			CHECK(Output.EndsWith(ExpectedEnding, ESearchCase::CaseSensitive));
			REQUIRE(Captured.Num() == 1);
			const FTCHARToUTF8 Expected(Case.Expected);
			CHECK(Captured[0].Body == TArray<uint8>(reinterpret_cast<const uint8*>(Expected.Get()), Expected.Length()));
			// RFC 9112 Section 7.1.3: the decoded message carries its length and no longer carries chunked.
			CHECK(!Captured[0].Headers.Contains(TEXT("transfer-encoding")));
			CHECK(!Captured[0].Headers.Contains(TEXT("Trailer")));
			const TArray<FString>* ContentLength = Captured[0].Headers.Find(TEXT("content-length"));
			CHECK((ContentLength && *ContentLength == TArray<FString>{ FString::FromInt(Expected.Length()) }));
			CHECK(!Captured[0].Headers.Contains(TEXT("x-checksum")));

			// Chunked framing keeps the connection persistent.
			Output.Reset();
			SendRequest(Client, TEXT("POST /chunked HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nConnection: close\r\n\r\nnext"));
			Fixture.TickUntil([&]() {
				Fixture.ReadResponse(Output);
				return Output.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
			});
			CHECK(Output.StartsWith(TEXT("HTTP/1.1 200")));
			CHECK(Output.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
			CHECK(Captured.Num() == 2);
		}
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server validates chunk extension grammar across receive boundaries", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	const bool bBytewise = GENERATE(false, true);
	const bool bFinalChunk = GENERATE(false, true);
	const int32 CaseIndex = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31);
	const struct
	{
		const ANSICHAR* Extension;
		bool bValid;
	} Cases[] = {
		{ ";flag", true },
		{ ";name=value", true },
		{ ";name=\"\"", true },
		{ " \t; \tname \t= \tvalue", true },
		{ ";first;second=token;third=\"a;b=c\"", true },
		{ ";quote=\"a\\\"b\\\\c\"", true },
		{ ";tab=\"\t \"", true },
		{ ";obs=\"\x80\xff\"", true },
		{ ";escaped=\"\\\x80\\\t\\ \"", true },
		{ ";symbols=!#$%&'*+-.^_`|~09AZaz", true },
		{ ";", false },
		{ ";=value", false },
		{ ";name=", false },
		{ ";name=\"unterminated", false },
		{ ";name=\"dangling\\", false },
		{ ";name=\"value\"junk", false },
		{ ";name=value junk", false },
		{ ";name==value", false },
		{ " ", false },
		{ ";name ", false },
		{ ";name=value\t", false },
		{ ";name=\"value\" ", false },
		{ ";name;\t", false },
		{ ";na/me=value", false },
		{ ";name=val/ue", false },
		{ ";name=\x80", false },
		{ ";\x80=value", false },
		{ ";name=\"a\x7f\"", false },
		{ ";name=\"a\x01\"", false },
		{ ";name=\"\\\x7f\"", false },
		{ ";name=\"\\\x01\"", false },
		{ ";a \t;b \t= \t\"\"", true },
	};
	CAPTURE(bBytewise, bFinalChunk, CaseIndex);
	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/extension")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		CHECK(Request.Body == MakeRequestOctets("xy", {}));
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendOctets(ClientSocket.Get(), MakeRequestOctets("POST /extension HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n1;seed\r\nx\r\n1\r\ny\r\n0;seed\r\n\r\n", {}));
	FString InitialOutput;
	TickUntil([&]() {
		ReadResponse(InitialOutput);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && InitialOutput.EndsWith(TEXT("\r\n\r\nhandled"));
	});
	REQUIRE(HandledRequests == 1);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);

	TArray<uint8> RequestBytes = MakeRequestOctets("POST /extension HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n", {});
	RequestBytes.Append(MakeRequestOctets(bFinalChunk ? "1;first\r\nx\r\n1;second\r\ny\r\n0" : "1", {}));
	RequestBytes.Append(MakeRequestOctets(Cases[CaseIndex].Extension, {}));
	RequestBytes.Append(MakeRequestOctets(bFinalChunk ? "\r\n\r\n" : "\r\nx\r\n1;next\r\ny\r\n0;last\r\n\r\n", {}));
	TArray<int32> ReceiveSizes;
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	ServerSocket->MaximumReadSize = bBytewise ? 1 : MAX_int32;
	ServerSocket->MinimumReadSize = bBytewise ? 0 : RequestBytes.Num();
	SendOctets(ClientSocket.Get(), RequestBytes);
	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(Cases[CaseIndex].bValid ? TEXT("HTTP/1.1 200 ") : TEXT("HTTP/1.1 400 ")));
	CHECK(HandledRequests == (Cases[CaseIndex].bValid ? 2 : 1));
	REQUIRE(!ReceiveSizes.IsEmpty());
	if (bBytewise)
	{
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			CHECK(ReceiveSize == 1);
		}
	}
	else
	{
		CHECK(ReceiveSizes == TArray<int32>{ RequestBytes.Num() });
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server bounds each chunk size line and resets the extension limit", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	const int32 ChunkLineLength = GENERATE(4095, 4096, 4097);
	const bool bSplitLine = GENERATE(false, true);
	CAPTURE(ChunkLineLength, bSplitLine);
	TArray<uint8> ChunkLine = MakeRequestOctets("1;", {});
	ChunkLine.AddUninitialized(ChunkLineLength - 4);
	FMemory::Memset(ChunkLine.GetData() + 2, 'a', ChunkLineLength - 4);
	ChunkLine.Append(MakeRequestOctets("\r\n", {}));
	TArray<uint8> RequestBytes = MakeRequestOctets("POST /extension-limit HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n", {});
	RequestBytes.Append(ChunkLine);
	RequestBytes.Append(MakeRequestOctets("x\r\n", {}));
	RequestBytes.Append(ChunkLine);
	RequestBytes.Append(MakeRequestOctets("y\r\n0;last\r\n\r\n", {}));
	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/extension-limit")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		CHECK(Request.Body == MakeRequestOctets("xy", {}));
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	TArray<int32> ReceiveSizes;
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	ServerSocket->MaximumReadSize = bSplitLine ? 31 : MAX_int32;
	ServerSocket->MinimumReadSize = bSplitLine ? 0 : RequestBytes.Num();
	SendOctets(ClientSocket.Get(), RequestBytes);
	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(ChunkLineLength <= 4096 ? TEXT("HTTP/1.1 200 ") : TEXT("HTTP/1.1 400 ")));
	CHECK(HandledRequests == (ChunkLineLength <= 4096 ? 1 : 0));
	REQUIRE(!ReceiveSizes.IsEmpty());
	if (bSplitLine)
	{
		CHECK(ReceiveSizes.Num() > 1);
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			CHECK(ReceiveSize <= 31);
		}
	}
	else
	{
		CHECK(ReceiveSizes == TArray<int32>{ RequestBytes.Num() });
	}
}

// RFC 9112 Section 7.1: chunk-size accumulation stays within remaining int32 body capacity across chunks and leading zeros.
TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server enforces int32 chunk size bounds across accumulated body bytes and leading zeros", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	struct FChunkSizeBoundCase
	{
		const ANSICHAR* Name;
		const ANSICHAR* PrecedingChunks;
		const ANSICHAR* ChunkSizeDigits;
		int32 ExceedingDigitCount;
		bool bShouldAcceptDeclaration;
		bool bWithholdDeclarationCrlf;
	};
	const FChunkSizeBoundCase Cases[] = {
		{ "zero preceding bytes accepts 7fffffff", "", "7fffffff", 0, true, false },
		{ "zero preceding bytes rejects 80000000", "", "80000000", 8, false, false },
		{ "zero preceding bytes rejects 80000000 before CRLF arrives", "", "80000000", 8, false, true },
		{ "zero preceding bytes accepts leading-zero 7fffffff", "", "000000007fffffff", 0, true, false },
		{ "zero preceding bytes rejects leading-zero 80000000", "", "0000000080000000", 16, false, false },
		{ "zero preceding bytes rejects leading-zero 80000000 before CRLF arrives", "", "0000000080000000", 16, false, true },
		{ "one preceding byte accepts 7ffffffe", "1\r\na\r\n", "7ffffffe", 0, true, false },
		{ "one preceding byte rejects 7fffffff", "1\r\na\r\n", "7fffffff", 8, false, false },
		{ "one preceding byte rejects 7fffffff before CRLF arrives", "1\r\na\r\n", "7fffffff", 8, false, true },
		{ "one preceding byte accepts leading-zero 7ffffffe", "1\r\na\r\n", "000000007ffffffe", 0, true, false },
		{ "one preceding byte rejects leading-zero 7fffffff", "1\r\na\r\n", "000000007fffffff", 16, false, false },
		{ "one preceding byte rejects leading-zero 7fffffff before CRLF arrives", "1\r\na\r\n", "000000007fffffff", 16, false, true },
		{ "zero preceding bytes rejects 10000000000000000", "", "10000000000000000", 9, false, false },
		{ "zero preceding bytes rejects 100000000 prefix before CRLF arrives", "", "100000000", 9, false, true },
	};
	const int32 CaseIndex = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13);
	const bool bBytewise = GENERATE(false, true);
	CAPTURE(CaseIndex, bBytewise);
	INFO(Cases[CaseIndex].Name);

	int32 HandledRequests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/chunk-size-bounds")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());

	TArray<uint8> PrefixBeforeDigits = MakeRequestOctets("POST /chunk-size-bounds HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n", {});
	PrefixBeforeDigits.Append(MakeRequestOctets(Cases[CaseIndex].PrecedingChunks, {}));

	TArray<uint8> PrefixWithoutCrlf = PrefixBeforeDigits;
	PrefixWithoutCrlf.Append(MakeRequestOctets(Cases[CaseIndex].ChunkSizeDigits, {}));

	TArray<uint8> DeclarationBytes = PrefixWithoutCrlf;
	if (!Cases[CaseIndex].bWithholdDeclarationCrlf)
	{
		DeclarationBytes.Append(MakeRequestOctets("\r\n", {}));
	}

	const int32 ExceedingPrefixBytes = PrefixBeforeDigits.Num() + Cases[CaseIndex].ExceedingDigitCount;

	TArray<int32> ReceiveSizes;
	const auto TotalReceivedBytes = [&ReceiveSizes]()
	{
		int32 Total = 0;
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			Total += ReceiveSize;
		}
		return Total;
	};
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	ServerSocket->MaximumReadSize = bBytewise ? 1 : MAX_int32;
	ServerSocket->MinimumReadSize = bBytewise ? 0 : DeclarationBytes.Num();

	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	if (!Cases[CaseIndex].bShouldAcceptDeclaration)
	{
		if (bBytewise)
		{
			// Pause response writes so we can observe the exact parser stop point before RFC 9112 Section 9.6 BeginClose()/ContinueClose() drains remaining unread socket bytes.
			BlockSocketWrites();
		}
		SendOctets(ClientSocket.Get(), DeclarationBytes);
		if (bBytewise)
		{
			TickUntil([&]() {
				return Connection->GetState() != EHttpConnectionState::AwaitingRead && Connection->GetState() != EHttpConnectionState::Reading;
			});
			REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
			CHECK(TotalReceivedBytes() == ExceedingPrefixBytes);
			for (const int32 ReceiveSize : ReceiveSizes)
			{
				CHECK(ReceiveSize == 1);
			}
			ServerSocket->bWritesBlocked = false;
		}

		TickUntil([&]() {
			bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
			return bClosed;
		});
		REQUIRE(bClosed);
		const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
		REQUIRE(BodyStart != INDEX_NONE);
		CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(TEXT("HTTP/1.1 413 ")));
		const FUTF8ToTCHAR ResponseBodyUtf8(reinterpret_cast<const ANSICHAR*>(ResponseBytes.GetData() + BodyStart), ResponseBytes.Num() - BodyStart);
		const FString ResponseBody = FString::ConstructFromPtrSize(ResponseBodyUtf8.Get(), ResponseBodyUtf8.Length());
		CHECK(ResponseBody.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request_size"), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == 0);
		REQUIRE(!ReceiveSizes.IsEmpty());
		if (Cases[CaseIndex].bWithholdDeclarationCrlf)
		{
			// No CRLF or chunk content was ever queued on the socket; total reads cannot exceed the sent digit prefix.
			CHECK(TotalReceivedBytes() == PrefixWithoutCrlf.Num());
		}
		else
		{
			// Complete declaration was pre-queued; RFC 9112 Section 9.6 BeginClose()/ContinueClose() drains any unread pre-queued bytes after rejecting on the exceeding digit.
			CHECK(TotalReceivedBytes() == DeclarationBytes.Num());
		}
		if (bBytewise)
		{
			for (const int32 ReceiveSize : ReceiveSizes)
			{
				CHECK(ReceiveSize == 1);
			}
		}
		else
		{
			CHECK(ReceiveSizes == TArray<int32>{ DeclarationBytes.Num() });
		}
		return;
	}

	SendOctets(ClientSocket.Get(), DeclarationBytes);
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed || TotalReceivedBytes() >= DeclarationBytes.Num();
	});
	REQUIRE(!bClosed);
	REQUIRE(TotalReceivedBytes() == DeclarationBytes.Num());
	for (int32 ExtraTick = 0; ExtraTick < 5; ++ExtraTick)
	{
		Connection->Tick(0.0f);
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
	}
	CHECK(!bClosed);
	CHECK(ResponseBytes.IsEmpty());
	CHECK(Connection->GetState() == EHttpConnectionState::Reading);
	CHECK(HandledRequests == 0);
	REQUIRE(!ReceiveSizes.IsEmpty());
	if (bBytewise)
	{
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			CHECK(ReceiveSize == 1);
		}
	}
	else
	{
		CHECK(ReceiveSizes == TArray<int32>{ DeclarationBytes.Num() });
	}

	const TArray<uint8> ContentPrefixBytes = MakeRequestOctets("0\r\n\r\n", {});
	const int32 ExpectedTotalBytes = DeclarationBytes.Num() + ContentPrefixBytes.Num();
	ServerSocket->MinimumReadSize = bBytewise ? 0 : ContentPrefixBytes.Num();
	SendOctets(ClientSocket.Get(), ContentPrefixBytes);
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed || TotalReceivedBytes() >= ExpectedTotalBytes;
	});
	REQUIRE(!bClosed);
	REQUIRE(TotalReceivedBytes() == ExpectedTotalBytes);
	for (int32 ExtraTick = 0; ExtraTick < 5; ++ExtraTick)
	{
		Connection->Tick(0.0f);
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
	}
	CHECK(!bClosed);
	CHECK(ResponseBytes.IsEmpty());
	CHECK(Connection->GetState() == EHttpConnectionState::Reading);
	CHECK(HandledRequests == 0);
	if (bBytewise)
	{
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			CHECK(ReceiveSize == 1);
		}
	}
	else
	{
		CHECK(ReceiveSizes == TArray<int32>{ DeclarationBytes.Num(), ContentPrefixBytes.Num() });
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server decodes complete chunked requests with leading zeros and multiple chunks", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	struct FChunkSizePositiveCase
	{
		const ANSICHAR* Name;
		const ANSICHAR* ChunkedPayload;
		const ANSICHAR* ExpectedBody;
	};
	const FChunkSizePositiveCase Cases[] = {
		{ "single chunk with leading zeros", "000000005\r\nhello\r\n00000000\r\n\r\n", "hello" },
		{ "multiple chunks with leading zeros", "000000001\r\na\r\n000000002\r\nbc\r\n0\r\n\r\n", "abc" },
		{ "empty body with leading-zero terminator", "00000000\r\n\r\n", "" },
	};
	const int32 CaseIndex = GENERATE(0, 1, 2);
	const bool bBytewise = GENERATE(false, true);
	CAPTURE(CaseIndex, bBytewise);
	INFO(Cases[CaseIndex].Name);

	const TArray<uint8> ExpectedBody = MakeRequestOctets(Cases[CaseIndex].ExpectedBody, {});
	int32 HandledRequests = 0;
	TArray<uint8> ReceivedBody;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/chunk-size-positive")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		ReceivedBody = Request.Body;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());

	TArray<uint8> RequestBytes = MakeRequestOctets("POST /chunk-size-positive HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n", {});
	RequestBytes.Append(MakeRequestOctets(Cases[CaseIndex].ChunkedPayload, {}));
	TArray<int32> ReceiveSizes;
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	ServerSocket->MaximumReadSize = bBytewise ? 1 : MAX_int32;
	ServerSocket->MinimumReadSize = bBytewise ? 0 : RequestBytes.Num();
	SendOctets(ClientSocket.Get(), RequestBytes);

	TArray<uint8> ResponseBytes;
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(ResponseBytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(ResponseBytes, BodyStart).StartsWith(TEXT("HTTP/1.1 200 ")));
	CHECK(HandledRequests == 1);
	CHECK(ReceivedBody == ExpectedBody);
	REQUIRE(!ReceiveSizes.IsEmpty());
	if (bBytewise)
	{
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			CHECK(ReceiveSize == 1);
		}
	}
	else
	{
		CHECK(ReceiveSizes == TArray<int32>{ RequestBytes.Num() });
	}
}

// RFC 9112 Sections 6.3 and 9.3.2: a request ends at its framing, so the bytes after it begin the next request.
TEST_CASE("Local http server answers requests sent together in order", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace RequestBodyTestHelpers;

	struct FSequenceCase
	{
		const TCHAR* Name;
		const TCHAR* Requests;
		TArray<FString> ExpectedLabels;
	};
	const FSequenceCase Cases[] = {
		{ TEXT("client close with a request already pending"),
			TEXT("GET /sequence HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\nGET /sequence HTTP/1.1\r\nHost: localhost\r\n\r\n"),
			{ TEXT("[1:GET:]") } },
		{ TEXT("two bodyless GET requests"),
			TEXT("GET /sequence HTTP/1.1\r\nHost: localhost\r\n\r\nGET /sequence HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
			{ TEXT("[1:GET:]"), TEXT("[2:GET:]") } },
		{ TEXT("Content-Length body followed by a request"),
			TEXT("POST /sequence HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\nfirstGET /sequence HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
			{ TEXT("[1:POST:first]"), TEXT("[2:GET:]") } },
		{ TEXT("chunked body followed by a Content-Length request"),
			TEXT("POST /sequence HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n3\r\none\r\n0\r\n\r\nPOST /sequence HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\ntwo"),
			{ TEXT("[1:POST:one]"), TEXT("[2:POST:two]") } },
		{ TEXT("empty chunked GET followed by a request"),
			TEXT("GET /sequence HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\nGET /sequence HTTP/1.1\r\nHost: localhost\r\n\r\nGET /sequence HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
			{ TEXT("[1:GET:]"), TEXT("[2:GET:]"), TEXT("[3:GET:]") } },
		{ TEXT("HTTP/1.0 keep-alive requests"),
			TEXT("POST /sequence HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\nContent-Length: 1\r\n\r\naGET /sequence HTTP/1.0\r\nHost: localhost\r\n\r\n"),
			{ TEXT("[1:POST:a]"), TEXT("[2:GET:]") } },
	};

	for (const FSequenceCase& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(Case.Name));
		TArray<FString> Handled;
		TArray<int32> ReceiveSizes;
		FHttpConnectionFixture Fixture;
		Fixture.ServerSocket->ReceiveSizes = &ReceiveSizes;
		Fixture.ServerSocket->MinimumReadSize = FCString::Strlen(Case.Requests);
		const FHttpRouteHandle Route = Fixture.Router->BindRoute(FHttpPath(TEXT("/sequence")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
			const FUTF8ToTCHAR Body(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
			const FString Label = FString::Printf(TEXT("[%d:%s:%s]"), Handled.Num() + 1, Request.Verb == EHttpServerRequestVerbs::VERB_GET ? TEXT("GET") : TEXT("POST"), *FString::ConstructFromPtrSize(Body.Get(), Body.Length()));
			Handled.Add(Label);
			OnComplete(FHttpServerResponse::Create(Label, TEXT("text/plain")));
			return true;
		}));
		REQUIRE(Route.IsValid());
		FSocket* Client = Fixture.ClientSocket.Get();
		SendRequest(Client, Case.Requests);
		TArray<uint8> Received;
		bool bClosed = false;
		Fixture.TickUntil([&]() {
			bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(Client, Received);
			return bClosed;
		});
		CHECK(bClosed);
		REQUIRE(ReceiveSizes.Num() == 1);
		CHECK(ReceiveSizes[0] == FCString::Strlen(Case.Requests));
		const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Received.GetData()), Received.Num());
		const FString Output = FString::ConstructFromPtrSize(Text.Get(), Text.Length());
		CHECK(Handled == Case.ExpectedLabels);
		CHECK(CountText(Output, TEXT(" 200 ")) == Case.ExpectedLabels.Num());
		CHECK(CountText(Output, TEXT(" 400 ")) == 0);
		int32 SearchFrom = 0;
		for (const FString& Label : Case.ExpectedLabels)
		{
			// Each response carries its own request's label, in request order.
			const int32 LabelIndex = Output.Find(TEXT("\r\n\r\n") + Label, ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchFrom);
			CHECK(LabelIndex != INDEX_NONE);
			SearchFrom = LabelIndex == INDEX_NONE ? SearchFrom : LabelIndex + 1;
		}
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server consumes a retained mixed pipeline before completing a fragmented final request", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace RequestBodyTestHelpers;
	const int32 FinalFragmentIndex = GENERATE(0, 1, 2, 3, 4, 5, 6);
	const bool bBytewiseRemainder = GENERATE(false, true);
	CAPTURE(FinalFragmentIndex, bBytewiseRemainder);
	const int32 InitialRequestCount = 192;
	TArray<FString> ExpectedBodies;
	FString InitialRequests;
	for (int32 RequestIndex = 0; RequestIndex < InitialRequestCount; ++RequestIndex)
	{
		switch (RequestIndex % 3)
		{
		case 0:
			InitialRequests += TEXT("GET /retained HTTP/1.1\r\nHost: localhost\r\n\r\n");
			ExpectedBodies.Add(FString());
			break;
		case 1:
			InitialRequests += TEXT("POST /retained HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\nfixed");
			ExpectedBodies.Add(TEXT("fixed"));
			break;
		case 2:
			InitialRequests += TEXT("POST /retained HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n5;name=value\r\nchunk\r\n0;last\r\n\r\n");
			ExpectedBodies.Add(TEXT("chunk"));
			break;
		}
	}

	FString Remainder;
	if (FinalFragmentIndex < 4)
	{
		const FString FinalRequest(TEXT("GET /retained HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
		InitialRequests += FinalRequest.Left(FinalRequest.Len() - 4 + FinalFragmentIndex);
		Remainder = FinalRequest.Right(4 - FinalFragmentIndex);
		ExpectedBodies.Add(FString());
	}
	else if (FinalFragmentIndex == 4)
	{
		InitialRequests += TEXT("POST /retained HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nContent-Length: 5\r\n\r\nfi");
		Remainder = TEXT("xed");
		ExpectedBodies.Add(TEXT("fixed"));
	}
	else if (FinalFragmentIndex == 5)
	{
		InitialRequests += TEXT("POST /retained HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n5;name=\"");
		Remainder = TEXT("value\"\r\nchunk\r\n0\r\n\r\n");
		ExpectedBodies.Add(TEXT("chunk"));
	}
	else
	{
		InitialRequests += TEXT("POST /retained HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nchunk\r\n0\r\n\r");
		Remainder = TEXT("\n");
		ExpectedBodies.Add(TEXT("chunk"));
	}

	TArray<FString> HandledBodies;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/retained")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		const FUTF8ToTCHAR Body(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
		HandledBodies.Add(FString::ConstructFromPtrSize(Body.Get(), Body.Length()));
		const FString Label = FString::Printf(TEXT("[%d:%s]"), HandledBodies.Num(), *HandledBodies.Last());
		OnComplete(FHttpServerResponse::Create(Label, TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	TArray<int32> ReceiveSizes;
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	const FTCHARToUTF8 InitialUtf8(*InitialRequests);
	const TArray<uint8> InitialBytes = MakeRequestOctets(InitialUtf8.Get(), {});
	REQUIRE(InitialBytes.Num() < 65535);
	ServerSocket->MinimumReadSize = InitialBytes.Num();
	SendOctets(ClientSocket.Get(), InitialBytes);
	TArray<uint8> ResponseBytes;
	TickUntil([&]() {
		BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return HandledBodies.Num() == InitialRequestCount && Connection->GetState() == EHttpConnectionState::Reading;
	});
	REQUIRE(HandledBodies.Num() == InitialRequestCount);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	REQUIRE(ReceiveSizes == TArray<int32>{ InitialBytes.Num() });

	const FTCHARToUTF8 RemainderUtf8(*Remainder);
	const TArray<uint8> RemainderBytes = MakeRequestOctets(RemainderUtf8.Get(), {});
	ServerSocket->MaximumReadSize = bBytewiseRemainder ? 1 : MAX_int32;
	ServerSocket->MinimumReadSize = bBytewiseRemainder ? 0 : RemainderBytes.Num();
	SendOctets(ClientSocket.Get(), RemainderBytes);
	bool bClosed = false;
	TickUntil([&]() {
		bClosed = !BodyStreamTestHelpers::ReadAvailableBytes(ClientSocket.Get(), ResponseBytes);
		return bClosed;
	});
	REQUIRE(bClosed);
	CHECK(HandledBodies == ExpectedBodies);
	REQUIRE(ReceiveSizes.Num() == (bBytewiseRemainder ? RemainderBytes.Num() + 1 : 2));
	for (int32 ReceiveIndex = 1; ReceiveIndex < ReceiveSizes.Num(); ++ReceiveIndex)
	{
		CHECK(ReceiveSizes[ReceiveIndex] == (bBytewiseRemainder ? 1 : RemainderBytes.Num()));
	}
	const FUTF8ToTCHAR ResponseUtf8(reinterpret_cast<const ANSICHAR*>(ResponseBytes.GetData()), ResponseBytes.Num());
	const FString Output = FString::ConstructFromPtrSize(ResponseUtf8.Get(), ResponseUtf8.Length());
	CHECK(CountText(Output, TEXT("HTTP/1.1 200 ")) == ExpectedBodies.Num());
	CHECK(CountText(Output, TEXT("HTTP/1.1 400 ")) == 0);
	int32 SearchFrom = 0;
	for (int32 RequestIndex = 0; RequestIndex < ExpectedBodies.Num(); ++RequestIndex)
	{
		const FString Label = FString::Printf(TEXT("\r\n\r\n[%d:%s]"), RequestIndex + 1, *ExpectedBodies[RequestIndex]);
		const int32 LabelIndex = Output.Find(Label, ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchFrom);
		REQUIRE(LabelIndex != INDEX_NONE);
		SearchFrom = LabelIndex + Label.Len();
	}
}

// RFC 9112 Sections 6.1 and 6.3: a request without chunked as its final transfer coding gets an error, then the connection closes.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects request transfer codings it cannot frame and closes the connection", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace RequestBodyTestHelpers;

	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/coding")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
		return true;
	}));

	struct FRejectedCase
	{
		const TCHAR* Request;
		const TCHAR* ExpectedStatusLine;
	};
	const FRejectedCase Cases[] = {
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\n\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked, gzip\r\n\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked;name=value\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.1 501 ") },
		{ TEXT("POST /coding HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.0 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\nz\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nabc\r\n"), TEXT("HTTP/1.1 400 ") },
		{ TEXT("POST /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n80000000\r\n"), TEXT("HTTP/1.1 413 ") },
		{ TEXT("GET /coding HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n1\r\na\r\n0\r\n\r\n"), TEXT("HTTP/1.1 400 ") },
	};
	for (const FRejectedCase& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(*FString(Case.Request).ReplaceCharWithEscapedChar()));
		FSocket* Client = ConnectTestClient();
		SendRequest(Client, Case.Request);
		FString Output;
		CHECK(HttpConformanceTestHelpers::ReadUntilServerClose(Client, HttpServerModule, TickFrequency, 180, Output));
		CHECK(Output.StartsWith(Case.ExpectedStatusLine));
		CHECK(HandledRequests == 0);
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server recognizes 100-continue only outside quoted Expect values", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const bool bStandalone = GENERATE(false, true);
	CAPTURE(bStandalone);
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/quoted-expect")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	const FString Header = FString::Printf(TEXT("POST /quoted-expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nExpect: example=\"say \\\"hello\\\", 100-continue, please\"%s\r\n\r\n"), bStandalone ? TEXT(", 100-continue") : TEXT(""));
	SendRequest(ClientSocket.Get(), Header);
	REQUIRE(WaitForServerReadableBytes(Header.Len()));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	FString Output;
	const FString Interim = bStandalone ? TEXT("HTTP/1.1 100 Continue\r\n\r\n") : TEXT("");
	if (bStandalone)
	{
		TickUntil([this, &Output, &Interim]() { ReadResponse(Output); return Output == Interim; });
	}
	ReadResponse(Output);
	CHECK(Output == Interim);
	SendRequest(ClientSocket.Get(), TEXT("body"));
	TickUntil([this, &Output]() { ReadResponse(Output); return Output.EndsWith(TEXT("\r\n\r\ndone")); });
	CHECK(Output.StartsWith(Interim + TEXT("HTTP/1.1 200 ")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\ndone")));
}

// RFC 9110 Section 10.1.1: an origin server sends 100 (Continue) without waiting for the content, then a final response.
TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server sends 100 Continue before the expected request content", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace RequestBodyTestHelpers;

	TArray<TArray<uint8>> Bodies;
	StartServerWithHandler(FHttpPath(TEXT("/expect")), EHttpServerRequestVerbs::VERB_POST | EHttpServerRequestVerbs::VERB_PUT, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Bodies.Add(Request.Body);
		TArray<uint8> Echo = Request.Body;
		OnComplete(FHttpServerResponse::Create(MoveTemp(Echo), TEXT("text/plain")));
		return true;
	}));
	const FString ContinueResponse(TEXT("HTTP/1.1 100 Continue\r\n\r\n"));

	struct FContinueCase
	{
		const TCHAR* Name;
		const TCHAR* HeaderSection;
		const TCHAR* Content;
	};
	const FContinueCase Cases[] = {
		{ TEXT("Content-Length"), TEXT("PUT /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 7\r\nExpect: 100-continue\r\n\r\n"), TEXT("payload") },
		{ TEXT("chunked"), TEXT("POST /expect HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nExpect: 100-Continue\r\n\r\n"), TEXT("7\r\npayload\r\n0\r\n\r\n") },
		{ TEXT("list member"), TEXT("POST /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 7\r\nExpect: , 100-CONTINUE\r\n\r\n"), TEXT("payload") },
	};
	for (const FContinueCase& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(Case.Name));
		Bodies.Reset();
		FSocket* Client = ConnectTestClient();
		SendRequest(Client, Case.HeaderSection);
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Output += ReadAvailable(Client, 0.01f);
			return Output.Contains(ContinueResponse);
		});
		// The interim response arrives before any content is sent, and the handler still waits for the content.
		CHECK(Output.Equals(ContinueResponse, ESearchCase::CaseSensitive));
		CHECK(Bodies.Num() == 0);

		SendRequest(Client, Case.Content);
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Output += ReadAvailable(Client, 0.01f);
			return Output.EndsWith(TEXT("\r\n\r\npayload"), ESearchCase::CaseSensitive);
		});
		CHECK(Output.StartsWith(ContinueResponse + TEXT("HTTP/1.1 200 ")));
		CHECK(Output.EndsWith(TEXT("\r\n\r\npayload"), ESearchCase::CaseSensitive));
		CHECK(CountText(Output, TEXT("HTTP/1.1 100")) == 1);
		REQUIRE(Bodies.Num() == 1);
		CHECK(Bodies[0] == TArray<uint8>(reinterpret_cast<const uint8*>("payload"), 7));

		// The connection stays persistent, and a request without Expect gets no interim response.
		Output.Reset();
		SendRequest(Client, TEXT("POST /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n\r\nnext"));
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Output += ReadAvailable(Client, 0.01f);
			return Output.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
		});
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200 ")));
		CHECK(CountText(Output, TEXT("HTTP/1.1 100")) == 0);
	}

	struct FNoContinueCase
	{
		const TCHAR* Name;
		const TCHAR* Request;
		const TCHAR* ExpectedStart;
		const TCHAR* ExpectedEnd;
		bool bAllowsContinue = false;
	};
	const FNoContinueCase NoContinueCases[] = {
		// RFC 9110 Section 10.1.1: a server ignores 100-continue in an HTTP/1.0 request.
		{ TEXT("HTTP/1.0"), TEXT("PUT /expect HTTP/1.0\r\nHost: localhost\r\nContent-Length: 7\r\nExpect: 100-continue\r\n\r\npayload"), TEXT("HTTP/1.0 200 "), TEXT("\r\n\r\npayload") },
		// The framing indicates no content.
		{ TEXT("no content"), TEXT("POST /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nExpect: 100-continue\r\n\r\n"), TEXT("HTTP/1.1 200 "), TEXT("\r\n\r\n") },
		// TCP can deliver the header section before content from the same send.
		{ TEXT("content already sent"), TEXT("PUT /expect HTTP/1.1\r\nHost: localhost\r\nContent-Length: 7\r\nExpect: 100-continue\r\n\r\npayload"), TEXT("HTTP/1.1 200 "), TEXT("\r\n\r\npayload"), true },
		// The header section alone determines the final status.
		{ TEXT("immediate final status"), TEXT("POST /expect HTTP/1.1\r\nHost: localhost\r\nExpect: 100-continue\r\n\r\n"), TEXT("HTTP/1.1 411 "), nullptr },
	};
	for (const FNoContinueCase& Case : NoContinueCases)
	{
		INFO(TCHAR_TO_UTF8(Case.Name));
		FSocket* Client = ConnectTestClient();
		SendRequest(Client, Case.Request);
		FString Output;
		TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
			Output += ReadAvailable(Client, 0.01f);
			return Output.Contains(TEXT("\r\n\r\n")) && (Case.ExpectedEnd == nullptr || Output.EndsWith(Case.ExpectedEnd, ESearchCase::CaseSensitive));
		});
		const int32 ContinueCount = CountText(Output, TEXT(" 100 "));
		if (Case.bAllowsContinue && ContinueCount == 1)
		{
			CHECK(Output.StartsWith(ContinueResponse + Case.ExpectedStart));
		}
		else
		{
			CHECK(Output.StartsWith(Case.ExpectedStart));
			CHECK(ContinueCount == 0);
		}
		if (Case.ExpectedEnd)
		{
			CHECK(Output.EndsWith(Case.ExpectedEnd, ESearchCase::CaseSensitive));
		}
	}
}

TEST_CASE("Http server field syntax accepts RFC 9110 field names and values", HTTP_TAG)
{
	using namespace UE::HttpServer::FieldSyntax;
	const FString Nul = FString::ConstructFromPtrSize(TEXT("a\0b"), 3);
	const FString Unpaired = FString::ConstructFromPtrSize(TEXT("\xD800"), 1);

	CHECK(IsFieldName(TEXT("Content-Type")));
	CHECK(IsFieldName(TEXT("!#$%&'*+-.^_`|~09AZaz")));
	for (const TCHAR* Name : { TEXT(""), TEXT("Bad Name"), TEXT("Bad:Name"), TEXT("Bad\tName"), TEXT("Bad\r\nName"), TEXT("(Name)"), TEXT("Na\"me"), TEXT("N\u00E4me"), TEXT("Name\x7F") })
	{
		INFO(TCHAR_TO_UTF8(*FString(Name).ReplaceCharWithEscapedChar()));
		CHECK(!IsFieldName(Name));
	}

	for (const TCHAR* Value : { TEXT(""), TEXT("text/plain; charset=utf-8"), TEXT("a\tb"), TEXT(" padded "), TEXT("\"quoted, list\""), TEXT("Gr\u00FC\u00DFe \u2603"), TEXT("\u00FF") })
	{
		INFO(TCHAR_TO_UTF8(*FString(Value).ReplaceCharWithEscapedChar()));
		CHECK(IsFieldValue(Value));
	}
	CHECK(IsFieldValue(Unpaired));
	for (const TCHAR* Value : { TEXT("a\rb"), TEXT("a\nb"), TEXT("a\r\n b"), TEXT("a\x01"), TEXT("\x1F"), TEXT("a\x7F") })
	{
		INFO(TCHAR_TO_UTF8(*FString(Value).ReplaceCharWithEscapedChar()));
		CHECK(!IsFieldValue(Value));
	}
	CHECK(!IsFieldValue(Nul));

	FString FieldError;
	FHttpServerResponse Response;
	TMap<FString, TArray<FString>>& Headers = Response.Headers;
	Headers.Add(TEXT("X-Valid"), { TEXT("one"), TEXT("two") });
	Headers.Add(TEXT("Vary"), { TEXT("Accept"), TEXT("Origin") });
	Headers.Add(TEXT("Set-Cookie"), { TEXT("first=1"), TEXT("second=2") });
	CHECK(FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	TArray<FString>& EntityTags = Headers.Add(TEXT("eTaG"), { TEXT("\"first\"") });
	CHECK(FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	EntityTags.Add(TEXT("\"second\""));
	CHECK(!FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	CHECK(FieldError == TEXT("Duplicate singleton field eTaG"));
	Headers.Remove(TEXT("ETag"));
	TArray<FString>& Dispositions = Headers.Add(TEXT("Content-Disposition"), { TEXT("attachment; filename=\"first.txt\"") });
	CHECK(FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	Dispositions.Add(TEXT("inline"));
	CHECK(!FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	Headers.Remove(TEXT("Content-Disposition"));
	Headers.Add(TEXT("Bad Name"), {});
	CHECK(FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	Headers.FindChecked(TEXT("Bad Name")).Add(TEXT("value"));
	CHECK(!FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	Headers.Remove(TEXT("Bad Name"));
	Headers.FindChecked(TEXT("X-Valid")).Add(TEXT("three\r\n"));
	CHECK(!FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	CHECK(FieldError == TEXT("Invalid value for X-Valid"));
	Headers.Remove(TEXT("X-Valid"));
	Response.Code = UE::HttpServer::Private::UpgradeRequired;
	CHECK(!FHttpConnectionResponseWriteContext::HasOnlyValidFields(Response, FieldError));
	CHECK(FieldError == TEXT("Missing Upgrade field for HTTP 426"));
}

namespace ResponseFieldTestHelpers
{
	struct FInvalidFieldCase
	{
		const TCHAR* Description;
		FString Name;
		FString Value;
	};

	static TArray<FInvalidFieldCase> MakeInvalidFieldCases()
	{
		return {
			{ TEXT("empty name"), TEXT(""), TEXT("value") },
			{ TEXT("space in name"), TEXT("X Name"), TEXT("value") },
			{ TEXT("colon in name"), TEXT("X:Name"), TEXT("value") },
			{ TEXT("non-ASCII name"), TEXT("X-N\u00E4me"), TEXT("value") },
			{ TEXT("CR in value"), TEXT("X-Field"), TEXT("a\rb") },
			{ TEXT("LF in value"), TEXT("X-Field"), TEXT("a\nb") },
			{ TEXT("CRLF in value"), TEXT("X-Field"), TEXT("a\r\nb") },
			{ TEXT("NUL in value"), TEXT("X-Field"), FString::ConstructFromPtrSize(TEXT("a\0b"), 3) },
			{ TEXT("other CTL in value"), TEXT("X-Field"), TEXT("a\x01") },
			{ TEXT("DEL in value"), TEXT("X-Field"), TEXT("a\x7F") },
		};
	}

	static bool ContainsBytes(const TArray<uint8>& Haystack, const FString& Text)
	{
		const FTCHARToUTF8 Utf8(*Text);
		const int32 Length = Utf8.Length();
		for (int32 Index = 0; Index + Length <= Haystack.Num(); ++Index)
		{
			if (FMemory::Memcmp(Haystack.GetData() + Index, Utf8.Get(), Length) == 0)
			{
				return true;
			}
		}
		return false;
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server replaces a response with an invalid field with one 500 and keeps the connection", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	using namespace ResponseFieldTestHelpers;
	const TArray<FInvalidFieldCase> Cases = MakeInvalidFieldCases();
	const int32 CaseIndex = GENERATE(0, 1, 2, 3, 4, 5, 6, 7, 8, 9);
	REQUIRE(Cases.IsValidIndex(CaseIndex));
	const FInvalidFieldCase& Case = Cases[CaseIndex];
	INFO(TCHAR_TO_UTF8(Case.Description));
	const bool bHead = GENERATE(false, true);
	CAPTURE(bHead);
	int32 Requests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/invalid_field")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++Requests;
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(Requests == 1 ? TEXT("app-body") : TEXT("next")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("X-Marker"), { TEXT("kept") });
		if (Requests == 1)
		{
			Response->Headers.Add(Case.Name, { Case.Value });
		}
		OnComplete(MoveTemp(Response));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), FString::Printf(TEXT("%s /invalid_field HTTP/1.1\r\nHost: localhost\r\n\r\n"), bHead ? TEXT("HEAD") : TEXT("GET")));
	FString Output;
	TickUntil([&]() {
		ReadResponse(Output);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.Contains(TEXT("\r\n\r\n")) && (bHead || Output.EndsWith(TEXT("}")));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(1024).ReplaceCharWithEscapedChar()));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 500"), ESearchCase::CaseSensitive));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 1);
	CHECK(CountOccurrences(Output, TEXT("\r\n\r\n")) == 1);
	CHECK(!Output.Contains(TEXT("x-marker"), ESearchCase::IgnoreCase));
	CHECK(!Output.Contains(TEXT("app-body"), ESearchCase::CaseSensitive));
	if (bHead)
	{
		CHECK(Output.EndsWith(TEXT("\r\n\r\n"), ESearchCase::CaseSensitive));
	}
	else
	{
		CHECK(Output.Contains(TEXT("invalid_response_field"), ESearchCase::CaseSensitive));
	}

	SendRequest(ClientSocket.Get(), TEXT("GET /invalid_field HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	FString NextOutput;
	TickUntil([&]() {
		ReadResponse(NextOutput);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive);
	});
	CHECK(NextOutput.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
	CHECK(NextOutput.Contains(TEXT("\r\nX-Marker: kept\r\n"), ESearchCase::CaseSensitive));
	CHECK(NextOutput.EndsWith(TEXT("\r\n\r\nnext"), ESearchCase::CaseSensitive));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server writes valid response field octets unchanged", HTTP_TAG)
{
	using namespace BodyStreamTestHelpers;
	using namespace ResponseFieldTestHelpers;
	using namespace SseTestHelpers;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/valid_fields")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain; charset=utf-8"));
		Response->Headers.Add(TEXT("X-Unicode"), { TEXT("Gr\u00FC\u00DFe \u2603") });
		Response->Headers.Add(TEXT("X-Tab"), { TEXT("a\tb") });
		Response->Headers.Add(TEXT("X-Empty"), { TEXT("") });
		Response->Headers.Add(TEXT("!#$%&'*+-.^_`|~"), { TEXT("token") });
		Response->Headers.Add(TEXT("X-Repeated"), { TEXT("one"), TEXT("two") });
		OnComplete(MoveTemp(Response));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /valid_fields HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TArray<uint8> Received;
	TickUntil([&]() {
		ReadAvailableBytes(ClientSocket.Get(), Received);
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && Received.Num() >= 2 && Received.Last(1) == 'o' && Received.Last() == 'k';
	});
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(ContainsBytes(Received, TEXT("HTTP/1.1 200")));
	// UTF-8 octets above %x7F are obs-text, so Unicode application text keeps its encoded bytes.
	CHECK(ContainsBytes(Received, TEXT("\r\nX-Unicode: Gr\u00FC\u00DFe \u2603\r\n")));
	CHECK(ContainsBytes(Received, TEXT("\r\nX-Tab: a\tb\r\n")));
	CHECK(ContainsBytes(Received, TEXT("\r\nX-Empty: \r\n")));
	CHECK(ContainsBytes(Received, TEXT("\r\n!#$%&'*+-.^_`|~: token\r\n")));
	CHECK(ContainsBytes(Received, TEXT("\r\nX-Repeated: one\r\nX-Repeated: two\r\n")));
	CHECK(ContainsBytes(Received, TEXT("\r\n\r\nok")));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server replaces a stream opener with an invalid field and keeps continuation fields out of the stream", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	FHttpResultCallback Callback;
	int32 Requests = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/invalid_field_stream")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++Requests;
		Callback = OnComplete;
		TUniquePtr<FHttpServerResponse> Opener = MakeStreamOpener(TEXT("open"));
		if (Requests == 1)
		{
			Opener->Headers.Add(TEXT("X-Field"), { TEXT("a\r\nb") });
		}
		OnComplete(MoveTemp(Opener));
		return true;
	}));
	REQUIRE(Route.IsValid());

	SECTION("An opener with an invalid field gets one 500 and its continuations are dropped")
	{
		SendRequest(ClientSocket.Get(), TEXT("GET /invalid_field_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		FString Output;
		TickUntil([&]() {
			ReadResponse(Output);
			return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(TEXT("}"));
		});
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
		REQUIRE(static_cast<bool>(Callback));
		Callback(MakeContinuation(TEXT("late"), false));
		Connection->Tick(0.0f);
		ReadResponse(Output);
		INFO(TCHAR_TO_UTF8(*Output.Left(1024).ReplaceCharWithEscapedChar()));
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 500"), ESearchCase::CaseSensitive));
		CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 1);
		CHECK(Output.Contains(TEXT("invalid_response_field"), ESearchCase::CaseSensitive));
		CHECK(!Output.Contains(TEXT("open"), ESearchCase::CaseSensitive));
		CHECK(!Output.Contains(TEXT("late"), ESearchCase::CaseSensitive));
		CHECK(!Output.Contains(TEXT("chunked"), ESearchCase::IgnoreCase));
	}

	SECTION("A continuation is not checked, because it writes no field lines")
	{
		Requests = 1;
		SendRequest(ClientSocket.Get(), TEXT("GET /invalid_field_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		FString Output;
		TickUntil([&]() {
			ReadResponse(Output);
			return Output.EndsWith(TEXT("4\r\nopen\r\n"), ESearchCase::CaseSensitive);
		});
		REQUIRE(static_cast<bool>(Callback));
		TUniquePtr<FHttpServerResponse> Middle = MakeContinuation(TEXT("mid"), true);
		Middle->Headers.Add(TEXT("X Ignored"), { TEXT("a\r\nb") });
		Callback(MoveTemp(Middle));
		Callback(MakeContinuation(TEXT("end"), false));
		TickUntil([&]() {
			ReadResponse(Output);
			return Connection->GetState() == EHttpConnectionState::AwaitingRead && Output.EndsWith(TEXT("0\r\n\r\n"), ESearchCase::CaseSensitive);
		});
		ReadResponse(Output);
		INFO(TCHAR_TO_UTF8(*Output.Left(1024).ReplaceCharWithEscapedChar()));
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
		CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 1);
		CHECK(Output.EndsWith(TEXT("\r\n\r\n4\r\nopen\r\n3\r\nmid\r\n3\r\nend\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
		CHECK(!Output.Contains(TEXT("Ignored"), ESearchCase::CaseSensitive));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server answers a handler field outside the field syntax with a 500", HTTP_TAG)
{
	using namespace SseTestHelpers;
	StartServerWithHandler(FHttpPath(TEXT("/invalid_field_module")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("app-body")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("X-Field"), { TEXT("a\nb") });
		OnComplete(MoveTemp(Response));
		return true;
	}));
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /invalid_field_module HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("invalid_response_field"));
	INFO(TCHAR_TO_UTF8(*Output.Left(1024).ReplaceCharWithEscapedChar()));
	CHECK(Output.StartsWith(TEXT("HTTP/1.1 500"), ESearchCase::CaseSensitive));
	CHECK(Output.Contains(TEXT("invalid_response_field"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(TEXT("app-body"), ESearchCase::CaseSensitive));
	CHECK(!Output.Contains(TEXT("x-field"), ESearchCase::IgnoreCase));
}

// ---------------------------------------------------------------------------------------------------------------------
// BEGIN request-target, Host and request-line conformance tests (RFC 9110 Sections 7.2 and 9.1, RFC 9112 Sections 3 to 3.2.4)
//
// These cases only assert status codes and error codes. The HTTP version that error responses carry is tested elsewhere.
// ---------------------------------------------------------------------------------------------------------------------

namespace HttpRequestTargetConformanceTests
{
	static int32 GetResponseStatusCode(const FString& Output)
	{
		const int32 LineEnd = Output.Find(TEXT("\r\n"), ESearchCase::CaseSensitive);
		const FString StatusLine = LineEnd == INDEX_NONE ? Output : Output.Left(LineEnd);
		TArray<FString> Parts;
		StatusLine.ParseIntoArray(Parts, TEXT(" "), true);
		return Parts.Num() >= 2 ? FCString::Atoi(*Parts[1]) : 0;
	}

	static FString GetHostValue(const FHttpServerRequest& Request)
	{
		const TArray<FString>* Hosts = Request.Headers.Find(TEXT("host"));
		if (!Hosts)
		{
			return TEXT("<none>");
		}
		return Hosts->Num() == 1 ? (*Hosts)[0] : FString::Printf(TEXT("<%d values>"), Hosts->Num());
	}

	static FString GetQueryValue(const FHttpServerRequest& Request)
	{
		const FString* Value = Request.QueryParams.Find(TEXT("q"));
		return Value ? *Value : FString(TEXT("<none>"));
	}

	static FString DescribeRequest(const FHttpServerRequest& Request)
	{
		return FString::Printf(TEXT("%s|%s|%s|end"), *Request.FullPath.GetPath(), *GetHostValue(Request), *GetQueryValue(Request));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server accepts legacy request syntax only in compatibility mode", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	const bool bStrict = GENERATE(true, false);
	CAPTURE(bStrict);
	FScopedCVar<bool> StrictParsing(TEXT("HTTPServer.StrictParsingEnabled"), bStrict);
	StartServerWithHandler(FHttpPath(TEXT("/legacy")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString(TEXT("accepted")), TEXT("text/plain")));
		return true;
	}));
	for (const TCHAR* Request : { TEXT("get /legacy HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("GET  /legacy HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("GET /legacy HTTP/1.1\r\n\r\n"), TEXT("GET /legacy HTTP/1.1\r\nHost:\r\n\r\n"), TEXT("GET /legacy?q=<value> HTTP/1.1\r\nHost: localhost\r\n\r\n") })
	{
		INFO(TCHAR_TO_UTF8(*FString(Request).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Request, bStrict ? TEXT("}") : TEXT("accepted"));
		const int32 ExpectedStatus = bStrict ? (Request[0] == TEXT('g') ? 501 : 400) : 200;
		CHECK(GetResponseStatusCode(Output) == ExpectedStatus);
	}
	const FString UnknownResponse = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("UNKNOWN /legacy HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("}"));
	CHECK(GetResponseStatusCode(UnknownResponse) == 501);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects missing, repeated and invalid Host fields", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/host")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(DescribeRequest(Request), TEXT("text/plain")));
		return true;
	}));

	const TCHAR* InvalidRequests[] = {
		TEXT("GET /host HTTP/1.1\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost:\r\n\r\n"),
		TEXT("GET /host HTTP/1.0\r\nHost:\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nAccept: */*\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost\r\nHost: localhost\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost\r\nhOST: other.example\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost:\r\nHost: localhost\r\n\r\n"),
		TEXT("GET /host HTTP/1.0\r\nHost: localhost\r\nHost: other.example\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: a b\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost/path\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost?query\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: user@localhost\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: :9000\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: ::1\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost:90a\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: localhost:90:00\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: ex%zzample\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: example%4\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [::1\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [::1]x\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [::1]:9000]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [1::2::3]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [1:2:3:4:5:6:7:8:9]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [12345::1]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [127.0.0.1]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: [v.x]\r\n\r\n"),
		TEXT("GET /host HTTP/1.1\r\nHost: caf\u00e9.example\r\n\r\n"),
	};
	for (const TCHAR* RequestText : InvalidRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("invalid_host_header"));
		CHECK(GetResponseStatusCode(Output) == 400);
		CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.invalid_host_header")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}

	const FString DefaultAuthority = FString::Printf(TEXT("127.0.0.1:%u"), LocalHttpServerPort);
	const FString HostlessResponse = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /host HTTP/1.0\r\n\r\n"), TEXT("|end"));
	CHECK(GetResponseStatusCode(HostlessResponse) == 200);
	CHECK(HostlessResponse.EndsWith(FString::Printf(TEXT("\r\n\r\n/host|%s|<none>|end"), *DefaultAuthority), ESearchCase::CaseSensitive));

	struct FValidHost
	{
		const TCHAR* Request;
		const TCHAR* ExpectedHost;
	};
	const FValidHost ValidRequests[] = {
		{TEXT("GET /host HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("localhost")},
		{TEXT("GET /host HTTP/1.1\r\nhost: localhost:9000\r\n\r\n"), TEXT("localhost:9000")},
		{TEXT("GET /host HTTP/1.1\r\nHost: localhost:\r\n\r\n"), TEXT("localhost:")},
		{TEXT("GET /host HTTP/1.1\r\nHost: 127.0.0.1:9000\r\n\r\n"), TEXT("127.0.0.1:9000")},
		{TEXT("GET /host HTTP/1.1\r\nHost: [::1]:9000\r\n\r\n"), TEXT("[::1]:9000")},
		{TEXT("GET /host HTTP/1.1\r\nHost: [::ffff:127.0.0.1]\r\n\r\n"), TEXT("[::ffff:127.0.0.1]")},
		{TEXT("GET /host HTTP/1.1\r\nHost: [1:2:3:4:5:6:7:8]\r\n\r\n"), TEXT("[1:2:3:4:5:6:7:8]")},
		{TEXT("GET /host HTTP/1.1\r\nHost: [v1.fe80::a+en1]\r\n\r\n"), TEXT("[v1.fe80::a+en1]")},
		{TEXT("GET /host HTTP/1.1\r\nHost: Ex%41mple.COM\r\n\r\n"), TEXT("Ex%41mple.COM")},
		{TEXT("GET /host HTTP/1.1\r\nHost: my-host_name.~example\r\n\r\n"), TEXT("my-host_name.~example")},
		{TEXT("GET /host HTTP/1.1\r\nHost: \t localhost \t\r\n\r\n"), TEXT("localhost")},
		{TEXT("GET /host HTTP/1.0\r\nHost: localhost\r\n\r\n"), TEXT("localhost")},
	};
	for (const FValidHost& Valid : ValidRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(Valid.Request).ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Valid.Request, TEXT("|end"));
		CHECK(GetResponseStatusCode(Output) == 200);
		CHECK(Output.EndsWith(FString::Printf(TEXT("\r\n\r\n/host|%s|<none>|end"), Valid.ExpectedHost), ESearchCase::CaseSensitive));
		CHECK(HandledRequests == PreviousHandledRequests + 1);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server routes absolute-form targets by path and target authority", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/abs")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(DescribeRequest(Request), TEXT("text/plain")));
		return true;
	}));

	struct FAbsoluteTarget
	{
		FString Request;
		FString ExpectedDescription;
	};
	const FString Authority = FString::Printf(TEXT("localhost:%u"), LocalHttpServerPort);
	const FAbsoluteTarget Cases[] = {
		// The origin-form control and its absolute-form equivalent reach the same route with the same fields.
		{FString::Printf(TEXT("GET /abs?q=1 HTTP/1.1\r\nHost: %s\r\n\r\n"), *Authority), FString::Printf(TEXT("/abs|%s|1|end"), *Authority)},
		{FString::Printf(TEXT("GET http://%s/abs?q=1 HTTP/1.1\r\nHost: %s\r\n\r\n"), *Authority, *Authority), FString::Printf(TEXT("/abs|%s|1|end"), *Authority)},
		// The target authority replaces a different or empty Host field.
		{FString::Printf(TEXT("GET http://%s/abs?q=2 HTTP/1.1\r\nHost: other.example\r\n\r\n"), *Authority), FString::Printf(TEXT("/abs|%s|2|end"), *Authority)},
		{FString::Printf(TEXT("GET http://%s/abs HTTP/1.1\r\nHost:\r\n\r\n"), *Authority), FString::Printf(TEXT("/abs|%s|<none>|end"), *Authority)},
		{TEXT("GET HTTP://Example.COM/abs HTTP/1.1\r\nHost: other.example\r\n\r\n"), TEXT("/abs|Example.COM|<none>|end")},
		{TEXT("GET http://[::1]:9000/abs?q=3 HTTP/1.1\r\nHost: [::1]:9000\r\n\r\n"), TEXT("/abs|[::1]:9000|3|end")},
		{TEXT("GET http://127.0.0.1/abs HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"), TEXT("/abs|127.0.0.1|<none>|end")},
		{TEXT("GET http://example.com:/abs HTTP/1.1\r\nHost: example.com:\r\n\r\n"), TEXT("/abs|example.com:|<none>|end")},
		// Query delimiters split after the authority, and each value is decoded once.
		{TEXT("GET http://example.com/abs?q=[value] HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/abs|example.com|[value]|end")},
		{TEXT("GET /abs?q={a}|b^c\\d HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/abs|example.com|{a}|b^c\\d|end")},
		{TEXT("GET http://example.com/abs?q=a%3Fb&r=c HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/abs|example.com|a?b|end")},
		{TEXT("GET http://example.com/abs?q=x?y HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/abs|example.com|x?y|end")},
		{TEXT("GET http://example.com/abs/ HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/abs|example.com|<none>|end")},
		// HTTP/1.0 does not require Host; the target still supplies the authority.
		{TEXT("GET http://example.com/abs HTTP/1.0\r\n\r\n"), TEXT("/abs|example.com|<none>|end")},
	};
	for (const FAbsoluteTarget& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(*Case.Request.ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Case.Request, TEXT("|end"));
		CHECK(GetResponseStatusCode(Output) == 200);
		CHECK(Output.EndsWith(TEXT("\r\n\r\n") + Case.ExpectedDescription, ESearchCase::CaseSensitive));
		CHECK(HandledRequests == PreviousHandledRequests + 1);
	}

	{
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET HTTPS://example.com:8443/abs HTTP/1.1\r\nHost: example.com:8443\r\n\r\n"), TEXT("misdirected_request"));
		CHECK(GetResponseStatusCode(Output) == 421);
		CHECK(HandledRequests == PreviousHandledRequests);
	}

	// A received Host field is still validated for absolute-form targets before the authority replaces it.
	{
		const int32 PreviousHandledRequests = HandledRequests;
		for (const TCHAR* RequestText : {
			TEXT("GET http://example.com/abs HTTP/1.1\r\n\r\n"),
			TEXT("GET http://example.com/abs HTTP/1.1\r\nHost: example.com\r\nHost: example.com\r\n\r\n"),
			TEXT("GET http://example.com/abs HTTP/1.1\r\nHost: a b\r\n\r\n") })
		{
			INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
			const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("invalid_host_header"));
			CHECK(GetResponseStatusCode(Output) == 400);
			CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.invalid_host_header")));
		}
		CHECK(HandledRequests == PreviousHandledRequests);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server maps empty absolute-form paths", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	StartServerWithHandler(FHttpPath(TEXT("/unused")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback&) {
		return false;
	}));
	const FDelegateHandle Preprocessor = HttpRouter->RegisterRequestPreprocessor(FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		OnComplete(FHttpServerResponse::Create(DescribeRequest(Request), TEXT("text/plain")));
		return true;
	}));
	ON_SCOPE_EXIT { HttpRouter->UnregisterRequestPreprocessor(Preprocessor); };

	struct FEmptyPathTarget
	{
		const TCHAR* Request;
		const TCHAR* ExpectedDescription;
	};
	const FEmptyPathTarget Cases[] = {
		// RFC 9110 Section 4.2.3: an empty path is "/" except as the target of OPTIONS.
		{TEXT("GET http://example.com HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/|example.com|<none>|end")},
		{TEXT("GET http://example.com?q=1 HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/|example.com|1|end")},
		{TEXT("GET http://example.com/ HTTP/1.1\r\nHost: example.com\r\n\r\n"), TEXT("/|example.com|<none>|end")},
		// RFC 9112 Section 3.2.4: OPTIONS with an empty path and no query is the asterisk-form request.
		{TEXT("OPTIONS * HTTP/1.1\r\nHost: example.com:8001\r\n\r\n"), TEXT("*|example.com:8001|<none>|end")},
		{TEXT("OPTIONS http://example.com:8001 HTTP/1.1\r\nHost: example.com:8001\r\n\r\n"), TEXT("*|example.com:8001|<none>|end")},
		{TEXT("OPTIONS http://example.com:8001/ HTTP/1.1\r\nHost: example.com:8001\r\n\r\n"), TEXT("/|example.com:8001|<none>|end")},
		{TEXT("OPTIONS http://example.com:8001?q=2 HTTP/1.1\r\nHost: example.com:8001\r\n\r\n"), TEXT("/|example.com:8001|2|end")},
	};
	for (const FEmptyPathTarget& Case : Cases)
	{
		INFO(TCHAR_TO_UTF8(*FString(Case.Request).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Case.Request, TEXT("|end"));
		CHECK(GetResponseStatusCode(Output) == 200);
		CHECK(Output.EndsWith(FString(TEXT("\r\n\r\n")) + Case.ExpectedDescription, ESearchCase::CaseSensitive));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects invalid request targets", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/abs")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(DescribeRequest(Request), TEXT("text/plain")));
		return true;
	}));

	const TCHAR* InvalidTargets[] = {
		TEXT("http:///abs"),
		TEXT("http://:9000/abs"),
		TEXT("https:///abs"),
		TEXT("https://:443/abs"),
		TEXT("http://user@example.com/abs"),
		TEXT("http://user:secret@example.com/abs"),
		TEXT("ftp://example.com:abc/abs"),
		TEXT("ftp://user@@example.com/abs"),
		TEXT("urn:example:abs%G0"),
		TEXT("http:/abs"),
		TEXT("http:abs"),
		TEXT("1http://example.com/abs"),
		TEXT("http://example.com#fragment"),
		TEXT("http://example.com/abs#fragment"),
		TEXT("/abs#fragment"),
		TEXT("/abs/%"),
		TEXT("/abs?name=%G0"),
		TEXT("http://example.com/abs/[value]"),
		TEXT("/abs?name=<value>"),
		TEXT("/abs?name=#fragment"),
		TEXT("http://[::1/abs"),
		TEXT("http://exa%zzmple/abs"),
		TEXT("http://example.com:8a/abs"),
		TEXT("http://exa\"mple/abs"),
		TEXT("*"),
		TEXT("abs"),
		TEXT("/abs\x7f"),
	};
	for (const TCHAR* Target : InvalidTargets)
	{
		const FString RequestText = FString::Printf(TEXT("GET %s HTTP/1.1\r\nHost: example.com\r\n\r\n"), Target);
		INFO(TCHAR_TO_UTF8(*RequestText.ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("errors.com.epicgames.httpserver."));
		CHECK(GetResponseStatusCode(Output) == 400);
		CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}

	const TCHAR* MisdirectedRequests[] = {
		TEXT("GET ftp://user:password@example.com/abs HTTP/1.1\r\nHost: example.com\r\n\r\n"),
		TEXT("GET urn:example:abs HTTP/1.1\r\nHost:\r\n\r\n"),
		TEXT("GET example.com:80 HTTP/1.1\r\nHost:\r\n\r\n"),
	};
	for (const TCHAR* RequestText : MisdirectedRequests)
	{
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("errors.com.epicgames.httpserver."));
		CHECK(GetResponseStatusCode(Output) == 421);
		CHECK(HandledRequests == 0);
	}

	// The server-wide OPTIONS form stays reserved for OPTIONS and still reaches routing, where no resource matches.
	const FString AsteriskOutput = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("OPTIONS * HTTP/1.1\r\nHost: example.com\r\n\r\n"));
	CHECK(GetResponseStatusCode(AsteriskOutput) == 404);
	CHECK(HandledRequests == 0);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server requires a host and a valid port for CONNECT", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	StartServerWithHandler(FHttpPath(TEXT("/connect")), EHttpServerRequestVerbs::VERB_CONNECT, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		OnComplete(FHttpServerResponse::Create(FString(TEXT("handled")), TEXT("text/plain")));
		return true;
	}));

	for (const TCHAR* Target : { TEXT("/connect"), TEXT("example.com"), TEXT("example.com:"), TEXT("example.com:0"), TEXT("example.com:65536"), TEXT("example.com:https"), TEXT(":443"), TEXT("[::1]") })
	{
		const FString RequestText = FString::Printf(TEXT("CONNECT %s HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n"), Target);
		INFO(TCHAR_TO_UTF8(Target));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("errors.com.epicgames.httpserver."));
		CHECK(GetResponseStatusCode(Output) == 400);
		CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request_target")));
	}

	for (const TCHAR* Target : { TEXT("example.com:1"), TEXT("example.com:65535"), TEXT("[::1]:443") })
	{
		const FString RequestText = FString::Printf(TEXT("CONNECT %s HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n"), Target);
		INFO(TCHAR_TO_UTF8(Target));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText);
		CHECK(GetResponseStatusCode(Output) == 404);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server declines unsupported protocol transitions", HTTP_TAG)
{
	using namespace HttpRequestTargetConformanceTests;
	using namespace SseTestHelpers;
	const bool bConnect = GENERATE(false, true);
	CAPTURE(bConnect);
	StartServerWithHandler(FHttpPath(TEXT("/transition")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback&) {
		return false;
	}));
	const FDelegateHandle Preprocessor = HttpRouter->RegisterRequestPreprocessor(FHttpRequestHandler::CreateLambda([bConnect](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = bConnect ? EHttpServerResponseCodes::Ok : EHttpServerResponseCodes::SwitchProtocol;
		OnComplete(MoveTemp(Response));
		return true;
	}));
	ON_SCOPE_EXIT { HttpRouter->UnregisterRequestPreprocessor(Preprocessor); };

	const TCHAR* Request = bConnect ? TEXT("CONNECT localhost:443 HTTP/1.1\r\nHost: localhost:443\r\nConnection: close\r\n\r\n") : TEXT("GET /transition HTTP/1.1\r\nHost: localhost\r\nConnection: Upgrade, close\r\nUpgrade: test/1\r\n\r\n");
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, Request, TEXT("unsupported_protocol_transition"));
	CHECK(GetResponseStatusCode(Output) == 500);
	CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.unsupported_protocol_transition")));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server validates protocol advertisements for HTTP 426", HTTP_TAG)
{
	using namespace HttpRequestTargetConformanceTests;
	using namespace SseTestHelpers;
	const FString Protocols = GENERATE(FString(), FString(TEXT("test/")), FString(TEXT("test/1,")), FString(TEXT("test/1, alternate")));
	INFO(TCHAR_TO_UTF8(*Protocols));
	StartServerWithHandler(FHttpPath(TEXT("/upgrade-required")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([Protocols](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("upgrade required")), TEXT("text/plain"));
		Response->Code = UE::HttpServer::Private::UpgradeRequired;
		if (!Protocols.IsEmpty())
		{
			Response->Headers.Add(TEXT("Upgrade"), {Protocols});
		}
		Response->Headers.Add(TEXT("Connection"), {TEXT("close")});
		OnComplete(MoveTemp(Response));
		return true;
	}));

	const bool bValid = Protocols == TEXT("test/1, alternate");
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /upgrade-required HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), bValid ? TEXT("upgrade required") : TEXT("invalid_response_field"));
	CHECK(GetResponseStatusCode(Output) == (bValid ? 426 : 500));
	if (bValid)
	{
		CHECK(Output.Contains(TEXT("\r\nUpgrade: test/1, alternate\r\n"), ESearchCase::CaseSensitive));
		CHECK(Output.Contains(TEXT("\r\nConnection: close\r\nConnection: upgrade\r\n"), ESearchCase::CaseSensitive));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server names optional Upgrade fields in Connection", HTTP_TAG)
{
	using namespace HttpRequestTargetConformanceTests;
	using namespace SseTestHelpers;
	const FString Protocol = GENERATE(FString(TEXT("test/1")), FString(TEXT("test/")));
	INFO(TCHAR_TO_UTF8(*Protocol));
	StartServerWithHandler(FHttpPath(TEXT("/upgrade-offer")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([Protocol](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("offer")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("Upgrade"), {Protocol});
		Response->Headers.Add(TEXT("Connection"), {TEXT("close")});
		OnComplete(MoveTemp(Response));
		return true;
	}));

	const bool bValid = Protocol == TEXT("test/1");
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /upgrade-offer HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), bValid ? TEXT("offer") : TEXT("invalid_response_field"));
	CHECK(GetResponseStatusCode(Output) == (bValid ? 200 : 500));
	if (bValid)
	{
		CHECK(Output.Contains(TEXT("\r\nUpgrade: test/1\r\n"), ESearchCase::CaseSensitive));
		CHECK(Output.Contains(TEXT("\r\nConnection: close\r\nConnection: upgrade\r\n"), ESearchCase::CaseSensitive));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server rejects invalid response status codes", HTTP_TAG)
{
	using namespace HttpRequestTargetConformanceTests;
	using namespace SseTestHelpers;
	const uint16 Status = GENERATE(0, 99, 599, 600, 1000);
	CAPTURE(Status);
	StartServerWithHandler(FHttpPath(TEXT("/status")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([Status](const FHttpServerRequest&, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("status test")), TEXT("text/plain"));
		Response->Code = static_cast<EHttpServerResponseCodes>(Status);
		OnComplete(MoveTemp(Response));
		return true;
	}));

	const bool bValid = Status == 599;
	const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /status HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), bValid ? TEXT("status test") : TEXT("invalid_response_status"));
	CHECK(GetResponseStatusCode(Output) == (bValid ? 599 : 500));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server sends HTTP 400 when a request read fails without a status", HTTP_TAG)
{
	using namespace HttpRequestTargetConformanceTests;
	using namespace SseTestHelpers;
	StartServerWithHandler(FHttpPath(TEXT("/read-error")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback&) {
		return false;
	}));
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ON_SCOPE_EXIT { SocketSubsystem->DestroySocket(ClientSocket); };
	SendRequest(ClientSocket, TEXT("POST /read-error HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\n\r\nx"));
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	FString Output;
	TickUntil(HttpServerModule, TickFrequency, 180, [&]() {
		Output += ReadAvailable(ClientSocket, 0.01f);
		return Output.Contains(TEXT("socket_recv_failure"));
	});
	CHECK(GetResponseStatusCode(Output) == 400);
	CHECK(Output.Contains(TEXT("socket_recv_failure")));
	CHECK(WaitForServerClose(ClientSocket, HttpServerModule, TickFrequency, 60));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server parses the request-line strictly and matches methods case-sensitively", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace HttpRequestTargetConformanceTests;
	int32 HandledRequests = 0;
	StartServerWithHandler(FHttpPath(TEXT("/line")), EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++HandledRequests;
		OnComplete(FHttpServerResponse::Create(DescribeRequest(Request), TEXT("text/plain")));
		return true;
	}));

	const TCHAR* MalformedRequestLines[] = {
		TEXT("GET /line HTTP/1.1 extra"),
		TEXT("GET /li ne HTTP/1.1"),
		TEXT("GET  /line HTTP/1.1"),
		TEXT("GET /line  HTTP/1.1"),
		TEXT("GET /line HTTP/1.1 "),
		TEXT("GET\t/line HTTP/1.1"),
		TEXT("GET /line\tHTTP/1.1"),
		TEXT("GET /line"),
		TEXT("G@T /line HTTP/1.1"),
		TEXT("GET(1) /line HTTP/1.1"),
	};
	for (const TCHAR* RequestLine : MalformedRequestLines)
	{
		const FString RequestText = FString::Printf(TEXT("%s\r\nHost: localhost\r\n\r\n"), RequestLine);
		INFO(TCHAR_TO_UTF8(*RequestText.ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("errors.com.epicgames.httpserver."));
		CHECK(GetResponseStatusCode(Output) == 400);
		CHECK(Output.Contains(TEXT("errors.com.epicgames.httpserver.malformed_request_header")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}

	// RFC 9110 Section 9.1: methods are case-sensitive, so these are unrecognized methods rather than GET or POST.
	// The status for an unrecognized method is checked separately; here it only has to be an error.
	for (const TCHAR* Method : {TEXT("get"), TEXT("Get"), TEXT("gET"), TEXT("post")})
	{
		const FString RequestText = FString::Printf(TEXT("%s /line HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"), Method);
		INFO(TCHAR_TO_UTF8(*RequestText.ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("errors.com.epicgames.httpserver."));
		const int32 StatusCode = GetResponseStatusCode(Output);
		CHECK(StatusCode >= 400);
		CHECK(StatusCode < 600);
		CHECK(!Output.Contains(TEXT("/line|")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}

	// Uppercase standard methods with a single-SP request-line remain supported.
	for (const TCHAR* Method : {TEXT("GET"), TEXT("POST")})
	{
		const FString RequestText = FString::Printf(TEXT("%s /line?q=ok HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n"), Method);
		INFO(TCHAR_TO_UTF8(*RequestText.ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText, TEXT("|end"));
		CHECK(GetResponseStatusCode(Output) == 200);
		CHECK(Output.EndsWith(TEXT("\r\n\r\n/line|localhost|ok|end"), ESearchCase::CaseSensitive));
	}
	CHECK(HandledRequests == 2);
}

// ---------------------------------------------------------------------------------------------------------------------
// END request-target, Host and request-line conformance tests
// ---------------------------------------------------------------------------------------------------------------------

// -------------------------------------------------------------------------------------------------
// Staged connection closure (RFC 9112 Section 9.6)
// -------------------------------------------------------------------------------------------------

namespace StagedCloseTestHelpers
{
	static constexpr int32 ClosingDiscardBytesPerTick = 64 * 1024;
	static constexpr float DrainSeconds = 0.75f;

	template <typename TickType, typename PendingType>
	static void CheckClosingDeadline(double Start, TickType Tick, PendingType IsPending)
	{
		while (FPlatformTime::Seconds() - Start < DrainSeconds * 1.5)
		{
			Tick();
			if (!IsPending())
			{
				CHECK(FPlatformTime::Seconds() - Start >= DrainSeconds * 0.75);
				return;
			}
			FPlatformProcess::Sleep(0.01f);
		}
		FAIL("The connection remained open past the closing deadline");
	}

	struct FWireRead
	{
		TArray<uint8> Bytes;
		bool bClosed = false;
		bool bEndOfFile = false;
		ESocketErrors CloseError = ESocketErrors::SE_NO_ERROR;
	};

	static FString WireCaptureSha256(const TArray<uint8>& Bytes)
	{
		FSHA256Signature Signature;
		if (!FPlatformMisc::GetSHA256Signature(Bytes.GetData(), static_cast<uint32>(Bytes.Num()), Signature))
		{
			return FString();
		}
		return Signature.ToString();
	}

	static bool SaveWireCapture(const TCHAR* Name, const TArray<uint8>& RequestBytes, const FWireRead& Read)
	{
		FString Directory;
		if (!FParse::Value(FCommandLine::Get(), TEXT("HttpWireCaptureDirectory="), Directory))
		{
			return true;
		}
		const FString BasePath = FPaths::Combine(Directory, Name);
		const FString RequestDigest = WireCaptureSha256(RequestBytes);
		const FString ResponseDigest = WireCaptureSha256(Read.Bytes);
		if (RequestDigest.IsEmpty() || ResponseDigest.IsEmpty())
		{
			return false;
		}
		const FString Result = FString::Printf(TEXT("{\"closed\":%s,\"eof\":%s,\"socket_error\":%d,\"request_sha256\":\"%s\",\"response_sha256\":\"%s\"}\n"),
			Read.bClosed ? TEXT("true") : TEXT("false"), Read.bEndOfFile ? TEXT("true") : TEXT("false"), static_cast<int32>(Read.CloseError), *RequestDigest, *ResponseDigest);
		return !Directory.IsEmpty() && FFileHelper::SaveArrayToFile(RequestBytes, *(BasePath + TEXT(".request.bin"))) && FFileHelper::SaveArrayToFile(Read.Bytes, *(BasePath + TEXT(".response.bin"))) && FFileHelper::SaveStringToFile(Result, *(BasePath + TEXT(".result.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	static uint8 PatternByte(int32 Index)
	{
		return static_cast<uint8>((Index * 131 + 7) % 251);
	}

	static TArray<uint8> MakePatternBody(int32 Size)
	{
		TArray<uint8> Body;
		Body.SetNumUninitialized(Size);
		for (int32 Index = 0; Index < Size; ++Index)
		{
			Body[Index] = PatternByte(Index);
		}
		return Body;
	}

	static bool WaitForUnreadBytes(FSocket& Socket, int32 ExpectedBytes)
	{
		const double Deadline = FPlatformTime::Seconds() + 2.0;
		uint32 PendingBytes = 0;
		while (!(Socket.HasPendingData(PendingBytes) && PendingBytes >= static_cast<uint32>(ExpectedBytes)) && FPlatformTime::Seconds() < Deadline)
		{
			FPlatformProcess::Sleep(0.001f);
		}
		return PendingBytes >= static_cast<uint32>(ExpectedBytes);
	}

	template <typename TickType, typename PredicateType>
	static void ReadWhileTicking(FSocket* Client, FWireRead& Read, TickType&& TickServer, PredicateType&& Predicate, double TimeoutSeconds = 10.0)
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(64 * 1024);
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (!Read.bClosed && !Predicate() && FPlatformTime::Seconds() < Deadline)
		{
			TickServer();
			Client->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(1));
			while (true)
			{
				int32 BytesRead = 0;
#if PLATFORM_WINDOWS
				WSASetLastError(0);
#else
				errno = 0;
#endif
				if (!Client->Recv(Buffer.GetData(), Buffer.Num(), BytesRead))
				{
					Read.CloseError = SocketSubsystem->GetLastErrorCode();
					if (Read.CloseError == ESocketErrors::SE_EINTR)
					{
						break;
					}
					Read.bClosed = true;
					Read.bEndOfFile = Read.CloseError == ESocketErrors::SE_NO_ERROR;
					break;
				}
				if (BytesRead == 0)
				{
					break;
				}
				Read.Bytes.Append(Buffer.GetData(), BytesRead);
			}
		}
	}

	struct FConfirmedLoopbackClient
	{
#if PLATFORM_WINDOWS
		using FNativeHandle = SOCKET;
		static constexpr FNativeHandle InvalidHandle = INVALID_SOCKET;
#else
		using FNativeHandle = int;
		static constexpr FNativeHandle InvalidHandle = -1;
#endif
		FNativeHandle Handle = InvalidHandle;
		uint64 TotalBytesSent = 0;

		FConfirmedLoopbackClient() = default;
		FConfirmedLoopbackClient(const FConfirmedLoopbackClient&) = delete;
		FConfirmedLoopbackClient& operator=(const FConfirmedLoopbackClient&) = delete;

		~FConfirmedLoopbackClient()
		{
			Close();
		}

		void Close()
		{
			if (Handle != InvalidHandle)
			{
#if PLATFORM_WINDOWS
				::closesocket(Handle);
#else
				::close(Handle);
#endif
				Handle = InvalidHandle;
			}
		}

		bool Connect(uint32 Port)
		{
			Close();
			TotalBytesSent = 0;
			Handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (Handle == InvalidHandle)
			{
				return false;
			}
			int NoDelay = 1;
			::setsockopt(Handle, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&NoDelay), sizeof(NoDelay));
			sockaddr_in Address = {};
			Address.sin_family = AF_INET;
			Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			Address.sin_port = htons(static_cast<uint16>(Port));
			if (::connect(Handle, reinterpret_cast<const sockaddr*>(&Address), sizeof(Address)) != 0)
			{
				Close();
				return false;
			}
#if PLATFORM_WINDOWS
			unsigned long NonBlocking = 1;
			if (::ioctlsocket(Handle, FIONBIO, &NonBlocking) != 0)
			{
				Close();
				return false;
			}
#else
			const int Flags = ::fcntl(Handle, F_GETFL, 0);
			if (Flags < 0 || ::fcntl(Handle, F_SETFL, Flags | O_NONBLOCK) != 0)
			{
				Close();
				return false;
			}
#endif
			return true;
		}

		bool WaitForPeerAck(double TimeoutSeconds = 2.0) const
		{
			if (Handle == InvalidHandle)
			{
				return false;
			}
			const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
#if PLATFORM_WINDOWS
			unsigned long InfoVersion = 0;
			TCP_INFO_v0 TcpInfo = {};
			unsigned long BytesReturned = 0;
			while (FPlatformTime::Seconds() < Deadline)
			{
				if (::WSAIoctl(Handle, SIO_TCP_INFO, &InfoVersion, sizeof(InfoVersion), &TcpInfo, sizeof(TcpInfo), &BytesReturned, nullptr, nullptr) == 0)
				{
					if (TcpInfo.BytesOut >= TotalBytesSent && TcpInfo.BytesInFlight == 0)
					{
						return true;
					}
				}
				FPlatformProcess::Sleep(0.001f);
			}
			return false;
#elif PLATFORM_APPLE
			int UnackedBytes = -1;
			socklen_t OptLen = sizeof(UnackedBytes);
			while (FPlatformTime::Seconds() < Deadline)
			{
				if (::getsockopt(Handle, SOL_SOCKET, SO_NWRITE, &UnackedBytes, &OptLen) == 0 && UnackedBytes == 0)
				{
					return true;
				}
				FPlatformProcess::Sleep(0.001f);
			}
			return false;
#elif defined(TIOCOUTQ)
			int UnackedBytes = -1;
			while (FPlatformTime::Seconds() < Deadline)
			{
				if (::ioctl(Handle, TIOCOUTQ, &UnackedBytes) == 0 && UnackedBytes == 0)
				{
					return true;
				}
				FPlatformProcess::Sleep(0.001f);
			}
			return false;
#else
			return false;
#endif
		}

		bool SendAndConfirmArrival(const uint8* Data, int32 NumBytes, double TimeoutSeconds = 2.0)
		{
			if (Handle == InvalidHandle || (NumBytes > 0 && Data == nullptr))
			{
				return false;
			}
			const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
			int32 Offset = 0;
			while (Offset < NumBytes && FPlatformTime::Seconds() < Deadline)
			{
				const int Sent = static_cast<int>(::send(Handle, reinterpret_cast<const char*>(Data + Offset), NumBytes - Offset, 0));
				if (Sent > 0)
				{
					Offset += Sent;
					TotalBytesSent += static_cast<uint64>(Sent);
					continue;
				}
#if PLATFORM_WINDOWS
				const int LastErr = ::WSAGetLastError();
				if (LastErr == WSAEWOULDBLOCK || LastErr == WSAEINTR)
#else
				const int LastErr = errno;
				if (LastErr == EAGAIN || LastErr == EWOULDBLOCK || LastErr == EINTR)
#endif
				{
					FPlatformProcess::Sleep(0.001f);
					continue;
				}
				return false;
			}
			return Offset == NumBytes && WaitForPeerAck(TimeoutSeconds);
		}

		bool SendRequestAndConfirmArrival(const TCHAR* RequestText, double TimeoutSeconds = 2.0)
		{
			const FTCHARToUTF8 Utf8(RequestText);
			return SendAndConfirmArrival(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length(), TimeoutSeconds);
		}

		void WaitReadable(int32 TimeoutMs) const
		{
			if (Handle == InvalidHandle)
			{
				return;
			}
#if PLATFORM_WINDOWS
			fd_set ReadSet;
			FD_ZERO(&ReadSet);
			FD_SET(Handle, &ReadSet);
			timeval WaitVal = {};
			WaitVal.tv_sec = TimeoutMs / 1000;
			WaitVal.tv_usec = (TimeoutMs % 1000) * 1000;
			::select(0, &ReadSet, nullptr, nullptr, &WaitVal);
#else
			pollfd PollDesc = {};
			PollDesc.fd = Handle;
			PollDesc.events = POLLIN;
			::poll(&PollDesc, 1, TimeoutMs);
#endif
		}
	};

	template <typename TickType, typename PredicateType>
	static void ReadWhileTicking(FConfirmedLoopbackClient& Client, FWireRead& Read, TickType&& TickServer, PredicateType&& Predicate, double TimeoutSeconds = 10.0)
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(64 * 1024);
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (!Read.bClosed && !Predicate() && FPlatformTime::Seconds() < Deadline)
		{
			TickServer();
			Client.WaitReadable(1);
			while (true)
			{
#if PLATFORM_WINDOWS
				::WSASetLastError(0);
#else
				errno = 0;
#endif
				const int BytesRead = static_cast<int>(::recv(Client.Handle, reinterpret_cast<char*>(Buffer.GetData()), Buffer.Num(), 0));
				if (BytesRead == 0)
				{
					Read.bClosed = true;
					Read.bEndOfFile = true;
					Read.CloseError = ESocketErrors::SE_NO_ERROR;
					break;
				}
				if (BytesRead < 0)
				{
#if PLATFORM_WINDOWS
					const int LastErr = ::WSAGetLastError();
					if (LastErr == WSAEWOULDBLOCK || LastErr == WSAEINTR)
					{
						break;
					}
					::WSASetLastError(LastErr);
#else
					const int LastErr = errno;
					if (LastErr == EAGAIN || LastErr == EWOULDBLOCK || LastErr == EINTR)
					{
						break;
					}
					errno = LastErr;
#endif
					Read.CloseError = SocketSubsystem ? SocketSubsystem->GetLastErrorCode() : ESocketErrors::SE_NO_ERROR;
					Read.bClosed = true;
					Read.bEndOfFile = false;
					break;
				}
				Read.Bytes.Append(Buffer.GetData(), BytesRead);
			}
		}
	}

	static void CheckCompletePatternResponse(const FWireRead& Read, int32 BodySize)
	{
		INFO("received " << Read.Bytes.Num() << " bytes, closed " << Read.bClosed << ", close error " << static_cast<int32>(Read.CloseError));
		CHECK(Read.bClosed);
		CHECK(Read.bEndOfFile);
		CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
		const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(Read.Bytes);
		REQUIRE(BodyStart != INDEX_NONE);
		const FString Headers = BodyStreamTestHelpers::GetHeaders(Read.Bytes, BodyStart);
		INFO(TCHAR_TO_UTF8(*Headers));
		CHECK(Headers.Contains(TEXT(" 200 "), ESearchCase::CaseSensitive));
		CHECK(Headers.Contains(FString::Printf(TEXT("\r\ncontent-length: %d\r\n"), BodySize), ESearchCase::IgnoreCase));
		CHECK(Read.Bytes.Num() - BodyStart == BodySize);
		int32 Mismatches = 0;
		for (int32 Index = 0; Index < BodySize && BodyStart + Index < Read.Bytes.Num(); ++Index)
		{
			Mismatches += Read.Bytes[BodyStart + Index] == PatternByte(Index) ? 0 : 1;
		}
		CHECK(Mismatches == 0);
	}
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server delivers a closing response when request bytes remain unread", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;
	const int32 CloseSourceIndex = GENERATE(0, 1, 2);
	const bool bUnreadArrivesLater = GENERATE(false, true);
	const char* CloseSourceNames[] = { "request close", "response close", "HTTP/1.0" };
	const TCHAR* FirstRequests[] = { TEXT("GET /staged_close HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), TEXT("GET /staged_close HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("GET /staged_close HTTP/1.0\r\nHost: localhost\r\n\r\n") };
	INFO(CloseSourceNames[CloseSourceIndex] << (bUnreadArrivesLater ? ", unread bytes arrive after the response" : ", unread bytes queued before the response"));
	constexpr int32 BodySize = 1024 * 1024;
	const FString SecondRequest = TEXT("GET /staged_close HTTP/1.1\r\nHost: localhost\r\n\r\n");
	int32 DispatchCount = 0;
	FHttpResultCallback Callback;
	TWeakPtr<const FHttpConnectionLiveness> Liveness;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		Callback = OnComplete;
		Liveness = Request.ConnectionLiveness.Get(TWeakPtr<const FHttpConnectionLiveness>());
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), FirstRequests[CloseSourceIndex]);
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(DispatchCount == 1);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	REQUIRE(Liveness.IsValid());
	if (!bUnreadArrivesLater)
	{
		SendRequest(ClientSocket.Get(), SecondRequest);
		REQUIRE(WaitForUnreadBytes(*ServerSocket, FTCHARToUTF8(*SecondRequest).Length()));
	}
	if (CloseSourceIndex == 1)
	{
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		Informational->Headers.Add(TEXT("Connection"), { TEXT("close") });
		Callback(MoveTemp(Informational));
		TickUntil([&]() { return Connection->GetState() != EHttpConnectionState::Writing; });
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	}
	TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(MakePatternBody(BodySize), TEXT("application/octet-stream"));
	if (CloseSourceIndex == 1)
	{
		Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
	}
	Callback(MoveTemp(Response));
	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [this]() { return Connection->GetState() != EHttpConnectionState::Writing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	CHECK(!Liveness.IsValid());
	if (bUnreadArrivesLater)
	{
		SendRequest(ClientSocket.Get(), SecondRequest);
		REQUIRE(WaitForUnreadBytes(*ServerSocket, FTCHARToUTF8(*SecondRequest).Length()));
	}
	Callback(FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain")));
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });
	if (CloseSourceIndex == 1)
	{
		const int32 InterimLength = BodyStreamTestHelpers::FindBodyStart(Read.Bytes);
		REQUIRE(InterimLength != INDEX_NONE);
		CHECK(BodyStreamTestHelpers::GetHeaders(Read.Bytes, InterimLength).StartsWith(TEXT("HTTP/1.1 103"), ESearchCase::CaseSensitive));
		Read.Bytes.RemoveAt(0, InterimLength);
	}
	CheckCompletePatternResponse(Read, BodySize);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	uint32 UnreadBytes = 0;
	TickUntil([&]() { return !ServerSocket->HasPendingData(UnreadBytes); });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	CHECK(!ServerSocket->HasPendingData(UnreadBytes));
	CHECK(DispatchCount == 1);
	ClientSocket.Reset();
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server does not dispatch an incomplete request after a deferred stop", HTTP_TAG)
{
	using namespace SseTestHelpers;
	FScopedCVar<bool> ClosingState{TEXT("HTTPServer.ClosingEnabled"), true};
	int32 HandlerCalls = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/deferred-stop")), EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([&HandlerCalls](const FHttpServerRequest&, const FHttpResultCallback&)
		{
			++HandlerCalls;
			return true;
		}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /deferred-stop HTTP/1.1\r\nHost: localhost\r\n"));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Reading; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	Connection->RequestDestroy(true);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	SendRequest(ClientSocket.Get(), TEXT("\r\n"));
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(HandlerCalls == 0);
}

TEST_CASE("Local http server ends a deferred stop when a handler never completes", HTTP_TAG)
{
	using namespace SseTestHelpers;
	const TCHAR* Section = TEXT("HTTPServer.Connections");
	const TCHAR* Key = TEXT("ConnectionTimeoutSeconds");
	FString Previous;
	const bool bHadTimeout = GConfig->GetString(Section, Key, Previous, GEngineIni);
	FConfigFile* const EngineConfig = GConfig->FindConfigFile(GEngineIni);
	const bool bWasDirty = EngineConfig && EngineConfig->Dirty;
	ON_SCOPE_EXIT
	{
		if (bHadTimeout)
		{
			GConfig->SetString(Section, Key, *Previous, GEngineIni);
		}
		else
		{
			GConfig->RemoveKey(Section, Key, GEngineIni);
		}
		if (EngineConfig)
		{
			EngineConfig->Dirty = bWasDirty;
		}
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
	};
	GConfig->SetFloat(Section, Key, 0.25f, GEngineIni);
	FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
	FHttpConnectionFixture Fixture;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Fixture.Router->BindRoute(FHttpPath(TEXT("/pending-handler")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&Callback](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		Callback = OnComplete;
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(Fixture.ClientSocket.Get(), TEXT("GET /pending-handler HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	Fixture.TickUntil([&Callback]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	const double Start = FPlatformTime::Seconds();
	Fixture.Connection->RequestDestroy(true);
	Fixture.Connection->Tick(1.0f);
	REQUIRE(Fixture.Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	SECTION("The next tick expires the pending handler")
	{
		Fixture.TickUntil([&Fixture]() { return Fixture.Connection->GetState() == EHttpConnectionState::Destroyed; });
		REQUIRE(Fixture.Connection->GetState() == EHttpConnectionState::Destroyed);
	}
	SECTION("The callback arrives before the next tick")
	{
		while (FPlatformTime::Seconds() - Start < 0.3)
		{
			FPlatformProcess::Sleep(0.01f);
		}
	}
	CHECK(FPlatformTime::Seconds() - Start >= 0.25);
	Callback(FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain")));
	REQUIRE(Fixture.Connection->GetState() == EHttpConnectionState::Destroyed);
	StagedCloseTestHelpers::FWireRead Read;
	StagedCloseTestHelpers::ReadWhileTicking(Fixture.ClientSocket.Get(), Read, []() {}, []() { return false; }, 2.0);
	CHECK(Read.bClosed);
	CHECK(Read.Bytes.IsEmpty());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server recognizes a split HEAD before a framing error", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bStrict = GENERATE(true, false);
	CAPTURE(bStrict);
	FScopedCVar<bool> StrictParsing(TEXT("HTTPServer.StrictParsingEnabled"), bStrict);
	SendRequest(ClientSocket.Get(), bStrict ? TEXT("HEAD") : TEXT("head"));
	REQUIRE(WaitForServerReadableBytes(4));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	SendRequest(ClientSocket.Get(), bStrict ? TEXT(" / HTTP/1.1\r\nHost: localhost\r\nContent-Length: invalid\r\n\r\n") : TEXT("\t/ HTTP/1.1\r\nHost: localhost\r\nContent-Length: invalid\r\n\r\n"));
	FWireRead Read;
	ReadWhileTicking(ClientSocket.Get(), Read, [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } }, []() { return false; });
	REQUIRE(Read.bEndOfFile);
	const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
	CHECK(Wire.StartsWith(TEXT("HTTP/1.1 400 ")));
	CHECK(Wire.EndsWith(TEXT("\r\n\r\n")));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server leaves a connection idle after a trailing empty line", HTTP_TAG)
{
	using namespace SseTestHelpers;
	int32 HandlerCalls = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/trailing-empty-line")), EHttpServerRequestVerbs::VERB_POST,
		FHttpRequestHandler::CreateLambda([&HandlerCalls](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			++HandlerCalls;
			CHECK(Request.Body.Num() == 1);
			OnComplete(FHttpServerResponse::Create(FString(TEXT("complete")), TEXT("text/plain")));
			return true;
		}));
	REQUIRE(Route.IsValid());
	const FString Request(TEXT("POST /trailing-empty-line HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n\r\na\r\n"));
	SendRequest(ClientSocket.Get(), Request);
	REQUIRE(StagedCloseTestHelpers::WaitForUnreadBytes(*ServerSocket, FTCHARToUTF8(*Request).Length()));
	TickUntil([this, &HandlerCalls]() { return HandlerCalls == 1 && Connection->GetState() == EHttpConnectionState::AwaitingRead; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Connection->Tick(0.0f);
	CHECK(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	CHECK(HandlerCalls == 1);
	SendRequest(ClientSocket.Get(), TEXT("\r"));
	REQUIRE(WaitForServerReadableBytes(1));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Reading);
	SendRequest(ClientSocket.Get(), TEXT("\n"));
	REQUIRE(WaitForServerReadableBytes(1));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	SendRequest(ClientSocket.Get(), TEXT("\r\n\r\n") + Request);
	TickUntil([this, &HandlerCalls]() { return HandlerCalls == 2 && Connection->GetState() == EHttpConnectionState::AwaitingRead; });
	CHECK(HandlerCalls == 2);
	CHECK(Connection->GetState() == EHttpConnectionState::AwaitingRead);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server ends a close-delimited stream with end-of-file when request bytes remain unread", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	using namespace StagedCloseTestHelpers;
	const FString SecondRequest = TEXT("GET /staged_stream HTTP/1.0\r\nHost: localhost\r\n\r\n");
	const FString MidPayload = FString::ChrN(1024 * 1024, TEXT('m'));
	int32 DispatchCount = 0;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_stream")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		Callback = OnComplete;
		OnComplete(MakeStreamOpener(TEXT("open")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /staged_stream HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback) && Connection->GetState() == EHttpConnectionState::AwaitingProcessing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	SendRequest(ClientSocket.Get(), SecondRequest);
	REQUIRE(WaitForUnreadBytes(*ServerSocket, FTCHARToUTF8(*SecondRequest).Length()));
	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	Callback(MakeContinuation(*MidPayload, true));
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [this]() { return Connection->GetState() != EHttpConnectionState::Writing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	Callback(MakeContinuation(TEXT("end"), false));
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [this]() { return Connection->GetState() != EHttpConnectionState::Writing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	Callback(MakeContinuation(TEXT("late"), false));
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });
	INFO("received " << Read.Bytes.Num() << " bytes, close error " << static_cast<int32>(Read.CloseError));
	CHECK(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(Read.Bytes);
	REQUIRE(BodyStart != INDEX_NONE);
	const FString Headers = BodyStreamTestHelpers::GetHeaders(Read.Bytes, BodyStart);
	CHECK(Headers.StartsWith(TEXT("HTTP/1.0 200"), ESearchCase::CaseSensitive));
	CHECK(Headers.Contains(TEXT("connection: close"), ESearchCase::IgnoreCase));
	CHECK(!Headers.Contains(TEXT("content-length"), ESearchCase::IgnoreCase));
	REQUIRE(Read.Bytes.Num() - BodyStart == 4 + MidPayload.Len() + 3);
	const FString Tail = BodyStreamTestHelpers::GetHeaders(TArray<uint8>(Read.Bytes.GetData() + Read.Bytes.Num() - 8, 8), 8);
	CHECK(Tail == TEXT("mmmmmend"));
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server completes closing at once after the client half-closes", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;
	constexpr int32 BodySize = 256 * 1024;
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_half_close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /staged_half_close HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	REQUIRE(ServerSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(1)));
	Connection->Tick(0.0f);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(MakePatternBody(BodySize), TEXT("application/octet-stream"));
	Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
	Callback(MoveTemp(Response));
	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });
	CheckCompletePatternResponse(Read, BodySize);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server bounds closing drain work and closure lifetime", HTTP_TAG)
{
	FScopedCVar<float> DrainTimeout(TEXT("HTTPServer.ClosingTimeoutSeconds"), StagedCloseTestHelpers::DrainSeconds);
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bForcedTeardown = GENERATE(false, true);
	CAPTURE(bForcedTeardown);
	constexpr int32 UnreadSize = 512 * 1024;
	TArray<int32> ReceiveSizes;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_bounds")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
		OnComplete(MoveTemp(Response));
		return true;
	}));
	REQUIRE(Route.IsValid());
	SendRequest(ClientSocket.Get(), TEXT("GET /staged_bounds HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	const double ClosingStart = FPlatformTime::Seconds();
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Closing; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	ServerSocket->ReceiveSizes = &ReceiveSizes;
	TArray<uint8> Unread;
	Unread.Init('u', UnreadSize);
	int32 BytesSentTotal = 0;
	int64 BytesDiscardedTotal = 0;
	int32 MaxBytesDiscardedPerTick = 0;
	int32 TicksWithDiscardedBytes = 0;
	for (int32 Iteration = 0; Iteration < 5000 && BytesDiscardedTotal < UnreadSize; ++Iteration)
	{
		int32 BytesSent = 0;
		if (BytesSentTotal < UnreadSize && ClientSocket->Send(Unread.GetData() + BytesSentTotal, UnreadSize - BytesSentTotal, BytesSent))
		{
			BytesSentTotal += BytesSent;
		}
		ServerSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(1));
		ReceiveSizes.Reset();
		Connection->Tick(0.0f);
		REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
		int32 BytesDiscardedThisTick = 0;
		for (const int32 ReceiveSize : ReceiveSizes)
		{
			BytesDiscardedThisTick += ReceiveSize;
		}
		BytesDiscardedTotal += BytesDiscardedThisTick;
		TicksWithDiscardedBytes += BytesDiscardedThisTick > 0 ? 1 : 0;
		MaxBytesDiscardedPerTick = FMath::Max(MaxBytesDiscardedPerTick, BytesDiscardedThisTick);
	}
	ServerSocket->ReceiveSizes = nullptr;
	CHECK(BytesSentTotal == UnreadSize);
	CHECK(BytesDiscardedTotal == UnreadSize);
	CHECK(TicksWithDiscardedBytes > 1);
	CHECK(MaxBytesDiscardedPerTick > 0);
	CHECK(MaxBytesDiscardedPerTick <= ClosingDiscardBytesPerTick);
	if (bForcedTeardown)
	{
		Connection->RequestDestroy(true);
		CHECK(Connection->GetState() == EHttpConnectionState::Closing);
		Connection->RequestDestroy(false);
		CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	}
	else
	{
		Connection->Tick(6.0f);
		REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
		SendRequest(ClientSocket.Get(), TEXT("GET /staged_bounds HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		REQUIRE(ServerSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(1)));
		Connection->Tick(0.0f);
		CHECK(Connection->GetState() == EHttpConnectionState::Closing);
		CheckClosingDeadline(ClosingStart, [this]() { Connection->Tick(0.0f); }, [this]() { return Connection->GetState() == EHttpConnectionState::Closing; });
		CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	}
	FWireRead Read;
	ReadWhileTicking(ClientSocket.Get(), Read, []() {}, []() { return false; }, 2.0);
	CHECK(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(Read.Bytes);
	REQUIRE(BodyStart != INDEX_NONE);
	CHECK(BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).EndsWith(TEXT("\r\n\r\ndone"), ESearchCase::CaseSensitive));
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server finishes closing connections after a graceful listener shutdown", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;
	constexpr int32 BodySize = 1024 * 1024;
	int32 DispatchCount = 0;
	FHttpResultCallback Callback;
	HttpRouteHandle = HttpRouter->BindRoute(FHttpPath(TEXT("/staged_graceful")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		Callback = OnComplete;
		return true;
	}));
	REQUIRE(HttpRouteHandle.IsValid());
	HttpServerModule->StartAllListeners();
	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* const Client = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(Client != nullptr);
	ClientSockets.Add(Client);
	SendRequest(Client, TEXT("GET /staged_graceful HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	HttpServerModule->StopAllListeners();
	CHECK(HttpServerModule->HasPendingListeners());
	Callback(FHttpServerResponse::Create(MakePatternBody(BodySize), TEXT("application/octet-stream")));
	FWireRead Read;
	ReadWhileTicking(Client, Read, [this]() { HttpServerModule->Tick(TickFrequency); }, []() { return false; });
	CheckCompletePatternResponse(Read, BodySize);
	CHECK(HttpServerModule->HasPendingListeners());
	Callback(FHttpServerResponse::Create(FString(TEXT("late")), TEXT("text/plain")));
	REQUIRE(Client->Shutdown(ESocketShutdownMode::Write));
	TickUntil(HttpServerModule, TickFrequency, 600, [this]() { return !HttpServerModule->HasPendingListeners(); });
	CHECK(!HttpServerModule->HasPendingListeners());
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server stages graceful idle closure with unread request and response bytes", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	constexpr int32 BodySize = 4096;
	int32 DispatchCount = 0;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_idle")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		OnComplete(FHttpServerResponse::Create(MakePatternBody(BodySize), TEXT("application/octet-stream")));
		return true;
	}));
	REQUIRE(Route.IsValid());
	TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_idle HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(ClientSocket.Get(), RequestBytes);
	TickUntil([&]() { return DispatchCount == 1 && Connection->GetState() == EHttpConnectionState::AwaitingRead; });
	REQUIRE(DispatchCount == 1);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	REQUIRE(WaitForUnreadBytes(*ClientSocket, BodySize));
	const TArray<uint8> NextRequest = RequestBytes;
	SendOctets(ClientSocket.Get(), NextRequest);
	RequestBytes.Append(NextRequest);
	REQUIRE(WaitForUnreadBytes(*ServerSocket, NextRequest.Num()));
	FWireRead Read;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(TEXT("http-graceful-idle-connection"), RequestBytes, Read));
	};
	Connection->RequestDestroy(true);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });
	CheckCompletePatternResponse(Read, BodySize);
	CHECK(DispatchCount == 1);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server preserves unread responses when an idle listener stops", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	constexpr int32 BodySize = 4096;
	int32 DispatchCount = 0;
	StartServerWithHandler(FHttpPath(TEXT("/staged_idle_listener")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		OnComplete(FHttpServerResponse::Create(MakePatternBody(BodySize), TEXT("application/octet-stream")));
		return true;
	}));
	FSocket* Client = ConnectTestClient();
	TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_idle_listener HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(Client, RequestBytes);
	TArray<uint8> PendingResponse;
	bool bResponseQueued = false;
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() {
		PendingResponse.SetNumUninitialized(BodySize + 1024);
		int32 BytesRead = 0;
		if (!Client->Recv(PendingResponse.GetData(), PendingResponse.Num(), BytesRead, ESocketReceiveFlags::Peek))
		{
			return false;
		}
		PendingResponse.SetNum(BytesRead, EAllowShrinking::No);
		const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(PendingResponse);
		bResponseQueued = BodyStart != INDEX_NONE && PendingResponse.Num() - BodyStart == BodySize;
		return bResponseQueued;
	});
	REQUIRE(DispatchCount == 1);
	REQUIRE(bResponseQueued);
	const TArray<uint8> NextRequest = RequestBytes;
	SendOctets(Client, NextRequest);
	RequestBytes.Append(NextRequest);
	FWireRead Read;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(TEXT("http-graceful-idle-listener"), RequestBytes, Read));
	};
	HttpServerModule->StopAllListeners();
	CHECK(HttpServerModule->HasPendingListeners());
	ReadWhileTicking(Client, Read, [this]() { HttpServerModule->Tick(0.0f); }, []() { return false; });
	CheckCompletePatternResponse(Read, BodySize);
	CHECK(DispatchCount == 1);
	CHECK(HttpServerModule->HasPendingListeners());
	REQUIRE(Client->Shutdown(ESocketShutdownMode::Write));
	TickUntil(HttpServerModule, TickFrequency, 600, [this]() { return !HttpServerModule->HasPendingListeners(); });
	CHECK(!HttpServerModule->HasPendingListeners());
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server completes queued responses before graceful closure", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bInformational = GENERATE(false, true);
	CAPTURE(bInformational);
	FHttpResultCallback Callback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/staged_queued")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		Callback = OnComplete;
		return true;
	}));
	REQUIRE(Route.IsValid());
	const TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_queued HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(ClientSocket.Get(), RequestBytes);
	TickUntil([&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	BlockSocketWrites();
	if (bInformational)
	{
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		Callback(MoveTemp(Informational));
		Callback(FHttpServerResponse::Create(FString(TEXT("final")), TEXT("text/plain")));
	}
	else
	{
		Callback(MakeStreamOpener(TEXT("open")));
		Callback(MakeContinuation(TEXT("middle"), true));
		Callback(MakeContinuation(TEXT("end"), false));
	}
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	Connection->RequestDestroy(true);
	ServerSocket->bWritesBlocked = false;
	FWireRead Read;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(bInformational ? TEXT("http-graceful-queued-interim") : TEXT("http-graceful-queued-stream"), RequestBytes, Read));
	};
	ReadWhileTicking(ClientSocket.Get(), Read, [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } }, []() { return false; });
	REQUIRE(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	const FString Output = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
	INFO(TCHAR_TO_UTF8(*Output));
	if (bInformational)
	{
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 103"), ESearchCase::CaseSensitive));
		CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 2);
		CHECK(Output.Contains(TEXT("connection: close"), ESearchCase::IgnoreCase));
		CHECK(Output.EndsWith(TEXT("\r\n\r\nfinal"), ESearchCase::CaseSensitive));
	}
	else
	{
		CHECK(Output.StartsWith(TEXT("HTTP/1.1 200"), ESearchCase::CaseSensitive));
		CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == 1);
		CHECK(Output.EndsWith(TEXT("\r\n\r\n4\r\nopen\r\n6\r\nmiddle\r\n3\r\nend\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server preserves interim responses and streams during graceful listener shutdown", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace PendingResponseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bStream = GENERATE(false, true);
	CAPTURE(bStream);
	int32 DispatchCount = 0;
	FHttpResultCallback Callback;
	StartServerWithHandler(FHttpPath(TEXT("/staged_exchange")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		Callback = OnComplete;
		return true;
	}));
	FSocket* Client = ConnectTestClient();
	const TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_exchange HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(Client, RequestBytes);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(Callback); });
	REQUIRE(static_cast<bool>(Callback));
	HttpServerModule->StopAllListeners();
	if (bStream)
	{
		Callback(MakeStreamOpener(TEXT("open")));
	}
	else
	{
		TUniquePtr<FHttpServerResponse> Informational = MakeUnique<FHttpServerResponse>();
		Informational->Code = static_cast<EHttpServerResponseCodes>(103);
		Callback(MoveTemp(Informational));
	}
	FWireRead Read;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(bStream ? TEXT("http-graceful-listener-stream") : TEXT("http-graceful-listener-interim"), RequestBytes, Read));
	};
	const auto TickServer = [this]() { HttpServerModule->Tick(0.0f); };
	ReadWhileTicking(Client, Read, TickServer, [&]() {
		const FString Output = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		return bStream ? Output.EndsWith(TEXT("4\r\nopen\r\n"), ESearchCase::CaseSensitive) : Output.EndsWith(TEXT("\r\n\r\n"), ESearchCase::CaseSensitive);
	});
	REQUIRE(!Read.bClosed);
	REQUIRE(HttpServerModule->HasPendingListeners());
	if (bStream)
	{
		Callback(MakeContinuation(TEXT("middle"), true));
		Callback(MakeContinuation(TEXT("end"), false));
	}
	else
	{
		Callback(FHttpServerResponse::Create(FString(TEXT("final")), TEXT("text/plain")));
	}
	ReadWhileTicking(Client, Read, TickServer, []() { return false; });
	REQUIRE(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	const FString Output = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
	INFO(TCHAR_TO_UTF8(*Output));
	CHECK(Output.Contains(TEXT("connection: close"), ESearchCase::IgnoreCase));
	CHECK(Output.EndsWith(bStream ? TEXT("\r\n\r\n4\r\nopen\r\n6\r\nmiddle\r\n3\r\nend\r\n0\r\n\r\n") : TEXT("\r\n\r\nfinal"), ESearchCase::CaseSensitive));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.1 ")) == (bStream ? 1 : 2));
	CHECK(DispatchCount == 1);
	CHECK(HttpServerModule->HasPendingListeners());
	REQUIRE(Client->Shutdown(ESocketShutdownMode::Write));
	TickUntil(HttpServerModule, TickFrequency, 600, [this]() { return !HttpServerModule->HasPendingListeners(); });
	CHECK(!HttpServerModule->HasPendingListeners());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server measures closure lifetime from response completion", HTTP_TAG)
{
	FScopedCVar<float> DrainTimeout(TEXT("HTTPServer.ClosingTimeoutSeconds"), StagedCloseTestHelpers::DrainSeconds);
	using namespace SseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bDeferredCompletion = GENERATE(false, true);
	CAPTURE(bDeferredCompletion);
	int32 DispatchCount = 0;
	FHttpResultCallback DeferredCallback;
	StartServerWithHandler(FHttpPath(TEXT("/staged_deadline")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		if (bDeferredCompletion)
		{
			DeferredCallback = OnComplete;
			return true;
		}
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
		OnComplete(MoveTemp(Response));
		return true;
	}));
	FConfirmedLoopbackClient Client;
	REQUIRE(Client.Connect(LocalHttpServerPort));
	const TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_deadline HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	REQUIRE(Client.SendAndConfirmArrival(RequestBytes.GetData(), RequestBytes.Num()));
	const double ClosingStart = FPlatformTime::Seconds();
	HttpServerModule->Tick(bDeferredCompletion ? 0.0f : 6.0f);
	REQUIRE(DispatchCount == 1);
	if (bDeferredCompletion)
	{
		REQUIRE(static_cast<bool>(DeferredCallback));
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain"));
		Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
		DeferredCallback(MoveTemp(Response));
		HttpServerModule->Tick(6.0f);
	}
	CHECK(HttpServerModule->HasPendingListeners());
	FWireRead Read;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(bDeferredCompletion ? TEXT("http-graceful-between-ticks-deadline") : TEXT("http-graceful-listener-deadline"), RequestBytes, Read));
	};
	ReadWhileTicking(Client, Read, [this]() { HttpServerModule->Tick(0.0f); }, []() { return false; });
	REQUIRE(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).EndsWith(TEXT("\r\n\r\ndone"), ESearchCase::CaseSensitive));
	HttpServerModule->Tick(6.0f);
	CHECK(HttpServerModule->HasPendingListeners());
	CheckClosingDeadline(ClosingStart, [this]() { HttpServerModule->Tick(0.0f); }, [this]() { return HttpServerModule->HasPendingListeners(); });
	CHECK(!HttpServerModule->HasPendingListeners());
	CHECK(DispatchCount == 1);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server bounds closure when an earlier connection completes a later response", HTTP_TAG)
{
	FScopedCVar<float> DrainTimeout(TEXT("HTTPServer.ClosingTimeoutSeconds"), StagedCloseTestHelpers::DrainSeconds);
	using namespace SseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bCheckDrain = GENERATE(false, true);
	CAPTURE(bCheckDrain);
	int32 DispatchCount = 0;
	FHttpResultCallback DeferredCallback;
	StartServerWithHandler(FHttpPath(TEXT("/staged_cross_connection")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		const FString Action = Request.QueryParams.FindRef(TEXT("action"));
		if (Action == TEXT("park"))
		{
			DeferredCallback = OnComplete;
			return true;
		}
		if (Action == TEXT("release"))
		{
			REQUIRE(static_cast<bool>(DeferredCallback));
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain"));
			Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
			DeferredCallback(MoveTemp(Response));
		}
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ready")), TEXT("text/plain")));
		return true;
	}));
	FConfirmedLoopbackClient FirstClient;
	REQUIRE(FirstClient.Connect(LocalHttpServerPort));
	REQUIRE(FirstClient.SendRequestAndConfirmArrival(TEXT("GET /staged_cross_connection HTTP/1.1\r\nHost: localhost\r\n\r\n")));
	FWireRead FirstRead;
	ReadWhileTicking(FirstClient, FirstRead, [this]() { HttpServerModule->Tick(0.0f); }, [&]() { return BodyStreamTestHelpers::GetHeaders(FirstRead.Bytes, FirstRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
	REQUIRE(DispatchCount == 1);
	REQUIRE(!FirstRead.bClosed);
	REQUIRE(BodyStreamTestHelpers::GetHeaders(FirstRead.Bytes, FirstRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	FSocket* DeferredClient = ConnectTestClient();
	TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_cross_connection?action=park HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(DeferredClient, RequestBytes);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(DeferredCallback); });
	REQUIRE(static_cast<bool>(DeferredCallback));
	REQUIRE(DispatchCount == 2);
	if (bCheckDrain)
	{
		TArray<uint8> UnreadBytes;
		UnreadBytes.Init('u', ClosingDiscardBytesPerTick + ClosingDiscardBytesPerTick / 2);
		SendOctets(DeferredClient, UnreadBytes);
		RequestBytes.Append(UnreadBytes);
		REQUIRE(DeferredClient->Shutdown(ESocketShutdownMode::Write));
	}
	REQUIRE(FirstClient.SendRequestAndConfirmArrival(TEXT("GET /staged_cross_connection?action=release HTTP/1.1\r\nHost: localhost\r\n\r\n")));
	const double ClosingStart = FPlatformTime::Seconds();
	HttpServerModule->Tick(bCheckDrain ? 0.0f : 6.0f);
	REQUIRE(DispatchCount == 3);
	FWireRead ReleaseRead;
	ReadWhileTicking(FirstClient, ReleaseRead, []() {}, [&]() { return BodyStreamTestHelpers::GetHeaders(ReleaseRead.Bytes, ReleaseRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
	REQUIRE(!ReleaseRead.bClosed);
	REQUIRE(BodyStreamTestHelpers::GetHeaders(ReleaseRead.Bytes, ReleaseRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	CHECK(HttpServerModule->HasPendingListeners());
	FWireRead DeferredRead;
	ON_SCOPE_EXIT
	{
		CHECK(SaveWireCapture(bCheckDrain ? TEXT("http-graceful-cross-connection-drain") : TEXT("http-graceful-cross-connection-deadline"), RequestBytes, DeferredRead));
	};
	ReadWhileTicking(DeferredClient, DeferredRead, []() {}, []() { return false; });
	REQUIRE(DeferredRead.bEndOfFile);
	CHECK(DeferredRead.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(BodyStreamTestHelpers::GetHeaders(DeferredRead.Bytes, DeferredRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\ndone"), ESearchCase::CaseSensitive));
	if (bCheckDrain)
	{
		TickUntil(HttpServerModule, TickFrequency, 600, [this]() { return !HttpServerModule->HasPendingListeners(); });
	}
	else
	{
		HttpServerModule->Tick(6.0f);
		CHECK(HttpServerModule->HasPendingListeners());
		CheckClosingDeadline(ClosingStart, [this]() { HttpServerModule->Tick(0.0f); }, [this]() { return HttpServerModule->HasPendingListeners(); });
	}
	CHECK(!HttpServerModule->HasPendingListeners());
	CHECK(DispatchCount == 3);
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server bounds closure when an earlier listener completes a later response", HTTP_TAG)
{
	FScopedCVar<float> DrainTimeout(TEXT("HTTPServer.ClosingTimeoutSeconds"), StagedCloseTestHelpers::DrainSeconds);
	using namespace SseTestHelpers;
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	const bool bCheckDrain = GENERATE(false, true);
	const bool bTickSelectedListener = GENERATE(false, true);
	CAPTURE(bCheckDrain, bTickSelectedListener);
	const uint32 OtherPort = LocalHttpServerPort + 1;
	const float TransitionDeltaTime = bCheckDrain ? 0.0f : 6.0f;
	int32 DispatchCount = 0;
	bool bNestedModuleTickRan = false;
	FHttpResultCallback DeferredCallback;
	TSharedPtr<IHttpRouter> OtherRouter = HttpServerModule->GetHttpRouter(OtherPort);
	REQUIRE(OtherRouter.IsValid());
	FHttpRouteHandle OtherRoute = OtherRouter->BindRoute(FHttpPath(TEXT("/staged_cross_listener")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		DeferredCallback = OnComplete;
		return true;
	}));
	REQUIRE(OtherRoute.IsValid());
	ON_SCOPE_EXIT
	{
		OtherRouter->UnbindRoute(OtherRoute);
	};
	StartServerWithHandler(FHttpPath(TEXT("/staged_cross_listener")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) {
		++DispatchCount;
		const FString Action = Request.QueryParams.FindRef(TEXT("action"));
		if (Action == TEXT("pump"))
		{
			bNestedModuleTickRan = true;
			HttpServerModule->Tick(TransitionDeltaTime);
		}
		if (Action == TEXT("release"))
		{
			REQUIRE(static_cast<bool>(DeferredCallback));
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("done")), TEXT("text/plain"));
			Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
			DeferredCallback(MoveTemp(Response));
		}
		OnComplete(FHttpServerResponse::Create(FString(TEXT("ready")), TEXT("text/plain")));
		return true;
	}));
	FConfirmedLoopbackClient FirstClient;
	REQUIRE(FirstClient.Connect(LocalHttpServerPort));
	REQUIRE(FirstClient.SendRequestAndConfirmArrival(TEXT("GET /staged_cross_listener HTTP/1.1\r\nHost: localhost\r\n\r\n")));
	FWireRead FirstRead;
	ReadWhileTicking(FirstClient, FirstRead, [this]() { HttpServerModule->Tick(0.0f); }, [&]() { return BodyStreamTestHelpers::GetHeaders(FirstRead.Bytes, FirstRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
	REQUIRE(DispatchCount == 1);
	REQUIRE(!FirstRead.bClosed);
	REQUIRE(BodyStreamTestHelpers::GetHeaders(FirstRead.Bytes, FirstRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	FConfirmedLoopbackClient ExtraReleaseClient;
	FConfirmedLoopbackClient* ReleaseClient = &FirstClient;
	if (bTickSelectedListener)
	{
		REQUIRE(ExtraReleaseClient.Connect(LocalHttpServerPort));
		ReleaseClient = &ExtraReleaseClient;
		REQUIRE(ReleaseClient->SendRequestAndConfirmArrival(TEXT("GET /staged_cross_listener HTTP/1.1\r\nHost: localhost\r\n\r\n")));
		FWireRead WarmupRead;
		ReadWhileTicking(*ReleaseClient, WarmupRead, [this]() { HttpServerModule->Tick(0.0f); }, [&]() { return BodyStreamTestHelpers::GetHeaders(WarmupRead.Bytes, WarmupRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
		REQUIRE(DispatchCount == 2);
		REQUIRE(!WarmupRead.bClosed);
		REQUIRE(BodyStreamTestHelpers::GetHeaders(WarmupRead.Bytes, WarmupRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	}
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* DeferredClient = ConnectClient(SocketSubsystem, OtherPort);
	REQUIRE(DeferredClient != nullptr);
	ON_SCOPE_EXIT
	{
		SocketSubsystem->DestroySocket(DeferredClient);
	};
	TArray<uint8> RequestBytes = MakeRequestOctets("GET /staged_cross_listener HTTP/1.1\r\nHost: localhost\r\n\r\n", {});
	SendOctets(DeferredClient, RequestBytes);
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(DeferredCallback); });
	REQUIRE(static_cast<bool>(DeferredCallback));
	REQUIRE(DispatchCount == (bTickSelectedListener ? 3 : 2));
	if (bCheckDrain)
	{
		TArray<uint8> UnreadBytes;
		UnreadBytes.Init('u', ClosingDiscardBytesPerTick + ClosingDiscardBytesPerTick / 2);
		SendOctets(DeferredClient, UnreadBytes);
		RequestBytes.Append(UnreadBytes);
		REQUIRE(DeferredClient->Shutdown(ESocketShutdownMode::Write));
	}
	REQUIRE(ReleaseClient->SendRequestAndConfirmArrival(TEXT("GET /staged_cross_listener?action=release HTTP/1.1\r\nHost: localhost\r\n\r\n")));
	const double ClosingStart = FPlatformTime::Seconds();
	if (bTickSelectedListener)
	{
		REQUIRE(FirstClient.SendRequestAndConfirmArrival(TEXT("GET /staged_cross_listener?action=pump HTTP/1.1\r\nHost: localhost\r\n\r\n")));
		HttpServerModule->TickListener(LocalHttpServerPort, TransitionDeltaTime);
		REQUIRE(bNestedModuleTickRan);
		FWireRead PumpRead;
		ReadWhileTicking(FirstClient, PumpRead, []() {}, [&]() { return BodyStreamTestHelpers::GetHeaders(PumpRead.Bytes, PumpRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
		REQUIRE(!PumpRead.bClosed);
		REQUIRE(BodyStreamTestHelpers::GetHeaders(PumpRead.Bytes, PumpRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	}
	else
	{
		HttpServerModule->Tick(TransitionDeltaTime);
	}
	REQUIRE(DispatchCount == (bTickSelectedListener ? 5 : 3));
	FWireRead ReleaseRead;
	ReadWhileTicking(*ReleaseClient, ReleaseRead, []() {}, [&]() { return BodyStreamTestHelpers::GetHeaders(ReleaseRead.Bytes, ReleaseRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive); });
	REQUIRE(!ReleaseRead.bClosed);
	REQUIRE(BodyStreamTestHelpers::GetHeaders(ReleaseRead.Bytes, ReleaseRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nready"), ESearchCase::CaseSensitive));
	CHECK(HttpServerModule->HasPendingListeners());
	FWireRead DeferredRead;
	ON_SCOPE_EXIT
	{
		const FString CaptureName = FString::Printf(TEXT("http-graceful-cross-listener-%ls-%ls"), bTickSelectedListener ? TEXT("selected") : TEXT("module"), bCheckDrain ? TEXT("drain") : TEXT("deadline"));
		CHECK(SaveWireCapture(*CaptureName, RequestBytes, DeferredRead));
	};
	ReadWhileTicking(DeferredClient, DeferredRead, []() {}, []() { return false; });
	REQUIRE(DeferredRead.bEndOfFile);
	CHECK(DeferredRead.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(BodyStreamTestHelpers::GetHeaders(DeferredRead.Bytes, DeferredRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\ndone"), ESearchCase::CaseSensitive));
	if (bCheckDrain)
	{
		for (int32 TickIndex = 0; TickIndex < 600 && HttpServerModule->HasPendingListeners(); ++TickIndex)
		{
			HttpServerModule->TickListener(OtherPort, TickFrequency);
			FPlatformProcess::Sleep(TickFrequency);
		}
	}
	else
	{
		HttpServerModule->TickListener(OtherPort, 6.0f);
		CHECK(HttpServerModule->HasPendingListeners());
		CheckClosingDeadline(ClosingStart, [this, OtherPort]() { HttpServerModule->TickListener(OtherPort, 0.0f); }, [this]() { return HttpServerModule->HasPendingListeners(); });
	}
	CHECK(!HttpServerModule->HasPendingListeners());
	CHECK(DispatchCount == (bTickSelectedListener ? 5 : 3));
}

// -----------------------------------------------------------------------
// Ordered Connection-Closure Event-History Captures
// -----------------------------------------------------------------------

namespace ClosureHistoryTestHelpers
{
	struct FFieldLineRecord
	{
		FString Name;
		FString Value;
	};

	static int32 FindHeaderEndOffset(const TArray<uint8>& Bytes, int32 SearchStart = 0)
	{
		for (int32 Index = SearchStart; Index + 3 < Bytes.Num(); ++Index)
		{
			if (Bytes[Index] == '\r' && Bytes[Index + 1] == '\n' && Bytes[Index + 2] == '\r' && Bytes[Index + 3] == '\n')
			{
				return Index + 4;
			}
		}
		return INDEX_NONE;
	}

	static FString SliceWireText(const TArray<uint8>& Bytes, int32 StartOffset, int32 EndOffset)
	{
		if (StartOffset < 0 || EndOffset <= StartOffset || EndOffset > Bytes.Num())
		{
			return FString();
		}
		const FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + StartOffset), EndOffset - StartOffset);
		return FString::ConstructFromPtrSize(Converter.Get(), Converter.Length());
	}

	static TArray<FFieldLineRecord> ParseWireHeaderFields(const TArray<uint8>& Bytes, int32 HeadStart, int32 HeadEnd)
	{
		TArray<FFieldLineRecord> ParsedFields;
		const FString HeadText = SliceWireText(Bytes, HeadStart, HeadEnd);
		TArray<FString> Lines;
		HeadText.ParseIntoArray(Lines, TEXT("\r\n"), true);
		for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
		{
			FString FieldName;
			FString FieldValue;
			if (Lines[LineIndex].Split(TEXT(":"), &FieldName, &FieldValue))
			{
				FieldName = FieldName.TrimStartAndEnd();
				FieldValue = FieldValue.TrimStartAndEnd();
				if (!FieldName.IsEmpty())
				{
					ParsedFields.Add({ MoveTemp(FieldName), MoveTemp(FieldValue) });
				}
			}
		}
		return ParsedFields;
	}

	static bool HasHeaderNamed(const TArray<FFieldLineRecord>& Fields, const TCHAR* HeaderName)
	{
		for (const FFieldLineRecord& Field : Fields)
		{
			if (Field.Name.Equals(HeaderName, ESearchCase::IgnoreCase))
			{
				return true;
			}
		}
		return false;
	}

	static bool HasConnectionOption(const TArray<FFieldLineRecord>& Fields, const TCHAR* Option)
	{
		for (const FFieldLineRecord& Field : Fields)
		{
			if (Field.Name.Equals(TEXT("connection"), ESearchCase::IgnoreCase))
			{
				TArray<FString> Tokens;
				Field.Value.ParseIntoArray(Tokens, TEXT(","), true);
				for (const FString& Token : Tokens)
				{
					if (Token.TrimStartAndEnd().Equals(Option, ESearchCase::IgnoreCase))
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	static bool TryParseNonNegativeInt32(const FString& Text, int32& OutValue)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		if (Trimmed.IsEmpty())
		{
			return false;
		}
		int64 Accumulator = 0;
		for (const TCHAR Character : Trimmed)
		{
			if (Character < TEXT('0') || Character > TEXT('9'))
			{
				return false;
			}
			Accumulator = Accumulator * 10 + static_cast<int64>(Character - TEXT('0'));
			if (Accumulator > MAX_int32)
			{
				return false;
			}
		}
		OutValue = static_cast<int32>(Accumulator);
		return true;
	}

	static bool TryGetContentLengthResponseEndOffset(const TArray<uint8>& Bytes, int32 ResponseStartOffset, int32& OutEndOffset)
	{
		const int32 HeadEnd = FindHeaderEndOffset(Bytes, ResponseStartOffset);
		if (HeadEnd == INDEX_NONE)
		{
			return false;
		}
		const TArray<FFieldLineRecord> Fields = ParseWireHeaderFields(Bytes, ResponseStartOffset, HeadEnd);
		for (const FFieldLineRecord& Field : Fields)
		{
			if (Field.Name.Equals(TEXT("content-length"), ESearchCase::IgnoreCase))
			{
				int32 ContentLength = 0;
				if (TryParseNonNegativeInt32(Field.Value, ContentLength))
				{
					OutEndOffset = HeadEnd + ContentLength;
					return true;
				}
				return false;
			}
		}
		return false;
	}

	struct FClosureTimelineEvent
	{
		int32 SequenceIndex = 0;
		uint64 TimestampUs = 0;
		FString EventType;
		FString HttpVersionLabel;
		bool bHasRequestComplete = false;
		bool bRequestComplete = false;
		FString Framing;
		int32 InterimStatus = 0;
		FString CloseReason;
		TArray<FFieldLineRecord> RequestFields;
		TArray<FFieldLineRecord> ResponseFields;
		int32 BytesFlushedSoFar = 0;
		FString ObservedState;
	};

	struct FClosureTimelineCapture
	{
		FString CaseName;
		double OriginSeconds = 0.0;
		uint64 MaximumPeerDelayUs = 5000000;
		TArray<bool> OpenSamples;
		bool bHasPeerClosedAt = false;
		uint64 PeerClosedAtUs = 0;
		bool bHasLocalClosedAt = false;
		uint64 LocalClosedAtUs = 0;
		TArray<FClosureTimelineEvent> Events;

		explicit FClosureTimelineCapture(const TCHAR* InCaseName, uint64 InMaximumPeerDelayUs = 5000000)
			: CaseName(InCaseName)
			, OriginSeconds(FPlatformTime::Seconds())
			, MaximumPeerDelayUs(InMaximumPeerDelayUs)
		{
		}

		uint64 NowUs() const
		{
			const double ElapsedSeconds = FPlatformTime::Seconds() - OriginSeconds;
			return ElapsedSeconds > 0.0 ? static_cast<uint64>(ElapsedSeconds * 1000000.0) : 0ULL;
		}

		static const TCHAR* StateToString(EHttpConnectionState State)
		{
			switch (State)
			{
			case EHttpConnectionState::AwaitingRead:
				return TEXT("AwaitingRead");
			case EHttpConnectionState::Reading:
				return TEXT("Reading");
			case EHttpConnectionState::AwaitingProcessing:
				return TEXT("AwaitingProcessing");
			case EHttpConnectionState::Writing:
				return TEXT("Writing");
			case EHttpConnectionState::Closing:
				return TEXT("Closing");
			case EHttpConnectionState::Destroyed:
				return TEXT("Destroyed");
			default:
				return TEXT("Unknown");
			}
		}

		FClosureTimelineEvent& AddEvent(const TCHAR* EventType, EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			FClosureTimelineEvent& Entry = Events.AddDefaulted_GetRef();
			Entry.SequenceIndex = Events.Num() - 1;
			Entry.TimestampUs = NowUs();
			Entry.EventType = EventType;
			Entry.BytesFlushedSoFar = BytesFlushedSoFar;
			Entry.ObservedState = StateToString(State);
			return Entry;
		}

		void SetEventResponseFields(int32 EventIndex, const TArray<FFieldLineRecord>& ObservedResponseFields)
		{
			REQUIRE(Events.IsValidIndex(EventIndex));
			Events[EventIndex].ResponseFields = ObservedResponseFields;
		}

		int32 RecordRequestStarted(const TCHAR* InHttpVersion, EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("requestStarted"), State, BytesFlushedSoFar);
			Entry.HttpVersionLabel = InHttpVersion;
			return Entry.SequenceIndex;
		}

		int32 RecordRequestCompleted(const TArray<FFieldLineRecord>& RequestFields, EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("requestCompleted"), State, BytesFlushedSoFar);
			Entry.RequestFields = RequestFields;
			return Entry.SequenceIndex;
		}

		int32 RecordRequestIncomplete(EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			return AddEvent(TEXT("requestIncomplete"), State, BytesFlushedSoFar).SequenceIndex;
		}

		int32 RecordServerDeferredCloseRequested(EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			return AddEvent(TEXT("serverDeferredCloseRequested"), State, BytesFlushedSoFar).SequenceIndex;
		}

		int32 RecordInterimResponseStarted(int32 Status, const TArray<FFieldLineRecord>& ResponseFields, EHttpConnectionState State, int32 BytesFlushedSoFar = 0)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("interimResponseStarted"), State, BytesFlushedSoFar);
			Entry.InterimStatus = Status;
			Entry.ResponseFields = ResponseFields;
			return Entry.SequenceIndex;
		}

		int32 RecordFinalResponseStarted(
			const TCHAR* InHttpVersion,
			bool bRequestComplete,
			const TArray<FFieldLineRecord>& RequestFields,
			const TArray<FFieldLineRecord>& ResponseFields,
			const TCHAR* Framing,
			EHttpConnectionState State,
			int32 BytesFlushedSoFar = 0)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("finalResponseStarted"), State, BytesFlushedSoFar);
			Entry.HttpVersionLabel = InHttpVersion;
			Entry.bHasRequestComplete = true;
			Entry.bRequestComplete = bRequestComplete;
			Entry.RequestFields = RequestFields;
			Entry.ResponseFields = ResponseFields;
			Entry.Framing = Framing;
			return Entry.SequenceIndex;
		}

		int32 RecordWriteBackpressureObserved(EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			return AddEvent(TEXT("writeBackpressureObserved"), State, BytesFlushedSoFar).SequenceIndex;
		}

		int32 RecordWriteCompleted(EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			return AddEvent(TEXT("writeCompleted"), State, BytesFlushedSoFar).SequenceIndex;
		}

		int32 RecordEnterGracefulIdle(EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			return AddEvent(TEXT("enterGracefulIdle"), State, BytesFlushedSoFar).SequenceIndex;
		}

		int32 RecordPeerHalfClosed(EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			const FClosureTimelineEvent& Entry = AddEvent(TEXT("peerHalfClosed"), State, BytesFlushedSoFar);
			if (!bHasPeerClosedAt)
			{
				bHasPeerClosedAt = true;
				PeerClosedAtUs = Entry.TimestampUs;
			}
			return Entry.SequenceIndex;
		}

		int32 RecordPeerFullClosed(EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			const FClosureTimelineEvent& Entry = AddEvent(TEXT("peerFullClosed"), State, BytesFlushedSoFar);
			if (!bHasPeerClosedAt)
			{
				bHasPeerClosedAt = true;
				PeerClosedAtUs = Entry.TimestampUs;
			}
			return Entry.SequenceIndex;
		}

		int32 RecordLocalHalfClosed(const TCHAR* CloseReason, EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("localHalfClosed"), State, BytesFlushedSoFar);
			Entry.CloseReason = CloseReason;
			return Entry.SequenceIndex;
		}

		int32 RecordLocalFullClosed(const TCHAR* CloseReason, EHttpConnectionState State, int32 BytesFlushedSoFar)
		{
			FClosureTimelineEvent& Entry = AddEvent(TEXT("localFullClosed"), State, BytesFlushedSoFar);
			Entry.CloseReason = CloseReason;
			if (!bHasLocalClosedAt)
			{
				bHasLocalClosedAt = true;
				LocalClosedAtUs = Entry.TimestampUs;
			}
			return Entry.SequenceIndex;
		}

		int32 FindEventIndex(const TCHAR* EventType, int32 StartIndex = 0) const
		{
			for (int32 Index = StartIndex; Index < Events.Num(); ++Index)
			{
				if (Events[Index].EventType.Equals(EventType, ESearchCase::CaseSensitive))
				{
					return Index;
				}
			}
			return INDEX_NONE;
		}

		void AssertMonotonicTimestamps() const
		{
			REQUIRE(!Events.IsEmpty());
			for (int32 Index = 1; Index < Events.Num(); ++Index)
			{
				CHECK(Events[Index - 1].TimestampUs <= Events[Index].TimestampUs);
			}
		}

		static void WriteFieldsArray(const TSharedRef<TJsonWriter<>>& Writer, const TCHAR* Key, const TArray<FFieldLineRecord>& Fields)
		{
			Writer->WriteArrayStart(Key);
			for (const FFieldLineRecord& Field : Fields)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("name"), Field.Name);
				Writer->WriteValue(TEXT("value"), Field.Value);
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
		}

		FString ToJsonString() const
		{
			FString JsonString;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JsonString);
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("schema"), TEXT("closure-history-v1"));
			Writer->WriteValue(TEXT("case_name"), CaseName);
			Writer->WriteValue(TEXT("start_time_us"), static_cast<int64>(0));
			Writer->WriteValue(TEXT("maximum_peer_delay_us"), static_cast<int64>(MaximumPeerDelayUs));
			Writer->WriteArrayStart(TEXT("open_samples"));
			for (const bool bSample : OpenSamples)
			{
				Writer->WriteValue(bSample);
			}
			Writer->WriteArrayEnd();
			if (bHasPeerClosedAt)
			{
				Writer->WriteValue(TEXT("peer_closed_at_us"), static_cast<int64>(PeerClosedAtUs));
			}
			else
			{
				Writer->WriteNull(TEXT("peer_closed_at_us"));
			}
			if (bHasLocalClosedAt)
			{
				Writer->WriteValue(TEXT("local_closed_at_us"), static_cast<int64>(LocalClosedAtUs));
			}
			else
			{
				Writer->WriteNull(TEXT("local_closed_at_us"));
			}
			Writer->WriteArrayStart(TEXT("events"));
			for (const FClosureTimelineEvent& Entry : Events)
			{
				Writer->WriteObjectStart();
				Writer->WriteValue(TEXT("seq"), Entry.SequenceIndex);
				Writer->WriteValue(TEXT("timestamp_us"), static_cast<int64>(Entry.TimestampUs));
				Writer->WriteValue(TEXT("event"), Entry.EventType);
				if (!Entry.HttpVersionLabel.IsEmpty())
				{
					Writer->WriteValue(TEXT("http_version"), Entry.HttpVersionLabel);
				}
				if (Entry.bHasRequestComplete)
				{
					Writer->WriteValue(TEXT("request_complete"), Entry.bRequestComplete);
				}
				if (!Entry.Framing.IsEmpty())
				{
					Writer->WriteValue(TEXT("framing"), Entry.Framing);
				}
				if (Entry.InterimStatus > 0)
				{
					Writer->WriteValue(TEXT("status"), Entry.InterimStatus);
				}
				if (!Entry.CloseReason.IsEmpty())
				{
					Writer->WriteValue(TEXT("reason"), Entry.CloseReason);
				}
				if (Entry.EventType.Equals(TEXT("requestCompleted"), ESearchCase::CaseSensitive) || Entry.EventType.Equals(TEXT("finalResponseStarted"), ESearchCase::CaseSensitive))
				{
					WriteFieldsArray(Writer, TEXT("request_fields"), Entry.RequestFields);
				}
				if (Entry.EventType.Equals(TEXT("interimResponseStarted"), ESearchCase::CaseSensitive) || Entry.EventType.Equals(TEXT("finalResponseStarted"), ESearchCase::CaseSensitive))
				{
					WriteFieldsArray(Writer, TEXT("response_fields"), Entry.ResponseFields);
				}
				Writer->WriteValue(TEXT("bytes_flushed"), Entry.BytesFlushedSoFar);
				Writer->WriteValue(TEXT("observed_state"), Entry.ObservedState);
				Writer->WriteObjectEnd();
			}
			Writer->WriteArrayEnd();
			Writer->WriteObjectEnd();
			Writer->Close();
			return JsonString;
		}

		bool SaveIfRequested() const
		{
			FString Directory;
			if (!FParse::Value(FCommandLine::Get(), TEXT("HttpClosureTimingCaptureDirectory="), Directory))
			{
				if (!FParse::Value(FCommandLine::Get(), TEXT("HttpWireCaptureDirectory="), Directory))
				{
					Directory = FPlatformMisc::GetEnvironmentVariable(TEXT("HTTP_CLOSURE_TIMING_CAPTURE_DIR"));
					if (Directory.IsEmpty())
					{
						return true;
					}
				}
			}
			if (Directory.IsEmpty())
			{
				return false;
			}
			const FString FilePath = FPaths::Combine(Directory, CaseName + TEXT(".closure-timing.json"));
			return FFileHelper::SaveStringToFile(ToJsonString() + TEXT("\n"), *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		}
	};
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for Connection close and HTTP 1.0 non-persistent exchanges", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	const int32 ModeIndex = GENERATE(0, 1, 2);
	CAPTURE(ModeIndex);

	const TCHAR* CaseNames[] = {
		TEXT("closure-request-connection-close"),
		TEXT("closure-response-connection-close"),
		TEXT("closure-http10-no-keep-alive"),
	};
	const TCHAR* HttpVersionLabels[] = { TEXT("http11"), TEXT("http11"), TEXT("http10") };
	const TCHAR* ExpectedReasons[] = { TEXT("requestCloseOption"), TEXT("responseCloseOption"), TEXT("http10NoKeepAlive") };
	const ANSICHAR* Requests[] = {
		"GET /close-after-response HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
		"GET /close-after-response HTTP/1.1\r\nHost: localhost\r\n\r\n",
		"GET /close-after-response HTTP/1.0\r\nHost: localhost\r\n\r\n",
	};

	FClosureTimelineCapture Timeline(CaseNames[ModeIndex]);
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bFinalResponseStarted = false;
	bool bWriteCompletedRecorded = false;
	int32 FinalRespEventIdx = INDEX_NONE;

	const TArray<FFieldLineRecord> RequestFields = ModeIndex == 0
		? TArray<FFieldLineRecord>{ { TEXT("Host"), TEXT("localhost") }, { TEXT("Connection"), TEXT("close") } }
		: TArray<FFieldLineRecord>{ { TEXT("Host"), TEXT("localhost") } };
	const TArray<FFieldLineRecord> EmptyFields;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bFinalResponseStarted && !bWriteCompletedRecorded)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, 0, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bWriteCompletedRecorded = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(ExpectedReasons[ModeIndex], Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(ExpectedReasons[ModeIndex], Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	FHttpResultCallback PendingCallback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/close-after-response")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		PendingCallback = OnComplete;
		return true;
	}));
	REQUIRE(Route.IsValid());

	const TArray<uint8> RequestBytes = MakeRequestOctets(Requests[ModeIndex], {});
	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(HttpVersionLabels[ModeIndex], Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), RequestBytes);

	TickUntil([&]() { return static_cast<bool>(PendingCallback); });
	REQUIRE(static_cast<bool>(PendingCallback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	CHECK(ShutdownWriteCalls == 0);
	CHECK(DestroySocketCalls == 0);

	TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("closed-ok")), TEXT("text/plain"));
	if (ModeIndex == 1)
	{
		Response->Headers.Add(TEXT("Connection"), { TEXT("close") });
	}
	bFinalResponseStarted = true;
	FinalRespEventIdx = Timeline.RecordFinalResponseStarted(HttpVersionLabels[ModeIndex], true, RequestFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);
	PendingCallback(MoveTemp(Response));

	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });

	REQUIRE(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	REQUIRE(bWriteCompletedRecorded);
	CHECK(ShutdownWriteCalls == 1);
	CHECK(DestroySocketCalls == 0);
	CHECK(TotalFlushedBytes == Read.Bytes.Num());
	CHECK(FlushedWireBytes == Read.Bytes);

	const int32 HeadEnd = FindHeaderEndOffset(Read.Bytes);
	REQUIRE(HeadEnd != INDEX_NONE);
	const FString WireHead = SliceWireText(Read.Bytes, 0, HeadEnd);
	const FString WireText = SliceWireText(Read.Bytes, 0, Read.Bytes.Num());
	const TArray<FFieldLineRecord> ObservedResponseFields = ParseWireHeaderFields(Read.Bytes, 0, HeadEnd);
	Timeline.SetEventResponseFields(FinalRespEventIdx, ObservedResponseFields);
	CHECK(WireHead.Contains(TEXT("connection: close\r\n"), ESearchCase::IgnoreCase));
	CHECK(!WireHead.Contains(TEXT("keep-alive"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(ObservedResponseFields, TEXT("close")));
	CHECK(!HasConnectionOption(ObservedResponseFields, TEXT("keep-alive")));
	CHECK(!HasHeaderNamed(ObservedResponseFields, TEXT("keep-alive")));
	CHECK(WireText.EndsWith(TEXT("\r\n\r\nclosed-ok"), ESearchCase::CaseSensitive));

	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);
	CHECK(DispatchCount == 1);

	Timeline.AssertMonotonicTimestamps();
	const int32 ReqStartIdx = Timeline.FindEventIndex(TEXT("requestStarted"));
	const int32 ReqCompleteIdx = Timeline.FindEventIndex(TEXT("requestCompleted"));
	const int32 FinalRespIdx = Timeline.FindEventIndex(TEXT("finalResponseStarted"));
	const int32 WriteDoneIdx = Timeline.FindEventIndex(TEXT("writeCompleted"));
	const int32 LocalHalfIdx = Timeline.FindEventIndex(TEXT("localHalfClosed"));
	const int32 PeerHalfIdx = Timeline.FindEventIndex(TEXT("peerHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(ReqStartIdx == 0);
	CHECK(ReqCompleteIdx > ReqStartIdx);
	CHECK(FinalRespIdx > ReqCompleteIdx);
	CHECK(WriteDoneIdx > FinalRespIdx);
	CHECK(LocalHalfIdx > WriteDoneIdx);
	CHECK(PeerHalfIdx > LocalHalfIdx);
	CHECK(LocalFullIdx > PeerHalfIdx);
	CHECK(Timeline.FindEventIndex(TEXT("enterGracefulIdle")) == INDEX_NONE);
	REQUIRE(Timeline.Events.IsValidIndex(WriteDoneIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalHalfIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalFullIdx));
	CHECK(Timeline.Events[WriteDoneIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalHalfIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalFullIdx].BytesFlushedSoFar == Read.Bytes.Num());
	REQUIRE(Timeline.bHasPeerClosedAt);
	REQUIRE(Timeline.bHasLocalClosedAt);
	CHECK(Timeline.PeerClosedAtUs <= Timeline.LocalClosedAtUs);
	CHECK(Timeline.LocalClosedAtUs <= Timeline.PeerClosedAtUs + Timeline.MaximumPeerDelayUs);
	CHECK(Timeline.SaveIfRequested());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for keep-alive reuse and graceful idle closure", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	const bool bHttp10KeepAlive = GENERATE(false, true);
	CAPTURE(bHttp10KeepAlive);

	const TCHAR* CaseName = bHttp10KeepAlive ? TEXT("closure-http10-keep-alive-reuse") : TEXT("closure-http11-graceful-idle-reuse");
	const TCHAR* HttpVersionLabel = bHttp10KeepAlive ? TEXT("http10") : TEXT("http11");
	const ANSICHAR* RequestText = bHttp10KeepAlive
		? "GET /keep-alive-reuse HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"
		: "GET /keep-alive-reuse HTTP/1.1\r\nHost: localhost\r\n\r\n";

	const TArray<FFieldLineRecord> RequestFields = bHttp10KeepAlive
		? TArray<FFieldLineRecord>{ { TEXT("Host"), TEXT("localhost") }, { TEXT("Connection"), TEXT("keep-alive") } }
		: TArray<FFieldLineRecord>{ { TEXT("Host"), TEXT("localhost") } };
	const TArray<FFieldLineRecord> EmptyFields;

	FClosureTimelineCapture Timeline(CaseName);
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 ExchangeFlushedStart = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bExchangeFinalResponseStarted = false;
	bool bExchangeWriteCompleted = false;
	int32 ExchangeFinalRespEventIdx = INDEX_NONE;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bExchangeFinalResponseStarted && !bExchangeWriteCompleted)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, ExchangeFlushedStart, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bExchangeWriteCompleted = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(TEXT("gracefulStop"), Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("gracefulStop"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/keep-alive-reuse")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		bExchangeFinalResponseStarted = true;
		ExchangeFinalRespEventIdx = Timeline.RecordFinalResponseStarted(HttpVersionLabel, true, RequestFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("reuse-%d"), DispatchCount), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());

	const TArray<uint8> RequestBytes = MakeRequestOctets(RequestText, {});
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };

	for (int32 ExchangeIndex = 1; ExchangeIndex <= 2; ++ExchangeIndex)
	{
		ExchangeFlushedStart = FlushedWireBytes.Num();
		bExchangeFinalResponseStarted = false;
		bExchangeWriteCompleted = false;
		ExchangeFinalRespEventIdx = INDEX_NONE;

		Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
		Timeline.RecordRequestStarted(HttpVersionLabel, Connection->GetState(), TotalFlushedBytes);
		SendOctets(ClientSocket.Get(), RequestBytes);

		FWireRead ExchangeRead;
		const FString ExpectedSuffix = FString::Printf(TEXT("\r\n\r\nreuse-%d"), ExchangeIndex);
		ReadWhileTicking(ClientSocket.Get(), ExchangeRead, TickServer, [&]()
		{
			return Connection->GetState() == EHttpConnectionState::AwaitingRead && BodyStreamTestHelpers::GetHeaders(ExchangeRead.Bytes, ExchangeRead.Bytes.Num()).EndsWith(ExpectedSuffix, ESearchCase::CaseSensitive);
		});
		REQUIRE(!ExchangeRead.bClosed);
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
		REQUIRE(bExchangeWriteCompleted);
		CHECK(DispatchCount == ExchangeIndex);
		CHECK(ShutdownWriteCalls == 0);
		CHECK(DestroySocketCalls == 0);
		CHECK(TotalFlushedBytes == ExchangeFlushedStart + ExchangeRead.Bytes.Num());

		const int32 HeadEnd = FindHeaderEndOffset(ExchangeRead.Bytes);
		REQUIRE(HeadEnd != INDEX_NONE);
		const FString WireHead = SliceWireText(ExchangeRead.Bytes, 0, HeadEnd);
		const TArray<FFieldLineRecord> ObservedResponseFields = ParseWireHeaderFields(ExchangeRead.Bytes, 0, HeadEnd);
		Timeline.SetEventResponseFields(ExchangeFinalRespEventIdx, ObservedResponseFields);
		CHECK(WireHead.Contains(TEXT("connection: keep-alive\r\n"), ESearchCase::IgnoreCase));
		CHECK(HasConnectionOption(ObservedResponseFields, TEXT("keep-alive")));
		CHECK(!HasConnectionOption(ObservedResponseFields, TEXT("close")));

		Timeline.RecordEnterGracefulIdle(Connection->GetState(), TotalFlushedBytes);
	}

	Connection->RequestDestroy(true);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	CHECK(ShutdownWriteCalls == 1);
	CHECK(DestroySocketCalls == 0);

	FWireRead EofRead;
	ReadWhileTicking(ClientSocket.Get(), EofRead, TickServer, []() { return false; });
	CHECK(EofRead.bClosed);
	CHECK(EofRead.bEndOfFile);
	CHECK(EofRead.Bytes.IsEmpty());

	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);

	Timeline.AssertMonotonicTimestamps();
	const int32 FirstIdleIdx = Timeline.FindEventIndex(TEXT("enterGracefulIdle"));
	const int32 SecondStartIdx = Timeline.FindEventIndex(TEXT("requestStarted"), FirstIdleIdx + 1);
	const int32 SecondIdleIdx = Timeline.FindEventIndex(TEXT("enterGracefulIdle"), SecondStartIdx + 1);
	const int32 LocalHalfIdx = Timeline.FindEventIndex(TEXT("localHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(FirstIdleIdx != INDEX_NONE);
	CHECK(SecondStartIdx > FirstIdleIdx);
	CHECK(SecondIdleIdx > SecondStartIdx);
	CHECK(LocalHalfIdx > SecondIdleIdx);
	CHECK(LocalFullIdx > LocalHalfIdx);
	CHECK(Timeline.SaveIfRequested());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for temporary write backpressure recovery", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	FClosureTimelineCapture Timeline(TEXT("closure-write-backpressure-recovery"));
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 ExchangeFlushedStart = 0;
	int32 BlockedSendAttempts = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bExchangeFinalResponseStarted = false;
	bool bExchangeWriteCompleted = false;
	int32 ExchangeFinalRespEventIdx = INDEX_NONE;

	const TArray<FFieldLineRecord> RequestFields = { { TEXT("Host"), TEXT("localhost") } };
	const TArray<FFieldLineRecord> EmptyFields;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32 Requested, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bExchangeFinalResponseStarted && !bExchangeWriteCompleted)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, ExchangeFlushedStart, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bExchangeWriteCompleted = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
		else if (bSent && Requested > 0 && BytesSent == 0)
		{
			++BlockedSendAttempts;
			if (BlockedSendAttempts == 1)
			{
				Timeline.RecordWriteBackpressureObserved(Connection->GetState(), TotalFlushedBytes);
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(TEXT("gracefulStop"), Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("gracefulStop"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/write-backpressure")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		bExchangeFinalResponseStarted = true;
		ExchangeFinalRespEventIdx = Timeline.RecordFinalResponseStarted(TEXT("http11"), true, RequestFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);
		OnComplete(FHttpServerResponse::Create(FString(TEXT("backpressure-recovered")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());

	BlockSocketWrites();
	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http11"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /write-backpressure HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));

	TickUntil([&]() { return DispatchCount == 1 && BlockedSendAttempts >= 1; });
	REQUIRE(DispatchCount == 1);
	REQUIRE(BlockedSendAttempts >= 1);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	CHECK(TotalFlushedBytes == 0);
	CHECK(!bExchangeWriteCompleted);
	CHECK(ShutdownWriteCalls == 0);
	CHECK(DestroySocketCalls == 0);

	ServerSocket->bWritesBlocked = false;
	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [&]()
	{
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).EndsWith(TEXT("\r\n\r\nbackpressure-recovered"), ESearchCase::CaseSensitive);
	});
	REQUIRE(!Read.bClosed);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	REQUIRE(bExchangeWriteCompleted);
	CHECK(TotalFlushedBytes == Read.Bytes.Num());
	CHECK(ShutdownWriteCalls == 0);
	CHECK(DestroySocketCalls == 0);

	const int32 FirstHeadEnd = FindHeaderEndOffset(Read.Bytes);
	REQUIRE(FirstHeadEnd != INDEX_NONE);
	const FString FirstWireHead = SliceWireText(Read.Bytes, 0, FirstHeadEnd);
	const TArray<FFieldLineRecord> FirstResponseFields = ParseWireHeaderFields(Read.Bytes, 0, FirstHeadEnd);
	Timeline.SetEventResponseFields(ExchangeFinalRespEventIdx, FirstResponseFields);
	CHECK(FirstWireHead.Contains(TEXT("connection: keep-alive\r\n"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(FirstResponseFields, TEXT("keep-alive")));
	CHECK(!HasConnectionOption(FirstResponseFields, TEXT("close")));
	Timeline.RecordEnterGracefulIdle(Connection->GetState(), TotalFlushedBytes);

	// Confirm the persistent connection serves a second request after backpressure recovery.
	ExchangeFlushedStart = FlushedWireBytes.Num();
	bExchangeFinalResponseStarted = false;
	bExchangeWriteCompleted = false;
	ExchangeFinalRespEventIdx = INDEX_NONE;

	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http11"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /write-backpressure HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));
	FWireRead SecondRead;
	ReadWhileTicking(ClientSocket.Get(), SecondRead, TickServer, [&]()
	{
		return Connection->GetState() == EHttpConnectionState::AwaitingRead && BodyStreamTestHelpers::GetHeaders(SecondRead.Bytes, SecondRead.Bytes.Num()).EndsWith(TEXT("\r\n\r\nbackpressure-recovered"), ESearchCase::CaseSensitive);
	});
	REQUIRE(!SecondRead.bClosed);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	REQUIRE(bExchangeWriteCompleted);
	CHECK(DispatchCount == 2);
	CHECK(TotalFlushedBytes == ExchangeFlushedStart + SecondRead.Bytes.Num());

	const int32 SecondHeadEnd = FindHeaderEndOffset(SecondRead.Bytes);
	REQUIRE(SecondHeadEnd != INDEX_NONE);
	const FString SecondWireHead = SliceWireText(SecondRead.Bytes, 0, SecondHeadEnd);
	const TArray<FFieldLineRecord> SecondResponseFields = ParseWireHeaderFields(SecondRead.Bytes, 0, SecondHeadEnd);
	Timeline.SetEventResponseFields(ExchangeFinalRespEventIdx, SecondResponseFields);
	CHECK(SecondWireHead.Contains(TEXT("connection: keep-alive\r\n"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(SecondResponseFields, TEXT("keep-alive")));
	CHECK(!HasConnectionOption(SecondResponseFields, TEXT("close")));
	Timeline.RecordEnterGracefulIdle(Connection->GetState(), TotalFlushedBytes);

	Connection->RequestDestroy(true);
	REQUIRE(Connection->GetState() == EHttpConnectionState::Closing);
	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);

	Timeline.AssertMonotonicTimestamps();
	const int32 BlockedIdx = Timeline.FindEventIndex(TEXT("writeBackpressureObserved"));
	const int32 WriteDoneIdx = Timeline.FindEventIndex(TEXT("writeCompleted"));
	const int32 IdleIdx = Timeline.FindEventIndex(TEXT("enterGracefulIdle"));
	const int32 SecondReqIdx = Timeline.FindEventIndex(TEXT("requestStarted"), IdleIdx + 1);
	const int32 PeerHalfIdx = Timeline.FindEventIndex(TEXT("peerHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(BlockedIdx != INDEX_NONE);
	CHECK(WriteDoneIdx > BlockedIdx);
	CHECK(IdleIdx > WriteDoneIdx);
	CHECK(SecondReqIdx > IdleIdx);
	CHECK(PeerHalfIdx > SecondReqIdx);
	CHECK(LocalFullIdx > PeerHalfIdx);
	CHECK(Timeline.SaveIfRequested());
	REQUIRE(Timeline.Events.IsValidIndex(BlockedIdx));
	REQUIRE(Timeline.Events.IsValidIndex(WriteDoneIdx));
	REQUIRE(Timeline.Events.IsValidIndex(IdleIdx));
	CHECK(Timeline.Events[BlockedIdx].TimestampUs <= Timeline.Events[WriteDoneIdx].TimestampUs);
	CHECK(Timeline.Events[WriteDoneIdx].TimestampUs <= Timeline.Events[IdleIdx].TimestampUs);
	REQUIRE(Timeline.bHasPeerClosedAt);
	REQUIRE(Timeline.bHasLocalClosedAt);
	CHECK(Timeline.PeerClosedAtUs <= Timeline.LocalClosedAtUs);
	CHECK(Timeline.LocalClosedAtUs <= Timeline.PeerClosedAtUs + Timeline.MaximumPeerDelayUs);
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for rejected malformed requests before close", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;


	FClosureTimelineCapture Timeline(TEXT("closure-rejected-malformed-close"));
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bFinalResponseStarted = false;
	bool bWriteCompletedRecorded = false;
	int32 FinalRespEventIdx = INDEX_NONE;

	const TArray<FFieldLineRecord> EmptyFields;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bFinalResponseStarted && !bWriteCompletedRecorded)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, 0, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bWriteCompletedRecorded = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(TEXT("incompleteRequest"), Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("incompleteRequest"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/close-after-rejection")), EHttpServerRequestVerbs::VERB_POST, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("unexpected")), TEXT("text/plain")));
		return true;
	}));
	REQUIRE(Route.IsValid());

	BlockSocketWrites();
	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http11"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("POST /close-after-rejection HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nContent-Length: 5\r\n\r\nbody", {}));

	{
		TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Writing; });
	}
	REQUIRE(Connection->GetState() == EHttpConnectionState::Writing);
	CHECK(DispatchCount == 0);
	CHECK(ShutdownWriteCalls == 0);
	CHECK(DestroySocketCalls == 0);
	CHECK(TotalFlushedBytes == 0);

	Timeline.RecordRequestIncomplete(Connection->GetState(), TotalFlushedBytes);
	bFinalResponseStarted = true;
	FinalRespEventIdx = Timeline.RecordFinalResponseStarted(TEXT("http11"), false, EmptyFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);

	ServerSocket->bWritesBlocked = false;
	FWireRead Read;
	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });

	REQUIRE(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	REQUIRE(bWriteCompletedRecorded);
	CHECK(ShutdownWriteCalls == 1);
	CHECK(DestroySocketCalls == 0);
	CHECK(TotalFlushedBytes == Read.Bytes.Num());
	CHECK(FlushedWireBytes == Read.Bytes);

	const int32 HeadEnd = FindHeaderEndOffset(Read.Bytes);
	REQUIRE(HeadEnd != INDEX_NONE);
	const FString WireHead = SliceWireText(Read.Bytes, 0, HeadEnd);
	const TArray<FFieldLineRecord> ObservedResponseFields = ParseWireHeaderFields(Read.Bytes, 0, HeadEnd);
	Timeline.SetEventResponseFields(FinalRespEventIdx, ObservedResponseFields);
	CHECK(WireHead.StartsWith(TEXT("HTTP/1.1 400 "), ESearchCase::CaseSensitive));
	CHECK(WireHead.Contains(TEXT("connection: close\r\n"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(ObservedResponseFields, TEXT("close")));
	CHECK(!HasConnectionOption(ObservedResponseFields, TEXT("keep-alive")));

	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);
	CHECK(DispatchCount == 0);

	Timeline.AssertMonotonicTimestamps();
	const int32 IncompleteIdx = Timeline.FindEventIndex(TEXT("requestIncomplete"));
	const int32 FinalRespIdx = Timeline.FindEventIndex(TEXT("finalResponseStarted"));
	const int32 WriteDoneIdx = Timeline.FindEventIndex(TEXT("writeCompleted"));
	const int32 LocalHalfIdx = Timeline.FindEventIndex(TEXT("localHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(IncompleteIdx != INDEX_NONE);
	CHECK(FinalRespIdx > IncompleteIdx);
	CHECK(WriteDoneIdx > FinalRespIdx);
	CHECK(LocalHalfIdx > WriteDoneIdx);
	CHECK(LocalFullIdx > LocalHalfIdx);
	CHECK(Timeline.FindEventIndex(TEXT("enterGracefulIdle")) == INDEX_NONE);
	CHECK(Timeline.SaveIfRequested());
	REQUIRE(Timeline.Events.IsValidIndex(WriteDoneIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalHalfIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalFullIdx));
	CHECK(Timeline.Events[WriteDoneIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalHalfIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalFullIdx].BytesFlushedSoFar == Read.Bytes.Num());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for deferred server close with pending request", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	const bool bWithInformational103 = GENERATE(false, true);
	CAPTURE(bWithInformational103);

	const TCHAR* CaseName = bWithInformational103
		? TEXT("closure-server-deferred-close-with-103")
		: TEXT("closure-server-deferred-close-no-103");
	const TArray<FFieldLineRecord> RequestFields = { { TEXT("Host"), TEXT("localhost") } };
	const TArray<FFieldLineRecord> EmptyFields;

	FClosureTimelineCapture Timeline(CaseName);
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 FinalResponseStartOffset = 0;
	int32 FinalFlushedStartOffset = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bFinalResponseStarted = false;
	bool bWriteCompletedRecorded = false;
	int32 InterimEventIdx = INDEX_NONE;
	int32 FinalRespEventIdx = INDEX_NONE;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bFinalResponseStarted && !bWriteCompletedRecorded)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, FinalFlushedStartOffset, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bWriteCompletedRecorded = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(TEXT("serverPendingRequestDeferredClose"), Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("serverPendingRequestDeferredClose"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	FHttpResultCallback PendingCallback;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/deferred-listener-close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		PendingCallback = OnComplete;
		return true;
	}));
	REQUIRE(Route.IsValid());

	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };

	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http11"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /deferred-listener-close HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));

	TickUntil([&]() { return static_cast<bool>(PendingCallback); });
	REQUIRE(static_cast<bool>(PendingCallback));
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);

	// Queue a follow-up request on the wire to verify deferred close prevents reuse.
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /deferred-listener-close HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));

	FWireRead Read;
	if (bWithInformational103)
	{
		TUniquePtr<FHttpServerResponse> Interim = MakeUnique<FHttpServerResponse>();
		Interim->Code = static_cast<EHttpServerResponseCodes>(103);
		InterimEventIdx = Timeline.RecordInterimResponseStarted(103, EmptyFields, Connection->GetState(), TotalFlushedBytes);
		PendingCallback(MoveTemp(Interim));
		ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [&]()
		{
			return Connection->GetState() == EHttpConnectionState::AwaitingProcessing && FindHeaderEndOffset(Read.Bytes) != INDEX_NONE;
		});
		REQUIRE(!Read.bClosed);
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);

		const int32 InterimHeadEnd = FindHeaderEndOffset(Read.Bytes);
		REQUIRE(InterimHeadEnd != INDEX_NONE);
		FinalResponseStartOffset = InterimHeadEnd;
		FinalFlushedStartOffset = FlushedWireBytes.Num();
		CHECK(FinalFlushedStartOffset == InterimHeadEnd);

		const FString InterimWireHead = SliceWireText(Read.Bytes, 0, InterimHeadEnd);
		const TArray<FFieldLineRecord> ObservedInterimFields = ParseWireHeaderFields(Read.Bytes, 0, InterimHeadEnd);
		Timeline.SetEventResponseFields(InterimEventIdx, ObservedInterimFields);
		CHECK(InterimWireHead.StartsWith(TEXT("HTTP/1.1 103 "), ESearchCase::CaseSensitive));
		CHECK(!InterimWireHead.Contains(TEXT("connection: close"), ESearchCase::IgnoreCase));
		CHECK(!HasConnectionOption(ObservedInterimFields, TEXT("close")));
	}

	Timeline.RecordServerDeferredCloseRequested(Connection->GetState(), TotalFlushedBytes);
	Connection->RequestDestroy(true);
	REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	CHECK(ShutdownWriteCalls == 0);
	CHECK(DestroySocketCalls == 0);

	bFinalResponseStarted = true;
	FinalRespEventIdx = Timeline.RecordFinalResponseStarted(TEXT("http11"), true, RequestFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);
	PendingCallback(FHttpServerResponse::Create(FString(TEXT("deferred-final")), TEXT("text/plain")));

	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });
	REQUIRE(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	REQUIRE(bWriteCompletedRecorded);
	CHECK(ShutdownWriteCalls == 1);
	CHECK(DestroySocketCalls == 0);
	CHECK(DispatchCount == 1);
	CHECK(TotalFlushedBytes == Read.Bytes.Num());
	CHECK(FlushedWireBytes == Read.Bytes);

	const int32 FinalHeadEnd = FindHeaderEndOffset(Read.Bytes, FinalResponseStartOffset);
	REQUIRE(FinalHeadEnd != INDEX_NONE);
	const FString FinalWireHead = SliceWireText(Read.Bytes, FinalResponseStartOffset, FinalHeadEnd);
	const FString FinalWireMessage = SliceWireText(Read.Bytes, FinalResponseStartOffset, Read.Bytes.Num());
	const TArray<FFieldLineRecord> ObservedFinalFields = ParseWireHeaderFields(Read.Bytes, FinalResponseStartOffset, FinalHeadEnd);
	Timeline.SetEventResponseFields(FinalRespEventIdx, ObservedFinalFields);
	CHECK(FinalWireHead.StartsWith(TEXT("HTTP/1.1 200 "), ESearchCase::CaseSensitive));
	CHECK(FinalWireHead.Contains(TEXT("connection: close\r\n"), ESearchCase::IgnoreCase));
	CHECK(!FinalWireHead.Contains(TEXT("keep-alive"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(ObservedFinalFields, TEXT("close")));
	CHECK(!HasConnectionOption(ObservedFinalFields, TEXT("keep-alive")));
	CHECK(!HasHeaderNamed(ObservedFinalFields, TEXT("keep-alive")));
	CHECK(FinalWireMessage.EndsWith(TEXT("\r\n\r\ndeferred-final"), ESearchCase::CaseSensitive));

	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);
	CHECK(DispatchCount == 1);

	Timeline.AssertMonotonicTimestamps();
	const int32 DeferredIdx = Timeline.FindEventIndex(TEXT("serverDeferredCloseRequested"));
	const int32 FinalRespIdx = Timeline.FindEventIndex(TEXT("finalResponseStarted"));
	const int32 WriteDoneIdx = Timeline.FindEventIndex(TEXT("writeCompleted"));
	const int32 LocalHalfIdx = Timeline.FindEventIndex(TEXT("localHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(DeferredIdx != INDEX_NONE);
	if (bWithInformational103)
	{
		const int32 InterimIdx = Timeline.FindEventIndex(TEXT("interimResponseStarted"));
		CHECK(InterimIdx != INDEX_NONE);
		CHECK(DeferredIdx > InterimIdx);
	}
	CHECK(FinalRespIdx > DeferredIdx);
	CHECK(WriteDoneIdx > FinalRespIdx);
	CHECK(LocalHalfIdx > WriteDoneIdx);
	CHECK(LocalFullIdx > LocalHalfIdx);
	CHECK(Timeline.FindEventIndex(TEXT("enterGracefulIdle")) == INDEX_NONE);
	CHECK(Timeline.SaveIfRequested());
	REQUIRE(Timeline.Events.IsValidIndex(WriteDoneIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalHalfIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalFullIdx));
	CHECK(Timeline.Events[WriteDoneIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalHalfIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalFullIdx].BytesFlushedSoFar == Read.Bytes.Num());
}

TEST_CASE("HTTP closure history signals a missing event", HTTP_TAG)
{
	using namespace ClosureHistoryTestHelpers;

	const FClosureTimelineCapture Timeline(TEXT("missing-event"));
	CHECK(Timeline.FindEventIndex(TEXT("writeCompleted")) == INDEX_NONE);
	CHECK_FALSE(Timeline.Events.IsValidIndex(Timeline.FindEventIndex(TEXT("localFullClosed"))));
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for timely peer disconnect monitoring", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	const bool bIdlePeerClose = GENERATE(true, false);
	CAPTURE(bIdlePeerClose);

	const TCHAR* CaseName = bIdlePeerClose
		? TEXT("closure-peer-closure-idle-monitoring")
		: TEXT("closure-peer-closure-inflight-monitoring");
	const TArray<FFieldLineRecord> RequestFields = { { TEXT("Host"), TEXT("localhost") } };
	const TArray<FFieldLineRecord> EmptyFields;

	FClosureTimelineCapture Timeline(CaseName, 5000000);
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bFinalResponseStarted = false;
	bool bWriteCompletedRecorded = false;
	int32 FinalRespEventIdx = INDEX_NONE;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bFinalResponseStarted && !bWriteCompletedRecorded)
			{
				int32 ExpectedEndOffset = INDEX_NONE;
				if (TryGetContentLengthResponseEndOffset(FlushedWireBytes, 0, ExpectedEndOffset) && FlushedWireBytes.Num() >= ExpectedEndOffset)
				{
					bWriteCompletedRecorded = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("peerFullClose"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	FHttpResultCallback ParkedCallback;
	FHttpRouteOptions RouteOptions;
	RouteOptions.bDetectClientDisconnect = !bIdlePeerClose;
	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/peer-close")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		if (bIdlePeerClose)
		{
			bFinalResponseStarted = true;
			FinalRespEventIdx = Timeline.RecordFinalResponseStarted(TEXT("http11"), true, RequestFields, EmptyFields, TEXT("contentLength"), Connection->GetState(), TotalFlushedBytes);
			OnComplete(FHttpServerResponse::Create(FString(TEXT("alive")), TEXT("text/plain")));
		}
		else
		{
			ParkedCallback = OnComplete;
		}
		return true;
	}), RouteOptions);
	REQUIRE(Route.IsValid());

	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };

	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http11"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /peer-close HTTP/1.1\r\nHost: localhost\r\n\r\n", {}));

	if (bIdlePeerClose)
	{
		FWireRead Read;
		ReadWhileTicking(ClientSocket.Get(), Read, TickServer, [&]()
		{
			return Connection->GetState() == EHttpConnectionState::AwaitingRead && BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).EndsWith(TEXT("\r\n\r\nalive"), ESearchCase::CaseSensitive);
		});
		REQUIRE(!Read.bClosed);
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingRead);
		REQUIRE(bWriteCompletedRecorded);
		CHECK(TotalFlushedBytes == Read.Bytes.Num());
		CHECK(FlushedWireBytes == Read.Bytes);

		const int32 HeadEnd = FindHeaderEndOffset(Read.Bytes);
		REQUIRE(HeadEnd != INDEX_NONE);
		const FString WireHead = SliceWireText(Read.Bytes, 0, HeadEnd);
		const TArray<FFieldLineRecord> ObservedResponseFields = ParseWireHeaderFields(Read.Bytes, 0, HeadEnd);
		Timeline.SetEventResponseFields(FinalRespEventIdx, ObservedResponseFields);
		CHECK(WireHead.Contains(TEXT("connection: keep-alive\r\n"), ESearchCase::IgnoreCase));
		CHECK(HasConnectionOption(ObservedResponseFields, TEXT("keep-alive")));
		CHECK(!HasConnectionOption(ObservedResponseFields, TEXT("close")));

		Timeline.RecordEnterGracefulIdle(Connection->GetState(), TotalFlushedBytes);
		Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	}
	else
	{
		TickUntil([&]() { return static_cast<bool>(ParkedCallback); });
		REQUIRE(static_cast<bool>(ParkedCallback));
		REQUIRE(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
		Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingProcessing);
	}

	Timeline.RecordPeerFullClosed(Connection->GetState(), TotalFlushedBytes);
	ClientSocket.Reset();

	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);
	CHECK(DispatchCount == 1);

	Timeline.AssertMonotonicTimestamps();
	const int32 PeerFullIdx = Timeline.FindEventIndex(TEXT("peerFullClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(PeerFullIdx != INDEX_NONE);
	CHECK(LocalFullIdx > PeerFullIdx);
	REQUIRE(Timeline.bHasPeerClosedAt);
	REQUIRE(Timeline.bHasLocalClosedAt);
	CHECK(Timeline.PeerClosedAtUs <= Timeline.LocalClosedAtUs);
	CHECK(Timeline.LocalClosedAtUs <= Timeline.PeerClosedAtUs + Timeline.MaximumPeerDelayUs);
	CHECK(Timeline.SaveIfRequested());
}

TEST_CASE_METHOD(FHttpConnectionFixture, "Local http server captures ordered close-event history for HTTP 1.0 close-delimited streaming response", HTTP_TAG)
{
	using namespace RequestOctetTestHelpers;
	using namespace StagedCloseTestHelpers;
	using namespace ClosureHistoryTestHelpers;

	FClosureTimelineCapture Timeline(TEXT("closure-http10-close-delimited"));
	TArray<uint8> FlushedWireBytes;
	int32 TotalFlushedBytes = 0;
	int32 ShutdownWriteCalls = 0;
	int32 DestroySocketCalls = 0;
	int32 DispatchCount = 0;
	bool bFinalResponseStarted = false;
	bool bWriteCompletedRecorded = false;
	int32 FinalRespEventIdx = INDEX_NONE;

	const TArray<FFieldLineRecord> RequestFields = { { TEXT("Host"), TEXT("localhost") }, { TEXT("Connection"), TEXT("keep-alive") } };
	const TArray<FFieldLineRecord> EmptyFields;
	constexpr int32 ExpectedStreamBodyBytes = 11;

	ServerSocket->OnSendAttempt = [&](const uint8* Data, int32, int32 BytesSent, bool bSent)
	{
		if (bSent && BytesSent > 0 && Data != nullptr)
		{
			FlushedWireBytes.Append(Data, BytesSent);
			TotalFlushedBytes += BytesSent;
			if (bFinalResponseStarted && !bWriteCompletedRecorded)
			{
				const int32 FlushedHeadEnd = FindHeaderEndOffset(FlushedWireBytes);
				if (FlushedHeadEnd != INDEX_NONE && FlushedWireBytes.Num() >= FlushedHeadEnd + ExpectedStreamBodyBytes)
				{
					bWriteCompletedRecorded = true;
					Timeline.RecordWriteCompleted(Connection->GetState(), TotalFlushedBytes);
				}
			}
		}
	};
	ServerSocket->OnShutdown = [&](ESocketShutdownMode Mode, bool bResult)
	{
		if (Mode == ESocketShutdownMode::Write && bResult)
		{
			++ShutdownWriteCalls;
			Timeline.RecordLocalHalfClosed(TEXT("closeDelimitedFraming"), Connection->GetState(), TotalFlushedBytes);
		}
	};
	ServerSocket->OnDestroyed = [&]()
	{
		++DestroySocketCalls;
		Timeline.RecordLocalFullClosed(TEXT("closeDelimitedFraming"), Connection->GetState(), TotalFlushedBytes);
	};
	ON_SCOPE_EXIT
	{
		if (Connection.IsValid() && Connection->GetState() != EHttpConnectionState::Destroyed && ServerSocket != nullptr)
		{
			ServerSocket->OnSendAttempt = nullptr;
			ServerSocket->OnShutdown = nullptr;
			ServerSocket->OnDestroyed = nullptr;
		}
	};

	const FHttpRouteHandle Route = Router->BindRoute(FHttpPath(TEXT("/close-delimited")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		Timeline.RecordRequestCompleted(RequestFields, Connection->GetState(), TotalFlushedBytes);
		TUniquePtr<FHttpServerResponse> StreamResponse = FHttpServerResponse::Create(FString(TEXT("stream-body")), TEXT("text/plain"));
		StreamResponse->Flags = EHttpServerResponseFlags::MultipleWriteStream;
		bFinalResponseStarted = true;
		FinalRespEventIdx = Timeline.RecordFinalResponseStarted(TEXT("http10"), true, RequestFields, EmptyFields, TEXT("closeDelimited"), Connection->GetState(), TotalFlushedBytes);
		OnComplete(MoveTemp(StreamResponse));
		return true;
	}));
	REQUIRE(Route.IsValid());

	const auto TickServer = [this]() { if (Connection->GetState() != EHttpConnectionState::Destroyed) { Connection->Tick(0.0f); } };

	Timeline.OpenSamples.Add(Connection->GetState() == EHttpConnectionState::AwaitingRead);
	Timeline.RecordRequestStarted(TEXT("http10"), Connection->GetState(), TotalFlushedBytes);
	SendOctets(ClientSocket.Get(), MakeRequestOctets("GET /close-delimited HTTP/1.0\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n", {}));

	FWireRead Read;
	ReadWhileTicking(ClientSocket.Get(), Read, TickServer, []() { return false; });

	REQUIRE(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);
	CHECK(Connection->GetState() == EHttpConnectionState::Closing);
	REQUIRE(bWriteCompletedRecorded);
	CHECK(ShutdownWriteCalls == 1);
	CHECK(DestroySocketCalls == 0);
	CHECK(TotalFlushedBytes == Read.Bytes.Num());
	CHECK(FlushedWireBytes == Read.Bytes);

	const int32 HeadEnd = FindHeaderEndOffset(Read.Bytes);
	REQUIRE(HeadEnd != INDEX_NONE);
	const FString WireHead = SliceWireText(Read.Bytes, 0, HeadEnd);
	const FString WireText = SliceWireText(Read.Bytes, 0, Read.Bytes.Num());
	const TArray<FFieldLineRecord> ObservedResponseFields = ParseWireHeaderFields(Read.Bytes, 0, HeadEnd);
	Timeline.SetEventResponseFields(FinalRespEventIdx, ObservedResponseFields);
	CHECK(WireHead.StartsWith(TEXT("HTTP/1.0 200 "), ESearchCase::CaseSensitive));
	CHECK(WireHead.Contains(TEXT("connection: close\r\n"), ESearchCase::IgnoreCase));
	CHECK(!WireHead.Contains(TEXT("transfer-encoding"), ESearchCase::IgnoreCase));
	CHECK(!WireHead.Contains(TEXT("content-length"), ESearchCase::IgnoreCase));
	CHECK(HasConnectionOption(ObservedResponseFields, TEXT("close")));
	CHECK(!HasHeaderNamed(ObservedResponseFields, TEXT("transfer-encoding")));
	CHECK(!HasHeaderNamed(ObservedResponseFields, TEXT("content-length")));
	CHECK(WireText.EndsWith(TEXT("\r\n\r\nstream-body"), ESearchCase::CaseSensitive));

	Timeline.RecordPeerHalfClosed(Connection->GetState(), TotalFlushedBytes);
	REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	TickUntil([this]() { return Connection->GetState() == EHttpConnectionState::Destroyed; });
	REQUIRE(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(DestroySocketCalls == 1);
	CHECK(DispatchCount == 1);

	Timeline.AssertMonotonicTimestamps();
	const int32 FinalRespIdx = Timeline.FindEventIndex(TEXT("finalResponseStarted"));
	const int32 WriteDoneIdx = Timeline.FindEventIndex(TEXT("writeCompleted"));
	const int32 LocalHalfIdx = Timeline.FindEventIndex(TEXT("localHalfClosed"));
	const int32 LocalFullIdx = Timeline.FindEventIndex(TEXT("localFullClosed"));
	CHECK(FinalRespIdx != INDEX_NONE);
	CHECK(WriteDoneIdx > FinalRespIdx);
	CHECK(LocalHalfIdx > WriteDoneIdx);
	CHECK(LocalFullIdx > LocalHalfIdx);
	CHECK(Timeline.FindEventIndex(TEXT("enterGracefulIdle")) == INDEX_NONE);
	CHECK(Timeline.SaveIfRequested());
	REQUIRE(Timeline.Events.IsValidIndex(WriteDoneIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalHalfIdx));
	REQUIRE(Timeline.Events.IsValidIndex(LocalFullIdx));
	CHECK(Timeline.Events[WriteDoneIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalHalfIdx].BytesFlushedSoFar == Read.Bytes.Num());
	CHECK(Timeline.Events[LocalFullIdx].BytesFlushedSoFar == Read.Bytes.Num());
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server releases streaming response resources on BeginClose before peer closes", HTTP_TAG)
{
	using namespace SseTestHelpers;
	using namespace StagedCloseTestHelpers;

	TWeakPtr<const FHttpConnectionLiveness> ConnectionLiveness;
	TWeakPtr<TQueue<TArray<uint8>, EQueueMode::Spsc>> StreamingQueue;
	TWeakPtr<TAtomic<bool>> StreamingComplete;
	int32 DispatchCount = 0;

	StartServerWithHandler(FHttpPath(TEXT("/beginclose_streaming_release")), EHttpServerRequestVerbs::VERB_GET, FHttpRequestHandler::CreateLambda([&](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		++DispatchCount;
		ConnectionLiveness = Request.ConnectionLiveness.Get(TWeakPtr<const FHttpConnectionLiveness>());

		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = EHttpServerResponseCodes::Ok;
		Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		Response->Headers.Add(TEXT("Content-Type"), { TEXT("text/plain") });
		Response->StreamingBodyQueue = MakeShared<TQueue<TArray<uint8>, EQueueMode::Spsc>>();
		Response->StreamingBodyComplete = MakeShared<TAtomic<bool>>(false);
		StreamingQueue = Response->StreamingBodyQueue;
		StreamingComplete = Response->StreamingBodyComplete;

		CHECK(ConnectionLiveness.IsValid());
		CHECK(StreamingQueue.IsValid());
		CHECK(StreamingComplete.IsValid());

		Response->StreamingBodyQueue->Enqueue(TArray<uint8>{ 'h', 'e', 'l', 'l', 'o' });
		Response->StreamingBodyComplete->Store(true);

		OnComplete(MoveTemp(Response));
		return true;
	}));

	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);
	FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
	REQUIRE(ClientSocket != nullptr);
	ON_SCOPE_EXIT
	{
		if (ClientSocket != nullptr)
		{
			SocketSubsystem->DestroySocket(ClientSocket);
			ClientSocket = nullptr;
		}
	};

	SendRequest(ClientSocket, TEXT("GET /beginclose_streaming_release HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));

	const double CloseStart = FPlatformTime::Seconds();
	FWireRead Read;
	ReadWhileTicking(ClientSocket, Read, [this]() { HttpServerModule->Tick(TickFrequency); }, []() { return false; });

	REQUIRE(DispatchCount == 1);
	REQUIRE(Read.bClosed);
	CHECK(Read.bEndOfFile);
	CHECK(Read.CloseError == ESocketErrors::SE_NO_ERROR);

	const int32 BodyStart = BodyStreamTestHelpers::FindBodyStart(Read.Bytes);
	REQUIRE(BodyStart != INDEX_NONE);
	const FString Headers = BodyStreamTestHelpers::GetHeaders(Read.Bytes, BodyStart).ToLower();
	CHECK(Headers.StartsWith(TEXT("http/1.1 200 "), ESearchCase::CaseSensitive));
	CHECK(Headers.Contains(TEXT("\r\ntransfer-encoding: chunked\r\n")));
	CHECK(Headers.Contains(TEXT("\r\nconnection: close\r\n")));
	const FString WireBody = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).Mid(BodyStart);
	CHECK(WireBody.Equals(TEXT("5\r\nhello\r\n0\r\n\r\n"), ESearchCase::CaseSensitive));

	HttpServerModule->Tick(TickFrequency);
	const double ReleaseElapsed = FPlatformTime::Seconds() - CloseStart;

	CHECK(ReleaseElapsed < 2.0);
	CHECK(!ConnectionLiveness.IsValid());
	CHECK(!StreamingQueue.IsValid());
	CHECK(!StreamingComplete.IsValid());

	HttpServerModule->StopAllListeners();
	CHECK(HttpServerModule->HasPendingListeners());

	SocketSubsystem->DestroySocket(ClientSocket);
	ClientSocket = nullptr;

	TickUntil(HttpServerModule, TickFrequency, 600, [this]() { return !HttpServerModule->HasPendingListeners(); });
	CHECK(!HttpServerModule->HasPendingListeners());
}


TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server enforces request-target and header-section limits with 414 and 431", HTTP_TAG)
{
	using namespace StagedCloseTestHelpers;
	using namespace SseTestHelpers;

	StartServerWithHandler(
		FHttpPath(TEXT("/request-limits")),
		EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_HEAD,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
		{
			OnComplete(FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain")));
			return true;
		}));

	const TCHAR* Section = TEXT("HTTPServer.Connections");
	FString PreviousTargetLimit;
	FString PreviousHeaderLimit;
	const bool bHadTargetLimit = GConfig->GetString(Section, TEXT("MaxRequestTargetBytes"), PreviousTargetLimit, GEngineIni);
	const bool bHadHeaderLimit = GConfig->GetString(Section, TEXT("MaxRequestHeaderBytes"), PreviousHeaderLimit, GEngineIni);
	FConfigFile* const EngineConfig = GConfig->FindConfigFile(GEngineIni);
	const bool bWasDirty = EngineConfig && EngineConfig->Dirty;
	ON_SCOPE_EXIT
	{
		const auto RestoreLimit = [&](const TCHAR* Key, bool bHadKey, const FString& PreviousValue)
		{
			if (bHadKey)
			{
				GConfig->SetString(Section, Key, *PreviousValue, GEngineIni);
			}
			else
			{
				GConfig->RemoveKey(Section, Key, GEngineIni);
			}
		};
		RestoreLimit(TEXT("MaxRequestTargetBytes"), bHadTargetLimit, PreviousTargetLimit);
		RestoreLimit(TEXT("MaxRequestHeaderBytes"), bHadHeaderLimit, PreviousHeaderLimit);
		if (EngineConfig)
		{
			EngineConfig->Dirty = bWasDirty;
		}
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
	};
	GConfig->SetString(Section, TEXT("MaxRequestTargetBytes"), TEXT("7168"), GEngineIni);
	GConfig->SetString(Section, TEXT("MaxRequestHeaderBytes"), TEXT("61440"), GEngineIni);
	FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
	const FHttpServerConnectionConfig Config = FHttpServerConfig::GetConnectionConfig();
	REQUIRE(Config.MaxRequestTargetBytes == 7168);
	REQUIRE(Config.MaxRequestHeaderBytes == 61440);

	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	auto SendAndReadAll = [this, SocketSubsystem](const FString& RawRequest, const TCHAR* CaptureName) -> FWireRead
	{
		FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
		REQUIRE(ClientSocket != nullptr);
		ON_SCOPE_EXIT
		{
			SocketSubsystem->DestroySocket(ClientSocket);
		};
		const FTCHARToUTF8 RequestUtf8(*RawRequest);
		TArray<uint8> RequestBytes;
		RequestBytes.Append(reinterpret_cast<const uint8*>(RequestUtf8.Get()), RequestUtf8.Length());
		SendRequest(ClientSocket, RawRequest);
		FWireRead Read;
		ReadWhileTicking(ClientSocket, Read, [this]() { HttpServerModule->Tick(TickFrequency); }, []() { return false; });
		CHECK(SaveWireCapture(CaptureName, RequestBytes, Read));
		return Read;
	};

	const FString Prefix(TEXT("/request-limits?p="));
	{
		FScopedCVar<bool> StrictParsing(TEXT("HTTPServer.StrictParsingEnabled"), false);
		for (int32 ExtraBytes : { 0, 1 })
		{
			CAPTURE(ExtraBytes);
			const FString Target = Prefix + FString::ChrN(Config.MaxRequestTargetBytes - Prefix.Len() + ExtraBytes, TEXT('t'));
			const FWireRead Read = SendAndReadAll(FString::Printf(TEXT("get\t %s\tHTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), *Target), ExtraBytes ? TEXT("legacy-over-limit") : TEXT("legacy-at-limit"));
			REQUIRE(Read.bEndOfFile);
			CHECK(BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num()).StartsWith(ExtraBytes ? TEXT("HTTP/1.1 414 ") : TEXT("HTTP/1.1 200 ")));
		}
		const FString HeadTarget = Prefix + FString::ChrN(Config.MaxRequestTargetBytes + 1 - Prefix.Len(), TEXT('h'));
		const FWireRead HeadRead = SendAndReadAll(TEXT("head\t") + HeadTarget, TEXT("legacy-head-over-limit"));
		REQUIRE(HeadRead.bEndOfFile);
		const FString HeadWire = BodyStreamTestHelpers::GetHeaders(HeadRead.Bytes, HeadRead.Bytes.Num());
		CHECK(HeadWire.StartsWith(TEXT("HTTP/1.1 414 ")));
		CHECK(HeadWire.EndsWith(TEXT("\r\n\r\n")));
	}
	{
		const FString ExactTarget = Prefix + FString::ChrN(Config.MaxRequestTargetBytes - Prefix.Len(), TEXT('a'));
		const FWireRead Read = SendAndReadAll(
			FString::Printf(TEXT("GET %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), *ExactTarget),
			TEXT("webtests-request-limits-target-exact-200"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 200 ")));
		CHECK(Wire.EndsWith(TEXT("\r\n\r\nok")));
	}
	{
		const FString OverTarget = Prefix + FString::ChrN(Config.MaxRequestTargetBytes + 1 - Prefix.Len(), TEXT('b'));
		const FWireRead Read = SendAndReadAll(
			FString::Printf(TEXT("GET %s"), *OverTarget),
			TEXT("webtests-request-limits-target-truncated-414"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 414 ")));
	}
	{
		const FString OverTarget = Prefix + FString::ChrN(Config.MaxRequestTargetBytes + 1 - Prefix.Len(), TEXT('c'));
		const FWireRead Read = SendAndReadAll(
			FString::Printf(TEXT("HEAD %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"), *OverTarget),
			TEXT("webtests-request-limits-head-414"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 414 ")));
		CHECK(Wire.EndsWith(TEXT("\r\n\r\n")));
	}
	{
		const FString HeadPrefix(TEXT("GET /request-limits HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nX-Pad: "));
		const FString HeadSuffix(TEXT("\r\n\r\n"));
		const FString ExactHeaders = HeadPrefix + FString::ChrN(Config.MaxRequestHeaderBytes - HeadPrefix.Len() - HeadSuffix.Len(), TEXT('h')) + HeadSuffix;
		const FWireRead Read = SendAndReadAll(TEXT("\r\n\r\n") + ExactHeaders, TEXT("webtests-request-limits-header-exact-200"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 200 ")));
		CHECK(Wire.EndsWith(TEXT("\r\n\r\nok")));
	}
	{
		const FString HeadPrefix(TEXT("HEAD /request-limits HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nX-Pad: "));
		const FString OverHeaders = HeadPrefix + FString::ChrN(Config.MaxRequestHeaderBytes - HeadPrefix.Len(), TEXT('z'));
		const FWireRead Read = SendAndReadAll(OverHeaders, TEXT("webtests-request-limits-head-431"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 431 ")));
		CHECK(Wire.EndsWith(TEXT("\r\n\r\n")));
	}
	GConfig->SetString(Section, TEXT("MaxRequestTargetBytes"), TEXT("0"), GEngineIni);
	GConfig->SetString(Section, TEXT("MaxRequestHeaderBytes"), TEXT("0"), GEngineIni);
	FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
	const FHttpServerConnectionConfig Unlimited = FHttpServerConfig::GetConnectionConfig();
	REQUIRE(Unlimited.MaxRequestTargetBytes == 0);
	REQUIRE(Unlimited.MaxRequestHeaderBytes == 0);
	const FString LongTarget = Prefix + FString::ChrN(8193, TEXT('a'));
	const FString LongField = FString::ChrN(65537, TEXT('b'));
	const FWireRead UnlimitedRead = SendAndReadAll(FString::Printf(TEXT("GET %s HTTP/1.1\r\nHost: localhost\r\nX-Test: %s\r\nConnection: close\r\n\r\n"), *LongTarget, *LongField), TEXT("request-limits-disabled"));
	REQUIRE(UnlimitedRead.bClosed);
	CHECK(BodyStreamTestHelpers::GetHeaders(UnlimitedRead.Bytes, UnlimitedRead.Bytes.Num()).StartsWith(TEXT("HTTP/1.1 200 ")));
	for (const TCHAR* InvalidLimit : { TEXT("-1"), TEXT("2147483648"), TEXT("12x") })
	{
		INFO(TCHAR_TO_UTF8(InvalidLimit));
		GConfig->SetString(Section, TEXT("MaxRequestTargetBytes"), InvalidLimit, GEngineIni);
		GConfig->SetString(Section, TEXT("MaxRequestHeaderBytes"), InvalidLimit, GEngineIni);
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { Section });
		const FHttpServerConnectionConfig Defaults = FHttpServerConfig::GetConnectionConfig();
		CHECK(Defaults.MaxRequestTargetBytes == 8192);
		CHECK(Defaults.MaxRequestHeaderBytes == 65536);
	}
}

TEST_CASE_METHOD(FLocalHttpServerFixture, "Local http server sanitizes outgoing Connection empty members and bounds incoming empty list members", HTTP_TAG)
{
	using namespace StagedCloseTestHelpers;
	using namespace SseTestHelpers;

	StartServerWithHandler(
		FHttpPath(TEXT("/connection-options")),
		EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(FString(TEXT("ok")), TEXT("text/plain"));
			if (Request.QueryParams.Contains(TEXT("dirty")))
			{
				Response->Headers.Add(TEXT("Connection"), { TEXT(", , x-ext , keep-alive , ") });
			}
			OnComplete(MoveTemp(Response));
			return true;
		}));

	ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(SocketSubsystem != nullptr);

	auto SendAndReadAll = [this, SocketSubsystem](const FString& RawRequest, const TCHAR* CaptureName) -> FWireRead
	{
		FSocket* ClientSocket = ConnectClient(SocketSubsystem, LocalHttpServerPort);
		REQUIRE(ClientSocket != nullptr);
		ON_SCOPE_EXIT
		{
			SocketSubsystem->DestroySocket(ClientSocket);
		};
		const FTCHARToUTF8 RequestUtf8(*RawRequest);
		TArray<uint8> RequestBytes;
		RequestBytes.Append(reinterpret_cast<const uint8*>(RequestUtf8.Get()), RequestUtf8.Length());
		SendRequest(ClientSocket, RawRequest);
		FWireRead Read;
		ReadWhileTicking(ClientSocket, Read, [this]() { HttpServerModule->Tick(TickFrequency); }, []() { return false; });
		CHECK(SaveWireCapture(CaptureName, RequestBytes, Read));
		return Read;
	};

	{
		const FWireRead Read = SendAndReadAll(
			TEXT("GET /connection-options?dirty=1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"),
			TEXT("webtests-connection-options-outgoing-sanitized"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 200 ")));
		CHECK(Wire.Contains(TEXT("\r\nConnection: x-ext\r\n")));
		CHECK(!Wire.Contains(TEXT("Connection: ,")));
		CHECK(!Wire.Contains(TEXT(", ,")));
	}
	{
		FString SixteenEmpty;
		for (int32 Index = 0; Index < UE::HttpServer::FieldSyntax::MaxEmptyListElements; ++Index)
		{
			SixteenEmpty += TEXT(", ");
		}
		const FWireRead Read = SendAndReadAll(
			FString::Printf(TEXT("GET /connection-options HTTP/1.1\r\nHost: localhost\r\nConnection: %sclose\r\n\r\n"), *SixteenEmpty),
			TEXT("webtests-connection-options-empty-16-200"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 200 ")));
	}
	{
		FString SeventeenEmpty;
		for (int32 Index = 0; Index < UE::HttpServer::FieldSyntax::MaxEmptyListElements + 1; ++Index)
		{
			SeventeenEmpty += TEXT(", ");
		}
		const FWireRead Read = SendAndReadAll(
			FString::Printf(TEXT("GET /connection-options HTTP/1.1\r\nHost: localhost\r\nConnection: %sclose\r\n\r\n"), *SeventeenEmpty),
			TEXT("webtests-connection-options-empty-17-400"));
		REQUIRE(Read.bClosed);
		const FString Wire = BodyStreamTestHelpers::GetHeaders(Read.Bytes, Read.Bytes.Num());
		CHECK(Wire.StartsWith(TEXT("HTTP/1.1 400 ")));
	}
}

PRAGMA_ENABLE_INTERNAL_WARNINGS

#endif // UE_HTTP_SUPPORT_LOCAL_SERVER
