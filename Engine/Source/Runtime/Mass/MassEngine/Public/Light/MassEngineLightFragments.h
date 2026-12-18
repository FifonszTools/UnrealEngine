// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Scene.h"
#include "Engine/EngineTypes.h"
#include "Math/Color.h"
#include "Mass/EntityElementTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#include "MassEngineLightFragments.generated.h"

class UMaterialInterface;
class UTexture;
class UTextureLightProfile;

namespace UE::Mass::Signals
{
	/**
	 * A light property changed that only applies when the render state is created, so it is destroyed and rebuilt.
	 * The light equivalent of ULightComponent::MarkRenderStateDirty.
	 */
	inline const FName LightRenderStateInvalidated = FName(TEXT("LightRenderStateInvalidated"));

	/**
	 * A light property changed that updates the render state in place: color, intensity, temperature, indirect lighting scale, volumetric scattering.
	 * The light equivalent of the dynamic data changes ULightComponent applies through UpdateColorAndBrightness.
	 * The consumer still rebuilds when the change flips whether the light renders at all or touches the specular or diffuse scale.
	 */
	inline const FName LightDynamicPropertyChanged = FName(TEXT("LightDynamicPropertyChanged"));
} // UE::Mass::Signals

/**
 * The local light types Mass can drive; ELightComponentType also covers directional and sky lights, which are single-instance scene features.
 */
UENUM()
enum class EMassLightType : uint8
{
	Point,
	Spot,
	Rect
};

/**
 * Authored light parameters that no per-frame processor reads.
 *
 * This fragment, FMassLightRadianceFragment and FMassLightInfluenceFragment are split by reader access pattern.
 * Everything below is consumed when the desc is built or rebuilt, never by a per-frame processor.
 * The radiance and influence fragments exist so a processor animating colour or culling by reach streams only the bytes it writes or reads.
 * Nothing in this module runs such a processor yet, so the split is a layout bet on that workload rather than a measured win.
 */
USTRUCT()
struct FMassLightFragment : public FMassFragment
{
	GENERATED_BODY()

	/**
	 * Selects which FLocalLightSceneProxyDesc subclass and FLightSceneProxy subclass get built.
	 * Changing it after setup rebuilds the helper, not just the proxy.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	EMassLightType LightType = EMassLightType::Point;

	/** When false the entity keeps its fragments but never reaches the scene, matching ULightComponent::bAffectsWorld. */
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bAffectsWorld : 1 = true;

	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bCastDynamicShadow : 1 = true;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bCastVolumetricShadow : 1 = false;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bCastTranslucentShadows : 1 = false;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bAffectTranslucentLighting : 1 = true;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bAffectReflection : 1 = true;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bAffectGlobalIllumination : 1 = true;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bAllowMegaLights : 1 = true;
	/** Reaches the proxy only together with bCastDynamicShadow, like ULightComponent::TransmitsThroughSurfaces. */
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bTransmission : 1 = false;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bUseRayTracedDistanceFieldShadows : 1 = false;
	/** Reaches the proxy only together with bCastDynamicShadow, like ULightComponentBase::GetCastRaytracedShadow. */
	UPROPERTY(EditAnywhere, Category = Light)
	TEnumAsByte<ECastRayTracedShadow::Type> CastRaytracedShadow = ECastRayTracedShadow::UseProjectSetting;
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bContactShadowLengthInWS : 1 = false;

	/**
	 * Point and spot only.
	 * When false the light falls back to LightFalloffExponent.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bUseInverseSquaredFalloff : 1 = true;

	UPROPERTY(EditAnywhere, Category = Light)
	float ShadowBias = 0.5f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ShadowSlopeBias = 0.5f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ShadowSharpen = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ShadowResolutionScale = 1.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ContactShadowLength = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ContactShadowCastingIntensity = 1.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ContactShadowNonCastingIntensity = 0.0f;

	/**
	 * Point and spot only.
	 * Ignored while bUseInverseSquaredFalloff is set.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	float LightFalloffExponent = 8.0f;

	/**
	 * Point and spot: radius of the sphere/capsule light source.
	 * Drives soft shadowing and the Nits intensity conversion.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	float SourceRadius = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float SoftSourceRadius = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float SourceLength = 0.0f;

	/** Spot only, in degrees. */
	UPROPERTY(EditAnywhere, Category = Light)
	float InnerConeAngle = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float OuterConeAngle = 44.0f;

