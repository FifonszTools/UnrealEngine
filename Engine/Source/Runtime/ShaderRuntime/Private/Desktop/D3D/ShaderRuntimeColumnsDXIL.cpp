// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "D3D/ShaderRuntimeColumnsDXIL.h"
#include "D3D/DXBCShaderFormatHelper.h"
#include "D3D/Materialization/LLVMClusterCommon.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LLVM/LLVMBitStreamWriter.h"
#include "GPUReshape/LLVM/LLVMBlockMetadata.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"

inline constexpr uint32 GColumnBlobAlignment = 8;
inline constexpr uint32 GColumnContainerIdentifier = 0x43425844;

static bool ReadTagRuns(FShaderColumnCursor& Cursor, uint32 Count, uint8* Bits)
{
	uint32 Position = 0;
	bool bCurrent = false;
	for (;;)
	{
		uint32 Run;
		if (!ShaderColumnReadVarUInt32(Cursor, Run) || Run > Count - Position)
		{
			return false;
		}

		if (bCurrent && Bits)
		{
			for (uint32 i = Position; i < Position + Run; i++)
			{
				Bits[i / 8] |= static_cast<uint8>(1u << (i % 8));
			}
		}

		Position += Run;
		if (Position == Count)
		{
			return true;
		}

		bCurrent = !bCurrent;
	}
}

FColumnFormatCache& FShaderRuntimeColumnsDXIL::FormatCache(FShaderColumnGroupState& State, const FShaderColumnCursors& Cursors)
{
	FScopeLock ScopeLock(&State.Lock);
	if (State.FormatCache)
	{
		return static_cast<FColumnFormatCache&>(*State.FormatCache);
	}

	FColumnFormatCache* Cache = new FColumnFormatCache();
	for (int32 i = 0; i < GColumnCachedBlockIds; i++)
	{
		Cache->LengthsColumns[i] = INDEX_NONE;
		Cache->FieldIdsColumns[i] = INDEX_NONE;
		Cache->RecordLimits[i] = 0;
	}

	// Record slots per block only as far as the field count columns reach
	for (int32 i = 0; i < Cursors.ColumnCount; i++)
	{
		const uint64 Key = Cursors.Keys[i];
		const uint32 BlockId = static_cast<uint32>((Key >> GColumnKeyBlockShift) & 0xFF);
		const uint32 RecordId = static_cast<uint32>((Key >> GColumnKeyRecordShift) & 0xFFFFFFFF);
		if (static_cast<EColumnKind>(Key >> GColumnKeyKindShift) == EColumnKind::FieldCounts && BlockId < GColumnCachedBlockIds && RecordId < GColumnCachedRecordIds)
		{
			Cache->RecordLimits[BlockId] = FMath::Max(Cache->RecordLimits[BlockId], static_cast<int32>(RecordId) + 1);
		}
	}

	int32 Slots = 0;
	for (int32 i = 0; i < GColumnCachedBlockIds; i++)
	{
		Cache->RecordBases[i] = Slots;
		Slots += Cache->RecordLimits[i];
	}

	Cache->RecordColumns.SetNumUninitialized(Slots);
	FMemory::Memset(Cache->RecordColumns.GetData(), 0xFF, Cache->RecordColumns.Num() * sizeof(FColumnRecordCache));

	// Every lookup resolved here, the cache is read only after this
	for (int32 i = 0; i < Cursors.ColumnCount; i++)
	{
		const uint64 Key = Cursors.Keys[i];
		const EColumnKind Kind = static_cast<EColumnKind>(Key >> GColumnKeyKindShift);
		const uint32 BlockId = static_cast<uint32>((Key >> GColumnKeyBlockShift) & 0xFF);
		const uint32 RecordId = static_cast<uint32>((Key >> GColumnKeyRecordShift) & 0xFFFFFFFF);
		const uint32 Slot = static_cast<uint32>(Key & 0xFFFF);
		if (BlockId >= GColumnCachedBlockIds)
		{
			continue;
		}

		FColumnRecordCache* Record = static_cast<int32>(RecordId) < Cache->RecordLimits[BlockId] ? &Cache->RecordColumns[Cache->RecordBases[BlockId] + RecordId] : nullptr;
		switch (Kind)
		{
			case EColumnKind::Lengths:
				Cache->LengthsColumns[BlockId] = i;
				break;
			case EColumnKind::FieldIds:
				Cache->FieldIdsColumns[BlockId] = i;
				break;
			case EColumnKind::FieldCounts:
				if (Record)
				{
					Record->Counts = i;
				}
				break;
			case EColumnKind::FieldArrays:
				if (Record)
				{
					Record->Arrays = i;
				}
				break;
			case EColumnKind::OpsModule:
			case EColumnKind::OpsType:
			case EColumnKind::OpsConstants:
			case EColumnKind::OpsMetadata:
			case EColumnKind::OpsFunction:
			case EColumnKind::OpsOther:
				if (Record && Slot == 0)
				{
					Record->Ops = i;
				}
				break;
			default:
				break;
		}
	}

	State.FormatCache.Reset(Cache);

	return *Cache;
}

