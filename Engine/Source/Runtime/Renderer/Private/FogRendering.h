// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	FogRendering.h: 
=============================================================================*/

#pragma once

#include "ShaderParameterMacros.h"
#include "RenderGraphFwd.h"
#include "SceneCore.h"
#include "ScenePrivateBase.h"
#include "SceneExtensions.h"
#include "SceneUniformBuffer.h"
#include "Containers/SparseArray.h"
#include "RHIResources.h"
#include "StateStream/ExponentialHeightFogStateStream.h"
#include "StateStream/StateStreamTypes.h"
#include "ViewUniformShaderConstants.h"

class FSceneViewFamily;
class FScene;
class FFogSeparateCompositionViewResources;
class FLightSceneInfo;
class FRHICommandList;
class FSceneTextureUniformParameters;
class FViewInfo;
class FVirtualShadowMapArray;
struct FMinimalSceneTextures;
struct FRDGTextureDesc;
struct FSceneTextures;
struct FVolumetricFogIntegrationParameterData;
struct FSceneWithoutWaterTextures;

/** The properties of a exponential height fog layer which are used for rendering. */
class FExponentialHeightFogSceneInfo
{
public:

	struct FExponentialHeightFogSceneData
	{
		float Height;
		float Density;
		float HeightFalloff;
	};

	/** Number of supported individual fog settings on this ExponentialHeightFog */
	static constexpr int NumFogs = 2;

	FExponentialHeightFogSceneData FogData[NumFogs];
	float FogMaxOpacity;
	float StartDistance;
	float EndDistance;
	float FogCutoffDistance;
	FLinearColor FogColor;
	float DirectionalInscatteringExponent; 
	float DirectionalInscatteringStartDistance;
	FLinearColor DirectionalInscatteringColor;
	/** The cubemap's texture reference, null without a cubemap. The scene extension holds it. */
	FRHITexture* InscatteringColorCubemap;
	int32 InscatteringColorCubemapNumMips;
	float SkyLightCaptureAffectsHeightFogRoughness;
	float SkyLightCaptureAffectsHeightFogStrength;
	float InscatteringColorCubemapAngle;
	float FullyDirectionalInscatteringColorDistance;
	float NonDirectionalInscatteringColorDistance;

	bool bEnableVolumetricFog;
	float VolumetricFogScatteringDistribution;
	FLinearColor VolumetricFogAlbedo;
	FLinearColor VolumetricFogEmissive;
	float VolumetricFogExtinctionScale;
	float VolumetricFogDistance;
	float VolumetricFogStaticLightingScatteringIntensity;
	bool bOverrideLightColorsWithFogInscatteringColors;
	bool bHoldout;
	bool bRenderInMainPass;
	bool bVisibleInReflectionCaptures;
	bool bVisibleInRealTimeSkyCaptures;
	bool bVisibleInReflections;
	float VolumetricFogStartDistance;
	float VolumetricFogNearFadeInDistance;

	bool bEnableFSSS;
	float FSSSSceneColorScatteringAmountScale;
	float FSSSSceneColorScatteringAmountPower;
	float FSSSSpreadScale;
	float FSSSBlurControl;

	FLinearColor SkyAtmosphereAmbientContributionColorScale;

	/** Derives the rendered values from the component's settings. */
	FExponentialHeightFogSceneInfo(const UE::StateStream::ExponentialHeightFog::FParametersComponent& Parameters, float Height, FRHITexture* InCubemap, int32 InCubemapNumMips);
};

/** Each entity binds its index in FHeightFogSceneExtension::RegisteredFogs. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::ExponentialHeightFog::FEntity, int32);

/** The exponential height fogs of a scene: every fog entity, and the fogs rendered this frame, in their order. */
class FHeightFogSceneExtension final : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FHeightFogSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	//~ Begin ISceneExtension interface
	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/** Applies the height fog state stream's adds, removals and updates, then rebuilds the rendered fogs. Called by FScene::Update. */
	void UpdateSceneHeightFogs();

	bool HasAny() const
	{
		return RenderedFogs.Num() > 0;
	}

	const TArray<FExponentialHeightFogSceneInfo>& GetRenderedFogs() const
	{
		return RenderedFogs;
	}

