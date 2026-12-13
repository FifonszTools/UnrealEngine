// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderCooker/VirtualTextureBuiltDataBuild.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "DerivedDataCache.h"
#include "DerivedDataRequestOwner.h"
#include "Memory/SharedBuffer.h"
#include "Misc/Compression.h"
#include "Misc/SecureHash.h"
#include "PixelFormat.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderAssetsLogs.h"
#include "VT/VirtualTextureBuiltData.h"

namespace UE::VirtualTexture
{

FTileOffsetDataBuilder::FTileOffsetDataBuilder(uint32 InWidthInTiles, uint32 InHeightInTiles)
	: Width(FMath::Max(InWidthInTiles, 1u))
	, Height(FMath::Max(InHeightInTiles, 1u))
{
	const uint32 SizePadded = FMath::RoundUpToPowerOfTwo(FMath::Max(Width, Height));
	MaxAddress = SizePadded * SizePadded;
	TileStates.Add(false, MaxAddress);
}

void FTileOffsetDataBuilder::Finalize(FVirtualTextureTileOffsetData& OutData)
{
	OutData.Width = Width;
	OutData.Height = Height;
	OutData.MaxAddress = MaxAddress;
	OutData.Addresses.Reset();
	OutData.Offsets.Reset();

	uint32 Offset = 0;
	uint32 StartAddress = 0;
	bool bCurrentState = TileStates[0];

	OutData.Addresses.Add(StartAddress);
	OutData.Offsets.Add(bCurrentState ? Offset : ~0u);

	for (uint32 Address = 1; Address < MaxAddress; ++Address)
	{
		const bool bState = TileStates[Address];
		if (bState != bCurrentState)
		{
			Offset += bCurrentState ? Address - StartAddress : 0;

			StartAddress = Address;
			bCurrentState = bState;

			OutData.Addresses.Add(StartAddress);
			OutData.Offsets.Add(bCurrentState ? Offset : ~0u);
		}
	}

	// The texture build keeps the builder alive while it compresses the mip's chunk, so drop the scratch bits now.
	TileStates.Empty();
}

namespace Private
{

struct FBulkDataLockedScope
{
	~FBulkDataLockedScope()
	{
		if (BulkData)
		{
			BulkData->Unlock();
		}
	}

	const FByteBulkData* BulkData = nullptr;
};

} // namespace Private

bool ValidateBuiltData(const FVirtualTextureBuiltData& Data, FStringView DDCDebugContext, bool bValidateCompression)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UE::VirtualTexture::ValidateBuiltData);

	const uint32 TilePixelSize = Data.GetPhysicalTileSize();
	TArray<uint8> UncompressedResult;
	FSharedBuffer ChunkDataDDC;

	const FString TextureName(DDCDebugContext);

	bool bResult = true;
	for (int32 ChunkIndex = 0; bResult && ChunkIndex < Data.Chunks.Num(); ++ChunkIndex)
	{
		const FVirtualTextureDataChunk& Chunk = Data.Chunks[ChunkIndex];
		Private::FBulkDataLockedScope BulkDataLockedScope;

		const void* ChunkData = nullptr;
		int64 ChunkDataSize = 0;
		if (Chunk.BulkData.GetBulkDataSize() > 0)
		{
			ChunkDataSize = Chunk.BulkData.GetBulkDataSize();
			ChunkData = Chunk.BulkData.LockReadOnly();
			BulkDataLockedScope.BulkData = &Chunk.BulkData;
		}
		else
		{
			ChunkDataDDC.Reset();
			using namespace UE::DerivedData;
			FRequestOwner BlockingOwner(EPriority::Blocking);
			GetCache().GetValue({{{DDCDebugContext}, ConvertLegacyCacheKey(Chunk.DerivedDataKey)}}, BlockingOwner, [&ChunkDataDDC](FCacheGetValueResponse&& Response)
			{
				ChunkDataDDC = Response.Value.GetData().Decompress();
			});
			BlockingOwner.Wait();

			if (ChunkDataDDC.IsNull())
			{
				UE_LOGF(LogTexture, Log, "Virtual Texture %ls failed to retrieve DDC data (%ls) for chunk %d", *TextureName, *Chunk.DerivedDataKey, ChunkIndex);
				bResult = false;
				break;
			}

			ChunkData = ChunkDataDDC.GetData();
			ChunkDataSize = ChunkDataDDC.GetSize();
		}

		if (!ChunkData || ChunkDataSize < sizeof(FVirtualTextureChunkHeader))
		{
			UE_LOGF(LogTexture, Error, "Virtual Texture %ls has invalid size %lld for chunk %d", *TextureName, ChunkDataSize, ChunkIndex);
			bResult = false;
			break;
		}

		FSHAHash Hash;
		FSHA1::HashBuffer(ChunkData, ChunkDataSize, Hash.Hash);
		if (Hash != Chunk.BulkDataHash)
		{
			UE_LOGF(LogTexture, Error, "Virtual Texture %ls has invalid hash for chunk %d", *TextureName, ChunkIndex);
			bResult = false;
			break;
		}

		if (bValidateCompression && Data.IsLegacyData())
		{
			uint32 TileIndex = Data.TileIndexPerChunk[ChunkIndex];
			while (bResult && TileIndex < Data.TileIndexPerChunk[ChunkIndex + 1])
			{
				for (uint32 LayerIndex = 0u; LayerIndex < Data.GetNumLayers(); ++LayerIndex)
				{
					const EVirtualTextureCodec VTCodec = Chunk.CodecType[LayerIndex];
					const EPixelFormat LayerFormat = Data.LayerTypes[LayerIndex];
					const uint32 TileWidthInBlocks = FMath::DivideAndRoundUp(TilePixelSize, (uint32)GPixelFormats[LayerFormat].BlockSizeX);
					const uint32 TileHeightInBlocks = FMath::DivideAndRoundUp(TilePixelSize, (uint32)GPixelFormats[LayerFormat].BlockSizeY);
					const uint32 PackedStride = TileWidthInBlocks * GPixelFormats[LayerFormat].BlockBytes;
					const size_t PackedOutputSize = PackedStride * TileHeightInBlocks;

					if (VTCodec == EVirtualTextureCodec::ZippedGPU_DEPRECATED)
					{
						const uint32 TileOffset = Data.GetTileOffset_Legacy(ChunkIndex, TileIndex);
						const uint32 NextTileOffset = Data.GetTileOffset_Legacy(ChunkIndex, TileIndex + 1);
						check(NextTileOffset >= TileOffset);
						if (NextTileOffset > TileOffset)
						{
							const uint32 CompressedTileSize = NextTileOffset - TileOffset;

							UncompressedResult.SetNumUninitialized(PackedOutputSize, EAllowShrinking::No);
							const bool bUncompressResult = FCompression::UncompressMemory(NAME_Zlib, UncompressedResult.GetData(), PackedOutputSize, static_cast<const uint8*>(ChunkData) + TileOffset, CompressedTileSize);
							if (!bUncompressResult)
							{
								UE_LOGF(LogTexture, Error, "Virtual Texture %ls failed to validate compression for chunk %d", *TextureName, ChunkIndex);
								bResult = false;
								break;
							}
						}
					}
					++TileIndex;
				}
			}
		}
	}

	return bResult;
}

} // namespace UE::VirtualTexture

#endif // WITH_EDITOR
