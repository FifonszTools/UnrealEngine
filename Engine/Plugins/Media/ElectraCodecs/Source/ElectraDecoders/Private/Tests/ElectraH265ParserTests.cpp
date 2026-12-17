// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Containers/Map.h"
#include "Templates/UniquePtr.h"
#include "Utilities/ElectraBitstream.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H265.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	H.265 (ITU-T H.265 / ISO/IEC 23008-2) parser helper tests: the exp-Golomb bitstream reader, parameter set
	default values, the hvcC record accessors, slice segment header parsing, picture order count derivation
	(clause 8.3.1 and 8.3.2) and the decoded picture buffer output process (clause C.5.2).
	All inputs are small hand-made byte strings or hand-filled structures. Nothing is decoded.
*/
namespace ElectraH265ParserTests
{
	using namespace ElectraDecodersUtil::MPEG::H265;

	constexpr EAutomationTestFlags H265TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// H.265 Main, level 4.0, 1920x1088 coded with an 8 line bottom conformance window, VUI timing 60000/1001.
	const uint8 H265VPS_Main[] = { 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0xc0, 0x90 };
	const uint8 H265SPS_Main[] = { 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x11, 0x07, 0xcb, 0x96, 0x57, 0x92, 0x4d, 0xaf, 0x01, 0x6a, 0x02, 0x02, 0x02, 0x08, 0x00, 0x00, 0x1f, 0x48, 0x00, 0x07, 0x53, 0x00, 0x40 };
	const uint8 H265PPS_Main[] = { 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40 };

	void PutUE265(Electra::FBitstreamWriter& W, uint32 Value)
	{
		const uint64 V = (uint64)Value + 1;
		const uint32 NumBits = FPlatformMath::FloorLog2_64(V) + 1;
		if (NumBits > 1)
		{
			W.PutBits(0, NumBits - 1);
		}
		W.PutBits64(V, NumBits);
	}

	void PutSE265(Electra::FBitstreamWriter& W, int32 Value)
	{
		PutUE265(W, Value > 0 ? (uint32)(2 * Value - 1) : (uint32)(-2 * Value));
	}

	// Ends the payload with rbsp_trailing_bits() and inserts emulation prevention bytes (7.4.2).
	TArray<uint8> FinishNalu265(Electra::FBitstreamWriter& W, bool bWithTrailingBits = true)
	{
		if (bWithTrailingBits)
		{
			W.PutBits(1, 1);
			W.AlignToBytes(0);
		}
		TArray<uint8> Raw;
		W.GetArray(Raw);
		TArray<uint8> Out;
		int32 NumZeros = 0;
		for(uint8 B : Raw)
		{
			if (NumZeros >= 2 && B <= 3)
			{
				Out.Add(3);
				NumZeros = 0;
			}
			Out.Add(B);
			NumZeros = B == 0 ? NumZeros + 1 : 0;
		}
		return Out;
	}

	// A PPS for parameter set id 0 that references SPS 0 with every optional tool off.
	TArray<uint8> MakeMinimalPPS()
	{
		Electra::FBitstreamWriter W;
		W.PutBits(0x4401, 16);		// nal_unit_type 34 (PPS_NUT), layer 0, temporal id 0
		PutUE265(W, 0);				// pps_pic_parameter_set_id
		PutUE265(W, 0);				// pps_seq_parameter_set_id
		W.PutBits(0, 1);			// dependent_slice_segments_enabled_flag
		W.PutBits(0, 1);			// output_flag_present_flag
		W.PutBits(0, 3);			// num_extra_slice_header_bits
		W.PutBits(0, 1);			// sign_data_hiding_enabled_flag
		W.PutBits(0, 1);			// cabac_init_present_flag
		PutUE265(W, 0);				// num_ref_idx_l0_default_active_minus1
		PutUE265(W, 0);				// num_ref_idx_l1_default_active_minus1
		PutSE265(W, 0);				// init_qp_minus26
		W.PutBits(0, 1);			// constrained_intra_pred_flag
		W.PutBits(0, 1);			// transform_skip_enabled_flag
		W.PutBits(0, 1);			// cu_qp_delta_enabled_flag
		PutSE265(W, 0);				// pps_cb_qp_offset
		PutSE265(W, 0);				// pps_cr_qp_offset
		W.PutBits(0, 1);			// pps_slice_chroma_qp_offsets_present_flag
		W.PutBits(0, 1);			// weighted_pred_flag
		W.PutBits(0, 1);			// weighted_bipred_flag
		W.PutBits(0, 1);			// transquant_bypass_enabled_flag
		W.PutBits(0, 1);			// tiles_enabled_flag
		W.PutBits(0, 1);			// entropy_coding_sync_enabled_flag
		W.PutBits(0, 1);			// pps_loop_filter_across_slices_enabled_flag
		W.PutBits(0, 1);			// deblocking_filter_control_present_flag
		W.PutBits(0, 1);			// pps_scaling_list_data_present_flag
		W.PutBits(0, 1);			// lists_modification_present_flag
		PutUE265(W, 0);				// log2_parallel_merge_level_minus2
		W.PutBits(0, 1);			// slice_segment_header_extension_present_flag
		W.PutBits(0, 1);			// pps_extension_present_flag
		return FinishNalu265(W);
	}

