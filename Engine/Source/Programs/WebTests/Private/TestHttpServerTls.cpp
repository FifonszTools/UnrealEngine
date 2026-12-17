// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if UE_HTTP_SUPPORT_LOCAL_SERVER

#include "CoreMinimal.h"
#include "Algo/AllOf.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HttpConnection.h"
#include "HttpPath.h"
#include "HttpRouteHandle.h"
#include "HttpServerConfig.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "IPAddress.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "SslServer.h"
#include "SslServerChannel.h"
#include "TestHarness.h"
#include "WebTestFixtures.h"
#include "catch2/generators/catch_generators.hpp"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <winsock2.h>
#include "Windows/HideWindowsPlatformTypes.h"
#else
#include <cerrno>
#endif

/**
 *  HTTP Local Server TLS Tests
 *  -----------------------------------------------------------------------
 *
 *  Tests how the HTTP server drives a TLS session: handshake before the first request, response bytes that the
 *  session holds back until the socket takes them, and the close_notify at the end of a connection.
 *
 *  The session is a stand-in that needs no TLS library, so these tests run on every platform. TLS itself is covered by
 *  the [SSL] tests, which connect real clients to a server using the same code.
 *
 *  -----------------------------------------------------------------------
 */

extern TAutoConsoleVariable<bool> CVarHttpServerDefaultReuseAddressAndPortEnabled;

namespace HttpServerTlsTestHelpers
{
	/** What a client sends first, standing in for the TLS handshake. */
	constexpr uint8 ClientHello = 'C';
	/** What the server answers to ClientHello. */
	constexpr uint8 ServerHello = 'S';
	/** Every byte after the handshake is combined with this, standing in for encryption. */
	constexpr uint8 CipherKey = 0x5A;
	// The UTF-8 fixtures cannot contain the plaintext byte 0xFF.
	constexpr uint8 CloseNotify = 0xFF ^ CipherKey;
	/** The most one write takes, as a TLS record holds no more. */
	constexpr int32 MaxRecordSize = 16 * 1024;

	/** Records every stand-in session read or wrote, for telling how many the server moves in one tick. */
	static int32 NumRecordsRead = 0;
	static int32 NumRecordsWritten = 0;

	class FStandInTlsChannel final : public ISslServerChannel
	{
	public:
		explicit FStandInTlsChannel(int32 InCloseNotifySize) : CloseNotifySize(InCloseNotifySize)
		{
		}

		virtual void ReceiveCiphertext(TConstArrayView<uint8> Ciphertext) override
		{
			Inbound.Append(Ciphertext);
		}

		virtual int32 GetBufferedInboundSize() const override
		{
			return Inbound.Num();
		}

		virtual TConstArrayView<uint8> GetOutboundCiphertext() const override
		{
			return MakeArrayView(Outbound).Slice(OutboundOffset, Outbound.Num() - OutboundOffset);
		}

		virtual void ConsumeOutboundCiphertext(int32 Count) override
		{
			OutboundOffset += Count;
			if (OutboundOffset == Outbound.Num())
			{
				Outbound.Reset();
				OutboundOffset = 0;
			}
		}

		virtual ESslChannelResult Handshake() override
		{
			if (bFailed)
			{
				return ESslChannelResult::Error;
			}
			if (bHandshakeComplete)
			{
				return ESslChannelResult::Ok;
			}
			if (Inbound.IsEmpty())
			{
				return ESslChannelResult::WouldBlock;
			}
			if (Inbound[0] != ClientHello)
			{
				bFailed = true;
				ErrorString = TEXT("the client did not start with the stand-in handshake");
				return ESslChannelResult::Error;
			}
			Inbound.RemoveAt(0, 1, EAllowShrinking::No);
			Outbound.Add(ServerHello);
			bHandshakeComplete = true;
			return ESslChannelResult::Ok;
		}

		virtual bool IsHandshakeComplete() const override
		{
			return bHandshakeComplete;
		}

		virtual ESslChannelResult Poll() override
		{
			const ESslChannelResult HandshakeResult = Handshake();
			if (HandshakeResult != ESslChannelResult::Ok)
			{
				return HandshakeResult;
			}
			if (Inbound.IsEmpty())
			{
				return ESslChannelResult::WouldBlock;
			}
			return Inbound[0] == CloseNotify ? ESslChannelResult::Closed : ESslChannelResult::Ok;
		}

		virtual ESslChannelResult ReadPlaintext(TArrayView<uint8> Buffer, int32& OutBytesRead) override
		{
			OutBytesRead = 0;
			const ESslChannelResult PollResult = Poll();
			if (PollResult != ESslChannelResult::Ok)
			{
				return PollResult;
			}
			while (OutBytesRead < Buffer.Num() && OutBytesRead < MaxRecordSize && OutBytesRead < Inbound.Num() && Inbound[OutBytesRead] != CloseNotify)
			{
				Buffer[OutBytesRead] = Inbound[OutBytesRead] ^ CipherKey;
				++OutBytesRead;
			}
			Inbound.RemoveAt(0, OutBytesRead, EAllowShrinking::No);
			++NumRecordsRead;
			return ESslChannelResult::Ok;
		}

