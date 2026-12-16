// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && USE_LIBWEBSOCKET

#include "Engine/EngineBaseTypes.h"
#include "Engine/NetConnection.h"
#include "Engine/NetworkDelegates.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "INetworkingWebSocket.h"
#include "IPAddress.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/NetworkVersion.h"
#include "Net/DataChannel.h"
#include "Net/PacketCompression.h"
#include "Net/PacketCompressionCodec.h"
#include "Net/PacketCompressionHandlerComponent.h"
#include "PacketHandler.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "UObject/Package.h"
#include "WebSocketConnection.h"
#include "WebSocketNetDriver.h"

namespace UE::Net::Private::WebSocketPacketCompressionTests
{
	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	static constexpr const TCHAR* TestCodecName = TEXT("WebSocketTest");
	static constexpr const TCHAR* PacketCompressionComponentEntry = TEXT("Engine.EngineHandlerComponentFactory(PacketCompressionHandlerComponent)");
	static constexpr uint8 TestFrameByte = 0xA5;

	static FPacketCompressionMode MakeMode(FPacketCompressionCodecId ServerToClient, FPacketCompressionCodecId ClientToServer)
	{
		FPacketCompressionMode Mode;

		Mode.ServerToClient = ServerToClient;
		Mode.ClientToServer = ClientToServer;

		return Mode;
	}

