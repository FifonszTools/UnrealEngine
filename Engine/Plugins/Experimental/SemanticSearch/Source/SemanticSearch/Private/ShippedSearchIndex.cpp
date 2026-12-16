// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShippedSearchIndex.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "SemanticSearchIndexing.h"
#include "SemanticSearchModule.h"

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Algo/StableSort.h"
#include "Async/MappedFileHandle.h"
#include "Misc/AsciiSet.h"
#include "Compression/OodleDataCompression.h"
#include "Containers/StringConv.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Hash/xxhash.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "Misc/ScopeRWLock.h"
#include "Templates/SharedPointer.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/VarInt.h"
#include "Tasks/Task.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"

namespace UE::SemanticSearch::Private
{

static constexpr uint32 ShippedIndexMagic = 0x58495353; // "SSIX"
static constexpr uint32 ShippedIndexVersion = 2;

/*
 * Version 2 layout. Integers are little endian, varints are those of Serialization/VarInt.h, and every section
 * holds the records in the same order: sorted by object path, case-sensitive.
 *
 * Header: Magic, Version, RecordCount, SectionCount (uint32 each), ContentId (uint64), then SectionCount directory
 * entries of Kind, Tag (uint32 each), Offset, Size (uint64 each, Offset from the start of the file), then the XXH64
 * of all of that. Readers skip sections whose kind and tag they don't know.
 *
 * ContentId is the XXH64 of the raw path blocks, the codes and the raw text blocks. The hashes of the block tables,
 * the blocks and the vector set are the XXH64 of the ContentId followed by the bytes they check, so bytes read from a
 * file with other content fail their check.
 *
 * Paths and Text sections: TableHash (uint64), RecordsPerBlock, BlockCount (uint32 each), BlockCount + 1 offsets of
 * the blocks from the end of the table (uint32), BlockCount raw sizes (uint32), BlockCount block hashes (uint64),
 * then the Oodle blocks. TableHash checks the rest of the table, and a block hash checks a compressed block.
 * - Paths (tag 0): per record a varint (SharedPrefix << 1 | bNameElided) and a string. The path is the first
 *   SharedPrefix characters of the previous path of the block, then the string, then, with bNameElided, a '.' and
 *   the last segment of the package path (/Game/Foo/Bar.Bar is stored as /Game/Foo/Bar).
 * - Text (tag: language, 0 for the only one today): per record the caption, a varint keyword count, the keywords.
 * A string is a varint (Count << 1 | bUtf16), then Count bytes of UTF-8, or Count UTF-16 code units for a string
 * that doesn't survive UTF-8 (unpaired surrogates).
 *
 * Vector set (tag: set kind, 0 for the embeddings the provider in the header made): CodebookHash (20 bytes),
 * Dimension, CodeSize, ProviderConfigHash (32 bits each), the hash of those fields and the codes (uint64), then
 * RecordCount x CodeSize bytes of PQ codes, uncompressed.
 */
enum class EShippedIndexSection : uint32
{
	Paths = 1,
	VectorSet = 2,
	Text = 3,
};

static constexpr uint32 PathsTag = 0;
static constexpr uint32 DefaultLanguageTag = 0;
static constexpr uint32 ProviderVectorSetTag = 0;

/** Paths are read sequentially, so several loader batches can share a compression block. */
static constexpr int32 PathBlockRecords = 8192;
/** Small enough that reading one caption stays cheap. */
static constexpr int32 TextBlockRecords = 192;
static constexpr FOodleDataCompression::ECompressionLevel ShippedIndexCompressionLevel = FOodleDataCompression::ECompressionLevel::Optimal3;

static constexpr int64 FixedHeaderBytes = 4 * sizeof(uint32) + sizeof(uint64);
static constexpr int64 SectionEntryBytes = 2 * sizeof(uint32) + 2 * sizeof(uint64);
static constexpr int64 BlockTableCountsBytes = sizeof(uint64) + 2 * sizeof(uint32);
static constexpr int64 VectorSetFieldsBytes = sizeof(FIoHash::ByteArray) + 3 * sizeof(uint32);

/** Bounds on what the reader accepts, so a corrupt size can't make it allocate much. */
static constexpr int32 MaxSections = 64;
static constexpr int32 MaxRecordsPerBlock = 64 * 1024;
static constexpr int32 MaxRawBlockBytes = 16 * 1024 * 1024;
static constexpr int32 MaxCodeSize = 4096;
static constexpr int32 MaxObjectPathLen = 16 * 1024;

static_assert(PLATFORM_LITTLE_ENDIAN, "The shipped index is read and written with memcpy");
static_assert(sizeof(TCHAR) == sizeof(UTF16CHAR), "The shipped index stores strings as UTF-16 code units when UTF-8 can't hold them");

/** Where the records the last load added are in the file, by asset index ID. */
struct FShippedCaptionLookup
{
	FString Path;
	/** the added assets' IDs in increasing order, the index of each one's record, and the text blocks. */
	TArray<int64> AssetIDs;
	TArray<int32> RecordIndices;
	FShippedIndexBlocks TextBlocks;
};

static FRWLock GShippedCaptionLookupLock;
static TSharedPtr<const FShippedCaptionLookup, ESPMode::ThreadSafe> GShippedCaptionLookup;

static void SetShippedCaptionLookup(TSharedPtr<const FShippedCaptionLookup, ESPMode::ThreadSafe> Lookup)
{
	FWriteScopeLock Lock(GShippedCaptionLookupLock);
	GShippedCaptionLookup = MoveTemp(Lookup);
}

template <typename T>
static void AppendPod(TArray<uint8>& Out, T Value)
{
	Out.Append(reinterpret_cast<const uint8*>(&Value), sizeof(T));
}

template <typename T>
static T ReadPod(const uint8* Data)
{
	T Value;
	FMemory::Memcpy(&Value, Data, sizeof(T));
	return Value;
}

static void AppendVarUInt(TArray<uint8>& Out, uint64 Value)
{
	uint8 Buffer[9];
	Out.Append(Buffer, WriteVarUInt(Value, Buffer));
}

static uint64 HashShippedBytes(uint64 ContentId, TConstArrayView<uint8> Bytes, TConstArrayView<uint8> MoreBytes = {})
{
	FXxHash64Builder Builder;
	Builder.Update(&ContentId, sizeof(ContentId));
	Builder.Update(Bytes.GetData(), Bytes.Num());
	Builder.Update(MoreBytes.GetData(), MoreBytes.Num());
	return Builder.Finalize().Hash;
}

static void AppendVectorSetFields(TArray<uint8>& Out, const FShippedIndexHeader& Header)
{
	Out.Append(Header.CodebookHash.GetBytes(), sizeof(FIoHash::ByteArray));
	AppendPod(Out, Header.Dimension);
	AppendPod(Out, Header.CodeSize);
	AppendPod(Out, Header.ProviderConfigHash);
}

/** Bounds-checked reads from a decompressed block. */
struct FShippedByteCursor
{
	TConstArrayView<uint8> Bytes;
	int64 Position = 0;

