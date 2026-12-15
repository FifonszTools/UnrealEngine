// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Serialization/CompactBinaryWriter.h"

#include "HAL/UnrealMemory.h"
#include "IO/IoHash.h"
#include "Memory/CompositeBuffer.h"
#include "Memory/SharedBuffer.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Misc/StringBuilder.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Serialization/CompactBinaryValidation.h"
#include "Serialization/VarInt.h"
#include "TestHarness.h"

namespace CbWriterTest
{

/** Save the writer to an array sized by GetSaveSize, which verifies the size matches what is saved. */
static TArray64<uint8> SaveToArray(const FCbWriter& Writer)
{
	TArray64<uint8> Data;
	Data.AddUninitialized(int64(Writer.GetSaveSize()));
	Writer.Save(MakeMemoryView(Data));
	return Data;
}

/** Create an owned buffer filled with a deterministic byte pattern. */
static FSharedBuffer MakePatternBuffer(const uint64 Size, const uint8 Seed)
{
	FUniqueBuffer Buffer = FUniqueBuffer::Alloc(Size);
	uint8* const Data = static_cast<uint8*>(Buffer.GetData());
	for (uint64 Index = 0; Index < Size; ++Index)
	{
		Data[Index] = uint8(Seed + Index);
	}
	return Buffer.MoveToShared();
}

/** Append the VarUInt encoding of the value to the array. */
static void AppendVarUInt(TArray64<uint8>& OutData, const uint64 Value)
{
	uint8 Bytes[9];
	OutData.Append(Bytes, WriteVarUInt(Value, Bytes));
}

/**
 * Returns whether Write saves Expected from writers with different inline buffers, which store the
 * same fields contiguously, across chunks, and at different distances from the end of a chunk.
 */
template <typename WriteType>
static bool SavesExpected(const TArray64<uint8>& Expected, WriteType&& Write)
{
	FCbWriter Writer;
	TCbWriter<64> Writer64;
	TCbWriter<512> Writer512;
	TCbWriter<4096> Writer4096;
	bool bEqual = true;
	for (FCbWriter* const EachWriter : {static_cast<FCbWriter*>(&Writer), static_cast<FCbWriter*>(&Writer64),
		static_cast<FCbWriter*>(&Writer512), static_cast<FCbWriter*>(&Writer4096)})
	{
		Write(*EachWriter);
		bEqual &= EachWriter->GetSaveSize() == uint64(Expected.Num()) && SaveToArray(*EachWriter) == Expected;
	}
	return bEqual;
}

} // namespace CbWriterTest

