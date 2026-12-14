// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

class ISslServerContext;

/**
 * TLS test ports.
 *
 * Every port terminates TLS with its own certificate or protocol configuration and forwards the decrypted
 * bytes to the plain HTTP or WebSocket server, so each port serves both https:// and wss://. The ports are
 * BasePort plus a fixed offset:
 *
 *   0 valid, 1 wrong_host, 2 expired, 3 not_yet_valid, 4 self_signed, 5 untrusted_ca,
 *   6 missing_intermediate, 7 tls12_only, 8 tls13_only, 9 legacy_tls
 *
 * Only the TLS handshake differs between ports. A connection is forwarded once its handshake completes, so a
 * client that correctly rejects a certificate never reaches the HTTP or WebSocket server.
 *
 * Two more ports follow the last scenario port and are not forwarded, both with the certificate of the valid scenario:
 * direct_https, where the HTTP server terminates TLS itself and which serves https:// only, and then direct_wss,
 * where the WebSocket server terminates TLS itself and which serves wss:// only.
 */
struct FWebTestsTlsSettings
{
	/** Port of the "valid" scenario. The other scenarios use the following ports. Set with -ssl_base_port=. */
	uint32 BasePort = 8443;

	/** IP addresses or DNS names added to the SANs of the valid certificates. Set with -ssl_san=. */
	TArray<FString> ExtraSubjectAltNames;

	/** Directory holding the persisted test root. Set with -ssl_ca_dir=. Empty uses the program's Saved directory. */
	FString CaDirectory;
};

/** Generates the certificates, binds every TLS port and starts the proxy thread. Returns false if nothing could be started. */
bool StartTlsProxies(const FWebTestsTlsSettings& Settings, uint32 HttpBackendPort, uint32 WsBackendPort);

/**
 * Returns the TLS settings for the direct_https port and sets OutPort to it, or returns nullptr while the TLS ports
 * are not running or the port is unavailable. Call from the game thread.
 */
TSharedPtr<ISslServerContext> GetDirectHttpsContext(uint32& OutPort);

/**
 * Stops reporting the direct_https port to the tests, for when it could not be started. Another process can own that
 * port, which the tests would otherwise reach instead. Call from the game thread, before the plain ports are ticked.
 */
void WithdrawDirectHttpsPort();

/** Same as GetDirectHttpsContext, for the direct_wss port. */
TSharedPtr<ISslServerContext> GetDirectWssContext(uint32& OutPort);

/** Same as WithdrawDirectHttpsPort, for the direct_wss port. */
void WithdrawDirectWssPort();

/** Stops the proxy thread and closes every TLS port and connection. */
void StopTlsProxies();

/**
 * Returns the description served at /webtests/ssltests/info (root PEM, pins, ports, SANs) and the root PEM.
 * Returns false while the TLS ports are not running. Call from the game thread.
 */
bool GetSslTestInfo(FString& OutInfoJson, FString& OutRootPem);
