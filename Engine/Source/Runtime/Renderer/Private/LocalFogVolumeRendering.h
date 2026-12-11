// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderGraph.h"
#include "RenderResource.h"
#include "RenderGraphResources.h"
#include "SceneView.h"
#include "Containers/Array.h"
#include "Containers/SparseArray.h"
#include "SceneExtensions.h"
#include "SceneUniformBuffer.h"
#include "LocalFogVolumeSceneProxy.h"
#include "StateStream/StateStreamTypes.h"

class FScene;
class FViewInfo;
struct FMinimalSceneTextures;

namespace UE::StateStream::LocalFogVolume { struct FEntity; }

/** Each entity binds its index in FLocalFogVolumeSceneExtension::LocalFogVolumes. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::LocalFogVolume::FEntity, int32);

/** The local fog volumes of a scene. */
class FLocalFogVolumeSceneExtension final : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FLocalFogVolumeSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	static bool ShouldCreateExtension(FScene& InScene) { return true; }

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/** Applies the local fog volume state stream's adds, removals, parameter and transform updates. Called by FScene::Update. */
	void UpdateSceneLocalFogVolumes();

	/** Render thread. */
	bool HasAnyLocalFogVolume() const { return LocalFogVolumes.Num() > 0; }
	const TSparseArray<FLocalFogVolumeSceneProxy>& GetLocalFogVolumes() const { return LocalFogVolumes; }

private:
	/** Indexed by the scene data id bound to the entity. */
	TSparseArray<FLocalFogVolumeSceneProxy> LocalFogVolumes;
};



/*=============================================================================
	Local height fog rendering GPU data
=============================================================================*/

// A view renders at most LOCAL_FOG_VOLUME_MAX_INSTANCE_COUNT local fog volumes since culled indices might be stored as u8 values.
// On uniform buffer object platforms the instances are stored in a uniform block, which limits a view to LOCAL_FOG_VOLUME_MAX_UBO_INSTANCE_COUNT.
#define LOCAL_FOG_VOLUME_MAX_INSTANCE_COUNT 256u
#define LOCAL_FOG_VOLUME_MAX_UBO_INSTANCE_COUNT 64u
#define LOCAL_FOG_VOLUME_INSTANCE_FLOAT4_COUNT 7u

BEGIN_SHADER_PARAMETER_STRUCT(FLocalFogVolumeCommonParameters, )
	SHADER_PARAMETER(FUintVector2, LocalFogVolumeTileDataTextureResolution)
	SHADER_PARAMETER(uint32, LocalFogVolumeInstanceCount)
	SHADER_PARAMETER(uint32, LocalFogVolumeTilePixelSize)
	SHADER_PARAMETER(float,  LocalFogVolumeMaxDensityIntoVolumetricFog)
	SHADER_PARAMETER(uint32, ShouldRenderLocalFogVolumeInVolumetricFog)
	SHADER_PARAMETER(float,  GlobalStartDistance)
	SHADER_PARAMETER(FVector4f, HalfResTextureSizeAndInvSize)
	SHADER_PARAMETER(FVector3f, DirectionalLightColor)
	SHADER_PARAMETER(FVector3f, DirectionalLightDirection)
END_SHADER_PARAMETER_STRUCT()

BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FLocalFogVolumeUniformParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FLocalFogVolumeCommonParameters, LocalFogVolumeCommon)
	SHADER_PARAMETER_RDG_UNIFORM_BLOCK(float4, LocalFogVolumeInstances, 448) // LOCAL_FOG_VOLUME_MAX_UBO_INSTANCE_COUNT * LOCAL_FOG_VOLUME_INSTANCE_FLOAT4_COUNT
	SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray<uint>, LocalFogVolumeTileDataTexture)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

/*=============================================================================
	Local height fog rendering common data
=============================================================================*/

class FLocalFogVolumeGPUInstanceData
{
public:

	// Stored unpacked so that the per pixel evaluation does not need to decode it, see GetLocalFogVolumeGPUInstanceData.
	uint32 Data0[4];
	uint32 Data1[4];
	uint32 Data2[4];
	uint32 Data3[4];
	uint32 Data4[4];
	uint32 Data5[4];
	uint32 Data6[4];

	float GetUniformScale()
	{
		union { uint32 U; float F; } FU = { Data0[3] };
		return FU.F;
	}
};

class FLocalFogVolumeSortKey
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
		} FogVolume;
	};

	FORCEINLINE bool operator!=(FLocalFogVolumeSortKey B) const
	{
		return PackedData != B.PackedData;
	}

	FORCEINLINE bool operator<(FLocalFogVolumeSortKey B) const
	{
		return PackedData > B.PackedData;
	}
};

// This can be generated once for a scene and then shared between all the views to generate the GPU buffer data needed for rendering while accounting for sorting.
struct FLocalFogVolumeSortingData
{
	uint32 LocalFogVolumeInstanceCount;			// Total count in the scene
	uint32 LocalFogVolumeInstanceCountFinal;	// Count after culling on CPU has happened from GetLocalFogVolumeViewSortingData.
	FLocalFogVolumeGPUInstanceData* LocalFogVolumeGPUInstanceData;
	FVector* LocalFogVolumeCenterPos;
	FVector2f* LocalFogVolumeStartDistanceAndUniformScale;
	TArray<FLocalFogVolumeSortKey>	LocalFogVolumeSortKeys;
};