TEST_CASE("System::Core::Serialization::CbWriter::Object", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Empty Object
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsObject());
			CHECK_FALSE(Field.AsObjectView().CreateViewIterator().HasValue());
		}
	}

	// Test Named Empty Object
	{
		Writer.Reset();
		Writer.SetName(ANSITEXTVIEW("Object"));
		Writer.BeginObject();
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsObject());
			CHECK_FALSE(Field.AsObjectView().CreateViewIterator().HasValue());
		}
	}

	// Test Basic Object
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.SetName(ANSITEXTVIEW("Integer")).AddInteger(0);
		Writer.SetName(ANSITEXTVIEW("Float")).AddFloat(0.0f);
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsObject());
			FCbObjectView Object = Field.AsObjectView();
			CHECK(Object[ANSITEXTVIEW("Integer")].IsInteger());
			CHECK(Object[ANSITEXTVIEW("Float")].IsFloat());
		}
	}

	// Test Uniform Object
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.SetName(ANSITEXTVIEW("Field1")).AddInteger(0);
		Writer.SetName(ANSITEXTVIEW("Field2")).AddInteger(1);
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsObject());
			FCbObjectView Object = Field.AsObjectView();
			CHECK(Object[ANSITEXTVIEW("Field1")].IsInteger());
			CHECK(Object[ANSITEXTVIEW("Field2")].IsInteger());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Array", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Empty Array
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsArray());
			CHECK(Field.AsArrayView().Num() == uint64(0));
		}
	}

	// Test Named Empty Array
	{
		Writer.Reset();
		Writer.SetName(ANSITEXTVIEW("Array"));
		Writer.BeginArray();
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsArray());
			CHECK(Field.AsArrayView().Num() == uint64(0));
		}
	}

	// Test Basic Array
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.AddInteger(0);
		Writer.AddFloat(0.0f);
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsArray());
			FCbFieldViewIterator Iterator = Field.AsArrayView().CreateViewIterator();
			CHECK(Iterator.IsInteger());
			++Iterator;
			CHECK(Iterator.IsFloat());
			++Iterator;
			CHECK_FALSE(Iterator.HasValue());
		}
	}

	// Test Uniform Array
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.AddInteger(0);
		Writer.AddInteger(1);
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsArray());
			FCbFieldViewIterator Iterator = Field.AsArrayView().CreateViewIterator();
			CHECK(Iterator.IsInteger());
			++Iterator;
			CHECK(Iterator.IsInteger());
			++Iterator;
			CHECK_FALSE(Iterator.HasValue());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Null", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Null
	{
		Writer.Reset();
		Writer.AddNull();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK_FALSE(Field.HasName());
			CHECK(Field.IsNull());
		}
	}

	// Test Null with Name
	{
		Writer.Reset();
		Writer.SetName(ANSITEXTVIEW("Null"));
		Writer.AddNull();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.GetName() == UTF8TEXTVIEW("Null"));
			CHECK(Field.HasName());
			CHECK(Field.IsNull());
		}
	}

	// Test Null Array/Object Uniformity
	{
		Writer.Reset();

		Writer.BeginArray();
		Writer.AddNull();
		Writer.AddNull();
		Writer.AddNull();
		Writer.EndArray();

		Writer.BeginObject();
		Writer.SetName(ANSITEXTVIEW("N1")).AddNull();
		Writer.SetName(ANSITEXTVIEW("N2")).AddNull();
		Writer.SetName(ANSITEXTVIEW("N3")).AddNull();
		Writer.EndObject();

		FCbFieldIterator Fields = Writer.Save();
		CHECK(ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test Null with Save(Buffer)
	{
		Writer.Reset();
		constexpr int NullCount = 3;
		for (int Index = 0; Index < NullCount; ++Index)
		{
			Writer.AddNull();
		}
		uint8 Buffer[NullCount]{};
		FCbFieldViewIterator Fields = Writer.Save(MakeMemoryView(Buffer));
		CHECKED_IF((ValidateCompactBinaryRange(MakeMemoryView(Buffer), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (int Index = 0; Index < NullCount; ++Index)
			{
				CHECK(Fields.IsNull());
				++Fields;
			}
			CHECK_FALSE(Fields.HasValue());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Binary", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Empty Binary
	{
		Writer.Reset();
		Writer.AddBinary(nullptr, 0);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK_FALSE(Field.HasName());
			CHECK(Field.IsBinary());
			CHECK(Field.AsBinaryView().IsEmpty());
		}
	}

	// Test Basic Binary
	{
		Writer.Reset();
		const uint8 BinaryValue[] = { 1, 2, 3, 4, 5, 6 };
		Writer.SetName(ANSITEXTVIEW("Binary"));
		Writer.AddBinary(BinaryValue, sizeof(BinaryValue));
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.GetName() == UTF8TEXTVIEW("Binary"));
			CHECK(Field.HasName());
			CHECK(Field.IsBinary());
			CHECK(Field.AsBinaryView().EqualBytes(MakeMemoryView(BinaryValue)));
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::String", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Empty Strings
	{
		Writer.Reset();
		Writer.AddString(FAnsiStringView());
		Writer.AddString(FWideStringView());
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (FCbFieldView Field : Fields)
			{
				CHECK_FALSE(Field.HasName());
				CHECK(Field.IsString());
				CHECK(Field.AsString().IsEmpty());
			}
		}
	}

	// Test Basic Strings
	{
		Writer.Reset();
		Writer.SetName(ANSITEXTVIEW("String")).AddString(ANSITEXTVIEW("Value"));
		Writer.SetName(ANSITEXTVIEW("String")).AddString(TEXTVIEW("Value"));
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (FCbFieldView Field : Fields)
			{
				CHECK(Field.GetName() == UTF8TEXTVIEW("String"));
				CHECK(Field.HasName());
				CHECK(Field.IsString());
				CHECK(Field.AsString() == UTF8TEXTVIEW("Value"));
			}
		}
	}

	// Test Long Strings
	{
		Writer.Reset();
		constexpr int DotCount = 256;
		TUtf8StringBuilder<DotCount + 1> Dots;
		for (int Index = 0; Index < DotCount; ++Index)
		{
			Dots << '.';
		}
		Writer.AddString(Dots);
		Writer.AddString(FString::ChrN(DotCount, TEXT('.')));
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (FCbFieldView Field : Fields)
			{
				CHECK(Field.AsString() == Dots.ToView());
			}
		}
	}

	// Test Non-ASCII String
	{
		Writer.Reset();
		WIDECHAR Value[2] = { 0xd83d, 0xde00 };
		Writer.AddString(ANSITEXTVIEW("\xf0\x9f\x98\x80"));
		Writer.AddString(FWideStringView(Value, UE_ARRAY_COUNT(Value)));
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (FCbFieldView Field : Fields)
			{
				CHECK(Field.AsString() == ANSITEXTVIEW("\xf0\x9f\x98\x80"));
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Integer", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	auto TestInt32 = [&](int32 Value)
	{
		FCbWriter Writer;
		Writer.Reset();
		Writer.AddInteger(Value);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsInt32() == Value);
			CHECK_FALSE(Field.HasError());
		}
	};

	auto TestUInt32 = [&](uint32 Value)
	{
		FCbWriter Writer;
		Writer.Reset();
		Writer.AddInteger(Value);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsUInt32() == Value);
			CHECK_FALSE(Field.HasError());
		}
	};

	auto TestInt64 = [&](int64 Value)
	{
		FCbWriter Writer;
		Writer.Reset();
		Writer.AddInteger(Value);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsInt64() == Value);
			CHECK_FALSE(Field.HasError());
		}
	};

	auto TestUInt64 = [&](uint64 Value)
	{
		FCbWriter Writer;
		Writer.Reset();
		Writer.AddInteger(Value);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsUInt64() == Value);
			CHECK_FALSE(Field.HasError());
		}
	};

	TestUInt32(uint32(0x00));
	TestUInt32(uint32(0x7f));
	TestUInt32(uint32(0x80));
	TestUInt32(uint32(0xff));
	TestUInt32(uint32(0x0100));
	TestUInt32(uint32(0x7fff));
	TestUInt32(uint32(0x8000));
	TestUInt32(uint32(0xffff));
	TestUInt32(uint32(0x0001'0000));
	TestUInt32(uint32(0x7fff'ffff));
	TestUInt32(uint32(0x8000'0000));
	TestUInt32(uint32(0xffff'ffff));

	TestUInt64(uint64(0x0000'0001'0000'0000));
	TestUInt64(uint64(0x7fff'ffff'ffff'ffff));
	TestUInt64(uint64(0x8000'0000'0000'0000));
	TestUInt64(uint64(0xffff'ffff'ffff'ffff));

	TestInt32(int32(0x01));
	TestInt32(int32(0x80));
	TestInt32(int32(0x81));
	TestInt32(int32(0x8000));
	TestInt32(int32(0x8001));
	TestInt32(int32(0x7fff'ffff));
	TestInt32(int32(0x8000'0000));
	TestInt32(int32(0x8000'0001));

	TestInt64(int64(0x0000'0001'0000'0000));
	TestInt64(int64(0x8000'0000'0000'0000));
	TestInt64(int64(0x7fff'ffff'ffff'ffff));
	TestInt64(int64(0x8000'0000'0000'0001));
	TestInt64(int64(0xffff'ffff'ffff'ffff));
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Float", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Float32
	{
		Writer.Reset();
		constexpr float Values[] = { 0.0f, 1.0f, -1.0f, UE_PI };
		for (float Value : Values)
		{
			Writer.AddFloat(Value);
		}
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			const float* CheckValue = Values;
			for (FCbFieldView Field : Fields)
			{
				CHECK(Field.AsFloat() == *CheckValue++);
				CHECK_FALSE(Field.HasError());
			}
		}
	}

	// Test Float64
	{
		Writer.Reset();
		constexpr double Values[] = { 0.0f, 1.0f, -1.0f, UE_PI, 1.9999998807907104, 1.9999999403953552, 3.4028234663852886e38, 6.8056469327705771e38 };
		for (double Value : Values)
		{
			Writer.AddFloat(Value);
		}
		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			const double* CheckValue = Values;
			for (FCbFieldView Field : Fields)
			{
				CHECK(Field.AsDouble() == *CheckValue++);
				CHECK_FALSE(Field.HasError());
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Bool", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	// Test Bool Values
	{
		Writer.AddBool(true);
		Writer.AddBool(false);

		FCbFieldIterator Fields = Writer.Save();
		CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Fields.AsBool());
			CHECK_FALSE(Fields.HasError());
			++Fields;
			CHECK_FALSE(Fields.AsBool());
			CHECK_FALSE(Fields.HasError());
		}
	}

	// Test Bool Array/Object Uniformity
	{
		Writer.Reset();

		Writer.BeginArray();
		Writer.AddBool(false);
		Writer.AddBool(false);
		Writer.AddBool(false);
		Writer.EndArray();

		Writer.BeginObject();
		Writer.SetName(ANSITEXTVIEW("B1")).AddBool(false);
		Writer.SetName(ANSITEXTVIEW("B2")).AddBool(false);
		Writer.SetName(ANSITEXTVIEW("B3")).AddBool(false);
		Writer.EndObject();

		FCbFieldIterator Fields = Writer.Save();
		CHECK(ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::ObjectAttachment", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FIoHash::ByteArray ZeroBytes{};
	const FIoHash::ByteArray SequentialBytes{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};

	const FIoHash Values[] = { FIoHash(ZeroBytes), FIoHash(SequentialBytes) };
	for (const FIoHash& Value : Values)
	{
		Writer.AddObjectAttachment(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FIoHash* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsObjectAttachment() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::BinaryAttachment", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FIoHash::ByteArray ZeroBytes{};
	const FIoHash::ByteArray SequentialBytes{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};

	const FIoHash Values[] = { FIoHash(ZeroBytes), FIoHash(SequentialBytes) };
	for (const FIoHash& Value : Values)
	{
		Writer.AddBinaryAttachment(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FIoHash* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsBinaryAttachment() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Hash", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FIoHash::ByteArray ZeroBytes{};
	const FIoHash::ByteArray SequentialBytes{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};

	const FIoHash Values[] = { FIoHash(ZeroBytes), FIoHash(SequentialBytes) };
	for (const FIoHash& Value : Values)
	{
		Writer.AddHash(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FIoHash* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsHash() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Uuid", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FGuid Values[] = { FGuid(), FGuid::NewGuid() };
	for (const FGuid& Value : Values)
	{
		Writer.AddUuid(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FGuid* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsUuid() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::DateTime", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FDateTime Values[] = { FDateTime(0), FDateTime(2020, 5, 13, 15, 10) };
	for (FDateTime Value : Values)
	{
		Writer.AddDateTime(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FDateTime* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsDateTime() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::TimeSpan", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FTimespan Values[] = { FTimespan(0), FTimespan(1, 2, 4, 8) };
	for (FTimespan Value : Values)
	{
		Writer.AddTimeSpan(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FTimespan* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsTimeSpan() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::ObjectId", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	const FCbObjectId Values[] = { FCbObjectId(), FCbObjectId(MakeMemoryView<uint8>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})) };
	for (const FCbObjectId& Value : Values)
	{
		Writer.AddObjectId(Value);
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FCbObjectId* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsObjectId() == *CheckValue++);
			CHECK_FALSE(Field.HasError());
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::CustomById", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	struct FCustomValue
	{
		uint64 Type;
		TArray<uint8, TInlineAllocator<16>> Bytes;
	};
	const FCustomValue Values[] =
	{
		{ 1, {1, 2, 3} },
		{ MAX_uint64, {4, 5, 6} },
	};

	for (const FCustomValue& Value : Values)
	{
		Writer.AddCustom(Value.Type, MakeMemoryView(Value.Bytes));
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FCustomValue* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsCustom(CheckValue->Type).EqualBytes(MakeMemoryView(CheckValue->Bytes)));
			CHECK_FALSE(Field.HasError());
			++CheckValue;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::CustomByName", "[ApplicationContextMask][SmokeFilter]")
{
	TCbWriter<256> Writer;

	struct FCustomValue
	{
		FUtf8StringView Type;
		TArray<uint8, TInlineAllocator<16>> Bytes;
	};
	const FCustomValue Values[] =
	{
		{ UTF8TEXTVIEW("Type1"), {1, 2, 3} },
		{ UTF8TEXTVIEW("Type2"), {4, 5, 6} },
	};

	for (const FCustomValue& Value : Values)
	{
		Writer.AddCustom(Value.Type, MakeMemoryView(Value.Bytes));
	}

	FCbFieldIterator Fields = Writer.Save();
	CHECKED_IF((ValidateCompactBinaryRange(Fields.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
	{
		const FCustomValue* CheckValue = Values;
		for (FCbFieldView Field : Fields)
		{
			CHECK(Field.AsCustom(CheckValue->Type).EqualBytes(MakeMemoryView(CheckValue->Bytes)));
			CHECK_FALSE(Field.HasError());
			++CheckValue;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Complex", "[ApplicationContextMask][SmokeFilter]")
{
	FCbObject Object;
	FBufferArchive Archive;
	{
		FCbWriter Writer;
		Writer.BeginObject();

		const uint8 LocalField[] = { uint8(ECbFieldType::IntegerPositive | ECbFieldType::HasFieldName), 1, 'I', 42 };
		Writer.AddField(ANSITEXTVIEW("FieldViewCopy"), FCbFieldView(LocalField));
		Writer.AddField(ANSITEXTVIEW("FieldCopy"), FCbField(FSharedBuffer::Clone(MakeMemoryView(LocalField))));

		const uint8 LocalObject[] = { uint8(ECbFieldType::Object | ECbFieldType::HasFieldName), 1, 'O', 7,
			uint8(ECbFieldType::IntegerPositive | ECbFieldType::HasFieldName), 1, 'I', 42,
			uint8(ECbFieldType::Null | ECbFieldType::HasFieldName), 1, 'N' };
		Writer.AddObject(ANSITEXTVIEW("ObjectViewCopy"), FCbObjectView(LocalObject));
		Writer.AddObject(ANSITEXTVIEW("ObjectCopy"), FCbObject(FSharedBuffer::Clone(MakeMemoryView(LocalObject))));

		const uint8 LocalArray[] = { uint8(ECbFieldType::UniformArray | ECbFieldType::HasFieldName), 1, 'A', 4, 2,
			uint8(ECbFieldType::IntegerPositive), 42, 21 };
		Writer.AddArray(ANSITEXTVIEW("ArrayViewCopy"), FCbArrayView(LocalArray));
		Writer.AddArray(ANSITEXTVIEW("ArrayCopy"), FCbArray(FSharedBuffer::Clone(MakeMemoryView(LocalArray))));

		Writer.AddNull(ANSITEXTVIEW("Null"));

		Writer.BeginObject(ANSITEXTVIEW("Binary"));
		{
			Writer.AddBinary(ANSITEXTVIEW("Empty"), FMemoryView());
			Writer.AddBinary(ANSITEXTVIEW("Value"), MakeMemoryView("BinaryValue"));
			Writer.AddBinary(ANSITEXTVIEW("LargeViewValue"), MakeMemoryView(FString::ChrN(256, TEXT('.'))));
			Writer.AddBinary(ANSITEXTVIEW("LargeValue"), FSharedBuffer::Clone(MakeMemoryView(FString::ChrN(256, TEXT('!')))));
		}
		Writer.EndObject();

		Writer.BeginObject(ANSITEXTVIEW("Strings"));
		{
			Writer.AddString(ANSITEXTVIEW("AnsiString"), ANSITEXTVIEW("AnsiValue"));
			Writer.AddString(ANSITEXTVIEW("WideString"), FString::ChrN(256, TEXT('.')));
			Writer.AddString(ANSITEXTVIEW("EmptyAnsiString"), FAnsiStringView());
			Writer.AddString(ANSITEXTVIEW("EmptyWideString"), FWideStringView());
			Writer.AddString(UTF8TEXTVIEW("EmptyUtf8String"), FUtf8StringView());
			Writer.AddString("AnsiStringLiteral", "AnsiValue");
			Writer.AddString("WideStringLiteral", TEXT("AnsiValue"));
		}
		Writer.EndObject();

		Writer.BeginArray(ANSITEXTVIEW("Integers"));
		{
			Writer.AddInteger(int32(-1));
			Writer.AddInteger(int64(-1));
			Writer.AddInteger(uint32(1));
			Writer.AddInteger(uint64(1));
			Writer.AddInteger(MIN_int32);
			Writer.AddInteger(MAX_int32);
			Writer.AddInteger(MAX_uint32);
			Writer.AddInteger(MIN_int64);
			Writer.AddInteger(MAX_int64);
			Writer.AddInteger(MAX_uint64);
		}
		Writer.EndArray();

		Writer.BeginArray(ANSITEXTVIEW("UniformIntegers"));
		{
			Writer.AddInteger(0);
			Writer.AddInteger(MAX_int32);
			Writer.AddInteger(MAX_uint32);
			Writer.AddInteger(MAX_int64);
			Writer.AddInteger(MAX_uint64);
		}
		Writer.EndArray();

		Writer.AddFloat(ANSITEXTVIEW("Float32"), 1.0f);
		Writer.AddFloat(ANSITEXTVIEW("Float64as32"), 2.0);
		Writer.AddFloat(ANSITEXTVIEW("Float64"), 3.0e100);

		Writer.AddBool(ANSITEXTVIEW("False"), false);
		Writer.AddBool(ANSITEXTVIEW("True"), true);

		Writer.AddObjectAttachment(ANSITEXTVIEW("ObjectAttachment"), FIoHash());
		Writer.AddBinaryAttachment(ANSITEXTVIEW("BinaryAttachment"), FIoHash());
		Writer.AddAttachment(ANSITEXTVIEW("Attachment"), FCbAttachment());

		Writer.AddHash(ANSITEXTVIEW("Hash"), FIoHash());
		Writer.AddUuid(ANSITEXTVIEW("Uuid"), FGuid());

		Writer.AddDateTimeTicks(ANSITEXTVIEW("DateTimeZero"), 0);
		Writer.AddDateTime(ANSITEXTVIEW("DateTime2020"), FDateTime(2020, 5, 13, 15, 10));

		Writer.AddTimeSpanTicks(ANSITEXTVIEW("TimeSpanZero"), 0);
		Writer.AddTimeSpan(ANSITEXTVIEW("TimeSpan"), FTimespan(1, 2, 4, 8));

		Writer.AddObjectId(ANSITEXTVIEW("ObjectIdZero"), FCbObjectId());
		Writer.AddObjectId(ANSITEXTVIEW("ObjectId"), FCbObjectId(MakeMemoryView<uint8>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})));

		Writer.BeginObject(ANSITEXTVIEW("NestedObjects"));
		{
			Writer.BeginObject(ANSITEXTVIEW("Empty"));
			Writer.EndObject();

			Writer.BeginObject(ANSITEXTVIEW("Null"));
			Writer.AddNull(ANSITEXTVIEW("Null"));
			Writer.EndObject();
		}
		Writer.EndObject();

		Writer.BeginArray(ANSITEXTVIEW("NestedArrays"));
		{
			Writer.BeginArray();
			Writer.EndArray();

			Writer.BeginArray();
			Writer.AddNull();
			Writer.AddNull();
			Writer.AddNull();
			Writer.EndArray();

			Writer.BeginArray();
			Writer.AddBool(false);
			Writer.AddBool(false);
			Writer.AddBool(false);
			Writer.EndArray();

			Writer.BeginArray();
			Writer.AddBool(true);
			Writer.AddBool(true);
			Writer.AddBool(true);
			Writer.EndArray();
		}
		Writer.EndArray();

		Writer.BeginArray(ANSITEXTVIEW("ArrayOfObjects"));
		{
			Writer.BeginObject();
			Writer.EndObject();

			Writer.BeginObject();
			Writer.AddNull(ANSITEXTVIEW("Null"));
			Writer.EndObject();
		}
		Writer.EndArray();

		Writer.BeginArray(ANSITEXTVIEW("LargeArray"));
		for (int Index = 0; Index < 256; ++Index)
		{
			Writer.AddInteger(Index - 128);
		}
		Writer.EndArray();

		Writer.BeginArray(ANSITEXTVIEW("LargeUniformArray"));
		for (int Index = 0; Index < 256; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.EndArray();

		Writer.BeginArray(ANSITEXTVIEW("NestedUniformArray"));
		for (int Index = 0; Index < 16; ++Index)
		{
			Writer.BeginArray();
			for (int Value = 0; Value < 4; ++Value)
			{
				Writer.AddInteger(Value);
			}
			Writer.EndArray();
		}
		Writer.EndArray();

		Writer.EndObject();
		Object = Writer.Save().AsObject();

		Writer.Save(Archive);
		CHECK(uint64(Archive.Num()) == Writer.GetSaveSize());
	}

	CHECK(ValidateCompactBinary(Object.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);

	CHECK(ValidateCompactBinary(MakeMemoryView(Archive), ECbValidateMode::All) == ECbValidateError::None);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::OwnedReadOnly", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;
	Writer.BeginObject();
	Writer.EndObject();
	FCbObject Object = Writer.Save().AsObject();
	CHECK(Object.IsOwned());
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::Stream", "[ApplicationContextMask][SmokeFilter]")
{
	FCbObject Object;
	{
		FCbWriter Writer;
		Writer.BeginObject();

		const uint8 LocalField[] = { uint8(ECbFieldType::IntegerPositive | ECbFieldType::HasFieldName), 1, 'I', 42 };
		Writer << ANSITEXTVIEW("FieldCopy") << FCbFieldView(LocalField);

		const uint8 LocalObject[] = { uint8(ECbFieldType::Object | ECbFieldType::HasFieldName), 1, 'O', 7,
			uint8(ECbFieldType::IntegerPositive | ECbFieldType::HasFieldName), 1, 'I', 42,
			uint8(ECbFieldType::Null | ECbFieldType::HasFieldName), 1, 'N' };
		Writer << ANSITEXTVIEW("ObjectCopy") << FCbObjectView(LocalObject);

		const uint8 LocalArray[] = { uint8(ECbFieldType::UniformArray | ECbFieldType::HasFieldName), 1, 'A', 4, 2,
			uint8(ECbFieldType::IntegerPositive), 42, 21 };
		Writer << ANSITEXTVIEW("ArrayCopy") << FCbArrayView(LocalArray);

		Writer << ANSITEXTVIEW("Null") << nullptr;

		Writer << ANSITEXTVIEW("Strings");
		Writer.BeginObject();
		Writer
			<< ANSITEXTVIEW("AnsiString") << ANSITEXTVIEW("AnsiValue")
			<< ANSITEXTVIEW("AnsiStringLiteral") << "AnsiValue"
			<< ANSITEXTVIEW("WideString") << TEXTVIEW("WideValue")
			<< ANSITEXTVIEW("WideStringLiteral") << TEXT("WideValue");
		Writer.EndObject();

		Writer << ANSITEXTVIEW("Integers");
		Writer.BeginArray();
		Writer << int32(-1) << int64(-1) << uint32(1) << uint64(1);
		Writer << SSIZE_T(-1) << SIZE_T(-1) << PTRINT(-1) << UPTRINT(-1);
		Writer.EndArray();

		Writer << ANSITEXTVIEW("Float32") << 1.0f;
		Writer << ANSITEXTVIEW("Float64") << 2.0;

		Writer << ANSITEXTVIEW("False") << false << ANSITEXTVIEW("True") << true;

		Writer << ANSITEXTVIEW("Attachment") << FCbAttachment();

		Writer << ANSITEXTVIEW("Hash") << FIoHash();
		Writer << ANSITEXTVIEW("Uuid") << FGuid();

		Writer << ANSITEXTVIEW("DateTime") << FDateTime(2020, 5, 13, 15, 10);
		Writer << ANSITEXTVIEW("TimeSpan") << FTimespan(1, 2, 4, 8);

		Writer << ANSITEXTVIEW("ObjectIdZero") << FCbObjectId();
		Writer << ANSITEXTVIEW("ObjectId") << FCbObjectId(MakeMemoryView<uint8>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}));

		Writer << "LiteralName" << nullptr;

		Writer.EndObject();
		Object = Writer.Save().AsObject();
	}

	CHECK(ValidateCompactBinary(Object.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::State", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;

	// Assert on saving an empty writer.
	//uint8 EmptyField[1];
	//Writer.Reset();
	//Writer.Save(MakeMemoryView(EmptyField));

	// Assert on under-sized save buffer.
	//uint8 ZeroFieldSmall[1];
	//Writer.Reset();
	//Writer.AddInteger(0);
	//Writer.Save(MakeMemoryView(ZeroFieldSmall));

	// Assert on over-sized save buffer.
	//uint8 ZeroFieldLarge[3];
	//Writer.Reset();
	//Writer.AddInteger(0);
	//Writer.Save(MakeMemoryView(ZeroFieldLarge));

	// Assert on empty name.
	//Writer.SetName(ANSITEXTVIEW(""));

	// Assert on name after name.
	//Writer.SetName(ANSITEXTVIEW("Field")).SetName(ANSITEXTVIEW("Field"));

	// Assert on missing name.
	//Writer.BeginObject();
	//Writer.AddNull();
	//Writer.EndObject();

	// Assert on name in array.
	//Writer.BeginArray();
	//Writer.SetName(ANSITEXTVIEW("Field"));
	//Writer.EndArray();

	// Assert on save in object.
	//uint8 InvalidObject[1];
	//Writer.Reset();
	//Writer.BeginObject();
	//Writer.Save(MakeMemoryView(InvalidObject));
	//Writer.EndObject();

	// Assert on save in array.
	//uint8 InvalidArray[1];
	//Writer.Reset();
	//Writer.BeginArray();
	//Writer.Save(MakeMemoryView(InvalidArray));
	//Writer.EndArray();

	// Assert on object end with no begin.
	//Writer.EndObject();

	// Assert on array end with no begin.
	//Writer.EndArray();

	// Assert on object end after name with no value.
	//Writer.BeginObject();
	//Writer.SetName(ANSITEXTVIEW("Field"));
	//Writer.EndObject();

	// Assert on writing a field with no value.
	//Writer.Field(FCbFieldView());
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::SizeFixups", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;

	// Test object sizes on both sides of the one-byte and two-byte size encoding boundaries. The
	// binary field named "B" adds three bytes plus the encoded size and data of its value, which
	// sweeps the object size across the boundary as the data size grows.
	const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(0x4010, 1);
	for (const uint64 Boundary : {uint64(0x7f), uint64(0x3fff)})
	{
		for (uint64 DataSize = Boundary - 8; DataSize <= Boundary + 8; ++DataSize)
		{
			const FMemoryView Value = Pattern.GetView().Left(DataSize);
			Writer.Reset();
			Writer.BeginObject();
			Writer.AddBinary(ANSITEXTVIEW("B"), Value);
			Writer.EndObject();
			FCbField Field = Writer.Save();
			CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
			{
				CHECK(Field.AsObjectView()[ANSITEXTVIEW("B")].AsBinaryView().EqualBytes(Value));
			}
		}
	}

	// Test an outer object whose size crosses a boundary because the inner object sizes expand.
	{
		Writer.Reset();
		Writer.BeginObject();
		for (int Index = 0; Index < 4; ++Index)
		{
			TUtf8StringBuilder<8> Name;
			Name << "F" << Index;
			Writer.BeginObject(Name);
			Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(60));
			Writer.EndObject();
		}
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("F3")][ANSITEXTVIEW("B")].AsBinaryView().EqualBytes(Pattern.GetView().Left(60)));
		}
	}

	// Test a binary field larger than the two-byte size boundary at the top level.
	{
		Writer.Reset();
		Writer.AddBinary(ANSITEXTVIEW("Big"), Pattern.GetView());
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().EqualBytes(Pattern.GetView()));
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::CountFixups", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;

	// Test array field counts on both sides of the one-byte count encoding boundary, using null
	// fields because they cannot be made uniform and every field is exactly one byte.
	for (const uint64 Count : {uint64(126), uint64(127), uint64(128), uint64(129), uint64(300)})
	{
		Writer.Reset();
		Writer.BeginArray();
		for (uint64 Index = 0; Index < Count; ++Index)
		{
			Writer.AddNull();
		}
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsArrayView().Num() == Count);
		}
	}

	// Test uniform arrays with exact expected save sizes around the size and count boundaries.
	// The size of a uniform array of N one-byte integers is N plus one type byte plus the count,
	// which makes the save size predictable and verifies the field type removal accounting.
	struct FUniformArraySize
	{
		uint64 Count;
		uint64 ExpectedSaveSize;
	};
	constexpr FUniformArraySize UniformArraySizes[] =
	{
		{ 125, 129 },	// Size 127 fits in one byte and count 125 fits in one byte.
		{ 126, 131 },	// Size 128 requires two bytes and count 126 fits in one byte.
		{ 128, 134 },	// Size 131 requires two bytes and count 128 requires two bytes.
	};
	for (const FUniformArraySize& Test : UniformArraySizes)
	{
		Writer.Reset();
		Writer.BeginArray();
		for (uint64 Index = 0; Index < Test.Count; ++Index)
		{
			Writer.AddInteger(uint32(Index & 63));
		}
		Writer.EndArray();
		CHECK(Writer.GetSaveSize() == Test.ExpectedSaveSize);
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			FCbFieldView Field(Data.GetData());
			CHECK(Field.AsArrayView().Num() == Test.Count);
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::SizeExpansion", "[ApplicationContextMask][SmokeFilter]")
{
	// A size or count that does not fit in its reserved byte is written when the object or array
	// ends by moving its fields, if they are small and stored contiguously with room to move, and
	// by a fixup on save otherwise. Each test compares the bytes saved by writers that take either
	// path against the expected encoding. The sweeps start below the one-byte encoding boundary
	// and end past the largest fields that are moved.
	const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(2400, 1);
	const uint8 BinaryB[] = { uint8(ECbFieldType::Binary | ECbFieldType::HasFieldName), 1, 'B' };

	// Returns the encoding of a top-level object or array with the given encoded fields.
	const auto MakeContainer = [](const ECbFieldType Type, const TArray64<uint8>& Fields, const uint64 Count) -> TArray64<uint8>
	{
		TArray64<uint8> CountBytes;
		if (FCbFieldType::IsArray(Type))
		{
			CbWriterTest::AppendVarUInt(CountBytes, Count);
		}
		TArray64<uint8> Container;
		Container.Add(uint8(Type));
		CbWriterTest::AppendVarUInt(Container, uint64(CountBytes.Num() + Fields.Num()));
		Container.Append(CountBytes);
		Container.Append(Fields);
		return Container;
	};

	// Returns the encoding of a binary field named B, which is BinaryB, the size, and the data.
	// An object with only this field is uniform because a named field of any type can be.
	const auto MakeBinaryB = [&Pattern, &BinaryB](const uint64 DataSize) -> TArray64<uint8>
	{
		TArray64<uint8> Field;
		Field.Append(BinaryB, sizeof(BinaryB));
		CbWriterTest::AppendVarUInt(Field, DataSize);
		Field.Append(static_cast<const uint8*>(Pattern.GetData()), int64(DataSize));
		return Field;
	};

	// Returns the encoding of a count of unnamed null fields, which can never be made uniform.
	const auto MakeNulls = [](const uint64 Count) -> TArray64<uint8>
	{
		TArray64<uint8> Fields;
		Fields.Init(uint8(ECbFieldType::Null), int64(Count));
		return Fields;
	};

	// Test every object size, which needs one more byte for its size from 128 bytes of fields.
	for (uint64 DataSize = 100; DataSize <= 2200; ++DataSize)
	{
		const TArray64<uint8> Expected = MakeContainer(ECbFieldType::UniformObject, MakeBinaryB(DataSize), 1);
		if (!CbWriterTest::SavesExpected(Expected, [&Pattern, DataSize](FCbWriter& Writer)
			{
				Writer.BeginObject();
				Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(DataSize));
				Writer.EndObject();
			}))
		{
			FAIL_CHECK("Output differs for an object with a binary field of " << DataSize << " bytes");
		}
	}

	// Test array counts around the sizes at which the size, and then the count, need another byte,
	// and around the largest fields that are moved.
	for (const uint64 FirstCount : {uint64(100), uint64(2020)})
	{
		for (uint64 Count = FirstCount; Count <= FirstCount + 60; ++Count)
		{
			const TArray64<uint8> Expected = MakeContainer(ECbFieldType::Array, MakeNulls(Count), Count);
			if (!CbWriterTest::SavesExpected(Expected, [Count](FCbWriter& Writer)
				{
					Writer.BeginArray();
					for (uint64 Index = 0; Index < Count; ++Index)
					{
						Writer.AddNull();
					}
					Writer.EndArray();
				}))
			{
				FAIL_CHECK("Output differs for an array of " << Count << " null fields");
			}
		}
	}

	// Test fields that end at every distance from the end of a chunk, including with less room
	// than the size and count need, by writing a string of each length before the object or array.
	for (uint64 PadSize = 150; PadSize <= 420; ++PadSize)
	{
		TArray64<uint8> Pad;
		Pad.Add(uint8(ECbFieldType::String));
		CbWriterTest::AppendVarUInt(Pad, PadSize);
		Pad.Append(static_cast<const uint8*>(Pattern.GetData()), int64(PadSize));
		const FUtf8StringView PadView(static_cast<const UTF8CHAR*>(Pattern.GetData()), int32(PadSize));

		TArray64<uint8> Expected = Pad;
		Expected.Append(MakeContainer(ECbFieldType::UniformObject, MakeBinaryB(200), 1));
		if (!CbWriterTest::SavesExpected(Expected, [&Pattern, PadView](FCbWriter& Writer)
			{
				Writer.AddString(PadView);
				Writer.BeginObject();
				Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(200));
				Writer.EndObject();
			}))
		{
			FAIL_CHECK("Output differs for an object after a string of " << PadSize << " bytes");
		}

		Expected = Pad;
		Expected.Append(MakeContainer(ECbFieldType::Array, MakeNulls(130), 130));
		if (!CbWriterTest::SavesExpected(Expected, [PadView](FCbWriter& Writer)
			{
				Writer.AddString(PadView);
				Writer.BeginArray();
				for (int32 Index = 0; Index < 130; ++Index)
				{
					Writer.AddNull();
				}
				Writer.EndArray();
			}))
		{
			FAIL_CHECK("Output differs for an array after a string of " << PadSize << " bytes");
		}
	}

	// Test nested objects and arrays, which each move the fields of the ones within them again
	// until the fields are too large to move, and write the rest of the sizes with fixups.
	{
		constexpr int32 Depth = 40;
		const uint8 ArrayA[] = { uint8(ECbFieldType::Array | ECbFieldType::HasFieldName), 1, 'A' };
		const TArray64<uint8> Array = MakeContainer(ECbFieldType::Array, MakeNulls(130), 130);
		TArray64<uint8> Fields = MakeBinaryB(60);
		for (int32 Level = 1; Level < Depth; ++Level)
		{
			// Each level is { B: Binary, A: [Null x 130], C: { the previous level } }, and only the
			// innermost level, which has one field, is uniform.
			const ECbFieldType InnerType = Level == 1 ? ECbFieldType::UniformObject : ECbFieldType::Object;
			const TArray64<uint8> Inner = MakeContainer(InnerType, Fields, 1);
			TArray64<uint8> Outer = MakeBinaryB(60);
			Outer.Append(ArrayA, sizeof(ArrayA));
			Outer.Append(Array.GetData() + 1, Array.Num() - 1);
			Outer.Add(uint8(InnerType | ECbFieldType::HasFieldName));
			Outer.Add(1);
			Outer.Add(uint8('C'));
			Outer.Append(Inner.GetData() + 1, Inner.Num() - 1);
			Fields = MoveTemp(Outer);
		}
		const TArray64<uint8> Expected = MakeContainer(ECbFieldType::Object, Fields, 1);
		CHECK(CbWriterTest::SavesExpected(Expected, [&Pattern](FCbWriter& Writer)
			{
				for (int32 Level = 1; Level < Depth; ++Level)
				{
					Writer.BeginObject();
					Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(60));
					Writer.BeginArray(ANSITEXTVIEW("A"));
					for (int32 Index = 0; Index < 130; ++Index)
					{
						Writer.AddNull();
					}
					Writer.EndArray();
					Writer.SetName(ANSITEXTVIEW("C"));
				}
				Writer.BeginObject();
				Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(60));
				Writer.EndObject();
				for (int32 Level = 1; Level < Depth; ++Level)
				{
					Writer.EndObject();
				}
			}));
		CHECK(ValidateCompactBinary(MakeMemoryView(Expected), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test a uniform array of objects that mixes objects that had their fields moved with objects
	// that have a fixup for their size because they store a reference to an owned buffer, which
	// has the save measure both kinds of object to remove their field types.
	{
		constexpr int32 ObjectCount = 24;
		const FSharedBuffer Owned = CbWriterTest::MakePatternBuffer(1500, 1);
		TArray64<uint8> Fields;
		for (int32 Index = 0; Index < ObjectCount; ++Index)
		{
			const TArray64<uint8> Object = MakeContainer(ECbFieldType::UniformObject, MakeBinaryB((Index & 1) ? 1500 : 150 + Index), 1);
			// Only the first object keeps its type in a uniform array.
			Fields.Append(Object.GetData() + (Index > 0 ? 1 : 0), Object.Num() - (Index > 0 ? 1 : 0));
		}
		const TArray64<uint8> Expected = MakeContainer(ECbFieldType::UniformArray, Fields, ObjectCount);
		CHECK(CbWriterTest::SavesExpected(Expected, [&Pattern, &Owned](FCbWriter& Writer)
			{
				Writer.BeginArray();
				for (int32 Index = 0; Index < ObjectCount; ++Index)
				{
					Writer.BeginObject();
					if (Index & 1)
					{
						Writer.AddBinary(ANSITEXTVIEW("B"), Owned);
					}
					else
					{
						Writer.AddBinary(ANSITEXTVIEW("B"), Pattern.GetView().Left(150 + Index));
					}
					Writer.EndObject();
				}
				Writer.EndArray();
			}));
		CHECK(ValidateCompactBinary(MakeMemoryView(Expected), ECbValidateMode::All) == ECbValidateError::None);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::UniformFixups", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;

	// Test that a uniform array saves with the exact expected encoding.
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.AddInteger(1);
		Writer.AddInteger(2);
		Writer.EndArray();
		const uint8 ExpectedData[] = { uint8(ECbFieldType::UniformArray), 4, 2, uint8(ECbFieldType::IntegerPositive), 1, 2 };
		CHECKED_IF((Writer.GetSaveSize() == sizeof(ExpectedData)))
		{
			uint8 SavedData[sizeof(ExpectedData)]{};
			Writer.Save(MakeMemoryView(SavedData));
			CHECK(MakeMemoryView(SavedData).EqualBytes(MakeMemoryView(ExpectedData)));
		}
	}

	// Test that a uniform object saves with the exact expected encoding.
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("A"), 1);
		Writer.AddInteger(ANSITEXTVIEW("B"), 2);
		Writer.EndObject();
		const uint8 ExpectedData[] = { uint8(ECbFieldType::UniformObject), 7,
			uint8(ECbFieldType::IntegerPositive | ECbFieldType::HasFieldName), 1, 'A', 1, 1, 'B', 2 };
		CHECKED_IF((Writer.GetSaveSize() == sizeof(ExpectedData)))
		{
			uint8 SavedData[sizeof(ExpectedData)]{};
			Writer.Save(MakeMemoryView(SavedData));
			CHECK(MakeMemoryView(SavedData).EqualBytes(MakeMemoryView(ExpectedData)));
		}
	}

	// Test that an array keeps its field types when its second field breaks uniformity.
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.AddInteger(0);
		Writer.AddFloat(0.5f);
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::Array));
		CHECK(ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test that an array keeps its field types when its last field breaks uniformity.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Index = 0; Index < 10; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.AddFloat(0.5f);
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::Array));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			int Index = 0;
			for (FCbFieldView Field : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Field.AsInt32(-1) == (Index < 10 ? Index : -1));
				++Index;
			}
			CHECK(Index == 11);
		}
	}

	// Test a uniform array of uniform arrays.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Outer = 0; Outer < 3; ++Outer)
		{
			Writer.BeginArray();
			Writer.AddInteger(2 * Outer);
			Writer.AddInteger(2 * Outer + 1);
			Writer.EndArray();
		}
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECK(ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test that an array keeps its field types when its nested objects differ in uniformity,
	// while the field types of the uniform nested object are still removed.
	{
		Writer.Reset();
		Writer.BeginArray();
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("A"), 1);
		Writer.AddInteger(ANSITEXTVIEW("B"), 2);
		Writer.EndObject();
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("A"), 1);
		Writer.AddFloat(ANSITEXTVIEW("B"), 0.5f);
		Writer.EndObject();
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::Array));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			FCbFieldViewIterator Element = FCbFieldView(Data.GetData()).AsArrayView().CreateViewIterator();
			CHECK(Element.AsObjectView()[ANSITEXTVIEW("B")].AsInt32() == 2);
			++Element;
			CHECK(Element.AsObjectView()[ANSITEXTVIEW("B")].AsFloat() == 0.5f);
		}
	}

	// Test that a uniform object of named bools removes the field types.
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.AddBool(ANSITEXTVIEW("B1"), true);
		Writer.AddBool(ANSITEXTVIEW("B2"), true);
		Writer.AddBool(ANSITEXTVIEW("B3"), true);
		Writer.EndObject();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformObject));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(FCbFieldView(Data.GetData()).AsObjectView()[ANSITEXTVIEW("B3")].AsBool());
		}
	}

	// Test a large uniform array with an exact expected save size. Every value takes nine bytes,
	// which makes the save size 1 (type) + 2 (size 9003) + 2 (count 1000) + 1 (field type) + 9000.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Index = 0; Index < 1000; ++Index)
		{
			Writer.AddInteger(MAX_uint64);
		}
		Writer.EndArray();
		CHECK(Writer.GetSaveSize() == uint64(9006));
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			uint64 Count = 0;
			for (FCbFieldView Field : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Field.AsUInt64() == MAX_uint64);
				++Count;
			}
			CHECK(Count == uint64(1000));
		}
	}

	// Test a uniform array of strings, which have variable sizes.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Index = 0; Index < 300; ++Index)
		{
			TUtf8StringBuilder<32> Value;
			Value << "Value" << Index;
			Writer.AddString(Value);
		}
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			int Index = 0;
			for (FCbFieldView Field : FCbFieldView(Data.GetData()).AsArrayView())
			{
				TUtf8StringBuilder<32> Value;
				Value << "Value" << Index;
				CHECK(Field.AsString() == Value);
				++Index;
			}
			CHECK(Index == 300);
		}
	}

	// Test a uniform array of uniform objects that are large enough to need size fixups.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Outer = 0; Outer < 4; ++Outer)
		{
			Writer.BeginObject();
			for (int Index = 0; Index < 40; ++Index)
			{
				TUtf8StringBuilder<16> Name;
				Name << "F" << Index;
				Writer.AddInteger(Name, Outer * 1000 + Index);
			}
			Writer.EndObject();
		}
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			int Outer = 0;
			for (FCbFieldView Element : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Element.AsObjectView()[ANSITEXTVIEW("F39")].AsInt32() == Outer * 1000 + 39);
				++Outer;
			}
			CHECK(Outer == 4);
		}
	}

	// Test a uniform array of non-uniform objects that are large enough to need size fixups.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Outer = 0; Outer < 4; ++Outer)
		{
			Writer.BeginObject();
			for (int Index = 0; Index < 20; ++Index)
			{
				TUtf8StringBuilder<16> Name;
				Name << "F" << Index;
				if (Index % 2)
				{
					Writer.AddInteger(Name, Outer * 1000 + Index);
				}
				else
				{
					TUtf8StringBuilder<32> Value;
					Value << "Value" << Outer << "x" << Index;
					Writer.AddString(Name, Value);
				}
			}
			Writer.EndObject();
		}
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			int Outer = 0;
			for (FCbFieldView Element : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Element.AsObjectView()[ANSITEXTVIEW("F19")].AsInt32() == Outer * 1000 + 19);
				++Outer;
			}
			CHECK(Outer == 4);
		}
	}

	// Test a uniform object of named uniform arrays that are large enough to need size fixups.
	{
		Writer.Reset();
		Writer.BeginObject();
		for (int Outer = 0; Outer < 3; ++Outer)
		{
			TUtf8StringBuilder<16> Name;
			Name << "Array" << Outer;
			Writer.BeginArray(Name);
			for (int Index = 0; Index < 200; ++Index)
			{
				Writer.AddInteger(Outer * 1000 + Index);
			}
			Writer.EndArray();
		}
		Writer.EndObject();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformObject));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			FCbFieldView Last = FCbFieldView(Data.GetData()).AsObjectView()[ANSITEXTVIEW("Array2")];
			CHECK(Last.AsArrayView().Num() == uint64(200));
		}
	}

	// Test uniform arrays of copied objects, where the object is copied from a view, referenced as
	// an owned buffer, and mixed. All three must produce identical output, and the object is large
	// enough to be referenced when it is owned.
	{
		FCbWriter SourceWriter;
		SourceWriter.BeginObject();
		for (int Index = 0; Index < 300; ++Index)
		{
			TUtf8StringBuilder<16> Name;
			Name << "N" << Index;
			SourceWriter.AddInteger(Name, Index * 3);
		}
		SourceWriter.EndObject();
		FCbObject Source = SourceWriter.Save().AsObject();
		CHECK(Source.GetSize() >= uint64(1024));

		Writer.Reset();
		Writer.BeginArray();
		Writer.AddObject(FCbObjectView(Source));
		Writer.AddObject(FCbObjectView(Source));
		Writer.AddObject(FCbObjectView(Source));
		Writer.EndArray();
		const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(Writer);
		CHECK(CopyData[0] == uint8(ECbFieldType::UniformArray));
		CHECK(ValidateCompactBinary(MakeMemoryView(CopyData), ECbValidateMode::All) == ECbValidateError::None);

		Writer.Reset();
		Writer.BeginArray();
		Writer.AddObject(Source);
		Writer.AddObject(Source);
		Writer.AddObject(Source);
		Writer.EndArray();
		const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(Writer);
		CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));

		Writer.Reset();
		Writer.BeginArray();
		Writer.AddObject(Source);
		Writer.AddObject(FCbObjectView(Source));
		Writer.AddObject(Source);
		Writer.EndArray();
		const TArray64<uint8> MixedData = CbWriterTest::SaveToArray(Writer);
		CHECK(MakeMemoryView(MixedData).EqualBytes(MakeMemoryView(CopyData)));
	}

	// Test a uniform array of copied objects in a writer with a small inline buffer, which makes
	// the copied elements and their size varints span chunk boundaries.
	{
		FCbWriter SourceWriter;
		SourceWriter.BeginObject();
		for (int Index = 0; Index < 30; ++Index)
		{
			TUtf8StringBuilder<16> Name;
			Name << "N" << Index;
			SourceWriter.AddInteger(Name, Index * 7);
		}
		SourceWriter.EndObject();
		FCbObject Source = SourceWriter.Save().AsObject();

		TCbWriter<64> SmallWriter;
		SmallWriter.BeginArray();
		for (int Index = 0; Index < 5; ++Index)
		{
			SmallWriter.AddObject(FCbObjectView(Source));
		}
		SmallWriter.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(SmallWriter);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			int Count = 0;
			for (FCbFieldView Element : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Element.AsObjectView()[ANSITEXTVIEW("N29")].AsInt32() == 29 * 7);
				++Count;
			}
			CHECK(Count == 5);
		}
	}

	// Test uniform arrays and objects with a stored size on both sides of the limit for removing
	// the field types when the array or object ends, against an encoding assembled from fields
	// that were saved on their own. Each is written three times as the fields of a uniform array,
	// which measures them as fields on save, and the small inline buffer splits some of them
	// across chunks, which leaves the removal of their field types to the save.
	{
		constexpr int KindCount = 6;
		const auto AddField = [](FCbWriter& FieldWriter, const int Kind, const int Index)
		{
			// The text has 2 to 14 characters, and the integers encode to 1 to 9 bytes.
			TUtf8StringBuilder<32> Text;
			Text << "N" << Index;
			for (int Pad = Index % 12; Pad > 0; --Pad)
			{
				Text << "x";
			}
			switch (Kind)
			{
			case 0:
				FieldWriter.AddFloat(float(Index));
				break;
			case 1:
				FieldWriter.AddFloat(double(Index) + 0.1);
				break;
			case 2:
				FieldWriter.AddHash(FIoHash::HashBuffer(&Index, sizeof(Index)));
				break;
			case 3:
				FieldWriter.AddInteger(uint64(1) << (Index * 13 % 64));
				break;
			case 4:
				FieldWriter.AddString(Text);
				break;
			default:
				FieldWriter.AddInteger(Text, Index);
				break;
			}
		};
		// Appends a uniform array, or a uniform object when the count is 0, without its type.
		const auto AppendUniform = [](TArray64<uint8>& Out, const int Count, const uint8 FieldType, const TArray64<uint8>& Values)
		{
			uint8 Size[9];
			Out.Append(Size, WriteVarUInt(uint64(Values.Num()) + (Count > 0 ? 2 : 1), Size));
			if (Count > 0)
			{
				Out.Add(uint8(Count));
			}
			Out.Add(FieldType);
			Out.Append(Values);
		};
		for (int Kind = 0; Kind < KindCount; ++Kind)
		{
			const bool bArray = Kind < KindCount - 1;
			for (int Count = 2; Count <= 40; ++Count)
			{
				TArray64<uint8> Values;
				uint8 FieldType = 0;
				for (int Index = 0; Index < Count; ++Index)
				{
					Writer.Reset();
					AddField(Writer, Kind, Index);
					const TArray64<uint8> Field = CbWriterTest::SaveToArray(Writer);
					FieldType = Field[0];
					Values.Append(Field.GetData() + 1, Field.Num() - 1);
				}
				TArray64<uint8> Expected;
				AppendUniform(Expected, bArray ? Count : 0, FieldType, Values);
				TArray64<uint8> ExpectedFields;
				for (int Outer = 0; Outer < 3; ++Outer)
				{
					ExpectedFields.Append(Expected);
				}
				TArray64<uint8> ExpectedData;
				ExpectedData.Add(uint8(ECbFieldType::UniformArray));
				AppendUniform(ExpectedData, 3, uint8(bArray ? ECbFieldType::UniformArray : ECbFieldType::UniformObject), ExpectedFields);
				CHECK(ValidateCompactBinary(MakeMemoryView(ExpectedData), ECbValidateMode::All) == ECbValidateError::None);

				const auto CheckWriter = [&AddField, &ExpectedData, Kind, Count, bArray](FCbWriter& TestWriter)
				{
					TestWriter.BeginArray();
					for (int Outer = 0; Outer < 3; ++Outer)
					{
						if (bArray)
						{
							TestWriter.BeginArray();
						}
						else
						{
							TestWriter.BeginObject();
						}
						for (int Index = 0; Index < Count; ++Index)
						{
							AddField(TestWriter, Kind, Index);
						}
						if (bArray)
						{
							TestWriter.EndArray();
						}
						else
						{
							TestWriter.EndObject();
						}
					}
					TestWriter.EndArray();
					CHECK(MakeMemoryView(CbWriterTest::SaveToArray(TestWriter)).EqualBytes(MakeMemoryView(ExpectedData)));
				};
				Writer.Reset();
				CheckWriter(Writer);
				TCbWriter<64> SmallWriter;
				CheckWriter(SmallWriter);
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::ChunkSpanning", "[ApplicationContextMask][SmokeFilter]")
{
	// Test a writer with a small inline buffer that spills into small chunks quickly.
	{
		TCbWriter<64> Writer;
		Writer.BeginObject();
		for (int Index = 0; Index < 32; ++Index)
		{
			TUtf8StringBuilder<64> Name;
			Name << "Name" << Index;
			TUtf8StringBuilder<64> Value;
			Value << "ValueValueValueValue" << Index;
			Writer.AddString(Name, Value);
		}
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("Name31")].AsString() == UTF8TEXTVIEW("ValueValueValueValue31"));
		}
	}

	// Test values that are larger than the maximum chunk capacity and must span multiple chunks.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(1024 * 1024, 3);
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.AddString(ANSITEXTVIEW("String"), FString::ChrN(100 * 1024, TEXT('.')));
		Writer.AddBinary(ANSITEXTVIEW("Binary"), Pattern.GetView());
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("String")].AsString().Len() == 100 * 1024);
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("Binary")].AsBinaryView().EqualBytes(Pattern.GetView()));
		}
	}

	// Test long field names.
	{
		TUtf8StringBuilder<600> LongName;
		for (int Index = 0; Index < 500; ++Index)
		{
			LongName << 'N';
		}
		TCbWriter<64> Writer;
		Writer.BeginObject();
		Writer.AddInteger(LongName, 42);
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsObjectView()[LongName].AsInt32() == 42);
		}
	}

	// Test a large uniform array in a writer with a small inline buffer, which spreads the field
	// type removal fixups across many chunks.
	{
		TCbWriter<64> Writer;
		Writer.BeginArray();
		for (int Index = 0; Index < 10000; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.EndArray();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsArrayView().Num() == uint64(10000));
			int Index = 0;
			for (FCbFieldView Value : Field.AsArrayView())
			{
				if (Value.AsInt32() != Index++)
				{
					break;
				}
			}
			CHECK(Index == 10000);
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::BufferReferences", "[ApplicationContextMask][SmokeFilter]")
{
	// Test that adding an owned buffer produces output identical to copying its contents.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(4096, 5);
		FCbWriter ReferenceWriter;
		ReferenceWriter.BeginObject();
		ReferenceWriter.AddBinary(ANSITEXTVIEW("Data"), Pattern);
		ReferenceWriter.EndObject();
		FCbWriter CopyWriter;
		CopyWriter.BeginObject();
		CopyWriter.AddBinary(ANSITEXTVIEW("Data"), Pattern.GetView());
		CopyWriter.EndObject();
		const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(ReferenceWriter);
		const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(CopyWriter);
		CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));
		CHECK(ValidateCompactBinary(MakeMemoryView(ReferenceData), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test that the writer holds a reference to a large owned buffer until it is reset.
	{
		bool bFreed = false;
		constexpr uint64 BufferSize = 4096;
		void* const Memory = FMemory::Malloc(BufferSize);
		FMemory::Memset(Memory, 0xac, BufferSize);
		FSharedBuffer Buffer = FSharedBuffer::TakeOwnership(Memory, BufferSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); });
		FCbWriter Writer;
		Writer.AddBinary(ANSITEXTVIEW("Data"), Buffer);
		const FMemoryView BufferView = Buffer.GetView();
		Buffer.Reset();
		CHECK_FALSE(bFreed);
		FCbField Field = Writer.Save();
		CHECK_FALSE(bFreed);
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().EqualBytes(BufferView));
		}
		Writer.Reset();
		CHECK(bFreed);
		// The saved output owns its copy of the data and remains valid.
		CHECK(Field.AsBinaryView().GetSize() == BufferSize);
	}

	// Test that a small owned buffer is copied instead of referenced.
	{
		bool bFreed = false;
		constexpr uint64 BufferSize = 16;
		void* const Memory = FMemory::Malloc(BufferSize);
		FMemory::Memset(Memory, 0x3c, BufferSize);
		FSharedBuffer Buffer = FSharedBuffer::TakeOwnership(Memory, BufferSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); });
		FCbWriter Writer;
		Writer.AddBinary(ANSITEXTVIEW("Data"), Buffer);
		Buffer.Reset();
		CHECK(bFreed);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().GetSize() == BufferSize);
			CHECK(*static_cast<const uint8*>(Field.AsBinaryView().GetData()) == uint8(0x3c));
		}
	}

	// Test that destroying the writer releases its buffer references, including in the middle of
	// writing an object.
	{
		bool bFreed = false;
		constexpr uint64 BufferSize = 4096;
		void* const Memory = FMemory::Malloc(BufferSize);
		FMemory::Memset(Memory, 0x11, BufferSize);
		FSharedBuffer Buffer = FSharedBuffer::TakeOwnership(Memory, BufferSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); });
		{
			FCbWriter Writer;
			Writer.BeginObject();
			Writer.AddBinary(ANSITEXTVIEW("B1"), Buffer);
			Writer.AddBinary(ANSITEXTVIEW("B2"), Buffer);
			Buffer.Reset();
			CHECK_FALSE(bFreed);
		}
		CHECK(bFreed);
	}

	// Test that a non-owned buffer view is copied when it is added.
	{
		TArray<uint8> Source;
		Source.Init(uint8(0x77), 4096);
		FCbWriter Writer;
		Writer.AddBinary(FSharedBuffer::MakeView(MakeMemoryView(Source)));
		Source.Init(uint8(0x88), 4096);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(*static_cast<const uint8*>(Field.AsBinaryView().GetData()) == uint8(0x77));
		}
	}

	// Test a composite buffer with multiple segments against a flat copy of the same bytes.
	{
		const FSharedBuffer Segment1 = CbWriterTest::MakePatternBuffer(1024, 7);
		const FSharedBuffer Segment2 = CbWriterTest::MakePatternBuffer(2048, 11);
		const FCompositeBuffer Composite(Segment1, Segment2);
		FCbWriter ReferenceWriter;
		ReferenceWriter.AddBinary(ANSITEXTVIEW("Data"), Composite);
		FCbWriter CopyWriter;
		CopyWriter.SetName(ANSITEXTVIEW("Data"));
		CopyWriter.AddBinary(Composite.ToShared().GetView());
		const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(ReferenceWriter);
		const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(CopyWriter);
		CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));
		CHECK(ValidateCompactBinary(MakeMemoryView(ReferenceData), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test that owned fields, objects, and arrays are referenced and match their view copies.
	{
		FCbWriter SourceWriter;
		SourceWriter.BeginObject();
		SourceWriter.AddBinary(ANSITEXTVIEW("Data"), CbWriterTest::MakePatternBuffer(2048, 13).GetView());
		SourceWriter.AddInteger(ANSITEXTVIEW("Value"), 42);
		SourceWriter.EndObject();
		FCbField SourceField = SourceWriter.Save();
		FCbObject SourceObject = SourceField.AsObject();

		SourceWriter.Reset();
		SourceWriter.BeginArray();
		for (int Index = 0; Index < 2000; ++Index)
		{
			SourceWriter.AddInteger(Index);
		}
		SourceWriter.EndArray();
		FCbArray SourceArray = SourceWriter.Save().AsArray();

		FCbWriter ReferenceWriter;
		ReferenceWriter.BeginObject();
		ReferenceWriter.AddField(ANSITEXTVIEW("Field"), SourceField);
		ReferenceWriter.AddObject(ANSITEXTVIEW("Object"), SourceObject);
		ReferenceWriter.AddArray(ANSITEXTVIEW("Array"), SourceArray);
		ReferenceWriter.EndObject();

		FCbWriter CopyWriter;
		CopyWriter.BeginObject();
		CopyWriter.AddField(ANSITEXTVIEW("Field"), FCbFieldView(SourceField));
		CopyWriter.AddObject(ANSITEXTVIEW("Object"), FCbObjectView(SourceObject));
		CopyWriter.AddArray(ANSITEXTVIEW("Array"), FCbArrayView(SourceArray));
		CopyWriter.EndObject();

		const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(ReferenceWriter);
		const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(CopyWriter);
		CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));
		CHECK(ValidateCompactBinary(MakeMemoryView(ReferenceData), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test buffer references at varying alignments in a writer with a small inline buffer, which
	// also forces the references into fresh chunks between other fields.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(1536, 31);
		TCbWriter<64> Writer;
		Writer.BeginObject();
		for (int Index = 0; Index < 8; ++Index)
		{
			TUtf8StringBuilder<16> PadName;
			PadName << "P" << Index;
			Writer.AddBinary(PadName, Pattern.GetView().Left(Index));
			TUtf8StringBuilder<16> Name;
			Name << "B" << Index;
			Writer.AddBinary(Name, Pattern);
		}
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("B7")].AsBinaryView().EqualBytes(Pattern.GetView()));
			CHECK(Field.AsObjectView()[ANSITEXTVIEW("P5")].AsBinaryView().EqualBytes(Pattern.GetView().Left(5)));
		}
	}

	// Test a composite buffer with more segments than fit in one of the small chunks.
	{
		bool bFreed = false;
		constexpr uint64 SegmentSize = 512;
		void* const FirstMemory = FMemory::Malloc(SegmentSize);
		FMemory::Memset(FirstMemory, 0x5a, SegmentSize);
		FSharedBuffer FirstSegment = FSharedBuffer::TakeOwnership(FirstMemory, SegmentSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); });
		FSharedBuffer Segments[] =
		{
			MoveTemp(FirstSegment),
			CbWriterTest::MakePatternBuffer(SegmentSize, 2),
			CbWriterTest::MakePatternBuffer(SegmentSize, 3),
			CbWriterTest::MakePatternBuffer(SegmentSize, 4),
			CbWriterTest::MakePatternBuffer(SegmentSize, 5),
			CbWriterTest::MakePatternBuffer(SegmentSize, 6),
		};
		FCompositeBuffer Composite(Segments[0], Segments[1], Segments[2], Segments[3], Segments[4], Segments[5]);
		const FSharedBuffer ExpectedFlat = Composite.ToShared();
		TCbWriter<64> Writer;
		Writer.AddBinary(ANSITEXTVIEW("Data"), Composite);
		// Release the local composite and segments to verify the writer holds a reference.
		Composite.Reset();
		for (FSharedBuffer& Segment : Segments)
		{
			Segment.Reset();
		}
		CHECK_FALSE(bFreed);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().EqualBytes(ExpectedFlat.GetView()));
		}
		Writer.Reset();
		CHECK(bFreed);
	}

	// Test that a composite buffer made of many tiny owned segments is copied instead of referenced.
	{
		bool bFreed = false;
		constexpr uint64 SegmentSize = 32;
		void* const FirstMemory = FMemory::Malloc(SegmentSize);
		FMemory::Memset(FirstMemory, 0x6b, SegmentSize);
		TArray<FSharedBuffer> Segments;
		Segments.Add(FSharedBuffer::TakeOwnership(FirstMemory, SegmentSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); }));
		for (int Index = 1; Index < 64; ++Index)
		{
			Segments.Add(CbWriterTest::MakePatternBuffer(SegmentSize, uint8(Index)));
		}
		FCompositeBuffer Composite(MoveTemp(Segments));
		const FSharedBuffer ExpectedFlat = Composite.ToShared();
		FCbWriter Writer;
		Writer.AddBinary(ANSITEXTVIEW("Data"), Composite);
		Composite.Reset();
		CHECK(bFreed);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().EqualBytes(ExpectedFlat.GetView()));
		}
	}

	// Test a composite buffer containing an owned empty segment alongside large segments.
	{
		const FSharedBuffer EmptyOwned = FSharedBuffer::Clone(nullptr, 0);
		const FSharedBuffer Segment1 = CbWriterTest::MakePatternBuffer(1024, 9);
		const FSharedBuffer Segment2 = CbWriterTest::MakePatternBuffer(1024, 15);
		TArray<FSharedBuffer> Segments = { Segment1, EmptyOwned, Segment2 };
		const FCompositeBuffer Composite(Segments);
		FCbWriter Writer;
		Writer.AddBinary(ANSITEXTVIEW("Data"), Composite);
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.AsBinaryView().EqualBytes(Composite.ToShared().GetView()));
		}
	}

	// Test uniform objects (named fields) of owned objects, arrays, fields, and binaries against view copies.
	{
		FCbWriter SourceWriter;
		SourceWriter.BeginObject();
		SourceWriter.AddBinary(ANSITEXTVIEW("Data"), CbWriterTest::MakePatternBuffer(1536, 41).GetView());
		SourceWriter.EndObject();
		const FCbObject SourceObject = SourceWriter.Save().AsObject();

		SourceWriter.Reset();
		SourceWriter.BeginArray();
		for (int Index = 0; Index < 600; ++Index)
		{
			SourceWriter.AddInteger(Index * 5);
		}
		SourceWriter.EndArray();
		const FCbArray SourceArray = SourceWriter.Save().AsArray();
		const FCbField SourceField = SourceObject.AsField();
		const FSharedBuffer SourceBinary = CbWriterTest::MakePatternBuffer(1536, 43);

		const auto CheckUniformObject = [](auto WriteRef, auto WriteCopy)
		{
			FCbWriter ReferenceWriter;
			ReferenceWriter.BeginObject();
			WriteRef(ReferenceWriter);
			ReferenceWriter.EndObject();

			FCbWriter CopyWriter;
			CopyWriter.BeginObject();
			WriteCopy(CopyWriter);
			CopyWriter.EndObject();

			const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(ReferenceWriter);
			const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(CopyWriter);
			CHECK(ReferenceData[0] == uint8(ECbFieldType::UniformObject));
			CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));
			CHECK(ValidateCompactBinary(MakeMemoryView(ReferenceData), ECbValidateMode::All) == ECbValidateError::None);
		};

		CheckUniformObject(
			[&](FCbWriter& W) { W.AddObject(ANSITEXTVIEW("A"), SourceObject); W.AddObject(ANSITEXTVIEW("B"), FCbObjectView(SourceObject)); W.AddObject(ANSITEXTVIEW("C"), SourceObject); },
			[&](FCbWriter& W) { W.AddObject(ANSITEXTVIEW("A"), FCbObjectView(SourceObject)); W.AddObject(ANSITEXTVIEW("B"), FCbObjectView(SourceObject)); W.AddObject(ANSITEXTVIEW("C"), FCbObjectView(SourceObject)); });
		CheckUniformObject(
			[&](FCbWriter& W) { W.AddArray(ANSITEXTVIEW("A"), SourceArray); W.AddArray(ANSITEXTVIEW("B"), SourceArray); W.AddArray(ANSITEXTVIEW("C"), FCbArrayView(SourceArray)); },
			[&](FCbWriter& W) { W.AddArray(ANSITEXTVIEW("A"), FCbArrayView(SourceArray)); W.AddArray(ANSITEXTVIEW("B"), FCbArrayView(SourceArray)); W.AddArray(ANSITEXTVIEW("C"), FCbArrayView(SourceArray)); });
		CheckUniformObject(
			[&](FCbWriter& W) { W.AddField(ANSITEXTVIEW("A"), SourceField); W.AddField(ANSITEXTVIEW("B"), SourceField); },
			[&](FCbWriter& W) { W.AddField(ANSITEXTVIEW("A"), FCbFieldView(SourceField)); W.AddField(ANSITEXTVIEW("B"), FCbFieldView(SourceField)); });
		CheckUniformObject(
			[&](FCbWriter& W) { W.AddBinary(ANSITEXTVIEW("A"), SourceBinary); W.AddBinary(ANSITEXTVIEW("B"), SourceBinary.GetView()); W.AddBinary(ANSITEXTVIEW("C"), SourceBinary); },
			[&](FCbWriter& W) { W.AddBinary(ANSITEXTVIEW("A"), SourceBinary.GetView()); W.AddBinary(ANSITEXTVIEW("B"), SourceBinary.GetView()); W.AddBinary(ANSITEXTVIEW("C"), SourceBinary.GetView()); });
	}

	// Test buffer reference release when followed by many non-buffer fixups across chunks, and when
	// stored inside TCbWriter's inline buffer across destruction.
	{
		bool bFreed = false;
		constexpr uint64 BufferSize = 2048;
		void* const Memory = FMemory::Malloc(BufferSize);
		FMemory::Memset(Memory, 0x2d, BufferSize);
		FSharedBuffer Buffer = FSharedBuffer::TakeOwnership(Memory, BufferSize,
			[&bFreed](void* Data, uint64) { bFreed = true; FMemory::Free(Data); });
		{
			TCbWriter<4096> Writer;
			Writer.BeginObject();
			Writer.AddBinary(ANSITEXTVIEW("Ref"), Buffer);
			for (int Outer = 0; Outer < 8; ++Outer)
			{
				TUtf8StringBuilder<16> Name;
				Name << "Arr" << Outer;
				Writer.BeginArray(Name);
				for (int Index = 0; Index < 200; ++Index)
				{
					Writer.AddInteger(Outer * 1000 + Index);
				}
				Writer.EndArray();
			}
			Writer.EndObject();
			Buffer.Reset();
			CHECK_FALSE(bFreed);
			FCbField Field = Writer.Save();
			CHECK(ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
		}
		CHECK(bFreed);
	}

	// Test buffer references inside a uniform array.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(2048, 17);
		FCbWriter Writer;
		Writer.BeginArray();
		Writer.AddBinary(Pattern);
		Writer.AddBinary(Pattern);
		Writer.AddBinary(Pattern);
		Writer.EndArray();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(Data[0] == uint8(ECbFieldType::UniformArray));
		CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
		{
			for (FCbFieldView Field : FCbFieldView(Data.GetData()).AsArrayView())
			{
				CHECK(Field.AsBinaryView().EqualBytes(Pattern.GetView()));
			}
		}
	}

	// Test a uniform array with runs of referenced and copied binary fields against one that
	// copies every field. Saving it tries to measure fewer fields in place after each field that
	// has a reference, and has to resume when the copied fields return.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(2048, 37);
		FCbWriter ReferenceWriter;
		FCbWriter CopyWriter;
		ReferenceWriter.BeginArray();
		CopyWriter.BeginArray();
		for (int Index = 0; Index < 120; ++Index)
		{
			const bool bReference = (Index / 20) % 2 == 1;
			ReferenceWriter.AddBinary(bReference ? Pattern : FSharedBuffer::MakeView(Pattern.GetView().Left(Index)));
			CopyWriter.AddBinary(bReference ? Pattern.GetView() : Pattern.GetView().Left(Index));
		}
		ReferenceWriter.EndArray();
		CopyWriter.EndArray();
		const TArray64<uint8> ReferenceData = CbWriterTest::SaveToArray(ReferenceWriter);
		const TArray64<uint8> CopyData = CbWriterTest::SaveToArray(CopyWriter);
		CHECK(MakeMemoryView(ReferenceData).EqualBytes(MakeMemoryView(CopyData)));
		CHECK(ValidateCompactBinary(MakeMemoryView(ReferenceData), ECbValidateMode::All) == ECbValidateError::None);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::SaveModes", "[ApplicationContextMask][SmokeFilter]")
{
	// Write content that includes size fixups, count fixups, removals, and buffer references.
	FCbWriter Writer;
	Writer.BeginObject();
	Writer.AddBinary(ANSITEXTVIEW("Reference"), CbWriterTest::MakePatternBuffer(1024, 19));
	Writer.BeginArray(ANSITEXTVIEW("Uniform"));
	for (int Index = 0; Index < 200; ++Index)
	{
		Writer.AddInteger(Index);
	}
	Writer.EndArray();
	Writer.AddString(ANSITEXTVIEW("String"), FString::ChrN(300, TEXT('.')));
	Writer.EndObject();

	const TArray64<uint8> BufferData = CbWriterTest::SaveToArray(Writer);

	FCbFieldIterator OwnedField = Writer.Save();
	CHECK(OwnedField.GetOuterBuffer().GetView().EqualBytes(MakeMemoryView(BufferData)));

	FBufferArchive Archive;
	Writer.Save(Archive);
	CHECK(MakeMemoryView(Archive).EqualBytes(MakeMemoryView(BufferData)));

	CHECK(ValidateCompactBinary(OwnedField.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::IncrementalSaveSize", "[ApplicationContextMask][SmokeFilter]")
{
	// Test that the save size between complete top-level fields equals the size of the fields
	// that have been written, by comparing against a prefix of the final saved output. This is
	// relied upon by callers that pack messages into size-limited packets.
	FCbWriter PrefixWriter;
	const auto AddFirstField = [](FCbWriter& Writer)
	{
		Writer.BeginObject();
		Writer.BeginArray(ANSITEXTVIEW("Uniform"));
		for (int Index = 0; Index < 200; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.EndArray();
		Writer.EndObject();
	};
	const auto AddSecondField = [](FCbWriter& Writer)
	{
		Writer.AddBinary(CbWriterTest::MakePatternBuffer(2048, 23));
	};

	FCbWriter Writer;
	AddFirstField(Writer);
	const uint64 SizeAfterFirstField = Writer.GetSaveSize();
	AddSecondField(Writer);
	const uint64 SizeAfterSecondField = Writer.GetSaveSize();
	AddFirstField(PrefixWriter);
	CHECK(SizeAfterFirstField == PrefixWriter.GetSaveSize());

	const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
	const TArray64<uint8> PrefixData = CbWriterTest::SaveToArray(PrefixWriter);
	CHECK(SizeAfterSecondField == uint64(Data.Num()));
	CHECK(MakeMemoryView(Data).Left(PrefixData.Num()).EqualBytes(MakeMemoryView(PrefixData)));
	CHECK(ValidateCompactBinaryRange(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::ResetAndReuse", "[ApplicationContextMask][SmokeFilter]")
{
	FCbWriter Writer;

	// Test that fields can be added and saved again after saving.
	{
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("A"), 1);
		Writer.EndObject();
		const TArray64<uint8> FirstData = CbWriterTest::SaveToArray(Writer);
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("B"), 2);
		Writer.EndObject();
		const TArray64<uint8> SecondData = CbWriterTest::SaveToArray(Writer);
		CHECK(MakeMemoryView(SecondData).Left(FirstData.Num()).EqualBytes(MakeMemoryView(FirstData)));
		CHECK(ValidateCompactBinaryRange(MakeMemoryView(SecondData), ECbValidateMode::All) == ECbValidateError::None);
	}

	// Test that a writer that spilled into many chunks produces valid output after Reset.
	{
		Writer.Reset();
		Writer.BeginArray();
		for (int Index = 0; Index < 10000; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.EndArray();
		FCbField LargeField = Writer.Save();
		CHECK(ValidateCompactBinary(LargeField.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);

		Writer.Reset();
		Writer.BeginObject();
		Writer.AddInteger(ANSITEXTVIEW("Small"), 1);
		Writer.EndObject();
		FCbField SmallField = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(SmallField.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(SmallField.AsObjectView()[ANSITEXTVIEW("Small")].AsInt32() == 1);
		}

		// Grow into the retained chunks again after the small write.
		Writer.Reset();
		Writer.BeginArray();
		for (int Index = 0; Index < 20000; ++Index)
		{
			Writer.AddInteger(Index * 3);
		}
		Writer.EndArray();
		FCbField SecondLargeField = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(SecondLargeField.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(SecondLargeField.AsArrayView().Num() == uint64(20000));
		}
	}

	// Test that Reset in the middle of writing produces a writer that can be reused.
	{
		Writer.Reset();
		Writer.BeginObject();
		Writer.BeginArray(ANSITEXTVIEW("Abandoned"));
		Writer.AddInteger(1);
		Writer.AddInteger(2);
		Writer.Reset();
		Writer.AddNull();
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			CHECK(Field.IsNull());
		}
	}

	// Test that a contiguous write larger than the next retained chunk splices a chunk in order
	// after Reset, and that a subsequent Reset reuses the spliced chain.
	{
		TCbWriter<64> SpliceWriter;
		SpliceWriter.BeginArray();
		for (int Index = 0; Index < 300; ++Index)
		{
			SpliceWriter.AddInteger(Index);
		}
		SpliceWriter.EndArray();
		CHECK(ValidateCompactBinary(SpliceWriter.Save().GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);

		const FString WideValue = FString::ChrN(4096, TEXT('W'));
		TArray<UTF8CHAR> LongNameBytes;
		LongNameBytes.Init(UTF8CHAR('K'), 2500);
		const FUtf8StringView LongName(LongNameBytes.GetData(), LongNameBytes.Num());

		for (int Pass = 0; Pass < 2; ++Pass)
		{
			SpliceWriter.Reset();
			SpliceWriter.BeginObject();
			SpliceWriter.AddString(LongName, WideValue);
			SpliceWriter.AddInteger(ANSITEXTVIEW("Tail"), Pass);
			SpliceWriter.EndObject();
			FCbField Field = SpliceWriter.Save();
			CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
			{
				CHECK(Field.AsObjectView()[LongName].AsString().Len() == 4096);
				CHECK(Field.AsObjectView()[ANSITEXTVIEW("Tail")].AsInt32() == Pass);
			}
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::DeepNesting", "[ApplicationContextMask][SmokeFilter]")
{
	// Test deeply nested single-element arrays, which cascade size expansion up the stack as the
	// inner sizes cross the one-byte and two-byte size encoding boundaries.
	{
		const FSharedBuffer Pattern = CbWriterTest::MakePatternBuffer(16000, 29);
		FCbWriter Writer;
		constexpr int Depth = 200;
		for (int Index = 0; Index < Depth; ++Index)
		{
			Writer.BeginArray();
		}
		Writer.AddBinary(Pattern.GetView());
		for (int Index = 0; Index < Depth; ++Index)
		{
			Writer.EndArray();
		}
		FCbField Field = Writer.Save();
		CHECKED_IF((ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None))
		{
			FCbFieldView Value = Field;
			for (int Index = 0; Index < Depth; ++Index)
			{
				Value = *Value.AsArrayView().CreateViewIterator();
			}
			CHECK(Value.AsBinaryView().EqualBytes(Pattern.GetView()));
		}
	}

	// Test alternating objects and arrays.
	{
		FCbWriter Writer;
		constexpr int Depth = 50;
		Writer.BeginObject();
		for (int Index = 0; Index < Depth; ++Index)
		{
			Writer.BeginArray(ANSITEXTVIEW("A"));
			Writer.AddInteger(Index);
			Writer.BeginObject();
		}
		Writer.AddNull(ANSITEXTVIEW("Leaf"));
		for (int Index = 0; Index < Depth; ++Index)
		{
			Writer.EndObject();
			Writer.EndArray();
		}
		Writer.EndObject();
		FCbField Field = Writer.Save();
		CHECK(ValidateCompactBinary(Field.GetOuterBuffer(), ECbValidateMode::All) == ECbValidateError::None);
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::ContainerChunkBoundaries", "[ApplicationContextMask][SmokeFilter]")
{
	// Shift the objects and arrays across every position relative to the end of the small chunks,
	// which places their type bytes, names, and reserved size and count bytes at each boundary and
	// makes the outer containers span chunks. The nesting is deeper than the inline states.
	TArray<UTF8CHAR> LongNameBytes;
	LongNameBytes.Init(UTF8CHAR('L'), 130);
	const FUtf8StringView LongName(LongNameBytes.GetData(), LongNameBytes.Num());
	const auto WriteContainers = [LongName](FCbWriter& Writer, const int32 Shift)
	{
		Writer.BeginObject();
		Writer.AddString(ANSITEXTVIEW("Pad"), FString::ChrN(Shift, TEXT('.')));
		Writer.BeginArray(ANSITEXTVIEW("Array"));
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Writer.BeginObject();
			Writer.BeginObject(ANSITEXTVIEW("Inner"));
			Writer.BeginArray(ANSITEXTVIEW("Deep"));
			Writer.AddInteger(Index);
			Writer.EndArray();
			Writer.EndObject();
			Writer.BeginArray(LongName);
			Writer.AddInteger(Index);
			Writer.EndArray();
			Writer.EndObject();
		}
		Writer.BeginArray();
		Writer.EndArray();
		Writer.EndArray();
		Writer.BeginObject(LongName);
		Writer.AddBool(ANSITEXTVIEW("Leaf"), true);
		Writer.EndObject();
		Writer.EndObject();
	};

	for (int32 Shift = 0; Shift < 96; ++Shift)
	{
		TCbWriter<64> SmallWriter;
		WriteContainers(SmallWriter, Shift);
		FCbWriter LargeWriter;
		WriteContainers(LargeWriter, Shift);
		const TArray64<uint8> Small = CbWriterTest::SaveToArray(SmallWriter);
		const TArray64<uint8> Large = CbWriterTest::SaveToArray(LargeWriter);
		CHECK(ValidateCompactBinary(MakeMemoryView(Large), ECbValidateMode::All) == ECbValidateError::None);
		if (!MakeMemoryView(Small).EqualBytes(MakeMemoryView(Large)))
		{
			FAIL_CHECK("Output differs at shift " << Shift);
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::NameEncodingBoundaries", "[ApplicationContextMask][SmokeFilter]")
{
	for (const int32 NameLen : {1, 8, 126, 127, 128, 129, 16383, 16384})
	{
		TArray<UTF8CHAR> NameBytes;
		NameBytes.Init(UTF8CHAR('N'), NameLen);
		const FUtf8StringView Name(NameBytes.GetData(), NameLen);
		TCbWriter<64> Writer;
		Writer.BeginObject();
		Writer.AddInteger(Name, -1);
		Writer.EndObject();

		// Save into an exact-size, unaligned view with guard bytes on either side.
		TArray64<uint8> Guarded;
		Guarded.Init(0xcd, int64(Writer.GetSaveSize()) + 2);
		const FMutableMemoryView Output = MakeMemoryView(Guarded.GetData() + 1, Writer.GetSaveSize());
		Writer.Save(Output);
		CHECK(Guarded[0] == 0xcd);
		CHECK(Guarded.Last() == 0xcd);
		CHECK(ValidateCompactBinary(Output, ECbValidateMode::All) == ECbValidateError::None);
		CHECK(FCbFieldView(Output.GetData()).AsObjectView()[Name].AsInt32() == -1);

		TCbWriter<64> SeparateNameWriter;
		SeparateNameWriter.BeginObject();
		SeparateNameWriter.SetName(Name);
		SeparateNameWriter.AddInteger(-1);
		SeparateNameWriter.EndObject();
		CHECK(MakeMemoryView(CbWriterTest::SaveToArray(SeparateNameWriter)).EqualBytes(Output));
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::FixedUniformSaveBoundaries", "[ApplicationContextMask][SmokeFilter]")
{
	for (const int32 Count : {2, 3, 7, 31, 127, 128})
	{
		const auto Test = [Count](auto AddValue, auto CheckValue)
		{
			TCbWriter<64> Writer;
			Writer.BeginArray();
			for (int32 Index = 0; Index < Count; ++Index)
			{
				AddValue(Writer);
			}
			Writer.EndArray();
			TArray64<uint8> Guarded;
			Guarded.Init(0xcd, int64(Writer.GetSaveSize()) + 2);
			const FMutableMemoryView Output = MakeMemoryView(Guarded.GetData() + 1, Writer.GetSaveSize());
			Writer.Save(Output);
			CHECK(Guarded[0] == 0xcd);
			CHECK(Guarded.Last() == 0xcd);
			CHECK(ValidateCompactBinary(Output, ECbValidateMode::All) == ECbValidateError::None);
			const FCbArrayView Array = FCbFieldView(Output.GetData()).AsArrayView();
			CHECK(Array.Num() == uint64(Count));
			for (FCbFieldView Field : Array)
			{
				CheckValue(Field);
			}
			FBufferArchive Archive;
			Writer.Save(Archive);
			CHECK(MakeMemoryView(Archive).EqualBytes(Output));
		};
		const FCbObjectId ObjectId(FCbObjectId::ByteArray{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
		Test([&](FCbWriter& Writer) { Writer.AddObjectId(ObjectId); },
			[&](FCbFieldView Field) { CHECK(Field.AsObjectId() == ObjectId); });
		const FGuid Uuid(1, 2, 3, 4);
		Test([&](FCbWriter& Writer) { Writer.AddUuid(Uuid); },
			[&](FCbFieldView Field) { CHECK(Field.AsUuid() == Uuid); });
		const FIoHash Hash(FIoHash::ByteArray{1, 2, 3, 4});
		Test([&](FCbWriter& Writer) { Writer.AddHash(Hash); },
			[&](FCbFieldView Field) { CHECK(Field.AsHash() == Hash); });
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::SmallInlineBuffers", "[ApplicationContextMask][SmokeFilter]")
{
	// Test TCbWriter with zero, below-minimum, and exact-minimum external buffer sizes.
	const auto TestInlineWriter = [](auto& Writer)
	{
		Writer.BeginObject();
		Writer.BeginArray(ANSITEXTVIEW("Nums"));
		for (int Index = 0; Index < 140; ++Index)
		{
			Writer.AddInteger(Index);
		}
		Writer.EndArray();
		Writer.AddString(ANSITEXTVIEW("Empty"), FUtf8StringView());
		Writer.AddBinary(ANSITEXTVIEW("EmptyBin"), nullptr, 0);
		Writer.EndObject();
		const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
		CHECK(ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None);
		FBufferArchive Archive;
		Writer.Save(Archive);
		CHECK(MakeMemoryView(Archive).EqualBytes(MakeMemoryView(Data)));
		const FCbObjectView Object = FCbFieldView(Data.GetData()).AsObjectView();
		CHECK(Object[ANSITEXTVIEW("Nums")].AsArrayView().Num() == uint64(140));
		CHECK(Object[ANSITEXTVIEW("Empty")].AsString().IsEmpty());
		CHECK(Object[ANSITEXTVIEW("EmptyBin")].AsBinaryView().IsEmpty());
	};

	TCbWriter<0> Writer0;
	TestInlineWriter(Writer0);

	TCbWriter<16> Writer16;
	TestInlineWriter(Writer16);

	TCbWriter<40> Writer40;
	TestInlineWriter(Writer40);
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE("System::Core::Serialization::CbWriter::UniformCustomAndNegative", "[ApplicationContextMask][SmokeFilter]")
{
	const uint8 PayloadBytes[] = { 1, 2, 3, 4, 5 };
	const FMemoryView Payload = MakeMemoryView(PayloadBytes);

	// Test small (in-place type removal) and large (save-time type removal) uniform containers for
	// CustomById, CustomByName, and IntegerNegative, including archive save equivalence.
	for (const int32 Count : {4, 200})
	{
		const auto CheckRoundTrip = [Count](const FCbWriter& Writer, const ECbFieldType ExpectedContainer, auto CheckElement)
		{
			const TArray64<uint8> Data = CbWriterTest::SaveToArray(Writer);
			CHECK(Data[0] == uint8(ExpectedContainer));
			CHECKED_IF((ValidateCompactBinary(MakeMemoryView(Data), ECbValidateMode::All) == ECbValidateError::None))
			{
				FBufferArchive Archive;
				Writer.Save(Archive);
				CHECK(MakeMemoryView(Archive).EqualBytes(MakeMemoryView(Data)));
				int32 Index = 0;
				const FCbFieldView Root(Data.GetData());
				for (FCbFieldView Field : Root)
				{
					CheckElement(Field, Index++);
				}
				CHECK(Index == Count);
			}
		};

		{
			TCbWriter<64> Writer;
			Writer.BeginArray();
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Writer.AddCustom(uint64(100 + Index), Payload);
			}
			Writer.EndArray();
			CheckRoundTrip(Writer, ECbFieldType::UniformArray, [Payload](FCbFieldView Field, int32 Index)
			{
				CHECK(Field.AsCustom(uint64(100 + Index)).EqualBytes(Payload));
			});
		}

		{
			TCbWriter<64> Writer;
			Writer.BeginArray();
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Writer.AddCustom(ANSITEXTVIEW("CustomType"), Payload);
			}
			Writer.EndArray();
			CheckRoundTrip(Writer, ECbFieldType::UniformArray, [Payload](FCbFieldView Field, int32)
			{
				CHECK(Field.AsCustom(ANSITEXTVIEW("CustomType")).EqualBytes(Payload));
			});
		}

		{
			TCbWriter<64> Writer;
			Writer.BeginArray();
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Writer.AddInteger(-int64(1) - (int64(1) << (Index % 62)));
			}
			Writer.EndArray();
			CheckRoundTrip(Writer, ECbFieldType::UniformArray, [](FCbFieldView Field, int32 Index)
			{
				CHECK(Field.AsInt64() == -int64(1) - (int64(1) << (Index % 62)));
			});
		}

		{
			TCbWriter<64> Writer;
			Writer.BeginObject();
			for (int32 Index = 0; Index < Count; ++Index)
			{
				TUtf8StringBuilder<16> Name;
				Name << "N" << Index;
				Writer.AddInteger(Name, -1 - Index * 17);
			}
			Writer.EndObject();
			CheckRoundTrip(Writer, ECbFieldType::UniformObject, [](FCbFieldView Field, int32 Index)
			{
				CHECK(Field.AsInt32() == -1 - Index * 17);
			});
		}
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

#endif // WITH_LOW_LEVEL_TESTS
