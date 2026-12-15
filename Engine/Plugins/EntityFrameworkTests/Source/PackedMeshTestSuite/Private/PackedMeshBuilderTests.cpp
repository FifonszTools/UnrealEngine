// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ==================================================================================================================================================================================================
// FPackedMeshBuilder - Test Suite (SceneGraph.PackedMesh.Builder)
//
// Covers bucketing, determinism, precision, materials, RebuildInPlace, derived data and extent warnings.
// Fixture: pure builder input in a fresh uniquely named transient package per test; no world.
//
// Tests (41):
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | Group | Test                                                                                           | What it verifies                                        | World | Packed mesh         |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 1     | Bucketing.GroupsByMesh                                                                         | Cube, sphere, cube -> 2 batches, 3 instances            | None  | Builder, transient  |
// | 1     | Bucketing.GroupsByResolvedMaterial                                                             | Material override -> 2 batches, 2 sorted uniques        | None  | Builder, transient  |
// | 1     | Bucketing.MergesAnOverrideThatEqualsTheMeshDefaultWithTheDefaultBatch                          | Override == mesh default -> 1 batch, slot unmapped      | None  | Builder, transient  |
// | 1     | Bucketing.GroupsByDescriptor                                                                   | bCastShadow differs -> 2 batches, unequal descriptors   | None  | Builder, transient  |
// | 1     | Bucketing.MergesInstancesWhoseDescriptorsDifferOnlyInFieldsAStaticBatchIgnores                 | Descriptors differ in ignored fields only -> 1 batch    | None  | Builder, transient  |
// | 1     | Bucketing.ResetsTheDescriptorFieldsAStaticBatchIgnores                                         | Ignored descriptor fields -> reset to defaults in batch | None  | Builder, transient  |
// | 1     | Bucketing.DropsTheInstancesOfAnEditorOnlyDescriptor                                            | Editor-only descriptor instance -> dropped, 1 left      | None  | Builder, transient  |
// | 1     | Bucketing.ResetsDescriptorSoftReferencesAndResolvesOverlayMaterial                             | Descriptor soft refs -> reset; overlay hard-resolved    | None  | Builder, transient  |
// | 1     | Bucketing.WarnsOnceWhenDescriptorIndicesAreOutOfRange                                          | Indices 5 and -1 -> one warning, 1 default batch        | None  | Builder, transient  |
// | 1     | Bucketing.GroupsByCustomDataStrideAndKeepsStride                                               | Stride 2 vs 0 -> 2 batches, data length = count*stride  | None  | Builder, transient  |
// | 1     | Bucketing.ReturnsNullWhenNoInstanceHasAMesh                                                    | Only null-mesh instances -> warning, null result        | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 2     | Determinism.ProducesTheSameBatchOrderAndSourceHashTwice                                        | Build twice -> same order and hash, new BuildId         | None  | Builder, transient  |
// | 2     | Determinism.OrdersBatchesThatDifferOnlyByRuntimeVirtualTexture                                 | Differ only by RVT -> stable order, RVT hard ref        | None  | Builder, transient  |
// | 2     | Determinism.ChangesTheSourceHashWhenAnInstanceMoves                                            | Move one instance -> source hash changes                | None  | Builder, transient  |
// | 2     | Determinism.ChangesTheSourceHashWhenADescriptorBecomesEditorOnly                               | Descriptor flips to editor-only -> source hash changes  | None  | Builder, transient  |
// | 2     | Determinism.KeepsABatchsRandomSeedWhenAnEarlierSortingBatchIsAdded                             | Add earlier-sorting mesh -> sphere batch seed unchanged | None  | Builder, transient  |
// | 2     | Determinism.ExcludesMaxRecommendedExtentFromTheSourceHash                                      | Change MaxRecommendedExtent -> source hash unchanged    | None  | Builder, transient  |
// | 2     | Determinism.IgnoresHowTheDescriptorTableIsSharedBetweenInstances                               | Shared vs per-instance table -> same hash and batches   | None  | Builder, transient  |
// | 2     | Determinism.KeepsInstanceOrderIndependentOfTheLiveSpatialHashCellSizeCvar                      | MinCellSize cvar 8 -> baked order unchanged             | None  | Builder, transient  |
// | 2     | Determinism.GivesDistinctBatchesDistinctRandomSeeds                                            | Material or descriptor differs -> distinct batch seeds  | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 3     | Precision.CompressesWhenEveryInstanceRoundTrips                                                | Small offsets -> Compressed transforms only             | None  | Builder, transient  |
// | 3     | Precision.FallsBackToFullWhenOneInstanceFailsTheRoundTrip                                      | Instance at 1.2e8 cm -> Full transforms only            | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 4     | UniqueMaterials.IncludesMeshDefaultsAndLeavesDefaultSlotsUnmapped                              | Cube default -> unique 0, slot INDEX_NONE, names set    | None  | Builder, transient  |
// | 4     | UniqueMaterials.DisambiguatesSlotNamesWithANumericSuffix                                       | Two materials named Bark -> Bark and Bark_1             | None  | Builder, transient  |
// | 4     | UniqueMaterials.DropsATransientOverrideFromAPackedMeshThatWillBeSaved                          | Transient override, saved pkg -> warned, dropped        | None  | Builder, standalone |
// | 4     | UniqueMaterials.KeepsATransientOverrideInAPackedMeshThatIsNeverSaved                           | Transient override, transient pkg -> kept, no warning   | None  | Builder, transient  |
// | 4     | UniqueMaterials.KeepsATransientOverrideInAPackedMeshBuiltInAGameWorld                          | Transient override, game world -> kept, no warning      | None  | Builder, game world |
// | 4     | UniqueMaterials.RewritesAssetNamesThatAreNotUsableVerseIdentifiers                             | Bark-01, Visible -> Bark_01, Visible_Material           | None  | Builder, transient  |
// | 4     | UniqueMaterials.WarnsWhenATransientOverlayAndRuntimeVirtualTextureWillBeLostOnSave             | Transient overlay+RVT, saved pkg -> warned              | None  | Builder, standalone |
// | 4     | UniqueMaterials.DoesNotWarnAboutTransientOverlaysInAPackedMeshThatIsNeverSaved                 | Transient overlay, transient pkg -> no warn             | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 5     | RefreshFromParts.RemapsToNoOverrideWhenABatchsMeshIsNullAndItsRecordedUniqueMaterialWasDeleted | Null mesh + deleted material -> no null, slot unmapped  | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 6     | RebuildInPlace.BuildRefusesANameAlreadyInUseAndLeavesItsObjectUntouched                        | Build over used name -> error, null, object intact      | None  | Builder, transient  |
// | 6     | RebuildInPlace.KeepsTheObjectAndReplacesItsContentWithTheNewBake                               | Rebuild -> new bake+BuildId, 1 broadcast, editor: dirty | None  | Builder, standalone |
// | 6     | RebuildInPlace.KeepsTheSlotNameOfASurvivingMaterialWhenASameNamedMaterialIsAdded               | Add same-named Bark -> survivor keeps Bark, new Bark_1  | None  | Builder, transient  |
// | 6     | RebuildInPlace.KeepsTheSlotNameOfASurvivingMaterialWhenASameNamedMaterialIsRemoved             | Remove same-named Bark -> survivor keeps Bark_1         | None  | Builder, transient  |
// | 6     | RebuildInPlace.RefusesAPackedMeshWhosePackageIsNotFullyLoadedAndLeavesItUntouched              | RF_NeedLoad set -> ensure, false, no broadcast          | None  | Builder, transient  |
// | 6     | RebuildInPlace.LeavesThePackedMeshUntouchedWhenNoInstanceHasAMesh                              | Meshless input -> false, warning, no change/broadcast   | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 7     | DerivedData.BakesRandomIdsInUnitRange                                                          | 16 instances -> 16 random ids, each in [0,1)            | None  | Builder, transient  |
// | 7     | DerivedData.KeepsCustomDataPairedWithItsTransformAfterSorting                                  | Locality sort -> custom data still tracks its transform | None  | Builder, transient  |
// | 7     | DerivedData.ComputesBatchAndPackedMeshBounds                                                   | Cubes at 0 and 1000 -> bounds span both; batch == total | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
// | 8     | MaxRecommendedExtent.WarnsWhenTheBoundsExceedTheExtent                                         | Extent 100, span 1000 -> one warning, still built       | None  | Builder, transient  |
// | 8     | MaxRecommendedExtent.StaysSilentWhenTheExtentIsZero                                            | Extent 0 -> built, zero extent warnings                 | None  | Builder, transient  |
// +-------+------------------------------------------------------------------------------------------------+---------------------------------------------------------+-------+---------------------+
//
// ==================================================================================================================================================================================================

#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EntityTestUtils.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MaterialDomain.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshTestHelpers.h"
#include "Misc/AutomationTest.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Guid.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "StaticMeshCompiler.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VT/RuntimeVirtualTexture.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

