// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "HttpResultCallback.h"
#include "HttpServerResponse.h"

// ---------------------------------------------------------------------------
// Deferred response queue — background threads enqueue (callback, response)
// pairs; the main tick loop drains them on the game thread.
// ---------------------------------------------------------------------------
struct FDeferredResponse
{
	FHttpResultCallback             OnComplete;
	TUniquePtr<FHttpServerResponse> Response;
};

void EnqueueDeferredResponse(FHttpResultCallback&& OnComplete, TUniquePtr<FHttpServerResponse>&& Response);
void FlushDeferredResponses();

void StartHttpServer(uint32 Port);

class ISslServerContext;

/** Serves the routes of StartHttpServer on a second port, over TLS that the HTTP server terminates itself. Returns false if the port could not be started. */
bool StartHttpsServer(uint32 Port, const TSharedPtr<ISslServerContext>& TlsContext);
void StartWebSocketServer(uint32 Port);

/** Serves the paths of StartWebSocketServer on a second port, over TLS that the WebSocket server terminates itself. Returns false if the port could not be started. */
bool StartWssServer(uint32 Port, const TSharedPtr<ISslServerContext>& TlsContext);

class IWebSocketClientConnection;

// XMPP over WebSocket endpoint for the XMPP client tests, see WebTestsXmppServer.cpp
bool IsXmppPath(const FString& Path);
void HandleXmppConnected(const TSharedRef<IWebSocketClientConnection>& Connection);
void HandleXmppMessage(const TSharedRef<IWebSocketClientConnection>& Connection, const FString& Message);
void HandleXmppDisconnected(const TSharedRef<IWebSocketClientConnection>& Connection);
int32 RunWebTestsServer(int32 ArgC, TCHAR** ArgV);
