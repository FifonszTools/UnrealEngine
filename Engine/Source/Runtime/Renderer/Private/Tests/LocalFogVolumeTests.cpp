// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Components/LocalFogVolumeComponent.h"
#include "Engine/World.h"
#include "LocalFogVolumeRendering.h"
#include "LocalFogVolumeSceneProxy.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "ScenePrivate.h"
#include "SceneSystemTestUtils.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_LOCAL_FOG_VOLUME_TEST_ROOT "System.Renderer.LocalFogVolume.StateStream"

// The component publishes on the game thread, a scene update consumes the stream on the render thread (FLocalFogVolumeSceneExtension).
// The world is never rendered, so each step closes the producer tick and runs the scene update itself.
namespace LocalFogVolumeTests
{

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI;

struct FFogWorld
{
	/** False, after reporting or skipping, when the world cannot carry stream volumes. */
	bool Initialize(FAutomationTestBase& Test)
	{
		if (!GIsRHIInitialized || !GDynamicRHI || GUsingNullRHI || !FApp::CanEverRender())
		{
			Test.AddInfo(TEXT("Skipped: the local fog volume state stream needs rendering and a non-null RHI."));
			return false;
		}

		// Own package: CleanupWorld clears RF_Standalone on everything in the world's package.
		World.Reset(NewObject<UWorld>(CreatePackage(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/LocalFogVolumeTests")).ToString()), NAME_None, RF_Transient));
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
			Test.AddInfo(TEXT("Skipped: the test world has no state stream (r.StateStream.EnableStateStream is off)."));
			return false;
		}
		return true;
	}

	~FFogWorld()
	{
		for (const TWeakObjectPtr<ULocalFogVolumeComponent>& Volume : Volumes)
		{
			if (Volume.IsValid() && Volume->IsRegistered())
			{
				Volume->UnregisterComponent();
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
		ENQUEUE_SCENE_UPDATE(LocalFogVolumeTestUpdate, World->Scene)([SceneToUpdate](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);
			SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
			SceneToUpdate->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
			GraphBuilder.Execute();
		});
		FlushRenderingCommands();
	}

	ULocalFogVolumeComponent* NewVolume(const float RadialFogExtinction)
	{
		ULocalFogVolumeComponent* Volume = NewObject<ULocalFogVolumeComponent>(World.Get(), NAME_None, RF_Transient);
		Volumes.Add(Volume);
		Volume->RadialFogExtinction = RadialFogExtinction;
		return Volume;
	}

	/** Copies of the scene's volumes, read on the render thread. */
	TArray<FLocalFogVolumeSceneProxy> ReadProxies() const
	{
		TArray<FLocalFogVolumeSceneProxy> Proxies;
		const FScene* SceneToRead = Scene;
		ENQUEUE_RENDER_COMMAND(LocalFogVolumeTestRead)([SceneToRead, &Proxies](FRHICommandListImmediate&)
		{
			const TSparseArray<FLocalFogVolumeSceneProxy>& LocalFogVolumes = SceneToRead->GetExtension<FLocalFogVolumeSceneExtension>().GetLocalFogVolumes();
			for (const FLocalFogVolumeSceneProxy& Volume : LocalFogVolumes)
			{
				Proxies.Add(Volume);
			}
		});
		FlushRenderingCommands();
		return Proxies;
	}

	TStrongObjectPtr<UWorld> World;
	FScene* Scene = nullptr;
	TArray<TWeakObjectPtr<ULocalFogVolumeComponent>> Volumes;
};

/** The radial extinctions of the scene's volumes, sorted: the tests tag each volume with a distinct one. */
TArray<float> ReadExtinctions(const FFogWorld& FogWorld)
{
	TArray<float> Extinctions;
	for (const FLocalFogVolumeSceneProxy& Proxy : FogWorld.ReadProxies())
	{
		Extinctions.Add(Proxy.RadialFogExtinction);
	}
	Extinctions.Sort();
	return Extinctions;
}

} // namespace LocalFogVolumeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocalFogVolumeStateStreamLifecycleTest, UE_LOCAL_FOG_VOLUME_TEST_ROOT ".ComponentLifecycle", LocalFogVolumeTests::TestFlags)
bool FLocalFogVolumeStateStreamLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace LocalFogVolumeTests;

	FFogWorld FogWorld;
	if (!FogWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	ULocalFogVolumeComponent* Volume = FogWorld.NewVolume(2.0f);
	Volume->SetWorldLocation(FVector(10.0, 20.0, 30.0));
	Volume->RegisterComponentWithWorld(FogWorld.World.Get());
	TestEqual(TEXT("Nothing is added before the renderer consumes the entity"), FogWorld.ReadProxies().Num(), 0);

	FogWorld.UpdateScene();
	TArray<FLocalFogVolumeSceneProxy> Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("The scene update adds the volume"), Proxies.Num(), 1);
	TestEqual(TEXT("The volume is added with its settings"), Proxies[0].RadialFogExtinction, 2.0f);
	TestTrue(TEXT("The volume is added at its transform"), Proxies[0].FogTransform.GetTranslation().Equals(FVector(10.0, 20.0, 30.0)));

	Volume->SetWorldLocation(FVector(100.0, 200.0, 300.0));
	Volume->SetWorldScale3D(FVector(1.0, 3.0, 2.0));
	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("A move keeps one volume"), Proxies.Num(), 1);
	TestTrue(TEXT("A move reaches the volume"), Proxies[0].FogTransform.GetTranslation().Equals(FVector(100.0, 200.0, 300.0)));
	TestEqual(TEXT("The uniform scale follows the largest axis"), Proxies[0].FogUniformScale, 3.0f * ULocalFogVolumeComponent::GetBaseVolumeSize());

