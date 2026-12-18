// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"

#include "StaticMeshBuildEditorEvents.generated.h"

#define UE_API ENGINE_API

#if WITH_EDITOR
class FStaticMeshPostLoadContext;
class FStaticMeshRenderData;
class ITargetPlatform;
class UStaticMesh;
enum EShaderPlatform : uint16;
struct FResourceSizeEx;
struct FStaticMeshRenderDataBuildData;

UINTERFACE(MinimalAPI, meta=(CannotImplementInterfaceInBlueprint))
class UStaticMeshBuildEditorEvents : public UInterface
{
	GENERATED_BODY()
};

/**
 * Editor build steps interleaved with a mesh's own work, implemented by its build partial.
 * The source model partial can be present independently of the build partial. Without the latter
 * the mesh loads synchronously, keeps its running render data and has no cached platform data.
 */
class IStaticMeshBuildEditorEvents
{
	GENERATED_BODY()

public:
	/** The mesh's build partial or the stateless defaults when that partial isn't linked. */
	static UE_API IStaticMeshBuildEditorEvents& Get(UStaticMesh* Mesh);
	static UE_API const IStaticMeshBuildEditorEvents& Get(const UStaticMesh* Mesh);

	virtual void BeginPostLoad(FStaticMeshPostLoadContext& Context) {}
	/** A canceled build returns false to stop the rest of the post load. */
	virtual bool ExecutePostLoad(FStaticMeshPostLoadContext& Context) { return true; }
	virtual void FinishExecutePostLoad(FStaticMeshPostLoadContext& Context) {}
	virtual void BeginBuildFromMeshDescriptions() {}
	virtual void ResetRunningRenderDataBuildData() {}
	virtual void GetCachedPlatformRenderDataResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const {}
	virtual const FStaticMeshRenderDataBuildData* FindBuildData(const FStaticMeshRenderData& RenderData) const { return nullptr; }
	/** Null asks the caller to use the running render data. */
	virtual FStaticMeshRenderData* BuildPlatformRenderData(const ITargetPlatform* Platform) { return nullptr; }
	virtual void OnNaniteAssemblyReferenceBuilt() {}
	virtual void ResolveSectionInfo(FStaticMeshRenderData& RenderData) {}
	UE_API virtual bool HasNaniteFallbackMesh(const FStaticMeshRenderData& RenderData, EShaderPlatform ShaderPlatform) const;
};
#endif

#undef UE_API
