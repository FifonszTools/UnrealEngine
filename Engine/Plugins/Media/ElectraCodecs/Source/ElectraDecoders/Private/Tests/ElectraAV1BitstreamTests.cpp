// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utils/AOMedia/ElectraUtilsAV1Video.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	AV1 bitstream helper tests: the uvlc() and leb128() readers of FBitstreamReaderAV1 (AV1 specification 4.10.3 and 4.10.5)
	and the HDR metadata OBU payload parsers (AV1 specification 5.8.3 and 5.8.4, semantics 6.7.3 and 6.7.4).
	All fixtures are small byte strings written by hand from the specification. Nothing is decoded.
*/
namespace ElectraAV1BitstreamTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1BitstreamUvlcTest, "Media.ElectraCodecs.Contract.AV1Bitstream.UvlcValues", ElectraAV1BitstreamTests::TestFlags)
bool FElectraAV1BitstreamUvlcTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	{
		// Bits 1 | 010 | 011 | 00100 are the codes for 0, 1, 2 and 3 (leading zeros, a one, then that many value bits).
		const uint8 Data[] = { 0xa6, 0x40 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		TestEqual(TEXT("Code '1' is 0"), Reader.uvlc(), 0U);
		TestEqual(TEXT("Code '010' is 1"), Reader.uvlc(), 1U);
		TestEqual(TEXT("Code '011' is 2"), Reader.uvlc(), 2U);
		TestEqual(TEXT("Code '00100' is 3"), Reader.uvlc(), 3U);
		TestEqual(TEXT("All twelve code bits are consumed"), Reader.GetRemainingBits(), (uint64)4);
	}
	{
		// 31 leading zeros, the one, then 31 value bits that are all one: the largest value below the escape, 2^32 - 2.
		const uint8 Data[] = { 0x00, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xfe };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		TestEqual(TEXT("31 leading zeros give 2^32 - 2"), Reader.uvlc(), 0xfffffffeU);
	}
	{
		// Specification 4.10.3: 32 or more leading zeros return (1 << 32) - 1.
		const uint8 Data[] = { 0x00, 0x00, 0x00, 0x00, 0x80 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		TestEqual(TEXT("32 leading zeros return the escape value"), Reader.uvlc(), 0xffffffffU);
	}
	{
		// A code that runs past the end of the data never finds its terminating one and ends as the escape value.
		const uint8 Data[] = { 0x00 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		TestEqual(TEXT("Truncated code returns the escape value"), Reader.uvlc(), 0xffffffffU);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1BitstreamLeb128Test, "Media.ElectraCodecs.Contract.AV1Bitstream.Leb128Values", ElectraAV1BitstreamTests::TestFlags)
bool FElectraAV1BitstreamLeb128Test::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	{
		const uint8 Data[] = { 0x05 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("One byte value"), Reader.leb128(NumBytes), 5U);
		TestEqual(TEXT("One byte read"), NumBytes, 1U);
	}
	{
		// 300 = 0x2c | (0x02 << 7), little endian groups of 7 bits.
		const uint8 Data[] = { 0xac, 0x02, 0x7f };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Two byte value"), Reader.leb128(NumBytes), 300U);
		TestEqual(TEXT("Two bytes read"), NumBytes, 2U);
		TestEqual(TEXT("The reader stops after the last byte of the value"), Reader.GetByte(), (uint8)0x7f);
	}
	{
		// Specification 4.10.5 allows padding bytes: 0x81 0x80 0x80 0x00 is the value 1 in four bytes.
		const uint8 Data[] = { 0x81, 0x80, 0x80, 0x00 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Padded value"), Reader.leb128(NumBytes), 1U);
		TestEqual(TEXT("All four padded bytes read"), NumBytes, 4U);
	}
	{
		// The largest allowed value, (1 << 32) - 1, in five bytes.
		const uint8 Data[] = { 0xff, 0xff, 0xff, 0xff, 0x0f };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Largest 32 bit value"), Reader.leb128(NumBytes), 0xffffffffU);
		TestEqual(TEXT("Five bytes read"), NumBytes, 5U);
	}
	{
		// 1 << 32 is above the conformance limit of specification 4.10.5 and is reported as 0.
		const uint8 Data[] = { 0x80, 0x80, 0x80, 0x80, 0x10 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Value above 32 bits is rejected as 0"), Reader.leb128(NumBytes), 0U);
		TestEqual(TEXT("Five bytes read for the rejected value"), NumBytes, 5U);
	}
	{
		// Specification 4.10.5 reads at most 8 bytes. A continuation bit on the eighth byte is rejected as 0.
		const uint8 Data[] = { 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Continuation on the eighth byte is rejected as 0"), Reader.leb128(NumBytes), 0U);
		TestEqual(TEXT("No more than eight bytes read"), NumBytes, 8U);
		TestEqual(TEXT("The ninth byte is left unread"), Reader.GetByte(), (uint8)0x01);
	}
	{
		// GetByte past the end of the data returns 0, so a value cut off after its first byte ends there.
		const uint8 Data[] = { 0x83 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		uint32 NumBytes = 0;
		TestEqual(TEXT("Truncated value keeps the bits that were present"), Reader.leb128(NumBytes), 3U);
		TestEqual(TEXT("Read count includes the missing byte"), NumBytes, 2U);
		TestEqual(TEXT("GetByte at the end returns 0"), Reader.GetByte(), (uint8)0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1BitstreamHdrCllTest, "Media.ElectraCodecs.Contract.AV1Bitstream.MetadataHdrCll", ElectraAV1BitstreamTests::TestFlags)
bool FElectraAV1BitstreamHdrCllTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	{
		// Specification 5.8.3: max_cll f(16), max_fall f(16). 1000 and 400 candelas per square meter.
		const uint8 Data[] = { 0x03, 0xe8, 0x01, 0x90 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		FMetadata_hdr_cll Cll;
		TestTrue(TEXT("Four byte payload parses"), Cll.ParseFrom(Reader));
		TestEqual(TEXT("max_cll"), (int32)Cll.max_cll, 1000);
		TestEqual(TEXT("max_fall"), (int32)Cll.max_fall, 400);
		TestEqual(TEXT("Payload fully consumed"), Reader.GetRemainingBits(), (uint64)0);
	}
	{
		const uint8 Data[] = { 0x03, 0xe8, 0x01 };
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		FMetadata_hdr_cll Cll;
		TestFalse(TEXT("Three byte payload is rejected"), Cll.ParseFrom(Reader));
		TestEqual(TEXT("Rejected payload leaves max_cll at 0"), (int32)Cll.max_cll, 0);
		TestEqual(TEXT("Rejected payload leaves max_fall at 0"), (int32)Cll.max_fall, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraAV1BitstreamHdrMdcvTest, "Media.ElectraCodecs.Contract.AV1Bitstream.MetadataHdrMdcv", ElectraAV1BitstreamTests::TestFlags)
bool FElectraAV1BitstreamHdrMdcvTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::AV1Video;
	// Specification 5.8.4: three primaries (x, y) f(16) each, white point x, y f(16), luminance_max f(32), luminance_min f(32).
	// BT.2020 primaries and D65 white in 0.16 fixed point, 1000 cd/m2 as 24.8 fixed point and 0.005 cd/m2 as 18.14 fixed point.
	const uint8 Data[] = {
		0xb5, 0x40, 0x4a, 0xc0,		// red   x 0.708, y 0.292
		0x2b, 0x85, 0xcc, 0x08,		// green x 0.170, y 0.797
		0x21, 0x89, 0x0b, 0xc6,		// blue  x 0.131, y 0.046
		0x50, 0x0d, 0x54, 0x39,		// white x 0.3127, y 0.3290
		0x00, 0x03, 0xe8, 0x00,		// luminance_max
		0x00, 0x00, 0x00, 0x52		// luminance_min
	};
	{
		FBitstreamReaderAV1 Reader(Data, sizeof(Data));
		FMetadata_hdr_mdvc Mdcv;
		TestTrue(TEXT("24 byte payload parses"), Mdcv.ParseFrom(Reader));
		TestEqual(TEXT("Red x"), (int32)Mdcv.primary_chromaticity_x[0], 0xb540);
		TestEqual(TEXT("Red y"), (int32)Mdcv.primary_chromaticity_y[0], 0x4ac0);
		TestEqual(TEXT("Green x"), (int32)Mdcv.primary_chromaticity_x[1], 0x2b85);
		TestEqual(TEXT("Green y"), (int32)Mdcv.primary_chromaticity_y[1], 0xcc08);
		TestEqual(TEXT("Blue x"), (int32)Mdcv.primary_chromaticity_x[2], 0x2189);
		TestEqual(TEXT("Blue y"), (int32)Mdcv.primary_chromaticity_y[2], 0x0bc6);
		TestEqual(TEXT("White x"), (int32)Mdcv.white_point_chromaticity_x, 0x500d);
		TestEqual(TEXT("White y"), (int32)Mdcv.white_point_chromaticity_y, 0x5439);
		TestEqual(TEXT("luminance_max is 1000 in 24.8 fixed point"), Mdcv.luminance_max, 1000U << 8);
		TestEqual(TEXT("luminance_min"), Mdcv.luminance_min, 0x52U);
		TestEqual(TEXT("Payload fully consumed"), Reader.GetRemainingBits(), (uint64)0);
	}
	{
		FBitstreamReaderAV1 Reader(Data, sizeof(Data) - 1);
		FMetadata_hdr_mdvc Mdcv;
		TestFalse(TEXT("23 byte payload is rejected"), Mdcv.ParseFrom(Reader));
		TestEqual(TEXT("Rejected payload leaves luminance_max at 0"), Mdcv.luminance_max, 0U);
		TestEqual(TEXT("Rejected payload leaves white x at 0"), (int32)Mdcv.white_point_chromaticity_x, 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
