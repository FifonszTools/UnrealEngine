// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Mesh/MassEngineMeshUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Async/ParallelFor.h"
#include "Containers/Array.h"
#include "InstanceData/InstanceDataHelpers.h"
#include "InstancedStaticMeshComponentHelper.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "Mass/EntityFragments.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverProcessor.h"
#include "Materials/Material.h"
#include "Math/Box.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshSceneProxyDesc.h"

namespace UE::MassEngine::Mesh
{
	namespace Private
	{
		/** Slots walked by one task of the instanced static mesh bounds walk. */
		static constexpr int32 BoundsWalkRangeSize = 4096;

		/** Below this slot count the bounds walk stays on the calling thread, where waking workers costs more than the walk. */
		static constexpr int32 BoundsWalkParallelMinSlotCount = 4 * BoundsWalkRangeSize;
	}

	bool IsDestroyEntityPass(FMassExecutionContext& ExecutionContext)
	{
		const FMassObserverExecutionContext* ObserverContext = ExecutionContext.GetAuxData().GetPtr<FMassObserverExecutionContext>();
		return ObserverContext && ObserverContext->GetOperationType() == EMassObservedOperation::DestroyEntity;
	}

	const FMatrix& GetTombstoneMatrix()
	{
		// Translation stays at the origin rather than somewhere distinctive: the slot is still uploaded, so a far-away point
		// would widen the GPU-side instance bounds past the CPU bounds this sentinel exists to exclude it from.
		static const FMatrix TombstoneMatrix = FTransform(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector).ToMatrixWithScale();
		return TombstoneMatrix;
	}

	bool IsTombstoneInstance(const FInstancedStaticMeshInstanceData& InstanceData)
	{
		// Whole-matrix match, since a zero scale alone is also how a caller hides an instance it still owns.
		// Zero tolerance keeps this to the sentinel itself rather than a ball around the origin; an instance zero-scaled at exactly the group origin matches too, harmlessly.
		return InstanceData.Transform.Equals(GetTombstoneMatrix(), 0.0);
	}

