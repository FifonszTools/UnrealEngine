// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "SparseVolumeTexture/SparseVolumeTextureData.h"

#define UE_API RENDERCOOKER_API

namespace UE
{
namespace SVT
{

struct FTextureDataCreateInfo
{
	FIntVector3 VirtualVolumeAABBMin = FIntVector3(INT32_MAX, INT32_MAX, INT32_MAX);
	FIntVector3 VirtualVolumeAABBMax = FIntVector3(INT32_MIN, INT32_MIN, INT32_MIN);
	TStaticArray<EPixelFormat, 2> AttributesFormats = TStaticArray<EPixelFormat, 2>(InPlace, PF_Unknown); // See UE::SVT::IsSupportedFormat(EPixelFormat Format) for list of supported formats
	TStaticArray<FVector4f, 2> FallbackValues = TStaticArray<FVector4f, 2>(InPlace, FVector4f(0.0f, 0.0f, 0.0f, 0.0f));
};

class ITextureDataProvider
{
public:
	virtual FTextureDataCreateInfo GetCreateInfo() const = 0;
	virtual void IteratePhysicalSource(TFunctionRef<void(const FIntVector3& Coord, int32 AttributesIdx, int32 ComponentIdx, float VoxelValue)> OnVisit) const = 0;
	virtual ~ITextureDataProvider() = default;
};

/** Fills OutTextureData with the voxels DataProvider visits. Returns false if the volume it describes is not supported. */
UE_API bool CreateTextureData(FTextureData& OutTextureData, const ITextureDataProvider& DataProvider);

/** Fills OutTextureData from dense voxel arrays covering the volume CreateInfo describes. Returns false if that volume is not supported. */
UE_API bool CreateTextureDataFromDense(FTextureData& OutTextureData, const FTextureDataCreateInfo& CreateInfo, const TArrayView64<uint8>& VoxelDataA, const TArrayView64<uint8>& VoxelDataB);

}
}

#undef UE_API
