// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GPU Reshape and the D3D runtime headers are only on the include path for Desktop platforms
#if WITH_SHADER_RUNTIME_D3D

#include "CoreMinimal.h"
#include "Algo/StableSort.h"
#include "LLVMClusterCommon.h"
#include "GPUReshape/LLVM/LLVMBlock.h"
#include "GPUReshape/LLVM/LLVMBlockMetadata.h"
#include "GPUReshape/LLVM/LLVMAbbreviation.h"
#include "GPUReshape/LLVM/LLVMRecord.h"

inline constexpr uint32 GClusterLoadOperands = 4;
inline constexpr uint32 GClusterBinOpOperands = 3;
inline constexpr uint32 GClusterBinOpFlagsOperands = 4;
inline constexpr uint32 GClusterCastOperands = 3;
inline constexpr uint32 GClusterRetValueOperands = 1;

inline uint32 VBRBits(uint64 Value, uint32 Width)
{
	// One continuation bit per chunk
	const uint32 PayloadBits = Width - 1;
	const uint32 SignificantBits = Value ? 64 - FMath::CountLeadingZeros64(Value) : 1;

	return Width * FMath::DivideAndRoundUp(SignificantBits, PayloadBits);
}

inline const LLVMAbbreviation* FindAbbreviation(const LLVMBlock& Block, const LLVMRecord& Record)
{
	switch (Record.abbreviation.type)
	{
		case LLVMRecordAbbreviationType::BlockMetadata:
			return Block.metadata ? &Block.metadata->abbreviations[Record.abbreviation.abbreviationId] : nullptr;
		case LLVMRecordAbbreviationType::BlockLocal:
			return &Block.abbreviations[Record.abbreviation.abbreviationId];
		default:
			return nullptr;
	}
}

inline uint32 GrowAbbreviationWidth(const LLVMBlock& Block)
{
	constexpr uint32 ReservedAbbreviationIds = 4;

	// Reserved ids, then BLOCKINFO, then the local definitions
	const uint32 BlockInfoAbbreviations = Block.metadata ? Block.metadata->abbreviations.Num() : 0;
	const uint32 HighestId = ReservedAbbreviationIds + BlockInfoAbbreviations + static_cast<uint32>(Block.abbreviations.Num()) - 1;

	// Widen until the highest id fits
	uint32 Width = Block.abbreviationSize != ~0u ? Block.abbreviationSize : GClusterDefaultAbbreviationWidth;
	while ((1u << Width) <= HighestId)
	{
		Width++;
	}

	return Width;
}

struct FClusterGroupAbbreviation
{
	/** Record id the abbreviation is defined for */
	uint32 RecordId = 0;

	/** Block metadata abbreviation index */
	int32 Index = INDEX_NONE;

	/** Scalar operands before any array */
	int32 Scalars = 0;

	/** Whether an array takes the operand tail */
	bool bArray = false;
};

inline constexpr int32 GClusterPickRecordIds = 64;

struct FClusterAbbreviationPicks
{
	/** Group compression abbreviations by record id, definition order within an id */
	TArray<FClusterGroupAbbreviation, TInlineAllocator<16>> Group;

	/** First candidate of each record id */
	uint8 GroupStart[GClusterPickRecordIds] = {};

	/** Candidates of each record id */
	uint8 GroupCount[GClusterPickRecordIds] = {};

	/** Block metadata abbreviation of a load without a forward reference */
	int32 Load = INDEX_NONE;

	/** Block metadata abbreviation of a binary operation without flags */
	int32 BinOp = INDEX_NONE;

	/** Block metadata abbreviation of a binary operation with flags */
	int32 BinOpFlags = INDEX_NONE;

	/** Block metadata abbreviation of a cast without a forward reference */
	int32 Cast = INDEX_NONE;

	/** Block metadata abbreviation of a void return */
	int32 RetVoid = INDEX_NONE;

	/** Block metadata abbreviation of a value return without a forward reference */
	int32 RetValue = INDEX_NONE;

	/** Block metadata abbreviation of unreachable */
	int32 Unreachable = INDEX_NONE;

	/** Block metadata abbreviation of a get element pointer */
	int32 GetElementPtr = INDEX_NONE;
};

