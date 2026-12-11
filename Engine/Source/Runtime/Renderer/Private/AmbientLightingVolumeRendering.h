// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderGraph.h"
#include "RenderResource.h"
#include "RenderGraphResources.h"
#include "SceneView.h"
#include "Containers/Array.h"
#include "Components/AmbientLightingVolumeComponent.h"
#include "AmbientLightingVolumeDefinitions.h"

class FScene;
class FViewInfo;
struct FMinimalSceneTextures;



/*=============================================================================
	Ambient lighting volume rendering GPU data
=============================================================================*/

// Per view ambient lighting volume data, bound to shaders as the "ALV" uniform buffer.
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FAmbientLightingVolumeUniformParameters, )
	SHADER_PARAMETER(uint32, AmbientLightingVolumeInstanceCount)
	SHADER_PARAMETER(FUintVector3, AmbientLightingVolumeWorldCullingDataTextureResolution)
	SHADER_PARAMETER(FVector3f,    AmbientLightingVolumeWorldCullingDataTextureResolutionInv)
	SHADER_PARAMETER(FVector3f, AmbientLightingVolumeTranslatedWorldCullingAABBMin)
	SHADER_PARAMETER(uint32, AmbientLightingVolumeWorldCullingMaxVoxelInstanceCount)
	SHADER_PARAMETER(FVector3f, AmbientLightingVolumeTranslatedWorldCullingAABBMax)

	// World voxel culling list stored in a 3D texture. See GetALVWorldCullingDataTexel for the layout details.
	SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture3D<uint>, AmbientLightingVolumeWorldCullingDataTexture)

	// See FAmbientLightingVolumeGPUInstanceData for the layout.
	SHADER_PARAMETER_RDG_UNIFORM_BLOCK(uint4, AmbientLightingVolumeInstances, 390) // ALV_INSTANCE_DATA_UINT4_COUNT
END_GLOBAL_SHADER_PARAMETER_STRUCT()

/*=============================================================================
	Ambient lighting volume rendering common data
=============================================================================*/

// Per-instance GPU data uploaded for each ambient lighting volume, read by GetAmbientLightingVolumeGPUInstanceData() in AmbientLightingVolumeCommon.ush.
// Stored as FP32 with everything that does not depend on the sample position precomputed, since shaders evaluate many instances per pixel.
class FAmbientLightingVolumeGPUInstanceData
{
public:
	// Rows of the translated world to unit volume transform: the volume surface sits at 1 along each local axis.
	FVector4f	TranslatedWorldToUnitVolume[3];

	// Box: half extent / SoftTransitionDistance per axis. Sphere: SoftTransitionDistance / half extent per axis.
	FVector3f	FalloffScale;
	uint32		Flags;			// Bit 0: volume shape (0 box, 1 sphere). Bit 1: tint uses alpha blend mode.

	FVector3f	DiffuseTint;
	float		DistanceFade;	// Per view distance based coverage fade out.

	FVector3f	SpecularTint;
	uint32		Padding1;
};

class FAmbientLightingVolumeSortKey
{
public:
	union
	{
		uint64 PackedData;

		struct
		{
			uint64 Index : 16; // Index of the volume
			uint64 Distance : 32; // then by distance
			uint64 Priority : 16; // First order by priority
		} AmbientLightVolume;
	};

	FORCEINLINE bool operator!=(FAmbientLightingVolumeSortKey B) const
	{
		return PackedData != B.PackedData;
	}

	FORCEINLINE bool operator<(FAmbientLightingVolumeSortKey B) const
	{
		return PackedData < B.PackedData;
	}
};

struct FAmbientLightingVolumeViewData
{
	uint32 GPUInstanceCount = 0;
	/** Visible volumes that were dropped by the r.AmbientLightingVolume.MaxInstanceCount budget. */
	uint32 BudgetCulledInstanceCount = 0;
	FBox3d TranslatedWorldAABB = FBox3d();

	FRDGBufferRef GPUInstanceCullingDataBuffer = nullptr;
	FRDGBufferSRVRef GPUInstanceCullingDataBufferSRV = nullptr;

	// Uniform buffer bound by every pass sampling the volumes.
	FAmbientLightingVolumeUniformParameters* UniformParameters = nullptr;
	TRDGUniformBufferRef<FAmbientLightingVolumeUniformParameters> UniformBuffer = nullptr;

