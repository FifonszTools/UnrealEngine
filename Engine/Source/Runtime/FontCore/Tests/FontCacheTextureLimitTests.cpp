// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "FontCoreTestAtlas.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/SlateFontInfo.h"
#include "Misc/Paths.h"
#include "TestHarness.h"

#include <limits>

namespace UE::FontCore::Tests::TextureLimit
{

/** A non-atlased texture that keeps nothing */
class FCpuFontTexture : public IFontTexture
{
public:
	explicit FCpuFontTexture(EFontAtlasContentType InContentType)
		: ContentType(InContentType)
	{
	}

	virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
	virtual FTextureResource* GetEngineTexture() override { return nullptr; }
	virtual EFontAtlasContentType GetContentType() const override { return ContentType; }
	virtual void ReleaseRenderingResources() override {}
	virtual void GetAtlasDataCopy(TArray<uint8>& OutData) const override { OutData.Empty(); }

private:
	EFontAtlasContentType ContentType;
};

/** CPU atlas pages too small for any glyph tested here, and a count of the non-atlased textures made */
class FCountingFontAtlasFactory : public FCpuFontAtlasFactory
{
public:
	FCountingFontAtlasFactory()
		: FCpuFontAtlasFactory(16)
	{
	}

	virtual TSharedPtr<IFontTexture> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const override
	{
		++NumNonAtlasedCreated;
		return MakeShared<FCpuFontTexture>(InContentType);
	}

	mutable int32 NumNonAtlasedCreated = 0;
};

// Without FreeType no glyph renders, so the limit is never reached
#if WITH_FREETYPE
// The cache holds at most 255 textures. At the limit it must not ask the factory for a texture it then throws away:
// an RHI texture made and dropped that way is destroyed with its upload still queued.
TEST_CASE("FontCore::FontCache::NoTextureMadePastLimit", "[FontCore][FontCache]")
{
	const TSharedRef<FStandaloneCompositeFont> Font = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	const TSharedRef<FCountingFontAtlasFactory> Factory = MakeShared<FCountingFontAtlasFactory>();
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(Factory, ETextureAtlasThreadId::Game);

	constexpr int32 MaxTextures = std::numeric_limits<uint8>::max();

	// Glyphs with ink at sizes where each is larger than a page: every new glyph asks for its own texture
	int32 NumRequested = 0;
	int32 NumValid = 0;
	for (const float FontSize : { 200.0f, 210.0f, 220.0f, 230.0f })
	{
		FSlateFontInfo FontInfo(Font, FontSize);
		FontInfo.FontFallback = EFontFallback::FF_NoFallback;
		FCharacterList& CharacterList = FontCache->GetCharacterList(FontInfo, 1.0f);
		for (TCHAR Character = TEXT('!'); Character <= TEXT('~'); ++Character)
		{
			const FCharacterEntry Entry = CharacterList.GetCharacter(Character, FontInfo.FontFallback);
			++NumRequested;
			// Only glyphs of the requested font, not a fallback's
			NumValid += (Entry.Valid && Entry.Character == Character && Entry.FallbackLevel == EFontFallback::FF_NoFallback) ? 1 : 0;
		}
	}

	REQUIRE(NumRequested > MaxTextures);

	// No atlas page: every glyph is larger than one
	CHECK(Factory->CreatedAtlases.Num() == 0);
	// One texture per glyph up to the limit, and none past it
	CHECK(Factory->NumNonAtlasedCreated == MaxTextures);
	CHECK(NumValid == MaxTextures);

	FontCache->FlushCompositeFont(*Font);
}
#endif // WITH_FREETYPE

} // namespace UE::FontCore::Tests::TextureLimit

#endif // WITH_LOW_LEVEL_TESTS
