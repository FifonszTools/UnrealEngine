// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HttpServerConfig.h"
#include "CoreMinimal.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "HAL/IConsoleManager.h"

DEFINE_LOG_CATEGORY(LogHttpServerConfig)

TAutoConsoleVariable<bool> CVarHttpServerDefaultReuseAddressAndPortEnabled(
	TEXT("HTTPServer.DefaultReuseAddressAndPortEnabled"),
	false,
	TEXT("When enabled, http server will reuse address and port without raising error")
);

// TODO: static FString will cause mem leaks warnings in Insights, try to use macro or member ptr in http server module instead
namespace FHttpServerConfigCache
{
	static FDelegateHandle ConfigSectionChangedHandle;
	static bool bConnectionsCacheDirty = true;
	static bool bListenersCacheDirty = true;
	static FHttpServerConnectionConfig CacheConnectionConfig;
	static FHttpServerListenerConfig CacheListenerConfig;
	static TArray<FString> CacheListenerConfigs;
	static const FString IniSectionNameHTTPServerConnections("HTTPServer.Connections");
	static const FString IniSectionNameHTTPServerListeners("HTTPServer.Listeners");
}

void FHttpServerConfig::OnConfigSectionsChanged(const FString& IniFilename, const TSet<FString>& SectionNames)
{
	using namespace FHttpServerConfigCache;

	if (IniFilename == GEngineIni)
	{
		if (SectionNames.Contains(IniSectionNameHTTPServerConnections))
		{
			bConnectionsCacheDirty = true;
		}
		if (SectionNames.Contains(IniSectionNameHTTPServerListeners))
		{
			bListenersCacheDirty = true;
		}
	}
}

const FHttpServerListenerConfig FHttpServerConfig::GetListenerConfig(uint32 Port) 
{
	using namespace FHttpServerConfigCache;

	if (!ConfigSectionChangedHandle.IsValid())
	{
		ConfigSectionChangedHandle = FCoreDelegates::TSOnConfigSectionsChanged().AddStatic(FHttpServerConfig::OnConfigSectionsChanged);
	}

	// Update values from Config if necessary
	if (bListenersCacheDirty)
	{
		// Apply default ini configuration
		GConfig->GetString(*IniSectionNameHTTPServerListeners, TEXT("DefaultBindAddress"), CacheListenerConfig.BindAddress, GEngineIni);
		GConfig->GetInt(*IniSectionNameHTTPServerListeners, TEXT("DefaultBufferSize"), CacheListenerConfig.BufferSize, GEngineIni);
		GConfig->GetInt(*IniSectionNameHTTPServerListeners, TEXT("DefaultConnectionsBacklogSize"), CacheListenerConfig.ConnectionsBacklogSize, GEngineIni);
		GConfig->GetInt(*IniSectionNameHTTPServerListeners, TEXT("DefaultMaxConnectionsAcceptPerFrame"), CacheListenerConfig.MaxConnectionsAcceptPerFrame, GEngineIni);
		if (!GConfig->GetBool(*IniSectionNameHTTPServerListeners, TEXT("DefaultReuseAddressAndPort"), CacheListenerConfig.bReuseAddressAndPort, GEngineIni))
		{
			CacheListenerConfig.bReuseAddressAndPort = CVarHttpServerDefaultReuseAddressAndPortEnabled.GetValueOnAnyThread();
		}

		GConfig->GetArray(*IniSectionNameHTTPServerListeners, TEXT("ListenerOverrides"), CacheListenerConfigs, GEngineIni);

		bListenersCacheDirty = false;
	}
	
	// Setup default values
	FHttpServerListenerConfig Config(CacheListenerConfig);

	// Apply per-port ini overrides
	for(FString ListenerConfigStr : CacheListenerConfigs)
	{
		// File paths can contain the parentheses removed below.
		const FString UnstrippedListenerConfigStr = ListenerConfigStr;
		ListenerConfigStr.TrimStartAndEndInline();
		ListenerConfigStr.ReplaceInline(TEXT("("), TEXT(""));
		ListenerConfigStr.ReplaceInline(TEXT(")"), TEXT(""));

		// Listener config overrides must specify a port
		uint32 ConfiguredPort = 0;
		if (!FParse::Value(*ListenerConfigStr, TEXT("Port="), ConfiguredPort))
		{
			UE_LOGF(LogHttpServerConfig, Error,
				"ListenerOverride: %ls does not specify required Port parameter",
				*ListenerConfigStr);
			continue;
		}

		if (Port == ConfiguredPort)
		{
			// override defaults with config values
			FParse::Value(*ListenerConfigStr, TEXT("BindAddress="), Config.BindAddress);
			FParse::Value(*ListenerConfigStr, TEXT("BufferSize="), Config.BufferSize);
			FParse::Value(*ListenerConfigStr, TEXT("ConnectionsBacklogSize="), Config.ConnectionsBacklogSize);
			FParse::Value(*ListenerConfigStr, TEXT("MaxConnectionsAcceptPerFrame="), Config.MaxConnectionsAcceptPerFrame);
			FParse::Bool(*ListenerConfigStr, TEXT("ReuseAddressAndPort="), Config.bReuseAddressAndPort);
			FParse::Value(*UnstrippedListenerConfigStr, TEXT("TlsCertificateChainFile="), Config.TlsCertificateChainFile);
			FParse::Value(*UnstrippedListenerConfigStr, TEXT("TlsPrivateKeyFile="), Config.TlsPrivateKeyFile);
			Config.bTlsConfigured = UnstrippedListenerConfigStr.Contains(TEXT("TlsCertificateChainFile=")) || UnstrippedListenerConfigStr.Contains(TEXT("TlsPrivateKeyFile="));
			break;
		}
	}
	return Config;
}

