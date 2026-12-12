// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "FontCoreTestFontFace.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontBulkData.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontCacheGeneration.h"
#include "Fonts/FontCoreGlobals.h"
#include "Fonts/FontFaceInterface.h"
#include "Fonts/LegacyFontInfoCache.h"
#include "Fonts/SlateFontInfo.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "Tests/EnsureScope.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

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

static bool IsOnAtlasPage(const FFontCache& FontCache, const FShapedGlyphFontAtlasData& AtlasData)
{
	for (int32 PageIndex = 0; PageIndex < FontCache.GetNumAtlasPages(); ++PageIndex)
	{
		if (FontCache.ConvertCombinedAtlasIndexToAllFontTexturesIndex(PageIndex) == AtlasData.TextureIndex)
		{
			return true;
		}
	}
	return false;
}

// Text loads, shapes, rasterizes and caches with FontCore alone: no Slate, no Engine, no RHI.
TEST_CASE("FontCore::Text::LoadShapeRasterizeFlush", "[FontCore]")
{
	// The engine's default font: Roboto, with Arabic and fallback sub-fonts, loaded lazily from the engine's content.
	const TSharedRef<const FCompositeFont> DefaultFont = FLegacyFontInfoCache::Get().GetDefaultFont();
	REQUIRE(DefaultFont->DefaultTypeface.Fonts.Num() > 0);
	REQUIRE(FPaths::FileExists(DefaultFont->DefaultTypeface.Fonts[0].Font.GetFontFilename()));
	REQUIRE(DefaultFont->SubTypefaces.Num() > 0);
	CHECK(&FLegacyFontInfoCache::Get().GetDefaultFont().Get() == &DefaultFont.Get());

	const FSlateFontInfo FontInfo(DefaultFont, 24.0f, TEXT("Regular"));
	const TSharedRef<FCpuFontAtlasFactory> AtlasFactory = MakeShared<FCpuFontAtlasFactory>();
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(AtlasFactory, ETextureAtlasThreadId::Game);
	CHECK(FontCache->GetNumAtlasPages() == 0);

	// Latin text then Arabic text, laid out left to right
	const FString Latin = TEXT("Hello ");
	const FString Arabic = TEXT("\u0645\u0631\u062D\u0628\u0627"); // "marhaba"
	const FString Text = Latin + Arabic;

	const FShapedGlyphSequenceRef Shaped = FontCache->ShapeBidirectionalText(Text, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
	const TArray<FShapedGlyphEntry>& Glyphs = Shaped->GetGlyphsToRender();
	REQUIRE(Glyphs.Num() >= Text.Len());
	CHECK(Shaped->GetMeasuredWidth() > 0);

	for (const FShapedGlyphEntry& Glyph : Glyphs)
	{
		if (Glyph.bIsVisible)
		{
			// Every visible glyph, Latin from Roboto and Arabic from the Arabic sub-font, is found in a font
			CHECK(Glyph.HasValidGlyph());
		}
	}

	// The Arabic letters join, so the shaper picks contextual forms that the plain character-to-glyph map does not
	if (UE::FontCore::IsHarfBuzzEnabled())
	{
		const FShapedGlyphSequenceRef KerningOnly = FontCache->ShapeUnidirectionalText(Arabic, FontInfo, 1.0f, TextBiDi::ETextDirection::RightToLeft, ETextShapingMethod::KerningOnly);
		const FShapedGlyphSequenceRef FullShaping = FontCache->ShapeUnidirectionalText(Arabic, FontInfo, 1.0f, TextBiDi::ETextDirection::RightToLeft, ETextShapingMethod::FullShaping);
		TArray<uint32> KerningOnlyGlyphs;
		TArray<uint32> FullShapingGlyphs;
		for (const FShapedGlyphEntry& Glyph : KerningOnly->GetGlyphsToRender())
		{
			KerningOnlyGlyphs.Add(Glyph.GlyphIndex);
		}
		for (const FShapedGlyphEntry& Glyph : FullShaping->GetGlyphsToRender())
		{
			FullShapingGlyphs.Add(Glyph.GlyphIndex);
		}
		for (const FShapedGlyphEntry& Glyph : FullShaping->GetGlyphsToRender())
		{
			CHECK(Glyph.TextDirection == TextBiDi::ETextDirection::RightToLeft);
			CHECK(Glyph.HasValidGlyph());
		}
		KerningOnlyGlyphs.Sort();
		FullShapingGlyphs.Sort();
		CHECK(KerningOnlyGlyphs != FullShapingGlyphs);
	}

	// Rasterize every visible glyph into the CPU atlas
	int32 NumRasterized = 0;
	for (const FShapedGlyphEntry& Glyph : Glyphs)
	{
		if (!Glyph.bIsVisible)
		{
			continue;
		}
		const FShapedGlyphFontAtlasData AtlasData = FontCache->GetShapedGlyphFontAtlasData(Glyph, FFontOutlineSettings::NoOutline);
		CHECK(AtlasData.Valid);
		CHECK(AtlasData.USize > 0);
		CHECK(AtlasData.VSize > 0);
		CHECK(IsOnAtlasPage(FontCache.Get(), AtlasData));
		++NumRasterized;
	}
	CHECK(NumRasterized > 0);
	REQUIRE(FontCache->GetNumAtlasPages() > 0);

	// The rasterized glyphs left ink on the pages, the data a renderer would upload
	CHECK(AtlasFactory->HasInk());

	// A second request is served from the cache, at the same place
	{
		const FShapedGlyphEntry* FirstVisible = Glyphs.FindByPredicate([](const FShapedGlyphEntry& Glyph) { return Glyph.bIsVisible; });
		REQUIRE(FirstVisible);
		const FShapedGlyphFontAtlasData First = FontCache->GetShapedGlyphFontAtlasData(*FirstVisible, FFontOutlineSettings::NoOutline);
		const int32 NumPages = FontCache->GetNumAtlasPages();
		const FShapedGlyphFontAtlasData Second = FontCache->GetShapedGlyphFontAtlasData(*FirstVisible, FFontOutlineSettings::NoOutline);
		CHECK(Second.StartU == First.StartU);
		CHECK(Second.StartV == First.StartV);
		CHECK(Second.TextureIndex == First.TextureIndex);
		CHECK(FontCache->GetNumAtlasPages() == NumPages);
	}

	// A flush empties the atlas and moves the generation that callers holding glyph data compare against
	const uint32 GenerationBeforeFlush = UE::FontCore::GetFontCacheGeneration();
	FontCache->RequestFlushCache(TEXT("FontCore::Text::LoadShapeRasterizeFlush"));
	CHECK(FontCache->ConditionalFlushCache());
	CHECK(UE::FontCore::GetFontCacheGeneration() != GenerationBeforeFlush);
	CHECK(FontCache->GetNumAtlasPages() == 0);
	CHECK(!AtlasFactory->HasInk());

	// After the flush the same text shapes and rasterizes again
	const FShapedGlyphSequenceRef Reshaped = FontCache->ShapeBidirectionalText(Text, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
	CHECK(Reshaped->GetGlyphsToRender().Num() == Glyphs.Num());
	CHECK(Reshaped->GetMeasuredWidth() == Shaped->GetMeasuredWidth());
	const FShapedGlyphEntry* FirstVisible = Reshaped->GetGlyphsToRender().FindByPredicate([](const FShapedGlyphEntry& Glyph) { return Glyph.bIsVisible; });
	REQUIRE(FirstVisible);
	CHECK(FontCache->GetShapedGlyphFontAtlasData(*FirstVisible, FFontOutlineSettings::NoOutline).Valid);
	CHECK(FontCache->GetNumAtlasPages() > 0);
}

// A font file that does not exist shapes no glyph from it and does not stop the cache from working
TEST_CASE("FontCore::Text::MissingFontFile", "[FontCore]")
{
	const TSharedRef<FCompositeFont> MissingFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FPaths::EngineContentDir() / TEXT("Slate/Fonts/NoSuchFont.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	const FSlateFontInfo FontInfo(MissingFont, 24.0f, TEXT("Regular"));
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);

	// Shaping with the missing font returns a sequence (any glyphs come from the last resort font, when the build has one)
	const FShapedGlyphSequenceRef Shaped = FontCache->ShapeBidirectionalText(TEXT("abc"), FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
	CHECK(Shaped->GetGlyphsToRender().Num() <= 3);

	const FSlateFontInfo DefaultFontInfo(FLegacyFontInfoCache::Get().GetDefaultFont(), 24.0f, TEXT("Regular"));
	const FShapedGlyphSequenceRef Shaped2 = FontCache->ShapeBidirectionalText(TEXT("abc"), DefaultFontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
	REQUIRE(Shaped2->GetGlyphsToRender().Num() == 3);
	CHECK(Shaped2->GetGlyphsToRender()[0].HasValidGlyph());
}

// Shaping with a font that failed to load must not dereference the missing FreeType face, with either shaping method
TEST_CASE("FontCore::Text::ShapeWithFailedFont", "[FontCore]")
{
	const FString MissingFontFilename = FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("FontCoreTestsMissingFont.ttf"));
	const TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), MissingFontFilename, EFontHinting::Default, EFontLoadingPolicy::Stream);
	const FSlateFontInfo FontInfo(CompositeFont, 12.0f);
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);

	// The face is used for U+0000 even if it failed to load
	const FString Text = FString::ConstructFromPtrSize(TEXT("A\0B"), 3);

	{
		// The font loading code reports the missing file with an ensure in FFreeTypeFace; any other ensure still fails the test
		FEnsureScopeNoBreak EnsureScope([](const FEnsureHandlerArgs& Args)
		{
			return Args.Message && FCString::Strstr(Args.Message, TEXT("FT_Open_Face failed")) != nullptr;
		});
		const FShapedGlyphSequenceRef KerningOnly = FontCache->ShapeUnidirectionalText(Text, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
		const FShapedGlyphSequenceRef FullShaping = FontCache->ShapeUnidirectionalText(Text, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::FullShaping);
		CHECK(KerningOnly->GetGlyphsToRender().Num() <= Text.Len());
		CHECK(FullShaping->GetGlyphsToRender().Num() <= Text.Len());
		CHECK(EnsureScope.GetCount() > 0);
	}

	// The cache keeps a raw pointer to the composite font, which is destroyed when this test returns
	FontCache->FlushCompositeFont(*CompositeFont);
}

// FCharacterList::GetKerning(TCHAR, TCHAR) must not read the entry of the first character after looking up the second one:
// caching a character that is not in the list yet can grow the list's map, which moves (and frees) every entry already in it.
// Run with -stompmalloc to turn a regression into a crash. Without it, the freed memory usually still holds the old values.
TEST_CASE("FontCore::Text::CharacterListKerningWithNewCharacter", "[FontCore]")
{
	const FString FontFilename = FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	REQUIRE(FPaths::FileExists(FontFilename));

	// A composite font of its own, so the character list starts empty and is not shared with any other text
	const TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FontFilename, EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	FSlateFontInfo FontInfo(CompositeFont, 12.0f);
	// No fallback: characters missing from the font are not looked up in the last resort font, which logs a warning for each of them
	FontInfo.FontFallback = EFontFallback::FF_NoFallback;
	const EFontFallback MaxFontFallback = FontInfo.FontFallback;

	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);
	FCharacterList& CharacterList = FontCache->GetCharacterList(FontInfo, 1.0f);

	constexpr TCHAR FirstChar = TEXT('A');
	const FCharacterEntry FirstEntry = CharacterList.GetCharacter(FirstChar, MaxFontFallback);
	REQUIRE(FirstEntry.Valid);
	const FCharacterEntry* const FirstEntryAddressBefore = &CharacterList.GetCharacter(FirstChar, MaxFontFallback);

	int32 NumMismatches = 0;
	const auto TestKerningWithNewCharacters = [&](TCHAR FirstSecondChar, TCHAR LastSecondChar)
	{
		for (TCHAR SecondChar = FirstSecondChar; SecondChar <= LastSecondChar; ++SecondChar)
		{
			if (SecondChar == FirstChar)
			{
				continue;
			}

			// SecondChar is not in the list yet, so this call caches it while it holds the entry of FirstChar
			const int8 Kerning = CharacterList.GetKerning(FirstChar, SecondChar, MaxFontFallback);
			const int8 ExpectedKerning = CharacterList.GetKerning(FirstEntry, CharacterList.GetCharacter(SecondChar, MaxFontFallback));
			if (Kerning != ExpectedKerning)
			{
				++NumMismatches;
			}
		}
	};
	// Printable Basic Latin, Latin-1 Supplement and Latin Extended-A, which the test font covers
	TestKerningWithNewCharacters(0x21, 0x7E);
	TestKerningWithNewCharacters(0xA1, 0x17F);
	CHECK(NumMismatches == 0);

	// The scenario happened: caching the new characters moved the entries that were already in the list
	const FCharacterEntry* const FirstEntryAddressAfter = &CharacterList.GetCharacter(FirstChar, MaxFontFallback);
	CHECK(FirstEntryAddressAfter != FirstEntryAddressBefore);

	FontCache->FlushCompositeFont(*CompositeFont);
}

