// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// TLS end to end through the production socket byte transport (FSocketByteTransport) against an in-process TLS
// listener on a real loopback socket (FTestTlsServer: OpenSSL server handshake, then the harness gRPC server):
//   * a certificate from the test CA, trusted through FGrpcConnectionPolicy::TrustedCaCertificatesPem: the RPC
//     succeeds over TLS 1.2 or later (and with a matching SPKI pin);
//   * a certificate for another host name, a self-signed (untrusted) certificate, an SPKI pin mismatch, a server
//     that selects no ALPN protocol and a TLS 1.1-only server: the RPC fails with Unavailable;
//   * a stale error on the OpenSSL error queue of the thread that runs the client's SSL I/O does not fail the RPC.
// Each case runs in GameThread mode and in TransportThread mode (sections; a mode the process forces off is
// skipped). Desktop platforms must be able to open the loopback listener; elsewhere a listener that cannot start
// skips the test with the reason.
//
// Test certificates (test-only, never trusted outside these tests), generated once with OpenSSL 3.5 in WSL
// (-not_before / -not_after need OpenSSL 3.4 or later; x509 -days cannot backdate). Valid 2000-01-01 to 2099-12-31,
// so a device clock that is somewhat wrong still accepts them (the trusted cases SKIP before 2000-01-01):
//   NB=20000101000000Z; NA=20991231235959Z
//   openssl ecparam -name prime256v1 -genkey -noout -out ca.key
//   openssl req -x509 -new -key ca.key -sha256 -subj "/CN=GrpcCoreNghttp2Tests TLS listener test CA" \
//     -not_before $NB -not_after $NA -addext "basicConstraints=critical,CA:TRUE" \
//     -addext "keyUsage=critical,keyCertSign,cRLSign" -out ca.crt
//   openssl ecparam -name prime256v1 -genkey -noout -out leaf.key   (2026-10-29 regeneration: kept the existing leaf.key,
//     so GLeafKeyPem and GLeafSpkiPin did not change; the CA key is new)
//   openssl req -new -key leaf.key -subj "/CN=127.0.0.1" -out leaf.csr
//   good.ext:  basicConstraints=critical,CA:FALSE / keyUsage=critical,digitalSignature /
//              extendedKeyUsage=serverAuth / subjectAltName=IP:127.0.0.1,DNS:localhost
//   wrong.ext: the same with subjectAltName=DNS:wrong-host.grpc.test
//   openssl x509 -req -in leaf.csr -CA ca.crt -CAkey ca.key -set_serial 2 -sha256 -not_before $NB -not_after $NA \
//     -extfile good.ext -out good.crt
//   openssl x509 -req -in leaf.csr -CA ca.crt -CAkey ca.key -set_serial 3 -sha256 -not_before $NB -not_after $NA \
//     -extfile wrong.ext -out wrong.crt
//   openssl req -x509 -new -key leaf.key -sha256 -subj "/CN=127.0.0.1" -not_before $NB -not_after $NA \
//     -addext (the good.ext extensions) -out selfsigned.crt
//   openssl pkey -in leaf.key -out leaf.pk8.key
//   SPKI pin: openssl pkey -in leaf.key -pubout -outform DER | openssl dgst -sha256 -binary | base64
// The three server certificates share leaf.key, so they share the SPKI pin.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "GrpcCore/GrpcChannel.h"
#include "GrpcCore/GrpcResult.h"
#include "GrpcCore/GrpcStatus.h"
#include "Nghttp2/Nghttp2Transport.h"

#include "Harness/GrpcNghttp2TestUtils.h"
#include "Harness/TestTlsServer.h"
#include "Threading/GrpcTransportThread.h"

#include "echo.pb.h"
#include "echo.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

#define UI UI_ST
#include "SslIncludes.h" // include instead of <openssl/...>; see the header
#undef UI

using namespace UE::Grpc;

