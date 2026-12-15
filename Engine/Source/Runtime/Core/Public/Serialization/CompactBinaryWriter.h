// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Concepts/Insertable.h"
#include "Concepts/Integral.h"
#include "Concepts/SameAs.h"
#include "Containers/Array.h"
#include "Containers/ContainersFwd.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "HAL/PlatformCrt.h"
#include "Memory/MemoryFwd.h"
#include "Memory/MemoryView.h"
#include "Serialization/CompactBinary.h"

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

class FArchive;
class FCbAttachment;
class FName;
struct FDateTime;
struct FGuid;
struct FTimespan;
template <uint32 InlineBufferSize> class TCbWriter;

namespace UE::CompactBinary::Private
{

struct FCbWriterChunk;
struct FCbWriterChunks;
enum class ECbWriterStateFlags : uint8;

class FCbWriterToken
{
	explicit FCbWriterToken() = default;
	template <uint32 InlineBufferSize> friend class ::TCbWriter;
};

} // UE::CompactBinary::Private

/**
 * A writer for compact binary object, arrays, and fields.
 *
 * The writer produces a sequence of fields that can be saved to a provided memory buffer or into
 * a new owned buffer. The typical use case is to write a single object, which can be accessed by
 * calling Save().AsObject() or Save(Buffer).AsObjectView().
 *
 * The writer will assert on most incorrect usage and will always produce valid compact binary if
 * provided with valid input. The writer does not check for invalid UTF-8 string encoding, object
 * fields with duplicate names, or invalid compact binary being copied from another source.
 *
 * It is most convenient to use the streaming API for the writer, as demonstrated in the example.
 *
 * When writing a small amount of compact binary data, TCbWriter can be more efficient as it uses
 * a fixed-size stack buffer for storage before spilling onto the heap.
 *
 * @see TCbWriter
 *
 * Example:
 *
 * FCbObject WriteObject()
 * {
 *     TCbWriter<256> Writer;
 *     Writer.BeginObject();
 *
 *     Writer << "Resize" << true;
 *     Writer << "MaxWidth" << 1024;
 *     Writer << "MaxHeight" << 1024;
 *
 *     Writer.BeginArray();
 *     Writer << "FormatA" << "FormatB" << "FormatC";
 *     Writer.EndArray();
 *
 *     Writer.EndObject();
 *     return Writer.Save().AsObject();
 * }
 */
class FCbWriter
{
public:
	CORE_API FCbWriter();
	CORE_API ~FCbWriter();

	FCbWriter(const FCbWriter&) = delete;
	FCbWriter& operator=(const FCbWriter&) = delete;

	/** Empty the writer without releasing any allocated memory. */
	CORE_API void Reset();

	/**
	 * Serialize the field(s) to an owned buffer and return it as an iterator.
	 *
	 * It is not valid to call this function in the middle of writing an object, array, or field.
	 * The writer remains valid for further use when this function returns.
	 */
	CORE_API FCbFieldIterator Save() const;

	/**
	 * Serialize the field(s) to memory.
	 *
	 * It is not valid to call this function in the middle of writing an object, array, or field.
	 * The writer remains valid for further use when this function returns.
	 *
	 * @param Buffer A mutable memory view to write to. Must be exactly GetSaveSize() bytes.
	 * @return An iterator for the field(s) written to the buffer.
	 */
	CORE_API FCbFieldViewIterator Save(FMutableMemoryView Buffer) const;

	/**
	 * Serialize the field(s) to an archive.
	 *
	 * It is not valid to call this function in the middle of writing an object, array, or field.
	 * The writer remains valid for further use when this function returns.
	 *
	 * @param Ar An archive to write to. Exactly GetSaveSize() bytes will be written.
	 */
	CORE_API void Save(FArchive& Ar) const;

	/**
	 * The size of buffer (in bytes) required to serialize the fields that have been written.
	 *
	 * It is not valid to call this function in the middle of writing an object, array, or field.
	 */
	CORE_API uint64 GetSaveSize() const;

	/**
	 * Sets the name of the next field to be written.
	 *
	 * It is not valid to call this function when writing a field inside an array.
	 * Names must be valid UTF-8 and must be unique within an object.
	 */
	CORE_API FCbWriter& SetName(FUtf8StringView Name);

