// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// FTestTlsServer: an in-process TLS listener on a real loopback socket, for end-to-end tests of the production
// FSocketByteTransport TLS path (chain and host name verification, SPKI pinning, ALPN, minimum TLS version).
//
// It listens on 127.0.0.1 (ephemeral port), accepts one connection, runs an OpenSSL SERVER handshake over memory BIOs
// (the socket bytes are shuttled by Step, so no native socket handle is needed), and once the handshake completed
// hands the decrypted bytes to an FTestGrpcServer through an FInMemoryBytePipe, so a test can register gRPC handlers
// as with the in-memory harness. Per-test configuration: the certificate chain and key it presents, whether it
// selects ALPN "h2", and a TLS 1.1-only mode.
//
// THREADING: one thread at a time (Start, Step, the gRPC handlers, the accessors, the destructor). Step never blocks:
// call it from the predicate of PumpUntilWallClock. OpenSSL must never run on two threads at once (some platforms build it
// without thread support: shared error queue and random generator, no locks), so Step runs on the thread that runs the
// client's OpenSSL (the transport thread in TransportThread mode, through RunOnTransportThreadAndWait), and Start and
// the destructor run while no transport thread exists.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Templates/SharedPointer.h"

#include "Harness/InMemoryBytePipe.h"
#include "Harness/TestGrpcServer.h"

class FSocket;
class ISocketSubsystem;
struct ssl_ctx_st;
struct ssl_st;
struct bio_st;

namespace UE::Grpc::Nghttp2::Test
{

struct FTestTlsServerConfig
{
	// PEM: the leaf certificate (optionally followed by intermediates) and its private key.
	const char* CertificateChainPem = nullptr;
	const char* PrivateKeyPem = nullptr;
	// Select ALPN "h2" when the client offers it. False: no ALPN is negotiated (a server without HTTP/2 over TLS).
	bool bSelectH2 = true;
	// Accept only TLS 1.1 (security level 0 so OpenSSL allows it). The client requires TLS 1.2: the handshake fails.
	bool bTls11Only = false;
};

class FTestTlsServer
{
public:
	FTestTlsServer();
	~FTestTlsServer();

	// Builds the TLS context and listens on 127.0.0.1:0. Returns false (with GetError) on failure.
	bool Start(const FTestTlsServerConfig& Config);

	// Non-blocking step: accepts the connection, advances the handshake, moves decrypted request bytes to the gRPC
	// server, pumps it, encrypts its output and sends everything pending on the socket.
	void Step();

	uint16 GetPort() const { return Port; }
	TSharedRef<FTestGrpcServer> GetGrpcServer() const { return GrpcServer.ToSharedRef(); }

	// Connections accepted so far (the client reached this listener).
	int32 GetAcceptedCount() const { return AcceptedCount; }
	bool IsHandshakeComplete() const { return bHandshakeComplete; }
	bool DidHandshakeFail() const { return bHandshakeFailed; }
	// The negotiated protocol version (TLS1_2_VERSION, ...), 0 before the handshake completed.
	int32 GetNegotiatedVersion() const { return NegotiatedVersion; }
	const FString& GetError() const { return Error; }

	FTestTlsServer(const FTestTlsServer&) = delete;
	FTestTlsServer& operator=(const FTestTlsServer&) = delete;

private:
	void AcceptIfPending();
	void ReadSocket();
	void AdvanceTls();
	void FlushToSocket();
	void CloseConnection();

	static int SelectAlpn(ssl_st* Ssl, const unsigned char** Out, unsigned char* OutLen, const unsigned char* In, unsigned int InLen, void* Arg);

	ISocketSubsystem* Subsystem = nullptr;
	FSocket* Listener = nullptr;
	FSocket* Connection = nullptr;
	uint16 Port = 0;

	ssl_ctx_st* Context = nullptr;
	ssl_st* Ssl = nullptr;
	bio_st* NetworkIn = nullptr;  // socket -> OpenSSL (owned by Ssl)
	bio_st* NetworkOut = nullptr; // OpenSSL -> socket (owned by Ssl)
	TArray<uint8> SendPending;    // encrypted bytes the socket did not take yet

	FTestTlsServerConfig Config;
	TSharedPtr<FInMemoryBytePipe> Pipe;
	TSharedPtr<FTestGrpcServer> GrpcServer;

	int32 AcceptedCount = 0;
	bool bHandshakeComplete = false;
	bool bHandshakeFailed = false;
	int32 NegotiatedVersion = 0;
	FString Error;
};

} // namespace UE::Grpc::Nghttp2::Test
