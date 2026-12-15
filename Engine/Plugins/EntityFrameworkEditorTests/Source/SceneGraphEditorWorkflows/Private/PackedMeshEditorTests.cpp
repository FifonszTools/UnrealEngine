// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ====================================================================================================================================================================================================
// Packed mesh editor - Test Suite (SceneGraph.PackedMesh.Editor)
//
// Editor integration: registration, ignore ids, entity duplicate/paste, Verse reflection.
// Duplicate tests use a packed mesh entity with an inlined packed mesh in an editor world.
//
// Tests (14):
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | Group | Test                                                                                           | What it verifies                                         | World  | Packed mesh         |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | 1     | AssetComponentRegistration.RegistersThePackedMeshAsAnAssetComponentAssetClass                  | UPackedMesh class and path -> registered asset class     | Editor | N/A                 |
// | 1     | AssetComponentRegistration.ReadsTheAssetPathBackFromAComponentReferencingAStandalonePackedMesh | Wrapper with asset path -> path read back from component | Editor | Builder, standalone |
// | 1     | AssetComponentRegistration.FindsTheComponentClassOfADroppedStandalonePackedMesh                | Borrowed cube class names the pack -> lookup finds it    | Editor | Builder, standalone |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | 2     | PrimitiveIdsToIgnore.ReturnsEveryBatchPrimitiveIdForAPackedMeshEntity                          | 2-batch entity -> ignore ids cover every batch primitive | Editor | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | 3     | EntityDuplicate.GivesTheCopyItsOwnInlinedPackedMeshWithEveryInstance                           | Duplicate entity -> own inlined copy, instances, bodies  | Editor | Builder, inlined    |
// | 3     | EntityDuplicate.ClearsThePastedReferenceWhenTheInlinedPackedMeshIsNotInThePastedEntity         | Paste with missing inlined ref -> reference cleared      | Editor | Builder, inlined    |
// | 3     | EntityDuplicate.KeepsThePastedCopyWithItsOwnPackedMeshAcrossAMapSaveAndReload                  | Duplicate, save, reload map -> copy and source keep own  | Editor | Builder, inlined    |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | 4     | AssetDefinition.IsRegisteredForUPackedMesh                                                     | Asset definition registry -> display name Packed Mesh    | Editor | N/A                 |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
// | 5     | Reflector.EmitsAMeshTypedOverrideAndNeverNamesTheInternalType                                  | Override declaration -> typed mesh, never packed_mesh    | Editor | N/A                 |
// | 5     | Reflector.ReflectsForAProjectWithoutInternalAccessOnlyThroughTheAssetsPackedMeshConfigEntry    | Config, internal, SceneGraph, version combos -> defs     | Editor | N/A                 |
// | 5     | Reflector.AliasesARedirectorOnlyWhilePackedMeshReflectionIsEnabled                             | Redirector query, reflection CVar on/off -> 1/0 alias    | Editor | N/A                 |
// | 5     | Reflector.ParsesTheUniqueMaterialsTagIntoSlotNamesAndPaths                                     | Unique materials tag string -> 2 slot names and paths    | Editor | N/A                 |
// | 5     | Reflector.FoldsItsConsoleVariablesIntoTheReflectionConfigHash                                  | Toggle each reflection CVar -> config hash changes       | Editor | N/A                 |
// | 5     | Reflector.FiltersTheNamedGuardSlotsWhileSubstitutingADefaultMaterialForTheNullPathSlot         | None/Mesh slots dropped, Mesh reported, null path kept   | Editor | N/A                 |
// +-------+------------------------------------------------------------------------------------------------+----------------------------------------------------------+--------+---------------------+
//
// ====================================================================================================================================================================================================

#include "Misc/Build.h"

#if WITH_AUTOMATION_WORKER

#include "AssetDefinition.h"
#include "AssetDefinitionRegistry.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetDataTagMap.h"
#include "Assets/AssetTypes.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/AssetComponentHelpers.h"
#include "Components/ComponentInterfaces.h"
#include "CoreGlobals.h"
#include "Engine/CollisionProfile.h"
#include "Engine/Level.h"
#include "Engine/OverlapResult.h"
#include "Elements/Interfaces/TypedElementWorldInterface.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityTypedElementInterfaces.h"
#include "EntityTypedElementSupport.h"
#include "ExecutionManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "LevelEntity.h"
#include "DetachedPackedMeshPresentation.h"
#include "EntityMetaDataPackageScan.h"
#include "EntityMetaDataProxies.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Compose/EntityMetaDataComposeEntityRecordLevel.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshReflection.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "MeshEntityComponent.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringOutputDevice.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PrimitiveSceneProxy.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UnrealType.h"
#include "VerseAssetReflection.h"
#include "VerseAssetsConfig.h"
#include "VerseIndent.h"
#include "VersePackedMesh.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseNativeTypeDesc.h"
#include "uLang/Common/Containers/Set.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#define LOCTEXT_NAMESPACE "PackedMeshEditorTests"

namespace FPackedMeshEditorTests
{
#if WITH_VERSE_COMPILER
	/**
	 * Test-only forwarder that exposes the protected property-generation loop so its guard behavior can be
	 * asserted end to end, without adding new public API to PackedMeshInstancedReflection itself.
	 */
	class FGuardProbeReflection final : public verse::MeshReflection::PackedMeshInstancedReflection
	{
	public:
		explicit FGuardProbeReflection(const FString& AssetTypeName)
			: PackedMeshInstancedReflection(AssetTypeName)
		{
		}

		bool ProbeGetVersePropertiesFromObjectProperties(const verse::IPropertyReflection::FPropertyGeneratorInput& Input, verse::IPropertyReflection::FPropertyGeneratorOutput& Output) const
		{
			return GetVersePropertiesFromObjectProperties(Input, Output);
		}
	};
#endif // WITH_VERSE_COMPILER

