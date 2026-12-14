// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebTestsServer.h"
#include "WebTestsTlsProxy.h"
#include "WebTestsUnixSocketServer.h"
#include "Containers/Ticker.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "HttpServerModule.h"
#include "WebSocketServerModule.h"
#include "Modules/ModuleManager.h"

#include "MainLoopSteps.inl" // AddProgramSteps and the step tables it adds

IMPLEMENT_PROGRAM_MODULE(WebTestsServer, "WebTestsServer");

DEFINE_LOG_CATEGORY_STATIC(LogWebTestsServer, Log, All);

// ---------------------------------------------------------------------------
// Deferred response queue implementation (shared with WebTestsHttpServer.cpp)
// ---------------------------------------------------------------------------
static FCriticalSection GDeferredResponsesLock;
static TArray<FDeferredResponse> GDeferredResponses;

void EnqueueDeferredResponse(FHttpResultCallback&& OnComplete, TUniquePtr<FHttpServerResponse>&& Response)
{
	FScopeLock Lock(&GDeferredResponsesLock);
	GDeferredResponses.Add({ MoveTemp(OnComplete), MoveTemp(Response) });
}

void FlushDeferredResponses()
{
	TArray<FDeferredResponse> ToFlush;
	{
		FScopeLock Lock(&GDeferredResponsesLock);
		ToFlush = MoveTemp(GDeferredResponses);
	}
	for (FDeferredResponse& Deferred : ToFlush)
	{
		Deferred.OnComplete(MoveTemp(Deferred.Response));
	}
}

