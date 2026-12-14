// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LwsWebSocketServer.h"

#if WITH_WEBSOCKETSERVER

#include "HAL/IConsoleManager.h"
#include "HAL/RunnableThread.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "SslServer.h"
#include "WebSocketServerModule.h"

static TAutoConsoleVariable<int32> CVarWebSocketServerMaxMessageSizeBytes(
	TEXT("WebSocketServer.MaxMessageSizeBytes"),
	16 * 1024 * 1024,
	TEXT("The largest message, in bytes, a WebSocket server accepts from a client. A connection which sends a larger one is closed with status 1009."));

static TAutoConsoleVariable<int32> CVarWebSocketServerMaxBufferedMessageBytes(
	TEXT("WebSocketServer.MaxBufferedMessageBytes"),
	64 * 1024 * 1024,
	TEXT("The most bytes a WebSocket server keeps, over all connections of a port, of messages it has not received whole. A connection whose message would pass it is closed with status 1008."));

// ─────────────────────────────────────────────────────────────────────────────
// FLwsWebSocketServer
// ─────────────────────────────────────────────────────────────────────────────

FLwsWebSocketServer::FLwsWebSocketServer(uint32 InPort)
	: Port(InPort)
{
	FMemory::Memzero(LwsProtocol, sizeof(LwsProtocol));
}

FLwsWebSocketServer::~FLwsWebSocketServer()
{
	StopListening();
}

bool FLwsWebSocketServer::StartListening()
{
	if (bListening)
	{
		return true;
	}

	// Register the protocols:
	//   [0] "" - catch-all: accepts clients that send no Sec-WebSocket-Protocol header (e.g. WinHttp)
	//   [1] "websocket" - accepts clients that explicitly request the "websocket" sub-protocol
	//   [2] "xmpp" - XMPP over WebSocket (RFC 7395) clients, lws rejects requested sub-protocols it doesn't know
	//   [3] zeroed - required lws terminator
	static const char ProtocolNameEmpty[]     = "";
	static const char ProtocolNameWebSocket[] = "websocket";
	static const char ProtocolNameXmpp[]      = "xmpp";
	LwsProtocol[0].name                 = ProtocolNameEmpty;
	LwsProtocol[0].callback              = &FLwsWebSocketServer::StaticLwsCallback;
	LwsProtocol[0].per_session_data_size = sizeof(FLwsWebSocketClientConnection*);
	LwsProtocol[0].rx_buffer_size        = 65536;
	LwsProtocol[1].name                 = ProtocolNameWebSocket;
	LwsProtocol[1].callback              = &FLwsWebSocketServer::StaticLwsCallback;
	LwsProtocol[1].per_session_data_size = sizeof(FLwsWebSocketClientConnection*);
	LwsProtocol[1].rx_buffer_size        = 65536;
	LwsProtocol[2].name                 = ProtocolNameXmpp;
	LwsProtocol[2].callback              = &FLwsWebSocketServer::StaticLwsCallback;
	LwsProtocol[2].per_session_data_size = sizeof(FLwsWebSocketClientConnection*);
	LwsProtocol[2].rx_buffer_size        = 65536;
	// LwsProtocol[3] stays zeroed - required terminator

	struct lws_context_creation_info Info;
	FMemory::Memzero(&Info, sizeof(Info));
	Info.port      = static_cast<int>(Port);
	Info.protocols = LwsProtocol;
	Info.user      = this;    // retrieve via lws_context_user()
	Info.options  |= LWS_SERVER_OPTION_PEER_CERT_NOT_REQUIRED
	              |  LWS_SERVER_OPTION_DISABLE_OS_CA_CERTS
	              |  LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT
	              |  LWS_SERVER_OPTION_VALIDATE_UTF8
	              |  LWS_SERVER_OPTION_DISABLE_IPV6;  // Bind IPv4 only (0.0.0.0), not IPv6

	if (TlsContext.IsValid())
	{
		// lws then creates a TLS context for the port, hands it over in LWS_CALLBACK_OPENSSL_LOAD_EXTRA_SERVER_VERIFY_CERTS
		// below, and accepts only TLS on the port.
		Info.options |= LWS_SERVER_OPTION_CREATE_VHOST_SSL_CTX;
	}

	// Silence most lws noise; only show errors/warnings
	lws_set_log_level(LLL_ERR | LLL_WARN, nullptr);

	BufferedReceiveBytes = 0;
	LwsContext = lws_create_context(&Info);
	if (!LwsContext)
	{
		UE_LOGF(LogWebSocketServer, Error, "FLwsWebSocketServer: Failed to create lws context on port %u%s", Port, TlsContext.IsValid() ? " (TLS)" : "");
		return false;
	}

	ExitRequest.Set(0);
	Thread = FRunnableThread::Create(this, TEXT("WebSocketServerThread"), 128 * 1024, TPri_BelowNormal);
	if (!Thread)
	{
		UE_LOGF(LogWebSocketServer, Error, "FLwsWebSocketServer: Failed to create service thread");
		lws_context_destroy(LwsContext);
		LwsContext = nullptr;
		return false;
	}

	bListening = true;
	return true;
}