namespace
{
using grpc::test::v1::FEchoRequest;
using grpc::test::v1::FEchoResponse;
using grpc::test::v1::FEchoServiceStub;

using namespace UE::Grpc::Nghttp2;
using namespace UE::Grpc::Nghttp2::Test;

const TCHAR* const GTestCaPem =
	TEXT("-----BEGIN CERTIFICATE-----\n")
	TEXT("MIIB0DCCAXWgAwIBAgIUFBQPAsYve06M1Vrb/SWlUGU7hoIwCgYIKoZIzj0EAwIw\n")
	TEXT("NDEyMDAGA1UEAwwpR3JwY0NvcmVOZ2h0dHAyVGVzdHMgVExTIGxpc3RlbmVyIHRl\n")
	TEXT("c3QgQ0EwIBcNMDAwMTAxMDAwMDAwWhgPMjA5OTEyMzEyMzU5NTlaMDQxMjAwBgNV\n")
	TEXT("BAMMKUdycGNDb3JlTmdodHRwMlRlc3RzIFRMUyBsaXN0ZW5lciB0ZXN0IENBMFkw\n")
	TEXT("EwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE2kzgvwhMXRVd7dYVqIrgViRlfIJV7vD0\n")
	TEXT("3U2DyUWw+mZHJdVK9z/8iq7fPyxWYkid3kwob7s+gg+p2WIBKgwy9KNjMGEwHQYD\n")
	TEXT("VR0OBBYEFLlD26dYDzfGMWhNWQagAWv+O5uaMB8GA1UdIwQYMBaAFLlD26dYDzfG\n")
	TEXT("MWhNWQagAWv+O5uaMA8GA1UdEwEB/wQFMAMBAf8wDgYDVR0PAQH/BAQDAgEGMAoG\n")
	TEXT("CCqGSM49BAMCA0kAMEYCIQCO+XRFE9wufRXlrh4Z9Rp7AIklZ2Iijz2/G8yGt2Ej\n")
	TEXT("vgIhANeViS/Cb+uAkyH4awazObLqEX+pcbxvXumgceoFFrV6\n")
	TEXT("-----END CERTIFICATE-----\n");

const char* const GGoodChainPem =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBzDCCAXKgAwIBAgIBAjAKBggqhkjOPQQDAjA0MTIwMAYDVQQDDClHcnBjQ29y\n"
	"ZU5naHR0cDJUZXN0cyBUTFMgbGlzdGVuZXIgdGVzdCBDQTAgFw0wMDAxMDEwMDAw\n"
	"MDBaGA8yMDk5MTIzMTIzNTk1OVowFDESMBAGA1UEAwwJMTI3LjAuMC4xMFkwEwYH\n"
	"KoZIzj0CAQYIKoZIzj0DAQcDQgAEuPFWffQ8M5N+BwWf8IO/Adq5+VvCocSksHJa\n"
	"HTjnNIg7BVZJgBOPsgODIExz2rpYu+JI+40GVrlM9rNno4sinKOBkjCBjzAMBgNV\n"
	"HRMBAf8EAjAAMA4GA1UdDwEB/wQEAwIHgDATBgNVHSUEDDAKBggrBgEFBQcDATAa\n"
	"BgNVHREEEzARhwR/AAABgglsb2NhbGhvc3QwHQYDVR0OBBYEFBvz4IPLiFx6MzND\n"
	"HNhk4kuZAV0yMB8GA1UdIwQYMBaAFLlD26dYDzfGMWhNWQagAWv+O5uaMAoGCCqG\n"
	"SM49BAMCA0gAMEUCIQDf5dh6H20JV80Thg6RnmeGlHi40AAcS2cFU3FP7N9pIwIg\n"
	"AegBdrWoofqe8qlLSUXn64mqiKxjMopY9w1Hby4OcSY=\n"
	"-----END CERTIFICATE-----\n";

const char* const GWrongHostChainPem =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIB0DCCAXegAwIBAgIBAzAKBggqhkjOPQQDAjA0MTIwMAYDVQQDDClHcnBjQ29y\n"
	"ZU5naHR0cDJUZXN0cyBUTFMgbGlzdGVuZXIgdGVzdCBDQTAgFw0wMDAxMDEwMDAw\n"
	"MDBaGA8yMDk5MTIzMTIzNTk1OVowFDESMBAGA1UEAwwJMTI3LjAuMC4xMFkwEwYH\n"
	"KoZIzj0CAQYIKoZIzj0DAQcDQgAEuPFWffQ8M5N+BwWf8IO/Adq5+VvCocSksHJa\n"
	"HTjnNIg7BVZJgBOPsgODIExz2rpYu+JI+40GVrlM9rNno4sinKOBlzCBlDAMBgNV\n"
	"HRMBAf8EAjAAMA4GA1UdDwEB/wQEAwIHgDATBgNVHSUEDDAKBggrBgEFBQcDATAf\n"
	"BgNVHREEGDAWghR3cm9uZy1ob3N0LmdycGMudGVzdDAdBgNVHQ4EFgQUG/Pgg8uI\n"
	"XHozM0Mc2GTiS5kBXTIwHwYDVR0jBBgwFoAUuUPbp1gPN8YxaE1ZBqABa/47m5ow\n"
	"CgYIKoZIzj0EAwIDRwAwRAIgU/ogw9wL9ceNMs8TKnF55cSM/7HMZNUtpllW8T/I\n"
	"4gQCIEcEIwogC6VFzdFpvHFYF6r/bUNuy/QjEiX2uerg8+DF\n"
	"-----END CERTIFICATE-----\n";

const char* const GSelfSignedPem =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBvzCCAWWgAwIBAgIUJb/ScHCLmBoiiSvzDD7fN7NwudEwCgYIKoZIzj0EAwIw\n"
	"FDESMBAGA1UEAwwJMTI3LjAuMC4xMCAXDTAwMDEwMTAwMDAwMFoYDzIwOTkxMjMx\n"
	"MjM1OTU5WjAUMRIwEAYDVQQDDAkxMjcuMC4wLjEwWTATBgcqhkjOPQIBBggqhkjO\n"
	"PQMBBwNCAAS48VZ99Dwzk34HBZ/wg78B2rn5W8KhxKSwclodOOc0iDsFVkmAE4+y\n"
	"A4MgTHPauli74kj7jQZWuUz2s2ejiyKco4GSMIGPMB0GA1UdDgQWBBQb8+CDy4hc\n"
	"ejMzQxzYZOJLmQFdMjAfBgNVHSMEGDAWgBQb8+CDy4hcejMzQxzYZOJLmQFdMjAM\n"
	"BgNVHRMBAf8EAjAAMA4GA1UdDwEB/wQEAwIHgDATBgNVHSUEDDAKBggrBgEFBQcD\n"
	"ATAaBgNVHREEEzARhwR/AAABgglsb2NhbGhvc3QwCgYIKoZIzj0EAwIDSAAwRQIg\n"
	"GEwvWXtaPXYslw7V0+/+YfaPoscJdIPbGm/YXZ7CioMCIQCZd6riN53B6qa1yDsz\n"
	"yaQoOJgySEela2nHcKm8iYMHnw==\n"
	"-----END CERTIFICATE-----\n";

const char* const GLeafKeyPem =
	"-----BEGIN PRIVATE KEY-----\n"
	"MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQgIgOUcctn4m6X8cvx\n"
	"yPI1tYGdBrDLLG6DXrg0a0FraH2hRANCAAS48VZ99Dwzk34HBZ/wg78B2rn5W8Kh\n"
	"xKSwclodOOc0iDsFVkmAE4+yA4MgTHPauli74kj7jQZWuUz2s2ejiyKc\n"
	"-----END PRIVATE KEY-----\n";

// Base64 SHA-256 of leaf.key's SubjectPublicKeyInfo (all three server certificates).
const TCHAR* const GLeafSpkiPin = TEXT("iYoRYcKuhUXC520YOSjiiQ9INei6M+h9brZPB5F0ozg=");

constexpr int32 GTls12Version = 0x0303; // TLS1_2_VERSION

struct FTlsEchoResult
{
	bool bCompleted = false;
	EGrpcStatus Status = EGrpcStatus::Unknown;
	FString Message;
	int32 Accepted = 0;
	bool bServerHandshakeComplete = false;
	int32 ServerVersion = 0;
	FString ServerError;
};

// One unary echo over TLS against a listener configured by ServerConfig. Policy carries the client trust settings.
// NumCalls echoes run one after another on the same connection; the result is the first that fails, else the last.
// StepServer, when set, replaces Server.Step() in the pump loop (it must call Step itself).
// OpenSSL is used by one thread at a time: some platforms build it without thread support (an OpenSSL built without thread support:
// its locks do nothing and its error queue and random generator are shared by all threads), and two threads in it at
// once corrupt the heap. So the server steps (and StepServer) run on the client's I/O thread, the transport thread in
// TransportThread mode, and the server is destroyed only after that thread stopped.
FTlsEchoResult RunEchoOverTls(const FTestTlsServerConfig& ServerConfig, FGrpcConnectionPolicy Policy, EGrpcThreadPolicy ThreadPolicy,
	int32 NumCalls = 1, TFunction<void(FTestTlsServer&)> StepServer = nullptr)
{
	FTlsEchoResult Out;
	FTestTlsServer Server;
	// Declared after Server, so destroyed before it: waits for the transport thread (and the client's OpenSSL teardown
	// on it) after the transport is gone, before the server frees its own OpenSSL objects.
	FTransportThreadStopCheck StopCheck;
	const bool bStarted = Server.Start(ServerConfig);
#if PLATFORM_DESKTOP
	INFO("Test TLS server: " << TCHAR_TO_UTF8(*Server.GetError()));
	REQUIRE(bStarted);
#else
	if (!bStarted)
	{
		SKIP("The loopback TLS listener cannot start on this platform: " << TCHAR_TO_UTF8(*Server.GetError()));
	}
#endif
	Server.GetGrpcServer()->SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString& /*Path*/, const FGrpcMetadata& /*Headers*/, const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
		{
			FEchoRequest Req;
			FEchoResponse Resp;
			if (RequestMessages.Num() == 1 && ParseUnframed(RequestMessages[0], Req))
			{
				Resp.Message = Req.Message;
			}
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});