	int64 GetRemaining() const
	{
		return Bytes.Num() - Position;
	}

	bool ReadVarUInt(uint64& OutValue)
	{
		if (Position >= Bytes.Num() || MeasureVarUInt(Bytes.GetData() + Position) > GetRemaining())
		{
			return false;
		}
		uint32 ByteCount = 0;
		OutValue = ::ReadVarUInt(Bytes.GetData() + Position, ByteCount);
		Position += ByteCount;
		return true;
	}

	/** Returns the next Count bytes, or null if fewer are left. */
	const uint8* Take(uint64 Count)
	{
		if (Count > static_cast<uint64>(GetRemaining()))
		{
			return nullptr;
		}
		const uint8* Data = Bytes.GetData() + Position;
		Position += static_cast<int64>(Count);
		return Data;
	}
};

/** Reads a string's header and returns its bytes, or null if the block is too short for them. */
static const uint8* TakeShippedString(FShippedByteCursor& Cursor, int32& OutCount, bool& bOutUtf16)
{
	uint64 StringHeader = 0;
	if (!Cursor.ReadVarUInt(StringHeader))
	{
		return nullptr;
	}
	const uint64 Count = StringHeader >> 1;
	bOutUtf16 = (StringHeader & 1) != 0;
	if (Count > static_cast<uint64>(Cursor.GetRemaining()))
	{
		return nullptr;
	}
	OutCount = static_cast<int32>(Count);
	return Cursor.Take(bOutUtf16 ? Count * sizeof(UTF16CHAR) : Count);
}

static bool ReadShippedString(FShippedByteCursor& Cursor, FString& Out)
{
	int32 Count = 0;
	bool bUtf16 = false;
	const uint8* Data = TakeShippedString(Cursor, Count, bUtf16);
	if (!Data)
	{
		return false;
	}
	TArray<TCHAR, FString::AllocatorType>& Chars = Out.GetCharArray();
	if (Count == 0)
	{
		Chars.Reset();
		return true;
	}
	Chars.SetNumUninitialized(Count + 1, EAllowShrinking::No);
	TCHAR* Dest = Chars.GetData();
	int32 Len = Count;
	if (bUtf16)
	{
		FMemory::Memcpy(Dest, Data, Count * sizeof(TCHAR));
	}
	else
	{
		uint8 AllBits = 0;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Dest[Index] = static_cast<TCHAR>(Data[Index]);
			AllBits |= Data[Index];
		}
		if (AllBits & 0x80)
		{
			// UTF-16 never takes more code units than UTF-8 takes bytes
			const TCHAR* End = FPlatformString::Convert(Dest, Count, reinterpret_cast<const UTF8CHAR*>(Data), Count);
			if (!End)
			{
				return false;
			}
			Len = static_cast<int32>(End - Dest);
		}
	}
	Dest[Len] = TEXT('\0');
	Chars.SetNum(Len + 1, EAllowShrinking::No);
	return true;
}

static bool SkipShippedString(FShippedByteCursor& Cursor)
{
	int32 Count = 0;
	bool bUtf16 = false;
	return TakeShippedString(Cursor, Count, bUtf16) != nullptr;
}

static void AppendShippedString(TArray<uint8>& Out, FStringView Text)
{
	bool bAscii = true;
	for (TCHAR Char : Text)
	{
		bAscii &= static_cast<uint32>(Char) < 0x80;
	}
	if (bAscii)
	{
		AppendVarUInt(Out, static_cast<uint64>(Text.Len()) << 1);
		const int32 Start = Out.AddUninitialized(Text.Len());
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			Out[Start + Index] = static_cast<uint8>(Text[Index]);
		}
		return;
	}

	// Unpaired surrogates don't survive UTF-8, so such strings keep their UTF-16 code units
	const FTCHARToUTF8 Utf8(Text.GetData(), Text.Len());
	const FUTF8ToTCHAR RoundTrip(Utf8.Get(), Utf8.Length());
	if (FStringView(RoundTrip.Get(), RoundTrip.Length()).Equals(Text, ESearchCase::CaseSensitive))
	{
		AppendVarUInt(Out, static_cast<uint64>(Utf8.Length()) << 1);
		Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}
	else
	{
		AppendVarUInt(Out, (static_cast<uint64>(Text.Len()) << 1) | 1);
		Out.Append(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len() * sizeof(TCHAR));
	}
}

static bool ReadShippedText(FShippedByteCursor& Cursor, FString& OutCaption, TArray<FString>& OutKeywords)
{
	uint64 KeywordCount = 0;
	// A keyword takes at least a byte, which bounds the count
	if (!ReadShippedString(Cursor, OutCaption) || !Cursor.ReadVarUInt(KeywordCount) || KeywordCount > static_cast<uint64>(Cursor.GetRemaining()))
	{
		return false;
	}
	OutKeywords.SetNum(static_cast<int32>(KeywordCount));
	for (FString& Keyword : OutKeywords)
	{
		if (!ReadShippedString(Cursor, Keyword))
		{
			return false;
		}
	}
	return true;
}

static bool SkipShippedText(FShippedByteCursor& Cursor)
{
	uint64 KeywordCount = 0;
	if (!SkipShippedString(Cursor) || !Cursor.ReadVarUInt(KeywordCount) || KeywordCount > static_cast<uint64>(Cursor.GetRemaining()))
	{
		return false;
	}
	for (uint64 Keyword = 0; Keyword < KeywordCount; ++Keyword)
	{
		if (!SkipShippedString(Cursor))
		{
			return false;
		}
	}
	return true;
}

