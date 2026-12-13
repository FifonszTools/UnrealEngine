// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "D3D/ShaderRuntimeClusteringDXIL.h"
#include "D3D/Materialization/LLVMClusterAbbreviations.h"
#include "D3D/Materialization/LLVMClusterOperands.h"
#include "GPUReshape/DXStream.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LLVM/LLVMBitStreamWriter.h"
#include "Hash/xxhash.h"
#include "ShaderRuntimeCommon.h"

static constexpr uint32 GClusterOperandPoolChunk = 1024;
static constexpr uint32 GClusterReserveRecordsPerTile = 4;

bool FShaderRuntimeClusteringDXIL::IsInstructionRecord(uint32 Id)
{
	switch (static_cast<LLVMFunctionRecord>(Id))
	{
		case LLVMFunctionRecord::InstBinOp:
		case LLVMFunctionRecord::InstCast:
		case LLVMFunctionRecord::InstGEP:
		case LLVMFunctionRecord::InstInBoundsGEP:
		case LLVMFunctionRecord::InstSelect:
		case LLVMFunctionRecord::InstVSelect:
		case LLVMFunctionRecord::InstExtractELT:
		case LLVMFunctionRecord::InstInsertELT:
		case LLVMFunctionRecord::InstExtractVal:
		case LLVMFunctionRecord::InstInsertVal:
		case LLVMFunctionRecord::InstShuffleVec:
		case LLVMFunctionRecord::InstCmp:
		case LLVMFunctionRecord::InstCmp2:
		case LLVMFunctionRecord::InstRet:
		case LLVMFunctionRecord::InstBr:
		case LLVMFunctionRecord::InstSwitch:
		case LLVMFunctionRecord::InstUnreachable:
		case LLVMFunctionRecord::InstPhi:
		case LLVMFunctionRecord::InstAlloca:
		case LLVMFunctionRecord::InstLoad:
		case LLVMFunctionRecord::InstStore:
		case LLVMFunctionRecord::InstStore2:
		case LLVMFunctionRecord::InstCall:
		case LLVMFunctionRecord::InstCall2:
		case LLVMFunctionRecord::InstAtomicRW:
		case LLVMFunctionRecord::InstCmpXchg:
			return true;
		default:
			return false;
	}
}

bool FShaderRuntimeClusteringDXIL::IsClustered(const LLVMBlock& Block)
{
	if (Block.records.IsEmpty())
	{
		return false;
	}

	// The header record carries the flag
	const LLVMRecord& Header = Block.records.Last();

	return Header.id == CanonicalGenericHeaderRecordId && Header.opCount >= 2 && (Header.ops[1] & GClusterHeaderFlagClustered) != 0;
}

struct FClusterOperandPool
{
	uint64_t* Take(uint32 Count)
	{
		if (Count > static_cast<uint32>(End - Cursor))
		{
			// Oversize operands bypass the pool
			if (Count > GClusterOperandPoolChunk)
			{
				return reinterpret_cast<uint64_t*>(Arena.Allocate(Count * sizeof(uint64_t), static_cast<uint32>(alignof(uint64_t))));
			}

			Cursor = reinterpret_cast<uint64_t*>(Arena.Allocate(GClusterOperandPoolChunk * sizeof(uint64_t), static_cast<uint32>(alignof(uint64_t))));
			End = Cursor + GClusterOperandPoolChunk;
		}

		uint64_t* Operands = Cursor;
		Cursor += Count;

		return Operands;
	}

	/** Arena the chunks come from */
	FBitcodeArena& Arena;

	/** Next free operand of the chunk */
	uint64_t* Cursor = nullptr;

	/** End of the chunk */
	uint64_t* End = nullptr;
};

