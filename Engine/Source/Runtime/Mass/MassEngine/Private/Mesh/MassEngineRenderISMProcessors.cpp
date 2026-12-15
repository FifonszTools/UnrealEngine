// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassEngineRenderISMProcessors.h"

#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityFragments.h"
#include "MassEngineTypes.h"
#include "Mass/ExecutionContext.h"
#include "MassDestroyRenderStateContext.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEngineRenderPoseUtils.h"
#include "MassEngineSceneUtils.h"
#include "MassSignalSubsystem.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassEngineMeshRenderPoseUtils.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "Mesh/MassISMRenderStateHelper.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Mesh/MassStaticMeshRenderStateHelper.h"
#include "Mesh/MassStaticMeshRenderStateBinding.h"
#include "Misc/HashBuilder.h"
#include "Misc/Optional.h"
#include "StaticMeshComponentHelper.h"
#include "UObject/ObjectKey.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEngineRenderISMProcessors)

namespace UE::MassEngine::Mesh
{
	static bool bISMRequireMaterialUsageFlags = true;
	static FAutoConsoleVariableRef CVarISMRequireMaterialUsageFlags(
		TEXT("mass.rendering.ISMRequireMaterialUsageFlags"),
		bISMRequireMaterialUsageFlags,
		TEXT("When true, meshes whose materials lack the InstancedStaticMeshes usage flag opt out of auto-ISM batching and render per entity, instead of batching and silently drawing the default material in game sessions.")
		TEXT(" Consulted when an entity enters the scene: flipping it at runtime only affects entities processed afterwards."));

	// One warning per offending material object, exactly as the predicate reported it (a slot material or its Nanite override).
	// The unsynchronized ledger is game-thread-only, guaranteed by the batching processor's bRequiresGameThreadExecution (base ctor).
	static void WarnOnceMaterialUnsupportedForISM(TNotNull<const UMaterialInterface*> Material, TNotNull<const UStaticMesh*> StaticMesh)
	{
		static TSet<FObjectKey> WarnedMaterials;
		bool bAlreadyWarned = false;
		WarnedMaterials.Add(FObjectKey(Material), &bAlreadyWarned);
		if (bAlreadyWarned)
		{
			return;
		}

		const UMaterialInterface* OffendingMaterial = Material;
		UE_LOGF(LogMassEngine, Warning,
			"Material '%ls' (base material '%ls') on mesh '%ls' is missing the InstancedStaticMeshes usage flag: the mesh renders per entity instead of auto-ISM batching."
			" Enable Used with Instanced Static Meshes on the material - or clear the instance's usage flag override - and resave it to restore batching.",
			*OffendingMaterial->GetPathName(), *GetPathNameSafe(OffendingMaterial->GetMaterial_Concurrent()), *StaticMesh->GetPathName());
	}

	// Returns true when this tombstone removed the group's last live instance, i.e. the caller must defer destruction of the ISM group entity.
	static bool DecrementLiveInstanceCount(FMassRenderISMFragment& ISMDescFragment)
	{
		if (!ensureMsgf(ISMDescFragment.NumLiveInstances > 0, TEXT("ISM group live-instance count underflow: tombstoning more slots than were ever live")))
		{
			return false;
		}
		--ISMDescFragment.NumLiveInstances;
		return ISMDescFragment.NumLiveInstances == 0;
	}

	// Cull mode is per draw, not per instance (GPU scene only flips normals for a negative determinant), so mirrored
	// instances batch into their own group with reversed culling; both batching passes must agree on this test.
	// Tested on the drawn transform, since that is the matrix the instance slot holds.
	static bool IsMirrored(const FTransform& RenderTransform)
	{
		return RenderTransform.GetDeterminant() < 0.0;
	}

	// The mirrored group only earns its extra proxy when a section actually back-face culls, so a mesh whose every
	// resolved section material is two-sided keeps its mirrored instances in the main group. A null slot resolves to
	// the (one-sided) default material. Resolution mirrors DoMeshMaterialsSupportISMRendering (override slot when set,
	// asset slot otherwise); both batching passes derive it from the same shared fragments, so they agree without a ledger.
	static bool MeshBackFaceCulls(const FMassStaticMeshFragment& StaticMeshFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment)
	{
		const UStaticMesh* StaticMesh = StaticMeshFragment.Mesh.Get();
		if (!StaticMesh)
		{
			return true;
		}

		const TConstArrayView<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials =
			OverrideMaterialsFragment ? OverrideMaterialsFragment->OverrideMaterials : TConstArrayView<TWeakObjectPtr<UMaterialInterface>>();
		const TArray<FStaticMaterial>& StaticMaterials = StaticMesh->GetStaticMaterials();
		if (StaticMaterials.Num() == 0)
		{
			return true;
		}

		for (int32 SlotIndex = 0; SlotIndex < StaticMaterials.Num(); ++SlotIndex)
		{
			const UMaterialInterface* OverrideMaterial = OverrideMaterials.IsValidIndex(SlotIndex) ? OverrideMaterials[SlotIndex].Get() : nullptr;
			const UMaterialInterface* Material = OverrideMaterial ? OverrideMaterial : StaticMaterials[SlotIndex].MaterialInterface.Get();
			if (!Material || !Material->IsTwoSided())
			{
				return true;
			}
		}
		return false;
	}

	// Tombstones the entity's slot and severs the entity-to-slot link; every removal site must go through here so the steps stay in lockstep.
	// Returns true when this removed the group's last live instance, i.e. the caller must defer destruction of the ISM group entity.
	static bool TombstoneInstance(FMassRenderISMFragment& ISMDescFragment, FMassRenderISMInstanceFragment& ISMInstanceFragment)
	{
		checkf(ISMDescFragment.PerInstanceSMData.IsValidIndex(ISMInstanceFragment.InstanceIndex), TEXT("The entity is out of sync with its instance"));
		ISMDescFragment.PerInstanceSMData[ISMInstanceFragment.InstanceIndex] = GetTombstoneMatrix();
#if WITH_EDITOR
		// A dead slot must not stay pickable: BuildInstanceData and UpdateInstances both pack a zero-color placeholder for nulled slots,
		// keeping editor data aligned with instance ordinals while denying picking a typed-element handle.
		if (ISMDescFragment.PerInstanceHitProxy.IsValidIndex(ISMInstanceFragment.HitProxyIndex))
		{
			ISMDescFragment.PerInstanceHitProxy[ISMInstanceFragment.HitProxyIndex] = nullptr;
		}
#endif // WITH_EDITOR
		ISMInstanceFragment.InstanceIndex = INDEX_NONE;
		return DecrementLiveInstanceCount(ISMDescFragment);
	}

