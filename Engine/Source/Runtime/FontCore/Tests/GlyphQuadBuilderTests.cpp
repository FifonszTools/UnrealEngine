// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "FontCoreTestAtlas.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/GlyphQuadBuilder.h"
#include "Fonts/SlateFontInfo.h"
#include "Misc/Paths.h"
#include "TestHarness.h"

namespace UE::FontCore::Tests::GlyphQuadBuilder
{

/** Roboto-Regular.ttf at 24 pt, which is 32 px/em: a font unit is 1/64 px */
constexpr float PixelsPerUnit = 32.0f / 2048.0f;
/** hhea ascent of Roboto, in font units */
constexpr int32 RobotoAscent = 1900;

/** One call of the LayoutCharacters sink */
struct FCharacterCall
{
	TCHAR Character;
	int16 XAdvance;
	uint8 TextureIndex;
	bool bValid;
	bool bIsWhitespace;
	float LineX;
	float PosY;
	UE::Font::FGlyphQuad Quad;
};

/** A font cache with Roboto alone, on CPU atlas pages, and no fallback font */
struct FFixture
{
	explicit FFixture(uint32 AtlasSize = 512, float FontSize = 24.0f)
		: Font(MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad))
		, FontInfo(Font, FontSize)
		, AtlasFactory(MakeShared<FCpuFontAtlasFactory>(AtlasSize))
		, FontCache(MakeShared<FFontCache>(AtlasFactory, ETextureAtlasThreadId::Game))
		, InvAtlasSize(1.0f / AtlasSize)
	{
		FontInfo.FontFallback = EFontFallback::FF_NoFallback;
	}

	~FFixture()
	{
		FontCache->FlushCompositeFont(*Font);
	}

	FCharacterList& GetCharacterList()
	{
		return FontCache->GetCharacterList(FontInfo, 1.0f);
	}

	/** Lays out Text with LayoutCharacters and records every sink call */
	FVector2D Layout(FStringView Text, const FVector2D& Scale, float HorizSpacingAdjust, TArray<FCharacterCall>& OutCalls)
	{
		FCharacterList& CharacterList = GetCharacterList();
		const float ScaledMaxHeight = CharacterList.GetMaxHeight() * Scale.Y;
		return UE::Font::LayoutCharacters(CharacterList, Text, FontInfo.FontFallback, Scale, HorizSpacingAdjust,
			[&](const FCharacterEntry& Entry, bool bIsWhitespace, float LineX, float PosY)
			{
				FCharacterCall& Call = OutCalls.AddDefaulted_GetRef();
				Call.Character = Entry.Character;
				Call.XAdvance = Entry.XAdvance;
				Call.TextureIndex = Entry.TextureIndex;
				Call.bValid = Entry.Valid;
				Call.bIsWhitespace = bIsWhitespace;
				Call.LineX = LineX;
				Call.PosY = PosY;
				Call.Quad = UE::Font::FGlyphQuad::Make(Entry, InvAtlasSize, InvAtlasSize, Scale, ScaledMaxHeight);
			});
	}

	/** The kerning that LayoutCharacters applies between two characters, at Scale.X */
	int32 GetScaledKerning(TCHAR First, TCHAR Second, double ScaleX)
	{
		FCharacterList& CharacterList = GetCharacterList();
		const FCharacterEntry FirstEntry = CharacterList.GetCharacter(First, FontInfo.FontFallback);
		const FCharacterEntry SecondEntry = CharacterList.GetCharacter(Second, FontInfo.FontFallback);
		return static_cast<int32>(CharacterList.GetKerning(FirstEntry, SecondEntry) * ScaleX);
	}

	int16 GetAdvance(TCHAR Char)
	{
		return GetCharacterList().GetCharacter(Char, FontInfo.FontFallback).XAdvance;
	}

	TSharedRef<FStandaloneCompositeFont> Font;
	FSlateFontInfo FontInfo;
	TSharedRef<FCpuFontAtlasFactory> AtlasFactory;
	TSharedRef<FFontCache> FontCache;
	float InvAtlasSize;
};