// The expected values in the tests below come from Roboto-Regular.ttf itself (read with fontTools: cmap, hmtx, glyf, hhea, kern,
// GPOS and GSUB), not from this code. Roboto has 2048 units per em, and 24 pt at 96 DPI is 32 px/em, so a pixel is 64 units.
// Pixel values allow 1 px for FreeType's hinting and rounding.
namespace Roboto
{
	constexpr float PixelsPerUnitAt32PxPerEm = 32.0f / 2048.0f;

	constexpr uint32 GlyphSpace = 3;
	constexpr uint32 GlyphA = 36;
	constexpr uint32 GlyphV = 57;
	constexpr uint32 GlyphE = 72;
	constexpr uint32 GlyphF = 73;
	constexpr uint32 GlyphI = 76;
	constexpr uint32 GlyphEAcute = 171;
	constexpr uint32 GlyphCombiningAcute = 348;
	constexpr uint32 GlyphEllipsis = 831;
	constexpr uint32 GlyphFiLigature = 868;

	constexpr int32 AdvanceSpace = 509;
	constexpr int32 AdvanceA = 1295;
	constexpr int32 AdvanceEllipsis = 1380;
	/** The A,V pair in both the kern table and the GPOS kern feature */
	constexpr int32 KerningAV = -87;
	/** hhea ascent and descent */
	constexpr int32 Ascent = 1900;
	constexpr int32 Descent = -500;
	/** Bounds of A and g: A sits on the baseline, g goes below it */
	constexpr int32 AXMin = 43;
	constexpr int32 AXMax = 1251;
	constexpr int32 AYMax = 1456;
	constexpr int32 GYMin = -437;

