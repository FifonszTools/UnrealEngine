// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#define UE_API RENDERASSETS_API

#if WITH_EDITOR

class UStreamableSparseVolumeTexture;
class USparseVolumeTextureFrame;
namespace UE::Serialization { class FEditorBulkData; }

namespace UE
{
namespace SVT
{

struct FTextureData;

/** Builds the derived data of SparseVolumeTexture frames from their source data. RenderCooker implements it and registers it with SetSparseVolumeTextureBuildHost. */
class ISparseVolumeTextureBuildHost
{
public:
	/** Stores UncookedFrame in SourceData, the source data of a frame. */
	virtual void WriteSourceData(UE::Serialization::FEditorBulkData& SourceData, FTextureData& UncookedFrame) = 0;
	/** Fills TextureData with a single 1x1x1 mip whose page table points to the null tile. */
	virtual void CreateDefaultTextureData(FTextureData& TextureData) = 0;
	/** Gets the derived data of every frame of Texture from the DDC, or builds it, and adds Texture to the streaming manager again. */
	virtual void RecacheFrames(UStreamableSparseVolumeTexture& Texture) = 0;
	/** Fills the streamed data of Frame from the DDC, for saving it in a cooked package. Returns false while that is still in progress. */
	virtual bool IsCachedCookedPlatformDataLoaded(USparseVolumeTextureFrame& Frame) = 0;
	/** Drops the streamed data of Frame from memory if the DDC holds it. */
	virtual void ClearCachedCookedPlatformData(USparseVolumeTextureFrame& Frame) = 0;

protected:
	~ISparseVolumeTextureBuildHost() = default;
};

UE_API void SetSparseVolumeTextureBuildHost(ISparseVolumeTextureBuildHost* Host);

}
}

#endif // WITH_EDITOR

#undef UE_API
