// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Serialization/CompactBinaryWriter.h"

#include "Algo/Sort.h"
#include "AutoRTFM.h"
#include "Containers/AnsiString.h"
#include "Containers/ArrayView.h"
#include "Containers/Utf8String.h"
#include "HAL/PlatformString.h"
#include "HAL/UnrealMemory.h"
#include "IO/IoHash.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Memory/CompositeBuffer.h"
#include "Memory/SharedBuffer.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ByteSwap.h"
#include "Misc/DateTime.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Serialization/Archive.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Serialization/VarInt.h"
#include "Templates/AlignmentTemplates.h"
#include "UObject/NameTypes.h"

/** The capacity of the first allocated chunk when no initial size has been provided. */
static constexpr uint32 GCbWriterDefaultChunkCapacity = 1024;
/** The maximum capacity to allocate for a chunk, except to satisfy a larger contiguous write. */
static constexpr uint32 GCbWriterMaxChunkCapacity = 256 * 1024;
/** The minimum capacity for an external buffer to be used as a chunk instead of being ignored. */
static constexpr uint32 GCbWriterMinExternalChunkCapacity = 16;
/** The minimum size of an owned buffer to store as a reference instead of copying its contents.
	A reference costs a fixup, a reference count, and a separate copy on save, which is more than
	the cost of copying a smaller buffer into the chunk. A buffer of any size is copied in a closed
	transaction because the reference count of a buffer is not yet transactionally safe. */
static constexpr uint64 GCbWriterMinSizeToReferenceBuffer = 1024;
/** The minimum average segment size of an owned composite buffer to store as references instead of
	copying its contents. Each additional segment costs a reference count and a separate copy on
	save without adding another fixup, such that a lower per-segment threshold still breaks even. */
static constexpr uint64 GCbWriterMinAverageSegmentSizeToReferenceBuffer = 512;
/** The maximum stored size of a uniform object or array to remove the field types from when it
	ends instead of on save. The size of one this small fits in its reserved byte. It has no
	fixup and the object or array that it is a field of can measure it in place. */
static constexpr uint64 GCbWriterMaxSizeToRemoveFieldTypesOnEnd = 127;
/** The maximum stored size of the fields of an object or array to move when it ends, to make room
	for a size or field count that does not fit in its reserved byte, instead of leaving it to a
	fixup. Moving this few bytes costs less than the fixup does on save, and leaves nothing to fix
	up on save for an object or array with no other fixup. Larger fields are not moved because
	every object or array that they are nested within can move them again. */
static constexpr uint64 GCbWriterMaxSizeToMoveFieldsOnEnd = 2048;

namespace UE::CompactBinary::Private
{

enum class ECbWriterStateFlags : uint8
{
	None = 0,
	/** Whether a name has been written for the current field. */
	Name = 1 << 0,
	/** Whether this state is in the process of writing a field. */
	Field = 1 << 1,
	/** Whether this state is for array fields. */
	Array = 1 << 2,
	/** Whether this state is for object fields. */
	Object = 1 << 3,
};

ENUM_CLASS_FLAGS(ECbWriterStateFlags);

/** A chunk of storage in which data grows forward from the start and fixups grow backward from the end. */
struct FCbWriterChunk
{
	FCbWriterChunk* NextChunk;
	/** The size of the chunk in bytes, including this header. */
	uint32 ChunkSize;
	/** The size of the data stored at the start of the chunk. */
	uint32 DataSize;
	/** The size of the encoded fixup records stored at the end of the chunk. */
	uint32 FixupSize;
	/** Whether the memory for this chunk is externally owned, such as the buffer in TCbWriter. */
	bool bExternalMemory;

	inline uint8* GetData() { return reinterpret_cast<uint8*>(this) + sizeof(FCbWriterChunk); }
	inline const uint8* GetData() const { return reinterpret_cast<const uint8*>(this) + sizeof(FCbWriterChunk); }
	inline uint8* GetEnd() { return reinterpret_cast<uint8*>(this) + ChunkSize; }
	inline const uint8* GetEnd() const { return reinterpret_cast<const uint8*>(this) + ChunkSize; }
	inline uint32 GetCapacity() const { return ChunkSize - sizeof(FCbWriterChunk); }
};

/**
 * The type of a fixup, stored in the low bits of the head of its encoded record.
 *
 * A fixup is encoded as two variable-length integers, each stored with its length-encoding first
 * byte last, such that records decode in the order they were appended by reading backwards from
 * the end of each chunk. The head stores the type in its low bits and the ZigZag-encoded delta
 * from the offset of the previous fixup in its high bits, and is preceded by the value.
 */
enum class ECbWriterFixupType : uint8
{
	/** The value holds the bits of a VarUInt above its low byte, which is stored at the offset. On
		save, the reserved byte at the offset is replaced by a VarUInt encoding of the value. */
	WriteValue = 0,
	/** The value holds the count of buffer references stored at the offset, to copy on save. */
	CopyBuffers = 1,
	/** The value holds the count of field type bytes to remove from the uniform object or uniform
		array whose first field is at the offset. The first field keeps its type byte, which acts
		as the field type of the container, and the type byte of every later field is removed as
		the fields are copied on save. */
	RemoveUniformTypes = 2,
};

/** The number of low bits of a fixup head that store ECbWriterFixupType. */
static constexpr uint32 GCbWriterFixupTypeBits = 2;

/** A fixup that has been decoded from its stored representation. */
struct FCbWriterFixup
{
	/** The data offset that the fixup applies to. */
	uint64 Offset;
	/** The value bits for WriteValue, the buffer count for CopyBuffers, or the count of field
		type bytes to remove for RemoveUniformTypes. */
	uint64 Value;
	ECbWriterFixupType Type;
};

using FCbWriterFixupArray = TArray<FCbWriterFixup, TInlineAllocator<16>>;

/** The state of removing the field type bytes from a uniform object or array while saving. */
struct FCbWriterUniformStrip
{
	/** The count of field type bytes that remain to be removed. */
	uint64 RemainingRemovals;
	/** The saved offset at which the field being copied ends and the type byte of the field after
		it is removed, or MAX_uint64 while waiting on bEndsAfterBufferCopy. */
	uint64 TargetSavedOffset;
	/** The size of every field when the type has a fixed size and no name, otherwise 0. */
	uint32 ConstantFieldSize;
	/** The type of every field of the container, read from the first field. */
	ECbFieldType UniformType;
	/** Whether the fields are unnamed integers, whose size is measured from their first byte. */
	bool bUnnamedVarUInt;
	/** Whether the field being copied is stored as buffer references and ends when its buffers
		have been copied, because it has no data to measure its end from. */
	bool bEndsAfterBufferCopy;
	/** The count of fields to begin without trying to measure them in place. */
	uint8 InPlaceSkipCount;
	/** The value of InPlaceSkipCount that was set by the last field that failed to measure in place. */
	uint8 InPlaceBackoff;
};

/**
 * The chunks of a writer, for the functions that read them.
 *
 * The last chunk stores its sizes only once it stops being the last chunk.
 * Appending touches nothing but the cursors.
 * Reading the sizes through this view keeps saving free of side effects.
 */
struct FCbWriterChunks
{
	FCbWriterChunk* First;
	FCbWriterChunk* Last;
	const uint8* DataCursor;
	const uint8* FixupCursor;

	inline uint32 GetDataSize(const FCbWriterChunk* const Chunk) const
	{
		return Chunk == Last ? uint32(DataCursor - Chunk->GetData()) : Chunk->DataSize;
	}

