// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "Containers/Map.h"
#include "Misc/Timespan.h"

DECLARE_LOG_CATEGORY_EXTERN(LogHttpServerConfig, Log, All);

struct FHttpServerListenerConfig
{
	/** The address to bind */
	FString BindAddress = FString("localhost");
	/** Maximum send buffer size */
	int32 BufferSize = 512 * 1024;
	/** Number of pending connections to queue */
	int32 ConnectionsBacklogSize = 16;
	/** Max Number of connections to accept per frame */
	int32 MaxConnectionsAcceptPerFrame = 1;
	/** If true, call FSocket::SetReuseAddr when binding to allow the use of an already bound address/port */
	bool bReuseAddressAndPort = false;
	/** PEM file with the server certificate followed by its intermediate certificates. Set together with TlsPrivateKeyFile to serve the port over TLS. */
	FString TlsCertificateChainFile;
	/** PEM file with the private key of the server certificate, without a passphrase */
	FString TlsPrivateKeyFile;
	/** Whether the configuration names either TLS file, also with an empty value, which must not turn into a plaintext port */
	bool bTlsConfigured = false;
};

struct FHttpServerConnectionConfig
{
	/** Time in milliseconds to wait for data to be available when ticking the connection. */
	float BeginReadWaitTimeMS = 1;
	/** Time in seconds a connection may wait on its socket to read more of a request, or to take pending response bytes, before it is closed. A streaming response waiting on its producer does not count. Must be finite and above zero. */
	float ConnectionTimeoutSeconds = 30.0f;
	/** Maximum length in octets of a request-target before rejecting with 414 (URI Too Long). Zero disables this limit. */
	int32 MaxRequestTargetBytes = 8192;
	/** Maximum length in octets of a request header section before rejecting with 431 (Request Header Fields Too Large). Zero disables this limit. */
	int32 MaxRequestHeaderBytes = 65536;
};

struct FHttpServerConfig
{
	/** 
	* Gets the listener configuration for the caller-supplied Port
	*
	* @param Port The respective listener port
	* @return The per-port configuration if configured, or default configuration
	*/
	static const FHttpServerListenerConfig GetListenerConfig(uint32 Port);

	/**
	* Gets the connection configuration
	*
	* @return The configuration if configured, or default configuration
	*/
	static const FHttpServerConnectionConfig GetConnectionConfig();

	/**
	* Callback when the IniConfig is updated so that the internal cache can be updated
	*/
	static void OnConfigSectionsChanged(const FString& IniFilename, const TSet<FString>& SectionNames);
};
