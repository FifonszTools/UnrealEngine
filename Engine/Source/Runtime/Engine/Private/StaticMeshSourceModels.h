// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshEditorExtension.h"

#include "StaticMeshSourceModels.generated.h"

#if WITH_EDITOR

/**
 * The Blueprint and script functions of a static mesh that edit its source models, and the mesh's IStaticMeshEditorExtension.
 *
 * The functions are functions of UStaticMesh for Blueprint and Python, under the same names, and call FStaticMeshEditorData's
 * function of the same name. UHT rejects a UFUNCTION in FStaticMeshEditorData, which exists only with editor-only data.
 *
 * As the mesh's IStaticMeshEditorExtension (Cast<IStaticMeshEditorExtension>(Mesh) returns this partial), it does the source model
 * work UStaticMesh's own functions need, with FStaticMeshEditorData's functions. FStaticMeshEditorData can't implement it: an interface
 * of the editor can't be a base of a type that builds with editor-only data and no editor.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshSourceModelFunctions : public IStaticMeshEditorExtension
{
	GENERATED_BODY()

	// The interface's generated destructor is protected and not virtual. Partials are destroyed through their own type
	// (FPartialClass::Destructor), so this only keeps the destructor consistent with the virtual functions (C4265).
	virtual ~FStaticMeshSourceModelFunctions() = default;

	UFUNCTION(BlueprintCallable, Category="StaticMesh")
	void SetNumSourceModels(int32 Num);

	//~ Begin IStaticMeshEditorExtension Interface
	/**
	 * Sets the distance field self shadow bias from LOD 0's build settings before it was a property of the mesh, adds the section info
	 * of a SpeedTree billboard LOD saved without it, and keeps the legacy tangent scaling of meshes saved with a non-uniform build scale.
	 */
	virtual void FixUpLoadedSourceModels(const FArchive& Ar, bool bHasSpeedTreeWind) override;
	virtual int64 GetBuildRequiredMemoryEstimate() const override;
	virtual void CommitMeshDescriptionsForBuild(const TArray<const FMeshDescription*>& MeshDescriptions, int32 NumLODs, const FStaticMeshBuildMeshDescriptionsParams& Params) override;
	virtual int32 GetNumLightmapUVChannels(int32 MaxNumUVs) const override;
	virtual void LoadMeshDescriptions() override;
	//~ End IStaticMeshEditorExtension Interface
};

#endif // WITH_EDITOR