	/** Copy the value (not the name) of an existing field. */
	CORE_API void AddField(FUtf8StringView Name, const FCbFieldView& Value);
	CORE_API void AddField(const FCbFieldView& Value);
	/** Copy the value (not the name) of an existing field. Holds a reference if owned. */
	CORE_API void AddField(FUtf8StringView Name, const FCbField& Value);
	CORE_API void AddField(const FCbField& Value);

	/** Begin a new object. Must have a matching call to EndObject. */
	CORE_API void BeginObject(FUtf8StringView Name);
	CORE_API void BeginObject();
	/** End an object after its fields have been written. */
	CORE_API void EndObject();

	/** Copy the value (not the name) of an existing object. */
	CORE_API void AddObject(FUtf8StringView Name, const FCbObjectView& Value);
	CORE_API void AddObject(const FCbObjectView& Value);
	/** Copy the value (not the name) of an existing object. Holds a reference if owned. */
	CORE_API void AddObject(FUtf8StringView Name, const FCbObject& Value);
	CORE_API void AddObject(const FCbObject& Value);

	/** Begin a new array. Must have a matching call to EndArray. */
	CORE_API void BeginArray(FUtf8StringView Name);
	CORE_API void BeginArray();
	/** End an array after its fields have been written. */
	CORE_API void EndArray();

	/** Copy the value (not the name) of an existing array. */
	CORE_API void AddArray(FUtf8StringView Name, const FCbArrayView& Value);
	CORE_API void AddArray(const FCbArrayView& Value);
	/** Copy the value (not the name) of an existing array. Holds a reference if owned. */
	CORE_API void AddArray(FUtf8StringView Name, const FCbArray& Value);
	CORE_API void AddArray(const FCbArray& Value);

	/** Write a null field. */
	CORE_API void AddNull(FUtf8StringView Name);
	CORE_API void AddNull();

	/** Write a binary field by copying Size bytes from Value. */
	CORE_API void AddBinary(FUtf8StringView Name, const void* Value, uint64 Size);
	CORE_API void AddBinary(const void* Value, uint64 Size);
	/** Write a binary field by copying the view. */
	UE_REWRITE void AddBinary(FUtf8StringView Name, FMemoryView Value) { AddBinary(Name, Value.GetData(), Value.GetSize()); }
	UE_REWRITE void AddBinary(FMemoryView Value) { AddBinary(Value.GetData(), Value.GetSize()); }
	/** Write a binary field by copying the buffer. Holds a reference if owned. */
	CORE_API void AddBinary(FUtf8StringView Name, const FSharedBuffer& Value);
	CORE_API void AddBinary(const FSharedBuffer& Value);
	CORE_API void AddBinary(FUtf8StringView Name, const FCompositeBuffer& Value);
	CORE_API void AddBinary(const FCompositeBuffer& Value);

	/** Write a string field by copying the UTF-8 value. */
	CORE_API void AddString(FUtf8StringView Name, FUtf8StringView Value);
	CORE_API void AddString(FUtf8StringView Value);
	/** Write a string field by converting the UTF-16 value to UTF-8. */
	CORE_API void AddString(FUtf8StringView Name, FWideStringView Value);
	CORE_API void AddString(FWideStringView Value);

	/** Write an integer field. */
	CORE_API void AddInteger(FUtf8StringView Name, int32 Value);
	CORE_API void AddInteger(int32 Value);
	/** Write an integer field. */
	CORE_API void AddInteger(FUtf8StringView Name, int64 Value);
	CORE_API void AddInteger(int64 Value);
	/** Write an integer field. */
	CORE_API void AddInteger(FUtf8StringView Name, uint32 Value);
	CORE_API void AddInteger(uint32 Value);
	/** Write an integer field. */
	CORE_API void AddInteger(FUtf8StringView Name, uint64 Value);
	CORE_API void AddInteger(uint64 Value);

	/** Write a float field from a 32-bit float value. */
	CORE_API void AddFloat(FUtf8StringView Name, float Value);
	CORE_API void AddFloat(float Value);
	/** Write a float field from a 64-bit float value. */
	CORE_API void AddFloat(FUtf8StringView Name, double Value);
	CORE_API void AddFloat(double Value);