void FLwsWebSocketServer::StopListening()
{
	if (!bListening)
	{
		return;
	}
	bListening = false;

	if (Thread)
	{
		ExitRequest.Set(1);
		WakeService();
		Thread->Kill(true);
		delete Thread;
		Thread = nullptr;
	}

	if (LwsContext)
	{
		lws_context_destroy(LwsContext);
		LwsContext = nullptr;
	}

	{
		FScopeLock Lock(&ActiveConnectionsLock);
		ActiveConnections.Empty();
	}
	Connections.Empty();
}

uint32 FLwsWebSocketServer::Run()
{
	// ~30Hz polling loop (poll mode — lws_service returns immediately)
	const double TargetFrameTime = 1.0 / 30.0;

	while (!ExitRequest.GetValue())
	{
		double BeginTime = FPlatformTime::Seconds();
		if (LwsContext)
		{
			LwsThread_RequestPendingWrites();
			lws_service(LwsContext, 0);
		}
		double Elapsed = FPlatformTime::Seconds() - BeginTime;
		double SleepTime = TargetFrameTime - Elapsed;
		if (SleepTime > 0.0)
		{
			FPlatformProcess::SleepNoStats(static_cast<float>(SleepTime));
		}
	}
	return 0;
}

void FLwsWebSocketServer::Stop()
{
	ExitRequest.Set(1);
	WakeService();
}

void FLwsWebSocketServer::LwsThread_RequestPendingWrites()
{
	// Connections only flag pending writes since lws_callback_on_writable isn't thread safe in this lws build. Requested
	// here rather than on LWS_CALLBACK_EVENT_WAIT_CANCELLED alone, which lws_cancel_service doesn't trigger everywhere.
	FScopeLock Lock(&ActiveConnectionsLock);
	for (const TPair<lws*, TSharedPtr<FLwsWebSocketClientConnection>>& Pair : ActiveConnections)
	{
		if (Pair.Value.IsValid() && Pair.Value->LwsThreadConsumeWritePending())
		{
			lws_callback_on_writable(Pair.Key);
		}
	}
}

void FLwsWebSocketServer::WakeService()
{
	if (LwsContext)
	{
		lws_cancel_service(LwsContext);
	}
}

// ── Game-thread event enqueuers (called from lws thread) ────────────────────

void FLwsWebSocketServer::LwsThread_OnEstablished(lws* Wsi, const FString& Path)
{
	TSharedPtr<FLwsWebSocketClientConnection> Conn = MakeShared<FLwsWebSocketClientConnection>(Wsi, Path, this);

	// Store pointer in lws per-session data so callback can retrieve it on RECEIVE/WRITEABLE
	FLwsWebSocketClientConnection** SessionData =
		static_cast<FLwsWebSocketClientConnection**>(lws_wsi_user(Wsi));
	if (SessionData)
	{
		*SessionData = Conn.Get();
	}

	// Register in thread-safe map so RECEIVE and CLOSED can look up the shared ptr
	{
		FScopeLock Lock(&ActiveConnectionsLock);
		ActiveConnections.Add(Wsi, Conn);
	}

	ConnectedQueue.Enqueue({ Conn });
}

void FLwsWebSocketServer::LwsThread_OnReceive(lws* Wsi, const FString& Message)
{
	TSharedPtr<FLwsWebSocketClientConnection> Conn;
	{
		FScopeLock Lock(&ActiveConnectionsLock);
		TSharedPtr<FLwsWebSocketClientConnection>* Found = ActiveConnections.Find(Wsi);
		if (Found)
		{
			Conn = *Found;
		}
	}
	if (Conn.IsValid())
	{
		MessageQueue.Enqueue({ Conn, Message });
	}
}