/** Length of the object path without ".Name" when Name repeats the last segment of the package path. */
static int32 GetStoredObjectPathLen(FStringView ObjectPath)
{
	int32 Dot = INDEX_NONE;
	int32 Slash = INDEX_NONE;
	if (ObjectPath.FindLastChar(TEXT('.'), Dot) && ObjectPath.FindLastChar(TEXT('/'), Slash) && Slash < Dot && Dot + 1 < ObjectPath.Len()
		&& ObjectPath.RightChop(Dot + 1).Equals(ObjectPath.Mid(Slash + 1, Dot - Slash - 1), ESearchCase::CaseSensitive))
	{
		return Dot;
	}
	return ObjectPath.Len();
}

/** Compresses the raw blocks of a Paths or Text section and appends the section. */
static bool AppendBlockSection(
	TArray<uint8>& Out,
	TConstArrayView<TArray<uint8>> RawBlocks,
	int32 RecordsPerBlock,
	uint64 ContentId,
	FOodleDataCompression::ECompressor Compressor)
{
	TArray<TArray<uint8>> CompressedBlocks;
	CompressedBlocks.SetNum(RawBlocks.Num());
	uint64 DataBytes = 0;
	for (int32 BlockIndex = 0; BlockIndex < RawBlocks.Num(); ++BlockIndex)
	{
		const TArray<uint8>& Raw = RawBlocks[BlockIndex];
		TArray<uint8>& Block = CompressedBlocks[BlockIndex];
		if (Raw.Num() > MaxRawBlockBytes)
		{
			return false;
		}
		Block.SetNumUninitialized(static_cast<int32>(FOodleDataCompression::CompressedBufferSizeNeeded(Raw.Num())));
		const int64 Size = FOodleDataCompression::Compress(Block.GetData(), Block.Num(), Raw.GetData(), Raw.Num(),
			Compressor, ShippedIndexCompressionLevel);
		if (Size <= 0)
		{
			return false;
		}
		Block.SetNum(static_cast<int32>(Size));
		DataBytes += Size;
	}
	if (DataBytes > MAX_uint32)
	{
		return false;
	}

	const int32 TableStart = Out.Num();
	AppendPod(Out, uint64(0));
	AppendPod(Out, static_cast<uint32>(RecordsPerBlock));
	AppendPod(Out, static_cast<uint32>(RawBlocks.Num()));
	uint32 Offset = 0;
	for (const TArray<uint8>& Block : CompressedBlocks)
	{
		AppendPod(Out, Offset);
		Offset += Block.Num();
	}
	AppendPod(Out, Offset);
	for (const TArray<uint8>& Raw : RawBlocks)
	{
		AppendPod(Out, static_cast<uint32>(Raw.Num()));
	}
	for (const TArray<uint8>& Block : CompressedBlocks)
	{
		AppendPod(Out, HashShippedBytes(ContentId, Block));
	}
	const uint64 TableHash = HashShippedBytes(ContentId, MakeArrayView(Out).RightChop(TableStart + sizeof(uint64)));
	FMemory::Memcpy(Out.GetData() + TableStart, &TableHash, sizeof(TableHash));
	for (const TArray<uint8>& Block : CompressedBlocks)
	{
		Out.Append(Block);
	}
	return true;
}

/** Reads and decompresses a block of a Paths or Text section. */
static bool DecodeShippedBlock(IFileHandle& File, const FShippedIndexBlocks& Blocks, int32 BlockIndex, TArray<uint8>& Compressed,
	FShippedIndexReader::FBlock& OutBlock)
{
	OutBlock.Index = INDEX_NONE;
	if (BlockIndex < 0 || BlockIndex >= Blocks.RawSizes.Num())
	{
		return false;
	}
	const uint32 Begin = Blocks.Offsets[BlockIndex];
	Compressed.SetNumUninitialized(static_cast<int32>(Blocks.Offsets[BlockIndex + 1] - Begin), EAllowShrinking::No);
	OutBlock.Raw.SetNumUninitialized(static_cast<int32>(Blocks.RawSizes[BlockIndex]), EAllowShrinking::No);
	if (!File.Seek(Blocks.DataOffset + Begin) || !File.Read(Compressed.GetData(), Compressed.Num())
		|| HashShippedBytes(Blocks.ContentId, Compressed) != Blocks.Hashes[BlockIndex]
		|| !FOodleDataCompression::Decompress(OutBlock.Raw.GetData(), OutBlock.Raw.Num(), Compressed.GetData(), Compressed.Num()))
	{
		return false;
	}
	OutBlock.Index = BlockIndex;
	OutBlock.NextRecord = BlockIndex * Blocks.RecordsPerBlock;
	OutBlock.Position = 0;
	return true;
}

/** After a block's last record, checks that nothing is left in it. */
static bool FinishShippedRecord(const FShippedIndexBlocks& Blocks, FShippedIndexReader::FBlock& Block, const FShippedByteCursor& Cursor)
{
	Block.Position = Cursor.Position;
	++Block.NextRecord;
	const bool bLastInBlock = Block.NextRecord % Blocks.RecordsPerBlock == 0 || Block.NextRecord == Blocks.NumRecords;
	return !bLastInBlock || Cursor.GetRemaining() == 0;
}

static bool ReadShippedTextRecord(IFileHandle& File, const FShippedIndexBlocks& TextBlocks, int32 RecordIndex, TArray<uint8>& Compressed,
	FShippedIndexReader::FBlock& Block, FString& OutCaption, TArray<FString>& OutKeywords)
{
	if (RecordIndex < 0 || RecordIndex >= TextBlocks.NumRecords)
	{
		return false;
	}
	const int32 BlockIndex = RecordIndex / TextBlocks.RecordsPerBlock;
	if ((BlockIndex != Block.Index || RecordIndex < Block.NextRecord) && !DecodeShippedBlock(File, TextBlocks, BlockIndex, Compressed, Block))
	{
		return false;
	}
	FShippedByteCursor Cursor{Block.Raw, Block.Position};
	for (; Block.NextRecord < RecordIndex; ++Block.NextRecord)
	{
		if (!SkipShippedText(Cursor))
		{
			Block.Index = INDEX_NONE;
			return false;
		}
	}
	if (!ReadShippedText(Cursor, OutCaption, OutKeywords) || !FinishShippedRecord(TextBlocks, Block, Cursor))
	{
		Block.Index = INDEX_NONE;
		return false;
	}
	return true;
}

