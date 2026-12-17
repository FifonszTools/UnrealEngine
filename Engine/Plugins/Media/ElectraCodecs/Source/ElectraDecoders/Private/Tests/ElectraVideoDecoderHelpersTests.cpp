// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utils/VideoDecoderHelpers.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "MediaDecoderOutput.h"
#include "MediaVideoDecoderOutput.h"
#include "ParameterDictionary.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the HDR and timecode helpers that the video decoders use to publish HDR information and
	timecodes with each decoded frame. Fixtures are small hand-made 'mdcv' and 'clli' box payloads
	(ISO/IEC 14496-12 / ITU-T H.265 D.2.28 and D.2.35 field layout).
	No decoder is created.
*/
namespace ElectraVideoDecoderHelpersTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// Mastering display colour volume in box / SEI order G, B, R (BT.2020 primaries, D65 white point), max 1000 cd/m2, min 0.005 cd/m2.
	const uint8 MDCV_BT2020_1000[] = {
		0x21,0x34, 0x9b,0xaa,		// G x=8500 y=39850
		0x19,0x96, 0x08,0xfc,		// B x=6550 y=2300
		0x8a,0x48, 0x39,0x08,		// R x=35400 y=14600
		0x3d,0x13, 0x40,0x42,		// white x=15635 y=16450
		0x00,0x98,0x96,0x80,		// max 10000000 (units of 0.0001 cd/m2)
		0x00,0x00,0x00,0x32			// min 50
	};
	// Content light level: MaxCLL 1000, MaxFALL 400.
	const uint8 CLLI_1000_400[] = { 0x03,0xe8, 0x01,0x90 };

	TArray<uint8> ToArray(const uint8* InData, int32 InNum)
	{
		return TArray<uint8>(InData, InNum);
	}

	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> GetHDRInfo(Electra::MPEG::FHDRHelper& InHelper)
	{
		Electra::FParamDict Dict;
		InHelper.UpdateParamDict(Dict);
		return Dict.GetValue(IDecoderOutputOptionNames::HDRInfo).GetSharedPointer<const IVideoDecoderHDRInformation>();
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoDecoderHelpersHDRBoxesTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.HDRFromMdcvAndClliBoxes", ElectraVideoDecoderHelpersTests::TestFlags)
bool FElectraVideoDecoderHelpersHDRBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersTests;
	Electra::MPEG::FColorimetryHelper Colorimetry;
	Colorimetry.Update(9, 16, 9, 0, 5);		// BT.2020, PQ

	Electra::MPEG::FHDRHelper Helper;
	TestFalse(TEXT("No HDR info before the first update"), GetHDRInfo(Helper).IsValid());

	Helper.UpdateFromMPEGBoxes(10, Colorimetry, ToArray(MDCV_BT2020_1000, UE_ARRAY_COUNT(MDCV_BT2020_1000)), ToArray(CLLI_1000_400, UE_ARRAY_COUNT(CLLI_1000_400)));
	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
	if (!TestTrue(TEXT("mdcv + clli publish HDR info"), Info.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("10 bit PQ BT.2020 with both metadata boxes is HDR10"), Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HDR10);
	const FVideoDecoderHDRMetadata_mastering_display_colour_volume* Mdcv = Info->GetMasteringDisplayColourVolume();
	const FVideoDecoderHDRMetadata_content_light_level_info* Clli = Info->GetContentLightLevelInfo();
	if (TestNotNull(TEXT("Mastering display colour volume present"), Mdcv))
	{
		// Output index 0=red, 1=green, 2=blue (MediaVideoDecoderOutput.h); the box order is G, B, R. Chroma unit 0.00002.
		TestEqual(TEXT("Red x"), Mdcv->display_primaries_x[0], 0.708f, 1.0e-5f);
		TestEqual(TEXT("Red y"), Mdcv->display_primaries_y[0], 0.292f, 1.0e-5f);
		TestEqual(TEXT("Green x"), Mdcv->display_primaries_x[1], 0.170f, 1.0e-5f);
		TestEqual(TEXT("Green y"), Mdcv->display_primaries_y[1], 0.797f, 1.0e-5f);
		TestEqual(TEXT("Blue x"), Mdcv->display_primaries_x[2], 0.131f, 1.0e-5f);
		TestEqual(TEXT("Blue y"), Mdcv->display_primaries_y[2], 0.046f, 1.0e-5f);
		TestEqual(TEXT("White x"), Mdcv->white_point_x, 0.3127f, 1.0e-5f);
		TestEqual(TEXT("White y"), Mdcv->white_point_y, 0.329f, 1.0e-5f);
		// Luminance unit 0.0001 cd/m2.
		TestEqual(TEXT("Max luminance in cd/m2"), Mdcv->max_display_mastering_luminance, 1000.0f, 1.0e-3f);
		TestEqual(TEXT("Min luminance in cd/m2"), Mdcv->min_display_mastering_luminance, 0.005f, 1.0e-6f);
	}
	if (TestNotNull(TEXT("Content light level present"), Clli))
	{
		TestEqual(TEXT("MaxCLL"), (int32)Clli->max_content_light_level, 1000);
		TestEqual(TEXT("MaxFALL"), (int32)Clli->max_pic_average_light_level, 400);
	}

	// Only the mastering display metadata, no content light level: PQ10, not HDR10.
	Electra::MPEG::FHDRHelper MdcvOnly;
	FVideoDecoderHDRMetadata_mastering_display_colour_volume Md {};
	Md.max_display_mastering_luminance = 4000.0f;
	MdcvOnly.Update(10, Colorimetry, TOptional<FVideoDecoderHDRMetadata_mastering_display_colour_volume>(Md), TOptional<FVideoDecoderHDRMetadata_content_light_level_info>());
	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> MdInfo = GetHDRInfo(MdcvOnly);
	if (TestTrue(TEXT("Mastering display metadata alone publishes HDR info"), MdInfo.IsValid()))
	{
		TestTrue(TEXT("PQ without content light level is PQ10"), MdInfo->GetHDRType() == IVideoDecoderHDRInformation::EType::PQ10);
		TestNull(TEXT("No content light level"), MdInfo->GetContentLightLevelInfo());
		TestTrue(TEXT("Mastering display values are kept"), MdInfo->GetMasteringDisplayColourVolume() && MdInfo->GetMasteringDisplayColourVolume()->max_display_mastering_luminance == 4000.0f);
	}

	// 8 bit content with the same colorimetry is not HDR.
	Electra::MPEG::FHDRHelper EightBit;
	EightBit.UpdateFromMPEGBoxes(8, Colorimetry, ToArray(MDCV_BT2020_1000, UE_ARRAY_COUNT(MDCV_BT2020_1000)), ToArray(CLLI_1000_400, UE_ARRAY_COUNT(CLLI_1000_400)));
	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> EightInfo = GetHDRInfo(EightBit);
	TestTrue(TEXT("8 bit PQ is HDR type Unknown"), EightInfo.IsValid() && EightInfo->GetHDRType() == IVideoDecoderHDRInformation::EType::Unknown);

	// A truncated mdcv box is ignored (no mastering display values).
	Electra::MPEG::FHDRHelper Truncated;
	Truncated.UpdateFromMPEGBoxes(10, Colorimetry, ToArray(MDCV_BT2020_1000, 20), TArray<uint8>());
	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> TruncInfo = GetHDRInfo(Truncated);
	TestTrue(TEXT("Truncated mdcv box gives no mastering display values"), TruncInfo.IsValid() && TruncInfo->GetMasteringDisplayColourVolume() == nullptr);

	Helper.Reset();
	TestFalse(TEXT("Reset drops the HDR info"), GetHDRInfo(Helper).IsValid());
	return true;
}


#endif // WITH_DEV_AUTOMATION_TESTS
