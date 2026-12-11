// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "Fonts/ShapedGlyphFaceData.h"
#include "SlateCoreTestHelpers.h"

// Tests for SlateCore rendering (Rendering/): SVG rasterizer, vector graphics cache and element batcher edge cases that used to crash or misbehave.

// RasterizeSVGFromFile computed the buffer size in int32 without bounds checks.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreSVGRasterizerInvalidSizeTest, "Slate.Core.Rendering.SVGRasterizer.InvalidSize", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCoreSVGRasterizerInvalidSizeTest::RunTest(const FString& Parameters)
{
#if !UE_SERVER
	using namespace UE::Slate::Test::CoreHelpers;

	FScopedTestSVGFile SVGFile;
	if (!SVGFile.Exists())
	{
		AddError(FString::Printf(TEXT("Unable to write the test SVG '%s'."), *SVGFile.Filename));
		return false;
	}

	AddExpectedMessagePlain(TEXT("is too large"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// A valid size still rasterizes.
	{
		const TArray<uint8> Pixels = FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(16, 16));
		TestEqual(TEXT("A 16x16 SVG produces 16*16*4 bytes"), Pixels.Num(), 16 * 16 * 4);
	}

	// Negative and empty sizes produce nothing.
	TestEqual(TEXT("Negative size produces an empty result"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(-10, -10)).Num(), 0);
	TestEqual(TEXT("Zero size produces an empty result"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(0, 16)).Num(), 0);

	// 32768*32769*4 = 2^32 + 2^17: wraps to 131072 in int32, so without the fix the buffer is 128 KiB while nanosvg writes 4 GiB.
	TestEqual(TEXT("A size whose byte count wraps in int32 produces an empty result"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(32768, 32769)).Num(), 0);

	// 30000*30000*4 overflows int32 to a negative count.
	TestEqual(TEXT("A size whose byte count overflows int32 produces an empty result"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(30000, 30000)).Num(), 0);
#endif
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreSVGRasterizerKeepAspectRatioTest, "Slate.Core.Rendering.SVGRasterizer.KeepAspectRatio", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCoreSVGRasterizerKeepAspectRatioTest::RunTest(const FString& Parameters)
{
#if !UE_SERVER
	using namespace UE::Slate::Test::CoreHelpers;

	FScopedTestSVGFile SVGFile(TEXT("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"16\" viewBox=\"0 0 32 16\"><rect x=\"0\" y=\"0\" width=\"32\" height=\"16\" fill=\"#ffffff\"/></svg>"));
	if (!SVGFile.Exists())
	{
		AddError(FString::Printf(TEXT("Unable to write the test SVG '%s'."), *SVGFile.Filename));
		return false;
	}

	FIntPoint PixelSize;
	const TArray<uint8> Pixels = FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, 64, PixelSize);
	TestTrue(TEXT("A 32x16 SVG with a longest side of 64 is rasterized at 64x32"), PixelSize == FIntPoint(64, 32));
	TestEqual(TEXT("A 64x32 rasterization produces 64*32*4 bytes"), Pixels.Num(), 64 * 32 * 4);
	if (Pixels.Num() == 64 * 32 * 4)
	{
		TestEqual(TEXT("The bottom right pixel is opaque"), Pixels.Last(), static_cast<uint8>(255));
	}

	TestEqual(TEXT("A zero size produces an empty result"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, 0, PixelSize).Num(), 0);
	TestTrue(TEXT("A failed rasterization reports a zero size"), PixelSize == FIntPoint::ZeroValue);

	// Scaled height 2.4: rounding down would clip the bottom strip.
	{
		FScopedTestSVGFile EdgeSVGFile(TEXT("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"5\" height=\"3\" viewBox=\"0 0 5 3\"><rect x=\"0\" y=\"2.75\" width=\"5\" height=\"0.25\" fill=\"#ffffff\"/></svg>"));
		const TArray<uint8> EdgePixels = FSlateSVGRasterizer::RasterizeSVGFromFile(EdgeSVGFile.Filename, 4, PixelSize);
		TestTrue(TEXT("A 5x3 SVG with a longest side of 4 is rasterized at 4x3"), PixelSize == FIntPoint(4, 3));
		if (TestEqual(TEXT("A 4x3 rasterization produces 4*3*4 bytes"), EdgePixels.Num(), 4 * 3 * 4))
		{
			bool bLastRowCovered = false;
			for (int32 X = 0; X < 4; ++X)
			{
				bLastRowCovered |= EdgePixels[(2 * 4 + X) * 4 + 3] > 0;
			}
			TestTrue(TEXT("Content at the bottom edge is not clipped by the rounded height"), bLastRowCovered);
		}
	}

	AddExpectedMessagePlain(TEXT("is too large"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestEqual(TEXT("The largest size is rejected instead of overflowing"), FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, MAX_int32, PixelSize).Num(), 0);
	TestTrue(TEXT("A rejected size reports a zero size"), PixelSize == FIntPoint::ZeroValue);
#endif
	return true;
}

// DeleteResources emptied ResourceMap but kept PendingRequests, so UpdateCache hit ResourceMap.FindChecked.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreVectorGraphicsCacheDeleteResourcesTest, "Slate.Core.Rendering.VectorGraphicsCache.DeleteResourcesWithPendingRequests", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCoreVectorGraphicsCacheDeleteResourcesTest::RunTest(const FString& Parameters)
{
#if !UE_SERVER
	using namespace UE::Slate::Test::CoreHelpers;

	FScopedTestSVGFile SVGFile;
	if (!SVGFile.Exists())
	{
		AddError(FString::Printf(TEXT("Unable to write the test SVG '%s'."), *SVGFile.Filename));
		return false;
	}

	// Sanity: the request would produce pixels, so UpdateCache would reach the ResourceMap lookup.
	if (FSlateSVGRasterizer::RasterizeSVGFromFile(SVGFile.Filename, FIntPoint(16, 16)).Num() == 0)
	{
		AddError(TEXT("The test SVG does not rasterize."));
		return false;
	}

	TSharedRef<FTestTextureAtlasFactory> Factory = MakeShared<FTestTextureAtlasFactory>();
	FSlateVectorGraphicsCache Cache(Factory);
	const FSlateVectorImageBrush Brush(SVGFile.Filename, FVector2f(16.f, 16.f));

	FSlateShaderResourceProxy* Proxy = Cache.GetShaderResource(Brush, FVector2f(16.f, 16.f), 1.f);
	TestNotNull(TEXT("A proxy is returned for a pending vector brush"), Proxy);

	// Drop everything while a raster request is still pending (as FlushCache does).
	Cache.DeleteResources();

	// Without the fix, this asserts in ResourceMap.FindChecked.
	Cache.UpdateCache();
	TestEqual(TEXT("No atlas is created for a request dropped by DeleteResources"), Factory->NumCreatedAtlases, 0);

	// The cache still works normally afterwards.
	FSlateShaderResourceProxy* NewProxy = Cache.GetShaderResource(Brush, FVector2f(16.f, 16.f), 1.f);
	if (TestNotNull(TEXT("A new proxy is returned after DeleteResources"), NewProxy))
	{
		Cache.UpdateCache();
		TestTrue(TEXT("The new request is rasterized into an atlas"), NewProxy->ActualSize == FIntPoint(16, 16));
		TestEqual(TEXT("One atlas is created"), Factory->NumCreatedAtlases, 1);
	}
	Cache.DeleteResources();
#endif
	return true;
}

/** Batching must not dereference a null paint window. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreBatchWithoutPaintWindowTest, "Slate.Core.Rendering.ElementBatcher.NullPaintWindow", UE::Slate::Test::CoreHelpers::TestFlags)
bool FSlateCoreBatchWithoutPaintWindowTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::CoreHelpers;

	TSharedPtr<FSlateRenderingPolicy> RenderingPolicy = MakeRenderingPolicy(*this);
	if (!RenderingPolicy)
	{
		return true;
	}

	FSlateWindowElementList ElementList(TSharedPtr<SWindow>{});
	TestTrue(TEXT("The element list has no paint window"), ElementList.GetPaintWindow() == nullptr);
	FSlateDrawElement::MakeLines(ElementList, 0, FPaintGeometry(), TArray<FVector2f>{ FVector2f(0.f, 0.f), FVector2f(10.f, 10.f) });
	TestEqual(TEXT("The line element was added"), ElementList.GetUncachedDrawElements().Get<(uint8)EElementType::ET_Line>().Num(), 1);
	BatchElements(RenderingPolicy, ElementList);
	return true;
}

/** Non antialiased lines with fewer colors than points must fall back to the tint. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreBatchLinesWithFewerColorsTest, "Slate.Core.Rendering.ElementBatcher.LinesWithFewerColorsThanPoints", UE::Slate::Test::CoreHelpers::TestFlags)
bool FSlateCoreBatchLinesWithFewerColorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::CoreHelpers;

	TSharedPtr<FSlateRenderingPolicy> RenderingPolicy = MakeRenderingPolicy(*this);
	if (!RenderingPolicy)
	{
		return true;
	}

	TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(FVector2f(100.f, 100.f));
	for (float Thickness : { 1.f, 2.f })
	{
		FSlateWindowElementList ElementList(Window);
		TArray<FVector2f> Points = { FVector2f(0.f, 0.f), FVector2f(10.f, 10.f), FVector2f(20.f, 0.f) };
		TArray<FLinearColor> Colors = { FLinearColor::Red };
		FSlateDrawElement::MakeLines(ElementList, 0, FPaintGeometry(), Points, Colors, ESlateDrawEffect::None, FLinearColor::White, /*bAntialias*/false, Thickness);
		BatchElements(RenderingPolicy, ElementList);
	}
	return true;
}

