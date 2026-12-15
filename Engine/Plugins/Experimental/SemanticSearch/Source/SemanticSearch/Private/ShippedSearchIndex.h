// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "IO/IoHash.h"
#include "Tasks/Task.h"
#include "Templates/UniquePtr.h"

class IFileHandle;
class IMappedFileHandle;
class IMappedFileRegion;
struct FSoftObjectPath;
struct FAssetData;

namespace UE::SemanticSearch::Private
{

/**
 * A shipped search index is a read-only file that ships with a cooked editor, so its assets are searchable
 * without indexing them locally. The SemanticSearchIndex commandlet writes it from DDC
 * (-ExportShippedIndex), and the module adds its records to FHybridSearchIndex on startup.
 *
 * The file holds records, not a serialized FAISS or BM25 index. Records are sorted by object path, and each field
 * has its own section: object paths and text in small Oodle blocks, PQ codes uncompressed. A load holds one block of
 * each at a time, and reading one asset's caption decompresses one block. Every export rewrites most of the
 * compressed bytes, so a launcher patch downloads most of the file whatever the record order.
 */
struct FShippedIndexHeader
{
	/** Hash of the PQ codebook the codes were encoded with. */
	FIoHash CodebookHash;
	int32 Dimension = 0;
	/** Bytes of PQ code per record. */
	int32 CodeSize = 0;
	/** IEmbeddingProvider::GetConfigHash of the provider that produced the embeddings. */
	uint32 ProviderConfigHash = 0;
};

struct FShippedIndexRecord
{
	FString ObjectPath;
	TArray<uint8> Codes;
	FString Caption;
	TArray<FString> Keywords;
};

/** <ProjectConfigDir>/SemanticSearch/ShippedSearchIndex.bin */
FString GetShippedIndexPath();

/**
 * Writes the current format. Records can be in any order; the file has them sorted by object path. Fails if a
 * record's codes aren't Header.CodeSize bytes.
 */
bool WriteShippedIndex(const FString& Path, const FShippedIndexHeader& Header, TConstArrayView<FShippedIndexRecord> Records);

/** Reads a shipped index of the current format into memory, in file order. */
bool ReadShippedIndex(const FString& Path, FShippedIndexHeader& OutHeader, TArray<FShippedIndexRecord>& OutRecords);

/** The compressed blocks of one section of a shipped index file. */
struct FShippedIndexBlocks
{
	/** File offset of the first block. */
	int64 DataOffset = 0;
	int32 RecordsPerBlock = 0;
	/** Records in the file. The last block can hold fewer than RecordsPerBlock. */
	int32 NumRecords = 0;
	/** Seeds the block hashes, so a block read from a file with other content fails its check. */
	uint64 ContentId = 0;
	/** Offset of each block from DataOffset, then the end of the last block. */
	TArray<uint32> Offsets;
	TArray<uint32> RawSizes;
	TArray<uint64> Hashes;
};

/**
 * Reads one record's caption and keywords from the text blocks FShippedIndexReader found, decompressing one block.
 * Fails if the file no longer holds the content it had then. Any thread.
 */
bool ReadShippedIndexText(const FString& Path, const FShippedIndexBlocks& TextBlocks, int32 RecordIndex, FString& OutCaption,
	TArray<FString>& OutKeywords);

/**
 * Reads a file of the current format a section at a time, so a load never holds the whole file. Every read checks the
 * bytes it reads, and returns false if the file is truncated or corrupt.
 */
class FShippedIndexReader
{
public:
	FShippedIndexReader();
	~FShippedIndexReader();

	/** Reads the header, the section directory and the block tables. Fails for a corrupt file or another version. Call once. */
	bool Open(const FString& Path);

	const FShippedIndexHeader& GetHeader() const
	{
		return Header;
	}

	int32 Num() const
	{
		return RecordCount;
	}

	const FShippedIndexBlocks& GetTextBlocks() const
	{
		return TextBlocks;
	}

	/** Validates all codes before use. The returned view is owned by the reader. Call once. */
	bool ReadCodes(TConstArrayView<uint8>& OutCodes);

	/** Reads the next object path for an asset registry lookup. */
	bool ReadNextAssetPath(FSoftObjectPath& OutAssetPath);

	/** Reads the object path of the next record, from record 0 on. The view is valid until the next call. */
	bool ReadNextObjectPath(FStringView& OutObjectPath);

	/** Reads a record's caption and keywords. Reads in increasing record order decompress each block once. */
	bool ReadText(int32 RecordIndex, FString& OutCaption, TArray<FString>& OutKeywords);

	/** A decompressed block, and where the next record starts in it. */
	struct FBlock
	{
		int32 Index = INDEX_NONE;
		int32 NextRecord = 0;
		int64 Position = 0;
		TArray<uint8> Raw;
	};

private:
	bool ReadAt(int64 Offset, void* Destination, int64 Size);
	bool ReadBlockTable(int64 Offset, int64 Size, FShippedIndexBlocks& OutBlocks);
	bool ReadVectorSetHeader(int64 Offset, int64 Size);

	TUniquePtr<IFileHandle> File;
	FString FilePath;
	TUniquePtr<IMappedFileHandle> MappedFile;
	TUniquePtr<IMappedFileRegion> MappedCodes;
	TArray<uint8> BufferedCodes;
	FShippedIndexHeader Header;
	int32 RecordCount = 0;
	uint64 ContentId = 0;
	int64 CodesOffset = 0;
	uint64 VectorSetHash = 0;
	FShippedIndexBlocks PathBlocks;
	FShippedIndexBlocks TextBlocks;
	FBlock PathBlock;
	FBlock TextBlock;
	TArray<uint8> Compressed;
	int32 NextPathRecord = 0;
	FString ObjectPath;
	FString PathSuffix;
};

/**
 * Starts adding the records of the shipped index file to FHybridSearchIndex on a worker thread, once Prerequisite
 * is done. Skips the file if it was encoded with a different codebook or dimension than the live index, and skips
 * records whose asset is missing from the asset registry. Then removes cooked assets that an older shipped file left
 * in the cache. Call it on the game thread.
 */
UE::Tasks::FTask LaunchAddShippedIndex(int32 ExpectedDimension, const UE::Tasks::FTask& Prerequisite);

/**
 * Reads the caption and keywords of the asset's record in the shipped index, if the last load added one for it.
 * The index doesn't keep caption text, and cooked assets can't be captioned locally, so this is where shipped assets
 * get theirs. Reads the record from the file. Any thread.
 */
bool TryGetShippedCaption(const FAssetData& Asset, FString& OutCaption, TArray<FString>& OutKeywords);

}
