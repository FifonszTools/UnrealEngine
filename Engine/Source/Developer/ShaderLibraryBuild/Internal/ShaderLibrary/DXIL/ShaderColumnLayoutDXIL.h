// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"

#define UE_API SHADERLIBRARYBUILD_API

struct FShaderRuntimeGroupShader
{
	/** Shader byte code */
	TConstArrayView<uint8> ShaderCode;

	/** Frequency of the shader */
	EShaderFrequency Frequency = SF_NumBits;
};

/**
 * Cook-time writer of DXIL column groups, the runtime reads the columns back through FColumnDecoderDXIL.
 */
class FShaderColumnLayoutDXIL
{
public:
	/** Whether dematerialized shader groups ship as column groups */
	UE_API static bool IsEnabled();

	/**
	 * Write the shaders as one column group
	 * @param Shaders Clustered shaders of the group
	 * @param bByteAlignedRecords Whether the shader records are byte aligned
	 * @param Out Destination column group
	 * @return False if a shader cannot be laid out in columns, the group then ships as rows
	 */
	UE_API static bool LayoutGroup(TConstArrayView<FShaderRuntimeGroupShader> Shaders, bool bByteAlignedRecords, TArray<uint8>& Out);
};

#undef UE_API