	FString Filename()
	{
		return FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	}

	/** Roboto alone, with no fallback, so every glyph comes from Roboto-Regular.ttf */
	TSharedRef<FStandaloneCompositeFont> MakeFont()
	{
		return MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), Filename(), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	}

	FSlateFontInfo MakeFontInfo(const TSharedRef<FStandaloneCompositeFont>& Font, float Size)
	{
		FSlateFontInfo FontInfo(Font, Size);
		FontInfo.FontFallback = EFontFallback::FF_NoFallback;
		return FontInfo;
	}
}

static TArray<uint32> GetGlyphIndices(const FShapedGlyphSequenceRef& Sequence)
{
	TArray<uint32> GlyphIndices;
	for (const FShapedGlyphEntry& Glyph : Sequence->GetGlyphsToRender())
	{
		GlyphIndices.Add(Glyph.GlyphIndex);
	}
	return GlyphIndices;
}

static bool IsWithinOnePixel(float Value, float Expected)
{
	return FMath::Abs(Value - Expected) <= 1.0f;
}

/** The pixels of an atlas slot, row by row, from the CPU copy of the page that holds it */
static TArray<uint8> ReadSlotPixels(FFontCache& FontCache, uint32 AtlasSize, uint8 TextureIndex, uint16 StartU, uint16 StartV, uint16 USize, uint16 VSize)
{
	IFontTexture* const Page = FontCache.GetFontTexture(TextureIndex);
	TArray<uint8> PagePixels;
	Page->GetAtlasDataCopy(PagePixels);
	const uint32 BytesPerPixel = GetFontAtlasContentBytesPerPixel(Page->GetContentType());
	check(PagePixels.Num() == static_cast<int32>(AtlasSize * AtlasSize * BytesPerPixel));

	TArray<uint8> SlotPixels;
	SlotPixels.Reserve(USize * VSize * BytesPerPixel);
	for (uint32 Row = StartV; Row < static_cast<uint32>(StartV + VSize); ++Row)
	{
		SlotPixels.Append(&PagePixels[(Row * AtlasSize + StartU) * BytesPerPixel], USize * BytesPerPixel);
	}
	return SlotPixels;
}

static bool HasInk(const TArray<uint8>& Pixels)
{
	return Pixels.ContainsByPredicate([](uint8 Value) { return Value != 0; });
}