	Policy.ThreadPolicy = ThreadPolicy;
	TSharedPtr<FNghttp2Transport> Transport = FNghttp2Transport::Create(Policy);
	REQUIRE(Transport->GetThreadPolicy() == ThreadPolicy);
	// TransportThread mode: the transport holds the running transport thread, so Acquire returns it.
	TSharedPtr<FGrpcTransportThread> IoThread;
	if (ThreadPolicy == EGrpcThreadPolicy::TransportThread)
	{
		IoThread = FGrpcTransportThread::Acquire();
		REQUIRE(IoThread.IsValid());
	}
	auto StepOnIoThread = [&Server, &StepServer]()
	{
		if (StepServer)
		{
			StepServer(Server);
		}
		else
		{
			Server.Step();
		}
	};
	TSharedPtr<FGrpcChannel> Channel = FGrpcChannel::CreateWithTransport(FString::Printf(TEXT("127.0.0.1:%d"), int32(Server.GetPort())), Transport.ToSharedRef());
	for (int32 Call = 0; Call < NumCalls; ++Call)
	{
		FEchoServiceStub Stub(Channel.ToSharedRef());
		FEchoRequest Request;
		Request.Message = TEXT("over tls");
		FGrpcCallOptions Options;
		Options.Deadline = FTimespan::FromSeconds(15.0);
		TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request, Options);
		Out.bCompleted = PumpUntilWallClock([&IoThread, &StepOnIoThread, &Future]()
		{
			if (IoThread.IsValid())
			{
				RunOnTransportThreadAndWait(*IoThread, StepOnIoThread);
			}
			else
			{
				StepOnIoThread();
			}
			return Future.IsReady();
		}, 30.0);
		if (Out.bCompleted)
		{
			const FGrpcResult<FEchoResponse>& Result = Future.Get();
			Out.Status = Result.GetStatus();
			Out.Message = Result.IsOk() ? Result.GetResponse().Message : Result.GetError().Message;
		}
		if (!Out.bCompleted || Out.Status != EGrpcStatus::Ok)
		{
			break;
		}
	}
	Out.Accepted = Server.GetAcceptedCount();
	Out.bServerHandshakeComplete = Server.IsHandshakeComplete();
	Out.ServerVersion = Server.GetNegotiatedVersion();
	Out.ServerError = Server.GetError();
	UE_LOGF(LogTemp, Display, "TLS listener test (%ls): status %d, message '%ls', accepted %d, server handshake %d (version 0x%x), server error '%ls'",
		ThreadPolicy == EGrpcThreadPolicy::TransportThread ? TEXT("TransportThread") : TEXT("GameThread"),
		(int32)Out.Status, *Out.Message, Out.Accepted, int32(Out.bServerHandshakeComplete), Out.ServerVersion, *Out.ServerError);
	IoThread.Reset(); // lets the transport thread stop once the transport is gone
	Channel.Reset();
	Transport.Reset();
	return Out;
}