	BEGIN_DEFINE_SPEC(FPackedMeshEditorSpec, "SceneGraph.PackedMesh.Editor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		TUniquePtr<FEntityTestHelpers::FEntityTestContext> TestContext;
		UWorld* World = nullptr;
		TArray<TStrongObjectPtr<UObject>> AssetsToDelete;

		/** The test context's world lives in a transient package, so the specs that save a map use this one instead. */
		UWorld* MapWorld = nullptr;
		UPackage* MapPackage = nullptr;
		FString MapFilename;
		UPackage* ReloadedMapPackage = nullptr;

		/**
		 * Makes a world in its own /Temp package the one the helpers here work in. It is named after its package, as a saved
		 * map is: a world named otherwise is renamed on load, which moves every object away from the paths recorded before
		 * the save.
		 */
		void UseNewMapWorld()
		{
			const FString PackageName = FString::Printf(TEXT("/Temp/PackedMeshEditorTests/Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			MapFilename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetMapPackageExtension());
			MapPackage = CreatePackage(*PackageName);
			MapPackage->MarkAsFullyLoaded();
			MapWorld = UWorld::CreateWorld(EWorldType::Editor, false, FName(*FPackageName::GetShortName(PackageName)), MapPackage, /*bAddToRoot*/ false);
			// A new map gets these flags from the editor; a map save harvests from RF_Standalone roots.
			MapWorld->SetFlags(RF_Public | RF_Standalone);
			// World::Tick asserts without a registered world context; a bare CreateWorld does not add one.
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(MapWorld->WorldType);
			WorldContext.SetCurrentWorld(MapWorld);
			World = MapWorld;
		}

		/** Saves the map world with the root selection FEditorFileUtils::SaveWorld uses. */
		bool SaveMapWorld()
		{
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.bSlowTask = false;
			SaveArgs.bWarnOfLongFilename = false;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(MapFilename), true);
			return UPackage::Save(MapPackage, MapWorld, *MapFilename, SaveArgs).IsSuccessful();
		}

		/** Tears the map world down completely so a reload cannot be satisfied by objects that never left memory. */
		bool UnloadMapWorld()
		{
			World = TestContext->TestWorld;
			MapWorld->DestroyWorld(false);
			GEngine->DestroyWorldContext(MapWorld);
			MapWorld->MarkAsGarbage();
			MapWorld = nullptr;

			const FString PackageName = MapPackage->GetName();
			FText ErrorMessage;
			const bool bUnloaded = UPackageTools::UnloadPackages({ MapPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true);
			MapPackage = nullptr;
			return bUnloaded && FindPackage(nullptr, *PackageName) == nullptr;
		}

		/**
		 * An inlined packed mesh is a subobject of its entity, not an asset, so its wrapper carries no soft path: the path
		 * would name a subobject of the entity's own package, which generic asset walks either ensure on
		 * (verse::Assets::CollectReferencedAssets, feeding Entity Streaming) or report as a self-dependency.
		 */
		static bool CarriesNoSoftPath(verse::mesh_component& MeshComponent)
		{
			verse::packed_mesh* Wrapper = Cast<verse::packed_mesh>(MeshComponent.Mesh.Get().Get());
			if (Wrapper == nullptr || !Wrapper->GetSoftObjectPath().IsNull() || !Wrapper->GetSoftObjectPtr().IsNull())
			{
				return false;
			}
			// CollectReferencedAssets only adds a wrapper whose soft path is non-null; an inlined packed mesh's null path
			// means it is never considered in the first place, so the walk collecting nothing is the expected outcome.
			TArray<TObjectPtr<UVerseAssetPtr>> ReferencedAssets;
			verse::Assets::CollectReferencedAssets(&MeshComponent, ReferencedAssets);
			return ReferencedAssets.IsEmpty();
		}

		/** A standalone packed mesh of two cubes in its own /Temp package, as prefab conversion would produce; AfterEach unloads it through ForceDeleteObjects on AssetsToDelete rather than through RF_Transient. */
		UPackedMesh* MakeStandalonePackedMesh()
		{
			const FString Name = FString::Printf(TEXT("PackedMeshEditorTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			UPackage* Package = CreatePackage(*(TEXT("/Temp/PackedMeshEditorTests/") + Name));
			FPackedMeshBuildInput Input;
			for (int32 Index = 0; Index < 2; ++Index)
			{
				FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
				Instance.Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				Instance.Transform = FTransform(FQuat::Identity, FVector(200.0 * Index, 0.0, 0.0));
			}
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, Package, FName(*Name));
			if (PackedMesh != nullptr)
			{
				AssetsToDelete.Emplace(PackedMesh);
			}
			return PackedMesh;
		}

		/**
		 * Same shape as the PCG node's output: a packed mesh entity under the level entity, a packed mesh inlined in it and a
		 * mesh_component whose packed_mesh wrapper holds that packed mesh. The cube batch round-trips through FTransform3f
		 * and the far sphere batch does not, so both transform storages are populated; every instance carries custom data,
		 * and the cube descriptor overrides one collision channel, which lives in a transient container rebuilt on load.
		 */
		verse::entity* MakeStandalonePackedMeshEntity()
		{
			ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);
			verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(LevelEntityActor->GetLevelEntity(), verse::entity::StaticClass(), FName("PackedMeshEntity"));
			const FTransform EntityLocalTransform = FTransform::Identity;
			UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
			LevelEntityActor->AddEntity(PackedMeshEntity);

			FPackedMeshBuildInput Input;
			UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
			FSoftISMComponentDescriptor CubeDescriptor;
			CubeDescriptor.bUseDefaultCollision = false;
			CubeDescriptor.BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			CubeDescriptor.BodyInstance.SetResponseToChannel(ECC_Pawn, ECR_Ignore);
			const int32 CubeDescriptorIndex = Input.AddDescriptor(CubeDescriptor);
			for (int32 Index = 0; Index < 3; ++Index)
			{
				FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
				Instance.Mesh = Cube;
				Instance.Transform = FTransform(FQuat::Identity, FVector(200.0 * Index, 0.0, 0.0));
				Instance.CustomData = { static_cast<float>(Index) + 0.25f, static_cast<float>(Index) * 10.0f };
				Instance.DescriptorIndex = CubeDescriptorIndex;
			}
			UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
			for (int32 Index = 0; Index < 2; ++Index)
			{
				FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
				Instance.Mesh = Sphere;
				Instance.Transform = FTransform(FQuat::Identity, FVector(4000000.1 + 300.0 * Index, 0.0, 0.0));
				Instance.CustomData = { static_cast<float>(Index) + 0.5f, static_cast<float>(Index) * -3.0f };
			}
			static int32 Counter = 0;
			const FString Name = FString::Printf(TEXT("PackedMeshEditorTest_Dup_%d"), Counter++);
			UPackage* Package = CreatePackage(*(TEXT("/Game/Test/") + Name));
			Package->MarkAsFullyLoaded();
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, Package, FName(*Name));
			if (PackedMesh == nullptr)
			{
				return nullptr;
			}
			AssetsToDelete.Emplace(PackedMesh);

			verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(PackedMeshEntity, NAME_None, RF_Transactional);
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
			Wrapper->SetAssetPath(PackedMesh->GetPathName());
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
			MeshComponent->Mesh.Init(Wrapper, MeshComponent);
			UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent);
			return PackedMeshEntity;
		}

		/** Mirrors the EntityTestSuite TickWorld helper, which this module cannot include: tick functions run at most once per GFrameCounter. */
		void TickWorld(int32 NumFrames)
		{
			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				++GFrameCounter;
				World->Tick(LEVELTICK_All, 0.016f);
				FExecutionManager::Get().Execute();
				World->SendAllEndOfFrameUpdates();
			}
		}

		static int32 CountPrimitivesWithSceneProxy(verse::mesh_component& MeshComponent)
		{
			TArray<IPrimitiveComponent*> Primitives;
			TComponentInterfaceProvider<IPrimitiveComponent>::Provides(&MeshComponent, Primitives);
			int32 Count = 0;
			for (const IPrimitiveComponent* Primitive : Primitives)
			{
				if (Primitive->GetSceneProxy() != nullptr)
				{
					++Count;
				}
			}
			return Count;
		}

		/** Body count of every body owner overlapping a 10 cm sphere at Location, keyed by the owner's source object. */
		TMap<const UObject*, int32> FindBodyOwnersAt(const FVector& Location) const
		{
			TArray<FOverlapResult> Overlaps;
			const FCollisionQueryParams Params(SCENE_QUERY_STAT(PackedMeshEditorTests), /*bInTraceComplex=*/false);
			World->OverlapMultiByChannel(Overlaps, Location, FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.f), Params);

