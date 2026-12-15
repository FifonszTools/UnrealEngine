// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentRecreateRenderStateContext.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/Engine.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SkyLight.h"
#include "Engine/World.h"
#include "FogRendering.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "PathTracing.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "RenderingThread.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VolumetricCloudRendering.h"
#include "VolumetricCloudSceneProxy.h"

#define UE_VOLUMETRIC_CLOUD_TEST_ROOT "System.Renderer.VolumetricCloud"

#define UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(TestClass, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, UE_VOLUMETRIC_CLOUD_TEST_ROOT ".StateStream." TestName, VolumetricCloudTests::TestFlags)

// The scene side of volumetric clouds, read back from the renderer after each scene update. The renderer draws the most recently registered cloud only.
namespace VolumetricCloudTests
{

using namespace UE::Renderer::Tests;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

const TCHAR* const DefaultMaterialPath = TEXT("/Engine/EngineSky/VolumetricClouds/m_SimpleVolumetricCloud_Inst.m_SimpleVolumetricCloud_Inst");
const FName MaterialParameterName(TEXT("Cloud_GlobalDensity"));
/** Off at the lowest scalability level: the tests that check rendering pin it on. */
const TCHAR* const CloudCVarName = TEXT("r.VolumetricCloud");

/** What the renderer holds for the cloud it draws, copied out on the render thread. */
struct FCloudState
{
	bool bHasCloud = false;
	/** The drawn proxy's settings. */
	TOptional<UE::StateStream::VolumetricCloud::FParametersComponent> Proxy;
	const FVolumetricCloudSceneProxy* ProxyAddress = nullptr;
	bool bRenderInfoReferencesProxy = false;
	const FMaterialRenderProxy* MaterialProxy = nullptr;
	EMaterialDomain MaterialDomain = MD_MAX;
	bool bShouldRender = false;
	uint32 PathTracingInvalidations = 0;
};

/** The renderer's cloud as the render thread holds it now, with no scene update first. Dereferences the material proxy only when bReadMaterial. */
FCloudState ReadRenderThreadCloud(const FSceneSystemTestWorld& World, const bool bReadMaterial = true)
{
	FCloudState State;
	World.ReadRenderThread([&State, bReadMaterial](FScene& Scene)
	{
		const FVolumetricCloudSceneExtension& Extension = Scene.GetExtension<FVolumetricCloudSceneExtension>();
		State.bHasCloud = Extension.HasVolumetricCloud();
		if (const FVolumetricCloudRenderSceneInfo* Info = Extension.GetVolumetricCloudSceneInfo())
		{
			const FVolumetricCloudSceneProxy& Proxy = Info->GetVolumetricCloudSceneProxy();
			State.Proxy.Emplace(Proxy);
			State.ProxyAddress = &Proxy;
			State.MaterialProxy = Proxy.GetCloudVolumeMaterialRenderProxy();
			if (State.MaterialProxy && bReadMaterial)
			{
				const FMaterialRenderProxy* FallbackProxy = nullptr;
				State.MaterialDomain = State.MaterialProxy->GetMaterialWithFallback(Scene.GetFeatureLevel(), FallbackProxy).GetMaterialDomain();
			}
		}
		if (bReadMaterial)
		{
			State.bShouldRender = ShouldRenderVolumetricCloud(&Scene, FEngineShowFlags(ESFIM_Game));
		}
#if RHI_RAYTRACING
		State.PathTracingInvalidations = Scene.GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
#endif
	});
	return State;
}

/** Keeps clouds rendering for a test that checks ShouldRenderVolumetricCloud. */
struct FScopedCloudsOn
{
	FScopedCVar<int32> CVar{ CloudCVarName, 1, TEXT("VolumetricCloudTests") };
};

/** The renderer's cloud after a scene update, as the cloud passes read it. */
FCloudState ReadCloud(const FSceneSystemTestWorld& World)
{
	World.UpdateScene();
	return ReadRenderThreadCloud(World);
}

/** Renders one frame of the scene, which reads the drawn cloud's material render proxy. */
bool RenderFrame(const FSceneSystemTestWorld& World)
{
	FFrameCaptureSettings Settings;
	Settings.ViewRotation = FRotator(15.0, 0.0, 0.0);
	Settings.NumWarmupFrames = 0;
	FSceneFrameCapture Capture(World, Settings);
	return Capture.Capture().Size != FIntPoint::ZeroValue;
}

/** In the editor the first render thread lookup of a material submits its missing shaders; until they compile the cloud falls back to a surface material. */
void CompileDrawnCloudMaterial(const FSceneSystemTestWorld& World)
{
	ReadCloud(World);
	World.FinishCompilation();
}

/** A scalar parameter of the drawn cloud's material, as its render proxy evaluates it on the render thread; INDEX_NONE when it has none. */
float ReadMaterialScalar(const FSceneSystemTestWorld& World, const FName Name)
{
	World.UpdateScene();
	float Value = INDEX_NONE;
	World.ReadRenderThread([&Value, Name](FScene& Scene)
	{
		const FVolumetricCloudRenderSceneInfo* Info = Scene.GetExtension<FVolumetricCloudSceneExtension>().GetVolumetricCloudSceneInfo();
		const FMaterialRenderProxy* MaterialProxy = Info ? Info->GetVolumetricCloudSceneProxy().GetCloudVolumeMaterialRenderProxy() : nullptr;
		if (MaterialProxy)
		{
			const FMaterialRenderProxy* FallbackProxy = nullptr;
			const FMaterial& Material = MaterialProxy->GetMaterialWithFallback(Scene.GetFeatureLevel(), FallbackProxy);
			FMaterialParameterValue ParameterValue;
			const FMaterialRenderContext Context(MaterialProxy, Material, false);
			if (MaterialProxy->GetParameterValue(EMaterialParameterType::Scalar, FHashedMaterialParameterInfo(Name), ParameterValue, Context))
			{
				Value = ParameterValue.AsScalar();
			}
		}
	});
	return Value;
}

/** Clouds are told apart by the red channel of their ground albedo, which no test changes otherwise. */
FColor GetTagAlbedo(const uint8 Tag)
{
	return FColor(Tag, 170, 170);
}

/** Also fails the test when the registered cloud has no entity. */
UVolumetricCloudComponent* SpawnCloud(FAutomationTestBase& Test, const FSceneSystemTestWorld& World, const uint8 Tag = 0)
{
	AVolumetricCloud* Actor = World.GetWorld()->SpawnActor<AVolumetricCloud>();
	UVolumetricCloudComponent* Cloud = Actor ? Cast<UVolumetricCloudComponent>(Actor->GetRootComponent()) : nullptr;
	if (Cloud)
	{
		Test.TestTrue(TEXT("The registered cloud has an entity"), Cloud->HasStateStreamHandle());
		if (Tag)
		{
			Cloud->SetGroundAlbedo(GetTagAlbedo(Tag));
		}
	}
	return Cloud;
}

/** The name of the cloud the renderer draws after a scene update: "none" without a cloud, "?" for a cloud that is not named. */
FString ReadDrawnCloud(const FSceneSystemTestWorld& World, const TMap<uint8, FString>& Names)
{
	const FCloudState State = ReadCloud(World);
	if (!State.Proxy.IsSet())
	{
		return TEXT("none");
	}
	const FString* Name = Names.Find(State.Proxy->GroundAlbedo.R);
	return Name ? *Name : FString(TEXT("?"));
}

UMaterialInterface* LoadDefaultMaterial()
{
	return LoadObject<UMaterialInterface>(nullptr, DefaultMaterialPath);
}

} // namespace VolumetricCloudTests

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudAddRemoveTest, "AddAndRemove")
bool FVolumetricCloudAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	const FScopedCloudsOn CloudsOn;
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	const uint32 InitialInvalidations = ReadCloud(World).PathTracingInvalidations;

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UMaterialInterface* DefaultMaterial = LoadDefaultMaterial();
	UTEST_NOT_NULL(TEXT("The engine's simple volumetric cloud material"), DefaultMaterial);
	TestEqual(TEXT("Registering loads the default soft material"), Cloud->GetMaterial(), DefaultMaterial);
	TestFalse(TEXT("The renderer adds the cloud at the scene update, not at registration"), ReadRenderThreadCloud(World).bHasCloud);
	CompileDrawnCloudMaterial(World);

	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("Registering adds the cloud"), State.bHasCloud && State.Proxy.IsSet());
	TestEqual(TEXT("The layer bottom altitude is in kilometers"), State.Proxy->LayerBottomAltitudeKm, Cloud->LayerBottomAltitude);
	TestEqual(TEXT("The planet radius is in kilometers"), State.Proxy->PlanetRadiusKm, Cloud->PlanetRadius);
	TestEqual(TEXT("The reflection sample count scale is the current value, not the deprecated one"),
		State.Proxy->ReflectionViewSampleCountScale, Cloud->ReflectionViewSampleCountScaleValue);
	TestTrue(TEXT("The proxy holds the default material's render proxy"), State.MaterialProxy && State.MaterialProxy == DefaultMaterial->GetRenderProxy());
	TestEqual(TEXT("The default material is a volume material"), int32(State.MaterialDomain), int32(MD_Volume));
	TestTrue(TEXT("The default cloud renders"), State.bShouldRender);
#if RHI_RAYTRACING
	TestTrue(TEXT("Adding a cloud invalidates path traced output"), State.PathTracingInvalidations > InitialInvalidations);
