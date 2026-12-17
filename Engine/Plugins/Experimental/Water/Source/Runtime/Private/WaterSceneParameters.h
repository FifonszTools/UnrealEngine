// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderGraphResources.h"
#include "ShaderParameterStruct.h"

/** Scene.Water bindings shared by all views of the scene renderer. */
BEGIN_SHADER_PARAMETER_STRUCT(FWaterSceneParameters, )
	/** World-space displacements for resident shape pages. */
	SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<float4>, DisplacementsAtlas)

	/** World normals encoded in RGB10A2 with components remapped to [0, 1]. */
	SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<float4>, NormalsAtlas)

	/** Packed keys for locating the current displacement pages. */
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, DisplacementsHashTable)

	/** Physical displacement page for each occupied hash slot. */
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, DisplacementsSlotToAtlasPage)

	/** Packed keys for the independent normals ladder. */
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, NormalsHashTable)

	/** Physical normals page for each occupied hash slot. */
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, NormalsSlotToAtlasPage)

	/** Previous displacement texture for motion vectors, or a black fallback when history is unavailable. */
	SHADER_PARAMETER_SRV(Texture2D<float4>, PrevDisplacementsAtlas)

	/** Page keys retained with the previous displacement texture. */
	SHADER_PARAMETER_SRV(Buffer<uint>, PrevDisplacementsHashTable)

	/** Physical pages referenced by the previous displacement table. */
	SHADER_PARAMETER_SRV(Buffer<uint>, PrevDisplacementsSlotToAtlasPage)

	/** Foam output slices selected by the per-view sampling data. */
	SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray<float>, FoamTextures)

	/** Displacement page width in texels including the gutter. */
	SHADER_PARAMETER(uint32, DisplacementPageResTotal)

	/** Sampling parameters in blocks of WATER_VIEW_SLOT_STRIDE float4s indexed by WaterViewDataIndex. */
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, PerViewData)
END_SHADER_PARAMETER_STRUCT()