// Each character is placed at the advance of the one before plus their kerning, at the scale and spacing asked for.
// Catches lost or doubled kerning and spacing, which shows as letter-spacing changes in all canvas text.
TEST_CASE("FontCore::GlyphQuadBuilder::KerningAndSpacing", "[FontCore]")
{
	FFixture Fixture;
	REQUIRE(FPaths::FileExists(Fixture.Font->DefaultTypeface.Fonts[0].Font.GetFontFilename()));

	// Roboto kerns A,V by -87 units, which is -1.36 px
	const int32 KerningAV = Fixture.GetScaledKerning(TEXT('A'), TEXT('V'), 1.0);
	CHECK(KerningAV < 0);

	SECTION("Scale 1")
	{
		TArray<FCharacterCall> Calls;
		const FVector2D DrawnSize = Fixture.Layout(TEXT("AV"), FVector2D(1.0, 1.0), 0.0f, Calls);
		REQUIRE(Calls.Num() == 2);
		CHECK(Calls[0].Character == TEXT('A'));
		CHECK(Calls[0].LineX == 0.0f);
		CHECK(Calls[1].LineX == static_cast<float>(Calls[0].XAdvance + KerningAV));
		CHECK(Calls[0].PosY == 0.0f);
		CHECK(Calls[1].PosY == 0.0f);
		CHECK(DrawnSize.X == Calls[1].LineX + Calls[1].XAdvance);
		CHECK(DrawnSize.Y == Fixture.GetCharacterList().GetMaxHeight());
	}

	SECTION("Scale 2 and spacing 3")
	{
		TArray<FCharacterCall> Calls;
		const FVector2D DrawnSize = Fixture.Layout(TEXT("AV"), FVector2D(2.0, 2.0), 3.0f, Calls);
		REQUIRE(Calls.Num() == 2);
		const int32 ScaledKerningAV = Fixture.GetScaledKerning(TEXT('A'), TEXT('V'), 2.0);
		CHECK(Calls[1].LineX == static_cast<float>(ScaledKerningAV + Calls[0].XAdvance * 2 + 6));
		CHECK(DrawnSize.X == Calls[1].LineX + Calls[1].XAdvance * 2 + 6);
		CHECK(DrawnSize.Y == Fixture.GetCharacterList().GetMaxHeight() * 2);
	}
}

// '\n' moves down a line and back to the start. The first character after leading newlines kerns with U+0000,
// and a character after a newline kerns with the last character of the line before.
// Catches wrong line heights and the entry lookup of U+0000 reading a stale entry.
TEST_CASE("FontCore::GlyphQuadBuilder::Newlines", "[FontCore]")
{
	FFixture Fixture;
	const float MaxHeight = Fixture.GetCharacterList().GetMaxHeight();

	SECTION("Only a newline")
	{
		TArray<FCharacterCall> Calls;
		const FVector2D DrawnSize = Fixture.Layout(TEXT("\n"), FVector2D(1.0, 1.0), 0.0f, Calls);
		CHECK(Calls.Num() == 0);
		CHECK(DrawnSize.X == 0.0);
		CHECK(DrawnSize.Y == MaxHeight * 2);
	}

	SECTION("Leading newline, then two lines")
	{
		TArray<FCharacterCall> Calls;
		const FVector2D DrawnSize = Fixture.Layout(TEXT("\nAV\nV"), FVector2D(1.0, 1.0), 0.0f, Calls);
		REQUIRE(Calls.Num() == 3);

		CHECK(Calls[0].Character == TEXT('A'));
		CHECK(Calls[0].bValid);
		CHECK(Calls[0].LineX == static_cast<float>(Fixture.GetScaledKerning(TCHAR(0), TEXT('A'), 1.0)));
		CHECK(Calls[0].PosY == MaxHeight);

		CHECK(Calls[1].LineX == static_cast<float>(Calls[0].LineX + Calls[0].XAdvance + Fixture.GetScaledKerning(TEXT('A'), TEXT('V'), 1.0)));
		CHECK(Calls[1].PosY == MaxHeight);

		CHECK(Calls[2].Character == TEXT('V'));
		CHECK(Calls[2].LineX == static_cast<float>(Fixture.GetScaledKerning(TEXT('V'), TEXT('V'), 1.0)));
		CHECK(Calls[2].PosY == MaxHeight * 2);

		CHECK(DrawnSize.X == Calls[1].LineX + Calls[1].XAdvance);
		CHECK(DrawnSize.Y == MaxHeight * 3);
	}
}

