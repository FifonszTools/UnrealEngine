// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/StatelessConnectHandlerComponentTestUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Drives the EHandshakeVersion::DictionaryIndex additions of StatelessConnectHandlerComponent: the server-selected compression dictionary
 * index in the final handshake (Ack) packet, its transfer to the UNetConnection, and the PacketHandler notification.
 *
 * Tests of the existing handshake (up to EHandshakeVersion 4) are in StatelessConnectHandlerComponentTests.cpp, and are unchanged.
 */
struct FStatelessConnectHandlerComponentDictionaryIndexTestAccess
{
	using FAccess = FStatelessConnectHandlerComponentTestAccess;
	using EHandshakeVersion = UE::Net::EHandshakeVersion;
	using EHandshakePacketType = UE::Net::EHandshakePacketType;

	/** Writes an ack with an independent golden layout: the existing ack, then the uint8 dictionary index from v5 */
	static void WriteGoldenAck(StatelessConnectHandlerComponent& Writer, EHandshakeVersion Version, uint8 DictionaryIndex, FBitWriter& OutPacket)
	{
		FAccess::WriteGoldenBody(Writer, EHandshakePacketType::Ack, Version, OutPacket);

		if (static_cast<uint8>(Version) >= 5)
		{
			OutPacket << DictionaryIndex;
		}
	}

	/** Writes a golden ack, adds the random data, and parses it clientside */
	static bool WriteAndParseGoldenAck(EHandshakeVersion Version, uint8 DictionaryIndex, int32 RandomDataBytes, FAccess::FParsedHandshakeData& OutData)
	{
		FAccess::FTestComponent Writer(UE::Handler::Mode::Server);
		FAccess::FTestComponent Reader(UE::Handler::Mode::Client);
		FBitWriter Packet(0, true);

		WriteGoldenAck(Writer.Component, Version, DictionaryIndex, Packet);
		FAccess::FinishPacket(Packet, RandomDataBytes);

		return FAccess::ParsePacket(Reader.Component, Packet, Version, OutData);
	}

	static void SetChallengeDictionaryIndex(StatelessConnectHandlerComponent& Connectionless, uint8 DictionaryIndex)
	{
		Connectionless.LastChallengeDictionaryIndex = DictionaryIndex;
	}
};

namespace UE::Net::Private::StatelessHandshakeTests
{
	using FIndexAccess = FStatelessConnectHandlerComponentDictionaryIndexTestAccess;

	static constexpr EHandshakeVersion V5 = EHandshakeVersion(5);

	/** Records the dictionary index notifications */
	class FRecordingComponent : public HandlerComponent
	{
	public:
		TArray<uint8> ReceivedDictionaryIndices;

		/** PacketHandler::AddHandler refuses a second component with the same name, so each instance needs its own */
		explicit FRecordingComponent(FName InName)
			: HandlerComponent(InName)
		{
		}

		virtual void Initialize() override
		{
		}

		virtual bool IsValid() const override
		{
			return true;
		}

		virtual int32 GetReservedPacketBits() const override
		{
			return 0;
		}

		virtual void NotifyDictionaryIndex(uint8 DictionaryIndex) override
		{
			ReceivedDictionaryIndices.Add(DictionaryIndex);
		}
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5RoundTripTest, "System.Engine.Net.StatelessHandshake.V5DictionaryIndex.RoundTrip",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5RoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	for (int32 CurIndex : { 0, 1, 7, 255 })
	{
		for (int32 RandomBytes : { 8, 12, 16 })
		{
			FAccess::FParsedHandshakeData Parsed;
			const FString Context = FString::Printf(TEXT("v5 ack with index %d and %d random bytes"), CurIndex, RandomBytes);

			TestTrue(Context + TEXT(" parses"), FIndexAccess::WriteAndParseGoldenAck(V5, static_cast<uint8>(CurIndex), RandomBytes, Parsed));
			TestEqual(Context + TEXT(" index"), static_cast<int32>(Parsed.DictionaryIndex), CurIndex);
			TestEqual(Context + TEXT(" packet type"), static_cast<int32>(Parsed.HandshakePacketType), static_cast<int32>(EHandshakePacketType::Ack));
			TestEqual(Context + TEXT(" timestamp"), Parsed.Timestamp, -1.0);
			TestTrue(Context + TEXT(" cookie"), FAccess::IsCookie(Parsed.Cookie, FAccess::TestCookieSeed));
		}
	}

