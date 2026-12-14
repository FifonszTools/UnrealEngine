// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentRecreateRenderStateContext.h"
#include "ComponentReregisterContext.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/ExponentialHeightFog.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "EngineModule.h"
#include "FogRendering.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "PathTracing.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "RHICommandList.h"
#include "SceneCore.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "SceneSystemTestUtils.h"
#include "ShaderCompiler.h"
#include "SkyLight/SkyLightTestUtils.h"
#include "StateStream/StateStreamSubsystem.h"
#include "TextureResource.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#include "AssetCompilingManager.h"
#include "TextureCompiler.h"
#endif

#define UE_HEIGHT_FOG_TEST_ROOT "System.Renderer.ExponentialHeightFog"

#define UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(TestClass, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(TestClass, UE_HEIGHT_FOG_TEST_ROOT ".Scene." TestName, ExponentialHeightFogTests::TestFlags)

// The scene side of exponential height fog, read back from the renderer after each scene update. The renderer draws FHeightFogSceneExtension::GetPrimary() only.
namespace ExponentialHeightFogTests
{

using namespace UE::Renderer::Tests;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

/** Densities and falloffs are stored at a thousandth of their artist scale, where the default tolerance would accept any value. */
constexpr float Exact = 0.0f;

const TCHAR* const SunsetCubemapPath = TEXT("/Engine/MapTemplates/Sky/SunsetAmbientCubemap.SunsetAmbientCubemap");
const TCHAR* const DaylightCubemapPath = TEXT("/Engine/MapTemplates/Sky/DaylightAmbientCubemap.DaylightAmbientCubemap");

/** Closes the game tick without a scene update, so the renderer later consumes several ticks at once. */
void CloseTick(const FSceneSystemTestWorld& World)
{
	if (UStateStreamSubsystem* Subsystem = World.GetWorld()->GetSubsystem<UStateStreamSubsystem>())
	{
		Subsystem->SubmitProducerTicks();
	}
}

/** The fog's state stream entity index: valid while the component has render state. */
int32 GetFogId(const UExponentialHeightFogComponent& Component)
{
	return Component.GetStateStreamHandle().IsHandleValid() ? int32(Component.GetStateStreamHandle().GetEntityIndex()) : INDEX_NONE;
}

bool HasCubemap(const FExponentialHeightFogSceneInfo& Fog)
{
	return Fog.InscatteringColorCubemap != nullptr;
}

/** The renderer's fogs and, at the same index in OutIds, the entity each was built from. */
TArray<FExponentialHeightFogSceneInfo> ReadFogs(const FSceneSystemTestWorld& World, TArray<int32>* OutIds = nullptr)
{
	TArray<FExponentialHeightFogSceneInfo> Fogs;
	World.ReadRenderThread([&Fogs, OutIds](FScene& Scene)
	{
		const FHeightFogSceneExtension& Extension = Scene.GetExtension<FHeightFogSceneExtension>();
		Fogs = Extension.GetRenderedFogs();
		if (OutIds)
		{
			*OutIds = Extension.GetRenderedEntityIndices();
		}
	});
	return Fogs;
}

using FFogNames = TMap<TWeakObjectPtr<UExponentialHeightFogComponent>, FString>;

/** The renderer's fogs, in its order, by name; "?" for a fog that is not named. Ids are read now: a re-registered fog gets a new entity. */
FString ReadFogOrder(const FSceneSystemTestWorld& World, const FFogNames& Names)
{
	TMap<int32, const FString*> NamesById;
	for (const TPair<TWeakObjectPtr<UExponentialHeightFogComponent>, FString>& Pair : Names)
	{
		if (const UExponentialHeightFogComponent* Component = Pair.Key.Get())
		{
			NamesById.Add(GetFogId(*Component), &Pair.Value);
		}
	}
	TArray<int32> Ids;
	ReadFogs(World, &Ids);
	TArray<FString> Order;
	for (const int32 Id : Ids)
	{
		const FString* const* Name = NamesById.Find(Id);
		Order.Add(Name ? **Name : FString(TEXT("?")));
	}
	return FString::Join(Order, TEXT(" "));
}

const FExponentialHeightFogSceneInfo* FindFog(const TArray<FExponentialHeightFogSceneInfo>& Fogs, const TArray<int32>& Ids, const UExponentialHeightFogComponent& Component)
{
	const int32 Index = Ids.Find(GetFogId(Component));
	return Fogs.IsValidIndex(Index) ? &Fogs[Index] : nullptr;
}

UExponentialHeightFogComponent* SpawnFog(const FSceneSystemTestWorld& World, const FVector& Location = FVector::ZeroVector)
{
	AExponentialHeightFog* Actor = World.GetWorld()->SpawnActor<AExponentialHeightFog>(Location, FRotator::ZeroRotator);
	return Actor ? Actor->GetComponent() : nullptr;
}

/** Updates the scene and reads its single fog, which must be Component's. */
bool ReadSingleFog(FAutomationTestBase& Test, const FSceneSystemTestWorld& World, const UExponentialHeightFogComponent& Component, TOptional<FExponentialHeightFogSceneInfo>& OutFog)
{
	World.UpdateScene();
	TArray<int32> Ids;
	const TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World, &Ids);
	if (Fogs.Num() != 1 || Ids[0] != GetFogId(Component))
	{
		Test.AddError(FString::Printf(TEXT("Expected the component's fog alone in the scene, found %d fogs"), Fogs.Num()));
		return false;
	}
	OutFog = Fogs[0];
	return true;
}

UTextureCube* LoadCubemap(const TCHAR* Path)
{
	UTextureCube* Cubemap = LoadObject<UTextureCube>(nullptr, Path);
#if WITH_EDITOR
	if (Cubemap)
	{
		FTextureCompilingManager::Get().FinishCompilation({ Cubemap });
	}
#endif
	return Cubemap;
}

FRHITexture* GetCubemapTexture(UTextureCube& Cubemap)
{
	FTextureResource* Resource = Cubemap.GetResource();
	return Resource ? Resource->GetTextureRHI().GetReference() : nullptr;
}

/** What other renderer systems read from the fog in use. */
struct FPrimaryFogQueries
{
	bool bHiddenInRealTimeSkyCaptures = false;
	bool bVolumetricEnabled = false;
	bool bScreenSpaceScattering = false;
};

FPrimaryFogQueries ReadPrimaryFogQueries(const FSceneSystemTestWorld& World)
{
	FPrimaryFogQueries Queries;
	World.ReadRenderThread([&Queries](FScene& Scene)
	{
		const FHeightFogSceneExtension& HeightFogExtension = Scene.GetExtension<FHeightFogSceneExtension>();
		Queries.bHiddenInRealTimeSkyCaptures = HeightFogExtension.IsHiddenInRealTimeSkyCaptures();
		Queries.bVolumetricEnabled = HeightFogExtension.IsVolumetricEnabled();
		Queries.bScreenSpaceScattering = HeightFogExtension.ShouldRenderScreenSpaceScattering();
	});
	return Queries;
}

/** The fog uniforms the scene's view renders with, and those a real-time sky capture of the view gets. */
struct FRenderedFogUniforms
{
	bool bRendered = false;
	FVector4f CaptureParameters3 = FVector4f::Zero();
	FVector4f ViewParameters3 = FVector4f::Zero();
	FVector4f ViewColorParameter = FVector4f::Zero();
	FVector3f ViewInscatteringTextureParameters = FVector3f::ZeroVector;
	float ViewApplyVolumetricFog = -1.0f;
	float ViewEnableFSSS = -1.0f;
	FVector2f ViewSinCosCubemapRotation = FVector2f::ZeroVector;
	/** The fog's directional light color that volumetric fog uses in place of the light's own, zero when it uses the light's. */
	FVector3f VolumetricFogDirectionalInscatteringColor = FVector3f::ZeroVector;
	/** The texture the view's fog samples, resolved through its texture reference once the RHI has applied pending updates. */
	FRHITexture* ViewCubemap = nullptr;
};

/** Renders a frame and sets up the fog uniforms for its view, as the view's own passes and a real-time sky capture of the view do. */
FRenderedFogUniforms RenderFogUniforms(const FSceneSystemTestWorld& World)
{
	const TSharedRef<FRenderedFogUniforms, ESPMode::ThreadSafe> Fog = MakeShared<FRenderedFogUniforms, ESPMode::ThreadSafe>();
	const FSceneInterface* Scene = &World.GetScene();
	const FDelegateHandle Handle = GetRendererModule().RegisterPostOpaqueRenderDelegate(FPostOpaqueRenderDelegate::CreateLambda([Fog, Scene](FPostOpaqueRenderParameters& Parameters)
	{
		const FViewInfo& View = *Parameters.View;
		if (View.Family->Scene != Scene)
		{
			return;
		}
		FFogUniformParameters CaptureParameters;
		SetupFogUniformParameters(*Parameters.GraphBuilder, View, CaptureParameters, true);
		FFogUniformParameters ViewParameters;
		SetupFogUniformParameters(*Parameters.GraphBuilder, View, ViewParameters, false);
		Fog->bRendered = true;
		Fog->CaptureParameters3 = CaptureParameters.ExponentialFogParameters3;
		Fog->ViewParameters3 = ViewParameters.ExponentialFogParameters3;
		Fog->ViewColorParameter = ViewParameters.ExponentialFogColorParameter;
		Fog->ViewInscatteringTextureParameters = ViewParameters.FogInscatteringTextureParameters;
		Fog->ViewApplyVolumetricFog = ViewParameters.ApplyVolumetricFog;
		Fog->ViewEnableFSSS = ViewParameters.EnableFSSS;
		Fog->ViewSinCosCubemapRotation = ViewParameters.SinCosInscatteringColorCubemapRotation;
		Fog->ViewCubemap = ViewParameters.FogInscatteringColorCubemap;
		if (static_cast<const FScene*>(Scene)->GetExtension<FHeightFogSceneExtension>().HasAny())
		{
			FVolumetricFogGlobalData VolumetricFogData;
			SetupVolumetricFogGlobalData(View, VolumetricFogData);
			Fog->VolumetricFogDirectionalInscatteringColor = VolumetricFogData.HeightFogDirectionalLightInscatteringColor;
		}
	}));
	{
		FSceneFrameCapture Capture(World, FFrameCaptureSettings());
		Capture.Capture();
	}
	GetRendererModule().RemovePostOpaqueRenderDelegate(Handle);
	World.ReadRenderThread([Fog](FScene&)
	{
		FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		if (FRHITextureReference* Reference = Fog->ViewCubemap ? Fog->ViewCubemap->GetTextureReference() : nullptr)
		{
			Fog->ViewCubemap = Reference->GetReferencedTexture();
		}
	});
	return *Fog;
}

/** The cubemap the fog in use samples, read from a rendered frame so it holds whatever the renderer stores per fog. */
struct FCubemapBinding
{
	/** INDEX_NONE when the fog in use samples no cubemap. */
	int32 NumMips = INDEX_NONE;
	bool bBindsTextureResource = false;
};

FCubemapBinding ReadCubemapBinding(const FSceneSystemTestWorld& World, UTextureCube& Cubemap)
{
	const FRenderedFogUniforms Fog = RenderFogUniforms(World);
	FCubemapBinding Binding;
	Binding.bBindsTextureResource = Fog.ViewCubemap && Fog.ViewCubemap == GetCubemapTexture(Cubemap);
	Binding.NumMips = Fog.ViewParameters3.Z > 0.0f ? int32(Fog.ViewInscatteringTextureParameters.Z) : INDEX_NONE;
	return Binding;
}

uint32 ReadPathTracingInvalidationCounter(const FSceneSystemTestWorld& World)
{
	uint32 Counter = 0;
	World.ReadRenderThread([&Counter](FScene& Scene)
	{
		Counter = Scene.GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
	});
	return Counter;
}

/** Holds the render thread on a gate until Release, so game thread work queues behind it. The wait is bounded: a flush on the game thread fails the test instead of hanging it. */
class FRenderThreadGate
{
public:
	FRenderThreadGate()
		: Gate(FPlatformProcess::GetSynchEventFromPool(true))
	{
		ENQUEUE_RENDER_COMMAND(ExponentialHeightFogTestGate)([Event = Gate, TimedOut = bTimedOut](FRHICommandListImmediate&)
		{
			*TimedOut = !Event->Wait(FTimespan::FromSeconds(30.0));
		});
	}

	~FRenderThreadGate()
	{
		Release();
		FlushRenderingCommands();
		FPlatformProcess::ReturnSynchEventToPool(Gate);
	}

	void Release()
	{
		Gate->Trigger();
	}