FShippedIndexReader::FShippedIndexReader() = default;
FShippedIndexReader::~FShippedIndexReader() = default;

bool FShippedIndexReader::ReadAt(int64 Offset, void* Destination, int64 Size)
{
	return File->Seek(Offset) && File->Read(static_cast<uint8*>(Destination), Size);
}

bool FShippedIndexReader::Open(const FString& Path)
{
	check(!File);
	FilePath = Path;
	File.Reset(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Path));
	if (!File)
	{
		return false;
	}
	const int64 FileSize = File->Size();
	uint8 Fixed[FixedHeaderBytes];
	if (FileSize < FixedHeaderBytes || !ReadAt(0, Fixed, FixedHeaderBytes)
		|| ReadPod<uint32>(Fixed) != ShippedIndexMagic || ReadPod<uint32>(Fixed + 4) != ShippedIndexVersion)
	{
		return false;
	}
	const uint32 FileRecordCount = ReadPod<uint32>(Fixed + 8);
	const uint32 SectionCount = ReadPod<uint32>(Fixed + 12);
	const int64 DirectoryEnd = FixedHeaderBytes + SectionCount * SectionEntryBytes;
	if (FileRecordCount > MAX_int32 || SectionCount > MaxSections || DirectoryEnd + static_cast<int64>(sizeof(uint64)) > FileSize)
	{
		return false;
	}
	TArray<uint8> HeaderBytes;
	HeaderBytes.SetNumUninitialized(static_cast<int32>(DirectoryEnd + sizeof(uint64)));
	if (!ReadAt(0, HeaderBytes.GetData(), HeaderBytes.Num())
		|| FXxHash64::HashBuffer(HeaderBytes.GetData(), DirectoryEnd).Hash != ReadPod<uint64>(HeaderBytes.GetData() + DirectoryEnd))
	{
		return false;
	}
	RecordCount = static_cast<int32>(FileRecordCount);
	ContentId = ReadPod<uint64>(Fixed + 16);

	bool bHasPaths = false;
	bool bHasVectorSet = false;
	bool bHasText = false;
	for (uint32 SectionIndex = 0; SectionIndex < SectionCount; ++SectionIndex)
	{
		const uint8* Entry = HeaderBytes.GetData() + FixedHeaderBytes + SectionIndex * SectionEntryBytes;
		const EShippedIndexSection Kind = static_cast<EShippedIndexSection>(ReadPod<uint32>(Entry));
		const uint32 Tag = ReadPod<uint32>(Entry + 4);
		const uint64 Offset = ReadPod<uint64>(Entry + 8);
		const uint64 Size = ReadPod<uint64>(Entry + 16);
		if (Offset < static_cast<uint64>(HeaderBytes.Num()) || Offset > static_cast<uint64>(FileSize) || Size > static_cast<uint64>(FileSize) - Offset)
		{
			return false;
		}
		// Sections of other kinds or tags, such as other vector sets or the text of other languages, are skipped
		bool bRead = true;
		if (Kind == EShippedIndexSection::Paths && Tag == PathsTag)
		{
			bRead = !bHasPaths && ReadBlockTable(Offset, Size, PathBlocks);
			bHasPaths = true;
		}
		else if (Kind == EShippedIndexSection::VectorSet && Tag == ProviderVectorSetTag)
		{
			bRead = !bHasVectorSet && ReadVectorSetHeader(Offset, Size);
			bHasVectorSet = true;
		}
		else if (Kind == EShippedIndexSection::Text && Tag == DefaultLanguageTag)
		{
			bRead = !bHasText && ReadBlockTable(Offset, Size, TextBlocks);
			bHasText = true;
		}
		if (!bRead)
		{
			return false;
		}
	}
	return bHasPaths && bHasVectorSet && bHasText;
}

bool FShippedIndexReader::ReadBlockTable(int64 Offset, int64 Size, FShippedIndexBlocks& OutBlocks)
{
	uint8 Counts[BlockTableCountsBytes];
	if (Size < BlockTableCountsBytes || !ReadAt(Offset, Counts, BlockTableCountsBytes))
	{
		return false;
	}
	const uint64 TableHash = ReadPod<uint64>(Counts);
	const int64 RecordsPerBlock = ReadPod<uint32>(Counts + 8);
	const int64 BlockCount = ReadPod<uint32>(Counts + 12);
	if (RecordsPerBlock <= 0 || RecordsPerBlock > MaxRecordsPerBlock || BlockCount != (RecordCount + RecordsPerBlock - 1) / RecordsPerBlock)
	{
		return false;
	}
	const int64 TableBytes = BlockTableCountsBytes + (BlockCount + 1) * sizeof(uint32) + BlockCount * (sizeof(uint32) + sizeof(uint64));
	if (TableBytes > Size)
	{
		return false;
	}
	TArray<uint8> Table;
	Table.SetNumUninitialized(static_cast<int32>(TableBytes - sizeof(uint64)));
	if (!ReadAt(Offset + sizeof(uint64), Table.GetData(), Table.Num()) || HashShippedBytes(ContentId, Table) != TableHash)
	{
		return false;
	}
	const uint8* Data = Table.GetData() + 2 * sizeof(uint32);
	OutBlocks.Offsets.SetNumUninitialized(static_cast<int32>(BlockCount + 1));
	OutBlocks.RawSizes.SetNumUninitialized(static_cast<int32>(BlockCount));
	OutBlocks.Hashes.SetNumUninitialized(static_cast<int32>(BlockCount));
	FMemory::Memcpy(OutBlocks.Offsets.GetData(), Data, OutBlocks.Offsets.NumBytes());
	Data += OutBlocks.Offsets.NumBytes();
	FMemory::Memcpy(OutBlocks.RawSizes.GetData(), Data, OutBlocks.RawSizes.NumBytes());
	Data += OutBlocks.RawSizes.NumBytes();
	FMemory::Memcpy(OutBlocks.Hashes.GetData(), Data, OutBlocks.Hashes.NumBytes());

	if (OutBlocks.Offsets[0] != 0 || OutBlocks.Offsets.Last() != Size - TableBytes)
	{
		return false;
	}
	for (int32 BlockIndex = 0; BlockIndex < BlockCount; ++BlockIndex)
	{
		const uint32 RawSize = OutBlocks.RawSizes[BlockIndex];
		if (OutBlocks.Offsets[BlockIndex + 1] <= OutBlocks.Offsets[BlockIndex] || RawSize == 0 || RawSize > MaxRawBlockBytes
			|| OutBlocks.Offsets[BlockIndex + 1] - OutBlocks.Offsets[BlockIndex] > FOodleDataCompression::GetMaximumCompressedSize(RawSize))
		{
			return false;
		}
	}
	OutBlocks.DataOffset = Offset + TableBytes;
	OutBlocks.RecordsPerBlock = static_cast<int32>(RecordsPerBlock);
	OutBlocks.NumRecords = RecordCount;
	OutBlocks.ContentId = ContentId;
	return true;
}

