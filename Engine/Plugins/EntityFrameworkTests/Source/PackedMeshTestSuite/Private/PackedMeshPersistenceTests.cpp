// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ============================================================================================================================================================================================
// UPackedMesh persistence - Test Suite (SceneGraph.PackedMesh.Persistence)
//
// Covers saving and reloading packed meshes inlined in a map or standalone, and their wrapper paths.
// Fixture: transient editor world saved to /Temp under a unique name, fully unloaded, then reloaded from disk.
// Editor context only: UPackageTools::UnloadPackages cannot unload a package outside the editor.
//
// Tests (11):
// +-------+-----------------------------------------------------------------------------------+----------------------------------------------------------+--------+----------------------------+
// | Group | Test                                                                              | What it verifies                                         | World  | Packed mesh                |
// +-------+-----------------------------------------------------------------------------------+----------------------------------------------------------+--------+----------------------------+
// | 1     | KeepsAnInlinedPackedMeshAcrossAMapSaveAndReload                                   | Map save+reload -> inlined mesh kept, no soft path       | Editor | Builder, inlined           |
// | 1     | KeepsResolvingAnInlinedPackedMeshWhoseEntityWasRenamedBeforeTheSave               | Rename entity, save, reload -> mesh still resolves       | Editor | Builder, inlined           |
// | 1     | KeepsTheAssetPathOfAStandalonePackedMeshAcrossAMapSaveAndReload                   | Map save+reload -> standalone path, asset collected      | Editor | Builder, standalone        |
// | 1     | DropsAStandaloneAssetPathWhenAnInlinedPackedMeshIsSetAndKeepsItDroppedWhenCleared | Set inlined then clear -> path dropped and stays empty   | Editor | Builder, inline+standalone |
// | 1     | ClearsARecordedPathOnAnInlinedWrapperOnLoad                                       | Inlined wrapper + stale path, PostLoad -> path cleared   | Editor | Builder, inline+standalone |
// | 1     | DropsTheCachedInlinedPackedMeshWhenAStandaloneStateIsLoadedOverIt                 | Cached inlined mesh, standalone state read -> dropped    | Editor | Builder, inline+standalone |
// | 1     | DropsACachedStandalonePackedMeshWhenAnInlinedStateIsLoadedOverIt                  | Cached standalone, inlined + stale path read -> dropped  | Editor | Builder, inline+standalone |
// | 1     | WarnsWhenAWrapperIsCreatedFromAnArchetypeHoldingAnInlinedPackedMesh               | Instance from archetype with inlined mesh -> none, warns | Editor | Builder, inlined           |
// | 1     | DoesNotWarnForAWrapperCreatedFromItsClassDefaults                                 | Plain wrapper from class defaults, load -> no warning    | Editor | Builder, inlined           |
// | 1     | CompletesAnAsyncLoadOfAnInlinedPackedMesh                                         | AsyncLoad on inlined wrapper -> loaded, delegate once    | Editor | Builder, inlined           |
// | 1     | KeepsABatchsPawnIgnoringCollisionResponseAcrossAnAssetSaveAndReload               | Asset save+reload -> world sweep blocks, Pawn ignored    | Editor | Builder, standalone        |
// +-------+-----------------------------------------------------------------------------------+----------------------------------------------------------+--------+----------------------------+
//
// ============================================================================================================================================================================================

#include "AssetRegistry/AssetData.h"
#include "Assets/AssetTypes.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/CollisionProfile.h"
#include "Engine/Engine.h"
#include "Engine/HitResult.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "Entity.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Text.h"
#include "LevelEntity.h"
#include "Math/Transform.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshTestHelpers.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "Templates/SharedPointer.h"
#include "TransformEntityComponent.h"
#include "UObject/Object.h"
#include "UObject/UObjectArchetypeHelper.h"
#include "UObject/ObjectMacros.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "VersePackedMesh.h"

#if WITH_EDITOR
#include "PackageTools.h"
#endif

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

