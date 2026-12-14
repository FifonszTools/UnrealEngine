// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformerInstance.h"
#include "UObject/WeakObjectPtr.h"

class FReferenceCollector;
class UMeshEntityDeformerSubsystem;
struct FMeshEntityComponentImpl_Skinned;

/**
 * Runs the mesh deformer of a Scene Graph skinned mesh, with the same per-LOD rules as a skinned mesh component that sets no deformer of its own.
 * Used when SceneGraph.Mesh.MeshDeformers is set. Owned by the skinned implementation, which calls it around its world and render state changes.
 * The instances are hosted by the owning mesh_component, which outlives the implementation's render state.
 */
struct FMeshEntityDeformerHostImpl
{
	// InMeshImpl owns this host and outlives it.
	explicit FMeshEntityDeformerHostImpl(FMeshEntityComponentImpl_Skinned& InMeshImpl);

	// Stops the per-frame update if the host still has an instance.
	~FMeshEntityDeformerHostImpl();

	UE_NONCOPYABLE(FMeshEntityDeformerHostImpl);

	/**
	 * Replaces the instances with those of the deformer selected for the mesh.
	 * Called on the game thread when the implementation is added to the world and after its asset compiles,
	 * before the render state creates the mesh object, because a new instance can dirty the render state.
	 * Keeps the current instances while the asset is compiling.
	 */
	void CreateInstances();

	// Releases the instances and stops their per-frame update.
	void DestroyInstances();

	// Releases the render resources of the instances, with the mesh object they were allocated for.
	void ReleaseResources();

	/**
	 * Runs the deformer of the LOD the mesh object was last updated at. Called every frame after the render proxy updates.
	 * After a render state creation it first allocates the resources that ReleaseResources released.
	 */
	void EnqueueWork(bool bFromCreateRenderState);

	// Clears the same-frame skip so the EndFrame post-phase re-enqueues the deformer after a transform or pose update.
	void InvalidateLastEnqueuedFrame()
	{
		LastEnqueuedFrame.Reset();
	}

	// The instance of the deformer asset, null without one.
	UMeshDeformerInstance* GetInstance() const;

	// The instance that runs at LODIndex, null when that LOD has no deformer.
	UMeshDeformerInstance* GetInstanceForLOD(int32 LODIndex) const;

	// The instances, as the scene proxy desc and the mesh object dynamic data reference them.
	const FMeshDeformerInstanceSet& GetInstances() const
	{
		return Instances;
	}

	// Keeps the instances alive. Called by the owning implementation, which is not a UObject.
	void AddReferencedObjects(FReferenceCollector& Collector);

private:
	FMeshEntityComponentImpl_Skinned& MeshImpl;

	// The instances and the instance each LOD runs.
	FMeshDeformerInstanceSet Instances;

	// The world subsystem dispatching EnqueueWork every frame while this host has an instance.
	TWeakObjectPtr<UMeshEntityDeformerSubsystem> RegisteredSubsystem;

	// The frame (GFrameCounter) on which EnqueueWork last ran for this host, unset after ReleaseResources or InvalidateLastEnqueuedFrame.
	// Prevents the EndFrame post-phase from running the deformer a second time on a render-state creation frame.
	TOptional<uint64> LastEnqueuedFrame;
};