bool FShippedIndexReader::ReadVectorSetHeader(int64 Offset, int64 Size)
{
	uint8 Fields[VectorSetFieldsBytes + sizeof(uint64)];
	if (Size < static_cast<int64>(sizeof(Fields)) || !ReadAt(Offset, Fields, sizeof(Fields)))
	{
		return false;
	}
	FMemory::Memcpy(Header.CodebookHash.GetBytes(), Fields, sizeof(FIoHash::ByteArray));
	const uint8* Data = Fields + sizeof(FIoHash::ByteArray);
	Header.Dimension = ReadPod<int32>(Data);
	Header.CodeSize = ReadPod<int32>(Data + 4);
	Header.ProviderConfigHash = ReadPod<uint32>(Data + 8);
	VectorSetHash = ReadPod<uint64>(Data + 12);
	CodesOffset = Offset + sizeof(Fields);
	return Header.CodeSize > 0 && Header.CodeSize <= MaxCodeSize && Size - static_cast<int64>(sizeof(Fields)) == static_cast<int64>(RecordCount) * Header.CodeSize;
}

bool FShippedIndexReader::ReadCodes(TConstArrayView<uint8>& OutCodes)
{
	const int64 Bytes = static_cast<int64>(RecordCount) * Header.CodeSize;
	if (Bytes > MAX_int32)
	{
		return false;
	}
	// A loose index can use the file cache directly. Some platform files do not support mapping.
	TConstArrayView<uint8> Codes;
	if (Bytes > 0)
	{
		FOpenMappedResult Result = FPlatformFileManager::Get().GetPlatformFile().OpenMappedEx2(*FilePath);
		if (!Result.HasError())
		{
			MappedFile = Result.StealValue();
			if (MappedFile && MappedFile->GetFileSize() >= CodesOffset + Bytes)
			{
				MappedCodes.Reset(MappedFile->MapRegion(CodesOffset, Bytes));
			}
		}
		if (MappedCodes && MappedCodes->GetMappedSize() >= Bytes)
		{
			Codes = MakeArrayView(MappedCodes->GetMappedPtr(), static_cast<int32>(Bytes));
		}
		else
		{
			BufferedCodes.SetNumUninitialized(static_cast<int32>(Bytes));
			if (!ReadAt(CodesOffset, BufferedCodes.GetData(), Bytes))
			{
				return false;
			}
			Codes = BufferedCodes;
		}
	}
	TArray<uint8> Fields;
	AppendVectorSetFields(Fields, Header);
	if (HashShippedBytes(ContentId, Fields, Codes) != VectorSetHash)
	{
		return false;
	}
	OutCodes = Codes;
	return true;
}

bool FShippedIndexReader::ReadNextObjectPath(FStringView& OutObjectPath)
{
	const int32 RecordIndex = NextPathRecord;
	if (RecordIndex >= RecordCount)
	{
		return false;
	}
	const int32 BlockIndex = RecordIndex / PathBlocks.RecordsPerBlock;
	if (BlockIndex != PathBlock.Index)
	{
		if (!DecodeShippedBlock(*File, PathBlocks, BlockIndex, Compressed, PathBlock))
		{
			return false;
		}
		ObjectPath.Reset();
	}
	// Paths are coded against the previous one, so a block that failed mid-way can't be resumed
	if (PathBlock.NextRecord != RecordIndex)
	{
		return false;
	}

	FShippedByteCursor Cursor{PathBlock.Raw, PathBlock.Position};
	uint64 PathHeader = 0;
	if (!Cursor.ReadVarUInt(PathHeader) || (PathHeader >> 1) > static_cast<uint64>(ObjectPath.Len()) || !ReadShippedString(Cursor, PathSuffix))
	{
		PathBlock.Index = INDEX_NONE;
		return false;
	}
	ObjectPath.LeftInline(static_cast<int32>(PathHeader >> 1), EAllowShrinking::No);
	ObjectPath += PathSuffix;
	if (PathHeader & 1)
	{
		int32 Slash = INDEX_NONE;
		if (!ObjectPath.FindLastChar(TEXT('/'), Slash) || Slash + 1 == ObjectPath.Len())
		{
			PathBlock.Index = INDEX_NONE;
			return false;
		}
		PathSuffix.Reset();
		PathSuffix.AppendChars(*ObjectPath + Slash + 1, ObjectPath.Len() - Slash - 1);
		ObjectPath.AppendChar(TEXT('.'));
		ObjectPath += PathSuffix;
	}
	if (ObjectPath.Len() > MaxObjectPathLen || !FinishShippedRecord(PathBlocks, PathBlock, Cursor))
	{
		PathBlock.Index = INDEX_NONE;
		return false;
	}
	++NextPathRecord;
	OutObjectPath = ObjectPath;
	return true;
}

bool FShippedIndexReader::ReadNextAssetPath(FSoftObjectPath& OutAssetPath)
{
	FStringView Path;
	if (!ReadNextObjectPath(Path))
	{
		return false;
	}

	// Most records name top-level assets. Leave subobjects and export text to the full parser.
	constexpr FAsciiSet Delimiters(".:'");
	const FStringView Package = FAsciiSet::FindPrefixWithout(Path, Delimiters);
	if (Path.StartsWith('/') && Package.Len() + 1 < Path.Len() && Path[Package.Len()] == TEXT('.'))
	{
		const FStringView Name = Path.RightChop(Package.Len() + 1);
		if (!FAsciiSet::HasAny(Name, Delimiters))
		{
			OutAssetPath = FSoftObjectPath(FTopLevelAssetPath(FName(Package), FName(Name)));
			return true;
		}
	}
	OutAssetPath = FSoftObjectPath(Path);
	return true;
}

