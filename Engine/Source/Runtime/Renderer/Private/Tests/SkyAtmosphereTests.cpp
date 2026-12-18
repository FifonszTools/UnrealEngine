// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentRecreateRenderStateContext.h"
#include "Components/ChildActorComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/Level.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Engine/SkyLight.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "LightSceneInfo.h"
#include "Lights/LightSceneProxy.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "PathTracing.h"
#include "ReadOnlyCVARCache.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "RenderingThread.h"
#include "SkyAtmosphereSceneProxy.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "SkyAtmosphereRendering.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpression.h"
#include "Rendering/StaticLightingSystemInterface.h"
#endif

#define UE_SKY_ATMOSPHERE_TEST_ROOT "System.Renderer.SkyAtmosphere"

#define UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(TestClass, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, UE_SKY_ATMOSPHERE_TEST_ROOT ".StateStream." TestName, SkyAtmosphereTests::TestFlags)

// The scene side of sky atmosphere, read back from the renderer after each scene update. The renderer draws the most recently registered atmosphere only.
namespace SkyAtmosphereTests
{

using namespace UE::Renderer::Tests;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

constexpr float Exact = 0.0f;



/** False, after reporting the error, when the registered component has no entity. */
bool ExpectEntity(FAutomationTestBase& Test, const USkyAtmosphereComponent& Component)
{
	return Test.TestTrue(TEXT("The registered atmosphere has an entity"), Component.HasStateStreamHandle());
}

/** What the renderer holds for its sky atmosphere: the active proxy (the most recently registered), its render info and the atmosphere lights. */
struct FAtmosphereState
{
	bool bHasSkyAtmosphere = false;
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = nullptr;
	const FSkyAtmosphereSceneProxy* Proxy = nullptr;
	uint32 PathTracingInvalidations = 0;
	/** Differences between the uniform buffer parameters and the active proxy's setup, empty when they match. */
	FString UniformMismatch;

	TOptional<FAtmosphereSetup> Setup;
	/** TraceSampleCountScale, which the tests use to tell atmospheres apart. */
	float Tag = 0.0f;
	FLinearColor SkyLuminanceFactor = FLinearColor::Transparent;
	FLinearColor SkyAndAerialPerspectiveLuminanceFactor = FLinearColor::Transparent;
	float AerialPespectiveViewDistanceScale = 0.0f;
	float HeightFogContribution = 0.0f;
	float AerialPerspectiveStartDepthKm = 0.0f;
	bool bHoldout = false;
	bool bRenderInMainPass = false;
	bool bStaticLightingBuilt = false;
	/** Zero where the light direction is not overridden. */
	FVector LightDirections[NUM_ATMOSPHERE_LIGHTS] = {};

