// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IO/IoChunkId.h"
#include "IO/PackageId.h"
#include "IO/IoContainerId.h"
#include "Hash/Blake3.h"
#include "IO/IoDispatcher.h"
#include "IO/IoDispatcherInternal.h"
#include "Memory/MemoryView.h"
#include "Misc/StringBuilder.h"
#include "Serialization/Archive.h"
#include "Serialization/CompactBinaryWriter.h"
#include "String/HexToBytes.h"

FString LexToString(const EIoChunkType Type)
{
	const TCHAR* Strings[] = {
		TEXT("Invalid"),
		TEXT("ExportBundleData"),
		TEXT("BulkData"),
		TEXT("OptionalBulkData"),
		TEXT("MemoryMappedBulkData"),
		TEXT("ScriptObjects"),
		TEXT("ContainerHeader"),
		TEXT("ExternalFile"),
		TEXT("ShaderCodeLibrary"),
		TEXT("ShaderCode"),
		TEXT("PackageStoreEntry"),
		TEXT("DerivedData"),
		TEXT("EditorDerivedData"),
		TEXT("PackageResource"),
		TEXT("PrecompiledShaderCache"),
	};
	static_assert(UE_ARRAY_COUNT(Strings) == (SIZE_T)EIoChunkType::MAX);
	
	const uint8 Index = (uint8)Type;
	if (Index < UE_ARRAY_COUNT(Strings))
	{
		return Strings[Index];
	}
	else
	{
		return Strings[0]; // return Invalid
	}
}

FString LexToString(const FIoChunkId& Id)
{
	FString Output;
	Id.ToString(Output);
	return Output;
}

void FIoChunkId::ToString(FString& Output) const
{
	Output.Reset();
	TArray<TCHAR, FString::AllocatorType>& CharArray = Output.GetCharArray();
	CharArray.AddUninitialized(sizeof(FIoChunkId) * 2 + 1);
	UE::String::BytesToHexLower(Id, CharArray.GetData());
	CharArray.Last() = TCHAR('\0');
}

FIoChunkId FIoChunkId::FromHex(FStringView Hex)
{
	if (Hex.Len() == sizeof(FIoChunkId) * 2)
	{
		FIoChunkId ChunkId;
		UE::String::HexToBytes(Hex, ChunkId.Id);
		return ChunkId;
	}

	return InvalidChunkId;
}

FArchive& operator<<(FArchive& Ar, FIoChunkId& ChunkId)
{
	Ar.Serialize(&ChunkId.Id, sizeof FIoChunkId::Id);
	return Ar;
}

FCbWriter& operator<<(FCbWriter& Writer, const FIoChunkId& ChunkId)
{
	Writer.AddObjectId(FCbObjectId(MakeMemoryView(&ChunkId.Id, sizeof FIoChunkId::Id)));
	return Writer;
}

bool LoadFromCompactBinary(FCbFieldView Field, FIoChunkId& OutChunkId)
{
	FCbObjectId ObjectId = Field.AsObjectId();
	OutChunkId.Set(ObjectId.GetView());
	return !Field.HasError();
}

void SerializeForLog(FCbWriter& Writer, const FIoChunkId& ChunkId)
{
	TUtf8StringBuilder<256> Sb;
	FUtf8StringView ContainerName;
	FUtf8StringView Filename;

	/** Programs and early startup can log a chunk id before the IoDispatcher exists. */
	if (FIoDispatcher::IsInitialized())
	{
		Filename = FIoDispatcherInternal::GetFilename(ChunkId, Sb, ContainerName);
	}

	Writer.BeginObject();
	Writer.AddString(ANSITEXTVIEW("$type"), ANSITEXTVIEW("FIoChunkId"));
	if (Filename.IsEmpty())
	{
		Writer.AddString(ANSITEXTVIEW("$format"), TEXT("{ChunkId}"));
	}
	else
	{
		Writer.AddString(ANSITEXTVIEW("$format"), TEXT("({Filename}:{ContainerName}:{ChunkId})"));
		Writer.AddString(ANSITEXTVIEW("Filename"), Filename);
		Writer.AddString(ANSITEXTVIEW("ContainerName"), ContainerName);
	}
	Writer.AddString(ANSITEXTVIEW("ChunkId"), LexToString(ChunkId));
	Writer.EndObject();
}

