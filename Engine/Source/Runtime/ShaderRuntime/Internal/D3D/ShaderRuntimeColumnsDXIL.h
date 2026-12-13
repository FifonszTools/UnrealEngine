// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GPU Reshape and the D3D runtime headers are only on the include path for Desktop platforms
#if WITH_SHADER_RUNTIME_D3D

#include "Columns/ColumnFormat.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"
#include "GPUReshape/DXILPhysicalBlockScan.h"

struct FBitcodeArena;
struct LLVMBlockMetadata;

inline constexpr uint32 GColumnChecksumBytes = 16;

inline uint64 ColumnKey(EColumnKind Kind, uint32 BlockId, uint32 RecordId, uint32 Slot)
{
	return (static_cast<uint64>(Kind) << GColumnKeyKindShift) | (static_cast<uint64>(BlockId & 0xFF) << GColumnKeyBlockShift) | (static_cast<uint64>(RecordId) << GColumnKeyRecordShift) | Slot;
}

inline EColumnKind OpsKind(uint32 BlockId)
{
	switch (static_cast<LLVMReservedBlock>(BlockId))
	{
		case LLVMReservedBlock::Module:
			return EColumnKind::OpsModule;
		case LLVMReservedBlock::Type:
			return EColumnKind::OpsType;
		case LLVMReservedBlock::Constants:
			return EColumnKind::OpsConstants;
		case LLVMReservedBlock::Metadata:
		case LLVMReservedBlock::MetadataAttachment:
			return EColumnKind::OpsMetadata;
		case LLVMReservedBlock::Function:
			return EColumnKind::OpsFunction;
		default:
			return EColumnKind::OpsOther;
	}
}

class FColumnDecoderDXIL
{
public:
	FColumnDecoderDXIL(FShaderColumnCursors& InCursors, FColumnFormatCache& InCache, FBitcodeArena* InArena);

	bool Skip();

	bool ReadContainer(DXBCPhysicalBlockScan& DXBCScan, FColumnShaderView& View);

	bool ReadModule(DXILPhysicalBlockScan& Scan);

private:
	template<bool bBuild>
	bool DecodeContainer(DXBCPhysicalBlockScan* DXBCScan, FColumnShaderView* View);

	template<bool bBuild>
	bool DecodeModule(DXILPhysicalBlockScan* Scan);

	template<bool bBuild>
	bool DecodeBlock(LLVMBlock* Block, uint32 BlockId);

	template<bool bBuild>
	bool DecodeRecord(LLVMRecord* Record, uint32 BlockId, uint32 RecordId);

	template<bool bBuild>
	bool DecodeBlob(LLVMRecord* Record);

	FShaderColumnCursor* Cursor(EColumnKind Kind, uint32 BlockId = 0, uint32 RecordId = 0, uint32 Slot = 0);

	FShaderColumnCursor* CachedCursor(int32& Slot, EColumnKind Kind, uint32 BlockId, uint32 RecordId = 0);

	/** Positioned cursors of the shader */
	FShaderColumnCursors& Cursors;

	/** Column lookups shared by every creation of the group */
	FColumnFormatCache& Cache;

	/** Arena the decoded tree lives in, null when only skipping */
	FBitcodeArena* Arena = nullptr;

	/** Block info children of the module being decoded */
	LLVMBlockMetadata* MetadataBlocks[GColumnCachedBlockIds];

	/** Next block uid */
	uint32 UidCounter = 0;
};

class FShaderRuntimeColumnsDXIL
{
public:
	static FColumnFormatCache& FormatCache(FShaderColumnGroupState& State, const FShaderColumnCursors& Cursors);
};

#endif // WITH_SHADER_RUNTIME_D3D
