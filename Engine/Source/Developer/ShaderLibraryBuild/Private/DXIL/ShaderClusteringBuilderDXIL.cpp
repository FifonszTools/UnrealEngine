// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderClusteringBuilderDXIL.h"
#include "D3D/Materialization/LLVMClusterAbbreviations.h"
#include "D3D/Materialization/LLVMClusterOperands.h"
#include "D3D/ShaderRuntimeClusteringDXIL.h"
#include "GPUReshape/DXStream.h"
#include "GPUReshape/LLVM/LLVMBitStreamReader.h"
#include "GPUReshape/LLVM/LLVMBitStreamWriter.h"
#include "HAL/IConsoleManager.h"
#include "Hash/xxhash.h"
#include "ShaderClusterTilingDXIL.h"
#include "ShaderRuntimeCommon.h"

static TAutoConsoleVariable<bool> CVarShaderRuntimeClusteringEnabled(
	TEXT("r.ShaderRuntime.Clustering.Enabled"),
	false,
	TEXT("If true, dematerialization clusters function instructions into shape references, this requires Materialization.")
);

bool FShaderClusteringBuilderDXIL::IsEnabled()
{
	return CVarShaderRuntimeClusteringEnabled.GetValueOnAnyThread();
}

uint32 FShaderClusteringBuilderDXIL::EstimateRecordBits(const LLVMBlock& Block, const LLVMRecord& Record)
{
	constexpr uint32 RecordVBRWidth = 6;

	const uint32 AbbreviationWidth = Block.abbreviationSize != ~0u ? Block.abbreviationSize : GClusterDefaultAbbreviationWidth;
	const LLVMAbbreviation* Abbreviation = FindAbbreviation(Block, Record);

	// Unabbreviated, everything is VBR6
	if (!Abbreviation)
	{
		uint32 Bits = AbbreviationWidth + VBRBits(Record.id, RecordVBRWidth) + VBRBits(Record.opCount, RecordVBRWidth);

		for (uint32 i = 0; i < Record.opCount; i++)
		{
			Bits += VBRBits(Record.ops[i], RecordVBRWidth);
		}

		return Bits;
	}

	// Abbreviated, price each parameter
	uint32 Bits = AbbreviationWidth;
	uint32 OperandOffset = 0;

	// First parameter encodes the record id
	for (int32 i = 0; i < Abbreviation->parameters.Num(); i++)
	{
		const LLVMAbbreviationParameter& Parameter = Abbreviation->parameters[i];
		const uint64 Operand = i == 0 ? Record.id : (OperandOffset < Record.opCount ? Record.ops[OperandOffset] : 0);

		switch (Parameter.encoding)
		{
			case LLVMAbbreviationEncoding::Literal:
			{
				break;
			}
			case LLVMAbbreviationEncoding::Fixed:
			{
				Bits += Parameter.value;
				break;
			}
			case LLVMAbbreviationEncoding::VBR:
			{
				Bits += VBRBits(Operand, Parameter.value);
				break;
			}
			case LLVMAbbreviationEncoding::Char6:
			{
				Bits += 6;
				break;
			}
			case LLVMAbbreviationEncoding::Array:
			{
				// The array takes every remaining operand
				const LLVMAbbreviationParameter& Contained = Abbreviation->parameters[++i];
				const uint32 Remaining = Record.opCount - FMath::Min(OperandOffset, Record.opCount);
				Bits += VBRBits(Remaining, RecordVBRWidth);

				for (uint32 j = OperandOffset; j < Record.opCount; j++)
				{
					switch (Contained.encoding)
					{
						case LLVMAbbreviationEncoding::Fixed:
							Bits += Contained.value;
							break;
						case LLVMAbbreviationEncoding::VBR:
							Bits += VBRBits(Record.ops[j], Contained.value);
							break;
						case LLVMAbbreviationEncoding::Char6:
							Bits += 6;
							break;
						default:
							break;
					}
				}

				OperandOffset = Record.opCount;
				continue;
			}
			default:
			{
				// Blob, a length and the bytes
				Bits += VBRBits(Record.blobSize, RecordVBRWidth) + Record.blobSize * 8;
				OperandOffset = Record.opCount;
				continue;
			}
		}

		// The id parameter consumes no operand
		if (i > 0)
		{
			OperandOffset++;
		}
	}

	return Bits;
}

