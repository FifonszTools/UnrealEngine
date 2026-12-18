// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Mutex.h"
#include "Async/ParallelFor.h"
#include "Async/UniqueLock.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "EngineLogs.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformMath.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Hash/xxhash.h"
#include "Math/RandomStream.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CString.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Net/NetPacketNotify.h"
#include "Net/PacketCompression.h"
#include "Net/PacketCompressionCodec.h"
#include "PacketCompressionHistory.h"
#include "PacketCompressionLZ4.h"
#include "Serialization/BitReader.h"
#include "Serialization/BitWriter.h"
#include "Templates/Function.h"
#include "Tests/EnsureScope.h"
#include "UObject/CoreNet.h"

#include "Compression/lz4.h"

namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	static constexpr EAutomationTestFlags CodecTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
															EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter;

	static constexpr int32 TestMaxPacketBytes = MAX_PACKET_SIZE;
	static constexpr int32 MaxFramedBits = TestMaxPacketBytes * 8;

	static constexpr int32 SequenceNumberCount = FNetPacketNotify::SequenceNumberT::SeqNumberCount;

	/** Size in bytes at which the round-trip test starts requiring compression for repeating payloads. */
	static constexpr int32 CompressibleBytes = 64;

	static const FPacketCompressionCodecId TestDictionaryCodec(TEXT("LZ4.TestDict"));
	static const FPacketCompressionCodecId TestHCDictionaryCodec(TEXT("LZ4.TestHCDict"));

	static const FPacketCompressionCodecId FramingCodecs[] = { LZ4PacketCodec::LZ4(), TestDictionaryCodec, TestHCDictionaryCodec };

	static const FPacketCompressionCodecId DictionaryCodecs[] = { TestDictionaryCodec, TestHCDictionaryCodec };

	static FPacketCompressionMode MakeMode(FPacketCompressionCodecId ServerToClient, FPacketCompressionCodecId ClientToServer)
	{
		FPacketCompressionMode Mode;

		Mode.ServerToClient = ServerToClient;
		Mode.ClientToServer = ClientToServer;

		return Mode;
	}

	static TArray<uint8> MakeCompressiblePacket(int32 NumBytes)
	{
		TArray<uint8> Packet;

		Packet.SetNumUninitialized(NumBytes);

		for (int32 ByteIdx=0; ByteIdx<NumBytes; ByteIdx++)
		{
			Packet[ByteIdx] = static_cast<uint8>('A' + (ByteIdx % 16));
		}

		return Packet;
	}

	static TArray<uint8> MakeRandomPacket(int32 NumBytes, int32 Seed)
	{
		FRandomStream Random(Seed);
		TArray<uint8> Packet;

		Packet.SetNumUninitialized(NumBytes);

		for (uint8& CurByte : Packet)
		{
			CurByte = static_cast<uint8>(Random.RandRange(0, 255));
		}

		return Packet;
	}

	static TArray<uint8> MakeGameLikePacket(int32 NumBytes, int32 Seed)
	{
		static const char* const Words[] = { "PlayerState", "Location", "Rotation", "Velocity", "Health", "Shield", "Ammo", "Team", "Ball", "Boost" };
		FRandomStream Random(Seed);
		TArray<uint8> Packet;

		while (Packet.Num() < NumBytes)
		{
			const char* Word = Words[Random.RandRange(0, UE_ARRAY_COUNT(Words) - 1)];

			Packet.Append(reinterpret_cast<const uint8*>(Word), FCStringAnsi::Strlen(Word));
			Packet.Add(static_cast<uint8>(Random.RandRange(0, 255)));
		}

		Packet.SetNum(NumBytes);

		return Packet;
	}

	static TArray<uint8> MakeGameLikeDictionary()
	{
		TArray<uint8> Dictionary;

		for (int32 Seed=100; Seed<132; Seed++)
		{
			Dictionary.Append(MakeGameLikePacket(64, Seed));
		}

		return Dictionary;
	}

	static bool BitsMatch(TConstArrayView<uint8> Expected, TConstArrayView<uint8> Actual, int32 NumBits)
	{
		const int32 NumBytes = FMath::DivideAndRoundUp(NumBits, 8);
		const int32 FullBytes = NumBits / 8;
		const int32 PartialBits = NumBits % 8;

		if (Expected.Num() < NumBytes || Actual.Num() < NumBytes || FMemory::Memcmp(Expected.GetData(), Actual.GetData(), FullBytes) != 0)
		{
			return false;
		}

		const uint8 PartialMask = static_cast<uint8>((1 << PartialBits) - 1);

		return PartialBits == 0 || ((Expected[FullBytes] ^ Actual[FullBytes]) & PartialMask) == 0;
	}

	/** Encoded frame and exact bit count, including the frame byte. */
	struct FEncodedPacket
	{
		TArray<uint8> Framed;
		int32 FramedBits = 0;
		bool bCompressed = false;
	};

	static TOptional<LZ4PacketCodec::FBlockCodecSettings> FindBlockSettings(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, LZ4PacketCodec::ECodecEnd End)
	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(Codec);

		if (!Profile.IsValid() || LZ4PacketCodec::IsHistoryKind(Profile->Kind))
		{
			return {};
		}

		return LZ4PacketCodec::MakeBlockCodecSettings(*Profile, Direction, End);
	}

	static FEncodedPacket EncodeWith(LZ4PacketCodec::FScopedCodecState& CodecState, const LZ4PacketCodec::FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet,
										int32 PacketBits, int32 InMaxFramedBits = MaxFramedBits)
	{
		FEncodedPacket Result;

		Result.Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
		Result.FramedBits = LZ4PacketCodec::EncodePacket(Settings, Packet, PacketBits, InMaxFramedBits, CodecState, Result.Framed, Result.bCompressed);
		Result.Framed.SetNum(FMath::DivideAndRoundUp(Result.FramedBits, 8));

		return Result;
	}

	static FEncodedPacket Encode(const LZ4PacketCodec::FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, int32 InMaxFramedBits = MaxFramedBits)
	{
		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);

		return EncodeWith(CodecState, Settings, Packet, PacketBits, InMaxFramedBits);
	}

	static FEncodedPacket Encode(FPacketCompressionCodecId Codec, TConstArrayView<uint8> Packet, int32 PacketBits, int32 InMaxFramedBits = MaxFramedBits,
									EPacketCompressionDirection Direction = EPacketCompressionDirection::ServerToClient)
	{
		const TOptional<LZ4PacketCodec::FBlockCodecSettings> Settings = FindBlockSettings(Codec, Direction, LZ4PacketCodec::ECodecEnd::Encoder);

		return Settings.IsSet() ? Encode(Settings.GetValue(), Packet, PacketBits, InMaxFramedBits) : FEncodedPacket();
	}

	/** Builds a block with one literal, a four-byte match at Offset and five final literals. */
	static TArray<uint8> MakeBlockWithMatchOffset(uint16 Offset)
	{
		return { 0x10, 'A', static_cast<uint8>(Offset & 0xFF), static_cast<uint8>(Offset >> 8), 0x50, 'B', 'C', 'D', 'E', 'F' };
	}

	static bool DecodeBits(const LZ4PacketCodec::FBlockCodecSettings& Settings, TConstArrayView<uint8> Framed, int32 FramedBits, TArray<uint8>& OutPacket, int32& OutPacketBits,
							bool& bOutCompressed, int32 ScratchBytes = TestMaxPacketBytes)
	{
		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), ScratchBytes);
		TConstArrayView<uint8> DecodedView;

		OutPacketBits = 0;

		const bool bValid = LZ4PacketCodec::DecodePacket(Settings, Framed, FramedBits, CodecState, DecodedView, OutPacketBits, bOutCompressed);

		OutPacket = TArray<uint8>(DecodedView);

		return bValid;
	}

	static bool DecodeBits(FPacketCompressionCodecId Codec, TConstArrayView<uint8> Framed, int32 FramedBits, TArray<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed,
							EPacketCompressionDirection Direction = EPacketCompressionDirection::ServerToClient, int32 ScratchBytes = TestMaxPacketBytes)
	{
		const TOptional<LZ4PacketCodec::FBlockCodecSettings> Settings = FindBlockSettings(Codec, Direction, LZ4PacketCodec::ECodecEnd::Decoder);

		OutPacketBits = 0;
		bOutCompressed = false;

		return Settings.IsSet() && DecodeBits(Settings.GetValue(), Framed, FramedBits, OutPacket, OutPacketBits, bOutCompressed, ScratchBytes);
	}

	static bool Decode(FPacketCompressionCodecId Codec, TConstArrayView<uint8> Framed, TArray<uint8>& OutPacket, bool& bOutCompressed,
						EPacketCompressionDirection Direction = EPacketCompressionDirection::ServerToClient, int32 ScratchBytes = TestMaxPacketBytes)
	{
		int32 DecodedBits = 0;

		return DecodeBits(Codec, Framed, Framed.Num() * 8, OutPacket, DecodedBits, bOutCompressed, Direction, ScratchBytes);
	}

	/** Temporarily overrides a console variable and restores its previous value on destruction. */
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
				bApplied = CVar->GetString() == Value || (FCString::IsNumeric(Value) && CVar->GetInt() == FCString::Atoi(Value));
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

		/** Whether the requested value took effect when set. */
		bool IsApplied() const
		{
			return bApplied;
		}

	private:
		IConsoleVariable* CVar = nullptr;
		FString OldValue;
		bool bApplied = false;
	};

	/** Registers fast and HC dictionary profiles for this scope. Empty dictionary data disables the corresponding direction. */
	class FScopedDictionaryProfiles
	{
	public:
		FScopedDictionaryProfiles(TConstArrayView<uint8> ServerToClient, TConstArrayView<uint8> ClientToServer)
		{
			const FPacketCompressionCodecId Dictionary = LZ4PacketCodec::RegisterCodecProfileForTests(TEXT("(Name=LZ4.TestDict, Codec=LZ4Dict)"), ServerToClient, ClientToServer);
			const FPacketCompressionCodecId HCDictionary = LZ4PacketCodec::RegisterCodecProfileForTests(TEXT("(Name=LZ4.TestHCDict, Codec=LZ4HCDict)"), ServerToClient,
																										ClientToServer);

			bRegistered = Dictionary == TestDictionaryCodec && HCDictionary == TestHCDictionaryCodec;
		}

		~FScopedDictionaryProfiles()
		{
			LZ4PacketCodec::UnregisterCodecProfileForTests(TestDictionaryCodec);
			LZ4PacketCodec::UnregisterCodecProfileForTests(TestHCDictionaryCodec);
		}

		UE_NONCOPYABLE(FScopedDictionaryProfiles);

		/** Whether both dictionary profiles registered successfully. */
		bool IsRegistered() const
		{
			return bRegistered;
		}

	private:
		bool bRegistered = false;
	};

	/** Registers a profile for this scope, optionally supplying dictionary bytes in memory. */
	class FScopedProfile
	{
	public:
		explicit FScopedProfile(const FString& Entry)
			: Codec(LZ4PacketCodec::RegisterCodecProfileForTests(Entry))
		{
		}

		FScopedProfile(const FString& Entry, TConstArrayView<uint8> ServerToClient, TConstArrayView<uint8> ClientToServer)
			: Codec(LZ4PacketCodec::RegisterCodecProfileForTests(Entry, ServerToClient, ClientToServer))
		{
		}

		~FScopedProfile()
		{
			if (Codec != FPacketCompressionCodecId::Default)
			{
				LZ4PacketCodec::UnregisterCodecProfileForTests(Codec);
			}
		}

		UE_NONCOPYABLE(FScopedProfile);

		/** Returns the registered codec ID or Default if registration failed. */
		FPacketCompressionCodecId GetCodec() const
		{
			return Codec;
		}

	private:
		FPacketCompressionCodecId Codec;
	};

	/** Temporarily overrides keys in one engine ini section and restores them on destruction. */
	class FScopedPacketCompressionConfig
	{
	public:
		explicit FScopedPacketCompressionConfig(const TCHAR* InSection)
			: Section(InSection)
			, bSectionExisted(GConfig->DoesSectionExist(InSection, GEngineIni))
		{
		}

		~FScopedPacketCompressionConfig()
		{
			for (int32 KeyIdx=SavedKeys.Num() - 1; KeyIdx>=0; KeyIdx--)
			{
				const FSavedKey& CurKey = SavedKeys[KeyIdx];

				if (CurKey.OldValues.Num() > 0)
				{
					GConfig->SetArray(Section, *CurKey.Name, CurKey.OldValues, GEngineIni);
				}
				else
				{
					GConfig->RemoveKey(Section, *CurKey.Name, GEngineIni);
				}
			}

			if (!bSectionExisted)
			{
				GConfig->RemoveSectionFromBranch(Section, *GEngineIni);
			}
		}

		/** Replaces the key's value or removes the key if Value is null. */
		void Set(const TCHAR* Key, const TCHAR* Value)
		{
			SetArray(Key, Value != nullptr ? TArray<FString>({ FString(Value) }) : TArray<FString>());
		}

		/** Replaces all values for a key or removes it if Values is empty. */
		void SetArray(const TCHAR* Key, const TArray<FString>& Values)
		{
			FSavedKey& NewKey = SavedKeys.AddDefaulted_GetRef();

			NewKey.Name = Key;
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
		/** Values to restore after one key override. */
		struct FSavedKey
		{
			FString Name;
			TArray<FString> OldValues;
		};

		const TCHAR* Section;
		TArray<FSavedKey> SavedKeys;
		bool bSectionExisted = false;
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecRoundTripTest, "System.Engine.Net.PacketCompression.LZ4.Codec.RoundTrip",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);
	const int32 MaxPacketBits = MaxFramedBits - PacketCompression::GetReservedBits(LZ4PacketCodec::LZ4());

	TestEqual(TEXT("An LZ4 codec reserves one byte"), PacketCompression::GetReservedBits(LZ4PacketCodec::LZ4()), 8);

	for (FPacketCompressionCodecId Codec : FramingCodecs)
	{
		TArray<int32> PacketBitCounts;

		for (int32 NumBytes=1; NumBytes<=MaxPacketBits/8; NumBytes++)
		{
			PacketBitCounts.Add(NumBytes * 8);
		}

		PacketBitCounts.Append({ 1, 7, 9, CompressibleBytes * 8 + 5, 300 * 8 + 1, MaxPacketBits - 3 });

		for (int32 PaddingBits=1; PaddingBits<8; PaddingBits++)
		{
			PacketBitCounts.Add((200 * 8) - PaddingBits);
		}

		int32 NumFailed = 0;
		int32 NumCompressed = 0;
		FString FirstFailure;

		for (int32 PacketBits : PacketBitCounts)
		{
			const int32 PacketBytes = FMath::DivideAndRoundUp(PacketBits, 8);
			const TArray<uint8> Packet = MakeCompressiblePacket(PacketBytes);
			const FEncodedPacket Encoded = Encode(Codec, Packet, PacketBits);
			const uint8 CompressedFrameByte = static_cast<uint8>(1 | (((PacketBytes * 8) - PacketBits) << 3));
			TArray<uint8> Decoded;
			int32 DecodedBits = 0;
			bool bDecodedCompressed = false;
			const bool bValid = Encoded.FramedBits > 0 && DecodeBits(Codec, Encoded.Framed, Encoded.FramedBits, Decoded, DecodedBits, bDecodedCompressed);
			const bool bFrameByteMatches = Encoded.FramedBits > 0 && Encoded.Framed[0] == (Encoded.bCompressed ? CompressedFrameByte : 0) &&
											bDecodedCompressed == Encoded.bCompressed;
			const bool bMustCompress = PacketBits >= CompressibleBytes * 8;
			const bool bExpectedSize = Encoded.bCompressed ? Encoded.FramedBits < PacketBits + 8 : Encoded.FramedBits == PacketBits + 8;
			const bool bIntact = bValid && Decoded.Num() == PacketBytes && DecodedBits == PacketBits && BitsMatch(Packet, Decoded, PacketBits);

			NumCompressed += Encoded.bCompressed ? 1 : 0;

			if (!bIntact || !bFrameByteMatches || !bExpectedSize || Encoded.FramedBits > MaxFramedBits || (bMustCompress && !Encoded.bCompressed))
			{
				FirstFailure = FirstFailure.IsEmpty() ? FString::Printf(TEXT("%d bits (intact %d, decoded %d bits, compressed %d, framed %d bits)"), PacketBits, bIntact,
																		DecodedBits, Encoded.bCompressed, Encoded.FramedBits) : FirstFailure;
				NumFailed++;
			}
		}

		TestEqual(FString::Printf(TEXT("%s: every packet from 1 bit to %d bits round trips within %d bits. First failure: %s"), *LexToString(Codec),
					MaxPacketBits, MaxFramedBits, *FirstFailure), NumFailed, 0);
		TestTrue(FString::Printf(TEXT("%s: most packets are compressed (%d of %d)"), *LexToString(Codec), NumCompressed, PacketBitCounts.Num()),
					NumCompressed > PacketBitCounts.Num() / 2);
	}

	for (FPacketCompressionCodecId Codec : { FPacketCompressionCodecId::Default, FPacketCompressionCodecId::None })
	{
		TestEqual(FString::Printf(TEXT("%s reserves no bits"), *LexToString(Codec)), PacketCompression::GetReservedBits(Codec), 0);
		TestFalse(FString::Printf(TEXT("%s does not frame packets"), *LexToString(Codec)), PacketCompression::IsFramingCodec(Codec));
		TestFalse(FString::Printf(TEXT("%s has no LZ4 profile"), *LexToString(Codec)), LZ4PacketCodec::FindCodecProfile(Codec).IsValid());
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecRawFallbackTest, "System.Engine.Net.PacketCompression.LZ4.Codec.RawFallback",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecRawFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);

	for (FPacketCompressionCodecId Codec : FramingCodecs)
	{
		for (int32 NumBytes : { 1, 16, 200, 600, TestMaxPacketBytes - 1 })
		{
			const TArray<uint8> Packet = MakeRandomPacket(NumBytes, NumBytes);
			const FEncodedPacket Encoded = Encode(Codec, Packet, NumBytes * 8);
			TArray<uint8> Decoded;
			bool bDecodedCompressed = true;

			TestTrue(FString::Printf(TEXT("%s: random %d bytes are sent raw, behind one zero byte"), *LexToString(Codec), NumBytes),
						!Encoded.bCompressed && Encoded.FramedBits == NumBytes * 8 + 8 && Encoded.Framed[0] == 0);
			TestTrue(FString::Printf(TEXT("%s: random %d bytes arrive intact"), *LexToString(Codec), NumBytes),
						Decode(Codec, Encoded.Framed, Decoded, bDecodedCompressed) && !bDecodedCompressed && Decoded == Packet);
		}

		const TArray<uint8> Compressible = MakeCompressiblePacket(400);
		const FEncodedPacket Compressed = Encode(Codec, Compressible, 400 * 8);

		if (TestTrue(FString::Printf(TEXT("%s: 400 repeating bytes are compressed"), *LexToString(Codec)), Compressed.bCompressed))
		{
			const FEncodedPacket DoesNotFit = Encode(Codec, Compressible, 400 * 8, Compressed.FramedBits - 8);
			const FEncodedPacket RawDoesNotFit = Encode(Codec, MakeRandomPacket(400, 1), 400 * 8, 400 * 8 + 7);

			TestEqual(FString::Printf(TEXT("%s: a packet which fits neither compressed nor raw is refused"), *LexToString(Codec)), DoesNotFit.FramedBits, 0);
			TestEqual(FString::Printf(TEXT("%s: a raw packet which does not fit is refused"), *LexToString(Codec)), RawDoesNotFit.FramedBits, 0);
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecMalformedTest, "System.Engine.Net.PacketCompression.LZ4.Codec.MalformedInput",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecMalformedTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);
	constexpr int32 ValidBytes = 400;
	const TArray<uint8> ValidPacket = MakeCompressiblePacket(ValidBytes);

	auto ExpectRejected = [this](const FString& Context, FPacketCompressionCodecId Codec, TConstArrayView<uint8> Framed, int32 ScratchBytes = TestMaxPacketBytes)
		{
			TArray<uint8> Decoded;
			bool bCompressed = false;

			TestFalse(Context + TEXT(" is rejected"), Decode(Codec, Framed, Decoded, bCompressed, EPacketCompressionDirection::ServerToClient, ScratchBytes));
		};

	auto WithFrameByte = [](uint8 FrameByte, TConstArrayView<uint8> Payload)
		{
			TArray<uint8> Framed;

			Framed.Add(FrameByte);
			Framed.Append(Payload);

			return Framed;
		};

	for (FPacketCompressionCodecId Codec : FramingCodecs)
	{
		const FString CodecNameString = LexToString(Codec);
		const TCHAR* CodecName = *CodecNameString;
		const FEncodedPacket Valid = Encode(Codec, ValidPacket, ValidBytes * 8);

		if (!TestTrue(FString::Printf(TEXT("%s: a valid packet is compressed"), CodecName), Valid.bCompressed && Valid.Framed.Num() > 2))
		{
			continue;
		}

		const TConstArrayView<uint8> ValidBlock = TConstArrayView<uint8>(Valid.Framed).RightChop(1);

		ExpectRejected(FString::Printf(TEXT("%s: an empty packet"), CodecName), Codec, {});
		ExpectRejected(FString::Printf(TEXT("%s: a compressed frame byte without a block"), CodecName), Codec, WithFrameByte(1, {}));

		// 0x08 puts padding on a raw frame. 0x41 sets a reserved bit above the block padding.
		for (uint8 UnknownFrameByte : { 2, 3, 0x08, 0x41, 0x80, 0xFF })
		{
			ExpectRejected(FString::Printf(TEXT("%s: frame byte %u"), CodecName, UnknownFrameByte), Codec, WithFrameByte(UnknownFrameByte, ValidBlock));
		}

		for (int32 TruncatedBytes : { 1, 5, ValidBlock.Num() / 2, ValidBlock.Num() - 1 })
		{
			ExpectRejected(FString::Printf(TEXT("%s: a block missing its last %d bytes"), CodecName, TruncatedBytes), Codec,
							WithFrameByte(1, ValidBlock.Left(ValidBlock.Num() - TruncatedBytes)));
		}

		{
			const TArray<uint8> ValidMatchBlock = MakeBlockWithMatchOffset(1);
			const uint8 ExpectedMatchBlockBytes[] = { 'A', 'A', 'A', 'A', 'A', 'B', 'C', 'D', 'E', 'F' };
			TArray<uint8> Decoded;
			bool bCompressed = false;

			TestTrue(FString::Printf(TEXT("%s: a block whose match is in its output decodes"), CodecName),
						Decode(Codec, WithFrameByte(1, ValidMatchBlock), Decoded, bCompressed) && Decoded == TArray<uint8>(ExpectedMatchBlockBytes, UE_ARRAY_COUNT(ExpectedMatchBlockBytes)));
		}

		ExpectRejected(FString::Printf(TEXT("%s: a block whose match starts before the dictionary and the output"), CodecName), Codec,
						WithFrameByte(1, MakeBlockWithMatchOffset(0xFFFF)));
		ExpectRejected(FString::Printf(TEXT("%s: a block whose literal length runs past its end"), CodecName), Codec, WithFrameByte(1, { 0xF0 }));
		ExpectRejected(FString::Printf(TEXT("%s: a block whose match length runs past its end"), CodecName), Codec, WithFrameByte(1, { 0x0F, 0xFF, 0xFF }));

		ExpectRejected(FString::Printf(TEXT("%s: a block which decodes to one byte more than the scratch buffer"), CodecName), Codec, Valid.Framed,
						ValidBytes - 1);
		ExpectRejected(FString::Printf(TEXT("%s: a valid block, in a direction whose codec is None"), CodecName), FPacketCompressionCodecId::None, Valid.Framed);
		ExpectRejected(FString::Printf(TEXT("%s: a valid block, in a direction whose codec is Default"), CodecName), FPacketCompressionCodecId::Default,
						Valid.Framed);

		{
			const TUniquePtr<PacketCompression::IPacketDecoder> Decoder = PacketCompression::MakePacketDecoder(Codec, EPacketCompressionDirection::ServerToClient, false);
			TArray<uint8> Scratch;
			TConstArrayView<uint8> DecodedView;
			int32 DecodedBits = 0;
			bool bDecodedCompressed = false;
			bool bHistory = false;
			const TArray<uint8> Malformed = WithFrameByte(3, ValidBlock);

			Scratch.SetNumUninitialized(TestMaxPacketBytes);

			TestTrue(FString::Printf(TEXT("%s: the connection's decoder reports a malformed packet as Malformed, which is dropped rather than closing"), CodecName),
						Decoder.IsValid() && Decoder->DecodeIncomingPacket(INDEX_NONE, Malformed, Malformed.Num() * 8, Scratch, DecodedView, DecodedBits, bDecodedCompressed, bHistory) ==
						PacketCompression::EPacketHistoryDecodeResult::Malformed);

			if (Decoder.IsValid())
			{
				const uint8 RawFramed[] = { 0, 0xAB };

				TestTrue(FString::Printf(TEXT("%s: a frame shorter than its frame byte is Malformed"), CodecName),
							Decoder->DecodeIncomingPacket(INDEX_NONE, MakeArrayView(RawFramed, 1), 5, Scratch, DecodedView, DecodedBits, bDecodedCompressed, bHistory) ==
							PacketCompression::EPacketHistoryDecodeResult::Malformed);
				TestTrue(FString::Printf(TEXT("%s: a compressed frame which is not whole bytes is Malformed"), CodecName),
							Decoder->DecodeIncomingPacket(INDEX_NONE, Valid.Framed, Valid.Framed.Num() * 8 - 3, Scratch, DecodedView, DecodedBits, bDecodedCompressed, bHistory) ==
							PacketCompression::EPacketHistoryDecodeResult::Malformed);
				TestTrue(FString::Printf(TEXT("%s: a raw frame of any bit count from its frame byte on decodes"), CodecName),
							Decoder->DecodeIncomingPacket(INDEX_NONE, RawFramed, 8 + 3, Scratch, DecodedView, DecodedBits, bDecodedCompressed, bHistory) ==
							PacketCompression::EPacketHistoryDecodeResult::Ok && DecodedBits == 3 && !bDecodedCompressed);
			}
		}

		TArray<uint8> Decoded;
		bool bCompressed = false;

		TestTrue(FString::Printf(TEXT("%s: the valid packet decodes with a scratch buffer of its exact size"), CodecName),
					Decode(Codec, Valid.Framed, Decoded, bCompressed, EPacketCompressionDirection::ServerToClient, ValidBytes) && bCompressed &&
					Decoded == ValidPacket);
	}

	{
		const uint8 RawFramed[] = { 0, 'A', 'B' };
		TArray<uint8> Decoded;
		bool bCompressed = true;

		TestTrue(TEXT("Frame byte 0 marks a raw packet"), Decode(LZ4PacketCodec::LZ4(), RawFramed, Decoded, bCompressed) && !bCompressed &&
					Decoded.Num() == 2 && Decoded[0] == 'A' && Decoded[1] == 'B');
	}

	for (FPacketCompressionCodecId Codec : DictionaryCodecs)
	{
		const FEncodedPacket Valid = Encode(Codec, ValidPacket, ValidBytes * 8);
		TOptional<LZ4PacketCodec::FBlockCodecSettings> WithoutDictionary = FindBlockSettings(Codec, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Decoder);
		TArray<uint8> Decoded;
		int32 DecodedBits = 0;
		bool bCompressed = false;

		if (TestTrue(FString::Printf(TEXT("%s: a valid packet is compressed"), *LexToString(Codec)), Valid.bCompressed && WithoutDictionary.IsSet()))
		{
			WithoutDictionary->Dictionary.Reset();

			TestFalse(FString::Printf(TEXT("%s: a compressed packet, without the dictionary, is rejected"), *LexToString(Codec)),
						DecodeBits(WithoutDictionary.GetValue(), Valid.Framed, Valid.Framed.Num() * 8, Decoded, DecodedBits, bCompressed));
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecParallelTest, "System.Engine.Net.PacketCompression.LZ4.Codec.ParallelEncode",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecParallelTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	constexpr int32 NumConnections = 16;
	constexpr int32 PacketsPerConnection = 64;
	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);

	auto GetPacketBytes = [](int32 ConnectionIdx, int32 PacketIdx)
		{
			return CompressibleBytes + ((ConnectionIdx * PacketsPerConnection + PacketIdx) * 7) % 900;
		};

	for (FPacketCompressionCodecId Codec : FramingCodecs)
	{
		const TOptional<LZ4PacketCodec::FBlockCodecSettings> Settings = FindBlockSettings(Codec, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Encoder);
		TArray<TArray<FEncodedPacket>> EncodedPackets;

		if (!TestTrue(FString::Printf(TEXT("%s is registered"), *LexToString(Codec)), Settings.IsSet()))
		{
			continue;
		}

		EncodedPackets.SetNum(NumConnections);

		ParallelFor(NumConnections, [&EncodedPackets, &GetPacketBytes, &Settings](int32 ConnectionIdx)
			{
				for (int32 PacketIdx=0; PacketIdx<PacketsPerConnection; PacketIdx++)
				{
					const int32 NumBytes = GetPacketBytes(ConnectionIdx, PacketIdx);

					EncodedPackets[ConnectionIdx].Add(Encode(Settings.GetValue(), MakeCompressiblePacket(NumBytes), NumBytes * 8));
				}
			});

		int32 NumIntact = 0;

		for (int32 ConnectionIdx=0; ConnectionIdx<NumConnections; ConnectionIdx++)
		{
			for (int32 PacketIdx=0; PacketIdx<PacketsPerConnection; PacketIdx++)
			{
				const FEncodedPacket& Encoded = EncodedPackets[ConnectionIdx][PacketIdx];
				TArray<uint8> Decoded;
				bool bCompressed = false;

				if (Encoded.bCompressed && Decode(Codec, Encoded.Framed, Decoded, bCompressed) &&
					Decoded == MakeCompressiblePacket(GetPacketBytes(ConnectionIdx, PacketIdx)))
				{
					NumIntact++;
				}
			}
		}

		TestEqual(FString::Printf(TEXT("%s: every packet compressed on parallel threads is compressed, and decodes intact"), *LexToString(Codec)), NumIntact,
					NumConnections * PacketsPerConnection);
	}

	return true;
}


namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	/** Mutex-protected pool for measuring the cost of locking and copying two dictionary references per checkout. */
	class FMutexCodecStatePool
	{
	public:
		/** Stand-in for a borrowed state holding two shared dictionary references. */
		struct FState
		{
			TSharedPtr<int32, ESPMode::ThreadSafe> Dictionaries[2];
		};

		FState* Take()
		{
			UE::TUniqueLock Lock(Mutex);
			TUniquePtr<FState> State = Pool.Num() > 0 ? Pool.Pop(EAllowShrinking::No) : MakeUnique<FState>();

			State->Dictionaries[0] = Dictionaries[0];
			State->Dictionaries[1] = Dictionaries[1];

			return State.Release();
		}

		void Return(FState* State)
		{
			UE::TUniqueLock Lock(Mutex);

			State->Dictionaries[0].Reset();
			State->Dictionaries[1].Reset();
			Pool.Emplace(State);
		}

	private:
		UE::FMutex Mutex;
		TArray<TUniquePtr<FState>> Pool;
		TSharedPtr<int32, ESPMode::ThreadSafe> Dictionaries[2] = { MakeShared<int32, ESPMode::ThreadSafe>(0), MakeShared<int32, ESPMode::ThreadSafe>(1) };
	};

	/** Elapsed wall time in nanoseconds divided by the total call count across all tasks. */
	static double MeasureNanoseconds(int32 NumTasks, int32 IterationsPerTask, TFunctionRef<void()> Body)
	{
		const double StartSeconds = FPlatformTime::Seconds();

		ParallelFor(NumTasks, [IterationsPerTask, &Body](int32 TaskIdx)
			{
				for (int32 Iteration=0; Iteration<IterationsPerTask; Iteration++)
				{
					Body();
				}
			}, NumTasks == 1 ? EParallelForFlags::ForceSingleThread : EParallelForFlags::Unbalanced);

		return (FPlatformTime::Seconds() - StartSeconds) * 1e9 / (static_cast<double>(NumTasks) * IterationsPerTask);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecStatePoolTimingTest, "System.Engine.Net.PacketCompression.LZ4.Codec.StatePoolTiming",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecStatePoolTimingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	constexpr int32 IterationsPerTask = 200000;
	const int32 NumTasks = FMath::Clamp(FPlatformMisc::NumberOfCoresIncludingHyperthreads(), 2, 16);
	FMutexCodecStatePool MutexPool;

	LZ4PacketCodec::AddPacketCompressionUser();

	ON_SCOPE_EXIT
	{
		LZ4PacketCodec::RemovePacketCompressionUser();
	};

	auto TakeAndReturn = []()
		{
			LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
		};

	auto MutexTakeAndReturn = [&MutexPool]()
		{
			MutexPool.Return(MutexPool.Take());
		};

	TakeAndReturn();

	const double SingleNs = MeasureNanoseconds(1, IterationsPerTask, TakeAndReturn);
	const double ParallelNs = MeasureNanoseconds(NumTasks, IterationsPerTask, TakeAndReturn);
	const double MutexSingleNs = MeasureNanoseconds(1, IterationsPerTask, MutexTakeAndReturn);
	const double MutexParallelNs = MeasureNanoseconds(NumTasks, IterationsPerTask, MutexTakeAndReturn);

	AddInfo(FString::Printf(TEXT("Codec state take and return: %.1f ns on one thread, %.1f ns each with %d parallel tasks. Mutex pool of the previous design: %.1f ns, %.1f ns."),
							SingleNs, ParallelNs, NumTasks, MutexSingleNs, MutexParallelNs));

	TestTrue(TEXT("With a user, the pool keeps codec states"), LZ4PacketCodec::GetResourcesForTests().NumPooledCodecStates > 0);

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionCodecDictionaryTest, "System.Engine.Net.PacketCompression.LZ4.Codec.Dictionary",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionCodecDictionaryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> DictionaryOnlyPacket = MakeRandomPacket(300, 55);
	TArray<uint8> Dictionary = MakeGameLikeDictionary();

	Dictionary.Append(DictionaryOnlyPacket);

	const TArray<uint8> OtherDictionary = MakeRandomPacket(Dictionary.Num(), 7);

	for (FPacketCompressionCodecId Codec : DictionaryCodecs)
	{
		const FString CodecNameString = LexToString(Codec);
		const TCHAR* CodecName = *CodecNameString;

		{
			FScopedDictionaryProfiles ScopedProfiles(Dictionary, OtherDictionary);
			int32 NoDictionaryBytes = 0;
			int32 DictionaryBytes = 0;

			for (int32 NumBytes : { 24, 48, 110, 300, 900 })
			{
				const TArray<uint8> Packet = MakeGameLikePacket(NumBytes, NumBytes);
				const FEncodedPacket WithoutDictionary = Encode(LZ4PacketCodec::LZ4(), Packet, NumBytes * 8);
				const FEncodedPacket WithDictionary = Encode(Codec, Packet, NumBytes * 8);
				TArray<uint8> Decoded;
				TArray<uint8> DecodedOtherDirection;
				bool bCompressed = false;
				bool bOtherDirectionCompressed = false;

				NoDictionaryBytes += WithoutDictionary.Framed.Num();
				DictionaryBytes += WithDictionary.Framed.Num();

				TestTrue(FString::Printf(TEXT("%s: a %d byte packet decodes intact with the dictionary (%d framed bytes, %d with LZ4)"), CodecName, NumBytes,
							WithDictionary.Framed.Num(), WithoutDictionary.Framed.Num()),
							Decode(Codec, WithDictionary.Framed, Decoded, bCompressed) && bCompressed == WithDictionary.bCompressed && Decoded == Packet);

				if (NumBytes >= 110)
				{
					TestTrue(FString::Printf(TEXT("%s: a %d byte packet is compressed with the dictionary"), CodecName, NumBytes), WithDictionary.bCompressed);
				}

				if (WithDictionary.bCompressed)
				{
					TestFalse(FString::Printf(TEXT("%s: a %d byte packet does not decode intact with the other direction's dictionary"), CodecName, NumBytes),
								Decode(Codec, WithDictionary.Framed, DecodedOtherDirection, bOtherDirectionCompressed, EPacketCompressionDirection::ClientToServer) &&
								DecodedOtherDirection == Packet);
				}
			}

			TestTrue(FString::Printf(TEXT("%s: the dictionary makes packets smaller (%d framed bytes, %d with LZ4)"), CodecName, DictionaryBytes, NoDictionaryBytes),
						DictionaryBytes < NoDictionaryBytes);

			const FEncodedPacket PlainDictionaryOnly = Encode(LZ4PacketCodec::LZ4(), DictionaryOnlyPacket, 300 * 8);
			const FEncodedPacket DictionaryOnly = Encode(Codec, DictionaryOnlyPacket, 300 * 8);
			TArray<uint8> Decoded;
			bool bCompressed = false;

			TestFalse(TEXT("LZ4 does not compress random bytes"), PlainDictionaryOnly.bCompressed);
			TestTrue(FString::Printf(TEXT("%s: random bytes which the dictionary holds are compressed (%d framed bytes)"), CodecName, DictionaryOnly.Framed.Num()),
						DictionaryOnly.bCompressed && DictionaryOnly.Framed.Num() < 300 / 4 && Decode(Codec, DictionaryOnly.Framed, Decoded, bCompressed) &&
						bCompressed && Decoded == DictionaryOnlyPacket);

			const TArray<uint8> RandomPacket = MakeRandomPacket(300, 77);
			const TOptional<LZ4PacketCodec::FBlockCodecSettings> Settings = FindBlockSettings(Codec, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Encoder);
			LZ4PacketCodec::FScopedCodecState SharedCodecState(*LZ4PacketCodec::GetCodecResources(), 0);

			if (TestTrue(FString::Printf(TEXT("%s is registered"), CodecName), Settings.IsSet()))
			{
				const FEncodedPacket FirstRandom = EncodeWith(SharedCodecState, Settings.GetValue(), RandomPacket, 300 * 8);
				const FEncodedPacket SecondRandom = EncodeWith(SharedCodecState, Settings.GetValue(), RandomPacket, 300 * 8);

				TestTrue(FString::Printf(TEXT("%s: a packet repeating the previous packet is not compressed, as no packet references an earlier one"), CodecName),
							!FirstRandom.bCompressed && !SecondRandom.bCompressed);
			}
		}

		{
			FScopedDictionaryProfiles NoDictionaries({}, {});
			const FEncodedPacket Encoded = Encode(Codec, MakeCompressiblePacket(200), 200 * 8);
			TArray<uint8> Decoded;
			bool bCompressed = true;

			TestTrue(FString::Printf(TEXT("Without a dictionary, %s sends packets raw, and they decode"), CodecName), Encoded.FramedBits == 200 * 8 + 8 &&
						!Encoded.bCompressed && Decode(Codec, Encoded.Framed, Decoded, bCompressed) && !bCompressed && Decoded == MakeCompressiblePacket(200));
			TestFalse(FString::Printf(TEXT("Without a dictionary, %s is not usable"), CodecName), IsPacketCompressionModeUsable(MakeMode(Codec, Codec)));
			TestTrue(TEXT("Without a dictionary, LZ4 is usable"), IsPacketCompressionModeUsable(MakeMode(LZ4PacketCodec::LZ4(), FPacketCompressionCodecId::None)));
		}
	}

	{
		FScopedDictionaryProfiles ScopedProfiles(Dictionary, OtherDictionary);
		const FEncodedPacket Fast = Encode(TestDictionaryCodec, DictionaryOnlyPacket, 300 * 8);
		const FEncodedPacket HC = Encode(TestHCDictionaryCodec, DictionaryOnlyPacket, 300 * 8);
		TArray<uint8> Decoded;
		bool bCompressed = false;

		TestTrue(TEXT("An LZ4Dict profile decodes the packets of an LZ4HCDict profile with the same dictionaries"), HC.bCompressed &&
					Decode(TestDictionaryCodec, HC.Framed, Decoded, bCompressed) && Decoded == DictionaryOnlyPacket);
		TestTrue(TEXT("An LZ4HCDict profile decodes the packets of an LZ4Dict profile with the same dictionaries"), Fast.bCompressed &&
					Decode(TestHCDictionaryCodec, Fast.Framed, Decoded, bCompressed) && Decoded == DictionaryOnlyPacket);
		TestTrue(TEXT("With both dictionaries, the dictionary profiles are usable"), IsPacketCompressionModeUsable(MakeMode(TestHCDictionaryCodec, TestDictionaryCodec)));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionDictionaryFileTest, "System.Engine.Net.PacketCompression.LZ4.Codec.DictionaryFile",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionDictionaryFileTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	// Some platforms keep the transient dir on another drive than the project, where only the absolute path reaches the file.
	auto MakeProfilePath = [](const FString& TargetPath)
	{
		FString RelativePath = TargetPath;

		if (FPaths::MakePathRelativeTo(RelativePath, *FPaths::ConvertRelativePathToFull(FPaths::ProjectDir())) &&
			FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), RelativePath)), TargetPath))
		{
			return RelativePath;
		}

		return TargetPath;
	};

	constexpr int32 PrefixBytes = 6000;
	const FString FullPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("PacketCompressionDictionary.bin")));
	const FString ProfilePath = MakeProfilePath(FullPath);
	TArray<uint8> FileBytes = MakeRandomPacket(PrefixBytes, 3);

	while (FileBytes.Num() < PrefixBytes + 64 * 1024)
	{
		FileBytes.Append(MakeRandomPacket(500, FileBytes.Num()));
	}

	if (!TestTrue(TEXT("The dictionary file is written"), FFileHelper::SaveArrayToFile(FileBytes, *FullPath)))
	{
		return false;
	}

	const FString LateFullPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("PacketCompressionLateDictionary.bin")));
	const FString LateProfilePath = MakeProfilePath(LateFullPath);

	IFileManager::Get().Delete(*LateFullPath);

	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*FullPath);
		IFileManager::Get().Delete(*LateFullPath);
	};

	{
		const FScopedProfile Profile(FString::Printf(TEXT("(Name=LZ4.TestFileDict, Codec=LZ4Dict, ServerToClientDictionary=%s)"), *ProfilePath));
		const FScopedProfile HCProfile(FString::Printf(TEXT("(Name=LZ4.TestFileHCDict, Codec=LZ4HCDict, ServerToClientDictionary=\"%s\")"), *ProfilePath));
		const TArray<uint8> FirstBytes(TConstArrayView<uint8>(FileBytes).Left(300));
		const TArray<uint8> LastBytes(TConstArrayView<uint8>(FileBytes).Right(300));

		TestTrue(TEXT("A loaded dictionary file makes its profile usable in its direction"), Profile.GetCodec() != FPacketCompressionCodecId::Default &&
					HCProfile.GetCodec() != FPacketCompressionCodecId::Default && IsPacketCompressionModeUsable(MakeMode(HCProfile.GetCodec(), LZ4PacketCodec::LZ4())));
		TestTrue(TEXT("The last 64 KB of the file are the dictionary"), Encode(Profile.GetCodec(), LastBytes, 300 * 8).bCompressed);
		TestFalse(TEXT("Bytes before the last 64 KB of the file are not in the dictionary"), Encode(Profile.GetCodec(), FirstBytes, 300 * 8).bCompressed);
		TestFalse(TEXT("A profile is not usable in a direction without a dictionary file"), IsPacketCompressionModeUsable(MakeMode(LZ4PacketCodec::LZ4(), Profile.GetCodec())));
	}

	{
		const FScopedProfile Profile(FString::Printf(TEXT("(Name=LZ4.TestAbsoluteDict, Codec=LZ4Dict, ServerToClientDictionary=\"%s\")"), *FullPath));

		TestTrue(TEXT("An absolute dictionary path is loaded as is"), IsPacketCompressionModeUsable(MakeMode(Profile.GetCodec(), LZ4PacketCodec::LZ4())));
	}

	TestEqual(TEXT("A volume-qualified dictionary path is used as is"), LZ4PacketCodec::GetDictionaryFilePath(TEXT("cache:/Dictionary.bin")), FString(TEXT("cache:/Dictionary.bin")));
	TestEqual(TEXT("A relative dictionary path is under the project directory"), LZ4PacketCodec::GetDictionaryFilePath(TEXT("Content/Dictionary.bin")),
				FPaths::Combine(FPaths::ProjectDir(), TEXT("Content/Dictionary.bin")));

	{
		const FScopedProfile Profile(FString::Printf(TEXT("(Name=LZ4.TestLateDict, Codec=LZ4Dict, ServerToClientDictionary=%s, ClientToServerDictionary=%s)"),
														*LateProfilePath, *ProfilePath));

		PacketCompression::ResetLoggedMessagesForTests();

		AddExpectedMessagePlain(TEXT("Could not load the ServerToClient dictionary of packet compression profile LZ4.TestLateDict from"), ELogVerbosity::Error,
								EAutomationExpectedMessageFlags::Contains, 1);

		TestFalse(TEXT("A dictionary file which does not load leaves its profile unusable in its direction"),
					IsPacketCompressionModeUsable(MakeMode(Profile.GetCodec(), LZ4PacketCodec::LZ4())));
		TestFalse(TEXT("A dictionary file which still does not load stays unusable, and its error is not logged again"),
					IsPacketCompressionModeUsable(MakeMode(Profile.GetCodec(), LZ4PacketCodec::LZ4())));
		TestTrue(TEXT("The profile's other direction is unaffected"), IsPacketCompressionModeUsable(MakeMode(LZ4PacketCodec::LZ4(), Profile.GetCodec())));

		if (TestTrue(TEXT("The late dictionary file is written"), FFileHelper::SaveArrayToFile(FileBytes, *LateFullPath)))
		{
			TestTrue(TEXT("A dictionary which did not load is loaded at the next check"), IsPacketCompressionModeUsable(MakeMode(Profile.GetCodec(), LZ4PacketCodec::LZ4())));
		}
	}

	return true;
}


namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	static const FPacketCompressionCodecId HistoryCodecs[] = { LZ4PacketCodec::LZ4HCHistory(), LZ4PacketCodec::LZ4History() };

	/** History codec and index setting for one simulated link. Only LZ4Hist uses the index setting. */
	struct FHistoryVariant
	{
		FPacketCompressionCodecId Codec;
		bool bLZ4Index;
		const TCHAR* Name;
	};

	static const FHistoryVariant HistoryVariants[] =
	{
		{ LZ4PacketCodec::LZ4HCHistory(), true, TEXT("LZ4HCHist") },
		{ LZ4PacketCodec::LZ4History(), true, TEXT("LZ4Hist") },
		{ LZ4PacketCodec::LZ4History(), false, TEXT("LZ4Hist without LZ4Index") },
	};

	/** Builds a packet with a 14-bit sequence number and a termination bit at a random position in the last byte. */
	static TArray<uint8> MakeHistoryTestPacket(int32 PacketId, int32 PayloadBytes, int32 Seed)
	{
		FRandomStream Random(Seed);
		TArray<uint8> Packet = MakeGameLikePacket(4 + PayloadBytes, Seed);
		const uint32 PackedHeader = ((static_cast<uint32>(PacketId) & 0x3FFF) << 18) | static_cast<uint32>(Random.RandRange(0, (1 << 18) - 1));
		const int32 TerminationBit = Random.RandRange(0, 7);

		for (int32 ByteIdx=0; ByteIdx<4; ByteIdx++)
		{
			Packet[ByteIdx] = static_cast<uint8>(PackedHeader >> (ByteIdx * 8));
		}

		Packet.Add(static_cast<uint8>((Random.RandRange(0, 255) & ((1 << TerminationBit) - 1)) | (1 << TerminationBit)));

		return Packet;
	}

	static int64 GetPacketBitsBeforeTermination(TConstArrayView<uint8> Packet)
	{
		if (Packet.Num() <= 0 || Packet.Last() == 0)
		{
			return INDEX_NONE;
		}

		return ((Packet.Num() - 1) * 8) + static_cast<int64>(FPlatformMath::FloorLog2(Packet.Last()));
	}

	/** Returns the bytes visible to the receiver after removing the termination bit. */
	static TArray<uint8> GetReaderBytes(TConstArrayView<uint8> Packet)
	{
		const int64 NumBits = GetPacketBitsBeforeTermination(Packet);

		if (NumBits == INDEX_NONE)
		{
			return TArray<uint8>();
		}

		FBitReader Reader(Packet.GetData(), NumBits);

		return TArray<uint8>(Reader.GetData(), static_cast<int32>(Reader.GetNumBytes()));
	}

	static bool EndsMatch(TConstArrayView<uint8> A, TConstArrayView<uint8> B, int32 NumBytes)
	{
		return A.Num() >= NumBytes && B.Num() >= NumBytes && FMemory::Memcmp(A.Right(NumBytes).GetData(), B.Right(NumBytes).GetData(), NumBytes) == 0;
	}

	static LZ4PacketCodec::FHistoryEncoderSettings GetEncoderSettings(FPacketCompressionCodecId Codec)
	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(Codec);

		if (!ensureMsgf(Profile.IsValid() && LZ4PacketCodec::IsHistoryKind(Profile->Kind), TEXT("%s is not a registered history codec."), *LexToString(Codec)))
		{
			return LZ4PacketCodec::FHistoryEncoderSettings();
		}

		return LZ4PacketCodec::MakeHistoryEncoderSettings(*Profile);
	}

	static LZ4PacketCodec::FHistoryEncoderSettings GetEncoderSettings(FPacketCompressionCodecId Codec, bool bLZ4Index)
	{
		FScopedCVarString LZ4Index(TEXT("net.PacketCompression.History.LZ4Index"), bLZ4Index ? TEXT("1") : TEXT("0"));

		return GetEncoderSettings(Codec);
	}

	static int32 GetDecoderBytes(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction = EPacketCompressionDirection::ServerToClient)
	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(Codec);

		if (!ensureMsgf(Profile.IsValid() && LZ4PacketCodec::IsHistoryKind(Profile->Kind), TEXT("%s is not a registered history codec."), *LexToString(Codec)))
		{
			return 256 * 1024;
		}

		return LZ4PacketCodec::GetHistoryDecoderBytes(*Profile, Direction);
	}

	/** Traffic, delivery and acknowledgement settings for a simulated connection. Delays are measured in sends. */
	struct FHistoryLinkSettings
	{
		FPacketCompressionCodecId Codec = LZ4PacketCodec::LZ4HCHistory();

		/** Traffic direction determines the built-in codec's receiver capacity. */
		EPacketCompressionDirection Direction = EPacketCompressionDirection::ServerToClient;

		/** Default index setting for LZ4Hist unless the profile supplies its own. */
		bool bLZ4Index = true;

		int32 FirstPacketId = 100;
		int32 NumPackets = 2000;
		int32 MinPayloadBytes = 36;
		int32 MaxPayloadBytes = 960;
		int32 LossPercent = 0;

		/** Drops the last BurstLength sends of each period. Zero disables burst loss. */
		int32 BurstPeriod = 0;
		int32 BurstLength = 0;

		/** Maximum random delay in sends, added to any periodic delay. */
		int32 MaxReorder = 0;

		/** Adds DelaySends to the first send of each period. A period of zero disables the delay. */
		int32 DelayPeriod = 0;
		int32 DelaySends = 0;

		/** Upper bound on random acknowledgement delay in sends, before applying the blackout. */
		int32 MaxAckDelay = 0;

		/** Lower bound on random acknowledgement delay, capped at MaxAckDelay. */
		int32 MinAckDelay = 0;

		/** Earliest scheduled arrival for acknowledgements during the simulated traffic. */
		int32 AckBlackoutPackets = 0;

		int32 DuplicatePercent = 0;
		/** Chance of encoding a packet twice independently of duplicating a frame on the link. */
		int32 DoubleEncodePercent = 0;

		int32 AckLossPercent = 0;

		/** Use the connection interface so the encoder infers packet IDs from sequence numbers. */
		bool bConnectionEntryPoints = false;

		int32 Seed = 1;

		/** Independent verification settings during encoding and decoding. The sender controls the frame flag. */
		bool bSenderVerifyHistory = false;
		bool bReceiverVerifyHistory = false;

		/** Packet ID whose accepted bytes the receiver alters to simulate divergent histories. */
		int32 AlteredPacketId = INDEX_NONE;

		/** Stop the simulation on the first corrupt packet. */
		bool bStopAtCorrupt = false;
	};

	/** Frame counts, timing and history comparisons from one simulated connection. */
	struct FHistoryLinkResult
	{
		int32 Sent = 0;
		int32 RawFrames = 0;
		int32 BlockFrames = 0;
		int32 HistoryFrames = 0;
		int32 NoStoreFrames = 0;
		int32 FirstHistoryFrameIndex = INDEX_NONE;
		int32 Accepted = 0;
		int32 Delivered = 0;
		int32 NotDelivered = 0;
		int32 Drops = 0;
		int32 Malformed = 0;
		int32 Corrupt = 0;
		int32 FirstCorruptPacketId = INDEX_NONE;
		int32 VerifiedHistoryFrames = 0;
		int64 FramedBytes = 0;
		int32 NotIntact = 0;
		int32 DictionaryChecks = 0;
		int32 DictionaryMismatches = 0;
		int32 StoreFlagMismatches = 0;
		int32 EncoderRebuilds = 0;
		int32 DecoderCompactions = 0;
		uint32 EncoderAppends = 0;
		uint32 DecoderAppendsUpToNotified = 0;
		int32 SenderNotifiedId = 0;
		int32 EncoderNotifiedId = 0;
		bool bHistoriesMatch = false;
		bool bFullyNotified = false;
		int32 MaxPendingPackets = 0;
		int64 SavedBytes = 0;
		double EncodeSeconds = 0.0;
		double DecodeSeconds = 0.0;
		double AppendSeconds = 0.0;
		double SenderAppendSeconds = 0.0;
		TArray<bool> NoStoreBySend;
		TArray<bool> HistoryBySend;
		FString FirstProblem;
	};

	/**
	 * Simulates one direction of packet compression with separate queues for data and acknowledgements.
	 * Both ends exchange notification headers so lost or delayed replies affect the sender's history.
	 */
	class FHistoryLink
	{
	public:
		explicit FHistoryLink(const FHistoryLinkSettings& InSettings)
			: Settings(InSettings)
			, Random(InSettings.Seed)
			, Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(InSettings.Codec, InSettings.bLZ4Index))
			, Decoder(GetDecoderBytes(InSettings.Codec, InSettings.Direction))
			, SenderNextId(InSettings.FirstPacketId)
			, SenderNotifiedId(InSettings.FirstPacketId - 1)
			, ReceiverNewestId(InSettings.FirstPacketId - 1)
		{
			SenderNotify.Init(FNetPacketNotify::SequenceNumberT(ReceiverFirstPacketId - 1), FNetPacketNotify::SequenceNumberT(InSettings.FirstPacketId));
			ReceiverNotify.Init(FNetPacketNotify::SequenceNumberT(InSettings.FirstPacketId - 1), FNetPacketNotify::SequenceNumberT(ReceiverFirstPacketId));
			Result.HistoryBySend.SetNumZeroed(Settings.NumPackets);
			Result.NoStoreBySend.SetNumZeroed(Settings.NumPackets);
		}

		/** Runs the scheduled sends and allows up to 100000 more steps for outstanding packets and notices. */
		FHistoryLinkResult Run()
		{
			for (int32 SendIdx=0; SendIdx<Settings.NumPackets && !bClosed; SendIdx++)
			{
				ProcessReceiverPackets(SendIdx);
				SendPacket(SendIdx, true);

				Result.MaxPendingPackets = FMath::Max(Result.MaxPendingPackets, Encoder.GetPendingPacketCount());

				ProcessSenderPackets(SendIdx);
				SendReceiverPacket(SendIdx, true);
			}

			const int32 LastSentId = SenderNextId - 1;

			for (int32 Time=Settings.NumPackets; Time<Settings.NumPackets + 100000 && !bClosed && (SenderNotifiedId < LastSentId || SenderPackets.Num() > 0); Time++)
			{
				ProcessReceiverPackets(Time);

				if (SenderNotifiedId < LastSentId && SenderPackets.Num() == 0)
				{
					SendPacket(INDEX_NONE, false);
				}

				ProcessSenderPackets(Time);
				SendReceiverPacket(Time, false);
			}

			uint32 DecoderAppends = 0;
			const TConstArrayView<uint8> EncoderHistory = Encoder.GetHistory();
			const TConstArrayView<uint8> DecoderHistory = Decoder.GetHistoryUpToForTests(Encoder.GetNotifiedId(), DecoderAppends);

			Result.bFullyNotified = SenderNotifiedId >= LastSentId;
			Result.bHistoriesMatch = EndsMatch(EncoderHistory, DecoderHistory, FMath::Min(EncoderHistory.Num(), LZ4PacketCodec::Private::MaxWindowBytes));
			Result.EncoderRebuilds = Encoder.GetRebuildCount();
			Result.DecoderCompactions = Decoder.GetCompactionCount();
			Result.EncoderAppends = Encoder.GetAppendCount();
			Result.DecoderAppendsUpToNotified = DecoderAppends;
			Result.SenderNotifiedId = SenderNotifiedId;
			Result.EncoderNotifiedId = Encoder.GetNotifiedId();

			return MoveTemp(Result);
		}

	private:
		static constexpr int32 ReceiverFirstPacketId = 5000;

		/** Queued transmission with its arrival order and the sender's window hash and size. */
		struct FInFlight
		{
			int32 ArrivalTime;
			int32 Order;
			int32 PacketId;
			TArray<uint8> Bytes;
			uint64 EncoderWindowHash;
			int32 EncoderWindowBytes;
		};

		void NoteProblem(const FString& Problem)
		{
			Result.FirstProblem = Result.FirstProblem.IsEmpty() ? Problem : Result.FirstProblem;
		}

		void SendPacket(int32 SendIdx, bool bImpaired)
		{
			const int32 PacketId = SenderNextId++;
			FBitWriter Writer(MAX_PACKET_SIZE * 8, true);

			SenderNotify.WriteHeader(Writer);

			const TArray<uint8> Payload = MakeGameLikePacket(Random.RandRange(Settings.MinPayloadBytes, Settings.MaxPayloadBytes), Settings.Seed * 100003 + PacketId);

			Writer.Serialize(const_cast<uint8*>(Payload.GetData()), Payload.Num());

			for (int32 ExtraBits=Random.RandRange(0, 7); ExtraBits>0; ExtraBits--)
			{
				Writer.WriteBit(Random.RandRange(0, 1));
			}

			Writer.WriteBit(1);
			SenderNotify.CommitAndIncrementOutSeq();

			const TArray<uint8>& Packet = SentPackets.Add(PacketId, TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes())));
			const bool bFirstStore = EncodeAndSend(SendIdx, PacketId, Packet, bImpaired);

			Result.Sent++;

			if (bImpaired && Random.RandRange(0, 99) < Settings.DoubleEncodePercent)
			{
				Result.StoreFlagMismatches += EncodeAndSend(SendIdx, PacketId, Packet, bImpaired) != bFirstStore ? 1 : 0;
			}
		}

		bool EncodeAndSend(int32 SendIdx, int32 PacketId, const TArray<uint8>& Packet, bool bImpaired)
		{
			using namespace UE::Net::LZ4PacketCodec::Private;

			TArray<uint8> Framed;
			const double StartSeconds = FPlatformTime::Seconds();
			int32 FramedBits = 0;
			bool bStore = false;

			Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));

			FScopedCVarString VerifyHistory(TEXT("net.PacketCompression.History.VerifyHistory"), Settings.bSenderVerifyHistory ? TEXT("1") : TEXT("0"));

			if (Settings.bConnectionEntryPoints)
			{
				bool bCompressed = false;
				bool bHistory = false;
				bool bNoStore = false;

				FramedBits = Encoder.EncodeOutgoingPacket(Packet, Packet.Num() * 8, MaxFramedBits, true, Framed, bCompressed, bHistory, bNoStore);
				bStore = FramedBits > 0 && !bNoStore;
			}
			else
			{
				LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
				const LZ4PacketCodec::FPacketHistoryFramePlan Plan = Encoder.PlanPacket(PacketId, Packet);

				FramedBits = Encoder.EncodePacket(Plan, Packet, Packet.Num() * 8, MaxFramedBits, CodecState, Framed);
				bStore = Plan.bStore;
			}

			Result.EncodeSeconds += FPlatformTime::Seconds() - StartSeconds;

			if (FramedBits <= 0)
			{
				NoteProblem(FString::Printf(TEXT("packet %d does not frame"), PacketId));

				return bStore;
			}

			Framed.SetNum(FMath::DivideAndRoundUp(FramedBits, 8));

			const EFrameKind Kind = GetFrameKind(Framed[0]);
			const bool bNoStore = (Framed[0] & FrameNoStoreFlag) != 0;
			const TConstArrayView<uint8> EncoderWindow = Encoder.GetWindow();

			Result.RawFrames += Kind == EFrameKind::Raw ? 1 : 0;
			Result.BlockFrames += Kind == EFrameKind::Block ? 1 : 0;
			Result.HistoryFrames += Kind == EFrameKind::History ? 1 : 0;
			Result.NoStoreFrames += bNoStore ? 1 : 0;
			Result.VerifiedHistoryFrames += Kind == EFrameKind::History && (Framed[0] & FrameVerifyHistoryFlag) != 0 ? 1 : 0;
			Result.FramedBytes += Framed.Num();
			Result.SavedBytes += Packet.Num() - Framed.Num();

			if (Result.HistoryBySend.IsValidIndex(SendIdx))
			{
				Result.HistoryBySend[SendIdx] = Kind == EFrameKind::History;
				Result.NoStoreBySend[SendIdx] = bNoStore;
			}

			if (Kind == EFrameKind::History && Result.FirstHistoryFrameIndex == INDEX_NONE)
			{
				Result.FirstHistoryFrameIndex = SendIdx;
			}

			const bool bLost = bImpaired && (Random.RandRange(0, 99) < Settings.LossPercent ||
								(Settings.BurstPeriod > 0 && (SendIdx % Settings.BurstPeriod) >= Settings.BurstPeriod - Settings.BurstLength));
			const int32 Copies = bLost ? 0 : ((bImpaired && Random.RandRange(0, 99) < Settings.DuplicatePercent) ? 2 : 1);
			const int32 Now = FMath::Max(SendIdx, LastTime);

			const int32 Delay = bImpaired && Settings.DelayPeriod > 0 && (SendIdx % Settings.DelayPeriod) == 0 ? Settings.DelaySends : 0;

			for (int32 CopyIdx=0; CopyIdx<Copies; CopyIdx++)
			{
				SenderPackets.Add({ Now + Delay + (bImpaired ? Random.RandRange(0, Settings.MaxReorder) : 0), NextOrder++, PacketId, Framed,
									FXxHash64::HashBuffer(EncoderWindow.GetData(), EncoderWindow.Num()).Hash, EncoderWindow.Num() });
			}

			return bStore;
		}

		static void SortByArrival(TArray<FInFlight>& Packets)
		{
			Packets.Sort([](const FInFlight& A, const FInFlight& B)
				{
					return A.ArrivalTime != B.ArrivalTime ? A.ArrivalTime < B.ArrivalTime : A.Order < B.Order;
				});
		}

		void ProcessSenderPackets(int32 Now)
		{
			LastTime = FMath::Max(LastTime, Now);
			SortByArrival(SenderPackets);

			while (SenderPackets.Num() > 0 && SenderPackets[0].ArrivalTime <= Now && !bClosed)
			{
				const FInFlight Arrival = MoveTemp(SenderPackets[0]);

				SenderPackets.RemoveAt(0);
				ReceivePacket(Arrival);
			}
		}

		void ReceivePacket(const FInFlight& Arrival)
		{
			LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), TestMaxPacketBytes);
			TArray<uint8> Scratch;
			TConstArrayView<uint8> Decoded;
			bool bCompressed = false;
			bool bHistory = false;
			const double StartSeconds = FPlatformTime::Seconds();
			PacketCompression::EPacketHistoryDecodeResult DecodeResult = PacketCompression::EPacketHistoryDecodeResult::Corrupt;
			FScopedCVarString VerifyHistory(TEXT("net.PacketCompression.History.VerifyHistory"), Settings.bReceiverVerifyHistory ? TEXT("1") : TEXT("0"));

			if (Settings.bConnectionEntryPoints)
			{
				int32 DecodedBits = 0;

				Scratch.SetNumUninitialized(MAX_PACKET_SIZE);
				DecodeResult = Decoder.DecodeIncomingPacket(ReceiverNewestId, Arrival.Bytes, Arrival.Bytes.Num() * 8, Scratch, Decoded, DecodedBits, bCompressed, bHistory);
			}
			else
			{
				DecodeResult = Decoder.DecodePacket(ReceiverNewestId, Arrival.Bytes, CodecState, Decoded, bCompressed, bHistory);
			}

			Result.DecodeSeconds += FPlatformTime::Seconds() - StartSeconds;

			if (DecodeResult == PacketCompression::EPacketHistoryDecodeResult::Corrupt)
			{
				Result.Corrupt++;
				Result.FirstCorruptPacketId = Result.FirstCorruptPacketId == INDEX_NONE ? Arrival.PacketId : Result.FirstCorruptPacketId;
				NoteProblem(FString::Printf(TEXT("packet %d is corrupt"), Arrival.PacketId));
				bClosed = Settings.bStopAtCorrupt;

				return;
			}

			if (DecodeResult == PacketCompression::EPacketHistoryDecodeResult::Malformed)
			{
				Result.Malformed++;
				NoteProblem(FString::Printf(TEXT("packet %d is malformed"), Arrival.PacketId));

				return;
			}

			if (DecodeResult == PacketCompression::EPacketHistoryDecodeResult::Drop)
			{
				Result.Drops++;

				return;
			}

			if (SentPackets.FindChecked(Arrival.PacketId) != TArray<uint8>(Decoded))
			{
				Result.NotIntact++;
				NoteProblem(FString::Printf(TEXT("packet %d does not decode intact"), Arrival.PacketId));

				return;
			}

			if (bHistory)
			{
				const TArray<uint8> DecoderWindow = Decoder.GetLastDictionaryForTests();

				Result.DictionaryChecks++;

				if (DecoderWindow.Num() < Arrival.EncoderWindowBytes ||
					FXxHash64::HashBuffer(TConstArrayView<uint8>(DecoderWindow).Right(Arrival.EncoderWindowBytes).GetData(), Arrival.EncoderWindowBytes).Hash != Arrival.EncoderWindowHash)
				{
					Result.DictionaryMismatches++;
					NoteProblem(FString::Printf(TEXT("packet %d: the dictionaries of the two ends differ"), Arrival.PacketId));
				}
			}

			const TArray<uint8> ReaderBytes = GetReaderBytes(Decoded);
			FBitReader Reader(ReaderBytes.GetData(), GetPacketBitsBeforeTermination(Decoded));
			FNetPacketNotify::FNotificationHeader Header;

			if (ReaderBytes.Num() == 0 || !ReceiverNotify.ReadHeader(Header, Reader))
			{
				NoteProblem(FString::Printf(TEXT("packet %d has no readable header"), Arrival.PacketId));

				return;
			}

			const int32 SequenceDelta = ReceiverNotify.GetSequenceDelta(Header);

			if (SequenceDelta <= 0)
			{
				return;
			}

			const int32 UpdatedSequenceDelta = ReceiverNotify.Update(Header, [](FNetPacketNotify::SequenceNumberT AckedSequence, bool bDelivered) {});

			if (ReceiverNotify.IsWaitingForSequenceHistoryFlush())
			{
				ReceiverNewestId += UpdatedSequenceDelta;

				return;
			}

			ReceiverNewestId += SequenceDelta;

			if (ReceiverNewestId != Arrival.PacketId)
			{
				NoteProblem(FString::Printf(TEXT("the receiver counts packet %d as %d"), Arrival.PacketId, ReceiverNewestId));
			}

			ReceiverNotify.AckSeq(Header.Seq);
			Result.Accepted++;

			TArray<uint8> AcceptedBytes = ReaderBytes;

			if (ReceiverNewestId == Settings.AlteredPacketId && AcceptedBytes.Num() > 8)
			{
				AcceptedBytes[AcceptedBytes.Num() / 2] ^= 0xFF;
			}

			const double AppendStartSeconds = FPlatformTime::Seconds();

			if (Settings.bConnectionEntryPoints)
			{
				Decoder.NotifyIncomingPacketAccepted(ReceiverNewestId, AcceptedBytes);
			}
			else
			{
				Decoder.OnPacketAcknowledged(ReceiverNewestId, AcceptedBytes);
			}

			Result.AppendSeconds += FPlatformTime::Seconds() - AppendStartSeconds;
		}

		void SendReceiverPacket(int32 Now, bool bImpaired)
		{
			FBitWriter Writer(256 * 8, true);

			ReceiverNotify.WriteHeader(Writer);
			Writer.WriteBit(1);
			ReceiverNotify.CommitAndIncrementOutSeq();

			if (bImpaired && Random.RandRange(0, 99) < Settings.AckLossPercent)
			{
				return;
			}

			const int32 ArrivalTime = bImpaired ? FMath::Max(Now + Random.RandRange(FMath::Min(Settings.MinAckDelay, Settings.MaxAckDelay), Settings.MaxAckDelay), Settings.AckBlackoutPackets) : Now + 1;

			ReceiverPackets.Add({ ArrivalTime, NextOrder++, INDEX_NONE, TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes())), 0, 0 });
		}

		void ProcessReceiverPackets(int32 Now)
		{
			LastTime = FMath::Max(LastTime, Now);
			SortByArrival(ReceiverPackets);

			while (ReceiverPackets.Num() > 0 && ReceiverPackets[0].ArrivalTime <= Now)
			{
				const FInFlight Arrival = MoveTemp(ReceiverPackets[0]);
				FBitReader Reader(Arrival.Bytes.GetData(), GetPacketBitsBeforeTermination(Arrival.Bytes));
				FNetPacketNotify::FNotificationHeader Header;

				ReceiverPackets.RemoveAt(0);

				if (!SenderNotify.ReadHeader(Header, Reader) || SenderNotify.GetSequenceDelta(Header) <= 0)
				{
					continue;
				}

				SenderNotify.Update(Header, [this](FNetPacketNotify::SequenceNumberT AckedSequence, bool bDelivered)
					{
						SenderNotifiedId++;

						if (FNetPacketNotify::SequenceNumberT(SenderNotifiedId) != AckedSequence)
						{
							NoteProblem(FString::Printf(TEXT("the sender is notified of sequence %u as packet %d"), AckedSequence.Get(), SenderNotifiedId));
						}

						Result.Delivered += bDelivered ? 1 : 0;
						Result.NotDelivered += bDelivered ? 0 : 1;

						const double StartSeconds = FPlatformTime::Seconds();

						if (Settings.bConnectionEntryPoints)
						{
							Encoder.NotifyPacketDelivery(SenderNotifiedId, bDelivered);
						}
						else
						{
							Encoder.OnPacketNotified(SenderNotifiedId, bDelivered);
						}

						Result.AppendSeconds += FPlatformTime::Seconds() - StartSeconds;
						Result.SenderAppendSeconds += FPlatformTime::Seconds() - StartSeconds;
					});

				if (!SenderNotify.IsWaitingForSequenceHistoryFlush())
				{
					SenderNotify.AckSeq(Header.Seq);
				}
			}
		}

		const FHistoryLinkSettings& Settings;
		FRandomStream Random;
		LZ4PacketCodec::FPacketHistoryEncoder Encoder;
		LZ4PacketCodec::FPacketHistoryDecoder Decoder;
		FNetPacketNotify SenderNotify;
		FNetPacketNotify ReceiverNotify;
		FHistoryLinkResult Result;
		TMap<int32, TArray<uint8>> SentPackets;
		TArray<FInFlight> SenderPackets;
		TArray<FInFlight> ReceiverPackets;
		int32 NextOrder = 0;
		int32 LastTime = 0;
		bool bClosed = false;
		int32 SenderNextId;
		int32 SenderNotifiedId;
		int32 ReceiverNewestId;
	};

	static FHistoryLinkResult RunHistoryLink(const FHistoryLinkSettings& Settings)
	{
		return FHistoryLink(Settings).Run();
	}

	static void TestHistoryLink(FAutomationTestBase& Test, const FString& Context, const FHistoryLinkResult& Result)
	{
		Test.TestTrue(FString::Printf(TEXT("%s: no packet is corrupt, and every accepted packet decodes intact (%d corrupt, %d not intact). First problem: %s"), *Context,
						Result.Corrupt, Result.NotIntact, *Result.FirstProblem), Result.Corrupt == 0 && Result.NotIntact == 0 && Result.FirstProblem.IsEmpty());
		Test.TestTrue(FString::Printf(TEXT("%s: History frames are sent, and both ends compress each against the same bytes (%d frames, %d checked, %d mismatches)"), *Context,
						Result.HistoryFrames, Result.DictionaryChecks, Result.DictionaryMismatches), Result.HistoryFrames > 0 && Result.DictionaryChecks > 0 &&
						Result.DictionaryMismatches == 0);
		Test.TestTrue(FString::Printf(TEXT("%s: once the sender is notified of every packet, both histories end with the same bytes and hold the same count up to the notified packet (%u and %u packets)"),
						*Context, Result.EncoderAppends, Result.DecoderAppendsUpToNotified), Result.bFullyNotified && Result.bHistoriesMatch &&
						Result.EncoderAppends == Result.DecoderAppendsUpToNotified);
	}

	static PacketCompression::EPacketHistoryDecodeResult DecodeForTest(LZ4PacketCodec::FPacketHistoryDecoder& Decoder, int32 LastPacketId, TConstArrayView<uint8> Framed,
																		TArray<uint8>& OutDecoded)
	{
		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), TestMaxPacketBytes);
		TConstArrayView<uint8> Decoded;
		bool bCompressed = false;
		bool bHistory = false;
		const PacketCompression::EPacketHistoryDecodeResult Result = Decoder.DecodePacket(LastPacketId, Framed, CodecState, Decoded, bCompressed, bHistory);

		OutDecoded = TArray<uint8>(Decoded);

		return Result;
	}

	static PacketCompression::EPacketHistoryDecodeResult DecodeForTest(LZ4PacketCodec::FPacketHistoryDecoder& Decoder, int32 LastPacketId, TConstArrayView<uint8> Framed)
	{
		TArray<uint8> Decoded;

		return DecodeForTest(Decoder, LastPacketId, Framed, Decoded);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryRoundTripTest, "System.Engine.Net.PacketCompression.LZ4.History.RoundTrip",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (const FHistoryVariant& Variant : HistoryVariants)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Variant.Codec;
		Settings.bLZ4Index = Variant.bLZ4Index;
		Settings.MaxAckDelay = 4;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);
		const FString Context = Variant.Name;

		TestHistoryLink(*this, Context, Result);
		TestTrue(FString::Printf(TEXT("%s: History frames start once the sender holds an acknowledged packet (first at send %d, %d of %d)"), *Context,
					Result.FirstHistoryFrameIndex, Result.HistoryFrames, Settings.NumPackets), Result.FirstHistoryFrameIndex > 0 && Result.HistoryFrames > Settings.NumPackets / 2);
		TestTrue(FString::Printf(TEXT("%s: the packets before it are compressed on their own"), *Context), Result.BlockFrames > 0);
		TestEqual(FString::Printf(TEXT("%s: without loss every packet is accepted"), *Context), Result.Accepted, Result.Sent);
		TestEqual(FString::Printf(TEXT("%s: without loss every packet is notified as delivered"), *Context), Result.NotDelivered, 0);
		TestEqual(FString::Printf(TEXT("%s: without loss no packet is dropped"), *Context), Result.Drops, 0);
		TestTrue(FString::Printf(TEXT("%s: the history saves bytes (%lld)"), *Context, Result.SavedBytes), Result.SavedBytes > 0);

		AddInfo(FString::Printf(TEXT("%s, provisional timings over %d packets: encode %.2f us, history appends of both ends %.2f us, decode %.2f us per packet, %lld bytes saved."),
								*Context, Settings.NumPackets, Result.EncodeSeconds * 1e6 / Settings.NumPackets, Result.AppendSeconds * 1e6 / Settings.NumPackets,
								Result.DecodeSeconds * 1e6 / Settings.NumPackets, Result.SavedBytes));
	}

	return true;
}


