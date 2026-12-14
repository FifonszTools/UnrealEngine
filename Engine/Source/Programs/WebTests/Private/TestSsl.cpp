// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "HAL/IConsoleManager.h"
#include "Http.h"
#include "IWebSocket.h"
#include "Interfaces/ISslCertificateManager.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/SourceLocation.h"
#include "Ssl.h"
#include "TestHarness.h"
#include "TestMacros/ExpectedLogs.h"
#include "WebSocketsLog.h"
#include "WebSocketsModule.h"
#include "WebTestFixtures.h"
#include "WebTestsSslBootstrap.h"

#include <exception>
#include <initializer_list>

/**
 *  SSL Tests
 *  -----------------------------------------------------------------------------------------------
 *
 *  PURPOSE:
 *
 *	Integration tests for TLS certificate validation in the Http and WebSockets clients, against the
 *  TLS ports of WebTestsServer. The server generates a test root CA and one port per scenario
 *  (valid chain, wrong host, expired, self-signed, ...). WebTestsSslBootstrap installs that root as
 *  trusted before the SSL module loads, so peer verification stays on in every test: no test uses
 *  wss+insecure, -lws-insecure, n.VerifyPeer=false or VerifyPeerSslCertificate(false).
 *
 *  Cases which need the server info skip when it is unavailable, e.g. against a server started
 *  with -ssl_disable. Refer to WebTests/README.md for how to run them.
 *
 *  -----------------------------------------------------------------------------------------------
 */

#define SSL_TAG "[SSL]"
#define WEBSOCKETS_TAG "[WebSockets]"

/**
 * Capability macros. Each one can be set by a platform extension, e.g. through PrivateDefinitions in its
 * WebTests Build.cs, once the platform has been verified manually.
 */

// True when the Http module sends requests through libcurl. WITH_CURL and WITH_CURL_LIBCURL are private
// definitions of the Http module and not visible here. CURL_ENABLE_DEBUG_CALLBACK is a public definition the
// Http module adds exactly when its backend is libcurl (not XCurl and not a native stack such as NSURLSession),
// so deriving from it follows the Http module's own backend choice, including platform overrides of its
// Build.cs, instead of duplicating that logic in WebTests.Build.cs.
#ifndef WEBTESTS_HTTP_WITH_LIBCURL
	#if defined(CURL_ENABLE_DEBUG_CALLBACK)
		#if CURL_ENABLE_DEBUG_CALLBACK
			#define WEBTESTS_HTTP_WITH_LIBCURL 1
		#else
			#define WEBTESTS_HTTP_WITH_LIBCURL 0
		#endif
	#else
		#define WEBTESTS_HTTP_WITH_LIBCURL 0
	#endif
#endif

// The Http backend trusts the roots of the SSL module, so the bootstrapped test root makes the valid chain pass.
// That needs libcurl on the OpenSSL of the SSL module, which loads those roots through its SSL context callback.
// libcurl on a platform TLS stack has no SSL module (WITH_SSL=0) and native stacks (e.g. NSURLSession) load their
// own CAs, so both default to off; see -ssl_http_test_root_in_os_store.
#ifndef WEBTESTS_SSL_HTTP_TRUSTS_TEST_ROOT
	#define WEBTESTS_SSL_HTTP_TRUSTS_TEST_ROOT (WEBTESTS_HTTP_WITH_LIBCURL && WITH_SSL)
#endif

// The Http backend checks ISslCertificateManager pinned public keys, which happens in the same libcurl callback
#ifndef WEBTESTS_SSL_HTTP_SUPPORTS_PINNING
	#define WEBTESTS_SSL_HTTP_SUPPORTS_PINNING (WEBTESTS_HTTP_WITH_LIBCURL && WITH_SSL)
#endif

// The Http backend can negotiate TLS 1.3
#ifndef WEBTESTS_SSL_HTTP_SUPPORTS_TLS13
	#define WEBTESTS_SSL_HTTP_SUPPORTS_TLS13 1
#endif

// The WebSockets backend is libwebsockets on the OpenSSL of the SSL module, which loads the roots of the SSL module.
// Other WebSockets backends (e.g. WinHttp) and libwebsockets on a platform TLS stack use their own trust store.
// WITH_SSL here is the definition of the SSL module, not of the WebSockets module: a platform which keeps the SSL
// module but runs libwebsockets on a platform TLS stack has to set this, and WEBTESTS_SSL_WSS_DATE_CHECK_RELIABLE,
// in its WebTests build rules. Where libwebsockets and WinHttp are both built, the platform's websockets manager
// picks one at startup; the wss macros describe libwebsockets, and the cases which depend on them skip when WinHttp
// was picked (see IsWssBackendLibWebSockets).
#ifndef WEBTESTS_SSL_WSS_TRUSTS_TEST_ROOT
	#define WEBTESTS_SSL_WSS_TRUSTS_TEST_ROOT (WITH_LIBWEBSOCKETS && WITH_SSL)
#endif

// The WebSockets backend checks ISslCertificateManager pinned public keys, in the libwebsockets OpenSSL verify callback
#ifndef WEBTESTS_SSL_WSS_SUPPORTS_PINNING
	#define WEBTESTS_SSL_WSS_SUPPORTS_PINNING WEBTESTS_SSL_WSS_TRUSTS_TEST_ROOT
#endif

// The WebSockets backend always checks certificate validity dates. A platform TLS stack under libwebsockets may skip
// the date check while the device clock is not synchronised, so the expired and not yet valid wss cases skip there.
#ifndef WEBTESTS_SSL_WSS_DATE_CHECK_RELIABLE
	#define WEBTESTS_SSL_WSS_DATE_CHECK_RELIABLE (!WITH_LIBWEBSOCKETS || WITH_SSL)
#endif

// Rejecting a server which offers only TLS 1.0/1.1 depends on the minimum protocol version of the TLS library
// in use, which the engine does not set. Where it is not known to be rejected, the case skips: a failed assertion
// is logged as an error even in a case marked [!mayfail], which fails the CI step.
// WEBTESTS_SSL_OPENSSL3 comes from WebTests.Build.cs.
#ifndef WEBTESTS_SSL_HTTP_REJECTS_LEGACY_TLS
	#define WEBTESTS_SSL_HTTP_REJECTS_LEGACY_TLS WEBTESTS_HTTP_WITH_LIBCURL
#endif

#ifndef WEBTESTS_SSL_WSS_REJECTS_LEGACY_TLS
	#define WEBTESTS_SSL_WSS_REJECTS_LEGACY_TLS (WITH_LIBWEBSOCKETS && WITH_SSL && WEBTESTS_SSL_OPENSSL3)
#endif

using UE::WebTests::Ssl::EScenario;
using UE::WebTests::Ssl::FSslTestEnv;
using UE::WebTests::Ssl::GetSslTestEnv;
using UE::WebTests::Ssl::IsTcpPortReachable;