int32 RunWebTestsServer(int32 ArgC, TCHAR** ArgV)
{
	using namespace UE::MainLoop;

	FContext Context(ArgC, ArgV);
	FLoop Loop(Context);
	ON_SCOPE_EXIT
	{
		LLM(FLowLevelMemTracker::Get().UpdateStatsPerFrame());
		RequestEngineExit(TEXT("Exiting"));
	};
	AddProgramSteps(Loop);
	if (!Loop.Init())
	{
		return Context.GetExitCode();
	}

	// Bind to 0.0.0.0 so remote test devices can reach the server via LAN IP
	GConfig->SetString(TEXT("HTTPServer.Listeners"), TEXT("DefaultBindAddress"), TEXT("any"), GEngineIni);

	// Tests open many short-lived connections in quick succession. With the defaults (a backlog of 16 and
	// one accept per tick) the backlog can fill up between ticks, and the OS then refuses new connections.
	GConfig->SetInt(TEXT("HTTPServer.Listeners"), TEXT("DefaultConnectionsBacklogSize"), 1024, GEngineIni);
	GConfig->SetInt(TEXT("HTTPServer.Listeners"), TEXT("DefaultMaxConnectionsAcceptPerFrame"), 256, GEngineIni);

	// The defaults are the ports clients and launchers assume. The options let a second server run next to another
	// one, which also needs -unix_socket_disable or its own -unix_socket_path=.
	uint32 HttpPort = 8000;
	uint32 WebSocketPort = 8001;
	FParse::Value(FCommandLine::Get(), TEXT("http_port="), HttpPort);
	FParse::Value(FCommandLine::Get(), TEXT("ws_port="), WebSocketPort);
	if (HttpPort == 0 || HttpPort > 65535 || WebSocketPort == 0 || WebSocketPort > 65535 || HttpPort == WebSocketPort)
	{
		UE_LOGF(LogWebTestsServer, Error, "Exiting: -http_port=%u and -ws_port=%u have to be two different ports from 1 to 65535", HttpPort, WebSocketPort);
		return 1;
	}

	// TLS test ports in front of the two servers below, see WebTestsTlsProxy.h. They start first: launchers wait for
	// the plain ports to accept connections, and generating the certificates must not delay the info route past
	// the clients' timeout. A failure leaves the plain servers running; /webtests/ssltests/info then answers 404 and
	// clients skip their TLS tests.
	const bool bTlsEnabled = !FParse::Param(FCommandLine::Get(), TEXT("ssl_disable"));
	if (bTlsEnabled)
	{
		FWebTestsTlsSettings TlsSettings;
		FParse::Value(FCommandLine::Get(), TEXT("ssl_base_port="), TlsSettings.BasePort);
		FParse::Value(FCommandLine::Get(), TEXT("ssl_ca_dir="), TlsSettings.CaDirectory, /*bShouldStopOnSeparator=*/false);

		FString SubjectAltNameList;
		if (FParse::Value(FCommandLine::Get(), TEXT("ssl_san="), SubjectAltNameList, /*bShouldStopOnSeparator=*/false))
		{
			SubjectAltNameList.ParseIntoArray(TlsSettings.ExtraSubjectAltNames, TEXT(","), true);
		}

		StartTlsProxies(TlsSettings, HttpPort, WebSocketPort);
	}

	// Also before the plain ports, so it is ready by the time launchers start the tests. The default is a short path
	// in the temp dir, as Unix socket paths are limited to about 100 bytes, named per user as the temp dir can be shared.
	if (!FParse::Param(FCommandLine::Get(), TEXT("unix_socket_disable")))
	{
		FString UnixSocketPath = FPaths::Combine(FPlatformProcess::UserTempDir(), FString::Printf(TEXT("WebTestsServer-%s.sock"), FPlatformProcess::UserName()));
		const bool bUnixSocketPathPassed = FParse::Value(FCommandLine::Get(), TEXT("unix_socket_path="), UnixSocketPath, /*bShouldStopOnSeparator=*/false);
		if (!StartUnixSocketServer(UnixSocketPath) && bUnixSocketPathPassed)
		{
			// A launcher that passes the path also passes it to the tests, which would then fail with no hint of the
			// cause. Exiting fails the launcher's startup wait instead, with the reason in this log.
			UE_LOGF(LogWebTestsServer, Error, "Exiting: could not serve the Unix socket passed with -unix_socket_path=");
			StopTlsProxies();
			return 1;
		}
	}

	StartHttpServer(HttpPort);
	StartWebSocketServer(WebSocketPort);

	uint32 DirectHttpsPort = 0;
	if (const TSharedPtr<ISslServerContext> DirectHttpsContext = GetDirectHttpsContext(DirectHttpsPort))
	{
		if (DirectHttpsPort == HttpPort || DirectHttpsPort == WebSocketPort)
		{
			// Starting it would turn the plain port into a TLS port.
			UE_LOGF(LogWebTestsServer, Error, "The direct https port %u is also a plain port, so it is not served. Pass another -ssl_base_port=", DirectHttpsPort);
			WithdrawDirectHttpsPort();
		}
		else if (!StartHttpsServer(DirectHttpsPort, DirectHttpsContext))
		{
			WithdrawDirectHttpsPort();
		}
	}

	uint32 DirectWssPort = 0;
	if (const TSharedPtr<ISslServerContext> DirectWssContext = GetDirectWssContext(DirectWssPort))
	{
		if (DirectWssPort == HttpPort || DirectWssPort == WebSocketPort)
		{
			UE_LOGF(LogWebTestsServer, Error, "The direct wss port %u is also a plain port, so it is not served. Pass another -ssl_base_port=", DirectWssPort);
			WithdrawDirectWssPort();
		}
		else if (!StartWssServer(DirectWssPort, DirectWssContext))
		{
			WithdrawDirectWssPort();
		}
	}

	const float TickInterval = 1.0f / 60.0f;
	double LastTickTime = FPlatformTime::Seconds();
	while (!IsEngineExitRequested())
	{
		FlushDeferredResponses();
		// A loop iteration takes longer than the sleep, so the measured time keeps the server's timeouts accurate.
		const double CurrentTime = FPlatformTime::Seconds();
		FTSTicker::GetCoreTicker().Tick(static_cast<float>(CurrentTime - LastTickTime));
		LastTickTime = CurrentTime;
		FPlatformProcess::SleepNoStats(TickInterval);
	}

	// Before the servers it forwards to, so no new connection reaches them while they shut down.
	StopTlsProxies();
	StopUnixSocketServer();
	FHttpServerModule::Get().StopAllListeners();
	FWebSocketServerModule::Get().StopAllServers();

	return 0;
}

#if !PLATFORM_MAC
INT32_MAIN_INT32_ARGC_TCHAR_ARGV()
{
	return RunWebTestsServer(ArgC, ArgV);
}
#endif
