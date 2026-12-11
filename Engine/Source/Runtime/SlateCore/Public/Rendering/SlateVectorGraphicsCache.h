// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AutoRTFM/Defines.h"
#include "Fonts/SlateFontAliases.h"
#include "Styling/SlateBrush.h"
#include "Textures/TextureAtlas.h"
#include "Types/SlateVector2.h"

#define UE_API SLATECORE_API

class ISlateTextureAtlasFactory;

//typedef TFunctionRef<TUniquePtr<FSlateTextureAtlas> (int32 AtlasSize, int32 AtlasStride, ESlateTextureAtlasPaddingStyle PaddingStyle)> FCreateAtlasFunction;

class FSlateVectorGraphicsCache : public FSlateFlushableAtlasCache
{
public:
	UE_API FSlateVectorGraphicsCache(TSharedPtr<ISlateTextureAtlasFactory> InAtlasFactory);

	UE_API FSlateShaderResourceProxy* GetShaderResource(const FSlateBrush& Brush, FVector2f LocalSize, float DrawScale);

	UE_API void UpdateCache();
	UE_API void ConditionalFlushCache();

	UE_API void ReleaseResources(bool bWaitForRelease = false);
	UE_API void DeleteResources();

	/**
	 * Open, like the font cache's: a request only sets a flag that the next flush reads, and an abort that keeps the
	 * request costs one flush at most.
	 */
	AUTORTFM_OPEN virtual void RequestFlushCache(const FString& Reason) override;


	int32 GetNumAtlasPages() const { return Atlases.Num(); }
	FSlateShaderResource* GetAtlasPageResource(const int32 InIndex) const { return Atlases[InIndex]->GetAtlasTexture(); }
	bool IsAtlasPageResourceAlphaOnly(const int32 InIndex) const { return false; }
	const FSlateTextureAtlas* GetAtlas(const int32 InIndex) const { return Atlases[InIndex].Get(); }

#if WITH_ATLAS_DEBUGGING
	FName GetAtlasDebugData(const FAtlasedTextureSlot* InSlot) const { return AtlasDebugData.FindRef(InSlot);  }
#endif

private:
	void FlushCache();

private:
	struct FVectorCacheKey
	{
		FName BrushName;
		FIntPoint PixelSize;

		FVectorCacheKey(FName InBrushName, FVector2f LocalSize, float DrawScale)
			: BrushName(InBrushName)
			, PixelSize((LocalSize*DrawScale).IntPoint())
		{
			KeyHash = HashCombine(GetTypeHash(BrushName), GetTypeHash(PixelSize));
		}

		bool operator==(const FVectorCacheKey& Other) const
		{
			return BrushName == Other.BrushName
				&& PixelSize == Other.PixelSize;
		}

		friend inline uint32 GetTypeHash(const FVectorCacheKey& Key)
		{
			return Key.KeyHash;
		}

	private:
		uint32 KeyHash;
	};

	struct FRasterRequest
	{
		FVectorCacheKey Key;
		TArray<uint8> PixelData;

		FRasterRequest(FName InBrushName, FVector2f InLocalSize, float InDrawScale)
			: Key(InBrushName, InLocalSize, InDrawScale)
		{}
	};

#if WITH_ATLAS_DEBUGGING
	TMap<const FAtlasedTextureSlot*, FName> AtlasDebugData;
#endif
	TMap<FVectorCacheKey, TUniquePtr<FSlateShaderResourceProxy>> ResourceMap;
	TArray<TUniquePtr<FSlateTextureAtlas>> Atlases;
	TArray<TUniquePtr<FSlateShaderResource>> NonAtlasedTextures;
	TSharedPtr<ISlateTextureAtlasFactory> AtlasFactory;

	TArray<FRasterRequest> PendingRequests;

	bool bFlushRequested;
};

#undef UE_API
