// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GPU Reshape and the D3D runtime headers are only on the include path for Desktop platforms
#if WITH_SHADER_RUNTIME_D3D

#include "D3D/Materialization/LLVMClusterCommon.h"
#include "D3D/Materialization/LLVMClusterTable.h"
#include "D3D/ShaderRuntimeMaterializerDXILInternal.h"
#include "GPUReshape/DXBC/DXBCPhysicalBlockScan.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"

#define UE_API SHADERRUNTIME_API

class FShaderRuntimeClusteringDXIL
{
public:
	static bool IsClustered(const LLVMBlock& Block);

	static UE_API bool ExpandFunctionBlock(LLVMBlock& Block, const FLLVMClusterTable& Table, const FClusterExpandContext& Expand);

	static void RestoreParts(DXBCPhysicalBlockScan& Scan, const FLLVMClusterTable& Table);

	static UE_API bool IsInstructionRecord(uint32 Id);
};

#undef UE_API

#endif // WITH_SHADER_RUNTIME_D3D
