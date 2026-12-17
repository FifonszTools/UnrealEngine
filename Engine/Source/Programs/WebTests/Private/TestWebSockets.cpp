// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "CoreMinimal.h"
#include "Containers/BackgroundableTicker.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Http.h"
#include "Misc/CommandLine.h"
#include "Misc/SourceLocation.h"
#include "WebSocketsLog.h"
#include "WebSocketsModule.h"
#include "IWebSocket.h"
#include "TestHarness.h"
#include "TestMacros/ExpectedLogs.h"
#include "WebTestFixtures.h"

/**
 *  WebSockets Tests
 *  -----------------------------------------------------------------------------------------------
 *
 *  PURPOSE:
 *
 *	Integration Tests to make sure all kinds of WebSockets client features in C++ work well on different platforms,
 *  including but not limited to error handing, retrying, threading, SSL and profiling.
 * 
 *  -----------------------------------------------------------------------------------------------
 */

#define WEBSOCKETS_TAG "[WebSockets]"

class FWebSocketsModuleTestFixture
{
public:
	FWebSocketsModuleTestFixture()
		: OldVerbosity(LogWebSockets.GetVerbosity())
	{
#if !UE_BUILD_SHIPPING
		CVarHttpInsecureProtocolEnabled->Set(true);
#endif

		if (Settings.bVeryVerbose)
		{
			LogWebSockets.SetVerbosity(ELogVerbosity::VeryVerbose);
		}

		WebSocketsModule = new FWebSocketsModule();
		IModuleInterface* Module = WebSocketsModule;
		Module->StartupModule();
	}

	virtual ~FWebSocketsModuleTestFixture()
	{
		if (WebSocketsModule != nullptr)
		{
			IModuleInterface* WebSocketsModuleInterface = WebSocketsModule;
			WebSocketsModuleInterface->ShutdownModule();
			delete WebSocketsModuleInterface;
		}

		if (OldVerbosity != LogWebSockets.GetVerbosity())
		{
			LogWebSockets.SetVerbosity(OldVerbosity);
		}
	}

	const FString UrlWithInvalidPortToTestConnectTimeout() const { return FString::Format(TEXT("ws://{0}:{1}"), { *Settings.WebServerIp, 8765 }); }
	const FString UrlWebSocketsTests() const { return Settings.UrlWebSocketsTests(); }

	FWebTestSettings Settings;
	FWebSocketsModule* WebSocketsModule;
	ELogVerbosity::Type OldVerbosity;
};

class FRunUntilQuitRequestedFixture : public FWebSocketsModuleTestFixture
{
public:
	FRunUntilQuitRequestedFixture()
	{
	}

	~FRunUntilQuitRequestedFixture()
	{
		TickRunner.RunUntilQuitRequested();
	}

	void RequestQuit()          { TickRunner.bQuitRequested = true; }
	void SetSucceeded()         { TickRunner.bSucceeded = true; }
	bool HasSucceeded() const   { return TickRunner.bSucceeded; }

	FWebTestTickRunner TickRunner;
};

/**
 * Holds the log lines a test expects until its fixture has been destroyed: the fixture teardown runs the test until it
 * quits and shuts the websockets module down, which logs too. Use it through TExpectWebSocketsLogs.
 */
class FExpectedWebSocketsLogs : public FExpectedLogs
{
public:
	/** Expects LogWebSockets warnings whose message contains Text. A count which does not agree is reported at Location. */
	void ExpectWarning(const TCHAR* Text, FExpectedLogCount Count = FExpectedLogCount::Exactly(1), UE::FSourceLocation Location = UE::FSourceLocation::Current())
	{
		ExpectLog(LogWebSockets, ELogVerbosity::Warning, Text, Count, EAutomationExpectedMessageFlags::Contains, Location);
	}

	/** Warnings and errors of libwebsockets itself, which it logs depending on timing, as LogWebSockets warnings */
	void ExpectLibWebSocketsWarnings()
	{
		ExpectWarning(TEXT("Lws(Warning): "), AnyNumber);
		ExpectWarning(TEXT("Lws(Error): "), AnyNumber);
	}
};

/** Fixture which can expect log lines, destroyed after FixtureType so the lines logged by its teardown are expected too */
template <typename FixtureType>
class TExpectWebSocketsLogs : public FExpectedWebSocketsLogs, public FixtureType
{
};

