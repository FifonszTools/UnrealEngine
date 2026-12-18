// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentRecreateRenderStateContext.h"
#include "Components/DirectionalLightComponent.h"
#include "Lights/DirectionalLightSceneProxy.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Engine/MapBuildDataRegistry.h"
#include "Engine/PointLight.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "LightFunctionAtlas.h"
#include "LightSceneInfo.h"
#include "Lights/LightSceneProxy.h"
#include "Lights/LocalLightSceneProxy.h"
#include "Lights/RectLightSceneProxy.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "RHI.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "Shadows/ShadowSceneExtension.h"
#include "ShadowDepthCaptureView.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_LIGHT_STATE_STREAM_TEST_ROOT "System.Renderer.Lights.StateStream"

// End-to-end coverage of component lights on the light state stream: the component publishes on the game thread,
// a scene update consumes the stream on the render thread (FLightSceneExtension), and the tests read the renderer's state back.
// The world is never rendered, so each step closes the producer tick and runs the scene update itself.
namespace LightStateStreamTests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

/** An editor preview world with a renderer scene: not a game world, so editor-only light paths (invisible stationary lights) apply. */
struct FLightWorld
{
	/** False, after reporting or skipping, when the world cannot carry stream lights. */
	bool Initialize(FAutomationTestBase& Test)
	{
		if (!GIsRHIInitialized || !GDynamicRHI || GUsingNullRHI || !FApp::CanEverRender())
		{
			Test.AddInfo(TEXT("Skipped: the light state stream needs rendering and a non-null RHI."));
			return false;
		}

		World.Reset(NewObject<UWorld>(GetTransientPackage(), NAME_None, RF_Transient));
		World->WorldType = EWorldType::EditorPreview;
		World->InitializeNewWorld(UWorld::InitializationValues()
			.AllowAudioPlayback(false)
			.CreatePhysicsScene(false)
			.CreateNavigation(false)
			.CreateAISystem(false)
			.ShouldSimulatePhysics(false)
			.CreateFXSystem(false)
			.SetTransactional(false));

		Scene = World->Scene ? World->Scene->GetRenderScene() : nullptr;
		if (!Scene)
		{
			Test.AddError(TEXT("The test world has no renderer scene"));
			return false;
		}
		if (!UE::StateStream::GetGameProducer(World.Get()))
		{
			Test.AddInfo(TEXT("Skipped: the test world has no state stream."));
			return false;
		}
		return true;
	}

	~FLightWorld()
	{
		// A test that stopped early leaves its lights registered, which the scene's release flags.
		for (const TWeakObjectPtr<ULightComponent>& Light : Lights)
		{
			if (Light.IsValid() && Light->IsRegistered())
			{
				Light->UnregisterComponent();
			}
		}
		if (World)
		{
			World->CleanupWorld();
			if (World->Scene)
			{
				World->Scene->Release();
				World->Scene = nullptr;
			}
			FlushRenderingCommands();
		}
	}

	/** The end of a game frame and its scene update: deferred render updates are sent, the producer tick closes, the renderer consumes it. */
	void UpdateScene()
	{
		World->SendAllEndOfFrameUpdates();

		UE::RenderCommandPipe::FSyncScope SyncScope;
		FScene* SceneToUpdate = Scene;
		ENQUEUE_SCENE_UPDATE(LightStateStreamTestUpdate, World->Scene)([SceneToUpdate](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
			SceneToUpdate->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
			GraphBuilder.Execute();
		});
		FlushRenderingCommands();
	}

	/** Outer is the light's owner: a light without one never has static shadowing (ULightComponentBase::HasStaticShadowing). */
	template<typename TLightComponent>
	TLightComponent* NewLight(const EComponentMobility::Type Mobility, UObject* Outer = nullptr)
	{
		TLightComponent* Light = NewObject<TLightComponent>(Outer ? Outer : World.Get(), NAME_None, RF_Transient);
		Lights.Add(Light);
		Light->SetMobility(Mobility);
		// Shadow casting lights rebuild on a radius change instead of updating in place.
		Light->SetCastShadows(false);
		return Light;
	}

	/** The light the renderer has added for the component, or null, looked up on the render thread after the commands queued so far. */
	FLightSceneInfo* FindLightSceneInfo(const ULightComponent& Light) const
	{
		FLightSceneInfo* LightSceneInfo = nullptr;
		ENQUEUE_RENDER_COMMAND(FindLightSceneInfo)([&LightSceneInfo, RenderScene = Scene, LightComponentId = Light.GetLightComponentId()](FRHICommandListImmediate&)
		{
			LightSceneInfo = UE::Renderer::Tests::FindLightSceneInfo(*RenderScene, LightComponentId);
		});
		FlushRenderingCommands();
		return LightSceneInfo;
	}

