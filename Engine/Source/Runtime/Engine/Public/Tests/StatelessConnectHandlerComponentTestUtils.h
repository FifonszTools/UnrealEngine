// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/IConsoleManager.h"
#include "IPAddress.h"
#include "Misc/NetworkVersion.h"
#include "PacketHandler.h"
#include "PacketHandlers/StatelessConnectHandlerComponent.h"
#include "Serialization/BitReader.h"
#include "Serialization/BitWriter.h"

/**
 * Drives the private packet format, parser and version checks of StatelessConnectHandlerComponent, without a UNetDriver or socket.
 *
 * The packet writers here are independent of the component's Send* functions: they write the wire layout those functions produce,
 * so a change to the layout fails the tests.
 */
struct FStatelessConnectHandlerComponentTestAccess
{
	using EHandshakeVersion = UE::Net::EHandshakeVersion;
	using EHandshakePacketType = UE::Net::EHandshakePacketType;
	using EHandshakePacketModifier = UE::Net::EHandshakePacketModifier;
	using FParsedHandshakeData = StatelessConnectHandlerComponent::FParsedHandshakeData;

	static constexpr uint8 TestSentPacketCount = 7;
	static constexpr uint32 TestClientID = 5;
	static constexpr double TestChallengeTimestamp = 12.5;
	static constexpr uint8 TestCookieSeed = 1;
	static constexpr uint8 TestOrigCookieSeed = 100;

	/** A component attached to a standalone PacketHandler, so that Handler->Mode is valid */
	struct FTestComponent
	{
		PacketHandler Handler;
		StatelessConnectHandlerComponent Component;

		explicit FTestComponent(UE::Handler::Mode InMode)
		{
			Handler.Mode = InMode;
			Component.Handler = &Handler;
		}
	};

	static void FillCookie(uint8 (&OutCookie)[COOKIE_BYTE_SIZE], uint8 Seed)
	{
		for (int32 ByteIdx=0; ByteIdx<COOKIE_BYTE_SIZE; ByteIdx++)
		{
			OutCookie[ByteIdx] = static_cast<uint8>(Seed + ByteIdx);
		}
	}

	static bool IsCookie(const uint8 (&Cookie)[COOKIE_BYTE_SIZE], uint8 Seed)
	{
		uint8 Expected[COOKIE_BYTE_SIZE];

		FillCookie(Expected, Seed);

		return FMemory::Memcmp(Cookie, Expected, COOKIE_BYTE_SIZE) == 0;
	}

	static void BeginHandshakePacket(StatelessConnectHandlerComponent& Writer, FBitWriter& Packet, EHandshakePacketType PacketType,
										EHandshakeVersion Version, EHandshakePacketModifier Modifier=EHandshakePacketModifier::None)
	{
		Writer.BeginHandshakePacket(Packet, PacketType, Version, TestSentPacketCount, TestClientID, Modifier);
	}