	bool TimedOut() const
	{
		return *bTimedOut;
	}

private:
	FEvent* Gate;
	TSharedRef<bool, ESPMode::ThreadSafe> bTimedOut = MakeShared<bool, ESPMode::ThreadSafe>(false);
};

} // namespace ExponentialHeightFogTests

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogAddRemoveTest, "AddAndRemove")
bool FExponentialHeightFogAddRemoveTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World, FVector(10.0, 20.0, 123.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);

	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("Registering adds the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestTrue(TEXT("The scene reports a fog"), World.GetScene().GetExtension<FHeightFogSceneExtension>().HasAny());
	TestEqual(TEXT("The fog sits at the component height"), Info->FogData[0].Height, 123.0f);
	TestEqual(TEXT("The second fog is offset from the component height"), Info->FogData[1].Height, 123.0f + Fog->SecondFogData.FogHeightOffset);
	TestEqual(TEXT("The density is stored at its real scale"), Info->FogData[0].Density, Fog->FogDensity / 1000.0f, Exact);
	TestEqual(TEXT("The falloff is stored at its real scale"), Info->FogData[0].HeightFalloff, Fog->FogHeightFalloff / 1000.0f, Exact);
	TestEqual(TEXT("The default second fog has no density"), Info->FogData[1].Density, 0.0f, Exact);
	TestEqual(TEXT("Without a cubemap the fog color is the inscattering luminance"), Info->FogColor, Fog->FogInscatteringLuminance);
	TestEqual(TEXT("The volumetric fog distance includes its start distance"), Info->VolumetricFogDistance, Fog->VolumetricFogStartDistance + Fog->VolumetricFogDistance);
	TestFalse(TEXT("Volumetric fog is off by default"), Info->bEnableVolumetricFog);
	TestTrue(TEXT("The fog renders in the main pass by default"), Info->bRenderInMainPass);

	Fog->UnregisterComponent();
	World.UpdateScene();
	TestEqual(TEXT("Unregistering removes the fog"), ReadFogs(World).Num(), 0);
	TestFalse(TEXT("The scene reports no fog"), World.GetScene().GetExtension<FHeightFogSceneExtension>().HasAny());

	Fog->RegisterComponent();
	UTEST_TRUE(TEXT("Registering again adds the fog again"), ReadSingleFog(*this, World, *Fog, Info));

	World.GetWorld()->DestroyActor(Fog->GetOwner());
	World.UpdateScene();
	TestEqual(TEXT("Destroying the actor removes the fog"), ReadFogs(World).Num(), 0);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogAddConditionsTest, "AddConditions")
bool FExponentialHeightFogAddConditionsTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The default fog is added"), ReadSingleFog(*this, World, *Fog, Info));

	// A fog that cannot be seen is not in the renderer's list, and comes back when it can be seen again.
	Fog->SetFogDensity(0.0f);
	World.UpdateScene();
	TestEqual(TEXT("Without density the fog is removed"), ReadFogs(World).Num(), 0);
	TestFalse(TEXT("The scene reports no fog without density"), World.GetScene().GetExtension<FHeightFogSceneExtension>().HasAny());

	Fog->SetSecondFogDensity(0.5f);
	UTEST_TRUE(TEXT("The second fog's density alone adds the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The first fog has no density"), Info->FogData[0].Density, 0.0f, Exact);
	TestEqual(TEXT("The second fog keeps its density"), Info->FogData[1].Density, 0.5f / 1000.0f, Exact);

	Fog->SetSecondFogDensity(0.0f);
	Fog->SetFogDensity(UE_DELTA / 2000.0f);
	World.UpdateScene();
	TestEqual(TEXT("A density below the threshold does not add the fog"), ReadFogs(World).Num(), 0);

	Fog->SetFogDensity(0.05f);
	UTEST_TRUE(TEXT("Density back adds the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The fog comes back with the new density"), Info->FogData[0].Density, 0.05f / 1000.0f, Exact);

	Fog->SetFogMaxOpacity(0.0f);
	World.UpdateScene();
	TestEqual(TEXT("A fully transparent fog is removed"), ReadFogs(World).Num(), 0);

	Fog->SetFogMaxOpacity(0.5f);
	UTEST_TRUE(TEXT("Opacity back adds the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The fog comes back with the new opacity"), Info->FogMaxOpacity, 0.5f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogPropertyUpdateTest, "PropertyUpdates")
bool FExponentialHeightFogPropertyUpdateTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));

	Fog->SetFogDensity(0.5f);
	Fog->SetFogHeightFalloff(0.7f);
	Fog->SetFogInscatteringColor(FLinearColor(0.1f, 0.2f, 0.3f));
	Fog->SetFogMaxOpacity(0.75f);
	Fog->SetStartDistance(100.0f);
	Fog->SetEndDistance(5000.0f);
	Fog->SetFogCutoffDistance(9000.0f);
	UTEST_TRUE(TEXT("Several setters in one frame leave a single fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("Density"), Info->FogData[0].Density, 0.5f / 1000.0f, Exact);
	TestEqual(TEXT("Falloff"), Info->FogData[0].HeightFalloff, 0.7f / 1000.0f, Exact);
	TestEqual(TEXT("Inscattering color"), Info->FogColor, FLinearColor(0.1f, 0.2f, 0.3f));
	TestEqual(TEXT("Max opacity"), Info->FogMaxOpacity, 0.75f);
	TestEqual(TEXT("Start distance"), Info->StartDistance, 100.0f);
	TestEqual(TEXT("End distance"), Info->EndDistance, 5000.0f);
	TestEqual(TEXT("Cutoff distance"), Info->FogCutoffDistance, 9000.0f);

	FExponentialHeightFogData SecondFogData;
	SecondFogData.FogDensity = 0.3f;
	SecondFogData.FogHeightFalloff = 0.4f;
	SecondFogData.FogHeightOffset = 250.0f;
	Fog->SetSecondFogData(SecondFogData);
	UTEST_TRUE(TEXT("The second fog data updates the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("Second density"), Info->FogData[1].Density, 0.3f / 1000.0f, Exact);
	TestEqual(TEXT("Second falloff"), Info->FogData[1].HeightFalloff, 0.4f / 1000.0f, Exact);
	TestEqual(TEXT("Second height"), Info->FogData[1].Height, 350.0f);

	Fog->SetSecondFogDensity(0.6f);
	Fog->SetSecondFogHeightFalloff(0.8f);
	Fog->SetSecondFogHeightOffset(-50.0f);
	UTEST_TRUE(TEXT("The second fog setters update the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("Second density from its setter"), Info->FogData[1].Density, 0.6f / 1000.0f, Exact);
	TestEqual(TEXT("Second falloff from its setter"), Info->FogData[1].HeightFalloff, 0.8f / 1000.0f, Exact);
	TestEqual(TEXT("Second height from its setter"), Info->FogData[1].Height, 50.0f);

	Fog->SetDirectionalInscatteringColor(FLinearColor(0.4f, 0.5f, 0.6f));
	Fog->SetDirectionalInscatteringExponent(8.0f);
	Fog->SetDirectionalInscatteringStartDistance(500.0f);
	UTEST_TRUE(TEXT("Directional inscattering updates the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("Directional inscattering color"), Info->DirectionalInscatteringColor, FLinearColor(0.4f, 0.5f, 0.6f));
	TestEqual(TEXT("Directional inscattering exponent"), Info->DirectionalInscatteringExponent, 8.0f);
	TestEqual(TEXT("Directional inscattering start distance"), Info->DirectionalInscatteringStartDistance, 500.0f);

	Fog->SetVolumetricFog(true);
	Fog->SetVolumetricFogStartDistance(200.0f);
	Fog->SetVolumetricFogDistance(1000.0f);
	Fog->SetVolumetricFogScatteringDistribution(2.0f);
	Fog->SetVolumetricFogExtinctionScale(-1.0f);
	Fog->SetVolumetricFogAlbedo(FColor(255, 0, 0));
	UTEST_TRUE(TEXT("Volumetric fog settings update the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestTrue(TEXT("Volumetric fog on"), Info->bEnableVolumetricFog);
	TestEqual(TEXT("Volumetric fog start distance"), Info->VolumetricFogStartDistance, 200.0f);
	TestEqual(TEXT("The volumetric fog distance is measured from the camera"), Info->VolumetricFogDistance, 1200.0f);
	TestEqual(TEXT("The scattering distribution is clamped below 1"), Info->VolumetricFogScatteringDistribution, 0.99f);
	TestEqual(TEXT("A negative extinction scale is clamped to 0"), Info->VolumetricFogExtinctionScale, 0.0f);
	TestEqual(TEXT("The albedo is converted to linear"), Info->VolumetricFogAlbedo, FLinearColor(FColor(255, 0, 0)));

	Fog->SetHoldout(true);
	Fog->SetRenderInMainPass(false);
	Fog->SetVisibleInReflections(false);
	UTEST_TRUE(TEXT("Composition flags update the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestTrue(TEXT("Holdout"), Info->bHoldout);
	TestFalse(TEXT("Render in main pass"), Info->bRenderInMainPass);
	TestFalse(TEXT("Visible in reflections"), Info->bVisibleInReflections);

	Fog->SetFullyDirectionalInscatteringColorDistance(3000.0f);
	Fog->SetVolumetricFogEmissive(FLinearColor(2.0f, 3.0f, 4.0f));
	Fog->SetVolumetricFogNearFadeInDistance(300.0f);
	Fog->SetSkyAtmosphereAmbientContributionColorScale(FLinearColor(0.2f, 0.4f, 0.6f));
	Fog->VolumetricFogStaticLightingScatteringIntensity = 2.0f;
	Fog->SkyLightCaptureAffectsHeightFogRoughness = 0.6f;
	Fog->SkyLightCaptureAffectsHeightFogStrength = 0.8f;
	Fog->bOverrideLightColorsWithFogInscatteringColors = true;
	Fog->bVisibleInReflectionCaptures = false;
	Fog->FSSSSpreadScale = 0.3f;
	Fog->FSSSBlurControl = 0.25f;
	Fog->FSSSSceneColorScatteringAmountScale = 0.7f;
	Fog->FSSSSceneColorScatteringAmountPower = 2.0f;
	Fog->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("Settings without a setter update the fog with the others"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("Fully directional inscattering distance"), Info->FullyDirectionalInscatteringColorDistance, 3000.0f);
	const float EmissiveUnitScale = DoesProjectSupportExpFogMatchesVolumetricFog() ? 1.0f : 1.0f / 10000.0f;
	TestEqual(TEXT("Volumetric fog emissive, at the project's unit scale"), Info->VolumetricFogEmissive, FLinearColor(2.0f * EmissiveUnitScale, 3.0f * EmissiveUnitScale, 4.0f * EmissiveUnitScale));
	TestEqual(TEXT("Volumetric fog near fade in distance"), Info->VolumetricFogNearFadeInDistance, 300.0f);
	TestEqual(TEXT("Sky atmosphere ambient contribution color scale"), Info->SkyAtmosphereAmbientContributionColorScale, FLinearColor(0.2f, 0.4f, 0.6f));
	TestEqual(TEXT("Volumetric fog static lighting scattering intensity"), Info->VolumetricFogStaticLightingScatteringIntensity, 2.0f);
	TestEqual(TEXT("Sky light capture roughness"), Info->SkyLightCaptureAffectsHeightFogRoughness, 0.6f);
	TestEqual(TEXT("Sky light capture strength"), Info->SkyLightCaptureAffectsHeightFogStrength, 0.8f);
	TestTrue(TEXT("Light colors overridden with the fog inscattering colors"), Info->bOverrideLightColorsWithFogInscatteringColors);
	TestFalse(TEXT("Visible in reflection captures"), Info->bVisibleInReflectionCaptures);
	TestEqual(TEXT("FSSS spread scale"), Info->FSSSSpreadScale, 0.3f);
	TestEqual(TEXT("FSSS blur control"), Info->FSSSBlurControl, 0.25f);
	TestEqual(TEXT("FSSS scene color scattering amount scale"), Info->FSSSSceneColorScatteringAmountScale, 0.7f);
	TestEqual(TEXT("FSSS scene color scattering amount power"), Info->FSSSSceneColorScatteringAmountPower, 2.0f);

	// With a cubemap, the fog color is the texture tint and the luminance is ignored.
	UTextureCube* Cubemap = LoadCubemap(SunsetCubemapPath);
	UTEST_NOT_NULL(TEXT("Engine sunset cubemap"), Cubemap);
	UTEST_TRUE(TEXT("The cubemap has a mip chain, unlike the black texture an unset reference falls back to"), Cubemap->GetNumMips() > 1);
	Fog->SetInscatteringColorCubemap(Cubemap);
	Fog->SetInscatteringTextureTint(FLinearColor(0.9f, 0.8f, 0.7f));
	Fog->SetInscatteringColorCubemapAngle(90.0f);
	UTEST_TRUE(TEXT("The inscattering cubemap updates the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestTrue(TEXT("The fog has a cubemap"), HasCubemap(*Info));
	const FCubemapBinding Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds the cubemap's texture"), Binding.bBindsTextureResource);
	TestEqual(TEXT("The fog uses the mip count of the texture it binds"), Binding.NumMips, Cubemap->GetNumMips());
	TestEqual(TEXT("With a cubemap the fog color is the tint"), Info->FogColor, FLinearColor(0.9f, 0.8f, 0.7f));
	TestEqual(TEXT("The cubemap angle is in radians"), Info->InscatteringColorCubemapAngle, 90.0f * (PI / 180.f), Exact);

	Fog->SetInscatteringColorCubemap(nullptr);
	UTEST_TRUE(TEXT("Clearing the cubemap updates the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestFalse(TEXT("The fog has no cubemap"), HasCubemap(*Info));
	TestEqual(TEXT("Without the cubemap the fog color is the luminance again"), Info->FogColor, FLinearColor(0.1f, 0.2f, 0.3f));

	// The renderer holds a snapshot: a property written without a render state update is not seen until one happens.
	Fog->FogMaxOpacity = 0.25f;
	UTEST_TRUE(TEXT("A plain property write keeps the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("A plain property write does not reach the renderer"), Info->FogMaxOpacity, 0.75f);
	Fog->MarkRenderStateDirty();
	UTEST_TRUE(TEXT("MarkRenderStateDirty keeps the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("MarkRenderStateDirty sends the written property"), Info->FogMaxOpacity, 0.25f);

	Fog->SetWorldLocation(FVector(0.0, 0.0, 500.0));
	UTEST_TRUE(TEXT("A move keeps the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("A move updates the fog height"), Info->FogData[0].Height, 500.0f);
	TestEqual(TEXT("A move updates the second fog height"), Info->FogData[1].Height, 450.0f);
	TestEqual(TEXT("A move keeps the density"), Info->FogData[0].Density, 0.5f / 1000.0f, Exact);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogEntityKeptTest, "UpdatesKeepTheEntity")
bool FExponentialHeightFogEntityKeptTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	World.UpdateScene();
	UTEST_TRUE(TEXT("A registered fog has an entity"), Fog->GetStateStreamHandle().IsHandleValid());
	const uint32 HandleId = Fog->GetStateStreamHandle().GetHandleId();

	// Below the thresholds the entity stays, out of the rendered fogs, and comes back with the settings sent meanwhile.
	Fog->SetFogDensity(0.0f);
	World.UpdateScene();
	TestEqual(TEXT("A fog without density is not rendered"), ReadFogs(World).Num(), 0);
	Fog->SetFogHeightFalloff(0.4f);
	Fog->SetWorldLocation(FVector(0.0, 0.0, 250.0));
	Fog->SetFogDensity(0.1f);
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("A fog with density back is rendered"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("It has the falloff sent while it was not rendered"), Info->FogData[0].HeightFalloff, 0.4f / 1000.0f, Exact);
	TestEqual(TEXT("It has the height sent while it was not rendered"), Info->FogData[0].Height, 250.0f);
	TestEqual(TEXT("Setters and moves keep the fog's entity"), Fog->GetStateStreamHandle().GetHandleId(), HandleId);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogRecreateTest, "RecreateRenderState")
bool FExponentialHeightFogRecreateTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));

	Fog->MarkRenderStateDirty();
	TestTrue(TEXT("MarkRenderStateDirty leaves a single fog"), ReadSingleFog(*this, World, *Fog, Info));

	Fog->SetFogDensity(0.1f);
	Fog->MarkRenderStateDirty();
	Fog->SetFogDensity(0.2f);
	Fog->SetWorldLocation(FVector(0.0, 0.0, 300.0));
	UTEST_TRUE(TEXT("Updates and a move within one frame leave a single fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The last density wins"), Info->FogData[0].Density, 0.2f / 1000.0f, Exact);
	TestEqual(TEXT("The move is applied"), Info->FogData[0].Height, 300.0f);

	{
		FComponentRecreateRenderStateContext RecreateContext(Fog);
		World.UpdateScene();
		TestEqual(TEXT("Inside a recreate context the fog is removed"), ReadFogs(World).Num(), 0);
	}
	UTEST_TRUE(TEXT("Leaving the recreate context adds the fog back"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The recreated fog keeps its density"), Info->FogData[0].Density, 0.2f / 1000.0f, Exact);

	Fog->ReregisterComponent();
	UTEST_TRUE(TEXT("Re-registering leaves a single fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The re-registered fog keeps its height"), Info->FogData[0].Height, 300.0f);

	{
		FGlobalComponentRecreateRenderStateContext GlobalRecreateContext;
	}
	TestTrue(TEXT("Recreating every render state leaves a single fog"), ReadSingleFog(*this, World, *Fog, Info));
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogVisibilityTest, "Visibility")
bool FExponentialHeightFogVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));

	Fog->SetVisibility(false);
	World.UpdateScene();
	TestEqual(TEXT("Hiding removes the fog"), ReadFogs(World).Num(), 0);

	Fog->SetFogDensity(0.3f);
	World.UpdateScene();
	TestEqual(TEXT("An update while hidden does not add the fog"), ReadFogs(World).Num(), 0);

	Fog->SetVisibility(true);
	UTEST_TRUE(TEXT("Showing adds the fog"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("The shown fog has the update made while hidden"), Info->FogData[0].Density, 0.3f / 1000.0f, Exact);

	Fog->SetVisibility(false);
	Fog->SetVisibility(true);
	TestTrue(TEXT("Hiding and showing within one frame leaves a single fog"), ReadSingleFog(*this, World, *Fog, Info));
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogMultipleTest, "MultipleFogs")
bool FExponentialHeightFogMultipleTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	World.UpdateScene();
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	World.UpdateScene();
	UExponentialHeightFogComponent* C = SpawnFog(World, FVector(0.0, 0.0, 300.0));
	World.UpdateScene();
	UTEST_NOT_NULL(TEXT("The fog actors spawn: A"), A);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: B"), B);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: C"), C);
	FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") }, { C, TEXT("C") } };
	UTEST_EQUAL(TEXT("Fogs are kept in the order they were added; the renderer uses the first"), ReadFogOrder(World, Names), FString(TEXT("A B C")));

	// Setters skip unchanged values, so they do not re-add the fog.
	A->SetFogDensity(A->FogDensity);
	World.UpdateScene();
	TestEqual(TEXT("Setting an unchanged value keeps the order"), ReadFogOrder(World, Names), FString(TEXT("A B C")));

	// Updates keep a fog's place: only a fog that starts being rendered (added, shown, or back above the thresholds) goes behind the others.
	A->SetFogDensity(0.5f);
	World.UpdateScene();
	TestEqual(TEXT("Updating the first fog keeps its place"), ReadFogOrder(World, Names), FString(TEXT("A B C")));
	TestEqual(TEXT("The updated fog has its update"), ReadFogs(World)[0].FogData[0].Density, 0.5f / 1000.0f, Exact);

	C->SetWorldLocation(FVector(0.0, 0.0, 350.0));
	World.UpdateScene();
	TestEqual(TEXT("Moving a fog keeps its place"), ReadFogOrder(World, Names), FString(TEXT("A B C")));
	TestEqual(TEXT("The moved fog has its height"), ReadFogs(World)[2].FogData[0].Height, 350.0f);

	A->SetFogMaxOpacity(0.0f);
	World.UpdateScene();
	TestEqual(TEXT("A fog without opacity is not rendered"), ReadFogOrder(World, Names), FString(TEXT("B C")));
	A->SetFogMaxOpacity(1.0f);
	World.UpdateScene();
	TestEqual(TEXT("A fog that gets opacity back goes behind the others"), ReadFogOrder(World, Names), FString(TEXT("B C A")));

	World.GetWorld()->DestroyActor(B->GetOwner());
	World.UpdateScene();
	TestEqual(TEXT("Removing the fog in use hands its place to the next one"), ReadFogOrder(World, Names), FString(TEXT("C A")));
	TestEqual(TEXT("The fog now in use has its own height"), ReadFogs(World)[0].FogData[0].Height, 350.0f);

	// Back to the order A C for the rest of the test.
	C->SetVisibility(false);
	C->SetVisibility(true);
	World.UpdateScene();
	TestEqual(TEXT("A re-shown fog goes behind the others"), ReadFogOrder(World, Names), FString(TEXT("A C")));

	A->SetVisibility(false);
	World.UpdateScene();
	TestEqual(TEXT("Hiding the fog in use hands its place to the next one"), ReadFogOrder(World, Names), FString(TEXT("C")));
	A->SetVisibility(true);
	World.UpdateScene();
	TestEqual(TEXT("A shown fog is added last"), ReadFogOrder(World, Names), FString(TEXT("C A")));

	UExponentialHeightFogComponent* D = SpawnFog(World, FVector(0.0, 0.0, 400.0));
	UTEST_NOT_NULL(TEXT("A later fog actor spawns"), D);
	Names.Add(D, TEXT("D"));
	World.UpdateScene();
	TestEqual(TEXT("A fog added after another was removed is added last"), ReadFogOrder(World, Names), FString(TEXT("C A D")));

	D->SetFogDensity(0.25f);
	A->SetWorldLocation(FVector(0.0, 0.0, 150.0));
	D->SetFogHeightFalloff(0.3f);
	C->SetFogDensity(0.35f);
	World.UpdateScene();
	TestEqual(TEXT("Fogs changed in one frame keep their places"), ReadFogOrder(World, Names), FString(TEXT("C A D")));

	D->ReregisterComponent();
	C->SetFogDensity(0.4f);
	World.UpdateScene();
	TestEqual(TEXT("A re-register keeps the fog's place when it is already last"), ReadFogOrder(World, Names), FString(TEXT("C A D")));

	// Two fogs start being rendered again over two game frames the renderer consumes together: C registered before A.
	A->SetFogDensity(0.0f);
	C->SetFogDensity(0.0f);
	World.UpdateScene();
	TestEqual(TEXT("Fogs without density are not rendered"), ReadFogOrder(World, Names), FString(TEXT("D")));
	A->SetFogDensity(0.55f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseTick(World);
	C->SetFogDensity(0.5f);
	World.UpdateScene();
	TestEqual(TEXT("Fogs back above the thresholds in one scene update go last in registration order, whatever their game frames"), ReadFogOrder(World, Names), FString(TEXT("D C A")));

	C->UnregisterComponent();
	A->UnregisterComponent();
	D->UnregisterComponent();
	World.UpdateScene();
	TestEqual(TEXT("Removing every fog empties the scene"), ReadFogs(World).Num(), 0);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogChurnTest, "AddAndRemoveChurn")
bool FExponentialHeightFogChurnTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	FFogNames Names;
	const auto Spawn = [&World, &Names](const TCHAR* Name, const double Height)
	{
		UExponentialHeightFogComponent* Fog = SpawnFog(World, FVector(0.0, 0.0, Height));
		if (Fog)
		{
			Names.Add(Fog, Name);
		}
		return Fog;
	};
	UExponentialHeightFogComponent* A = Spawn(TEXT("A"), 100.0);
	World.UpdateScene();
	UExponentialHeightFogComponent* B = Spawn(TEXT("B"), 200.0);
	World.UpdateScene();
	UExponentialHeightFogComponent* C = Spawn(TEXT("C"), 300.0);
	World.UpdateScene();
	UExponentialHeightFogComponent* D = Spawn(TEXT("D"), 400.0);
	World.UpdateScene();
	UTEST_NOT_NULL(TEXT("Fog A spawns"), A);
	UTEST_NOT_NULL(TEXT("Fog B spawns"), B);
	UTEST_NOT_NULL(TEXT("Fog C spawns"), C);
	UTEST_NOT_NULL(TEXT("Fog D spawns"), D);
	UTextureCube* Cubemap = LoadCubemap(SunsetCubemapPath);
	UTEST_NOT_NULL(TEXT("Engine sunset cubemap"), Cubemap);
	A->SetInscatteringColorCubemap(Cubemap);
	World.UpdateScene();

	World.GetWorld()->DestroyActor(A->GetOwner());
	World.GetWorld()->DestroyActor(C->GetOwner());
	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		World.UpdateScene();
	}
	UExponentialHeightFogComponent* E = Spawn(TEXT("E"), 500.0);
	UExponentialHeightFogComponent* F = Spawn(TEXT("F"), 600.0);
	World.UpdateScene();
	UTEST_NOT_NULL(TEXT("Fog E spawns"), E);
	UTEST_NOT_NULL(TEXT("Fog F spawns"), F);
	UTEST_EQUAL(TEXT("Fogs added after others were removed are in the order they were added"), ReadFogOrder(World, Names), FString(TEXT("B D E F")));
	TestEqual(TEXT("The fog in use is the first one added"), ReadFogs(World)[0].FogData[0].Height, 200.0f);
	TestFalse(TEXT("A fog added after a removed fog with a cubemap has none"), HasCubemap(ReadFogs(World)[2]));
	TestEqual(TEXT("A fog added after a removed fog with a cubemap has the luminance color"), ReadFogs(World)[2].FogColor, E->FogInscatteringLuminance);

	// Two fogs removed and two added in one frame, then the same again over two frames the renderer consumes together.
	World.GetWorld()->DestroyActor(B->GetOwner());
	World.GetWorld()->DestroyActor(D->GetOwner());
	UExponentialHeightFogComponent* G = Spawn(TEXT("G"), 700.0);
	UExponentialHeightFogComponent* H = Spawn(TEXT("H"), 800.0);
	UTEST_NOT_NULL(TEXT("Fog G spawns"), G);
	UTEST_NOT_NULL(TEXT("Fog H spawns"), H);
	World.UpdateScene();
	TestEqual(TEXT("Fogs removed and added in one frame leave the added ones in the order they were added"), ReadFogOrder(World, Names), FString(TEXT("E F G H")));

	World.GetWorld()->DestroyActor(H->GetOwner());
	World.GetWorld()->DestroyActor(E->GetOwner());
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseTick(World);
	UExponentialHeightFogComponent* I = Spawn(TEXT("I"), 900.0);
	UExponentialHeightFogComponent* J = Spawn(TEXT("J"), 1000.0);
	UTEST_NOT_NULL(TEXT("Fog I spawns"), I);
	UTEST_NOT_NULL(TEXT("Fog J spawns"), J);
	World.UpdateScene();
	TestEqual(TEXT("Fogs removed in one frame and added in the next leave the added ones in the order they were added"), ReadFogOrder(World, Names), FString(TEXT("F G I J")));
	TestEqual(TEXT("The fog in use keeps its own height"), ReadFogs(World)[0].FogData[0].Height, 600.0f);

	// Created, released, and another created over three ticks the renderer consumes together.
	UExponentialHeightFogComponent* X = Spawn(TEXT("X"), 1100.0);
	UTEST_NOT_NULL(TEXT("A short-lived fog actor spawns"), X);
	CloseTick(World);
	World.GetWorld()->DestroyActor(X->GetOwner());
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseTick(World);
	UExponentialHeightFogComponent* Y = Spawn(TEXT("Y"), 1200.0);
	UTEST_NOT_NULL(TEXT("A fog actor spawns after it"), Y);
	World.UpdateScene();
	TestEqual(TEXT("A fog created and released before the renderer sees it leaves only the fog created after it"), ReadFogOrder(World, Names), FString(TEXT("F G I J Y")));

	World.GetWorld()->DestroyActor(F->GetOwner());
	World.GetWorld()->DestroyActor(G->GetOwner());
	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		World.UpdateScene();
	}
	UExponentialHeightFogComponent* P = Spawn(TEXT("P"), 1300.0);
	UExponentialHeightFogComponent* Q = Spawn(TEXT("Q"), 1400.0);
	UTEST_NOT_NULL(TEXT("Fog P spawns"), P);
	UTEST_NOT_NULL(TEXT("Fog Q spawns"), Q);
	P->SetFogDensity(0.3f);
	World.UpdateScene();
	TestEqual(TEXT("Fogs added in one frame are in the order they were added, whatever their entity indices"), ReadFogOrder(World, Names), FString(TEXT("I J Y P Q")));

	UExponentialHeightFogComponent* R = Spawn(TEXT("R"), 1500.0);
	UExponentialHeightFogComponent* S = Spawn(TEXT("S"), 1600.0);
	UTEST_NOT_NULL(TEXT("Fog R spawns"), R);
	UTEST_NOT_NULL(TEXT("Fog S spawns"), S);
	R->SetWorldLocation(FVector(0.0, 0.0, 1550.0));
	World.UpdateScene();
	TestEqual(TEXT("A fog added and moved in the frame another is added keeps its place"), ReadFogOrder(World, Names), FString(TEXT("I J Y P Q R S")));
	TestEqual(TEXT("The fog in use keeps its own height"), ReadFogs(World)[0].FogData[0].Height, 900.0f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogWorldTeardownTest, "WorldTeardown")
bool FExponentialHeightFogWorldTeardownTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	// A fog the renderer has, and one whose add has not reached the renderer yet.
	for (const bool bUpdateSceneFirst : { true, false })
	{
		FSceneSystemTestWorld World(*this);
		UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
		UExponentialHeightFogComponent* Fog = SpawnFog(World);
		UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
		if (bUpdateSceneFirst)
		{
			World.UpdateScene();
			UTEST_EQUAL(TEXT("The fog is added"), ReadFogs(World).Num(), 1);
		}

		int32 NumFogsAfterCleanup = INDEX_NONE;
		bool bRegisteredAfterCleanup = true;
		const TWeakObjectPtr<UExponentialHeightFogComponent> WeakFog(Fog);
		const FDelegateHandle Handle = FWorldDelegates::OnPostWorldCleanup.AddLambda([&](UWorld* CleanedWorld, bool, bool)
		{
			if (CleanedWorld == World.GetWorld())
			{
				bRegisteredAfterCleanup = WeakFog.IsValid() && WeakFog->IsRegistered();
				World.UpdateScene();
				NumFogsAfterCleanup = ReadFogs(World).Num();
			}
		});
		World.Destroy();
		FWorldDelegates::OnPostWorldCleanup.Remove(Handle);

		const FString When = bUpdateSceneFirst ? TEXT("added") : TEXT("pending");
		TestFalse(FString::Printf(TEXT("World cleanup unregisters a live %s fog"), *When), bRegisteredAfterCleanup);
		TestEqual(FString::Printf(TEXT("World cleanup removes a live %s fog before the scene is released"), *When), NumFogsAfterCleanup, 0);
		TestFalse(FString::Printf(TEXT("The %s fog is collected with its world"), *When), WeakFog.IsValid());
	}
	return true;
}

// Without a renderer scene (a commandlet, -nullrhi or PIE's purged editor scene) a fog registers, updates and unregisters without reaching any scene.
UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogNoRendererSceneTest, "NoRendererScene")
bool FExponentialHeightFogNoRendererSceneTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	UWorld* World = NewObject<UWorld>(GetTransientPackage());
	World->WorldType = EWorldType::EditorPreview;
	World->InitializeNewWorld(UWorld::InitializationValues().InitializeScenes(false).CreateNavigation(false).CreateAISystem(false).ShouldSimulatePhysics(false));
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};
	UTEST_NULL(TEXT("The world has no scene"), World->Scene);

	UExponentialHeightFogComponent* Fog = NewObject<UExponentialHeightFogComponent>(World);
	Fog->RegisterComponentWithWorld(World);
	UTEST_TRUE(TEXT("The fog registers"), Fog->IsRegistered());
	Fog->SetFogDensity(0.3f);
	Fog->SetInscatteringColorCubemap(LoadCubemap(SunsetCubemapPath));
	Fog->SetWorldLocation(FVector(0.0, 0.0, 100.0));
	Fog->SetVisibility(false);
	Fog->SetVisibility(true);
	World->SendAllEndOfFrameUpdates();
	Fog->UnregisterComponent();
	TestFalse(TEXT("The fog unregisters"), Fog->IsRegistered());
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogDestroyedBeforeRenderCommandTest, "DestroyedBeforeRenderCommand")
bool FExponentialHeightFogDestroyedBeforeRenderCommandTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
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

	UExponentialHeightFogComponent* Kept = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UExponentialHeightFogComponent* Destroyed = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("The fog actors spawn: Kept"), Kept);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: Destroyed"), Destroyed);
	FFogNames Names = { { Kept, TEXT("Kept") }, { Destroyed, TEXT("Destroyed") } };
	World.UpdateScene();
	UTEST_EQUAL(TEXT("Both fogs are added"), ReadFogOrder(World, Names), FString(TEXT("Kept Destroyed")));

	// The render thread waits while the game thread queues an update, a removal and a short lived fog behind it.
	bool bTimedOut = false;
	{
		FRenderThreadGate Gate;
		Destroyed->SetFogDensity(0.4f);
		World.GetWorld()->DestroyActor(Destroyed->GetOwner());

		UExponentialHeightFogComponent* ShortLived = NewObject<UExponentialHeightFogComponent>(Kept->GetOwner());
		ShortLived->RegisterComponent();
		Names.Add(ShortLived, TEXT("ShortLived"));
		ShortLived->DestroyComponent();
		Gate.Release();
		World.UpdateScene();
		bTimedOut = Gate.TimedOut();
	}
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bTimedOut);
	TestEqual(TEXT("Fogs destroyed before their commands ran are gone; the other is kept"), ReadFogOrder(World, Names), FString(TEXT("Kept")));

	// A later fog may reuse a collected component's address or entity index.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UExponentialHeightFogComponent* Late = SpawnFog(World, FVector(0.0, 0.0, 300.0));
	UTEST_NOT_NULL(TEXT("A later fog actor spawns"), Late);
	Names.Add(Late, TEXT("Late"));
	World.UpdateScene();
	TestEqual(TEXT("A fog added after the collection joins the kept one"), ReadFogOrder(World, Names), FString(TEXT("Kept Late")));
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCreatedAndReleasedTest, "CreatedAndReleasedBeforeConsumed")
bool FExponentialHeightFogCreatedAndReleasedTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Kept = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Kept);
	World.UpdateScene();
	FFogNames Names = { { Kept, TEXT("Kept") } };

	UExponentialHeightFogComponent* SameTick = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("A second fog actor spawns"), SameTick);
	Names.Add(SameTick, TEXT("SameTick"));
	World.GetWorld()->DestroyActor(SameTick->GetOwner());
	World.UpdateScene();
	TestEqual(TEXT("A fog registered and destroyed within one tick is not in the scene"), ReadFogOrder(World, Names), FString(TEXT("Kept")));

	// Created, updated and destroyed in three ticks, all closed before one scene update consumes them.
	UExponentialHeightFogComponent* ThreeTicks = SpawnFog(World, FVector(0.0, 0.0, 300.0));
	UTEST_NOT_NULL(TEXT("A third fog actor spawns"), ThreeTicks);
	Names.Add(ThreeTicks, TEXT("ThreeTicks"));
	CloseTick(World);
	ThreeTicks->SetFogDensity(0.3f);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseTick(World);
	World.GetWorld()->DestroyActor(ThreeTicks->GetOwner());
	World.UpdateScene();
	TestEqual(TEXT("A fog created and destroyed in ticks the renderer consumes together is not in the scene"), ReadFogOrder(World, Names), FString(TEXT("Kept")));

	// Released and created again within one tick, then again in the next tick before the renderer consumes either.
	Kept->SetFogDensity(0.4f);
	Kept->ReregisterComponent();
	CloseTick(World);
	Kept->SetFogDensity(0.5f);
	Kept->ReregisterComponent();
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("Recreations the renderer consumes together leave a single fog"), ReadSingleFog(*this, World, *Kept, Info));
	TestEqual(TEXT("The last recreation wins"), Info->FogData[0].Density, 0.5f / 1000.0f, Exact);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogBeforeFirstSceneUpdateTest, "UpdatedBeforeFirstSceneUpdate")
bool FExponentialHeightFogBeforeFirstSceneUpdateTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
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

	// The render thread waits while the fog is created and updated over several closed ticks.
	UExponentialHeightFogComponent* Fog = nullptr;
	bool bTimedOut = false;
	{
		FRenderThreadGate Gate;
		Fog = SpawnFog(World, FVector(0.0, 0.0, 150.0));
		if (Fog)
		{
			CloseTick(World);
			Fog->SetFogDensity(0.35f);
			World.GetWorld()->SendAllEndOfFrameUpdates();
			CloseTick(World);
			Fog->SetWorldLocation(FVector(0.0, 0.0, 175.0));
			World.GetWorld()->SendAllEndOfFrameUpdates();
		}
		Gate.Release();
		FlushRenderingCommands();
		bTimedOut = Gate.TimedOut();
	}
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bTimedOut);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);

	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("A fog created and updated before the scene's first update is added once"), ReadSingleFog(*this, World, *Fog, Info));
	TestEqual(TEXT("It has the update of an earlier tick"), Info->FogData[0].Density, 0.35f / 1000.0f, Exact);
	TestEqual(TEXT("It has the move of the last tick"), Info->FogData[0].Height, 175.0f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogSceneCaptureTest, "ChangedAndCapturedInOneFrame")
bool FExponentialHeightFogSceneCaptureTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* Fog = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	ASceneCapture2D* CaptureActor = World.GetWorld()->SpawnActor<ASceneCapture2D>();
	UTEST_NOT_NULL(TEXT("The fog and scene capture actors spawn: Fog"), Fog);
	UTEST_NOT_NULL(TEXT("The fog and scene capture actors spawn: CaptureActor"), CaptureActor);
	USceneCaptureComponent2D* Capture = CaptureActor->GetCaptureComponent2D();
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	const TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
	RenderTarget->InitAutoFormat(64, 64);
	RenderTarget->UpdateResourceImmediate(true);
	Capture->TextureTarget = RenderTarget.Get();
	World.UpdateScene();

	// No scene update but the capture's own: the fog list is read back as the capture's render left it.
	Fog->SetFogDensity(0.45f);
	Fog->SetWorldLocation(FVector(0.0, 0.0, 250.0));
	Capture->CaptureScene();
	const TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World);
	UTEST_EQUAL(TEXT("The capture renders one fog"), Fogs.Num(), 1);
	TestEqual(TEXT("A capture in the frame of a fog update renders the update"), Fogs[0].FogData[0].Density, 0.45f / 1000.0f, Exact);
	TestEqual(TEXT("A capture in the frame of a fog move renders the move"), Fogs[0].FogData[0].Height, 250.0f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogPathTracerInvalidationTest, "PathTracedOutputInvalidation")
bool FExponentialHeightFogPathTracerInvalidationTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
#if RHI_RAYTRACING
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	uint32 Counter = ReadPathTracingInvalidationCounter(World);
	const auto ExpectRestart = [this, &World, &Counter](const TCHAR* What, const bool bExpected)
	{
		World.UpdateScene();
		const uint32 NewCounter = ReadPathTracingInvalidationCounter(World);
		TestEqual(FString::Printf(TEXT("%s %s the path traced output"), What, bExpected ? TEXT("invalidates") : TEXT("keeps")), NewCounter != Counter, bExpected);
		Counter = NewCounter;
	};

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	ExpectRestart(TEXT("Adding a fog"), true);
	ExpectRestart(TEXT("A frame without fog changes"), false);
	Fog->SetFogDensity(0.3f);
	ExpectRestart(TEXT("A setter"), true);
	Fog->SetWorldLocation(FVector(0.0, 0.0, 100.0));
	ExpectRestart(TEXT("A move"), true);
	Fog->SetFogDensity(0.0f);
	ExpectRestart(TEXT("Dropping below the density threshold"), true);
	Fog->SetFogHeightFalloff(0.5f);
	ExpectRestart(TEXT("A setter on a fog below the threshold"), false);
	Fog->SetFogDensity(0.3f);
	ExpectRestart(TEXT("Rising above the density threshold"), true);
	Fog->SetVisibility(false);
	ExpectRestart(TEXT("Hiding the fog"), true);
	Fog->SetFogDensity(0.4f);
	ExpectRestart(TEXT("A setter on a hidden fog"), false);
	Fog->SetVisibility(true);
	ExpectRestart(TEXT("Showing the fog"), true);
	Fog->SetVisibility(false);
	ExpectRestart(TEXT("Hiding the fog again"), true);
	World.GetWorld()->DestroyActor(Fog->GetOwner());
	ExpectRestart(TEXT("Destroying a hidden fog"), false);
#else
	AddInfo(TEXT("Skipped: path traced output invalidation needs ray tracing support."));