	// First slice segment of an IDR_W_RADL picture, I slice, for the minimal PPS above.
	TArray<uint8> MakeIdrSlice(const FSequenceParameterSet& InSPS, uint32 InPPSId, int32 InQpDelta, bool bWithTrailingBits)
	{
		Electra::FBitstreamWriter W;
		W.PutBits(19 << 1, 8);		// forbidden_zero_bit 0, nal_unit_type 19 (IDR_W_RADL)
		W.PutBits(1, 8);			// nuh_layer_id 0, nuh_temporal_id_plus1 1
		W.PutBits(1, 1);			// first_slice_segment_in_pic_flag
		W.PutBits(0, 1);			// no_output_of_prior_pics_flag
		PutUE265(W, InPPSId);			// slice_pic_parameter_set_id
		PutUE265(W, 2);				// slice_type I
		if (InSPS.separate_colour_plane_flag)
		{
			W.PutBits(0, 2);		// colour_plane_id
		}
		if (InSPS.sample_adaptive_offset_enabled_flag)
		{
			W.PutBits(1, 1);		// slice_sao_luma_flag
			if (InSPS.ChromaArrayType != 0)
			{
				W.PutBits(0, 1);	// slice_sao_chroma_flag
			}
		}
		PutSE265(W, InQpDelta);		// slice_qp_delta
		if (!bWithTrailingBits)
		{
			// byte_alignment() must start with a one bit; write a zero byte instead.
			W.PutBits(0, 8);
		}
		return FinishNalu265(W, bWithTrailingBits);
	}

	// A slice header as the parser fills it in, for the picture order count and DPB tests.
	FSliceSegmentHeader MakeSliceHeader(uint32 InNalUnitType, uint32 InPocLsb, uint32 InNumReorder)
	{
		FSliceSegmentHeader H;
		H.first_slice_segment_in_pic_flag = 1;
		H.NalUnitType = InNalUnitType;
		H.NuhTemporalIdPlus1 = 1;
		H.bIsIDR = InNalUnitType == 19 || InNalUnitType == 20;
		H.bIsBLA = InNalUnitType >= 16 && InNalUnitType <= 18;
		H.bIsCRA = InNalUnitType == 21;
		H.bIsIRAP = InNalUnitType >= 16 && InNalUnitType <= 23;
		H.bIsReferenceNalu = (InNalUnitType <= 15 && (InNalUnitType & 1) != 0) || H.bIsIRAP;
		H.bIsSLNR = InNalUnitType <= 14 && (InNalUnitType & 1) == 0;
		H.slice_type = H.bIsIRAP ? 2 : 1;
		H.slice_pic_order_cnt_lsb = InPocLsb;
		H.NumBitsForPOCValues = 8;
		H.pic_output_flag = 1;
		H.sps_max_num_reorder_pics_HighestTid = InNumReorder;
		H.sps_max_latency_increase_plus1_HighestTid = 0;
		H.sps_max_dec_pic_buffering_minus1_HighestTid = 5;
		return H;
	}

	void SetShortTermRefs(FSliceSegmentHeader& H, std::initializer_list<int32> InNegative, std::initializer_list<int32> InPositive, std::initializer_list<bool> InUsed)
	{
		H.st_ref_pic_set.Reset();
		H.st_ref_pic_set.num_negative_pics = (uint32)InNegative.size();
		H.st_ref_pic_set.num_positive_pics = (uint32)InPositive.size();
		int32 i = 0;
		for(int32 D : InNegative)
		{
			H.st_ref_pic_set.delta_poc[i++] = D;
		}
		for(int32 D : InPositive)
		{
			H.st_ref_pic_set.delta_poc[i++] = D;
		}
		i = 0;
		for(bool bUsed : InUsed)
		{
			H.st_ref_pic_set.used_by_curr_pic_flag[i++] = bUsed ? 1 : 0;
		}
	}

