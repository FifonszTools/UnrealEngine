// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ScenePrimitiveId.h"
#include "ScenePrimitiveDataEngine.h"
#include "SceneExtensions.h"
#include "ScenePrivateBase.h"  // FScenePrimitiveBitArray

class FPrimitiveSceneInfo;
class FPrimitiveSceneProxy;
class FRuntimeVirtualTextureSceneProxy;

/** Lod data used for runtime virtual texture page rendering. Packed to reduce memory overhead since one of these is allocated per primitive. */
struct FPrimitiveRuntimeVirtualTextureLodInfo
{
	/** LodBias is in range [-7,8] so is stored with this offset. */
	enum { LodBiasOffset = 7 };

	/** Minimum Lod for primitive in the runtime virtual texture. */
	uint16 MinLod : 4 = 0;
	/** Maximum Lod for primitive in the runtime virtual texture. */
	uint16 MaxLod : 4 = 0;
	/** Bias to use for Lod calculation in the runtime virtual texture. */
	uint16 LodBias : 4 = 0;
	/**
	 * Culling method used to remove the primitive from low mips of the runtime virtual texture.
	 * 0: CullValue is the number of low mips for which we cull the primitive from the runtime virtual texture.
	 * 1: CullValue is the pixel coverage threshold at which we cull the primitive from the runtime virtual texture.
	 */
	uint16 CullMethod : 1 = 0;
	/** Value used according to the CullMethod. */
	uint16 CullValue : 3 = 0;
};

/** Scene extension for storing information about runtime virtual textures in the scene. */
class FRuntimeVirtualTextureSceneExtension : public ISceneExtension
{
	DECLARE_SCENE_EXTENSION(RENDERER_API, FRuntimeVirtualTextureSceneExtension);

public:
	using ISceneExtension::ISceneExtension;

	FRuntimeVirtualTextureSceneExtension(FScene& InScene);

	//~ Begin ISceneExtension Interface.
	static bool ShouldCreateExtension(FScene& Scene);
	virtual ISceneExtensionUpdater* CreateUpdater() override;
	//~ End ISceneExtension Interface.

	/** Get the set of scene primitives that write to a given runtime virtual texture. Returns null if there are none. */
	const FScenePrimitiveBitArray* GetPrimitivesForRuntimeVirtualTexture(int32 InRuntimeVirtualTextureId) const;

	/** Registers a proxy and refreshes the hide-primitive flags. Assigns the proxy's SceneIndex. */
	void AddProxy(FRuntimeVirtualTextureSceneProxy* SceneProxy);

	/** Replaces a proxy in a single step (component update). Deletes the removed proxy. */
	void UpdateProxy(FRuntimeVirtualTextureSceneProxy* SceneProxyToAdd, FRuntimeVirtualTextureSceneProxy* SceneProxyToRemove);

	/** Unregisters and deletes a proxy and refreshes the hide-primitive flags. */
	void RemoveProxy(FRuntimeVirtualTextureSceneProxy* SceneProxy);

	/** Get the bitmasks describing which virtual texture objects will hide the associated primitives. */
	void GetHidePrimitiveMask(uint8& bOutHideMaskEditor, uint8& bOutHideMaskGame) const;

	/** Flush any dirty runtime virtual texture pages. */
	void FlushDirtyPages();

	/** Invalidates the pages covered by the primitive's bounds in all runtime virtual textures it writes to. */
	void InvalidatePagesForPrimitive(const FPrimitiveSceneProxy* Proxy) const;

	/** Find a world-height runtime virtual texture whose bounds contain the given position. */
	const FRuntimeVirtualTextureSceneProxy* FindWorldHeightProxy(const FVector& WorldPosition) const;

	/** Find the scene index of the proxy for the given runtime virtual texture id. */
	int32 FindSceneIndex(int32 RuntimeVirtualTextureId) const;

	/** Request a runtime virtual texture flush for the primitive. Requests are drained in bulk once per scene update. */
	void RequestFlush(SceneData::FPrimitiveId ScenePrimitiveId);

	/** Launch a task that rebuilds the LodInfo for all primitives with pending static mesh builds. InAddStaticMeshesTask must build the static mesh relevances the LodInfo derives from. */
	void AddUpdateLodInfoTask(FRDGBuilder& GraphBuilder, const UE::Tasks::FTask& InAddStaticMeshesTask);

	using FLodInfoReadView = FScenePrimitiveData::TReadViewSparse<FPrimitiveRuntimeVirtualTextureLodInfo>;

	/** Read view of the per-primitive LodInfo; syncs with the LodInfo update task, so take it once before iterating primitives. */
	FLodInfoReadView GetLodInfoReadView() const;

	/** Get the packed LodInfo for a primitive. Returns defaults for primitives without one. */
	static FPrimitiveRuntimeVirtualTextureLodInfo GetLodInfo(const FLodInfoReadView& LodInfos, SceneData::FPrimitiveId ScenePrimitiveId);

private:
	friend class FRuntimeVirtualTextureSceneExtensionUpdater;

	void UpdateHidePrimitiveFlags();

	/** Launch a task that flushes all primitives with pending flush requests. Launched from the updater's PostSceneUpdate. */
	void AddPendingFlushTask(FRDGBuilder& GraphBuilder);

	/** Flush a live primitive using the extension's own registration (no primitive proxy access for the runtime virtual texture part). */
	void FlushPrimitive(SceneData::FPrimitiveId ScenePrimitiveId) const;

	TUniquePtr<struct FRuntimeVirtualTextureSceneExtensionData> Data;
};
