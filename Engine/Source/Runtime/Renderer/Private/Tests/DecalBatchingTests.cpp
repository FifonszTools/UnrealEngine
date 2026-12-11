// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "Decals/DecalBatching.h"
#include "Decals/DecalDesc.h"
#include "Decals/DecalSceneExtension.h"
#include "Engine/World.h"
#include "InstanceDataSceneProxy.h"
#include "Materials/Material.h"
#include "MaterialDomain.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "SceneData.h"
#include "ScenePrivate.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "StateStream/StateStreamGameInterface.h"
#include "UObject/Package.h"

namespace UE::DecalBatchingTests
{
	static const FDecalSceneProxy* GetDecalProxy(FScene const& InScene, const SceneData::FPrimitiveId InPrimitiveId)
	{
		FPrimitiveSceneInfo const* PrimitiveSceneInfo = InScene.GetPrimitiveSceneInfo(InPrimitiveId);
		check(PrimitiveSceneInfo && PrimitiveSceneInfo->Proxy->IsProjectedDecal());
		return static_cast<const FDecalSceneProxy*>(PrimitiveSceneInfo->Proxy);
	}

	static FDecalDesc MakeDesc(UMaterialInterface* InMaterial, FVector const& InLocation = FVector::ZeroVector)
	{
		FDecalDesc Desc;
		Desc.DecalMaterial = InMaterial;
		Desc.TransformWithDecalScale = FTransform(FRotator::ZeroRotator, InLocation, FVector(64.0, 128.0, 128.0));
		Desc.SortOrder = 0;
		Desc.bDrawInGame = true;
		Desc.bDrawInEditor = true;
		Desc.bShouldFade = false;
		return Desc;
	}

	/** Decal primitives and their instances in the scene after the pending scene updates. */
	struct FSceneDecalCounts
	{
		int32 NumPrimitives = 0;
		int32 NumInstances = 0;
		int32 NumMultiInstance = 0;
	};

	static FSceneDecalCounts ReadSceneDecals(UWorld* InWorld, FScene* InScene)
	{
		FSceneDecalCounts Counts;
		InWorld->SendAllEndOfFrameUpdates();
		// The scene update must not run inside a render command pipe replay.
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(FDecalBatchingTestUpdate, InScene)(
			[InScene, &Counts](FRHICommandListImmediate& RHICmdList)
			{
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
					InScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
					GraphBuilder.Execute();
				}
				FDecalSceneExtension const& Extension = InScene->GetExtension<FDecalSceneExtension>();
				for (const SceneData::FPrimitiveId PrimitiveId : Extension.GetDecalPrimitives())
				{
					const FDecalSceneProxy* Proxy = GetDecalProxy(*InScene, PrimitiveId);
					++Counts.NumPrimitives;
					Counts.NumInstances += Proxy->GetNumDecalInstances();
					Counts.NumMultiInstance += Proxy->IsMultiInstance() ? 1 : 0;
				}
			});
		FlushRenderingCommands();
		return Counts;
	}

	/** The scene tests need a render scene, a null RHI world has none. */
	static bool CanRunSceneTests()
	{
		return !GUsingNullRHI && FApp::CanEverRender();
	}

	/** Transforms and instance colours the renderer holds for one decal primitive after the pending scene updates. */
	struct FSceneDecalTransforms
	{
		bool bFound = false;
		bool bFetchesInstanceCount = false;
		FMatrix PrimitiveToWorld = FMatrix::Identity;
		TArray<FMatrix> InstanceToWorld;
		TArray<FLinearColor> InstanceColors;
	};

	static FSceneDecalTransforms ReadSceneDecalTransforms(UWorld* InWorld, FScene* InScene, const FPrimitiveComponentId InComponentId)
	{
		FSceneDecalTransforms Transforms;
		InWorld->SendAllEndOfFrameUpdates();
		// The scene update must not run inside a render command pipe replay.
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(FDecalBatchingTestReadTransforms, InScene)(
			[InScene, InComponentId, &Transforms](FRHICommandListImmediate& RHICmdList)
			{
				{
					FRDGBuilder GraphBuilder(RHICmdList);
					SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
					InScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
					GraphBuilder.Execute();
				}
				FDecalSceneExtension const& Extension = InScene->GetExtension<FDecalSceneExtension>();
				for (const SceneData::FPrimitiveId PrimitiveId : Extension.GetDecalPrimitives())
				{
					const FDecalSceneProxy* Proxy = GetDecalProxy(*InScene, PrimitiveId);
					if (Proxy->GetPrimitiveComponentId() != InComponentId)
					{
						continue;
					}
					Transforms.bFound = true;
					Transforms.bFetchesInstanceCount = Proxy->DoesMeshBatchesUseSceneInstanceCount();
					Transforms.PrimitiveToWorld = Proxy->GetLocalToWorld();
					const FInstanceSceneDataBuffers* InstanceData = Proxy->GetInstanceSceneDataBuffers();
					if (!InstanceData)
					{
						continue;
					}
					const int32 NumFloat4s = UE::Decal::Payload::NumFloat4s;
					const FInstanceSceneDataBuffers::FReadView View = InstanceData->GetReadView();
					for (int32 Index = 0; Index < InstanceData->GetNumInstances(); ++Index)
					{
						Transforms.InstanceToWorld.Add(InstanceData->GetInstanceToWorld(Index));
						FDecalInstance Instance;
						Instance.ReadPayload(TConstArrayView<FVector4f>(View.InstancePayloadExtension.GetData() + Index * NumFloat4s, NumFloat4s));
						Transforms.InstanceColors.Add(Instance.Color);
					}
				}
			});
		FlushRenderingCommands();
		return Transforms;
	}
}

