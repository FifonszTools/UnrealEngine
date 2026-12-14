// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebTestsSslBootstrap.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "IPAddress.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "WebTestFixtures.h"

DEFINE_LOG_CATEGORY_STATIC(LogWebTestsSsl, Log, All);

// Set to 1 by a platform whose certificate manager uses its fallback roots only when the certificate files gave none,
// see InstallTestRoot()
#ifndef WEBTESTS_SSL_TEST_ROOT_NEEDS_READABLE_BUNDLE
	#define WEBTESTS_SSL_TEST_ROOT_NEEDS_READABLE_BUNDLE 0
#endif

namespace UE::WebTests::Ssl
{

namespace Private
{

/** Connect timeout for the info request */
static constexpr double InfoConnectTimeoutSeconds = 2.0;

/** Total timeout for the info request, including the connect */
static constexpr double InfoTotalTimeoutSeconds = 5.0;

/**
 * How long the info request keeps retrying its connect. The bootstrap runs right at startup, when the network of some
 * platforms is not up yet, and before the Http module, whose first request waits for it (http.NetworkReadyWaitSeconds).
 */
static constexpr double InfoNetworkReadyWaitSeconds = 10.0;

/** Pause between two connect attempts of the info request */
static constexpr double InfoConnectRetryIntervalSeconds = 0.5;

/** Upper bound for the info response; the JSON holds one PEM certificate and a few short fields */
static constexpr int32 InfoMaxResponseBytes = 256 * 1024;

static const TCHAR* const InfoPath = TEXT("/webtests/ssltests/info");

static FSslTestEnv GSslTestEnv;

/** Set once the bootstrap has run with the config system available */
static bool bBootstrapDone = false;

/**
 * Opens a TCP connection to Host:Port, trying each resolved address in turn, so a host name which resolves to an
 * address the server does not listen on (e.g. ::1 for an IPv4 only listener) still connects through the others.
 */
static FUniqueSocket ConnectTcp(const FString& Host, uint32 Port, double TimeoutSeconds, FString& OutError)
{
	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (SocketSubsystem == nullptr)
	{
		OutError = TEXT("no socket subsystem");
		return FUniqueSocket();
	}

	FAddressInfoResult AddressInfo = SocketSubsystem->GetAddressInfo(*Host, *FString::Printf(TEXT("%u"), Port), EAddressInfoFlags::Default, NAME_None, SOCKTYPE_Streaming);
	if (AddressInfo.ReturnCode != SE_NO_ERROR || AddressInfo.Results.IsEmpty())
	{
		OutError = FString::Printf(TEXT("could not resolve %s"), *Host);
		return FUniqueSocket();
	}

	TArray<FString> FailedAddresses;
	for (const FAddressInfoResultData& Result : AddressInfo.Results)
	{
		TSharedRef<FInternetAddr> Address = Result.Address;
		Address->SetPort(static_cast<int32>(Port));

		FUniqueSocket Socket = SocketSubsystem->CreateUniqueSocket(NAME_Stream, TEXT("WebTests SSL"), Address->GetProtocolType());
		if (!Socket)
		{
			FailedAddresses.Add(Address->ToString(true) + TEXT(" (no socket)"));
			continue;
		}

		// Non-blocking connect, so an unreachable host costs the timeout instead of the OS default
		Socket->SetNonBlocking(true);
		Socket->Connect(*Address);
		const bool bWritable = Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::FromSeconds(TimeoutSeconds));
		if (bWritable && Socket->GetConnectionState() == SCS_Connected)
		{
			// A refused connect also makes the socket writable, and some socket implementations report no error state
			// for it. Peeking returns the pending connect error then, and only "would block" or data when connected.
			uint8 PeekByte = 0;
			int32 BytesPeeked = 0;
			if (Socket->Recv(&PeekByte, 1, BytesPeeked, ESocketReceiveFlags::Peek))
			{
				return Socket;
			}
		}

		FailedAddresses.Add(FString::Printf(TEXT("%s (%s)"), *Address->ToString(true),
			bWritable ? SocketSubsystem->GetSocketError(SocketSubsystem->GetLastErrorCode()) : TEXT("timed out")));
	}

