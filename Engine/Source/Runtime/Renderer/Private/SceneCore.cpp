// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SceneCore.cpp: Core scene implementation.
=============================================================================*/

#include "SceneCore.h"
#include "SceneInterface.h"
#include "PrimitiveDrawingUtils.h"
#include "Misc/ConfigCacheIni.h"
#include "DepthRendering.h"
#include "SceneHitProxyRendering.h"
#include "VelocityRendering.h"
#include "BasePassRendering.h"
#include "MobileBasePassRendering.h"
#include "RendererModule.h"
#include "ScenePrivate.h"
#include "MaterialShared.h"
#include "StateStream/ExponentialHeightFogStateStream.h"
#include "HAL/LowLevelMemTracker.h"

int32 GUnbuiltPreviewShadowsInGame = 1;
FAutoConsoleVariableRef CVarUnbuiltPreviewShadowsInGame(
	TEXT("r.Shadow.UnbuiltPreviewInGame"),
	GUnbuiltPreviewShadowsInGame,
	TEXT("Whether to render unbuilt preview shadows in game.  When enabled and lighting is not built, expensive preview shadows will be rendered in game.  When disabled, lighting in game and editor won't match which can appear to be a bug."),
	ECVF_Scalability | ECVF_RenderThreadSafe
	);

// Mobile deferred shades opaque in the deferred pass, but translucency is forward shaded, so cached translucency commands bake the light dependent shaders
bool MobileCachedMeshDrawCommandsDependOnForwardLights(const FStaticShaderPlatform Platform)
{
	return !IsMobileDeferredShadingEnabled(Platform)
		|| EnumHasAnyFlags(FPassProcessorManager::GetPassFlags(EShadingPath::Mobile, EMeshPass::TranslucencyStandard), EMeshPassFlags::CachedMeshCommands);
}

// Only forward opaque picks the local light permutation per primitive
bool MobileRequiresStaticMeshUpdateOnLocalLightChange(const FStaticShaderPlatform Platform)
{
	return MobileForwardEnableLocalLights(Platform) && !MobileForwardEnableParticleLights(Platform) && !IsMobileDeferredShadingEnabled(Platform);
}

FExponentialHeightFogSceneInfo::FExponentialHeightFogSceneInfo(uint64 InId, const UE::StateStream::ExponentialHeightFog::FParametersComponent& Parameters, 	float Height, FRHITexture* InCubemap, int32 InCubemapNumMips) :
	Id(InId),
	FogMaxOpacity(Parameters.FogMaxOpacity),
	StartDistance(Parameters.StartDistance),
	EndDistance(Parameters.EndDistance),
	FogCutoffDistance(Parameters.FogCutoffDistance),
	DirectionalInscatteringExponent(Parameters.DirectionalInscatteringExponent),
	DirectionalInscatteringStartDistance(Parameters.DirectionalInscatteringStartDistance),
	DirectionalInscatteringColor(Parameters.DirectionalInscatteringLuminance)
{
	FogData[0].Height = Height;
	FogData[1].Height = Height + Parameters.SecondFogHeightOffset;

	// Scale the densities back down to their real scale
	// Artists edit the densities scaled up so they aren't entering in minuscule floating point numbers
	FogData[0].Density = Parameters.FogDensity / 1000.0f;	
	FogData[0].HeightFalloff = Parameters.FogHeightFalloff / 1000.0f;
	FogData[1].Density = Parameters.SecondFogDensity / 1000.0f;
	FogData[1].HeightFalloff = Parameters.SecondFogHeightFalloff / 1000.0f;

	FogColor = InCubemap ? Parameters.InscatteringTextureTint : Parameters.FogInscatteringLuminance;
	InscatteringColorCubemap = InCubemap;
	InscatteringColorCubemapNumMips = InCubemapNumMips;
	SkyLightCaptureAffectsHeightFogRoughness = Parameters.SkyLightCaptureAffectsHeightFogRoughness;
	SkyLightCaptureAffectsHeightFogStrength = Parameters.SkyLightCaptureAffectsHeightFogStrength;
	InscatteringColorCubemapAngle = Parameters.InscatteringColorCubemapAngle * (PI / 180.f);
	FullyDirectionalInscatteringColorDistance = Parameters.FullyDirectionalInscatteringColorDistance;
	NonDirectionalInscatteringColorDistance = Parameters.NonDirectionalInscatteringColorDistance;

	bEnableVolumetricFog = Parameters.bEnableVolumetricFog;
	VolumetricFogScatteringDistribution = FMath::Clamp(Parameters.VolumetricFogScatteringDistribution, -.99f, .99f);
	VolumetricFogAlbedo = Parameters.VolumetricFogAlbedo;
	VolumetricFogEmissive = Parameters.VolumetricFogEmissive;

	// Apply a scale so artists don't have to work with tiny numbers.
	// The is only needed because emissive is by default not weighted by the height fog density distribution. 
	// When we run "HeightFog matches FVog" that is no longer needed.
	const float EmissiveUnitScale = DoesProjectSupportExpFogMatchesVolumetricFog() ? 1.0f : 1.0f / 10000.0f;
	VolumetricFogEmissive.R = FMath::Max(VolumetricFogEmissive.R * EmissiveUnitScale, 0.0f);
	VolumetricFogEmissive.G = FMath::Max(VolumetricFogEmissive.G * EmissiveUnitScale, 0.0f);
	VolumetricFogEmissive.B = FMath::Max(VolumetricFogEmissive.B * EmissiveUnitScale, 0.0f);
	VolumetricFogExtinctionScale = FMath::Max(Parameters.VolumetricFogExtinctionScale, 0.0f);
	VolumetricFogDistance = FMath::Max(Parameters.VolumetricFogStartDistance + Parameters.VolumetricFogDistance, 0.0f);
	VolumetricFogStaticLightingScatteringIntensity = FMath::Max(Parameters.VolumetricFogStaticLightingScatteringIntensity, 0.0f);
	bOverrideLightColorsWithFogInscatteringColors = Parameters.bOverrideLightColorsWithFogInscatteringColors;
	bHoldout = Parameters.bHoldout;
	bRenderInMainPass = Parameters.bRenderInMainPass;
	bVisibleInReflectionCaptures = Parameters.bVisibleInReflectionCaptures;
	bVisibleInRealTimeSkyCaptures = Parameters.bVisibleInRealTimeSkyCaptures;
	bVisibleInReflections = Parameters.bVisibleInReflections;

	VolumetricFogStartDistance = Parameters.VolumetricFogStartDistance;
	VolumetricFogNearFadeInDistance = Parameters.VolumetricFogNearFadeInDistance;

	bEnableFSSS = Parameters.bEnableFSSS;
	FSSSSceneColorScatteringAmountScale = Parameters.FSSSSceneColorScatteringAmountScale;
	FSSSSceneColorScatteringAmountPower = Parameters.FSSSSceneColorScatteringAmountPower;
	FSSSSpreadScale = Parameters.FSSSSpreadScale;
	FSSSBlurControl = Parameters.FSSSBlurControl;

	SkyAtmosphereAmbientContributionColorScale = Parameters.SkyAtmosphereAmbientContributionColorScale;
}
