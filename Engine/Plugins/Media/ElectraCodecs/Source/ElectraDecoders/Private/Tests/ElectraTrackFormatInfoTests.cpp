// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CodecTypeFormat.h"
#include "ElectraDecodersUtils.h"
#include "Utils/MPEG/ElectraUtilsMP4.h"
#include "MP4Utilities.h"
#include "MP4BoxBase.h"
#include "MP4Boxes.h"
#include "Misc/FrameRate.h"
#include "Misc/Timecode.h"

/*
	Tests for the codec and encryption description that the Electra mp4 track setup produces
	(ElectraDecodersUtil::MP4::GetTrackFormatInfo, ElectraDecodersUtil::PrepareCodecTypeFormat) and for the
	QuickTime `tmcd` timecode helpers of Electra::FCodecTypeFormat::FTMCDTimecode.
	All box bytes are built in code with a small big-endian writer.
*/

namespace ElectraTrackFormatInfoTests
{
	constexpr EAutomationTestFlags TrackFormatTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Small big-endian byte writer used to build box payloads. */
	struct FTrackBoxWriter
	{
		TArray<uint8> Bytes;

		FTrackBoxWriter& U8(uint8 In)
		{
			Bytes.Add(In);
			return *this;
		}
		FTrackBoxWriter& U16(uint16 In)
		{
			return U8((uint8)(In >> 8)).U8((uint8)(In & 0xff));
		}
		FTrackBoxWriter& U32(uint32 In)
		{
			return U16((uint16)(In >> 16)).U16((uint16)(In & 0xffff));
		}
		FTrackBoxWriter& FourCC(const char* In)
		{
			return U8((uint8)In[0]).U8((uint8)In[1]).U8((uint8)In[2]).U8((uint8)In[3]);
		}
		FTrackBoxWriter& Zeros(int32 InNum)
		{
			Bytes.AddZeroed(InNum);
			return *this;
		}
		FTrackBoxWriter& Data(const TArray<uint8>& In)
		{
			Bytes.Append(In);
			return *this;
		}
	};

	static TArray<uint8> MakeBox(const char* InType, const TArray<uint8>& InPayload)
	{
		FTrackBoxWriter w;
		w.U32((uint32)(8 + InPayload.Num())).FourCC(InType).Data(InPayload);
		return w.Bytes;
	}

	static TArray<uint8> MakeFullBox(const char* InType, uint8 InVersion, uint32 InFlags, const TArray<uint8>& InPayload)
	{
		FTrackBoxWriter w;
		w.U32((uint32(InVersion) << 24) | (InFlags & 0x00ffffffU)).Data(InPayload);
		return MakeBox(InType, w.Bytes);
	}