#endif

	const uint32 InvalidationsBeforeRemove = State.PathTracingInvalidations;
	Cloud->UnregisterComponent();
	TestFalse(TEXT("Unregistering releases the entity"), Cloud->HasStateStreamHandle());
	State = ReadCloud(World);
	TestFalse(TEXT("Unregistering removes the cloud"), State.bHasCloud);
	TestFalse(TEXT("Without a cloud nothing renders"), State.bShouldRender);
#if RHI_RAYTRACING
	TestTrue(TEXT("Removing a cloud invalidates path traced output"), State.PathTracingInvalidations > InvalidationsBeforeRemove);
#endif

	Cloud->RegisterComponent();
	TestTrue(TEXT("Registering again adds the cloud again"), ReadCloud(World).bHasCloud);

	World.GetWorld()->DestroyActor(Cloud->GetOwner());
	TestFalse(TEXT("Destroying the actor removes the cloud"), ReadCloud(World).bHasCloud);
	return true;
}

// Every setting reaches the renderer with its own value: a field missing from UVolumetricCloudComponent::GetStateStreamParameters keeps the default.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudParametersMappingTest, "ParametersMapping")
bool FVolumetricCloudParametersMappingTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);

	// Distinct from each other and from the defaults; the flags are the opposite of the defaults.
	Cloud->LayerBottomAltitude = 1.5f;
	Cloud->LayerHeight = 2.5f;
	Cloud->TracingStartMaxDistance = 3.5f;
	Cloud->TracingStartDistanceFromCamera = 4.5f;
	Cloud->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
	Cloud->TracingMaxDistance = 5.5f;
	Cloud->PlanetRadius = 6.5f;
	Cloud->GroundAlbedo = FColor(11, 22, 33, 44);
	Cloud->bUsePerSampleAtmosphericLightTransmittance = true;
	Cloud->bHoldout = true;
	Cloud->bRenderInMainPass = false;
	Cloud->bVisibleInRealTimeSkyCaptures = false;
	Cloud->SkyLightCloudBottomOcclusion = 0.125f;
	Cloud->ViewSampleCountScale = 7.5f;
	Cloud->ReflectionViewSampleCountScaleValue = 8.5f;
	Cloud->ShadowViewSampleCountScale = 9.5f;
	Cloud->ShadowReflectionViewSampleCountScaleValue = 10.5f;
	Cloud->ShadowTracingDistance = 11.5f;
	Cloud->StopTracingTransmittanceThreshold = 0.0625f;
	Cloud->AerialPespectiveMieScatteringStartDistance = 12.5f;
	Cloud->AerialPespectiveMieScatteringFadeDistance = 13.5f;
	Cloud->AerialPespectiveRayleighScatteringStartDistance = 14.5f;
	Cloud->AerialPespectiveRayleighScatteringFadeDistance = 15.5f;
	Cloud->MarkRenderStateDirty();

	const FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is added"), State.Proxy.IsSet());
	const UE::StateStream::VolumetricCloud::FParametersComponent& P = *State.Proxy;
	TestEqual(TEXT("LayerBottomAltitudeKm"), P.LayerBottomAltitudeKm, 1.5f);
	TestEqual(TEXT("LayerHeightKm"), P.LayerHeightKm, 2.5f);
	TestEqual(TEXT("TracingStartMaxDistance"), P.TracingStartMaxDistance, 3.5f);
	TestEqual(TEXT("TracingStartDistanceFromCamera"), P.TracingStartDistanceFromCamera, 4.5f);
	TestEqual(TEXT("TracingMaxDistanceMode"), int32(P.TracingMaxDistanceMode), int32(EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView));
	TestEqual(TEXT("TracingMaxDistance"), P.TracingMaxDistance, 5.5f);
	TestEqual(TEXT("PlanetRadiusKm"), P.PlanetRadiusKm, 6.5f);
	TestEqual(TEXT("GroundAlbedo, alpha included"), P.GroundAlbedo, FColor(11, 22, 33, 44));
	TestTrue(TEXT("bUsePerSampleAtmosphericLightTransmittance"), P.bUsePerSampleAtmosphericLightTransmittance);
	TestTrue(TEXT("bHoldout"), P.bHoldout);
	TestFalse(TEXT("bRenderInMainPass"), P.bRenderInMainPass);
	TestFalse(TEXT("bVisibleInRealTimeSkyCaptures"), P.bVisibleInRealTimeSkyCaptures);
	TestEqual(TEXT("SkyLightCloudBottomOcclusion"), P.SkyLightCloudBottomOcclusion, 0.125f);
	TestEqual(TEXT("ViewSampleCountScale"), P.ViewSampleCountScale, 7.5f);
	TestEqual(TEXT("ReflectionViewSampleCountScale"), P.ReflectionViewSampleCountScale, 8.5f);
	TestEqual(TEXT("ShadowViewSampleCountScale"), P.ShadowViewSampleCountScale, 9.5f);
	TestEqual(TEXT("ShadowReflectionViewSampleCountScale"), P.ShadowReflectionViewSampleCountScale, 10.5f);
	TestEqual(TEXT("ShadowTracingDistance"), P.ShadowTracingDistance, 11.5f);
	TestEqual(TEXT("StopTracingTransmittanceThreshold"), P.StopTracingTransmittanceThreshold, 0.0625f);
	TestEqual(TEXT("AerialPespectiveMieScatteringStartDistance"), P.AerialPespectiveMieScatteringStartDistance, 12.5f);
	TestEqual(TEXT("AerialPespectiveMieScatteringFadeDistance"), P.AerialPespectiveMieScatteringFadeDistance, 13.5f);
	TestEqual(TEXT("AerialPespectiveRayleighScatteringStartDistance"), P.AerialPespectiveRayleighScatteringStartDistance, 14.5f);
	TestEqual(TEXT("AerialPespectiveRayleighScatteringFadeDistance"), P.AerialPespectiveRayleighScatteringFadeDistance, 15.5f);
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudPropertyUpdateTest, "PropertyUpdates")
bool FVolumetricCloudPropertyUpdateTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is added"), State.Proxy.IsSet());
	const FVolumetricCloudSceneProxy* const Proxy = State.ProxyAddress;
	const auto ExpectSameProxy = [this, &State, Proxy](const TCHAR* What)
	{
		TestEqual(FString::Printf(TEXT("%s update the cloud in place"), What), State.ProxyAddress, Proxy);
	};

	// Setters pass values through as they are: the clamps of the property metadata only apply in the editor's details panel.
	Cloud->SetLayerBottomAltitude(2.5f);
	Cloud->SetLayerHeight(0.05f);
	Cloud->SetTracingStartMaxDistance(120.0f);
	Cloud->SetTracingStartDistanceFromCamera(3.0f);
	Cloud->SetTracingMaxDistance(80.0f);
	Cloud->SetPlanetRadius(3000.0f);
	Cloud->SetGroundAlbedo(FColor(10, 20, 30));
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The layer setters keep the cloud"), State.Proxy.IsSet());
	ExpectSameProxy(TEXT("The layer setters"));
	TestEqual(TEXT("Layer bottom altitude"), State.Proxy->LayerBottomAltitudeKm, 2.5f);
	TestEqual(TEXT("A layer height below the details panel clamp is not clamped"), State.Proxy->LayerHeightKm, 0.05f);
	TestEqual(TEXT("Tracing start max distance"), State.Proxy->TracingStartMaxDistance, 120.0f);
	TestEqual(TEXT("Tracing start distance from camera"), State.Proxy->TracingStartDistanceFromCamera, 3.0f);
	TestEqual(TEXT("Tracing max distance"), State.Proxy->TracingMaxDistance, 80.0f);
	TestEqual(TEXT("Planet radius"), State.Proxy->PlanetRadiusKm, 3000.0f);
	TestEqual(TEXT("Ground albedo"), State.Proxy->GroundAlbedo, FColor(10, 20, 30));

	Cloud->SetbUsePerSampleAtmosphericLightTransmittance(true);
	Cloud->SetSkyLightCloudBottomOcclusion(0.25f);
	Cloud->SetViewSampleCountScale(2.0f);
	Cloud->SetReflectionViewSampleCountScale(0.5f);
	Cloud->SetShadowViewSampleCountScale(3.0f);
	Cloud->SetShadowReflectionViewSampleCountScale(0.75f);
	Cloud->SetShadowTracingDistance(7.0f);
	Cloud->SetStopTracingTransmittanceThreshold(0.01f);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The tracing setters keep the cloud"), State.Proxy.IsSet());
	ExpectSameProxy(TEXT("The tracing setters"));
	TestTrue(TEXT("Per sample atmospheric light transmittance"), State.Proxy->bUsePerSampleAtmosphericLightTransmittance);
	TestEqual(TEXT("Sky light cloud bottom occlusion"), State.Proxy->SkyLightCloudBottomOcclusion, 0.25f);
	TestEqual(TEXT("View sample count scale"), State.Proxy->ViewSampleCountScale, 2.0f);
	TestEqual(TEXT("Reflection view sample count scale"), State.Proxy->ReflectionViewSampleCountScale, 0.5f);
	TestEqual(TEXT("Shadow view sample count scale"), State.Proxy->ShadowViewSampleCountScale, 3.0f);
	TestEqual(TEXT("Shadow reflection view sample count scale"), State.Proxy->ShadowReflectionViewSampleCountScale, 0.75f);
	TestEqual(TEXT("Shadow tracing distance"), State.Proxy->ShadowTracingDistance, 7.0f);
	TestEqual(TEXT("Stop tracing transmittance threshold"), State.Proxy->StopTracingTransmittanceThreshold, 0.01f);

	// The deprecated setters take the old sample count scale and convert it.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	Cloud->SetReflectionSampleCountScale(2.0f);
	Cloud->SetShadowReflectionSampleCountScale(4.0f);
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The deprecated setters keep the cloud"), State.Proxy.IsSet());
	ExpectSameProxy(TEXT("The deprecated setters"));
	TestEqual(TEXT("The deprecated reflection setter converts to the new scale"),
		State.Proxy->ReflectionViewSampleCountScale, 2.0f * UVolumetricCloudComponent::OldToNewReflectionViewRaySampleCount);
	TestEqual(TEXT("The deprecated shadow reflection setter converts to the new scale"),
		State.Proxy->ShadowReflectionViewSampleCountScale, 4.0f * UVolumetricCloudComponent::OldToNewReflectionShadowRaySampleCount);

	Cloud->SetHoldout(true);
	Cloud->SetRenderInMainPass(false);
	Cloud->SetVisibleInRealTimeSkyCaptures(false);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The composition setters keep the cloud"), State.Proxy.IsSet());
	ExpectSameProxy(TEXT("The composition setters"));
	TestTrue(TEXT("Holdout"), State.Proxy->bHoldout);
	TestFalse(TEXT("Render in main pass"), State.Proxy->bRenderInMainPass);
	TestFalse(TEXT("Visible in real time sky captures"), State.Proxy->bVisibleInRealTimeSkyCaptures);

	// A plain property write reaches the renderer with the next update of the cloud's settings.
	Cloud->AerialPespectiveMieScatteringStartDistance = 3.0f;
	State = ReadCloud(World);
	TestEqual(TEXT("A plain property write alone does not reach the renderer"), State.Proxy->AerialPespectiveMieScatteringStartDistance, 0.0f);
	Cloud->SetLayerHeight(6.0f);
	State = ReadCloud(World);
	TestEqual(TEXT("A setter sends every setting, the plainly written one included"), State.Proxy->AerialPespectiveMieScatteringStartDistance, 3.0f);
	Cloud->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
	Cloud->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	State = ReadCloud(World);
	TestEqual(TEXT("A material change also sends the plainly written settings, as the legacy recreate did"),
		int32(State.Proxy->TracingMaxDistanceMode), int32(EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView));

	// The cloud layer is placed by the planet, not by the component: a transform change sends nothing.
	const uint32 InvalidationsBeforeMove = State.PathTracingInvalidations;
	Cloud->SetWorldLocationAndRotation(FVector(1000.0, 2000.0, 3000.0), FRotator(10.0, 20.0, 30.0));
	Cloud->SetWorldScale3D(FVector(2.0));
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A move keeps the cloud"), State.Proxy.IsSet());
	ExpectSameProxy(TEXT("A move does not"));
	TestEqual(TEXT("A move does not invalidate path traced output"), State.PathTracingInvalidations, InvalidationsBeforeMove);

	// A static cloud ignores the data setters, but not the composition setters, which do not check for it.
	Cloud->SetMobility(EComponentMobility::Static);
	Cloud->SetLayerBottomAltitude(9.0f);
	Cloud->SetHoldout(false);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A static cloud is added"), State.Proxy.IsSet());
	TestEqual(TEXT("A static cloud ignores a data setter"), State.Proxy->LayerBottomAltitudeKm, 2.5f);
	TestFalse(TEXT("A static cloud applies the holdout setter"), State.Proxy->bHoldout);
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudRecreateTest, "RecreateRenderState")
bool FVolumetricCloudRecreateTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UMaterialInterface* DefaultMaterial = Cloud->GetMaterial();
	UTEST_NOT_NULL(TEXT("The cloud has the default material"), DefaultMaterial);
	UTEST_TRUE(TEXT("The cloud is added"), ReadCloud(World).Proxy.IsSet());

	Cloud->MarkRenderStateDirty();
	TestTrue(TEXT("MarkRenderStateDirty keeps the cloud"), ReadCloud(World).Proxy.IsSet());

	Cloud->SetLayerHeight(3.0f);
	Cloud->MarkRenderStateDirty();
	Cloud->SetLayerHeight(4.0f);
	Cloud->SetWorldLocation(FVector(0.0, 0.0, 300.0));
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("Updates and a move within one frame keep the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("The last value wins"), State.Proxy->LayerHeightKm, 4.0f);

	{
		FComponentRecreateRenderStateContext RecreateContext(Cloud);
		TestFalse(TEXT("Inside a recreate context the cloud is removed"), ReadCloud(World).bHasCloud);
	}
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("Leaving the recreate context adds the cloud back"), State.Proxy.IsSet());
	TestEqual(TEXT("The recreated cloud keeps its layer height"), State.Proxy->LayerHeightKm, 4.0f);

	Cloud->ReregisterComponent();
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("Re-registering keeps the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("The re-registered cloud keeps its layer height"), State.Proxy->LayerHeightKm, 4.0f);

	{
		FGlobalComponentRecreateRenderStateContext GlobalRecreateContext;
	}
	TestTrue(TEXT("Recreating every render state keeps the cloud"), ReadCloud(World).Proxy.IsSet());

	// The soft material is resolved when the component registers: a render state update alone keeps the material resolved before.
	UMaterialInterface* SurfaceMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	Cloud->Material = SurfaceMaterial;
	Cloud->MarkRenderStateDirty();
	State = ReadCloud(World);
	TestTrue(TEXT("A written soft material is not used by a render state update"), State.MaterialProxy == DefaultMaterial->GetRenderProxy());
	TestEqual(TEXT("The component keeps returning the material resolved at registration"), Cloud->GetMaterial(), DefaultMaterial);
	Cloud->ReregisterComponent();
	State = ReadCloud(World);
	TestTrue(TEXT("Re-registering resolves the written soft material"), State.MaterialProxy == SurfaceMaterial->GetRenderProxy());
	TestEqual(TEXT("The component returns the newly resolved material"), Cloud->GetMaterial(), SurfaceMaterial);
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudVisibilityTest, "Visibility")
bool FVolumetricCloudVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UTEST_TRUE(TEXT("The cloud is added"), ReadCloud(World).bHasCloud);

	Cloud->SetVisibility(false);
	TestFalse(TEXT("Hiding removes the cloud"), ReadCloud(World).bHasCloud);
	TestFalse(TEXT("Hiding releases the entity, with the end of frame render state update"), Cloud->HasStateStreamHandle());

	Cloud->SetLayerHeight(5.0f);
	Cloud->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	TestFalse(TEXT("Updates while hidden do not add the cloud"), ReadCloud(World).bHasCloud);
	TestFalse(TEXT("Updates while hidden create no entity"), Cloud->HasStateStreamHandle());

	Cloud->SetVisibility(true);
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("Showing adds the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("The shown cloud has the update made while hidden"), State.Proxy->LayerHeightKm, 5.0f);
	TestTrue(TEXT("The shown cloud has the material set while hidden"), State.MaterialProxy == UMaterial::GetDefaultMaterial(MD_Surface)->GetRenderProxy());

	Cloud->SetVisibility(false);
	Cloud->SetVisibility(true);
	TestTrue(TEXT("Hiding and showing within one frame keeps the cloud"), ReadCloud(World).Proxy.IsSet());

#if WITH_EDITOR
	Cloud->GetOwner()->SetIsTemporarilyHiddenInEditor(true);
	TestFalse(TEXT("Hiding the actor in the editor removes the cloud"), ReadCloud(World).bHasCloud);
	Cloud->GetOwner()->SetIsTemporarilyHiddenInEditor(false);
	TestTrue(TEXT("Showing the actor in the editor adds the cloud"), ReadCloud(World).bHasCloud);
#endif

#if WITH_EDITORONLY_DATA
	// A game world ignores the owner's editor hidden flags, apart from a level hidden in the editor, which the cloud checks itself.
	FSceneSystemTestWorld GameWorld(*this, EWorldType::GamePreview);
	UTEST_TRUE(TEXT("The game test world is valid"), GameWorld.IsValid());
	UVolumetricCloudComponent* GameCloud = SpawnCloud(*this, GameWorld);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns in the game world"), GameCloud);
	UTEST_TRUE(TEXT("The game world's cloud is added"), ReadCloud(GameWorld).bHasCloud);
	GameCloud->GetOwner()->bHiddenEdLevel = true;
	GameCloud->MarkRenderStateDirty();
	TestFalse(TEXT("A cloud whose level is hidden in the editor is removed, even in a game world"), ReadCloud(GameWorld).bHasCloud);
	GameCloud->GetOwner()->bHiddenEdLevel = false;
	GameCloud->MarkRenderStateDirty();
	TestTrue(TEXT("Showing the level again adds the cloud"), ReadCloud(GameWorld).bHasCloud);
#endif
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudHiddenInGameTest, "HiddenInGame")
bool FVolumetricCloudHiddenInGameTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld EditorWorld(*this);
	UTEST_TRUE(TEXT("The editor test world is valid"), EditorWorld.IsValid());
	UVolumetricCloudComponent* EditorCloud = SpawnCloud(*this, EditorWorld);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns in the editor world"), EditorCloud);
	EditorCloud->SetHiddenInGame(true);
	EditorCloud->GetOwner()->SetActorHiddenInGame(true);
	TestTrue(TEXT("An editor world ignores the hidden in game flags of the cloud and its actor"), ReadCloud(EditorWorld).bHasCloud);

	FSceneSystemTestWorld GameWorld(*this, EWorldType::GamePreview);
	UTEST_TRUE(TEXT("The game test world is valid"), GameWorld.IsValid());
	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, GameWorld);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns in the game world"), Cloud);
	UTEST_TRUE(TEXT("The game world's cloud is added"), ReadCloud(GameWorld).bHasCloud);
	Cloud->SetHiddenInGame(true);
	TestFalse(TEXT("A game world removes a cloud hidden in game"), ReadCloud(GameWorld).bHasCloud);
	Cloud->SetHiddenInGame(false);
	TestTrue(TEXT("Showing the cloud in game adds it"), ReadCloud(GameWorld).bHasCloud);
	Cloud->GetOwner()->SetActorHiddenInGame(true);
	TestFalse(TEXT("A game world removes a cloud whose actor is hidden in game"), ReadCloud(GameWorld).bHasCloud);
	Cloud->GetOwner()->SetActorHiddenInGame(false);
	TestTrue(TEXT("Showing the actor in game adds the cloud"), ReadCloud(GameWorld).bHasCloud);
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudDetailModeTest, "DetailMode")
bool FVolumetricCloudDetailModeTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode"));
	UTEST_NOT_NULL(TEXT("The detail mode cvar exists"), DetailModeCVar);
	// A tagged temporary override, removed on exit, so later writes at the cvar's own priority still apply.
	const FName OverrideTag(TEXT("VolumetricCloudDetailModeTest"));
	const auto SetDetailMode = [DetailModeCVar, OverrideTag](const int32 Value)
	{
		DetailModeCVar->Set(Value, ECVF_SetByTemp, OverrideTag);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
	};
	ON_SCOPE_EXIT
	{
		DetailModeCVar->Unset(ECVF_SetByTemp, OverrideTag);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
	};
	SetDetailMode(DM_High);
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	TMap<uint8, FString> Names = { { 1, TEXT("Low") }, { 2, TEXT("High") } };
	UVolumetricCloudComponent* Low = SpawnCloud(*this, World, 1);
	World.UpdateScene();
	UVolumetricCloudComponent* High = SpawnCloud(*this, World, 2);
	UTEST_NOT_NULL(TEXT("The low detail cloud actor spawns"), Low);
	UTEST_NOT_NULL(TEXT("The high detail cloud actor spawns"), High);
	High->DetailMode = DM_High;
	High->MarkRenderStateDirty();
	UTEST_EQUAL(TEXT("A high detail cloud is drawn at the high detail mode"), ReadDrawnCloud(World, Names), FString(TEXT("High")));

	SetDetailMode(DM_Low);
	TestEqual(TEXT("Lowering the detail mode removes the cloud above it: the one below is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("Low")));
	High->SetLayerHeight(5.0f);
	TestEqual(TEXT("An update of a cloud above the detail mode does not add it"), ReadDrawnCloud(World, Names), FString(TEXT("Low")));
	Low->UnregisterComponent();
	TestEqual(TEXT("Alone, a cloud above the detail mode is not drawn"), ReadDrawnCloud(World, Names), FString(TEXT("none")));

	SetDetailMode(DM_High);
	const FCloudState State = ReadCloud(World);
	TestTrue(TEXT("Raising the detail mode adds the cloud with the update made while it was out"),
		State.Proxy.IsSet() && State.Proxy->GroundAlbedo.R == 2 && State.Proxy->LayerHeightKm == 5.0f);
	return true;
}

// The renderer draws the cloud registered last. A setter updates a cloud in place, where the legacy path re-added it on top.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudStackTest, "MultipleClouds")
bool FVolumetricCloudStackTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	TMap<uint8, FString> Names = { { 1, TEXT("A") }, { 2, TEXT("B") }, { 3, TEXT("C") }, { 4, TEXT("D") } };
	UVolumetricCloudComponent* A = SpawnCloud(*this, World, 1);
	TestEqual(TEXT("The first cloud is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("A")));
	UVolumetricCloudComponent* B = SpawnCloud(*this, World, 2);
	TestEqual(TEXT("A cloud added later is drawn instead"), ReadDrawnCloud(World, Names), FString(TEXT("B")));
	UVolumetricCloudComponent* C = SpawnCloud(*this, World, 3);
	UTEST_NOT_NULL(TEXT("Cloud A spawns"), A);
	UTEST_NOT_NULL(TEXT("Cloud B spawns"), B);
	UTEST_NOT_NULL(TEXT("Cloud C spawns"), C);
	UTEST_EQUAL(TEXT("The last cloud added is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("C")));

	A->SetLayerHeight(3.0f);
	A->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	TestEqual(TEXT("Updating a cloud below the last one keeps the drawn cloud"), ReadDrawnCloud(World, Names), FString(TEXT("C")));

	B->SetWorldLocation(FVector(0.0, 0.0, 5000.0));
	TestEqual(TEXT("Moving a cloud keeps the drawn cloud"), ReadDrawnCloud(World, Names), FString(TEXT("C")));

	B->MarkRenderStateDirty();
	TestEqual(TEXT("A render state recreate registers the cloud again, last"), ReadDrawnCloud(World, Names), FString(TEXT("B")));

	World.GetWorld()->DestroyActor(B->GetOwner());
	TestEqual(TEXT("Removing the drawn cloud draws the one registered before it"), ReadDrawnCloud(World, Names), FString(TEXT("C")));

	C->SetVisibility(false);
	TestEqual(TEXT("Hiding the drawn cloud draws the one below it"), ReadDrawnCloud(World, Names), FString(TEXT("A")));
	C->SetVisibility(true);
	TestEqual(TEXT("A shown cloud is registered again, last"), ReadDrawnCloud(World, Names), FString(TEXT("C")));

	UVolumetricCloudComponent* D = SpawnCloud(*this, World, 4);
	UTEST_NOT_NULL(TEXT("A later cloud actor spawns"), D);
	TestEqual(TEXT("A cloud added after another was removed is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("D")));

	// Peel: D, C, A from top to bottom.
	D->UnregisterComponent();
	TestEqual(TEXT("Below the last cloud is the one shown before it"), ReadDrawnCloud(World, Names), FString(TEXT("C")));
	C->UnregisterComponent();
	TestEqual(TEXT("At the bottom is the first cloud"), ReadDrawnCloud(World, Names), FString(TEXT("A")));
	A->UnregisterComponent();
	TestEqual(TEXT("Removing every cloud leaves none"), ReadDrawnCloud(World, Names), FString(TEXT("none")));
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudMaterialTest, "Material")
bool FVolumetricCloudMaterialTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	const FScopedCloudsOn CloudsOn;
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	TMap<uint8, FString> Names = { { 1, TEXT("Below") }, { 2, TEXT("Top") } };
	UVolumetricCloudComponent* Below = SpawnCloud(*this, World, 1);
	World.UpdateScene();
	UVolumetricCloudComponent* Top = SpawnCloud(*this, World, 2);
	UTEST_NOT_NULL(TEXT("The lower cloud spawns"), Below);
	UTEST_NOT_NULL(TEXT("The top cloud spawns"), Top);
	UMaterialInterface* DefaultMaterial = Top->GetMaterial();
	UTEST_NOT_NULL(TEXT("The cloud has the default material"), DefaultMaterial);
	float DefaultParameterValue = 0.0f;
	UTEST_TRUE(TEXT("The default material has the scalar parameter the test changes"), DefaultMaterial->GetScalarParameterValue(MaterialParameterName, DefaultParameterValue));
	CompileDrawnCloudMaterial(World);
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The top cloud is drawn"), State.Proxy.IsSet() && State.Proxy->GroundAlbedo.R == 2);
	const FVolumetricCloudSceneProxy* const Proxy = State.ProxyAddress;
	const uint32 Invalidations = State.PathTracingInvalidations;

	// A material instance without overrides of its own has no render proxy; the cloud materializes one, so later parameter changes reach it.
	UMaterialInstanceDynamic* Instance = UMaterialInstanceDynamic::Create(DefaultMaterial, GetTransientPackage());
	UTEST_NOT_NULL(TEXT("A dynamic instance of the default material"), Instance);
	Top->SetMaterial(Instance);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A material change keeps the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("A material change updates the cloud in place"), State.ProxyAddress, Proxy);
	TestTrue(TEXT("The proxy holds the instance's own render proxy"), State.MaterialProxy && State.MaterialProxy == Instance->GetRenderProxy());
	TestTrue(TEXT("The proxy does not hold the parent's render proxy"), State.MaterialProxy != DefaultMaterial->GetRenderProxy());
#if RHI_RAYTRACING
	TestTrue(TEXT("A material change of the drawn cloud invalidates path traced output"), State.PathTracingInvalidations > Invalidations);
#endif

	// A parameter change updates the material's render proxy in place: the cloud is not sent again.
	const float NewParameterValue = DefaultParameterValue + 0.5f;
	Instance->SetScalarParameterValue(MaterialParameterName, NewParameterValue);
	State = ReadCloud(World);
	TestEqual(TEXT("A parameter change keeps the cloud's scene proxy"), State.ProxyAddress, Proxy);
	TestEqual(TEXT("The render thread reads the changed parameter through the same render proxy"), ReadMaterialScalar(World, MaterialParameterName), NewParameterValue);

#if RHI_RAYTRACING
	const uint32 InvalidationsBeforeSame = ReadCloud(World).PathTracingInvalidations;
	Top->SetMaterial(Instance);
	TestEqual(TEXT("Setting the same material again sends nothing"), ReadCloud(World).PathTracingInvalidations, InvalidationsBeforeSame);
#endif

	// The material's domain decides whether the cloud renders, but not whether it is the drawn cloud.
	Top->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A cloud with a surface material is kept"), State.Proxy.IsSet());
	TestEqual(TEXT("A cloud with a surface material is drawn over the cloud below"), int32(State.Proxy->GroundAlbedo.R), 2);
	TestEqual(TEXT("The render thread sees the surface domain"), int32(State.MaterialDomain), int32(MD_Surface));
	TestFalse(TEXT("A cloud with a surface material renders nothing"), State.bShouldRender);

	Top->SetMaterial(nullptr);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A cloud without a material is kept"), State.Proxy.IsSet());
	TestEqual(TEXT("A cloud without a material is drawn over the cloud below"), int32(State.Proxy->GroundAlbedo.R), 2);
	TestNull(TEXT("A cloud without a material has no material render proxy"), State.MaterialProxy);
	TestNull(TEXT("A cloud without a material returns none"), Top->GetMaterial());
	TestFalse(TEXT("A cloud without a material renders nothing, hiding the cloud below"), State.bShouldRender);

	Top->SetMaterial(DefaultMaterial);
	State = ReadCloud(World);
	TestTrue(TEXT("Setting the material back holds its render proxy again"), State.MaterialProxy == DefaultMaterial->GetRenderProxy());
	TestTrue(TEXT("Setting the material back renders the cloud"), State.bShouldRender);

	// The cloud below keeps its own material throughout.
	Top->UnregisterComponent();
	State = ReadCloud(World);
	TestTrue(TEXT("The cloud below holds the default material"),
		State.Proxy.IsSet() && State.Proxy->GroundAlbedo.R == 1 && State.MaterialProxy == DefaultMaterial->GetRenderProxy());
	return true;
}

// The component keeps only the material its entity uses alive, as a light keeps its light function material: a replaced or released
// material can be collected once the game thread has written the tick that stops using it. The renderer switches at the next scene
// update and never dereferences a material proxy there, so a collection between the write and that update is safe.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudMaterialLifetimeTest, "MaterialLifetime")
bool FVolumetricCloudMaterialLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UMaterialInterface* DefaultMaterial = Cloud->GetMaterial();
	UTEST_NOT_NULL(TEXT("The cloud has the default material"), DefaultMaterial);

	// The instance is referenced by nothing but the cloud.
	TWeakObjectPtr<UMaterialInstanceDynamic> WeakInstance = UMaterialInstanceDynamic::Create(DefaultMaterial, GetTransientPackage());
	UTEST_TRUE(TEXT("A dynamic instance of the default material"), WeakInstance.IsValid());
	Cloud->SetMaterial(WeakInstance.Get());
	FCloudState State = ReadCloud(World);
	TestTrue(TEXT("The proxy holds the instance's render proxy"), State.MaterialProxy && State.MaterialProxy == WeakInstance->GetRenderProxy());
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestTrue(TEXT("The material the entity uses survives a collection"), WeakInstance.IsValid());

	// Replaced, then collected before the scene update. From here the render thread's material proxy is compared by address only.
	const FMaterialRenderProxy* InstanceRenderProxy = State.MaterialProxy;
	Cloud->SetMaterial(DefaultMaterial);
	TestTrue(TEXT("Until the scene update the render thread holds the replaced material's render proxy"), ReadRenderThreadCloud(World, false).MaterialProxy == InstanceRenderProxy);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("A replaced material is collected by the next collection"), WeakInstance.IsValid());
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("After the scene update the render thread holds the new material's render proxy"), State.MaterialProxy == DefaultMaterial->GetRenderProxy());
	TestTrue(TEXT("A frame renders after the collection"), RenderFrame(World));

	// Destroyed with its material, then collected before the scene update.
	WeakInstance = UMaterialInstanceDynamic::Create(DefaultMaterial, GetTransientPackage());
	Cloud->SetMaterial(WeakInstance.Get());
	World.UpdateScene();
	World.GetWorld()->DestroyActor(Cloud->GetOwner());
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("The material of a destroyed cloud is collected"), WeakInstance.IsValid());
	UTEST_FALSE(TEXT("The scene update removes the destroyed cloud"), ReadCloud(World).bHasCloud);
	TestTrue(TEXT("A frame renders after the destroyed cloud's material was released"), RenderFrame(World));

	// Hidden (a render state recreate without the material), then replaced or destroyed, then collected before the scene update.
	for (const bool bDestroy : { false, true })
	{
		const TCHAR* Case = bDestroy ? TEXT("HiddenThenDestroyed") : TEXT("HiddenThenReplaced");
		Cloud = SpawnCloud(*this, World);
		UTEST_NOT_NULL(FString::Printf(TEXT("%s: the cloud actor spawns"), Case), Cloud);
		WeakInstance = UMaterialInstanceDynamic::Create(DefaultMaterial, GetTransientPackage());
		Cloud->SetMaterial(WeakInstance.Get());
		World.UpdateScene();
		Cloud->SetVisibility(false);
		World.GetWorld()->SendAllEndOfFrameUpdates();
		if (bDestroy)
		{
			World.GetWorld()->DestroyActor(Cloud->GetOwner());
		}
		else
		{
			Cloud->SetMaterial(DefaultMaterial);
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		TestFalse(FString::Printf(TEXT("%s: the collection releases the material"), Case), WeakInstance.IsValid());
		TestFalse(FString::Printf(TEXT("%s: the scene update removes the hidden cloud"), Case), ReadCloud(World).bHasCloud);
		TestTrue(FString::Printf(TEXT("%s: a frame renders after the material was released"), Case), RenderFrame(World));
		if (!bDestroy)
		{
			World.GetWorld()->DestroyActor(Cloud->GetOwner());
		}
	}
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudWorldTeardownTest, "WorldTeardown")
bool FVolumetricCloudWorldTeardownTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	// A map change collects the old world after its cleanup and before its scene is released (the world context goes in between),
	// and the release's last scene update then consumes the ticks that dropped the cloud.
	// Cases: a cloud the renderer has, one whose entity it has not consumed, and one destroyed in the last frame, whose material
	// only it referenced: that material is collected before the scene release, which must not read it.
	struct FCase
	{
		const TCHAR* Name;
		bool bUpdateSceneFirst;
		bool bDestroyFirst;
	};
	for (const FCase& Case : { FCase{ TEXT("added"), true, false }, FCase{ TEXT("pending"), false, false }, FCase{ TEXT("destroyed in the last frame"), true, true } })
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
		UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
		const TWeakObjectPtr<UMaterialInstanceDynamic> WeakInstance = UMaterialInstanceDynamic::Create(Cloud->GetMaterial(), GetTransientPackage());
		Cloud->SetMaterial(WeakInstance.Get());
		if (Case.bUpdateSceneFirst)
		{
			UTEST_TRUE(TEXT("The cloud is added"), ReadCloud(World).bHasCloud);
		}
		if (Case.bDestroyFirst)
		{
			World.GetWorld()->DestroyActor(Cloud->GetOwner());
		}

		bool bReachedWorldContextDestroyed = false;
		bool bRegisteredAfterCleanup = true;
		bool bCollectedBeforeSceneRelease = false;
		const TWeakObjectPtr<UVolumetricCloudComponent> WeakCloud(Cloud);
		const FDelegateHandle Handle = GEngine->OnWorldContextDestroyed().AddLambda([&](FWorldContext& Context)
		{
			if (Context.World() == World.GetWorld())
			{
				bReachedWorldContextDestroyed = true;
				bRegisteredAfterCleanup = WeakCloud.IsValid() && WeakCloud->IsRegistered();
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				bCollectedBeforeSceneRelease = !WeakInstance.IsValid();
			}
		});
		World.Destroy();
		GEngine->OnWorldContextDestroyed().Remove(Handle);

		UTEST_TRUE(FString::Printf(TEXT("%s: the world context is destroyed between the cleanup and the scene release"), Case.Name), bReachedWorldContextDestroyed);
		TestFalse(FString::Printf(TEXT("%s: world cleanup unregisters the cloud"), Case.Name), bRegisteredAfterCleanup);
		TestEqual(FString::Printf(TEXT("%s: a collection before the scene release frees the material only once nothing holds it"), Case.Name),
			bCollectedBeforeSceneRelease, Case.bDestroyFirst);
	}
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudCollectedWhileRegisteredTest, "CollectedWhileRegistered")
bool FVolumetricCloudCollectedWhileRegisteredTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// A registered cloud with no owner, such as a tool's preview, is unregistered by its BeginDestroy while the collection purges it with its material.
	UVolumetricCloudComponent* Cloud = NewObject<UVolumetricCloudComponent>(GetTransientPackage());
	Cloud->GroundAlbedo = GetTagAlbedo(1);
	Cloud->RegisterComponentWithWorld(World.GetWorld());
	TestTrue(TEXT("The registered cloud has an entity"), Cloud->HasStateStreamHandle());
	Cloud->SetMaterial(UMaterialInstanceDynamic::Create(Cloud->GetMaterial(), Cloud));
	const FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The ownerless cloud is drawn"), State.Proxy.IsSet() && State.Proxy->GroundAlbedo.R == 1);
	const TWeakObjectPtr<UVolumetricCloudComponent> WeakCloud(Cloud);
	const TWeakObjectPtr<UMaterialInterface> WeakInstance(Cloud->GetMaterial());
	Cloud = nullptr;

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_TRUE(TEXT("The collection purges the cloud and its material"), !WeakCloud.IsValid() && !WeakInstance.IsValid());
	TestFalse(TEXT("After the collection the renderer has no cloud"), ReadCloud(World).bHasCloud);
	TestTrue(TEXT("A frame renders after the collection"), RenderFrame(World));
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudReleasedWhileRenderThreadBlockedTest, "ReleasedWhileRenderThreadBlocked")
bool FVolumetricCloudReleasedWhileRenderThreadBlockedTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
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

	TMap<uint8, FString> Names = { { 1, TEXT("Kept") }, { 2, TEXT("Destroyed") }, { 3, TEXT("ShortLived") }, { 4, TEXT("Late") } };
	UVolumetricCloudComponent* Kept = SpawnCloud(*this, World, 1);
	World.UpdateScene();
	UVolumetricCloudComponent* Destroyed = SpawnCloud(*this, World, 2);
	UTEST_NOT_NULL(TEXT("The kept cloud spawns"), Kept);
	UTEST_NOT_NULL(TEXT("The destroyed cloud spawns"), Destroyed);
	UTEST_EQUAL(TEXT("The later cloud is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("Destroyed")));

	// The render thread waits on the gate while the game thread queues an update, a removal and a short lived cloud behind it.
	// The waits are bounded, so a flush on the game thread fails the test instead of hanging it.
	FEvent* Gate = FPlatformProcess::GetSynchEventFromPool(true);
	FEvent* Blocked = FPlatformProcess::GetSynchEventFromPool(true);
	bool bGateTimedOut = false;
	ENQUEUE_RENDER_COMMAND(VolumetricCloudTestGate)([Gate, Blocked, &bGateTimedOut](FRHICommandListImmediate&)
	{
		Blocked->Trigger();
		bGateTimedOut = !Gate->Wait(FTimespan::FromSeconds(30.0));
	});
	const bool bRenderThreadBlocked = Blocked->Wait(FTimespan::FromSeconds(30.0));
	TestTrue(TEXT("The render thread is held at the gate before the game thread changes the clouds"), bRenderThreadBlocked);

	Destroyed->SetLayerHeight(4.0f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	World.GetWorld()->DestroyActor(Destroyed->GetOwner());

	UVolumetricCloudComponent* ShortLived = NewObject<UVolumetricCloudComponent>(Kept->GetOwner());
	ShortLived->GroundAlbedo = GetTagAlbedo(3);
	ShortLived->RegisterComponent();
	ShortLived->DestroyComponent();

	Gate->Trigger();
	World.UpdateScene();
	// The scene update flushed the render thread past the gate command: neither event is used any more.
	FPlatformProcess::ReturnSynchEventToPool(Gate);
	FPlatformProcess::ReturnSynchEventToPool(Blocked);
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bGateTimedOut);
	TestEqual(TEXT("Clouds destroyed while the render thread was blocked are gone; the other is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("Kept")));

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UVolumetricCloudComponent* Late = SpawnCloud(*this, World, 4);
	UTEST_NOT_NULL(TEXT("A later cloud actor spawns"), Late);
	TestEqual(TEXT("A cloud added after the collection is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("Late")));
	Late->UnregisterComponent();
	TestEqual(TEXT("Below it is the kept cloud only"), ReadDrawnCloud(World, Names), FString(TEXT("Kept")));
	Kept->UnregisterComponent();
	TestEqual(TEXT("Nothing else is left"), ReadDrawnCloud(World, Names), FString(TEXT("none")));
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudEntityKeptTest, "DataChangesKeepTheEntity")
bool FVolumetricCloudEntityKeptTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UTEST_TRUE(TEXT("The cloud is added"), ReadCloud(World).Proxy.IsSet());
	const uint32 HandleId = Cloud->GetStateStreamHandle().GetHandleId();

	Cloud->SetLayerHeight(7.0f);
	Cloud->SetHoldout(true);
	Cloud->SetMaterial(UMaterialInstanceDynamic::Create(Cloud->GetMaterial(), GetTransientPackage()));
	World.UpdateScene();
	TestEqual(TEXT("Setters and material changes keep the cloud's entity"), Cloud->GetStateStreamHandle().GetHandleId(), HandleId);

	Cloud->ReregisterComponent();
	TestTrue(TEXT("Re-registering keeps the cloud"), ReadCloud(World).bHasCloud);
	TestTrue(TEXT("Re-registering creates an entity"), Cloud->HasStateStreamHandle());
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudCreatedAndReleasedTest, "CreatedAndReleasedBeforeConsumed")
bool FVolumetricCloudCreatedAndReleasedTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	TMap<uint8, FString> Names = { { 1, TEXT("Kept") }, { 2, TEXT("SameTick") }, { 3, TEXT("ThreeTicks") } };
	UVolumetricCloudComponent* Kept = SpawnCloud(*this, World, 1);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Kept);
	UTEST_EQUAL(TEXT("The cloud is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("Kept")));
	const uint32 Invalidations = ReadRenderThreadCloud(World).PathTracingInvalidations;

	UVolumetricCloudComponent* SameTick = SpawnCloud(*this, World, 2);
	UTEST_NOT_NULL(TEXT("A second cloud actor spawns"), SameTick);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	World.GetWorld()->DestroyActor(SameTick->GetOwner());
	TestEqual(TEXT("A cloud registered and destroyed within one tick never reaches the renderer"), ReadDrawnCloud(World, Names), FString(TEXT("Kept")));

	// Created, updated and destroyed in three ticks, all closed before one scene update consumes them.
	UVolumetricCloudComponent* ThreeTicks = SpawnCloud(*this, World, 3);
	UTEST_NOT_NULL(TEXT("A third cloud actor spawns"), ThreeTicks);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	ThreeTicks->SetLayerHeight(3.0f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	World.GetWorld()->DestroyActor(ThreeTicks->GetOwner());
	TestEqual(TEXT("A cloud created and destroyed in ticks the renderer consumes together never reaches it"), ReadDrawnCloud(World, Names), FString(TEXT("Kept")));
#if RHI_RAYTRACING
	TestEqual(TEXT("Clouds that never reach the renderer do not invalidate path traced output"), ReadRenderThreadCloud(World).PathTracingInvalidations, Invalidations);
#endif

	// Released and created again within one tick, then again in the next tick before the renderer consumes either.
	Kept->SetLayerHeight(4.0f);
	Kept->ReregisterComponent();
	CloseStateStreamTick(*World.GetWorld());
	Kept->SetLayerHeight(5.0f);
	Kept->ReregisterComponent();
	const FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("Recreations the renderer consumes together leave the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("The last recreation wins"), State.Proxy->LayerHeightKm, 5.0f);
	Kept->UnregisterComponent();
	TestEqual(TEXT("Recreations the renderer consumes together leave a single cloud"), ReadDrawnCloud(World, Names), FString(TEXT("none")));
	return true;
}

// A cloud registered and changed before the scene's first update arrives with the changes.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudWrittenBeforeFirstSceneUpdateTest, "WrittenBeforeFirstSceneUpdate")
bool FVolumetricCloudWrittenBeforeFirstSceneUpdateTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	Cloud->SetLayerHeight(3.0f);
	Cloud->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	Cloud->SetLayerBottomAltitude(2.0f);
	const FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is added"), State.Proxy.IsSet());
	TestEqual(TEXT("A setting changed in the tick of the registration"), State.Proxy->LayerHeightKm, 3.0f);
	TestEqual(TEXT("A setting changed in a later tick"), State.Proxy->LayerBottomAltitudeKm, 2.0f);
	TestTrue(TEXT("A material changed in the tick of the registration"), State.MaterialProxy == UMaterial::GetDefaultMaterial(MD_Surface)->GetRenderProxy());
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudWorldOriginTest, "WorldOriginShift")
bool FVolumetricCloudWorldOriginTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	Cloud->SetLayerBottomAltitude(4.0f);
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is added"), State.Proxy.IsSet());
	const FVolumetricCloudSceneProxy* ProxyBeforeShift = State.ProxyAddress;
	const uint32 InvalidationsBeforeShift = State.PathTracingInvalidations;

	// The cloud layer hangs off the planet, so neither the scene nor the component reacts to a new world origin.
	UTEST_TRUE(TEXT("The world origin moves"), World.GetWorld()->SetNewWorldOrigin(FIntVector(100000, 0, 0)));
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is kept after the origin moved"), State.Proxy.IsSet());
	TestEqual(TEXT("A new world origin keeps the cloud's proxy"), State.ProxyAddress, ProxyBeforeShift);
	TestEqual(TEXT("A new world origin does not invalidate path traced output"), State.PathTracingInvalidations, InvalidationsBeforeShift);
	TestEqual(TEXT("The cloud keeps its layer bottom altitude"), State.Proxy->LayerBottomAltitudeKm, 4.0f);

	Cloud->SetLayerHeight(3.0f);
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A later update keeps the cloud"), State.Proxy.IsSet());
	TestEqual(TEXT("A later update after the origin moved reaches the renderer"), State.Proxy->LayerHeightKm, 3.0f);
	return true;
}

// Released entities give their indices back, lowest first, once the producer has reclaimed the ticks the renderer consumed:
// the renderer orders clouds by registration serial, not by index.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudLowerIndexCreatedLaterTest, "LowerIndexCreatedLater")
bool FVolumetricCloudLowerIndexCreatedLaterTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	TMap<uint8, FString> Names = { { 1, TEXT("A1") }, { 2, TEXT("A2") }, { 3, TEXT("B") }, { 4, TEXT("X") }, { 5, TEXT("Y") }, { 6, TEXT("Z") } };
	UVolumetricCloudComponent* A1 = SpawnCloud(*this, World, 1);
	UVolumetricCloudComponent* A2 = SpawnCloud(*this, World, 2);
	UVolumetricCloudComponent* B = SpawnCloud(*this, World, 3);
	UTEST_NOT_NULL(TEXT("Cloud A1 spawns"), A1);
	UTEST_NOT_NULL(TEXT("Cloud A2 spawns"), A2);
	UTEST_NOT_NULL(TEXT("Cloud B spawns"), B);
	UTEST_EQUAL(TEXT("The last cloud is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("B")));
	const uint32 IdA1 = A1->GetStateStreamHandle().GetHandleId();
	const uint32 IdA2 = A2->GetStateStreamHandle().GetHandleId();
	A1->UnregisterComponent();
	A2->UnregisterComponent();
	UTEST_EQUAL(TEXT("The kept cloud is drawn"), ReadDrawnCloud(World, Names), FString(TEXT("B")));
	World.UpdateScene();

	// X is created before the producer reclaims the released indices, Y and Z after it, and the renderer consumes the three together.
	UVolumetricCloudComponent* X = SpawnCloud(*this, World, 4);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseStateStreamTick(*World.GetWorld());
	UVolumetricCloudComponent* Y = SpawnCloud(*this, World, 5);
	UVolumetricCloudComponent* Z = SpawnCloud(*this, World, 6);
	UTEST_NOT_NULL(TEXT("Cloud X spawns"), X);
	UTEST_NOT_NULL(TEXT("Cloud Y spawns"), Y);
	UTEST_NOT_NULL(TEXT("Cloud Z spawns"), Z);
	const uint32 IdX = X->GetStateStreamHandle().GetHandleId();
	const uint32 IdY = Y->GetStateStreamHandle().GetHandleId();
	const uint32 IdZ = Z->GetStateStreamHandle().GetHandleId();
	AddInfo(FString::Printf(TEXT("Entity indices: A1 %u, A2 %u, X %u, Y %u, Z %u"), IdA1, IdA2, IdX, IdY, IdZ));
	TestTrue(TEXT("The clouds created after the reclaim reuse the released indices, below the index of the cloud created before them"), IdY < IdX && IdZ < IdX);

	UVolumetricCloudComponent* const TopToBottom[] = { Z, Y, X, B };
	for (UVolumetricCloudComponent* Cloud : TopToBottom)
	{
		TestEqual(TEXT("The drawn cloud follows the registration order, not the entity indices"), ReadDrawnCloud(World, Names), Names[Cloud->GroundAlbedo.R]);
		Cloud->UnregisterComponent();
	}
	TestEqual(TEXT("Every cloud is removed once"), ReadDrawnCloud(World, Names), FString(TEXT("none")));
	return true;
}

// A render frame between two game ticks, as a render loop faster than the game requests, shows the blend of the ticks' settings.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudInterpolatedBetweenTicksTest, "InterpolatedBetweenTicks")
bool FVolumetricCloudInterpolatedBetweenTicksTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UWorld& GameWorld = *World.GetWorld();

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World, 10);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	Cloud->SetLayerHeight(2.0f);
	Cloud->SetTracingMaxDistance(10.0f);
	EndStateStreamTick(GameWorld, 1.0);
	World.UpdateSceneWithoutEndOfFrameUpdates();

	Cloud->SetLayerHeight(4.0f);
	Cloud->SetTracingMaxDistance(30.0f);
	Cloud->SetGroundAlbedo(GetTagAlbedo(20));
	Cloud->SetHoldout(true);
	Cloud->TracingMaxDistanceMode = EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView;
	EndStateStreamTick(GameWorld, 2.0);
	RequestStateStreamInterpolationTime(World.GetScene(), 1.5);
	World.UpdateSceneWithoutEndOfFrameUpdates();
	FCloudState State = ReadRenderThreadCloud(World);
	UTEST_TRUE(TEXT("The cloud is in the scene"), State.Proxy.IsSet());
	TestEqual(TEXT("Halfway between two ticks the layer height blends"), State.Proxy->LayerHeightKm, 3.0f, 1.e-5f);
	TestEqual(TEXT("The ground albedo snaps to the newer tick"), int32(State.Proxy->GroundAlbedo.R), 20);
	TestTrue(TEXT("A flag snaps to the newer tick"), State.Proxy->bHoldout);
	TestEqual(TEXT("The tracing mode snaps to the newer tick"), int32(State.Proxy->TracingMaxDistanceMode), int32(EVolumetricCloudTracingMaxDistanceMode::DistanceFromPointOfView));
	TestEqual(TEXT("The tracing max distance snaps with its mode, whose origin it is measured from"), State.Proxy->TracingMaxDistance, 30.0f);

	World.UpdateSceneWithoutEndOfFrameUpdates();
	State = ReadRenderThreadCloud(World);
	UTEST_TRUE(TEXT("The cloud is still in the scene"), State.Proxy.IsSet());
	TestEqual(TEXT("At the newer tick the layer height is the tick's"), State.Proxy->LayerHeightKm, 4.0f);
	return true;
}

// The test world's time never advances: every producer tick closes at the same time, and each must still apply.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudEqualTimeTicksTest, "EqualTimeTicks")
bool FVolumetricCloudEqualTimeTicksTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	World.UpdateScene();
	for (const float Height : { 2.0f, 3.0f, 4.0f })
	{
		Cloud->SetLayerHeight(Height);
		World.GetWorld()->SendAllEndOfFrameUpdates();
		CloseStateStreamTick(*World.GetWorld());
	}
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is in the scene"), State.Proxy.IsSet());
	TestEqual(TEXT("The last of several ticks at one time applies"), State.Proxy->LayerHeightKm, 4.0f);
	Cloud->SetLayerHeight(5.0f);
	State = ReadCloud(World);
	TestEqual(TEXT("A tick at the time of the previous scene update applies"), State.Proxy->LayerHeightKm, 5.0f);
	return true;
}

// Each world's scene draws its own cloud.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudTwoWorldsTest, "TwoWorlds")
bool FVolumetricCloudTwoWorldsTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld First(*this);
	FSceneSystemTestWorld Second(*this);
	UTEST_TRUE(TEXT("The test worlds are valid"), First.IsValid() && Second.IsValid());
	UVolumetricCloudComponent* A = SpawnCloud(*this, First, 1);
	UVolumetricCloudComponent* B = SpawnCloud(*this, Second, 2);
	UTEST_NOT_NULL(TEXT("Cloud A spawns"), A);
	UTEST_NOT_NULL(TEXT("Cloud B spawns"), B);
	const TMap<uint8, FString> Names = { { 1, TEXT("A") }, { 2, TEXT("B") } };
	TestEqual(TEXT("The first world draws its cloud"), ReadDrawnCloud(First, Names), FString(TEXT("A")));
	TestEqual(TEXT("The second world draws its own cloud, registered later"), ReadDrawnCloud(Second, Names), FString(TEXT("B")));

	A->SetLayerHeight(3.0f);
	const FCloudState FirstState = ReadCloud(First);
	const FCloudState SecondState = ReadCloud(Second);
	UTEST_TRUE(TEXT("Both worlds have a cloud"), FirstState.Proxy.IsSet() && SecondState.Proxy.IsSet());
	TestEqual(TEXT("An update in the first world reaches it"), FirstState.Proxy->LayerHeightKm, 3.0f);
	TestNotEqual(TEXT("An update in the first world does not reach the second"), SecondState.Proxy->LayerHeightKm, 3.0f);

	Second.Destroy();
	TestEqual(TEXT("Tearing the second world down keeps the first world's cloud"), ReadDrawnCloud(First, Names), FString(TEXT("A")));
	return true;
}

// Without a renderer scene (a commandlet, -nullrhi or PIE's purged editor scene) a cloud creates no entity and its setters write nothing.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudNoRendererSceneTest, "NoRendererScene")
bool FVolumetricCloudNoRendererSceneTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	UWorld* World = NewObject<UWorld>(GetTransientPackage());
	World->WorldType = EWorldType::EditorPreview;
	World->InitializeNewWorld(UWorld::InitializationValues().InitializeScenes(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false));
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};
	UTEST_NULL(TEXT("The world has no scene"), World->Scene);

	UVolumetricCloudComponent* Cloud = NewObject<UVolumetricCloudComponent>(World);
	Cloud->RegisterComponentWithWorld(World);
	UTEST_TRUE(TEXT("The cloud registers"), Cloud->IsRegistered());
	TestFalse(TEXT("Without a renderer scene the cloud has no entity"), Cloud->HasStateStreamHandle());
	Cloud->SetLayerHeight(3.0f);
	Cloud->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	World->SendAllEndOfFrameUpdates();
	TestFalse(TEXT("Setters create no entity"), Cloud->HasStateStreamHandle());
	Cloud->UnregisterComponent();
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudPathTracerInvalidationTest, "PathTracerInvalidation")
bool FVolumetricCloudPathTracerInvalidationTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
#if RHI_RAYTRACING
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* A = SpawnCloud(*this, World, 1);
	World.UpdateScene();
	UVolumetricCloudComponent* B = SpawnCloud(*this, World, 2);
	UTEST_NOT_NULL(TEXT("Cloud A spawns"), A);
	UTEST_NOT_NULL(TEXT("Cloud B spawns"), B);
	const auto ReadInvalidations = [&World]()
	{
		return ReadCloud(World).PathTracingInvalidations;
	};
	uint32 Invalidations = ReadInvalidations();
	TestEqual(TEXT("A frame without changes keeps the path traced output"), ReadInvalidations(), Invalidations);

	// Only the drawn cloud's changes reset the accumulated path tracing.
	A->SetLayerHeight(3.0f);
	A->SetMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
	TestEqual(TEXT("An update of a cloud below the drawn one keeps the path traced output"), ReadInvalidations(), Invalidations);
	B->SetLayerHeight(3.0f);
	TestTrue(TEXT("An update of the drawn cloud invalidates the path traced output"), ReadInvalidations() > Invalidations);
	Invalidations = ReadInvalidations();
	B->SetWorldLocation(FVector(0.0, 0.0, 500.0));
	TestEqual(TEXT("A move keeps the path traced output"), ReadInvalidations(), Invalidations);
	UVolumetricCloudComponent* C = SpawnCloud(*this, World, 3);
	UTEST_NOT_NULL(TEXT("A third cloud spawns"), C);
	World.UpdateScene();
	Invalidations = ReadInvalidations();
	A->UnregisterComponent();
	TestEqual(TEXT("Removing a cloud below the drawn one keeps the path traced output"), ReadInvalidations(), Invalidations);
	C->UnregisterComponent();
	TestTrue(TEXT("Removing the drawn cloud invalidates the path traced output"), ReadInvalidations() > Invalidations);
	Invalidations = ReadInvalidations();
	// Removed and another added in one window: the render info address may be reused, the serial is not.
	B->UnregisterComponent();
	UTEST_NOT_NULL(TEXT("A replacing cloud spawns"), SpawnCloud(*this, World, 4));
	TestTrue(TEXT("Replacing the drawn cloud within one window invalidates the path traced output"), ReadInvalidations() > Invalidations);
