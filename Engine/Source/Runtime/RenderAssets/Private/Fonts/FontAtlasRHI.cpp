// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/FontAtlasRHI.h"
#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DelayedAutoRegister.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"

namespace UE::RenderAssets::Private
{

// The threads that own the font cache's pages: the game thread, the Slate loading thread while it runs, or the
// rendering thread for a font cache it owns (ETextureAtlasThreadId::Render, as in Layer1Project)
static bool IsThreadSafeForFontRendering()
{
	return GSlateLoadingThreadId != 0 || IsInGameThread() || IsInRenderingThread();
}

/**
 * Font textures that no page or texture uses any more, waiting to be released and deleted.
 *
 * RDG passes that run in parallel tasks and RHI thread commands can read a page's texture resource (TextureRHI, the
 * samplers) after the rendering thread has moved past the commands that recorded them. A retired resource keeps its
 * texture and samplers until the RHI thread has passed a fence queued after those commands, and at least until the
 * end of the frame it was retired in; then the rendering thread releases and deletes it.
 *
 * The fence covers what reads the resource itself: RDG pass lambdas and RHI thread lambdas, which the RHI thread runs
 * only after their recording has finished. Translated RHI commands hold the FRHITexture, whose deletion the RHI defers.
 *
 * Rendering thread only, apart from Retire and the binding to OnEndFrameRT. Resources still waiting when the RHI shuts
 * down are released by FRenderResource::ReleaseRHIForAllResources and not deleted.
 */
class FRetiredFontTextures
{
public:
	/** Hands Resource over; any thread. The command runs after every command queued before it that uses Resource. */
	static void Retire(TUniquePtr<FFontAtlasTextureResource>&& Resource)
	{
		if (Resource)
		{
			ENQUEUE_RENDER_COMMAND(RetireFontTexture)(
				[Resource = MoveTemp(Resource)](FRHICommandListImmediate& RHICmdList) mutable
				{
					Get().Add(MoveTemp(Resource), RHICmdList);
				});
		}
	}

private:
	struct FEntry
	{
		TUniquePtr<FFontAtlasTextureResource> Resource;
		/** Null without an RHI thread */
		FGraphEventRef RHIThreadFence;
		uint64 RetiredFrame = 0;
	};

	/** Never destroyed: it may still hold resources when the process exits, and those must not be deleted then */
	static FRetiredFontTextures& Get()
	{
		static FRetiredFontTextures& Instance = *new FRetiredFontTextures();
		return Instance;
	}

	void Add(TUniquePtr<FFontAtlasTextureResource>&& Resource, FRHICommandListImmediate& RHICmdList)
	{
		check(IsInRenderingThread());

		Entries.Add({ MoveTemp(Resource), RHICmdList.RHIThreadFence(), GFrameCounterRenderThread });

		// No rendering thread runs ahead of the RHI thread, or no more frames end: wait for the fence and release now.
		// Otherwise also release what has passed, so the queue stays short while no frame ends (a render-thread client that keeps drawing during a blocking load).
		Release(!GIsThreadedRendering || IsEngineExitRequested() ? EReleaseMode::All : EReleaseMode::Passed);
	}

public:
	/** OnEndFrameRT, bound on the game thread before the rendering thread starts */
	static void OnEndFrame()
	{
		Get().Release(IsEngineExitRequested() ? EReleaseMode::All : EReleaseMode::Passed);
	}

private:

	enum class EReleaseMode
	{
		/** The resources retired in an earlier frame whose fence the RHI thread has passed */
		Passed,
		/** Every resource, waiting for the RHI thread to pass their fences */
		All,
	};

	void Release(EReleaseMode Mode)
	{
		for (int32 Index = 0; Index < Entries.Num();)
		{
			FEntry& Entry = Entries[Index];
			const bool bFencePassed = !Entry.RHIThreadFence.IsValid() || Entry.RHIThreadFence->IsComplete();
			if (Mode == EReleaseMode::All || (bFencePassed && Entry.RetiredFrame < GFrameCounterRenderThread))
			{
				if (!bFencePassed)
				{
					FRHICommandListExecutor::WaitOnRHIThreadFence(Entry.RHIThreadFence);
				}
				Entry.Resource->ReleaseResource();
				Entries.RemoveAtSwap(Index, EAllowShrinking::No);
			}
			else
			{
				++Index;
			}
		}
	}

	TArray<FEntry> Entries;
};

static FDelayedAutoRegisterHelper GRetiredFontTexturesEndFrame(EDelayedRegisterRunPhase::StartOfEnginePreInit, []()
{
	FCoreDelegates::OnEndFrameRT.AddStatic(&FRetiredFontTextures::OnEndFrame);
});

// Releases Resource on the rendering thread, in order with the commands queued before it. Not BeginReleaseResource:
// inside StartBatchedRelease/EndBatchedRelease that waits in a batch, and a later retire of the same resource could
// delete it first.
static void ReleaseOnRenderingThread(FFontAtlasTextureResource* Resource)
{
	ENQUEUE_RENDER_COMMAND(ReleaseFontTexture)(
		[Resource](FRHICommandListImmediate&)
		{
			Resource->ReleaseResource();
		});
}

} // namespace UE::RenderAssets::Private

