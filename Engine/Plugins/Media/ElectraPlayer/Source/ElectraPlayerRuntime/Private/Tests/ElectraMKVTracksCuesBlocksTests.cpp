// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Demuxer/ParserMKV.h"
#include "BufferedDataReader.h"
#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "CodecTypeFormat.h"
#include "Utilities/Utilities.h"
#include "HTTP/HTTPManager.h"
#include "Player/Manifest.h"
#include "Player/mkv/ManifestMKV.h"
#include "Player/mkv/StreamReaderMKV.h"

/*
	Tests for the Matroska/WebM parser (RFC 8794 EBML, RFC 9559 Matroska): track entries and their codec mapping,
	Cues and the cue iterator used for seeking, the cluster parser (SimpleBlock, BlockGroup, lacing, content encodings)
	and the internal MKV manifest built from the parsed tracks. All file bytes are built in code; nothing is decoded.
*/

namespace ElectraMKVTracksCuesBlocksTests
{
	using namespace Electra;

	static constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Data reader over an in-memory byte array. The read offset is the end of the last read. */
	class FMemReader : public IGenericDataReader
	{
	public:
		explicit FMemReader(const TArray<uint8>& InData) : Data(InData) {}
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

	/** EBML element builders. Sizes below 127 use a one byte size, larger ones an eight byte size. */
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
	static TArray<uint8> Bytes(int32 InNum, uint8 InFirst)
	{
		TArray<uint8> B;
		for(int32 i=0; i<InNum; ++i)
		{
			B.Add(uint8(InFirst + i));
		}
		return B;
	}

	// Element IDs from RFC 9559.
	static const uint32 kSegment = 0x18538067;
	static const uint32 kSeekHead = 0x114d9b74;
	static const uint32 kInfo = 0x1549a966;
	static const uint32 kTracks = 0x1654ae6b;
	static const uint32 kCues = 0x1c53bb6b;
	static const uint32 kCluster = 0x1f43b675;
	static const uint32 kTags = 0x1254c367;
	static const uint32 kChapters = 0x1043a770;

	static TArray<uint8> EBMLHeader()
	{
		return El(0x1a45dfa3, Cat({ UInt(0x4286, 1), UInt(0x42f7, 1), UInt(0x42f2, 4), UInt(0x42f3, 8), Str(0x4282, "webm"), UInt(0x4287, 4), UInt(0x4285, 2) }));
	}
	static TArray<uint8> Info(double InDurationTicks, uint64 InTimestampScale = 0)
	{
		return El(kInfo, Cat({ InTimestampScale ? UInt(0x2ad7b1, InTimestampScale) : TArray<uint8>(), Float8(0x4489, InDurationTicks) }));
	}

	/** Track entry with the common fields plus any extra child elements. */
	static TArray<uint8> Track(uint64 InNumber, uint64 InType, const char* InCodecID, const TArray<uint8>& InExtra)
	{
		return El(0xae, Cat({ UInt(0xd7, InNumber), UInt(0x73c5, 0x1000 + InNumber), UInt(0x83, InType), Str(0x86, InCodecID), InExtra }));
	}
	static TArray<uint8> VideoElement(uint32 InWidth, uint32 InHeight, const TArray<uint8>& InExtra = TArray<uint8>())
	{
		return El(0xe0, Cat({ UInt(0xb0, InWidth), UInt(0xba, InHeight), UInt(0x54b0, InWidth), UInt(0x54ba, InHeight), InExtra }));
	}
	static TArray<uint8> AudioElement(float InRate, uint32 InChannels)
	{
		return El(0xe1, Cat({ Float4(0xb5, InRate), UInt(0x9f, InChannels) }));
	}
	/** VP8 video track; VP8 needs no codec private data. */
	static TArray<uint8> VP8Track(uint64 InNumber, uint64 InDefaultDurationNs = 40000000, const TArray<uint8>& InExtra = TArray<uint8>())
	{
		return Track(InNumber, 1, "V_VP8", Cat({ InDefaultDurationNs ? UInt(0x23e383, InDefaultDurationNs) : TArray<uint8>(), VideoElement(640, 360), InExtra }));
	}
	/** MPEG audio layer 3 track with a 24 ms default duration (1152 samples at 48 kHz). */
	static TArray<uint8> MP3Track(uint64 InNumber, const TArray<uint8>& InExtra = TArray<uint8>())
	{
		return Track(InNumber, 2, "A_MPEG/L3", Cat({ UInt(0x23e383, 24000000), AudioElement(48000.0f, 2), InExtra }));
	}

	/** Builds EBML header + Segment. Returns the absolute offset of the first byte of the Segment payload. */
	static int64 MakeFile(TArray<uint8>& OutFile, const TArray<uint8>& InSegmentPayload)
	{
		OutFile = Cat({ EBMLHeader(), El(kSegment, InSegmentPayload) });
		return OutFile.Num() - InSegmentPayload.Num();
	}

	static FErrorDetail ParseFile(TSharedPtrTS<IParserMKV>& OutParser, const TArray<uint8>& InFile, IParserMKV::EParserFlags InFlags)
	{
		FMemReader Reader(InFile);
		OutParser = IParserMKV::CreateParser(nullptr);
		return OutParser->ParseHeader(&Reader, InFlags);
	}

	/** Parses Info + Tracks only and prepares the tracks. */
	static TSharedPtrTS<IParserMKV> ParseTracks(FAutomationTestBase& InTest, const TArray<uint8>& InTracks, double InDurationTicks = 10000.0, uint64 InTimestampScale = 0)
	{
		TArray<uint8> File;
		MakeFile(File, Cat({ Info(InDurationTicks, InTimestampScale), El(kTracks, InTracks) }));
		TSharedPtrTS<IParserMKV> P;
		if (!InTest.TestTrue(TEXT("Header parses"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_OnlyTracks).IsOK()))
		{
			return nullptr;
		}
		if (!InTest.TestTrue(TEXT("PrepareTracks succeeds"), P->PrepareTracks().IsOK()))
		{
			return nullptr;
		}
		return P;
	}

	static const FCodecTypeFormat::FVideo* VideoOf(const IParserMKV::ITrack* InTrack)
	{
		return InTrack && InTrack->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FVideo>() ? &InTrack->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FVideo>() : nullptr;
	}
	static const FCodecTypeFormat::FAudio* AudioOf(const IParserMKV::ITrack* InTrack)
	{
		return InTrack && InTrack->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FAudio>() ? &InTrack->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FAudio>() : nullptr;
	}

	/** SimpleBlock / Block payload: track number, relative timestamp, flags, then the rest (lacing header and data). */
	static TArray<uint8> BlockPayload(uint8 InTrack, int16 InRelTime, uint8 InFlags, const TArray<uint8>& InRest)
	{
		TArray<uint8> P = { uint8(0x80 | InTrack), uint8(uint16(InRelTime) >> 8), uint8(uint16(InRelTime) & 0xff), InFlags };
		P.Append(InRest);
		return P;
	}
	static TArray<uint8> SimpleBlock(uint8 InTrack, int16 InRelTime, bool bInKey, const TArray<uint8>& InData)
	{
		return El(0xa3, BlockPayload(InTrack, InRelTime, bInKey ? 0x80 : 0x00, InData));
	}
	static TArray<uint8> Cluster(uint64 InTimestamp, const TArray<uint8>& InBlocks)
	{
		return El(kCluster, Cat({ UInt(0xe7, InTimestamp), InBlocks }));
	}

	struct FFrame
	{
		uint64 TrackID = 0;
		int64 PTSms = 0;
		int64 DTSms = 0;
		int64 DurationMs = 0;
		bool bIsKeyFrame = false;
		TArray<uint8> Data;
		TMap<uint64, TArray<uint8>> Additions;
	};
	struct FClusterRun
	{
		TArray<FFrame> Frames;
		int32 NumSkips = 0;
		int32 NumPrepends = 0;
		IParserMKV::IClusterParser::EParseAction Final = IParserMKV::IClusterParser::EParseAction::Failure;
		FErrorDetail Error;
	};

