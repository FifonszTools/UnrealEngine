// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshBuild/StaticMeshBuildEvents.h"

#if WITH_EDITOR

#include "DistanceFieldAtlas.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSourceData.h"
#include "EngineLogs.h"
#include "HAL/LowLevelMemTracker.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "MeshCardBuild.h"
#include "MeshCardRepresentation.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Rendering/NaniteResources.h"
#include "RenderingThread.h"
#include "StaticMeshBuild/StaticMeshDerivedDataKey.h"
#include "StaticMeshNaniteBuildData.h"
#include "StaticMeshNaniteData.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"

FStaticMeshRenderData& FStaticMeshBuildEvents::GetPlatformStaticMeshRenderData(const ITargetPlatform* Platform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UStaticMesh::GetPlatformStaticMeshRenderData);

	UStaticMesh* Mesh = &GetOwner();
	check(Mesh && Mesh->GetRenderData());
	const FStaticMeshLODSettings& PlatformLODSettings = Platform->GetStaticMeshLODSettings();
	FString PlatformDerivedDataKey = UE::StaticMesh::Private::BuildStaticMeshDerivedDataKey(
		UE::StaticMesh::Private::BuildStaticMeshDerivedDataKeySuffix(Platform, Mesh, PlatformLODSettings.GetLODGroup(Mesh->GetLODGroup())));
	FStaticMeshRenderData* PlatformRenderData = Mesh->GetRenderData();

	if (Mesh->GetOutermost()->bIsCookedForEditor)
	{
		check(PlatformRenderData);
		return *PlatformRenderData;
	}

	while (PlatformRenderData)
	{
		if (PlatformRenderData->DerivedDataKey == PlatformDerivedDataKey)
		{
			PlatformRenderData->SupportedPlatforms.Add(Platform);
			break;
		}

		if (PlatformRenderData->SupportedPlatforms.Contains(Platform) && IsRunningCookCommandlet())
		{
			UE_LOGF(LogStaticMesh, Error,
				"Indeterminism in GetPlatformStaticMeshRenderData call to BuildStaticMeshDerivedDataKey. Using the previously computed RenderData even though the key is now different."
				"\n\tStaticMesh=%ls, Platform=%ls"
				"\n\tPreviousKey=%ls"
				"\n\tCurrentKey =%ls",
				*Mesh->GetPathName(), *Platform->PlatformName(),
				*PlatformRenderData->DerivedDataKey, *PlatformDerivedDataKey);
			break;
		}

		PlatformRenderData = PlatformRenderData->NextCachedRenderData.Get();
	}

	if (PlatformRenderData == NULL)
	{
		const bool bIsInGameThread = IsInGameThread();

		if (!Mesh->HasCachedNaniteAssemblyReferences() &&
			ensureMsgf(bIsInGameThread, TEXT("Nanite Assembly references were not pre-cached on the game thread. Build will likely fail")))
		{
			Mesh->RecacheNaniteAssemblyReferences();
		}

		// Cache render data for this platform and insert it in to the linked list.
		PlatformRenderData = new FStaticMeshRenderData();
		UE::StaticMesh::CacheRenderData(*PlatformRenderData, Platform, Mesh, PlatformLODSettings);
		check(PlatformRenderData->DerivedDataKey == PlatformDerivedDataKey);
		PlatformRenderData->SupportedPlatforms.Add(Platform);
		Swap(PlatformRenderData->NextCachedRenderData, Mesh->GetRenderData()->NextCachedRenderData);
		Mesh->GetRenderData()->NextCachedRenderData = TUniquePtr<FStaticMeshRenderData>(PlatformRenderData);
	}
	check(PlatformRenderData);
	return *PlatformRenderData;
}

void FStaticMeshBuildEvents::ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	UStaticMesh& Mesh = GetOwner();

	if (!IsRunningCookCommandlet())
	{
		// Drop bulk data after serialization as editor streams from DDC and doesn't need it to be resident.
		// When running the cook commandlet multiple platforms might share the same FStaticMeshRenderData,
		// so we defer the dropping to ClearAllCachedCookedPlatformData.
		FStaticMeshRenderData& PlatformRenderData = GetPlatformStaticMeshRenderData(TargetPlatform);
		Nanite::DropBulkData(*PlatformRenderData.GetNaniteResources());
	}
}

