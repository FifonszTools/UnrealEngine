// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"

#include "StaticMeshExtension.generated.h"

class FArchive;
struct FStaticMeshBuildMeshDescriptionsParams;

/** The points of a static mesh's stream where IStaticMeshExtension::SerializeExtension reads or writes its data. */
enum class EStaticMeshSerializePoint : uint8
{
	/** In the mesh's own data, right after the flag that says whether it is cooked. Every save and load of the mesh. */
	Asset,

	/**
	 * At the end of cooked render data that keeps the data cooking needs, which a cook for a cooked cooker does. Only in those
	 * streams, and only in builds with editor-only data.
	 */
	CookedPlatformData,
};

UINTERFACE(MinimalAPI, meta=(CannotImplementInterfaceInBlueprint))
class UStaticMeshExtension : public UInterface
{
	GENERATED_BODY()
};

/**
 * What a module that extends UStaticMesh is told about the mesh, at the points where its data is serialized and where the mesh
 * is loaded and built. A partial of UStaticMesh implements it, and UStaticMesh reaches it with Cast<IStaticMeshExtension>(Mesh).
 * Without one, the mesh skips the calls, except at the points of its stream that hold the extension's data (see SerializeExtension).
 */
class IStaticMeshExtension
{
	GENERATED_BODY()

public:
	/**
	 * Reads or writes the extension's data at a point of the mesh's stream. The data has no size in the stream, so a mesh without
	 * an extension can neither write nor skip it: UStaticMesh fails when it reaches a point that has data and finds no extension.
	 */
	virtual void SerializeExtension(FArchive& Ar, EStaticMeshSerializePoint Point) = 0;

	/** The post load of the mesh, on the game thread, before any of its work can run on another thread. */
	virtual void OnBeginPostLoad() = 0;

	/** The fast path of UStaticMesh::BuildFromMeshDescriptions built the render data and its bounds. */
	virtual void OnRenderDataBuiltFromMeshDescriptions(const FStaticMeshBuildMeshDescriptionsParams& Params) = 0;

	/** UStaticMesh::BuildFromMeshDescriptions finished. bHadRenderResources: the mesh's render resources were initialized before. */
	virtual void OnBuiltFromMeshDescriptions(bool bHadRenderResources) = 0;

#if WITH_EDITORONLY_DATA
	/**
	 * UStaticMesh::SetRenderData replaced the render data. Not called when the mesh loads cooked render data, which comes with the
	 * extension's data for it (EStaticMeshSerializePoint::CookedPlatformData). Only builds with editor-only data have data that
	 * describes the render data.
	 */
	virtual void OnRenderDataReplaced() = 0;
#endif

#if WITH_EDITOR
	/** UStaticMesh::SetMaterial changed the material of a slot. */
	virtual void OnMaterialChanged(int32 MaterialIndex) = 0;
#endif
};
