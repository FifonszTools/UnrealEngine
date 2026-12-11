// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Fonts/CompositeFont.h"
#include "Fonts/FontBulkData.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontCacheGeneration.h"
#include "Fonts/FontCoreGlobals.h"
#include "Fonts/FontFaceInterface.h"
#include "Fonts/LegacyFontInfoCache.h"
#include "Fonts/SlateFontInfo.h"
#include "Misc/Paths.h"
#include "TestHarness.h"
#include "Tests/EnsureScope.h"
#include "UObject/Package.h"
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
	virtual FIntPoint GetAtlasSize(EFontAtlasContentType InContentType) const override
	{
		return FIntPoint(512, 512);
	}

	virtual TSharedRef<FFontAtlas> CreateFontAtlas(EFontAtlasContentType InContentType) const override
	{
		TSharedRef<FCpuFontAtlas> Atlas = MakeShared<FCpuFontAtlas>(512, 512, InContentType, ETextureAtlasPaddingStyle::DilateBorder);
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
	const uint32 GenerationBeforeFlush = UE::Slate::GetFontCacheGeneration();
	FontCache->RequestFlushCache(TEXT("FontCore::Text::LoadShapeRasterizeFlush"));
	CHECK(FontCache->ConditionalFlushCache());
	CHECK(UE::Slate::GetFontCacheGeneration() != GenerationBeforeFlush);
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

// The font types live in FontCore but keep their /Script/SlateCore paths, so saved data and string references still find them
TEST_CASE("FontCore::ScriptPackage::TypesKeepSlateCorePath", "[FontCore][ScriptPackage]")
{
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.SlateFontInfo")) == FSlateFontInfo::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.FontOutlineSettings")) == FFontOutlineSettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.CompositeFont")) == FCompositeFont::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/SlateCore.FontData")) == FFontData::StaticStruct());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/SlateCore.EFontHinting")) == StaticEnum<EFontHinting>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/SlateCore.EFontRasterizationMode")) == StaticEnum<EFontRasterizationMode>());
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontBulkData")) == UFontBulkData::StaticClass());
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontFaceInterface")) == UFontFaceInterface::StaticClass());

	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/FontCore.SlateFontInfo")) == nullptr);
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FontCore.FontBulkData")) == nullptr);

	UPackage* Package = UFontBulkData::StaticClass()->GetOutermost();
	CHECK(Package->GetFName() == FName(TEXT("/Script/SlateCore")));
	CHECK(Package->HasAnyPackageFlags(PKG_CompiledIn));
	CHECK(LoadObject<UClass>(nullptr, TEXT("/Script/SlateCore.FontBulkData")) == UFontBulkData::StaticClass());
}

} // namespace UE::FontCore::Tests

#endif // WITH_LOW_LEVEL_TESTS
