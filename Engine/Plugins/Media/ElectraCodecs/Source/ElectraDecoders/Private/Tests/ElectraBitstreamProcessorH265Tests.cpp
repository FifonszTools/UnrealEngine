// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "CodecTypeFormat.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "Utilities/ElectraBitstream.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H265.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H265.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the H.265 bitstream processor that runs in front of every HEVC decoder.
	It converts length prefixed access units (ISO/IEC 14496-15) to Annex B start codes, sets the sync and discardable flags
	from the NAL unit types (ITU-T H.265 table 7-1), tracks the decoder configuration (hvcC box, dcr or Annex B csd) and
	publishes colorimetry, bit depth, HDR SEI messages (D.2.28 MDCV, D.2.35 CLLI, D.2.38 ATC) and the time_code SEI (D.2.27)
	as output properties. All inputs are small hand-made byte strings. Nothing is decoded.
*/
namespace ElectraBitstreamProcessorH265Tests
{
	constexpr EAutomationTestFlags H265PTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// H.265 Main, level 4.0, 1920x1088 coded, VUI with BT.709 colour description and timing 60000/1001.
	const uint8 H265P_VPS[] = { 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0xc0, 0x90 };
	const uint8 H265P_SPS[] = { 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x11, 0x07, 0xcb, 0x96, 0x57, 0x92, 0x4d, 0xaf, 0x01, 0x6a, 0x02, 0x02, 0x02, 0x08, 0x00, 0x00, 0x1f, 0x48, 0x00, 0x07, 0x53, 0x00, 0x40 };
	const uint8 H265P_PPS[] = { 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40 };

	// NAL unit headers (nal_unit_type << 1, nuh_layer_id 0, nuh_temporal_id_plus1 1).
	const uint8 NutTrailN = 0;
	const uint8 NutTrailR = 1;
	const uint8 NutRaslN = 8;
	const uint8 NutIdrWRadl = 19;
	const uint8 NutCra = 21;
	const uint8 NutPrefixSei = 39;
	const uint8 NutSuffixSei = 40;

	TArray<uint8> H265PNal(uint8 InType, std::initializer_list<uint8> InPayload)
	{
		TArray<uint8> R;
		R.Add((uint8)(InType << 1));
		R.Add(1);
		R.Append(InPayload.begin(), (int32)InPayload.size());
		return R;
	}

	// Inserts emulation prevention bytes (H.265 7.4.2).
	TArray<uint8> H265PAddEmulationPrevention(const TArray<uint8>& InRBSP)
	{
		TArray<uint8> R;
		int32 NumZeros = 0;
		for(uint8 b : InRBSP)
		{
			if (NumZeros >= 2 && b <= 3)
			{
				R.Add(3);
				NumZeros = 0;
			}
			R.Add(b);
			NumZeros = b == 0 ? NumZeros + 1 : 0;
		}
		return R;
	}

	struct FH265PSei
	{
		uint32 PayloadType;
		TArray<uint8> Payload;
	};

	// SEI NAL unit (H.265 7.3.2.4 / 7.3.5) holding the given messages, with emulation prevention applied.
	TArray<uint8> H265PSeiNal(uint8 InType, const TArray<FH265PSei>& InMessages)
	{
		TArray<uint8> RBSP;
		for(const FH265PSei& M : InMessages)
		{
			RBSP.Add((uint8)M.PayloadType);
			RBSP.Add((uint8)M.Payload.Num());
			RBSP.Append(M.Payload);
		}
		RBSP.Add(0x80);
		TArray<uint8> R;
		R.Add((uint8)(InType << 1));
		R.Add(1);
		R.Append(H265PAddEmulationPrevention(RBSP));
		return R;
	}

	// Length prefixed access unit with 4 byte big endian NAL lengths.
	TArray<uint8> H265PMakeAU(const TArray<TArray<uint8>>& InNALUs)
	{
		TArray<uint8> R;
		for(const TArray<uint8>& N : InNALUs)
		{
			const uint32 Len = (uint32)N.Num();
			R.Add((uint8)(Len >> 24));
			R.Add((uint8)(Len >> 16));
			R.Add((uint8)(Len >> 8));
			R.Add((uint8)Len);
			R.Append(N);
		}
		return R;
	}

	// Annex B byte stream with 4 byte start codes.
	TArray<uint8> H265PMakeAnnexB(const TArray<TArray<uint8>>& InNALUs)
	{
		TArray<uint8> R;
		for(const TArray<uint8>& N : InNALUs)
		{
			R.Append({ 0, 0, 0, 1 });
			R.Append(N);
		}
		return R;
	}

	// HEVCDecoderConfigurationRecord (ISO/IEC 14496-15 8.3.2.1) with one NAL unit per array.
	TArray<uint8> H265PMakeHvcC(const TArray<TArray<uint8>>& InNALUs)
	{
		TArray<uint8> R({ 0x01, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f });
		R.Add((uint8)InNALUs.Num());
		for(const TArray<uint8>& N : InNALUs)
		{
			R.Add((uint8)(0x80 | (N[0] >> 1)));
			R.Append({ 0x00, 0x01 });
			R.Add((uint8)(N.Num() >> 8));
			R.Add((uint8)(N.Num() & 255));
			R.Append(N);
		}
		return R;
	}