	inline uint32 GetFixupSize(const FCbWriterChunk* const Chunk) const
	{
		return Chunk == Last ? uint32(Chunk->GetEnd() - FixupCursor) : Chunk->FixupSize;
	}
};

/** The size of the value of a field of the base type (no flags) when it is fixed, otherwise 0. */
static constexpr uint32 GetFixedUniformValueSize(const ECbFieldType Type)
{
	switch (Type)
	{
	case ECbFieldType::Float32:
		return sizeof(uint32);
	case ECbFieldType::Float64:
	case ECbFieldType::DateTime:
	case ECbFieldType::TimeSpan:
		return sizeof(uint64);
	case ECbFieldType::ObjectId:
		return sizeof(FCbObjectId);
	case ECbFieldType::Uuid:
		return 4 * sizeof(uint32);
	case ECbFieldType::Hash:
	case ECbFieldType::ObjectAttachment:
	case ECbFieldType::BinaryAttachment:
		return sizeof(FIoHash::ByteArray);
	default:
		return 0;
	}
}

/**
 * Read a variable-length integer stored with its first byte at Pos-1, and move Pos to its start.
 *
 * The first byte, which encodes the length, is stored last such that records decode by reading
 * backward from the end of a chunk. The remaining bytes stay in their forward big endian order,
 * which allows one unaligned load in place of a byte-reversal loop. The load can touch up to 8
 * bytes below the integer, which is always within the chunk because sizeof(FChunk) bytes precede
 * any fixup byte.
 */
static inline uint64 ReadBackwardVarUInt(const uint8*& Pos)
{
	// Most records encode to one byte.
	const uint8 FirstByte = Pos[-1];
	if (FirstByte < 0x80)
	{
		--Pos;
		return FirstByte;
	}

	const uint32 ByteCount = MeasureVarUInt(&FirstByte);
	Pos -= ByteCount;
	uint64 Payload;
	FMemory::Memcpy(&Payload, Pos + ByteCount - 9, sizeof(Payload));
	Payload = NETWORK_ORDER64(Payload) & (MAX_uint64 >> (72 - 8 * ByteCount));
	return Payload | (uint64(FirstByte & uint8(0xff >> ByteCount)) << ((8 * ByteCount - 8) & 63));
}

/**
 * Write a variable-length integer ending at OutEnd, with its first byte at OutEnd-1 and the
 * remaining bytes in their forward big endian order, to be read by ReadBackwardVarUInt.
 *
 * The store can touch up to 8 bytes below the bytes that the integer occupies, which the caller
 * must have free.
 */
static inline uint32 WriteBackwardVarUInt(const uint64 Value, uint8* const OutEnd)
{
	const uint32 ByteCount = MeasureVarUInt(Value);
	if (ByteCount <= 8)
	{
		const uint8 FirstByte = uint8(0xff << (9 - ByteCount)) | uint8(Value >> ((8 * ByteCount - 8) & 63));
		const uint64 Encoded = NETWORK_ORDER64((Value << 8) | FirstByte);
		FMemory::Memcpy(OutEnd - 8, &Encoded, sizeof(Encoded));
	}
	else
	{
		OutEnd[-1] = 0xff;
		const uint64 Encoded = NETWORK_ORDER64(Value);
		FMemory::Memcpy(OutEnd - 9, &Encoded, sizeof(Encoded));
	}
	return ByteCount;
}

/**
 * Copy a region of the saved form that is expected to be small, such as a field of a uniform object or array.
 *
 * Removing the field type of every field of a uniform container splits the data into one region per field.
 * This keeps most copies shorter than the startup cost of the general copy path.
 * Copying a constant size instead compiles to one or two instructions.
 * A region that can be any size is copied faster by the general copy than by selecting on the size.
 */
static inline void CopySavedData(uint8* const Target, const void* const Source, const uint64 Size)
{
	switch (Size)
	{
	case 1:
		*Target = *static_cast<const uint8*>(Source);
		break;
	case 2:
		FMemory::Memcpy(Target, Source, 2);
		break;
	case 3:
		FMemory::Memcpy(Target, Source, 3);
		break;
	case 4:
		FMemory::Memcpy(Target, Source, 4);
		break;
	case 5:
	case 6:
	case 7:
		// Two overlapping four-byte copies cover the sizes between the single-copy cases.
		FMemory::Memcpy(Target, Source, 4);
		FMemory::Memcpy(Target + Size - 4, static_cast<const uint8*>(Source) + Size - 4, 4);
		break;
	case 8:
		FMemory::Memcpy(Target, Source, 8);
		break;
	case 9:
		FMemory::Memcpy(Target, Source, 8);
		Target[8] = static_cast<const uint8*>(Source)[8];
		break;
	// The other fixed-size uniform values are ObjectId, UUID, and hash/attachment.
	case 12:
		FMemory::Memcpy(Target, Source, 12);
		break;
	case 16:
		FMemory::Memcpy(Target, Source, 16);
		break;
	case 20:
		FMemory::Memcpy(Target, Source, 20);
		break;
	default:
		FMemory::Memcpy(Target, Source, Size);
		break;
	}
}

/**
 * Whether a region of the saved form fits in the target.
 *
 * Every region fits because the buffer is checked against the save size, unless invalid compact
 * binary was copied into the writer, which can leave field types that were counted as removed.
 * A region that does not fit is not copied, which keeps the save within the buffer when checks
 * are compiled out.
 */
static FORCEINLINE bool CanWriteSavedData(const uint8* const Target, const uint8* const TargetEnd, const uint64 Size)
{
	const bool bFits = Size <= uint64(TargetEnd - Target);
	checkf(bFits, TEXT("Saving produced more data than the save size, which indicates that invalid "
		"compact binary was copied into the writer."));
	return bFits;
}

/** Whether the field type can be used in a uniform array or uniform object. */
static constexpr bool IsUniformType(const ECbFieldType Type)
{
	if (FCbFieldType::HasFieldName(Type))
	{
		return true;
	}

	switch (Type)
	{
	case ECbFieldType::None:
	case ECbFieldType::Null:
	case ECbFieldType::BoolFalse:
	case ECbFieldType::BoolTrue:
		return false;
	default:
		return true;
	}
}

/** Return the type of the compact binary value and assign a view of its value, which excludes the name. */
static inline ECbFieldType GetValueViewAndType(const FCbFieldView& Value, FMemoryView& OutView)
{
	struct FCopy : public FCbFieldView
	{
		using FCbFieldView::GetType;
		using FCbFieldView::GetValueView;
	};
	const FCopy& ValueCopy = static_cast<const FCopy&>(Value);
	OutView = ValueCopy.GetValueView();
	return ValueCopy.GetType();
}

/**
 * Make a fixup record head that stores the type and the delta from the previous fixup offset.
 *
 * @param InOutLastFixupOffset   The offset of the previous fixup, which is updated to Offset.
 */
static inline uint64 MakeFixupHead(const ECbWriterFixupType Type, const uint64 Offset, uint64& InOutLastFixupOffset)
{
	const int64 Delta = int64(Offset - InOutLastFixupOffset);
	InOutLastFixupOffset = Offset;
	return (uint64((Delta >> 63) ^ (Delta << 1)) << GCbWriterFixupTypeBits) | uint64(Type);
}

/**
 * Invoke Visitor with every fixup that is stored in the chunks, in the order that they were
 * appended, until it returns false.
 */
template <typename VisitorType>
static void VisitFixups(const FCbWriterChunks& Chunks, VisitorType&& Visitor)
{
	uint64 Offset = 0;
	for (const FCbWriterChunk* Chunk = Chunks.First; Chunk; Chunk = Chunk->NextChunk)
	{
		const uint8* const FixupsBegin = Chunk->GetEnd() - Chunks.GetFixupSize(Chunk);
		const uint8* NextFixup = Chunk->GetEnd();
		while (NextFixup > FixupsBegin)
		{
			const uint64 Head = ReadBackwardVarUInt(NextFixup);
			const ECbWriterFixupType Type = ECbWriterFixupType(Head & ((uint64(1) << GCbWriterFixupTypeBits) - 1));
			const uint64 ZigZagDelta = Head >> GCbWriterFixupTypeBits;
			Offset += uint64(-int64(ZigZagDelta & 1) ^ int64(ZigZagDelta >> 1));
			const uint64 Value = ReadBackwardVarUInt(NextFixup);
			if (!Visitor(FCbWriterFixup{Offset, Value, Type}))
			{
				return;
			}
		}
		if (Chunk == Chunks.Last)
		{
			break;
		}
	}
}

/**
 * Decode the fixups that are stored in the chunks into two ranges that are each sorted by offset.
 *
 * Fixups decode in the order that they were appended, which is ascending order of offset except
 * for the records that an object or array appends when it ends, which refer back into the range
 * that it wrote. Those are collected into OutLateFixups, which leaves OutFixups sorted and leaves
 * only a small set to sort.
 */
static void DecodeFixups(
	const FCbWriterChunks& Chunks,
	const uint64 FixupCount,
	FCbWriterFixupArray& OutFixups,
	FCbWriterFixupArray& OutLateFixups)
{
	if (FixupCount == 0)
	{
		return;
	}
	OutFixups.Reserve(int32(FMath::Min<uint64>(FixupCount, MAX_int32)));
	uint64 LastOrderedOffset = 0;
	VisitFixups(Chunks, [&OutFixups, &OutLateFixups, &LastOrderedOffset](const FCbWriterFixup& Fixup)
	{
		if (Fixup.Offset >= LastOrderedOffset)
		{
			LastOrderedOffset = Fixup.Offset;
			OutFixups.Add(Fixup);
		}
		else
		{
			OutLateFixups.Add(Fixup);
		}
		return true;
	});
	Algo::SortBy(OutLateFixups, &FCbWriterFixup::Offset);
}

/** Reads bytes of the written data in offset order, continuing into later chunks as needed. */
struct FCbWriterDataReader
{
	const FCbWriterChunks& Chunks;
	const FCbWriterChunk* Chunk;
	const uint8* Pos;
	const uint8* End;

	FCbWriterDataReader(const FCbWriterChunks& InChunks, const FCbWriterChunk* const InChunk, const uint8* const InPos)
		: Chunks(InChunks)
		, Chunk(InChunk)
		, Pos(InPos)
		, End(InChunk->GetData() + InChunks.GetDataSize(InChunk))
	{
	}

	void NextChunk()
	{
		do
		{
			Chunk = Chunk != Chunks.Last ? Chunk->NextChunk : nullptr;
			checkf(Chunk, TEXT("Measuring a field of a uniform object or array read past the end "
				"of the written data, which indicates that invalid compact binary was copied."));
			Pos = Chunk->GetData();
			End = Pos + Chunks.GetDataSize(Chunk);
		}
		while (Pos == End);
	}

	inline uint8 ReadByte()
	{
		if (Pos == End)
		{
			NextChunk();
		}
		return *Pos++;
	}

	uint64 ReadVarUInt(uint32& OutByteCount)
	{
		if (Pos == End)
		{
			NextChunk();
		}
		OutByteCount = MeasureVarUInt(Pos);
		// One unaligned 8-byte load reads any short encoding, unless the value spans chunks or
		// the load would run past the chunk allocation near the end of a chunk that data fills.
		if (LIKELY(OutByteCount <= 8 &&
			uint64(End - Pos) >= OutByteCount && uint64(Chunk->GetEnd() - Pos) >= 8))
		{
			uint64 Encoded;
			FMemory::Memcpy(&Encoded, Pos, sizeof(Encoded));
			Pos += OutByteCount;
			return (NETWORK_ORDER64(Encoded) >> (64 - 8 * OutByteCount)) &
				(MAX_uint64 >> (64 - 7 * OutByteCount));
		}
		uint8 VarIntData[9];
		for (uint32 Index = 0; Index < OutByteCount; ++Index)
		{
			VarIntData[Index] = ReadByte();
		}
		uint32 ByteCount;
		return ::ReadVarUInt(VarIntData, ByteCount);
	}

