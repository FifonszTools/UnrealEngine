// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SlateRHIFontTexture.h"
#include "Misc/ConfigCacheIni.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "RenderingThread.h"

CSV_DECLARE_CATEGORY_MODULE_EXTERN(SLATECORE_API, Slate);

FSlateFontTextureRHIResource::FSlateFontTextureRHIResource(uint32 InWidth, uint32 InHeight, ESlateFontAtlasContentType InContentType)
	: FFontAtlasTextureResource(InWidth, InHeight, InContentType, TEXT("FSlateFontTextureRHIResource"))
{
}

void FSlateFontTextureRHIResource::InitRHI(FRHICommandListBase& RHICmdList)
{
	check( !IsValidRef( ShaderResource ) );

	FFontAtlasTextureResource::InitRHI(RHICmdList);

	if( IsValidRef( TextureRHI ) )
	{
		// The same texture, bound to Slate's shader resource as well
		ShaderResource = TextureRHI;

		INC_MEMORY_STAT_BY(STAT_SlateTextureGPUMemory, GetSizeX()*GetSizeY()*GPixelFormats[GetPixelFormat(GetContentType())].BlockBytes);
	}
}

void FSlateFontTextureRHIResource::ReleaseRHI()
{
	check( IsInRenderingThread() );

	// Release the texture
	if( IsValidRef(ShaderResource) )
	{
		DEC_MEMORY_STAT_BY(STAT_SlateTextureGPUMemory, GetSizeX()*GetSizeY()*GPixelFormats[GetPixelFormat(GetContentType())].BlockBytes);
	}

	ShaderResource.SafeRelease();

	FFontAtlasTextureResource::ReleaseRHI();
}

void FSlateFontTextureRHIResource::UploadRegion(FRHICommandListImmediate& RHICmdList, const FIntRect& Region, const uint8* RegionData, uint32 SourcePitch)
{
	CSV_SCOPED_TIMING_STAT(Slate, FontAtlasTextureUpload);

	FFontAtlasTextureResource::UploadRegion(RHICmdList, Region, RegionData, SourcePitch);
}

FSlateFontAtlasRHI::FSlateFontAtlasRHI(uint32 Width, uint32 Height, ESlateFontAtlasContentType InContentType, ESlateTextureAtlasPaddingStyle InPaddingStyle)
	: FFontAtlasRHI(Width, Height, InContentType, InPaddingStyle, MakeUnique<FSlateFontTextureRHIResource>(Width, Height, InContentType))
	, SlateTexture(static_cast<FSlateFontTextureRHIResource*>(GetFontTexture()))
{
}

FSlateFontTextureRHI::FSlateFontTextureRHI(const uint32 InWidth, const uint32 InHeight, ESlateFontAtlasContentType InContentType, const TArray<uint8>& InRawData)
	: FFontTextureRHI(InWidth, InHeight, InRawData, MakeUnique<FSlateFontTextureRHIResource>(InWidth, InHeight, InContentType))
	, SlateTexture(static_cast<FSlateFontTextureRHIResource*>(GetFontTexture()))
{
}

static FFontAtlasSizes GetSlateFontAtlasSizes()
{
	auto GetAtlasSizeFromConfig = [](const TCHAR* InConfigKey, const FString& InConfigFilename, int32& OutAtlasSize)
	{
		if (GConfig)
		{
			GConfig->GetInt(TEXT("SlateRenderer"), InConfigKey, OutAtlasSize, InConfigFilename);
			if (GConfig->GetInt(TEXT("SlateRenderer"), TEXT("FontAtlasSize"), OutAtlasSize, InConfigFilename))
			{
				UE_LOGF(LogCore, Warning, "The 'FontAtlasSize' setting for 'SlateRenderer' is deprecated. Use '%ls' instead.", InConfigKey);
			}
		}
	};

	FFontAtlasSizes Sizes;
	Sizes.Grayscale = GIsEditor ? 2048 : 1024;
	Sizes.Color = 512;
	Sizes.Sdf = GIsEditor ? 1024 : 512;
	{
		const FString& ConfigFilename = GIsEditor ? GEditorIni : GEngineIni;
		GetAtlasSizeFromConfig(TEXT("GrayscaleFontAtlasSize"), ConfigFilename, Sizes.Grayscale);
		GetAtlasSizeFromConfig(TEXT("ColorFontAtlasSize"), ConfigFilename, Sizes.Color);
		GetAtlasSizeFromConfig(TEXT("SdfFontAtlasSize"), ConfigFilename, Sizes.Sdf);
	}
	return Sizes;
}

// The factory clamps each size to [128, 2048], as this one did when it read them
FSlateRHIFontAtlasFactory::FSlateRHIFontAtlasFactory()
	: FFontAtlasRHIFactory(GetSlateFontAtlasSizes(), GIsEditor)
{
}

TSharedRef<FSlateFontAtlas> FSlateRHIFontAtlasFactory::CreateFontAtlas(ESlateFontAtlasContentType InContentType) const
{
	const FIntPoint AtlasSize = GetAtlasSize(InContentType);
	return MakeShareable(new FSlateFontAtlasRHI(AtlasSize.X, AtlasSize.Y, InContentType, ESlateTextureAtlasPaddingStyle::PadWithZero));
}

TSharedPtr<ISlateFontTexture> FSlateRHIFontAtlasFactory::CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, ESlateFontAtlasContentType InContentType, const TArray<uint8>& InRawData) const
{
	if (CanCreateNonAtlasedTexture(InWidth, InHeight, InContentType))
	{
		return MakeShareable(new FSlateFontTextureRHI(InWidth, InHeight, InContentType, InRawData));
	}
	return nullptr;
}
