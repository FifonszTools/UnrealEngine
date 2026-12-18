// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ============================================================================================================================================================================
// Packed mesh part replacement - Test Suite (SceneGraph.PackedMesh.PartReplacement)
//
// What happens to a placed packed mesh when the editor replaces one of its part meshes in memory: a package reload, a force delete
// or a consolidation repoints the batch at another mesh, or at none, then frees the previous one before returning. A consolidation
// of a material the bake overrides a slot with repoints the packed mesh at the target material the same way, and a consolidation or a force
// delete of the physical material a descriptor body overrides repoints it at the target, or at none.
// Fixture: Editor test world, each part mesh, material or physical material the only asset of its own uniquely named /Temp package, one rooted entity drawing one batch.
// Editor context only: reloading, force deleting and consolidating assets are editor operations (a force delete asserts GIsEditor).
//
// Tests (6):
// +-------+------------------------------------------------------------+-----------------------------------------------------------+--------+--------------------+
// | Group | Test                                                       | What it verifies                                          | World  | Packed mesh        |
// +-------+------------------------------------------------------------+-----------------------------------------------------------+--------+--------------------+
// | 1     | RebuildsTheBatchOnTheReloadedPartWhenItsPackageIsReloaded  | Part package reload -> proxy and bodies on reloaded part  | Editor | Builder, inlined   |
// | 1     | DropsTheBatchProxyAndBodiesWhenThePartIsForceDeleted       | Part force deleted -> no proxy, no body left on it        | Editor | Builder, inlined   |
// | 1     | RebuildsTheBatchOnThePartItsPartIsConsolidatedInto         | Part consolidated -> proxy and bodies on the target part  | Editor | Builder, inlined   |
// +-------+------------------------------------------------------------+-----------------------------------------------------------+--------+--------------------+
// | 2     | RebindsTheBodyPhysicalMaterialWhenAnOverrideIsConsolidated | Override consolidated -> shapes on the target's phys mat  | Editor | Builder, inlined   |
// | 2     | RebindsTheBodiesWhenTheirPhysicalMaterialIsConsolidated    | Phys mat override consolidated -> shapes on the target    | Editor | Builder, inlined   |
// | 2     | RebindsTheBodiesWhenTheirPhysicalMaterialIsForceDeleted    | Phys mat override force deleted -> shapes on a fallback   | Editor | Builder, inlined   |
// +-------+------------------------------------------------------------+-----------------------------------------------------------+--------+--------------------+
//
// ============================================================================================================================================================================

#include "Chaos/PhysicalMaterials.h"
#include "Chaos/ShapeInstance.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/CollisionProfile.h"
#include "Engine/HitResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "HAL/FileManager.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "Math/Transform.h"
#include "Math/Vector2D.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "NaniteSceneProxy.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshTestHelpers.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysInterface_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PhysicsInterfaceTypesCore.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshResources.h"
#include "StaticMeshSceneProxy.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

#if WITH_EDITOR
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#endif

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

