// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Rendering/NaniteResourceData.h"

#define UE_API RENDERASSETS_API

/**
 * Nanite-specific portion of a static mesh's derived render data: the encoded Nanite resources
 * and whether a fallback mesh exists. Owned by FStaticMeshRenderData and always allocated
 * alongside it; HasValidNaniteData distinguishes meshes that actually built Nanite data from
 * those carrying an empty container. It holds only what a cooked game renders; the editor's
 * build output is in FStaticMeshNaniteBuildData, which the build data of the render data holds.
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

	/**
	 * True when the derived data contains a renderable non-Nanite LOD0. Serialized by
	 * FStaticMeshRenderData inside its packed render data flags byte, whose layout the render
	 * data owns (it packs non-Nanite flags into the same byte).
	 */
	bool bHasNaniteFallbackMesh = false;

	/** True when Nanite resource data was built for this mesh. */
	UE_API bool HasValidNaniteData() const;

	/**
	 * Whether the derived data has a renderable non-Nanite LOD0. Editor builds emulate the answer per shader
	 * platform in FStaticMeshRenderData::HasNaniteFallbackMesh instead.
	 * Precondition: only valid to call when HasValidNaniteData() returns true (asserts otherwise).
	 */
	UE_API bool HasNaniteFallbackMesh() const;

	UE_API void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const;
};

#undef UE_API
