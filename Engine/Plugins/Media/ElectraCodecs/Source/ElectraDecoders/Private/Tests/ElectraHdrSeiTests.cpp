// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "Utils/MPEG/ElectraBitstreamProcessor_H265.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	HDR metadata SEI tests (ITU-T H.265 D.2.28 mastering_display_colour_volume, D.2.35 content_light_level_info,
	D.2.38 alternative_transfer_characteristics). Hand-made byte strings, no decoder is created and nothing is decoded.
*/
namespace ElectraHdrSeiTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// HDR10 mastering display (BT.2020 primaries in the H.265 G, B, R order, D65 white point, 1000 cd/m2 max, 0.005 cd/m2 min).
	constexpr uint16 PrimaryX[3] = { 8500, 6550, 35400 };
	constexpr uint16 PrimaryY[3] = { 39850, 2300, 14600 };
	constexpr uint16 WhiteX = 15635;
	constexpr uint16 WhiteY = 16450;
	constexpr uint32 MaxLuminance = 10000000;
	constexpr uint32 MinLuminance = 50;

	void PutU16(TArray<uint8>& Out, uint16 Value)
	{
		Out.Add((uint8)(Value >> 8));
		Out.Add((uint8)(Value & 0xff));
	}

	/**
	 * One length-prefixed (4 byte big endian) H.265 prefix SEI NAL unit with an MDCV, a CLLI and an ATC message,
	 * followed by one length-prefixed IDR_W_RADL NAL unit.
	 * The MDCV minimum luminance 50 is 00 00 00 32, which needs an emulation prevention byte (00 00 03 00 32).
	 */
	TArray<uint8> MakeAccessUnit(uint16 MaxCLL, uint16 MaxFALL, uint8 PreferredTransfer)
	{
		TArray<uint8> Sei;
		Sei.Add(0x4e);	// forbidden_zero_bit 0, nal_unit_type 39 (PREFIX_SEI_NUT), nuh_layer_id 0
		Sei.Add(0x01);	// nuh_temporal_id_plus1 1
		Sei.Add(137);	// payloadType mastering_display_colour_volume
		Sei.Add(24);	// payloadSize
		for(int32 i=0; i<3; ++i)
		{
			PutU16(Sei, PrimaryX[i]);
			PutU16(Sei, PrimaryY[i]);
		}
		PutU16(Sei, WhiteX);
		PutU16(Sei, WhiteY);
		PutU16(Sei, (uint16)(MaxLuminance >> 16));
		PutU16(Sei, (uint16)(MaxLuminance & 0xffff));
		Sei.Append({ 0x00, 0x00, 0x03, 0x00, (uint8)MinLuminance });
		Sei.Add(144);	// payloadType content_light_level_info
		Sei.Add(4);
		PutU16(Sei, MaxCLL);
		PutU16(Sei, MaxFALL);
		Sei.Add(147);	// payloadType alternative_transfer_characteristics
		Sei.Add(1);
		Sei.Add(PreferredTransfer);
		Sei.Add(0x80);	// rbsp_trailing_bits

		const uint8 Idr[] = { 0x26, 0x01, 0xaf, 0x80 };	// nal_unit_type 19 (IDR_W_RADL)

		TArray<uint8> Au;
		PutU16(Au, 0);
		PutU16(Au, (uint16)Sei.Num());
		Au.Append(Sei);
		PutU16(Au, 0);
		PutU16(Au, (uint16)UE_ARRAY_COUNT(Idr));
		Au.Append(Idr, UE_ARRAY_COUNT(Idr));
		return Au;
	}

	template <typename T>
	bool GetStruct(T& Out, const TMap<FString, FVariant>& Props, const TCHAR* Key)
	{
		const FVariant* Value = Props.Find(Key);
		if (!Value || Value->GetType() != EVariantTypes::ByteArray)
		{
			return false;
		}
		TArray<uint8> Bytes = Value->GetValue<TArray<uint8>>();
		if (Bytes.Num() != sizeof(T))
		{
			return false;
		}
		FMemory::Memcpy(&Out, Bytes.GetData(), sizeof(T));
		return true;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHdrSeiH265OutputPropertiesTest, "Media.ElectraCodecs.Contract.HdrSei.H265PrefixSeiReachesOutputOnlyWhenChanged", ElectraHdrSeiTests::TestFlags)