// Shaping gives Roboto's own glyphs, advances, kerning and clusters, with the kerning-only shaper and with HarfBuzz
TEST_CASE("FontCore::Text::ShapeKnownGlyphs", "[FontCore]")
{
	REQUIRE(FPaths::FileExists(Roboto::Filename()));
	const TSharedRef<FStandaloneCompositeFont> Font = Roboto::MakeFont();
	const FSlateFontInfo FontInfo = Roboto::MakeFontInfo(Font, 24.0f);
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);
	const auto Shape = [&FontCache](const FString& Text, const FSlateFontInfo& InFontInfo, ETextShapingMethod Method, TextBiDi::ETextDirection Direction = TextBiDi::ETextDirection::LeftToRight)
	{
		return FontCache->ShapeUnidirectionalText(Text, InFontInfo, 1.0f, Direction, Method);
	};

	TArray<ETextShapingMethod> Methods = { ETextShapingMethod::KerningOnly };
	if (UE::FontCore::IsHarfBuzzEnabled())
	{
		Methods.Add(ETextShapingMethod::FullShaping);
	}
	for (const ETextShapingMethod Method : Methods)
	{
		CAPTURE(static_cast<int32>(Method));

		// A then V: one glyph per character, in order, with the pair's kerning folded into the advance of A
		const FShapedGlyphSequenceRef A = Shape(TEXT("A"), FontInfo, Method);
		const FShapedGlyphSequenceRef V = Shape(TEXT("V"), FontInfo, Method);
		const FShapedGlyphSequenceRef AV = Shape(TEXT("AV"), FontInfo, Method);
		REQUIRE(GetGlyphIndices(AV) == TArray<uint32>({ Roboto::GlyphA, Roboto::GlyphV }));
		const TArray<FShapedGlyphEntry>& AVGlyphs = AV->GetGlyphsToRender();
		for (int32 Index = 0; Index < AVGlyphs.Num(); ++Index)
		{
			CHECK(AVGlyphs[Index].SourceIndex == Index);
			CHECK(AVGlyphs[Index].NumCharactersInGlyph == 1);
			CHECK(AVGlyphs[Index].bIsVisible);
		}

		const int32 UnkernedAdvanceA = A->GetGlyphsToRender()[0].XAdvance;
		CHECK(IsWithinOnePixel(UnkernedAdvanceA, Roboto::AdvanceA * Roboto::PixelsPerUnitAt32PxPerEm));
		CHECK(AVGlyphs[0].Kerning < 0);
		CHECK(IsWithinOnePixel(AVGlyphs[0].Kerning, Roboto::KerningAV * Roboto::PixelsPerUnitAt32PxPerEm));
		CHECK(AVGlyphs[0].XAdvance == UnkernedAdvanceA + AVGlyphs[0].Kerning);
		CHECK(AV->GetMeasuredWidth() == AVGlyphs[0].XAdvance + AVGlyphs[1].XAdvance);
		CHECK(AV->GetMeasuredWidth() < A->GetMeasuredWidth() + V->GetMeasuredWidth());

		// A space is not drawn but still advances
		const FShapedGlyphSequenceRef Space = Shape(TEXT(" "), FontInfo, Method);
		REQUIRE(Space->GetGlyphsToRender().Num() == 1);
		CHECK(Space->GetGlyphsToRender()[0].GlyphIndex == Roboto::GlyphSpace);
		CHECK(!Space->GetGlyphsToRender()[0].bIsVisible);
		CHECK(IsWithinOnePixel(Space->GetGlyphsToRender()[0].XAdvance, Roboto::AdvanceSpace * Roboto::PixelsPerUnitAt32PxPerEm));
	}

	// The kerning-only shaper maps characters to glyphs one to one
	CHECK(GetGlyphIndices(Shape(TEXT("fi"), FontInfo, ETextShapingMethod::KerningOnly)) == TArray<uint32>({ Roboto::GlyphF, Roboto::GlyphI }));

	if (UE::FontCore::IsHarfBuzzEnabled())
	{
		// Roboto's liga feature turns f, i into one glyph that stands for both characters
		const FShapedGlyphSequenceRef Ligature = Shape(TEXT("fi"), FontInfo, ETextShapingMethod::FullShaping);
		REQUIRE(GetGlyphIndices(Ligature) == TArray<uint32>({ Roboto::GlyphFiLigature }));
		CHECK(Ligature->GetGlyphsToRender()[0].SourceIndex == 0);
		CHECK(Ligature->GetGlyphsToRender()[0].NumCharactersInGlyph == 2);

		// e and a combining acute are one grapheme cluster: HarfBuzz composes them into Roboto's eacute, or keeps e and the
		// mark, and either way every glyph belongs to the cluster that starts at the e
		const FShapedGlyphSequenceRef Combined = Shape(TEXT("e\u0301"), FontInfo, ETextShapingMethod::FullShaping);
		const TArray<uint32> CombinedGlyphs = GetGlyphIndices(Combined);
		CHECK((CombinedGlyphs == TArray<uint32>({ Roboto::GlyphEAcute }) || CombinedGlyphs == TArray<uint32>({ Roboto::GlyphE, Roboto::GlyphCombiningAcute })));
		int32 NumCharacters = 0;
		int32 NumGraphemeClusters = 0;
		for (const FShapedGlyphEntry& Glyph : Combined->GetGlyphsToRender())
		{
			CHECK(Glyph.SourceIndex == 0);
			NumCharacters += Glyph.NumCharactersInGlyph;
			NumGraphemeClusters += Glyph.NumGraphemeClustersInGlyph;
		}
		CHECK(NumCharacters == 2);
		CHECK(NumGraphemeClusters == 1);
	}

	// The engine's default font: Arabic comes from its Arabic sub-font and runs right to left, so the glyphs, which are always
	// listed in drawing order, run from the last character to the first
	const FSlateFontInfo DefaultFontInfo(FLegacyFontInfoCache::Get().GetDefaultFont(), 24.0f, TEXT("Regular"));
	if (UE::FontCore::IsHarfBuzzEnabled())
	{
		const FString Arabic = TEXT("\u0645\u0631\u062D\u0628\u0627"); // "marhaba"
		const FShapedGlyphSequenceRef Shaped = Shape(Arabic, DefaultFontInfo, ETextShapingMethod::FullShaping, TextBiDi::ETextDirection::RightToLeft);
		const TArray<FShapedGlyphEntry>& Glyphs = Shaped->GetGlyphsToRender();
		REQUIRE(Glyphs.Num() > 0);
		CHECK(Glyphs[0].SourceIndex == Arabic.Len() - 1);
		CHECK(Glyphs.Last().SourceIndex == 0);
		for (int32 Index = 1; Index < Glyphs.Num(); ++Index)
		{
			CHECK(Glyphs[Index].SourceIndex <= Glyphs[Index - 1].SourceIndex);
			CHECK(Glyphs[Index].TextDirection == TextBiDi::ETextDirection::RightToLeft);
		}
	}

	// U+4E2D is in neither Roboto nor the Arabic font: the default font's fallback typeface, DroidSansFallback.ttf, draws it
	// with its glyph 1830
	const FShapedGlyphSequenceRef Fallback = Shape(TEXT("\u4E2D"), DefaultFontInfo, ETextShapingMethod::KerningOnly);
	REQUIRE(Fallback->GetGlyphsToRender().Num() == 1);
	CHECK(Fallback->GetGlyphsToRender()[0].GlyphIndex == 1830);
	CHECK(Fallback->GetGlyphsToRender()[0].HasValidGlyph());

	FontCache->FlushCompositeFont(*Font);
}