TEST_CASE_METHOD(FRunUntilQuitRequestedFixture, "WebSockets can connect then send and receive message", WEBSOCKETS_TAG)
{
	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/echo/"), { *UrlWebSocketsTests() }));

	WebSocket->OnConnected().AddLambda([this, WebSocket](){
		WebSocket->Send(TEXT("hi websockets tests"));
	});

	WebSocket->OnMessage().AddLambda([this, WebSocket](const FString& MessageString) {
		CHECK(MessageString == TEXT("hi websockets tests"));
		WebSocket->Close();
		SetSucceeded();
	});

	WebSocket->OnClosed().AddLambda([this, WebSocket](int32 /* StatusCode */, const FString& /* Reason */, bool /* bWasClean */){
		CHECK(HasSucceeded());
		RequestQuit();
	});

	WebSocket->OnConnectionError().AddLambda([this, WebSocket](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

TEST_CASE_METHOD(FRunUntilQuitRequestedFixture, "WebSockets can be closed by server", WEBSOCKETS_TAG)
{
	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/close_on_receive_message/"), { *UrlWebSocketsTests() }));

	WebSocket->OnConnected().AddLambda([this, WebSocket](){
		WebSocket->Send(TEXT("close me"));
	});

	WebSocket->OnClosed().AddLambda([this, WebSocket](int32 StatusCode, const FString& /* Reason */, bool /* bWasClean */){
		CHECK(StatusCode == 1000); // 1000 means default normal closure
		RequestQuit();
	});

	WebSocket->OnConnectionError().AddLambda([this, WebSocket](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

TEST_CASE_METHOD(TExpectWebSocketsLogs<FRunUntilQuitRequestedFixture>, "WebSockets module can shut down when there are still websockets connections", WEBSOCKETS_TAG)
{
	ExpectLibWebSocketsWarnings();

	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/echo/"), { *UrlWebSocketsTests() }));

	WebSocket->OnConnected().AddLambda([this, WebSocket](){
		RequestQuit();
	});

	WebSocket->OnConnectionError().AddLambda([this, WebSocket](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

class FConnectWhenShutdownFixture : public FRunUntilQuitRequestedFixture
{
public:
	FConnectWhenShutdownFixture()
	{
		WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/echo/"), { *UrlWebSocketsTests() }));
	}

	~FConnectWhenShutdownFixture()
	{
		// Waiting until closed, then the Connect call can actually launch without early return
		TickRunner.RunUntilQuitRequested();

		WebSocket->Connect();
	}

	TSharedPtr<IWebSocket> WebSocket;
};

TEST_CASE_METHOD(TExpectWebSocketsLogs<FConnectWhenShutdownFixture>, "WebSockets can call connect when shutdown", WEBSOCKETS_TAG)
{
	// The fixture teardown connects the closed websocket again, and the module shutdown which follows cancels that
	// connection. WinHttp warns about it in several ways, depending on how far the connection got.
	ExpectWarning(TEXT("WinHttp WebSocket["), AnyNumber);
	ExpectLibWebSocketsWarnings();

	WebSocket->OnConnected().AddLambda([this](){
		WebSocket->Send(TEXT("hi websockets tests"));
	});

	WebSocket->OnMessage().AddLambda([this](const FString& MessageString) {
		CHECK(MessageString == TEXT("hi websockets tests"));
		WebSocket->Close();
		SetSucceeded();
	});

	WebSocket->OnClosed().AddLambda([this](int32 /* StatusCode */, const FString& /* Reason */, bool /* bWasClean */){
		CHECK(HasSucceeded());
		RequestQuit();
	});

	WebSocket->OnConnectionError().AddLambda([this](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

// Fixture that starts FWebSocketsModule first, then FHttpModule after, verifying the two can coexist
// without double-initializing or double-finalizing the underlying SSL library.
class FHttpAndWebSocketsFixture : public FRunUntilQuitRequestedFixture
{
public:
	FHttpAndWebSocketsFixture()
	{
		HttpModule = new FHttpModule();
		static_cast<IModuleInterface*>(HttpModule)->StartupModule();
	}

	~FHttpAndWebSocketsFixture()
	{
		// Run the tick loop here (before shutting down HttpModule) so all in-flight requests finish.
		// bQuitRequested may already be true if the loop ran earlier; RunUntilQuitRequested exits immediately in that case.
		TickRunner.RunUntilQuitRequested();

		if (HttpModule != nullptr)
		{
			static_cast<IModuleInterface*>(HttpModule)->ShutdownModule();
			delete HttpModule;
			HttpModule = nullptr;
		}
	}

	FHttpModule* HttpModule = nullptr;
};

TEST_CASE_METHOD(FHttpAndWebSocketsFixture, "WebSockets works correctly when HttpModule is also loaded", WEBSOCKETS_TAG)
{
	// Both a WebSocket echo and an HTTP GET must complete before the test passes.
	auto bHttpDone = MakeShared<bool>(false);
	auto bWsDone = MakeShared<bool>(false);

	auto TryFinish = [this, bHttpDone, bWsDone]()
	{
		if (*bHttpDone && *bWsDone)
		{
			CHECK(HasSucceeded());
			RequestQuit();
		}
	};

	// Fire an HTTP request via FHttpModule while WebSockets is also active.
	TSharedRef<IHttpRequest> HttpRequest = HttpModule->CreateRequest();
	HttpRequest->SetURL(FString::Format(TEXT("{0}/methods"), { *Settings.UrlHttpTests() }));
	HttpRequest->SetVerb(TEXT("GET"));
	HttpRequest->OnProcessRequestComplete().BindLambda([bHttpDone, TryFinish](FHttpRequestPtr /* Request */, FHttpResponsePtr /* Response */, bool bProcessedSuccessfully)
	{
		CHECK(bProcessedSuccessfully);
		*bHttpDone = true;
		TryFinish();
	});
	HttpRequest->ProcessRequest();

	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/echo/"), { *UrlWebSocketsTests() }));

	WebSocket->OnConnected().AddLambda([this, WebSocket](){
		WebSocket->Send(TEXT("hi http+websockets coexistence test"));
	});

	WebSocket->OnMessage().AddLambda([this, WebSocket](const FString& MessageString) {
		CHECK(MessageString == TEXT("hi http+websockets coexistence test"));
		WebSocket->Close();
		SetSucceeded();
	});

	WebSocket->OnClosed().AddLambda([bWsDone, TryFinish](int32 /* StatusCode */, const FString& /* Reason */, bool /* bWasClean */){
		*bWsDone = true;
		TryFinish();
	});

	WebSocket->OnConnectionError().AddLambda([this](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

// Fixture that starts FHttpModule first, then FWebSocketsModule after, verifying the two can coexist
// regardless of initialization order.
class FHttpFirstThenWebSocketsFixture
{
public:
	FHttpFirstThenWebSocketsFixture()
		: OldVerbosity(LogWebSockets.GetVerbosity())
	{
#if !UE_BUILD_SHIPPING
		CVarHttpInsecureProtocolEnabled->Set(true);
#endif

		// Http starts first — this is the key difference from FHttpAndWebSocketsFixture.
		HttpModule = new FHttpModule();
		static_cast<IModuleInterface*>(HttpModule)->StartupModule();

		// WebSockets starts second.
		WebSocketsModule = new FWebSocketsModule();
		static_cast<IModuleInterface*>(WebSocketsModule)->StartupModule();
	}

	~FHttpFirstThenWebSocketsFixture()
	{
		TickRunner.RunUntilQuitRequested();

		// WebSockets shuts down first.
		static_cast<IModuleInterface*>(WebSocketsModule)->ShutdownModule();
		delete WebSocketsModule;
		WebSocketsModule = nullptr;

		// Http shuts down last.
		static_cast<IModuleInterface*>(HttpModule)->ShutdownModule();
		delete HttpModule;
		HttpModule = nullptr;

		if (OldVerbosity != LogWebSockets.GetVerbosity())
		{
			LogWebSockets.SetVerbosity(OldVerbosity);
		}
	}

	const FString UrlWebSocketsTests() const { return Settings.UrlWebSocketsTests(); }

	void RequestQuit()          { TickRunner.bQuitRequested = true; }
	void SetSucceeded()         { TickRunner.bSucceeded = true; }
	bool HasSucceeded() const   { return TickRunner.bSucceeded; }

	FWebTestTickRunner TickRunner;
	FWebTestSettings Settings;
	FHttpModule* HttpModule = nullptr;
	FWebSocketsModule* WebSocketsModule = nullptr;
	ELogVerbosity::Type OldVerbosity;
};

TEST_CASE_METHOD(FHttpFirstThenWebSocketsFixture, "WebSockets works correctly when HttpModule is loaded first", "Exclude")
{
	// Both a WebSocket echo and an HTTP GET must complete before the test passes.
	auto bHttpDone = MakeShared<bool>(false);
	auto bWsDone = MakeShared<bool>(false);

	auto TryFinish = [this, bHttpDone, bWsDone]()
	{
		if (*bHttpDone && *bWsDone)
		{
			CHECK(HasSucceeded());
			RequestQuit();
		}
	};

	// Fire an HTTP request via FHttpModule while WebSockets is also active.
	TSharedRef<IHttpRequest> HttpRequest = HttpModule->CreateRequest();
	HttpRequest->SetURL(FString::Format(TEXT("{0}/methods"), { *Settings.UrlHttpTests() }));
	HttpRequest->SetVerb(TEXT("GET"));
	HttpRequest->OnProcessRequestComplete().BindLambda([bHttpDone, TryFinish](FHttpRequestPtr /* Request */, FHttpResponsePtr /* Response */, bool bProcessedSuccessfully)
	{
		CHECK(bProcessedSuccessfully);
		*bHttpDone = true;
		TryFinish();
	});
	HttpRequest->ProcessRequest();

	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(FString::Format(TEXT("{0}/echo/"), { *UrlWebSocketsTests() }));

	WebSocket->OnConnected().AddLambda([this, WebSocket](){
		WebSocket->Send(TEXT("hi http-first websockets coexistence test"));
	});

	WebSocket->OnMessage().AddLambda([this, WebSocket](const FString& MessageString) {
		CHECK(MessageString == TEXT("hi http-first websockets coexistence test"));
		WebSocket->Close();
		SetSucceeded();
	});

	WebSocket->OnClosed().AddLambda([bWsDone, TryFinish](int32 /* StatusCode */, const FString& /* Reason */, bool /* bWasClean */){
		*bWsDone = true;
		TryFinish();
	});

	WebSocket->OnConnectionError().AddLambda([this](const FString& /* Error */){
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}

TEST_CASE_METHOD(FRunUntilQuitRequestedFixture, "WebSockets can connect over TLS then send and receive message", WEBSOCKETS_TAG "[SSL]")
{
	// The local WebTests server only speaks plain ws://, so this is the one test that
	// reaches libwebsockets' TLS backend and the SSL_CTX that FSslManager builds -
	// the path a shipping client actually uses. Nothing in-tree serves wss://, so it
	// talks to a public third-party echo service. That needs internet access, and the
	// service is outside our control: if this starts failing or proves unstable for
	// reasons unrelated to the engine, replace it with an echo endpoint of our own
	// (ideally by teaching WebTestsServer to serve wss://) rather than disabling
	// the test.
	FString Url = TEXT("wss://ws.postman-echo.com/raw");

	const FString SentMessage = TEXT("hi secure websockets tests");
	TSharedPtr<IWebSocket> WebSocket = WebSocketsModule->CreateWebSocket(Url);

	// RunUntilQuitRequested() ticks until a delegate asks it to stop and has no
	// timeout of its own. That is fine against the local server, which always
	// answers or refuses immediately, but a connection to the public internet can
	// simply hang - so give this test its own deadline and fail rather than wedge
	// the whole suite. The handle is cleared on every terminal path because the
	// delegate captures the fixture, which dies as soon as the run loop exits.
	TSharedRef<FTSTicker::FDelegateHandle> TimeoutHandle = MakeShared<FTSTicker::FDelegateHandle>();
	auto ClearTimeout = [TimeoutHandle]()
	{
		if (TimeoutHandle->IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(*TimeoutHandle);
			TimeoutHandle->Reset();
		}
	};

	*TimeoutHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[this, TimeoutHandle](float) -> bool
		{
			TimeoutHandle->Reset(); // returning false below unregisters us
			UNSCOPED_INFO("timed out waiting for the wss round trip");
			CHECK(false);
			RequestQuit();
			return false;
		}), 30.0f);

	WebSocket->OnConnected().AddLambda([WebSocket, SentMessage](){
		WebSocket->Send(SentMessage);
	});

	WebSocket->OnMessage().AddLambda([this, WebSocket, SentMessage, ClearTimeout](const FString& MessageString) {
		// Some echo services greet before echoing (echo.websocket.org sends
		// "Request served by ..."), so wait for our own payload rather than
		// asserting on the first frame.
		if (MessageString != SentMessage)
		{
			return;
		}
		// Deliberately not clearing the deadline here. Close() only starts the
		// closing handshake, and nothing quits the tick loop until OnClosed or
		// OnConnectionError fires - so if the peer never completes the handshake,
		// cancelling the deadline now would hang the whole suite.
		WebSocket->Close();
		SetSucceeded();
	});

	WebSocket->OnClosed().AddLambda([this, ClearTimeout](int32 /* StatusCode */, const FString& /* Reason */, bool /* bWasClean */){
		ClearTimeout();
		CHECK(HasSucceeded());
		RequestQuit();
	});

	WebSocket->OnConnectionError().AddLambda([this, ClearTimeout](const FString& Error){
		ClearTimeout();
		UNSCOPED_INFO("wss connection error: " << TCHAR_TO_UTF8(*Error));
		CHECK(false);
		RequestQuit();
	});

	WebSocket->Connect();
}