namespace UE::WebTests::SslTests
{

static const TCHAR* const MockStatusOkPath = TEXT("/webtests/httptests/mock_status/200/");
static const TCHAR* const EchoPath = TEXT("/webtests/websocketstests/echo/");
static const TCHAR* const CloseOnReceiveMessagePath = TEXT("/webtests/websocketstests/close_on_receive_message/");

/** Skips the running test when the server info is unavailable */
inline void RequireSslTestEnv()
{
	const FSslTestEnv& Env = GetSslTestEnv();
	if (!Env.bAvailable)
	{
		SKIP("SSL test server info unavailable: " << TCHAR_TO_UTF8(*Env.UnavailableReason));
	}
}

/** Skips the running test when the server info or the scenario is unavailable, and fails it when the scenario port cannot be reached */
inline void RequireScenario(EScenario Scenario)
{
	RequireSslTestEnv();

	const uint32 Port = GetSslTestEnv().GetPort(Scenario);
	if (Port == 0)
	{
		SKIP("SSL test server does not provide the " << TCHAR_TO_UTF8(LexToString(Scenario)) << " scenario");
	}

	// A negative case passes on any failed request, so it would also pass if the port could not be reached at all,
	// e.g. when a firewall lets the plain ports through but not the TLS ones. Each port is probed once per run.
	static TMap<uint32, FString> ProbedPorts;
	if (!ProbedPorts.Contains(Port))
	{
		const FWebTestSettings Settings;
		FString Error;
		ProbedPorts.Add(Port, IsTcpPortReachable(Settings.WebServerIp, Port, Error) ? FString() : Error);
	}

	const FString& ProbeError = ProbedPorts.FindChecked(Port);
	if (!ProbeError.IsEmpty())
	{
		FAIL("Port of the " << TCHAR_TO_UTF8(LexToString(Scenario)) << " scenario is not reachable: " << TCHAR_TO_UTF8(*ProbeError));
	}
}

/** Skips the running test unless the Http backend trusts the test root, and fails it when the root should have been installed but was not */
inline void RequireHttpTrustsTestRoot()
{
#if WEBTESTS_SSL_HTTP_TRUSTS_TEST_ROOT
	const FSslTestEnv& Env = GetSslTestEnv();
	if (Env.bTrustUnsupported)
	{
		SKIP("SSL test root cannot be installed on this platform: " << TCHAR_TO_UTF8(*Env.TrustSetupError));
	}
	if (!Env.bTrustInstalled)
	{
		FAIL("SSL test root was not installed: " << TCHAR_TO_UTF8(*Env.TrustSetupError));
	}
#else
	const FWebTestSettings Settings;
	if (!Settings.bSslHttpTestRootInOsStore)
	{
		SKIP("Http backend uses only the OS trust store; install the SSL test root there and pass -ssl_http_test_root_in_os_store=true");
	}
#endif
}

/**
 * Whether websockets run on libwebsockets in this run. A platform which builds both libwebsockets and WinHttp picks
 * one when its websockets manager starts up, from a console variable its WebTests build rules name through
 * WEBTESTS_WSS_LIBWEBSOCKETS_SELECTOR_CVAR (a string literal; the variable is true for libwebsockets).
 */
inline bool IsWssBackendLibWebSockets()
{
#if WITH_LIBWEBSOCKETS && WITH_WINHTTPWEBSOCKETS && defined(WEBTESTS_WSS_LIBWEBSOCKETS_SELECTOR_CVAR)
	const IConsoleVariable* Selector = IConsoleManager::Get().FindConsoleVariable(TEXT(WEBTESTS_WSS_LIBWEBSOCKETS_SELECTOR_CVAR));
	return Selector == nullptr || Selector->GetBool();
#else
	return WITH_LIBWEBSOCKETS != 0;
#endif
}

/** Skips the running test when the WebSockets backend of this run is not libwebsockets, which the wss capability macros describe */
inline void RequireWssBackendLibWebSockets()
{
	if (!IsWssBackendLibWebSockets())
	{
		SKIP("WebSockets backend of this run is WinHttp, not libwebsockets");
	}
}

/** Skips the running test unless the WebSockets backend trusts the test root, and fails it when the root should have been installed but was not */
inline void RequireWssTrustsTestRoot()
{
#if WEBTESTS_SSL_WSS_TRUSTS_TEST_ROOT
	RequireWssBackendLibWebSockets();

	const FSslTestEnv& Env = GetSslTestEnv();
	if (Env.bTrustUnsupported)
	{
		SKIP("SSL test root cannot be installed on this platform: " << TCHAR_TO_UTF8(*Env.TrustSetupError));
	}
	if (!Env.bTrustInstalled)
	{
		FAIL("SSL test root was not installed: " << TCHAR_TO_UTF8(*Env.TrustSetupError));
	}
#else
	SKIP("WebSockets backend is not known to trust the SSL test root on this platform");
#endif
}

/** Skips the running test when pinning is bypassed or the server published no pins */
inline void RequirePins()
{
	if (FParse::Param(FCommandLine::Get(), TEXT("DisableSSLCertificatePinning")))
	{
		SKIP("Certificate pinning is disabled by -DisableSSLCertificatePinning");
	}

	// The pins are looked up by the domain FGenericPlatformHttp::GetUrlDomain returns, which cuts a bracketed IPv6
	// literal at its first colon, so a pin on the server address would never be checked
	const FWebTestSettings Settings;
	if (Settings.WebServerIp.Contains(TEXT(":")))
	{
		SKIP("Certificate pinning cannot be checked against an IPv6 server address");
	}

	const FSslTestEnv& Env = GetSslTestEnv();
	if (Env.Pins.Root.IsEmpty() || Env.Pins.Leaf.IsEmpty() || Env.Pins.Bogus.IsEmpty())
	{
		SKIP("SSL test server published no public key pins");
	}
}

inline void RequireHttpPinning()
{
#if WEBTESTS_SSL_HTTP_SUPPORTS_PINNING
	RequirePins();
#else
	SKIP("Http backend does not check pinned public keys on this platform");
#endif
}

inline void RequireWssPinning()
{
#if WEBTESTS_SSL_WSS_SUPPORTS_PINNING
	RequireWssBackendLibWebSockets();
	RequirePins();
#else
	SKIP("WebSockets backend does not check pinned public keys on this platform");
#endif
}

} // UE::WebTests::SslTests

/**
 * Counts the requests FSslHttpFixture::ProcessSslRequest issues and the completion callbacks which ran, and checks
 * that they agree when destroyed: the assertions of a request sit in its callback, so a callback which never runs
 * would otherwise pass the test. FSslHttpFixture derives from it ahead of FWaitUntilCompleteHttpFixture, whose
 * teardown waits for every request, and a request runs its callback before the http manager reports it completed.
 */
struct FSslRequestCompletionCount
{
	~FSslRequestCompletionCount()
	{
		// Not checked while an exception unwinds the test: the test already fails, and the count is incomplete
		if (std::uncaught_exceptions() == 0)
		{
			CHECK(CompletedRequests == ProcessedRequests);
		}
	}

	int32 ProcessedRequests = 0;
	int32 CompletedRequests = 0;
};

/**
 * Http fixture for the TLS ports of the test server.
 *
 * Tests gate on the environment before creating it, because a skip unwinds without running destructors in test code.
 */