namespace FPackedMeshBuilderTests
{
	BEGIN_DEFINE_SPEC(FPackedMeshBuilderSpec, "SceneGraph.PackedMesh.Builder", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
		UStaticMesh* CubeMesh = nullptr;
		UStaticMesh* SphereMesh = nullptr;
		UMaterialInterface* DefaultSurface = nullptr;

		// A fresh, uniquely named package per test: Build() marks anything it puts in a UPackage RF_Standalone, so
		// reusing the engine's single shared transient package across tests would pile up session-long objects, and
		// a fixed fixture name would rebuild a still-live object from an earlier run in place instead of a new one.
		UPackage* TestPackage = nullptr;
		// TestPackage and every package CreateScratchPackage made, held weakly so AfterEach skips one a GC already reclaimed.
		TArray<TWeakObjectPtr<UPackage>> ScratchPackages;

		/** A second package for a test that needs more than one, named uniquely alongside TestPackage. */
		UPackage* CreateScratchPackage(const FString& Suffix, EObjectFlags ExtraFlags = RF_Transient)
		{
			UPackage* Package = CreatePackage(*(TestPackage->GetName() / Suffix));
			Package->SetFlags(ExtraFlags);
			ScratchPackages.Add(Package);
			return Package;
		}

		FPackedMeshBuildInput::FInstance MakeInstance(UStaticMesh* Mesh, const FVector& Location)
		{
			FPackedMeshBuildInput::FInstance Instance;
			Instance.Mesh = Mesh;
			Instance.Transform = FTransform(FQuat::Identity, Location);
			return Instance;
		}

		int32 CountBatchesUsingMesh(const UPackedMesh& PackedMesh, const UStaticMesh* Mesh)
		{
			int32 Count = 0;
			for (const FPackedMeshBatch& Batch : PackedMesh.Batches)
			{
				if (Batch.Mesh == Mesh)
				{
					++Count;
				}
			}
			return Count;
		}

		/** Reassigns the default material of one slot and waits for the rebuild the property edit triggers. */
		void ReassignSlotMaterial(UStaticMesh* Mesh, int32 SlotIndex, UMaterialInterface* Material)
		{
			TArray<FStaticMaterial> StaticMaterials = Mesh->GetStaticMaterials();
			StaticMaterials[SlotIndex].MaterialInterface = Material;
			Mesh->SetStaticMaterials(StaticMaterials);
			Mesh->PostEditChange();
			FStaticMeshCompilingManager::Get().FinishCompilation({ Mesh });
		}
	END_DEFINE_SPEC(FPackedMeshBuilderSpec)

	void FPackedMeshBuilderSpec::Define()
	{
		BeforeEach([this]()
		{
			CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
			SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
			DefaultSurface = UMaterial::GetDefaultMaterial(MD_Surface);

			TestPackage = CreatePackage(*FString::Printf(TEXT("/Temp/PackedMeshBuilderTests/%s"), *FGuid::NewGuid().ToString()));
			TestPackage->SetFlags(RF_Transient);
			ScratchPackages.Add(TestPackage);
		});

		AfterEach([this]()
		{
			TestPackage = nullptr;
			for (const TWeakObjectPtr<UPackage>& ScratchPackage : ScratchPackages)
			{
				UE::PackedMeshTests::DestroyScratchPackage(ScratchPackage);
			}
			ScratchPackages.Reset();

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		});

		Describe("Bucketing", [this]()
		{
			It("GroupsByMesh", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(SphereMesh, FVector(200.0, 0.0, 0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(400.0, 0.0, 0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches"), 2, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("One cube batch"), 1, CountBatchesUsingMesh(*PackedMesh, CubeMesh));
				ENTITY_TEST_EQUAL(TEXT("One sphere batch"), 1, CountBatchesUsingMesh(*PackedMesh, SphereMesh));
				ENTITY_TEST_EQUAL(TEXT("Three instances total"), 3, PackedMesh->GetNumInstances());
			});

			It("GroupsByResolvedMaterial", [this]()
			{
				UMaterialInterface* OverrideMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
				ENTITY_TEST_NOT_NULL(TEXT("Override material loaded"), OverrideMaterial);
				ENTITY_TEST_TRUE(TEXT("Override differs from the mesh default"), OverrideMaterial != CubeMesh->GetMaterial(0));

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Overridden = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Overridden.MaterialOverrides.Add(OverrideMaterial);
				Input.Instances.Add(Overridden);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches for two material sets"), 2, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Default and override are both unique materials"), 2, PackedMesh->UniqueMaterials.Num());
				ENTITY_TEST_TRUE(TEXT("Unique materials are sorted by path"), PackedMesh->UniqueMaterials[0]->GetPathName() < PackedMesh->UniqueMaterials[1]->GetPathName());
			});

			// An override that happens to equal the mesh's own default resolves to the same material either way, so it
			// merges with the instances that never had an override at all instead of forking off its own batch.
			It("MergesAnOverrideThatEqualsTheMeshDefaultWithTheDefaultBatch", [this]()
			{
				UMaterialInterface* DefaultMaterial = CubeMesh->GetMaterial(0);
				ENTITY_TEST_NOT_NULL(TEXT("Cube has a default material on slot 0"), DefaultMaterial);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance SameAsDefault = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				SameAsDefault.MaterialOverrides.Add(DefaultMaterial);
				Input.Instances.Add(SameAsDefault);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch: the override resolves to the same material as the default"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Both instances share the merged batch"), 2, PackedMesh->Batches[0].GetNumInstances());
				ENTITY_TEST_EQUAL(TEXT("No explicit entry is recorded for the merged slot"), INDEX_NONE, PackedMesh->Batches[0].MaterialSlotToUniqueMaterial[0]);
			});

			It("GroupsByDescriptor", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance NoShadow = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				FSoftISMComponentDescriptor NoShadowDescriptor = FPackedMeshBuildInput::MakeDefaultDescriptor();
				NoShadowDescriptor.bCastShadow = false;
				NoShadow.DescriptorIndex = Input.AddDescriptor(NoShadowDescriptor);
				Input.Instances.Add(NoShadow);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches from the same mesh when only bCastShadow differs"), 2, PackedMesh->Batches.Num());
				ENTITY_TEST_TRUE(TEXT("Both batches use the cube"), PackedMesh->Batches[0].Mesh == CubeMesh && PackedMesh->Batches[1].Mesh == CubeMesh);
				ENTITY_TEST_TRUE(TEXT("Batches disagree on the shadow flag"), PackedMesh->Batches[0].Descriptor.bCastShadow != PackedMesh->Batches[1].Descriptor.bCastShadow);
				ENTITY_TEST_TRUE(TEXT("Batch descriptors compare unequal"), PackedMesh->Batches[0].Descriptor != PackedMesh->Batches[1].Descriptor);
			});

			// A batch is a component-less static draw, so the descriptor fields that only configure an ISM component's class,
			// mobility, selection or light map take no part in what it draws and must not split instances onto separate batches.
			It("MergesInstancesWhoseDescriptorsDifferOnlyInFieldsAStaticBatchIgnores", [this]()
			{
				const FSoftISMComponentDescriptor Defaults;
				// Starts from the default entry the other instance bakes with, so the ignored fields are all that differ.
				FSoftISMComponentDescriptor Variant = FPackedMeshBuildInput::MakeDefaultDescriptor();
				Variant.ComponentClass = UHierarchicalInstancedStaticMeshComponent::StaticClass();
				Variant.Mobility = Defaults.Mobility == EComponentMobility::Movable ? EComponentMobility::Static : EComponentMobility::Movable;
				Variant.bSelectable = !Defaults.bSelectable;
				Variant.bHasPerInstanceHitProxies = !Defaults.bHasPerInstanceHitProxies;
				Variant.LightmapType = Defaults.LightmapType == ELightmapType::ForceSurface ? ELightmapType::ForceVolumetric : ELightmapType::ForceSurface;
				Variant.bOverrideLightMapRes = !Defaults.bOverrideLightMapRes;
				Variant.OverriddenLightMapRes = Defaults.OverriddenLightMapRes + 64;

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Other = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Other.DescriptorIndex = Input.AddDescriptor(Variant);
				Input.Instances.Add(Other);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch for descriptors that differ only in ignored fields"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Both instances share it"), 2, PackedMesh->Batches[0].GetNumInstances());
				ENTITY_TEST_EQUAL(TEXT("The source hash ignores them too"), FPackedMeshBuilder::ComputeSourceHash(Input), PackedMesh->SourceHash);
			});

			It("ResetsTheDescriptorFieldsAStaticBatchIgnores", [this]()
			{
				const FSoftISMComponentDescriptor Defaults;
				FSoftISMComponentDescriptor Variant;
				Variant.ComponentClass = UHierarchicalInstancedStaticMeshComponent::StaticClass();
				Variant.Mobility = Defaults.Mobility == EComponentMobility::Movable ? EComponentMobility::Static : EComponentMobility::Movable;
				Variant.bSelectable = !Defaults.bSelectable;
				Variant.bHasPerInstanceHitProxies = !Defaults.bHasPerInstanceHitProxies;
				Variant.LightmapType = Defaults.LightmapType == ELightmapType::ForceSurface ? ELightmapType::ForceVolumetric : ELightmapType::ForceSurface;
				Variant.bOverrideLightMapRes = !Defaults.bOverrideLightMapRes;
				Variant.OverriddenLightMapRes = Defaults.OverriddenLightMapRes + 64;

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, FVector(0.0));
				Instance.DescriptorIndex = Input.AddDescriptor(Variant);
				Input.Instances.Add(Instance);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FSoftISMComponentDescriptor& Baked = PackedMesh->Batches[0].Descriptor;
				ENTITY_TEST_TRUE(TEXT("The component class is not carried, so it is no cooked dependency"), Baked.ComponentClass == Defaults.ComponentClass);
				ENTITY_TEST_TRUE(TEXT("Mobility is reset"), Baked.Mobility == Defaults.Mobility);
				ENTITY_TEST_TRUE(TEXT("bSelectable is reset"), Baked.bSelectable == Defaults.bSelectable);
				ENTITY_TEST_TRUE(TEXT("bHasPerInstanceHitProxies is reset"), Baked.bHasPerInstanceHitProxies == Defaults.bHasPerInstanceHitProxies);
				ENTITY_TEST_TRUE(TEXT("The light map type is reset"), Baked.LightmapType == Defaults.LightmapType);
				ENTITY_TEST_TRUE(TEXT("The light map resolution override is reset"), Baked.bOverrideLightMapRes == Defaults.bOverrideLightMapRes && Baked.OverriddenLightMapRes == Defaults.OverriddenLightMapRes);
			});

			// Nothing editor-only ships in a packed mesh: a descriptor flagged editor-only describes instances the game never draws.
			It("DropsTheInstancesOfAnEditorOnlyDescriptor", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance EditorOnly = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				FSoftISMComponentDescriptor EditorOnlyDescriptor;
				EditorOnlyDescriptor.bIsEditorOnly = true;
				EditorOnly.DescriptorIndex = Input.AddDescriptor(EditorOnlyDescriptor);
				Input.Instances.Add(EditorOnly);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Only the instance that is not editor-only"), 1, PackedMesh->Batches[0].GetNumInstances());
				ENTITY_TEST_TRUE(TEXT("It is the one at the origin"), PackedMesh->Batches[0].GetInstanceTransform(0).GetLocation().IsNearlyZero());
			});

			It("ChangesTheSourceHashWhenADescriptorBecomesEditorOnly", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				const uint64 HashBefore = FPackedMeshBuilder::ComputeSourceHash(Input);

				Input.DescriptorTable[0].bIsEditorOnly = true;
				ENTITY_TEST_NOT_EQUAL(TEXT("The bake is stale once its input flips to editor-only"), HashBefore, FPackedMeshBuilder::ComputeSourceHash(Input));
			});

			It("ResetsDescriptorSoftReferencesAndResolvesOverlayMaterial", [this]()
			{
				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, FVector(0.0));
				FSoftISMComponentDescriptor Descriptor;
				// The descriptor's own mesh reference is ignored; the batch mesh comes from FInstance::Mesh.
				Descriptor.StaticMesh = SphereMesh;
				Descriptor.OverlayMaterial = DefaultSurface;
				Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
				Input.Instances.Add(Instance);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("Batch mesh is the instance mesh"), PackedMesh->Batches[0].Mesh == CubeMesh);
				ENTITY_TEST_TRUE(TEXT("Descriptor mesh reference reset"), PackedMesh->Batches[0].Descriptor.StaticMesh.IsNull());
				ENTITY_TEST_TRUE(TEXT("Descriptor overlay reference reset"), PackedMesh->Batches[0].Descriptor.OverlayMaterial.IsNull());
				ENTITY_TEST_TRUE(TEXT("Overlay material resolved into a hard reference"), PackedMesh->Batches[0].OverlayMaterial == DefaultSurface);
				ENTITY_TEST_TRUE(TEXT("Descriptor hash computed"), PackedMesh->Batches[0].Descriptor.Hash != 0);
			});

			// A producer bug that mis-indexes (e.g. reuses an index from a different FPackedMeshBuildInput) falls back
			// to the default descriptor rather than crashing the bake, but must still surface once so it can be caught.
			It("WarnsOnceWhenDescriptorIndicesAreOutOfRange", [this]()
			{
				AddExpectedMessage(TEXT("out-of-range DescriptorIndex"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance TooHigh = MakeInstance(CubeMesh, FVector(0.0));
				TooHigh.DescriptorIndex = 5;
				FPackedMeshBuildInput::FInstance Negative = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Negative.DescriptorIndex = -1;
				Input.Instances.Add(TooHigh);
				Input.Instances.Add(Negative);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh still built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Both instances fall back to the default descriptor and share one batch"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Both offending instances landed in the merged batch"), 2, PackedMesh->Batches[0].GetNumInstances());
			});

			It("GroupsByCustomDataStrideAndKeepsStride", [this]()
			{
				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance TwoFloats = MakeInstance(CubeMesh, FVector(0.0));
				TwoFloats.CustomData = { 1.0f, 2.0f };
				FPackedMeshBuildInput::FInstance TwoFloatsAgain = MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0));
				TwoFloatsAgain.CustomData = { 3.0f, 4.0f };
				FPackedMeshBuildInput::FInstance NoFloats = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Input.Instances.Add(TwoFloats);
				Input.Instances.Add(TwoFloatsAgain);
				Input.Instances.Add(NoFloats);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches for two strides"), 2, PackedMesh->Batches.Num());
				for (const FPackedMeshBatch& Batch : PackedMesh->Batches)
				{
					ENTITY_TEST_EQUAL(TEXT("Custom data length matches stride"), Batch.GetNumInstances() * Batch.NumCustomDataFloats, Batch.PerInstanceCustomData.Num());
				}

				const FPackedMeshBatch* TwoFloatBatch = PackedMesh->Batches.FindByPredicate([](const FPackedMeshBatch& Batch)
				{
					return Batch.NumCustomDataFloats == 2;
				});
				const FPackedMeshBatch* NoFloatBatch = PackedMesh->Batches.FindByPredicate([](const FPackedMeshBatch& Batch)
				{
					return Batch.NumCustomDataFloats == 0;
				});
				ENTITY_TEST_NOT_NULL(TEXT("One batch keeps the two-float stride"), TwoFloatBatch);
				ENTITY_TEST_NOT_NULL(TEXT("One batch keeps the empty stride"), NoFloatBatch);
				ENTITY_TEST_EQUAL(TEXT("Both two-float instances share their batch"), 2, TwoFloatBatch->GetNumInstances());
				ENTITY_TEST_EQUAL(TEXT("The instance without custom data has its own batch"), 1, NoFloatBatch->GetNumInstances());
				for (int32 InstanceIndex = 0; InstanceIndex < TwoFloatBatch->GetNumInstances(); ++InstanceIndex)
				{
					// The instance at x = 0 carries { 1, 2 } and the one at x = 100 carries { 3, 4 }.
					const float ExpectedFirstFloat = TwoFloatBatch->GetInstanceTransform(InstanceIndex).GetLocation().X < 50.0 ? 1.0f : 3.0f;
					ENTITY_TEST_EQUAL(TEXT("First custom data float stays with its instance"), ExpectedFirstFloat, TwoFloatBatch->PerInstanceCustomData[InstanceIndex * 2]);
					ENTITY_TEST_EQUAL(TEXT("Second custom data float stays with its instance"), ExpectedFirstFloat + 1.0f, TwoFloatBatch->PerInstanceCustomData[InstanceIndex * 2 + 1]);
				}
			});

			It("ReturnsNullWhenNoInstanceHasAMesh", [this]()
			{
				AddExpectedMessage(TEXT("no instance has a valid mesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(nullptr, FVector(0.0)));
				ENTITY_TEST_NULL(TEXT("No packed mesh"), FPackedMeshBuilder::Build(Input, TestPackage));
			});
		});

		Describe("Determinism", [this]()
		{
			It("ProducesTheSameBatchOrderAndSourceHashTwice", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0)));
				Input.Instances.Add(MakeInstance(SphereMesh, FVector(200.0, 0.0, 0.0)));

				UPackedMesh* First = FPackedMeshBuilder::Build(Input, TestPackage);
				UPackedMesh* Second = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("First built"), First);
				ENTITY_TEST_NOT_NULL(TEXT("Second built"), Second);
				ENTITY_TEST_EQUAL(TEXT("Same batch count"), First->Batches.Num(), Second->Batches.Num());
				for (int32 Index = 0; Index < First->Batches.Num(); ++Index)
				{
					ENTITY_TEST_TRUE(TEXT("Same mesh at the same batch index"), First->Batches[Index].Mesh == Second->Batches[Index].Mesh);
				}
				ENTITY_TEST_TRUE(TEXT("Cube batch sorts before Sphere batch by path"), First->Batches[0].Mesh == CubeMesh);
				ENTITY_TEST_EQUAL(TEXT("Same source hash"), First->SourceHash, Second->SourceHash);
				ENTITY_TEST_TRUE(TEXT("Different build ids"), First->BuildId != Second->BuildId);
				ENTITY_TEST_EQUAL(TEXT("ComputeSourceHash matches the stored hash"), First->SourceHash, FPackedMeshBuilder::ComputeSourceHash(Input));
			});

			It("OrdersBatchesThatDifferOnlyByRuntimeVirtualTexture", [this]()
			{
				UPackage* TexturePackage = CreateScratchPackage(TEXT("RuntimeVirtualTextures"));
				URuntimeVirtualTexture* RuntimeVirtualTexture = NewObject<URuntimeVirtualTexture>(TexturePackage, FName("PackedMeshTestRvt"), RF_Public | RF_Standalone);
				ENTITY_TEST_NOT_NULL(TEXT("Runtime virtual texture created"), RuntimeVirtualTexture);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance WithTexture = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				FSoftISMComponentDescriptor WithTextureDescriptor = FPackedMeshBuildInput::MakeDefaultDescriptor();
				WithTextureDescriptor.RuntimeVirtualTextures.Add(RuntimeVirtualTexture);
				WithTexture.DescriptorIndex = Input.AddDescriptor(WithTextureDescriptor);
				Input.Instances.Add(WithTexture);

				UPackedMesh* First = FPackedMeshBuilder::Build(Input, TestPackage);
				UPackedMesh* Second = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("First built"), First);
				ENTITY_TEST_NOT_NULL(TEXT("Second built"), Second);
				ENTITY_TEST_EQUAL(TEXT("Two batches for two texture sets"), 2, First->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("No textures on the first batch"), 0, First->Batches[0].RuntimeVirtualTextures.Num());
				ENTITY_TEST_EQUAL(TEXT("One texture on the second batch"), 1, First->Batches[1].RuntimeVirtualTextures.Num());
				ENTITY_TEST_TRUE(TEXT("Texture resolved into a hard reference"), First->Batches[1].RuntimeVirtualTextures[0] == RuntimeVirtualTexture);
				ENTITY_TEST_EQUAL(TEXT("Same batch count twice"), First->Batches.Num(), Second->Batches.Num());
				for (int32 Index = 0; Index < First->Batches.Num(); ++Index)
				{
					ENTITY_TEST_EQUAL(TEXT("Same texture count at the same batch index"), First->Batches[Index].RuntimeVirtualTextures.Num(), Second->Batches[Index].RuntimeVirtualTextures.Num());
					ENTITY_TEST_EQUAL(TEXT("Same derived seed at the same batch index"), First->Batches[Index].RandomSeed, Second->Batches[Index].RandomSeed);
				}
			});

			It("ChangesTheSourceHashWhenAnInstanceMoves", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				const uint64 Before = FPackedMeshBuilder::ComputeSourceHash(Input);
				Input.Instances[0].Transform.SetLocation(FVector(1.0, 0.0, 0.0));
				ENTITY_TEST_NOT_EQUAL(TEXT("Hash follows the input"), Before, FPackedMeshBuilder::ComputeSourceHash(Input));
			});

			// The seed is derived from the batch's own content rather than its position in the sorted batch list: an
			// unrelated mesh added elsewhere in the input can shift a batch to a different index without being allowed
			// to change the ids that batch's own instances already baked with.
			It("KeepsABatchsRandomSeedWhenAnEarlierSortingBatchIsAdded", [this]()
			{
				FPackedMeshBuildInput SphereOnlyInput;
				SphereOnlyInput.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				SphereOnlyInput.Instances.Add(MakeInstance(SphereMesh, FVector(100.0, 0.0, 0.0)));

				UPackedMesh* SphereOnlyPackedMesh = FPackedMeshBuilder::Build(SphereOnlyInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Sphere-only packed mesh built"), SphereOnlyPackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, SphereOnlyPackedMesh->Batches.Num());
				const int32 SphereSeedAlone = SphereOnlyPackedMesh->Batches[0].RandomSeed;

				FPackedMeshBuildInput WithCubeInput;
				WithCubeInput.Instances.Add(MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0)));
				WithCubeInput.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				WithCubeInput.Instances.Add(MakeInstance(SphereMesh, FVector(100.0, 0.0, 0.0)));

				UPackedMesh* WithCubePackedMesh = FPackedMeshBuilder::Build(WithCubeInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh with an added cube built"), WithCubePackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches"), 2, WithCubePackedMesh->Batches.Num());
				// Cube sorts before Sphere by path, so the sphere batch moves from index 0 to index 1.
				ENTITY_TEST_TRUE(TEXT("Cube batch now sorts first"), WithCubePackedMesh->Batches[0].Mesh == CubeMesh);
				ENTITY_TEST_EQUAL(TEXT("Sphere batch's random seed is unchanged by the shift in its batch index"), SphereSeedAlone, WithCubePackedMesh->Batches[1].RandomSeed);
			});

			// MaxRecommendedExtent only controls a post-build warning; it must not force a rebuild on its own.
			It("ExcludesMaxRecommendedExtentFromTheSourceHash", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));

				Input.Settings.MaxRecommendedExtent = 0.0;
				const uint64 HashWithNoExtentLimit = FPackedMeshBuilder::ComputeSourceHash(Input);
				Input.Settings.MaxRecommendedExtent = 500.0;
				const uint64 HashWithExtentLimit = FPackedMeshBuilder::ComputeSourceHash(Input);
				ENTITY_TEST_EQUAL(TEXT("Changing only the warning threshold leaves the source hash unchanged"), HashWithNoExtentLimit, HashWithExtentLimit);
			});

			// Producers are free to share one table entry between instances with the same descriptor or to add one per
			// instance; how they lay out the table must change neither the bake nor the hash that decides staleness.
			It("IgnoresHowTheDescriptorTableIsSharedBetweenInstances", [this]()
			{
				FSoftISMComponentDescriptor Values[2];
				Values[1].bCastShadow = false;

				FPackedMeshBuildInput SharedInput;
				const int32 SharedIndices[2] = { SharedInput.AddDescriptor(Values[0]), SharedInput.AddDescriptor(Values[1]) };
				FPackedMeshBuildInput PerInstanceInput;
				for (int32 Index = 0; Index < 4; ++Index)
				{
					FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, FVector(200.0 * Index, 0.0, 0.0));
					Instance.DescriptorIndex = SharedIndices[Index % 2];
					SharedInput.Instances.Add(Instance);
					Instance.DescriptorIndex = PerInstanceInput.AddDescriptor(Values[Index % 2]);
					PerInstanceInput.Instances.Add(Instance);
				}
				ENTITY_TEST_EQUAL(TEXT("The per-instance table holds one entry per instance past the default"), 5, PerInstanceInput.DescriptorTable.Num());

				const UPackedMesh* Shared = FPackedMeshBuilder::Build(SharedInput, TestPackage);
				const UPackedMesh* PerInstance = FPackedMeshBuilder::Build(PerInstanceInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Shared-table packed mesh built"), Shared);
				ENTITY_TEST_NOT_NULL(TEXT("Per-instance-table packed mesh built"), PerInstance);
				ENTITY_TEST_EQUAL(TEXT("Same source hash"), Shared->SourceHash, PerInstance->SourceHash);
				ENTITY_TEST_EQUAL(TEXT("ComputeSourceHash agrees"), FPackedMeshBuilder::ComputeSourceHash(SharedInput), FPackedMeshBuilder::ComputeSourceHash(PerInstanceInput));
				ENTITY_TEST_EQUAL(TEXT("Two batches, one per descriptor value"), 2, PerInstance->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Same batches"), Shared->Batches.Num(), PerInstance->Batches.Num());
				for (int32 BatchIndex = 0; BatchIndex < Shared->Batches.Num(); ++BatchIndex)
				{
					ENTITY_TEST_TRUE(TEXT("Same batch descriptor"), Shared->Batches[BatchIndex].Descriptor == PerInstance->Batches[BatchIndex].Descriptor);
					ENTITY_TEST_EQUAL(TEXT("Same batch instance count"), Shared->Batches[BatchIndex].GetNumInstances(), PerInstance->Batches[BatchIndex].GetNumInstances());
				}
			});

			// The baked order only affects render cache locality and is never read back at runtime, so it must not
			// depend on whatever r.SceneCulling.MinCellSize happens to be set to when the bake runs.
			It("KeepsInstanceOrderIndependentOfTheLiveSpatialHashCellSizeCvar", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Settings.bSortForLocality = true;
				// Scrambled positions spread far enough apart that a small cell size sorts them very differently
				// from a coarse one, so a builder that read the live cvar would disagree with itself between runs.
				const double Positions[] = { 900.0, 100.0, 500.0, 300.0, 700.0, 0.0, 800.0, 200.0 };
				for (double X : Positions)
				{
					Input.Instances.Add(MakeInstance(CubeMesh, FVector(X, 0.0, 0.0)));
				}

				UPackedMesh* DefaultPackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built at the live cvar's default value"), DefaultPackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, DefaultPackedMesh->Batches.Num());

				// Set at temporary priority, above code, so the override always takes effect even if a scalability group,
				// device profile, ini or code already holds this cvar at a lower tier; the builder never reads the cvar, so
				// the test only needs the live GetFloat() value to change.
				IConsoleVariable* CellSizeCvar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SceneCulling.MinCellSize"));
				ENTITY_TEST_NOT_NULL(TEXT("r.SceneCulling.MinCellSize exists"), CellSizeCvar);
				const float SavedCellSize = CellSizeCvar->GetFloat();
				const EConsoleVariableFlags SavedCellSizeSetBy = static_cast<EConsoleVariableFlags>(CellSizeCvar->GetFlags() & ECVF_SetByMask);
				UPackedMesh* OverriddenPackedMesh = nullptr;
				float OverriddenCellSize = 0.0f;
				{
					// Leaving the scope unsets the temporary tier, so value and priority fall back through the variable's
					// history instead of staying pinned above any later ini or scalability write for the rest of the session.
					const FScopedCVar<float> CellSizeOverride(TEXT("r.SceneCulling.MinCellSize"), 8.0f);
					OverriddenCellSize = CellSizeCvar->GetFloat();
					OverriddenPackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				}
				ENTITY_TEST_EQUAL(TEXT("The override took effect, so the second build ran under a different live cell size"), 8.0f, OverriddenCellSize);
				ENTITY_TEST_TRUE(TEXT("The cvar is back at its original value and priority"), CellSizeCvar->GetFloat() == SavedCellSize && static_cast<EConsoleVariableFlags>(CellSizeCvar->GetFlags() & ECVF_SetByMask) == SavedCellSizeSetBy);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built with the cvar overridden"), OverriddenPackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, OverriddenPackedMesh->Batches.Num());

				ENTITY_TEST_EQUAL(TEXT("Same instance count either way"), DefaultPackedMesh->Batches[0].GetNumInstances(), OverriddenPackedMesh->Batches[0].GetNumInstances());
				for (int32 Index = 0; Index < DefaultPackedMesh->Batches[0].GetNumInstances(); ++Index)
				{
					const double DefaultX = DefaultPackedMesh->Batches[0].GetInstanceTransform(Index).GetLocation().X;
					const double OverriddenX = OverriddenPackedMesh->Batches[0].GetInstanceTransform(Index).GetLocation().X;
					ENTITY_TEST_TRUE(TEXT("Baked order does not depend on the live cvar value at build time"), FMath::IsNearlyEqual(DefaultX, OverriddenX, 0.01));
				}
			});

			// A batch's seed is derived from its own content (mesh, materials, descriptor, and so on), so two batches
			// that share a mesh but differ in one aspect of that content must not collide on the same seed.
			It("GivesDistinctBatchesDistinctRandomSeeds", [this]()
			{
				UMaterialInterface* OverrideMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
				ENTITY_TEST_NOT_NULL(TEXT("Override material loaded"), OverrideMaterial);
				ENTITY_TEST_TRUE(TEXT("Override differs from the mesh default"), OverrideMaterial != CubeMesh->GetMaterial(0));

				FPackedMeshBuildInput MaterialInput;
				MaterialInput.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Overridden = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Overridden.MaterialOverrides.Add(OverrideMaterial);
				MaterialInput.Instances.Add(Overridden);

				UPackedMesh* MaterialPackedMesh = FPackedMeshBuilder::Build(MaterialInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), MaterialPackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches for two material sets"), 2, MaterialPackedMesh->Batches.Num());
				ENTITY_TEST_NOT_EQUAL(TEXT("Batches that differ only by material override get distinct seeds"), MaterialPackedMesh->Batches[0].RandomSeed, MaterialPackedMesh->Batches[1].RandomSeed);

				FPackedMeshBuildInput DescriptorInput;
				DescriptorInput.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance NoShadow = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				FSoftISMComponentDescriptor NoShadowDescriptor;
				NoShadowDescriptor.bCastShadow = false;
				NoShadow.DescriptorIndex = DescriptorInput.AddDescriptor(NoShadowDescriptor);
				DescriptorInput.Instances.Add(NoShadow);

				UPackedMesh* DescriptorPackedMesh = FPackedMeshBuilder::Build(DescriptorInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), DescriptorPackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches for two descriptors"), 2, DescriptorPackedMesh->Batches.Num());
				ENTITY_TEST_NOT_EQUAL(TEXT("Batches that differ only by descriptor get distinct seeds"), DescriptorPackedMesh->Batches[0].RandomSeed, DescriptorPackedMesh->Batches[1].RandomSeed);
			});
		});

		Describe("Precision", [this]()
		{
			It("CompressesWhenEveryInstanceRoundTrips", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(123.456, -78.9, 10.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_TRUE(TEXT("Compressed"), PackedMesh->Batches[0].TransformPrecision == EPackedMeshTransformPrecision::Compressed);
				ENTITY_TEST_EQUAL(TEXT("Compressed array populated"), 2, PackedMesh->Batches[0].CompressedTransforms.Num());
				ENTITY_TEST_EQUAL(TEXT("Full array empty"), 0, PackedMesh->Batches[0].FullTransforms.Num());
			});

			It("FallsBackToFullWhenOneInstanceFailsTheRoundTrip", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				// Float spacing at 1.2e8 is 8 cm, far beyond the 0.05 cm position epsilon.
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(123456789.123, 0.0, 0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("Full precision"), PackedMesh->Batches[0].TransformPrecision == EPackedMeshTransformPrecision::Full);
				ENTITY_TEST_EQUAL(TEXT("Full array populated"), 2, PackedMesh->Batches[0].FullTransforms.Num());
				ENTITY_TEST_EQUAL(TEXT("Compressed array empty"), 0, PackedMesh->Batches[0].CompressedTransforms.Num());
			});
		});

		Describe("UniqueMaterials", [this]()
		{
			It("IncludesMeshDefaultsAndLeavesDefaultSlotsUnmapped", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Cube default material is unique material 0"), 1, PackedMesh->UniqueMaterials.Num());
				ENTITY_TEST_TRUE(TEXT("Default material recorded"), PackedMesh->UniqueMaterials[0] == CubeMesh->GetMaterial(0));
				ENTITY_TEST_EQUAL(TEXT("One slot mapping per mesh slot"), CubeMesh->GetStaticMaterials().Num(), PackedMesh->Batches[0].MaterialSlotToUniqueMaterial.Num());
				ENTITY_TEST_EQUAL(TEXT("A slot on its mesh default is not recorded as an override"), INDEX_NONE, PackedMesh->Batches[0].MaterialSlotToUniqueMaterial[0]);
				ENTITY_TEST_TRUE(TEXT("The slot name is recorded next to the mapping"), PackedMesh->Batches[0].MaterialSlotNames.Num() == 1 && PackedMesh->Batches[0].MaterialSlotNames[0] == CubeMesh->GetStaticMaterials()[0].MaterialSlotName);
				ENTITY_TEST_EQUAL(TEXT("Slot name is the material asset name"), FName(*CubeMesh->GetMaterial(0)->GetName()), PackedMesh->UniqueMaterialSlotNames[0]);
			});

			It("DisambiguatesSlotNamesWithANumericSuffix", [this]()
			{
				UPackage* PackageA = CreateScratchPackage(TEXT("A"));
				UPackage* PackageB = CreateScratchPackage(TEXT("B"));
				UMaterialInstanceDynamic* BarkA = UMaterialInstanceDynamic::Create(DefaultSurface, PackageA, FName("Bark"));
				UMaterialInstanceDynamic* BarkB = UMaterialInstanceDynamic::Create(DefaultSurface, PackageB, FName("Bark"));

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance First = MakeInstance(CubeMesh, FVector(0.0));
				First.MaterialOverrides.Add(BarkA);
				FPackedMeshBuildInput::FInstance Second = MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0));
				Second.MaterialOverrides.Add(BarkB);
				Input.Instances.Add(First);
				Input.Instances.Add(Second);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two unique materials"), 2, PackedMesh->UniqueMaterials.Num());
				ENTITY_TEST_EQUAL(TEXT("First keeps the plain name"), FName("Bark"), PackedMesh->UniqueMaterialSlotNames[0]);
				ENTITY_TEST_EQUAL(TEXT("Second gets a suffix"), FName("Bark_1"), PackedMesh->UniqueMaterialSlotNames[1]);
			});

			It("DropsATransientOverrideFromAPackedMeshThatWillBeSaved", [this]()
			{
				// The runtime instance a Verse material renders through is transient, so a save would write it as null.
				AddExpectedMessage(TEXT("is transient and cannot be saved"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				// This package must stay non-transient: it stands in for a real destination the packed mesh will be saved
				// into, which is exactly what makes the override below (explicitly marked transient) droppable.
				UPackage* Package = CreateScratchPackage(TEXT("TransientOverride"), RF_NoFlags);
				UMaterialInstanceDynamic* TransientOverride = UMaterialInstanceDynamic::Create(DefaultSurface, TestPackage);
				TransientOverride->SetFlags(RF_Transient);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Overridden = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Overridden.MaterialOverrides.Add(TransientOverride);
				Input.Instances.Add(Overridden);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, Package);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_FALSE(TEXT("The transient material is not referenced"), PackedMesh->UniqueMaterials.Contains(TransientOverride));
				ENTITY_TEST_EQUAL(TEXT("The dropped override merges with the instance on the mesh default"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("No explicit override is recorded for the slot"), INDEX_NONE, PackedMesh->Batches[0].MaterialSlotToUniqueMaterial[0]);
			});

			It("RewritesAssetNamesThatAreNotUsableVerseIdentifiers", [this]()
			{
				UPackage* PackageA = CreateScratchPackage(TEXT("IdentifierA"));
				UPackage* PackageB = CreateScratchPackage(TEXT("IdentifierB"));
				UMaterialInstanceDynamic* Hyphenated = UMaterialInstanceDynamic::Create(DefaultSurface, PackageA, FName("Bark-01"));
				UMaterialInstanceDynamic* Reserved = UMaterialInstanceDynamic::Create(DefaultSurface, PackageB, FName("Visible"));

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance First = MakeInstance(CubeMesh, FVector(0.0));
				First.MaterialOverrides.Add(Hyphenated);
				FPackedMeshBuildInput::FInstance Second = MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0));
				Second.MaterialOverrides.Add(Reserved);
				Input.Instances.Add(First);
				Input.Instances.Add(Second);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("The hyphenated name is rewritten"), PackedMesh->UniqueMaterialSlotNames.Contains(FName("Bark_01")));
				ENTITY_TEST_TRUE(TEXT("The reserved name is rewritten"), PackedMesh->UniqueMaterialSlotNames.Contains(FName("Visible_Material")));
				ENTITY_TEST_FALSE(TEXT("The reserved name is not used as is"), PackedMesh->UniqueMaterialSlotNames.Contains(FName("Visible")));
			});

			It("WarnsWhenATransientOverlayAndRuntimeVirtualTextureWillBeLostOnSave", [this]()
			{
				AddExpectedMessage(TEXT("overlay material"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				AddExpectedMessage(TEXT("runtime virtual texture"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				UPackage* Package = CreateScratchPackage(TEXT("TransientReferences"), RF_NoFlags);
				UMaterialInstanceDynamic* TransientOverlay = UMaterialInstanceDynamic::Create(DefaultSurface, TestPackage);
				TransientOverlay->SetFlags(RF_Transient);
				URuntimeVirtualTexture* TransientTexture = NewObject<URuntimeVirtualTexture>(TestPackage, FName("TransientRvt"), RF_Transient);

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, FVector(0.0));
				FSoftISMComponentDescriptor Descriptor;
				Descriptor.OverlayMaterial = TransientOverlay;
				Descriptor.RuntimeVirtualTextures.Add(TransientTexture);
				Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
				Input.Instances.Add(Instance);

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, Package);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("The overlay is still baked"), PackedMesh->Batches[0].OverlayMaterial == TransientOverlay);
				ENTITY_TEST_EQUAL(TEXT("The texture is still baked"), 1, PackedMesh->Batches[0].RuntimeVirtualTextures.Num());
			});

			It("DoesNotWarnAboutTransientOverlaysInAPackedMeshThatIsNeverSaved", [this]()
			{
				UMaterialInstanceDynamic* TransientOverlay = UMaterialInstanceDynamic::Create(DefaultSurface, TestPackage);
				TransientOverlay->SetFlags(RF_Transient);

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, FVector(0.0));
				FSoftISMComponentDescriptor Descriptor;
				Descriptor.OverlayMaterial = TransientOverlay;
				Instance.DescriptorIndex = Input.AddDescriptor(Descriptor);
				Input.Instances.Add(Instance);

				int32 WarningCount = 0;
				{
					UE::PackedMeshTests::FScopedLogFragmentCounter Counter(TEXT("will be null after the packed mesh is saved"));
					UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
					ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
					WarningCount = Counter.GetCount();
				}
				ENTITY_TEST_EQUAL(TEXT("Nothing warned"), 0, WarningCount);
			});

			It("KeepsATransientOverrideInAPackedMeshThatIsNeverSaved", [this]()
			{
				UMaterialInstanceDynamic* TransientOverride = UMaterialInstanceDynamic::Create(DefaultSurface, TestPackage);
				TransientOverride->SetFlags(RF_Transient);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Overridden = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Overridden.MaterialOverrides.Add(TransientOverride);
				Input.Instances.Add(Overridden);

				UPackedMesh* PackedMesh = nullptr;
				int32 WarningCount = 0;
				{
					UE::PackedMeshTests::FScopedLogFragmentCounter Counter(TEXT("is transient and cannot be saved"));
					PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
					WarningCount = Counter.GetCount();
				}
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("The transient material is kept"), PackedMesh->UniqueMaterials.Contains(TransientOverride));
				ENTITY_TEST_EQUAL(TEXT("The override keeps its own batch"), 2, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Nothing warned about the transient material"), 0, WarningCount);
			});

			It("KeepsATransientOverrideInAPackedMeshBuiltInAGameWorld", [this]()
			{
				static int32 WorldCounter = 0;
				UPackage* WorldPackage = CreatePackage(*FString::Printf(TEXT("/Temp/PackedMeshBuilderTests/GameWorld%d"), WorldCounter++));
				WorldPackage->MarkAsFullyLoaded();
				UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("PackedMeshBuilderGameWorld"), WorldPackage, /*bAddToRoot*/ false);
				// DestroyWorld warns for every actor it destroys in a world no world context holds.
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				ON_SCOPE_EXIT
				{
					World->DestroyWorld(false);
					GEngine->DestroyWorldContext(World);
				};
				UObject* Outer = WorldPackage;
				ENTITY_TEST_FALSE(TEXT("Nothing in the outer chain is transient"), Outer->HasAnyFlags(RF_Transient) || World->HasAnyFlags(RF_Transient) || WorldPackage->HasAnyFlags(RF_Transient));

				UMaterialInstanceDynamic* TransientOverride = UMaterialInstanceDynamic::Create(DefaultSurface, TestPackage);
				TransientOverride->SetFlags(RF_Transient);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				FPackedMeshBuildInput::FInstance Overridden = MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0));
				Overridden.MaterialOverrides.Add(TransientOverride);
				Input.Instances.Add(Overridden);

				UPackedMesh* PackedMesh = nullptr;
				int32 WarningCount = 0;
				{
					UE::PackedMeshTests::FScopedLogFragmentCounter Counter(TEXT("is transient and cannot be saved"));
					PackedMesh = FPackedMeshBuilder::Build(Input, Outer);
					WarningCount = Counter.GetCount();
				}
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_TRUE(TEXT("The transient material is kept"), PackedMesh->UniqueMaterials.Contains(TransientOverride));
				ENTITY_TEST_EQUAL(TEXT("The override keeps its own batch"), 2, PackedMesh->Batches.Num());
				ENTITY_TEST_EQUAL(TEXT("Nothing warned about the transient material"), 0, WarningCount);
			});
		});

		Describe("RefreshFromParts", [this]()
		{
			// A batch whose part failed to load resolves to a null mesh, and a force-deleted material asset resolves
			// to a null entry in the old unique-material list; either can happen on its own, but both can also happen
			// together on the same batch. Carrying the null into the rebuilt unique material set would silently
			// corrupt the packed mesh with a dangling entry (and a slot name generated for it), rather than crash.
			It("RemapsToNoOverrideWhenABatchsMeshIsNullAndItsRecordedUniqueMaterialWasDeleted", [this]()
			{
				UStaticMesh* PrivateSphereMesh = DuplicateObject<UStaticMesh>(SphereMesh, TestPackage, FName("RefreshFromPartsSphere"));
				ENTITY_TEST_NOT_NULL(TEXT("Private sphere mesh duplicated"), PrivateSphereMesh);

				UPackage* OverridePackage = CreateScratchPackage(TEXT("RefreshFromPartsOverride"));
				UMaterialInstanceDynamic* OverrideMaterial = UMaterialInstanceDynamic::Create(DefaultSurface, OverridePackage, FName("Override"));

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance InstanceA = MakeInstance(CubeMesh, FVector(0.0));
				InstanceA.MaterialOverrides.Add(OverrideMaterial);
				Input.Instances.Add(InstanceA);
				Input.Instances.Add(MakeInstance(PrivateSphereMesh, FVector(500.0, 0.0, 0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Two batches"), 2, PackedMesh->Batches.Num());

				const int32 BatchA = PackedMesh->Batches[0].Mesh == CubeMesh ? 0 : 1;
				const int32 BatchB = 1 - BatchA;
				const int32 OverrideIndex = PackedMesh->UniqueMaterials.IndexOfByKey(OverrideMaterial);
				ENTITY_TEST_TRUE(TEXT("A's override baked to a unique index on slot 0"), OverrideIndex != INDEX_NONE && PackedMesh->Batches[BatchA].MaterialSlotToUniqueMaterial[0] == OverrideIndex);

				// A deleted part resolves to null on load; nulling the hard reference reproduces that state in memory.
				PackedMesh->Batches[BatchA].Mesh = nullptr;
				// A force-deleted material asset resolves to null the same way.
				PackedMesh->UniqueMaterials[OverrideIndex] = nullptr;
				// B's part changes too, so the unique material set is genuinely rebuilt rather than just carried over.
				UMaterialInstanceDynamic* NewSphereDefault = UMaterialInstanceDynamic::Create(DefaultSurface, OverridePackage, FName("NewSphereDefault"));
				ReassignSlotMaterial(PrivateSphereMesh, 0, NewSphereDefault);

				ENTITY_TEST_TRUE(TEXT("Refresh reports work done"), FPackedMeshBuilder::RefreshFromParts(*PackedMesh));

				ENTITY_TEST_FALSE(TEXT("No null entry persists in the rebuilt unique material list"), PackedMesh->UniqueMaterials.Contains(nullptr));
				ENTITY_TEST_EQUAL(TEXT("Only B's live default remains unique; the deleted material is dropped rather than carried over"), 1, PackedMesh->UniqueMaterials.Num());
				ENTITY_TEST_EQUAL(TEXT("A's slot with the deleted material remaps to no override"), INDEX_NONE, PackedMesh->Batches[BatchA].MaterialSlotToUniqueMaterial[0]);
				const int32 NewSphereDefaultIndex = PackedMesh->UniqueMaterials.IndexOfByKey(NewSphereDefault);
				ENTITY_TEST_TRUE(TEXT("B's new live default is tracked and B still has no override recorded"), NewSphereDefaultIndex != INDEX_NONE && PackedMesh->Batches[BatchB].MaterialSlotToUniqueMaterial[0] == INDEX_NONE);
			});
		});

		Describe("RebuildInPlace", [this]()
		{
			It("BuildRefusesANameAlreadyInUseAndLeavesItsObjectUntouched", [this]()
			{
				AddExpectedMessage(TEXT("use RebuildInPlace to replace the content of an existing packed mesh"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

				const FName Name(*FString::Printf(TEXT("PM_NameInUse_%s"), *FGuid::NewGuid().ToString()));
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0)));
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage, Name);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FGuid BuildId = PackedMesh->BuildId;

				FPackedMeshBuildInput OtherInput;
				OtherInput.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				ENTITY_TEST_NULL(TEXT("No new object is built over the name"), FPackedMeshBuilder::Build(OtherInput, TestPackage, Name));
				ENTITY_TEST_EQUAL(TEXT("The existing packed mesh keeps its instances"), 2, PackedMesh->GetNumInstances());
				ENTITY_TEST_TRUE(TEXT("The existing packed mesh keeps its bake"), PackedMesh->BuildId == BuildId);
			});

			It("KeepsTheObjectAndReplacesItsContentWithTheNewBake", [this]()
			{
				// Not TestPackage: it is RF_Transient, which MarkPackageDirty always no-ops for, and the dirty
				// assertion below needs RebuildInPlace's own MarkPackageDirty call to actually take effect.
				UPackage* RebuildPackage = CreateScratchPackage(TEXT("Rebuild"), EObjectFlags(0));

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0)));
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, RebuildPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FGuid OldBuildId = PackedMesh->BuildId;
				ENTITY_TEST_TRUE(TEXT("Built with the standalone asset flags"), PackedMesh->HasAllFlags(RF_Public | RF_Standalone | RF_Transactional));

				FPackedMeshBuildInput NewInput;
				NewInput.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				const UPackedMesh* Reference = FPackedMeshBuilder::Build(NewInput, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Reference bake built"), Reference);

				int32 NumBroadcasts = 0;
				const FDelegateHandle Handle = PackedMesh->GetOnRefreshedDelegate().AddLambda([&NumBroadcasts](UPackedMesh&, TConstArrayView<FName>)
				{
					++NumBroadcasts;
				});
				ON_SCOPE_EXIT
				{
					PackedMesh->GetOnRefreshedDelegate().Remove(Handle);
				};

				// Cleared so the dirty assertion below exercises RebuildInPlace's own MarkPackageDirty rather than
				// whatever the fixture's package already carried.
				PackedMesh->GetPackage()->SetDirtyFlag(false);

				ENTITY_TEST_TRUE(TEXT("Rebuild reports success"), FPackedMeshBuilder::RebuildInPlace(NewInput, *PackedMesh));
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, PackedMesh->Batches.Num());
				ENTITY_TEST_TRUE(TEXT("The batch holds the new mesh"), PackedMesh->Batches[0].Mesh == SphereMesh);
				ENTITY_TEST_EQUAL(TEXT("One instance"), 1, PackedMesh->GetNumInstances());
				ENTITY_TEST_TRUE(TEXT("Unique materials match a fresh bake of the same input"), PackedMesh->UniqueMaterials == Reference->UniqueMaterials && PackedMesh->UniqueMaterialSlotNames == Reference->UniqueMaterialSlotNames);
				ENTITY_TEST_TRUE(TEXT("Bounds match a fresh bake of the same input"), PackedMesh->LocalBounds.Equals(Reference->LocalBounds));
				ENTITY_TEST_EQUAL(TEXT("Source hash matches a fresh bake of the same input"), Reference->SourceHash, PackedMesh->SourceHash);
				ENTITY_TEST_TRUE(TEXT("A new BuildId tells subscribers the batches were replaced"), PackedMesh->BuildId != OldBuildId);
				ENTITY_TEST_EQUAL(TEXT("Subscribers are told once"), 1, NumBroadcasts);
				ENTITY_TEST_TRUE(TEXT("The rebuild keeps the object's public, standalone and transactional flags"), PackedMesh->HasAllFlags(RF_Public | RF_Standalone | RF_Transactional));
				// Outside the editor MarkPackageDirty never dirties a package, so there is no save prompt to set up.
				if (GIsEditor)
				{
					ENTITY_TEST_TRUE(TEXT("The rebuild leaves the package dirty for the user to save"), PackedMesh->GetPackage()->IsDirty());
				}
			});

			// Placements and Verse material fields address unique materials by slot name across a rebuild, so a material
			// that survives it has to keep its name even when a same-named material enters or leaves the table.
			It("KeepsTheSlotNameOfASurvivingMaterialWhenASameNamedMaterialIsAdded", [this]()
			{
				UPackage* PackageA = CreateScratchPackage(TEXT("A"));
				UPackage* PackageZ = CreateScratchPackage(TEXT("Z"));
				UMaterialInstanceDynamic* BarkA = UMaterialInstanceDynamic::Create(DefaultSurface, PackageA, FName("Bark"));
				UMaterialInstanceDynamic* BarkZ = UMaterialInstanceDynamic::Create(DefaultSurface, PackageZ, FName("Bark"));

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance WithZ = MakeInstance(CubeMesh, FVector(0.0));
				WithZ.MaterialOverrides.Add(BarkZ);
				Input.Instances.Add(WithZ);
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const int32 ZIndexBefore = PackedMesh->UniqueMaterials.IndexOfByKey(BarkZ);
				ENTITY_TEST_TRUE(TEXT("The only Bark takes the plain name"), ZIndexBefore != INDEX_NONE && PackedMesh->UniqueMaterialSlotNames[ZIndexBefore] == FName("Bark"));

				FPackedMeshBuildInput NewInput;
				FPackedMeshBuildInput::FInstance WithA = MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0));
				WithA.MaterialOverrides.Add(BarkA);
				NewInput.Instances.Add(WithA);
				NewInput.Instances.Add(WithZ);
				ENTITY_TEST_TRUE(TEXT("Rebuild reports success"), FPackedMeshBuilder::RebuildInPlace(NewInput, *PackedMesh));

				const int32 AIndex = PackedMesh->UniqueMaterials.IndexOfByKey(BarkA);
				const int32 ZIndex = PackedMesh->UniqueMaterials.IndexOfByKey(BarkZ);
				ENTITY_TEST_TRUE(TEXT("The newcomer sorts ahead of the surviving material"), AIndex != INDEX_NONE && ZIndex != INDEX_NONE && AIndex < ZIndex);
				ENTITY_TEST_EQUAL(TEXT("The surviving material keeps its name"), FName("Bark"), PackedMesh->UniqueMaterialSlotNames[ZIndex]);
				ENTITY_TEST_EQUAL(TEXT("The newcomer gets a fresh name"), FName("Bark_1"), PackedMesh->UniqueMaterialSlotNames[AIndex]);
			});

			It("KeepsTheSlotNameOfASurvivingMaterialWhenASameNamedMaterialIsRemoved", [this]()
			{
				UPackage* PackageA = CreateScratchPackage(TEXT("A"));
				UPackage* PackageZ = CreateScratchPackage(TEXT("Z"));
				UMaterialInstanceDynamic* BarkA = UMaterialInstanceDynamic::Create(DefaultSurface, PackageA, FName("Bark"));
				UMaterialInstanceDynamic* BarkZ = UMaterialInstanceDynamic::Create(DefaultSurface, PackageZ, FName("Bark"));

				FPackedMeshBuildInput Input;
				FPackedMeshBuildInput::FInstance WithA = MakeInstance(CubeMesh, FVector(0.0));
				WithA.MaterialOverrides.Add(BarkA);
				FPackedMeshBuildInput::FInstance WithZ = MakeInstance(CubeMesh, FVector(100.0, 0.0, 0.0));
				WithZ.MaterialOverrides.Add(BarkZ);
				Input.Instances.Add(WithA);
				Input.Instances.Add(WithZ);
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const int32 ZIndexBefore = PackedMesh->UniqueMaterials.IndexOfByKey(BarkZ);
				ENTITY_TEST_TRUE(TEXT("The second Bark takes the suffixed name"), ZIndexBefore != INDEX_NONE && PackedMesh->UniqueMaterialSlotNames[ZIndexBefore] == FName("Bark_1"));

				FPackedMeshBuildInput NewInput;
				NewInput.Instances.Add(WithZ);
				ENTITY_TEST_TRUE(TEXT("Rebuild reports success"), FPackedMeshBuilder::RebuildInPlace(NewInput, *PackedMesh));

				const int32 ZIndex = PackedMesh->UniqueMaterials.IndexOfByKey(BarkZ);
				ENTITY_TEST_EQUAL(TEXT("Only the surviving material is left"), 1, PackedMesh->UniqueMaterials.Num());
				ENTITY_TEST_TRUE(TEXT("The surviving material keeps its suffixed name"), ZIndex != INDEX_NONE && PackedMesh->UniqueMaterialSlotNames[ZIndex] == FName("Bark_1"));
			});

			It("RefusesAPackedMeshWhosePackageIsNotFullyLoadedAndLeavesItUntouched", [this]()
			{
				// The report logs one error per line (condition, message, "Handled ensure", the callstack, blank
				// separators, and the "stack for UAT" markers when the editor runs with -CrashForUAT, as Gauntlet does),
				// so the log side is only silenced and the positive check goes through the ensure delegate instead, the
				// same way FSceneGraphMassMeshPathChangeReportedTest does. A separate "Script Stack" warning precedes the
				// report only once script has run on the game thread, so it is optional.
				AddExpectedErrorPlain(TEXT("RebuildInPlace requires PackedMesh's package to be fully loaded first"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("Script Stack"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("Handled ensure"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("Stack: "), EAutomationExpectedErrorFlags::Contains, 1);
				AddExpectedError(TEXT("\\[Callstack\\]"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("stack for UAT"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedError(TEXT("^$"), EAutomationExpectedErrorFlags::Contains, 0);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0)));
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FGuid OldBuildId = PackedMesh->BuildId;

				int32 NumBroadcasts = 0;
				const FDelegateHandle Handle = PackedMesh->GetOnRefreshedDelegate().AddLambda([&NumBroadcasts](UPackedMesh&, TConstArrayView<FName>)
				{
					++NumBroadcasts;
				});
				ON_SCOPE_EXIT
				{
					PackedMesh->GetOnRefreshedDelegate().Remove(Handle);
				};

				int32 ReportedRefusals = 0;
				const FDelegateHandle EnsureHandle = FCoreDelegates::OnEnsureFailed.AddLambda(
					[&ReportedRefusals](const ANSICHAR*, const ANSICHAR*, int32, const TCHAR* Msg, const TCHAR*)
					{
						if (FCString::Strstr(Msg, TEXT("RebuildInPlace requires PackedMesh's package to be fully loaded first")))
						{
							++ReportedRefusals;
						}
					});
				ON_SCOPE_EXIT
				{
					FCoreDelegates::OnEnsureFailed.Remove(EnsureHandle);
				};

				// Simulates a rebuild racing an in-flight load, without an actual linker: HasAnyFlags only reads the bit.
				PackedMesh->SetFlags(RF_NeedLoad);
				ON_SCOPE_EXIT
				{
					PackedMesh->ClearFlags(RF_NeedLoad);
				};

				FPackedMeshBuildInput NewInput;
				NewInput.Instances.Add(MakeInstance(SphereMesh, FVector(0.0)));
				ENTITY_TEST_FALSE(TEXT("Rebuild refuses a packed mesh that is not fully loaded"), FPackedMeshBuilder::RebuildInPlace(NewInput, *PackedMesh));
				ENTITY_TEST_EQUAL(TEXT("The packed mesh keeps its instances"), 2, PackedMesh->GetNumInstances());
				ENTITY_TEST_TRUE(TEXT("The packed mesh keeps its bake"), PackedMesh->BuildId == OldBuildId);
				ENTITY_TEST_EQUAL(TEXT("Nothing is broadcast"), 0, NumBroadcasts);
				ENTITY_TEST_EQUAL(TEXT("The refusal is reported once"), 1, ReportedRefusals);
			});

			It("LeavesThePackedMeshUntouchedWhenNoInstanceHasAMesh", [this]()
			{
				AddExpectedMessage(TEXT("no instance has a valid mesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(200.0, 0.0, 0.0)));
				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FGuid OldBuildId = PackedMesh->BuildId;

				int32 NumBroadcasts = 0;
				const FDelegateHandle Handle = PackedMesh->GetOnRefreshedDelegate().AddLambda([&NumBroadcasts](UPackedMesh&, TConstArrayView<FName>)
				{
					++NumBroadcasts;
				});
				ON_SCOPE_EXIT
				{
					PackedMesh->GetOnRefreshedDelegate().Remove(Handle);
				};

				FPackedMeshBuildInput MeshlessInput;
				MeshlessInput.Instances.Add(MakeInstance(nullptr, FVector(0.0)));
				ENTITY_TEST_FALSE(TEXT("Rebuild reports failure"), FPackedMeshBuilder::RebuildInPlace(MeshlessInput, *PackedMesh));
				ENTITY_TEST_EQUAL(TEXT("The packed mesh keeps its instances"), 2, PackedMesh->GetNumInstances());
				ENTITY_TEST_TRUE(TEXT("The packed mesh keeps its bake"), PackedMesh->BuildId == OldBuildId);
				ENTITY_TEST_EQUAL(TEXT("Nothing is broadcast"), 0, NumBroadcasts);
			});
		});

		Describe("DerivedData", [this]()
		{
			It("BakesRandomIdsInUnitRange", [this]()
			{
				FPackedMeshBuildInput Input;
				for (int32 Index = 0; Index < 16; ++Index)
				{
					Input.Instances.Add(MakeInstance(CubeMesh, FVector(100.0 * Index, 0.0, 0.0)));
				}

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One random id per instance"), 16, PackedMesh->Batches[0].PerInstanceRandomIDs.Num());
				for (float RandomId : PackedMesh->Batches[0].PerInstanceRandomIDs)
				{
					ENTITY_TEST_TRUE(TEXT("Random id in [0,1)"), RandomId >= 0.0f && RandomId < 1.0f);
				}
				// A constant id, zero included, would also sit in range: the ids must actually vary across instances.
				const TSet<float> DistinctRandomIds(PackedMesh->Batches[0].PerInstanceRandomIDs);
				ENTITY_TEST_LARGER_THAN(TEXT("The random ids vary across instances"), DistinctRandomIds.Num(), 1);
			});

			It("KeepsCustomDataPairedWithItsTransformAfterSorting", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Settings.bSortForLocality = true;
				// The builder sorts by 4096 cm cell, so these span several cells on both sides of the origin, listed out of
				// cell order: instances that shared one cell would keep their input order and leave the reorder untested.
				// Each instance carries its input index as custom data.
				const TArray<FVector> Positions = { FVector(9000.0, 0.0, 0.0), FVector(-5000.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0), FVector(-100.0, 0.0, 0.0), FVector(5000.0, 0.0, 0.0), FVector(0.0, -4500.0, 0.0), FVector(-9000.0, 300.0, 0.0), FVector(4200.0, 4200.0, 0.0) };
				for (int32 InputIndex = 0; InputIndex < Positions.Num(); ++InputIndex)
				{
					FPackedMeshBuildInput::FInstance Instance = MakeInstance(CubeMesh, Positions[InputIndex]);
					Instance.CustomData = { static_cast<float>(InputIndex) };
					Input.Instances.Add(Instance);
				}

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("One batch"), 1, PackedMesh->Batches.Num());
				const FPackedMeshBatch& Batch = PackedMesh->Batches[0];
				ENTITY_TEST_EQUAL(TEXT("All instances present"), Positions.Num(), Batch.GetNumInstances());
				ENTITY_TEST_EQUAL(TEXT("One custom data float per instance"), Batch.GetNumInstances(), Batch.PerInstanceCustomData.Num());

				bool bOrderChanged = false;
				for (int32 Index = 0; Index < Batch.GetNumInstances(); ++Index)
				{
					const FVector Location = Batch.GetInstanceTransform(Index).GetLocation();
					bOrderChanged |= !Location.Equals(Positions[Index], 0.01);
					const int32 InputIndex = FMath::RoundToInt32(Batch.PerInstanceCustomData[Index]);
					ENTITY_TEST_TRUE(TEXT("Custom data names an input instance"), Positions.IsValidIndex(InputIndex));
					ENTITY_TEST_TRUE(TEXT("Custom data moved with its transform"), Location.Equals(Positions[InputIndex], 0.01));
				}
				// Without an actual permutation the pairing check above would also pass for a reorder that skipped the custom data.
				ENTITY_TEST_TRUE(TEXT("The spatial sort permuted the instances"), bOrderChanged);
			});

			It("ComputesBatchAndPackedMeshBounds", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(1000.0, 0.0, 0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				const FBox CubeBox = CubeMesh->GetBounds().GetBox();
				ENTITY_TEST_TRUE(TEXT("Bounds start at the first cube"), FMath::IsNearlyEqual(PackedMesh->LocalBounds.Min.X, CubeBox.Min.X, 0.01));
				ENTITY_TEST_TRUE(TEXT("Bounds end at the second cube"), FMath::IsNearlyEqual(PackedMesh->LocalBounds.Max.X, 1000.0 + CubeBox.Max.X, 0.01));
				ENTITY_TEST_TRUE(TEXT("Batch bounds equal packed mesh bounds for a single batch"), PackedMesh->Batches[0].LocalBounds.Equals(PackedMesh->LocalBounds, 0.01));
			});
		});

		Describe("MaxRecommendedExtent", [this]()
		{
			It("WarnsWhenTheBoundsExceedTheExtent", [this]()
			{
				AddExpectedMessage(TEXT("exceeds MaxRecommendedExtent"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				FPackedMeshBuildInput Input;
				Input.Settings.MaxRecommendedExtent = 100.0;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(1000.0, 0.0, 0.0)));

				UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh still built"), PackedMesh);
			});

			It("StaysSilentWhenTheExtentIsZero", [this]()
			{
				FPackedMeshBuildInput Input;
				Input.Settings.MaxRecommendedExtent = 0.0;
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(0.0)));
				Input.Instances.Add(MakeInstance(CubeMesh, FVector(1000.0, 0.0, 0.0)));

				UPackedMesh* PackedMesh = nullptr;
				int32 WarningCount = 0;
				{
					UE::PackedMeshTests::FScopedLogFragmentCounter Counter(TEXT("exceeds MaxRecommendedExtent"));
					PackedMesh = FPackedMeshBuilder::Build(Input, TestPackage);
					WarningCount = Counter.GetCount();
				}
				ENTITY_TEST_NOT_NULL(TEXT("Packed mesh built"), PackedMesh);
				ENTITY_TEST_EQUAL(TEXT("Nothing warned about the extent"), 0, WarningCount);
			});
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