		virtual ESslChannelResult WritePlaintext(TConstArrayView<uint8> Plaintext, int32& OutBytesWritten) override
		{
			OutBytesWritten = 0;
			const ESslChannelResult HandshakeResult = Handshake();
			if (HandshakeResult != ESslChannelResult::Ok)
			{
				return HandshakeResult;
			}
			OutBytesWritten = FMath::Min(Plaintext.Num(), MaxRecordSize);
			Outbound.Reserve(Outbound.Num() + OutBytesWritten);
			for (const uint8 Byte : Plaintext.Left(OutBytesWritten))
			{
				Outbound.Add(Byte ^ CipherKey);
			}
			++NumRecordsWritten;
			return ESslChannelResult::Ok;
		}

		virtual void Shutdown() override
		{
			if (bHandshakeComplete && !bFailed && !bShutdownSent)
			{
				bShutdownSent = true;
				Outbound.AddUninitialized(CloseNotifySize);
				FMemory::Memset(Outbound.GetData() + Outbound.Num() - CloseNotifySize, CloseNotify, CloseNotifySize);
			}
		}

		virtual const FString& GetErrorString() const override
		{
			return ErrorString;
		}

		virtual FString GetProtocolName() const override
		{
			return TEXT("stand-in");
		}

		virtual FString GetCipherName() const override
		{
			return TEXT("stand-in");
		}

		virtual FString GetAlpnProtocol() const override
		{
			return FString();
		}

	private:
		TArray<uint8> Inbound;
		TArray<uint8> Outbound;
		int32 OutboundOffset = 0;
		FString ErrorString;
		bool bHandshakeComplete = false;
		bool bFailed = false;
		bool bShutdownSent = false;
		const int32 CloseNotifySize;
	};

	class FStandInTlsContext final : public ISslServerContext
	{
	public:
		explicit FStandInTlsContext(int32 InCloseNotifySize = 1) : CloseNotifySize(InCloseNotifySize)
		{
		}
		UE_INTERNAL_OVERRIDE
		virtual TUniquePtr<ISslServerChannel> CreateChannel() const override
		{
			return MakeUnique<FStandInTlsChannel>(CloseNotifySize);
		}

		UE_INTERNAL_OVERRIDE
		virtual bool ConfigureNativeServerContext(void* NativeContext, FString& OutError) const override
		{
			OutError = TEXT("the stand-in has no TLS settings");
			return false;
		}

	private:
		const int32 CloseNotifySize;
	};

	/** What a client received from the server, split the way FStandInTlsChannel sends it. */
	struct FReceivedStream
	{
		TArray<uint8> Wire;

		bool StartsWithServerHello() const
		{
			return Wire.Num() > 0 && Wire[0] == ServerHello;
		}

		bool EndsWithCloseNotify() const
		{
			return Wire.Num() > 1 && Wire.Last() == CloseNotify;
		}

		/** Everything between the handshake and the close_notify, decoded. */
		FString DecodeResponse() const
		{
			TArray<uint8> Plaintext;
			int32 ResponseEnd = Wire.Num();
			while (ResponseEnd > 1 && Wire[ResponseEnd - 1] == CloseNotify)
			{
				--ResponseEnd;
			}
			for (int32 Index = 1; Index < ResponseEnd; ++Index)
			{
				Plaintext.Add(Wire[Index] ^ CipherKey);
			}
			const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Plaintext.GetData()), Plaintext.Num());
			return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
		}

		/** The bytes as they crossed the network, for checking that the response did not cross it in the clear. */
		FString WireAsText() const
		{
			FString Text;
			for (const uint8 Byte : Wire)
			{
				Text.AppendChar(static_cast<TCHAR>(Byte));
			}
			return Text;
		}
	};

	static TArray<uint8> EncodeRequest(const TCHAR* Request)
	{
		const FTCHARToUTF8 RequestUtf8(Request);
		TArray<uint8> Wire;
		Wire.Add(ClientHello);
		for (int32 Index = 0; Index < RequestUtf8.Length(); ++Index)
		{
			Wire.Add(static_cast<uint8>(RequestUtf8.Get()[Index]) ^ CipherKey);
		}
		return Wire;
	}

	static TArray<uint8> ToBytes(const TCHAR* Text)
	{
		const FTCHARToUTF8 TextUtf8(Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(TextUtf8.Get()), TextUtf8.Length());
	}

	static int32 CountOccurrences(const FString& Text, const TCHAR* Substring)
	{
		int32 Count = 0;
		for (int32 Index = Text.Find(Substring); Index != INDEX_NONE; Index = Text.Find(Substring, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}

	/** Puts a TLS listener override with unloadable certificate files in front of the configured ones, and restores them. */
	class FScopedUnloadableTlsListenerOverride
	{
	public:
		explicit FScopedUnloadableTlsListenerOverride(uint32 Port)
		{
			GConfig->GetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), ExistingOverrides, GEngineIni);
			TArray<FString> Overrides = ExistingOverrides;
			Overrides.Insert(FString::Printf(TEXT("(Port=%u,TlsCertificateChainFile=\"missing-certificate.pem\",TlsPrivateKeyFile=\"missing-key.pem\")"), Port), 0);
			Apply(Overrides);
		}

		~FScopedUnloadableTlsListenerOverride()
		{
			Apply(ExistingOverrides);
		}

	private:
		static void Apply(const TArray<FString>& Overrides)
		{
			GConfig->SetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), Overrides, GEngineIni);
			FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });
		}

		TArray<FString> ExistingOverrides;
	};

	enum class EReceiveState { Open, CleanEof, Error };

	static EReceiveState ReceiveAvailable(FSocket& Socket, FReceivedStream& Received)
	{
		ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		REQUIRE(SocketSubsystem != nullptr);
		uint8 Buffer[16 * 1024];
		while (true)
		{
			int32 BytesRead = 0;
			// FSocketBSD leaves the native error untouched at stream EOF.
#if PLATFORM_WINDOWS
			::WSASetLastError(0);
#else
			errno = 0;
#endif
			if (!Socket.Recv(Buffer, sizeof(Buffer), BytesRead))
			{
				const ESocketErrors Error = SocketSubsystem->GetLastErrorCode();
				if (Error == SE_EINTR || Error == SE_EWOULDBLOCK || Error == SE_TRY_AGAIN)
				{
					return EReceiveState::Open;
				}
				if (Error == SE_NO_ERROR)
				{
					return EReceiveState::CleanEof;
				}
				UNSCOPED_INFO("Terminal receive error " << static_cast<int32>(Error));
				return EReceiveState::Error;
			}
			if (BytesRead <= 0)
			{
				return EReceiveState::Open;
			}
			Received.Wire.Append(Buffer, BytesRead);
		}
	}
}