void FStaticMeshBuildEvents::ClearAllCachedCookedPlatformData()
{
	UStaticMesh& Mesh = GetOwner();

	Mesh.GetRenderData()->NextCachedRenderData.Reset();
	Nanite::DropBulkData(*Mesh.GetRenderData()->GetNaniteResources());
	Mesh.GetRenderData()->NumCacheAttempts = 0;
}

bool FStaticMeshBuildEvents::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
{
	UStaticMesh& Mesh = GetOwner();

	if (Mesh.IsCompiling())
	{
		return false;
	}

	if ((GDistanceFieldAsyncQueue != nullptr && GDistanceFieldAsyncQueue->GetNumOutstandingTasks(&Mesh) > 0) ||
		(GCardRepresentationAsyncQueue != nullptr && GCardRepresentationAsyncQueue->GetNumOutstandingTasks(&Mesh) > 0))
	{
		return false;
	}

	FStaticMeshRenderData& PlatformRenderData = GetPlatformStaticMeshRenderData(TargetPlatform);

	bool bFailed = false;
	if (!PlatformRenderData.NaniteBuildData->EditorData.RebuildBulkDataFromCacheAsync(PlatformRenderData.NaniteData->Resources, &Mesh, bFailed))
	{
		return false;
	}

	if (bFailed)
	{
		if (PlatformRenderData.NumCacheAttempts >= 2)
		{
			UE_LOGF(LogStaticMesh, Error,
				"Failed to recover Nanite streaming from DDC for '%ls', even after multiple attempts. "
				"Abandoning the attempt to build the static mesh renderdata; the mesh will be broken at runtime.", *Mesh.GetPathName());
			return true;
		}
		UE_LOGF(LogStaticMesh, Log, "Failed to recover Nanite streaming from DDC for '%ls'. Rebuilding and retrying.", *Mesh.GetPathName());

		// This should be a very rare event
		// For simplicity, just rebuild the entire RenderData, but preserve the CacheRetryData
		// TODO: Verify that move construction works for FPlatformRenderData, and use the move constructor rather than
		// calling CopyCacheRetryData twice..
		FStaticMeshRenderData CopyData;
		CopyData.CopyCacheRetryData(PlatformRenderData);

		PlatformRenderData.~FStaticMeshRenderData();
		new (&PlatformRenderData) FStaticMeshRenderData();

		PlatformRenderData.CopyCacheRetryData(CopyData);
		if (PlatformRenderData.NaniteBuildData.IsValid())
		{
			PlatformRenderData.NaniteBuildData->EditorData.SetHasBuildFromDDCError(true);
		}
		UE::StaticMesh::CacheRenderData(PlatformRenderData, TargetPlatform, &Mesh, TargetPlatform->GetStaticMeshLODSettings());
		return false;
	}

	return true;
}