	void Skip(uint64 Size)
	{
		while (Size > uint64(End - Pos))
		{
			Size -= uint64(End - Pos);
			NextChunk();
		}
		Pos += Size;
	}
};

/**
 * Measure a field of a uniform object or array to find its size in the saved output.
 *
 * The size is measured from the written data, except that the size of a nested object or array
 * that did not fit in its reserved byte is completed from PeekFixup, and a value that is stored
 * as buffer references has no data to measure and returns MAX_uint64 to indicate that the field
 * ends when its buffer contents have been copied.
 *
 * @param Chunk       The chunk that contains Pos. Reading continues into later chunks as needed.
 * @param Pos         The start of the name or value, immediately after the field's type byte.
 * @param Offset      The offset of Pos within the written data.
 * @param Type        The type of every field of the uniform container.
 * @param PeekFixup   The next fixup that has not been applied by the save, or null if none remain.
 * @return The size of the name and value in the saved output, or MAX_uint64 for buffer references.
 */
static uint64 MeasureUniformField(
	const FCbWriterChunks& Chunks,
	const FCbWriterChunk* const Chunk,
	const uint8* const Pos,
	const uint64 Offset,
	const ECbFieldType Type,
	const FCbWriterFixup* const PeekFixup)
{
	FCbWriterDataReader Reader(Chunks, Chunk, Pos);
	uint64 SavedSize = 0;
	if (FCbFieldType::HasFieldName(Type))
	{
		uint32 NameLenByteCount;
		const uint64 NameLen = Reader.ReadVarUInt(NameLenByteCount);
		SavedSize += NameLenByteCount + NameLen;
		Reader.Skip(NameLen);
	}
	// A value that is stored as references to owned buffers has no bytes to measure. The field
	// ends when the buffer contents have been copied by its CopyBuffers fixup.
	if (PeekFixup && PeekFixup->Offset == Offset + SavedSize && PeekFixup->Type == ECbWriterFixupType::CopyBuffers)
	{
		return MAX_uint64;
	}
	if (const uint32 FixedValueSize = GetFixedUniformValueSize(FCbFieldType::GetType(Type)))
	{
		return SavedSize + FixedValueSize;
	}
	switch (FCbFieldType::GetType(Type))
	{
	case ECbFieldType::Null:
	case ECbFieldType::BoolFalse:
	case ECbFieldType::BoolTrue:
		return SavedSize;
	case ECbFieldType::IntegerPositive:
	case ECbFieldType::IntegerNegative:
	{
		const uint8 FirstByte = Reader.ReadByte();
		return SavedSize + MeasureVarUInt(&FirstByte);
	}
	case ECbFieldType::String:
	case ECbFieldType::Binary:
	case ECbFieldType::CustomById:
	case ECbFieldType::CustomByName:
	{
		uint32 SizeByteCount;
		const uint64 Size = Reader.ReadVarUInt(SizeByteCount);
		return SavedSize + SizeByteCount + Size;
	}
	case ECbFieldType::Object:
	case ECbFieldType::UniformObject:
	case ECbFieldType::Array:
	case ECbFieldType::UniformArray:
	{
		// The size of an object or array is entirely in the data unless it has a WriteValue fixup,
		// which holds every bit of the size above the low byte that is in the data. The saved size
		// is a minimal VarUInt in both cases.
		if (PeekFixup && PeekFixup->Offset == Offset + SavedSize)
		{
			check(PeekFixup->Type == ECbWriterFixupType::WriteValue);
			const uint64 Size = (PeekFixup->Value << 8) | Reader.ReadByte();
			return SavedSize + MeasureVarUInt(Size) + Size;
		}
		uint32 SizeByteCount;
		const uint64 Size = Reader.ReadVarUInt(SizeByteCount);
		return SavedSize + SizeByteCount + Size;
	}
	default:
		checkNoEntry();
		return SavedSize;
	}
}

/**
 * Add the size of the VarUInt at Pos + InOutSize and, when it is a length, the count of bytes
 * that it measures.
 *
 * @return false if either extends past the Available bytes at Pos, which are all that may be read.
 */
static FORCEINLINE bool TryAddVarUIntInPlace(
	const uint8* const Pos,
	const uint64 Available,
	const bool bLength,
	uint64& InOutSize)
{
	if (Available <= InOutSize)
	{
		return false;
	}
	// Most names, strings, and small objects and arrays have a length that encodes to one byte.
	uint32 ByteCount = 1;
	uint64 Length = Pos[InOutSize];
	if (UNLIKELY(Length >= 0x80))
	{
		ByteCount = MeasureVarUInt(Pos + InOutSize);
		if (Available - InOutSize < ByteCount)
		{
			return false;
		}
		Length = ReadVarUInt(Pos + InOutSize, ByteCount);
	}
	InOutSize += ByteCount;
	if (bLength)
	{
		if (Length > Available - InOutSize)
		{
			return false;
		}
		InOutSize += Length;
	}
	return true;
}

/**
 * Measure a field of a uniform object or array from its bytes if it has no fixup within it.
 *
 * Available is the count of bytes at Pos that precede both the end of the data in the chunk and
 * the next fixup. A field that has a fixup within it extends to or past that fixup, whether the
 * fixup copies a value stored as buffer references, completes a size or count that did not fit
 * in its reserved byte, or removes field types; and such a field never fits. A field that fits is
 * stored exactly as it is saved, and the sizes read from it are exact.
 *
 * @param Pos    The start of the name or value, immediately after the type byte of the field.
 * @param Type   The type of every field of the uniform object or array.
 * @return true if the field fits within Available, with the size of its name and value in OutSize.
 */
static FORCEINLINE bool TryMeasureUniformFieldInPlace(
	const uint8* const Pos,
	const uint64 Available,
	const ECbFieldType Type,
	uint64& OutSize)
{
	OutSize = 0;
	if (FCbFieldType::HasFieldName(Type) && !TryAddVarUIntInPlace(Pos, Available, /*bLength*/ true, OutSize))
	{
		return false;
	}
	const ECbFieldType BaseType = FCbFieldType::GetType(Type);
	switch (BaseType)
	{
	case ECbFieldType::Null:
	case ECbFieldType::BoolFalse:
	case ECbFieldType::BoolTrue:
		return true;
	case ECbFieldType::IntegerPositive:
	case ECbFieldType::IntegerNegative:
		return TryAddVarUIntInPlace(Pos, Available, /*bLength*/ false, OutSize);
	case ECbFieldType::String:
	case ECbFieldType::Binary:
	case ECbFieldType::CustomById:
	case ECbFieldType::CustomByName:
	case ECbFieldType::Object:
	case ECbFieldType::UniformObject:
	case ECbFieldType::Array:
	case ECbFieldType::UniformArray:
		return TryAddVarUIntInPlace(Pos, Available, /*bLength*/ true, OutSize);
	default:
	{
		// Every other valid type has a fixed size. An invalid type is left for MeasureUniformField to report.
		const uint32 FixedValueSize = GetFixedUniformValueSize(BaseType);
		OutSize += FixedValueSize;
		return FixedValueSize > 0 && OutSize <= Available;
	}
	}
}

/** Remove the type byte of every field after the first from unnamed fields of a constant size. */
template <uint32 FieldSize>
static FORCEINLINE void RemoveFixedSizeTypesInPlace(uint8* const First, const uint8* const End)
{
	// The constant size makes each move a load and a store.
	uint8* Target = First + 1 + FieldSize;
	for (const uint8* Source = Target; Source != End; Source += FieldSize, Target += FieldSize)
	{
		++Source;
		FMemory::Memmove(Target, Source, FieldSize);
	}
}

/**
 * Remove the type byte of every field after the first from a uniform object or array.
 *
 * The fields must be stored contiguously with no fixup within them, which means that every field
 * is stored exactly as it is saved apart from the type bytes that this removes. The fields end one
 * byte earlier for each field after the first when this returns.
 *
 * @param First   The type byte of the first field, which is kept as the type of every field.
 * @param End     The end of the last field.
 * @param Type    The type of every field.
 */
static void RemoveUniformTypesInPlace(uint8* const First, const uint8* const End, const ECbFieldType Type)
{
	// Fixed-size fields and integers are the fields of most small arrays, like the components of
	// a vector, and each has a loop of its own because selecting the measurement for every field
	// costs more than moving the field.
	if (!FCbFieldType::HasFieldName(Type))
	{
		switch (GetFixedUniformValueSize(FCbFieldType::GetType(Type)))
		{
		case 4:
			return RemoveFixedSizeTypesInPlace<4>(First, End);
		case 8:
			return RemoveFixedSizeTypesInPlace<8>(First, End);
		case 12:
			return RemoveFixedSizeTypesInPlace<12>(First, End);
		case 16:
			return RemoveFixedSizeTypesInPlace<16>(First, End);
		case 20:
			return RemoveFixedSizeTypesInPlace<20>(First, End);
		default:
			break;
		}
	}

	// Source is the name or value of a field, after its type byte, and Target is where it moves to.
	// The first field does not move, and the target of every later field is below its source.
	// This means that copying forward is correct when they overlap.
	const uint8* Source = First + 1;
	uint8* Target = First + 1;
	if (Type == ECbFieldType::IntegerPositive || Type == ECbFieldType::IntegerNegative)
	{
		const uint32 FirstSize = MeasureVarUInt(Source);
		Target += FirstSize;
		Source += FirstSize;
		while (Source < End)
		{
			// Skip the type byte of the next field.
			++Source;
			const uint32 FieldSize = MeasureVarUInt(Source);
			if (LIKELY(FieldSize == 1))
			{
				*Target = *Source;
			}
			else
			{
				FMemory::Memmove(Target, Source, FieldSize);
			}
			Target += FieldSize;
			Source += FieldSize;
		}
		return;
	}

	uint64 FieldSize;
	while (TryMeasureUniformFieldInPlace(Source, uint64(End - Source), Type, FieldSize))
	{
		// A short field is copied without a call.
		if (FieldSize > 16)
		{
			FMemory::Memmove(Target, Source, FieldSize);
		}
		else if (Target != Source)
		{
			for (uint64 Index = 0; Index < FieldSize; ++Index)
			{
				Target[Index] = Source[Index];
			}
		}
		Target += FieldSize;
		Source += FieldSize;
		if (Source == End)
		{
			return;
		}
		// Skip the type byte of the next field.
		++Source;
	}
	checkf(false, TEXT("A field of a uniform object or array could not be measured, which indicates "
		"that invalid compact binary was copied."));
}

/**
 * Invoke WriteData with consecutive regions of the saved form of the fields that have been written.
 *
 * WriteField receives the fields that the fused uniform copy consumes, with the guarantee that
 * at least 8 bytes are readable at its pointer; a sink that writes to memory may in turn write
 * 8 bytes whenever its output has room, because the fields that follow overwrite the slop.
 */
template <typename WriteDataType, typename WriteFieldType>
static void SaveTo(const FCbWriterChunks& Chunks, const uint64 FixupCount, WriteDataType&& WriteData, WriteFieldType&& WriteField)
{
	FCbWriterFixupArray Fixups;
	FCbWriterFixupArray LateFixups;
	DecodeFixups(Chunks, FixupCount, Fixups, LateFixups);

	// Both ranges are sorted by offset, and are consumed by taking the lower offset of the two.
	// An exhausted range reports an offset that no fixup can have, which ends the merge with no
	// additional test in the loop that copies the data.
	const FCbWriterFixup* NextFixup = Fixups.GetData();
	const FCbWriterFixup* const FixupsEnd = NextFixup + Fixups.Num();
	const FCbWriterFixup* NextLateFixup = LateFixups.GetData();
	const FCbWriterFixup* const LateFixupsEnd = NextLateFixup + LateFixups.Num();
	uint64 NextOffset = NextFixup != FixupsEnd ? NextFixup->Offset : MAX_uint64;
	uint64 NextLateOffset = NextLateFixup != LateFixupsEnd ? NextLateFixup->Offset : MAX_uint64;

	const auto PeekFixup = [&NextFixup, FixupsEnd, &NextLateFixup, &NextOffset, &NextLateOffset]() -> const FCbWriterFixup*
	{
		if (NextLateOffset < NextOffset)
		{
			return NextLateFixup;
		}
		return NextFixup != FixupsEnd ? NextFixup : nullptr;
	};

	// Uniform objects and arrays that are having field types removed, innermost last. Only the
	// innermost can reach the end of a field, because each container is entirely within one field
	// of the container below it on the stack. Field ends are tracked as saved offsets rather than
	// data offsets to keep them correct across the fixups and nested field type removals within
	// the field, which advance the data offset and the saved offset by different amounts.
	TArray<FCbWriterUniformStrip, TInlineAllocator<8>> StripStack;
	uint64 SavedOffset = 0;

	// Measure the field that begins at Pos to find the saved offset where it ends, which is where
	// the type byte of the field after it is removed or where the container runs out of fields.
	const auto BeginStripField = [&Chunks, &StripStack, &PeekFixup](
		const FCbWriterChunk* Chunk, const uint8* Pos, const uint64 RawOffset, const uint64 SavedFieldOffset)
	{
		FCbWriterUniformStrip& Strip = StripStack.Last();
		const uint64 FieldSize = MeasureUniformField(Chunks, Chunk, Pos, RawOffset, Strip.UniformType, PeekFixup());
		if (FieldSize == MAX_uint64)
		{
			Strip.bEndsAfterBufferCopy = true;
			Strip.TargetSavedOffset = MAX_uint64;
		}
		else
		{
			Strip.TargetSavedOffset = SavedFieldOffset + FieldSize;
		}
	};

	uint64 Offset = 0;
	for (const FCbWriterChunk* Chunk = Chunks.First; Chunk; Chunk = Chunk->NextChunk)
	{
		FMemoryView Data = MakeMemoryView(Chunk->GetData(), Chunks.GetDataSize(Chunk));
		while (!Data.IsEmpty())
		{
			// Remove the type byte of the next field of the innermost uniform container when the
			// copy reaches the end of the previous field, or pop the container when its removals
			// are exhausted. A fixup can never apply at the offset of a field type byte.
			// The order of this check relative to the fixup handling below cannot matter.
			if (!StripStack.IsEmpty() && StripStack.Last().TargetSavedOffset == SavedOffset)
			{
				FCbWriterUniformStrip& Strip = StripStack.Last();
				if (Strip.RemainingRemovals == 0)
				{
					StripStack.Pop(EAllowShrinking::No);
					continue;
				}
				// A field that precedes both the next fixup and the end of the chunk has no fixup
				// within it and is stored exactly as it is saved. It is measured in place, and
				// whole fields are consumed in a fused loop until a fixup or the end of the chunk
				// intervenes. That skips the boundary bookkeeping and the copy-run splitting that
				// the loop below would otherwise pay per field. The loop always stops at a field
				// boundary, and on any early stop the general path handles the interruption.
				const uint8* const Bytes = static_cast<const uint8*>(Data.GetData());
				const uint64 FusedLimit = FMath::Min(Data.GetSize(),
					FMath::Min(NextOffset, NextLateOffset) - Offset);
				uint64 Position = 0;
				// Fixed-size fields and integers cannot store buffer references.
				// Nothing but the end of the chunk interrupts them, and each has a loop
				// of its own because selecting the measurement for every field is slower.
				if (Strip.ConstantFieldSize > 0 || Strip.bUnnamedVarUInt)
				{
					// A field that begins at least 8 bytes before the end of the chunk allocation may
					// be copied by WriteField, which can read past the field but not past PadLimit.
					const uint64 SourceSlack = uint64(Chunk->GetEnd() - Bytes);
					const uint64 PadLimit = SourceSlack >= 8 ? SourceSlack - 8 : 0;
					if (Strip.ConstantFieldSize > 0)
					{
						const uint64 Stride = uint64(1) + Strip.ConstantFieldSize;
						while (Strip.RemainingRemovals > 0 && FusedLimit - Position >= Stride)
						{
							if (LIKELY(Position + 1 <= PadLimit))
							{
								WriteField(Bytes + Position + 1, Strip.ConstantFieldSize);
							}
							else
							{
								WriteData(Data.Mid(Position + 1, Strip.ConstantFieldSize));
							}
							SavedOffset += Strip.ConstantFieldSize;
							Position += Stride;
							--Strip.RemainingRemovals;
						}
					}
					else
					{
						while (Strip.RemainingRemovals > 0 && FusedLimit - Position >= 2)
						{
							const uint64 FieldSize = MeasureVarUInt(Bytes + Position + 1);
							if (FusedLimit - Position < 1 + FieldSize)
							{
								break;
							}
							if (LIKELY(Position + 1 <= PadLimit))
							{
								WriteField(Bytes + Position + 1, FieldSize);
							}
							else
							{
								WriteData(Data.Mid(Position + 1, FieldSize));
							}
							SavedOffset += FieldSize;
							Position += 1 + FieldSize;
							--Strip.RemainingRemovals;
						}
					}
				}
				// A field of any other type that has a fixup within it is likely to be followed by
				// more of the same. Each failure to measure a field in place skips the attempt
				// for twice as many fields as the failure before it.
				else if (Strip.InPlaceSkipCount > 0)
				{
					--Strip.InPlaceSkipCount;
				}
				else
				{
					uint64 FieldSize;
					while (Strip.RemainingRemovals > 0 && Position < FusedLimit &&
						TryMeasureUniformFieldInPlace(Bytes + Position + 1, FusedLimit - Position - 1, Strip.UniformType, FieldSize))
					{
						WriteData(MakeMemoryView(Bytes + Position + 1, FieldSize));
						SavedOffset += FieldSize;
						Position += 1 + FieldSize;
						--Strip.RemainingRemovals;
					}
					Strip.InPlaceBackoff = Position > 0 ? 0 : uint8(FMath::Min(2 * Strip.InPlaceBackoff + 1, 15));
					Strip.InPlaceSkipCount = Strip.InPlaceBackoff;
				}
				if (Position > 0)
				{
					Data += Position;
					Offset += Position;
					Strip.TargetSavedOffset = SavedOffset;
					continue;
				}
				// This point is reached once per fixup, chunk boundary, or field that the fused
				// loops cannot handle. The general measurement covers every field kind here.
				--Strip.RemainingRemovals;
				Data += 1;
				++Offset;
				BeginStripField(Chunk, static_cast<const uint8*>(Data.GetData()), Offset, SavedOffset);
				continue;
			}

			const bool bLateFixup = NextLateOffset < NextOffset;
			const uint64 FixupOffset = bLateFixup ? NextLateOffset : NextOffset;
			uint64 CopySize = FMath::Min(FixupOffset - Offset, Data.GetSize());
			if (!StripStack.IsEmpty())
			{
				CopySize = FMath::Min(CopySize, StripStack.Last().TargetSavedOffset - SavedOffset);
			}
			if (CopySize > 0)
			{
				WriteData(Data.Left(CopySize));
				Data += CopySize;
				Offset += CopySize;
				SavedOffset += CopySize;
				continue;
			}

			const FCbWriterFixup Fixup = bLateFixup ? *NextLateFixup : *NextFixup;
			if (bLateFixup)
			{
				++NextLateFixup;
				NextLateOffset = NextLateFixup != LateFixupsEnd ? NextLateFixup->Offset : MAX_uint64;
			}
			else
			{
				++NextFixup;
				NextOffset = NextFixup != FixupsEnd ? NextFixup->Offset : MAX_uint64;
			}
			switch (Fixup.Type)
			{
			case ECbWriterFixupType::WriteValue:
			{
				// The low byte of the value is stored in the reserved byte that this replaces.
				const uint64 Value = (Fixup.Value << 8) | *static_cast<const uint8*>(Data.GetData());
				uint8 VarIntData[9];
				const uint32 VarIntSize = WriteVarUInt(Value, VarIntData);
				WriteData(MakeMemoryView(VarIntData, VarIntSize));
				SavedOffset += VarIntSize;
				Data += 1;
				Offset += 1;
				break;
			}
			case ECbWriterFixupType::CopyBuffers:
			{
				const uint8* const RawData = static_cast<const uint8*>(Data.GetData());
				const FSharedBuffer* const Buffers =
					reinterpret_cast<const FSharedBuffer*>(Align(RawData, alignof(FSharedBuffer)));
				for (uint64 BufferIndex = 0; BufferIndex < Fixup.Value; ++BufferIndex)
				{
					const FMemoryView BufferView = Buffers[BufferIndex].GetView();
					WriteData(BufferView);
					SavedOffset += BufferView.GetSize();
				}
				const uint64 SkipSize =
					uint64(reinterpret_cast<const uint8*>(Buffers) - RawData) + Fixup.Value * sizeof(FSharedBuffer);
				Data += SkipSize;
				Offset += SkipSize;
				// A field stored as buffer references ends when its buffers have been copied.
				if (!StripStack.IsEmpty() && StripStack.Last().bEndsAfterBufferCopy)
				{
					StripStack.Last().bEndsAfterBufferCopy = false;
					StripStack.Last().TargetSavedOffset = SavedOffset;
				}
				break;
			}
			case ECbWriterFixupType::RemoveUniformTypes:
			{
				// The object or array whose first field begins at this offset is uniform. The
				// first field keeps its type byte, which becomes the field type stored by the
				// container, and is copied as ordinary data along with the rest of the field.
				FCbWriterUniformStrip& Strip = StripStack.Emplace_GetRef();
				Strip.RemainingRemovals = Fixup.Value;
				Strip.UniformType = ECbFieldType(*static_cast<const uint8*>(Data.GetData()));
				Strip.ConstantFieldSize = FCbFieldType::HasFieldName(Strip.UniformType)
					? 0 : GetFixedUniformValueSize(FCbFieldType::GetType(Strip.UniformType));
				Strip.bUnnamedVarUInt = Strip.UniformType == ECbFieldType::IntegerPositive ||
					Strip.UniformType == ECbFieldType::IntegerNegative;
				Strip.bEndsAfterBufferCopy = false;
				Strip.InPlaceSkipCount = 0;
				Strip.InPlaceBackoff = 0;
				BeginStripField(Chunk, static_cast<const uint8*>(Data.GetData()) + 1, Offset + 1, SavedOffset + 1);
				break;
			}
			default:
				checkNoEntry();
				break;
			}
		}
		if (Chunk == Chunks.Last)
		{
			break;
		}
	}
	// Containers whose last field ends at the end of the data are popped here.
	while (!StripStack.IsEmpty() &&
		StripStack.Last().RemainingRemovals == 0 && StripStack.Last().TargetSavedOffset == SavedOffset)
	{
		StripStack.Pop(EAllowShrinking::No);
	}
	check(StripStack.IsEmpty());
	check(NextFixup == FixupsEnd && NextLateFixup == LateFixupsEnd);
}

/** Destroy the buffer references that are stored within the chunks. */
static void DestroyBufferReferences(const FCbWriterChunks& Chunks, const uint64 BufferReferenceCount)
{
	if (BufferReferenceCount == 0)
	{
		return;
	}
	// CopyBuffers fixups are ordered by offset because they are appended as the data is written.
	// The chunk that stores the references of each one is at or after the chunk of the last.
	FCbWriterChunk* Chunk = Chunks.First;
	uint64 ChunkOffset = 0;
	uint64 Remaining = BufferReferenceCount;
	VisitFixups(Chunks, [&Chunks, &Chunk, &ChunkOffset, &Remaining](const FCbWriterFixup& Fixup)
	{
		if (Fixup.Type != ECbWriterFixupType::CopyBuffers)
		{
			return true;
		}
		while (Fixup.Offset >= ChunkOffset + Chunks.GetDataSize(Chunk))
		{
			ChunkOffset += Chunks.GetDataSize(Chunk);
			Chunk = Chunk->NextChunk;
		}
		uint8* const RawData = Chunk->GetData() + (Fixup.Offset - ChunkOffset);
		FSharedBuffer* const Buffers = reinterpret_cast<FSharedBuffer*>(Align(RawData, alignof(FSharedBuffer)));
		for (uint64 BufferIndex = 0; BufferIndex < Fixup.Value; ++BufferIndex)
		{
			Buffers[BufferIndex].~FSharedBuffer();
		}
		return --Remaining > 0;
	});
}

#if DO_CHECK
/** Returns a view of the name of the active field, if any, otherwise the empty view. */
static FUtf8StringView GetActiveName(const ECbWriterStateFlags Flags, const uint8* const FieldType)
{
	if ((Flags & ECbWriterStateFlags::Name) == ECbWriterStateFlags::Name && FieldType)
	{
		const uint8* const FieldName = FieldType + 1;
		uint32 NameLenByteCount;
		const uint64 NameLen = ReadVarUInt(FieldName, NameLenByteCount);
		const int32 ClampedNameLen = int32(FMath::Clamp<uint64>(NameLen, 0, MAX_int32));
		return FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(FieldName + NameLenByteCount), ClampedNameLen);
	}
	return FUtf8StringView();
}

