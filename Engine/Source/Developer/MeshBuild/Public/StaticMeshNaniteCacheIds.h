// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "DerivedDataCacheKey.h"
#include "DerivedDataValueId.h"

#define UE_API MESHBUILD_API

namespace UE::StaticMesh
{

/** The bucket holding static mesh Nanite build records. */
UE_API const DerivedData::FCacheBucket& GetNaniteMeshCacheBucket();

/** Value holding the serialized Nanite::FResources (root data, hierarchy, page states; streaming pages skipped). */
UE_API const DerivedData::FValueId& GetNaniteResourcesValueId();

/** Value holding the Nanite streaming pages; the Nanite streamer chunk-fetches against this value. */
UE_API const DerivedData::FValueId& GetNaniteStreamingDataValueId();

/** Value holding the serialized fallback mesh output (Nanite::IBuilderModule::FOutputMeshData). */
UE_API const DerivedData::FValueId& GetNaniteFallbackMeshValueId();

/** Value holding the serialized ray tracing fallback mesh output, when generated. */
UE_API const DerivedData::FValueId& GetNaniteRayTracingFallbackMeshValueId();

/**
 * Value holding the compact binary build outputs the consumer needs on a record hit but cannot
 * recompute without redoing input preparation: the Nanite input mesh's source bounds and the
 * compressed-size estimates. These are read back, so they are a value, not record metadata.
 * (Purely descriptive info — a schema tag and which values were produced — lives in the record
 * metadata via SetMeta instead, and is never relied upon to read back.)
 */
UE_API const DerivedData::FValueId& GetNaniteBuildInfoValueId();

} // namespace UE::StaticMesh

#undef UE_API

#endif // WITH_EDITOR
