// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "HttpConnectionStream.h"
#include "HttpConnectionTypes.h"
#include "HttpRouter.h"
#include "HttpServerConfig.h"
#include "SocketSubsystem.h"

struct FHttpConnection;
struct FHttpPath;
class FSocket;
class ISslServerContext;

DECLARE_LOG_CATEGORY_EXTERN(LogHttpListener, Log, All);

class FHttpListener final 
{

public:

	/**
	 * Constructor
	 *
	 *  @param InListenPort The port on which to listen for incoming connections
	 */
	FHttpListener(uint32 InListenPort);

	/**
	 * Destructor
	 */
	~FHttpListener();

	/**
	 * Starts listening for and accepting incoming connections
	 * 
	 * @return true if the listener was able to start listening, false otherwise
	 */
	bool StartListening();

	/**
	 * Stops listening for and accepting incoming connections
	 *
	 * @param bDeferActiveConnectionClose True requests deferred closure of active connections. False closes their sockets immediately, with object cleanup deferred while a listener tick is active.
	 * A stopped listener continues to tick deferred connections until they finish. Destruction closes any remaining connections immediately.
	 */
	void StopListening(bool bDeferActiveConnectionClose = true);

	/**
	 * Tick the listener to otherwise commence connection flows
	 *
	 * @param DeltaTime The elapsed time since the last tick
	 */
	void Tick(float DeltaTime);

	// Call before Tick because Tick skips closing connections and can start new closures.
	void TickClosingConnections(float DeltaTime);

	/**
	 * Determines whether this listener has pending connections in-flight
	 *
	 * @return true if there are pending connections, false otherwise
	 */
	bool HasPendingConnections() const;

	/**
	 * Determines whether the listener has been initialized
	 * @return true if this listener is bound and listening, false otherwise
	 */
	FORCEINLINE bool IsListening() const
	{
		return bIsListening;
	}

	/**
	 * Gets the respective router
	 * @return The respective router
	 */
	FORCEINLINE TSharedPtr<IHttpRouter> GetRouter() const
	{
		return Router;
	}

	/**
	 * Serves connections accepted from now on over TLS with the caller-supplied context, which takes
	 * precedence over the certificate files of the listener configuration. Those files are still loaded when the
	 * listener starts, because the port falls back to them when the context is cleared.
	 *
	 * @param InTlsContext The certificate and protocol settings, or nullptr to return to the listener configuration
	 */
	void SetTlsContext(const TSharedPtr<ISslServerContext>& InTlsContext);

private:

#if WITH_DEV_AUTOMATION_TESTS
	friend struct FHttpListenerTestAccess;
	friend class FHttpServerSecureCloseTest;
#endif

	/**
	 * Accepts available connection(s)
	 */
	void AcceptConnections();

	/**
	 * Ticks connections in reading/writing phases
	 * 
	 * @param DeltaTime The elapsed time since the last tick
	 */
	void TickConnections(float DeltaTime);

	/**
	 * Removes connections that have been destroyed
	 */
	void RemoveDestroyedConnections();

	/**
	 * Keeps sending what destroyed connections left in their streams, and closes the streams that are done
	 *
	 * @param DeltaTime The elapsed time since the last tick
	 */
	void TickClosingStreams(float DeltaTime);

	/** Closes the streams in ClosingStreams without sending what they still hold */
	void DropClosingStreams();

	/** The stream of a destroyed connection that still holds the end of its response */
	struct FClosingStream
	{
		TUniquePtr<IHttpConnectionStream> Stream;
		float ElapsedSeconds = 0.0f;
	};

private:
	
	/** Whether this listeners has begun listening */
	bool bIsListening = false;

	bool bCloseStreamsImmediately = false;

	/** Depth of the current `Tick`, so a nested one defers deleting connections to the outermost frame. */
	int32 TickDepth = 0;

	/** The port on which the binding socket listens */
	uint32 ListenPort = 0;

	/** The binding socket which accepts incoming connections */
	FUniqueSocket ListenSocket;

	/** The mechanism that routes requests to respective handlers  */
	TSharedPtr<FHttpRouter> Router = nullptr;

	/** The accepted connections */
	FHttpConnectionPool Connections;

	/** Streams of destroyed connections, kept until the client has taken the end of the response or HTTPServer.Tls.CloseTimeoutSeconds passed */
	TArray<FClosingStream> ClosingStreams;

	/** TLS settings supplied through SetTlsContext */
	TSharedPtr<ISslServerContext> TlsContext;

	/** TLS settings created by StartListening from the certificate files of the listener configuration */
	TSharedPtr<ISslServerContext> ConfiguredTlsContext;

	/** The total number of connections accepted by this listener */
	uint32 NumConnectionsAccepted = 0;

	/** Listener configuration data */
	FHttpServerListenerConfig Config;
};
