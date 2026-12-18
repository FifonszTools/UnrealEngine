// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshRenderResources.h"

#include "StaticMeshEngineRenderResources.generated.h"

/**
 * The static mesh's IStaticMeshRenderResources (Cast<IStaticMeshRenderResources>(Mesh) returns this partial): does the work on the
 * mesh's render data with UE::StaticMesh::FRenderDataEngine, for the mesh it belongs to. It has no data.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshRenderResources : public IStaticMeshRenderResources
{
	GENERATED_BODY()

	/**
	 * Frees the vertex factories of the mesh's render data, which dies with the mesh after this. Partials are destroyed in the owner's
	 * FinishDestroy, through their own type (FPartialClass::Destructor). Virtual only to stay consistent with the virtual functions (C4265).
	 */
	virtual ~FStaticMeshRenderResources();

	/** Precache the mesh's material PSOs once the owner has loaded its render data. */
	void PostLoad();

	//~ Begin IStaticMeshRenderResources Interface
	virtual void SerializeRenderData(FStaticMeshRenderData& RenderData, FArchive& Ar, bool bCooked) override;
	virtual void InitRenderResources(FStaticMeshRenderData& RenderData) override;
	virtual void ReleaseRenderResources(FStaticMeshRenderData& RenderData) override;
	virtual void FreeVertexFactories(FStaticMeshRenderData& RenderData) override;
	virtual void FreeVertexFactories(FStaticMeshRayTracingProxy& RayTracingProxy) override;
	//~ End IStaticMeshRenderResources Interface

	/** Called after the corresponding LOD buffers are initialized. */
	static void InitVertexFactoriesAndNanite(FStaticMeshRenderData& RenderData, UStaticMesh* Owner);
	static void InitVertexFactories(FStaticMeshRayTracingProxy& RayTracingProxy, UStaticMesh* Owner);

	/** Release every factory before the buffers it references. Keep the arrays for render thread readers. */
	static void ReleaseVertexFactories(FStaticMeshRenderData& RenderData);
	static void ReleaseNaniteResources(FStaticMeshRenderData& RenderData);
};