	// Rebuilds a group's bounds from its live instances; the walk is proportional to the group size, so callers must coalesce.
	// Must run before the proxy is refreshed, since UpdateInstances publishes these bounds through BuildSceneDesc.
	// The rebuild-before-create half of that contract is discharged by UMassCreateRenderStateProcessor instead.
	static void RefreshGroupBounds(const FMassEntityView& GroupView)
	{
		const FMassRenderISMFragment& ISMDescFragment = GroupView.GetFragmentData<FMassRenderISMFragment>();
		FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GroupView.GetFragmentData<FMassRenderPrimitiveFragment>();

		// The world bounds sit where the group is rendered.
		const FTransform GroupTransform = GroupView.GetFragmentDataPtr<FTransformFragment>() != nullptr
			? GetMeshRenderTransform(GroupView)
			: ISMDescFragment.GroupTransform;
		CalculateInstancedStaticMeshBounds(FTransformFragment(GroupTransform), ISMDescFragment, RenderPrimitiveFragment.LocalBounds
			, RenderPrimitiveFragment.WorldBounds);
	}
}

//----------------------------------------------------------------------//
// UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor
//----------------------------------------------------------------------//
UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor::UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
{
	bRequiresGameThreadExecution = true; // @todo revisit if the execution is required on game thread
	// A dedicated server world presents nothing, so auto-ISM groups built there would never be rendered.
	// A listen server world carries the Client flag and keeps the pass.
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Standalone | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::EditorWorld);
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Setup);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::SetupRenderState;
}

void UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	UE::MassEngine::RenderPose::AddRequirements(EntityQuery);
	UE::MassEngine::Mesh::AddMeshRenderTransformOverrideRequirement(EntityQuery);
	UE::MassEngine::RenderState::ConfigureStaticMeshAuthoredRequirements(EntityQuery);
	// An instance never carries its own primitive render state.
	// That lives on the group entity this pass creates.
	EntityQuery.AddRequirement<FMassRenderPrimitiveFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::None);
	EntityQuery.AddRequirement<FMassPrimitiveRenderStateFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassRenderISMCandidateTag>(EMassFragmentPresence::All);
	EntityQuery.AddConstSharedRequirement<FMassRenderISMLinkFragment>(EMassFragmentPresence::None);
	EntityQuery.AddRequirement<FMassRenderISMInstanceFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::None);
	EntityQuery.AddConstSharedRequirement<FMassISMGroupingFragment>(EMassFragmentPresence::Optional);

	using UE::MassEngine::Mesh::CreateISMGroupArchetype;
	using UE::MassEngine::Mesh::EISMGroupArchetypeFlags;
	using UE::MassEngine::Mesh::MakeISMGroupComposition;

	ISMEntityComposition = MakeISMGroupComposition(EISMGroupArchetypeFlags::None);
	ISMEntityArchetype = CreateISMGroupArchetype(*EntityManager, EISMGroupArchetypeFlags::None);
	ProcessorEntityCreationRequirements.AddCreatedArchetype(ISMEntityComposition);

	ISMEntityCompositionWithMaterialOverrides = MakeISMGroupComposition(EISMGroupArchetypeFlags::MaterialOverrides);
	ISMEntityArchetypeWithMaterialOverrides = CreateISMGroupArchetype(*EntityManager, EISMGroupArchetypeFlags::MaterialOverrides);
	ProcessorEntityCreationRequirements.AddCreatedArchetype(ISMEntityCompositionWithMaterialOverrides);

#if WITH_EDITOR
	ISMEntityCompositionWithEditorMesh = MakeISMGroupComposition(EISMGroupArchetypeFlags::EditorMesh);
	ISMEntityArchetypeWithEditorMesh = CreateISMGroupArchetype(*EntityManager, EISMGroupArchetypeFlags::EditorMesh);
	ProcessorEntityCreationRequirements.AddCreatedArchetype(ISMEntityCompositionWithEditorMesh);

	const EISMGroupArchetypeFlags MaterialOverridesAndEditorMesh =
		EISMGroupArchetypeFlags::MaterialOverrides | EISMGroupArchetypeFlags::EditorMesh;
	ISMEntityCompositionWithMaterialOverridesAndEditorMesh = MakeISMGroupComposition(MaterialOverridesAndEditorMesh);
	ISMEntityArchetypeWithMaterialOverridesAndEditorMesh = CreateISMGroupArchetype(*EntityManager, MaterialOverridesAndEditorMesh);
	ProcessorEntityCreationRequirements.AddCreatedArchetype(ISMEntityCompositionWithMaterialOverridesAndEditorMesh);
#endif // WITH_EDITOR
}

void UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	struct FISMEntityInfo
	{
		uint32 SourceSharedFragmentHash = 0;
		const FMassStaticMeshFragment& StaticMeshFragment;
		const FMassVisualizationMeshFragment& MeshFragment;
		// True for the reversed-culling sibling group that batches negative-determinant (mirrored) instances.
		bool bMirrored = false;
		uint32 InstanceCount = 0;
		uint32 CurrentInstance = 0;
	};
	struct FISMEntityBatch
	{
		const FMassOverrideMaterialsFragment* OverrideMaterialsFragment = nullptr;
		const FMassEditorVisualizationFragment* EditorMeshFragment = nullptr;
		TArray<FISMEntityInfo> EntitiesInfo;
		TArray<FMassEntityHandle> CreatedEntities;
	};

	TArray<FISMEntityBatch> ISMEntityBatches;

	// Chunks the first pass opted out of batching, keyed on the shared-fragment identity the batches also key on.
	// The second pass consults this instead of re-evaluating the materials, so the passes cannot disagree -
	// a disagreement would either trip the ISM-created checkf below or leak an instance-less group entity.
	TSet<TPair<const FMassStaticMeshFragment*, const FMassOverrideMaterialsFragment*>> OptedOutChunks;

	auto RetrieveISMEntityInfo = [&ISMEntityBatches](
		const FMassStaticMeshFragment& StaticMeshFragment,
		const FMassVisualizationMeshFragment& MeshFragment,
		const FMassOverrideMaterialsFragment* OverrideMaterialsFragment,
		const FMassEditorVisualizationFragment* EditorMeshFragment,
		const FMassISMGroupingFragment* ISMGrouping,
		bool bMirrored,
		bool bCreateIfNotFound,
		FMassEntityHandle* ISMEntityHandle = nullptr) -> FISMEntityInfo*
	{
		FISMEntityBatch* Batch = ISMEntityBatches.FindByPredicate(
		[OverrideMaterialsFragment, EditorMeshFragment](const FISMEntityBatch& Batch)
			{
				return Batch.OverrideMaterialsFragment == OverrideMaterialsFragment &&
					Batch.EditorMeshFragment == EditorMeshFragment;
			});
		if (!Batch)
		{
			if (!bCreateIfNotFound)
			{
				return nullptr;
			}
			Batch = &ISMEntityBatches.Emplace_GetRef(OverrideMaterialsFragment, EditorMeshFragment);
		}

		// Build the source shared fragment hash.
		// Include ISM grouping ID when present so entities with different group scoping
		// (e.g., per-cell) get separate ISM entities even with the same mesh/vis flags.
		FHashBuilder SourceSharedFragmentsHash;
		SourceSharedFragmentsHash << &StaticMeshFragment << &MeshFragment;
		if (ISMGrouping)
		{
			SourceSharedFragmentsHash << ISMGrouping->GroupId;
		}
		SourceSharedFragmentsHash << bMirrored;

		// Find if the ISM entity already exist, if not add it
		FISMEntityInfo* ISMEntity;
		int32 Index = Batch->EntitiesInfo.IndexOfByPredicate([Hash = SourceSharedFragmentsHash.GetHash()](const FISMEntityInfo& ISMEntityInfo) { return ISMEntityInfo.SourceSharedFragmentHash == Hash; });
		if (Index == INDEX_NONE)
		{
			if (!bCreateIfNotFound)
			{
				return nullptr;
			}
			Index = Batch->EntitiesInfo.Num();
			ISMEntity = &Batch->EntitiesInfo.Emplace_GetRef(SourceSharedFragmentsHash.GetHash(), StaticMeshFragment, MeshFragment);
			ISMEntity->bMirrored = bMirrored;
		}
		else
		{
			ISMEntity = &Batch->EntitiesInfo[Index];
		}

		if (ISMEntityHandle)
		{
			checkf(Index < Batch->CreatedEntities.Num(), TEXT("Expecting all the entities to be created at this point"));
			*ISMEntityHandle = Batch->CreatedEntities[Index];
		}
		return ISMEntity;
	};

	//////////////////////////////////////////////////////////////////////////////
	// First gather all the different ISM entities we need to create.
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&RetrieveISMEntityInfo, &OptedOutChunks](FMassExecutionContext& Context)
		{
			const FMassStaticMeshFragment& StaticMeshFragment = Context.GetConstSharedFragment<FMassStaticMeshFragment>();
			const FMassVisualizationMeshFragment& MeshFragment = Context.GetConstSharedFragment<FMassVisualizationMeshFragment>();
			const FMassOverrideMaterialsFragment* OverrideMaterialsFragment = Context.GetConstSharedFragmentPtr<FMassOverrideMaterialsFragment>();
#if WITH_EDITOR
			const FMassEditorVisualizationFragment* EditorMeshFragment = Context.GetConstSharedFragmentPtr<FMassEditorVisualizationFragment>();
#else
			const FMassEditorVisualizationFragment* EditorMeshFragment = nullptr;
#endif // WITH_EDITOR

			// DoMeshMaterialsSupportISMRendering rejects materials that would draw the default material through this path.
			// The removal also dispatches UMassISMDestroyRenderStateProcessor (the tag is in its ObservedTypes for removals);
			// it stays inert for these never-batched entities only because its query requires the ISM instance and link fragments they never had.
			const UMaterialInterface* UnsupportedMaterial = nullptr;
			if (UE::MassEngine::Mesh::bISMRequireMaterialUsageFlags
				&& !UE::MassEngine::Mesh::DoMeshMaterialsSupportISMRendering(StaticMeshFragment, OverrideMaterialsFragment, &UnsupportedMaterial))
			{
				UE::MassEngine::Mesh::WarnOnceMaterialUnsupportedForISM(UnsupportedMaterial, StaticMeshFragment.Mesh.Get());
				Context.Defer().RemoveTag<FMassRenderISMCandidateTag>(Context.GetEntities());
				OptedOutChunks.Add({&StaticMeshFragment, OverrideMaterialsFragment});
				return;
			}

			// Find the batch matching the shared fragment. Mirrored instances (negative transform determinant) go to a
			// sibling group that reverses culling; the sign is per entity, so a chunk can feed both.
			const FMassISMGroupingFragment* ISMGrouping = Context.GetConstSharedFragmentPtr<FMassISMGroupingFragment>();
			const bool bSplitMirrored = UE::MassEngine::Mesh::MeshBackFaceCulls(StaticMeshFragment, OverrideMaterialsFragment);
			uint32 NumMirrored = 0;
			if (bSplitMirrored)
			{
				const UE::MassEngine::Mesh::FMeshRenderPoseChunkView RenderPoseView(Context);
				for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
				{
					const FTransform RenderTransform = RenderPoseView.GetMeshRenderTransform(*EntityIt);
					NumMirrored += UE::MassEngine::Mesh::IsMirrored(RenderTransform) ? 1 : 0;
				}
			}
			const uint32 InstanceCounts[2] = {Context.GetNumEntities() - NumMirrored, NumMirrored};
			for (int32 SignIndex = 0; SignIndex < 2; ++SignIndex)
			{
				if (InstanceCounts[SignIndex] > 0)
				{
					FISMEntityInfo* ISMEntityInfo = RetrieveISMEntityInfo(StaticMeshFragment, MeshFragment, OverrideMaterialsFragment, EditorMeshFragment, ISMGrouping,
						/*bMirrored*/SignIndex == 1, /*bCreateIfNotFound*/true);
					checkf(ISMEntityInfo, TEXT("Expecting the ISM to be created"));
					ISMEntityInfo->InstanceCount += InstanceCounts[SignIndex];
				}
			}
		});

	//////////////////////////////////////////////////////////////////////////////
	// Batch create the mass entities
	// Chunks group entities by shared fragment instance, so the values go through the manager's value-keyed registry and equal settings share a chunk.
	for (FISMEntityBatch& Batch : ISMEntityBatches)
	{
		FMassArchetypeHandle ArchetypeHandle;
		FMassArchetypeSharedFragmentValues SharedFragmentValues;
		if (!Batch.OverrideMaterialsFragment && !Batch.EditorMeshFragment)
		{
			ArchetypeHandle = ISMEntityArchetype;
		}
		else if (Batch.OverrideMaterialsFragment && !Batch.EditorMeshFragment)
		{
			SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(*Batch.OverrideMaterialsFragment));
			ArchetypeHandle = ISMEntityArchetypeWithMaterialOverrides;
		}
