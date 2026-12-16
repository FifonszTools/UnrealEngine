// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Hash/ShaderHash.h"
#include "IO/IoChunkId.h"
#include "IO/IoHash.h"
#include "Memory/MemoryView.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "UObject/NameTypes.h"

namespace UE::ShaderLibrary::Zen
{
	static constexpr uint32 RuntimeHeaderTag = 0x5A4C4835; // ZLH5: per-shader pipeline usage
	/**
	 * ZLIX: the chunk of a library that is published as package libraries. After the tag a count, then for each
	 * package library the length and the UTF-8 bytes of its name. The headers of those libraries together are the library.
	 */
	static constexpr uint32 LibraryIndexTag = 0x5A4C4958;
	static constexpr ANSICHAR RawResourceAddressDomain[] = "ShaderLibraryRawResourceV1";
	static constexpr uint32 ShaderDescriptorWireSize = 38;
	static constexpr uint32 MapRowWireSize = 16;

	struct FMapRow
	{
		FShaderHash ResourceHash;
		uint32 FirstMembershipIndex = 0;
		uint32 ShaderCount = 0;
	};

	inline FIoChunkId GetRawResourceChunkId(const FIoChunkId& LibraryChunkId, const FIoHash& RawHash)
	{
		FIoHashBuilder Builder;
		Builder.Update(MakeMemoryView(RawResourceAddressDomain, sizeof(RawResourceAddressDomain) - 1));
		Builder.Update(MakeMemoryView(LibraryChunkId.GetData(), LibraryChunkId.GetSize()));
		Builder.Update(MakeMemoryView(RawHash.GetBytes()));
		const FIoHash AddressHash = Builder.Finalize();
		uint8 ChunkBytes[12];
		FMemory::Memcpy(ChunkBytes, AddressHash.GetBytes(), 11);
		ChunkBytes[11] = static_cast<uint8>(EIoChunkType::ShaderCode);
		FIoChunkId ChunkId;
		ChunkId.Set(ChunkBytes, sizeof(ChunkBytes));
		return ChunkId;
	}
}
