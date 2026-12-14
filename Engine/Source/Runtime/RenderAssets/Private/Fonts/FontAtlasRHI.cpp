// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/FontAtlasRHI.h"
#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"

namespace UE::RenderAssets::Private
{

// The threads that own the font cache's pages: the game thread, or the Slate loading thread while it runs
static bool IsThreadSafeForFontRendering()
{
	return GSlateLoadingThreadId != 0 || IsInGameThread();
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
}

void FFontAtlasRHI::ReleaseResources()
{
	checkSlow( UE::RenderAssets::Private::IsThreadSafeForFontRendering() );

	BeginReleaseResource( FontTexture.Get() );
}

void FFontAtlasRHI::ConditionalUpdateTexture()
{
	if( bNeedsUpdate )
	{
		if (IsInRenderingThread())
		{
			SCOPED_NAMED_EVENT(Slate_FontAtlas_TextureUpload, FColor::Red);

			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			FontTexture->InitResource(RHICmdList);

			UploadTexture(RHICmdList);
		}
		else
		{
			checkSlow( UE::RenderAssets::Private::IsThreadSafeForFontRendering() );

			BeginInitResource( FontTexture.Get() );

			FFontAtlasRHI* Atlas = this;
			ENQUEUE_RENDER_COMMAND(SlateUpdateFontAtlasTextureCommand)(
				[Atlas](FRHICommandListImmediate& RHICmdList)
				{
					// Nested inside the command's own scope, so it isolates the copy from task dispatch.
					SCOPED_NAMED_EVENT(Slate_FontAtlas_TextureUpload, FColor::Red);

					Atlas->UploadTexture(RHICmdList);
				});
		}

		bNeedsUpdate = false;
	}
}

void FFontAtlasRHI::UploadTexture(FRHICommandListImmediate& RHICmdList)
{
	uint32 DestStride;
	uint8* TempData = (uint8*)RHICmdList.LockTexture2D( FontTexture->TextureRHI, 0, RLM_WriteOnly, /*out*/ DestStride, false );
	// check( DestStride == Atlas.BytesPerPixel * Atlas.AtlasWidth ); // Temporarily disabling check
	FMemory::Memcpy( TempData, AtlasData.GetData(), GetFontAtlasContentBytesPerPixel(ContentType)*AtlasWidth*AtlasHeight );
	RHICmdList.UnlockTexture2D( FontTexture->TextureRHI,0,false );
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
	if (IsInRenderingThread())
	{
		FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();

		FontTexture->InitResource(RHICmdList);
		UpdateTextureFromSource(RHICmdList, InWidth, InHeight, InRawData);
	}
	else
	{
		checkSlow(UE::RenderAssets::Private::IsThreadSafeForFontRendering());

		PendingSourceData.Reset(new FPendingSourceData(InWidth, InHeight, InRawData));

		BeginInitResource(FontTexture.Get());

		FFontTextureRHI* This = this;
		ENQUEUE_RENDER_COMMAND(SlateUpdateFontTextureCommand)(
			[This](FRHICommandListImmediate& RHICmdList)
			{
				This->UpdateTextureFromSource(RHICmdList, This->PendingSourceData->SourceWidth, This->PendingSourceData->SourceHeight, This->PendingSourceData->SourceData);
				This->PendingSourceData.Reset();
			});
	}
}

FFontTextureRHI::~FFontTextureRHI()
{
}

void FFontTextureRHI::GetAtlasDataCopy(TArray<uint8>& OutData) const
{
	OutData.Empty();
	// @TODOFonts: Implement
}

void FFontTextureRHI::ReleaseResources()
{
	checkSlow(UE::RenderAssets::Private::IsThreadSafeForFontRendering());

	BeginReleaseResource(FontTexture.Get());
}

void FFontTextureRHI::UpdateTextureFromSource(FRHICommandListImmediate& RHICmdList, const uint32 SourceWidth, const uint32 SourceHeight, const TArray<uint8>& SourceData)
{
	const uint32 BytesPerPixel = GetFontAtlasContentBytesPerPixel(GetContentType());

	uint32 DestStride;
	uint8* LockedTextureData = static_cast<uint8*>(RHICmdList.LockTexture2D(FontTexture->TextureRHI, 0, RLM_WriteOnly, /*out*/ DestStride, false));

	// If our stride matches our width, we can copy in a single call, rather than copy each line
	if (BytesPerPixel * SourceWidth == DestStride)
	{
		FMemory::Memcpy(LockedTextureData, SourceData.GetData(), BytesPerPixel * SourceWidth * SourceHeight);
	}
	else
	{
		for (uint32 RowIndex = 0; RowIndex < SourceHeight; ++RowIndex)
		{
			FMemory::Memcpy(LockedTextureData + (RowIndex * DestStride), SourceData.GetData() + (RowIndex * SourceWidth * BytesPerPixel),
				BytesPerPixel * SourceWidth);
		}
	}

	RHICmdList.UnlockTexture2D(FontTexture->TextureRHI, 0, false);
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
