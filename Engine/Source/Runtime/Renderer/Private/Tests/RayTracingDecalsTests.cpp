// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/DecalComponent.h"
#include "Decals/DecalSceneExtension.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MaterialShared.h"
#include "Materials/MaterialRenderProxy.h"
#include "Misc/AutomationTest.h"
#include "PathTracing.h"
#include "PathTracingOutputInvalidateReason.h"
#include "PrimitiveSceneInfo.h"
#include "RayTracing/RayTracingDecals.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "SceneData.h"
#include "ScenePrivate.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "StateStream/StateStreamGameInterface.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && RHI_RAYTRACING

namespace UE::RayTracingDecalsTests
{
	/** The decal primitive's scene proxy, or null when the decal has no render state. */
	FDecalSceneProxy* GetDecalProxy(UDecalComponent const* InDecal)
	{
		return static_cast<FDecalSceneProxy*>(InDecal->GetSceneData().SceneProxy);
	}

	/** A game world whose scene update can be run and inspected on the render thread. */
	class FTestScene
	{
	public:
		FTestScene()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("RayTracingDecalsTestWorld"));
			Scene = World && World->Scene ? World->Scene->GetRenderScene() : nullptr;
		}

		~FTestScene()
		{
			if (World)
			{
				World->DestroyWorld(false);
			}
		}

		bool IsValid() const
		{
			return Scene != nullptr;
		}

		/** Sends the pending game thread updates, runs the scene update, then InFunction on the render thread. */
		void Update(TFunction<void(FScene&)> InFunction = nullptr)
		{
			World->SendAllEndOfFrameUpdates();
			// The scene update must not run inside a render command pipe replay.
			UE::RenderCommandPipe::FSyncScope SyncScope;
			FScene* LocalScene = Scene;
			ENQUEUE_SCENE_UPDATE(FRayTracingDecalsTestUpdate, LocalScene)(
				[LocalScene, InFunction](FRHICommandListImmediate& RHICmdList)
				{
					{
						FRDGBuilder GraphBuilder(RHICmdList);
						SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
						LocalScene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
						GraphBuilder.Execute();
					}
					if (InFunction)
					{
						InFunction(*LocalScene);
					}
				});
			FlushRenderingCommands();
		}

		uint32 ReadInvalidationCounter() const
		{
			return Scene->GetExtension<FPathTracingSceneExtension>().GetInvalidationCounter();
		}

		UDecalComponent* AddDecal(UMaterialInterface* InMaterial, const int32 InSortOrder, FVector const& InLocation)
		{
			UDecalComponent* Decal = NewObject<UDecalComponent>(World);
			Decal->DecalSize = FVector(64.0f, 128.0f, 128.0f);
			Decal->SortOrder = InSortOrder;
			Decal->SetDecalMaterial(InMaterial);
			Decal->SetWorldLocation(InLocation);
			Decal->RegisterComponentWithWorld(World);
			return Decal;
		}

		UWorld* World = nullptr;
		FScene* Scene = nullptr;
	};
}