	OutError = FString::Printf(TEXT("could not connect to %s"), *FString::Join(FailedAddresses, TEXT(", ")));
	return FUniqueSocket();
}

/** Sends a GET request over a plain TCP socket and returns the body of a 200 response */
static bool FetchHttpBody(const FString& Host, uint32 Port, const FString& Path, FString& OutBody, FString& OutError)
{
	const double FirstAttemptTime = FPlatformTime::Seconds();
	const double RetryDeadline = FirstAttemptTime + InfoNetworkReadyWaitSeconds;
	FUniqueSocket Socket;
	int32 Attempts = 0;
	for (;;)
	{
		const double AttemptTime = FPlatformTime::Seconds();
		++Attempts;
		Socket = ConnectTcp(Host, Port, FMath::Min(InfoConnectTimeoutSeconds, FMath::Max(RetryDeadline - AttemptTime, 0.1)), OutError);
		if (Socket || FPlatformTime::Seconds() + InfoConnectRetryIntervalSeconds >= RetryDeadline)
		{
			break;
		}
		FPlatformProcess::Sleep(static_cast<float>(FMath::Max(0.0, AttemptTime + InfoConnectRetryIntervalSeconds - FPlatformTime::Seconds())));
	}
	if (!Socket)
	{
		OutError += FString::Printf(TEXT(" (%d attempts in %.1fs)"), Attempts, FPlatformTime::Seconds() - FirstAttemptTime);
		return false;
	}
	if (Attempts > 1)
	{
		UE_LOGF(LogWebTestsSsl, Display, "Connected to the SSL test server after %d attempts in %.1fs", Attempts, FPlatformTime::Seconds() - FirstAttemptTime);
	}

	const double StartTime = FPlatformTime::Seconds();
	auto RemainingSeconds = [StartTime]() -> double
	{
		return FMath::Max(0.0, InfoTotalTimeoutSeconds - (FPlatformTime::Seconds() - StartTime));
	};

	// An IPv6 literal is bracketed in the Host header
	const FString HostHeader = Host.Contains(TEXT(":")) ? FString::Printf(TEXT("[%s]"), *Host) : Host;
	const FString Request = FString::Printf(TEXT("GET %s HTTP/1.1\r\nHost: %s:%u\r\nAccept: application/json\r\nConnection: close\r\n\r\n"), *Path, *HostHeader, Port);
	const FTCHARToUTF8 RequestUtf8(*Request);
	const uint8* SendData = reinterpret_cast<const uint8*>(RequestUtf8.Get());
	int32 TotalSent = 0;
	while (TotalSent < RequestUtf8.Length())
	{
		int32 BytesSent = 0;
		if (!Socket->Send(SendData + TotalSent, RequestUtf8.Length() - TotalSent, BytesSent))
		{
			OutError = TEXT("failed to send the request");
			return false;
		}

		TotalSent += BytesSent;
		if (TotalSent < RequestUtf8.Length() && !Socket->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::FromSeconds(RemainingSeconds())))
		{
			OutError = TEXT("timed out sending the request");
			return false;
		}
	}

	TArray<uint8> Response;
	int32 HeaderEnd = INDEX_NONE;
	int64 ContentLength = -1;
	bool bClosed = false;
	uint8 Buffer[4096];

	while (!bClosed)
	{
		if (HeaderEnd != INDEX_NONE && ContentLength >= 0 && Response.Num() - HeaderEnd >= ContentLength)
		{
			break;
		}

		const double Remaining = RemainingSeconds();
		if (Remaining <= 0.0)
		{
			OutError = TEXT("timed out waiting for the response");
			return false;
		}

		if (!Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromSeconds(FMath::Min(Remaining, 0.1))))
		{
			continue;
		}

		int32 BytesRead = 0;
		if (!Socket->Recv(Buffer, sizeof(Buffer), BytesRead))
		{
			// Graceful close or error; whatever was received so far is evaluated below
			bClosed = true;
		}

		if (BytesRead > 0)
		{
			Response.Append(Buffer, BytesRead);
			if (Response.Num() > InfoMaxResponseBytes)
			{
				OutError = TEXT("response too large");
				return false;
			}
		}