bool FShippedIndexReader::ReadText(int32 RecordIndex, FString& OutCaption, TArray<FString>& OutKeywords)
{
	return ReadShippedTextRecord(*File, TextBlocks, RecordIndex, Compressed, TextBlock, OutCaption, OutKeywords);
}

bool ReadShippedIndexText(const FString& Path, const FShippedIndexBlocks& TextBlocks, int32 RecordIndex, FString& OutCaption,
	TArray<FString>& OutKeywords)
{
	TUniquePtr<IFileHandle> File(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Path));
	uint8 Fixed[FixedHeaderBytes];
	TArray<uint8> Compressed;
	FShippedIndexReader::FBlock Block;
	FString Caption;
	TArray<FString> Keywords;
	// A replaced file can have blocks identical to the old one's at the same offsets, so its content ID is checked too
	if (!File || !File->Read(Fixed, FixedHeaderBytes) || ReadPod<uint64>(Fixed + 16) != TextBlocks.ContentId
		|| !ReadShippedTextRecord(*File, TextBlocks, RecordIndex, Compressed, Block, Caption, Keywords))
	{
		return false;
	}
	OutCaption = MoveTemp(Caption);
	OutKeywords = MoveTemp(Keywords);
	return true;
}

FString GetShippedIndexPath()
{
	return FPaths::ProjectConfigDir() / TEXT("SemanticSearch") / TEXT("ShippedSearchIndex.bin");
}

bool WriteShippedIndex(const FString& Path, const FShippedIndexHeader& Header, TConstArrayView<FShippedIndexRecord> Records)
{
	if (Header.CodeSize <= 0 || Header.CodeSize > MaxCodeSize)
	{
		UE_LOGF(LogSemanticSearch, Error, "Can't write shipped index %ls: invalid code size %d", *Path, Header.CodeSize);
		return false;
	}
	TArray<int32> Order;
	Order.Reserve(Records.Num());
	for (int32 RecordIndex = 0; RecordIndex < Records.Num(); ++RecordIndex)
	{
		const FShippedIndexRecord& Record = Records[RecordIndex];
		if (Record.Codes.Num() != Header.CodeSize)
		{
			UE_LOGF(LogSemanticSearch, Error, "Can't write shipped index %ls: %ls has %d bytes of codes instead of %d",
				*Path, *Record.ObjectPath, Record.Codes.Num(), Header.CodeSize);
			return false;
		}
		if (Record.ObjectPath.Len() > MaxObjectPathLen)
		{
			UE_LOGF(LogSemanticSearch, Error, "Can't write shipped index %ls: %ls is longer than %d characters", *Path, *Record.ObjectPath, MaxObjectPathLen);
			return false;
		}
		Order.Add(RecordIndex);
	}
	Algo::StableSort(Order, [Records](int32 A, int32 B)
		{
			return Records[A].ObjectPath.Compare(Records[B].ObjectPath, ESearchCase::CaseSensitive) < 0;
		});

	const int32 NumRecords = Order.Num();
	TArray<TArray<uint8>> PathBlocks;
	PathBlocks.SetNum(FMath::DivideAndRoundUp(NumRecords, PathBlockRecords));
	TArray<TArray<uint8>> TextBlocks;
	TextBlocks.SetNum(FMath::DivideAndRoundUp(NumRecords, TextBlockRecords));
	TArray<uint8> Codes;
	Codes.Reserve(NumRecords * Header.CodeSize);
	for (int32 Position = 0; Position < NumRecords; ++Position)
	{
		const FShippedIndexRecord& Record = Records[Order[Position]];
		const FStringView StoredPath = FStringView(Record.ObjectPath).Left(GetStoredObjectPathLen(Record.ObjectPath));
		int32 SharedPrefix = 0;
		if (Position % PathBlockRecords != 0)
		{
			const FString& Previous = Records[Order[Position - 1]].ObjectPath;
			const int32 MaxPrefix = FMath::Min(Previous.Len(), StoredPath.Len());
			while (SharedPrefix < MaxPrefix && Previous[SharedPrefix] == StoredPath[SharedPrefix])
			{
				++SharedPrefix;
			}
		}
		TArray<uint8>& PathBlock = PathBlocks[Position / PathBlockRecords];
		AppendVarUInt(PathBlock, (static_cast<uint64>(SharedPrefix) << 1) | (StoredPath.Len() < Record.ObjectPath.Len() ? 1 : 0));
		AppendShippedString(PathBlock, StoredPath.RightChop(SharedPrefix));

		Codes.Append(Record.Codes);

		TArray<uint8>& TextBlock = TextBlocks[Position / TextBlockRecords];
		AppendShippedString(TextBlock, Record.Caption);
		AppendVarUInt(TextBlock, Record.Keywords.Num());
		for (const FString& Keyword : Record.Keywords)
		{
			AppendShippedString(TextBlock, Keyword);
		}
	}

	FXxHash64Builder ContentHash;
	for (const TArray<uint8>& Block : PathBlocks)
	{
		ContentHash.Update(Block.GetData(), Block.Num());
	}
	ContentHash.Update(Codes.GetData(), Codes.Num());
	for (const TArray<uint8>& Block : TextBlocks)
	{
		ContentHash.Update(Block.GetData(), Block.Num());
	}
	const uint64 ContentId = ContentHash.Finalize().Hash;

	TArray<uint8> PathSection;
	TArray<uint8> TextSection;
	// Faster text decompression lets a caption read share a larger block with its neighbors.
	if (!AppendBlockSection(PathSection, PathBlocks, PathBlockRecords, ContentId, FOodleDataCompression::ECompressor::Kraken)
		|| !AppendBlockSection(TextSection, TextBlocks, TextBlockRecords, ContentId, FOodleDataCompression::ECompressor::Mermaid))
	{
		UE_LOGF(LogSemanticSearch, Error, "Can't write shipped index %ls: compression failed", *Path);
		return false;
	}
	TArray<uint8> VectorSetSection;
	AppendVectorSetFields(VectorSetSection, Header);
	AppendPod(VectorSetSection, HashShippedBytes(ContentId, VectorSetSection, Codes));
	VectorSetSection.Append(Codes);

	struct FSection
	{
		EShippedIndexSection Kind;
		uint32 Tag;
		const TArray<uint8>& Bytes;
	};
	const FSection Sections[] = {
		{EShippedIndexSection::Paths, PathsTag, PathSection},
		{EShippedIndexSection::VectorSet, ProviderVectorSetTag, VectorSetSection},
		{EShippedIndexSection::Text, DefaultLanguageTag, TextSection},
	};

	TArray<uint8> Bytes;
	AppendPod(Bytes, ShippedIndexMagic);
	AppendPod(Bytes, ShippedIndexVersion);
	AppendPod(Bytes, static_cast<uint32>(NumRecords));
	AppendPod(Bytes, static_cast<uint32>(UE_ARRAY_COUNT(Sections)));
	AppendPod(Bytes, ContentId);
	uint64 SectionOffset = FixedHeaderBytes + UE_ARRAY_COUNT(Sections) * SectionEntryBytes + sizeof(uint64);
	for (const FSection& Section : Sections)
	{
		AppendPod(Bytes, static_cast<uint32>(Section.Kind));
		AppendPod(Bytes, Section.Tag);
		AppendPod(Bytes, SectionOffset);
		AppendPod(Bytes, static_cast<uint64>(Section.Bytes.Num()));
		SectionOffset += Section.Bytes.Num();
	}
	AppendPod(Bytes, FXxHash64::HashBuffer(Bytes.GetData(), Bytes.Num()).Hash);
	for (const FSection& Section : Sections)
	{
		Bytes.Append(Section.Bytes);
	}

	// The file is checked in, so it is read-only in a synced workspace until the submit step opens it.
	return FFileHelper::SaveArrayToFile(Bytes, *Path, &IFileManager::Get(), FILEWRITE_EvenIfReadOnly);
}