// The failure formatting of the per-field checks stays out of line to ensure that its string buffers do
// not put a stack guard cookie and cold code into every function that a field check inlines into.

UE_COLD UE_MINSIZE UE_DEBUG_SECTION
static void ReportUnfinishedField(const ECbWriterStateFlags Flags, const uint8* const FieldType)
{
	checkf(false, TEXT("A new field cannot be written until the previous field '%s' is finished."),
		*WriteToString<64>(GetActiveName(Flags, FieldType)));
}

UE_COLD UE_MINSIZE UE_DEBUG_SECTION
static void ReportObjectFieldWithoutName()
{
	checkf(false, TEXT("It is invalid to write an object field without a unique non-empty name."));
}

UE_COLD UE_MINSIZE UE_DEBUG_SECTION
static void ReportSetNameError(const FUtf8StringView Name, const ECbWriterStateFlags Flags, const uint8* const FieldType)
{
	checkf((Flags & ECbWriterStateFlags::Array) != ECbWriterStateFlags::Array,
		TEXT("It is invalid to write a name for an array field. Name '%s'"), *WriteToString<64>(Name));
	checkf(!Name.IsEmpty(), TEXT("%s"), (Flags & ECbWriterStateFlags::Object) == ECbWriterStateFlags::Object
		? TEXT("It is invalid to write an empty name for an object field. Specify a unique non-empty name.")
		: TEXT("It is invalid to write an empty name for a top-level field. Specify a name or avoid this call."));
	checkf((Flags & (ECbWriterStateFlags::Name | ECbWriterStateFlags::Field)) == ECbWriterStateFlags::None,
		TEXT("A new field '%s' cannot be written until the previous field '%s' is finished."),
		*WriteToString<64>(Name), *WriteToString<64>(GetActiveName(Flags, FieldType)));
}
#endif // DO_CHECK

} // UE::CompactBinary::Private