#if !UE_BUILD_SHIPPING

namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	/** Captures LogNet messages from all threads for this scope. */
	class FScopedLogNetCapture : public FOutputDevice
	{
	public:
		FScopedLogNetCapture()
		{
			GLog->AddOutputDevice(this);
		}

		virtual ~FScopedLogNetCapture() override
		{
			GLog->RemoveOutputDevice(this);
		}

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category == LogNet.GetCategoryName())
			{
				UE::TUniqueLock Lock(LinesMutex);

				Lines.Add(V);
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override
		{
			return true;
		}

		virtual bool CanBeUsedOnMultipleThreads() const override
		{
			return true;
		}

		/** Counts captured lines containing Text with case-sensitive matching. */
		int32 CountLines(const FString& Text)
		{
			UE::TUniqueLock Lock(LinesMutex);

			return Lines.FilterByPredicate([&Text](const FString& CurLine)
				{
					return CurLine.Contains(Text, ESearchCase::CaseSensitive);
				}).Num();
		}

	private:
		UE::FMutex LinesMutex;
		TArray<FString> Lines;
	};
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryVerifyTest, "System.Engine.Net.PacketCompression.LZ4.History.VerifyHistory",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryVerifyTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (const FHistoryVariant& Variant : HistoryVariants)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Variant.Codec;
		Settings.bLZ4Index = Variant.bLZ4Index;
		Settings.NumPackets = 400;
		Settings.MaxAckDelay = 4;

		const FHistoryLinkResult Off = RunHistoryLink(Settings);

		Settings.bSenderVerifyHistory = true;

		const FHistoryLinkResult SenderOn = RunHistoryLink(Settings);

		Settings.bReceiverVerifyHistory = true;

		const FHistoryLinkResult BothOn = RunHistoryLink(Settings);

		Settings.bSenderVerifyHistory = false;

		const FHistoryLinkResult ReceiverOn = RunHistoryLink(Settings);
		const FString Context = Variant.Name;

		TestHistoryLink(*this, Context + TEXT(", VerifyHistory off at both ends"), Off);
		TestHistoryLink(*this, Context + TEXT(", VerifyHistory on at the sender only"), SenderOn);
		TestHistoryLink(*this, Context + TEXT(", VerifyHistory on at both ends"), BothOn);
		TestHistoryLink(*this, Context + TEXT(", VerifyHistory on at the receiver only"), ReceiverOn);
		TestTrue(FString::Printf(TEXT("%s: with VerifyHistory off at the sender, no History frame carries the check (%d and %d)"), *Context, Off.VerifiedHistoryFrames,
					ReceiverOn.VerifiedHistoryFrames), Off.VerifiedHistoryFrames == 0 && ReceiverOn.VerifiedHistoryFrames == 0 && Off.FramedBytes == ReceiverOn.FramedBytes);
		TestTrue(FString::Printf(TEXT("%s: with VerifyHistory on at the sender, History frames carry the check, whatever the receiver's setting (%d and %d of %d and %d)"), *Context,
					SenderOn.VerifiedHistoryFrames, BothOn.VerifiedHistoryFrames, SenderOn.HistoryFrames, BothOn.HistoryFrames),
					SenderOn.VerifiedHistoryFrames > 0 && SenderOn.VerifiedHistoryFrames == BothOn.VerifiedHistoryFrames);
		TestTrue(FString::Printf(TEXT("%s: the check costs bytes only when the sender sends it (%lld bytes off, %lld on)"), *Context, Off.FramedBytes, SenderOn.FramedBytes),
					Off.FramedBytes < SenderOn.FramedBytes);
	}

	AddExpectedError(TEXT("History check failed for packet [0-9]+, compressed against the history up to packet [0-9]+: sender window hash 0x"), EAutomationExpectedErrorFlags::Contains,
						UE_ARRAY_COUNT(HistoryCodecs));

	for (const FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString Context = LexToString(Codec);
		FHistoryLinkSettings Settings;

		Settings.Codec = Codec;
		Settings.NumPackets = 400;
		Settings.bSenderVerifyHistory = true;
		Settings.AlteredPacketId = Settings.FirstPacketId + 20;
		Settings.bStopAtCorrupt = true;

		FScopedLogNetCapture LogCapture;

		ResetEnsureState();

		FEnsureScope ExpectedEnsure([](const FEnsureHandlerArgs& Args)
			{
				return Args.Message != nullptr &&
						FCString::Strcmp(Args.Message, TEXT("The packet compression histories of the two ends of a connection differ (net.PacketCompression.History.VerifyHistory).")) == 0;
			});

		const FHistoryLinkResult Result = RunHistoryLink(Settings);

		TestEqual(FString::Printf(TEXT("%s: the receiver ensures"), *Context), ExpectedEnsure.GetCount(), 1);

		TestTrue(FString::Printf(TEXT("%s: with the receiver's history changed at packet %d, a later History frame is corrupt (packet %d), and the link stops there (%d corrupt)"),
					*Context, Settings.AlteredPacketId, Result.FirstCorruptPacketId, Result.Corrupt), Result.Corrupt == 1 && Result.FirstCorruptPacketId > Settings.AlteredPacketId);
		TestEqual(FString::Printf(TEXT("%s: the receiver reports that packet's id"), *Context),
					LogCapture.CountLines(FString::Printf(TEXT("History check failed for packet %d, compressed against the history up to packet "), Result.FirstCorruptPacketId)), 1);
	}

	return true;
}

