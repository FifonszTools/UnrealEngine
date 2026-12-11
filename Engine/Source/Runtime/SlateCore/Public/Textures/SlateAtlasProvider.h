// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/SlateFontAliases.h"
#include "Layout/SlateRect.h"
#include "Textures/TextureAtlas.h"

class FSlateShaderResource;

// The atlas packer (FSlateTextureAtlas, FSlateFlushableAtlasCache) is in Textures/TextureAtlas.h and knows nothing about Slate's
// renderers. This header has the atlas types that the Slate renderers and the atlas visualizer use.

/** Describes an occupied slot in an atlas page, for the atlas visualizer */
struct FAtlasSlotInfo
{
	FAtlasSlotInfo()
		: AtlasSlotRect()
		, TextureName(NAME_None)
	{}

	bool operator!= (const FAtlasSlotInfo& Other) const
	{
		return AtlasSlotRect != Other.AtlasSlotRect || TextureName != Other.TextureName;
	}

	FSlateRect AtlasSlotRect;
	FName TextureName;
};

/** A factory capable of generating a texture atlas or shader resource for textures too big to be in an atlas */
class ISlateTextureAtlasFactory
{
public:
	virtual ~ISlateTextureAtlasFactory() = default;
	virtual TUniquePtr<FSlateTextureAtlas> CreateTextureAtlas(int32 AtlasSize, int32 AtlasStride, ESlateTextureAtlasPaddingStyle PaddingStyle, bool bUpdatesAfterInitialization) const = 0;

	virtual TUniquePtr<FSlateShaderResource> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData) const = 0;

	virtual void ReleaseTextureAtlases(const TArray<TUniquePtr<FSlateTextureAtlas>>& InTextureAtlases, const TArray<TUniquePtr<FSlateShaderResource>>& InNonAtlasedTextures, const bool bWaitForRelease) const = 0;
};

/**
 * Interface to allow the Slate atlas visualizer to query atlas page information for an atlas provider
 */
class ISlateAtlasProvider
{
public:
	/** Virtual destructor */
	virtual ~ISlateAtlasProvider() = default;

	/** Get the number of atlas pages this atlas provider has available when calling GetAtlasPageResource */
	virtual int32 GetNumAtlasPages() const = 0;

	/** Get the page resource for the given index (verify with GetNumAtlasPages) */
	virtual FSlateShaderResource* GetAtlasPageResource(const int32 InIndex) const = 0;

	/** Does the page resources for the given index only contain alpha information? This affects how the atlas visualizer will sample them (verify with GetNumAtlasPages) */
	virtual bool IsAtlasPageResourceAlphaOnly(const int32 InIndex) const = 0;

#if WITH_ATLAS_DEBUGGING
	/** Finds a currently occupied slot at a position specified in atlas coordinates where 0,0 is the top left and the size of the atlas is bottom right */
	virtual FAtlasSlotInfo GetAtlasSlotInfoAtPosition(FIntPoint InPosition, int32 AtlasIndex) const = 0;
#endif
};