FORCEINLINE UE::CompactBinary::Private::FCbWriterChunks FCbWriter::GetChunks() const
{
	return {FirstChunk, LastChunk, DataCursor, FixupCursor};
}

FCbWriter::FCbWriter()
{
	static_assert(alignof(FChunk) >= alignof(FSharedBuffer) && sizeof(FChunk) % alignof(FSharedBuffer) == 0,
		"Chunk data must start on a multiple of the buffer reference alignment. "
		"References stored in the data must align identically when writing and when saving.");
	NextChunkCapacity = GCbWriterDefaultChunkCapacity;
	CurrentState = &States.Emplace_GetRef();
}

FCbWriter::FCbWriter(void* const ExternalBuffer, const uint32 ExternalBufferSize, UE::CompactBinary::Private::FCbWriterToken)
	: FCbWriter()
{
	uint8* const RawBuffer = static_cast<uint8*>(ExternalBuffer);
	uint8* const AlignedBuffer = Align(RawBuffer, alignof(FChunk));
	const uint64 AlignmentLoss = uint64(AlignedBuffer - RawBuffer);
	if (ExternalBufferSize >= AlignmentLoss + sizeof(FChunk) + GCbWriterMinExternalChunkCapacity)
	{
		FChunk* const Chunk = new(AlignedBuffer) FChunk;
		Chunk->NextChunk = nullptr;
		Chunk->ChunkSize = uint32(ExternalBufferSize - AlignmentLoss);
		Chunk->DataSize = 0;
		Chunk->FixupSize = 0;
		Chunk->bExternalMemory = true;
		FirstChunk = Chunk;
		SetChunkCursors(Chunk);
		NextChunkCapacity = uint32(FMath::Clamp<uint64>(2 * uint64(Chunk->GetCapacity()),
			GCbWriterDefaultChunkCapacity, GCbWriterMaxChunkCapacity));
	}
}

FCbWriter::~FCbWriter()
{
	UE::CompactBinary::Private::DestroyBufferReferences(GetChunks(), BufferReferenceCount);
	for (FChunk* Chunk = FirstChunk; Chunk;)
	{
		FChunk* const NextChunk = Chunk->NextChunk;
		if (!Chunk->bExternalMemory)
		{
			FMemory::Free(Chunk);
		}
		Chunk = NextChunk;
	}
}

void FCbWriter::Reset()
{
	UE::CompactBinary::Private::DestroyBufferReferences(GetChunks(), BufferReferenceCount);
	BufferReferenceCount = 0;
	for (FChunk* Chunk = FirstChunk; Chunk; Chunk = Chunk->NextChunk)
	{
		Chunk->DataSize = 0;
		Chunk->FixupSize = 0;
	}
	if (FirstChunk)
	{
		SetChunkCursors(FirstChunk);
	}
	TotalDataSize = 0;
	FixupCount = 0;
	LastFixupOffset = 0;
	States.Reset();
	CurrentState = &States.Emplace_GetRef();
}

void FCbWriter::AddChunk(const uint64 MinCapacity)
{
	FlushLastChunk();

	// Chunks that were retained by Reset are reused when they satisfy the required capacity.
	// A new chunk is otherwise spliced in before them to maintain the chain in data order.
	if (LastChunk && LastChunk->NextChunk && LastChunk->NextChunk->GetCapacity() >= MinCapacity)
	{
		SetChunkCursors(LastChunk->NextChunk);
		return;
	}

	checkf(MinCapacity <= MAX_uint32 - sizeof(FChunk),
		TEXT("A contiguous write of %" UINT64_FMT " bytes exceeds the maximum chunk capacity."), MinCapacity);
	const uint32 Capacity = uint32(FMath::Max<uint64>(MinCapacity, NextChunkCapacity));
	NextChunkCapacity = uint32(FMath::Min<uint64>(2 * uint64(Capacity), GCbWriterMaxChunkCapacity));

	FChunk* const Chunk = new(FMemory::Malloc(sizeof(FChunk) + Capacity, alignof(FChunk))) FChunk;
	Chunk->NextChunk = LastChunk ? LastChunk->NextChunk : nullptr;
	Chunk->ChunkSize = sizeof(FChunk) + Capacity;
	Chunk->DataSize = 0;
	Chunk->FixupSize = 0;
	Chunk->bExternalMemory = false;
	(LastChunk ? LastChunk->NextChunk : FirstChunk) = Chunk;
	SetChunkCursors(Chunk);
}

void FCbWriter::SetChunkCursors(FChunk* const Chunk)
{
	LastChunk = Chunk;
	DataCursor = Chunk->GetData() + Chunk->DataSize;
	FixupCursor = Chunk->GetEnd() - Chunk->FixupSize;
}

void FCbWriter::FlushLastChunk()
{
	if (LastChunk)
	{
		LastChunk->DataSize = uint32(DataCursor - LastChunk->GetData());
		LastChunk->FixupSize = uint32(LastChunk->GetEnd() - FixupCursor);
	}
}

// The functions that run for every field are forced inline into the Add* functions, which removes
// two to three calls per field and lets the active state stay in a register across the field.

FORCEINLINE uint8* FCbWriter::AppendData(const uint64 Size)
{
	if (uint64(FixupCursor - DataCursor) < Size)
	{
		AddChunk(Size);
	}
	uint8* const Data = DataCursor;
	DataCursor += Size;
	TotalDataSize += Size;
	return Data;
}

FORCEINLINE void FCbWriter::AppendData(const void* const Data, const uint64 Size)
{
	// Empty data can have a null pointer, which is invalid to copy from, and has nothing to copy.
	if (UNLIKELY(Size == 0))
	{
		return;
	}
	// Most data fits in the last chunk and is copied without a call.
	if (LIKELY(Size <= uint64(FixupCursor - DataCursor)))
	{
		FMemory::Memcpy(DataCursor, Data, Size);
		DataCursor += Size;
		TotalDataSize += Size;
	}
	else
	{
		AppendDataAcrossChunks(Data, Size);
	}
}

void FCbWriter::AppendDataAcrossChunks(const void* const Data, const uint64 Size)
{
	const uint8* RemainingData = static_cast<const uint8*>(Data);
	uint64 RemainingSize = Size;
	while (RemainingSize > 0)
	{
		if (DataCursor == FixupCursor)
		{
			AddChunk(FMath::Min<uint64>(RemainingSize, GCbWriterMaxChunkCapacity));
		}
		const uint64 CopySize = FMath::Min<uint64>(RemainingSize, uint64(FixupCursor - DataCursor));
		FMemory::Memcpy(DataCursor, RemainingData, CopySize);
		DataCursor += CopySize;
		TotalDataSize += CopySize;
		RemainingData += CopySize;
		RemainingSize -= CopySize;
	}
}

FORCEINLINE void FCbWriter::AppendVarUInt(const uint64 Value)
{
	// Reserving room for the widest encoding plus store slop lets any encoding of 8 bytes or
	// fewer be written with one unaligned store. The cursor advances by the encoded size only,
	// and the store never touches fixup bytes because the free region holds at least 9 bytes.
	if (uint64(FixupCursor - DataCursor) < 9)
	{
		AddChunk(9);
	}
	const uint32 ByteCount = MeasureVarUInt(Value);
	if (ByteCount <= 8)
	{
		const uint64 Prefix = uint64(uint8(uint64(0xff) << (9 - ByteCount))) << (8 * ByteCount - 8);
		const uint64 Encoded = NETWORK_ORDER64((Value | Prefix) << (64 - 8 * ByteCount));
		FMemory::Memcpy(DataCursor, &Encoded, sizeof(Encoded));
	}
	else
	{
		DataCursor[0] = 0xff;
		const uint64 Encoded = NETWORK_ORDER64(Value);
		FMemory::Memcpy(DataCursor + 1, &Encoded, sizeof(Encoded));
	}
	DataCursor += ByteCount;
	TotalDataSize += ByteCount;
}