	/**
	 * Writes a handshake packet body (no random data or termination bit) with the layout of the Send* functions up to EHandshakeVersion 4:
	 *	Initial:			header, SecretIdPad bit, 28 zero bytes
	 *	Challenge:			header, SecretId bit, Timestamp, Cookie
	 *	Response:			header, SecretId bit, Timestamp, Cookie
	 *	RestartResponse:	header (restart bit), SecretId bit, Timestamp, Cookie, OrigCookie
	 *	Ack:				header, 1 bit, Timestamp -1.0, Cookie
	 *	RestartHandshake:	header (restart bit)
	 *	VersionUpgrade:		header
	 */
	static void WriteGoldenBody(StatelessConnectHandlerComponent& Writer, EHandshakePacketType PacketType, EHandshakeVersion Version,
								FBitWriter& OutPacket, EHandshakePacketModifier Modifier=EHandshakePacketModifier::None)
	{
		uint8 Cookie[COOKIE_BYTE_SIZE];
		uint8 OrigCookie[COOKIE_BYTE_SIZE];

		FillCookie(Cookie, TestCookieSeed);
		FillCookie(OrigCookie, TestOrigCookieSeed);

		const bool bRestartResponse = PacketType == EHandshakePacketType::RestartResponse;
		const EHandshakePacketModifier HeaderModifier = bRestartResponse ? EHandshakePacketModifier::RestartHandshake : Modifier;

		BeginHandshakePacket(Writer, OutPacket, PacketType, Version, HeaderModifier);

		switch (PacketType)
		{
		case EHandshakePacketType::InitialPacket:
		{
			uint8 PacketSizeFiller[28] = {};

			OutPacket.WriteBit(0);
			OutPacket.Serialize(PacketSizeFiller, UE_ARRAY_COUNT(PacketSizeFiller));
			break;
		}
		case EHandshakePacketType::Challenge:
		case EHandshakePacketType::Response:
		case EHandshakePacketType::RestartResponse:
		{
			double Timestamp = TestChallengeTimestamp;

			OutPacket.WriteBit(1);
			OutPacket << Timestamp;
			OutPacket.Serialize(Cookie, COOKIE_BYTE_SIZE);

			if (bRestartResponse)
			{
				OutPacket.Serialize(OrigCookie, COOKIE_BYTE_SIZE);
			}

			break;
		}
		case EHandshakePacketType::Ack:
		{
			double Timestamp = -1.0;

			OutPacket.WriteBit(1);
			OutPacket << Timestamp;
			OutPacket.Serialize(Cookie, COOKIE_BYTE_SIZE);
			break;
		}
		default:
			break;
		}
	}

	/**
	 * Appends random data and the termination bit, which CapHandshakePacket also adds. Unlike CapHandshakePacket, the random data length
	 * is fixed and can be any value (including lengths CapHandshakePacket never picks), the body size is not checked, and
	 * SentHandshakePacketCount does not change.
	 */
	static void FinishPacket(FBitWriter& Packet, int32 RandomDataBytes)
	{
		for (int32 ByteIdx=0; ByteIdx<RandomDataBytes; ByteIdx++)
		{
			uint8 RandomByte = 0xAB;

			Packet << RandomByte;
		}

		Packet.WriteBit(1);
	}

	/**
	 * Skips the magic header and the SessionID/ClientID bits, then runs ParseHandshakePacket, after the PacketHandler removed the termination bit.
	 * SessionBitsVersion decides if the SessionID/ClientID bits are present. Incoming decides that from LastRemoteHandshakeVersion, and
	 * IncomingConnectionless from the local net.CurrentHandshakeVersion, so pass the version the receiving path would use.
	 */
	static bool ParsePacket(StatelessConnectHandlerComponent& Reader, const FBitWriter& Packet, EHandshakeVersion SessionBitsVersion,
							FParsedHandshakeData& OutData, int64 DropBits=0)
	{
		FBitReader PacketReader(const_cast<uint8*>(Packet.GetData()), Packet.GetNumBits() - 1 - DropBits);
		uint32 SkippedBits = 0;

		if (Reader.MagicHeader.Num() > 0)
		{
			PacketReader.SerializeBits(&SkippedBits, Reader.MagicHeader.Num());
		}

		if (SessionBitsVersion >= EHandshakeVersion::SessionClientId)
		{
			PacketReader.SerializeBits(&SkippedBits, StatelessConnectHandlerComponent::SessionIDSizeBits);
			PacketReader.SerializeBits(&SkippedBits, StatelessConnectHandlerComponent::ClientIDSizeBits);
		}

		const bool bHandshakeBit = !!PacketReader.ReadBit();

		return bHandshakeBit && Reader.ParseHandshakePacket(PacketReader, OutData);
	}

	/** Parses from a reader positioned after the handshake bit */
	static bool ParseRaw(StatelessConnectHandlerComponent& Reader, FBitReader& Packet, FParsedHandshakeData& OutData)
	{
		return Reader.ParseHandshakePacket(Packet, OutData);
	}

