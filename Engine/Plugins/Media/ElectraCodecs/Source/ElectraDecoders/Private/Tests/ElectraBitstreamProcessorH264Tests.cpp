// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "CodecTypeFormat.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "Utilities/ElectraBitstream.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H264.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the H.264 bitstream processor that sits in front of a video decoder.
	It turns length prefixed NAL units into Annex B, sets the sync / discardable flags, tracks the
	sequence parameter sets (inband, avcC box, decoder configuration record or pre-extracted CSD),
	and reports colorimetry and pic_timing() SEI values on the decoder output.
	All fixtures are hand-made from ISO/IEC 14496-10 and 14496-15. Nothing is decoded.
*/
namespace ElectraBitstreamProcessorH264Tests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	using FBSIPtr = TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe>;
	using EResult = IElectraDecoderBitstreamProcessor::EProcessResult;

	// High profile 1080p SPS with VUI: BT.709 colour (1/1/1), limited range, video_format 5.
	const uint8 SpsHigh1080p[] = { 0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x5a, 0x80, 0x80, 0x80, 0xa0, 0x00, 0x00, 0x7d, 0x20, 0x00, 0x1d, 0x4c, 0x11, 0xe3, 0x86, 0x32, 0xc0 };
	// Constrained baseline 640x360 SPS without VUI.
	const uint8 SpsBaseline640[] = { 0x67, 0x42, 0xc0, 0x1e, 0xec, 0xa0, 0x50, 0x17, 0xfc, 0xa8 };
	const uint8 PpsHigh[] = { 0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0 };
	const uint8 PpsBaseline[] = { 0x68, 0xce, 0x3c, 0x80 };
	// Slice NAL units; only the header byte matters to the processor.
	const uint8 IdrSlice[] = { 0x65, 0x88, 0x84, 0x21 };
	const uint8 NonRefSlice[] = { 0x01, 0x9a, 0x21 };
	const uint8 RefSlice[] = { 0x41, 0x9a, 0x21 };

	TArray<uint8> Bytes(const uint8* Data, int32 Num)
	{
		return TArray<uint8>(Data, Num);
	}

	// Inserts emulation prevention bytes (ISO/IEC 14496-10 7.4.1).
	TArray<uint8> ToEBSP(const TArray<uint8>& InRBSP)
	{
		TArray<uint8> Out;
		int32 NumZeros = 0;
		for(uint8 B : InRBSP)
		{
			if (NumZeros >= 2 && B <= 3)
			{
				Out.Add(0x03);
				NumZeros = 0;
			}
			Out.Add(B);
			NumZeros = B == 0 ? NumZeros + 1 : 0;
		}
		return Out;
	}

	void PutUEV(Electra::FBitstreamWriter& W, uint32 Value)
	{
		const uint64 V = (uint64)Value + 1;
		const uint32 NumBits = FPlatformMath::FloorLog2_64(V) + 1;
		if (NumBits > 1)
		{
			W.PutBits(0, NumBits - 1);
		}
		W.PutBits64(V, NumBits);
	}

	struct FHrd
	{
		uint32 CpbRemovalDelayLengthMinus1 = 23;
		uint32 DpbOutputDelayLengthMinus1 = 23;
		uint32 TimeOffsetLength = 24;
	};

	struct FSpsDesc
	{
		uint32 SpsId = 0;
		bool bVideoSignal = false;
		uint32 VideoFormat = 5;
		uint32 FullRange = 0;
		bool bColourDescription = false;
		uint32 ColourPrimaries = 2;
		uint32 TransferCharacteristics = 2;
		uint32 MatrixCoefficients = 2;
		bool bTiming = false;
		uint32 NumUnitsInTick = 0;
		uint32 TimeScale = 0;
		bool bNalHrd = false;
		bool bVclHrd = false;
		FHrd NalHrd;
		FHrd VclHrd;
		bool bPicStruct = false;
	};

	void PutHrd(Electra::FBitstreamWriter& W, const FHrd& Hrd)
	{
		PutUEV(W, 0);			// cpb_cnt_minus1
		W.PutBits(0, 4);		// bit_rate_scale
		W.PutBits(0, 4);		// cpb_size_scale
		PutUEV(W, 999);			// bit_rate_value_minus1[0]
		PutUEV(W, 999);			// cpb_size_value_minus1[0]
		W.PutBits(0, 1);		// cbr_flag[0]
		W.PutBits(23, 5);		// initial_cpb_removal_delay_length_minus1
		W.PutBits(Hrd.CpbRemovalDelayLengthMinus1, 5);
		W.PutBits(Hrd.DpbOutputDelayLengthMinus1, 5);
		W.PutBits(Hrd.TimeOffsetLength, 5);
	}

	// Constrained baseline 320x240 SPS NAL unit (with emulation prevention) with an optional VUI (ISO/IEC 14496-10 7.3.2.1.1, E.1.1).
	TArray<uint8> MakeSps(const FSpsDesc& D)
	{
		const bool bVui = D.bVideoSignal || D.bTiming || D.bNalHrd || D.bVclHrd || D.bPicStruct;
		Electra::FBitstreamWriter W;
		W.PutBits(0x67, 8);
		W.PutBits(66, 8);		// profile_idc
		W.PutBits(0xc0, 8);		// constraint flags
		W.PutBits(30, 8);		// level_idc
		PutUEV(W, D.SpsId);
		PutUEV(W, 0);			// log2_max_frame_num_minus4
		PutUEV(W, 2);			// pic_order_cnt_type
		PutUEV(W, 1);			// max_num_ref_frames
		W.PutBits(0, 1);		// gaps_in_frame_num_value_allowed_flag
		PutUEV(W, 19);			// pic_width_in_mbs_minus1
		PutUEV(W, 14);			// pic_height_in_map_units_minus1
		W.PutBits(1, 1);		// frame_mbs_only_flag
		W.PutBits(1, 1);		// direct_8x8_inference_flag
		W.PutBits(0, 1);		// frame_cropping_flag
		W.PutBits(bVui ? 1 : 0, 1);
		if (bVui)
		{
			W.PutBits(0, 1);	// aspect_ratio_info_present_flag
			W.PutBits(0, 1);	// overscan_info_present_flag
			W.PutBits(D.bVideoSignal ? 1 : 0, 1);
			if (D.bVideoSignal)
			{
				W.PutBits(D.VideoFormat, 3);
				W.PutBits(D.FullRange, 1);
				W.PutBits(D.bColourDescription ? 1 : 0, 1);
				if (D.bColourDescription)
				{
					W.PutBits(D.ColourPrimaries, 8);
					W.PutBits(D.TransferCharacteristics, 8);
					W.PutBits(D.MatrixCoefficients, 8);
				}
			}
			W.PutBits(0, 1);	// chroma_loc_info_present_flag
			W.PutBits(D.bTiming ? 1 : 0, 1);
			if (D.bTiming)
			{
				W.PutBits(D.NumUnitsInTick, 32);
				W.PutBits(D.TimeScale, 32);
				W.PutBits(1, 1);	// fixed_frame_rate_flag
			}
			W.PutBits(D.bNalHrd ? 1 : 0, 1);
			if (D.bNalHrd)
			{
				PutHrd(W, D.NalHrd);
			}
			W.PutBits(D.bVclHrd ? 1 : 0, 1);
			if (D.bVclHrd)
			{
				PutHrd(W, D.VclHrd);
			}
			if (D.bNalHrd || D.bVclHrd)
			{
				W.PutBits(0, 1);	// low_delay_hrd_flag
			}
			W.PutBits(D.bPicStruct ? 1 : 0, 1);
			W.PutBits(0, 1);	// bitstream_restriction_flag
		}
		W.PutBits(1, 1);		// rbsp_stop_one_bit
		W.AlignToBytes(0);
		TArray<uint8> RBSP;
		W.GetArray(RBSP);
		return ToEBSP(RBSP);
	}

	// SEI NAL unit with one sei_message of the given type whose payload is the writer content (ISO/IEC 14496-10 7.3.2.3).
	TArray<uint8> MakeSei(uint8 PayloadType, Electra::FBitstreamWriter& Payload)
	{
		Payload.AlignToBytes(0);
		TArray<uint8> P;
		Payload.GetArray(P);
		check(P.Num() < 255);
		TArray<uint8> RBSP;
		RBSP.Add(0x06);
		RBSP.Add(PayloadType);
		RBSP.Add((uint8)P.Num());
		RBSP.Append(P);
		RBSP.Add(0x80);
		return ToEBSP(RBSP);
	}

	// Access unit in ISO/IEC 14496-15 format: every NAL unit preceded by a 4 byte big endian length.
	TArray<uint8> MakeAU(std::initializer_list<TArray<uint8>> NALUs)
	{
		TArray<uint8> AU;
		for(const TArray<uint8>& N : NALUs)
		{
			const uint32 Len = (uint32)N.Num();
			AU.Add((uint8)(Len >> 24));
			AU.Add((uint8)(Len >> 16));
			AU.Add((uint8)(Len >> 8));
			AU.Add((uint8)Len);
			AU.Append(N);
		}
		return AU;
	}

	// Annex B byte stream with 4 byte start codes.
	TArray<uint8> MakeAnnexB(std::initializer_list<TArray<uint8>> NALUs)
	{
		TArray<uint8> Out;
		for(const TArray<uint8>& N : NALUs)
		{
			Out.Append({ 0, 0, 0, 1 });
			Out.Append(N);
		}
		return Out;
	}

	// AVCDecoderConfigurationRecord (ISO/IEC 14496-15 5.3.2.1) with 4 byte NAL lengths and zero or one SPS / PPS.
	TArray<uint8> MakeAvcC(const TArray<uint8>& Sps, const TArray<uint8>& Pps)
	{
		TArray<uint8> R;
		const uint8 Profile = Sps.Num() > 3 ? Sps[1] : 66;
		const uint8 Compat = Sps.Num() > 3 ? Sps[2] : 0xc0;
		const uint8 Level = Sps.Num() > 3 ? Sps[3] : 30;
		R.Append({ 0x01, Profile, Compat, Level, 0xff, (uint8)(0xe0 | (Sps.Num() ? 1 : 0)) });
		if (Sps.Num())
		{
			R.Append({ (uint8)(Sps.Num() >> 8), (uint8)(Sps.Num() & 255) });
			R.Append(Sps);
		}
		R.Add((uint8)(Pps.Num() ? 1 : 0));
		if (Pps.Num())
		{
			R.Append({ (uint8)(Pps.Num() >> 8), (uint8)(Pps.Num() & 255) });
			R.Append(Pps);
		}
		if (Profile == 100)
		{
			R.Append({ 0xfd, 0xf8, 0xf8, 0x00 });
		}
		return R;
	}

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> CreateProcessor(int64 StartcodeToLength = -2)
	{
		TMap<FString, FVariant> Params;
		if (StartcodeToLength != -2)
		{
			Params.Emplace(IElectraDecoderFeature::StartcodeToLength, FVariant(StartcodeToLength));
		}
		Electra::FCodecTypeFormat Format;
		TMap<FString, FVariant> Additional;
		return FElectraDecoderBitstreamProcessorH264::Create(Params, Format, Additional);
	}

	struct FProcessed
	{
		EResult Result = EResult::Error;
		EElectraDecoderFlags Flags = EElectraDecoderFlags::None;
		FBSIPtr BSI;
	};

	FProcessed Process(IElectraDecoderBitstreamProcessor& InProcessor, TArray<uint8>& InOutAU, const TMap<FString, FVariant>& InSideband = TMap<FString, FVariant>(), EElectraDecoderFlags InFlags = EElectraDecoderFlags::None)
	{
		FProcessed R;
		FElectraDecoderInputAccessUnit AU;
		AU.Data = InOutAU.GetData();
		AU.DataSize = InOutAU.Num();
		AU.Flags = InFlags;
		R.Result = InProcessor.ProcessInputForDecoding(R.BSI, AU, InSideband);
		R.Flags = AU.Flags;
		return R;
	}

	bool HasFlag(EElectraDecoderFlags InFlags, EElectraDecoderFlags InFlag)
	{
		return (InFlags & InFlag) == InFlag;
	}

	TMap<FString, FVariant> Sideband(const TCHAR* InKey, const TArray<uint8>& InData)
	{
		TMap<FString, FVariant> M;
		M.Emplace(InKey, FVariant(InData));
		return M;
	}

	// Reads the colorimetry bytes (colour_primaries, transfer_characteristics, matrix_coeffs, video_full_range_flag, video_format)
	// from the output properties. Returns an empty array when the property is not set.
	TArray<uint8> GetColorimetry(const TMap<FString, FVariant>& InProps)
	{
		const FVariant* V = InProps.Find(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry);
		if (!V || V->GetType() != EVariantTypes::ByteArray)
		{
			return TArray<uint8>();
		}
		TArray<uint8> Raw = V->GetValue<TArray<uint8>>();
		if (Raw.Num() != sizeof(ElectraDecodersUtil::MPEG::FCommonColorimetry))
		{
			return TArray<uint8>();
		}
		ElectraDecodersUtil::MPEG::FCommonColorimetry C;
		FMemory::Memcpy(&C, Raw.GetData(), sizeof(C));
		return TArray<uint8>({ C.colour_primaries, C.transfer_characteristics, C.matrix_coeffs, C.video_full_range_flag, C.video_format });
	}

	bool GetPicTiming(const TMap<FString, FVariant>& InProps, ElectraDecodersUtil::MPEG::FCommonPictureTiming& OutTiming)
	{
		const FVariant* V = InProps.Find(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming);
		if (!V || V->GetType() != EVariantTypes::ByteArray)
		{
			return false;
		}
		TArray<uint8> Raw = V->GetValue<TArray<uint8>>();
		if (Raw.Num() != sizeof(OutTiming))
		{
			return false;
		}
		FMemory::Memcpy(&OutTiming, Raw.GetData(), sizeof(OutTiming));
		return true;
	}

	TMap<FString, FVariant> OutputProperties(IElectraDecoderBitstreamProcessor& InProcessor, const FBSIPtr& InBSI)
	{
		TMap<FString, FVariant> Props;
		InProcessor.SetPropertiesOnOutput(Props, InBSI);
		return Props;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBSPH264InbandParameterSetsTest, "Media.ElectraCodecs.Contract.H264BitstreamProcessor.InbandParameterSets", ElectraBitstreamProcessorH264Tests::Flags)
