// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderLibraryMaterialization.h"

#include "Async/ParallelFor.h"
#include "IShaderRuntimeMaterializer.h"
#include "IoStoreUtilitiesCore.h"
#include "ShaderLibrary/DXIL/ShaderColumnLayoutDXIL.h"
#include "ShaderLibrary/DXIL/ShaderMaterializerBuilderDXIL.h"
#include "ShaderLibrary/DXIL/ShaderRuntimeGroupCompressionDXIL.h"
#include "ShaderLibraryArchiveBuffer.h"
#include "ShaderRuntimeColumnGroup.h"
#include "ShaderRuntimeCommon.h"
#include "HAL/IConsoleManager.h"

namespace UE::IoStore::Private
{

TArray<uint8> DecompressGroupedShaders(
	const FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader,
	const FIoStoreShaderGroupEntry& Group,
	const FSerializedShaderArchiveBuffer& SerializedShaders,
	int32& OutSmallestShaderInGroupByOrdinal)
{
	TArray<uint8> UncompressedGroupMemory;
	UncompressedGroupMemory.Reserve(Group.UncompressedSize);
	const uint64 UncompressedGroupMemoryPtr = reinterpret_cast<uint64>(UncompressedGroupMemory.GetData());

	int32 SmallestShaderInGroupByOrdinal = MAX_int32;

	{
		// Not worth to special-case for group size of 1 (by converting to copy) - such groups are very fast to decompress and recompress.
		const uint8* UncompressedShaderStart = UncompressedGroupMemory.GetData();
		for (uint32 IdxShaderInGroup = 0; IdxShaderInGroup < Group.NumShaders; ++IdxShaderInGroup)
		{
			const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShaderInGroup];
			SmallestShaderInGroupByOrdinal = FMath::Min(SmallestShaderInGroupByOrdinal, ShaderIndex);
			const FIoStoreShaderCodeEntry& Shader = IoStoreLibraryHeader.ShaderEntries[ShaderIndex];

			checkf((reinterpret_cast<uint64>(UncompressedShaderStart) - UncompressedGroupMemoryPtr) == Shader.UncompressedOffsetInGroup,
				TEXT("Shader uncompressed offset in group does not agree with its actual placement: Shader.UncompressedOffsetInGroup=%llu, actual=%llu"),
				Shader.UncompressedOffsetInGroup, (reinterpret_cast<uint64>(UncompressedShaderStart) - UncompressedGroupMemoryPtr)
			);

			// Load and decompress the shader at the desired offset
			SerializedShaders.DecompressShaderFromLibraryBuffer(ShaderIndex, UncompressedGroupMemory);
			UncompressedShaderStart = UncompressedGroupMemory.GetData() + UncompressedGroupMemory.Num();
		}

		checkf((reinterpret_cast<uint64>(UncompressedShaderStart) - UncompressedGroupMemoryPtr) == Group.UncompressedSize,
			TEXT("Uncompressed shader group size does not agree with the actual results (Group.UncompressedSize=%u, actual=%llu)"),
			Group.UncompressedSize, (reinterpret_cast<uint64>(UncompressedShaderStart) - UncompressedGroupMemoryPtr));
	}

	OutSmallestShaderInGroupByOrdinal = SmallestShaderInGroupByOrdinal;

	return UncompressedGroupMemory;
}