class FLocalHttpsServerFixture
{
public:
	FLocalHttpsServerFixture()
	{
		bExistingReuseAddressAndPort = CVarHttpServerDefaultReuseAddressAndPortEnabled->GetBool();
		CVarHttpServerDefaultReuseAddressAndPortEnabled->Set(true);
		HttpServerTlsTestHelpers::NumRecordsRead = 0;
		HttpServerTlsTestHelpers::NumRecordsWritten = 0;
		HttpServerModule = new FHttpServerModule();
		HttpServerModule->StartupModule();
	}

	~FLocalHttpsServerFixture()
	{
		if (HttpRouter.IsValid())
		{
			HttpRouter->UnbindRoute(HttpRouteHandle);
			HttpRouter.Reset();
		}
		HttpServerModule->ShutdownModule();
		delete HttpServerModule;
		CVarHttpServerDefaultReuseAddressAndPortEnabled->Set(bExistingReuseAddressAndPort);
	}

	void StartTlsServerWithHandler(const FHttpPath& HttpPath, const FHttpRequestHandler& RequestHandler)
	{
		HttpServerModule->SetListenerTlsContext(LocalHttpsServerPort, MakeShared<HttpServerTlsTestHelpers::FStandInTlsContext>());
		StartPlainServerWithHandler(HttpPath, RequestHandler);
	}

	void StartPlainServerWithHandler(const FHttpPath& HttpPath, const FHttpRequestHandler& RequestHandler)
	{
		HttpRouter = HttpServerModule->StartListener(LocalHttpsServerPort);
		REQUIRE(HttpRouter.IsValid());
		HttpRouteHandle = HttpRouter->BindRoute(HttpPath, EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST, RequestHandler);
	}

