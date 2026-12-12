// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=======================================================================================
	ShaderCodeArchiveInternal.h: Shared types and helpers for the shader code library
=========================================================================================*/

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Hash/ShaderHash.h"
#include "IO/IoChunkId.h"
#include "Misc/CoreDelegates.h"
#include "UObject/NameTypes.h"
#include "RHIShaderPlatform.h"
#include "DataDrivenShaderPlatformInfo.h"

#define UE_API RENDERCORE_API

#if WITH_EDITORONLY_DATA && !USE_MMAPPED_SHADERARCHIVE
class FSerializedShaderArchive;
/** Sort metadata once and return the shader-index permutation for separately owned selected resources. */
UE_API void SortShaderArchiveMetadata(FSerializedShaderArchive& Archive, TArray<int32>& OutNewToOldShaderIndices);
#endif

namespace ShaderCodeArchive
{
	enum class ESaveToDiskTarget : uint8
	{
		Staging = 0,
		CookCache,
	};

	enum class ESaveToDiskSortOrder : uint8
	{
		/**
		 * Shaders of a cooked shader library are sorted by the order in which they are
		 * discovered during cook. This is better for performance when the library is loaded at runtime, since
		 * runtime load order is correlated with cooker load order. But the correlation is not perfect, and cooker
		 * load order is non-deterministic. This sort order is not beneficial at all if IoStore is used, because
		 * the libraries are sorted into a different sort order when IoStore puts them into containers.
		 */
		PackageLoad,
		/**
		 * Shaders of a cooked shader library are sorted by their hash values. This is useful for cook determinism:
		 * the bytes of the shader library in two different cooks are identical if shader inputs are unchanged between
		 * the cooks.
		 */
		ShaderHash,
	};
	
	inline FIoChunkId GetCanonicalTableChunkId(FName PlatformName)
	{
		FString Name = FString::Printf(TEXT("MaterializationCanonical-%s"), *PlatformName.ToString());
		Name.ToLowerInline();
		uint64 Hash = FShaderHash::HashBuffer(reinterpret_cast<const char*>(*Name), Name.Len() * sizeof(TCHAR)).Hash;
		return CreateIoChunkId(Hash, 0, EIoChunkType::ShaderCodeLibrary);
	}

	inline FIoChunkId GetShaderCodeArchiveChunkId(const FString& LibraryName, FName FormatName)
	{
		FString Name = FString::Printf(TEXT("%s-%s"), *LibraryName, *FormatName.ToString());
		Name.ToLowerInline();
		uint64 Hash = FShaderHash::HashBuffer(reinterpret_cast<const char*>(*Name), Name.Len() * sizeof(TCHAR)).Hash;
		return CreateIoChunkId(Hash, 0, EIoChunkType::ShaderCodeLibrary);
	}

	template <int HashSize>
	FIoChunkId GetShaderCodeChunkId(const uint8(&HashBytes)[HashSize])
	{
		static_assert(HashSize >= 11); // ensure the hash is big enough
		uint8 Data[12];
		FMemory::Memcpy(Data, HashBytes, 11); // 11 bytes from given hash
		*reinterpret_cast<uint8*>(&Data[11]) = static_cast<uint8>(EIoChunkType::ShaderCode); // last byte is chunk type
		FIoChunkId ChunkId;
		ChunkId.Set(Data, 12);
		return ChunkId;
	}
	
	inline FIoChunkId GetLibraryScopedShaderGroupChunkId(const FIoChunkId& ContentChunkId, const FIoChunkId& LibraryChunkId)
	{
		uint8 Input[24];
		FMemory::Memcpy(Input,      ContentChunkId.GetData(), 12);
		FMemory::Memcpy(Input + 12, LibraryChunkId.GetData(), 12);
		const uint64 Hash = FShaderHash::HashBuffer(Input, sizeof(Input)).Hash;
		return CreateIoChunkId(Hash, 0, EIoChunkType::ShaderCode);
	}
} // namespace ShaderCodeArchive

#undef UE_API
