// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HttpListener.h"
#include "HttpConnection.h"
#include "HttpConnectionStream.h"
#include "HttpRequestHandler.h"
#include "HttpRouter.h"
#include "HttpServerConfig.h"

#include "HAL/IConsoleManager.h"
#include "Sockets.h"
#include "Stats/Stats.h"
#include "IPAddress.h"
#include "SslServer.h"
#include "SslServerChannel.h"
#include "Templates/UnrealTemplate.h"

DEFINE_LOG_CATEGORY(LogHttpListener)

static TAutoConsoleVariable<FString> CVarHttpServerTlsMinimumVersion(
	TEXT("HTTPServer.Tls.MinimumVersion"),
	TEXT("1.2"),
	TEXT("Oldest TLS version accepted by listeners configured with TlsCertificateChainFile: 1.2 or 1.3. Read when a listener starts.")
);

static TAutoConsoleVariable<bool> CVarHttpServerTlsSessionResumptionEnabled(
	TEXT("HTTPServer.Tls.SessionResumptionEnabled"),
	true,
	TEXT("Whether clients of listeners configured with TlsCertificateChainFile may resume a TLS session instead of performing a full handshake. Read when a listener starts.")
);

static constexpr float DefaultTlsCloseTimeoutSeconds = 5.0f;
static TAutoConsoleVariable<float> CVarHttpServerTlsCloseTimeoutSeconds(
	TEXT("HTTPServer.Tls.CloseTimeoutSeconds"),
	DefaultTlsCloseTimeoutSeconds,
	TEXT("How long a closed TLS connection keeps its socket for the client to take the end of the response and the TLS closure alert.")
);

namespace HttpListenerUtils
{
	/** Applies the HTTPServer.Tls.* console variables. Returns false if one of them holds a value this server does not support. */
	static bool ReadTlsOptions(FSslServerContextOptions& OutOptions, FString& OutError)
	{
		const FString MinimumVersion = CVarHttpServerTlsMinimumVersion.GetValueOnGameThread();
		if (MinimumVersion == TEXT("1.2"))
		{
			OutOptions.MinimumProtocol = ESslServerProtocol::TLSv1_2;
		}
		else if (MinimumVersion == TEXT("1.3"))
		{
			OutOptions.MinimumProtocol = ESslServerProtocol::TLSv1_3;
		}
		else
		{
			// RFC 8996 deprecates the older versions, and guessing a version for a mistyped value could weaken the port.
			OutError = FString::Printf(TEXT("HTTPServer.Tls.MinimumVersion is '%s', expected 1.2 or 1.3"), *MinimumVersion);
			return false;
		}
		OutOptions.bAllowSessionResumption = CVarHttpServerTlsSessionResumptionEnabled.GetValueOnGameThread();
		// This server only speaks HTTP/1.x, and RFC 9325 section 3.8 asks servers to enforce the protocol they negotiate.
		OutOptions.AlpnProtocols.Add(TEXT("http/1.1"));
		return true;
	}
}

FHttpListener::FHttpListener(uint32 InListenPort)
{ 
	check(InListenPort > 0);
	ListenPort = InListenPort;
	Router = MakeShared<FHttpRouter>();
}

FHttpListener::~FHttpListener() 
{ 
	check(!ListenSocket);
	check(!bIsListening);

	const bool bRequestGracefulExit = false;
	for (const auto& Connection : Connections)
	{
		Connection->RequestDestroy(bRequestGracefulExit);
	}
	Connections.Empty();
}