#if WITH_DEV_AUTOMATION_TESTS
	/** The state stream entity index of each rendered fog, in render order. */
	TArray<int32> GetRenderedEntityIndices() const
	{
		TArray<int32> EntityIndices;
		EntityIndices.SetNumUninitialized(RenderedFogs.Num());
		for (const FRegisteredFog& Fog : RegisteredFogs)
		{
			if (Fog.RenderedIndex != INDEX_NONE)
			{
				EntityIndices[Fog.RenderedIndex] = Fog.EntityIndex;
			}
		}
		return EntityIndices;
	}
#endif

	/** The fog used for rendering, nullptr when the scene has no fog. */
	const FExponentialHeightFogSceneInfo* GetPrimary() const
	{
		return RenderedFogs.Num() > 0 ? &RenderedFogs[0] : nullptr;
	}

	bool IsHiddenInRealTimeSkyCaptures() const
	{
		const FExponentialHeightFogSceneInfo* PrimaryFog = GetPrimary();
		return PrimaryFog && !PrimaryFog->bVisibleInRealTimeSkyCaptures;
	}

	bool IsVolumetricEnabled() const
	{
		const FExponentialHeightFogSceneInfo* PrimaryFog = GetPrimary();
		return PrimaryFog && PrimaryFog->bEnableVolumetricFog && PrimaryFog->VolumetricFogDistance > 0;
	}

	/** True when the deferred height fog pass runs, i.e. the scene has fog and forward shading is disabled. */
	bool ShouldRender() const;

	bool ShouldRenderScreenSpaceScattering() const;

	void ApplyWorldOffset(const FVector& InOffset);

	SIZE_T GetAllocatedSize() const
	{
		return RegisteredFogs.GetAllocatedSize() + RenderedFogs.GetAllocatedSize();
	}

private:
	struct FRegisteredFog
	{
		UE::StateStream::ExponentialHeightFog::FParametersComponent Parameters;
		double Height = 0.0;
		/** The cubemap's texture reference, or the black cubemap for one whose reference is not initialized; null without a cubemap. */
		FTextureRHIRef Cubemap;
		int32 CubemapNumMips = 0;
		int32 EntityIndex = INDEX_NONE;
		int32 RenderedIndex = INDEX_NONE;
		/** Creation order: orders the fogs that start being rendered in the same update. */
		uint64 Serial = 0;
		/** Order of the rendered fogs: taken from NextRenderOrder each time the fog starts being rendered, as the scene used to add it last. */
		uint64 RenderOrder = 0;
		/** Created or changed since the rendered fogs were last rebuilt. */
		bool bUpdated = false;
	};

	static FExponentialHeightFogSceneInfo MakeSceneInfo(const FRegisteredFog& Fog);
	void SetCubemap(FRegisteredFog& Fog, const UE::StateStream::ExponentialHeightFog::FCubemapComponent& Cubemap);
	/** Rebuilds RenderedFogs. True when a rendered fog was added, removed or changed. */
	bool UpdateRenderedFogs(bool bRemovedRendered);

	/** Every fog entity, rendered or below the thresholds. Indexed by the scene data id bound to the entity. */
	TSparseArray<FRegisteredFog> RegisteredFogs;
	uint64 NextRenderOrder = 0;
	/** The fogs passing the density and opacity thresholds, by render order: the first is the primary. */
	TArray<FExponentialHeightFogSceneInfo> RenderedFogs;
};

class FHeightFogSceneRenderer final : public ISceneExtensionRenderer
{
	DECLARE_SCENE_EXTENSION_RENDERER(FHeightFogSceneRenderer, FHeightFogSceneExtension);

public:
	explicit FHeightFogSceneRenderer(FSceneRendererBase& InSceneRenderer);

	/** Initialized the fog constants for each view. */
	void InitFogConstants();

	void RenderFog(
		FRDGBuilder& GraphBuilder,
		const FMinimalSceneTextures& SceneTextures,
		FRDGTextureRef LightShaftOcclusionTexture,
		bool bFogComposeLocalFogVolumes);