void FStaticMeshBuildEvents::CacheDerivedData()
{
	UStaticMesh& Mesh = GetOwner();

	TRACE_CPUPROFILER_EVENT_SCOPE(UStaticMesh::CacheDerivedData);
	LLM_SCOPE_BYNAME(TEXT("AssetCompilation/StaticMesh"));

	const bool bIsInGameThread = IsInGameThread();

#if WITH_EDITORONLY_DATA
	// Pre-build asset normalization. This block is the only sanctioned place on the build path
	// that may mutate the asset: it must run before the derived data key is computed below and
	// must be deterministic. The build itself (FStaticMeshBuilder::Build) must treat the asset
	// as read-only so that repeated builds from identical source data produce identical keys
	// and payloads.
	Mesh.ConvertLegacySourceData();

	// Populate the triangle/vertex count caches consumed by IsReductionActive() here, with the
	// canonical computation, so reduction decisions don't depend on which code path populated
	// them lazily.
	for (int32 LodIndex = 0; LodIndex < Mesh.GetNumSourceModels(); ++LodIndex)
	{
		Mesh.GetSourceModel(LodIndex).EnsureMeshDescriptionCountCache();
	}

	if (!Mesh.HasCachedNaniteAssemblyReferences() &&
		ensureMsgf(bIsInGameThread, TEXT("Nanite Assembly references were not pre-cached on the game thread. Build will likely fail")))
	{
		Mesh.RecacheNaniteAssemblyReferences();
	}
#endif
	// Cache derived data for the running platform.
	ITargetPlatformManagerModule& TargetPlatformManager = GetTargetPlatformManagerRef();
	ITargetPlatform* RunningPlatform = TargetPlatformManager.GetRunningTargetPlatform();
	check(RunningPlatform);
	const FStaticMeshLODSettings& LODSettings = RunningPlatform->GetStaticMeshLODSettings();

	TUniquePtr<class FStaticMeshRenderData> OldMeshRenderData;
	if (Mesh.GetRenderData())
	{
		// This is the responsibility of the caller to ensure this has been called
		// on the main thread when calling CacheDerivedData() from another thread.
		if (bIsInGameThread)
		{
			// Cancel any previous async builds before modifying RenderData
			// This can happen during import as the mesh is rebuilt redundantly
			if (GDistanceFieldAsyncQueue)
			{
				GDistanceFieldAsyncQueue->CancelBuild(&Mesh);
			}

			if (GCardRepresentationAsyncQueue)
			{
				GCardRepresentationAsyncQueue->CancelBuild(&Mesh);
			}
		}

		if (Mesh.AreRenderingResourcesInitialized())
		{
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			OldMeshRenderData = MoveTemp(Mesh.RenderData);
			PRAGMA_ENABLE_DEPRECATION_WARNINGS
		}
	}

	Mesh.SetRenderData(MakeUnique<FStaticMeshRenderData>());
	UE::StaticMesh::CacheRenderData(*Mesh.GetRenderData(), RunningPlatform, &Mesh, LODSettings);

	// If the render data was initialized on the render thread, we need to clean it up
	if (OldMeshRenderData)
	{
		// on the game thread, this might use batching but on any other thread
		// it will send render commands to release the resource
		OldMeshRenderData->ReleaseResources();

		if (IsInGameThread())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(OldMeshRenderDataFence);
			// On the game thread, it's currently hard to know if batching is being used
			// so we need to use a fence and wait.
			Mesh.ReleaseResourcesFence.BeginFence();
			Mesh.ReleaseResourcesFence.Wait();
		}
		else
		{
			// when batching isn't used, we can avoid the wait by just queueing the deletion
			// on the render thread.
			ENQUEUE_RENDER_COMMAND(DestroyOldMeshRenderData)(
				[OldMeshRenderData = MoveTemp(OldMeshRenderData)](FRHICommandListBase&) mutable
				{
				});
		}
	}
}

void FStaticMeshBuildEvents::PrepareDerivedDataForActiveTargetPlatforms()
{
	UStaticMesh& Mesh = GetOwner();

	TRACE_CPUPROFILER_EVENT_SCOPE(UStaticMesh::PrepareDerivedDataForActiveTargetPlatforms);

	ITargetPlatformManagerModule& TargetPlatformManager = GetTargetPlatformManagerRef();
	ITargetPlatform* RunningPlatform = TargetPlatformManager.GetRunningTargetPlatform();
	const TArray<ITargetPlatform*>& TargetPlatforms = TargetPlatformManager.GetActiveTargetPlatforms();
	for (int32 PlatformIndex = 0; PlatformIndex < TargetPlatforms.Num(); ++PlatformIndex)
	{
		ITargetPlatform* Platform = TargetPlatforms[PlatformIndex];
		if (Platform != RunningPlatform)
		{
			GetPlatformStaticMeshRenderData(Platform);
		}
	}

	// Now that they are in local DDC cache, clear them to save memory
	// next time they are read it will be fast anyway.
	Mesh.ClearAllCachedCookedPlatformData();
}

#endif // WITH_EDITOR
