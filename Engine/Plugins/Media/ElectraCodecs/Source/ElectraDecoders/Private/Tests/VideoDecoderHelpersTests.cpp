// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "MediaDecoderOutput.h"
#include "MediaVideoDecoderOutput.h"
#include "ParameterDictionary.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "Utils/VideoDecoderHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the colorimetry and HDR helpers that video decoders use to turn VUI values, ISO/IEC 14496-12 'colr',
	'mdcv' and 'clli' boxes and H.265 SEI messages (ITU-T H.265 D.2.28, D.2.35, D.2.38) into the decoder output
	colorimetry and HDR information. All inputs are small hand-made byte strings. No decoder is created.
*/
namespace ElectraVideoDecoderHelpersContractTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	using FSEIMessage = ElectraDecodersUtil::MPEG::FSEIMessage;
	using EHDRType = IVideoDecoderHDRInformation::EType;
	using FColorimetryPtr = TSharedPtr<IVideoDecoderColorimetry, ESPMode::ThreadSafe>;
	using FHDRInfoPtr = TSharedPtr<IVideoDecoderHDRInformation, ESPMode::ThreadSafe>;

	// BT.2020 primaries (9), BT.2020 non constant luminance matrix (9).
	constexpr uint8 CP_BT2020 = 9;
	constexpr uint8 MC_BT2020 = 9;
	constexpr uint8 TC_PQ = 16;
	constexpr uint8 TC_HLG = 18;
	constexpr uint8 TC_BT2020_10 = 14;

	// Mastering display for BT.2020 primaries as carried in SEI and 'mdcv' (order G, B, R), D65 white point,
	// 1000 cd/m2 maximum and 0.005 cd/m2 minimum luminance. All values big endian.
	const uint8 MDCVPayload[24] =
	{
		0x21, 0x34, 0x9b, 0xaa,		// G: x=8500 y=39850
		0x19, 0x96, 0x08, 0xfc,		// B: x=6550 y=2300
		0x8a, 0x48, 0x39, 0x08,		// R: x=35400 y=14600
		0x3d, 0x13, 0x40, 0x42,		// white point: x=15635 y=16450
		0x00, 0x98, 0x96, 0x80,		// max luminance 10000000 (1000 cd/m2)
		0x00, 0x00, 0x00, 0x32		// min luminance 50 (0.005 cd/m2)
	};
	// MaxCLL 1000, MaxFALL 400.
	const uint8 CLLIPayload[4] = { 0x03, 0xe8, 0x01, 0x90 };

	FColorimetryPtr GetColorimetry(Electra::MPEG::FColorimetryHelper& InHelper)
	{
		Electra::FParamDict Dict;
		InHelper.UpdateParamDict(Dict);
		if (!Dict.HaveKey(IDecoderOutputOptionNames::Colorimetry))
		{
			return nullptr;
		}
		return Dict.GetValue(IDecoderOutputOptionNames::Colorimetry).GetSharedPointer<IVideoDecoderColorimetry>();
	}

	FHDRInfoPtr GetHDRInfo(Electra::MPEG::FHDRHelper& InHelper)
	{
		Electra::FParamDict Dict;
		InHelper.UpdateParamDict(Dict);
		if (!Dict.HaveKey(IDecoderOutputOptionNames::HDRInfo))
		{
			return nullptr;
		}
		return Dict.GetValue(IDecoderOutputOptionNames::HDRInfo).GetSharedPointer<IVideoDecoderHDRInformation>();
	}

	FSEIMessage MakeSEI(uint32 InPayloadType, const uint8* InData, int32 InNum)
	{
		FSEIMessage Msg;
		Msg.PayloadType = InPayloadType;
		Msg.Message.Append(InData, InNum);
		return Msg;
	}

	Electra::MPEG::FColorimetryHelper MakeColorimetry(uint8 InPrimaries, uint8 InTransfer, uint8 InMatrix)
	{
		Electra::MPEG::FColorimetryHelper Colorimetry;
		Colorimetry.Update(InPrimaries, InTransfer, InMatrix, 0, 5);
		return Colorimetry;
	}

	// Checks the BT.2020 mastering display above after the reorder from G,B,R to R,G,B and the ST 2086 scaling.
	void CheckBT2020Mastering(FAutomationTestBase& Test, const TCHAR* InWhat, const FVideoDecoderHDRMetadata_mastering_display_colour_volume* InMDCV)
	{
		if (!Test.TestNotNull(FString::Printf(TEXT("%s: mastering display present"), InWhat), InMDCV))
		{
			return;
		}
		const float Tol = 1.0e-5f;
		Test.TestEqual(FString::Printf(TEXT("%s: red x"), InWhat), InMDCV->display_primaries_x[0], 0.708f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: red y"), InWhat), InMDCV->display_primaries_y[0], 0.292f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: green x"), InWhat), InMDCV->display_primaries_x[1], 0.170f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: green y"), InWhat), InMDCV->display_primaries_y[1], 0.797f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: blue x"), InWhat), InMDCV->display_primaries_x[2], 0.131f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: blue y"), InWhat), InMDCV->display_primaries_y[2], 0.046f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: white x"), InWhat), InMDCV->white_point_x, 0.3127f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: white y"), InWhat), InMDCV->white_point_y, 0.329f, Tol);
		Test.TestEqual(FString::Printf(TEXT("%s: max luminance"), InWhat), InMDCV->max_display_mastering_luminance, 1000.0f, 1.0e-3f);
		Test.TestEqual(FString::Printf(TEXT("%s: min luminance"), InWhat), InMDCV->min_display_mastering_luminance, 0.005f, 1.0e-6f);
	}

	void CheckCLLI(FAutomationTestBase& Test, const TCHAR* InWhat, const FVideoDecoderHDRMetadata_content_light_level_info* InCLLI, uint16 InMaxCLL, uint16 InMaxFALL)
	{
		if (!Test.TestNotNull(FString::Printf(TEXT("%s: content light level present"), InWhat), InCLLI))
		{
			return;
		}
		Test.TestEqual(FString::Printf(TEXT("%s: MaxCLL"), InWhat), (int32)InCLLI->max_content_light_level, (int32)InMaxCLL);
		Test.TestEqual(FString::Printf(TEXT("%s: MaxFALL"), InWhat), (int32)InCLLI->max_pic_average_light_level, (int32)InMaxFALL);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersColorimetryValuesTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.ColorimetryValuesAndReuse", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersColorimetryValuesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;
	Electra::MPEG::FColorimetryHelper Helper;
	Helper.Update(CP_BT2020, TC_PQ, MC_BT2020, 1, 5);

	FColorimetryPtr First = GetColorimetry(Helper);
	if (TestTrue(TEXT("Colorimetry published"), First.IsValid() && First->GetMPEGDefinition() != nullptr))
	{
		TestEqual(TEXT("Full range flag published"), (int32)First->GetMPEGDefinition()->VideoFullRangeFlag, 1);
		TestEqual(TEXT("Video format published"), (int32)First->GetMPEGDefinition()->VideoFormat, 5);
	}

	// Any single field that changes creates a new object with the new value.
	struct FChange { uint8 CP, TC, MC, FR, VF; const TCHAR* Name; };
	const FChange Changes[] =
	{
		{ 1, TC_PQ, MC_BT2020, 1, 5, TEXT("primaries") },
		{ 1, 1, MC_BT2020, 1, 5, TEXT("transfer") },
		{ 1, 1, 1, 1, 5, TEXT("matrix") },
		{ 1, 1, 1, 0, 5, TEXT("full range flag") },
		{ 1, 1, 1, 0, 2, TEXT("video format") }
	};
	FColorimetryPtr Previous = First;
	for(const FChange& C : Changes)
	{
		Helper.Update(C.CP, C.TC, C.MC, C.FR, C.VF);
		FColorimetryPtr Now = GetColorimetry(Helper);
		TestTrue(FString::Printf(TEXT("Change of %s creates a new object"), C.Name), Now.IsValid() && Now != Previous);
		if (Now.IsValid() && Now->GetMPEGDefinition())
		{
			const IVideoDecoderColorimetry::FMPEGDefinition* Def = Now->GetMPEGDefinition();
			TestTrue(FString::Printf(TEXT("Change of %s published"), C.Name), Def->ColourPrimaries == C.CP && Def->TransferCharacteristics == C.TC &&
				Def->MatrixCoefficients == C.MC && Def->VideoFullRangeFlag == C.FR && Def->VideoFormat == C.VF);
		}
		Previous = Now;
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersColrBoxTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.ColrBox", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersColrBoxTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;
	uint8 CP = 0, TC = 0, MC = 0;

	// Malformed payloads (ISO/IEC 14496-12 'colr') leave the current values untouched.
	struct FBad { TArray<uint8> Data; const TCHAR* Name; };
	const uint8 ShortType[] = { 'n','c','l' };
	const uint8 NclxNoRange[] = { 'n','c','l','x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09 };
	const FBad Bad[] =
	{
		{ TArray<uint8>(), TEXT("empty payload") },
		{ TArray<uint8>(ShortType, UE_ARRAY_COUNT(ShortType)), TEXT("truncated colour type") },
		{ TArray<uint8>(NclxNoRange, UE_ARRAY_COUNT(NclxNoRange)), TEXT("nclx without range byte") }
	};
	for(const FBad& B : Bad)
	{
		Electra::MPEG::FColorimetryHelper Helper;
		Helper.Update(B.Data);
		TestFalse(FString::Printf(TEXT("%s: ignored on an empty helper"), B.Name), Helper.GetCurrentValues(CP, TC, MC));

		Helper.Update(1, 1, 1, 0, 5);
		FColorimetryPtr Before = GetColorimetry(Helper);
		Helper.Update(B.Data);
		TestTrue(FString::Printf(TEXT("%s: earlier values kept"), B.Name), GetColorimetry(Helper) == Before);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersHDRTypeTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.HDRTypeFromColorimetry", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersHDRTypeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;

	FVideoDecoderHDRMetadata_mastering_display_colour_volume MDCV;
	for(int32 i=0; i<3; ++i)
	{
		MDCV.display_primaries_x[i] = MDCV.display_primaries_y[i] = 0.3f;
	}
	MDCV.white_point_x = 0.3127f;
	MDCV.white_point_y = 0.329f;
	MDCV.max_display_mastering_luminance = 1000.0f;
	MDCV.min_display_mastering_luminance = 0.005f;
	FVideoDecoderHDRMetadata_content_light_level_info CLLI;
	CLLI.max_content_light_level = 1000;
	CLLI.max_pic_average_light_level = 400;
	const TOptional<FVideoDecoderHDRMetadata_mastering_display_colour_volume> NoMDCV;
	const TOptional<FVideoDecoderHDRMetadata_content_light_level_info> NoCLLI;

	// Neither block given: nothing is created.
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.Update(10, MakeColorimetry(CP_BT2020, TC_PQ, MC_BT2020), NoMDCV, NoCLLI);
		TestFalse(TEXT("No HDR information without metadata"), GetHDRInfo(Helper).IsValid());
	}

	struct FCase { int32 BitDepth; uint8 CP, TC, MC; bool bMDCV, bCLLI; EHDRType Expected; const TCHAR* Name; };
	const FCase Cases[] =
	{
		{ 10, CP_BT2020, TC_PQ, MC_BT2020, true, false, EHDRType::PQ10, TEXT("PQ 10 bit without light level is PQ10") },
		{ 12, CP_BT2020, TC_PQ, MC_BT2020, true, true, EHDRType::Unknown, TEXT("PQ only at 10 bit") },
		{ 10, CP_BT2020, TC_HLG, MC_BT2020, true, false, EHDRType::HLG10, TEXT("HLG 10 bit") },
		{ 8, CP_BT2020, TC_HLG, MC_BT2020, true, true, EHDRType::Unknown, TEXT("HLG 8 bit is not HDR") },
		{ 10, CP_BT2020, TC_BT2020_10, MC_BT2020, true, true, EHDRType::Unknown, TEXT("BT.2020 SDR transfer without alternative") },
		{ 10, 1, TC_PQ, MC_BT2020, true, true, EHDRType::Unknown, TEXT("BT.709 primaries are not HDR") },
		{ 10, CP_BT2020, TC_PQ, 1, true, true, EHDRType::Unknown, TEXT("BT.709 matrix is not HDR") }
	};
	for(const FCase& C : Cases)
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.Update(C.BitDepth, MakeColorimetry(C.CP, C.TC, C.MC), C.bMDCV ? MDCV : NoMDCV, C.bCLLI ? CLLI : NoCLLI);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(FString::Printf(TEXT("%s: info published"), C.Name), Info.IsValid()))
		{
			TestEqual(FString::Printf(TEXT("%s: type"), C.Name), (int32)Info->GetHDRType(), (int32)C.Expected);
			TestEqual(FString::Printf(TEXT("%s: mastering display"), C.Name), Info->GetMasteringDisplayColourVolume() != nullptr, C.bMDCV);
			TestEqual(FString::Printf(TEXT("%s: light level"), C.Name), Info->GetContentLightLevelInfo() != nullptr, C.bCLLI);
		}
	}

	// No colorimetry known: the unspecified defaults never select an HDR type.
	{
		Electra::MPEG::FHDRHelper Helper;
		Electra::MPEG::FColorimetryHelper NoColorimetry;
		Helper.Update(10, NoColorimetry, MDCV, CLLI);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		TestTrue(TEXT("Unknown colorimetry is not HDR"), Info.IsValid() && Info->GetHDRType() == EHDRType::Unknown);
	}

	// A second update adds to the existing object and re-evaluates the type.
	{
		Electra::MPEG::FHDRHelper Helper;
		const Electra::MPEG::FColorimetryHelper PQ = MakeColorimetry(CP_BT2020, TC_PQ, MC_BT2020);
		Helper.Update(10, PQ, MDCV, NoCLLI);
		FHDRInfoPtr First = GetHDRInfo(Helper);
		Helper.Update(10, PQ, NoMDCV, CLLI);
		FHDRInfoPtr Second = GetHDRInfo(Helper);
		TestTrue(TEXT("Second update keeps the object"), First.IsValid() && First == Second);
		TestTrue(TEXT("Second update makes it HDR10"), Second.IsValid() && Second->GetHDRType() == EHDRType::HDR10);

		// SetHDRType alone re-evaluates with new colorimetry.
		Helper.SetHDRType(10, MakeColorimetry(1, 1, 1));
		TestTrue(TEXT("SetHDRType with SDR colorimetry"), Second.IsValid() && Second->GetHDRType() == EHDRType::Unknown);

		Helper.Reset();
		Helper.SetHDRType(10, PQ);
		TestFalse(TEXT("SetHDRType without information creates nothing"), GetHDRInfo(Helper).IsValid());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersUpdateWithTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.UpdateWithParsedSEI", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersUpdateWithTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;

	ElectraDecodersUtil::MPEG::FSEImastering_display_colour_volume SeiMDCV;
	if (!ElectraDecodersUtil::MPEG::ParseFromSEIMessage(SeiMDCV, MakeSEI(FSEIMessage::PT_mastering_display_colour_volume, MDCVPayload, UE_ARRAY_COUNT(MDCVPayload))))
	{
		AddError(TEXT("The mastering display fixture does not parse"));
		return false;
	}
	ElectraDecodersUtil::MPEG::FSEIcontent_light_level_info SeiCLLI;
	SeiCLLI.max_content_light_level = 1000;
	SeiCLLI.max_pic_average_light_level = 400;
	ElectraDecodersUtil::MPEG::FSEIalternative_transfer_characteristics SeiATC;
	SeiATC.preferred_transfer_characteristics = TC_HLG;

	// Each call works on a fresh helper and creates the HDR information object.
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateWith(SeiMDCV);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(TEXT("MDCV alone creates info"), Info.IsValid()))
		{
			CheckBT2020Mastering(*this, TEXT("UpdateWith MDCV"), Info->GetMasteringDisplayColourVolume());
			TestNull(TEXT("MDCV alone has no light level"), Info->GetContentLightLevelInfo());
		}
	}
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateWith(SeiCLLI);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(TEXT("CLLI alone creates info"), Info.IsValid()))
		{
			CheckCLLI(*this, TEXT("UpdateWith CLLI"), Info->GetContentLightLevelInfo(), 1000, 400);
			TestNull(TEXT("CLLI alone has no mastering display"), Info->GetMasteringDisplayColourVolume());
		}
	}
	{
		// The alternative transfer characteristics turn BT.2020 10 bit transfer (14) into HLG.
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateWith(SeiATC);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		TestTrue(TEXT("ATC alone creates info"), Info.IsValid());
		Helper.SetHDRType(10, MakeColorimetry(CP_BT2020, TC_BT2020_10, MC_BT2020));
		TestTrue(TEXT("ATC 18 with transfer 14 is HLG10"), Info.IsValid() && Info->GetHDRType() == EHDRType::HLG10);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersMPEGBoxesTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.MdcvClliBoxes", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersMPEGBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;
	const Electra::MPEG::FColorimetryHelper PQ = MakeColorimetry(CP_BT2020, TC_PQ, MC_BT2020);
	const TArray<uint8> MDCVBox(MDCVPayload, UE_ARRAY_COUNT(MDCVPayload));
	const TArray<uint8> CLLIBox(CLLIPayload, UE_ARRAY_COUNT(CLLIPayload));

	// No boxes: nothing is created.
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateFromMPEGBoxes(10, PQ, TArray<uint8>(), TArray<uint8>());
		TestFalse(TEXT("No boxes, no HDR information"), GetHDRInfo(Helper).IsValid());
	}
	// Only the light level box.
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateFromMPEGBoxes(10, PQ, TArray<uint8>(), CLLIBox);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(TEXT("clli only: info"), Info.IsValid()))
		{
			TestNull(TEXT("clli only: no mastering display"), Info->GetMasteringDisplayColourVolume());
			CheckCLLI(*this, TEXT("clli only"), Info->GetContentLightLevelInfo(), 1000, 400);
			TestEqual(TEXT("clli only: PQ10"), (int32)Info->GetHDRType(), (int32)EHDRType::PQ10);
		}
	}
	// Truncated 'mdcv' boxes (cut in the primaries, the white point and the luminance) are ignored, and the
	// call stops there: a 'clli' box in the same call is not applied either.
	const int32 Cuts[] = { 6, 14, 23 };
	for(int32 Cut : Cuts)
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateFromMPEGBoxes(10, PQ, TArray<uint8>(MDCVPayload, Cut), CLLIBox);
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(FString::Printf(TEXT("mdcv cut at %d: info object exists"), Cut), Info.IsValid()))
		{
			TestNull(*FString::Printf(TEXT("mdcv cut at %d: no mastering display"), Cut), Info->GetMasteringDisplayColourVolume());
			TestNull(*FString::Printf(TEXT("mdcv cut at %d: no light level"), Cut), Info->GetContentLightLevelInfo());
		}
	}
	// Truncated 'clli' box is ignored; the valid 'mdcv' in the same call is kept.
	const int32 ClliCuts[] = { 1, 3 };
	for(int32 Cut : ClliCuts)
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.UpdateFromMPEGBoxes(10, PQ, MDCVBox, TArray<uint8>(CLLIPayload, Cut));
		FHDRInfoPtr Info = GetHDRInfo(Helper);
		if (TestTrue(FString::Printf(TEXT("clli cut at %d: info"), Cut), Info.IsValid()))
		{
			CheckBT2020Mastering(*this, *FString::Printf(TEXT("clli cut at %d"), Cut), Info->GetMasteringDisplayColourVolume());
			TestNull(*FString::Printf(TEXT("clli cut at %d: no light level"), Cut), Info->GetContentLightLevelInfo());
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVideoHelpersSEIUpdateTest, "Media.ElectraCodecs.Contract.VideoDecoderHelpers.SEIMessageUpdate", ElectraVideoDecoderHelpersContractTests::TestFlags)
bool FElectraVideoHelpersSEIUpdateTest::RunTest(const FString& Parameters)
{
	using namespace ElectraVideoDecoderHelpersContractTests;
	const Electra::MPEG::FColorimetryHelper PQ = MakeColorimetry(CP_BT2020, TC_PQ, MC_BT2020);
	const FSEIMessage SeiMDCV = MakeSEI(FSEIMessage::PT_mastering_display_colour_volume, MDCVPayload, UE_ARRAY_COUNT(MDCVPayload));
	const FSEIMessage SeiCLLI = MakeSEI(FSEIMessage::PT_content_light_level_info, CLLIPayload, UE_ARRAY_COUNT(CLLIPayload));
	const uint8 OtherCLLIPayload[4] = { 0x02, 0x58, 0x00, 0xc8 };	// MaxCLL 600, MaxFALL 200
	const FSEIMessage SeiCLLI2 = MakeSEI(FSEIMessage::PT_content_light_level_info, OtherCLLIPayload, 4);
	const uint8 ATCPayload[1] = { TC_HLG };
	const FSEIMessage SeiATC = MakeSEI(FSEIMessage::PT_alternative_transfer_characteristics, ATCPayload, 1);
	const uint8 TimeCodePayload[2] = { 0x00, 0x00 };
	const FSEIMessage SeiOther = MakeSEI(FSEIMessage::PT_time_code, TimeCodePayload, 2);
	const TArray<FSEIMessage> None;

	// Global (parameter set) SEIs are used on the first update; unrelated SEI types are skipped.
	Electra::MPEG::FHDRHelper Helper;
	Helper.Update(10, PQ, TArray<FSEIMessage>({ SeiOther, SeiMDCV, SeiCLLI }), None, true);
	FHDRInfoPtr First = GetHDRInfo(Helper);
	TestTrue(TEXT("Global SEIs after an unrelated SEI: HDR10"), First.IsValid() && First->GetHDRType() == EHDRType::HDR10);

	// Global SEIs are only used on the first update after a reset.
	Helper.Update(10, PQ, TArray<FSEIMessage>({ SeiCLLI2 }), None, false);
	TestTrue(TEXT("Later global SEIs ignored"), GetHDRInfo(Helper) == First);

	// A different local light level replaces the object and keeps the earlier mastering display.
	Helper.Update(10, PQ, None, TArray<FSEIMessage>({ SeiCLLI2 }), false);
	FHDRInfoPtr Second = GetHDRInfo(Helper);
	if (TestTrue(TEXT("Changed local SEI: new object"), Second.IsValid() && Second != First))
	{
		CheckCLLI(*this, TEXT("Changed local SEI"), Second->GetContentLightLevelInfo(), 600, 200);
		CheckBT2020Mastering(*this, TEXT("Changed local SEI"), Second->GetMasteringDisplayColourVolume());
		TestEqual(TEXT("Changed local SEI: HDR10"), (int32)Second->GetHDRType(), (int32)EHDRType::HDR10);
	}

	// After a reset the global SEIs apply again. The alternative transfer characteristics SEI with
	// value 18 makes BT.2020 10 bit transfer (14) HLG.
	Helper.Reset();
	Helper.Update(10, MakeColorimetry(CP_BT2020, TC_BT2020_10, MC_BT2020), TArray<FSEIMessage>({ SeiATC }), None, true);
	FHDRInfoPtr Hlg = GetHDRInfo(Helper);
	if (TestTrue(TEXT("ATC SEI: info"), Hlg.IsValid()))
	{
		TestEqual(TEXT("ATC SEI: HLG10"), (int32)Hlg->GetHDRType(), (int32)EHDRType::HLG10);
		TestNull(TEXT("ATC SEI: no mastering display"), Hlg->GetMasteringDisplayColourVolume());
	}

	// Short SEI payloads are stored but rejected by the payload parser: no metadata is published.
	{
		const FSEIMessage ShortMDCV = MakeSEI(FSEIMessage::PT_mastering_display_colour_volume, MDCVPayload, 23);
		const FSEIMessage ShortCLLI = MakeSEI(FSEIMessage::PT_content_light_level_info, CLLIPayload, 3);
		const FSEIMessage EmptyATC = MakeSEI(FSEIMessage::PT_alternative_transfer_characteristics, ATCPayload, 0);
		Electra::MPEG::FHDRHelper Short;
		Short.Update(10, MakeColorimetry(CP_BT2020, TC_BT2020_10, MC_BT2020), None, TArray<FSEIMessage>({ ShortMDCV, ShortCLLI, EmptyATC }), true);
		FHDRInfoPtr Info = GetHDRInfo(Short);
		if (TestTrue(TEXT("Short SEIs: info"), Info.IsValid()))
		{
			TestNull(TEXT("Short SEIs: no mastering display"), Info->GetMasteringDisplayColourVolume());
			TestNull(TEXT("Short SEIs: no light level"), Info->GetContentLightLevelInfo());
			TestEqual(TEXT("Short SEIs: not HDR"), (int32)Info->GetHDRType(), (int32)EHDRType::Unknown);
		}
	}

	// No HDR SEIs at all: nothing is created.
	{
		Electra::MPEG::FHDRHelper Empty;
		Empty.Update(10, PQ, TArray<FSEIMessage>({ SeiOther }), TArray<FSEIMessage>({ SeiOther }), true);
		TestFalse(TEXT("No HDR SEIs: no information"), GetHDRInfo(Empty).IsValid());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
