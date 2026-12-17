// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Lights/DirectionalLightSceneProxy.h"
#include "Components/DirectionalLightComponent.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Math/InverseRotationMatrix.h"
#include "RenderUtils.h"
#include "SkyAtmosphereRendering.h"

static float GMaxCSMRadiusToAllowPerObjectShadows = 8000;
static FAutoConsoleVariableRef CVarMaxCSMRadiusToAllowPerObjectShadows(
	TEXT("r.MaxCSMRadiusToAllowPerObjectShadows"),
	GMaxCSMRadiusToAllowPerObjectShadows,
	TEXT("Only stationary lights with a CSM radius smaller than this will create per object shadows for dynamic objects.")
	);

static TAutoConsoleVariable<float> CVarPerObjectCastDistanceRadiusScale(
	TEXT("r.Shadow.PerObjectCastDistanceRadiusScale"),
	8.0f,
	TEXT("PerObjectCastDistanceRadiusScale The scale factor multiplied with the radius of the object to calculate the maximum distance a per-object directional shadow can reach. This will only take effect after a certain (large) radius. Default is 8 times the object radius."),
	ECVF_RenderThreadSafe
	);
static TAutoConsoleVariable<float> CVarPerObjectCastDistanceMin(
	TEXT("r.Shadow.PerObjectCastDistanceMin"),
	(float)UE_FLOAT_HUGE_DISTANCE / 32.0f,
	TEXT("Minimum cast distance for Per-Object shadows, i.e., CastDistDance = Max(r.Shadow.PerObjectCastDistanceRadiusScale * object-radius, r.Shadow.PerObjectCastDistanceMin).\n")
	TEXT("  Default: UE_FLOAT_HUGE_DISTANCE / 32.0f"),
	ECVF_RenderThreadSafe
	);

FDirectionalLightSceneProxy::FDirectionalLightSceneProxy(const UDirectionalLightComponent* Component) :
	FLightSceneProxy(Component),
	ShadowCascadeBiasDistribution(Component->ShadowCascadeBiasDistribution),
	bEnableLightShaftOcclusion(Component->bEnableLightShaftOcclusion),
	bUseInsetShadowsForMovableObjects(Component->bUseInsetShadowsForMovableObjects),
	OcclusionMaskDarkness(Component->OcclusionMaskDarkness),
	OcclusionDepthRange(Component->OcclusionDepthRange),
	LightShaftOverrideDirection(Component->LightShaftOverrideDirection),
	bPerPixelTransmittanceEnabled(Component->bPerPixelAtmosphereTransmittance),
	DynamicShadowCascades(Component->DynamicShadowCascades > 0 ? Component->DynamicShadowCascades : 0),
	CascadeDistributionExponent(Component->CascadeDistributionExponent),
	CascadeTransitionFraction(Component->CascadeTransitionFraction),
	ShadowDistanceFadeoutFraction(Component->ShadowDistanceFadeoutFraction),
	DistanceFieldShadowDistance(Component->bUseRayTracedDistanceFieldShadows ? Component->DistanceFieldShadowDistance : 0),
	ForwardShadingPriority(Component->ForwardShadingPriority),
	LightSourceAngle(Component->LightSourceAngle),
	LightSourceSoftAngle(Component->LightSourceSoftAngle),
	ShadowSourceAngleFactor(Component->ShadowSourceAngleFactor),
	TraceDistance(FMath::Clamp(Component->TraceDistance, 1000.0f, 1000000.0f)),
	bCastShadowsOnClouds(Component->bCastShadowsOnClouds),
	bCastShadowsOnAtmosphere(Component->bCastShadowsOnAtmosphere),
	bCastCloudShadows(Component->bCastCloudShadows),
	CloudShadowExtent(Component->CloudShadowExtent),
	CloudShadowStrength(Component->CloudShadowStrength),
	CloudShadowOnAtmosphereStrength(Component->CloudShadowOnAtmosphereStrength),
	CloudShadowOnSurfaceStrength(Component->CloudShadowOnSurfaceStrength),
	CloudShadowDepthBias(Component->CloudShadowDepthBias),
	CloudShadowMapResolutionScale(Component->CloudShadowMapResolutionScale),
	CloudShadowRaySampleCountScale(Component->CloudShadowRaySampleCountScale),
	CloudScatteredLuminanceScale(Component->CloudScatteredLuminanceScale),
	bPerPixelAtmosphereTransmittance(Component->bPerPixelAtmosphereTransmittance)
{
	LightShaftOverrideDirection.Normalize();

	WholeSceneDynamicShadowRadius = UE::Lights::ComputeWholeSceneDynamicShadowRadius(Component->Mobility, Component->DynamicShadowDistanceMovableLight, Component->DynamicShadowDistanceStationaryLight);

	const float FarCascadeSize = Component->FarShadowDistance - WholeSceneDynamicShadowRadius;

	// 100 is just some number to avoid cascades of 0 size, the user still can still create many tiny cascades (very inefficient)
	if (Component->FarShadowCascadeCount && FarCascadeSize > 100.0f)
	{
		FarShadowDistance = Component->FarShadowDistance;
		FarShadowCascadeCount = Component->FarShadowCascadeCount;
	}

	{
		const FSceneInterface* Scene = Component->GetScene();
		if (Scene && IsMobilePlatform(Scene->GetShaderPlatform()))
		{
			// mobile uses whole-scene CSM for dynamic objects whenever modulated shadows are disabled
			bUseWholeSceneCSMForMovableObjects = Component->Mobility == EComponentMobility::Stationary && !Component->bCastModulatedShadows;
		}
		else
		{
			// ensure bUseWholeSceneCSMForMovableObjects is only be used with the forward renderer.
			const bool bUsingDeferredRenderer = Scene == nullptr ? true : Scene->GetShadingPath() == EShadingPath::Deferred;
			bUseWholeSceneCSMForMovableObjects = Component->Mobility == EComponentMobility::Stationary && !Component->bUseInsetShadowsForMovableObjects && !bUsingDeferredRenderer;
		}
		// Modulated shadow is only supported on mobile forward
		bCastModulatedShadows = Component->bCastModulatedShadows && (Scene == nullptr || !IsMobileDeferredShadingEnabled(Scene->GetShaderPlatform()));
	}

	ModulatedShadowColor = FLinearColor(Component->ModulatedShadowColor);
	ShadowAmount = Component->ShadowAmount;
}