#if WITH_EDITOR
		else if (!Batch.OverrideMaterialsFragment && Batch.EditorMeshFragment)
		{
			SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(*Batch.EditorMeshFragment));
			ArchetypeHandle = ISMEntityArchetypeWithEditorMesh;
		}
		else if (Batch.OverrideMaterialsFragment && Batch.EditorMeshFragment)
		{
			SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(*Batch.OverrideMaterialsFragment));
			SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(*Batch.EditorMeshFragment));
			ArchetypeHandle = ISMEntityArchetypeWithMaterialOverridesAndEditorMesh;
		}
#endif // WITH_EDITOR

		for (const FISMEntityInfo& EntityInfo : Batch.EntitiesInfo)
		{
			FMassArchetypeSharedFragmentValues EntitySharedFragmentValues(SharedFragmentValues);
			EntitySharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(EntityInfo.MeshFragment));
			EntitySharedFragmentValues.Sort();
			Batch.CreatedEntities.Add(ExecutionContext.CreateEntity(ArchetypeHandle, EntitySharedFragmentValues));
		}
	}

	//////////////////////////////////////////////////////////////////////////////
	// Gather all the transforms for each ISM entity and linked them to the created ISM entity
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&EntityManager, &RetrieveISMEntityInfo, &OptedOutChunks](FMassExecutionContext& Context)
		{
			const FMassStaticMeshFragment& StaticMeshFragment = Context.GetConstSharedFragment<FMassStaticMeshFragment>();
			const FMassVisualizationMeshFragment& MeshFragment = Context.GetConstSharedFragment<FMassVisualizationMeshFragment>();
			const FMassOverrideMaterialsFragment* OverrideMaterialsFragment = Context.GetConstSharedFragmentPtr<FMassOverrideMaterialsFragment>();
			const UE::MassEngine::Mesh::FMeshRenderPoseChunkView RenderPoseView(Context);
#if WITH_EDITOR
			const FMassEditorVisualizationFragment* EditorMeshFragment = Context.GetConstSharedFragmentPtr<FMassEditorVisualizationFragment>();
#else
			const FMassEditorVisualizationFragment* EditorMeshFragment = nullptr;
#endif // WITH_EDITOR

			// The first pass's deferred tag removals only flush after this processor finishes, so its opted-out
			// chunks still match the query here and are skipped through the shared ledger.
			if (OptedOutChunks.Contains({&StaticMeshFragment, OverrideMaterialsFragment}))
			{
				return;
			}

			const FMassISMGroupingFragment* ISMGrouping = Context.GetConstSharedFragmentPtr<FMassISMGroupingFragment>();
			// Must match the first pass, which created no mirrored group for a mesh that never back-face culls.
			const bool bSplitMirrored = UE::MassEngine::Mesh::MeshBackFaceCulls(StaticMeshFragment, OverrideMaterialsFragment);

			// Resolved lazily per determinant sign: most chunks are all one sign, a mirrored prefab copy makes some mixed.
			FMassEntityHandle ISMEntityHandles[2];
			FISMEntityInfo* ISMEntityInfos[2] = {nullptr, nullptr};
			FConstSharedStruct LinkedISMEntityFragments[2];
			// The group fragment pointer stays valid for the whole chunk.
			// The loop only queues deferred commands and touches side tables, never the group entity's composition.
			FMassRenderISMFragment* ISMDescFragments[2] = {nullptr, nullptr};

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				const FTransform RenderTransform = RenderPoseView.GetMeshRenderTransform(*EntityIt);
				const int32 SignIndex = bSplitMirrored && UE::MassEngine::Mesh::IsMirrored(RenderTransform) ? 1 : 0;
				if (!ISMEntityInfos[SignIndex])
				{
					ISMEntityInfos[SignIndex] = RetrieveISMEntityInfo(StaticMeshFragment, MeshFragment, OverrideMaterialsFragment, EditorMeshFragment, ISMGrouping,
						/*bMirrored*/SignIndex == 1, /*bCreateIfNotFound*/false, &ISMEntityHandles[SignIndex]);
					checkf(ISMEntityInfos[SignIndex], TEXT("Expecting the ISM to be created"));

					FMassRenderISMLinkFragment LinkedISMEntityFragmentValues;
					LinkedISMEntityFragmentValues.LinkedEntityHandle = ISMEntityHandles[SignIndex];
					LinkedISMEntityFragments[SignIndex] = EntityManager.GetOrCreateConstSharedFragment(LinkedISMEntityFragmentValues);

					ISMDescFragments[SignIndex] = &EntityManager.GetFragmentDataChecked<FMassRenderISMFragment>(ISMEntityHandles[SignIndex]);
					if (ISMDescFragments[SignIndex]->PerInstanceSMData.Num() == 0)
					{
						ISMDescFragments[SignIndex]->PerInstanceSMData.Reserve(ISMEntityInfos[SignIndex]->InstanceCount);
#if WITH_EDITOR
						ISMDescFragments[SignIndex]->PerInstanceHitProxy.Reserve(ISMEntityInfos[SignIndex]->InstanceCount);
#endif // WITH_EDITOR
					}
				}
				FISMEntityInfo* ISMEntityInfo = ISMEntityInfos[SignIndex];
				const FConstSharedStruct& LinkedISMEntityFragment = LinkedISMEntityFragments[SignIndex];
				FMassRenderISMFragment& ISMDescFragment = *ISMDescFragments[SignIndex];

				FMassRenderISMInstanceFragment ISMInfoFragment;
				ISMInfoFragment.bMirrorSplit = bSplitMirrored;
				ISMInfoFragment.InstanceIndex = ISMDescFragment.PerInstanceSMData.Add(RenderTransform.ToMatrixWithScale());
				ISMDescFragment.NumLiveInstances++;
				const FMassEntityHandle EntityHandle = Context.GetEntity(*EntityIt);
#if WITH_EDITOR
				ISMInfoFragment.HitProxyIndex = ISMDescFragment.PerInstanceHitProxy.Add(new HTypeElementHandleHitProxy(Context.GetEntityManagerChecked(), EntityHandle));
#endif // WITH_EDITOR

				FMassArchetypeSharedFragmentValues SharedValues;
				SharedValues.Add(LinkedISMEntityFragment);
				Context.Defer().AddFragmentInstancesWithSharedFragments(EntityHandle, MoveTemp(SharedValues), MoveTemp(ISMInfoFragment));

				ISMEntityInfo->CurrentInstance++;
			}
		});

	//////////////////////////////////////////////////////////////////////////////
	// Finished the creation of the ISM entities
	for (const FISMEntityBatch& Batch : ISMEntityBatches)
	{
		for (int32 i = 0; i < Batch.EntitiesInfo.Num(); ++i)
		{
			const FISMEntityInfo& ISMInfo = Batch.EntitiesInfo[i];
			const FMassEntityHandle ISMEntityHandle = Batch.CreatedEntities[i];
			const FMassEntityView ISMEntityView(EntityManager, ISMEntityHandle);

			FMassRenderPrimitiveFragment& RenderPrimitiveFragment = ISMEntityView.GetFragmentData<FMassRenderPrimitiveFragment>();
			FMassRenderISMFragment& ISMDescFragment = ISMEntityView.GetFragmentData<FMassRenderISMFragment>();
			FMassPrimitiveRenderStateFragment& RenderStateFragment = ISMEntityView.GetFragmentData<FMassPrimitiveRenderStateFragment>();

			checkf(ISMDescFragment.InstancedStaticMeshSceneProxyDesc, TEXT("Expecting a valid proxy desc"));
			const FTransformFragment GroupTransformFragment(ISMDescFragment.GroupTransform);
			UE::MassEngine::Mesh::InitializeInstanceStaticMeshSceneProxyDescFromFragment(ISMInfo.StaticMeshFragment, ISMInfo.MeshFragment
				, GroupTransformFragment, *ISMDescFragment.InstancedStaticMeshSceneProxyDesc);
			// The group transform is identity, so the per-primitive determinant flip a mirrored static mesh component gets
			// for free never happens here; the mirrored group reverses the draw's cull mode instead.
			ISMDescFragment.InstancedStaticMeshSceneProxyDesc->bReverseCulling = ISMInfo.bMirrored;
#if WITH_EDITOR
			if (Batch.EditorMeshFragment)
			{
				UE::MassEngine::Mesh::InitializePrimitiveSceneProxyDescFromEditorFragment(*Batch.EditorMeshFragment, *ISMDescFragment.InstancedStaticMeshSceneProxyDesc);
			}
#endif // WITH_EDITOR

			RenderPrimitiveFragment.bIsVisible = true;
			// Bounds are left to UMassCreateRenderStateProcessor, which computes them before building the proxy in the Apply stage.
			// Nothing reads them in between.

			RenderStateFragment.CreateRenderStateHelper<FMassISMRenderStateHelper>(ISMEntityHandle, &EntityManager, RenderPrimitiveFragment, Batch.OverrideMaterialsFragment, ISMDescFragment);
		}
	}
}

