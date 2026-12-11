// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rendering/SlateRenderer.h"
#include "Textures/SlateAtlasProvider.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontCoreGlobals.h"
#include "Fonts/FontMeasure.h"
#include "Widgets/SWindow.h"
#include "RenderFrame.h"

DEFINE_STAT(STAT_SlatePreFullBufferTime);

FSlateDrawResult::FSlateDrawResult() = default;
FSlateDrawResult::~FSlateDrawResult() = default;
FSlateDrawResult::FSlateDrawResult(FSlateDrawResult&& Other) = default;
FSlateDrawResult& FSlateDrawResult::operator=(FSlateDrawResult&& Other) = default;

/* FSlateFontCacheProvider interface
 *****************************************************************************/

FSlateFontServices::FSlateFontServices(TSharedRef<class FFontCache> InGameThreadFontCache, TSharedRef<class FFontCache> InRenderThreadFontCache)
	: GameThreadFontCache(InGameThreadFontCache)
	, RenderThreadFontCache(InRenderThreadFontCache)
	, GameThreadFontMeasure(FSlateFontMeasure::Create(GameThreadFontCache))
	, RenderThreadFontMeasure((GameThreadFontCache == RenderThreadFontCache) ? GameThreadFontMeasure : FSlateFontMeasure::Create(RenderThreadFontCache))
{
	UE_LOGF(LogSlate, Log, "SlateFontServices - WITH_FREETYPE: %d, WITH_HARFBUZZ: %d", WITH_FREETYPE, UE::FontCore::IsHarfBuzzEnabled() ? 1 : 0);
	
	GameThreadFontCache->OnReleaseResources().AddRaw(this, &FSlateFontServices::HandleFontCacheReleaseResources);

	if (GameThreadFontCache != RenderThreadFontCache)
	{
		RenderThreadFontCache->OnReleaseResources().AddRaw(this, &FSlateFontServices::HandleFontCacheReleaseResources);
	}
}


FSlateFontServices::~FSlateFontServices()
{
	GameThreadFontCache->OnReleaseResources().RemoveAll(this);

	if (GameThreadFontCache != RenderThreadFontCache)
	{
		RenderThreadFontCache->OnReleaseResources().RemoveAll(this);
	}
}


TSharedRef<FSlateFontCache> FSlateFontServices::GetFontCache() const
{
	const ESlateTextureAtlasThreadId AtlasThreadId = GetCurrentSlateTextureAtlasThreadId();
	check(AtlasThreadId != ESlateTextureAtlasThreadId::Unknown);

	if (AtlasThreadId == ESlateTextureAtlasThreadId::Game)
	{
		return GameThreadFontCache;
	}
	else
	{
		return RenderThreadFontCache;
	}
}


TSharedRef<class FSlateFontMeasure> FSlateFontServices::GetFontMeasureService() const
{
	const ESlateTextureAtlasThreadId AtlasThreadId = GetCurrentSlateTextureAtlasThreadId();
	check(AtlasThreadId != ESlateTextureAtlasThreadId::Unknown);

	if (AtlasThreadId == ESlateTextureAtlasThreadId::Game)
	{
		return GameThreadFontMeasure;
	}
	else
	{
		return RenderThreadFontMeasure;
	}
}


void FSlateFontServices::FlushFontCache(const FString& FlushReason)
{
	const ESlateTextureAtlasThreadId AtlasThreadId = GetCurrentSlateTextureAtlasThreadId();
	check(AtlasThreadId != ESlateTextureAtlasThreadId::Unknown);

	if (AtlasThreadId == ESlateTextureAtlasThreadId::Game)
	{
		return FlushGameThreadFontCache(FlushReason);
	}
	else
	{
		return FlushRenderThreadFontCache(FlushReason);
	}
}


void FSlateFontServices::FlushGameThreadFontCache(const FString& FlushReason)
{
	GameThreadFontCache->RequestFlushCache(FlushReason);
	GameThreadFontMeasure->FlushCache();
}


void FSlateFontServices::FlushRenderThreadFontCache(const FString& FlushReason)
{
	RenderThreadFontCache->RequestFlushCache(FlushReason);
	RenderThreadFontMeasure->FlushCache();
}


void FSlateFontServices::ReleaseResources()
{
	GameThreadFontCache->ReleaseResources();

	if (GameThreadFontCache != RenderThreadFontCache)
	{
		RenderThreadFontCache->ReleaseResources();
	}
}


FOnReleaseFontResources& FSlateFontServices::OnReleaseResources()
{
	return OnReleaseResourcesDelegate;
}


void FSlateFontServices::HandleFontCacheReleaseResources(const FSlateFontCache& InFontCache)
{
	OnReleaseResourcesDelegate.Broadcast(InFontCache);
}


/* FSlateRenderer interface
 *****************************************************************************/

namespace UE::Slate::Private
{
	/**
	 * Exposes the game thread font cache as an atlas provider.
	 * The font cache does not implement ISlateAtlasProvider itself, so that the font code does not depend on Slate's renderer interfaces.
	 */
	class FFontAtlasProvider final : public ISlateAtlasProvider
	{
	public:
		/** @param InFontServices The font services member of the owning renderer, read on every call */
		explicit FFontAtlasProvider(const TSharedPtr<FSlateFontServices>& InFontServices)
			: FontServices(InFontServices)
		{
		}

