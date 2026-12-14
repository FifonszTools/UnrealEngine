// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Fonts/FontAtlasRHI.h"
#include "RHIGlobals.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests
{

// Each content type gets its own page size, clamped to what the font cache supports.
// Catches a page size taken from the wrong content type, or a size the RHI cannot create.
TEST_CASE("RenderAssets::FontAtlasRHI::AtlasSizes", "[RenderAssets][Font]")
{
	SECTION("Sizes per content type")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes{ 1024, 512, 256 }, false);
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Alpha) == FIntPoint(1024, 1024));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Color) == FIntPoint(512, 512));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Msdf) == FIntPoint(256, 256));
	}

	SECTION("Sizes are clamped")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes{ 64, 4096, 0 }, false);
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Alpha) == FIntPoint(FFontAtlasRHIFactory::MinAtlasSize, FFontAtlasRHIFactory::MinAtlasSize));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Color) == FIntPoint(FFontAtlasRHIFactory::MaxAtlasSize, FFontAtlasRHIFactory::MaxAtlasSize));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Msdf) == FIntPoint(FFontAtlasRHIFactory::MinAtlasSize, FFontAtlasRHIFactory::MinAtlasSize));
	}

	SECTION("Default sizes")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes(), false);
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Alpha) == FIntPoint(1024, 1024));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Color) == FIntPoint(512, 512));
		CHECK(Factory.GetAtlasSize(EFontAtlasContentType::Msdf) == FIntPoint(512, 512));
	}
}

// Grayscale pages are linear coverage, distance field pages are linear four channel data, and color pages are sRGB.
// Catches washed-out or too dark emoji, and distance fields read through an sRGB curve.
TEST_CASE("RenderAssets::FontAtlasRHI::PixelFormats", "[RenderAssets][Font]")
{
	CHECK(FFontAtlasTextureResource::GetPixelFormat(EFontAtlasContentType::Alpha) == PF_A8);
	CHECK(FFontAtlasTextureResource::GetPixelFormat(EFontAtlasContentType::Color) == PF_B8G8R8A8);
	CHECK(FFontAtlasTextureResource::GetPixelFormat(EFontAtlasContentType::Msdf) == PF_B8G8R8A8);

	CHECK(FFontAtlasTextureResource::GetCreateFlags(EFontAtlasContentType::Alpha) == ETextureCreateFlags::None);
	CHECK(FFontAtlasTextureResource::GetCreateFlags(EFontAtlasContentType::Color) == ETextureCreateFlags::SRGB);
	CHECK(FFontAtlasTextureResource::GetCreateFlags(EFontAtlasContentType::Msdf) == ETextureCreateFlags::None);

	// Each format holds as many bytes per pixel as the font cache writes for that content type
	for (const EFontAtlasContentType ContentType : { EFontAtlasContentType::Alpha, EFontAtlasContentType::Color, EFontAtlasContentType::Msdf })
	{
		CAPTURE(static_cast<int32>(ContentType));
		CHECK(GPixelFormats[FFontAtlasTextureResource::GetPixelFormat(ContentType)].BlockBytes == GetFontAtlasContentBytesPerPixel(ContentType));
	}
}

// A glyph too large for the atlas gets its own texture only where allowed, and only up to 4x the atlas size and the platform limit.
// Catches large glyphs no longer falling back to their own texture in the editor, or textures the RHI cannot create.
TEST_CASE("RenderAssets::FontAtlasRHI::NonAtlasedTextures", "[RenderAssets][Font]")
{
	const uint32 PlatformLimit = GetMax2DTextureDimension();
	REQUIRE(PlatformLimit >= 1024);

	SECTION("Not allowed")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes{ 256, 256, 256 }, false);
		CHECK(!Factory.CanCreateNonAtlasedTexture(300, 300, EFontAtlasContentType::Alpha));
		CHECK(!Factory.CreateNonAtlasedTexture(300, 300, EFontAtlasContentType::Alpha, TArray<uint8>()).IsValid());
	}

	SECTION("Allowed up to 4x the atlas size")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes{ 256, 256, 256 }, true);
		CHECK(Factory.CanCreateNonAtlasedTexture(1024, 1024, EFontAtlasContentType::Alpha));
		CHECK(Factory.CanCreateNonAtlasedTexture(300, 1024, EFontAtlasContentType::Color));
		CHECK(!Factory.CanCreateNonAtlasedTexture(1025, 300, EFontAtlasContentType::Alpha));
		CHECK(!Factory.CanCreateNonAtlasedTexture(300, 1025, EFontAtlasContentType::Msdf));
	}

	SECTION("Allowed up to the platform limit")
	{
		const FFontAtlasRHIFactory Factory(FFontAtlasSizes{ FFontAtlasRHIFactory::MaxAtlasSize, FFontAtlasRHIFactory::MaxAtlasSize, FFontAtlasRHIFactory::MaxAtlasSize }, true);
		const uint32 Limit = FMath::Min<uint32>(FFontAtlasRHIFactory::MaxAtlasSize * 4, PlatformLimit);
		CHECK(Factory.CanCreateNonAtlasedTexture(Limit, Limit, EFontAtlasContentType::Alpha));
		CHECK(!Factory.CanCreateNonAtlasedTexture(Limit + 1, Limit, EFontAtlasContentType::Alpha));
	}
}

}

#endif // WITH_LOW_LEVEL_TESTS