FGrpcConnectionPolicy TrustTestCa()
{
	FGrpcConnectionPolicy Policy;
	Policy.TrustedCaCertificatesPem = GTestCaPem;
	return Policy;
}

FTestTlsServerConfig ServerWith(const char* ChainPem)
{
	FTestTlsServerConfig Config;
	Config.CertificateChainPem = ChainPem;
	Config.PrivateKeyPem = GLeafKeyPem;
	return Config;
}

// Runs Check(ThreadPolicy) in a GameThread section and a TransportThread section.
template <typename TCheck>
void ForEachThreadMode(TCheck Check)
{
	SECTION("GameThread mode")
	{
		if (!IsGameThreadModeAvailable())
		{
			SKIP("This process forces TransportThread mode");
		}
		Check(EGrpcThreadPolicy::GameThread);
	}
	SECTION("TransportThread mode")
	{
		if (!IsTransportThreadModeAvailable())
		{
			SKIP("TransportThread mode is disabled in this process");
		}
		Check(EGrpcThreadPolicy::TransportThread);
	}
}

// The test certificates are valid from 2000-01-01 (notBefore). A device whose clock is earlier (an unset RTC) fails
// every chain check, so the cases that need a valid chain skip there instead of failing.
void SkipIfClockBeforeTestCertificates()
{
	const FDateTime Now = FDateTime::UtcNow();
	if (Now < FDateTime(2000, 1, 1))
	{
		SKIP("The device clock (" << TCHAR_TO_UTF8(*Now.ToIso8601()) << ") is before the test certificates' notBefore (2000-01-01)");
	}
}

