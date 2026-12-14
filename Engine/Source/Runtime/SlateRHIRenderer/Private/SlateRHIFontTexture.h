// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Fonts/FontAtlasRHI.h"
#include "Fonts/SlateFontAliases.h"
#include "RHIResources.h"
#include "Textures/SlateShaderResource.h"

/**
 * The RHI font page as a Slate shader resource: the same texture, also bound to Slate's shader resource, with the
 * Slate texture memory stat.
 * Note: the texture contents are not preserved by this resource across ReleaseRHI/InitRHI.
 */
class FSlateFontTextureRHIResource : public TSlateTexture<FTextureRHIRef>, public FFontAtlasTextureResource
{
public:
	/** Constructor.  Initializes the texture
	 *
	 * @param InWidth The width of the texture
	 * @param InHeight The height of the texture
	 */
	FSlateFontTextureRHIResource(uint32 InWidth, uint32 InHeight, ESlateFontAtlasContentType InContentType);

	/** FSlateShaderResource interface */
	virtual uint32 GetWidth() const override { return GetSizeX(); }
	virtual uint32 GetHeight() const override { return GetSizeY(); }

	/** FRenderResource interface */
	virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	virtual void ReleaseRHI() override;

	/** FFontAtlasTextureResource interface */
	virtual void UploadRegion(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch) override;
};

/**
 * Representation of a texture for fonts in which characters are packed tightly based on their bounding rectangle
 */
class FSlateFontAtlasRHI : public FFontAtlasRHI
{
public:
	FSlateFontAtlasRHI(uint32 Width, uint32 Height, ESlateFontAtlasContentType InContentType, ESlateTextureAtlasPaddingStyle InPaddingStyle);

	/**
	 * FSlateFontAtlas interface
	 */
	virtual class FSlateShaderResource* GetSlateTexture() const override { return SlateTexture; }

private:
	/** The texture this atlas owns, as a Slate resource */
	FSlateFontTextureRHIResource* SlateTexture;
};

/**
 * A RHI non-atlased font texture resource
 */
class FSlateFontTextureRHI : public FFontTextureRHI
{
public:
	FSlateFontTextureRHI(const uint32 InWidth, const uint32 InHeight, ESlateFontAtlasContentType InContentType, const TArray<uint8>& InRawData);

	/**
	 * ISlateFontTexture interface
	 */
	virtual class FSlateShaderResource* GetSlateTexture() const override { return SlateTexture; }

private:
	/** The texture this one owns, as a Slate resource */
	FSlateFontTextureRHIResource* SlateTexture;
};

/**
 * The Slate RHI renderer's font pages: sizes from the SlateRenderer config, non-atlased textures in the editor only
 */
class FSlateRHIFontAtlasFactory : public FFontAtlasRHIFactory
{
public:
	FSlateRHIFontAtlasFactory();

	virtual TSharedRef<FSlateFontAtlas> CreateFontAtlas(ESlateFontAtlasContentType InContentType) const override;
	virtual TSharedPtr<ISlateFontTexture> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, ESlateFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const override;
};