FLinearColor FDirectionalLightSceneProxy::GetOuterSpaceLuminance() const
{
	return FSkyAtmosphereSceneExtension::GetAtmosphereSunState(GetLightSceneInfo()).SunDiscOuterSpaceLuminance;
}

FLinearColor FDirectionalLightSceneProxy::GetAtmosphereTransmittanceTowardSun() const
{
	return FSkyAtmosphereSceneExtension::GetAtmosphereSunState(GetLightSceneInfo()).TransmittanceTowardSun;
}

void FDirectionalLightSceneProxy::GetLightShaderParameters(FLightRenderParameters& LightParameters, uint32 Flags) const
{
	LightParameters.WorldPosition = FVector::ZeroVector;
	LightParameters.InvRadius = 0.0f;
	LightParameters.FalloffExponent = 0.0f;

	LightParameters.Color = GetSunIlluminanceAccountingForSkyAtmospherePerPixelTransmittance();

	LightParameters.Direction = (FVector3f)-GetDirection();
	LightParameters.Tangent = (FVector3f)-GetDirection();

	LightParameters.SpotAngles = FVector2f::ZeroVector;
	LightParameters.SpecularScale = FMath::Clamp(SpecularScale, 0.f, 1.f);
	LightParameters.DiffuseScale = FMath::Clamp(DiffuseScale, 0.f, 1.f);
	LightParameters.SourceRadius = FMath::Sin(0.5f * FMath::DegreesToRadians(LightSourceAngle));
	LightParameters.SoftSourceRadius = FMath::Sin(0.5f * FMath::DegreesToRadians(LightSourceSoftAngle));
	LightParameters.SourceLength = 0.0f;
	LightParameters.RectLightBarnCosAngle = 0.0f;
	LightParameters.RectLightBarnLength = -2.0f;
	LightParameters.RectLightAtlasUVOffset = FVector2f::ZeroVector;
	LightParameters.RectLightAtlasUVScale = FVector2f::ZeroVector;
	LightParameters.RectLightAtlasMaxLevel = FLightRenderParameters::GetRectLightAtlasInvalidMIPLevel();
	LightParameters.IESAtlasIndex = INDEX_NONE;
	LightParameters.LightFunctionAtlasLightIndex = GetLightFunctionAtlasLightIndex();
	LightParameters.bAffectsTranslucentLighting = AffectsTranslucentLighting() ? 1 : 0;
	LightParameters.InverseExposureBlend = 0.0f;
}

FVector FDirectionalLightSceneProxy::GetLightPositionForLightShafts(FVector ViewOrigin) const
{
	const FVector EffectiveDirection = LightShaftOverrideDirection.SizeSquared() > 0 ? LightShaftOverrideDirection : GetDirection();
	return ViewOrigin - EffectiveDirection * WORLD_MAX;
}

bool FDirectionalLightSceneProxy::ShouldCreatePerObjectShadowsForDynamicObjects() const
{
	return FLightSceneProxy::ShouldCreatePerObjectShadowsForDynamicObjects()
		// Only create per-object shadows for dynamic objects if the CSM range is under some threshold
		// When the CSM range is very small, CSM is just being used to provide high resolution / animating shadows near the player,
		// But dynamic objects outside the CSM range would not have a shadow (or ones inside the range that cast a shadow out of the CSM area of influence).
		&& WholeSceneDynamicShadowRadius < GMaxCSMRadiusToAllowPerObjectShadows
		&& bUseInsetShadowsForMovableObjects && !bUseWholeSceneCSMForMovableObjects;
}

bool FDirectionalLightSceneProxy::GetPerObjectProjectedShadowInitializer(const FBoxSphereBounds& SubjectBounds, FPerObjectProjectedShadowInitializer& OutInitializer) const
{
	OutInitializer.PreShadowTranslation = -SubjectBounds.Origin;
	OutInitializer.WorldToLight = FInverseRotationMatrix(FVector(WorldToLight.M[0][0], WorldToLight.M[1][0], WorldToLight.M[2][0]).GetSafeNormal().Rotation());
	OutInitializer.Scales = FVector2D(1.0f / SubjectBounds.SphereRadius, 1.0f / SubjectBounds.SphereRadius);
	OutInitializer.SubjectBounds = FBoxSphereBounds(FVector::ZeroVector, SubjectBounds.BoxExtent, SubjectBounds.SphereRadius);
	OutInitializer.WAxis = FVector4(0, 0, 0, 1);
	OutInitializer.MinLightW = -UE_OLD_HALF_WORLD_MAX;
	// Reduce casting distance on a directional light
	// This is necessary to improve floating point precision in several places, especially when deriving frustum verts from InvReceiverMatrix
	// This takes the object size into account to ensure that large objects get an extended distance
	OutInitializer.MaxDistanceToCastInLightW = FMath::Clamp(SubjectBounds.SphereRadius * CVarPerObjectCastDistanceRadiusScale.GetValueOnRenderThread(), CVarPerObjectCastDistanceMin.GetValueOnRenderThread(), (float)WORLD_MAX);

	return true;
}
