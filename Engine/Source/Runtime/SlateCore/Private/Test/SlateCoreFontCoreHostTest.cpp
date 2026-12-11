// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "Fonts/FontCacheGeneration.h"
#include "Fonts/IFontCoreHost.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "SlateCoreTestHelpers.h"

CSV_DECLARE_CATEGORY_MODULE_EXTERN(SLATECORE_API, Slate);

// The font code calls Slate only through the host in Fonts/IFontCoreHost.h, and Slate sees the font cache's atlas pages
// only through the renderer's font atlas provider. This test covers both seams.

namespace UE::Slate::Test::FontCoreHost
{
	/** Font atlas that never reaches a renderer. */
	class FTestFontAtlas : public FSlateFontAtlas
	{
	public:
		using FSlateFontAtlas::FSlateFontAtlas;

		virtual FSlateShaderResource* GetSlateTexture() const override { return nullptr; }
		virtual FTextureResource* GetEngineTexture() override { return nullptr; }
		virtual void ConditionalUpdateTexture() override {}
		virtual void ReleaseResources() override {}
	};

	class FTestFontAtlasFactory : public ISlateFontAtlasFactory
	{
	public:
		virtual FIntPoint GetAtlasSize(ESlateFontAtlasContentType InContentType) const override
		{
			return FIntPoint(256, 256);
		}

		virtual TSharedRef<FSlateFontAtlas> CreateFontAtlas(ESlateFontAtlasContentType InContentType) const override
		{
			return MakeShared<FTestFontAtlas>(256, 256, InContentType, ESlateTextureAtlasPaddingStyle::DilateBorder);
		}

		virtual TSharedPtr<ISlateFontTexture> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, ESlateFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const override
		{
			return nullptr;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreFontCoreHostTest, "Slate.Core.Fonts.FontCoreHost", UE::Slate::Test::CoreHelpers::TestFlags)
bool FSlateCoreFontCoreHostTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::FontCoreHost;

	// SlateCore registers its host from a static initializer, whether or not the module was started. The answers below
	// come from Slate's implementation, not from the one used when nothing is registered.
	UE::FontCore::IFontCoreHost& Host = UE::FontCore::GetFontCoreHost();
	TestEqual(TEXT("The shared break iterator setting comes from Slate"), Host.UseSharedBreakIterator(), GSlateUseSharedBreakIterator);
	if (FSlateApplicationBase::IsInitialized())
	{
		// The same call the font code makes when asynchronously loaded faces complete.
		TestTrue(TEXT("Slate invalidates its text layouts when it is running"), Host.InvalidateTextLayouts());
	}
#if CSV_PROFILER_STATS
	TestEqual(TEXT("The font stats are in the Slate CSV category"), Host.GetCsvCategoryIndex(), uint32(CSV_CATEGORY_INDEX(Slate)));
#endif

	// A font cache of its own flushes with the registered host in place (the flush call runs on the game thread).
	// The host is shared by every font cache and read from worker threads, so the test does not replace it.
	{
		TSharedRef<FSlateFontCache> FontCache = MakeShared<FSlateFontCache>(MakeShared<FTestFontAtlasFactory>(), ESlateTextureAtlasThreadId::Game);
		const uint32 GenerationBeforeFlush = UE::FontCore::GetFontCacheGeneration();
		FontCache->RequestFlushCache(TEXT("Slate.Core.Fonts.FontCoreHost test"));
		TestTrue(TEXT("The game thread font cache flushes"), FontCache->ConditionalFlushCache());
		TestNotEqual(TEXT("A flush moves the font cache generation"), UE::FontCore::GetFontCacheGeneration(), GenerationBeforeFlush);
		TestEqual(TEXT("An empty font cache has no atlas pages"), FontCache->GetNumAtlasPages(), 0);
	}

	// The renderer's font atlas provider reports the game thread font cache's pages.
	FSlateRenderer* Renderer = FSlateApplicationBase::IsInitialized() ? FSlateApplicationBase::Get().GetRenderer() : nullptr;
	if (!Renderer)
	{
		AddWarning(TEXT("No Slate renderer, the font atlas provider cannot be tested."));
		return true;
	}

	ISlateAtlasProvider* FontAtlasProvider = Renderer->GetFontAtlasProvider();
	if (!TestNotNull(TEXT("The renderer has a font atlas provider"), FontAtlasProvider))
	{
		return true;
	}

	const FSlateFontCache& GameThreadFontCache = Renderer->GetFontServices()->GetGameThreadFontCache().Get();
	const int32 NumPages = FontAtlasProvider->GetNumAtlasPages();
	TestEqual(TEXT("The provider reports the font cache's page count"), NumPages, GameThreadFontCache.GetNumAtlasPages());
	for (int32 PageIndex = 0; PageIndex < NumPages; ++PageIndex)
	{
		TestEqual(TEXT("The provider reports the font cache's page resource"), FontAtlasProvider->GetAtlasPageResource(PageIndex), GameThreadFontCache.GetAtlasPageResource(PageIndex));
		TestEqual(TEXT("The provider reports the font cache's page format"), FontAtlasProvider->IsAtlasPageResourceAlphaOnly(PageIndex), GameThreadFontCache.IsAtlasPageResourceAlphaOnly(PageIndex));
	}

#if WITH_ATLAS_DEBUGGING
	// A page index past the end has no slot, and gets the same "no slot" answer as the other atlas providers.
	const FAtlasSlotInfo NoSlotInfo = FontAtlasProvider->GetAtlasSlotInfoAtPosition(FIntPoint(1, 1), NumPages);
	TestTrue(TEXT("No slot has no texture name"), NoSlotInfo.TextureName.IsNone());
	TestFalse(TEXT("No slot is the default slot info"), NoSlotInfo != FAtlasSlotInfo());
#endif

	return true;
}

#endif // WITH_AUTOMATION_WORKER
