// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	SEI message extraction and HDR / colour metadata box parsing tests (ElectraUtilsMPEGVideo) for truncated input.
	All fixtures are hand-made byte strings written from ITU-T H.264 / H.265 (SEI syntax),
	ISO/IEC 14496-12 ('colr' box) and the ISOBMFF HDR bindings ('mdcv', 'clli' boxes).
	No decoder is created and no media is decoded.
*/
namespace ElectraMPEGVideoColorMetadataTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// Mastering display colour volume payload in bitstream order (green, blue, red, white point, max, min luminance):
	// G = (8500, 39850), B = (6550, 2300), R = (35400, 14600), WP = (15635, 16450), max = 10000000, min = 50.
	const uint8 MDCVPayload[24] = { 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96, 0x08, 0xfc, 0x8a, 0x48, 0x39, 0x08, 0x3d, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32 };
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGVideoSEITruncatedTest, "Media.ElectraCodecs.Contract.MPEGVideoSEI.TruncatedMessagesRejected", ElectraMPEGVideoColorMetadataTests::TestFlags)
bool FElectraMPEGVideoSEITruncatedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;

	// payloadSize larger than the data that is left; the first message is complete and kept.
	{
		const uint8 Data[] = { 0x93, 0x01, 0x12, 0x89, 0x18, 0x21, 0x34, 0x9b, 0xaa, 0x19 };
		TArray<FSEIMessage> Messages;
		TestFalse(TEXT("payloadSize beyond the end of the data is rejected"), ExtractSEIMessages(Messages, Data, sizeof(Data), ESEIStreamType::H265, false));
		if (TestEqual(TEXT("Only the complete first message is extracted"), Messages.Num(), 1))
		{
			TestEqual(TEXT("The complete message has type 147"), Messages[0].PayloadType, (uint32)FSEIMessage::EPayloadType::PT_alternative_transfer_characteristics);
			// The alternative transfer characteristics message carries one byte: 18 = ARIB STD-B67 (HLG).
			FSEIalternative_transfer_characteristics ATC;
			TestTrue(TEXT("Alternative transfer characteristics SEI parses"), ParseFromSEIMessage(ATC, Messages[0]));
			TestEqual(TEXT("preferred_transfer_characteristics"), ATC.preferred_transfer_characteristics, (uint8)18);
		}
	}
	// No trailing bits: the loop ends when all bytes are consumed.
	{
		const uint8 Data[] = { 0x93, 0x01, 0x10 };
		TArray<FSEIMessage> Messages;
		TestTrue(TEXT("A message that ends exactly at the end of the data is accepted"), ExtractSEIMessages(Messages, Data, sizeof(Data), ESEIStreamType::H264, true));
		TestEqual(TEXT("One message without trailing bits"), Messages.Num(), 1);
	}
	// Typed parser for alternative transfer characteristics rejects other types and empty payloads.
	{
		FSEIalternative_transfer_characteristics ATC;
		FSEIMessage Empty;
		Empty.PayloadType = FSEIMessage::EPayloadType::PT_alternative_transfer_characteristics;
		TestFalse(TEXT("Empty alternative transfer characteristics payload is rejected"), ParseFromSEIMessage(ATC, Empty));
		FSEIMessage Other;
		Other.PayloadType = FSEIMessage::EPayloadType::PT_pic_timing;
		Other.Message.Add(18);
		TestFalse(TEXT("pic_timing payload is not parsed as alternative transfer characteristics"), ParseFromSEIMessage(ATC, Other));
		TestEqual(TEXT("A rejected message leaves the output unchanged"), ATC.preferred_transfer_characteristics, (uint8)0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMPEGVideoTruncatedBoxesTest, "Media.ElectraCodecs.Contract.MPEGVideoColorBoxes.TruncatedBoxesRejected", ElectraMPEGVideoColorMetadataTests::TestFlags)
bool FElectraMPEGVideoTruncatedBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	using namespace ElectraMPEGVideoColorMetadataTests;

	// 'mdcv' truncated inside the primaries, inside the white point and inside the luminance.
	const int32 TruncatedSizes[] = { 10, 14, 20 };
	for(int32 Size : TruncatedSizes)
	{
		FSEImastering_display_colour_volume Truncated;
		TestFalse(FString::Printf(TEXT("mdcv box truncated to %d bytes is rejected"), Size), ParseFromMDCVBox(Truncated, MakeConstArrayView(MDCVPayload, Size)));
	}

	FSEIcontent_light_level_info CLLI;
	TestFalse(TEXT("Empty clli box is rejected"), ParseFromCLLIBox(CLLI, TConstArrayView<uint8>()));

	// 'colr' of type 'nclx': colour_primaries 9, transfer 16, matrix 9, full_range_flag 0.
	const uint8 NCLX[] = { 'n', 'c', 'l', 'x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x00 };
	FCommonColorimetry Bad;
	TestFalse(TEXT("nclx with a truncated matrix_coeffs is rejected"), ParseFromCOLRBox(Bad, MakeConstArrayView(NCLX, 9)));
	TestFalse(TEXT("colr box shorter than its type is rejected"), ParseFromCOLRBox(Bad, MakeConstArrayView(NCLX, 2)));
	TestEqual(TEXT("Rejected colr boxes leave the output unchanged"), Bad.colour_primaries, (uint8)2);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