namespace FPackedMeshPersistenceTests
{
	BEGIN_DEFINE_SPEC(FPackedMeshPersistenceSpec, "SceneGraph.PackedMesh.Persistence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		UStaticMesh* CubeMesh = nullptr;
		FString PackageName;
		FString Filename;
		UPackage* WorldPackage = nullptr;
		UWorld* World = nullptr;
		UPackage* ReloadedPackage = nullptr;
		UPackage* StandaloneAssetPackage = nullptr;
		UPackage* AssetPackage = nullptr;
		FString AssetFilename;

		/**
		 * A packed mesh entity under the level entity, without its packed mesh yet. It joins the level entity through the actor, as editor placement does, so
		 * the actor is persistent and a save exercises the entity's own content alone.
		 */
		verse::entity* ConstructPackedMeshEntity()
		{
			ULevel* Level = World->PersistentLevel;
			ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(Level);
			verse::entity* LevelEntity = LevelEntityActor->GetLevelEntity();
			verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(LevelEntity, verse::entity::StaticClass(), FName("PackedMeshEntity"));
			const FTransform EntityLocalTransform = FTransform::Identity;
			UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
			LevelEntityActor->AddEntity(PackedMeshEntity);
			return PackedMeshEntity;
		}

		/** A standalone packed mesh of one cube in its own package, as a Content Browser asset is; kept in memory only. */
		UPackedMesh* MakeStandalonePackedMesh()
		{
			StandaloneAssetPackage = CreatePackage(*(PackageName + TEXT("_StandaloneAsset")));
			StandaloneAssetPackage->MarkAsFullyLoaded();
			FPackedMeshBuildInput Input;
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = CubeMesh;
			Instance.Transform = FTransform::Identity;
			return FPackedMeshBuilder::Build(Input, StandaloneAssetPackage, TEXT("StandaloneAsset"));
		}

		/** Saves the map with the root selection FEditorFileUtils::SaveWorld uses. */
		bool SaveWorld()
		{
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.bSlowTask = false;
			SaveArgs.bWarnOfLongFilename = false;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			return UPackage::Save(WorldPackage, World, *Filename, SaveArgs).IsSuccessful();
		}

		/** Tears the authored world down completely so the reload cannot be satisfied by objects that never left memory. */
		bool UnloadAuthoredWorld()
		{
			World->DestroyWorld(false);
			GEngine->DestroyWorldContext(World);
			World->MarkAsGarbage();
			World = nullptr;

			FText ErrorMessage;
			const bool bUnloaded = UPackageTools::UnloadPackages({ WorldPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true);
			WorldPackage = nullptr;
			return bUnloaded && FindPackage(nullptr, *PackageName) == nullptr;
		}

		static verse::entity* FindPackedMeshEntity(verse::entity* Parent)
		{
			verse::entity* Found = nullptr;
			ForEachObjectWithOuter(Parent, [&Found](UObject* Object)
			{
				if (Found == nullptr && Object->GetName().StartsWith(TEXT("PackedMeshEntity")))
				{
					Found = Cast<verse::entity>(Object);
				}
			}, EGetObjectsFlags::None);
			return Found;
		}

		/** Sweeps a 10 cm sphere straight down through the origin against Channel; unlike the shared SweepDownAt, the channel is not fixed to ECC_WorldStatic. */
		bool SweepAtOriginOnChannel(ECollisionChannel Channel, FHitResult& OutHit)
		{
			const FVector Start(0.0, 0.0, 500.0);
			const FVector End(0.0, 0.0, -500.0);
			FCollisionQueryParams Params(SCENE_QUERY_STAT(PackedMeshPersistenceTests), /*bInTraceComplex=*/false);
			return World->SweepSingleByChannel(OutHit, Start, End, FQuat::Identity, Channel, FCollisionShape::MakeSphere(10.f), Params);
		}
	END_DEFINE_SPEC(FPackedMeshPersistenceSpec)

	void FPackedMeshPersistenceSpec::Define()
	{
		BeforeEach([this]()
		{
			CubeMesh = UE::PackedMeshTests::LoadCube();

			PackageName = FString::Printf(TEXT("/Temp/PackedMeshPersistence/World_%s"), *FGuid::NewGuid().ToString());
			Filename = FPackageName::LongPackageNameToFilename(PackageName, TEXT(".umap"));
			// A file left behind by an aborted run would make the fresh package look partially loaded, and SavePackage refuses those.
			IFileManager::Get().Delete(*Filename, false, true, true);

			WorldPackage = CreatePackage(*PackageName);
			WorldPackage->MarkAsFullyLoaded();
			// Named after its package like any saved map: a world named otherwise is renamed on load, which would move every
			// object under it away from the paths recorded before the save.
			World = UWorld::CreateWorld(EWorldType::Editor, false, FName(*FPackageName::GetShortName(PackageName)), WorldPackage, /*bAddToRoot*/ false);
			// A new map gets these flags from the editor; a map save harvests from RF_Standalone roots.
			World->SetFlags(RF_Public | RF_Standalone);
			// World::Tick asserts without a registered world context; a bare CreateWorld does not add one.
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(World->WorldType);
			WorldContext.SetCurrentWorld(World);
		});

		AfterEach([this]()
		{
			if (World != nullptr)
			{
				World->DestroyWorld(false);
				GEngine->DestroyWorldContext(World);
				World->MarkAsGarbage();
				World = nullptr;
			}

			TArray<UPackage*> PackagesToUnload;
			if (WorldPackage != nullptr)
			{
				PackagesToUnload.Add(WorldPackage);
			}
			if (ReloadedPackage != nullptr)
			{
				PackagesToUnload.Add(ReloadedPackage);
			}
			if (StandaloneAssetPackage != nullptr)
			{
				PackagesToUnload.Add(StandaloneAssetPackage);
			}
			// Only reached when a test's own happy path did not already unload and null this out; that path avoids
			// unloading twice by nulling AssetPackage itself once it is done with it.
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
			ReloadedPackage = nullptr;
			StandaloneAssetPackage = nullptr;
			AssetPackage = nullptr;

			IFileManager::Get().Delete(*Filename, false, true, true);
			// A saved asset package's file lives under /Temp regardless of which test wrote it, and is only ever set by
			// the test that saves one, so an empty path here just means no such file was written this run.
			if (!AssetFilename.IsEmpty())
			{
				IFileManager::Get().Delete(*AssetFilename, false, true, true);
				AssetFilename.Empty();
			}
		});

		It("KeepsTheAssetPathOfAStandalonePackedMeshAcrossAMapSaveAndReload", [this]()
		{
			UPackedMesh* PackedMesh = MakeStandalonePackedMesh();
			if (!TestNotNull(TEXT("Standalone packed mesh"), PackedMesh))
			{
				return;
			}
			verse::entity* PackedMeshEntity = ConstructPackedMeshEntity();
			verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(PackedMeshEntity, NAME_None, RF_Transactional);
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
			Wrapper->SetAssetPath(PackedMesh->GetPathName());
			// A path picked in the details panel is recorded as overridden by the property edit; set by code, it records itself.
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
			MeshComponent->Mesh.Init(Wrapper, MeshComponent);
			UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent);
			if (!TestTrue(TEXT("Mesh component resolves the standalone packed mesh before the save"), MeshComponent->GetUEAsset() == PackedMesh))
			{
				return;
			}

			if (!TestTrue(TEXT("Map saved"), SaveWorld()))
			{
				return;
			}
			if (!TestTrue(TEXT("Authored world unloaded"), UnloadAuthoredWorld()))
			{
				return;
			}
			ReloadedPackage = LoadPackage(nullptr, *Filename, LOAD_None);
			if (!TestNotNull(TEXT("Map reloaded"), ReloadedPackage))
			{
				return;
			}
			UWorld* ReloadedWorld = UWorld::FindWorldInPackage(ReloadedPackage);
			if (!TestNotNull(TEXT("Reloaded world"), ReloadedWorld))
			{
				return;
			}
			ALevelEntity* ReloadedLevelEntityActor = ALevelEntity::GetLevelEntityActor(ReloadedWorld->PersistentLevel);
			if (!TestNotNull(TEXT("Reloaded level entity actor"), ReloadedLevelEntityActor))
			{
				return;
			}
			verse::entity* ReloadedEntity = FindPackedMeshEntity(ReloadedLevelEntityActor->GetLevelEntity());
			if (!TestNotNull(TEXT("Reloaded packed mesh entity"), ReloadedEntity))
			{
				return;
			}
			verse::mesh_component* ReloadedMeshComponent = ReloadedEntity->GetComponentByType<verse::mesh_component>();
			if (!TestNotNull(TEXT("Reloaded mesh component"), ReloadedMeshComponent))
			{
				return;
			}
			verse::packed_mesh* ReloadedWrapper = Cast<verse::packed_mesh>(ReloadedMeshComponent->Mesh.Get().Get());
			if (!TestNotNull(TEXT("Reloaded packed_mesh wrapper"), ReloadedWrapper))
			{
				return;
			}
			TestNull(TEXT("Reloaded wrapper holds no inlined packed mesh"), ReloadedWrapper->GetInlinedPackedMesh());
			TestEqual(TEXT("Reloaded wrapper records the standalone asset path"), ReloadedWrapper->GetSoftObjectPath().ToString(), PackedMesh->GetPathName());
			TestTrue(TEXT("Reloaded mesh component resolves the standalone packed mesh"), ReloadedMeshComponent->GetUEAsset() == PackedMesh);

			// A standalone packed mesh is an external dependency that streaming must preload.
			TArray<TObjectPtr<UVerseAssetPtr>> ReferencedAssets;
			verse::Assets::CollectReferencedAssets(ReloadedMeshComponent, ReferencedAssets);
			TestTrue(TEXT("The standalone packed mesh is reported as a referenced asset"), ReferencedAssets.Contains(ReloadedWrapper));
		});

		It("DoesNotWarnForAWrapperCreatedFromItsClassDefaults", [this]()
		{
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(GetTransientPackage(), NAME_None, RF_Transient);
			TestNull(TEXT("A plain wrapper holds no inlined packed mesh"), Wrapper->GetInlinedPackedMesh());

			// Loading is where the warning is raised, so both paths run, as they would for a wrapper with nothing to load.
			const UE::PackedMeshTests::FScopedLogFragmentCounter Counter(TEXT("archetype holds an inlined packed mesh"));
			Wrapper->AsyncLoad();
			Wrapper->Get(/*bLoadIfNotFound=*/true);
			TestEqual(TEXT("Loading a wrapper whose archetype is its class defaults does not warn"), Counter.GetCount(), 0);
		});

		It("KeepsOwnerEntityAndAssetRegistryTagAcrossAnAssetSaveAndReload", [this]()
		{
			const FString AssetPackageName = FString::Printf(TEXT("/Temp/PackedMeshPersistence/OwnerAsset_%s"), *FGuid::NewGuid().ToString());
			AssetFilename = FPackageName::LongPackageNameToFilename(AssetPackageName, TEXT(".uasset"));
			IFileManager::Get().Delete(*AssetFilename, false, true, true);

			AssetPackage = CreatePackage(*AssetPackageName);
			AssetPackage->MarkAsFullyLoaded();

			FPackedMeshBuildInput Input;
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = CubeMesh;
			Instance.Transform = FTransform::Identity;
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, AssetPackage, TEXT("OwnerAsset"));
			if (!TestNotNull(TEXT("Packed mesh built"), PackedMesh))
			{
				return;
			}
			const FSoftObjectPath ExpectedOwner(TEXT("/Game/Maps/TestMap.TestMap:PersistentLevel.LevelEntity.MyPackedEntity"));
			PackedMesh->OwnerEntity = ExpectedOwner;

			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.bSlowTask = false;
			SaveArgs.bWarnOfLongFilename = false;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(AssetFilename), true);
			if (!TestTrue(TEXT("Packed mesh asset saved"), UPackage::Save(AssetPackage, PackedMesh, *AssetFilename, SaveArgs).IsSuccessful()))
			{
				return;
			}

			FText UnloadError;
			if (!TestTrue(TEXT("Packed mesh asset unloaded"), UPackageTools::UnloadPackages({ AssetPackage }, UnloadError, /*bUnloadDirtyPackages*/ true)))
			{
				return;
			}
			AssetPackage = nullptr;

			AssetPackage = LoadPackage(nullptr, *AssetFilename, LOAD_None);
			if (!TestNotNull(TEXT("Packed mesh asset reloaded"), AssetPackage))
			{
				return;
			}
			UPackedMesh* ReloadedPackedMesh = FindObject<UPackedMesh>(AssetPackage, TEXT("OwnerAsset"));
			if (!TestNotNull(TEXT("Reloaded packed mesh found"), ReloadedPackedMesh))
			{
				return;
			}
			TestTrue(TEXT("Reloaded packed mesh reports IsEntityOwned"), ReloadedPackedMesh->IsEntityOwned());
			TestEqual(TEXT("OwnerEntity survives save and reload"), ReloadedPackedMesh->OwnerEntity, ExpectedOwner);

			const FAssetData AssetData(ReloadedPackedMesh);
			FString OwnerTagValue;
			TestTrue(TEXT("OwnerEntity AssetRegistry tag is emitted"), AssetData.GetTagValue(UPackedMesh::OwnerEntityTagName, OwnerTagValue));
			TestEqual(TEXT("OwnerEntity tag matches OwnerEntity path"), OwnerTagValue, ExpectedOwner.ToString());
		});