void CompressShaderGroupRuntimes(
	FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader,
	FIoStoreShaderGroupEntry& Group,
	FShaderRuntimeRuntimeGroupCompressionStats& Stats,
	TArray<uint8>& UncompressedGroupMemory)
{
	/**
	 * Runtime group compression utilizes the underlying format to reduce the overall sizes of shaders,
	 * a notable difference with general compression is that this persists at runtime too after compression.
	 * 
	 * For example, for SM6/DXIL, the LLVM abbreviations are used to reduce function record overhead. Abbreviations
	 * are data-mined across the whole group to keep entropy somewhat consistent so Oodle has a nicer time. It's also
	 * worth noting that the final DXIL write creates byte-aligned records, which significantly helps compression. This
	 * is undone during Materialization.
	 */

	TArray<TArray<uint8>> Shaders;
	Shaders.SetNum(Group.NumShaders);
	
	// Split flat buffer into individual shaders using offsets
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		const uint32 Offset = IoStoreLibraryHeader.ShaderEntries[ShaderIndex].UncompressedOffsetInGroup;
		
		uint32 Size;
		if (IdxShader + 1 < Group.NumShaders)
		{
			const int32 NextShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader + 1];
			Size = IoStoreLibraryHeader.ShaderEntries[NextShaderIndex].UncompressedOffsetInGroup - Offset;
		}
		else
		{
			Size = Group.UncompressedSize - Offset;
		}
		
		Shaders[IdxShader].Append(UncompressedGroupMemory.GetData() + Offset, Size);
	}

	// All entries to compress
	TArray<FShaderRuntimeGroupEntry> Entries;
	Entries.Reserve(Group.NumShaders);
	
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		
		FShaderRuntimeGroupEntry Entry;
		Entry.ByteCode = &Shaders[IdxShader];
		Entry.Frequency = static_cast<EShaderFrequency>(IoStoreLibraryHeader.ShaderEntries[ShaderIndex].Frequency);
		Entries.Add(Entry);
	}

	// Compression info
	// Disable fine-tuned variable bit rates, while it helps runtime sizes it unfortunately
	// increases entropy to the detriment of Oodle compression. Could be enabled later if we 
	// want more runtime memory savings.
	FShaderRuntimeGroupCompressionInfo CompressInfo;
	CompressInfo.FineTuneFVBR = false;
	CompressInfo.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
	CompressInfo.bDestByteAlignedRecords = CompressInfo.bSourceByteAlignedRecords;
	
	// Compress all shaders in-place
	FShaderRuntimeGroup GroupInfo{ Entries };
	FShaderRuntimeGroupCompressionDXIL::CompressInPlace(GroupInfo, CompressInfo);

	// Flatten the output
	UncompressedGroupMemory.Reset();
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		IoStoreLibraryHeader.ShaderEntries[ShaderIndex].SetUncompressedOffsetInGroup(UncompressedGroupMemory.Num());
		UncompressedGroupMemory.Append(Shaders[IdxShader]);
	}

	// Stats
	Stats.AccumulatedOriginal += Group.UncompressedSize;
	Stats.AccumulatedRGC      += UncompressedGroupMemory.Num();
	
	Group.UncompressedSize = UncompressedGroupMemory.Num();
}

void ClusterShaderGroup(
	IShaderMaterializerBuilderDXIL* Builder,
	FShaderRuntimeCanonicalTable* CanonicalTable,
	FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader,
	FIoStoreShaderGroupEntry& Group,
	FShaderRuntimeRuntimeGroupCompressionStats& Stats,
	TArray<uint8>& UncompressedGroupMemory)
{
	TArray<TArray<uint8>> Shaders;
	Shaders.SetNum(Group.NumShaders);

	// Cluster each shader of the group, a shader left alone keeps its bytes
	bool bAnyClustered = false;
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		const FIoStoreShaderCodeEntry& Entry = IoStoreLibraryHeader.ShaderEntries[ShaderIndex];
		const uint32 Offset = Entry.UncompressedOffsetInGroup;

		uint32 Size;
		if (IdxShader + 1 < Group.NumShaders)
		{
			const int32 NextShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader + 1];
			Size = IoStoreLibraryHeader.ShaderEntries[NextShaderIndex].UncompressedOffsetInGroup - Offset;
		}
		else
		{
			Size = Group.UncompressedSize - Offset;
		}

		// Must match the materialization side
		FShaderRuntimeMaterializationInfo Info;
		Info.Frequency = static_cast<EShaderFrequency>(Entry.Frequency);
		Info.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
		Info.bDestByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

		const TConstArrayView<uint8> Source(UncompressedGroupMemory.GetData() + Offset, Size);
		if (Builder->Cluster(Source, CanonicalTable, Info, Shaders[IdxShader]))
		{
			bAnyClustered = true;
		}
		else
		{
			Shaders[IdxShader].Append(Source.GetData(), Source.Num());
		}
	}

	// Nothing clustered, the group stays as it was
	Stats.AccumulatedUnclustered += UncompressedGroupMemory.Num();
	Stats.AccumulatedClustered += UncompressedGroupMemory.Num();
	if (!bAnyClustered)
	{
		return;
	}

	// Flatten the output
	UncompressedGroupMemory.Reset();
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		IoStoreLibraryHeader.ShaderEntries[ShaderIndex].SetUncompressedOffsetInGroup(UncompressedGroupMemory.Num());
		UncompressedGroupMemory.Append(Shaders[IdxShader]);
	}

	Stats.AccumulatedClustered -= Group.UncompressedSize;
	Stats.AccumulatedClustered += UncompressedGroupMemory.Num();
	Group.UncompressedSize = UncompressedGroupMemory.Num();
}