	TArray<uint8> H265PArray(const uint8* InData, int32 InNum)
	{
		return TArray<uint8>(InData, InNum);
	}

	// The fixture VPS with vps_timing_info_present_flag set (1/25), built from the bits of the fixture VPS (H.265 7.3.2.1).
	TArray<uint8> H265PMakeVPSWithTiming()
	{
		TArray<uint8> RBSP({ 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78 });
		Electra::FBitstreamWriter W;
		W.PutBits(1, 1);		// vps_sub_layer_ordering_info_present_flag
		W.PutBits(5, 5);		// vps_max_dec_pic_buffering_minus1 = 4
		W.PutBits(3, 3);		// vps_max_num_reorder_pics = 2
		W.PutBits(1, 1);		// vps_max_latency_increase_plus1 = 0
		W.PutBits(0, 6);		// vps_max_layer_id
		W.PutBits(1, 1);		// vps_num_layer_sets_minus1 = 0
		W.PutBits(1, 1);		// vps_timing_info_present_flag
		W.PutBits(1, 32);		// vps_num_units_in_tick
		W.PutBits(25, 32);		// vps_time_scale
		W.PutBits(0, 1);		// vps_poc_proportional_to_timing_flag
		W.PutBits(1, 1);		// vps_num_hrd_parameters = 0
		W.PutBits(0, 1);		// vps_extension_flag
		W.PutBits(1, 1);		// rbsp_stop_one_bit
		W.AlignToBytes(0);
		TArray<uint8> Tail;
		W.GetArray(Tail);
		RBSP.Append(Tail);
		return H265PAddEmulationPrevention(RBSP);
	}

	// time_code() SEI payload (H.265 D.2.27) with one clock timestamp.
	struct FH265PTimeCode
	{
		uint32 UnitsFieldBased = 0;
		uint32 CountingType = 0;
		uint32 FullTimestamp = 1;
		uint32 Discontinuity = 0;
		uint32 CntDropped = 0;
		uint32 NFrames = 0;
		int32 Seconds = -1;
		int32 Minutes = -1;
		int32 Hours = -1;
		uint32 TimeOffsetLength = 0;
		uint32 TimeOffset = 0;
	};
	TArray<uint8> H265PMakeTimeCodePayload(const FH265PTimeCode& In)
	{
		Electra::FBitstreamWriter W;
		W.PutBits(1, 2);		// num_clock_ts
		W.PutBits(1, 1);		// clock_timestamp_flag
		W.PutBits(In.UnitsFieldBased, 1);
		W.PutBits(In.CountingType, 5);
		W.PutBits(In.FullTimestamp, 1);
		W.PutBits(In.Discontinuity, 1);
		W.PutBits(In.CntDropped, 1);
		W.PutBits(In.NFrames, 9);
		if (In.FullTimestamp)
		{
			W.PutBits((uint32)In.Seconds, 6);
			W.PutBits((uint32)In.Minutes, 6);
			W.PutBits((uint32)In.Hours, 5);
		}
		else
		{
			W.PutBits(In.Seconds >= 0 ? 1 : 0, 1);
			if (In.Seconds >= 0)
			{
				W.PutBits((uint32)In.Seconds, 6);
				W.PutBits(In.Minutes >= 0 ? 1 : 0, 1);
				if (In.Minutes >= 0)
				{
					W.PutBits((uint32)In.Minutes, 6);
					W.PutBits(In.Hours >= 0 ? 1 : 0, 1);
					if (In.Hours >= 0)
					{
						W.PutBits((uint32)In.Hours, 5);
					}
				}
			}
		}
		W.PutBits(In.TimeOffsetLength, 5);
		if (In.TimeOffsetLength)
		{
			W.PutBits(In.TimeOffset, In.TimeOffsetLength);
		}
		W.AlignToBytes(0);
		TArray<uint8> R;
		W.GetArray(R);
		return R;
	}

	// SEI payloads used by the HDR tests.
	TArray<uint8> H265PMdcvPayload(uint16 InWhiteX)
	{
		// display_primaries G, B, R (x, y), white point, max 1000 cd/m2 (10000000 * 0.0001), min 0.005 cd/m2 (50 * 0.0001).
		return TArray<uint8>({ 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96, 0x08, 0xfc, 0x84, 0xd0, 0x3e, 0x80, (uint8)(InWhiteX >> 8), (uint8)(InWhiteX & 255), 0x41, 0x0a, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32 });
	}
	TArray<uint8> H265PClliPayload(uint16 InMaxCLL, uint16 InMaxFALL)
	{
		return TArray<uint8>({ (uint8)(InMaxCLL >> 8), (uint8)(InMaxCLL & 255), (uint8)(InMaxFALL >> 8), (uint8)(InMaxFALL & 255) });
	}

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> H265PCreate(int64 InStartcodeToLength)
	{
		TMap<FString, FVariant> DecoderParams;
		if (InStartcodeToLength != -1)
		{
			DecoderParams.Add(IElectraDecoderFeature::StartcodeToLength, FVariant(InStartcodeToLength));
		}
		return FElectraDecoderBitstreamProcessorH265::Create(DecoderParams, Electra::FCodecTypeFormat(), TMap<FString, FVariant>());
	}