// Line height, baseline and widths at two font sizes and two scales. 24 pt at scale 1 and 12 pt at scale 2 are both
// 32 px/em, so they measure the same; twice the px/em measures twice as much, give or take a pixel of rounding per glyph.
// Wrapping and the ellipsis policy live in the text layout, above FontCore; the ellipsis glyph itself is shaped here.
TEST_CASE("FontCore::Text::MetricsAcrossSizesAndScales", "[FontCore]")
{
	REQUIRE(FPaths::FileExists(Roboto::Filename()));
	const TSharedRef<FStandaloneCompositeFont> Font = Roboto::MakeFont();
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(), ETextureAtlasThreadId::Game);

	struct FMeasured
	{
		uint16 Height = 0;
		int16 Baseline = 0;
		int32 Width = 0;
		FShapedGlyphSequencePtr Shaped;
	};
	const FString Text = TEXT("Hello, Wave");
	const auto Measure = [&](float Size, float Scale)
	{
		const FSlateFontInfo FontInfo = Roboto::MakeFontInfo(Font, Size);
		FMeasured Measured;
		Measured.Height = FontCache->GetMaxCharacterHeight(FontInfo, Scale);
		Measured.Baseline = FontCache->GetBaseline(FontInfo, Scale);
		Measured.Shaped = FontCache->ShapeUnidirectionalText(Text, FontInfo, Scale, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
		Measured.Width = Measured.Shaped->GetMeasuredWidth();
		return Measured;
	};
	const FMeasured Size12Scale1 = Measure(12.0f, 1.0f);
	const FMeasured Size24Scale1 = Measure(24.0f, 1.0f);
	const FMeasured Size12Scale2 = Measure(12.0f, 2.0f);
	const FMeasured Size24Scale2 = Measure(24.0f, 2.0f);

	// At 32 px/em the line is the hhea ascent to descent, and the baseline sits the descent above the bottom of the line
	CHECK(IsWithinOnePixel(Size24Scale1.Height, (Roboto::Ascent - Roboto::Descent) * Roboto::PixelsPerUnitAt32PxPerEm));
	CHECK(Size24Scale1.Baseline < 0);
	CHECK(IsWithinOnePixel(Size24Scale1.Baseline, Roboto::Descent * Roboto::PixelsPerUnitAt32PxPerEm));

	// The shaped text carries the same line metrics
	CHECK(Size24Scale1.Shaped->GetMaxTextHeight() == Size24Scale1.Height);
	CHECK(Size24Scale1.Shaped->GetTextBaseline() == Size24Scale1.Baseline);

	// Same px/em, same metrics
	CHECK(Size12Scale2.Height == Size24Scale1.Height);
	CHECK(Size12Scale2.Baseline == Size24Scale1.Baseline);
	CHECK(Size12Scale2.Width == Size24Scale1.Width);

	// Twice the px/em
	CHECK(FMath::Abs(Size24Scale1.Height - 2 * Size12Scale1.Height) <= 2);
	CHECK(FMath::Abs(Size24Scale2.Height - 2 * Size24Scale1.Height) <= 2);
	CHECK(FMath::Abs(Size24Scale1.Width - 2 * Size12Scale1.Width) <= 2 * Text.Len());
	CHECK(FMath::Abs(Size24Scale2.Width - 2 * Size24Scale1.Width) <= 2 * Text.Len());

	// Widths of parts of the text add up to the whole: the kerning between the parts is already in the advance of the first
	const TOptional<int32> FirstWord = Size24Scale1.Shaped->GetMeasuredWidth(0, 5, false);
	const TOptional<int32> Rest = Size24Scale1.Shaped->GetMeasuredWidth(5, Text.Len(), false);
	REQUIRE(FirstWord.IsSet());
	REQUIRE(Rest.IsSet());
	CHECK(FirstWord.GetValue() + Rest.GetValue() == Size24Scale1.Width);

	// The overflow ellipsis is Roboto's one-glyph ellipsis
	const FShapedGlyphSequenceRef Ellipsis = FontCache->ShapeOverflowEllipsisText(Roboto::MakeFontInfo(Font, 24.0f), 1.0f);
	REQUIRE(Ellipsis->GetGlyphsToRender().Num() == 1);
	CHECK(Ellipsis->GetGlyphsToRender()[0].GlyphIndex == Roboto::GlyphEllipsis);
	CHECK(IsWithinOnePixel(Ellipsis->GetMeasuredWidth(), Roboto::AdvanceEllipsis * Roboto::PixelsPerUnitAt32PxPerEm));

	FontCache->FlushCompositeFont(*Font);
}

