// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WEBTESTS_WITH_WEBSOCKETSERVER

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "IPAddress.h"
#include "IWebSocketServer.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "SslServer.h"
#include "SslServerChannel.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "TestHarness.h"
#include "WebSocketServerModule.h"
#include "WebSocketsLog.h"
#include "WebTestFixtures.h"
#include "WebTestsSslBootstrap.h"

/**
 *  WebSocket Server Tests
 *  -----------------------------------------------------------------------
 *
 *  Tests of the WebSocket server which need no test server: the server under test runs in this process.
 *  The cases which connect to a WebSocket server over TLS are in TestSsl.cpp and need the web tests server.
 *
 *  -----------------------------------------------------------------------
 */

namespace UE::WebTests::LocalWebSocketServer
{
	/**
	 * A failed start makes libwebsockets report errors of its own. Where the WebSockets client module also runs on
	 * libwebsockets and has installed its log function, they arrive as LogWebSockets warnings.
	 */
	static void ExpectLwsStartFailureLogs(FExpectedLogs& ExpectedLogs)
	{
		ExpectedLogs.ExpectLog(LogWebSockets, ELogVerbosity::Warning, TEXT("Lws(Warning): "), FExpectedLogs::AnyNumber);
		ExpectedLogs.ExpectLog(LogWebSockets, ELogVerbosity::Warning, TEXT("Lws(Error): "), FExpectedLogs::AnyNumber);
	}

	/** How often a client waits for bytes of the server before it gives up. */
	constexpr int32 MaxReceives = 100;

	/** Receives what arrives within a short while. Returns false once the peer has closed the connection. */
	static bool ReceiveAvailable(FSocket& Socket, TArray<uint8>& Received)
	{
		if (!Socket.Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(100)))
		{
			return true;
		}
		uint8 Buffer[1024];
		int32 BytesRead = 0;
		if (!Socket.Recv(Buffer, sizeof(Buffer), BytesRead) || BytesRead <= 0)
		{
			return false;
		}
		Received.Append(Buffer, BytesRead);
		return true;
	}

	/** Index after the blank line which ends the HTTP response head, or INDEX_NONE while it has not arrived whole. */
	static int32 FindEndOfResponseHead(TConstArrayView<uint8> Received)
	{
		for (int32 Index = 0; Index + 4 <= Received.Num(); ++Index)
		{
			if (Received[Index] == '\r' && Received[Index + 1] == '\n' && Received[Index + 2] == '\r' && Received[Index + 3] == '\n')
			{
				return Index + 4;
			}
		}
		return INDEX_NONE;
	}

	/** Connects to a WebSocket server of this process and upgrades the connection, as a client which is no WebSocket library. */
	static FUniqueSocket ConnectWebSocketClient(uint32 Port)
	{
		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		REQUIRE(SocketSubsystem != nullptr);
		FUniqueSocket ClientSocket = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("WebSocketServerTestClient"));
		REQUIRE(ClientSocket.IsValid());
		TSharedRef<FInternetAddr> Address = SocketSubsystem->CreateInternetAddr();
		Address->SetIp(0x7F000001);
		Address->SetPort(Port);
		REQUIRE(ClientSocket->Connect(*Address));

		const FTCHARToUTF8 UpgradeRequest(*FString::Printf(TEXT("GET / HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n"), Port));
		int32 BytesSent = 0;
		REQUIRE(ClientSocket->Send(reinterpret_cast<const uint8*>(UpgradeRequest.Get()), UpgradeRequest.Length(), BytesSent));
		REQUIRE(BytesSent == UpgradeRequest.Length());

		TArray<uint8> Received;
		for (int32 ReceiveIndex = 0; ReceiveIndex < MaxReceives && FindEndOfResponseHead(Received) == INDEX_NONE; ++ReceiveIndex)
		{
			REQUIRE(ReceiveAvailable(*ClientSocket, Received));
		}
		// The server sends nothing by itself, so the response head is all there is
		REQUIRE(FindEndOfResponseHead(Received) == Received.Num());
		const FString ResponseHead = FString::ConstructFromPtrSize(reinterpret_cast<const UTF8CHAR*>(Received.GetData()), Received.Num());
		REQUIRE(ResponseHead.StartsWith(TEXT("HTTP/1.1 101")));
		return ClientSocket;
	}

	enum class ETextFrame : uint8
	{
		/** The first frame of a message which other frames continue. Sent alone, the message never ends. */
		Unfinished = 0x01,
		/** A whole message */
		Whole = 0x81
	};

	/** Sends a text frame with a 16 bit length and a masking key of zeros, which leaves the payload as it is. */
	static void SendTextFrame(FSocket& Socket, ETextFrame TextFrame, int32 PayloadBytes)
	{
		REQUIRE(PayloadBytes >= 126);
		REQUIRE(PayloadBytes <= MAX_uint16);
		TArray<uint8> Frame;
		Frame.Append({ static_cast<uint8>(TextFrame), 0x80 | 126, static_cast<uint8>(PayloadBytes >> 8), static_cast<uint8>(PayloadBytes & 0xFF), 0, 0, 0, 0 });
		Frame.AddUninitialized(PayloadBytes);
		FMemory::Memset(Frame.GetData() + Frame.Num() - PayloadBytes, 'a', PayloadBytes);
		int32 BytesSent = 0;
		REQUIRE(Socket.Send(Frame.GetData(), Frame.Num(), BytesSent));
		REQUIRE(BytesSent == Frame.Num());
	}

	/** Expects the server to send a close frame with the status and then close the connection. */
	static void ExpectClosedByServer(FSocket& Socket, int32 ExpectedStatus)
	{
		TArray<uint8> Received;
		bool bClosedByServer = false;
		for (int32 ReceiveIndex = 0; ReceiveIndex < MaxReceives && !bClosedByServer; ++ReceiveIndex)
		{
			bClosedByServer = !ReceiveAvailable(Socket, Received);
		}
		CHECK(bClosedByServer);
		REQUIRE(Received.Num() >= 4);
		CHECK(Received[0] == 0x88);
		CHECK(((Received[2] << 8) | Received[3]) == ExpectedStatus);
	}

	/** Sets a console variable of the WebSocket server for the scope. */
	class FScopedServerLimit
	{
	public:
		FScopedServerLimit(const TCHAR* Name, int32 Value)
			: Variable(IConsoleManager::Get().FindConsoleVariable(Name))
		{
			REQUIRE(Variable != nullptr);
			OldValue = Variable->GetInt();
			Variable->Set(Value);
		}

		~FScopedServerLimit()
		{
			Variable->Set(OldValue);
		}

	private:
		IConsoleVariable* Variable = nullptr;
		int32 OldValue = 0;
	};

	/** TLS settings which can never be applied, as a context whose certificate the TLS library refuses would be. */
	class FUnusableTlsContext final : public ISslServerContext
	{
	public:
		UE_INTERNAL_OVERRIDE
		virtual TUniquePtr<ISslServerChannel> CreateChannel() const override
		{
			return nullptr;
		}

		UE_INTERNAL_OVERRIDE
		virtual bool ConfigureNativeServerContext(void* NativeContext, FString& OutError) const override
		{
			OutError = TEXT("unusable on purpose");
			return false;
		}
	};
}