FColumnDecoderDXIL::FColumnDecoderDXIL(FShaderColumnCursors& InCursors, FColumnFormatCache& InCache, FBitcodeArena* InArena)
	: Cursors(InCursors)
	, Cache(InCache)
	, Arena(InArena)
{
}

bool FColumnDecoderDXIL::Skip()
{
	return DecodeContainer<false>(nullptr, nullptr) && DecodeModule<false>(nullptr);
}

bool FColumnDecoderDXIL::ReadContainer(DXBCPhysicalBlockScan& DXBCScan, FColumnShaderView& View)
{
	return DecodeContainer<true>(&DXBCScan, &View);
}

bool FColumnDecoderDXIL::ReadModule(DXILPhysicalBlockScan& Scan)
{
	return DecodeModule<true>(&Scan);
}

FShaderColumnCursor* FColumnDecoderDXIL::Cursor(EColumnKind Kind, uint32 BlockId, uint32 RecordId, uint32 Slot)
{
	return Cursors.Find(ColumnKey(Kind, BlockId, RecordId, Slot));
}

FShaderColumnCursor* FColumnDecoderDXIL::CachedCursor(int32& Slot, EColumnKind Kind, uint32 BlockId, uint32 RecordId)
{
	if (Slot == INDEX_NONE)
	{
		Slot = Cursors.FindColumn(ColumnKey(Kind, BlockId, RecordId, 0));
	}

	return Slot != INDEX_NONE ? &Cursors.Columns[Slot] : nullptr;
}