	/** Write a bool field. */
	CORE_API void AddBool(FUtf8StringView Name, bool bValue);
	CORE_API void AddBool(bool bValue);

	/** Write a field referencing an object attachment by its hash. */
	CORE_API void AddObjectAttachment(FUtf8StringView Name, const FIoHash& Value);
	CORE_API void AddObjectAttachment(const FIoHash& Value);
	/** Write a field referencing a binary attachment by its hash. */
	CORE_API void AddBinaryAttachment(FUtf8StringView Name, const FIoHash& Value);
	CORE_API void AddBinaryAttachment(const FIoHash& Value);
	/** Write a field referencing the attachment by its hash. */
	CORE_API void AddAttachment(FUtf8StringView Name, const FCbAttachment& Attachment);
	CORE_API void AddAttachment(const FCbAttachment& Attachment);

	/** Write a hash field. */
	CORE_API void AddHash(FUtf8StringView Name, const FIoHash& Value);
	CORE_API void AddHash(const FIoHash& Value);
	/** Write a UUID field. */
	CORE_API void AddUuid(FUtf8StringView Name, const FGuid& Value);
	CORE_API void AddUuid(const FGuid& Value);

	/** Write a date/time field with the specified count of 100ns ticks since the epoch. */
	CORE_API void AddDateTimeTicks(FUtf8StringView Name, int64 Ticks);
	CORE_API void AddDateTimeTicks(int64 Ticks);

	/** Write a date/time field. */
	CORE_API void AddDateTime(FUtf8StringView Name, FDateTime Value);
	CORE_API void AddDateTime(FDateTime Value);

	/** Write a time span field with the specified count of 100ns ticks. */
	CORE_API void AddTimeSpanTicks(FUtf8StringView Name, int64 Ticks);
	CORE_API void AddTimeSpanTicks(int64 Ticks);

	/** Write a time span field. */
	CORE_API void AddTimeSpan(FUtf8StringView Name, FTimespan Value);
	CORE_API void AddTimeSpan(FTimespan Value);

	/** Write an ObjectId field. */
	CORE_API void AddObjectId(FUtf8StringView Name, const FCbObjectId& Value);
	CORE_API void AddObjectId(const FCbObjectId& Value);

	/** Write a custom field with an integer sub-type identifier. */
	CORE_API void AddCustom(FUtf8StringView FieldName, uint64 TypeId, FMemoryView Value);
	CORE_API void AddCustom(uint64 TypeId, FMemoryView Value);

	/** Write a custom field with a string sub-type identifier. */
	CORE_API void AddCustom(FUtf8StringView FieldName, FUtf8StringView TypeName, FMemoryView Value);
	CORE_API void AddCustom(FUtf8StringView TypeName, FMemoryView Value);

protected:
	/**
	 * Use the externally-owned memory as the first chunk of storage.
	 *
	 * The memory must remain valid until the writer is destroyed and is never freed by the writer.
	 * The memory is ignored if it is too small to be useful as a chunk.
	 */
	CORE_API FCbWriter(void* ExternalBuffer, uint32 ExternalBufferSize, UE::CompactBinary::Private::FCbWriterToken);

private:
	using FChunk = UE::CompactBinary::Private::FCbWriterChunk;
	using EStateFlags = UE::CompactBinary::Private::ECbWriterStateFlags;

	/** Begin writing a field. May be called twice for named fields. */
	void BeginField();

	/** Finish writing a field by writing its type. */
	void EndField(ECbFieldType Type);

	/** Set the field name if valid in this state, otherwise write add a string field. */
	CORE_API void SetNameOrAddString(FUtf8StringView NameOrValue);

	/** Inline implementation of setting the name of the next field to be written. */
	void SetNameInline(FUtf8StringView Name);

	/** Add a field with the value of an existing field, referencing its buffer when owned and large. */
	void AddFieldValue(const FCbFieldView& Value, const FSharedBuffer& OuterBuffer);

	/** Begin an object or array field, reserving the size byte and, for an array, the count byte. */
	void BeginObjectOrArray(EStateFlags Flags, uint32 ReservedSize);