// --------------------------------------------------------------------------------------------
// Public Interface
// --------------------------------------------------------------------------------------------
bool FHttpListener::StartListening()
{
	check(!ListenSocket);
	check(!bIsListening);

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (nullptr == SocketSubsystem)
	{
		UE_LOGF(LogHttpListener, Error, 
			"HttpListener - SocketSubsystem Initialization Failed");
		return false;
	}

	TSharedRef<FInternetAddr> BindAddress = SocketSubsystem->CreateInternetAddr();
	Config = FHttpServerConfig::GetListenerConfig(ListenPort);
	if (0 == Config.BindAddress.Compare(TEXT("any"), ESearchCase::IgnoreCase))
	{
		BindAddress->SetAnyAddress();
	}
	else if (0 == Config.BindAddress.Compare(TEXT("localhost"), ESearchCase::IgnoreCase))
	{
		BindAddress->SetLoopbackAddress();
	}
	else
	{
		bool bIsValidAddress = false;
		BindAddress->SetIp(*(Config.BindAddress), bIsValidAddress);
		if (!bIsValidAddress)
		{
			UE_LOGF(LogHttpListener, Error,
				"HttpListener detected invalid bind address (%ls:%u)",
				*Config.BindAddress, ListenPort);
			return false;
		}
	}

	if (!BindAddress->IsPortValid(ListenPort))
	{
		UE_LOGF(LogHttpListener, Error,
			"HttpListener detected invalid port %u",
			ListenPort);
		return false;
	}
	BindAddress->SetPort(ListenPort);

	// Loaded before the port opens, so a port configured for TLS never serves plaintext because its certificate failed to load.
	ConfiguredTlsContext.Reset();
	if (Config.bTlsConfigured)
	{
		FSslServerContextOptions TlsOptions;
		FString TlsError;
		if (HttpListenerUtils::ReadTlsOptions(TlsOptions, TlsError))
		{
			ConfiguredTlsContext = ISslServerContext::CreateFromFiles(TlsOptions, Config.TlsCertificateChainFile, Config.TlsPrivateKeyFile, TlsError);
		}
		if (!ConfiguredTlsContext.IsValid())
		{
			UE_LOGF(LogHttpListener, Error,
				"HttpListener unable to serve port %u over TLS: %ls",
				ListenPort, *TlsError);
			return false;
		}
	}

	FUniqueSocket NewSocket = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("HttpListenerSocket"),
		BindAddress->GetProtocolType());
	if (!NewSocket)
	{
		UE_LOGF(LogHttpListener, Error,
			"HttpListener - Unable to allocate stream socket");
		return false;
	}

	NewSocket->SetNonBlocking(true);

	if (Config.bReuseAddressAndPort)
	{
		NewSocket->SetReuseAddr(true);
	}

	if (!NewSocket->Bind(*BindAddress))
	{
		UE_LOGF(LogHttpListener, Error, 
		"HttpListener unable to bind to %ls",
			*BindAddress->ToString(true));
		return false;
	}

	int32 ActualBufferSize;
	NewSocket->SetSendBufferSize(Config.BufferSize, ActualBufferSize);
	if (ActualBufferSize < Config.BufferSize)
	{
		UE_LOGF(LogHttpListener, Log, 
			"HttpListener unable to set desired buffer size (%d): Limited to %d",
			Config.BufferSize, ActualBufferSize);
	}

	if (!NewSocket->Listen(Config.ConnectionsBacklogSize))
	{
		UE_LOGF(LogHttpListener, Error, 
			"HttpListener unable to listen on socket");
		return false;
	}

	bIsListening = true;
	bCloseStreamsImmediately = false;
	ListenSocket = MoveTemp(NewSocket);
	UE_LOGF(LogHttpListener, Log, 
		"Created new HttpListener on %ls%ls", 
		*BindAddress->ToString(true), (TlsContext.IsValid() || ConfiguredTlsContext.IsValid()) ? TEXT(" (TLS)") : TEXT(""));
	return true;
}

void FHttpListener::SetTlsContext(const TSharedPtr<ISslServerContext>& InTlsContext)
{
	TlsContext = InTlsContext;
}

void FHttpListener::StopListening(bool bDeferActiveConnectionClose)
{
	// Tear down our top-level listener first
	if (ListenSocket)
	{
		UE_LOGF(LogHttpListener, Log,
			"HttpListener stopping listening on Port %u", ListenPort);

		ListenSocket.Reset();
	}
	bIsListening = false;
	bCloseStreamsImmediately = bCloseStreamsImmediately || !bDeferActiveConnectionClose;

	for (const auto& Connection : Connections)
	{
		Connection->RequestDestroy(bDeferActiveConnectionClose);
	}
	if (!bDeferActiveConnectionClose && TickDepth == 0)
	{
		Connections.Empty();
	}
	if (bCloseStreamsImmediately)
	{
		DropClosingStreams();
	}
}