namespace FPackedMeshPartReplacementTests
{
	BEGIN_DEFINE_SPEC(FPackedMeshPartReplacementSpec, "SceneGraph.PackedMesh.PartReplacement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		TUniquePtr<FEntityTestHelpers::FEntityTestContext> TestContext;
		UWorld* World = nullptr;
		TArray<FString> TempPackageNames;
		TArray<FString> PartFilenames;

		/** Every replacement collects garbage, and nothing else references a detached entity or its transient packed mesh. */
		TStrongObjectPtr<verse::entity> SubjectEntity;
		TStrongObjectPtr<UPackedMesh> SubjectPackedMesh;
		UE::PackedMeshTests::FPackedMeshEntity Subject;

		/** A copy of Source as the only asset of a new /Temp package, also written to disk when bSave so that a reload has a file to read. */
		UStaticMesh* MakePartMesh(UStaticMesh* Source, bool bSave)
		{
			const FString PartPackageName = FString::Printf(TEXT("/Temp/PackedMeshPartReplacement/Part_%s"), *FGuid::NewGuid().ToString());
			TempPackageNames.Add(PartPackageName);
			UPackage* Package = CreatePackage(*PartPackageName);
			Package->MarkAsFullyLoaded();
			UStaticMesh* PartMesh = DuplicateObject<UStaticMesh>(Source, Package, TEXT("Part"));
			PartMesh->SetFlags(RF_Public | RF_Standalone);
			UE::PackedMeshTests::FinishBuild(PartMesh);
			if (!bSave)
			{
				return PartMesh;
			}

			const FString Filename = FPackageName::LongPackageNameToFilename(PartPackageName, FPackageName::GetAssetPackageExtension());
			PartFilenames.Add(Filename);
			// A file left behind by an aborted run would make the fresh package look partially loaded, and SavePackage refuses those.
			IFileManager::Get().Delete(*Filename, false, true, true);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.bSlowTask = false;
			SaveArgs.bWarnOfLongFilename = false;
			return TestTrue(TEXT("Part mesh saved"), UPackage::Save(Package, PartMesh, *Filename, SaveArgs).IsSuccessful()) ? PartMesh : nullptr;
		}

		/** A material instance of the engine default material whose physical material is PhysicalMaterial, as the only asset of a new /Temp package. */
		UMaterialInterface* MakeMaterial(UPhysicalMaterial* PhysicalMaterial)
		{
			const FString MaterialPackageName = FString::Printf(TEXT("/Temp/PackedMeshPartReplacement/Material_%s"), *FGuid::NewGuid().ToString());
			TempPackageNames.Add(MaterialPackageName);
			UPackage* Package = CreatePackage(*MaterialPackageName);
			Package->MarkAsFullyLoaded();
			UMaterialInstanceConstant* Material = NewObject<UMaterialInstanceConstant>(Package, TEXT("Material"), RF_Public | RF_Standalone);
			Material->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(UMaterial::GetDefaultMaterial(MD_Surface));
			Material->bOverridePhysMaterial = true;
			Material->GetPartial<FMaterialInstanceEngineProperties>().PhysMaterial = PhysicalMaterial;
			return Material;
		}

		/** A physical material as the only asset of a new /Temp package, so that a consolidation or a force delete can remove it. */
		UPhysicalMaterial* MakePhysicalMaterial()
		{
			const FString PhysicalMaterialPackageName = FString::Printf(TEXT("/Temp/PackedMeshPartReplacement/PhysicalMaterial_%s"), *FGuid::NewGuid().ToString());
			TempPackageNames.Add(PhysicalMaterialPackageName);
			UPackage* Package = CreatePackage(*PhysicalMaterialPackageName);
			Package->MarkAsFullyLoaded();
			return NewObject<UPhysicalMaterial>(Package, TEXT("PhysicalMaterial"), RF_Public | RF_Standalone);
		}

		/** One blocking cube at the origin whose descriptor body overrides the physical material, in the scene and in the physics scene. */
		bool PlaceSubjectWithPhysicalMaterialOverride(UPhysicalMaterial* PhysicalMaterial)
		{
			FPackedMeshBuildInput Input;
			FSoftISMComponentDescriptor Descriptor(Input.DescriptorTable[0]);
			Descriptor.bUseDefaultCollision = false;
			Descriptor.BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Descriptor.BodyInstance.SetPhysMaterialOverride(PhysicalMaterial);
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = UE::PackedMeshTests::LoadCube();
			Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
			Subject = UE::PackedMeshTests::MakePackedMeshEntity(*World, FPackedMeshBuilder::Build(Input, GetTransientPackage()));
			SubjectEntity.Reset(Subject.Entity);
			SubjectPackedMesh.Reset(Subject.PackedMesh);
			if (!TestNotNull(TEXT("Subject placed"), Subject.MeshComponent))
			{
				return false;
			}
			UE::PackedMeshTests::AddToScene(Subject, *World);
			UE::PackedMeshTests::TickWorld(*World, 2);
			return true;
		}

		/** One instance of PartMesh at the origin, its slots overridden with MaterialOverrides when given, in the scene and in the physics scene. */
		bool PlaceSubject(UStaticMesh* PartMesh, TConstArrayView<TObjectPtr<UMaterialInterface>> MaterialOverrides = TConstArrayView<TObjectPtr<UMaterialInterface>>())
		{
			UPackedMesh* PackedMesh = UE::PackedMeshTests::BuildPackedMesh(GetTransientPackage(), PartMesh, { FTransform::Identity }, MaterialOverrides);
			Subject = UE::PackedMeshTests::MakePackedMeshEntity(*World, PackedMesh);
			SubjectEntity.Reset(Subject.Entity);
			SubjectPackedMesh.Reset(Subject.PackedMesh);
			if (!TestNotNull(TEXT("Subject placed"), Subject.MeshComponent))
			{
				return false;
			}
			UE::PackedMeshTests::AddToScene(Subject, *World);
			UE::PackedMeshTests::TickWorld(*World, 2);
			return true;
		}

		const FPrimitiveSceneProxy* GetBatchSceneProxy() const
		{
			const FPrimitiveSceneProxy* Proxy = nullptr;
			UE::PackedMeshTests::ForEachPrimitive(*Subject.MeshComponent, [&Proxy](IPrimitiveComponent& Primitive)
			{
				if (Proxy == nullptr)
				{
					Proxy = Primitive.GetSceneProxy();
				}
			});
			return Proxy;
		}

		const FBodyInstance* FindBatchBodyAtOrigin() const
		{
			FHitResult Hit;
			if (!UE::PackedMeshTests::SweepDownAt(*World, FVector2D(0.0, 0.0), Hit))
			{
				return nullptr;
			}
			const IPhysicsBodyInstanceOwner* Owner = IPhysicsBodyInstanceOwner::GetPhysicsBodyInstanceOwnerFromHitResult(Hit, /*bPreferComponent=*/false);
			return Owner != nullptr ? Owner->GetBodyInstance() : nullptr;
		}

		/**
		 * The physical material the shape of the batch body at the origin carries, which is what a hit on it reports. Read from
		 * the shape rather than resolved again through the body owner, which always answers with the current materials.
		 */
		const UPhysicalMaterial* FindBatchShapePhysicalMaterialAtOrigin() const
		{
			const FBodyInstance* Body = FindBatchBodyAtOrigin();
			if (Body == nullptr)
			{
				return nullptr;
			}

			const UPhysicalMaterial* PhysicalMaterial = nullptr;
			FPhysicsCommand::ExecuteRead(Body->GetPhysicsActorHandle(), [Body, &PhysicalMaterial](const FPhysicsActorHandle& Actor)
			{
				TArray<FPhysicsShapeHandle> Shapes;
				Body->GetAllShapes_AssumesLocked(Shapes);
				if (!Shapes.IsEmpty() && Shapes[0].Shape != nullptr && !Shapes[0].Shape->GetMaterials().IsEmpty())
				{
					const Chaos::FChaosPhysicsMaterial* ChaosMaterial = Shapes[0].Shape->GetMaterials()[0].Get();
					PhysicalMaterial = ChaosMaterial != nullptr ? FChaosUserData::Get<UPhysicalMaterial>(ChaosMaterial->UserData) : nullptr;
				}
			});
			return PhysicalMaterial;
		}

		/**
		 * Checks, before replacing PartMesh, that the batch proxy is told apart by the part it draws, as TestBatchMovedTo relies on:
		 * it draws PartMesh, and not OtherPartMesh when one is given.
		 */
		void TestBatchProxyDrawsPartMesh(const UStaticMesh* PartMesh, const UStaticMesh* OtherPartMesh = nullptr)
		{
			if (UE::PackedMeshTests::HasSceneProxies())
			{
				const FPrimitiveSceneProxy* Proxy = GetBatchSceneProxy();
				TestTrue(TEXT("The batch proxy draws the part mesh before the replacement"), Proxy != nullptr && UE::PackedMeshTests::DrawsPartMesh(*Proxy, PartMesh));
				if (OtherPartMesh != nullptr)
				{
					TestFalse(TEXT("The batch proxy does not draw the other part mesh before the replacement"), Proxy != nullptr && UE::PackedMeshTests::DrawsPartMesh(*Proxy, OtherPartMesh));
				}
			}
		}

		/**
		 * Right after the operation that freed the previous part mesh, then once the new part mesh finished building: the batch
		 * names NewPartMesh, and every proxy and body it had on the previous part mesh was replaced by ones built from NewPartMesh,
		 * or by none when NewPartMesh is null.
		 */
		void TestBatchMovedTo(const UStaticMesh* NewPartMesh, const TWeakObjectPtr<UStaticMesh>& PartMeshBefore)
		{
			TestFalse(TEXT("The previous part mesh was collected"), PartMeshBefore.IsValid(/*bEvenIfGarbage=*/true));
			TestTrue(TEXT("The batch names the new part mesh"), Subject.PackedMesh->Batches[0].Mesh == NewPartMesh);
			if (UE::PackedMeshTests::HasSceneProxies())
			{
				// The new part mesh, and its render data, existed before the previous one was freed, so a proxy still built from
				// the freed part cannot be taken for one drawing the new part.
				const FPrimitiveSceneProxy* Proxy = GetBatchSceneProxy();
				TestTrue(TEXT("No proxy built from the previous part mesh remains in the scene"), Proxy == nullptr || UE::PackedMeshTests::DrawsPartMesh(*Proxy, NewPartMesh));
			}

			FStaticMeshCompilingManager::Get().FinishAllCompilation();
			UE::PackedMeshTests::TickWorld(*World, 2);
			const FBodyInstance* Body = FindBatchBodyAtOrigin();
			if (NewPartMesh == nullptr)
			{
				TestNull(TEXT("The batch has no proxy without a part mesh"), GetBatchSceneProxy());
				TestNull(TEXT("The batch has no body without a part mesh"), Body);
				return;
			}
			if (UE::PackedMeshTests::HasSceneProxies())
			{
				TestNotNull(TEXT("The batch has a proxy on the new part mesh"), GetBatchSceneProxy());
			}
			TestTrue(TEXT("The batch bodies were built from the new part mesh's body setup"), Body != nullptr && Body->GetBodySetup() == NewPartMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup());
		}
	END_DEFINE_SPEC(FPackedMeshPartReplacementSpec)

	void FPackedMeshPartReplacementSpec::Define()
	{
		BeforeEach([this]()
		{
			TestContext = MakeUnique<FEntityTestHelpers::FEntityTestContext>(EWorldType::Editor, /*bSetAsGWorld=*/false, /*bBeginPlay=*/false);
			World = TestContext->TestWorld;
		});

		AfterEach([this]()
		{
			if (World != nullptr)
			{
				UE::PackedMeshTests::Shutdown(Subject, *World);
			}
			SubjectEntity.Reset();
			SubjectPackedMesh.Reset();
			World = nullptr;
			TestContext.Reset();

			// Looked up by name: a reload replaces the package object, and a delete or a consolidation may already have removed it.
			TArray<UPackage*> PackagesToUnload;
			for (const FString& TempPackageName : TempPackageNames)
			{
				if (UPackage* Package = FindPackage(nullptr, *TempPackageName))
				{
					PackagesToUnload.Add(Package);
				}
			}
			if (!PackagesToUnload.IsEmpty())
			{
				FText ErrorMessage;
				UPackageTools::UnloadPackages(PackagesToUnload, ErrorMessage, /*bUnloadDirtyPackages*/ true);
			}
			TempPackageNames.Reset();
			for (const FString& Filename : PartFilenames)
			{
				IFileManager::Get().Delete(*Filename, false, true, true);
			}
			PartFilenames.Reset();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		});

		It("RebuildsTheBatchOnTheReloadedPartWhenItsPackageIsReloaded", [this]()
		{
			UStaticMesh* PartMesh = MakePartMesh(UE::PackedMeshTests::LoadCube(), /*bSave=*/true);
			if (PartMesh == nullptr || !PlaceSubject(PartMesh))
			{
				return;
			}
			TestBatchProxyDrawsPartMesh(PartMesh);
			const TWeakObjectPtr<UStaticMesh> PartMeshBefore = PartMesh;
			const FString PartPackageName = PartMesh->GetPackage()->GetName();

			FText ErrorMessage;
			if (!TestTrue(TEXT("Part package reloaded"), UPackageTools::ReloadPackages({ PartMesh->GetPackage() }, ErrorMessage, EReloadPackagesInteractionMode::AssumePositive)))
			{
				return;
			}
			PartMesh = nullptr;
			UPackage* ReloadedPackage = FindPackage(nullptr, *PartPackageName);
			UStaticMesh* ReloadedPartMesh = ReloadedPackage != nullptr ? FindObject<UStaticMesh>(ReloadedPackage, TEXT("Part")) : nullptr;
			if (!TestNotNull(TEXT("Reloaded part mesh"), ReloadedPartMesh))
			{
				return;
			}
			TestBatchMovedTo(ReloadedPartMesh, PartMeshBefore);
		});

		It("DropsTheBatchProxyAndBodiesWhenThePartIsForceDeleted", [this]()
		{
			UStaticMesh* PartMesh = MakePartMesh(UE::PackedMeshTests::LoadCube(), /*bSave=*/false);
			if (!PlaceSubject(PartMesh))
			{
				return;
			}
			TestBatchProxyDrawsPartMesh(PartMesh);
			const TWeakObjectPtr<UStaticMesh> PartMeshBefore = PartMesh;

			if (!TestEqual(TEXT("Part mesh force deleted"), ObjectTools::ForceDeleteObjects({ PartMesh }, /*ShowConfirmation=*/false), 1))
			{
				return;
			}
			PartMesh = nullptr;
			TestBatchMovedTo(nullptr, PartMeshBefore);
		});

		It("RebuildsTheBatchOnThePartItsPartIsConsolidatedInto", [this]()
		{
			UStaticMesh* PartMesh = MakePartMesh(UE::PackedMeshTests::LoadCube(), /*bSave=*/false);
			UStaticMesh* TargetPartMesh = MakePartMesh(UE::PackedMeshTests::LoadSphere(), /*bSave=*/false);
			if (!PlaceSubject(PartMesh))
			{
				return;
			}
			TestBatchProxyDrawsPartMesh(PartMesh, TargetPartMesh);
			const TWeakObjectPtr<UStaticMesh> PartMeshBefore = PartMesh;

			TArray<UObject*> ObjectsToConsolidate = { PartMesh };
			PartMesh = nullptr;
			ObjectTools::ConsolidateObjects(TargetPartMesh, ObjectsToConsolidate, /*bShowDeleteConfirmation=*/false);
			TestBatchMovedTo(TargetPartMesh, PartMeshBefore);
		});

		It("RebindsTheBodyPhysicalMaterialWhenAnOverrideIsConsolidated", [this]()
		{
			// Held here: the bodies only hold their physics handles, and the consolidation deletes the material holding the first one.
			const TStrongObjectPtr<UPhysicalMaterial> PhysicalMaterialBefore(NewObject<UPhysicalMaterial>());
			const TStrongObjectPtr<UPhysicalMaterial> PhysicalMaterialAfter(NewObject<UPhysicalMaterial>());
			UMaterialInterface* OverrideMaterial = MakeMaterial(PhysicalMaterialBefore.Get());
			UMaterialInterface* TargetMaterial = MakeMaterial(PhysicalMaterialAfter.Get());
			const TArray<TObjectPtr<UMaterialInterface>> MaterialOverrides = { OverrideMaterial };
			if (!PlaceSubject(UE::PackedMeshTests::LoadCube(), MaterialOverrides))
			{
				return;
			}
			TestTrue(TEXT("The bake overrides the slot"), Subject.PackedMesh->UniqueMaterials.Contains(OverrideMaterial));
			TestTrue(TEXT("The batch body starts on the physical material of the override"), FindBatchShapePhysicalMaterialAtOrigin() == PhysicalMaterialBefore.Get());

			// Repoints the bake at the target material in place: the part mesh and the bake itself stay the same.
			TArray<UObject*> ObjectsToConsolidate = { OverrideMaterial };
			OverrideMaterial = nullptr;
			ObjectTools::ConsolidateObjects(TargetMaterial, ObjectsToConsolidate, /*bShowDeleteConfirmation=*/false);
			if (!TestTrue(TEXT("The bake overrides the slot with the target material"), Subject.PackedMesh->UniqueMaterials.Contains(TargetMaterial)))
			{
				return;
			}
			UE::PackedMeshTests::TickWorld(*World, 2);
			TestTrue(TEXT("The batch body takes the physical material of the target material"), FindBatchShapePhysicalMaterialAtOrigin() == PhysicalMaterialAfter.Get());
		});

		It("RebindsTheBodiesWhenTheirPhysicalMaterialIsConsolidated", [this]()
		{
			UPhysicalMaterial* OverrideBefore = MakePhysicalMaterial();
			UPhysicalMaterial* OverrideAfter = MakePhysicalMaterial();
			if (!PlaceSubjectWithPhysicalMaterialOverride(OverrideBefore))
			{
				return;
			}
			TestTrue(TEXT("The batch body starts on the override"), FindBatchShapePhysicalMaterialAtOrigin() == OverrideBefore);

			TArray<UObject*> ObjectsToConsolidate = { OverrideBefore };
			OverrideBefore = nullptr;
			ObjectTools::ConsolidateObjects(OverrideAfter, ObjectsToConsolidate, /*bShowDeleteConfirmation=*/false);
			if (!TestTrue(TEXT("The bake overrides with the target physical material"), Subject.PackedMesh->Batches[0].Descriptor.BodyInstance.GetPhysMaterialOverride() == OverrideAfter))
			{
				return;
			}
			UE::PackedMeshTests::TickWorld(*World, 2);
			TestTrue(TEXT("The batch body takes the target physical material"), FindBatchShapePhysicalMaterialAtOrigin() == OverrideAfter);
		});

		It("RebindsTheBodiesWhenTheirPhysicalMaterialIsForceDeleted", [this]()
		{
			UPhysicalMaterial* Override = MakePhysicalMaterial();
			if (!PlaceSubjectWithPhysicalMaterialOverride(Override))
			{
				return;
			}
			TestTrue(TEXT("The batch body starts on the override"), FindBatchShapePhysicalMaterialAtOrigin() == Override);
			// Compared by address only once the override is deleted, never dereferenced.
			const UPhysicalMaterial* const DeletedOverride = Override;

			if (!TestEqual(TEXT("Override force deleted"), ObjectTools::ForceDeleteObjects({ Override }, /*ShowConfirmation=*/false), 1))
			{
				return;
			}
			Override = nullptr;
			UE::PackedMeshTests::TickWorld(*World, 2);
			const UPhysicalMaterial* PhysicalMaterialAfter = FindBatchShapePhysicalMaterialAtOrigin();
			TestNotNull(TEXT("The batch body falls back to another physical material"), PhysicalMaterialAfter);
			TestTrue(TEXT("The batch body no longer names the deleted override"), PhysicalMaterialAfter != DeletedOverride);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
