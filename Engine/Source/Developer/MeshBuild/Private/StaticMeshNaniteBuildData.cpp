// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshNaniteBuildData.h"

#if WITH_EDITORONLY_DATA

#include "Serialization/CompactBinary.h"
#include "UObject/Object.h"

#if WITH_EDITOR
#include "DerivedDataCache.h"
#include "DerivedDataRequestOwner.h"
#include "Rendering/NaniteResourceData.h"
#endif

#if WITH_EDITOR
FStaticMeshNaniteEditorData::FStaticMeshNaniteEditorData() = default;
FStaticMeshNaniteEditorData::~FStaticMeshNaniteEditorData() = default;

bool FStaticMeshNaniteEditorData::HasBuildFromDDCError() const
{
	return RebuildState.load() == ERebuildState::InitialAfterFailed;
}

void FStaticMeshNaniteEditorData::SetHasBuildFromDDCError(bool bHasError)
{
	if (bHasError)
	{
		ERebuildState ExpectedState = ERebuildState::Initial;
		RebuildState.compare_exchange_strong(ExpectedState, ERebuildState::InitialAfterFailed);
	}
	else
	{
		ERebuildState ExpectedState = ERebuildState::InitialAfterFailed;
		RebuildState.compare_exchange_strong(ExpectedState, ERebuildState::Initial);
	}
}

void FStaticMeshNaniteEditorData::BeginRebuildBulkDataFromCache(Nanite::FResources& Resources, const UObject* Owner)
{
	check(IsInitialState(RebuildState.load()));
	if (!Resources.HasStreamingData() || (Resources.ResourceFlags & NANITE_RESOURCE_FLAG_STREAMING_DATA_IN_DDC) == 0u)
	{
		return;
	}

	using namespace UE::DerivedData;

	const FCacheKey& Key = *DDCKey.AsCacheKey();
	check(!Key.Hash.IsZero());

	FCacheGetChunkRequest Request;
	Request.Name = Owner->GetPathName();
	Request.Id = FValueId::FromName("NaniteStreamingData");
	Request.Key = Key;
	Request.RawHash = DDCRawHash;
	check(!DDCRawHash.IsZero());

	RebuildRequestOwner = MakePimpl<FRequestOwner>(EPriority::Normal);
	RebuildState.store(ERebuildState::Pending);

	GetCache().GetChunks(MakeArrayView(&Request, 1), *RebuildRequestOwner,
		[this, &Resources](FCacheGetChunkResponse&& Response)
		{
			if (Response.Status == EStatus::Ok)
			{
				FByteBulkData& StreamablePages = Resources.StreamablePages;
				StreamablePages.Lock(LOCK_READ_WRITE);
				uint8* Ptr = (uint8*)StreamablePages.Realloc(Response.RawData.GetSize());
				FMemory::Memcpy(Ptr, Response.RawData.GetData(), Response.RawData.GetSize());
				StreamablePages.Unlock();
				StreamablePages.SetBulkDataFlags(BULKDATA_Force_NOT_InlinePayload);
				RebuildState.store(ERebuildState::Succeeded);
			}
			else
			{
				RebuildState.store(ERebuildState::Failed);
			}
		});
}

void FStaticMeshNaniteEditorData::EndRebuildBulkDataFromCache()
{
	if (RebuildRequestOwner)
	{
		RebuildRequestOwner->Wait();
		RebuildRequestOwner.Reset();
	}
	const ERebuildState NewState = RebuildState.load() != ERebuildState::Failed ? ERebuildState::Initial : ERebuildState::InitialAfterFailed;
	RebuildState.store(NewState);
}

bool FStaticMeshNaniteEditorData::RebuildBulkDataFromCacheAsync(Nanite::FResources& Resources, const UObject* Owner, bool& bFailed)
{
	bFailed = false;

	if (!Resources.HasStreamingData() || (Resources.ResourceFlags & NANITE_RESOURCE_FLAG_STREAMING_DATA_IN_DDC) == 0u)
	{
		return true;
	}

	if (IsInitialState(RebuildState.load()))
	{
		if (Resources.StreamablePages.IsBulkDataLoaded())
		{
			return true;
		}

		// Handle Initial state first so we can transition directly to Succeeded/Failed if the data was immediately available from the cache.
		check(!RebuildRequestOwner.IsValid());
		BeginRebuildBulkDataFromCache(Resources, Owner);
	}

	switch (RebuildState.load())
	{
	case ERebuildState::Pending:
		return false;
	case ERebuildState::Succeeded:
		check(Resources.StreamablePages.GetBulkDataSize() > 0);
		EndRebuildBulkDataFromCache();
		return true;
	case ERebuildState::Failed:
		bFailed = true;
		EndRebuildBulkDataFromCache();
		return true;
	default:
		check(false);
		return true;
	}
}
#endif // WITH_EDITOR

FStaticMeshNaniteBuildData::FStaticMeshNaniteBuildData() = default;
FStaticMeshNaniteBuildData::~FStaticMeshNaniteBuildData() = default;

void FStaticMeshNaniteBuildData::ReadBuildInfo(const FCbObjectView& BuildInfo)
{
	EstimatedNaniteTotalCompressedSize = BuildInfo["EstimatedTotalCompressedSize"].AsUInt64();
	EstimatedNaniteStreamingCompressedSize = BuildInfo["EstimatedStreamingCompressedSize"].AsUInt64();

	// Diagnostic byte breakdown POD blob; the size guard ignores records from before it existed or with another layout.
	const FMemoryView MeshDataStatsView = BuildInfo["MeshDataStats"].AsBinaryView();
	if (MeshDataStatsView.GetSize() == sizeof(Nanite::FNaniteMeshDataStats))
	{
		FMemory::Memcpy(&NaniteMeshDataStats, MeshDataStatsView.GetData(), sizeof(Nanite::FNaniteMeshDataStats));
	}
	else
	{
		NaniteMeshDataStats = Nanite::FNaniteMeshDataStats();
	}
}

#endif // WITH_EDITORONLY_DATA