	/** Drives the cluster parser the way the stream reader does: reads or skips exactly what it asks for. */
	static FClusterRun RunClusters(const TSharedPtrTS<IParserMKV>& InParser, const TArray<uint8>& InClusterBytes, const TArray<uint64>& InTrackIDs)
	{
		using EAction = IParserMKV::IClusterParser::EParseAction;
		FClusterRun R;
		FMemReader Reader(InClusterBytes);
		TSharedPtrTS<IParserMKV::IClusterParser> CP = InParser->CreateClusterParser(&Reader, InTrackIDs, IParserMKV::EClusterParseFlags::ClusterParseFlag_Default);
		FFrame Cur;
		// The loop limit only protects the test from a parser that never ends.
		for(int32 Guard=0; Guard<1000; ++Guard)
		{
			const EAction Action = CP->NextParseAction();
			if (Action == EAction::SkipOver)
			{
				const int64 Num = static_cast<const IParserMKV::IClusterParser::IActionSkipOver*>(CP->GetAction())->GetNumBytesToSkip();
				Reader.ReadData(nullptr, Num, Reader.GetCurrentOffset());
				++R.NumSkips;
			}
			else if (Action == EAction::PrependData)
			{
				Cur.Data.Append(static_cast<const IParserMKV::IClusterParser::IActionPrependData*>(CP->GetAction())->GetPrependData());
				++R.NumPrepends;
			}
			else if (Action == EAction::ReadFrameData)
			{
				const int64 Num = static_cast<const IParserMKV::IClusterParser::IActionReadFrameData*>(CP->GetAction())->GetNumBytesToRead();
				TArray<uint8> Buf;
				Buf.SetNumZeroed((int32)FMath::Max<int64>(Num, 0));
				Reader.ReadData(Buf.GetData(), Num, Reader.GetCurrentOffset());
				Cur.Data.Append(Buf);
			}
			else if (Action == EAction::FrameDone)
			{
				const IParserMKV::IClusterParser::IActionFrameDone* Done = static_cast<const IParserMKV::IClusterParser::IActionFrameDone*>(CP->GetAction());
				Cur.TrackID = Done->GetTrackID();
				Cur.PTSms = Done->GetPTS().GetAsMilliseconds();
				Cur.DTSms = Done->GetDTS().GetAsMilliseconds();
				Cur.DurationMs = Done->GetDuration().GetAsMilliseconds();
				Cur.bIsKeyFrame = Done->IsKeyFrame();
				Cur.Additions = Done->GetBlockAdditionalData();
				R.Frames.Add(MoveTemp(Cur));
				Cur = FFrame();
			}
			else if (Action == EAction::EndOfData || Action == EAction::Failure || Action == EAction::DecryptData)
			{
				R.Final = Action;
				R.Error = CP->GetLastError();
				break;
			}
		}
		return R;
	}

	/** Cue point with one CueTrackPositions entry. */
	static TArray<uint8> CuePoint(uint64 InTime, uint64 InTrack, uint64 InClusterPos)
	{
		return El(0xbb, Cat({ UInt(0xb3, InTime), El(0xb7, Cat({ UInt(0xf7, InTrack), UInt(0xf1, InClusterPos), UInt(0x5378, 1) })) }));
	}

	static FTimeValue Ms(int64 InMs)
	{
		return FTimeValue().SetFromMilliseconds(InMs);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksVP9Test, "Media.Electra.Contract.MKVTracks.VP9CodecPrivateBecomesVPCCWithFrameRateAndSize", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksVP9Test::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// WebM VP9 CodecPrivate feature list: profile (id 1) 2, level (id 2) 31, bit depth (id 3) 10, chroma subsampling (id 4) 1,
	// plus an unknown feature id 9 that must be skipped by its length.
	const TArray<uint8> FeatureList = { 1, 1, 2, 2, 1, 31, 9, 2, 0xaa, 0xbb, 3, 1, 10, 4, 1, 1 };
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Track(1, 1, "V_VP9", Cat({ UInt(0x23e383, 40000000), El(0x63a2, FeatureList), VideoElement(1280, 720) })));
	if (!P.IsValid() || !TestEqual(TEXT("One track"), P->GetNumberOfTracks(), 1))
	{
		return false;
	}
	const IParserMKV::ITrack* T = P->GetTrackByIndex(0);
	const FCodecTypeFormat& Ctf = T->GetCodecTypeFormat();
	TestEqual(TEXT("FourCC is vp09"), Ctf.FourCC, Utils::Make4CC('v','p','0','9'));
	if (TestTrue(TEXT("DCR is an 8 byte vpcC payload"), Ctf.DCR.Num() >= 6))
	{
		TestEqual(TEXT("vpcC profile"), (int32)Ctf.DCR[0], 2);
		TestEqual(TEXT("vpcC level"), (int32)Ctf.DCR[1], 31);
		TestEqual(TEXT("vpcC bit depth, chroma subsampling, range"), (int32)Ctf.DCR[2], (10 << 4) | (1 << 1));
		TestEqual(TEXT("vpcC default primaries"), (int32)Ctf.DCR[3], 1);
	}
	const FCodecTypeFormat::FVideo* V = VideoOf(T);
	if (TestNotNull(TEXT("Video properties"), V))
	{
		TestEqual(TEXT("Width from DisplayWidth"), V->Width, 1280u);
		TestEqual(TEXT("Height from DisplayHeight"), V->Height, 720u);
		TestEqual(TEXT("Bit depth from CodecPrivate"), V->BitDepth, 10u);
		TestEqual(TEXT("Frame rate numerator"), V->FrameRate.Numerator, 1000000000);
		TestEqual(TEXT("Frame rate denominator is DefaultDuration"), V->FrameRate.Denominator, 40000000);
	}