	FUniqueSocket ConnectClient()
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		REQUIRE(SocketSubsystem != nullptr);
		FUniqueSocket ClientSocket = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("HttpsTestClient"));
		REQUIRE(ClientSocket.IsValid());
		TSharedRef<FInternetAddr> Address = SocketSubsystem->CreateInternetAddr();
		Address->SetIp(0x7F000001);
		Address->SetPort(LocalHttpsServerPort);
		REQUIRE(ClientSocket->Connect(*Address));
		ClientSocket->SetNonBlocking(true);
		return ClientSocket;
	}

	void Send(FSocket& Socket, TConstArrayView<uint8> Bytes)
	{
		int32 BytesSent = 0;
		REQUIRE(Socket.Send(Bytes.GetData(), Bytes.Num(), BytesSent));
		REQUIRE(BytesSent == Bytes.Num());
	}

	/** Sends everything, ticking the server whenever the socket is full. */
	void SendWhileTicking(FSocket& Socket, TConstArrayView<uint8> Bytes)
	{
		int32 TotalBytesSent = 0;
		for (int32 TickIndex = 0; TickIndex < 2000 && TotalBytesSent < Bytes.Num(); ++TickIndex)
		{
			int32 BytesSent = 0;
			Socket.Send(Bytes.GetData() + TotalBytesSent, Bytes.Num() - TotalBytesSent, BytesSent);
			TotalBytesSent += FMath::Max(BytesSent, 0);
			TickServerOnce();
		}
		REQUIRE(TotalBytesSent == Bytes.Num());
	}

	void TickServerOnce()
	{
		const int32 NumRecordsReadBefore = HttpServerTlsTestHelpers::NumRecordsRead;
		const int32 NumRecordsWrittenBefore = HttpServerTlsTestHelpers::NumRecordsWritten;
		HttpServerModule->Tick(TickSeconds);
		MaxRecordsReadInOneTick = FMath::Max(MaxRecordsReadInOneTick, HttpServerTlsTestHelpers::NumRecordsRead - NumRecordsReadBefore);
		MaxRecordsWrittenInOneTick = FMath::Max(MaxRecordsWrittenInOneTick, HttpServerTlsTestHelpers::NumRecordsWritten - NumRecordsWrittenBefore);
	}

	void TickServer(int32 NumTicks)
	{
		for (int32 TickIndex = 0; TickIndex < NumTicks; ++TickIndex)
		{
			TickServerOnce();
			FPlatformProcess::Sleep(TickSeconds);
		}
	}

	/**
	 * Ticks until the server has written records and then stopped. Returns false if that does not happen.
	 * That is when the client's socket is full only for a response larger than the socket buffers.
	 */
	bool TickUntilServerStopsWriting()
	{
		int32 NumTicksWithoutWrite = 0;
		for (int32 TickIndex = 0; TickIndex < 2000; ++TickIndex)
		{
			const int32 NumRecordsWrittenBefore = HttpServerTlsTestHelpers::NumRecordsWritten;
			TickServerOnce();
			NumTicksWithoutWrite = HttpServerTlsTestHelpers::NumRecordsWritten == NumRecordsWrittenBefore ? NumTicksWithoutWrite + 1 : 0;
			if (HttpServerTlsTestHelpers::NumRecordsWritten > 0 && NumTicksWithoutWrite >= 20)
			{
				return true;
			}
		}
		return false;
	}

	/** Ticks and receives until clean EOF, unless the test explicitly allows abrupt termination. */
	bool ReceiveUntilServerCloses(FSocket& Socket, HttpServerTlsTestHelpers::FReceivedStream& Received, bool bRequireCleanEof = true)
	{
		using namespace HttpServerTlsTestHelpers;
		constexpr int32 MaxTicks = 2000;
		for (int32 TickIndex = 0; TickIndex < MaxTicks; ++TickIndex)
		{
			TickServerOnce();
			Socket.Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(TickSeconds));
			const EReceiveState State = ReceiveAvailable(Socket, Received);
			if (State != EReceiveState::Open)
			{
				return State == EReceiveState::CleanEof || !bRequireCleanEof;
			}
		}
		UNSCOPED_INFO("The server kept the connection open for " << MaxTicks << " ticks, after sending " << Received.Wire.Num() << " bytes");
		return false;
	}

	static constexpr float TickSeconds = 0.001f;

	/** The most stand-in TLS records the server read, and wrote, during one tick */
	int32 MaxRecordsReadInOneTick = 0;
	int32 MaxRecordsWrittenInOneTick = 0;

	bool bExistingReuseAddressAndPort = false;
	FHttpServerModule* HttpServerModule = nullptr;
	TSharedPtr<IHttpRouter> HttpRouter;
	FHttpRouteHandle HttpRouteHandle;
	uint32 LocalHttpsServerPort = 9443;
};

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server answers a request through its TLS session and ends with close_notify", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 HandlerCalls = 0;
	bool bRequestWasSecure = false;
	FString RoutedAuthority;
	StartTlsServerWithHandler(FHttpPath(TEXT("/secure")), FHttpRequestHandler::CreateLambda([&HandlerCalls, &bRequestWasSecure, &RoutedAuthority](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		++HandlerCalls;
		bRequestWasSecure = Request.bIsSecure;
		const TArray<FString>* Host = Request.Headers.Find(TEXT("Host"));
		REQUIRE(Host != nullptr);
		REQUIRE(Host->Num() == 1);
		RoutedAuthority = (*Host)[0];
		OnComplete(FHttpServerResponse::Create(FString(TEXT("confidential-body")), TEXT("text/plain")));
		return true;
	}));

	const int32 Form = GENERATE(0, 1, 2, 3);
	CAPTURE(Form);
	const TCHAR* Target = Form == 0 ? TEXT("/secure") : Form == 1 ? TEXT("http://localhost/secure") : TEXT("https://localhost/secure");
	const TCHAR* Host = Form == 0 || Form == 2 ? TEXT("localhost") : TEXT("other.example");
	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(*FString::Printf(TEXT("GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n"), Target, Host)));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));
	CHECK(Received.StartsWithServerHello());
	const FString Response = Received.DecodeResponse();
	if (Form == 1)
	{
		CHECK(HandlerCalls == 0);
		CHECK(Response.StartsWith(TEXT("HTTP/1.1 421")));
	}
	else
	{
		CHECK(HandlerCalls == 1);
		CHECK(bRequestWasSecure);
		CHECK(RoutedAuthority == TEXT("localhost"));
		CHECK(Response.StartsWith(TEXT("HTTP/1.1 200")));
		CHECK(Response.EndsWith(TEXT("confidential-body")));
	}
	CHECK(!Received.WireAsText().Contains(TEXT("confidential-body")));
	// RFC 9112 section 9.8: the closure alert is what tells the client the response is complete.
	CHECK(Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server serves several requests on one TLS session", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 NumRequests = 0;
	StartTlsServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\n\r\n")));

	FReceivedStream Received;
	for (int32 TickIndex = 0; TickIndex < 2000 && !Received.DecodeResponse().EndsWith(TEXT("response-1;")); ++TickIndex)
	{
		TickServer(1);
		REQUIRE(ReceiveAvailable(*ClientSocket, Received) == EReceiveState::Open);
	}
	REQUIRE(Received.DecodeResponse().EndsWith(TEXT("response-1;")));

	// The session is already established, so the second request carries no handshake.
	const TArray<uint8> SecondRequest = EncodeRequest(TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
	Send(*ClientSocket, MakeConstArrayView(SecondRequest).RightChop(1));
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	const FString Responses = Received.DecodeResponse();
	CHECK(NumRequests == 2);
	CHECK(Responses.Contains(TEXT("response-1;")));
	CHECK(Responses.EndsWith(TEXT("response-2;")));
	CHECK(Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server answers requests sent together on one TLS session in order", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 NumRequests = 0;
	StartTlsServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	// The second request is inside the session before the first response is written, and no socket activity announces it.
	FUniqueSocket ClientSocket = ConnectClient();
	TArray<uint8> Requests = EncodeRequest(TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	const TArray<uint8> SecondRequest = EncodeRequest(TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
	Requests.Append(MakeConstArrayView(SecondRequest).RightChop(1));
	Send(*ClientSocket, Requests);

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	const FString Responses = Received.DecodeResponse();
	CHECK(NumRequests == 2);
	const int32 FirstResponse = Responses.Find(TEXT("response-1;"));
	REQUIRE(FirstResponse != INDEX_NONE);
	CHECK(FirstResponse < Responses.Find(TEXT("response-2;")));
	CHECK(Responses.EndsWith(TEXT("response-2;")));
	CHECK(Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local http server answers pipelined requests in order and keeps each request's body apart", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	TArray<FString> Bodies;
	StartPlainServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&Bodies](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		const FUTF8ToTCHAR Body(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
		Bodies.Add(FString::ConstructFromPtrSize(Body.Get(), Body.Length()));
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), Bodies.Num()), TEXT("text/plain")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	const FTCHARToUTF8 Requests(
		TEXT("POST /count HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\nabc")
		TEXT("POST /count HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\n\r\nde")
		TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"));
	Send(*ClientSocket, MakeConstArrayView(reinterpret_cast<const uint8*>(Requests.Get()), Requests.Length()));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	const FString Responses = Received.WireAsText();
	REQUIRE(Bodies.Num() == 3);
	CHECK(Bodies[0] == TEXT("abc"));
	CHECK(Bodies[1] == TEXT("de"));
	CHECK(Bodies[2].IsEmpty());
	const int32 FirstResponse = Responses.Find(TEXT("response-1;"));
	const int32 SecondResponse = Responses.Find(TEXT("response-2;"));
	CHECK(FirstResponse != INDEX_NONE);
	CHECK(FirstResponse < SecondResponse);
	CHECK(Responses.EndsWith(TEXT("response-3;")));
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server delivers a whole response and close_notify to a client that reads late", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	// More than the socket buffers hold, so the session is left holding encrypted bytes the socket has not taken.
	constexpr int32 BodySize = 8 * 1024 * 1024;
	StartTlsServerWithHandler(FHttpPath(TEXT("/large")), FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		TArray<uint8> Body;
		Body.Init('b', BodySize);
		OnComplete(FHttpServerResponse::Create(MoveTemp(Body), TEXT("application/octet-stream")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(TEXT("GET /large HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));

	// The client's socket is full now. A server that closed once it had encrypted the response, instead of once the
	// socket had taken it, cuts the response short here.
	REQUIRE(TickUntilServerStopsWriting());

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	const FString Response = Received.DecodeResponse();
	int32 HeaderEnd = Response.Find(TEXT("\r\n\r\n"));
	REQUIRE(HeaderEnd != INDEX_NONE);
	CHECK(Response.Len() - (HeaderEnd + 4) == BodySize);
	CHECK(Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server sends as many TLS records in a tick as the client takes", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	constexpr int32 BodySize = 64 * MaxRecordSize;
	StartTlsServerWithHandler(FHttpPath(TEXT("/records")), FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		TArray<uint8> Body;
		Body.Init('b', BodySize);
		OnComplete(FHttpServerResponse::Create(MoveTemp(Body), TEXT("application/octet-stream")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(TEXT("GET /records HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	CHECK(Received.Wire.Num() > BodySize);
	// One record per send limits a download to the tick rate. The headers and the body are a send each.
	CHECK(MaxRecordsWrittenInOneTick > 2);
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server closes a connection whose TLS handshake fails without answering it", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	bool bHandlerInvoked = false;
	StartTlsServerWithHandler(FHttpPath(TEXT("/secure")), FHttpRequestHandler::CreateLambda([&bHandlerInvoked](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		bHandlerInvoked = true;
		OnComplete(FHttpServerResponse::Create(FString(TEXT("confidential-body")), TEXT("text/plain")));
		return true;
	}));

	// A plaintext request, as from a client that used http:// for an https port.
	FUniqueSocket ClientSocket = ConnectClient();
	const FTCHARToUTF8 PlaintextRequest(TEXT("GET /secure HTTP/1.1\r\nHost: localhost\r\n\r\n"));
	Send(*ClientSocket, MakeConstArrayView(reinterpret_cast<const uint8*>(PlaintextRequest.Get()), PlaintextRequest.Length()));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received, /*bRequireCleanEof=*/false));

	CHECK(!bHandlerInvoked);
	CHECK(Received.Wire.IsEmpty());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server does not start a TLS port whose certificate cannot be loaded", HTTP_TAG)
{
	const HttpServerTlsTestHelpers::FScopedUnloadableTlsListenerOverride ListenerOverride(LocalHttpsServerPort);

	// Serving the port in plaintext instead would expose what its owner meant to protect.
	EXPECT_LOG(LogHttpListener, Error, TEXT("unable to serve port"));
	CHECK(!HttpServerModule->StartListener(LocalHttpsServerPort).IsValid());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server does not start a TLS port when its minimum TLS version is not one it supports", HTTP_TAG)
{
	IConsoleVariable* MinimumVersion = IConsoleManager::Get().FindConsoleVariable(TEXT("HTTPServer.Tls.MinimumVersion"));
	REQUIRE(MinimumVersion != nullptr);
	const FString ExistingMinimumVersion = MinimumVersion->GetString();
	ON_SCOPE_EXIT
	{
		MinimumVersion->Set(*ExistingMinimumVersion);
	};
	const HttpServerTlsTestHelpers::FScopedUnloadableTlsListenerOverride ListenerOverride(LocalHttpsServerPort);

	// Falling back to a default version would hide a mistyped value that was meant to tighten the port.
	MinimumVersion->Set(TEXT("1.0"));
	EXPECT_LOG(LogHttpListener, Error, TEXT("HTTPServer.Tls.MinimumVersion is '1.0'"));
	CHECK(!HttpServerModule->StartListener(LocalHttpsServerPort).IsValid());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server reads as many TLS records in a tick as the client sent", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	constexpr int32 BodySize = 16 * MaxRecordSize;
	int32 ReceivedBodySize = 0;
	StartTlsServerWithHandler(FHttpPath(TEXT("/upload")), FHttpRequestHandler::CreateLambda([&ReceivedBodySize](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		ReceivedBodySize = Request.Body.Num();
		OnComplete(FHttpServerResponse::Create(FString(TEXT("uploaded")), TEXT("text/plain")));
		return true;
	}));

	TArray<uint8> Request = EncodeRequest(*FString::Printf(TEXT("POST /upload HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nContent-Length: %d\r\n\r\n"), BodySize));
	Request.AddUninitialized(BodySize);
	FMemory::Memset(Request.GetData() + Request.Num() - BodySize, 'b' ^ CipherKey, BodySize);

	FUniqueSocket ClientSocket = ConnectClient();
	SendWhileTicking(*ClientSocket, Request);

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	CHECK(ReceivedBodySize == BodySize);
	// One record per tick limits an upload to the tick rate.
	CHECK(MaxRecordsReadInOneTick > 1);
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server keeps TLS on a port whose listener restarts, until the TLS context is cleared", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 NumRequests = 0;
	StartTlsServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	HttpServerModule->StopListener(LocalHttpsServerPort);
	REQUIRE(HttpServerModule->StartListener(LocalHttpsServerPort).IsValid());

	const TCHAR* const RequestText = TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
	{
		// A restart that forgot the context would answer this in plaintext.
		FUniqueSocket PlaintextClient = ConnectClient();
		Send(*PlaintextClient, ToBytes(RequestText));
		FReceivedStream Received;
		REQUIRE(ReceiveUntilServerCloses(*PlaintextClient, Received));
		CHECK(Received.Wire.IsEmpty());
		CHECK(NumRequests == 0);
	}
	{
		FUniqueSocket TlsClient = ConnectClient();
		Send(*TlsClient, EncodeRequest(RequestText));
		FReceivedStream Received;
		REQUIRE(ReceiveUntilServerCloses(*TlsClient, Received));
		CHECK(Received.DecodeResponse().EndsWith(TEXT("response-1;")));
	}

	HttpServerModule->SetListenerTlsContext(LocalHttpsServerPort, nullptr);
	{
		FUniqueSocket PlaintextClient = ConnectClient();
		Send(*PlaintextClient, ToBytes(RequestText));
		FReceivedStream Received;
		REQUIRE(ReceiveUntilServerCloses(*PlaintextClient, Received));
		CHECK(Received.WireAsText().EndsWith(TEXT("response-2;")));
	}
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server ends a response it gives up writing without close_notify", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	constexpr int32 BodySize = 8 * 1024 * 1024;
	StartTlsServerWithHandler(FHttpPath(TEXT("/large")), FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		TArray<uint8> Body;
		Body.Init('b', BodySize);
		OnComplete(FHttpServerResponse::Create(MoveTemp(Body), TEXT("application/octet-stream")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(TEXT("GET /large HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));
	REQUIRE(TickUntilServerStopsWriting());

	// The client reads nothing for longer than any write timeout.
	HttpServerModule->Tick(100000.0f);

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received, /*bRequireCleanEof=*/false));
	CHECK(Received.Wire.Num() > 0);
	CHECK(Received.Wire.Num() < BodySize);
	// RFC 9112 section 9.8: the closure alert would tell the client that the response is complete.
	CHECK(!Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server closes a late-reading client's connection when a handler stops the listener", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	constexpr int32 BodySize = 8 * 1024 * 1024;
	StartTlsServerWithHandler(FHttpPath(TEXT("/large")), FHttpRequestHandler::CreateLambda([this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		if (Request.Verb == EHttpServerRequestVerbs::VERB_POST)
		{
			HttpServerModule->StopListener(LocalHttpsServerPort);
			return true;
		}
		TArray<uint8> Body;
		Body.Init('b', BodySize);
		OnComplete(FHttpServerResponse::Create(MoveTemp(Body), TEXT("application/octet-stream")));
		return true;
	}));

	FUniqueSocket LateClient = ConnectClient();
	Send(*LateClient, EncodeRequest(TEXT("GET /large HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));
	REQUIRE(TickUntilServerStopsWriting());

	FUniqueSocket StoppingClient = ConnectClient();
	Send(*StoppingClient, EncodeRequest(TEXT("POST /large HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n")));

	// This handler requests immediate closure, so deferred response draining must not keep the socket open.
	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*LateClient, Received, /*bRequireCleanEof=*/false));
	CHECK(!Received.EndsWithCloseNotify());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server drains pending closure bytes after deferred listener stop", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	bool bStopBeforeResponse = false;
	bool bImmediateStop = false;
	SECTION("Deferred stop before response completion")
	{
		bStopBeforeResponse = true;
	}
	SECTION("Deferred stop after response completion")
	{
	}
	SECTION("Immediate stop after response completion")
	{
		bImmediateStop = true;
	}

	FScopedCVar<float> CloseTimeout(TEXT("HTTPServer.Tls.CloseTimeoutSeconds"), 5.0f);
	// EngineTests exercises the secure stream with scripted write allowances.
	// Here the real loopback socket observes the response, marker bytes and clean EOF.
	constexpr int32 CloseNotifySize = 8;
	FHttpResultCallback CompleteResponse;
	int32 HandlerCalls = 0;
	HttpServerModule->SetListenerTlsContext(LocalHttpsServerPort, MakeShared<FStandInTlsContext>(CloseNotifySize));
	StartPlainServerWithHandler(FHttpPath(TEXT("/deferred-stop")), FHttpRequestHandler::CreateLambda([&CompleteResponse, &HandlerCalls](const FHttpServerRequest&, const FHttpResultCallback& OnComplete)
	{
		++HandlerCalls;
		CompleteResponse = OnComplete;
		return true;
	}));
	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, EncodeRequest(TEXT("GET /deferred-stop HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));
	for (int32 TickIndex = 0; TickIndex < 2000 && !CompleteResponse; ++TickIndex)
	{
		TickServerOnce();
	}
	REQUIRE(CompleteResponse);
	if (bStopBeforeResponse)
	{
		// Queue a second ordinary request on the established session while the first handler owns the response.
		// The server must close without dispatching the unread request.
		const TArray<uint8> PendingRequest = EncodeRequest(TEXT("GET /deferred-stop HTTP/1.1\r\nHost: localhost\r\n\r\n"));
		Send(*ClientSocket, MakeConstArrayView(PendingRequest).RightChop(1));
		HttpServerModule->StopAllListeners();
	}
	CompleteResponse(FHttpServerResponse::Create(FString(TEXT("complete-response")), TEXT("text/plain")));
	FReceivedStream Received;
	EReceiveState State = EReceiveState::Open;
	for (int32 TickIndex = 0; TickIndex < 2000 && State == EReceiveState::Open && !Received.DecodeResponse().EndsWith(TEXT("\r\n\r\ncomplete-response"), ESearchCase::CaseSensitive); ++TickIndex)
	{
		TickServerOnce();
		ClientSocket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(TickSeconds));
		State = ReceiveAvailable(*ClientSocket, Received);
	}
	REQUIRE(State != EReceiveState::Error);
	REQUIRE(Received.DecodeResponse().EndsWith(TEXT("\r\n\r\ncomplete-response"), ESearchCase::CaseSensitive));

	if (bImmediateStop)
	{
		HttpServerModule->StopListener(LocalHttpsServerPort);
		CHECK(!HttpServerModule->HasPendingListeners());
	}
	else
	{
		HttpServerModule->StopAllListeners();
		REQUIRE(ClientSocket->Shutdown(ESocketShutdownMode::Write));
	}
	CHECK(!HttpServerModule->IsListening(LocalHttpsServerPort, HttpRouter));

	REQUIRE((State == EReceiveState::CleanEof || ReceiveUntilServerCloses(*ClientSocket, Received)));
	const int32 ResponseEnd = Received.Wire.IndexOfByKey(CloseNotify);
	const int32 ReceivedCloseBytes = ResponseEnd == INDEX_NONE ? 0 : Received.Wire.Num() - ResponseEnd;
	if (ReceivedCloseBytes > 0)
	{
		CHECK(Algo::AllOf(MakeArrayView(Received.Wire).Slice(ResponseEnd, ReceivedCloseBytes),
			[](uint8 Byte) { return Byte == CloseNotify; }));
	}
	if (bImmediateStop)
	{
		CHECK(ReceivedCloseBytes <= CloseNotifySize);
	}
	else
	{
		CHECK(ReceivedCloseBytes == CloseNotifySize);
	}
	CHECK(Received.StartsWithServerHello());
	CHECK(Received.DecodeResponse().EndsWith(TEXT("\r\n\r\ncomplete-response"), ESearchCase::CaseSensitive));
	CHECK(HandlerCalls == 1);
	TickServerOnce();
	CHECK(!HttpServerModule->HasPendingListeners());
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local http server refuses request bodies it cannot delimit instead of reading them as the next request", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 NumRequests = 0;
	StartPlainServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	// Each hides a second request where a server that ignores Transfer-Encoding would find it.
	struct FSmugglingRequest
	{
		const TCHAR* Text;
		const TCHAR* ExpectedStatusLineStart;
	};
	const FSmugglingRequest SmugglingRequests[] =
	{
		{ TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n2c\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.1 400") },
		{ TEXT("POST /count HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n2c\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n\r\n0\r\n\r\n"), TEXT("HTTP/1.1 400") },
		{ TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\n\r\n0\r\n\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400") },
		{ TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked, gzip\r\n\r\n0\r\n\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 400") },
		{ TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 501") },
		{ TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\nGET /count HTTP/1.1\r\nHost: localhost\r\n\r\n"), TEXT("HTTP/1.1 501") },
	};
	for (const FSmugglingRequest& SmugglingRequest : SmugglingRequests)
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
		INFO(TCHAR_TO_UTF8(*FString(SmugglingRequest.Text).ReplaceCharWithEscapedChar()));

		FUniqueSocket ClientSocket = ConnectClient();
		Send(*ClientSocket, ToBytes(SmugglingRequest.Text));
		FReceivedStream Received;
		REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

		const FString Responses = Received.WireAsText();
		CHECK(Responses.StartsWith(SmugglingRequest.ExpectedStatusLineStart));
		CHECK(CountOccurrences(Responses, TEXT("HTTP/1.1 ")) == 1);
		CHECK(NumRequests == 0);
	}
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local http server reads a pipelined request after an empty chunked body, also when they arrive apart", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	int32 NumRequests = 0;
	StartPlainServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, ToBytes(TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n")));
	TickServer(20);
	// The request is not complete before the end of its body arrived.
	CHECK(NumRequests == 0);

	// The second request's header is cut in two as well.
	Send(*ClientSocket, ToBytes(TEXT("0\r\n\r\nGET /count HTTP/1.1\r\nHost: loc")));
	TickServer(20);
	CHECK(NumRequests == 1);
	Send(*ClientSocket, ToBytes(TEXT("alhost\r\nConnection: close\r\n\r\n")));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	const FString Responses = Received.WireAsText();
	CHECK(NumRequests == 2);
	CHECK(Responses.Contains(TEXT("response-1;")));
	CHECK(Responses.EndsWith(TEXT("response-2;")));
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local http server answers 400 to bytes after a request when HTTPServer.PipeliningEnabled is off", HTTP_TAG)
{
	using namespace HttpServerTlsTestHelpers;

	IConsoleVariable* PipeliningEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("HTTPServer.PipeliningEnabled"));
	REQUIRE(PipeliningEnabled != nullptr);
	const bool bExistingPipeliningEnabled = PipeliningEnabled->GetBool();
	ON_SCOPE_EXIT
	{
		PipeliningEnabled->Set(bExistingPipeliningEnabled);
	};
	PipeliningEnabled->Set(false);

	int32 NumRequests = 0;
	StartPlainServerWithHandler(FHttpPath(TEXT("/count")), FHttpRequestHandler::CreateLambda([&NumRequests](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
	{
		OnComplete(FHttpServerResponse::Create(FString::Printf(TEXT("response-%d;"), ++NumRequests), TEXT("text/plain")));
		return true;
	}));

	LOG_SCOPE_VERBOSITY_OVERRIDE(LogHttpConnection, ELogVerbosity::Fatal);
	FUniqueSocket ClientSocket = ConnectClient();
	Send(*ClientSocket, ToBytes(
		TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\n\r\n")
		TEXT("GET /count HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n")));

	FReceivedStream Received;
	REQUIRE(ReceiveUntilServerCloses(*ClientSocket, Received));

	CHECK(Received.WireAsText().StartsWith(TEXT("HTTP/1.1 400")));
	CHECK(NumRequests == 0);
}

TEST_CASE_METHOD(FLocalHttpsServerFixture, "Local https server does not start a port whose TLS files are configured as empty", HTTP_TAG)
{
	TArray<FString> ExistingOverrides;
	GConfig->GetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), ExistingOverrides, GEngineIni);
	ON_SCOPE_EXIT
	{
		GConfig->SetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), ExistingOverrides, GEngineIni);
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });
	};
	TArray<FString> Overrides = ExistingOverrides;
	Overrides.Insert(FString::Printf(TEXT("(Port=%u,TlsCertificateChainFile=\"\",TlsPrivateKeyFile=\"\")"), LocalHttpsServerPort), 0);
	GConfig->SetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), Overrides, GEngineIni);
	FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });

	// The entry asks for TLS, so a plaintext port is not what its owner meant.
	EXPECT_LOG(LogHttpListener, Error, TEXT("unable to serve port"));
	CHECK(!HttpServerModule->StartListener(LocalHttpsServerPort).IsValid());
}

TEST_CASE("Http server listener configuration keeps parentheses in TLS file paths", HTTP_TAG)
{
	constexpr uint32 Port = 9444;
	TArray<FString> ExistingOverrides;
	GConfig->GetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), ExistingOverrides, GEngineIni);
	ON_SCOPE_EXIT
	{
		GConfig->SetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), ExistingOverrides, GEngineIni);
		FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });
	};
	TArray<FString> Overrides = ExistingOverrides;
	Overrides.Insert(FString::Printf(TEXT("(Port=%u,TlsCertificateChainFile=\"C:/Program Files (x86)/chain.pem\",TlsPrivateKeyFile=\"C:/Program Files (x86)/key.pem\")"), Port), 0);
	GConfig->SetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), Overrides, GEngineIni);
	FHttpServerConfig::OnConfigSectionsChanged(GEngineIni, { TEXT("HTTPServer.Listeners") });

	const FHttpServerListenerConfig Config = FHttpServerConfig::GetListenerConfig(Port);
	CHECK(Config.bTlsConfigured);
	CHECK(Config.TlsCertificateChainFile == TEXT("C:/Program Files (x86)/chain.pem"));
	CHECK(Config.TlsPrivateKeyFile == TEXT("C:/Program Files (x86)/key.pem"));
}

#endif // UE_HTTP_SUPPORT_LOCAL_SERVER