	static TArray<uint8> JoinBoxes(std::initializer_list<TArray<uint8>> InParts)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& Part : InParts)
		{
			Out.Append(Part);
		}
		return Out;
	}

	static TArray<uint8> MakeBytes(uint8 InFirst, int32 InNum)
	{
		TArray<uint8> Out;
		for(int32 i=0; i<InNum; ++i)
		{
			Out.Add((uint8)(InFirst + i));
		}
		return Out;
	}

	/** Builds `moov` -> [extra boxes] + `trak` -> `mdia` -> (`hdlr`, `minf` -> `stbl` -> `stsd` with one sample entry). */
	static TArray<uint8> MakeSingleTrackMoov(const char* InHandlerType, const TArray<uint8>& InSampleEntry, const TArray<uint8>& InExtraMoovBoxes)
	{
		FTrackBoxWriter Hdlr;
		Hdlr.U32(0).FourCC(InHandlerType).Zeros(12).U8(0);
		FTrackBoxWriter Stsd;
		Stsd.U32(1).Data(InSampleEntry);
		TArray<uint8> Stbl = MakeBox("stbl", MakeFullBox("stsd", 0, 0, Stsd.Bytes));
		TArray<uint8> Mdia = MakeBox("mdia", JoinBoxes({ MakeFullBox("hdlr", 0, 0, Hdlr.Bytes), MakeBox("minf", Stbl) }));
		return MakeBox("moov", JoinBoxes({ InExtraMoovBoxes, MakeBox("trak", Mdia) }));
	}

	/** QuickTime timecode sample entry (`tmcd`). */
	static TArray<uint8> MakeTmcdSampleEntry(uint32 InFlags, uint32 InTimescale, uint32 InFrameDuration, uint8 InNumberOfFrames)
	{
		FTrackBoxWriter w;
		w.Zeros(6).U16(1).U32(0).U32(InFlags).U32(InTimescale).U32(InFrameDuration).U8(InNumberOfFrames).U8(0);
		return MakeBox("tmcd", w.Bytes);
	}

	/** Parses the `moov` box tree and runs the track format setup on its only track. */
	static bool RunTrackFormatInfo(FAutomationTestBase& InTest, const TArray<uint8>& InMoov, FString& OutMessage, Electra::FCodecTypeFormat& OutCodec, Electra::FDRMTypeFormat& OutDrm, TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe>& OutTree)
	{
		TSharedPtr<MP4Utilities::FMP4BoxData, ESPMode::ThreadSafe> Root = MP4Utilities::CreateBoxDataFromBuffer(InMoov, 0);
		if (!Root.IsValid())
		{
			InTest.AddError(TEXT("`moov` box data is created"));
			return false;
		}
		MP4Boxes::FMP4BoxTreeParser Parser;
		if (!Parser.ParseBoxTree(Root))
		{
			InTest.AddError(TEXT("`moov` box tree parses"));
			return false;
		}
		OutTree = Parser.GetBoxTree();
		TSharedPtr<MP4Boxes::FMP4BoxTRAK, ESPMode::ThreadSafe> Trak = OutTree.IsValid() ? OutTree->FindBoxRecursive<MP4Boxes::FMP4BoxTRAK>(MP4Utilities::MakeBoxAtom('t','r','a','k')) : nullptr;
		if (!Trak.IsValid())
		{
			InTest.AddError(TEXT("`trak` box is found"));
			return false;
		}
		Electra::FDecoderInformation DecoderInfo;
		return ElectraDecodersUtil::MP4::GetTrackFormatInfo(OutMessage, OutCodec, OutDrm, DecoderInfo, Trak, 1, false);
	}

	static void TestTimecodeFields(FAutomationTestBase& InTest, const TCHAR* InWhat, const FTimecode& InTimecode, int32 InHours, int32 InMinutes, int32 InSeconds, int32 InFrames, bool bInDropFrame)
	{
		InTest.TestEqual(FString::Printf(TEXT("%s: hours"), InWhat), InTimecode.Hours, InHours);
		InTest.TestEqual(FString::Printf(TEXT("%s: minutes"), InWhat), InTimecode.Minutes, InMinutes);
		InTest.TestEqual(FString::Printf(TEXT("%s: seconds"), InWhat), InTimecode.Seconds, InSeconds);
		InTest.TestEqual(FString::Printf(TEXT("%s: frames"), InWhat), InTimecode.Frames, InFrames);
		InTest.TestEqual(FString::Printf(TEXT("%s: drop frame format"), InWhat), InTimecode.bDropFrameFormat, bInDropFrame);
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTrackFormatTmcdNonDropTimecodeTest, "Media.ElectraCodecs.Contract.TrackFormat.TmcdNonDropTimecodeCountsWholeFrames", ElectraTrackFormatInfoTests::TrackFormatTestFlags)
bool FElectraTrackFormatTmcdNonDropTimecodeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTrackFormatInfoTests;
	// 23.976 video with non-drop timecode: the `tmcd` entry counts 24 frames per timecode second (QuickTime file format,
	// timecode sample description: "Number of frames" is the frame count per second, flag 0x0002 wraps at 24 hours).
	const uint32 Flags = Electra::FCodecTypeFormat::FTMCDTimecode::Max24Hour;
	TArray<uint8> Moov = MakeSingleTrackMoov("tmcd", MakeTmcdSampleEntry(Flags, 24000, 1001, 24), TArray<uint8>());
	FString Message;
	Electra::FCodecTypeFormat Codec;
	Electra::FDRMTypeFormat Drm;
	TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> Tree;
	if (!TestTrue(FString::Printf(TEXT("timecode track is accepted (message: \"%s\")"), *Message), RunTrackFormatInfo(*this, Moov, Message, Codec, Drm, Tree)))
	{
		return false;
	}
	TestEqual(TEXT("track type is timecode"), (int32)Codec.Type, (int32)Electra::FCodecTypeFormat::EType::Timecode);
	TestEqual(TEXT("FourCC is `tmcd`"), Codec.FourCC, MP4Utilities::MakeBoxAtom('t','m','c','d'));
	TestEqual(TEXT("codec string is the sample entry type"), Codec.RFC6381, FString(TEXT("tmcd")));
	TestFalse(TEXT("an unencrypted track reports no encryption"), Drm.IsEncrypted());
	if (!TestTrue(TEXT("timecode properties are set"), Codec.Properties.IsType<Electra::FCodecTypeFormat::FTMCDTimecode>()))
	{
		return false;
	}
	const Electra::FCodecTypeFormat::FTMCDTimecode& Tc = Codec.Properties.Get<Electra::FCodecTypeFormat::FTMCDTimecode>();
	TestEqual(TEXT("flags are copied from the sample entry"), Tc.Flags, Flags);
	TestEqual(TEXT("timescale is copied from the sample entry"), Tc.Timescale, 24000U);
	TestEqual(TEXT("frame duration is copied from the sample entry"), Tc.FrameDuration, 1001U);
	TestEqual(TEXT("number of frames is copied from the sample entry"), Tc.NumberOfFrames, 24U);
	TestFalse(TEXT("flag 0x0002 alone is not drop frame"), Tc.IsDropFrame());
	TestTrue(TEXT("flag 0x0002 wraps after 24 hours"), Tc.WrapsAfter24Hours());
	TestFalse(TEXT("flag 0x0002 alone does not allow negative times"), Tc.SupportsNegativeTime());

	// Non-drop timecode counts whole frames: the rate is the frame count per second, not the media rate 24000/1001.
	TestTrue(TEXT("non-drop frame rate is the number of frames per second"), Tc.GetFrameRate() == FFrameRate(24, 1));

	// 1 h 2 min 3 s 4 frames at 24 frames per second.
	const uint32 OneHourTwoMinThreeSecFourFrames = ((1 * 60 + 2) * 60 + 3) * 24 + 4;
	TestTimecodeFields(*this, TEXT("01:02:03:04"), Tc.ConvertToTimecode(OneHourTwoMinThreeSecFourFrames), 1, 2, 3, 4, false);
	TestTimecodeFields(*this, TEXT("frame 0"), Tc.ConvertToTimecode(0), 0, 0, 0, 0, false);

	// 25 h 0 min 0 s 10 frames: wraps to 01:00:00:10 with the 24 hour flag, keeps 25 hours without it.
	const uint32 TwentyFiveHoursTenFrames = 25 * 3600 * 24 + 10;
	TestTimecodeFields(*this, TEXT("wrapped after 24 hours"), Tc.ConvertToTimecode(TwentyFiveHoursTenFrames), 1, 0, 0, 10, false);
	Electra::FCodecTypeFormat::FTMCDTimecode NoWrap(Tc);
	NoWrap.Flags = 0;
	TestFalse(TEXT("flags 0 do not wrap"), NoWrap.WrapsAfter24Hours());
	TestTimecodeFields(*this, TEXT("not wrapped without the 24 hour flag"), NoWrap.ConvertToTimecode(TwentyFiveHoursTenFrames), 25, 0, 0, 10, false);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTrackFormatEncryptedAudioTest, "Media.ElectraCodecs.Contract.TrackFormat.EncryptedAudioEntryFillsEncryptionInfo", ElectraTrackFormatInfoTests::TrackFormatTestFlags)
