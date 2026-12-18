// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LightSceneProxyDesc.h"
#include "Engine/Level.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Engine/TextureLightProfile.h"
#include "Components/LightComponent.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxyDependencies.h"
#include "UObject/Package.h"

void FLightSceneProxyDesc::Serialize(FArchive& Ar)
{
	FArchive_Serialize_BitfieldBool(Ar, bContactShadowLengthInWS);
	FArchive_Serialize_BitfieldBool(Ar, bMovable);
	FArchive_Serialize_BitfieldBool(Ar, bStaticLighting);
	FArchive_Serialize_BitfieldBool(Ar, bStaticShadowing);
	FArchive_Serialize_BitfieldBool(Ar, bCastDynamicShadow);
	FArchive_Serialize_BitfieldBool(Ar, bCastStaticShadow);
	FArchive_Serialize_BitfieldBool(Ar, bCastTranslucentShadows);
	FArchive_Serialize_BitfieldBool(Ar, bTransmission);
	FArchive_Serialize_BitfieldBool(Ar, bCastVolumetricShadow);
	FArchive_Serialize_BitfieldBool(Ar, bCastHairStrandsDeepShadow);
	FArchive_Serialize_BitfieldBool(Ar, bCastShadowsFromCinematicObjectsOnly);
	FArchive_Serialize_BitfieldBool(Ar, bForceCachedShadowsForMovablePrimitives);
	FArchive_Serialize_BitfieldBool(Ar, bAffectReflection);
	FArchive_Serialize_BitfieldBool(Ar, bAffectGlobalIllumination);
	FArchive_Serialize_BitfieldBool(Ar, bAffectTranslucentLighting);
	FArchive_Serialize_BitfieldBool(Ar, bUsedAsAtmosphereSunLight);
	FArchive_Serialize_BitfieldBool(Ar, bUseRayTracedDistanceFieldShadows);
	FArchive_Serialize_BitfieldBool(Ar, bAllowMegaLights);
	FArchive_Serialize_BitfieldBool(Ar, bIsPrecomputedLightingValid);
	FArchive_Serialize_BitfieldBool(Ar, bEnableLightShaftBloom);
	Ar << Color;
	Ar << IndirectLightingScale;
	Ar << VolumetricScatteringIntensity;
	Ar << RayEndBias;
	Ar << ShadowResolutionScale;
	Ar << ShadowBias;
	Ar << ShadowSlopeBias;
	Ar << ShadowSharpen;
	Ar << ContactShadowLength;
	Ar << ContactShadowCastingIntensity;
	Ar << ContactShadowNonCastingIntensity;
	Ar << SpecularScale;
	Ar << DiffuseScale;
	Ar << LightGuid;
	Ar << MapBuildDataShadowMapChannel;
	Ar << PreviewShadowMapChannel;
	Ar << RayStartOffsetDepthScale;
	Ar << LightFunctionScale;
	Ar << LightFunctionFadeDistance;
	Ar << LightFunctionDisabledBrightness;
	Ar << LightFunctionMaterial;
	Ar << IESTexture;
	Ar << CastRaytracedShadow;
	Ar << LightRenderingQuality;
	Ar << BloomScale;
	Ar << BloomThreshold;
	Ar << BloomMaxBrightness;
	Ar << BloomTint;
	Ar << MegaLightsShadowMethod;
	Ar << AtmosphereSunLightIndex;
	Ar << AtmosphereSunDiskColorScale;
	Ar << LightType;
	Ar << LightingChannelMask;
	Ar << ViewLightingChannelMask;
	Ar << ComponentName;
	Ar << LevelName;
	Ar << SamplesPerPixel;
	Ar << DeepShadowLayerDistribution;
}

void FLightSceneProxyDesc::ResolveRenderInputs()
{
	// Every field is written: a long-lived desc (Mass, FastGeo) may hold values resolved against another component.
	StatId = LightComponent ? LightComponent->GetStatID(true) : TStatId();
	StaticShadowDepthMap = LightComponent ? LightComponent->GetStaticShadowDepthMap() : nullptr;
	LightFunctionMaterialHandle = UE::Lights::GetLightFunctionRenderHandle(LightFunctionMaterial, LightRenderingQuality);
	IESTextureHandle = FLightProfileRenderHandle::FromLightProfile(IESTexture.Get());
}

FMaterialRenderHandle UE::Lights::GetLightFunctionRenderHandle(const UMaterialInterface* Material, ELightRenderingQuality Quality)
{
	// Concurrent: FastGeo builds proxies off the game thread.
	if (Quality != ELightRenderingQuality::High || !Material || Material->GetMaterial_Concurrent()->MaterialDomain != MD_LightFunction)
	{
		return FMaterialRenderHandle();
	}
	// Cached for the proxy's lifetime with no dependent to refresh: a proxy-less material instance materializes instead of handing out its parent's proxy.
	UE::MaterialInstance::FScopedRenderProxyDependent DependencyScope(UE::MaterialInstance::ForceMaterializeRenderProxies);
	return FMaterialRenderHandle::FromRenderProxy(Material->GetRenderProxy());
}