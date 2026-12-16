// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "StaticMeshRenderData.h"

#define UE_API ENGINE_API

class UStaticMesh;
#if WITH_EDITOR
class ITargetPlatform;
struct FStaticMeshRenderDataBuildData;
#endif

namespace UE::StaticMesh
{
	/**
	 * Engine's half of FStaticMeshRenderData and its ray tracing proxy, which live in RenderAssets: what needs the static mesh, Engine's
	 * streaming managers (Nanite, distance fields, mesh cards, ray tracing geometry) or the renderer's vertex factories. A friend of
	 * those types.
	 *
	 * Engine owns the vertex factories the render data and its proxy point to (RenderScene's type, which RenderAssets can't free):
	 * InitResources makes them, and FreeVertexFactories frees them, which Engine calls before every point where a render data or its
	 * proxy is destroyed or its LODs are reset (the static mesh's destructor, SetRenderData, the render data cached for cook platforms,
	 * a rebuild and a load). The RenderAssets destructors ensure that happened.
	 */
	struct FRenderDataEngine
	{
		/** Serializes the render data. Owner is the mesh it belongs to; bCooked: the archive holds cooked data. */
		static UE_API void Serialize(FStaticMeshRenderData& RenderData, FArchive& Ar, UStaticMesh* Owner, bool bCooked);

		/** Serializes the mesh build data that is inlined: the distance field and the mesh card representation. */
		static void SerializeInlineDataRepresentations(FStaticMeshRenderData& RenderData, FArchive& Ar, UStaticMesh* Owner);

		/** Initializes the render resources, on the game thread: makes the vertex factories on first use and inits them with the LODs. */
		static UE_API void InitResources(FStaticMeshRenderData& RenderData, ERHIFeatureLevel::Type InFeatureLevel, UStaticMesh* Owner);

		/** Releases the render resources. The vertex factories are released, not freed, so render thread readers never see them change. */
		static UE_API void ReleaseResources(FStaticMeshRenderData& RenderData);

		/** Frees the vertex factories of the render data and of its ray tracing proxy. Call it once the render data is released. */
		static UE_API void FreeVertexFactories(FStaticMeshRenderData& RenderData);

		/** Frees the vertex factories of the ray tracing proxy's own LODs. */
		static UE_API void FreeVertexFactories(FStaticMeshRayTracingProxy& RayTracingProxy);

#if WITH_EDITOR
		/** Resolve all per-section settings. */
		static UE_API void ResolveSectionInfo(FStaticMeshRenderData& RenderData, UStaticMesh* Owner);

		/** Update LOD-SECTION uv densities. */
		static void ComputeUVDensities(FStaticMeshRenderData& RenderData, UStaticMesh* Mesh);

		/** Whether the platform's cooked render data keeps the mesh card representation. UStaticMesh records it as a cook dependency. */
		static bool KeepsCardRepresentationData(const ITargetPlatform* TargetPlatform);

		/**
		 * Replaces the render data's Nanite data and the Nanite build data in BuildData, the build data of this render data, with empty
		 * ones, the state a fresh build starts from, so nothing of a discarded cache record survives. References into the old ones go stale.
		 */
		static UE_API void ResetNaniteData(FStaticMeshRenderData& RenderData, FStaticMeshRenderDataBuildData& BuildData);

		/**
		 * Fallback meshes are always available in the editor, so this emulates the value for the platform: true when the
		 * platform builds fallback meshes or the build data of this render data says the mesh forces one. For a render data
		 * that wasn't cached through the derived data cache (null BuildData or no derived data key), the render data's own
		 * flag decides instead.
		 */
		static UE_API bool HasNaniteFallbackMesh(const FStaticMeshRenderData& RenderData, EShaderPlatform ShaderPlatform, const FStaticMeshRenderDataBuildData* BuildData);
#endif

		/** Initializes the ray tracing proxy's render resources and, when it has LODs of its own, makes and inits their vertex factories. */
		static void InitResources(FStaticMeshRayTracingProxy& RayTracingProxy, UStaticMesh* Owner, FStaticMeshRenderData* RenderData);

		/** Releases the ray tracing proxy's render resources and vertex factories. */
		static void ReleaseResources(FStaticMeshRayTracingProxy& RayTracingProxy);

		/** Serializes the ray tracing proxy. A load frees the vertex factories a reused proxy made for its previous LODs. */
		static void Serialize(FStaticMeshRayTracingProxy& RayTracingProxy, FArchive& Ar, UObject* Owner, FStaticMeshRenderData* RenderData, bool bCooked);

		/** Initializes a ray tracing proxy LOD's buffers and geometry, and registers its streaming data with the ray tracing geometry manager. */
		static void InitResources(FStaticMeshRayTracingProxyLOD& RayTracingLOD, UStaticMesh* Owner, int32 LODIndex, FStaticMeshRenderData* RenderData);
	};
}

#undef UE_API