void LayoutShaderGroupColumns(
	IShaderRuntimeMaterializer* Materializer,
	FShaderRuntimeCanonicalTable* CanonicalTable,
	FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader,
	FIoStoreShaderGroupEntry& Group,
	FShaderRuntimeRuntimeGroupCompressionStats& Stats,
	TArray<uint8>& UncompressedGroupMemory)
{
	TArray<FShaderRuntimeGroupShader> Shaders;
	Shaders.SetNum(Group.NumShaders);
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		const FIoStoreShaderCodeEntry& Entry = IoStoreLibraryHeader.ShaderEntries[ShaderIndex];
		const uint32 Offset = Entry.UncompressedOffsetInGroup;
		uint32 Size;
		if (IdxShader + 1 < Group.NumShaders)
		{
			const int32 NextShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader + 1];
			Size = IoStoreLibraryHeader.ShaderEntries[NextShaderIndex].UncompressedOffsetInGroup - Offset;
		}
		else
		{
			Size = Group.UncompressedSize - Offset;
		}

		Shaders[IdxShader].ShaderCode = TConstArrayView<uint8>(UncompressedGroupMemory.GetData() + Offset, Size);
		Shaders[IdxShader].Frequency = static_cast<EShaderFrequency>(Entry.Frequency);
	}

	// Must match the materialization side
	FShaderRuntimeMaterializationInfo Info;
	Info.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

	// A group the layout declines ships as it is
	TArray<uint8> Columns;
	if (!FShaderColumnLayoutDXIL::LayoutGroup(Shaders, Info.bSourceByteAlignedRecords, Columns))
	{
		Stats.ColumnGroupsDeclined++;
		return;
	}

	// Every shader must read back out of the columns as it does out of its own bytes
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		FShaderRuntimeMaterializationInfo MaterializeInfo;
		MaterializeInfo.Frequency = Shaders[IdxShader].Frequency;
		MaterializeInfo.bSourceByteAlignedRecords = Info.bSourceByteAlignedRecords;
		MaterializeInfo.bSign = false;
		TArray<uint8> Reference;
		TArray<uint8> FromColumns;
		if (!Materializer->Materialize(Shaders[IdxShader].ShaderCode, CanonicalTable, MaterializeInfo, Reference) ||
			!FShaderColumnGroup::Materialize(Columns, static_cast<int32>(IdxShader), nullptr, *Materializer, CanonicalTable, MaterializeInfo, FromColumns) ||
			Reference != FromColumns)
		{
			UE_LOGF(LogIoStore, Error, "Shader %u of a column group does not materialize like its own bytes, the group ships as rows", IdxShader);
			Stats.ColumnGroupsDeclined++;
			return;
		}
	}

	// Ordinals replace the offsets, the payload is the column group
	for (uint32 IdxShader = 0; IdxShader < Group.NumShaders; ++IdxShader)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + IdxShader];
		IoStoreLibraryHeader.ShaderEntries[ShaderIndex].SetUncompressedOffsetInGroup(IdxShader);
	}

	Stats.AccumulatedRows += UncompressedGroupMemory.Num();
	Stats.AccumulatedColumns += Columns.Num();
	UncompressedGroupMemory = MoveTemp(Columns);
	Group.UncompressedSize = UncompressedGroupMemory.Num();
	Group.Flags |= static_cast<uint32>(EIoStoreShaderGroupFlags::Columns);
}