static void CarryElement(const LLVMBlock& Block, const LLVMBlockElement& Element, const LLVMRecord* Blob, TArray<LLVMRecord, TArenaAllocator<>>& NewRecords, TArray<LLVMBlockElement, TArenaAllocator<>>& NewElements)
{
	// The blob abbreviation leaves with it
	if (Element.Is(LLVMBlockElementType::Abbreviation))
	{
		if (Blob->abbreviation.type == LLVMRecordAbbreviationType::BlockLocal && Element.id == Blob->abbreviation.abbreviationId)
		{
			return;
		}

		NewElements.Add(Element);
		return;
	}

	if (!Element.Is(LLVMBlockElementType::Record))
	{
		NewElements.Add(Element);
		return;
	}

	// Instructions are re-emitted in stream order where the blob was
	const LLVMRecord& Record = Block.records[Element.id];
	if (FShaderRuntimeClusteringDXIL::IsInstructionRecord(Record.id))
	{
		return;
	}

	NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Record, NewRecords.Num()));
	NewRecords.Add(Record);
}

static bool ExpandFailure(const TCHAR* Reason, uint32 Item)
{
	UE_LOGF(LogShaderRuntime, Error, "Clustered function block rejected at item %u: %ls", Item, Reason);

	return false;
}

static bool UntiledHasValue(const LLVMRecord& Record, const FLLVMClusterTable& Table, const FClusterExpandContext& Expand)
{
	const LLVMFunctionRecord Kind = static_cast<LLVMFunctionRecord>(Record.id);
	if (!IsCallRecord(Kind))
	{
		return HasValueAllocation(Kind, Record.opCount);
	}

	// Dematerialization time records carry the exact flag
	if (!Expand.Materialization)
	{
		return Record.hasValue;
	}

	// Canonical function types answer from the table, runtime ones from the module's carry mask
	FModuleMaterializationContext& Context = *Expand.Materialization;
	const uint32 TypeRef = Record.Op32(GClusterCallFunctionTypeOperand);
	if (Indexing::IsCanonical(Context.TypeTable, TypeRef))
	{
		const uint32 CanonicalIndex = static_cast<uint32>(Indexing::GetCanonicalIndex(Context.TypeTable, TypeRef));

		return Table.FunctionTypeHasValue.IsValidIndex(CanonicalIndex) && Table.FunctionTypeHasValue[CanonicalIndex];
	}

	if (!Context.TypeTable.InlineToLocalIds.IsValidIndex(static_cast<int32>(TypeRef)))
	{
		return false;
	}

	const uint32 LocalId = Context.TypeTable.InlineToLocalIds[static_cast<int32>(TypeRef)];

	return Context.TypeTable.TypeValueCarryMask.IsValidIndex(LocalId) && Context.TypeTable.TypeValueCarryMask[LocalId];
}

