// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"

/**
 * Settings of one LOD for UStaticMesh::BuildFromMeshDescriptions, which names this type FBuildMeshDescriptionsLODParams.
 */
struct FStaticMeshBuildMeshDescriptionsLODParams
{
	/**
	 * If true, Tangents will be stored at 16 bit vs 8 bit precision.
	 */
	bool bUseHighPrecisionTangentBasis = false;

	/**
	 * If true, UVs will be stored at full floating point precision.
	 */
	bool bUseFullPrecisionUVs = false;
};

/**
 * Structure that defines parameters passed into the build mesh description function. UStaticMesh::BuildFromMeshDescriptions takes
 * it, and names this type FBuildMeshDescriptionsParams.
 */
struct FStaticMeshBuildMeshDescriptionsParams
{
	FStaticMeshBuildMeshDescriptionsParams()
		: bMarkPackageDirty(true)
		, bUseHashAsGuid(false)
		, bBuildSimpleCollision(false)
		, bCommitMeshDescription(true)
		, bFastBuild(false)
		, bAllowCpuAccess(false)
	{}

	/**
	 * If set to false, the caller can be from any thread but will have the
	 * responsibility to call MarkPackageDirty() from the main thread.
	 */
	bool bMarkPackageDirty;

	/**
	 * Uses a hash as the GUID, useful to prevent recomputing content already in cache.
	 * Set to false by default.
	 */
	bool bUseHashAsGuid;

	/**
	 * Builds simple collision as part of the building process. Set to false by default.
	 */
	bool bBuildSimpleCollision;

	/**
	 * Commits the MeshDescription as part of the building process. Set to true by default.
	 */
	bool bCommitMeshDescription;

	/**
	 * Specifies that the mesh will be built by the fast path (mandatory in non-editor builds).
	 * Set to false by default.
	 */
	bool bFastBuild;

	/**
	 * Ored with the value of bAllowCpuAccess on the static mesh. Set to false by default.
	 */
	bool bAllowCpuAccess;

	/**
	 * Extra optional LOD params. Overrides any previous settings from source model build settings.
	 */
	TArray<FStaticMeshBuildMeshDescriptionsLODParams> PerLODOverrides;
};
