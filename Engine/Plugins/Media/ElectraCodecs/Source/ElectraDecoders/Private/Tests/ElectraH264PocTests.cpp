// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H264.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	H.264 picture order count and decoded picture buffer simulation tests (ISO/IEC 14496-10 sections 8.2.1,
	8.2.4 and 8.2.5). The parameter sets and slice headers are filled in directly, so no bitstream is parsed
	and no decoder is created.
*/
namespace ElectraH264PocTests
{
	using namespace ElectraDecodersUtil::MPEG::H264;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	constexpr uint8 NalSliceNonIDR = 1;
	constexpr uint8 NalSliceIDR = 5;

	// POC type 0 with a 4 bit pic_order_cnt_lsb (MaxPicOrderCntLsb 16), 4 bit frame_num (MaxFrameNum 16),
	// one reference frame and a DPB of two frames from the VUI bitstream restriction.
	void MakeParameterSets(FSequenceParameterSet& OutSPS, FPictureParameterSet& OutPPS)
	{
		OutSPS.Reset();
		OutSPS.profile_idc = 100;
		OutSPS.level_idc = 40;
		OutSPS.pic_width_in_mbs_minus1 = 19;
		OutSPS.pic_height_in_map_units_minus1 = 14;
		OutSPS.frame_mbs_only_flag = 1;
		OutSPS.log2_max_frame_num_minus4 = 0;
		OutSPS.pic_order_cnt_type = 0;
		OutSPS.log2_max_pic_order_cnt_lsb_minus4 = 0;
		OutSPS.max_num_ref_frames = 1;
		OutSPS.vui_parameters_present_flag = 1;
		OutSPS.bitstream_restriction_flag = 1;
		OutSPS.max_dec_frame_buffering = 2;
		OutPPS.Reset();
	}

	FSliceHeader MakeSlice(uint32 InSliceType, uint32 InFrameNum, uint32 InPocLsb)
	{
		FSliceHeader Slice;
		Slice.slice_type = InSliceType;
		Slice.frame_num = InFrameNum;
		Slice.pic_order_cnt_lsb = InPocLsb;
		return Slice;
	}

	FOutputFrameInfo MakeInfo(uint64 InId)
	{
		FOutputFrameInfo Info;
		Info.UserValue0 = InId;
		Info.PTS = FTimespan::FromMilliseconds((double)InId);
		return Info;
	}

	// Runs BeginFrame, HandleMissingFrames and UpdatePOC for one picture. Returns false at the first failing step.
	bool StartPicture(FSlicePOCVars& InOutPOC, TArray<FOutputFrameInfo>& OutOutputs, TArray<FOutputFrameInfo>& OutUnrefs, uint8 InNalType, uint8 InRefIdc, const FSliceHeader& InSlice, const FSequenceParameterSet& InSPS, const FPictureParameterSet& InPPS)
	{
		return InOutPOC.BeginFrame(InNalType, InRefIdc, InSlice, InSPS, InPPS)
			&& InOutPOC.HandleMissingFrames(OutOutputs, OutUnrefs, InNalType, InRefIdc, InSlice, InSPS)
			&& InOutPOC.UpdatePOC(InNalType, InRefIdc, InSlice, InSPS);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264PocOutputOrderTest, "Media.ElectraCodecs.Contract.H264POC.FramesLeaveTheBufferInPictureOrder", ElectraH264PocTests::TestFlags)
bool FElectraH264PocOutputOrderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH264PocTests;
	FSequenceParameterSet SPS;
	FPictureParameterSet PPS;
	MakeParameterSets(SPS, PPS);
	TestEqual(TEXT("DPB size comes from max_dec_frame_buffering"), SPS.GetDPBSize(), 2);

	FSlicePOCVars POC;
	TArray<FOutputFrameInfo> Outputs, Unrefs;