#endif // !UE_BUILD_SHIPPING


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryLossTest, "System.Engine.Net.PacketCompression.LZ4.History.Loss",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryLossTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (const FHistoryVariant& Variant : HistoryVariants)
	{
		for (int32 LossPercent : { 1, 10, 50 })
		{
			FHistoryLinkSettings Settings;

			Settings.Codec = Variant.Codec;
			Settings.bLZ4Index = Variant.bLZ4Index;
			Settings.LossPercent = LossPercent;
			Settings.MaxAckDelay = 8;
			Settings.Seed = LossPercent;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);

			TestHistoryLink(*this, FString::Printf(TEXT("%s, %d%% loss"), Variant.Name, LossPercent), Result);
			TestTrue(FString::Printf(TEXT("%s, %d%% loss: History frames are sent (%d)"), Variant.Name, LossPercent, Result.HistoryFrames), Result.HistoryFrames > 0);
			TestEqual(FString::Printf(TEXT("%s, %d%% loss: packets which arrive in order never reference trimmed history"), Variant.Name, LossPercent), Result.Drops, 0);
		}

		FHistoryLinkSettings BurstSettings;

		BurstSettings.Codec = Variant.Codec;
		BurstSettings.bLZ4Index = Variant.bLZ4Index;
		BurstSettings.NumPackets = 3000;
		BurstSettings.BurstPeriod = 1000;
		BurstSettings.BurstLength = 300;
		BurstSettings.MaxAckDelay = 8;

		const FHistoryLinkResult BurstResult = RunHistoryLink(BurstSettings);

		TestHistoryLink(*this, FString::Printf(TEXT("%s, bursts of 300 lost packets"), Variant.Name), BurstResult);
		TestEqual(FString::Printf(TEXT("%s, bursts of 300 lost packets: packets which arrive in order never reference trimmed history"), Variant.Name), BurstResult.Drops, 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryReorderTest, "System.Engine.Net.PacketCompression.LZ4.History.ReorderDuplicatesAckLoss",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryReorderTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (const FHistoryVariant& Variant : HistoryVariants)
	{
		const FString CodecName = Variant.Name;

		{
			FHistoryLinkSettings Settings;

			Settings.Codec = Variant.Codec;
			Settings.bLZ4Index = Variant.bLZ4Index;
			Settings.MaxReorder = 32;
			Settings.MaxAckDelay = 200;
			Settings.Seed = 7;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);

			TestHistoryLink(*this, CodecName + TEXT(", reordering within 32 packets and acks up to 200 packets late"), Result);
			TestEqual(FString::Printf(TEXT("%s: reordering within 32 packets stays within the retained history, so no arrival is dropped"), *CodecName), Result.Drops, 0);
		}

		{
			FHistoryLinkSettings Settings;

			Settings.Codec = Variant.Codec;
			Settings.bLZ4Index = Variant.bLZ4Index;
			Settings.DuplicatePercent = 10;
			Settings.DoubleEncodePercent = 10;
			Settings.MaxReorder = 4;
			Settings.MaxAckDelay = 8;
			Settings.Seed = 11;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);

			TestHistoryLink(*this, CodecName + TEXT(", 10% duplicates and 10% of the packets encoded twice"), Result);
			TestEqual(CodecName + TEXT(": both encodes of a packet carry the same Store flag"), Result.StoreFlagMismatches, 0);
		}

		{
			FHistoryLinkSettings Settings;

			Settings.Codec = Variant.Codec;
			Settings.bLZ4Index = Variant.bLZ4Index;
			Settings.AckLossPercent = 50;
			Settings.MaxAckDelay = 16;
			Settings.Seed = 13;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);

			TestHistoryLink(*this, CodecName + TEXT(", half of the acks lost"), Result);
			TestTrue(CodecName + TEXT(", half of the acks lost: History frames are sent"), Result.HistoryFrames > 0);
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryWrapTest, "System.Engine.Net.PacketCompression.LZ4.History.SequenceWrap",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryWrapTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Codec;
		Settings.FirstPacketId = 16000;
		Settings.NumPackets = 40000;
		Settings.MaxPayloadBytes = 300;
		Settings.LossPercent = 2;
		Settings.MaxReorder = 2;
		Settings.MaxAckDelay = 8;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);

		TestHistoryLink(*this, FString::Printf(TEXT("%s, 40000 packets from id 16000"), *LexToString(Codec)), Result);
		TestTrue(FString::Printf(TEXT("%s: History frames are sent across the wraps (%d)"), *LexToString(Codec), Result.HistoryFrames), Result.HistoryFrames > Settings.NumPackets / 2);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryConnectionEntryPointsTest, "System.Engine.Net.PacketCompression.LZ4.History.ConnectionEntryPointsAcrossWrap",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryConnectionEntryPointsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Codec;
		Settings.bConnectionEntryPoints = true;
		Settings.FirstPacketId = SequenceNumberCount - 600;
		Settings.NumPackets = 3000;
		Settings.MaxPayloadBytes = 300;
		Settings.LossPercent = 5;
		Settings.MaxReorder = 2;
		Settings.MaxAckDelay = 8;
		Settings.DuplicatePercent = 2;
		Settings.DoubleEncodePercent = 2;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);
		const FString Context = FString::Printf(TEXT("%s, connection entry points, 3000 packets across the sequence wrap"), *LexToString(Codec));

		TestHistoryLink(*this, Context, Result);
		TestEqual(Context + TEXT(": the encoder numbers the last notified packet as the connection does"), Result.EncoderNotifiedId, Result.SenderNotifiedId);
		TestTrue(FString::Printf(TEXT("%s: most packets join the history after the wrap too (%u of %d)"), *Context, Result.EncoderAppends, Result.Sent),
					Result.EncoderAppends > static_cast<uint32>(Settings.NumPackets / 2));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryPendingTest, "System.Engine.Net.PacketCompression.LZ4.History.PendingLimitsAndLateSends",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryPendingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString CodecName = LexToString(Codec);

		{
			FScopedCVarString MaxPendingBytes(TEXT("net.PacketCompression.History.MaxPendingBytes"), TEXT("65536"));
			FScopedCVarString MaxPendingPackets(TEXT("net.PacketCompression.History.MaxPendingPackets"), TEXT("256"));
			FHistoryLinkSettings Settings;

			// Small payloads make the packet limit take effect before the byte limit.
			Settings.Codec = Codec;
			Settings.NumPackets = 800;
			Settings.MaxPayloadBytes = 200;
			Settings.AckBlackoutPackets = 400;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);
			int32 StoredPastLimit = 0;
			int32 HistoryAfterBlackout = 0;

			for (int32 SendIdx=300; SendIdx<Settings.AckBlackoutPackets; SendIdx++)
			{
				StoredPastLimit += Result.NoStoreBySend[SendIdx] ? 0 : 1;
			}

			for (int32 SendIdx=Settings.AckBlackoutPackets + 100; SendIdx<Settings.NumPackets; SendIdx++)
			{
				HistoryAfterBlackout += Result.HistoryBySend[SendIdx] ? 1 : 0;
			}

			TestTrue(CodecName + TEXT(": the pending limits are set"), MaxPendingBytes.IsApplied() && MaxPendingPackets.IsApplied());
			TestHistoryLink(*this, CodecName + TEXT(", no ack for 400 packets"), Result);
			TestTrue(FString::Printf(TEXT("%s: past the pending limit, packets are framed NoStore (%d, %d of sends 300 to 399 stored)"), *CodecName, Result.NoStoreFrames,
						StoredPastLimit), Result.NoStoreFrames > 0 && StoredPastLimit == 0);
			TestEqual(FString::Printf(TEXT("%s: 256 packets, and no more, wait for their notification"), *CodecName), Result.MaxPendingPackets, 256);
			TestTrue(FString::Printf(TEXT("%s: History frames resume once the acks arrive (%d)"), *CodecName, HistoryAfterBlackout), HistoryAfterBlackout > 0);
		}

		{
			LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
			const TArray<uint8> Packet100 = MakeHistoryTestPacket(100, 200, 1);
			const TArray<uint8> Packet101 = MakeHistoryTestPacket(101, 200, 2);
			const TArray<uint8> Packet102 = MakeHistoryTestPacket(102, 200, 3);
			const TArray<uint8> Packet103 = MakeHistoryTestPacket(103, 200, 4);

			TestTrue(CodecName + TEXT(": packet 100 is stored"), Encoder.PlanPacket(100, Packet100).bStore);
			TestTrue(CodecName + TEXT(": packet 102 is stored"), Encoder.PlanPacket(102, Packet102).bStore);

			const LZ4PacketCodec::FPacketHistoryFramePlan Late101 = Encoder.PlanPacket(102, Packet101);

			TestTrue(CodecName + TEXT(": packet 101 sent after packet 102 is NoStore, with no pending entry"), !Late101.bStore && !Late101.bPushedPending &&
						Encoder.GetPendingPacketCount() == 2);

			const LZ4PacketCodec::FPacketHistoryFramePlan Duplicate102 = Encoder.PlanPacket(102, Packet102);

			TestTrue(CodecName + TEXT(": a second send of packet 102 is stored, with no second pending entry"), Duplicate102.bStore && !Duplicate102.bPushedPending &&
						Encoder.GetPendingPacketCount() == 2);

			Encoder.OnPacketNotified(100, true);
			Encoder.OnPacketNotified(101, false);
			Encoder.OnPacketNotified(102, true);

			const LZ4PacketCodec::FPacketHistoryFramePlan LateNotified = Encoder.PlanPacket(103, Packet102);

			TestTrue(CodecName + TEXT(": packet 102 sent again after its notification is NoStore"), !LateNotified.bStore && Encoder.GetPendingPacketCount() == 0);
			TestTrue(CodecName + TEXT(": the two delivered stored packets joined the history"), Encoder.GetAppendCount() == 2);

			const LZ4PacketCodec::FPacketHistoryFramePlan Aborted103 = Encoder.PlanPacket(103, Packet103);

			Encoder.UndoPlan(Aborted103);

			TestTrue(CodecName + TEXT(": an undone plan leaves no pending entry, so the packet is stored when sent again"), Aborted103.bPushedPending &&
						Encoder.GetPendingPacketCount() == 0 && Encoder.PlanPacket(103, Packet103).bPushedPending);
		}

		{
			LZ4PacketCodec::FHistoryEncoderSettings OneSlotSettings = GetEncoderSettings(Codec);

			OneSlotSettings.MaxPendingPackets = 1;

			LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), OneSlotSettings);
			const TArray<uint8> Packet104 = MakeHistoryTestPacket(104, 200, 5);
			const TArray<uint8> Packet105 = MakeHistoryTestPacket(105, 200, 6);
			const bool bStore104 = Encoder.PlanPacket(104, Packet104).bStore;
			const bool bFirstStore105 = Encoder.PlanPacket(105, Packet105).bStore;

			Encoder.OnPacketNotified(104, true);

			const bool bSecondStore105 = Encoder.PlanPacket(105, Packet105).bStore;

			TestTrue(CodecName + TEXT(": a second send of a packet keeps the first send's NoStore decision once the pending queue has room again"),
						bStore104 && !bFirstStore105 && !bSecondStore105 && Encoder.GetPendingPacketCount() == 0);
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryRebuildTest, "System.Engine.Net.PacketCompression.LZ4.History.Rebuilds",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryRebuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	FScopedCVarString SmallestSenderBuffer(TEXT("net.PacketCompression.History.SenderBufferBytes"), TEXT("131072"));

	if (!TestTrue(TEXT("The smallest sender buffer is set"), SmallestSenderBuffer.IsApplied()))
	{
		return false;
	}

	for (const FHistoryVariant& Variant : HistoryVariants)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Variant.Codec;
		Settings.bLZ4Index = Variant.bLZ4Index;
		Settings.NumPackets = 4000;
		Settings.MinPayloadBytes = 400;
		Settings.MaxPayloadBytes = 1000;
		Settings.LossPercent = 5;
		Settings.MaxReorder = 4;
		Settings.MaxAckDelay = 16;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);
		const FString Context = FString::Printf(TEXT("%s, 4000 packets of 400 to 1000 bytes"), Variant.Name);

		TestHistoryLink(*this, Context, Result);
		TestTrue(FString::Printf(TEXT("%s: each end moves its history 5 times or more (%d and %d), checking every History frame (%d)"), *Context, Result.EncoderRebuilds,
					Result.DecoderCompactions, Result.DictionaryChecks), Result.EncoderRebuilds >= 5 && Result.DecoderCompactions >= 5 && Result.DictionaryChecks > 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryLZ4IndexTest, "System.Engine.Net.PacketCompression.LZ4.History.LZ4IndexCompressesNoWorse",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryLZ4IndexTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (int32 LossPercent : { 0, 10 })
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = LZ4PacketCodec::LZ4History();
		Settings.NumPackets = 4000;
		Settings.MinPayloadBytes = 200;
		Settings.MaxPayloadBytes = 1000;
		Settings.LossPercent = LossPercent;
		Settings.MaxReorder = 4;
		Settings.MaxAckDelay = 8;
		Settings.Seed = 21;

		const FString Context = FString::Printf(TEXT("LZ4Hist, %d%% loss"), LossPercent);
		const FHistoryLinkResult Indexed = RunHistoryLink(Settings);

		Settings.bLZ4Index = false;

		const FHistoryLinkResult Loaded = RunHistoryLink(Settings);
		FHistoryLinkResult LoadedFullWindow;

		{
			FScopedCVarString FullWindow(TEXT("net.PacketCompression.History.LZ4WindowBytes"), TEXT("65536"));

			LoadedFullWindow = RunHistoryLink(Settings);
		}

		TestHistoryLink(*this, Context + TEXT(" with LZ4Index"), Indexed);
		TestHistoryLink(*this, Context + TEXT(" without LZ4Index"), Loaded);
		TestHistoryLink(*this, Context + TEXT(" without LZ4Index, LZ4WindowBytes 65536"), LoadedFullWindow);
		TestTrue(FString::Printf(TEXT("%s: the sender moves its history (%d times)"), *Context, Indexed.EncoderRebuilds), Indexed.EncoderRebuilds > 0);
		TestTrue(FString::Printf(TEXT("%s: the index saves at least the bytes which loading the default window saves (%lld and %lld)"), *Context, Indexed.SavedBytes,
					Loaded.SavedBytes), Indexed.SavedBytes >= Loaded.SavedBytes);
		// Sampling every third byte can produce different matches when the window and buffer start at different offsets.
		TestTrue(FString::Printf(TEXT("%s: the index saves the bytes which loading 64 KB saves, within 0.1%% (%lld and %lld)"), *Context, Indexed.SavedBytes,
					LoadedFullWindow.SavedBytes), Indexed.SavedBytes * 1000 >= LoadedFullWindow.SavedBytes * 999);

		for (const TPair<const TCHAR*, const FHistoryLinkResult*>& Run : { TPair<const TCHAR*, const FHistoryLinkResult*>(TEXT("with LZ4Index"), &Indexed),
																			TPair<const TCHAR*, const FHistoryLinkResult*>(TEXT("without LZ4Index"), &Loaded),
																			TPair<const TCHAR*, const FHistoryLinkResult*>(TEXT("without LZ4Index, LZ4WindowBytes 65536"), &LoadedFullWindow) })
		{
			AddInfo(FString::Printf(TEXT("%s %s, provisional sender timings over %d packets: encode %.2f us, append %.2f us per packet, %lld bytes saved."), *Context, Run.Key,
									Settings.NumPackets, Run.Value->EncodeSeconds * 1e6 / Settings.NumPackets, Run.Value->SenderAppendSeconds * 1e6 / Settings.NumPackets,
									Run.Value->SavedBytes));
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryMalformedTest, "System.Engine.Net.PacketCompression.LZ4.History.MalformedInput",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryMalformedTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString CodecName = LexToString(Codec);
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(Codec, EPacketCompressionDirection::ServerToClient));
		TArray<uint8> HistoryFrame;
		int32 HistoryFrameId = INDEX_NONE;

		auto Decode = [](LZ4PacketCodec::FPacketHistoryDecoder& InDecoder, int32 LastPacketId, TConstArrayView<uint8> Framed, int32 ScratchBytes)
			{
				LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), ScratchBytes);
				TConstArrayView<uint8> Decoded;
				bool bCompressed = false;
				bool bHistory = false;

				return InDecoder.DecodePacket(LastPacketId, Framed, CodecState, Decoded, bCompressed, bHistory);
			};

		for (int32 PacketId=100; PacketId<140 && HistoryFrameId == INDEX_NONE; PacketId++)
		{
			const TArray<uint8> Packet = MakeHistoryTestPacket(PacketId, 400, PacketId);
			const LZ4PacketCodec::FPacketHistoryFramePlan Plan = Encoder.PlanPacket(PacketId, Packet);
			LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
			TArray<uint8> Framed;

			Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
			Framed.SetNum(FMath::DivideAndRoundUp(Encoder.EncodePacket(Plan, Packet, Packet.Num() * 8, MaxFramedBits, CodecState, Framed), 8));

			if (Framed.Num() == 0)
			{
				AddError(FString::Printf(TEXT("%s: packet %d frames"), *CodecName, PacketId));

				break;
			}

			if (LZ4PacketCodec::Private::GetFrameKind(Framed[0]) == LZ4PacketCodec::Private::EFrameKind::History)
			{
				HistoryFrame = Framed;
				HistoryFrameId = PacketId;
			}
			else
			{
				TArray<uint8> Decoded;

				TestTrue(FString::Printf(TEXT("%s: packet %d decodes intact"), *CodecName, PacketId),
							DecodeForTest(Decoder, PacketId - 1, Framed, Decoded) == PacketCompression::EPacketHistoryDecodeResult::Ok && Decoded == Packet);
				Decoder.OnPacketAcknowledged(PacketId, GetReaderBytes(Decoded));
				Encoder.OnPacketNotified(PacketId, true);
			}
		}

		if (!TestTrue(CodecName + TEXT(": a History frame is produced"), HistoryFrameId != INDEX_NONE))
		{
			continue;
		}

		const int32 LastPacketId = HistoryFrameId - 1;
		const uint32 AppendsBeforeMalformed = Decoder.GetAppendCount();
		TArray<TPair<FString, TArray<uint8>>> MalformedCases;

		auto DecodeIncoming = [](LZ4PacketCodec::FPacketHistoryDecoder& InDecoder, int32 InLastPacketId, TConstArrayView<uint8> Framed, int32 PacketBits)
			{
				TArray<uint8> Scratch;
				TConstArrayView<uint8> Decoded;
				int32 DecodedBits = 0;
				bool bCompressed = false;
				bool bHistory = false;

				Scratch.SetNumUninitialized(TestMaxPacketBytes);

				return InDecoder.DecodeIncomingPacket(InLastPacketId, Framed, PacketBits, Scratch, Decoded, DecodedBits, bCompressed, bHistory);
			};

		MalformedCases.Add({ TEXT("an empty packet"), TArray<uint8>() });

		for (uint8 FrameByte : { 0x03, 0x07, 0x08, 0x09, 0x0C, 0x80, 0x83, 0xFF })
		{
			TArray<uint8> Framed = HistoryFrame;

			Framed[0] = FrameByte;
			MalformedCases.Add({ FString::Printf(TEXT("frame byte 0x%02X"), FrameByte), Framed });
		}

		{
			TArray<uint8> Framed = HistoryFrame;

			Framed[2] |= 0x40;
			MalformedCases.Add({ TEXT("a History frame whose notified id has bit 14 set"), Framed });
		}

		MalformedCases.Add({ TEXT("a History frame truncated in its header"), TArray<uint8>(TConstArrayView<uint8>(HistoryFrame).Left(2)) });
		MalformedCases.Add({ TEXT("a History frame with no block"), TArray<uint8>(TConstArrayView<uint8>(HistoryFrame).Left(3)) });
		MalformedCases.Add({ TEXT("a History frame whose block is truncated"), TArray<uint8>(TConstArrayView<uint8>(HistoryFrame).LeftChop(5)) });
		MalformedCases.Add({ TEXT("a Block frame with no block"), TArray<uint8>({ 0x01 }) });

		for (const TPair<FString, TArray<uint8>>& MalformedCase : MalformedCases)
		{
			TestTrue(FString::Printf(TEXT("%s: %s is malformed, which the connection drops and counts"), *CodecName, *MalformedCase.Key),
						Decode(Decoder, LastPacketId, MalformedCase.Value, TestMaxPacketBytes) == PacketCompression::EPacketHistoryDecodeResult::Malformed);
		}

		TestTrue(CodecName + TEXT(": a History frame which decodes beyond the scratch buffer is malformed"),
					Decode(Decoder, LastPacketId, HistoryFrame, 64) == PacketCompression::EPacketHistoryDecodeResult::Malformed);

		{
			const uint8 ShortFrame[] = { static_cast<uint8>(LZ4PacketCodec::Private::EFrameKind::Raw) };
			const uint8 LiteralBlockFrame[] = { static_cast<uint8>(LZ4PacketCodec::Private::EFrameKind::Block), 0x50, 'A', 'B', 'C', 'D', 'E' };

			TestTrue(CodecName + TEXT(": a frame shorter than its frame byte is malformed"),
						DecodeIncoming(Decoder, LastPacketId, ShortFrame, 5) == PacketCompression::EPacketHistoryDecodeResult::Malformed);
			TestTrue(CodecName + TEXT(": a History frame which is not whole bytes is malformed"),
						DecodeIncoming(Decoder, LastPacketId, HistoryFrame, HistoryFrame.Num() * 8 - 1) == PacketCompression::EPacketHistoryDecodeResult::Malformed);
			TestTrue(CodecName + TEXT(": a Block frame which is not whole bytes is malformed"),
						DecodeIncoming(Decoder, LastPacketId, LiteralBlockFrame, UE_ARRAY_COUNT(LiteralBlockFrame) * 8 - 2) == PacketCompression::EPacketHistoryDecodeResult::Malformed);
		}

		TestEqual(CodecName + TEXT(": malformed frames add nothing to the history"), Decoder.GetAppendCount(), AppendsBeforeMalformed);

		{
			TArray<uint8> Framed = HistoryFrame;

			Framed[0] ^= 1 << LZ4PacketCodec::Private::FrameCheckShift;

			TestTrue(CodecName + TEXT(": a History frame with the wrong check shows that the histories differ: corrupt"),
						Decode(Decoder, LastPacketId, Framed, TestMaxPacketBytes) == PacketCompression::EPacketHistoryDecodeResult::Corrupt);
		}

		{
			LZ4PacketCodec::FPacketHistoryDecoder FreshDecoder(GetDecoderBytes(Codec, EPacketCompressionDirection::ServerToClient));
			const uint8 RawFramed[] = { static_cast<uint8>(LZ4PacketCodec::Private::EFrameKind::Raw), 0xAB };

			TestTrue(CodecName + TEXT(": a History frame whose notified packet has no entry, while none was dropped, is corrupt"),
						Decode(FreshDecoder, LastPacketId, HistoryFrame, TestMaxPacketBytes) == PacketCompression::EPacketHistoryDecodeResult::Corrupt);
			TestTrue(CodecName + TEXT(": a raw frame of any bit count from its frame byte on decodes"),
						DecodeIncoming(FreshDecoder, LastPacketId, RawFramed, 8 + 3) == PacketCompression::EPacketHistoryDecodeResult::Ok);
		}

		TestTrue(CodecName + TEXT(": the valid History frame decodes after the malformed ones"),
					Decode(Decoder, LastPacketId, HistoryFrame, TestMaxPacketBytes) == PacketCompression::EPacketHistoryDecodeResult::Ok);

		int32 NewestPacketId = HistoryFrameId;
		int32 NumNotIntact = 0;

		Decoder.OnPacketAcknowledged(HistoryFrameId, GetReaderBytes(MakeHistoryTestPacket(HistoryFrameId, 400, HistoryFrameId)));
		Encoder.OnPacketNotified(HistoryFrameId, true);

		for (int32 PacketId=HistoryFrameId + 1; PacketId<HistoryFrameId + 1500; PacketId++)
		{
			const TArray<uint8> Packet = MakeHistoryTestPacket(PacketId, 600, PacketId);
			const LZ4PacketCodec::FPacketHistoryFramePlan Plan = Encoder.PlanPacket(PacketId, Packet);
			LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
			TArray<uint8> Framed;

			Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
			Framed.SetNum(FMath::DivideAndRoundUp(Encoder.EncodePacket(Plan, Packet, Packet.Num() * 8, MaxFramedBits, CodecState, Framed), 8));

			TArray<uint8> Decoded;

			if (DecodeForTest(Decoder, NewestPacketId, Framed, Decoded) == PacketCompression::EPacketHistoryDecodeResult::Ok && Decoded == Packet)
			{
				Decoder.OnPacketAcknowledged(PacketId, GetReaderBytes(Decoded));
				NewestPacketId = PacketId;
			}
			else
			{
				NumNotIntact++;
			}

			Encoder.OnPacketNotified(PacketId, NewestPacketId == PacketId);
		}

		{
			uint32 DecoderAppends = 0;
			const TConstArrayView<uint8> EncoderHistory = Encoder.GetHistory();
			const TConstArrayView<uint8> DecoderHistory = Decoder.GetHistoryUpToForTests(Encoder.GetNotifiedId(), DecoderAppends);

			TestTrue(FString::Printf(TEXT("%s: after the malformed frames, every later packet decodes intact (%d not), and both histories match"), *CodecName, NumNotIntact),
						NumNotIntact == 0 && Encoder.GetAppendCount() == DecoderAppends &&
						EndsMatch(EncoderHistory, DecoderHistory, FMath::Min(EncoderHistory.Num(), LZ4PacketCodec::Private::MaxWindowBytes)));
		}

		TestTrue(FString::Printf(TEXT("%s: the receiver dropped its oldest history (%d compactions)"), *CodecName, Decoder.GetCompactionCount()), Decoder.GetCompactionCount() > 0);
		TestTrue(CodecName + TEXT(": a History frame whose history the receiver dropped is dropped as a lost packet"),
					Decode(Decoder, NewestPacketId, HistoryFrame, TestMaxPacketBytes) == PacketCompression::EPacketHistoryDecodeResult::Drop);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryBudgetTest, "System.Engine.Net.PacketCompression.LZ4.History.NearBudgetGoesRaw",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryBudgetTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString CodecName = LexToString(Codec);
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(Codec, EPacketCompressionDirection::ServerToClient));
		const TArray<uint8> FirstPacket = MakeHistoryTestPacket(100, 400, 100);
		TArray<uint8> RandomPacket = MakeHistoryTestPacket(101, TestMaxPacketBytes - 6, 101);
		const TArray<uint8> RandomPayload = MakeRandomPacket(RandomPacket.Num() - 5, 101);

		FMemory::Memcpy(RandomPacket.GetData() + 4, RandomPayload.GetData(), RandomPayload.Num());

		auto EncodeAtBudget = [&Encoder, Codec](int32 PacketId, const TArray<uint8>& Packet, LZ4PacketCodec::FPacketHistoryFramePlan& OutPlan, TArray<uint8>& OutFramed)
			{
				LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
				const int32 PacketBits = Packet.Num() * 8;

				OutPlan = Encoder.PlanPacket(PacketId, Packet);
				OutFramed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));

				const int32 FramedBits = Encoder.EncodePacket(OutPlan, Packet, PacketBits, PacketBits + PacketCompression::GetReservedBits(Codec), CodecState,
																OutFramed);

				OutFramed.SetNum(FMath::DivideAndRoundUp(FramedBits, 8));

				return FramedBits;
			};

		LZ4PacketCodec::FPacketHistoryFramePlan Plan;
		TArray<uint8> Framed;

		EncodeAtBudget(100, FirstPacket, Plan, Framed);
		Decoder.OnPacketAcknowledged(100, GetReaderBytes(FirstPacket));
		Encoder.OnPacketNotified(100, true);

		const int32 RandomFramedBits = EncodeAtBudget(101, RandomPacket, Plan, Framed);
		LZ4PacketCodec::FScopedCodecState DecodeState(*LZ4PacketCodec::GetCodecResources(), TestMaxPacketBytes);
		TConstArrayView<uint8> Decoded;
		bool bCompressed = true;
		bool bHistory = true;

		TestTrue(CodecName + TEXT(": the packet at the budget would be compressed against the history"), Plan.bAgainstHistory);
		TestTrue(FString::Printf(TEXT("%s: a packet at the budget whose History frame would exceed the raw frame is framed raw, within the budget (%d bits for %d)"), *CodecName,
					RandomFramedBits, RandomPacket.Num() * 8), RandomFramedBits == RandomPacket.Num() * 8 + 8 && Framed.Num() > 0 &&
					LZ4PacketCodec::Private::GetFrameKind(Framed[0]) == LZ4PacketCodec::Private::EFrameKind::Raw);
		TestTrue(CodecName + TEXT(": the raw frame decodes intact"),
					Decoder.DecodePacket(100, Framed, DecodeState, Decoded, bCompressed, bHistory) == PacketCompression::EPacketHistoryDecodeResult::Ok && !bCompressed &&
					TArray<uint8>(Decoded) == RandomPacket);

		const TArray<uint8> CompressiblePacket = MakeHistoryTestPacket(102, TestMaxPacketBytes - 6, 100);
		const int32 CompressibleFramedBits = EncodeAtBudget(102, CompressiblePacket, Plan, Framed);

		TestTrue(FString::Printf(TEXT("%s: a packet at the budget which the history compresses is a History frame, smaller than the raw frame (%d bits for %d)"), *CodecName,
					CompressibleFramedBits, CompressiblePacket.Num() * 8), CompressibleFramedBits > 0 && CompressibleFramedBits < CompressiblePacket.Num() * 8 + 8 &&
					LZ4PacketCodec::Private::GetFrameKind(Framed[0]) == LZ4PacketCodec::Private::EFrameKind::History);
	}

	return true;
}


namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	/** Builds a History frame with a literal-only block to isolate header and window checks from dictionary contents. */
	static TArray<uint8> MakeLiteralHistoryFrame(int32 PacketId, uint32 Ordinal)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		return
		{
			static_cast<uint8>(static_cast<uint8>(EFrameKind::History) | (((Ordinal + 1) & FrameCheckMask) << FrameCheckShift)),
			static_cast<uint8>(PacketId & 0xFF),
			static_cast<uint8>((PacketId >> 8) & 0x3F),
			0x50, 'A', 'B', 'C', 'D', 'E'
		};
	}

	static TArray<uint8> EncodeForTest(LZ4PacketCodec::FPacketHistoryEncoder& Encoder, int32 PacketId, const TArray<uint8>& Packet)
	{
		const LZ4PacketCodec::FPacketHistoryFramePlan Plan = Encoder.PlanPacket(PacketId, Packet);
		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), 0);
		TArray<uint8> Framed;

		Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
		Framed.SetNum(FMath::DivideAndRoundUp(Encoder.EncodePacket(Plan, Packet, Packet.Num() * 8, MaxFramedBits, CodecState, Framed), 8));

		return Framed;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryPendingResendTest, "System.Engine.Net.PacketCompression.LZ4.History.ResendOfPendingPacketIsStored",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryPendingResendTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString CodecName = LexToString(Codec);
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(Codec, EPacketCompressionDirection::ServerToClient));
		const TArray<uint8> Packet100 = MakeHistoryTestPacket(100, 200, 1);
		const TArray<uint8> Packet101 = MakeHistoryTestPacket(101, 200, 2);
		const TArray<uint8> FirstFrame100 = EncodeForTest(Encoder, 100, Packet100);
		const TArray<uint8> Frame101 = EncodeForTest(Encoder, 101, Packet101);
		const TArray<uint8> SecondFrame100 = EncodeForTest(Encoder, 101, Packet100);
		const uint8 NoStoreFlag = LZ4PacketCodec::Private::FrameNoStoreFlag;

		TestTrue(CodecName + TEXT(": the first sends of packets 100 and 101 are Store"), FirstFrame100.Num() > 0 && Frame101.Num() > 0 &&
					(FirstFrame100[0] & NoStoreFlag) == 0 && (Frame101[0] & NoStoreFlag) == 0);
		TestTrue(CodecName + TEXT(": packet 100 sent again after packet 101, while it waits for its notification, is Store, with no second pending entry"),
					SecondFrame100.Num() > 0 && (SecondFrame100[0] & NoStoreFlag) == 0 && Encoder.GetPendingPacketCount() == 2);

		TArray<uint8> Decoded100;
		TArray<uint8> Decoded101;
		const bool bDecoded100 = DecodeForTest(Decoder, 99, SecondFrame100, Decoded100) == PacketCompression::EPacketHistoryDecodeResult::Ok && Decoded100 == Packet100;

		Decoder.OnPacketAcknowledged(100, GetReaderBytes(Packet100));

		const bool bDecoded101 = DecodeForTest(Decoder, 100, Frame101, Decoded101) == PacketCompression::EPacketHistoryDecodeResult::Ok && Decoded101 == Packet101;

		Decoder.OnPacketAcknowledged(101, GetReaderBytes(Packet101));
		Encoder.OnPacketNotified(100, true);
		Encoder.OnPacketNotified(101, true);

		uint32 DecoderAppends = 0;
		const TConstArrayView<uint8> EncoderHistory = Encoder.GetHistory();
		const TConstArrayView<uint8> DecoderHistory = Decoder.GetHistoryUpToForTests(101, DecoderAppends);

		TestTrue(CodecName + TEXT(": the receiver decodes the second send of packet 100, and packet 101"), bDecoded100 && bDecoded101);
		TestTrue(FString::Printf(TEXT("%s: with the second send of packet 100 delivered, both histories hold the same two packets (%u and %u)"), *CodecName,
					Encoder.GetAppendCount(), DecoderAppends), Encoder.GetAppendCount() == 2 && DecoderAppends == 2 && EncoderHistory.Num() == DecoderHistory.Num() &&
					EndsMatch(EncoderHistory, DecoderHistory, EncoderHistory.Num()));

		LZ4PacketCodec::FHistoryEncoderSettings OneSlotSettings = GetEncoderSettings(Codec);

		OneSlotSettings.MaxPendingPackets = 1;

		LZ4PacketCodec::FPacketHistoryEncoder NoStoreEncoder(LZ4PacketCodec::GetCodecResources(), OneSlotSettings);
		const TArray<uint8> Packet199 = MakeHistoryTestPacket(199, 200, 5);
		const TArray<uint8> Packet200 = MakeHistoryTestPacket(200, 200, 3);
		const TArray<uint8> Packet201 = MakeHistoryTestPacket(201, 200, 4);
		const TArray<uint8> Frame199 = EncodeForTest(NoStoreEncoder, 199, Packet199);
		const TArray<uint8> FirstFrame200 = EncodeForTest(NoStoreEncoder, 200, Packet200);
		const TArray<uint8> Frame201 = EncodeForTest(NoStoreEncoder, 201, Packet201);

		NoStoreEncoder.OnPacketNotified(199, true);

		const TArray<uint8> SecondFrame200 = EncodeForTest(NoStoreEncoder, 201, Packet200);

		TestTrue(CodecName + TEXT(": with packet 199 in the only pending slot, the first sends of packets 200 and 201 are NoStore"), Frame199.Num() > 0 &&
					(Frame199[0] & NoStoreFlag) == 0 && FirstFrame200.Num() > 0 && Frame201.Num() > 0 && (FirstFrame200[0] & NoStoreFlag) != 0 &&
					(Frame201[0] & NoStoreFlag) != 0);
		TestTrue(CodecName + TEXT(": packet 200 sent again after packet 201, once the pending slot is free, stays NoStore, and nothing is pending"),
					SecondFrame200.Num() > 0 && (SecondFrame200[0] & NoStoreFlag) != 0 && NoStoreEncoder.GetPendingPacketCount() == 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryRetentionTest, "System.Engine.Net.PacketCompression.LZ4.History.DecoderRetention",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryRetentionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	{
		constexpr int32 NumPackets = 2000;
		constexpr int32 PacketBytes = 1000;
		constexpr int64 CompactionMarginBytes = 32 * 1024;
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ServerToClient));
		int32 NumDecoded = 0;

		for (int32 PacketId=100; PacketId<100 + NumPackets; PacketId++)
		{
			TArray<uint8> Framed = { static_cast<uint8>(LZ4PacketCodec::Private::EFrameKind::Raw) };

			Framed.Append(MakeHistoryTestPacket(PacketId, PacketBytes - 5, PacketId));

			if (DecodeForTest(Decoder, PacketId - 1, Framed) == PacketCompression::EPacketHistoryDecodeResult::Ok)
			{
				NumDecoded++;
				Decoder.OnPacketAcknowledged(PacketId, GetReaderBytes(TConstArrayView<uint8>(Framed).RightChop(1)));
			}
		}

		const int64 MaxCompactions = (static_cast<int64>(NumPackets) * PacketBytes / CompactionMarginBytes) + 1;

		TestEqual(TEXT("Every Raw Store frame decodes"), NumDecoded, NumPackets);
		TestTrue(FString::Printf(TEXT("A long run of Raw Store frames compacts the history at most once per %lld bytes appended (%d compactions, at most %lld)"),
					CompactionMarginBytes, Decoder.GetCompactionCount(), MaxCompactions), Decoder.GetCompactionCount() > 0 && Decoder.GetCompactionCount() <= MaxCompactions);
	}

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		const FString CodecName = LexToString(Codec);
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(Codec, EPacketCompressionDirection::ServerToClient));
		TArray<uint8> LateFrame;
		TArray<uint8> LatePacket;
		int32 NewestPacketId = 99;
		int32 NumNotOk = 0;
		bool bLatePacketNotified = false;

		for (int32 PacketId=100; PacketId<100 + 640; PacketId++)
		{
			const TArray<uint8> Packet = MakeHistoryTestPacket(PacketId, 480, PacketId);
			const TArray<uint8> Framed = EncodeForTest(Encoder, PacketId, Packet);

			if (PacketId == 100 + 400)
			{
				LateFrame = Framed;
				LatePacket = Packet;

				continue;
			}

			TArray<uint8> Decoded;

			if (DecodeForTest(Decoder, NewestPacketId, Framed, Decoded) != PacketCompression::EPacketHistoryDecodeResult::Ok || Decoded != Packet)
			{
				NumNotOk++;

				continue;
			}

			Decoder.OnPacketAcknowledged(PacketId, GetReaderBytes(Decoded));

			if (PacketId > 100 + 400 && !bLatePacketNotified)
			{
				Encoder.OnPacketNotified(100 + 400, false);
				bLatePacketNotified = true;
			}

			Encoder.OnPacketNotified(PacketId, true);
			NewestPacketId = PacketId;
		}

		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), TestMaxPacketBytes);
		TConstArrayView<uint8> Decoded;
		bool bCompressed = false;
		bool bHistory = false;

		TestEqual(CodecName + TEXT(": every packet on time decodes"), NumNotOk, 0);
		TestTrue(FString::Printf(TEXT("%s: the receiver compacted its history after the late packet was sent (%d compactions)"), *CodecName, Decoder.GetCompactionCount()),
					Decoder.GetCompactionCount() > 0);
		TestTrue(CodecName + TEXT(": a packet 240 packets late, whose history is still within retention, decodes against it"),
					LateFrame.Num() > 0 && LZ4PacketCodec::Private::GetFrameKind(LateFrame[0]) == LZ4PacketCodec::Private::EFrameKind::History &&
					Decoder.DecodePacket(NewestPacketId, LateFrame, CodecState, Decoded, bCompressed, bHistory) == PacketCompression::EPacketHistoryDecodeResult::Ok &&
					TArray<uint8>(Decoded) == LatePacket);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryDecoderEdgesTest, "System.Engine.Net.PacketCompression.LZ4.History.DecoderEdges",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryDecoderEdgesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	{
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ServerToClient));
		const TArray<uint8> FirstPacket = MakeHistoryTestPacket(100, 200, 1);
		const TArray<uint8> ReusedSequencePacket = MakeHistoryTestPacket(100 + SequenceNumberCount, 200, 2);
		TArray<uint8> NoStoreFrame = { static_cast<uint8>(LZ4PacketCodec::Private::FrameNoStoreFlag) };
		TArray<uint8> StoreFrame = { static_cast<uint8>(LZ4PacketCodec::Private::EFrameKind::Raw) };

		NoStoreFrame.Append(FirstPacket);
		StoreFrame.Append(ReusedSequencePacket);

		const bool bNoStoreDecoded = DecodeForTest(Decoder, 99, NoStoreFrame) == PacketCompression::EPacketHistoryDecodeResult::Ok;

		Decoder.OnPacketAcknowledged(100, GetReaderBytes(FirstPacket));

		const uint32 AppendsAfterNoStore = Decoder.GetAppendCount();
		const bool bStoreDecoded = DecodeForTest(Decoder, 99 + SequenceNumberCount, StoreFrame) == PacketCompression::EPacketHistoryDecodeResult::Ok;

		Decoder.OnPacketAcknowledged(100 + SequenceNumberCount, GetReaderBytes(ReusedSequencePacket));

		TestTrue(FString::Printf(TEXT("A NoStore packet stays out of the history, and a Store packet which reuses its sequence number joins it (%u, then %u appends)"),
					AppendsAfterNoStore, Decoder.GetAppendCount()), bNoStoreDecoded && bStoreDecoded && AppendsAfterNoStore == 0 && Decoder.GetAppendCount() == 1);

		Decoder.OnPacketAcknowledged(100 + SequenceNumberCount + 1, TArray<uint8>());

		TArray<uint8> OversizedPacket;

		OversizedPacket.SetNumZeroed(MAX_PACKET_SIZE + 1);
		Decoder.OnPacketAcknowledged(100 + SequenceNumberCount + 2, OversizedPacket);

		TestTrue(TEXT("An empty packet and a packet larger than any connection sends stay out of the history"), Decoder.GetAppendCount() == 1);
	}

	{
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ServerToClient));
		TArray<uint8> PacketBytes;

		PacketBytes.Init(0x5A, 1000);

		for (int32 PacketId=1; PacketId<=300; PacketId++)
		{
			Decoder.OnPacketAcknowledged(PacketId, PacketBytes);
		}

		TestTrue(FString::Printf(TEXT("300 packets of 1000 bytes compact the history (%d compactions)"), Decoder.GetCompactionCount()), Decoder.GetCompactionCount() > 0);
		TestTrue(TEXT("A History frame whose entry is kept but whose window was partly dropped is dropped as a lost packet"),
					DecodeForTest(Decoder, 300, MakeLiteralHistoryFrame(100, 99)) == PacketCompression::EPacketHistoryDecodeResult::Drop);
		TestTrue(TEXT("A History frame whose entry was dropped is dropped as a lost packet"), DecodeForTest(Decoder, 300, MakeLiteralHistoryFrame(20, 19)) == PacketCompression::EPacketHistoryDecodeResult::Drop);
		TestTrue(TEXT("A History frame whose window is fully held decodes"), DecodeForTest(Decoder, 300, MakeLiteralHistoryFrame(280, 279)) == PacketCompression::EPacketHistoryDecodeResult::Ok);
	}

	{
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ServerToClient));
		TArray<uint8> PacketBytes;

		PacketBytes.Init(0x33, 8);

		for (int32 PacketId=1; PacketId<=5000; PacketId++)
		{
			Decoder.OnPacketAcknowledged(PacketId, PacketBytes);
		}

		TestEqual(TEXT("5000 small packets fit without a compaction"), Decoder.GetCompactionCount(), 0);
		TestTrue(TEXT("Past 4096 entries, a History frame whose entry was dropped is dropped as a lost packet"), DecodeForTest(Decoder, 5000, MakeLiteralHistoryFrame(100, 99)) == PacketCompression::EPacketHistoryDecodeResult::Drop);
		TestTrue(TEXT("Past 4096 entries, a History frame whose entry is kept decodes"), DecodeForTest(Decoder, 5000, MakeLiteralHistoryFrame(4000, 3999)) == PacketCompression::EPacketHistoryDecodeResult::Ok);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionLLMTaggedTest, "System.Engine.Net.PacketCompression.LZ4.Memory.LLMTagged",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionLLMTaggedTest::RunTest(const FString& Parameters)
{
#if ENABLE_LOW_LEVEL_MEM_TRACKER
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	if (!FLowLevelMemTracker::IsEnabled())
	{
		AddInfo(TEXT("Skipped: LLM is not enabled. Run with -llm to check the PacketCompressionLZ4 tag."));

		return true;
	}

	if (LZ4PacketCodec::GetResourcesForTests().NumUsers != 0)
	{
		AddInfo(TEXT("Skipped: connections still use packet compression, so its memory cannot return to the start value."));

		return true;
	}

	auto GetTaggedBytes = []()
		{
			FLowLevelMemTracker::Get().Tick();

			return FLowLevelMemTracker::Get().GetTagAmountForTracker(ELLMTracker::Default, LLM_TAG_NAME(PacketCompressionLZ4), ELLMTagSet::None);
		};

	const TArray<uint8> Dictionary = MakeRandomPacket(64 * 1024, 5);
	const FScopedProfile DictionaryProfile(TEXT("(Name=LZ4.TestLLMDict, Codec=LZ4Dict)"), Dictionary, Dictionary);
	const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(DictionaryProfile.GetCodec());

	if (!TestTrue(TEXT("The dictionary profile is registered"), Profile.IsValid()))
	{
		return false;
	}

	const int64 StartBytes = GetTaggedBytes();
	int64 ExpectedBytes = 0;
	int64 HeldBytes = 0;

	LZ4PacketCodec::AddPacketCompressionUser();

	{
		constexpr int32 ScratchBytes = 4096;
		const LZ4PacketCodec::FBlockCodecSettings ServerToClient = LZ4PacketCodec::MakeBlockCodecSettings(*Profile, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Decoder);
		const LZ4PacketCodec::FBlockCodecSettings ClientToServer = LZ4PacketCodec::MakeBlockCodecSettings(*Profile, EPacketCompressionDirection::ClientToServer, LZ4PacketCodec::ECodecEnd::Decoder);
		const LZ4PacketCodec::FBlockCodecSettings ServerToClientEncoder = LZ4PacketCodec::MakeBlockCodecSettings(*Profile, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Encoder);
		LZ4PacketCodec::FScopedCodecState CodecState(*LZ4PacketCodec::GetCodecResources(), ScratchBytes);
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(LZ4PacketCodec::LZ4HCHistory()));
		LZ4PacketCodec::FPacketHistoryEncoder FastEncoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(LZ4PacketCodec::LZ4History(), true));
		LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ServerToClient));
		const TArray<uint8> Packet = MakeHistoryTestPacket(100, 400, 100);

		for (LZ4PacketCodec::FPacketHistoryEncoder* EachEncoder : { &Encoder, &FastEncoder })
		{
			EachEncoder->PlanPacket(100, Packet);
			EachEncoder->OnPacketNotified(100, true);
		}

		Decoder.OnPacketAcknowledged(100, GetReaderBytes(Packet));

		TestTrue(TEXT("Both dictionaries are loaded, and the encoder index of the direction with an encoder"), ServerToClient.Dictionary.IsValid() && ClientToServer.Dictionary.IsValid() &&
					ServerToClientEncoder.EncoderIndex.IsValid() && !ServerToClient.EncoderIndex.IsValid() && !ClientToServer.EncoderIndex.IsValid());

		ExpectedBytes = (Encoder.GetMaxAllocatedBytes() - sizeof(Encoder)) + (FastEncoder.GetMaxAllocatedBytes() - sizeof(FastEncoder)) +
						(Decoder.GetMaxAllocatedBytes() - sizeof(Decoder)) + (2 * Dictionary.Num()) + sizeof(LZ4_stream_t) + ScratchBytes;
		HeldBytes = GetTaggedBytes() - StartBytes;
	}

	LZ4PacketCodec::RemovePacketCompressionUser();

	const int64 EndBytes = GetTaggedBytes();

	AddInfo(FString::Printf(TEXT("PacketCompressionLZ4 LLM tag: %lld bytes at the start, %lld more with the resources held (%lld reported allocated), %lld after release."), StartBytes,
							HeldBytes, ExpectedBytes, EndBytes));
	TestTrue(FString::Printf(TEXT("The PacketCompressionLZ4 tag holds at least the bytes the code reports allocating (%lld of %lld)"), HeldBytes, ExpectedBytes), HeldBytes >= ExpectedBytes);
	TestEqual(TEXT("Once released, the PacketCompressionLZ4 tag returns to its start value"), EndBytes, StartBytes);
