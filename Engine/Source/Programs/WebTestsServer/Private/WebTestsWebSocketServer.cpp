// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "WebTestsServer.h"
#include "IWebSocketClientConnection.h"
#include "IWebSocketServer.h"
#include "WebSocketServerModule.h"

static void BindWebSocketHandlers(const TSharedRef<IWebSocketServer>& WsServer)
{
	WsServer->OnConnected([](TSharedRef<IWebSocketClientConnection> Conn)
	{
		UE_LOGF(LogWebSocketServer, Display, "WS  CONNECT  %ls", *Conn->GetPath());
		if (IsXmppPath(Conn->GetPath()))
		{
			HandleXmppConnected(Conn);
		}
	});

	WsServer->OnMessage([](TSharedRef<IWebSocketClientConnection> Conn, const FString& Msg)
	{
		const FString Path = Conn->GetPath();
		UE_LOGF(LogWebSocketServer, Display, "WS  MESSAGE  path='%ls' msg='%ls'", *Path, *Msg);
		if (IsXmppPath(Path))
		{
			HandleXmppMessage(Conn, Msg);
		}
		else if (Path.EndsWith(TEXT("/echo/")))
		{
			UE_LOGF(LogWebSocketServer, Display, "WS  ECHO     sending back '%ls'", *Msg);
			Conn->SendText(Msg);
		}
		else if (Path.EndsWith(TEXT("/close_on_receive_message/")))
		{
			UE_LOGF(LogWebSocketServer, Display, "WS  CLOSE    closing connection");
			Conn->Close(1000);
		}
	});

	WsServer->OnDisconnected([](TSharedRef<IWebSocketClientConnection> Conn)
	{
		UE_LOGF(LogWebSocketServer, Display, "WS  DISCONNECT %ls", *Conn->GetPath());
		if (IsXmppPath(Conn->GetPath()))
		{
			HandleXmppDisconnected(Conn);
		}
	});
}

void StartWebSocketServer(uint32 Port)
{
	BindWebSocketHandlers(FWebSocketServerModule::Get().GetWebSocketServer(Port).ToSharedRef());

	FWebSocketServerModule::Get().StartAllServers();
	UE_LOGF(LogWebSocketServer, Display, "WebSocket server listening on ws://0.0.0.0:%d/", Port);
}

bool StartWssServer(uint32 Port, const TSharedPtr<ISslServerContext>& TlsContext)
{
	// Before the server exists: once the servers are started, getting a new one starts it right away.
	FWebSocketServerModule::Get().SetServerTlsContext(Port, TlsContext);

	const TSharedRef<IWebSocketServer> WssServer = FWebSocketServerModule::Get().GetWebSocketServer(Port).ToSharedRef();
	BindWebSocketHandlers(WssServer);
	if (!WssServer->IsListening() && !WssServer->StartListening())
	{
		UE_LOGF(LogWebSocketServer, Error, "Failed to start the WebSocket server on TLS port %u", Port);
		return false;
	}

	UE_LOGF(LogWebSocketServer, Display, "WebSocket server listening on wss://0.0.0.0:%u/", Port);
	return true;
}
