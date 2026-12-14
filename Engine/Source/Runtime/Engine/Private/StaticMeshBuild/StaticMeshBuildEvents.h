// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Engine/StaticMesh.h"
#include "Templates/Function.h"

#include "StaticMeshBuildEvents.generated.h"

class FStaticMeshBuildContext;
class FStaticMeshPostLoadContext;
class IStaticMeshComponent;
class ITargetPlatform;

#if WITH_EDITOR
/**
 * The editor build of a static mesh: the steps that UStaticMesh::BatchBuild and the static mesh compiling manager run, with
 * the Engine work that comes around the render data: the collision and navigation data, the render resources, the lighting
 * guid and the components that use the mesh. UStaticMesh keeps its build functions and forwards each one here.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshBuildEvents
{
	GENERATED_BODY()

	/**
	 * Builds the render data of the meshes that can be built, asynchronously where the compiling manager allows it.
	 * UStaticMesh::BatchBuild calls this on the class default object, since it builds a set of meshes rather than one.
	 */
	void BatchBuild(const TArray<UStaticMesh*>& InStaticMeshes, const UStaticMesh::FBuildParameters& BuildParameters, TFunction<bool(UStaticMesh*)> InProgressCallback);

	/** First step of building the owner, on the game thread: prepares the collision and releases the render resources. Context is null for a build that isn't async. */
	void BeginBuild(FStaticMeshBuildContext* Context);

	/** Builds the owner's render data, collision and navigation data. Returns whether the render data changed. */
	bool ExecuteBuild(const UStaticMesh::FBuildParameters& BuildParameters);

	/** Last step of building the owner, on the game thread: creates the render resources and updates the components that use it. */
	void FinishBuild(const TArray<IStaticMeshComponent*>& InAffectedComponents, bool bHasRenderDataChanged, bool bShouldComputeExtendedBounds);

	/**
	 * Returns the render data of the owner for the target platform, from the owner's linked list of per-platform render data.
	 * Caches the render data for the platform, through the derived data cache, and adds it to the list when it isn't there yet.
	 */
	FStaticMeshRenderData& GetPlatformStaticMeshRenderData(const ITargetPlatform* Platform);

	/** Drops the Nanite bulk data of the owner's render data for the platform, unless the cook commandlet runs and the platforms may share it. */
	void ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform);

	/** Frees the render data that was cached for platforms other than the running one, and drops the Nanite bulk data of the owner's render data. */
	void ClearAllCachedCookedPlatformData();

	/** Returns whether the owner's render data for the platform is ready to cook: no compile or distance field build is outstanding and the Nanite bulk data is loaded. Rebuilds the render data when the Nanite data can't be recovered from the derived data cache. */
	bool IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform);

	/** Caches the owner's render data for the running platform, replacing and releasing the previous render data. */
	void CacheDerivedData();

	/** Caches the owner's render data for every active target platform other than the running one, then frees it again to save memory. */
	void PrepareDerivedDataForActiveTargetPlatforms();

	/** First step of the owner's post load, on the game thread: locks the async properties, applies the legacy build setting fixes and caches what the async post load needs in the context. */
	void BeginPostLoad(FStaticMeshPostLoadContext& Context);

	/** Async step of the owner's post load: caches the render data, compacts the materials and fixes the min LOD values. Returns false when the work was canceled, in which case the rest of the post load must be skipped. */
	bool ExecutePostLoad(FStaticMeshPostLoadContext& Context);

	/** Last editor-only part of the async post load: fixes the bounds and the LOD conversions, rebuilds the section info map, caches the other platforms' render data and releases the async properties. */
	void FinishExecutePostLoad(FStaticMeshPostLoadContext& Context);
};
#endif // WITH_EDITOR