bool FElectraBSPH264InbandParameterSetsTest::RunTest(const FString& Parameters)
{
	namespace T = ElectraBitstreamProcessorH264Tests;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
	const TArray<uint8> Sps = T::Bytes(T::SpsHigh1080p, sizeof(T::SpsHigh1080p));
	const TArray<uint8> Pps = T::Bytes(T::PpsHigh, sizeof(T::PpsHigh));
	const TArray<uint8> Idr = T::Bytes(T::IdrSlice, sizeof(T::IdrSlice));

	// First access unit carries SPS + PPS inband: the configuration is new.
	TArray<uint8> AU = T::MakeAU({ Sps, Pps, Idr });
	T::FProcessed R1 = T::Process(*P, AU);
	TestTrue(TEXT("Inband SPS + PPS reports CSD changed"), R1.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("Marked as processed"), T::HasFlag(R1.Flags, EElectraDecoderFlags::InputIsProcessed));
	TestTrue(TEXT("IDR slice makes it a sync sample"), T::HasFlag(R1.Flags, EElectraDecoderFlags::IsSyncSample));
	TestFalse(TEXT("nal_ref_idc != 0 makes it not discardable"), T::HasFlag(R1.Flags, EElectraDecoderFlags::IsDiscardable));
	TestTrue(TEXT("Bitstream info is returned"), R1.BSI.IsValid());
	TestTrue(TEXT("Output is Annex B"), AU == T::MakeAnnexB({ Sps, Pps, Idr }));

	// Output properties: 8 bit luma and the BT.709 colorimetry from the VUI.
	TMap<FString, FVariant> Props = T::OutputProperties(*P, R1.BSI);
	const FVariant* Bits = Props.Find(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma);
	TestTrue(TEXT("Luma bit depth is 8"), Bits && Bits->GetType() == EVariantTypes::UInt8 && Bits->GetValue<uint8>() == 8);
	TestTrue(TEXT("Colorimetry from the SPS VUI"), T::GetColorimetry(Props) == TArray<uint8>({ 1, 1, 1, 0, 5 }));
	// The same colorimetry is not reported a second time.
	Props = T::OutputProperties(*P, R1.BSI);
	TestFalse(TEXT("Unchanged colorimetry is not repeated"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	TestTrue(TEXT("Luma bit depth is always set"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma));

	// Same parameter sets again: no change, the current bitstream info is handed out again.
	TArray<uint8> AU2 = T::MakeAU({ Sps, Pps, Idr });
	T::FProcessed R2 = T::Process(*P, AU2);
	TestTrue(TEXT("Repeated inband SPS is unchanged"), R2.Result == T::EResult::Ok);
	TestTrue(TEXT("Current bitstream info is reused"), R2.BSI == R1.BSI);

	// The SPS appears twice: different inband bytes, but the same parsed SPS. Still no change.
	TArray<uint8> AU3 = T::MakeAU({ Sps, Sps, Pps, Idr });
	T::FProcessed R3 = T::Process(*P, AU3);
	TestTrue(TEXT("Duplicate SPS with identical content is unchanged"), R3.Result == T::EResult::Ok);
	TestTrue(TEXT("Bitstream info is still the current one"), R3.BSI == R1.BSI);

	// An access unit that was already processed is left alone.
	const TArray<uint8> Untouched = T::MakeAU({ Idr });
	TArray<uint8> AU4 = Untouched;
	T::FProcessed R4 = T::Process(*P, AU4, TMap<FString, FVariant>(), EElectraDecoderFlags::InputIsProcessed);
	TestTrue(TEXT("Already processed input returns Ok"), R4.Result == T::EResult::Ok);
	TestTrue(TEXT("Already processed input is not modified"), AU4 == Untouched);
	TestFalse(TEXT("Already processed input returns no bitstream info"), R4.BSI.IsValid());
	TestFalse(TEXT("Already processed input keeps its flags"), T::HasFlag(R4.Flags, EElectraDecoderFlags::IsDiscardable));

	// A different SPS: changed, with the colorimetry defaults of an SPS without VUI.
	TArray<uint8> AU5 = T::MakeAU({ T::Bytes(T::SpsBaseline640, sizeof(T::SpsBaseline640)), T::Bytes(T::PpsBaseline, sizeof(T::PpsBaseline)), Idr });
	T::FProcessed R5 = T::Process(*P, AU5);
	TestTrue(TEXT("New SPS reports CSD changed"), R5.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("New bitstream info"), R5.BSI.IsValid() && R5.BSI != R1.BSI);
	TestTrue(TEXT("Colorimetry defaults without VUI"), T::GetColorimetry(T::OutputProperties(*P, R5.BSI)) == TArray<uint8>({ 2, 2, 2, 0, 5 }));

	// After Clear() the known configuration is forgotten.
	P->Clear();
	TArray<uint8> AU6 = T::MakeAU({ T::Bytes(T::SpsBaseline640, sizeof(T::SpsBaseline640)), T::Bytes(T::PpsBaseline, sizeof(T::PpsBaseline)), Idr });
	T::FProcessed R6 = T::Process(*P, AU6);
	TestTrue(TEXT("Same SPS after Clear() reports CSD changed"), R6.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("Colorimetry is reported again after Clear()"), T::GetColorimetry(T::OutputProperties(*P, R6.BSI)) == TArray<uint8>({ 2, 2, 2, 0, 5 }));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBSPH264SliceFlagsAndErrorsTest, "Media.ElectraCodecs.Contract.H264BitstreamProcessor.SliceFlagsAndErrors", ElectraBitstreamProcessorH264Tests::Flags)
bool FElectraBSPH264SliceFlagsAndErrorsTest::RunTest(const FString& Parameters)
{
	namespace T = ElectraBitstreamProcessorH264Tests;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor(-1);

	// Non-reference, non-IDR slice: discardable and not a sync sample, even if the caller said it was.
	TArray<uint8> AU1 = T::MakeAU({ T::Bytes(T::NonRefSlice, sizeof(T::NonRefSlice)) });
	T::FProcessed R1 = T::Process(*P, AU1, TMap<FString, FVariant>(), EElectraDecoderFlags::IsSyncSample);
	TestTrue(TEXT("Slice without configuration returns Ok"), R1.Result == T::EResult::Ok);
	TestTrue(TEXT("nal_ref_idc 0 is discardable"), T::HasFlag(R1.Flags, EElectraDecoderFlags::IsDiscardable));
	TestFalse(TEXT("Non-IDR slice is not a sync sample"), T::HasFlag(R1.Flags, EElectraDecoderFlags::IsSyncSample));
	TestFalse(TEXT("No configuration means no bitstream info"), R1.BSI.IsValid());
	TestEqual(TEXT("Length replaced by start code"), (int32)AU1[3], 1);

	// Reference non-IDR slice: not discardable, not a sync sample.
	TArray<uint8> AU2 = T::MakeAU({ T::Bytes(T::RefSlice, sizeof(T::RefSlice)) });
	T::FProcessed R2 = T::Process(*P, AU2);
	TestFalse(TEXT("nal_ref_idc != 0 is not discardable"), T::HasFlag(R2.Flags, EElectraDecoderFlags::IsDiscardable));
	TestFalse(TEXT("Non-IDR reference slice is not a sync sample"), T::HasFlag(R2.Flags, EElectraDecoderFlags::IsSyncSample));

	// An SPS without a PPS is ignored (both or neither are used).
	TArray<uint8> AU3 = T::MakeAU({ T::Bytes(T::SpsBaseline640, sizeof(T::SpsBaseline640)), T::Bytes(T::IdrSlice, sizeof(T::IdrSlice)) });
	T::FProcessed R3 = T::Process(*P, AU3);
	TestTrue(TEXT("SPS without PPS is not a configuration change"), R3.Result == T::EResult::Ok);
	TestFalse(TEXT("SPS without PPS gives no bitstream info"), R3.BSI.IsValid());

	// forbidden_zero_bit set: error with a message.
	const uint8 BadNal[] = { 0x85, 0x88 };
	TArray<uint8> AU4 = T::MakeAU({ T::Bytes(BadNal, sizeof(BadNal)) });
	T::FProcessed R4 = T::Process(*P, AU4);
	TestTrue(TEXT("forbidden_zero_bit set is an error"), R4.Result == T::EResult::Error);
	TestTrue(TEXT("Error message names the zero bit"), P->GetLastError().Contains(TEXT("zero bit")));
	TestTrue(TEXT("Failed input is still marked processed"), T::HasFlag(R4.Flags, EElectraDecoderFlags::InputIsProcessed));

	// Clear() also clears the last error.
	P->Clear();
	TestTrue(TEXT("Clear() resets the last error"), P->GetLastError().IsEmpty());

	// A decoder that wants the lengths kept: the bitstream is not modified.
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> KeepLengths = T::CreateProcessor(0);
	TestFalse(TEXT("startcode_to_length 0 does not modify in place"), KeepLengths->WillModifyBitstreamInPlace());
	const TArray<uint8> Original = T::MakeAU({ T::Bytes(T::SpsHigh1080p, sizeof(T::SpsHigh1080p)), T::Bytes(T::PpsHigh, sizeof(T::PpsHigh)), T::Bytes(T::IdrSlice, sizeof(T::IdrSlice)) });
	TArray<uint8> AU5 = Original;
	T::FProcessed R5 = T::Process(*KeepLengths, AU5);
	TestTrue(TEXT("Configuration is still detected"), R5.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("Length prefixes are kept"), AU5 == Original);
	TestTrue(TEXT("IDR sync flag is still set"), T::HasFlag(R5.Flags, EElectraDecoderFlags::IsSyncSample));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBSPH264SidebandConfigurationTest, "Media.ElectraCodecs.Contract.H264BitstreamProcessor.SidebandConfiguration", ElectraBitstreamProcessorH264Tests::Flags)
bool FElectraBSPH264SidebandConfigurationTest::RunTest(const FString& Parameters)
{
	namespace T = ElectraBitstreamProcessorH264Tests;
	const TArray<uint8> SpsHigh = T::Bytes(T::SpsHigh1080p, sizeof(T::SpsHigh1080p));
	const TArray<uint8> SpsBase = T::Bytes(T::SpsBaseline640, sizeof(T::SpsBaseline640));
	const TArray<uint8> PpsHigh = T::Bytes(T::PpsHigh, sizeof(T::PpsHigh));
	const TArray<uint8> PpsBase = T::Bytes(T::PpsBaseline, sizeof(T::PpsBaseline));
	const TArray<uint8> Idr = T::Bytes(T::IdrSlice, sizeof(T::IdrSlice));
	const TArray<uint8> NoData;

	// avcC box.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU1 = T::MakeAU({ Idr });
		T::FProcessed R1 = T::Process(*P, AU1, T::Sideband(TEXT("$avcC_box"), T::MakeAvcC(SpsHigh, PpsHigh)));
		TestTrue(TEXT("avcC box: changed"), R1.Result == T::EResult::CSDChanged);
		TestTrue(TEXT("avcC box: colorimetry from its SPS"), T::GetColorimetry(T::OutputProperties(*P, R1.BSI)) == TArray<uint8>({ 1, 1, 1, 0, 5 }));

		TArray<uint8> AU2 = T::MakeAU({ Idr });
		T::FProcessed R2 = T::Process(*P, AU2, T::Sideband(TEXT("$avcC_box"), T::MakeAvcC(SpsHigh, PpsHigh)));
		TestTrue(TEXT("Same avcC box: unchanged"), R2.Result == T::EResult::Ok);
		TestTrue(TEXT("Same avcC box: current bitstream info"), R2.BSI == R1.BSI);

		// Other record bytes (different PPS) with the same SPS: unchanged.
		TArray<uint8> AU3 = T::MakeAU({ Idr });
		T::FProcessed R3 = T::Process(*P, AU3, T::Sideband(TEXT("$avcC_box"), T::MakeAvcC(SpsHigh, PpsBase)));
		TestTrue(TEXT("New avcC with the same SPS: unchanged"), R3.Result == T::EResult::Ok);
		TestTrue(TEXT("New avcC with the same SPS: current bitstream info"), R3.BSI == R1.BSI);

		// The decoder configuration record key is used when there is no avcC box.
		TArray<uint8> AU4 = T::MakeAU({ Idr });
		T::FProcessed R4 = T::Process(*P, AU4, T::Sideband(TEXT("dcr"), T::MakeAvcC(SpsBase, PpsBase)));
		TestTrue(TEXT("dcr with a new SPS: changed"), R4.Result == T::EResult::CSDChanged);
		TestTrue(TEXT("dcr: colorimetry from its SPS"), T::GetColorimetry(T::OutputProperties(*P, R4.BSI)) == TArray<uint8>({ 2, 2, 2, 0, 5 }));

		// A record that cannot be parsed is an error.
		TArray<uint8> BadRecord = T::MakeAvcC(SpsHigh, PpsHigh);
		BadRecord[0] = 2;
		TArray<uint8> AU5 = T::MakeAU({ Idr });
		T::FProcessed R5 = T::Process(*P, AU5, T::Sideband(TEXT("$avcC_box"), BadRecord));
		TestTrue(TEXT("configurationVersion 2: error"), R5.Result == T::EResult::Error);
		TestTrue(TEXT("Error message names the codec specific data"), P->GetLastError().Contains(TEXT("codec specific data")));
	}

	// avcC without SPS (avc3 style) and no inband SPS seen yet: error.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU = T::MakeAU({ Idr });
		T::FProcessed R = T::Process(*P, AU, T::Sideband(TEXT("$avcC_box"), T::MakeAvcC(NoData, NoData)));
		TestTrue(TEXT("avcC without SPS and no inband SPS: error"), R.Result == T::EResult::Error);
	}

	// avcC without SPS after an inband SPS: the inband SPS stays in use.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU1 = T::MakeAU({ SpsBase, PpsBase, Idr });
		T::FProcessed R1 = T::Process(*P, AU1);
		TestTrue(TEXT("Inband SPS: changed"), R1.Result == T::EResult::CSDChanged);
		TArray<uint8> AU2 = T::MakeAU({ Idr });
		T::FProcessed R2 = T::Process(*P, AU2, T::Sideband(TEXT("$avcC_box"), T::MakeAvcC(NoData, NoData)));
		TestTrue(TEXT("avcC without SPS after inband SPS: unchanged"), R2.Result == T::EResult::Ok);
		TestTrue(TEXT("avcC without SPS after inband SPS: inband bitstream info kept"), R2.BSI == R1.BSI);
	}

	// Pre-extracted Annex B CSD.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		const TArray<uint8> Csd = T::MakeAnnexB({ SpsBase, PpsBase });
		TArray<uint8> AU1 = T::MakeAU({ Idr });
		T::FProcessed R1 = T::Process(*P, AU1, T::Sideband(TEXT("csd"), Csd));
		TestTrue(TEXT("CSD: changed"), R1.Result == T::EResult::CSDChanged);
		TestTrue(TEXT("CSD: bitstream info"), R1.BSI.IsValid());

		TArray<uint8> AU2 = T::MakeAU({ Idr });
		T::FProcessed R2 = T::Process(*P, AU2, T::Sideband(TEXT("csd"), Csd));
		TestTrue(TEXT("Same CSD: unchanged"), R2.Result == T::EResult::Ok);
		TestTrue(TEXT("Same CSD: current bitstream info"), R2.BSI == R1.BSI);

		TArray<uint8> AU3 = T::MakeAU({ Idr });
		T::FProcessed R3 = T::Process(*P, AU3, T::Sideband(TEXT("csd"), T::MakeAnnexB({ SpsBase, PpsHigh })));
		TestTrue(TEXT("Other CSD bytes with the same SPS: unchanged"), R3.Result == T::EResult::Ok);
		TestTrue(TEXT("Other CSD bytes with the same SPS: current bitstream info"), R3.BSI == R1.BSI);

		// A CSD with an SPS that uses another seq_parameter_set_id is a change.
		T::FSpsDesc D1;
		D1.SpsId = 1;
		TArray<uint8> AU4 = T::MakeAU({ Idr });
		T::FProcessed R4 = T::Process(*P, AU4, T::Sideband(TEXT("csd"), T::MakeAnnexB({ T::MakeSps(D1), PpsBase })));
		TestTrue(TEXT("CSD with another SPS id: changed"), R4.Result == T::EResult::CSDChanged);
		TestTrue(TEXT("CSD with another SPS id: new bitstream info"), R4.BSI.IsValid() && R4.BSI != R1.BSI);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBSPH264ColorimetryTest, "Media.ElectraCodecs.Contract.H264BitstreamProcessor.ColorimetryFromVui", ElectraBitstreamProcessorH264Tests::Flags)
