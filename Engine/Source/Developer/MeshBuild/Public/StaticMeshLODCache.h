// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "Containers/SharedString.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataValueId.h"
#include "Memory/SharedBuffer.h"

#define UE_API MESHBUILD_API

namespace UE::DerivedData { class IRequestOwner; }

namespace UE::StaticMesh
{

/**
 * Derives the cache key for a non-inlined static mesh LOD's render-buffer record (bucket
 * "StaticMeshLOD") from the LOD's existing derived data key string (FStaticMeshLODResources::
 * DerivedDataKey, produced by BuildStaticMeshLODDerivedDataKey). A record-layout schema version
 * is folded in here. Recomputed, never stored — keeping the record key and the LOD's
 * DerivedDataKey in lockstep by construction.
 */
UE_API DerivedData::FCacheKey MakeStaticMeshLODCacheKey(const FString& LODDerivedDataKey);

/** The bucket holding per-LOD render-buffer records. */
UE_API const DerivedData::FCacheBucket& GetStaticMeshLODCacheBucket();

/**
 * The record's single value: one LOD's serialized render buffers (the
 * FStaticMeshLODResources::SerializeBuffers payload). The FStaticMeshBuffersSize fields are carried
 * as record metadata (FCacheRecordBuilder::SetMeta), not as a value — they are descriptive only,
 * recovered by the consumer directly from SerializeBuffers, and record metadata must not be relied
 * upon to read back from a build pipeline.
 */
UE_API const DerivedData::FValueId& GetStaticMeshLODBuffersValueId();

/**
 * Stores one non-inlined LOD's render buffers as a content-addressed record. Probes for an
 * existing record first and skips the put when present; the put is issued through the provided
 * request owner (pass a Blocking owner and Wait() for deterministic completion, or KeepAlive()
 * for fire-and-forget). Captures only the provided owned buffer.
 */
UE_API void PutStaticMeshLODCacheRecord(
	DerivedData::IRequestOwner& Owner,
	const FSharedString& Name,
	const FString& LODDerivedDataKey,
	const FSharedBuffer& BuffersPayload,
	uint32 SerializedBuffersSize,
	uint32 DepthOnlyIBSize,
	uint32 ReversedIBsSize);

} // namespace UE::StaticMesh

#undef UE_API

#endif // WITH_EDITOR