		virtual int32 GetNumAtlasPages() const override
		{
			return GetFontCache().GetNumAtlasPages();
		}

		virtual FSlateShaderResource* GetAtlasPageResource(const int32 InIndex) const override
		{
			return GetFontCache().GetAtlasPageResource(InIndex);
		}

		virtual bool IsAtlasPageResourceAlphaOnly(const int32 InIndex) const override
		{
			return GetFontCache().IsAtlasPageResourceAlphaOnly(InIndex);
		}

#if WITH_ATLAS_DEBUGGING
		virtual FAtlasSlotInfo GetAtlasSlotInfoAtPosition(FIntPoint InPosition, int32 AtlasIndex) const override
		{
			const TOptional<FFontAtlasSlotInfo> FontSlotInfo = GetFontCache().GetAtlasSlotInfoAtPosition(InPosition, AtlasIndex);
			if (!FontSlotInfo.IsSet())
			{
				// The same "no slot" answer the other atlas providers give: no texture name and the default rect.
				return FAtlasSlotInfo();
			}

			FAtlasSlotInfo SlotInfo;
			SlotInfo.AtlasSlotRect = FSlateRect(
				static_cast<float>(FontSlotInfo->AtlasSlotRect.Min.X),
				static_cast<float>(FontSlotInfo->AtlasSlotRect.Min.Y),
				static_cast<float>(FontSlotInfo->AtlasSlotRect.Max.X),
				static_cast<float>(FontSlotInfo->AtlasSlotRect.Max.Y));
			SlotInfo.TextureName = FontSlotInfo->TextureName;
			return SlotInfo;
		}
#endif

	private:
		const FSlateFontCache& GetFontCache() const
		{
			return FontServices->GetGameThreadFontCache().Get();
		}

		const TSharedPtr<FSlateFontServices>& FontServices;
	};
}

FSlateRenderer::FSlateRenderer(const TSharedRef<FSlateFontServices>& InSlateFontServices)
	: SlateFontServices(InSlateFontServices)
{
	FontAtlasProvider = MakeUnique<UE::Slate::Private::FFontAtlasProvider>(SlateFontServices);

	SlateFontServices->OnReleaseResources().AddRaw(this, &FSlateRenderer::HandleFontCacheReleaseResources);
}


FSlateRenderer::~FSlateRenderer()
{
	if (SlateFontServices)
	{
		SlateFontServices->OnReleaseResources().RemoveAll(this);
	}
}


void FSlateRenderer::HandleFontCacheReleaseResources(const class FFontCache& InFontCache)
{
	FlushCommands();
}


bool FSlateRenderer::IsViewportFullscreen( const SWindow& Window ) const
{
	checkSlow( IsThreadSafeForSlateRendering() );

	bool bFullscreen = false;

	if (FPlatformProperties::SupportsWindowedMode())
	{
		if( GIsEditor)
		{
			bFullscreen = false;
		}
		else
		{
			bFullscreen = Window.GetNativeWindow()->IsFullscreenSupported() && Window.GetWindowMode() == EWindowMode::Fullscreen;

#if PLATFORM_WINDOWS
			// When we are in fullscreen mode but the user alt-tabs out we need to temporarily drop out of fullscreen while the window has lost focus, otherwise DXGI will eventually
			// forcibly throw us out of fullscreen mode with device loss and crash as typical result. By returning false here we'll trigger a mode switch to windowed when the user
			// alt-tabs, and back to fullscreen again once the window comes back in focus, through the regular path. DXGI will never need to intervene and everyone is happy.
			bFullscreen = bFullscreen && Window.GetNativeWindow()->IsForegroundWindow();
#endif
		}
	}
	else
	{
		bFullscreen = true;
	}

	return bFullscreen;
}


ISlateAtlasProvider* FSlateRenderer::GetTextureAtlasProvider()
{
	return nullptr;
}


ISlateAtlasProvider* FSlateRenderer::GetFontAtlasProvider()
{
	return FontAtlasProvider.Get();
}

void FSlateRenderer::DestroyCachedFastPathRenderingData(struct FSlateCachedFastPathRenderingData* FastPathRenderingData)
{
	check(FastPathRenderingData);
	delete FastPathRenderingData;
}

void FSlateRenderer::DestroyCachedFastPathElementData(struct FSlateCachedElementData* ElementData)
{
	check(ElementData);
	delete ElementData;
}

EPixelFormat FSlateRenderer::GetSlateRecommendedColorFormat() { return PF_B8G8R8A8; }

/* Global functions
 *****************************************************************************/

bool IsThreadSafeForSlateRendering()
{
	return ( ( GSlateLoadingThreadId != 0 ) || IsInGameThread() );
}

bool DoesThreadOwnSlateRendering()
{
	if ( IsInGameThread() )
	{
		return GSlateLoadingThreadId == 0;
	}
	else
	{
		return FPlatformTLS::GetCurrentThreadId() == GSlateLoadingThreadId;
	}
}