void FHttpListener::Tick(float DeltaTime)
{
	TGuardValue<int32> TickDepthGuard(TickDepth, TickDepth + 1);

	// Accept new connections
	if (bIsListening)
	{
		AcceptConnections();
	}

	// Graceful shutdown leaves active connections to finish after the listening socket closes.
	TickConnections(DeltaTime);

	// Only the outermost frame may delete. The pool holds the sole strong reference, so a nested reap frees a connection whose own Tick may be on the stack, and its swap-remove would also move an untested element behind the outer walk's cursor.
	if (TickDepth == 1)
	{
		if (!bCloseStreamsImmediately)
		{
			// Only streams already handed off are old enough to charge this tick's elapsed time.
			TickClosingStreams(DeltaTime);
		}
		RemoveDestroyedConnections();
		if (bCloseStreamsImmediately)
		{
			// A handler can request immediate closure before the sweep hands over streams.
			DropClosingStreams();
		}
	}
}

void FHttpListener::TickClosingConnections(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpListener_TickClosingConnections);
	TGuardValue<int32> TickDepthGuard(TickDepth, TickDepth + 1);

	for (int32 ConnectionIndex = 0; ConnectionIndex < Connections.Num(); ++ConnectionIndex)
	{
		FHttpConnection* Connection = Connections[ConnectionIndex].Get();
		check(Connection != nullptr);

		if (Connection->GetState() == EHttpConnectionState::Closing)
		{
			Connection->Tick(DeltaTime);
		}
	}
}

bool FHttpListener::HasPendingConnections() const 
{
	for (const auto& Connection : Connections)
	{
		switch (Connection->GetState())
		{
		case EHttpConnectionState::Reading:
		case EHttpConnectionState::AwaitingProcessing:
		case EHttpConnectionState::Writing:
		case EHttpConnectionState::Closing:
			return true;
		case EHttpConnectionState::Destroyed:
			if (Connection->HasPendingCloseOutput())
			{
				return true;
			}
			break;
		case EHttpConnectionState::AwaitingRead:
			break;
		}
	}
	return !ClosingStreams.IsEmpty();
}

// --------------------------------------------------------------------------------------------
// Private Implementation
// --------------------------------------------------------------------------------------------
void FHttpListener::AcceptConnections()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpListener_AcceptConnections);
	check(ListenSocket);

	for (int32 i = 0; i < Config.MaxConnectionsAcceptPerFrame; ++i)
	{
		// Check pending prior to Accept()ing
		bool bHasPendingConnection = false;
		if (!ListenSocket->HasPendingConnection(bHasPendingConnection))
		{
			UE_LOGF(LogHttpListener, 
				Error, "ListenSocket failed to query pending connection");
			return;
		}

		if (bHasPendingConnection)
		{
			FSocket* IncomingConnection = ListenSocket->Accept(TEXT("HttpRequest"));

			if (nullptr == IncomingConnection)
			{
				ESocketErrors ErrorCode = ESocketErrors::SE_NO_ERROR;
				FString ErrorStr = "SocketSubsystem Unavialble";

				ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
				if (SocketSubsystem)
				{
					ErrorCode = SocketSubsystem->GetLastErrorCode();
					ErrorStr = SocketSubsystem->GetSocketError();
				}
				UE_LOGF(LogHttpListener, Error,
					"Error accepting expected connection [%d] %ls", (int32)ErrorCode, *ErrorStr);
				return;
			}

			IncomingConnection->SetNonBlocking(true);
			const TSharedPtr<ISslServerContext>& AcceptTlsContext = TlsContext.IsValid() ? TlsContext : ConfiguredTlsContext;
			if (!AcceptTlsContext.IsValid())
			{
				TSharedPtr<FHttpConnection> Connection = 
					MakeShared<FHttpConnection>(IncomingConnection, Router, ListenPort, NumConnectionsAccepted++);
				Connections.Add(Connection);
				continue;
			}

			FUniqueSocket IncomingSocket(IncomingConnection, FSocketDeleter(ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)));
			TUniquePtr<ISslServerChannel> Channel = AcceptTlsContext->CreateChannel();
			if (!Channel.IsValid())
			{
				// Dropping the connection is the only option, because the port must not serve it in plaintext.
				UE_LOGF(LogHttpListener, Error,
					"Unable to create a TLS session for a connection accepted on port %u", ListenPort);
				continue;
			}
			TUniquePtr<IHttpConnectionStream> Stream = MakeUnique<FHttpSecureConnectionStream>(MoveTemp(IncomingSocket), MoveTemp(Channel));
			Connections.Add(MakeShared<FHttpConnection>(MoveTemp(Stream), Router, ListenPort, NumConnectionsAccepted++));
		}
	}
}