// Whitespace reaches the sink, flagged, and advances the pen without kerning of its own.
// Catches spaces drawn as boxes or spaces that take no room.
TEST_CASE("FontCore::GlyphQuadBuilder::Whitespace", "[FontCore]")
{
	FFixture Fixture;

	TArray<FCharacterCall> Calls;
	Fixture.Layout(TEXT("A B"), FVector2D(1.0, 1.0), 0.0f, Calls);
	REQUIRE(Calls.Num() == 3);
	CHECK(!Calls[0].bIsWhitespace);
	CHECK(Calls[1].bIsWhitespace);
	CHECK(!Calls[2].bIsWhitespace);

	CHECK(Calls[1].XAdvance > 0);
	CHECK(Calls[1].LineX == static_cast<float>(Calls[0].XAdvance));
	CHECK(Calls[2].LineX == static_cast<float>(Calls[0].XAdvance + Calls[1].XAdvance + Fixture.GetScaledKerning(TEXT(' '), TEXT('B'), 1.0)));
}

// A quad's top is the line top plus the baseline minus the glyph's height above it, and A sits on the baseline.
// The baseline is Roboto's ascent below the line top. Effect offsets move the quad and nothing else.
// Catches glyphs bouncing vertically, and shadows or outlines drawn off their glyph.
TEST_CASE("FontCore::GlyphQuadBuilder::Baseline", "[FontCore]")
{
	FFixture Fixture;

	TArray<FCharacterCall> Calls;
	Fixture.Layout(TEXT("A"), FVector2D(1.0, 1.0), 0.0f, Calls);
	REQUIRE(Calls.Num() == 1);
	const UE::Font::FGlyphQuad& Quad = Calls[0].Quad;

	CHECK(FMath::Abs(Quad.BaselineY - RobotoAscent * PixelsPerUnit) <= 1.0);

	const FVector2D DrawPos(10.0, 20.0);
	const FVector4f Rect = Quad.GetRect(DrawPos, FVector2f::ZeroVector, Calls[0].LineX, Calls[0].PosY, FVector2D(1.0, 1.0), 1.0f);
	const float Baseline = DrawPos.Y + Quad.BaselineY;
	constexpr float Tolerance = 0.001f;
	CHECK(FMath::IsNearlyEqual(Rect.Y, Baseline - Quad.VerticalOffset, Tolerance));
	CHECK(FMath::Abs(Rect.W - Baseline) <= 1.0f);
	CHECK(FMath::IsNearlyEqual(Rect.X, static_cast<float>(DrawPos.X + Quad.HorizontalOffset), Tolerance));
	CHECK(FMath::IsNearlyEqual(Rect.Z - Rect.X, Quad.SizeX, Tolerance));

	const FVector4f ShadowRect = Quad.GetRect(DrawPos, FVector2f(2.0f, 3.0f), Calls[0].LineX, Calls[0].PosY, FVector2D(1.0, 1.0), 1.0f);
	CHECK(FMath::IsNearlyEqual(ShadowRect.X, Rect.X + 2.0f, Tolerance));
	CHECK(FMath::IsNearlyEqual(ShadowRect.Y, Rect.Y + 3.0f, Tolerance));
	CHECK(FMath::IsNearlyEqual(ShadowRect.Z, Rect.Z + 2.0f, Tolerance));
	CHECK(FMath::IsNearlyEqual(ShadowRect.W, Rect.W + 3.0f, Tolerance));

	// The texels of the quad are those of its atlas slot
	CHECK(Quad.U0 >= 0.0f);
	CHECK(Quad.V0 >= 0.0f);
	CHECK(Quad.U1 <= 1.0f);
	CHECK(Quad.V1 <= 1.0f);
	CHECK(Quad.U1 > Quad.U0);
	CHECK(Quad.V1 > Quad.V0);
}

