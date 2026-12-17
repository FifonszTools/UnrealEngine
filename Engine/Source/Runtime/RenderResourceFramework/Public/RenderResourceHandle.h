// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringFwd.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "IO/IoChunkId.h"
#include "IO/PackageId.h"
#include "Serialization/Archive.h"
#include "Templates/TypeHash.h"

class UObject;

namespace UE::RenderResource::Private
{
	struct FHandleAccess;
}

/**
 * Names one render resource, never its bytes: what an asset hands the renderer, and what the renderer acquires and loads by.
 * In the editor the name follows the asset's path: it can be computed from a soft path without loading, changes only with a rename or move, and an edit replaces the bytes behind it.
 * Cooked, the name is given by the load of the asset's package: only the loaded asset has it, and it resolves while that package stays loaded.
 * Opaque outside the framework: compare, hash and print it. A serialized copy names the resource only in the editor.
 */
struct FRenderResourceHandle
{
	bool IsValid() const
	{
		return ChunkId.IsValid();
	}

	bool operator==(const FRenderResourceHandle& Other) const
	{
		return ChunkId == Other.ChunkId;
	}

	bool operator!=(const FRenderResourceHandle& Other) const
	{
		return !(*this == Other);
	}

	friend uint32 GetTypeHash(const FRenderResourceHandle& Handle)
	{
		return GetTypeHash(Handle.ChunkId);
	}

	friend FArchive& operator<<(FArchive& Ar, FRenderResourceHandle& Handle)
	{
		Ar << Handle.ChunkId;
		return Ar;
	}

private:
	friend struct UE::RenderResource::Private::FHandleAccess;

	/**
	 * Editor: the owning package's id with a hash of the object path and the resource slot (MakeHandle).
	 * Cooked: the id the package load registers for the asset's payload reference (URenderResourceAsset::Serialize).
	 */
	FIoChunkId ChunkId = FIoChunkId::InvalidChunkId;
};

RENDERRESOURCEFRAMEWORK_API FString LexToString(const FRenderResourceHandle& Handle);

/** The same bytes as FRenderResourceHandle with compile-time kind safety. The kind is not encoded in the handle. */
template<typename KindTag>
struct TRenderResourceHandle
{
	FRenderResourceHandle Handle;

	TRenderResourceHandle() = default;

	explicit TRenderResourceHandle(const FRenderResourceHandle& InHandle)
		: Handle(InHandle)
	{
	}

	bool IsValid() const
	{
		return Handle.IsValid();
	}

	const FRenderResourceHandle& GetUntyped() const
	{
		return Handle;
	}

	operator const FRenderResourceHandle&() const
	{
		return Handle;
	}

	bool operator==(const TRenderResourceHandle& Other) const
	{
		return Handle == Other.Handle;
	}

	bool operator!=(const TRenderResourceHandle& Other) const
	{
		return Handle != Other.Handle;
	}

	friend uint32 GetTypeHash(const TRenderResourceHandle& InHandle)
	{
		return GetTypeHash(InHandle.Handle);
	}

	friend FArchive& operator<<(FArchive& Ar, TRenderResourceHandle& InHandle)
	{
		Ar << InHandle.Handle;
		return Ar;
	}
};

namespace UE::RenderResource
{
	/** Path identity. ObjectPathInPackage is the object's path relative to its package (UObject::GetPathName(Package)). */
	RENDERRESOURCEFRAMEWORK_API FRenderResourceHandle MakeHandle(FPackageId PackageId, FStringView ObjectPathInPackage, uint8 Slot);

	/**
	 * Path identity of an object, or a session-unique handle (AllocateTransientHandle) for objects in the transient package, which have no stable path.
	 * OutSourcePath receives the full object path the handle was derived from.
	 */
	RENDERRESOURCEFRAMEWORK_API FRenderResourceHandle MakeHandleForObject(const UObject& Object, uint8 Slot, FString* OutSourcePath = nullptr);

	/** A session-unique handle under the transient package's id, or the invalid handle once the session has used them all up; never valid in a recording or a cook. Any thread. */
	RENDERRESOURCEFRAMEWORK_API FRenderResourceHandle AllocateTransientHandle();

	RENDERRESOURCEFRAMEWORK_API bool IsTransientHandle(const FRenderResourceHandle& Handle);
}
