// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Net/PacketCompression.h"

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "EngineLogs.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Char.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CString.h"
#include "Misc/Optional.h"
#include "Misc/Parse.h"
#include "Net/PacketCompressionCodec.h"

CSV_DEFINE_CATEGORY_MODULE(ENGINE_API, PacketCompression, true);

namespace UE::Net::PacketCompression::Private
{
	static bool bEnabled = true;

	static FAutoConsoleVariableRef CVarEnabled(
		TEXT("net.PacketCompression.Enabled"),
		bEnabled,
		TEXT("Serverside: whether new connections of every net driver can use a packet compression mode. 0 gives them the Default codec in both directions."));

	static TAutoConsoleVariable<FString> CVarForceServerToClient(
		TEXT("net.PacketCompression.ForceServerToClient"),
		TEXT(""),
		TEXT("Serverside: the codec (Default, None or the name of a registered codec) of the packets the server sends, for new connections of every net driver. ")
		TEXT("Empty uses the selected codec. A name which no codec registered gives the connections Default."));

	static TAutoConsoleVariable<FString> CVarForceClientToServer(
		TEXT("net.PacketCompression.ForceClientToServer"),
		TEXT(""),
		TEXT("Serverside: the codec (Default, None or the name of a registered codec) of the packets the client sends, for new connections of every net driver. ")
		TEXT("Empty uses the selected codec. A name which no codec registered gives the connections Default."));

	static const TCHAR* const ConfigSection = TEXT("PacketCompression");

	/** Returns true if the codec is built-in (Default or None) or registered. */
	static bool IsKnownCodec(FPacketCompressionCodecId Codec)
	{
		return Codec.IsBuiltIn() || FindPacketCodec(Codec).IsSet();
	}

	static UE::FMutex GLoggedMessagesMutex;
	static TSet<uint32> GLoggedMessageHashes;

	/** Returns true the first time Message is seen in this process, preventing repeated log spam when remote peers trigger the same issue on every handshake. */
	static bool ShouldLogOnce(const FString& Message)
	{
		UE::TUniqueLock Lock(GLoggedMessagesMutex);
		bool bAlreadyLogged = false;

		GLoggedMessageHashes.Add(GetTypeHash(Message), &bAlreadyLogged);

		return !bAlreadyLogged;
	}

	static void LogWarningOnce(const FString& Message)
	{
		UE_CLOGF(ShouldLogOnce(Message), LogNet, Warning, "%ls", *Message);
	}

	void LogErrorOnce(const FString& Message)
	{
		UE_CLOGF(ShouldLogOnce(Message), LogNet, Error, "%ls", *Message);
	}

	/** Returns true if this process can use Codec in Direction (always true for Default and None; requires registration and a passing IsUsable check otherwise). */
	static bool IsCodecUsable(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction)
	{
		if (Codec.IsBuiltIn())
		{
			return true;
		}

		const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

		return Registration.IsSet() && (Registration->IsUsable == nullptr || Registration->IsUsable(Codec, Direction));
	}

	/** Parses a named field from a config entry like "(ServerToClient=MyCodec,ClientToServer=None)", requiring an exact field name match rather than a suffix match. */
	static bool ParseEntryField(const TCHAR* Entry, const TCHAR* FieldName, FString& OutValue)
	{
		const FString Match = FString(FieldName) + TEXT("=");

		for (const TCHAR* Found = FCString::Strifind(Entry, *Match, true); Found != nullptr; Found = FCString::Strifind(Found + 1, *Match, true))
		{
			if (Found == Entry || Found[-1] == TEXT('(') || Found[-1] == TEXT(',') || FChar::IsWhitespace(Found[-1]))
			{
				return FParse::Value(Found, *Match, OutValue);
			}
		}

		return false;
	}

	/**
	 * Parses a [PacketCompression] config entry specifying a net driver definition and mode,
	 * e.g. "(NetDriverDefinition=BeaconNetDriver,ServerToClient=None,ClientToServer=None)".
	 * If either codec is unregistered (e.g. from an unloaded plugin), logs a warning and resolves the mode to Default in both directions.
	 */
	static bool ParseDefinitionMode(const TCHAR* ConfigKey, const FString& Entry, FName& OutNetDriverDefinition, FPacketCompressionMode& OutMode)
	{
		FString DefinitionName;
		FString ServerToClientName;
		FString ClientToServerName;

		if (!ParseEntryField(*Entry, TEXT("NetDriverDefinition"), DefinitionName) || DefinitionName.IsEmpty() ||
			!ParseEntryField(*Entry, TEXT("ServerToClient"), ServerToClientName) || ServerToClientName.IsEmpty() ||
			!ParseEntryField(*Entry, TEXT("ClientToServer"), ClientToServerName) || ClientToServerName.IsEmpty())
		{
			LogWarningOnce(FString::Printf(TEXT("Ignoring [PacketCompression] %s entry which does not name a net driver definition and a codec for both directions: %s"),
									ConfigKey, *Entry));

			return false;
		}

		FPacketCompressionMode Mode;
		const bool bKnownServerToClient = LexTryParseString(Mode.ServerToClient, *ServerToClientName);
		const bool bKnownClientToServer = LexTryParseString(Mode.ClientToServer, *ClientToServerName);

		if (!bKnownServerToClient || !bKnownClientToServer)
		{
			LogWarningOnce(FString::Printf(TEXT("[PacketCompression] %s entry names codec '%s', which is not registered, so the entry selects Default: %s"), ConfigKey,
									bKnownServerToClient ? *ClientToServerName : *ServerToClientName, *Entry));

			Mode = FPacketCompressionMode();
		}

		OutNetDriverDefinition = FName(*DefinitionName);
		OutMode = Mode;

		return true;
	}