class FSslHttpFixture : public FExpectedLogs, public FSslRequestCompletionCount, public FWaitUntilCompleteHttpFixture
{
public:
	static constexpr float RequestTimeoutSeconds = 20.0f;

	/** Processes the request with OnComplete as its completion callback, which the fixture checks has run by its teardown */
	void ProcessSslRequest(const TSharedRef<IHttpRequest>& Request, TFunction<void(FHttpRequestPtr, FHttpResponsePtr, bool)>&& OnComplete)
	{
		FSslRequestCompletionCount* CompletionCount = this;
		++CompletionCount->ProcessedRequests;
		Request->OnProcessRequestComplete().BindLambda([CompletionCount, OnComplete = MoveTemp(OnComplete)](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
		{
			++CompletionCount->CompletedRequests;
			OnComplete(HttpRequest, HttpResponse, bSucceeded);
		});
		Request->ProcessRequest();
	}

	FString ScenarioUrl(EScenario Scenario, const FString& Path = UE::WebTests::SslTests::MockStatusOkPath) const
	{
		return Settings.HttpsUrlBase(GetSslTestEnv().GetPort(Scenario)) + Path;
	}

	TSharedRef<IHttpRequest> CreateSslRequest(const FString& Url, const TCHAR* Verb = TEXT("GET"))
	{
		TSharedRef<IHttpRequest> Request = CreateRequest();
		Request->SetURL(Url);
		Request->SetVerb(Verb);
		Request->SetTimeout(RequestTimeoutSeconds);
		return Request;
	}

	/** Issues a GET which must complete with status 200 */
	void ExpectSuccess(const FString& Url)
	{
		TSharedRef<IHttpRequest> Request = CreateSslRequest(Url);
		ProcessSslRequest(Request, [](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
		{
			INFO("URL: " << TCHAR_TO_UTF8(*HttpRequest->GetURL()) << ", failure reason: " << TCHAR_TO_UTF8(LexToString(HttpRequest->GetFailureReason())));
			CHECK(bSucceeded);
			CHECK(HttpResponse.IsValid());
			if (HttpResponse.IsValid())
			{
				CHECK(HttpResponse->GetResponseCode() == 200);
			}
		});
	}

	/**
	 * Issues a GET which must fail before any HTTP response arrives.
	 * The failure reason is not checked against a specific value: how a TLS failure maps to EHttpFailureReason
	 * differs per backend and per TLS library error.
	 */
	void ExpectFailure(const FString& Url, UE::FSourceLocation Location = UE::FSourceLocation::Current())
	{
		ExpectFailedRequestLogs(Url, Location);

		TSharedRef<IHttpRequest> Request = CreateSslRequest(Url);
		ProcessSslRequest(Request, [](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
		{
			INFO("URL: " << TCHAR_TO_UTF8(*HttpRequest->GetURL()));
			CHECK_FALSE(bSucceeded);
			CHECK(HttpRequest->GetStatus() == EHttpRequestStatus::Failed);
			CHECK(HttpRequest->GetFailureReason() != EHttpFailureReason::None);
			CHECK((!HttpResponse.IsValid() || HttpResponse->GetResponseCode() == 0));
		});
	}

	/**
	 * Expects the failure of one GET to Url, which the shared http code logs as a warning, and the lines about why,
	 * which some http backends log as warnings too, each in its own words (e.g. every libcurl info message).
	 * A request which times out instead is not logged as a warning, so it does not count.
	 */
	void ExpectFailedRequestLogs(const FString& Url, UE::FSourceLocation Location = UE::FSourceLocation::Current())
	{
		ExpectLog(LogHttp, ELogVerbosity::Warning, FString::Printf(TEXT("GET %s completed with reason"), *Url), Exactly(1), EAutomationExpectedMessageFlags::Contains, Location);

		if (!bRequestFailureDetailsExpected)
		{
			bRequestFailureDetailsExpected = true;
			ExpectLog(LogHttp, ELogVerbosity::Warning, TEXT("libcurl"), AnyNumber);
			ExpectLog(LogHttp, ELogVerbosity::Warning, TEXT("Http request failed - "), AnyNumber);
			ExpectLog(LogHttp, ELogVerbosity::Warning, TEXT(", ErrorCode: 0x"), AnyNumber);
			ExpectLog(LogHttp, ELogVerbosity::Warning, TEXT(" memory stats: "), AnyNumber);
		}
	}

	/** Pins public keys for a domain until the fixture has finished all requests */
	void PinPublicKeys(const FString& Domain, const FString& Digests)
	{
		FSslModule::Get().GetCertificateManager().SetPinnedPublicKeys(Domain, Digests);
		OnExitCallback.AddLambda([Domain]()
		{
			FSslModule::Get().GetCertificateManager().SetPinnedPublicKeys(Domain, FString());
		});
	}

	/** Issues Count GETs one after the other, each one after the previous has completed */
	void ExpectSequentialSuccess(const FString& Url, int32 Count)
	{
		if (Count <= 0)
		{
			return;
		}

		TSharedRef<IHttpRequest> Request = CreateSslRequest(Url);
		ProcessSslRequest(Request, [this, Url, Count](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
		{
			INFO("remaining requests: " << Count << ", failure reason: " << TCHAR_TO_UTF8(LexToString(HttpRequest->GetFailureReason())));
			CHECK(bSucceeded);
			CHECK(HttpResponse.IsValid());
			if (HttpResponse.IsValid())
			{
				CHECK(HttpResponse->GetResponseCode() == 200);
			}
			if (bSucceeded)
			{
				ExpectSequentialSuccess(Url, Count - 1);
			}
		});
	}

private:
	bool bRequestFailureDetailsExpected = false;
};

/**
 * WebSockets fixture for the TLS ports of the test server. It owns its own module instance, and its tick loop
 * has a deadline so a connection which never resolves fails the test instead of hanging the suite.
 *
 * Tests gate on the environment before creating it, because a skip unwinds without running destructors in test code.
 */
class FSslWebSocketFixture : public FExpectedLogs
{
public:
	enum class EExpectation : uint8
	{
		/** Connects, has every message echoed back in the order sent and closes */
		EchoRoundTrip,
		/** Connects, sends one message and is closed by the server as a normal closure */
		ClosedByServer,
		/** Connects and is still open when the fixture shuts the module down */
		OpenAtShutdown,
		/** Never connects and reports a connection error */
		ConnectionError,
		/** Never connects; reporting either a connection error or a close is accepted */
		NeverConnects,
		/** Never connects; the backend may also report nothing until the deadline */
		NotConnected,
	};

	static constexpr float DeadlineSeconds = 20.0f;

	FSslWebSocketFixture()
		: OldWebSocketsVerbosity(LogWebSockets.GetVerbosity())
		, OldSslVerbosity(LogSsl.GetVerbosity())
	{
#if !UE_BUILD_SHIPPING
		CVarHttpInsecureProtocolEnabled->Set(true);
#endif

		if (Settings.bVeryVerbose)
		{
			LogWebSockets.SetVerbosity(ELogVerbosity::VeryVerbose);
			LogSsl.SetVerbosity(ELogVerbosity::VeryVerbose);
		}

		WebSocketsModule = new FWebSocketsModule();
		static_cast<IModuleInterface*>(WebSocketsModule)->StartupModule();

		DeadlineHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this](float) -> bool
		{
			// Returning false unregisters the ticker
			DeadlineHandle.Reset();
			bTimedOut = true;
			RequestQuit();
			return false;
		}), DeadlineSeconds);
	}

	~FSslWebSocketFixture()
	{
		TickRunner.RunUntilQuitRequested();

		if (DeadlineHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(DeadlineHandle);
			DeadlineHandle.Reset();
		}

		{
			INFO("URL: " << TCHAR_TO_UTF8(*Url) << ", connection error: " << TCHAR_TO_UTF8(*ConnectionErrorMessage));
			if (Expectation != EExpectation::NotConnected)
			{
				CHECK_FALSE(bTimedOut);
			}

			switch (Expectation)
			{
			case EExpectation::EchoRoundTrip:
			{
				INFO("echoes received: " << NumEchoesReceived << ", length of the message which was not the next echo: " << UnexpectedMessageLength);
				CHECK(bConnected);
				CHECK(NumEchoesReceived == MessagesToEcho.Num());
				CHECK_FALSE(bUnexpectedMessage);
				CHECK_FALSE(bConnectionError);
				break;
			}
			case EExpectation::ClosedByServer:
				CHECK(bConnected);
				CHECK(bClosed);
				// An answer makes this fixture close the connection, which would look the same from here on
				CHECK_FALSE(bUnexpectedMessage);
				CHECK(ClosedStatusCode == NormalClosureStatusCode);
				CHECK_FALSE(bConnectionError);
				break;
			case EExpectation::OpenAtShutdown:
				CHECK(bConnected);
				CHECK_FALSE(bClosed);
				CHECK_FALSE(bConnectionError);
				break;
			case EExpectation::ConnectionError:
				CHECK_FALSE(bConnected);
				CHECK(bConnectionError);
				break;
			case EExpectation::NeverConnects:
				CHECK_FALSE(bConnected);
				CHECK((bConnectionError || bClosed));
				break;
			case EExpectation::NotConnected:
				CHECK_FALSE(bConnected);
				break;
			}
		}

		if (WebSocket.IsValid())
		{
			WebSocket->OnConnected().Clear();
			WebSocket->OnConnectionError().Clear();
			WebSocket->OnClosed().Clear();
			WebSocket->OnMessage().Clear();
			WebSocket.Reset();
		}

		for (const FString& Domain : PinnedDomains)
		{
			FSslModule::Get().GetCertificateManager().SetPinnedPublicKeys(Domain, FString());
		}

		static_cast<IModuleInterface*>(WebSocketsModule)->ShutdownModule();
		delete WebSocketsModule;
		WebSocketsModule = nullptr;

		LogWebSockets.SetVerbosity(OldWebSocketsVerbosity);
		LogSsl.SetVerbosity(OldSslVerbosity);
	}

	FString ScenarioUrl(EScenario Scenario, const TCHAR* Path = UE::WebTests::SslTests::EchoPath) const
	{
		return Settings.WssUrlBase(GetSslTestEnv().GetPort(Scenario)) + Path;
	}

	/**
	 * Lines about a connection which fails, which the WebSockets backends log in their own words: libwebsockets as
	 * LogWebSockets warnings, depending on timing, and the WinHttp backend, whose upgrade request is a WinHttp http
	 * request, as LogWinHttp warnings and errors, e.g. for every rejected certificate. The LogWinHttp category belongs to the Http module, so it is named.
	 * A platform whose own TLS layer under libwebsockets logs more LogWebSockets warnings about a rejected certificate
	 * lists their texts in its WebTests build rules, as WEBTESTS_WSS_TLS_FAILURE_WARNINGS (comma separated string literals).
	 */
	void ExpectConnectionFailureLogs()
	{
		ExpectLog(LogWebSockets, ELogVerbosity::Warning, TEXT("Lws(Warning): "), AnyNumber);
		ExpectLog(LogWebSockets, ELogVerbosity::Warning, TEXT("Lws(Error): "), AnyNumber);
#if defined(WEBTESTS_WSS_TLS_FAILURE_WARNINGS)
		for (const ANSICHAR* Text : { WEBTESTS_WSS_TLS_FAILURE_WARNINGS })
		{
			ExpectLog(LogWebSockets, ELogVerbosity::Warning, FString(Text), AnyNumber);
		}
#endif
#if WITH_WINHTTPWEBSOCKETS
		ExpectLog(FName("LogWinHttp"), ELogVerbosity::Warning, TEXT("WinHttp WebSocket["), AnyNumber);
		ExpectLog(FName("LogWinHttp"), ELogVerbosity::Warning, TEXT("WinHttp Http["), AnyNumber);
		ExpectLog(FName("LogWinHttp"), ELogVerbosity::Error, TEXT(" failed due to "), AnyNumber);
#endif
	}

	/** Pins public keys for a domain until the fixture is destroyed */
	void PinPublicKeys(const FString& Domain, const FString& Digests)
	{
		FSslModule::Get().GetCertificateManager().SetPinnedPublicKeys(Domain, Digests);
		PinnedDomains.AddUnique(Domain);
	}

	/** Connects, sends one message and expects it echoed back */
	void ExpectEcho(const FString& InUrl)
	{
		ExpectEchoes(InUrl, { FString(TEXT("hi ssl websockets tests")) });
	}

	/** Connects, sends every message at once and expects each echoed back whole, in the order sent */
	void ExpectEchoes(const FString& InUrl, TArray<FString>&& Messages)
	{
		MessagesToEcho = MoveTemp(Messages);
		Start(InUrl, EExpectation::EchoRoundTrip);
	}

	/** Connects to a path where the server closes the connection once it receives a message, and expects a normal closure */
	void ExpectClosedByServer(const FString& InUrl)
	{
		Start(InUrl, EExpectation::ClosedByServer);
	}

	/** Connects and leaves the connection open for the module shutdown of the fixture teardown */
	void ExpectOpenAtShutdown(const FString& InUrl)
	{
		// libwebsockets warns about the connection the shutdown cancels, depending on timing
		ExpectConnectionFailureLogs();
		Start(InUrl, EExpectation::OpenAtShutdown);
	}

	/** Expects the connection to fail with a connection error and never connect */
	void ExpectConnectionError(const FString& InUrl)
	{
		ExpectConnectionFailureLogs();
		Start(InUrl, EExpectation::ConnectionError);
	}

	/** Expects the connection never to be established, also when the backend reports nothing until the deadline */
	void ExpectNotConnected(const FString& InUrl)
	{
		ExpectConnectionFailureLogs();
		Start(InUrl, EExpectation::NotConnected);
	}

	/** Expects the connection never to be established */
	void ExpectNeverConnects(const FString& InUrl)
	{
		ExpectConnectionFailureLogs();
		Start(InUrl, EExpectation::NeverConnects);
	}

private:
	void RequestQuit() { TickRunner.bQuitRequested = true; }

	void Start(const FString& InUrl, EExpectation InExpectation)
	{
		Url = InUrl;
		Expectation = InExpectation;
		WebSocket = WebSocketsModule->CreateWebSocket(Url);

		WebSocket->OnConnected().AddLambda([this]()
		{
			bConnected = true;
			switch (Expectation)
			{
			case EExpectation::EchoRoundTrip:
				for (const FString& Message : MessagesToEcho)
				{
					WebSocket->Send(Message);
				}
				break;
			case EExpectation::ClosedByServer:
				WebSocket->Send(TEXT("close me"));
				break;
			case EExpectation::OpenAtShutdown:
				RequestQuit();
				break;
			default:
				WebSocket->Close();
				break;
			}
		});

		WebSocket->OnMessage().AddLambda([this](const FString& Message)
		{
			if (MessagesToEcho.IsValidIndex(NumEchoesReceived) && Message == MessagesToEcho[NumEchoesReceived])
			{
				++NumEchoesReceived;
				if (NumEchoesReceived == MessagesToEcho.Num())
				{
					WebSocket->Close();
				}
			}
			else if (!bUnexpectedMessage)
			{
				bUnexpectedMessage = true;
				UnexpectedMessageLength = Message.Len();
				WebSocket->Close();
			}
		});

		WebSocket->OnClosed().AddLambda([this](int32 StatusCode, const FString& /*Reason*/, bool /*bWasClean*/)
		{
			bClosed = true;
			ClosedStatusCode = StatusCode;
			RequestQuit();
		});

		WebSocket->OnConnectionError().AddLambda([this](const FString& Error)
		{
			bConnectionError = true;
			ConnectionErrorMessage = Error;
			RequestQuit();
		});

		WebSocket->Connect();
	}

	static constexpr int32 NormalClosureStatusCode = 1000;

	FWebTestTickRunner TickRunner;
	FWebSocketsModule* WebSocketsModule = nullptr;
	TSharedPtr<IWebSocket> WebSocket;
	FTSTicker::FDelegateHandle DeadlineHandle;
	TArray<FString> PinnedDomains;
	TArray<FString> MessagesToEcho;
	FString Url;
	FString ConnectionErrorMessage;
	EExpectation Expectation = EExpectation::EchoRoundTrip;
	bool bConnected = false;
	int32 NumEchoesReceived = 0;
	int32 UnexpectedMessageLength = 0;
	int32 ClosedStatusCode = 0;
	bool bUnexpectedMessage = false;
	bool bClosed = false;
	bool bConnectionError = false;
	bool bTimedOut = false;
	ELogVerbosity::Type OldWebSocketsVerbosity;
	ELogVerbosity::Type OldSslVerbosity;

public:
	FWebTestSettings Settings;
};

using namespace UE::WebTests::SslTests;

// ------------------------------------------------------------------------------------------------
// Http
// ------------------------------------------------------------------------------------------------

/** A message which crosses a TLS port in several records, as a record carries up to 16 KB. */
static constexpr int32 LongMessageBytes = 48 * 1024;

static FString MakeLongMessage()
{
	FString Message;
	Message.Reserve(LongMessageBytes);
	for (int32 Index = 0; Index < LongMessageBytes; ++Index)
	{
		Message.AppendChar(static_cast<TCHAR>(TEXT('a') + Index % 26));
	}
	return Message;
}

/**
 * As long as MakeLongMessage(), of characters which take 2, 3 and 4 bytes on the wire. The one-byte character in front
 * shifts them, so that the pieces a receiver gets the message in end inside characters of each length.
 */
static FString MakeLongMultiByteMessage()
{
	// U+00E9, U+20AC and U+1F600 as UTF-8
	const FUTF8ToTCHAR Characters("\xC3\xA9" "\xE2\x82\xAC" "\xF0\x9F\x98\x80");
	constexpr int32 BytesPerRepeat = 2 + 3 + 4;
	FString Message;
	Message.AppendChar(TEXT('a'));
	for (int32 Index = 0; Index < LongMessageBytes / BytesPerRepeat; ++Index)
	{
		Message.Append(Characters.Get(), Characters.Length());
	}
	return Message;
}

TEST_CASE("SSL test root is loaded and peer verification is enabled", HTTP_TAG SSL_TAG)
{
#if WITH_SSL && WEBTESTS_SSL_HTTP_TRUSTS_TEST_ROOT
	RequireScenario(EScenario::SelfSigned);
	RequireHttpTrustsTestRoot();

	const FSslTestEnv& Env = GetSslTestEnv();
	CHECK(FPaths::FileExists(Env.RootPemPath));

	FString ConfiguredRootPath;
	CHECK(GConfig->GetString(TEXT("SSL"), TEXT("DebuggingCertificatePath"), ConfiguredRootPath, GEngineIni));
	CHECK(ConfiguredRootPath == Env.RootPemPath);

	// Peer verification can be turned off by config; the negative cases would prove nothing then
	bool bConfiguredVerifyPeer = true;
	if (GConfig->GetBool(TEXT("/Script/Engine.NetworkSettings"), TEXT("n.VerifyPeer"), bConfiguredVerifyPeer, GEngineIni))
	{
		CHECK(bConfiguredVerifyPeer);
	}
	if (IConsoleVariable* VerifyPeerVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("n.VerifyPeer")))
	{
		CHECK(VerifyPeerVariable->GetBool());
	}