	// A truncated or malformed feature entry (length byte not 1) makes the track unusable instead of being guessed.
	const TArray<uint8> BadLength = { 1, 2, 0, 0 };
	TArray<uint8> File;
	MakeFile(File, Cat({ Info(1000.0), El(kTracks, Track(1, 1, "V_VP9", Cat({ El(0x63a2, BadLength), VideoElement(320, 240) }))) }));
	TSharedPtrTS<IParserMKV> Bad;
	ParseFile(Bad, File, IParserMKV::EParserFlags::ParseFlag_OnlyTracks);
	Bad->PrepareTracks();
	TestEqual(TEXT("VP9 track with a bad feature length is not exposed"), Bad->GetNumberOfTracks(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksColourTest, "Media.Electra.Contract.MKVTracks.ColourElementBecomesColrClliMdcvBoxes", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksColourTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// Colour: BT.2020 primaries (9), PQ transfer (16), BT.2020 NCL matrix (9), full range (2), 10 bits, MaxCLL 1000, MaxFALL 400,
	// mastering metadata with max luminance 1000 and min luminance 0.01.
	const TArray<uint8> Mastering = El(0x55d0, Cat({ Float4(0x55d1, 0.708f), Float4(0x55d2, 0.292f), Float4(0x55d3, 0.170f), Float4(0x55d4, 0.797f),
		Float4(0x55d5, 0.131f), Float4(0x55d6, 0.046f), Float4(0x55d7, 0.3127f), Float4(0x55d8, 0.3290f), Float4(0x55d9, 1000.0f), Float4(0x55da, 0.01f) }));
	const TArray<uint8> Colour = El(0x55b0, Cat({ UInt(0x55b1, 9), UInt(0x55b2, 10), UInt(0x55b9, 2), UInt(0x55ba, 16), UInt(0x55bb, 9), UInt(0x55bc, 1000), UInt(0x55bd, 400), Mastering }));
	// VP8 without DefaultDuration and with AlphaMode 1.
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Track(1, 1, "V_VP8", VideoElement(640, 480, Cat({ UInt(0x53c0, 1), Colour }))));
	if (!P.IsValid() || !TestEqual(TEXT("One track"), P->GetNumberOfTracks(), 1))
	{
		return false;
	}
	const IParserMKV::ITrack* T = P->GetTrackByIndex(0);
	const FCodecTypeFormat& Ctf = T->GetCodecTypeFormat();
	TestEqual(TEXT("FourCC is vp08"), Ctf.FourCC, Utils::Make4CC('v','p','0','8'));
	TestTrue(TEXT("colr box is added"), Ctf.ExtraBoxes.Contains(Utils::Make4CC('c','o','l','r')));
	TestTrue(TEXT("clli box is added when MaxCLL and MaxFALL are set"), Ctf.ExtraBoxes.Contains(Utils::Make4CC('c','l','l','i')));
	TestTrue(TEXT("mdcv box is added for mastering metadata"), Ctf.ExtraBoxes.Contains(Utils::Make4CC('m','d','c','v')));
	const FCodecTypeFormat::FVideo* V = VideoOf(T);
	if (TestNotNull(TEXT("Video properties"), V))
	{
		TestTrue(TEXT("Colour info is set"), V->OptColorInfo.IsSet());
		if (V->OptColorInfo.IsSet())
		{
			TestEqual(TEXT("Primaries"), (int32)V->OptColorInfo.GetValue().colourPrimaries, 9);
			TestEqual(TEXT("Transfer"), (int32)V->OptColorInfo.GetValue().transferCharacteristics, 16);
			TestEqual(TEXT("Matrix"), (int32)V->OptColorInfo.GetValue().matrixCoefficients, 9);
			TestEqual(TEXT("Range 2 means full range"), (int32)V->OptColorInfo.GetValue().videoFullRangeFlag, 1);
		}
		TestTrue(TEXT("AlphaMode 1 sets alpha info"), V->OptAlphaInfo.IsSet());
		TestEqual(TEXT("Bit depth from Colour"), V->BitDepth, 10u);
		TestEqual(TEXT("Missing DefaultDuration assumes 30 fps"), V->FrameRate.Denominator, 33333333);
	}
	if (TestTrue(TEXT("vpcC is 8 bytes"), Ctf.DCR.Num() >= 6))
	{
		TestEqual(TEXT("vpcC takes the Colour primaries"), (int32)Ctf.DCR[3], 9);
		TestEqual(TEXT("vpcC takes the Colour transfer"), (int32)Ctf.DCR[4], 16);
		TestEqual(TEXT("vpcC full range bit"), (int32)(Ctf.DCR[2] & 1), 1);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksRequiredPrivateTest, "Media.Electra.Contract.MKVTracks.CodecsThatNeedCodecPrivateAreDroppedWithoutIt", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksRequiredPrivateTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// AVC, HEVC and AV1 need their decoder configuration record in CodecPrivate; AAC needs an AudioSpecificConfig;
	// Opus needs an OpusHead; FLAC needs the fLaC header. Unknown codec IDs are not exposed. Only the MP3 track survives.
	const TArray<uint8> Tracks = Cat({
		Track(1, 1, "V_MPEG4/ISO/AVC", VideoElement(320, 240)),
		Track(2, 1, "V_MPEGH/ISO/HEVC", VideoElement(320, 240)),
		Track(3, 1, "V_AV1", VideoElement(320, 240)),
		Track(4, 2, "A_AAC", Cat({ UInt(0x23e383, 21333333), AudioElement(48000.0f, 2) })),
		Track(5, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, { 'O','p','u','s','T','a','g','s', 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0 }), AudioElement(48000.0f, 2) })),
		Track(6, 2, "A_FLAC", Cat({ UInt(0x23e383, 20000000), El(0x63a2, { 'f','L','a','X' }), AudioElement(48000.0f, 2) })),
		Track(7, 2, "A_VORBIS", Cat({ UInt(0x23e383, 20000000), AudioElement(48000.0f, 2) })),
		MP3Track(8) });
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Tracks);
	if (!P.IsValid())
	{
		return false;
	}
	TestEqual(TEXT("Only the MP3 track is exposed"), P->GetNumberOfTracks(), 1);
	TestNotNull(TEXT("MP3 track 8 is found"), P->GetTrackByTrackID(8));
	for(uint64 Id=1; Id<=7; ++Id)
	{
		TestNull(*FString::Printf(TEXT("Track %d is not exposed"), (int32)Id), P->GetTrackByTrackID(Id));
	}
	TestNull(TEXT("Index past the end gives null"), P->GetTrackByIndex(1));
	TestNull(TEXT("Negative index gives null"), P->GetTrackByIndex(-1));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksAudioCodecsTest, "Media.Electra.Contract.MKVTracks.AudioCodecIDsMapToFourCCAndConfig", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksAudioCodecsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// OpusHead (RFC 7845 5.1): version 1, 2 channels, pre-skip 312, 48000 Hz, gain 0, mapping family 0. Values little endian.
	const TArray<uint8> OpusHead = { 'O','p','u','s','H','e','a','d', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0x00, 0x00, 0x00, 0x00, 0x00 };
	// AudioSpecificConfig for AAC-LC, 44.1 kHz, stereo.
	const TArray<uint8> ASC = { 0x12, 0x10 };
	const TArray<uint8> Tracks = Cat({
		Track(1, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, OpusHead), AudioElement(48000.0f, 2) })),
		Track(2, 2, "A_AAC", Cat({ UInt(0x23e383, 23219954), El(0x63a2, ASC), AudioElement(44100.0f, 2) })),
		Track(3, 2, "A_MPEG/L2", Cat({ UInt(0x23e383, 24000000), AudioElement(48000.0f, 1) })),
		MP3Track(4) });
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Tracks);
	if (!P.IsValid() || !TestEqual(TEXT("All four tracks are exposed"), P->GetNumberOfTracks(), 4))
	{
		return false;
	}
	const IParserMKV::ITrack* Opus = P->GetTrackByTrackID(1);
	if (TestNotNull(TEXT("Opus track"), Opus))
	{
		const FCodecTypeFormat& C = Opus->GetCodecTypeFormat();
		TestEqual(TEXT("Opus FourCC"), C.FourCC, Utils::Make4CC('O','p','u','s'));
		// The dOps box (ISO Opus mapping) has version 0 and big endian fields.
		if (TestEqual(TEXT("dOps payload is the OpusHead without the magic"), C.DCR.Num(), 11))
		{
			TestEqual(TEXT("dOps version 0"), (int32)C.DCR[0], 0);
			TestEqual(TEXT("dOps channels"), (int32)C.DCR[1], 2);
			TestEqual(TEXT("dOps pre-skip big endian"), (int32)((C.DCR[2] << 8) | C.DCR[3]), 312);
			TestEqual(TEXT("dOps sample rate big endian"), (int32)((C.DCR[4] << 24) | (C.DCR[5] << 16) | (C.DCR[6] << 8) | C.DCR[7]), 48000);
		}
		TestEqual(TEXT("Opus is audio"), C.Type, FCodecTypeFormat::EType::Audio);
	}
	const IParserMKV::ITrack* Aac = P->GetTrackByTrackID(2);
	if (TestNotNull(TEXT("AAC track"), Aac))
	{
		const FCodecTypeFormat& C = Aac->GetCodecTypeFormat();
		TestEqual(TEXT("AAC FourCC"), C.FourCC, Utils::Make4CC('m','p','4','a'));
		TestTrue(TEXT("AAC has decoder configuration data"), C.DCR.Num() > 0);
		const FCodecTypeFormat::FAudio* A = AudioOf(Aac);
		if (TestNotNull(TEXT("AAC audio properties"), A))
		{
			TestEqual(TEXT("AAC sample rate"), A->SampleRate, 44100u);
			TestEqual(TEXT("AAC channels"), A->NumChannels, 2u);
		}
	}
	const IParserMKV::ITrack* L2 = P->GetTrackByTrackID(3);
	const IParserMKV::ITrack* L3 = P->GetTrackByTrackID(4);
	if (TestNotNull(TEXT("Layer 2 track"), L2) && TestNotNull(TEXT("Layer 3 track"), L3))
	{
		TestEqual(TEXT("MPEG audio FourCC"), L2->GetCodecTypeFormat().FourCC, Utils::Make4CC('m','p','g','a'));
		// RFC 6381 / ISO 14496-3 audio object types: 33 is Layer 2, 34 is Layer 3.
		TestEqual(TEXT("Layer 2 codec string"), L2->GetCodecTypeFormat().RFC6381, FString(TEXT("mp4a.40.33")));
		TestEqual(TEXT("Layer 3 codec string"), L3->GetCodecTypeFormat().RFC6381, FString(TEXT("mp4a.40.34")));
		const FCodecTypeFormat::FAudio* A = AudioOf(L2);
		if (TestNotNull(TEXT("Layer 2 audio properties"), A))
		{
			TestEqual(TEXT("Channels from the Audio element"), A->NumChannels, 1u);
			TestEqual(TEXT("Sample rate from the Audio element"), A->SampleRate, 48000u);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksOpusHeadChecksTest, "Media.Electra.Contract.MKVTracks.OpusHeadVersionAndMappingFamilyAreChecked", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksOpusHeadChecksTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	auto Head = [](uint8 InVersion, uint8 InMapping, int32 InLen) -> TArray<uint8>
	{
		TArray<uint8> H = { 'O','p','u','s','H','e','a','d', InVersion, 2, 0x38, 0x01, 0x80, 0xbb, 0x00, 0x00, 0x00, 0x00, InMapping };
		H.SetNum(InLen);
		return H;
	};
	const TArray<uint8> Tracks = Cat({
		Track(1, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, Head(1, 2, 19)), AudioElement(48000.0f, 2) })),		// mapping family 2 is not allowed
		Track(2, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, Head(16, 0, 19)), AudioElement(48000.0f, 2) })),	// incompatible major version
		Track(3, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, Head(1, 0, 18)), AudioElement(48000.0f, 2) })),		// too short
		Track(4, 2, "A_OPUS", Cat({ UInt(0x23e383, 20000000), El(0x63a2, Head(1, 0, 19)), AudioElement(48000.0f, 2) })) });	// valid
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Tracks);
	if (!P.IsValid())
	{
		return false;
	}
	TestEqual(TEXT("Only the valid Opus track is exposed"), P->GetNumberOfTracks(), 1);
	TestNotNull(TEXT("Valid track 4"), P->GetTrackByTrackID(4));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksLanguageNameTest, "Media.Electra.Contract.MKVTracks.LanguageAndNameAreReported", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksLanguageNameTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	const TArray<uint8> Tracks = Cat({
		MP3Track(1, Cat({ Str(0x22b59c, "ger"), Str(0x536e, "Kommentar"), UInt(0x88, 0), UInt(0x55aa, 1) })),
		MP3Track(2) });
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Tracks);
	if (!P.IsValid() || !TestEqual(TEXT("Two tracks"), P->GetNumberOfTracks(), 2))
	{
		return false;
	}
	const IParserMKV::ITrack* T1 = P->GetTrackByTrackID(1);
	const IParserMKV::ITrack* T2 = P->GetTrackByTrackID(2);
	TestEqual(TEXT("Language element is reported"), T1->GetLanguage(), FString(TEXT("ger")));
	TestEqual(TEXT("Name element is reported"), T1->GetName(), FString(TEXT("Kommentar")));
	// RFC 9559 5.1.4.1.17: Language defaults to "eng".
	TestEqual(TEXT("Missing Language defaults to eng"), T2->GetLanguage(), FString(TEXT("eng")));
	TestTrue(TEXT("Missing Name is empty"), T2->GetName().IsEmpty());
	TestTrue(TEXT("Track 1 is first by index"), P->GetTrackByIndex(0) == T1);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksContentEncodingTest, "Media.Electra.Contract.MKVTracks.ContentEncodingsOnlyHeaderStrippingAndAESAreAccepted", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksContentEncodingTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	auto Encoding = [](uint64 InScope, uint64 InType, const TArray<uint8>& InBody) -> TArray<uint8>
	{
		return El(0x6d80, El(0x6240, Cat({ UInt(0x5031, 0), UInt(0x5032, InScope), UInt(0x5033, InType), InBody })));
	};
	auto Compression = [](uint64 InAlgo) -> TArray<uint8>
	{
		return El(0x5034, Cat({ UInt(0x4254, InAlgo), El(0x4255, { 0xff, 0xfb }) }));
	};
	auto Encryption = [](uint64 InAlgo, uint64 InCipherMode) -> TArray<uint8>
	{
		return El(0x5035, Cat({ UInt(0x47e1, InAlgo), El(0x47e2, Bytes(16, 0x10)), El(0x47e7, UInt(0x47e8, InCipherMode)) }));
	};
	struct FCase
	{
		const TCHAR* What;
		TArray<uint8> Enc;
		bool bAccepted;
	};
	const FCase Cases[] = {
		{ TEXT("Header stripping (algo 3)"), Encoding(1, 0, Compression(3)), true },
		{ TEXT("zlib compression (algo 0)"), Encoding(1, 0, Compression(0)), false },
		{ TEXT("Scope other than all frames"), Encoding(2, 0, Compression(3)), false },
		{ TEXT("Encoding type 2"), Encoding(1, 2, Compression(3)), false },
		{ TEXT("AES-CTR encryption"), Encoding(1, 1, Encryption(5, 1)), true },
		{ TEXT("AES-CBC encryption"), Encoding(1, 1, Encryption(5, 2)), true },
		{ TEXT("AES with unknown cipher mode"), Encoding(1, 1, Encryption(5, 3)), false },
		{ TEXT("DES encryption (algo 1)"), Encoding(1, 1, Encryption(1, 1)), false },
	};
	for(const FCase& C : Cases)
	{
		TArray<uint8> File;
		MakeFile(File, Cat({ Info(1000.0), El(kTracks, MP3Track(1, C.Enc)) }));
		TSharedPtrTS<IParserMKV> P;
		if (!TestTrue(FString::Printf(TEXT("%s: header parses"), C.What), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_OnlyTracks).IsOK()))
		{
			continue;
		}
		TestEqual(FString::Printf(TEXT("%s: accepted"), C.What), P->PrepareTracks().IsOK(), C.bAccepted);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVTracksLevel1Test, "Media.Electra.Contract.MKVTracks.SeekHeadLoadsCuesAfterClusterAndSkipsTagsChapters", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVTracksLevel1Test::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// Layout: SeekHead, Void, Info, Tags, Chapters, Tracks, Cluster, Cues. The Cues come after the first Cluster and can only
	// be found through the SeekHead (RFC 9559 6.3). SeekPosition is relative to the Segment payload start.
	const TArray<uint8> InfoEl = Info(4000.0);
	const TArray<uint8> TagsEl = El(kTags, El(0x7373, Cat({ El(0x63c0, UInt(0x68ca, 50)), El(0x67c8, Cat({ Str(0x45a3, "TITLE"), Str(0x4487, "Test") })) })));
	const TArray<uint8> ChaptersEl = El(kChapters, El(0x45b9, El(0xb6, Cat({ UInt(0x73c4, 1), UInt(0x91, 0) }))));
	const TArray<uint8> VoidEl = El(0xec, Bytes(10, 0));
	const TArray<uint8> TracksEl = El(kTracks, VP8Track(1));
	const TArray<uint8> ClusterEl = Cluster(0, SimpleBlock(1, 0, true, Bytes(8, 1)));
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(0, 1, 0), CuePoint(2000, 1, 0) }));
	// The SeekHead has a fixed size: 2 entries with 4 byte IDs and 8 byte positions.
	auto Seek = [](uint32 InID, uint64 InPos) -> TArray<uint8>
	{
		TArray<uint8> Pos;
		for(int32 Shift=56; Shift>=0; Shift-=8)
		{
			Pos.Add(uint8(InPos >> Shift));
		}
		return El(0x4dbb, Cat({ El(0x53ab, { uint8(InID >> 24), uint8(InID >> 16), uint8(InID >> 8), uint8(InID) }), El(0x53ac, Pos) }));
	};
	const int32 SeekHeadSize = El(kSeekHead, Cat({ Seek(kInfo, 0), Seek(kCues, 0) })).Num();
	const uint64 InfoPos = SeekHeadSize + VoidEl.Num();
	const uint64 CuesPos = InfoPos + InfoEl.Num() + TagsEl.Num() + ChaptersEl.Num() + TracksEl.Num() + ClusterEl.Num();
	const TArray<uint8> SeekHeadEl = El(kSeekHead, Cat({ Seek(kInfo, InfoPos), Seek(kCues, CuesPos) }));
	TArray<uint8> File;
	const int64 SegData = MakeFile(File, Cat({ SeekHeadEl, VoidEl, InfoEl, TagsEl, ChaptersEl, TracksEl, ClusterEl, CuesEl }));

	TSharedPtrTS<IParserMKV> P;
	FErrorDetail Err = ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default);
	if (!TestTrue(TEXT("Full parse finds the Cues through the SeekHead"), Err.IsOK()))
	{
		AddInfo(Err.GetMessage());
		return false;
	}
	TestEqual(TEXT("Duration"), P->GetDuration().GetAsMilliseconds(), (int64)4000);
	if (!TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()) || !TestEqual(TEXT("One track"), P->GetNumberOfTracks(), 1))
	{
		return false;
	}
	TUniquePtr<IParserMKV::ICueIterator> It(P->GetTrackByIndex(0)->CreateCueIterator());
	if (TestTrue(TEXT("First cue found"), It->StartAtFirst() == UEMEDIA_ERROR_OK))
	{
		const int64 ClusterAbs = SegData + (int64)(InfoPos + InfoEl.Num() + TagsEl.Num() + ChaptersEl.Num() + TracksEl.Num());
		TestEqual(TEXT("CueClusterPosition 0 points at the Segment payload start"), It->GetClusterFileOffset(), SegData);
		TestTrue(TEXT("Cluster offset is inside the file"), ClusterAbs < File.Num());
	}

	// With only the tracks requested the Cues are not loaded.
	TSharedPtrTS<IParserMKV> P2;
	TestTrue(TEXT("Tracks-only parse succeeds"), ParseFile(P2, File, IParserMKV::EParserFlags::ParseFlag_OnlyTracks).IsOK());
	P2->PrepareTracks();
	if (TestEqual(TEXT("Tracks-only parse has the track"), P2->GetNumberOfTracks(), 1))
	{
		TUniquePtr<IParserMKV::ICueIterator> It2(P2->GetTrackByIndex(0)->CreateCueIterator());
		TestTrue(TEXT("No Cues loaded in tracks-only mode"), It2->StartAtFirst() == UEMEDIA_ERROR_END_OF_STREAM);
		TestTrue(TEXT("Iterator without a cue is at EOS"), It2->IsAtEOS());
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesIterateTest, "Media.Electra.Contract.MKVCues.IteratorWalksOwnTrackCuesWithClusterSizeAndDuration", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesIterateTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// Cues for track 1 at 0, 2000 and 4000 ms, plus a cue at 3000 ms that only names track 9. Duration 6000 ms.
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(0, 1, 100), CuePoint(2000, 1, 300), CuePoint(3000, 9, 400), CuePoint(4000, 1, 700) }));
	TArray<uint8> File;
	const int64 SegData = MakeFile(File, Cat({ Info(6000.0), El(kTracks, VP8Track(1)), CuesEl }));
	TSharedPtrTS<IParserMKV> P;
	if (!TestTrue(TEXT("Parse with Cues"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()))
	{
		return false;
	}
	const IParserMKV::ITrack* T = P->GetTrackByTrackID(1);
	TUniquePtr<IParserMKV::ICueIterator> It(T->CreateCueIterator());
	TestTrue(TEXT("Iterator belongs to the track"), It->GetTrack() == T);
	if (!TestTrue(TEXT("StartAtFirst"), It->StartAtFirst() == UEMEDIA_ERROR_OK))
	{
		return false;
	}
	TestEqual(TEXT("First cue time"), It->GetTimestamp().GetAsMilliseconds(), (int64)0);
	TestEqual(TEXT("First cluster offset"), It->GetClusterFileOffset(), SegData + 100);
	TestEqual(TEXT("First cluster size reaches the next cue of the track"), It->GetClusterFileSize(), (int64)200);
	TestEqual(TEXT("First cluster duration"), It->GetClusterDuration().GetAsMilliseconds(), (int64)2000);
	TestFalse(TEXT("First cluster is not the last"), It->IsLastCluster());
	const uint32 FirstID = It->GetUniqueID();
	const uint32 SecondID = It->GetNextUniqueID();

	TestTrue(TEXT("Next"), It->Next() == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("Second cue time"), It->GetTimestamp().GetAsMilliseconds(), (int64)2000);
	TestEqual(TEXT("Second cue ID is the one announced"), It->GetUniqueID(), SecondID);
	TestEqual(TEXT("Cue of another track is skipped: size to 4000 ms cue"), It->GetClusterFileSize(), (int64)400);

	TestTrue(TEXT("Next to last"), It->Next() == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("Third cue time skips the other track's cue"), It->GetTimestamp().GetAsMilliseconds(), (int64)4000);
	TestTrue(TEXT("Third cluster is the last"), It->IsLastCluster());
	TestEqual(TEXT("Last cluster reaches the end of the file"), It->GetClusterFileSize(), (int64)File.Num() - (SegData + 700));
	TestEqual(TEXT("Last cluster lasts until the end of the movie"), It->GetClusterDuration().GetAsMilliseconds(), (int64)2000);
	TestTrue(TEXT("Next past the last cue"), It->Next() == UEMEDIA_ERROR_END_OF_STREAM);

	TestTrue(TEXT("StartAtUniqueID of the first cue"), It->StartAtUniqueID(FirstID) == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("StartAtUniqueID lands on 0 ms"), It->GetTimestamp().GetAsMilliseconds(), (int64)0);
	TestTrue(TEXT("StartAtUniqueID of an unknown ID"), It->StartAtUniqueID(0x7fffffff) == UEMEDIA_ERROR_END_OF_STREAM);
	TestTrue(TEXT("Unknown ID leaves the iterator at EOS"), It->IsAtEOS());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesSearchTest, "Media.Electra.Contract.MKVCues.StartAtTimeBeforeAfterClosest", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesSearchTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	using ESearch = IParserMKV::ICueIterator::ESearchMode;
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(1000, 1, 100), CuePoint(3000, 1, 200), CuePoint(5000, 1, 300) }));
	TArray<uint8> File;
	MakeFile(File, Cat({ Info(7000.0), El(kTracks, VP8Track(1)), CuesEl }));
	TSharedPtrTS<IParserMKV> P;
	if (!TestTrue(TEXT("Parse"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()))
	{
		return false;
	}
	TUniquePtr<IParserMKV::ICueIterator> It(P->GetTrackByIndex(0)->CreateCueIterator());
	struct FCase
	{
		int64 AtMs;
		ESearch Mode;
		UEMediaError Result;
		int64 ExpectMs;
	};
	const FCase Cases[] = {
		{ 2500, ESearch::Before, UEMEDIA_ERROR_OK, 1000 },
		{ 2500, ESearch::After, UEMEDIA_ERROR_OK, 3000 },
		{ 1900, ESearch::Closest, UEMEDIA_ERROR_OK, 1000 },
		{ 2100, ESearch::Closest, UEMEDIA_ERROR_OK, 3000 },
		{ 3000, ESearch::Before, UEMEDIA_ERROR_OK, 3000 },
		{ 3000, ESearch::After, UEMEDIA_ERROR_OK, 3000 },
		{ 500, ESearch::Before, UEMEDIA_ERROR_INSUFFICIENT_DATA, -1 },
		{ 500, ESearch::After, UEMEDIA_ERROR_OK, 1000 },
		{ 500, ESearch::Closest, UEMEDIA_ERROR_OK, 1000 },
		{ 6000, ESearch::Before, UEMEDIA_ERROR_OK, 5000 },
		{ 6000, ESearch::Closest, UEMEDIA_ERROR_OK, 5000 },
		{ 6000, ESearch::After, UEMEDIA_ERROR_END_OF_STREAM, -1 },
	};
	for(const FCase& C : Cases)
	{
		const UEMediaError Res = It->StartAtTime(Ms(C.AtMs), C.Mode);
		const FString What = FString::Printf(TEXT("Search %lld ms mode %d"), (long long)C.AtMs, (int32)C.Mode);
		TestEqual(*(What + TEXT(" result")), (int32)Res, (int32)C.Result);
		if (C.ExpectMs >= 0 && Res == UEMEDIA_ERROR_OK)
		{
			TestEqual(*(What + TEXT(" time")), It->GetTimestamp().GetAsMilliseconds(), C.ExpectMs);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesScaleTest, "Media.Electra.Contract.MKVCues.CueTimeUsesTimestampScale", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesScaleTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// TimestampScale 100000 ns: one tick is 0.1 ms. Cue at 25000 ticks = 2.5 s; duration 60000 ticks = 6 s.
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(0, 1, 10), CuePoint(25000, 1, 20) }));
	TArray<uint8> File;
	MakeFile(File, Cat({ Info(60000.0, 100000), El(kTracks, VP8Track(1)), CuesEl }));
	TSharedPtrTS<IParserMKV> P;
	if (!TestTrue(TEXT("Parse"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()))
	{
		return false;
	}
	TestEqual(TEXT("Duration in scaled ticks"), P->GetDuration().GetAsMilliseconds(), (int64)6000);
	TUniquePtr<IParserMKV::ICueIterator> It(P->GetTrackByIndex(0)->CreateCueIterator());
	TestTrue(TEXT("Search"), It->StartAtTime(Ms(3000), IParserMKV::ICueIterator::ESearchMode::Before) == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("Cue time scaled to 2.5 s"), It->GetTimestamp().GetAsMilliseconds(), (int64)2500);
	TestEqual(TEXT("Last cluster duration 3.5 s"), It->GetClusterDuration().GetAsMilliseconds(), (int64)3500);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesDistanceTest, "Media.Electra.Contract.MKVCues.CueGapOver20SecondsIsRejectedUnlessSuppressed", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesDistanceTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	TSharedPtrTS<IParserMKV> P;
	TArray<uint8> File;
	// 25 s between two cues.
	MakeFile(File, Cat({ Info(30000.0), El(kTracks, VP8Track(1)), El(kCues, Cat({ CuePoint(0, 1, 10), CuePoint(25000, 1, 20) })) }));
	FErrorDetail Err = ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default);
	TestFalse(TEXT("25 s cue gap is rejected"), Err.IsOK());
	TestEqual(TEXT("Rejected as not supported"), (int32)Err.GetError(), (int32)UEMEDIA_ERROR_NOT_SUPPORTED);
	TestTrue(TEXT("Suppressing the check accepts the file"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_SuppressCueWarning).IsOK());
	// 25 s from the last cue to the end of the movie.
	MakeFile(File, Cat({ Info(27000.0), El(kTracks, VP8Track(1)), El(kCues, Cat({ CuePoint(0, 1, 10), CuePoint(2000, 1, 20) })) }));
	TestFalse(TEXT("25 s from the last cue to the end is rejected"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK());
	// 12 s gaps only give a log message and are accepted.
	MakeFile(File, Cat({ Info(24000.0), El(kTracks, VP8Track(1)), El(kCues, Cat({ CuePoint(0, 1, 10), CuePoint(12000, 1, 20) })) }));
	TestTrue(TEXT("12 s gaps are accepted"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesAddCueTest, "Media.Electra.Contract.MKVCues.AddCueBuildsSortedCuesForFilesWithoutCues", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesAddCueTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, VP8Track(1), 8000.0);
	if (!P.IsValid())
	{
		return false;
	}
	TUniquePtr<IParserMKV::ICueIterator> It(P->GetTrackByIndex(0)->CreateCueIterator());
	TestTrue(TEXT("No cues at first"), It->StartAtFirst() == UEMEDIA_ERROR_END_OF_STREAM);
	// Timestamps are in nanoseconds; they are stored in TimestampScale ticks. Added out of order, one negative.
	P->AddCue(4000000000LL, 1, 0, 1, 900);
	P->AddCue(2000000000LL, 1, 0, 1, 500);
	P->AddCue(-1000000LL, 1, 0, 1, 100);
	P->AddCue(6000000000LL, 1, 0, 1, 1300);
	if (!TestTrue(TEXT("Cues exist now"), It->StartAtFirst() == UEMEDIA_ERROR_OK))
	{
		return false;
	}
	TestEqual(TEXT("First added cue is sorted to 2 s; the negative one is ignored"), It->GetTimestamp().GetAsMilliseconds(), (int64)2000);
	TestTrue(TEXT("Next is 4 s"), It->Next() == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("4 s"), It->GetTimestamp().GetAsMilliseconds(), (int64)4000);
	TestTrue(TEXT("Next is 6 s"), It->Next() == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("6 s"), It->GetTimestamp().GetAsMilliseconds(), (int64)6000);
	TestTrue(TEXT("6 s is the last cue"), It->IsLastCluster());
	TestTrue(TEXT("End"), It->Next() == UEMEDIA_ERROR_END_OF_STREAM);
	TestTrue(TEXT("Search 5 s before"), It->StartAtTime(Ms(5000), IParserMKV::ICueIterator::ESearchMode::Before) == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("Search finds 4 s"), It->GetTimestamp().GetAsMilliseconds(), (int64)4000);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVCuesAlternateTrackTest, "Media.Electra.Contract.MKVCues.AudioUsesVideoCuesWhenVideoIsUnusable", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVCuesAlternateTrackTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// With video present muxers write Cues for the video track only (RFC 9559 22.2). If the video track cannot be used
	// (AVC without CodecPrivate here) the audio track must still be seekable through the video cues.
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(0, 1, 10), CuePoint(2000, 1, 20) }));
	TArray<uint8> File;
	MakeFile(File, Cat({ Info(4000.0), El(kTracks, Cat({ Track(1, 1, "V_MPEG4/ISO/AVC", VideoElement(320, 240)), MP3Track(2) })), CuesEl }));
	TSharedPtrTS<IParserMKV> P;
	if (!TestTrue(TEXT("Parse"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()))
	{
		return false;
	}
	if (!TestEqual(TEXT("Only audio is exposed"), P->GetNumberOfTracks(), 1))
	{
		return false;
	}
	TUniquePtr<IParserMKV::ICueIterator> It(P->GetTrackByTrackID(2)->CreateCueIterator());
	TestTrue(TEXT("Audio iterator finds the video cues"), It->StartAtFirst() == UEMEDIA_ERROR_OK);
	TestTrue(TEXT("Next video cue"), It->Next() == UEMEDIA_ERROR_OK);
	TestEqual(TEXT("At 2 s"), It->GetTimestamp().GetAsMilliseconds(), (int64)2000);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVBlocksSimpleTest, "Media.Electra.Contract.MKVBlocks.SimpleBlockTimestampsKeyframesAndSkippedTracks", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVBlocksSimpleTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, Cat({ VP8Track(1), MP3Track(2) }));
	if (!P.IsValid())
	{
		return false;
	}
	// Cluster at 1000 ms: video key frame, audio frame (not requested), video frame at -20 ms relative (signed), unknown element.
	const TArray<uint8> Clusters = Cat({
		Cluster(1000, Cat({ SimpleBlock(1, 0, true, Bytes(10, 0x10)), SimpleBlock(2, 5, true, Bytes(7, 0x40)), El(0xbf, { 1, 2, 3, 4 }), SimpleBlock(1, -20, false, Bytes(4, 0x20)) })),
		// The second cluster starts its own timeline.
		Cluster(3000, SimpleBlock(1, 40, true, Bytes(3, 0x30))) });
	FClusterRun R = RunClusters(P, Clusters, { 1 });
	TestEqual(TEXT("Ends at end of data"), (int32)R.Final, (int32)IParserMKV::IClusterParser::EParseAction::EndOfData);
	if (!TestEqual(TEXT("Three video frames"), R.Frames.Num(), 3))
	{
		AddInfo(R.Error.GetMessage());
		return false;
	}
	TestEqual(TEXT("One block of the other track is skipped"), R.NumSkips, 1);
	TestEqual(TEXT("Frame 1 PTS"), R.Frames[0].PTSms, (int64)1000);
	TestTrue(TEXT("Frame 1 is a key frame"), R.Frames[0].bIsKeyFrame);
	TestEqual(TEXT("Frame 1 track"), R.Frames[0].TrackID, (uint64)1);
	TestTrue(TEXT("Frame 1 data"), R.Frames[0].Data == Bytes(10, 0x10));
	TestEqual(TEXT("Frame 1 duration is DefaultDuration"), R.Frames[0].DurationMs, (int64)40);
	TestEqual(TEXT("Frame 2 PTS with negative relative timestamp"), R.Frames[1].PTSms, (int64)980);
	TestFalse(TEXT("Frame 2 is not a key frame"), R.Frames[1].bIsKeyFrame);
	TestTrue(TEXT("Frame 2 data"), R.Frames[1].Data == Bytes(4, 0x20));
	TestEqual(TEXT("Frame 3 PTS in second cluster"), R.Frames[2].PTSms, (int64)3040);
	TestTrue(TEXT("Frame 3 data"), R.Frames[2].Data == Bytes(3, 0x30));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVBlocksLacingTest, "Media.Electra.Contract.MKVBlocks.XiphEBMLAndFixedLacingSplitFrames", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVBlocksLacingTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, MP3Track(2));
	if (!P.IsValid())
	{
		return false;
	}
	const TArray<uint8> F1 = Bytes(2, 0x01);
	const TArray<uint8> F2 = Bytes(300, 0x10);
	const TArray<uint8> F3 = Bytes(4, 0x90);
	// Xiph lacing (RFC 9559 10.3.1): frame count - 1, then sizes as runs of 255 plus a final byte, last size implied.
	const TArray<uint8> Xiph = El(0xa3, BlockPayload(2, 0, 0x80 | 0x02, Cat({ TArray<uint8>({ 2, 2, 255, 45 }), F1, F2, F3 })));
	// EBML lacing (RFC 9559 10.3.2): first size as vint (5), second as signed vint difference (+2 -> 7), last implied.
	const TArray<uint8> G1 = Bytes(5, 0x40);
	const TArray<uint8> G2 = Bytes(7, 0x50);
	const TArray<uint8> G3 = Bytes(6, 0x60);
	const TArray<uint8> Ebml = El(0xa3, BlockPayload(2, 100, 0x80 | 0x06, Cat({ TArray<uint8>({ 2, 0x85, 0xc1 }), G1, G2, G3 })));
	// Fixed lacing (RFC 9559 10.3.3): 4 frames of 3 bytes.
	const TArray<uint8> Fixed = El(0xa3, BlockPayload(2, 200, 0x80 | 0x04, Cat({ TArray<uint8>({ 3 }), Bytes(12, 0xa0) })));
	FClusterRun R = RunClusters(P, Cluster(0, Cat({ Xiph, Ebml, Fixed })), { 2 });
	TestEqual(TEXT("Ends at end of data"), (int32)R.Final, (int32)IParserMKV::IClusterParser::EParseAction::EndOfData);
	if (!TestEqual(TEXT("3 + 3 + 4 frames"), R.Frames.Num(), 10))
	{
		AddInfo(R.Error.GetMessage());
		return false;
	}
	TestTrue(TEXT("Xiph frame 1"), R.Frames[0].Data == F1);
	TestTrue(TEXT("Xiph frame 2 (size 255 + 45)"), R.Frames[1].Data == F2);
	TestTrue(TEXT("Xiph frame 3 (implied size)"), R.Frames[2].Data == F3);
	TestEqual(TEXT("Xiph frame 1 PTS"), R.Frames[0].PTSms, (int64)0);
	TestEqual(TEXT("Xiph frame 2 PTS advances by DefaultDuration"), R.Frames[1].PTSms, (int64)24);
	TestEqual(TEXT("Xiph frame 3 PTS"), R.Frames[2].PTSms, (int64)48);
	TestTrue(TEXT("EBML frame 1"), R.Frames[3].Data == G1);
	TestTrue(TEXT("EBML frame 2 (signed difference)"), R.Frames[4].Data == G2);
	TestTrue(TEXT("EBML frame 3 (implied size)"), R.Frames[5].Data == G3);
	TestEqual(TEXT("EBML frame 1 PTS"), R.Frames[3].PTSms, (int64)100);
	TestEqual(TEXT("EBML frame 3 PTS"), R.Frames[5].PTSms, (int64)148);
	for(int32 i=6; i<10; ++i)
	{
		TestTrue(*FString::Printf(TEXT("Fixed frame %d"), i - 5), R.Frames[i].Data == TArray<uint8>(Bytes(12, 0xa0).GetData() + (i - 6) * 3, 3));
	}
	TestEqual(TEXT("Fixed frame 4 PTS"), R.Frames[9].PTSms, (int64)(200 + 3 * 24));
	TestTrue(TEXT("Laced frames keep the key frame flag"), R.Frames[9].bIsKeyFrame);

	// Fixed lacing with a size that does not divide evenly fails.
	const TArray<uint8> BadFixed = El(0xa3, BlockPayload(2, 0, 0x80 | 0x04, Cat({ TArray<uint8>({ 2 }), Bytes(10, 0) })));
	FClusterRun Bad = RunClusters(P, Cluster(0, BadFixed), { 2 });
	TestEqual(TEXT("Uneven fixed lacing fails"), (int32)Bad.Final, (int32)IParserMKV::IClusterParser::EParseAction::Failure);
	TestEqual(TEXT("No frame from uneven fixed lacing"), Bad.Frames.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVBlocksGroupTest, "Media.Electra.Contract.MKVBlocks.BlockGroupDurationReferenceAndAdditions", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVBlocksGroupTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, VP8Track(1));
	if (!P.IsValid())
	{
		return false;
	}
	// BlockGroup 1: no ReferenceBlock -> key frame (RFC 9559 10.2), BlockDuration 25 ticks, BlockAdditions with BlockAddID 4.
	const TArray<uint8> Group1 = El(0xa0, Cat({ El(0xa1, BlockPayload(1, 0, 0, Bytes(6, 0x11))), UInt(0x9b, 25),
		El(0x75a1, El(0xa6, Cat({ UInt(0xee, 4), El(0xa5, { 0xde, 0xad }) }))) }));
	// BlockGroup 2: ReferenceBlock -40 -> not a key frame; no BlockDuration -> DefaultDuration.
	const TArray<uint8> Group2 = El(0xa0, Cat({ El(0xa1, BlockPayload(1, 40, 0, Bytes(5, 0x22))), El(0xfb, { 0xd8 }) }));
	FClusterRun R = RunClusters(P, Cluster(500, Cat({ Group1, Group2 })), { 1 });
	TestEqual(TEXT("Ends at end of data"), (int32)R.Final, (int32)IParserMKV::IClusterParser::EParseAction::EndOfData);
	if (!TestEqual(TEXT("Two frames"), R.Frames.Num(), 2))
	{
		AddInfo(R.Error.GetMessage());
		return false;
	}
	TestTrue(TEXT("Group without ReferenceBlock is a key frame"), R.Frames[0].bIsKeyFrame);
	TestEqual(TEXT("BlockDuration sets the frame duration"), R.Frames[0].DurationMs, (int64)25);
	TestEqual(TEXT("Frame 1 PTS"), R.Frames[0].PTSms, (int64)500);
	TestTrue(TEXT("Frame 1 data"), R.Frames[0].Data == Bytes(6, 0x11));
	const TArray<uint8>* Add = R.Frames[0].Additions.Find(4);
	TestTrue(TEXT("BlockAdditional with BlockAddID 4 is passed on"), Add && *Add == TArray<uint8>({ 0xde, 0xad }));
	TestFalse(TEXT("Group with ReferenceBlock is not a key frame"), R.Frames[1].bIsKeyFrame);
	TestEqual(TEXT("Frame 2 PTS"), R.Frames[1].PTSms, (int64)540);
	TestTrue(TEXT("Frame 2 data"), R.Frames[1].Data == Bytes(5, 0x22));
	TestEqual(TEXT("Frame 2 has no additions"), R.Frames[1].Additions.Num(), 0);

	// Lacing inside a BlockGroup is not supported and fails cleanly.
	const TArray<uint8> LacedGroup = El(0xa0, El(0xa1, BlockPayload(1, 0, 0x04, Cat({ TArray<uint8>({ 1 }), Bytes(4, 0) }))));
	FClusterRun Bad = RunClusters(P, Cluster(0, LacedGroup), { 1 });
	TestEqual(TEXT("Laced BlockGroup fails"), (int32)Bad.Final, (int32)IParserMKV::IClusterParser::EParseAction::Failure);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVBlocksEncodingTest, "Media.Electra.Contract.MKVBlocks.HeaderStrippingPrependsAndEncryptionFails", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVBlocksEncodingTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// Header stripping (ContentCompAlgo 3): the stripped bytes are put back in front of every frame.
	const TArray<uint8> Strip = El(0x6d80, El(0x6240, Cat({ UInt(0x5032, 1), UInt(0x5033, 0), El(0x5034, Cat({ UInt(0x4254, 3), El(0x4255, { 0xff, 0xfb }) })) })));
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, MP3Track(2, Strip));
	if (!P.IsValid())
	{
		return false;
	}
	FClusterRun R = RunClusters(P, Cluster(0, Cat({ SimpleBlock(2, 0, true, { 0x90, 0x64, 1 }), El(0xa3, BlockPayload(2, 30, 0x80 | 0x04, Cat({ TArray<uint8>({ 1 }), Bytes(4, 0x70) }))) })), { 2 });
	if (!TestEqual(TEXT("Three frames"), R.Frames.Num(), 3))
	{
		AddInfo(R.Error.GetMessage());
		return false;
	}
	TestEqual(TEXT("One prepend per frame"), R.NumPrepends, 3);
	TestTrue(TEXT("Stripped header is restored"), R.Frames[0].Data == TArray<uint8>({ 0xff, 0xfb, 0x90, 0x64, 1 }));
	TestTrue(TEXT("Stripped header is restored on laced frames"), R.Frames[2].Data == TArray<uint8>({ 0xff, 0xfb, 0x72, 0x73 }));

	// Encrypted tracks are accepted by PrepareTracks but frames cannot be delivered: the parser reports an error.
	const TArray<uint8> Enc = El(0x6d80, El(0x6240, Cat({ UInt(0x5032, 1), UInt(0x5033, 1), El(0x5035, Cat({ UInt(0x47e1, 5), El(0x47e2, Bytes(16, 1)), El(0x47e7, UInt(0x47e8, 1)) })) })));
	TSharedPtrTS<IParserMKV> PE = ParseTracks(*this, MP3Track(2, Enc));
	if (!PE.IsValid())
	{
		return false;
	}
	FClusterRun RE = RunClusters(PE, Cluster(0, SimpleBlock(2, 0, true, Bytes(8, 0))), { 2 });
	TestEqual(TEXT("Encrypted frame fails"), (int32)RE.Final, (int32)IParserMKV::IClusterParser::EParseAction::Failure);
	TestEqual(TEXT("No encrypted frame is delivered"), RE.Frames.Num(), 0);
	TestFalse(TEXT("An error is reported"), RE.Error.IsOK());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVBlocksMalformedTest, "Media.Electra.Contract.MKVBlocks.MalformedClusterStartsFailCleanly", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVBlocksMalformedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	using EAction = IParserMKV::IClusterParser::EParseAction;
	TSharedPtrTS<IParserMKV> P = ParseTracks(*this, VP8Track(1));
	if (!P.IsValid())
	{
		return false;
	}
	// The cluster Timestamp must come before the first block (RFC 9559 5.1.3.1).
	FClusterRun R1 = RunClusters(P, El(kCluster, Cat({ SimpleBlock(1, 0, true, Bytes(4, 0)), UInt(0xe7, 0) })), { 1 });
	TestEqual(TEXT("Block before Timestamp fails"), (int32)R1.Final, (int32)EAction::Failure);
	TestEqual(TEXT("No frame"), R1.Frames.Num(), 0);
	// The data must start with a Cluster.
	FClusterRun R2 = RunClusters(P, El(kCues, CuePoint(0, 1, 0)), { 1 });
	TestEqual(TEXT("Data not starting with a Cluster fails"), (int32)R2.Final, (int32)EAction::Failure);
	TestFalse(TEXT("Error is reported"), R2.Error.IsOK());
	// A cluster cut off in the middle of a block header fails instead of delivering a frame.
	TArray<uint8> Cut = Cluster(0, SimpleBlock(1, 0, true, Bytes(20, 0)));
	Cut.SetNum(Cut.Num() - 22);
	FClusterRun R3 = RunClusters(P, Cut, { 1 });
	TestEqual(TEXT("Truncated cluster fails"), (int32)R3.Final, (int32)EAction::Failure);
	TestEqual(TEXT("No frame from a truncated cluster"), R3.Frames.Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVReaderManifestTest, "Media.Electra.Contract.MKVReader.ManifestMapsTracksToStreamsAndDuration", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVReaderManifestTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	const TArray<uint8> CuesEl = El(kCues, Cat({ CuePoint(0, 1, 100), CuePoint(4000, 1, 900) }));
	TArray<uint8> File;
	const int64 SegData = MakeFile(File, Cat({ Info(8000.0), El(kTracks, Cat({ VP8Track(1), MP3Track(2, Str(0x22b59c, "fre")) })), CuesEl }));
	TSharedPtrTS<IParserMKV> P;
	if (!TestTrue(TEXT("Parse"), ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_Default).IsOK()) || !TestTrue(TEXT("PrepareTracks"), P->PrepareTracks().IsOK()))
	{
		return false;
	}
	TSharedPtrTS<FManifestMKVInternal> Manifest = MakeSharedTS<FManifestMKVInternal>(nullptr);
	// The URL fragment asks to start at 2 s and end at 20 s; the end is clamped to the 8 s duration.
	FURL_RFC3986::FQueryParam Frag;
	Frag.Name = TEXT("t");
	Frag.Value = TEXT("2,20");
	Manifest->SetURLFragmentComponents({ Frag });
	HTTP::FConnectionInfo ConnInfo;
	if (!TestTrue(TEXT("Manifest builds"), Manifest->Build(P, TEXT("https://127.0.0.1/test.webm"), ConnInfo).IsOK()))
	{
		return false;
	}
	TestEqual(TEXT("Format is MKV"), (int32)Manifest->GetMediaFormatType(), (int32)EMediaFormatType::MKV);
	TestEqual(TEXT("On demand"), (int32)Manifest->GetPresentationType(), (int32)IManifest::EType::OnDemand);
	TestFalse(TEXT("No periodic reload"), Manifest->ReloadsPlaylistPeriodically());
	TestEqual(TEXT("Min buffer time 0.5 s"), Manifest->GetMinBufferTime().GetAsMilliseconds(), (int64)500);
	const FTimeRange Total = Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Total range starts at 0"), Total.Start.GetAsMilliseconds(), (int64)0);
	TestEqual(TEXT("Total range ends at the duration"), Total.End.GetAsMilliseconds(), (int64)8000);
	const FTimeRange Start = Manifest->GetPlaybackRange(IManifest::EPlaybackRangeType::TemporaryPlaystartRange);
	TestEqual(TEXT("Fragment start"), Start.Start.GetAsMilliseconds(), (int64)2000);
	TestEqual(TEXT("Fragment end clamped to duration"), Start.End.GetAsMilliseconds(), (int64)8000);
	TestFalse(TEXT("No locked range without an r fragment"), Manifest->GetPlaybackRange(IManifest::EPlaybackRangeType::LockedPlaybackRange).Start.IsValid());

	TArray<FTrackMetadata> Video, Audio;
	Manifest->GetTrackMetadata(Video, EStreamType::Video);
	Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	if (TestEqual(TEXT("One video stream"), Video.Num(), 1))
	{
		TestEqual(TEXT("Video stream ID is the track number"), Video[0].ID, FString(TEXT("1")));
	}
	if (TestEqual(TEXT("One audio stream"), Audio.Num(), 1))
	{
		TestEqual(TEXT("Audio stream ID is the track number"), Audio[0].ID, FString(TEXT("2")));
	}

	// Find the play period and the first segment for a start at 5 s: the cue at 4 s covers it, and it is the last cluster.
	FPlayStartPosition StartPos;
	StartPos.Time = Ms(5000);
	TSharedPtrTS<IManifest::IPlayPeriod> Period;
	if (!TestTrue(TEXT("Play period found"), Manifest->FindPlayPeriod(Period, StartPos, IManifest::ESearchType::Closest).IsSuccess()) || !Period.IsValid())
	{
		return false;
	}
	Period->Load();
	Period->PrepareForPlay();
	TestEqual(TEXT("Period is ready"), (int32)Period->GetReadyState(), (int32)IManifest::IPlayPeriod::EReadyState::IsReady);
	TSharedPtrTS<IStreamSegment> Segment;
	FPlayerSequenceState SeqState;
	if (!TestTrue(TEXT("Starting segment found"), Period->GetStartingSegment(Segment, SeqState, StartPos, IManifest::ESearchType::Before).IsSuccess()) || !Segment.IsValid())
	{
		return false;
	}
	const FStreamSegmentRequestMKV* Req = static_cast<const FStreamSegmentRequestMKV*>(Segment.Get());
	TestEqual(TEXT("Segment starts at the 4 s cue"), Req->FirstPTS.GetAsMilliseconds(), (int64)4000);
	TestEqual(TEXT("Segment file offset is the cue cluster position"), Req->FileStartOffset, SegData + 900);
	TestEqual(TEXT("Segment ends at the end of the file"), Req->FileEndOffset, (int64)File.Num() - 1);
	TestEqual(TEXT("Primary track is video"), Req->PrimaryTrackID, (uint64)1);
	TestTrue(TEXT("Both tracks are enabled"), Req->EnabledTrackIDs.Contains(1) && Req->EnabledTrackIDs.Contains(2));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMKVReaderNoStreamsTest, "Media.Electra.Contract.MKVReader.ManifestWithoutPlayableStreamsFails", ElectraMKVTracksCuesBlocksTests::TestFlags)
bool FElectraMKVReaderNoStreamsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraMKVTracksCuesBlocksTests;
	// A parser whose tracks are all unusable (only an unknown codec) gives no playable stream.
	TArray<uint8> File;
	MakeFile(File, Cat({ Info(1000.0), El(kTracks, Track(1, 2, "A_VORBIS", AudioElement(48000.0f, 2))) }));
	TSharedPtrTS<IParserMKV> P;
	ParseFile(P, File, IParserMKV::EParserFlags::ParseFlag_OnlyTracks);
	P->PrepareTracks();
	TSharedPtrTS<FManifestMKVInternal> Manifest = MakeSharedTS<FManifestMKVInternal>(nullptr);
	HTTP::FConnectionInfo ConnInfo;
	const FErrorDetail Err = Manifest->Build(P, TEXT("https://127.0.0.1/none.mkv"), ConnInfo);
	TestFalse(TEXT("Build fails without playable streams"), Err.IsOK());
	TestTrue(TEXT("Error says why"), Err.GetMessage().Contains(TEXT("No playable streams")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