TEST_CASE("Local websocket server does not start a TLS port whose TLS settings cannot be applied", "[WebSockets]")
{
	constexpr uint32 Port = 9445;

	FExpectedLogs ExpectedLogs;
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Error, TEXT("Failed to set up TLS on port 9445: unusable on purpose"), FExpectedLogs::AtLeastOnce);
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Error, TEXT("Failed to create lws context on port 9445"), FExpectedLogs::AtLeastOnce);
	UE::WebTests::LocalWebSocketServer::ExpectLwsStartFailureLogs(ExpectedLogs);

	FWebSocketServerModule& Module = FWebSocketServerModule::Get();
	Module.SetServerTlsContext(Port, MakeShared<UE::WebTests::LocalWebSocketServer::FUnusableTlsContext>());
	ON_SCOPE_EXIT
	{
		Module.SetServerTlsContext(Port, nullptr);
	};

	const TSharedPtr<IWebSocketServer> Server = Module.GetWebSocketServer(Port);
	REQUIRE(Server.IsValid());
	CHECK_FALSE(Server->StartListening());
	CHECK_FALSE(Server->IsListening());

	// The port must not be left open as a plain one either.
	FString ProbeError;
	CHECK_FALSE(UE::WebTests::Ssl::IsTcpPortReachable(TEXT("127.0.0.1"), Port, ProbeError));
}

TEST_CASE("Local websocket server takes TLS settings given after it was created, and is a plain port again once they are cleared", "[WebSockets]")
{
	constexpr uint32 Port = 9446;

	FExpectedLogs ExpectedLogs;
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Error, TEXT("Failed to set up TLS on port 9446: unusable on purpose"), FExpectedLogs::AtLeastOnce);
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Error, TEXT("Failed to create lws context on port 9446"), FExpectedLogs::AtLeastOnce);
	UE::WebTests::LocalWebSocketServer::ExpectLwsStartFailureLogs(ExpectedLogs);

	FWebSocketServerModule& Module = FWebSocketServerModule::Get();
	const TSharedPtr<IWebSocketServer> Server = Module.GetWebSocketServer(Port);
	REQUIRE(Server.IsValid());
	ON_SCOPE_EXIT
	{
		Module.SetServerTlsContext(Port, nullptr);
		Server->StopListening();
	};

	// A server the module starts by itself would already be listening here.
	Server->StopListening();

	Module.SetServerTlsContext(Port, MakeShared<UE::WebTests::LocalWebSocketServer::FUnusableTlsContext>());
	CHECK_FALSE(Server->StartListening());
	CHECK_FALSE(Server->IsListening());

	Module.SetServerTlsContext(Port, nullptr);
	CHECK(Server->StartListening());
	CHECK(Server->IsListening());

	FString ProbeError;
	CHECK(UE::WebTests::Ssl::IsTcpPortReachable(TEXT("127.0.0.1"), Port, ProbeError));
}