	FSslHttpFixture Http;
	CHECK(FSslModule::Get().GetCertificateManager().HasCertificatesAvailable());

	// Verification is on only if an untrusted certificate is actually rejected
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::SelfSigned));
#else
	SKIP("Http backend does not use the root certificates of the SSL module on this platform");
#endif
}

TEST_CASE("Https request succeeds with valid certificate chain", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectSuccess(Http.ScenarioUrl(EScenario::Valid));
}

TEST_CASE("Https request to the server via loopback succeeds", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();

	const FWebTestSettings Settings;
	if (Settings.WebServerIp != TEXT("127.0.0.1"))
	{
		SKIP("Runs only against a local server, -web_server_ip=127.0.0.1");
	}

	// The valid leaf covers both: IP:127.0.0.1 for the address and DNS:localhost for the name
	FSslHttpFixture Http;
	const uint32 Port = GetSslTestEnv().GetPort(EScenario::Valid);
	Http.ExpectSuccess(FString::Printf(TEXT("https://127.0.0.1:%u%s"), Port, MockStatusOkPath));
	Http.ExpectSuccess(FString::Printf(TEXT("https://localhost:%u%s"), Port, MockStatusOkPath));
}

TEST_CASE("Https can download large body and post body", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;

	const int32 DataLength = 1024 * 1024;
	const int32 RepeatAt = 10;
	TSharedRef<IHttpRequest> DownloadRequest = Http.CreateSslRequest(Http.ScenarioUrl(EScenario::Valid, FString::Printf(TEXT("/webtests/httptests/get_data_without_chunks/%d/%d/"), DataLength, RepeatAt)));
	Http.ProcessSslRequest(DownloadRequest, [DataLength, RepeatAt](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			CHECK(HttpResponse->GetResponseCode() == 200);

			const TArray<uint8>& Content = HttpResponse->GetContent();
			CHECK(Content.Num() == DataLength);

			bool bAllMatch = true;
			for (int32 Index = 0; Index < Content.Num(); ++Index)
			{
				bAllMatch &= (Content[Index] == '0' + (Index % RepeatAt));
			}
			CHECK(bAllMatch);
		}
	});

	FString Payload;
	for (int32 Index = 0; Index < 64 * 1024; ++Index)
	{
		Payload.AppendChar(static_cast<TCHAR>(TEXT('a') + (Index % 26)));
	}

	TSharedRef<IHttpRequest> UploadRequest = Http.CreateSslRequest(Http.ScenarioUrl(EScenario::Valid, TEXT("/webtests/httptests/post_echo_body")), TEXT("POST"));
	UploadRequest->SetHeader(TEXT("Content-Type"), TEXT("text/plain"));
	UploadRequest->SetContentAsString(Payload);
	Http.ProcessSslRequest(UploadRequest, [Payload](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			CHECK(HttpResponse->GetResponseCode() == 200);
			CHECK(HttpResponse->GetContentAsString() == Payload);
		}
	});
}

