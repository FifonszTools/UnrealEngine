// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "InstanceDataTypes.h"
#include "Mass/EntityHandle.h"
#include "Math/BoxSphereBounds.h"
#include "Math/Transform.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "UObject/WeakObjectPtr.h"

class UMaterialInterface;
class URuntimeVirtualTexture;
class UStaticMesh;
struct FMassEntityManager;

#define UE_API MASSENGINE_API

namespace UE::MassEngine::Mesh
{
	/**
	 * Creation parameters for a persistent dynamic ISM group entity that may start empty and accept runtime batch or delta updates.
	 * Dynamic groups are runtime-only and intentionally omit EditorVisualization.
	 * Destroyed with DestroyISMGroupEntity from Mesh/MassEngineISMGroupUtils.h.
	 */
	struct FMassDynamicISMGroupCreationParams
	{
		/** The group's fixed world transform (LocalToWorld). SetISMGroupTransform is not supported for dynamic groups. */
		FTransform GroupTransform = FTransform::Identity;

		/** Required, referenced weakly so the caller keeps it alive for as long as the group exists. */
		TWeakObjectPtr<const UStaticMesh> StaticMesh;

		/** The visual flags every instance shares. */
		FMassVisualizationMeshFragment VisualizationFlags;

		/** Optional slot-aligned material overrides. */
		TArray<TWeakObjectPtr<UMaterialInterface>> OverrideMaterials;

		/** Optional overlay material. */
		TWeakObjectPtr<UMaterialInterface> OverlayMaterial;

		/** Optional runtime virtual textures. */
		TArray<TWeakObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;

		/** Minimum detail mode at which the group draws. */
		TEnumAsByte<EDetailMode> DetailMode = DM_Low;

		/** Reverses triangle winding order on rendered instances (e.g. for negative-scale transforms). */
		bool bReverseCulling = false;

		/** Base seed used for PerInstanceRandom generation. */
		int32 InstancingRandomSeed = 0;

		/** Minimum draw distance in centimeters below which instances are culled (0 disables near culling). */
		int32 InstanceMinDrawDistance = 0;

		/** Distance in centimeters at which per-instance culling fade starts. */
		int32 InstanceStartCullDistance = 0;

		/** Distance in centimeters beyond which instances are culled (0 disables far distance culling). */
		int32 InstanceEndCullDistance = 0;

		/** Multiplier applied to static-mesh LOD transition distances for this group. */
		float InstanceLODDistanceScale = 1.0f;

		/** Enables GPU-driven per-instance LOD selection when supported by the mesh and platform. */
		bool bUseGpuLodSelection = true;

		/** Uses FInstanceDataManager(nullptr) for external-ID-tracked delta updates instead of dense-move batches. */
		bool bUseDeltaManager = false;
	};

	/** Dense per-frame batch update moved into the DynamicDenseGroup worker task. */
	struct FMassISMDenseBatchUpdate
	{
		/** Per-instance transforms for the current frame. */
		TArray<FTransform> Transforms;

		/** Optional previous-frame transforms for motion vectors; silently ignored unless PrevTransforms.Num() == Transforms.Num(). */
		TArray<FTransform> PrevTransforms;

		/**
		 * Optional tightly packed custom floats; silently ignored unless NumCustomDataFloats > 0
		 * and CustomDataFloats.Num() == Transforms.Num() * NumCustomDataFloats.
		 */
		TArray<float> CustomDataFloats;

		/** Optional entity handles aligned with Transforms, used only to derive reorder-stable PerInstanceRandom hashes. */
		TArray<FMassEntityHandle> InstanceEntityHandles;

		/** Optional sub-instance indices aligned with Transforms, combined with InstanceEntityHandles for PerInstanceRandom hashes when non-zero. */
		TArray<uint32> InstanceSubIndices;

		/** Number of custom floats per instance in CustomDataFloats. */
		int32 NumCustomDataFloats = 0;

		/** Group-local bounds covering all instances in Transforms. */
		FBoxSphereBounds LocalBounds = FBoxSphereBounds(ForceInitToZero);