bool FElectraBSPH264ColorimetryTest::RunTest(const FString& Parameters)
{
	namespace T = ElectraBitstreamProcessorH264Tests;
	const TArray<uint8> Pps = T::Bytes(T::PpsBaseline, sizeof(T::PpsBaseline));
	const TArray<uint8> Idr = T::Bytes(T::IdrSlice, sizeof(T::IdrSlice));
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();

	// No bitstream info: nothing is set.
	TMap<FString, FVariant> Empty = T::OutputProperties(*P, T::FBSIPtr());
	TestEqual(TEXT("No bitstream info sets no properties"), Empty.Num(), 0);

	// BT.2020 / PQ / BT.2020 NCL, full range, video_format 2.
	T::FSpsDesc Hdr;
	Hdr.bVideoSignal = true;
	Hdr.VideoFormat = 2;
	Hdr.FullRange = 1;
	Hdr.bColourDescription = true;
	Hdr.ColourPrimaries = 9;
	Hdr.TransferCharacteristics = 16;
	Hdr.MatrixCoefficients = 9;
	TArray<uint8> AU1 = T::MakeAU({ T::MakeSps(Hdr), Pps, Idr });
	T::FProcessed R1 = T::Process(*P, AU1);
	TestTrue(TEXT("HDR SPS: changed"), R1.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("HDR colorimetry"), T::GetColorimetry(T::OutputProperties(*P, R1.BSI)) == TArray<uint8>({ 9, 16, 9, 1, 2 }));

	// Video signal type without colour description: range and format are used, colour values are the "unspecified" defaults.
	T::FSpsDesc Range;
	Range.bVideoSignal = true;
	Range.VideoFormat = 1;
	Range.FullRange = 1;
	TArray<uint8> AU2 = T::MakeAU({ T::MakeSps(Range), Pps, Idr });
	T::FProcessed R2 = T::Process(*P, AU2);
	TestTrue(TEXT("Range-only SPS: changed"), R2.Result == T::EResult::CSDChanged);
	TestTrue(TEXT("Range-only colorimetry"), T::GetColorimetry(T::OutputProperties(*P, R2.BSI)) == TArray<uint8>({ 2, 2, 2, 1, 1 }));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBSPH264PicTimingTest, "Media.ElectraCodecs.Contract.H264BitstreamProcessor.PicTimingSei", ElectraBitstreamProcessorH264Tests::Flags)