TEST_CASE("Https sequential requests to the same server succeed", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectSequentialSuccess(Http.ScenarioUrl(EScenario::Valid), 5);
}

// The other cases reach the HTTP server through the scenario proxy. This one reaches a port where the HTTP server
// itself is the TLS endpoint.
TEST_CASE("Https requests to the port where the http server terminates TLS itself succeed", HTTP_TAG SSL_TAG)
{
	RequireSslTestEnv();
	RequireHttpTrustsTestRoot();

	const FWebTestSettings Settings;
	if (Settings.WebServerIp != TEXT("127.0.0.1"))
	{
		SKIP("Runs only against a local server, -web_server_ip=127.0.0.1");
	}

	// A server built before the port existed, or one that could not start it, reports none.
	const uint32 Port = GetSslTestEnv().DirectHttpsPort;
	if (Port == 0)
	{
		SKIP("SSL test server does not provide its direct https port");
	}
	const FString UrlBase = FString::Printf(TEXT("https://127.0.0.1:%u"), Port);

	FString ProbeError;
	if (!IsTcpPortReachable(Settings.WebServerIp, Port, ProbeError))
	{
		FAIL("The direct https port " << Port << " the server reports cannot be reached: " << TCHAR_TO_UTF8(*ProbeError));
	}

	FSslHttpFixture Http;
	Http.ExpectSequentialSuccess(UrlBase + MockStatusOkPath, 3);

	const int32 DataLength = 4 * 1024 * 1024;
	const int32 RepeatAt = 10;
	TSharedRef<IHttpRequest> DownloadRequest = Http.CreateSslRequest(UrlBase + FString::Printf(TEXT("/webtests/httptests/get_data_without_chunks/%d/%d/"), DataLength, RepeatAt));
	Http.ProcessSslRequest(DownloadRequest, [DataLength, RepeatAt](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			CHECK(HttpResponse->GetResponseCode() == 200);
			const TArray<uint8>& Content = HttpResponse->GetContent();
			CHECK(Content.Num() == DataLength);
			// The route repeats the digits below RepeatAt.
			bool bContentMatches = true;
			for (int32 Index = 0; Index < Content.Num(); ++Index)
			{
				bContentMatches &= Content[Index] == '0' + (Index % RepeatAt);
			}
			CHECK(bContentMatches);
		}
	});
}