void FCbWriter::AppendBufferReferences(const TConstArrayView<FSharedBuffer> Buffers, const uint64 TotalSize)
{
	uint32 BufferCount = 0;
	for (const FSharedBuffer& Buffer : Buffers)
	{
		BufferCount += Buffer.GetSize() > 0;
	}
	if (BufferCount == 0)
	{
		return;
	}

	// The references must be stored contiguously in one chunk. Reserve space based on the worst
	// case alignment padding because the padding is derived from the pointer that they store at.
	const uint64 MaxReferenceSize = (alignof(FSharedBuffer) - 1) + BufferCount * sizeof(FSharedBuffer);
	if (uint64(FixupCursor - DataCursor) < MaxReferenceSize)
	{
		AddChunk(MaxReferenceSize);
	}

	const uint64 Offset = TotalDataSize;
	uint8* const RawData = DataCursor;
	FSharedBuffer* NextBuffer = reinterpret_cast<FSharedBuffer*>(Align(RawData, alignof(FSharedBuffer)));
	for (const FSharedBuffer& Buffer : Buffers)
	{
		if (Buffer.GetSize() > 0)
		{
			new(NextBuffer++) FSharedBuffer(Buffer);
		}
	}
	const uint64 ReferenceSize = uint64(reinterpret_cast<uint8*>(NextBuffer) - RawData);
	DataCursor += ReferenceSize;
	TotalDataSize += ReferenceSize;
	CurrentState->SaveSizeDelta += int64(TotalSize) - int64(ReferenceSize);
	++BufferReferenceCount;
	using namespace UE::CompactBinary::Private;
	AppendFixup(MakeFixupHead(ECbWriterFixupType::CopyBuffers, Offset, LastFixupOffset), BufferCount);
}

void FCbWriter::AppendFixup(const uint64 Head, const uint64 Value)
{
	using namespace UE::CompactBinary::Private;

	// A record must stay within one chunk to decode, and each of the two stores can touch up to
	// 8 bytes below the bytes that its integer occupies. Require room for the widest record.
	if (uint64(FixupCursor - DataCursor) < 18)
	{
		AddChunk(18);
	}
	// The head is stored last for it to decode first when reading back from the chunk end.
	FixupCursor -= WriteBackwardVarUInt(Head, FixupCursor);
	FixupCursor -= WriteBackwardVarUInt(Value, FixupCursor);
	++FixupCount;
}

FCbFieldIterator FCbWriter::Save() const
{
	AutoRTFM::UnreachableIfClosed("FUniqueBuffer is not yet transactionally safe. Call FCbWriter::Save(const FMutableMemoryView Buffer) instead.");

	const uint64 Size = GetSaveSize();
	FUniqueBuffer Buffer = FUniqueBuffer::Alloc(Size);
	const FCbFieldViewIterator Output = Save(Buffer);
	return FCbFieldIterator::MakeRangeView(Output, Buffer.MoveToShared());
}

FCbFieldViewIterator FCbWriter::Save(const FMutableMemoryView Buffer) const
{
	using namespace UE::CompactBinary::Private;

	checkf(States.Num() == 1 && States.Last().Flags == EStateFlags::None,
		TEXT("It is invalid to save while there are incomplete write operations."));
	checkf(TotalDataSize > 0, TEXT("It is invalid to save when nothing has been written."));
	const uint64 SaveSize = GetSaveSize();
	checkf(Buffer.GetSize() == SaveSize,
		TEXT("Buffer is %" UINT64_FMT " bytes but %" UINT64_FMT " is required."), Buffer.GetSize(), SaveSize);
	uint8* Target = static_cast<uint8*>(Buffer.GetData());
	uint8* const TargetEnd = Target + Buffer.GetSize();
	SaveTo(GetChunks(), FixupCount,
		[&Target, TargetEnd](const FMemoryView Data)
		{
			if (LIKELY(CanWriteSavedData(Target, TargetEnd, Data.GetSize())))
			{
				FMemory::Memcpy(Target, Data.GetData(), Data.GetSize());
				Target += Data.GetSize();
			}
		},
		// Fields from the fused uniform copy have 8 readable bytes at FieldData.
		// A short field is copied with one store whenever the buffer has room for
		// its slop to be overwritten by the fields that follow it.
		[&Target, TargetEnd](const void* const FieldData, const uint64 FieldSize)
		{
			if (LIKELY(FieldSize <= 8 && uint64(TargetEnd - Target) >= 8))
			{
				FMemory::Memcpy(Target, FieldData, 8);
				Target += FieldSize;
			}
			else if (LIKELY(CanWriteSavedData(Target, TargetEnd, FieldSize)))
			{
				CopySavedData(Target, FieldData, FieldSize);
				Target += FieldSize;
			}
		});
	check(Target == TargetEnd);
	return FCbFieldViewIterator::MakeRange(Buffer);
}

void FCbWriter::Save(FArchive& Ar) const
{
	check(Ar.IsSaving());
	checkf(States.Num() == 1 && States.Last().Flags == EStateFlags::None,
		TEXT("It is invalid to save while there are incomplete write operations."));
	checkf(TotalDataSize > 0, TEXT("It is invalid to save when nothing has been written."));
	// Removing field types splits the saved form into one region per field of a uniform object or array.
	// Small regions are gathered into a batch to avoid a virtual call for each of them.
	uint8 Batch[512];
	uint32 BatchSize = 0;
	const auto FlushAndWrite = [&Ar, &Batch, &BatchSize](const void* const Data, const uint64 Size)
	{
		if (BatchSize > 0)
		{
			Ar.Serialize(Batch, BatchSize);
			BatchSize = 0;
		}
		// A region that is large relative to the batch is not worth the copy.
		if (Size >= sizeof(Batch) / 2)
		{
			Ar.Serialize(const_cast<void*>(Data), int64(Size));
			return;
		}
		UE::CompactBinary::Private::CopySavedData(Batch, Data, Size);
		BatchSize = uint32(Size);
	};
	UE::CompactBinary::Private::SaveTo(GetChunks(), FixupCount,
		[&Batch, &BatchSize, &FlushAndWrite](const FMemoryView Data)
		{
			const uint64 Size = Data.GetSize();
			if (LIKELY(Size <= sizeof(Batch) - BatchSize))
			{
				FMemory::Memcpy(Batch + BatchSize, Data.GetData(), Size);
				BatchSize += uint32(Size);
			}
			else
			{
				FlushAndWrite(Data.GetData(), Size);
			}
		},
		[&Batch, &BatchSize, &FlushAndWrite](const void* const FieldData, const uint64 FieldSize)
		{
			if (LIKELY(FieldSize <= 8 && sizeof(Batch) - BatchSize >= 8))
			{
				FMemory::Memcpy(Batch + BatchSize, FieldData, 8);
				BatchSize += uint32(FieldSize);
			}
			else if (LIKELY(FieldSize <= sizeof(Batch) - BatchSize))
			{
				UE::CompactBinary::Private::CopySavedData(Batch + BatchSize, FieldData, FieldSize);
				BatchSize += uint32(FieldSize);
			}
			else
			{
				FlushAndWrite(FieldData, FieldSize);
			}
		});
	if (BatchSize > 0)
	{
		Ar.Serialize(Batch, BatchSize);
	}
}

uint64 FCbWriter::GetSaveSize() const
{
	checkf(States.Num() == 1 && States.Last().Flags == EStateFlags::None,
		TEXT("It is invalid to query the save size while there are incomplete write operations."));
	// An object or array accounts for the fixups of its fields in its own state until it ends.
	// Every state is added to keep the size exact even if the check above is compiled out.
	int64 SaveSize = int64(TotalDataSize);
	for (const FState& State : States)
	{
		SaveSize += State.SaveSizeDelta;
	}
	return uint64(SaveSize);
}

FORCEINLINE void FCbWriter::BeginField()
{
	FState& State = *CurrentState;
	if ((State.Flags & EStateFlags::Field) == EStateFlags::None)
	{
		State.Flags |= EStateFlags::Field;
		State.FieldType = AppendData(sizeof(ECbFieldType));
		*State.FieldType = uint8(ECbFieldType::None);
	}
#if DO_CHECK
	else if (UNLIKELY((State.Flags & EStateFlags::Name) != EStateFlags::Name))
	{
		UE::CompactBinary::Private::ReportUnfinishedField(State.Flags, State.FieldType);
	}
#endif
}

FORCEINLINE void FCbWriter::EndField(ECbFieldType Type)
{
	FState& State = *CurrentState;

	if ((State.Flags & EStateFlags::Name) == EStateFlags::Name)
	{
		Type |= ECbFieldType::HasFieldName;
	}
#if DO_CHECK
	else if (UNLIKELY((State.Flags & EStateFlags::Object) != EStateFlags::None))
	{
		UE::CompactBinary::Private::ReportObjectFieldWithoutName();
	}
#endif

	if (State.Count == 0)
	{
		State.UniformType = Type;
	}
	else if (State.UniformType != Type)
	{
		State.UniformType = ECbFieldType::None;
	}

	State.Flags &= ~(EStateFlags::Name | EStateFlags::Field);
	++State.Count;
	*State.FieldType = uint8(Type);
}

FCbWriter& FCbWriter::SetName(const FUtf8StringView Name)
{
	SetNameInline(Name);
	return *this;
}

FORCEINLINE void FCbWriter::SetNameInline(const FUtf8StringView Name)
{
	FState& State = *CurrentState;
#if DO_CHECK
	if (UNLIKELY((State.Flags & EStateFlags::Array) == EStateFlags::Array || Name.IsEmpty() ||
		(State.Flags & (EStateFlags::Name | EStateFlags::Field)) != EStateFlags::None))
	{
		UE::CompactBinary::Private::ReportSetNameError(Name, State.Flags, State.FieldType);
	}
#endif

	// The type byte and the name are reserved together, which keeps the name where GetActiveName
	// finds it after the type byte.
	const uint32 NameLen = uint32(Name.Len());
	const uint32 NameLenByteCount = LIKELY(NameLen < 0x80) ? 1 : MeasureVarUInt(NameLen);
	const uint64 Size = uint64(1) + NameLenByteCount + NameLen;
	if (uint64(FixupCursor - DataCursor) < Size)
	{
		AddChunk(Size);
	}
	uint8* NameData = DataCursor;
	DataCursor += Size;
	TotalDataSize += Size;

	State.Flags |= EStateFlags::Field | EStateFlags::Name;
	State.FieldType = NameData;
	*NameData++ = uint8(ECbFieldType::None);
	// Avoid the general length encoding path for short names.
	if (LIKELY(NameLen < 0x80))
	{
		*NameData++ = uint8(NameLen);
	}
	else
	{
		NameData += WriteVarUInt(uint64(NameLen), NameData);
	}
	FMemory::Memcpy(NameData, Name.GetData(), NameLen * sizeof(UTF8CHAR));
}

void FCbWriter::SetNameOrAddString(const FUtf8StringView NameOrValue)
{
	// A name is only written if it would begin a new field inside of an object.
	if ((CurrentState->Flags & (EStateFlags::Name | EStateFlags::Field | EStateFlags::Object)) == EStateFlags::Object)
	{
		SetNameInline(NameOrValue);
	}
	else
	{
		AddString(NameOrValue);
	}
}

void FCbWriter::AddFieldValue(const FCbFieldView& Value, const FSharedBuffer& OuterBuffer)
{
	BeginField();
	FMemoryView ValueView;
	const ECbFieldType ValueType = UE::CompactBinary::Private::GetValueViewAndType(Value, ValueView);
	if (!AutoRTFM::IsClosed() && OuterBuffer && OuterBuffer.IsOwned() && ValueView.GetSize() >= GCbWriterMinSizeToReferenceBuffer)
	{
		const FSharedBuffer ValueBuffer = FSharedBuffer::MakeView(ValueView, OuterBuffer);
		AppendBufferReferences(MakeArrayView(&ValueBuffer, 1), ValueView.GetSize());
	}
	else
	{
		AppendData(ValueView.GetData(), ValueView.GetSize());
	}
	EndField(ValueType);
}