	FLightSceneProxy* FindProxy(const ULightComponent& Light) const
	{
		const FLightSceneInfo* LightSceneInfo = FindLightSceneInfo(Light);
		return LightSceneInfo ? LightSceneInfo->Proxy : nullptr;
	}

	/** True when the renderer has added the light: it has a scene info with a light id whose compact data and proxy point back at it. */
	bool IsLightAdded(const ULightComponent& Light) const
	{
		const FLightSceneInfo* LightSceneInfo = FindLightSceneInfo(Light);
		return LightSceneInfo && LightSceneInfo->Id.IsValid() && LightSceneInfo->bVisible && LightSceneInfo->Proxy->GetLightSceneInfo() == LightSceneInfo
			&& Scene->LightSceneData.LightSceneInfoCompact[LightSceneInfo->Id].LightSceneInfo == LightSceneInfo;
	}

	SceneData::FLightId GetLightId(const ULightComponent& Light) const
	{
		const FLightSceneInfo* LightSceneInfo = FindLightSceneInfo(Light);
		return LightSceneInfo ? LightSceneInfo->Id : SceneData::FLightId();
	}

	TStrongObjectPtr<UWorld> World;
	FScene* Scene = nullptr;
	TArray<TWeakObjectPtr<ULightComponent>> Lights;
};

} // namespace LightStateStreamTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamComponentLifecycleTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".ComponentLifecycle", LightStateStreamTests::TestFlags)
bool FLightStateStreamComponentLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UPointLightComponent* Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Light->SetWorldLocation(FVector(10.0, 20.0, 30.0));
	Light->RegisterComponentWithWorld(LightWorld.World.Get());

	UTEST_TRUE(TEXT("Registering creates the light's entity"), Light->GetStateStreamHandle().IsHandleValid());
	TestFalse(TEXT("Nothing is added before the renderer consumes the entity"), LightWorld.IsLightAdded(*Light));
	TestTrue(TEXT("The scene counts the light as it registers"), LightWorld.Scene->HasAnyLights());

	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Light));
	TestTrue(TEXT("The scene counts it"), LightWorld.Scene->HasAnyLights());
	FLightSceneProxy* Proxy = LightWorld.FindProxy(*Light);
	UTEST_NOT_NULL(TEXT("The light has a proxy"), Proxy);
	TestTrue(TEXT("The light is added at its transform"), FVector(Proxy->GetPosition()).Equals(FVector(10.0, 20.0, 30.0)));
	TestTrue(TEXT("The light is added with its colour"), Proxy->GetColor().Equals(Light->GetColoredLightBrightness()));

	Light->SetWorldLocation(FVector(100.0, 200.0, 300.0));
	Light->SetIntensity(1234.0f);
	Light->SetAttenuationRadius(777.0f);
	LightWorld.UpdateScene();
	UTEST_EQUAL(TEXT("The light keeps its proxy through in-place updates"), LightWorld.FindProxy(*Light), Proxy);
	TestTrue(TEXT("A move reaches the proxy"), FVector(Proxy->GetPosition()).Equals(FVector(100.0, 200.0, 300.0)));
	TestTrue(TEXT("An intensity change reaches the proxy"), Proxy->GetColor().Equals(Light->GetColoredLightBrightness()));
	TestEqual(TEXT("A radius change reaches the proxy"), Proxy->GetRadius(), 777.0f);

	// What the callers outside the component's setters (Cascade, Remote Control) do after writing its properties.
	Light->LightColor = FColor::Red;
	Light->PushColorAndBrightnessToStateStream();
	LightWorld.UpdateScene();
	TestTrue(TEXT("PushColorAndBrightnessToStateStream reaches the proxy"), Proxy->GetColor().Equals(Light->GetColoredLightBrightness()));

	UMaterial* LightFunction = UMaterial::GetDefaultMaterial(MD_LightFunction);
	Light->SetLightFunctionMaterial(LightFunction);
	LightWorld.UpdateScene();
	TestEqual(TEXT("A light function reaches the proxy"), Proxy->GetLightFunctionMaterial(), static_cast<const FMaterialRenderProxy*>(LightFunction->GetRenderProxy()));

	Light->SetClipRanges(FFloatInterval(-0.5f, 0.5f), FFloatInterval(-0.25f, 0.25f), FFloatInterval(-1.0f, 1.0f));
	LightWorld.UpdateScene();
	FVector3f ClipAmountMax;
	FVector3f ClipAmountMin;
	FVector3f RotationQuatXYZ;
	static_cast<FLocalLightSceneProxy*>(Proxy)->GetClipParameters(ClipAmountMax, ClipAmountMin, RotationQuatXYZ);
	TestFalse(TEXT("Clip ranges reach the proxy"), ClipAmountMax.Equals(FVector3f::ZeroVector) && ClipAmountMin.Equals(FVector3f::ZeroVector));

	Light->UnregisterComponent();
	TestFalse(TEXT("Unregistering releases the entity"), Light->GetStateStreamHandle().IsHandleValid());
	LightWorld.UpdateScene();
	TestFalse(TEXT("The scene update removes the light"), LightWorld.Scene->HasAnyLights());
	TestNull(TEXT("The scene has no scene info for the light"), LightWorld.FindLightSceneInfo(*Light));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamCreatedAndReleasedTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".CreatedAndReleasedBeforeConsumed", LightStateStreamTests::TestFlags)
bool FLightStateStreamCreatedAndReleasedTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	// A render state recreated within one frame: two entities, both released before any scene update.
	UPointLightComponent* Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Light->RegisterComponentWithWorld(LightWorld.World.Get());
	Light->MarkRenderStateDirty();
	LightWorld.World->SendAllEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The recreated light has an entity"), Light->GetStateStreamHandle().IsHandleValid());
	Light->UnregisterComponent();

	LightWorld.UpdateScene();
	TestFalse(TEXT("A light created and released within one window is never added"), LightWorld.Scene->HasAnyLights());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamShadowHistoryTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".ReusedIdStartsWithoutShadowHistory", LightStateStreamTests::TestFlags)
bool FLightStateStreamShadowHistoryTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UPointLightComponent* Removed = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Removed->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Removed));
	const SceneData::FLightId RemovedId = LightWorld.GetLightId(*Removed);
	const FShadowSceneExtension& ShadowSceneExtension = LightWorld.Scene->GetExtension<FShadowSceneExtension>();
	FPersistentShadowHistory& RemovedHistory = ShadowSceneExtension.GetPersistentShadowHistory(RemovedId);
	RemovedHistory.Prev.Add(FPersistentShadowStateKey{ .ProjectionId = 0 }, FPersistentShadowState());
	RemovedHistory.Current.Add(FPersistentShadowStateKey{ .ProjectionId = 1 }, FPersistentShadowState());

	// Removed and added in one scene update: the added light takes the freed id.
	Removed->UnregisterComponent();
	UPointLightComponent* Added = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Added->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the new light"), LightWorld.IsLightAdded(*Added));
	const SceneData::FLightId AddedId = LightWorld.GetLightId(*Added);
	UTEST_EQUAL(TEXT("The new light reuses the removed light's id"), AddedId, RemovedId);
	const FPersistentShadowHistory& AddedHistory = ShadowSceneExtension.GetPersistentShadowHistory(AddedId);
	TestEqual(TEXT("The reused id has no previous shadow history"), AddedHistory.Prev.Num(), 0);
	TestEqual(TEXT("The reused id has no current shadow history"), AddedHistory.Current.Num(), 0);

	Added->UnregisterComponent();
	LightWorld.UpdateScene();
	TestFalse(TEXT("The removal frees the light's shadow history"), ShadowSceneExtension.HasPersistentShadowHistory(AddedId));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamLightFunctionAtlasIndexTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".ReusedIdStartsWithoutLightFunctionAtlasIndex", LightStateStreamTests::TestFlags)