	/** Rect only. */
	UPROPERTY(EditAnywhere, Category = Light)
	float SourceWidth = 64.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float SourceHeight = 64.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float BarnDoorAngle = 88.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float BarnDoorLength = 20.0f;

	UPROPERTY(EditAnywhere, Category = Light)
	FLightingChannels LightingChannels;

	/**
	 * Applies to the IES profile carried by the entity's FMassLightAssetsFragment.
	 * Feeds the brightness computation, so changing either needs a LightRenderStateInvalidated signal.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bUseIESBrightness : 1 = false;
	UPROPERTY(EditAnywhere, Category = Light)
	float IESBrightnessScale = 1.0f;

	/**
	 * Light function parameters, applied to the material carried by the entity's FMassLightAssetsFragment.
	 * The light path never precaches light function PSOs: the proxy is created immediately, so a light function can hitch on first draw.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	FVector LightFunctionScale = FVector(1024.0f, 1024.0f, 1024.0f);
	UPROPERTY(EditAnywhere, Category = Light)
	float LightFunctionFadeDistance = 100000.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float LightFunctionDisabledBrightness = 0.5f;

	/** Light shaft bloom, matching the ULightComponent settings of the same names. */
	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bEnableLightShaftBloom : 1 = false;
	UPROPERTY(EditAnywhere, Category = Light)
	float BloomScale = 0.2f;
	UPROPERTY(EditAnywhere, Category = Light)
	float BloomThreshold = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float BloomMaxBrightness = 100.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	FColor BloomTint = FColor::White;

	UPROPERTY(EditAnywhere, Category = Light)
	ELightRenderingQuality LightRenderingQuality = ELightRenderingQuality::High;

	/**
	 * Memberwise, FLightingChannels by its three channels since it declares no equality.
	 * The FragmentEquality test catches a new property left out.
	 */
	bool operator==(const FMassLightFragment& Other) const
	{
		return LightType == Other.LightType && bAffectsWorld == Other.bAffectsWorld && bCastDynamicShadow == Other.bCastDynamicShadow
			&& bCastVolumetricShadow == Other.bCastVolumetricShadow && bCastTranslucentShadows == Other.bCastTranslucentShadows
			&& bAffectTranslucentLighting == Other.bAffectTranslucentLighting && bAffectReflection == Other.bAffectReflection
			&& bAffectGlobalIllumination == Other.bAffectGlobalIllumination && bAllowMegaLights == Other.bAllowMegaLights && bTransmission == Other.bTransmission
			&& bUseRayTracedDistanceFieldShadows == Other.bUseRayTracedDistanceFieldShadows && CastRaytracedShadow == Other.CastRaytracedShadow
			&& bContactShadowLengthInWS == Other.bContactShadowLengthInWS && bUseInverseSquaredFalloff == Other.bUseInverseSquaredFalloff
			&& ShadowBias == Other.ShadowBias && ShadowSlopeBias == Other.ShadowSlopeBias && ShadowSharpen == Other.ShadowSharpen
			&& ShadowResolutionScale == Other.ShadowResolutionScale && ContactShadowLength == Other.ContactShadowLength
			&& ContactShadowCastingIntensity == Other.ContactShadowCastingIntensity && ContactShadowNonCastingIntensity == Other.ContactShadowNonCastingIntensity
			&& LightFalloffExponent == Other.LightFalloffExponent && SourceRadius == Other.SourceRadius && SoftSourceRadius == Other.SoftSourceRadius
			&& SourceLength == Other.SourceLength && InnerConeAngle == Other.InnerConeAngle && OuterConeAngle == Other.OuterConeAngle
			&& SourceWidth == Other.SourceWidth && SourceHeight == Other.SourceHeight && BarnDoorAngle == Other.BarnDoorAngle && BarnDoorLength == Other.BarnDoorLength
			&& LightingChannels.bChannel0 == Other.LightingChannels.bChannel0 && LightingChannels.bChannel1 == Other.LightingChannels.bChannel1
			&& LightingChannels.bChannel2 == Other.LightingChannels.bChannel2
			&& bUseIESBrightness == Other.bUseIESBrightness && IESBrightnessScale == Other.IESBrightnessScale
			&& LightFunctionScale == Other.LightFunctionScale && LightFunctionFadeDistance == Other.LightFunctionFadeDistance
			&& LightFunctionDisabledBrightness == Other.LightFunctionDisabledBrightness
			&& bEnableLightShaftBloom == Other.bEnableLightShaftBloom && BloomScale == Other.BloomScale && BloomThreshold == Other.BloomThreshold
			&& BloomMaxBrightness == Other.BloomMaxBrightness && BloomTint == Other.BloomTint && LightRenderingQuality == Other.LightRenderingQuality;
	}
};
static_assert(sizeof(FMassLightFragment) == 144, "FMassLightFragment changed; update its operator==");