FFontAtlasTextureResource::FFontAtlasTextureResource(uint32 InWidth, uint32 InHeight, EFontAtlasContentType InContentType)
	: FFontAtlasTextureResource(InWidth, InHeight, InContentType, TEXT("FFontAtlasTextureResource"))
{
}

FFontAtlasTextureResource::FFontAtlasTextureResource(uint32 InWidth, uint32 InHeight, EFontAtlasContentType InContentType, const TCHAR* InDebugName)
	: Width(InWidth)
	, Height(InHeight)
	, ContentType(InContentType)
	, DebugName(InDebugName)
{
}

void FFontAtlasTextureResource::InitRHI(FRHICommandListBase& RHICmdList)
{
	check( IsInRenderingThread() );

	// Create the texture
	if( Width > 0 && Height > 0 )
	{
		check( !IsValidRef( TextureRHI ) );

		const FRHITextureCreateDesc Desc =
			FRHITextureCreateDesc::Create2D(DebugName, Width, Height, GetPixelFormat(ContentType))
			.SetClassName(FName(DebugName))
			.AddFlags(GetCreateFlags(ContentType));

		TextureRHI = RHICmdList.CreateTexture(Desc);

		check( IsValidRef( TextureRHI ) );

		// Create the sampler state RHI resource.
		FSamplerStateInitializerRHI SamplerStateInitializer
		(
		  SF_Bilinear,
		  AM_Clamp,
		  AM_Clamp,
		  AM_Wrap,
		  0,
		  1, // Disable anisotropic filtering, since aniso doesn't respect MaxLOD
		  0,
		  0
		);
		SamplerStateRHI = GetOrCreateSamplerState(SamplerStateInitializer);

		// Create a custom sampler state for using this texture in a deferred pass, where ddx / ddy are discontinuous
		FSamplerStateInitializerRHI DeferredPassSamplerStateInitializer
		(
		  SF_Bilinear,
		  AM_Clamp,
		  AM_Clamp,
		  AM_Wrap,
		  0,
		  1, // Disable anisotropic filtering, since aniso doesn't respect MaxLOD
		  0,
		  0
		);
		DeferredPassSamplerStateRHI = GetOrCreateSamplerState(DeferredPassSamplerStateInitializer);
	}
}

void FFontAtlasTextureResource::ReleaseRHI()
{
	check( IsInRenderingThread() );

	FTextureResource::ReleaseRHI();
}

EPixelFormat FFontAtlasTextureResource::GetPixelFormat(EFontAtlasContentType InContentType)
{
	switch (InContentType) {
		case EFontAtlasContentType::Alpha:
			return PF_A8;
		case EFontAtlasContentType::Color:
		case EFontAtlasContentType::Msdf:
			return PF_B8G8R8A8;
		default:
			checkNoEntry();
			// Default to Color
			return PF_B8G8R8A8;
	}
}

ETextureCreateFlags FFontAtlasTextureResource::GetCreateFlags(EFontAtlasContentType InContentType)
{
	switch (InContentType) {
		case EFontAtlasContentType::Alpha:
		case EFontAtlasContentType::Msdf:
			return ETextureCreateFlags::None;
		case EFontAtlasContentType::Color:
			return ETextureCreateFlags::SRGB;
		default:
			checkNoEntry();
			// Default to Color
			return ETextureCreateFlags::SRGB;
	}
}

void FFontAtlasTextureResource::UploadRegion(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch)
{
	UploadRegionDirect(RHICmdList, Region, RegionData, SourcePitch);
}

void FFontAtlasTextureResource::UploadRegionDirect(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch)
{
	check(IsInRenderingThread());

	if (!Region.IsEmpty() && IsValidRef(TextureRHI))
	{
		// A partial update must keep the texels outside the region. Left to itself, UpdateTexture2D adds its own
		// transitions, and on Vulkan these start from VK_IMAGE_LAYOUT_UNDEFINED (FVulkanTexture::InternalLockWrite,
		// VulkanTexture.cpp:232), which lets the driver discard the whole mip. So the texture goes to CopyDest here and the
		// update adds none: a partial update needs its texture in CopyDest, as the virtual texture upload cache does it.
		// The two transitions replace the update's own, so there are no more barriers than before.
		const FUpdateTextureRegion2D UpdateRegion(Region.Min.X, Region.Min.Y, 0, 0, Region.Width(), Region.Height());
		RHICmdList.Transition(FRHITransitionInfo(TextureRHI, ERHIAccess::SRVMask, ERHIAccess::CopyDest));
		{
			FRHICommandListScopedAllowExtraTransitions ScopedExtraTransitions(RHICmdList, false);
			RHICmdList.UpdateTexture2D(TextureRHI, 0, UpdateRegion, SourcePitch, RegionData);
		}
		RHICmdList.Transition(FRHITransitionInfo(TextureRHI, ERHIAccess::CopyDest, ERHIAccess::SRVMask));
	}
}

