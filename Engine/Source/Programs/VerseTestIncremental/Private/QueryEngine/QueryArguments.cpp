// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "QueryEngine/QueryArguments.h"

#include "HAL/UnrealMemory.h"
#include "uLang/Common/Text/UTF8StringView.h"

FQueryArgumentWriter::FQueryArgumentWriter(TArray64<uint8>& InBytes)
	: Bytes(InBytes)
{
}

void FQueryArgumentWriter::Write(const void* Data, uint64 Size)
{
	Bytes.Append(static_cast<const uint8*>(Data), static_cast<int64>(Size));
}

void FQueryArgumentWriter::WriteSized(const void* Data, uint64 Size)
{
	Write(&Size, sizeof(Size));
	Write(Data, Size);
}

FQueryArgumentReader::FQueryArgumentReader(FMemoryView InBytes)
	: Remaining(InBytes)
{
}

void FQueryArgumentReader::Read(void* OutData, uint64 Size)
{
	check(Remaining.GetSize() >= Size);
	FMemory::Memcpy(OutData, Remaining.GetData(), Size);
	Remaining += Size;
}

FMemoryView FQueryArgumentReader::ReadSized()
{
	uint64 Size = 0;
	Read(&Size, sizeof(Size));
	check(Remaining.GetSize() >= Size);

	const FMemoryView Sized = Remaining.Left(Size);
	Remaining += Size;
	return Sized;
}

void TQueryArgumentPacker<uLang::CUTF8String>::Pack(FQueryArgumentWriter& Writer, const uLang::CUTF8String& Value)
{
	Writer.WriteSized(Value.AsCString(), static_cast<uint64>(Value.ByteLen()));
}

void TQueryArgumentPacker<uLang::CUTF8String>::Unpack(FQueryArgumentReader& Reader, uLang::CUTF8String& OutValue)
{
	const FMemoryView Text = Reader.ReadSized();
	OutValue = uLang::CUTF8String(uLang::CUTF8StringView(static_cast<const char*>(Text.GetData()), static_cast<size_t>(Text.GetSize())));
}