/**
 * Lets UScriptStruct::CompareScriptStruct take the operator above instead of walking the properties.
 * The SceneGraph bridge compares a publish through CompareScriptStruct.
 */
template <>
struct TStructOpsTypeTraits<FMassLightFragment> : public TStructOpsTypeTraitsBase2<FMassLightFragment>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * Colour and intensity, split out because animating them is the archetypal Mass light workload.
 * A flicker or dimming processor rewrites this fragment every frame and must not stream FMassLightFragment's much larger cold payload to do it.
 */
USTRUCT()
struct FMassLightRadianceFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = Light)
	FLinearColor LightColor = FLinearColor::White;

	/** Interpreted according to IntensityUnits by UE::MassEngine::Light::ComputeLightBrightness. */
	UPROPERTY(EditAnywhere, Category = Light)
	float Intensity = 5000.0f;

	UPROPERTY(EditAnywhere, Category = Light)
	ELightUnits IntensityUnits = ELightUnits::Candelas;

	UPROPERTY(EditAnywhere, Category = Light)
	uint8 bUseTemperature : 1 = false;

	/** Correlated colour temperature in Kelvin, applied only while bUseTemperature is set. */
	UPROPERTY(EditAnywhere, Category = Light)
	float Temperature = 6500.0f;

	UPROPERTY(EditAnywhere, Category = Light)
	float IndirectLightingScale = 1.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float VolumetricScatteringIntensity = 1.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float SpecularScale = 1.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float DiffuseScale = 1.0f;

	/** Memberwise, so a publisher deciding whether anything changed need not walk the reflection data every frame; the size pin below catches a new member left out. */
	bool operator==(const FMassLightRadianceFragment& Other) const
	{
		return LightColor == Other.LightColor && Intensity == Other.Intensity && IntensityUnits == Other.IntensityUnits && bUseTemperature == Other.bUseTemperature
			&& Temperature == Other.Temperature && IndirectLightingScale == Other.IndirectLightingScale && VolumetricScatteringIntensity == Other.VolumetricScatteringIntensity
			&& SpecularScale == Other.SpecularScale && DiffuseScale == Other.DiffuseScale;
	}
};
static_assert(sizeof(FMassLightRadianceFragment) == 44, "FMassLightRadianceFragment changed; update its operator==");

template <>
struct TStructOpsTypeTraits<FMassLightRadianceFragment> : public TStructOpsTypeTraitsBase2<FMassLightRadianceFragment>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * Spatial extent of the light's effect, split out so a distance/LOD processor can cull thousands of lights cheaply.
 * Culling then reads 16 bytes per entity instead of the whole authored payload.
 */