void FCbWriter::AddField(const FCbFieldView& Value)
{
	checkf(Value.HasValue(), TEXT("It is invalid to write a field with no value."));
	AddFieldValue(Value, FSharedBuffer());
}

void FCbWriter::AddField(const FCbField& Value)
{
	checkf(Value.HasValue(), TEXT("It is invalid to write a field with no value."));
	AddFieldValue(Value, Value.GetOuterBuffer());
}

FORCEINLINE void FCbWriter::BeginObjectOrArray(const EStateFlags Flags, const uint32 ReservedSize)
{
	// A named field already has its type byte. The type byte of any other field is appended along
	// with the reserved bytes.
	FState& State = *CurrentState;
	uint8* Reserved;
	if ((State.Flags & EStateFlags::Field) == EStateFlags::None)
	{
		State.Flags |= EStateFlags::Field;
		State.FieldType = AppendData(1 + ReservedSize);
		*State.FieldType = uint8(ECbFieldType::None);
		Reserved = State.FieldType + 1;
	}
	else
	{
#if DO_CHECK
		if (UNLIKELY((State.Flags & EStateFlags::Name) != EStateFlags::Name))
		{
			UE::CompactBinary::Private::ReportUnfinishedField(State.Flags, State.FieldType);
		}
#endif
		Reserved = AppendData(ReservedSize);
	}
	FMemory::Memzero(Reserved, ReservedSize);

	// Pushing a state can move the array out of its inline storage, which moves every state.
	CurrentState = &States.Emplace_GetRef();
	CurrentState->Flags = Flags;
	CurrentState->SizeByte = Reserved;
	CurrentState->ValueOffset = TotalDataSize;
}

void FCbWriter::BeginObject()
{
	BeginObjectOrArray(EStateFlags::Object, 1);
}

void FCbWriter::EndObject()
{
	checkf(States.Num() > 1 && (States.Last().Flags & EStateFlags::Object) == EStateFlags::Object,
		TEXT("It is invalid to end an object when an object is not at the top of the stack."));
	checkf((States.Last().Flags & EStateFlags::Field) == EStateFlags::None,
		TEXT("It is invalid to end an object until the previous field is finished."));
	EndObjectOrArray();
}

void FCbWriter::AddObject(const FCbObjectView& Value)
{
	AddFieldValue(Value.AsFieldView(), FSharedBuffer());
}

void FCbWriter::AddObject(const FCbObject& Value)
{
	AddFieldValue(Value.AsFieldView(), Value.GetOuterBuffer());
}

void FCbWriter::BeginArray()
{
	BeginObjectOrArray(EStateFlags::Array, 2);
}

void FCbWriter::EndArray()
{
	checkf(States.Num() > 1 && (States.Last().Flags & EStateFlags::Array) == EStateFlags::Array,
		TEXT("Invalid attempt to end an array when an array is not at the top of the stack."));
	checkf((States.Last().Flags & EStateFlags::Field) == EStateFlags::None,
		TEXT("It is invalid to end an array until the previous field is finished."));
	EndObjectOrArray();
}

void FCbWriter::EndObjectOrArray()
{
	using namespace UE::CompactBinary::Private;

	const FState State = States.Pop(EAllowShrinking::No);
	CurrentState = &States.Last();
	const bool bArray = (State.Flags & EStateFlags::Array) == EStateFlags::Array;
	const bool bUniform = IsUniformType(State.UniformType);
	const uint64 ValueOffset = State.ValueOffset;
	uint64 StoredSize = TotalDataSize - ValueOffset;
	int64 SaveSizeDelta = State.SaveSizeDelta;

	// A uniform object or array has the type byte of every field after the first removed. The
	// first field keeps its type byte, which becomes the field type stored by the container.
	uint64 DeferredRemovalCount = 0;
	if (bUniform && State.Count > 1)
	{
		// The field types are removed now if the fields are small, are stored contiguously, and
		// have no fixup within them, which leaves them stored exactly as they are saved.
		// Every fixup that was appended since the first field began has an offset within the fields.
		// The last fixup offset shows whether there are any. A fixup otherwise removes the
		// field types on save, when skipping them costs less than moving the fields does now.
		const uint64 RemovalCount = State.Count - 1;
		if (StoredSize <= GCbWriterMaxSizeToRemoveFieldTypesOnEnd &&
			StoredSize <= uint64(DataCursor - LastChunk->GetData()) &&
			LastFixupOffset < ValueOffset)
		{
			RemoveUniformTypesInPlace(DataCursor - StoredSize, DataCursor, State.UniformType);
			DataCursor -= RemovalCount;
			TotalDataSize -= RemovalCount;
			StoredSize -= RemovalCount;
		}
		else
		{
			DeferredRemovalCount = RemovalCount;
			SaveSizeDelta -= int64(RemovalCount);
		}
	}

	// Write the size, and the field count of an array, to their reserved bytes. The size of an
	// array includes its encoded field count.
	const uint32 ReservedByteCount = bArray ? 2 : 1;
	const uint32 CountByteCount = bArray ? MeasureVarUInt(State.Count) : 0;
	const uint64 Size = uint64(int64(StoredSize) + SaveSizeDelta) + CountByteCount;
	const uint32 SizeByteCount = MeasureVarUInt(Size);
	const uint32 ExpansionSize = SizeByteCount + CountByteCount - ReservedByteCount;
	*State.SizeByte = uint8(Size);
	if (bArray)
	{
		State.SizeByte[1] = uint8(State.Count);
	}
	if (ExpansionSize > 0)
	{
		// A size or count that does not fit has room made for it now by moving the fields, if they
		// are small, are stored contiguously after the reserved bytes, have no fixup within them,
		// and have free space after them, which leaves the object or array stored exactly as it
		// is saved. A fixup otherwise completes the low byte that was written above on save.
		if (DeferredRemovalCount == 0 &&
			StoredSize <= GCbWriterMaxSizeToMoveFieldsOnEnd &&
			StoredSize <= uint64(DataCursor - LastChunk->GetData()) &&
			State.SizeByte + ReservedByteCount == DataCursor - StoredSize &&
			LastFixupOffset < ValueOffset &&
			ExpansionSize <= uint64(FixupCursor - DataCursor))
		{
			uint8* const Fields = DataCursor - StoredSize;
			FMemory::Memmove(Fields + ExpansionSize, Fields, StoredSize);
			uint8* const CountBytes = State.SizeByte + WriteVarUInt(Size, State.SizeByte);
			if (bArray)
			{
				WriteVarUInt(State.Count, CountBytes);
			}
			DataCursor += ExpansionSize;
			TotalDataSize += ExpansionSize;
		}
		else
		{
			// Append fixups in ascending offset order to keep containers without earlier inner fixups
			// in the ordered fixup range on save instead of spilling into the late range.
			if (SizeByteCount > 1)
			{
				AppendFixup(MakeFixupHead(ECbWriterFixupType::WriteValue, ValueOffset - ReservedByteCount, LastFixupOffset), Size >> 8);
			}
			if (CountByteCount > 1)
			{
				AppendFixup(MakeFixupHead(ECbWriterFixupType::WriteValue, ValueOffset - 1, LastFixupOffset), State.Count >> 8);
			}
			SaveSizeDelta += ExpansionSize;
		}
	}
	if (DeferredRemovalCount > 0)
	{
		AppendFixup(MakeFixupHead(ECbWriterFixupType::RemoveUniformTypes, ValueOffset, LastFixupOffset), DeferredRemovalCount);
	}

	CurrentState->SaveSizeDelta += SaveSizeDelta;

	EndField(bArray
		? (bUniform ? ECbFieldType::UniformArray : ECbFieldType::Array)
		: (bUniform ? ECbFieldType::UniformObject : ECbFieldType::Object));
}

void FCbWriter::AddArray(const FCbArrayView& Value)
{
	AddFieldValue(Value.AsFieldView(), FSharedBuffer());
}

void FCbWriter::AddArray(const FCbArray& Value)
{
	AddFieldValue(Value.AsFieldView(), Value.GetOuterBuffer());
}

void FCbWriter::AddNull()
{
	BeginField();
	EndField(ECbFieldType::Null);
}

void FCbWriter::AddBinary(const void* const Value, const uint64 Size)
{
	BeginField();
	AppendVarUInt(Size);
	AppendData(Value, Size);
	EndField(ECbFieldType::Binary);
}

void FCbWriter::AddBinary(FUtf8StringView Name, const FSharedBuffer& Value)
{
	SetNameInline(Name);
	AddBinary(Value);
}

void FCbWriter::AddBinary(const FSharedBuffer& Buffer)
{
	const uint64 Size = Buffer.GetSize();
	if (AutoRTFM::IsClosed() || !Buffer.IsOwned() || Size < GCbWriterMinSizeToReferenceBuffer)
	{
		return AddBinary(Buffer.GetData(), Size);
	}
	BeginField();
	AppendVarUInt(Size);
	AppendBufferReferences(MakeArrayView(&Buffer, 1), Size);
	EndField(ECbFieldType::Binary);
}

void FCbWriter::AddBinary(FUtf8StringView Name, const FCompositeBuffer& Value)
{
	SetNameInline(Name);
	AddBinary(Value);
}

void FCbWriter::AddBinary(const FCompositeBuffer& Buffer)
{
	const uint64 Size = Buffer.GetSize();
	BeginField();
	AppendVarUInt(Size);
	const TConstArrayView<FSharedBuffer> Segments = Buffer.GetSegments();
	if (!AutoRTFM::IsClosed() && Buffer.IsOwned() && Size >= GCbWriterMinSizeToReferenceBuffer &&
		uint64(Segments.Num()) <= Size / GCbWriterMinAverageSegmentSizeToReferenceBuffer)
	{
		AppendBufferReferences(Segments, Size);
	}
	else
	{
		for (const FSharedBuffer& Segment : Segments)
		{
			AppendData(Segment.GetData(), Segment.GetSize());
		}
	}
	EndField(ECbFieldType::Binary);
}

void FCbWriter::AddString(const FUtf8StringView Value)
{
	BeginField();
	AppendVarUInt(uint64(Value.Len()));
	AppendData(Value.GetData(), uint64(Value.Len()) * sizeof(UTF8CHAR));
	EndField(ECbFieldType::String);
}

void FCbWriter::AddString(const FWideStringView Value)
{
	BeginField();
	const uint32 Size = uint32(FPlatformString::ConvertedLength<UTF8CHAR>(Value.GetData(), Value.Len()));
	AppendVarUInt(uint64(Size));
	if (Size > 0)
	{
		FPlatformString::Convert(reinterpret_cast<UTF8CHAR*>(AppendData(Size)), Size, Value.GetData(), Value.Len());
	}
	EndField(ECbFieldType::String);
}