void FLwsWebSocketServer::LwsThread_OnClosed(lws* Wsi)
{
	TSharedPtr<FLwsWebSocketClientConnection> Conn;
	{
		FScopeLock Lock(&ActiveConnectionsLock);
		TSharedPtr<FLwsWebSocketClientConnection>* Found = ActiveConnections.Find(Wsi);
		if (Found)
		{
			Conn = *Found;
			ActiveConnections.Remove(Wsi);
		}
	}
	if (Conn.IsValid())
	{
		DisconnectedQueue.Enqueue({ Conn });
	}
}

// ── Game-thread Tick ─────────────────────────────────────────────────────────

void FLwsWebSocketServer::Tick(float DeltaTime)
{
	// 1. Drain connected events first (so Connections is populated before message events)
	{
		FConnectedEvent Event;
		while (ConnectedQueue.Dequeue(Event))
		{
			Connections.Add(Event.Conn);
			if (ConnectedHandler)
			{
				ConnectedHandler(Event.Conn.ToSharedRef());
			}
		}
	}

	// 2. Drain message events
	{
		FMessageEvent Event;
		while (MessageQueue.Dequeue(Event))
		{
			if (Event.Conn.IsValid() && MessageHandler)
			{
				MessageHandler(Event.Conn.ToSharedRef(), Event.Message);
			}
		}
	}

	// 3. Drain disconnected events
	{
		FDisconnectedEvent Event;
		while (DisconnectedQueue.Dequeue(Event))
		{
			if (Event.Conn.IsValid())
			{
				if (DisconnectedHandler)
				{
					DisconnectedHandler(Event.Conn.ToSharedRef());
				}
				Connections.RemoveSwap(Event.Conn);
			}
		}
	}
}

// ── Static lws callback ──────────────────────────────────────────────────────

