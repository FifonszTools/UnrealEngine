// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_LOW_LEVEL_TESTS

#include "Fonts/FontTypes.h"
#include "Templates/SharedPointer.h"

namespace UE::FontCore::Tests
{

/** A font atlas that keeps its pixels on the CPU and never reaches a renderer. */
class FCpuFontAtlas : public FFontAtlas
{
public:
	using FFontAtlas::FFontAtlas;

	virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
	virtual FTextureResource* GetEngineTexture() override { return nullptr; }
	virtual void ConditionalUpdateTexture() override {}
	virtual void ReleaseResources() override {}
};

class FCpuFontAtlasFactory : public IFontAtlasFactory
{
public:
	explicit FCpuFontAtlasFactory(uint32 InAtlasSize = 512)
		: AtlasSize(InAtlasSize)
	{
	}

	virtual FIntPoint GetAtlasSize(EFontAtlasContentType InContentType) const override
	{
		return FIntPoint(AtlasSize, AtlasSize);
	}

	virtual TSharedRef<FFontAtlas> CreateFontAtlas(EFontAtlasContentType InContentType) const override
	{
		TSharedRef<FCpuFontAtlas> Atlas = MakeShared<FCpuFontAtlas>(AtlasSize, AtlasSize, InContentType, ETextureAtlasPaddingStyle::DilateBorder);
		CreatedAtlases.Add(Atlas);
		return Atlas;
	}

	virtual TSharedPtr<IFontTexture> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const override
	{
		return nullptr;
	}

	/** Whether any page this factory created and the cache still holds has a pixel set */
	bool HasInk() const
	{
		TArray<uint8> Pixels;
		for (const TWeakPtr<FCpuFontAtlas>& WeakAtlas : CreatedAtlases)
		{
			if (TSharedPtr<FCpuFontAtlas> Atlas = WeakAtlas.Pin())
			{
				Atlas->GetAtlasDataCopy(Pixels);
				if (Pixels.ContainsByPredicate([](uint8 Value) { return Value != 0; }))
				{
					return true;
				}
			}
		}
		return false;
	}

	mutable TArray<TWeakPtr<FCpuFontAtlas>> CreatedAtlases;

private:
	uint32 AtlasSize;
};

}

#endif // WITH_LOW_LEVEL_TESTS
