// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/InstancedStaticMeshComponent.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/SparseArray.h"
#include "Mass/EntityHandle.h"
#include "Math/BoxSphereBounds.h"
#include "Math/Transform.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/Optional.h"
#include "UObject/WeakObjectPtr.h"

class UMaterialInterface;
class URuntimeVirtualTexture;
class UStaticMesh;
struct FISMComponentDescriptor;
struct FISMComponentDescriptorBase;
struct FMassEntityManager;

#define UE_API MASSENGINE_API

namespace UE::MassEngine::Mesh
{
	/**
	 * Everything an ISM group entity is built from when its instances are authored up front, rather than batched from instance entities by UMassInstantiateStaticMeshAndCreateISMRenderStateProcessor.
	 * Owning arrays, not views: creation can be deferred past the caller's frame, so the request has to carry its data.
	 */
	struct FMassISMGroupCreationParams
	{
		/** The group's own transform, which becomes the primitive's LocalToWorld. */
		FTransform GroupTransform = FTransform::Identity;

		/** Required, and referenced weakly like FMassStaticMeshFragment::Mesh, so the caller keeps it alive. */
		TWeakObjectPtr<const UStaticMesh> StaticMesh;

		/**
		 * Required, at least one: the instance slots in the container the group keeps them in, each a matrix relative to GroupTransform, in slot order and without holes.
		 * Moved into the group as they are, so a producer holding matrices pays no per-instance work on the game thread.
		 * SetInstanceTransforms fills this from transforms for a producer that holds those instead.
		 */
		TSparseArray<FInstancedStaticMeshInstanceData> InstanceData;

		/**
		 * Optional group-local bounds of the instances, in GroupTransform's space.
		 * When set, neither the build nor the first proxy build walks the instances for them.
		 * They are taken as authored and transformed on a group move.
		 */
		TOptional<FBoxSphereBounds> LocalBounds;

		/** Optional, a multiple of InstanceData.Num() whose quotient is the per-instance float count. */
		TArray<float> PerInstanceCustomData;

		/** Optional seeds past the first, each covering the instances from its StartInstanceIndex, as on UInstancedStaticMeshComponent. */
		TArray<FInstancedStaticMeshRandomSeed> AdditionalRandomSeeds;

		/**
		 * Optional per-instance random values in slot order, in place of the ones generated from InstancingRandomSeed and AdditionalRandomSeeds.
		 * A producer whose instances were reordered after generation carries them, since the seeds no longer reproduce them.
		 */
		TArray<float> PerInstanceRandomIDs;

		/** The visual flags every instance shares. */
		FMassVisualizationMeshFragment VisualizationFlags;

		/** Optional slot-aligned material overrides, where an empty array or a null slot keeps the asset's material. */
		TArray<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials;

		/**
		 * Optional material drawn over every instance, as UMeshComponent::OverlayMaterial.
		 * Referenced weakly and resolved at each proxy build, like OverrideMaterials.
		 * The caller keeps it alive for as long as the group's proxy exists.
		 */
		TWeakObjectPtr<UMaterialInterface> OverlayMaterial;

		/**
		 * Optional virtual textures the group renders into, as UPrimitiveComponent::RuntimeVirtualTextures.
		 * Kept weakly in a per-entity fragment the garbage collector does not see.
		 * Each proxy build resolves them and leaves out one collected since.
		 * A collection takes effect at the next proxy build, not before.
		 */
		TArray<TWeakObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;

		/** The group draws only while r.DetailMode is at least this, as UPrimitiveComponent::DetailMode. */
		TEnumAsByte<EDetailMode> DetailMode = DM_Low;

#if WITH_EDITOR
		/**
		 * Optional editor presentation, which selects the editor variant of the group archetype.
		 * Fixed at creation: a group has no editor selection or visibility update of its own.
		 */
		TOptional<FMassEditorVisualizationFragment> EditorVisualization;
#endif // WITH_EDITOR

		/**
		 * Cull mode is per draw, so a group holding mirrored instances draws them inside out unless it reverses culling.
		 * Mirrored means a negative determinant of the instance transform, which is relative to the group.
		 * The group transform's own sign flips the whole draw and needs no reversal.
		 * A caller with instances of both signs splits them into two groups, one per sign, as the batching processor does.
		 */
		bool bReverseCulling = false;