bool FClusterFunction::Collect(const LLVMBlock& Block, const FClusterNumbering& Numbering, bool bByteAlignedRecords)
{
	Instructions.Reset();
	Operands.Reset();
	RuntimeLocals.Reset();
	LocalValues = 0;

	// Header record carries the canonical bias
	if (Block.records.IsEmpty() || Block.records.Last().id != CanonicalGenericHeaderRecordId)
	{
		return false;
	}

	// Everything is appended in block order
	Instructions.Reserve(Block.records.Num());
	Operands.Reserve(Block.records.Num() * 4);

	TArray<EClusterOperandClass, TInlineAllocator<24>> Classes;

	uint32 ValuesBefore = 0;
	uint32 CurrentBlock = 0;

	// Walk every record but the header
	for (int32 i = 0; i < Block.records.Num() - 1; i++)
	{
		const LLVMRecord& Record = Block.records[i];

		// The block count has nothing to model
		if (Record.id == static_cast<uint32>(LLVMFunctionRecord::DeclareBlocks))
		{
			continue;
		}

		// Anything not modelled makes the block unclusterable
		if (!FShaderRuntimeClusteringDXIL::IsInstructionRecord(Record.id))
		{
			return false;
		}

		// Value and terminator flags up front
		const LLVMFunctionRecord Kind = static_cast<LLVMFunctionRecord>(Record.id);
		const bool bPhi = Kind == LLVMFunctionRecord::InstPhi;
		const bool bHasValue = Record.hasValue || HasValueAllocation(Kind, Record.opCount);

		FClusterInstruction& Instruction = Instructions.AddDefaulted_GetRef();
		Instruction.RecordIndex = i;
		Instruction.Id = Record.id;
		Instruction.ValuesBefore = ValuesBefore;
		Instruction.OperandOffset = Operands.Num();
		Instruction.RuntimeOffset = RuntimeLocals.Num();
		Instruction.bPhi = bPhi;
		Instruction.Flags = (bHasValue ? GClusterInstructionHasValue : 0) | (IsTerminatorRecord(Record.id) ? GClusterInstructionTerminator : 0);

		// Pack every operand by its kind
		ClassifyOperands(Record, Classes);

		for (uint32 OpIndex = 0; OpIndex < Record.opCount; OpIndex++)
		{
			const uint64 Op = Record.ops[OpIndex];

			switch (Classes[OpIndex])
			{
				case EClusterOperandClass::Type:
				{
					// Canonical types sit above the bias, the rest is a literal
					if (Op >= Numbering.TypeBias && Op < GClusterForwardReferenceThreshold)
					{
						Operands.Add(ClusterPackOperand(EClusterOperandKind::CanonicalType, Op - Numbering.TypeBias));
					}
					else
					{
						if (!FitsOperand(Op))
						{
							return false;
						}

						Operands.Add(ClusterPackOperand(EClusterOperandKind::Literal, Op));
					}
					break;
				}
				case EClusterOperandClass::RelativeValue:
				{
					// Phi operands are signed, anything at or above the bias is canonical
					int64 Local;
					if (bPhi)
					{
						const int64 Signed = DecodeSigned(Op);
						if (Signed >= 0 && static_cast<uint64>(Signed) >= Numbering.ValueBias)
						{
							Operands.Add(ClusterPackOperand(EClusterOperandKind::CanonicalValue, static_cast<uint64>(Signed) - Numbering.ValueBias));
							break;
						}

						Local = static_cast<int64>(ValuesBefore) - Signed;
					}
					else
					{
						const uint32 Ref = static_cast<uint32>(Op);
						if (Ref >= Numbering.ValueBias && Ref < GClusterForwardReferenceThreshold)
						{
							Operands.Add(ClusterPackOperand(EClusterOperandKind::CanonicalValue, Ref - Numbering.ValueBias));
							break;
						}

						Local = static_cast<int64>(ValuesBefore) - static_cast<int64>(static_cast<int32>(Ref));
					}

					// Local values resolve at tiling time by their absolute index
					Operands.Add(ClusterPackOperand(EClusterOperandKind::Runtime, RuntimeLocals.Num() - Instruction.RuntimeOffset));
					RuntimeLocals.Add(Local);
					break;
				}
				case EClusterOperandClass::AbsoluteValue:
				{
					// Canonical constants above the bias, otherwise a literal
					if (Op >= Numbering.ValueBias && Op < GClusterForwardReferenceThreshold)
					{
						Operands.Add(ClusterPackOperand(EClusterOperandKind::CanonicalValue, Op - Numbering.ValueBias));
					}
					else
					{
						if (!FitsOperand(Op))
						{
							return false;
						}

						Operands.Add(ClusterPackOperand(EClusterOperandKind::Literal, Op));
					}
					break;
				}
				default:
				{
					// Branch targets are relative to the current block
					if (IsBlockIdOperand(Kind, OpIndex))
					{
						Operands.Add(ClusterPackOperand(EClusterOperandKind::RelativeBlock, EncodeSigned(static_cast<int64>(Op) - static_cast<int64>(CurrentBlock))));
					}
					else
					{
						if (!FitsOperand(Op))
						{
							return false;
						}

						Operands.Add(ClusterPackOperand(EClusterOperandKind::Literal, Op));
					}
					break;
				}
			}
		}

		// Price the record as it stands in the block
		Instruction.OperandCount = Operands.Num() - Instruction.OperandOffset;
		Instruction.RuntimeCount = RuntimeLocals.Num() - Instruction.RuntimeOffset;

		uint32 Bits = FShaderClusteringBuilderDXIL::EstimateRecordBits(Block, Record);
		if (bByteAlignedRecords)
		{
			Bits = Align(Bits, 8);
		}
		Instruction.Bits = Bits;

		// Advance the value and block numbering
		ValuesBefore += bHasValue;
		CurrentBlock += Instruction.IsTerminator();
	}

	LocalValues = ValuesBefore;

	return !Instructions.IsEmpty();
}