	/** The mode of the side which receives each packet type */
	static UE::Handler::Mode ReceiverMode(EHandshakePacketType PacketType)
	{
		const bool bServerReceives = PacketType == EHandshakePacketType::InitialPacket || PacketType == EHandshakePacketType::Response ||
										PacketType == EHandshakePacketType::RestartResponse;

		return bServerReceives ? UE::Handler::Mode::Server : UE::Handler::Mode::Client;
	}

	static UE::Handler::Mode OtherMode(UE::Handler::Mode Mode)
	{
		return Mode == UE::Handler::Mode::Client ? UE::Handler::Mode::Server : UE::Handler::Mode::Client;
	}

	/** Writes a golden packet with the given random data length, and parses it with a reader of the given mode */
	static bool WriteAndParseGolden(EHandshakePacketType PacketType, EHandshakeVersion Version, int32 RandomDataBytes, UE::Handler::Mode ReaderMode,
									FParsedHandshakeData& OutData, EHandshakePacketModifier Modifier=EHandshakePacketModifier::None)
	{
		FTestComponent Writer(OtherMode(ReaderMode));
		FTestComponent Reader(ReaderMode);
		FBitWriter Packet(0, true);

		WriteGoldenBody(Writer.Component, PacketType, Version, Packet, Modifier);
		FinishPacket(Packet, RandomDataBytes);

		return ParsePacket(Reader.Component, Packet, Version, OutData);
	}

	/**
	 * Bit position of a header byte written by BeginHandshakePacket: 0 = MinVersion, 1 = CurVersion, 2 = packet type, 3 = sent packet count.
	 * Only for packets of EHandshakeVersion::SessionClientId (3) or later, which have the SessionID and ClientID bits.
	 */
	static int64 HeaderBytePos(const StatelessConnectHandlerComponent& Writer, int32 HeaderByteIdx)
	{
		// MagicHeader + SessionID + ClientID + HandshakeBit + RestartHandshakeBit
		return Writer.MagicHeader.Num() + StatelessConnectHandlerComponent::SessionIDSizeBits + StatelessConnectHandlerComponent::ClientIDSizeBits +
				2 + (HeaderByteIdx * 8);
	}

	static void SetPacketByte(FBitWriter& Packet, int64 BitPos, uint8 Value)
	{
		uint8* PacketData = Packet.GetData();

		for (int32 BitIdx=0; BitIdx<8; BitIdx++)
		{
			const int64 TargetBit = BitPos + BitIdx;
			const uint8 Mask = static_cast<uint8>(1 << (TargetBit & 7));

			if (Value & (1 << BitIdx))
			{
				PacketData[TargetBit >> 3] |= Mask;
			}
			else
			{
				PacketData[TargetBit >> 3] &= ~Mask;
			}
		}
	}

	static bool CheckVersion(StatelessConnectHandlerComponent& Server, EHandshakeVersion RemoteMinVersion, EHandshakeVersion RemoteCurVersion,
								EHandshakeVersion& OutTargetVersion, uint32 RemoteNetworkVersion=FNetworkVersion::GetLocalNetworkVersion(),
								EEngineNetworkRuntimeFeatures RemoteFeatures=EEngineNetworkRuntimeFeatures::None)
	{
		FParsedHandshakeData HandshakeData;

		HandshakeData.RemoteMinVersion = RemoteMinVersion;
		HandshakeData.RemoteCurVersion = RemoteCurVersion;
		HandshakeData.RemoteNetworkVersion = RemoteNetworkVersion;
		HandshakeData.RemoteNetworkFeatures = RemoteFeatures;

		return Server.CheckVersion(HandshakeData, OutTargetVersion);
	}

	static void GenerateCookie(const StatelessConnectHandlerComponent& Server, const TSharedPtr<const FInternetAddr>& Address, uint8 SecretId,
								double Timestamp, uint8 (&OutCookie)[COOKIE_BYTE_SIZE])
	{
		Server.GenerateCookie(Address, SecretId, Timestamp, OutCookie);
	}