	// Decode order I(POC 0), P(POC 4), non-reference B(POC 2). Display order is I, B, P.
	const FSliceHeader SliceI = MakeSlice(7, 0, 0);
	TestTrue(TEXT("IDR picture starts"), StartPicture(POC, Outputs, Unrefs, NalSliceIDR, 3, SliceI, SPS, PPS));
	TestEqual(TEXT("IDR frame POC"), POC.GetFramePOC(), 0);
	TArray<FSlicePOCVars::FReferenceFrameListEntry> List0, List1;
	TestTrue(TEXT("I slice reference lists"), POC.GetReferenceFrameLists(List0, List1, SliceI));
	TestEqual(TEXT("I slice has no list 0"), List0.Num(), 0);
	TestEqual(TEXT("I slice has no list 1"), List1.Num(), 0);
	TestTrue(TEXT("IDR picture ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(0), NalSliceIDR, 3, SliceI, false));
	TestEqual(TEXT("Nothing is output after the IDR"), Outputs.Num(), 0);

	TArray<FSlicePOCVars::FReferenceFrameListEntry> Current;
	POC.GetCurrentReferenceFrames(Current);
	TestEqual(TEXT("The IDR is the only reference frame"), Current.Num(), 1);

	const FSliceHeader SliceP = MakeSlice(5, 1, 4);
	TestTrue(TEXT("P picture starts"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceP, SPS, PPS));
	TestEqual(TEXT("P frame POC"), POC.GetFramePOC(), 4);
	TestTrue(TEXT("P slice reference lists"), POC.GetReferenceFrameLists(List0, List1, SliceP));
	if (TestTrue(TEXT("P slice references the IDR"), List0.Num() >= 1))
	{
		TestEqual(TEXT("List 0 entry is the IDR"), List0[0].FramePOC, 0);
		TestEqual(TEXT("List 0 entry user value"), List0[0].UserFrameInfo.UserValue0, (uint64)0);
		TestTrue(TEXT("Entry equals itself"), List0[0] == Current[0]);
		TestTrue(TEXT("Entry differs from an empty entry"), List0[0] != FSlicePOCVars::FReferenceFrameListEntry());
	}
	TestTrue(TEXT("P picture ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(4), NalSliceNonIDR, 2, SliceP, false));
	TestEqual(TEXT("Nothing is output while the DPB has room"), Outputs.Num(), 0);

	const FSliceHeader SliceB = MakeSlice(6, 2, 2);
	TestTrue(TEXT("B picture starts"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 0, SliceB, SPS, PPS));
	TestEqual(TEXT("B frame POC"), POC.GetFramePOC(), 2);
	TestTrue(TEXT("B picture ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(2), NalSliceNonIDR, 0, SliceB, false));
	if (TestEqual(TEXT("A full DPB outputs one frame"), Outputs.Num(), 1))
	{
		TestEqual(TEXT("The smallest POC is output first"), Outputs[0].UserValue0, (uint64)0);
	}

	TArray<FOutputFrameInfo> Remaining, RemainingUnrefs;
	POC.Flush(Remaining, RemainingUnrefs);
	if (TestEqual(TEXT("Flush outputs the two remaining frames"), Remaining.Num(), 2))
	{
		TestEqual(TEXT("B is output before P"), Remaining[0].UserValue0, (uint64)2);
		TestEqual(TEXT("P is output last"), Remaining[1].UserValue0, (uint64)4);
	}
	TestEqual(TEXT("Every flushed frame is released"), RemainingUnrefs.Num(), 2);
	TestEqual(TEXT("Flush resets the POC"), POC.GetFramePOC(), 0);
	TestTrue(TEXT("No error was recorded"), POC.GetLastError().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264PocLsbWrapTest, "Media.ElectraCodecs.Contract.H264POC.LsbWrapAndBottomFieldOffset", ElectraH264PocTests::TestFlags)
bool FElectraH264PocLsbWrapTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH264PocTests;
	FSequenceParameterSet SPS;
	FPictureParameterSet PPS;
	MakeParameterSets(SPS, PPS);
	FSlicePOCVars POC;
	TArray<FOutputFrameInfo> Outputs, Unrefs;

	TestTrue(TEXT("IDR"), StartPicture(POC, Outputs, Unrefs, NalSliceIDR, 3, MakeSlice(7, 0, 0), SPS, PPS));
	TestTrue(TEXT("P lsb 6"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, MakeSlice(5, 1, 6), SPS, PPS));
	TestEqual(TEXT("POC 6"), POC.GetFramePOC(), 6);
	TestTrue(TEXT("P lsb 12"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, MakeSlice(5, 2, 12), SPS, PPS));
	TestEqual(TEXT("POC 12"), POC.GetFramePOC(), 12);

	// 8.2.1.1: lsb going from 12 to 2 is a step of more than MaxPicOrderCntLsb / 2 back, so the msb grows by 16.
	TestTrue(TEXT("P lsb 2 after wrap"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, MakeSlice(5, 3, 2), SPS, PPS));
	TestEqual(TEXT("POC continues across the lsb wrap"), POC.GetFramePOC(), 18);
	TestEqual(TEXT("Top POC after wrap"), POC.GetTopPOC(), 18);
	TestEqual(TEXT("Bottom POC equals top without offset"), POC.GetBottomPOC(), 18);

	// A frame with delta_pic_order_cnt_bottom -1: BottomPOC = TopPOC - 1 and the frame POC is the smaller one.
	FSliceHeader SliceBottom = MakeSlice(5, 4, 4);
	SliceBottom.delta_pic_order_cnt_bottom = -1;
	TestTrue(TEXT("P with bottom offset"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceBottom, SPS, PPS));
	TestEqual(TEXT("Top POC"), POC.GetTopPOC(), 20);
	TestEqual(TEXT("Bottom POC"), POC.GetBottomPOC(), 19);
	TestEqual(TEXT("Frame POC is the smaller field POC"), POC.GetFramePOC(), 19);

	// Undo returns to the values of the previous picture.
	POC.UndoPOCUpdate();
	TestEqual(TEXT("Undo restores the previous frame POC"), POC.GetFramePOC(), 18);
	TestEqual(TEXT("Undo restores the previous bottom POC"), POC.GetBottomPOC(), 18);
	TestEqual(TEXT("No outputs without EndFrame"), Outputs.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264PocMmco5Test, "Media.ElectraCodecs.Contract.H264POC.MemoryManagementOperation5StartsANewPocPeriod", ElectraH264PocTests::TestFlags)
bool FElectraH264PocMmco5Test::RunTest(const FString& Parameters)
{
	using namespace ElectraH264PocTests;
	FSequenceParameterSet SPS;
	FPictureParameterSet PPS;
	MakeParameterSets(SPS, PPS);
	FSlicePOCVars POC;
	TArray<FOutputFrameInfo> Outputs, Unrefs;

	const FSliceHeader SliceI = MakeSlice(7, 0, 0);
	TestTrue(TEXT("IDR"), StartPicture(POC, Outputs, Unrefs, NalSliceIDR, 3, SliceI, SPS, PPS));
	TestTrue(TEXT("IDR ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(100), NalSliceIDR, 3, SliceI, false));

	// 8.2.5.4 / 8.2.1: memory_management_control_operation 5 marks every reference unused, outputs the
	// earlier pictures and makes the POC of the current picture 0 for the pictures that follow.
	FSliceHeader SliceM = MakeSlice(5, 1, 4);
	SliceM.adaptive_ref_pic_marking_mode_flag = 1;
	FSliceHeader::MemoryManagementControl_t& Mmco = SliceM.MemoryManagementControl.AddDefaulted_GetRef();
	Mmco.memory_management_control_operation = 5;
	TestTrue(TEXT("MMCO 5 picture starts"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceM, SPS, PPS));
	TestEqual(TEXT("MMCO 5 picture POC before marking"), POC.GetFramePOC(), 4);
	TestTrue(TEXT("MMCO 5 picture ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(101), NalSliceNonIDR, 2, SliceM, false));
	TestEqual(TEXT("Top POC is 0 after MMCO 5"), POC.GetTopPOC(), 0);
	if (TestEqual(TEXT("MMCO 5 outputs the earlier picture"), Outputs.Num(), 1))
	{
		TestEqual(TEXT("The IDR is output"), Outputs[0].UserValue0, (uint64)100);
	}

	// The next picture continues with frame_num 1 and its POC counts from the MMCO 5 picture.
	const FSliceHeader SliceP = MakeSlice(5, 1, 2);
	TestTrue(TEXT("Picture after MMCO 5 starts"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceP, SPS, PPS));
	TestEqual(TEXT("POC after MMCO 5"), POC.GetFramePOC(), 2);
	TestTrue(TEXT("Picture after MMCO 5 ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(102), NalSliceNonIDR, 2, SliceP, false));

	TArray<FOutputFrameInfo> Remaining, RemainingUnrefs;
	POC.Flush(Remaining, RemainingUnrefs);
	if (TestEqual(TEXT("Two pictures remain"), Remaining.Num(), 2))
	{
		TestEqual(TEXT("MMCO 5 picture is output first"), Remaining[0].UserValue0, (uint64)101);
		TestEqual(TEXT("Following picture is output last"), Remaining[1].UserValue0, (uint64)102);
	}
	TestTrue(TEXT("No error was recorded"), POC.GetLastError().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264PocListModificationTest, "Media.ElectraCodecs.Contract.H264POC.ListModificationMovesPictureToFront", ElectraH264PocTests::TestFlags)
bool FElectraH264PocListModificationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH264PocTests;
	FSequenceParameterSet SPS;
	FPictureParameterSet PPS;
	MakeParameterSets(SPS, PPS);
	SPS.max_num_ref_frames = 2;
	SPS.max_dec_frame_buffering = 3;
	FSlicePOCVars POC;
	TArray<FOutputFrameInfo> Outputs, Unrefs;

	const FSliceHeader SliceI = MakeSlice(7, 0, 0);
	TestTrue(TEXT("IDR"), StartPicture(POC, Outputs, Unrefs, NalSliceIDR, 3, SliceI, SPS, PPS));
	TestTrue(TEXT("IDR ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(0), NalSliceIDR, 3, SliceI, false));
	const FSliceHeader SliceP1 = MakeSlice(5, 1, 4);
	TestTrue(TEXT("P1"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceP1, SPS, PPS));
	TestTrue(TEXT("P1 ends"), POC.EndFrame(Outputs, Unrefs, MakeInfo(4), NalSliceNonIDR, 2, SliceP1, false));

	FSliceHeader SliceP2 = MakeSlice(5, 2, 8);
	SliceP2.num_ref_idx_l0_active_minus1 = 1;
	TestTrue(TEXT("P2"), StartPicture(POC, Outputs, Unrefs, NalSliceNonIDR, 2, SliceP2, SPS, PPS));

	// 8.2.4.2.1: the initial P list is ordered by descending PicNum (most recent first).
	TArray<FSlicePOCVars::FReferenceFrameListEntry> List0, List1;
	TestTrue(TEXT("Initial lists"), POC.GetReferenceFrameLists(List0, List1, SliceP2));
	if (TestEqual(TEXT("Two references in list 0"), List0.Num(), 2))
	{
		TestEqual(TEXT("Most recent reference first"), List0[0].FramePOC, 4);
		TestEqual(TEXT("Older reference second"), List0[1].FramePOC, 0);
	}

	// 8.2.4.3.1: modification_of_pic_nums_idc 0 with abs_diff_pic_num_minus1 1 selects PicNum 2 - 2 = 0 (the IDR).
	SliceP2.ref_pic_list_modification_flag_l0 = 1;
	FSliceHeader::FRefPicModification& Mod = SliceP2.RefPicListModifications[0].AddDefaulted_GetRef();
	Mod.abs_diff_pic_num_minus1 = 1;
	List0.Empty();
	List1.Empty();
	TestTrue(TEXT("Modified lists"), POC.GetReferenceFrameLists(List0, List1, SliceP2));
	if (TestEqual(TEXT("Still two references in list 0"), List0.Num(), 2))
	{
		TestEqual(TEXT("The IDR moved to the front"), List0[0].FramePOC, 0);
		TestEqual(TEXT("The other reference follows"), List0[1].FramePOC, 4);
	}
	TestTrue(TEXT("No error was recorded"), POC.GetLastError().IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH264SpsByteAlignedEndTest, "Media.ElectraCodecs.Contract.H264.SpsEndingOnByteBoundaryKeepsAllBytes", ElectraH264PocTests::TestFlags)
bool FElectraH264SpsByteAlignedEndTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH264PocTests;
	// Constrained baseline, level 3.0, sps id 0, POC type 0, one reference frame, 40x30 macroblocks (640x480),
	// no cropping and no VUI. The last syntax element ends exactly on a byte boundary, followed by the
	// rbsp_trailing_bits byte 0x80.
	const TArray<uint8> SPSBytes = { 0x67, 0x42, 0xc0, 0x1e, 0xf4, 0x05, 0x01, 0xec, 0x80 };
	FSequenceParameterSet SPS;
	if (!TestTrue(TEXT("SPS parses"), ParseSequenceParameterSet(SPS, SPSBytes)))
	{
		return false;
	}
	TestEqual(TEXT("profile_idc"), SPS.profile_idc, 66u);
	TestEqual(TEXT("level_idc"), SPS.level_idc, 30u);
	TestEqual(TEXT("max_num_ref_frames"), SPS.max_num_ref_frames, 1u);
	TestEqual(TEXT("Width"), SPS.GetWidth(), 640);
	TestEqual(TEXT("Height"), SPS.GetHeight(), 480);
	// Only the trailing bits byte is removed; no data byte is cut or masked.
	if (TestEqual(TEXT("Processed SPS drops only the trailing bits byte"), SPS.ProcessedBitstream.Num(), SPSBytes.Num() - 1))
	{
		TestTrue(TEXT("Processed SPS keeps every data byte"), FMemory::Memcmp(SPS.ProcessedBitstream.GetData(), SPSBytes.GetData(), SPSBytes.Num() - 1) == 0);
	}

	// more_rbsp_data is true while more than two bytes remain, also when the next bits look like rbsp_trailing_bits (1 then zeros).
	const uint8 Three[] = { 0x80, 0x00, 0x00 };
	FBitstreamReaderH264 Reader(Three, sizeof(Three));
	TestTrue(TEXT("More than 16 bits remaining is more data"), Reader.more_rbsp_data());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