	// Same content as UniformBuffer above but referencing dummy culling data textures, for the culling passes writing those textures. Null when there is no instance.
	TRDGUniformBufferRef<FAmbientLightingVolumeUniformParameters> CullingUniformBuffer = nullptr;

	FRDGTextureRef		WorldCullingDataTexture = nullptr;
	FRDGTextureSRVRef	WorldCullingDataTextureSRV = nullptr;
	FRDGTextureUAVRef	WorldCullingDataTextureUAV = nullptr;
};


/*=============================================================================
	Ambient lighting volume rendering functions
=============================================================================*/

bool ProjectSupportsAmbientLightingVolumes(FStaticShaderPlatform Platform);
bool PlatformSupportsAmbientLightingVolumesOnLumen(FStaticShaderPlatform Platform);
bool PlatformSupportsDiffuseFromCapture(FStaticShaderPlatform Platform);
uint32 GetAmbientLightingVolumeFixedVolumesPerVoxel(FStaticShaderPlatform Platform);
bool ShouldRenderAmbientLightingVolume(const FScene* Scene, const FSceneViewFamily& SceneViewFamily);

// r.AmbientLightingVolume.MaxInstanceCount, clamped to what the GPU instance data can hold.
uint32 GetAmbientLightingVolumeMaxInstanceCount();

// The capacity of a world culling voxel.
uint32 GetAmbientLightingVolumeWorldCullingMaxVoxelInstanceCount(FStaticShaderPlatform Platform);

// Whether the world culling voxels use the compact layout, which stores the instance indices directly instead of a count followed by a list.
bool AmbientLightingVolumeUsesCompactLayout(FStaticShaderPlatform Platform);

// Whether mobile deferred lighting reads ALVs from the texture baked by RenderMobileAmbientLightingVolumeBakedTints() instead of sampling world culling directly.
bool AmbientLightingVolumeUsesMobileBakedTints(FStaticShaderPlatform Platform, bool bMobileMultiView);

// Fills UniformParameters with no instance and dummy culling resources, for passes embedding the struct in their own uniform buffer when the view has no ambient lighting volume data.
void SetDummyAmbientLightingVolumeUniformParameters(FRDGBuilder& GraphBuilder, FAmbientLightingVolumeUniformParameters& UniformParameters);

void SetDummyAmbientLightingVolumeForView(FRDGBuilder& GraphBuilder, FViewInfo& View);
void SetDummyAmbientLightingVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo>& Views);
void SetDummyAmbientLightingVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo*>& Views);

void InitAmbientLightingVolumesForViews(
	const FScene* Scene,
	TArray<FViewInfo>& Views,
	const FSceneViewFamily& SceneViewFamily,
	FRDGBuilder& GraphBuilder);

/**
 * Mobile deferred only. Bakes the ambient lighting volume diffuse and specular tints of each view into its own texture,
 * sized to the view rect, so the lighting passes only fetch it instead of evaluating the volumes per pixel.
 * OutBakedTintsTextures is indexed like Views, and left empty when nothing is baked.
 */
void RenderMobileAmbientLightingVolumeBakedTints(
	FRDGBuilder& GraphBuilder,
	TArrayView<FViewInfo> Views,
	FRDGTextureRef SceneDepthTexture,
	bool bIsMobileMultiView,
	TArray<FRDGTextureRef>& OutBakedTintsTextures);

// Mobile deferred only. Baked ambient lighting volume tints per pixel bound to the directional light shader.
BEGIN_SHADER_PARAMETER_STRUCT(FMobileAmbientLightingVolumeBakedTintsParameters, )
	// Baked by RenderMobileAmbientLightingVolumeBakedTints(), see PackALVSample().
	SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<uint2>, AmbientLightingVolumeBakedTintsTexture)
	SHADER_PARAMETER(uint32, AmbientLightingVolumeBakedTintsEnabled)
END_SHADER_PARAMETER_STRUCT()

// Sets up the parameters from a view's texture baked by RenderMobileAmbientLightingVolumeBakedTints(), binding a dummy texture with Enabled = 0 when not produced.
FMobileAmbientLightingVolumeBakedTintsParameters GetMobileAmbientLightingVolumeBakedTintsParameters(FRDGBuilder& GraphBuilder, FRDGTextureRef BakedTintsTexture);
