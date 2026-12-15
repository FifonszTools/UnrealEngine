// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineDynamicISMGroupUtils.h"

#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/TestableEnsures.h"
#include "MassEngineTypes.h"
#include "MassSignalSubsystem.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterface.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "Mesh/MassISMRenderStateHelper.h"
#include "Mesh/MassRenderStateHelper.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE::MassEngine::Mesh
{
	namespace Private
	{
		static bool HasAnyOverrideMaterial(const TArray<TWeakObjectPtr<UMaterialInterface>>& OverrideMaterials)
		{
			return OverrideMaterials.ContainsByPredicate([](const TWeakObjectPtr<UMaterialInterface>& Material) { return Material.IsValid(); });
		}

		static void ApplyISMGroupTransform(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity, const FTransform& GroupTransform)
		{
			FTransformFragment* TransformFragment = EntityManager.GetFragmentDataPtr<FTransformFragment>(GroupEntity);
			FMassRenderISMFragment* RenderISMFragment = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
			if (TransformFragment == nullptr
				|| RenderISMFragment == nullptr
				|| RenderISMFragment->GroupMode != EMassISMGroupMode::SlotBacked)
			{
				return;
			}
			TransformFragment->SetTransform(GroupTransform);
			RenderISMFragment->GroupTransform = GroupTransform;

			// The bounds and the proxy follow through FMassISMRenderStateHelper::RefreshFromFragments, in the dirty pass this signal lands in.
			if (UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(EntityManager.GetWorld()))
			{
				SignalSubsystem->SignalEntity(UE::Mass::Signals::TransformChanged, GroupEntity);
			}
		}

		/** Shared build inputs consumed by BuildISMGroupEntityCommon for both authored SlotBacked and synthetic dynamic ISM groups. */
		struct FISMGroupCommonBuildParams
		{
			/**
			 * World transform of the group; stored in FMassRenderISMFragment::GroupTransform
			 * and also FTransformFragment when bWithTransformFragment is true.
			 */
			FTransform GroupTransform = FTransform::Identity;
			/** Static mesh asset rendered by this group (held weakly; caller keeps it alive). */
			TWeakObjectPtr<const UStaticMesh> StaticMesh;
			/** Shared primitive/mesh render flags copied into FMassVisualizationMeshFragment. */
			FMassVisualizationMeshFragment VisualizationFlags;
			/** Optional per-slot override materials (weakly referenced; null slot falls back to mesh asset material). */
			TArray<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials;
			/** Optional overlay material drawn over the whole mesh (as UMeshComponent::OverlayMaterial). */
			TWeakObjectPtr<UMaterialInterface> OverlayMaterial;
			/** Optional runtime virtual textures sampled by the group primitive (held weakly). */
			TArray<TWeakObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;
			/** Minimum scalability detail mode required to create render state. */
			TEnumAsByte<EDetailMode> DetailMode = DM_Low;
			/** Reverses triangle culling for negative-determinant (mirrored) instance batches. */
			bool bReverseCulling = false;
			/** Seed for deterministic PerInstanceRandom values. */
			int32 InstancingRandomSeed = 0;
			/** Per-instance minimum draw distance in world units (0 = no min clamp). */
			int32 InstanceMinDrawDistance = 0;
			/** Per-instance cull fade start distance in world units. */
			int32 InstanceStartCullDistance = 0;
			/** Per-instance cull end distance in world units (0 = no distance culling). */
			int32 InstanceEndCullDistance = 0;
			/** Multiplier applied to per-instance LOD transition distances. */
			float InstanceLODDistanceScale = 1.0f;
			/** Enables GPU-driven per-instance LOD selection on the scene proxy. */
			bool bUseGpuLodSelection = true;
			/**
			 * True for authored SlotBacked groups (CreateISMGroupEntity) that carry FTransformFragment for SetISMGroupTransform,
			 * render-offset poses, and navigation export. False for synthetic DynamicDense/DynamicManaged groups so transform-only
			 * Mass queries (MassEQS, debuggers, animation debug) skip batching entities.
			 */
			bool bWithTransformFragment = false;
#if WITH_EDITOR
			/** Optional editor-only selection/visibility state (selects the EditorMesh archetype variant when set). */
			TOptional<FMassEditorVisualizationFragment> EditorVisualization;
#endif // WITH_EDITOR
		};

		template<typename PopulateAndCreateHelperFn>
		static void BuildISMGroupEntityCommon(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity
			, FISMGroupCommonBuildParams& Common, PopulateAndCreateHelperFn&& PopulateAndCreateHelper)
		{
			if (!EntityManager.IsEntityValid(GroupEntity) || !EntityManager.IsEntityReserved(GroupEntity))
			{
				// Released or destroyed ahead of this deferred build.
				return;
			}

			const UStaticMesh* StaticMesh = Common.StaticMesh.Get();
			if (StaticMesh == nullptr)
			{
				// The mesh died between the request and this deferred build, so the unbuilt reservation is released.
				EntityManager.ReleaseReservedEntity(GroupEntity);
				return;
			}

			// Same opt-out predicate as the batching processor, which sends such meshes back to per-entity rendering.
			// A group has no such fallback, so it draws anyway and the warning tells the content owner why the material is wrong.
			const FMassStaticMeshFragment StaticMeshFragment(StaticMesh);
			FMassOverrideMaterialsFragment OverrideMaterialsFragment;
			OverrideMaterialsFragment.OverrideMaterials = MoveTemp(Common.OverrideMaterials);
			OverrideMaterialsFragment.OverlayMaterial = Common.OverlayMaterial;
			const bool bWithMaterialOverrides = HasAnyOverrideMaterial(OverrideMaterialsFragment.OverrideMaterials) || OverrideMaterialsFragment.OverlayMaterial.IsValid();
			const UMaterialInterface* UnsupportedMaterial = nullptr;
			if (!DoMeshMaterialsSupportISMRendering(StaticMeshFragment, bWithMaterialOverrides ? &OverrideMaterialsFragment : nullptr, &UnsupportedMaterial))
			{
				UE_LOGF(LogMassEngine, Warning,
					"Material '%ls' on mesh '%ls' is missing the InstancedStaticMeshes usage flag: the ISM group draws the default material in game sessions."
					" Enable Used with Instanced Static Meshes on the material and resave it.",
					*GetPathNameSafe(UnsupportedMaterial), *StaticMesh->GetPathName());
			}
			const UMaterialInterface* OverlayMaterial = Common.OverlayMaterial.Get();
			if (OverlayMaterial && !DoesMaterialSupportISMRendering(*OverlayMaterial))
			{
				UE_LOGF(LogMassEngine, Warning,
					"Overlay material '%ls' on mesh '%ls' is missing the InstancedStaticMeshes usage flag: the ISM group draws the default material over its instances in game sessions."
					" Enable Used with Instanced Static Meshes on the material and resave it.",
					*OverlayMaterial->GetPathName(), *StaticMesh->GetPathName());
			}

			// Chunks group entities by shared fragment instance, so the values go through the manager's value-keyed registry and equal settings share a chunk.
			EISMGroupArchetypeFlags ArchetypeFlags = Common.bWithTransformFragment
				? EISMGroupArchetypeFlags::Transform
				: EISMGroupArchetypeFlags::None;
			FMassArchetypeSharedFragmentValues SharedFragmentValues;
			SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(Common.VisualizationFlags));
			if (bWithMaterialOverrides)
			{
				ArchetypeFlags |= EISMGroupArchetypeFlags::MaterialOverrides;
				SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(OverrideMaterialsFragment));
			}
#if WITH_EDITOR
			const bool bWithEditorMesh = Common.EditorVisualization.IsSet();
			if (bWithEditorMesh)
			{
				ArchetypeFlags |= EISMGroupArchetypeFlags::EditorMesh;
				SharedFragmentValues.Add(EntityManager.GetOrCreateConstSharedFragment(Common.EditorVisualization.GetValue()));
			}
#endif // WITH_EDITOR
			SharedFragmentValues.Sort();

			// BuildEntity notifies the creation observers on its own, before the fragments below are filled.
			// Holding the creation context defers that notification to the context's release, after the group is complete.
			// A command flush holds one only when mass.commands.LockObserversDuringFlushing is on, so the deferred build needs its own as much as the synchronous one.
			const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = EntityManager.GetOrMakeCreationContext();
			EntityManager.BuildEntity(GroupEntity, CreateISMGroupArchetype(EntityManager, ArchetypeFlags), SharedFragmentValues);
			const FMassEntityView GroupView(EntityManager, GroupEntity);

			const FTransformFragment GroupTransformFragment(Common.GroupTransform);
			if (Common.bWithTransformFragment)
			{
				GroupView.GetFragmentData<FTransformFragment>().SetTransform(Common.GroupTransform);
			}

			FMassRenderISMFragment& RenderISMFragment = GroupView.GetFragmentData<FMassRenderISMFragment>();
			RenderISMFragment.GroupTransform = Common.GroupTransform;
			RenderISMFragment.InstancingRandomSeed = Common.InstancingRandomSeed;

			checkf(RenderISMFragment.InstancedStaticMeshSceneProxyDesc, TEXT("Expecting a valid proxy desc"));
			InitializeInstanceStaticMeshSceneProxyDescFromFragment(StaticMeshFragment
				, GroupView.GetConstSharedFragmentData<FMassVisualizationMeshFragment>()
				, GroupTransformFragment, *RenderISMFragment.InstancedStaticMeshSceneProxyDesc);
			FInstancedStaticMeshSceneProxyDesc& SceneProxyDesc = *RenderISMFragment.InstancedStaticMeshSceneProxyDesc;
			SceneProxyDesc.bReverseCulling = Common.bReverseCulling;
			SceneProxyDesc.InstanceMinDrawDistance = Common.InstanceMinDrawDistance;
			SceneProxyDesc.InstanceStartCullDistance = Common.InstanceStartCullDistance;
			SceneProxyDesc.InstanceEndCullDistance = Common.InstanceEndCullDistance;
			SceneProxyDesc.InstanceLODDistanceScale = Common.InstanceLODDistanceScale;
			SceneProxyDesc.bUseGpuLodSelection = Common.bUseGpuLodSelection;
#if WITH_EDITOR
			if (bWithEditorMesh)
			{
				InitializePrimitiveSceneProxyDescFromEditorFragment(Common.EditorVisualization.GetValue(), SceneProxyDesc);
			}
#endif // WITH_EDITOR

			FMassRenderPrimitiveFragment& RenderPrimitiveFragment = GroupView.GetFragmentData<FMassRenderPrimitiveFragment>();
			RenderPrimitiveFragment.bIsVisible = true;
			RenderPrimitiveFragment.DetailMode = Common.DetailMode;
			RenderPrimitiveFragment.RuntimeVirtualTextures = MoveTemp(Common.RuntimeVirtualTextures);

			FMassPrimitiveRenderStateFragment& RenderStateFragment = GroupView.GetFragmentData<FMassPrimitiveRenderStateFragment>();
			const FMassOverrideMaterialsFragment* OverrideMaterialsPtr = GroupView.GetConstSharedFragmentDataPtr<FMassOverrideMaterialsFragment>();
			PopulateAndCreateHelper(GroupTransformFragment, RenderISMFragment, RenderPrimitiveFragment, RenderStateFragment, OverrideMaterialsPtr);
		}

		static void BuildDynamicISMGroupEntity(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity
			, FMassDynamicISMGroupCreationParams& Params)
		{
			FISMGroupCommonBuildParams Common;
			Common.GroupTransform = Params.GroupTransform;
			Common.StaticMesh = Params.StaticMesh;
			Common.VisualizationFlags = Params.VisualizationFlags;
			Common.OverrideMaterials = MoveTemp(Params.OverrideMaterials);
			Common.OverlayMaterial = Params.OverlayMaterial;
			Common.RuntimeVirtualTextures = MoveTemp(Params.RuntimeVirtualTextures);
			Common.DetailMode = Params.DetailMode;
			Common.bReverseCulling = Params.bReverseCulling;
			Common.InstancingRandomSeed = Params.InstancingRandomSeed;
			Common.InstanceMinDrawDistance = Params.InstanceMinDrawDistance;
			Common.InstanceStartCullDistance = Params.InstanceStartCullDistance;
			Common.InstanceEndCullDistance = Params.InstanceEndCullDistance;
			Common.InstanceLODDistanceScale = Params.InstanceLODDistanceScale;
			Common.bUseGpuLodSelection = Params.bUseGpuLodSelection;
			Common.bWithTransformFragment = false;

			BuildISMGroupEntityCommon(EntityManager, GroupEntity, Common
				, [&EntityManager, GroupEntity, bUseDeltaManager = Params.bUseDeltaManager](const FTransformFragment&
					, FMassRenderISMFragment& RenderISMFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment
					, FMassPrimitiveRenderStateFragment& RenderStateFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsPtr)
				{
					RenderISMFragment.GroupMode = bUseDeltaManager ? EMassISMGroupMode::DynamicManaged : EMassISMGroupMode::DynamicDense;
					RenderISMFragment.NumLiveInstances = 0;
					RenderISMFragment.bBoundsAuthored = true;
					RenderPrimitiveFragment.LocalBounds = FBoxSphereBounds(ForceInitToZero);
					RenderPrimitiveFragment.WorldBounds = FBoxSphereBounds(ForceInitToZero);

					if (bUseDeltaManager)
					{
						RenderStateFragment.CreateRenderStateHelper<FMassDynamicManagedISMRenderStateHelper>(GroupEntity, &EntityManager
							, RenderPrimitiveFragment, OverrideMaterialsPtr, RenderISMFragment);
					}
					else
					{
						RenderStateFragment.CreateRenderStateHelper<FMassDynamicDenseISMRenderStateHelper>(GroupEntity, &EntityManager
							, RenderPrimitiveFragment, OverrideMaterialsPtr, RenderISMFragment);
					}
				});
		}

		static void BuildISMGroupEntity(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity, FMassISMGroupCreationParams& Params)
		{
			FISMGroupCommonBuildParams Common;
			Common.GroupTransform = Params.GroupTransform;
			Common.StaticMesh = Params.StaticMesh;
			Common.VisualizationFlags = Params.VisualizationFlags;
			Common.OverrideMaterials = MoveTemp(Params.OverrideMaterials);
			Common.OverlayMaterial = Params.OverlayMaterial;
			Common.RuntimeVirtualTextures = MoveTemp(Params.RuntimeVirtualTextures);
			Common.DetailMode = Params.DetailMode;
			Common.bReverseCulling = Params.bReverseCulling;
			Common.InstancingRandomSeed = Params.InstancingRandomSeed;
			Common.InstanceMinDrawDistance = Params.InstanceMinDrawDistance;
			Common.InstanceStartCullDistance = Params.InstanceStartCullDistance;
			Common.InstanceEndCullDistance = Params.InstanceEndCullDistance;
			Common.InstanceLODDistanceScale = Params.InstanceLODDistanceScale;
			Common.bUseGpuLodSelection = Params.bUseGpuLodSelection;
			Common.bWithTransformFragment = true;
#if WITH_EDITOR
			Common.EditorVisualization = Params.EditorVisualization;
#endif // WITH_EDITOR

			BuildISMGroupEntityCommon(EntityManager, GroupEntity, Common
				, [&EntityManager, GroupEntity, &Params](const FTransformFragment& TransformFragment
					, FMassRenderISMFragment& RenderISMFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment
					, FMassPrimitiveRenderStateFragment& RenderStateFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsPtr)
				{
					RenderISMFragment.GroupMode = EMassISMGroupMode::SlotBacked;
					RenderISMFragment.NumLiveInstances = Params.InstanceData.Num();
					RenderISMFragment.PerInstanceSMData = MoveTemp(Params.InstanceData);
					RenderISMFragment.PerInstanceSMCustomData = MoveTemp(Params.PerInstanceCustomData);
					RenderISMFragment.AdditionalRandomSeeds = MoveTemp(Params.AdditionalRandomSeeds);
					RenderISMFragment.PerInstanceRandomIDs = MoveTemp(Params.PerInstanceRandomIDs);

					if (Params.LocalBounds.IsSet())
					{
						RenderPrimitiveFragment.LocalBounds = Params.LocalBounds.GetValue();
						RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(TransformFragment.GetTransform());
						RenderISMFragment.bBoundsAuthored = true;
					}
					else
					{
						// The create pass rebuilds these right before the proxy build. Computed here as well so the group reports
						// its bounds from the moment it exists, and so a move before the first proxy build has local bounds to transform.
						CalculateInstancedStaticMeshBounds(TransformFragment, RenderISMFragment, RenderPrimitiveFragment.LocalBounds
							, RenderPrimitiveFragment.WorldBounds);
					}

					RenderStateFragment.CreateRenderStateHelper<FMassISMRenderStateHelper>(GroupEntity, &EntityManager, RenderPrimitiveFragment
						, OverrideMaterialsPtr, RenderISMFragment);
				});
		}
	}

	void FMassISMGroupCreationParams::SetInstanceTransforms(const TConstArrayView<FTransform> InstanceTransforms)
	{
		InstanceData.Empty(InstanceTransforms.Num());
		for (const FTransform& InstanceTransform : InstanceTransforms)
		{
			InstanceData.Emplace(InstanceTransform.ToMatrixWithScale());
		}
	}

	void FMassISMGroupCreationParams::InitializeFromDescriptor(const FISMComponentDescriptorBase& Descriptor)
	{
		FMassVisualizationMeshFragment& Flags = VisualizationFlags;
		Flags.Mobility = Descriptor.Mobility;
		Flags.VirtualTextureRenderPassType = Descriptor.VirtualTextureRenderPassType;
		Flags.LightmapType = Descriptor.LightmapType;
		Flags.LightingChannels = Descriptor.LightingChannels;
		Flags.RayTracingGroupId = Descriptor.RayTracingGroupId;
		Flags.RayTracingGroupCullingPriority = Descriptor.RayTracingGroupCullingPriority;
		Flags.CustomDepthStencilWriteMask = Descriptor.CustomDepthStencilWriteMask;
		Flags.VirtualTextureCullMips = Descriptor.VirtualTextureCullMips;
		Flags.TranslucencySortPriority = Descriptor.TranslucencySortPriority;
		Flags.StaticLightMapResolution = Descriptor.bOverrideLightMapRes ? Descriptor.OverriddenLightMapRes : 0;
		Flags.CustomDepthStencilValue = Descriptor.CustomDepthStencilValue;
		Flags.CastShadow = Descriptor.bCastShadow;
		Flags.EmissiveLightSource = Descriptor.bEmissiveLightSource;
		Flags.AffectDynamicIndirectLighting = Descriptor.bAffectDynamicIndirectLighting;
		Flags.AffectIndirectLightingWhileHidden = Descriptor.bAffectDynamicIndirectLightingWhileHidden;
		Flags.AffectDistanceFieldLighting = Descriptor.bAffectDistanceFieldLighting;
		Flags.CastDynamicShadow = Descriptor.bCastDynamicShadow;
		Flags.CastStaticShadow = Descriptor.bCastStaticShadow;
		Flags.CastVolumetricTranslucentShadow = Descriptor.bCastVolumetricTranslucentShadow;
		Flags.CastContactShadow = Descriptor.bCastContactShadow;
		Flags.SelfShadowOnly = Descriptor.bSelfShadowOnly;
		Flags.CastFarShadow = Descriptor.bCastFarShadow;
		Flags.CastInsetShadow = Descriptor.bCastInsetShadow;
		Flags.CastCinematicShadow = Descriptor.bCastCinematicShadow;
		Flags.CastHiddenShadow = Descriptor.bCastHiddenShadow;
		Flags.CastShadowAsTwoSided = Descriptor.bCastShadowAsTwoSided;
		Flags.ReceivesDecals = Descriptor.bReceivesDecals;
		Flags.UseAsOccluder = Descriptor.bUseAsOccluder;
		Flags.RenderCustomDepth = Descriptor.bRenderCustomDepth;
		Flags.HiddenInGame = Descriptor.bHiddenInGame;
		Flags.RenderInMainPass = Descriptor.bRenderInMainPass;
		Flags.RenderInDepthPass = Descriptor.bRenderInDepthPass;
		Flags.VisibleInRayTracing = Descriptor.bVisibleInRayTracing;
		Flags.VisibleInReflections = Descriptor.bVisibleInReflections;
		Flags.EvaluateWorldPositionOffset = Descriptor.bEvaluateWorldPositionOffset;
		Flags.WorldPositionOffsetDisableDistance = Descriptor.WorldPositionOffsetDisableDistance;
		Flags.NanitePixelProgrammableDistance = static_cast<float>(Descriptor.NanitePixelProgrammableDistance);
		Flags.ShadowCacheInvalidationBehavior = Descriptor.ShadowCacheInvalidationBehavior;

		bReverseCulling = Descriptor.bReverseCulling;
		InstanceMinDrawDistance = Descriptor.InstanceMinDrawDistance;
		InstanceStartCullDistance = Descriptor.InstanceStartCullDistance;
		InstanceEndCullDistance = Descriptor.InstanceEndCullDistance;
		InstanceLODDistanceScale = Descriptor.InstanceLODDistanceScale;
		bUseGpuLodSelection = Descriptor.bUseGpuLodSelection;
		DetailMode = Descriptor.DetailMode;
	}

	void FMassISMGroupCreationParams::InitializeFromDescriptorWithAssets(const FISMComponentDescriptor& Descriptor)
	{
		InitializeFromDescriptor(Descriptor);

		// Mirrors FISMComponentDescriptor::InitComponent, except the duplication of other non-asset materials, which needs an owning component.
		auto ResolveRedundantInstance = [](UMaterialInterface* Material) -> UMaterialInterface*
		{
			const UMaterialInstance* Instance = Material && !Material->IsAsset() ? Cast<UMaterialInstance>(Material) : nullptr;
			return Instance && Instance->IsRedundant() ? Instance->Parent.Get() : Material;
		};

		StaticMesh = Descriptor.StaticMesh;
		OverrideMaterials.Reset(Descriptor.OverrideMaterials.Num());
		for (UMaterialInterface* OverrideMaterial : Descriptor.OverrideMaterials)
		{
			OverrideMaterials.Add(ResolveRedundantInstance(OverrideMaterial));
		}
		OverlayMaterial = ResolveRedundantInstance(Descriptor.OverlayMaterial);
		RuntimeVirtualTextures.Reset(Descriptor.RuntimeVirtualTextures.Num());
		RuntimeVirtualTextures.Append(Descriptor.RuntimeVirtualTextures);
	}

	FMassEntityHandle CreateISMGroupEntity(FMassEntityManager& EntityManager, FMassISMGroupCreationParams&& Params)
	{
		check(IsInGameThread());

		const int32 InstanceCount = Params.InstanceData.Num();
		if (!ensureMsgf(Params.StaticMesh.IsValid(), TEXT("An ISM group needs a static mesh"))
			|| !ensureMsgf(InstanceCount > 0, TEXT("An ISM group needs at least one instance; the create pass destroys an empty group"))
			|| !ensureMsgf(Params.InstanceData.GetMaxIndex() == InstanceCount, TEXT("An ISM group's slots must have no hole, since GPU instance ordinals follow the slot order")))
		{
			return FMassEntityHandle();
		}

		if (!ensureMsgf(Params.PerInstanceCustomData.Num() % InstanceCount == 0
			, TEXT("%d custom data floats do not divide among %d instances; the group renders without custom data"), Params.PerInstanceCustomData.Num(), InstanceCount))
		{
			Params.PerInstanceCustomData.Reset();
		}

		const int32 NumRandomIDs = Params.PerInstanceRandomIDs.Num();
		if (NumRandomIDs != 0
			&& !testableEnsureMsgf(NumRandomIDs == InstanceCount, "%d random IDs for %d instances, so the seeds generate them instead", NumRandomIDs, InstanceCount))
		{
			Params.PerInstanceRandomIDs.Reset();
		}

		const FMassEntityHandle GroupEntity = EntityManager.ReserveEntity();
		if (EntityManager.CanMutateSynchronously())
		{
			Private::BuildISMGroupEntity(EntityManager, GroupEntity, Params);
		}
		else
		{
			EntityManager.Defer().PushCommand<FMassDeferredCommand<EMassCommandOperationType::Create>>(
				[GroupEntity, Params = MoveTemp(Params)](FMassEntityManager& InEntityManager) mutable
				{
					Private::BuildISMGroupEntity(InEntityManager, GroupEntity, Params);
				});
		}
		return GroupEntity;
	}

	bool SetISMGroupTransform(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity, const FTransform& GroupTransform)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(GroupEntity))
		{
			return false;
		}

		const bool bIsBuilt = EntityManager.IsEntityBuilt(GroupEntity);
		if (bIsBuilt)
		{
			const FMassRenderISMFragment* RenderISMFragment = EntityManager.GetFragmentDataPtr<FMassRenderISMFragment>(GroupEntity);
			if (RenderISMFragment == nullptr || RenderISMFragment->GroupMode != EMassISMGroupMode::SlotBacked)
			{
				return false;
			}
		}

		// A group still waiting on its deferred build has no fragment to read or write yet, so GroupMode is re-checked at flush.
		// A synchronous write while processing would also race the worker processors reading this archetype, so it takes the same route.
		if (!bIsBuilt || EntityManager.RequiresDeferredCommands())
		{
			EntityManager.Defer().PushCommand<FMassDeferredCommand<EMassCommandOperationType::Set>>(
				[GroupEntity, GroupTransform](FMassEntityManager& InEntityManager)
				{
					if (InEntityManager.IsEntityValid(GroupEntity) && InEntityManager.IsEntityBuilt(GroupEntity))
					{
						Private::ApplyISMGroupTransform(InEntityManager, GroupEntity, GroupTransform);
					}
				});
			return true;
		}

		Private::ApplyISMGroupTransform(EntityManager, GroupEntity, GroupTransform);
		return true;
	}

	void DestroyISMGroupEntity(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(GroupEntity))
		{
			return;
		}
		// A reserved handle is released only by its deferred build, so its destroy queues behind that build.
		if (EntityManager.CanMutateSynchronously() && EntityManager.IsEntityBuilt(GroupEntity))
		{
			EntityManager.DestroyEntity(GroupEntity);
		}
		else
		{
			EntityManager.Defer().DestroyEntity(GroupEntity);
		}
	}

	FBoxSphereBounds ComputeInstanceGroupBounds(const UStaticMesh* StaticMesh, const TConstArrayView<FTransform> Transforms)
	{
		FBox LocalBox(ForceInit);
		if (StaticMesh != nullptr)
		{
			const FBox MeshBox = StaticMesh->GetBoundingBox();
			for (const FTransform& InstanceTransform : Transforms)
			{
				LocalBox += MeshBox.TransformBy(InstanceTransform);
			}
		}

		return FBoxSphereBounds(LocalBox.IsValid ? LocalBox : FBox(ForceInitToZero));
	}

	bool TryGetISMGroupVisualInfo(const FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity, FMassISMGroupVisualInfo& OutInfo)
	{
		OutInfo = FMassISMGroupVisualInfo();
		if (!EntityManager.IsEntityActive(GroupEntity))
		{
			return false;
		}

		const FMassEntityView EntityView(EntityManager, GroupEntity);
		const FMassRenderISMFragment* RenderISM = EntityView.GetFragmentDataPtr<FMassRenderISMFragment>();
		const FMassRenderPrimitiveFragment* RenderPrimitive = EntityView.GetFragmentDataPtr<FMassRenderPrimitiveFragment>();
		if (RenderISM == nullptr || RenderPrimitive == nullptr)
		{
			return false;
		}

		const FMassVisualizationMeshFragment* VisualizationMesh = EntityView.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
		OutInfo.StaticMesh = RenderISM->GetStaticMesh();
		OutInfo.NumLiveInstances = RenderISM->NumLiveInstances;
		OutInfo.bIsVisibleInGame = RenderPrimitive->bIsVisible && (VisualizationMesh == nullptr || !VisualizationMesh->HiddenInGame);
		return true;
	}

	FMassEntityHandle CreateDynamicISMGroupEntity(FMassEntityManager& EntityManager, FMassDynamicISMGroupCreationParams&& Params)
	{
		check(IsInGameThread());

		const UWorld* World = EntityManager.GetWorld();
		if (World != nullptr && World->GetNetMode() == NM_DedicatedServer)
		{
			return FMassEntityHandle();
		}

		if (!ensureMsgf(Params.StaticMesh.IsValid(), TEXT("A dynamic ISM group needs a static mesh")))
		{
			return FMassEntityHandle();
		}

		const FMassEntityHandle GroupEntity = EntityManager.ReserveEntity();
		if (EntityManager.CanMutateSynchronously())
		{
			Private::BuildDynamicISMGroupEntity(EntityManager, GroupEntity, Params);
		}
		else
		{
			EntityManager.Defer().PushCommand<FMassDeferredCommand<EMassCommandOperationType::Create>>(
				[GroupEntity, Params = MoveTemp(Params)](FMassEntityManager& InEntityManager) mutable
				{
					Private::BuildDynamicISMGroupEntity(InEntityManager, GroupEntity, Params);
				});
		}
		return GroupEntity;
	}

	bool UpdateDynamicISMGroupDense(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity, FMassISMDenseBatchUpdate& InOutBatch)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(GroupEntity) || !EntityManager.IsEntityBuilt(GroupEntity))
		{
			return false;
		}

		const FMassEntityView EntityView(EntityManager, GroupEntity);
		const FMassRenderISMFragment* RenderISMFragment = EntityView.GetFragmentDataPtr<FMassRenderISMFragment>();
		FMassPrimitiveRenderStateFragment* RenderStateFragment = EntityView.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>();
		if (RenderISMFragment == nullptr
			|| RenderISMFragment->GroupMode != EMassISMGroupMode::DynamicDense
			|| RenderStateFragment == nullptr
			|| !RenderStateFragment->HasRenderStateHelper())
		{
			return false;
		}

		FMassISMRenderStateHelperBase& HelperBase =
			static_cast<FMassISMRenderStateHelperBase&>(RenderStateFragment->GetRenderStateHelper());
		checkSlow(HelperBase.GetGroupMode() == EMassISMGroupMode::DynamicDense);
		static_cast<FMassDynamicDenseISMRenderStateHelper&>(HelperBase).UpdateDenseInstances(InOutBatch);
		return true;
	}

	bool ApplyDynamicISMGroupDelta(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity
		, const FMassISMDeltaBatchUpdate& Delta, TArray<FPrimitiveInstanceId>* OutAddedIds)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(GroupEntity) || !EntityManager.IsEntityBuilt(GroupEntity))
		{
			return false;
		}

		const FMassEntityView EntityView(EntityManager, GroupEntity);
		const FMassRenderISMFragment* RenderISMFragment = EntityView.GetFragmentDataPtr<FMassRenderISMFragment>();
		FMassPrimitiveRenderStateFragment* RenderStateFragment = EntityView.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>();
		if (RenderISMFragment == nullptr
			|| RenderStateFragment == nullptr
			|| RenderISMFragment->GroupMode != EMassISMGroupMode::DynamicManaged
			|| !RenderStateFragment->HasRenderStateHelper())
		{
			return false;
		}

		FMassISMRenderStateHelperBase& HelperBase =
			static_cast<FMassISMRenderStateHelperBase&>(RenderStateFragment->GetRenderStateHelper());
		checkSlow(HelperBase.GetGroupMode() == EMassISMGroupMode::DynamicManaged);
		static_cast<FMassDynamicManagedISMRenderStateHelper&>(HelperBase).ApplyDelta(RenderISMFragment->GroupTransform, Delta, OutAddedIds);
		return true;
	}

	void InvalidateDynamicISMGroupRenderState(FMassEntityManager& EntityManager, const FMassEntityHandle GroupEntity)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(GroupEntity))
		{
			return;
		}

		auto InvalidateBuiltEntity = [GroupEntity](FMassEntityManager& InEntityManager)
		{
			if (!InEntityManager.IsEntityValid(GroupEntity) || !InEntityManager.IsEntityBuilt(GroupEntity))
			{
				return;
			}
			FMassPrimitiveRenderStateFragment* RenderStateFragment =
				InEntityManager.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>(GroupEntity);
			if (RenderStateFragment != nullptr && RenderStateFragment->HasRenderStateHelper())
			{
				RenderStateFragment->GetRenderStateHelper().InvalidateRenderState(nullptr);
			}
		};

		if (!EntityManager.IsEntityBuilt(GroupEntity))
		{
			EntityManager.Defer().PushCommand<FMassDeferredCommand<EMassCommandOperationType::Set>>(MoveTemp(InvalidateBuiltEntity));
			return;
		}

		InvalidateBuiltEntity(EntityManager);
	}
}
