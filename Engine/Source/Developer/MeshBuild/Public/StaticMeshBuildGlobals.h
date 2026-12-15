// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CookStats.h"

#define UE_API MESHBUILD_API

struct FMeshNaniteSettings;

// The console variables and stats that the static mesh build and its derived data key read. They are registered by
// this module, so only builds that build editor-only data have them.

namespace UE::StaticMesh::Private
{

/** r.StaticMesh.StripMinLodDataDuringCooking: whether the cook discards the LODs below a mesh's MinLOD. */
extern UE_API TAutoConsoleVariable<int32> CVarStripMinLodDataDuringCooking;

/** r.StaticMesh.RayTracingProxies: whether static meshes build dedicated ray tracing LODs. */
extern UE_API TAutoConsoleVariable<bool> CVarStaticMeshRayTracingProxies;

/** r.StaticMesh.RayTracingProxies.LOD1MaxNumOfTriangles: the triangle budget of a ray tracing proxy's LOD 1. */
extern UE_API TAutoConsoleVariable<int32> CVarStaticMeshRayTracingProxiesLOD1MaxNumOfTriangles;

/** r.StaticMesh.PerLODCacheRecords: whether each streamed LOD's render buffers are a derived data record of their own. */
extern UE_API TAutoConsoleVariable<bool> CVarStaticMeshPerLODCacheRecords;

/** The value of r.StaticMesh.UpdateMeshLODGroupSettingsAtLoad: whether loading a mesh reapplies its LOD group settings. */
extern UE_API int32 GUpdateMeshLODGroupSettingsAtLoad;

} // namespace UE::StaticMesh::Private

#if ENABLE_COOK_STATS
namespace StaticMeshCookStats
{
	/** Derived data cache hit and miss stats of the static mesh render data. */
	extern UE_API FCookStats::FDDCResourceUsageStats UsageStats;
}
#endif

namespace UE::MeshBuild
{

/** How the Nanite build of static and skeletal meshes treats a mesh's Nanite settings. */
class FNaniteBuildSettings
{
public:
	/**
	 * Returns whether the UV densities of a mesh with these Nanite settings are computed from its source mesh: a mesh
	 * that simplifies into voxels has generated triangles with no UV area. Static and skeletal meshes both read it, and
	 * their derived data keys record it.
	 */
	static UE_API bool ShouldUseSourceMeshForUVDensity(const FMeshNaniteSettings& NaniteSettings);
};

} // namespace UE::MeshBuild

#undef UE_API