inline bool HasOperandLiteral(const LLVMAbbreviation& Abbreviation)
{
	for (int32 i = 1; i < Abbreviation.parameters.Num(); i++)
	{
		if (Abbreviation.parameters[i].encoding == LLVMAbbreviationEncoding::Literal)
		{
			return true;
		}
	}

	return false;
}

inline bool HasArrayParameter(const LLVMAbbreviation& Abbreviation)
{
	for (const LLVMAbbreviationParameter& Parameter : Abbreviation.parameters)
	{
		if (Parameter.encoding == LLVMAbbreviationEncoding::Array)
		{
			return true;
		}
	}

	return false;
}

inline int32 GroupAbbreviationScalars(const LLVMAbbreviation& Abbreviation, bool bArray)
{
	constexpr int32 ArrayParameters = 3;

	return FMath::Max(0, Abbreviation.parameters.Num() - (bArray ? ArrayParameters : 1));
}

inline bool MatchesGroupAbbreviation(const LLVMRecord& Record, const LLVMAbbreviation& Abbreviation, const FClusterGroupAbbreviation& Candidate)
{
	// Group compression accepts a record when its literals hold and its fixed operands fit, an array takes any tail
	const int32 Scalars = Candidate.Scalars;
	if (Candidate.bArray ? Record.opCount < static_cast<uint32>(Scalars) : Record.opCount != static_cast<uint32>(Scalars))
	{
		return false;
	}

	// Literals must hold, fixed operands must fit
	for (int32 i = 0; i < Scalars; i++)
	{
		const LLVMAbbreviationParameter& Parameter = Abbreviation.parameters[i + 1];
		switch (Parameter.encoding)
		{
			case LLVMAbbreviationEncoding::Literal:
				if (Parameter.value != Record.ops[i])
				{
					return false;
				}
				break;
			case LLVMAbbreviationEncoding::Fixed:
				if (Record.ops[i] > ((1ull << Parameter.value) - 1))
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

inline bool PickRecordIdLess(const FClusterGroupAbbreviation& A, const FClusterGroupAbbreviation& B)
{
	return A.RecordId < B.RecordId;
}

inline void PickAbbreviations(const LLVMBlock& Block, FClusterAbbreviationPicks& Picks)
{
	if (!Block.metadata)
	{
		return;
	}

	// The LLVM defaults lead the list and only spell out the record id, the first operand literal starts the group compression set
	int32 FirstGroup = Block.metadata->abbreviations.Num();
	for (int32 i = 0; i < Block.metadata->abbreviations.Num(); i++)
	{
		const LLVMAbbreviation& Abbreviation = Block.metadata->abbreviations[i];
		if (Abbreviation.parameters.IsEmpty() || Abbreviation.parameters[0].encoding != LLVMAbbreviationEncoding::Literal)
		{
			continue;
		}

		if (HasOperandLiteral(Abbreviation))
		{
			FirstGroup = i;
			break;
		}

		// Recognize the default by record kind and operand count
		const bool bArray = HasArrayParameter(Abbreviation);
		const uint32 Scalars = static_cast<uint32>(Abbreviation.parameters.Num() - 1);

		switch (static_cast<LLVMFunctionRecord>(Abbreviation.parameters[0].value))
		{
			case LLVMFunctionRecord::InstLoad:
				if (!bArray && Scalars == GClusterLoadOperands)
				{
					Picks.Load = i;
				}
				break;
			case LLVMFunctionRecord::InstBinOp:
				if (!bArray && Scalars == GClusterBinOpOperands)
				{
					Picks.BinOp = i;
				}
				else if (!bArray && Scalars == GClusterBinOpFlagsOperands)
				{
					Picks.BinOpFlags = i;
				}
				break;
			case LLVMFunctionRecord::InstCast:
				if (!bArray && Scalars == GClusterCastOperands)
				{
					Picks.Cast = i;
				}
				break;
			case LLVMFunctionRecord::InstRet:
				if (!bArray && Scalars == 0)
				{
					Picks.RetVoid = i;
				}
				else if (!bArray && Scalars == GClusterRetValueOperands)
				{
					Picks.RetValue = i;
				}
				break;
			case LLVMFunctionRecord::InstUnreachable:
				if (!bArray && Scalars == 0)
				{
					Picks.Unreachable = i;
				}
				break;
			case LLVMFunctionRecord::InstGEP:
				if (bArray)
				{
					Picks.GetElementPtr = i;
				}
				break;
			default:
				break;
		}
	}

	// Group compression tags records in the order it defined its abbreviations
	for (int32 i = FirstGroup; i < Block.metadata->abbreviations.Num(); i++)
	{
		const LLVMAbbreviation& Abbreviation = Block.metadata->abbreviations[i];
		if (!Abbreviation.parameters.IsEmpty() && Abbreviation.parameters[0].encoding == LLVMAbbreviationEncoding::Literal)
		{
			const bool bArray = HasArrayParameter(Abbreviation);
			Picks.Group.Add(FClusterGroupAbbreviation{ static_cast<uint32>(Abbreviation.parameters[0].value), i, GroupAbbreviationScalars(Abbreviation, bArray), bArray });
		}
	}

	// Candidates of one record id sit together, still in definition order
	Algo::StableSort(Picks.Group, PickRecordIdLess);
	for (int32 i = 0; i < Picks.Group.Num(); i++)
	{
		const uint32 RecordId = Picks.Group[i].RecordId;
		if (RecordId < GClusterPickRecordIds)
		{
			if (Picks.GroupCount[RecordId] == 0)
			{
				Picks.GroupStart[RecordId] = static_cast<uint8>(i);
			}
			Picks.GroupCount[RecordId]++;
		}
	}
}

inline void AssignAbbreviation(const LLVMBlock& Block, LLVMRecord& Record, const FClusterAbbreviationPicks& Picks)
{
	// Group compression retags any record one of its abbreviations accepts, first definition wins
	int32 First = 0;
	int32 End = Picks.Group.Num();
	if (Record.id < static_cast<uint32>(GClusterPickRecordIds))
	{
		First = Picks.GroupStart[Record.id];
		End = First + Picks.GroupCount[Record.id];
	}

	for (int32 i = First; i < End; i++)
	{
		const FClusterGroupAbbreviation& Candidate = Picks.Group[i];
		if (Candidate.RecordId == Record.id && MatchesGroupAbbreviation(Record, Block.metadata->abbreviations[Candidate.Index], Candidate))
		{
			Record.abbreviation.type = LLVMRecordAbbreviationType::BlockMetadata;
			Record.abbreviation.abbreviationId = static_cast<uint32>(Candidate.Index);
			return;
		}
	}

	// LLVM abbreviates these kinds unless the first value is a forward reference
	const bool bForward = Record.opCount > 0 && Record.ops[0] >= GClusterForwardReferenceThreshold;
	int32 Pick = INDEX_NONE;

	switch (static_cast<LLVMFunctionRecord>(Record.id))
	{
		case LLVMFunctionRecord::InstLoad:
			Pick = !bForward && Record.opCount == GClusterLoadOperands ? Picks.Load : INDEX_NONE;
			break;
		case LLVMFunctionRecord::InstBinOp:
			if (!bForward && Record.opCount == GClusterBinOpOperands)
			{
				Pick = Picks.BinOp;
			}
			else if (!bForward && Record.opCount == GClusterBinOpFlagsOperands)
			{
				Pick = Picks.BinOpFlags;
			}
			break;
		case LLVMFunctionRecord::InstCast:
			Pick = !bForward && Record.opCount == GClusterCastOperands ? Picks.Cast : INDEX_NONE;
			break;
		case LLVMFunctionRecord::InstRet:
			if (Record.opCount == 0)
			{
				Pick = Picks.RetVoid;
			}
			else if (!bForward && Record.opCount == GClusterRetValueOperands)
			{
				Pick = Picks.RetValue;
			}
			break;
		case LLVMFunctionRecord::InstUnreachable:
			Pick = Picks.Unreachable;
			break;
		case LLVMFunctionRecord::InstGEP:
			Pick = Picks.GetElementPtr;
			break;
		default:
			break;
	}

	// Tag it
	if (Pick != INDEX_NONE)
	{
		Record.abbreviation.type = LLVMRecordAbbreviationType::BlockMetadata;
		Record.abbreviation.abbreviationId = static_cast<uint32>(Pick);
	}
}

#endif // WITH_SHADER_RUNTIME_D3D
