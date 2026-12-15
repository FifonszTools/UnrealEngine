// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/Transform.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "PrimitiveComponentId.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API PACKEDMESH_API

class UMaterialInterface;
class UPackedMesh;
class UWorld;

namespace UE::SceneGraph::PackedMesh
{
	struct FDetachedPackedMeshBatchRenderState;
	struct FDetachedPackedMeshBatchPhysicsState;

	/**
	 * Everything needed to present an unloaded packed mesh entity without a live verse::mesh_component:
	 * the resolved UPackedMesh asset, component-level effective descriptor overrides, component-level unique
	 * material overrides, and collision gates.
	 */
	struct FDetachedPackedMeshDesc
	{
		TObjectPtr<UPackedMesh> PackedMesh;
		FEffectiveDescriptorComponentInputs ComponentInputs;
		TArray<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials;
		bool bCollidable = false;
		bool bQueryable = false;
	};

	/**
	 * Component-less rendering and static physics presentation for one unloaded packed mesh entity (used by
	 * EntityMetaDataProxies). Owns one instanced scene primitive and one static body batch per FPackedMeshBatch,
	 * mirroring FMeshEntityComponentImpl_PackedMesh without requiring a loaded verse::entity or verse::mesh_component.
	 *
	 * Removing from the world retires any render state the rendering thread can still reach onto a game-thread
	 * core ticker so unloading or handing off to a loaded entity never flushes the rendering thread.
	 * Game thread only.
	 */
	class FDetachedPackedMeshInstance
	{
	public:
		UE_API FDetachedPackedMeshInstance(UWorld& InWorld, const FDetachedPackedMeshDesc& InDesc, const FTransform& InWorldTransform);
		UE_API ~FDetachedPackedMeshInstance();

		FDetachedPackedMeshInstance(const FDetachedPackedMeshInstance&) = delete;
		FDetachedPackedMeshInstance& operator=(const FDetachedPackedMeshInstance&) = delete;

		/** Registers eligible batch scene proxies and creates static physics bodies in the world. */
		UE_API void AddToWorld();

		/** Moves batch scene proxies (recreating proxies since instance data is primitive-relative) and updates physics bodies. */
		UE_API void UpdateTransform(const FTransform& NewWorldTransform);

		/** Removes batch scene proxies (retiring any still exposed to the render thread) and destroys physics bodies. */
		UE_API void RemoveFromWorld();

		/** Re-evaluates per-batch r.DetailMode gating while added to the world. */
		UE_API void RefreshDetailModeGates();

		/** Number of batches currently registered in the render scene. */
		UE_API int32 GetNumActiveRenderStates() const;

		/** Total number of initialized static physics bodies across all batches. */
		UE_API int32 GetNumPhysicsBodies() const;

		/** Primitive scene IDs of all active batch render states (useful for tests/diagnostics). */
		UE_API void GetPrimitiveSceneIds(TArray<FPrimitiveComponentId>& OutIds) const;

		UPackedMesh* GetPackedMesh() const { return PackedMesh.Get(); }

	private:
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<UPackedMesh> PackedMesh;
		FEffectiveDescriptorComponentInputs ComponentInputs;
		TArray<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials;
		FTransform WorldTransform;
		bool bCollidable = false;
		bool bQueryable = false;
		bool bAddedToWorld = false;

		TArray<TUniquePtr<FDetachedPackedMeshBatchRenderState>> RenderStates;
		TArray<TUniquePtr<FDetachedPackedMeshBatchPhysicsState>> PhysicsStates;
		FDelegateHandle DetailModeChangedHandle;
	};

	/** Frees any retired detached batch render states the render thread no longer references. Game thread only. */
	UE_API void ReleaseRetiredDetachedBatchRenderStates();

	/** Flushes the render thread and frees all retired detached batch render states; called at module shutdown. Game thread only. */
	UE_API void ShutdownRetiredDetachedBatchRenderStates();
}

#undef UE_API