bool FLightStateStreamLightFunctionAtlasIndexTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	struct FAtlasRead
	{
		uint8 ProxyIndex = 0xFF;
		bool bProxyHasSlot = false;
		uint32 ShaderIndex = 0xFF;
	};
	const auto ReadAtlasIndex = [&LightWorld](const UPointLightComponent& Light)
	{
		FAtlasRead Read;
		const FLightSceneProxy* Proxy = LightWorld.FindProxy(Light);
		ENQUEUE_RENDER_COMMAND(ReadLightFunctionAtlasIndex)([&Read, Proxy](FRHICommandListImmediate&)
		{
			Read.ProxyIndex = Proxy->GetLightFunctionAtlasLightIndex();
			Read.bProxyHasSlot = Proxy->HasValidLightFunctionAtlasSlot();
			FLightRenderParameters LightParameters;
			Proxy->GetLightShaderParameters(LightParameters);
			Read.ShaderIndex = LightParameters.LightFunctionAtlasLightIndex;
		});
		FlushRenderingCommands();
		return Read;
	};

	UPointLightComponent* Removed = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Removed->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Removed));

	// What a scene renderer's atlas update writes.
	const FLightSceneInfo* RemovedInfo = LightWorld.FindLightSceneInfo(*Removed);
	UTEST_NOT_NULL(TEXT("The light has a scene info"), RemovedInfo);
	const SceneData::FLightId RemovedId = RemovedInfo->Id;
	ENQUEUE_RENDER_COMMAND(SetLightFunctionAtlasIndex)([RemovedInfo](FRHICommandListImmediate&)
	{
		FLightFunctionAtlasSceneExtension::SetLightIndex(*RemovedInfo, 5);
	});
	const FAtlasRead Seeded = ReadAtlasIndex(*Removed);
	TestEqual(TEXT("The proxy reads the renderer's atlas index"), Seeded.ProxyIndex, uint8(5));
	TestTrue(TEXT("The proxy has an atlas slot"), Seeded.bProxyHasSlot);
	TestEqual(TEXT("The shader parameters carry the atlas index"), Seeded.ShaderIndex, 5u);

	// Removed and added in one scene update: the added light takes the freed id.
	Removed->UnregisterComponent();
	UPointLightComponent* Added = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Added->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the new light"), LightWorld.IsLightAdded(*Added));
	UTEST_EQUAL(TEXT("The new light reuses the removed light's id"), LightWorld.GetLightId(*Added), RemovedId);
	const FAtlasRead Reused = ReadAtlasIndex(*Added);
	TestEqual(TEXT("The reused id has no atlas slot"), Reused.ProxyIndex, uint8(0));
	TestFalse(TEXT("The reused id reports no atlas slot"), Reused.bProxyHasSlot);
	TestEqual(TEXT("The reused id's shader parameters have no atlas index"), Reused.ShaderIndex, 0u);
	return true;
}