#else
	AddInfo(TEXT("Skipped: the path traced output is only invalidated with ray tracing."));
#endif
	return true;
}

// A cloud added, changed or removed in a frame renders that frame: the scene applies the stream before the render reads the cloud.
UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudInFrameAddedTest, "CloudInFrameAdded")
bool FVolumetricCloudInFrameAddedTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.SpawnFloor(200000.0);
	World.SpawnDirectionalLight(FRotator(-20.0, 30.0, 0.0), 10.0f);
	// The first render thread lookup of the material submits its shaders: compile them with a cloud of its own before the captures.
	UVolumetricCloudComponent* CompileCloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The compile cloud actor spawns"), CompileCloud);
	CompileDrawnCloudMaterial(World);
	World.GetWorld()->DestroyActor(CompileCloud->GetOwner());
	World.UpdateScene();

	FFrameCaptureSettings Settings;
	Settings.Size = FIntPoint(64, 36);
	Settings.ViewLocation = FVector(0.0, 0.0, 200.0);
	Settings.ViewRotation = FRotator(15.0, 0.0, 0.0);
	Settings.NumWarmupFrames = 0;
	Settings.bUpdateSceneBeforeRender = false;
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(CloudCVarName, 1);
	const FCapturedFrame Empty = Capture.Capture();

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	World.FinishCompilation();
	const FCapturedFrame Added = Capture.Capture();
	TestTrue(TEXT("The frame of the registration has the cloud"), ReadRenderThreadCloud(World).bHasCloud);
	FFrameDifference Difference;
	if (CompareFrames(*this, Added, Empty, Difference))
	{
		const float MeanDifference = FMath::Max3(Difference.Mean.R, Difference.Mean.G, Difference.Mean.B);
		TestTrue(FString::Printf(TEXT("The frame of the registration renders the cloud: %s"), *Difference.ToString()), MeanDifference > 1.0f);
	}

	World.GetWorld()->DestroyActor(Cloud->GetOwner());
	const FCapturedFrame Removed = Capture.Capture();
	TestFalse(TEXT("The frame of the removal has no cloud"), ReadRenderThreadCloud(World).bHasCloud);
	if (CompareFrames(*this, Removed, Empty, Difference))
	{
		const float MeanDifference = FMath::Max3(Difference.Mean.R, Difference.Mean.G, Difference.Mean.B);
		TestTrue(FString::Printf(TEXT("The frame of the removal renders no cloud: %s"), *Difference.ToString()), MeanDifference < 1.0f);
	}
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudHeightFogTest, "HeightFogInRealTimeSkyCapture")
bool FVolumetricCloudHeightFogTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	World.GetWorld()->SpawnActor<ASkyAtmosphere>();
	ASkyLight* SkyLight = World.GetWorld()->SpawnActor<ASkyLight>();
	UTEST_NOT_NULL(TEXT("The sky light spawns"), SkyLight);
	SkyLight->GetLightComponent()->SetMobility(EComponentMobility::Movable);
	SkyLight->GetLightComponent()->SetRealTimeCaptureEnabled(true);
	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);

	AExponentialHeightFog* FogActor = World.GetWorld()->SpawnActor<AExponentialHeightFog>();
	UExponentialHeightFogComponent* Fog = FogActor ? FogActor->GetComponent() : nullptr;
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	Fog->bVisibleInRealTimeSkyCaptures = false;
	Fog->MarkRenderStateDirty();
	CompileDrawnCloudMaterial(World);

	bool bHasCloud = false;
	bool bRealTimeSkyCapture = false;
	World.UpdateScene();
	World.ReadRenderThread([&bHasCloud, &bRealTimeSkyCapture](FScene& Scene)
	{
		bHasCloud = Scene.GetExtension<FVolumetricCloudSceneExtension>().HasVolumetricCloud();
		bRealTimeSkyCapture = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().IsSkyLightRealTimeCaptureEnabled();
	});
	TestTrue(TEXT("The sky light captures in real time, with the cloud in the scene"), bRealTimeSkyCapture && bHasCloud);
	// Smoke only: FrameCapture checks what the capture sees.
	TestTrue(TEXT("A real time sky capture with the cloud and a fog hidden from captures renders"), RenderFrame(World));
	Cloud->SetVisibleInRealTimeSkyCaptures(false);
	TestTrue(TEXT("A real time sky capture with the cloud hidden from it renders"), RenderFrame(World));
	return true;
}