	// One setter per update: each setter macro must schedule the update itself.
	Volume->SetHeightFogExtinction(0.5f);
	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("A setter keeps one volume"), Proxies.Num(), 1);
	TestEqual(TEXT("A setter reaches the volume"), Proxies[0].HeightFogExtinction, 0.5f);
	TestTrue(TEXT("A setter keeps the transform"), Proxies[0].FogTransform.GetTranslation().Equals(FVector(100.0, 200.0, 300.0)));

	Volume->SetFogAlbedo(FLinearColor(0.25f, 0.5f, 2.0f, 1.0f));
	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("A color setter keeps one volume"), Proxies.Num(), 1);
	TestEqual(TEXT("A color setter reaches the volume clamped"), Proxies[0].FogAlbedo, FLinearColor(0.25f, 0.5f, 1.0f, 1.0f));

	Volume->SetFogEmissive(FLinearColor(2.0f, 0.0f, 0.0f, 1.0f));
	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("An emissive setter keeps one volume"), Proxies.Num(), 1);
	TestEqual(TEXT("An emissive setter reaches the volume"), Proxies[0].FogEmissive, FLinearColor(2.0f, 0.0f, 0.0f, 1.0f));

	// The deleted walk unbinds the entity before the dirty walks, which must not write to the removed volume.
	Volume->SetWorldLocation(FVector(1.0, 2.0, 3.0));
	Volume->SetRadialFogExtinction(8.0f);
	FogWorld.World->SendAllEndOfFrameUpdates();
	Volume->UnregisterComponent();
	// Takes the freed slot in the same scene update.
	ULocalFogVolumeComponent* Other = FogWorld.NewVolume(5.0f);
	Other->RegisterComponentWithWorld(FogWorld.World.Get());
	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("A move, a setter then an unregister in one window leaves only the volume created in that window"), Proxies.Num(), 1);
	TestEqual(TEXT("The removed volume's settings do not reach the volume in its slot"), Proxies[0].RadialFogExtinction, 5.0f);
	TestTrue(TEXT("The removed volume's move does not reach the volume in its slot"), Proxies[0].FogTransform.GetTranslation().IsZero());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocalFogVolumeStateStreamSlotReuseTest, UE_LOCAL_FOG_VOLUME_TEST_ROOT ".SlotReuse", LocalFogVolumeTests::TestFlags)