	/** Frames each packet with one byte and sends it raw, so that a peer which does not expect the frame cannot read the packet */
	class FTestFrameEncoder final : public PacketCompression::IPacketEncoder
	{
	public:
		virtual int32 EncodeOutgoingPacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, bool bMayStore, TArrayView<uint8> Output,
											bool& bOutCompressed, bool& bOutHistory, bool& bOutNoStore) override
		{
			const int32 PacketBytes = FMath::DivideAndRoundUp(PacketBits, 8);

			bOutCompressed = false;
			bOutHistory = false;
			bOutNoStore = false;

			if (PacketBits <= 0 || PacketBytes > Packet.Num() || PacketBits + 8 > MaxFramedBits || PacketBytes + 1 > Output.Num())
			{
				return 0;
			}

			Output[0] = TestFrameByte;
			FMemory::Memcpy(&Output[1], Packet.GetData(), PacketBytes);

			return PacketBits + 8;
		}
	};

	/** Reads the packets of FTestFrameEncoder, and reports any packet without its frame as malformed */
	class FTestFrameDecoder final : public PacketCompression::IPacketDecoder
	{
	public:
		virtual PacketCompression::EPacketHistoryDecodeResult DecodeIncomingPacket(int32 LastPacketId, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch,
																					TConstArrayView<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed, bool& bOutHistory) override
		{
			bOutCompressed = false;
			bOutHistory = false;

			if (PacketBits <= 8 || Packet.Num() < 2 || Packet[0] != TestFrameByte)
			{
				return PacketCompression::EPacketHistoryDecodeResult::Malformed;
			}

			OutPacket = Packet.RightChop(1);
			OutPacketBits = PacketBits - 8;

			return PacketCompression::EPacketHistoryDecodeResult::Ok;
		}
	};

	/** Registers the test codec until destroyed */
	class FScopedTestCodec
	{
	public:
		FScopedTestCodec()
		{
			PacketCompression::FPacketCodecRegistration Registration;

			Registration.MakeEncoder = [](FPacketCompressionCodecId, EPacketCompressionDirection, bool) -> TUniquePtr<PacketCompression::IPacketEncoder>
				{
					return MakeUnique<FTestFrameEncoder>();
				};
			Registration.MakeDecoder = [](FPacketCompressionCodecId, EPacketCompressionDirection, bool) -> TUniquePtr<PacketCompression::IPacketDecoder>
				{
					return MakeUnique<FTestFrameDecoder>();
				};
			Registration.ReservedBits = 8;
			Registration.bFramesPackets = true;

			Codec = PacketCompression::RegisterPacketCodec(TestCodecName, Registration);
		}

		~FScopedTestCodec()
		{
			if (Codec != FPacketCompressionCodecId::Default)
			{
				PacketCompression::UnregisterPacketCodec(Codec);
			}
		}

		UE_NONCOPYABLE(FScopedTestCodec);

		FPacketCompressionCodecId Codec = FPacketCompressionCodecId::Default;
	};

	/** Keeps temporary test edits of the engine ini out of the saved config: the file is not saved while this lives, and its dirty flag is restored after */
	class FScopedEngineIniNoSave
	{
	public:
		FScopedEngineIniNoSave()
			: File(GConfig->Find(GEngineIni))
		{
			if (File != nullptr)
			{
				bWasDirty = File->Dirty;
				bWasNoSave = File->NoSave;
				File->NoSave = true;
			}
		}

		~FScopedEngineIniNoSave()
		{
			if (File != nullptr)
			{
				File->Dirty = bWasDirty;
				File->NoSave = bWasNoSave;
			}
		}

		UE_NONCOPYABLE(FScopedEngineIniNoSave);

	private:
		FConfigFile* File = nullptr;
		bool bWasDirty = false;
		bool bWasNoSave = false;
	};

	/** Sets array keys of the engine ini until destroyed, then restores them in reverse order and removes the sections it created */
	class FScopedEngineIniArrays
	{
	public:
		FScopedEngineIniArrays() = default;

		~FScopedEngineIniArrays()
		{
			for (int32 KeyIdx=SavedKeys.Num() - 1; KeyIdx>=0; KeyIdx--)
			{
				const FSavedKey& CurKey = SavedKeys[KeyIdx];

				if (CurKey.OldValues.Num() > 0)
				{
					GConfig->SetArray(*CurKey.Section, *CurKey.Key, CurKey.OldValues, GEngineIni);
				}
				else
				{
					GConfig->RemoveKey(*CurKey.Section, *CurKey.Key, GEngineIni);
				}
			}

			for (const FString& CurSection : CreatedSections)
			{
				GConfig->RemoveSectionFromBranch(*CurSection, *GEngineIni);
			}
		}

		UE_NONCOPYABLE(FScopedEngineIniArrays);

		/** Sets the values of the key, or removes it if Values is empty */
		void Set(const TCHAR* Section, const TCHAR* Key, const TArray<FString>& Values)
		{
			if (!GConfig->DoesSectionExist(Section, GEngineIni))
			{
				CreatedSections.AddUnique(Section);
			}

			FSavedKey& NewKey = SavedKeys.AddDefaulted_GetRef();

			NewKey.Section = Section;
			NewKey.Key = Key;
			GConfig->GetArray(Section, Key, NewKey.OldValues, GEngineIni);

			if (Values.Num() > 0)
			{
				GConfig->SetArray(Section, Key, Values, GEngineIni);
			}
			else
			{
				GConfig->RemoveKey(Section, Key, GEngineIni);
			}
		}

	private:
		struct FSavedKey
		{
			FString Section;
			FString Key;
			TArray<FString> OldValues;
		};

		FScopedEngineIniNoSave NoSave;
		TArray<FSavedKey> SavedKeys;
		TArray<FString> CreatedSections;
	};

	/** Sets a console variable until destroyed */
	class FScopedCVarString
	{
	public:
		FScopedCVarString(const TCHAR* Name, const TCHAR* Value)
			: CVar(IConsoleManager::Get().FindConsoleVariable(Name))
		{
			if (CVar != nullptr)
			{
				OldValue = CVar->GetString();
				CVar->Set(Value, ECVF_SetByCode);
			}
		}

		~FScopedCVarString()
		{
			if (CVar != nullptr)
			{
				CVar->Unset(ECVF_SetByCode);

				if (CVar->GetString() != OldValue)
				{
					CVar->Set(*OldValue, ECVF_SetByCode);
				}
			}
		}

		UE_NONCOPYABLE(FScopedCVarString);

		void Set(const TCHAR* Value)
		{
			if (CVar != nullptr)
			{
				CVar->Set(Value, ECVF_SetByCode);
			}
		}

	private:
		IConsoleVariable* CVar = nullptr;
		FString OldValue;
	};

	/**
	 * The packet compression settings of a test until destroyed: no game selection, no [PacketCompression] modes, no forced codecs, and the packet
	 * compression component first in [PacketHandlerComponents]
	 */
	class FScopedPacketCompressionSettings
	{
	public:
		FScopedPacketCompressionSettings()
			: SavedSelection(OnSelectPacketCompressionMode())
		{
			OnSelectPacketCompressionMode().Unbind();

			for (const TCHAR* Key : { TEXT("NetDriverModes"), TEXT("AllowedClientRequestedModes"), TEXT("RequestedModes") })
			{
				Config.Set(TEXT("PacketCompression"), Key, {});
			}

			TArray<FString> Components;

			GConfig->GetArray(TEXT("PacketHandlerComponents"), TEXT("Components"), Components, GEngineIni);
			Components.Remove(PacketCompressionComponentEntry);
			Components.Insert(PacketCompressionComponentEntry, 0);
			Config.Set(TEXT("PacketHandlerComponents"), TEXT("Components"), Components);
		}

		~FScopedPacketCompressionSettings()
		{
			OnSelectPacketCompressionMode() = SavedSelection;
		}

		UE_NONCOPYABLE(FScopedPacketCompressionSettings);

		/** The server selects Mode for every connection */
		void ForceMode(FPacketCompressionMode Mode)
		{
			ForceServerToClient.Set(*LexToString(Mode.ServerToClient));
			ForceClientToServer.Set(*LexToString(Mode.ClientToServer));
		}

		/** The server grants a client which requests Mode */
		void AllowRequestedMode(FPacketCompressionMode Mode)
		{
			Config.Set(TEXT("PacketCompression"), TEXT("AllowedClientRequestedModes"), { MakeModeEntry(Mode) });
		}

		/** Clients created after this request Mode, or nothing for Default */
		void SetRequestedMode(FPacketCompressionMode Mode)
		{
			Config.Set(TEXT("PacketCompression"), TEXT("RequestedModes"), Mode.IsDefault() ? TArray<FString>() : TArray<FString>({ MakeModeEntry(Mode) }));
		}

	private:
		static FString MakeModeEntry(FPacketCompressionMode Mode)
		{
			return FString::Printf(TEXT("(NetDriverDefinition=GameNetDriver,ServerToClient=%s,ClientToServer=%s)"), *LexToString(Mode.ServerToClient),
									*LexToString(Mode.ClientToServer));
		}

		FSelectPacketCompressionMode SavedSelection;
		FScopedEngineIniArrays Config;
		FScopedCVarString Enabled{TEXT("net.PacketCompression.Enabled"), TEXT("1")};
		FScopedCVarString ForceServerToClient{TEXT("net.PacketCompression.ForceServerToClient"), TEXT("")};
		FScopedCVarString ForceClientToServer{TEXT("net.PacketCompression.ForceClientToServer"), TEXT("")};
	};

	/** Accepts every connection and channel, and records the NMT_Hello and NMT_DebugText messages each connection receives */
	class FTestNotify final : public FNetworkNotify
	{
	public:
		virtual EAcceptConnection::Type NotifyAcceptingConnection() override
		{
			return EAcceptConnection::Accept;
		}

		virtual void NotifyAcceptedConnection(UNetConnection* Connection) override
		{
		}

		virtual bool NotifyAcceptingChannel(UChannel* Channel) override
		{
			return true;
		}

		virtual void NotifyControlMessage(UNetConnection* Connection, uint8 MessageType, FInBunch& Bunch) override
		{
			if (MessageType == NMT_Hello)
			{
				uint8 IsLittleEndian = 0;
				uint32 RemoteNetworkVersion = 0;
				FString EncryptionToken;
				EEngineNetworkRuntimeFeatures RemoteNetworkFeatures = EEngineNetworkRuntimeFeatures::None;

				if (FNetControlMessage<NMT_Hello>::Receive(Bunch, IsLittleEndian, RemoteNetworkVersion, EncryptionToken, RemoteNetworkFeatures))
				{
					HelloConnections.Add(Connection);
				}
			}
			else if (MessageType == NMT_DebugText)
			{
				FString Text;

				if (FNetControlMessage<NMT_DebugText>::Receive(Bunch, Text))
				{
					Received.Emplace(Connection, MoveTemp(Text));
				}
			}
		}

		bool HasReceivedHello(const UNetConnection* Connection) const
		{
			return HelloConnections.Contains(Connection);
		}

		int32 CountReceived(const UNetConnection* Connection, const FString& Text) const
		{
			return Received.FilterByPredicate([Connection, &Text](const TPair<const UNetConnection*, FString>& CurMessage)
				{
					return CurMessage.Key == Connection && CurMessage.Value == Text;
				}).Num();
		}

	private:
		TArray<const UNetConnection*> HelloConnections;
		TArray<TPair<const UNetConnection*, FString>> Received;
	};

	/** A WebSocket net driver server and its clients on the loopback address, ticked by the test without a world */
	class FWebSocketTestSession
	{
	public:
		FWebSocketTestSession() = default;

		~FWebSocketTestSession()
		{
			TArray<INetworkingWebSocket*> ClosingWebSockets;

			for (int32 ClientIdx=0; ClientIdx<Clients.Num(); ClientIdx++)
			{
				if (UWebSocketConnection* ClientConnection = GetClientConnection(ClientIdx))
				{
					ClosingWebSockets.Add(ClientConnection->GetWebSocket());
				}

				Clients[ClientIdx].Driver->Shutdown();
			}

			// The clients' WebSockets send their close bunches while the server still reads them, so that no WebSocket is deleted with data to send
			const double EndTime = FPlatformTime::Seconds() + 0.25;

			while (FPlatformTime::Seconds() < EndTime)
			{
				for (INetworkingWebSocket* CurWebSocket : ClosingWebSockets)
				{
					if (CurWebSocket != nullptr)
					{
						CurWebSocket->Tick();
					}
				}

				if (ServerDriver != nullptr)
				{
					ServerDriver->TickDispatch(TickSeconds);
				}

				FPlatformProcess::Sleep(0.002f);
			}

			for (FClient& CurClient : Clients)
			{
				DestroyDriver(CurClient.Driver);
			}

			DestroyDriver(ServerDriver);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}

		UE_NONCOPYABLE(FWebSocketTestSession);

		bool Listen(FAutomationTestBase& Test)
		{
			for (int32 Attempt=0; Attempt<4 && ServerDriver == nullptr; Attempt++)
			{
				const int32 Port = FindFreePort();
				UWebSocketNetDriver* NewDriver = CreateDriver();
				FURL LocalURL;
				FString Error;

				NewDriver->WebSocketPort = Port;

				if (Port > 0 && NewDriver->InitListen(&ServerNotify, LocalURL, false, Error))
				{
					ServerDriver = NewDriver;
					ServerPort = Port;
				}
				else
				{
					DestroyDriver(NewDriver);
				}
			}

			return Test.TestNotNull(TEXT("The WebSocket server listens on a loopback port"), ServerDriver);
		}

		/** Creates a client, connects it and starts its handshake. Returns its index, or INDEX_NONE. */
		int32 Connect(FAutomationTestBase& Test)
		{
			if (ServerDriver == nullptr)
			{
				return INDEX_NONE;
			}

			const int32 ClientIdx = Clients.Num();
			FClient& NewClient = Clients.AddDefaulted_GetRef();
			FURL ConnectURL;
			FString Error;

			ConnectURL.Host = TEXT("127.0.0.1");
			ConnectURL.Port = ServerPort;

			NewClient.Driver = CreateDriver();
			NewClient.Driver->WebSocketPort = ServerPort;
			NewClient.HandshakeComplete = MakeShared<bool>(false);

			if (!Test.TestTrue(TEXT("The WebSocket client starts connecting"), NewClient.Driver->InitConnect(&ClientNotify, ConnectURL, Error)) ||
				!Test.TestTrue(TEXT("The client connection has a packet handler"), NewClient.Driver->ServerConnection != nullptr &&
								NewClient.Driver->ServerConnection->Handler.IsValid()))
			{
				return INDEX_NONE;
			}

			TSharedRef<bool> HandshakeComplete = NewClient.HandshakeComplete.ToSharedRef();

			NewClient.Driver->ServerConnection->Handler->BeginHandshaking(FPacketHandlerHandshakeComplete::CreateLambda([HandshakeComplete]()
				{
					*HandshakeComplete = true;
				}));

			return ClientIdx;
		}

		UWebSocketConnection* GetClientConnection(int32 ClientIdx) const
		{
			return Clients.IsValidIndex(ClientIdx) ? Cast<UWebSocketConnection>(Clients[ClientIdx].Driver->ServerConnection) : nullptr;
		}

		/** The server's connection to a client: the connection whose remote address is the client's local address */
		UWebSocketConnection* GetServerConnection(int32 ClientIdx) const
		{
			UWebSocketConnection* ClientConnection = GetClientConnection(ClientIdx);

			if (ServerDriver == nullptr || ClientConnection == nullptr || ClientConnection->GetWebSocket() == nullptr)
			{
				return nullptr;
			}

			const FString ClientAddress = ClientConnection->GetWebSocket()->LocalEndPoint(true);

			for (UNetConnection* CurConnection : ServerDriver->ClientConnections)
			{
				UWebSocketConnection* WebSocketConnection = Cast<UWebSocketConnection>(CurConnection);

				if (WebSocketConnection != nullptr && WebSocketConnection->LowLevelGetRemoteAddress(true) == ClientAddress)
				{
					return WebSocketConnection;
				}
			}

			return nullptr;
		}

		/** Both ends finished the handshake: the client's packet handler completed it, and the server's connection passed the challenge */
		bool IsConnected(int32 ClientIdx) const
		{
			const UWebSocketConnection* ServerConnection = GetServerConnection(ClientIdx);

			return Clients.IsValidIndex(ClientIdx) && *Clients[ClientIdx].HandshakeComplete && ServerConnection != nullptr && !ServerConnection->bChallengeHandshake;
		}

		void Tick()
		{
			TArray<UNetDriver*, TInlineAllocator<4>> Drivers;

			Drivers.Add(ServerDriver);

			for (const FClient& CurClient : Clients)
			{
				Drivers.Add(CurClient.Driver);
			}

			for (UNetDriver* CurDriver : Drivers)
			{
				CurDriver->TickDispatch(TickSeconds);
			}

			for (UNetDriver* CurDriver : Drivers)
			{
				if (CurDriver->ServerConnection != nullptr)
				{
					CurDriver->ServerConnection->Tick(TickSeconds);
				}

				for (UNetConnection* CurConnection : TArray<UNetConnection*>(CurDriver->ClientConnections))
				{
					CurConnection->Tick(TickSeconds);
				}
			}

			FPlatformProcess::Sleep(0.002f);
		}

		/** Ticks until Predicate returns true, or for at most TimeoutSeconds of real time */
		bool TickUntil(TFunctionRef<bool()> Predicate, double TimeoutSeconds = 10.0)
		{
			const double EndTime = FPlatformTime::Seconds() + TimeoutSeconds;

			while (!Predicate())
			{
				if (FPlatformTime::Seconds() > EndTime)
				{
					return false;
				}

				Tick();
			}

			return true;
		}

		void TickFor(double Seconds)
		{
			const double EndTime = FPlatformTime::Seconds() + Seconds;

			while (FPlatformTime::Seconds() < EndTime)
			{
				Tick();
			}
		}

		FTestNotify ServerNotify;
		FTestNotify ClientNotify;

	private:
		struct FClient
		{
			UWebSocketNetDriver* Driver = nullptr;
			TSharedPtr<bool> HandshakeComplete;
		};

		static constexpr float TickSeconds = 1.f / 60.f;

		static UWebSocketNetDriver* CreateDriver()
		{
			UWebSocketNetDriver* NewDriver = NewObject<UWebSocketNetDriver>(GetTransientPackage());

			NewDriver->AddToRoot();
			NewDriver->SetNetDriverDefinition(NAME_GameNetDriver);

			return NewDriver;
		}

		static void DestroyDriver(UWebSocketNetDriver*& Driver)
		{
			if (Driver != nullptr)
			{
				Driver->Shutdown();
				Driver->LowLevelDestroy();
				Driver->RemoveFromRoot();
				Driver->MarkAsGarbage();
				Driver = nullptr;
			}
		}

		/** A TCP port which no socket holds, from the operating system */
		static int32 FindFreePort()
		{
			ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
			FSocket* Socket = SocketSubsystem != nullptr ? SocketSubsystem->CreateSocket(NAME_Stream, TEXT("WebSocketTestPortProbe"), FNetworkProtocolTypes::IPv4) : nullptr;
			int32 Port = 0;

			if (Socket != nullptr)
			{
				TSharedRef<FInternetAddr> Address = SocketSubsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);

				Address->SetLoopbackAddress();
				Address->SetPort(0);

				if (Socket->Bind(*Address))
				{
					Port = Socket->GetPortNo();
				}

				Socket->Close();
				SocketSubsystem->DestroySocket(Socket);
			}

			return Port;
		}

		UWebSocketNetDriver* ServerDriver = nullptr;
		int32 ServerPort = 0;
		TArray<FClient> Clients;
	};

	/** Expects the warning which UWebSocketConnection logs for each connection which passes the challenge */
	static void ExpectChallengeWarnings(FAutomationTestBase& Test, int32 NumConnections)
	{
		Test.AddExpectedMessagePlain(TEXT("UWebSocketConnection::bChallengeHandshake:"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumConnections);
	}

	static FString MakeText(const TCHAR* Prefix, TCHAR Filler)
	{
		return FString::Printf(TEXT("%s %s"), Prefix, *FString::ChrN(300, Filler));
	}

	/**
	 * Sends a control message each way between a client and the server once both finished the handshake, and checks that both arrive and that neither
	 * connection closes.
	 * The client starts with NMT_Hello, which the server's control channel requires first, then the server connection is moved past login,
	 * so that it accepts other messages.
	 */
	static bool TestMessagesBothWays(FAutomationTestBase& Test, FWebSocketTestSession& Session, int32 ClientIdx, const FString& Context)
	{
		UWebSocketConnection* ClientConnection = Session.GetClientConnection(ClientIdx);
		UWebSocketConnection* ServerConnection = Session.GetServerConnection(ClientIdx);

		if (ClientConnection == nullptr || ServerConnection == nullptr)
		{
			Test.AddError(Context + TEXT(": a connection on each end"));

			return false;
		}

		const FString ClientText = MakeText(*(Context + TEXT(" ClientToServer")), TEXT('c'));
		const FString ServerText = MakeText(*(Context + TEXT(" ServerToClient")), TEXT('s'));
		uint8 IsLittleEndian = uint8(PLATFORM_LITTLE_ENDIAN);
		uint32 LocalNetworkVersion = FNetworkVersion::GetLocalNetworkVersion();
		FString EncryptionToken;
		EEngineNetworkRuntimeFeatures LocalNetworkFeatures = ClientConnection->Driver->GetNetworkRuntimeFeatures();

		FNetControlMessage<NMT_Hello>::Send(ClientConnection, IsLittleEndian, LocalNetworkVersion, EncryptionToken, LocalNetworkFeatures);
		ClientConnection->FlushNet();

		if (!Test.TestTrue(Context + TEXT(": the server receives the client's NMT_Hello"), Session.TickUntil([&Session, ServerConnection]()
			{
				return Session.ServerNotify.HasReceivedHello(ServerConnection);
			}, 5.0)))
		{
			return false;
		}

		FString ClientTextCopy = ClientText;

		ServerConnection->SetClientLoginState(EClientLoginState::Welcomed);
		FNetControlMessage<NMT_DebugText>::Send(ClientConnection, ClientTextCopy);
		ClientConnection->FlushNet();

		const bool bServerReceived = Session.TickUntil([&Session, ServerConnection, &ClientText]()
			{
				return Session.ServerNotify.CountReceived(ServerConnection, ClientText) > 0;
			}, 5.0);

		Test.TestTrue(Context + TEXT(": the server receives the client's message"), bServerReceived);

		if (bServerReceived)
		{
			FString ServerTextCopy = ServerText;

			FNetControlMessage<NMT_DebugText>::Send(ServerConnection, ServerTextCopy);
			ServerConnection->FlushNet();

			Test.TestTrue(Context + TEXT(": the client receives the server's message"), Session.TickUntil([&Session, ClientConnection, &ServerText]()
				{
					return Session.ClientNotify.CountReceived(ClientConnection, ServerText) > 0;
				}, 5.0));
		}

		Test.TestTrue(FString::Printf(TEXT("%s: neither connection closes (server %s, client %s)"), *Context, LexToString(ServerConnection->GetConnectionState()),
						LexToString(ClientConnection->GetConnectionState())), ServerConnection->GetConnectionState() != USOCK_Closed &&
						ClientConnection->GetConnectionState() != USOCK_Closed);

		return bServerReceived;
	}

	/** The counters of the connection, empty if it counts no packets */
	static FPacketCompressionStats GetStats(const UNetConnection& Connection)
	{
		const FPacketCompressionStats* Stats = Connection.GetPacketCompressionStats();

		return Stats != nullptr ? *Stats : FPacketCompressionStats();
	}

	/** One direction: a framing codec frames every packet the sender sends and the receiver decodes them; Default and None leave the packets unframed */
	static void TestDirection(FAutomationTestBase& Test, const FString& Context, FPacketCompressionCodecId Codec, const UNetConnection& Sender,
								const UNetConnection& Receiver)
	{
		const FPacketCompressionStats SenderStats = GetStats(Sender);
		const FPacketCompressionStats ReceiverStats = GetStats(Receiver);

		if (PacketCompression::IsFramingCodec(Codec))
		{
			Test.TestTrue(FString::Printf(TEXT("%s: the sender frames its packets (%llu sent, %llu wire bytes for %llu raw bytes)"), *Context, SenderStats.OutPackets,
							SenderStats.OutWireBytes, SenderStats.OutRawBytes), SenderStats.OutPackets > 0 && SenderStats.OutWireBytes == SenderStats.OutRawBytes + SenderStats.OutPackets);
			Test.TestTrue(FString::Printf(TEXT("%s: the receiver decodes them (%llu received)"), *Context, ReceiverStats.InPackets),
							ReceiverStats.InPackets > 0 && ReceiverStats.InPackets <= SenderStats.OutPackets);
		}
		else
		{
			Test.TestTrue(Context + TEXT(": no packet is framed"), SenderStats.OutWireBytes == SenderStats.OutRawBytes && ReceiverStats.InWireBytes == ReceiverStats.InRawBytes);
		}
	}

	/** Both ends of a client use Mode, as the server's connection to it and its own connection report */
	static bool TestModes(FAutomationTestBase& Test, FWebSocketTestSession& Session, int32 ClientIdx, const FString& Context, FPacketCompressionMode Mode)
	{
		const UWebSocketConnection* ClientConnection = Session.GetClientConnection(ClientIdx);
		const UWebSocketConnection* ServerConnection = Session.GetServerConnection(ClientIdx);

		if (ClientConnection == nullptr || ServerConnection == nullptr)
		{
			Test.AddError(Context + TEXT(": a connection on each end"));

			return false;
		}

		const bool bServerMode = Test.TestTrue(FString::Printf(TEXT("%s: the server connection uses ServerToClient=%s, ClientToServer=%s"), *Context,
										*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)), ServerConnection->GetPacketCompressionMode() == Mode);
		const bool bClientMode = Test.TestTrue(FString::Printf(TEXT("%s: the client connection uses ServerToClient=%s, ClientToServer=%s"), *Context,
										*LexToString(Mode.ServerToClient), *LexToString(Mode.ClientToServer)), ClientConnection->GetPacketCompressionMode() == Mode);

		return bServerMode && bClientMode;
	}

	/** Connects one client with the settings given by Setup, checks the mode of both ends, and sends a control message each way */
	static void RunConnectionCase(FAutomationTestBase& Test, const FString& Context, FPacketCompressionMode ExpectedMode,
									TFunctionRef<void(FScopedPacketCompressionSettings&)> Setup)
	{
		FScopedPacketCompressionSettings Settings;

		Setup(Settings);

		FWebSocketTestSession Session;

		if (!Session.Listen(Test))
		{
			return;
		}

		ExpectChallengeWarnings(Test, 1);

		const int32 ClientIdx = Session.Connect(Test);

		if (ClientIdx == INDEX_NONE)
		{
			return;
		}

		if (!Test.TestTrue(Context + TEXT(": the client and the server finish the handshake"), Session.TickUntil([&Session, ClientIdx]()
			{
				return Session.IsConnected(ClientIdx);
			})))
		{
			return;
		}

		const UWebSocketConnection* ClientConnection = Session.GetClientConnection(ClientIdx);

		Test.TestTrue(Context + TEXT(": the client connection's packet handler has the packet compression component"), ClientConnection->Handler.IsValid() &&
						FPacketCompressionHandlerComponent::Find(*ClientConnection->Handler) != nullptr);

		TestModes(Test, Session, ClientIdx, Context, ExpectedMode);

		if (TestMessagesBothWays(Test, Session, ClientIdx, Context))
		{
			TestDirection(Test, Context + TEXT(", server to client"), ExpectedMode.ServerToClient, *Session.GetServerConnection(ClientIdx), *ClientConnection);
			TestDirection(Test, Context + TEXT(", client to server"), ExpectedMode.ClientToServer, *ClientConnection, *Session.GetServerConnection(ClientIdx));
		}
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWebSocketPacketCompressionDefaultTest, "System.Engine.Net.WebSocket.PacketCompression.Default",
									UE::Net::Private::WebSocketPacketCompressionTests::TestFlags)

bool FWebSocketPacketCompressionDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::Private::WebSocketPacketCompressionTests;

	FScopedTestCodec TestCodec;

	RunConnectionCase(*this, TEXT("No mode selected"), FPacketCompressionMode(), [](FScopedPacketCompressionSettings& Settings)
		{
		});

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWebSocketPacketCompressionServerModeTest, "System.Engine.Net.WebSocket.PacketCompression.ServerSelectedMode",
									UE::Net::Private::WebSocketPacketCompressionTests::TestFlags)

bool FWebSocketPacketCompressionServerModeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::Private::WebSocketPacketCompressionTests;

	FScopedTestCodec TestCodec;

	if (!TestTrue(TEXT("The test codec registers"), TestCodec.Codec != FPacketCompressionCodecId::Default))
	{
		return false;
	}

	for (const FPacketCompressionMode& CurMode : { MakeMode(TestCodec.Codec, TestCodec.Codec), MakeMode(TestCodec.Codec, FPacketCompressionCodecId::None),
													MakeMode(FPacketCompressionCodecId::None, TestCodec.Codec), MakeMode(FPacketCompressionCodecId::None, FPacketCompressionCodecId::None) })
	{
		const FString Context = FString::Printf(TEXT("Server selects ServerToClient=%s, ClientToServer=%s"), *LexToString(CurMode.ServerToClient),
												*LexToString(CurMode.ClientToServer));

		RunConnectionCase(*this, Context, CurMode, [CurMode](FScopedPacketCompressionSettings& Settings)
			{
				Settings.ForceMode(CurMode);
			});
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWebSocketPacketCompressionRequestedModeTest, "System.Engine.Net.WebSocket.PacketCompression.ClientRequestedMode",
									UE::Net::Private::WebSocketPacketCompressionTests::TestFlags)

bool FWebSocketPacketCompressionRequestedModeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::Private::WebSocketPacketCompressionTests;

	FScopedTestCodec TestCodec;
	const FPacketCompressionMode RequestedMode = MakeMode(TestCodec.Codec, TestCodec.Codec);

	RunConnectionCase(*this, TEXT("Allowed request"), RequestedMode, [RequestedMode](FScopedPacketCompressionSettings& Settings)
		{
			Settings.AllowRequestedMode(RequestedMode);
			Settings.SetRequestedMode(RequestedMode);
		});

	RunConnectionCase(*this, TEXT("Request the server does not allow"), FPacketCompressionMode(), [RequestedMode](FScopedPacketCompressionSettings& Settings)
		{
			Settings.SetRequestedMode(RequestedMode);
		});

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWebSocketPacketCompressionTwoClientsTest, "System.Engine.Net.WebSocket.PacketCompression.TwoClientsHandshakingTogether",
									UE::Net::Private::WebSocketPacketCompressionTests::TestFlags)

bool FWebSocketPacketCompressionTwoClientsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::Private::WebSocketPacketCompressionTests;

	FScopedTestCodec TestCodec;
	FScopedPacketCompressionSettings Settings;
	const FPacketCompressionMode RequestedMode = MakeMode(TestCodec.Codec, TestCodec.Codec);
	FWebSocketTestSession Session;

	Settings.AllowRequestedMode(RequestedMode);

	if (!Session.Listen(*this))
	{
		return false;
	}

	ExpectChallengeWarnings(*this, 2);

	// Both WebSocket connections exist on the server before either handshake passes its challenge
	Settings.SetRequestedMode(RequestedMode);

	const int32 RequestingClient = Session.Connect(*this);

	Settings.SetRequestedMode(FPacketCompressionMode());

	const int32 DefaultClient = Session.Connect(*this);

	if (RequestingClient == INDEX_NONE || DefaultClient == INDEX_NONE)
	{
		return false;
	}

	if (!TestTrue(TEXT("Both clients finish the handshake"), Session.TickUntil([&Session, RequestingClient, DefaultClient]()
		{
			return Session.IsConnected(RequestingClient) && Session.IsConnected(DefaultClient);
		})))
	{
		return false;
	}

	TestModes(*this, Session, RequestingClient, TEXT("Requesting client"), RequestedMode);
	TestModes(*this, Session, DefaultClient, TEXT("Default client"), FPacketCompressionMode());
	TestMessagesBothWays(*this, Session, RequestingClient, TEXT("Requesting client"));
	TestMessagesBothWays(*this, Session, DefaultClient, TEXT("Default client"));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && USE_LIBWEBSOCKET