bool FShaderRuntimeClusteringDXIL::ExpandFunctionBlock(LLVMBlock& Block, const FLLVMClusterTable& Table, const FClusterExpandContext& Expand)
{
	constexpr uint32 RankSuccessorEnd = 0x40;
	constexpr uint32 RankTwoByteHighMask = 0x3F;

	// Find the blob and the records that stayed plain
	const LLVMRecord* Blob = nullptr;

	TArray<int32, TArenaAllocator<>> UntiledRecords;
	UntiledRecords.Reserve(Block.records.Num());

	for (const LLVMBlockElement& Element : Block.elements)
	{
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			continue;
		}

		const LLVMRecord& Record = Block.records[Element.id];
		if (Record.id == GClusterBlobRecordId)
		{
			Blob = &Record;
		}
		else if (IsInstructionRecord(Record.id))
		{
			UntiledRecords.Add(Element.id);
		}
	}

	// No blob?
	if (!Blob || !Blob->blob)
	{
		return ExpandFailure(TEXT("no blob record"), 0);
	}

	// Pops with the blob if it was the last definition
	const bool bBlobAbbreviationLast = Blob->abbreviation.type == LLVMRecordAbbreviationType::BlockLocal && static_cast<int32>(Blob->abbreviation.abbreviationId) == Block.abbreviations.Num() - 1;

	// Abbreviations the expanded records take
	FClusterAbbreviationPicks Picks;
	PickAbbreviations(Block, Picks);

	// Header: item count, then the rank, near and far stream lengths
	LLVMBitStreamReader Header(Blob->blob, (Blob->blobSize + sizeof(uint64) - 1) / sizeof(uint64));
	const uint32 ItemCount = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Header.AlignDWord();
	const uint32 RankLength = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	const uint32 NearLength = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	const uint32 FarLength = Header.VBR<uint32>(GClusterHeaderVBRWidth);
	Header.AlignDWord();

	// Stream starts
	const uint32 TagBytes = (ItemCount + 8 - 1) / 8;
	const uint8* Tags = Header.GetSafeData();
	const uint8* Tags2 = Tags + TagBytes;
	const uint8* Rank = Tags2 + TagBytes;
	const uint8* Near = Rank + RankLength;
	const uint8* Far = Near + NearLength;

	// Streams within the blob?
	if (Far + FarLength > Blob->blob + Blob->blobSize)
	{
		return ExpandFailure(TEXT("stream lengths exceed the blob"), 0);
	}

	// The header record is still last, the materializer pops it afterwards
	const uint32 TypeBias = Expand.TypeBias;
	const uint32 ValueBias = static_cast<uint32>(Block.records.Last().ops[0]);

	// Reader side state, kept in step with the writer
	FClusterOperandPool Operands{ FBitcodeArena::Get() };

	// Records ahead of the blob keep their place, the expansion follows, the rest trails
	TArray<LLVMRecord, TArenaAllocator<>> NewRecords;
	TArray<LLVMBlockElement, TArenaAllocator<>> NewElements;
	// Tiles expand to a few records each, plain items to one
	uint32 TileCount = 0;
	for (uint32 i = 0; i < TagBytes; i++)
	{
		TileCount += FMath::CountBits(Tags[i]);
	}

	const int32 ExpectedRecords = Block.records.Num() + static_cast<int32>(ItemCount - TileCount + TileCount * GClusterReserveRecordsPerTile);
	NewRecords.Reserve(ExpectedRecords);
	NewElements.Reserve(Block.elements.Num() + ExpectedRecords);

	int32 BlobElement = 0;
	for (; BlobElement < Block.elements.Num(); BlobElement++)
	{
		const LLVMBlockElement& Element = Block.elements[BlobElement];
		if (Element.Is(LLVMBlockElementType::Record) && &Block.records[Element.id] == Blob)
		{
			break;
		}

		CarryElement(Block, Element, Blob, NewRecords, NewElements);
	}

	TArray<uint32, TArenaAllocator<>> ItemFirstValue;
	ItemFirstValue.Reserve(ItemCount);

	FClusterValueCache Cache;
	FClusterFarList FarDictionary;
	TArray<int64, TInlineAllocator<32>> Locals;
	TArray<int64, TInlineAllocator<GClusterCodePrevSlotEnd>> PreviousLocals;

	uint32 ValuesBefore = 0;
	uint32 CurrentBlock = 0;
	uint32 PreviousShape = ~0u;
	int32 NextUntiled = 0;

	// Decode every item
	for (uint32 Item = 0; Item < ItemCount; Item++)
	{
		ItemFirstValue.Add(ValuesBefore);

		// Untiled?
		if (!((Tags[Item / 8] >> (Item % 8)) & 1u))
		{
			if (NextUntiled >= UntiledRecords.Num())
			{
				return ExpandFailure(TEXT("more untiled items than untiled records"), Item);
			}

			// Plain record, taken in order
			const LLVMRecord& Record = Block.records[UntiledRecords[NextUntiled++]];
			NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Record, NewRecords.Num()));
			NewRecords.Add(Record);

			ValuesBefore += UntiledHasValue(Record, Table, Expand);
			CurrentBlock += IsTerminatorRecord(Record.id);
			continue;
		}

		// Rank
		uint32 ShapeRank;
		const uint8 RankCode = *Rank++;
		if (RankCode < RankSuccessorEnd)
		{
			if (PreviousShape == ~0u)
			{
				return ExpandFailure(TEXT("successor code without a previous shape"), Item);
			}

			const FLLVMClusterShape& Previous = Table.Shapes[PreviousShape];
			if (RankCode >= Previous.SuccessorCount)
			{
				return ExpandFailure(TEXT("successor code beyond the list"), Item);
			}

			ShapeRank = Table.Successors[Previous.SuccessorOffset + RankCode];
		}
		else if (RankCode < GClusterRankTwoByteBase)
		{
			ShapeRank = RankCode - GClusterRankDirectBase;
		}
		else if (RankCode < GClusterRankThreeByteBase)
		{
			ShapeRank = GClusterRankDirectRange + ((static_cast<uint32>(RankCode & RankTwoByteHighMask) << 8) | Rank[0]);
			Rank += 1;
		}
		else
		{
			ShapeRank = GClusterRankDirectRange + GClusterRankTwoByteRange + ((static_cast<uint32>(RankCode & GClusterRankThreeByteMask) << (2 * 8)) | (static_cast<uint32>(Rank[0]) << 8) | Rank[1]);
			Rank += 2;
		}

		// Rank within the table?
		if (!Table.Shapes.IsValidIndex(ShapeRank))
		{
			return ExpandFailure(TEXT("rank beyond the shape table"), Item);
		}

		const FLLVMClusterShape& Shape = Table.Shapes[ShapeRank];
		PreviousShape = ShapeRank;

		// Predicted slot mask?
		uint8 PredictedMask = 0;
		if ((Tags2[Item / 8] >> (Item % 8)) & 1u)
		{
			PredictedMask = *Near++;
		}

		// External arguments
		Locals.SetNumUninitialized(Shape.ExternalCount);
		for (uint32 ArgIndex = 0; ArgIndex < Shape.ExternalCount; ArgIndex++)
		{
			int64 Local;

			if (ArgIndex < static_cast<uint32>(GLLVMClusterSlotModeCount) && (PredictedMask & (1u << ArgIndex)))
			{
				const uint32 Code = Shape.SlotModes[ArgIndex];
				const uint32 TilesBack = Code >> GClusterTilesBackShift;
				if (TilesBack == 0 || TilesBack > Item)
				{
					return ExpandFailure(TEXT("predicted slot address out of range"), Item);
				}

				Local = static_cast<int64>(ItemFirstValue[Item - TilesBack]) + (Code & GClusterMaxPort);
			}
			else
			{
				// Near code, the same ladder the writer walked
				const uint8 Code = *Near++;
				if (Code < GClusterCodePrevSlotEnd)
				{
					if (Code >= PreviousLocals.Num())
					{
						return ExpandFailure(TEXT("previous slot code out of range"), Item);
					}

					Local = PreviousLocals[Code];
				}
				else if (Code < GClusterCodeCacheBase)
				{
					const uint32 TilesBack = Code >> GClusterTilesBackShift;
					if (TilesBack > Item)
					{
						return ExpandFailure(TEXT("tile address out of range"), Item);
					}

					Local = static_cast<int64>(ItemFirstValue[Item - TilesBack]) + (Code & GClusterMaxPort);
				}
				else if (Code < GClusterCodeFarFirst)
				{
					const int32 CacheIndex = Code - GClusterCodeCacheBase;
					if (CacheIndex >= Cache.Num())
					{
						return ExpandFailure(TEXT("cache index out of range"), Item);
					}

					Local = Cache.At(CacheIndex);
				}
				else if (Code == GClusterCodeFarFirst)
				{
					Local = static_cast<int64>(ValuesBefore) - static_cast<int64>(ClusterReadVarUInt(Far));
					FarDictionary.PushFront(Local);
				}
				else if (Code == GClusterCodeFarIndex)
				{
					const uint64 Index = ClusterReadVarUInt(Far);
					const int32 Node = Index < static_cast<uint64>(FarDictionary.Num()) ? FarDictionary.NodeAt(static_cast<int32>(Index)) : INDEX_NONE;
					if (Node == INDEX_NONE)
					{
						return ExpandFailure(TEXT("far recency rank out of range"), Item);
					}

					Local = FarDictionary.Touch(Node);
				}
				else
				{
					Local = DecodeSigned(ClusterReadVarUInt(Far));
					FarDictionary.PushFront(Local);
				}
			}

			// Every argument touches the cache
			Locals[ArgIndex] = Local;
			Cache.Touch(Local);
		}

		// Expand the template into plain records
		const uint32 TileFirstValue = ValuesBefore;
		const uint8* Template = Table.Templates.GetData() + Shape.TemplateOffset;

		for (uint32 InstructionIndex = 0; InstructionIndex < Shape.InstructionCount; InstructionIndex++)
		{
			const uint64 Head = ClusterReadVarUInt(Template);
			const uint32 Flags = static_cast<uint32>(Head & ((1u << GClusterInstructionFlagBits) - 1));
			const uint32 OperandCount = static_cast<uint32>(ClusterReadVarUInt(Template));

			// Head, then the operands
			NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Record, NewRecords.Num()));
			LLVMRecord& Record = NewRecords.AddDefaulted_GetRef();
			Record.id = static_cast<uint32>(Head >> GClusterInstructionFlagBits);
			Record.opCount = OperandCount;
			Record.ops = Operands.Take(FMath::Max<uint32>(1, OperandCount));
			Record.hasValue = (Flags & GClusterInstructionHasValue) != 0;

			const bool bPhi = Record.id == static_cast<uint32>(LLVMFunctionRecord::InstPhi);

			// Operands by kind
			for (uint32 OpIndex = 0; OpIndex < OperandCount; OpIndex++)
			{
				const uint64 Packed = ClusterReadVarUInt(Template);
				const uint64 Value = Packed >> GClusterOperandKindBits;
				const EClusterOperandKind Kind = static_cast<EClusterOperandKind>(Packed & GClusterOperandKindMask);

				// Literal?
				if (Kind == EClusterOperandKind::Literal)
				{
					Record.ops[OpIndex] = Value;
					continue;
				}

				switch (Kind)
				{
					case EClusterOperandKind::RelativeBlock:
					{
						Record.ops[OpIndex] = static_cast<uint64>(static_cast<int64>(CurrentBlock) + DecodeSigned(Value));
						break;
					}
					case EClusterOperandKind::CanonicalType:
					{
						Record.ops[OpIndex] = Value + TypeBias;
						break;
					}
					case EClusterOperandKind::CanonicalValue:
					{
						Record.ops[OpIndex] = bPhi ? ((Value + ValueBias) << 1) : (Value + ValueBias);
						break;
					}
					case EClusterOperandKind::Internal:
					{
						// Relative to the value being defined
						const int64 Relative = static_cast<int64>(ValuesBefore) - static_cast<int64>(TileFirstValue + Value);
						Record.ops[OpIndex] = bPhi ? EncodeSigned(Relative) : static_cast<uint64>(static_cast<uint32>(Relative));
						break;
					}
					case EClusterOperandKind::External:
					{
						if (Value >= static_cast<uint64>(Locals.Num()))
						{
							return ExpandFailure(TEXT("external port beyond the tile arguments"), Item);
						}

						const int64 Relative = static_cast<int64>(ValuesBefore) - Locals[static_cast<int32>(Value)];
						Record.ops[OpIndex] = bPhi ? EncodeSigned(Relative) : static_cast<uint64>(static_cast<uint32>(Relative));
						break;
					}
					default:
					{
						Record.ops[OpIndex] = Value;
						break;
					}
				}
			}

			// Tag it the way the writer of the original would
			AssignAbbreviation(Block, Record, Picks);

			ValuesBefore += (Flags & GClusterInstructionHasValue) != 0;
			CurrentBlock += (Flags & GClusterInstructionTerminator) != 0;
		}

		// Previous slot codes refer to this tile
		PreviousLocals.Reset();
		PreviousLocals.Append(Locals.GetData(), FMath::Min<int32>(Locals.Num(), GClusterCodePrevSlotEnd));
	}

	// Every plain record consumed?
	if (NextUntiled != UntiledRecords.Num())
	{
		return ExpandFailure(TEXT("untiled records left over"), ItemCount);
	}

	// Elements after the blob
	for (int32 ElementIndex = BlobElement + 1; ElementIndex < Block.elements.Num(); ElementIndex++)
	{
		CarryElement(Block, Block.elements[ElementIndex], Blob, NewRecords, NewElements);
	}

	Block.records = MoveTemp(NewRecords);
	Block.elements = MoveTemp(NewElements);

	// The blob abbreviation leaves with the blob, the plain block never had it
	if (bBlobAbbreviationLast)
	{
		Block.abbreviations.Pop(EAllowShrinking::No);
	}

	// Restore the abbreviation id width the blob may have widened
	const uint32 OriginalWidth = static_cast<uint32>((Block.records.Last().ops[1] >> GClusterHeaderWidthShift) & GClusterHeaderWidthMask);
	if (OriginalWidth != 0)
	{
		Block.abbreviationSize = OriginalWidth;
	}

	return true;
}

