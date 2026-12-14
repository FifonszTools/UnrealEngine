// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "IWebSocketServer.h"

class ISslServerContext;

WEBSOCKETSERVER_API DECLARE_LOG_CATEGORY_EXTERN(LogWebSocketServer, Log, All);

/**
 * Module that manages WebSocket servers.
 * Usage:
 *   TSharedPtr<IWebSocketServer> Server = FWebSocketServerModule::Get().GetWebSocketServer(8001);
 *   Server->OnMessage([](TSharedRef<IWebSocketClientConnection> C, const FString& M){ C->SendText(M); });
 *   FWebSocketServerModule::Get().StartAllServers();
 *
 * To serve wss:// on a port, call SetServerTlsContext for it before GetWebSocketServer.
 */
class FWebSocketServerModule
	: public IModuleInterface
	, public FTSTickerObjectBase
{
public:
	FWebSocketServerModule();
	virtual ~FWebSocketServerModule();

	/** Returns true if the module is loaded and ready. */
	WEBSOCKETSERVER_API static bool IsAvailable();

	/** Singleton access. Loads the module if needed. */
	WEBSOCKETSERVER_API static FWebSocketServerModule& Get();

	/**
	 * Returns (or creates) an IWebSocketServer for the given port.
	 * Bind handlers before calling StartAllServers().
	 */
	WEBSOCKETSERVER_API TSharedPtr<IWebSocketServer> GetWebSocketServer(uint32 Port);

	/**
	 * Serves a port over TLS (wss://) instead of plain ws://, with the certificate and protocol settings of a context
	 * created with ISslServerContext::Create. Every connection has to complete a TLS handshake before the WebSocket
	 * handshake, so a plain ws:// client cannot connect to the port.
	 *
	 * A server reads the setting each time it starts listening. Set it before the first GetWebSocketServer call for the
	 * port to never serve the port in plaintext: after StartAllServers, that call starts the server right away. For a
	 * server which is already listening, stop it and start it again. The setting stays with the port.
	 *
	 * If the TLS settings cannot be applied, the server does not start listening. It never falls back to plaintext.
	 * The ALPN protocols of the context are not used. Game thread only.
	 *
	 * @param Port        The port of the server
	 * @param TlsContext  The certificate and protocol settings. nullptr returns the port to plain ws://.
	 */
	WEBSOCKETSERVER_API void SetServerTlsContext(uint32 Port, const TSharedPtr<ISslServerContext>& TlsContext);

	/** Start all servers (idempotent). */
	WEBSOCKETSERVER_API void StartAllServers();

	/** Stop all servers. */
	WEBSOCKETSERVER_API void StopAllServers();

	// IModuleInterface
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	// FTSTickerObjectBase — drives game-thread event dispatch
	virtual bool Tick(float DeltaTime) override;

private:
	static FWebSocketServerModule* Singleton;

	TMap<uint32, TSharedPtr<IWebSocketServer>> Servers;
	TMap<uint32, TSharedPtr<ISslServerContext>> TlsContexts;
	bool bServersEnabled = false;
};