template<bool bBuild>
bool FColumnDecoderDXIL::DecodeContainer(DXBCPhysicalBlockScan* DXBCScan, FColumnShaderView* View)
{
	FShaderColumnCursor* Container = Cursor(EColumnKind::Container);
	FShaderColumnCursor* Wrapper = Cursor(EColumnKind::Wrapper);
	if (!Container || !Wrapper)
	{
		return false;
	}

	// Bytes around the container
	uint32 PrefixBytes;
	uint32 SuffixBytes;
	const uint8* Prefix;
	const uint8* Suffix;
	if (!ShaderColumnReadVarUInt32(*Container, PrefixBytes) || !ShaderColumnReadBytes(*Wrapper, PrefixBytes, Prefix) ||
		!ShaderColumnReadVarUInt32(*Container, SuffixBytes) || !ShaderColumnReadBytes(*Wrapper, SuffixBytes, Suffix))
	{
		return false;
	}

	if constexpr (bBuild)
	{
		View->Prefix = TConstArrayView<uint8>(Prefix, static_cast<int32>(PrefixBytes));
		View->Suffix = TConstArrayView<uint8>(Suffix, static_cast<int32>(SuffixBytes));
	}

	// Container header
	const uint8* Checksum;
	uint32 Reserved;
	uint32 SectionCount;
	if (!ShaderColumnReadBytes(*Container, GColumnChecksumBytes, Checksum) || !ShaderColumnReadVarUInt32(*Container, Reserved) || !ShaderColumnReadVarUInt32(*Container, SectionCount))
	{
		return false;
	}

	if constexpr (bBuild)
	{
		DXBCScan->header.identifier = GColumnContainerIdentifier;
		FMemory::Memcpy(DXBCScan->header.privateChecksum, Checksum, GColumnChecksumBytes);
		DXBCScan->header.reserved = Reserved;
		DXBCScan->header.byteCount = 0;
		DXBCScan->header.chunkCount = SectionCount;
	}

	// Parts, the bitcode part is produced by the materialization
	for (uint32 i = 0; i < SectionCount; i++)
	{
		const uint8* FourCCBytes;
		if (!ShaderColumnReadBytes(*Container, sizeof(uint32), FourCCBytes))
		{
			return false;
		}

		uint32 FourCC;
		FMemory::Memcpy(&FourCC, FourCCBytes, sizeof(FourCC));
		if (FourCC == static_cast<uint32>(DXBCPhysicalBlockType::DXIL))
		{
			if constexpr (bBuild)
			{
				DXBCScan->AddPhysicalBlock(DXBCPhysicalBlockType::DXIL);
			}

			continue;
		}

		uint32 Length;
		const uint8* Bytes;
		FShaderColumnCursor* Part = Cursor(EColumnKind::Part, 0, FourCC);
		if (!Part || !ShaderColumnReadVarUInt32(*Container, Length) || !ShaderColumnReadBytes(*Part, Length, Bytes))
		{
			return false;
		}

		if constexpr (bBuild)
		{
			DXBCPhysicalBlock& Block = DXBCScan->AddPhysicalBlock(static_cast<DXBCPhysicalBlockType>(FourCC));
			Block.ptr = Bytes;
			Block.length = Length;
		}
	}

	return true;
}

template<bool bBuild>
bool FColumnDecoderDXIL::DecodeModule(DXILPhysicalBlockScan* Scan)
{
	FShaderColumnCursor* ModuleHeader = Cursor(EColumnKind::ModuleHeader);
	if (!ModuleHeader)
	{
		return false;
	}

	// Program header
	const uint8* ProgramVersion;
	const uint8* ProgramType;
	const uint8* Version;
	uint32 CodeOffset;
	if (!ShaderColumnReadBytes(*ModuleHeader, sizeof(uint16), ProgramVersion) || !ShaderColumnReadBytes(*ModuleHeader, sizeof(uint16), ProgramType) ||
		!ShaderColumnReadBytes(*ModuleHeader, sizeof(uint32), Version) || !ShaderColumnReadVarUInt32(*ModuleHeader, CodeOffset))
	{
		return false;
	}

	LLVMBlock* Root = nullptr;
	if constexpr (bBuild)
	{
		DXILHeader Header{};
		FMemory::Memcpy(&Header.programVersion, ProgramVersion, sizeof(Header.programVersion));
		FMemory::Memcpy(&Header.programType, ProgramType, sizeof(Header.programType));
		FMemory::Memcpy(&Header.version, Version, sizeof(Header.version));
		Header.identifier = static_cast<uint32>(DXBCPhysicalBlockType::DXIL);
		Header.codeOffset = CodeOffset;
		Scan->SetHeader(Header);
		Root = &Scan->GetRoot();
	}

	for (LLVMBlockMetadata*& Metadata : MetadataBlocks)
	{
		Metadata = nullptr;
	}

	UidCounter = 0;
	return DecodeBlock<bBuild>(Root, static_cast<uint32>(LLVMReservedBlock::Module));
}