	static void UpdateSecret(StatelessConnectHandlerComponent& Server)
	{
		Server.UpdateSecret();
	}

	static uint8 GetActiveSecret(const StatelessConnectHandlerComponent& Server)
	{
		return Server.ActiveSecret;
	}

	/** The number of SessionID + ClientID bits, from EHandshakeVersion::SessionClientId */
	static int32 GetSessionClientIdBits()
	{
		return static_cast<int32>(StatelessConnectHandlerComponent::SessionIDSizeBits + StatelessConnectHandlerComponent::ClientIDSizeBits);
	}

	static int32 GetAdjustedSizeBits(const StatelessConnectHandlerComponent& Component, int32 InSizeBits, EHandshakeVersion Version)
	{
		return Component.GetAdjustedSizeBits(InSizeBits, Version);
	}

	static void CapHandshakePacket(StatelessConnectHandlerComponent& Component, FBitWriter& Packet, EHandshakeVersion Version)
	{
		Component.CapHandshakePacket(Packet, Version);
	}

	static uint8 GetSentHandshakePacketCount(const StatelessConnectHandlerComponent& Component)
	{
		return Component.SentHandshakePacketCount;
	}

	static void SetMagicHeader(StatelessConnectHandlerComponent& Component, uint32 Bits, int32 NumBits)
	{
		Component.MagicHeader.Init(false, NumBits);

		for (int32 BitIdx=0; BitIdx<NumBits; BitIdx++)
		{
			Component.MagicHeader[BitIdx] = !!(Bits & (1u << BitIdx));
		}

		// Kept in step with MagicHeader, as the constructor does
		Component.MagicHeaderUint = NumBits > 0 ? *static_cast<uint32*>(Component.MagicHeader.GetData()) : 0;
	}

	/** Writes the component's magic header (from net.MagicHeader), which BeginHandshakePacket writes first at every handshake version */
	static void WriteMagicHeader(StatelessConnectHandlerComponent& Component, FBitWriter& Packet)
	{
		if (Component.MagicHeader.Num() > 0)
		{
			Packet.SerializeBits(Component.MagicHeader.GetData(), Component.MagicHeader.Num());
		}
	}

	static void InitFromConnectionless(StatelessConnectHandlerComponent& Connection, StatelessConnectHandlerComponent& Connectionless)
	{
		Connection.InitFromConnectionless(&Connectionless);
	}

	static void SetConnectionlessHandshake(StatelessConnectHandlerComponent& Connectionless, bool bRestarted, EHandshakeVersion Version, uint32 ClientID,
											uint8 CookieSeed)
	{
		Connectionless.bRestartedHandshake = bRestarted;
		Connectionless.LastRemoteHandshakeVersion = Version;
		Connectionless.CachedClientID = ClientID;
		FillCookie(Connectionless.AuthorisedCookie, CookieSeed);
	}

	static EHandshakeVersion GetLastRemoteHandshakeVersion(const StatelessConnectHandlerComponent& Component)
	{
		return Component.LastRemoteHandshakeVersion;
	}

	static uint32 GetCachedClientID(const StatelessConnectHandlerComponent& Component)
	{
		return Component.CachedClientID;
	}

	static bool HasAuthorisedCookie(const StatelessConnectHandlerComponent& Component, uint8 Seed)
	{
		return IsCookie(Component.AuthorisedCookie, Seed);
	}
};

namespace UE::Net::Private::StatelessHandshakeTests
{
	using FAccess = FStatelessConnectHandlerComponentTestAccess;
	using EHandshakeVersion = UE::Net::EHandshakeVersion;
	using EHandshakePacketType = UE::Net::EHandshakePacketType;
	using EHandshakePacketModifier = UE::Net::EHandshakePacketModifier;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
														EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter;

