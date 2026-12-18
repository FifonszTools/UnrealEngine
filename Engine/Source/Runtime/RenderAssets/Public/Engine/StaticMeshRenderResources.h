// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"

#include "StaticMeshRenderResources.generated.h"

class FArchive;
class FStaticMeshRenderData;
struct FStaticMeshRayTracingProxy;

UINTERFACE(MinimalAPI, meta=(CannotImplementInterfaceInBlueprint))
class UStaticMeshRenderResources : public UInterface
{
	GENERATED_BODY()
};

/**
 * The work on a static mesh's render data that needs more than RenderAssets: its serialization with the streamed and inlined data
 * representations, and the render resources and vertex factories of its LODs, its Nanite data and its ray tracing proxy. A partial of
 * UStaticMesh implements it, and UStaticMesh reaches it with Cast<IStaticMeshRenderResources>(Mesh). Every call is about render data
 * of that mesh: the running one or one it cached for a cook platform.
 */
class IStaticMeshRenderResources
{
	GENERATED_BODY()

public:
	/** Serializes the mesh's render data. bCooked: the archive holds cooked data. */
	virtual void SerializeRenderData(FStaticMeshRenderData& RenderData, FArchive& Ar, bool bCooked) = 0;

	/** Initializes the render data's render resources on the game thread, making its vertex factories on first use. */
	virtual void InitRenderResources(FStaticMeshRenderData& RenderData) = 0;

	/** Releases the render data's render resources. Its vertex factories are released, not freed. */
	virtual void ReleaseRenderResources(FStaticMeshRenderData& RenderData) = 0;

	/** Frees the vertex factories of the render data and of its ray tracing proxy, once the render data is released. */
	virtual void FreeVertexFactories(FStaticMeshRenderData& RenderData) = 0;

	/** Frees a released proxy's own vertex factories before replacing its LODs. */
	virtual void FreeVertexFactories(FStaticMeshRayTracingProxy& RayTracingProxy) = 0;
};