#endif
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogWorldOriginTest, "WorldOriginShift")
bool FExponentialHeightFogWorldOriginTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), A);
	World.UpdateScene();

	// B's add and A's update are pending as the origin moves; each fog must be shifted once.
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("A second fog actor spawns"), B);
	const FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") } };
	A->SetFogDensity(0.3f);
	UTEST_TRUE(TEXT("The world origin moves up"), World.GetWorld()->SetNewWorldOrigin(FIntVector(0, 0, 1000)));
	TestEqual(TEXT("The component is shifted with the origin"), A->GetComponentLocation().Z, -900.0);
	World.UpdateScene();
	TestEqual(TEXT("The update pending across the shift keeps the order"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	TArray<int32> Ids;
	TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World, &Ids);
	const FExponentialHeightFogSceneInfo* FogA = FindFog(Fogs, Ids, *A);
	const FExponentialHeightFogSceneInfo* FogB = FindFog(Fogs, Ids, *B);
	UTEST_NOT_NULL(TEXT("Both fogs are in the scene: FogA"), FogA);
	UTEST_NOT_NULL(TEXT("Both fogs are in the scene: FogB"), FogB);
	TestEqual(TEXT("A fog updated after the shift has the shifted height"), FogA->FogData[0].Height, -900.0f);
	TestEqual(TEXT("A fog updated after the shift has its update"), FogA->FogData[0].Density, 0.3f / 1000.0f, Exact);
	TestEqual(TEXT("A fog added just before the shift is shifted once"), FogB->FogData[0].Height, -800.0f);
	TestEqual(TEXT("Its second fog is shifted once"), FogB->FogData[1].Height, -800.0f + B->SecondFogData.FogHeightOffset);

	// The scene shifts the fogs in place: nothing sends them again.
	UTEST_TRUE(TEXT("The world origin moves down"), World.GetWorld()->SetNewWorldOrigin(FIntVector(0, 0, 500)));
	World.UpdateScene();
	TestEqual(TEXT("Shifting keeps the order"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	Fogs = ReadFogs(World, &Ids);
	FogA = FindFog(Fogs, Ids, *A);
	FogB = FindFog(Fogs, Ids, *B);
	UTEST_NOT_NULL(TEXT("Both fogs are still in the scene: FogA"), FogA);
	UTEST_NOT_NULL(TEXT("Both fogs are still in the scene: FogB"), FogB);
	TestEqual(TEXT("The scene shifts the fog in use"), FogA->FogData[0].Height, -400.0f);
	TestEqual(TEXT("The scene shifts the other fog"), FogB->FogData[0].Height, -300.0f);

	B->SetFogDensity(0.2f);
	World.UpdateScene();
	TestEqual(TEXT("An update after the shift keeps the order"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	Fogs = ReadFogs(World, &Ids);
	FogB = FindFog(Fogs, Ids, *B);
	UTEST_NOT_NULL(TEXT("The updated fog is in the scene"), FogB);
	TestEqual(TEXT("An update after the shift sends the component's shifted height"), FogB->FogData[0].Height, -300.0f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogWorldOriginPrecisionTest, "WorldOriginShiftFarFromOrigin")
bool FExponentialHeightFogWorldOriginPrecisionTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// 2^24 + 1 is the first height a float rounds: shifting the rounded float by 2^24 gives 0, the double gives 1.
	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 16777217.0));
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 0.0));
	UTEST_NOT_NULL(TEXT("The fog actors spawn: A"), A);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: B"), B);
	World.UpdateScene();
	UTEST_TRUE(TEXT("The world origin moves up"), World.GetWorld()->SetNewWorldOrigin(FIntVector(0, 0, 16777216)));
	World.UpdateScene();
	TArray<int32> Ids;
	TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World, &Ids);
	const FExponentialHeightFogSceneInfo* FogA = FindFog(Fogs, Ids, *A);
	UTEST_NOT_NULL(TEXT("The far fog is in the scene"), FogA);
	TestEqual(TEXT("The shifted height is exact"), FogA->FogData[0].Height, 1.0f, Exact);

	// B leaving the rendered set rebuilds every rendered fog from its stored height.
	B->SetFogDensity(0.0f);
	World.UpdateScene();
	Fogs = ReadFogs(World, &Ids);
	FogA = FindFog(Fogs, Ids, *A);
	UTEST_NOT_NULL(TEXT("The far fog is still in the scene"), FogA);
	TestEqual(TEXT("A rebuild after the shift keeps the exact height"), FogA->FogData[0].Height, 1.0f, Exact);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogPrimaryQueriesTest, "PrimaryFogQueries")
bool FExponentialHeightFogPrimaryQueriesTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	// Volumetric fog, volumetric clouds, real-time sky captures and fog screen space scattering read the fog in use only.
	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), A);
	A->bVisibleInRealTimeSkyCaptures = false;
	A->bEnableFSSS = true;
	A->SetVolumetricFog(true);
	World.UpdateScene();
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("A second fog actor spawns"), B);
	B->SetFogDensity(0.03f);
	const FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") } };
	World.UpdateScene();
	UTEST_EQUAL(TEXT("The first fog added is in use"), ReadFogOrder(World, Names), FString(TEXT("A B")));

	FPrimaryFogQueries Queries = ReadPrimaryFogQueries(World);
	TestTrue(TEXT("A fog in use that is hidden in real-time sky captures hides the scene's fog from them"), Queries.bHiddenInRealTimeSkyCaptures);
	FRenderedFogUniforms CaptureFog = RenderFogUniforms(World);
	UTEST_TRUE(TEXT("A frame renders the scene's view"), CaptureFog.bRendered);
	TestEqual(TEXT("A real-time sky capture gets no fog while the fog in use is hidden in them"), CaptureFog.CaptureParameters3.X, 0.0f, Exact);
	TestEqual(TEXT("The view itself gets the fog in use"), CaptureFog.ViewParameters3.X, A->FogDensity / 1000.0f, Exact);
	TestEqual(TEXT("The view applies the volumetric fog of the fog in use"), CaptureFog.ViewApplyVolumetricFog, 1.0f);
	TestTrue(TEXT("A fog in use with volumetric fog enables it"), Queries.bVolumetricEnabled);
	const bool bScreenSpaceScattering = Queries.bScreenSpaceScattering;
	if (!bScreenSpaceScattering)
	{
		AddInfo(TEXT("Fog screen space scattering is not supported here: only its absence is checked."));
	}

	A->SetFogDensity(0.05f);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("Updating the fog in use keeps its place"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	A->SetFogDensity(0.0f);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("A fog in use without density hands its place to the other"), ReadFogOrder(World, Names), FString(TEXT("B")));
	A->SetFogDensity(0.05f);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("A fog that gets density back goes behind the others"), ReadFogOrder(World, Names), FString(TEXT("B A")));
	Queries = ReadPrimaryFogQueries(World);
	TestFalse(TEXT("The queries follow the fog in use: visible in real-time sky captures"), Queries.bHiddenInRealTimeSkyCaptures);
	TestFalse(TEXT("The queries follow the fog in use: no volumetric fog"), Queries.bVolumetricEnabled);
	TestFalse(TEXT("The queries follow the fog in use: no screen space scattering"), Queries.bScreenSpaceScattering);
	CaptureFog = RenderFogUniforms(World);
	TestEqual(TEXT("A real-time sky capture gets the fog in use once it is visible in them"), CaptureFog.CaptureParameters3.X, B->FogDensity / 1000.0f, Exact);
	TestTrue(TEXT("A real-time sky capture gets what the view gets"), CaptureFog.CaptureParameters3 == CaptureFog.ViewParameters3);
	TestEqual(TEXT("The view applies no volumetric fog once the fog in use has none"), CaptureFog.ViewApplyVolumetricFog, 0.0f);

	B->SetVisibility(false);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("Hiding the fog in use hands its place to the other"), ReadFogOrder(World, Names), FString(TEXT("A")));
	Queries = ReadPrimaryFogQueries(World);
	TestTrue(TEXT("The queries follow the fog in use again: hidden in real-time sky captures"), Queries.bHiddenInRealTimeSkyCaptures);
	TestTrue(TEXT("The queries follow the fog in use again: volumetric fog"), Queries.bVolumetricEnabled);
	TestEqual(TEXT("The queries follow the fog in use again: screen space scattering"), Queries.bScreenSpaceScattering, bScreenSpaceScattering);
	CaptureFog = RenderFogUniforms(World);
	TestEqual(TEXT("A real-time sky capture gets no fog again"), CaptureFog.CaptureParameters3.X, 0.0f, Exact);
	TestEqual(TEXT("The view gets the fog in use again"), CaptureFog.ViewParameters3.X, A->FogDensity / 1000.0f, Exact);
	TestEqual(TEXT("The view applies volumetric fog again"), CaptureFog.ViewApplyVolumetricFog, 1.0f);

	A->SetVolumetricFogStartDistance(0.0f);
	A->SetVolumetricFogDistance(0.0f);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("The fog in use stays alone in the scene"), ReadFogOrder(World, Names), FString(TEXT("A")));
	TestFalse(TEXT("A fog in use that enables volumetric fog over no distance disables it"), ReadPrimaryFogQueries(World).bVolumetricEnabled);
	CaptureFog = RenderFogUniforms(World);
	TestEqual(TEXT("The view applies no volumetric fog over no distance"), CaptureFog.ViewApplyVolumetricFog, 0.0f);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapPerFogTest, "CubemapStaysWithItsFog")
bool FExponentialHeightFogCubemapPerFogTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UTextureCube* Cubemap = LoadCubemap(SunsetCubemapPath);
	UTEST_NOT_NULL(TEXT("Engine sunset cubemap"), Cubemap);

	// The cubemap must land on the fog it was set on, not on the fog in use.
	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	World.UpdateScene();
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("The fog actors spawn: A"), A);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: B"), B);
	B->SetInscatteringColorCubemap(Cubemap);
	World.UpdateScene();
	FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") } };
	UTEST_EQUAL(TEXT("The first fog added is in use"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	const TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World);
	TestFalse(TEXT("The fog in use, which has no cubemap, binds none"), HasCubemap(Fogs[0]));
	TestEqual(TEXT("The fog in use keeps its luminance color"), Fogs[0].FogColor, A->FogInscatteringLuminance);
	TestTrue(TEXT("The other fog keeps its own cubemap"), HasCubemap(Fogs[1]));

	World.GetWorld()->DestroyActor(A->GetOwner());
	TestTrue(TEXT("Once the first fog is gone, the other binds its own cubemap"), ReadCubemapBinding(World, *Cubemap).bBindsTextureResource);

	UExponentialHeightFogComponent* C = SpawnFog(World, FVector(0.0, 0.0, 300.0));
	UTEST_NOT_NULL(TEXT("A later fog actor spawns"), C);
	Names.Add(C, TEXT("C"));
	TestTrue(TEXT("A fog added later without a cubemap leaves the fog in use its own"), ReadCubemapBinding(World, *Cubemap).bBindsTextureResource);
	TestEqual(TEXT("The later fog is added behind the fog in use"), ReadFogOrder(World, Names), FString(TEXT("B C")));
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogUniformsTest, "FogUniforms")
bool FExponentialHeightFogUniformsTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	UTextureCube* Sunset = LoadCubemap(SunsetCubemapPath);
	UTextureCube* Daylight = LoadCubemap(DaylightCubemapPath);
	UTEST_NOT_NULL(TEXT("Engine sunset and daylight cubemaps: Sunset"), Sunset);
	UTEST_NOT_NULL(TEXT("Engine sunset and daylight cubemaps: Daylight"), Daylight);
	UTEST_TRUE(TEXT("The cubemaps have mip chains"), Sunset->GetNumMips() > 1 && Daylight->GetNumMips() > 1);
	const bool bFogColorIsInscattering = !DoesProjectSupportExpFogMatchesVolumetricFog();
	World.SpawnDirectionalLight(FRotator(-45.0, 0.0, 0.0), 1.0f);

	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), A);
	A->SetFogInscatteringColor(FLinearColor(0.1f, 0.2f, 0.3f));
	A->SetInscatteringTextureTint(FLinearColor(0.25f, 0.5f, 0.75f));
	A->SetNonDirectionalInscatteringColorDistance(1000.0f);
	A->SetFullyDirectionalInscatteringColorDistance(4000.0f);
	A->SetInscatteringColorCubemapAngle(120.0f);
	A->SetDirectionalInscatteringColor(FLinearColor(0.5f, 0.25f, 0.125f));
	A->bOverrideLightColorsWithFogInscatteringColors = true;
	A->bEnableFSSS = true;
	A->MarkRenderStateDirty();
	World.UpdateScene();
	FRenderedFogUniforms Fog = RenderFogUniforms(World);
	UTEST_TRUE(TEXT("A frame renders the scene's view"), Fog.bRendered);
	TestTrue(TEXT("Without a cubemap the fog samples the white cubemap"), Fog.ViewCubemap == GWhiteTextureCube->GetTextureRHI().GetReference());
	TestEqual(TEXT("Without a cubemap the fog disables it"), Fog.ViewParameters3.Z, 0.0f, Exact);
	TestEqual(TEXT("Without a cubemap the fog samples one mip"), Fog.ViewInscatteringTextureParameters.Z, 1.0f, Exact);
	if (bFogColorIsInscattering)
	{
		TestEqual(TEXT("Without a cubemap the fog color is the inscattering luminance"), FLinearColor(Fog.ViewColorParameter.X, Fog.ViewColorParameter.Y, Fog.ViewColorParameter.Z), FLinearColor(0.1f, 0.2f, 0.3f));
		TestFalse(TEXT("Without a cubemap volumetric fog lights with the fog's directional inscattering color"), Fog.VolumetricFogDirectionalInscatteringColor.IsNearlyZero());
	}
	TestEqual(TEXT("The fog in use enables screen space scattering"), Fog.ViewEnableFSSS, 1.0f, Exact);

	A->SetInscatteringColorCubemap(Sunset);
	World.UpdateScene();
	Fog = RenderFogUniforms(World);
	TestTrue(TEXT("The fog samples its cubemap"), Fog.ViewCubemap == GetCubemapTexture(*Sunset));
	TestEqual(TEXT("The fog enables its cubemap"), Fog.ViewParameters3.Z, 1.0f, Exact);
	TestEqual(TEXT("The fog samples its cubemap down to the cubemap's last mip"), Fog.ViewInscatteringTextureParameters.Z, float(Sunset->GetNumMips()), Exact);
	TestEqual(TEXT("The mip fades in over the inscattering distances: scale"), Fog.ViewInscatteringTextureParameters.X, 1.0f / 3000.0f);
	TestEqual(TEXT("The mip fades in over the inscattering distances: bias"), Fog.ViewInscatteringTextureParameters.Y, -1000.0f / 3000.0f);
	TestEqual(TEXT("The cubemap is rotated by the fog's angle: sine"), Fog.ViewSinCosCubemapRotation.X, FMath::Sin(FMath::DegreesToRadians(120.0f)));
	TestEqual(TEXT("The cubemap is rotated by the fog's angle: cosine"), Fog.ViewSinCosCubemapRotation.Y, FMath::Cos(FMath::DegreesToRadians(120.0f)));
	TestTrue(TEXT("A cubemap keeps volumetric fog lighting with the light's own color"), Fog.VolumetricFogDirectionalInscatteringColor.IsZero());
	if (bFogColorIsInscattering)
	{
		TestEqual(TEXT("With a cubemap the fog color is the texture tint"), FLinearColor(Fog.ViewColorParameter.X, Fog.ViewColorParameter.Y, Fog.ViewColorParameter.Z), FLinearColor(0.25f, 0.5f, 0.75f));
	}

	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("A second fog actor spawns"), B);
	B->SetInscatteringColorCubemap(Daylight);
	World.UpdateScene();
	const FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") } };
	UTEST_EQUAL(TEXT("The first fog added is in use"), ReadFogOrder(World, Names), FString(TEXT("A B")));
	Fog = RenderFogUniforms(World);
	TestTrue(TEXT("A later fog with another cubemap leaves the fog in use sampling its own"), Fog.ViewCubemap == GetCubemapTexture(*Sunset));

	World.GetWorld()->DestroyActor(A->GetOwner());
	World.UpdateScene();
	UTEST_EQUAL(TEXT("The other fog is left"), ReadFogOrder(World, Names), FString(TEXT("B")));
	Fog = RenderFogUniforms(World);
	TestTrue(TEXT("Once the first fog is gone the fog samples the other's cubemap"), Fog.ViewCubemap == GetCubemapTexture(*Daylight));
	TestEqual(TEXT("Once the first fog is gone the fog samples down to the other cubemap's last mip"), Fog.ViewInscatteringTextureParameters.Z, float(Daylight->GetNumMips()), Exact);
	TestEqual(TEXT("The other fog has no screen space scattering"), Fog.ViewEnableFSSS, 0.0f, Exact);

	B->SetInscatteringColorCubemap(nullptr);
	World.UpdateScene();
	Fog = RenderFogUniforms(World);
	TestTrue(TEXT("Clearing the cubemap samples the white cubemap again"), Fog.ViewCubemap == GWhiteTextureCube->GetTextureRHI().GetReference());
	TestEqual(TEXT("Clearing the cubemap disables it"), Fog.ViewParameters3.Z, 0.0f, Exact);
	return true;
}