	void RenderFogSeparateCompositionTextures(
		FRDGBuilder& GraphBuilder,
		FSceneTextures& SceneTextures,
		TArray<FFogSeparateCompositionViewResources>& FogSeparateCompositionViewResources,
		FRDGTextureRef LightShaftOcclusionTexture,
		bool bFogComposeLocalFogVolumes,
		const bool bRenderSkyAtmosphereInLayer);

	void RenderFogScreenSpaceScatteringMipChain(
		FRDGBuilder& GraphBuilder,
		FSceneTextures& SceneTextures,
		TArray<FFogSeparateCompositionViewResources>& FogSeparateCompositionViewResources);

	void RenderUnderWaterFog(
		FRDGBuilder& GraphBuilder,
		const FSceneWithoutWaterTextures& SceneWithoutWaterTextures,
		TRDGUniformBufferRef<FSceneTextureUniformParameters> SceneTexturesWithDepth);

	/** Renders the atmospheric and height fog */
	void RenderFog(FRHICommandList& RHICmdList, const FViewInfo& View, const TRDGUniformBufferBinding<FSceneUniformParameters>& SceneUniformBuffer);

	virtual void PreVisibilityTasks(FRDGBuilder& GraphBuilder) override;

	void SetupVolumetricFog();

	void ComputeVolumetricFog(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		const FVisibleLightInfoArray& VisibleLightInfos,
		const FVirtualShadowMapArray& VirtualShadowMapArray,
		bool bAnyViewHasGIMethodSupportingDFAO);

	void SetShouldRenderMobileVolumetricFog(bool bInShouldRenderMobileVolumetricFog)
	{
		bShouldRenderMobileVolumetricFog = bInShouldRenderMobileVolumetricFog;
	}

	bool ShouldRenderMobileVolumetricFog() const
	{
		return bShouldRenderMobileVolumetricFog;
	}

	/** Valid from PreVisibilityTasks on. */
	bool ShouldRenderVolumetric() const
	{
		return bShouldRenderVolumetric;
	}

private:
	void VoxelizeFogVolumePrimitives(
		FRDGBuilder& GraphBuilder,
		const FViewInfo& View,
		const FVolumetricFogIntegrationParameterData& IntegrationData,
		FIntVector VolumetricFogGridSize,
		FVector GridZParams,
		float VolumetricFogDistance,
		bool bVoxelizeEmissive);

	void RenderLightFunctionForVolumetricFog(
		FRDGBuilder& GraphBuilder,
		FViewInfo& View,
		const FSceneTextures& SceneTextures,
		FIntVector VolumetricFogGridSize,
		float VolumetricFogMaxDistance,
		FLightSceneInfo* DirectionalLightSceneInfo,
		FMatrix44f& OutLightFunctionTranslatedWorldToShadow,
		FRDGTexture*& OutLightFunctionTexture);

	void RenderLocalLightsForVolumetricFog(
		FRDGBuilder& GraphBuilder,
		FViewInfo& View, int32 ViewIndex,
		bool bUseTemporalReprojection,
		const struct FVolumetricFogIntegrationParameterData& IntegrationData,
		const FExponentialHeightFogSceneInfo& FogInfo,
		FIntVector VolumetricFogGridSize,
		FVector GridZParams,
		const FRDGTextureDesc& VolumeDesc,
		FRDGTextureRef ConservativeDepthTexture,
		TConstArrayView<const FLightSceneInfo*> LightsToInject,
		TConstArrayView<const FLightSceneInfo*> RayTracedLightsToInject,
		const FVisibleLightInfoArray& VisibleLightInfos,
		const FVirtualShadowMapArray& VirtualShadowMapArray,
		FRDGTexture*& OutLocalShadowedLightScattering);

	bool bShouldRenderMobileVolumetricFog = false;
	bool bShouldRenderVolumetric = false;
};

BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT(FFogUniformParameters,)
	SHADER_PARAMETER(FVector4f, ExponentialFogParameters)
	SHADER_PARAMETER(FVector4f, ExponentialFogParameters2)
	SHADER_PARAMETER(FVector4f, ExponentialFogColorParameter)
	SHADER_PARAMETER(FVector4f, ExponentialFogParameters3) // FogCutoffDistance in .W, FLT_MAX when disabled
	SHADER_PARAMETER(FVector4f, SkyAtmosphereAmbientContributionColorScale) // pre-multiplied by SkyAtmosphereHeightFogContribution
	SHADER_PARAMETER(FVector4f, InscatteringLightDirection) // non negative DirectionalInscatteringStartDistance in .W
	SHADER_PARAMETER(FVector4f, DirectionalInscatteringColor)
	SHADER_PARAMETER_ARRAY(FVector4f, AtmosphereLightDirectionalInscatteringColor, [NUM_ATMOSPHERE_LIGHTS]) // DirectionalInscatteringColor plus the atmosphere light contribution to height fog
	SHADER_PARAMETER(FVector2f, SinCosInscatteringColorCubemapRotation)
	SHADER_PARAMETER(FVector3f, FogInscatteringTextureParameters)
	SHADER_PARAMETER(float, SkyLightCaptureAffectsHeightFogStrength) // When >0 and r.SupportsSkyLightCaptureAffectsHeightFogInScattering>0, uses FogInscatteringColorCubemap to sample the skylight at some roughness.
	SHADER_PARAMETER(float, SkyLightCaptureAffectsHeightFogRoughness)
	SHADER_PARAMETER(float, SkyLightCaptureAffectsHeightFogMipCount)
	SHADER_PARAMETER(float, EndDistance)
	SHADER_PARAMETER(float, EndDistanceSqr) // FLT_MAX when EndDistance is disabled
	SHADER_PARAMETER(float, ApplyVolumetricFog)
	SHADER_PARAMETER(float, VolumetricFogStartDistance)
	SHADER_PARAMETER(float, VolumetricFogNearFadeInDistanceInv)
	SHADER_PARAMETER(FVector3f, VolumetricFogAlbedo)
	SHADER_PARAMETER(float, VolumetricFogPhaseG)
	SHADER_PARAMETER(float, EnableFSSS)
	SHADER_PARAMETER(float, FSSSSceneColorScatteringAmountScale)
	SHADER_PARAMETER(float, FSSSSceneColorScatteringAmountPower)
	SHADER_PARAMETER(float, FSSSSpreadScale)
	SHADER_PARAMETER(float, FSSSBlurControl)
	SHADER_PARAMETER_TEXTURE(TextureCube, FogInscatteringColorCubemap)
	SHADER_PARAMETER_SAMPLER(SamplerState, FogInscatteringColorSampler)
	SHADER_PARAMETER_RDG_TEXTURE(Texture3D, IntegratedLightScattering)
	SHADER_PARAMETER_SAMPLER(SamplerState, IntegratedLightScatteringSampler)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

extern void SetupFogUniformParameters(FRDGBuilder& GraphBuilder, const FViewInfo& View, FFogUniformParameters& OutParameters, bool bForRealtimeSkyCapture = false);
TRDGUniformBufferRef<FFogUniformParameters> CreateFogUniformBuffer(FRDGBuilder& GraphBuilder, const FViewInfo& View);

/** True when the family's renderer scene renders a height fog. Render thread. */
bool HasAnyExponentialHeightFog(const FSceneViewFamily& Family);

extern bool ShouldRenderFog(const FSceneViewFamily& Family);

extern float GetViewFogCommonStartDistance(const FViewInfo& View, bool bShouldRenderVolumetricFog, bool bShouldRenderLocalFogVolumes);
extern float GetFogDefaultStartDistance();

extern void RenderFogOnClouds(
	FRDGBuilder& GraphBuilder,
	const FScene* Scene,
	const FViewInfo& View,
	FRDGTextureRef SrcCloudDepth,
	FRDGTextureRef SrcCloudView,
	FRDGTextureRef DstCloudView,
	const bool bShouldRenderVolumetricFog,
	const bool bUseVolumetricRenderTarget);