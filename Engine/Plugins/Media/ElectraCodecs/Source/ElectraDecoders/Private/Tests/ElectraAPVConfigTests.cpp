// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utils/OpenAPV/ElectraUtilsAPVVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	APV (Advanced Professional Video) parser tests. All fixtures are small byte strings written by hand from the
	APV bitstream specification (pbu_header, frame_header / frame_info) and the APV ISOBMFF binding
	(APVDecoderConfigurationRecord). No decoder is created and no media is decoded.
*/
namespace ElectraAPVConfigTests
{
	using namespace ElectraDecodersUtil::APVVideo;

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// Primary frame PBU (pbu_type 1, group_id 1): profile 33, level_idc 123, band 2, 1920x1080, chroma_format_idc 2,
	// bit_depth_minus8 2, capture_time_distance 1, colour description BT.2020 / PQ / BT.2020 NCL, full range.
	const uint8 FramePrimaryColor[] = { 0x01, 0x00, 0x01, 0x00, 0x21, 0x7b, 0x40, 0x00, 0x07, 0x80, 0x00, 0x04, 0x38, 0x22, 0x01, 0x00, 0x00, 0x84, 0x88, 0x04, 0xc0 };
	// Non-primary frame PBU (pbu_type 2, group_id 2): profile 44, level_idc 153, band 3, 1280x720, chroma_format_idc 2,
	// bit_depth_minus8 4, capture_time_distance 0, no colour description.
	const uint8 FrameNonPrimary[] = { 0x02, 0x00, 0x02, 0x00, 0x2c, 0x99, 0x60, 0x00, 0x05, 0x00, 0x00, 0x02, 0xd0, 0x24, 0x00, 0x00, 0x00, 0x00 };
	// Metadata PBU (pbu_type 65) with two payload bytes. It is not a frame.
	const uint8 MetadataPBU[] = { 0x41, 0x00, 0x00, 0x00, 0xaa, 0xbb };

	// The decoder configuration record the two frames above must produce, in PBU type order.
	const uint8 ExpectedDCR[] =
	{
		0x01, 0x02,
		0x01, 0x01, 0x03, 0x21, 0x7b, 0x02, 0x00, 0x00, 0x07, 0x80, 0x00, 0x00, 0x04, 0x38, 0x22, 0x01, 0x09, 0x10, 0x09, 0x80,
		0x02, 0x01, 0x01, 0x2c, 0x99, 0x03, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x02, 0xd0, 0x24, 0x00
	};

	template <int32 N>
	TConstArrayView<uint8> View(const uint8 (&InBytes)[N])
	{
		return TConstArrayView<uint8>(InBytes, N);
	}

	TConstArrayView64<uint8> View64(const TArray<uint8>& InBytes)
	{
		return TConstArrayView64<uint8>(InBytes.GetData(), InBytes.Num());
	}

	// Appends a 32 bit big endian pbu_size followed by the PBU bytes.
	void AppendPBU(TArray<uint8>& InOutAU, TConstArrayView<uint8> InPBU)
	{
		const uint32 Size = (uint32)InPBU.Num();
		InOutAU.Add((uint8)(Size >> 24));
		InOutAU.Add((uint8)((Size >> 16) & 0xff));
		InOutAU.Add((uint8)((Size >> 8) & 0xff));
		InOutAU.Add((uint8)(Size & 0xff));
		InOutAU.Append(InPBU.GetData(), InPBU.Num());
	}

	// Appends the access unit size field and the 'aPv1' signature.
	void AppendSizeAndSignature(TArray<uint8>& InOutAU)
	{
		const uint8 Header[] = { 0x00, 0x00, 0x00, 0x39, 0x61, 0x50, 0x76, 0x31 };
		InOutAU.Append(Header, UE_ARRAY_COUNT(Header));
	}

