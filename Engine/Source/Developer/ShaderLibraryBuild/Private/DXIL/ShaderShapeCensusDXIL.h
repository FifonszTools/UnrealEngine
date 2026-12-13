// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "D3D/Materialization/LLVMClusterCommon.h"
#include "D3D/Materialization/LLVMClusterTable.h"
#include "D3D/ShaderRuntimeMaterializerDXILInternal.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"

struct FClusterCensusShape
{
	/** Occurrences across the sample */
	uint32 Count = 0;

	/** Estimated encoded bytes summed over all occurrences */
	uint64 InlineBytesTotal = 0;

	/** Template bytes */
	uint32 Cost = 0;

	/** External value ports */
	uint8 Externals = 0;

	/** Instructions */
	uint8 Length = 0;
};

struct FClusterCensusPart
{
	/** Occurrences across the sample */
	uint32 Count = 0;

	/** Container part type */
	uint32 FourCC = 0;

	/** Part bytes */
	TArray<uint8> Bytes;
};

/** Shape and container part statistics gathered over a sample of shaders, from which a cluster table is selected */
struct FLLVMClusterCensus
{
	/** Template hash -> occurrence stats */
	TMap<uint64, FClusterCensusShape> Shapes;

	/** Part hash -> occurrence stats */
	TMap<uint64, FClusterCensusPart> Parts;

	/** Rank -> template of an admitted shape */
	TMap<uint32, TArray<uint8>> Templates;

	/** Previous rank << 32 | next rank -> count */
	TMap<uint64, uint32> Bigrams;

	/** Rank << 16 | slot << 8 | code -> count */
	TMap<uint64, uint32> SlotCodes;

	/** Modules surveyed */
	uint64 ModuleCount = 0;

	/** Instructions surveyed */
	uint64 InstructionCount = 0;

	/** Instructions covered by tiles */
	uint64 TiledInstructions = 0;

	/** Rank -> estimated bytes saved over the sample at selection */
	TArray<int64> ShapeSavings;

};

class FShaderRuntimeShapeCensusDXIL
{
public:
	static void SurveyFunction(const LLVMBlock& Block, const FLLVMClusterTable& Committed, FLLVMClusterCensus& Worker, const FClusterNumbering& Numbering, bool bByteAlignedRecords);

	static void SurveyParts(DXBCPhysicalBlockScan& Scan, FLLVMClusterCensus& Worker);

	static void Merge(FLLVMClusterCensus& Dest, const FLLVMClusterCensus& Source);

	/** Select shapes and parts of Source into Dest under budget, DestCensus starts over with the selection figures */
	static void Select(FLLVMClusterTable& Dest, FLLVMClusterCensus& DestCensus, const FLLVMClusterCensus& Source, int64 ShapeBudgetBytes, int64 PartsBudgetBytes, float MinGain);

	/** Seal a selected table, Census supplies the shape templates of the tiling pass and may be null */
	static void Commit(FLLVMClusterTable& Table, const FLLVMClusterCensus* Census, int64 ShapeBudgetBytes);
};
