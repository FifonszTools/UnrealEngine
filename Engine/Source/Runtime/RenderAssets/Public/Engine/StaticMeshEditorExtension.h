// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"

#include "StaticMeshEditorExtension.generated.h"

class FArchive;
struct FMeshDescription;
struct FStaticMeshBuildMeshDescriptionsParams;

#if WITH_EDITOR

UINTERFACE(MinimalAPI, meta=(CannotImplementInterfaceInBlueprint))
class UStaticMeshEditorExtension : public UInterface
{
	GENERATED_BODY()
};

/**
 * The source model work UStaticMesh does in the middle of its own functions in the editor: at the end of its load, in its async post
 * load, when it is built from mesh descriptions, when it enforces its light map restrictions and when a material is set. A partial of
 * UStaticMesh that owns the source models implements it, and UStaticMesh reaches it with Cast<IStaticMeshEditorExtension>(Mesh).
 * Without one, the mesh has no source models: it skips the calls, and the light map restrictions it enforces from the source models
 * allow one UV channel.
 */
class IStaticMeshEditorExtension
{
	GENERATED_BODY()

public:
	/**
	 * Fixes up the source models and what UStaticMesh derives from them in data saved by older versions, after UStaticMesh::Serialize
	 * loaded the materials. Ar is the archive the mesh was loaded from, for its versions. bHasSpeedTreeWind: the mesh has SpeedTree wind.
	 */
	virtual void FixUpLoadedSourceModels(const FArchive& Ar, bool bHasSpeedTreeWind) = 0;

	/** Returns an estimate of the peak amount of memory required to build the mesh. */
	virtual int64 GetBuildRequiredMemoryEstimate() const = 0;

	/**
	 * Makes the mesh's source models the first NumLODs of MeshDescriptions and commits them, with the build settings and commit
	 * options of Params. UStaticMesh::BuildFromMeshDescriptions calls it when Params.bCommitMeshDescription is set.
	 */
	virtual void CommitMeshDescriptionsForBuild(const TArray<const FMeshDescription*>& MeshDescriptions, int32 NumLODs, const FStaticMeshBuildMeshDescriptionsParams& Params) = 0;

	/**
	 * Returns how many UV channels every LOD's source can give a light map, at most MaxNumUVs. A generated LOD counts as its base LOD.
	 * Returns 1 when a LOD has no mesh description or the mesh has no source models.
	 */
	virtual int32 GetNumLightmapUVChannels(int32 MaxNumUVs) const = 0;

	/** Loads the mesh descriptions of all LODs, so that a transaction that follows doesn't record their loading. */
	virtual void LoadMeshDescriptions() = 0;
};

#endif // WITH_EDITOR