	FOutputFrameInfo MakeFrameInfo(int32 InIndex)
	{
		FOutputFrameInfo Info;
		Info.IndexInBuffer = InIndex;
		Info.UserValue0 = 1000 + (uint64)InIndex;
		return Info;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ReaderExpGolombTest, "Media.ElectraCodecs.Contract.H265Reader.ExpGolombAndRbspTrailingBits", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265ReaderExpGolombTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	// 9.2: ue(v) codeNum = 2^leadingZeroBits - 1 + read_bits(leadingZeroBits); se(v) maps k to (-1)^(k+1) * Ceil(k / 2).
	Electra::FBitstreamWriter W;
	const uint32 Values[] = { 0, 1, 2, 7, 254, 65535 };
	for(uint32 V : Values)
	{
		PutUE265(W, V);
	}
	for(int32 S : { 1, -1, 2, -2, 100, -100 })
	{
		PutSE265(W, S);
	}
	TArray<uint8> Bits = FinishNalu265(W);
	FBitstreamReaderH265 br(Bits.GetData(), Bits.Num());
	for(uint32 V : Values)
	{
		TestEqual(*FString::Printf(TEXT("ue(v) %u"), V), br.ue_v(), V);
	}
	for(int32 S : { 1, -1, 2, -2, 100, -100 })
	{
		TestEqual(*FString::Printf(TEXT("se(v) %d"), S), br.se_v(), S);
	}
	TestTrue(TEXT("Only the trailing bits remain"), !br.more_rbsp_data());
	TestTrue(TEXT("rbsp_trailing_bits() accepts a stop bit followed by zero bits"), br.rbsp_trailing_bits());
	TestTrue(TEXT("Reader is byte aligned after the trailing bits"), br.IsByteAligned());

	// A code that runs out of data before its first one bit returns 0 instead of reading past the end.
	const uint8 AllZero[] = { 0x00, 0x00 };
	FBitstreamReaderH265 brZero(AllZero, sizeof(AllZero));
	TestEqual(TEXT("ue(v) without a one bit returns 0"), brZero.ue_v(), 0u);
	// A prefix whose suffix is truncated also returns 0.
	const uint8 Truncated[] = { 0x01 };		// seven leading zeros, then a one bit with no suffix bits
	FBitstreamReaderH265 brTrunc(Truncated, sizeof(Truncated));
	TestEqual(TEXT("ue(v) with a truncated suffix returns 0"), brTrunc.ue_v(), 0u);

	// GetData() points at the next unread byte.
	const uint8 Two[] = { 0xab, 0xcd };
	FBitstreamReaderH265 brTwo(Two, sizeof(Two));
	TestTrue(TEXT("GetData at start"), brTwo.GetData() == Two);
	brTwo.SkipBits(8);
	TestTrue(TEXT("GetData after one byte"), brTwo.GetData() == Two + 1);

	// 7.2 more_rbsp_data(): false when only the rbsp_stop_one_bit and alignment zero bits remain.
	const uint8 StopOnly[] = { 0x80 };
	FBitstreamReaderH265 brStop(StopOnly, sizeof(StopOnly));
	TestFalse(TEXT("more_rbsp_data is false before the stop bit"), brStop.more_rbsp_data());
	const uint8 OneMoreBit[] = { 0xc0 };
	FBitstreamReaderH265 brMore(OneMoreBit, sizeof(OneMoreBit));
	TestTrue(TEXT("more_rbsp_data is true with a payload bit before the stop bit"), brMore.more_rbsp_data());
	const uint8 ZeroFirst[] = { 0x40 };
	FBitstreamReaderH265 brZeroFirst(ZeroFirst, sizeof(ZeroFirst));
	TestTrue(TEXT("more_rbsp_data is true when the next bit is a zero payload bit"), brZeroFirst.more_rbsp_data());
	const uint8 Long[] = { 0x80, 0x00, 0x80 };
	FBitstreamReaderH265 brLong(Long, sizeof(Long));
	TestTrue(TEXT("more_rbsp_data is true with more than two bytes left"), brLong.more_rbsp_data());

	// Malformed trailing bits are rejected.
	const uint8 NoStopBit[] = { 0x00 };
	FBitstreamReaderH265 brNoStop(NoStopBit, sizeof(NoStopBit));
	TestFalse(TEXT("rbsp_trailing_bits rejects a missing stop bit"), brNoStop.rbsp_trailing_bits());
	const uint8 BadAlign[] = { 0x81 };
	FBitstreamReaderH265 brBadAlign(BadAlign, sizeof(BadAlign));
	TestFalse(TEXT("rbsp_trailing_bits rejects a one in the alignment bits"), brBadAlign.rbsp_trailing_bits());
	// byte_alignment() from the middle of a byte: 3 payload bits, then 1, then zeros.
	const uint8 MidByte[] = { 0xb0 };
	FBitstreamReaderH265 brMid(MidByte, sizeof(MidByte));
	TestEqual(TEXT("Three payload bits"), brMid.GetBits(3), 5u);
	TestTrue(TEXT("byte_alignment accepts 1 followed by zeros"), brMid.byte_alignment());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ParamSetDefaultsTest, "Media.ElectraCodecs.Contract.H265ParamSets.DefaultsAndReset", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265ParamSetDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	// 7.4.3.2.1 / E.3.1: values that are absent from the bitstream are inferred. The structures start from these and Reset() returns to them.
	FVideoParameterSet VPS;
	VPS.vps_video_parameter_set_id = 3;
	VPS.vps_max_sub_layers_minus1 = 2;
	VPS.profile_tier_level.general_profile_idc = 2;
	VPS.layer_id_included_flag.AddDefaulted(2);
	VPS.ListOf_hrd_parameters.AddDefaulted(1);
	VPS.vps_max_dec_pic_buffering_minus1[1] = 4;
	VPS.Reset();
	TestEqual(TEXT("VPS id reset"), (int32)VPS.vps_video_parameter_set_id, 0);
	TestEqual(TEXT("VPS sub layers reset"), (int32)VPS.vps_max_sub_layers_minus1, 0);
	TestEqual(TEXT("VPS PTL reset"), (int32)VPS.profile_tier_level.general_profile_idc, 0);
	TestEqual(TEXT("VPS layer sets emptied"), VPS.layer_id_included_flag.Num(), 0);
	TestEqual(TEXT("VPS HRD list emptied"), VPS.ListOf_hrd_parameters.Num(), 0);
	TestEqual(TEXT("VPS DPB size reset"), VPS.vps_max_dec_pic_buffering_minus1[1], 0u);

	FSequenceParameterSet SPS;
	TestEqual(TEXT("4x4 scaling lists hold 16 entries"), SPS.scaling_list_data.scaling_list[0][0].Num(), 16);
	TestEqual(TEXT("8x8 scaling lists hold 64 entries"), SPS.scaling_list_data.scaling_list[1][5].Num(), 64);
	TestEqual(TEXT("32x32 scaling lists hold 64 entries"), SPS.scaling_list_data.scaling_list[3][1].Num(), 64);
	TestEqual(TEXT("VUI video_format default is 5 (unspecified)"), (int32)SPS.vui_parameters.video_format, 5);
	TestEqual(TEXT("VUI colour_primaries default is 2 (unspecified)"), (int32)SPS.vui_parameters.colour_primaries, 2);
	TestEqual(TEXT("VUI transfer_characteristics default is 2"), (int32)SPS.vui_parameters.transfer_characteristics, 2);
	TestEqual(TEXT("VUI matrix_coeffs default is 2"), (int32)SPS.vui_parameters.matrix_coeffs, 2);
	SPS.pic_width_in_luma_samples = 1920;
	SPS.chroma_format_idc = 1;
	SPS.st_ref_pic_set.AddDefaulted(3);
	SPS.long_term_ref_pics.AddDefaulted(1);
	SPS.vui_parameters.video_format = 1;
	SPS.sps_range_extension.implicit_rdpcm_enabled_flag = 1;
	SPS.sps_multilayer_extension.inter_view_mv_vert_constraint_flag = 1;
	SPS.sps_3d_extension.iv_di_mc_enabled_flag[1] = 1;
	SPS.sps_scc_extension.palette_max_size = 64;
	SPS.sps_scc_extension.sps_palette_predictor_initializer[2].Add(7);
	SPS.scaling_list_data.scaling_list[2][3].Empty();
	SPS.CtbSizeY = 64;
	SPS.Reset();
	TestEqual(TEXT("SPS width reset"), SPS.pic_width_in_luma_samples, 0u);
	TestEqual(TEXT("SPS chroma_format_idc reset"), SPS.chroma_format_idc, 0u);
	TestEqual(TEXT("SPS short term RPS list emptied"), SPS.st_ref_pic_set.Num(), 0);
	TestEqual(TEXT("SPS long term list emptied"), SPS.long_term_ref_pics.Num(), 0);
	TestEqual(TEXT("SPS VUI back to default"), (int32)SPS.vui_parameters.video_format, 5);
	TestEqual(TEXT("SPS range extension reset"), (int32)SPS.sps_range_extension.implicit_rdpcm_enabled_flag, 0);
	TestEqual(TEXT("SPS multilayer extension reset"), (int32)SPS.sps_multilayer_extension.inter_view_mv_vert_constraint_flag, 0);
	TestEqual(TEXT("SPS 3D extension reset"), (int32)SPS.sps_3d_extension.iv_di_mc_enabled_flag[1], 0);
	TestEqual(TEXT("SPS SCC extension reset"), SPS.sps_scc_extension.palette_max_size, 0u);
	TestEqual(TEXT("SPS SCC palette initializers emptied"), SPS.sps_scc_extension.sps_palette_predictor_initializer[2].Num(), 0);
	TestEqual(TEXT("SPS scaling list sizes restored"), SPS.scaling_list_data.scaling_list[2][3].Num(), 64);
	TestEqual(TEXT("SPS derived CtbSizeY reset"), SPS.CtbSizeY, 0u);

	// 7.4.3.3.1: uniform_spacing_flag and loop_filter_across_tiles_enabled_flag are inferred to be 1 when not present.
	FPictureParameterSet PPS;
	TestEqual(TEXT("PPS uniform_spacing_flag default"), (int32)PPS.uniform_spacing_flag, 1);
	TestEqual(TEXT("PPS loop_filter_across_tiles_enabled_flag default"), (int32)PPS.loop_filter_across_tiles_enabled_flag, 1);
	PPS.uniform_spacing_flag = 0;
	PPS.tiles_enabled_flag = 1;
	PPS.column_width_minus1.Add(3);
	PPS.row_height_minus1.Add(2);
	PPS.init_qp_minus26 = -4;
	PPS.pps_range_extension.cb_qp_offset_list.Add(1);
	PPS.pps_range_extension.chroma_qp_offset_list_enabled_flag = 1;
	PPS.pps_multilayer_extension.rlos.AddDefaulted(2);
	PPS.pps_multilayer_extension.colour_mapping_table.cm_octant_depth = 1;
	PPS.pps_scc_extension.pps_palette_predictor_initializer.AddDefaulted(1);
	PPS.pps_scc_extension.pps_act_y_qp_offset_plus5 = 3;
	PPS.pps_3d_extension.Reset();
	PPS.Reset();
	TestEqual(TEXT("PPS uniform_spacing_flag restored"), (int32)PPS.uniform_spacing_flag, 1);
	TestEqual(TEXT("PPS tiles flag reset"), (int32)PPS.tiles_enabled_flag, 0);
	TestEqual(TEXT("PPS column widths emptied"), PPS.column_width_minus1.Num(), 0);
	TestEqual(TEXT("PPS row heights emptied"), PPS.row_height_minus1.Num(), 0);
	TestEqual(TEXT("PPS init_qp_minus26 reset"), PPS.init_qp_minus26, 0);
	TestEqual(TEXT("PPS range extension list emptied"), PPS.pps_range_extension.cb_qp_offset_list.Num(), 0);
	TestEqual(TEXT("PPS range extension flag reset"), (int32)PPS.pps_range_extension.chroma_qp_offset_list_enabled_flag, 0);
	TestEqual(TEXT("PPS multilayer offsets emptied"), PPS.pps_multilayer_extension.rlos.Num(), 0);
	TestEqual(TEXT("PPS colour mapping table reset"), (int32)PPS.pps_multilayer_extension.colour_mapping_table.cm_octant_depth, 0);
	TestEqual(TEXT("PPS SCC initializers emptied"), PPS.pps_scc_extension.pps_palette_predictor_initializer.Num(), 0);
	TestEqual(TEXT("PPS SCC act offset reset"), PPS.pps_scc_extension.pps_act_y_qp_offset_plus5, 0);

	// Reset clears every field of a short term reference picture set (7.4.8).
	FStRefPicSet Rps;
	Rps.num_negative_pics = 2;
	Rps.num_positive_pics = 1;
	Rps.delta_poc[0] = -1;
	Rps.delta_poc[1] = -3;
	Rps.delta_poc[2] = 2;
	Rps.used_by_curr_pic_flag[0] = 1;
	Rps.used_by_curr_pic_flag[2] = 1;
	Rps.raw_values.delta_poc_s0_minus1[0] = 4;
	Rps.inter_ref_pic_set_prediction_flag = 1;
	Rps.Reset();
	TestEqual(TEXT("RPS reset NumDeltaPocs"), Rps.NumDeltaPocs(), 0u);
	TestEqual(TEXT("RPS reset delta_poc"), Rps.GetDeltaPOC(2), 0);
	TestFalse(TEXT("RPS reset used flag"), Rps.IsUsed(0));
	TestEqual(TEXT("RPS reset raw values"), Rps.raw_values.delta_poc_s0_minus1[0], 0u);
	TestEqual(TEXT("RPS reset prediction flag"), (int32)Rps.inter_ref_pic_set_prediction_flag, 0);

	FHRDParameters Hrd;
	Hrd.nal_hrd_parameters_present_flag = 1;
	Hrd.bit_rate_scale = 4;
	Hrd.Reset();
	TestEqual(TEXT("HRD flag reset"), (int32)Hrd.nal_hrd_parameters_present_flag, 0);
	TestEqual(TEXT("HRD bit_rate_scale reset"), (int32)Hrd.bit_rate_scale, 0);
	// E.2.2 / E.2.3: sub-layer HRD values start at zero before they are parsed.
	FHRDParameters::FSubLayer SubLayer;
	SubLayer.nal_sub_layer_hrd_parameters.cpb.AddDefaulted(2);
	TestEqual(TEXT("Sub-layer cpb_cnt_minus1 default"), SubLayer.cpb_cnt_minus1, 0u);
	TestEqual(TEXT("Sub-layer fixed_pic_rate_general_flag default"), (int32)SubLayer.fixed_pic_rate_general_flag, 0);
	TestEqual(TEXT("CPB entry bit rate default"), SubLayer.nal_sub_layer_hrd_parameters.cpb[1].bit_rate_value_minus1, 0u);
	TestEqual(TEXT("CPB entry cbr_flag default"), (int32)SubLayer.nal_sub_layer_hrd_parameters.cpb[1].cbr_flag, 0);
	TestEqual(TEXT("VCL sub-layer parameters start empty"), SubLayer.vcl_sub_layer_hrd_parameters.cpb.Num(), 0);

	FDecodedPictureBuffer::FReferenceFrameListEntry Entry;
	Entry.POC = 7;
	Entry.DPBIndex = 3;
	Entry.bNeededForOutput = true;
	Entry.UserFrameInfo.UserValue0 = 9;
	Entry.Reset();
	TestEqual(TEXT("Entry DPB index reset to unused"), Entry.DPBIndex, -1);
	TestEqual(TEXT("Entry POC reset"), Entry.POC, 0);
	TestFalse(TEXT("Entry output flag reset"), Entry.bNeededForOutput);
	TestEqual(TEXT("Entry user info reset"), Entry.UserFrameInfo.UserValue0, (uint64)0);
	TestEqual(TEXT("Entry user index reset"), Entry.UserFrameInfo.IndexInBuffer, -1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265RecordAccessorsTest, "Media.ElectraCodecs.Contract.H265ParamSets.HvcCSeiArraysAndArrayOverloads", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265RecordAccessorsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	// The TArray overloads parse the same as the pointer + length functions.
	FVideoParameterSet VPS;
	TestTrue(TEXT("VPS parses from a TArray"), ParseVideoParameterSet(VPS, TArray<uint8>(H265VPS_Main, sizeof(H265VPS_Main))));
	TestEqual(TEXT("VPS max sub layers"), (int32)VPS.vps_max_sub_layers_minus1, 0);
	FSequenceParameterSet SPS;
	TestTrue(TEXT("SPS parses from a TArray"), ParseSequenceParameterSet(SPS, TArray<uint8>(H265SPS_Main, sizeof(H265SPS_Main))));
	TestEqual(TEXT("SPS width"), SPS.GetWidth(), 1920);

	// ISO/IEC 14496-15 8.3.3.1: hvcC arrays may carry prefix (39) and suffix (40) SEI NAL units.
	const uint8 PrefixSEI[] = { 0x4e, 0x01, 0x05, 0x01, 0x80 };
	const uint8 SuffixSEI[] = { 0x50, 0x01, 0x84, 0x01, 0x80 };
	TArray<uint8> HvcC;
	HvcC.Append({ 0x01, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 0x05 });
	auto AddArray = [&HvcC](uint8 InType, const uint8* InData, int32 InNum)
	{
		HvcC.Append({ (uint8)(0x80 | InType), 0x00, 0x01, (uint8)(InNum >> 8), (uint8)(InNum & 255) });
		HvcC.Append(InData, InNum);
	};
	AddArray(32, H265VPS_Main, sizeof(H265VPS_Main));
	AddArray(33, H265SPS_Main, sizeof(H265SPS_Main));
	AddArray(34, H265PPS_Main, sizeof(H265PPS_Main));
	AddArray(39, PrefixSEI, sizeof(PrefixSEI));
	AddArray(40, SuffixSEI, sizeof(SuffixSEI));
	FHEVCDecoderConfigurationRecord Rec;
	TestTrue(TEXT("hvcC with SEI arrays parses"), Rec.Parse(HvcC));
	TestTrue(TEXT("GetRawData returns the record bytes"), Rec.GetRawData() == HvcC);
	TestEqual(TEXT("One prefix SEI"), Rec.GetPrefixNUTs().Num(), 1);
	TestEqual(TEXT("One suffix SEI"), Rec.GetSuffixNUTs().Num(), 1);
	if (Rec.GetPrefixNUTs().Num() == 1 && Rec.GetSuffixNUTs().Num() == 1)
	{
		TestTrue(TEXT("Prefix SEI bytes"), Rec.GetPrefixNUTs()[0] == TArray<uint8>(PrefixSEI, sizeof(PrefixSEI)));
		TestTrue(TEXT("Suffix SEI bytes"), Rec.GetSuffixNUTs()[0] == TArray<uint8>(SuffixSEI, sizeof(SuffixSEI)));
	}
	TestEqual(TEXT("bitDepthChromaMinus8"), (int32)Rec.GetBitDepthChromaMinus8(), 0);
	// Every NAL unit goes into the Annex B codec specific data: 5 start codes.
	int32 NumStartCodes = 0;
	const TArray<uint8>& CSD = Rec.GetCodecSpecificData();
	for(int32 i=0; i+3<CSD.Num(); ++i)
	{
		NumStartCodes += (CSD[i] == 0 && CSD[i+1] == 0 && CSD[i+2] == 0 && CSD[i+3] == 1) ? 1 : 0;
	}
	TestEqual(TEXT("CSD start codes"), NumStartCodes, 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265SliceHeaderTest, "Media.ElectraCodecs.Contract.H265Slice.IdrSliceHeader", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265SliceHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	TMap<uint32, FVideoParameterSet> VPSs;
	TMap<uint32, FSequenceParameterSet> SPSs;
	TMap<uint32, FPictureParameterSet> PPSs;
	TestTrue(TEXT("VPS into map"), ParseVideoParameterSet(VPSs, H265VPS_Main, sizeof(H265VPS_Main)));
	TestTrue(TEXT("SPS into map"), ParseSequenceParameterSet(SPSs, H265SPS_Main, sizeof(H265SPS_Main)));
	const TArray<uint8> PPS = MakeMinimalPPS();
	TestTrue(TEXT("Minimal PPS into map"), ParsePictureParameterSet(PPSs, SPSs, PPS.GetData(), PPS.Num()));
	const FSequenceParameterSet* SPS = SPSs.Find(0);
	const FPictureParameterSet* Pps = PPSs.Find(0);
	if (!SPS || !Pps)
	{
		AddError(TEXT("Parameter sets missing from the maps"));
		return false;
	}
	TestEqual(TEXT("PPS references SPS 0"), Pps->pps_seq_parameter_set_id, 0u);
	TestEqual(TEXT("PPS has no tiles"), (int32)Pps->tiles_enabled_flag, 0);

	// 7.3.6.1 slice_segment_header() of an IDR picture: no POC and no reference picture set are sent.
	const TArray<uint8> Slice = MakeIdrSlice(*SPS, 0, -3, true);
	TUniquePtr<FRBSP> RBSP;
	FBitstreamReaderH265 Reader;
	FSliceSegmentHeader Header;
	TestTrue(TEXT("IDR slice header parses"), ParseSliceHeader(RBSP, Reader, Header, VPSs, SPSs, PPSs, Slice.GetData(), Slice.Num()));
	TestTrue(TEXT("RBSP buffer is returned"), RBSP.IsValid() && RBSP->Data != nullptr && RBSP->Size > 0);
	TestTrue(TEXT("IDR"), Header.bIsIDR);
	TestTrue(TEXT("IRAP"), Header.bIsIRAP);
	TestFalse(TEXT("Not CRA"), Header.bIsCRA);
	TestTrue(TEXT("Reference picture"), Header.bIsReferenceNalu);
	TestEqual(TEXT("nal_unit_type"), Header.NalUnitType, 19u);
	TestEqual(TEXT("slice_type I"), Header.slice_type, 2u);
	TestEqual(TEXT("slice_qp_delta"), Header.slice_qp_delta, -3);
	TestEqual(TEXT("first_slice_segment_in_pic_flag"), (int32)Header.first_slice_segment_in_pic_flag, 1);
	TestEqual(TEXT("POC bits from the SPS"), Header.NumBitsForPOCValues, (int32)SPS->log2_max_pic_order_cnt_lsb_minus4 + 4);
	TestTrue(TEXT("Reader is at the end of the header"), Reader.IsByteAligned());

	// A slice that names a PPS that was never received is rejected.
	AddExpectedErrorPlain(TEXT("Reference picture parameter set not found"), EAutomationExpectedErrorFlags::Contains, 1);
	const TArray<uint8> SliceBadPPS = MakeIdrSlice(*SPS, 5, 0, true);
	FSliceSegmentHeader HeaderBadPPS;
	TestFalse(TEXT("Unknown PPS id is rejected"), ParseSliceHeader(RBSP, Reader, HeaderBadPPS, VPSs, SPSs, PPSs, SliceBadPPS.GetData(), SliceBadPPS.Num()));

	// byte_alignment() that does not start with a one bit is rejected.
	AddExpectedErrorPlain(TEXT("Bad byte_alignment in slice_segment_header"), EAutomationExpectedErrorFlags::Contains, 1);
	const TArray<uint8> SliceBadAlign = MakeIdrSlice(*SPS, 0, 0, false);
	FSliceSegmentHeader HeaderBadAlign;
	TestFalse(TEXT("Bad byte alignment is rejected"), ParseSliceHeader(RBSP, Reader, HeaderBadAlign, VPSs, SPSs, PPSs, SliceBadAlign.GetData(), SliceBadAlign.Num()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265PocTest, "Media.ElectraCodecs.Contract.H265POC.OrderCountAndReferenceLists", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265PocTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	FSliceSegmentHeaderPOCVars Poc;
	// IDR: PicOrderCntVal is 0 and all reference lists are empty.
	FSliceSegmentHeader Idr = MakeSliceHeader(19, 0, 0);
	Idr.NumBitsForPOCValues = 4;
	Poc.Update(Idr);
	TestEqual(TEXT("IDR POC"), Poc.GetSlicePOC(), 0);
	TestEqual(TEXT("IDR has no StCurrBefore"), Poc.GetPocStCurrBefore().Num(), 0);

	// 8.3.2: TRAIL_R with POC LSB 4, refs -1 (used), -2 (not used, StFoll) and +2 (used, StCurrAfter).
	FSliceSegmentHeader P = MakeSliceHeader(1, 4, 0);
	P.NumBitsForPOCValues = 4;
	SetShortTermRefs(P, { -1, -2 }, { 2 }, { true, false, true });
	Poc.Update(P);
	TestEqual(TEXT("POC 4"), Poc.GetSlicePOC(), 4);
	TestEqual(TEXT("MaxPicOrderCntLsb"), Poc.GetMaxPocLsb(), 16);
	TestTrue(TEXT("PocStCurrBefore"), Poc.GetPocStCurrBefore() == TArray<int32>({ 3 }));
	TestTrue(TEXT("PocStCurrAfter"), Poc.GetPocStCurrAfter() == TArray<int32>({ 6 }));
	TestTrue(TEXT("PocStFoll"), Poc.GetPocStFoll() == TArray<int32>({ 2 }));
	TestEqual(TEXT("No long term refs"), Poc.GetPocLtCurr().Num() + Poc.GetPocLtFoll().Num(), 0);

	// 8.3.1: an LSB that jumps up by more than half the range belongs to the previous MSB cycle.
	FSliceSegmentHeader Back = MakeSliceHeader(1, 14, 0);
	Back.NumBitsForPOCValues = 4;
	SetShortTermRefs(Back, {}, {}, {});
	Poc.Update(Back);
	TestEqual(TEXT("POC wraps down to -2"), Poc.GetSlicePOC(), -2);
	// And an LSB that drops by more than half the range starts the next cycle.
	FSliceSegmentHeader Fwd = MakeSliceHeader(1, 1, 0);
	Fwd.NumBitsForPOCValues = 4;
	SetShortTermRefs(Fwd, {}, {}, {});
	// 8.3.2 long term pictures: one from the SPS list (LSB 3, used) and one in the slice (LSB 5, not used, with MSB cycle 1).
	Fwd.SPSLongTermRefPicsPresentFlag = true;
	FSequenceParameterSet::FLongTermRefPic SpsLt;
	SpsLt.lt_ref_pic_poc_lsb_sps = 3;
	SpsLt.used_by_curr_pic_lt_sps_flag = 1;
	Fwd.SPSLongTermRefPics.Add(SpsLt);
	Fwd.num_long_term_sps = 1;
	Fwd.num_long_term_pics = 1;
	Fwd.long_term_ref.AddDefaulted(2);
	Fwd.long_term_ref[0].lt_idx_sps = 0;
	Fwd.long_term_ref[1].poc_lsb_lt = 5;
	Fwd.long_term_ref[1].used_by_curr_pic_lt_flag = 0;
	Fwd.long_term_ref[1].delta_poc_msb_present_flag = 1;
	Fwd.long_term_ref[1].delta_poc_msb_cycle_lt = 1;
	Poc.Update(Fwd);
	TestEqual(TEXT("POC wraps up to 1"), Poc.GetSlicePOC(), 1);
	// PocLsbLt + PicOrderCntVal - DeltaPocMsbCycleLt * MaxPicOrderCntLsb - slice_pic_order_cnt_lsb = 5 + 1 - 16 - 1.
	TestTrue(TEXT("PocLtCurr from the SPS list"), Poc.GetPocLtCurr() == TArray<int32>({ 3 }));
	TestTrue(TEXT("PocLtFoll from the slice"), Poc.GetPocLtFoll() == TArray<int32>({ -11 }));
	TestTrue(TEXT("Curr MSB flag"), Poc.GetCurrDeltaPocMsbPresentFlag() == TArray<bool>({ false }));
	TestTrue(TEXT("Foll MSB flag"), Poc.GetFollDeltaPocMsbPresentFlag() == TArray<bool>({ true }));

	// A BLA picture uses its LSB as POC and drops every reference.
	FSliceSegmentHeader Bla = MakeSliceHeader(16, 9, 0);
	Bla.NumBitsForPOCValues = 4;
	SetShortTermRefs(Bla, { -1 }, {}, { true });
	Poc.Update(Bla);
	TestEqual(TEXT("BLA POC is the LSB"), Poc.GetSlicePOC(), 9);
	TestEqual(TEXT("BLA has no short term refs"), Poc.GetPocStCurrBefore().Num() + Poc.GetPocStFoll().Num(), 0);
	TestEqual(TEXT("BLA has no long term refs"), Poc.GetPocLtCurr().Num() + Poc.GetPocLtFoll().Num(), 0);

	Poc.Reset();
	TestEqual(TEXT("Reset POC"), Poc.GetSlicePOC(), 0);
	TestEqual(TEXT("Reset MaxPocLsb"), Poc.GetMaxPocLsb(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265DpbTest, "Media.ElectraCodecs.Contract.H265DPB.OutputOrderAndReferences", ElectraH265ParserTests::H265TestFlags)
bool FElectraH265DpbTest::RunTest(const FString& Parameters)
{
	using namespace ElectraH265ParserTests;
	// C.5.2: with sps_max_num_reorder_pics 1 the decoding order I0 P2 b1 is output as 0, 1, 2.
	FDecodedPictureBuffer Dpb;
	TArray<FDecodedPictureBuffer::FDPBOutputFrame> Out;

	FSliceSegmentHeader I0 = MakeSliceHeader(19, 0, 1);
	Dpb.ProcessFirstSliceOfFrame(Out, I0, true);
	TestEqual(TEXT("Nothing output before the first frame"), Out.Num(), 0);
	TestTrue(TEXT("I0 added"), Dpb.AddDecodedFrame(Out, MakeFrameInfo(0), I0));
	TestEqual(TEXT("I0 is held for reordering"), Out.Num(), 0);

	FSliceSegmentHeader P2 = MakeSliceHeader(1, 2, 1);
	SetShortTermRefs(P2, { -2 }, {}, { true });
	Dpb.ProcessFirstSliceOfFrame(Out, P2, false);
	TArray<FDecodedPictureBuffer::FReferenceFrameListEntry> Refs;
	TArray<int32> Lists[FDecodedPictureBuffer::eMAX];
	Dpb.GetReferenceFramesFromDPB(Refs, Lists);
	TestEqual(TEXT("P2 has one reference frame"), Refs.Num(), 1);
	TestEqual(TEXT("P2 StCurrBefore has one entry"), Lists[FDecodedPictureBuffer::eStCurrBefore].Num(), 1);
	if (Lists[FDecodedPictureBuffer::eStCurrBefore].Num() == 1)
	{
		const FDecodedPictureBuffer::FReferenceFrameListEntry* E = Dpb.GetDPBEntryAtIndex(Lists[FDecodedPictureBuffer::eStCurrBefore][0]);
		TestTrue(TEXT("Reference entry exists"), E != nullptr);
		if (E)
		{
			TestEqual(TEXT("Reference is POC 0"), E->POC, 0);
			TestTrue(TEXT("Reference is short term"), E->bIsShortTermReference);
			TestEqual(TEXT("Reference carries the user info"), E->UserFrameInfo.UserValue0, (uint64)1000);
		}
	}
	TestTrue(TEXT("P2 added"), Dpb.AddDecodedFrame(Out, MakeFrameInfo(2), P2));
	TestEqual(TEXT("I0 output after P2"), Out.Num(), 1);

	FSliceSegmentHeader B1 = MakeSliceHeader(0, 1, 1);
	SetShortTermRefs(B1, { -1 }, { 1 }, { true, true });
	Dpb.ProcessFirstSliceOfFrame(Out, B1, false);
	Dpb.GetReferenceFramesFromDPB(Refs, Lists);
	TestEqual(TEXT("b1 StCurrBefore"), Lists[FDecodedPictureBuffer::eStCurrBefore].Num(), 1);
	TestEqual(TEXT("b1 StCurrAfter"), Lists[FDecodedPictureBuffer::eStCurrAfter].Num(), 1);
	TestTrue(TEXT("b1 added"), Dpb.AddDecodedFrame(Out, MakeFrameInfo(1), B1));

	// Adding a second frame with the same POC is an error.
	AddExpectedErrorPlain(TEXT("already exists in DPB"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("Duplicate POC is rejected"), Dpb.AddDecodedFrame(Out, MakeFrameInfo(9), B1));
	TestTrue(TEXT("Last error names the POC"), Dpb.GetLastError().Contains(TEXT("POC 1")));

	TArray<FDecodedPictureBuffer::FDPBOutputFrame> Rest;
	Dpb.Flush(Rest);
	Out.Append(Rest);
	TestEqual(TEXT("Three frames output in total"), Out.Num(), 3);
	if (Out.Num() == 3)
	{
		TestEqual(TEXT("Output 0 is POC 0"), Out[0].UserFrameInfo.IndexInBuffer, 0);
		TestEqual(TEXT("Output 1 is POC 1"), Out[1].UserFrameInfo.IndexInBuffer, 1);
		TestEqual(TEXT("Output 2 is POC 2"), Out[2].UserFrameInfo.IndexInBuffer, 2);
		TestFalse(TEXT("Frames are displayed"), Out[0].bDoNotDisplay || Out[1].bDoNotDisplay || Out[2].bDoNotDisplay);
	}
	TestTrue(TEXT("Flush empties the DPB and clears the error"), Dpb.GetDPBEntryAtIndex(0) == nullptr && Dpb.GetLastError().IsEmpty());

	// A reference to a picture that was never decoded inserts a "missing" entry that is not output.
	TArray<FDecodedPictureBuffer::FDPBOutputFrame> Out2;
	Dpb.ProcessFirstSliceOfFrame(Out2, I0, true);
	TestTrue(TEXT("I0 added again"), Dpb.AddDecodedFrame(Out2, MakeFrameInfo(0), I0));
	FSliceSegmentHeader P4 = MakeSliceHeader(1, 4, 1);
	SetShortTermRefs(P4, { -2, -4 }, {}, { true, true });
	Dpb.ProcessFirstSliceOfFrame(Out2, P4, false);
	Dpb.GetReferenceFramesFromDPB(Refs, Lists);
	TestEqual(TEXT("Two references, one generated"), Lists[FDecodedPictureBuffer::eStCurrBefore].Num(), 2);
	int32 NumMissing = 0;
	for(const FDecodedPictureBuffer::FReferenceFrameListEntry& R : Refs)
	{
		NumMissing += R.bIsMissing ? 1 : 0;
		if (R.bIsMissing)
		{
			TestEqual(TEXT("Missing frame has the referenced POC"), R.POC, 2);
			TestTrue(TEXT("Missing frame is not output"), R.UserFrameInfo.bDoNotOutput && !R.bNeededForOutput);
		}
	}
	TestEqual(TEXT("One missing frame"), NumMissing, 1);
	TestTrue(TEXT("P4 added"), Dpb.AddDecodedFrame(Out2, MakeFrameInfo(4), P4));

	// An IDR with no_output_of_prior_pics_flag empties the DPB without displaying the pending pictures.
	FSliceSegmentHeader I8 = MakeSliceHeader(20, 0, 1);
	I8.no_output_of_prior_pics_flag = 1;
	TArray<FDecodedPictureBuffer::FDPBOutputFrame> Out3;
	Dpb.ProcessFirstSliceOfFrame(Out3, I8, false);
	bool bAllHidden = Out3.Num() > 0;
	for(const FDecodedPictureBuffer::FDPBOutputFrame& F : Out3)
	{
		bAllHidden = bAllHidden && F.bDoNotDisplay;
	}
	TestTrue(TEXT("Prior pictures are returned without display"), bAllHidden);
	TArray<FDecodedPictureBuffer::FDPBOutputFrame> Rest2;
	Dpb.Flush(Rest2);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