bool FElectraTrackFormatEncryptedAudioTest::RunTest(const FString& Parameters)
{
	using namespace ElectraTrackFormatInfoTests;
	// ISO/IEC 23001-7: an `enca` entry carries `sinf` with the original format (`frma`), the scheme (`schm`) and the
	// track encryption defaults (`schi`/`tenc`). `pssh` boxes in `moov` carry the DRM system data.
	const TArray<uint8> Kid = MakeBytes(0x10, 16);
	const TArray<uint8> ConstantIV = MakeBytes(0x40, 16);
	const TArray<uint8> SystemID = MakeBytes(0x70, 16);
	const TArray<uint8> PsshData = { 0xde, 0xad, 0xbe, 0xef, 0x01 };

	auto MakeEncaEntry = [&](const TArray<uint8>& InSinfChildren) -> TArray<uint8>
	{
		// OpusSpecificBox: version 0, 2 channels, pre-skip 312, 48000 Hz, gain 0, channel mapping family 0.
		const TArray<uint8> Dops = MakeBox("dOps", { 0x00, 0x02, 0x01, 0x38, 0x00, 0x00, 0xbb, 0x80, 0x00, 0x00, 0x00 });
		FTrackBoxWriter w;
		w.Zeros(6).U16(1).U16(0).Zeros(6).U16(2).U16(16).Zeros(4).U32(48000U << 16);
		w.Data(Dops).Data(MakeBox("sinf", InSinfChildren));
		return MakeBox("enca", w.Bytes);
	};
	const TArray<uint8> Frma = MakeBox("frma", FTrackBoxWriter().FourCC("Opus").Bytes);

	// Pattern encryption (`cbcs`) with a constant IV, version 1 `tenc` and one version 1 `pssh`.
	{
		FTrackBoxWriter Schm;
		Schm.FourCC("cbcs").U32(0x00010000);
		FTrackBoxWriter Tenc;
		Tenc.U8(0).U8((1 << 4) | 9).U8(1).U8(0).Data(Kid).U8(16).Data(ConstantIV);
		FTrackBoxWriter Pssh;
		Pssh.Data(SystemID).U32(1).Data(Kid).U32((uint32)PsshData.Num()).Data(PsshData);
		TArray<uint8> Sinf = JoinBoxes({ Frma, MakeFullBox("schm", 0, 0, Schm.Bytes), MakeBox("schi", MakeFullBox("tenc", 1, 0, Tenc.Bytes)) });
		TArray<uint8> Moov = MakeSingleTrackMoov("soun", MakeEncaEntry(Sinf), MakeFullBox("pssh", 1, 0, Pssh.Bytes));

		FString Message;
		Electra::FCodecTypeFormat Codec;
		Electra::FDRMTypeFormat Drm;
		TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		if (!TestTrue(FString::Printf(TEXT("encrypted audio track is accepted (message: \"%s\")"), *Message), RunTrackFormatInfo(*this, Moov, Message, Codec, Drm, Tree)))
		{
			return false;
		}
		TestEqual(TEXT("track type is audio"), (int32)Codec.Type, (int32)Electra::FCodecTypeFormat::EType::Audio);
		TestEqual(TEXT("FourCC is the original format from `frma`, not `enca`"), Codec.FourCC, MP4Utilities::MakeBoxAtom('O','p','u','s'));
		TestTrue(TEXT("track reports encryption"), Drm.IsEncrypted());
		if (TestTrue(TEXT("encryption info is the ISO common encryption type"), Drm.EncryptionInfo.IsType<Electra::FDRMTypeFormat::FISOEncryptionInfo>()))
		{
			const Electra::FDRMTypeFormat::FISOEncryptionInfo& Iso = Drm.EncryptionInfo.Get<Electra::FDRMTypeFormat::FISOEncryptionInfo>();
			TestEqual(TEXT("scheme comes from `schm`"), Iso.Scheme, MP4Utilities::MakeBoxAtom('c','b','c','s'));
			TestEqual(TEXT("scheme version comes from `schm`"), Iso.SchemeVersion, 0x00010000U);
			if (TestTrue(TEXT("version 1 `tenc` sets the block pattern"), Iso.BlockPattern.IsSet()))
			{
				TestEqual(TEXT("crypt byte block is the upper nibble"), (int32)Iso.BlockPattern->CryptByteBlock, 1);
				TestEqual(TEXT("skip byte block is the lower nibble"), (int32)Iso.BlockPattern->SkipByteBlock, 9);
			}
			TestTrue(TEXT("default KID comes from `tenc`"), Iso.DefaultKID == Kid);
			TestTrue(TEXT("constant IV comes from `tenc`"), Iso.DefaultIV == ConstantIV);
			TestEqual(TEXT("per sample IV size is 0 with a constant IV"), Iso.DefaultIVSize, 0);
			if (TestEqual(TEXT("one CDM entry per `pssh` box"), Iso.CDMInfos.Num(), 1))
			{
				TestTrue(TEXT("system ID comes from `pssh`"), Iso.CDMInfos[0].SystemID == SystemID);
				TestTrue(TEXT("data comes from `pssh`"), Iso.CDMInfos[0].Data == PsshData);
				if (TestEqual(TEXT("one KID from the version 1 `pssh`"), Iso.CDMInfos[0].KIDs.Num(), 1))
				{
					TestTrue(TEXT("KID comes from `pssh`"), Iso.CDMInfos[0].KIDs[0] == Kid);
				}
			}
		}
	}

	// Only `frma` and a version 0 `tenc` (no `schm`, no `pssh`): no pattern, per sample IV size from `tenc`, scheme unset.
	{
		FTrackBoxWriter Tenc;
		Tenc.U8(0).U8(0).U8(1).U8(8).Data(Kid);
		TArray<uint8> Sinf = JoinBoxes({ Frma, MakeBox("schi", MakeFullBox("tenc", 0, 0, Tenc.Bytes)) });
		TArray<uint8> Moov = MakeSingleTrackMoov("soun", MakeEncaEntry(Sinf), TArray<uint8>());

		FString Message;
		Electra::FCodecTypeFormat Codec;
		Electra::FDRMTypeFormat Drm;
		TSharedPtr<MP4Boxes::FMP4BoxBase, ESPMode::ThreadSafe> Tree;
		if (!TestTrue(FString::Printf(TEXT("encrypted audio track without `schm` is accepted (message: \"%s\")"), *Message), RunTrackFormatInfo(*this, Moov, Message, Codec, Drm, Tree)))
		{
			return false;
		}
		TestTrue(TEXT("track reports encryption"), Drm.IsEncrypted());
		if (TestTrue(TEXT("encryption info is the ISO common encryption type"), Drm.EncryptionInfo.IsType<Electra::FDRMTypeFormat::FISOEncryptionInfo>()))
		{
			const Electra::FDRMTypeFormat::FISOEncryptionInfo& Iso = Drm.EncryptionInfo.Get<Electra::FDRMTypeFormat::FISOEncryptionInfo>();
			TestEqual(TEXT("no `schm` leaves the scheme unset"), Iso.Scheme, 0U);
			TestFalse(TEXT("version 0 `tenc` sets no block pattern"), Iso.BlockPattern.IsSet());
			TestEqual(TEXT("per sample IV size comes from `tenc`"), Iso.DefaultIVSize, 8);
			TestTrue(TEXT("default KID comes from `tenc`"), Iso.DefaultKID == Kid);
			TestEqual(TEXT("no constant IV with a per sample IV"), Iso.DefaultIV.Num(), 0);
			TestEqual(TEXT("no `pssh` gives no CDM entries"), Iso.CDMInfos.Num(), 0);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraTrackFormatAV1CodecStringColorTest, "Media.ElectraCodecs.Contract.TrackFormat.AV1CodecStringSetsChromaInfo", ElectraTrackFormatInfoTests::TrackFormatTestFlags)
bool FElectraTrackFormatAV1CodecStringColorTest::RunTest(const FString& Parameters)
{
	// AV1 codec ISO media file format binding, codecs parameter string:
	// av01.P.LLT.DD[.M.CCC.cp.tc.mc.F], with defaults 0.110.01.01.01.0 for the optional fields.
	auto Prepare = [this](const TCHAR* InCodecString, Electra::FCodecTypeFormat& OutFormat) -> const Electra::FCodecTypeFormat::FVideo::FColorInfo*
	{
		OutFormat.RFC6381 = InCodecString;
		if (!TestTrue(FString::Printf(TEXT("\"%s\" is accepted"), InCodecString), ElectraDecodersUtil::PrepareCodecTypeFormat(OutFormat)) ||
			!TestTrue(FString::Printf(TEXT("\"%s\" gives video properties"), InCodecString), OutFormat.Properties.IsType<Electra::FCodecTypeFormat::FVideo>()))
		{
			return nullptr;
		}
		const Electra::FCodecTypeFormat::FVideo& Video = OutFormat.Properties.Get<Electra::FCodecTypeFormat::FVideo>();
		if (!TestTrue(FString::Printf(TEXT("\"%s\" sets color info"), InCodecString), Video.OptColorInfo.IsSet()) ||
			!TestTrue(FString::Printf(TEXT("\"%s\" sets chroma info"), InCodecString), Video.OptColorInfo->ChromaInfo.IsSet()))
		{
			return nullptr;
		}
		return &Video.OptColorInfo.GetValue();
	};

	{
		Electra::FCodecTypeFormat Format;
		if (const Electra::FCodecTypeFormat::FVideo::FColorInfo* Color = Prepare(TEXT("av01.0.04M.10.0.112.09.16.09.0"), Format))
		{
			const Electra::FCodecTypeFormat::FVideo& Video = Format.Properties.Get<Electra::FCodecTypeFormat::FVideo>();
			TestEqual(TEXT("FourCC is av01"), Format.FourCC, ElectraDecodersUtil::Make4CC('a','v','0','1'));
			TestEqual(TEXT("level from LL"), Video.Profile.Level, 4U);
			TestEqual(TEXT("main tier from M"), Video.Profile.Tier, 0U);
			TestEqual(TEXT("bit depth from DD"), Video.BitDepth, 10U);
			TestEqual(TEXT("not monochrome"), (int32)Color->ChromaInfo->monochrome, 0);
			TestEqual(TEXT("subsampling x is the first chroma digit"), (int32)Color->ChromaInfo->chromaSubsamplingX, 1);
			TestEqual(TEXT("subsampling y is the second chroma digit"), (int32)Color->ChromaInfo->chromaSubsamplingY, 1);
			TestEqual(TEXT("chroma sample position is the third chroma digit"), (int32)Color->ChromaInfo->chromaSamplingPosition, 2);
			TestEqual(TEXT("colour primaries from cp"), (int32)Color->colourPrimaries, 9);
			TestEqual(TEXT("transfer characteristics from tc"), (int32)Color->transferCharacteristics, 16);
			TestEqual(TEXT("matrix coefficients from mc"), (int32)Color->matrixCoefficients, 9);
			TestEqual(TEXT("limited range from F"), (int32)Color->videoFullRangeFlag, 0);
		}
	}
	{
		Electra::FCodecTypeFormat Format;
		if (const Electra::FCodecTypeFormat::FVideo::FColorInfo* Color = Prepare(TEXT("av01.0.08H.08.1.110.01.13.00.1"), Format))
		{
			const Electra::FCodecTypeFormat::FVideo& Video = Format.Properties.Get<Electra::FCodecTypeFormat::FVideo>();
			TestEqual(TEXT("high tier from H"), Video.Profile.Tier, 1U);
			TestEqual(TEXT("level 8"), Video.Profile.Level, 8U);
			TestEqual(TEXT("monochrome from M"), (int32)Color->ChromaInfo->monochrome, 1);
			TestEqual(TEXT("chroma sample position 0"), (int32)Color->ChromaInfo->chromaSamplingPosition, 0);
			TestEqual(TEXT("transfer characteristics 13"), (int32)Color->transferCharacteristics, 13);
			TestEqual(TEXT("matrix coefficients 0"), (int32)Color->matrixCoefficients, 0);
			TestEqual(TEXT("full range from F"), (int32)Color->videoFullRangeFlag, 1);
		}
	}
	{
		// Only the required fields: the optional ones take their defaults.
		Electra::FCodecTypeFormat Format;
		if (const Electra::FCodecTypeFormat::FVideo::FColorInfo* Color = Prepare(TEXT("av01.0.04M.08"), Format))
		{
			TestEqual(TEXT("default monochrome 0"), (int32)Color->ChromaInfo->monochrome, 0);
			TestEqual(TEXT("default subsampling x 1"), (int32)Color->ChromaInfo->chromaSubsamplingX, 1);
			TestEqual(TEXT("default subsampling y 1"), (int32)Color->ChromaInfo->chromaSubsamplingY, 1);
			TestEqual(TEXT("default chroma sample position 0"), (int32)Color->ChromaInfo->chromaSamplingPosition, 0);
			TestEqual(TEXT("default colour primaries 1"), (int32)Color->colourPrimaries, 1);
			TestEqual(TEXT("default transfer characteristics 1"), (int32)Color->transferCharacteristics, 1);
			TestEqual(TEXT("default matrix coefficients 1"), (int32)Color->matrixCoefficients, 1);
			TestEqual(TEXT("default limited range"), (int32)Color->videoFullRangeFlag, 0);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