/**
 * The batch key: which decal properties split batches (material, sort order, flags, handedness, group) and which do not.
 * Grouping: members in input order, groups ordered by first member, unkeyed decals alone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalBatchingGroupingTest, "System.Renderer.Decals.Batching.Grouping", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext)
bool FDecalBatchingGroupingTest::RunTest(const FString& Parameters)
{
	using namespace UE::Decal::Batching;
	using namespace UE::DecalBatchingTests;

	UMaterialInterface* MaterialA = UMaterial::GetDefaultMaterial(MD_DeferredDecal);
	UMaterial* MaterialB = NewObject<UMaterial>(GetTransientPackage());
	MaterialB->MaterialDomain = MD_DeferredDecal;
	UMaterial* SurfaceMaterial = NewObject<UMaterial>(GetTransientPackage());
	SurfaceMaterial->MaterialDomain = MD_Surface;

	const FDecalDesc Base = MakeDesc(MaterialA);
	const FBatchKey BaseKey = MakeBatchKey(Base, 7);

	// Same key: per-decal transform (positive scale) and values.
	{
		FDecalDesc Desc = Base;
		Desc.TransformWithDecalScale = FTransform(FRotator(10.0, 45.0, -30.0), FVector(1000.0, -500.0, 20.0), FVector(32.0, 300.0, 64.0));
		Desc.DecalColor = FLinearColor::Red;
		Desc.FadeScreenSize = 0.05f;
		Desc.FadeInDuration = 2.0f;
		Desc.FadeInStartDelay = 1.0f;
		Desc.InitializationWorldTimeSeconds = 12.0f;
		Desc.Bounds = FBoxSphereBounds(FVector(1000.0), FVector(10.0), 10.0);
		TestTrue(TEXT("Transform, colour, screen size fade, fade in and spawn time do not split batches"), MakeBatchKey(Desc, 7) == BaseKey);
		TestEqual(TEXT("Equal keys hash equally"), GetTypeHash(MakeBatchKey(Desc, 7)), GetTypeHash(BaseKey));
	}
	// Different key.
	{
		FDecalDesc Desc = Base;
		Desc.DecalMaterial = MaterialB;
		TestFalse(TEXT("Material splits batches"), MakeBatchKey(Desc, 7) == BaseKey);
	}
	{
		FDecalDesc Desc = Base;
		Desc.DecalMaterial = SurfaceMaterial;
		TestTrue(TEXT("A non-decal material batches with the default decal material it renders with"), MakeBatchKey(Desc, 7) == BaseKey);
		Desc.DecalMaterial = nullptr;
		TestTrue(TEXT("No material batches with the default decal material"), MakeBatchKey(Desc, 7) == BaseKey);
	}
	{
		FDecalDesc Desc = Base;
		Desc.SortOrder = 1;
		TestFalse(TEXT("Sort order splits batches"), MakeBatchKey(Desc, 7) == BaseKey);
		Desc.SortOrder = -1;
		TestFalse(TEXT("Negative sort order splits batches"), MakeBatchKey(Desc, 7) == BaseKey);
	}
	{
		FDecalDesc Desc = Base;
		Desc.bDrawInGame = false;
		TestFalse(TEXT("Draw in game splits batches"), MakeBatchKey(Desc, 7) == BaseKey);
		Desc = Base;
		Desc.bDrawInEditor = false;
		TestFalse(TEXT("Draw in editor splits batches"), MakeBatchKey(Desc, 7) == BaseKey);
	}
	{
		FDecalDesc Desc = Base;
		Desc.TransformWithDecalScale.SetScale3D(FVector(-64.0, 128.0, 128.0));
		const FBatchKey Mirrored = MakeBatchKey(Desc, 7);
		TestTrue(TEXT("Mirrored key"), Mirrored.bMirrored);
		TestFalse(TEXT("Mirroring splits batches"), Mirrored == BaseKey);
		Desc.TransformWithDecalScale.SetScale3D(FVector(-64.0, -128.0, 128.0));
		TestTrue(TEXT("Two negative axes are not mirrored"), MakeBatchKey(Desc, 7) == BaseKey);
	}
	TestFalse(TEXT("The owner group (streaming cell) splits batches"), MakeBatchKey(Base, 8) == BaseKey);

	// What can batch at all.
	TestTrue(TEXT("A plain decal can batch"), CanBatch(Base, false));
	TestFalse(TEXT("Individually addressed decals do not batch"), CanBatch(Base, true));
	{
		FDecalDesc Desc = Base;
		Desc.bOwnerNoSee = true;
		TestFalse(TEXT("Owner-no-see decals do not batch"), CanBatch(Desc, false));
		Desc = Base;
		Desc.bOnlyOwnerSee = true;
		TestFalse(TEXT("Only-owner-see decals do not batch"), CanBatch(Desc, false));
	}

	// Grouping.
	FBatchKey KeyA;
	KeyA.SortOrder = 0;
	FBatchKey KeyB;
	KeyB.SortOrder = 1;

	TArray<TOptional<FBatchKey>> Keys;
	Keys.Add(KeyA);       // 0
	Keys.Add(KeyB);       // 1
	Keys.Add(KeyA);       // 2
	Keys.Add({});         // 3 cannot batch
	Keys.Add(KeyA);       // 4
	Keys.Add(KeyB);       // 5

	const TArray<TArray<int32>> Groups = MakeGroups(Keys);
	UTEST_EQUAL(TEXT("Three groups"), Groups.Num(), 3);
	TestTrue(TEXT("Group of key A in input order"), Groups[0] == TArray<int32>({ 0, 2, 4 }));
	TestTrue(TEXT("Group of key B"), Groups[1] == TArray<int32>({ 1, 5 }));
	TestTrue(TEXT("Unkeyed decal alone"), Groups[2] == TArray<int32>({ 3 }));
	TestTrue(TEXT("Grouping is deterministic"), MakeGroups(Keys) == Groups);
	TestEqual(TEXT("No decals, no groups"), MakeGroups(TConstArrayView<TOptional<FBatchKey>>()).Num(), 0);
	return true;
}

/**
 * A batched decal primitive in a scene: ONE tracked primitive with one instance per decal, updated in place, removed
 * with no leak. A single-instance decal primitive next to it stays separate.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalBatchingScenePrimitiveTest, "System.Renderer.Decals.Batching.ScenePrimitive", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FDecalBatchingScenePrimitiveTest::RunTest(const FString& Parameters)
{
	using namespace UE::Decal::Batching;
	using namespace UE::DecalBatchingTests;

	if (!CanRunSceneTests())
	{
		AddInfo(TEXT("Skipped: needs rendering and a non-null RHI."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("DecalBatchingTestWorld"));
	if (!TestNotNull(TEXT("World"), World) || !World->Scene)
	{
		return false;
	}
	FScene* Scene = World->Scene->GetRenderScene();
	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		World->DestroyWorld(false);
		return false;
	}

	UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_DeferredDecal);
	const FSceneDecalCounts Before = ReadSceneDecals(World, Scene);
	const int32 NumLiveBefore = FDecalPrimitive::GetNumLive();

	constexpr int32 NumDecals = 64;
	const FVector Origin(100.0, 200.0, 0.0);
	TArray<FDecalInstance> Instances;
	for (int32 Index = 0; Index < NumDecals; ++Index)
	{
		FDecalDesc Desc = MakeDesc(Material, Origin + FVector(300.0 * (Index % 8), 300.0 * (Index / 8), 0.0));
		Desc.DecalColor = FLinearColor(float(Index) / NumDecals, 0.0f, 0.0f, 1.0f);
		Instances.Add(MakeInstance(Desc, Origin, 0.0f));
	}
	FDecalPrimitive* Batched = FDecalPrimitive::CreateBatched(*World->Scene, MakeDesc(Material), Origin, MoveTemp(Instances), FDecalPrimitive::FOwnerInfo());
	FDecalPrimitive* Single = FDecalPrimitive::CreateSingle(*World->Scene, MakeDesc(Material, FVector(-1000.0, 0.0, 0.0)), 0.0f, FDecalPrimitive::FOwnerInfo());

	FSceneDecalCounts Counts = ReadSceneDecals(World, Scene);
	TestEqual(TEXT("Two decal primitives: the batch and the single decal"), Counts.NumPrimitives, Before.NumPrimitives + 2);
	TestEqual(TEXT("One instance per decal"), Counts.NumInstances, Before.NumInstances + NumDecals + 1);
	TestEqual(TEXT("The batch is a multi-instance primitive"), Counts.NumMultiInstance, Before.NumMultiInstance + 1);
	TestEqual(TEXT("Two live decal primitive owners"), FDecalPrimitive::GetNumLive(), NumLiveBefore + 2);
	TestEqual(TEXT("Batch instance count"), Batched->GetNumInstances(), NumDecals);
	TestEqual(TEXT("Instance order is the given order"), Batched->GetInstances()[5].Color.R, 5.0f / NumDecals);

	// In place update of a range, the primitive and count stay, bounds grow for a decal moved outside them.
	const FPrimitiveComponentId BatchedId = Batched->GetPrimitiveSceneId();
	TArray<FDecalInstance> Moved;
	Moved.Add(MakeInstance(MakeDesc(Material, FVector(50000.0, 0.0, 0.0)), Origin, 0.0f));
	Batched->UpdateInstances(3, MoveTemp(Moved));
	Counts = ReadSceneDecals(World, Scene);
	TestEqual(TEXT("In place update keeps the primitives"), Counts.NumPrimitives, Before.NumPrimitives + 2);
	TestEqual(TEXT("In place update keeps the instances"), Counts.NumInstances, Before.NumInstances + NumDecals + 1);
	TestTrue(TEXT("In place update keeps the primitive id"), Batched->GetPrimitiveSceneId() == BatchedId);
	const FSceneDecalTransforms Transforms = ReadSceneDecalTransforms(World, Scene, BatchedId);
	TestTrue(TEXT("The renderer has the batch"), Transforms.bFound);
	TestTrue(TEXT("Multi-instance draws fetch the instance count from the scene"), Transforms.bFetchesInstanceCount);
	TestEqual(TEXT("The renderer has every instance of the batch"), Transforms.InstanceToWorld.Num(), NumDecals);
	if (Transforms.InstanceColors.IsValidIndex(5))
	{
		TestEqual(TEXT("The renderer's instances keep the given order"), Transforms.InstanceColors[5].R, 5.0f / NumDecals);
	}
	if (Transforms.InstanceToWorld.IsValidIndex(3))
	{
		const FVector MovedOrigin = Transforms.InstanceToWorld[3].GetOrigin();
		TestTrue(TEXT("In place update moves the renderer's instance"), MovedOrigin.Equals(FVector(50000.0, 0.0, 0.0), 1.0));
	}

	FDecalPrimitive::RemoveAndDelete(Batched);
	FDecalPrimitive::RemoveAndDelete(Single);
	Counts = ReadSceneDecals(World, Scene);
	TestEqual(TEXT("Removal drops the primitives"), Counts.NumPrimitives, Before.NumPrimitives);
	TestEqual(TEXT("Removal drops the instances"), Counts.NumInstances, Before.NumInstances);
	TestEqual(TEXT("No live decal primitive owner left"), FDecalPrimitive::GetNumLive(), NumLiveBefore);

	World->DestroyWorld(false);
	return true;
}

/**
 * A batch of mirrored decals. The cull mode of the cached draw comes from the primitive transform, so the primitive
 * must carry the mirroring and its instances must not be mirrored relative to it (FDecalSceneProxy warns about that
 * case). The decals stay mirrored in world space. In place updates keep the same split.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDecalBatchingMirroredPrimitiveTest, "System.Renderer.Decals.Batching.MirroredPrimitive", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FDecalBatchingMirroredPrimitiveTest::RunTest(const FString& Parameters)
{
	using namespace UE::Decal::Batching;
	using namespace UE::DecalBatchingTests;

	if (!CanRunSceneTests())
	{
		AddInfo(TEXT("Skipped: needs rendering and a non-null RHI."));
		return true;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("DecalBatchingMirroredTestWorld"));
	if (!TestNotNull(TEXT("World"), World) || !World->Scene)
	{
		return false;
	}
	FScene* Scene = World->Scene->GetRenderScene();
	if (!TestNotNull(TEXT("Render scene"), Scene))
	{
		World->DestroyWorld(false);
		return false;
	}

	UMaterialInterface* Material = UMaterial::GetDefaultMaterial(MD_DeferredDecal);
	const FVector Origin(100.0, 200.0, 0.0);
	TArray<FDecalInstance> Instances;
	for (int32 Index = 0; Index < 4; ++Index)
	{
		FDecalDesc Desc = MakeDesc(Material, Origin + FVector(300.0 * Index, 0.0, 0.0));
		Desc.TransformWithDecalScale.SetScale3D(FVector(64.0, -128.0, 128.0));
		Instances.Add(MakeInstance(Desc, Origin, 0.0f));
	}
	FDecalDesc BatchDesc = MakeDesc(Material, Origin);
	BatchDesc.TransformWithDecalScale.SetScale3D(FVector(64.0, -128.0, 128.0));
	FDecalPrimitive* Batched = FDecalPrimitive::CreateBatched(*World->Scene, BatchDesc, Origin, MoveTemp(Instances), FDecalPrimitive::FOwnerInfo());

	// The determinant signs of the primitive and instance transforms the renderer holds for the batch.
	auto TestInstances = [this, Batched](const TCHAR* InWhen, FSceneDecalTransforms const& InTransforms)
	{
		const float PrimitiveDeterminant = float(InTransforms.PrimitiveToWorld.Determinant());
		TestTrue(*FString::Printf(TEXT("%s: the renderer has the batch"), InWhen), InTransforms.bFound && PrimitiveDeterminant != 0.0f);
		TestEqual(*FString::Printf(TEXT("%s: the renderer has every instance of the batch"), InWhen), InTransforms.InstanceToWorld.Num(), Batched->GetNumInstances());
		for (int32 Index = 0; Index < InTransforms.InstanceToWorld.Num(); ++Index)
		{
			const float InstanceDeterminant = float(InTransforms.InstanceToWorld[Index].Determinant());
			TestTrue(*FString::Printf(TEXT("%s: instance %d is not mirrored relative to its primitive"), InWhen, Index), InstanceDeterminant * PrimitiveDeterminant > 0.0f);
			TestTrue(*FString::Printf(TEXT("%s: instance %d is mirrored in world space"), InWhen, Index), InstanceDeterminant < 0.0f);
		}
	};

	TestInstances(TEXT("Created"), ReadSceneDecalTransforms(World, Scene, Batched->GetPrimitiveSceneId()));

	FDecalDesc MovedDesc = MakeDesc(Material, Origin + FVector(0.0, 500.0, 0.0));
	MovedDesc.TransformWithDecalScale.SetScale3D(FVector(64.0, -128.0, 128.0));
	TArray<FDecalInstance> Moved;
	Moved.Add(MakeInstance(MovedDesc, Origin, 0.0f));
	Batched->UpdateInstances(2, MoveTemp(Moved));
	TestInstances(TEXT("Updated in place"), ReadSceneDecalTransforms(World, Scene, Batched->GetPrimitiveSceneId()));

	FDecalPrimitive::RemoveAndDelete(Batched);
	ReadSceneDecals(World, Scene);
	World->DestroyWorld(false);
	return true;
}

#endif
