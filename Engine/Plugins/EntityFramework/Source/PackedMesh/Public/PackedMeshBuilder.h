// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "Math/Transform.h"
#include "PackedMesh.h"
#include "Misc/NotNull.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#define UE_API PACKEDMESH_API

class UMaterialInterface;
class UObject;
class UStaticMesh;

/** Everything a producer knows about the instances to bake. Transforms are in packed mesh space. */
struct FPackedMeshBuildInput
{
	struct FInstance
	{
		TObjectPtr<UStaticMesh> Mesh;

		/** Per material slot of Mesh. A null or missing entry keeps the mesh default. */
		TArray<TObjectPtr<UMaterialInterface>> MaterialOverrides;

		/**
		 * Index into the owning FPackedMeshBuildInput::DescriptorTable. That descriptor's StaticMesh and
		 * OverrideMaterials are ignored; Mesh and MaterialOverrides above win. Defaults to 0, the table's
		 * always-present default entry, so an instance that needs no custom descriptor requires no table bookkeeping.
		 */
		int32 DescriptorIndex = 0;

		FTransform Transform;

		/** Per-instance custom data floats. Instances with different counts land in different batches. */
		TArray<float> CustomData;
	};

	TArray<FInstance> Instances;
	FPackedMeshBuildSettings Settings;

	/**
	 * The descriptor of a part drawn by an untouched mesh_component: the values a mesh_component can override hold its class
	 * defaults (see UE::SceneGraph::PackedMesh::CopyComponentValuesToDescriptor), every other field the ISM component default,
	 * so a batch baked from it renders as an untouched mesh_component draws its own mesh. Start custom descriptors from it
	 * rather than from a default-constructed FSoftISMComponentDescriptor: an ISM default that differs from the mesh_component
	 * one (contact shadows on) is kept by a packed mesh_component left at its class defaults, which cannot turn it off.
	 */
	static UE_API FSoftISMComponentDescriptor MakeDefaultDescriptor();

	/**
	 * Descriptors referenced by FInstance::DescriptorIndex. Element 0 is always present and holds MakeDefaultDescriptor().
	 * Producers that put the same descriptor on many instances should add it once with AddDescriptor and point every
	 * instance at the returned index, rather than copying it onto each instance: the builder bakes and hashes each
	 * table entry once, not once per instance that references it.
	 */
	TArray<FSoftISMComponentDescriptor> DescriptorTable = { MakeDefaultDescriptor() };

	/** Appends Descriptor to DescriptorTable and returns the index to assign to FInstance::DescriptorIndex. */
	int32 AddDescriptor(const FSoftISMComponentDescriptor& Descriptor)
	{
		return DescriptorTable.Add(Descriptor);
	}
};

/**
 * Turns a flat instance list into a fully baked UPackedMesh: batches, unique materials, per-batch transform
 * precision, spatial locality order, random ids and bounds. The builder never saves packages; the producer does.
 */
class FPackedMeshBuilder
{
public:
	/**
	 * Returns nullptr when no instance has a valid mesh. Outer must be a UPackage (inlined packed meshes are not supported).
	 * Always creates a new object: it also returns nullptr, with an error, when Outer already holds an
	 * object named Name. Use RebuildInPlace to replace the content of an existing packed mesh.
	 */
	[[nodiscard]] static UE_API UPackedMesh* Build(const FPackedMeshBuildInput& Input, TNotNull<UObject*> Outer, FName Name = NAME_None);

	/**
	 * Builds the long package name for an entity-owned standalone UPackedMesh asset associated with MapPackageName:
	 * - Persistent maps (e.g. "/Plugin/Maps/MyMap"): "<MapDir>/PackedMeshes/<MapName>/<SanitizedEntityName>[_<Suffix>]_PackedMesh"
	 * - Transient or /Temp/ maps: "/Temp/PackedMeshes/<SanitizedEntityName>[_<Suffix>]_PackedMesh"
	 */
	static UE_API FString MakeEntityOwnedPackageName(const FString& MapPackageName, FStringView EntityName, FStringView UniqueSuffix = FStringView());

#if WITH_EDITOR
	/**
	 * Bakes Input into PackedMesh as Build would bake it into a new object, while keeping the packed mesh's identity (object,
	 * path and flags), so every reference to it stays valid: the reimport counterpart of Build. The one difference is the
	 * Verse names of the unique materials, which are assigned as RefreshFromParts assigns them: a material the packed mesh
	 * already had keeps its name, so overrides addressed by name stay on their material. Returns false,
	 * leaving PackedMesh untouched, when no instance has a valid mesh, or when PackedMesh's package is not yet fully loaded
	 * (an ensure fires; callers must fully load it first, or a load finishing later would silently revert the rebuild).
	 * On success, marks the package dirty, broadcasts UPackedMesh::GetOnRefreshedDelegate() so live components
	 * recreate their render and physics states for the new batches, and calls PostEditChange so editor views such as
	 * details panels, thumbnails and the Content Browser refresh. Like a reimport, it is not undoable: nothing is
	 * recorded in an open transaction.
	 */
	static UE_API bool RebuildInPlace(const FPackedMeshBuildInput& Input, UPackedMesh& PackedMesh);
#endif // WITH_EDITOR

	/** Hash of every input Build reads, identical for identical inputs across processes. */
	static UE_API uint64 ComputeSourceHash(const FPackedMeshBuildInput& Input);

#if WITH_EDITOR
	/**
	 * Recomputes everything the packed mesh derives from its part meshes (unique materials and their Verse names, slot
	 * tables, bounds, source digests) from the meshes as they are now. Explicit overrides are carried over by slot name;
	 * the authored instances, transforms and descriptors are untouched. Marks the package dirty. Returns false when no
	 * batch has a mesh to refresh from. On success, broadcasts UPackedMesh::GetOnRefreshedDelegate() so live
	 * components can re-derive their material cache and cached bounds; it is not broadcast on failure. Undoable when the
	 * caller opens a transaction around it: the packed mesh is recorded in it, and an undo or redo broadcasts the same
	 * delegate.
	 */
	static UE_API bool RefreshFromParts(UPackedMesh& PackedMesh);
#endif // WITH_EDITOR
};

#undef UE_API