	// Named by number, so these tests do not depend on enum values which later versions add
	static constexpr EHandshakeVersion V3 = EHandshakeVersion(3);
	static constexpr EHandshakeVersion V4 = EHandshakeVersion(4);

	static constexpr EHandshakePacketType AllPacketTypes[] =
	{
		EHandshakePacketType::InitialPacket, EHandshakePacketType::Challenge, EHandshakePacketType::Response, EHandshakePacketType::Ack,
		EHandshakePacketType::RestartHandshake, EHandshakePacketType::RestartResponse, EHandshakePacketType::VersionUpgrade
	};

	/** Sets an int CVar for the lifetime of the object, and reports whether the value took effect */
	struct FScopedCVarInt
	{
		IConsoleVariable* CVar = nullptr;
		int32 OldValue = 0;
		uint32 OldSetBy = 0;
		bool bApplied = false;
		bool bSetAccepted = false;

		FScopedCVarInt(const TCHAR* Name, int32 Value)
		{
			CVar = IConsoleManager::Get().FindConsoleVariable(Name);

			if (CVar != nullptr)
			{
				OldValue = CVar->GetInt();
				OldSetBy = static_cast<uint32>(CVar->GetFlags()) & ECVF_SetByMask;
				CVar->Set(Value, ECVF_SetByCode);
				bApplied = CVar->GetInt() == Value;
				bSetAccepted = (static_cast<uint32>(CVar->GetFlags()) & ECVF_SetByMask) == static_cast<uint32>(ECVF_SetByCode);
			}
		}

		~FScopedCVarInt()
		{
			// A set which a higher priority refused changed nothing, and a restore would only log the refusal again
			if (CVar != nullptr && bSetAccepted)
			{
				// With CVar history, removing the SetByCode entry restores the old value and priority exactly, and leaves no entry behind
				CVar->Unset(ECVF_SetByCode);

				// Without history Unset does nothing: restore the value, then the old set-by priority, or a later ini or hotfix change at a
				// lower priority than SetByCode is ignored
				if (CVar->GetInt() != OldValue || (static_cast<uint32>(CVar->GetFlags()) & ECVF_SetByMask) != OldSetBy)
				{
					CVar->Set(OldValue, ECVF_SetByCode);

					const uint32 OtherFlags = static_cast<uint32>(CVar->GetFlags()) & ~static_cast<uint32>(ECVF_SetByMask);
					CVar->SetFlags(static_cast<EConsoleVariableFlags>(OtherFlags | OldSetBy));
				}
			}
		}
	};

	inline const TCHAR* LexPacketType(EHandshakePacketType PacketType)
	{
		switch (PacketType)
		{
		case EHandshakePacketType::InitialPacket:		return TEXT("InitialPacket");
		case EHandshakePacketType::Challenge:			return TEXT("Challenge");
		case EHandshakePacketType::Response:			return TEXT("Response");
		case EHandshakePacketType::Ack:					return TEXT("Ack");
		case EHandshakePacketType::RestartHandshake:	return TEXT("RestartHandshake");
		case EHandshakePacketType::RestartResponse:		return TEXT("RestartResponse");
		case EHandshakePacketType::VersionUpgrade:		return TEXT("VersionUpgrade");
		}

		return TEXT("Unknown");
	}

	inline EHandshakePacketModifier ModifierFor(EHandshakePacketType PacketType)
	{
		return PacketType == EHandshakePacketType::RestartHandshake ? EHandshakePacketModifier::RestartHandshake : EHandshakePacketModifier::None;
	}

	inline int32 GetMinHandshakeVersionCVar()
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("net.MinHandshakeVersion"));

		return CVar != nullptr ? CVar->GetInt() : -1;
	}

	/** The accepted random data lengths (bytes) of a packet type, which follow from the packet size ranges in ParseHandshakePacket */
	struct FRandomDataRange
	{
		EHandshakePacketType PacketType;
		int32 MinBytes;
		int32 MaxBytes;
	};
}

#endif // WITH_DEV_AUTOMATION_TESTS