void FHttpListener::TickConnections(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpListener_TickConnections);

	// Indexed rather than ranged-for, and holding a raw pointer rather than a reference, because a handler that pumps the engine loop re-enters here and appends, which reallocates.
	for (int32 ConnectionIndex = 0; ConnectionIndex < Connections.Num(); ++ConnectionIndex)
	{
		FHttpConnection* Connection = Connections[ConnectionIndex].Get();
		check(Connection != nullptr);

		switch (Connection->GetState())
		{
		case EHttpConnectionState::AwaitingRead:
		case EHttpConnectionState::Reading:
		// Ticked so an opted-in route's parked handler learns the peer left, which no write would reveal here.
		case EHttpConnectionState::AwaitingProcessing:
			Connection->Tick(DeltaTime);
			break;
		}
	}

	for (int32 ConnectionIndex = 0; ConnectionIndex < Connections.Num(); ++ConnectionIndex)
	{
		FHttpConnection* Connection = Connections[ConnectionIndex].Get();
		check(Connection != nullptr);

		switch (Connection->GetState())
		{
		case EHttpConnectionState::Writing:
			Connection->Tick(DeltaTime);
			break;
		}
	}
}

void FHttpListener::RemoveDestroyedConnections()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpListener_RemoveDestroyedConnections);

	// Enforced rather than assumed, because reaping from a nested tick frees a connection whose own Tick is on the stack below the handler that pumped.
	check(TickDepth == 1);

	for (const TSharedPtr<FHttpConnection>& Connection : Connections)
	{
		if (EHttpConnectionState::Destroyed == Connection->GetState())
		{
			if (TUniquePtr<IHttpConnectionStream> Stream = Connection->ReleaseStreamForLingeringClose())
			{
				ClosingStreams.Add({ MoveTemp(Stream) });
			}
		}
	}

	// Not shrinking, because the pool oscillates and a realloc on every sweep would cost more than the slack.
	Connections.RemoveAllSwap([](const TSharedPtr<FHttpConnection>& Connection)
	{
		return EHttpConnectionState::Destroyed == Connection->GetState();
	}, EAllowShrinking::No);
}

void FHttpListener::TickClosingStreams(float DeltaTime)
{
	const float ConfiguredTimeout = CVarHttpServerTlsCloseTimeoutSeconds.GetValueOnGameThread();
	const float CloseTimeoutSeconds = FMath::IsFinite(ConfiguredTimeout) ? ConfiguredTimeout : DefaultTlsCloseTimeoutSeconds;
	for (int32 StreamIndex = ClosingStreams.Num() - 1; StreamIndex >= 0; --StreamIndex)
	{
		FClosingStream& ClosingStream = ClosingStreams[StreamIndex];
		ClosingStream.ElapsedSeconds += DeltaTime;
		const bool bSendFailed = !ClosingStream.Stream->Flush();
		const int32 PendingSendSize = ClosingStream.Stream->GetPendingSendSize();
		if (bSendFailed || PendingSendSize == 0 || ClosingStream.ElapsedSeconds > CloseTimeoutSeconds)
		{
			if (bSendFailed || PendingSendSize > 0)
			{
				// The client may report a truncated response, which nothing else on the server records.
				UE_LOGF(LogHttpListener, Log,
					"Closed connection on port %u did not take the end of its response, Reason: %ls, PendingBytes: %d",
					ListenPort, bSendFailed ? TEXT("SendFailed") : TEXT("TimedOut"), PendingSendSize);
			}
			ClosingStreams.RemoveAtSwap(StreamIndex, EAllowShrinking::No);
		}
	}
}

void FHttpListener::DropClosingStreams()
{
	if (ClosingStreams.Num() > 0)
	{
		UE_LOGF(LogHttpListener, Log,
			"HttpListener on port %u stopped before %d closed connections took the end of their response",
			ListenPort, ClosingStreams.Num());
		ClosingStreams.Empty();
	}
}
