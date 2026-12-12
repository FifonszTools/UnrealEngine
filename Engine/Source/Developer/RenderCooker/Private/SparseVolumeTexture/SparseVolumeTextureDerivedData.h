// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Engine/TextureDefines.h"
#include "SparseVolumeTexture/SparseVolumeTextureData.h"

namespace UE
{
namespace SVT
{

struct FTextureDataAddressingInfo
{
	FIntVector3 VolumeResolution;
	TextureAddress AddressX;
	TextureAddress AddressY;
	TextureAddress AddressZ;
};

// Represents mip mapped SparseVolumeTexture data ready for compression/serializing. The data is stored as a set of arrays for the page table and a set of arrays for the tile data.
// The page table arrays are essentially struct-of-arrays and store only those elements of the dense page page table which actually point to a tile (non-zero). Each stored page
// consists of a coordinate in the 3D page table, an index to the tile it points to and another index to the parent page, which is the corresponding page in the next higher mip level.
// Deduplicated tiles (of voxels) for all mip levels are stored in a single set of arrays as raw bytes.
struct FDerivedTextureData
{
	// Pages are ordered by mip level. This struct represents the range of pages for a given mip level.
	struct FMipPageRange
	{
		uint32 PageOffset;
		uint32 PageCount;
	};

	FHeader Header = {};
	uint32 NumPhysicalTiles;				// Number of tiles stored in PhysicalTileDataA/PhysicalTileDataB.
	TArray<FMipPageRange> MipPageRanges;	// Page range for each mip level. Indexed by mip level.
	TArray<uint32> PageTableCoords;			// 11|11|10 packed coords of the page within the logical dense 3D page table.
	TArray<uint32> PageTableTileIndices;	// Index of tile in PhysicalTileDataA/PhysicalTileDataB pointed to by this page.
	TArray<uint32> PageTableParentIndices;	// Index of parent page in the next higher mip level.
	TArray64<uint8> PhysicalTileDataA;
	TArray64<uint8> PhysicalTileDataB;

	void Reset();
	void Build(const FTextureData& MippedTextureData);
};

// Stores a single 1x1x1 mip level whose page table points to the (zero-valued) null tile.
void CreateDefaultTextureData(FTextureData& OutTextureData);

// Builds the mip chain of TextureData and the derived data from it. With bMoveMip0FromSource, mip 0 of TextureData is moved out instead of copied.
bool BuildDerivedTextureData(FTextureData& TextureData, const FTextureDataAddressingInfo& AddressingInfo, int32 NumMipLevelsGlobal, bool bMoveMip0FromSource, FDerivedTextureData& OutDerivedData);

}
}

FArchive& operator<<(FArchive& Ar, UE::SVT::FTextureData& TextureData);