#if WITH_EDITOR

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudEditorChangeTest, "EditorPropertyChange")
bool FVolumetricCloudEditorChangeTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	UTEST_TRUE(TEXT("The cloud is added"), ReadCloud(World).bHasCloud);

	// A details panel edit re-registers the component between PreEditChange and PostEditChangeProperty.
	const auto EditProperty = [Cloud](const FName PropertyName, TFunctionRef<void()> Write)
	{
		FProperty* Property = FindFProperty<FProperty>(UVolumetricCloudComponent::StaticClass(), PropertyName);
		Cloud->PreEditChange(Property);
		Write();
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Cloud->PostEditChangeProperty(Event);
	};

	const FName FadeDistanceName = GET_MEMBER_NAME_CHECKED(UVolumetricCloudComponent, AerialPespectiveMieScatteringFadeDistance);
	EditProperty(FadeDistanceName, [Cloud]() { Cloud->AerialPespectiveMieScatteringFadeDistance = 9.0f; });
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("An edited cloud is kept"), State.Proxy.IsSet());
	TestEqual(TEXT("An edit of a property without a setter reaches the renderer"), State.Proxy->AerialPespectiveMieScatteringFadeDistance, 9.0f);

	UMaterialInterface* SurfaceMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	EditProperty(GET_MEMBER_NAME_CHECKED(UVolumetricCloudComponent, Material), [Cloud, SurfaceMaterial]() { Cloud->Material = SurfaceMaterial; });
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("A cloud with an edited material is kept"), State.Proxy.IsSet());
	TestTrue(TEXT("An edit of the soft material resolves it for the renderer"), State.MaterialProxy == SurfaceMaterial->GetRenderProxy());
	TestEqual(TEXT("The component returns the edited material"), Cloud->GetMaterial(), SurfaceMaterial);
	return true;
}

UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST(FVolumetricCloudMaterialCompilingTest, "MaterialSentWhileCompiling")
bool FVolumetricCloudMaterialCompilingTest::RunTest(const FString& Parameters)
{
	using namespace VolumetricCloudTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	const FScopedCloudsOn CloudsOn;
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UVolumetricCloudComponent* Cloud = SpawnCloud(*this, World);
	UTEST_NOT_NULL(TEXT("The cloud actor spawns"), Cloud);
	CompileDrawnCloudMaterial(World);

	// A duplicate of the cloud material gets a new state id, so no cache holds its shader map and it is sent while its shaders compile.
	UMaterial* Material = DuplicateObject<UMaterial>(Cloud->GetMaterial()->GetMaterial(), GetTransientPackage());
	UTEST_NOT_NULL(TEXT("A copy of the engine cloud material"), Material);
	Material->PostEditChange();
	Cloud->SetMaterial(Material);
	FCloudState State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is sent with the compiling material"), State.Proxy.IsSet() && State.MaterialProxy == Material->GetRenderProxy());
	TestEqual(TEXT("While the material compiles, the renderer reads the fallback surface domain"), int32(State.MaterialDomain), int32(MD_Surface));
	TestFalse(TEXT("While the material compiles, the cloud does not render"), State.bShouldRender);

	const FVolumetricCloudSceneProxy* ProxyWhileCompiling = State.ProxyAddress;
	World.FinishCompilation();
	State = ReadCloud(World);
	UTEST_TRUE(TEXT("The cloud is kept"), State.Proxy.IsSet());
	TestEqual(TEXT("The compiled material is not sent again"), State.ProxyAddress, ProxyWhileCompiling);
	TestEqual(TEXT("Once compiled, the renderer reads the volume domain through the same render proxy"), int32(State.MaterialDomain), int32(MD_Volume));
	TestTrue(TEXT("Once compiled, the cloud renders"), State.bShouldRender);
	return true;
}

#endif // WITH_EDITOR

#undef UE_IMPLEMENT_VOLUMETRIC_CLOUD_SCENE_TEST
#undef UE_VOLUMETRIC_CLOUD_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