// The shaped path and the character path place the same text at the same pen positions and quads.
// Catches the two paths of canvas text drifting apart.
TEST_CASE("FontCore::GlyphQuadBuilder::ShapedMatchesCharacters", "[FontCore]")
{
	FFixture Fixture;
	const FString Text = TEXT("AVE fig");

	TArray<FCharacterCall> CharacterCalls;
	const FVector2D CharacterSize = Fixture.Layout(Text, FVector2D(1.0, 1.0), 0.0f, CharacterCalls);
	TArray<FCharacterCall> VisibleCharacterCalls = CharacterCalls.FilterByPredicate([](const FCharacterCall& Call) { return !Call.bIsWhitespace; });

	const FShapedGlyphSequenceRef Shaped = Fixture.FontCache->ShapeBidirectionalText(Text, Fixture.FontInfo, 1.0f, TextBiDi::ETextDirection::LeftToRight, ETextShapingMethod::KerningOnly);
	const float ScaledMaxHeight = Shaped->GetMaxTextHeight();
	const float ScaledBaseline = Shaped->GetTextBaseline();

	struct FShapedCall
	{
		float LineX;
		FVector4f Rect;
	};
	TArray<FShapedCall> ShapedCalls;
	const FVector2D ShapedSize = UE::Font::LayoutShapedGlyphs(*Fixture.FontCache, *Shaped, FVector2D(1.0, 1.0), 0.0f,
		[&](const FShapedGlyphEntry& Glyph, const FShapedGlyphFontAtlasData& AtlasData, float LineX, float PosY)
		{
			const UE::Font::FGlyphQuad Quad = UE::Font::FGlyphQuad::Make(Glyph, AtlasData, Fixture.InvAtlasSize, Fixture.InvAtlasSize, FVector2D(1.0, 1.0), ScaledMaxHeight, ScaledBaseline);
			ShapedCalls.Add({ LineX, Quad.GetRect(FVector2D::ZeroVector, FVector2f::ZeroVector, LineX, PosY, FVector2D(1.0, 1.0), 1.0f) });
		});

	REQUIRE(ShapedCalls.Num() > 0);
	REQUIRE(ShapedCalls.Num() == VisibleCharacterCalls.Num());
	for (int32 Index = 0; Index < ShapedCalls.Num(); ++Index)
	{
		const FCharacterCall& Call = VisibleCharacterCalls[Index];
		const FVector4f CharacterRect = Call.Quad.GetRect(FVector2D::ZeroVector, FVector2f::ZeroVector, Call.LineX, Call.PosY, FVector2D(1.0, 1.0), 1.0f);
		CAPTURE(Index);
		CHECK(FMath::Abs(ShapedCalls[Index].LineX - Call.LineX) <= 1.0f);
		CHECK(FMath::Abs(ShapedCalls[Index].Rect.X - CharacterRect.X) <= 1.0f);
		CHECK(FMath::Abs(ShapedCalls[Index].Rect.Z - CharacterRect.Z) <= 1.0f);
		CHECK(FMath::Abs(ShapedCalls[Index].Rect.Y - CharacterRect.Y) <= 1.0f);
		CHECK(FMath::Abs(ShapedCalls[Index].Rect.W - CharacterRect.W) <= 1.0f);
	}
	CHECK(FMath::Abs(ShapedSize.X - CharacterSize.X) <= 1.0);
	CHECK(ShapedSize.Y == ScaledMaxHeight);
	CHECK(FMath::Abs(ShapedSize.X - Shaped->GetMeasuredWidth()) <= 1.0);
}

// Text that fills one atlas page goes on to another, and every glyph names the page its quad samples.
// Catches glyphs drawn from the wrong page, which shows as garbage glyphs.
TEST_CASE("FontCore::GlyphQuadBuilder::PageIndex", "[FontCore]")
{
	// 128 px pages at 48 pt: a page holds a few glyphs only
	FFixture Fixture(128, 48.0f);

	TArray<FCharacterCall> Calls;
	Fixture.Layout(TEXT("ABCDEFGHIJKLMNOPQRSTUVWXYZ"), FVector2D(1.0, 1.0), 0.0f, Calls);
	REQUIRE(Calls.Num() == 26);

	TSet<uint8> Pages;
	for (const FCharacterCall& Call : Calls)
	{
		const int32 CharCode = Call.Character;
		CAPTURE(CharCode);
		REQUIRE(Call.bValid);
		Pages.Add(Call.TextureIndex);

		// The page is one the factory made, and the quad stays inside it
		const IFontTexture* const Page = Fixture.FontCache->GetFontTexture(Call.TextureIndex);
		const bool bIsFactoryPage = Fixture.AtlasFactory->CreatedAtlases.ContainsByPredicate([Page](const TWeakPtr<FCpuFontAtlas>& Atlas) { return Atlas.Pin().Get() == Page; });
		CHECK(bIsFactoryPage);
		CHECK(Call.Quad.U0 >= 0.0f);
		CHECK(Call.Quad.V0 >= 0.0f);
		CHECK(Call.Quad.U1 <= 1.0f);
		CHECK(Call.Quad.V1 <= 1.0f);
	}
	CHECK(Pages.Num() >= 2);
}

}

#endif // WITH_LOW_LEVEL_TESTS
