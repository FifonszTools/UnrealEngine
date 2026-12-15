// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ===================================================================================================================================
// UPackedMesh stress - Test Suite (SceneGraph.PackedMesh.Stress)
//
// Stress suite (StressFilter): entity count versus packed mesh cost, and descriptor table scaling.
// Left out of the default automation filter, so a run of every SceneGraph test does not pay for it; run it on demand
// with "Automation SetFilter Stress; RunTests SceneGraph.PackedMesh.Stress".
// Fixture: game test world with cube grids of 1000 to 200000 instances; loop-generated N names.
//
// Tests (4):
// +-------+---------------------------------+----------------------------------------------------------+-------+--------------------+
// | Group | Test                            | What it verifies                                         | World | Packed mesh        |
// +-------+---------------------------------+----------------------------------------------------------+-------+--------------------+
// | 1     | EntitiesVersusPackedMesh.N1000  | 1000 entities vs packed mesh -> 1 prim, 10x fewer UObjs  | Game  | Builder, transient |
// | 1     | EntitiesVersusPackedMesh.N10000 | 10000 entities vs packed mesh -> 1 prim, 10x fewer UObjs | Game  | Builder, transient |
// +-------+---------------------------------+----------------------------------------------------------+-------+--------------------+
// | 2     | DescriptorTable.N200000         | 200k shared vs per-instance table -> same hash+batches   | Game  | Builder, transient |
// +-------+---------------------------------+----------------------------------------------------------+-------+--------------------+
// | 3     | PackedMeshOnlyAtScale.N100000   | 100000-cube packed mesh added to scene -> 1 entity       | Game  | Builder, transient |
// +-------+---------------------------------+----------------------------------------------------------+-------+--------------------+
//
// ===================================================================================================================================

#include "Assets/AssetTypes.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityTypes.h"
#include "HAL/PlatformTime.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "Logging/LogMacros.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshTestHelpers.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "TransformEntityComponent.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

DEFINE_LOG_CATEGORY_STATIC(LogPackedMeshStress, Log, All);

namespace FPackedMeshStressTests
{
	using namespace UE::PackedMeshTests;

	struct FStressResult
	{
		int32 NumEntities = 0;
		int32 NumUObjectsDelta = 0;
		int32 NumPrimitives = 0;
		int32 NumInstances = 0;
		double BuildSeconds = 0.0;
		double AddToSceneSeconds = 0.0;
	};

	/** Root and every entity under it. */
	static int32 CountEntitiesFrom(verse::entity& Root)
	{
		int32 NumEntities = 0;
		FForEachEntityHelper::ForEachEntityAndDescendants(&Root, [&NumEntities](TNotNull<verse::entity*>)
		{
			++NumEntities;
			return true;
		});
		return NumEntities;
	}

	struct FDescriptorTableResult
	{
		int32 NumTableEntries = 0;
		int32 NumBatches = 0;
		uint64 SourceHash = 0;
	};

	BEGIN_DEFINE_SPEC(FPackedMeshStressSpec, "SceneGraph.PackedMesh.Stress", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::StressFilter)
		TUniquePtr<FEntityTestHelpers::FEntityTestContext> TestContext;
		UWorld* World = nullptr;
		UStaticMesh* Cube = nullptr;