void FShaderRuntimeClusteringDXIL::RestoreParts(DXBCPhysicalBlockScan& Scan, const FLLVMClusterTable& Table)
{
	if (Table.Parts.IsEmpty())
	{
		return;
	}

	for (uint32 i = 0; i < Scan.GetSectionCount(); i++)
	{
		DXBCPhysicalBlock& Block = Scan.GetPhysicalBlock(i);
		if (Scan.GetSectionType(i) == DXBCPhysicalBlockType::DXIL || Block.length != GClusterPartTokenBytes)
		{
			continue;
		}

		// Token sized parts are looked up, anything else is real
		uint64 Hash;
		FMemory::Memcpy(&Hash, Block.ptr, sizeof(Hash));

		const int32 PartIndex = Table.FindPart(Hash);
		if (PartIndex == INDEX_NONE)
		{
			continue;
		}

		// The bytes come back from the table
		const FLLVMClusterPart& Part = Table.Parts[PartIndex];
		Block.stream.Clear();
		Block.stream.AppendData(Table.PartBytes.GetData() + Part.Offset, Part.Length);
	}
}

FLLVMClusterTable::FLLVMClusterTable() = default;

FLLVMClusterTable::~FLLVMClusterTable() = default;

void FLLVMClusterTable::Reset()
{
	Shapes.Empty();
	Templates.Empty();
	Successors.Empty();
	Parts.Empty();
	PartBytes.Empty();
	FunctionTypeHasValue.Empty();
	RankOfHash.Empty();
	bSelected = false;
	bCommitted = false;
}

