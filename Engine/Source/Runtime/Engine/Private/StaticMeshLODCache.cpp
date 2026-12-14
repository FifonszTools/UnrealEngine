// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshLODCache.h"

#if WITH_EDITOR

#include "DerivedDataCache.h"
#include "DerivedDataCacheKeyBuilder.h"
#include "DerivedDataCachePolicy.h"
#include "DerivedDataCacheRecord.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "HAL/IConsoleManager.h"
#include "Serialization/CompactBinaryWriter.h"

namespace UE::StaticMesh
{

DerivedData::FCacheKey MakeStaticMeshLODCacheKey(const FString& LODDerivedDataKey)
{
	// Bump to orphan all existing per-LOD records when the record layout changes.
	static constexpr FGuid SchemaVersion(TEXT("C7A0F3B2-5D81-4E69-9C4A-1F8E2D60B53A"));

	DerivedData::FCacheKeyBuilder KeyBuilder;
	KeyBuilder << SchemaVersion;
	KeyBuilder << const_cast<FString&>(LODDerivedDataKey);

	return KeyBuilder.Build(GetStaticMeshLODCacheBucket());
}

const DerivedData::FCacheBucket& GetStaticMeshLODCacheBucket()
{
	static const DerivedData::FCacheBucket Bucket(ANSITEXTVIEW("StaticMeshLOD"));
	return Bucket;
}

const DerivedData::FValueId& GetStaticMeshLODBuffersValueId()
{
	static const DerivedData::FValueId Id = DerivedData::FValueId::FromName(ANSITEXTVIEW("LODBuffers"));
	return Id;
}

void PutStaticMeshLODCacheRecord(
	DerivedData::IRequestOwner& Owner,
	const FSharedString& Name,
	const FString& LODDerivedDataKey,
	const FSharedBuffer& BuffersPayload,
	uint32 SerializedBuffersSize,
	uint32 DepthOnlyIBSize,
	uint32 ReversedIBsSize)
{
	using namespace UE::DerivedData;

	if (BuffersPayload.IsNull())
	{
		return;
	}

	const FCacheKey CacheKey = MakeStaticMeshLODCacheKey(LODDerivedDataKey);

	// The buffer sizes are descriptive only: the consumer (UE::StaticMesh::CacheRenderData) recovers
	// FStaticMeshBuffersSize directly from SerializeBuffers, never from this record. Carry them as
	// record metadata (excluded from content addressing, determinism checks, and value payload
	// bytes; not relied upon to read back), not as a value.
	FCbWriter MetaWriter;
	MetaWriter.BeginObject();
	MetaWriter.AddInteger(ANSITEXTVIEW("MetaDataSchema"), 1);
	MetaWriter.AddInteger(ANSITEXTVIEW("SerializedBuffersSize"), SerializedBuffersSize);
	MetaWriter.AddInteger(ANSITEXTVIEW("DepthOnlyIBSize"), DepthOnlyIBSize);
	MetaWriter.AddInteger(ANSITEXTVIEW("ReversedIBsSize"), ReversedIBsSize);
	MetaWriter.EndObject();

	FCacheRecordBuilder RecordBuilder(CacheKey);
	RecordBuilder.AddValue(GetStaticMeshLODBuffersValueId(), FValue::Compress(BuffersPayload));
	RecordBuilder.SetMeta(MetaWriter.Save().AsObject());

	// Probe for an existing record anywhere in the hierarchy (Query: no fetch, no propagation)
	// and chain the put from the completion callback on a miss, so an existing record's buffers
	// are never re-uploaded and nothing here blocks on the cache. The callback runs inside the
	// owner's request barrier (IRequestOwner::End), making the chained put on the same owner safe.
	FCacheGetRequest ProbeRequest;
	ProbeRequest.Name = Name;
	ProbeRequest.Key = CacheKey;
	ProbeRequest.Policy = FCacheRecordPolicy(ECachePolicy::Query | ECachePolicy::SkipData);

	GetCache().Get(MakeArrayView(&ProbeRequest, 1), Owner,
		[&Owner, Record = RecordBuilder.Build()](FCacheGetResponse&& Response)
		{
			if (Response.Status != EStatus::Ok)
			{
				const FCachePutRequest PutRequest{ Response.Name, Record };
				GetCache().Put(MakeArrayView(&PutRequest, 1), Owner);
			}
		});
}

} // namespace UE::StaticMesh

#endif // WITH_EDITOR
