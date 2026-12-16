// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "PrimitiveSceneInfo.h"
#include "GPUSceneWriter.h"
#include "SceneRenderingAllocator.h"

struct FViewSceneChangeSet;

/**
 * The primitives a scene update removes and adds. They come from the primitive state stream (see FPrimitiveSceneExtension::BeginUpdateScenePrimitives),
 * as do the updates to the primitives in the scene.
 */

/** An instance update of a scene update: a primitive whose instances the stream changed, or a GPU scene defrag relocation. */
struct FPrimitiveInstanceUpdate
{
	/** The primitive whose instances are updated. */
	SceneData::FPrimitiveId ScenePrimitiveId;

	/** The primitive's bounds the update comes with. */
	FBoxSphereBounds WorldBounds;
	FBoxSphereBounds LocalBounds;

	/** Set by GPU scene defrag (r.GPUScene.Defrag.*) to force a reallocation of the primitive's instance/payload slots even though its
	 *  instance count/stride is unchanged, so they pack toward lower offsets. The normal update path then reconciles every consumer
	 *  (SceneCulling, Lumen) via the change set. */
	bool bForceReallocate = false;
};

/**
 * Change set that is valid before removes are processed and the scene data modified.
 * The referenced arrays have RDG life-time and can be safely used in RDG tasks.
 * However, the referenced data (primitive/proxy) and meaning of the persistent ID is not generally valid past the call in which this is passed. 
 * Thus, care need to be excercised.
 */
class FScenePreUpdateChangeSet
{
public:
	TConstArrayView<SceneData::FPrimitiveId> RemovedPrimitiveIds;
	TConstArrayView<FPrimitiveSceneInfo*> RemovedPrimitiveSceneInfos;
	const FViewSceneChangeSet* ViewUpdateChangeSet = nullptr;
};

/**
 * Change set that is valid before after adds are processed and the scene data is modified.
 * The referenced arrays have RDG life-time and can be safely used in RDG tasks.
 */
class FScenePostUpdateChangeSet
{
public:
	TConstArrayView<SceneData::FPrimitiveId> AddedPrimitiveIds;
	TConstArrayView<FPrimitiveSceneInfo*> AddedPrimitiveSceneInfos;
	const FViewSceneChangeSet* ViewUpdateChangeSet = nullptr;
};

/**
 * Container for scene change set, that can live on beyond the update function. Note that the values are not safe to interpret at all points
 * (e.g., a persistent ID of a removed item is not valid after the remove phase), but the arrays are valid as long as the RDG lives.
 */
struct FSceneUpdateChangeSetStorage
{
	/** Change sets of a scene update for the given view changes. */
	explicit FSceneUpdateChangeSetStorage(const FViewSceneChangeSet* InViewUpdateChangeSet = nullptr)
		: ViewUpdateChangeSet(InViewUpdateChangeSet)
	{
	}

	TArray<SceneData::FPrimitiveId, SceneRenderingAllocator> RemovedPrimitiveIds;
	TArray<FPrimitiveSceneInfo*,SceneRenderingAllocator> RemovedPrimitiveSceneInfos;

	TArray<SceneData::FPrimitiveId, SceneRenderingAllocator> AddedPrimitiveIds;
	TArray<FPrimitiveSceneInfo*, SceneRenderingAllocator> AddedPrimitiveSceneInfos;
	const FViewSceneChangeSet* ViewUpdateChangeSet = nullptr;

	FScenePreUpdateChangeSet PreUpdateChangeSet;
	FScenePostUpdateChangeSet PostUpdateChangeSet;

	const FScenePreUpdateChangeSet& GetPreUpdateSet()
	{
		PreUpdateChangeSet.RemovedPrimitiveIds = TConstArrayView<SceneData::FPrimitiveId>(RemovedPrimitiveIds);
		PreUpdateChangeSet.RemovedPrimitiveSceneInfos =	TConstArrayView<FPrimitiveSceneInfo*>(RemovedPrimitiveSceneInfos);
		PreUpdateChangeSet.ViewUpdateChangeSet = ViewUpdateChangeSet;
		return PreUpdateChangeSet;
	}

	const FScenePostUpdateChangeSet& GetPostUpdateSet()
	{
		PostUpdateChangeSet.AddedPrimitiveIds = TConstArrayView<SceneData::FPrimitiveId>(AddedPrimitiveIds);
		PostUpdateChangeSet.AddedPrimitiveSceneInfos = TConstArrayView<FPrimitiveSceneInfo*>(AddedPrimitiveSceneInfos);
		PostUpdateChangeSet.ViewUpdateChangeSet = ViewUpdateChangeSet;
		return PostUpdateChangeSet;
	}
};