/** A forced ellipsis without an overflow sequence must not recurse into a null glyph sequence. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreBatchForcedEllipsisWithoutOverflowTextTest, "Slate.Core.Rendering.ElementBatcher.ForcedEllipsisWithoutOverflowText", UE::Slate::Test::CoreHelpers::TestFlags)
bool FSlateCoreBatchForcedEllipsisWithoutOverflowTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::CoreHelpers;

	TSharedPtr<FSlateRenderingPolicy> RenderingPolicy = MakeRenderingPolicy(*this);
	if (!RenderingPolicy)
	{
		return true;
	}

	const FSlateFontInfo FontInfo = FCoreStyle::GetDefaultFontStyle("Regular", 10);
	FShapedGlyphSequenceRef ShapedText = RenderingPolicy->GetFontCache()->ShapeUnidirectionalText(TEXT("Robustness"), FontInfo, 1.f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::Auto);
	if (ShapedText->GetGlyphsToRender().Num() == 0 || ShapedText->GetMaxTextHeight() == 0)
	{
		AddWarning(TEXT("The default font could not shape the text."));
		return true;
	}

	// Without a real RHI (e.g. a game client run with -nullrhi), the font atlas textures can have no size,
	// and the batcher then divides by a zero texture size (NaN UVs and a NaN ensure), which is not what this test checks.
	// Resolve each glyph's atlas texture the same way FSlateElementBatcher::BuildShapedTextSequence does, and skip the test when one has no size.
	{
		FSlateFontCache& FontCache = RenderingPolicy->GetFontCache().Get();
		for (const FShapedGlyphEntry& Glyph : ShapedText->GetGlyphsToRender())
		{
			if (!Glyph.FontFaceData.IsValid())
			{
				continue;
			}

			int32 TextureIndex = INDEX_NONE;
			if (Glyph.FontFaceData->RasterizationMode != EFontRasterizationMode::Bitmap)
			{
				const FSdfGlyphFontAtlasData AtlasData = FontCache.GetSdfGlyphFontAtlasData(Glyph, FFontOutlineSettings::NoOutline);
				if (AtlasData.Valid && AtlasData.bSupportsSdf)
				{
					TextureIndex = AtlasData.TextureIndex;
				}
			}
			else
			{
				const FShapedGlyphFontAtlasData AtlasData = FontCache.GetShapedGlyphFontAtlasData(Glyph, FFontOutlineSettings::NoOutline);
				if (AtlasData.Valid)
				{
					TextureIndex = AtlasData.TextureIndex;
				}
			}

			if (TextureIndex != INDEX_NONE)
			{
				const ISlateFontTexture* FontTexture = FontCache.GetFontTexture(TextureIndex);
				const FSlateShaderResource* AtlasTexture = FontTexture ? FontTexture->GetSlateTexture() : nullptr;
				if (!AtlasTexture || AtlasTexture->GetWidth() == 0 || AtlasTexture->GetHeight() == 0)
				{
					AddWarning(TEXT("The font atlas has no texture (no RHI), the element batcher cannot be tested."));
					return true;
				}
			}
		}
	}

	TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(FVector2f(100.f, 100.f));
	FSlateWindowElementList ElementList(Window);

	FTextOverflowArgs OverflowArgs; // No overflow text.
	OverflowArgs.bIsLastVisibleBlock = true;
	OverflowArgs.bIsNextBlockClipped = true;
	// Use a non empty geometry, zero sized elements are culled by MakeShapedText.
	const FGeometry Geometry = FGeometry::MakeRoot(FVector2f(200.f, 20.f), FSlateLayoutTransform());
	FSlateDrawElement::MakeShapedText(ElementList, 0, Geometry.ToPaintGeometry(), ShapedText, ESlateDrawEffect::None, FLinearColor::White, FLinearColor::Black, OverflowArgs);
	TestEqual(TEXT("The shaped text element was added"), ElementList.GetUncachedDrawElements().Get<(uint8)EElementType::ET_ShapedText>().Num(), 1);
	BatchElements(RenderingPolicy, ElementList);
	return true;
}

#endif // WITH_AUTOMATION_WORKER