int32 FLLVMClusterTable::FindPart(uint64 Hash) const
{
	// Parts are sorted by hash
	int32 Low = 0;
	int32 High = Parts.Num() - 1;

	while (Low <= High)
	{
		const int32 Middle = Low + (High - Low) / 2;
		const uint64 Candidate = Parts[Middle].Hash;

		if (Candidate == Hash)
		{
			return Middle;
		}

		if (Candidate < Hash)
		{
			Low = Middle + 1;
		}
		else
		{
			High = Middle - 1;
		}
	}

	return INDEX_NONE;
}

void FShaderRuntimeMaterializerDXIL::FCanonicalTable::BuildClusterLookups()
{
	// Function types answer whether a call allocates a value
	Cluster->FunctionTypeHasValue.Init(false, CanonicalType.Records.Num());

	TArray<uint64_t, TInlineAllocator<64>> Operands;
	for (int32 CanonicalIndex = 0; CanonicalIndex < CanonicalType.Records.Num(); CanonicalIndex++)
	{
		const LLVMCanonicalizedTypeRecord& Record = CanonicalType.Records[CanonicalIndex];
		if (Record.Id != static_cast<uint32>(LLVMTypeRecord::Function))
		{
			continue;
		}

		// The return type follows the vararg flag
		UnpackOperandRange(Record.BitRange, Operands);
		if (Operands.Num() < 2 || !CanonicalType.Records.IsValidIndex(static_cast<int32>(Operands[1])))
		{
			continue;
		}

		Cluster->FunctionTypeHasValue[CanonicalIndex] = CanonicalType.Records[static_cast<int32>(Operands[1])].Id != static_cast<uint32>(LLVMTypeRecord::Void);
	}

#if WITH_EDITORONLY_DATA
	// Template hash -> rank for the cook side writer
	Cluster->RankOfHash.Empty(Cluster->Shapes.Num());
	if (Cluster->bCommitted)
	{
		for (int32 Rank = 0; Rank < Cluster->Shapes.Num(); Rank++)
		{
			const FLLVMClusterShape& Shape = Cluster->Shapes[Rank];
			if (Shape.TemplateLength == 0)
			{
				continue;
			}

			Cluster->RankOfHash.Add(FXxHash64::HashBuffer(Cluster->Templates.GetData() + Shape.TemplateOffset, Shape.TemplateLength).Hash, static_cast<uint32>(Rank));
		}
	}
#endif
}