#if WITH_EDITOR

namespace ExponentialHeightFogTests
{

/** A transient copy of an engine cubemap, which the test can rebuild. */
UTextureCube* DuplicateCubemap()
{
	UTextureCube* Source = LoadCubemap(SunsetCubemapPath);
	return Source ? DuplicateObject<UTextureCube>(Source, GetTransientPackage()) : nullptr;
}

/** Starts rebuilding the cubemap's platform data as a details panel edit does; nothing sends a fog using it again. False when the setting is not found. */
bool RebuildCubemap(UTextureCube& Cubemap, const TextureMipGenSettings MipGenSettings)
{
	// The setting lives in a partial struct of the texture build, which the renderer does not link: reach it through its property.
	FProperty* Property = FindFProperty<FProperty>(Cubemap.GetClass(), TEXT("MipGenSettings"));
	if (!Property || Property->GetElementSize() != sizeof(uint8))
	{
		return false;
	}
	Cubemap.PreEditChange(Property);
	*Property->ContainerPtrToValuePtr<uint8>(&Cubemap) = uint8(MipGenSettings);
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	Cubemap.PostEditChangeProperty(Event);
	return true;
}

/** Ends the frame, updates the world's current scene and reads it: UWorld::RecreateScene replaces the scene FSceneSystemTestWorld holds. */
void UpdateAndReadCurrentScene(UWorld& World, TFunctionRef<void(FScene&)> Read)
{
	World.SendAllEndOfFrameUpdates();
	FScene* Scene = World.Scene->GetRenderScene();
	ENQUEUE_SCENE_UPDATE(ExponentialHeightFogTestUpdateCurrentScene, Scene)([Scene, &Read](FRHICommandListImmediate& RHICmdList)
	{
		Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
		Read(*Scene);
	});
	FlushRenderingCommands();
}

} // namespace ExponentialHeightFogTests

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapRebuiltTest, "CubemapRebuiltAfterSend")
bool FExponentialHeightFogCubemapRebuiltTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	const TStrongObjectPtr<UTextureCube> Cubemap(DuplicateCubemap());
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap"), Cubemap.Get());
	FTextureCompilingManager::Get().FinishCompilation({ Cubemap.Get() });
	const int32 NumMips = Cubemap->GetNumMips();
	UTEST_TRUE(TEXT("The cubemap has a mip chain"), NumMips > 1);

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	Fog->SetInscatteringColorCubemap(Cubemap.Get());
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));
	FCubemapBinding Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds the cubemap"), Binding.bBindsTextureResource);
	TestEqual(TEXT("The fog uses the cubemap's mip count"), Binding.NumMips, NumMips);

	// Known gap of a game thread mip count: the first frame after the rebuild may use the old one. Rendered after the rebuild completes, it must not.
	UTEST_TRUE(TEXT("The cubemap's mip setting is found"), RebuildCubemap(*Cubemap, TMGS_NoMipmaps));
	FTextureCompilingManager::Get().FinishCompilation({ Cubemap.Get() });
	UTEST_EQUAL(TEXT("The cubemap is rebuilt without mips"), Cubemap->GetNumMips(), 1);
	Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds the rebuilt texture without being sent again"), Binding.bBindsTextureResource);
	Binding = ReadCubemapBinding(World, *Cubemap);
	TestEqual(TEXT("The fog uses the rebuilt texture's mip count without being sent again"), Binding.NumMips, 1);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapRebuiltSynchronouslyTest, "CubemapRebuiltSynchronouslyAfterSend")
bool FExponentialHeightFogCubemapRebuiltSynchronouslyTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	IConsoleVariable* AsyncCompilation = IConsoleManager::Get().FindConsoleVariable(TEXT("Editor.AsyncTextureCompilation"));
	UTEST_NOT_NULL(TEXT("The async texture compilation setting exists"), AsyncCompilation);
	const int32 PreviousAsyncCompilation = AsyncCompilation->GetInt();
	ON_SCOPE_EXIT{ AsyncCompilation->SetWithCurrentPriority(PreviousAsyncCompilation); };

	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	const TStrongObjectPtr<UTextureCube> Cubemap(DuplicateCubemap());
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap"), Cubemap.Get());
	FTextureCompilingManager::Get().FinishCompilation({ Cubemap.Get() });
	UTEST_TRUE(TEXT("The cubemap has a mip chain"), Cubemap->GetNumMips() > 1);

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	Fog->SetInscatteringColorCubemap(Cubemap.Get());
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));

	// No post compile event fires: the edit's material notification resends the fog.
	AsyncCompilation->SetWithCurrentPriority(0);
	UTEST_TRUE(TEXT("The cubemap's mip setting is found"), RebuildCubemap(*Cubemap, TMGS_NoMipmaps));
	UTEST_FALSE(TEXT("The rebuild completed synchronously"), Cubemap->IsCompiling());
	UTEST_EQUAL(TEXT("The cubemap is rebuilt without mips"), Cubemap->GetNumMips(), 1);
	const FCubemapBinding Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds the rebuilt texture"), Binding.bBindsTextureResource);
	TestEqual(TEXT("The fog uses the synchronously rebuilt texture's mip count without being sent again"), Binding.NumMips, 1);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapCompilingTest, "CubemapSentWhileCompiling")
bool FExponentialHeightFogCubemapCompilingTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	const TStrongObjectPtr<UTextureCube> Cubemap(DuplicateCubemap());
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap"), Cubemap.Get());
	UTEST_TRUE(TEXT("The cubemap's mip setting is found"), RebuildCubemap(*Cubemap, TMGS_NoMipmaps));
	FTextureCompilingManager::Get().FinishCompilation({ Cubemap.Get() });
	RebuildCubemap(*Cubemap, TMGS_FromTextureGroup);
	UTEST_TRUE(TEXT("The cubemap is compiling, behind a placeholder"), Cubemap->IsCompiling());

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	Fog->SetInscatteringColorCubemap(Cubemap.Get());
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));
	UTEST_TRUE(TEXT("The fog was sent while the cubemap compiles"), Cubemap->IsCompiling());

	FTextureCompilingManager::Get().FinishCompilation({ Cubemap.Get() });
	UTEST_TRUE(TEXT("The compiled cubemap has a mip chain"), Cubemap->GetNumMips() > 1);
	FCubemapBinding Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds the compiled texture without being sent again"), Binding.bBindsTextureResource);
	Binding = ReadCubemapBinding(World, *Cubemap);
	TestEqual(TEXT("The fog uses the compiled texture's mip count without being sent again"), Binding.NumMips, Cubemap->GetNumMips());
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapCreatedTest, "CubemapCreatedAndSentInOneFrame")
bool FExponentialHeightFogCubemapCreatedTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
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
	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	UTEST_NOT_NULL(TEXT("Engine sunset cubemap"), LoadCubemap(SunsetCubemapPath));
	World.UpdateScene();

	// The new texture creates its render thread resource behind the gate, after the fog has been sent with it.
	TStrongObjectPtr<UTextureCube> Cubemap;
	bool bTimedOut = false;
	{
		FRenderThreadGate Gate;
		Cubemap.Reset(DuplicateCubemap());
		Fog->SetInscatteringColorCubemap(Cubemap.Get());
		World.GetWorld()->SendAllEndOfFrameUpdates();
		Gate.Release();
		FlushRenderingCommands();
		bTimedOut = Gate.TimedOut();
	}
	TestFalse(TEXT("Nothing flushed the render commands while they were held back"), bTimedOut);
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap"), Cubemap.Get());

	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));
	const FCubemapBinding Binding = ReadCubemapBinding(World, *Cubemap);
	TestTrue(TEXT("The fog binds a cubemap created in the frame it was sent"), Binding.bBindsTextureResource);
	TestEqual(TEXT("The fog uses that cubemap's mip count"), Binding.NumMips, Cubemap->GetNumMips());
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapCompileListenerTest, "CubemapCompileListener")
bool FExponentialHeightFogCubemapCompileListenerTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	FTextureCompilingManager& Compiler = FTextureCompilingManager::Get();
	const auto IsListening = [&Compiler](const UExponentialHeightFogComponent& Fog) { return Compiler.OnTexturePostCompileEvent().IsBoundToObject(&Fog); };
	// Rebuilds as tooling does, without the edit notification that recreates every render state.
	const auto RebuildWithoutNotification = [](UTextureCube& Cubemap, const TextureMipGenSettings MipGenSettings)
	{
		FProperty* Property = FindFProperty<FProperty>(Cubemap.GetClass(), TEXT("MipGenSettings"));
		if (!Property || Property->GetElementSize() != sizeof(uint8))
		{
			return false;
		}
		*Property->ContainerPtrToValuePtr<uint8>(&Cubemap) = uint8(MipGenSettings);
		Cubemap.UpdateResource();
		FTextureCompilingManager::Get().FinishCompilation({ &Cubemap });
		return true;
	};

	const TStrongObjectPtr<UTextureCube> Compiled(DuplicateCubemap());
	UTEST_TRUE(TEXT("A copy of an engine cubemap"), Compiled.IsValid());
	Compiler.FinishCompilation({ Compiled.Get() });
	const int32 NumMips = Compiled->GetNumMips();
	UTEST_TRUE(TEXT("The cubemap has a mip chain"), NumMips > 1);

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	TestTrue(TEXT("Texture compile delegate additions stay on the game thread"), static_cast<const UActorComponent*>(Fog)->RequiresGameThreadEndOfFrameUpdates());
	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog is added"), ReadSingleFog(*this, World, *Fog, Info));
	TestFalse(TEXT("A fog without a cubemap does not listen to texture compiles"), IsListening(*Fog));

	Fog->SetInscatteringColorCubemap(Compiled.Get());
	UTEST_TRUE(TEXT("The fog is updated"), ReadSingleFog(*this, World, *Fog, Info));
	TestTrue(TEXT("A fog with a cubemap listens to texture compiles"), IsListening(*Fog));

	// The rebuild starts after the send and nothing resends the fog: only the listener can update the mip count.
	UTEST_TRUE(TEXT("The cubemap's mip setting is found"), RebuildWithoutNotification(*Compiled, TMGS_NoMipmaps));
	UTEST_EQUAL(TEXT("The cubemap is rebuilt without mips"), Compiled->GetNumMips(), 1);
	ReadCubemapBinding(World, *Compiled);
	FCubemapBinding Binding = ReadCubemapBinding(World, *Compiled);
	TestTrue(TEXT("The fog binds the cubemap rebuilt without notification"), Binding.bBindsTextureResource);
	TestEqual(TEXT("The fog uses the mip count of a cubemap rebuilt without notification"), Binding.NumMips, 1);
	RebuildWithoutNotification(*Compiled, TMGS_FromTextureGroup);
	UTEST_EQUAL(TEXT("The cubemap gets its mip chain back"), Compiled->GetNumMips(), NumMips);
	ReadCubemapBinding(World, *Compiled);
	TestEqual(TEXT("The fog uses the restored mip count"), ReadCubemapBinding(World, *Compiled).NumMips, NumMips);

	Fog->SetInscatteringColorCubemap(nullptr);
	UTEST_TRUE(TEXT("The fog is updated"), ReadSingleFog(*this, World, *Fog, Info));
	TestFalse(TEXT("Clearing the cubemap stops listening to texture compiles"), IsListening(*Fog));

	Fog->SetInscatteringColorCubemap(Compiled.Get());
	UTEST_TRUE(TEXT("The fog is updated"), ReadSingleFog(*this, World, *Fog, Info));
	Fog->UnregisterComponent();
	TestFalse(TEXT("An unregistered fog does not listen to texture compiles"), IsListening(*Fog));
	RebuildWithoutNotification(*Compiled, TMGS_NoMipmaps);
	TestFalse(TEXT("A compile does not bring the listener back"), IsListening(*Fog));
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogSceneRecreatedTest, "SceneRecreated")
bool FExponentialHeightFogSceneRecreatedTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("The fog actors spawn: A"), A);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: B"), B);
	World.UpdateScene();

	// As the editor does when the preview shader platform changes: the old scene is released with an update pending, a new one is made, the fogs register again.
	A->SetFogDensity(0.3f);
	{
		FGlobalComponentReregisterContext Reregister;
		World.GetWorld()->RecreateScene(false);
	}

	TArray<FExponentialHeightFogSceneInfo> Fogs;
	TArray<int32> Ids;
	UpdateAndReadCurrentScene(*World.GetWorld(), [&Fogs, &Ids](FScene& Scene)
	{
		Fogs = Scene.GetExtension<FHeightFogSceneExtension>().GetRenderedFogs();
		Ids = Scene.GetExtension<FHeightFogSceneExtension>().GetRenderedEntityIndices();
	});
	TestEqual(TEXT("The new scene has each fog once"), Fogs.Num(), 2);
	const FExponentialHeightFogSceneInfo* FogA = FindFog(Fogs, Ids, *A);
	const FExponentialHeightFogSceneInfo* FogB = FindFog(Fogs, Ids, *B);
	UTEST_NOT_NULL(TEXT("Both fogs reach the new scene: FogA"), FogA);
	UTEST_NOT_NULL(TEXT("Both fogs reach the new scene: FogB"), FogB);
	TestEqual(TEXT("The update pending as the scene was replaced reaches the new scene"), FogA->FogData[0].Density, 0.3f / 1000.0f, Exact);
	TestEqual(TEXT("The other fog keeps its height in the new scene"), FogB->FogData[0].Height, 200.0f);

	UExponentialHeightFogComponent* First = Ids[0] == GetFogId(*A) ? A : B;
	First->SetFogDensity(0.2f);
	UpdateAndReadCurrentScene(*World.GetWorld(), [&Fogs, &Ids](FScene& Scene)
	{
		Fogs = Scene.GetExtension<FHeightFogSceneExtension>().GetRenderedFogs();
		Ids = Scene.GetExtension<FHeightFogSceneExtension>().GetRenderedEntityIndices();
	});
	UTEST_EQUAL(TEXT("The new scene keeps both fogs after an update"), Fogs.Num(), 2);
	TestEqual(TEXT("An update in the new scene keeps the fog's place"), Ids[0], GetFogId(*First));
	TestEqual(TEXT("An update in the new scene reaches it"), Fogs[0].FogData[0].Density, 0.2f / 1000.0f, Exact);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogEditorPropertyChangeTest, "EditorPropertyChange")