	// An older ack has no index, so the client uses index 0
	for (EHandshakeVersion Version : { V3, V4 })
	{
		FAccess::FParsedHandshakeData Parsed;

		TestTrue(FString::Printf(TEXT("v%u ack parses"), static_cast<uint32>(Version)), FIndexAccess::WriteAndParseGoldenAck(Version, 9, 12, Parsed));
		TestEqual(FString::Printf(TEXT("v%u ack has index 0"), static_cast<uint32>(Version)), static_cast<int32>(Parsed.DictionaryIndex), 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5SizeTest, "System.Engine.Net.StatelessHandshake.V5DictionaryIndex.PacketSize",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5SizeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	// A rejected ack can overflow the FBitReader, which logs an error, or fail the size check first - the rejection is what this test checks.
	// The overflow is an ensure by default, which this test must not depend on.
	FScopedCVarInt EnsureOnOverflowCVar(TEXT("net.BitReader.EnsureOnOverflow"), 0);

	AddExpectedErrorPlain(TEXT("FBitReader::SetOverflowed() called"), EAutomationExpectedErrorFlags::Contains, -1);

	// The index moves the accepted size range by exactly its own size: a v5 ack parses for the same random data lengths as a v4 ack
	bool bAllMatch = true;
	int32 NumParsedV5 = 0;

	for (int32 RandomBytes=0; RandomBytes<=24; RandomBytes++)
	{
		FAccess::FParsedHandshakeData ParsedV4;
		FAccess::FParsedHandshakeData ParsedV5;

		const bool bParsedV4 = FIndexAccess::WriteAndParseGoldenAck(V4, 0, RandomBytes, ParsedV4);
		const bool bParsedV5 = FIndexAccess::WriteAndParseGoldenAck(V5, 3, RandomBytes, ParsedV5);

		bAllMatch = bAllMatch && bParsedV4 == bParsedV5 && (!bParsedV5 || ParsedV5.DictionaryIndex == 3);
		NumParsedV5 += bParsedV5 ? 1 : 0;
	}

	TestTrue(TEXT("A v5 ack parses for the same random data lengths as a v4 ack, with its index"), bAllMatch);

	// CapHandshakePacket picks 8 to 16 random bytes, so at least those 9 lengths must parse - matching while nothing parses is a failure
	TestTrue(FString::Printf(TEXT("A v5 ack parses for at least 9 random data lengths (got %d)"), NumParsedV5), NumParsedV5 >= 9);

	// Every random data length CapHandshakePacket picks must parse, with the index intact
	FAccess::FTestComponent Writer(UE::Handler::Mode::Server);
	FAccess::FTestComponent Reader(UE::Handler::Mode::Client);
	bool bAllParsed = true;

	for (int32 Iteration=0; Iteration<128; Iteration++)
	{
		FBitWriter Packet(0, true);
		FAccess::FParsedHandshakeData Parsed;

		FIndexAccess::WriteGoldenAck(Writer.Component, V5, 200, Packet);
		FAccess::CapHandshakePacket(Writer.Component, Packet, V5);

		bAllParsed = bAllParsed && FAccess::ParsePacket(Reader.Component, Packet, V5, Parsed) && Parsed.DictionaryIndex == 200;
	}

	TestTrue(TEXT("Every capped v5 ack parses, with its index"), bAllParsed);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5OtherPacketsTest, "System.Engine.Net.StatelessHandshake.V5DictionaryIndex.OtherPacketsUnchanged",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5OtherPacketsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	// Only the ack changes at v5: every other packet type parses at v5 exactly as at v4, for every random data length
	for (EHandshakePacketType CurType : AllPacketTypes)
	{
		if (CurType == EHandshakePacketType::Ack)
		{
			continue;
		}

		const UE::Handler::Mode ReaderMode = FAccess::ReceiverMode(CurType);
		bool bAllMatch = true;
		int32 NumParsedV5 = 0;

		for (int32 RandomBytes=0; RandomBytes<=20; RandomBytes++)
		{
			FAccess::FParsedHandshakeData ParsedV4;
			FAccess::FParsedHandshakeData ParsedV5;

			const bool bParsedV4 = FAccess::WriteAndParseGolden(CurType, V4, RandomBytes, ReaderMode, ParsedV4, ModifierFor(CurType));
			const bool bParsedV5 = FAccess::WriteAndParseGolden(CurType, V5, RandomBytes, ReaderMode, ParsedV5, ModifierFor(CurType));

			bAllMatch = bAllMatch && bParsedV4 == bParsedV5 && ParsedV5.DictionaryIndex == 0;
			NumParsedV5 += bParsedV5 ? 1 : 0;
		}

		TestTrue(FString::Printf(TEXT("%s parses the same at v5 as at v4"), LexPacketType(CurType)), bAllMatch);
		TestTrue(FString::Printf(TEXT("%s parses for some random data length (got %d)"), LexPacketType(CurType), NumParsedV5), NumParsedV5 > 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5UpgradeMatrixTest, "System.Engine.Net.StatelessHandshake.V5DictionaryIndex.UpgradeMatrix",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5UpgradeMatrixTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	struct FCase
	{
		const TCHAR* Name;
		int32 ServerMin;
		int32 ServerCur;
		int32 ClientMin;
		int32 ClientCur;
		bool bExpectValid;
		int32 ExpectedTarget;
	};

	// The server picks the lower of the two current versions; the index is only sent when that version is v5 or later
	const FCase Cases[] =
	{
		{ TEXT("Both v5"),							3, 5,	3, 5,	true,	5 },
		{ TEXT("v5 server, v4 client"),				3, 5,	3, 4,	true,	4 },
		{ TEXT("v4 server, v5 client"),				3, 4,	3, 5,	true,	4 },
		{ TEXT("v5 server, v3 client"),				3, 5,	3, 3,	true,	3 },
		{ TEXT("v5 server requiring v5, v4 client"),	5, 5,	3, 4,	false,	0 },
		{ TEXT("v4 server, client requiring v5"),	3, 4,	5, 5,	false,	0 },
	};

	for (const FCase& CurCase : Cases)
	{
		FScopedCVarInt MinCVar(TEXT("net.MinHandshakeVersion"), CurCase.ServerMin);
		FScopedCVarInt CurCVar(TEXT("net.CurrentHandshakeVersion"), CurCase.ServerCur);
		FAccess::FTestComponent Server(UE::Handler::Mode::Server);
		EHandshakeVersion TargetVersion = EHandshakeVersion::Original;

		const bool bValid = FAccess::CheckVersion(Server.Component, EHandshakeVersion(CurCase.ClientMin), EHandshakeVersion(CurCase.ClientCur),
													TargetVersion);

		TestEqual(FString::Printf(TEXT("%s is accepted"), CurCase.Name), bValid, CurCase.bExpectValid);

		if (bValid && CurCase.bExpectValid)
		{
			FAccess::FParsedHandshakeData Parsed;
			const int32 ExpectedIndex = static_cast<int32>(TargetVersion) >= 5 ? 9 : 0;

			TestEqual(FString::Printf(TEXT("%s target version"), CurCase.Name), static_cast<int32>(TargetVersion), CurCase.ExpectedTarget);
			TestTrue(FString::Printf(TEXT("%s ack parses"), CurCase.Name), FIndexAccess::WriteAndParseGoldenAck(TargetVersion, 9, 12, Parsed));
			TestEqual(FString::Printf(TEXT("%s ack index"), CurCase.Name), static_cast<int32>(Parsed.DictionaryIndex), ExpectedIndex);
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5InitFromConnectionlessTest,
									"System.Engine.Net.StatelessHandshake.V5DictionaryIndex.InitFromConnectionless",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5InitFromConnectionlessTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	FAccess::FTestComponent Connectionless(UE::Handler::Mode::Server);
	FAccess::FTestComponent Connection(UE::Handler::Mode::Server);
	TSharedPtr<FRecordingComponent> Recorder = MakeShared<FRecordingComponent>(FName(TEXT("DictionaryIndexTestComponent")));
	TSharedPtr<HandlerComponent> RecorderBase = Recorder;

	Connection.Handler.AddHandler(RecorderBase, true);

	// The new connection takes the index of the handshake, and passes it to its components
	FAccess::SetConnectionlessHandshake(Connectionless.Component, false, V5, 4, 50);
	FIndexAccess::SetChallengeDictionaryIndex(Connectionless.Component, 3);
	FAccess::InitFromConnectionless(Connection.Component, Connectionless.Component);

	TestEqual(TEXT("The connection uses the handshake index"), static_cast<int32>(Connection.Component.GetChallengeDictionaryIndex()), 3);
	TestEqual(TEXT("The components are notified once"), Recorder->ReceivedDictionaryIndices.Num(), 1);
	TestTrue(TEXT("The components receive the handshake index"), Recorder->ReceivedDictionaryIndices.Num() == 1 &&
				Recorder->ReceivedDictionaryIndices[0] == 3);

	// A restarted handshake keeps the index the connection started with, as the client does
	FAccess::SetConnectionlessHandshake(Connectionless.Component, true, V5, 4, 50);
	FIndexAccess::SetChallengeDictionaryIndex(Connectionless.Component, 0);
	FAccess::InitFromConnectionless(Connection.Component, Connectionless.Component);

	TestEqual(TEXT("A restarted handshake keeps the index"), static_cast<int32>(Connection.Component.GetChallengeDictionaryIndex()), 3);
	TestEqual(TEXT("A restarted handshake does not notify the components"), Recorder->ReceivedDictionaryIndices.Num(), 1);

	// ResetChallengeData clears the index of the connectionless handler, for the next handshake
	FIndexAccess::SetChallengeDictionaryIndex(Connectionless.Component, 5);
	Connectionless.Component.ResetChallengeData();

	TestEqual(TEXT("ResetChallengeData clears the index"), static_cast<int32>(Connectionless.Component.GetChallengeDictionaryIndex()), 0);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeV5NotifyTest, "System.Engine.Net.StatelessHandshake.V5DictionaryIndex.PacketHandlerNotify",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeV5NotifyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	PacketHandler Handler;
	TSharedPtr<FRecordingComponent> FirstComponent = MakeShared<FRecordingComponent>(FName(TEXT("DictionaryIndexTestComponent1")));
	TSharedPtr<FRecordingComponent> SecondComponent = MakeShared<FRecordingComponent>(FName(TEXT("DictionaryIndexTestComponent2")));
	TSharedPtr<HandlerComponent> FirstBase = FirstComponent;
	TSharedPtr<HandlerComponent> SecondBase = SecondComponent;

	Handler.Mode = UE::Handler::Mode::Client;
	Handler.AddHandler(FirstBase, true);
	Handler.AddHandler(SecondBase, true);

	Handler.NotifyDictionaryIndex(4);
	Handler.NotifyDictionaryIndex(0);

	for (const TSharedPtr<FRecordingComponent>& CurComponent : { FirstComponent, SecondComponent })
	{
		TestTrue(TEXT("Every component receives every index, in order"), CurComponent->ReceivedDictionaryIndices.Num() == 2 &&
					CurComponent->ReceivedDictionaryIndices[0] == 4 && CurComponent->ReceivedDictionaryIndices[1] == 0);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