bool PrecomputeShaderGroupContainerHashes(
	IShaderMaterializerBuilderDXIL* Builder,
	FShaderRuntimeCanonicalTable* CanonicalTable,
	const FIoStoreShaderCodeArchiveHeader& IoStoreLibraryHeader,
	const FIoStoreShaderGroupEntry& Group,
	TArray<uint8>& UncompressedGroupMemory)
{
	bool bAnyFailed = false;

	for (uint32 GroupShaderIdx = 0; GroupShaderIdx < Group.NumShaders; ++GroupShaderIdx)
	{
		const int32 ShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + GroupShaderIdx];
		const FIoStoreShaderCodeEntry& Entry = IoStoreLibraryHeader.ShaderEntries[ShaderIndex];
		const uint32 Offset = Entry.UncompressedOffsetInGroup;

		uint32 Size;
		if (GroupShaderIdx + 1 < Group.NumShaders)
		{
			const int32 NextShaderIndex = IoStoreLibraryHeader.ShaderIndices[Group.ShaderIndicesOffset + GroupShaderIdx + 1];
			Size = IoStoreLibraryHeader.ShaderEntries[NextShaderIndex].UncompressedOffsetInGroup - Offset;
		}
		else
		{
			Size = Group.UncompressedSize - Offset;
		}

		// Must match materialization side
		FShaderRuntimeMaterializationInfo Info;
		Info.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
		Info.Frequency = static_cast<EShaderFrequency>(Entry.Frequency);

		// Precompute in place
		if (!Builder->PrecomputeContainerHash(TArrayView<uint8>(UncompressedGroupMemory.GetData() + Offset, Size), CanonicalTable, Info))
		{
			UE_LOGF(LogIoStore, Error, "Failed to precompute the container hash of shader %d (hash %ls, frequency %d)", ShaderIndex, *IoStoreLibraryHeader.ShaderHashes[ShaderIndex].ToString(), static_cast<int32>(Entry.Frequency));
			bAnyFailed = true;
		}
	}

	return !bAnyFailed;
}

TArray<uint8> CompressShaderGroup(
	const uint8* UncompressedGroupMemory,
	const FIoStoreShaderGroupEntry& Group,
	FOodleDataCompression::ECompressor InOodleCompressor,
	FOodleDataCompression::ECompressionLevel InOodleLevel)
{
	// Get size estimate for compressed group to allocate memory
	int64 CompressedGroupSize = 0;
	ShaderCodeArchive::CompressShaderWithOodle(nullptr, CompressedGroupSize, UncompressedGroupMemory, Group.UncompressedSize, InOodleCompressor, InOodleLevel);
	checkf(CompressedGroupSize > 0, TEXT("CompressedGroupSize estimate seems wrong (%lld)"), CompressedGroupSize);
	checkf(CompressedGroupSize <= MAX_int32, TEXT("CompressedGroupSize exceeded limit of signed integer (%lld)"), CompressedGroupSize);

	// Now compress shader group
	TArray<uint8> CompressedGroupMemory;
	CompressedGroupMemory.SetNumUninitialized(static_cast<int32>(CompressedGroupSize));
	const bool bCompressed = ShaderCodeArchive::CompressShaderWithOodle(CompressedGroupMemory.GetData(), CompressedGroupSize, UncompressedGroupMemory, Group.UncompressedSize, InOodleCompressor, InOodleLevel);
	checkf(bCompressed, TEXT("We could not compress the shader group after providing an estimated memory."));

	// Now reduce the output memory to its actual compressed size, since we had to over estimate the allocation. We don't have to shrink the capacity to avoid re-allocating memory.
	CompressedGroupMemory.SetNum(CompressedGroupSize, EAllowShrinking::No);

	return CompressedGroupMemory;
}

