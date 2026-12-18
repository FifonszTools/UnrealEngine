// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Scene.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLightProfile.h"
#include "GameFramework/Actor.h"
#include "Light/MassEngineLightFragments.h"
#include "Light/MassEngineLightUtils.h"
#include "Light/MassLocalLightProxyBuilder.h"
#include "LightSceneDesc.h"
#include "Materials/Material.h"
#include "PointLightSceneProxyDesc.h"
#include "RectLightSceneProxyDesc.h"
#include "SpotLightSceneProxyDesc.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UnrealType.h"

#define UE_MASS_LIGHT_TEST_ROOT "System.Engine.Mass.MassEngine.Light"

// Parity between the descs the Mass light helpers build and the ones the engine components build from the same authored values.
// The helper seeds its desc from the component class default object and then writes the fragment fields, so every desc field must land where the component lands it.
// The field list below is the whole FRectLightSceneProxyDesc and FSpotLightSceneProxyDesc surface; the size pins fail this file's compilation when a field is added.
// World-free: the components are transient, unregistered objects and no proxy is ever constructed.
namespace MassEngineLightTests
{

// Pinned so a new desc field fails this file's compilation until TestLocalDescParity and the fragments account for it.
// Editor builds only: FName grows with WITH_CASE_PRESERVING_NAME and OwnerNameOrLabel exists only with ACTOR_HAS_LABELS, so game targets see other sizes.
#if PLATFORM_WINDOWS && WITH_EDITOR && ACTOR_HAS_LABELS
static_assert(sizeof(FLocalLightSceneProxyDesc) == 352, "FLocalLightSceneProxyDesc changed; update TestLocalDescParity and the light fragments");
static_assert(sizeof(FPointLightSceneProxyDesc) == 376, "FPointLightSceneProxyDesc changed; update TestPointDescParity and the light fragments");
static_assert(sizeof(FSpotLightSceneProxyDesc) == 384, "FSpotLightSceneProxyDesc changed; update TestSpotDescParity and the light fragments");
static_assert(sizeof(FRectLightSceneProxyDesc) == 408, "FRectLightSceneProxyDesc changed; update TestRectDescParity and the light fragments");
#endif

struct FLightAuthoring
{
	ELightUnits Units = ELightUnits::Candelas;
	float Intensity = 1500.0f;
	FColor Color = FColor(255, 200, 120);
	bool bUseTemperature = false;
	float Temperature = 4200.0f;
	// Every boolean the fragments author, held away from both the fragment and the component defaults so a swapped or dropped assignment fails the comparison.
	bool bCastShadows = false;
	bool bCastVolumetricShadow = true;
	bool bTransmission = true;
	bool bAffectTranslucentLighting = false;
	bool bAffectReflection = false;
	bool bAffectGlobalIllumination = false;
	bool bAllowMegaLights = false;
	bool bUseRayTracedDistanceFieldShadows = true;
	bool bCastTranslucentShadows = true;
	ECastRayTracedShadow::Type CastRaytracedShadow = ECastRayTracedShadow::Enabled;
	bool bContactShadowLengthInWS = true;
	bool bEnableLightShaftBloom = true;
	bool bInverseSquaredFalloff = false;
	float FalloffExponent = 3.0f;
	float AttenuationRadius = 900.0f;
	float MaxDrawDistance = 5000.0f;
	float MaxDistanceFadeRange = 800.0f;
	float ShadowMaxDrawDistance = 3000.0f;
	float SourceRadius = 12.0f;
	float SoftSourceRadius = 4.0f;
	float SourceLength = 30.0f;
	float InnerConeAngle = 15.0f;
	float OuterConeAngle = 40.0f;
	float SourceWidth = 48.0f;
	float SourceHeight = 32.0f;
	float BarnDoorAngle = 45.0f;
	float BarnDoorLength = 35.0f;
	float ShadowBias = 0.3f;
	float ShadowSlopeBias = 0.7f;
	float ShadowSharpen = 0.25f;
	float ShadowResolutionScale = 0.5f;
	float ContactShadowLength = 0.1f;
	float ContactShadowCastingIntensity = 0.8f;
	float ContactShadowNonCastingIntensity = 0.2f;
	float IndirectLightingIntensity = 0.6f;
	float VolumetricScatteringIntensity = 2.0f;
	float SpecularScale = 0.75f;
	float DiffuseScale = 0.9f;
	bool bUseIESBrightness = false;
	float IESBrightnessScale = 2.5f;
	FVector LightFunctionScale = FVector(512.0f, 256.0f, 128.0f);
	float LightFunctionFadeDistance = 20000.0f;
	float LightFunctionDisabledBrightness = 0.25f;
	float BloomScale = 0.7f;
	float BloomThreshold = 0.3f;
	float BloomMaxBrightness = 50.0f;
	FColor BloomTint = FColor(10, 20, 30);
	ELightRenderingQuality LightRenderingQuality = ELightRenderingQuality::Low;
	UTextureLightProfile* IESTexture = nullptr;
	// Transient placeholders: the desc holds pointers, so any object of the type proves the plumbing.
	UMaterialInterface* LightFunctionMaterial = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	UTexture* SourceTexture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
};

template <typename TLightComponent>
TLightComponent* NewTransientLightComponent(const FLightAuthoring& Authoring)
{
	TLightComponent* Light = NewObject<TLightComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	// Mass lights are movable by construction, so the component must be too before the descs are compared.
	Light->SetMobility(EComponentMobility::Movable);
	Light->SetIntensityUnits(Authoring.Units);
	Light->SetIntensity(Authoring.Intensity);
	Light->SetLightFColor(Authoring.Color);
	Light->SetUseTemperature(Authoring.bUseTemperature);
	Light->SetTemperature(Authoring.Temperature);
	Light->SetCastShadows(Authoring.bCastShadows);
	Light->SetCastVolumetricShadow(Authoring.bCastVolumetricShadow);
	Light->CastTranslucentShadows = Authoring.bCastTranslucentShadows;
	Light->SetTransmission(Authoring.bTransmission);
	Light->SetAffectTranslucentLighting(Authoring.bAffectTranslucentLighting);
	Light->SetAffectReflection(Authoring.bAffectReflection);
	Light->SetAffectGlobalIllumination(Authoring.bAffectGlobalIllumination);
	Light->bAllowMegaLights = Authoring.bAllowMegaLights;
	// The setter drops the value where the process cannot trace distance fields, which the headless test process cannot; the desc carries the member either way.
	Light->bUseRayTracedDistanceFieldShadows = Authoring.bUseRayTracedDistanceFieldShadows;
	Light->SetCastRaytracedShadows(Authoring.CastRaytracedShadow);
	Light->ContactShadowLengthInWS = Authoring.bContactShadowLengthInWS;
	Light->SetAttenuationRadius(Authoring.AttenuationRadius);
	Light->SetMaxDrawDistance(Authoring.MaxDrawDistance);
	Light->SetMaxDistanceFadeRange(Authoring.MaxDistanceFadeRange);
	Light->SetShadowMaxDrawDistance(Authoring.ShadowMaxDrawDistance);
	Light->SetShadowBias(Authoring.ShadowBias);
	Light->SetShadowSlopeBias(Authoring.ShadowSlopeBias);
	Light->ShadowSharpen = Authoring.ShadowSharpen;
	Light->ShadowResolutionScale = Authoring.ShadowResolutionScale;
	Light->ContactShadowLength = Authoring.ContactShadowLength;
	Light->ContactShadowCastingIntensity = Authoring.ContactShadowCastingIntensity;
	Light->ContactShadowNonCastingIntensity = Authoring.ContactShadowNonCastingIntensity;
	Light->SetIndirectLightingIntensity(Authoring.IndirectLightingIntensity);
	Light->SetVolumetricScatteringIntensity(Authoring.VolumetricScatteringIntensity);
	Light->SetSpecularScale(Authoring.SpecularScale);
	Light->SetDiffuseScale(Authoring.DiffuseScale);
	Light->SetIESTexture(Authoring.IESTexture);
	Light->SetLightFunctionMaterial(Authoring.LightFunctionMaterial);
	Light->SetUseIESBrightness(Authoring.bUseIESBrightness);
	Light->SetIESBrightnessScale(Authoring.IESBrightnessScale);
	Light->SetLightFunctionScale(Authoring.LightFunctionScale);
	Light->SetLightFunctionFadeDistance(Authoring.LightFunctionFadeDistance);
	Light->SetLightFunctionDisabledBrightness(Authoring.LightFunctionDisabledBrightness);
	Light->SetLightingChannels(true, true, false);
	Light->SetEnableLightShaftBloom(Authoring.bEnableLightShaftBloom);
	Light->SetBloomScale(Authoring.BloomScale);
	Light->SetBloomThreshold(Authoring.BloomThreshold);
	Light->SetBloomMaxBrightness(Authoring.BloomMaxBrightness);
	Light->SetBloomTint(Authoring.BloomTint);
	Light->SetLightRenderingQuality(Authoring.LightRenderingQuality);
	return Light;
}

void FillCommonFragments(
	const FLightAuthoring& Authoring,
	const EMassLightType LightType,
	FMassLightFragment& OutLight,
	FMassLightRadianceFragment& OutRadiance,
	FMassLightInfluenceFragment& OutInfluence,
	FMassLightAssetsFragment& OutAssets)
{
	OutLight.LightType = LightType;
	OutLight.bCastDynamicShadow = Authoring.bCastShadows;
	OutLight.bCastVolumetricShadow = Authoring.bCastVolumetricShadow;
	OutLight.bCastTranslucentShadows = Authoring.bCastTranslucentShadows;
	OutLight.bTransmission = Authoring.bTransmission;
	OutLight.bAffectTranslucentLighting = Authoring.bAffectTranslucentLighting;
	OutLight.bAffectReflection = Authoring.bAffectReflection;
	OutLight.bAffectGlobalIllumination = Authoring.bAffectGlobalIllumination;
	OutLight.bAllowMegaLights = Authoring.bAllowMegaLights;
	OutLight.bUseRayTracedDistanceFieldShadows = Authoring.bUseRayTracedDistanceFieldShadows;
	OutLight.CastRaytracedShadow = Authoring.CastRaytracedShadow;
	OutLight.bContactShadowLengthInWS = Authoring.bContactShadowLengthInWS;
	OutLight.bUseInverseSquaredFalloff = Authoring.bInverseSquaredFalloff;
	OutLight.ShadowBias = Authoring.ShadowBias;
	OutLight.ShadowSlopeBias = Authoring.ShadowSlopeBias;
	OutLight.ShadowSharpen = Authoring.ShadowSharpen;
	OutLight.ShadowResolutionScale = Authoring.ShadowResolutionScale;
	OutLight.ContactShadowLength = Authoring.ContactShadowLength;
	OutLight.ContactShadowCastingIntensity = Authoring.ContactShadowCastingIntensity;
	OutLight.ContactShadowNonCastingIntensity = Authoring.ContactShadowNonCastingIntensity;
	OutLight.LightFalloffExponent = Authoring.FalloffExponent;
	OutLight.SourceRadius = Authoring.SourceRadius;
	OutLight.SoftSourceRadius = Authoring.SoftSourceRadius;
	OutLight.SourceLength = Authoring.SourceLength;
	OutLight.InnerConeAngle = Authoring.InnerConeAngle;
	OutLight.OuterConeAngle = Authoring.OuterConeAngle;
	OutLight.SourceWidth = Authoring.SourceWidth;
	OutLight.SourceHeight = Authoring.SourceHeight;
	OutLight.BarnDoorAngle = Authoring.BarnDoorAngle;
	OutLight.BarnDoorLength = Authoring.BarnDoorLength;
	OutLight.LightingChannels.bChannel0 = true;
	OutLight.LightingChannels.bChannel1 = true;
	OutLight.LightingChannels.bChannel2 = false;
	OutLight.bUseIESBrightness = Authoring.bUseIESBrightness;
	OutLight.IESBrightnessScale = Authoring.IESBrightnessScale;
	OutLight.LightFunctionScale = Authoring.LightFunctionScale;
	OutLight.LightFunctionFadeDistance = Authoring.LightFunctionFadeDistance;
	OutLight.LightFunctionDisabledBrightness = Authoring.LightFunctionDisabledBrightness;
	OutLight.bEnableLightShaftBloom = Authoring.bEnableLightShaftBloom;
	OutLight.BloomScale = Authoring.BloomScale;
	OutLight.BloomThreshold = Authoring.BloomThreshold;
	OutLight.BloomMaxBrightness = Authoring.BloomMaxBrightness;
	OutLight.BloomTint = Authoring.BloomTint;
	OutLight.LightRenderingQuality = Authoring.LightRenderingQuality;

	// ULightComponentBase::SetLightFColor stores the sRGB colour, so the fragment takes its linear conversion to match.
	OutRadiance.LightColor = FLinearColor(Authoring.Color);
	OutRadiance.Intensity = Authoring.Intensity;
	OutRadiance.IntensityUnits = Authoring.Units;
	OutRadiance.bUseTemperature = Authoring.bUseTemperature;
	OutRadiance.Temperature = Authoring.Temperature;
	OutRadiance.IndirectLightingScale = Authoring.IndirectLightingIntensity;
	OutRadiance.VolumetricScatteringIntensity = Authoring.VolumetricScatteringIntensity;
	OutRadiance.SpecularScale = Authoring.SpecularScale;
	OutRadiance.DiffuseScale = Authoring.DiffuseScale;

	OutInfluence.AttenuationRadius = Authoring.AttenuationRadius;
	OutInfluence.MaxDrawDistance = Authoring.MaxDrawDistance;
	OutInfluence.MaxDistanceFadeRange = Authoring.MaxDistanceFadeRange;
	OutInfluence.ShadowMaxDrawDistance = Authoring.ShadowMaxDrawDistance;

	OutAssets.IESTexture = Authoring.IESTexture;
	OutAssets.LightFunctionMaterial = Authoring.LightFunctionMaterial;
	OutAssets.SourceTexture = Authoring.SourceTexture;
}

// Builds the desc the way the light kind does:
// a builder seeded from the class default object, refreshed from the fragments.
template <typename TBuilder>
const FLocalLightSceneProxyDesc& BuildDescFromFragments(TBuilder& Builder, const FLightAuthoring& Authoring, const EMassLightType LightType)
{
	FMassLightFragment LightFragment;
	FMassLightRadianceFragment RadianceFragment;
	FMassLightInfluenceFragment InfluenceFragment;
	FMassLightAssetsFragment AssetsFragment;
	FillCommonFragments(Authoring, LightType, LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment);
	[[maybe_unused]] const bool bRenders = Builder.RefreshFromFragments(LightFragment, RadianceFragment, InfluenceFragment, &AssetsFragment);
	return Builder.GetLocalLightSceneProxyDesc();
}

#define UE_MASS_LIGHT_TEST_FIELD(Field) Test.TestEqual(What + TEXT(" " #Field), FromFragments.Field, FromComponent.Field)
#define UE_MASS_LIGHT_TEST_BIT(Field) Test.TestEqual(What + TEXT(" " #Field), FromFragments.Field != 0, FromComponent.Field != 0)
#define UE_MASS_LIGHT_TEST_ENUM(Field) Test.TestEqual(What + TEXT(" " #Field), static_cast<int32>(FromFragments.Field), static_cast<int32>(FromComponent.Field))

// Every field of FLocalLightSceneProxyDesc, in declaration order, except the identity fields the entity owns and the fields ResolveRenderInputs fills at creation.
// Those are LightComponent, LightComponentId, SceneInterface, OwnerNameOrLabel, bSelected, ComponentName, LevelName, StatId, StaticShadowDepthMap,
// LightFunctionMaterialHandle and IESTextureHandle (SourceTextureHandle for rect).
void TestLocalDescParity(FAutomationTestBase& Test, const FString& What, const FLocalLightSceneProxyDesc& FromFragments, const FLocalLightSceneProxyDesc& FromComponent)
{
	UE_MASS_LIGHT_TEST_BIT(bContactShadowLengthInWS);
	UE_MASS_LIGHT_TEST_BIT(bMovable);
	UE_MASS_LIGHT_TEST_BIT(bStaticLighting);
	UE_MASS_LIGHT_TEST_BIT(bStaticShadowing);
	UE_MASS_LIGHT_TEST_BIT(bCastDynamicShadow);
	UE_MASS_LIGHT_TEST_BIT(bCastStaticShadow);
	UE_MASS_LIGHT_TEST_BIT(bCastTranslucentShadows);
	UE_MASS_LIGHT_TEST_BIT(bTransmission);
	UE_MASS_LIGHT_TEST_BIT(bCastVolumetricShadow);
	UE_MASS_LIGHT_TEST_BIT(bCastHairStrandsDeepShadow);
	UE_MASS_LIGHT_TEST_BIT(bCastShadowsFromCinematicObjectsOnly);
	UE_MASS_LIGHT_TEST_BIT(bForceCachedShadowsForMovablePrimitives);
	UE_MASS_LIGHT_TEST_BIT(bAffectReflection);
	UE_MASS_LIGHT_TEST_BIT(bAffectGlobalIllumination);
	UE_MASS_LIGHT_TEST_BIT(bAffectTranslucentLighting);
	UE_MASS_LIGHT_TEST_BIT(bUsedAsAtmosphereSunLight);
	UE_MASS_LIGHT_TEST_BIT(bUseRayTracedDistanceFieldShadows);
	UE_MASS_LIGHT_TEST_BIT(bAllowMegaLights);
	UE_MASS_LIGHT_TEST_BIT(bIsPrecomputedLightingValid);
	UE_MASS_LIGHT_TEST_BIT(bEnableLightShaftBloom);
	UE_MASS_LIGHT_TEST_FIELD(Color);
	UE_MASS_LIGHT_TEST_FIELD(IndirectLightingScale);
	UE_MASS_LIGHT_TEST_FIELD(VolumetricScatteringIntensity);
	UE_MASS_LIGHT_TEST_FIELD(RayEndBias);
	UE_MASS_LIGHT_TEST_FIELD(ShadowResolutionScale);
	UE_MASS_LIGHT_TEST_FIELD(ShadowBias);
	UE_MASS_LIGHT_TEST_FIELD(ShadowSlopeBias);
	UE_MASS_LIGHT_TEST_FIELD(ShadowSharpen);
	UE_MASS_LIGHT_TEST_FIELD(ContactShadowLength);
	UE_MASS_LIGHT_TEST_FIELD(ContactShadowCastingIntensity);
	UE_MASS_LIGHT_TEST_FIELD(ContactShadowNonCastingIntensity);
	UE_MASS_LIGHT_TEST_FIELD(SpecularScale);
	UE_MASS_LIGHT_TEST_FIELD(DiffuseScale);
	UE_MASS_LIGHT_TEST_FIELD(MapBuildDataShadowMapChannel);
	UE_MASS_LIGHT_TEST_FIELD(PreviewShadowMapChannel);
	UE_MASS_LIGHT_TEST_FIELD(RayStartOffsetDepthScale);
	UE_MASS_LIGHT_TEST_FIELD(LightFunctionScale);
	UE_MASS_LIGHT_TEST_FIELD(LightFunctionFadeDistance);
	UE_MASS_LIGHT_TEST_FIELD(LightFunctionDisabledBrightness);
	Test.TestEqual(What + TEXT(" LightFunctionMaterial"), FromFragments.LightFunctionMaterial.Get(), FromComponent.LightFunctionMaterial.Get());
	Test.TestEqual(What + TEXT(" IESTexture"), FromFragments.IESTexture.Get(), FromComponent.IESTexture.Get());
	UE_MASS_LIGHT_TEST_ENUM(CastRaytracedShadow);
	UE_MASS_LIGHT_TEST_ENUM(LightRenderingQuality);
	UE_MASS_LIGHT_TEST_FIELD(BloomScale);
	UE_MASS_LIGHT_TEST_FIELD(BloomThreshold);
	UE_MASS_LIGHT_TEST_FIELD(BloomMaxBrightness);
	UE_MASS_LIGHT_TEST_FIELD(BloomTint);
	UE_MASS_LIGHT_TEST_ENUM(MegaLightsShadowMethod);
	UE_MASS_LIGHT_TEST_ENUM(AtmosphereSunLightIndex);
	UE_MASS_LIGHT_TEST_FIELD(AtmosphereSunDiskColorScale);
	UE_MASS_LIGHT_TEST_ENUM(LightType);
	UE_MASS_LIGHT_TEST_ENUM(LightingChannelMask);
	UE_MASS_LIGHT_TEST_ENUM(ViewLightingChannelMask);
	UE_MASS_LIGHT_TEST_FIELD(SamplesPerPixel);
	UE_MASS_LIGHT_TEST_FIELD(DeepShadowLayerDistribution);
	// FLocalLightSceneProxyDesc.
	UE_MASS_LIGHT_TEST_FIELD(MaxDrawDistance);
	UE_MASS_LIGHT_TEST_FIELD(MaxDistanceFadeRange);
	UE_MASS_LIGHT_TEST_FIELD(ShadowMaxDrawDistance);
	UE_MASS_LIGHT_TEST_FIELD(InverseExposureBlend);
	UE_MASS_LIGHT_TEST_FIELD(AttenuationRadius);
}

void TestPointDescParity(FAutomationTestBase& Test, const FString& What, const FPointLightSceneProxyDesc& FromFragments, const FPointLightSceneProxyDesc& FromComponent)
{
	TestLocalDescParity(Test, What, FromFragments, FromComponent);
	UE_MASS_LIGHT_TEST_FIELD(LightFalloffExponent);
	UE_MASS_LIGHT_TEST_FIELD(SourceRadius);
	UE_MASS_LIGHT_TEST_FIELD(SoftSourceRadius);
	UE_MASS_LIGHT_TEST_FIELD(SourceLength);
	UE_MASS_LIGHT_TEST_FIELD(bUseInverseSquaredFalloff);
}

void TestSpotDescParity(FAutomationTestBase& Test, const FString& What, const FSpotLightSceneProxyDesc& FromFragments, const FSpotLightSceneProxyDesc& FromComponent)
{
	TestPointDescParity(Test, What, FromFragments, FromComponent);
	UE_MASS_LIGHT_TEST_FIELD(InnerConeAngle);
	UE_MASS_LIGHT_TEST_FIELD(OuterConeAngle);
}

void TestRectDescParity(FAutomationTestBase& Test, const FString& What, const FRectLightSceneProxyDesc& FromFragments, const FRectLightSceneProxyDesc& FromComponent)
{
	TestLocalDescParity(Test, What, FromFragments, FromComponent);
	UE_MASS_LIGHT_TEST_FIELD(SourceWidth);
	UE_MASS_LIGHT_TEST_FIELD(SourceHeight);
	UE_MASS_LIGHT_TEST_FIELD(BarnDoorAngle);
	UE_MASS_LIGHT_TEST_FIELD(BarnDoorLength);
	UE_MASS_LIGHT_TEST_FIELD(LightFunctionConeAngle);
	Test.TestEqual(What + TEXT(" SourceTexture"), FromFragments.SourceTexture.Get(), FromComponent.SourceTexture.Get());
	UE_MASS_LIGHT_TEST_FIELD(SourceTextureScale);
	UE_MASS_LIGHT_TEST_FIELD(SourceTextureOffset);
}

#undef UE_MASS_LIGHT_TEST_FIELD
#undef UE_MASS_LIGHT_TEST_BIT
#undef UE_MASS_LIGHT_TEST_ENUM

// The brightness stages the units alone do not reach: an IES profile with its own brightness, and a colour temperature.
// Point lights only; the stages sit in ULightComponent, above the per-type conversion.
TArray<TPair<FString, FLightAuthoring>> MakeBrightnessCases()
{
	TArray<TPair<FString, FLightAuthoring>> Cases;
	// The per-unit conversions run only under inverse-squared falloff; the exponent falloff case below covers the pass-through.
	for (const ELightUnits Units : { ELightUnits::Candelas, ELightUnits::Lumens, ELightUnits::Nits, ELightUnits::Unitless, ELightUnits::EV })
	{
		FLightAuthoring Authoring;
		Authoring.Units = Units;
		Authoring.bInverseSquaredFalloff = true;
		Cases.Emplace(UEnum::GetValueAsString(Units), Authoring);
	}

	FLightAuthoring ExponentFalloffAuthoring;
	Cases.Emplace(TEXT("ExponentFalloff"), ExponentFalloffAuthoring);

	// A transient profile: only Brightness and TextureMultiplier feed ApplyIESBrightness, so no texture data is needed.
	UTextureLightProfile* Profile = NewObject<UTextureLightProfile>(GetTransientPackage(), NAME_None, RF_Transient);
	Profile->Brightness = 3.0f;
	Profile->TextureMultiplier = 2.0f;
	FLightAuthoring IESAuthoring;
	IESAuthoring.IESTexture = Profile;
	IESAuthoring.bUseIESBrightness = true;
	Cases.Emplace(TEXT("IES"), IESAuthoring);

	FLightAuthoring TemperatureAuthoring;
	TemperatureAuthoring.bUseTemperature = true;
	Cases.Emplace(TEXT("Temperature"), TemperatureAuthoring);

	// Shadows on, so the ray traced shadow setting and transmission reach the desc instead of being forced off.
	FLightAuthoring ShadowedAuthoring;
	ShadowedAuthoring.bCastShadows = true;
	Cases.Emplace(TEXT("Shadowed"), ShadowedAuthoring);
	return Cases;
}

} // namespace MassEngineLightTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightPointDescParityTest,
	UE_MASS_LIGHT_TEST_ROOT ".DescParity.Point",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightPointDescParityTest::RunTest(const FString& Parameters)
{
	using namespace MassEngineLightTests;

	for (const TPair<FString, FLightAuthoring>& Case : MakeBrightnessCases())
	{
		const FLightAuthoring& Authoring = Case.Value;
		UPointLightComponent* Component = NewTransientLightComponent<UPointLightComponent>(Authoring);
		Component->SetUseInverseSquaredFalloff(Authoring.bInverseSquaredFalloff);
		Component->SetLightFalloffExponent(Authoring.FalloffExponent);
		Component->SetSourceRadius(Authoring.SourceRadius);
		Component->SetSoftSourceRadius(Authoring.SoftSourceRadius);
		Component->SetSourceLength(Authoring.SourceLength);
		const FPointLightSceneProxyDesc FromComponent = UPointLightComponent::BuildSceneProxyDesc(*Component);

		FMassPointLightProxyBuilder Builder;
		const FLocalLightSceneProxyDesc& FromFragments = BuildDescFromFragments(Builder, Authoring, EMassLightType::Point);
		TestPointDescParity(*this, FString::Printf(TEXT("Point [%s]"), *Case.Key), static_cast<const FPointLightSceneProxyDesc&>(FromFragments), FromComponent);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightSpotDescParityTest,
	UE_MASS_LIGHT_TEST_ROOT ".DescParity.Spot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightSpotDescParityTest::RunTest(const FString& Parameters)
{
	using namespace MassEngineLightTests;

	// Lumens is the unit whose conversion depends on the cone, and that conversion runs only under inverse-squared falloff.
	for (const ELightUnits Units : { ELightUnits::Candelas, ELightUnits::Lumens })
	{
		FLightAuthoring Authoring;
		Authoring.Units = Units;
		Authoring.bInverseSquaredFalloff = true;

		USpotLightComponent* Component = NewTransientLightComponent<USpotLightComponent>(Authoring);
		Component->SetUseInverseSquaredFalloff(Authoring.bInverseSquaredFalloff);
		Component->SetLightFalloffExponent(Authoring.FalloffExponent);
		Component->SetSourceRadius(Authoring.SourceRadius);
		Component->SetSoftSourceRadius(Authoring.SoftSourceRadius);
		Component->SetSourceLength(Authoring.SourceLength);
		Component->SetInnerConeAngle(Authoring.InnerConeAngle);
		Component->SetOuterConeAngle(Authoring.OuterConeAngle);
		const FSpotLightSceneProxyDesc FromComponent = USpotLightComponent::BuildSceneProxyDesc(*Component);

		FMassSpotLightProxyBuilder Builder;
		const FLocalLightSceneProxyDesc& FromFragments = BuildDescFromFragments(Builder, Authoring, EMassLightType::Spot);
		TestSpotDescParity(*this, FString::Printf(TEXT("Spot [%s]"), *UEnum::GetValueAsString(Units)), static_cast<const FSpotLightSceneProxyDesc&>(FromFragments)
			, FromComponent);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightRectDescParityTest,
	UE_MASS_LIGHT_TEST_ROOT ".DescParity.Rect",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightRectDescParityTest::RunTest(const FString& Parameters)
{
	using namespace MassEngineLightTests;

	for (const ELightUnits Units : { ELightUnits::Candelas, ELightUnits::Lumens, ELightUnits::Nits, ELightUnits::EV })
	{
		FLightAuthoring Authoring;
		Authoring.Units = Units;

		URectLightComponent* Component = NewTransientLightComponent<URectLightComponent>(Authoring);
		Component->SetSourceWidth(Authoring.SourceWidth);
		Component->SetSourceHeight(Authoring.SourceHeight);
		Component->SetBarnDoorAngle(Authoring.BarnDoorAngle);
		Component->SetBarnDoorLength(Authoring.BarnDoorLength);
		Component->SetSourceTexture(Authoring.SourceTexture);
		const FRectLightSceneProxyDesc FromComponent = URectLightComponent::BuildSceneProxyDesc(*Component);

		FMassRectLightProxyBuilder Builder;
		const FLocalLightSceneProxyDesc& FromFragments = BuildDescFromFragments(Builder, Authoring, EMassLightType::Rect);
		TestRectDescParity(*this, FString::Printf(TEXT("Rect [%s]"), *UEnum::GetValueAsString(Units)), static_cast<const FRectLightSceneProxyDesc&>(FromFragments)
			, FromComponent);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightRadianceUpdateTest,
	UE_MASS_LIGHT_TEST_ROOT ".RadianceUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightRadianceUpdateTest::RunTest(const FString& Parameters)
{
	using namespace MassEngineLightTests;

	FLightAuthoring Authoring;
	FMassLightFragment LightFragment;
	FMassLightRadianceFragment RadianceFragment;
	FMassLightInfluenceFragment InfluenceFragment;
	FMassLightAssetsFragment AssetsFragment;
	FillCommonFragments(Authoring, EMassLightType::Point, LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment);

	FMassPointLightProxyBuilder Builder;
	FLightSceneProxy* SceneProxy = nullptr;
	const bool bCreateGate = Builder.RefreshFromFragments(LightFragment, RadianceFragment, InfluenceFragment, nullptr);
	TestTrue(TEXT("The authored light renders"), bCreateGate);

	FLightSceneColorDesc Update;
	TestFalse(TEXT("No live proxy: the change rebuilds")
		, Builder.TryBuildRadianceUpdate(SceneProxy, bCreateGate, LightFragment, RadianceFragment, InfluenceFragment, nullptr, Update));

	// The update never dereferences the proxy, it only routes the change to it, so any non-null address stands in for one without a scene.
	uint8 ProxyStandIn = 0;
	SceneProxy = reinterpret_cast<FLightSceneProxy*>(&ProxyStandIn);
	const FLocalLightSceneProxyDesc& Desc = Builder.GetLocalLightSceneProxyDesc();
	const FLinearColor ColorBefore = Desc.Color;
	const float AttenuationRadiusBefore = Desc.AttenuationRadius;

	RadianceFragment.Intensity *= 2.0f;
	RadianceFragment.IndirectLightingScale = 0.1f;
	InfluenceFragment.AttenuationRadius *= 2.0f;
	TestTrue(TEXT("Intensity change applies in place")
		, Builder.TryBuildRadianceUpdate(SceneProxy, bCreateGate, LightFragment, RadianceFragment, InfluenceFragment, nullptr, Update));
	TestEqual(TEXT("The update targets the live proxy"), Update.SceneProxy, SceneProxy);
	TestEqual(TEXT("The update carries the new colour"), Update.ColoredBrightness, UE::MassEngine::Light::ComputeLightBrightness(LightFragment, RadianceFragment, nullptr));
	TestEqual(TEXT("The update carries the new indirect scale"), Update.IndirectLightingScale, 0.1f);
	TestEqual(TEXT("The desc follows the colour"), Desc.Color, Update.ColoredBrightness);
	TestNotEqual(TEXT("The colour changed"), Desc.Color, ColorBefore);
	TestEqual(TEXT("The desc keeps the fields the proxy was built with"), Desc.AttenuationRadius, AttenuationRadiusBefore);

	FMassLightRadianceFragment ScaleChange = RadianceFragment;
	ScaleChange.SpecularScale *= 0.5f;
	TestFalse(TEXT("A specular scale change rebuilds")
		, Builder.TryBuildRadianceUpdate(SceneProxy, bCreateGate, LightFragment, ScaleChange, InfluenceFragment, nullptr, Update));

	FMassLightRadianceFragment Dark = RadianceFragment;
	Dark.Intensity = 0.0f;
	TestFalse(TEXT("Dimming to zero flips the create gate and rebuilds")
		, Builder.TryBuildRadianceUpdate(SceneProxy, bCreateGate, LightFragment, Dark, InfluenceFragment, nullptr, Update));

	SceneProxy = nullptr;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightCreateGateTest,
	UE_MASS_LIGHT_TEST_ROOT ".CreateGate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightCreateGateTest::RunTest(const FString& Parameters)
{
	using namespace MassEngineLightTests;

	// Pins the gate to ULightComponent::CreateRenderState_Concurrent: bAffectsWorld, intensity above zero or EV units, and reach.
	// The component reads no IES field there, so neither may the fragment gate, or a Mass light renders where the placed one is culled.
	FLightAuthoring Authoring;
	FMassLightFragment LightFragment;
	FMassLightRadianceFragment RadianceFragment;
	FMassLightInfluenceFragment InfluenceFragment;
	FMassLightAssetsFragment AssetsFragment;
	FillCommonFragments(Authoring, EMassLightType::Point, LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment);
	TestTrue(TEXT("The authored light renders"), FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(LightFragment, RadianceFragment, InfluenceFragment));

	FMassLightRadianceFragment Dark = RadianceFragment;
	Dark.Intensity = 0.0f;
	TestFalse(TEXT("Zero intensity is culled"), FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(LightFragment, Dark, InfluenceFragment));
	Dark.Intensity = -1.0f;
	TestFalse(TEXT("Negative intensity is culled"), FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(LightFragment, Dark, InfluenceFragment));

	FMassLightRadianceFragment DarkEV = Dark;
	DarkEV.Intensity = 0.0f;
	DarkEV.IntensityUnits = ELightUnits::EV;
	TestTrue(TEXT("Zero is a valid EV stop"), FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(LightFragment, DarkEV, InfluenceFragment));

	FMassLightFragment IESOverride = LightFragment;
	IESOverride.bUseIESBrightness = true;
	Dark.Intensity = 0.0f;
	TestFalse(TEXT("An IES brightness override does not stand in for intensity, matching the component gate")
		, FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(IESOverride, Dark, InfluenceFragment));

	FMassLightFragment Detached = LightFragment;
	Detached.bAffectsWorld = false;
	TestFalse(TEXT("A light that does not affect the world is culled")
		, FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(Detached, RadianceFragment, InfluenceFragment));

	FMassLightInfluenceFragment NoReach = InfluenceFragment;
	NoReach.AttenuationRadius = 0.0f;
	TestFalse(TEXT("A light with no reach is culled"), FMassLocalLightProxyBuilder::ComputeShouldCreateRenderState(LightFragment, RadianceFragment, NoReach));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassEngineLightFragmentEqualityTest,
	UE_MASS_LIGHT_TEST_ROOT ".FragmentEquality",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassEngineLightFragmentEqualityTest::RunTest(const FString& Parameters)
{
	// The SceneGraph bridge decides whether a publish changed anything through UScriptStruct::CompareScriptStruct.
	// CompareScriptStruct runs operator== for these fragments.
	// A property operator== leaves out is a change no publisher sees, so each property is changed alone and must make two values differ.
	const UScriptStruct* const ComparedStructs[] = { FMassLightFragment::StaticStruct(), FMassLightRadianceFragment::StaticStruct(), FMassLightInfluenceFragment::StaticStruct() };
	for (const UScriptStruct* Struct : ComparedStructs)
	{
		const UScriptStruct::ICppStructOps* StructOps = Struct->GetCppStructOps();
		TestTrue(*FString::Printf(TEXT("%s compares through its operator=="), *Struct->GetName()), StructOps != nullptr && StructOps->HasIdentical());

		const FInstancedStruct Default(Struct);
		TestTrue(*FString::Printf(TEXT("Two default %s are equal"), *Struct->GetName())
			, Struct->CompareScriptStruct(FInstancedStruct(Struct).GetMemory(), Default.GetMemory(), PPF_None));

		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			FInstancedStruct Changed(Struct);
			uint8* ChangedMemory = Changed.GetMutableMemory();
			if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(*It))
			{
				BoolProperty->SetPropertyValue_InContainer(ChangedMemory, !BoolProperty->GetPropertyValue_InContainer(ChangedMemory));
			}
			else
			{
				// Any value differs from itself with the low bit of its first byte flipped.
				*It->ContainerPtrToValuePtr<uint8>(ChangedMemory) ^= 1;
			}
			TestFalse(*FString::Printf(TEXT("A change of %s::%s alone is seen by CompareScriptStruct"), *Struct->GetName(), *It->GetName())
				, Struct->CompareScriptStruct(ChangedMemory, Default.GetMemory(), PPF_None));
		}
	}

	// The loop reaches the lighting channels through their first bit only.
	const FMassLightFragment Default;
	FMassLightFragment Channel1;
	Channel1.LightingChannels.bChannel1 = !Default.LightingChannels.bChannel1;
	TestFalse(TEXT("A change of lighting channel 1 alone makes two fragments differ"), Channel1 == Default);
	FMassLightFragment Channel2;
	Channel2.LightingChannels.bChannel2 = !Default.LightingChannels.bChannel2;
	TestFalse(TEXT("A change of lighting channel 2 alone makes two fragments differ"), Channel2 == Default);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