bool FExponentialHeightFogEditorPropertyChangeTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UExponentialHeightFogComponent* A = SpawnFog(World, FVector(0.0, 0.0, 100.0));
	World.UpdateScene();
	UExponentialHeightFogComponent* B = SpawnFog(World, FVector(0.0, 0.0, 200.0));
	UTEST_NOT_NULL(TEXT("The fog actors spawn: A"), A);
	UTEST_NOT_NULL(TEXT("The fog actors spawn: B"), B);
	const FFogNames Names = { { A, TEXT("A") }, { B, TEXT("B") } };
	World.UpdateScene();
	UTEST_EQUAL(TEXT("Both fogs are added"), ReadFogOrder(World, Names), FString(TEXT("A B")));

	// A details panel edit: the component is unregistered from PreEditChange to PostEditChangeProperty, which clamps the edited value.
	FProperty* Property = FindFProperty<FProperty>(UExponentialHeightFogComponent::StaticClass(), GET_MEMBER_NAME_CHECKED(UExponentialHeightFogComponent, FogDensity));
	UTEST_NOT_NULL(TEXT("The fog density property"), Property);
	A->PreEditChange(Property);
	World.UpdateScene();
	TestEqual(TEXT("A fog being edited is out of the scene"), ReadFogOrder(World, Names), FString(TEXT("B")));
	A->FogDensity = 20.0f;
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	A->PostEditChangeProperty(Event);
	World.UpdateScene();
	TestEqual(TEXT("An edited fog is added back last"), ReadFogOrder(World, Names), FString(TEXT("B A")));
	TArray<int32> Ids;
	const TArray<FExponentialHeightFogSceneInfo> Fogs = ReadFogs(World, &Ids);
	const FExponentialHeightFogSceneInfo* FogA = FindFog(Fogs, Ids, *A);
	UTEST_NOT_NULL(TEXT("The edited fog is in the scene"), FogA);
	TestEqual(TEXT("The edited fog has the clamped value"), FogA->FogData[0].Density, 10.0f / 1000.0f, Exact);
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogCubemapCollectedTest, "CubemapCollectedBeforeChangeConsumed")
bool FExponentialHeightFogCubemapCollectedTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());

	UTextureCube* Cubemap = DuplicateCubemap();
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap"), Cubemap);
	FTextureCompilingManager::Get().FinishCompilation({ Cubemap });
	UTEST_TRUE(TEXT("The cubemap has a mip chain"), Cubemap->GetNumMips() > 1);
	const TWeakObjectPtr<UTextureCube> WeakCubemap(Cubemap);

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	Fog->SetInscatteringColorCubemap(Cubemap);
	UTEST_TRUE(TEXT("The fog binds the cubemap"), ReadCubemapBinding(World, *Cubemap).bBindsTextureResource);

	// The fog lets go of the cubemap and sends the change, which unpins it; the cubemap is collected before the renderer consumes the change.
	Fog->SetInscatteringColorCubemap(nullptr);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	Cubemap->ClearFlags(RF_Standalone);
	Cubemap = nullptr;
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE(TEXT("The cubemap is collected"), WeakCubemap.IsValid());

	TOptional<FExponentialHeightFogSceneInfo> Info;
	UTEST_TRUE(TEXT("The fog stays in the scene"), ReadSingleFog(*this, World, *Fog, Info));
	TestFalse(TEXT("The fog no longer has a cubemap"), HasCubemap(*Info));
	TestEqual(TEXT("Without the cubemap the fog color is the inscattering luminance"), Info->FogColor, Fog->FogInscatteringLuminance);
	const FRenderedFogUniforms Rendered = RenderFogUniforms(World);
	TestTrue(TEXT("A frame after the collection samples the white cubemap"), Rendered.ViewCubemap == GWhiteTextureCube->GetTextureRHI().GetReference());

	// The renderer consumes a tick sending a cubemap after the cubemap is collected: a later tick replaced it.
	UTextureCube* Retained = DuplicateCubemap();
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap to retain"), Retained);
	const TWeakObjectPtr<UTextureCube> WeakRetained(Retained);
	const TStrongObjectPtr<UTextureCube> Replacement(DuplicateCubemap());
	UTEST_NOT_NULL(TEXT("A copy of an engine cubemap to replace it"), Replacement.Get());
	FTextureCompilingManager::Get().FinishCompilation({ Retained, Replacement.Get() });
	Fog->SetInscatteringColorCubemap(Retained);
	World.GetWorld()->SendAllEndOfFrameUpdates();
	CloseTick(World);
	Fog->SetInscatteringColorCubemap(Replacement.Get());
	World.GetWorld()->SendAllEndOfFrameUpdates();
	Retained->ClearFlags(RF_Standalone);
	Retained = nullptr;
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE(TEXT("The retained tick's cubemap is collected"), WeakRetained.IsValid());
	TestTrue(TEXT("The fog binds the replacement"), ReadCubemapBinding(World, *Replacement).bBindsTextureResource);
	return true;
}

#endif // WITH_EDITOR

namespace ExponentialHeightFogTests
{

struct FCaptureConfiguration
{
	const TCHAR* Name;
	/** Null for the control, which has no fog. */
	TFunction<void(UExponentialHeightFogComponent&)> Configure;
	TFunction<void(UExponentialHeightFogComponent&)> UpdateAfterAdd;
	/** A second fog, added once the configured one is in the scene. */
	TFunction<void(UExponentialHeightFogComponent&)> ConfigureLaterFog;
	/** The configuration this one must render as, instead of differing from the default fog. */
	const TCHAR* RendersAs = nullptr;
	/** The same scene with one fog input changed, which this configuration must differ from. */
	const TCHAR* DiffersFrom = nullptr;
};

/** A floor to the horizon, cubes at growing distance and a sun ahead of the camera, so fog density, falloff and inscattering all show. */
void SpawnCaptureScene(FSceneSystemTestWorld& World)
{
	World.SpawnFloor(200000.0);
	for (int32 Index = 0; Index < 6; ++Index)
	{
		World.SpawnCube(FVector(1000.0 * FMath::Pow(2.0, double(Index)), (Index % 2) != 0 ? 1000.0 : -1000.0, 300.0), 600.0);
	}
	World.SpawnDirectionalLight(FRotator(-35.0, 180.0, 0.0), 10.0f);
}

FFrameCaptureSettings GetCaptureSettings()
{
	FFrameCaptureSettings Settings;
	Settings.ViewLocation = FVector(-500.0, 0.0, 1500.0);
	Settings.ViewRotation = FRotator(-10.0, 0.0, 0.0);
	Settings.HorizontalFOV = 60.0f;
	Settings.Exposure = 0.6f;
	return Settings;
}

FCapturedFrame CaptureFrame(const FSceneSystemTestWorld& World, const FFrameCaptureSettings& Settings)
{
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(TEXT("r.VolumetricFog.TemporalReprojection"), 0);
	Capture.PinCVar(TEXT("r.VolumetricFog.Jitter"), 0);
	return Capture.Capture();
}

void ConfigureDenseFog(UExponentialHeightFogComponent& Fog)
{
	Fog.SetFogDensity(0.2f);
	Fog.SetFogInscatteringColor(FLinearColor(0.8f, 0.3f, 0.1f));
}

/** Each call builds its own world. */
FCapturedFrame CaptureConfiguration(FAutomationTestBase& Test, const FCaptureConfiguration& Configuration)
{
	FSceneSystemTestWorld World(Test);
	if (!World.IsValid())
	{
		return FCapturedFrame();
	}
	SpawnCaptureScene(World);
	if (Configuration.Configure)
	{
		UExponentialHeightFogComponent* Fog = SpawnFog(World);
		if (!Test.TestNotNull(TEXT("The fog actor spawns"), Fog))
		{
			return FCapturedFrame();
		}
		Configuration.Configure(*Fog);
		if (Configuration.UpdateAfterAdd)
		{
			World.UpdateScene();
			Configuration.UpdateAfterAdd(*Fog);
		}
		if (Configuration.ConfigureLaterFog)
		{
			World.UpdateScene();
			UExponentialHeightFogComponent* LaterFog = SpawnFog(World);
			if (!Test.TestNotNull(TEXT("The later fog actor spawns"), LaterFog))
			{
				return FCapturedFrame();
			}
			Configuration.ConfigureLaterFog(*LaterFog);
		}
	}
	return CaptureFrame(World, GetCaptureSettings());
}

/** Screen space scattering renders the fog through its own composition pass, which picks its cubemap permutation separately. */
void ConfigureScreenSpaceScatteringCubemap(UExponentialHeightFogComponent& Fog, const TCHAR* CubemapPath)
{
	Fog.SetInscatteringColorCubemap(LoadCubemap(CubemapPath));
	Fog.SetNonDirectionalInscatteringColorDistance(500.0f);
	Fog.SetInscatteringTextureTint(FLinearColor(1.5f, 1.5f, 1.5f));
	Fog.bEnableFSSS = true;
	Fog.MarkRenderStateDirty();
}

bool HasMeanDifference(const FFrameDifference& Difference, const float MinMeanDifference)
{
	return FMath::Max3(Difference.Mean.R, Difference.Mean.G, Difference.Mean.B) >= MinMeanDifference;
}

} // namespace ExponentialHeightFogTests

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogReflectionCaptureTest, "ReflectionCaptureVisibility")
bool FExponentialHeightFogReflectionCaptureTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	SpawnCaptureScene(World);
	const FFrameCaptureSettings ViewSettings = GetCaptureSettings();
	FFrameCaptureSettings ReflectionCaptureSettings = ViewSettings;
	ReflectionCaptureSettings.bReflectionCapture = true;

	const FCapturedFrame ViewWithoutFog = CaptureFrame(World, ViewSettings);
	const FCapturedFrame ReflectionCaptureWithoutFog = CaptureFrame(World, ReflectionCaptureSettings);
	FFrameDifference Noise;
	UTEST_TRUE(TEXT("Two reflection captures without fog compare"), CompareFrames(*this, CaptureFrame(World, ReflectionCaptureSettings), ReflectionCaptureWithoutFog, Noise));

	UExponentialHeightFogComponent* Fog = SpawnFog(World);
	UTEST_NOT_NULL(TEXT("The fog actor spawns"), Fog);
	ConfigureDenseFog(*Fog);
	Fog->bVisibleInReflectionCaptures = false;
	Fog->MarkRenderStateDirty();
	World.UpdateScene();
	FFrameDifference Difference;
	if (CompareFrames(*this, CaptureFrame(World, ViewSettings), ViewWithoutFog, Difference))
	{
		TestTrue(FString::Printf(TEXT("The view renders a fog hidden in reflection captures (%s from no fog)"), *Difference.ToString()), HasMeanDifference(Difference, 1.0f));
	}
	if (CompareFrames(*this, CaptureFrame(World, ReflectionCaptureSettings), ReflectionCaptureWithoutFog, Difference))
	{
		TestTrue(FString::Printf(TEXT("A reflection capture renders no fog hidden in reflection captures (%s from no fog, noise %s)"), *Difference.ToString(), *Noise.ToString()), Difference.IsWithin(Noise));
	}

	Fog->bVisibleInReflectionCaptures = true;
	Fog->MarkRenderStateDirty();
	World.UpdateScene();
	if (CompareFrames(*this, CaptureFrame(World, ReflectionCaptureSettings), ReflectionCaptureWithoutFog, Difference))
	{
		TestTrue(FString::Printf(TEXT("A reflection capture renders a fog visible in reflection captures (%s from no fog)"), *Difference.ToString()), HasMeanDifference(Difference, 1.0f));
	}
	return true;
}