// The hostname, date and missing intermediate cases need the test root trusted: otherwise every chain is rejected as
// untrusted, and the case would pass even if the backend did not check the property it is named after.
TEST_CASE("Https request fails when certificate hostname mismatches", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::WrongHost);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::WrongHost));
}

TEST_CASE("Https request fails when certificate is expired", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Expired);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::Expired));
}

TEST_CASE("Https request fails when certificate is not yet valid", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::NotYetValid);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::NotYetValid));
}

TEST_CASE("Https request fails when certificate is self-signed", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::SelfSigned);

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::SelfSigned));
}

TEST_CASE("Https request fails when certificate is issued by unknown CA", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::UntrustedCa);

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::UntrustedCa));
}

TEST_CASE("Https request fails when intermediate certificate is missing", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::MissingIntermediate);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::MissingIntermediate));
}

TEST_CASE("Https request succeeds over TLS 1.2", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Tls12Only);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectSuccess(Http.ScenarioUrl(EScenario::Tls12Only));
}

TEST_CASE("Https request succeeds over TLS 1.3", HTTP_TAG SSL_TAG)
{
#if WEBTESTS_SSL_HTTP_SUPPORTS_TLS13
	RequireScenario(EScenario::Tls13Only);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectSuccess(Http.ScenarioUrl(EScenario::Tls13Only));
#else
	SKIP("Http backend does not support TLS 1.3 on this platform");
#endif
}

TEST_CASE("Https request fails when server offers only TLS 1.0/1.1", HTTP_TAG SSL_TAG)
{
#if !WEBTESTS_SSL_HTTP_REJECTS_LEGACY_TLS
	SKIP("Http backend is not known to reject TLS 1.0/1.1 on this platform");
#endif
	RequireScenario(EScenario::LegacyTls);
	// Without a trusted root the chain alone fails the handshake, even for a backend which accepts TLS 1.0/1.1
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::LegacyTls));
}

TEST_CASE("Https request succeeds when pinned key matches chain", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();
	RequireHttpPinning();

	const FSslTestEnv& Env = GetSslTestEnv();
	FSslHttpFixture Http;
	Http.PinPublicKeys(Http.Settings.WebServerIp, Env.Pins.Root + TEXT(";") + Env.Pins.Leaf);
	Http.ExpectSuccess(Http.ScenarioUrl(EScenario::Valid));
}

TEST_CASE("Https request fails when pinned key does not match chain", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();
	RequireHttpPinning();

	const FSslTestEnv& Env = GetSslTestEnv();
	FSslHttpFixture Http;
	Http.PinPublicKeys(Http.Settings.WebServerIp, Env.Pins.Bogus);
	Http.ExpectFailure(Http.ScenarioUrl(EScenario::Valid));
}

TEST_CASE("Https request succeeds when pinned domain differs from host", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();
	RequireHttpPinning();

	const FSslTestEnv& Env = GetSslTestEnv();
	FSslHttpFixture Http;
	Http.PinPublicKeys(TEXT("wrong.webtests.invalid"), Env.Pins.Bogus);
	Http.ExpectSuccess(Http.ScenarioUrl(EScenario::Valid));
}