//----------------------------------------------------------------------//
// UMassDirtyRenderISMInstanceProcessor
//----------------------------------------------------------------------//
UMassDirtyRenderISMInstanceProcessor::UMassDirtyRenderISMInstanceProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// SignalEntities destroys proxies and calls FScene::UpdatePrimitiveInstances, so it cannot run off the game thread.
	// The sibling render state processors all declare this; this one did not.
	bRequiresGameThreadExecution = true;
	// A dedicated server world creates no auto-ISM groups, so subscribing to instance signals would only buffer work.
	// A listen server world carries the Client flag and keeps the pass.
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Standalone | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::EditorWorld);
	// The Apply stage, after Setup, so the frame's publications, physics-written poses included, are in place when the slots are rewritten.
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	// The create pass runs after the update group, so a group this pass re-keys is created with its slots already settled.
	// A group the slow path tears down comes back at the next pass.
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::UpdateRenderState;
}

void UMassDirtyRenderISMInstanceProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);

	if (const UWorld* World = GetWorld())
	{
		if (UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>())
		{
			for (const FName RenderPoseSignal : UE::MassEngine::RenderPose::GetSignals())
			{
				SubscribeToSignal(*SignalSubsystem, RenderPoseSignal);
			}
			// A visual property change swaps the shared fragments the instance's ISM group was keyed on;
			// the slow path below re-keys the instance into a group matching the new values.
			SubscribeToSignal(*SignalSubsystem, UE::Mass::Signals::MeshVisualPropertyChanged);
#if WITH_EDITOR
			SubscribeToSignal(*SignalSubsystem, UE::Mass::Signals::SelectionChanged);
#endif // WITH_EDITOR
		}
	}
}

void UMassDirtyRenderISMInstanceProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	UE::MassEngine::RenderPose::AddRequirements(EntityQuery);
	UE::MassEngine::Mesh::AddMeshRenderTransformOverrideRequirement(EntityQuery);
	EntityQuery.AddRequirement<FMassRenderISMInstanceFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddConstSharedRequirement<FMassRenderISMLinkFragment>();
	EntityQuery.AddLinkedEntityRequirement<FMassRenderISMFragment, FMassRenderISMLinkFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddLinkedEntityRequirement<FMassPrimitiveRenderStateFragment, FMassRenderISMLinkFragment>(EMassFragmentAccess::ReadWrite);
	// Declared for the bounds rebuild in the drain below. FMassEntityView bypasses requirement checking, so nothing would assert,
	// but the write only stays safe while these processors are kept off each other's threads.
	// Auto-ISM group entities omit FTransformFragment and read FMassRenderISMFragment::GroupTransform instead.
	EntityQuery.AddLinkedEntityRequirement<FMassRenderPrimitiveFragment, FMassRenderISMLinkFragment>(EMassFragmentAccess::ReadWrite);
}

void UMassDirtyRenderISMInstanceProcessor::SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext, FMassSignalNameLookup& EntitySignals)
{
	const UObject* EntityManagerOwner = ExecutionContext.GetEntityManagerChecked().GetOwner();
	check(EntityManagerOwner);

	// One batching context for the whole pass: slow-path proxy destroys across all chunks collapse into a single BatchRemovePrimitives,
	// mirroring UMassDestroyRenderStateProcessor.
	TOptional<FMassDestroyRenderStateContext> BatchingContext;
	if (FSceneInterface* Scene = UE::MassEngine::GetScene(ExecutionContext.GetEntityManagerChecked()))
	{
		BatchingContext.Emplace(Scene);
	}

	// Groups the slow path tore down this pass, which the refresh drain below skips.
	TSet<FMassEntityHandle> SlowPathGroups;

	// Drained once after all chunks: a group's instances can span chunks, and both the bounds rebuild and UpdateInstances cover the whole group.
	// Handles rather than pointers, so the fragments are re-resolved after the query iteration that could invalidate them.
	TSet<FMassEntityHandle> GroupsToRefresh;

	// A signal not registered in this pass has no flag, which leaves its bit out of the mask.
	uint64 TransformSignalFlags = 0;
	for (const FName Signal : UE::MassEngine::RenderPose::GetSignals())
	{
		TransformSignalFlags |= EntitySignals.FindSignalFlag(Signal);
	}
	// Every entity of the pass raised at least one registered signal, so a pass that registered only transform signals needs no lookup per entity.
	// A name is registered before its entities are matched against this processor.
	// Another signal raised only on entities that are not ISM instances therefore still turns this off for the pass.
	const uint64 RegisteredSignalFlags = EntitySignals.GetRegisteredSignalFlags();
	const bool bPassHoldsOnlyTransformSignals = RegisteredSignalFlags != 0 && (RegisteredSignalFlags & ~TransformSignalFlags) == 0;
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&EntitySignals, TransformSignalFlags, bPassHoldsOnlyTransformSignals, &BatchingContext, &GroupsToRefresh, &SlowPathGroups](FMassExecutionContext& Context)
		{
			const TArrayView<FMassRenderISMInstanceFragment> ISMInfoFragments = Context.GetMutableFragmentView<FMassRenderISMInstanceFragment>();
			const FMassRenderISMLinkFragment LinkedISMEntityFragment = Context.GetConstSharedFragment<FMassRenderISMLinkFragment>();
			FMassRenderISMFragment* ISMDescFragment = Context.GetLinkedEntityFragmentPtr<FMassRenderISMFragment>();
			checkf(ISMDescFragment, TEXT("Expecting a ISM desc fragment"));
			FMassPrimitiveRenderStateFragment* RenderStateFragment = Context.GetLinkedEntityFragmentPtr<FMassPrimitiveRenderStateFragment>();
			checkf(RenderStateFragment, TEXT("Expecting a render state fragment"));
			const UE::MassEngine::Mesh::FMeshRenderPoseChunkView RenderPoseView(Context);
			const bool bChunkHasMeshOverride = !RenderPoseView.RenderTransformOverrideFragments.IsEmpty();

			// Either kind of change - a written slot or a tombstoned one - invalidates the group's cached bounds.
			// A written slot also needs pushing to the GPU.
			// A slot written without a mesh override is taken as moved.
			bool bGroupInstanceDataChanged = false;

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				FMassRenderISMInstanceFragment& ISMInfo = ISMInfoFragments[*EntityIt];
				const int32 InstanceIndex = ISMInfo.InstanceIndex;

				if (InstanceIndex == INDEX_NONE)
				{
					// Already tombstoned by the destroy observer; its deferred RemoveElements has not flushed yet.
					// Same tolerance as the destroy observer itself - indexing or re-tombstoning here would corrupt the slot at [-1] and double-decrement the live count.
					continue;
				}

				checkf(ISMDescFragment->PerInstanceSMData.IsValidIndex(InstanceIndex), TEXT("The entity is out of sync with its instance"));
#if WITH_EDITOR
				const int32 HitProxyIndex = ISMInfoFragments[*EntityIt].HitProxyIndex;
				checkf(ISMDescFragment->PerInstanceHitProxy.IsValidIndex(HitProxyIndex), TEXT("The entity is out of sync with its instance type element"));
				checkf(ISMDescFragment->PerInstanceSMData.Num() == ISMDescFragment->PerInstanceHitProxy.Num(), TEXT("The ISM entity is out of sync"));
#endif // WITH_EDITOR

				// A simulated move and a render pose change can land in the same frame.
				// Both only rewrite the slot.
				bool bOnlyTransformSignals = bPassHoldsOnlyTransformSignals;
				if (!bOnlyTransformSignals)
				{
					const uint64 SignalFlags = EntitySignals.GetSignalFlagsForEntity(Context.GetEntity(*EntityIt));
					bOnlyTransformSignals = (SignalFlags & TransformSignalFlags) != 0 && (SignalFlags & ~TransformSignalFlags) == 0;
				}
				const FTransform RenderTransform = RenderPoseView.GetMeshRenderTransform(*EntityIt);
				// Only a mirror-split mesh keeps a separate reverse-culled group, so only there does a determinant sign flip change
				// group membership; the in-place fast path cannot move the instance, so a mismatch takes the slow path's re-key.
				// A non-split mesh holds both signs in one group, so its instances never re-key on a sign flip.
				const bool bMirrorStillMatchesGroup = !ISMInfo.bMirrorSplit
					|| (ISMDescFragment->InstancedStaticMeshSceneProxyDesc
						&& static_cast<bool>(ISMDescFragment->InstancedStaticMeshSceneProxyDesc->bReverseCulling)
							== UE::MassEngine::Mesh::IsMirrored(RenderTransform));
				if (bOnlyTransformSignals && bMirrorStillMatchesGroup)
				{
					// Fast path: just update the CPU-side slot.
					// The group is queued for one UpdateInstances after the signal pass (instances can span chunks), pushing the change to the GPU without tearing the SceneProxy down.
					// Under a mesh override a signal leaves the mesh where it is rendered: a simulated move or a render offset change does.
					// The group is then left alone.
					// The slot is compared only there: reading it before the write is a measurable cost for every instance that moved.
					const FMatrix InstanceMatrix = RenderTransform.ToMatrixWithScale();
					if (!bChunkHasMeshOverride || ISMDescFragment->PerInstanceSMData[InstanceIndex].Transform != InstanceMatrix)
					{
						ISMDescFragment->PerInstanceSMData[InstanceIndex] = InstanceMatrix;
						bGroupInstanceDataChanged = true;
					}
				}
				else
				{
					// Slow path: a non-transform change, or a transform whose determinant sign no longer matches the group, needs a re-key rather than an in-place refresh.
					// Never RemoveAt here: shifting the array invalidates every other instance's cached InstanceIndex and flickers entities that did not change.
					const bool bGroupHasNoLiveInstances = UE::MassEngine::Mesh::TombstoneInstance(*ISMDescFragment, ISMInfo);
					bGroupInstanceDataChanged = true;

					FMassPrimitiveRenderStateHelper& GroupHelper = RenderStateFragment->GetRenderStateHelper<FMassPrimitiveRenderStateHelper>();
					Context.Defer().RemoveElements<FMassRenderISMInstanceFragment, FMassRenderISMLinkFragment>(Context.GetEntity(*EntityIt));

					if (bGroupHasNoLiveInstances)
					{
						// Last live instance: destroy the group entity instead of scheduling a recreate.
						// The create pass destroys an emptied group only while it is untagged (FMassISMRenderStateHelper::PreCreateRenderState).
						// A group that still carries its created tag is not visited, so the DestroyEntity below is what removes it.
						GroupHelper.DestroyRenderState(BatchingContext.GetPtrOrNull());
						Context.Defer().DestroyEntity(LinkedISMEntityFragment.LinkedEntityHandle);
					}
					else
					{
						// Not an invalidation: the group's mesh and materials are unchanged, so its PSO precache stands.
						// The recreate is scheduled once per group, not once per slow-path instance.
						// The helper refuses a second release once it holds nothing.
						GroupHelper.ReleaseRenderStateForRecreate(BatchingContext.GetPtrOrNull());
						SlowPathGroups.Add(LinkedISMEntityFragment.LinkedEntityHandle);
					}
				}
			}

			if (bGroupInstanceDataChanged)
			{
				GroupsToRefresh.Add(LinkedISMEntityFragment.LinkedEntityHandle);
			}
		});

	if (BatchingContext.IsSet())
	{
		BatchingContext->Process();
	}

	// Bounds feed UpdateInstances through BuildSceneDesc and are refreshed even without live render state.
	// UpdateInstances requires an FScene, which a group without a created render state may lack.
	// Slow-path groups are skipped because UMassCreateRenderStateProcessor rebuilds their bounds and render state on the next pass.
	for (const FMassEntityHandle GroupHandle : GroupsToRefresh)
	{
		if (SlowPathGroups.Contains(GroupHandle))
		{
			continue;
		}

		const FMassEntityView GroupView(EntityManager, GroupHandle);
		if (GroupView.GetFragmentData<FMassRenderISMFragment>().NumLiveInstances > 0)
		{
			UE::MassEngine::Mesh::RefreshGroupBounds(GroupView);
			FMassISMRenderStateHelper& GroupHelper = GroupView.GetFragmentData<FMassPrimitiveRenderStateFragment>().GetRenderStateHelper<FMassISMRenderStateHelper>();
			if (GroupHelper.IsRenderStateCreated())
			{
				GroupHelper.UpdateInstances();
			}
		}
	}
}

