// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CapsuleLightEntityComponent.h"
#include "Colors/VerseColor.h"
#include "DirectionalLightEntityComponent.h"
#include "Engine/Scene.h"
#include "Light/MassEngineLightFragments.h"
#include "LightProxyActor.h"
#include "Lights/LightUnitConversion.h"
#include "Math/Color.h"
#include "Misc/Optional.h"
#include "RectLightEntityComponent.h"
#include "SphereLightEntityComponent.h"
#include "SpotLightEntityComponent.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "VerseVM/VVMNames.h"

#define UE_LIGHT_TEST_ROOT "System.Engine.EntityFramework.Component.Light"

/**
 * World-free coverage of the light components: the fragments each class publishes on the Mass path, built from its authored values,
 * and the authored-state rules that hold on both paths.
 * Entity-level flow, fragments on a live entity and the actor fallback, lives in System.Engine.SceneGraph.Mass.Lights.
 */
namespace LightEntityComponentTests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;

template <typename TObjectType>
TObjectType* NewTransientObject()
{
	return NewObject<TObjectType>(GetTransientPackage(), NAME_None, RF_Transient);
}

/** The fragments a light publishes, filled from a component that is in no scene. */
struct FFilledLightFragments
{
	explicit FFilledLightFragments(const verse::light_component& Light)
	{
		Light.FillLightFragments(LightFragment, RadianceFragment, InfluenceFragment, AssetsFragment);
	}

	FMassLightFragment LightFragment;
	FMassLightRadianceFragment RadianceFragment;
	FMassLightInfluenceFragment InfluenceFragment;
	FMassLightAssetsFragment AssetsFragment;
};

} // namespace LightEntityComponentTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentFillFragmentsSpotTest, UE_LIGHT_TEST_ROOT ".FillLightFragments.Spot", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentFillFragmentsSpotTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	verse::spot_light_component* Spot = NewTransientObject<verse::spot_light_component>();

	// Outside a scene the setters only record the value.
	const FColor Orange(255, 128, 0);
	Spot->SetColorFilter(Eaccessor{}, verse::Colors::ToColor(Orange));
	Spot->SetCastShadows(Eaccessor{}, false);
	Spot->SetSpecularScale(Eaccessor{}, 0.25);
	Spot->Disable();
	Spot->SetIntensity(Eaccessor{}, 1234.0);
	Spot->SetAttenuationRadius(Eaccessor{}, TOptional<double>(750.0));
	Spot->SetSourceRadius(Eaccessor{}, 12.0);
	Spot->SetOuterConeAngleDegrees(Eaccessor{}, 60.0);
	Spot->SetInnerConeAngleDegrees(Eaccessor{}, 20.0);
#if WITH_EDITOR
	Spot->SetEnableLightingChannel0(false);
	Spot->SetEnableLightingChannel1(true);
	Spot->SetEnableLightShaftBloom(true);
	Spot->SetBloomScale(0.7);
	Spot->SetUseInverseSquaredFalloff(false);
	Spot->SetLightFalloffExponent(3.0);
	Spot->SetUseTemperature(true);
	Spot->SetTemperature(3200.0);
#endif // WITH_EDITOR

	const FFilledLightFragments Fragments(*Spot);

	TestTrue(TEXT("LightType"), Fragments.LightFragment.LightType == EMassLightType::Spot);
	TestFalse(TEXT("bAffectsWorld follows Enabled"), Fragments.LightFragment.bAffectsWorld != 0);
	TestFalse(TEXT("bCastDynamicShadow"), Fragments.LightFragment.bCastDynamicShadow != 0);
	TestEqual(TEXT("SourceRadius"), Fragments.LightFragment.SourceRadius, 12.0f);
	TestEqual(TEXT("A spot publishes no source length"), Fragments.LightFragment.SourceLength, 0.0f);
	TestEqual(TEXT("InnerConeAngle"), Fragments.LightFragment.InnerConeAngle, 20.0f);
	TestEqual(TEXT("OuterConeAngle"), Fragments.LightFragment.OuterConeAngle, 60.0f);