			TMap<const UObject*, int32> BodyCountPerOwner;
			for (const FOverlapResult& Overlap : Overlaps)
			{
				if (const IPhysicsBodyInstanceOwner* Owner = IPhysicsBodyInstanceOwner::GetPhysicsBodyInstanceOwnerFromOverlapResult(Overlap, /*bPreferComponent=*/false))
				{
					BodyCountPerOwner.Add(Owner->GetSourceObject(), Owner->GetAllPhysicsObjects().Num());
				}
			}
			return BodyCountPerOwner;
		}

		/** Same instances in the same order, bit for bit: transforms in both storages, custom data and random ids. */
		static bool HaveIdenticalInstances(const FPackedMeshBatch& Actual, const FPackedMeshBatch& Expected)
		{
			if (Actual.TransformPrecision != Expected.TransformPrecision || Actual.CompressedTransforms.Num() != Expected.CompressedTransforms.Num() || Actual.FullTransforms.Num() != Expected.FullTransforms.Num())
			{
				return false;
			}
			for (int32 Index = 0; Index < Expected.CompressedTransforms.Num(); ++Index)
			{
				if (!Actual.CompressedTransforms[Index].Equals(Expected.CompressedTransforms[Index], 0.0f))
				{
					return false;
				}
			}
			for (int32 Index = 0; Index < Expected.FullTransforms.Num(); ++Index)
			{
				if (!Actual.FullTransforms[Index].Equals(Expected.FullTransforms[Index], 0.0))
				{
					return false;
				}
			}
			return Actual.PerInstanceCustomData == Expected.PerInstanceCustomData && Actual.PerInstanceRandomIDs == Expected.PerInstanceRandomIDs;
		}

		/**
		 * Duplicates a packed mesh entity holding an inlined packed mesh through the editor's Duplicate (Ctrl+D) path, which exports the
		 * entity as T3D text and pastes it back, and checks the copy and the source.
		 */
		void DuplicatePackedMeshEntityAndCheckTheCopy()
		{
			verse::entity* SourceEntity = MakeStandalonePackedMeshEntity();
			ENTITY_TEST_NOT_NULL(TEXT("Source packed mesh entity"), SourceEntity);
			verse::mesh_component* SourceMeshComponent = SourceEntity->GetComponentByType<verse::mesh_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Source mesh component"), SourceMeshComponent);
			verse::packed_mesh* SourceWrapper = Cast<verse::packed_mesh>(SourceMeshComponent->Mesh.Get().Get());
			ENTITY_TEST_NOT_NULL(TEXT("Source packed_mesh wrapper"), SourceWrapper);
			UPackedMesh* SourcePackedMesh = Cast<UPackedMesh>(SourceMeshComponent->GetUEAsset());
			ENTITY_TEST_NOT_NULL(TEXT("Source standalone packed mesh"), SourcePackedMesh);
			ENTITY_TEST_EQUAL(TEXT("Source packed mesh has a cube batch and a sphere batch"), SourcePackedMesh->Batches.Num(), 2);

			const bool bCanCountSceneProxies = FApp::CanEverRender();

			TickWorld(2);
			if (bCanCountSceneProxies)
			{
				ENTITY_TEST_EQUAL(TEXT("Source draws one primitive per batch"), CountPrimitivesWithSceneProxy(*SourceMeshComponent), 2);
			}

			UEntityElementWorldInterface* WorldInterface = GetMutableDefault<UEntityElementWorldInterface>();
			const FTypedElementHandle SourceHandle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(SourceEntity, true);
			ENTITY_TEST_TRUE(TEXT("Typed element handle acquired for the source"), SourceHandle.IsSet());
			ENTITY_TEST_TRUE(TEXT("Source entity can be duplicated"), WorldInterface->CanDuplicateElement(SourceHandle));

			TArray<FTypedElementHandle> NewElements;
			WorldInterface->DuplicateElements(MakeArrayView(&SourceHandle, 1), World, FVector::ZeroVector, NewElements);
			ENTITY_TEST_EQUAL(TEXT("Duplicate pastes one entity"), NewElements.Num(), 1);
			verse::entity* PastedEntity = UE::EntityTypedElementSupport::GetEntity(NewElements[0]);
			ENTITY_TEST_NOT_NULL(TEXT("Pasted entity"), PastedEntity);
			ENTITY_TEST_TRUE(TEXT("Pasted entity is a new entity"), PastedEntity != SourceEntity);
			ENTITY_TEST_TRUE(TEXT("Pasted entity is a sibling of the source"), PastedEntity->GetParentNative() == SourceEntity->GetParentNative());

			verse::mesh_component* PastedMeshComponent = PastedEntity->GetComponentByType<verse::mesh_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Pasted mesh component"), PastedMeshComponent);
			verse::packed_mesh* PastedWrapper = Cast<verse::packed_mesh>(PastedMeshComponent->Mesh.Get().Get());
			ENTITY_TEST_NOT_NULL(TEXT("Pasted packed_mesh wrapper"), PastedWrapper);
			ENTITY_TEST_TRUE(TEXT("Pasted wrapper is a new wrapper"), PastedWrapper != SourceWrapper);

			UPackedMesh* PastedPackedMesh = Cast<UPackedMesh>(PastedMeshComponent->GetUEAsset());
			ENTITY_TEST_TRUE(TEXT("Pasted mesh component resolves the standalone packed mesh"), PastedPackedMesh == SourcePackedMesh);
			ENTITY_TEST_EQUAL(TEXT("Pasted wrapper records the standalone asset path"), PastedWrapper->GetSoftObjectPath(), SourceWrapper->GetSoftObjectPath());

			TickWorld(2);
			if (bCanCountSceneProxies)
			{
				ENTITY_TEST_EQUAL(TEXT("Pasted component draws one primitive per batch"), CountPrimitivesWithSceneProxy(*PastedMeshComponent), 2);
			}
			const TMap<const UObject*, int32> BodyOwners = FindBodyOwnersAt(FVector::ZeroVector);
			ENTITY_TEST_EQUAL(TEXT("Pasted component has one body per cube instance"), BodyOwners.FindRef(PastedMeshComponent), 3);
			ENTITY_TEST_EQUAL(TEXT("Source component still has one body per cube instance"), BodyOwners.FindRef(SourceMeshComponent), 3);
		}
	END_DEFINE_SPEC(FPackedMeshEditorSpec)

	void FPackedMeshEditorSpec::Define()
	{
		BeforeEach([this]()
		{
			TestContext = MakeUnique<FEntityTestHelpers::FEntityTestContext>(EWorldType::Editor);
			World = TestContext->TestWorld;
		});

		AfterEach([this]()
		{
			if (MapWorld != nullptr)
			{
				UnloadMapWorld();
			}
			if (ReloadedMapPackage != nullptr)
			{
				FText ErrorMessage;
				UPackageTools::UnloadPackages({ ReloadedMapPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true);
				ReloadedMapPackage = nullptr;
			}
			if (!MapFilename.IsEmpty())
			{
				IFileManager::Get().Delete(*MapFilename, false, true, true);
				MapFilename.Reset();
			}

			// Tear down worlds before deleting standalone assets so live mesh components release their
			// asset wrapper snapshot consumers first; TStrongObjectPtr keeps the assets alive across GC.
			TestContext.Reset();

			TArray<UObject*> ObjectsToDelete;
			ObjectsToDelete.Reserve(AssetsToDelete.Num());
			for (const TStrongObjectPtr<UObject>& Asset : AssetsToDelete)
			{
				if (UObject* RawAsset = Asset.Get())
				{
					ObjectsToDelete.Add(RawAsset);
				}
			}
			AssetsToDelete.Empty();
			if (!ObjectsToDelete.IsEmpty())
			{
				ObjectTools::ForceDeleteObjects(ObjectsToDelete, false);
			}
		});

		Describe("AssetComponentRegistration", [this]()
		{
			It("RegistersThePackedMeshAsAnAssetComponentAssetClass", [this]()
			{
				// The base-class enumeration accessor only ever reports the first asset class registered for a component base, so this checks the asset-class direction instead.
				ENTITY_TEST_TRUE(TEXT("Packed mesh is a registered asset component asset class"), FAssetComponentHelpers::IsAssetComponentAssetClass(UPackedMesh::StaticClass()));
				ENTITY_TEST_TRUE(TEXT("Packed mesh class path is registered"), FAssetComponentHelpers::IsAssetComponentAssetClassPath(UPackedMesh::StaticClass()->GetClassPathName()));
			});

			It("ReadsTheAssetPathBackFromAComponentReferencingAStandalonePackedMesh", [this]()
			{
				// Reading a component's asset goes through the utilities of its component class, which the component editor registered for mesh_component.
				UPackedMesh* PackedMesh = MakeStandalonePackedMesh();
				ENTITY_TEST_NOT_NULL(TEXT("Standalone packed mesh built"), PackedMesh);

				verse::entity* Entity = NewObject<verse::entity>(World, NAME_None, RF_Transient);
				verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
				verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transient);
				Wrapper->SetAssetPath(PackedMesh->GetPathName());
				MeshComponent->Mesh.Init(Wrapper, MeshComponent);

				ENTITY_TEST_EQUAL(TEXT("Editor utilities report the packed mesh path"), FTopLevelAssetPath(PackedMesh), FAssetComponentHelpers::GetAssetPathFromComponent(MeshComponent));
			});

			It("FindsTheComponentClassOfADroppedStandalonePackedMesh", [this]()
			{
				// A drop or a pick resolves the component class through the utilities registered for the asset class. No component class is
				// generated for a packed mesh built here, so the one generated for the engine cube stands in, its defaults pointed at the packed mesh.
				UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				ENTITY_TEST_NOT_NULL(TEXT("Engine cube loaded"), Cube);
				const TSubclassOf<verse::component> CubeComponentClass = FAssetComponentHelpers::FindAssetComponentChildClassForAssetData(FAssetData(Cube));
				if (CubeComponentClass.Get() == nullptr)
				{
					AddInfo(TEXT("Skipped: no mesh_component class is generated for the engine cube in this editor"));
					return;
				}
				verse::mesh_component* CubeComponentDefaults = CastChecked<verse::mesh_component>(CubeComponentClass->GetDefaultObject(false));
				ENTITY_TEST_TRUE(TEXT("The cube component class names a mesh"), CubeComponentDefaults->Mesh.Get().IsInitialized());

				UPackedMesh* PackedMesh = MakeStandalonePackedMesh();
				ENTITY_TEST_NOT_NULL(TEXT("Standalone packed mesh built"), PackedMesh);

				verse::mesh* CubeMesh = CubeComponentDefaults->Mesh.Get().Get();
				const FString CubeAssetPath = CubeMesh->GetSoftObjectPath().ToString();
				CubeMesh->SetAssetPath(PackedMesh->GetPathName());
				ON_SCOPE_EXIT
				{
					CubeMesh->SetAssetPath(CubeAssetPath);
				};
				ENTITY_TEST_TRUE(TEXT("The packed mesh resolves to the component class whose mesh it is"), FAssetComponentHelpers::FindAssetComponentChildClassForAssetData(FAssetData(PackedMesh)) == CubeComponentClass);
			});
		});

		Describe("PrimitiveIdsToIgnore", [this]()
		{
			It("ReturnsEveryBatchPrimitiveIdForAPackedMeshEntity", [this]()
			{
				// The primitive ids come from the scene proxies, which the null scene never creates.
				if (!FApp::CanEverRender())
				{
					AddInfo(TEXT("Skipped without a renderer: the null scene creates no scene proxies for this spec to inspect"));
					return;
				}

				// Two batches (one per mesh) so reporting only the first batch primitive is detected.
				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance& CubeInstance = Input.Instances.AddDefaulted_GetRef();
				CubeInstance.Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				FPackedMeshBuildInput::FInstance& SphereInstance = Input.Instances.AddDefaulted_GetRef();
				SphereInstance.Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
				SphereInstance.Transform = FTransform(FQuat::Identity, FVector(200.0, 0.0, 0.0));
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, GetTransientPackage());
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches built"), 2, PackedMesh->Batches.Num());

				verse::entity* Entity = NewObject<verse::entity>(World, NAME_None, RF_Transient);
				verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
				verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
				verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transient);
				Wrapper->SetAssetPath(PackedMesh->GetPathName());
				MeshComponent->Mesh.Init(Wrapper, MeshComponent);
				TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
				Components.Add(TransformComponent);
				Components.Add(MeshComponent);
				Entity->AddComponentsNative(Components);

				FEntityAutomationAccess::NotifyInitialize(Entity, World);
				ON_SCOPE_EXIT
				{
					FEntityTestHelpers::RemoveTedsEntityData(Entity);
					FEntityAutomationAccess::Shutdown(Entity, World);
				};
				FEntityAutomationAccess::NotifyAddedToScene(Entity, World);

				TSet<FPrimitiveComponentId> ExpectedIds;
				TArray<IPrimitiveComponent*> Primitives;
				TComponentInterfaceProvider<IPrimitiveComponent>::Provides(MeshComponent, Primitives);
				for (const IPrimitiveComponent* Primitive : Primitives)
				{
					if (const FPrimitiveSceneProxy* Proxy = Primitive->GetSceneProxy())
					{
						ExpectedIds.Add(Proxy->GetPrimitiveComponentId());
					}
				}
				ENTITY_TEST_EQUAL(TEXT("Both batch primitives registered with the scene"), 2, ExpectedIds.Num());

				UEntityElementWorldInterface* WorldInterface = NewObject<UEntityElementWorldInterface>();
				const FTypedElementHandle Handle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(Entity, true);
				ENTITY_TEST_TRUE(TEXT("Typed element handle acquired for the entity"), Handle.IsSet());

				TSet<FPrimitiveComponentId> IgnoreIds;
				const bool bFoundPrimitives = WorldInterface->GetPrimitiveIdsToIgnore(Handle, IgnoreIds, false);
				ENTITY_TEST_TRUE(TEXT("GetPrimitiveIdsToIgnore reports it found primitives"), bFoundPrimitives);
				ENTITY_TEST_EQUAL(TEXT("Every batch primitive is ignored, not just the first"), ExpectedIds.Num(), IgnoreIds.Num());
				for (const FPrimitiveComponentId& ExpectedId : ExpectedIds)
				{
					ENTITY_TEST_TRUE(TEXT("Batch primitive id is in the ignore set"), IgnoreIds.Contains(ExpectedId));
				}

				TSet<FPrimitiveComponentId> IgnoreIdsWithSubElements;
				const bool bFoundPrimitivesWithSubElements = WorldInterface->GetPrimitiveIdsToIgnore(Handle, IgnoreIdsWithSubElements, true);
				ENTITY_TEST_TRUE(TEXT("GetPrimitiveIdsToIgnore with sub elements reports it found primitives"), bFoundPrimitivesWithSubElements);
				ENTITY_TEST_EQUAL(TEXT("Every batch primitive is ignored with sub elements too"), ExpectedIds.Num(), IgnoreIdsWithSubElements.Num());
			});
		});

		Describe("EntityDuplicate", [this]()
		{
			It("KeepsTheStandalonePackedMeshReferenceOnThePastedCopy", [this]()
			{
				DuplicatePackedMeshEntityAndCheckTheCopy();
			});

			It("KeepsTheStandalonePackedMeshReferenceAcrossAMapSaveAndReload", [this]()
			{
				UseNewMapWorld();
				verse::entity* SourceEntity = MakeStandalonePackedMeshEntity();
				ENTITY_TEST_NOT_NULL(TEXT("Source packed mesh entity"), SourceEntity);
				const FString SourceEntityPath = SourceEntity->GetPathName();
				UPackedMesh* ExpectedPackedMesh = Cast<UPackedMesh>(SourceEntity->GetComponentByType<verse::mesh_component>()->GetUEAsset());
				ENTITY_TEST_NOT_NULL(TEXT("Expected standalone packed mesh"), ExpectedPackedMesh);

				FString PastedEntityPath;
				{
					UEntityElementWorldInterface* WorldInterface = GetMutableDefault<UEntityElementWorldInterface>();
					const FTypedElementHandle SourceHandle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(SourceEntity, true);
					ENTITY_TEST_TRUE(TEXT("Typed element handle acquired for the source"), SourceHandle.IsSet());
					TArray<FTypedElementHandle> NewElements;
					WorldInterface->DuplicateElements(MakeArrayView(&SourceHandle, 1), World, FVector::ZeroVector, NewElements);
					ENTITY_TEST_EQUAL(TEXT("Duplicate pastes one entity"), NewElements.Num(), 1);
					verse::entity* PastedEntity = UE::EntityTypedElementSupport::GetEntity(NewElements[0]);
					ENTITY_TEST_NOT_NULL(TEXT("Pasted entity"), PastedEntity);
					PastedEntityPath = PastedEntity->GetPathName();
				}

				ENTITY_TEST_TRUE(TEXT("Map saved"), SaveMapWorld());
				ENTITY_TEST_TRUE(TEXT("Map world unloaded"), UnloadMapWorld());
				ReloadedMapPackage = LoadPackage(nullptr, *MapFilename, LOAD_None);
				ENTITY_TEST_NOT_NULL(TEXT("Map reloaded"), ReloadedMapPackage);

				verse::entity* ReloadedCopy = FindObject<verse::entity>(nullptr, *PastedEntityPath);
				ENTITY_TEST_NOT_NULL(TEXT("Reloaded copy"), ReloadedCopy);
				verse::mesh_component* CopyMeshComponent = ReloadedCopy->GetComponentByType<verse::mesh_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Reloaded copy's mesh component"), CopyMeshComponent);
				ENTITY_TEST_TRUE(TEXT("Reloaded copy resolves the standalone packed mesh"), CopyMeshComponent->GetUEAsset() == ExpectedPackedMesh);

				verse::entity* ReloadedSource = FindObject<verse::entity>(nullptr, *SourceEntityPath);
				ENTITY_TEST_NOT_NULL(TEXT("Reloaded source"), ReloadedSource);
				verse::mesh_component* SourceMeshComponent = ReloadedSource->GetComponentByType<verse::mesh_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Reloaded source's mesh component"), SourceMeshComponent);
				ENTITY_TEST_TRUE(TEXT("Reloaded source resolves the standalone packed mesh"), SourceMeshComponent->GetUEAsset() == ExpectedPackedMesh);
			});
		});

		Describe("AssetDefinition", [this]()
		{
			It("IsRegisteredForUPackedMesh", [this]()
			{
				const UAssetDefinition* Definition = UAssetDefinitionRegistry::Get()->GetAssetDefinitionForClass(UPackedMesh::StaticClass());
				ENTITY_TEST_NOT_NULL(TEXT("Asset definition registered"), Definition);
				ENTITY_TEST_EQUAL(TEXT("Display name"), FString(TEXT("Packed Mesh")), Definition->GetAssetDisplayName().ToString());
			});

			It("DisplaysTheOwningEntityLeafNameInAssetDescription", [this]()
			{
				const UAssetDefinition* Definition = UAssetDefinitionRegistry::Get()->GetAssetDefinitionForClass(UPackedMesh::StaticClass());
				ENTITY_TEST_NOT_NULL(TEXT("Asset definition registered"), Definition);

				FAssetDataTagMap Tags;
				Tags.Add(UPackedMesh::OwnerEntityTagName, TEXT("/Game/Maps/MyMap.MyMap:PersistentLevel.LevelEntity.MyOwnedEntity_42"));
				Tags.Add(UPackedMesh::NumBatchesTagName, TEXT("1"));
				Tags.Add(UPackedMesh::NumInstancesTagName, TEXT("5"));
				const FAssetData OwnedAssetData(FName(TEXT("/Game/Maps/PackedMeshes/MyMap/MyOwnedEntity_42_PackedMesh")), FName(TEXT("/Game/Maps/PackedMeshes/MyMap")), FName(TEXT("MyOwnedEntity_42_PackedMesh")), UPackedMesh::StaticClass()->GetClassPathName(), Tags);

				const FString Description = Definition->GetAssetDescription(OwnedAssetData).ToString();
				ENTITY_TEST_TRUE(TEXT("Description names the owning entity leaf"), Description.Contains(TEXT("MyOwnedEntity_42")));
				ENTITY_TEST_FALSE(TEXT("Description does not mistake the map name for the entity"), Description.Contains(TEXT("MyMap")));
			});
		});