	struct FH265PResult
	{
		IElectraDecoderBitstreamProcessor::EProcessResult Result = IElectraDecoderBitstreamProcessor::EProcessResult::Error;
		EElectraDecoderFlags Flags = EElectraDecoderFlags::None;
		TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe> BSI;
	};

	FH265PResult H265PProcess(IElectraDecoderBitstreamProcessor& InProcessor, TArray<uint8>& InOutAU, const TMap<FString, FVariant>& InSideband, EElectraDecoderFlags InFlags = EElectraDecoderFlags::None)
	{
		FElectraDecoderInputAccessUnit AU;
		AU.Data = InOutAU.GetData();
		AU.DataSize = InOutAU.Num();
		AU.Flags = InFlags;
		FH265PResult R;
		R.Result = InProcessor.ProcessInputForDecoding(R.BSI, AU, InSideband);
		R.Flags = AU.Flags;
		return R;
	}

	TMap<FString, FVariant> H265PSideband(const TCHAR* InKey, const TArray<uint8>& InData)
	{
		TMap<FString, FVariant> M;
		M.Add(InKey, FVariant(InData));
		return M;
	}

	bool H265PGetBytes(TArray<uint8>& OutBytes, const TMap<FString, FVariant>& InProps, const TCHAR* InKey)
	{
		const FVariant* V = InProps.Find(InKey);
		if (V && V->GetType() == EVariantTypes::ByteArray)
		{
			OutBytes = V->GetValue<TArray<uint8>>();
			return true;
		}
		return false;
	}

	template <typename T>
	bool H265PGetStruct(T& OutValue, const TMap<FString, FVariant>& InProps, const TCHAR* InKey)
	{
		TArray<uint8> Bytes;
		if (H265PGetBytes(Bytes, InProps, InKey) && Bytes.Num() == (int32)sizeof(T))
		{
			FMemory::Memcpy(&OutValue, Bytes.GetData(), sizeof(T));
			return true;
		}
		return false;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ProcessorAccessUnitTest, "Media.ElectraCodecs.Contract.H265Processor.AccessUnitFlagsAndStartcodes", ElectraBitstreamProcessorH265Tests::H265PTestFlags)
bool FElectraH265ProcessorAccessUnitTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorH265Tests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Replacing = H265PCreate(-1);
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Keeping = H265PCreate(0);
	const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ H265PArray(H265P_VPS, sizeof(H265P_VPS)), H265PArray(H265P_SPS, sizeof(H265P_SPS)), H265PArray(H265P_PPS, sizeof(H265P_PPS)) }));

	// IDR picture followed by a TRAIL_R slice. The caller claims it is discardable; the processor must clear that.
	{
		const TArray<TArray<uint8>> Nalus { H265PNal(NutIdrWRadl, { 0xaf, 0x11, 0x22 }), H265PNal(NutTrailR, { 0x55 }) };
		TArray<uint8> AU = H265PMakeAU(Nalus);
		const FH265PResult R = H265PProcess(*Replacing, AU, HvcC, EElectraDecoderFlags::IsDiscardable);
		TestEqual(TEXT("First configuration reports CSDChanged"), (int32)R.Result, (int32)EProcessResult::CSDChanged);
		TestTrue(TEXT("IDR access unit is a sync sample"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::IsSyncSample));
		TestFalse(TEXT("IDR access unit is not discardable"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::IsDiscardable));
		TestTrue(TEXT("Access unit is marked as processed"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::InputIsProcessed));
		TestTrue(TEXT("Bitstream info is returned for a new configuration"), R.BSI.IsValid());
		TestTrue(TEXT("Lengths are replaced with Annex B start codes"), AU == H265PMakeAnnexB(Nalus));

		// The same configuration again is not a change.
		TArray<uint8> AU2 = H265PMakeAU({ H265PNal(NutTrailR, { 0x01 }) });
		const FH265PResult R2 = H265PProcess(*Replacing, AU2, HvcC);
		TestEqual(TEXT("Same configuration reports Ok"), (int32)R2.Result, (int32)EProcessResult::Ok);
		TestTrue(TEXT("Without SEI the current bitstream info is returned"), R2.BSI == R.BSI);
		TestFalse(TEXT("TRAIL_R is not a sync sample"), EnumHasAnyFlags(R2.Flags, EElectraDecoderFlags::IsSyncSample));
		TestFalse(TEXT("TRAIL_R is a reference picture, not discardable"), EnumHasAnyFlags(R2.Flags, EElectraDecoderFlags::IsDiscardable));
	}

	// Sub-layer non-reference pictures (even types up to 14) are discardable; a CRA is a sync sample. Lengths are kept.
	{
		const TArray<TArray<uint8>> Nalus { H265PNal(NutTrailN, { 0x80 }), H265PNal(NutRaslN, { 0x80, 0x01 }) };
		TArray<uint8> AU = H265PMakeAU(Nalus);
		const TArray<uint8> Original = AU;
		const FH265PResult R = H265PProcess(*Keeping, AU, TMap<FString, FVariant>(), EElectraDecoderFlags::IsSyncSample);
		TestEqual(TEXT("No configuration reports Ok"), (int32)R.Result, (int32)EProcessResult::Ok);
		TestTrue(TEXT("TRAIL_N and RASL_N are discardable"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::IsDiscardable));
		TestFalse(TEXT("Sync flag given by the caller is cleared"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::IsSyncSample));
		TestFalse(TEXT("No bitstream info without configuration or SEI"), R.BSI.IsValid());
		TestTrue(TEXT("Lengths are kept when the decoder wants them"), AU == Original);

		TArray<uint8> AUCra = H265PMakeAU({ H265PNal(NutCra, { 0x80 }) });
		const FH265PResult RCra = H265PProcess(*Keeping, AUCra, TMap<FString, FVariant>());
		TestTrue(TEXT("CRA is a sync sample"), EnumHasAnyFlags(RCra.Flags, EElectraDecoderFlags::IsSyncSample));
	}

	// An access unit that is already processed is returned untouched.
	{
		TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const TArray<uint8> Original = AU;
		const FH265PResult R = H265PProcess(*Replacing, AU, HvcC, EElectraDecoderFlags::InputIsProcessed | EElectraDecoderFlags::IsDiscardable);
		TestEqual(TEXT("Processed access unit reports Ok"), (int32)R.Result, (int32)EProcessResult::Ok);
		TestTrue(TEXT("Processed access unit keeps its flags"), R.Flags == (EElectraDecoderFlags::InputIsProcessed | EElectraDecoderFlags::IsDiscardable));
		TestTrue(TEXT("Processed access unit keeps its lengths"), AU == Original);
	}

	// forbidden_zero_bit set is an error with a message.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		TestTrue(TEXT("No error before processing"), P->GetLastError().IsEmpty());
		TArray<uint8> AU({ 0x00, 0x00, 0x00, 0x02, 0x80 | (NutTrailR << 1), 0x01 });
		const FH265PResult R = H265PProcess(*P, AU, TMap<FString, FVariant>());
		TestEqual(TEXT("Forbidden zero bit is rejected"), (int32)R.Result, (int32)EProcessResult::Error);
		TestFalse(TEXT("Rejection sets the last error"), P->GetLastError().IsEmpty());
		TestTrue(TEXT("Rejected access unit is still marked as processed"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::InputIsProcessed));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ProcessorConfigurationTest, "Media.ElectraCodecs.Contract.H265Processor.ConfigurationSources", ElectraBitstreamProcessorH265Tests::H265PTestFlags)