#if WITH_EDITOR
	TestFalse(TEXT("LightingChannel0"), Fragments.LightFragment.LightingChannels.bChannel0 != 0);
	TestTrue(TEXT("LightingChannel1"), Fragments.LightFragment.LightingChannels.bChannel1 != 0);
	TestTrue(TEXT("bEnableLightShaftBloom"), Fragments.LightFragment.bEnableLightShaftBloom != 0);
	TestEqual(TEXT("BloomScale"), Fragments.LightFragment.BloomScale, 0.7f);
	TestFalse(TEXT("bUseInverseSquaredFalloff"), Fragments.LightFragment.bUseInverseSquaredFalloff != 0);
	TestEqual(TEXT("LightFalloffExponent"), Fragments.LightFragment.LightFalloffExponent, 3.0f);
	TestFalse(TEXT("GetUseInverseSquaredFalloff"), Spot->GetUseInverseSquaredFalloff());
	TestEqual(TEXT("GetLightFalloffExponent"), Spot->GetLightFalloffExponent(), 3.0);
#endif // WITH_EDITOR

	TestEqual(TEXT("Intensity"), Fragments.RadianceFragment.Intensity, 1234.0f);
	TestTrue(TEXT("Candelas, like the proxy actor light components"), Fragments.RadianceFragment.IntensityUnits == ELightUnits::Candelas);
	TestEqual(TEXT("LightColor is the linear conversion of the filter"), Fragments.RadianceFragment.LightColor, FLinearColor(Orange));
	TestEqual(TEXT("SpecularScale"), Fragments.RadianceFragment.SpecularScale, 0.25f);
#if WITH_EDITOR
	TestTrue(TEXT("bUseTemperature"), Fragments.RadianceFragment.bUseTemperature != 0);
	TestEqual(TEXT("Temperature"), Fragments.RadianceFragment.Temperature, 3200.0f);
	TestTrue(TEXT("GetUseTemperature"), Spot->GetUseTemperature());
	TestEqual(TEXT("GetTemperature"), Spot->GetTemperature(), 3200.0);
#endif // WITH_EDITOR

	TestEqual(TEXT("AttenuationRadius"), Fragments.InfluenceFragment.AttenuationRadius, 750.0f);

	Spot->SetAttenuationRadius(Eaccessor{}, TOptional<double>());
	TestEqual(TEXT("Unset AttenuationRadius"), FFilledLightFragments(*Spot).InfluenceFragment.AttenuationRadius, verse::light_component::UnsetAttenuationRadius);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentFillFragmentsSphereTest, UE_LIGHT_TEST_ROOT ".FillLightFragments.Sphere", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentFillFragmentsSphereTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	verse::sphere_light_component* Sphere = NewTransientObject<verse::sphere_light_component>();
	Sphere->SetIntensity(Eaccessor{}, 500.0);
	Sphere->SetAttenuationRadius(Eaccessor{}, TOptional<double>(300.0));
	Sphere->SetSourceRadius(Eaccessor{}, 8.0);
#if WITH_EDITOR
	Sphere->SetUseInverseSquaredFalloff(false);
	Sphere->SetLightFalloffExponent(2.0);
#endif // WITH_EDITOR

	const FFilledLightFragments Fragments(*Sphere);

	TestTrue(TEXT("A sphere presents as a point light"), Fragments.LightFragment.LightType == EMassLightType::Point);
	TestTrue(TEXT("An enabled light affects the world"), Fragments.LightFragment.bAffectsWorld != 0);
	TestEqual(TEXT("SourceRadius"), Fragments.LightFragment.SourceRadius, 8.0f);
	TestEqual(TEXT("A sphere publishes no source length"), Fragments.LightFragment.SourceLength, 0.0f);
