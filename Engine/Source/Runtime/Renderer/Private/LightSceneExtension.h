// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneExtensions.h"
#include "ScenePrivate.h"
#include "StateStream/RenderStateStreamConsumer.h"
#include "StateStream/LightStateStream.h"
#include "StateStream/StateStreamRenderInterface.h"

class FLightSceneInfo;

/** Each light entity binds its FLightSceneInfo's light id: created walks then see only unbound entities, every other walk only bound ones. */
DECLARE_STATE_STREAM_SCENE_DATA_ID(UE::StateStream::Light::FEntity, FLightSceneId);

/**
 * Runs the scene's light updates from the light state stream, once per scene update.
 * The scene's light state (light lists, LightSceneData, the octree) and the functions adding, removing and moving a light stay on FScene.
 *
 * Created entities carrying a Light::FProxyComponent become lights, their dirty components are written onto the proxy, and deleted entities are removed.
 * Changes are reported in FLightSceneChangeSet (added ids; removed ones are the LightSceneData OnlyDeleted filter) and in the LightSceneData dirty flags (GPUSceneDirty, TransformDirty).
 * Editor invisible stationary lights come from their own stream (Light::FInvisibleEntity) into FScene::InvisibleLights.
 */
class FLightSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FLightSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	//~ Begin ISceneExtension interface
	virtual void InitExtension(FScene& InScene) override;
	//~ End ISceneExtension interface

	/**
	 * Enters the light pre-update stage, marks the bound lights the stream deleted and unbinds their entities, before the scene extensions'
	 * PreSceneUpdate. Called by FScene::Update.
	 */
	void BeginUpdateSceneLights();

	/**
	 * Ends the light pre-update stage and applies the light state stream's adds, removals and updates. Called by FScene::Update,
	 * which runs the post-update steps with the returned change set: it lives as long as GraphBuilder.
	 */
	const FLightSceneChangeSet& UpdateSceneLights(FRDGBuilder& GraphBuilder);

private:
	using FLightIdArray = TArray<SceneData::FLightId, SceneRenderingAllocator>;

	/** Lights allocated this update and added by AddSceneLights, by light id index: they have no LightSceneInfoCompact until then. */
	using FPendingAddedLights = TMap<int32, FLightSceneInfo*, SceneRenderingSetAllocator>;

	/** In the allocation window: removes the lights marked deleted from the scene and frees their ids. */
	void RemoveSceneLights();

	/**
	 * In the allocation window: each created entity with a proxy gets its FLightSceneInfo, a light id and its binding, and joins OutPendingAddedLights.
	 * Deletes the proxies of the lights created and deleted within one window.
	 */
	void AllocateSceneLights(FPendingAddedLights& OutPendingAddedLights);

	/** Writes the dirty components onto the proxies, the lights allocated this update included, and marks the changed lights GPUSceneDirty. */
	void TransferStateStream(FRHICommandListBase& RHICmdList, const FPendingAddedLights& PendingAddedLights);

	/** Adds the lights allocated this update, now that their proxies hold their first values. */
	void AddSceneLights(const FPendingAddedLights& PendingAddedLights, FLightIdArray& InOutAddedLightIds);

#if WITH_EDITOR
	/** Editor invisible stationary lights: deleted entities leave FScene::InvisibleLights, created ones join it. */
	void UpdateInvisibleLights(FRHICommandListBase& RHICmdList);
#endif

	/** A light's scene info: from the lights allocated this update, which have no LightSceneInfoCompact yet, or from the scene data. */
	FLightSceneInfo* GetLightSceneInfo(const FPendingAddedLights& PendingAddedLights, SceneData::FLightId SceneLightId) const;

#if WITH_EDITOR
	/** Editor invisible stationary lights by entity index: their entities carry no light id to find them by. */
	TMap<int32, FLightSceneInfo*> InvisibleLightsByEntity;
#endif
};
