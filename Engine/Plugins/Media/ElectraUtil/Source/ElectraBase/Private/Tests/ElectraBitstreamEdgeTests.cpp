// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Utilities/ElectraBitstream.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraBitstreamEdgeTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	GetAlignedBytes() copies only from a byte aligned position and only when enough bytes remain.
	A refused copy must not move the read position. A default constructed reader has no data.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamAlignedByteCopyTest, "Media.ElectraCodecs.Contract.Bitstream.AlignedByteCopy", ElectraBitstreamEdgeTests::TestFlags)
bool FElectraBitstreamAlignedByteCopyTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0x11, 0x22, 0x33, 0x44, 0x55 };
	Electra::FBitstreamReader Reader(Data, sizeof(Data));
	uint8 Out[4] = { 0 };

	TestTrue(TEXT("Aligned copy of 2 bytes"), Reader.GetAlignedBytes(Out, 2));
	TestEqual(TEXT("First copied byte"), Out[0], (uint8)0x11);
	TestEqual(TEXT("Second copied byte"), Out[1], (uint8)0x22);
	TestEqual(TEXT("Copy advances the byte position"), Reader.GetBytePosition(), 2u);

	TestEqual(TEXT("4 bits"), Reader.GetBits(4), 0x3u);
	TestFalse(TEXT("Unaligned copy is refused"), Reader.GetAlignedBytes(Out, 1));
	TestEqual(TEXT("Refused unaligned copy keeps the byte position"), Reader.GetBytePosition(), 2u);
	TestEqual(TEXT("Refused unaligned copy keeps the bit position"), Reader.GetBitPosition(), 4u);

	Reader.AlignToByte();
	TestEqual(TEXT("Align moves to byte 3"), Reader.GetBytePosition(), 3u);
	TestFalse(TEXT("Copy larger than the rest is refused"), Reader.GetAlignedBytes(Out, 3));
	TestEqual(TEXT("Refused long copy keeps the byte position"), Reader.GetBytePosition(), 3u);
	TestTrue(TEXT("Copy of the last 2 bytes"), Reader.GetAlignedBytes(Out, 2));
	TestEqual(TEXT("Last copied byte"), Out[1], (uint8)0x55);
	TestEqual(TEXT("Nothing remains"), Reader.GetRemainingByteLength(), (uint64)0);
	TestTrue(TEXT("Remaining data points at the end"), Reader.GetRemainingData() == (const void*)(Data + sizeof(Data)));

	Reader.AlignToByte();
	TestEqual(TEXT("Align on an aligned position does not move"), Reader.GetBytePosition(), 5u);
	TestFalse(TEXT("Copying all data is not a run over"), Reader.RanOver());

	Electra::FBitstreamReader Empty;
	TestTrue(TEXT("Default reader has no remaining data"), Empty.GetRemainingData() == nullptr);
	TestEqual(TEXT("Default reader has no bits"), Empty.GetRemainingBits(), (uint64)0);
	TestEqual(TEXT("Peek on a default reader returns 0"), Empty.PeekBits(1), 0u);
	TestEqual(TEXT("Read on a default reader returns 0"), Empty.GetBits(1), 0u);
	TestTrue(TEXT("Read on a default reader flags run over"), Empty.RanOver());
	return true;
}