FFontAtlasRHI::FFontAtlasRHI(uint32 Width, uint32 Height, EFontAtlasContentType InContentType, ETextureAtlasPaddingStyle InPaddingStyle)
	: FFontAtlasRHI(Width, Height, InContentType, InPaddingStyle, MakeUnique<FFontAtlasTextureResource>(Width, Height, InContentType))
{
}

FFontAtlasRHI::FFontAtlasRHI(uint32 Width, uint32 Height, EFontAtlasContentType InContentType, ETextureAtlasPaddingStyle InPaddingStyle, TUniquePtr<FFontAtlasTextureResource> InFontTexture)
	: FFontAtlas(Width, Height, InContentType, InPaddingStyle)
	, FontTexture(MoveTemp(InFontTexture))
{
	if (InContentType == EFontAtlasContentType::Msdf)
	{
		// Actually this should be done for all content types but to be safe, I want to avoid affecting non-MSDF code for now.
		bNeedsUpdate = true;
	}
}

FFontAtlasRHI::~FFontAtlasRHI()
{
	UE::RenderAssets::Private::FRetiredFontTextures::Retire(MoveTemp(FontTexture));
}

void FFontAtlasRHI::ReleaseResources()
{
	checkSlow( UE::RenderAssets::Private::IsThreadSafeForFontRendering() );

	UE::RenderAssets::Private::ReleaseOnRenderingThread(FontTexture.Get());

	// The texture loses its contents, so the next upload must be the whole atlas. This can run on the game thread for a
	// page the rendering thread owns (FSlateFontServices::ReleaseResources), so it only raises a flag: the owning thread
	// marks the atlas when it next uploads.
	bResourceReleased = true;
}

void FFontAtlasRHI::ConditionalUpdateTexture()
{
	if (!bNeedsUpdate)
	{
		return;
	}
	// After the early return on purpose: a released page with no new glyph stays released, as before, so a release at
	// renderer shutdown does not make the next update create its texture again
	if (bResourceReleased.exchange(false))
	{
		MarkTextureDirty();
	}
	bNeedsUpdate = false;

	const FIntRect Region = ConsumeDirtyRegion();
	if (Region.IsEmpty())
	{
		return;
	}

	const uint32 AtlasPitch = AtlasWidth * BytesPerPixel;
	const uint32 RegionPitch = Region.Width() * BytesPerPixel;
	const uint8* RegionStart = AtlasData.GetData() + Region.Min.Y * AtlasPitch + Region.Min.X * BytesPerPixel;
	FFontAtlasTextureResource* Resource = FontTexture.Get();

	if (IsInRenderingThread())
	{
		SCOPED_NAMED_EVENT(Slate_FontAtlas_TextureUpload, FColor::Red);

		// The atlas belongs to this thread and the RHI copies the pixels before the call returns, so no copy here
		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
		Resource->InitResource(RHICmdList);
		Resource->UploadRegion(RHICmdList, Region, RegionStart, AtlasPitch);
	}
	else
	{
		checkSlow( UE::RenderAssets::Private::IsThreadSafeForFontRendering() );

		BeginInitResource(Resource);

		// Glyphs keep landing in the atlas on this thread while the command waits, so it gets its own copy of the
		// rows that changed. Only the whole atlas after InitAtlasData or ReleaseResources.
		TArray<uint8> RegionPixels;
		RegionPixels.SetNumUninitialized(RegionPitch * Region.Height());
		for (int32 Row = 0; Row < Region.Height(); ++Row)
		{
			FMemory::Memcpy(RegionPixels.GetData() + Row * RegionPitch, RegionStart + Row * AtlasPitch, RegionPitch);
		}

		ENQUEUE_RENDER_COMMAND(SlateUpdateFontAtlasTextureCommand)(
			[Resource, Region, RegionPitch, RegionPixels = MoveTemp(RegionPixels)](FRHICommandListImmediate& RHICmdList)
			{
				// Nested inside the command's own scope, so it isolates the copy from task dispatch.
				SCOPED_NAMED_EVENT(Slate_FontAtlas_TextureUpload, FColor::Red);

				Resource->UploadRegion(RHICmdList, Region, RegionPixels.GetData(), RegionPitch);
			});
	}
}