int FLwsWebSocketServer::StaticLwsCallback(lws* Wsi, lws_callback_reasons Reason,
                                            void* UserData, void* Data, size_t Length)
{
	// Retrieve server from context user data
	lws_context* Context = lws_get_context(Wsi);
	FLwsWebSocketServer* Self = static_cast<FLwsWebSocketServer*>(lws_context_user(Context));
	if (!Self)
	{
		return 0;
	}

	// Sent once while the lws context is created, on the thread which starts the server. Handled before the session
	// data is read because UserData is the TLS context lws created for the port here, not session data. Failing fails
	// the creation, so a port meant for TLS is never served without it.
	if (Reason == LWS_CALLBACK_OPENSSL_LOAD_EXTRA_SERVER_VERIFY_CERTS)
	{
		if (Self->TlsContext.IsValid())
		{
			FString Error;
			if (!Self->TlsContext->ConfigureNativeServerContext(UserData, Error))
			{
				UE_LOGF(LogWebSocketServer, Error, "FLwsWebSocketServer: Failed to set up TLS on port %u: %ls", Self->Port, *Error);
				return 1;
			}
		}
		return 0;
	}

	// Per-session data holds FLwsWebSocketClientConnection* (after ESTABLISHED)
	FLwsWebSocketClientConnection* Conn = nullptr;
	if (UserData)
	{
		Conn = *static_cast<FLwsWebSocketClientConnection**>(UserData);
	}

	switch (Reason)
	{
	case LWS_CALLBACK_HTTP:
		// Accept HTTP requests so lws doesn't 404 before upgrading to WebSocket
		return 0;

	case LWS_CALLBACK_FILTER_PROTOCOL_CONNECTION:
		// Accept all incoming WebSocket connections regardless of Sec-WebSocket-Protocol
		return 0;

	case LWS_CALLBACK_ESTABLISHED:
	{
		// Read the request URI
		char UriBuf[512];
		FMemory::Memzero(UriBuf, sizeof(UriBuf));
		lws_hdr_copy(Wsi, UriBuf, sizeof(UriBuf) - 1, WSI_TOKEN_GET_URI);
		FString Path = UTF8_TO_TCHAR(UriBuf);

		Self->LwsThread_OnEstablished(Wsi, Path);
		break;
	}

	case LWS_CALLBACK_RECEIVE:
	{
		if (Conn)
		{
			// lws hands a message over in pieces, a frame larger than its read buffer as well as one sent in several frames
			const ELwsMessagePiece PieceKind = lws_is_final_fragment(Wsi) && lws_remaining_packet_payload(Wsi) == 0 ? ELwsMessagePiece::Last : ELwsMessagePiece::NotLast;
			const int32 MaxMessageBytes = FMath::Max(CVarWebSocketServerMaxMessageSizeBytes.GetValueOnAnyThread(), 1);

			// Many connections which each stay under the message limit and never finish their message would otherwise
			// keep as much as they like together, so what the other connections hold counts against this one. Not for
			// the last piece of a message: it frees what the message held, and closing a connection for it would let
			// the connections which fill the limit shut out every client that sends whole messages.
			const int32 BufferedBytesBefore = Conn->LwsThreadGetBufferedReceiveBytes();
			const int64 MaxBufferedBytes = FMath::Max(CVarWebSocketServerMaxBufferedMessageBytes.GetValueOnAnyThread(), 1);
			const int64 BytesLeftForPort = FMath::Max<int64>(MaxBufferedBytes - (Self->BufferedReceiveBytes - BufferedBytesBefore), 0);
			const bool bLimitedByPort = PieceKind == ELwsMessagePiece::NotLast && BytesLeftForPort < MaxMessageBytes;

			FString Message;
			const ELwsReceiveResult ReceiveResult = Conn->LwsThreadAppendReceived(MakeConstArrayView(static_cast<const uint8*>(Data), static_cast<int32>(Length)), PieceKind, bLimitedByPort ? static_cast<int32>(BytesLeftForPort) : MaxMessageBytes, Message);
			Self->BufferedReceiveBytes += Conn->LwsThreadGetBufferedReceiveBytes() - BufferedBytesBefore;
			switch (ReceiveResult)
			{
			case ELwsReceiveResult::Complete:
				Self->LwsThread_OnReceive(Wsi, Message);
				break;

			case ELwsReceiveResult::TooLarge:
				if (bLimitedByPort)
				{
					UE_LOGF(LogWebSocketServer, Warning, "FLwsWebSocketServer: Closing a connection on port %u whose message would make the messages being received pass WebSocketServer.MaxBufferedMessageBytes (%lld)", Self->Port, MaxBufferedBytes);
					lws_close_reason(Wsi, LWS_CLOSE_STATUS_POLICY_VIOLATION, nullptr, 0);
				}
				else
				{
					UE_LOGF(LogWebSocketServer, Warning, "FLwsWebSocketServer: Closing a connection on port %u whose message is larger than WebSocketServer.MaxMessageSizeBytes (%d)", Self->Port, MaxMessageBytes);
					lws_close_reason(Wsi, LWS_CLOSE_STATUS_MESSAGE_TOO_LARGE, nullptr, 0);
				}
				return -1;

			case ELwsReceiveResult::Incomplete:
				break;
			}
		}
		break;
	}

	case LWS_CALLBACK_EVENT_WAIT_CANCELLED:
	{
		// WakeService() was called from another thread (send or close enqueued).
		// Schedule SERVER_WRITEABLE for all live connections so they can flush/close.
		FScopeLock Lock(&Self->ActiveConnectionsLock);
		for (auto& Pair : Self->ActiveConnections)
		{
			lws_callback_on_writable(Pair.Key);
		}
		break;
	}

	case LWS_CALLBACK_SERVER_WRITEABLE:
	{
		if (Conn)
		{
			if (Conn->LwsThreadFlushAndCheckClose())
			{
				return -1; // initiates lws close handshake
			}
		}
		break;
	}

	case LWS_CALLBACK_CLOSED:
	case LWS_CALLBACK_WSI_DESTROY:
	{
		UE_LOGF(LogWebSocketServer, Display, "WS CLOSED/WSI_DESTROY: Reason=%d Conn=%p", (int)Reason, Conn);
		if (Conn)
		{
			Self->BufferedReceiveBytes -= Conn->LwsThreadGetBufferedReceiveBytes();
			Conn->LwsThreadOnClosed();
			Self->LwsThread_OnClosed(Wsi);
			// Clear per-session pointer so we don't double-fire
			if (UserData)
			{
				*static_cast<FLwsWebSocketClientConnection**>(UserData) = nullptr;
			}
		}
		break;
	}

	default:
		break;
	}

	return 0;
}

#endif // WITH_WEBSOCKETSERVER