	/** End the object or array at the top of the stack by writing its size, count, and fixups. */
	void EndObjectOrArray();

	/** Write a hash field of the given type. */
	void AddHashValue(const FIoHash& Value, ECbFieldType Type);

	/** Write a field of the given type with a big-endian 64-bit value. */
	void AddUInt64(uint64 Value, ECbFieldType Type);

	/** Make the last chunk one that has capacity for at least MinCapacity contiguous bytes. */
	void AddChunk(uint64 MinCapacity);

	/** Point the data and fixup cursors at the unused region of the chunk, which becomes the last chunk. */
	void SetChunkCursors(FChunk* Chunk);

	/** Store the sizes that the cursors track into the last chunk, before it stops being the last. */
	void FlushLastChunk();

	/** A view of the chunks for the functions that read them. */
	UE::CompactBinary::Private::FCbWriterChunks GetChunks() const;

	/** Reserve a contiguous region of data in the last chunk and return a pointer to write to it. */
	uint8* AppendData(uint64 Size);

	/** Append data that may be split across multiple chunks. */
	void AppendData(const void* Data, uint64 Size);

	/** Append data that does not fit in the last chunk. */
	void AppendDataAcrossChunks(const void* Data, uint64 Size);

	/** Append a VarUInt encoding of the value to the data. */
	void AppendVarUInt(uint64 Value);

	/** Store references to the non-empty buffers along with a fixup to copy their contents on save. */
	void AppendBufferReferences(TConstArrayView<FSharedBuffer> Buffers, uint64 TotalSize);

	/** Append a fixup record with a head and a value, each encoded as a backward VarUInt. */
	void AppendFixup(uint64 Head, uint64 Value);

	/** State of the object, array, or top-level field being written. */
	struct FState
	{
		EStateFlags Flags{};
		/** The type of the fields in the sequence if uniform, otherwise None. */
		ECbFieldType UniformType{};
		/** The reserved byte to write the type of the current field to, followed by its name, if any. */
		uint8* FieldType{};
		/** The number of fields written in this state. */
		uint64 Count{};
		/** The size on save of the fields written in this state, minus their stored size. */
		int64 SaveSizeDelta{};
		/** The reserved size byte of the object or array, followed by the reserved count byte of an array. */
		uint8* SizeByte{};
		/** The offset within the written data of the first field of the object or array. */
		uint64 ValueOffset{};
	};

	// Fields are stored as a sequence of bytes in a chain of chunks.
	// Field data grows forward in each chunk and fixup data grows backward from the end.
	// Fixups record object array sizes and array field counts that did not fit in their reserved byte,
	// field types to remove from uniform objects and uniform arrays, and references to owned buffers
	// that are stored within the field data.
	// Fixups are applied when saving, allowing fields to be written sequentially with no reallocation
	// and no moves of written data, other than within a small object or array when it ends,
	// to make room for a size or count that does not fit in its reserved byte,
	// and to remove the field types of one that is uniform.
	FChunk* FirstChunk = nullptr;
	FChunk* LastChunk = nullptr;
	// The unused region of the last chunk, which data fills from the front and fixups from the back.
	// Appending only touches these, and the sizes they track are stored into the chunk when the last
	// chunk changes and before the chunks are read, which keeps the chunk header out of every write.
	uint8* DataCursor = nullptr;
	uint8* FixupCursor = nullptr;
	/** The total size of the data stored in the chunks, prior to applying fixups. */
	uint64 TotalDataSize = 0;
	/** The total count of fixup records stored in the chunks. */
	uint64 FixupCount = 0;
	/** The total count of buffer reference fixup records stored in the chunks. */
	uint64 BufferReferenceCount = 0;
	/** The offset of the previous fixup, which fixup offsets are stored as a delta from. */
	uint64 LastFixupOffset = 0;
	/** The capacity of the next chunk to allocate. */
	uint32 NextChunkCapacity = 0;
	// Four inline states cover the top level plus three nested objects or arrays.
	TArray<FState, TInlineAllocator<4>> States;
	/** The last element of States, which every field access uses and which is never empty. */
	FState* CurrentState = nullptr;

public:
	/** Write the field name if valid in this state, otherwise write the string value. */
	UE_REWRITE FCbWriter& operator<<(FUtf8StringView NameOrValue)
	{
		SetNameOrAddString(NameOrValue);
		return *this;
	}