TEST_CASE("Https redirect to server with invalid certificate fails", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireScenario(EScenario::Expired);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;

	const FString Target = Http.ScenarioUrl(EScenario::Expired);
	const FString RedirectUrl = Http.ScenarioUrl(EScenario::Valid, FString(TEXT("/webtests/ssltests/redirect?to=")) + FGenericPlatformHttp::UrlEncode(Target));
	Http.ExpectFailedRequestLogs(RedirectUrl);

	TSharedRef<IHttpRequest> Request = Http.CreateSslRequest(RedirectUrl);
	Http.ProcessSslRequest(Request, [](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		// The redirect response itself arrived over the valid port, so a backend may report it as the response
		INFO("URL: " << TCHAR_TO_UTF8(*HttpRequest->GetURL()) << ", response code: " << (HttpResponse.IsValid() ? HttpResponse->GetResponseCode() : 0));
		CHECK_FALSE(bSucceeded);
		CHECK(HttpRequest->GetStatus() == EHttpRequestStatus::Failed);
		CHECK(HttpRequest->GetFailureReason() != EHttpFailureReason::None);
		CHECK((!HttpResponse.IsValid() || HttpResponse->GetResponseCode() != 200));
	});
}

TEST_CASE("Https redirect to server with valid certificate succeeds", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireScenario(EScenario::Tls12Only);
	RequireHttpTrustsTestRoot();

	FSslHttpFixture Http;
	const FString Target = Http.ScenarioUrl(EScenario::Tls12Only);
	const FString ExpectedPort = FString::Printf(TEXT(":%u/"), GetSslTestEnv().GetPort(EScenario::Tls12Only));

	TSharedRef<IHttpRequest> Request = Http.CreateSslRequest(Http.ScenarioUrl(EScenario::Valid, FString(TEXT("/webtests/ssltests/redirect?to=")) + FGenericPlatformHttp::UrlEncode(Target)));
	Http.ProcessSslRequest(Request, [ExpectedPort](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		INFO("failure reason: " << TCHAR_TO_UTF8(LexToString(HttpRequest->GetFailureReason())));
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			INFO("effective URL: " << TCHAR_TO_UTF8(*HttpResponse->GetEffectiveURL()));
			CHECK(HttpResponse->GetResponseCode() == 200);
			CHECK(HttpResponse->GetEffectiveURL().Contains(ExpectedPort));
		}
	});
}

TEST_CASE("Plain http request to https port fails", HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);

	FSslHttpFixture Http;
	const uint32 Port = GetSslTestEnv().GetPort(EScenario::Valid);
	Http.ExpectFailure(FString::Printf(TEXT("http://%s:%u%s"), *Http.Settings.UrlHost(), Port, MockStatusOkPath));
}

TEST_CASE("Https request to plain http port fails", HTTP_TAG SSL_TAG)
{
	RequireSslTestEnv();

	FSslHttpFixture Http;
	Http.ExpectFailure(Http.Settings.HttpsUrlBase(Http.Settings.WebServerHttpPort) + MockStatusOkPath);
}

TEST_CASE("Ssl tests redirect route rejects a target which is not an absolute http or https URL", HTTP_TAG SSL_TAG)
{
	RequireSslTestEnv();

	FSslHttpFixture Http;
	const FString RedirectUrlBase = Http.Settings.HttpUrlBase() + TEXT("/webtests/ssltests/redirect");
	const FString InvalidTargets[] = {
		FString(TEXT("javascript:alert(1)")),
		FString(TEXT("/webtests/httptests/mock_status/200/")),
		FString(TEXT("https://example.invalid/\r\nX-WebTests-Injected: 1")),
	};

	for (const FString& Target : InvalidTargets)
	{
		Http.ProcessSslRequest(Http.CreateSslRequest(RedirectUrlBase + TEXT("?to=") + FGenericPlatformHttp::UrlEncode(Target)), [](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
		{
			INFO("URL: " << TCHAR_TO_UTF8(*HttpRequest->GetURL()));
			CHECK(bSucceeded);
			CHECK(HttpResponse.IsValid());
			if (HttpResponse.IsValid())
			{
				CHECK(HttpResponse->GetResponseCode() == 400);
				CHECK(HttpResponse->GetHeader(TEXT("Location")).IsEmpty());
				CHECK(HttpResponse->GetHeader(TEXT("X-WebTests-Injected")).IsEmpty());
			}
		});
	}

	Http.ProcessSslRequest(Http.CreateSslRequest(RedirectUrlBase), [](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			CHECK(HttpResponse->GetResponseCode() == 400);
		}
	});
}

TEST_CASE("Ssl tests ca.pem route serves the root the info publishes", HTTP_TAG SSL_TAG)
{
	RequireSslTestEnv();

	FSslHttpFixture Http;
	const FString ExpectedPem = GetSslTestEnv().CaPem;
	Http.ProcessSslRequest(Http.CreateSslRequest(Http.Settings.HttpUrlBase() + TEXT("/webtests/ssltests/ca.pem")), [ExpectedPem](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded)
	{
		CHECK(bSucceeded);
		CHECK(HttpResponse.IsValid());
		if (HttpResponse.IsValid())
		{
			CHECK(HttpResponse->GetResponseCode() == 200);
			CHECK(HttpResponse->GetContentType().StartsWith(TEXT("application/x-pem-file")));
			CHECK(HttpResponse->GetContentAsString() == ExpectedPem);
		}
	});
}

// ------------------------------------------------------------------------------------------------
// WebSockets
// ------------------------------------------------------------------------------------------------

TEST_CASE("WebSockets wss connects with valid certificate chain then echoes", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEcho(WebSockets.ScenarioUrl(EScenario::Valid));
}

// The hostname, date and missing intermediate cases need the test root trusted: otherwise every chain is rejected as
// untrusted, and the case would pass even if the backend did not check the property it is named after.
TEST_CASE("WebSockets wss fails when certificate hostname mismatches", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::WrongHost);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::WrongHost));
}

TEST_CASE("WebSockets wss fails when certificate is expired", WEBSOCKETS_TAG SSL_TAG)
{
#if !WEBTESTS_SSL_WSS_DATE_CHECK_RELIABLE
	SKIP("WebSockets backend may skip the certificate date check on this platform");
#endif
	RequireScenario(EScenario::Expired);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::Expired));
}

TEST_CASE("WebSockets wss fails when certificate is not yet valid", WEBSOCKETS_TAG SSL_TAG)
{
#if !WEBTESTS_SSL_WSS_DATE_CHECK_RELIABLE
	SKIP("WebSockets backend may skip the certificate date check on this platform");
#endif
	RequireScenario(EScenario::NotYetValid);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::NotYetValid));
}

TEST_CASE("WebSockets wss fails when certificate is self-signed", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::SelfSigned);

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::SelfSigned));
}

TEST_CASE("WebSockets wss fails when certificate is issued by unknown CA", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::UntrustedCa);

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::UntrustedCa));
}

TEST_CASE("WebSockets wss fails when intermediate certificate is missing", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::MissingIntermediate);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::MissingIntermediate));
}

TEST_CASE("WebSockets wss connects over TLS 1.3", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Tls13Only);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEcho(WebSockets.ScenarioUrl(EScenario::Tls13Only));
}

TEST_CASE("WebSockets wss connects over TLS 1.2", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Tls12Only);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEcho(WebSockets.ScenarioUrl(EScenario::Tls12Only));
}