		if (HeaderEnd == INDEX_NONE)
		{
			for (int32 Index = 3; Index < Response.Num(); ++Index)
			{
				if (Response[Index - 3] == '\r' && Response[Index - 2] == '\n' && Response[Index - 1] == '\r' && Response[Index] == '\n')
				{
					HeaderEnd = Index + 1;
					break;
				}
			}

			if (HeaderEnd != INDEX_NONE)
			{
				const FUTF8ToTCHAR HeadersConverted(reinterpret_cast<const ANSICHAR*>(Response.GetData()), HeaderEnd);
				const FString Headers = FString::ConstructFromPtrSize(HeadersConverted.Get(), HeadersConverted.Length());

				TArray<FString> HeaderLines;
				Headers.ParseIntoArrayLines(HeaderLines);
				TArray<FString> StatusLineTokens;
				if (!HeaderLines.IsEmpty())
				{
					HeaderLines[0].ParseIntoArrayWS(StatusLineTokens);
				}
				if (StatusLineTokens.Num() < 2 || StatusLineTokens[1] != TEXT("200"))
				{
					OutError = FString::Printf(TEXT("unexpected response '%s'"), HeaderLines.IsEmpty() ? TEXT("") : *HeaderLines[0]);
					return false;
				}

				for (const FString& Line : HeaderLines)
				{
					FString Name;
					FString Value;
					if (Line.Split(TEXT(":"), &Name, &Value))
					{
						Name.TrimStartAndEndInline();
						Value.TrimStartAndEndInline();
						if (Name.Equals(TEXT("Content-Length"), ESearchCase::IgnoreCase))
						{
							LexFromString(ContentLength, *Value);
						}
						else if (Name.Equals(TEXT("Transfer-Encoding"), ESearchCase::IgnoreCase) && Value.Contains(TEXT("chunked"), ESearchCase::IgnoreCase))
						{
							OutError = TEXT("chunked responses are not supported");
							return false;
						}
					}
				}
			}
		}
	}

	if (HeaderEnd == INDEX_NONE)
	{
		OutError = TEXT("incomplete response");
		return false;
	}

	int32 BodyLength = Response.Num() - HeaderEnd;
	if (ContentLength >= 0)
	{
		if (BodyLength < ContentLength)
		{
			OutError = TEXT("truncated response body");
			return false;
		}
		BodyLength = static_cast<int32>(ContentLength);
	}

	const FUTF8ToTCHAR BodyConverted(reinterpret_cast<const ANSICHAR*>(Response.GetData() + HeaderEnd), BodyLength);
	OutBody = FString::ConstructFromPtrSize(BodyConverted.Get(), BodyConverted.Length());
	return true;
}

static bool LoadInfoJson(FString& OutJson, FString& OutError)
{
	FString InfoFile;
	if (FParse::Value(FCommandLine::Get(), TEXT("ssl_test_info_file="), InfoFile) && !InfoFile.IsEmpty())
	{
		if (!FFileHelper::LoadFileToString(OutJson, *InfoFile))
		{
			OutError = FString::Printf(TEXT("could not read -ssl_test_info_file=%s"), *InfoFile);
			return false;
		}
		return true;
	}

	const FWebTestSettings Settings;
	if (!FetchHttpBody(Settings.WebServerIp, Settings.WebServerHttpPort, InfoPath, OutJson, OutError))
	{
		OutError = FString::Printf(TEXT("GET http://%s:%u%s failed: %s"), *Settings.WebServerIp, Settings.WebServerHttpPort, InfoPath, *OutError);
		return false;
	}
	return true;
}

static bool ParseInfoJson(const FString& Json, FSslTestEnv& Env, FString& OutError)
{
	TSharedPtr<FJsonObject> Root;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		OutError = TEXT("info is not valid JSON");
		return false;
	}

	// A begin marker without its end marker would make the SSL module's bundle parser read past the end of the bundle
	const int32 BeginIndex = Root->TryGetStringField(TEXT("ca_pem"), Env.CaPem) ? Env.CaPem.Find(TEXT("-----BEGIN CERTIFICATE-----")) : INDEX_NONE;
	if (BeginIndex == INDEX_NONE || Env.CaPem.Find(TEXT("-----END CERTIFICATE-----"), ESearchCase::IgnoreCase, ESearchDir::FromStart, BeginIndex) == INDEX_NONE)
	{
		OutError = TEXT("info has no ca_pem certificate");
		return false;
	}

	const TSharedPtr<FJsonObject>* Pins = nullptr;
	if (Root->TryGetObjectField(TEXT("pins"), Pins) && Pins != nullptr && Pins->IsValid())
	{
		(*Pins)->TryGetStringField(TEXT("root"), Env.Pins.Root);
		(*Pins)->TryGetStringField(TEXT("leaf"), Env.Pins.Leaf);
		(*Pins)->TryGetStringField(TEXT("bogus"), Env.Pins.Bogus);
	}

	const TSharedPtr<FJsonObject>* Ports = nullptr;
	if (!Root->TryGetObjectField(TEXT("ports"), Ports) || Ports == nullptr || !Ports->IsValid())
	{
		OutError = TEXT("info has no ports");
		return false;
	}

	for (int32 Index = 0; Index < static_cast<int32>(EScenario::Count); ++Index)
	{
		int32 Port = 0;
		(*Ports)->TryGetNumberField(LexToString(static_cast<EScenario>(Index)), Port);
		Env.Ports[Index] = (Port > 0 && Port <= 65535) ? static_cast<uint32>(Port) : 0;
	}

	int32 DirectHttpsPort = 0;
	(*Ports)->TryGetNumberField(TEXT("direct_https"), DirectHttpsPort);
	Env.DirectHttpsPort = (DirectHttpsPort > 0 && DirectHttpsPort <= 65535) ? static_cast<uint32>(DirectHttpsPort) : 0;

	int32 DirectWssPort = 0;
	(*Ports)->TryGetNumberField(TEXT("direct_wss"), DirectWssPort);
	Env.DirectWssPort = (DirectWssPort > 0 && DirectWssPort <= 65535) ? static_cast<uint32>(DirectWssPort) : 0;

	if (Env.GetPort(EScenario::Valid) == 0)
	{
		OutError = TEXT("info has no port for the valid scenario");
		return false;
	}

	return true;
}

