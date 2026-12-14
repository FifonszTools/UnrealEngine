// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "EngineFontServices.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontAtlasRHI.h"
#include "Fonts/FontCache.h"
#include "Fonts/SlateFontInfo.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "RenderingThread.h"
#include "Tests/TestHarnessAdapter.h"
#include "TextureResource.h"

namespace UE::Engine::Fonts::Private
{

/** Caches 'A' of Roboto in FontCache. Returns the page that holds it, or null when the font cannot render it. */
static IFontTexture* CacheGlyph(FFontCache& FontCache, const TSharedRef<FStandaloneCompositeFont>& CompositeFont)
{
	FSlateFontInfo FontInfo(CompositeFont, 24.0f);
	// No fallback: characters missing from the font are not looked up in the last resort font
	FontInfo.FontFallback = EFontFallback::FF_NoFallback;
	const FCharacterEntry Entry = FontCache.GetCharacterList(FontInfo, 1.0f).GetCharacter(TEXT('A'), FontInfo.FontFallback);
	return Entry.Valid ? FontCache.GetFontTexture(Entry.TextureIndex) : nullptr;
}

} // namespace UE::Engine::Fonts::Private

namespace UE::Engine::Fonts
{

// A page of the RHI font atlas gets its RHI texture when the cache updates, and loses it when the cache releases its resources.
// Catches a page that never reaches the RHI (text drawn from an empty texture) or one that keeps its RHI texture after release.
TEST_CASE_NAMED(FontAtlasRHILifecycle, "UE::Engine::Fonts::AtlasRHI::Lifecycle", "[Engine][Fonts][EngineFilter]")
{
	const FString FontFilename = FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	if (!IFileManager::Get().FileExists(*FontFilename))
	{
		WARN(TEXT("Missing test font Slate/Fonts/Roboto-Regular.ttf in the engine content."));
		return;
	}
	const TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FontFilename, EFontHinting::Default, EFontLoadingPolicy::LazyLoad);

	// The renderer-free factory, as a renderer without Slate uses it
	const TSharedRef<FFontAtlasRHIFactory> Factory = MakeShared<FFontAtlasRHIFactory>(FFontAtlasSizes{ 256, 256, 256 }, false);
	const TSharedRef<FFontCache> FontCache = MakeShared<FFontCache>(Factory, ETextureAtlasThreadId::Game);

	IFontTexture* const Page = Private::CacheGlyph(*FontCache, CompositeFont);
	if (Page == nullptr)
	{
		// For example without FreeType
		WARN(TEXT("The test font could not render 'A'."));
		return;
	}
	CHECK(Page->GetSlateTexture() == nullptr);
	CHECK(Page->GetContentType() == EFontAtlasContentType::Alpha);

	FTextureResource* const Texture = Page->GetEngineTexture();
	REQUIRE(Texture != nullptr);
	CHECK(Texture->GetSizeX() == 256);
	CHECK(Texture->GetSizeY() == 256);

	FontCache->UpdateCache();
	FlushRenderingCommands();
	CHECK(Texture->IsInitialized());
	CHECK(Texture->TextureRHI.IsValid());
	if (Texture->TextureRHI.IsValid())
	{
		CHECK(Texture->TextureRHI->GetFormat() == FFontAtlasTextureResource::GetPixelFormat(EFontAtlasContentType::Alpha));
	}

	FontCache->ReleaseResources();
	FlushRenderingCommands();
	CHECK(!Texture->IsInitialized());
	CHECK(!Texture->TextureRHI.IsValid());

	FontCache->FlushCompositeFont(*CompositeFont);
}

// The engine's runtime font cache, made by the Slate RHI renderer, hands out pages that hold an RHI texture once the cache updates.
// Catches the Slate renderer's wrapper losing the RHI texture that canvas text draws with.
TEST_CASE_NAMED(FontAtlasRHIEngineFontCache, "UE::Engine::Fonts::AtlasRHI::EngineFontCache", "[Engine][Fonts][EngineFilter]")
{
	if (!FApp::CanEverRender())
	{
		// With -nullrhi, Slate's null renderer makes the font pages, and they hold no RHI texture
		WARN(TEXT("Needs an RHI: run without -nullrhi."));
		return;
	}

	TSharedPtr<FSlateFontCache> FontCache = FEngineFontServices::IsInitialized() ? FEngineFontServices::Get().GetFontCache() : nullptr;
	if (!FontCache.IsValid())
	{
		WARN(TEXT("No runtime font cache to test."));
		return;
	}

	const FString FontFilename = FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	if (!IFileManager::Get().FileExists(*FontFilename))
	{
		WARN(TEXT("Missing test font Slate/Fonts/Roboto-Regular.ttf in the engine content."));
		return;
	}
	const TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FontFilename, EFontHinting::Default, EFontLoadingPolicy::LazyLoad);

	IFontTexture* const Page = Private::CacheGlyph(*FontCache, CompositeFont);
	if (Page == nullptr)
	{
		WARN(TEXT("The test font could not render 'A'."));
		return;
	}

	FTextureResource* const Texture = Page->GetEngineTexture();
	REQUIRE(Texture != nullptr);

	FontCache->UpdateCache();
	FlushRenderingCommands();
	CHECK(Texture->TextureRHI.IsValid());

	FontCache->FlushCompositeFont(*CompositeFont);
}

} // namespace UE::Engine::Fonts

#endif // WITH_TESTS