bool FElectraH265ProcessorConfigurationTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorH265Tests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;

	const TArray<uint8> VPS = H265PArray(H265P_VPS, sizeof(H265P_VPS));
	const TArray<uint8> SPS = H265PArray(H265P_SPS, sizeof(H265P_SPS));
	const TArray<uint8> PPS = H265PArray(H265P_PPS, sizeof(H265P_PPS));

	// The decoder configuration record may also come under the name "dcr".
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		const TMap<FString, FVariant> Dcr = H265PSideband(TEXT("dcr"), H265PMakeHvcC({ VPS, SPS, PPS }));
		TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, Dcr);
		TestEqual(TEXT("dcr configuration reports CSDChanged"), (int32)R.Result, (int32)EProcessResult::CSDChanged);
		TestTrue(TEXT("dcr configuration yields bitstream info"), R.BSI.IsValid());
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		TestTrue(TEXT("SPS from dcr provides colorimetry"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	}

	// Pre-extracted Annex B parameter sets under "csd".
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		const TMap<FString, FVariant> Csd = H265PSideband(TEXT("csd"), H265PMakeAnnexB({ VPS, SPS, PPS }));
		TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, Csd);
		TestEqual(TEXT("csd configuration reports CSDChanged"), (int32)R.Result, (int32)EProcessResult::CSDChanged);
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		TestTrue(TEXT("SPS from csd provides colorimetry"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));

		TArray<uint8> AU2 = H265PMakeAU({ H265PNal(NutTrailR, { 0x80 }) });
		const FH265PResult R2 = H265PProcess(*P, AU2, Csd);
		TestEqual(TEXT("Same csd reports Ok"), (int32)R2.Result, (int32)EProcessResult::Ok);
		TestTrue(TEXT("Same csd keeps the bitstream info"), R2.BSI == R.BSI);

		// A different configuration replaces the previous one.
		const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ VPS, SPS, PPS }));
		TArray<uint8> AU3 = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R3 = H265PProcess(*P, AU3, HvcC);
		TestEqual(TEXT("Switching from csd to hvcC reports CSDChanged"), (int32)R3.Result, (int32)EProcessResult::CSDChanged);
		TestTrue(TEXT("Switching configuration creates new bitstream info"), R3.BSI.IsValid() && R3.BSI != R.BSI);
	}

	// A csd without an SPS is no configuration.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, H265PSideband(TEXT("csd"), H265PMakeAnnexB({ PPS })));
		TestEqual(TEXT("csd with only a PPS reports Ok"), (int32)R.Result, (int32)EProcessResult::Ok);
		TestFalse(TEXT("csd with only a PPS yields no bitstream info"), R.BSI.IsValid());
	}

	// A malformed hvcC and an hvcC without SPS are errors.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		TArray<uint8> Bad = H265PMakeHvcC({ VPS, SPS, PPS });
		Bad[0] = 0;
		TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, H265PSideband(TEXT("$hvcC_box"), Bad));
		TestEqual(TEXT("hvcC with configurationVersion 0 is an error"), (int32)R.Result, (int32)EProcessResult::Error);
		TestFalse(TEXT("Configuration error sets the last error"), P->GetLastError().IsEmpty());

		// Clear() resets the error message.
		P->Clear();
		TestTrue(TEXT("Clear resets the last error"), P->GetLastError().IsEmpty());

		TArray<uint8> AU2 = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R2 = H265PProcess(*P, AU2, H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ VPS, PPS })));
		TestEqual(TEXT("hvcC without SPS is an error"), (int32)R2.Result, (int32)EProcessResult::Error);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ProcessorColorimetryTest, "Media.ElectraCodecs.Contract.H265Processor.ColorimetryAndBitDepth", ElectraBitstreamProcessorH265Tests::H265PTestFlags)