	/**
	 * Reads the mode configured for NetDriverDefinition under a single-entry-per-definition [PacketCompression] key (such as NetDriverModes),
	 * returning Default if none is found. Entries mixing Default with another codec are ignored with a warning; if multiple entries match
	 * the same definition, the last one wins with a warning.
	 */
	static FPacketCompressionMode ReadDefinitionMode(const TCHAR* ConfigKey, FName NetDriverDefinition)
	{
		TArray<FString> Entries;
		TSet<FName> ListedDefinitions;
		FPacketCompressionMode SelectedMode;

		if (GConfig != nullptr)
		{
			GConfig->GetArray(ConfigSection, ConfigKey, Entries, GEngineIni);
		}

		for (const FString& CurEntry : Entries)
		{
			FName EntryDefinition;
			FPacketCompressionMode EntryMode;
			bool bAlreadyListed = false;

			if (!ParseDefinitionMode(ConfigKey, CurEntry, EntryDefinition, EntryMode))
			{
				continue;
			}

			if (!EntryMode.IsValid())
			{
				LogWarningOnce(FString::Printf(TEXT("Ignoring [PacketCompression] %s entry which mixes Default with another codec: both directions must be Default or neither: %s"),
										ConfigKey, *CurEntry));

				continue;
			}

			ListedDefinitions.Add(EntryDefinition, &bAlreadyListed);

			if (bAlreadyListed)
			{
				LogWarningOnce(FString::Printf(TEXT("[PacketCompression] %s lists net driver definition %s more than once. Its last entry is used."), ConfigKey,
										*EntryDefinition.ToString()));
			}

			if (EntryDefinition == NetDriverDefinition)
			{
				SelectedMode = EntryMode;
			}
		}

		return SelectedMode;
	}

	static bool IsAllowedClientRequestedMode(FName NetDriverDefinition, FPacketCompressionMode RequestedMode)
	{
		const TCHAR* ConfigKey = TEXT("AllowedClientRequestedModes");
		TArray<FString> AllowedEntries;

		if (GConfig != nullptr)
		{
			GConfig->GetArray(ConfigSection, ConfigKey, AllowedEntries, GEngineIni);
		}

		for (const FString& CurEntry : AllowedEntries)
		{
			FName EntryDefinition;
			FPacketCompressionMode AllowedMode;

			if (ParseDefinitionMode(ConfigKey, CurEntry, EntryDefinition, AllowedMode) && EntryDefinition == NetDriverDefinition && AllowedMode == RequestedMode)
			{
				return true;
			}
		}

		return false;
	}

	/** Overrides InOutCodec with the codec named by ForceCVar, if non-empty. Logs a warning and returns false if the CVar names an unregistered codec. */
	static bool ApplyForcedCodec(const TCHAR* CVarName, const TAutoConsoleVariable<FString>& ForceCVar, FPacketCompressionCodecId& InOutCodec)
	{
		const FString ForcedName = ForceCVar.GetValueOnAnyThread();

		if (!ForcedName.IsEmpty() && !LexTryParseString(InOutCodec, *ForcedName))
		{
			LogWarningOnce(FString::Printf(TEXT("%s names codec '%s', which is not registered, so connections use Default."), CVarName, *ForcedName));

			return false;
		}

		return true;
	}
}

namespace UE::Net
{
	FSelectPacketCompressionMode& OnSelectPacketCompressionMode()
	{
		static FSelectPacketCompressionMode SelectPacketCompressionModeDelegate;

		return SelectPacketCompressionModeDelegate;
	}

	bool FPacketCompressionMode::IsValid() const
	{
		using namespace UE::Net::PacketCompression::Private;

		return ((ServerToClient == FPacketCompressionCodecId::Default) == (ClientToServer == FPacketCompressionCodecId::Default)) && IsKnownCodec(ServerToClient) &&
				IsKnownCodec(ClientToServer);
	}

	bool IsPacketCompressionModeUsable(FPacketCompressionMode Mode)
	{
		using namespace UE::Net::PacketCompression::Private;

		if (!Mode.IsValid())
		{
			return false;
		}

		return IsCodecUsable(Mode.ServerToClient, EPacketCompressionDirection::ServerToClient) && IsCodecUsable(Mode.ClientToServer, EPacketCompressionDirection::ClientToServer);
	}