void CheckRejected(const FTlsEchoResult& Result)
{
	INFO("message: " << TCHAR_TO_UTF8(*Result.Message) << "; server error: " << TCHAR_TO_UTF8(*Result.ServerError));
	REQUIRE(Result.bCompleted);
	CHECK(Result.Accepted >= 1); // the client reached the listener: the failure is the TLS check, not the connect
	CHECK(Result.Status == EGrpcStatus::Unavailable);
}
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a certificate from a trusted CA succeeds over TLS 1.2 or later",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	SkipIfClockBeforeTestCertificates();
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		const FTlsEchoResult Result = RunEchoOverTls(ServerWith(GGoodChainPem), TrustTestCa(), Mode);
		INFO("message: " << TCHAR_TO_UTF8(*Result.Message) << "; server error: " << TCHAR_TO_UTF8(*Result.ServerError));
		REQUIRE(Result.bCompleted);
		CHECK(Result.Status == EGrpcStatus::Ok);
		CHECK(Result.Message == TEXT("over tls"));
		CHECK(Result.bServerHandshakeComplete);
		CHECK(Result.ServerVersion >= GTls12Version);
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a matching SPKI pin succeeds and a mismatched pin is Unavailable",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	SkipIfClockBeforeTestCertificates();
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		{
			FGrpcConnectionPolicy Policy = TrustTestCa();
			Policy.PinnedSpkiSha256.Add(GLeafSpkiPin);
			const FTlsEchoResult Result = RunEchoOverTls(ServerWith(GGoodChainPem), Policy, Mode);
			INFO("matching pin; message: " << TCHAR_TO_UTF8(*Result.Message));
			REQUIRE(Result.bCompleted);
			CHECK(Result.Status == EGrpcStatus::Ok);
		}
		{
			FGrpcConnectionPolicy Policy = TrustTestCa();
			Policy.PinnedSpkiSha256.Add(TEXT("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="));
			CheckRejected(RunEchoOverTls(ServerWith(GGoodChainPem), Policy, Mode));
		}
		{
			// Base64 is case-sensitive: the matching pin with every letter's case flipped is a different pin.
			FString CaseFlipped(GLeafSpkiPin);
			for (TCHAR& Char : CaseFlipped)
			{
				Char = FChar::IsUpper(Char) ? FChar::ToLower(Char) : FChar::ToUpper(Char);
			}
			REQUIRE(!CaseFlipped.Equals(GLeafSpkiPin, ESearchCase::CaseSensitive));
			FGrpcConnectionPolicy Policy = TrustTestCa();
			Policy.PinnedSpkiSha256.Add(CaseFlipped);
			INFO("case-flipped pin");
			CheckRejected(RunEchoOverTls(ServerWith(GGoodChainPem), Policy, Mode));
		}
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a certificate for another host name is Unavailable",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		CheckRejected(RunEchoOverTls(ServerWith(GWrongHostChainPem), TrustTestCa(), Mode));
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a certificate from an untrusted CA is Unavailable",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		// Self-signed for the right address; the client trusts only the engine roots and the test CA.
		CheckRejected(RunEchoOverTls(ServerWith(GSelfSignedPem), TrustTestCa(), Mode));
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a server that does not select ALPN h2 is Unavailable",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		FTestTlsServerConfig Config = ServerWith(GGoodChainPem);
		Config.bSelectH2 = false;
		const FTlsEchoResult Result = RunEchoOverTls(Config, TrustTestCa(), Mode);
		CheckRejected(Result);
		CHECK(Result.bServerHandshakeComplete); // the handshake itself succeeded: only the ALPN check failed
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a TLS 1.1-only server is Unavailable",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		FTestTlsServerConfig Config = ServerWith(GGoodChainPem);
		Config.bTls11Only = true;
		const FTlsEchoResult Result = RunEchoOverTls(Config, TrustTestCa(), Mode);
		CheckRejected(Result);
		CHECK_FALSE(Result.bServerHandshakeComplete);
	});
}

