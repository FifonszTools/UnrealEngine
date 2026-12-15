// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshBuildGlobals.h"

#include "Engine/MeshNaniteSettings.h"

int32 UE::StaticMesh::Private::GUpdateMeshLODGroupSettingsAtLoad = 0;
static FAutoConsoleVariableRef CVarStaticMeshUpdateMeshLODGroupSettingsAtLoad(
	TEXT("r.StaticMesh.UpdateMeshLODGroupSettingsAtLoad"),
	UE::StaticMesh::Private::GUpdateMeshLODGroupSettingsAtLoad,
	TEXT("If set, LODGroup settings for static meshes will be applied at load time."));

TAutoConsoleVariable<int32> UE::StaticMesh::Private::CVarStripMinLodDataDuringCooking(
	TEXT("r.StaticMesh.StripMinLodDataDuringCooking"),
	0,
	TEXT("If non-zero, data for Static Mesh LOD levels below MinLOD will be discarded at cook time"));

TAutoConsoleVariable<bool> UE::StaticMesh::Private::CVarStaticMeshRayTracingProxies(
	TEXT("r.StaticMesh.RayTracingProxies"),
	true,
	TEXT("Whether to use dedicated ray tracing LODs."),
	ECVF_ReadOnly);

TAutoConsoleVariable<bool> UE::StaticMesh::Private::CVarStaticMeshPerLODCacheRecords(
	TEXT("r.StaticMesh.PerLODCacheRecords"),
	true,
	TEXT("Store each non-inlined (streamed) static mesh LOD's render buffers as its own derived data cache record\n")
	TEXT("instead of appending them into the monolithic render data record. The framing is folded into the derived\n")
	TEXT("data key, so toggling this never corrupts the cache — it re-keys and rebuilds."),
	ECVF_ReadOnly);

TAutoConsoleVariable<int32> UE::StaticMesh::Private::CVarStaticMeshRayTracingProxiesLOD1MaxNumOfTriangles(
	TEXT("r.StaticMesh.RayTracingProxies.LOD1MaxNumOfTriangles"),
	64,
	TEXT("Maximum number of triangles used for Ray Tracing Proxy LOD 1."),
	ECVF_ReadOnly);

static TAutoConsoleVariable<bool> CVarNaniteVoxelsUseSourceMeshUVDensity(
	TEXT("r.Nanite.Voxels.UseSourceMeshUVDensity"),
	1,
	TEXT("Use source mesh data when calculating UV densities for Nanite meshes that simplify into voxels."),
	ECVF_ReadOnly);

#if ENABLE_COOK_STATS
namespace StaticMeshCookStats
{
	FCookStats::FDDCResourceUsageStats UsageStats;
	static FCookStatsManager::FAutoRegisterCallback RegisterCookStats([](FCookStatsManager::AddStatFuncRef AddStat)
	{
		UsageStats.LogStats(AddStat, TEXT("StaticMesh.Usage"), TEXT(""));
	});
}
#endif

bool UE::MeshBuild::FNaniteBuildSettings::ShouldUseSourceMeshForUVDensity(const FMeshNaniteSettings& NaniteSettings)
{
	return NaniteSettings.bEnabled &&
		NaniteSettings.ShapePreservation == ENaniteShapePreservation::Voxelize &&
		CVarNaniteVoxelsUseSourceMeshUVDensity.GetValueOnAnyThread();
}