bool ReadShippedIndex(const FString& Path, FShippedIndexHeader& OutHeader, TArray<FShippedIndexRecord>& OutRecords)
{
	FShippedIndexReader Reader;
	TConstArrayView<uint8> Codes;
	bool bRead = Reader.Open(Path) && Reader.ReadCodes(Codes);
	if (bRead)
	{
		const int32 CodeSize = Reader.GetHeader().CodeSize;
		OutRecords.SetNum(Reader.Num());
		for (int32 RecordIndex = 0; bRead && RecordIndex < Reader.Num(); ++RecordIndex)
		{
			FShippedIndexRecord& Record = OutRecords[RecordIndex];
			FStringView ObjectPath;
			bRead = Reader.ReadNextObjectPath(ObjectPath) && Reader.ReadText(RecordIndex, Record.Caption, Record.Keywords);
			Record.ObjectPath = ObjectPath;
			Record.Codes = TArray<uint8>(Codes.GetData() + static_cast<int64>(RecordIndex) * CodeSize, CodeSize);
		}
	}
	if (!bRead)
	{
		UE_LOGF(LogSemanticSearch, Warning, "Shipped index %ls is truncated or corrupt, or uses an unsupported format", *Path);
		OutRecords.Reset();
		return false;
	}
	OutHeader = Reader.GetHeader();
	return true;
}

