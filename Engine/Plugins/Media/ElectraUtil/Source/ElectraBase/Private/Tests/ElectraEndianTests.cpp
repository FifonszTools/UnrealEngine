// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Core/MediaMacros.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraEndianTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Checks that the in-memory bytes of a value equal the expected byte sequence (index 0 = lowest address). */
	template <typename T, int32 N>
	void TestMemoryBytes(FAutomationTestBase& Test, const TCHAR* What, T Value, const uint8 (&Expected)[N])
	{
		static_assert(sizeof(T) == N, "Expected byte count must match the value size");
		uint8 Bytes[N];
		FMemory::Memcpy(Bytes, &Value, N);
		for (int32 Index = 0; Index < N; ++Index)
		{
			Test.TestEqual(FString::Printf(TEXT("%s: byte %d in memory"), What, Index), Bytes[Index], Expected[Index]);
		}
	}

	/** Reads a value of type T from a byte sequence the way a parser reads it out of a stream buffer. */
	template <typename T, int32 N>
	T LoadFromBytes(const uint8 (&Bytes)[N])
	{
		static_assert(sizeof(T) == N, "Byte count must match the value size");
		T Value;
		FMemory::Memcpy(&Value, Bytes, N);
		return Value;
	}
}

/*
	Converting a native value to big endian must leave the most significant byte at the lowest address,
	whatever the host byte order is. Signed values must keep their sign bit in the first byte.
	Writers of MPEG-TS and MP4 data rely on this to emit length prefixes and header words.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraEndianToBigEndianTest, "Media.ElectraCodecs.Contract.Endian.ToBigEndianPutsMostSignificantByteFirst", ElectraEndianTests::TestFlags)
bool FElectraEndianToBigEndianTest::RunTest(const FString& Parameters)
{
	using namespace ElectraEndianTests;

	const uint8 ExpectedU16[] = { 0x12, 0x34 };
	TestMemoryBytes(*this, TEXT("uint16"), MEDIA_TO_BIG_ENDIAN((uint16)0x1234), ExpectedU16);

	// 0xFE01 as a signed 16 bit value.
	const uint8 ExpectedS16[] = { 0xFE, 0x01 };
	TestMemoryBytes(*this, TEXT("int16"), MEDIA_TO_BIG_ENDIAN((int16)-511), ExpectedS16);

	const uint8 ExpectedU32[] = { 0x12, 0x34, 0x56, 0x78 };
	TestMemoryBytes(*this, TEXT("uint32"), MEDIA_TO_BIG_ENDIAN((uint32)0x12345678U), ExpectedU32);

	// 0x80FF0102 as a signed 32 bit value.
	const uint8 ExpectedS32[] = { 0x80, 0xFF, 0x01, 0x02 };
	TestMemoryBytes(*this, TEXT("int32"), MEDIA_TO_BIG_ENDIAN((int32)-2130771710), ExpectedS32);

	const uint8 ExpectedU64[] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
	TestMemoryBytes(*this, TEXT("uint64"), MEDIA_TO_BIG_ENDIAN((uint64)0x0123456789ABCDEFULL), ExpectedU64);

	// 0x8123456789ABCDEF as a signed 64 bit value.
	const uint8 ExpectedS64[] = { 0x81, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
	TestMemoryBytes(*this, TEXT("int64"), MEDIA_TO_BIG_ENDIAN((int64)-9141386507638288913LL), ExpectedS64);

	return true;
}

/*
	Converting big endian data to native must read the byte at the lowest address as the most significant byte,
	for every width, and must give negative values for signed types whose first byte has the top bit set.
	MP4 box headers (32 bit size and type, 64 bit large size) are read this way.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraEndianFromBigEndianTest, "Media.ElectraCodecs.Contract.Endian.FromBigEndianReadsMostSignificantByteFirst", ElectraEndianTests::TestFlags)
bool FElectraEndianFromBigEndianTest::RunTest(const FString& Parameters)
{
	using namespace ElectraEndianTests;

	const uint8 BytesU16[] = { 0xA1, 0xB2 };
	TestEqual(TEXT("uint16"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<uint16>(BytesU16)), (uint16)0xA1B2);

	const uint8 BytesS16[] = { 0x80, 0x01 };
	TestEqual(TEXT("int16 with the sign bit set"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<int16>(BytesS16)), (int16)-32767);

	// An MP4 box size of 0x00000018 followed by the type 'ftyp'.
	const uint8 BytesBoxSize[] = { 0x00, 0x00, 0x00, 0x18 };
	TestEqual(TEXT("uint32 box size"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<uint32>(BytesBoxSize)), (uint32)24);
	const uint8 BytesBoxType[] = { 'f', 't', 'y', 'p' };
	TestEqual(TEXT("uint32 box type"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<uint32>(BytesBoxType)), (uint32)0x66747970U);

	const uint8 BytesS32[] = { 0xF0, 0xE1, 0xD2, 0xC3 };
	TestEqual(TEXT("int32 with the sign bit set"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<int32>(BytesS32)), (int32)-253635901);

	// A 64 bit large size: the upper 32 bits must come from the first four bytes.
	const uint8 BytesU64[] = { 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x10 };
	TestEqual(TEXT("uint64 large size"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<uint64>(BytesU64)), (uint64)0x0000000100000010ULL);

	const uint8 BytesS64[] = { 0xF1, 0xE2, 0xD3, 0xC4, 0xB5, 0xA6, 0x97, 0x88 };
	TestEqual(TEXT("int64 with the sign bit set"), MEDIA_FROM_BIG_ENDIAN(LoadFromBytes<int64>(BytesS64)), (int64)-1017017724017666168LL);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