		It("KeepsABatchsPawnIgnoringCollisionResponseAcrossAnAssetSaveAndReload", [this]()
		{
			const FString AssetPackageName = FString::Printf(TEXT("/Temp/PackedMeshPersistence/CollisionAsset_%s"), *FGuid::NewGuid().ToString());
			AssetFilename = FPackageName::LongPackageNameToFilename(AssetPackageName, TEXT(".uasset"));
			IFileManager::Get().Delete(*AssetFilename, false, true, true);

			AssetPackage = CreatePackage(*AssetPackageName);
			AssetPackage->MarkAsFullyLoaded();

			FPackedMeshBuildInput Input;
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = CubeMesh;
			Instance.Transform = FTransform::Identity;
			// A named profile alone would survive a reload through LoadProfileData; the explicit per-channel
			// override below is what invalidates the profile name and forces the transient response container
			// to be rebuilt from the serialized array, which is the path PostLoadFixup covers.
			FSoftISMComponentDescriptor Descriptor;
			Descriptor.bUseDefaultCollision = false;
			Descriptor.BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Descriptor.BodyInstance.SetResponseToChannel(ECC_Pawn, ECR_Ignore);
			Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, AssetPackage, TEXT("CollisionAsset"));
			if (!TestNotNull(TEXT("Packed mesh built"), PackedMesh))
			{
				return;
			}

			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.bSlowTask = false;
			SaveArgs.bWarnOfLongFilename = false;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(AssetFilename), true);
			if (!TestTrue(TEXT("Packed mesh asset saved"), UPackage::Save(AssetPackage, PackedMesh, *AssetFilename, SaveArgs).IsSuccessful()))
			{
				return;
			}