		TArray<FTransform> GridTransforms(int32 Count)
		{
			TArray<FTransform> Transforms;
			Transforms.Reserve(Count);
			const int32 Side = FMath::CeilToInt(FMath::Sqrt(static_cast<float>(Count)));
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Transforms.Add(FTransform(FQuat::Identity, FVector(200.0 * (Index % Side), 200.0 * (Index / Side), 0.0)));
			}
			return Transforms;
		}

		/** N entities, each with a transform and a cube mesh component, under one root. */
		FStressResult RunEntities(int32 Count)
		{
			FStressResult Result;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			const int32 ObjectsBefore = GUObjectArray.GetObjectArrayNumMinusAvailable();
			const double BuildStart = FPlatformTime::Seconds();

			verse::entity* Root = NewObject<verse::entity>(World, NAME_None, RF_Transient);
			verse::transform_component* RootTransform = NewObject<verse::transform_component>(Root, NAME_None, RF_Transient);
			TArray<TNotNull<verse::component*>, TInlineAllocator<1>> RootComponents;
			RootComponents.Add(RootTransform);
			Root->AddComponentsNative(RootComponents);

			TArray<verse::mesh_component*> MeshComponents;
			for (const FTransform& Transform : GridTransforms(Count))
			{
				verse::entity* Child = Root->CreateEntityNative();
				verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Child, NAME_None, RF_Transient);
				verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Child, NAME_None, RF_Transient);
				verse::mesh* MeshAsset = NewObject<verse::mesh>(MeshComponent, NAME_None, RF_Transient);
				MeshAsset->SetAssetPath(TEXT("/Engine/BasicShapes/Cube.Cube"));
				MeshComponent->Mesh.Init(MeshAsset, MeshComponent);
				TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
				Components.Add(TransformComponent);
				Components.Add(MeshComponent);
				Child->AddComponentsNative(Components);
				TransformComponent->SetLocalFTransform(Transform);
				MeshComponents.Add(MeshComponent);
			}
			Result.BuildSeconds = FPlatformTime::Seconds() - BuildStart;

			const double AddStart = FPlatformTime::Seconds();
			FEntityAutomationAccess::NotifyInitialize(Root, World);
			FEntityAutomationAccess::NotifyAddedToScene(Root, World);
			Result.AddToSceneSeconds = FPlatformTime::Seconds() - AddStart;

			Result.NumEntities = CountEntitiesFrom(*Root);
			Result.NumUObjectsDelta = GUObjectArray.GetObjectArrayNumMinusAvailable() - ObjectsBefore;
			for (verse::mesh_component* MeshComponent : MeshComponents)
			{
				Result.NumPrimitives += CountPrimitives(*MeshComponent);
			}
			Result.NumInstances = Count;

			FEntityTestHelpers::RemoveTedsEntityData(Root);
			FEntityAutomationAccess::Shutdown(Root, World);
			return Result;
		}

		/** One entity with one mesh component on a packed mesh of N cubes. */
		FStressResult RunPackedMesh(int32 Count)
		{
			FStressResult Result;
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			const int32 ObjectsBefore = GUObjectArray.GetObjectArrayNumMinusAvailable();
			const double BuildStart = FPlatformTime::Seconds();

			UPackedMesh* PackedMesh = BuildPackedMesh(World, Cube, GridTransforms(Count));
			if (PackedMesh == nullptr)
			{
				AddError(TEXT("RunPackedMesh: packed mesh build failed"));
				return Result;
			}
			FPackedMeshEntity Subject = MakePackedMeshEntity(*World, PackedMesh);
			Result.BuildSeconds = FPlatformTime::Seconds() - BuildStart;

			const double AddStart = FPlatformTime::Seconds();
			AddToScene(Subject, *World);
			Result.AddToSceneSeconds = FPlatformTime::Seconds() - AddStart;

			Result.NumEntities = CountEntitiesFrom(*Subject.Entity);
			Result.NumUObjectsDelta = GUObjectArray.GetObjectArrayNumMinusAvailable() - ObjectsBefore;
			Result.NumPrimitives = CountPrimitives(*Subject.MeshComponent);
			Result.NumInstances = PackedMesh->GetNumInstances();

			Shutdown(Subject, *World);
			return Result;
		}

		/**
		 * One packed mesh of Count cubes whose descriptors take two values. With bAddPerInstance, every instance adds its
		 * descriptor through AddDescriptor on its own, the way a producer that applies a per-point override attribute or
		 * converts one entity at a time does; otherwise the two values are added once and shared.
		 */
		FDescriptorTableResult RunTwoValueDescriptors(int32 Count, bool bAddPerInstance)
		{
			const TArray<FTransform> Transforms = GridTransforms(Count);
			FSoftISMComponentDescriptor Values[2];
			Values[1].bCastShadow = false;

			const double FillStart = FPlatformTime::Seconds();
			FPackedMeshBuildInput Input;
			Input.Instances.Reserve(Count);
			const int32 SharedIndices[2] = { bAddPerInstance ? INDEX_NONE : Input.AddDescriptor(Values[0]), bAddPerInstance ? INDEX_NONE : Input.AddDescriptor(Values[1]) };
			for (int32 Index = 0; Index < Count; ++Index)
			{
				FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
				Instance.Mesh = Cube;
				Instance.Transform = Transforms[Index];
				Instance.DescriptorIndex = bAddPerInstance ? Input.AddDescriptor(Values[Index % 2]) : SharedIndices[Index % 2];
			}
			const double FillSeconds = FPlatformTime::Seconds() - FillStart;

			const double HashStart = FPlatformTime::Seconds();
			const uint64 SourceHash = FPackedMeshBuilder::ComputeSourceHash(Input);
			const double HashSeconds = FPlatformTime::Seconds() - HashStart;

			const double BuildStart = FPlatformTime::Seconds();
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, GetTransientPackage());
			const double BuildSeconds = FPlatformTime::Seconds() - BuildStart;

			FDescriptorTableResult Result;
			Result.NumTableEntries = Input.DescriptorTable.Num();
			Result.NumBatches = PackedMesh != nullptr ? PackedMesh->Batches.Num() : 0;
			Result.SourceHash = SourceHash;
			const double TableMegabytes = static_cast<double>(Input.DescriptorTable.GetAllocatedSize()) / (1024.0 * 1024.0);
			UE_LOGF(LogPackedMeshStress, Display, "%ls N=%d tableEntries=%d tableMB=%.1f batches=%d fill=%.3fs sourceHash=%.3fs build=%.3fs", bAddPerInstance ? TEXT("PerInstanceDescriptors") : TEXT("SharedDescriptors"), Count, Result.NumTableEntries, TableMegabytes, Result.NumBatches, FillSeconds, HashSeconds, BuildSeconds);
			return Result;
		}

		void Report(const TCHAR* Label, int32 Count, const FStressResult& Result)
		{
			UE_LOGF(LogPackedMeshStress, Display, "%ls N=%d entities=%d uobjects=%d primitives=%d build=%.3fs addToScene=%.3fs", Label, Count, Result.NumEntities, Result.NumUObjectsDelta, Result.NumPrimitives, Result.BuildSeconds, Result.AddToSceneSeconds);
		}
	END_DEFINE_SPEC(FPackedMeshStressSpec)

	void FPackedMeshStressSpec::Define()
	{
		BeforeEach([this]()
		{
			TestContext = MakeUnique<FEntityTestHelpers::FEntityTestContext>(EWorldType::Game);
			World = TestContext->TestWorld;
			Cube = LoadCube();
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(true);
		});

		AfterEach([this]()
		{
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(false);
			World = nullptr;
			Cube = nullptr;
			TestContext.Reset();
		});

		Describe("EntitiesVersusPackedMesh", [this]()
		{
			for (int32 Count : { 1000, 10000 })
			{
				It(*FString::Printf(TEXT("N%d"), Count), [this, Count]()
				{
					const FStressResult Entities = RunEntities(Count);
					Report(TEXT("Entities"), Count, Entities);
					const FStressResult PackedMesh = RunPackedMesh(Count);
					Report(TEXT("PackedMesh"), Count, PackedMesh);

					ENTITY_TEST_EQUAL(TEXT("Packed mesh needs one entity"), 1, PackedMesh.NumEntities);
					ENTITY_TEST_EQUAL(TEXT("Entities need one entity per mesh under one root"), Count + 1, Entities.NumEntities);
					ENTITY_TEST_EQUAL(TEXT("Packed mesh registers one primitive for one batch"), 1, PackedMesh.NumPrimitives);
					ENTITY_TEST_EQUAL(TEXT("Packed mesh holds every instance"), Count, PackedMesh.NumInstances);
					ENTITY_TEST_EQUAL(TEXT("Entities register one primitive each"), Count, Entities.NumPrimitives);
					ENTITY_TEST_TRUE(TEXT("Entities allocate at least one UObject"), Entities.NumUObjectsDelta > 0);
					ENTITY_TEST_TRUE(TEXT("Packed mesh allocates at least one UObject"), PackedMesh.NumUObjectsDelta > 0);
					ENTITY_TEST_TRUE(TEXT("Packed mesh allocates far fewer UObjects"), PackedMesh.NumUObjectsDelta * 10 < Entities.NumUObjectsDelta);
				});
			}
		});

		// The builder bakes, hashes and loads the references of every table entry, so a producer adding one descriptor per
		// instance pays that per instance even when the values repeat; this measures it against the same values added once
		// and shared, which is why producers share entries.
		Describe("DescriptorTable", [this]()
		{
			It(TEXT("N200000"), [this]()
			{
				const FDescriptorTableResult Shared = RunTwoValueDescriptors(200000, false);
				const FDescriptorTableResult PerInstance = RunTwoValueDescriptors(200000, true);
				ENTITY_TEST_EQUAL(TEXT("Two batches, one per descriptor value"), 2, Shared.NumBatches);
				ENTITY_TEST_EQUAL(TEXT("Both producers bake the same batches"), Shared.NumBatches, PerInstance.NumBatches);
				ENTITY_TEST_EQUAL(TEXT("Both producers get the same source hash"), Shared.SourceHash, PerInstance.SourceHash);
			});
		});

		// Direct-Build path at a scale large enough to expose per-instance descriptor copy or hashing overhead if it regresses.
		Describe("PackedMeshOnlyAtScale", [this]()
		{
			It(TEXT("N100000"), [this]()
			{
				const FStressResult PackedMesh = RunPackedMesh(100000);
				Report(TEXT("PackedMesh"), 100000, PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Packed mesh needs one entity"), 1, PackedMesh.NumEntities);
				ENTITY_TEST_EQUAL(TEXT("Packed mesh registers one primitive for one batch"), 1, PackedMesh.NumPrimitives);
				ENTITY_TEST_EQUAL(TEXT("Packed mesh holds every instance"), 100000, PackedMesh.NumInstances);
			});
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