void FClusterWindow::Reset(const FClusterFunction& InFunction, int32 InStart)
{
	Function = &InFunction;
	Start = InStart;
	Length = 0;
	Bits = 0;
	Produced = 0;
	Key.Reset();
	ExternalLocals.Reset();
}

bool FClusterWindow::Extend()
{
	const int32 Index = Start + Length;
	if (Index >= Function->Instructions.Num())
	{
		return false;
	}

	// Instruction head, then the operands
	const FClusterInstruction& Instruction = Function->Instructions[Index];
	const int64 TileValuesBefore = Function->Instructions[Start].ValuesBefore;

	ClusterWriteVarUInt(Key, (static_cast<uint64>(Instruction.Id) << GClusterInstructionFlagBits) | Instruction.Flags);
	ClusterWriteVarUInt(Key, Instruction.OperandCount);

	// Operands other than runtime values go in as packed
	for (int32 i = 0; i < Instruction.OperandCount; i++)
	{
		const uint64 Packed = Function->Operands[Instruction.OperandOffset + i];
		if (static_cast<EClusterOperandKind>(Packed & GClusterOperandKindMask) != EClusterOperandKind::Runtime)
		{
			ClusterWriteVarUInt(Key, Packed);
			continue;
		}

		// Produced inside the window so far, or an external port keyed by value identity
		const int64 Local = Function->RuntimeLocals[Instruction.RuntimeOffset + static_cast<int32>(Packed >> GClusterOperandKindBits)];
		if (Local >= TileValuesBefore && Local < TileValuesBefore + static_cast<int64>(Produced))
		{
			ClusterWriteVarUInt(Key, ClusterPackOperand(EClusterOperandKind::Internal, static_cast<uint64>(Local - TileValuesBefore)));
			continue;
		}

		// External, one port per distinct value
		int32 Slot = ExternalLocals.IndexOfByKey(Local);
		if (Slot == INDEX_NONE)
		{
			Slot = ExternalLocals.Add(Local);
		}

		ClusterWriteVarUInt(Key, ClusterPackOperand(EClusterOperandKind::External, static_cast<uint64>(Slot)));
	}

	// Account for the instruction
	Produced += Instruction.HasValue();
	Bits += Instruction.Bits;
	Length++;

	return true;
}

uint64 FClusterWindow::Hash() const
{
	return FXxHash64::HashBuffer(Key.GetData(), Key.Num()).Hash;
}