// The render's atlas update writes the index: a light function light gets a slot, which its id's next owner does not inherit.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamLightFunctionAtlasRenderTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".RenderAssignsLightFunctionAtlasIndex", LightStateStreamTests::TestFlags)
bool FLightStateStreamLightFunctionAtlasRenderTest::RunTest(const FString& Parameters)
{
	using namespace UE::Renderer::Tests;
	if (!CanRunSceneSystemTests(*this))
	{
		return true;
	}
	FSceneSystemTestWorld World(*this);
	UTEST_TRUE(TEXT("The test world is valid"), World.IsValid());
	const FSceneInterface* Scene = World.GetWorld()->Scene;
	if (Scene->GetShadingPath() == EShadingPath::Mobile && !IsMobileDeferredShadingEnabled(GetFeatureLevelShaderPlatform(Scene->GetFeatureLevel())))
	{
		AddInfo(TEXT("Mobile forward shading has no light function atlas: skipped."));
		return true;
	}

	const auto SpawnLightFunctionLight = [&World]()
	{
		APointLight* Actor = World.GetWorld()->SpawnActor<APointLight>(FVector(500.0, 0.0, 0.0), FRotator::ZeroRotator);
		UPointLightComponent* Light = Actor ? CastChecked<UPointLightComponent>(Actor->GetLightComponent()) : nullptr;
		if (Light)
		{
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetCastShadows(false);
			Light->SetLightRenderingQuality(ELightRenderingQuality::High);
			Light->SetLightFunctionMaterial(UMaterial::GetDefaultMaterial(MD_LightFunction));
		}
		return Light;
	};
	const auto ReadAtlasIndex = [&World](const UPointLightComponent& Light)
	{
		uint8 Index = 0;
		World.ReadRenderThread([&Index, LightComponentId = Light.GetLightComponentId()](FScene& Scene)
		{
			const FLightSceneInfo* LightSceneInfo = FindLightSceneInfo(Scene, LightComponentId);
			Index = LightSceneInfo ? LightSceneInfo->Proxy->GetLightFunctionAtlasLightIndex() : 0;
		});
		return Index;
	};
	const auto ReadLightId = [&World](const UPointLightComponent& Light)
	{
		SceneData::FLightId LightId;
		World.ReadRenderThread([&LightId, LightComponentId = Light.GetLightComponentId()](FScene& Scene)
		{
			const FLightSceneInfo* LightSceneInfo = FindLightSceneInfo(Scene, LightComponentId);
			LightId = LightSceneInfo ? LightSceneInfo->Id : SceneData::FLightId();
		});
		return LightId;
	};

	UPointLightComponent* Removed = SpawnLightFunctionLight();
	UTEST_NOT_NULL(TEXT("The light spawns"), Removed);
	World.FinishCompilation();
	World.UpdateScene();
	const SceneData::FLightId RemovedId = ReadLightId(*Removed);
	UTEST_TRUE(TEXT("The scene update adds the light"), RemovedId.IsValid());
	TestEqual(TEXT("Before a render the light has no atlas slot"), ReadAtlasIndex(*Removed), uint8(0));

	FFrameCaptureSettings Settings;
	Settings.Size = FIntPoint(32, 18);
	Settings.NumWarmupFrames = 0;
	FSceneFrameCapture Capture(World, Settings);
	Capture.PinCVar(TEXT("r.LightFunctionAtlas"), 1);
	Capture.PinCVar(TEXT("r.Deferred.UsesLightFunctionAtlas"), 1);
	Capture.PinCVar(TEXT("r.LightFunctionAtlas.MaxLightCount"), -1);
	Capture.Capture();
	UTEST_NOT_EQUAL(TEXT("The render gives the light function light an atlas slot"), ReadAtlasIndex(*Removed), uint8(0));

	World.GetWorld()->DestroyActor(Removed->GetOwner());
	UPointLightComponent* Added = SpawnLightFunctionLight();
	UTEST_NOT_NULL(TEXT("The new light spawns"), Added);
	World.UpdateScene();
	UTEST_EQUAL(TEXT("The new light reuses the removed light's id"), ReadLightId(*Added), RemovedId);
	TestEqual(TEXT("Before a render the reused id has no atlas slot"), ReadAtlasIndex(*Added), uint8(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamDirectionalTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".DirectionalAndCaptureView", LightStateStreamTests::TestFlags)
bool FLightStateStreamDirectionalTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UDirectionalLightComponent* Light = LightWorld.NewLight<UDirectionalLightComponent>(EComponentMobility::Movable);
	Light->SetLightSourceSoftAngle(1.5f);
	Light->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Light));
	const FDirectionalLightSceneProxy* Proxy = static_cast<const FDirectionalLightSceneProxy*>(LightWorld.FindProxy(*Light));

	// Each setter publishes the five fields together, so one setter leaves the other four as constructed.
	Light->SetLightSourceAngle(2.5f);
	Light->SetLightShaftOverrideDirection(FVector(0.0, 0.0, 2.0));
	LightWorld.UpdateScene();
	TestEqual(TEXT("The source angle reaches the proxy"), Proxy->LightSourceAngle, 2.5f);
	TestEqual(TEXT("The soft source angle is left as constructed"), Proxy->LightSourceSoftAngle, 1.5f);
	TestTrue(TEXT("The light shaft direction reaches the proxy normalized"), Proxy->LightShaftOverrideDirection.Equals(FVector(0.0, 0.0, 1.0)));

	// Coronado's CSM capture view rides the light's entity.
	const SceneData::FLightId LightId = LightWorld.GetLightId(*Light);
	const FShadowSceneExtension& CSMSceneExtension = LightWorld.Scene->GetExtension<FShadowSceneExtension>();
	FShadowDepthCaptureView View;
	View.WorldToView = FMatrix::Identity;
	View.ViewToClip = FMatrix::Identity;
	View.ViewOrigin = FVector(1.0, 2.0, 3.0);
	View.NearClippingDistance = 10.0f;
	Light->GetStateStreamHandle().ModifyComponentData([View](FShadowDepthCaptureView& ComponentData)
	{
		ComponentData = View;
	});
	LightWorld.UpdateScene();
	const FShadowDepthCaptureView* CapturedView = CSMSceneExtension.GetCapturedView(LightId);
	UTEST_NOT_NULL(TEXT("The capture view reaches the CSM extension"), CapturedView);
	TestTrue(TEXT("The capture view keeps its origin"), CapturedView->ViewOrigin.Equals(View.ViewOrigin));

	Light->GetStateStreamHandle().ModifyComponentData([](FShadowDepthCaptureView& ComponentData)
	{
		ComponentData.NearClippingDistance = 0.f;
	});
	LightWorld.UpdateScene();
	TestNull(TEXT("Clearing removes the capture view"), CSMSceneExtension.GetCapturedView(LightId));

	Light->UnregisterComponent();
	LightWorld.UpdateScene();
	TestFalse(TEXT("The scene update removes the light"), LightWorld.Scene->HasAnyLights());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamRemovedLightIdReuseTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".RemovedLightIdReuse", LightStateStreamTests::TestFlags)
bool FLightStateStreamRemovedLightIdReuseTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UDirectionalLightComponent* RemovedLight = LightWorld.NewLight<UDirectionalLightComponent>(EComponentMobility::Movable);
	RemovedLight->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*RemovedLight));
	const SceneData::FLightId RemovedLightId = LightWorld.GetLightId(*RemovedLight);

	FShadowDepthCaptureView View;
	View.WorldToView = FMatrix::Identity;
	View.ViewToClip = FMatrix::Identity;
	View.ViewOrigin = FVector::ZeroVector;
	View.NearClippingDistance = 10.0f;
	RemovedLight->GetStateStreamHandle().ModifyComponentData([View](FShadowDepthCaptureView& ComponentData)
	{
		ComponentData = View;
	});
	LightWorld.UpdateScene();
	const FShadowSceneExtension& ShadowSceneExtension = LightWorld.Scene->GetExtension<FShadowSceneExtension>();
	UTEST_NOT_NULL(TEXT("The capture view reaches the shadow scene extension"), ShadowSceneExtension.GetCapturedView(RemovedLightId));

	// One update removes the light and adds one that takes its freed id: the scene extensions' PreSceneUpdate drops the removed light's state
	// from the light scene data's deleted marks, before the added light is allocated.
	RemovedLight->UnregisterComponent();
	UDirectionalLightComponent* AddedLight = LightWorld.NewLight<UDirectionalLightComponent>(EComponentMobility::Movable);
	AddedLight->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the new light"), LightWorld.IsLightAdded(*AddedLight));
	UTEST_TRUE(TEXT("The new light reuses the removed light's id"), LightWorld.GetLightId(*AddedLight) == RemovedLightId);
	TestNull(TEXT("The new light does not inherit the removed light's capture view"), ShadowSceneExtension.GetCapturedView(RemovedLightId));

	AddedLight->UnregisterComponent();
	LightWorld.UpdateScene();
	TestFalse(TEXT("The scene update frees the light's id"), LightWorld.Scene->LightSceneData.IsValidIndex(RemovedLightId));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamSeveralRemovedTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".SeveralRemovedInOneUpdate", LightStateStreamTests::TestFlags)
bool FLightStateStreamSeveralRemovedTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UPointLightComponent* Lights[3];
	for (UPointLightComponent*& Light : Lights)
	{
		Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
		Light->RegisterComponentWithWorld(LightWorld.World.Get());
	}
	LightWorld.UpdateScene();
	SceneData::FLightId LightIds[3];
	for (int32 Index = 0; Index < 3; ++Index)
	{
		UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Lights[Index]));
		LightIds[Index] = LightWorld.GetLightId(*Lights[Index]);
	}

	// RemoveSceneLights walks the deleted marks: the first and last lights leave together, the middle one stays.
	Lights[0]->UnregisterComponent();
	Lights[2]->UnregisterComponent();
	LightWorld.UpdateScene();
	FScene::FLightSceneData& LightSceneData = LightWorld.Scene->LightSceneData;
	TestFalse(TEXT("The first light's id is freed"), LightSceneData.IsValidIndex(LightIds[0]));
	TestFalse(TEXT("The last light's id is freed"), LightSceneData.IsValidIndex(LightIds[2]));
	TestTrue(TEXT("The middle light stays"), LightWorld.IsLightAdded(*Lights[1]));
	TestTrue(TEXT("The middle light keeps its id"), LightWorld.GetLightId(*Lights[1]) == LightIds[1]);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamLightFunctionQualityTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".LightFunctionQualityGate", LightStateStreamTests::TestFlags)
bool FLightStateStreamLightFunctionQualityTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UPointLightComponent* Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Movable);
	Light->LightRenderingQuality = ELightRenderingQuality::Medium;
	Light->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Light));
	const FLightSceneProxy* Proxy = LightWorld.FindProxy(*Light);

	// The in-place update must apply the same quality gate as the proxy constructor.
	UMaterial* LightFunction = UMaterial::GetDefaultMaterial(MD_LightFunction);
	Light->SetLightFunctionMaterial(LightFunction);
	LightWorld.UpdateScene();
	UTEST_EQUAL(TEXT("The light function updates in place"), static_cast<const FLightSceneProxy*>(LightWorld.FindProxy(*Light)), Proxy);
	TestNull(TEXT("A below-High light takes no light function in place"), Proxy->GetLightFunctionMaterial());

	// The quality change recreates the proxy, which takes the light function the component kept.
	Light->SetLightRenderingQuality(ELightRenderingQuality::High);
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The recreated light is added"), LightWorld.IsLightAdded(*Light));
	const FMaterialRenderProxy* LightFunctionProxy = LightFunction->GetRenderProxy();
	TestEqual(TEXT("A High light takes the light function"), LightWorld.FindProxy(*Light)->GetLightFunctionMaterial(), LightFunctionProxy);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamTextureHandlesTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".TextureHandles", LightStateStreamTests::TestFlags)
bool FLightStateStreamTextureHandlesTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	UTexture2D* SourceTexture = UTexture2D::CreateTransient(4, 4);
	UTextureLightProfile* IESTexture = NewObject<UTextureLightProfile>(GetTransientPackage());
	UTEST_NOT_NULL(TEXT("The source texture is created"), SourceTexture);
	TStrongObjectPtr<UTexture2D> SourceTextureRef(SourceTexture);
	TStrongObjectPtr<UTextureLightProfile> IESTextureRef(IESTexture);

	URectLightComponent* Light = LightWorld.NewLight<URectLightComponent>(EComponentMobility::Movable);
	Light->SourceTexture = SourceTexture;
	Light->IESTexture = IESTexture;
	Light->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The scene update adds the light"), LightWorld.IsLightAdded(*Light));

	const FRectLightSceneProxy* RectProxy = static_cast<const FRectLightSceneProxy*>(LightWorld.FindProxy(*Light));
	TestTrue(TEXT("The rect proxy has a source texture"), RectProxy->HasSourceTexture());
	TestEqual(TEXT("The source handle resolves to the component's texture"), RectProxy->SourceTextureHandle.ResolveTexture(), static_cast<const UTexture*>(SourceTexture));
	TestEqual(TEXT("The IES handle resolves to the component's profile"), RectProxy->GetIESTextureHandle().ResolveTexture(), static_cast<const UTextureLightProfile*>(IESTexture));

	// Below High, the proxy constructor drops the IES profile the desc carried.
	Light->SetLightRenderingQuality(ELightRenderingQuality::Medium);
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The recreated light is added"), LightWorld.IsLightAdded(*Light));
	RectProxy = static_cast<const FRectLightSceneProxy*>(LightWorld.FindProxy(*Light));
	TestFalse(TEXT("A below-High light has no IES profile"), RectProxy->GetIESTextureHandle().IsValid());
	TestEqual(TEXT("A below-High rect light keeps its source texture"), RectProxy->SourceTextureHandle.ResolveTexture(), static_cast<const UTexture*>(SourceTexture));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamStationaryDepthMapTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".StationaryLightDepthMap", LightStateStreamTests::TestFlags)
bool FLightStateStreamStationaryDepthMapTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	AActor* Owner = LightWorld.World->SpawnActor<AActor>();
	UTEST_NOT_NULL(TEXT("The light's owner spawns"), Owner);
	UPointLightComponent* Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Stationary, Owner);
	Light->SetCastShadows(true);
	Light->CastStaticShadows = true;
	Light->RegisterComponentWithWorld(LightWorld.World.Get());
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The stationary light is added"), LightWorld.IsLightAdded(*Light));
	TestTrue(TEXT("The added light's depth map is initialized"), Light->StaticShadowDepthMap.IsInitialized());

	// Stands in for uploaded build data: the map holds a texture from build data that the invalidation below makes stale.
	FStaticShadowDepthMapData StaleData;
	StaleData.ShadowMapSizeX = 1;
	StaleData.ShadowMapSizeY = 1;
	StaleData.DepthSamples.Add(FFloat16(1.0f));
	ENQUEUE_RENDER_COMMAND(SetStaleDepthMapData)([DepthMap = &Light->StaticShadowDepthMap, &StaleData](FRHICommandListImmediate& RHICmdList)
	{
		DepthMap->ReleaseResource();
		DepthMap->Data = &StaleData;
		DepthMap->InitResource(RHICmdList);
	});
	FlushRenderingCommands();
	const bool bHasTexture = Light->StaticShadowDepthMap.TextureRHI.IsValid();
	TestEqual(TEXT("The stale build data has a texture on SM5"), bHasTexture, GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5);

	// Invalidating the lighting bumps the generation and leaves the release to the renderer's upload of the recreated light.
	const uint32 OldGeneration = Light->DepthMapGeneration;
	Light->InvalidateLightingCache();
	{
		FComponentRecreateRenderStateContext RecreateContext(Light);
	}
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The recreated light is added"), LightWorld.IsLightAdded(*Light));
	TestNotEqual(TEXT("Invalidation bumps the generation"), Light->DepthMapGeneration, OldGeneration);
	TestEqual(TEXT("The recreated light's depth map is of the new generation"), Light->StaticShadowDepthMap.UploadedGeneration, Light->DepthMapGeneration);
	TestTrue(TEXT("The recreated light's depth map is off the stale data"), Light->StaticShadowDepthMap.Data != &StaleData);
	TestFalse(TEXT("The stale texture is released: the light has no build data"), Light->StaticShadowDepthMap.TextureRHI.IsValid());
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLightStateStreamHiddenStationaryLightTest, UE_LIGHT_STATE_STREAM_TEST_ROOT ".HiddenStationaryLightAndDepthMap", LightStateStreamTests::TestFlags)
bool FLightStateStreamHiddenStationaryLightTest::RunTest(const FString& Parameters)
{
	using namespace LightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	// Registered and unregistered before any scene update: its entity is created and deleted in one window and uploads nothing.
	{
		UPointLightComponent* ShortLived = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Stationary, LightWorld.World->SpawnActor<AActor>());
		ShortLived->SetCastShadows(true);
		ShortLived->CastStaticShadows = true;
		ShortLived->SetVisibility(false);
		ShortLived->RegisterComponentWithWorld(LightWorld.World.Get());
		UTEST_TRUE(TEXT("The short-lived hidden light takes the depth map entity"), ShortLived->HasInvisibleLightStateStreamHandle());
		ShortLived->UnregisterComponent();
		LightWorld.UpdateScene();
		TestFalse(TEXT("A deleted entity's creation uploads no depth map"), ShortLived->StaticShadowDepthMap.IsInitialized());
	}

	// A hidden stationary shadow caster: not a scene light, its entity only refreshes its depth map.
	AActor* Owner = LightWorld.World->SpawnActor<AActor>();
	UTEST_NOT_NULL(TEXT("The light's owner spawns"), Owner);
	UPointLightComponent* Light = LightWorld.NewLight<UPointLightComponent>(EComponentMobility::Stationary, Owner);
	Light->SetCastShadows(true);
	Light->CastStaticShadows = true;
	Light->SetVisibility(false);
	Light->RegisterComponentWithWorld(LightWorld.World.Get());

	TestFalse(TEXT("The hidden light takes no scene light entity"), Light->GetStateStreamHandle().IsHandleValid());
	UTEST_TRUE(TEXT("The hidden light takes the depth map entity"), Light->HasInvisibleLightStateStreamHandle());
	LightWorld.UpdateScene();
	TestEqual(TEXT("The hidden light is not in the scene"), UE::Renderer::Tests::NumSceneLights(*LightWorld.Scene), 0);
	TestTrue(TEXT("The hidden light's depth map is initialized"), Light->StaticShadowDepthMap.IsInitialized());

	// GPU Lightmass points the map at its preview build data, then recreates every render state as it frees that data.
	FStaticShadowDepthMapData PreviewData;
	ENQUEUE_RENDER_COMMAND(SetPreviewDepthMapData)([DepthMap = &Light->StaticShadowDepthMap, &PreviewData](FRHICommandListImmediate&) { DepthMap->Data = &PreviewData; });
	{
		FComponentRecreateRenderStateContext RecreateContext(Light);
	}
	LightWorld.UpdateScene();
	TestTrue(TEXT("The recreation takes the hidden light's map off the preview data"), Light->StaticShadowDepthMap.Data != &PreviewData);

	// Invalidating the lighting bumps the generation and leaves the release to the renderer's upload.
	Light->InvalidateLightingCache();
	{
		FComponentRecreateRenderStateContext RecreateContext(Light);
	}
	LightWorld.UpdateScene();
	TestTrue(TEXT("The surviving upload initializes the depth map again"), Light->StaticShadowDepthMap.IsInitialized());
	TestEqual(TEXT("The surviving upload is of the new generation"), Light->StaticShadowDepthMap.UploadedGeneration, Light->DepthMapGeneration);

	Light->SetVisibility(true);
	LightWorld.UpdateScene();
	UTEST_TRUE(TEXT("The shown light is a scene light"), LightWorld.IsLightAdded(*Light));
	TestFalse(TEXT("The shown light gave up its depth map entity"), Light->HasInvisibleLightStateStreamHandle());
	TestTrue(TEXT("The depth map stays initialized"), Light->StaticShadowDepthMap.IsInitialized());

	Light->UnregisterComponent();
	LightWorld.UpdateScene();
	TestFalse(TEXT("The scene update removes the light"), LightWorld.Scene->HasAnyLights());
	return true;
}
#endif // WITH_EDITOR

#undef UE_LIGHT_STATE_STREAM_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