	/** Write the field name if valid in this state, otherwise write the string value. */
	UE_REWRITE FCbWriter& operator<<(const ANSICHAR* NameOrValue)
	{
		return *this << FAnsiStringView(NameOrValue);
	}

	/** Write the field name if valid in this state, otherwise write the string value. */
	UE_REWRITE FCbWriter& operator<<(const UTF8CHAR* NameOrValue)
	{
		return *this << FUtf8StringView(NameOrValue);
	}

	UE_REWRITE FCbWriter& operator<<(const FCbFieldView& Value)
	{
		AddField(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbField& Value)
	{
		AddField(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbObjectView& Value)
	{
		AddObject(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbObject& Value)
	{
		AddObject(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbArrayView& Value)
	{
		AddArray(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbArray& Value)
	{
		AddArray(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(TYPE_OF_NULLPTR)
	{
		AddNull();
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(FWideStringView Value)
	{
		AddString(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const WIDECHAR* Value)
	{
		AddString(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(int32 Value)
	{
		AddInteger(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(int64 Value)
	{
		AddInteger(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(uint32 Value)
	{
		AddInteger(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(uint64 Value)
	{
		AddInteger(Value);
		return *this;
	}

	template <UE::CIntegral SizeType>
		requires (UE::CSameAs<SizeType, SIZE_T> && !UE::CSameAs<SizeType, uint64> && !UE::CSameAs<SizeType, uint32>)
	UE_REWRITE FCbWriter& operator<<(SizeType Value)
	{
		AddInteger(static_cast<uint64>(Value));
		return *this;
	}

	template <UE::CIntegral SignedSizeType>
		requires (UE::CSameAs<SignedSizeType, SSIZE_T> && !UE::CSameAs<SignedSizeType, int64> && !UE::CSameAs<SignedSizeType, int32>)
	UE_REWRITE FCbWriter& operator<<(SignedSizeType Value)
	{
		AddInteger(static_cast<int64>(Value));
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(float Value)
	{
		AddFloat(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(double Value)
	{
		AddFloat(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(bool Value)
	{
		AddBool(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FCbAttachment& Attachment)
	{
		AddAttachment(Attachment);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FIoHash& Value)
	{
		AddHash(Value);
		return *this;
	}

	UE_REWRITE FCbWriter& operator<<(const FGuid& Value)
	{
		AddUuid(Value);
		return *this;
	}

	CORE_API FCbWriter& operator<<(FDateTime Value);
	CORE_API FCbWriter& operator<<(FTimespan Value);

	UE_REWRITE FCbWriter& operator<<(const FCbObjectId& Value)
	{
		AddObjectId(Value);
		return *this;
	}

	CORE_API FCbWriter& operator<<(const FString& Value);
	CORE_API FCbWriter& operator<<(const FAnsiString& Value);
	CORE_API FCbWriter& operator<<(const FUtf8String& Value);
	CORE_API FCbWriter& operator<<(FName Value);

	template <typename T, typename Allocator>
		requires UE::CInsertable<FCbWriter, const T>
	inline FCbWriter& operator<<(const TArray<T, Allocator>& Value)
	{
		BeginArray();
		for (const T& Element : Value)
		{
			*this << Element;
		}
		EndArray();
		return *this;
	}
};

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * A writer for compact binary object, arrays, and fields that uses a fixed-size stack buffer.
 *
 * @see FCbWriter
 */
template <uint32 InlineBufferSize>
class TCbWriter final : public FCbWriter
{
public:
	inline TCbWriter()
		: FCbWriter(Buffer, InlineBufferSize, UE::CompactBinary::Private::FCbWriterToken())
	{
	}

	TCbWriter(const TCbWriter&) = delete;
	TCbWriter& operator=(const TCbWriter&) = delete;

private:
	// An array cannot be empty. The writer is given the requested size and ignores the extra byte.
	alignas(8) uint8 Buffer[InlineBufferSize > 0 ? InlineBufferSize : 1];
};

///////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
