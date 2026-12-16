// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/StatelessConnectHandlerComponentTestUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Find.h"
#include "SocketSubsystem.h"

/**
 * System.Engine.Net.StatelessHandshake.Existing.*
 *
 * Pins the stateless handshake behavior up to EHandshakeVersion 4 (NetCLUpgradeMessage): packet layout, accepted packet sizes, parsing,
 * version negotiation, cookies and connection setup. These tests use only the component as it was before the handler data block, so they
 * run unchanged before and after that change.
 */
namespace UE::Net::Private::StatelessHandshakeTests
{
	// From Randomized, the size ranges of these types also accept the shorter Randomized packets, so their minimum is lower than what
	// CapHandshakePacket produces (8 bytes)
	static constexpr FRandomDataRange ExistingRandomDataRanges[] =
	{
		{ EHandshakePacketType::InitialPacket,		2, 16 },
		{ EHandshakePacketType::Challenge,			2, 16 },
		{ EHandshakePacketType::Response,			2, 16 },
		{ EHandshakePacketType::Ack,				2, 16 },
		{ EHandshakePacketType::RestartHandshake,	2, 16 },
		{ EHandshakePacketType::RestartResponse,	2, 16 },
		{ EHandshakePacketType::VersionUpgrade,		8, 16 },
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingRoundTripTest, "System.Engine.Net.StatelessHandshake.Existing.PacketRoundTrip",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	for (EHandshakeVersion CurVersion : { V3, V4 })
	{
		for (EHandshakePacketType CurType : AllPacketTypes)
		{
			const FString Context = FString::Printf(TEXT("%s v%u"), LexPacketType(CurType), static_cast<uint32>(CurVersion));
			FAccess::FParsedHandshakeData Parsed;
			const bool bParsed = FAccess::WriteAndParseGolden(CurType, CurVersion, 12, FAccess::ReceiverMode(CurType), Parsed, ModifierFor(CurType));

			TestTrue(Context + TEXT(" parses"), bParsed);
			TestEqual(Context + TEXT(" packet type"), static_cast<int32>(Parsed.HandshakePacketType), static_cast<int32>(CurType));
			TestEqual(Context + TEXT(" remote min version"), static_cast<int32>(Parsed.RemoteMinVersion), GetMinHandshakeVersionCVar());
			TestEqual(Context + TEXT(" remote cur version"), static_cast<int32>(Parsed.RemoteCurVersion), static_cast<int32>(CurVersion));
			TestEqual(Context + TEXT(" network version"), Parsed.RemoteNetworkVersion, FNetworkVersion::GetLocalNetworkVersion());
			TestEqual(Context + TEXT(" sent packet count"), static_cast<int32>(Parsed.RemoteSentHandshakePacketCount),
						static_cast<int32>(FAccess::TestSentPacketCount));
			TestEqual(Context + TEXT(" restart bit"), Parsed.bRestartHandshake,
						CurType == EHandshakePacketType::RestartHandshake || CurType == EHandshakePacketType::RestartResponse);

			switch (CurType)
			{
			case EHandshakePacketType::InitialPacket:
				TestEqual(Context + TEXT(" timestamp"), Parsed.Timestamp, 0.0);
				break;
			case EHandshakePacketType::Challenge:
			case EHandshakePacketType::Response:
			case EHandshakePacketType::RestartResponse:
				TestEqual(Context + TEXT(" timestamp"), Parsed.Timestamp, FAccess::TestChallengeTimestamp);
				TestEqual(Context + TEXT(" secret id"), static_cast<int32>(Parsed.SecretId), 1);
				TestTrue(Context + TEXT(" cookie"), FAccess::IsCookie(Parsed.Cookie, FAccess::TestCookieSeed));
				break;
			case EHandshakePacketType::Ack:
				TestTrue(Context + TEXT(" timestamp marks an ack"), Parsed.Timestamp < 0.0);
				TestTrue(Context + TEXT(" cookie"), FAccess::IsCookie(Parsed.Cookie, FAccess::TestCookieSeed));
				break;
			default:
				break;
			}

			if (CurType == EHandshakePacketType::RestartResponse)
			{
				TestTrue(Context + TEXT(" original cookie"), FAccess::IsCookie(Parsed.OrigCookie, FAccess::TestOrigCookieSeed));
			}
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingSizeRangeTest, "System.Engine.Net.StatelessHandshake.Existing.RandomDataSizeRanges",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingSizeRangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	for (EHandshakeVersion CurVersion : { V3, V4 })
	{
		for (const FRandomDataRange& CurRange : ExistingRandomDataRanges)
		{
			const EHandshakePacketType CurType = CurRange.PacketType;
			const int32 TestLengths[] = { CurRange.MinBytes - 1, CurRange.MinBytes, CurRange.MaxBytes, CurRange.MaxBytes + 1 };

			for (int32 CurLength : TestLengths)
			{
				FAccess::FParsedHandshakeData Parsed;
				const bool bExpectParse = CurLength >= CurRange.MinBytes && CurLength <= CurRange.MaxBytes;
				const bool bParsed = FAccess::WriteAndParseGolden(CurType, CurVersion, CurLength, FAccess::ReceiverMode(CurType), Parsed,
																	ModifierFor(CurType));

				TestEqual(FString::Printf(TEXT("%s v%u with %d random bytes parses"), LexPacketType(CurType), static_cast<uint32>(CurVersion),
											CurLength),
							bParsed, bExpectParse);
			}
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingRejectTest, "System.Engine.Net.StatelessHandshake.Existing.RejectedPackets",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingRejectTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	// Some of the packets below are shorter than the header the parser reads (the empty packet, and RestartHandshake truncated by 64 bits),
	// which overflows the FBitReader and logs an error - the parser rejecting them is what this test checks.
	// The overflow is an ensure by default, which this test must not depend on.
	FScopedCVarInt EnsureOnOverflowCVar(TEXT("net.BitReader.EnsureOnOverflow"), 0);

	AddExpectedErrorPlain(TEXT("FBitReader::SetOverflowed() called"), EAutomationExpectedErrorFlags::Contains, 0);

	FAccess::FParsedHandshakeData Parsed;

	// Restart handshake and version upgrade requests only go from server to client
	TestTrue(TEXT("RestartHandshake parses clientside"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::RestartHandshake, V4, 12, UE::Handler::Mode::Client, Parsed,
												EHandshakePacketModifier::RestartHandshake));
	TestFalse(TEXT("RestartHandshake is rejected serverside"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::RestartHandshake, V4, 12, UE::Handler::Mode::Server, Parsed,
												EHandshakePacketModifier::RestartHandshake));
	TestFalse(TEXT("RestartHandshake without the restart bit is rejected"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::RestartHandshake, V4, 12, UE::Handler::Mode::Client, Parsed));
	TestTrue(TEXT("VersionUpgrade parses clientside"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::VersionUpgrade, V4, 12, UE::Handler::Mode::Client, Parsed));
	TestFalse(TEXT("VersionUpgrade is rejected serverside"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::VersionUpgrade, V4, 12, UE::Handler::Mode::Server, Parsed));
	TestFalse(TEXT("VersionUpgrade with the restart bit is rejected"),
				FAccess::WriteAndParseGolden(EHandshakePacketType::VersionUpgrade, V4, 12, UE::Handler::Mode::Client, Parsed,
												EHandshakePacketModifier::RestartHandshake));

	struct FRelabelCase
	{
		const TCHAR* Name;
		EHandshakePacketType WrittenType;
		uint8 LabelType;
	};

	// The packet type must match the packet size, and must be a known type
	const FRelabelCase RelabelCases[] =
	{
		{ TEXT("RestartHandshake-sized packet labelled Ack"),		EHandshakePacketType::RestartHandshake,	static_cast<uint8>(EHandshakePacketType::Ack) },
		{ TEXT("Ack-sized packet labelled RestartResponse"),		EHandshakePacketType::Ack,				static_cast<uint8>(EHandshakePacketType::RestartResponse) },
		{ TEXT("RestartResponse-sized packet labelled Response"),	EHandshakePacketType::RestartResponse,	static_cast<uint8>(EHandshakePacketType::Response) },
		{ TEXT("Ack-sized packet labelled VersionUpgrade"),			EHandshakePacketType::Ack,				static_cast<uint8>(EHandshakePacketType::VersionUpgrade) },
		{ TEXT("Ack-sized packet with an unknown type"),			EHandshakePacketType::Ack,				static_cast<uint8>(EHandshakePacketType::Last) + 1 },
		{ TEXT("Ack-sized packet with type 255"),					EHandshakePacketType::Ack,				255 },
	};

	for (const FRelabelCase& CurCase : RelabelCases)
	{
		for (UE::Handler::Mode ReaderMode : { UE::Handler::Mode::Client, UE::Handler::Mode::Server })
		{
			FAccess::FTestComponent Writer(FAccess::OtherMode(ReaderMode));
			FAccess::FTestComponent Reader(ReaderMode);
			FBitWriter Packet(0, true);

			FAccess::WriteGoldenBody(Writer.Component, CurCase.WrittenType, V4, Packet, ModifierFor(CurCase.WrittenType));
			FAccess::SetPacketByte(Packet, FAccess::HeaderBytePos(Writer.Component, 2), CurCase.LabelType);
			FAccess::FinishPacket(Packet, 12);

			TestFalse(FString::Printf(TEXT("%s is rejected (%s)"), CurCase.Name,
										ReaderMode == UE::Handler::Mode::Client ? TEXT("clientside") : TEXT("serverside")),
						FAccess::ParsePacket(Reader.Component, Packet, V4, Parsed));
		}
	}

	// Packets truncated from the end. With the minimum random data, the cut removes random data bits, so these pin the size check that
	// rejects a short packet before any payload field is read - not how a payload cut short inside the cookie or timestamp is handled.
	for (EHandshakePacketType CurType : AllPacketTypes)
	{
		for (int64 DropBits : { int64(1), int64(8), int64(64) })
		{
			FAccess::FTestComponent Writer(FAccess::OtherMode(FAccess::ReceiverMode(CurType)));
			FAccess::FTestComponent Reader(FAccess::ReceiverMode(CurType));
			FBitWriter Packet(0, true);
			const FRandomDataRange* Range = Algo::FindByPredicate(ExistingRandomDataRanges,
																	[CurType](const FRandomDataRange& Cur) { return Cur.PacketType == CurType; });

			FAccess::WriteGoldenBody(Writer.Component, CurType, V4, Packet, ModifierFor(CurType));
			FAccess::FinishPacket(Packet, Range != nullptr ? Range->MinBytes : 0);

			TestFalse(FString::Printf(TEXT("%s with the minimum random data, truncated by %lld bits, is rejected"), LexPacketType(CurType), DropBits),
						FAccess::ParsePacket(Reader.Component, Packet, V4, Parsed, DropBits));
		}
	}

	// An empty packet
	{
		FAccess::FTestComponent Reader(UE::Handler::Mode::Server);
		uint8 EmptyData[1] = {};
		FBitReader EmptyReader(EmptyData, 0);

		TestFalse(TEXT("An empty packet is rejected"), FAccess::ParseRaw(Reader.Component, EmptyReader, Parsed));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingOriginalTest, "System.Engine.Net.StatelessHandshake.Existing.OriginalVersion",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingOriginalTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	// With the original version disallowed, the new-format parser reads past the end of the short original packets, which logs an error.
	// The overflow is an ensure by default, which this test must not depend on.
	FScopedCVarInt EnsureOnOverflowCVar(TEXT("net.BitReader.EnsureOnOverflow"), 0);

	AddExpectedErrorPlain(TEXT("FBitReader::SetOverflowed() called"), EAutomationExpectedErrorFlags::Contains, 0);

	struct FOriginalCase
	{
		const TCHAR* Name;
		double Timestamp;
		bool bRestart;
		bool bOrigCookie;
		bool bOnlyRestartBit;
		UE::Handler::Mode ReaderMode;
		bool bExpectValid;
		EHandshakePacketType ExpectedType;
	};

	// The original protocol has no version or type fields: the size, the timestamp and the receiving side give the packet type
	const FOriginalCase Cases[] =
	{
		{ TEXT("Initial"),						0.0,	false,	false,	false,	UE::Handler::Mode::Server,	true,	EHandshakePacketType::InitialPacket },
		{ TEXT("Challenge"),					12.5,	false,	false,	false,	UE::Handler::Mode::Client,	true,	EHandshakePacketType::Challenge },
		{ TEXT("Response"),						12.5,	false,	false,	false,	UE::Handler::Mode::Server,	true,	EHandshakePacketType::Response },
		{ TEXT("Ack"),							-1.0,	false,	false,	false,	UE::Handler::Mode::Client,	true,	EHandshakePacketType::Ack },
		{ TEXT("RestartResponse"),				12.5,	true,	true,	false,	UE::Handler::Mode::Server,	true,	EHandshakePacketType::RestartResponse },
		{ TEXT("RestartHandshake clientside"),	0.0,	true,	false,	true,	UE::Handler::Mode::Client,	true,	EHandshakePacketType::RestartHandshake },
		{ TEXT("RestartHandshake serverside"),	0.0,	true,	false,	true,	UE::Handler::Mode::Server,	false,	EHandshakePacketType::RestartHandshake },
		{ TEXT("RestartHandshake without the restart bit"),	0.0,	false,	false,	true,	UE::Handler::Mode::Client,	false,	EHandshakePacketType::RestartHandshake },
	};

	auto WriteOriginal = [](StatelessConnectHandlerComponent& Writer, const FOriginalCase& Case, FBitWriter& OutPacket)
		{
			uint8 Cookie[COOKIE_BYTE_SIZE];
			uint8 OrigCookie[COOKIE_BYTE_SIZE];
			double Timestamp = Case.Timestamp;

			FAccess::FillCookie(Cookie, FAccess::TestCookieSeed);
			FAccess::FillCookie(OrigCookie, FAccess::TestOrigCookieSeed);

			// BeginHandshakePacket writes the magic header at the original version too (net.MagicHeader is set in some projects)
			FAccess::WriteMagicHeader(Writer, OutPacket);
			OutPacket.WriteBit(1);
			OutPacket.WriteBit(Case.bRestart ? 1 : 0);

			if (!Case.bOnlyRestartBit)
			{
				OutPacket.WriteBit(1);
				OutPacket << Timestamp;
				OutPacket.Serialize(Cookie, COOKIE_BYTE_SIZE);

				if (Case.bOrigCookie)
				{
					OutPacket.Serialize(OrigCookie, COOKIE_BYTE_SIZE);
				}
			}

			OutPacket.WriteBit(1);
		};

	// Original packets only parse when net.MinHandshakeVersion allows the original version
	for (int32 MinVersion : { 0, static_cast<int32>(V3) })
	{
		FScopedCVarInt MinVersionCVar(TEXT("net.MinHandshakeVersion"), MinVersion);

		TestTrue(TEXT("net.MinHandshakeVersion was set"), MinVersionCVar.bApplied);

		for (const FOriginalCase& CurCase : Cases)
		{
			FAccess::FTestComponent Writer(FAccess::OtherMode(CurCase.ReaderMode));
			FAccess::FTestComponent Reader(CurCase.ReaderMode);
			FBitWriter Packet(0, true);
			FAccess::FParsedHandshakeData Parsed;

			WriteOriginal(Writer.Component, CurCase, Packet);

			const bool bParsed = FAccess::ParsePacket(Reader.Component, Packet, EHandshakeVersion::Original, Parsed);
			const FString Context = FString::Printf(TEXT("Original %s with net.MinHandshakeVersion=%d"), CurCase.Name, MinVersion);

			if (MinVersion == 0 && CurCase.bExpectValid)
			{
				TestTrue(Context + TEXT(" parses"), bParsed);
				TestEqual(Context + TEXT(" packet type"), static_cast<int32>(Parsed.HandshakePacketType), static_cast<int32>(CurCase.ExpectedType));
				TestEqual(Context + TEXT(" version"), static_cast<int32>(Parsed.RemoteCurVersion), static_cast<int32>(EHandshakeVersion::Original));

				if (!CurCase.bOnlyRestartBit)
				{
					TestTrue(Context + TEXT(" cookie"), FAccess::IsCookie(Parsed.Cookie, FAccess::TestCookieSeed));
					TestEqual(Context + TEXT(" timestamp"), Parsed.Timestamp, CurCase.Timestamp);
				}

				if (CurCase.bOrigCookie)
				{
					TestTrue(Context + TEXT(" original cookie"), FAccess::IsCookie(Parsed.OrigCookie, FAccess::TestOrigCookieSeed));
				}
			}
			else if (CurCase.bOrigCookie)
			{
				// The original restart response size is inside the size range of a new handshake packet, so the parser accepts it as a
				// new packet of the original version. CheckVersion rejects it after the parse.
				EHandshakeVersion TargetVersion = EHandshakeVersion::Original;

				TestTrue(Context + TEXT(" parses as a new packet"), bParsed);
				TestEqual(Context + TEXT(" version"), static_cast<int32>(Parsed.RemoteCurVersion), static_cast<int32>(EHandshakeVersion::Original));
				TestFalse(Context + TEXT(" fails the version check"),
							FAccess::CheckVersion(Reader.Component, Parsed.RemoteMinVersion, Parsed.RemoteCurVersion, TargetVersion));
			}
			else
			{
				TestFalse(Context + TEXT(" is rejected"), bParsed);
			}
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingMagicHeaderTest, "System.Engine.Net.StatelessHandshake.Existing.MagicHeader",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingMagicHeaderTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	const int32 SessionClientBits = FAccess::GetSessionClientIdBits();

	for (int32 MagicBits : { 0, 1, 5, 32 })
	{
		FAccess::FTestComponent Server(UE::Handler::Mode::Server);
		FAccess::FTestComponent Client(UE::Handler::Mode::Client);
		FBitWriter Packet(0, true);
		FAccess::FParsedHandshakeData Parsed;

		FAccess::SetMagicHeader(Server.Component, 0xA5A5A5A5u, MagicBits);
		FAccess::SetMagicHeader(Client.Component, 0xA5A5A5A5u, MagicBits);

		FAccess::WriteGoldenBody(Server.Component, EHandshakePacketType::Ack, V4, Packet);
		FAccess::CapHandshakePacket(Server.Component, Packet, V4);

		const FString Context = FString::Printf(TEXT("Ack v4 with a %d bit magic header"), MagicBits);

		TestTrue(Context + TEXT(" parses"), FAccess::ParsePacket(Client.Component, Packet, V4, Parsed));
		TestEqual(Context + TEXT(": the adjusted size includes the magic header"), FAccess::GetAdjustedSizeBits(Server.Component, 100, V4),
					100 + MagicBits + SessionClientBits);
		TestEqual(Context + TEXT(": the adjusted size before SessionClientId has no session/client id bits"),
					FAccess::GetAdjustedSizeBits(Server.Component, 100, EHandshakeVersion::NetCLVersion), 100 + MagicBits);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingCapTest, "System.Engine.Net.StatelessHandshake.Existing.CapHandshakePacket",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingCapTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	for (EHandshakePacketType CurType : AllPacketTypes)
	{
		const UE::Handler::Mode ReaderMode = FAccess::ReceiverMode(CurType);
		FAccess::FTestComponent Writer(FAccess::OtherMode(ReaderMode));
		FAccess::FTestComponent Reader(ReaderMode);
		bool bAllParsed = true;
		int64 MinBits = MAX_int64;
		int64 MaxBits = 0;

		// The random data length varies, and every length CapHandshakePacket picks must parse
		for (int32 Iteration=0; Iteration<128; Iteration++)
		{
			FBitWriter Packet(0, true);
			FAccess::FParsedHandshakeData Parsed;

			FAccess::WriteGoldenBody(Writer.Component, CurType, V4, Packet, ModifierFor(CurType));

			const int64 BodyBits = Packet.GetNumBits();
			const uint8 CountBefore = FAccess::GetSentHandshakePacketCount(Writer.Component);

			FAccess::CapHandshakePacket(Writer.Component, Packet, V4);

			const int64 AddedBits = Packet.GetNumBits() - BodyBits;

			bAllParsed = bAllParsed && FAccess::ParsePacket(Reader.Component, Packet, V4, Parsed);
			MinBits = FMath::Min(MinBits, AddedBits);
			MaxBits = FMath::Max(MaxBits, AddedBits);

			if (Iteration == 0)
			{
				const int64 LastBit = Packet.GetNumBits() - 1;

				TestEqual(FString::Printf(TEXT("%s: CapHandshakePacket increments the sent packet count"), LexPacketType(CurType)),
							static_cast<int32>(FAccess::GetSentHandshakePacketCount(Writer.Component)), static_cast<int32>(static_cast<uint8>(CountBefore + 1)));
				TestTrue(FString::Printf(TEXT("%s: CapHandshakePacket ends with the termination bit"), LexPacketType(CurType)),
							!!(Packet.GetData()[LastBit >> 3] & (1 << (LastBit & 7))));
			}
		}

		TestTrue(FString::Printf(TEXT("%s: every capped v4 packet parses"), LexPacketType(CurType)), bAllParsed);
		TestTrue(FString::Printf(TEXT("%s: CapHandshakePacket adds 8-16 random bytes and the termination bit"), LexPacketType(CurType)),
					MinBits >= (8 * 8) + 1 && MaxBits <= (16 * 8) + 1);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingCheckVersionTest, "System.Engine.Net.StatelessHandshake.Existing.CheckVersion",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingCheckVersionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	struct FCase
	{
		const TCHAR* Name;
		int32 LocalMin;
		int32 LocalCur;
		int32 RemoteMin;
		int32 RemoteCur;
		bool bExpectValid;
		int32 ExpectedTarget;
	};

	const FCase Cases[] =
	{
		{ TEXT("Same version"),								3, 4,	3, 4,	true,	4 },
		{ TEXT("Older remote"),								3, 4,	3, 3,	true,	3 },
		{ TEXT("Newer remote, no known compatibility break"),	3, 4,	3, 9,	true,	4 },
		{ TEXT("Remote min below local min"),				3, 4,	2, 4,	false,	0 },
		{ TEXT("Remote min above local cur"),				3, 3,	4, 4,	false,	0 },
		{ TEXT("Remote min above remote cur"),				3, 4,	4, 3,	false,	0 },
		{ TEXT("Remote min equals local cur"),				3, 4,	4, 4,	true,	4 },
		{ TEXT("Remote across a compatibility break"),		1, 2,	1, 4,	false,	0 },
		{ TEXT("Remote below a compatibility break"),		1, 2,	1, 2,	true,	2 },
		{ TEXT("Remote just across a compatibility break"),	1, 2,	1, 3,	false,	0 },
	};

	for (const FCase& CurCase : Cases)
	{
		FScopedCVarInt MinCVar(TEXT("net.MinHandshakeVersion"), CurCase.LocalMin);
		FScopedCVarInt CurCVar(TEXT("net.CurrentHandshakeVersion"), CurCase.LocalCur);
		FAccess::FTestComponent Server(UE::Handler::Mode::Server);
		EHandshakeVersion TargetVersion = EHandshakeVersion::Original;
		const FString CaseName = FString::Printf(TEXT("%s (local %d-%d, remote %d-%d)"), CurCase.Name, CurCase.LocalMin, CurCase.LocalCur,
													CurCase.RemoteMin, CurCase.RemoteCur);

		TestTrue(CaseName + TEXT(": version CVars were set"), MinCVar.bApplied && CurCVar.bApplied);

		const bool bValid = FAccess::CheckVersion(Server.Component, EHandshakeVersion(CurCase.RemoteMin), EHandshakeVersion(CurCase.RemoteCur),
													TargetVersion);

		TestEqual(CaseName + TEXT(": valid"), bValid, CurCase.bExpectValid);

		if (CurCase.bExpectValid)
		{
			TestEqual(CaseName + TEXT(": target version"), static_cast<int32>(TargetVersion), CurCase.ExpectedTarget);
		}
	}

	FScopedCVarInt CurCVar(TEXT("net.CurrentHandshakeVersion"), static_cast<int32>(V4));
	FAccess::FTestComponent Server(UE::Handler::Mode::Server);
	EHandshakeVersion TargetVersion = EHandshakeVersion::Original;
	const uint32 LocalNetworkVersion = FNetworkVersion::GetLocalNetworkVersion();
	const uint32 OtherNetworkVersion = LocalNetworkVersion + 1;

	// The Network CL version only rejects a connection when the stateless handshake enforces it
	{
		FScopedCVarInt EnforceCVar(TEXT("net.HandshakeEnforceNetworkCLVersion"), 0);

		TestTrue(TEXT("A different Network CL passes when not enforced"),
					FAccess::CheckVersion(Server.Component, V3, V4, TargetVersion, OtherNetworkVersion));
	}

	{
		FScopedCVarInt EnforceCVar(TEXT("net.HandshakeEnforceNetworkCLVersion"), 1);

		TestTrue(TEXT("The same Network CL passes when enforced"), FAccess::CheckVersion(Server.Component, V3, V4, TargetVersion, LocalNetworkVersion));
		TestEqual(TEXT("A different Network CL, when enforced, follows FNetworkVersion::IsNetworkCompatible"),
					FAccess::CheckVersion(Server.Component, V3, V4, TargetVersion, OtherNetworkVersion),
					FNetworkVersion::IsNetworkCompatible(LocalNetworkVersion, OtherNetworkVersion));
	}

	// Network runtime features must match exactly (the server under test has no NetDriver, so its features are None)
	TestFalse(TEXT("Different network runtime features are rejected"),
				FAccess::CheckVersion(Server.Component, V3, V4, TargetVersion, LocalNetworkVersion, EEngineNetworkRuntimeFeatures::IrisEnabled));
	TestTrue(TEXT("Equal network runtime features are accepted"),
				FAccess::CheckVersion(Server.Component, V3, V4, TargetVersion, LocalNetworkVersion, EEngineNetworkRuntimeFeatures::None));

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingCookieTest, "System.Engine.Net.StatelessHandshake.Existing.Cookie",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingCookieTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);

	if (!TestNotNull(TEXT("Socket subsystem"), SocketSubsystem))
	{
		return false;
	}

	TSharedRef<FInternetAddr> AddressA = SocketSubsystem->CreateInternetAddr();
	TSharedRef<FInternetAddr> AddressB = SocketSubsystem->CreateInternetAddr();
	TSharedRef<FInternetAddr> AddressC = SocketSubsystem->CreateInternetAddr();

	AddressA->SetIp(0x0A000001u);
	AddressA->SetPort(7777);
	AddressB->SetIp(0x0A000001u);
	AddressB->SetPort(7778);
	AddressC->SetIp(0x0A000002u);
	AddressC->SetPort(7777);

	const TSharedPtr<const FInternetAddr> AddrA = AddressA;
	const TSharedPtr<const FInternetAddr> AddrB = AddressB;
	const TSharedPtr<const FInternetAddr> AddrC = AddressC;

	FAccess::FTestComponent Server(UE::Handler::Mode::Server);

	FAccess::UpdateSecret(Server.Component);

	const uint8 FirstSecret = FAccess::GetActiveSecret(Server.Component);
	uint8 CookieA[COOKIE_BYTE_SIZE];
	uint8 CookieCheck[COOKIE_BYTE_SIZE];

	TestTrue(TEXT("The first secret update selects secret 0 or 1"), FirstSecret == 0 || FirstSecret == 1);

	FAccess::GenerateCookie(Server.Component, AddrA, FirstSecret, 1.5, CookieA);
	FAccess::GenerateCookie(Server.Component, AddrA, FirstSecret, 1.5, CookieCheck);
	TestTrue(TEXT("Same inputs give the same cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	FAccess::GenerateCookie(Server.Component, AddrA, FirstSecret, 2.5, CookieCheck);
	TestFalse(TEXT("A different timestamp gives a different cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	FAccess::GenerateCookie(Server.Component, AddrB, FirstSecret, 1.5, CookieCheck);
	TestFalse(TEXT("A different port gives a different cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	FAccess::GenerateCookie(Server.Component, AddrC, FirstSecret, 1.5, CookieCheck);
	TestFalse(TEXT("A different IP gives a different cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	FAccess::GenerateCookie(Server.Component, AddrA, !FirstSecret, 1.5, CookieCheck);
	TestFalse(TEXT("The other secret gives a different cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	// The previous secret stays valid for one update, so a cookie issued just before an update still verifies
	FAccess::UpdateSecret(Server.Component);
	TestNotEqual(TEXT("An update switches the active secret"), static_cast<int32>(FAccess::GetActiveSecret(Server.Component)),
					static_cast<int32>(FirstSecret));

	FAccess::GenerateCookie(Server.Component, AddrA, FirstSecret, 1.5, CookieCheck);
	TestTrue(TEXT("After one update, the previous secret still regenerates the cookie"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	FAccess::UpdateSecret(Server.Component);
	FAccess::GenerateCookie(Server.Component, AddrA, FirstSecret, 1.5, CookieCheck);
	TestFalse(TEXT("After two updates, the old cookie no longer regenerates"), FMemory::Memcmp(CookieA, CookieCheck, COOKIE_BYTE_SIZE) == 0);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStatelessHandshakeExistingInitFromConnectionlessTest,
									"System.Engine.Net.StatelessHandshake.Existing.InitFromConnectionless",
									UE::Net::Private::StatelessHandshakeTests::TestFlags)

bool FStatelessHandshakeExistingInitFromConnectionlessTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net::Private::StatelessHandshakeTests;

	// The UNetConnection's component copies the handshake result. The copy does not read bRestartedHandshake: the restarted pass
	// pins that, so that a change which reads the flag must still copy these fields for a restart.
	for (bool bRestarted : { false, true })
	{
		FAccess::FTestComponent Connectionless(UE::Handler::Mode::Server);
		FAccess::FTestComponent Connection(UE::Handler::Mode::Server);
		const FString Context = bRestarted ? TEXT("Restarted handshake") : TEXT("New handshake");

		FAccess::SetConnectionlessHandshake(Connectionless.Component, bRestarted, V3, 4, 50);
		FAccess::InitFromConnectionless(Connection.Component, Connectionless.Component);

		TestEqual(Context + TEXT(" copies the handshake version"), static_cast<int32>(FAccess::GetLastRemoteHandshakeVersion(Connection.Component)),
					static_cast<int32>(V3));
		TestEqual(Context + TEXT(" copies the client id"), FAccess::GetCachedClientID(Connection.Component), 4u);
		TestTrue(Context + TEXT(" copies the authorised cookie"), FAccess::HasAuthorisedCookie(Connection.Component, 50));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