	void InitializePrimitiveFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment)
	{
		// Initialize properties not handled by InitializeFromPrimitiveComponent
		const UPrimitiveComponent* PrimitiveComponent = CastChecked<UPrimitiveComponent>(Component);
		TransformFragment.SetTransform(PrimitiveComponent->GetComponentToWorld());
		RenderPrimitiveFragment.bIsVisible = PrimitiveComponent->IsVisible();
		RenderPrimitiveFragment.bRasterizeAsFilledConvexVolume = PrimitiveComponent->bRasterizeAsFilledConvexVolume;
		RenderPrimitiveFragment.CustomPrimitiveData = PrimitiveComponent->GetCustomPrimitiveData();
		RenderPrimitiveFragment.DetailMode = PrimitiveComponent->DetailMode;
		RenderPrimitiveFragment.RuntimeVirtualTextures.Reset();
		RenderPrimitiveFragment.RuntimeVirtualTextures.Append(PrimitiveComponent->GetRuntimeVirtualTextures());
	}

	void InitializeStaticMeshFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment, FMassRenderStaticMeshFragment& RenderStaticMeshFragment)
	{
		InitializePrimitiveFragmentsFromComponent(Component, TransformFragment, RenderPrimitiveFragment);

		const UStaticMeshComponent* StaticMeshComponent = CastChecked<const UStaticMeshComponent>(Component);

		checkf(RenderStaticMeshFragment.StaticMeshSceneProxyDesc.IsValid(), TEXT("Expecting a valid scene proxy desc"));
		RenderStaticMeshFragment.StaticMeshSceneProxyDesc->InitializeFromStaticMeshComponent(StaticMeshComponent);

		UStaticMesh* StaticMesh = RenderStaticMeshFragment.StaticMeshSceneProxyDesc->StaticMesh;
		checkf(StaticMesh, TEXT("Expecting a valid static mesh at this point"));

		RenderPrimitiveFragment.LocalBounds = StaticMesh->GetBounds();
		RenderPrimitiveFragment.WorldBounds = RenderPrimitiveFragment.LocalBounds.TransformBy(TransformFragment.GetTransform());
	}

	void CalculateInstancedStaticMeshBounds(const FTransformFragment& TransformFragment, const FMassRenderISMFragment& RenderISMFragment, FBoxSphereBounds& OutLocalBounds, FBoxSphereBounds& OutWorldBounds)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MassEngine::CalculateISMBounds);

		UStaticMesh* StaticMesh = RenderISMFragment.InstancedStaticMeshSceneProxyDesc ? RenderISMFragment.InstancedStaticMeshSceneProxyDesc->StaticMesh : nullptr;
		checkf(StaticMesh, TEXT("Expecting a valid static mesh at this point"));

		OutLocalBounds = FBoxSphereBounds(FVector::ZeroVector, FVector::ZeroVector, 0.f);
		OutWorldBounds = OutLocalBounds;

		const FBox InstanceBounds = StaticMesh->GetBounds().GetBox();
		if (RenderISMFragment.PerInstanceSMData.Num() == 0 || !InstanceBounds.IsValid)
		{
			return;
		}

		// Auto-ISM groups never write their transform fragment, so world bounds equal local bounds and the second transform per instance is wasted.
		// Component-backed groups carry the source component's transform, so the identity is tested rather than assumed.
		const FTransform& ComponentTransform = TransformFragment.GetTransform();
		const bool bIdentityTransform = ComponentTransform.Equals(FTransform::Identity, 0.0);
		// Tombstoning decrements the live count in place, so a live count equal to the slot count proves there is no tombstone to filter.
		const bool bHasTombstones = RenderISMFragment.NumLiveInstances != RenderISMFragment.PerInstanceSMData.Num();
		const FMatrix ComponentTransformMatrix = bIdentityTransform ? FMatrix::Identity : ComponentTransform.ToMatrixWithScale();
		// Boxes only: a box union is exact in any order, so the ranges can be walked in parallel and merged.
		// The sphere is derived once from the merged box.
		// It is the box's circumscribed sphere, which can be larger than the one a per-instance sphere union would give.
		const int32 NumSlots = RenderISMFragment.PerInstanceSMData.GetMaxIndex();
		const int32 NumRanges = FMath::DivideAndRoundUp(NumSlots, Private::BoundsWalkRangeSize);
		TArray<FBox, TInlineAllocator<64>> LocalRangeBoxes;
		TArray<FBox, TInlineAllocator<64>> WorldRangeBoxes;
		LocalRangeBoxes.Init(FBox(ForceInit), NumRanges);
		WorldRangeBoxes.Init(FBox(ForceInit), bIdentityTransform ? 0 : NumRanges);

		const TSparseArray<FInstancedStaticMeshInstanceData>& PerInstanceSMData = RenderISMFragment.PerInstanceSMData;
		ParallelFor(TEXT("MassEngine::CalculateISMBounds"), NumRanges, 1,
			[&PerInstanceSMData, &LocalRangeBoxes, &WorldRangeBoxes, &InstanceBounds, &ComponentTransformMatrix, NumSlots, bHasTombstones, bIdentityTransform](const int32 RangeIndex)
			{
				FBox LocalBox(ForceInit);
				FBox WorldBox(ForceInit);
				const int32 EndSlot = FMath::Min(NumSlots, (RangeIndex + 1) * Private::BoundsWalkRangeSize);
				for (int32 SlotIndex = RangeIndex * Private::BoundsWalkRangeSize; SlotIndex < EndSlot; ++SlotIndex)
				{
					if (!PerInstanceSMData.IsValidIndex(SlotIndex))
					{
						continue;
					}

					const FInstancedStaticMeshInstanceData& InstanceSMData = PerInstanceSMData[SlotIndex];
					// Tombstoned slots would stretch the bounds back to the group origin with nothing rendering there.
					if (bHasTombstones && IsTombstoneInstance(InstanceSMData))
					{
						continue;
					}

					LocalBox += InstanceBounds.TransformBy(InstanceSMData.Transform);
					if (!bIdentityTransform)
					{
						WorldBox += InstanceBounds.TransformBy(InstanceSMData.Transform * ComponentTransformMatrix);
					}
				}

				LocalRangeBoxes[RangeIndex] = LocalBox;
				if (!bIdentityTransform)
				{
					WorldRangeBoxes[RangeIndex] = WorldBox;
				}
			},
			NumSlots < Private::BoundsWalkParallelMinSlotCount ? EParallelForFlags::ForceSingleThread : EParallelForFlags::None);

		FBox LocalBox(ForceInit);
		for (const FBox& RangeBox : LocalRangeBoxes)
		{
			LocalBox += RangeBox;
		}
		if (LocalBox.IsValid)
		{
			OutLocalBounds = FBoxSphereBounds(LocalBox);
		}

		if (bIdentityTransform)
		{
			OutWorldBounds = OutLocalBounds;
		}
		else
		{
			FBox WorldBox(ForceInit);
			for (const FBox& RangeBox : WorldRangeBoxes)
			{
				WorldBox += RangeBox;
			}
			if (WorldBox.IsValid)
			{
				OutWorldBounds = FBoxSphereBounds(WorldBox);
			}
		}
	}

	void InitializeISMFragmentsFromComponent(TNotNull<const UActorComponent*> Component, FTransformFragment& TransformFragment, FMassRenderPrimitiveFragment& RenderPrimitiveFragment, FMassRenderISMFragment& RenderISMFragment)
	{
		InitializePrimitiveFragmentsFromComponent(Component, TransformFragment, RenderPrimitiveFragment);

		const UInstancedStaticMeshComponent* ISMComponent = CastChecked<const UInstancedStaticMeshComponent>(Component);

		checkf(RenderISMFragment.InstancedStaticMeshSceneProxyDesc.IsValid(), TEXT("Expecting a valid scene proxy desc"));
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InitializeFromStaticMeshComponent(ISMComponent);

		// InitializeFromStaticMeshComponent above does not copy the ISM-only settings,
		// so copy them here as InitializeFromInstancedStaticMeshComponent would.
		// That initializer cannot be called directly: it also adopts the component's instance-data proxy, which stays Mass-owned.
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceMinDrawDistance = ISMComponent->InstanceMinDrawDistance;
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceStartCullDistance = ISMComponent->InstanceStartCullDistance;
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceEndCullDistance = ISMComponent->InstanceEndCullDistance;
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->InstanceLODDistanceScale = ISMComponent->InstanceLODDistanceScale;
		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->bUseGpuLodSelection = ISMComponent->bUseGpuLodSelection;

		RenderISMFragment.InstancedStaticMeshSceneProxyDesc->bCollisionEnabled = !!RenderISMFragment.InstancedStaticMeshSceneProxyDesc->bCollisionEnabled && !ISMComponent->bDisableCollision;
		RenderISMFragment.AdditionalRandomSeeds = ISMComponent->AdditionalRandomSeeds;
		// Every copied instance is live; see the header for what an empty source component costs the caller.
		RenderISMFragment.NumLiveInstances = ISMComponent->PerInstanceSMData.Num();
		// @todo optimize the TArray to TSparseArray copy here
		RenderISMFragment.PerInstanceSMData.Reset();
		RenderISMFragment.PerInstanceSMData.Reserve(ISMComponent->PerInstanceSMData.Num());
		for (const FInstancedStaticMeshInstanceData& Data : ISMComponent->PerInstanceSMData)
		{
			RenderISMFragment.PerInstanceSMData.Add(Data);
		}
		RenderISMFragment.PerInstanceSMCustomData = ISMComponent->PerInstanceSMCustomData;
		RenderISMFragment.InstancingRandomSeed = ISMComponent->InstancingRandomSeed;

		CalculateInstancedStaticMeshBounds(TransformFragment, RenderISMFragment, RenderPrimitiveFragment.LocalBounds, RenderPrimitiveFragment.WorldBounds);
	}


