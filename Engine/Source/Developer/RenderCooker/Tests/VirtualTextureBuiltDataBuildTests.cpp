// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Builds the tile lookup of sparse virtual texture mips and validates built VT chunks, in a process without Engine.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Math/UnrealMathUtility.h"
#include "Misc/Compression.h"
#include "Misc/SecureHash.h"
#include "RenderCooker/VirtualTextureBuiltDataBuild.h"
#include "TestHarness.h"
#include "VT/VirtualTextureBuiltData.h"

namespace UE::Cook::Tests
{

static void SetChunkBytes(FVirtualTextureDataChunk& Chunk, TConstArrayView<uint8> Bytes)
{
	Chunk.BulkData.Lock(LOCK_READ_WRITE);
	FMemory::Memcpy(Chunk.BulkData.Realloc(Bytes.Num()), Bytes.GetData(), Bytes.Num());
	Chunk.BulkData.Unlock();
	Chunk.SizeInBytes = Bytes.Num();
	FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Chunk.BulkDataHash.Hash);
}

TEST_CASE("RenderCooker::Virtual texture tile lookups map sparse tiles to packed offsets, and validation catches corrupt chunks", "[RenderCooker][Textures]")
{
	SECTION("A sparse mip packs its tiles in Morton order and leaves the gaps empty")
	{
		// 3x2 tiles in a 4x4 Morton square. Tiles 2 and 3 (x=0..1, y=1) are a hole, as in a UDIM layout.
		const uint32 WidthInTiles = 3;
		const uint32 HeightInTiles = 2;
		TArray<uint32> PresentAddresses;
		for (uint32 Address = 0; Address < 16; ++Address)
		{
			const uint32 X = FMath::ReverseMortonCode2(Address);
			const uint32 Y = FMath::ReverseMortonCode2(Address >> 1);
			const bool bInside = X < WidthInTiles && Y < HeightInTiles;
			const bool bInHole = Y == 1 && X < 2;
			if (bInside && !bInHole)
			{
				PresentAddresses.Add(Address);
			}
		}

		UE::VirtualTexture::FTileOffsetDataBuilder Builder(WidthInTiles, HeightInTiles);
		for (uint32 Address : PresentAddresses)
		{
			Builder.AddTile(Address);
		}

		FVirtualTextureTileOffsetData Data;
		Data.Addresses = { 99u };
		Builder.Finalize(Data);

		CHECK(Data.Width == WidthInTiles);
		CHECK(Data.Height == HeightInTiles);
		CHECK(Data.MaxAddress == 16u);
		REQUIRE(Data.Addresses.Num() == Data.Offsets.Num());
		CHECK(Data.Addresses[0] == 0u);

		uint32 PackedIndex = 0;
		for (uint32 Address = 0; Address < Data.MaxAddress; ++Address)
		{
			if (PresentAddresses.Contains(Address))
			{
				CHECK(Data.GetTileOffset(Address) == PackedIndex);
				++PackedIndex;
			}
			else
			{
				CHECK(Data.GetTileOffset(Address) == ~0u);
			}
		}

		// Contiguous runs collapse to one block each, so the table stays far smaller than one entry per tile.
		CHECK(Data.Addresses.Num() < int32(Data.MaxAddress));
	}

	SECTION("A zero-sized mip is treated as one empty tile")
	{
		UE::VirtualTexture::FTileOffsetDataBuilder Builder(0, 0);
		FVirtualTextureTileOffsetData Data;
		Builder.Finalize(Data);

		CHECK(Data.Width == 1u);
		CHECK(Data.Height == 1u);
		CHECK(Data.MaxAddress == 1u);
		CHECK(Data.GetTileOffset(0) == ~0u);
	}

	SECTION("Validation accepts chunks that match their hashes and rejects short or altered ones")
	{
		FVirtualTextureBuiltData Data;
		Data.NumLayers = 1;
		Data.NumMips = 1;
		Data.TileSize = 4;
		Data.LayerTypes[0] = PF_B8G8R8A8;

		TArray<uint8> Bytes;
		Bytes.SetNumZeroed(sizeof(FVirtualTextureChunkHeader) + 64);
		for (int32 Index = sizeof(FVirtualTextureChunkHeader); Index < Bytes.Num(); ++Index)
		{
			Bytes[Index] = uint8(Index * 7);
		}
		SetChunkBytes(Data.Chunks.AddDefaulted_GetRef(), Bytes);

		CHECK(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("GoodChunk"), true));

		Data.Chunks[0].BulkDataHash.Hash[0] ^= 0xFF;
		CHECK_FALSE(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("WrongHash"), false));

		const uint8 TooShort[] = { 1, 2 };
		SetChunkBytes(Data.Chunks[0], TooShort);
		CHECK_FALSE(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("ShortChunk"), false));
	}

	SECTION("Validating compression decompresses every zlib tile of legacy data")
	{
		FVirtualTextureBuiltData Data;
		Data.NumLayers = 1;
		Data.NumMips = 1;
		Data.TileSize = 4;
		Data.LayerTypes[0] = PF_B8G8R8A8;
		Data.TileIndexPerChunk = { 0u, 1u };
		Data.TileOffsetInChunk = { uint32(sizeof(FVirtualTextureChunkHeader)) };
		REQUIRE(Data.IsLegacyData());

		// One 4x4 BGRA8 tile is 64 bytes once decompressed.
		TArray<uint8> Tile;
		Tile.SetNumUninitialized(64);
		for (int32 Index = 0; Index < Tile.Num(); ++Index)
		{
			Tile[Index] = uint8(Index);
		}
		int32 CompressedSize = FCompression::CompressMemoryBound(NAME_Zlib, Tile.Num());
		TArray<uint8> Compressed;
		Compressed.SetNumUninitialized(CompressedSize);
		REQUIRE(FCompression::CompressMemory(NAME_Zlib, Compressed.GetData(), CompressedSize, Tile.GetData(), Tile.Num()));
		Compressed.SetNum(CompressedSize);

		TArray<uint8> Bytes;
		Bytes.SetNumZeroed(sizeof(FVirtualTextureChunkHeader));
		Bytes.Append(Compressed);

		FVirtualTextureDataChunk& Chunk = Data.Chunks.AddDefaulted_GetRef();
		Chunk.CodecType[0] = EVirtualTextureCodec::ZippedGPU_DEPRECATED;
		SetChunkBytes(Chunk, Bytes);
		CHECK(Data.GetTileOffset_Legacy(0, 1) == uint32(Bytes.Num()));
		CHECK(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("GoodZlib"), true));

		// Garbage in place of the zlib stream still matches the hash, so only the compression check can catch it.
		for (int32 Index = sizeof(FVirtualTextureChunkHeader); Index < Bytes.Num(); ++Index)
		{
			Bytes[Index] = 0xA5;
		}
		SetChunkBytes(Chunk, Bytes);
		CHECK(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("CorruptZlibUnchecked"), false));
		CHECK_FALSE(UE::VirtualTexture::ValidateBuiltData(Data, TEXT("CorruptZlib"), true));
	}
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