#if WITH_VERSE_COMPILER
		Describe("Reflector", [this]()
		{
			It("EmitsAMeshTypedOverrideAndNeverNamesTheInternalType", [this]()
			{
				const verse::MeshReflection::PackedMeshInstancedReflection Reflector(verse::packed_mesh::StaticClass()->GetName());
				const uLang::CUTF8String Declaration = Reflector.GetMeshOverrideDeclaration("/Game/Test/Asm.Asm");
				const FString DeclarationString(UTF8_TO_TCHAR(Declaration.AsCString()));
				ENTITY_TEST_TRUE(TEXT("Override typed as the base mesh"), DeclarationString.Contains(TEXT("Mesh<override>:(/Verse.org/Assets:)mesh = MakeAsset((/Verse.org/Assets:)mesh, \"/Game/Test/Asm.Asm\")")));
				ENTITY_TEST_FALSE(TEXT("Override never names packed_mesh"), DeclarationString.Contains(TEXT("packed_mesh")));
			});

			It("ReflectsForAProjectWithoutInternalAccessOnlyThroughTheAssetsPackedMeshConfigEntry", [this]()
			{
				// A creator project does not require the internal API, so only a Verse asset config entry keyed by the
				// wrapper's UE name exposes standalone packed meshes to it. Drives the same query Solaris runs per asset.
				UVerseClass* WrapperClass = Cast<UVerseClass>(verse::packed_mesh::StaticClass());
				UVerseClass* PublifiedClass = Cast<UVerseClass>(verse::mesh::StaticClass());
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper is a Verse class"), WrapperClass);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh is a Verse class"), PublifiedClass);
				const FVniTypeDesc* ClassDesc = WrapperClass->GetNativeTypeDesc();
				const FVniTypeDesc* PublifiedClassDesc = PublifiedClass->GetNativeTypeDesc();
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper type description"), ClassDesc);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh type description"), PublifiedClassDesc);
				ENTITY_TEST_EQUAL(TEXT("Config key is the wrapper's UE name"), FString(TEXT("Assets_packed_mesh")), FString(ClassDesc->UEName));

				const Verse::AssetReflection::FAssetType AssetType{ .ClassDesc = *ClassDesc, .PublifiedClassDesc = *PublifiedClassDesc, .bIsInternal = true };
				const FAssetData AssetData(FName(TEXT("/Game/Test/PM_Creator")), FName(TEXT("/Game/Test")), FName(TEXT("PM_Creator")), UPackedMesh::StaticClass()->GetClassPathName());
				const verse::MeshReflection::PackedMeshInstancedReflection Reflector(verse::packed_mesh::StaticClass()->GetName());
				const FArrayProperty* AssetConfigsProperty = FindFProperty<FArrayProperty>(UVerseAssetsConfig::StaticClass(), TEXT("AssetConfigs"));
				ENTITY_TEST_NOT_NULL(TEXT("AssetConfigs property"), AssetConfigsProperty);

				const uint32 UploadedAtVersion = 4410;
				auto QueryDefinitions = [&AssetType, &AssetData, &Reflector, AssetConfigsProperty, UploadedAtVersion](const TCHAR* ConfigKey, bool bProjectRequiresInternalAPI, TArray<FString>& OutDefinitionNames, bool bIsSceneGraphEnabled = true, uint32 ParameterizedVersion = 0) -> bool
				{
					UVerseAssetsConfig* AssetsConfig = NewObject<UVerseAssetsConfig>(GetTransientPackage());
					// The new object starts from the class default, which holds the project's own entries (a project with
					// VerseFortnite already lists Assets_packed_mesh), so each query starts from an empty list.
					TArray<FVerseAssetConfig>& AssetConfigs = *AssetConfigsProperty->ContainerPtrToValuePtr<TArray<FVerseAssetConfig>>(AssetsConfig);
					AssetConfigs.Reset();
					if (ConfigKey != nullptr)
					{
						FVerseAssetConfig& Entry = AssetConfigs.AddDefaulted_GetRef();
						Entry.AssetType = ConfigKey;
						Entry.PublicVersion = UploadedAtVersion;
						Entry.ParameterizedVersion = ParameterizedVersion != 0 ? ParameterizedVersion : UploadedAtVersion;
					}
					const Verse::AssetReflection::FAsset Asset{ .Data = AssetData, .Type = AssetType, .RedirectorTarget = FAssetData(), .AssetTypeConfig = AssetsConfig->GetAssetConfig(AssetType.ClassDesc.UEName) };
					const Verse::AssetReflection::FInstancedAssetQueryInput Input{ .Asset = Asset, .AssetsConfig = *AssetsConfig, .bIsSceneGraphEnabled = bIsSceneGraphEnabled, .bProjectRequiresInternalAPI = bProjectRequiresInternalAPI, .VerseUploadedAtFNVersion = UploadedAtVersion };
					TSet<FString> LoadingAssets;
					TArray<int> LoadingAssetIds;
					Verse::AssetReflection::FInstancedAssetQueryOutput Output(LoadingAssets, LoadingAssetIds);
					const bool bReflected = Reflector.Query(Output, Input);
					for (const Verse::AssetReflection::FDefinition& Definition : Output.Definitions)
					{
						OutDefinitionNames.Add(Definition.Name);
					}
					return bReflected;
				};

				TArray<FString> CreatorDefinitions;
				ENTITY_TEST_TRUE(TEXT("A creator project with the Assets_packed_mesh entry reflects the packed mesh"), QueryDefinitions(TEXT("Assets_packed_mesh"), false, CreatorDefinitions));
				ENTITY_TEST_TRUE(TEXT("It gets the mesh_component subclass"), CreatorDefinitions.Contains(TEXT("PM_Creator")));
				// The mesh_component subclass is the only user-facing type. A per-asset mesh value would let Verse pass a
				// packed mesh wherever a mesh is accepted, including actor APIs that cannot render it.
				ENTITY_TEST_FALSE(TEXT("It gets no asset value"), CreatorDefinitions.Contains(TEXT("PM_Creator_asset")));
				ENTITY_TEST_EQUAL(TEXT("The subclass is the only definition"), 1, CreatorDefinitions.Num());

				TArray<FString> StaleKeyDefinitions;
				ENTITY_TEST_FALSE(TEXT("An entry keyed by the pre-move UE name exposes nothing"), QueryDefinitions(TEXT("packed_mesh"), false, StaleKeyDefinitions));

				TArray<FString> NoConfigDefinitions;
				ENTITY_TEST_FALSE(TEXT("A creator project without an entry reflects nothing"), QueryDefinitions(nullptr, false, NoConfigDefinitions));

				TArray<FString> InternalDefinitions;
				ENTITY_TEST_TRUE(TEXT("A project requiring the internal API needs no entry"), QueryDefinitions(nullptr, true, InternalDefinitions));
				ENTITY_TEST_FALSE(TEXT("An internal project gets no asset value either"), InternalDefinitions.Contains(TEXT("PM_Creator_asset")));
				ENTITY_TEST_EQUAL(TEXT("An internal project gets only the subclass"), 1, InternalDefinitions.Num());

				// Solaris bypasses the reflector without Scene Graph or without instanced access, and its fallback is a plain
				// mesh value named after the asset. Packed meshes must get nothing in those cases.
				TArray<FString> NoSceneGraphDefinitions;
				QueryDefinitions(TEXT("Assets_packed_mesh"), false, NoSceneGraphDefinitions, false);
				TestTrue(TEXT("A project without Scene Graph gets no definition"), NoSceneGraphDefinitions.IsEmpty());

				TArray<FString> InternalNoSceneGraphDefinitions;
				QueryDefinitions(nullptr, true, InternalNoSceneGraphDefinitions, false);
				TestTrue(TEXT("An internal project without Scene Graph gets no definition"), InternalNoSceneGraphDefinitions.IsEmpty());

				TArray<FString> NotYetParameterizedDefinitions;
				QueryDefinitions(TEXT("Assets_packed_mesh"), false, NotYetParameterizedDefinitions, true, UploadedAtVersion + 1);
				TestTrue(TEXT("A config entry public before it is parameterized gives no definition"), NotYetParameterizedDefinitions.IsEmpty());

				ENTITY_TEST_NOT_NULL(TEXT("Valkyrie.EnablePropertyReflection exists"), IConsoleManager::Get().FindConsoleVariable(TEXT("Valkyrie.EnablePropertyReflection")));
				TArray<FString> NoPropertyReflectionDefinitions;
				{
					const FScopedCVar<bool> PropertyReflectionOff(TEXT("Valkyrie.EnablePropertyReflection"), false);
					QueryDefinitions(nullptr, true, NoPropertyReflectionDefinitions);
				}
				TestTrue(TEXT("Property reflection switched off gives no definition"), NoPropertyReflectionDefinitions.IsEmpty());
			});

			It("AliasesARedirectorOnlyWhilePackedMeshReflectionIsEnabled", [this]()
			{
				// The alias names the class its target generates, which only exists in the digest while packed mesh reflection is
				// enabled. Solaris routes a redirector to its alias fragment without the query that checks that setting.
				UVerseClass* WrapperClass = Cast<UVerseClass>(verse::packed_mesh::StaticClass());
				UVerseClass* PublifiedClass = Cast<UVerseClass>(verse::mesh::StaticClass());
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper is a Verse class"), WrapperClass);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh is a Verse class"), PublifiedClass);
				const FVniTypeDesc* ClassDesc = WrapperClass->GetNativeTypeDesc();
				const FVniTypeDesc* PublifiedClassDesc = PublifiedClass->GetNativeTypeDesc();
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper type description"), ClassDesc);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh type description"), PublifiedClassDesc);

				const Verse::AssetReflection::FAssetType AssetType{ .ClassDesc = *ClassDesc, .PublifiedClassDesc = *PublifiedClassDesc, .bIsInternal = true };
				const FAssetData RedirectorData(FName(TEXT("/Game/Test/PM_Old")), FName(TEXT("/Game/Test")), FName(TEXT("PM_Old")), UPackedMesh::StaticClass()->GetClassPathName());
				const FAssetData TargetData(FName(TEXT("/Game/Test/PM_New")), FName(TEXT("/Game/Test")), FName(TEXT("PM_New")), UPackedMesh::StaticClass()->GetClassPathName());
				UVerseAssetsConfig* AssetsConfig = NewObject<UVerseAssetsConfig>(GetTransientPackage());
				const Verse::AssetReflection::FAsset Asset{ .Data = RedirectorData, .Type = AssetType, .RedirectorTarget = TargetData, .AssetTypeConfig = AssetsConfig->GetAssetConfig(AssetType.ClassDesc.UEName) };
				const Verse::AssetReflection::FInstancedAssetQueryInput Input{ .Asset = Asset, .AssetsConfig = *AssetsConfig, .bIsSceneGraphEnabled = true, .bProjectRequiresInternalAPI = true, .bIsRedirector = true, .VerseUploadedAtFNVersion = 4410 };
				const verse::MeshReflection::PackedMeshInstancedReflection Reflector(verse::packed_mesh::StaticClass()->GetName());

				// A class alias is a fragment with no definition of its own, so the fragments are what is counted.
				auto CountFragments = [&Reflector, &Input]() -> int32
				{
					TSet<FString> LoadingAssets;
					TArray<int> LoadingAssetIds;
					Verse::AssetReflection::FInstancedAssetQueryOutput Output(LoadingAssets, LoadingAssetIds);
					Reflector.Query(Output, Input);
					return Output.Fragments.Num();
				};

				{
					const FScopedCVar<bool> ReflectionOn(TEXT("SceneGraph.PackedMesh.EnableVerseReflection"), true);
					ENTITY_TEST_EQUAL(TEXT("A redirector is aliased while packed mesh reflection is enabled"), 1, CountFragments());
				}
				{
					const FScopedCVar<bool> ReflectionOff(TEXT("SceneGraph.PackedMesh.EnableVerseReflection"), false);
					ENTITY_TEST_EQUAL(TEXT("A redirector gets no alias while packed mesh reflection is disabled"), 0, CountFragments());
				}
			});

			It("ParsesTheUniqueMaterialsTagIntoSlotNamesAndPaths", [this]()
			{
				TArray<TPair<FName, FString>> Slots;
				verse::MeshReflection::PackedMeshInstancedReflection::ParseUniqueMaterialsTag(TEXT("Bark=/Game/M/Bark.Bark;Bark_1=/Game/N/Bark.Bark"), Slots);
				ENTITY_TEST_EQUAL(TEXT("Two slots"), 2, Slots.Num());
				ENTITY_TEST_EQUAL(TEXT("First slot name"), FName("Bark"), Slots[0].Key);
				ENTITY_TEST_EQUAL(TEXT("First slot path"), FString(TEXT("/Game/M/Bark.Bark")), Slots[0].Value);
				ENTITY_TEST_EQUAL(TEXT("Second slot name"), FName("Bark_1"), Slots[1].Key);
			});

			It("FoldsItsConsoleVariablesIntoTheReflectionConfigHash", [this]()
			{
				// Solaris keys the cached asset manifest on this hash, so a setting that changes the reflected output must change it too.
				const verse::MeshReflection::PackedMeshInstancedReflection Reflector(verse::packed_mesh::StaticClass()->GetName());
				for (const TCHAR* ConsoleVariableName : { TEXT("SceneGraph.PackedMesh.EnableVerseReflection"), TEXT("SceneGraph.PackedMesh.FilterOutPropertyNamedMesh") })
				{
					IConsoleVariable* ConsoleVariable = IConsoleManager::Get().FindConsoleVariable(ConsoleVariableName);
					ENTITY_TEST_NOT_NULL(TEXT("The reflection console variable exists"), ConsoleVariable);
					const uint32 HashBefore = Reflector.GetReflectionConfigHash();
					uint32 HashToggled = HashBefore;
					{
						const FScopedCVar<bool> Toggled(ConsoleVariableName, !ConsoleVariable->GetBool());
						HashToggled = Reflector.GetReflectionConfigHash();
					}
					TestNotEqual(FString::Printf(TEXT("Toggling %s changes the reflection config hash"), ConsoleVariableName), HashToggled, HashBefore);
					TestEqual(FString::Printf(TEXT("Restoring %s restores the reflection config hash"), ConsoleVariableName), Reflector.GetReflectionConfigHash(), HashBefore);
				}
			});

			It("FiltersTheNamedGuardSlotsWhileSubstitutingADefaultMaterialForTheNullPathSlot", [this]()
			{
				// Drives GetVersePropertiesFromObjectProperties itself (via the test-only FGuardProbeReflection
				// forwarder) with a tag holding a desynced slot name, a slot named Mesh, an unassigned material and
				// one valid slot, so the guard behavior is asserted on the real property loop instead of only on
				// what ParseUniqueMaterialsTag hands it. The desynced slot is silently dropped since it never had a
				// name, while the Mesh-named slot is expected to be reported like any other unusable identifier
				// rather than silently dropped, and the unassigned-material slot is expected to survive with a
				// substituted default material rather than being dropped, matching the loop's null-path fallback.
				FAssetDataTagMap Tags;
				Tags.Add(UPackedMesh::UniqueMaterialsTagName, TEXT("None=/Game/M/Bark.Bark;Mesh=/Game/M/Trunk.Trunk;Bark=None;Leaf=/Game/M/Leaf.Leaf"));
				const FAssetData ProbeAssetData(FName(TEXT("/Game/Test/PackedMeshEditorTest_Probe")), FName(TEXT("/Game/Test")), FName(TEXT("PackedMeshEditorTest_Probe")), UPackedMesh::StaticClass()->GetClassPathName(), Tags);

				verse::IPropertyReflection::FPropertyConversion Conversion(TEXT("PackedMeshUniqueMaterial"), "material", "(/Verse.org/Assets:)material");
				Conversion.bIsAccessible = true;
				const TArray<verse::IPropertyReflection::FPropertyConversion> PropertyConversions{ Conversion };

				const uLang::TSet<uLang::CUTF8String> ReservedWords;
				const uLang::CUTF8String GeneratedClassName("PackedMeshEditorTest_Probe");
				Verse::FIndent::FactoryType IndentFactory;
				const Verse::FIndent Indent = IndentFactory.Indent(0);

				UVerseClass* WrapperClass = Cast<UVerseClass>(verse::packed_mesh::StaticClass());
				UVerseClass* PublifiedClass = Cast<UVerseClass>(verse::mesh::StaticClass());
				const FVniTypeDesc* ClassDesc = WrapperClass != nullptr ? WrapperClass->GetNativeTypeDesc() : nullptr;
				const FVniTypeDesc* PublifiedClassDesc = PublifiedClass != nullptr ? PublifiedClass->GetNativeTypeDesc() : nullptr;
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper type description"), ClassDesc);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh type description"), PublifiedClassDesc);
				const Verse::AssetReflection::FAssetType AssetType{ .ClassDesc = *ClassDesc, .PublifiedClassDesc = *PublifiedClassDesc, .bIsInternal = true };

				// Packed mesh reflection reads neither the uploaded-at version nor the animation setting.
				const verse::IPropertyReflection::FPropertyGeneratorInput Input(&ProbeAssetData, AssetType, Verse::AssetReflection::EAccessLevel::Public, PropertyConversions, ReservedWords, GeneratedClassName, nullptr, Indent, false, /*InVerseUploadedAtFNVersion=*/0, /*bInIsSceneGraphAnimationEnabled=*/false);

				uLang::CUTF8StringBuilder Manifest;
				uLang::CUTF8StringBuilder DigestNotes;
				verse::IPropertyReflection::FPropertyGeneratorOutput Output(Manifest, DigestNotes);

				const FGuardProbeReflection Probe(verse::packed_mesh::StaticClass()->GetName());
				const bool bGenerated = Probe.ProbeGetVersePropertiesFromObjectProperties(Input, Output);

				ENTITY_TEST_TRUE(TEXT("Property generation succeeded"), bGenerated);
				ENTITY_TEST_EQUAL(TEXT("The None-named slot and the Mesh-named slot are filtered out, leaving the null-path slot and the valid slot"), 2, Output.ParametersFound.Num());
				if (Output.ParametersFound.Num() == 2)
				{
					const FString FirstEmittedName(UTF8_TO_TCHAR(Output.ParametersFound[0].Name.AsCString()));
					const FString SecondEmittedName(UTF8_TO_TCHAR(Output.ParametersFound[1].Name.AsCString()));
					ENTITY_TEST_EQUAL(TEXT("The null-path slot is retained under its own name rather than dropped"), FString(TEXT("Bark")), FirstEmittedName);
					ENTITY_TEST_EQUAL(TEXT("The valid slot is retained under its own name"), FString(TEXT("Leaf")), SecondEmittedName);
				}

				// The Mesh-named slot collides with the generated Mesh<override> member, so it must be reported
				// like any other unusable identifier instead of vanishing without a trace.
				ENTITY_TEST_EQUAL(TEXT("The Mesh-named slot is reported as a bad identifier"), 1, Output.ParametersBadIdentifier.Num());
				if (Output.ParametersBadIdentifier.Num() == 1)
				{
					const FString BadIdentifierName(UTF8_TO_TCHAR(Output.ParametersBadIdentifier[0].AsCString()));
					ENTITY_TEST_EQUAL(TEXT("The reported bad identifier is the Mesh slot"), FString(TEXT("Mesh")), BadIdentifierName);
				}
			});

			It("SkipsEntityOwnedPackedMeshes", [this]()
			{
				UVerseClass* WrapperClass = Cast<UVerseClass>(verse::packed_mesh::StaticClass());
				UVerseClass* PublifiedClass = Cast<UVerseClass>(verse::mesh::StaticClass());
				const FVniTypeDesc* ClassDesc = WrapperClass != nullptr ? WrapperClass->GetNativeTypeDesc() : nullptr;
				const FVniTypeDesc* PublifiedClassDesc = PublifiedClass != nullptr ? PublifiedClass->GetNativeTypeDesc() : nullptr;
				ENTITY_TEST_NOT_NULL(TEXT("Wrapper type description"), ClassDesc);
				ENTITY_TEST_NOT_NULL(TEXT("Mesh type description"), PublifiedClassDesc);

				FAssetDataTagMap Tags;
				Tags.Add(UPackedMesh::OwnerEntityTagName, TEXT("/Game/Maps/MyMap.MyMap:PersistentLevel.LevelEntity.MyEntity"));
				const FAssetData OwnedAssetData(FName(TEXT("/Game/Maps/PackedMeshes/MyMap/MyEntity_PackedMesh")), FName(TEXT("/Game/Maps/PackedMeshes/MyMap")), FName(TEXT("MyEntity_PackedMesh")), UPackedMesh::StaticClass()->GetClassPathName(), Tags);

				const Verse::AssetReflection::FAssetType AssetType{ .ClassDesc = *ClassDesc, .PublifiedClassDesc = *PublifiedClassDesc, .bIsInternal = true };
				UVerseAssetsConfig* AssetsConfig = NewObject<UVerseAssetsConfig>(GetTransientPackage());
				const Verse::AssetReflection::FAsset Asset{ .Data = OwnedAssetData, .Type = AssetType, .RedirectorTarget = FAssetData(), .AssetTypeConfig = AssetsConfig->GetAssetConfig(AssetType.ClassDesc.UEName) };
				const Verse::AssetReflection::FInstancedAssetQueryInput Input{ .Asset = Asset, .AssetsConfig = *AssetsConfig, .bIsSceneGraphEnabled = true, .bProjectRequiresInternalAPI = true, .VerseUploadedAtFNVersion = 4410 };
				const verse::MeshReflection::PackedMeshInstancedReflection Reflector(verse::packed_mesh::StaticClass()->GetName());

				TSet<FString> LoadingAssets;
				TArray<int> LoadingAssetIds;
				Verse::AssetReflection::FInstancedAssetQueryOutput Output(LoadingAssets, LoadingAssetIds);
				Reflector.Query(Output, Input);
				TestTrue(TEXT("Entity-owned packed mesh emits no Verse definition"), Output.Definitions.IsEmpty());
			});
		});