TArray<uint8> CompressShaderGroupWithDictionary(
	const TArray<uint8>& UncompressedGroupMemory,
	const TArray<uint8>& Dictionary,
	FOodleDataCompression::ECompressionLevel InOodleLevel)
{
	// Kraken, measured smaller than Mermaid against the dictionary
	constexpr FOodleDataCompression::ECompressor Compressor = FOodleDataCompression::ECompressor::Kraken;

	// Oodle reads the dictionary as the bytes preceding the group
	TArray<uint8> Contiguous;
	Contiguous.Reserve(Dictionary.Num() + UncompressedGroupMemory.Num());
	Contiguous.Append(Dictionary);
	Contiguous.Append(UncompressedGroupMemory);

	TArray<uint8> CompressedGroupMemory;
	CompressedGroupMemory.SetNumUninitialized(static_cast<int32>(FOodleDataCompression::CompressedBufferSizeNeeded(UncompressedGroupMemory.Num())));
	const int64 CompressedSize = FOodleDataCompression::Compress(
		CompressedGroupMemory.GetData(), CompressedGroupMemory.Num(),
		Contiguous.GetData() + Dictionary.Num(), UncompressedGroupMemory.Num(),
		Compressor, InOodleLevel,
		false,
		Dictionary.Num()
	);
	checkf(CompressedSize > 0, TEXT("Could not compress the shader group against the dictionary"));

	CompressedGroupMemory.SetNum(static_cast<int32>(CompressedSize), EAllowShrinking::No);

	return CompressedGroupMemory;
}

void DematerializeArchiveShaders(
	IShaderRuntimeMaterializer* Materializer,
	IShaderMaterializerBuilderDXIL* Builder,
	FShaderRuntimeCanonicalTable* CanonicalTable,
	const FSerializedShaderArchiveBuffer& SourceSerializedShaders,
	FSerializedShaderArchiveBuffer& DestSerializedShaders)
{
	// Just use all cores
	const int32 NumWorkers = FMath::Max(1, FPlatformMisc::NumberOfCores());

	// The exact layout is proven by materializing back and comparing bytes
	const bool bBitExact = IsShaderRuntimeBitExactEnabled();
	std::atomic<int32> InexactShaders{0};

	// All dematerialized shaders
	TArray<TArray<uint8>> DematerializedShaders;
	DematerializedShaders.SetNum(SourceSerializedShaders.ShaderEntries.Num());
	
	volatile int32 ShaderHead = 0;
	ParallelFor(NumWorkers, [&](int32)
	{
		while (true)
		{
			const int32 ShaderIndex = FPlatformAtomics::InterlockedAdd(&ShaderHead, 1);
			
			// Out of jobs?
			if (ShaderIndex >= SourceSerializedShaders.ShaderEntries.Num())
			{
				break;
			}

			// Decompress archive
			TArray<uint8> DecompressedShader;
			SourceSerializedShaders.DecompressShaderFromLibraryBuffer(ShaderIndex, DecompressedShader);

			// Always produce byte aligned records
			FShaderRuntimeMaterializationInfo Info;
			Info.bDestByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
			Info.Frequency = SourceSerializedShaders.ShaderEntries[ShaderIndex].GetFrequency();

			// Dematerialize against the table
			Builder->Dematerialize(
				DecompressedShader, 
				CanonicalTable, Info,
				DematerializedShaders[ShaderIndex]
			);

			if (!bBitExact)
			{
				continue;
			}

			FShaderRuntimeMaterializationInfo MaterializeInfo;
			MaterializeInfo.Frequency = Info.Frequency;
			MaterializeInfo.bSourceByteAlignedRecords = Info.bDestByteAlignedRecords;
			MaterializeInfo.bSign = false;

			TArray<uint8> Materialized;
			const bool bMaterialized = Materializer->Materialize(DematerializedShaders[ShaderIndex], CanonicalTable, MaterializeInfo, Materialized);
			if (!bMaterialized || Materialized.Num() != DecompressedShader.Num() || FMemory::Memcmp(Materialized.GetData(), DecompressedShader.GetData(), Materialized.Num()) != 0)
			{
				InexactShaders++;
			}
		}
	});

	if (InexactShaders > 0)
	{
		UE_LOGF(LogIoStore, Fatal, "%d of %d dematerialized shaders do not materialize byte exact", InexactShaders.load(), SourceSerializedShaders.ShaderEntries.Num());
	}

	// Rebuild shaders from dematerialized
	DestSerializedShaders = SourceSerializedShaders;
	DestSerializedShaders.RebuildFromUncompressedShaders(DematerializedShaders);
}