	FPacketCompressionMode SelectPacketCompressionMode(FName NetDriverDefinition, const UWorld* World, FPacketCompressionMode RequestedMode)
	{
		using namespace UE::Net::PacketCompression::Private;

		FPacketCompressionMode Mode;

		if (!bEnabled)
		{
			return Mode;
		}

		if (OnSelectPacketCompressionMode().IsBound())
		{
			const FPacketCompressionMode SelectedMode = OnSelectPacketCompressionMode().Execute(NetDriverDefinition, World, RequestedMode);

			if (IsKnownCodec(SelectedMode.ServerToClient) && IsKnownCodec(SelectedMode.ClientToServer))
			{
				Mode = SelectedMode;
			}
			else
			{
				LogWarningOnce(FString::Printf(TEXT("Ignoring a packet compression codec which is not registered from OnSelectPacketCompressionMode (ServerToClient=%s, ClientToServer=%s)."),
										*LexToString(SelectedMode.ServerToClient), *LexToString(SelectedMode.ClientToServer)));
			}
		}
		else
		{
			Mode = SelectConfiguredPacketCompressionMode(NetDriverDefinition, RequestedMode);
		}

		const bool bKnownForcedServerToClient = ApplyForcedCodec(TEXT("net.PacketCompression.ForceServerToClient"), CVarForceServerToClient, Mode.ServerToClient);
		const bool bKnownForcedClientToServer = ApplyForcedCodec(TEXT("net.PacketCompression.ForceClientToServer"), CVarForceClientToServer, Mode.ClientToServer);

		if (!bKnownForcedServerToClient || !bKnownForcedClientToServer)
		{
			return FPacketCompressionMode();
		}

		if ((Mode.ServerToClient == FPacketCompressionCodecId::Default) != (Mode.ClientToServer == FPacketCompressionCodecId::Default))
		{
			LogErrorOnce(FString::Printf(TEXT("Packet compression mode ServerToClient=%s, ClientToServer=%s mixes Default with another codec: both directions must be Default or neither. The connection uses Default."),
									*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)));

			Mode = FPacketCompressionMode();
		}
		else if (!IsPacketCompressionModeUsable(Mode))
		{
			LogErrorOnce(FString::Printf(TEXT("Packet compression mode ServerToClient=%s, ClientToServer=%s names a codec which is not registered, or which cannot load what it needs. The connection uses Default."),
									*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)));

			Mode = FPacketCompressionMode();
		}

		return Mode;
	}

	FPacketCompressionMode SelectConfiguredPacketCompressionMode(FName NetDriverDefinition, FPacketCompressionMode RequestedMode)
	{
		using namespace UE::Net::PacketCompression::Private;

		if (!RequestedMode.IsDefault() && IsAllowedClientRequestedMode(NetDriverDefinition, RequestedMode) && IsPacketCompressionModeUsable(RequestedMode))
		{
			return RequestedMode;
		}

		return ReadDefinitionMode(TEXT("NetDriverModes"), NetDriverDefinition);
	}

	bool ParsePacketCompressionMode(const TCHAR* Entry, FPacketCompressionMode& OutMode)
	{
		using namespace UE::Net::PacketCompression::Private;

		FPacketCompressionMode Mode;
		FString ServerToClientName;
		FString ClientToServerName;

		if (!ParseEntryField(Entry, TEXT("ServerToClient"), ServerToClientName) || !LexTryParseString(Mode.ServerToClient, *ServerToClientName) ||
			!ParseEntryField(Entry, TEXT("ClientToServer"), ClientToServerName) || !LexTryParseString(Mode.ClientToServer, *ClientToServerName))
		{
			return false;
		}

		OutMode = Mode;

		return true;
	}

	FPacketCompressionMode GetRequestedPacketCompressionMode(FName NetDriverDefinition)
	{
		using namespace UE::Net::PacketCompression::Private;

		const FPacketCompressionMode Mode = ReadDefinitionMode(TEXT("RequestedModes"), NetDriverDefinition);

		if (!IsPacketCompressionModeUsable(Mode))
		{
			LogWarningOnce(FString::Printf(TEXT("Not requesting packet compression mode ServerToClient=%s, ClientToServer=%s, which this client cannot use."),
									*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)));

			return FPacketCompressionMode();
		}

		return Mode;
	}

	FPacketCompressionMode MakeUsablePacketCompressionMode(FPacketCompressionMode Mode)
	{
		using namespace UE::Net::PacketCompression::Private;

		if (IsPacketCompressionModeUsable(Mode))
		{
			return Mode;
		}

		LogWarningOnce(FString::Printf(TEXT("Replacing a packet compression mode which this process cannot use (ServerToClient=%s, ClientToServer=%s) with Default."),
								*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)));

		return FPacketCompressionMode();
	}
}

namespace UE::Net::PacketCompression
{
#if WITH_DEV_AUTOMATION_TESTS
	void ResetLoggedMessagesForTests()
	{
		using namespace UE::Net::PacketCompression::Private;

		UE::TUniqueLock Lock(GLoggedMessagesMutex);

		GLoggedMessageHashes.Reset();
	}
#endif
}