// ----------------------------------------------------------------------//
// UMassISMDestroyRenderStateProcessor
//----------------------------------------------------------------------//
UMassISMDestroyRenderStateProcessor::UMassISMDestroyRenderStateProcessor()
	: EntityQuery(*this)
{
	bRequiresGameThreadExecution = true; // @todo revisit if the execution is required on game thread
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The authored static mesh types fire this observer for non-ISM entities too.
	// The query below keeps it to instances.
	// The INDEX_NONE skip in Execute covers an instance already tombstoned by an earlier removal in the same batch.
	ObservedTypes.Add(FTransformFragment::StaticStruct());
	ObservedTypes.Add(FMassStaticMeshFragment::StaticStruct());
	ObservedTypes.Add(FMassVisualizationMeshFragment::StaticStruct());
	ObservedTypes.Add(FMassRenderISMInstanceFragment::StaticStruct());
	ObservedTypes.Add(FMassRenderISMLinkFragment::StaticStruct());
	ObservedTypes.Add(FMassRenderISMCandidateTag::StaticStruct());
	ObservedOperations = EMassObservedOperationFlags::Remove;
}

void UMassISMDestroyRenderStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassRenderISMInstanceFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddConstSharedRequirement<FMassRenderISMLinkFragment>();
	EntityQuery.AddLinkedEntityRequirement<FMassRenderISMFragment, FMassRenderISMLinkFragment>(EMassFragmentAccess::ReadWrite);
	// ReadWrite: Execute mutates the group's render state through the fragment's helper (DestroyRenderState), matching UMassDestroyRenderStateProcessor's declaration.
	EntityQuery.AddLinkedEntityRequirement<FMassPrimitiveRenderStateFragment, FMassRenderISMLinkFragment>(EMassFragmentAccess::ReadWrite);
}

void UMassISMDestroyRenderStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	// On the DestroyEntity path the observed entity's fragments cease to exist with it right after this observer runs,
	// so deferring their removal would only queue an extra archetype move per entity for nothing; it is only meaningful on the explicit fragment-removal path.
	const bool bEntityDestroyed = UE::MassEngine::Mesh::IsDestroyEntityPass(ExecutionContext);

	// One batching context for the whole pass: proxy destroys across all affected groups collapse
	// into a single BatchRemovePrimitives, mirroring UMassDestroyRenderStateProcessor.
	TOptional<FMassDestroyRenderStateContext> BatchingContext;
	if (FSceneInterface* Scene = UE::MassEngine::GetScene(ExecutionContext.GetEntityManagerChecked()))
	{
		BatchingContext.Emplace(Scene);
	}

	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&EntityManager, bEntityDestroyed, &BatchingContext](FMassExecutionContext& Context)
		{
			const TArrayView<FMassRenderISMInstanceFragment> ISMInfoFragments = Context.GetMutableFragmentView<FMassRenderISMInstanceFragment>();
			const FMassRenderISMLinkFragment LinkedISMEntityFragment = Context.GetConstSharedFragment<FMassRenderISMLinkFragment>();

			// The group can already be gone: it destroys itself at zero live instances, and its collection may be processed first in a shared flush.
			// Every instance here is then necessarily tombstoned already, so there is nothing left to do.
			if (!EntityManager.IsEntityValid(LinkedISMEntityFragment.LinkedEntityHandle))
			{
				for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
				{
					ensureMsgf(ISMInfoFragments[*EntityIt].InstanceIndex == INDEX_NONE, TEXT("Instance with a live slot outlived its ISM group entity"));
				}
				return;
			}

			FMassRenderISMFragment* ISMDescFragment = Context.GetIndirectFragmentPtr<FMassRenderISMFragment>(LinkedISMEntityFragment.LinkedEntityHandle);
			checkf(ISMDescFragment, TEXT("Expecting a ISM desc fragment"));
			FMassPrimitiveRenderStateFragment* RenderStateFragment =
				Context.GetIndirectFragmentPtr<FMassPrimitiveRenderStateFragment>(LinkedISMEntityFragment.LinkedEntityHandle);
			checkf(RenderStateFragment, TEXT("Expecting a render state fragment"));

			bool bAnyInstanceTombstoned = false;
			bool bGroupHasNoLiveInstances = false;
			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				const int32 InstanceIndex = ISMInfoFragments[*EntityIt].InstanceIndex;

				// An instance already tombstoned by an earlier removal in the same batch.
				if (InstanceIndex == INDEX_NONE)
				{
					continue;
				}
				bGroupHasNoLiveInstances |= UE::MassEngine::Mesh::TombstoneInstance(*ISMDescFragment, ISMInfoFragments[*EntityIt]);
				bAnyInstanceTombstoned = true;

				if (!bEntityDestroyed)
				{
					Context.Defer().RemoveElements<FMassRenderISMInstanceFragment, FMassRenderISMLinkFragment>(Context.GetEntity(*EntityIt));
				}
			}

			// Like the slow path of UMassDirtyRenderISMInstanceProcessor: release the group's render state and schedule its recreation,
			// so the tombstoned slots are reflected on the GPU.
			// Unlike the original RemoveAt approach, the instance count stays the same, which avoids the stale-index corruption that was causing the visible flicker.
			if (bAnyInstanceTombstoned)
			{
				FMassPrimitiveRenderStateHelper& GroupHelper = RenderStateFragment->GetRenderStateHelper<FMassPrimitiveRenderStateHelper>();
				if (bGroupHasNoLiveInstances)
				{
					// Last live instance gone: destroy the group entity rather than scheduling a recreate.
					// The create pass destroys an emptied group only while it is untagged (FMassISMRenderStateHelper::PreCreateRenderState).
					// A group that still carries its created tag is not visited, so the DestroyEntity below is what removes it.
					// A later chunk can only carry already-dead instances of it, so it schedules nothing either.
					GroupHelper.DestroyRenderState(BatchingContext.GetPtrOrNull());
					Context.Defer().DestroyEntity(LinkedISMEntityFragment.LinkedEntityHandle);
				}
				else
				{
					// The release and the recreation target the shared ISM group entity, whose instances can span chunks.
					// The helper issues them once per group: it refuses a second release once it holds nothing.
					GroupHelper.ReleaseRenderStateForRecreate(BatchingContext.GetPtrOrNull());
				}
			}
		});

	if (BatchingContext.IsSet())
	{
		BatchingContext->Process();
	}

	// Bounds are deliberately NOT rebuilt here. This observer fires once per removal batch, so rebuilding per invocation walks the whole group
	// over and over during a teardown; UMassCreateRenderStateProcessor does it once instead, when it rebuilds the proxy this pass tore down.
}