/** Reads the bundle the SSL module would load without an override, following its search order */
static bool LoadDefaultCertificateBundle(FString& OutBundle, FString& OutPath)
{
	TArray<FString> SearchPaths;

#if !UE_BUILD_SHIPPING
	FString ConfiguredOverride;
	if (GConfig->GetString(TEXT("SSL"), TEXT("OverrideCertificateBundlePath"), ConfiguredOverride, GEngineIni) && !ConfiguredOverride.IsEmpty())
	{
		SearchPaths.Add(ConfiguredOverride);
	}
#endif

	SearchPaths.Add(FPaths::ProjectContentDir() / FString::Printf(TEXT("Certificates/%s/cacert.pem"), ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName())));
	SearchPaths.Add(FPaths::ProjectContentDir() / TEXT("Certificates/cacert.pem"));
	SearchPaths.Add(FPaths::EngineContentDir() / TEXT("Certificates/ThirdParty/cacert.pem"));

	for (const FString& SearchPath : SearchPaths)
	{
		if (FPaths::FileExists(SearchPath) && FFileHelper::LoadFileToString(OutBundle, *SearchPath) && OutBundle.Contains(TEXT("-----BEGIN CERTIFICATE-----")))
		{
			OutPath = SearchPath;
			return true;
		}
	}

	return false;
}