// Glyph bitmaps have Roboto's sizes and bearings and carry ink, and rasterizing a glyph again, in another cache or after a
// flush, gives the same bytes. Distance field glyphs, which the cache makes on worker threads for fonts whose face asks for
// them, are just as repeatable.
TEST_CASE("FontCore::Text::RasterizeBitmapAndDistanceField", "[FontCore]")
{
	REQUIRE(FPaths::FileExists(Roboto::Filename()));
	constexpr uint32 AtlasSize = 512;
	const TSharedRef<FStandaloneCompositeFont> Font = Roboto::MakeFont();
	const FSlateFontInfo FontInfo = Roboto::MakeFontInfo(Font, 24.0f);
	const TSharedRef<FFontCache> FirstCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(AtlasSize), ETextureAtlasThreadId::Game);
	const TSharedRef<FFontCache> SecondCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(AtlasSize), ETextureAtlasThreadId::Game);

	struct FRasterized
	{
		FShapedGlyphFontAtlasData AtlasData;
		TArray<uint8> Pixels;
	};
	const auto Rasterize = [&FontInfo](FFontCache& FontCache, const TCHAR* Character)
	{
		const FShapedGlyphSequenceRef Shaped = FontCache.ShapeUnidirectionalText(Character, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
		FRasterized Rasterized;
		if (Shaped->GetGlyphsToRender().Num() != 1)
		{
			return Rasterized;
		}
		Rasterized.AtlasData = FontCache.GetShapedGlyphFontAtlasData(Shaped->GetGlyphsToRender()[0], FFontOutlineSettings::NoOutline);
		if (Rasterized.AtlasData.Valid)
		{
			const FShapedGlyphFontAtlasData& Data = Rasterized.AtlasData;
			Rasterized.Pixels = ReadSlotPixels(FontCache, AtlasSize, Data.TextureIndex, Data.StartU, Data.StartV, Data.USize, Data.VSize);
		}
		return Rasterized;
	};

	// Atlas data describes the glyph's whole slot: the bitmap plus the dilated border around it, with the offsets moved out to
	// the slot's corner
	constexpr int32 Border = 1;

	// A: as wide as its outline, its top at the outline's top above the baseline, its left edge at the left side bearing
	const FRasterized A = Rasterize(FirstCache.Get(), TEXT("A"));
	REQUIRE(A.AtlasData.Valid);
	CHECK(HasInk(A.Pixels));
	CHECK(FMath::Abs(A.AtlasData.USize - 2 * Border - (Roboto::AXMax - Roboto::AXMin) * Roboto::PixelsPerUnitAt32PxPerEm) <= 2.0f);
	CHECK(IsWithinOnePixel(A.AtlasData.VerticalOffset - Border, Roboto::AYMax * Roboto::PixelsPerUnitAt32PxPerEm));
	CHECK(IsWithinOnePixel(A.AtlasData.HorizontalOffset + Border, Roboto::AXMin * Roboto::PixelsPerUnitAt32PxPerEm));

	// g: the part of the bitmap below the baseline is the outline's descent
	const FRasterized G = Rasterize(FirstCache.Get(), TEXT("g"));
	REQUIRE(G.AtlasData.Valid);
	CHECK(HasInk(G.Pixels));
	CHECK(IsWithinOnePixel((G.AtlasData.VSize - 2 * Border) - (G.AtlasData.VerticalOffset - Border), -Roboto::GYMin * Roboto::PixelsPerUnitAt32PxPerEm));

	// Another cache rasterizes the same bytes
	for (const TCHAR* Character : { TEXT("A"), TEXT("g") })
	{
		CAPTURE(Character);
		const FRasterized First = Rasterize(FirstCache.Get(), Character);
		const FRasterized Second = Rasterize(SecondCache.Get(), Character);
		REQUIRE(Second.AtlasData.Valid);
		CHECK(Second.AtlasData.USize == First.AtlasData.USize);
		CHECK(Second.AtlasData.VSize == First.AtlasData.VSize);
		CHECK(Second.AtlasData.HorizontalOffset == First.AtlasData.HorizontalOffset);
		CHECK(Second.AtlasData.VerticalOffset == First.AtlasData.VerticalOffset);
		CHECK(Second.Pixels == First.Pixels);
	}

	// So does the first cache after a flush
	FirstCache->RequestFlushCache(TEXT("FontCore::Text::RasterizeBitmapAndDistanceField"));
	CHECK(FirstCache->ConditionalFlushCache());
	const FRasterized AAfterFlush = Rasterize(FirstCache.Get(), TEXT("A"));
	REQUIRE(AAfterFlush.AtlasData.Valid);
	CHECK(AAfterFlush.Pixels == A.Pixels);

	FirstCache->FlushCompositeFont(*Font);
	SecondCache->FlushCompositeFont(*Font);

	// Distance fields: Roboto faces that ask for a single-channel distance field at 64 px/em. In Sdf mode the cache first fills
	// the slot with an approximation, and a worker then makes the real field, which UpdateCache copies over it. In
	// SdfApproximation mode the approximation is all there is, which tells the test what the slot holds before the worker is done.
	if (!IsSdfTextFeatureEnabled())
	{
		WARN("UI.SlateSDFText.Enable is off, so the distance field part did not run");
		return;
	}

	struct FDistanceFieldFont
	{
		TStrongObjectPtr<UFontCoreTestFontFace> Face;
		TSharedPtr<FStandaloneCompositeFont> Font;
		FSlateFontInfo FontInfo;
	};
	const auto MakeDistanceFieldFont = [](EFontRasterizationMode Mode)
	{
		FDistanceFieldFont DistanceFieldFont;
		DistanceFieldFont.Face.Reset(NewObject<UFontCoreTestFontFace>());
		DistanceFieldFont.Face->FontFilename = Roboto::Filename();
		DistanceFieldFont.Face->RasterizationSettings.Mode = Mode;
		DistanceFieldFont.Face->RasterizationSettings.DistanceFieldPpem = 64;
		DistanceFieldFont.Font = MakeShared<FStandaloneCompositeFont>();
		FTypefaceEntry& Entry = DistanceFieldFont.Font->DefaultTypeface.Fonts.Emplace_GetRef(FName(TEXT("Regular")));
		Entry.Font = FFontData(DistanceFieldFont.Face.Get());
		DistanceFieldFont.FontInfo = FSlateFontInfo(DistanceFieldFont.Font, 24.0f);
		DistanceFieldFont.FontInfo.FontFallback = EFontFallback::FF_NoFallback;
		return DistanceFieldFont;
	};
	const FDistanceFieldFont SdfFont = MakeDistanceFieldFont(EFontRasterizationMode::Sdf);
	const FDistanceFieldFont ApproximationFont = MakeDistanceFieldFont(EFontRasterizationMode::SdfApproximation);

	// Rasterizes A, then pumps the cache until the slot no longer holds the approximation. With no approximation to wait out it
	// reads the slot once. OutFirstPixels is the slot before the first UpdateCache, which is the only place a worker's field
	// reaches the atlas.
	const auto RasterizeDistanceField = [](FFontCache& FontCache, const FSlateFontInfo& FontInfo, const TArray<uint8>& Approximation, FSdfGlyphFontAtlasData& OutAtlasData, TArray<uint8>& OutFirstPixels)
	{
		TArray<uint8> Pixels;
		const FShapedGlyphSequenceRef Shaped = FontCache.ShapeUnidirectionalText(TEXT("A"), FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
		if (Shaped->GetGlyphsToRender().Num() != 1)
		{
			OutAtlasData = FSdfGlyphFontAtlasData();
			return Pixels;
		}
		const FShapedGlyphEntry& Glyph = Shaped->GetGlyphsToRender()[0];

		// Asking again each time also starts the worker if the first request could not, because too many were running
		const double Deadline = FPlatformTime::Seconds() + (Approximation.IsEmpty() ? 0.0 : 30.0);
		bool bFirstRead = true;
		do
		{
			OutAtlasData = FontCache.GetSdfGlyphFontAtlasData(Glyph, FFontOutlineSettings::NoOutline);
			if (!OutAtlasData.Valid || !OutAtlasData.bSupportsSdf)
			{
				return Pixels;
			}
			Pixels = ReadSlotPixels(FontCache, AtlasSize, OutAtlasData.TextureIndex, OutAtlasData.StartU, OutAtlasData.StartV, OutAtlasData.USize, OutAtlasData.VSize);
			if (bFirstRead)
			{
				OutFirstPixels = Pixels;
				bFirstRead = false;
			}
			if (Approximation.IsEmpty() || (!OutAtlasData.bPendingRespawn && Pixels != Approximation))
			{
				break;
			}
			FPlatformProcess::Sleep(0.01f);
			FontCache.UpdateCache();
		}
		while (FPlatformTime::Seconds() < Deadline);
		return Pixels;
	};

	const TSharedRef<FFontCache> ApproximationCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(AtlasSize), ETextureAtlasThreadId::Game);
	const TSharedRef<FFontCache> FirstSdfCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(AtlasSize), ETextureAtlasThreadId::Game);
	const TSharedRef<FFontCache> SecondSdfCache = MakeShared<FFontCache>(MakeShared<FCpuFontAtlasFactory>(AtlasSize), ETextureAtlasThreadId::Game);

	// The caches keep raw pointers to the composite fonts and faces, which go away when this test returns, also on a failed REQUIRE
	ON_SCOPE_EXIT
	{
		for (const TSharedRef<FFontCache>& FontCache : { ApproximationCache, FirstSdfCache, SecondSdfCache })
		{
			for (const FDistanceFieldFont* DistanceFieldFont : { &SdfFont, &ApproximationFont })
			{
				FontCache->FlushObject(DistanceFieldFont->Face.Get());
				FontCache->FlushCompositeFont(*DistanceFieldFont->Font);
			}
		}
	};

	// The approximation: made on the spot, no worker
	const TArray<uint8> NoApproximation;
	FSdfGlyphFontAtlasData ApproximationSdf;
	TArray<uint8> FirstApproximationPixels;
	const TArray<uint8> ApproximationPixels = RasterizeDistanceField(ApproximationCache.Get(), ApproximationFont.FontInfo, NoApproximation, ApproximationSdf, FirstApproximationPixels);
	REQUIRE(ApproximationSdf.Valid);
	REQUIRE(ApproximationSdf.bSupportsSdf);
	CHECK(!ApproximationSdf.bPendingRespawn);
	CHECK(HasInk(ApproximationPixels));

	// The real field, made by a worker in each of two caches: the slot starts out holding the approximation, the field replaces
	// it in a slot of the same size, and comes out the same both times
	FSdfGlyphFontAtlasData FirstSdf;
	FSdfGlyphFontAtlasData SecondSdf;
	TArray<uint8> FirstSdfPlaceholder;
	TArray<uint8> SecondSdfPlaceholder;
	const TArray<uint8> FirstSdfPixels = RasterizeDistanceField(FirstSdfCache.Get(), SdfFont.FontInfo, ApproximationPixels, FirstSdf, FirstSdfPlaceholder);
	const TArray<uint8> SecondSdfPixels = RasterizeDistanceField(SecondSdfCache.Get(), SdfFont.FontInfo, ApproximationPixels, SecondSdf, SecondSdfPlaceholder);
	REQUIRE(FirstSdf.Valid);
	REQUIRE(FirstSdf.bSupportsSdf);
	CHECK(FirstSdfPlaceholder == ApproximationPixels);
	CHECK(SecondSdfPlaceholder == ApproximationPixels);
	CHECK(!FirstSdf.bPendingRespawn);
	CHECK(FirstSdf.USize == ApproximationSdf.USize);
	CHECK(FirstSdf.VSize == ApproximationSdf.VSize);
	CHECK(FirstSdfPixels != ApproximationPixels);
	CHECK(HasInk(FirstSdfPixels));
	CHECK(FirstSdf.Metrics.Width > 0.0f);
	CHECK(FirstSdf.Metrics.Height > 0.0f);

	// A distance field has every value from outside to inside the outline, not just the empty and full of a bitmap
	TSet<uint8> DistinctValues(FirstSdfPixels);
	CHECK(DistinctValues.Num() > 16);

	CHECK(SecondSdf.USize == FirstSdf.USize);
	CHECK(SecondSdf.VSize == FirstSdf.VSize);
	CHECK(SecondSdfPixels == FirstSdfPixels);
}

