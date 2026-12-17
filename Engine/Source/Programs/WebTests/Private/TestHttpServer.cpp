// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if UE_HTTP_SUPPORT_LOCAL_SERVER

#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "HttpConstants.h"
#include "HttpConnection.h"
#include "HttpRouter.h"
#include "HttpServerConfig.h"
#include "catch2/generators/catch_generators.hpp"
#include "HttpPath.h"
#include "HttpRouteHandle.h"
#include "IHttpRouter.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "HttpServerModule.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/JsonSerializerMacros.h"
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

	// Wait for the server to close its end of the socket. Returns true on EOF observed via Recv
	// (graceful close: bytes_read == 0 or Recv error). Tick frequency matches the other helpers
	// so the server's connection-destroy ticks run alongside the client read.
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
		TEXT("POST /length HTTP/1.1\r\nContent-Length:\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: \t \r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\r\nContent-Length: 7\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5, 7\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: ,\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5abc\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\u0665\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\u00a0\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: -5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: +5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 2147483648\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 9999999999999999999999999\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length : 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length\t: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length\v: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length\f: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\n Content-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\r\nX-No-Colon\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nX-Foo: a\rContent-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nX-Foo: a\nContent-Length: 5\r\n\r\n"),
		TEXT("GET /length HTTP/1.1\r\nContent-Length:\r\n\r\n"),
		TEXT("GET /length HTTP/1.1\r\nContent-Length: 5\r\n\r\n"),
		TEXT("POST /length HTTP/1.1\r\nContent-Length: , ,\r\n\r\n"),
	};
	for (const TCHAR* RequestText : InvalidRequests)
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const int32 PreviousHandledRequests = HandledRequests;
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText);
		CHECK(Output.Contains(TEXT(" 400\r\n")));
		CHECK(HandledRequests == PreviousHandledRequests);
	}
	struct FValidRequest
	{
		const TCHAR* RequestText;
		int32 BodyBytes;
	};
	const FValidRequest ValidRequests[] = {
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 0\r\n\r\n"), 0},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 5, 5\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 5, ,5,\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 5, 005\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length:\r\nContent-Length: 005\r\n\r\nhello"), 5},
		{TEXT("POST /length HTTP/1.1\r\nContent-Length: 5\r\nContent-Length: 5\r\n\r\nhello"), 5},
		{TEXT("GET /length HTTP/1.1\r\nContent-Length: 0\r\n\r\n"), 0},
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
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		CHECK(SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("POST /length HTTP/1.1\r\n\r\n")).StartsWith(TEXT("HTTP/1.1 411")));
	}
	CHECK(SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, TEXT("GET /length HTTP/1.1\r\n\r\n"), TEXT("ok")).StartsWith(TEXT("HTTP/1.1 200")));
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
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		INFO(TCHAR_TO_UTF8(*FString(RequestText).ReplaceCharWithEscapedChar()));
		const FString Output = SendRequestAndReadResponse(HttpServerModule, TickFrequency, LocalHttpServerPort, RequestText);
		CHECK(Output.Contains(TEXT(" 400\r\n")));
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

	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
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

	// Whether the server inlines `Connection: close` into the header block or not is permitted to
	// differ between implementations of "honor the client's close request" - the strict invariant
	// here is the teardown after the terminator. We do however assert the server did NOT advertise
	// keep-alive (which would directly contradict the client's request).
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
	SendRequest(ClientSocket, bHttp10 ? TEXT("GET /framing_headers HTTP/1.0\r\nConnection: close\r\n\r\n") : TEXT("GET /framing_headers HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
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
	SendRequest(ClientSocket, bHttp10 ? TEXT("HEAD /head_stream HTTP/1.0\r\nConnection: keep-alive\r\n\r\n") : TEXT("HEAD /head_stream HTTP/1.1\r\nHost: localhost\r\n\r\n"));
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

	virtual bool Send(const uint8* Data, int32 Count, int32& BytesSent) override
	{
		// Loopback buffers can drain without a client read, so hold writes until the test releases them.
		if (bWritesBlocked)
		{
			BytesSent = 0;
			return true;
		}
		const bool bSent = Socket->Send(Data, Count, BytesSent);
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
		return bSent;
	}

	virtual bool Shutdown(ESocketShutdownMode Mode) override { return Socket->Shutdown(Mode); }
	virtual bool Close() override { return Socket->Close(); }
	virtual bool Bind(const FInternetAddr& Address) override { return Socket->Bind(Address); }
	virtual bool Connect(const FInternetAddr& Address) override { return Socket->Connect(Address); }
	virtual bool Listen(int32 MaxBacklog) override { return Socket->Listen(MaxBacklog); }
	virtual bool WaitForPendingConnection(bool& bHasPendingConnection, const FTimespan& WaitTime) override { return Socket->WaitForPendingConnection(bHasPendingConnection, WaitTime); }
	virtual bool HasPendingData(uint32& PendingDataSize) override { return Socket->HasPendingData(PendingDataSize); }
	virtual FSocket* Accept(const FString& Description) override { return Socket->Accept(Description); }
	virtual FSocket* Accept(FInternetAddr& Address, const FString& Description) override { return Socket->Accept(Address, Description); }
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& BytesRead, ESocketReceiveFlags::Type Flags = ESocketReceiveFlags::None) override { return Socket->Recv(Data, BufferSize, BytesRead, Flags); }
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

	FUniqueSocket ClientSocket;
	FHttpConnectionTestSocket* ServerSocket = nullptr;
	TSharedPtr<FHttpConnectionSendFailure> LastSendFailure;
	TSharedPtr<FHttpRouter> Router;
	TSharedPtr<FHttpConnection> Connection;
};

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
	REQUIRE(Output.StartsWith(TEXT("HTTP/1.1 103")));
	const int32 FirstHeaderEnd = Output.Find(TEXT("\r\n\r\n"));
	REQUIRE(FirstHeaderEnd != INDEX_NONE);
	const FString FinalResponse = Output.Mid(FirstHeaderEnd + 4);
	REQUIRE(FinalResponse.StartsWith(TEXT("HTTP/1.1 200")));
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
	const FString Version = GENERATE(FString(TEXT("HTTP/1.0")), FString(TEXT("Unknown")));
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
	SendRequest(ClientSocket, FString::Printf(TEXT("GET /http10_informational %s\r\nConnection: keep-alive\r\n\r\n"), *Version));
	TickUntil(HttpServerModule, TickFrequency, 600, [&]() { return static_cast<bool>(Callback); });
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
	SendRequest(ClientSocket, FString::Printf(TEXT("GET /http10_informational %s\r\nConnection: keep-alive\r\n\r\n"), *Version));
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
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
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
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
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
		return Connection->GetState() == EHttpConnectionState::Destroyed && Output.EndsWith(TEXT("end"));
	});
	ReadResponse(Output);
	INFO(TCHAR_TO_UTF8(*Output.Left(256)));
	CHECK(Connection->GetState() == EHttpConnectionState::Destroyed);
	CHECK(Output.StartsWith(TEXT("HTTP/1.0 200")));
	CHECK(Output.Contains(TEXT("connection: close")));
	CHECK(Output.EndsWith(TEXT("\r\n\r\nopenmidend"), ESearchCase::CaseSensitive));
	CHECK(CountOccurrences(Output, TEXT("HTTP/1.0 ")) == 1);
}

PRAGMA_ENABLE_INTERNAL_WARNINGS

#endif // UE_HTTP_SUPPORT_LOCAL_SERVER