TEST_CASE("WebSockets wss echoes several messages in order on one connection", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	TArray<FString> Messages;
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Messages.Add(FString::Printf(TEXT("wss message %d"), Index));
	}

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEchoes(WebSockets.ScenarioUrl(EScenario::Valid), MoveTemp(Messages));
}

TEST_CASE("WebSockets wss echoes a message larger than one TLS record", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	// A TLS record carries up to 16 KB, so the message crosses the TLS port in several records each way
	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEchoes(WebSockets.ScenarioUrl(EScenario::Valid), { MakeLongMessage() });
}

TEST_CASE("WebSockets wss echoes a large message of characters which take several bytes", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEchoes(WebSockets.ScenarioUrl(EScenario::Valid), { MakeLongMultiByteMessage() });
}

TEST_CASE("WebSockets wss can be closed by server", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectClosedByServer(WebSockets.ScenarioUrl(EScenario::Valid, CloseOnReceiveMessagePath));
}

TEST_CASE("WebSockets module can shut down while a wss connection is open", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectOpenAtShutdown(WebSockets.ScenarioUrl(EScenario::Valid));
}

// Both requests run through the same TLS port at once, each on the TLS setup of its own module
TEST_CASE("WebSockets wss and https request to the same port succeed together", WEBSOCKETS_TAG HTTP_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireHttpTrustsTestRoot();
	RequireWssTrustsTestRoot();

	FSslHttpFixture Http;
	FSslWebSocketFixture WebSockets;
	Http.ExpectSequentialSuccess(Http.ScenarioUrl(EScenario::Valid), 5);
	WebSockets.ExpectEcho(WebSockets.ScenarioUrl(EScenario::Valid));
}

// The libwebsockets backend does not always report a failed handshake on this port: it can keep the connection
// pending until the deadline instead, and a connection left pending that way can disturb the cases after it. The
// case is hidden and kept out of the [WebSockets] and [SSL] runs: run it with "[SslDiagnostics]".
TEST_CASE("WebSockets wss fails when server offers only TLS 1.0/1.1", "[.][SslDiagnostics]")
{
#if !WEBTESTS_SSL_WSS_REJECTS_LEGACY_TLS
	SKIP("WebSockets backend is not known to reject TLS 1.0/1.1 on this platform");
#endif
	RequireScenario(EScenario::LegacyTls);
	// Without a trusted root the chain alone fails the handshake, even for a backend which accepts TLS 1.0/1.1
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectNotConnected(WebSockets.ScenarioUrl(EScenario::LegacyTls));
}

TEST_CASE("WebSockets wss succeeds when pinned key matches chain", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();
	RequireWssPinning();

	const FSslTestEnv& Env = GetSslTestEnv();
	FSslWebSocketFixture WebSockets;
	WebSockets.PinPublicKeys(WebSockets.Settings.WebServerIp, Env.Pins.Root + TEXT(";") + Env.Pins.Leaf);
	WebSockets.ExpectEcho(WebSockets.ScenarioUrl(EScenario::Valid));
}

TEST_CASE("WebSockets wss fails when pinned key does not match chain", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);
	RequireWssTrustsTestRoot();
	RequireWssPinning();

	const FSslTestEnv& Env = GetSslTestEnv();
	FSslWebSocketFixture WebSockets;
	WebSockets.PinPublicKeys(WebSockets.Settings.WebServerIp, Env.Pins.Bogus);
	WebSockets.ExpectConnectionError(WebSockets.ScenarioUrl(EScenario::Valid));
}

// The plain server answers the TLS ClientHello with plaintext right away. The libwebsockets backend reports neither a
// connection error nor a close for that and keeps the connection pending until the fixture deadline, so the case
// is hidden and kept out of the [WebSockets] and [SSL] runs: run it with "[SslDiagnostics]" to check that behaviour.
TEST_CASE("WebSockets wss to plain ws port fails", "[.][SslDiagnostics][!mayfail]")
{
	RequireSslTestEnv();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectConnectionError(WebSockets.Settings.WssUrlBase(WebSockets.Settings.WebServerWsPort) + EchoPath);
}

/**
 * Skips the running test unless the server provides a port where its WebSocket server terminates TLS itself, fails it
 * when that port cannot be reached, and returns the port. The other wss cases reach the WebSocket server through the
 * scenario proxy.
 */
static uint32 RequireDirectWssPort()
{
	RequireSslTestEnv();

	const FWebTestSettings Settings;
	if (Settings.WebServerIp != TEXT("127.0.0.1"))
	{
		SKIP("Runs only against a local server, -web_server_ip=127.0.0.1");
	}

	// A server built before the port existed, or one that could not start it, reports none.
	const uint32 Port = GetSslTestEnv().DirectWssPort;
	if (Port == 0)
	{
		SKIP("SSL test server does not provide its direct wss port");
	}

	FString ProbeError;
	if (!IsTcpPortReachable(Settings.WebServerIp, Port, ProbeError))
	{
		FAIL("The direct wss port " << Port << " the server reports cannot be reached: " << TCHAR_TO_UTF8(*ProbeError));
	}
	return Port;
}

TEST_CASE("WebSockets wss to the port where the websocket server terminates TLS itself echoes messages", WEBSOCKETS_TAG SSL_TAG)
{
	const uint32 Port = RequireDirectWssPort();
	RequireWssTrustsTestRoot();

	// The long message crosses the port in several TLS records each way
	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEchoes(WebSockets.Settings.WssUrlBase(Port) + EchoPath, { FString(TEXT("first")), MakeLongMessage(), FString(TEXT("last")) });
}

TEST_CASE("WebSockets wss to the port where the websocket server terminates TLS itself echoes a large message of characters which take several bytes", WEBSOCKETS_TAG SSL_TAG)
{
	const uint32 Port = RequireDirectWssPort();
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectEchoes(WebSockets.Settings.WssUrlBase(Port) + EchoPath, { MakeLongMultiByteMessage() });
}

TEST_CASE("WebSockets wss to the port where the websocket server terminates TLS itself can be closed by server", WEBSOCKETS_TAG SSL_TAG)
{
	const uint32 Port = RequireDirectWssPort();
	RequireWssTrustsTestRoot();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectClosedByServer(WebSockets.Settings.WssUrlBase(Port) + CloseOnReceiveMessagePath);
}

TEST_CASE("WebSockets ws to the port where the websocket server terminates TLS itself fails", WEBSOCKETS_TAG SSL_TAG)
{
	const uint32 Port = RequireDirectWssPort();

	FSslWebSocketFixture WebSockets;
	WebSockets.ExpectNeverConnects(FString::Printf(TEXT("ws://%s:%u%s"), *WebSockets.Settings.UrlHost(), Port, EchoPath));
}

TEST_CASE("WebSockets ws to wss port fails", WEBSOCKETS_TAG SSL_TAG)
{
	RequireScenario(EScenario::Valid);

	FSslWebSocketFixture WebSockets;
	const uint32 Port = GetSslTestEnv().GetPort(EScenario::Valid);
	WebSockets.ExpectNeverConnects(FString::Printf(TEXT("ws://%s:%u%s"), *WebSockets.Settings.UrlHost(), Port, EchoPath));
}