			PackedMesh = nullptr;
			FText ErrorMessage;
			if (!TestTrue(TEXT("Authored asset package unloaded"), UPackageTools::UnloadPackages({ AssetPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true)))
			{
				return;
			}
			AssetPackage = nullptr;
			// Nothing else references the authored packed mesh, so a genuine reload (not the still-resident object) is exercised below.
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
			if (!TestNull(TEXT("Authored asset package fully unloaded"), FindPackage(nullptr, *AssetPackageName)))
			{
				return;
			}

			ReloadedPackage = LoadPackage(nullptr, *AssetFilename, LOAD_None);
			if (!TestNotNull(TEXT("Asset reloaded"), ReloadedPackage))
			{
				return;
			}
			UPackedMesh* ReloadedPackedMesh = FindObject<UPackedMesh>(ReloadedPackage, TEXT("CollisionAsset"));
			if (!TestNotNull(TEXT("Reloaded packed mesh resolves"), ReloadedPackedMesh))
			{
				return;
			}

			UE::PackedMeshTests::FPackedMeshEntity Subject = UE::PackedMeshTests::MakePackedMeshEntity(*World, ReloadedPackedMesh);
			if (Subject.MeshComponent == nullptr)
			{
				return;
			}
			UE::PackedMeshTests::AddToScene(Subject, *World);
			UE::PackedMeshTests::TickWorld(*World, 2);

			FHitResult BlockingHit;
			TestTrue(TEXT("Reloaded body still blocks the default channel, proving the body genuinely exists"), SweepAtOriginOnChannel(ECC_WorldStatic, BlockingHit));

			FHitResult PawnHit;
			TestFalse(TEXT("Reloaded body still ignores Pawn"), SweepAtOriginOnChannel(ECC_Pawn, PawnHit));

			UE::PackedMeshTests::Shutdown(Subject, *World);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