template<bool bBuild>
bool FColumnDecoderDXIL::DecodeBlock(LLVMBlock* Block, uint32 BlockId)
{
	FShaderColumnCursor* Lengths = BlockId < GColumnCachedBlockIds ? CachedCursor(Cache.LengthsColumns[BlockId], EColumnKind::Lengths, BlockId) : Cursor(EColumnKind::Lengths, BlockId);
	if (!Lengths)
	{
		return false;
	}

	uint64 Header;
	uint32 ChildCount;
	if (!ShaderColumnReadVarUInt(*Lengths, Header) || !ShaderColumnReadVarUInt32(*Lengths, ChildCount))
	{
		return false;
	}

	const uint32 ElementCount = static_cast<uint32>(Header >> GColumnAbbreviationWidthBits);
	const uint32 AbbreviationSize = static_cast<uint32>(Header & ((1u << GColumnAbbreviationWidthBits) - 1));
	if (ChildCount > ElementCount && BlockId != static_cast<uint32>(LLVMReservedBlock::Info))
	{
		return false;
	}

	if constexpr (bBuild)
	{
		Block->id = BlockId;
		Block->uid = UidCounter++;
		Block->abbreviationSize = AbbreviationSize;
		Block->metadata = BlockId < GColumnCachedBlockIds ? MetadataBlocks[BlockId] : nullptr;
	}

	// Block info children carry only their id
	if (BlockId == static_cast<uint32>(LLVMReservedBlock::Info))
	{
		for (uint32 i = 0; i < ChildCount; i++)
		{
			uint32 Run;
			uint32 ChildId;
			if (!ShaderColumnReadVarUInt32(*Lengths, Run) || !ShaderColumnReadVarUInt32(*Lengths, ChildId))
			{
				return false;
			}

			if constexpr (bBuild)
			{
				LLVMBlockMetadata* Metadata = new LLVMBlockMetadata();
				Metadata->id = ChildId;
				Metadata->uid = UidCounter++;
				Block->blocks.Add(Metadata);
				if (ChildId < GColumnCachedBlockIds)
				{
					MetadataBlocks[ChildId] = Metadata;
				}
			}
		}

		return true;
	}

	// Child positions
	TArray<uint32, TInlineAllocator<16>> ChildPositions;
	TArray<uint32, TInlineAllocator<16>> ChildIds;
	ChildPositions.SetNumUninitialized(ChildCount);
	ChildIds.SetNumUninitialized(ChildCount);

	uint32 Position = 0;
	for (uint32 i = 0; i < ChildCount; i++)
	{
		uint32 Run;
		if (!ShaderColumnReadVarUInt32(*Lengths, Run) || !ShaderColumnReadVarUInt32(*Lengths, ChildIds[i]) || Run >= ElementCount - Position)
		{
			return false;
		}

		Position += Run;
		ChildPositions[i] = Position;
		Position++;
	}

	FShaderColumnCursor* FieldIds = BlockId < GColumnCachedBlockIds ? CachedCursor(Cache.FieldIdsColumns[BlockId], EColumnKind::FieldIds, BlockId) : Cursor(EColumnKind::FieldIds, BlockId);
	if (!FieldIds && ElementCount > ChildCount)
	{
		return false;
	}

	if constexpr (bBuild)
	{
		Block->elements.Reserve(ElementCount);
		Block->records.Reserve(ElementCount - ChildCount);
		Block->blocks.Reserve(ChildCount);
	}

	// Elements in order
	uint32 NextChild = 0;
	for (uint32 i = 0; i < ElementCount; i++)
	{
		if (NextChild < ChildCount && ChildPositions[NextChild] == i)
		{
			LLVMBlock* Child = nullptr;
			if constexpr (bBuild)
			{
				Child = new LLVMBlock();
				Block->AddBlock(Child);
			}

			if (!DecodeBlock<bBuild>(Child, ChildIds[NextChild++]))
			{
				return false;
			}

			continue;
		}

		uint32 RecordId;
		if (!FieldIds || !ShaderColumnReadVarUInt32(*FieldIds, RecordId))
		{
			return false;
		}

		LLVMRecord* Record = nullptr;
		if constexpr (bBuild)
		{
			Block->AddRecord(LLVMRecord());
			Record = &Block->records.Last();
			Record->id = RecordId;
		}

		if (!DecodeRecord<bBuild>(Record, BlockId, RecordId))
		{
			return false;
		}
	}

	return true;
}