int64 FClusterWindow::SavedBytes() const
{
	// Inline cost against the reference and its external ports
	return static_cast<int64>(Bits / 8) - static_cast<int64>(GClusterReferenceBytes + GClusterExternalRefBytes * ExternalLocals.Num());
}

bool FShaderClusteringBuilderDXIL::ClusterFunctionBlock(LLVMBlock& Block, const FLLVMClusterTable& Table, const FClusterNumbering& Numbering, bool bByteAlignedRecords)
{
	constexpr uint32 CodeEscape = 0xFF;
	constexpr uint32 ByteMask = 0xFF;

	// Nothing to cluster against?
	if (!Table.bCommitted || Table.RankOfHash.IsEmpty())
	{
		return false;
	}

	// Collect and tile
	FClusterFunction Function;
	if (!Function.Collect(Block, Numbering, bByteAlignedRecords))
	{
		return false;
	}

	TArray<FClusterTile> Tiles;
	ClusterTileFunction(Function, Table, Tiles, FClusterIgnoreTemplate());
	if (Tiles.IsEmpty())
	{
		return false;
	}

	const int32 InstructionCount = Function.Instructions.Num();

	// Tile starts by instruction
	TArray<int32> TileAtStart;
	TileAtStart.Init(INDEX_NONE, InstructionCount);
	for (int32 TileIndex = 0; TileIndex < Tiles.Num(); TileIndex++)
	{
		TileAtStart[Tiles[TileIndex].Start] = TileIndex;
	}

	// Items are tiles and untiled instructions in order, each producing zero or more values
	TArray<FClusterValueHome> Homes;
	Homes.SetNum(Function.LocalValues);

	TBitArray<> IsUntiledRecord(false, Block.records.Num());
	int32 ItemCount = 0;

	for (int32 i = 0; i < InstructionCount;)
	{
		const int32 TileIndex = TileAtStart[i];
		const int32 Length = TileIndex != INDEX_NONE ? Tiles[TileIndex].Length : 1;

		// Values produced by the item take its ports in order
		uint32 Port = 0;
		for (int32 j = i; j < i + Length; j++)
		{
			if (Function.Instructions[j].HasValue())
			{
				Homes[Function.Instructions[j].ValuesBefore] = FClusterValueHome{ ItemCount, Port++ };
			}
		}

		// Untiled instructions keep their record
		if (TileIndex == INDEX_NONE)
		{
			IsUntiledRecord[Function.Instructions[i].RecordIndex] = true;
		}

		ItemCount++;
		i += Length;
	}

	// One tag bit per item, a second for predicted slot masks
	TArray<uint8> Tags;
	Tags.SetNumZeroed((ItemCount + 8 - 1) / 8);

	TArray<uint8> Tags2;
	Tags2.SetNumZeroed(Tags.Num());

	// Three streams, ranks, near codes and far values
	TArray<uint8> RankStream;
	TArray<uint8> NearStream;
	TArray<uint8> FarStream;
	RankStream.Reserve(Tiles.Num() * 2);
	NearStream.Reserve(Tiles.Num() * 6);
	FarStream.Reserve(Tiles.Num());

	// Writer side state the reader mirrors
	FClusterValueCache Cache;
	Cache.Reserve(Function.LocalValues);

	TMap<int64, uint32> FarDictionary;
	TArray<int64> FarRecency;

	const FClusterTile* PreviousTile = nullptr;
	uint32 PreviousShape = ~0u;

	// Encode every tile
	int32 Item = 0;
	for (int32 i = 0; i < InstructionCount;)
	{
		const int32 TileIndex = TileAtStart[i];
		if (TileIndex == INDEX_NONE)
		{
			i++;
			Item++;
			continue;
		}

		// Tagged as a tile
		const FClusterTile& Tile = Tiles[TileIndex];
		const FLLVMClusterShape& Shape = Table.Shapes[Tile.Rank];
		const int64 TileValuesBefore = Function.Instructions[Tile.Start].ValuesBefore;

		Tags[Item / 8] |= 1u << (Item % 8);

		// Rank as a successor of the previous shape, or by class
		int32 Successor = INDEX_NONE;
		if (PreviousShape != ~0u)
		{
			const FLLVMClusterShape& Previous = Table.Shapes[PreviousShape];
			for (uint32 k = 0; k < Previous.SuccessorCount; k++)
			{
				if (Table.Successors[Previous.SuccessorOffset + k] == Tile.Rank)
				{
					Successor = static_cast<int32>(k);
					break;
				}
			}
		}

		// One byte for successors and small ranks, two or three otherwise
		if (Successor != INDEX_NONE)
		{
			RankStream.Add(static_cast<uint8>(Successor));
		}
		else if (Tile.Rank < GClusterRankDirectRange)
		{
			RankStream.Add(static_cast<uint8>(GClusterRankDirectBase + Tile.Rank));
		}
		else if (Tile.Rank < GClusterRankDirectRange + GClusterRankTwoByteRange)
		{
			const uint32 Rest = Tile.Rank - GClusterRankDirectRange;
			RankStream.Add(static_cast<uint8>(GClusterRankTwoByteBase | (Rest >> 8)));
			RankStream.Add(static_cast<uint8>(Rest & ByteMask));
		}
		else
		{
			const uint32 Rest = Tile.Rank - GClusterRankDirectRange - GClusterRankTwoByteRange;
			RankStream.Add(static_cast<uint8>(GClusterRankThreeByteBase | ((Rest >> (2 * 8)) & GClusterRankThreeByteMask)));
			RankStream.Add(static_cast<uint8>((Rest >> 8) & ByteMask));
			RankStream.Add(static_cast<uint8>(Rest & ByteMask));
		}

		PreviousShape = Tile.Rank;

		// Predicted slots, a mask byte when at least two arguments match their slot mode
		uint8 PredictedMask = 0;
		for (int32 ArgIndex = 0; ArgIndex < Tile.Locals.Num() && ArgIndex < GLLVMClusterSlotModeCount; ArgIndex++)
		{
			const int64 Local = Tile.Locals[ArgIndex];
			if (Local < 0 || Local >= TileValuesBefore || Shape.SlotModes[ArgIndex] == 0)
			{
				continue;
			}

			const FClusterValueHome& Home = Homes[static_cast<int32>(Local)];
			if (ClusterTileAddressCode(Item, Home.Item, Home.Port) == Shape.SlotModes[ArgIndex])
			{
				PredictedMask |= 1u << ArgIndex;
			}
		}

		if (FMath::CountBits(PredictedMask) < 2)
		{
			PredictedMask = 0;
		}

		if (PredictedMask)
		{
			Tags2[Item / 8] |= 1u << (Item % 8);
			NearStream.Add(PredictedMask);
		}

		// The arguments, cheapest code first
		for (int32 ArgIndex = 0; ArgIndex < Tile.Locals.Num(); ArgIndex++)
		{
			const int64 Local = Tile.Locals[ArgIndex];
			const bool bDefined = Local >= 0 && Local < TileValuesBefore;

			// Predicted, nothing to write
			if (ArgIndex < GLLVMClusterSlotModeCount && (PredictedMask & (1u << ArgIndex)))
			{
				Cache.Touch(Local);
				continue;
			}

			// Same value as the previous tile's argument k
			const int32 PreviousSlot = PreviousTile ? PreviousTile->Locals.IndexOfByKey(Local) : INDEX_NONE;
			if (PreviousSlot != INDEX_NONE && PreviousSlot < static_cast<int32>(GClusterCodePrevSlotEnd))
			{
				NearStream.Add(static_cast<uint8>(PreviousSlot));
				Cache.Touch(Local);
				continue;
			}

			// Tile address
			if (bDefined)
			{
				const FClusterValueHome& Home = Homes[static_cast<int32>(Local)];
				const uint32 Code = ClusterTileAddressCode(Item, Home.Item, Home.Port);
				if (Code != GClusterInvalidAddressCode)
				{
					NearStream.Add(static_cast<uint8>(Code));
					Cache.Touch(Local);
					continue;
				}
			}

			// Cache
			const int32 CacheIndex = Cache.Find(Local);
			if (CacheIndex != INDEX_NONE)
			{
				NearStream.Add(static_cast<uint8>(GClusterCodeCacheBase + CacheIndex));
				Cache.Touch(Local);
				continue;
			}

			// Far dictionary
			if (FarDictionary.Contains(Local))
			{
				const int32 Rank = FarRecency.IndexOfByKey(Local);
				FarRecency.RemoveAt(Rank);
				FarRecency.Insert(Local, 0);
				NearStream.Add(static_cast<uint8>(GClusterCodeFarIndex));
				ClusterWriteVarUInt(FarStream, static_cast<uint64>(Rank));
				Cache.Touch(Local);
				continue;
			}

			// First far use as the distance back in values, undefined values by their signed key
			FarDictionary.Add(Local, FarDictionary.Num());
			FarRecency.Insert(Local, 0);
			if (bDefined)
			{
				NearStream.Add(static_cast<uint8>(GClusterCodeFarFirst));
				ClusterWriteVarUInt(FarStream, static_cast<uint64>(TileValuesBefore - Local));
			}
			else
			{
				NearStream.Add(static_cast<uint8>(CodeEscape));
				ClusterWriteVarUInt(FarStream, EncodeSigned(Local));
			}

			Cache.Touch(Local);
		}

		// Next item
		PreviousTile = &Tile;
		i += Tile.Length;
		Item++;
	}

	// Blob: item count, stream lengths, tags, ranks, near, far, dword aligned throughout
	DXStream HeaderStream;
	LLVMBitStreamWriter Header(HeaderStream);
	Header.VBR<uint32>(ItemCount, GClusterHeaderVBRWidth);
	Header.AlignDWord();
	Header.VBR<uint32>(RankStream.Num(), GClusterHeaderVBRWidth);
	Header.VBR<uint32>(NearStream.Num(), GClusterHeaderVBRWidth);
	Header.VBR<uint32>(FarStream.Num(), GClusterHeaderVBRWidth);
	Header.AlignDWord();
	Header.Close();

	// Whole qwords, the reader walks the blob a qword at a time
	constexpr int32 BlobAlignment = 8;
	const int32 HeaderBytes = static_cast<int32>(HeaderStream.GetByteSize());
	const int32 BlobBytes = Align(HeaderBytes + Tags.Num() + Tags2.Num() + RankStream.Num() + FarStream.Num() + NearStream.Num(), BlobAlignment);

	// Lay the streams out back to back
	FBitcodeArena& Arena = FBitcodeArena::Get();
	uint8* BlobData = Arena.Allocate(FMath::Max<int32>(BlobAlignment, BlobBytes), BlobAlignment);
	FMemory::Memzero(BlobData, BlobBytes);

	uint8* Cursor = BlobData;
	FMemory::Memcpy(Cursor, HeaderStream.GetData<uint8>(), HeaderBytes);
	Cursor += HeaderBytes;
	FMemory::Memcpy(Cursor, Tags.GetData(), Tags.Num());
	Cursor += Tags.Num();
	FMemory::Memcpy(Cursor, Tags2.GetData(), Tags2.Num());
	Cursor += Tags2.Num();
	FMemory::Memcpy(Cursor, RankStream.GetData(), RankStream.Num());
	Cursor += RankStream.Num();
	FMemory::Memcpy(Cursor, NearStream.GetData(), NearStream.Num());
	Cursor += NearStream.Num();
	FMemory::Memcpy(Cursor, FarStream.GetData(), FarStream.Num());

	// Blob record behind a block local abbreviation defined after every existing one
	LLVMAbbreviation& Abbreviation = Block.abbreviations.AddDefaulted_GetRef();
	Abbreviation.parameters.Add(LLVMAbbreviationParameter{ LLVMAbbreviationEncoding::Literal, GClusterBlobRecordId });
	Abbreviation.parameters.Add(LLVMAbbreviationParameter{ LLVMAbbreviationEncoding::Blob, 0 });
	const int32 AbbreviationIndex = Block.abbreviations.Num() - 1;
	const uint32 OriginalWidth = Block.abbreviationSize;
	Block.abbreviationSize = GrowAbbreviationWidth(Block);

	// The record itself
	LLVMRecord BlobRecord;
	BlobRecord.id = GClusterBlobRecordId;
	BlobRecord.opCount = 0;
	BlobRecord.blob = BlobData;
	BlobRecord.blobSize = BlobBytes;
	BlobRecord.abbreviation.type = LLVMRecordAbbreviationType::BlockLocal;
	BlobRecord.abbreviation.abbreviationId = AbbreviationIndex;

	// Instructions by record index
	TBitArray<> IsInstruction(false, Block.records.Num());
	for (const FClusterInstruction& Instruction : Function.Instructions)
	{
		IsInstruction[Instruction.RecordIndex] = true;
	}

	// The blob goes after the last abbreviation definition and no earlier than the first instruction
	int32 AfterAbbreviations = 0;
	int32 FirstInstruction = INDEX_NONE;
	for (int32 ElementIndex = 0; ElementIndex < Block.elements.Num(); ElementIndex++)
	{
		const LLVMBlockElement& Element = Block.elements[ElementIndex];
		if (Element.Is(LLVMBlockElementType::Abbreviation))
		{
			AfterAbbreviations = ElementIndex + 1;
		}
		else if (FirstInstruction == INDEX_NONE && Element.Is(LLVMBlockElementType::Record) && IsInstruction[Element.id])
		{
			FirstInstruction = ElementIndex;
		}
	}

	const int32 InsertAt = FMath::Max(AfterAbbreviations, FirstInstruction);

	TArray<LLVMRecord, TArenaAllocator<>> NewRecords;
	TArray<LLVMBlockElement, TArenaAllocator<>> NewElements;

	// Rebuild the element list around the blob
	NewRecords.Reserve(Block.records.Num() + 1);
	NewElements.Reserve(Block.elements.Num() + 2);

	for (int32 ElementIndex = 0; ElementIndex <= Block.elements.Num(); ElementIndex++)
	{
		// Abbreviation definition first, then the blob
		if (ElementIndex == InsertAt)
		{
			NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Abbreviation, AbbreviationIndex));
			NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Record, NewRecords.Num()));
			NewRecords.Add(BlobRecord);
		}

		if (ElementIndex == Block.elements.Num())
		{
			break;
		}

		const LLVMBlockElement& Element = Block.elements[ElementIndex];
		if (!Element.Is(LLVMBlockElementType::Record))
		{
			NewElements.Add(Element);
			continue;
		}

		// Tiled instructions leave, everything else keeps its place
		if (IsInstruction[Element.id] && !IsUntiledRecord[Element.id])
		{
			continue;
		}

		NewElements.Add(LLVMBlockElement(LLVMBlockElementType::Record, NewRecords.Num()));
		NewRecords.Add(Block.records[Element.id]);
	}

	Block.records = MoveTemp(NewRecords);
	Block.elements = MoveTemp(NewElements);

	// Flag the header record, still last
	LLVMRecord& HeaderRecord = Block.records.Last();

	// Widen the header to carry the flags
	if (HeaderRecord.opCount < 2)
	{
		uint64_t* Ops = reinterpret_cast<uint64_t*>(Arena.Allocate(2 * sizeof(uint64_t), static_cast<uint32>(alignof(uint64_t))));
		Ops[0] = HeaderRecord.ops[0];
		Ops[1] = 0;
		HeaderRecord.ops = Ops;
		HeaderRecord.opCount = 2;
	}
	HeaderRecord.ops[1] |= GClusterHeaderFlagClustered;
	HeaderRecord.abbreviation = LLVMRecordAbbreviation();

	// A widened abbreviation id field is undone on expansion
	if (Block.abbreviationSize != OriginalWidth && OriginalWidth != ~0u)
	{
		HeaderRecord.ops[1] |= static_cast<uint64>(OriginalWidth & GClusterHeaderWidthMask) << GClusterHeaderWidthShift;
	}

	return true;
}