/*
	Peeks near the end of the data must only use the bytes that remain (3, 2 or 1 byte, with and without a bit offset).
	Requests for zero bits return 0 and do not move the position.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamShortTailPeeksTest, "Media.ElectraCodecs.Contract.Bitstream.ShortTailPeeks", ElectraBitstreamEdgeTests::TestFlags)
bool FElectraBitstreamShortTailPeeksTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0xF1, 0xE2, 0xD3, 0xC4, 0xB5 };
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 2, 0);
		TestEqual(TEXT("24 bits from the last 3 bytes"), Reader.PeekBits(24), 0xD3C4B5u);
		TestEqual(TEXT("8 bits from the last 3 bytes"), Reader.PeekBits(8), 0xD3u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 3, 0);
		TestEqual(TEXT("16 bits from the last 2 bytes"), Reader.PeekBits(16), 0xC4B5u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 4, 0);
		TestEqual(TEXT("8 bits from the last byte"), Reader.PeekBits(8), 0xB5u);
		TestEqual(TEXT("Read of the last byte"), Reader.GetBits(8), 0xB5u);
		TestFalse(TEXT("Reading the last byte is not a run over"), Reader.RanOver());
	}
	{
		// Four bytes left at bit offset 3: there is no fifth byte to take the low bits from.
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 1, 3);
		TestEqual(TEXT("29 bits from 4 bytes at bit offset 3"), Reader.PeekBits(29), 0x02D3C4B5u);
		TestEqual(TEXT("Read of the same 29 bits"), Reader.GetBits(29), 0x02D3C4B5u);
		TestEqual(TEXT("No bits left"), Reader.GetRemainingBits(), (uint64)0);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 2, 5);
		TestEqual(TEXT("19 bits from 3 bytes at bit offset 5"), Reader.PeekBits(19), 0x03C4B5u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 3, 6);
		TestEqual(TEXT("10 bits from 2 bytes at bit offset 6"), Reader.PeekBits(10), 0x0B5u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 4, 1);
		TestEqual(TEXT("7 bits from 1 byte at bit offset 1"), Reader.PeekBits(7), 0x35u);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data), 0, 2);
		TestEqual(TEXT("Peek of 0 bits returns 0"), Reader.PeekBits(0), 0u);
		TestEqual(TEXT("Read of 0 bits returns 0"), Reader.GetBits(0), 0u);
		TestEqual(TEXT("64 bit read of 0 bits returns 0"), Reader.GetBits64(0), (uint64)0);
		TestEqual(TEXT("Zero bit reads do not move the bit position"), Reader.GetBitPosition(), 2u);
		TestEqual(TEXT("Zero bit reads do not move the byte position"), Reader.GetBytePosition(), 0u);
		TestFalse(TEXT("Zero bit reads are not a run over"), Reader.RanOver());
	}
	{
		// A 64 bit read of 32 bits or less behaves like a plain read.
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		TestEqual(TEXT("64 bit read of 16 bits"), Reader.GetBits64(16), (uint64)0xF1E2);
		TestEqual(TEXT("64 bit read of 16 bits advances 2 bytes"), Reader.GetBytePosition(), 2u);
	}
	return true;
}

/*
	Skipping to the exact end while not byte aligned is a run over (the partial byte cannot be skipped whole).
	A 64 bit read whose upper part already runs over returns 0, and later 64 bit reads return 0 as well.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraBitstreamSkipToUnalignedEndTest, "Media.ElectraCodecs.Contract.Bitstream.SkipToUnalignedEnd", ElectraBitstreamEdgeTests::TestFlags)
bool FElectraBitstreamSkipToUnalignedEndTest::RunTest(const FString& Parameters)
{
	const uint8 Data[] = { 0xAA, 0xBB };
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		TestEqual(TEXT("3 bits"), Reader.GetBits(3), 0x5u);
		Reader.SkipBytes(2);
		TestTrue(TEXT("Unaligned skip to the end flags run over"), Reader.RanOver());
		TestEqual(TEXT("Byte position is at the end"), Reader.GetBytePosition(), 2u);
		TestEqual(TEXT("Bit position is reset"), Reader.GetBitPosition(), 0u);
		TestEqual(TEXT("No bits remain"), Reader.GetRemainingBits(), (uint64)0);
	}
	{
		Electra::FBitstreamReader Reader(Data, sizeof(Data));
		Reader.SkipBytes(2);
		TestFalse(TEXT("Aligned skip to the end is not a run over"), Reader.RanOver());
	}
	{
		const uint8 OneByte[] = { 0x7F };
		Electra::FBitstreamReader Reader(OneByte, sizeof(OneByte));
		TestEqual(TEXT("48 bit read from 8 bits returns 0"), Reader.GetBits64(48), (uint64)0);
		TestTrue(TEXT("48 bit read from 8 bits flags run over"), Reader.RanOver());
		TestEqual(TEXT("64 bit read after run over returns 0"), Reader.GetBits64(40), (uint64)0);
		TestEqual(TEXT("Peek after run over returns 0"), Reader.PeekBits(4), 0u);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