bool FElectraBSPH264PicTimingTest::RunTest(const FString& Parameters)
{
	namespace T = ElectraBitstreamProcessorH264Tests;
	using namespace ElectraDecodersUtil::MPEG;
	const TArray<uint8> Pps = T::Bytes(T::PpsBaseline, sizeof(T::PpsBaseline));
	const TArray<uint8> Idr = T::Bytes(T::IdrSlice, sizeof(T::IdrSlice));
	const uint8 PicTimingType = 1;

	// NAL HRD + timing info + pic_struct: full timestamp with a negative time offset (ISO/IEC 14496-10 D.1.3).
	{
		T::FSpsDesc D;
		D.bTiming = true;
		D.NumUnitsInTick = 1001;
		D.TimeScale = 60000;
		D.bNalHrd = true;
		D.NalHrd.CpbRemovalDelayLengthMinus1 = 7;
		D.NalHrd.DpbOutputDelayLengthMinus1 = 4;
		D.NalHrd.TimeOffsetLength = 8;
		D.bPicStruct = true;
		Electra::FBitstreamWriter W;
		W.PutBits(0x12, 8);		// cpb_removal_delay
		W.PutBits(3, 5);		// dpb_output_delay
		W.PutBits(0, 4);		// pic_struct: frame, one clock timestamp
		W.PutBits(1, 1);		// clock_timestamp_flag
		W.PutBits(1, 2);		// ct_type
		W.PutBits(1, 1);		// nuit_field_based_flag
		W.PutBits(4, 5);		// counting_type
		W.PutBits(1, 1);		// full_timestamp_flag
		W.PutBits(0, 1);		// discontinuity_flag
		W.PutBits(1, 1);		// cnt_dropped_flag
		W.PutBits(25, 8);		// n_frames
		W.PutBits(30, 6);		// seconds_value
		W.PutBits(15, 6);		// minutes_value
		W.PutBits(2, 5);		// hours_value
		W.PutBits(0xfe, 8);		// time_offset = -2
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU = T::MakeAU({ T::MakeSps(D), Pps, T::MakeSei(PicTimingType, W), Idr });
		T::FProcessed R = T::Process(*P, AU);
		TestTrue(TEXT("NAL HRD: changed"), R.Result == T::EResult::CSDChanged);
		FCommonPictureTiming PT;
		TestTrue(TEXT("NAL HRD: picture timing is reported"), T::GetPicTiming(T::OutputProperties(*P, R.BSI), PT));
		TestEqual(TEXT("NAL HRD: FromH26x"), (int32)PT.FromH26x, 4);
		TestEqual(TEXT("NAL HRD: clock_timestamp_flag"), (int32)PT.clock_timestamp_flag, 1);
		TestEqual(TEXT("NAL HRD: timing_info_present_flag"), (int32)PT.timing_info_present_flag, 1);
		TestEqual(TEXT("NAL HRD: num_units_in_tick"), (int64)PT.num_units_in_tick, (int64)1001);
		TestEqual(TEXT("NAL HRD: time_scale"), (int64)PT.time_scale, (int64)60000);
		TestEqual(TEXT("NAL HRD: ct_type"), (int32)PT.ct_type, 1);
		TestEqual(TEXT("NAL HRD: nuit_field_based_flag"), (int32)PT.nuit_field_based_flag, 1);
		TestEqual(TEXT("NAL HRD: counting_type"), (int32)PT.counting_type, 4);
		TestEqual(TEXT("NAL HRD: full_timestamp_flag"), (int32)PT.full_timestamp_flag, 1);
		TestEqual(TEXT("NAL HRD: discontinuity_flag"), (int32)PT.discontinuity_flag, 0);
		TestEqual(TEXT("NAL HRD: cnt_dropped_flag"), (int32)PT.cnt_dropped_flag, 1);
		TestEqual(TEXT("NAL HRD: n_frames"), (int32)PT.n_frames, 25);
		TestEqual(TEXT("NAL HRD: seconds"), (int32)PT.seconds_value, 30);
		TestEqual(TEXT("NAL HRD: minutes"), (int32)PT.minutes_value, 15);
		TestEqual(TEXT("NAL HRD: hours"), (int32)PT.hours_value, 2);
		TestEqual(TEXT("NAL HRD: time_offset is sign extended"), PT.time_offset, -2);
		// ((2 * 60 + 15) * 60 + 30) * 60000 + 25 * (1001 * 2) - 2
		TestEqual(TEXT("NAL HRD: clockTimestamp"), PT.clockTimestamp, (int64)487850048);
	}

	// VCL HRD only, no timing info, pic_struct 3 (two clock timestamps), seconds/minutes/hours flags.
	{
		T::FSpsDesc D;
		D.bVclHrd = true;
		D.VclHrd.CpbRemovalDelayLengthMinus1 = 3;
		D.VclHrd.DpbOutputDelayLengthMinus1 = 3;
		D.VclHrd.TimeOffsetLength = 4;
		D.bPicStruct = true;
		Electra::FBitstreamWriter W;
		W.PutBits(5, 4);		// cpb_removal_delay
		W.PutBits(2, 4);		// dpb_output_delay
		W.PutBits(3, 4);		// pic_struct: top + bottom field, two clock timestamps
		W.PutBits(1, 1);		// clock_timestamp_flag
		W.PutBits(0, 2);		// ct_type
		W.PutBits(0, 1);		// nuit_field_based_flag
		W.PutBits(0, 5);		// counting_type
		W.PutBits(0, 1);		// full_timestamp_flag
		W.PutBits(1, 1);		// discontinuity_flag
		W.PutBits(0, 1);		// cnt_dropped_flag
		W.PutBits(7, 8);		// n_frames
		W.PutBits(1, 1);		// seconds_flag
		W.PutBits(5, 6);		// seconds_value
		W.PutBits(1, 1);		// minutes_flag
		W.PutBits(6, 6);		// minutes_value
		W.PutBits(1, 1);		// hours_flag
		W.PutBits(3, 5);		// hours_value
		W.PutBits(3, 4);		// time_offset = 3
		W.PutBits(0, 1);		// second clock: clock_timestamp_flag 0
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU = T::MakeAU({ T::MakeSps(D), Pps, T::MakeSei(PicTimingType, W), Idr });
		T::FProcessed R = T::Process(*P, AU);
		FCommonPictureTiming PT;
		TestTrue(TEXT("VCL HRD: picture timing is reported"), T::GetPicTiming(T::OutputProperties(*P, R.BSI), PT));
		TestEqual(TEXT("VCL HRD: timing_info_present_flag"), (int32)PT.timing_info_present_flag, 0);
		TestEqual(TEXT("VCL HRD: full_timestamp_flag"), (int32)PT.full_timestamp_flag, 0);
		TestEqual(TEXT("VCL HRD: discontinuity_flag"), (int32)PT.discontinuity_flag, 1);
		TestEqual(TEXT("VCL HRD: n_frames"), (int32)PT.n_frames, 7);
		TestEqual(TEXT("VCL HRD: seconds"), (int32)PT.seconds_value, 5);
		TestEqual(TEXT("VCL HRD: minutes"), (int32)PT.minutes_value, 6);
		TestEqual(TEXT("VCL HRD: hours"), (int32)PT.hours_value, 3);
		TestEqual(TEXT("VCL HRD: time_offset uses the VCL time_offset_length"), PT.time_offset, 3);
		TestEqual(TEXT("VCL HRD: no clockTimestamp without timing info"), PT.clockTimestamp, (int64)0);
	}

	// No HRD: time_offset is 24 bits. Seconds and minutes present, hours absent; then a message without seconds.
	{
		T::FSpsDesc D;
		D.bTiming = true;
		D.NumUnitsInTick = 1000;
		D.TimeScale = 30000;
		D.bPicStruct = true;
		const TArray<uint8> Sps = T::MakeSps(D);
		Electra::FBitstreamWriter W;
		W.PutBits(0, 4);		// pic_struct
		W.PutBits(1, 1);		// clock_timestamp_flag
		W.PutBits(0, 2);		// ct_type
		W.PutBits(0, 1);		// nuit_field_based_flag
		W.PutBits(0, 5);		// counting_type
		W.PutBits(0, 1);		// full_timestamp_flag
		W.PutBits(0, 1);		// discontinuity_flag
		W.PutBits(0, 1);		// cnt_dropped_flag
		W.PutBits(10, 8);		// n_frames
		W.PutBits(1, 1);		// seconds_flag
		W.PutBits(1, 6);		// seconds_value
		W.PutBits(1, 1);		// minutes_flag
		W.PutBits(2, 6);		// minutes_value
		W.PutBits(0, 1);		// hours_flag
		W.PutBits(0xfffff6, 24);	// time_offset = -10
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU1 = T::MakeAU({ Sps, Pps, T::MakeSei(PicTimingType, W), Idr });
		T::FProcessed R1 = T::Process(*P, AU1);
		FCommonPictureTiming PT;
		TestTrue(TEXT("No HRD: picture timing is reported"), T::GetPicTiming(T::OutputProperties(*P, R1.BSI), PT));
		TestEqual(TEXT("No HRD: 24 bit time_offset is sign extended"), PT.time_offset, -10);
		TestEqual(TEXT("No HRD: seconds"), (int32)PT.seconds_value, 1);
		TestEqual(TEXT("No HRD: minutes"), (int32)PT.minutes_value, 2);
		TestEqual(TEXT("No HRD: hours"), (int32)PT.hours_value, 0);
		// (2 * 60 + 1) * 30000 + 10 * 1000 - 10
		TestEqual(TEXT("No HRD: clockTimestamp"), PT.clockTimestamp, (int64)3639990);

		Electra::FBitstreamWriter W2;
		W2.PutBits(0, 4);		// pic_struct
		W2.PutBits(1, 1);		// clock_timestamp_flag
		W2.PutBits(0, 2);		// ct_type
		W2.PutBits(0, 1);		// nuit_field_based_flag
		W2.PutBits(0, 5);		// counting_type
		W2.PutBits(0, 1);		// full_timestamp_flag
		W2.PutBits(0, 1);		// discontinuity_flag
		W2.PutBits(0, 1);		// cnt_dropped_flag
		W2.PutBits(3, 8);		// n_frames
		W2.PutBits(0, 1);		// seconds_flag
		W2.PutBits(5, 24);		// time_offset = 5
		TArray<uint8> AU2 = T::MakeAU({ T::MakeSei(PicTimingType, W2), Idr });
		T::FProcessed R2 = T::Process(*P, AU2);
		TestTrue(TEXT("SEI only access unit: no configuration change"), R2.Result == T::EResult::Ok);
		TestTrue(TEXT("SEI only access unit: own bitstream info"), R2.BSI.IsValid() && R2.BSI != R1.BSI);
		TestTrue(TEXT("Without seconds_flag: picture timing is reported"), T::GetPicTiming(T::OutputProperties(*P, R2.BSI), PT));
		TestEqual(TEXT("Without seconds_flag: n_frames"), (int32)PT.n_frames, 3);
		TestEqual(TEXT("Without seconds_flag: time_offset read right after the flag"), PT.time_offset, 5);

		// pic_struct values above 8 are reserved: no picture timing.
		Electra::FBitstreamWriter W3;
		W3.PutBits(9, 4);
		W3.PutBits(0, 4);
		TArray<uint8> AU3 = T::MakeAU({ T::MakeSei(PicTimingType, W3), Idr });
		T::FProcessed R3 = T::Process(*P, AU3);
		TMap<FString, FVariant> Props3 = T::OutputProperties(*P, R3.BSI);
		TestFalse(TEXT("Reserved pic_struct: no picture timing"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
		TestTrue(TEXT("Reserved pic_struct: luma bit depth still set"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma));

		// SEI messages other than pic_timing are not kept: the current bitstream info is used.
		Electra::FBitstreamWriter W4;
		for(int32 i=0; i<20; ++i)
		{
			W4.PutBits(0x11, 8);
		}
		TArray<uint8> AU4 = T::MakeAU({ T::MakeSei(5, W4), Idr });
		T::FProcessed R4 = T::Process(*P, AU4);
		TestTrue(TEXT("User data SEI only: no configuration change"), R4.Result == T::EResult::Ok);
		TestTrue(TEXT("User data SEI only: bitstream info of the current configuration"), R4.BSI.IsValid());
		TestFalse(TEXT("User data SEI only: no picture timing"), T::OutputProperties(*P, R4.BSI).Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
	}

	// Two active SPS: the active one is unknown, so pic_timing cannot be parsed.
	{
		T::FSpsDesc D0;
		D0.bPicStruct = true;
		T::FSpsDesc D1 = D0;
		D1.SpsId = 1;
		Electra::FBitstreamWriter W;
		W.PutBits(0, 4);
		W.PutBits(0, 4);
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = T::CreateProcessor();
		TArray<uint8> AU = T::MakeAU({ T::MakeSps(D0), T::MakeSps(D1), Pps, T::MakeSei(PicTimingType, W), Idr });
		T::FProcessed R = T::Process(*P, AU);
		TestTrue(TEXT("Two SPS: changed"), R.Result == T::EResult::CSDChanged);
		TMap<FString, FVariant> Props = T::OutputProperties(*P, R.BSI);
		TestFalse(TEXT("Two SPS: no picture timing"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
		TestTrue(TEXT("Two SPS: colorimetry from the first SPS"), T::GetColorimetry(Props) == TArray<uint8>({ 2, 2, 2, 0, 5 }));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