template<bool bBuild>
bool FColumnDecoderDXIL::DecodeRecord(LLVMRecord* Record, uint32 BlockId, uint32 RecordId)
{
	if (RecordId == GClusterBlobRecordId && BlockId == static_cast<uint32>(LLVMReservedBlock::Function))
	{
		return DecodeBlob<bBuild>(Record);
	}

	// Column lookups cached per block and record id
	FColumnRecordCache Uncached;
	FColumnRecordCache& RecordCache = BlockId < GColumnCachedBlockIds && static_cast<int32>(RecordId) < Cache.RecordLimits[BlockId] ? Cache.RecordColumns[Cache.RecordBases[BlockId] + RecordId] : Uncached;
	FShaderColumnCursor* Counts = CachedCursor(RecordCache.Counts, EColumnKind::FieldCounts, BlockId, RecordId);
	if (!Counts)
	{
		return false;
	}

	uint32 OpCount;
	if (!ShaderColumnReadVarUInt32(*Counts, OpCount))
	{
		return false;
	}

	uint64_t* Ops = nullptr;
	if constexpr (bBuild)
	{
		Record->opCount = OpCount;
		if (OpCount > 0)
		{
			Ops = reinterpret_cast<uint64_t*>(Arena->Allocate(sizeof(uint64_t) * OpCount, alignof(uint64_t)));
			Record->ops = Ops;
		}
	}

	if (OpCount == 0)
	{
		return true;
	}

	// Slot columns sit back to back in key order
	const EColumnKind OpsKindOfBlock = OpsKind(BlockId);
	if (RecordCache.Ops == INDEX_NONE)
	{
		RecordCache.Ops = Cursors.FindColumn(ColumnKey(OpsKindOfBlock, BlockId, RecordId, 0));
		if (RecordCache.Ops == INDEX_NONE)
		{
			return false;
		}
	}

	const uint32 SlotCount = FMath::Min(OpCount, GColumnFieldSlots);
	const uint64 SlotKey = ColumnKey(OpsKindOfBlock, BlockId, RecordId, 0);
	const int32 LastSlot = RecordCache.Ops + static_cast<int32>(SlotCount) - 1;
	if (LastSlot >= Cursors.ColumnCount || Cursors.Keys[LastSlot] != SlotKey + SlotCount - 1)
	{
		return false;
	}

	// A walk only moves the cursors, deltas restart at the next shader anyway
	for (uint32 Slot = 0; Slot < SlotCount; Slot++)
	{
		FShaderColumnCursor& Slots = Cursors.Columns[RecordCache.Ops + Slot];
		if constexpr (!bBuild)
		{
			if (!ShaderColumnSkipVarUInt(Slots))
			{
				return false;
			}

			continue;
		}

		uint64 Encoded;
		if (!ShaderColumnReadVarUInt(Slots, Encoded))
		{
			return false;
		}

		Slots.Last += static_cast<uint64>(ShaderColumnZigZagDecode(Encoded));
		Ops[Slot] = Slots.Last;
	}

	if (OpCount <= GColumnFieldSlots)
	{
		return true;
	}

	FShaderColumnCursor* Arrays = CachedCursor(RecordCache.Arrays, EColumnKind::FieldArrays, BlockId, RecordId);
	if (!Arrays)
	{
		return false;
	}

	for (uint32 Slot = GColumnFieldSlots; Slot < OpCount; Slot++)
	{
		if constexpr (!bBuild)
		{
			if (!ShaderColumnSkipVarUInt(*Arrays))
			{
				return false;
			}

			continue;
		}

		uint64 Value;
		if (!ShaderColumnReadVarUInt(*Arrays, Value))
		{
			return false;
		}

		Ops[Slot] = Value;
	}

	return true;
}

