// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utilities/ElectraBitstream.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraBitstreamTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	Bit reads that are not byte aligned must combine bits from up to five bytes and must not advance on a peek.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamUnalignedReadsTest, "Media.ElectraCodecs.Contract.Bitstream.UnalignedReads", ElectraBitstreamTests::TestFlags)
bool FElectraBitstreamUnalignedReadsTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0xA5, 0x3C, 0x0F, 0xF0, 0x81, 0x7E };
	Electra::FBitstreamReader Reader(Data, sizeof(Data));

	TestEqual(TEXT("Remaining bits at start"), Reader.GetRemainingBits(), (uint64)48);
	TestEqual(TEXT("First 3 bits"), Reader.GetBits(3), 5u);
	TestFalse(TEXT("Not byte aligned after 3 bits"), Reader.IsByteAligned());
	TestEqual(TEXT("Remaining bits after 3"), Reader.GetRemainingBits(), (uint64)45);
	// Bits 3..34 span five bytes: 0 0101 | 0x3C | 0x0F | 0xF0 | 100
	TestEqual(TEXT("Peek of 32 bits across five bytes"), Reader.PeekBits(32), 0x29E07F84u);
	TestEqual(TEXT("Peek does not advance"), Reader.GetBitPosition(), 3u);
	TestEqual(TEXT("Read of 32 bits across five bytes"), Reader.GetBits(32), 0x29E07F84u);
	TestEqual(TEXT("Byte position after 35 bits"), Reader.GetBytePosition(), 4u);
	TestEqual(TEXT("Bit position after 35 bits"), Reader.GetBitPosition(), 3u);
	// Remaining 13 bits: 0 0001 | 0111 1110
	TestEqual(TEXT("Last 13 bits"), Reader.GetBits(13), 0x017Eu);
	TestEqual(TEXT("No bits left"), Reader.GetRemainingBits(), (uint64)0);
	TestFalse(TEXT("Exact consumption is not a run over"), Reader.RanOver());

	// 64 bit reads are composed of an upper and a lower part.
	const uint8 Data64[] = { 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x11 };
	Electra::FBitstreamReader Reader64(Data64, sizeof(Data64));
	TestEqual(TEXT("40 bit read"), Reader64.GetBits64(40), (uint64)0x123456789AULL);
	TestEqual(TEXT("24 bit read after 40 bits"), Reader64.GetBits(24), 0xBCDEF0u);
	Electra::FBitstreamReader Reader64b(Data64, sizeof(Data64), 0, 4);
	TestEqual(TEXT("64 bit read at bit offset 4"), Reader64b.GetBits64(64), (uint64)0x23456789ABCDEF01ULL);
	TestEqual(TEXT("4 bits left"), Reader64b.GetRemainingBits(), (uint64)4);

	// Start position given to the constructor.
	Electra::FBitstreamReader ReaderOffset(Data, sizeof(Data), 2, 4);
	TestEqual(TEXT("Read from byte 2 bit 4"), ReaderOffset.GetBits(8), 0xFFu);
	ReaderOffset.AlignToByte();
	TestEqual(TEXT("Align moves to the next byte"), ReaderOffset.GetBytePosition(), 4u);
	TestEqual(TEXT("Remaining bytes after align"), ReaderOffset.GetRemainingByteLength(), (uint64)2);
	return true;
}

