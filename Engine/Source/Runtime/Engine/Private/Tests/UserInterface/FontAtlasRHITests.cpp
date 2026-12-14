// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "EngineFontServices.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontAtlasRHI.h"
#include "Fonts/FontCache.h"
#include "Fonts/SlateFontInfo.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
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

namespace Private
{

enum class EWithoutWaitCase
{
	FlushAndReuse,
	Destroy,
};

// Caches glyphs with their uploads queued, then flushes or destroys the cache before the rendering thread runs any of them
static void RunCacheWithoutWait(EWithoutWaitCase Case)
{
	const FString FontFilename = FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf");
	if (!IFileManager::Get().FileExists(*FontFilename))
	{
		WARN(TEXT("Missing test font Slate/Fonts/Roboto-Regular.ttf in the engine content."));
		return;
	}
	const TSharedRef<FStandaloneCompositeFont> CompositeFont = MakeShared<FStandaloneCompositeFont>(TEXT("Regular"), FontFilename, EFontHinting::Default, EFontLoadingPolicy::LazyLoad);

	// Small pages, and textures of their own for glyphs larger than a page
	const TSharedRef<FFontAtlasRHIFactory> Factory = MakeShared<FFontAtlasRHIFactory>(FFontAtlasSizes{ 128, 128, 128 }, true);
	TSharedPtr<FFontCache> FontCache = MakeShared<FFontCache>(Factory, ETextureAtlasThreadId::Game);

	// Holds the rendering thread until the cache is flushed or destroyed, so the commands are still queued then.
	// Without a rendering thread the commands run as they are queued, and nothing is held.
	FEvent* RenderingThreadGate = GIsThreadedRendering ? FPlatformProcess::GetSynchEventFromPool(true) : nullptr;
	if (RenderingThreadGate)
	{
		ENQUEUE_RENDER_COMMAND(FontAtlasRHITestGate)([RenderingThreadGate](FRHICommandListImmediate&)
		{
			RenderingThreadGate->Wait();
		});
	}
	const auto OpenGate = [&RenderingThreadGate]()
	{
		if (RenderingThreadGate)
		{
			RenderingThreadGate->Trigger();
			FlushRenderingCommands();
			FPlatformProcess::ReturnSynchEventToPool(RenderingThreadGate);
			RenderingThreadGate = nullptr;
		}
	};
	// A failed REQUIRE leaves the test early: the rendering thread must not stay held
	ON_SCOPE_EXIT { OpenGate(); };

	// Every glyph is written while the upload of the ones before it is still queued.
	// Counts only glyphs of the requested font, not a fallback's.
	const auto CacheGlyphs = [&FontCache, &CompositeFont](float FontSize, FStringView Characters)
	{
		FSlateFontInfo FontInfo(CompositeFont, FontSize);
		FontInfo.FontFallback = EFontFallback::FF_NoFallback;
		FCharacterList& CharacterList = FontCache->GetCharacterList(FontInfo, 1.0f);
		int32 NumValid = 0;
		for (const TCHAR Character : Characters)
		{
			const FCharacterEntry Entry = CharacterList.GetCharacter(Character, FontInfo.FontFallback);
			const bool bRequestedGlyph = Entry.Valid && Entry.Character == Character && Entry.FallbackLevel == EFontFallback::FF_NoFallback
				&& Entry.GlyphIndex != 0 && Entry.USize > 0 && Entry.VSize > 0;
			NumValid += bRequestedGlyph ? 1 : 0;
			FontCache->UpdateCache();
		}
		return NumValid;
	};

	REQUIRE(CacheGlyphs(24.0f, TEXTVIEW("ABCDEFGHIJKLMNOPQRSTUVWXYZ")) == 26);
	// Larger than a page: non-atlased textures
	REQUIRE(CacheGlyphs(200.0f, TEXTVIEW("AB")) == 2);

	if (Case == EWithoutWaitCase::FlushAndReuse)
	{
		FontCache->RequestFlushCache(TEXT("FlushWithoutWait test"));
		CHECK(FontCache->ConditionalFlushCache());
		CHECK(CacheGlyphs(24.0f, TEXTVIEW("abc")) == 3);
		OpenGate();

		const FSlateFontInfo FontInfo(CompositeFont, 24.0f);
		const FCharacterEntry Entry = FontCache->GetCharacterList(FontInfo, 1.0f).GetCharacter(TEXT('a'), EFontFallback::FF_NoFallback);
		REQUIRE(Entry.Valid);
		FTextureResource* const Texture = FontCache->GetFontTexture(Entry.TextureIndex)->GetEngineTexture();
		REQUIRE(Texture != nullptr);
		CHECK(Texture->TextureRHI.IsValid());
	}
	else
	{
		FontCache->ReleaseResources();
	}

	FontCache->FlushCompositeFont(*CompositeFont);
	FontCache.Reset();
	OpenGate();
	// The gate may have opened earlier: run the commands that delete the pages before the test ends
	FlushRenderingCommands();
}

} // namespace Private

// A renderer without Slate has no release listener that waits for the rendering thread. Flushing its cache while page
// uploads are queued must not free a texture those commands still use, and the cache must work again after.
// Catches a use after free or a "FRenderResource was deleted without being released" fatal at the next flush.
TEST_CASE_NAMED(FontAtlasRHIFlushWithoutWait, "UE::Engine::Fonts::AtlasRHI::FlushWithoutWait", "[Engine][Fonts][EngineFilter]")
{
	Private::RunCacheWithoutWait(Private::EWithoutWaitCase::FlushAndReuse);
}

// As FlushWithoutWait, for releasing and destroying the cache while its uploads are queued
TEST_CASE_NAMED(FontAtlasRHIDestroyWithoutWait, "UE::Engine::Fonts::AtlasRHI::DestroyWithoutWait", "[Engine][Fonts][EngineFilter]")
{
	Private::RunCacheWithoutWait(Private::EWithoutWaitCase::Destroy);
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