	uint32 CachedLUTsVersion = 0;
	int32 NumUncachedStaticLightingInteractions = 0;
	FLightComponentId AtmosphereLights[NUM_ATMOSPHERE_LIGHTS];
	FLinearColor TransmittanceTowardSun[NUM_ATMOSPHERE_LIGHTS] = { FLinearColor::Transparent, FLinearColor::Transparent };
};

#define UE_SKY_ATMOSPHERE_UNIFORM_MEMBERS(Op) \
	Op(MultiScatteringFactor) Op(BottomRadiusKm) Op(TopRadiusKm) Op(RayleighDensityExpScale) Op(RayleighScattering) Op(MieScattering) \
	Op(MieDensityExpScale) Op(MieExtinction) Op(MiePhaseG) Op(MieAbsorption) Op(AbsorptionDensity0LayerWidth) Op(AbsorptionDensity0ConstantTerm) \
	Op(AbsorptionDensity0LinearTerm) Op(AbsorptionDensity1ConstantTerm) Op(AbsorptionDensity1LinearTerm) Op(AbsorptionExtinction) Op(GroundAlbedo)

#define UE_SKY_ATMOSPHERE_SETUP_MEMBERS(Op) \
	UE_SKY_ATMOSPHERE_UNIFORM_MEMBERS(Op) Op(PlanetCenterKm) Op(TransmittanceMinLightElevationAngle)

template<typename AType, typename BType>
FString DescribeMismatch(const AType& A, const BType& B)
{
	TArray<FString> Members;
#define UE_SKY_ATMOSPHERE_COMPARE(Member) if (!(A.Member == B.Member)) { Members.Add(TEXT(#Member)); }
	UE_SKY_ATMOSPHERE_UNIFORM_MEMBERS(UE_SKY_ATMOSPHERE_COMPARE)
#undef UE_SKY_ATMOSPHERE_COMPARE
	return FString::Join(Members, TEXT(", "));
}

/** Every member of the renderer's setup that differs from the expected one, empty when it has exactly the expected values. */
FString DescribeSetupMismatch(const FAtmosphereSetup& Renderer, const FAtmosphereSetup& Expected)
{
	TArray<FString> Members;
#define UE_SKY_ATMOSPHERE_COMPARE(Member) if (!(Renderer.Member == Expected.Member)) { Members.Add(TEXT(#Member)); }
	UE_SKY_ATMOSPHERE_SETUP_MEMBERS(UE_SKY_ATMOSPHERE_COMPARE)
#undef UE_SKY_ATMOSPHERE_COMPARE
	if (Renderer.GetTransmittanceAndMultiScatteringLUTsVersion() != Expected.GetTransmittanceAndMultiScatteringLUTsVersion())
	{
		Members.Add(TEXT("LUTsVersion"));
	}
	return FString::Join(Members, TEXT(", "));
}

FAtmosphereState ReadAtmosphere(const FSceneSystemTestWorld& World)
{
	FAtmosphereState State;
	World.ReadRenderThread([&State](FScene& Scene)
	{
		const FSkyAtmosphereSceneExtension& Extension = Scene.GetExtension<FSkyAtmosphereSceneExtension>();
		State.bHasSkyAtmosphere = Extension.HasSkyAtmosphere();
		State.SceneInfo = Extension.GetSkyAtmosphereSceneInfo();
		State.CachedLUTsVersion = Extension.GetCachedTransmittanceAndMultiScatteringLUTsVersion();
		State.NumUncachedStaticLightingInteractions = Scene.NumUncachedStaticLightingInteractions;
		State.PathTracingInvalidations = Scene.GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
		for (int32 Index = 0; Index < NUM_ATMOSPHERE_LIGHTS; ++Index)
		{
			if (const FLightSceneInfo* Light = Extension.GetAtmosphereLight(Index))
			{
				State.AtmosphereLights[Index] = Light->Proxy->GetLightComponentId();
				State.TransmittanceTowardSun[Index] = Light->Proxy->GetAtmosphereTransmittanceTowardSun();
			}
		}
		if (!State.SceneInfo)
		{
			return;
		}
		const FSkyAtmosphereSceneProxy& Proxy = State.SceneInfo->GetSkyAtmosphereSceneProxy();
		State.Proxy = &Proxy;
		State.UniformMismatch = DescribeMismatch(*State.SceneInfo->GetAtmosphereShaderParameters(), Proxy.GetAtmosphereSetup());
		State.Setup = Proxy.GetAtmosphereSetup();
		State.Tag = Proxy.GetTraceSampleCountScale();
		State.SkyLuminanceFactor = Proxy.GetSkyLuminanceFactor();
		State.SkyAndAerialPerspectiveLuminanceFactor = Proxy.GetSkyAndAerialPerspectiveLuminanceFactor();
		State.AerialPespectiveViewDistanceScale = Proxy.GetAerialPespectiveViewDistanceScale();
		State.HeightFogContribution = Proxy.GetHeightFogContribution();
		State.AerialPerspectiveStartDepthKm = Proxy.GetAerialPerspectiveStartDepthKm();
		State.bHoldout = Proxy.IsHoldout();
		State.bRenderInMainPass = Proxy.IsRenderedInMainPass();
		State.bStaticLightingBuilt = Proxy.IsStaticLightingBuilt();
		for (int32 Index = 0; Index < NUM_ATMOSPHERE_LIGHTS; ++Index)
		{
			State.LightDirections[Index] = Proxy.GetAtmosphereLightDirection(Index, FVector::ZeroVector);
		}
	});
	return State;
}

/** Ends the frame and reads the renderer's atmosphere, which must be Component's, with consistent render info. */
bool ReadActiveAtmosphere(FAutomationTestBase& Test, const FSceneSystemTestWorld& World, const USkyAtmosphereComponent& Component, FAtmosphereState& OutState)
{
	World.UpdateScene();
	if (!ExpectEntity(Test, Component))
	{
		return false;
	}
	OutState = ReadAtmosphere(World);
	if (!OutState.bHasSkyAtmosphere || !OutState.Setup.IsSet())
	{
		Test.AddError(TEXT("Expected a sky atmosphere in the scene, found none"));
		return false;
	}
	if (OutState.Tag != Component.TraceSampleCountScale)
	{
		Test.AddError(FString::Printf(TEXT("Expected the atmosphere tagged %.0f in use, found %.0f"), Component.TraceSampleCountScale, OutState.Tag));
		return false;
	}
	Test.TestEqual(TEXT("The atmosphere uniform buffer parameters are those of the atmosphere in use"), OutState.UniformMismatch, FString());
	return true;
}

/** Ends the frame and checks the renderer has exactly the component's current setup. */
bool ExpectComponentSetup(FAutomationTestBase& Test, const FSceneSystemTestWorld& World, const USkyAtmosphereComponent& Component, const TCHAR* What, FAtmosphereState& OutState)
{
	if (!ReadActiveAtmosphere(Test, World, Component, OutState))
	{
		return false;
	}
	// FAtmosphereSetup(Component) runs the renderer's own init code, so two members are also checked against the component directly.
	Test.TestEqual(FString::Printf(TEXT("%s: the renderer's bottom radius is the component's"), What), OutState.Setup->BottomRadiusKm, Component.BottomRadius, Exact);
	Test.TestEqual(FString::Printf(TEXT("%s: the renderer's Mie phase is the component's anisotropy"), What), OutState.Setup->MiePhaseG, Component.MieAnisotropy, Exact);
	return Test.TestEqual(FString::Printf(TEXT("%s: the renderer's setup differs from the component in"), What), DescribeSetupMismatch(*OutState.Setup, FAtmosphereSetup(Component)), FString());
}

/** Ends the frame; the tag of the atmosphere the renderer uses, "none" without one. */
FString ReadActiveName(const FSceneSystemTestWorld& World, const TMap<float, FString>& Names)
{
	World.UpdateScene();
	const FAtmosphereState State = ReadAtmosphere(World);
	if (!State.bHasSkyAtmosphere)
	{
		return TEXT("none");
	}
	const FString* Name = Names.Find(State.Tag);
	return Name ? *Name : FString(TEXT("?"));
}

/** Ends the frame; true when the renderer has no atmosphere, which also proves no stale proxy is left in the scene. */
bool ReadIsEmpty(const FSceneSystemTestWorld& World)
{
	World.UpdateScene();
	return !ReadAtmosphere(World).bHasSkyAtmosphere;
}

/**
 * The root of a new actor. Configure runs before the component registers, so the atmosphere is added once, with its configuration
 * (a deferred actor spawn registers its components before FinishSpawning). The tag changes the ray marching sample count, so captures keep the default.
 */
USkyAtmosphereComponent* SpawnAtmosphere(const FSceneSystemTestWorld& World, float Tag = 1.0f, const FVector& Location = FVector::ZeroVector, TFunction<void(USkyAtmosphereComponent&)> Configure = nullptr)
{
	AActor* Owner = World.GetWorld()->SpawnActor<AActor>();
	if (!Owner)
	{
		return nullptr;
	}
	USkyAtmosphereComponent* Atmosphere = NewObject<USkyAtmosphereComponent>(Owner);
	Owner->SetRootComponent(Atmosphere);
	Atmosphere->SetWorldLocation(Location);
	Atmosphere->TraceSampleCountScale = Tag;
	if (Configure)
	{
		Configure(*Atmosphere);
	}
	Atmosphere->RegisterComponent();
	return Atmosphere;
}

/** Unshadowed. The light points along Rotation: a spawn rotation is composed with the actor's default light pitch. */
UDirectionalLightComponent* SpawnSun(const FSceneSystemTestWorld& World, const FRotator& Rotation, float Intensity, EComponentMobility::Type Mobility, int32 AtmosphereSunLightIndex = 0)
{
	ADirectionalLight* Actor = World.GetWorld()->SpawnActor<ADirectionalLight>();
	if (!Actor)
	{
		return nullptr;
	}
	UDirectionalLightComponent* Light = CastChecked<UDirectionalLightComponent>(Actor->GetLightComponent());
	Light->SetWorldRotation(Rotation);
	Light->SetMobility(Mobility);
	Light->SetCastShadows(false);
	Light->SetIntensity(Intensity);
	Light->SetAtmosphereSunLightIndex(AtmosphereSunLightIndex);
	return Light;
}

/** Without time slicing a real-time sky light captures every face in each frame, so one frame shows the atmosphere it captured. */
const TCHAR* const SkyLightTimeSliceCVarName = TEXT("r.SkyLight.RealTimeReflectionCapture.TimeSlice");

/** Renders one small frame, which applies the atmosphere to its lights at the start of the render. */
void RenderFrame(const FSceneSystemTestWorld& World)
{
	FFrameCaptureSettings Settings;
	Settings.Size = FIntPoint(32, 18);
	Settings.NumWarmupFrames = 0;
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(SkyLightTimeSliceCVarName, 0);
	Capture.PinCVar(TEXT("r.SkyAtmosphere"), 1);
	Capture.Capture();
}

/** A movable sky light that captures the sky, atmosphere included, in real time. */
ASkyLight* SpawnRealTimeSkyLight(const FSceneSystemTestWorld& World, const FVector& Location = FVector::ZeroVector)
{
	ASkyLight* SkyLight = World.GetWorld()->SpawnActor<ASkyLight>(Location, FRotator::ZeroRotator);
	if (SkyLight)
	{
		SkyLight->GetLightComponent()->SetMobility(EComponentMobility::Movable);
		SkyLight->GetLightComponent()->SetRealTimeCaptureEnabled(true);
	}
	return SkyLight;
}

/** Unlit, two-sided sky material whose emissive is the aerial perspective at the pixel, so in a real-time sky light capture it shows the capture's aerial perspective LUT. */
UMaterial* CreateAerialPerspectiveSkyMaterial()
{
#if WITH_EDITOR
	UClass* AerialPerspectiveClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.MaterialExpressionSkyAtmosphereAerialPerspective"));
	if (!AerialPerspectiveClass)
	{
		return nullptr;
	}
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	Material->bIsSky = true;
	Material->TwoSided = true;
	Material->SetShadingModel(MSM_Unlit);
	UMaterialExpression* AerialPerspective = NewObject<UMaterialExpression>(Material, AerialPerspectiveClass);
	AerialPerspective->Material = Material;
	Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(AerialPerspective);
	Material->GetEditorOnlyData()->EmissiveColor.Connect(0, AerialPerspective);
	Material->PostEditChange();
	return Material;
#else
	return nullptr;
#endif
}

AStaticMeshActor* SpawnSkyDome(const FSceneSystemTestWorld& World, UMaterial* Material, const FVector& Location, double Size)
{
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	AStaticMeshActor* SkyDome = Material && Mesh ? World.GetWorld()->SpawnActor<AStaticMeshActor>(Location, FRotator::ZeroRotator) : nullptr;
	if (SkyDome)
	{
		UStaticMeshComponent* Component = SkyDome->GetStaticMeshComponent();
		Component->SetMobility(EComponentMobility::Movable);
		Component->SetStaticMesh(Mesh);
		Component->SetWorldScale3D(FVector(Size / 100.0));
		Component->SetMaterial(0, Material);
	}
	return SkyDome;
}

FString DescribeColor(const FLinearColor& Color)
{
	return FString::Printf(TEXT("(%.5f, %.5f, %.5f)"), Color.R, Color.G, Color.B);
}

bool IsNearlyColor(const FLinearColor& A, const FLinearColor& B)
{
	constexpr float Tolerance = 1.0e-4f;
	return FMath::IsNearlyEqual(A.R, B.R, Tolerance) && FMath::IsNearlyEqual(A.G, B.G, Tolerance) && FMath::IsNearlyEqual(A.B, B.B, Tolerance);
}

} // namespace SkyAtmosphereTests

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereAddRemoveTest, "AddAndRemove")
bool FSkyAtmosphereAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UTEST_TRUE(TEXT("A new scene has no sky atmosphere"), ReadIsEmpty(World));

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f, FVector(10.0, 20.0, 30.0));
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	UTEST_EQUAL(TEXT("The default atmosphere keeps the planet top at the absolute world origin"), Atmosphere->TransformMode, ESkyAtmosphereTransformMode::PlanetTopAtAbsoluteWorldOrigin);

	FAtmosphereState State;
	UTEST_TRUE(TEXT("Registering adds the atmosphere with the component's setup"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Registered"), State));
	TestNotNull(TEXT("The scene interface reports the render info"), World.GetScene().GetSkyAtmosphereSceneInfo());
	TestEqual(TEXT("The ground radius is in kilometers"), State.Setup->BottomRadiusKm, Atmosphere->BottomRadius, Exact);
	TestEqual(TEXT("The top radius is the ground radius plus the atmosphere height"), State.Setup->TopRadiusKm, Atmosphere->BottomRadius + Atmosphere->AtmosphereHeight, Exact);
	TestEqual(TEXT("The planet top sits at the world origin, whatever the component location"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, -Atmosphere->BottomRadius));
	TestEqual(TEXT("The Mie phase is the anisotropy"), State.Setup->MiePhaseG, Atmosphere->MieAnisotropy, Exact);
	TestEqual(TEXT("The aerial perspective start depth is sent in kilometers unchanged"), State.AerialPerspectiveStartDepthKm, Atmosphere->AerialPerspectiveStartDepth, Exact);
	TestEqual(TEXT("Sky luminance factor"), State.SkyLuminanceFactor, Atmosphere->SkyLuminanceFactor);
	TestEqual(TEXT("Height fog contribution"), State.HeightFogContribution, Atmosphere->HeightFogContribution, Exact);
	TestTrue(TEXT("Rendered in the main pass by default"), State.bRenderInMainPass);
	TestFalse(TEXT("Not a holdout by default"), State.bHoldout);
	TestTrue(TEXT("Without lights requiring a lighting build the atmosphere counts as built"), State.bStaticLightingBuilt);
	TestEqual(TEXT("No light direction is overridden"), State.LightDirections[0], FVector::ZeroVector);
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = State.SceneInfo;

	Atmosphere->UnregisterComponent();
	TestTrue(TEXT("Unregistering removes the atmosphere"), ReadIsEmpty(World));
	TestNull(TEXT("The scene interface reports no render info"), World.GetScene().GetSkyAtmosphereSceneInfo());
	Atmosphere->OverrideAtmosphereLightDirection(0, FVector(0.0, 0.0, 1.0));
	TestFalse(TEXT("A light direction override of an unregistered atmosphere is dropped"), Atmosphere->IsAtmosphereLightDirectionOverriden(0));

	// The render info outlives the last atmosphere, so its cached LUTs survive a remove and add.
	Atmosphere->RegisterComponent();
	UTEST_TRUE(TEXT("Registering again adds the atmosphere again"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The scene reuses its render info for the next atmosphere"), State.SceneInfo, SceneInfo);
	TestEqual(TEXT("Registered again, the atmosphere has no light direction override"), State.LightDirections[0], FVector::ZeroVector);

	World.GetWorld()->DestroyActor(Atmosphere->GetOwner());
	TestTrue(TEXT("Destroying the actor removes the atmosphere"), ReadIsEmpty(World));
	return true;
}

// Each setting reaches the renderer in its own field: distinct values catch a swapped or dropped copy, which comparing against FAtmosphereSetup(Component) cannot.
UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereParametersMappingTest, "ParametersMapping")
bool FSkyAtmosphereParametersMappingTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	USkyAtmosphereComponent* C = NewObject<USkyAtmosphereComponent>(GetTransientPackage());
	C->BottomRadius = 6001.0f;
	C->AtmosphereHeight = 61.0f;
	C->MultiScatteringFactor = 0.71f;
	C->GroundAlbedo = FColor(10, 20, 30);
	C->RayleighScatteringScale = 0.031f;
	C->RayleighScattering = FLinearColor(0.11f, 0.12f, 0.13f);
	C->RayleighExponentialDistribution = 8.1f;
	C->MieScatteringScale = 0.041f;
	C->MieScattering = FLinearColor(0.21f, 0.22f, 0.23f);
	C->MieAbsorptionScale = 0.051f;
	C->MieAbsorption = FLinearColor(0.31f, 0.32f, 0.33f);
	C->MieAnisotropy = 0.61f;
	C->MieExponentialDistribution = 1.21f;
	C->OtherAbsorptionScale = 0.0021f;
	C->OtherAbsorption = FLinearColor(0.41f, 0.42f, 0.43f);
	C->OtherTentDistribution.TipAltitude = 24.0f;
	C->OtherTentDistribution.TipValue = 0.9f;
	C->OtherTentDistribution.Width = 13.0f;
	C->SkyLuminanceFactor = FLinearColor(1.1f, 1.2f, 1.3f);
	C->SkyAndAerialPerspectiveLuminanceFactor = FLinearColor(1.4f, 1.5f, 1.6f);
	C->AerialPespectiveViewDistanceScale = 1.7f;
	C->HeightFogContribution = 0.81f;
	C->TransmittanceMinLightElevationAngle = -11.0f;
	C->AerialPerspectiveStartDepth = 0.21f;
	C->TraceSampleCountScale = 3.0f;
	C->bHoldout = 1;
	C->bRenderInMainPass = 0;

	const UE::StateStream::SkyAtmosphere::FParametersComponent P = C->GetStateStreamParameters();
	TestEqual(TEXT("BottomRadius"), P.BottomRadius, C->BottomRadius, Exact);
	TestEqual(TEXT("AtmosphereHeight"), P.AtmosphereHeight, C->AtmosphereHeight, Exact);
	TestEqual(TEXT("MultiScatteringFactor"), P.MultiScatteringFactor, C->MultiScatteringFactor, Exact);
	TestEqual(TEXT("GroundAlbedo is the linear color of the sRGB albedo"), P.GroundAlbedo, FLinearColor(C->GroundAlbedo));
	TestEqual(TEXT("RayleighScatteringScale"), P.RayleighScatteringScale, C->RayleighScatteringScale, Exact);
	TestEqual(TEXT("RayleighScattering"), P.RayleighScattering, C->RayleighScattering);
	TestEqual(TEXT("RayleighExponentialDistribution"), P.RayleighExponentialDistribution, C->RayleighExponentialDistribution, Exact);
	TestEqual(TEXT("MieScatteringScale"), P.MieScatteringScale, C->MieScatteringScale, Exact);
	TestEqual(TEXT("MieScattering"), P.MieScattering, C->MieScattering);
	TestEqual(TEXT("MieAbsorptionScale"), P.MieAbsorptionScale, C->MieAbsorptionScale, Exact);
	TestEqual(TEXT("MieAbsorption"), P.MieAbsorption, C->MieAbsorption);
	TestEqual(TEXT("MieAnisotropy"), P.MieAnisotropy, C->MieAnisotropy, Exact);
	TestEqual(TEXT("MieExponentialDistribution"), P.MieExponentialDistribution, C->MieExponentialDistribution, Exact);
	TestEqual(TEXT("OtherAbsorptionScale"), P.OtherAbsorptionScale, C->OtherAbsorptionScale, Exact);
	TestEqual(TEXT("OtherAbsorption"), P.OtherAbsorption, C->OtherAbsorption);
	TestEqual(TEXT("OtherTentTipAltitude"), P.OtherTentTipAltitude, C->OtherTentDistribution.TipAltitude, Exact);
	TestEqual(TEXT("OtherTentTipValue"), P.OtherTentTipValue, C->OtherTentDistribution.TipValue, Exact);
	TestEqual(TEXT("OtherTentWidth"), P.OtherTentWidth, C->OtherTentDistribution.Width, Exact);
	TestEqual(TEXT("SkyLuminanceFactor"), P.SkyLuminanceFactor, C->SkyLuminanceFactor);
	TestEqual(TEXT("SkyAndAerialPerspectiveLuminanceFactor"), P.SkyAndAerialPerspectiveLuminanceFactor, C->SkyAndAerialPerspectiveLuminanceFactor);
	TestEqual(TEXT("AerialPespectiveViewDistanceScale"), P.AerialPespectiveViewDistanceScale, C->AerialPespectiveViewDistanceScale, Exact);
	TestEqual(TEXT("HeightFogContribution"), P.HeightFogContribution, C->HeightFogContribution, Exact);
	TestEqual(TEXT("TransmittanceMinLightElevationAngle"), P.TransmittanceMinLightElevationAngle, C->TransmittanceMinLightElevationAngle, Exact);
	TestEqual(TEXT("AerialPerspectiveStartDepth"), P.AerialPerspectiveStartDepth, C->AerialPerspectiveStartDepth, Exact);
	TestEqual(TEXT("TraceSampleCountScale"), P.TraceSampleCountScale, C->TraceSampleCountScale, Exact);
	TestTrue(TEXT("bHoldout"), P.bHoldout);
	TestFalse(TEXT("bRenderInMainPass"), P.bRenderInMainPass);

	// The tent: its tip is the layer boundary, its slope the tip value over the width.
	const FAtmosphereSetup Setup(*C);
	TestEqual(TEXT("The tent tip altitude is the absorption layer width"), Setup.AbsorptionDensity0LayerWidth, 24.0f, Exact);
	TestEqual(TEXT("The tent rises at the tip value over the width"), Setup.AbsorptionDensity0LinearTerm, 0.9f / 13.0f, 1.e-6f);
	TestEqual(TEXT("The tent falls at the tip value over the width"), Setup.AbsorptionDensity1LinearTerm, -0.9f / 13.0f, 1.e-6f);
	TestEqual(TEXT("The top radius is the ground radius plus the atmosphere height"), Setup.TopRadiusKm, 6062.0f, Exact);
	TestEqual(TEXT("The Mie phase is the anisotropy"), Setup.MiePhaseG, 0.61f, Exact);
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmospherePropertyUpdateTest, "PropertyUpdates")
bool FSkyAtmospherePropertyUpdateTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = State.SceneInfo;
	const uint32 DefaultLUTsVersion = State.Setup->GetTransmittanceAndMultiScatteringLUTsVersion();

	struct FSetterCase
	{
		const TCHAR* Name;
		TFunction<void(USkyAtmosphereComponent&)> Set;
	};
	const FSetterCase SetterCases[] =
	{
		{ TEXT("SetBottomRadius"), [](USkyAtmosphereComponent& C) { C.SetBottomRadius(6000.0f); } },
		{ TEXT("SetGroundAlbedo"), [](USkyAtmosphereComponent& C) { C.SetGroundAlbedo(FColor(10, 200, 30)); } },
		{ TEXT("SetAtmosphereHeight"), [](USkyAtmosphereComponent& C) { C.SetAtmosphereHeight(80.0f); } },
		{ TEXT("SetMultiScatteringFactor"), [](USkyAtmosphereComponent& C) { C.SetMultiScatteringFactor(0.5f); } },
		{ TEXT("SetRayleighScatteringScale"), [](USkyAtmosphereComponent& C) { C.SetRayleighScatteringScale(0.05f); } },
		{ TEXT("SetRayleighScattering"), [](USkyAtmosphereComponent& C) { C.SetRayleighScattering(FLinearColor(0.3f, 0.5f, 0.9f)); } },
		{ TEXT("SetRayleighExponentialDistribution"), [](USkyAtmosphereComponent& C) { C.SetRayleighExponentialDistribution(6.0f); } },
		{ TEXT("SetMieScatteringScale"), [](USkyAtmosphereComponent& C) { C.SetMieScatteringScale(0.01f); } },
		{ TEXT("SetMieScattering"), [](USkyAtmosphereComponent& C) { C.SetMieScattering(FLinearColor(0.9f, 0.8f, 0.7f)); } },
		{ TEXT("SetMieAbsorptionScale"), [](USkyAtmosphereComponent& C) { C.SetMieAbsorptionScale(0.002f); } },
		{ TEXT("SetMieAbsorption"), [](USkyAtmosphereComponent& C) { C.SetMieAbsorption(FLinearColor(0.6f, 0.7f, 0.8f)); } },
		{ TEXT("SetMieAnisotropy"), [](USkyAtmosphereComponent& C) { C.SetMieAnisotropy(0.6f); } },
		{ TEXT("SetMieExponentialDistribution"), [](USkyAtmosphereComponent& C) { C.SetMieExponentialDistribution(2.0f); } },
		{ TEXT("SetOtherAbsorptionScale"), [](USkyAtmosphereComponent& C) { C.SetOtherAbsorptionScale(0.003f); } },
		{ TEXT("SetOtherAbsorption"), [](USkyAtmosphereComponent& C) { C.SetOtherAbsorption(FLinearColor(0.2f, 1.0f, 0.1f)); } },
		{ TEXT("SetTransmittanceMinLightElevationAngle"), [](USkyAtmosphereComponent& C) { C.SetTransmittanceMinLightElevationAngle(-10.0f); } },
	};
	for (const FSetterCase& Case : SetterCases)
	{
		Case.Set(*Atmosphere);
		UTEST_TRUE(Case.Name, ExpectComponentSetup(*this, World, *Atmosphere, Case.Name, State));
	}
	TestNotEqual(TEXT("Scattering changes give the setup a new LUT version"), State.Setup->GetTransmittanceAndMultiScatteringLUTsVersion(), DefaultLUTsVersion);
	TestEqual(TEXT("The planet top stays at the world origin with the new radius"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, -6000.0));

	// Scattering coefficients are clamped to be positive on the component, before they reach the renderer.
	Atmosphere->SetRayleighScattering(FLinearColor(-1.0f, 0.5f, 0.9f));
	TestEqual(TEXT("A negative scattering is clamped on the component"), Atmosphere->RayleighScattering.R, 0.0f);
	UTEST_TRUE(TEXT("Clamped scattering"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Clamped scattering"), State));
	TestEqual(TEXT("The renderer gets the clamped scattering"), State.Setup->RayleighScattering.R, 0.0f);

	const uint32 LUTsVersion = State.Setup->GetTransmittanceAndMultiScatteringLUTsVersion();
	Atmosphere->SetSkyLuminanceFactor(FLinearColor(2.0f, 1.0f, 0.5f));
	Atmosphere->SetSkyAndAerialPerspectiveLuminanceFactor(FLinearColor(0.5f, 1.0f, 2.0f));
	Atmosphere->SetAerialPespectiveViewDistanceScale(3.0f);
	Atmosphere->SetAerialPerspectiveStartDepth(2.0f);
	Atmosphere->SetHeightFogContribution(0.25f);
	Atmosphere->SetHoldout(true);
	Atmosphere->SetRenderInMainPass(false);
	UTEST_TRUE(TEXT("Art direction settings update the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("Sky luminance factor"), State.SkyLuminanceFactor, FLinearColor(2.0f, 1.0f, 0.5f));
	TestEqual(TEXT("Sky and aerial perspective luminance factor"), State.SkyAndAerialPerspectiveLuminanceFactor, FLinearColor(0.5f, 1.0f, 2.0f));
	TestEqual(TEXT("Aerial perspective view distance scale"), State.AerialPespectiveViewDistanceScale, 3.0f, Exact);
	TestEqual(TEXT("Aerial perspective start depth"), State.AerialPerspectiveStartDepthKm, 2.0f, Exact);
	TestEqual(TEXT("Height fog contribution"), State.HeightFogContribution, 0.25f, Exact);
	TestTrue(TEXT("Holdout"), State.bHoldout);
	TestFalse(TEXT("Render in main pass"), State.bRenderInMainPass);
	TestEqual(TEXT("Art direction settings keep the LUT version"), State.Setup->GetTransmittanceAndMultiScatteringLUTsVersion(), LUTsVersion);
	TestEqual(TEXT("Updates reuse the scene's render info"), State.SceneInfo, SceneInfo);

	// The renderer holds a snapshot: a property written without a render state update is not seen until one happens.
	Atmosphere->MieAnisotropy = 0.3f;
	Atmosphere->OtherTentDistribution.TipAltitude = 40.0f;
	Atmosphere->TraceSampleCountScale = 2.0f;
	World.UpdateScene();
	State = ReadAtmosphere(World);
	TestEqual(TEXT("A plain property write does not reach the renderer"), State.Tag, 1.0f);
	TestNotEqual(TEXT("A plain property write leaves the renderer's setup as it was"), State.Setup ? State.Setup->MiePhaseG : 0.0f, 0.3f);
	Atmosphere->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("MarkRenderStateDirty sends the written properties"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("MarkRenderStateDirty"), State));
	TestEqual(TEXT("The written anisotropy reaches the renderer"), State.Setup->MiePhaseG, 0.3f, Exact);

	Atmosphere->UnregisterComponent();
	TestTrue(TEXT("After every update one unregister empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereTransformTest, "TransformAndTransformMode")
bool FSkyAtmosphereTransformTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f, FVector(100000.0, 0.0, 0.0));
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = State.SceneInfo;
	const double Radius = Atmosphere->BottomRadius;

	Atmosphere->SetWorldLocation(FVector(200000.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("A move keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("With the planet top at the absolute world origin a move changes nothing"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, -Radius));

	// A transform mode written as a property reaches the renderer with the next transform update, without a render state update.
	Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
	Atmosphere->SetWorldLocation(FVector(100000.0, 300000.0, 50000.0));
	UTEST_TRUE(TEXT("A move after a transform mode write keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The planet top follows the component (1 km = 100000 cm)"), State.Setup->PlanetCenterKm, FVector(1.0, 3.0, 0.5 - Radius));
	TestEqual(TEXT("A move updates the atmosphere in place"), State.SceneInfo, SceneInfo);

	Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	Atmosphere->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("A transform mode write and MarkRenderStateDirty keep the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The planet center is at the component"), State.Setup->PlanetCenterKm, FVector(1.0, 3.0, 0.5));

	Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
	Atmosphere->SetBottomRadius(5000.0f);
	UTEST_TRUE(TEXT("A radius change keeps the atmosphere"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Radius change"), State));
	TestEqual(TEXT("A radius change moves the planet center below its top"), State.Setup->PlanetCenterKm, FVector(1.0, 3.0, 0.5 - 5000.0));

	// A transform update is applied to the proxy's own setup: a radius written as a property is not used until the render state updates.
	Atmosphere->BottomRadius = 4000.0f;
	Atmosphere->SetWorldLocation(FVector(0.0, 0.0, 100000.0));
	UTEST_TRUE(TEXT("A move after a radius write keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("A move places the planet with the radius the renderer has"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, 1.0 - 5000.0));
	TestEqual(TEXT("A move does not send the written radius"), State.Setup->BottomRadiusKm, 5000.0f, Exact);
	Atmosphere->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("MarkRenderStateDirty sends the radius"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("MarkRenderStateDirty"), State));
	TestEqual(TEXT("MarkRenderStateDirty places the planet with the written radius"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, 1.0 - 4000.0));

#if WITH_EDITOR
	FProperty* TransformModeProperty = FindFProperty<FProperty>(USkyAtmosphereComponent::StaticClass(), GET_MEMBER_NAME_CHECKED(USkyAtmosphereComponent, TransformMode));
	UTEST_NOT_NULL(TEXT("The transform mode property exists"), TransformModeProperty);
	Atmosphere->PreEditChange(TransformModeProperty);
	Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtAbsoluteWorldOrigin;
	FPropertyChangedEvent TransformModeChanged(TransformModeProperty, EPropertyChangeType::ValueSet);
	Atmosphere->PostEditChangeProperty(TransformModeChanged);
	UTEST_TRUE(TEXT("Editing the transform mode keeps the atmosphere"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Transform mode edit"), State));
	TestEqual(TEXT("Editing the transform mode places the planet top at the world origin"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, -4000.0));
#endif

	Atmosphere->UnregisterComponent();

	// An attached atmosphere's world transform differs from its relative one: creation, a parent move and a recreate must all use the world transform.
	AActor* Owner = World.GetWorld()->SpawnActor<AActor>();
	UTEST_NOT_NULL(TEXT("The owner of the attached atmosphere spawns"), Owner);
	USceneComponent* Parent = NewObject<USceneComponent>(Owner);
	Owner->SetRootComponent(Parent);
	Parent->SetWorldLocation(FVector(100000.0, 0.0, 0.0));
	Parent->RegisterComponent();
	USkyAtmosphereComponent* Attached = NewObject<USkyAtmosphereComponent>(Owner);
	Attached->SetupAttachment(Parent);
	Attached->SetRelativeLocation(FVector(0.0, 200000.0, 0.0));
	Attached->TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	Attached->RegisterComponent();
	UTEST_TRUE(TEXT("The attached atmosphere is added"), ExpectComponentSetup(*this, World, *Attached, TEXT("Attached"), State));
	TestEqual(TEXT("The planet center of an attached atmosphere is at its world location"), State.Setup->PlanetCenterKm, FVector(1.0, 2.0, 0.0));
	Parent->SetWorldLocation(FVector(300000.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("Moving the parent keeps the attached atmosphere"), ExpectComponentSetup(*this, World, *Attached, TEXT("Parent moved"), State));
	TestEqual(TEXT("Moving the parent moves the planet center"), State.Setup->PlanetCenterKm, FVector(3.0, 2.0, 0.0));
	Attached->SetMieAnisotropy(0.5f);
	UTEST_TRUE(TEXT("An update keeps the attached atmosphere"), ExpectComponentSetup(*this, World, *Attached, TEXT("Attached updated"), State));
	TestEqual(TEXT("Recreated, the attached atmosphere keeps its planet center at its world location"), State.Setup->PlanetCenterKm, FVector(3.0, 2.0, 0.0));
	Attached->UnregisterComponent();

	TestTrue(TEXT("Transform updates leave nothing behind"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereWorldOriginTest, "WorldOriginShift")
bool FSkyAtmosphereWorldOriginTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Absolute = SpawnAtmosphere(World, 1.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* Centered = SpawnAtmosphere(World, 2.0f, FVector(300000.0, 0.0, 0.0), [](USkyAtmosphereComponent& C)
	{
		C.TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	});
	UTEST_NOT_NULL(TEXT("The first atmosphere spawns"), Absolute);
	UTEST_NOT_NULL(TEXT("The second atmosphere spawns"), Centered);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The last atmosphere is in use"), ReadActiveAtmosphere(*this, World, *Centered, State));

	// The scene shifts every atmosphere it has, whatever its transform mode; the components do not send their transform again.
	UTEST_TRUE(TEXT("The world origin moves"), World.GetWorld()->SetNewWorldOrigin(FIntVector(100000, 0, 0)));
	UTEST_TRUE(TEXT("The shifted atmosphere is kept"), ReadActiveAtmosphere(*this, World, *Centered, State));
	TestEqual(TEXT("The planet center keeps its place in the world"), State.Setup->PlanetCenterKm, FVector(2.0, 0.0, 0.0));

	Centered->UnregisterComponent();
	UTEST_TRUE(TEXT("The other atmosphere is in use"), ReadActiveAtmosphere(*this, World, *Absolute, State));
	const double Radius = Absolute->BottomRadius;
	TestEqual(TEXT("An atmosphere not in use is shifted as well, away from the new origin"), State.Setup->PlanetCenterKm, FVector(-1.0, 0.0, -Radius));

	// The next transform update recomputes the planet from the transform mode, which drops the shift.
	Absolute->SetWorldLocation(FVector(0.0, 0.0, 10.0));
	UTEST_TRUE(TEXT("A move keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Absolute, State));
	TestEqual(TEXT("After a move the planet top is at the new origin"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, -Radius));

	// The scene consumes what was sent before a shift, then shifts it: an atmosphere sent but not yet consumed is shifted exactly once.
	const auto CenteredAt = [](USkyAtmosphereComponent& C) { C.TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform; };
	USkyAtmosphereComponent* Pending = SpawnAtmosphere(World, 3.0f, FVector(300000.0, 0.0, 0.0), CenteredAt);
	UTEST_NOT_NULL(TEXT("The atmosphere sent before the second shift spawns"), Pending);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The world origin moves again"), World.GetWorld()->SetNewWorldOrigin(FIntVector(200000, 0, 0)));
	UTEST_TRUE(TEXT("The atmosphere sent before the shift is in use"), ReadActiveAtmosphere(*this, World, *Pending, State));
	TestEqual(TEXT("An atmosphere sent before the shift but not yet consumed keeps its place in the world"), State.Setup->PlanetCenterKm, FVector(2.0, 0.0, 0.0));
	USkyAtmosphereComponent* After = SpawnAtmosphere(World, 4.0f, FVector(300000.0, 0.0, 0.0), CenteredAt);
	UTEST_NOT_NULL(TEXT("The atmosphere sent after the shift spawns"), After);
	UTEST_TRUE(TEXT("The atmosphere sent after the shift is in use"), ReadActiveAtmosphere(*this, World, *After, State));
	TestEqual(TEXT("An atmosphere sent after the shift is not shifted"), State.Setup->PlanetCenterKm, FVector(3.0, 0.0, 0.0));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereRecreateTest, "RecreateRenderState")
bool FSkyAtmosphereRecreateTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = State.SceneInfo;

	// Every recreate path must leave exactly one proxy in the scene: one unregister must then empty the scene.
	const auto ExpectSingleAfter = [this, &World, Atmosphere, &State](const TCHAR* What)
	{
		ExpectComponentSetup(*this, World, *Atmosphere, What, State);
		Atmosphere->UnregisterComponent();
		TestTrue(FString::Printf(TEXT("%s leaves a single atmosphere"), What), ReadIsEmpty(World));
		Atmosphere->RegisterComponent();
	};

	Atmosphere->MarkRenderStateDirty();
	ExpectSingleAfter(TEXT("MarkRenderStateDirty"));

	Atmosphere->SetMieAnisotropy(0.5f);
	Atmosphere->MarkRenderStateDirty();
	Atmosphere->SetMieAnisotropy(0.7f);
	Atmosphere->SetWorldLocation(FVector(0.0, 0.0, 300.0));
	Atmosphere->SetRayleighScatteringScale(0.04f);
	UTEST_TRUE(TEXT("Updates and a move within one frame keep the atmosphere"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Several updates in one frame"), State));
	TestEqual(TEXT("The last anisotropy wins"), State.Setup->MiePhaseG, 0.7f, Exact);
	ExpectSingleAfter(TEXT("Several updates in one frame"));

	{
		FComponentRecreateRenderStateContext RecreateContext(Atmosphere);
		TestTrue(TEXT("Inside a recreate context the atmosphere is removed"), ReadIsEmpty(World));
	}
	ExpectSingleAfter(TEXT("A recreate context"));

	Atmosphere->ReregisterComponent();
	ExpectSingleAfter(TEXT("ReregisterComponent"));

	{
		FGlobalComponentRecreateRenderStateContext GlobalRecreateContext;
	}
	ExpectSingleAfter(TEXT("Recreating every render state"));

	UTEST_TRUE(TEXT("The atmosphere is back"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("Every recreate reuses the scene's render info"), State.SceneInfo, SceneInfo);
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereVisibilityTest, "Visibility")
bool FSkyAtmosphereVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Hidden = SpawnAtmosphere(World, 1.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
	{
		C.SetVisibleFlag(false);
	});
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Hidden);
	TestTrue(TEXT("An atmosphere registered hidden is not added"), ReadIsEmpty(World));

	Hidden->SetVisibility(true);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("Showing adds the atmosphere"), ReadActiveAtmosphere(*this, World, *Hidden, State));

	Hidden->SetVisibility(false);
	TestTrue(TEXT("Hiding removes the atmosphere"), ReadIsEmpty(World));

	Hidden->SetMieAnisotropy(0.4f);
	TestTrue(TEXT("An update while hidden does not add the atmosphere"), ReadIsEmpty(World));

	// Without a proxy there is nothing to override: the call is dropped, not kept for later.
	Hidden->OverrideAtmosphereLightDirection(0, FVector(0.0, 0.0, 1.0));
	TestFalse(TEXT("A light direction override while hidden is dropped"), Hidden->IsAtmosphereLightDirectionOverriden(0));

	Hidden->SetVisibility(true);
	UTEST_TRUE(TEXT("Showing adds the atmosphere with the update made while hidden"), ExpectComponentSetup(*this, World, *Hidden, TEXT("Shown"), State));
	TestEqual(TEXT("The shown atmosphere has the update made while hidden"), State.Setup->MiePhaseG, 0.4f, Exact);
	TestEqual(TEXT("The shown atmosphere has no light direction override"), State.LightDirections[0], FVector::ZeroVector);

	Hidden->SetVisibility(false);
	Hidden->SetVisibility(true);
	UTEST_TRUE(TEXT("Hiding and showing within one frame keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Hidden, State));
	Hidden->UnregisterComponent();
	TestTrue(TEXT("Hiding and showing within one frame leaves a single atmosphere"), ReadIsEmpty(World));

#if WITH_EDITORONLY_DATA
	Hidden->RegisterComponent();
	Hidden->GetOwner()->bHiddenEdLevel = true;
	Hidden->MarkRenderStateDirty();
	TestTrue(TEXT("An atmosphere whose actor is hidden in the editor level is removed"), ReadIsEmpty(World));
	Hidden->GetOwner()->bHiddenEdLevel = false;
	Hidden->MarkRenderStateDirty();
	TestTrue(TEXT("Shown in the editor level, the atmosphere is added back"), ReadActiveAtmosphere(*this, World, *Hidden, State));
#endif

#if WITH_EDITOR
	Hidden->GetOwner()->SetIsTemporarilyHiddenInEditor(true);
	TestTrue(TEXT("An atmosphere whose actor is temporarily hidden in the editor is removed"), ReadIsEmpty(World));
	Hidden->GetOwner()->SetIsTemporarilyHiddenInEditor(false);
	TestTrue(TEXT("Unhidden in the editor, the atmosphere is added back"), ReadActiveAtmosphere(*this, World, *Hidden, State));
#endif

	// An editor world shows components by their editor flags, so hidden in game changes nothing here (see GameWorldVisibility).
	Hidden->SetHiddenInGame(true);
	TestTrue(TEXT("An editor world keeps an atmosphere hidden in game"), ReadActiveAtmosphere(*this, World, *Hidden, State));
	Hidden->SetHiddenInGame(false);

	// A detail mode change recreates every render state, which leaves out components above the new detail mode.
	Hidden->DetailMode = DM_Medium;
	{
		// From medium, whatever the editor's detail mode.
		const FScopedCVar<int32> MediumDetailMode(TEXT("r.DetailMode"), DM_Medium);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		UTEST_TRUE(TEXT("An atmosphere within the scalability detail mode is in the scene"), ReadActiveAtmosphere(*this, World, *Hidden, State));
		{
			const FScopedCVar<int32> LowDetailMode(TEXT("r.DetailMode"), DM_Low);
			IConsoleManager::Get().CallAllConsoleVariableSinks();
			TestTrue(TEXT("An atmosphere above the scalability detail mode is removed"), ReadIsEmpty(World));
		}
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		TestTrue(TEXT("Within the detail mode again, the atmosphere is added back"), ReadActiveAtmosphere(*this, World, *Hidden, State));
	}
	IConsoleManager::Get().CallAllConsoleVariableSinks();

	Hidden->UnregisterComponent();
	TestTrue(TEXT("After every visibility change one unregister empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereGameWorldVisibilityTest, "GameWorldVisibility")
bool FSkyAtmosphereGameWorldVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this, EWorldType::GamePreview);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f);
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	AActor* Owner = Atmosphere->GetOwner();
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));

	Owner->SetActorHiddenInGame(true);
	TestTrue(TEXT("Hiding the actor in game removes the atmosphere"), ReadIsEmpty(World));
	Owner->SetActorHiddenInGame(false);
	TestTrue(TEXT("Showing the actor in game adds the atmosphere back"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));

	Atmosphere->SetHiddenInGame(true);
	TestTrue(TEXT("Hiding the component in game removes the atmosphere"), ReadIsEmpty(World));
	Atmosphere->SetHiddenInGame(false);
	TestTrue(TEXT("Showing the component in game adds the atmosphere back"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));

#if WITH_EDITOR
	Owner->SetIsTemporarilyHiddenInEditor(true);
	TestTrue(TEXT("A game world keeps an atmosphere whose actor is temporarily hidden in the editor"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	Owner->SetIsTemporarilyHiddenInEditor(false);
#endif

#if WITH_EDITORONLY_DATA
	// ShouldRender() ignores the editor level flag in a game world: only the component's own bHidden check removes the atmosphere.
	Owner->bHiddenEdLevel = true;
	Atmosphere->MarkRenderStateDirty();
	TestTrue(TEXT("In a game world an atmosphere whose actor is in a level hidden in the editor is removed"), ReadIsEmpty(World));
	Owner->bHiddenEdLevel = false;
	Atmosphere->MarkRenderStateDirty();
	TestTrue(TEXT("Shown in the editor level, the atmosphere is added back"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
#endif

	// The child actor itself stays visible: only its parent component's ShouldRender() hides its atmosphere.
	AActor* Parent = World.GetWorld()->SpawnActor<AActor>();
	UTEST_NOT_NULL(TEXT("The parent actor spawns"), Parent);
	UChildActorComponent* ChildActorComponent = NewObject<UChildActorComponent>(Parent);
	Parent->SetRootComponent(ChildActorComponent);
	ChildActorComponent->SetChildActorClass(ASkyAtmosphere::StaticClass());
	ChildActorComponent->RegisterComponent();
	const ASkyAtmosphere* Child = Cast<ASkyAtmosphere>(ChildActorComponent->GetChildActor());
	UTEST_NOT_NULL(TEXT("The child sky atmosphere actor spawns"), Child);
	UTEST_NOT_NULL(TEXT("The child sky atmosphere has a component"), Child->GetComponent());
	USkyAtmosphereComponent* ChildAtmosphere = Child->GetComponent();
	ChildAtmosphere->TraceSampleCountScale = 2.0f;
	ChildAtmosphere->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("The child actor's atmosphere is in use"), ReadActiveAtmosphere(*this, World, *ChildAtmosphere, State));
	Parent->SetActorHiddenInGame(true);
	TestFalse(TEXT("Hiding the parent in game leaves the child actor itself visible"), Child->IsHidden());
	UTEST_TRUE(TEXT("Hiding the parent of a child actor in game removes the child's atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	Parent->SetActorHiddenInGame(false);
	UTEST_TRUE(TEXT("Showing the parent adds the child's atmosphere back"), ReadActiveAtmosphere(*this, World, *ChildAtmosphere, State));

	World.GetWorld()->DestroyActor(Parent);
	UTEST_TRUE(TEXT("Destroying the parent removes the child's atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	Atmosphere->UnregisterComponent();
	TestTrue(TEXT("After every visibility change one unregister empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereStackTest, "MultipleAtmospheres")
bool FSkyAtmosphereStackTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// Different radii, so the uniform buffer check tells the atmospheres apart.
	const auto Spawn = [&World](float Tag)
	{
		return SpawnAtmosphere(World, Tag, FVector::ZeroVector, [Tag](USkyAtmosphereComponent& C)
		{
			C.BottomRadius = 6000.0f + 100.0f * Tag;
		});
	};
	USkyAtmosphereComponent* A = Spawn(1.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* B = Spawn(2.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* C = Spawn(3.0f);
	UTEST_NOT_NULL(TEXT("Atmosphere A spawns"), A);
	UTEST_NOT_NULL(TEXT("Atmosphere B spawns"), B);
	UTEST_NOT_NULL(TEXT("Atmosphere C spawns"), C);
	TMap<float, FString> Names = { { 1.0f, TEXT("A") }, { 2.0f, TEXT("B") }, { 3.0f, TEXT("C") } };
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The last atmosphere added is in use"), ReadActiveAtmosphere(*this, World, *C, State));
	const FSkyAtmosphereRenderSceneInfo* SceneInfo = State.SceneInfo;

	// Updates and moves change the proxy in place: they keep every atmosphere's place.
	A->SetMieAnisotropy(0.5f);
	TestEqual(TEXT("Updating an atmosphere below the top keeps the one in use"), ReadActiveName(World, Names), FString(TEXT("C")));
	B->TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	B->SetWorldLocation(FVector(100000.0, 0.0, 0.0));
	TestEqual(TEXT("Moving an atmosphere below the top keeps the one in use"), ReadActiveName(World, Names), FString(TEXT("C")));

	// Registration order: A B C. Hiding the top puts B in use without recreating its proxy, so B must have been moved in place while below the top.
	C->SetVisibility(false);
	UTEST_TRUE(TEXT("Hiding the atmosphere in use puts the one moved below the top in use"), ExpectComponentSetup(*this, World, *B, TEXT("Promoted B"), State));
	TestEqual(TEXT("The atmosphere moved below the top has its move"), State.Setup->PlanetCenterKm, FVector(1.0, 0.0, 0.0));
	TestEqual(TEXT("All atmospheres share the scene's render info"), State.SceneInfo, SceneInfo);
	C->SetVisibility(true);
	UTEST_TRUE(TEXT("A shown atmosphere is put in use"), ReadActiveAtmosphere(*this, World, *C, State));

	// Registration order: A B C. Removing an atmosphere below the top keeps the top in use, re-initialized from it.
	B->SetVisibility(false);
	UTEST_TRUE(TEXT("Hiding an atmosphere below the top keeps the one in use"), ReadActiveAtmosphere(*this, World, *C, State));

	// Registration order: A C. A shown atmosphere registers again, on top.
	B->SetVisibility(true);
	UTEST_TRUE(TEXT("A shown atmosphere is put in use"), ExpectComponentSetup(*this, World, *B, TEXT("Shown B"), State));
	TestEqual(TEXT("The moved atmosphere comes back where it was moved to"), State.Setup->PlanetCenterKm, FVector(1.0, 0.0, 0.0));

	// Registration order: A C B. Updates in one frame keep the order: the one in use ends with its last value.
	C->SetMieAnisotropy(0.1f);
	B->SetMieAnisotropy(0.2f);
	C->SetMieAnisotropy(0.3f);
	UTEST_TRUE(TEXT("Updates in one frame keep the atmosphere in use"), ExpectComponentSetup(*this, World, *B, TEXT("Updated B"), State));
	B->UnregisterComponent();
	UTEST_TRUE(TEXT("Removing the top puts the next one in use"), ReadActiveAtmosphere(*this, World, *C, State));
	TestEqual(TEXT("The atmosphere updated twice in one frame has its last value"), State.Setup->MiePhaseG, 0.3f, Exact);
	C->UnregisterComponent();
	UTEST_TRUE(TEXT("At the bottom is the first atmosphere"), ReadActiveAtmosphere(*this, World, *A, State));
	TestEqual(TEXT("The atmosphere updated below the top has its update"), State.Setup->MiePhaseG, 0.5f, Exact);
	TestEqual(TEXT("The atmosphere now in use has its own radius"), State.Setup->BottomRadiusKm, 6100.0f, Exact);

	A->UnregisterComponent();
	TestTrue(TEXT("Removing every atmosphere empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereWorldTeardownTest, "WorldTeardown")
bool FSkyAtmosphereWorldTeardownTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	// An atmosphere the renderer has, and one whose add has not reached the renderer yet.
	for (const bool bUpdateSceneFirst : { true, false })
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
		UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
		if (bUpdateSceneFirst)
		{
			FAtmosphereState State;
			UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		}

		bool bHasAtmosphereAfterCleanup = true;
		bool bRegisteredAfterCleanup = true;
		const TWeakObjectPtr<USkyAtmosphereComponent> WeakAtmosphere(Atmosphere);
		const FDelegateHandle Handle = FWorldDelegates::OnPostWorldCleanup.AddLambda([&](UWorld* CleanedWorld, bool, bool)
		{
			if (CleanedWorld == World.GetWorld())
			{
				bRegisteredAfterCleanup = WeakAtmosphere.IsValid() && WeakAtmosphere->IsRegistered();
				// A pending atmosphere is left for the scene release to consume: a scene update here would drain it first.
				if (bUpdateSceneFirst)
				{
					bHasAtmosphereAfterCleanup = !ReadIsEmpty(World);
				}
			}
		});
		World.Destroy();
		FWorldDelegates::OnPostWorldCleanup.Remove(Handle);

		const FString When = bUpdateSceneFirst ? TEXT("added") : TEXT("pending");
		TestFalse(FString::Printf(TEXT("World cleanup unregisters a live %s atmosphere"), *When), bRegisteredAfterCleanup);
		if (bUpdateSceneFirst)
		{
			TestFalse(TEXT("World cleanup removes a live added atmosphere before the scene is released"), bHasAtmosphereAfterCleanup);
		}
		TestFalse(FString::Printf(TEXT("The %s atmosphere is collected with its world"), *When), WeakAtmosphere.IsValid());
	}
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereReleasedWhileRenderThreadBlockedTest, "ReleasedWhileRenderThreadBlocked")
bool FSkyAtmosphereReleasedWhileRenderThreadBlockedTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	if (!GIsThreadedRendering)
	{
		AddInfo(TEXT("Skipped: holding the render commands back needs a rendering thread."));
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Kept = SpawnAtmosphere(World, 1.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* Destroyed = SpawnAtmosphere(World, 2.0f);
	UTEST_NOT_NULL(TEXT("The kept atmosphere spawns"), Kept);
	UTEST_NOT_NULL(TEXT("The destroyed atmosphere spawns"), Destroyed);
	TMap<float, FString> Names = { { 1.0f, TEXT("Kept") }, { 2.0f, TEXT("Destroyed") }, { 3.0f, TEXT("ShortLived") }, { 4.0f, TEXT("Late") } };
	UTEST_EQUAL(TEXT("The last atmosphere added is in use"), ReadActiveName(World, Names), FString(TEXT("Destroyed")));

	// The render thread waits on the gate while the game thread queues an update, a move, an override, a removal and a short lived atmosphere behind it.
	// The wait is bounded, so a flush on the game thread fails the test instead of hanging it.
	FEvent* Gate = FPlatformProcess::GetSynchEventFromPool(true);
	bool bGateTimedOut = false;
	ENQUEUE_RENDER_COMMAND(SkyAtmosphereTestGate)([Gate, &bGateTimedOut](FRHICommandListImmediate&)
	{
		bGateTimedOut = !Gate->Wait(FTimespan::FromSeconds(30.0));
	});

	Destroyed->SetMieAnisotropy(0.4f);
	Destroyed->GetWorld()->SendAllEndOfFrameUpdates();
	Destroyed->SetWorldLocation(FVector(0.0, 0.0, 500.0));
	Destroyed->OverrideAtmosphereLightDirection(0, FVector(0.0, 0.0, 1.0));
	World.GetWorld()->DestroyActor(Destroyed->GetOwner());

	USkyAtmosphereComponent* ShortLived = NewObject<USkyAtmosphereComponent>(Kept->GetOwner());
	ShortLived->TraceSampleCountScale = 3.0f;
	ShortLived->RegisterComponent();
	ShortLived->SetWorldLocation(FVector(0.0, 0.0, 700.0));
	ShortLived->DestroyComponent();

	Gate->Trigger();
	World.UpdateScene();
	FPlatformProcess::ReturnSynchEventToPool(Gate);
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bGateTimedOut);

	FAtmosphereState State;
	UTEST_TRUE(TEXT("Atmospheres released before the scene consumed them are gone; the kept one is in use"), ExpectComponentSetup(*this, World, *Kept, TEXT("Kept"), State));

	// The scene update deleted the released proxies; a later component may reuse the memory once these are collected.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	USkyAtmosphereComponent* Late = SpawnAtmosphere(World, 4.0f);
	UTEST_NOT_NULL(TEXT("A later atmosphere actor spawns"), Late);
	TestEqual(TEXT("An atmosphere added after the collection is put in use"), ReadActiveName(World, Names), FString(TEXT("Late")));
	Late->UnregisterComponent();
	TestEqual(TEXT("Removing it puts the kept atmosphere back in use"), ReadActiveName(World, Names), FString(TEXT("Kept")));
	Kept->UnregisterComponent();
	TestTrue(TEXT("Nothing destroyed early is left in the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereStaticLightingBuiltTest, "StaticLightingBuilt")
bool FSkyAtmosphereStaticLightingBuiltTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	// The flag is evaluated on the game thread when the render state is created, from the lights the renderer has at that time, and the build data of the level.
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
		UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
		FAtmosphereState State;
		UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Without lights the atmosphere is built"), State.bStaticLightingBuilt);

		UDirectionalLightComponent* Movable = SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 5.0f, EComponentMobility::Movable);
		UTEST_NOT_NULL(TEXT("The movable sun spawns"), Movable);
		World.UpdateScene();
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("A movable atmosphere sun light does not need a lighting build"), State.bStaticLightingBuilt);

		// Only the selected atmosphere lights count: a stationary sun dimmer than the movable one does not need a build, even made brighter in place.
		UDirectionalLightComponent* Stationary = SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 1.0f, EComponentMobility::Stationary);
		UTEST_NOT_NULL(TEXT("The stationary sun spawns"), Stationary);
		World.UpdateScene();
		TestFalse(TEXT("A stationary sun dimmer than the selected one does not require a lighting build"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Recreated with an unselected stationary sun, the atmosphere is built"), State.bStaticLightingBuilt);
		Stationary->SetIntensity(20.0f);
		World.UpdateScene();
		TestFalse(TEXT("A stationary sun made brighter in place is not selected yet"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		Stationary->MarkRenderStateDirty();
		World.UpdateScene();
		TestTrue(TEXT("Re-added, the brighter stationary sun requires a lighting build"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		UTEST_TRUE(TEXT("The atmosphere is kept"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("An atmosphere added before the stationary sun keeps its built flag"), State.bStaticLightingBuilt);
		const int32 UncachedWithLight = State.NumUncachedStaticLightingInteractions;

		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("Recreated with a stationary sun and no build data, the atmosphere is not built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("An unbuilt atmosphere adds one uncached static lighting interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithLight + 1);

		Atmosphere->SetMieAnisotropy(0.3f);
		UTEST_TRUE(TEXT("The atmosphere is updated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("An update keeps the atmosphere unbuilt"), State.bStaticLightingBuilt);
		TestEqual(TEXT("An update of an unbuilt atmosphere keeps one interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithLight + 1);

		Atmosphere->UnregisterComponent();
		World.UpdateScene();
		TestEqual(TEXT("Removing an unbuilt atmosphere takes its interaction back"), ReadAtmosphere(World).NumUncachedStaticLightingInteractions, UncachedWithLight);

		// Build data for the atmosphere's GUID in the level makes it built, even with a stationary sun.
		ULevel* Level = World.GetWorld()->PersistentLevel;
		Level->MapBuildData = NewObject<UMapBuildDataRegistry>(Level, NAME_None, RF_Transient);
		Level->MapBuildData->FindOrAllocateSkyAtmosphereBuildData(Atmosphere->GetStaticLightingBuiltGuid());
		Atmosphere->RegisterComponent();
		UTEST_TRUE(TEXT("The atmosphere is added back"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("With build data for its GUID the atmosphere is built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("A built atmosphere adds no interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithLight);

#if WITH_EDITOR
		// Editing an atmosphere property of a built atmosphere gives it a new GUID, which the build data does not have. The edit re-registers
		// the component before the GUID changes, so the renderer only sees it unbuilt at the next render state update.
		const FGuid BuiltGuid = Atmosphere->GetStaticLightingBuiltGuid();
		int32 NumModifiedBroadcasts = 0;
		const FDelegateHandle ModifiedHandle = FStaticLightingSystemInterface::OnSkyAtmosphereModified.AddLambda([&NumModifiedBroadcasts]() { ++NumModifiedBroadcasts; });
		ON_SCOPE_EXIT { FStaticLightingSystemInterface::OnSkyAtmosphereModified.Remove(ModifiedHandle); };
		FProperty* ScatteringProperty = FindFProperty<FProperty>(USkyAtmosphereComponent::StaticClass(), GET_MEMBER_NAME_CHECKED(USkyAtmosphereComponent, RayleighScatteringScale));
		Atmosphere->PreEditChange(ScatteringProperty);
		Atmosphere->RayleighScatteringScale = 0.05f;
		FPropertyChangedEvent ScatteringChanged(ScatteringProperty, EPropertyChangeType::ValueSet);
		Atmosphere->PostEditChangeProperty(ScatteringChanged);
		TestEqual(TEXT("Editing an atmosphere property notifies the static lighting system"), NumModifiedBroadcasts, 1);
		TestNotEqual(TEXT("Editing an atmosphere property of a built atmosphere changes its GUID"), Atmosphere->GetStaticLightingBuiltGuid(), BuiltGuid);
		UTEST_TRUE(TEXT("The edited atmosphere is kept"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Edited"), State));
		TestTrue(TEXT("The edit itself leaves the atmosphere built in the renderer"), State.bStaticLightingBuilt);
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("With the new GUID the build data no longer applies"), State.bStaticLightingBuilt);

		// An unbuilt atmosphere keeps its GUID through an edit.
		const FGuid UnbuiltGuid = Atmosphere->GetStaticLightingBuiltGuid();
		Atmosphere->PreEditChange(ScatteringProperty);
		Atmosphere->RayleighScatteringScale = 0.06f;
		Atmosphere->PostEditChangeProperty(ScatteringChanged);
		TestEqual(TEXT("Editing an unbuilt atmosphere keeps its GUID"), Atmosphere->GetStaticLightingBuiltGuid(), UnbuiltGuid);
		TestEqual(TEXT("Every atmosphere edit notifies the static lighting system"), NumModifiedBroadcasts, 2);
#endif

		// A stationary light that is not an atmosphere sun light does not need the atmosphere built.
		Level->MapBuildData = nullptr;
		Stationary->SetAtmosphereSunLight(false);
		World.UpdateScene();
		TestFalse(TEXT("No atmosphere light requires a lighting build"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		UTEST_TRUE(TEXT("The atmosphere is kept"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		const FAtmosphereState BeforeRecreate = State;
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Recreated without an atmosphere light requiring a build, the atmosphere is built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("Recreated built, the atmosphere gives back the interaction it held unbuilt"), State.NumUncachedStaticLightingInteractions,
			BeforeRecreate.NumUncachedStaticLightingInteractions - (BeforeRecreate.bStaticLightingBuilt ? 0 : 1));

		// Both atmosphere light slots count: the stationary sun in the second slot needs a build next to the movable sun in the first.
		Stationary->SetAtmosphereSunLightIndex(1);
		Stationary->SetAtmosphereSunLight(true);
		World.UpdateScene();
		TestTrue(TEXT("A stationary sun in the second atmosphere light slot requires a lighting build"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("Recreated with a stationary sun in the second slot, the atmosphere is not built"), State.bStaticLightingBuilt);
	}

	// A light and an atmosphere registered in one frame: the renderer has not added the light when the atmosphere evaluates the flag.
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		UDirectionalLightComponent* Stationary = SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 10.0f, EComponentMobility::Stationary);
		USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
		UTEST_NOT_NULL(TEXT("The sun spawns"), Stationary);
		UTEST_NOT_NULL(TEXT("The atmosphere spawns"), Atmosphere);
		FAtmosphereState State;
		UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("An atmosphere registered in the frame of the stationary sun is built"), State.bStaticLightingBuilt);
		World.UpdateScene();
		UTEST_TRUE(TEXT("The scene has the stationary sun now"), World.GetScene().HasAtmosphereLightRequiringLightingBuild());
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("Recreated a frame later it sees the sun and is not built"), State.bStaticLightingBuilt);
	}

	// A stationary sky light needs the atmosphere built as well, whether it captures the scene once or in real time.
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		ASkyLight* SkyLight = World.GetWorld()->SpawnActor<ASkyLight>();
		UTEST_NOT_NULL(TEXT("The sky light spawns"), SkyLight);
		SkyLight->GetLightComponent()->SetMobility(EComponentMobility::Stationary);
		// Without real-time capture the sky light gets a proxy only once it has captured the scene.
		USkyLightComponent::UpdateSkyCaptureContents(World.GetWorld());
		World.UpdateScene();
		TestTrue(TEXT("A stationary sky light that captures the scene once requires a lighting build"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
		UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
		FAtmosphereState State;
		UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("With a stationary sky light and no build data the atmosphere is not built"), State.bStaticLightingBuilt);
		const int32 UncachedUnbuilt = State.NumUncachedStaticLightingInteractions;

		SkyLight->GetLightComponent()->SetRealTimeCaptureEnabled(true);
		World.UpdateScene();
		TestTrue(TEXT("A stationary sky light that captures in real time requires a lighting build"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("Recreated with a stationary real-time sky light, the atmosphere is not built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("Recreated unbuilt, the atmosphere still holds one interaction"), State.NumUncachedStaticLightingInteractions, UncachedUnbuilt);

		// The scene uses the sky light enabled last, and the atmosphere reads it only when its render state is created.
		ASkyLight* MovableSkyLight = SpawnRealTimeSkyLight(World);
		UTEST_NOT_NULL(TEXT("The movable sky light spawns"), MovableSkyLight);
		World.UpdateScene();
		TestFalse(TEXT("A movable sky light enabled after the stationary one requires no lighting build"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		UTEST_TRUE(TEXT("The atmosphere is kept"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("A sky light change leaves the atmosphere unbuilt until its render state is created again"), State.bStaticLightingBuilt);
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Recreated behind a movable sky light, the atmosphere is built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("Recreated built, the atmosphere gives its interaction back"), State.NumUncachedStaticLightingInteractions, UncachedUnbuilt - 1);

		// Stack: stationary, movable, top. The bottom and the top differ, so removing the middle one shows which one the scene picks.
		ASkyLight* TopSkyLight = SpawnRealTimeSkyLight(World);
		UTEST_NOT_NULL(TEXT("The second movable sky light spawns"), TopSkyLight);
		World.UpdateScene();
		MovableSkyLight->GetLightComponent()->UnregisterComponent();
		World.UpdateScene();
		TestFalse(TEXT("Removing a sky light below the top keeps the movable sky light enabled last in use"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Recreated after a sky light below the top is removed, the atmosphere is built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("Recreated built again, the atmosphere holds no interaction"), State.NumUncachedStaticLightingInteractions, UncachedUnbuilt - 1);

		TopSkyLight->GetLightComponent()->UnregisterComponent();
		World.UpdateScene();
		TestTrue(TEXT("Removing the sky light enabled last puts the stationary one back in use"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestFalse(TEXT("Recreated with the stationary sky light back in use, the atmosphere is not built"), State.bStaticLightingBuilt);
		TestEqual(TEXT("Recreated unbuilt, the atmosphere holds one interaction again"), State.NumUncachedStaticLightingInteractions, UncachedUnbuilt);

		SkyLight->GetLightComponent()->UnregisterComponent();
		World.UpdateScene();
		TestFalse(TEXT("Without a sky light nothing requires a lighting build"), USkyLightComponent::HasSkyLightRequiringLightingBuild(World.GetWorld()));
		Atmosphere->MarkRenderStateDirty();
		UTEST_TRUE(TEXT("The atmosphere is recreated"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
		TestTrue(TEXT("Recreated without a sky light, the atmosphere is built"), State.bStaticLightingBuilt);
	}
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereLightSelectionTest, "AtmosphereLightSelection")
bool FSkyAtmosphereLightSelectionTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// The atmosphere lights are selected as lights are added and removed, with or without an atmosphere in the scene.
	TMap<uint32, FString> Names;
	const auto Name = [&Names](const FLightComponentId& Id) -> FString
	{
		if (!Id.IsValid())
		{
			return TEXT("none");
		}
		const FString* Found = Names.Find(GetTypeHash(Id));
		return Found ? *Found : FString(TEXT("?"));
	};
	const auto ReadSlots = [&World, &Name]()
	{
		World.UpdateScene();
		const FAtmosphereState State = ReadAtmosphere(World);
		return FString::Printf(TEXT("%s %s"), *Name(State.AtmosphereLights[0]), *Name(State.AtmosphereLights[1]));
	};
	const auto Spawn = [&World, &Names](const TCHAR* LightName, float Intensity, int32 Index)
	{
		UDirectionalLightComponent* Light = SpawnSun(World, FRotator(-30.0, 0.0, 0.0), Intensity, EComponentMobility::Movable, Index);
		if (Light)
		{
			Names.Add(GetTypeHash(Light->GetLightComponentId()), LightName);
		}
		return Light;
	};

	UDirectionalLightComponent* L1 = Spawn(TEXT("L1"), 5.0f, 0);
	UTEST_NOT_NULL(TEXT("L1 spawns"), L1);
	TestEqual(TEXT("The first atmosphere sun light takes its slot"), ReadSlots(), FString(TEXT("L1 none")));
	UDirectionalLightComponent* L2 = Spawn(TEXT("L2"), 10.0f, 0);
	UTEST_NOT_NULL(TEXT("L2 spawns"), L2);
	TestEqual(TEXT("A brighter sun light added later takes the slot"), ReadSlots(), FString(TEXT("L2 none")));
	UDirectionalLightComponent* L3 = Spawn(TEXT("L3"), 8.0f, 0);
	UTEST_NOT_NULL(TEXT("L3 spawns"), L3);
	TestEqual(TEXT("A dimmer sun light added later does not take the slot"), ReadSlots(), FString(TEXT("L2 none")));
	UDirectionalLightComponent* L2Twin = Spawn(TEXT("L2Twin"), 10.0f, 0);
	UTEST_NOT_NULL(TEXT("L2Twin spawns"), L2Twin);
	TestEqual(TEXT("A sun light as bright as the selected one added later does not take the slot"), ReadSlots(), FString(TEXT("L2 none")));
	L2Twin->UnregisterComponent();
	TestEqual(TEXT("Removing a sun light that is not selected keeps the slot"), ReadSlots(), FString(TEXT("L2 none")));
	UDirectionalLightComponent* L4 = Spawn(TEXT("L4"), 1.0f, 1);
	UTEST_NOT_NULL(TEXT("L4 spawns"), L4);
	TestEqual(TEXT("A sun light with index 1 takes the second slot, however dim"), ReadSlots(), FString(TEXT("L2 L4")));

	// Clouds use the second sun light only when it scatters light into them on some channel.
	const auto ReadSecondLightForCloud = [&World]()
	{
		World.UpdateScene();
		bool bEnabled = false;
		World.ReadRenderThread([&bEnabled](FScene& Scene) { bEnabled = Scene.GetExtension<FSkyAtmosphereSceneExtension>().IsSecondAtmosphereLightEnabledForCloud(); });
		return bEnabled;
	};
	L4->CloudScatteredLuminanceScale = FLinearColor(1.0f, 0.0f, 0.0f);
	L4->MarkRenderStateDirty();
	TestTrue(TEXT("A second sun light that scatters one channel in clouds is used for clouds"), ReadSecondLightForCloud());
	L4->CloudScatteredLuminanceScale = FLinearColor::Black;
	L4->MarkRenderStateDirty();
	TestFalse(TEXT("A second sun light that scatters nothing in clouds is not used for clouds"), ReadSecondLightForCloud());
	TestEqual(TEXT("A second sun light not used for clouds keeps its slot"), ReadSlots(), FString(TEXT("L2 L4")));
	UDirectionalLightComponent* NotSun = SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 100.0f, EComponentMobility::Movable);
	UTEST_NOT_NULL(TEXT("The non sun light spawns"), NotSun);
	Names.Add(GetTypeHash(NotSun->GetLightComponentId()), TEXT("NotSun"));
	NotSun->SetAtmosphereSunLight(false);
	TestEqual(TEXT("A light that is not an atmosphere sun light is never selected"), ReadSlots(), FString(TEXT("L2 L4")));

	// A brightness change is applied to the light in place, without a selection.
	L1->SetIntensity(50.0f);
	TestEqual(TEXT("A sun light made brighter does not take the slot"), ReadSlots(), FString(TEXT("L2 L4")));
	L1->MarkRenderStateDirty();
	TestEqual(TEXT("Re-added, the brighter sun light takes the slot"), ReadSlots(), FString(TEXT("L1 L4")));

	L1->UnregisterComponent();
	TestEqual(TEXT("Removing the selected sun light selects the brightest remaining one"), ReadSlots(), FString(TEXT("L2 L4")));

	L2->SetAtmosphereSunLightIndex(1);
	TestEqual(TEXT("Moving a sun light to index 1 frees slot 0 for the next one and wins slot 1 if brighter"), ReadSlots(), FString(TEXT("L3 L2")));

	L2->SetAtmosphereSunLight(false);
	TestEqual(TEXT("A light that stops being a sun light gives its slot to the next one"), ReadSlots(), FString(TEXT("L3 L4")));

	L3->SetVisibility(false);
	TestEqual(TEXT("Hiding the last sun light of a slot empties it"), ReadSlots(), FString(TEXT("none L4")));

	NotSun->SetAtmosphereSunLight(true);
	TestEqual(TEXT("A light that becomes a sun light takes an empty slot"), ReadSlots(), FString(TEXT("NotSun L4")));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereLightDirectionOverrideTest, "AtmosphereLightOverride")
bool FSkyAtmosphereLightDirectionOverrideTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UDirectionalLightComponent* Sun = SpawnSun(World, FRotator(-40.0, 30.0, 0.0), 10.0f, EComponentMobility::Movable);
	UDirectionalLightComponent* Sun1 = SpawnSun(World, FRotator(-25.0, -90.0, 0.0), 2.0f, EComponentMobility::Movable, 1);
	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f);
	UTEST_NOT_NULL(TEXT("The first sun spawns"), Sun);
	UTEST_NOT_NULL(TEXT("The second sun spawns"), Sun1);
	UTEST_NOT_NULL(TEXT("The atmosphere spawns"), Atmosphere);
	World.UpdateScene();
	USkyAtmosphereComponent* Other = SpawnAtmosphere(World, 2.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
	{
		C.RayleighScatteringScale = 0.05f;
	});
	UTEST_NOT_NULL(TEXT("The second atmosphere spawns"), Other);
	TMap<float, FString> Names = { { 1.0f, TEXT("Atmosphere") }, { 2.0f, TEXT("Other") } };
	UTEST_EQUAL(TEXT("The last atmosphere is in use"), ReadActiveName(World, Names), FString(TEXT("Other")));

	// The atmosphere writes into its lights at the start of each render: the transmittance toward the sun along the light, or along its override.
	const FVector SunDirection = -Sun->GetDirection();
	RenderFrame(World);
	FAtmosphereState State = ReadAtmosphere(World);
	const FLinearColor SunTransmittance = FAtmosphereSetup(*Other).GetTransmittanceAtGroundLevel(SunDirection);
	TestTrue(FString::Printf(TEXT("The render applies the transmittance along the sun %s, got %s"), *DescribeColor(SunTransmittance), *DescribeColor(State.TransmittanceTowardSun[0])),
		IsNearlyColor(State.TransmittanceTowardSun[0], SunTransmittance));
	TestTrue(TEXT("The transmittance toward the sun is not white"), SunTransmittance.B < 0.99f);
	TestEqual(TEXT("The render caches the LUTs of the atmosphere in use"), State.CachedLUTsVersion, FAtmosphereSetup(*Other).GetTransmittanceAndMultiScatteringLUTsVersion());

	// An override updates the atmosphere in place: removing the top puts the overridden one in use with its override.
	const FVector LowDirection = FVector(1.0, 0.0, 0.05).GetSafeNormal();
	Atmosphere->OverrideAtmosphereLightDirection(0, LowDirection);
	TestTrue(TEXT("The component reports the override"), Atmosphere->IsAtmosphereLightDirectionOverriden(0));
	TestEqual(TEXT("Overriding the atmosphere below the top keeps the one in use"), ReadActiveName(World, Names), FString(TEXT("Other")));
	Other->SetVisibility(false);
	UTEST_TRUE(TEXT("Hiding the top puts the overridden atmosphere in use"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The renderer has the override for light 0"), State.LightDirections[0], LowDirection);
	TestEqual(TEXT("Light 1 is not overridden"), State.LightDirections[1], FVector::ZeroVector);
	RenderFrame(World);
	State = ReadAtmosphere(World);
	const FLinearColor LowTransmittance = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(LowDirection);
	TestTrue(FString::Printf(TEXT("The render applies the transmittance along the override %s, got %s"), *DescribeColor(LowTransmittance), *DescribeColor(State.TransmittanceTowardSun[0])),
		IsNearlyColor(State.TransmittanceTowardSun[0], LowTransmittance));
	TestFalse(TEXT("The override changes the transmittance"), IsNearlyColor(LowTransmittance, SunTransmittance));
	TestEqual(TEXT("A change of the atmosphere in use regenerates the LUTs for it"), State.CachedLUTsVersion, FAtmosphereSetup(*Atmosphere).GetTransmittanceAndMultiScatteringLUTsVersion());
	TestNotEqual(TEXT("The two atmospheres have different LUTs"), FAtmosphereSetup(*Atmosphere).GetTransmittanceAndMultiScatteringLUTsVersion(), FAtmosphereSetup(*Other).GetTransmittanceAndMultiScatteringLUTsVersion());

	const FVector Light1Direction = FVector(0.0, -1.0, 0.1).GetSafeNormal();
	Atmosphere->OverrideAtmosphereLightDirection(1, Light1Direction);
	UTEST_TRUE(TEXT("The atmosphere overridden again stays in use"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The renderer has the override for light 1"), State.LightDirections[1], Light1Direction);
	TestEqual(TEXT("Overriding light 1 keeps the override for light 0"), State.LightDirections[0], LowDirection);
	RenderFrame(World);
	State = ReadAtmosphere(World);
	const FLinearColor Light1Transmittance = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(Light1Direction);
	TestTrue(FString::Printf(TEXT("The render applies the transmittance along the override of light 1 %s, got %s"), *DescribeColor(Light1Transmittance), *DescribeColor(State.TransmittanceTowardSun[1])),
		IsNearlyColor(State.TransmittanceTowardSun[1], Light1Transmittance));
	TestFalse(TEXT("The override of light 1 changes its transmittance"), IsNearlyColor(Light1Transmittance, FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(-Sun1->GetDirection())));
	TestTrue(TEXT("Light 0 keeps the transmittance along its override"), IsNearlyColor(State.TransmittanceTowardSun[0], LowTransmittance));

	Other->UnregisterComponent();

	// Resetting an override reaches the renderer.
	Atmosphere->ResetAtmosphereLightDirectionOverride(0);
	TestFalse(TEXT("The component reports no override"), Atmosphere->IsAtmosphereLightDirectionOverriden(0));
	UTEST_TRUE(TEXT("The atmosphere is kept"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("Resetting drops the override"), State.LightDirections[0], FVector::ZeroVector);
	TestEqual(TEXT("Resetting light 0 keeps the override for light 1"), State.LightDirections[1], Light1Direction);
	RenderFrame(World);
	State = ReadAtmosphere(World);
	const FLinearColor AtmosphereSunTransmittance = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(SunDirection);
	TestTrue(TEXT("Without the override the render uses the sun direction again"), IsNearlyColor(State.TransmittanceTowardSun[0], AtmosphereSunTransmittance));
	TestTrue(TEXT("Light 1 keeps the transmittance along its override"), IsNearlyColor(State.TransmittanceTowardSun[1], Light1Transmittance));

	// Without an atmosphere the render resets its lights to an unattenuated sun.
	Atmosphere->UnregisterComponent();
	World.UpdateScene();
	RenderFrame(World);
	State = ReadAtmosphere(World);
	TestEqual(TEXT("Without an atmosphere the sun is not attenuated"), State.TransmittanceTowardSun[0], FLinearColor::White);
	return true;
}

// The render's own scene update adds the atmosphere before it prepares the atmosphere lights: the sun is lit through it in the frame it is added.
UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereSunInFrameAddedTest, "SunInFrameAdded")
bool FSkyAtmosphereSunInFrameAddedTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UDirectionalLightComponent* Sun = SpawnSun(World, FRotator(-10.0, 0.0, 0.0), 10.0f, EComponentMobility::Movable);
	UTEST_NOT_NULL(TEXT("The sun spawns"), Sun);

	FFrameCaptureSettings Settings;
	Settings.Size = FIntPoint(32, 18);
	Settings.NumWarmupFrames = 0;
	Settings.bUpdateSceneBeforeRender = false;
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(SkyLightTimeSliceCVarName, 0);
	Capture.Capture();
	TestEqual(TEXT("Without an atmosphere the sun is not attenuated"), ReadAtmosphere(World).TransmittanceTowardSun[0], FLinearColor::White);

	const FVector SunDirection = -Sun->GetDirection();
	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	Capture.Capture();
	const FLinearColor Added = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(SunDirection);
	const FLinearColor AddedMeasured = ReadAtmosphere(World).TransmittanceTowardSun[0];
	TestTrue(FString::Printf(TEXT("The frame that adds the atmosphere lights the sun through it %s, got %s"), *DescribeColor(Added), *DescribeColor(AddedMeasured)), IsNearlyColor(AddedMeasured, Added));
	TestTrue(TEXT("The transmittance toward a low sun is not white"), Added.B < 0.9f);

	// A setter updates the atmosphere: it lights the sun in the frame of the change.
	Atmosphere->SetRayleighScatteringScale(0.2f);
	Capture.Capture();
	const FLinearColor Changed = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(SunDirection);
	const FLinearColor ChangedMeasured = ReadAtmosphere(World).TransmittanceTowardSun[0];
	TestTrue(FString::Printf(TEXT("The frame that changes the atmosphere lights the sun through the change %s, got %s"), *DescribeColor(Changed), *DescribeColor(ChangedMeasured)), IsNearlyColor(ChangedMeasured, Changed));
	TestFalse(TEXT("The change alters the transmittance"), IsNearlyColor(Changed, Added));

	World.GetWorld()->DestroyActor(Atmosphere->GetOwner());
	Capture.Capture();
	TestEqual(TEXT("The frame that removes the atmosphere stops attenuating the sun"), ReadAtmosphere(World).TransmittanceTowardSun[0], FLinearColor::White);
	return true;
}

// The atmosphere sun state is the renderer's, by light: kept from render begin until the light is removed, whatever the slot selection does in between.
UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereSunStatePerLightTest, "SunStatePerLight")
bool FSkyAtmosphereSunStatePerLightTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this) || !FReadOnlyCVARCache::SupportSkyAtmosphere())
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	struct FSunRead
	{
		FLinearColor Transmittance = FLinearColor::Transparent;
		FLinearColor Color = FLinearColor::Transparent;
		FLinearColor ShaderColor = FLinearColor::Transparent;
		FLinearColor DiscLuminance = FLinearColor::Transparent;
		FLinearColor ExpectedDiscLuminance = FLinearColor::Transparent;
	};
	const auto ReadSun = [&World](const UDirectionalLightComponent& Light)
	{
		FSunRead Read;
		World.ReadRenderThread([&Read, LightComponentId = Light.GetLightComponentId()](FScene& Scene)
		{
			if (const FLightSceneInfo* Info = FindLightSceneInfo(Scene, LightComponentId))
			{
				const FLightSceneProxy* Proxy = Info->Proxy;
				Read.Transmittance = Proxy->GetAtmosphereTransmittanceTowardSun();
				Read.DiscLuminance = Proxy->GetOuterSpaceLuminance();
				const float SunSolidAngle = 2.0f * PI * (1.0f - FMath::Cos(Proxy->GetSunLightHalfApexAngleRadian()));
				Read.ExpectedDiscLuminance = Proxy->GetAtmosphereSunDiskColorScale() * Proxy->GetOuterSpaceIlluminance() / SunSolidAngle;
				Read.Color = Proxy->GetColor();
				FLightRenderParameters LightParameters;
				Proxy->GetLightShaderParameters(LightParameters);
				Read.ShaderColor = LightParameters.Color;
			}
		});
		return Read;
	};
	const auto IsNearlyLuminance = [](const FLinearColor& Measured, const FLinearColor& Expected)
	{
		return IsNearlyColor(Measured / Expected, FLinearColor::White);
	};

	UDirectionalLightComponent* SunA = SpawnSun(World, FRotator(-10.0, 0.0, 0.0), 5.0f, EComponentMobility::Movable);
	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
	UTEST_NOT_NULL(TEXT("Sun A spawns"), SunA);
	UTEST_NOT_NULL(TEXT("The atmosphere spawns"), Atmosphere);
	World.UpdateScene();
	RenderFrame(World);
	const FSunRead A = ReadSun(*SunA);
	const FLinearColor ExpectedA = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(-SunA->GetDirection());
	UTEST_TRUE(TEXT("The low sun is attenuated"), ExpectedA.B < 0.9f);
	TestTrue(FString::Printf(TEXT("Sun A has the atmosphere transmittance %s, got %s"), *DescribeColor(ExpectedA), *DescribeColor(A.Transmittance)), IsNearlyColor(A.Transmittance, ExpectedA));
	TestTrue(TEXT("Without per pixel transmittance the shader color is attenuated once"), IsNearlyColor(A.ShaderColor, A.Color * ExpectedA));
	TestEqual(TEXT("The attenuated shader color has an alpha of 1"), A.ShaderColor.A, 1.0f);
	TestTrue(TEXT("Sun A has its disc luminance"), IsNearlyLuminance(A.DiscLuminance, A.ExpectedDiscLuminance));
	UTEST_NOT_EQUAL(TEXT("The disc luminance is not the default"), A.ExpectedDiscLuminance, FLinearColor::White);

	// The slot changes without a render begin: a brighter sun takes it, then leaves it. Sun A keeps its state throughout, the new sun has none.
	UDirectionalLightComponent* SunB = SpawnSun(World, FRotator(-60.0, 0.0, 0.0), 50.0f, EComponentMobility::Movable);
	UTEST_NOT_NULL(TEXT("Sun B spawns"), SunB);
	World.UpdateScene();
	TestEqual(TEXT("The brighter sun B takes the slot"), ReadAtmosphere(World).AtmosphereLights[0], SunB->GetLightComponentId());
	TestTrue(TEXT("Sun A out of the slot keeps its transmittance"), IsNearlyColor(ReadSun(*SunA).Transmittance, ExpectedA));
	TestTrue(TEXT("Sun A out of the slot keeps its disc luminance"), IsNearlyLuminance(ReadSun(*SunA).DiscLuminance, A.ExpectedDiscLuminance));
	TestEqual(TEXT("Sun B has no disc luminance before a render begin"), ReadSun(*SunB).DiscLuminance, FLinearColor::White);
	// Both suns now have a state, so the light added at the end proves the removals took theirs, whichever id it reuses.
	RenderFrame(World);
	const FSunRead B = ReadSun(*SunB);
	const FLinearColor ExpectedB = FAtmosphereSetup(*Atmosphere).GetTransmittanceAtGroundLevel(-SunB->GetDirection());
	TestFalse(TEXT("The two suns have different transmittances"), IsNearlyColor(ExpectedB, ExpectedA));
	TestTrue(FString::Printf(TEXT("The render gives sun B its transmittance %s, got %s"), *DescribeColor(ExpectedB), *DescribeColor(B.Transmittance)), IsNearlyColor(B.Transmittance, ExpectedB));
	TestTrue(TEXT("The render gives sun B its disc luminance"), IsNearlyLuminance(B.DiscLuminance, B.ExpectedDiscLuminance));
	TestTrue(TEXT("The render leaves sun A out of the slot as it was"), IsNearlyColor(ReadSun(*SunA).Transmittance, ExpectedA));
	SunB->UnregisterComponent();
	World.UpdateScene();
	TestEqual(TEXT("Sun A takes the slot back"), ReadAtmosphere(World).AtmosphereLights[0], SunA->GetLightComponentId());
	TestTrue(TEXT("Sun A back in the slot keeps its transmittance"), IsNearlyColor(ReadSun(*SunA).Transmittance, ExpectedA));

	// Per pixel transmittance is applied on the GPU: the shader color is not attenuated.
	SunA->bPerPixelAtmosphereTransmittance = true;
	SunA->MarkRenderStateDirty();
	World.UpdateScene();
	RenderFrame(World);
	const FSunRead PerPixel = ReadSun(*SunA);
	TestTrue(TEXT("The recreated sun has the atmosphere transmittance"), IsNearlyColor(PerPixel.Transmittance, ExpectedA));
	TestTrue(TEXT("With per pixel transmittance the shader color is not attenuated"), IsNearlyColor(PerPixel.ShaderColor, PerPixel.Color));
	TestEqual(TEXT("The unattenuated shader color has an alpha of 1"), PerPixel.ShaderColor.A, 1.0f);

	// Without an atmosphere the render resets its lights: unattenuated, with their disc luminance.
	Atmosphere->UnregisterComponent();
	World.UpdateScene();
	RenderFrame(World);
	const FSunRead Reset = ReadSun(*SunA);
	TestEqual(TEXT("Without an atmosphere sun A is not attenuated"), Reset.Transmittance, FLinearColor::White);
	TestTrue(TEXT("Without an atmosphere sun A keeps its disc luminance"), IsNearlyLuminance(Reset.DiscLuminance, Reset.ExpectedDiscLuminance));

	// A removed light takes its state with it: a light added in its place starts with the default state.
	SunA->UnregisterComponent();
	World.UpdateScene();
	UDirectionalLightComponent* SunC = SpawnSun(World, FRotator(-10.0, 0.0, 0.0), 5.0f, EComponentMobility::Movable);
	UTEST_NOT_NULL(TEXT("Sun C spawns"), SunC);
	World.UpdateScene();
	const FSunRead C = ReadSun(*SunC);
	TestEqual(TEXT("A new sun has no transmittance before a render begin"), C.Transmittance, FLinearColor::White);
	TestEqual(TEXT("A new sun has no disc luminance before a render begin"), C.DiscLuminance, FLinearColor::White);
	return true;
}

// A render frame between two game ticks, as a render loop faster than the game requests, shows the blend of the ticks' settings and transform.
UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereInterpolatedBetweenTicksTest, "InterpolatedBetweenTicks")
bool FSkyAtmosphereInterpolatedBetweenTicksTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UWorld& GameWorld = *World.GetWorld();

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f, FVector(100000.0, 0.0, 0.0), [](USkyAtmosphereComponent& C)
	{
		C.TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
		C.MieAnisotropy = 0.2f;
		C.AerialPerspectiveStartDepth = 0.1f;
	});
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	EndStateStreamTick(GameWorld, 1.0);
	World.UpdateSceneWithoutEndOfFrameUpdates();

	Atmosphere->SetMieAnisotropy(0.6f);
	Atmosphere->SetAerialPerspectiveStartDepth(0.3f);
	Atmosphere->SetWorldLocation(FVector(200000.0, 0.0, 0.0));
	Atmosphere->SetHoldout(true);
	const FVector OverrideDirection(0.0, 0.0, 2.0);
	Atmosphere->OverrideAtmosphereLightDirection(0, OverrideDirection);
	EndStateStreamTick(GameWorld, 2.0);
	RequestStateStreamInterpolationTime(World.GetScene(), 1.5);
	World.UpdateSceneWithoutEndOfFrameUpdates();
	FAtmosphereState State = ReadAtmosphere(World);
	UTEST_TRUE(TEXT("The atmosphere is in the scene"), State.Setup.IsSet());
	TestEqual(TEXT("Halfway between two ticks the Mie anisotropy blends"), State.Setup->MiePhaseG, 0.4f, 1.e-5f);
	TestEqual(TEXT("Halfway between two ticks the planet moves halfway"), State.Setup->PlanetCenterKm, FVector(1.5, 0.0, 0.0), 1.e-6f);
	TestEqual(TEXT("Halfway between two ticks a setting outside the setup blends"), State.AerialPerspectiveStartDepthKm, 0.2f, 1.e-6f);
	TestTrue(TEXT("A flag snaps to the newer tick"), State.bHoldout);
	TestEqual(TEXT("A light direction override snaps to the newer tick, as written"), State.LightDirections[0], OverrideDirection);
	TestEqual(TEXT("Halfway, the uniform buffer parameters are those of the blended setup"), State.UniformMismatch, FString());

	World.UpdateSceneWithoutEndOfFrameUpdates();
	State = ReadAtmosphere(World);
	UTEST_TRUE(TEXT("The atmosphere is still in the scene"), State.Setup.IsSet());
	TestEqual(TEXT("At the newer tick the Mie anisotropy is the tick's"), State.Setup->MiePhaseG, 0.6f, Exact);
	TestEqual(TEXT("At the newer tick the planet is where the tick put it"), State.Setup->PlanetCenterKm, FVector(2.0, 0.0, 0.0), 1.e-6f);
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereCreatedAndReleasedTest, "CreatedAndReleasedBeforeConsumed")
bool FSkyAtmosphereCreatedAndReleasedTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// With a stationary sun every atmosphere is unbuilt, so a lost add or remove shows in the uncached interaction count.
	UTEST_NOT_NULL(TEXT("The stationary sun spawns"), SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 10.0f, EComponentMobility::Stationary));
	World.UpdateScene();
	const int32 UncachedWithoutAtmosphere = ReadAtmosphere(World).NumUncachedStaticLightingInteractions;
	USkyAtmosphereComponent* Kept = SpawnAtmosphere(World, 1.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
	{
		C.TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
	});
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Kept);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Kept, State));
	UTEST_FALSE(TEXT("The atmosphere is unbuilt"), State.bStaticLightingBuilt);
	TestEqual(TEXT("The unbuilt atmosphere holds one interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere + 1);

	USkyAtmosphereComponent* OneTick = SpawnAtmosphere(World, 2.0f);
	UTEST_NOT_NULL(TEXT("The one tick atmosphere spawns"), OneTick);
	World.GetWorld()->DestroyActor(OneTick->GetOwner());
	UTEST_TRUE(TEXT("An atmosphere registered and destroyed in one tick leaves the kept one in use"), ExpectComponentSetup(*this, World, *Kept, TEXT("One tick"), State));
	TestEqual(TEXT("An atmosphere registered and destroyed in one tick holds no interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere + 1);

	USkyAtmosphereComponent* ShortLived = SpawnAtmosphere(World, 3.0f);
	UTEST_NOT_NULL(TEXT("The short lived atmosphere spawns"), ShortLived);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	ShortLived->SetMieAnisotropy(0.2f);
	ShortLived->SetWorldLocation(FVector(0.0, 0.0, 100.0));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	World.GetWorld()->DestroyActor(ShortLived->GetOwner());
	CloseStateStreamTick(*World.GetWorld());
	UTEST_TRUE(TEXT("An atmosphere created, updated and destroyed over ticks consumed together leaves the kept one in use"), ExpectComponentSetup(*this, World, *Kept, TEXT("Several ticks"), State));
	TestEqual(TEXT("An atmosphere created and destroyed over ticks consumed together holds no interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere + 1);

	// A move and an update in separate ticks consumed together, in both orders: the move uses the radius the update sent.
	Kept->SetBottomRadius(5000.0f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Kept->SetWorldLocation(FVector(0.0, 0.0, 100000.0));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	UTEST_TRUE(TEXT("An update then a move consumed together"), ExpectComponentSetup(*this, World, *Kept, TEXT("Update then move"), State));
	TestEqual(TEXT("An update then a move place the planet with the new radius"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, 1.0 - 5000.0));
	Kept->SetWorldLocation(FVector(0.0, 0.0, 200000.0));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Kept->SetBottomRadius(4000.0f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	UTEST_TRUE(TEXT("A move then an update consumed together"), ExpectComponentSetup(*this, World, *Kept, TEXT("Move then update"), State));
	TestEqual(TEXT("A move then an update place the planet with the new radius"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, 2.0 - 4000.0));

	Kept->SetMieAnisotropy(0.5f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Kept->SetMieAnisotropy(0.6f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	UTEST_TRUE(TEXT("Updated twice over ticks consumed together"), ExpectComponentSetup(*this, World, *Kept, TEXT("Updated twice"), State));
	TestEqual(TEXT("The last update wins"), State.Setup->MiePhaseG, 0.6f, Exact);
	TestEqual(TEXT("Updated twice, the atmosphere holds one interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere + 1);

	// The entity released by a re-register keeps its last move in the window; the component's new entity has the same id and a later transform.
	Kept->SetWorldLocation(FVector(0.0, 0.0, 300000.0));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	Kept->SetWorldLocation(FVector(0.0, 0.0, 400000.0));
	Kept->ReregisterComponent();
	UTEST_TRUE(TEXT("Moved, then moved again and re-registered before one update"), ExpectComponentSetup(*this, World, *Kept, TEXT("Re-registered after a move"), State));
	TestEqual(TEXT("The re-registered atmosphere has its own transform, not the released entity's last move"), State.Setup->PlanetCenterKm, FVector(0.0, 0.0, 4.0 - 4000.0));

	Kept->UnregisterComponent();
	TestTrue(TEXT("Updates leave a single atmosphere"), ReadIsEmpty(World));
	TestEqual(TEXT("Removing the last atmosphere gives every interaction back"), ReadAtmosphere(World).NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere);
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereEntityLifetimeTest, "EntityLifetime")
bool FSkyAtmosphereEntityLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
	{
		C.TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	});
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	const uint32 HandleId = Atmosphere->GetStateStreamHandle().GetHandleId();
	const FSkyAtmosphereSceneProxy* Proxy = State.Proxy;

	Atmosphere->SetWorldLocation(FVector(100000.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("A move keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("A move updates the proxy the renderer has"), State.Proxy, Proxy);
	TestEqual(TEXT("A move reaches the renderer"), State.Setup->PlanetCenterKm, FVector(1.0, 0.0, 0.0));
	TestEqual(TEXT("A move keeps the atmosphere's entity"), Atmosphere->GetStateStreamHandle().GetHandleId(), HandleId);

	// Setters and overrides update the proxy in place; only a render state recreate releases the entity.
	Atmosphere->SetMieAnisotropy(0.4f);
	UTEST_TRUE(TEXT("An update keeps the atmosphere"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Setter"), State));
	TestEqual(TEXT("An update changes the proxy the renderer has"), State.Proxy, Proxy);
	Atmosphere->OverrideAtmosphereLightDirection(0, FVector(0.0, 0.0, 1.0));
	UTEST_TRUE(TEXT("An override keeps the atmosphere"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestEqual(TEXT("The override reaches the renderer"), State.LightDirections[0], FVector(0.0, 0.0, 1.0));
	TestEqual(TEXT("Updates and overrides keep the atmosphere's entity"), Atmosphere->GetStateStreamHandle().GetHandleId(), HandleId);
	Atmosphere->MieExponentialDistribution = 2.0f;
	Atmosphere->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("MarkRenderStateDirty re-adds the atmosphere"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("MarkRenderStateDirty"), State));
	Atmosphere->SetVisibility(false);
	TestTrue(TEXT("Hiding removes the atmosphere"), ReadIsEmpty(World));
	TestFalse(TEXT("Hiding releases the entity"), Atmosphere->HasStateStreamHandle());
	Atmosphere->SetVisibility(true);
	UTEST_TRUE(TEXT("Showing adds the atmosphere back"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("Shown"), State));

	Atmosphere->UnregisterComponent();
	TestTrue(TEXT("One unregister empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmospherePathTracerInvalidationTest, "PathTracerInvalidation")
bool FSkyAtmospherePathTracerInvalidationTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
#if RHI_RAYTRACING
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	USkyAtmosphereComponent* A = SpawnAtmosphere(World, 1.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* B = SpawnAtmosphere(World, 2.0f);
	UTEST_NOT_NULL(TEXT("Atmosphere A spawns"), A);
	UTEST_NOT_NULL(TEXT("Atmosphere B spawns"), B);
	const auto ReadInvalidations = [&World]()
	{
		World.UpdateScene();
		return ReadAtmosphere(World).PathTracingInvalidations;
	};
	uint32 Invalidations = ReadInvalidations();
	TestEqual(TEXT("A frame without changes keeps the path traced output"), ReadInvalidations(), Invalidations);

	// Every add and remove, and every update of the atmosphere in use, invalidates the accumulated path tracing; a move does not.
	A->SetMieAnisotropy(0.3f);
	TestEqual(TEXT("An update of the atmosphere below the top keeps the path traced output"), ReadInvalidations(), Invalidations);
	B->SetMieAnisotropy(0.3f);
	TestTrue(TEXT("An update of the atmosphere in use invalidates the path traced output"), ReadInvalidations() > Invalidations);
	Invalidations = ReadInvalidations();
	B->SetWorldLocation(FVector(0.0, 0.0, 500.0));
	TestEqual(TEXT("A move keeps the path traced output"), ReadInvalidations(), Invalidations);
	B->SetVisibility(false);
	TestTrue(TEXT("Hiding an atmosphere below the top invalidates the path traced output"), ReadInvalidations() > Invalidations);
	Invalidations = ReadInvalidations();
	B->SetVisibility(true);
	TestTrue(TEXT("Showing an atmosphere invalidates the path traced output"), ReadInvalidations() > Invalidations);
	Invalidations = ReadInvalidations();
	A->UnregisterComponent();
	B->UnregisterComponent();
	TestTrue(TEXT("Removing the atmospheres invalidates the path traced output"), ReadInvalidations() > Invalidations);
	TestTrue(TEXT("Removing the atmospheres empties the scene"), ReadIsEmpty(World));
#else
	AddInfo(TEXT("Skipped: the path traced output is only invalidated with ray tracing."));
#endif
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereEntityIndexReuseTest, "EntityIndexReuse")
bool FSkyAtmosphereEntityIndexReuseTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// With a stationary sun every atmosphere is unbuilt, so an entry left behind or lost shows in the uncached interaction count.
	UTEST_NOT_NULL(TEXT("The stationary sun spawns"), SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 10.0f, EComponentMobility::Stationary));
	World.UpdateScene();
	const int32 UncachedWithoutAtmosphere = ReadAtmosphere(World).NumUncachedStaticLightingInteractions;

	const auto Spawn = [&World](float Tag)
	{
		return SpawnAtmosphere(World, Tag, FVector(0.0, 0.0, 100000.0 * Tag), [Tag](USkyAtmosphereComponent& C)
		{
			C.BottomRadius = 6000.0f + 100.0f * Tag;
			C.TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
		});
	};
	USkyAtmosphereComponent* A = Spawn(1.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* B = Spawn(2.0f);
	World.UpdateScene();
	USkyAtmosphereComponent* C = Spawn(3.0f);
	UTEST_NOT_NULL(TEXT("Atmosphere A spawns"), A);
	UTEST_NOT_NULL(TEXT("Atmosphere B spawns"), B);
	UTEST_NOT_NULL(TEXT("Atmosphere C spawns"), C);
	TMap<float, FString> Names = { { 1.0f, TEXT("A") }, { 2.0f, TEXT("B") }, { 3.0f, TEXT("C") }, { 4.0f, TEXT("D") }, { 5.0f, TEXT("E") } };
	TestEqual(TEXT("The last atmosphere added is in use"), ReadActiveName(World, Names), FString(TEXT("C")));
	const uint32 IdA = A->GetStateStreamHandle().GetHandleId();
	const uint32 IdB = B->GetStateStreamHandle().GetHandleId();

	World.GetWorld()->DestroyActor(A->GetOwner());
	World.GetWorld()->DestroyActor(B->GetOwner());
	TestEqual(TEXT("Removing two atmospheres below the top keeps the top in use"), ReadActiveName(World, Names), FString(TEXT("C")));
	// A freed index is handed out again once the tick that deleted its entity retires, a few scene updates later.
	World.UpdateScene();
	World.UpdateScene();
	World.UpdateScene();
	// D reuses a freed index below the live C's, yet is newer: the order cannot come from the indices.
	USkyAtmosphereComponent* D = Spawn(4.0f);
	UTEST_NOT_NULL(TEXT("The new atmosphere actor spawns"), D);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("An atmosphere on a reused index below a live one's is put in use"), ExpectComponentSetup(*this, World, *D, TEXT("D"), State));
	TestEqual(TEXT("The new atmosphere takes the lowest freed entity index"), D->GetStateStreamHandle().GetHandleId(), FMath::Min(IdA, IdB));
	TestTrue(TEXT("The new atmosphere's entity index is below the live one's"), D->GetStateStreamHandle().GetHandleId() < C->GetStateStreamHandle().GetHandleId());

	USkyAtmosphereComponent* E = Spawn(5.0f);
	UTEST_NOT_NULL(TEXT("The second new atmosphere actor spawns"), E);
	UTEST_TRUE(TEXT("The second new atmosphere is put in use"), ExpectComponentSetup(*this, World, *E, TEXT("E"), State));
	TestEqual(TEXT("The second new atmosphere takes the other freed entity index"), E->GetStateStreamHandle().GetHandleId(), FMath::Max(IdA, IdB));
	D->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("An atmosphere on a reused index re-added after another is above it"), ExpectComponentSetup(*this, World, *D, TEXT("D"), State));
	TestEqual(TEXT("Each atmosphere on a reused index holds its own interaction"), State.NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere + 3);
	E->SetWorldLocation(FVector(0.0, 300000.0, 0.0));
	D->UnregisterComponent();
	UTEST_TRUE(TEXT("Below the top is the other atmosphere on a reused index, with its own move"), ExpectComponentSetup(*this, World, *E, TEXT("E"), State));
	TestEqual(TEXT("The move reaches the atmosphere that reused the index, not the one released from it"), State.Setup->PlanetCenterKm, FVector(0.0, 3.0, 0.0));
	E->UnregisterComponent();
	UTEST_TRUE(TEXT("Below them is the atmosphere that was never released"), ExpectComponentSetup(*this, World, *C, TEXT("C"), State));
	C->UnregisterComponent();
	TestTrue(TEXT("Nothing released is left in the scene"), ReadIsEmpty(World));
	TestEqual(TEXT("Every interaction is given back"), ReadAtmosphere(World).NumUncachedStaticLightingInteractions, UncachedWithoutAtmosphere);
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereWrittenBeforeFirstSceneUpdateTest, "WrittenBeforeFirstSceneUpdate")
bool FSkyAtmosphereWrittenBeforeFirstSceneUpdateTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	if (!GIsThreadedRendering)
	{
		AddInfo(TEXT("Skipped: holding the render commands back needs a rendering thread."));
		return true;
	}

	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	AActor* Owner = World.GetWorld()->SpawnActor<AActor>();
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Owner);

	// The gate holds the render thread while the world writes several ticks. The wait is bounded, so a flush on the game thread fails the test instead of hanging it.
	FEvent* Gate = FPlatformProcess::GetSynchEventFromPool(true);
	bool bGateTimedOut = false;
	ENQUEUE_RENDER_COMMAND(SkyAtmosphereTestGate)([Gate, &bGateTimedOut](FRHICommandListImmediate&)
	{
		bGateTimedOut = !Gate->Wait(FTimespan::FromSeconds(30.0));
	});
	USkyAtmosphereComponent* Atmosphere = NewObject<USkyAtmosphereComponent>(Owner);
	Owner->SetRootComponent(Atmosphere);
	Atmosphere->TransformMode = ESkyAtmosphereTransformMode::PlanetCenterAtComponentTransform;
	Atmosphere->RegisterComponent();
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Atmosphere->SetMieAnisotropy(0.4f);
	Atmosphere->SetWorldLocation(FVector(100000.0, 0.0, 0.0));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Atmosphere->SetWorldLocation(FVector(200000.0, 0.0, 0.0));
	Gate->Trigger();
	FlushRenderingCommands();
	FPlatformProcess::ReturnSynchEventToPool(Gate);
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bGateTimedOut);

	FAtmosphereState State;
	UTEST_TRUE(TEXT("An atmosphere written before the scene's first update arrives with its last state"), ExpectComponentSetup(*this, World, *Atmosphere, TEXT("First update"), State));
	TestEqual(TEXT("The last update made before the first scene update is used"), State.Setup->MiePhaseG, 0.4f, Exact);
	TestEqual(TEXT("The last move made before the first scene update is used"), State.Setup->PlanetCenterKm, FVector(2.0, 0.0, 0.0));
	Atmosphere->UnregisterComponent();
	TestTrue(TEXT("One unregister empties the scene"), ReadIsEmpty(World));
	return true;
}

UE_IMPLEMENT_SKY_ATMOSPHERE_SCENE_TEST(FSkyAtmosphereRealTimeSkyLightCaptureTest, "RealTimeSkyLightCapture")
bool FSkyAtmosphereRealTimeSkyLightCaptureTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// What the last rendered frame did for the scene's sky light capture: the LUTs it made for the capture are kept on the scene, and released when unused.
	struct FCaptureState
	{
		bool bHasSkyLight = false;
		bool bRealTimeCapture = false;
		bool bCaptureReady = false;
		bool bSkyViewLut = false;
		bool bCamera360APLut = false;
		uint32 LUTsKey = 0;
		/** Sum of the texels of the capture's sky view LUT, which depend on where the capture is made. */
		FLinearColor SkyViewLutSum = FLinearColor::Transparent;
	};
	const auto RenderAndRead = [&World]()
	{
		// The first frame after an atmosphere change regenerates the transmittance LUTs, which the capture LUTs are never cached with.
		RenderFrame(World);
		RenderFrame(World);
		FCaptureState State;
		World.ReadRenderThread([&State](FScene& Scene)
		{
			const FReflectionEnvironmentSceneExtension& Reflection = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
			State.bHasSkyLight = Reflection.GetSkyLight() != nullptr;
			State.bRealTimeCapture = Reflection.IsSkyLightRealTimeCaptureEnabled();
			State.bCaptureReady = Reflection.CanSampleSkyLightRealTimeCaptureData();
			const FSkyAtmosphereSceneExtension& Extension = Scene.GetExtension<FSkyAtmosphereSceneExtension>();
			State.bSkyViewLut = Extension.RealTimeReflectionCaptureSkyAtmosphereViewLutTexture.IsValid();
			State.bCamera360APLut = Extension.RealTimeReflectionCaptureCamera360APLutTexture.IsValid();
			if (State.bSkyViewLut)
			{
				FRHITexture* SkyViewLut = Extension.RealTimeReflectionCaptureSkyAtmosphereViewLutTexture->GetRHI();
				TArray<FLinearColor> Texels;
				FRHICommandListImmediate::Get().ReadSurfaceData(SkyViewLut, FIntRect(FIntPoint::ZeroValue, SkyViewLut->GetSizeXY()), Texels, FReadSurfaceDataFlags(RCM_MinMax));
				for (const FLinearColor& Texel : Texels)
				{
					State.SkyViewLutSum += Texel;
				}
			}
			if (const FSkyAtmosphereRenderSceneInfo* SceneInfo = Extension.GetSkyAtmosphereSceneInfo())
			{
				State.LUTsKey = SceneInfo->RealTimeReflectionCaptureLUTsKey;
			}
		});
		return State;
	};

	UTEST_NOT_NULL(TEXT("The sun spawns"), SpawnSun(World, FRotator(-30.0, 0.0, 0.0), 10.0f, EComponentMobility::Movable));
	USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
	UTEST_NOT_NULL(TEXT("The atmosphere actor spawns"), Atmosphere);
	FAtmosphereState State;
	UTEST_TRUE(TEXT("The atmosphere is added"), ReadActiveAtmosphere(*this, World, *Atmosphere, State));
	TestFalse(TEXT("Without a sky light the frame makes no capture LUT"), RenderAndRead().bSkyViewLut);

	ASkyLight* SkyLight = SpawnRealTimeSkyLight(World);
	UTEST_NOT_NULL(TEXT("The sky light spawns"), SkyLight);
	if (!SkyLight->GetLightComponent()->IsRealTimeCaptureEnabled())
	{
		AddInfo(TEXT("Skipped: real-time sky light capture is disabled (r.SkyLight.RealTimeReflectionCapture)."));
		return true;
	}
	const FCaptureState Captured = RenderAndRead();
	UTEST_TRUE(TEXT("The scene captures a real-time sky light in real time"), Captured.bRealTimeCapture);
	TestTrue(TEXT("The sky light's real-time capture is ready to sample"), Captured.bCaptureReady);
	TestTrue(TEXT("A real-time sky light makes the frame keep the sky view LUT of its capture"), Captured.bSkyViewLut);
	TestFalse(TEXT("Without a sky material or a cloud the capture needs no aerial perspective LUT"), Captured.bCamera360APLut);

	SkyLight->SetActorLocation(FVector(0.0, 0.0, 1000000.0));
	const FLinearColor RaisedSkyViewLut = RenderAndRead().SkyViewLutSum;
	SkyLight->SetActorLocation(FVector::ZeroVector);
	// A sum of thousands of GPU texels: relative tolerance for float rounding that depends on earlier GPU work.
	const float LutSumTolerance = 1e-5f * Captured.SkyViewLutSum.GetMax();
	const FLinearColor MovedBackSkyViewLut = RenderAndRead().SkyViewLutSum;
	TestTrue(FString::Printf(TEXT("Moved back, the sky light captures the sky view LUT it had %s, got %s"), *DescribeColor(Captured.SkyViewLutSum), *DescribeColor(MovedBackSkyViewLut)),
		MovedBackSkyViewLut.Equals(Captured.SkyViewLutSum, LutSumTolerance));
	TestFalse(TEXT("A sky light high in the atmosphere captures the sky view LUT from where it is"), RaisedSkyViewLut.Equals(Captured.SkyViewLutSum, LutSumTolerance));

	const IConsoleVariable* StateVersioning = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SkyAtmosphere.StateVersioning"));
	UTEST_NOT_NULL(TEXT("The state versioning cvar exists"), StateVersioning);
	if (StateVersioning->GetBool())
	{
		TestNotEqual(TEXT("The capture LUTs are cached under a key"), Captured.LUTsKey, 0u);
		TestEqual(TEXT("Frames without changes reuse the capture LUTs"), RenderAndRead().LUTsKey, Captured.LUTsKey);

		Atmosphere->SetRayleighScatteringScale(0.05f);
		const uint32 UpdatedKey = RenderAndRead().LUTsKey;
		TestNotEqual(TEXT("An atmosphere update regenerates the capture LUTs"), UpdatedKey, Captured.LUTsKey);

		USkyAtmosphereComponent* Other = SpawnAtmosphere(World, 2.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
		{
			C.RayleighScatteringScale = 0.08f;
		});
		UTEST_NOT_NULL(TEXT("The second atmosphere spawns"), Other);
		const uint32 OtherKey = RenderAndRead().LUTsKey;
		TestNotEqual(TEXT("The capture follows the atmosphere added last"), OtherKey, UpdatedKey);
		Other->UnregisterComponent();
		TestEqual(TEXT("Removing the atmosphere on top gives the capture the one below"), RenderAndRead().LUTsKey, UpdatedKey);
	}

	AVolumetricCloud* Cloud = World.GetWorld()->SpawnActor<AVolumetricCloud>();
	UTEST_NOT_NULL(TEXT("The cloud spawns"), Cloud);
	TestTrue(TEXT("A cloud makes the capture keep the aerial perspective LUT as well"), RenderAndRead().bCamera360APLut);
	World.GetWorld()->DestroyActor(Cloud);
	TestFalse(TEXT("Without the cloud the capture releases the aerial perspective LUT"), RenderAndRead().bCamera360APLut);

	// A sky material rendered into the capture samples the aerial perspective LUT too.
	AStaticMeshActor* SkyDome = SpawnSkyDome(World, CreateAerialPerspectiveSkyMaterial(), FVector(1000.0, 0.0, 0.0), 100.0);
	UTEST_NOT_NULL(TEXT("The sky material mesh spawns"), SkyDome);
	TestTrue(TEXT("A visible sky material makes the capture keep the aerial perspective LUT without a cloud"), RenderAndRead().bCamera360APLut);
	World.GetWorld()->DestroyActor(SkyDome);
	TestFalse(TEXT("Without the sky material the capture releases the aerial perspective LUT"), RenderAndRead().bCamera360APLut);

	// A sky light that captures once stays the scene's sky light, so only its real-time flag keeps both capture LUTs away, cloud or not.
	Cloud = World.GetWorld()->SpawnActor<AVolumetricCloud>();
	UTEST_NOT_NULL(TEXT("The cloud spawns again"), Cloud);
	SkyLight->GetLightComponent()->SetRealTimeCaptureEnabled(false);
	USkyLightComponent::UpdateSkyCaptureContents(World.GetWorld());
	const FCaptureState Stopped = RenderAndRead();
	UTEST_TRUE(TEXT("A sky light that captures once is the scene's sky light"), Stopped.bHasSkyLight);
	TestFalse(TEXT("A sky light that stops capturing in real time is not captured"), Stopped.bRealTimeCapture);
	TestFalse(TEXT("A sky light that stops capturing in real time releases the capture LUT"), Stopped.bSkyViewLut);
	TestFalse(TEXT("A sky light that stops capturing in real time releases the aerial perspective LUT, even with a cloud"), Stopped.bCamera360APLut);
	return true;
}

namespace SkyAtmosphereTests
{

struct FCaptureConfiguration
{
	const TCHAR* Name;
	/** Null for the control, which has no atmosphere. False when it could not build the scene. */
	TFunction<bool(const FSceneSystemTestWorld&)> Populate;
	float SunPitch = -35.0f;
};

void SetModifiedScattering(USkyAtmosphereComponent& Atmosphere)
{
	Atmosphere.SetRayleighScatteringScale(0.06f);
	Atmosphere.SetRayleighScattering(FLinearColor(0.6f, 0.4f, 1.0f));
	Atmosphere.SetMieScatteringScale(0.02f);
	Atmosphere.SetMieAnisotropy(0.6f);
	Atmosphere.SetOtherAbsorptionScale(0.004f);
	Atmosphere.SetOtherAbsorption(FLinearColor(0.2f, 1.0f, 0.1f));
}

/** A floor to the horizon, cubes at growing distance and a sun ahead of the camera, so sky, aerial perspective and sun transmittance all show. Each call builds its own world. */
FCapturedFrame CaptureConfiguration(FAutomationTestBase& Test, const FCaptureConfiguration& Configuration)
{
	FSceneSystemTestWorld World(Test);
	if (!World.IsValid())
	{
		return FCapturedFrame();
	}
	World.SpawnFloor(200000.0);
	for (int32 Index = 0; Index < 6; ++Index)
	{
		World.SpawnCube(FVector(1000.0 * FMath::Pow(2.0, double(Index)), (Index % 2) != 0 ? 1000.0 : -1000.0, 300.0), 600.0);
	}
	if (!Test.TestNotNull(TEXT("The sun spawns"), SpawnSun(World, FRotator(Configuration.SunPitch, 180.0, 0.0), 10.0f, EComponentMobility::Movable)))
	{
		return FCapturedFrame();
	}
	if (Configuration.Populate && !Test.TestTrue(FString::Printf(TEXT("%s builds its scene"), Configuration.Name), Configuration.Populate(World)))
	{
		return FCapturedFrame();
	}
	for (TObjectIterator<USkyAtmosphereComponent> It; It; ++It)
	{
		if (It->GetWorld() == World.GetWorld() && !ExpectEntity(Test, **It))
		{
			return FCapturedFrame();
		}
	}

	FFrameCaptureSettings Settings;
	Settings.ViewLocation = FVector(-500.0, 0.0, 1500.0);
	Settings.ViewRotation = FRotator(-2.0, 0.0, 0.0);
	Settings.HorizontalFOV = 60.0f;
	Settings.Exposure = 0.6f;
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(SkyLightTimeSliceCVarName, 0);
	return Capture.Capture();
}

/** Mean 8-bit sRGB color of the rows from FirstTwelfth / 12 to EndTwelfth / 12 of the frame's height; black for an empty frame. */
FLinearColor MeanRows(const FCapturedFrame& Frame, uint64 FirstTwelfth, uint64 EndTwelfth)
{
	const uint64 Width = uint64(FMath::Max(Frame.Size.X, 0));
	const uint64 Height = uint64(FMath::Max(Frame.Size.Y, 0));
	const uint64 FirstPixel = Width * (Height * FirstTwelfth / 12);
	const uint64 EndPixel = Width * (Height * EndTwelfth / 12);
	if (uint64(Frame.Pixels.Num()) != Width * Height || EndPixel <= FirstPixel)
	{
		return FLinearColor::Black;
	}
	double Sum[3] = {};
	for (uint64 Index = FirstPixel; Index < EndPixel; ++Index)
	{
		const FColor& Pixel = Frame.Pixels[int32(Index)];
		Sum[0] += Pixel.R;
		Sum[1] += Pixel.G;
		Sum[2] += Pixel.B;
	}
	const double Count = double(EndPixel - FirstPixel);
	return FLinearColor(float(Sum[0] / Count), float(Sum[1] / Count), float(Sum[2] / Count));
}

float MeanChannel(const FLinearColor& Color)
{
	return (Color.R + Color.G + Color.B) / 3.0f;
}

} // namespace SkyAtmosphereTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSkyAtmosphereFrameCaptureTest, UE_SKY_ATMOSPHERE_TEST_ROOT ".FrameCapture", SkyAtmosphereTests::TestFlags)
bool FSkyAtmosphereFrameCaptureTest::RunTest(const FString& Parameters)
{
	using namespace SkyAtmosphereTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	const TArray<FCaptureConfiguration> Configurations =
	{
		{ TEXT("AtmosphereOff"), nullptr },
		{ TEXT("Default"), [](const FSceneSystemTestWorld& World) { return SpawnAtmosphere(World) != nullptr; } },
		{ TEXT("Scattering"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
				if (Atmosphere)
				{
					SetModifiedScattering(*Atmosphere);
				}
				return Atmosphere != nullptr;
			} },
		{ TEXT("LowSun"), [](const FSceneSystemTestWorld& World) { return SpawnAtmosphere(World) != nullptr; }, -4.0f },
		{ TEXT("Stack"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Bottom = SpawnAtmosphere(World);
				World.UpdateScene();
				USkyAtmosphereComponent* Top = SpawnAtmosphere(World);
				if (Top)
				{
					SetModifiedScattering(*Top);
				}
				return Bottom && Top;
			} },
		{ TEXT("HeightFog"), [](const FSceneSystemTestWorld& World)
			{
				return SpawnAtmosphere(World) && World.GetWorld()->SpawnActor<AExponentialHeightFog>(FVector::ZeroVector, FRotator::ZeroRotator);
			} },
		{ TEXT("LightDirectionOverride"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
				if (Atmosphere)
				{
					World.UpdateScene();
					Atmosphere->OverrideAtmosphereLightDirection(0, FVector(1.0, 0.0, 0.08).GetSafeNormal());
				}
				return Atmosphere != nullptr;
			} },
		{ TEXT("Moved"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World, 1.0f, FVector::ZeroVector, [](USkyAtmosphereComponent& C)
				{
					C.TransformMode = ESkyAtmosphereTransformMode::PlanetTopAtComponentTransform;
				});
				if (Atmosphere)
				{
					World.UpdateScene();
					Atmosphere->SetWorldLocation(FVector(0.0, 0.0, -300000.0));
				}
				return Atmosphere != nullptr;
			} },
		{ TEXT("Changed"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
				if (Atmosphere)
				{
					World.UpdateScene();
					SetModifiedScattering(*Atmosphere);
				}
				return Atmosphere != nullptr;
			} },
		{ TEXT("RealTimeSkyLight"), [](const FSceneSystemTestWorld& World) { return SpawnAtmosphere(World) && SpawnRealTimeSkyLight(World); } },
		{ TEXT("RealTimeSkyLightScattering"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
				if (Atmosphere)
				{
					SetModifiedScattering(*Atmosphere);
				}
				return Atmosphere && SpawnRealTimeSkyLight(World);
			} },
		// The sky light captures the atmosphere first, so the capture of the recreated atmosphere must replace what it captured.
		{ TEXT("RealTimeSkyLightChanged"), [](const FSceneSystemTestWorld& World)
			{
				USkyAtmosphereComponent* Atmosphere = SpawnAtmosphere(World);
				if (!Atmosphere || !SpawnRealTimeSkyLight(World))
				{
					return false;
				}
				RenderFrame(World);
				SetModifiedScattering(*Atmosphere);
				return true;
			} },
		// Kilometres above the ground, so a capture made from anywhere but the sky light lights the scene differently.
		{ TEXT("RealTimeSkyLightRaised"), [](const FSceneSystemTestWorld& World) { return SpawnAtmosphere(World) && SpawnRealTimeSkyLight(World, FVector(0.0, 0.0, 1000000.0)); } },
		// A sky dome around the scene: the sky light captures only what the dome's material reads from the capture's aerial perspective LUT.
		{ TEXT("RealTimeSkyLightSkyMaterial"), [](const FSceneSystemTestWorld& World)
			{
				return SpawnAtmosphere(World) && SpawnRealTimeSkyLight(World) && SpawnSkyDome(World, CreateAerialPerspectiveSkyMaterial(), FVector::ZeroVector, 4000000.0);
			} },
	};
	const int32 DefaultIndex = 1;
	const int32 ScatteringIndex = 2;
	const int32 LowSunIndex = 3;
	const int32 StackIndex = 4;
	const int32 HeightFogIndex = 5;
	const int32 LightDirectionOverrideIndex = 6;
	const int32 MovedIndex = 7;
	const int32 ChangedIndex = 8;
	const int32 RealTimeSkyLightIndex = 9;
	const int32 RealTimeSkyLightScatteringIndex = 10;
	const int32 RealTimeSkyLightChangedIndex = 11;
	const int32 RealTimeSkyLightRaisedIndex = 12;
	const int32 RealTimeSkyLightSkyMaterialIndex = 13;

	FFrameCaptureSession Session(*this, TEXT("SkyAtmosphere"));
	TArray<FCapturedFrame> FirstTakes;
	for (const FCaptureConfiguration& Configuration : Configurations)
	{
		// The second take is independent of the first, as a capture in a later session is.
		FirstTakes.Add(CaptureConfiguration(*this, Configuration));
		const FCapturedFrame SecondTake = CaptureConfiguration(*this, Configuration);
		Session.Save(Configuration.Name, TEXT("A"), FirstTakes.Last());
		Session.Save(Configuration.Name, TEXT("B"), SecondTake);
		FFrameDifference Noise;
		if (CompareFrames(*this, FirstTakes.Last(), SecondTake, Noise))
		{
			Session.AddNoiseSample(Configuration.Name, Noise);
		}
	}

	// A capture that silently renders no atmosphere matches the control, and a setting the renderer drops matches the default atmosphere.
	constexpr float MinMeanDifference = 1.0f;
	for (int32 Index = 1; Index < Configurations.Num(); ++Index)
	{
		FFrameDifference Difference;
		if (CompareFrames(*this, FirstTakes[Index], FirstTakes[0], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[0].Name, Difference, MinMeanDifference);
		}
		if (Index > 1 && CompareFrames(*this, FirstTakes[Index], FirstTakes[1], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[1].Name, Difference, MinMeanDifference);
		}
	}

	// Of two atmospheres the renderer draws the last one added, and an update of a live atmosphere renders as the atmosphere created with it.
	for (const int32 Index : { StackIndex, ChangedIndex })
	{
		FFrameDifference Difference;
		if (CompareFrames(*this, FirstTakes[Index], FirstTakes[ScatteringIndex], Difference))
		{
			Session.ExpectWithinNoise(Configurations[Index].Name, Configurations[ScatteringIndex].Name, Difference);
		}
	}

	// The real-time sky light lights the scene with the atmosphere it captures from where it is, and an update of the captured atmosphere reaches the capture.
	for (const int32 Index : { RealTimeSkyLightScatteringIndex, RealTimeSkyLightChangedIndex, RealTimeSkyLightRaisedIndex, RealTimeSkyLightSkyMaterialIndex })
	{
		FFrameDifference Difference;
		if (CompareFrames(*this, FirstTakes[Index], FirstTakes[RealTimeSkyLightIndex], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[RealTimeSkyLightIndex].Name, Difference, MinMeanDifference);
		}
	}

	// Absolute checks on frame rows (twelfths: zenith 0-1, sky above the horizon 4-5, floor 8-12), so a render wrong without a reference fails.
	{
		const auto Expect = [this](const TCHAR* What, const bool bHolds, const FLinearColor& Measured)
		{
			TestTrue(FString::Printf(TEXT("%s (measured %s)"), What, *DescribeColor(Measured)), bHolds);
		};
		const TArray<FCapturedFrame>& Frames = FirstTakes;
		const FLinearColor DefaultZenith = MeanRows(Frames[DefaultIndex], 0, 1);
		const FLinearColor DefaultHorizon = MeanRows(Frames[DefaultIndex], 4, 5);
		const FLinearColor DefaultFloor = MeanRows(Frames[DefaultIndex], 8, 12);

		const FLinearColor OffZenith = MeanRows(Frames[0], 0, 1);
		Expect(TEXT("Without an atmosphere the sky is black"), FMath::Max3(OffZenith.R, OffZenith.G, OffZenith.B) < 1.0f, OffZenith);
		Expect(TEXT("Rayleigh scattering makes the zenith blue"), DefaultZenith.B > DefaultZenith.G + 10.0f && DefaultZenith.G > DefaultZenith.R + 10.0f, DefaultZenith);
		Expect(TEXT("The sky is brighter toward the horizon than at the zenith"), MeanChannel(DefaultHorizon) > MeanChannel(DefaultZenith) + 20.0f, DefaultHorizon);

		const FLinearColor ScatteringZenith = MeanRows(Frames[ScatteringIndex], 0, 1);
		Expect(TEXT("Rayleigh scattering heavy in red makes the zenith more red than green"), ScatteringZenith.R > ScatteringZenith.G + 5.0f, ScatteringZenith);

		for (const int32 Index : { LowSunIndex, LightDirectionOverrideIndex })
		{
			const FLinearColor Horizon = MeanRows(Frames[Index], 4, 5);
			const FLinearColor Floor = MeanRows(Frames[Index], 8, 12);
			Expect(*FString::Printf(TEXT("%s: a sun low in the atmosphere reddens the sky above the horizon"), Configurations[Index].Name), Horizon.R > Horizon.B + 60.0f, Horizon);
			Expect(*FString::Printf(TEXT("%s: the long path of a low sun's light reddens the floor"), Configurations[Index].Name), Floor.R > 3.0f * Floor.B, Floor);
		}

		const FLinearColor FogHorizon = MeanRows(Frames[HeightFogIndex], 4, 5);
		Expect(TEXT("Height fog in front of the horizon hides the bright horizon sky"), MeanChannel(DefaultHorizon) > MeanChannel(FogHorizon) + 30.0f, FogHorizon);
		const FLinearColor MovedZenith = MeanRows(Frames[MovedIndex], 0, 1);
		Expect(TEXT("A camera higher above the planet sees a darker zenith"), MeanChannel(DefaultZenith) > MeanChannel(MovedZenith) + 10.0f, MovedZenith);

		const FLinearColor SkyLightFloor = MeanRows(Frames[RealTimeSkyLightIndex], 8, 12);
		const FLinearColor SkyLightGain = SkyLightFloor - DefaultFloor;
		Expect(TEXT("The real-time sky light adds the blue sky to the floor"), SkyLightGain.R > 0.0f && SkyLightGain.B > SkyLightGain.R + 3.0f, SkyLightGain);
		const FLinearColor RaisedFloor = MeanRows(Frames[RealTimeSkyLightRaisedIndex], 8, 12);
		Expect(TEXT("A sky light capturing under the darker sky high in the atmosphere lights the floor less than one on the ground, but still lights it"),
			RaisedFloor.B > DefaultFloor.B + 2.0f && RaisedFloor.B < SkyLightFloor.B - 2.0f, RaisedFloor);
		const FLinearColor SkyMaterialFloor = MeanRows(Frames[RealTimeSkyLightSkyMaterialIndex], 8, 12);
		Expect(TEXT("A sky dome that shows the capture's aerial perspective lights the floor through the real-time sky light"), SkyMaterialFloor.B > DefaultFloor.B + 4.0f, SkyMaterialFloor);
	}

	for (int32 Index = 0; Index < Configurations.Num(); ++Index)
	{
		Session.CompareWithReference(Configurations[Index].Name, FirstTakes[Index]);
	}
	Session.Finish();
	return true;
}

#undef UE_SKY_ATMOSPHERE_SETUP_MEMBERS
#undef UE_SKY_ATMOSPHERE_UNIFORM_MEMBERS
#undef UE_SKY_ATMOSPHERE_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