USTRUCT()
struct FMassLightInfluenceFragment : public FMassFragment
{
	GENERATED_BODY()

	/**
	 * Bounds the light's visible influence.
	 * Required: a zero radius local light lights nothing.
	 */
	UPROPERTY(EditAnywhere, Category = Light)
	float AttenuationRadius = 1000.0f;

	/** 0 or less means no limit. */
	UPROPERTY(EditAnywhere, Category = Light)
	float MaxDrawDistance = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float MaxDistanceFadeRange = 0.0f;
	UPROPERTY(EditAnywhere, Category = Light)
	float ShadowMaxDrawDistance = 0.0f;

	/** Memberwise; the size pin below catches a new member left out. */
	bool operator==(const FMassLightInfluenceFragment& Other) const
	{
		return AttenuationRadius == Other.AttenuationRadius && MaxDrawDistance == Other.MaxDrawDistance && MaxDistanceFadeRange == Other.MaxDistanceFadeRange
			&& ShadowMaxDrawDistance == Other.ShadowMaxDrawDistance;
	}
};
static_assert(sizeof(FMassLightInfluenceFragment) == 16, "FMassLightInfluenceFragment changed; update its operator==");

template <>
struct TStructOpsTypeTraits<FMassLightInfluenceFragment> : public TStructOpsTypeTraitsBase2<FMassLightInfluenceFragment>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * The assets a light references, optional and shared by value across every light using the same set.
 *
 * A const shared fragment because it is the only per-entity storage FMassEntityManager::AddReferencedObjects reaches.
 * Per-entity fragments are invisible to it, so a TObjectPtr there would not keep the asset alive while the proxy holds it raw.
 * Any change needs a LightRenderStateInvalidated signal: the proxy captures these at construction, and the IES profile also feeds the brightness.
 */
USTRUCT()
struct FMassLightAssetsFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = Light)
	TObjectPtr<UTextureLightProfile> IESTexture = nullptr;

	UPROPERTY(EditAnywhere, Category = Light)
	TObjectPtr<UMaterialInterface> LightFunctionMaterial = nullptr;

	/** Rect only: texture mapped onto the source rectangle. */
	UPROPERTY(EditAnywhere, Category = Light)
	TObjectPtr<UTexture> SourceTexture = nullptr;

	/** Memberwise; the size pin below catches a new member left out. */
	bool operator==(const FMassLightAssetsFragment& Other) const
	{
		return IESTexture == Other.IESTexture && LightFunctionMaterial == Other.LightFunctionMaterial && SourceTexture == Other.SourceTexture;
	}
};
static_assert(sizeof(FMassLightAssetsFragment) == 3 * sizeof(TObjectPtr<UObject>), "FMassLightAssetsFragment changed; update its operator==");

template <>
struct TStructOpsTypeTraits<FMassLightAssetsFragment> : public TStructOpsTypeTraitsBase2<FMassLightAssetsFragment>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};

/**
 * Marks a light entity whose create pass has run, whether or not it produced a proxy.
 * Distinct from FMassSceneProxyCreatedTag so an entity that is both a mesh and a light is gated by each kind independently
 * (see FMassRenderStateHelper::GetSceneProxyCreatedTagType).
 * A plain tag: the create pass relies on the archetype-level exclusion, which a sparse tag would not give it.
 */
USTRUCT()
struct FMassLightSceneProxyCreatedTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Terminal state of a light entity whose FMassLightFragment::LightType nothing can present at setup.
 * UMassSetupRenderStateProcessor logs once and adds it,
 * so the entity leaves the setup query instead of being retried and re-logged every frame.
 * Removing the tag after fixing the light type lets the setup pass retry.
 * Light-specific on purpose: an unsupported light type must not keep the same entity's other kinds from being set up.
 */
USTRUCT()
struct FMassLightUnsupportedTag : public FMassTag
{
	GENERATED_BODY()
};
