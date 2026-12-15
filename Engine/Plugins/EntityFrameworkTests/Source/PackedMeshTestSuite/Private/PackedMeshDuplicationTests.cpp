// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// =====================================================================================================================================================================
// UPackedMesh duplication - Test Suite (SceneGraph.PackedMesh.Duplication)
//
// Covers how an entity-inlined packed mesh behaves when its world is duplicated for PIE or as a copy.
// Fixture: editor world with a packed mesh entity, inlined packed mesh and mesh_component wrapper.
// Editor context only: duplicating a world for PIE or as an editor copy is an editor workflow.
//
// Tests (3):
// +-------+------------------------------------------------------------------+-----------------------------------------------------+---------------+------------------+
// | Group | Test                                                             | What it verifies                                    | World         | Packed mesh      |
// +-------+------------------------------------------------------------------+-----------------------------------------------------+---------------+------------------+
// | 1     | CopiesThePackedMeshForAPIEDuplicate                              | PIE duplicate -> own mesh copy, 3 instances kept    | Editor -> PIE | Builder, inlined |
// | 1     | CopiesThePackedMeshForAnEditorDuplicate                          | Editor duplicate -> own mesh copy, 3 instances kept | Editor        | Builder, inlined |
// | 1     | KeepsABatchsPawnIgnoringCollisionResponseAcrossAnEditorDuplicate | Editor duplicate -> block default, Pawn ignore kept | Editor        | Builder, inlined |
// +-------+------------------------------------------------------------------+-----------------------------------------------------+---------------+------------------+
//
// =====================================================================================================================================================================

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/CollisionProfile.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "Internationalization/Text.h"
#include "LevelEntity.h"
#include "Math/Transform.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshTestHelpers.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "PhysicsEngine/BodyInstance.h"
#include "TransformEntityComponent.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "VersePackedMesh.h"

#if WITH_EDITOR
#include "PackageTools.h"
#endif

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

namespace FPackedMeshDuplicationTests
{
	BEGIN_DEFINE_SPEC(FPackedMeshDuplicationSpec, "SceneGraph.PackedMesh.Duplication", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		UStaticMesh* CubeMesh = nullptr;
		FString PackageName;
		UPackage* WorldPackage = nullptr;
		UWorld* World = nullptr;
		UPackage* DuplicatePackage = nullptr;
		UWorld* DuplicateWorld = nullptr;
		UPackage* AssetPackage = nullptr;

		/** A packed mesh entity under the level entity referencing a standalone UPackedMesh asset. */
		verse::entity* MakeStandalonePackedMeshEntity(int32 NumInstances)
		{
			ULevel* Level = World->PersistentLevel;
			ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(Level);
			verse::entity* LevelEntity = LevelEntityActor->GetLevelEntity();
			verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(LevelEntity, verse::entity::StaticClass(), FName("PackedMeshEntity"));
			const FTransform EntityLocalTransform = FTransform::Identity;
			UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
			LevelEntityActor->AddEntity(PackedMeshEntity);

			AssetPackage = CreatePackage(*(PackageName + TEXT("_PackedMeshAsset")));
			AssetPackage->MarkAsFullyLoaded();

			TArray<FTransform> Transforms;
			for (int32 Index = 0; Index < NumInstances; ++Index)
			{
				Transforms.Add(FTransform(FQuat::Identity, FVector(200.0 * Index, 0.0, 0.0)));
			}
			UPackedMesh* PackedMesh = UE::PackedMeshTests::BuildPackedMesh(AssetPackage, CubeMesh, Transforms);
			if (PackedMesh == nullptr)
			{
				return nullptr;
			}

			verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(PackedMeshEntity, NAME_None, RF_Transactional);
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
			Wrapper->SetAssetPath(PackedMesh->GetPathName());
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
			MeshComponent->Mesh.Init(Wrapper, MeshComponent);
			UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent);
			return PackedMeshEntity;
		}