		int32 InstancingRandomSeed = 0;

		/** Per-instance culling, as on UInstancedStaticMeshComponent; zero distances disable the fade. */
		int32 InstanceMinDrawDistance = 0;
		int32 InstanceStartCullDistance = 0;
		int32 InstanceEndCullDistance = 0;
		float InstanceLODDistanceScale = 1.0f;
		bool bUseGpuLodSelection = true;

		/** Replaces InstanceData with one slot per transform, converting on the calling thread. */
		UE_API void SetInstanceTransforms(TConstArrayView<FTransform> InstanceTransforms);

		/**
		 * Copies the render settings of an ISM component descriptor, as FISMComponentDescriptorBase::InitComponent applies them to a component.
		 * They land in VisualizationFlags, bReverseCulling, DetailMode and the per-instance culling above.
		 * Every other field is left out, as it is not a render setting of the group: collision, navigation export, HLOD and editor picking.
		 * The same goes for the component object's own flags: bVisible, bIsEditorOnly, bEnableDensityScaling and bEnableDiscardOnLoad.
		 */
		UE_API void InitializeFromDescriptor(const FISMComponentDescriptorBase& Descriptor);

		/**
		 * As InitializeFromDescriptor, plus the mesh, the override and overlay materials and the virtual textures of FISMComponentDescriptor.
		 * A non-asset material instance that repeats its parent is replaced by the parent.
		 * Other non-asset materials are taken as given.
		 * LocalTransform is left to the caller, which composes it into GroupTransform.
		 */
		UE_API void InitializeFromDescriptorWithAssets(const FISMComponentDescriptor& Descriptor);
	};

	/**
	 * Creates an ISM group entity carrying every instance in Params.
	 * It has the same composition as the groups the batching processor builds, so the render-state passes bring up, refresh and tear down its proxy exactly like theirs.
	 * The group has no instance entities: the caller owns the instance data and moves the whole group through SetISMGroupTransform.
	 * The returned handle is reserved right away and is valid to hand around, but the entity is only built synchronously outside Mass processing.
	 * Inside it, the build is deferred to the next command flush, so the fragments are not readable until then.
	 * Returns an unset handle when Params has no mesh or no instance, which the create pass would destroy as an empty group anyway.
	 * A mesh whose materials lack the InstancedStaticMeshes usage flag is accepted with a warning: unlike the batching processor, a pre-populated group has no per-entity fallback.
	 * Game thread only.
	 */
	UE_API FMassEntityHandle CreateISMGroupEntity(FMassEntityManager& EntityManager, FMassISMGroupCreationParams&& Params);

	/**
	 * Moves a group created by CreateISMGroupEntity.
	 * Writes the group transform and raises TransformChanged on it.
	 * The render-state dirty pass then rebuilds the bounds and refreshes the live proxy in place.
	 * Deferred to the next command flush while Mass is processing, or while the group's own build is still pending, so a move issued right after a deferred creation is kept.
	 * Returns false when the handle is already invalid or, outside Mass processing, no longer addresses a group.
	 * A deferred move is dropped at the flush only if the group was destroyed, or its own deferred build gave up because the mesh died, before the move ran.
	 * Game thread only.
	 */
	UE_API bool SetISMGroupTransform(FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity, const FTransform& GroupTransform);

	/**
	 * Destroys an ISM group entity created by CreateISMGroupEntity or CreateDynamicISMGroupEntity (Internal/Mesh/MassEngineDynamicISMGroupUtils.h),
	 * releasing its proxy through the render-state destroy observer.
	 * Do not call on auto-ISM batching groups while their instance entities hold live slots; those instances bind the group via a linked-entity
	 * requirement and would stop updating if the group is destroyed underneath them.
	 * Deferred to the next command flush while Mass is processing or while the group's build is still pending, immediate otherwise.
	 * Safe on a handle whose entity is already gone.
	 * Game thread only.
	 */
	UE_API void DestroyISMGroupEntity(FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity);
}

#undef UE_API
