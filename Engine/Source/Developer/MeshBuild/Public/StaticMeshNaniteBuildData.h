// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_EDITORONLY_DATA

#include "Nanite/NaniteMeshDataStats.h"

#if WITH_EDITOR
#include "DerivedDataCacheKeyProxy.h"
#include "IO/IoHash.h"
#include "Templates/PimplPtr.h"
#include <atomic>
#endif

#define UE_API MESHBUILD_API

class FCbObjectView;

#if WITH_EDITOR
class UObject;
namespace Nanite { struct FResources; }
namespace UE::DerivedData { class FRequestOwner; }

/**
 * Editor-only state of a static mesh's Nanite data: where its streaming pages are in the derived data cache, and the
 * request that loads them back into the resources' bulk data.
 */
class FStaticMeshNaniteEditorData
{
public:
	UE_API FStaticMeshNaniteEditorData();
	UE_API ~FStaticMeshNaniteEditorData();

	FStaticMeshNaniteEditorData(const FStaticMeshNaniteEditorData&) = delete;
	FStaticMeshNaniteEditorData& operator=(const FStaticMeshNaniteEditorData&) = delete;

	/**
	 * Cache key (bucket + hash) of the record holding the streaming pages under the "NaniteStreamingData" value, and
	 * the raw hash of that value. Set by the cache code of the mesh when the resources keep their streaming pages in
	 * the cache (NANITE_RESOURCE_FLAG_STREAMING_DATA_IN_DDC); the streaming manager gets them in InitResources.
	 */
	UE::DerivedData::FCacheKeyProxy DDCKey;
	FIoHash DDCRawHash;

	/**
	 * Requests (or polls) an async operation that loads the streaming pages of Resources back from the cache.
	 * If a load is already in progress, the call just polls it.
	 * Returns true when the operation is complete and the streaming data is safe to access, false while it is pending.
	 * bFailed tells whether the operation failed.
	 */
	UE_API bool RebuildBulkDataFromCacheAsync(Nanite::FResources& Resources, const UObject* Owner, bool& bFailed);

	UE_API bool HasBuildFromDDCError() const;
	UE_API void SetHasBuildFromDDCError(bool bHasError);

private:
	enum class ERebuildState : uint8
	{
		Initial,
		InitialAfterFailed,
		Pending,
		Succeeded,
		Failed,
	};

	static bool IsInitialState(ERebuildState State)
	{
		return State == ERebuildState::Initial || State == ERebuildState::InitialAfterFailed;
	}

	/** Begins an async load of the streaming pages. Must be paired with EndRebuildBulkDataFromCache. */
	void BeginRebuildBulkDataFromCache(Nanite::FResources& Resources, const UObject* Owner);
	/** Ends an async load of the streaming pages. May block if the poll has not returned true. */
	void EndRebuildBulkDataFromCache();

	TPimplPtr<UE::DerivedData::FRequestOwner> RebuildRequestOwner;
	std::atomic<ERebuildState> RebuildState = ERebuildState::Initial;
};
#endif // WITH_EDITOR

/**
 * Editor-only build output of a static mesh's Nanite data: the cache state of its streaming pages, the size estimates
 * and the byte breakdown that the editor shows, and the fallback setting the editor emulates. The runtime part,
 * FStaticMeshNaniteData, holds only what a cooked game renders. The render data holds the runtime part, and its build data
 * (FStaticMeshRenderDataBuildData) holds this one.
 */
class FStaticMeshNaniteBuildData
{
public:
	UE_API FStaticMeshNaniteBuildData();
	UE_API ~FStaticMeshNaniteBuildData();

	FStaticMeshNaniteBuildData(const FStaticMeshNaniteBuildData&) = delete;
	FStaticMeshNaniteBuildData& operator=(const FStaticMeshNaniteBuildData&) = delete;

#if WITH_EDITOR
	/** Derived data cache state of the streaming pages of the Nanite resources. */
	FStaticMeshNaniteEditorData EditorData;
#endif

	/** Mirror of NaniteSettings.GenerateFallback when the render data was cached, used to emulate the fallback mesh in the editor. */
	bool bForceGenerateNaniteFallbackMesh = false;

	/** Estimate of total compressed size of Nanite data, streaming and non-streaming included. */
	uint64 EstimatedNaniteTotalCompressedSize = 0;

	/** Estimate of compressed size of Nanite streaming data. */
	uint64 EstimatedNaniteStreamingCompressedSize = 0;

	/** Diagnostic per-category GPU byte breakdown of the built Nanite data. */
	Nanite::FNaniteMeshDataStats NaniteMeshDataStats;

	/**
	 * Sets the size estimates and the byte breakdown from the build info object of a Nanite cache record. A breakdown
	 * of another size (a record written before it existed, or with another layout) reads as empty.
	 */
	UE_API void ReadBuildInfo(const FCbObjectView& BuildInfo);
};

#undef UE_API

#endif // WITH_EDITORONLY_DATA
