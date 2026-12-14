// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"

#include "StaticMeshEngineData.generated.h"

class FArchive;

/**
 * The Engine part of a static mesh's own serialized data: the collision and navigation data, the lighting guid, the sockets and, in the
 * editor, the source models. UStaticMesh::Serialize forwards to it through UE::CoreUObject::Partials::Serialize between its stream flags and
 * its render data, which is where these were written before.
 * Partials serialize in order of their names, so this must stay the only partial of UStaticMesh that declares Serialize: another one would
 * move the bytes. Editor.Meshes.StaticMesh.EngineDataSerialize pins the bytes, so it fails when these move or another partial writes
 * into the stream.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshEngineData
{
	GENERATED_BODY()

	void Serialize(FArchive& Ar);
};