UE_IMPLEMENT_HEIGHT_FOG_SCENE_TEST(FExponentialHeightFogRealTimeSkyCaptureTest, "RealTimeSkyCaptureVisibility")
bool FExponentialHeightFogRealTimeSkyCaptureTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	// The real-time sky light capture draws the fog in use into the sky cubemap, whose irradiance lights the scene.
	enum class ECapturedFog : uint8 { None, Hidden, Visible };
	const auto CaptureSkyIrradiance = [this](const ECapturedFog CapturedFog)
	{
		using namespace UE::Renderer::Private::SkyLightTests;
		const FSkyLightCVarScope CVars;
		FSkyLightTestWorld World(*this);
		TArray<FVector4f> Irradiance;
		if (!World.IsValid())
		{
			return Irradiance;
		}
		World.SpawnSky();
		World.SpawnRealTimeLight();
		if (CapturedFog != ECapturedFog::None)
		{
			AExponentialHeightFog* Actor = World.GetWorld()->SpawnActor<AExponentialHeightFog>(FVector::ZeroVector, FRotator::ZeroRotator);
			if (!TestNotNull(TEXT("The fog actor spawns"), Actor))
			{
				return Irradiance;
			}
			UExponentialHeightFogComponent* Fog = Actor->GetComponent();
			ConfigureDenseFog(*Fog);
			Fog->bVisibleInRealTimeSkyCaptures = CapturedFog == ECapturedFog::Visible;
			Fog->MarkRenderStateDirty();
		}
#if WITH_EDITOR
		FAssetCompilingManager::Get().FinishAllCompilation();
#endif
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->FinishAllCompilation();
		}
		World.RenderFrame();

		int32 NumFogs = INDEX_NONE;
		FScene* Scene = World.GetWorld()->Scene->GetRenderScene();
		ENQUEUE_RENDER_COMMAND(ExponentialHeightFogTestReadFogs)([Scene, &NumFogs](FRHICommandListImmediate&)
		{
			NumFogs = Scene->GetExtension<FHeightFogSceneExtension>().GetRenderedFogs().Num();
		});
		FlushRenderingCommands();
		TestEqual(TEXT("The frame renders with the scene's fog"), NumFogs, CapturedFog == ECapturedFog::None ? 0 : 1);
		return World.ReadSkyIrradianceBuffer();
	};
	const auto SumAbsDifference = [](const TArray<FVector4f>& A, const TArray<FVector4f>& B)
	{
		float Sum = 0.0f;
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			const FVector4f Difference = A[Index] - (B.IsEmpty() ? FVector4f::Zero() : B[Index]);
			Sum += FMath::Abs(Difference.X) + FMath::Abs(Difference.Y) + FMath::Abs(Difference.Z) + FMath::Abs(Difference.W);
		}
		return Sum;
	};

	const TArray<FVector4f> WithoutFog = CaptureSkyIrradiance(ECapturedFog::None);
	const TArray<FVector4f> WithoutFogAgain = CaptureSkyIrradiance(ECapturedFog::None);
	const TArray<FVector4f> HiddenFog = CaptureSkyIrradiance(ECapturedFog::Hidden);
	const TArray<FVector4f> VisibleFog = CaptureSkyIrradiance(ECapturedFog::Visible);
	UTEST_TRUE(TEXT("Each capture gives the sky irradiance"), WithoutFog.Num() > 0 && WithoutFogAgain.Num() == WithoutFog.Num() && HiddenFog.Num() == WithoutFog.Num() && VisibleFog.Num() == WithoutFog.Num());
	const float Magnitude = SumAbsDifference(WithoutFog, {});
	const float Noise = SumAbsDifference(WithoutFogAgain, WithoutFog);
	const float HiddenDifference = SumAbsDifference(HiddenFog, WithoutFog);
	const float VisibleDifference = SumAbsDifference(VisibleFog, WithoutFog);
	AddInfo(FString::Printf(TEXT("Sky irradiance: magnitude %g, noise %g, hidden fog %g and visible fog %g from no fog"), Magnitude, Noise, HiddenDifference, VisibleDifference));
	UTEST_TRUE(TEXT("The sky lights the scene"), Magnitude > 0.0f);
	TestTrue(TEXT("A real-time sky capture draws no fog hidden in real-time sky captures"), HiddenDifference <= Noise + 1.e-4f * Magnitude);
	TestTrue(TEXT("A real-time sky capture draws a fog visible in real-time sky captures"), VisibleDifference >= Noise + 1.e-2f * Magnitude);
	return true;
}

// Saves every configuration's frame; run with -FrameCaptureReference=<dir of an earlier run> to compare against it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FExponentialHeightFogFrameCaptureTest, UE_HEIGHT_FOG_TEST_ROOT ".FrameCapture", ExponentialHeightFogTests::TestFlags)
bool FExponentialHeightFogFrameCaptureTest::RunTest(const FString& Parameters)
{
	using namespace ExponentialHeightFogTests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}

	TArray<FCaptureConfiguration> Configurations =
	{
		{ TEXT("FogOff"), nullptr },
		{ TEXT("Default"), [](UExponentialHeightFogComponent&) {} },
		{ TEXT("SecondFogData"), [](UExponentialHeightFogComponent& Fog)
			{
				FExponentialHeightFogData SecondFogData;
				SecondFogData.FogDensity = 0.2f;
				SecondFogData.FogHeightFalloff = 0.05f;
				SecondFogData.FogHeightOffset = 200.0f;
				Fog.SetSecondFogData(SecondFogData);
			} },
		{ TEXT("DirectionalInscattering"), [](UExponentialHeightFogComponent& Fog)
			{
				Fog.SetDirectionalInscatteringColor(FLinearColor(0.5f, 0.3f, 0.1f));
				Fog.SetDirectionalInscatteringExponent(2.0f);
				Fog.SetDirectionalInscatteringStartDistance(1000.0f);
			} },
		{ TEXT("VolumetricFog"), [](UExponentialHeightFogComponent& Fog)
			{
				Fog.SetVolumetricFog(true);
			} },
		{ TEXT("InscatteringCubemap"), [](UExponentialHeightFogComponent& Fog)
			{
				Fog.SetInscatteringColorCubemap(LoadCubemap(SunsetCubemapPath));
				Fog.SetInscatteringColorCubemapAngle(120.0f);
				Fog.SetNonDirectionalInscatteringColorDistance(500.0f);
				Fog.SetInscatteringTextureTint(FLinearColor(1.5f, 1.5f, 1.5f));
			} },
		{ TEXT("InscatteringCubemapOther"), [](UExponentialHeightFogComponent& Fog)
			{
				Fog.SetInscatteringColorCubemap(LoadCubemap(DaylightCubemapPath));
				Fog.SetInscatteringColorCubemapAngle(120.0f);
				Fog.SetNonDirectionalInscatteringColorDistance(500.0f);
				Fog.SetInscatteringTextureTint(FLinearColor(1.5f, 1.5f, 1.5f));
			}, nullptr, nullptr, nullptr, TEXT("InscatteringCubemap") },
		{ TEXT("ScreenSpaceScatteringCubemap"), [](UExponentialHeightFogComponent& Fog)
			{
				ConfigureScreenSpaceScatteringCubemap(Fog, SunsetCubemapPath);
			} },
		{ TEXT("ScreenSpaceScatteringCubemapOther"), [](UExponentialHeightFogComponent& Fog)
			{
				ConfigureScreenSpaceScatteringCubemap(Fog, DaylightCubemapPath);
			}, nullptr, nullptr, nullptr, TEXT("ScreenSpaceScatteringCubemap") },
		{ TEXT("MovedAndChanged"), [](UExponentialHeightFogComponent&) {}, [](UExponentialHeightFogComponent& Fog)
			{
				Fog.SetWorldLocation(FVector(0.0, 0.0, 4000.0));
				Fog.SetFogDensity(0.05f);
			} },
		{ TEXT("Dense"), ConfigureDenseFog },
		{ TEXT("DenseThenDefault"), ConfigureDenseFog, nullptr, [](UExponentialHeightFogComponent&) {}, TEXT("Dense") },
		{ TEXT("DefaultThenDense"), [](UExponentialHeightFogComponent&) {}, nullptr, ConfigureDenseFog, TEXT("Default") },
	};
#if WITH_EDITOR
	// Up close the fog samples the cubemap's last mip, so a copy of the cubemap without mips looks sharper.
	const TStrongObjectPtr<UTextureCube> OneMipCubemap(DuplicateCubemap());
	if (TestNotNull(TEXT("A copy of an engine cubemap"), OneMipCubemap.Get()) && TestTrue(TEXT("The cubemap's mip setting is found"), RebuildCubemap(*OneMipCubemap, TMGS_NoMipmaps)))
	{
		FTextureCompilingManager::Get().FinishCompilation({ OneMipCubemap.Get() });
		TestEqual(TEXT("The copy is rebuilt without mips"), OneMipCubemap->GetNumMips(), 1);
		const auto ConfigureMipFade = [](UExponentialHeightFogComponent& Fog, UTextureCube* Cubemap)
		{
			Fog.SetFogDensity(0.2f);
			Fog.SetInscatteringColorCubemap(Cubemap);
			Fog.SetNonDirectionalInscatteringColorDistance(0.0f);
			Fog.SetFullyDirectionalInscatteringColorDistance(1000000.0f);
			Fog.SetInscatteringTextureTint(FLinearColor(1.5f, 1.5f, 1.5f));
		};
		Configurations.Add({ TEXT("InscatteringCubemapMips"), [ConfigureMipFade](UExponentialHeightFogComponent& Fog)
			{
				ConfigureMipFade(Fog, LoadCubemap(SunsetCubemapPath));
			} });
		Configurations.Add({ TEXT("InscatteringCubemapOneMip"), [ConfigureMipFade, Cubemap = OneMipCubemap.Get()](UExponentialHeightFogComponent& Fog)
			{
				ConfigureMipFade(Fog, Cubemap);
			}, nullptr, nullptr, nullptr, TEXT("InscatteringCubemapMips") });
	}
#endif
	const auto FindConfiguration = [this, &Configurations](const FCaptureConfiguration& Configuration, const TCHAR* Name)
	{
		const int32 Index = Configurations.IndexOfByPredicate([Name](const FCaptureConfiguration& Other) { return FCString::Strcmp(Other.Name, Name) == 0; });
		TestTrue(FString::Printf(TEXT("%s is compared with a configuration of the test, %s"), Configuration.Name, Name), Index != INDEX_NONE);
		return Index;
	};

	FFrameCaptureSession Session(*this, TEXT("ExponentialHeightFog"));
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

	// A capture that silently renders no fog matches the control, and a fog setting the renderer drops matches the default fog.
	constexpr float MinMeanDifference = 1.0f;
	for (int32 Index = 1; Index < Configurations.Num(); ++Index)
	{
		FFrameDifference Difference;
		if (CompareFrames(*this, FirstTakes[Index], FirstTakes[0], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[0].Name, Difference, MinMeanDifference);
		}
		if (Index > 1 && !Configurations[Index].RendersAs && CompareFrames(*this, FirstTakes[Index], FirstTakes[1], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, Configurations[1].Name, Difference, MinMeanDifference);
		}
	}

	// With two fogs the renderer draws only the fog in use.
	for (int32 Index = 0; Index < Configurations.Num(); ++Index)
	{
		const TCHAR* RendersAs = Configurations[Index].RendersAs;
		const int32 SingleFogIndex = RendersAs ? FindConfiguration(Configurations[Index], RendersAs) : INDEX_NONE;
		FFrameDifference Difference;
		if (SingleFogIndex != INDEX_NONE && CompareFrames(*this, FirstTakes[Index], FirstTakes[SingleFogIndex], Difference))
		{
			Session.ExpectWithinNoise(FString::Printf(TEXT("%s_A"), Configurations[Index].Name), FString::Printf(TEXT("%s_A"), RendersAs), Difference);
		}
	}

	// A wrong input, such as another texture or mip count, matches the same scene with that input changed.
	for (int32 Index = 0; Index < Configurations.Num(); ++Index)
	{
		const TCHAR* DiffersFrom = Configurations[Index].DiffersFrom;
		const int32 OtherIndex = DiffersFrom ? FindConfiguration(Configurations[Index], DiffersFrom) : INDEX_NONE;
		FFrameDifference Difference;
		if (OtherIndex != INDEX_NONE && CompareFrames(*this, FirstTakes[Index], FirstTakes[OtherIndex], Difference))
		{
			Session.ExpectDifferent(Configurations[Index].Name, DiffersFrom, Difference, MinMeanDifference);
		}
	}

	for (int32 Index = 0; Index < Configurations.Num(); ++Index)
	{
		Session.CompareWithReference(Configurations[Index].Name, FirstTakes[Index]);
	}
	Session.Finish();
	return true;
}

#undef UE_HEIGHT_FOG_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
