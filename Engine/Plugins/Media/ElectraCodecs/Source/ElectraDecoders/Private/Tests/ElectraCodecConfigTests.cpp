// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utilities/ElectraBitstream.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H264.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H265.h"
#include "Utils/MPEG/ElectraUtilsMPEGAudio.h"
#include "Utils/AOMedia/ElectraUtilsAV1Video.h"
#include "Utils/Google/ElectraUtilsVPxVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Codec configuration parser tests. All fixtures are small byte strings written by hand from the
	specifications (ISO/IEC 14496-10, 14496-15, 23008-2, 14496-3, AV1 and VP9 ISOBMFF bindings).
	No decoder is created and no media is decoded.
*/
namespace ElectraCodecConfigTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// H.264 High profile, level 4.0, 4:2:0, 1920x1088 coded with 8 lines bottom crop, VUI with square pixels,
	// BT.709 colour, timing 60000/1001 and bitstream restriction (2 reorder frames, 4 frame buffers).
	const uint8 SPS_High1080p[] = { 0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x5a, 0x80, 0x80, 0x80, 0xa0, 0x00, 0x00, 0x7d, 0x20, 0x00, 0x1d, 0x4c, 0x11, 0xe3, 0x86, 0x32, 0xc0 };
	// Same as above without VUI, with a sequence scaling matrix: list 0 explicit flat 16, list 6 uses the default, others absent.
	const uint8 SPS_HighScaling[] = { 0x67, 0x64, 0x00, 0x28, 0xad, 0x84, 0x3f, 0xff, 0x82, 0x11, 0x6c, 0xa0, 0x3c, 0x01, 0x13, 0xf2, 0xa0 };
	// Constrained baseline, level 3.0, 640x368 coded with 8 lines bottom crop.
	const uint8 SPS_Baseline640[] = { 0x67, 0x42, 0xc0, 0x1e, 0xec, 0xa0, 0x50, 0x17, 0xfc, 0xa8 };
	// High 4:4:4 (chroma_format_idc 3), 1920x1088 coded, frame_crop_bottom_offset 8.
	const uint8 SPS_444[] = { 0x67, 0xf4, 0x00, 0x28, 0x91, 0x9b, 0x28, 0x0f, 0x00, 0x44, 0xfc, 0x4a };
	// High 4:2:2 (chroma_format_idc 2), 1920x1088 coded, frame_crop_right_offset 2, frame_crop_bottom_offset 8.
	const uint8 SPS_422[] = { 0x67, 0x7a, 0x00, 0x28, 0xbc, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xb8, 0x94 };
	// High profile monochrome (chroma_format_idc 0), 1920x1088 coded, frame_crop_right_offset 2, frame_crop_bottom_offset 8.
	const uint8 SPS_Mono[] = { 0x67, 0x64, 0x00, 0x28, 0xf3, 0x65, 0x01, 0xe0, 0x08, 0x9e, 0xe2, 0x50 };
	// High profile 4:2:0 field coded (frame_mbs_only_flag 0), 120x34 map units = 1920x1088, frame_crop_bottom_offset 2.
	const uint8 SPS_Field[] = { 0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x04, 0x4f, 0xda };
	const uint8 PPS_High[] = { 0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0 };
	const uint8 PPS_Baseline[] = { 0x68, 0xce, 0x3c, 0x80 };

	// H.265 Main, level 4.0, progressive + frame only, 1920x1088 coded with conformance window bottom 4 (8 lines), VUI timing 60000/1001.
	const uint8 VPS_Main[] = { 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0xc0, 0x90 };
	const uint8 SPS_Main[] = { 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x11, 0x07, 0xcb, 0x96, 0x57, 0x92, 0x4d, 0xaf, 0x01, 0x6a, 0x02, 0x02, 0x02, 0x08, 0x00, 0x00, 0x1f, 0x48, 0x00, 0x07, 0x53, 0x00, 0x40 };
	const uint8 PPS_Main[] = { 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40 };

	// AV1 sequence header OBU (with size field): profile 0, level index 8, 1920x1080, 10 bit, BT.2020 / PQ / BT.2020 NCL.
	const uint8 AV1_SequenceHeaderOBU[] = { 0x0a, 0x0e, 0x00, 0x00, 0x00, 0x42, 0xab, 0xbf, 0xc3, 0x73, 0xff, 0xe7, 0x42, 0x44, 0x02, 0x41 };

	void Append(TArray<uint8>& Out, std::initializer_list<uint8> Bytes)
	{
		Out.Append(Bytes.begin(), (int32)Bytes.size());
	}
	void Append(TArray<uint8>& Out, const uint8* Data, int32 Num)
	{
		Out.Append(Data, Num);
	}
	void AppendLen16(TArray<uint8>& Out, const uint8* Data, int32 Num)
	{
		Out.Add((uint8)(Num >> 8));
		Out.Add((uint8)(Num & 255));
		Out.Append(Data, Num);
	}

	// AVCDecoderConfigurationRecord (ISO/IEC 14496-15 5.3.2.1) with the given SPS and PPS and 4 byte NAL lengths.
	TArray<uint8> MakeAvcC(const uint8* SPS, int32 SPSLen, const uint8* PPS, int32 PPSLen, bool bWithHighProfileFields)
	{
		TArray<uint8> R;
		Append(R, { 0x01, SPS[1], SPS[2], SPS[3], 0xff, 0xe1 });
		AppendLen16(R, SPS, SPSLen);
		Append(R, { 0x01 });
		AppendLen16(R, PPS, PPSLen);
		if (bWithHighProfileFields)
		{
			// chroma_format 1, bit depths 8, no SPS extensions, reserved bits set.
			Append(R, { 0xfd, 0xf8, 0xf8, 0x00 });
		}
		return R;
	}

	// HEVCDecoderConfigurationRecord (ISO/IEC 14496-15 8.3.2.1) for the Main fixture with VPS, SPS and PPS arrays.
	TArray<uint8> MakeHvcC()
	{
		TArray<uint8> R;
		Append(R, { 0x01, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 0x03 });
		Append(R, { 0xa0, 0x00, 0x01 });
		AppendLen16(R, VPS_Main, sizeof(VPS_Main));
		Append(R, { 0xa1, 0x00, 0x01 });
		AppendLen16(R, SPS_Main, sizeof(SPS_Main));
		Append(R, { 0xa2, 0x00, 0x01 });
		AppendLen16(R, PPS_Main, sizeof(PPS_Main));
		return R;
	}

	// Writes ue(v) exp-Golomb codes (ISO/IEC 14496-10 9.1).
	void PutUE(Electra::FBitstreamWriter& W, uint32 Value)
	{
		const uint64 V = (uint64)Value + 1;
		const uint32 NumBits = FPlatformMath::FloorLog2_64(V) + 1;
		if (NumBits > 1)
		{
			W.PutBits(0, NumBits - 1);
		}
		W.PutBits64(V, NumBits);
	}

	bool ParseSPS264(ElectraDecodersUtil::MPEG::H264::FSequenceParameterSet& OutSPS, const uint8* Data, int32 Num)
	{
		return ElectraDecodersUtil::MPEG::H264::ParseSequenceParameterSet(OutSPS, Data, (uint64)Num);
	}
}

using namespace ElectraCodecConfigTests;

