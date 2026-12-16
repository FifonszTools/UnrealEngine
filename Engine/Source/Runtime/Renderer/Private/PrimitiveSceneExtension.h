// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"
#include "ScenePrivate.h"
#include "StateStream/PrimitiveStateStream.h"
#include "StateStream/RenderStateStreamConsumer.h"
#include "StateStream/StateStreamRenderInterface.h"

class FPrimitiveSceneInfo;

/** Each primitive entity binds its primitive's scene id: created walks then see only unbound entities, every other walk only bound ones. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::Primitive::FEntity, SceneData::FPrimitiveId);

/**
 * Reads the primitive state stream for the scene update, as FLightSceneExtension does for lights (the setup is described in StateStreamSceneProxyUtils.h).
 * A primitive's entity is created before its proxy is built, and given the proxy in the same tick, by the scene's add
 * (UE::StateStream::Primitive::CreateSceneProxy), and released with the proxy by its remove: the scene update (BeginUpdateScenePrimitives, EndUpdateScenePrimitives) adds the primitive to the scene when it consumes the creation, and removes it when it consumes the
 * release. The scene's remove command, which destroyed the resources, always runs ahead of that update: the release and the command are made
 * in one write scope, and a scene update is enqueued under the producer's tick lock (ENQUEUE_SCENE_UPDATE), so the update consuming the tick
 * holding the release runs after the command, and every update after the command consumes it.
 * FScene::Update and the scene extensions consuming a primitive component walk the components the producers changed on the render consumer
 * (UE::StateStream::GetRenderConsumer): a TRenderConsumerContext<Primitive::FEntity> context carries the primitive's id in SceneDataId.
 */
class FPrimitiveSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FPrimitiveSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/** Entity indices, in the order of the primitives they carry. */
	using FEntityIndexArray = TArray<int32, SceneRenderingAllocator>;

	/** The entities of ChangeSetStorage's removed and added primitives, from BeginUpdateScenePrimitives to EndUpdateScenePrimitives. */
	struct FPendingEntities
	{
		FEntityIndexArray Removed;
		FEntityIndexArray Added;
	};

	/**
	 * The primitive part of FScene::Update before the scene extensions' PreSceneUpdate, in the primitive pre-update window FScene::Update opened:
	 * gathers the primitives the stream removes, marked deleted, and adds. Fills ChangeSetStorage's removed and added primitives, and
	 * DeletedPrimitives with the scene infos to delete once the update is done.
	 */
	void BeginUpdateScenePrimitives(FRDGBuilder& GraphBuilder, FSceneUpdateChangeSetStorage& ChangeSetStorage, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives,
		FPendingEntities& OutPendingEntities);

	/** After the scene extensions' PreSceneUpdate and the light update: closes the primitive pre-update window, frees the removed primitives' ids, then allocates the added ones' and binds their entities. */
	void EndUpdateScenePrimitives(const FSceneUpdateChangeSetStorage& ChangeSetStorage, const FPendingEntities& PendingEntities);

	/** The scene's add command, on the render thread, after creating the proxy's resources: records the creation for the consumer's check
	 *  against the tick creating the entity. The primitive is still added when the renderer consumes that tick. */
	void AddCreateCommand(int32 EntityIndex);

	/** The scene's remove command, on the render thread, after destroying the resources of a proxy whose release reached no stream (released
	 *  once the world's state stream subsystem deinitialized): no update will consume that release, so the next one takes the primitive out of
	 *  the scene, or deletes it without adding it when it consumes its creation. */
	void RemoveStreamlessPrimitive(FPrimitiveSceneProxy& SceneProxy, int32 EntityIndex);

	/** Whether any primitive's ComponentType was written since the last update. */
	template<typename ComponentType>
	bool HasDirtyComponents() const
	{
		const UE::StateStream::FRenderStateStreamConsumer* RenderConsumer = UE::StateStream::GetRenderConsumer(&Scene);
		return RenderConsumer && RenderConsumer->NumDirtyComponents<UE::StateStream::Primitive::FEntity, ComponentType>() > 0;
	}

private:
	/** The deleted walks, then the streamless removes: a bound entity's primitive goes to the removed primitives, and the entity to
	 *  RemovedEntities; one created and released before this update never reached the scene and only goes to DeletedPrimitives, and a
	 *  streamless one whose creation is not consumed yet is left to ProcessAddedPrimitives. */
	void ProcessRemovedPrimitives(FSceneUpdateChangeSetStorage& ChangeSetStorage, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives,
		FEntityIndexArray& RemovedEntities);

	/** Created walk: gives each new primitive the transform it was created with, and lists it with its entity. One removed streamless
	 *  (RemoveStreamlessPrimitive) goes to DeletedPrimitives instead. */
	void ProcessAddedPrimitives(FRHICommandListBase& RHICmdList, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& AddedPrimitives,
		FEntityIndexArray& AddedEntities, TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator>& DeletedPrimitives) const;

	/** Sets the transform the stream created the primitive with, and its streaming state, when it moved since the scene's add command set it
	 *  (a move in the tick that added it) */
	static void ApplyAddedTransform(FRHICommandListBase& RHICmdList, FPrimitiveSceneProxy& SceneProxy, const FMatrix& LocalToWorld,
		const FBoxSphereBounds& WorldBounds, const FBoxSphereBounds& LocalBounds, const FVector& AttachmentRootPosition);

	/** In the allocation window: removes the primitives from the scene, drops their entities' binding and frees their ids. */
	void RemoveScenePrimitives(TConstArrayView<FPrimitiveSceneInfo*> RemovedPrimitives, TConstArrayView<int32> RemovedEntities);

	/** In the allocation window: allocates the added primitives' ids and binds their entities to them. */
	void AllocateScenePrimitives(TConstArrayView<FPrimitiveSceneInfo*> AddedPrimitives, TConstArrayView<int32> AddedEntities);

	/** A teleported primitive (FTeleportTag) or a snapped write (FSnapTransformTag) shows its newest transform as written, not blended from
	 *  where it was, until that tick shows as written. Before the added primitives take their transform and anything reads this frame's
	 *  transforms. No change while the frames land on their tick (no render loop). */
	void SnapTaggedTransforms();

	/** The entities of the primitives removed streamless since the previous update (RemoveStreamlessPrimitive), with their scene infos */
	TArray<TPair<FPrimitiveSceneInfo*, int32>> StreamlessRemoves;
};