void FCbWriter::AddInteger(const int32 Value)
{
	if (Value >= 0)
	{
		return AddInteger(uint32(Value));
	}
	BeginField();
	const uint32 Magnitude = ~uint32(Value);
	AppendVarUInt(Magnitude);
	EndField(ECbFieldType::IntegerNegative);
}

void FCbWriter::AddInteger(const int64 Value)
{
	if (Value >= 0)
	{
		return AddInteger(uint64(Value));
	}
	BeginField();
	AppendVarUInt(~uint64(Value));
	EndField(ECbFieldType::IntegerNegative);
}

void FCbWriter::AddInteger(const uint32 Value)
{
	BeginField();
	AppendVarUInt(uint64(Value));
	EndField(ECbFieldType::IntegerPositive);
}

void FCbWriter::AddInteger(const uint64 Value)
{
	BeginField();
	AppendVarUInt(Value);
	EndField(ECbFieldType::IntegerPositive);
}

void FCbWriter::AddFloat(const float Value)
{
	BeginField();
	const uint32 RawValue = NETWORK_ORDER32(reinterpret_cast<const uint32&>(Value));
	FMemory::Memcpy(AppendData(sizeof(uint32)), &RawValue, sizeof(uint32));
	EndField(ECbFieldType::Float32);
}

void FCbWriter::AddFloat(const double Value)
{
	const float Value32 = float(Value);
	if (Value == double(Value32))
	{
		return AddFloat(Value32);
	}
	AddUInt64(reinterpret_cast<const uint64&>(Value), ECbFieldType::Float64);
}

void FCbWriter::AddBool(const bool bValue)
{
	BeginField();
	EndField(bValue ? ECbFieldType::BoolTrue : ECbFieldType::BoolFalse);
}

void FCbWriter::AddHashValue(const FIoHash& Value, const ECbFieldType Type)
{
	BeginField();
	FMemory::Memcpy(AppendData(sizeof(FIoHash::ByteArray)), Value.GetBytes(), sizeof(FIoHash::ByteArray));
	EndField(Type);
}

void FCbWriter::AddObjectAttachment(const FIoHash& Value)
{
	AddHashValue(Value, ECbFieldType::ObjectAttachment);
}

void FCbWriter::AddBinaryAttachment(const FIoHash& Value)
{
	AddHashValue(Value, ECbFieldType::BinaryAttachment);
}

void FCbWriter::AddAttachment(const FCbAttachment& Attachment)
{
	AddHashValue(Attachment.GetHash(), ECbFieldType::BinaryAttachment);
}

void FCbWriter::AddHash(const FIoHash& Value)
{
	AddHashValue(Value, ECbFieldType::Hash);
}

void FCbWriter::AddUuid(const FGuid& Value)
{
	BeginField();
	uint8* Data = AppendData(4 * sizeof(uint32));
	for (const uint32 Component : {Value.A, Value.B, Value.C, Value.D})
	{
		const uint32 SwappedComponent = NETWORK_ORDER32(Component);
		FMemory::Memcpy(Data, &SwappedComponent, sizeof(uint32));
		Data += sizeof(uint32);
	}
	EndField(ECbFieldType::Uuid);
}

void FCbWriter::AddUInt64(const uint64 Value, const ECbFieldType Type)
{
	BeginField();
	const uint64 RawValue = NETWORK_ORDER64(Value);
	FMemory::Memcpy(AppendData(sizeof(uint64)), &RawValue, sizeof(uint64));
	EndField(Type);
}

void FCbWriter::AddDateTimeTicks(const int64 Ticks)
{
	AddUInt64(uint64(Ticks), ECbFieldType::DateTime);
}

void FCbWriter::AddDateTime(FUtf8StringView Name, FDateTime Value)
{
	SetNameInline(Name);
	AddDateTime(Value);
}

void FCbWriter::AddDateTime(const FDateTime Value)
{
	AddDateTimeTicks(Value.GetTicks());
}

void FCbWriter::AddTimeSpanTicks(const int64 Ticks)
{
	AddUInt64(uint64(Ticks), ECbFieldType::TimeSpan);
}

void FCbWriter::AddTimeSpan(FUtf8StringView Name, FTimespan Value)
{
	SetNameInline(Name);
	AddTimeSpan(Value);
}

void FCbWriter::AddTimeSpan(const FTimespan Value)
{
	AddTimeSpanTicks(Value.GetTicks());
}

void FCbWriter::AddObjectId(const FCbObjectId& Value)
{
	static_assert(sizeof(FCbObjectId) == 12, "FCbObjectId is expected to be 12 bytes.");
	BeginField();
	FMemory::Memcpy(AppendData(sizeof(FCbObjectId)), &Value, sizeof(FCbObjectId));
	EndField(ECbFieldType::ObjectId);
}

void FCbWriter::AddCustom(const uint64 TypeId, const FMemoryView Value)
{
	BeginField();
	AppendVarUInt(MeasureVarUInt(TypeId) + Value.GetSize());
	AppendVarUInt(TypeId);
	AppendData(Value.GetData(), Value.GetSize());
	EndField(ECbFieldType::CustomById);
}

void FCbWriter::AddCustom(const FUtf8StringView TypeName, const FMemoryView Value)
{
	checkf(!TypeName.IsEmpty(), TEXT("Field '%s' requires a non-empty type name for its custom type."), *WriteToString<64>(UE::CompactBinary::Private::GetActiveName(CurrentState->Flags, CurrentState->FieldType)));

	BeginField();
	const uint64 TypeNameLen = uint64(TypeName.Len());
	AppendVarUInt(MeasureVarUInt(TypeNameLen) + TypeNameLen + Value.GetSize());
	AppendVarUInt(TypeNameLen);
	AppendData(TypeName.GetData(), TypeNameLen * sizeof(UTF8CHAR));
	AppendData(Value.GetData(), Value.GetSize());
	EndField(ECbFieldType::CustomByName);
}

// The named-field functions write the name and the value with a single call into the writer.

void FCbWriter::AddField(const FUtf8StringView Name, const FCbFieldView& Value) { SetNameInline(Name); AddField(Value); }
void FCbWriter::AddField(const FUtf8StringView Name, const FCbField& Value) { SetNameInline(Name); AddField(Value); }
void FCbWriter::BeginObject(const FUtf8StringView Name) { SetNameInline(Name); BeginObject(); }
void FCbWriter::AddObject(const FUtf8StringView Name, const FCbObjectView& Value) { SetNameInline(Name); AddObject(Value); }
void FCbWriter::AddObject(const FUtf8StringView Name, const FCbObject& Value) { SetNameInline(Name); AddObject(Value); }
void FCbWriter::BeginArray(const FUtf8StringView Name) { SetNameInline(Name); BeginArray(); }
void FCbWriter::AddArray(const FUtf8StringView Name, const FCbArrayView& Value) { SetNameInline(Name); AddArray(Value); }
void FCbWriter::AddArray(const FUtf8StringView Name, const FCbArray& Value) { SetNameInline(Name); AddArray(Value); }
void FCbWriter::AddNull(const FUtf8StringView Name) { SetNameInline(Name); AddNull(); }
void FCbWriter::AddBinary(const FUtf8StringView Name, const void* Value, uint64 Size) { SetNameInline(Name); AddBinary(Value, Size); }
void FCbWriter::AddString(const FUtf8StringView Name, FUtf8StringView Value) { SetNameInline(Name); AddString(Value); }
void FCbWriter::AddString(const FUtf8StringView Name, FWideStringView Value) { SetNameInline(Name); AddString(Value); }
void FCbWriter::AddInteger(const FUtf8StringView Name, int32 Value) { SetNameInline(Name); AddInteger(Value); }
void FCbWriter::AddInteger(const FUtf8StringView Name, int64 Value) { SetNameInline(Name); AddInteger(Value); }
void FCbWriter::AddInteger(const FUtf8StringView Name, uint32 Value) { SetNameInline(Name); AddInteger(Value); }
void FCbWriter::AddInteger(const FUtf8StringView Name, uint64 Value) { SetNameInline(Name); AddInteger(Value); }
void FCbWriter::AddFloat(const FUtf8StringView Name, float Value) { SetNameInline(Name); AddFloat(Value); }
void FCbWriter::AddFloat(const FUtf8StringView Name, double Value) { SetNameInline(Name); AddFloat(Value); }
void FCbWriter::AddBool(const FUtf8StringView Name, bool bValue) { SetNameInline(Name); AddBool(bValue); }
void FCbWriter::AddObjectAttachment(const FUtf8StringView Name, const FIoHash& Value) { SetNameInline(Name); AddObjectAttachment(Value); }
void FCbWriter::AddBinaryAttachment(const FUtf8StringView Name, const FIoHash& Value) { SetNameInline(Name); AddBinaryAttachment(Value); }
void FCbWriter::AddAttachment(const FUtf8StringView Name, const FCbAttachment& Attachment) { SetNameInline(Name); AddAttachment(Attachment); }
void FCbWriter::AddHash(const FUtf8StringView Name, const FIoHash& Value) { SetNameInline(Name); AddHash(Value); }
void FCbWriter::AddUuid(const FUtf8StringView Name, const FGuid& Value) { SetNameInline(Name); AddUuid(Value); }
void FCbWriter::AddDateTimeTicks(const FUtf8StringView Name, int64 Ticks) { SetNameInline(Name); AddDateTimeTicks(Ticks); }
void FCbWriter::AddTimeSpanTicks(const FUtf8StringView Name, int64 Ticks) { SetNameInline(Name); AddTimeSpanTicks(Ticks); }
void FCbWriter::AddObjectId(const FUtf8StringView Name, const FCbObjectId& Value) { SetNameInline(Name); AddObjectId(Value); }
void FCbWriter::AddCustom(const FUtf8StringView FieldName, uint64 TypeId, FMemoryView Value) { SetNameInline(FieldName); AddCustom(TypeId, Value); }
void FCbWriter::AddCustom(const FUtf8StringView FieldName, FUtf8StringView TypeName, FMemoryView Value) { SetNameInline(FieldName); AddCustom(TypeName, Value); }

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

FCbWriter& FCbWriter::operator<<(const FDateTime Value)
{
	AddDateTime(Value);
	return *this;
}

FCbWriter& FCbWriter::operator<<(const FTimespan Value)
{
	AddTimeSpan(Value);
	return *this;
}

FCbWriter& FCbWriter::operator<<(const FString& Value)
{
	*this << FStringView(Value);
	return *this;
}

FCbWriter& FCbWriter::operator<<(const FAnsiString& Value)
{
	*this << FAnsiStringView(Value);
	return *this;
}

FCbWriter& FCbWriter::operator<<(const FUtf8String& Value)
{
	*this << FUtf8StringView(Value);
	return *this;
}

FCbWriter& FCbWriter::operator<<(FName Value)
{
	*this << WriteToUtf8String<FName::StringBufferSize>(Value).ToView();
	return *this;
}

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