bool FElectraHdrSeiH265OutputPropertiesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraHdrSeiTests;
	using namespace ElectraDecodersUtil::MPEG;

	TMap<FString, FVariant> NoParams;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = FElectraDecoderBitstreamProcessorH265::Create(NoParams, Electra::FCodecTypeFormat(), NoParams);
	if (!TestTrue(TEXT("Processor is created"), Processor.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Without startcode_to_length the processor rewrites lengths in place"), Processor->WillModifyBitstreamInPlace());

	auto RunAccessUnit = [&](TArray<uint8>& InOutData, TMap<FString, FVariant>& OutProps, EElectraDecoderFlags& OutFlags) -> IElectraDecoderBitstreamProcessor::EProcessResult
	{
		FElectraDecoderInputAccessUnit Au;
		Au.Data = InOutData.GetData();
		Au.DataSize = InOutData.Num();
		Au.Flags = EElectraDecoderFlags::IsDiscardable;
		TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe> Bsi;
		IElectraDecoderBitstreamProcessor::EProcessResult Result = Processor->ProcessInputForDecoding(Bsi, Au, NoParams);
		OutFlags = Au.Flags;
		TestTrue(TEXT("Access unit with SEI messages gets bitstream info"), Bsi.IsValid());
		Processor->SetPropertiesOnOutput(OutProps, Bsi);
		return Result;
	};

	// First access unit: all three messages are new and must reach the output.
	TArray<uint8> Data = MakeAccessUnit(1000, 400, 18);
	const int32 SecondNalOffset = 4 + (int32)Data[3];
	TMap<FString, FVariant> Props;
	EElectraDecoderFlags Flags = EElectraDecoderFlags::None;
	TestEqual(TEXT("No codec specific data gives result Ok"), (int32)RunAccessUnit(Data, Props, Flags), (int32)IElectraDecoderBitstreamProcessor::EProcessResult::Ok);
	TestTrue(TEXT("IDR NAL unit marks the access unit as sync sample"), (Flags & EElectraDecoderFlags::IsSyncSample) != EElectraDecoderFlags::None);
	TestTrue(TEXT("IDR access unit is not discardable"), (Flags & EElectraDecoderFlags::IsDiscardable) == EElectraDecoderFlags::None);
	TestTrue(TEXT("Access unit is marked processed"), (Flags & EElectraDecoderFlags::InputIsProcessed) != EElectraDecoderFlags::None);
	const uint8 StartCode[] = { 0, 0, 0, 1 };
	TestEqual(TEXT("First NAL length is replaced by a startcode"), FMemory::Memcmp(Data.GetData(), StartCode, 4), 0);
	TestEqual(TEXT("Second NAL length is replaced by a startcode"), FMemory::Memcmp(Data.GetData() + SecondNalOffset, StartCode, 4), 0);

	FSEImastering_display_colour_volume Expected;
	for(int32 i=0; i<3; ++i)
	{
		Expected.display_primaries_x[i] = PrimaryX[i];
		Expected.display_primaries_y[i] = PrimaryY[i];
	}
	Expected.white_point_x = WhiteX;
	Expected.white_point_y = WhiteY;
	Expected.max_display_mastering_luminance = MaxLuminance;
	Expected.min_display_mastering_luminance = MinLuminance;

	FSEImastering_display_colour_volume Mdcv;
	if (TestTrue(TEXT("MDCV is set on the output"), GetStruct(Mdcv, Props, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume)))
	{
		TestTrue(TEXT("MDCV values match the SEI, minimum luminance read across the emulation prevention byte"), Mdcv == Expected);
		TestEqual(TEXT("MDCV minimum luminance"), Mdcv.min_display_mastering_luminance, MinLuminance);
		TestEqual(TEXT("MDCV first primary stays in stream order (green)"), (int32)Mdcv.display_primaries_x[0], (int32)PrimaryX[0]);
	}
	FSEIcontent_light_level_info Clli;
	if (TestTrue(TEXT("CLLI is set on the output"), GetStruct(Clli, Props, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo)))
	{
		TestEqual(TEXT("MaxCLL"), (int32)Clli.max_content_light_level, 1000);
		TestEqual(TEXT("MaxFALL"), (int32)Clli.max_pic_average_light_level, 400);
	}
	FSEIalternative_transfer_characteristics Atc;
	if (TestTrue(TEXT("ATC is set on the output"), GetStruct(Atc, Props, IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics)))
	{
		TestEqual(TEXT("Preferred transfer characteristics is HLG (18)"), (int32)Atc.preferred_transfer_characteristics, 18);
	}
	const FVariant* NumBits = Props.Find(IElectraDecoderBitstreamProcessorInfo::NumBitsLuma);
	TestTrue(TEXT("Without an SPS the luma bit depth defaults to 8"), NumBits && NumBits->GetValue<uint8>() == 8);
	TestFalse(TEXT("Without an SPS no colorimetry is set"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	TestFalse(TEXT("Without a time_code SEI no picture timing is set"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::CommonPictureTiming));

	// Second access unit with the same messages: nothing changed, so none of them is repeated.
	TArray<uint8> Data2 = MakeAccessUnit(1000, 400, 18);
	TMap<FString, FVariant> Props2;
	RunAccessUnit(Data2, Props2, Flags);
	TestFalse(TEXT("Unchanged MDCV is not repeated"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
	TestFalse(TEXT("Unchanged CLLI is not repeated"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
	TestFalse(TEXT("Unchanged ATC is not repeated"), Props2.Contains(IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics));

	// Third access unit: only MaxCLL changes, so only the CLLI is set again.
	TArray<uint8> Data3 = MakeAccessUnit(4000, 400, 18);
	TMap<FString, FVariant> Props3;
	RunAccessUnit(Data3, Props3, Flags);
	TestFalse(TEXT("MDCV stays unset when only the CLLI changed"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
	FSEIcontent_light_level_info Clli3;
	if (TestTrue(TEXT("Changed CLLI is set again"), GetStruct(Clli3, Props3, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo)))
	{
		TestEqual(TEXT("New MaxCLL"), (int32)Clli3.max_content_light_level, 4000);
	}
	TestFalse(TEXT("ATC stays unset when only the CLLI changed"), Props3.Contains(IElectraDecoderBitstreamProcessorInfo::SeiAlternateTransferCharacteristics));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHdrSeiInequalityTest, "Media.ElectraCodecs.Contract.HdrSei.InequalitySeesEveryField", ElectraHdrSeiTests::TestFlags)
bool FElectraHdrSeiInequalityTest::RunTest(const FString& Parameters)
{
	using namespace ElectraHdrSeiTests;
	using namespace ElectraDecodersUtil::MPEG;

	// The AV1 bitstream processor sends new HDR metadata to the output only when operator!= reports a change,
	// so a field missing from the comparison would leave stale metadata on screen.
	FSEImastering_display_colour_volume Base;
	for(int32 i=0; i<3; ++i)
	{
		Base.display_primaries_x[i] = PrimaryX[i];
		Base.display_primaries_y[i] = PrimaryY[i];
	}
	Base.white_point_x = WhiteX;
	Base.white_point_y = WhiteY;
	Base.max_display_mastering_luminance = MaxLuminance;
	Base.min_display_mastering_luminance = MinLuminance;

	FSEImastering_display_colour_volume Same = Base;
	TestTrue(TEXT("MDCV copy compares equal"), Base == Same);
	TestFalse(TEXT("MDCV copy is not unequal"), Base != Same);

	for(int32 Field=0; Field<10; ++Field)
	{
		FSEImastering_display_colour_volume Changed = Base;
		switch(Field)
		{
			case 0: ++Changed.display_primaries_x[0]; break;
			case 1: ++Changed.display_primaries_y[0]; break;
			case 2: ++Changed.display_primaries_x[1]; break;
			case 3: ++Changed.display_primaries_y[1]; break;
			case 4: ++Changed.display_primaries_x[2]; break;
			case 5: ++Changed.display_primaries_y[2]; break;
			case 6: ++Changed.white_point_x; break;
			case 7: ++Changed.white_point_y; break;
			case 8: ++Changed.max_display_mastering_luminance; break;
			default: ++Changed.min_display_mastering_luminance; break;
		}
		TestTrue(FString::Printf(TEXT("MDCV field %d change is seen by operator!="), Field), Base != Changed);
		TestFalse(FString::Printf(TEXT("MDCV field %d change makes operator== false"), Field), Base == Changed);
	}

	FSEIcontent_light_level_info Light;
	Light.max_content_light_level = 1000;
	Light.max_pic_average_light_level = 400;
	FSEIcontent_light_level_info LightSame = Light;
	TestTrue(TEXT("CLLI copy compares equal"), Light == LightSame);
	TestFalse(TEXT("CLLI copy is not unequal"), Light != LightSame);
	FSEIcontent_light_level_info LightCll = Light;
	LightCll.max_content_light_level = 4000;
	TestTrue(TEXT("MaxCLL change is seen by operator!="), Light != LightCll);
	TestFalse(TEXT("MaxCLL change makes operator== false"), Light == LightCll);
	FSEIcontent_light_level_info LightFall = Light;
	LightFall.max_pic_average_light_level = 401;
	TestTrue(TEXT("MaxFALL change is seen by operator!="), Light != LightFall);
	TestFalse(TEXT("MaxFALL change makes operator== false"), Light == LightFall);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
