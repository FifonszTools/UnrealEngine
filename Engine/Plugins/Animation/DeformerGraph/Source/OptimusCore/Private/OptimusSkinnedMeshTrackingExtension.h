// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/MeshDeformerInstance.h"
#include "Containers/StaticArray.h"
#include "OptimusDeformerInstance.h"
#include "PrimitiveComponentId.h"
#include "SceneExtensions.h"

class FRDGBuilder;
class FScene;
class FSceneInterface;
class FSkeletalMeshObject;

/**
 * Scene extension that tracks per-component deformer state on the render thread.
 * Entries are created on demand when MarkDeformed is called and removed via
 * PreSceneUpdate when primitives leave the scene.
 */
class FOptimusSkinnedMeshTrackingExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(OPTIMUSCORE_API, FOptimusSkinnedMeshTrackingExtension);

public:
	/** Output buffers one execution group wrote this frame, with the graph enqueue that wrote each buffer last. */
	struct FRecordedOutputs
	{
		void Record(EMeshDeformerOutputBuffer InBuffers, FOptimusGraphInvocation Writer);

		/** Returns the recorded buffers, except those that Reader's graph wrote last in an earlier enqueue. */
		EMeshDeformerOutputBuffer GetReadableBuffers(FOptimusGraphInvocation Reader) const;

		EMeshDeformerOutputBuffer GetWrittenBuffers() const;

		TStaticArray<FOptimusGraphInvocation, 3> Writers;
	};

	struct FComponentData
	{
		FRecordedOutputs EndOfFrameUpdateOutputs;
		FRecordedOutputs BeginInitViewsOutputs;
		/** Buffers written by the kernel that is being dispatched, set only between that kernel's pre and post submit. */
		EMeshDeformerOutputBuffer DispatchingKernelOutputs = EMeshDeformerOutputBuffer::None;
		uint32 DeformedFrame = 0;
		int8 LastLodIndex = INDEX_NONE;
		bool bInvalidatePreviousPosition = false;
	};

	using ISceneExtension::ISceneExtension;

	//~ ISceneExtension interface
	virtual ISceneExtensionUpdater* CreateUpdater() override;

	/**
	 * Marks a component as deformed and binds its passthrough vertex factory to its allocated deformer buffers.
	 * Records which deformer output buffers are written during each execution group.
	 */
	static void MarkDeformed(
		FRDGBuilder& GraphBuilder, 
		FSceneInterface* SceneInterface, 
		FPrimitiveComponentId ComponentId, 
		FSkeletalMeshObject* MeshObject,
		EMeshDeformerOutputBuffer OutputBuffers, 
		FName ExecutionGroup,
		FOptimusGraphInvocation Writer
		);

	/**
	 * RT: Returns which deformer output buffers are safe to read for a given component.
	 * For primary component reads (bIsPrimaryComponent=true), all recorded output buffers are returned
	 * since deformer instances on the same component are dispatched sequentially.
	 * For secondary component reads, only output buffers from execution groups that dispatched earlier
	 * than the reader's execution group are returned — same-group cross-component reads are excluded
	 * because their relative dispatch order is not guaranteed.
	 * Buffers that Reader's instance wrote last with the same graph in an earlier enqueue are never returned.
	 */
	static EMeshDeformerOutputBuffer GetReadableDeformedBuffers(
		FSceneInterface* SceneInterface, 
		FPrimitiveComponentId ComponentId,
		FName ReaderExecutionGroup, 
		bool bIsPrimaryComponent,
		FOptimusGraphInvocation Reader);

	/**
	 * RT: Brackets the dispatch of one kernel that writes the given buffers of a component.
	 * A read of those buffers gathered in between is bound to the kernel that writes them, so it can't bind the buffers themselves.
	 */
	static void BeginKernelWrite(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId, EMeshDeformerOutputBuffer OutputBuffers);
	static void EndKernelWrite(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId);

	/** RT: Returns the buffers of a component that the kernel being dispatched writes. */
	static EMeshDeformerOutputBuffer GetDispatchingKernelOutputs(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId);

private:
	class FUpdater;

	static FOptimusSkinnedMeshTrackingExtension* Get(FSceneInterface* SceneInterface);

	/** Map of component ID → tracking data. Accessed only on RT. */
	TMap<FPrimitiveComponentId, FComponentData> ComponentDataMap;
};