		/** World-space bounds covering all instances in Transforms. */
		FBoxSphereBounds WorldBounds = FBoxSphereBounds(ForceInitToZero);

		/** Clears all per-instance arrays while keeping their allocated heap capacity for reuse. */
		void ResetArraysKeepCapacity()
		{
			Transforms.Reset();
			PrevTransforms.Reset();
			CustomDataFloats.Reset();
			InstanceEntityHandles.Reset();
			InstanceSubIndices.Reset();
		}
	};

	/** Incremental add/remove delta for a DynamicManagedGroup entity backed by FInstanceDataManager(nullptr). */
	struct FMassISMDeltaBatchUpdate
	{
		TConstArrayView<FPrimitiveInstanceId> RemoveIds;
		TConstArrayView<FTransform> AddTransforms;
		TConstArrayView<float> AddCustomDataFloats;
		int32 NumCustomDataFloatsPerInstance = 0;
	};

	/** Read-only visibility and count snapshot for an ISM group entity. */
	struct FMassISMGroupVisualInfo
	{
		const UStaticMesh* StaticMesh = nullptr;
		int32 NumLiveInstances = 0;
		bool bIsVisibleInGame = false;
	};

	/** Computes tight group-local bounds covering all Transforms for StaticMesh, or zero bounds when empty/null. */
	UE_API FBoxSphereBounds ComputeInstanceGroupBounds(const UStaticMesh* StaticMesh, TConstArrayView<FTransform> Transforms);

	/**
	 * Queries visibility, static mesh, and live instance count for an active ISM group entity.
	 * Returns false if the entity is invalid, inactive, or lacks ISM rendering fragments.
	 */
	UE_API bool TryGetISMGroupVisualInfo(const FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity, FMassISMGroupVisualInfo& OutInfo);

	/**
	 * Creates a persistent dynamic ISM group entity that may start with zero instances and stays alive across empty frames.
	 * When EntityManager.CanMutateSynchronously() is false, the build is deferred to the next command flush (so dense/delta
	 * updates return false until then, and if StaticMesh dies before the flush the reserved entity is released).
	 * Returns an unset handle on dedicated servers or when StaticMesh is null (triggers ensureMsgf where DO_ENSURE is enabled).
	 * Must be called on the game thread (verified via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	UE_API FMassEntityHandle CreateDynamicISMGroupEntity(FMassEntityManager& EntityManager, FMassDynamicISMGroupCreationParams&& Params);

	/**
	 * Replaces all instances in a DynamicDense group via an async worker task, or stages the batch until proxy creation.
	 * Moves needed input arrays into the worker task and keeps unused arrays' capacity warm on InOutBatch (emptied, Num == 0).
	 * Returns true if the batch was applied or staged, false if the group entity is invalid, unbuilt, or not a DynamicDense group.
	 * Must be called on the game thread (verified via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	UE_API bool UpdateDynamicISMGroupDense(FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity, FMassISMDenseBatchUpdate& InOutBatch);

	/**
	 * Applies incremental removals and additions to a DynamicManaged group through its encapsulated FInstanceDataManager.
	 * When OutAddedIds is non-null, fills it with one FPrimitiveInstanceId per added transform in Delta.AddTransforms.
	 * Returns true if the delta was applied, false if the group entity is invalid, unbuilt, or not a DynamicManaged group.
	 * Must be called on the game thread (verified via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	UE_API bool ApplyDynamicISMGroupDelta(FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity
		, const FMassISMDeltaBatchUpdate& Delta, TArray<FPrimitiveInstanceId>* OutAddedIds = nullptr);

	/**
	 * Invalidates a dynamic ISM group render state so it rebuilds on the next end-of-frame pass.
	 * Defers via command buffer if the group entity's build is still pending.
	 * Must be called on the game thread (verified via check(IsInGameThread()) where DO_CHECK is enabled).
	 */
	UE_API void InvalidateDynamicISMGroupRenderState(FMassEntityManager& EntityManager, FMassEntityHandle GroupEntity);
}

#undef UE_API