bool FLocalFogVolumeStateStreamSlotReuseTest::RunTest(const FString& Parameters)
{
	using namespace LocalFogVolumeTests;

	FFogWorld FogWorld;
	if (!FogWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	ULocalFogVolumeComponent* A = FogWorld.NewVolume(1.0f);
	ULocalFogVolumeComponent* B = FogWorld.NewVolume(2.0f);
	ULocalFogVolumeComponent* C = FogWorld.NewVolume(3.0f);
	A->RegisterComponentWithWorld(FogWorld.World.Get());
	B->RegisterComponentWithWorld(FogWorld.World.Get());
	C->RegisterComponentWithWorld(FogWorld.World.Get());
	FogWorld.UpdateScene();
	TestTrue(TEXT("Three volumes are added"), ReadExtinctions(FogWorld) == TArray<float>{ 1.0f, 2.0f, 3.0f });

	// D takes B's freed scene slot; E is created and released before the renderer sees it.
	B->UnregisterComponent();
	ULocalFogVolumeComponent* D = FogWorld.NewVolume(4.0f);
	D->RegisterComponentWithWorld(FogWorld.World.Get());
	ULocalFogVolumeComponent* E = FogWorld.NewVolume(5.0f);
	E->RegisterComponentWithWorld(FogWorld.World.Get());
	E->UnregisterComponent();
	FogWorld.UpdateScene();
	TestTrue(TEXT("A removal, an add and a create-release in one window"), ReadExtinctions(FogWorld) == TArray<float>{ 1.0f, 3.0f, 4.0f });

	// Each recreate releases the entity and creates a new one, so two in one window leave only the last.
	A->SetRadialFogExtinction(6.0f);
	A->RecreateRenderState_Concurrent();
	A->SetRadialFogExtinction(7.0f);
	A->RecreateRenderState_Concurrent();
	FogWorld.UpdateScene();
	TestTrue(TEXT("Two rebuilds in one window"), ReadExtinctions(FogWorld) == TArray<float>{ 3.0f, 4.0f, 7.0f });

	D->SetWorldLocation(FVector(5.0, 0.0, 0.0));
	FogWorld.UpdateScene();
	bool bFoundD = false;
	for (const FLocalFogVolumeSceneProxy& Proxy : FogWorld.ReadProxies())
	{
		if (Proxy.RadialFogExtinction == 4.0f)
		{
			bFoundD = true;
			TestTrue(TEXT("A move reaches the volume in the reused slot"), Proxy.FogTransform.GetTranslation().Equals(FVector(5.0, 0.0, 0.0)));
		}
		else
		{
			TestTrue(TEXT("A move reaches no other volume"), Proxy.FogTransform.GetTranslation().IsZero());
		}
	}
	TestTrue(TEXT("The moved volume is in the scene"), bFoundD);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocalFogVolumeStateStreamVisibilityTest, UE_LOCAL_FOG_VOLUME_TEST_ROOT ".Visibility", LocalFogVolumeTests::TestFlags)
bool FLocalFogVolumeStateStreamVisibilityTest::RunTest(const FString& Parameters)
{
	using namespace LocalFogVolumeTests;

	FFogWorld FogWorld;
	if (!FogWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	ULocalFogVolumeComponent* Volume = FogWorld.NewVolume(1.0f);
	Volume->SetVisibility(false);
	Volume->RegisterComponentWithWorld(FogWorld.World.Get());
	FogWorld.UpdateScene();
	TestEqual(TEXT("A hidden volume is not added"), FogWorld.ReadProxies().Num(), 0);

	// No entity while hidden: a move or a setter must not write to one.
	Volume->SetWorldLocation(FVector(1.0, 2.0, 3.0));
	Volume->SetRadialFogExtinction(3.0f);
	FogWorld.UpdateScene();
	TestEqual(TEXT("Moving or changing a hidden volume adds nothing"), FogWorld.ReadProxies().Num(), 0);

	Volume->SetVisibility(true);
	FogWorld.UpdateScene();
	const TArray<FLocalFogVolumeSceneProxy> Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("Showing the volume adds it"), Proxies.Num(), 1);
	TestTrue(TEXT("It is added at the transform it was moved to while hidden"), Proxies[0].FogTransform.GetTranslation().Equals(FVector(1.0, 2.0, 3.0)));
	TestEqual(TEXT("It is added with the setting changed while hidden"), Proxies[0].RadialFogExtinction, 3.0f);

	Volume->SetVisibility(false);
	FogWorld.UpdateScene();
	TestEqual(TEXT("Hiding the volume removes it"), FogWorld.ReadProxies().Num(), 0);
	return true;
}

// A render frame between two game ticks blends the ticks' settings and transforms. A setter that recreated the entity would start a new one at the newer tick, with nothing to blend from.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLocalFogVolumeStateStreamInterpolatedBetweenTicksTest, UE_LOCAL_FOG_VOLUME_TEST_ROOT ".InterpolatedBetweenTicks", LocalFogVolumeTests::TestFlags)
bool FLocalFogVolumeStateStreamInterpolatedBetweenTicksTest::RunTest(const FString& Parameters)
{
	using namespace LocalFogVolumeTests;

	FFogWorld FogWorld;
	if (!FogWorld.Initialize(*this))
	{
		return !HasAnyErrors();
	}

	ULocalFogVolumeComponent* Volume = FogWorld.NewVolume(2.0f);
	Volume->FogAlbedo = FLinearColor(0.2f, 0.2f, 0.2f, 1.0f);
	Volume->RegisterComponentWithWorld(FogWorld.World.Get());
	UE::Renderer::Tests::EndStateStreamTick(*FogWorld.World, 1.0);
	FogWorld.UpdateScene();

	Volume->SetRadialFogExtinction(4.0f);
	Volume->SetFogAlbedo(FLinearColor(0.6f, 0.6f, 0.6f, 1.0f));
	Volume->FogSortPriority = 10;
	Volume->MarkRenderDynamicDataDirty();
	Volume->SetWorldLocation(FVector(100.0, 0.0, 0.0));
	// Mirrored and non-uniform: the largest axis blends from 1 to 3, a blend of the signed axes would give 1.
	Volume->SetWorldScale3D(FVector(-3.0, 1.0, 1.0));
	UE::Renderer::Tests::EndStateStreamTick(*FogWorld.World, 2.0);
	UE::Renderer::Tests::RequestStateStreamInterpolationTime(*FogWorld.Scene, 1.5);
	FogWorld.UpdateScene();
	TArray<FLocalFogVolumeSceneProxy> Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("The volume is in the scene"), Proxies.Num(), 1);
	const FLocalFogVolumeSceneProxy& Halfway = Proxies[0];
	TestEqual(TEXT("Halfway between two ticks the extinction blends"), Halfway.RadialFogExtinction, 3.0f, 1.e-5f);
	TestEqual(TEXT("Halfway between two ticks the albedo blends"), Halfway.FogAlbedo.R, 0.4f, 1.e-5f);
	TestEqual(TEXT("The sort priority snaps to the newer tick"), int32(Halfway.FogSortPriority), 127 - 10);
	TestTrue(TEXT("Halfway between two ticks the location blends"), Halfway.FogTransform.GetTranslation().Equals(FVector(50.0, 0.0, 0.0), 1.e-3));
	TestEqual(TEXT("The uniform scale blends the ticks' largest axes"), Halfway.FogUniformScale, 2.0f * ULocalFogVolumeComponent::GetBaseVolumeSize(), 1.e-3f);

	FogWorld.UpdateScene();
	Proxies = FogWorld.ReadProxies();
	UTEST_EQUAL(TEXT("The volume is still in the scene"), Proxies.Num(), 1);
	TestEqual(TEXT("At the newer tick the extinction is the tick's"), Proxies[0].RadialFogExtinction, 4.0f);
	TestEqual(TEXT("At the newer tick the uniform scale is the tick's"), Proxies[0].FogUniformScale, 3.0f * ULocalFogVolumeComponent::GetBaseVolumeSize());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
