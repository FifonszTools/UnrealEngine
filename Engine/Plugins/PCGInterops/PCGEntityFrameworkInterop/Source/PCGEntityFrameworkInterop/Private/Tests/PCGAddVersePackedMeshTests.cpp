// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// ===========================================================================================================================================================================================================
// PCG Spawn Packed Mesh Entities node - Test Suite (SceneGraph.PackedMesh.PCG)
//
// Executes the Spawn Packed Mesh Entities PCG element directly on cube point data and inspects the generated packed mesh entities.
// Fixture: a fresh Editor world per test as the generation target; some tests add a Game world as parent.
//
// Tests (35):
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | Group | Test                                                                                             | What it verifies                                         | World         | Packed mesh       |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 1     | Generation.GeneratesOneChildWithAnInlinedPackedMeshHoldingEveryPoint                             | 25 points -> 1 child, inlined mesh survives GC           | Editor        | PCG node, inlined |
// | 1     | Generation.BakesEveryInputIntoOnePackedMeshCenteredOnThePoints                                   | 2 far apart inputs -> 1 child at the bounds center       | Editor        | PCG node, inlined |
// | 1     | Generation.GeneratesWhenTheExecutionTargetIsNotAnActor                                           | Execution source without an actor -> 1 child, no error   | Editor        | PCG node, inlined |
// | 1     | Generation.CleanupRemovesTheChildFromItsParent                                                   | Release generated -> child gone from level entity        | Editor        | PCG node, inlined |
// | 1     | Generation.RegenerateProducesTheSameSourceHash                                                   | Regenerate same input -> same SourceHash, new BuildId    | Editor        | PCG node, inlined |
// | 1     | Generation.GeneratesNothingWhenEveryInstanceIsEditorOnly                                         | Editor-only descriptor -> warning, no child, no resource | Editor        | N/A               |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 2     | Descriptors.DifferentDescriptorOverridesYieldOneBatchPerDescriptorValue                          | Per-point bCastShadow override -> 2 batches of 3         | Editor        | PCG node, inlined |
// | 2     | Descriptors.KeepsTheSourceHashOfATableHoldingOneDescriptorPerPoint                               | Shared descriptors -> hash of one-per-point table        | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 3     | Parenting.ParentsToTheRootEntityAndToTheLevelEntityWithoutOne                                    | No root -> level entity parent; root set -> root parent  | Editor + Game | PCG node, inlined |
// | 3     | Parenting.UnresolvedRootEntityReportsAnErrorAndGeneratesNothing                                  | Unloaded RootEntity -> graph error, no child anywhere    | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 4     | ExternalPackages.GivesEachPackedMeshEntityItsOwnPackageWhenTheParentSavesOwnedEntitiesExternally | External parent -> own package, no preload ref           | Editor + Game | PCG node, inlined |
// | 4     | GameWorld.BakesAPackedMeshEntityThatStaysInTheWorldAndCleanupRemovesIt                           | Output not replicated -> 1 child, local, cleanup         | Game          | PCG node, inlined |
// | 4     | GameWorld.BakesInAStandaloneGame                                                                 | Standalone game, output replicates -> 1 child            | Game          | PCG node, inlined |
// | 4     | GameWorld.RefusesToBakeWhenTheOutputWouldReplicate                                               | Networked game, output replicates -> graph error, no child | Game        | N/A               |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 5     | ScenePrimitives.CleanupRemovesEveryBatchPrimitiveFromTheScene                                    | Release generated -> 0 batch primitives left in scene    | Editor        | PCG node, inlined |
// | 5     | ScenePrimitives.RegenerateRemovesThePreviousBatchPrimitives                                      | Regenerate -> old primitives gone, new ones in scene     | Editor        | PCG node, inlined |
// | 5     | ScenePrimitives.CleanupUnderAParentSavingOwnedEntitiesExternallyRemovesEveryBatchPrimitive       | External parent, release -> 0 primitives in scene        | Editor + Game | PCG node, inlined |
// | 5     | ScenePrimitives.EditorDeleteOfThePackedMeshEntityRemovesEveryBatchPrimitive                      | Editor delete of entity -> 0 primitives (unattended)     | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 6     | Persistence.KeepsTheTemplateDescriptorsPawnIgnoringCollisionResponseAcrossASettingsSaveAndReload | Settings save/reload -> Pawn Ignore response still baked | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 7     | Duplication.KeepsTheTemplateDescriptorsPawnIgnoringCollisionResponseAcrossAnEditorDuplicate      | Duplicated settings -> Pawn Ignore response still baked  | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 8     | InstancedDefaultObjects.BatchedAddWithIDODisabledOwnsAndOverridesTheSameAsTheSingularAddPath     | IDO off vs on -> 1 entity each, Add override recorded    | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 9     | Overridable.KeepsTheBuildSettingsOutOfTheOverridableParams                                       | BuildSettings fields -> none listed as overridable param | Editor        | N/A               |
// | 9     | Overridable.DoesNotExposeTheOverridesThatOnlyApplyToActorSpawning                                | No target actor, sequence index or merge override        | Editor        | N/A               |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 10    | Selectors.SimpleSelectorPlacesItsMeshAtEveryPoint                                                | Simple selector, 3 points -> 3 instances                 | Editor        | PCG node, inlined |
// | 10    | Selectors.AttributeMaterialOverrideBakesIntoTheBatch                                             | Per-point material attribute -> batch slot material      | Editor        | PCG node, inlined |
// | 10    | Selectors.InstancePackerBakesItsCustomDataForEveryInstance                                       | By-attribute packer -> 1 float per instance              | Editor        | PCG node, inlined |
// | 10    | Selectors.MirroredPointsBakeIntoAReverseCulledBatch                                              | Negative scale point -> own reverse culled batch         | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 11    | Capabilities.DeclaresEntityAccessRatherThanActorAccess                                           | Editor only, artifacts, entities; no AccessesActors      | Editor        | N/A               |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 12    | Output.ForwardsThePointsWithTheirMeshPathAndMeshBounds                                           | Output pin -> input points, mesh path, mesh bounds       | Editor        | PCG node, inlined |
// | 12    | Output.ForwardsThePointsUntouchedWhenNothingCanBeGenerated                                       | Unloaded RootEntity -> input data on the output pin      | Editor        | N/A               |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 13    | Loading.WaitsForAMeshThatIsNotInMemoryInsteadOfLoadingItSynchronously                            | Unloaded mesh -> element pauses, then bakes it           | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 14    | Collision.ANodeLeftAtItsDefaultsBlocksAPawnSweep                                                 | New node, mesh list only -> pawn sweep is blocked        | Editor        | PCG node, inlined |
// | 14    | Collision.ANodeSwitchedToAnotherSelectorBlocksAPawnSweep                                         | By-attribute selector, defaults -> pawn sweep is blocked | Editor        | PCG node, inlined |
// | 14    | Collision.ATemplateDescriptorWithoutCollisionLetsAPawnSweepThrough                               | NoCollision descriptor -> pawn sweep goes through        | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
// | 15    | Defaults.ANodeLeftAtItsDefaultsRendersTheWaySpawnStaticMeshEntitiesDoes                          | Default node -> flags of a default static mesh node      | Editor        | PCG node, inlined |
// +-------+--------------------------------------------------------------------------------------------------+----------------------------------------------------------+---------------+-------------------+
//
// ===========================================================================================================================================================================================================

#include "Misc/Build.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/AssetComponentHelpers.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGPointArrayData.h"
#include "Editor.h"
#include "Elements/PCGAddVersePackedMesh.h"
#include "Elements/PCGMeshSpawnerSettingsBase.h"
#include "Engine/CollisionProfile.h"
#include "Engine/EngineTypes.h"
#include "Engine/HitResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "InstanceDataPackers/PCGInstanceDataPackerByAttribute.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "LevelEntity.h"
#include "Math/Box.h"
#include "Math/Transform.h"
#include "Materials/MaterialInterface.h"
#include "Math/Vector.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "MeshEntityComponent.h"
#include "MeshSelectors/PCGISMDescriptor.h"
#include "MeshSelectors/PCGMeshDescriptorWrapper.h"
#include "MeshSelectors/PCGMeshEntityDescriptor.h"
#include "MeshSelectors/PCGMeshSelectorByAttributeStruct.h"
#include "MeshSelectors/PCGMeshSelectorSimpleStruct.h"
#include "Metadata/Accessors/PCGAttributeAccessorHelpers.h"
#include "Metadata/PCGAttributePropertySelector.h"
#include "Metadata/PCGMetadata.h"
#include "Metadata/PCGMetadataAttributeTpl.h"
#include "Metadata/PCGMetadataCommon.h"
#include "Metadata/PCGObjectPropertyOverride.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/NotNull.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PCGCommon.h"
#include "PCGComponent.h"
#include "PCGContext.h"
#include "PCGElement.h"
#include "PCGEntityManagedResource.h"
#include "PCGGraph.h"
#include "PCGManagedResourceContainer.h"
#include "PCGPin.h"
#include "PCGSettings.h"
#include "PackageTools.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PrimitiveSceneProxy.h"
#include "RenderingThread.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StaticMeshCompiler.h"
#include "Templates/UniquePtr.h"
#include "Tests/PCGEntityTestExecutionSource.h"
#include "Tests/PCGEntityTestHelpers.h"
#include "Tests/PCGTestsCommon.h"
#include "TransformEntityComponent.h"
#include "UObject/GarbageCollection.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VersePackedMesh.h"

namespace FPCGAddVersePackedMeshTests
{
	// CVar name driven by the IDO test iteration below.
	static const TCHAR* IDOEnableCVarName = TEXT("IDO.Enable");

	BEGIN_DEFINE_SPEC(FPCGAddVersePackedMeshSpec, "SceneGraph.PackedMesh.PCG", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		TUniquePtr<PCGTestsCommon::FTestData> TestData;
		UPCGAddVersePackedMeshSettings* Settings = nullptr;
		verse::entity* RootEntityForParenting = nullptr;
		UWorld* ParentingTestWorld = nullptr;
		UPackage* ReloadedSettingsPackage = nullptr;

		/**
		 * Editor world the node generates into, created for each spec. Generating into the editor's open map instead
		 * would make results depend on that map, and a failed run could leave generated entities in it.
		 */
		UWorld* GenerationWorld = nullptr;
		UPCGEntityTestExecutionSource* GameWorldSource = nullptr;

		/** Whether the editor's open map was dirty when the spec started, so AfterEach can check the spec left it alone. */
		bool bEditorLevelPackageWasDirtyOnEntry = false;

		/** Point data the last Execute left on the output pin, kept alive for the spec to inspect. */
		TArray<TStrongObjectPtr<const UPCGBasePointData>> ForwardedPoints;

		/** How many times the last Execute waited on an asynchronous load. */
		int32 NumAsyncLoadWaits = 0;

		/** Makes the node read each point's mesh from its "Mesh" attribute, the selection every spec starts from. Keeps a selector that is already of that kind, so reloaded or duplicated settings are left as they came. */
		FPCGMeshSelectorByAttributeStruct& SelectMeshByAttribute()
		{
			if (FPCGMeshSelectorByAttributeStruct* Existing = Settings->MeshSelector.GetMutablePtr<FPCGMeshSelectorByAttributeStruct>())
			{
				return *Existing;
			}
			FPCGMeshSelectorByAttributeStruct& Selector = Settings->SetMeshSelector<FPCGMeshSelectorByAttributeStruct>();
			Selector.MeshAttribute.SetAttributeName(FName("Mesh"));
			return Selector;
		}

		/** The descriptor every instance starts from with the by-attribute selection. */
		FPCGSoftISMComponentDescriptor& TemplateDescriptor()
		{
			return SelectMeshByAttribute().TemplateDescriptor.GetMutable<FPCGStaticMeshDescriptorWrapper>().Descriptor;
		}

		UWorld* EditorWorld() const
		{
			return GEditor->GetEditorWorldContext().World();
		}

		verse::entity* LevelEntity() const
		{
			return ALevelEntity::GetOrCreateLevelEntityActor(GenerationWorld->GetCurrentLevel())->GetLevelEntity();
		}

		/** A root entity in a throwaway world, so tests that need a custom parenting target never dirty the real editor map's package. */
		verse::entity* CreateParentingRootEntity(FName EntityName)
		{
			ParentingTestWorld = PCGEntityTestHelpers::CreateTestWorld(EWorldType::Game);
			return UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(ParentingTestWorld).SetEntityName(EntityName));
		}