#if WITH_EDITOR
	void InitializePrimitiveSceneProxyDescFromEditorFragment(const FMassEditorVisualizationFragment& EditorMeshFragment, FPrimitiveSceneProxyDesc& PrimitiveSceneProxyDesc)
	{
		InitializePrimitiveSceneProxyDescFromEditorState(
			{
				.bShouldRenderSelected = static_cast<bool>(EditorMeshFragment.bShouldRenderSelected),
				.bHiddenInEditor = static_cast<bool>(EditorMeshFragment.bHiddenInEditor),
				.bLevelInstanceEditingState = static_cast<bool>(EditorMeshFragment.bLevelInstanceEditingState),
			}, PrimitiveSceneProxyDesc);
		PrimitiveSceneProxyDesc.OverlayColor = EditorMeshFragment.OverlayColor;
		PrimitiveSceneProxyDesc.bWantsEditorEffects = EditorMeshFragment.OverlayColor.A != 0;
	}

	void InitializePrimitiveSceneProxyDescFromEditorState(const FMassEditorPrimitiveVisualizationState& State, FPrimitiveSceneProxyDesc& PrimitiveSceneProxyDesc)
	{
		PrimitiveSceneProxyDesc.bShouldRenderSelected = State.bShouldRenderSelected;
		PrimitiveSceneProxyDesc.bSelected = State.bShouldRenderSelected;
		PrimitiveSceneProxyDesc.bIndividuallySelected = false;
		PrimitiveSceneProxyDesc.bIsHiddenEd = State.bHiddenInEditor;
		PrimitiveSceneProxyDesc.bIsVisibleEditor = !State.bHiddenInEditor;
		PrimitiveSceneProxyDesc.bLevelInstanceEditingState = State.bLevelInstanceEditingState;
	}
