// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "GlobalShader.h"
#include "ShaderParameterStruct.h"

/** Reprojects the previous foam into the current simulation bounds and fades it over one time step. */
class FWaterFoamUpdateCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterFoamUpdateCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterFoamUpdateCS, FGlobalShader);

	static constexpr uint32 ThreadGroupSize = 8;

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE"), ThreadGroupSize);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		// Current frame foam output
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, OutFoamTexture)

		// Previous frame foam input for reprojection
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<float>, InPreviousFoamTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, InFoamSampler)
		SHADER_PARAMETER(uint32, InFoamSliceIndex)

		// Current frame transform (translated world, atlas snapshot space)
		SHADER_PARAMETER(FVector2f, InCurrentPositionTranslated)
		SHADER_PARAMETER(float, InWorldExtent)
		SHADER_PARAMETER(uint32, InSimResolution)

		// Previous frame transform for reprojection (same translated space as the current frame)
		SHADER_PARAMETER(FVector2f, InPreviousPositionTranslated)
		SHADER_PARAMETER(float, InPreviousWorldExtent)

		// Foam simulation parameters
		SHADER_PARAMETER(float, InDeltaTime)
		SHADER_PARAMETER(float, InFoamFadeRate)
	END_SHADER_PARAMETER_STRUCT()
};
