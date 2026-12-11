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
#include "ViewUniformShaderConstants.h"

class FSceneViewFamily;
class FScene;
class FFogSeparateCompositionViewResources;
class FLightSceneInfo;
class FRHICommandList;
class FSceneTextureUniformParameters;
class FViewInfo;
class FVirtualShadowMapArray;
struct FExponentialHeightFogDynamicState;
struct FMinimalSceneTextures;
struct FRDGTextureDesc;
struct FSceneTextures;
struct FVolumetricFogIntegrationParameterData;
struct FSceneWithoutWaterTextures;

class FHeightFogSceneExtension final : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FHeightFogSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	virtual ISceneExtensionRenderer* CreateRenderer(FSceneRendererBase& InSceneRenderer, const FEngineShowFlags& EngineShowFlags) override;

	void Add(uint64 Id, const FExponentialHeightFogDynamicState& State);
	void Remove(uint64 Id);

	bool HasAny() const
	{
		return ExponentialFogs.Num() > 0;
	}

	const TArray<FExponentialHeightFogSceneInfo>& GetFogs() const
	{
		return ExponentialFogs;
	}

	/** The fog used for rendering, nullptr when the scene has no fog. */
	const FExponentialHeightFogSceneInfo* GetPrimary() const
	{
		return ExponentialFogs.Num() > 0 ? &ExponentialFogs[0] : nullptr;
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
		return ExponentialFogs.GetAllocatedSize();
	}

private:
	/** The exponential fog components in the scene. */
	TArray<FExponentialHeightFogSceneInfo> ExponentialFogs;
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