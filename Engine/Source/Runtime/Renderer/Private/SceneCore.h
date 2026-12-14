// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SceneCore.h: Core scene definitions.
=============================================================================*/

#pragma once

#include "HAL/Platform.h"
#include "Math/Color.h"
#include "RHIFwd.h"
#include "ScenePrivateBase.h"

class FLightSceneInfo;
class FPrimitiveSceneInfo;
class FScene;
namespace UE::StateStream::ExponentialHeightFog { struct FParametersComponent; }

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

	uint64 Id;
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
	FExponentialHeightFogSceneInfo(uint64 InId, const UE::StateStream::ExponentialHeightFog::FParametersComponent& Parameters, float Height, FRHITexture* InCubemap, int32 InCubemapNumMips);
};

/** Returns true if the indirect lighting cache can be used at all. */
extern bool IsIndirectLightingCacheAllowed(ERHIFeatureLevel::Type InFeatureLevel);

/** Returns true if the indirect lighting cache can use the volume texture atlas on this feature level. */
extern bool CanIndirectLightingCacheUseVolumeTexture(ERHIFeatureLevel::Type InFeatureLevel);