#endif // WITH_VERSE_COMPILER

		Describe("DetachedPresentation", [this]()
		{
			It("AddsMovesAndRemovesDetachedPackedMeshRenderStatesAndPhysicsBodies", [this]()
			{
				FPackedMeshBuildInput Input;
				UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
				for (int32 Index = 0; Index < 2; ++Index)
				{
					FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
					Instance.Mesh = Cube;
					Instance.Transform = FTransform(FQuat::Identity, FVector(200.0 * Index, 0.0, 0.0));
				}
				{
					FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
					Instance.Mesh = Sphere;
					Instance.Transform = FTransform(FQuat::Identity, FVector(0.0, 300.0, 0.0));
				}
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, GetTransientPackage());
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);

				UE::SceneGraph::PackedMesh::FDetachedPackedMeshDesc Desc;
				Desc.PackedMesh = PackedMesh;
				Desc.bCollidable = true;
				Desc.bQueryable = true;

				UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance Instance(*World, Desc, FTransform(FQuat::Identity, FVector(0.0, 0.0, 0.0)));
				Instance.AddToWorld();

				if (FApp::CanEverRender() && World->Scene != nullptr)
				{
					ENTITY_TEST_EQUAL(TEXT("Detached instance registered both batch render states"), 2, Instance.GetNumActiveRenderStates());
				}
				ENTITY_TEST_EQUAL(TEXT("Detached instance created physics bodies for all 3 instances"), 3, Instance.GetNumPhysicsBodies());

				// Verify collision query hits at origin, then moves with UpdateTransform.
				const FCollisionQueryParams Params(SCENE_QUERY_STAT(PackedMeshDetachedTest), false);
				FHitResult Hit;
				ENTITY_TEST_TRUE(TEXT("Sweep hits detached cube at initial location"), World->SweepSingleByChannel(Hit, FVector(0.0, 0.0, 200.0), FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), Params));

				const FVector MovedOffset(5000.0, 0.0, 0.0);
				Instance.UpdateTransform(FTransform(FQuat::Identity, MovedOffset));
				ENTITY_TEST_FALSE(TEXT("Old location no longer blocks sweep after move"), World->SweepSingleByChannel(Hit, FVector(0.0, 0.0, 200.0), FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), Params));
				ENTITY_TEST_TRUE(TEXT("Moved location blocks sweep after move"), World->SweepSingleByChannel(Hit, MovedOffset + FVector(0.0, 0.0, 200.0), MovedOffset + FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), Params));

				Instance.RemoveFromWorld();
				ENTITY_TEST_EQUAL(TEXT("Render states removed"), 0, Instance.GetNumActiveRenderStates());
				ENTITY_TEST_EQUAL(TEXT("Physics bodies removed"), 0, Instance.GetNumPhysicsBodies());
				ENTITY_TEST_FALSE(TEXT("Moved location no longer blocks sweep after removal"), World->SweepSingleByChannel(Hit, MovedOffset + FVector(0.0, 0.0, 200.0), MovedOffset + FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), Params));
			});

			It("ReadsPackedMeshEntityMetaDataAndPresentsItUnloadedThroughProxies", [this]()
			{
				IConsoleVariable* OffsetTableCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("save.PackageOffsetTableEnabled"));
				IConsoleVariable* StructuredMetadataCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Entity.PackageStructuredMetadataEnabled"));
				ENTITY_TEST_NOT_NULL(TEXT("save.PackageOffsetTableEnabled CVar exists"), OffsetTableCVar);
				ENTITY_TEST_NOT_NULL(TEXT("Entity.PackageStructuredMetadataEnabled CVar exists"), StructuredMetadataCVar);
				const bool bPrevOffsetTable = OffsetTableCVar->GetBool();
				const bool bPrevStructuredMetadata = StructuredMetadataCVar->GetBool();
				OffsetTableCVar->Set(true, ECVF_SetByCode);
				StructuredMetadataCVar->Set(true, ECVF_SetByCode);
				ON_SCOPE_EXIT
				{
					StructuredMetadataCVar->Set(bPrevStructuredMetadata, ECVF_SetByCode);
					OffsetTableCVar->Set(bPrevOffsetTable, ECVF_SetByCode);
				};

				// Build a standalone packed mesh in its own package and place an entity referencing it in a saved map.
				UseNewMapWorld();
				const FVector EntityLocation(1200.0, 0.0, 0.0);

				ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(MapWorld->PersistentLevel);
				verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(LevelEntityActor->GetLevelEntity(), verse::entity::StaticClass(), FName("UnloadedPackedMeshEntity"));
				const FTransform EntityLocalTransform(FQuat::Identity, EntityLocation);
				UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
				LevelEntityActor->AddEntity(PackedMeshEntity);

				FPackedMeshBuildInput Input;
				UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
				for (int32 Index = 0; Index < 2; ++Index)
				{
					FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
					Instance.Mesh = Cube;
					Instance.Transform = FTransform(FQuat::Identity, FVector(200.0 * Index, 0.0, 0.0));
				}
				{
					FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
					Instance.Mesh = Sphere;
					Instance.Transform = FTransform(FQuat::Identity, FVector(0.0, 300.0, 0.0));
				}

				const FString PackedMeshName = FString::Printf(TEXT("PackedMeshProxyTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
				UPackage* PackedMeshPackage = CreatePackage(*(TEXT("/Temp/PackedMeshEditorTests/") + PackedMeshName));
				PackedMeshPackage->MarkAsFullyLoaded();
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, PackedMeshPackage, FName(*PackedMeshName));
				ENTITY_TEST_NOT_NULL(TEXT("Standalone packed mesh built"), PackedMesh);
				AssetsToDelete.Emplace(PackedMesh);

				verse::mesh_component* MeshComponent = UE::SceneGraphAPI::ConstructComponent<verse::mesh_component>(PackedMeshEntity);
				ENTITY_TEST_NOT_NULL(TEXT("Plain mesh_component constructed"), MeshComponent);
				verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
				Wrapper->SetAssetPath(PackedMesh->GetPathName());
				FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
				MeshComponent->Mesh.Init(Wrapper, MeshComponent);
				const FProperty* MeshField = MeshComponent->GetClass()->FindPropertyByName(::Verse::Names::VersePropToUEFName(TEXT("Mesh")));
				if (MeshField == nullptr)
				{
					MeshField = MeshComponent->GetClass()->FindPropertyByName(TEXT("Mesh"));
				}
				if (MeshField != nullptr)
				{
					FPropertyVisitorPath MeshFieldPath;
					MeshFieldPath.Push(FPropertyVisitorInfo(MeshField));
					FOverridableManager::Get().OverrideProperty(MeshComponent, MeshFieldPath);
				}
				MeshComponent->SetIsVisible(Eaccessor{}, true);
				MeshComponent->SetHiddenInGame(false);
				MeshComponent->SetCollidable(Eaccessor{}, true);
				MeshComponent->SetQueryable(Eaccessor{}, true);
				ENTITY_TEST_TRUE(TEXT("Mesh component added to entity"), UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent));

				const FSoftObjectPath SavedEntityPath(PackedMeshEntity);
				const FSoftObjectPath SavedPackedMeshPath(PackedMesh);
				const FName SavedMapPackageName = MapPackage->GetFName();
				const FString SavedMapFilename = MapFilename;

				ENTITY_TEST_TRUE(TEXT("Map saved with entity metadata"), SaveMapWorld());
				ENTITY_TEST_TRUE(TEXT("Map unloaded so entity is no longer in memory"), UnloadMapWorld());
				ENTITY_TEST_NULL(TEXT("Packed mesh entity is unloaded"), FindObject<UObject>(nullptr, *SavedEntityPath.ToString()));

				// Scan the saved map header-only (without loading the entity) and compose its metadata store.
				UE::EntityMetaData::FEntityMetaDataStore Store;
				UE::EntityMetaData::FScanOptions ScanOptions;
				UE::EntityMetaData::FScanResult ScanResult;
				ENTITY_TEST_TRUE(TEXT("Package metadata scanned from disk"), UE::EntityMetaData::ScanPackageMetaData(SavedMapFilename, SavedMapPackageName, ScanOptions, Store, &ScanResult));
				ENTITY_TEST_TRUE(TEXT("Root package has entity metadata"), ScanResult.bRootPackageRead && ScanResult.bRootPackageHasEntityMetaData);

				TArray<UE::EntityMetaData::FEntityMetaDataId> DirtyIds;
				Store.TakeEntitiesToCompose(DirtyIds);
				for (const UE::EntityMetaData::FEntityMetaDataId Id : DirtyIds)
				{
					if (const UE::EntityMetaData::FMetadataRef* RecordRef = Store.FindSavedRecordRef(Id))
					{
						if (const FEntityMetaDataSavedRecord* SavedRecord = Store.FindMetadata<FEntityMetaDataSavedRecord>(Id))
						{
							FEntityMetaDataComposedRecord& ComposedRecord = Store.GetMutableComposedRecord(*RecordRef);
							UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, *SavedRecord, ComposedRecord);
						}
					}
					Store.ClearComposeDirty(Id);
				}

				UE::EntityMetaData::Read::FResolvedEntityTree Tree(Store, /*InClassMetaData=*/nullptr);
				UE::EntityMetaData::Read::FResolvedEntityTreeOwnerAccess::Build(Tree);
				const UE::EntityMetaData::Read::FResolvedEntityId Node = Tree.FindByPath(SavedEntityPath);
				ENTITY_TEST_TRUE(TEXT("Resolved tree contains the unloaded packed mesh entity"), Tree.IsValid(Node));

				// Verify EntityMetaData readers extract the standalone UPackedMesh path and do not treat Mesh as a material slot.
				FEntityMetaDataMeshComponentValues MeshValues;
				const UE::EntityMetaData::Read::FReadResult ValuesResult = UE::EntityMetaData::Read::ReadComponentValues(Tree, Node, MeshValues);
				ENTITY_TEST_TRUE(TEXT("Mesh component values read cleanly"), ValuesResult.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
				ENTITY_TEST_EQUAL(TEXT("MeshAsset matches the standalone UPackedMesh path"), SavedPackedMeshPath, MeshValues.MeshAsset);
				ENTITY_TEST_TRUE(TEXT("MeshValues preserves Enabled"), MeshValues.Enabled);
				ENTITY_TEST_TRUE(TEXT("MeshValues preserves VisibleInternal"), MeshValues.VisibleInternal);

				FEntityMetaDataMeshComponentCollision CollisionValues;
				const UE::EntityMetaData::Read::FReadResult CollisionResult = UE::EntityMetaData::Read::ReadComponentValues(Tree, Node, CollisionValues);
				ENTITY_TEST_TRUE(TEXT("Mesh component collision values read cleanly"), CollisionResult.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
				ENTITY_TEST_TRUE(TEXT("CollisionValues preserves CollidableInternal"), CollisionValues.CollidableInternal);
				ENTITY_TEST_TRUE(TEXT("CollisionValues preserves QueryableInternal"), CollisionValues.QueryableInternal);

				FEntityMetaDataMeshComponentMaterials MaterialValues;
				const UE::EntityMetaData::Read::FReadResult MaterialsResult = UE::EntityMetaData::Read::ReadComponentValues(Tree, Node, MaterialValues);
				ENTITY_TEST_TRUE(TEXT("Mesh component materials read cleanly"), MaterialsResult.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
				ENTITY_TEST_TRUE(TEXT("Mesh field is not misread as a material slot"), MaterialValues.Slots.IsEmpty());

				// Present the unloaded entity in TestContext->TestWorld through FEntityMetaDataProxies using a synchronous loader.
				const FCollisionQueryParams SweepParams(SCENE_QUERY_STAT(PackedMeshProxyEndToEndTest), false);
				FHitResult Hit;
				{
					UE::EntityMetaData::FEntityMetaDataProxies Proxies(
						*World,
						Tree,
						[](TConstArrayView<FSoftObjectPath> AssetPaths, TFunction<void()> OnLoaded) -> TUniquePtr<UE::EntityMetaData::IProxyAssetRequest>
						{
							for (const FSoftObjectPath& Path : AssetPaths)
							{
								Path.TryLoad();
							}
							if (OnLoaded)
							{
								OnLoaded();
							}
							return nullptr;
						});

					Proxies.Tick();

					ENTITY_TEST_TRUE(TEXT("Proxy state is Built"), Proxies.GetProxyState(Node) == UE::EntityMetaData::FEntityMetaDataProxies::EProxyState::Built);
					ENTITY_TEST_FALSE(TEXT("Packed mesh proxy does not allocate a static-mesh Mass entity"), Proxies.GetProxyMassEntity(Node).IsSet());
					const UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance* Detached = Proxies.GetProxyPackedMesh(Node);
					ENTITY_TEST_NOT_NULL(TEXT("Packed mesh proxy owns a detached packed mesh presentation"), Detached);
					if (Detached != nullptr)
					{
						if (FApp::CanEverRender() && World->Scene != nullptr)
						{
							ENTITY_TEST_EQUAL(TEXT("Detached proxy registered render states for both batches"), 2, Detached->GetNumActiveRenderStates());
						}
						ENTITY_TEST_EQUAL(TEXT("Detached proxy created physics bodies for all 3 instances"), 3, Detached->GetNumPhysicsBodies());
					}
					ENTITY_TEST_EQUAL(TEXT("Proxies reports 1 node with physics bodies"), 1, Proxies.NumBodies());

					ENTITY_TEST_TRUE(
						TEXT("Sweep hits the unloaded packed mesh proxy at its saved world location"),
						World->SweepSingleByChannel(Hit, EntityLocation + FVector(0.0, 0.0, 200.0), EntityLocation + FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), SweepParams));
					ENTITY_TEST_NULL(TEXT("Detached proxy hit has no owning actor"), Hit.GetActor());
					ENTITY_TEST_NULL(TEXT("Detached proxy hit has no owning component"), Hit.GetComponent());
				}

				ENTITY_TEST_FALSE(
					TEXT("Sweep no longer hits after FEntityMetaDataProxies is destroyed"),
					World->SweepSingleByChannel(Hit, EntityLocation + FVector(0.0, 0.0, 200.0), EntityLocation + FVector(0.0, 0.0, -200.0), FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.0f), SweepParams));
			});
		});
	}
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_AUTOMATION_WORKER