/**
 * Adding, moving and removing a decal primitive invalidates path traced output. The path tracer restarts its accumulation when the counter changes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRayTracingDecalsInvalidationTest, "System.Renderer.Decals.PathTracer.Invalidation", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FRayTracingDecalsInvalidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::RayTracingDecalsTests;

	FTestScene TestScene;
	if (!TestTrue(TEXT("Render scene"), TestScene.IsValid()))
	{
		return false;
	}

	if (!PathTracing::IsOutputInvalidateAllowed(PathTracing::EInvalidateReason::Uncategorized))
	{
		AddInfo(TEXT("Path traced output invalidation is disabled, nothing to test."));
		return true;
	}

	TestScene.Update();
	const uint32 CounterBefore = TestScene.ReadInvalidationCounter();

	UDecalComponent* Decal = TestScene.AddDecal(nullptr, 0, FVector::ZeroVector);
	TestScene.Update();
	const uint32 CounterAfterAdd = TestScene.ReadInvalidationCounter();
	TestTrue(TEXT("Adding a decal invalidates path traced output"), CounterAfterAdd > CounterBefore);

	Decal->SetWorldLocation(FVector(100.0f, 0.0f, 0.0f));
	TestScene.Update();
	const uint32 CounterAfterMove = TestScene.ReadInvalidationCounter();
	TestTrue(TEXT("Moving a decal invalidates path traced output"), CounterAfterMove > CounterAfterAdd);

	// Nothing changed, no restart.
	TestScene.Update();
	TestEqual(TEXT("An idle frame does not invalidate path traced output"), TestScene.ReadInvalidationCounter(), CounterAfterMove);

	// Colour and fade screen size are in the per-instance payload extension, updated in place. Both change the path traced image, so a
	// change must restart the accumulation, as the former re-register did.
	Decal->SetDecalColor(FLinearColor(0.25f, 0.5f, 1.0f, 1.0f));
	TestScene.Update();
	const uint32 CounterAfterColor = TestScene.ReadInvalidationCounter();
	TestTrue(TEXT("Changing a decal's colour invalidates path traced output"), CounterAfterColor > CounterAfterMove);

	Decal->SetFadeScreenSize(0.5f);
	TestScene.Update();
	const uint32 CounterAfterFadeScreenSize = TestScene.ReadInvalidationCounter();
	TestTrue(TEXT("Changing a decal's fade screen size invalidates path traced output"), CounterAfterFadeScreenSize > CounterAfterColor);

	Decal->UnregisterComponent();
	TestScene.Update();
	TestTrue(TEXT("Removing a decal invalidates path traced output"), TestScene.ReadInvalidationCounter() > CounterAfterFadeScreenSize);

	Decal->DestroyComponent();
	return true;
}

/**
 * The path tracer decal list comes from the decal scene extension: one entry per decal instance, its GPUScene instance
 * ID, in decal sort order, and one callable shader slot per decal material (not per decal).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRayTracingDecalsListTest, "System.Renderer.Decals.PathTracer.DecalList", EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI)
bool FRayTracingDecalsListTest::RunTest(const FString& Parameters)
{
	using namespace UE::RayTracingDecalsTests;

	FTestScene TestScene;
	if (!TestTrue(TEXT("Render scene"), TestScene.IsValid()))
	{
		return false;
	}

	UMaterial* DefaultDecalMaterial = UMaterial::GetDefaultMaterial(MD_DeferredDecal);
	UMaterialInstanceDynamic* OtherMaterial = UMaterialInstanceDynamic::Create(DefaultDecalMaterial, TestScene.World);

	// Sort orders out of registration order, two materials.
	constexpr int32 NumDecals = 6;
	const int32 SortOrders[NumDecals] = { 3, -2, 0, 7, 1, -5 };
	TArray<UDecalComponent*> Decals;
	for (int32 Index = 0; Index < NumDecals; ++Index)
	{
		UMaterialInterface* Material = (Index % 2) ? static_cast<UMaterialInterface*>(OtherMaterial) : static_cast<UMaterialInterface*>(DefaultDecalMaterial);
		Decals.Add(TestScene.AddDecal(Material, SortOrders[Index], FVector(200.0f * Index, 0.0f, 0.0f)));
	}

	int32 NumMaterials = 0;
	int32 ExpectedNumMaterials = 0;
	TArray<FUintVector2> ListedDecals;
	TArray<int32> ExpectedSortOrders;
	TArray<uint32> ExpectedInstanceIds;
	int32 NumSlotMismatches = 0;
	int32 NumCallableDecals = 0;
	int32 NumCallableSlotErrors = 0;
	TestScene.Update([&](FScene& Scene)
		{
			FRayTracingDecalList List;
			GatherRayTracingDecals(Scene, nullptr, Scene.GetFeatureLevel(), false, List);
			NumMaterials = List.Materials.Num();
			ListedDecals = List.Decals;

			// Each decal's instance in sort order (all sort orders differ, so the order is the sort order), and the
			// materials that shade the decals (a material still compiling shades with its fallback, decals sharing
			// the shading material share the slot).
			TArray<TPair<int32, uint32>> Expected;
			TSet<FMaterialRenderProxy const*> ShadingMaterials;
			TMap<uint32, FMaterialRenderProxy const*> ShadingMaterialByInstance;
			for (UDecalComponent* Decal : Decals)
			{
				FDecalSceneProxy const* Proxy = GetDecalProxy(Decal);
				FPrimitiveSceneInfo const* PrimitiveSceneInfo = Proxy ? Proxy->GetPrimitiveSceneInfo() : nullptr;
				if (PrimitiveSceneInfo)
				{
					Expected.Add({ Proxy->GetSortOrder(), uint32(PrimitiveSceneInfo->GetInstanceSceneDataOffset()) });
					FMaterialRenderProxy const* ShadingMaterial = Proxy->GetDecalMaterialRenderProxy();
					ShadingMaterial->GetMaterialWithFallback(Scene.GetFeatureLevel(), ShadingMaterial);
					ShadingMaterials.Add(ShadingMaterial);
					ShadingMaterialByInstance.Add(uint32(PrimitiveSceneInfo->GetInstanceSceneDataOffset()), ShadingMaterial);
				}
			}

			// A decal's slot holds the material that shades it.
			for (FUintVector2 const& Entry : List.Decals)
			{
				FMaterialRenderProxy const* const* ShadingMaterial = ShadingMaterialByInstance.Find(Entry.X);
				if (!ShadingMaterial || !List.Materials.IsValidIndex(Entry.Y) || List.Materials[Entry.Y].MaterialProxy != *ShadingMaterial)
				{
					++NumSlotMismatches;
				}
			}

			// The list the path tracer uses drops the materials without a callable shader (all of them when the project
			// compiles no path tracing shaders) and compacts the slots: every slot is used, by decals of its material.
			FRayTracingDecalList CallableList;
			GatherRayTracingDecals(Scene, nullptr, Scene.GetFeatureLevel(), true, CallableList);
			NumCallableDecals = CallableList.Decals.Num();
			TBitArray<> UsedSlots(false, CallableList.Materials.Num());
			for (FUintVector2 const& Entry : CallableList.Decals)
			{
				FMaterialRenderProxy const* const* ShadingMaterial = ShadingMaterialByInstance.Find(Entry.X);
				if (!ShadingMaterial || !CallableList.Materials.IsValidIndex(Entry.Y) || CallableList.Materials[Entry.Y].MaterialProxy != *ShadingMaterial)
				{
					++NumCallableSlotErrors;
					continue;
				}
				UsedSlots[Entry.Y] = true;
			}
			NumCallableSlotErrors += CallableList.Materials.Num() - UsedSlots.CountSetBits();
			ExpectedNumMaterials = ShadingMaterials.Num();
			Expected.Sort([](TPair<int32, uint32> const& A, TPair<int32, uint32> const& B) { return A.Key < B.Key; });
			for (TPair<int32, uint32> const& Pair : Expected)
			{
				ExpectedSortOrders.Add(Pair.Key);
				ExpectedInstanceIds.Add(Pair.Value);
			}
		});

	AddInfo(FString::Printf(TEXT("%d decals, %d shading materials, %d callable slots"), ListedDecals.Num(), ExpectedNumMaterials, NumMaterials));
	TestTrue(TEXT("At least one shading material"), ExpectedNumMaterials >= 1);
	TestEqual(TEXT("One callable slot per shading material"), NumMaterials, ExpectedNumMaterials);
	TestEqual(TEXT("One list entry per decal"), ListedDecals.Num(), NumDecals);
	TestEqual(TEXT("Every decal has a primitive"), ExpectedInstanceIds.Num(), NumDecals);
	if (ListedDecals.Num() == ExpectedInstanceIds.Num())
	{
		for (int32 Index = 0; Index < ListedDecals.Num(); ++Index)
		{
			TestEqual(FString::Printf(TEXT("Entry %d is the decal with sort order %d"), Index, ExpectedSortOrders[Index]), ListedDecals[Index].X, ExpectedInstanceIds[Index]);
			TestTrue(FString::Printf(TEXT("Entry %d has a valid material slot"), Index), ListedDecals[Index].Y < uint32(NumMaterials));
		}
	}

	TestEqual(TEXT("Every decal's slot holds its shading material"), NumSlotMismatches, 0);
	TestTrue(TEXT("Requiring a callable shader only drops decals"), NumCallableDecals <= ListedDecals.Num());
	TestEqual(TEXT("With a callable shader required, slots are compact and hold their decals' shading material"), NumCallableSlotErrors, 0);

	// Decals of the same shading material share their slot: six decals, at most two slots.
	if (ListedDecals.Num() == NumDecals)
	{
		TSet<uint32> Slots;
		for (FUintVector2 const& Entry : ListedDecals)
		{
			Slots.Add(Entry.Y);
		}
		TestEqual(TEXT("Decals use one slot per shading material"), Slots.Num(), ExpectedNumMaterials);
	}

	for (UDecalComponent* Decal : Decals)
	{
		Decal->DestroyComponent();
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING && RHI_RAYTRACING