void DematerializeSurveyArchive(
	IShaderMaterializerBuilderDXIL* Builder,
	const FSerializedShaderArchiveBuffer& Archive,
	TArrayView<FShaderRuntimeCanonicalTable*> WorkerTables,
	int32 NumWorkers)
{
	// Just use all cores
	const int32 NumShaders = Archive.ShaderEntries.Num();
	
	volatile int32 ShaderHead = 0;
	ParallelFor(NumWorkers, [&](int32 WorkerIndex)
	{
		FShaderRuntimeCanonicalTable* Table = WorkerTables[WorkerIndex];
		while (true)
		{
			const int32 ShaderIndex = FPlatformAtomics::InterlockedAdd(&ShaderHead, 1);
			
			// Out of jobs?
			if (ShaderIndex >= NumShaders)
			{
				break;
			}

			// Decompress the shader
			TArray<uint8> Uncompressed;
			Archive.DecompressShaderFromLibraryBuffer(ShaderIndex, Uncompressed);

			FShaderRuntimeMaterializationInfo SurveyInfo;
			SurveyInfo.Frequency = Archive.ShaderEntries[ShaderIndex].GetFrequency();
			
			// Just throw away the dematerialization data, this is just a survey
			TArray<uint8> DematData;
			Builder->Dematerialize(Uncompressed, Table, SurveyInfo, DematData);
		}
	});
}


void SurveyClusterShapesArchive(
	IShaderMaterializerBuilderDXIL* Builder,
	FShaderRuntimeCanonicalTable* CommittedTable,
	const FSerializedShaderArchiveBuffer& Archive,
	TArrayView<FShaderRuntimeCanonicalTable*> WorkerTables,
	int32 NumWorkers)
{
	const int32 NumShaders = Archive.ShaderEntries.Num();

	volatile int32 ShaderHead = 0;
	ParallelFor(NumWorkers, [&](int32 WorkerIndex)
	{
		FShaderRuntimeCanonicalTable* Worker = WorkerTables[WorkerIndex];
		for (;;)
		{
			const int32 ShaderIndex = FPlatformAtomics::InterlockedAdd(&ShaderHead, 1);
			if (ShaderIndex >= NumShaders)
			{
				break;
			}

			TArray<uint8> Uncompressed;
			Archive.DecompressShaderFromLibraryBuffer(ShaderIndex, Uncompressed);

			// Same records the group pass will dematerialize to
			FShaderRuntimeMaterializationInfo Info;
			Info.Frequency = Archive.ShaderEntries[ShaderIndex].GetFrequency();
			Info.bDestByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

			Builder->SurveyShapes(Uncompressed, CommittedTable, Worker, Info);
		}
	});
}