static void AddShippedIndex(int32 ExpectedDimension)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AddShippedIndex);

	// Captions come only from records this load adds
	SetShippedCaptionLookup(nullptr);

	const FString Path = GetShippedIndexPath();
	if (!FPaths::FileExists(Path))
	{
		UE_LOGF(LogSemanticSearch, Log, "No shipped index at %ls", *Path);
		return;
	}

	TOptional<FShippedIndexReader> Reader(InPlace);
	if (!Reader->Open(Path))
	{
		UE_LOGF(LogSemanticSearch, Warning, "Shipped index %ls is truncated, corrupt, or uses an unsupported format", *Path);
		return;
	}
	const FShippedIndexHeader Header = Reader->GetHeader();

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	const FIoHash CodebookHash = Index.GetCachedCodebookHash();
	if (Header.CodebookHash != CodebookHash || Header.Dimension != ExpectedDimension)
	{
		UE_LOGF(LogSemanticSearch, Warning,
			"Ignoring shipped index %ls: it was built for codebook %ls with dimension %d, but the live index uses codebook %ls with dimension %d",
			*Path, *LexToString(Header.CodebookHash), Header.Dimension, *LexToString(CodebookHash), ExpectedDimension);
		return;
	}
	TConstArrayView<uint8> Codes;
	if (!Reader->ReadCodes(Codes))
	{
		UE_LOGF(LogSemanticSearch, Warning, "Shipped index %ls is truncated or corrupt", *Path);
		return;
	}
	const int32 NumRecords = Reader->Num();

	TSharedRef<FShippedCaptionLookup, ESPMode::ThreadSafe> CaptionLookup = MakeShared<FShippedCaptionLookup, ESPMode::ThreadSafe>();
	CaptionLookup->Path = Path;
	TArray<TPair<int64, int32>> AddedRecords;
	AddedRecords.Reserve(NumRecords);

	// Records for an index that replaces this one (e.g. after a provider change) are dropped by the index
	const uint32 IndexId = Index.GetIndexId();

	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();

	int32 NumMissing = 0;
	// Bounds how long one batch holds the index worker between searches.
	constexpr int32 MaxBatchRecords = 1024;
	TArray<FQuantizedAssetRecord> Batch;
	Batch.Reserve(MaxBatchRecords);
	TArray<int64> BatchIDs;
	BatchIDs.Reserve(MaxBatchRecords);
	int32 CorruptRecord = INDEX_NONE;
	for (int32 RecordIndex = 0; RecordIndex < NumRecords; ++RecordIndex)
	{
		if (IsEngineExitRequested() || !ISemanticSearchModule::IsEnabled())
		{
			return;
		}

		FSoftObjectPath ObjectPath;
		if (!Reader->ReadNextAssetPath(ObjectPath))
		{
			CorruptRecord = RecordIndex;
			break;
		}
		// On-disk data only: in-memory lookups aren't safe off the game thread.
		FAssetData Asset = AssetRegistry.GetAssetByObjectPath(ObjectPath, /*bIncludeOnlyOnDiskAssets=*/true);
		if (!Asset.IsValid())
		{
			++NumMissing;
			continue;
		}

		// Shipped records always target the live index. A record that differs from the cached entry for the same asset
		// replaces it, and the index keeps only visible entries resident, so hidden records are added too and appear when
		// visibility changes.
		FQuantizedAssetRecord& Added = Batch.AddDefaulted_GetRef();
		// Only the text blocks of records whose asset is present are decompressed, which skips unmounted content
		if (!Reader->ReadText(RecordIndex, Added.Caption, Added.Keywords))
		{
			Batch.Pop(EAllowShrinking::No);
			CorruptRecord = RecordIndex;
			break;
		}
		Added.Codes = TArray<uint8>(Codes.GetData() + static_cast<int64>(RecordIndex) * Header.CodeSize, Header.CodeSize);

		const int64 AssetID = GetAssetIndexID(Asset);
		AddedRecords.Emplace(AssetID, RecordIndex);
		BatchIDs.Add(AssetID);
		Added.PackageHash = GetPackageSavedHash(Asset.PackageName);
		Added.Asset = MoveTemp(Asset);
		if (Batch.Num() == MaxBatchRecords)
		{
			Index.AddQuantizedBatchWithIDs(MoveTemp(Batch), IndexId, BatchIDs);
			Batch.Reset(MaxBatchRecords);
			BatchIDs.Reset();
		}
	}
	if (CorruptRecord != INDEX_NONE)
	{
		UE_LOGF(LogSemanticSearch, Warning, "Shipped index %ls is corrupt from record %d on; only the records before it are added", *Path, CorruptRecord);
	}
	Index.AddQuantizedBatchWithIDs(MoveTemp(Batch), IndexId, BatchIDs);
	Index.ShrinkAfterBulkAdd();

	CaptionLookup->TextBlocks = Reader->GetTextBlocks();
	Codes = {};
	Reader.Reset();

	// Break ties by file order so the last record wins when an asset occurs more than once.
	Algo::Sort(AddedRecords, [](const TPair<int64, int32>& A, const TPair<int64, int32>& B)
	{
		return A.Key == B.Key ? A.Value < B.Value : A.Key < B.Key;
	});
	CaptionLookup->AssetIDs.Reserve(AddedRecords.Num());
	CaptionLookup->RecordIndices.Reserve(AddedRecords.Num());
	for (int32 AddedIndex = 0; AddedIndex < AddedRecords.Num(); ++AddedIndex)
	{
		if (AddedIndex + 1 == AddedRecords.Num() || AddedRecords[AddedIndex + 1].Key != AddedRecords[AddedIndex].Key)
		{
			CaptionLookup->AssetIDs.Add(AddedRecords[AddedIndex].Key);
			CaptionLookup->RecordIndices.Add(AddedRecords[AddedIndex].Value);
		}
	}
	AddedRecords.Empty();
	SetShippedCaptionLookup(CaptionLookup);
	UE_LOGF(LogSemanticSearch, Log, "Added %d assets from shipped index %ls (%d not in the asset registry)",
		CaptionLookup->AssetIDs.Num(), *Path, NumMissing);
	if (CorruptRecord != INDEX_NONE)
	{
		// The lookup lacks records after the corrupt one. Keep their cached entries.
		return;
	}

	// The cache keeps records added from earlier shipped files. Cooked assets other than referenced content can't be
	// indexed locally, so such a cooked asset in the index that this file didn't add is left over from an older file,
	// and is removed.
	TArray<int64> StaleCandidates;
	AssetRegistry.EnumerateAllAssets([&CaptionLookup, &StaleCandidates](const FAssetData& Asset)
		{
			// The mount check is done here instead of by the asset registry, which would run it on every asset
			// while holding the read lock that the game thread's asset registry tick waits on.
			if (Asset.HasAnyPackageFlags(PKG_Cooked) && !FindReferencedPackageHash(Asset.PackageName)
				&& FPackageName::IsValidPath(FNameBuilder(Asset.PackageName).ToView()))
			{
				const int64 ID = GetAssetIndexID(Asset);
				if (Algo::BinarySearch(CaptionLookup->AssetIDs, ID) == INDEX_NONE)
				{
					StaleCandidates.Add(ID);
				}
			}
			return true;
		}, UE::AssetRegistry::EEnumerateAssetsFlags::OnlyOnDiskAssets | UE::AssetRegistry::EEnumerateAssetsFlags::AllowUnmountedPaths);

	Index.ContainsAsync(MoveTemp(StaleCandidates), [](TSet<int64>&& StaleIDs)
		{
			for (int64 ID : StaleIDs)
			{
				FHybridSearchIndex::Get().RemoveById(ID);
			}
			if (!StaleIDs.IsEmpty())
			{
				UE_LOGF(LogSemanticSearch, Log, "Removed %d saved entries left over from an older shipped index", StaleIDs.Num());
			}
		});
}

UE::Tasks::FTask LaunchAddShippedIndex(int32 ExpectedDimension, const UE::Tasks::FTask& Prerequisite)
{
	check(IsInGameThread());

	return UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[ExpectedDimension]()
		{
			AddShippedIndex(ExpectedDimension);
		},
		Prerequisite, UE::Tasks::ETaskPriority::BackgroundNormal);
}

bool TryGetShippedCaption(const FAssetData& Asset, FString& OutCaption, TArray<FString>& OutKeywords)
{
	TSharedPtr<const FShippedCaptionLookup, ESPMode::ThreadSafe> Lookup;
	{
		FReadScopeLock Lock(GShippedCaptionLookupLock);
		Lookup = GShippedCaptionLookup;
	}
	if (!Lookup)
	{
		return false;
	}
	const int64 AssetID = GetAssetIndexID(Asset);
	// Fails once the file holds other content than at the load, so another asset's text is never returned
	const int32 Found = Algo::LowerBound(Lookup->AssetIDs, AssetID);
	return Lookup->AssetIDs.IsValidIndex(Found) && Lookup->AssetIDs[Found] == AssetID
		&& ReadShippedIndexText(Lookup->Path, Lookup->TextBlocks, Lookup->RecordIndices[Found], OutCaption, OutKeywords);
}

}