static void InstallTestRoot(FSslTestEnv& Env)
{
	if (GetWritableTestDir().IsEmpty())
	{
		Env.TrustSetupError = TEXT("no writable directory for the test root");
		UE_LOGF(LogWebTestsSsl, Warning, "SSL test root not installed: %ls", *Env.TrustSetupError);
		return;
	}

	const FString Directory = GetWritableTestDir() / TEXT("WebTests/Ssl");
	IFileManager::Get().MakeDirectory(*Directory, true);

	FString CaPem = Env.CaPem;
	if (!CaPem.EndsWith(TEXT("\n")))
	{
		CaPem += TEXT("\n");
	}

	// The SSL module reads only the first certificate of the DebuggingCertificatePath file, so it holds the root alone
	const FString RootPemPath = Directory / TEXT("TestRoot.pem");
	if (!FFileHelper::SaveStringToFile(CaPem, *RootPemPath, FFileHelper::EEncodingOptions::ForceAnsi))
	{
		Env.TrustSetupError = FString::Printf(TEXT("could not write %s"), *RootPemPath);
		UE_LOGF(LogWebTestsSsl, Warning, "SSL test root not installed: %ls", *Env.TrustSetupError);
		return;
	}
	Env.RootPemPath = RootPemPath;

	// When the bundle the SSL module would load cannot be read (it is often not staged for test programs), the root
	// is the only certificate added from a file. That is fine where the platform adds its own roots next to the
	// files, but a certificate manager which falls back to other roots only when the files gave none would then
	// trust nothing else. Such a platform sets WEBTESTS_SSL_TEST_ROOT_NEEDS_READABLE_BUNDLE=1 in its WebTests build
	// rules: nothing is installed then, and the cases which need the root skip.
	FString DefaultBundle;
	FString DefaultBundlePath;
	const bool bDefaultBundleLoaded = LoadDefaultCertificateBundle(DefaultBundle, DefaultBundlePath);
	if (!bDefaultBundleLoaded && WEBTESTS_SSL_TEST_ROOT_NEEDS_READABLE_BUNDLE)
	{
		Env.bTrustUnsupported = true;
		Env.TrustSetupError = TEXT("the certificate bundle of the SSL module could not be read, so the test root was not added next to it");
		UE_LOGF(LogWebTestsSsl, Display, "SSL test root not installed: %ls", *Env.TrustSetupError);
		return;
	}

	const bool bSslModuleAlreadyLoaded = FModuleManager::Get().IsModuleLoaded("SSL");

	GConfig->SetString(TEXT("SSL"), TEXT("DebuggingCertificatePath"), *RootPemPath, GEngineIni);

#if !UE_BUILD_SHIPPING
	// Platforms with their own TLS stack read only the bundle path. The override replaces the bundle the SSL module
	// would load, so it is set only when that bundle could be read, and holds it with the root appended.
	if (bDefaultBundleLoaded)
	{
		if (!DefaultBundle.EndsWith(TEXT("\n")))
		{
			DefaultBundle += TEXT("\n");
		}

		const FString BundlePemPath = Directory / TEXT("Bundle.pem");
		if (FFileHelper::SaveStringToFile(DefaultBundle + CaPem, *BundlePemPath, FFileHelper::EEncodingOptions::ForceAnsi))
		{
			GConfig->SetString(TEXT("SSL"), TEXT("OverrideCertificateBundlePath"), *BundlePemPath, GEngineIni);
		}
		else
		{
			UE_LOGF(LogWebTestsSsl, Display, "Could not write %ls, certificate bundle override not set", *BundlePemPath);
		}
	}
	else
	{
		UE_LOGF(LogWebTestsSsl, Display, "No readable certificate bundle found, certificate bundle override not set");
	}
#endif

	if (bSslModuleAlreadyLoaded)
	{
		// Something loaded the SSL module before the bootstrap, so its root array was built without the test root.
		// Rebuild it; this is only sound while no Http or WebSockets module instance is alive.
		UE_LOGF(LogWebTestsSsl, Warning, "SSL module was loaded before the SSL test bootstrap, restarting it to load the test root");
		if (IModuleInterface* SslModule = FModuleManager::Get().GetModule("SSL"))
		{
			SslModule->ShutdownModule();
			SslModule->StartupModule();
		}
	}

	Env.bTrustInstalled = true;
	UE_LOGF(LogWebTestsSsl, Display, "SSL test root installed from %ls", *RootPemPath);
}

} // Private

const TCHAR* LexToString(EScenario Scenario)
{
	switch (Scenario)
	{
	case EScenario::Valid:               return TEXT("valid");
	case EScenario::WrongHost:           return TEXT("wrong_host");
	case EScenario::Expired:             return TEXT("expired");
	case EScenario::NotYetValid:         return TEXT("not_yet_valid");
	case EScenario::SelfSigned:          return TEXT("self_signed");
	case EScenario::UntrustedCa:         return TEXT("untrusted_ca");
	case EScenario::MissingIntermediate: return TEXT("missing_intermediate");
	case EScenario::Tls12Only:           return TEXT("tls12_only");
	case EScenario::Tls13Only:           return TEXT("tls13_only");
	case EScenario::LegacyTls:           return TEXT("legacy_tls");
	default:                             return TEXT("unknown");
	}
}

bool IsTcpPortReachable(const FString& Host, uint32 Port, FString& OutError)
{
	return Private::ConnectTcp(Host, Port, Private::InfoConnectTimeoutSeconds, OutError).IsValid();
}

const FSslTestEnv& GetSslTestEnv()
{
	return Private::GSslTestEnv;
}

void InitializeSslTestEnv()
{
	if (Private::bBootstrapDone)
	{
		return;
	}

	Private::bBootstrapDone = true;

	FSslTestEnv& Env = Private::GSslTestEnv;

	// The [SSL] values live in GConfig
	if (GConfig == nullptr)
	{
		Env.UnavailableReason = TEXT("the config system is not initialized");
		UE_LOGF(LogWebTestsSsl, Warning, "SSL test root not installed, [SSL] cases which need it will be skipped: %ls", *Env.UnavailableReason);
		return;
	}

	FString InfoJson;
	FString Error;
	if (!Private::LoadInfoJson(InfoJson, Error) || !Private::ParseInfoJson(InfoJson, Env, Error))
	{
		Env = FSslTestEnv();
		Env.UnavailableReason = Error;
		UE_LOGF(LogWebTestsSsl, Display, "SSL test server info unavailable, [SSL] cases which need it will be skipped: %ls", *Error);
		return;
	}

	Env.bAvailable = true;
	Private::InstallTestRoot(Env);
}

} // UE::WebTests::Ssl