TEST_CASE("Local websocket server closes a connection whose message is larger than WebSocketServer.MaxMessageSizeBytes", "[WebSockets]")
{
	using namespace UE::WebTests::LocalWebSocketServer;

	constexpr uint32 Port = 9447;
	constexpr int32 MaxMessageBytes = 1024;

	FWebSocketServerModule& Module = FWebSocketServerModule::Get();
	const FScopedServerLimit MaxMessageSize(TEXT("WebSocketServer.MaxMessageSizeBytes"), MaxMessageBytes);

	const TSharedPtr<IWebSocketServer> Server = Module.GetWebSocketServer(Port);
	REQUIRE(Server.IsValid());
	ON_SCOPE_EXIT
	{
		Server->StopListening();
	};
	REQUIRE((Server->IsListening() || Server->StartListening()));

	FExpectedLogs ExpectedLogs;
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Warning, TEXT("whose message is larger than WebSocketServer.MaxMessageSizeBytes (1024)"), FExpectedLogs::AtLeastOnce);

	FUniqueSocket ClientSocket = ConnectWebSocketClient(Port);
	SendTextFrame(*ClientSocket, ETextFrame::Unfinished, 2 * MaxMessageBytes);

	// 1009, message too big
	ExpectClosedByServer(*ClientSocket, 1009);
}

TEST_CASE("Local websocket server closes a connection whose message would make the unfinished messages of the port pass WebSocketServer.MaxBufferedMessageBytes", "[WebSockets]")
{
	using namespace UE::WebTests::LocalWebSocketServer;

	constexpr uint32 Port = 9448;
	constexpr int32 MaxBufferedBytes = 1024;
	// Two of them pass the limit of the port, each alone is far below the limit of a message
	constexpr int32 UnfinishedMessageBytes = 700;

	FWebSocketServerModule& Module = FWebSocketServerModule::Get();
	const FScopedServerLimit MaxBuffered(TEXT("WebSocketServer.MaxBufferedMessageBytes"), MaxBufferedBytes);

	const TSharedPtr<IWebSocketServer> Server = Module.GetWebSocketServer(Port);
	REQUIRE(Server.IsValid());
	ON_SCOPE_EXIT
	{
		Server->StopListening();
	};
	REQUIRE((Server->IsListening() || Server->StartListening()));

	FExpectedLogs ExpectedLogs;
	ExpectedLogs.ExpectLog(LogWebSocketServer, ELogVerbosity::Warning, TEXT("pass WebSocketServer.MaxBufferedMessageBytes (1024)"), FExpectedLogs::AtLeastOnce);

	FUniqueSocket FirstClient = ConnectWebSocketClient(Port);
	SendTextFrame(*FirstClient, ETextFrame::Unfinished, UnfinishedMessageBytes);

	// Gives the server the time to take the first message in, and shows it keeps that connection
	TArray<uint8> ReceivedByFirstClient;
	for (int32 ReceiveIndex = 0; ReceiveIndex < 3; ++ReceiveIndex)
	{
		REQUIRE(ReceiveAvailable(*FirstClient, ReceivedByFirstClient));
	}
	REQUIRE(ReceivedByFirstClient.IsEmpty());

	FUniqueSocket SecondClient = ConnectWebSocketClient(Port);
	SendTextFrame(*SecondClient, ETextFrame::Unfinished, UnfinishedMessageBytes);

	// 1008, policy violation
	ExpectClosedByServer(*SecondClient, 1008);

	CHECK(ReceiveAvailable(*FirstClient, ReceivedByFirstClient));
	CHECK(ReceivedByFirstClient.IsEmpty());

	// A whole message is not kept, so the limit of the port does not shut out a client which sends one
	FUniqueSocket WholeMessageClient = ConnectWebSocketClient(Port);
	SendTextFrame(*WholeMessageClient, ETextFrame::Whole, UnfinishedMessageBytes);
	TArray<uint8> ReceivedByWholeMessageClient;
	for (int32 ReceiveIndex = 0; ReceiveIndex < 3; ++ReceiveIndex)
	{
		REQUIRE(ReceiveAvailable(*WholeMessageClient, ReceivedByWholeMessageClient));
	}
	CHECK(ReceivedByWholeMessageClient.IsEmpty());

	// What a closed connection held no longer counts. The server notices that the first client left a moment later,
	// so a client which comes too early is closed like the second one and the next one tries again.
	FirstClient.Reset();
	bool bLaterClientKept = false;
	for (int32 AttemptIndex = 0; AttemptIndex < 20 && !bLaterClientKept; ++AttemptIndex)
	{
		FUniqueSocket LaterClient = ConnectWebSocketClient(Port);
		SendTextFrame(*LaterClient, ETextFrame::Unfinished, UnfinishedMessageBytes);
		TArray<uint8> ReceivedByLaterClient;
		bLaterClientKept = ReceiveAvailable(*LaterClient, ReceivedByLaterClient) && ReceiveAvailable(*LaterClient, ReceivedByLaterClient) && ReceivedByLaterClient.IsEmpty();
	}
	CHECK(bLaterClientKept);
}

#endif // WEBTESTS_WITH_WEBSOCKETSERVER