#endif // WITH_EDITOR

	void InitializeStaticMeshSceneProxyDescFromFragment(const FMassStaticMeshFragment& StaticMeshFragment,	const FMassVisualizationMeshFragment& MeshFragment, const FTransformFragment& TransformFragment, FStaticMeshSceneProxyDesc& StaticMeshSceneProxyDesc)
	{
		StaticMeshSceneProxyDesc.StaticMesh = const_cast<UStaticMesh*>(StaticMeshFragment.Mesh.Get());

		//////////////////////////////////////////////////////////////////////////////	
		// This should maybe be done by the RenderStateHelpers
		if (FStaticMeshRenderData* RenderData = StaticMeshSceneProxyDesc.StaticMesh ? StaticMeshSceneProxyDesc.StaticMesh->GetRenderData() : nullptr)
		{
			StaticMeshSceneProxyDesc.NaniteResources = RenderData->GetNaniteResources();
		}
#if WITH_EDITOR
		StaticMeshSceneProxyDesc.TextureStreamingTransformScale = TransformFragment.GetTransform().GetMaximumAxisScale();
#endif
		// This should maybe be done by the RenderStateHelpers
		//////////////////////////////////////////////////////////////////////////////	

		StaticMeshSceneProxyDesc.TranslucencySortPriority = MeshFragment.TranslucencySortPriority;
		StaticMeshSceneProxyDesc.CastShadow = MeshFragment.CastShadow;
		StaticMeshSceneProxyDesc.bCastShadowAsTwoSided = MeshFragment.CastShadowAsTwoSided;
		StaticMeshSceneProxyDesc.bCastHiddenShadow = MeshFragment.CastHiddenShadow;
		StaticMeshSceneProxyDesc.bCastFarShadow = MeshFragment.CastFarShadow;
		StaticMeshSceneProxyDesc.bCastInsetShadow = MeshFragment.CastInsetShadow;
		StaticMeshSceneProxyDesc.bCastContactShadow = MeshFragment.CastContactShadow;
		StaticMeshSceneProxyDesc.bAffectDynamicIndirectLighting = MeshFragment.AffectDynamicIndirectLighting;
		StaticMeshSceneProxyDesc.bAffectIndirectLightingWhileHidden = MeshFragment.AffectIndirectLightingWhileHidden;
		StaticMeshSceneProxyDesc.bReceivesDecals = MeshFragment.ReceivesDecals;
		StaticMeshSceneProxyDesc.bRenderCustomDepth = MeshFragment.RenderCustomDepth;
		StaticMeshSceneProxyDesc.CustomDepthStencilValue = (int32)MeshFragment.CustomDepthStencilValue;
		StaticMeshSceneProxyDesc.LightingChannels = MeshFragment.LightingChannels;
		StaticMeshSceneProxyDesc.bVisibleInReflections = MeshFragment.VisibleInReflections;
		StaticMeshSceneProxyDesc.bVisibleInRayTracing = MeshFragment.VisibleInRayTracing;
		StaticMeshSceneProxyDesc.Mobility = MeshFragment.Mobility;
		// FStaticMeshSceneProxyDesc::LightmapType hides the FPrimitiveSceneProxyDesc field FPrimitiveSceneProxy reads, so both are written as the component path does.
		StaticMeshSceneProxyDesc.LightmapType = MeshFragment.LightmapType;
		StaticMeshSceneProxyDesc.FPrimitiveSceneProxyDesc::LightmapType = MeshFragment.LightmapType;
		StaticMeshSceneProxyDesc.VirtualTextureRenderPassType = MeshFragment.VirtualTextureRenderPassType;
		StaticMeshSceneProxyDesc.RayTracingGroupCullingPriority = MeshFragment.RayTracingGroupCullingPriority;
		StaticMeshSceneProxyDesc.CustomDepthStencilWriteMask = MeshFragment.CustomDepthStencilWriteMask;
		StaticMeshSceneProxyDesc.ShadowCacheInvalidationBehavior = MeshFragment.ShadowCacheInvalidationBehavior;
		StaticMeshSceneProxyDesc.RayTracingGroupId = MeshFragment.RayTracingGroupId;
		StaticMeshSceneProxyDesc.VirtualTextureCullMips = MeshFragment.VirtualTextureCullMips;
		// Zero means no override, which falls back to the mesh resolution as UStaticMeshComponent::GetLightMapResolution does.
		StaticMeshSceneProxyDesc.StaticLightMapResolution = MeshFragment.StaticLightMapResolution > 0 || StaticMeshSceneProxyDesc.StaticMesh == nullptr
			? MeshFragment.StaticLightMapResolution
			: StaticMeshSceneProxyDesc.StaticMesh->GetPartial<FStaticMeshEngineData>().GetLightMapResolution();
		StaticMeshSceneProxyDesc.WorldPositionOffsetDisableDistance = MeshFragment.WorldPositionOffsetDisableDistance;
		StaticMeshSceneProxyDesc.NanitePixelProgrammableDistance = MeshFragment.NanitePixelProgrammableDistance;
		StaticMeshSceneProxyDesc.bEmissiveLightSource = MeshFragment.EmissiveLightSource;
		StaticMeshSceneProxyDesc.bAffectDistanceFieldLighting = MeshFragment.AffectDistanceFieldLighting;
		StaticMeshSceneProxyDesc.bCastDynamicShadow = MeshFragment.CastDynamicShadow;
		StaticMeshSceneProxyDesc.bCastStaticShadow = MeshFragment.CastStaticShadow;
		StaticMeshSceneProxyDesc.bCastVolumetricTranslucentShadow = MeshFragment.CastVolumetricTranslucentShadow;
		StaticMeshSceneProxyDesc.bSelfShadowOnly = MeshFragment.SelfShadowOnly;
		StaticMeshSceneProxyDesc.bCastCinematicShadow = MeshFragment.CastCinematicShadow;
		StaticMeshSceneProxyDesc.bUseAsOccluder = MeshFragment.UseAsOccluder;
		StaticMeshSceneProxyDesc.bRenderInMainPass = MeshFragment.RenderInMainPass;
		StaticMeshSceneProxyDesc.bRenderInDepthPass = MeshFragment.RenderInDepthPass;
		StaticMeshSceneProxyDesc.bEvaluateWorldPositionOffset = MeshFragment.EvaluateWorldPositionOffset;
		StaticMeshSceneProxyDesc.bCollisionEnabled = MeshFragment.CollisionEnabled;
		// bIsHidden rather than bIsVisible: FPrimitiveSceneProxy applies it to DrawInGame alone,
		// so editor views keep drawing a hidden-in-game mesh as they do for a component.
		StaticMeshSceneProxyDesc.bIsHidden = MeshFragment.HiddenInGame;
		StaticMeshSceneProxyDesc.CachedMaxDrawDistance = MeshFragment.MaxDrawDistance;

		if (MeshFragment.NeverDistanceCull)
		{
			StaticMeshSceneProxyDesc.CachedMaxDrawDistance = 0.0f;
		}
	}

	void InitializeInstanceStaticMeshSceneProxyDescFromFragment(const FMassStaticMeshFragment& StaticMeshFragment, const FMassVisualizationMeshFragment& MeshFragment, const FTransformFragment& TransformFragment, FInstancedStaticMeshSceneProxyDesc& ISMSceneProxyDesc)
	{
		InitializeStaticMeshSceneProxyDescFromFragment(StaticMeshFragment, MeshFragment, TransformFragment, ISMSceneProxyDesc);

		// A group-wide distance culls by the group bounds, which can span a level, so the group culls per instance
		ISMSceneProxyDesc.CachedMaxDrawDistance = 0.0f;
		ISMSceneProxyDesc.InstanceStartCullDistance = 0;
		// The SSE CeilToInt32 overflows above 2^30, so the clamped distance rounds as a double
		ISMSceneProxyDesc.InstanceEndCullDistance = MeshFragment.NeverDistanceCull
			? 0
			: static_cast<int32>(FMath::CeilToDouble(FMath::Clamp(static_cast<double>(MeshFragment.MaxDrawDistance), 0.0, static_cast<double>(MAX_int32))));
	};

	void BuildInstanceRandomIDs(const FMassRenderISMFragment& RenderISMFragment, TArray<float>& OutRandomIDs)
	{
		if (RenderISMFragment.PerInstanceRandomIDs.Num() == RenderISMFragment.PerInstanceSMData.Num())
		{
			OutRandomIDs = RenderISMFragment.PerInstanceRandomIDs;
		}
		else
		{
			OutRandomIDs.SetNumUninitialized(RenderISMFragment.PerInstanceSMData.Num());
			FInstanceDataHelpers::GenerateInstanceRandomIDs(RenderISMFragment.InstancingRandomSeed, RenderISMFragment.AdditionalRandomSeeds, OutRandomIDs);
		}
	}

	bool DoesMaterialSupportISMRendering(const UMaterialInterface& Material)
	{
		// Not CheckMaterialUsage_Concurrent, whose game-thread path sets missing usage flags on the material in the editor.
		const UMaterial* BaseMaterial = Material.GetMaterial_Concurrent();
		return !BaseMaterial || BaseMaterial->bUsedAsSpecialEngineMaterial || Material.GetUsageByFlag(MATUSAGE_InstancedStaticMeshes);
	}

	bool DoMeshMaterialsSupportISMRendering(const FMassStaticMeshFragment& StaticMeshFragment, const FMassOverrideMaterialsFragment* OverrideMaterialsFragment, const UMaterialInterface** OutFirstUnsupportedMaterial)
	{
		if (OutFirstUnsupportedMaterial)
		{
			*OutFirstUnsupportedMaterial = nullptr;
		}

		const UStaticMesh* StaticMesh = StaticMeshFragment.Mesh.Get();
		if (!StaticMesh)
		{
			return true;
		}

		const TConstArrayView<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials =
			OverrideMaterialsFragment ? OverrideMaterialsFragment->OverrideMaterials : TConstArrayView<TWeakObjectPtr<UMaterialInterface>>();
		const TArray<FStaticMaterial>& StaticMaterials = StaticMesh->GetStaticMaterials();
		for (int32 SlotIndex = 0; SlotIndex < StaticMaterials.Num(); ++SlotIndex)
		{
			// Override slot when set, asset slot otherwise - the resolution FStaticMeshComponentHelper::GetMaterial
			// applies before its Nanite override step, which is mirrored below.
			const UMaterialInterface* OverrideMaterial = OverrideMaterials.IsValidIndex(SlotIndex) ? OverrideMaterials[SlotIndex].Get() : nullptr;
			const UMaterialInterface* Material = OverrideMaterial ? OverrideMaterial : StaticMaterials[SlotIndex].MaterialInterface.Get();
			if (!Material)
			{
				continue;
			}

			if (!DoesMaterialSupportISMRendering(*Material))
			{
				if (OutFirstUnsupportedMaterial)
				{
					*OutFirstUnsupportedMaterial = Material;
				}
				return false;
			}

			// The Nanite material audit validates the resolved Nanite override rather than the slot material
			// (GetNaniteAuditMaterial applies GetNaniteOverride), so the override needs the flag too.
			// Checked regardless of whether this mesh takes the Nanite path: an over-approximation that costs batching, never pixels.
			const UMaterialInterface* NaniteOverride = Material->GetNaniteOverride();
			if (NaniteOverride && !DoesMaterialSupportISMRendering(*NaniteOverride))
			{
				if (OutFirstUnsupportedMaterial)
				{
					*OutFirstUnsupportedMaterial = NaniteOverride;
				}
				return false;
			}
		}
		return true;
	}

}