bool FElectraH265ProcessorColorimetryTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorH265Tests;
	using namespace ElectraDecodersUtil::MPEG;

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);

	// No bitstream info: nothing is set.
	TMap<FString, FVariant> Empty;
	P->SetPropertiesOnOutput(Empty, nullptr);
	TestEqual(TEXT("No properties without bitstream info"), Empty.Num(), 0);

	const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ H265PArray(H265P_VPS, sizeof(H265P_VPS)), H265PArray(H265P_SPS, sizeof(H265P_SPS)), H265PArray(H265P_PPS, sizeof(H265P_PPS)) }));
	TArray<uint8> AU = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
	const FH265PResult R = H265PProcess(*P, AU, HvcC);

	H265::FSequenceParameterSet SPS;
	if (!H265::ParseSequenceParameterSet(SPS, H265P_SPS, sizeof(H265P_SPS)))
	{
		AddError(TEXT("The test setup failed: the fixture SPS does not parse"));
		return false;
	}

	TMap<FString, FVariant> Props;
	P->SetPropertiesOnOutput(Props, R.BSI);
	const FVariant* Bits = Props.Find(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma);
	TestTrue(TEXT("Luma bit depth is set"), Bits && Bits->GetType() == EVariantTypes::UInt8 && Bits->GetValue<uint8>() == 8);
	FCommonColorimetry Col;
	TestTrue(TEXT("Colorimetry is set on the first output"), H265PGetStruct(Col, Props, IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	TestEqual(TEXT("colour_primaries from the SPS VUI (BT.709)"), (int32)Col.colour_primaries, 1);
	TestEqual(TEXT("transfer_characteristics from the SPS VUI"), (int32)Col.transfer_characteristics, (int32)SPS.vui_parameters.transfer_characteristics);
	TestEqual(TEXT("matrix_coeffs from the SPS VUI"), (int32)Col.matrix_coeffs, (int32)SPS.vui_parameters.matrix_coeffs);
	TestEqual(TEXT("video_format from the SPS VUI"), (int32)Col.video_format, SPS.vui_parameters.video_signal_type_present_flag ? (int32)SPS.vui_parameters.video_format : 5);
	TestEqual(TEXT("video_full_range_flag from the SPS VUI"), (int32)Col.video_full_range_flag, SPS.vui_parameters.video_signal_type_present_flag ? (int32)SPS.vui_parameters.video_full_range_flag : 0);
	TestFalse(TEXT("No HDR metadata without SEI"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
	TestFalse(TEXT("No time code without SEI"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));

	// Unchanged colorimetry is not repeated, the bit depth is.
	TMap<FString, FVariant> Props2;
	P->SetPropertiesOnOutput(Props2, R.BSI);
	TestFalse(TEXT("Unchanged colorimetry is not set again"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	TestTrue(TEXT("Bit depth is set on every output"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma));

	// Clear() forgets the colorimetry so it is set again after reconfiguration.
	P->Clear();
	TArray<uint8> AU2 = H265PMakeAU({ H265PNal(NutIdrWRadl, { 0x80 }) });
	const FH265PResult R2 = H265PProcess(*P, AU2, HvcC);
	TestEqual(TEXT("After Clear the same hvcC is a change again"), (int32)R2.Result, (int32)IElectraDecoderBitstreamProcessor::EProcessResult::CSDChanged);
	TMap<FString, FVariant> Props3;
	P->SetPropertiesOnOutput(Props3, R2.BSI);
	TestTrue(TEXT("Colorimetry is set again after Clear"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));

	// Bitstream info without any SPS: default 8 bits and no colorimetry.
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P2 = H265PCreate(-1);
	TArray<uint8> AU3 = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 147, { 16 } } }), H265PNal(NutIdrWRadl, { 0x80 }) });
	const FH265PResult R3 = H265PProcess(*P2, AU3, TMap<FString, FVariant>());
	TestTrue(TEXT("SEI without configuration yields bitstream info"), R3.BSI.IsValid());
	TMap<FString, FVariant> Props4;
	P2->SetPropertiesOnOutput(Props4, R3.BSI);
	TestFalse(TEXT("No colorimetry without SPS"), Props4.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	const FVariant* Bits4 = Props4.Find(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma);
	TestTrue(TEXT("Default luma bit depth is 8"), Bits4 && Bits4->GetValue<uint8>() == 8);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ProcessorHdrSeiTest, "Media.ElectraCodecs.Contract.H265Processor.HdrSeiMessages", ElectraBitstreamProcessorH265Tests::H265PTestFlags)
bool FElectraH265ProcessorHdrSeiTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorH265Tests;
	using namespace ElectraDecodersUtil::MPEG;

	const TArray<uint8> VPS = H265PArray(H265P_VPS, sizeof(H265P_VPS));
	const TArray<uint8> SPS = H265PArray(H265P_SPS, sizeof(H265P_SPS));
	const TArray<uint8> PPS = H265PArray(H265P_PPS, sizeof(H265P_PPS));

	// SEI in the access unit: MDCV, CLLI, ATC and a user data message that the processor does not handle.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ VPS, SPS, PPS }));
		const TArray<FH265PSei> Messages { { 137, H265PMdcvPayload(0x3d13) }, { 144, H265PClliPayload(1000, 400) }, { 147, { 18 } }, { 4, { 0xb5, 0x00, 0x31 } } };
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, Messages), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, HvcC);
		TestEqual(TEXT("Access unit with SEI reports CSDChanged"), (int32)R.Result, (int32)IElectraDecoderBitstreamProcessor::EProcessResult::CSDChanged);
		TestTrue(TEXT("SEI NAL is still an IDR access unit"), EnumHasAnyFlags(R.Flags, EElectraDecoderFlags::IsSyncSample));

		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		FSEImastering_display_colour_volume Mdcv;
		TestTrue(TEXT("MDCV is set"), H265PGetStruct(Mdcv, Props, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
		TestEqual(TEXT("MDCV first primary x"), (int32)Mdcv.display_primaries_x[0], 0x2134);
		TestEqual(TEXT("MDCV third primary y"), (int32)Mdcv.display_primaries_y[2], 0x3e80);
		TestEqual(TEXT("MDCV white point x"), (int32)Mdcv.white_point_x, 0x3d13);
		TestEqual(TEXT("MDCV max luminance"), Mdcv.max_display_mastering_luminance, 10000000u);
		TestEqual(TEXT("MDCV min luminance (emulation prevention removed)"), Mdcv.min_display_mastering_luminance, 50u);
		FSEIcontent_light_level_info Clli;
		TestTrue(TEXT("CLLI is set"), H265PGetStruct(Clli, Props, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
		TestEqual(TEXT("MaxCLL"), (int32)Clli.max_content_light_level, 1000);
		TestEqual(TEXT("MaxFALL"), (int32)Clli.max_pic_average_light_level, 400);
		FSEIalternative_transfer_characteristics Atc;
		TestTrue(TEXT("ATC is set"), H265PGetStruct(Atc, Props, IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics));
		TestEqual(TEXT("Preferred transfer characteristics (HLG)"), (int32)Atc.preferred_transfer_characteristics, 18);
		TestEqual(TEXT("Only bit depth, colorimetry and the three HDR messages are set"), Props.Num(), 5);

		// Same messages again: nothing changed, nothing repeated.
		TArray<uint8> AU2 = H265PMakeAU({ H265PSeiNal(NutPrefixSei, Messages), H265PNal(NutTrailR, { 0x80 }) });
		const FH265PResult R2 = H265PProcess(*P, AU2, HvcC);
		TestTrue(TEXT("Access unit with SEI gets its own bitstream info"), R2.BSI.IsValid() && R2.BSI != R.BSI);
		TMap<FString, FVariant> Props2;
		P->SetPropertiesOnOutput(Props2, R2.BSI);
		TestFalse(TEXT("Unchanged MDCV is not set again"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
		TestFalse(TEXT("Unchanged CLLI is not set again"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
		TestFalse(TEXT("Unchanged ATC is not set again"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics));

		// Changed values are set again.
		TArray<uint8> AU3 = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 137, H265PMdcvPayload(0x3e00) }, { 144, H265PClliPayload(4000, 400) }, { 147, { 16 } } }), H265PNal(NutTrailR, { 0x80 }) });
		const FH265PResult R3 = H265PProcess(*P, AU3, HvcC);
		TMap<FString, FVariant> Props3;
		P->SetPropertiesOnOutput(Props3, R3.BSI);
		TestTrue(TEXT("Changed MDCV is set"), H265PGetStruct(Mdcv, Props3, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume) && Mdcv.white_point_x == 0x3e00);
		TestTrue(TEXT("Changed CLLI is set"), H265PGetStruct(Clli, Props3, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo) && Clli.max_content_light_level == 4000);
		TestTrue(TEXT("Changed ATC is set"), H265PGetStruct(Atc, Props3, IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics) && Atc.preferred_transfer_characteristics == 16);

		// Messages too short for their type are ignored.
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> PShort = H265PCreate(-1);
		TArray<uint8> AU4 = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 137, { 0x11, 0x22, 0x33, 0x44 } }, { 144, { 0x01, 0x02 } } }), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R4 = H265PProcess(*PShort, AU4, HvcC);
		TMap<FString, FVariant> Props4;
		PShort->SetPropertiesOnOutput(Props4, R4.BSI);
		TestFalse(TEXT("Truncated MDCV is not set"), Props4.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
		TestFalse(TEXT("Truncated CLLI is not set"), Props4.Contains(IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
	}

	// SEI NAL units carried in the hvcC arrays are combined with the access unit SEI.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		const TArray<uint8> PrefixInConfig = H265PSeiNal(NutPrefixSei, { { 144, H265PClliPayload(600, 200) } });
		const TArray<uint8> SuffixInConfig = H265PSeiNal(NutSuffixSei, { { 147, { 14 } } });
		const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ VPS, SPS, PPS, PrefixInConfig, SuffixInConfig }));
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 147, { 18 } } }), H265PNal(NutIdrWRadl, { 0x80 }), H265PSeiNal(NutSuffixSei, { { 147, { 1 } } }) });
		const FH265PResult R = H265PProcess(*P, AU, HvcC);
		TestEqual(TEXT("hvcC with SEI arrays reports CSDChanged"), (int32)R.Result, (int32)IElectraDecoderBitstreamProcessor::EProcessResult::CSDChanged);
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		FSEIcontent_light_level_info Clli;
		TestTrue(TEXT("CLLI from the hvcC prefix array is set"), H265PGetStruct(Clli, Props, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo) && Clli.max_content_light_level == 600 && Clli.max_pic_average_light_level == 200);
		FSEIalternative_transfer_characteristics Atc;
		TestTrue(TEXT("ATC from the access unit prefix SEI is set (suffix SEI is not used)"), H265PGetStruct(Atc, Props, IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics) && Atc.preferred_transfer_characteristics == 18);

		// A suffix SEI alone also gives the access unit its own bitstream info.
		TArray<uint8> AU2 = H265PMakeAU({ H265PNal(NutTrailR, { 0x80 }), H265PSeiNal(NutSuffixSei, { { 137, H265PMdcvPayload(0x3d13) } }) });
		const FH265PResult R2 = H265PProcess(*P, AU2, HvcC);
		TestEqual(TEXT("Unchanged hvcC reports Ok"), (int32)R2.Result, (int32)IElectraDecoderBitstreamProcessor::EProcessResult::Ok);
		TestTrue(TEXT("Suffix SEI creates new bitstream info"), R2.BSI.IsValid() && R2.BSI != R.BSI);
	}

	// SEI NAL units in an Annex B csd are used the same way.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
		const TArray<uint8> PrefixInConfig = H265PSeiNal(NutPrefixSei, { { 137, H265PMdcvPayload(0x3d13) } });
		const TArray<uint8> SuffixInConfig = H265PSeiNal(NutSuffixSei, { { 144, H265PClliPayload(1, 1) } });
		const TMap<FString, FVariant> Csd = H265PSideband(TEXT("csd"), H265PMakeAnnexB({ VPS, SPS, PPS, PrefixInConfig, SuffixInConfig }));
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 147, { 18 } } }), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, Csd);
		TestEqual(TEXT("csd with SEI reports CSDChanged"), (int32)R.Result, (int32)IElectraDecoderBitstreamProcessor::EProcessResult::CSDChanged);
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		FSEImastering_display_colour_volume Mdcv;
		TestTrue(TEXT("MDCV from the csd prefix SEI is set"), H265PGetStruct(Mdcv, Props, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume) && Mdcv.white_point_x == 0x3d13 && Mdcv.min_display_mastering_luminance == 50);
		TestFalse(TEXT("CLLI from the csd suffix SEI is not used"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraH265ProcessorTimeCodeTest, "Media.ElectraCodecs.Contract.H265Processor.TimeCodeSei", ElectraBitstreamProcessorH265Tests::H265PTestFlags)
bool FElectraH265ProcessorTimeCodeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorH265Tests;
	using namespace ElectraDecodersUtil::MPEG;

	const TArray<uint8> VPSTiming = H265PMakeVPSWithTiming();
	const TArray<uint8> SPS = H265PArray(H265P_SPS, sizeof(H265P_SPS));
	const TArray<uint8> PPS = H265PArray(H265P_PPS, sizeof(H265P_PPS));

	H265::FVideoParameterSet ParsedVPS;
	if (!H265::ParseVideoParameterSet(ParsedVPS, VPSTiming.GetData(), VPSTiming.Num()) || ParsedVPS.vps_timing_info_present_flag != 1)
	{
		AddError(TEXT("The test setup failed: the fixture VPS with timing does not parse"));
		return false;
	}

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P = H265PCreate(-1);
	const TMap<FString, FVariant> HvcC = H265PSideband(TEXT("$hvcC_box"), H265PMakeHvcC({ VPSTiming, SPS, PPS }));

	// Full timestamp 01:15:30 frame 12. The SPS VUI timing (60000/1001) wins over the VPS timing (25/1).
	{
		FH265PTimeCode TC;
		TC.NFrames = 12;
		TC.Seconds = 30;
		TC.Minutes = 15;
		TC.Hours = 1;
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 136, H265PMakeTimeCodePayload(TC) } }), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, HvcC);
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		FCommonPictureTiming T;
		TestTrue(TEXT("Picture timing is set"), H265PGetStruct(T, Props, IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
		TestEqual(TEXT("Timing comes from H.265"), (int32)T.FromH26x, 5);
		TestEqual(TEXT("clock_timestamp_flag"), (int32)T.clock_timestamp_flag, 1);
		TestEqual(TEXT("full_timestamp_flag"), (int32)T.full_timestamp_flag, 1);
		TestEqual(TEXT("n_frames"), (int32)T.n_frames, 12);
		TestEqual(TEXT("hours:minutes:seconds"), T.hours_value * 10000 + T.minutes_value * 100 + T.seconds_value, 11530);
		TestEqual(TEXT("time_offset"), T.time_offset, 0);
		TestEqual(TEXT("timing_info_present_flag follows the VPS"), (int32)T.timing_info_present_flag, 1);
		TestEqual(TEXT("num_units_in_tick from the SPS VUI"), T.num_units_in_tick, 1001u);
		TestEqual(TEXT("time_scale from the SPS VUI"), T.time_scale, 60000u);
		TestEqual(TEXT("clockTimestamp (D.3.27 equation)"), T.clockTimestamp, (int64)((1 * 60 + 15) * 60 + 30) * 60000 + 12 * 1001);
	}

	// Partial timestamp with field based units and a negative time offset.
	{
		FH265PTimeCode TC;
		TC.UnitsFieldBased = 1;
		TC.CountingType = 4;
		TC.FullTimestamp = 0;
		TC.Discontinuity = 1;
		TC.NFrames = 7;
		TC.Seconds = 5;
		TC.Minutes = 6;
		TC.Hours = 2;
		TC.TimeOffsetLength = 4;
		TC.TimeOffset = 0xe;		// -2 as 4 bit two's complement
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 136, H265PMakeTimeCodePayload(TC) } }), H265PNal(NutTrailR, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P, AU, HvcC);
		TMap<FString, FVariant> Props;
		P->SetPropertiesOnOutput(Props, R.BSI);
		FCommonPictureTiming T;
		TestTrue(TEXT("Partial picture timing is set"), H265PGetStruct(T, Props, IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
		TestEqual(TEXT("units_field_based_flag"), (int32)T.nuit_field_based_flag, 1);
		TestEqual(TEXT("counting_type"), (int32)T.counting_type, 4);
		TestEqual(TEXT("full_timestamp_flag"), (int32)T.full_timestamp_flag, 0);
		TestEqual(TEXT("discontinuity_flag"), (int32)T.discontinuity_flag, 1);
		TestEqual(TEXT("n_frames"), (int32)T.n_frames, 7);
		TestEqual(TEXT("hours:minutes:seconds from the flagged fields"), T.hours_value * 10000 + T.minutes_value * 100 + T.seconds_value, 20605);
		TestEqual(TEXT("Negative time_offset is sign extended"), T.time_offset, -2);
		TestEqual(TEXT("clockTimestamp with field based units and offset"), T.clockTimestamp, (int64)((2 * 60 + 6) * 60 + 5) * 60000 + 7 * (1001 * 2) - 2);
	}

	// Without the VPS that the SPS refers to, the time code cannot be interpreted.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P2 = H265PCreate(-1);
		FH265PTimeCode TC;
		TC.Seconds = 1;
		TC.Minutes = 2;
		TC.Hours = 3;
		TArray<uint8> AU = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 136, H265PMakeTimeCodePayload(TC) } }), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R = H265PProcess(*P2, AU, H265PSideband(TEXT("csd"), H265PMakeAnnexB({ SPS, PPS })));
		TMap<FString, FVariant> Props;
		P2->SetPropertiesOnOutput(Props, R.BSI);
		TestTrue(TEXT("SPS without VPS still gives colorimetry"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
		TestFalse(TEXT("No picture timing without the referenced VPS"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));

		// And without any SPS neither.
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> P3 = H265PCreate(-1);
		TArray<uint8> AU3 = H265PMakeAU({ H265PSeiNal(NutPrefixSei, { { 136, H265PMakeTimeCodePayload(TC) } }), H265PNal(NutIdrWRadl, { 0x80 }) });
		const FH265PResult R3 = H265PProcess(*P3, AU3, TMap<FString, FVariant>());
		TMap<FString, FVariant> Props3;
		P3->SetPropertiesOnOutput(Props3, R3.BSI);
		TestTrue(TEXT("Time code SEI alone yields bitstream info"), R3.BSI.IsValid());
		TestFalse(TEXT("No picture timing without SPS"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