#else
	AddInfo(TEXT("Skipped: LLM is compiled out of this build."));
#endif

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryMemoryTest, "System.Engine.Net.PacketCompression.LZ4.History.Memory",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryMemoryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (const TCHAR* BufferBytes : { TEXT("262144"), TEXT("131072") })
	{
		FScopedCVarString SenderBuffer(TEXT("net.PacketCompression.History.SenderBufferBytes"), BufferBytes);

		for (const FHistoryVariant& Variant : HistoryVariants)
		{
			FScopedCVarString LZ4Index(TEXT("net.PacketCompression.History.LZ4Index"), Variant.bLZ4Index ? TEXT("1") : TEXT("0"));
			const LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Variant.Codec));

			AddInfo(FString::Printf(TEXT("%s sender with SenderBufferBytes %s: at most %lld bytes"), Variant.Name, BufferBytes, Encoder.GetMaxAllocatedBytes()));
			TestTrue(FString::Printf(TEXT("%s sender with SenderBufferBytes %s: under 640 KB"), Variant.Name, BufferBytes),
						SenderBuffer.IsApplied() && LZ4Index.IsApplied() && Encoder.GetMaxAllocatedBytes() < 640 * 1024);
		}
	}

	for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
	{
		const LZ4PacketCodec::FPacketHistoryDecoder Decoder(GetDecoderBytes(LZ4PacketCodec::LZ4HCHistory(), Direction));
		const TCHAR* DirectionName = LexToString(Direction);

		AddInfo(FString::Printf(TEXT("%s receiver: at most %lld bytes"), DirectionName, Decoder.GetMaxAllocatedBytes()));
		TestTrue(FString::Printf(TEXT("%s receiver: under 384 KB"), DirectionName), Decoder.GetMaxAllocatedBytes() < 384 * 1024);
	}

	return true;
}


namespace UE::Net::LZ4PacketCodec::Private::Tests
{
	static const FPacketCompressionCodecId LZ4Codecs[] =
	{
		LZ4PacketCodec::LZ4(), TestDictionaryCodec, TestHCDictionaryCodec, LZ4PacketCodec::LZ4HCHistory(), LZ4PacketCodec::LZ4History()
	};

	/** Packet counts from a round trip through the registered encoder and decoder. */
	struct FFrameworkLinkResult
	{
		int32 NumSent = 0;
		int32 NumIntact = 0;
		int32 NumCompressed = 0;
		int32 NumHistory = 0;
	};

	static FFrameworkLinkResult RunFrameworkLink(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, int32 NumPackets)
	{
		FFrameworkLinkResult Result;
		TUniquePtr<PacketCompression::IPacketEncoder> Encoder = PacketCompression::MakePacketEncoder(Codec, Direction, false);
		TUniquePtr<PacketCompression::IPacketDecoder> Decoder = PacketCompression::MakePacketDecoder(Codec, Direction, false);

		if (!Encoder.IsValid() || !Decoder.IsValid())
		{
			return Result;
		}

		TArray<uint8> Framed;
		TArray<uint8> Scratch;

		Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
		Scratch.SetNumZeroed(TestMaxPacketBytes);

		for (int32 PacketId=100; PacketId<100 + NumPackets; PacketId++)
		{
			const TArray<uint8> Packet = MakeHistoryTestPacket(PacketId, 400, PacketId);
			bool bCompressed = false;
			bool bHistory = false;
			bool bNoStore = false;
			const int32 FramedBits = Encoder->EncodeOutgoingPacket(Packet, Packet.Num() * 8, MaxFramedBits, true, Framed, bCompressed, bHistory, bNoStore);
			TConstArrayView<uint8> Decoded;
			bool bDecodedCompressed = false;
			bool bDecodedHistory = false;

			Result.NumSent++;

			if (FramedBits <= 0)
			{
				continue;
			}

			const TConstArrayView<uint8> FramedView = TConstArrayView<uint8>(Framed).Left(FMath::DivideAndRoundUp(FramedBits, 8));
			int32 DecodedBits = 0;

			if (Decoder->DecodeIncomingPacket(PacketId - 1, FramedView, FramedBits, Scratch, Decoded, DecodedBits, bDecodedCompressed, bDecodedHistory) != PacketCompression::EPacketHistoryDecodeResult::Ok ||
				TArray<uint8>(Decoded) != Packet || bDecodedCompressed != bCompressed || bDecodedHistory != bHistory)
			{
				continue;
			}

			Result.NumIntact++;
			Result.NumCompressed += bCompressed ? 1 : 0;
			Result.NumHistory += bHistory ? 1 : 0;

			Decoder->NotifyIncomingPacketAccepted(PacketId, GetReaderBytes(Decoded));
			Encoder->NotifyPacketDelivery(PacketId, true);
		}

		return Result;
	}