/*
	Reading or skipping past the end returns zero, flags the run over and keeps returning zero afterwards.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamReadPastEndTest, "Media.ElectraCodecs.Contract.Bitstream.ReadPastEndLatches", ElectraBitstreamTests::TestFlags)
bool FElectraBitstreamReadPastEndTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0xAB, 0xCD };
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		TestEqual(TEXT("12 bits"), Reader.GetBits(12), 0xABCu);
		TestEqual(TEXT("Peek past the end returns 0"), Reader.PeekBits(8), 0u);
		TestFalse(TEXT("Peek past the end does not flag"), Reader.RanOver());
		TestEqual(TEXT("Read past the end returns 0"), Reader.GetBits(8), 0u);
		TestTrue(TEXT("Read past the end flags run over"), Reader.RanOver());
		TestEqual(TEXT("No bits remain after run over"), Reader.GetRemainingBits(), (uint64)0);
		TestEqual(TEXT("Later small reads return 0"), Reader.GetBits(1), 0u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		Reader.SkipBytes(3);
		TestTrue(TEXT("Skipping bytes past the end flags run over"), Reader.RanOver());
		TestEqual(TEXT("Byte position is clamped"), Reader.GetBytePosition(), 2u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		Reader.SkipBits(12);
		TestEqual(TEXT("Last 4 bits after skip"), Reader.GetBits(4), 0xDu);
		TestFalse(TEXT("Reading exactly to the end is fine"), Reader.RanOver());
	}
	{
		const uint8 Data4[] = { 1, 2, 3, 4 };
		Electra::FBitstreamReader Reader(Data4, sizeof(Data4));
		TestEqual(TEXT("40 bit read from 32 bits returns 0"), Reader.GetBits64(40), (uint64)0);
		TestTrue(TEXT("40 bit read from 32 bits flags run over"), Reader.RanOver());
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 5, 0);
		TestEqual(TEXT("Start position past the end is clamped"), Reader.GetRemainingByteLength(), (uint64)0);
		TestEqual(TEXT("Read from clamped start returns 0"), Reader.GetBits(1), 0u);
		TestTrue(TEXT("Read from clamped start flags run over"), Reader.RanOver());
	}
	return true;
}

/*
	The writer emits bits MSB first, grows its buffer and fills alignment bits with the requested value.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamWriterRoundTripTest, "Media.ElectraCodecs.Contract.Bitstream.WriterRoundTrip", ElectraBitstreamTests::TestFlags)
bool FElectraBitstreamWriterRoundTripTest::RunTest(const FString& Parameters)
{
	Electra::FBitstreamWriter Writer;
	Writer.PutBits(1, 1);
	Writer.PutBits(0x5, 3);
	Writer.PutBits64(0x123456789AULL, 40);
	TestEqual(TEXT("Bit count"), Writer.GetNumBits(), 44u);
	TestFalse(TEXT("Not aligned"), Writer.IsByteAligned());
	Writer.AlignToBytes(1);
	TestEqual(TEXT("Bytes used after align"), Writer.GetNumBytesUsed(), 6u);
	TArray<uint8> Out;
	Writer.GetArray(Out);
	const uint8 Expected[] = { 0xD1, 0x23, 0x45, 0x67, 0x89, 0xAF };
	TestEqual(TEXT("Output size"), Out.Num(), (int32)sizeof(Expected));
	if (Out.Num() == (int32)sizeof(Expected))
	{
		TestTrue(TEXT("Output bytes"), FMemory::Memcmp(Out.GetData(), Expected, sizeof(Expected)) == 0);
	}
	TestEqual(TEXT("Writer is reset after GetArray"), Writer.GetNumBits(), 0u);

	// Write more than the initial 256 byte buffer and read it back.
	for(uint32 i=0; i<300; ++i)
	{
		Writer.PutBits(i & 0xff, 8);
	}
	Writer.PutBits(3, 2);
	Writer.AlignToBytes(0);
	Writer.GetArray(Out);
	TestEqual(TEXT("Grown buffer size"), Out.Num(), 301);
	Electra::FBitstreamReader Reader(Out.GetData(), Out.Num());
	bool bAllMatch = true;
	for(uint32 i=0; i<300; ++i)
	{
		bAllMatch &= Reader.GetBits(8) == (i & 0xff);
	}
	TestTrue(TEXT("All 300 bytes read back"), bAllMatch);
	TestEqual(TEXT("Final byte with zero fill"), Reader.GetBits(8), 0xC0u);
	return true;
}

/*
	The byte reader reads big endian 16 bit values and does not consume anything on a short read.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraByteReaderBoundsTest, "Media.ElectraCodecs.Contract.Bitstream.ByteReaderBounds", ElectraBitstreamTests::TestFlags)
bool FElectraByteReaderBoundsTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0x01, 0x02, 0x03, 0x04, 0x05 };
	Electra::FElectraByteReader Reader(Data, sizeof(Data));
	uint16 V16 = 0;
	uint8 V8 = 0;
	uint8 Buf[4] = { 0 };
	TestTrue(TEXT("16 bit read"), Reader.ReadByte(V16));
	TestEqual(TEXT("16 bit value is big endian"), V16, (uint16)0x0102);
	TestFalse(TEXT("Block read larger than the rest fails"), Reader.ReadBytes(Buf, 4));
	TestEqual(TEXT("Failed block read consumes nothing"), Reader.BytesRemaining(), (int64)3);
	TestTrue(TEXT("Block read of 2"), Reader.ReadBytes(Buf, 2));
	TestEqual(TEXT("Block read data"), Buf[1], (uint8)0x04);
	TestFalse(TEXT("16 bit read with one byte left fails"), Reader.ReadByte(V16));
	TestEqual(TEXT("Failed 16 bit read consumes nothing"), Reader.BytesRemaining(), (int64)1);
	TestTrue(TEXT("Last byte"), Reader.ReadByte(V8));
	TestEqual(TEXT("Last byte value"), V8, (uint8)0x05);
	TestFalse(TEXT("Read at the end fails"), Reader.ReadByte(V8));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
