// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderGraphBuilder.h"
#include "WaterViewDataDefinitions.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Inputs/WaterInputProxy.h"
#include "Sim/WaterFoamSimulation.h"

BEGIN_SHADER_PARAMETER_STRUCT(FWaterWaveInfoParameters, )
	SHADER_PARAMETER_TEXTURE(Texture2DArray<float4>, InWaterInfoTexture)
	SHADER_PARAMETER(FVector2f, InWaterInfoTextureSize)
	SHADER_PARAMETER_ARRAY(FVector4f, InWaterInfoAABBsViewRelative, [WATER_INFO_MAX_SLICES])
	SHADER_PARAMETER(uint32, InWaterInfoNumSlices)
	SHADER_PARAMETER(FVector2f, InWaterInfoHeightExtent)
	SHADER_PARAMETER(float, InWaterInfoGroundZMin)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FWaterWaveFoamParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FWaterRenderTargetTileParameters, Tiles)
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float>, FoamSourceTiles)
	SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, OutputFoam)
	SHADER_PARAMETER(FVector2f, FoamCenterTranslated)
	SHADER_PARAMETER(FVector2f, FoamGridCenterTranslated)
	SHADER_PARAMETER(float, FoamWorldExtent)
	SHADER_PARAMETER(float, FoamTexelSize)
	SHADER_PARAMETER(float, FoamGenerationAmount)
	SHADER_PARAMETER(float, FoamPinchThreshold)
	SHADER_PARAMETER(float, FoamVarianceScale)
END_SHADER_PARAMETER_STRUCT()

/** Wave evaluation resources shared by displacement and foam; only displacement dispatches expose atlas writes. */
struct FWaterWaveInputContext
{
	explicit FWaterWaveInputContext(const FWaterInputDispatchData& Dispatch);

	const FWaterInputGenerateData* Displacement = nullptr;
	const FWaterFoamInputDispatchData* Foam = nullptr;
	const FWaterDataAtlasData* Atlas = nullptr;
	const FWaterDataAtlasData* ShapeAtlas = nullptr;
	const FWaterDataAtlasData* NormalsAtlas = nullptr;
	const FWaterGlobalStaticInfo* Global = nullptr;
	const FWaterZoneStaticInfo* Zone = nullptr;
	FWaterFFTCache* FFTCache = nullptr;

	/** Bind addressing and bounds without allocating any foam resources for a displacement dispatch. */
	template <typename ParameterType>
	void SetParameters(FRDGBuilder& GraphBuilder, const FWaterInputProxy& Proxy, float FoamStrength, ParameterType& Parameters) const
	{
		const float InputWeight = Foam ? Foam->RenderTarget.InputWeight : Displacement->InputWeight;
		Parameters.WaterInputBounds = Proxy.CreateWaterInputBoundsUniformBuffer(GraphBuilder, Atlas->PreViewTranslation, InputWeight);
		Parameters.WaterInfo = MakeWaterInfoParameters();

		if (Foam)
		{
			Parameters.Foam = MakeFoamParameters(GraphBuilder, FoamStrength);
		}
		else
		{
			Parameters.GenerateArgsBuffer = Displacement->GenerateArgsBuffer;
			Parameters.InPageIndicesPerInput = Displacement->PageIndicesPerInputSRV;
			Parameters.InPageListIndex = Displacement->PageListIndex;
			Parameters.InPageListStride = Displacement->PageListStride;
			Parameters.InPageResTotal = Atlas->PageResTotal;
			Parameters.InPageLadderClipmapRes = Displacement->GetPageLadderClipmapRes();
			Parameters.WaterInput = Proxy.CreateWaterInputUniformBuffer(GraphBuilder, *Displacement);
			Parameters.InHashTablePayload = GraphBuilder.CreateSRV(FRDGBufferSRVDesc(Atlas->HashTablePayloadBuffer));
			Parameters.InSlotToAtlasPage = Atlas->SlotToAtlasPageSRV;
			Parameters.InPageExtentLOD0 = Atlas->Ladder.AnchorPageExtent;
			Parameters.OutDisplacements = Displacement->OutDisplacementsUAV;
		}
	}

private:
	FWaterWaveInfoParameters MakeWaterInfoParameters() const;
	FWaterWaveFoamParameters MakeFoamParameters(FRDGBuilder& GraphBuilder, float Strength) const;
};
