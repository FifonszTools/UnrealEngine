// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderLibrary/DXIL/ShaderColumnLayoutDXIL.h"
#include "Columns/ShaderColumnFormat.h"
#include "D3D/DXBCShaderFormatHelper.h"
#include "D3D/Materialization/LLVMClusterCommon.h"
#include "D3D/ShaderRuntimeColumnsDXIL.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<bool> CVarShaderRuntimeColumnGroupsEnabled(
	TEXT("r.ShaderRuntime.ColumnGroups.Enabled"),
	true,
	TEXT("If true, dematerialized shader groups ship as column groups, this requires BitExact.")
);

bool FShaderColumnLayoutDXIL::IsEnabled()
{
	return CVarShaderRuntimeColumnGroupsEnabled.GetValueOnAnyThread();
}

namespace
{

class FShaderColumnWriter
{
public:
	int32 ColumnIndex(uint64 Key)
	{
		if (const int32* Existing = Index.Find(Key))
		{
			return *Existing;
		}

		Index.Add(Key, Data.Num());
		Keys.Add(Key);
		Last.Add(0);
		Data.AddDefaulted();

		return Data.Num() - 1;
	}

	TArray<uint8>& Column(uint64 Key)
	{
		return Data[ColumnIndex(Key)];
	}

	void Value(uint64 Key, uint64 InValue)
	{
		ShaderColumnWriteVarUInt(Column(Key), InValue);
	}

	void Delta(uint64 Key, uint64 InValue)
	{
		const int32 Column = ColumnIndex(Key);
		const int64 Difference = static_cast<int64>(InValue - Last[Column]);
		Last[Column] = InValue;
		ShaderColumnWriteVarUInt(Data[Column], ShaderColumnZigZagEncode(Difference));
	}

	void Bytes(uint64 Key, const void* Ptr, int64 Count)
	{
		Column(Key).Append(static_cast<const uint8*>(Ptr), static_cast<int32>(Count));
	}

	void BeginShader()
	{
		for (uint64& Value : Last)
		{
			Value = 0;
		}
	}

	void Finish(int32 ShaderCount, TArray<uint8>& Out) const
	{
		TArray<int32> Order;
		Order.SetNumUninitialized(Keys.Num());
		for (int32 i = 0; i < Keys.Num(); i++)
		{
			Order[i] = i;
		}

		Order.Sort([this](int32 A, int32 B) { return Keys[A] < Keys[B]; });

		int64 Total = 0;
		for (const TArray<uint8>& Column : Data)
		{
			Total += Column.Num();
		}

		Out.Reserve(Out.Num() + static_cast<int32>(Total) + Keys.Num() * (sizeof(uint64) + sizeof(uint32)));

		// Header and directory
		Out.Append(reinterpret_cast<const uint8*>(&GShaderColumnGroupMagic), sizeof(GShaderColumnGroupMagic));
		Out.Append(reinterpret_cast<const uint8*>(&GShaderColumnGroupVersion), sizeof(GShaderColumnGroupVersion));
		ShaderColumnWriteVarUInt(Out, static_cast<uint64>(ShaderCount));
		ShaderColumnWriteVarUInt(Out, static_cast<uint64>(Keys.Num()));

		uint64 PreviousKey = 0;
		for (int32 Column : Order)
		{
			ShaderColumnWriteVarUInt(Out, Keys[Column] - PreviousKey);
			ShaderColumnWriteVarUInt(Out, static_cast<uint64>(Data[Column].Num()));
			PreviousKey = Keys[Column];
		}

		// Columns in key order
		for (int32 Column : Order)
		{
			Out.Append(Data[Column]);
		}
	}

private:
	/** Column index by key */
	TMap<uint64, int32> Index;

	/** Key per column */
	TArray<uint64> Keys;

	/** Bytes per column */
	TArray<TArray<uint8>> Data;

