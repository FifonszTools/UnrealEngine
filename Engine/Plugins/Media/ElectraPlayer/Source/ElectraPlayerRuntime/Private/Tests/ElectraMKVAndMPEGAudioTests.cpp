// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Demuxer/ParserMKV.h"
#include "BufferedDataReader.h"
#include "ErrorDetail.h"
#include "Utilities/UtilsMPEG.h"
#include "Utils/MPEG/ElectraUtilsMPEGAudio.h"
#include "Misc/Timespan.h"

/*
	Tests for the Matroska/WebM header parser (RFC 8794 EBML, RFC 9559 Matroska), the MPEG audio frame header
	helpers (ISO/IEC 11172-3, 13818-3) and the ID3v2 tag parser used by the Electra mp3 reader.
	All file bytes are built in code.
*/

namespace ElectraMKVAndMPEGAudioTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	class FMKVMemoryReader : public IGenericDataReader
	{
	public:
		explicit FMKVMemoryReader(const TArray<uint8>& InData) : Data(InData) {}
		int64 ReadData(void* InDestinationBuffer, int64 InNumBytesToRead, int64 InFromOffset) override
		{
			if (InFromOffset >= Data.Num())
			{
				return 0;
			}
			const int64 Num = FMath::Min<int64>(InNumBytesToRead, Data.Num() - InFromOffset);
			if (InDestinationBuffer)
			{
				FMemory::Memcpy(InDestinationBuffer, Data.GetData() + InFromOffset, Num);
			}
			Offset = InFromOffset + Num;
			return Num;
		}
		int64 GetCurrentOffset() const override { return Offset; }
		int64 GetTotalSize() const override { return Data.Num(); }
		bool HasReadBeenAborted() const override { return false; }
		bool HasReachedEOF() const override { return Offset >= Data.Num(); }
	private:
		const TArray<uint8>& Data;
		int64 Offset = 0;
	};

	/** EBML element builders. */
	static TArray<uint8> El(uint32 InID, const TArray<uint8>& InPayload)
	{
		TArray<uint8> E;
		for(int32 Shift = InID > 0xffffff ? 24 : InID > 0xffff ? 16 : InID > 0xff ? 8 : 0; Shift >= 0; Shift -= 8)
		{
			E.Add(uint8(InID >> Shift));
		}
		const uint64 Size = (uint64)InPayload.Num();
		if (Size < 127)
		{
			E.Add(uint8(0x80 | Size));
		}
		else
		{
			// 8 byte size vint.
			E.Add(0x01);
			for(int32 Shift=48; Shift>=0; Shift-=8)
			{
				E.Add(uint8(Size >> Shift));
			}
		}
		E.Append(InPayload);
		return E;
	}
	static TArray<uint8> UInt(uint32 InID, uint64 InValue)
	{
		TArray<uint8> P;
		int32 NumBytes = 1;
		while(NumBytes < 8 && (InValue >> (8 * NumBytes)) != 0)
		{
			++NumBytes;
		}
		for(int32 i=NumBytes-1; i>=0; --i)
		{
			P.Add(uint8(InValue >> (8 * i)));
		}
		return El(InID, P);
	}
	static TArray<uint8> Float4(uint32 InID, float InValue)
	{
		uint32 U;
		FMemory::Memcpy(&U, &InValue, 4);
		return El(InID, { uint8(U >> 24), uint8(U >> 16), uint8(U >> 8), uint8(U) });
	}
	static TArray<uint8> Float8(uint32 InID, double InValue)
	{
		uint64 U;
		FMemory::Memcpy(&U, &InValue, 8);
		TArray<uint8> P;
		for(int32 Shift=56; Shift>=0; Shift-=8)
		{
			P.Add(uint8(U >> Shift));
		}
		return El(InID, P);
	}
	static TArray<uint8> Str(uint32 InID, const char* InText)
	{
		return El(InID, TArray<uint8>(reinterpret_cast<const uint8*>(InText), FCStringAnsi::Strlen(InText)));
	}
	static TArray<uint8> Cat(const TArray<TArray<uint8>>& InParts)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& P : InParts)
		{
			Out.Append(P);
		}
		return Out;
	}

	static TArray<uint8> EBMLHeader(const char* InDocType, uint64 InReadVersion = 1)
	{
		return El(0x1a45dfa3, Cat({ UInt(0x4286, 1), UInt(0x42f7, InReadVersion), UInt(0x42f2, 4), UInt(0x42f3, 8), Str(0x4282, InDocType), UInt(0x4287, 4), UInt(0x4285, 2) }));
	}

	static TArray<uint8> AudioTrack(uint64 InNumber, const char* InCodecID)
	{
		return El(0xae, Cat({ UInt(0xd7, InNumber), UInt(0x73c5, InNumber), UInt(0x83, 2), Str(0x86, InCodecID), El(0xe1, Cat({ Float4(0xb5, 48000.0f), UInt(0x9f, 2) })) }));
	}

	static TArray<uint8> SubtitleTrack(uint64 InNumber)
	{
		return El(0xae, Cat({ UInt(0xd7, InNumber), UInt(0x73c5, InNumber), UInt(0x83, 0x11), Str(0x86, "S_TEXT/UTF8") }));
	}

	static TArray<uint8> File(const char* InDocType, const TArray<uint8>& InInfo, const TArray<uint8>& InTracks)
	{
		return Cat({ EBMLHeader(InDocType), El(0x18538067, Cat({ El(0x1549a966, InInfo), El(0x1654ae6b, InTracks) })) });
	}

	static FErrorDetail Parse(TSharedPtrTS<IParserMKV>& OutParser, const TArray<uint8>& InFile, IParserMKV::EParserFlags InFlags = IParserMKV::EParserFlags::ParseFlag_OnlyTracks)
	{
		FMKVMemoryReader Reader(InFile);
		OutParser = IParserMKV::CreateParser(nullptr);
		return OutParser->ParseHeader(&Reader, InFlags);
	}

	/** ID3v2 tag builder. Frame sizes are written sync-safe for version 4 and as plain 32 bit numbers for version 3. */
	static TArray<uint8> ID3Frame(uint8 InVersion, const char* InID, const TArray<uint8>& InPayload)
	{
		TArray<uint8> F(reinterpret_cast<const uint8*>(InID), 4);
		const uint32 N = (uint32)InPayload.Num();
		if (InVersion == 4)
		{
			F.Append({ uint8((N >> 21) & 0x7f), uint8((N >> 14) & 0x7f), uint8((N >> 7) & 0x7f), uint8(N & 0x7f) });
		}
		else
		{
			F.Append({ uint8(N >> 24), uint8(N >> 16), uint8(N >> 8), uint8(N) });
		}
		F.Append({ 0, 0 });
		F.Append(InPayload);
		return F;
	}
	static TArray<uint8> Latin1Text(const char* InText)
	{
		TArray<uint8> P;
		P.Add(0);
		P.Append(reinterpret_cast<const uint8*>(InText), FCStringAnsi::Strlen(InText));
		return P;
	}
	static TArray<uint8> ID3Tag(uint8 InVersion, uint8 InFlags, const TArray<uint8>& InFrames)
	{
		const uint32 N = (uint32)InFrames.Num();
		TArray<uint8> T = { 'I', 'D', '3', InVersion, 0, InFlags, uint8((N >> 21) & 0x7f), uint8((N >> 14) & 0x7f), uint8((N >> 7) & 0x7f), uint8(N & 0x7f) };
		T.Append(InFrames);
		return T;
	}
	static FString TagText(MPEG::FID3V2Metadata& InMeta, uint32 InTag)
	{
		MPEG::FID3V2Metadata::FItem Item;
		if (!InMeta.GetTag(Item, InTag) || Item.Value.GetType() != EVariantTypes::String)
		{
			return FString();
		}
		return Item.Value.GetValue<FString>();
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVHeaderDocTypeTest, "Media.Electra.Contract.MKVParser.EBMLHeaderAndDocType", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraMKVHeaderDocTypeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	TSharedPtrTS<IParserMKV> P;
	const TArray<uint8> Info = Float8(0x4489, 1000.0);
	const TArray<uint8> Tracks = AudioTrack(1, "A_OPUS");
	TestTrue(TEXT("webm doc type is accepted"), Parse(P, File("webm", Info, Tracks)).IsOK());
	TestTrue(TEXT("matroska doc type is accepted"), Parse(P, File("matroska", Info, Tracks)).IsOK());
	TestFalse(TEXT("Unknown doc type is rejected"), Parse(P, File("mkv3", Info, Tracks)).IsOK());
	TArray<uint8> NotEBML = File("webm", Info, Tracks);
	NotEBML[0] = 0x1b;
	TestFalse(TEXT("Missing EBML magic is rejected"), Parse(P, NotEBML).IsOK());
	TArray<uint8> ReadV2 = Cat({ EBMLHeader("webm", 2), El(0x18538067, Cat({ El(0x1549a966, Info), El(0x1654ae6b, Tracks) })) });
	TestFalse(TEXT("EBMLReadVersion 2 is rejected"), Parse(P, ReadV2).IsOK());
	TArray<uint8> Truncated = File("webm", Info, Tracks);
	Truncated.SetNum(20);
	TestFalse(TEXT("Truncated EBML header is rejected"), Parse(P, Truncated).IsOK());
	TestFalse(TEXT("File without Cues is rejected unless only tracks are requested"), Parse(P, File("webm", Info, Tracks), IParserMKV::EParserFlags::ParseFlag_Default).IsOK());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVInfoDurationTest, "Media.Electra.Contract.MKVParser.SegmentInfoDurationAndTimestampScale", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraMKVInfoDurationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	TSharedPtrTS<IParserMKV> P;
	const TArray<uint8> Tracks = AudioTrack(1, "A_OPUS");
	// No TimestampScale: the default of 1000000 ns applies (RFC 9559 5.1.2.1). Duration as 4 byte float.
	if (TestTrue(TEXT("Parse with default scale"), Parse(P, File("webm", Float4(0x4489, 2500.0f), Tracks)).IsOK()))
	{
		TestEqual(TEXT("Duration 2500 ticks of 1 ms"), P->GetDuration().GetAsMilliseconds(), (int64)2500);
	}
	// TimestampScale 100000 ns with an 8 byte float duration, plus an unknown element that must be skipped.
	const TArray<uint8> Info = Cat({ UInt(0x2ad7b1, 100000), El(0x7f7f, { 1, 2, 3 }), Float8(0x4489, 45000.0) });
	if (TestTrue(TEXT("Parse with explicit scale"), Parse(P, File("webm", Info, Tracks)).IsOK()))
	{
		TestEqual(TEXT("Duration 45000 ticks of 0.1 ms"), P->GetDuration().GetAsMilliseconds(), (int64)4500);
	}
	// A float element must be 0, 4 or 8 bytes long (RFC 8794 7.4).
	TestFalse(TEXT("2 byte float duration is rejected"), Parse(P, File("webm", El(0x4489, { 0x40, 0x00 }), Tracks)).IsOK());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTimestampScaleRangeTest, "Media.Electra.Contract.MKVParser.TimestampScaleOutOfRangeIsNotTruncated", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraMKVTimestampScaleRangeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	TSharedPtrTS<IParserMKV> P;
	const TArray<uint8> Tracks = AudioTrack(1, "A_OPUS");
	// 2^32 + 1000000 ns per tick does not fit the parser's 32 bit field. It must be rejected or used exactly,
	// never silently cut down to 1000000.
	const uint64 HugeScale = 0x100000000ULL + 1000000ULL;
	FErrorDetail Err = Parse(P, File("webm", Cat({ UInt(0x2ad7b1, HugeScale), Float8(0x4489, 4.0) }), Tracks));
	if (Err.IsOK())
	{
		TestEqual(TEXT("Accepted huge scale gives the exact duration"), P->GetDuration().GetAsMilliseconds(), (int64)((4.0 * (double)HugeScale) / 1.0e6));
	}
	// TimestampScale must not be 0 (RFC 9559 5.1.2.1).
	Err = Parse(P, File("webm", Cat({ El(0x2ad7b1, { 0 }), Float8(0x4489, 4.0) }), Tracks));
	if (Err.IsOK())
	{
		TestTrue(TEXT("Accepted zero scale must not give a zero duration"), P->GetDuration().GetAsMilliseconds() > 0);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksTest, "Media.Electra.Contract.MKVParser.TracksKeepSupportedCodecsOnly", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraMKVTracksTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	TSharedPtrTS<IParserMKV> P;
	const TArray<uint8> Tracks = Cat({ SubtitleTrack(1), AudioTrack(2, "A_MPEG/L3") });
	if (!TestTrue(TEXT("Header parses"), Parse(P, File("matroska", Float8(0x4489, 1000.0), Tracks)).IsOK()))
	{
		return false;
	}
	TestTrue(TEXT("PrepareTracks succeeds"), P->PrepareTracks().IsOK());
	if (!TestEqual(TEXT("Only the supported audio track is exposed"), P->GetNumberOfTracks(), 1))
	{
		return false;
	}
	const IParserMKV::ITrack* T = P->GetTrackByIndex(0);
	TestTrue(TEXT("Track is found by its track number"), T && P->GetTrackByTrackID(T->GetID()) == T);
	TestTrue(TEXT("Track is audio"), T && T->GetCodecTypeFormat().Type == FCodecTypeFormat::EType::Audio);
	TestNull(TEXT("Unsupported subtitle track is not exposed"), P->GetTrackByTrackID(1));

	TSharedPtrTS<IParserMKV> Empty;
	Parse(Empty, File("webm", Float8(0x4489, 1000.0), TArray<uint8>()));
	TestFalse(TEXT("PrepareTracks fails without any track"), Empty->PrepareTracks().IsOK());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGAudioFrameHeaderTest, "Media.Electra.Contract.MPEGAudio.FrameHeaderFields", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraMPEGAudioFrameHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::UtilsMPEG123;
	// MPEG-1 Layer III, 128 kbps, 44.1 kHz, joint stereo, no padding.
	const uint32 H1 = 0xfffb9064;
	TestTrue(TEXT("Sync is valid"), HasValidSync(H1));
	TestEqual(TEXT("MPEG-1"), GetVersion(H1), 1);
	TestEqual(TEXT("Layer III"), GetLayer(H1), 3);
	TestEqual(TEXT("128 kbps"), GetBitrate(H1), 128000);
	TestEqual(TEXT("44.1 kHz"), GetSamplingRate(H1), 44100);
	TestEqual(TEXT("Stereo"), GetChannelCount(H1), 2);
	TestEqual(TEXT("1152 samples"), GetSamplesPerFrame(H1), 1152);
	TestEqual(TEXT("144 * 128000 / 44100 = 417 bytes"), GetFrameSize(H1), 417);
	TestEqual(TEXT("Padding adds one byte"), GetFrameSize(H1 | 0x200), 418);
	TestEqual(TEXT("Forced padding overrides the header"), GetFrameSize(H1, 1), 418);
	// MPEG-2 Layer III, 64 kbps, 22.05 kHz, mono.
	const uint32 H2 = 0xfff380c0;
	TestEqual(TEXT("MPEG-2"), GetVersion(H2), 2);
	TestEqual(TEXT("MPEG-2 64 kbps"), GetBitrate(H2), 64000);
	TestEqual(TEXT("22.05 kHz"), GetSamplingRate(H2), 22050);
	TestEqual(TEXT("Mono"), GetChannelCount(H2), 1);
	TestEqual(TEXT("576 samples"), GetSamplesPerFrame(H2), 576);
	TestEqual(TEXT("72 * 64000 / 22050 = 208 bytes"), GetFrameSize(H2), 208);
	// MPEG-2.5 Layer III, 8 kbps, 8 kHz.
	const uint32 H25 = 0xffe31800;
	TestEqual(TEXT("MPEG-2.5"), GetVersion(H25), 3);
	TestEqual(TEXT("8 kHz"), GetSamplingRate(H25), 8000);
	TestEqual(TEXT("72 * 8000 / 8000 = 72 bytes"), GetFrameSize(H25), 72);
	// MPEG-1 Layer I, 32 kbps, 32 kHz: slots are 4 bytes.
	const uint32 HL1 = 0xffff1800;
	TestEqual(TEXT("Layer I"), GetLayer(HL1), 1);
	TestEqual(TEXT("384 samples"), GetSamplesPerFrame(HL1), 384);
	TestEqual(TEXT("(12 * 32000 / 32000) * 4 = 48 bytes"), GetFrameSize(HL1), 48);
	// Invalid and free format headers.
	TestEqual(TEXT("Bitrate index 15 is invalid"), GetBitrate(0xfffbf064), -1);
	TestEqual(TEXT("Sample rate index 3 is invalid"), GetSamplingRate(0xfffb9c64), -1);
	TestEqual(TEXT("Reserved version has no frame size"), GetFrameSize(0xffeb9064), 0);
	TestEqual(TEXT("Reserved layer has no frame size"), GetFrameSize(0xfff99064), 0);
	TestEqual(TEXT("Free format (bitrate index 0) has no frame size"), GetFrameSize(0xfffb0064), 0);
	TestFalse(TEXT("Broken sync is detected"), HasValidSync(0xff7b9064));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3V23TextTest, "Media.Electra.Contract.ID3.V23TextFramesAndDuration", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraID3V23TextTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	// TPE1 in UTF-16 with a little endian BOM, TALB with a big endian BOM.
	const TArray<uint8> Artist = { 1, 0xff, 0xfe, 'A', 0, 'b', 0 };
	const TArray<uint8> Album = { 1, 0xfe, 0xff, 0, 'X', 0, 'y', 0, 'z' };
	const TArray<uint8> Tag = ID3Tag(3, 0, Cat({ ID3Frame(3, "TIT2", Latin1Text("Song")), ID3Frame(3, "TPE1", Artist), ID3Frame(3, "TALB", Album), ID3Frame(3, "TLEN", Latin1Text("61500")), TArray<uint8>({ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }) }));
	MPEG::FID3V2Metadata Meta;
	TestTrue(TEXT("Tag parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
	TestEqual(TEXT("Latin-1 title"), TagText(Meta, Utils::Make4CC('T','I','T','2')), FString(TEXT("Song")));
	TestEqual(TEXT("UTF-16 LE artist"), TagText(Meta, Utils::Make4CC('T','P','E','1')), FString(TEXT("Ab")));
	TestEqual(TEXT("UTF-16 BE album"), TagText(Meta, Utils::Make4CC('T','A','L','B')), FString(TEXT("Xyz")));
	MPEG::FID3V2Metadata::FItem Len;
	TestTrue(TEXT("TLEN becomes a timespan"), Meta.GetTag(Len, Utils::Make4CC('T','L','E','N')) && Len.Value.GetType() == EVariantTypes::Timespan && Len.Value.GetValue<FTimespan>() == FTimespan::FromMilliseconds(61500.0));

	// Header checks.
	MPEG::FID3V2Metadata Bad;
	TArray<uint8> BigSize = Tag;
	BigSize[9] = 0x7f;
	TestFalse(TEXT("Tag size larger than the data is rejected"), Bad.Parse(BigSize.GetData(), BigSize.Num()));
	TArray<uint8> NotSyncSafe = Tag;
	NotSyncSafe[8] = 0x80;
	TestFalse(TEXT("Size byte with the high bit set is rejected"), Bad.Parse(NotSyncSafe.GetData(), NotSyncSafe.Num()));
	TArray<uint8> NoMagic = Tag;
	NoMagic[0] = 'J';
	TestFalse(TEXT("Missing ID3 magic is rejected"), Bad.Parse(NoMagic.GetData(), NoMagic.Num()));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3V24Utf8Test, "Media.Electra.Contract.ID3.V24Utf8TextIsRead", ElectraMKVAndMPEGAudioTests::TestFlags)
bool FElectraID3V24Utf8Test::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVAndMPEGAudioTests;
	// ID3v2.4 section 4.2: text encoding $03 is UTF-8. "Caf" + U+00E9.
	const TArray<uint8> Title = { 3, 'C', 'a', 'f', 0xc3, 0xa9 };
	const TArray<uint8> Tag = ID3Tag(4, 0, Cat({ ID3Frame(4, "TIT2", Title), TArray<uint8>({ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }) }));
	MPEG::FID3V2Metadata Meta;
	Meta.Parse(Tag.GetData(), Tag.Num());
	TestEqual(TEXT("UTF-8 title"), TagText(Meta, Utils::Make4CC('T','I','T','2')), FString(TEXT("Caf\u00e9")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