TEST_CASE("GrpcCoreNghttp2::TLS listener: a stale OpenSSL error on the I/O thread does not fail a healthy connection",
	"[GrpcCoreNghttp2][Tls][TlsListener][MustPass]")
{
	// OpenSSL 1.1.1 SSL_get_error reports SSL_ERROR_SSL for a WANT_READ / WANT_WRITE result whenever the thread's
	// error queue is not empty, so the transport must clear the queue before each SSL call. A stale error is queued
	// on the client's I/O thread after every server step, so it is there before each client handshake, read and write.
	// Three calls on one connection: the handshake and the TLS 1.3 session tickets go through the OpenSSL state
	// machine, which clears the queue itself, so only later calls are sure to reach a plain SSL_read that would block.
	// That read can fail after the response arrived, so a single connection (no reconnect) is also required.
	SkipIfClockBeforeTestCertificates();
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
	static auto PutStaleError = []() { ERR_raise(ERR_LIB_SSL, SSL_R_UNEXPECTED_MESSAGE); };
#else
	static auto PutStaleError = []() { ERR_put_error(ERR_LIB_SSL, 0, SSL_R_UNEXPECTED_MESSAGE, __FILE__, __LINE__); };
#endif
	ForEachThreadMode([](EGrpcThreadPolicy Mode)
	{
		int32 Injected = 0;
		const FTlsEchoResult Result = RunEchoOverTls(ServerWith(GGoodChainPem), TrustTestCa(), Mode, /*NumCalls*/ 3,
			[&Injected](FTestTlsServer& Server)
			{
				// Runs on the client's I/O thread (see RunEchoOverTls), which the server shares: keep the stale error away
				// from the server's own SSL calls.
				ERR_clear_error();
				Server.Step();
				PutStaleError();
				++Injected;
			});
		ERR_clear_error(); // GameThread mode (or an OpenSSL without thread support): do not leave the stale error to later tests
		INFO("message: " << TCHAR_TO_UTF8(*Result.Message) << "; server error: " << TCHAR_TO_UTF8(*Result.ServerError));
		CHECK(Injected > 0);
		REQUIRE(Result.bCompleted);
		CHECK(Result.Status == EGrpcStatus::Ok);
		CHECK(Result.Message == TEXT("over tls"));
		CHECK(Result.Accepted == 1);
	});
}