	/** Last value per delta column */
	TArray<uint64> Last;
};

void WriteTagRuns(const uint8* Bits, uint32 Count, TArray<uint8>& Out)
{
	uint32 Run = 0;
	bool bCurrent = false;
	for (uint32 i = 0; i < Count; i++)
	{
		const bool bBit = (Bits[i / 8] >> (i % 8)) & 1u;
		if (bBit == bCurrent)
		{
			Run++;
			continue;
		}

		ShaderColumnWriteVarUInt(Out, Run);
		Run = 1;
		bCurrent = bBit;
	}

	ShaderColumnWriteVarUInt(Out, Run);
}

bool ReadBlobStreams(const uint8* Blob, uint64 BlobBytes, FColumnBlobStreams& Out)
{
	LLVMBitStreamReader Header(Blob, static_cast<uint32>((BlobBytes + sizeof(uint64) - 1) / sizeof(uint64)));
	Out.ItemCount = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Header.AlignDWord();
	Out.RankBytes = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Out.NearBytes = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Out.FarBytes = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Header.AlignDWord();
	Out.HeaderBytes = static_cast<uint32>(Header.GetSafeData() - Blob);

	const uint64 TagBytes = (Out.ItemCount + 8 - 1) / 8;
	return !Header.IsError() && Out.HeaderBytes + 2 * TagBytes + Out.RankBytes + Out.NearBytes + Out.FarBytes <= BlobBytes;
}

bool LayoutBlob(const LLVMRecord& Record, FShaderColumnWriter& Writer)
{
	FColumnBlobStreams Streams;
	if (!ReadBlobStreams(Record.blob, Record.blobSize, Streams))
	{
		return false;
	}

	const uint32 TagBytes = (Streams.ItemCount + 8 - 1) / 8;
	const uint8* Tags = Record.blob + Streams.HeaderBytes;
	const uint8* Tags2 = Tags + TagBytes;
	const uint8* Rank = Tags2 + TagBytes;
	const uint8* Near = Rank + Streams.RankBytes;
	const uint8* Far = Near + Streams.NearBytes;

	Writer.Value(ColumnKey(EColumnKind::BlobHeader, 0, 0, 0), Streams.ItemCount);
	Writer.Value(ColumnKey(EColumnKind::BlobHeader, 0, 0, 0), Streams.RankBytes);
	Writer.Value(ColumnKey(EColumnKind::BlobHeader, 0, 0, 0), Streams.NearBytes);
	Writer.Value(ColumnKey(EColumnKind::BlobHeader, 0, 0, 0), Streams.FarBytes);
	WriteTagRuns(Tags, Streams.ItemCount, Writer.Column(ColumnKey(EColumnKind::Tags, 0, 0, 0)));
	WriteTagRuns(Tags2, Streams.ItemCount, Writer.Column(ColumnKey(EColumnKind::Tags2, 0, 0, 0)));
	Writer.Bytes(ColumnKey(EColumnKind::Rank, 0, 0, 0), Rank, Streams.RankBytes);
	Writer.Bytes(ColumnKey(EColumnKind::Near, 0, 0, 0), Near, Streams.NearBytes);
	Writer.Bytes(ColumnKey(EColumnKind::Far, 0, 0, 0), Far, Streams.FarBytes);

	return true;
}

bool LayoutRecord(const LLVMRecord& Record, uint32 BlockId, FShaderColumnWriter& Writer)
{
	Writer.Value(ColumnKey(EColumnKind::FieldIds, BlockId, 0, 0), Record.id);

	// The cluster blob keeps its streams, no other record may carry one
	if (Record.id == GClusterBlobRecordId && BlockId == static_cast<uint32>(LLVMReservedBlock::Function))
	{
		return Record.blob && LayoutBlob(Record, Writer);
	}

	if (Record.blob)
	{
		return false;
	}

	Writer.Value(ColumnKey(EColumnKind::FieldCounts, BlockId, Record.id, 0), Record.opCount);

	const EColumnKind Ops = OpsKind(BlockId);
	for (uint32 Slot = 0; Slot < Record.opCount; Slot++)
	{
		if (Slot < GColumnFieldSlots)
		{
			Writer.Delta(ColumnKey(Ops, BlockId, Record.id, Slot), Record.ops[Slot]);
		}
		else
		{
			Writer.Value(ColumnKey(EColumnKind::FieldArrays, BlockId, Record.id, 0), Record.ops[Slot]);
		}
	}

	return true;
}

bool LayoutBlock(const LLVMBlock& Block, FShaderColumnWriter& Writer)
{
	const uint64 LengthsKey = ColumnKey(EColumnKind::Lengths, Block.id, 0, 0);
	if (Block.abbreviationSize >= (1u << GColumnAbbreviationWidthBits))
	{
		return false;
	}

	// Abbreviation elements are not kept, the permutation defines its own
	uint32 KeptCount = 0;
	uint32 ChildCount = 0;
	for (const LLVMBlockElement& Element : Block.elements)
	{
		KeptCount += Element.Is(LLVMBlockElementType::Record) || Element.Is(LLVMBlockElementType::Block);
		ChildCount += Element.Is(LLVMBlockElementType::Block);
	}

	Writer.Value(LengthsKey, (static_cast<uint64>(KeptCount) << GColumnAbbreviationWidthBits) | Block.abbreviationSize);

	// Block info children are not elements, only their ids survive
	if (Block.id == static_cast<uint32>(LLVMReservedBlock::Info))
	{
		Writer.Value(LengthsKey, Block.blocks.Num());
		for (const LLVMBlock* Child : Block.blocks)
		{
			Writer.Value(LengthsKey, 0);
			Writer.Value(LengthsKey, Child->id);
		}

		return true;
	}

	// Child positions as record runs ahead of them
	Writer.Value(LengthsKey, ChildCount);

	uint32 Kept = 0;
	uint32 RunStart = 0;
	for (const LLVMBlockElement& Element : Block.elements)
	{
		if (Element.Is(LLVMBlockElementType::Block))
		{
			Writer.Value(LengthsKey, Kept - RunStart);
			Writer.Value(LengthsKey, Block.blocks[Element.id]->id);
			RunStart = Kept + 1;
		}

		Kept += Element.Is(LLVMBlockElementType::Record) || Element.Is(LLVMBlockElementType::Block);
	}

	for (const LLVMBlockElement& Element : Block.elements)
	{
		switch (static_cast<LLVMBlockElementType>(Element.type))
		{
			case LLVMBlockElementType::Record:
				if (!LayoutRecord(Block.records[Element.id], Block.id, Writer))
				{
					return false;
				}
				break;
			case LLVMBlockElementType::Block:
				if (!LayoutBlock(*Block.blocks[Element.id], Writer))
				{
					return false;
				}
				break;
			default:
				break;
		}
	}

	return true;
}

bool LayoutShader(const FShaderRuntimeGroupShader& Shader, bool bByteAlignedRecords, FShaderColumnWriter& Writer)
{
	FBitcodeArena& Arena = FBitcodeArena::Get();
	FBitcodeArenaMark Mark(Arena);

	FShaderFormatChunksDXBC Chunks;
	DecomposeShaderChunksDXBC(Shader.ShaderCode, Shader.Frequency, Chunks);

	DXBCPhysicalBlockScan DXBCScan(Arena);
	if (!DXBCScan.Scan(Chunks.ShaderChunk.GetData(), Chunks.ShaderChunk.Num()))
	{
		return false;
	}

	DXBCPhysicalBlock* DXILBlock = DXBCScan.GetPhysicalBlock(DXBCPhysicalBlockType::DXIL);
	if (!DXILBlock || DXILBlock->length < sizeof(DXILHeader))
	{
		return false;
	}

	DXILPhysicalBlockScan Scan(Arena);
	Scan.SetRecordByteAlignment(bByteAlignedRecords);
	if (!Scan.Scan(DXILBlock->ptr, DXILBlock->length))
	{
		return false;
	}

	// Bytes around the container
	const uint8* Base = Shader.ShaderCode.GetData();
	const int64 PrefixBytes = Chunks.ShaderChunk.GetData() - Base;
	const int64 SuffixBytes = Shader.ShaderCode.Num() - PrefixBytes - Chunks.ShaderChunk.Num();
	const uint64 ContainerKey = ColumnKey(EColumnKind::Container, 0, 0, 0);
	const uint64 WrapperKey = ColumnKey(EColumnKind::Wrapper, 0, 0, 0);
	Writer.Value(ContainerKey, PrefixBytes);
	Writer.Bytes(WrapperKey, Base, PrefixBytes);
	Writer.Value(ContainerKey, SuffixBytes);
	Writer.Bytes(WrapperKey, Chunks.ShaderChunk.GetData() + Chunks.ShaderChunk.Num(), SuffixBytes);

	// Container header and parts
	Writer.Bytes(ContainerKey, DXBCScan.header.privateChecksum, GColumnChecksumBytes);
	Writer.Value(ContainerKey, DXBCScan.header.reserved);
	Writer.Value(ContainerKey, DXBCScan.GetSectionCount());
	for (uint32 i = 0; i < DXBCScan.GetSectionCount(); i++)
	{
		const uint32 FourCC = DXBCScan.GetSectionUnexposedType(i);
		Writer.Bytes(ContainerKey, &FourCC, sizeof(FourCC));
		if (FourCC == static_cast<uint32>(DXBCPhysicalBlockType::DXIL))
		{
			continue;
		}

		const DXBCPhysicalBlock& Part = DXBCScan.GetPhysicalBlock(i);
		Writer.Value(ContainerKey, Part.length);
		Writer.Bytes(ColumnKey(EColumnKind::Part, 0, FourCC, 0), Part.ptr, Part.length);
	}

	// Program header
	const DXILHeader* Header = reinterpret_cast<const DXILHeader*>(DXILBlock->ptr);
	const uint64 ModuleHeaderKey = ColumnKey(EColumnKind::ModuleHeader, 0, 0, 0);
	Writer.Bytes(ModuleHeaderKey, &Header->programVersion, sizeof(Header->programVersion));
	Writer.Bytes(ModuleHeaderKey, &Header->programType, sizeof(Header->programType));
	Writer.Bytes(ModuleHeaderKey, &Header->version, sizeof(Header->version));
	Writer.Value(ModuleHeaderKey, Header->codeOffset);

	return LayoutBlock(Scan.GetRoot(), Writer);
}

} // namespace

bool FShaderColumnLayoutDXIL::LayoutGroup(TConstArrayView<FShaderRuntimeGroupShader> Shaders, bool bByteAlignedRecords, TArray<uint8>& Out)
{
	FShaderColumnWriter Writer;
	for (int32 i = 0; i < Shaders.Num(); i++)
	{
		// Delta columns restart at every shader, a cursor needs no value state
		Writer.BeginShader();
		if (!LayoutShader(Shaders[i], bByteAlignedRecords, Writer))
		{
			return false;
		}
	}

	Writer.Finish(Shaders.Num(), Out);

	return true;
}
