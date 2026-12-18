// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "LightSceneProxyDesc.h"

/** The UDirectionalLightComponent values FDirectionalLightSceneProxy is built from. */
struct FDirectionalLightSceneProxyDesc : public FLightSceneProxyDesc
{
	typedef FLightSceneProxyDesc Super;

	FDirectionalLightSceneProxyDesc() = default;
	virtual ~FDirectionalLightSceneProxyDesc() = default;

	TEnumAsByte<EComponentMobility::Type> Mobility = EComponentMobility::Movable;

	uint8 bEnableLightShaftOcclusion : 1 = false;
	uint8 bUseInsetShadowsForMovableObjects : 1 = false;
	uint8 bPerPixelAtmosphereTransmittance : 1 = false;
	uint8 bCastShadowsOnClouds : 1 = false;
	uint8 bCastShadowsOnAtmosphere : 1 = false;
	uint8 bCastCloudShadows : 1 = false;
	uint8 bCastModulatedShadows : 1 = false;

	float ShadowCascadeBiasDistribution = 1.0f;
	float OcclusionMaskDarkness = 0.0f;
	float OcclusionDepthRange = 0.0f;
	FVector LightShaftOverrideDirection = FVector::ZeroVector;
	float DynamicShadowDistanceMovableLight = 0.0f;
	float DynamicShadowDistanceStationaryLight = 0.0f;
	int32 DynamicShadowCascades = 0;
	float CascadeDistributionExponent = 0.0f;
	float CascadeTransitionFraction = 0.0f;
	float ShadowDistanceFadeoutFraction = 0.0f;
	int32 FarShadowCascadeCount = 0;
	float FarShadowDistance = 0.0f;
	float DistanceFieldShadowDistance = 0.0f;
	int32 ForwardShadingPriority = 0;
	float LightSourceAngle = 0.0f;
	float LightSourceSoftAngle = 0.0f;
	float ShadowSourceAngleFactor = 1.0f;
	float TraceDistance = 0.0f;
	float CloudShadowStrength = 0.0f;
	float CloudShadowOnAtmosphereStrength = 0.0f;
	float CloudShadowOnSurfaceStrength = 0.0f;
	float CloudShadowDepthBias = 0.0f;
	float CloudShadowExtent = 0.0f;
	float CloudShadowMapResolutionScale = 1.0f;
	float CloudShadowRaySampleCountScale = 1.0f;
	FLinearColor CloudScatteredLuminanceScale = FLinearColor::White;
	FColor ModulatedShadowColor = FColor(EForceInit::ForceInitToZero);
	float ShadowAmount = 1.0f;
};

namespace UE::Lights
{
	/** CSM radius for the light's mobility; shared by the editor's property gating and the scene proxy. */
	ENGINE_API float ComputeWholeSceneDynamicShadowRadius(EComponentMobility::Type Mobility, float DynamicShadowDistanceMovableLight, float DynamicShadowDistanceStationaryLight);
}