	// Access unit with size, signature, primary frame, metadata and non-primary frame.
	TArray<uint8> MakeFullAU()
	{
		TArray<uint8> AU;
		AppendSizeAndSignature(AU);
		AppendPBU(AU, View(FramePrimaryColor));
		AppendPBU(AU, View(MetadataPBU));
		AppendPBU(AU, View(FrameNonPrimary));
		return AU;
	}

	void TestPrimaryValues(FAutomationTestBase& InTest, const FString& InWhat, const FAPVDecoderConfigurationRecord& InRecord)
	{
		InTest.TestEqual(InWhat + TEXT(": width"), InRecord.GetWidth(), 1920U);
		InTest.TestEqual(InWhat + TEXT(": height"), InRecord.GetHeight(), 1080U);
		InTest.TestEqual(InWhat + TEXT(": profile"), (int32)InRecord.GetProfile(), 33);
		InTest.TestEqual(InWhat + TEXT(": level"), (int32)InRecord.GetLevel(), 123);
		InTest.TestEqual(InWhat + TEXT(": band"), (int32)InRecord.GetBand(), 2);
		InTest.TestEqual(InWhat + TEXT(": bit depth"), (int32)InRecord.GetBitDepth(), 10);
		InTest.TestEqual(InWhat + TEXT(": colour primaries"), (int32)InRecord.GetColorInfo().ColorPrimaries, 9);
		InTest.TestEqual(InWhat + TEXT(": transfer"), (int32)InRecord.GetColorInfo().TransferCharacteristics, 16);
		InTest.TestEqual(InWhat + TEXT(": matrix"), (int32)InRecord.GetColorInfo().MatrixCoefficients, 9);
		InTest.TestEqual(InWhat + TEXT(": full range"), (int32)InRecord.GetColorInfo().VideoFullRangeFlag, 1);
		InTest.TestEqual(InWhat + TEXT(": frame variants"), InRecord.GetNumEncodedFrameVariants(), 2);
		InTest.TestEqual(InWhat + TEXT(": RFC 6381 uses the largest profile, level and band"), InRecord.GetCodecSpecifierRFC6381(), FString(TEXT("apv1.apvf44.apvl153.apvb3")));
		const TArray<FAPVDecoderConfigurationRecord::FConfigurationEntry>& Entries = InRecord.GetConfigurationEntries();
		if (InTest.TestEqual(InWhat + TEXT(": entries"), Entries.Num(), 2))
		{
			InTest.TestEqual(InWhat + TEXT(": entry 0 type"), (int32)Entries[0].PBUType, 1);
			InTest.TestEqual(InWhat + TEXT(": entry 1 type"), (int32)Entries[1].PBUType, 2);
			if (InTest.TestEqual(InWhat + TEXT(": entry 1 frame infos"), Entries[1].FrameInfos.Num(), 1))
			{
				const FFrameInfo& Fi = Entries[1].FrameInfos[0];
				InTest.TestEqual(InWhat + TEXT(": entry 1 width"), Fi.FrameWidth, 1280U);
				InTest.TestEqual(InWhat + TEXT(": entry 1 height"), Fi.FrameHeight, 720U);
				InTest.TestEqual(InWhat + TEXT(": entry 1 chroma format"), (int32)Fi.ChromaFormatIDC, 2);
				InTest.TestEqual(InWhat + TEXT(": entry 1 bit depth minus 8"), (int32)Fi.BitDepthMinus8, 4);
				InTest.TestFalse(InWhat + TEXT(": entry 1 has no colour description"), Fi.bHaveColorDescription);
			}
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAPVFrameHeaderTest, "Media.ElectraCodecs.Contract.APV.FrameHeader", ElectraAPVConfigTests::TestFlags)
bool FElectraAPVFrameHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAPVConfigTests;
	FFrameInfo Fi;
	if (TestTrue(TEXT("Frame header with colour description parses"), ParseFrameHeader(Fi, View(FramePrimaryColor))))
	{
		TestEqual(TEXT("profile_idc"), (int32)Fi.ProfileIDC, 33);
		TestEqual(TEXT("level_idc"), (int32)Fi.LevelIDC, 123);
		TestEqual(TEXT("band_idc"), (int32)Fi.BandIDC, 2);
		TestEqual(TEXT("frame_width"), Fi.FrameWidth, 1920U);
		TestEqual(TEXT("frame_height"), Fi.FrameHeight, 1080U);
		TestEqual(TEXT("chroma_format_idc"), (int32)Fi.ChromaFormatIDC, 2);
		TestEqual(TEXT("bit_depth_minus8"), (int32)Fi.BitDepthMinus8, 2);
		TestEqual(TEXT("capture_time_distance"), (int32)Fi.CaptureTimeDistance, 1);
		TestTrue(TEXT("colour description present"), Fi.bHaveColorDescription);
		TestEqual(TEXT("color_primaries"), (int32)Fi.ColorInfo.ColorPrimaries, 9);
		TestEqual(TEXT("transfer_characteristics"), (int32)Fi.ColorInfo.TransferCharacteristics, 16);
		TestEqual(TEXT("matrix_coefficients"), (int32)Fi.ColorInfo.MatrixCoefficients, 9);
		TestEqual(TEXT("full_range_flag"), (int32)Fi.ColorInfo.VideoFullRangeFlag, 1);
	}

	FFrameInfo Fi2;
	if (TestTrue(TEXT("Frame header without colour description parses"), ParseFrameHeader(Fi2, View(FrameNonPrimary))))
	{
		TestEqual(TEXT("profile_idc"), (int32)Fi2.ProfileIDC, 44);
		TestEqual(TEXT("level_idc"), (int32)Fi2.LevelIDC, 153);
		TestEqual(TEXT("band_idc"), (int32)Fi2.BandIDC, 3);
		TestEqual(TEXT("frame_width"), Fi2.FrameWidth, 1280U);
		TestEqual(TEXT("frame_height"), Fi2.FrameHeight, 720U);
		TestFalse(TEXT("no colour description"), Fi2.bHaveColorDescription);
		TestEqual(TEXT("colour primaries keep the unspecified default"), (int32)Fi2.ColorInfo.ColorPrimaries, 2);
	}

	// One byte short of the fixed frame_info and reserved fields.
	FFrameInfo Fi3;
	TestFalse(TEXT("Truncated frame header is rejected"), ParseFrameHeader(Fi3, TConstArrayView<uint8>(FrameNonPrimary, UE_ARRAY_COUNT(FrameNonPrimary) - 1)));

	// Colour description flag set, but the colour fields are cut off.
	uint8 CutColor[UE_ARRAY_COUNT(FrameNonPrimary)];
	FMemory::Memcpy(CutColor, FrameNonPrimary, sizeof(CutColor));
	CutColor[17] = 0x80;
	FFrameInfo Fi4;
	TestFalse(TEXT("Colour description cut off is rejected"), ParseFrameHeader(Fi4, View(CutColor)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAPVFormatInfoTest, "Media.ElectraCodecs.Contract.APV.FormatInfo", ElectraAPVConfigTests::TestFlags)
bool FElectraAPVFormatInfoTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAPVConfigTests;
	struct FCase
	{
		uint32 Profile;
		const TCHAR* Name;
	};
	const FCase Cases[] =
	{
		{ 33, TEXT("422-10") }, { 44, TEXT("422-12") }, { 55, TEXT("444-10") }, { 66, TEXT("444-12") },
		{ 77, TEXT("4444-10") }, { 88, TEXT("4444-12") }, { 99, TEXT("400-10") }, { 0, TEXT("Unknown") }, { 34, TEXT("Unknown") }
	};
	for (const FCase& Case : Cases)
	{
		TestEqual(FString::Printf(TEXT("Profile %u at level 2"), Case.Profile), FAPVDecoderConfigurationRecord::GetFormatInfo(Case.Profile, 60), FString::Printf(TEXT("%s Profile, level 2.0"), Case.Name));
	}
	TestEqual(TEXT("Lowest level is level 1"), FAPVDecoderConfigurationRecord::GetFormatInfo(33, 30), FString(TEXT("422-10 Profile, level 1.0")));
	TestEqual(TEXT("level_idc below 30 is unknown"), FAPVDecoderConfigurationRecord::GetFormatInfo(33, 29), FString(TEXT("422-10 Profile at unknown level")));
	TestEqual(TEXT("level_idc 240 and above is unknown"), FAPVDecoderConfigurationRecord::GetFormatInfo(33, 240), FString(TEXT("422-10 Profile at unknown level")));

	FAPVDecoderConfigurationRecord Record;
	TestEqual(TEXT("Unparsed record has unknown profile and level"), Record.GetFormatInfo(), FString(TEXT("APV, Unknown Profile at unknown level")));
	TestTrue(TEXT("Expected record parses"), Record.Parse(View(ExpectedDCR)));
	TestTrue(TEXT("Parsed record reports the primary frame profile"), Record.GetFormatInfo().StartsWith(TEXT("APV, 422-10 Profile, level 4.")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAPVDecoderConfigParseTest, "Media.ElectraCodecs.Contract.APV.DecoderConfigParse", ElectraAPVConfigTests::TestFlags)
bool FElectraAPVDecoderConfigParseTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAPVConfigTests;
	{
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Record with a primary and a non-primary entry parses"), Record.Parse(View(ExpectedDCR))))
		{
			TestPrimaryValues(*this, TEXT("Parse"), Record);
			TestTrue(TEXT("Raw data is the input"), Record.GetRawData() == TArray<uint8>(ExpectedDCR, UE_ARRAY_COUNT(ExpectedDCR)));
		}
	}
	{
		// Only a non-primary entry: the record is accepted but there are no primary convenience values.
		const uint8 NoPrimary[] = { 0x01, 0x01, 0x02, 0x01, 0x01, 0x2c, 0x99, 0x03, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x02, 0xd0, 0x24, 0x00 };
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Record without primary entry parses"), Record.Parse(View(NoPrimary))))
		{
			TestEqual(TEXT("No primary: width stays 0"), Record.GetWidth(), 0U);
			TestEqual(TEXT("No primary: profile stays 0"), (int32)Record.GetProfile(), 0);
			TestEqual(TEXT("No primary: one variant"), Record.GetNumEncodedFrameVariants(), 1);
			TestEqual(TEXT("No primary: RFC 6381 from the entry"), Record.GetCodecSpecifierRFC6381(), FString(TEXT("apv1.apvf44.apvl153.apvb3")));
		}
	}
	{
		// Primary entry with two frame infos (not conformant, but still parsed); values come from the first one.
		const uint8 TwoPrimary[] =
		{
			0x01, 0x01, 0x01, 0x02,
			0x01, 0x21, 0x3c, 0x00, 0x00, 0x00, 0x02, 0x80, 0x00, 0x00, 0x01, 0xe0, 0x22, 0x00,
			0x01, 0x21, 0x5a, 0x01, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x02, 0xd0, 0x22, 0x00
		};
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Primary entry with two frame infos parses"), Record.Parse(View(TwoPrimary))))
		{
			TestEqual(TEXT("Two primary: width from the first frame info"), Record.GetWidth(), 640U);
			TestEqual(TEXT("Two primary: height from the first frame info"), Record.GetHeight(), 480U);
			TestEqual(TEXT("Two primary: colour keeps the unspecified default"), (int32)Record.GetColorInfo().ColorPrimaries, 2);
			TestEqual(TEXT("Two primary: two variants"), Record.GetNumEncodedFrameVariants(), 2);
			TestEqual(TEXT("Two primary: RFC 6381 uses the largest values"), Record.GetCodecSpecifierRFC6381(), FString(TEXT("apv1.apvf33.apvl90.apvb1")));
		}
	}
	{
		// The entry count says 5 but only one entry follows: the parser stops at the end of the data.
		TArray<uint8> Short(ExpectedDCR, 22);
		Short[1] = 5;
		FAPVDecoderConfigurationRecord Record;
		TestTrue(TEXT("Entry count larger than the data stops at the end"), Record.Parse(Short));
		TestEqual(TEXT("Entry count larger than the data: one entry"), Record.GetConfigurationEntries().Num(), 1);
	}

	FAPVDecoderConfigurationRecord Bad;
	TestFalse(TEXT("Empty record is rejected"), Bad.Parse(TConstArrayView<uint8>()));
	const uint8 OnlyVersion[] = { 0x01 };
	TestFalse(TEXT("Record with only the version is rejected"), Bad.Parse(View(OnlyVersion)));
	TArray<uint8> WrongVersion(ExpectedDCR, UE_ARRAY_COUNT(ExpectedDCR));
	WrongVersion[0] = 2;
	TestFalse(TEXT("configurationVersion other than 1 is rejected"), Bad.Parse(WrongVersion));
	TestTrue(TEXT("Rejected record has no raw data"), Bad.GetRawData().IsEmpty());
	const uint8 NoEntries[] = { 0x01, 0x00 };
	TestFalse(TEXT("Record with no entries is rejected"), Bad.Parse(View(NoEntries)));
	TestFalse(TEXT("Frame info cut off is rejected"), Bad.Parse(TConstArrayView<uint8>(ExpectedDCR, 12)));
	TestFalse(TEXT("Colour description cut off is rejected"), Bad.Parse(TConstArrayView<uint8>(ExpectedDCR, 20)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAPVParseFromAUTest, "Media.ElectraCodecs.Contract.APV.ParseFromAU", ElectraAPVConfigTests::TestFlags)
bool FElectraAPVParseFromAUTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAPVConfigTests;
	{
		const TArray<uint8> AU = MakeFullAU();
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Access unit with size, signature and frames parses"), Record.ParseFromAU(View64(AU))))
		{
			TestPrimaryValues(*this, TEXT("ParseFromAU"), Record);
			TestTrue(TEXT("Built decoder configuration record"), Record.GetRawData() == TArray<uint8>(ExpectedDCR, UE_ARRAY_COUNT(ExpectedDCR)));

			FAPVDecoderConfigurationRecord RoundTrip;
			if (TestTrue(TEXT("Built record parses again"), RoundTrip.Parse(Record.GetRawData())))
			{
				TestPrimaryValues(*this, TEXT("Round trip"), RoundTrip);
			}
		}
	}
	{
		// No size and signature, a single non-primary frame: its values are used.
		TArray<uint8> AU;
		AppendPBU(AU, View(FrameNonPrimary));
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Single non-primary frame parses"), Record.ParseFromAU(View64(AU))))
		{
			TestEqual(TEXT("Single frame: width"), Record.GetWidth(), 1280U);
			TestEqual(TEXT("Single frame: height"), Record.GetHeight(), 720U);
			TestEqual(TEXT("Single frame: profile"), (int32)Record.GetProfile(), 44);
			TestEqual(TEXT("Single frame: bit depth"), (int32)Record.GetBitDepth(), 12);
			TestEqual(TEXT("Single frame: one entry"), Record.GetConfigurationEntries().Num(), 1);
		}
	}
	{
		// Two primary frames go into one entry with two frame infos.
		TArray<uint8> AU;
		AppendPBU(AU, View(FramePrimaryColor));
		AppendPBU(AU, View(FramePrimaryColor));
		FAPVDecoderConfigurationRecord Record;
		if (TestTrue(TEXT("Two primary frames parse"), Record.ParseFromAU(View64(AU))))
		{
			TestEqual(TEXT("Two primary frames: one entry"), Record.GetConfigurationEntries().Num(), 1);
			TestEqual(TEXT("Two primary frames: two variants"), Record.GetNumEncodedFrameVariants(), 2);
			TestEqual(TEXT("Two primary frames: width"), Record.GetWidth(), 1920U);
			const TArray<uint8>& Raw = Record.GetRawData();
			if (TestTrue(TEXT("Two primary frames: raw data has the header"), Raw.Num() >= 4))
			{
				TestEqual(TEXT("Two primary frames: raw entry count"), (int32)Raw[1], 1);
				TestEqual(TEXT("Two primary frames: raw frame info count"), (int32)Raw[3], 2);
			}
		}
	}
	{
		TArray<uint8> AU;
		AppendPBU(AU, View(MetadataPBU));
		FAPVDecoderConfigurationRecord Record;
		TestFalse(TEXT("Access unit without a frame is rejected"), Record.ParseFromAU(View64(AU)));
	}
	{
		TArray<uint8> AU;
		AppendPBU(AU, TConstArrayView<uint8>(FramePrimaryColor, 10));
		FAPVDecoderConfigurationRecord Record;
		TestFalse(TEXT("Access unit with a truncated frame header is rejected"), Record.ParseFromAU(View64(AU)));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAPVFramePBUSubsamplesTest, "Media.ElectraCodecs.Contract.APV.FramePBUSubsamples", ElectraAPVConfigTests::TestFlags)
bool FElectraAPVFramePBUSubsamplesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraAPVConfigTests;
	{
		// Size and signature, primary frame (25 bytes with size), metadata (10), non-primary frame (22).
		const TArray<uint8> AU = MakeFullAU();
		TArray<FFramePBUInfo> Infos;
		ParseAUIntoFramePBUSubsamples(Infos, View64(AU));
		if (TestEqual(TEXT("Size and signature: two frames"), Infos.Num(), 2))
		{
			TestEqual(TEXT("Primary frame offset skips size and signature"), Infos[0].PBUOffset, (int64)8);
			TestEqual(TEXT("Primary frame size runs up to the next frame"), Infos[0].PBUSize, 35U);
			TestTrue(TEXT("First frame is primary"), Infos[0].bIsPrimaryFrame);
			TestEqual(TEXT("Non-primary frame offset"), Infos[1].PBUOffset, (int64)43);
			TestEqual(TEXT("Non-primary frame size runs to the end"), Infos[1].PBUSize, 22U);
			TestFalse(TEXT("Second frame is not primary"), Infos[1].bIsPrimaryFrame);
		}
	}
	{
		TArray<uint8> AU = { 0x61, 0x50, 0x76, 0x31 };
		AppendPBU(AU, View(FramePrimaryColor));
		TArray<FFramePBUInfo> Infos;
		ParseAUIntoFramePBUSubsamples(Infos, View64(AU));
		if (TestEqual(TEXT("Signature only: one frame"), Infos.Num(), 1))
		{
			TestEqual(TEXT("Signature only: offset skips the signature"), Infos[0].PBUOffset, (int64)4);
			TestEqual(TEXT("Signature only: size"), Infos[0].PBUSize, 25U);
			TestTrue(TEXT("Signature only: primary"), Infos[0].bIsPrimaryFrame);
		}
	}
	{
		TArray<uint8> AU;
		AppendPBU(AU, View(FrameNonPrimary));
		TArray<FFramePBUInfo> Infos;
		ParseAUIntoFramePBUSubsamples(Infos, View64(AU));
		if (TestEqual(TEXT("No header: one frame"), Infos.Num(), 1))
		{
			TestEqual(TEXT("No header: offset 0"), Infos[0].PBUOffset, (int64)0);
			TestEqual(TEXT("No header: size"), Infos[0].PBUSize, 22U);
			TestFalse(TEXT("No header: not primary"), Infos[0].bIsPrimaryFrame);
		}
	}
	{
		TArray<uint8> AU;
		AppendPBU(AU, View(MetadataPBU));
		TArray<FFramePBUInfo> Infos;
		ParseAUIntoFramePBUSubsamples(Infos, View64(AU));
		TestEqual(TEXT("Metadata only: no frames"), Infos.Num(), 0);
		ParseAUIntoFramePBUSubsamples(Infos, TConstArrayView64<uint8>());
		TestEqual(TEXT("Empty access unit: no frames"), Infos.Num(), 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