		/** Generates in a game world, under a target entity of that world, from a source whose output replicates or not. */
		void UseGameWorld(bool bShouldGeneratedOutputBeReplicated = true)
		{
			PCGEntityTestHelpers::DestroyTestWorld(GenerationWorld);
			GenerationWorld = PCGEntityTestHelpers::CreateTestWorld(EWorldType::Game);
			TestData->TestPCGComponent = PCGEntityTestHelpers::CreateExecutionSource(*GenerationWorld);
			GameWorldSource = NewObject<UPCGEntityTestExecutionSource>(TestData->TestPCGComponent);
			GameWorldSource->Initialize(*TestData->TestPCGComponent, bShouldGeneratedOutputBeReplicated);
			RootEntityForParenting = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(GenerationWorld).SetEntityName(FName("PackedMeshPCGGameRoot")));
			Settings->RootEntity = TSoftObjectPtr<UObject>(RootEntityForParenting);
		}

		/** Adds one point per location to the input pin. Does not change the mesh selector. */
		UPCGBasePointData* AddPoints(TConstArrayView<FVector> Locations)
		{
			UPCGBasePointData* Points = PCGTestsCommon::CreateRandomPointData<UPCGPointArrayData>(Locations.Num(), TestData->Seed);
			TPCGValueRange<FTransform> Transforms = Points->GetTransformValueRange();
			for (int32 Index = 0; Index < Locations.Num(); ++Index)
			{
				Transforms[Index] = FTransform(FQuat::Identity, Locations[Index]);
			}

			FPCGTaggedData& Tagged = TestData->InputData.TaggedData.Emplace_GetRef();
			Tagged.Data = Points;
			Tagged.Pin = PCGPinConstants::DefaultInputLabel;
			return Points;
		}

		/** One point per location, all carrying the same mesh attribute, the cube unless MeshPath names another mesh. Returns the points so a spec can add attributes. */
		UPCGBasePointData* AddCubePoints(TConstArrayView<FVector> Locations, const FSoftObjectPath& MeshPath = FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")))
		{
			UPCGBasePointData* Points = AddPoints(Locations);
			Points->Metadata->CreateAttribute<FSoftObjectPath>(FName("Mesh"), MeshPath, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
			SelectMeshByAttribute();
			return Points;
		}

		/** Sweeps a small sphere down onto the origin on the Pawn channel, and returns true if something blocks it. The collision tests put their first cube there. */
		bool IsPawnSweepBlockedAtTheOrigin()
		{
			// Bodies are only created once the mesh is done compiling.
			FStaticMeshCompilingManager::Get().FinishAllCompilation();

			FHitResult Hit;
			const FCollisionQueryParams Params(SCENE_QUERY_STAT(PCGAddVersePackedMeshTests), /*bInTraceComplex=*/false);
			return GenerationWorld->SweepSingleByChannel(Hit, FVector(0.0, 0.0, 500.0), FVector(0.0, 0.0, -500.0), FQuat::Identity, ECC_Pawn, FCollisionShape::MakeSphere(10.f), Params);
		}

		/** Cube points whose even indices cast shadows and odd indices do not, wired as a descriptor override on bCastShadow. */
		void AddCubePointsWithShadowAttribute(int32 NumPoints)
		{
			UPCGBasePointData* Points = PCGTestsCommon::CreateRandomPointData<UPCGPointArrayData>(NumPoints, TestData->Seed);
			TPCGValueRange<FTransform> Transforms = Points->GetTransformValueRange();
			TPCGValueRange<int64> MetadataEntries = Points->GetMetadataEntryValueRange();
			Points->Metadata->CreateAttribute<FSoftObjectPath>(FName("Mesh"), FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")), /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
			FPCGMetadataAttribute<bool>* ShadowAttribute = Points->Metadata->CreateAttribute<bool>(FName("CastShadow"), true, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
			for (int32 Index = 0; Index < NumPoints; ++Index)
			{
				Transforms[Index] = FTransform(FQuat::Identity, FVector(160.0 * Index, 0.0, 0.0));
				Points->Metadata->InitializeOnSet(MetadataEntries[Index]);
				ShadowAttribute->SetValue(MetadataEntries[Index], (Index % 2) == 0);
			}

			FPCGTaggedData& Tagged = TestData->InputData.TaggedData.Emplace_GetRef();
			Tagged.Data = Points;
			Tagged.Pin = PCGPinConstants::DefaultInputLabel;
			SelectMeshByAttribute();

			FPCGAttributePropertyInputSelector ShadowSelector;
			ShadowSelector.SetAttributeName(FName("CastShadow"));
			Settings->ComponentPropertyOverrides.Emplace(ShadowSelector, FString(TEXT("bCastShadow")));
		}

		void Execute()
		{
			FPCGElementPtr Element = TestData->Settings->GetElement();
			TUniquePtr<FPCGContext> Context = TestData->InitializeTestContext();
			if (GameWorldSource)
			{
				Context->ExecutionSource = GameWorldSource;
			}
			NumAsyncLoadWaits = 0;
			while (!Element->Execute(Context.Get()))
			{
				// The element pauses while its assets load, and the loader resumes it from the tick of a later frame,
				// which a spec never reaches: finish the load here and resume the element the way that callback does.
				if (Context->bIsPaused)
				{
					++NumAsyncLoadWaits;
					FlushAsyncLoading();
					Context->bIsPaused = false;
				}
			}

			ForwardedPoints.Reset();
			for (const FPCGTaggedData& Output : Context->OutputData.TaggedData)
			{
				if (const UPCGBasePointData* Points = Cast<UPCGBasePointData>(Output.Data))
				{
					ForwardedPoints.Emplace(Points);
				}
			}
			FPCGContext::Release(Context.Release());
		}

		TArray<UPCGManagedEntities*> ManagedEntities()
		{
			TArray<UPCGManagedEntities*> Result;
			FPCGManagedResourceContainerHelper Helper(TestData->TestPCGComponent);
			Helper.ForEachManagedResource([&Result](UPCGManagedResource* Resource)
			{
				if (UPCGManagedEntities* Entities = Cast<UPCGManagedEntities>(Resource))
				{
					Result.Add(Entities);
				}
			});
			return Result;
		}

		TArray<verse::entity*> GeneratedEntities()
		{
			TArray<verse::entity*> Result;
			for (UPCGManagedEntities* Managed : ManagedEntities())
			{
				for (const TSoftObjectPtr<UObject>& Soft : Managed->GeneratedEntities)
				{
					if (verse::entity* Entity = Cast<verse::entity>(Soft.Get()))
					{
						Result.Add(Entity);
					}
				}
			}
			return Result;
		}

		/**
		 * Resolves the child's mesh_component asset the way mesh_component::OnInitializedInternal does when it picks
		 * an implementation, so a non-null result also means the packed mesh implementation is the one selected.
		 */
		UPackedMesh* PackedMeshOf(verse::entity* Entity)
		{
			verse::mesh_component* MeshComponent = Entity ? Entity->GetComponentByType<verse::mesh_component>() : nullptr;
			return MeshComponent ? Cast<UPackedMesh>(MeshComponent->GetUEAsset()) : nullptr;
		}

		int32 TotalInstances(TConstArrayView<verse::entity*> Entities)
		{
			int32 Total = 0;
			for (verse::entity* Entity : Entities)
			{
				const UPackedMesh* PackedMesh = PackedMeshOf(Entity);
				Total += PackedMesh ? PackedMesh->GetNumInstances() : 0;
			}
			return Total;
		}

		void ReleaseGenerated()
		{
			TSet<TSoftObjectPtr<AActor>> Unused;
			for (UPCGManagedEntities* Managed : ManagedEntities())
			{
				Managed->Release(/*bHardRelease=*/true, Unused);
			}
		}

		/**
		 * The batch primitive ids come from the scene proxies, which the null scene never creates. Returns false, and reports
		 * the spec as skipped, when this process cannot render.
		 */
		bool CanCountScenePrimitives()
		{
			if (FApp::CanEverRender())
			{
				return true;
			}
			AddInfo(TEXT("Skipped without a renderer: the null scene creates no scene proxies for this spec to inspect"));
			return false;
		}

		/** Scene ids of the batch primitives the entity's mesh_component currently has in the scene. Ids stay valid to query after the entity is gone. */
		TArray<FPrimitiveComponentId> ScenePrimitiveIdsOf(verse::entity* Entity)
		{
			TArray<FPrimitiveComponentId> Ids;
			verse::mesh_component* MeshComponent = Entity ? Entity->GetComponentByType<verse::mesh_component>() : nullptr;
			if (MeshComponent != nullptr)
			{
				TArray<IPrimitiveComponent*> Primitives;
				TComponentInterfaceProvider<IPrimitiveComponent>::Provides(MeshComponent, Primitives);
				for (const IPrimitiveComponent* Primitive : Primitives)
				{
					if (const FPrimitiveSceneProxy* Proxy = Primitive->GetSceneProxy())
					{
						Ids.Add(Proxy->GetPrimitiveComponentId());
					}
				}
			}
			return Ids;
		}

		/** How many of Ids InScene still holds once every queued primitive addition and removal has been applied. Defaults to the generation world's scene. */
		int32 CountScenePrimitives(TConstArrayView<FPrimitiveComponentId> Ids, FSceneInterface* InScene = nullptr)
		{
			FSceneInterface* Scene = InScene ? InScene : GenerationWorld->Scene;
			// FScene::Update (reached through UpdateAllPrimitiveSceneInfos) asserts it never runs while a render
			// command pipe is replaying commands. Stopping pipe recording for the scope makes the enqueued command
			// run as an ordinary render thread task instead, satisfying that invariant.
			UE::RenderCommandPipe::FSyncScope SyncScope;
			ENQUEUE_SCENE_UPDATE(ApplyPendingPrimitiveUpdates, Scene)([Scene](FRHICommandListImmediate& RHICmdList)
			{
				Scene->UpdateAllPrimitiveSceneInfos(RHICmdList);
			});
			FlushRenderingCommands();

			int32 Count = 0;
			for (const FPrimitiveComponentId Id : Ids)
			{
				if (Scene->GetPrimitiveSceneInfo(Id) != nullptr)
				{
					++Count;
				}
			}
			return Count;
		}

		/** Generates once and returns the single packed mesh entity's primitive ids, after checking the detector sees every batch in the scene. InScene defaults to the generation world's scene. */
		TArray<FPrimitiveComponentId> GenerateAndCaptureScenePrimitives(FSceneInterface* InScene = nullptr)
		{
			AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
			Execute();
			TArray<verse::entity*> Children = GeneratedEntities();
			TestEqual(TEXT("One child"), Children.Num(), 1);
			TArray<FPrimitiveComponentId> Ids = Children.Num() == 1 ? ScenePrimitiveIdsOf(Children[0]) : TArray<FPrimitiveComponentId>();
			TestTrue(TEXT("The packed mesh entity has batch primitives"), Ids.Num() > 0);
			TestEqual(TEXT("Every batch primitive is in the scene after generation"), CountScenePrimitives(Ids, InScene), Ids.Num());
			return Ids;
		}
	END_DEFINE_SPEC(FPCGAddVersePackedMeshSpec)

	void FPCGAddVersePackedMeshSpec::Define()
	{
		BeforeEach([this]()
		{
			TestData = MakeUnique<PCGTestsCommon::FTestData>();
			Settings = PCGTestsCommon::GenerateSettings<UPCGAddVersePackedMeshSettings>(*TestData);

			bEditorLevelPackageWasDirtyOnEntry = EditorWorld()->GetCurrentLevel()->GetOutermost()->IsDirty();
			GenerationWorld = PCGEntityTestHelpers::CreateTestWorld(EWorldType::Editor);
			TestData->TestPCGComponent = PCGEntityTestHelpers::CreateExecutionSource(*GenerationWorld);
		});

		AfterEach([this]()
		{
			TArray<UPackage*> ExternalEntityPackages;
			for (verse::entity* Entity : GeneratedEntities())
			{
				if (Entity != nullptr && Entity->IsPackageExternal())
				{
					ExternalEntityPackages.Add(Entity->GetExternalPackage());
				}
			}

			ReleaseGenerated();
			ForwardedPoints.Reset();
			RootEntityForParenting = nullptr;
			GameWorldSource = nullptr;
			PCGEntityTestHelpers::DestroyTestWorld(ParentingTestWorld);
			if (ReloadedSettingsPackage != nullptr)
			{
				FText ErrorMessage;
				UPackageTools::UnloadPackages({ ReloadedSettingsPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true);
				ReloadedSettingsPackage = nullptr;
			}
			if (ExternalEntityPackages.Num() > 0)
			{
				FText ErrorMessage;
				UPackageTools::UnloadPackages(ExternalEntityPackages, ErrorMessage, /*bUnloadDirtyPackages*/ true);
			}

			PCGEntityTestHelpers::DestroyTestWorld(GenerationWorld);

			// Nothing generates into the editor's open map, so a spec that dirties it is reported, never hidden.
			const bool bLeftEditorMapDirty = !bEditorLevelPackageWasDirtyOnEntry && EditorWorld()->GetCurrentLevel()->GetOutermost()->IsDirty();
			TestFalse(TEXT("Spec did not leave the editor's open map dirty"), bLeftEditorMapDirty);

			Settings = nullptr;
			TestData.Reset();
		});

		Describe("Generation", [this]()
		{
			It("GeneratesOneChildWithAStandalonePackedMeshHoldingEveryPoint", [this]()
			{
				TArray<FVector> Locations;
				for (int32 Index = 0; Index < 25; ++Index)
				{
					Locations.Add(FVector(160.0 * Index, 0.0, 0.0));
				}
				AddCubePoints(Locations);
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child entity"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				TestTrue(TEXT("Child is parented to the level entity"), Children[0]->GetParentNative() == LevelEntity());

				// Standalone generated packed mesh stays alive across GC via RF_Standalone until Release cleans it up.
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);

				UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				TestNotNull(TEXT("Child still has its packed mesh after a collection"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestTrue(TEXT("Surviving packed mesh is valid"), IsValid(PackedMesh));
				TestEqual(TEXT("Every point became an instance"), PackedMesh->GetNumInstances(), 25);
				TestTrue(TEXT("Packed mesh is stored in its own UPackage, not inlined in the child entity"), PackedMesh->GetOuter()->IsA<UPackage>());
				TestEqual(TEXT("Packed mesh records the child entity as its OwnerEntity"), PackedMesh->OwnerEntity, FSoftObjectPath(Children[0]));
			});

			// The node does not split its output: however far apart the points are and however many inputs carry them,
			// they bake into one packed mesh, and a partitioned PCG component is what yields one per partition.
			It("BakesEveryInputIntoOnePackedMeshCenteredOnThePoints", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				AddCubePoints({ FVector(100000.0, 0.0, 0.0), FVector(100200.0, 0.0, 0.0), FVector(100400.0, 0.0, 0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child for both inputs"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				TestNotNull(TEXT("Child has a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Every point of both inputs placed"), PackedMesh->GetNumInstances(), 5);

				const FVector ChildLocation = UE::SceneGraphAPI::GetGlobalFTransform(Children[0]).GetLocation();
				TestTrue(TEXT("Child sits at the center of the points"), ChildLocation.Equals(FVector(50200.0, 0.0, 0.0), 0.1));
				// World-space transforms would push the local bounds center out to the world location of the points.
				TestTrue(TEXT("Instances expressed in the packed mesh entity frame"), PackedMesh->LocalBounds.GetCenter().GetAbsMax() < 1000.0);
			});

			// A graph run from an entity has that entity as its execution target, so there is no target actor to spawn
			// on, which the mesh spawners treat as an error.
			It("GeneratesWhenTheExecutionTargetIsNotAnActor", [this]()
			{
				// A PCG component outside of any actor has no owner to offer as the target actor.
				UPCGComponent* OwnerlessComponent = NewObject<UPCGComponent>(GenerationWorld, FName(TEXT("Ownerless PCG Component")), RF_Transient);
				OwnerlessComponent->SetGraphLocal(NewObject<UPCGGraph>(OwnerlessComponent, FName(TEXT("Test PCG Graph")), RF_Transient));
				TestData->TestPCGComponent = OwnerlessComponent;
				if (!TestNull(TEXT("The execution source has no owning actor"), OwnerlessComponent->GetOwner()))
				{
					return;
				}

				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				TestEqual(TEXT("Every point placed"), TotalInstances(Children), 2);
				TestEqual(TEXT("The points are forwarded"), ForwardedPoints.Num(), 1);
			});

			It("CleanupRemovesTheChildFromItsParent", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();
				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child before cleanup"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				verse::entity* Child = Children[0];
				TestNotNull(TEXT("Child resolves its inlined packed mesh"), PackedMeshOf(Child));
				auto IsChild = [Child](TNonNullPtr<verse::entity> Owned) { return Owned.Get() == Child; };
				TestTrue(TEXT("Level entity owns the child"), LevelEntity()->GetEntities().ContainsByPredicate(IsChild));

				ReleaseGenerated();
				TestFalse(TEXT("Level entity no longer owns the child"), LevelEntity()->GetEntities().ContainsByPredicate(IsChild));
				TestEqual(TEXT("Managed list emptied"), GeneratedEntities().Num(), 0);
			});

			It("RegenerateProducesTheSameSourceHash", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				Execute();
				TArray<verse::entity*> First = GeneratedEntities();
				const UPackedMesh* FirstPackedMesh = First.Num() == 1 ? PackedMeshOf(First[0]) : nullptr;
				TestNotNull(TEXT("First packed mesh"), FirstPackedMesh);
				if (FirstPackedMesh == nullptr)
				{
					return;
				}
				const uint64 FirstHash = FirstPackedMesh->SourceHash;
				const FGuid FirstBuildId = FirstPackedMesh->BuildId;

				ReleaseGenerated();
				Execute();
				TArray<verse::entity*> Second = GeneratedEntities();
				const UPackedMesh* SecondPackedMesh = Second.Num() == 1 ? PackedMeshOf(Second[0]) : nullptr;
				TestNotNull(TEXT("Second packed mesh"), SecondPackedMesh);
				if (SecondPackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Same source hash for identical input"), SecondPackedMesh->SourceHash, FirstHash);
				TestNotEqual(TEXT("New build id"), SecondPackedMesh->BuildId, FirstBuildId);
			});

			// The builder leaves editor-only instances out of the bake, so a selection made only of them gives it nothing
			// to build. The node has to report that and leave the level as it found it.
			It("GeneratesNothingWhenEveryInstanceIsEditorOnly", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				TemplateDescriptor().bIsEditorOnly = true;
				AddExpectedMessage(TEXT("nothing to build"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				AddExpectedMessage(TEXT("No instance can be baked into a packed mesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				Execute();

				TestEqual(TEXT("Nothing generated"), GeneratedEntities().Num(), 0);
				TestEqual(TEXT("No managed resource for an entity that was never generated"), ManagedEntities().Num(), 0);
				TestEqual(TEXT("The level entity gained no child"), LevelEntity()->GetEntities().Num(), 0);
				TestEqual(TEXT("The points are still forwarded"), ForwardedPoints.Num(), 1);
			});
		});

		Describe("Descriptors", [this]()
		{
			It("DifferentDescriptorOverridesYieldOneBatchPerDescriptorValue", [this]()
			{
				AddCubePointsWithShadowAttribute(6);
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				TestNotNull(TEXT("Child has a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Two batches, one per shadow value"), PackedMesh->Batches.Num(), 2);
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 6);
				if (PackedMesh->Batches.Num() == 2)
				{
					TestTrue(TEXT("Batches disagree on bCastShadow"), PackedMesh->Batches[0].Descriptor.bCastShadow != PackedMesh->Batches[1].Descriptor.bCastShadow);
					TestEqual(TEXT("Three instances per batch"), PackedMesh->Batches[0].GetNumInstances(), 3);
					TestEqual(TEXT("Three instances per batch"), PackedMesh->Batches[1].GetNumInstances(), 3);
				}
			});

			// Points sharing an override value share one descriptor entry, but the source hash has to stay what a table
			// holding one entry per point gives: how the table is laid out must not make a packed mesh read as stale.
			It("KeepsTheSourceHashOfATableHoldingOneDescriptorPerPoint", [this]()
			{
				const int32 NumPoints = 6;
				AddCubePointsWithShadowAttribute(NumPoints);
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}

				// Mirrors the node: instances in the frame of the center of the point bounds, and the
				// mesh selector's template descriptor with the point's own override applied.
				const FPCGSoftISMComponentDescriptor& NodeTemplateDescriptor = TemplateDescriptor();
				FBox PointBounds(ForceInit);
				for (int32 Index = 0; Index < NumPoints; ++Index)
				{
					PointBounds += FVector(160.0 * Index, 0.0, 0.0);
				}
				const FTransform EntityWorldTransform(FQuat::Identity, PointBounds.GetCenter());
				FPackedMeshBuildInput PerPointInput;
				PerPointInput.Settings = Settings->BuildSettings;
				// The hash follows the instance order, and the mesh selector hands over the points one override value at a
				// time, starting with the value of the first point.
				for (const bool bCastShadow : { true, false })
				{
					for (int32 Index = 0; Index < NumPoints; ++Index)
					{
						if (((Index % 2) == 0) != bCastShadow)
						{
							continue;
						}
						FSoftISMComponentDescriptor Descriptor(NodeTemplateDescriptor);
						Descriptor.bCastShadow = bCastShadow;
						FPackedMeshBuildInput::FInstance& Instance = PerPointInput.Instances.AddDefaulted_GetRef();
						Instance.Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
						Instance.Transform = FTransform(FQuat::Identity, FVector(160.0 * Index, 0.0, 0.0)).GetRelativeTransform(EntityWorldTransform);
						Instance.DescriptorIndex = PerPointInput.AddDescriptor(Descriptor);
					}
				}
				TestEqual(TEXT("Same source hash as one descriptor per point"), PackedMesh->SourceHash, FPackedMeshBuilder::ComputeSourceHash(PerPointInput));
				TestEqual(TEXT("Two batches, one per shadow value"), PackedMesh->Batches.Num(), 2);
			});
		});

		Describe("Parenting", [this]()
		{
			It("ParentsToTheRootEntityAndToTheLevelEntityWithoutOne", [this]()
			{
				// The execution source of these specs is an actor component, so there is no execution target entity.
				AddCubePoints({ FVector(0.0) });
				Execute();
				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				TestTrue(TEXT("Parent is the level entity without a root entity"), Children.Num() == 1 && Children[0]->GetParentNative() == LevelEntity());
				TestNotNull(TEXT("Level-parented child resolves its inlined packed mesh"), Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr);
				ReleaseGenerated();

				RootEntityForParenting = CreateParentingRootEntity(FName("PackedMeshPCGRoot"));
				Settings->RootEntity = TSoftObjectPtr<UObject>(RootEntityForParenting);
				Execute();
				Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				TestTrue(TEXT("Parent is the root entity when one is set"), Children.Num() == 1 && Children[0]->GetParentNative() == RootEntityForParenting);
				TestNotNull(TEXT("Root-parented child resolves its inlined packed mesh"), Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr);
			});

			It("UnresolvedRootEntityReportsAnErrorAndGeneratesNothing", [this]()
			{
				Settings->RootEntity = TSoftObjectPtr<UObject>(FSoftObjectPath(TEXT("/Game/PackedMeshPCGTests/NotLoaded.NotLoaded:PersistentLevel.Entity")));
				AddCubePoints({ FVector(0.0) });
				AddExpectedError(TEXT("is not loaded or is not an entity"), EAutomationExpectedErrorFlags::Contains, 1);
				Execute();
				TestEqual(TEXT("Nothing generated under a fallback target"), GeneratedEntities().Num(), 0);
				TestEqual(TEXT("The level entity gained no child"), LevelEntity()->GetEntities().Num(), 0);
			});
		});

		Describe("ExternalPackages", [this]()
		{
			It("GivesEachPackedMeshEntityItsOwnPackageWhenTheParentSavesOwnedEntitiesExternally", [this]()
			{
				RootEntityForParenting = CreateParentingRootEntity(FName("PackedMeshPCGExternalRoot"));
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootEntityForParenting, true);
				Settings->RootEntity = TSoftObjectPtr<UObject>(RootEntityForParenting);
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				TestTrue(TEXT("Child is parented to the external root"), Children[0]->GetParentNative() == RootEntityForParenting);
				TestTrue(TEXT("Child lives in its own external package"), Children[0]->IsPackageExternal());
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				TestNotNull(TEXT("Child resolves its standalone packed mesh"), PackedMesh);
				if (PackedMesh != nullptr)
				{
					TestTrue(TEXT("Standalone packed mesh lives in its own UPackage outside the child's package"), PackedMesh->GetOuter()->IsA<UPackage>() && PackedMesh->GetPackage() != Children[0]->GetExternalPackage());
					TestEqual(TEXT("Standalone packed mesh records the external child entity as its OwnerEntity"), PackedMesh->OwnerEntity, FSoftObjectPath(Children[0]));
				}

				// Entity Streaming preloads what CollectReferencedAssets reports for each entity before loading it;
				// a standalone packed mesh is a soft asset reference so it is recorded and collected.
				verse::mesh_component* MeshComponent = Children[0]->GetComponentByType<verse::mesh_component>();
				verse::packed_mesh* Wrapper = MeshComponent != nullptr ? Cast<verse::packed_mesh>(MeshComponent->Mesh.Get().Get()) : nullptr;
				TestNotNull(TEXT("Child's packed_mesh wrapper"), Wrapper);
				if (Wrapper == nullptr)
				{
					return;
				}
				TestFalse(TEXT("Child's wrapper records the standalone packed mesh asset path"), Wrapper->GetSoftObjectPath().IsNull());
				TArray<TObjectPtr<UVerseAssetPtr>> ReferencedAssets;
				verse::Assets::CollectReferencedAssets(MeshComponent, ReferencedAssets);
				TestTrue(TEXT("Child's standalone packed mesh is collected as a referenced asset"), ReferencedAssets.Contains(Wrapper));
			});
		});

		Describe("GameWorld", [this]()
		{
			It("BakesAPackedMeshEntityThatStaysInTheWorldAndCleanupRemovesIt", [this]()
			{
				UseGameWorld(/*bShouldGeneratedOutputBeReplicated=*/false);
				GenerationWorld->NextURL = TEXT("?listen");
				TestTrue(TEXT("The game world is networked"), GenerationWorld->GetNetMode() == NM_ListenServer);
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootEntityForParenting, true);
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				if (Children.Num() != 1)
				{
					return;
				}
				TestTrue(TEXT("Child is parented to the target entity"), Children[0]->GetParentNative() == RootEntityForParenting);
				TestFalse(TEXT("Child gets no external package in a game world"), Children[0]->IsPackageExternal());
				TestTrue(TEXT("Child stays in the game world's package"), Children[0]->GetPackage() == GenerationWorld->GetPackage());
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				TestNotNull(TEXT("Child resolves its packed mesh"), PackedMesh);
				TestTrue(TEXT("The packed mesh is a subobject of its entity"), PackedMesh != nullptr && PackedMesh->IsIn(Children[0]));
				TestEqual(TEXT("Every point was baked"), TotalInstances(Children), 2);

				ReleaseGenerated();
				TestNull(TEXT("Cleanup detaches the packed mesh entity"), Children[0]->GetParentNative());
				TestEqual(TEXT("The target entity has no child left"), RootEntityForParenting->GetEntities().Num(), 0);
			});

			It("BakesInAStandaloneGame", [this]()
			{
				UseGameWorld();
				TestTrue(TEXT("The game world is standalone"), GenerationWorld->GetNetMode() == NM_Standalone);
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();

				const TArray<verse::entity*> Children = GeneratedEntities();
				TestEqual(TEXT("One child"), Children.Num(), 1);
				TestEqual(TEXT("Every point was baked"), TotalInstances(Children), 2);
			});

			It("RefusesToBakeWhenTheOutputWouldReplicate", [this]()
			{
				UseGameWorld();
				GenerationWorld->NextURL = TEXT("?listen");
				TestTrue(TEXT("The game world is networked"), GenerationWorld->GetNetMode() == NM_ListenServer);
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				AddExpectedError(TEXT("Packed meshes generated at runtime are not replicated"), EAutomationExpectedErrorFlags::Contains, 1);
				Execute();

				TestEqual(TEXT("Nothing generated"), GeneratedEntities().Num(), 0);
				TestEqual(TEXT("The target entity gained no child"), RootEntityForParenting->GetEntities().Num(), 0);
			});
		});

		Describe("ScenePrimitives", [this]()
		{
			It("CleanupRemovesEveryBatchPrimitiveFromTheScene", [this]()
			{
				if (!CanCountScenePrimitives())
				{
					return;
				}

				const TArray<FPrimitiveComponentId> Ids = GenerateAndCaptureScenePrimitives();
				ReleaseGenerated();
				TestEqual(TEXT("No batch primitive left in the scene after cleanup"), CountScenePrimitives(Ids), 0);
			});

			It("RegenerateRemovesThePreviousBatchPrimitives", [this]()
			{
				if (!CanCountScenePrimitives())
				{
					return;
				}

				const TArray<FPrimitiveComponentId> FirstIds = GenerateAndCaptureScenePrimitives();
				ReleaseGenerated();
				Execute();
				TArray<verse::entity*> Children = GeneratedEntities();
				const TArray<FPrimitiveComponentId> SecondIds = Children.Num() == 1 ? ScenePrimitiveIdsOf(Children[0]) : TArray<FPrimitiveComponentId>();
				TestEqual(TEXT("No first-generation primitive left after regenerating"), CountScenePrimitives(FirstIds), 0);
				TestTrue(TEXT("The second generation has batch primitives"), SecondIds.Num() > 0);
				TestEqual(TEXT("Second generation is in the scene"), CountScenePrimitives(SecondIds), SecondIds.Num());
				ReleaseGenerated();
				TestEqual(TEXT("No second-generation primitive left after cleanup"), CountScenePrimitives(SecondIds), 0);
			});

			It("CleanupUnderAParentSavingOwnedEntitiesExternallyRemovesEveryBatchPrimitive", [this]()
			{
				if (!CanCountScenePrimitives())
				{
					return;
				}

				RootEntityForParenting = CreateParentingRootEntity(FName("PackedMeshPCGExternalRoot"));
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootEntityForParenting, true);
				Settings->RootEntity = TSoftObjectPtr<UObject>(RootEntityForParenting);
				const TArray<FPrimitiveComponentId> Ids = GenerateAndCaptureScenePrimitives(ParentingTestWorld->Scene);
				ReleaseGenerated();
				TestEqual(TEXT("No batch primitive left in the scene after cleanup"), CountScenePrimitives(Ids, ParentingTestWorld->Scene), 0);
			});

			It("EditorDeleteOfThePackedMeshEntityRemovesEveryBatchPrimitive", [this]()
			{
				if (!CanCountScenePrimitives())
				{
					return;
				}

				// The delete records a transaction this spec has to clear afterwards, which only an unattended run can
				// afford: an interactive session running the spec would lose its own undo history with it. Not
				// FApp::IsUnattended, which also holds whenever automation is running.
				if (!FParse::Param(FCommandLine::Get(), TEXT("Unattended")))
				{
					AddInfo(TEXT("Skipped outside an unattended run: this spec clears the undo history, which would also discard the history of this editor session"));
					return;
				}

				const TArray<FPrimitiveComponentId> Ids = GenerateAndCaptureScenePrimitives();
				TArray<verse::entity*> Children = GeneratedEntities();
				if (Children.Num() != 1)
				{
					return;
				}
				TArray<TNotNull<verse::entity*>> ToDelete = { Children[0] };
				UE::SceneGraphEditorUtil::FDeleteEntitiesActionOptions Options;
				Options.bWarnAboutReferences = false;
				TestTrue(TEXT("Delete action succeeded"), UE::SceneGraphEditorUtil::DeleteEntities_UIAction(ToDelete, Options));
				TestEqual(TEXT("No batch primitive left in the scene after deleting the packed mesh entity"), CountScenePrimitives(Ids), 0);

				// The delete action records an undo transaction; clearing the buffer keeps the deleted packed mesh entity and
				// its batch primitives from lingering as an undo-history reference after the spec ends.
				GEditor->ResetTransaction(FText::FromString(TEXT("PCGAddVersePackedMeshTests")));
			});
		});

		Describe("Persistence", [this]()
		{
			It("KeepsTheTemplateDescriptorsPawnIgnoringCollisionResponseAcrossASettingsSaveAndReload", [this]()
			{
				// A named profile alone would survive a reload through LoadProfileData; the explicit per-channel
				// override below is what invalidates the profile name and forces the transient response container
				// to be rebuilt from the serialized array, which is the path PostLoadFixup covers.
				TemplateDescriptor().bUseDefaultCollision = false;
				TemplateDescriptor().BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
				TemplateDescriptor().BodyInstance.SetResponseToChannel(ECC_Pawn, ECR_Ignore);

				static int32 SettingsCounter = 0;
				const FString SettingsPackageName = FString::Printf(TEXT("/Temp/PCGAddVersePackedMesh/Settings%d"), SettingsCounter++);
				const FString SettingsFilename = FPackageName::LongPackageNameToFilename(SettingsPackageName, TEXT(".uasset"));
				IFileManager::Get().Delete(*SettingsFilename, false, true, true);

				UPackage* SettingsPackage = CreatePackage(*SettingsPackageName);
				SettingsPackage->MarkAsFullyLoaded();
				Settings->Rename(TEXT("PackedMeshSettings"), SettingsPackage, REN_DontCreateRedirectors);
				Settings->SetFlags(RF_Public | RF_Standalone);

				// Guarantees the saved file and the authored package are gone however this It exits: a failed save,
				// a failed deliberate unload below, or an early return. bSettingsPackageUnloaded is set once the deliberate
				// unload below succeeds, so the happy path does not unload it a second time here.
				bool bSettingsPackageUnloaded = false;
				ON_SCOPE_EXIT
				{
					IFileManager::Get().Delete(*SettingsFilename, false, true, true);
					if (!bSettingsPackageUnloaded)
					{
						FText UnloadErrorMessage;
						UPackageTools::UnloadPackages({ SettingsPackage }, UnloadErrorMessage, /*bUnloadDirtyPackages*/ true);
					}
				};

				FSavePackageArgs SaveArgs;
				SaveArgs.TopLevelFlags = RF_Standalone;
				SaveArgs.bSlowTask = false;
				SaveArgs.bWarnOfLongFilename = false;
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(SettingsFilename), true);
				if (!TestTrue(TEXT("Settings asset saved"), UPackage::Save(SettingsPackage, Settings, *SettingsFilename, SaveArgs).IsSuccessful()))
				{
					return;
				}

				Settings = nullptr;
				FText ErrorMessage;
				if (!TestTrue(TEXT("Authored settings package unloaded"), UPackageTools::UnloadPackages({ SettingsPackage }, ErrorMessage, /*bUnloadDirtyPackages*/ true)))
				{
					return;
				}
				bSettingsPackageUnloaded = true;
				// Nothing else references the authored settings, so a genuine reload (not the still-resident object) is exercised below.
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
				if (!TestNull(TEXT("Authored settings package fully unloaded"), FindPackage(nullptr, *SettingsPackageName)))
				{
					return;
				}

				ReloadedSettingsPackage = LoadPackage(nullptr, *SettingsFilename, LOAD_None);
				if (!TestNotNull(TEXT("Settings reloaded"), ReloadedSettingsPackage))
				{
					return;
				}
				UPCGAddVersePackedMeshSettings* ReloadedSettings = FindObject<UPCGAddVersePackedMeshSettings>(ReloadedSettingsPackage, TEXT("PackedMeshSettings"));
				if (!TestNotNull(TEXT("Reloaded settings resolves"), ReloadedSettings))
				{
					return;
				}

				// Reset rebinds the harness to the reloaded object and re-seeds the "Settings" pin; AddCubePoints
				// below adds back the point data pin Reset just cleared.
				Settings = ReloadedSettings;
				TestData->Reset(ReloadedSettings);
				AddCubePoints({ FVector(0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				if (!TestEqual(TEXT("One child"), Children.Num(), 1))
				{
					return;
				}
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				if (!TestNotNull(TEXT("Child has a packed mesh"), PackedMesh) || !TestEqual(TEXT("One batch"), PackedMesh->Batches.Num(), 1))
				{
					return;
				}

				const FBodyInstance& Body = PackedMesh->Batches[0].Descriptor.BodyInstance;
				TestTrue(TEXT("Regenerated batch still blocks the default channel"), Body.GetResponseToChannel(ECC_WorldStatic) == ECR_Block);
				TestTrue(TEXT("Regenerated batch still ignores Pawn"), Body.GetResponseToChannel(ECC_Pawn) == ECR_Ignore);
			});
		});

		Describe("Duplication", [this]()
		{
			It("KeepsTheTemplateDescriptorsPawnIgnoringCollisionResponseAcrossAnEditorDuplicate", [this]()
			{
				// Convert to Standalone (PCGEditor.cpp), node copy/paste (UPCGGraph::AddNodeCopy), and PCG graph
				// Save As all reach the settings object through DuplicateObject; this exercises that path
				// directly instead of a save-and-reload round trip.
				//
				// DuplicateObject drops the transient response container of the template descriptor's BodyInstance
				// the same way any duplication does (FDuplicateDataWriter/Reader mark the archive persistent, which
				// makes FProperty::ShouldSerializeValue skip CPF_Transient properties). What restores it here is
				// PostLoad, not PostDuplicate: StaticDuplicateObjectEx calls ConditionalPostLoad on every
				// duplicated object, root or subobject, right after PostDuplicate, and this class's PostLoad
				// override already runs the mesh selector's PostLoadFixup, so it repairs itself with no
				// PostDuplicate override needed. UPackedMesh's own PostDuplicate override runs the identical
				// fixup for the same reason, just earlier in that same per-object sequence; its PostLoad override
				// would reach the same result on its own, the two are simply redundant with each other there.
				TemplateDescriptor().bUseDefaultCollision = false;
				TemplateDescriptor().BodyInstance.SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
				TemplateDescriptor().BodyInstance.SetResponseToChannel(ECC_Pawn, ECR_Ignore);

				UPCGAddVersePackedMeshSettings* DuplicatedSettings = DuplicateObject(Settings, nullptr);
				if (!TestNotNull(TEXT("Settings duplicated"), DuplicatedSettings))
				{
					return;
				}
				if (!TestTrue(TEXT("Duplicate is a distinct object"), DuplicatedSettings != Settings))
				{
					return;
				}

				// Reset rebinds the harness to the duplicate and re-seeds the "Settings" pin; AddCubePoints below
				// adds back the point data pin Reset just cleared.
				Settings = DuplicatedSettings;
				TestData->Reset(DuplicatedSettings);
				AddCubePoints({ FVector(0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				if (!TestEqual(TEXT("One child"), Children.Num(), 1))
				{
					return;
				}
				const UPackedMesh* PackedMesh = PackedMeshOf(Children[0]);
				if (!TestNotNull(TEXT("Child has a packed mesh"), PackedMesh) || !TestEqual(TEXT("One batch"), PackedMesh->Batches.Num(), 1))
				{
					return;
				}

				const FBodyInstance& Body = PackedMesh->Batches[0].Descriptor.BodyInstance;
				TestTrue(TEXT("Duplicated batch still blocks the default channel"), Body.GetResponseToChannel(ECC_WorldStatic) == ECR_Block);
				TestTrue(TEXT("Duplicated batch still ignores Pawn"), Body.GetResponseToChannel(ECC_Pawn) == ECR_Ignore);
			});
		});

		Describe("InstancedDefaultObjects", [this]()
		{
			It("BatchedAddWithIDODisabledOwnsAndOverridesTheSameAsTheSingularAddPath", [this]()
			{
				AddCubePoints({ FVector(100.0, 100.0, 0.0), FVector(1100.0, 100.0, 0.0), FVector(2100.0, 100.0, 0.0) });

				// With IDO.Enable off, AddConstructedEntities takes the batched AddEntities path plus a manual
				// SendOwnedEntitiesAddedEvent replay for the override bookkeeping a batched add otherwise skips;
				// every other spec in this file runs at the ambient CVar value, so this is the only coverage for
				// that path, so it restores the ambient value on exit.
				IConsoleVariable* IDOEnableCVar = IConsoleManager::Get().FindConsoleVariable(IDOEnableCVarName);
				if (!TestNotNull(TEXT("IDO.Enable console variable"), IDOEnableCVar))
				{
					return;
				}
				const bool bAmbientIDOEnable = IDOEnableCVar->GetBool();
				// Console priority: matches the tier PrefabTests uses so a lower-priority Set here is never silently
				// ignored by a preflight environment override.
				ON_SCOPE_EXIT
				{
					IDOEnableCVar->Set(bAmbientIDOEnable, ECVF_SetByConsole);
				};
				IDOEnableCVar->Set(false, ECVF_SetByConsole);
				Execute();
				TArray<verse::entity*> DisabledChildren = GeneratedEntities();
				TArray<EOverriddenPropertyOperation> DisabledOps;
				for (verse::entity* Child : DisabledChildren)
				{
					DisabledOps.Add(PCGEntityTestHelpers::OwnedEntityOverrideOperation(LevelEntity(), Child));
				}
				ReleaseGenerated();

				IDOEnableCVar->Set(true, ECVF_SetByConsole);
				Execute();
				TArray<verse::entity*> EnabledChildren = GeneratedEntities();
				TArray<EOverriddenPropertyOperation> EnabledOps;
				for (verse::entity* Child : EnabledChildren)
				{
					EnabledOps.Add(PCGEntityTestHelpers::OwnedEntityOverrideOperation(LevelEntity(), Child));
				}

				if (!TestEqual(TEXT("One packed mesh entity with IDO disabled"), DisabledChildren.Num(), 1))
				{
					return;
				}
				if (!TestEqual(TEXT("Batched add generates the same packed mesh entity count as the singular add"), DisabledChildren.Num(), EnabledChildren.Num()))
				{
					return;
				}
				for (const EOverriddenPropertyOperation Op : DisabledOps)
				{
					TestTrue(TEXT("Batched add records an Add override on the owned entities array"), Op == EOverriddenPropertyOperation::Add);
				}
				for (const EOverriddenPropertyOperation Op : EnabledOps)
				{
					TestTrue(TEXT("Singular add records an Add override on the owned entities array"), Op == EOverriddenPropertyOperation::Add);
				}
			});
		});

		Describe("Overridable", [this]()
		{
			// The build settings are authored on the node; nothing in a graph is expected to drive them.
			It("KeepsTheBuildSettingsOutOfTheOverridableParams", [this]()
			{
				const TArray<FPCGSettingsOverridableParam>& Params = Settings->OverridableParams();

				const bool bHasBuildSettingsParam = Params.ContainsByPredicate([](const FPCGSettingsOverridableParam& Param)
				{
					return !Param.PropertiesNames.IsEmpty() && Param.PropertiesNames[0] == FName("BuildSettings");
				});
				TestFalse(TEXT("No build settings field is overridable"), bHasBuildSettingsParam);
			});

			It("DoesNotExposeTheOverridesThatOnlyApplyToActorSpawning", [this]()
			{
				const TArray<FPCGSettingsOverridableParam>& Params = Settings->OverridableParams();

				auto HasParamNamed = [&Params](FName Name)
				{
					return Params.ContainsByPredicate([Name](const FPCGSettingsOverridableParam& Param)
					{
						return !Param.PropertiesNames.IsEmpty() && Param.PropertiesNames[0] == Name;
					});
				};

				TestFalse(TEXT("No target actor override, since the target is an entity"), HasParamNamed(FName("TargetActor")));
				TestFalse(TEXT("No animation sequence index override"), HasParamNamed(FName("SequenceIndexAttribute")));
				TestFalse(TEXT("No instanced component merge override"), HasParamNamed(FName("bAllowMergeDifferentDataInSameInstancedComponents")));
				TestTrue(TEXT("The root entity is overridable"), HasParamNamed(FName("RootEntity")));
			});
		});

		Describe("Selectors", [this]()
		{
			It("SimpleSelectorPlacesItsMeshAtEveryPoint", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				const FSoftObjectPath ConePath(TEXT("/Engine/BasicShapes/Cone.Cone"));
				FPCGMeshSelectorSimpleStruct& Selector = Settings->SetMeshSelector<FPCGMeshSelectorSimpleStruct>();
				Selector.Meshes.Add(ConePath);
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 3);
				TestEqual(TEXT("One batch for the one mesh"), PackedMesh->Batches.Num(), 1);
				if (PackedMesh->Batches.Num() == 1)
				{
					// The mesh attribute of the points names the cube, which this selector does not read.
					TestTrue(TEXT("The batch draws the mesh of the selector"), FSoftObjectPath(PackedMesh->Batches[0].Mesh) == ConePath);
				}
			});

			It("AttributeMaterialOverrideBakesIntoTheBatch", [this]()
			{
				UPCGBasePointData* Points = AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				// Not the WorldGridMaterial the cube already uses: an override equal to the slot default is baked as no override.
				const FSoftObjectPath MaterialPath(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
				Points->Metadata->CreateAttribute<FSoftObjectPath>(FName("Material"), MaterialPath, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
				FPCGMeshSelectorByAttributeStruct& Selector = SelectMeshByAttribute();
				Selector.bUseAttributeMaterialOverrides = true;
				Selector.MaterialOverrideAttributes.Add(FName("Material"));
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				// A point left on the mesh default material would split off into a batch of its own.
				TestEqual(TEXT("Every point shares one batch"), PackedMesh->Batches.Num(), 1);
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 3);
				if (PackedMesh->Batches.Num() != 1)
				{
					return;
				}

				const FPackedMeshBatch& Batch = PackedMesh->Batches[0];
				const int32 UniqueMaterialIndex = Batch.MaterialSlotToUniqueMaterial.IsEmpty() ? INDEX_NONE : Batch.MaterialSlotToUniqueMaterial[0];
				const UMaterialInterface* Material = PackedMesh->UniqueMaterials.IsValidIndex(UniqueMaterialIndex) ? PackedMesh->UniqueMaterials[UniqueMaterialIndex].Get() : nullptr;
				TestTrue(TEXT("The batch overrides its slot with the material attribute of the points"), Material != nullptr && FSoftObjectPath(Material) == MaterialPath);
			});

			It("InstancePackerBakesItsCustomDataForEveryInstance", [this]()
			{
				UPCGBasePointData* Points = AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				FPCGMetadataAttribute<float>* CustomAttribute = Points->Metadata->CreateAttribute<float>(FName("Custom"), 0.0f, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
				TPCGValueRange<int64> MetadataEntries = Points->GetMetadataEntryValueRange();
				for (int32 Index = 0; Index < MetadataEntries.Num(); ++Index)
				{
					Points->Metadata->InitializeOnSet(MetadataEntries[Index]);
					CustomAttribute->SetValue(MetadataEntries[Index], 1.0f + Index);
				}

				Settings->SetInstancePackerType(UPCGInstanceDataPackerByAttribute::StaticClass());
				UPCGInstanceDataPackerByAttribute* Packer = Cast<UPCGInstanceDataPackerByAttribute>(Settings->InstancePackerParameters);
				if (!TestNotNull(TEXT("By-attribute instance packer"), Packer))
				{
					return;
				}
				FPCGAttributePropertyInputSelector CustomDataSelector;
				CustomDataSelector.SetAttributeName(FName("Custom"));
				Packer->AttributeSelectors.Add(CustomDataSelector);
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 3);

				// The builder orders instances for locality, so the values are compared as a set.
				TArray<float> BakedValues;
				for (const FPackedMeshBatch& Batch : PackedMesh->Batches)
				{
					TestEqual(TEXT("One custom data float per instance"), Batch.NumCustomDataFloats, 1);
					BakedValues.Append(Batch.PerInstanceCustomData);
				}
				BakedValues.Sort();
				TestTrue(TEXT("Every instance carries the custom data of its own point"), BakedValues == TArray<float>({ 1.0f, 2.0f, 3.0f }));
			});

			// The static mesh spawner puts mirrored instances on a component of their own, drawn with reversed culling; a
			// mirrored point sharing a batch with the others would be drawn inside out.
			It("MirroredPointsBakeIntoAReverseCulledBatch", [this]()
			{
				UPCGBasePointData* Points = AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				TPCGValueRange<FTransform> Transforms = Points->GetTransformValueRange();
				Transforms[1].SetScale3D(FVector(-1.0, 1.0, 1.0));
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 3);
				if (!TestEqual(TEXT("Two batches, the mirrored point on its own"), PackedMesh->Batches.Num(), 2))
				{
					return;
				}
				const FPackedMeshBatch& MirroredBatch = PackedMesh->Batches[0].Descriptor.bReverseCulling ? PackedMesh->Batches[0] : PackedMesh->Batches[1];
				const FPackedMeshBatch& RegularBatch = PackedMesh->Batches[0].Descriptor.bReverseCulling ? PackedMesh->Batches[1] : PackedMesh->Batches[0];
				TestTrue(TEXT("The mirrored batch reverses culling"), MirroredBatch.Descriptor.bReverseCulling);
				TestFalse(TEXT("The other batch does not"), RegularBatch.Descriptor.bReverseCulling);
				TestEqual(TEXT("The mirrored batch holds the one mirrored point"), MirroredBatch.GetNumInstances(), 1);
				TestEqual(TEXT("The other batch holds the two other points"), RegularBatch.GetNumInstances(), 2);
			});
		});

		Describe("Capabilities", [this]()
		{
			It("DeclaresEntityAccessRatherThanActorAccess", [this]()
			{
				const EPCGNodeCapabilities Capabilities = Settings->GetNodeCapabilities();
				TestTrue(TEXT("Generates artifacts"), EnumHasAnyFlags(Capabilities, EPCGNodeCapabilities::GeneratesArtifacts));
				TestTrue(TEXT("Accesses entities, so restrictions that ban entity access filter it"), EnumHasAnyFlags(Capabilities, EPCGNodeCapabilities::AccessesEntities));
				TestFalse(TEXT("Does not access actors"), EnumHasAnyFlags(Capabilities, EPCGNodeCapabilities::AccessesActors));
				TestFalse(TEXT("Not editor only: the node also bakes at runtime"), EnumHasAnyFlags(Capabilities, EPCGNodeCapabilities::EditorOnly));
			});
		});

		Describe("Output", [this]()
		{
			It("ForwardsThePointsWithTheirMeshPathAndMeshBounds", [this]()
			{
				const TArray<FVector> Locations = { FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) };
				UPCGBasePointData* InputPoints = AddCubePoints(Locations);
				// Smaller than any mesh, so the bounds read back below can only come from the node.
				TPCGValueRange<FVector> InputBoundsMin = InputPoints->GetBoundsMinValueRange();
				TPCGValueRange<FVector> InputBoundsMax = InputPoints->GetBoundsMaxValueRange();
				for (int32 Index = 0; Index < Locations.Num(); ++Index)
				{
					InputBoundsMin[Index] = FVector(-1.0);
					InputBoundsMax[Index] = FVector(1.0);
				}
				Settings->OutAttributeName = FName("SpawnedMesh");
				Execute();

				TestEqual(TEXT("The points were also baked"), TotalInstances(GeneratedEntities()), Locations.Num());
				if (!TestEqual(TEXT("One point data on the output pin"), ForwardedPoints.Num(), 1))
				{
					return;
				}
				const UPCGBasePointData* Points = ForwardedPoints[0].Get();
				TestTrue(TEXT("The forwarded points are a copy the node made"), Points != InputPoints);
				if (!TestEqual(TEXT("Every input point is forwarded"), Points->GetNumPoints(), Locations.Num()))
				{
					return;
				}

				const UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				if (!TestNotNull(TEXT("Cube mesh"), Cube))
				{
					return;
				}
				const FBox CubeBounds = Cube->GetBoundingBox();

				FPCGAttributePropertyInputSelector MeshPathSelector;
				MeshPathSelector.SetAttributeName(FName("SpawnedMesh"));
				TArray<FSoftObjectPath> MeshPaths;
				TestTrue(TEXT("The forwarded points carry the mesh path attribute"), PCGAttributeAccessorHelpers::ExtractAllValues(Points, MeshPathSelector, MeshPaths, nullptr, EPCGAttributeAccessorFlags::AllowBroadcastAndConstructible));

				const TConstPCGValueRange<FTransform> Transforms = Points->GetConstTransformValueRange();
				const TConstPCGValueRange<FVector> BoundsMin = Points->GetConstBoundsMinValueRange();
				const TConstPCGValueRange<FVector> BoundsMax = Points->GetConstBoundsMaxValueRange();
				for (int32 Index = 0; Index < Locations.Num(); ++Index)
				{
					TestTrue(TEXT("Forwarded point keeps its location"), Transforms[Index].GetLocation().Equals(Locations[Index], 0.1));
					TestTrue(TEXT("Forwarded point names its mesh"), MeshPaths.IsValidIndex(Index) && MeshPaths[Index] == FSoftObjectPath(Cube));
					TestTrue(TEXT("Forwarded point takes the bounds of its mesh"), BoundsMin[Index].Equals(CubeBounds.Min, 0.1) && BoundsMax[Index].Equals(CubeBounds.Max, 0.1));
				}
			});

			It("ForwardsThePointsUntouchedWhenNothingCanBeGenerated", [this]()
			{
				Settings->RootEntity = TSoftObjectPtr<UObject>(FSoftObjectPath(TEXT("/Game/PackedMeshPCGTests/NotLoaded.NotLoaded:PersistentLevel.Entity")));
				UPCGBasePointData* InputPoints = AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				AddExpectedError(TEXT("is not loaded or is not an entity"), EAutomationExpectedErrorFlags::Contains, 1);
				Execute();

				TestEqual(TEXT("Nothing generated"), GeneratedEntities().Num(), 0);
				TestTrue(TEXT("The input point data is on the output pin as it came"), ForwardedPoints.Num() == 1 && ForwardedPoints[0].Get() == InputPoints);
			});
		});

		Describe("Loading", [this]()
		{
			It("WaitsForAMeshThatIsNotInMemoryInsteadOfLoadingItSynchronously", [this]()
			{
				// Meshes Verse exposes as basic shapes, which an automation run has little reason to have loaded already. The node
				// leaves out a mesh without a Verse class, so the first one that has a class and is still out of memory is used.
				const TCHAR* CandidatePaths[] =
				{
					TEXT("/Engine/BasicShapes/Cylinder.Cylinder"),
					TEXT("/Engine/BasicShapes/Plane.Plane"),
					TEXT("/VerseEngineAssets/Sphere.Sphere"),
					TEXT("/VerseEngineAssets/Cube.Cube")
				};
				FSoftObjectPath MeshPath;
				for (const TCHAR* CandidatePath : CandidatePaths)
				{
					const FSoftObjectPath Candidate(CandidatePath);
					if (Candidate.ResolveObject() == nullptr && FAssetComponentHelpers::FindAssetComponentChildClassForAssetPath(Candidate.GetAssetPath()).Get() != nullptr)
					{
						MeshPath = Candidate;
						break;
					}
				}
				if (MeshPath.IsNull())
				{
					AddInfo(TEXT("Skipped: every candidate mesh is already in memory or has no Verse class in this editor, so there is no load to wait for"));
					return;
				}

				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) }, MeshPath);
				Execute();

				TestEqual(TEXT("The element paused once for the load"), NumAsyncLoadWaits, 1);
				TestNotNull(TEXT("The mesh is in memory once the element is done"), MeshPath.ResolveObject());

				TArray<verse::entity*> Children = GeneratedEntities();
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestNotNull(TEXT("One child with a packed mesh"), PackedMesh);
				if (PackedMesh == nullptr)
				{
					return;
				}
				TestEqual(TEXT("Every point placed"), PackedMesh->GetNumInstances(), 2);
				TestTrue(TEXT("The batch draws the loaded mesh"), PackedMesh->Batches.Num() == 1 && FSoftObjectPath(PackedMesh->Batches[0].Mesh) == MeshPath);
			});
		});

		// A packed mesh made with default node settings must have collision, like Spawn Static Mesh Entities.
		Describe("Collision", [this]()
		{
			It("ANodeLeftAtItsDefaultsBlocksAPawnSweep", [this]()
			{
				// Use the selector a new node starts with, and only set its mesh.
				FPCGMeshSelectorSimpleStruct* Selector = Settings->MeshSelector.GetMutablePtr<FPCGMeshSelectorSimpleStruct>();
				TestNotNull(TEXT("A new node selects its meshes with the simple selector"), Selector);
				if (Selector == nullptr)
				{
					return;
				}
				Selector->Meshes.Add(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")));
				AddPoints({ FVector(0.0), FVector(400.0, 0.0, 0.0) });
				Execute();

				TestEqual(TEXT("One child"), GeneratedEntities().Num(), 1);
				TestTrue(TEXT("A pawn sweep onto the first cube is blocked"), IsPawnSweepBlockedAtTheOrigin());
			});

			// Changing the selector creates a new descriptor, which must have collision by default too.
			It("ANodeSwitchedToAnotherSelectorBlocksAPawnSweep", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(400.0, 0.0, 0.0) });
				Execute();

				TestEqual(TEXT("One child"), GeneratedEntities().Num(), 1);
				TestTrue(TEXT("A pawn sweep onto the first cube is blocked"), IsPawnSweepBlockedAtTheOrigin());
			});

			It("ATemplateDescriptorWithoutCollisionLetsAPawnSweepThrough", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(400.0, 0.0, 0.0) });
				TemplateDescriptor().bUseDefaultCollision = false;
				TemplateDescriptor().BodyInstance.SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
				Execute();

				TestEqual(TEXT("One child"), GeneratedEntities().Num(), 1);
				TestFalse(TEXT("A pawn sweep onto the first cube goes through"), IsPawnSweepBlockedAtTheOrigin());
			});
		});

		// Spawn Static Mesh Entities and this node take these flags from descriptors of different types.
		// With default settings, both nodes must give the same result.
		Describe("Defaults", [this]()
		{
			It("ANodeLeftAtItsDefaultsRendersTheWaySpawnStaticMeshEntitiesDoes", [this]()
			{
				FPCGMeshSelectorSimpleStruct* Selector = Settings->MeshSelector.GetMutablePtr<FPCGMeshSelectorSimpleStruct>();
				TestNotNull(TEXT("A new node selects its meshes with the simple selector"), Selector);
				if (Selector == nullptr)
				{
					return;
				}
				Selector->Meshes.Add(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")));
				AddPoints({ FVector(0.0) });
				Execute();

				TArray<verse::entity*> Children = GeneratedEntities();
				const verse::mesh_component* MeshComponent = Children.Num() == 1 ? Children[0]->GetComponentByType<verse::mesh_component>() : nullptr;
				const UPackedMesh* PackedMesh = Children.Num() == 1 ? PackedMeshOf(Children[0]) : nullptr;
				TestTrue(TEXT("One child with a packed mesh of one batch"), MeshComponent != nullptr && PackedMesh != nullptr && PackedMesh->Batches.Num() == 1);
				if (MeshComponent == nullptr || PackedMesh == nullptr || PackedMesh->Batches.Num() != 1)
				{
					return;
				}

				// The final settings of the batch, after the component's own settings are applied.
				FSoftISMComponentDescriptor Effective;
				UE::SceneGraph::PackedMesh::ComputeEffectiveDescriptor(*MeshComponent, PackedMesh->Batches[0].Descriptor, Effective);

				const FPCGMeshEntityComponentDescriptor StaticMeshDefaults;
				TestEqual(TEXT("Collidable"), MeshComponent->IsCollidable(), StaticMeshDefaults.bCollidable);
				TestEqual(TEXT("Queryable"), MeshComponent->IsQueryable(Eaccessor{}), StaticMeshDefaults.bQueryable);
				TestEqual(TEXT("Visible"), static_cast<bool>(Effective.bVisible), StaticMeshDefaults.bVisible);
				TestEqual(TEXT("Hidden in game"), static_cast<bool>(Effective.bHiddenInGame), StaticMeshDefaults.bHiddenInGame);
				TestEqual(TEXT("Cast shadow"), static_cast<bool>(Effective.bCastShadow), StaticMeshDefaults.bCastShadow);
				TestEqual(TEXT("Cast shadow as two sided"), static_cast<bool>(Effective.bCastShadowAsTwoSided), StaticMeshDefaults.bCastShadowAsTwoSided);
				TestEqual(TEXT("Cast hidden shadow"), static_cast<bool>(Effective.bCastHiddenShadow), StaticMeshDefaults.bCastHiddenShadow);
				TestEqual(TEXT("Affect dynamic indirect lighting"), static_cast<bool>(Effective.bAffectDynamicIndirectLighting), StaticMeshDefaults.bAffectDynamicIndirectLighting);
				TestEqual(TEXT("Affect indirect lighting while hidden"), static_cast<bool>(Effective.bAffectDynamicIndirectLightingWhileHidden), StaticMeshDefaults.bAffectIndirectLightingWhileHidden);
				TestEqual(TEXT("Receives decals"), static_cast<bool>(Effective.bReceivesDecals), StaticMeshDefaults.bReceivesDecals);
				TestEqual(TEXT("Translucency sort priority"), static_cast<int64>(Effective.TranslucencySortPriority), StaticMeshDefaults.TranslucencySortPriority);

				// There is no per-batch flag for this one. Check the component flag, and that the descriptor sets no cull distance.
				TestEqual(TEXT("Never distance cull"), MeshComponent->GetNeverDistanceCull(), StaticMeshDefaults.bNeverDistanceCull);
				TestTrue(TEXT("No instance cull distance"), Effective.InstanceStartCullDistance == 0 && Effective.InstanceEndCullDistance == 0);
			});
		});

		Describe("AssetLifecycle", [this]()
		{
			It("SoftRegenerateReusesTheExistingEntityAndPackedMeshPackageInPlace", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0), FVector(400.0, 0.0, 0.0) });
				Execute();

				TArray<verse::entity*> FirstEntities = GeneratedEntities();
				UPackedMesh* FirstPackedMesh = FirstEntities.Num() == 1 ? PackedMeshOf(FirstEntities[0]) : nullptr;
				if (!TestNotNull(TEXT("First packed mesh"), FirstPackedMesh))
				{
					return;
				}
				UPackage* FirstPackage = FirstPackedMesh->GetPackage();
				const FGuid FirstBuildId = FirstPackedMesh->BuildId;

				// Simulate PCG's regenerate cycle: soft cleanup -> execute with updated points -> cleanup unused.
				FPCGManagedResourceContainerHelper Helper(TestData->TestPCGComponent);
				Helper.Cleanup(/*bReleaseManagedResources=*/false);
				const TArray<UPCGManagedEntities*> AfterSoftCleanup = ManagedEntities();
				if (TestEqual(TEXT("Soft cleanup keeps the managed resource for reuse"), AfterSoftCleanup.Num(), 1))
				{
					TestTrue(TEXT("Managed resource is marked unused during regenerate"), AfterSoftCleanup[0]->IsMarkedUnused());
				}

				TestData->InputData.TaggedData.RemoveAll([](const FPCGTaggedData& Tagged) { return Tagged.Pin == PCGPinConstants::DefaultInputLabel; });
				AddCubePoints({ FVector(1000.0, 0.0, 0.0), FVector(1400.0, 0.0, 0.0) });
				Execute();
				Helper.CleanupUnusedManagedResources();

				TArray<verse::entity*> SecondEntities = GeneratedEntities();
				UPackedMesh* SecondPackedMesh = SecondEntities.Num() == 1 ? PackedMeshOf(SecondEntities[0]) : nullptr;
				TestEqual(TEXT("Still one managed resource after regenerate"), ManagedEntities().Num(), 1);
				TestFalse(TEXT("Reused resource is no longer marked unused"), ManagedEntities()[0]->IsMarkedUnused());
				TestEqual(TEXT("Same entity reused in place"), SecondEntities.Num() == 1 ? SecondEntities[0] : nullptr, FirstEntities[0]);
				TestEqual(TEXT("Same UPackedMesh object rebuilt in place"), SecondPackedMesh, FirstPackedMesh);
				TestEqual(TEXT("Same UPackage reused in place"), SecondPackedMesh ? SecondPackedMesh->GetPackage() : nullptr, FirstPackage);
				if (SecondPackedMesh != nullptr)
				{
					TestEqual(TEXT("Updated instance count baked in place"), SecondPackedMesh->GetNumInstances(), 2);
					TestNotEqual(TEXT("RebuildInPlace assigns a fresh BuildId"), SecondPackedMesh->BuildId, FirstBuildId);
				}
				const FVector NewEntityLocation = UE::SceneGraphAPI::GetGlobalFTransform(SecondEntities[0]).GetLocation();
				TestTrue(TEXT("Reused entity moved to the new bounds center"), NewEntityLocation.Equals(FVector(1200.0, 0.0, 0.0), 1.0));
			});

			It("SoftRegenerateWithNothingToBakeReleasesTheUnusedResource", [this]()
			{
				AddCubePoints({ FVector(0.0), FVector(200.0, 0.0, 0.0) });
				Execute();
				TestEqual(TEXT("One child initially"), GeneratedEntities().Num(), 1);

				FPCGManagedResourceContainerHelper Helper(TestData->TestPCGComponent);
				Helper.Cleanup(/*bReleaseManagedResources=*/false);

				TestData->InputData.TaggedData.RemoveAll([](const FPCGTaggedData& Tagged) { return Tagged.Pin == PCGPinConstants::DefaultInputLabel; });
				AddCubePoints({ FVector(0.0) });
				TemplateDescriptor().bIsEditorOnly = true;
				AddExpectedMessage(TEXT("nothing to build"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				AddExpectedMessage(TEXT("No instance can be baked into a packed mesh"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				Execute();
				Helper.CleanupUnusedManagedResources();

				TestEqual(TEXT("Unused managed resource removed after cleanup"), ManagedEntities().Num(), 0);
				TestEqual(TEXT("Generated entity removed from managed list"), GeneratedEntities().Num(), 0);
				TestEqual(TEXT("Generated entity removed from level"), LevelEntity()->GetEntities().Num(), 0);
			});

			It("HardReleaseOnSavedAssetDefersDeletionToSaveAndSupportsUndo", [this]()
			{
				if (!FParse::Param(FCommandLine::Get(), TEXT("Unattended")))
				{
					AddInfo(TEXT("Skipped outside an unattended run: this spec resets the undo history"));
					return;
				}
				const FString MountPoint = TEXT("/PCGPackedMeshLifecycleTest/");
				const FString DiskRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Temp/PCGPackedMeshLifecycleTest/"));
				IFileManager::Get().MakeDirectory(*DiskRoot, true);
				FPackageName::RegisterMountPoint(MountPoint, DiskRoot);

				static int32 SavedAssetCounter = 0;
				const FString PackageName = FString::Printf(TEXT("%sSavedPackedMesh_%d"), *MountPoint, SavedAssetCounter++);
				const FString PackageFilename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
				UPackage* AssetPackage = CreatePackage(*PackageName);

				ON_SCOPE_EXIT
				{
					GEditor->ResetTransaction(FText::FromString(TEXT("PCGAddVersePackedMeshTests")));
					if (AssetPackage != nullptr)
					{
						AssetPackage->SetDirtyFlag(false);
						FText UnloadError;
						UPackageTools::UnloadPackages({ AssetPackage }, UnloadError, /*bUnloadDirtyPackages=*/true);
					}
					IFileManager::Get().Delete(*PackageFilename, false, true, true);
					IFileManager::Get().DeleteDirectory(*DiskRoot, false, true);
					FPackageName::UnRegisterMountPoint(MountPoint, DiskRoot);
				};

				if (!TestNotNull(TEXT("Created asset package"), AssetPackage))
				{
					return;
				}
				AssetPackage->MarkAsFullyLoaded();

				UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				FPackedMeshBuildInput BuildInput;
				FPackedMeshBuildInput::FInstance& Instance = BuildInput.Instances.AddDefaulted_GetRef();
				Instance.Mesh = CubeMesh;
				Instance.Transform = FTransform::Identity;

				UPackedMesh* SavedPackedMesh = FPackedMeshBuilder::Build(BuildInput, AssetPackage, *FPackageName::GetShortName(PackageName));
				if (!TestNotNull(TEXT("Built saved packed mesh"), SavedPackedMesh))
				{
					return;
				}
				SavedPackedMesh->SetFlags(RF_Public | RF_Standalone);

				FSavePackageArgs SaveArgs;
				SaveArgs.TopLevelFlags = RF_Standalone;
				SaveArgs.bSlowTask = false;
				SaveArgs.bWarnOfLongFilename = false;
				if (!TestTrue(TEXT("Saved packed mesh to disk"), UPackage::Save(AssetPackage, SavedPackedMesh, *PackageFilename, SaveArgs).IsSuccessful()))
				{
					return;
				}
				AssetPackage->SetDirtyFlag(false);

				UPCGManagedEntities* Managed = NewObject<UPCGManagedEntities>(TestData->TestPCGComponent);
				Managed->RootEntity = LevelEntity();
				Managed->GeneratedAssets.Emplace(SavedPackedMesh);

				{
					FScopedTransaction Transaction(FText::FromString(TEXT("PCG Release Saved PackedMesh")));
					TSet<TSoftObjectPtr<AActor>> UnusedActors;
					Managed->Release(/*bHardRelease=*/true, UnusedActors);
				}

				TestTrue(TEXT("Saved .uasset remains on disk until Save"), FPackageName::DoesPackageExist(PackageName));
				TestTrue(TEXT("Package is marked dirty for Save to delete"), AssetPackage->IsDirty());
				TestTrue(TEXT("Package is empty so FileHelpers will delete it on Save"), UPackage::IsEmptyPackage(AssetPackage));

				TestTrue(TEXT("Undo succeeded"), GEditor->UndoTransaction());
				TestFalse(TEXT("Undo restores the packed mesh so the package is no longer empty"), UPackage::IsEmptyPackage(AssetPackage));
				TestTrue(TEXT("Undo restores RF_Public and RF_Standalone"), SavedPackedMesh->HasAllFlags(RF_Public | RF_Standalone));

				TestTrue(TEXT("Redo succeeded"), GEditor->RedoTransaction());
				TestTrue(TEXT("Redo re-empties the package for Save deletion"), UPackage::IsEmptyPackage(AssetPackage));
				TestTrue(TEXT("Redo keeps package dirty"), AssetPackage->IsDirty());
			});

			It("EditorDeleteOfEntityDefersDeletionOfOwnedPackedMeshAndLeavesSharedUntouched", [this]()
			{
				if (!FParse::Param(FCommandLine::Get(), TEXT("Unattended")))
				{
					AddInfo(TEXT("Skipped outside an unattended run: this spec resets the undo history"));
					return;
				}
				const FString MountPoint = TEXT("/PCGPackedMeshEntityDeleteTest/");
				const FString DiskRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Temp/PCGPackedMeshEntityDeleteTest/"));
				IFileManager::Get().MakeDirectory(*DiskRoot, true);
				FPackageName::RegisterMountPoint(MountPoint, DiskRoot);

				static int32 DeleteTestCounter = 0;
				const int32 RunId = DeleteTestCounter++;
				const FString OwnedPkgName = FString::Printf(TEXT("%sOwnedPackedMesh_%d"), *MountPoint, RunId);
				const FString SharedPkgName = FString::Printf(TEXT("%sSharedPackedMesh_%d"), *MountPoint, RunId);
				const FString OwnedFilename = FPackageName::LongPackageNameToFilename(OwnedPkgName, FPackageName::GetAssetPackageExtension());
				const FString SharedFilename = FPackageName::LongPackageNameToFilename(SharedPkgName, FPackageName::GetAssetPackageExtension());

				UPackage* OwnedPackage = CreatePackage(*OwnedPkgName);
				UPackage* SharedPackage = CreatePackage(*SharedPkgName);

				ON_SCOPE_EXIT
				{
					GEditor->ResetTransaction(FText::FromString(TEXT("PCGAddVersePackedMeshTests")));
					TArray<UPackage*> PackagesToUnload;
					if (OwnedPackage != nullptr)
					{
						OwnedPackage->SetDirtyFlag(false);
						PackagesToUnload.Add(OwnedPackage);
					}
					if (SharedPackage != nullptr)
					{
						SharedPackage->SetDirtyFlag(false);
						PackagesToUnload.Add(SharedPackage);
					}
					if (!PackagesToUnload.IsEmpty())
					{
						FText UnloadError;
						UPackageTools::UnloadPackages(PackagesToUnload, UnloadError, /*bUnloadDirtyPackages=*/true);
					}
					IFileManager::Get().Delete(*OwnedFilename, false, true, true);
					IFileManager::Get().Delete(*SharedFilename, false, true, true);
					IFileManager::Get().DeleteDirectory(*DiskRoot, false, true);
					FPackageName::UnRegisterMountPoint(MountPoint, DiskRoot);
				};

				if (!TestNotNull(TEXT("Created owned package"), OwnedPackage) || !TestNotNull(TEXT("Created shared package"), SharedPackage))
				{
					return;
				}
				OwnedPackage->MarkAsFullyLoaded();
				SharedPackage->MarkAsFullyLoaded();

				UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
				FPackedMeshBuildInput BuildInput;
				FPackedMeshBuildInput::FInstance& Instance = BuildInput.Instances.AddDefaulted_GetRef();
				Instance.Mesh = CubeMesh;
				Instance.Transform = FTransform::Identity;

				UPackedMesh* OwnedPackedMesh = FPackedMeshBuilder::Build(BuildInput, OwnedPackage, *FPackageName::GetShortName(OwnedPkgName));
				UPackedMesh* SharedPackedMesh = FPackedMeshBuilder::Build(BuildInput, SharedPackage, *FPackageName::GetShortName(SharedPkgName));
				if (!TestNotNull(TEXT("Built owned packed mesh"), OwnedPackedMesh) || !TestNotNull(TEXT("Built shared packed mesh"), SharedPackedMesh))
				{
					return;
				}
				OwnedPackedMesh->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
				SharedPackedMesh->SetFlags(RF_Public | RF_Standalone | RF_Transactional);

				auto SpawnEntityWithPackedMesh = [this](FName Name, UPackedMesh* PackedMesh) -> verse::entity*
				{
					verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(GenerationWorld).SetEntityName(Name));
					verse::mesh_component* MeshComp = UE::SceneGraphAPI::ConstructComponent<verse::mesh_component>(Entity);
					verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComp, NAME_None, RF_Transactional);
					Wrapper->SetAssetPath(PackedMesh->GetPathName());
					MeshComp->Mesh.Init(Wrapper, MeshComp);
					UE::SceneGraphAPI::AddComponent(Entity, MeshComp);
					return Entity;
				};

				verse::entity* OwnedEntity = SpawnEntityWithPackedMesh(TEXT("OwnedPackedMeshEntity"), OwnedPackedMesh);
				verse::entity* SharedEntity = SpawnEntityWithPackedMesh(TEXT("SharedPackedMeshEntity"), SharedPackedMesh);

				OwnedPackedMesh->OwnerEntity = FSoftObjectPath(OwnedEntity);
				// SharedPackedMesh->OwnerEntity stays empty (reusable asset).

				FSavePackageArgs SaveArgs;
				SaveArgs.TopLevelFlags = RF_Standalone;
				SaveArgs.bSlowTask = false;
				SaveArgs.bWarnOfLongFilename = false;
				if (!TestTrue(TEXT("Saved owned packed mesh"), UPackage::Save(OwnedPackage, OwnedPackedMesh, *OwnedFilename, SaveArgs).IsSuccessful())
					|| !TestTrue(TEXT("Saved shared packed mesh"), UPackage::Save(SharedPackage, SharedPackedMesh, *SharedFilename, SaveArgs).IsSuccessful()))
				{
					return;
				}
				OwnedPackage->SetDirtyFlag(false);
				SharedPackage->SetDirtyFlag(false);

				{
					FScopedTransaction Transaction(FText::FromString(TEXT("Delete PackedMesh Entities")));
					TArray<TNotNull<verse::entity*>> ToDelete = { OwnedEntity, SharedEntity };
					UE::SceneGraphEditorUtil::FDeleteEntitiesActionOptions Options;
					Options.bWarnAboutReferences = false;
					TestTrue(TEXT("Delete action succeeded"), UE::SceneGraphEditorUtil::DeleteEntities_UIAction(ToDelete, Options));
				}

				TestTrue(TEXT("Owned .uasset remains on disk until Save"), FPackageName::DoesPackageExist(OwnedPkgName));
				TestTrue(TEXT("Owned package is marked dirty for Save deletion"), OwnedPackage->IsDirty());
				TestTrue(TEXT("Owned package is empty so FileHelpers deletes it on Save"), UPackage::IsEmptyPackage(OwnedPackage));

				TestFalse(TEXT("Shared packed mesh package is NOT emptied"), UPackage::IsEmptyPackage(SharedPackage));
				TestTrue(TEXT("Shared packed mesh keeps RF_Public and RF_Standalone"), SharedPackedMesh->HasAllFlags(RF_Public | RF_Standalone));

				TestTrue(TEXT("Undo succeeded"), GEditor->UndoTransaction());
				TestFalse(TEXT("Undo restores owned packed mesh so package is no longer empty"), UPackage::IsEmptyPackage(OwnedPackage));
				TestTrue(TEXT("Undo restores RF_Public and RF_Standalone on owned packed mesh"), OwnedPackedMesh->HasAllFlags(RF_Public | RF_Standalone));

				TestTrue(TEXT("Redo succeeded"), GEditor->RedoTransaction());
				TestTrue(TEXT("Redo re-empties owned package"), UPackage::IsEmptyPackage(OwnedPackage));
			});
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
