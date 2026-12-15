// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The RHI pages of the font cache: atlas and non-atlased font textures, and the factory that makes them.
// Renderers share these. Slate's renderer wraps them to hand them to Slate as shader resources; others read
// GetEngineTexture().

#pragma once

#include "CoreMinimal.h"
#include "Fonts/FontTypes.h"
#include "PixelFormat.h"
#include "RHIDefinitions.h"
#include "Textures/TextureResource.h"

#include <atomic>

#define UE_API RENDERASSETS_API

class FRHICommandListImmediate;

/**
 * RHI texture resource for font atlases and non-atlased font textures.
 * Note: the texture contents are not preserved by this resource across ReleaseRHI/InitRHI.
 */
class FFontAtlasTextureResource : public FTextureResource
{
public:
	UE_API FFontAtlasTextureResource(uint32 InWidth, uint32 InHeight, EFontAtlasContentType InContentType);

	/** FTextureResource interface */
	virtual uint32 GetSizeX() const override { return Width; }
	virtual uint32 GetSizeY() const override { return Height; }
	virtual FString GetFriendlyName() const override { return DebugName; }

	/** FRenderResource interface */
	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	UE_API virtual void ReleaseRHI() override;

	/** Returns texture content type */
	EFontAtlasContentType GetContentType() const { return ContentType; }

	/** The pixel format a page of this content type is created with */
	static UE_API EPixelFormat GetPixelFormat(EFontAtlasContentType InContentType);

	/** The creation flags a page of this content type is created with */
	static UE_API ETextureCreateFlags GetCreateFlags(EFontAtlasContentType InContentType);

	/**
	 * Copies pixels into a region of the initialized texture, on the rendering thread, and keeps the texels outside it.
	 * The RHI copies the data before this returns. The texture is in SRVMask before and after.
	 *
	 * @param Region		The texels to write
	 * @param RegionData	The region's top-left pixel
	 * @param SourcePitch	Bytes between the starts of two rows of RegionData
	 */
	UE_API virtual void UploadRegion(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch);

	/** UploadRegion without the hook, for textures that are not atlas pages */
	UE_API void UploadRegionDirect(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch);

protected:
	/** For a renderer that wraps the page: names the RHI texture after the wrapper */
	UE_API FFontAtlasTextureResource(uint32 InWidth, uint32 InHeight, EFontAtlasContentType InContentType, const TCHAR* InDebugName);

private:
	/** Width of this texture */
	uint32 Width;
	/** Height of this texture */
	uint32 Height;
	/** Type of content */
	EFontAtlasContentType ContentType;
	/** Name of the RHI texture */
	const TCHAR* DebugName;
};

/**
 * Representation of a texture for fonts in which characters are packed tightly based on their bounding rectangle
 */
class FFontAtlasRHI : public FFontAtlas
{
public:
	UE_API FFontAtlasRHI(uint32 Width, uint32 Height, EFontAtlasContentType InContentType, ETextureAtlasPaddingStyle InPaddingStyle);
	UE_API virtual ~FFontAtlasRHI();

	/**
	 * FFontAtlas interface
	 */
	virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
	virtual FTextureResource* GetEngineTexture() override { return FontTexture.Get(); }
	UE_API virtual void ConditionalUpdateTexture() override;
	UE_API virtual void ReleaseResources() override;

protected:
	/** For a renderer that wraps the page in its own resource type */
	UE_API FFontAtlasRHI(uint32 Width, uint32 Height, EFontAtlasContentType InContentType, ETextureAtlasPaddingStyle InPaddingStyle, TUniquePtr<FFontAtlasTextureResource> InFontTexture);

	FFontAtlasTextureResource* GetFontTexture() const { return FontTexture.Get(); }

private:
	/** Commands use it, never this object. The destructor retires it: it is released and deleted once the RHI thread has passed the commands queued before */
	TUniquePtr<FFontAtlasTextureResource> FontTexture;

	/** Set by ReleaseResources, which may run on a thread that does not own the atlas; the next upload is the whole atlas */
	std::atomic<bool> bResourceReleased = false;
};

/**
 * A RHI non-atlased font texture resource
 */
class FFontTextureRHI : public IFontTexture
{
public:
	UE_API FFontTextureRHI(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData);
	UE_API virtual ~FFontTextureRHI();

	/**
	 * IFontTexture interface
	 */
	virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
	virtual FTextureResource* GetEngineTexture() override { return FontTexture.Get(); }
	virtual EFontAtlasContentType GetContentType() const override { return FontTexture->GetContentType(); }
	virtual void ReleaseRenderingResources() override
	{
		ReleaseResources();
	}
	UE_API virtual void GetAtlasDataCopy(TArray<uint8>& OutData) const override;

	UE_API void ReleaseResources();

protected:
	/** For a renderer that wraps the texture in its own resource type */
	UE_API FFontTextureRHI(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData, TUniquePtr<FFontAtlasTextureResource> InFontTexture);

	FFontAtlasTextureResource* GetFontTexture() const { return FontTexture.Get(); }

private:
	void InitTexture(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData);

	/** Commands use it, never this object. The destructor retires it: it is released and deleted once the RHI thread has passed the commands queued before */
	TUniquePtr<FFontAtlasTextureResource> FontTexture;
};

/** The size of a font atlas page, per content type */
struct FFontAtlasSizes
{
	int32 Grayscale = 1024;
	int32 Color = 512;
	int32 Sdf = 512;
};

/**
 * Makes RHI font atlas pages of fixed sizes, and non-atlased textures where allowed
 */
class FFontAtlasRHIFactory : public IFontAtlasFactory
{
public:
	/** Each size is clamped to [MinAtlasSize, MaxAtlasSize] */
	UE_API FFontAtlasRHIFactory(const FFontAtlasSizes& InSizes, bool bInAllowNonAtlasedTextures);
	UE_API virtual ~FFontAtlasRHIFactory();

	static constexpr int32 MinAtlasSize = 128;
	static constexpr int32 MaxAtlasSize = 2048;

	/** IFontAtlasFactory interface */
	UE_API virtual FIntPoint GetAtlasSize(EFontAtlasContentType InContentType) const override;
	UE_API virtual TSharedRef<FFontAtlas> CreateFontAtlas(EFontAtlasContentType InContentType) const override;
	UE_API virtual TSharedPtr<IFontTexture> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const override;

	/**
	 * Whether a glyph too large for the atlas gets its own texture: only where allowed, and no larger than 4x the
	 * atlas size or the platform limit
	 */
	UE_API bool CanCreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType) const;

private:
	FFontAtlasSizes Sizes;
	bool bAllowNonAtlasedTextures;
};

#undef UE_API