struct FLocalFogVolumeViewData
{
	uint32 GPUInstanceCount = 0;
	float DepthBoundStartDistance = 0.0f;
	FRDGBufferRef GPUInstanceDataBuffer = nullptr;
	FRDGBufferSRVRef GPUInstanceDataBufferSRV = nullptr;

	FRDGBufferRef GPUInstanceCullingDataBuffer = nullptr;
	FRDGBufferSRVRef GPUInstanceCullingDataBufferSRV = nullptr;

	FRDGBufferRef	 GPUTileDataBuffer = nullptr;
	FRDGBufferSRVRef GPUTileDataBufferSRV = nullptr;
	FRDGBufferUAVRef GPUTileDataBufferUAV = nullptr;
	FRDGBufferRef    GPUTileDrawIndirectBuffer = nullptr;
	FRDGBufferUAVRef GPUTileDrawIndirectBufferUAV = nullptr;

	TRDGUniformBufferRef<FLocalFogVolumeUniformParameters> UniformBuffer = nullptr;

	FLocalFogVolumeUniformParameters UniformParametersStruct;

	FRDGTextureRef		TileDataTextureArray = nullptr;		// First slice is the instance count, later slices are instance indices.
	FRDGTextureSRVRef	TileDataTextureArraySRV = nullptr;
	FRDGTextureUAVRef	TileDataTextureArrayUAV = nullptr;

	bool				bUseHalfResLocalFogVolume = false;	// Only for the mobile path for now
	FIntPoint			HalfResResolution;
	FRDGTextureRef		HalfResLocalFogVolumeView = nullptr;
	FRDGTextureSRVRef	HalfResLocalFogVolumeViewSRV = nullptr;
	FRDGTextureRef		HalfResLocalFogVolumeDepth = nullptr;
	FRDGTextureSRVRef	HalfResLocalFogVolumeDepthSRV = nullptr;

	/** Whether RenderLocalFogVolume offered LocalFogVolume.Tiles for the view, so it isn't offered again after rendering. */
	bool				bTilesEndpointOffered = false;
};


/*=============================================================================
	Local height fog rendering functions
=============================================================================*/

bool ProjectSupportsLocalFogVolumes();
bool ShouldRenderLocalFogVolume(const FScene* Scene, const FSceneViewFamily& SceneViewFamily);
bool ShouldRenderLocalFogVolumeDuringHeightFogPass(const FScene* Scene, const FSceneViewFamily& SceneViewFamily);
bool ShouldRenderLocalFogVolumeInVolumetricFog(const FScene* Scene, const FSceneViewFamily& SceneViewFamily, bool bShouldRenderVolumetricFog);
/** r.LocalFogVolume.TileDebug, or 2 with the VisualizeLocalFogVolumes show flag. Callable from any thread. */
int32 GetLocalFogVolumeTileDebugMode(const FEngineShowFlags& EngineShowFlags);
float GetLocalFogVolumeGlobalStartDistance();
float GetLocalFogVolumeViewStartDistance(const FViewInfo& View);	// Account for global and all local fog volumes start distances.
bool IsLocalFogVolumeHalfResolution();

void GetLocalFogVolumeViewSortingData(const FScene* Scene, const FViewInfo& View, FRDGBuilder& GraphBuilder, FLocalFogVolumeSortingData& Out);

void SetDummyLocalFogVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo>& Views);
void SetDummyLocalFogVolumeForViews(FRDGBuilder& GraphBuilder, TArray<FViewInfo*>& Views);
void SetDummyLocalFogVolumeForView(FRDGBuilder& GraphBuilder, FViewInfo& View);
void SetDummyLocalFogVolumeUniformParametersStruct(FRDGBuilder& GraphBuilder, FLocalFogVolumeUniformParameters& UniformParametersStruct);

void InitLocalFogVolumesForViews(
	const FScene* Scene,
	TArray<FViewInfo>& Views,
	const FSceneViewFamily& SceneViewFamily,
	FRDGBuilder& GraphBuilder,
	bool bShouldRenderVolumetricFog,
	bool bUseHalfResLocalFogVolume);

void RenderLocalFogVolume(
	const FScene* Scene,
	TArray<FViewInfo>& Views,
	const FSceneViewFamily& SceneViewFamily,
	FRDGBuilder& GraphBuilder,
	const FMinimalSceneTextures& SceneTextures,
	FRDGTextureRef LightShaftOcclusionTexture);

void RenderLocalFogVolumeMobile(
	FRHICommandList& RHICmdList, 
	const FViewInfo& View,
	const TRDGUniformBufferBinding<FSceneUniformParameters>& SceneUniformBuffer);
void RenderLocalFogVolumeHalfResMobile(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View);

/**
 * Draws LocalFogVolume.Tiles for the view, which must have local fog volumes on the GPU: an R8_UINT texture of the scene textures'
 * extent, see LocalFogVolumeVisualization.h. Deferred shading only.
 */
FRDGTextureRef RenderLocalFogVolumeTiles(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FMinimalSceneTextures& SceneTextures);