// Many glyphs on small pages: each gets a slot of its own on a page the cache reports, inside the page and overlapping no
// other; asking again for a cached glyph adds no slot and no page; a flush empties the pages, and the same glyphs then fill
// them again the same way.
TEST_CASE("FontCore::Atlas::FillPagesFlushRefill", "[FontCore]")
{
	REQUIRE(FPaths::FileExists(Roboto::Filename()));
	constexpr uint32 AtlasSize = 128;
	const TSharedRef<FStandaloneCompositeFont> Font = Roboto::MakeFont();
	const FSlateFontInfo FontInfo = Roboto::MakeFontInfo(Font, 40.0f);
	const TSharedRef<FCpuFontAtlasFactory> AtlasFactory = MakeShared<FCpuFontAtlasFactory>(AtlasSize);
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(AtlasFactory, ETextureAtlasThreadId::Game);

	// Printable Basic Latin and Latin-1 Supplement, all in Roboto, each character once
	FString Text;
	for (TCHAR Character = 0x21; Character <= 0x7E; ++Character)
	{
		Text.AppendChar(Character);
	}
	for (TCHAR Character = 0xA1; Character <= 0xFF; ++Character)
	{
		Text.AppendChar(Character);
	}
	const auto CountAllocatedSlots = [&AtlasFactory]()
	{
		int32 NumSlots = 0;
		for (const TWeakPtr<FCpuFontAtlas>& WeakAtlas : AtlasFactory->CreatedAtlases)
		{
			if (const TSharedPtr<FCpuFontAtlas> Atlas = WeakAtlas.Pin())
			{
				NumSlots += Atlas->GetNumAllocatedSlots();
			}
		}
		return NumSlots;
	};

	// Shapes the text and places its visible glyphs. Shaping again each time matters after a flush, which also drops the
	// font faces the glyphs of an earlier shaping point to.
	const auto Fill = [&]()
	{
		const FShapedGlyphSequenceRef Shaped = FontCache->ShapeUnidirectionalText(Text, FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
		TArray<FShapedGlyphFontAtlasData> Placed;
		for (const FShapedGlyphEntry& Glyph : Shaped->GetGlyphsToRender())
		{
			if (Glyph.bIsVisible)
			{
				Placed.Add(FontCache->GetShapedGlyphFontAtlasData(Glyph, FFontOutlineSettings::NoOutline));
			}
		}
		return Placed;
	};

	const TArray<FShapedGlyphFontAtlasData> Placed = Fill();
	REQUIRE(Placed.Num() > 150);
	const int32 NumPages = FontCache->GetNumAtlasPages();
	CHECK(NumPages > 1);
	CHECK(CountAllocatedSlots() == Placed.Num());

	TSet<uint8> UsedPages;
	for (int32 Index = 0; Index < Placed.Num(); ++Index)
	{
		const FShapedGlyphFontAtlasData& Data = Placed[Index];
		CAPTURE(Index);
		REQUIRE(Data.Valid);
		CHECK(IsOnAtlasPage(FontCache.Get(), Data));
		UsedPages.Add(Data.TextureIndex);

		// The slot, which is the bitmap plus a one-pixel dilated border on each side, lies inside the page
		CHECK(Data.USize > 2);
		CHECK(Data.VSize > 2);
		CHECK(Data.StartU + Data.USize <= AtlasSize);
		CHECK(Data.StartV + Data.VSize <= AtlasSize);

		// Slots never share a pixel, border included. A slot covers [Start, Start + Size) on each axis, so slots that touch
		// do not overlap.
		for (int32 OtherIndex = Index + 1; OtherIndex < Placed.Num(); ++OtherIndex)
		{
			const FShapedGlyphFontAtlasData& Other = Placed[OtherIndex];
			if (Other.TextureIndex == Data.TextureIndex)
			{
				const bool bOverlapsInU = Data.StartU < Other.StartU + Other.USize && Other.StartU < Data.StartU + Data.USize;
				const bool bOverlapsInV = Data.StartV < Other.StartV + Other.VSize && Other.StartV < Data.StartV + Data.VSize;
				CHECK(!(bOverlapsInU && bOverlapsInV));
			}
		}
	}
	// Every page holds glyphs: a page is only added when no page has room
	CHECK(UsedPages.Num() == NumPages);

	// Cached glyphs come back from where they are, and cost no slot or page
	const TArray<FShapedGlyphFontAtlasData> Again = Fill();
	REQUIRE(Again.Num() == Placed.Num());
	for (int32 Index = 0; Index < Placed.Num(); ++Index)
	{
		CHECK(Again[Index].TextureIndex == Placed[Index].TextureIndex);
		CHECK(Again[Index].StartU == Placed[Index].StartU);
		CHECK(Again[Index].StartV == Placed[Index].StartV);
	}
	CHECK(CountAllocatedSlots() == Placed.Num());
	CHECK(FontCache->GetNumAtlasPages() == NumPages);

	// A flush drops every page and slot
	FontCache->RequestFlushCache(TEXT("FontCore::Atlas::FillPagesFlushRefill"));
	CHECK(FontCache->ConditionalFlushCache());
	CHECK(FontCache->GetNumAtlasPages() == 0);
	CHECK(CountAllocatedSlots() == 0);
	CHECK(!AtlasFactory->HasInk());

	// Refilling places every glyph as the first fill did
	const TArray<FShapedGlyphFontAtlasData> Refilled = Fill();
	REQUIRE(Refilled.Num() == Placed.Num());
	CHECK(FontCache->GetNumAtlasPages() == NumPages);
	for (int32 Index = 0; Index < Placed.Num(); ++Index)
	{
		CHECK(Refilled[Index].Valid);
		CHECK(Refilled[Index].TextureIndex == Placed[Index].TextureIndex);
		CHECK(Refilled[Index].StartU == Placed[Index].StartU);
		CHECK(Refilled[Index].StartV == Placed[Index].StartV);
		CHECK(Refilled[Index].USize == Placed[Index].USize);
		CHECK(Refilled[Index].VSize == Placed[Index].VSize);
	}
	CHECK(AtlasFactory->HasInk());

	FontCache->FlushCompositeFont(*Font);
}

// The font types live in FontCore but keep their /Script/SlateCore paths, so saved data and string references still find them
TEST_CASE("FontCore::ScriptPackage::TypesKeepSlateCorePath", "[FontCore][ScriptPackage]")
{
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.SlateFontInfo")) == FSlateFontInfo::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.FontOutlineSettings")) == FFontOutlineSettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.CompositeFont")) == FCompositeFont::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.FontData")) == FFontData::StaticStruct());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/SlateCore.EFontHinting")) == StaticEnum<EFontHinting>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/SlateCore.EFontRasterizationMode")) == StaticEnum<EFontRasterizationMode>());
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontFaceInterface")) == UFontFaceInterface::StaticClass());

	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/FontCore.SlateFontInfo")) == nullptr);

	UPackage* Package = FFontData::StaticStruct()->GetOutermost();
	CHECK(Package->GetFName() == FName(TEXT("/Script/SlateCore")));
	CHECK(Package->HasAnyPackageFlags(PKG_CompiledIn));

#if WITH_EDITORONLY_DATA
	// UFontBulkData only exists with editor-only data, to load font packages saved before font face assets
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontBulkData")) == UFontBulkData::StaticClass());
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FontCore.FontBulkData")) == nullptr);
	CHECK(LoadObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontBulkData")) == UFontBulkData::StaticClass());
#else
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontBulkData")) == nullptr);
#endif
}

} // namespace UE::FontCore::Tests

#endif // WITH_LOW_LEVEL_TESTS