template<bool bBuild>
bool FColumnDecoderDXIL::DecodeBlob(LLVMRecord* Record)
{
	FShaderColumnCursor* BlobHeader = Cursor(EColumnKind::BlobHeader);
	FShaderColumnCursor* Tags = Cursor(EColumnKind::Tags);
	FShaderColumnCursor* Tags2 = Cursor(EColumnKind::Tags2);
	FShaderColumnCursor* Rank = Cursor(EColumnKind::Rank);
	FShaderColumnCursor* Near = Cursor(EColumnKind::Near);
	FShaderColumnCursor* Far = Cursor(EColumnKind::Far);
	if (!BlobHeader || !Tags || !Tags2 || !Rank || !Near || !Far)
	{
		return false;
	}

	FColumnBlobStreams Streams;
	if (!ShaderColumnReadVarUInt32(*BlobHeader, Streams.ItemCount) || !ShaderColumnReadVarUInt32(*BlobHeader, Streams.RankBytes) ||
		!ShaderColumnReadVarUInt32(*BlobHeader, Streams.NearBytes) || !ShaderColumnReadVarUInt32(*BlobHeader, Streams.FarBytes))
	{
		return false;
	}

	const uint8* RankBytes;
	const uint8* NearBytes;
	const uint8* FarBytes;
	if (!ShaderColumnReadBytes(*Rank, Streams.RankBytes, RankBytes) || !ShaderColumnReadBytes(*Near, Streams.NearBytes, NearBytes) || !ShaderColumnReadBytes(*Far, Streams.FarBytes, FarBytes))
	{
		return false;
	}

	const uint32 TagBytes = (Streams.ItemCount + 8 - 1) / 8;
	if constexpr (!bBuild)
	{
		return ReadTagRuns(*Tags, Streams.ItemCount, nullptr) && ReadTagRuns(*Tags2, Streams.ItemCount, nullptr);
	}
	else
	{
		// Header in the shape the expansion reads
		DXStream HeaderStream;
		LLVMBitStreamWriter Header(HeaderStream);
		Header.VBR<uint32>(Streams.ItemCount, GClusterHeaderVBRWidth);
		Header.AlignDWord();
		Header.VBR<uint32>(Streams.RankBytes, GClusterHeaderVBRWidth);
		Header.VBR<uint32>(Streams.NearBytes, GClusterHeaderVBRWidth);
		Header.VBR<uint32>(Streams.FarBytes, GClusterHeaderVBRWidth);
		Header.AlignDWord();
		Header.Close();

		// Streams back to back in whole qwords
		const uint32 HeaderBytes = HeaderStream.GetByteSize();
		const uint32 BlobBytes = Align(HeaderBytes + 2 * TagBytes + Streams.RankBytes + Streams.NearBytes + Streams.FarBytes, GColumnBlobAlignment);
		uint8* Blob = Arena->Allocate(FMath::Max(GColumnBlobAlignment, BlobBytes), GColumnBlobAlignment);
		FMemory::Memzero(Blob, BlobBytes);
		FMemory::Memcpy(Blob, HeaderStream.GetData(), HeaderBytes);

		uint8* TagBits = Blob + HeaderBytes;
		if (!ReadTagRuns(*Tags, Streams.ItemCount, TagBits) || !ReadTagRuns(*Tags2, Streams.ItemCount, TagBits + TagBytes))
		{
			return false;
		}

		uint8* Streams3 = TagBits + 2 * TagBytes;
		FMemory::Memcpy(Streams3, RankBytes, Streams.RankBytes);
		FMemory::Memcpy(Streams3 + Streams.RankBytes, NearBytes, Streams.NearBytes);
		FMemory::Memcpy(Streams3 + Streams.RankBytes + Streams.NearBytes, FarBytes, Streams.FarBytes);

		Record->blob = Blob;
		Record->blobSize = BlobBytes;
		return true;
	}
}
