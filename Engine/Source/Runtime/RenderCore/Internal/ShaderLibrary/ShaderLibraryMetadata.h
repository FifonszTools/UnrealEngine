// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Hash/ShaderHash.h"
#include "IO/IoHash.h"

/** Identity of a contributed or installed resource; RawHash is the hash of the resource as the library stores it (header without pipeline usage, then code). */
struct FShaderLibraryResourceDescriptor
{
	FShaderHash ShaderHash;
	FIoHash RawHash;
	uint32 UncompressedSize = 0;
	uint32 CompressedSize = 0;
	uint8 Frequency = 0;
};

#if WITH_EDITORONLY_DATA
#include "Algo/BinarySearch.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "RHIDefinitions.h"
#include "ShaderCodeArchive.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ShaderLibraryInput.h"
#include "UObject/NameTypes.h"

/** Complete metadata and exact selected identities of one effective library or Stage view. */
struct FShaderLibraryMetadataState
{
	FSerializedShaderArchive Metadata;
	TArray<FShaderLibraryResourceDescriptor> SelectedResources;
	// Empty means every row is unknown; otherwise exactly one entry per selected resource, permuted with them.
	TArray<FShaderLibraryPlatformHash> PlatformHashes;

	FShaderLibraryPlatformHash GetPlatformHash(int32 Index) const
	{
		return PlatformHashes.IsEmpty() ? FShaderLibraryPlatformHash() : PlatformHashes[Index];
	}
};

struct FShaderLibraryStageMetadata
{
	// Logical archive filename used for staging selection/rules; no bytecode file exists in Zen mode.
	FString Name;
	FName FormatName;
	FString Destination;
	int32 ChunkId = INDEX_NONE;
	FShaderLibraryMetadataState State;
	/** The packages of the chunk the Stage was made for. Cook state only: not published, and empty for the Stage without a chunk. */
	TSet<FName> Packages;
};

/** Adds Hashes to SortedTarget, which stays sorted and without duplicates. */
inline void AddShaderTypeHashes(TArray<uint64>& SortedTarget, TConstArrayView<uint64> Hashes)
{
	for (uint64 Hash : Hashes)
	{
		const int32 Index = Algo::LowerBound(SortedTarget, Hash);
		if (Index >= SortedTarget.Num() || SortedTarget[Index] != Hash)
		{
			SortedTarget.Insert(Hash, Index);
		}
	}
}

/** Known wins over unknown and, of two known hashes, the smaller: the result does not depend on the order of merges. */
inline void MergeShaderLibraryPlatformHash(FShaderLibraryPlatformHash& Target, const FShaderLibraryPlatformHash& Other)
{
	if (Other.IsKnown() && (!Target.IsKnown() || Other.Size < Target.Size
		|| (Other.Size == Target.Size && FMemory::Memcmp(Other.Bytes, Target.Bytes, Other.Size) < 0)))
	{
		Target = Other;
	}
}

/** What the package libraries of one format say about a shader, combined. */
struct FShaderLibraryCombinedShader
{
	/** The stored resource that ships: the one with the smallest raw hash among those described for the shader. */
	FShaderLibraryResourceDescriptor Selected;
	/** Of Selected. */
	FShaderLibraryPlatformHash PlatformHash;
	/** Shader type hashes, sorted: the union over every shader map that uses the shader. */
	TArray<uint64> Types;
	EShaderPipelineUsageFlags PipelineUsage = EShaderPipelineUsageFlags::None;
};

RENDERCORE_API void SortShaderLibraryMetadata(FShaderLibraryMetadataState& State, ShaderCodeArchive::ESaveToDiskSortOrder SortOrder);
RENDERCORE_API void SortAndFinalizeShaderLibraryMetadata(FShaderLibraryMetadataState& State, ShaderCodeArchive::ESaveToDiskSortOrder SortOrder);

/** Adds one use of one stored form of a shader to its combined record. */
RENDERCORE_API void CombineShaderUse(TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders,
	const FShaderLibraryResourceDescriptor& Descriptor, const FShaderLibraryPlatformHash& PlatformHash,
	EShaderPipelineUsageFlags PipelineUsage, TConstArrayView<uint64> Types);

/** Adds to InOutCombinedShaders what Pieces say about their shaders. */
RENDERCORE_API void CombineShaderLibraryPieces(TConstArrayView<const FShaderLibraryMetadataState*> Pieces,
	TMap<FShaderHash, FShaderLibraryCombinedShader>& InOutCombinedShaders);

/** Adds one shader map, with fresh entries, to a piece or Stage under construction; SlotShaders is in slot order. */
RENDERCORE_API bool AddShaderMapWithCombinedShaders(FShaderLibraryMetadataState& State, const FShaderHash& MapHash,
	TConstArrayView<FShaderHash> SlotShaders, const FShaderMapAssetPaths* AssociatedAssets,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FString& OutError);

/** Drops the platform hashes when none is known, then sorts by shader hash and finalizes. */
RENDERCORE_API void FinishCombinedShaderLibraryState(FShaderLibraryMetadataState& State);

/**
 * Builds a Stage from the pieces that package libraries publish under one Stage name; a piece holds the shader maps of
 * its own packages. Only the shader maps and asset associations of a piece are read; everything about a shader comes
 * from CombinedShaders. The result depends on the set of shader maps and on CombinedShaders, not on the order or split
 * of Pieces. Fails, leaving OutStage unspecified, when two pieces give one shader map different shaders or when a
 * shader is missing from CombinedShaders.
 */
RENDERCORE_API bool MergeShaderLibraryStagePieces(TConstArrayView<const FShaderLibraryMetadataState*> Pieces,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryMetadataState& OutStage, FString& OutError);

/**
 * Merges the pieces of one Stage, with its name, format, destination and chunk. Fails when Pieces is empty, when the
 * pieces disagree on any of those, or as MergeShaderLibraryStagePieces does.
 */
RENDERCORE_API bool MergeShaderLibraryStage(TConstArrayView<const FShaderLibraryStageMetadata*> Pieces,
	const TMap<FShaderHash, FShaderLibraryCombinedShader>& CombinedShaders, FShaderLibraryStageMetadata& OutStage, FString& OutError);
#endif
