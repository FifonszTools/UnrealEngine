// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

/**
 *  SSL test environment bootstrap
 *  -----------------------------------------------------------------------------------------------
 *
 *  The TLS test server (WebTestsServer) generates its own test root CA and publishes it, together
 *  with the public key pins and the port of every TLS scenario, at
 *  http://<web_server_ip>:<web_server_http_port>/webtests/ssltests/info
 *
 *  The SSL module builds its trusted root array only once, when it starts up, from the [SSL]
 *  DebuggingCertificatePath and OverrideCertificateBundlePath config values. So the root has to be on
 *  disk and in the config before anything loads the SSL module. InitializeSslTestEnv() does that:
 *  - fetches the info JSON with a raw socket, because the Http module would load the SSL module,
 *    or reads it from -ssl_test_info_file=<path> when given; the connect is retried for up to 10s,
 *    as the network of some platforms is not up yet at startup;
 *  - writes <UserSettingsDir>/WebTests/Ssl/TestRoot.pem (the root only) and .../Bundle.pem
 *    (the bundle the SSL module would otherwise load, plus the root), falling back to the
 *    project saved dir and then the user temp dir where the user settings dir is not writable;
 *  - points [SSL] DebuggingCertificatePath at TestRoot.pem and, in non-shipping builds,
 *    [SSL] OverrideCertificateBundlePath at Bundle.pem.
 *
 *  Peer verification stays enabled throughout. A missing or unreachable server is not an error:
 *  the environment is then reported as unavailable and the [SSL] cases that need it skip.
 *
 *  -----------------------------------------------------------------------------------------------
 */

namespace UE::WebTests::Ssl
{

/** TLS scenarios served by the test server, one port each, in the order of their port offset from the base port */
enum class EScenario : uint8
{
	Valid,
	WrongHost,
	Expired,
	NotYetValid,
	SelfSigned,
	UntrustedCa,
	MissingIntermediate,
	Tls12Only,
	Tls13Only,
	LegacyTls,

	Count
};

/** @return the key of the scenario in the "ports" object of the info JSON */
const TCHAR* LexToString(EScenario Scenario);

/** Base64 encoded SHA-256 digests of the DER SubjectPublicKeyInfo, the format ISslCertificateManager::SetPinnedPublicKeys expects */
struct FSslTestPins
{
	FString Root;
	FString Leaf;
	/** A well formed digest which matches no certificate the server sends */
	FString Bogus;
};

struct FSslTestEnv
{
	/** True when the info JSON was loaded and parsed */
	bool bAvailable = false;

	/** True when the root was written to disk and set in the [SSL] config before the SSL module built its root array */
	bool bTrustInstalled = false;

	/** Why bAvailable is false */
	FString UnavailableReason;

	/** True when the root was deliberately not installed because this platform cannot take it without side effects */
	bool bTrustUnsupported = false;

	/** Why bTrustInstalled is false although bAvailable is true */
	FString TrustSetupError;

	/** The test root CA in PEM format */
	FString CaPem;

	FSslTestPins Pins;

	/** Where the root was written for [SSL] DebuggingCertificatePath */
	FString RootPemPath;

	/** @return the port of the scenario, or 0 when the server does not provide it */
	uint32 GetPort(EScenario Scenario) const
	{
		const int32 Index = static_cast<int32>(Scenario);
		return (Index >= 0 && Index < static_cast<int32>(EScenario::Count)) ? Ports[Index] : 0;
	}

	uint32 Ports[static_cast<int32>(EScenario::Count)] = {};

	/** The port where the server's HTTP server terminates TLS itself with the valid chain, or 0 when the server does not serve it */
	uint32 DirectHttpsPort = 0;

	/** The port where the server's WebSocket server terminates TLS itself with the valid chain, or 0 when the server does not serve it */
	uint32 DirectWssPort = 0;
};

/**
 * Opens and closes a plain TCP connection, trying each address Host resolves to.
 * Lets a negative case tell a rejected TLS handshake apart from a port that cannot be reached at all.
 */
bool IsTcpPortReachable(const FString& Host, uint32 Port, FString& OutError);

/** @return the environment set up by InitializeSslTestEnv(); not available until it has run */
const FSslTestEnv& GetSslTestEnv();

/**
 * Loads the test server info and installs its root as a trusted certificate.
 *
 * Must run before the SSL module first loads, i.e. before any Http or WebSockets module starts.
 * Needs GConfig. Runs only once; later calls do nothing.
 */
void InitializeSslTestEnv();

} // UE::WebTests::Ssl
