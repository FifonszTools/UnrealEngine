// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PipelineStateCache.h"
#include "PSOPrecacheFwd.h"
#include "PSOPrecacheVertexFactoryData.h"
#include "RHIDefinitions.h"
#include "RHIResources.h"

class FVertexFactoryType;
class UMaterialInterface;

/**
 * Parameters which are needed to collect all possible PSOs used by the PSO collectors
 */
struct FPSOPrecacheParams
{
	FPSOPrecacheParams()
	{
		// Every bit takes part in operator== and GetTypeHash, so none may be left uninitialized.
		Data = 0;
		PrimitiveType = (uint8)PT_TriangleList;
		bRenderInMainPass = true;
		bRenderInDepthPass = true;
		bStaticLighting = true;
		bCastShadow = true;
		bAffectDynamicIndirectLighting = true;
		StencilWriteMask = (uint8)EStencilMask::SM_Default;
		BasePassPixelFormat = (uint16)PF_Unknown;
	}

	bool operator==(const FPSOPrecacheParams& Other) const
	{
		return Data == Other.Data;
	}

	bool operator!=(const FPSOPrecacheParams& rhs) const
	{
		return !(*this == rhs);
	}

	friend uint32 GetTypeHash(const FPSOPrecacheParams& Params)
	{
		return GetTypeHash(Params.Data);
	}

	/** Whether the primitive can move or change its lighting after it is placed, and so needs the PSOs of the movable path. */
	void SetMovable(bool bInMovable)
	{
		bMovable = bInMovable;
	}

	bool IsMoveable() const
	{
		return bMovable;
	}

	void SetStencilWriteMask(EStencilMask InStencilMask)
	{
		StencilWriteMask = (uint8)InStencilMask;
	}

	TEnumAsByte<EStencilMask> GetStencilWriteMask() const
	{
		return TEnumAsByte<EStencilMask>((EStencilMask)StencilWriteMask);
	}

	void SetBassPixelFormat(EPixelFormat InBasePassPixelFormat)
	{
		BasePassPixelFormat = (uint16)InBasePassPixelFormat;
	}

	EPixelFormat GetBassPixelFormat() const
	{
		return (EPixelFormat)BasePassPixelFormat;
	}

	union
	{
		struct
		{
			uint64 PrimitiveType : 6;

			uint64 bDefaultMaterial : 1;
			uint64 bCanvasMaterial : 1;

			uint64 bSplineMesh : 1;
			uint64 bSkinnedMesh : 1;

			uint64 bRenderInMainPass : 1;
			uint64 bRenderInDepthPass : 1;
			uint64 bStaticLighting : 1;
			uint64 bCastShadow : 1;
			uint64 bRenderCustomDepth : 1;

			uint64 bUsesIndirectLightingCache : 1;
			uint64 bAffectDynamicIndirectLighting : 1;
			uint64 bReverseCulling : 1;
			uint64 bDisableBackFaceCulling : 1;
			uint64 bCastShadowAsTwoSided : 1;
			uint64 bForceLODModel : 1;

			uint64 bMovable : 1;
			uint64 bAnyMaterialHasWorldPositionOffset : 1;
			uint64 StencilWriteMask : 4;

			uint64 BasePassPixelFormat : 16;

			uint64 bHasWPODistance : 1;
			uint64 bHasPixelDistance : 1;
			uint64 bIgnoreMaskMaterial : 1;

			uint64 bRequireRTDynamicGeometryUpdate : 1;

			uint64 Unused : 17;
		};
		uint64 Data;
	};

};

struct FMaterialInterfacePSOPrecacheParams
{
	EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;
	UMaterialInterface* MaterialInterface = nullptr;
	FPSOPrecacheParams PSOPrecacheParams;
	FPSOPrecacheVertexFactoryDataList VertexFactoryDataList;
};