#if WITH_EDITOR
	TestFalse(TEXT("bUseInverseSquaredFalloff"), Fragments.LightFragment.bUseInverseSquaredFalloff != 0);
	TestEqual(TEXT("LightFalloffExponent"), Fragments.LightFragment.LightFalloffExponent, 2.0f);
	TestFalse(TEXT("GetUseInverseSquaredFalloff"), Sphere->GetUseInverseSquaredFalloff());
	TestEqual(TEXT("GetLightFalloffExponent"), Sphere->GetLightFalloffExponent(), 2.0);
#endif // WITH_EDITOR
	TestEqual(TEXT("Intensity"), Fragments.RadianceFragment.Intensity, 500.0f);
	TestEqual(TEXT("AttenuationRadius"), Fragments.InfluenceFragment.AttenuationRadius, 300.0f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentFillFragmentsCapsuleTest, UE_LIGHT_TEST_ROOT ".FillLightFragments.Capsule", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentFillFragmentsCapsuleTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	verse::capsule_light_component* Capsule = NewTransientObject<verse::capsule_light_component>();
	Capsule->SetIntensity(Eaccessor{}, 250.0);
	Capsule->SetAttenuationRadius(Eaccessor{}, TOptional<double>(400.0));
	Capsule->SetSourceRadius(Eaccessor{}, 4.0);
	Capsule->SetSourceLength(Eaccessor{}, 50.0);
#if WITH_EDITOR
	Capsule->SetUseInverseSquaredFalloff(false);
	Capsule->SetLightFalloffExponent(4.0);
#endif // WITH_EDITOR

	const FFilledLightFragments Fragments(*Capsule);

	TestTrue(TEXT("A capsule presents as a point light"), Fragments.LightFragment.LightType == EMassLightType::Point);
	TestEqual(TEXT("SourceRadius"), Fragments.LightFragment.SourceRadius, 4.0f);
	TestEqual(TEXT("SourceLength"), Fragments.LightFragment.SourceLength, 50.0f);
#if WITH_EDITOR
	TestFalse(TEXT("bUseInverseSquaredFalloff"), Fragments.LightFragment.bUseInverseSquaredFalloff != 0);
	TestEqual(TEXT("LightFalloffExponent"), Fragments.LightFragment.LightFalloffExponent, 4.0f);
	TestFalse(TEXT("GetUseInverseSquaredFalloff"), Capsule->GetUseInverseSquaredFalloff());
	TestEqual(TEXT("GetLightFalloffExponent"), Capsule->GetLightFalloffExponent(), 4.0);
#endif // WITH_EDITOR
	TestEqual(TEXT("Intensity"), Fragments.RadianceFragment.Intensity, 250.0f);
	TestEqual(TEXT("AttenuationRadius"), Fragments.InfluenceFragment.AttenuationRadius, 400.0f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentFillFragmentsRectTest, UE_LIGHT_TEST_ROOT ".FillLightFragments.Rect", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentFillFragmentsRectTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	verse::rect_light_component* Rect = NewTransientObject<verse::rect_light_component>();
	Rect->SetIntensity(Eaccessor{}, 300.0);
	Rect->SetAttenuationRadius(Eaccessor{}, TOptional<double>(450.0));
	Rect->SetSourceWidth(Eaccessor{}, 48.0);
	Rect->SetSourceHeight(Eaccessor{}, 32.0);
	Rect->SetBarnDoorAngleDegrees(Eaccessor{}, 45.0);
	Rect->SetBarnDoorLength(Eaccessor{}, 35.0);

	const FFilledLightFragments Fragments(*Rect);

	TestTrue(TEXT("LightType"), Fragments.LightFragment.LightType == EMassLightType::Rect);
	TestEqual(TEXT("SourceWidth"), Fragments.LightFragment.SourceWidth, 48.0f);
	TestEqual(TEXT("SourceHeight"), Fragments.LightFragment.SourceHeight, 32.0f);
	TestEqual(TEXT("BarnDoorAngle"), Fragments.LightFragment.BarnDoorAngle, 45.0f);
	TestEqual(TEXT("BarnDoorLength"), Fragments.LightFragment.BarnDoorLength, 35.0f);
	TestEqual(TEXT("Intensity"), Fragments.RadianceFragment.Intensity, 300.0f);
	TestEqual(TEXT("AttenuationRadius"), Fragments.InfluenceFragment.AttenuationRadius, 450.0f);

	return true;
}

// The runtime API keeps the two angles independent (the SceneGraphTestAll Verse tests pin this); the presentations clamp when they read them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentSpotConeAnglesTest, UE_LIGHT_TEST_ROOT ".SpotConeAnglesStayIndependent", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentSpotConeAnglesTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	verse::spot_light_component* Spot = NewTransientObject<verse::spot_light_component>();

	Spot->SetOuterConeAngleDegrees(Eaccessor{}, 30.0);
	Spot->SetInnerConeAngleDegrees(Eaccessor{}, 45.0);
	TestEqual(TEXT("Setting the inner angle leaves the outer angle alone"), Spot->GetOuterConeAngleDegrees(Eaccessor{}), 30.0);
	TestEqual(TEXT("The inner angle keeps its authored value"), Spot->GetInnerConeAngleDegrees(Eaccessor{}), 45.0);

	const FFilledLightFragments Fragments(*Spot);
	TestEqual(TEXT("The fragment carries the authored inner angle"), Fragments.LightFragment.InnerConeAngle, 45.0f);
	TestEqual(TEXT("The fragment carries the authored outer angle"), Fragments.LightFragment.OuterConeAngle, 30.0f);

	const FVector2f Clamped = UE::Lights::ClampSpotConeAngles(Fragments.LightFragment.InnerConeAngle, Fragments.LightFragment.OuterConeAngle);
	TestTrue(TEXT("The presentation clamps the inner angle to the outer angle"), Clamped.X <= Clamped.Y);

	Spot->SetOuterConeAngleDegrees(Eaccessor{}, 10.0);
	TestEqual(TEXT("Setting the outer angle leaves the inner angle alone"), Spot->GetInnerConeAngleDegrees(Eaccessor{}), 45.0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentLightTypesTest, UE_LIGHT_TEST_ROOT ".LightTypes", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentLightTypesTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	TestTrue(TEXT("Directional"), NewTransientObject<verse::directional_light_component>()->GetLightType() == ESceneGraphLightType::Directional);
	TestTrue(TEXT("Sphere"), NewTransientObject<verse::sphere_light_component>()->GetLightType() == ESceneGraphLightType::Sphere);
	TestTrue(TEXT("Capsule"), NewTransientObject<verse::capsule_light_component>()->GetLightType() == ESceneGraphLightType::Capsule);
	TestTrue(TEXT("Spot"), NewTransientObject<verse::spot_light_component>()->GetLightType() == ESceneGraphLightType::Spot);
	TestTrue(TEXT("Rect"), NewTransientObject<verse::rect_light_component>()->GetLightType() == ESceneGraphLightType::Rect);

	for (uint8 LightTypeIndex = 0; LightTypeIndex < static_cast<uint8>(ESceneGraphLightType::Num); ++LightTypeIndex)
	{
		TestNotNull(TEXT("Every light type has a proxy actor class"), ALightProxyActor::GetProxyActorClass(static_cast<ESceneGraphLightType>(LightTypeIndex)).Get());
	}
	TestTrue(TEXT("Sphere and capsule share the point light proxy"),
		ALightProxyActor::GetProxyActorClass(ESceneGraphLightType::Sphere) == APointLightProxyActor::StaticClass()
		&& ALightProxyActor::GetProxyActorClass(ESceneGraphLightType::Capsule) == APointLightProxyActor::StaticClass());
	TestTrue(TEXT("Spot proxy"), ALightProxyActor::GetProxyActorClass(ESceneGraphLightType::Spot) == ASpotLightProxyActor::StaticClass());
	TestTrue(TEXT("Rect proxy"), ALightProxyActor::GetProxyActorClass(ESceneGraphLightType::Rect) == ARectLightProxyActor::StaticClass());
	TestTrue(TEXT("Directional proxy"), ALightProxyActor::GetProxyActorClass(ESceneGraphLightType::Directional) == ADirectionalLightProxyActor::StaticClass());

	return true;
}

#if WITH_EDITOR

// A component that comes from a prefab is saved as its recorded changes only, so a light switched on or off has to record one.
// A call that changes nothing records none: a recorded change stops the component from following its prefab.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightEntityComponentEnableDisableRecordTest, UE_LIGHT_TEST_ROOT ".EnableDisableRecordTheChange", LightEntityComponentTests::TestFlags)
bool FLightEntityComponentEnableDisableRecordTest::RunTest(const FString& Parameters)
{
	using namespace LightEntityComponentTests;

	// Override events are only sent in the editor: a game run of the editor binary records nothing.
	if (!GIsEditor)
	{
		return true;
	}

	const FProperty* EnabledProperty = verse::light_component::StaticClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(TEXTVIEW("Enabled")));
	UTEST_NOT_NULL(TEXT("The Enabled property of the light component class"), EnabledProperty);
	const FPropertyVisitorPath EnabledPath{ FPropertyVisitorInfo(EnabledProperty) };

	FOverridableManager& Overrides = FOverridableManager::Get();

	verse::spot_light_component* SwitchedOff = NewTransientObject<verse::spot_light_component>();
	Overrides.Enable(SwitchedOff);
	UTEST_TRUE(TEXT("A new light has no recorded change of Enabled"), Overrides.GetOverriddenPropertyOperation(SwitchedOff, EnabledPath) == EOverriddenPropertyOperation::None);
	SwitchedOff->Enable();
	TestTrue(TEXT("Enable on a light that is on records nothing"), Overrides.GetOverriddenPropertyOperation(SwitchedOff, EnabledPath) == EOverriddenPropertyOperation::None);
	SwitchedOff->Disable();
	TestFalse(TEXT("Disable switches the light off"), SwitchedOff->IsEnabledNativeEditor());
	TestTrue(TEXT("Disable records the change of Enabled"), Overrides.GetOverriddenPropertyOperation(SwitchedOff, EnabledPath) != EOverriddenPropertyOperation::None);

	// A change is recorded even on an object that does not record its changes yet, so the switch off is cleared from the
	// record to get a light that is off with nothing recorded.
	verse::spot_light_component* SwitchedOn = NewTransientObject<verse::spot_light_component>();
	Overrides.Enable(SwitchedOn);
	SwitchedOn->Disable();
	Overrides.ClearOverriddenProperty(SwitchedOn, EnabledPath);
	UTEST_TRUE(TEXT("A light that is off has no recorded change of Enabled once its record is cleared"), Overrides.GetOverriddenPropertyOperation(SwitchedOn, EnabledPath) == EOverriddenPropertyOperation::None);
	UTEST_FALSE(TEXT("Clearing the record leaves the light off"), SwitchedOn->IsEnabledNativeEditor());
	SwitchedOn->Disable();
	TestTrue(TEXT("Disable on a light that is off records nothing"), Overrides.GetOverriddenPropertyOperation(SwitchedOn, EnabledPath) == EOverriddenPropertyOperation::None);
	SwitchedOn->Enable();
	TestTrue(TEXT("Enable switches the light on"), SwitchedOn->IsEnabledNativeEditor());
	TestTrue(TEXT("Enable records the change of Enabled"), Overrides.GetOverriddenPropertyOperation(SwitchedOn, EnabledPath) != EOverriddenPropertyOperation::None);

	return true;
}

#endif // WITH_EDITOR

#undef UE_LIGHT_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