FIoChunkId CreatePackageDataChunkId(const FPackageId& PackageId)
{
	return CreateIoChunkId(PackageId.Value(), 0, EIoChunkType::ExportBundleData);
}

FPackageId GetIoChunkPackageId(const FIoChunkId& ChunkId)
{
	uint64 Value = 0;
	FMemory::Memcpy(&Value, ChunkId.GetData() + UE::IoChunkId::Private::ChunkIdOffset, sizeof(Value));
	return FPackageId::FromValue(Value);
}

namespace UE::IoChunkId::Private
{

// A derived data chunk ID stores its flags in the top bits of the 24 bits that follow the package ID, above the index.
static constexpr int32 DerivedDataIndexBits = 22;
static constexpr uint32 DerivedDataIndexMask = (1 << DerivedDataIndexBits) - 1;

} // UE::IoChunkId::Private

FIoChunkId CreateDerivedDataChunkId(const FPackageId& PackageId, const int32 DataIndex, const EIoDerivedDataChunkFlags Flags)
{
	using namespace UE::IoChunkId::Private;

	checkf(DataIndex >= 0 && uint32(DataIndex) <= DerivedDataIndexMask,
		TEXT("Derived data index %d is out of range for package 0x%" UINT64_x_FMT "."), DataIndex, PackageId.Value());
	const uint32 IndexAndFlags = uint32(DataIndex) | (uint32(Flags) << DerivedDataIndexBits);

	uint8 Data[IdSize] = { 0 };
	const uint64 PackageIdValue = PackageId.Value();
	FMemory::Memcpy(&Data[ChunkIdOffset], &PackageIdValue, sizeof(PackageIdValue));
	Data[ChunkIndexOffset] = uint8(IndexAndFlags >> 16);
	Data[ChunkIndexOffset + 1] = uint8(IndexAndFlags >> 8);
	Data[ChunkGroupOffset] = uint8(IndexAndFlags);
	Data[ChunkTypeOffset] = static_cast<uint8>(EIoChunkType::DerivedData);

	FIoChunkId ChunkId;
	ChunkId.Set(Data, IdSize);
	return ChunkId;
}

bool IsOptionalIoChunkId(const FIoChunkId& ChunkId)
{
	using namespace UE::IoChunkId::Private;

	switch (ChunkId.GetChunkType())
	{
	case EIoChunkType::OptionalBulkData:
		return true;
	case EIoChunkType::DerivedData:
	{
		const uint8 Flags = uint8(ChunkId.GetData()[ChunkIndexOffset] >> (DerivedDataIndexBits - 16));
		return EnumHasAnyFlags(EIoDerivedDataChunkFlags(Flags), EIoDerivedDataChunkFlags::Optional);
	}
	default:
		return false;
	}
}

FIoChunkId CreateExternalFileChunkId(const FStringView Filename)
{
	check(Filename.Len() > 0);

	TArray<TCHAR, TInlineAllocator<FName::StringBufferSize>> Buffer;
	Buffer.SetNum(Filename.Len());

	for (int32 Idx = 0, Len = Filename.Len(); Idx < Len; Idx++)
	{
		TCHAR Char = TChar<TCHAR>::ToLower(Filename[Idx]);
		if (Char == TEXT('\\'))
		{
			Char = TEXT('/');
		}

		Buffer[Idx] = Char;
	}

	const FBlake3Hash Hash = FBlake3::HashBuffer(FMemoryView(Buffer.GetData(), Buffer.Num() * Buffer.GetTypeSize()));

	uint8 Id[12] = {0};
	FMemory::Memcpy(Id, Hash.GetBytes(), 11);
	Id[11] = uint8(EIoChunkType::ExternalFile);

	FIoChunkId ChunkId;
	ChunkId.Set(Id, sizeof(Id));

	return ChunkId;
}

FIoChunkId CreateContainerHeaderChunkId(const FIoContainerId& ContainerId)
{
	return CreateIoChunkId(ContainerId.Value(), 0, EIoChunkType::ContainerHeader);
}