/* ---------------------------------------------------------------- H.264 ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264ExpGolombTest, "Media.ElectraCodecs.Contract.H264.ExpGolomb", TestFlags)
bool FElectraH264ExpGolombTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	const uint32 Values[] = { 0, 1, 2, 3, 7, 254, 255, 65535, 0x7fffffffu, 0xfffffffdu, 0xfffffffeu };
	Electra::FBitstreamWriter W;
	for(uint32 V : Values)
	{
		PutUE(W, V);
	}
	// se(v) codes 1..4 map to 1, -1, 2, -2; the two largest codes map to the int32 extremes.
	for(uint32 C : { 1u, 2u, 3u, 4u, 0xfffffffdu, 0xfffffffeu })
	{
		PutUE(W, C);
	}
	W.PutBits(1, 1);
	W.AlignToBytes(0);
	TArray<uint8> Bits;
	W.GetArray(Bits);

	FBitstreamReaderH264 Reader(Bits.GetData(), Bits.Num());
	for(uint32 V : Values)
	{
		TestEqual(FString::Printf(TEXT("ue(v) %u"), V), Reader.ue_v(), V);
	}
	TestEqual(TEXT("se(v) 1"), Reader.se_v(), 1);
	TestEqual(TEXT("se(v) 2"), Reader.se_v(), -1);
	TestEqual(TEXT("se(v) 3"), Reader.se_v(), 2);
	TestEqual(TEXT("se(v) 4"), Reader.se_v(), -2);
	TestEqual(TEXT("se(v) largest odd code"), Reader.se_v(), (int32)2147483647);
	TestEqual(TEXT("se(v) largest even code"), Reader.se_v(), (int32)-2147483647);
	TestFalse(TEXT("No run over"), Reader.RanOver());
	TestFalse(TEXT("Only the stop bit remains"), Reader.more_rbsp_data());

	// A code whose suffix is cut off by the end of the data returns 0.
	const uint8 Cut[] = { 0x01 };
	FBitstreamReaderH264 CutReader(Cut, sizeof(Cut));
	TestEqual(TEXT("Truncated ue(v) returns 0"), CutReader.ue_v(), 0u);
	TestEqual(TEXT("Truncated ue(v) consumed the data"), CutReader.GetRemainingBits(), (uint64)0);

	const uint8 More[] = { 0xc0 };
	FBitstreamReaderH264 MoreReader(More, sizeof(More));
	TestTrue(TEXT("One data bit before the stop bit is more data"), MoreReader.more_rbsp_data());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264EmulationPreventionTest, "Media.ElectraCodecs.Contract.H264.EmulationPrevention", TestFlags)
bool FElectraH264EmulationPreventionTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	// 00 00 03 is removed when followed by 00..03, also back to back and at the very end.
	const uint8 EBSP[] = { 0x25, 0x00, 0x00, 0x03, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x03, 0x7f, 0x00, 0x00, 0x04, 0x00, 0x00, 0x03 };
	const uint8 RBSP[] = { 0x25, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0x7f, 0x00, 0x00, 0x04, 0x00, 0x00 };
	TUniquePtr<FRBSP> R = MakeRBSP(EBSP, sizeof(EBSP));
	TestEqual(TEXT("RBSP size"), R->Data.Num(), (int32)sizeof(RBSP));
	if (R->Data.Num() == (int32)sizeof(RBSP))
	{
		TestTrue(TEXT("RBSP bytes"), FMemory::Memcmp(R->Data.GetData(), RBSP, sizeof(RBSP)) == 0);
	}
	TestEqual(TEXT("Number of removed bytes"), R->RemovedAtSrc.Num(), 4);
	if (R->RemovedAtSrc.Num() == 4)
	{
		TestEqual(TEXT("Removed at 3"), R->RemovedAtSrc[0], (uint64)3);
		TestEqual(TEXT("Removed at 7"), R->RemovedAtSrc[1], (uint64)7);
		TestEqual(TEXT("Removed at 10"), R->RemovedAtSrc[2], (uint64)10);
		TestEqual(TEXT("Removed at 18"), R->RemovedAtSrc[3], (uint64)18);
	}
	// Nothing to remove.
	const uint8 Plain[] = { 0x00, 0x00, 0x04, 0x03, 0x00, 0x01 };
	TUniquePtr<FRBSP> P = MakeRBSP(Plain, sizeof(Plain));
	TestEqual(TEXT("Unchanged size"), P->Data.Num(), (int32)sizeof(Plain));
	TestEqual(TEXT("Nothing removed"), P->RemovedAtSrc.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264AnnexBNalSplitTest, "Media.ElectraCodecs.Contract.H264.AnnexBNalSplit", TestFlags)
bool FElectraH264AnnexBNalSplitTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	// 4 byte start code SPS, 3 byte start code PPS, 4 byte start code IDR slice.
	TArray<uint8> Stream;
	Append(Stream, { 0, 0, 0, 1 });
	Append(Stream, SPS_High1080p, sizeof(SPS_High1080p));
	Append(Stream, { 0, 0, 1 });
	Append(Stream, PPS_High, sizeof(PPS_High));
	Append(Stream, { 0, 0, 0, 1, 0x65, 0x88, 0x84, 0x00, 0x33 });
	TArray<FNaluInfo> NALUs;
	TestTrue(TEXT("Parse succeeds"), ParseBitstreamForNALUs(NALUs, Stream.GetData(), Stream.Num()));
	TestEqual(TEXT("Three NAL units"), NALUs.Num(), 3);
	if (NALUs.Num() == 3)
	{
		TestEqual(TEXT("SPS offset"), NALUs[0].Offset, (uint64)0);
		TestEqual(TEXT("SPS start code length"), (int32)NALUs[0].UnitLength, 4);
		TestEqual(TEXT("SPS size"), NALUs[0].Size, (uint64)sizeof(SPS_High1080p));
		TestEqual(TEXT("SPS type"), (int32)NALUs[0].Type, 7);
		TestEqual(TEXT("SPS ref idc"), (int32)NALUs[0].RefIdc, 3);
		TestEqual(TEXT("PPS offset"), NALUs[1].Offset, (uint64)(4 + sizeof(SPS_High1080p)));
		TestEqual(TEXT("PPS start code length"), (int32)NALUs[1].UnitLength, 3);
		TestEqual(TEXT("PPS size"), NALUs[1].Size, (uint64)sizeof(PPS_High));
		TestEqual(TEXT("PPS type"), (int32)NALUs[1].Type, 8);
		TestEqual(TEXT("IDR start code length"), (int32)NALUs[2].UnitLength, 4);
		TestEqual(TEXT("IDR size"), NALUs[2].Size, (uint64)5);
		TestEqual(TEXT("IDR type"), (int32)NALUs[2].Type, 5);
	}

	AddExpectedErrorPlain(TEXT("Forbidden zero bit in NAL header is not zero"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("No NALUs found in bitstream"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedErrorPlain(TEXT("Bitstream too short to parse for NALUs"), EAutomationExpectedErrorFlags::Contains, 1);
	const uint8 Forbidden[] = { 0, 0, 1, 0xe7, 0x42 };
	const uint8 NoStartCode[] = { 0x67, 0x42, 0x00, 0x1e, 0x02 };
	const uint8 TooShort[] = { 0, 1 };
	TArray<FNaluInfo> Bad;
	TestFalse(TEXT("Forbidden zero bit set is rejected"), ParseBitstreamForNALUs(Bad, Forbidden, sizeof(Forbidden)));
	Bad.Empty();
	TestFalse(TEXT("Data without start code is rejected"), ParseBitstreamForNALUs(Bad, NoStartCode, sizeof(NoStartCode)));
	Bad.Empty();
	TestFalse(TEXT("Data shorter than a start code is rejected"), ParseBitstreamForNALUs(Bad, TooShort, sizeof(TooShort)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264AvcCParseTest, "Media.ElectraCodecs.Contract.H264.AvcCParse", TestFlags)
bool FElectraH264AvcCParseTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	const TArray<uint8> AvcC = MakeAvcC(SPS_High1080p, sizeof(SPS_High1080p), PPS_High, sizeof(PPS_High), true);
	FAVCDecoderConfigurationRecord Rec;
	TestTrue(TEXT("Parse succeeds"), Rec.Parse(AvcC));
	TestEqual(TEXT("Profile"), (int32)Rec.GetAVCProfileIndication(), 100);
	TestEqual(TEXT("Compatibility"), (int32)Rec.GetProfileCompatibility(), 0);
	TestEqual(TEXT("Level"), (int32)Rec.GetAVCLevelIndication(), 40);
	TestEqual(TEXT("Chroma format"), (int32)Rec.GetChromaFormat(), 1);
	TestEqual(TEXT("Luma bit depth"), (int32)Rec.GetBitDepthLuma(), 8);
	TestEqual(TEXT("Chroma bit depth"), (int32)Rec.GetBitDepthChroma(), 8);
	TestEqual(TEXT("Codec string"), Rec.GetCodecSpecifierRFC6381(TEXT("avc1")), FString(TEXT("avc1.640028")));
	TestEqual(TEXT("Raw data kept"), Rec.GetRawData().Num(), AvcC.Num());
	TestEqual(TEXT("One SPS"), Rec.GetSequenceParameterSets().Num(), 1);
	TestEqual(TEXT("One PPS"), Rec.GetPictureParameterSets().Num(), 1);
	if (Rec.GetSequenceParameterSets().Num() == 1)
	{
		TestTrue(TEXT("SPS bytes"), Rec.GetSequenceParameterSets()[0] == TArray<uint8>(SPS_High1080p, sizeof(SPS_High1080p)));
	}
	TArray<uint8> ExpectedCSD;
	Append(ExpectedCSD, { 0, 0, 0, 1 });
	Append(ExpectedCSD, SPS_High1080p, sizeof(SPS_High1080p));
	Append(ExpectedCSD, { 0, 0, 0, 1 });
	Append(ExpectedCSD, PPS_High, sizeof(PPS_High));
	TestTrue(TEXT("Codec specific data is Annex B SPS + PPS"), Rec.GetCodecSpecificData() == ExpectedCSD);

	// Baseline record without the high profile trailer.
	const TArray<uint8> AvcCBase = MakeAvcC(SPS_Baseline640, sizeof(SPS_Baseline640), PPS_Baseline, sizeof(PPS_Baseline), false);
	FAVCDecoderConfigurationRecord RecBase;
	TestTrue(TEXT("Baseline parse succeeds"), RecBase.Parse(AvcCBase));
	TestEqual(TEXT("Baseline codec string"), RecBase.GetCodecSpecifierRFC6381(TEXT("avc3")), FString(TEXT("avc3.42c01e")));

	// Every cut inside the mandatory part must be rejected.
	const int32 MandatoryLen = AvcC.Num() - 4;
	for(int32 Len=1; Len<MandatoryLen; ++Len)
	{
		FAVCDecoderConfigurationRecord Cut;
		if (Cut.Parse(TConstArrayView<uint8>(AvcC.GetData(), Len)))
		{
			AddError(FString::Printf(TEXT("avcC cut to %d of %d bytes was accepted"), Len, AvcC.Num()));
			break;
		}
	}
	TArray<uint8> WrongVersion = AvcC;
	WrongVersion[0] = 2;
	FAVCDecoderConfigurationRecord RecWrong;
	TestFalse(TEXT("configurationVersion 2 is rejected"), RecWrong.Parse(WrongVersion));
	FAVCDecoderConfigurationRecord RecEmpty;
	TestFalse(TEXT("Empty record is rejected"), RecEmpty.Parse(TConstArrayView<uint8>()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264AvcCReparseTest, "Media.ElectraCodecs.Contract.H264.AvcCReparseReplacesState", TestFlags)
bool FElectraH264AvcCReparseTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	const TArray<uint8> AvcCHigh = MakeAvcC(SPS_High1080p, sizeof(SPS_High1080p), PPS_High, sizeof(PPS_High), true);
	const TArray<uint8> AvcCBase = MakeAvcC(SPS_Baseline640, sizeof(SPS_Baseline640), PPS_Baseline, sizeof(PPS_Baseline), false);
	FAVCDecoderConfigurationRecord Rec;
	TestTrue(TEXT("First parse succeeds"), Rec.Parse(AvcCHigh));
	TestTrue(TEXT("Second parse succeeds"), Rec.Parse(AvcCBase));
	// The record must describe only the configuration given to the last Parse() call.
	TestEqual(TEXT("One SPS after second parse"), Rec.GetSequenceParameterSets().Num(), 1);
	TestEqual(TEXT("One PPS after second parse"), Rec.GetPictureParameterSets().Num(), 1);
	TArray<uint8> ExpectedCSD;
	Append(ExpectedCSD, { 0, 0, 0, 1 });
	Append(ExpectedCSD, SPS_Baseline640, sizeof(SPS_Baseline640));
	Append(ExpectedCSD, { 0, 0, 0, 1 });
	Append(ExpectedCSD, PPS_Baseline, sizeof(PPS_Baseline));
	TestTrue(TEXT("Codec specific data holds only the second configuration"), Rec.GetCodecSpecificData() == ExpectedCSD);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264SpsHigh1080pTest, "Media.ElectraCodecs.Contract.H264.SpsHigh1080p", TestFlags)
bool FElectraH264SpsHigh1080pTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	FSequenceParameterSet SPS;
	TestTrue(TEXT("Parse succeeds"), ParseSPS264(SPS, SPS_High1080p, sizeof(SPS_High1080p)));
	TestEqual(TEXT("profile_idc"), (int32)SPS.profile_idc, 100);
	TestEqual(TEXT("level_idc"), (int32)SPS.level_idc, 40);
	TestEqual(TEXT("chroma_format_idc"), (int32)SPS.chroma_format_idc, 1);
	TestEqual(TEXT("log2_max_pic_order_cnt_lsb_minus4"), (int32)SPS.log2_max_pic_order_cnt_lsb_minus4, 2);
	TestEqual(TEXT("max_num_ref_frames"), (int32)SPS.max_num_ref_frames, 4);
	TestEqual(TEXT("Coded width"), SPS.GetWidth(), 1920);
	TestEqual(TEXT("Coded height"), SPS.GetHeight(), 1088);
	int32 W = 0, H = 0;
	SPS.GetDisplaySize(W, H);
	TestEqual(TEXT("Display width"), W, 1920);
	TestEqual(TEXT("Display height"), H, 1080);
	int32 SarW = 0, SarH = 0;
	SPS.GetAspect(SarW, SarH);
	TestEqual(TEXT("SAR width"), SarW, 1);
	TestEqual(TEXT("SAR height"), SarH, 1);
	TestEqual(TEXT("video_format"), (int32)SPS.video_format, 5);
	TestEqual(TEXT("video_full_range_flag"), (int32)SPS.video_full_range_flag, 0);
	TestEqual(TEXT("colour_primaries"), (int32)SPS.colour_primaries, 1);
	TestEqual(TEXT("transfer_characteristics"), (int32)SPS.transfer_characteristics, 1);
	TestEqual(TEXT("matrix_coefficients"), (int32)SPS.matrix_coefficients, 1);
	TestEqual(TEXT("num_units_in_tick"), (int64)SPS.num_units_in_tick, (int64)1001);
	TestEqual(TEXT("time_scale"), (int64)SPS.time_scale, (int64)60000);
	const ElectraDecodersUtil::FFractionalValue Rate = SPS.GetTiming();
	TestEqual(TEXT("Frame rate numerator"), Rate.Num, (int64)60000);
	TestEqual(TEXT("Frame rate denominator (two fields per frame)"), Rate.Denom, 2002u);
	TestEqual(TEXT("max_num_reorder_frames"), (int32)SPS.max_num_reorder_frames, 2);
	TestEqual(TEXT("max_dec_frame_buffering"), (int32)SPS.max_dec_frame_buffering, 4);
	TestEqual(TEXT("Format info"), SPS.GetFormatInfo().IsEmpty(), false);

	FSequenceParameterSet Base;
	TestTrue(TEXT("Baseline parse succeeds"), ParseSPS264(Base, SPS_Baseline640, sizeof(SPS_Baseline640)));
	TestEqual(TEXT("Baseline constraint_set0_flag"), (int32)Base.constraint_set0_flag, 1);
	TestEqual(TEXT("Baseline constraint_set1_flag"), (int32)Base.constraint_set1_flag, 1);
	TestEqual(TEXT("Baseline chroma_format_idc defaults to 1"), (int32)Base.chroma_format_idc, 1);
	Base.GetDisplaySize(W, H);
	TestEqual(TEXT("Baseline display width"), W, 640);
	TestEqual(TEXT("Baseline display height"), H, 360);
	Base.GetAspect(SarW, SarH);
	TestEqual(TEXT("No VUI means square pixels"), SarW * 1000 + SarH, 1001);
	TestEqual(TEXT("No VUI means no timing"), Base.GetTiming().Denom, 0u);

	// A PPS NAL unit is not an SPS.
	AddExpectedErrorPlain(TEXT("Not an SPS NALU"), EAutomationExpectedErrorFlags::Contains, 1);
	FSequenceParameterSet NotSPS;
	TestFalse(TEXT("PPS bytes are rejected as SPS"), ParseSPS264(NotSPS, PPS_High, sizeof(PPS_High)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264SpsScalingListsTest, "Media.ElectraCodecs.Contract.H264.SpsScalingLists", TestFlags)
bool FElectraH264SpsScalingListsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	FSequenceParameterSet SPS;
	TestTrue(TEXT("Parse succeeds"), ParseSPS264(SPS, SPS_HighScaling, sizeof(SPS_HighScaling)));
	TestEqual(TEXT("seq_scaling_matrix_present_flag"), (int32)SPS.seq_scaling_matrix_present_flag, 1);
	const uint8 ExpectedPresent[8] = { 1, 0, 0, 0, 0, 0, 1, 0 };
	for(int32 i=0; i<8; ++i)
	{
		TestEqual(FString::Printf(TEXT("seq_scaling_list_present_flag[%d]"), i), (int32)SPS.seq_scaling_list_present_flag[i], (int32)ExpectedPresent[i]);
	}
	// List 0 is explicit flat 16; lists 1 and 2 fall back to list 0 (fall-back rule A, Table 7-2).
	bool bFlat = true;
	for(int32 l=0; l<3; ++l)
	{
		for(int32 j=0; j<16; ++j)
		{
			bFlat &= SPS.ScalingList4x4[l][j] == 16;
		}
	}
	TestTrue(TEXT("Intra 4x4 lists 0..2 are flat 16"), bFlat);
	// List 3 is absent and falls back to Default_4x4_Inter (Table 7-3).
	TestEqual(TEXT("Inter 4x4 list first value"), (int32)SPS.ScalingList4x4[3][0], 10);
	TestEqual(TEXT("Inter 4x4 list last value"), (int32)SPS.ScalingList4x4[3][15], 34);
	// List 6 signals useDefaultScalingMatrixFlag, giving Default_8x8_Intra (Table 7-4).
	TestEqual(TEXT("Intra 8x8 list first value"), (int32)SPS.ScalingList8x8[0][0], 6);
	TestEqual(TEXT("Intra 8x8 list last value"), (int32)SPS.ScalingList8x8[0][63], 42);
	// Fields after the scaling matrix must still be in the right place.
	TestEqual(TEXT("Coded width after scaling lists"), SPS.GetWidth(), 1920);
	TestEqual(TEXT("Coded height after scaling lists"), SPS.GetHeight(), 1088);
	TestEqual(TEXT("Cropping flag after scaling lists"), (int32)SPS.frame_cropping_flag, 1);
	TestEqual(TEXT("Bottom crop after scaling lists"), (int32)SPS.frame_crop_bottom_offset, 4);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264CropUnitsTest, "Media.ElectraCodecs.Contract.H264.CropUnitsFollowChromaFormat", TestFlags)
bool FElectraH264CropUnitsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	// ISO/IEC 14496-10 7.4.2.1.1: CropUnitX/Y depend on ChromaArrayType and frame_mbs_only_flag.
	struct FCase
	{
		const TCHAR* Name;
		const uint8* Data;
		int32 Num;
		int32 Right;
		int32 Bottom;
	};
	const FCase Cases[] =
	{
		{ TEXT("4:4:4 (CropUnitX 1, CropUnitY 1)"), SPS_444, (int32)sizeof(SPS_444), 0, 8 },
		{ TEXT("4:2:2 (CropUnitX 2, CropUnitY 1)"), SPS_422, (int32)sizeof(SPS_422), 4, 8 },
		{ TEXT("Monochrome (CropUnitX 1, CropUnitY 1)"), SPS_Mono, (int32)sizeof(SPS_Mono), 2, 8 },
		{ TEXT("4:2:0 field coded (CropUnitX 2, CropUnitY 4)"), SPS_Field, (int32)sizeof(SPS_Field), 0, 8 },
		{ TEXT("4:2:0 frame coded (CropUnitX 2, CropUnitY 2)"), SPS_High1080p, (int32)sizeof(SPS_High1080p), 0, 8 },
	};
	for(const FCase& C : Cases)
	{
		FSequenceParameterSet SPS;
		if (!ParseSPS264(SPS, C.Data, C.Num))
		{
			AddError(FString::Printf(TEXT("%s: SPS did not parse"), C.Name));
			continue;
		}
		int32 L = -1, R = -1, T = -1, B = -1;
		SPS.GetCrop(L, R, T, B);
		TestEqual(FString::Printf(TEXT("%s: left crop"), C.Name), L, 0);
		TestEqual(FString::Printf(TEXT("%s: right crop"), C.Name), R, C.Right);
		TestEqual(FString::Printf(TEXT("%s: top crop"), C.Name), T, 0);
		TestEqual(FString::Printf(TEXT("%s: bottom crop"), C.Name), B, C.Bottom);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264FieldCodedHeightTest, "Media.ElectraCodecs.Contract.H264.FieldCodedFrameHeight", TestFlags)
bool FElectraH264FieldCodedHeightTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	// ISO/IEC 14496-10 7.4.2.1.1 equation 7-18: FrameHeightInMbs = (2 - frame_mbs_only_flag) * PicHeightInMapUnits.
	FSequenceParameterSet SPS;
	TestTrue(TEXT("Parse succeeds"), ParseSPS264(SPS, SPS_Field, sizeof(SPS_Field)));
	TestEqual(TEXT("frame_mbs_only_flag"), (int32)SPS.frame_mbs_only_flag, 0);
	TestEqual(TEXT("mb_adaptive_frame_field_flag"), (int32)SPS.mb_adaptive_frame_field_flag, 1);
	TestEqual(TEXT("pic_height_in_map_units_minus1"), (int32)SPS.pic_height_in_map_units_minus1, 33);
	TestEqual(TEXT("Coded width"), SPS.GetWidth(), 1920);
	TestEqual(TEXT("Coded frame height is two map units per macroblock row pair"), SPS.GetHeight(), 1088);
	return true;
}

/* ---------------------------------------------------------------- H.265 ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265HvcCParseTest, "Media.ElectraCodecs.Contract.H265.HvcCParse", TestFlags)
bool FElectraH265HvcCParseTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H265;
	const TArray<uint8> HvcC = MakeHvcC();
	FHEVCDecoderConfigurationRecord Rec;
	TestTrue(TEXT("Parse succeeds"), Rec.Parse(HvcC));
	TestEqual(TEXT("general_profile_space"), (int32)Rec.GetGeneralProfileSpace(), 0);
	TestEqual(TEXT("general_tier_flag"), (int32)Rec.GetGeneralTierFlag(), 0);
	TestEqual(TEXT("general_profile_idc"), (int32)Rec.GetGeneralProfileIDC(), 1);
	TestEqual(TEXT("general_profile_compatibility_flags"), Rec.GetGeneralProfileCompatibilityFlags(), 0x60000000u);
	TestEqual(TEXT("general_constraint_indicator_flags"), Rec.GetGeneralConstraintIndicatorFlags(), (uint64)0x900000000000ULL);
	TestEqual(TEXT("general_level_idc"), (int32)Rec.GetGeneralLevelIDC(), 120);
	TestEqual(TEXT("chromaFormat"), (int32)Rec.GetChromaFormat(), 1);
	TestEqual(TEXT("bitDepthLumaMinus8"), (int32)Rec.GetBitDepthLumaMinus8(), 0);
	TestEqual(TEXT("One VPS"), Rec.GetVideoParameterSets().Num(), 1);
	TestEqual(TEXT("One SPS"), Rec.GetSequenceParameterSets().Num(), 1);
	TestEqual(TEXT("Codec string"), Rec.GetCodecSpecifierRFC6381(TEXT("hvc1")), FString(TEXT("hvc1.1.6.L120.90")));
	TestEqual(TEXT("Codec string with hev1"), Rec.GetCodecSpecifierRFC6381(TEXT("hev1")), FString(TEXT("hev1.1.6.L120.90")));

	TArray<uint8> ExpectedCSD;
	for(TPair<const uint8*, int32> N : { TPair<const uint8*, int32>(VPS_Main, (int32)sizeof(VPS_Main)), TPair<const uint8*, int32>(SPS_Main, (int32)sizeof(SPS_Main)), TPair<const uint8*, int32>(PPS_Main, (int32)sizeof(PPS_Main)) })
	{
		Append(ExpectedCSD, { 0, 0, 0, 1 });
		Append(ExpectedCSD, N.Key, N.Value);
	}
	TestTrue(TEXT("Codec specific data is Annex B VPS + SPS + PPS"), Rec.GetCodecSpecificData() == ExpectedCSD);

	TestEqual(TEXT("SPS was parsed"), Rec.GetParsedSequenceParameterSets().Num(), 1);
	if (Rec.GetParsedSequenceParameterSets().Num() == 1)
	{
		const FSequenceParameterSet& SPS = Rec.GetParsedSequenceParameterSets()[0];
		TestEqual(TEXT("SPS chroma_format_idc"), (int32)SPS.chroma_format_idc, 1);
		TestEqual(TEXT("SPS coded width"), SPS.GetWidth(), 1920);
		TestEqual(TEXT("SPS coded height"), SPS.GetHeight(), 1088);
		int32 L = -1, R = -1, T = -1, B = -1;
		SPS.GetCrop(L, R, T, B);
		TestEqual(TEXT("Conformance window bottom in luma samples"), B, 8);
		int32 W = 0, H = 0;
		SPS.GetDisplaySize(W, H);
		TestEqual(TEXT("Display width"), W, 1920);
		TestEqual(TEXT("Display height"), H, 1080);
		int32 SarW = 0, SarH = 0;
		SPS.GetAspect(SarW, SarH);
		TestEqual(TEXT("Square pixels"), SarW * 1000 + SarH, 1001);
		const ElectraDecodersUtil::FFractionalValue Rate = SPS.GetTiming();
		TestEqual(TEXT("Timing numerator"), Rate.Num, (int64)60000);
		TestEqual(TEXT("Timing denominator"), Rate.Denom, 1001u);
		TestEqual(TEXT("SPS codec string"), SPS.GetRFC6381(TEXT("hvc1")), FString(TEXT("hvc1.1.6.L120.90")));
		TestEqual(TEXT("SPS colour primaries"), (int32)SPS.vui_parameters.colour_primaries, 1);
	}

	TArray<uint8> WrongVersion = HvcC;
	WrongVersion[0] = 0;
	FHEVCDecoderConfigurationRecord RecWrong;
	TestFalse(TEXT("configurationVersion 0 is rejected"), RecWrong.Parse(WrongVersion));
	FHEVCDecoderConfigurationRecord RecShort;
	TestFalse(TEXT("Record shorter than the fixed part is rejected"), RecShort.Parse(TConstArrayView<uint8>(HvcC.GetData(), 22)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265CodecStringTest, "Media.ElectraCodecs.Contract.H265.HvcCCodecString", TestFlags)
bool FElectraH265CodecStringTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H265;
	// ISO/IEC 14496-15 Annex E.3. Main 10, high tier, level 5.1, progressive + non packed + frame only, no arrays.
	const uint8 Main10[] = { 0x01, 0x22, 0x20, 0x00, 0x00, 0x00, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x99, 0xf0, 0x00, 0xfc, 0xfd, 0xfa, 0xfa, 0x00, 0x00, 0x0f, 0x00 };
	FHEVCDecoderConfigurationRecord Rec;
	TestTrue(TEXT("Parse succeeds"), Rec.Parse(TConstArrayView<uint8>(Main10, sizeof(Main10))));
	TestEqual(TEXT("Main 10 codec string"), Rec.GetCodecSpecifierRFC6381(TEXT("hev1")), FString(TEXT("hev1.2.4.H153.B0")));
	TestEqual(TEXT("bitDepthLumaMinus8"), (int32)Rec.GetBitDepthLumaMinus8(), 2);
	TestEqual(TEXT("No parameter sets"), Rec.GetCodecSpecificData().Num(), 0);

	// Profile space 1 (letter A), all constraint bytes non zero up to the 4th one; trailing zero bytes are omitted.
	const uint8 Space1[] = { 0x01, 0x41, 0x40, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x01, 0x00, 0x00, 0x5d, 0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 0x00 };
	FHEVCDecoderConfigurationRecord RecSpace;
	TestTrue(TEXT("Profile space 1 parse succeeds"), RecSpace.Parse(TConstArrayView<uint8>(Space1, sizeof(Space1))));
	TestEqual(TEXT("Profile space 1 codec string"), RecSpace.GetCodecSpecifierRFC6381(TEXT("hvc1")), FString(TEXT("hvc1.A1.2.L93.90.00.00.01")));

	// Reserved bits that are not all ones are rejected.
	TArray<uint8> BadReserved(Main10, sizeof(Main10));
	BadReserved[15] = 0x00;
	FHEVCDecoderConfigurationRecord RecBad;
	TestFalse(TEXT("Cleared reserved bits before parallelismType are rejected"), RecBad.Parse(BadReserved));
	return true;
}

/* ---------------------------------------------------------------- AAC ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAscBasicTest, "Media.ElectraCodecs.Contract.AAC.AscLowComplexityAndEscapes", TestFlags)
bool FElectraAACAscBasicTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	{
		const uint8 Asc[] = { 0x12, 0x10 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("LC parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("LC AOT"), Rec.AOT, 2u);
		TestEqual(TEXT("LC sampling index"), Rec.SamplingFrequencyIndex, 4u);
		TestEqual(TEXT("LC sampling rate"), Rec.SamplingRate, 44100u);
		TestEqual(TEXT("LC channel configuration"), Rec.ChannelConfiguration, 2u);
		TestEqual(TEXT("LC SBR not signalled"), Rec.SBRSignal, -1);
		TestEqual(TEXT("LC PS not signalled"), Rec.PSSignal, -1);
		TestEqual(TEXT("LC codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.2")));
		TestEqual(TEXT("LC format"), Rec.GetFormatInfo(), FString(TEXT("AAC")));
		TestEqual(TEXT("LC raw config kept"), Rec.GetCodecSpecificData().Num(), 2);
	}
	{
		// Object type escape (31 + 6 bits = 42, USAC), explicit 24 bit rate 44056 Hz, channel configuration 0.
		const uint8 Asc[] = { 0xf9, 0x5e, 0x01, 0x58, 0x30, 0x00 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("Escape parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("Escaped AOT"), Rec.AOT, 42u);
		TestEqual(TEXT("Explicit rate index"), Rec.SamplingFrequencyIndex, 15u);
		TestEqual(TEXT("Explicit rate"), Rec.SamplingRate, 44056u);
		TestEqual(TEXT("Channel configuration 0"), Rec.ChannelConfiguration, 0u);
		TestEqual(TEXT("Escaped codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.42")));
	}
	{
		// LC, explicit 24 bit rate 44056 Hz, mono.
		const uint8 Asc[] = { 0x17, 0x80, 0x56, 0x0c, 0x08 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("Explicit rate LC parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("Explicit rate LC rate"), Rec.SamplingRate, 44056u);
		TestEqual(TEXT("Explicit rate LC channels"), Rec.ChannelConfiguration, 1u);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAscExplicitSbrTest, "Media.ElectraCodecs.Contract.AAC.AscExplicitSbrPs", TestFlags)
bool FElectraAACAscExplicitSbrTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	{
		// ISO/IEC 14496-3 1.6.5.2 explicit hierarchical signalling: AOT 5, 24 kHz, stereo, extension 48 kHz, core AOT 2.
		const uint8 Asc[] = { 0x2b, 0x11, 0x88, 0x00 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("HE parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("HE core AOT"), Rec.AOT, 2u);
		TestEqual(TEXT("HE extension AOT"), Rec.ExtAOT, 5u);
		TestEqual(TEXT("HE core rate"), Rec.SamplingRate, 24000u);
		TestEqual(TEXT("HE extension rate"), Rec.ExtSamplingFrequency, 48000u);
		TestEqual(TEXT("HE channels"), Rec.ChannelConfiguration, 2u);
		TestEqual(TEXT("HE SBR present"), Rec.SBRSignal, 1);
		TestEqual(TEXT("HE codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.5")));
		TestEqual(TEXT("HE format"), Rec.GetFormatInfo(), FString(TEXT("HE-AAC")));

		// Building the same configuration gives the same bytes.
		FAACDecoderConfigurationRecord Built;
		TestTrue(TEXT("CreateLCASC HE"), Built.CreateLCASC(24000, 2, true, false));
		TestTrue(TEXT("CreateLCASC HE bytes"), Built.GetCodecSpecificData() == TArray<uint8>(Asc, sizeof(Asc)));
	}
	{
		// AOT 29 (SBR + PS), 24 kHz mono, extension 48 kHz.
		const uint8 Asc[] = { 0xeb, 0x09, 0x88, 0x00 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("PS parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("PS core AOT"), Rec.AOT, 2u);
		TestEqual(TEXT("PS SBR present"), Rec.SBRSignal, 1);
		TestEqual(TEXT("PS present"), Rec.PSSignal, 1);
		TestEqual(TEXT("PS channels"), Rec.ChannelConfiguration, 1u);
		TestEqual(TEXT("PS extension rate"), Rec.ExtSamplingFrequency, 48000u);
		TestEqual(TEXT("PS codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.29")));
		TestEqual(TEXT("PS format"), Rec.GetFormatInfo(), FString(TEXT("HE-AAC v2")));
		FAACDecoderConfigurationRecord Built;
		TestTrue(TEXT("CreateLCASC PS"), Built.CreateLCASC(24000, 1, true, true));
		TestTrue(TEXT("CreateLCASC PS bytes"), Built.GetCodecSpecificData() == TArray<uint8>(Asc, sizeof(Asc)));
	}
	{
		FAACDecoderConfigurationRecord Built;
		TestTrue(TEXT("CreateLCASC LC 44.1 kHz stereo"), Built.CreateLCASC(44100, 2, false, false));
		const uint8 Expected[] = { 0x12, 0x10 };
		TestTrue(TEXT("CreateLCASC LC bytes"), Built.GetCodecSpecificData() == TArray<uint8>(Expected, sizeof(Expected)));
		TestFalse(TEXT("CreateLCASC rejects 7 channels"), Built.CreateLCASC(48000, 7, false, false));
		TestFalse(TEXT("CreateLCASC rejects PS with stereo core"), Built.CreateLCASC(24000, 2, true, true));
		TestFalse(TEXT("CreateLCASC rejects rate 0"), Built.CreateLCASC(0, 2, false, false));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAscImplicitSbrTest, "Media.ElectraCodecs.Contract.AAC.AscImplicitSbr", TestFlags)
bool FElectraAACAscImplicitSbrTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	{
		// ISO/IEC 14496-3 1.6.5.3 backward compatible signalling: LC 24 kHz stereo + sync extension 0x2B7, AOT 5, SBR present, 48 kHz.
		const uint8 Asc[] = { 0x13, 0x10, 0x56, 0xe5, 0x98 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("Implicit SBR parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("Implicit SBR core AOT"), Rec.AOT, 2u);
		TestEqual(TEXT("Implicit SBR core rate"), Rec.SamplingRate, 24000u);
		TestEqual(TEXT("Implicit SBR present"), Rec.SBRSignal, 1);
		TestEqual(TEXT("Implicit SBR extension rate"), Rec.ExtSamplingFrequency, 48000u);
		TestEqual(TEXT("Implicit SBR codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.5")));
		TestEqual(TEXT("Implicit SBR format"), Rec.GetFormatInfo(), FString(TEXT("HE-AAC")));
	}
	{
		// Same with the second sync extension 0x548 and psPresentFlag 1, mono core.
		const uint8 Asc[] = { 0x13, 0x08, 0x56, 0xe5, 0x9d, 0x48, 0x80 };
		FAACDecoderConfigurationRecord Rec;
		TestTrue(TEXT("Implicit PS parse"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
		TestEqual(TEXT("Implicit PS SBR present"), Rec.SBRSignal, 1);
		TestEqual(TEXT("Implicit PS present"), Rec.PSSignal, 1);
		TestEqual(TEXT("Implicit PS format"), Rec.GetFormatInfo(), FString(TEXT("HE-AAC v2")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAscImplicitSbrAbsentTest, "Media.ElectraCodecs.Contract.AAC.AscImplicitSbrAbsent", TestFlags)
bool FElectraAACAscImplicitSbrAbsentTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	// Sync extension 0x2B7 with extensionAudioObjectType 5 but sbrPresentFlag 0 (ISO/IEC 14496-3 1.6.5.3, Table 1.15):
	// the stream is plain AAC LC, so neither the format nor the RFC 6381 codec string may claim HE-AAC.
	const uint8 Asc[] = { 0x13, 0x10, 0x56, 0xe5, 0x00 };
	FAACDecoderConfigurationRecord Rec;
	TestTrue(TEXT("Parse succeeds"), Rec.Parse(TConstArrayView<uint8>(Asc, sizeof(Asc))));
	TestEqual(TEXT("AOT"), Rec.AOT, 2u);
	TestEqual(TEXT("SBR explicitly absent"), Rec.SBRSignal, 0);
	TestEqual(TEXT("Format"), Rec.GetFormatInfo(), FString(TEXT("AAC")));
	TestEqual(TEXT("Codec string is LC"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("mp4a.40.2")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAscTruncatedTest, "Media.ElectraCodecs.Contract.AAC.AscTruncatedRejected", TestFlags)
bool FElectraAACAscTruncatedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	// An AudioSpecificConfig must hold at least audioObjectType, samplingFrequencyIndex (plus the 24 bit rate for index 15)
	// and channelConfiguration (ISO/IEC 14496-3 1.6.2.1). Shorter data must be rejected.
	struct FCase
	{
		const TCHAR* Name;
		TArray<uint8> Data;
	};
	const FCase Cases[] =
	{
		{ TEXT("One byte of an LC config"), { 0x12 } },
		{ TEXT("Escaped object type cut"), { 0xf9 } },
		{ TEXT("Explicit rate cut"), { 0x17, 0x80, 0x56 } },
		{ TEXT("Explicit SBR config cut before the core object type"), { 0x2b, 0x11 } },
	};
	for(const FCase& C : Cases)
	{
		FAACDecoderConfigurationRecord Rec;
		TestFalse(C.Name, Rec.Parse(C.Data));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACAdtsTest, "Media.ElectraCodecs.Contract.AAC.AdtsAndTables", TestFlags)
bool FElectraAACAdtsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::AACUtils;
	// ISO/IEC 14496-3 1.A.2.2: MPEG-4, no CRC, LC, 44.1 kHz, stereo, frame length 16, buffer fullness 0x7FF.
	const uint8 Hdr[] = { 0xff, 0xf1, 0x50, 0x80, 0x02, 0x1f, 0xfc };
	ADTSheader H;
	TestTrue(TEXT("ADTS parse"), ParseADTSHeader(H, TConstArrayView<uint8>(Hdr, sizeof(Hdr))));
	TestEqual(TEXT("Sync word"), (int32)H.SyncWord, 0xfff);
	TestEqual(TEXT("ID (MPEG-4)"), (int32)H.Version, 0);
	TestEqual(TEXT("Protection absent"), (int32)H.ProtectionAbsent, 1);
	TestEqual(TEXT("Profile (LC)"), (int32)H.Profile, 1);
	TestEqual(TEXT("Sampling index"), (int32)H.SamplingFrequencyIndex, 4);
	TestEqual(TEXT("Channel configuration"), (int32)H.ChannelConfiguration, 2);
	TestEqual(TEXT("Frame length"), (int32)H.FrameLength, 16);
	TestEqual(TEXT("Buffer fullness"), (int32)H.BufferFullness, 0x7ff);
	TestEqual(TEXT("Raw data blocks minus 1"), (int32)H.NumFrames, 0);
	TestEqual(TEXT("Header size"), (int32)H.HeaderSize, 7);

	const uint8 HdrCrc[] = { 0xff, 0xf8, 0x50, 0x80, 0x02, 0x1f, 0xfc, 0xbe, 0xef };
	ADTSheader HC;
	TestTrue(TEXT("ADTS with CRC parse"), ParseADTSHeader(HC, TConstArrayView<uint8>(HdrCrc, sizeof(HdrCrc))));
	TestEqual(TEXT("ID (MPEG-2)"), (int32)HC.Version, 1);
	TestEqual(TEXT("CRC value"), (int32)HC.CRCifPresent, 0xbeef);
	TestEqual(TEXT("Header size with CRC"), (int32)HC.HeaderSize, 9);

	const uint8 BadSync[] = { 0xff, 0xe1, 0x50, 0x80, 0x02, 0x1f, 0xfc };
	const uint8 BadIndex[] = { 0xff, 0xf1, 0x74, 0x80, 0x02, 0x1f, 0xfc };
	ADTSheader HB;
	TestFalse(TEXT("Bad sync rejected"), ParseADTSHeader(HB, TConstArrayView<uint8>(BadSync, sizeof(BadSync))));
	TestFalse(TEXT("Reserved sampling index 13 rejected"), ParseADTSHeader(HB, TConstArrayView<uint8>(BadIndex, sizeof(BadIndex))));
	TestFalse(TEXT("Short header rejected"), ParseADTSHeader(HB, TConstArrayView<uint8>(Hdr, 6)));

	// Table 1.19 (channel configurations) and Table 1.18 (sampling frequency index).
	const int32 Channels[16] = { 0, 1, 2, 3, 4, 5, 6, 8, 0, 0, 0, 7, 8, 24, 8, 0 };
	for(uint32 i=0; i<16; ++i)
	{
		TestEqual(FString::Printf(TEXT("Channels for configuration %u"), i), GetNumberOfChannelsFromChannelConfiguration(i), Channels[i]);
	}
	TestEqual(TEXT("Channels for configuration 16"), GetNumberOfChannelsFromChannelConfiguration(16), 0);
	const int32 Rates[16] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 0 };
	for(uint32 i=0; i<16; ++i)
	{
		TestEqual(FString::Printf(TEXT("Rate for index %u"), i), GetSampleRateFromFrequenceIndex(i), Rates[i]);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAACEsdsTest, "Media.ElectraCodecs.Contract.AAC.EsdsRoundTrip", TestFlags)
bool FElectraAACEsdsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	// ISO/IEC 14496-1 7.2.6.5: ES_Descriptor with DecoderConfigDescriptor (MPEG-4 audio, 128 kbps), DecoderSpecificInfo and SLConfig.
	const uint8 Esds[] = { 0x03, 0x19, 0x00, 0x01, 0x00, 0x04, 0x11, 0x40, 0x15, 0x00, 0x18, 0x00, 0x00, 0x01, 0xf4, 0x00, 0x00, 0x01, 0xf4, 0x00, 0x05, 0x02, 0x12, 0x10, 0x06, 0x01, 0x02 };
	FESDescriptor D;
	TestTrue(TEXT("esds parse"), D.Parse(TConstArrayView<uint8>(Esds, sizeof(Esds))));
	TestTrue(TEXT("Object type MPEG-4 audio"), D.GetObjectTypeID() == FESDescriptor::FObjectTypeID::MPEG4_Audio);
	TestTrue(TEXT("Audio stream"), D.GetStreamType() == FESDescriptor::FStreamType::AudioStream);
	TestEqual(TEXT("Buffer size"), D.GetBufferSize(), 6144u);
	TestEqual(TEXT("Max bitrate"), D.GetMaxBitrate(), 128000u);
	TestEqual(TEXT("Avg bitrate"), D.GetAvgBitrate(), 128000u);
	const uint8 Asc[] = { 0x12, 0x10 };
	TestTrue(TEXT("Decoder specific info"), D.GetCodecSpecificData() == TArray<uint8>(Asc, sizeof(Asc)));

	// The descriptor built from an ASC parses back to the same ASC.
	FAACDecoderConfigurationRecord Rec;
	TestTrue(TEXT("CreateLCASC"), Rec.CreateLCASC(48000, 6, false, false));
	const TArray<uint8> Built = Rec.CreateESDescriptor();
	FESDescriptor D2;
	TestTrue(TEXT("Built esds parses"), D2.Parse(Built));
	TestTrue(TEXT("Built esds object type"), D2.GetObjectTypeID() == FESDescriptor::FObjectTypeID::MPEG4_Audio);
	TestTrue(TEXT("Built esds keeps the ASC"), D2.GetCodecSpecificData() == Rec.GetCodecSpecificData());

	// Wrong tags are rejected.
	TArray<uint8> BadTag(Esds, sizeof(Esds));
	BadTag[0] = 0x04;
	FESDescriptor D3;
	TestFalse(TEXT("Missing ES_DescrTag rejected"), D3.Parse(BadTag));
	TArray<uint8> BadSL(Esds, sizeof(Esds));
	BadSL[sizeof(Esds) - 1] = 0x00;
	FESDescriptor D4;
	TestFalse(TEXT("SLConfig predefined 0 rejected"), D4.Parse(BadSL));
	return true;
}

/* ---------------------------------------------------------------- AV1 ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1ConfigTest, "Media.ElectraCodecs.Contract.AV1.Av1CParse", TestFlags)
bool FElectraAV1ConfigTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	{
		// AV1 ISOBMFF binding 2.3.3: marker/version, profile 0 level 8, main tier, 8 bit 4:2:0, followed by a sequence header OBU.
		TArray<uint8> Av1C;
		Append(Av1C, { 0x81, 0x08, 0x0c, 0x00 });
		Append(Av1C, AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU));
		FAV1CodecConfigurationRecord Rec;
		TestTrue(TEXT("Parse"), Rec.Parse(Av1C));
		TestEqual(TEXT("Profile"), (int32)Rec.GetProfile(), 0);
		TestEqual(TEXT("Level"), (int32)Rec.GetLevel(), 8);
		TestEqual(TEXT("Tier"), (int32)Rec.GetTier(), 0);
		TestEqual(TEXT("Bit depth"), (int32)Rec.GetBitDepth(), 8);
		TestEqual(TEXT("Subsampling x"), (int32)Rec.GetColorInfo().chromaSubsamplingX, 1);
		TestEqual(TEXT("Subsampling y"), (int32)Rec.GetColorInfo().chromaSubsamplingY, 1);
		TestEqual(TEXT("Codec string with default colour omitted"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("av01.0.08M.08")));
		TestTrue(TEXT("configOBUs are the codec specific data"), Rec.GetCodecSpecificData() == TArray<uint8>(AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU)));
	}
	{
		// Profile 2, level 13, high tier, 12 bit 4:4:4.
		const uint8 Av1C[] = { 0x81, 0x4d, 0xe0, 0x00 };
		FAV1CodecConfigurationRecord Rec;
		TestTrue(TEXT("Profile 2 parse"), Rec.Parse(TConstArrayView<uint8>(Av1C, sizeof(Av1C))));
		TestEqual(TEXT("Profile 2 bit depth"), (int32)Rec.GetBitDepth(), 12);
		TestEqual(TEXT("Profile 2 tier"), (int32)Rec.GetTier(), 1);
		TestEqual(TEXT("Profile 2 codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("av01.2.13H.12.0.000.01.01.01.0")));
		TestEqual(TEXT("No configOBUs"), Rec.GetCodecSpecificData().Num(), 0);
	}
	{
		// Profile 1 (4:4:4) with high_bitdepth is 10 bit.
		const uint8 Av1C[] = { 0x81, 0x29, 0x40, 0x00 };
		FAV1CodecConfigurationRecord Rec;
		TestTrue(TEXT("Profile 1 parse"), Rec.Parse(TConstArrayView<uint8>(Av1C, sizeof(Av1C))));
		TestEqual(TEXT("Profile 1 bit depth"), (int32)Rec.GetBitDepth(), 10);
	}
	FAV1CodecConfigurationRecord Short;
	const uint8 ShortData[] = { 0x81, 0x08, 0x0c };
	TestFalse(TEXT("Three byte record rejected"), Short.Parse(TConstArrayView<uint8>(ShortData, sizeof(ShortData))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1SequenceHeaderTest, "Media.ElectraCodecs.Contract.AV1.SequenceHeader", TestFlags)
bool FElectraAV1SequenceHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	// AV1 specification 5.5: temporal delimiter OBU, then the sequence header OBU.
	TArray<uint8> OBUs;
	Append(OBUs, { 0x12, 0x00 });
	Append(OBUs, AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU));
	FSequenceHeader SH;
	TArray<uint8> SHOBU;
	TestTrue(TEXT("Sequence header found"), FindAndParseSequenceHeader(SH, &SHOBU, OBUs.GetData(), OBUs.Num()));
	TestEqual(TEXT("seq_profile"), (int32)SH.seq_profile, 0);
	TestEqual(TEXT("still_picture"), (int32)SH.still_picture, 0);
	TestEqual(TEXT("seq_level_idx[0]"), (int32)SH.operating_points[0].seq_level_idx, 8);
	TestEqual(TEXT("seq_tier[0]"), (int32)SH.operating_points[0].seq_tier, 0);
	TestEqual(TEXT("max_frame_width_minus_1"), (int64)SH.max_frame_width_minus_1, (int64)1919);
	TestEqual(TEXT("max_frame_height_minus_1"), (int64)SH.max_frame_height_minus_1, (int64)1079);
	TestEqual(TEXT("enable_order_hint"), (int32)SH.enable_order_hint, 1);
	TestEqual(TEXT("order_hint_bits_minus_1"), (int32)SH.order_hint_bits_minus_1, 6);
	TestEqual(TEXT("enable_superres"), (int32)SH.enable_superres, 0);
	TestEqual(TEXT("enable_cdef"), (int32)SH.enable_cdef, 1);
	TestEqual(TEXT("high_bitdepth"), (int32)SH.color_config.high_bitdepth, 1);
	TestEqual(TEXT("mono_chrome"), (int32)SH.color_config.mono_chrome, 0);
	TestEqual(TEXT("color_primaries (BT.2020)"), (int32)SH.color_config.color_primaries, 9);
	TestEqual(TEXT("transfer_characteristics (PQ)"), (int32)SH.color_config.transfer_characteristics, 16);
	TestEqual(TEXT("matrix_coefficients (BT.2020 NCL)"), (int32)SH.color_config.matrix_coefficients, 9);
	TestEqual(TEXT("subsampling_x"), (int32)SH.color_config.subsampling_x, 1);
	TestEqual(TEXT("subsampling_y"), (int32)SH.color_config.subsampling_y, 1);
	TestEqual(TEXT("film_grain_params_present"), (int32)SH.film_grain_params_present, 0);
	TestTrue(TEXT("Copied OBU equals the input OBU"), SHOBU == TArray<uint8>(AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU)));

	// Without size field (last OBU in the buffer) the copy gets a size field.
	TArray<uint8> NoSize;
	Append(NoSize, { 0x08 });
	Append(NoSize, AV1_SequenceHeaderOBU + 2, sizeof(AV1_SequenceHeaderOBU) - 2);
	FSequenceHeader SH2;
	TArray<uint8> SHOBU2;
	TestTrue(TEXT("Sequence header without size field found"), FindAndParseSequenceHeader(SH2, &SHOBU2, NoSize.GetData(), NoSize.Num()));
	TestTrue(TEXT("Copy has the size field added"), SHOBU2 == TArray<uint8>(AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU)));

	// Only a temporal delimiter: no sequence header. Forbidden bit set: malformed.
	const uint8 OnlyTD[] = { 0x12, 0x00 };
	const uint8 Forbidden[] = { 0x8a, 0x00 };
	FSequenceHeader SH3;
	TestFalse(TEXT("No sequence header"), FindAndParseSequenceHeader(SH3, nullptr, OnlyTD, sizeof(OnlyTD)));
	TestFalse(TEXT("Forbidden bit rejected"), FindAndParseSequenceHeader(SH3, nullptr, Forbidden, sizeof(Forbidden)));
	// obu_size larger than the data.
	TArray<uint8> Oversize(AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU));
	Oversize[1] = 0x20;
	TestFalse(TEXT("obu_size past the end rejected"), FindAndParseSequenceHeader(SH3, nullptr, Oversize.GetData(), Oversize.Num()));
	return true;
}

/* ---------------------------------------------------------------- VP9 ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP9ConfigTest, "Media.ElectraCodecs.Contract.VP9.VpcCParse", TestFlags)
bool FElectraVP9ConfigTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::VPxVideo;
	{
		// VP codec ISO media binding, VPCodecConfigurationRecord: profile 0, level 3.1, 8 bit, 4:2:0 colocated, BT.709 limited range.
		const uint8 VpcC[] = { 0x00, 0x1f, 0x82, 0x01, 0x01, 0x01, 0x00, 0x00 };
		FVPCodecConfigurationRecord Rec;
		TestTrue(TEXT("Parse"), Rec.Parse(9, TConstArrayView<uint8>(VpcC, sizeof(VpcC))));
		TestEqual(TEXT("Profile"), (int32)Rec.GetProfile(), 0);
		TestEqual(TEXT("Level"), (int32)Rec.GetLevel(), 31);
		TestEqual(TEXT("Bit depth"), (int32)Rec.GetBitDepth(), 8);
		TestEqual(TEXT("Codec string with defaults omitted"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("vp09.00.31.08")));
	}
	{
		// Profile 2, level 1, 10 bit, BT.2020 / PQ / BT.2020 NCL.
		const uint8 VpcC[] = { 0x02, 0x0a, 0xa2, 0x09, 0x10, 0x09, 0x00, 0x00 };
		FVPCodecConfigurationRecord Rec;
		TestTrue(TEXT("HDR parse"), Rec.Parse(9, TConstArrayView<uint8>(VpcC, sizeof(VpcC))));
		TestEqual(TEXT("HDR transfer"), (int32)Rec.GetColorInfo().transferCharacteristics, 16);
		TestEqual(TEXT("HDR codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("vp09.02.10.10.01.09.16.09.00")));
	}
	{
		// VP8 uses the same record.
		const uint8 VpcC[] = { 0x00, 0x00, 0x82, 0x01, 0x01, 0x01, 0x00, 0x00 };
		FVPCodecConfigurationRecord Rec;
		TestTrue(TEXT("VP8 parse"), Rec.Parse(8, TConstArrayView<uint8>(VpcC, sizeof(VpcC))));
		TestEqual(TEXT("VP8 codec string"), Rec.GetCodecSpecifierRFC6381(), FString(TEXT("vp08.00.00.08")));
	}
	const uint8 BadLevel[] = { 0x00, 0x0c, 0x82, 0x01, 0x01, 0x01, 0x00, 0x00 };
	const uint8 BadDepth[] = { 0x00, 0x1f, 0x92, 0x01, 0x01, 0x01, 0x00, 0x00 };
	const uint8 BadProfile[] = { 0x04, 0x1f, 0x82, 0x01, 0x01, 0x01, 0x00, 0x00 };
	const uint8 BadChroma[] = { 0x00, 0x1f, 0x88, 0x01, 0x01, 0x01, 0x00, 0x00 };
	FVPCodecConfigurationRecord Bad;
	TestFalse(TEXT("Level 1.2 rejected"), Bad.Parse(9, TConstArrayView<uint8>(BadLevel, sizeof(BadLevel))));
	TestFalse(TEXT("Bit depth 9 rejected"), Bad.Parse(9, TConstArrayView<uint8>(BadDepth, sizeof(BadDepth))));
	TestFalse(TEXT("Profile 4 rejected"), Bad.Parse(9, TConstArrayView<uint8>(BadProfile, sizeof(BadProfile))));
	TestFalse(TEXT("Chroma subsampling 4 rejected"), Bad.Parse(9, TConstArrayView<uint8>(BadChroma, sizeof(BadChroma))));
	TestFalse(TEXT("Seven byte record rejected"), Bad.Parse(9, TConstArrayView<uint8>(BadLevel, 7)));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
