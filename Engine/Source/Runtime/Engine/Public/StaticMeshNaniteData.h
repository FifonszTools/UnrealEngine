// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RHIDefinitions.h"
#include "Rendering/NaniteResources.h"

#if WITH_EDITOR
#include "DerivedDataCacheKeyProxy.h"
#include "IO/IoHash.h"
#include "Templates/PimplPtr.h"
#include <atomic>
#endif

#define UE_API ENGINE_API

class UStaticMesh;

#if WITH_EDITOR
namespace UE::DerivedData { class FRequestOwner; }

/**
 * Editor-only state of a static mesh's Nanite data: where its streaming pages are in the derived data cache, and the
 * request that loads them back into the resources' bulk data. It lives beside Nanite::FResources so the resources hold
 * only what a cooked game renders.
 */
class FStaticMeshNaniteEditorData
{
public:
	FStaticMeshNaniteEditorData();
	~FStaticMeshNaniteEditorData();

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
	bool RebuildBulkDataFromCacheAsync(Nanite::FResources& Resources, const UObject* Owner, bool& bFailed);

	UE_API bool HasBuildFromDDCError() const;
	void SetHasBuildFromDDCError(bool bHasError);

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
#endif

/**
 * Nanite-specific portion of a static mesh's derived render data: the encoded Nanite resources
 * plus the Nanite-derived metadata (fallback availability and size estimates). Owned by
 * FStaticMeshRenderData and always allocated alongside it; HasValidNaniteData distinguishes
 * meshes that actually built Nanite data from those carrying an empty container.
 *
 * Splitting this out of FStaticMeshRenderData aligns the runtime representation with the derived
 * data cache decomposition: this type is the unit that the Nanite cache record stores and
 * fetches independently of the LOD render data.
 */
class FStaticMeshNaniteData
{
public:
	UE_API FStaticMeshNaniteData();
	UE_API ~FStaticMeshNaniteData();

	FStaticMeshNaniteData(const FStaticMeshNaniteData&) = delete;
	FStaticMeshNaniteData& operator=(const FStaticMeshNaniteData&) = delete;

	/** Nanite resource data: root pages, cluster hierarchy, and streaming page state. */
	Nanite::FResources Resources;

#if WITH_EDITOR
	/** Derived data cache state of the streaming pages of Resources. */
	FStaticMeshNaniteEditorData EditorData;
#endif

	/**
	 * True when the derived data contains a renderable non-Nanite LOD0. Serialized by
	 * FStaticMeshRenderData inside its packed render data flags byte, whose layout the render
	 * data owns (it packs non-Nanite flags into the same byte).
	 */
	bool bHasNaniteFallbackMesh = false;

#if WITH_EDITORONLY_DATA
	/**
	 * Mirror of NaniteSettings.GenerateFallback, used by HasNaniteFallbackMesh when the owning
	 * UStaticMesh is not reachable.
	 */
	bool bForceGenerateNaniteFallbackMesh = false;

	/** Estimate of total compressed size of Nanite data, streaming and non-streaming included. */
	uint64 EstimatedNaniteTotalCompressedSize = 0;

	/** Estimate of compressed size of Nanite streaming data. */
	uint64 EstimatedNaniteStreamingCompressedSize = 0;

	/** Diagnostic per-category GPU byte breakdown of the built Nanite data. */
	Nanite::FNaniteMeshDataStats NaniteMeshDataStats;
#endif

	/**
	 * Serializes the Nanite resource payload. The caller (FStaticMeshRenderData::Serialize)
	 * positions this within its stream and serializes the metadata fields above directly, so the
	 * derived data layout is owned by the render data.
	 */
	UE_API void Serialize(FArchive& Ar, UStaticMesh* Owner, bool bCooked);

	UE_API void InitResources(const UStaticMesh* Owner);
	UE_API bool ReleaseResources();

	/** True when Nanite resource data was built for this mesh. */
	UE_API bool HasValidNaniteData() const;

	/**
	 * Whether a renderable non-Nanite LOD0 exists for the shader platform (emulated as always present in editor builds).
	 * Precondition: only valid to call when HasValidNaniteData() returns true (asserts otherwise).
	 */
	UE_API bool HasNaniteFallbackMesh(EShaderPlatform ShaderPlatform) const;

	UE_API void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const;
};

#undef UE_API