		/** Same shape as MakeStandalonePackedMeshEntity, with an explicit per-channel collision override. */
		verse::entity* MakeCollisionPackedMeshEntity()
		{
			ULevel* Level = World->PersistentLevel;
			ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(Level);
			verse::entity* LevelEntity = LevelEntityActor->GetLevelEntity();
			verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(LevelEntity, verse::entity::StaticClass(), FName("PackedMeshEntity"));
			const FTransform EntityLocalTransform = FTransform::Identity;
			UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
			LevelEntityActor->AddEntity(PackedMeshEntity);

			AssetPackage = CreatePackage(*(PackageName + TEXT("_CollisionPackedMeshAsset")));
			AssetPackage->MarkAsFullyLoaded();

			FPackedMeshBuildInput Input;
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = CubeMesh;
			Instance.Transform = FTransform::Identity;
			FSoftISMComponentDescriptor Descriptor;
			Descriptor.bUseDefaultCollision = false;
			Descriptor.BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Descriptor.BodyInstance.SetResponseToChannel(ECC_Pawn, ECR_Ignore);
			Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, AssetPackage);
			if (PackedMesh == nullptr)
			{
				return nullptr;
			}

			verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(PackedMeshEntity, NAME_None, RF_Transactional);
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
			Wrapper->SetAssetPath(PackedMesh->GetPathName());
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
			MeshComponent->Mesh.Init(Wrapper, MeshComponent);
			UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent);
			return PackedMeshEntity;
		}

		/**
		 * Duplicates the authored world the way UWorld::DuplicateWorldForPIE and CreatePIEWorldByDuplication do, minus the
		 * play-in-editor id override: it expects a PIE world context, which no test session has.
		 */
		UWorld* DuplicateWorldForPIE()
		{
			const int32 PIEInstanceID = 0;

			const FString PIEPackageName = UWorld::ConvertToPIEPackageName(PackageName, PIEInstanceID);
			const FName PIEPackageFName(*PIEPackageName);
			UWorld::WorldTypePreLoadMap.FindOrAdd(PIEPackageFName) = EWorldType::PIE;

			DuplicatePackage = CreatePackage(*PIEPackageName);
			DuplicatePackage->SetPackageFlags(PKG_PlayInEditor | PKG_NewlyCreated);
			DuplicatePackage->SetPIEInstanceID(PIEInstanceID);
			DuplicatePackage->MarkAsFullyLoaded();

			DuplicateWorld = UWorld::GetDuplicatedWorldForPIE(World, DuplicatePackage, PIEInstanceID);
			UWorld::WorldTypePreLoadMap.Remove(PIEPackageFName);
			if (DuplicateWorld != nullptr)
			{
				DuplicateWorld->ClearFlags(RF_Standalone);
			}
			return DuplicateWorld;
		}

		/** Duplicates the authored world as an editor copy, the mode Save As and level duplication use. */
		UWorld* DuplicateWorldAsEditorCopy()
		{
			DuplicatePackage = CreatePackage(*(PackageName + TEXT("_Copy")));
			DuplicatePackage->MarkAsFullyLoaded();

			FObjectDuplicationParameters Parameters(World, DuplicatePackage);
			Parameters.DestName = World->GetFName();
			Parameters.DuplicateMode = EDuplicateMode::Normal;
			DuplicateWorld = Cast<UWorld>(StaticDuplicateObjectEx(Parameters));
			if (DuplicateWorld != nullptr)
			{
				DuplicateWorld->ClearFlags(RF_Standalone);
			}
			return DuplicateWorld;
		}

		static verse::entity* FindPackedMeshEntity(const UWorld* InWorld)
		{
			const ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(InWorld->PersistentLevel);
			if (LevelEntityActor == nullptr)
			{
				return nullptr;
			}

			verse::entity* Found = nullptr;
			ForEachObjectWithOuter(LevelEntityActor->GetLevelEntity(), [&Found](UObject* Object)
			{
				if (Found == nullptr && Object->GetName().StartsWith(TEXT("PackedMeshEntity")))
				{
					Found = Cast<verse::entity>(Object);
				}
			}, EGetObjectsFlags::None);
			return Found;
		}

		static int32 CountInlinedPackedMeshes(const verse::entity* Entity)
		{
			int32 Count = 0;
			ForEachObjectWithOuter(Entity, [&Count](UObject* Object)
			{
				if (Object->IsA<UPackedMesh>())
				{
					++Count;
				}
			}, EGetObjectsFlags::IncludeNestedObjects);
			return Count;
		}

		static UPackedMesh* ResolvePackedMesh(const verse::entity* Entity)
		{
			const verse::mesh_component* MeshComponent = Entity->GetComponentByType<verse::mesh_component>();
			return MeshComponent != nullptr ? Cast<UPackedMesh>(MeshComponent->GetUEAsset()) : nullptr;
		}
	END_DEFINE_SPEC(FPackedMeshDuplicationSpec)

	void FPackedMeshDuplicationSpec::Define()
	{
		BeforeEach([this]()
		{
			CubeMesh = UE::PackedMeshTests::LoadCube();

			static int32 Counter = 0;
			PackageName = FString::Printf(TEXT("/Temp/PackedMeshDuplication/World%d"), Counter++);
			WorldPackage = CreatePackage(*PackageName);
			WorldPackage->MarkAsFullyLoaded();
			World = UWorld::CreateWorld(EWorldType::Editor, false, TEXT("PackedMeshDuplicationWorld"), WorldPackage, /*bAddToRoot*/ false);
			World->SetFlags(RF_Public | RF_Standalone);
		});

		AfterEach([this]()
		{
			if (World != nullptr)
			{
				World->DestroyWorld(false);
				World = nullptr;
			}
			DuplicateWorld = nullptr;

			TArray<UPackage*> PackagesToUnload;
			if (WorldPackage != nullptr)
			{
				PackagesToUnload.Add(WorldPackage);
			}
			if (DuplicatePackage != nullptr)
			{
				PackagesToUnload.Add(DuplicatePackage);
			}
			if (AssetPackage != nullptr)
			{
				PackagesToUnload.Add(AssetPackage);
			}
			if (!PackagesToUnload.IsEmpty())
			{
				FText ErrorMessage;
				UPackageTools::UnloadPackages(PackagesToUnload, ErrorMessage, /*bUnloadDirtyPackages*/ true);
			}
			WorldPackage = nullptr;
			DuplicatePackage = nullptr;
			AssetPackage = nullptr;
		});

		It("ResolvesTheStandalonePackedMeshForAPIEDuplicate", [this]()
		{
			verse::entity* PackedMeshEntity = MakeStandalonePackedMeshEntity(3);
			if (!TestNotNull(TEXT("Packed mesh entity referencing a standalone packed mesh"), PackedMeshEntity))
			{
				return;
			}
			const UPackedMesh* EditorPackedMesh = ResolvePackedMesh(PackedMeshEntity);
			if (!TestNotNull(TEXT("Editor mesh component resolves its standalone packed mesh"), EditorPackedMesh))
			{
				return;
			}

			if (!TestNotNull(TEXT("PIE world"), DuplicateWorldForPIE()))
			{
				return;
			}
			verse::entity* PIEPackedMeshEntity = FindPackedMeshEntity(DuplicateWorld);
			if (!TestNotNull(TEXT("PIE packed mesh entity"), PIEPackedMeshEntity))
			{
				return;
			}

			TestEqual(TEXT("PIE packed mesh entity owns no inlined packed mesh"), CountInlinedPackedMeshes(PIEPackedMeshEntity), 0);
			const UPackedMesh* PIEPackedMesh = ResolvePackedMesh(PIEPackedMeshEntity);
			if (!TestNotNull(TEXT("PIE mesh component resolves the standalone packed mesh"), PIEPackedMesh))
			{
				return;
			}
			TestTrue(TEXT("PIE mesh component resolves the standalone asset"), PIEPackedMesh == EditorPackedMesh && PIEPackedMesh->GetOuter()->IsA<UPackage>());
			TestEqual(TEXT("PIE packed mesh kept its instances"), PIEPackedMesh->GetNumInstances(), 3);
		});

		It("ResolvesTheStandalonePackedMeshForAnEditorDuplicate", [this]()
		{
			verse::entity* PackedMeshEntity = MakeStandalonePackedMeshEntity(3);
			if (!TestNotNull(TEXT("Packed mesh entity referencing a standalone packed mesh"), PackedMeshEntity))
			{
				return;
			}
			const UPackedMesh* EditorPackedMesh = ResolvePackedMesh(PackedMeshEntity);
			if (!TestNotNull(TEXT("Editor mesh component resolves its standalone packed mesh"), EditorPackedMesh))
			{
				return;
			}

			if (!TestNotNull(TEXT("Duplicated world"), DuplicateWorldAsEditorCopy()))
			{
				return;
			}
			verse::entity* DuplicatePackedMeshEntity = FindPackedMeshEntity(DuplicateWorld);
			if (!TestNotNull(TEXT("Duplicated packed mesh entity"), DuplicatePackedMeshEntity))
			{
				return;
			}

			TestEqual(TEXT("Duplicated packed mesh entity owns no inlined packed mesh"), CountInlinedPackedMeshes(DuplicatePackedMeshEntity), 0);
			const UPackedMesh* DuplicatePackedMesh = ResolvePackedMesh(DuplicatePackedMeshEntity);
			if (!TestNotNull(TEXT("Duplicated mesh component resolves the standalone packed mesh"), DuplicatePackedMesh))
			{
				return;
			}
			TestTrue(TEXT("Duplicated mesh component resolves the standalone asset"), DuplicatePackedMesh == EditorPackedMesh && DuplicatePackedMesh->GetOuter()->IsA<UPackage>());
			TestEqual(TEXT("Standalone packed mesh kept its instances"), DuplicatePackedMesh->GetNumInstances(), 3);
		});

		It("KeepsABatchsPawnIgnoringCollisionResponseAcrossAnEditorDuplicate", [this]()
		{
			verse::entity* PackedMeshEntity = MakeCollisionPackedMeshEntity();
			if (!TestNotNull(TEXT("Packed mesh entity with a collision packed mesh"), PackedMeshEntity))
			{
				return;
			}

			if (!TestNotNull(TEXT("Duplicated world"), DuplicateWorldAsEditorCopy()))
			{
				return;
			}
			verse::entity* DuplicatePackedMeshEntity = FindPackedMeshEntity(DuplicateWorld);
			if (!TestNotNull(TEXT("Duplicated packed mesh entity"), DuplicatePackedMeshEntity))
			{
				return;
			}
			UPackedMesh* DuplicatePackedMesh = ResolvePackedMesh(DuplicatePackedMeshEntity);
			if (!TestNotNull(TEXT("Duplicated mesh component resolves a packed mesh"), DuplicatePackedMesh))
			{
				return;
			}
			if (!TestEqual(TEXT("Duplicated packed mesh kept its one batch"), DuplicatePackedMesh->Batches.Num(), 1))
			{
				return;
			}

			const FBodyInstance& DuplicateBody = DuplicatePackedMesh->Batches[0].Descriptor.BodyInstance;
			TestTrue(TEXT("Duplicated batch still blocks the default channel"), DuplicateBody.GetResponseToChannel(ECC_WorldStatic) == ECR_Block);
			TestTrue(TEXT("Duplicated batch still ignores Pawn"), DuplicateBody.GetResponseToChannel(ECC_Pawn) == ECR_Ignore);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
