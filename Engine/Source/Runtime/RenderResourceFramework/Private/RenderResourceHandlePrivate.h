// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "IO/IoChunkId.h"
#include "IO/PackageId.h"
#include "RenderResourceHandle.h"

#include <atomic>

namespace UE::RenderResource::Private
{
	/** Set in the 24-bit index of every name the editor derives, which leaves 23 bits for the sub-id. */
	inline constexpr uint32 NameIndexFlag = 1u << 23;
	inline constexpr uint32 MaxSubId = NameIndexFlag - 1;

	/** The name of sub-id SubId in a package, in the layout of a derived data chunk id: package id, index, type. */
	FIoChunkId MakeRenderResourceChunkId(FPackageId PackageId, uint32 SubId);

	/** The handle as the chunk id it is in the name table and, cooked, in the derived data reference its asset loaded. Framework only. */
	struct FHandleAccess
	{
		static const FIoChunkId& GetChunkId(const FRenderResourceHandle& Handle)
		{
			return Handle.ChunkId;
		}

		static FIoChunkId& GetChunkId(FRenderResourceHandle& Handle)
		{
			return Handle.ChunkId;
		}
	};

	inline const FIoChunkId& GetChunkId(const FRenderResourceHandle& Handle)
	{
		return FHandleAccess::GetChunkId(Handle);
	}

	inline FIoChunkId& GetChunkId(FRenderResourceHandle& Handle)
	{
		return FHandleAccess::GetChunkId(Handle);
	}

	/** The package id in bytes 0-7 of the handle; invalid for a handle that is not a derived data chunk id. */
	FPackageId GetPackageId(const FRenderResourceHandle& Handle);
}