FFontTextureRHI::FFontTextureRHI(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData)
	: FFontTextureRHI(InWidth, InHeight, InRawData, MakeUnique<FFontAtlasTextureResource>(InWidth, InHeight, InContentType))
{
}

FFontTextureRHI::FFontTextureRHI(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData, TUniquePtr<FFontAtlasTextureResource> InFontTexture)
	: FontTexture(MoveTemp(InFontTexture))
{
	InitTexture(InWidth, InHeight, InRawData);
}

void FFontTextureRHI::InitTexture(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData)
{
	const uint32 SourcePitch = InWidth * GetFontAtlasContentBytesPerPixel(GetContentType());
	check((uint32)InRawData.Num() >= SourcePitch * InHeight);
	const FIntRect Region(0, 0, InWidth, InHeight);
	FFontAtlasTextureResource* Resource = FontTexture.Get();

	if (IsInRenderingThread())
	{
		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		Resource->InitResource(RHICmdList);
		Resource->UploadRegionDirect(RHICmdList, Region, InRawData.GetData(), SourcePitch);
	}
	else
	{
		checkSlow(UE::RenderAssets::Private::IsThreadSafeForFontRendering());

		BeginInitResource(Resource);

		ENQUEUE_RENDER_COMMAND(SlateUpdateFontTextureCommand)(
			[Resource, Region, SourcePitch, SourceData = InRawData](FRHICommandListImmediate& RHICmdList)
			{
				Resource->UploadRegionDirect(RHICmdList, Region, SourceData.GetData(), SourcePitch);
			});
	}
}

FFontTextureRHI::~FFontTextureRHI()
{
	UE::RenderAssets::Private::FRetiredFontTextures::Retire(MoveTemp(FontTexture));
}

void FFontTextureRHI::GetAtlasDataCopy(TArray<uint8>& OutData) const
{
	OutData.Empty();
	// @TODOFonts: Implement
}

void FFontTextureRHI::ReleaseResources()
{
	checkSlow(UE::RenderAssets::Private::IsThreadSafeForFontRendering());

	UE::RenderAssets::Private::ReleaseOnRenderingThread(FontTexture.Get());
}

FFontAtlasRHIFactory::FFontAtlasRHIFactory(const FFontAtlasSizes& InSizes, bool bInAllowNonAtlasedTextures)
	: bAllowNonAtlasedTextures(bInAllowNonAtlasedTextures)
{
	Sizes.Grayscale = FMath::Clamp(InSizes.Grayscale, MinAtlasSize, MaxAtlasSize);
	Sizes.Color = FMath::Clamp(InSizes.Color, MinAtlasSize, MaxAtlasSize);
	Sizes.Sdf = FMath::Clamp(InSizes.Sdf, MinAtlasSize, MaxAtlasSize);
}

FFontAtlasRHIFactory::~FFontAtlasRHIFactory()
{
}

FIntPoint FFontAtlasRHIFactory::GetAtlasSize(EFontAtlasContentType InContentType) const
{
	switch (InContentType)
	{
		case EFontAtlasContentType::Alpha:
			return FIntPoint(Sizes.Grayscale, Sizes.Grayscale);
		case EFontAtlasContentType::Color:
			return FIntPoint(Sizes.Color, Sizes.Color);
		case EFontAtlasContentType::Msdf:
			return FIntPoint(Sizes.Sdf, Sizes.Sdf);
		default:
			checkNoEntry();
			// Default to Color
			return FIntPoint(Sizes.Color, Sizes.Color);
	}
}

TSharedRef<FFontAtlas> FFontAtlasRHIFactory::CreateFontAtlas(EFontAtlasContentType InContentType) const
{
	const FIntPoint AtlasSize = GetAtlasSize(InContentType);
	return MakeShared<FFontAtlasRHI>(AtlasSize.X, AtlasSize.Y, InContentType, ETextureAtlasPaddingStyle::PadWithZero);
}

TSharedPtr<IFontTexture> FFontAtlasRHIFactory::CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const
{
	if (CanCreateNonAtlasedTexture(InWidth, InHeight, InContentType))
	{
		return MakeShared<FFontTextureRHI>(InWidth, InHeight, InContentType, InRawData);
	}
	return nullptr;
}

bool FFontAtlasRHIFactory::CanCreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, EFontAtlasContentType InContentType) const
{
	if (!bAllowNonAtlasedTextures)
	{
		return false;
	}
	const FIntPoint AtlasSize = GetAtlasSize(InContentType);
	const uint32 MaxFontTextureDimension = FMath::Min(AtlasSize.Y * 4u, GetMax2DTextureDimension()); // Don't allow textures greater than 4x our atlas size, but still honor the platform limit
	return InWidth <= MaxFontTextureDimension && InHeight <= MaxFontTextureDimension;
}