const FHttpServerConnectionConfig FHttpServerConfig::GetConnectionConfig()
{
	using namespace FHttpServerConfigCache;

	if (!ConfigSectionChangedHandle.IsValid())
	{
		ConfigSectionChangedHandle = FCoreDelegates::TSOnConfigSectionsChanged().AddStatic(FHttpServerConfig::OnConfigSectionsChanged);
	}

	if (bConnectionsCacheDirty)
	{
		// Start from the defaults, so a key removed from the ini since the last read stops applying.
		CacheConnectionConfig = FHttpServerConnectionConfig();
		GConfig->GetFloat(*IniSectionNameHTTPServerConnections, TEXT("BeginReadWaitTimeMS"), CacheConnectionConfig.BeginReadWaitTimeMS, GEngineIni);

		float ConnectionTimeoutSeconds = 0.0f;
		if (GConfig->GetFloat(*IniSectionNameHTTPServerConnections, TEXT("ConnectionTimeoutSeconds"), ConnectionTimeoutSeconds, GEngineIni))
		{
			// A timeout of zero or less would close every read or write that does not finish within one tick, and one that
			// overflowed to infinity would never close a stalled connection.
			if (ConnectionTimeoutSeconds > 0.0f && FMath::IsFinite(ConnectionTimeoutSeconds))
			{
				CacheConnectionConfig.ConnectionTimeoutSeconds = ConnectionTimeoutSeconds;
			}
			else
			{
				UE_LOGF(LogHttpServerConfig, Warning, "Ignoring ConnectionTimeoutSeconds=%f in [%ls], it must be a finite value above zero. Using %f.",
					ConnectionTimeoutSeconds, *IniSectionNameHTTPServerConnections, CacheConnectionConfig.ConnectionTimeoutSeconds);
			}
		}

		const auto ReadByteLimit = [](const TCHAR* Key, int32& Limit)
		{
			FString Value;
			if (!GConfig->GetString(*IniSectionNameHTTPServerConnections, Key, Value, GEngineIni))
			{
				return;
			}
			Value.TrimStartAndEndInline();
			int32 Parsed = 0;
			const int32 Start = Value.StartsWith(TEXT("+")) ? 1 : 0;
			for (int32 Index = Start; Index < Value.Len(); ++Index)
			{
				const int32 Digit = Value[Index] - TEXT('0');
				if (Digit < 0 || Digit > 9 || Parsed > (MAX_int32 - Digit) / 10)
				{
					Parsed = -1;
					break;
				}
				Parsed = Parsed * 10 + Digit;
			}
			if (Start < Value.Len() && Parsed >= 0)
			{
				Limit = Parsed;
			}
			else
			{
				UE_LOGF(LogHttpServerConfig, Warning, "Ignoring %ls=%ls in [%ls]. Expected a nonnegative int32. Using %d.", Key, *Value, *IniSectionNameHTTPServerConnections, Limit);
			}
		};
		ReadByteLimit(TEXT("MaxRequestTargetBytes"), CacheConnectionConfig.MaxRequestTargetBytes);
		ReadByteLimit(TEXT("MaxRequestHeaderBytes"), CacheConnectionConfig.MaxRequestHeaderBytes);
		bConnectionsCacheDirty = false;
	}

	return CacheConnectionConfig;
}