	static bool EncodeAndDecode(PacketCompression::IPacketEncoder& Encoder, PacketCompression::IPacketDecoder& Decoder, TConstArrayView<uint8> Packet, bool& bOutCompressed)
	{
		TArray<uint8> Framed;
		TArray<uint8> Scratch;
		bool bHistory = false;
		bool bNoStore = false;

		Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));
		Scratch.SetNumZeroed(TestMaxPacketBytes);
		bOutCompressed = false;

		const int32 FramedBits = Encoder.EncodeOutgoingPacket(Packet, Packet.Num() * 8, MaxFramedBits, true, Framed, bOutCompressed, bHistory, bNoStore);
		TConstArrayView<uint8> Decoded;
		int32 DecodedBits = 0;
		bool bDecodedCompressed = false;
		bool bDecodedHistory = false;

		return FramedBits > 0 && Decoder.DecodeIncomingPacket(INDEX_NONE, TConstArrayView<uint8>(Framed).Left(FMath::DivideAndRoundUp(FramedBits, 8)), FramedBits, Scratch, Decoded,
																DecodedBits, bDecodedCompressed, bDecodedHistory) == PacketCompression::EPacketHistoryDecodeResult::Ok &&
				TArray<uint8>(Decoded) == TArray<uint8>(Packet);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionRegistrationTest, "System.Engine.Net.PacketCompression.LZ4.Registration",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionRegistrationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);

	TestTrue(TEXT("The dictionary profiles are registered"), ScopedProfiles.IsRegistered());

	for (FPacketCompressionCodecId Codec : LZ4Codecs)
	{
		const FString CodecNameString = LexToString(Codec);
		const TCHAR* CodecName = *CodecNameString;
		const TOptional<PacketCompression::FPacketCodecRegistration> Registration = PacketCompression::FindPacketCodec(Codec);
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(Codec);

		if (!TestTrue(FString::Printf(TEXT("%s is registered, with its profile"), CodecName), Registration.IsSet() && Profile.IsValid()))
		{
			continue;
		}

		const bool bHistoryCodec = LZ4PacketCodec::IsHistoryKind(Profile->Kind);

		TestTrue(FString::Printf(TEXT("%s frames packets, reserves one byte, and needs packet notices only if it is a history codec"), CodecName),
					Registration->bFramesPackets && Registration->ReservedBits == 8 && Registration->bNeedsPacketNotices == bHistoryCodec &&
					PacketCompression::IsFramingCodec(Codec) && PacketCompression::GetReservedBits(Codec) == 8 && PacketCompression::IsHistoryCodec(Codec) == bHistoryCodec);
		TestTrue(FString::Printf(TEXT("%s needs the connection's own packets, and so the packet compression component first, only if it is a history codec"), CodecName),
					Registration->bNeedsConnectionPackets == bHistoryCodec && PacketCompression::NeedsConnectionPackets(Codec) == bHistoryCodec);
		TestTrue(FString::Printf(TEXT("%s counts its connections and frees its resources"), CodecName), Registration->AddResourceUser != nullptr &&
					Registration->RemoveResourceUser != nullptr && Registration->ReleaseResourcesIfUnused != nullptr);
		TestTrue(FString::Printf(TEXT("%s is usable in both directions"), CodecName), IsPacketCompressionModeUsable(MakeMode(Codec, Codec)));

		for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
		{
			const FString Context = FString::Printf(TEXT("%s, %s"), CodecName, LexToString(Direction));
			const FFrameworkLinkResult Result = RunFrameworkLink(Codec, Direction, 200);

			TestEqual(Context + TEXT(": every packet through the framework's encoder and decoder arrives intact"), Result.NumIntact, Result.NumSent);
			TestTrue(FString::Printf(TEXT("%s: packets are compressed (%d of %d)"), *Context, Result.NumCompressed, Result.NumSent), Result.NumCompressed > Result.NumSent / 2);
			TestTrue(FString::Printf(TEXT("%s: a history codec compresses against the history once packets are delivered (%d History frames)"), *Context, Result.NumHistory),
						bHistoryCodec ? Result.NumHistory > Result.NumSent / 2 : Result.NumHistory == 0);
		}
	}

	for (const TCHAR* KindName : { TEXT("LZ4Dict"), TEXT("LZ4HCDict") })
	{
		TestFalse(FString::Printf(TEXT("The dictionary kind %s is not registered as a codec of its own"), KindName),
					PacketCompression::FindPacketCodecByName(KindName).IsSet() || LZ4PacketCodec::FindCodecProfile(FPacketCompressionCodecId(KindName)).IsValid());
	}

	for (FPacketCompressionCodecId Codec : { FPacketCompressionCodecId::Default, FPacketCompressionCodecId::None })
	{
		TestFalse(FString::Printf(TEXT("%s has no encoder or decoder"), *LexToString(Codec)),
					PacketCompression::MakePacketEncoder(Codec, EPacketCompressionDirection::ServerToClient, false).IsValid() ||
					PacketCompression::MakePacketDecoder(Codec, EPacketCompressionDirection::ServerToClient, false).IsValid());
	}

	const LZ4PacketCodec::FCodecResourcesRef ModuleResources = LZ4PacketCodec::GetCodecResources();

	LZ4PacketCodec::UnregisterLZ4PacketCodecs();

	ON_SCOPE_EXIT
	{
		LZ4PacketCodec::RegisterLZ4PacketCodecs(ModuleResources);
	};

	for (FPacketCompressionCodecId Codec : LZ4Codecs)
	{
		TestFalse(FString::Printf(TEXT("Once the module unregisters the codecs, %s is not registered and not usable"), *LexToString(Codec)),
					PacketCompression::FindPacketCodec(Codec).IsSet() || IsPacketCompressionModeUsable(MakeMode(Codec, Codec)));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionResourcesTest, "System.Engine.Net.PacketCompression.LZ4.ResourcesFreedWhenUnused",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionResourcesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	if (LZ4PacketCodec::GetResourcesForTests().NumUsers != 0)
	{
		AddInfo(FString::Printf(TEXT("Skipped: %d connections use an LZ4 codec, so its resources cannot be freed."), LZ4PacketCodec::GetResourcesForTests().NumUsers));

		return true;
	}

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	FScopedDictionaryProfiles ScopedProfiles(Dictionary, Dictionary);
	const TOptional<PacketCompression::FPacketCodecRegistration> Registration = PacketCompression::FindPacketCodec(TestDictionaryCodec);

	if (!TestTrue(TEXT("The dictionary profile is registered, with its resource hooks"), ScopedProfiles.IsRegistered() && Registration.IsSet() &&
					Registration->AddResourceUser != nullptr && Registration->RemoveResourceUser != nullptr))
	{
		return false;
	}

	const FPacketCompressionMode DictionaryMode = MakeMode(TestHCDictionaryCodec, TestDictionaryCodec);

	auto IsAnyDictionaryHeld = []()
		{
			return LZ4PacketCodec::GetResourcesForTests().HeldDictionaries.Num() > 0;
		};

	PacketCompression::ReleasePacketCompressionResourcesIfUnused();

	TestFalse(TEXT("Without users, releasing frees the dictionaries"), IsAnyDictionaryHeld());
	TestTrue(TEXT("Checking a dictionary mode loads the dictionary of each direction's profile"), IsPacketCompressionModeUsable(DictionaryMode) &&
				LZ4PacketCodec::GetResourcesForTests().IsDictionaryHeld(TestHCDictionaryCodec, EPacketCompressionDirection::ServerToClient) &&
				LZ4PacketCodec::GetResourcesForTests().IsDictionaryHeld(TestDictionaryCodec, EPacketCompressionDirection::ClientToServer));

	PacketCompression::ReleasePacketCompressionResourcesIfUnused();

	TestFalse(TEXT("A handshake which checked a dictionary mode and ends without a connection leaves no dictionary held"), IsAnyDictionaryHeld());

	for (const TCHAR* Round : { TEXT("First users"), TEXT("Users after the resources were freed") })
	{
		TOptional<LZ4PacketCodec::FScopedCodecState> StateReturnedWithoutUsers;
		TOptional<LZ4PacketCodec::FScopedCodecState> StateReturnedToNewUser;

		{
			Registration->AddResourceUser();
			Registration->AddResourceUser();

			const FFrameworkLinkResult DictionaryResult = RunFrameworkLink(TestHCDictionaryCodec, EPacketCompressionDirection::ServerToClient, 20);
			const FFrameworkLinkResult HistoryResult = RunFrameworkLink(LZ4PacketCodec::LZ4HCHistory(), EPacketCompressionDirection::ClientToServer, 20);
			LZ4PacketCodec::FResourcesForTests Resources = LZ4PacketCodec::GetResourcesForTests();

			TestTrue(FString::Printf(TEXT("%s: the users' packets arrive intact"), Round), DictionaryResult.NumIntact == 20 && HistoryResult.NumIntact == 20 &&
						HistoryResult.NumHistory > 0);
			TestEqual(FString::Printf(TEXT("%s: two users"), Round), Resources.NumUsers, 2);
			TestTrue(FString::Printf(TEXT("%s: with users, the dictionary is held and the pool holds a codec state"), Round),
						Resources.IsDictionaryHeld(TestHCDictionaryCodec, EPacketCompressionDirection::ServerToClient) && Resources.NumPooledCodecStates > 0);

			PacketCompression::ReleasePacketCompressionResourcesIfUnused();
			Registration->RemoveResourceUser();

			Resources = LZ4PacketCodec::GetResourcesForTests();

			TestTrue(FString::Printf(TEXT("%s: while a user is left, releasing and removing a user keep the dictionary and the pool"), Round), Resources.NumUsers == 1 &&
						Resources.IsDictionaryHeld(TestHCDictionaryCodec, EPacketCompressionDirection::ServerToClient) && Resources.NumPooledCodecStates > 0);

			StateReturnedWithoutUsers.Emplace(*LZ4PacketCodec::GetCodecResources(), 0);
			StateReturnedToNewUser.Emplace(*LZ4PacketCodec::GetCodecResources(), 0);

			Registration->RemoveResourceUser();
		}

		const LZ4PacketCodec::FResourcesForTests Resources = LZ4PacketCodec::GetResourcesForTests();

		TestEqual(FString::Printf(TEXT("%s: once the last user is removed, none is left"), Round), Resources.NumUsers, 0);
		TestTrue(FString::Printf(TEXT("%s: once the last user is removed, the pool and the dictionaries are freed (%d pooled states, %d dictionaries)"), Round,
					Resources.NumPooledCodecStates, Resources.HeldDictionaries.Num()), Resources.NumPooledCodecStates == 0 && Resources.HeldDictionaries.Num() == 0);

		StateReturnedWithoutUsers.Reset();

		TestEqual(FString::Printf(TEXT("%s: a codec state held across the last remove is deleted when returned without users"), Round),
					LZ4PacketCodec::GetResourcesForTests().NumPooledCodecStates, 0);

		Registration->AddResourceUser();
		StateReturnedToNewUser.Reset();

		TestEqual(FString::Printf(TEXT("%s: a codec state held across the last remove and returned to a new user is pooled"), Round),
					LZ4PacketCodec::GetResourcesForTests().NumPooledCodecStates, 1);

		Registration->RemoveResourceUser();
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionProfileParseTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.Parse",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionProfileParseTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::ParseCodecProfile(TEXT("(Name=LZ4.TestPlain, Codec=LZ4)"));

		TestTrue(TEXT("An LZ4 profile parses, named by its Name, and is not a bare codec"), Profile.IsValid() && Profile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4 &&
					Profile->Name == TEXT("LZ4.TestPlain") && Profile->Codec == FPacketCompressionCodecId(TEXT("LZ4.TestPlain")) && !Profile->bBuiltIn);
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::ParseCodecProfile(
			TEXT("(Name=LZ4.TestDictPair, Codec=LZ4Dict, ServerToClientDictionary=Content/S2C.dict, ClientToServerDictionary=\"Content/C2S.dict\")"));

		TestTrue(TEXT("An LZ4Dict profile parses with its pair of dictionary paths, quoted or not"), Profile.IsValid() && Profile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4Dict &&
					Profile->DictionaryPaths[static_cast<uint8>(EPacketCompressionDirection::ServerToClient)] == TEXT("Content/S2C.dict") &&
					Profile->DictionaryPaths[static_cast<uint8>(EPacketCompressionDirection::ClientToServer)] == TEXT("Content/C2S.dict"));
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::ParseCodecProfile(TEXT(" ( Name = LZ4.TestHCDictOneWay , Codec = lz4hcdict , HCLevel = 6 , ServerToClientDictionary = Content/S2C.dict ) "));

		TestTrue(TEXT("An LZ4HCDict profile parses with spaces and a kind in any case, and a direction without a dictionary path is empty"), Profile.IsValid() &&
					Profile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4HCDict && Profile->HCLevel.Get(0) == 6 &&
					Profile->DictionaryPaths[static_cast<uint8>(EPacketCompressionDirection::ServerToClient)] == TEXT("Content/S2C.dict") &&
					Profile->DictionaryPaths[static_cast<uint8>(EPacketCompressionDirection::ClientToServer)].IsEmpty());
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::ParseCodecProfile(
			TEXT("(Name=LZ4.TestDown, Codec=LZ4HCHist, MaxPendingBytes=32768, HCLevel=4, SenderBufferBytes=196608, MaxPendingPackets=64)"));

		TestTrue(TEXT("An LZ4HCHist profile parses with its fields, and leaves LZ4Index unset"), Profile.IsValid() && Profile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4HCHist &&
					Profile->MaxPendingBytes == 32768 && Profile->HCLevel.Get(0) == 4 && Profile->SenderBufferBytes.Get(0) == 196608 && Profile->MaxPendingPackets.Get(0) == 64 &&
					!Profile->LZ4Index.IsSet() && !Profile->LZ4WindowBytes.IsSet());
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::ParseCodecProfile(
			TEXT("(Name=LZ4.TestUp, Codec=LZ4Hist, MaxPendingBytes=16384, LZ4Index=False, LZ4WindowBytes=8192, SenderBufferBytes=98304)"));
		const LZ4PacketCodec::FCodecProfilePtr DefaultProfile = LZ4PacketCodec::ParseCodecProfile(TEXT("(Name=LZ4.TestUpDefaults, Codec=LZ4Hist)"));

		TestTrue(TEXT("An LZ4Hist profile parses with its fields"), Profile.IsValid() && Profile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4Hist && Profile->MaxPendingBytes == 16384 &&
					Profile->LZ4Index.IsSet() && !Profile->LZ4Index.GetValue() && Profile->LZ4WindowBytes.Get(0) == 8192 && Profile->SenderBufferBytes.Get(0) == 98304 &&
					!Profile->HCLevel.IsSet());
		TestTrue(TEXT("A history profile without fields shares MaxPendingBytes 65536 and leaves every sender field unset"), DefaultProfile.IsValid() &&
					DefaultProfile->MaxPendingBytes == 64 * 1024 && !DefaultProfile->SenderBufferBytes.IsSet() && !DefaultProfile->MaxPendingPackets.IsSet() &&
					!DefaultProfile->LZ4Index.IsSet() && !DefaultProfile->LZ4WindowBytes.IsSet());
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr HCProfile = LZ4PacketCodec::ParseCodecProfile(
			TEXT("(Name=LZ4.TestClampHC, Codec=LZ4HCHist, HCLevel=99, SenderBufferBytes=1000, MaxPendingBytes=1, MaxPendingPackets=100000)"));
		const LZ4PacketCodec::FCodecProfilePtr FastProfile = LZ4PacketCodec::ParseCodecProfile(
			TEXT("(Name=LZ4.TestClampFast, Codec=LZ4Hist, SenderBufferBytes=1000, LZ4WindowBytes=0, MaxPendingBytes=999999, MaxPendingPackets=-5)"));
		const LZ4PacketCodec::FCodecProfilePtr DictionaryProfile = LZ4PacketCodec::ParseCodecProfile(TEXT("(Name=LZ4.TestClampDict, Codec=LZ4HCDict, HCLevel=1)"));

		TestTrue(TEXT("LZ4HCHist values out of range are clamped"), HCProfile.IsValid() && HCProfile->HCLevel.Get(0) == 12 && HCProfile->SenderBufferBytes.Get(0) == 128 * 1024 &&
					HCProfile->MaxPendingBytes == MAX_PACKET_SIZE && HCProfile->MaxPendingPackets.Get(0) == 256);
		TestTrue(TEXT("LZ4Hist values out of range are clamped, with a smaller buffer minimum than LZ4HCHist"), FastProfile.IsValid() &&
					FastProfile->SenderBufferBytes.Get(0) == 96 * 1024 && FastProfile->LZ4WindowBytes.Get(0) == 1 && FastProfile->MaxPendingBytes == 64 * 1024 &&
					FastProfile->MaxPendingPackets.Get(0) == 1);
		TestTrue(TEXT("An LZ4HCDict HCLevel below the range is clamped"), DictionaryProfile.IsValid() && DictionaryProfile->HCLevel.Get(0) == 3);
	}

	struct FInvalidEntry
	{
		const TCHAR* Entry;
		const TCHAR* Reason;
	};

	const FInvalidEntry InvalidEntries[] =
	{
		{ TEXT("Name=LZ4.TestNoParentheses, Codec=LZ4Hist"), TEXT("which is not a list of Field=Value in parentheses") },
		{ TEXT("(Name=LZ4.TestNoEquals, Codec)"), TEXT("which is not a list of Field=Value in parentheses") },
		{ TEXT("(Codec=LZ4Hist)"), TEXT("which has no Name") },
		{ TEXT("(Name=TestNoPrefix, Codec=LZ4Hist)"), TEXT("whose Name does not start with LZ4.") },
		{ TEXT("(Name=lz4.TestLowerCasePrefix, Codec=LZ4Hist)"), TEXT("whose Name does not start with LZ4.") },
		{ TEXT("(Name=LZ4., Codec=LZ4Hist)"), TEXT("whose Name does not start with LZ4.") },
		{ TEXT("(Name=LZ4.Test Space, Codec=LZ4Hist)"), TEXT("whose Name holds whitespace or one of , ( ) = \"") },
		{ TEXT("(Name=\"LZ4.Test\tTab\", Codec=LZ4Hist)"), TEXT("whose Name holds whitespace or one of , ( ) = \"") },
		{ TEXT("(Name=LZ4.Test=Equals, Codec=LZ4Hist)"), TEXT("whose Name holds whitespace or one of , ( ) = \"") },
		{ TEXT("(Name=LZ4.Test(Parenthesis), Codec=LZ4Hist)"), TEXT("whose Name holds whitespace or one of , ( ) = \"") },
		{ TEXT("(Name=\"LZ4.Test\"Quote\", Codec=LZ4Hist)"), TEXT("whose Name holds whitespace or one of , ( ) = \"") },
		{ TEXT("(Name=LZ4.TestNoCodec)"), TEXT("which has no Codec") },
		{ TEXT("(Name=LZ4.TestUnknownKind, Codec=LZ4Zstd)"), TEXT("whose Codec is not LZ4, LZ4Dict, LZ4HCDict, LZ4HCHist or LZ4Hist") },
		{ TEXT("(Name=LZ4.TestBareDictName, Codec=LZ4DictProfile)"), TEXT("whose Codec is not LZ4, LZ4Dict, LZ4HCDict, LZ4HCHist or LZ4Hist") },
		{ TEXT("(Name=LZ4.TestUnknownField, Codec=LZ4Hist, HCLvl=4)"), TEXT("with field HCLvl, which a LZ4Hist profile does not take") },
		{ TEXT("(Name=LZ4.TestWrongKindField, Codec=LZ4Hist, HCLevel=4)"), TEXT("with field HCLevel, which a LZ4Hist profile does not take") },
		{ TEXT("(Name=LZ4.TestDictOnHistory, Codec=LZ4HCHist, ServerToClientDictionary=Content/S2C.dict)"), TEXT("with field ServerToClientDictionary, which a LZ4HCHist profile does not take") },
		{ TEXT("(Name=LZ4.TestPendingOnDict, Codec=LZ4Dict, MaxPendingBytes=4096)"), TEXT("with field MaxPendingBytes, which a LZ4Dict profile does not take") },
		{ TEXT("(Name=LZ4.TestNotANumber, Codec=LZ4Hist, MaxPendingBytes=lots)"), TEXT("whose field MaxPendingBytes is not a whole number") },
		{ TEXT("(Name=LZ4.TestFraction, Codec=LZ4HCHist, HCLevel=4.5)"), TEXT("whose field HCLevel is not a whole number") },
		{ TEXT("(Name=LZ4.TestNotABool, Codec=LZ4Hist, LZ4Index=Maybe)"), TEXT("whose field LZ4Index is not True or False") },
		{ TEXT("(Name=LZ4.TestEmptyPath, Codec=LZ4Dict, ServerToClientDictionary=)"), TEXT("whose field ServerToClientDictionary is empty") },
		{ TEXT("(Name=LZ4.TestTwice, Codec=LZ4Hist, MaxPendingPackets=4, MaxPendingPackets=8)"), TEXT("which lists field MaxPendingPackets more than once") },
		{ TEXT("(Name=LZ4.TestTwoNames, Name=LZ4.TestOtherName, Codec=LZ4Hist)"), TEXT("which lists field Name more than once") },
	};

	for (const FInvalidEntry& Invalid : InvalidEntries)
	{
		AddExpectedMessagePlain(FString::Printf(TEXT("Ignoring [LZ4PacketCompression] Profiles entry %s: %s"), Invalid.Reason, Invalid.Entry), ELogVerbosity::Warning,
								EAutomationExpectedMessageFlags::Contains, 1);

		TestFalse(FString::Printf(TEXT("'%s' is invalid: %s"), Invalid.Entry, Invalid.Reason), LZ4PacketCodec::ParseCodecProfile(Invalid.Entry).IsValid());
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionProfileRegistrationTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.Registration",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionProfileRegistrationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : { LZ4PacketCodec::LZ4(), LZ4PacketCodec::LZ4HCHistory(), LZ4PacketCodec::LZ4History() })
	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(Codec);

		TestTrue(FString::Printf(TEXT("The bare codec %s is registered under its name, with a built-in profile"), *LexToString(Codec)),
					PacketCompression::FindPacketCodecByName(LexToString(Codec)).IsSet() && Profile.IsValid() && Profile->bBuiltIn);
	}

	for (const TCHAR* KindName : { TEXT("LZ4Dict"), TEXT("LZ4HCDict") })
	{
		TestFalse(FString::Printf(TEXT("The dictionary kind %s is not registered as a codec"), KindName), PacketCompression::FindPacketCodecByName(KindName).IsSet());
	}

	{
		const FScopedProfile Profile(TEXT("(Name=LZ4.TestCaseName, Codec=LZ4Hist, MaxPendingBytes=8192)"));

		AddExpectedMessagePlain(TEXT("Packet compression codec 'LZ4.testcasename' cannot be registered: codec 'LZ4.TestCaseName' is registered already."), ELogVerbosity::Error,
								EAutomationExpectedMessageFlags::Contains, 1);

		const FScopedProfile CaseVariant(TEXT("(Name=LZ4.testcasename, Codec=LZ4HCHist, MaxPendingBytes=4096)"));
		const LZ4PacketCodec::FCodecProfilePtr RegisteredProfile = LZ4PacketCodec::FindCodecProfile(Profile.GetCodec());

		TestTrue(TEXT("A profile whose name differs from a registered one only in case is rejected, and the registered one keeps its settings"),
					Profile.GetCodec() != FPacketCompressionCodecId::Default && CaseVariant.GetCodec() == FPacketCompressionCodecId::Default && RegisteredProfile.IsValid() &&
					RegisteredProfile->Name == TEXT("LZ4.TestCaseName") && RegisteredProfile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4Hist && RegisteredProfile->MaxPendingBytes == 8192);
	}

	const LZ4PacketCodec::FCodecResourcesRef ModuleResources = LZ4PacketCodec::GetCodecResources();
	const FPacketCompressionCodecId DownCodec(TEXT("LZ4.TestConfigDown"));
	const FPacketCompressionCodecId DictionaryCodec(TEXT("LZ4.TestConfigDict"));

	LZ4PacketCodec::UnregisterLZ4PacketCodecs();

	ON_SCOPE_EXIT
	{
		LZ4PacketCodec::RegisterLZ4PacketCodecs(ModuleResources);
	};

	{
		FScopedPacketCompressionConfig Config(TEXT("LZ4PacketCompression"));

		Config.SetArray(TEXT("Profiles"),
		{
			TEXT("(Name=LZ4.TestConfigDown, Codec=LZ4HCHist, MaxPendingBytes=32768, HCLevel=6)"),
			TEXT("(Name=LZ4.TestConfigDict, Codec=LZ4Dict, ServerToClientDictionary=Missing/S2C.dict, ClientToServerDictionary=Missing/C2S.dict)"),
			TEXT("(Name=LZ4.TestConfigDown, Codec=LZ4HCHist, MaxPendingBytes=16384)"),
			TEXT("(Name=TestConfigNoPrefix, Codec=LZ4Hist)"),
			TEXT("(Name=LZ4.testconfigdown, Codec=LZ4Hist, MaxPendingBytes=4096)"),
		});

		AddExpectedMessagePlain(TEXT("[LZ4PacketCompression] Profiles lists profile LZ4.TestConfigDown more than once. Its last entry is used."), ELogVerbosity::Warning,
								EAutomationExpectedMessageFlags::Contains, 1);
		AddExpectedMessagePlain(TEXT("Ignoring [LZ4PacketCompression] Profiles entry whose Name does not start with LZ4.: (Name=TestConfigNoPrefix, Codec=LZ4Hist)"),
								ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		AddExpectedMessagePlain(TEXT("Ignoring [LZ4PacketCompression] Profiles entry LZ4.testconfigdown, whose Name differs from profile LZ4.TestConfigDown only in case, which gives the same codec ID."),
								ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

		LZ4PacketCodec::RegisterLZ4PacketCodecs(ModuleResources);

		const LZ4PacketCodec::FCodecProfilePtr DownProfile = LZ4PacketCodec::FindCodecProfile(DownCodec);
		const LZ4PacketCodec::FResourcesForTests Resources = LZ4PacketCodec::GetResourcesForTests();

		TestTrue(TEXT("Configured profiles are registered under their names"), PacketCompression::FindPacketCodecByName(TEXT("LZ4.TestConfigDown")).IsSet() &&
					PacketCompression::FindPacketCodecByName(TEXT("LZ4.TestConfigDict")).IsSet() && DownProfile.IsValid() && LZ4PacketCodec::FindCodecProfile(DictionaryCodec).IsValid());
		TestTrue(TEXT("A name listed more than once takes its last entry, and a name which differs only in case changes nothing"), DownProfile.IsValid() &&
					DownProfile->Name == TEXT("LZ4.TestConfigDown") && DownProfile->Kind == LZ4PacketCodec::ELZ4CodecKind::LZ4HCHist && DownProfile->MaxPendingBytes == 16384 &&
					!DownProfile->HCLevel.IsSet());
		TestTrue(TEXT("A history profile needs packet notices, and a dictionary profile does not"), PacketCompression::IsHistoryCodec(DownCodec) &&
					!PacketCompression::IsHistoryCodec(DictionaryCodec));
		TestFalse(TEXT("An invalid entry is not registered"), PacketCompression::FindPacketCodecByName(TEXT("TestConfigNoPrefix")).IsSet());
		TestEqual(TEXT("Registration loads no dictionary"), Resources.HeldDictionaries.Num(), 0);
		TestEqual(TEXT("The bare codecs and the two valid profiles are registered"), Resources.Profiles.Num(), 5);

		LZ4PacketCodec::UnregisterLZ4PacketCodecs();

		for (FPacketCompressionCodecId Codec : { LZ4PacketCodec::LZ4(), LZ4PacketCodec::LZ4HCHistory(), LZ4PacketCodec::LZ4History(), DownCodec, DictionaryCodec })
		{
			TestFalse(FString::Printf(TEXT("Unregistering removes %s"), *LexToString(Codec)), PacketCompression::FindPacketCodec(Codec).IsSet());
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionTwoDictionaryProfilesTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.TwoDictionaryProfiles",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionTwoDictionaryProfilesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const TArray<uint8> FirstDictionaries[] = { MakeRandomPacket(8192, 31), MakeRandomPacket(8192, 32) };
	const TArray<uint8> SecondDictionaries[] = { MakeRandomPacket(8192, 33), MakeRandomPacket(8192, 34) };
	const FScopedProfile First(TEXT("(Name=LZ4.TestFirstDict, Codec=LZ4Dict)"), FirstDictionaries[0], FirstDictionaries[1]);
	const FScopedProfile Second(TEXT("(Name=LZ4.TestSecondDict, Codec=LZ4HCDict)"), SecondDictionaries[0], SecondDictionaries[1]);

	if (!TestTrue(TEXT("Both dictionary profiles are registered"), First.GetCodec() != FPacketCompressionCodecId::Default && Second.GetCodec() != FPacketCompressionCodecId::Default))
	{
		return false;
	}

	TestTrue(TEXT("Both profiles are usable on one process"), IsPacketCompressionModeUsable(MakeMode(First.GetCodec(), First.GetCodec())) &&
				IsPacketCompressionModeUsable(MakeMode(Second.GetCodec(), Second.GetCodec())));

	struct FProfileCase
	{
		FPacketCompressionCodecId Codec;
		FPacketCompressionCodecId OtherCodec;
		const TArray<uint8>* Dictionaries;
	};

	const FProfileCase Cases[] = { { First.GetCodec(), Second.GetCodec(), FirstDictionaries }, { Second.GetCodec(), First.GetCodec(), SecondDictionaries } };

	for (const FProfileCase& Case : Cases)
	{
		for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
		{
			const FString Context = FString::Printf(TEXT("%s, %s"), *LexToString(Case.Codec), LexToString(Direction));
			const TArray<uint8> Packet(TConstArrayView<uint8>(Case.Dictionaries[static_cast<uint8>(Direction)]).Right(300));
			TUniquePtr<PacketCompression::IPacketEncoder> Encoder = PacketCompression::MakePacketEncoder(Case.Codec, Direction, false);
			TUniquePtr<PacketCompression::IPacketDecoder> Decoder = PacketCompression::MakePacketDecoder(Case.Codec, Direction, false);
			TUniquePtr<PacketCompression::IPacketDecoder> OtherDecoder = PacketCompression::MakePacketDecoder(Case.OtherCodec, Direction, false);
			bool bCompressed = false;
			bool bOtherCompressed = false;

			if (!TestTrue(Context + TEXT(": the framework makes the encoder and decoders"), Encoder.IsValid() && Decoder.IsValid() && OtherDecoder.IsValid()))
			{
				continue;
			}

			TestTrue(Context + TEXT(": random bytes from the profile's own dictionary of the direction are compressed, and its decoder decodes them intact"),
						EncodeAndDecode(*Encoder, *Decoder, Packet, bCompressed) && bCompressed);
			TestFalse(Context + TEXT(": the other profile's decoder does not decode them intact"), EncodeAndDecode(*Encoder, *OtherDecoder, Packet, bOtherCompressed));
		}
	}

	TestTrue(TEXT("A client which lists the server's profile takes its mode"),
				MakeUsablePacketCompressionMode(MakeMode(First.GetCodec(), Second.GetCodec())) == MakeMode(First.GetCodec(), Second.GetCodec()));

	const FPacketCompressionCodecId MissingCodec(TEXT("LZ4.TestMissingDict"));

	PacketCompression::ResetLoggedMessagesForTests();

	AddExpectedMessagePlain(TEXT("Replacing a packet compression mode which this process cannot use"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	TestFalse(TEXT("A client without the server's profile cannot use its mode"), IsPacketCompressionModeUsable(MakeMode(MissingCodec, MissingCodec)));
	TestTrue(TEXT("A client without the server's profile takes Default instead"), MakeUsablePacketCompressionMode(MakeMode(MissingCodec, MissingCodec)).IsDefault());

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionLazyDictionaryTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.LazyDictionaryLoad",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionLazyDictionaryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	if (LZ4PacketCodec::GetResourcesForTests().NumUsers != 0)
	{
		AddInfo(FString::Printf(TEXT("Skipped: %d connections use an LZ4 codec, so its resources cannot be freed."), LZ4PacketCodec::GetResourcesForTests().NumUsers));

		return true;
	}

	const TArray<uint8> Dictionary = MakeGameLikeDictionary();
	const FScopedProfile Profile(TEXT("(Name=LZ4.TestLazyDict, Codec=LZ4HCDict)"), Dictionary, Dictionary);
	const FPacketCompressionCodecId Codec = Profile.GetCodec();
	const TOptional<PacketCompression::FPacketCodecRegistration> Registration = PacketCompression::FindPacketCodec(Codec);

	auto IsHeld = [Codec](EPacketCompressionDirection Direction)
		{
			return LZ4PacketCodec::GetResourcesForTests().IsDictionaryHeld(Codec, Direction);
		};

	auto IsIndexHeld = [Codec](EPacketCompressionDirection Direction)
		{
			return LZ4PacketCodec::GetResourcesForTests().IsEncoderIndexHeld(Codec, Direction);
		};

	if (!TestTrue(TEXT("The dictionary profile is registered"), Codec != FPacketCompressionCodecId::Default && Registration.IsSet()))
	{
		return false;
	}

	TestTrue(TEXT("Registering a dictionary profile loads no dictionary"), !IsHeld(EPacketCompressionDirection::ServerToClient) && !IsHeld(EPacketCompressionDirection::ClientToServer));
	TestTrue(TEXT("The usability check of the mode the server selects loads the dictionary of both directions"), IsPacketCompressionModeUsable(MakeMode(Codec, Codec)) &&
				IsHeld(EPacketCompressionDirection::ServerToClient) && IsHeld(EPacketCompressionDirection::ClientToServer));
	TestTrue(TEXT("The usability check builds no encoder index"), !IsIndexHeld(EPacketCompressionDirection::ServerToClient) &&
				!IsIndexHeld(EPacketCompressionDirection::ClientToServer));

	PacketCompression::ReleasePacketCompressionResourcesIfUnused();

	TestTrue(TEXT("A handshake which ends without a connection frees them"), !IsHeld(EPacketCompressionDirection::ServerToClient) && !IsHeld(EPacketCompressionDirection::ClientToServer));
	TestTrue(TEXT("Checking a mode which uses the profile in one direction loads that direction's dictionary only"),
				IsPacketCompressionModeUsable(MakeMode(Codec, LZ4PacketCodec::LZ4())) && IsHeld(EPacketCompressionDirection::ServerToClient) &&
				!IsHeld(EPacketCompressionDirection::ClientToServer));

	PacketCompression::ReleasePacketCompressionResourcesIfUnused();
	Registration->AddResourceUser();

	TUniquePtr<PacketCompression::IPacketDecoder> Decoder = PacketCompression::MakePacketDecoder(Codec, EPacketCompressionDirection::ServerToClient, false);
	TUniquePtr<PacketCompression::IPacketDecoder> ClientToServerDecoder = PacketCompression::MakePacketDecoder(Codec, EPacketCompressionDirection::ClientToServer, false);

	TestTrue(TEXT("Making a connection's decoders loads their dictionaries, if no check did, and no encoder index"), Decoder.IsValid() && ClientToServerDecoder.IsValid() &&
				IsHeld(EPacketCompressionDirection::ServerToClient) && IsHeld(EPacketCompressionDirection::ClientToServer) &&
				!IsIndexHeld(EPacketCompressionDirection::ServerToClient) && !IsIndexHeld(EPacketCompressionDirection::ClientToServer));

	TUniquePtr<PacketCompression::IPacketEncoder> Encoder = PacketCompression::MakePacketEncoder(Codec, EPacketCompressionDirection::ServerToClient, false);

	TestTrue(TEXT("Making an encoder builds the encoder index of its direction only"), Encoder.IsValid() && IsIndexHeld(EPacketCompressionDirection::ServerToClient) &&
				!IsIndexHeld(EPacketCompressionDirection::ClientToServer));

	Registration->RemoveResourceUser();

	TestTrue(TEXT("Once the last user is removed, the resources hold no dictionary and no encoder index"), !IsHeld(EPacketCompressionDirection::ServerToClient) &&
				!IsHeld(EPacketCompressionDirection::ClientToServer) && !IsIndexHeld(EPacketCompressionDirection::ServerToClient));

	if (Encoder.IsValid() && Decoder.IsValid())
	{
		const TArray<uint8> Packet(TConstArrayView<uint8>(Dictionary).Right(300));
		bool bCompressed = false;

		TestTrue(TEXT("An encoder and a decoder keep their own dictionary after the resources free theirs"), EncodeAndDecode(*Encoder, *Decoder, Packet, bCompressed) &&
					bCompressed);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryProfileReceiverTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.HistoryReceiverCapacity",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryProfileReceiverTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	constexpr int32 SmallPendingBytes = 8 * 1024;
	constexpr int32 ExpectedCapacity = (64 * 1024) + SmallPendingBytes + (32 * 1024) + (32 * 1024) + MAX_PACKET_SIZE;
	const FScopedProfile HCHistProfile(FString::Printf(TEXT("(Name=LZ4.TestSmallPendingHCHist, Codec=LZ4HCHist, MaxPendingBytes=%d)"), SmallPendingBytes));
	const FScopedProfile HistProfile(FString::Printf(TEXT("(Name=LZ4.TestSmallPendingHist, Codec=LZ4Hist, MaxPendingBytes=%d)"), SmallPendingBytes));
	const FPacketCompressionCodecId ProfileCodecs[] = { HCHistProfile.GetCodec(), HistProfile.GetCodec() };
	const FPacketCompressionCodecId BareCodecs[] = { LZ4PacketCodec::LZ4HCHistory(), LZ4PacketCodec::LZ4History() };

	for (int32 ProfileIdx = 0; ProfileIdx < UE_ARRAY_COUNT(ProfileCodecs); ProfileIdx++)
	{
		const FPacketCompressionCodecId Codec = ProfileCodecs[ProfileIdx];
		const FString CodecName = LexToString(Codec);

		if (!TestTrue(CodecName + TEXT(" is registered"), Codec != FPacketCompressionCodecId::Default))
		{
			continue;
		}

		TestEqual(CodecName + TEXT(": the sender keeps the profile's MaxPendingBytes"), GetEncoderSettings(Codec).MaxPendingBytes, SmallPendingBytes);

		for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
		{
			const FString Context = FString::Printf(TEXT("%s, %s"), *CodecName, LexToString(Direction));
			const TUniquePtr<PacketCompression::IPacketDecoder> Decoder = PacketCompression::MakePacketDecoder(Codec, Direction, false);
			const TUniquePtr<PacketCompression::IPacketDecoder> BareDecoder = PacketCompression::MakePacketDecoder(BareCodecs[ProfileIdx], Direction, false);

			if (!TestTrue(Context + TEXT(": the framework makes the decoders"), Decoder.IsValid() && BareDecoder.IsValid()))
			{
				continue;
			}

			const LZ4PacketCodec::FPacketHistoryDecoder& HistoryDecoder = static_cast<const LZ4PacketCodec::FPacketHistoryDecoder&>(*Decoder);
			const LZ4PacketCodec::FPacketHistoryDecoder& BareHistoryDecoder = static_cast<const LZ4PacketCodec::FPacketHistoryDecoder&>(*BareDecoder);

			TestEqual(Context + TEXT(": the receiver's capacity follows the profile's MaxPendingBytes"), HistoryDecoder.GetCapacity(), ExpectedCapacity);
			TestEqual(Context + TEXT(": the bare codec's receiver keeps its fixed capacity"), BareHistoryDecoder.GetCapacity(),
						Direction == EPacketCompressionDirection::ServerToClient ? 256 * 1024 : 200 * 1024);

			AddInfo(FString::Printf(TEXT("%s receiver: at most %lld bytes, %lld for the bare codec"), *Context, HistoryDecoder.GetMaxAllocatedBytes(),
									BareHistoryDecoder.GetMaxAllocatedBytes()));
			TestTrue(Context + TEXT(": the receiver holds less than the bare codec's"), HistoryDecoder.GetMaxAllocatedBytes() < BareHistoryDecoder.GetMaxAllocatedBytes());
		}

		{
			const LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
			const LZ4PacketCodec::FPacketHistoryEncoder BareEncoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(BareCodecs[ProfileIdx]));

			AddInfo(FString::Printf(TEXT("%s sender: at most %lld bytes, %lld for the bare codec"), *CodecName, Encoder.GetMaxAllocatedBytes(), BareEncoder.GetMaxAllocatedBytes()));
		}

		for (int32 LossPercent : { 0, 10 })
		{
			FHistoryLinkSettings Settings;

			Settings.Codec = Codec;
			Settings.NumPackets = 3000;
			Settings.LossPercent = LossPercent;
			Settings.MaxReorder = 8;
			Settings.MaxAckDelay = 16;
			Settings.Seed = 40 + LossPercent;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);
			const FString Context = FString::Printf(TEXT("%s, %d%% loss, reordering within 8 packets"), *CodecName, LossPercent);

			TestHistoryLink(*this, Context, Result);
			TestTrue(FString::Printf(TEXT("%s: the sender's pending limit makes some packets NoStore (%d), and the receiver compacts (%d)"), *Context, Result.NoStoreFrames,
						Result.DecoderCompactions), Result.NoStoreFrames > 0 && Result.DecoderCompactions > 0);
		}
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionProfileSenderFieldsTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.SenderFields",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionProfileSenderFieldsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const FScopedProfile SmallBuffer(TEXT("(Name=LZ4.TestHist96K, Codec=LZ4Hist, SenderBufferBytes=98304, MaxPendingPackets=16)"));
	const FScopedProfile HCLevel(TEXT("(Name=LZ4.TestHCHistLevel9, Codec=LZ4HCHist, HCLevel=9, SenderBufferBytes=131072)"));
	const FScopedProfile DictionaryHCLevel(TEXT("(Name=LZ4.TestHCDictLevel7, Codec=LZ4HCDict, HCLevel=7)"), {}, {});
	const FScopedProfile NoIndex(TEXT("(Name=LZ4.TestHistNoIndex, Codec=LZ4Hist, LZ4Index=False, LZ4WindowBytes=2048)"));

	if (!TestTrue(TEXT("The profiles are registered"), SmallBuffer.GetCodec() != FPacketCompressionCodecId::Default && NoIndex.GetCodec() != FPacketCompressionCodecId::Default &&
					DictionaryHCLevel.GetCodec() != FPacketCompressionCodecId::Default && HCLevel.GetCodec() != FPacketCompressionCodecId::Default))
	{
		return false;
	}

	{
		FScopedCVarString HistoryDefaultHCLevel(TEXT("net.PacketCompression.History.DefaultHCLevel"), TEXT("4"));
		FScopedCVarString SenderBufferBytes(TEXT("net.PacketCompression.History.SenderBufferBytes"), TEXT("262144"));
		const LZ4PacketCodec::FHistoryEncoderSettings Settings = GetEncoderSettings(HCLevel.GetCodec());

		TestTrue(TEXT("An LZ4HCHist profile's HCLevel and SenderBufferBytes replace the cvars"), HistoryDefaultHCLevel.IsApplied() && SenderBufferBytes.IsApplied() &&
					Settings.Encoder == LZ4PacketCodec::Private::ELZ4Encoder::HC && Settings.HCLevel == 9 && Settings.BufferBytes == 128 * 1024);
	}

	{
		FScopedCVarString MaxPendingPackets(TEXT("net.PacketCompression.History.MaxPendingPackets"), TEXT("200"));
		FScopedCVarString LZ4Index(TEXT("net.PacketCompression.History.LZ4Index"), TEXT("1"));
		const LZ4PacketCodec::FHistoryEncoderSettings Settings = GetEncoderSettings(SmallBuffer.GetCodec());
		const LZ4PacketCodec::FHistoryEncoderSettings NoIndexSettings = GetEncoderSettings(NoIndex.GetCodec());
		const LZ4PacketCodec::FHistoryEncoderSettings BareSettings = GetEncoderSettings(LZ4PacketCodec::LZ4History());

		TestTrue(TEXT("The profile's sender fields replace the cvars"), MaxPendingPackets.IsApplied() && Settings.BufferBytes == 96 * 1024 && Settings.MaxPendingPackets == 16 &&
					Settings.bLZ4Index && NoIndexSettings.bLZ4Index == false && NoIndexSettings.LZ4WindowBytes == 2048);
		TestTrue(TEXT("The bare codec takes the cvars, and a 128 KB LZ4Hist buffer"), BareSettings.BufferBytes == 128 * 1024 && BareSettings.MaxPendingPackets == 200 &&
					BareSettings.bLZ4Index);
	}

	{
		const LZ4PacketCodec::FCodecProfilePtr Profile = LZ4PacketCodec::FindCodecProfile(DictionaryHCLevel.GetCodec());

		TestTrue(TEXT("An LZ4HCDict profile's HCLevel replaces net.PacketCompression.Dictionary.DefaultHCLevel"), Profile.IsValid() &&
					LZ4PacketCodec::MakeBlockCodecSettings(*Profile, EPacketCompressionDirection::ServerToClient, LZ4PacketCodec::ECodecEnd::Encoder).HCLevel == 7);
	}

	{
		const TUniquePtr<PacketCompression::IPacketEncoder> Encoder = PacketCompression::MakePacketEncoder(SmallBuffer.GetCodec(), EPacketCompressionDirection::ClientToServer, false);
		const TUniquePtr<PacketCompression::IPacketEncoder> BareEncoder = PacketCompression::MakePacketEncoder(LZ4PacketCodec::LZ4History(), EPacketCompressionDirection::ClientToServer, false);

		if (TestTrue(TEXT("The framework makes the encoders"), Encoder.IsValid() && BareEncoder.IsValid()))
		{
			const int64 ProfileBytes = static_cast<const LZ4PacketCodec::FPacketHistoryEncoder&>(*Encoder).GetMaxAllocatedBytes();
			const int64 BareBytes = static_cast<const LZ4PacketCodec::FPacketHistoryEncoder&>(*BareEncoder).GetMaxAllocatedBytes();

			AddInfo(FString::Printf(TEXT("LZ4Hist sender: at most %lld bytes with SenderBufferBytes 98304 and MaxPendingPackets 16, %lld for the bare codec"), ProfileBytes, BareBytes));
			TestTrue(FString::Printf(TEXT("The framework's encoder of the profile holds a 32 KB smaller buffer (%lld and %lld bytes)"), ProfileBytes, BareBytes),
						BareBytes - ProfileBytes >= 32 * 1024);
		}
	}

	{
		FHistoryLinkSettings Settings;

		Settings.Codec = SmallBuffer.GetCodec();
		Settings.NumPackets = 4000;
		Settings.MinPayloadBytes = 400;
		Settings.MaxPayloadBytes = 1000;
		Settings.LossPercent = 5;
		Settings.MaxReorder = 4;
		Settings.MaxAckDelay = 8;
		Settings.Seed = 21;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);

		Settings.Codec = LZ4PacketCodec::LZ4History();

		const FHistoryLinkResult BareResult = RunHistoryLink(Settings);

		TestHistoryLink(*this, TEXT("LZ4Hist with a 96 KB buffer"), Result);
		TestTrue(FString::Printf(TEXT("LZ4Hist with a 96 KB buffer moves its history more often than with 128 KB (%d and %d times)"), Result.EncoderRebuilds, BareResult.EncoderRebuilds),
					Result.EncoderRebuilds >= 5 && Result.EncoderRebuilds > BareResult.EncoderRebuilds);
		AddInfo(FString::Printf(TEXT("LZ4Hist bytes saved over %d packets: %lld with a 96 KB buffer, %lld with 128 KB"), Settings.NumPackets, Result.SavedBytes, BareResult.SavedBytes));
	}

	{
		FHistoryLinkSettings Settings;

		Settings.Codec = SmallBuffer.GetCodec();
		Settings.NumPackets = 300;
		Settings.MaxPayloadBytes = 200;
		Settings.AckBlackoutPackets = 100;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);

		TestHistoryLink(*this, TEXT("LZ4Hist with MaxPendingPackets 16, no ack for 100 packets"), Result);
		TestEqual(TEXT("16 packets, and no more, wait for their notification"), Result.MaxPendingPackets, 16);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryStoresPacketBitsTest, "System.Engine.Net.PacketCompression.LZ4.History.StoresTheBitsItCompresses",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryStoresPacketBitsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		LZ4PacketCodec::FPacketHistoryEncoder Encoder(LZ4PacketCodec::GetCodecResources(), GetEncoderSettings(Codec));
		const TArray<uint8> Packet = MakeHistoryTestPacket(100, 300, 7);
		TArray<uint8> LongerView = Packet;
		TArray<uint8> Framed;
		bool bCompressed = false;
		bool bHistory = false;
		bool bNoStore = false;

		LongerView.Append({ 0x5A, 0xA5, 0xFF });
		Framed.SetNumZeroed(PacketCompression::GetEncodeScratchBytes(TestMaxPacketBytes));

		const int32 FramedBits = Encoder.EncodeOutgoingPacket(LongerView, Packet.Num() * 8, MaxFramedBits, true, Framed, bCompressed, bHistory, bNoStore);

		Encoder.NotifyPacketDelivery(100, true);

		TestTrue(FString::Printf(TEXT("%s: a packet passed in a longer view joins the history as its own bits, which the receiver stores (%d history bytes, %d expected)"),
					*LexToString(Codec), Encoder.GetHistory().Num(), GetReaderBytes(Packet).Num()),
					FramedBits > 0 && !bNoStore && TArray<uint8>(Encoder.GetHistory()) == GetReaderBytes(Packet));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionHistoryClientToServerTest, "System.Engine.Net.PacketCompression.LZ4.History.ClientToServerReceiver",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionHistoryClientToServerTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	for (FPacketCompressionCodecId Codec : HistoryCodecs)
	{
		FHistoryLinkSettings Settings;

		Settings.Codec = Codec;
		Settings.Direction = EPacketCompressionDirection::ClientToServer;
		Settings.NumPackets = 3000;
		Settings.MinPayloadBytes = 600;
		Settings.MaxReorder = 30;
		Settings.MaxAckDelay = 200;
		Settings.Seed = 17;

		const FHistoryLinkResult Result = RunHistoryLink(Settings);
		const FString Context = FString::Printf(TEXT("%s, client to server, reordering within 30 packets and acks up to 200 packets late"), *LexToString(Codec));

		TestHistoryLink(*this, Context, Result);
		TestTrue(FString::Printf(TEXT("%s: the 200 KB receiver compacts (%d), and keeps what every arrival references (%d dropped)"), *Context, Result.DecoderCompactions, Result.Drops),
					Result.DecoderCompactions > 0 && Result.Drops == 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLZ4PacketCompressionProfileReceiverAtPendingLimitTest, "System.Engine.Net.PacketCompression.LZ4.Profiles.ReceiverAtPendingLimit",
									UE::Net::LZ4PacketCodec::Private::Tests::CodecTestFlags)

bool FLZ4PacketCompressionProfileReceiverAtPendingLimitTest::RunTest(const FString& Parameters)
{
	using namespace UE::Net;
	using namespace UE::Net::LZ4PacketCodec::Private::Tests;

	const FScopedProfile HCHistProfile(TEXT("(Name=LZ4.TestPendingLimitHCHist, Codec=LZ4HCHist, MaxPendingBytes=16384)"));
	const FScopedProfile HistProfile(TEXT("(Name=LZ4.TestPendingLimitHist, Codec=LZ4Hist, MaxPendingBytes=16384)"));

	for (FPacketCompressionCodecId Codec : { HCHistProfile.GetCodec(), HistProfile.GetCodec() })
	{
		if (!TestTrue(TEXT("The profile is registered"), Codec != FPacketCompressionCodecId::Default))
		{
			continue;
		}

		for (EPacketCompressionDirection Direction : { EPacketCompressionDirection::ServerToClient, EPacketCompressionDirection::ClientToServer })
		{
			FHistoryLinkSettings Settings;

			// A late packet arrives after 32 Store packets of under 1 KB, so it needs under 32 KB more history, which the decoder slack keeps.
			Settings.Codec = Codec;
			Settings.Direction = Direction;
			Settings.NumPackets = 6000;
			Settings.MinPayloadBytes = 950;
			Settings.MaxPayloadBytes = 960;
			Settings.DelayPeriod = 100;
			Settings.DelaySends = 33;
			Settings.MinAckDelay = 17;
			Settings.MaxAckDelay = 17;
			Settings.Seed = 23;

			const FHistoryLinkResult Result = RunHistoryLink(Settings);
			const FString Context = FString::Printf(TEXT("%s, %s, sender at its 16 KB pending limit, every 100th packet 32 packets late"), *LexToString(Codec),
													LexToString(Direction));

			TestHistoryLink(*this, Context, Result);
			TestTrue(FString::Printf(TEXT("%s: the pending limit holds packets out of the history (%d NoStore), the receiver compacts (%d), and no arrival is dropped (%d)"),
						*Context, Result.NoStoreFrames, Result.DecoderCompactions, Result.Drops), Result.NoStoreFrames > 0 && Result.DecoderCompactions > 0 && Result.Drops == 0);
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
