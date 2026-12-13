// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "D3D/Materialization/LLVMClusterCommon.h"
#include "D3D/Materialization/LLVMClusterOperands.h"
#include "D3D/Materialization/LLVMClusterTable.h"
#include "D3D/ShaderRuntimeMaterializerDXILInternal.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"

struct FClusterInstruction
{
	bool HasValue() const
	{
		return (Flags & GClusterInstructionHasValue) != 0;
	}

	bool IsTerminator() const
	{
		return (Flags & GClusterInstructionTerminator) != 0;
	}

	/** Record index within the block */
	int32 RecordIndex = INDEX_NONE;

	/** Record id */
	uint32 Id = 0;

	/** Function local values allocated before this instruction */
	uint32 ValuesBefore = 0;

	/** Estimated encoded bits */
	uint32 Bits = 0;

	/** First packed operand in the function operand list */
	int32 OperandOffset = 0;

	/** Packed operands */
	int32 OperandCount = 0;

	/** First runtime reference in the function reference list */
	int32 RuntimeOffset = 0;

	/** Runtime references */
	int32 RuntimeCount = 0;

	/** Value and terminator flags */
	uint32 Flags = 0;

	/** Whether the record is a phi */
	bool bPhi = false;
};

struct FClusterFunction
{
	bool Collect(const LLVMBlock& Block, const FClusterNumbering& Numbering, bool bByteAlignedRecords);

	/** Instructions in block order */
	TArray<FClusterInstruction> Instructions;

	/** Packed operands of all instructions, kind in the low bits */
	TArray<uint64> Operands;

	/** Runtime references of all instructions as function local value keys */
	TArray<int64> RuntimeLocals;

	/** Function local values produced */
	uint32 LocalValues = 0;
};

struct FClusterWindow
{
	void Reset(const FClusterFunction& InFunction, int32 InStart);

	bool Extend();

	uint64 Hash() const;

	int64 SavedBytes() const;

	/** Function being windowed */
	const FClusterFunction* Function = nullptr;

	/** First instruction */
	int32 Start = 0;

	/** Instructions covered */
	int32 Length = 0;

	/** Estimated encoded bits covered */
	uint32 Bits = 0;

	/** Values produced so far */
	uint32 Produced = 0;

	/** Template bytes, the census key */
	TArray<uint8, TInlineAllocator<256>> Key;

	/** External value keys in port order */
	TArray<int64, TInlineAllocator<32>> ExternalLocals;
};

struct FClusterTile
{
	/** First instruction */
	int32 Start = 0;

	/** Instructions covered */
	int32 Length = 0;

	/** Shape rank */
	uint32 Rank = 0;

	/** External value keys in port order */
	TArray<int64, TInlineAllocator<16>> Locals;
};

struct FClusterValueHome
{
	/** Item defining the value */
	int32 Item = INDEX_NONE;

	/** Output port within the item */
	uint32 Port = 0;
};

/**
 * Cook-time encoder of DXIL function block clustering and container part dedupe, the runtime decodes them
 * through FShaderRuntimeClusteringDXIL.
 */
class FShaderClusteringBuilderDXIL
{
public:
	/** Whether dematerialization clusters function instructions into shape references */
	static bool IsEnabled();

	static bool ClusterFunctionBlock(LLVMBlock& Block, const FLLVMClusterTable& Table, const FClusterNumbering& Numbering, bool bByteAlignedRecords);

	static bool VerifyFunctionBlock(const TArray<LLVMRecord, TArenaAllocator<>>& OriginalRecords, const TArray<LLVMBlockElement, TArenaAllocator<>>& OriginalElements, const LLVMBlock& Clustered, const FLLVMClusterTable& Table, uint32 TypeBias);

	static void DedupeParts(DXBCPhysicalBlockScan& Scan, const FLLVMClusterTable& Table);

	static uint32 EstimateRecordBits(const LLVMBlock& Block, const LLVMRecord& Record);

	static uint64 HashPart(const DXBCPhysicalBlock& Block);
};