static void CollectInstructionRecords(const TArray<LLVMRecord, TArenaAllocator<>>& Records, const TArray<LLVMBlockElement, TArenaAllocator<>>& Elements, TArray<const LLVMRecord*, TArenaAllocator<>>& Out)
{
	for (const LLVMBlockElement& Element : Elements)
	{
		if (Element.Is(LLVMBlockElementType::Record) && FShaderRuntimeClusteringDXIL::IsInstructionRecord(Records[Element.id].id))
		{
			Out.Add(&Records[Element.id]);
		}
	}
}

bool FShaderClusteringBuilderDXIL::VerifyFunctionBlock(const TArray<LLVMRecord, TArenaAllocator<>>& OriginalRecords, const TArray<LLVMBlockElement, TArenaAllocator<>>& OriginalElements, const LLVMBlock& Clustered, const FLLVMClusterTable& Table, uint32 TypeBias)
{
	// Expand a copy so the clustered block stays as written
	LLVMBlock Copy;
	Copy.id = Clustered.id;
	Copy.uid = Clustered.uid;
	Copy.abbreviationSize = Clustered.abbreviationSize;
	Copy.metadata = Clustered.metadata;
	Copy.records = Clustered.records;
	Copy.elements = Clustered.elements;
	Copy.abbreviations = Clustered.abbreviations;

	const FClusterExpandContext Expand{ TypeBias, nullptr };
	if (!FShaderRuntimeClusteringDXIL::ExpandFunctionBlock(Copy, Table, Expand))
	{
		UE_LOGF(LogShaderRuntime, Error, "Cluster verify: expansion rejected the block just written");
		return false;
	}

	// Instruction for instruction
	TArray<const LLVMRecord*, TArenaAllocator<>> Original;
	TArray<const LLVMRecord*, TArenaAllocator<>> Expanded;
	CollectInstructionRecords(OriginalRecords, OriginalElements, Original);
	CollectInstructionRecords(Copy.records, Copy.elements, Expanded);

	if (Original.Num() != Expanded.Num())
	{
		UE_LOGF(LogShaderRuntime, Error, "Cluster verify: %d instructions expanded, %d expected", Expanded.Num(), Original.Num());
		return false;
	}

	// Id, operand count, abbreviation, then the operands
	for (int32 i = 0; i < Original.Num(); i++)
	{
		const LLVMRecord& A = *Original[i];
		const LLVMRecord& B = *Expanded[i];

		if (A.id != B.id || A.opCount != B.opCount)
		{
			UE_LOGF(LogShaderRuntime, Error, "Cluster verify: instruction %d is record %u with %u operands, expected record %u with %u operands", i, B.id, B.opCount, A.id, A.opCount);
			return false;
		}

		if (A.abbreviation.type != B.abbreviation.type || (A.abbreviation.type != LLVMRecordAbbreviationType::None && A.abbreviation.abbreviationId != B.abbreviation.abbreviationId))
		{
			UE_LOGF(LogShaderRuntime, Error, "Cluster verify: instruction %d (record %u) has abbreviation %u/%u, expected %u/%u", i, A.id, static_cast<uint32>(B.abbreviation.type), B.abbreviation.abbreviationId, static_cast<uint32>(A.abbreviation.type), A.abbreviation.abbreviationId);
			return false;
		}

		for (uint32 OpIndex = 0; OpIndex < A.opCount; OpIndex++)
		{
			if (A.ops[OpIndex] != B.ops[OpIndex])
			{
				UE_LOGF(LogShaderRuntime, Error, "Cluster verify: instruction %d (record %u) operand %u is %llu, expected %llu", i, A.id, OpIndex, B.ops[OpIndex], A.ops[OpIndex]);
				return false;
			}
		}
	}

	return true;
}

uint64 FShaderClusteringBuilderDXIL::HashPart(const DXBCPhysicalBlock& Block)
{
	return FXxHash64::HashBuffer(Block.ptr, Block.length).Hash;
}

void FShaderClusteringBuilderDXIL::DedupeParts(DXBCPhysicalBlockScan& Scan, const FLLVMClusterTable& Table)
{
	if (Table.Parts.IsEmpty())
	{
		return;
	}

	for (uint32 i = 0; i < Scan.GetSectionCount(); i++)
	{
		DXBCPhysicalBlock& Block = Scan.GetPhysicalBlock(i);
		if (Scan.GetSectionType(i) == DXBCPhysicalBlockType::DXIL || Block.length < GClusterMinPartBytes)
		{
			continue;
		}

		// Known part of the same length?
		const uint64 Hash = HashPart(Block);
		const int32 PartIndex = Table.FindPart(Hash);
		if (PartIndex == INDEX_NONE || Table.Parts[PartIndex].Length != Block.length)
		{
			continue;
		}

		// The token replaces the bytes
		Block.stream.Clear();
		Block.stream.Append(Hash);
	}
}

