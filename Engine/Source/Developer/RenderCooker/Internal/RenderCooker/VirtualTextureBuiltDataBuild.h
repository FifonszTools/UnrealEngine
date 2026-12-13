// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/BitArray.h"
#include "Containers/StringView.h"
#include "HAL/Platform.h"

struct FVirtualTextureBuiltData;
struct FVirtualTextureTileOffsetData;

#define UE_API RENDERCOOKER_API

namespace UE::VirtualTexture
{

/**
 * Builds the block table of one mip's FVirtualTextureTileOffsetData.
 * Construct it with the mip size in tiles, mark every tile that has data with AddTile, then call Finalize once.
 * All tiles start empty.
 */
class FTileOffsetDataBuilder
{
public:
	UE_API FTileOffsetDataBuilder(uint32 InWidthInTiles, uint32 InHeightInTiles);

	/** Marks the tile at a Morton address inside the mip as non-empty. */
	void AddTile(uint32 InAddress)
	{
		TileStates[InAddress] = true;
	}

	/**
	 * Writes the size and the contiguous empty and non-empty blocks to OutData, replacing its contents.
	 * Frees the tile states, so the builder can't take more tiles or be finalized again afterwards.
	 */
	UE_API void Finalize(FVirtualTextureTileOffsetData& OutData);

private:
	uint32 Width;
	uint32 Height;
	/** Morton addresses run from 0 to MaxAddress - 1 over the power-of-two square that holds the mip. */
	uint32 MaxAddress;
	TBitArray<> TileStates;
};

/**
 * Checks that every chunk of built VT data is present and matches its stored hash.
 * A chunk with no bulk data is read from the derived data cache by its key.
 * With bValidateCompression, also decompresses every zlib tile of legacy data, which is slow.
 * DDCDebugContext names the texture in the log and in the cache request.
 */
UE_API bool ValidateBuiltData(const FVirtualTextureBuiltData& Data, FStringView DDCDebugContext, bool bValidateCompression);

} // namespace UE::VirtualTexture

#undef UE_API
