// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

class FStaticMeshPostLoadContext;
class FStaticMeshRenderData;
class ITargetPlatform;
class UStaticMesh;
struct FResourceSizeEx;
struct FStaticMeshRenderDataBuildData;

#if WITH_EDITOR

/**
 * The editor build of a static mesh, for the UStaticMesh functions that need it in the middle of their own work. Engine
 * implements it and registers it with UStaticMesh::SetBuildHost at static init. Until then, or after it unregisters, UStaticMesh
 * uses a host that builds nothing: the post load runs without the build steps (no render data, no async property locks, light
 * map restrictions applied to a mesh without render data), no render data has build data, and every platform gets the running
 * render data.
 *
 * Change the host only while no static mesh is loading or building, and before any mesh holds build data from the previous host:
 * a host keeps its build data, and a post load or SetRenderData started with one host must finish with it.
 */
class IStaticMeshBuildHost
{
public:
	/** First step of the mesh's post load, on the game thread, before UStaticMesh's own editor-only data fixes. */
	virtual void BeginPostLoad(UStaticMesh& Mesh, FStaticMeshPostLoadContext& Context) = 0;

	/** Async step of the mesh's post load. Returns false when the work was canceled; the rest of the post load is then skipped. */
	virtual bool ExecutePostLoad(UStaticMesh& Mesh, FStaticMeshPostLoadContext& Context) = 0;

	/** Last editor-only part of the mesh's async post load, after UStaticMesh enforced its light map restrictions. */
	virtual void FinishExecutePostLoad(UStaticMesh& Mesh, FStaticMeshPostLoadContext& Context) = 0;

	/**
	 * First step of UStaticMesh::BuildFromMeshDescriptions on the game thread, after the mesh's compilation finished: cancels the async
	 * work that reads the render data the build replaces.
	 */
	virtual void BeginBuildFromMeshDescriptions(UStaticMesh& Mesh) = 0;

	/** Drops the build data of the mesh's running render data and its cook platform render data, before UStaticMesh::SetRenderData replaces the running render data. */
	virtual void ResetRunningRenderDataBuildData(UStaticMesh& Mesh) = 0;

	/** Adds the size of the render data the mesh cached for cook platforms other than the running one. */
	virtual void GetCachedPlatformRenderDataResourceSizeEx(const UStaticMesh& Mesh, FResourceSizeEx& CumulativeResourceSize) = 0;

	/** Returns the build data of a render data the mesh holds; null for any other render data. */
	virtual const FStaticMeshRenderDataBuildData* FindBuildData(const UStaticMesh& Mesh, const FStaticMeshRenderData& RenderData) = 0;

	/** Returns the mesh's render data for the target platform, caching it when it isn't there yet. */
	virtual FStaticMeshRenderData& GetPlatformStaticMeshRenderData(UStaticMesh& Mesh, const ITargetPlatform* Platform) = 0;

	/** Called when a mesh that Mesh references as a Nanite assembly part was built: rebuilds Mesh when it has no render data for its current key. */
	virtual void OnNaniteAssemblyReferenceBuilt(UStaticMesh& Mesh) = 0;

protected:
	~IStaticMeshBuildHost() = default;
};

#endif // WITH_EDITOR