static void LayoutDictionarySample(
	const FSharedMaterializationContext& Context,
	const FSerializedShaderArchiveBuffer& Archive,
	TConstArrayView<int32> ShaderIndices,
	bool bColumnGroups,
	TArray<uint8>& OutSample)
{
	TArray<TArray<uint8>> Payloads;
	Payloads.SetNum(ShaderIndices.Num());

	// The group pass in miniature: dematerialize, cluster, hash
	for (int32 i = 0; i < ShaderIndices.Num(); i++)
	{
		const int32 ShaderIndex = ShaderIndices[i];

		TArray<uint8> Stock;
		Archive.DecompressShaderFromLibraryBuffer(ShaderIndex, Stock);

		// Infos as the group pass sets them
		FShaderRuntimeMaterializationInfo DematerializeInfo;
		DematerializeInfo.Frequency = Archive.ShaderEntries[ShaderIndex].GetFrequency();
		DematerializeInfo.bDestByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

		FShaderRuntimeMaterializationInfo ClusterInfo = DematerializeInfo;
		ClusterInfo.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

		FShaderRuntimeMaterializationInfo HashInfo;
		HashInfo.Frequency = DematerializeInfo.Frequency;
		HashInfo.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();

		TArray<uint8> Dematerialized;
		Context.Builder->Dematerialize(Stock, Context.CanonicalTable, DematerializeInfo, Dematerialized);

		if (!Context.Builder->Cluster(Dematerialized, Context.CanonicalTable, ClusterInfo, Payloads[i]))
		{
			Payloads[i] = MoveTemp(Dematerialized);
		}

		Context.Builder->PrecomputeContainerHash(Payloads[i], Context.CanonicalTable, HashInfo);
	}

	// Columns when the groups ship as columns, else shader after shader
	if (bColumnGroups)
	{
		TArray<FShaderRuntimeGroupShader> Shaders;
		Shaders.SetNum(ShaderIndices.Num());
		for (int32 i = 0; i < ShaderIndices.Num(); i++)
		{
			Shaders[i].ShaderCode = Payloads[i];
			Shaders[i].Frequency = Archive.ShaderEntries[ShaderIndices[i]].GetFrequency();
		}

		FShaderRuntimeMaterializationInfo Info;
		Info.bSourceByteAlignedRecords = IsShaderRuntimeByteAlignmentEnabled();
		if (FShaderColumnLayoutDXIL::LayoutGroup(Shaders, Info.bSourceByteAlignedRecords, OutSample))
		{
			return;
		}
	}

	OutSample.Reset();
	for (const TArray<uint8>& Payload : Payloads)
	{
		OutSample.Append(Payload);
	}
}

void GatherDictionarySamples(
	const FSharedMaterializationContext& Context,
	const FSerializedShaderArchiveBuffer& Archive,
	const FIoStoreShaderCodeArchiveHeader& Header,
	int64 TargetBytes,
	bool bColumnGroups,
	TArray<TArray<uint8>>& OutSamples)
{
	constexpr int32 SpreadStep = 101;
	constexpr int32 BatchGroups = 64;

	// Largest step below the spread that is coprime with the count, the walk visits every group once
	const int32 GroupCount = Header.ShaderGroupEntries.Num();
	int32 Step = FMath::Min(SpreadStep, FMath::Max(1, GroupCount));
	while (Step > 1 && FMath::GreatestCommonDivisor(Step, GroupCount) != 1)
	{
		Step--;
	}

	// The archive's own engine groups, laid out in batches until its share is gathered
	int64 GatheredBytes = 0;
	for (int32 Walked = 0; Walked < GroupCount && GatheredBytes < TargetBytes; Walked += BatchGroups)
	{
		const int32 BatchCount = FMath::Min(BatchGroups, GroupCount - Walked);
		TArray<TArray<uint8>> Batch;
		Batch.SetNum(BatchCount);
		ParallelFor(BatchCount, [&](int32 BatchIndex)
		{
			const int32 GroupIndex = static_cast<int32>(((static_cast<int64>(Walked) + BatchIndex) * Step) % GroupCount);
			const FIoStoreShaderGroupEntry& Group = Header.ShaderGroupEntries[GroupIndex];

			TArray<int32> ShaderIndices;
			ShaderIndices.Reserve(Group.NumShaders);
			for (uint32 i = 0; i < Group.NumShaders; i++)
			{
				ShaderIndices.Add(static_cast<int32>(Header.ShaderIndices[Group.ShaderIndicesOffset + i]));
			}

			LayoutDictionarySample(Context, Archive, ShaderIndices, bColumnGroups, Batch[BatchIndex]);
		}, EParallelForFlags::Unbalanced);

		for (TArray<uint8>& Sample : Batch)
		{
			if (GatheredBytes >= TargetBytes)
			{
				break;
			}

			GatheredBytes += Sample.Num();
			OutSamples.Add(MoveTemp(Sample));
		}
	}
}

} // namespace UE::IoStore::Private
