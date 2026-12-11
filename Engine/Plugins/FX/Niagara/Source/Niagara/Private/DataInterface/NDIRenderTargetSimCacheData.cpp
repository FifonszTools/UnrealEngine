// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataInterface/NDIRenderTargetSimCacheData.h"
#include "NiagaraCommon.h"

#include "Dom/JsonObject.h"
#include "Misc/Compression.h"
#include "Misc/Paths.h"
#include "ImageCoreUtils.h"
#include "ImageUtils.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIGlobals.h"
#include "RHIGPUReadback.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NDIRenderTargetSimCacheData)

namespace NDIRenderTargetSimCacheDataPrivate
{
	bool CanConvertPixelFormat(EPixelFormat Format)
	{
		switch (Format)
		{
			case PF_FloatRGBA:
			case PF_G16R16F:
			case PF_G16R16F_FILTER:
			case PF_R16F:
			case PF_R16F_FILTER:
			case PF_R32_FLOAT:
			case PF_G32R32F:
			case PF_A32B32G32R32F:
			case PF_G8:
			case PF_R8:
			case PF_R8G8:
			case PF_R8G8B8A8:
			case PF_B8G8R8A8:
				return true;
			default:
				return false;
		}
	}

	FLinearColor ConvertPixel(const uint8* SourceData, EPixelFormat Format)
	{
		auto ReadHalf = [SourceData](int32 Index) -> float { return *reinterpret_cast<const FFloat16*>(SourceData + Index * 2); };
		auto ReadFloat = [SourceData](int32 Index) -> float { return *reinterpret_cast<const float*>(SourceData + Index * 4); };
		auto ReadUNorm = [SourceData](int32 Index) -> float { return float(SourceData[Index]) / 255.0f; };

		switch (Format)
		{
			case PF_FloatRGBA:			return FLinearColor(ReadHalf(0), ReadHalf(1), ReadHalf(2), ReadHalf(3));
			case PF_G16R16F:
			case PF_G16R16F_FILTER:		return FLinearColor(ReadHalf(0), ReadHalf(1), 0.0f, 1.0f);
			case PF_R16F:
			case PF_R16F_FILTER:		return FLinearColor(ReadHalf(0), 0.0f, 0.0f, 1.0f);
			case PF_R32_FLOAT:			return FLinearColor(ReadFloat(0), 0.0f, 0.0f, 1.0f);
			case PF_G32R32F:			return FLinearColor(ReadFloat(0), ReadFloat(1), 0.0f, 1.0f);
			case PF_A32B32G32R32F:		return FLinearColor(ReadFloat(0), ReadFloat(1), ReadFloat(2), ReadFloat(3));
			case PF_G8:
			case PF_R8:					return FLinearColor(ReadUNorm(0), 0.0f, 0.0f, 1.0f);
			case PF_R8G8:				return FLinearColor(ReadUNorm(0), ReadUNorm(1), 0.0f, 1.0f);
			case PF_R8G8B8A8:			return FLinearColor(ReadUNorm(0), ReadUNorm(1), ReadUNorm(2), ReadUNorm(3));
			case PF_B8G8R8A8:			return FLinearColor(ReadUNorm(2), ReadUNorm(1), ReadUNorm(0), ReadUNorm(3));
			default:					return FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
		}
	}
}

bool UNDIRenderTargetSimCacheData::CanDecodePixelFormat(EPixelFormat Format)
{
	return NDIRenderTargetSimCacheDataPrivate::CanConvertPixelFormat(Format);
}

bool UNDIRenderTargetSimCacheData::GetSliceAsLinearColors(int32 FrameIndex, int32 Slice, TArray<FLinearColor>& OutColors) const
{
	OutColors.Reset();
	if (!HasPixelData(FrameIndex))
	{
		return false;
	}

	const FNDIRenderTargetSimCacheFrame& FrameData = Frames[FrameIndex];
	if (!CanDecodePixelFormat(FrameData.Format) || Slice < 0 || Slice >= FrameData.Size.Z)
	{
		return false;
	}

	const TArray<uint8> PixelData = GetPixelData(FrameIndex);
	const int32 BlockBytes = GPixelFormats[FrameData.Format].BlockBytes;
	const int32 PixelsPerSlice = FrameData.Size.X * FrameData.Size.Y;
	const int64 SliceOffset = int64(Slice) * PixelsPerSlice * BlockBytes;
	if (SliceOffset + int64(PixelsPerSlice) * BlockBytes > PixelData.Num())
	{
		return false;
	}

	OutColors.SetNumUninitialized(PixelsPerSlice);
	const uint8* SliceData = PixelData.GetData() + SliceOffset;
	for (int32 i = 0; i < PixelsPerSlice; ++i)
	{
		OutColors[i] = NDIRenderTargetSimCacheDataPrivate::ConvertPixel(SliceData + i * BlockBytes, FrameData.Format);
	}
	return true;
}

void UNDIRenderTargetSimCacheData::ReadbackTexture_RenderThread(FRHICommandListImmediate& RHICmdList, FRHITexture* Texture, FIntVector Size, TArray<uint8>& OutPixelData)
{
	if (Texture != nullptr)
	{
		ReadbackTexture_RenderThread(RHICmdList, CreateRenderTarget(Texture, TEXT("NiagaraSimCacheReadback")), Size, OutPixelData);
	}
}

void UNDIRenderTargetSimCacheData::ReadbackTexture_RenderThread(FRHICommandListImmediate& RHICmdList, const TRefCountPtr<IPooledRenderTarget>& Texture, FIntVector Size, TArray<uint8>& OutPixelData)
{
	OutPixelData.Reset();
	if (!Texture.IsValid() || Size.X <= 0 || Size.Y <= 0 || Size.Z <= 0)
	{
		return;
	}

	TArray<TUniquePtr<FRHIGPUTextureReadback>> Readbacks;
	Readbacks.Reserve(Size.Z);
	{
		FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("NiagaraSimCacheReadback"));
		FRDGTextureRef RDGTexture = GraphBuilder.RegisterExternalTexture(Texture);
		for (int32 Slice = 0; Slice < Size.Z; ++Slice)
		{
			FRHIGPUTextureReadback* Readback = Readbacks.Emplace_GetRef(MakeUnique<FRHIGPUTextureReadback>(TEXT("NiagaraSimCacheReadback"))).Get();
			AddEnqueueCopyPass(GraphBuilder, Readback, RDGTexture, FResolveRect(0, 0, Size.X, Size.Y), uint32(Slice));
		}
		GraphBuilder.SetTextureAccessFinal(RDGTexture, ERHIAccess::SRVMask);
		GraphBuilder.Execute();
	}

	// Sync the GPU. Unfortunately we can't use the fences because not all RHIs implement them yet.
	constexpr bool bFlushResources = true;
	RHICmdList.SubmitAndBlockUntilGPUIdle(bFlushResources);

	const EPixelFormat Format = Texture->GetDesc().Format;
	const int32 BlockBytes = GPixelFormats[Format].BlockBytes;
	const int32 RowBytes = Size.X * BlockBytes;
	OutPixelData.SetNumUninitialized(RowBytes * Size.Y * Size.Z);

	for (int32 Slice = 0; Slice < Size.Z; ++Slice)
	{
		int32 RowPitchInPixels = 0;
		int32 BufferHeight = 0;
		const uint8* LockedData = static_cast<const uint8*>(Readbacks[Slice]->Lock(RowPitchInPixels, &BufferHeight));
		if (LockedData == nullptr)
		{
			OutPixelData.Reset();
			return;
		}

		uint8* SliceDest = OutPixelData.GetData() + int64(Slice) * RowBytes * Size.Y;
		for (int32 Y = 0; Y < Size.Y; ++Y)
		{
			FMemory::Memcpy(SliceDest + int64(Y) * RowBytes, LockedData + int64(Y) * RowPitchInPixels * BlockBytes, RowBytes);
		}
		Readbacks[Slice]->Unlock();
	}
}


void UNDIRenderTargetSimCacheData::BeginDestroy()
{
	Super::BeginDestroy();

	ReleaseAllPixelData();
	Frames.Empty();
}

void UNDIRenderTargetSimCacheData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	for (FNDIRenderTargetSimCacheFrame& Frame : Frames)
	{
		if (Frame.UncompressedSize == 0)
		{
			continue;
		}

		Frame.BulkData.Serialize(Ar, this);
	}
}

bool UNDIRenderTargetSimCacheData::CompareFrame(const UNDIRenderTargetSimCacheData* Other, int32 FrameIndex, TOptional<float> InTolerance, FString& OutErrors) const
{
	if (HasPixelData(FrameIndex) != Other->HasPixelData(FrameIndex))
	{
		OutErrors = TEXT("HasPixelData mismatched between caches");
		return false;
	}

	const FIntVector LhsTextureSize = GetTextureSize(FrameIndex);
	const FIntVector RhsTextureSize = Other->GetTextureSize(FrameIndex);
	if (LhsTextureSize != RhsTextureSize)
	{
		OutErrors = FString::Printf(
			TEXT("TextureSizess (%dx%dx%d & %dx%dx%d) mismatched between caches"),
			LhsTextureSize.X, LhsTextureSize.Y, LhsTextureSize.Z,
			RhsTextureSize.X, RhsTextureSize.Y, RhsTextureSize.Z
		);
		return false;
	}

	const EPixelFormat LhsPixelFormat = GetTextureFormat(FrameIndex);
	const EPixelFormat RhsPixelFormat = Other->GetTextureFormat(FrameIndex);
	if (LhsPixelFormat != RhsPixelFormat)
	{
		OutErrors = FString::Printf(
			TEXT("PixelFormats (%s & %s) mismatched between caches"),
			GPixelFormats[LhsPixelFormat].Name,
			GPixelFormats[RhsPixelFormat].Name
		);
		return false;
	}

	if (!NDIRenderTargetSimCacheDataPrivate::CanConvertPixelFormat(LhsPixelFormat))
	{
		OutErrors = FString::Printf(TEXT("PixelFormat (%s) is not supported for comparison"), GPixelFormats[LhsPixelFormat].Name);
		return false;
	}

	const TArray<uint8> LhsPixelData = GetPixelData(FrameIndex);
	const TArray<uint8> RhsPixelData = Other->GetPixelData(FrameIndex);
	if (LhsPixelData.Num() != RhsPixelData.Num())
	{
		OutErrors = TEXT("Arraysize mismatch between caches, but texture size matches?");
		return false;
	}

	const float Tolerance = InTolerance.Get(1.e-3f);

	const uint32 BlockBytes = GPixelFormats[LhsPixelFormat].BlockBytes;
	const uint32 PixelCount = LhsPixelData.Num() / BlockBytes;

	for ( uint32 i=0; i < PixelCount; ++i)
	{
		const uint32 Offset = i * BlockBytes;
		const FLinearColor LhsPixel = NDIRenderTargetSimCacheDataPrivate::ConvertPixel(LhsPixelData.GetData() + Offset, LhsPixelFormat);
		const FLinearColor RhsPixel = NDIRenderTargetSimCacheDataPrivate::ConvertPixel(RhsPixelData.GetData() + Offset, RhsPixelFormat);
		if (!LhsPixel.Equals(RhsPixel, Tolerance))
		{
			const int32 PixelX = i % LhsTextureSize.X;
			const int32 PixelY = (i / LhsTextureSize.X) % LhsTextureSize.Y;
			const int32 PixelZ = i / (LhsTextureSize.X * LhsTextureSize.Y);
			
			OutErrors = FString::Printf(
				TEXT("Pixel (%dx%dx%d) is different (R:%g G:%g B:%g A:%g) vs (R:%g G:%g B:%g A:%g)"),
				PixelX, PixelY, PixelZ,
				LhsPixel.R, LhsPixel.G, LhsPixel.B, LhsPixel.A,
				RhsPixel.R, RhsPixel.G, RhsPixel.B, RhsPixel.A
			);
			return false;
		}
	}

	return true;
}

TSharedPtr<FJsonObject> UNDIRenderTargetSimCacheData::FrameToJson(int FrameIndex, TOptional<FString> TargetFolder, TOptional<FString> FilenamePrefix) const
{
	if (!HasPixelData(FrameIndex))
	{
		return TSharedPtr<FJsonObject>();
	}

	const FNDIRenderTargetSimCacheFrame& CacheFrame = Frames[FrameIndex];

	TSharedPtr<FJsonObject> JsonCacheObject = MakeShared<FJsonObject>();
	JsonCacheObject->SetStringField(TEXT("CompressionType"), CompressionType.ToString());
	JsonCacheObject->SetStringField(TEXT("PixelFormat"), GPixelFormats[CacheFrame.Format].Name);
	JsonCacheObject->SetNumberField(TEXT("CompressedSize"), CacheFrame.CompressedSize);
	JsonCacheObject->SetNumberField(TEXT("UncompressedSize"), CacheFrame.UncompressedSize);
	JsonCacheObject->SetNumberField(TEXT("SizeX"), CacheFrame.Size.X);
	JsonCacheObject->SetNumberField(TEXT("SizeY"), CacheFrame.Size.Y);
	JsonCacheObject->SetNumberField(TEXT("SizeZ"), CacheFrame.Size.Z);

	if (Attributes.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> JsonAttributes;
		for (const FNDIRenderTargetSimCacheAttribute& Attribute : Attributes)
		{
			TSharedPtr<FJsonObject> JsonAttribute = MakeShared<FJsonObject>();
			JsonAttribute->SetStringField(TEXT("Name"), Attribute.Name.ToString());
			JsonAttribute->SetNumberField(TEXT("FirstSlice"), Attribute.FirstSlice);
			JsonAttribute->SetNumberField(TEXT("NumComponents"), Attribute.NumComponents);
			JsonAttributes.Emplace(MakeShared<FJsonValueObject>(JsonAttribute));
		}
		JsonCacheObject->SetArrayField(TEXT("Attributes"), JsonAttributes);

		// Attribute slices are not color images, only the description is exported
		return JsonCacheObject;
	}

	TArray<uint8> PixelData = GetPixelData(FrameIndex);
	if (PixelData.Num() == 0 || !TargetFolder.IsSet() || !FilenamePrefix.IsSet())
	{
		return JsonCacheObject;
	}

	const ERawImageFormat::Type ImageFormat = FImageCoreUtils::GetRawImageFormatForPixelFormat(CacheFrame.Format);
	if (ImageFormat != ERawImageFormat::RGBA16F)
	{
		UE_LOGF(LogNiagara, Error, "Unable to save render target to file with current pixel format");
		return JsonCacheObject;
	}

	const uint32 PixelCount = CacheFrame.Size.X * CacheFrame.Size.Y * CacheFrame.Size.Z;
	const uint32 BlockBytes = GPixelFormats[CacheFrame.Format].BlockBytes;

	// we need to convert the raw pixel data into a format that the image utils understand 
	TArray<FFloat16Color> ImagePixelData;
	ImagePixelData.AddZeroed(PixelCount);

	for (uint32 Index = 0; Index < PixelCount; Index++)
	{
		const uint32 Offset = Index * BlockBytes;
		ImagePixelData[Index] = NDIRenderTargetSimCacheDataPrivate::ConvertPixel(PixelData.GetData() + Offset, CacheFrame.Format);
	}
		
	FImageView ImageView(ImagePixelData.GetData(), CacheFrame.Size.X, CacheFrame.Size.Y, CacheFrame.Size.Z, ImageFormat, EGammaSpace::Linear);
	if (FImageUtils::SaveImageByExtension(*FPaths::Combine(TargetFolder.GetValue(), FilenamePrefix.GetValue() + ".exr"), ImageView))
	{
		JsonCacheObject->SetStringField(TEXT("TextureData"), FilenamePrefix.GetValue() + ".exr");
	}		
	return JsonCacheObject;
}

TArray<uint8> UNDIRenderTargetSimCacheData::GetPixelData(int32 FrameIndex) const
{
	if (!Frames.IsValidIndex(FrameIndex))
	{
		return TArray<uint8>();
	}

	const FNDIRenderTargetSimCacheFrame& FrameData = Frames[FrameIndex];

	PixelDataFrames.SetNum(Frames.Num());
	if (PixelDataFrames[FrameIndex] == nullptr)
	{
		FrameData.BulkData.GetCopy(reinterpret_cast<void**>(&PixelDataFrames[FrameIndex]), true);
	}

	TArray<uint8> OutPixelData;
	OutPixelData.AddUninitialized(FrameData.UncompressedSize);
	if (FrameData.CompressedSize > 0)
	{
		const bool bUncompressSucceeded = FCompression::UncompressMemory(CompressionType, OutPixelData.GetData(), FrameData.UncompressedSize, PixelDataFrames[FrameIndex], FrameData.CompressedSize);
		check(bUncompressSucceeded);
	}
	else
	{
		FMemory::Memcpy(OutPixelData.GetData(), PixelDataFrames[FrameIndex], FrameData.UncompressedSize);
	}

	return OutPixelData;
}

void UNDIRenderTargetSimCacheData::GetPixelData(int32 FrameIndex, uint8* DestPixelData, int32 DestRowPitch, int32 DestSlicePitch) const
{
	if (!Frames.IsValidIndex(FrameIndex))
	{
		return;
	}

	const FNDIRenderTargetSimCacheFrame& FrameData = Frames[FrameIndex];

	PixelDataFrames.SetNum(Frames.Num());
	if (PixelDataFrames[FrameIndex] == nullptr)
	{
		FrameData.BulkData.GetCopy(reinterpret_cast<void**>(&PixelDataFrames[FrameIndex]), true);
	}

	const uint32 BlockBytes = GPixelFormats[FrameData.Format].BlockBytes;
	const int32 SrcRowPitch = FrameData.Size.X * BlockBytes;
	const int32 SrcSlicePitch = FrameData.Size.Y * SrcRowPitch;
	const bool bCanDecompressDirectly = FrameData.CompressedSize == 0 || GRHIDeviceIsCacheCoherentUMA;

	// Fast path (direct copy / decompress)
	if (bCanDecompressDirectly && DestRowPitch == SrcRowPitch && (FrameData.Size.Z == 1 || DestSlicePitch == SrcSlicePitch))
	{
		if (FrameData.CompressedSize > 0)
		{
			const bool bUncompressSucceeded = FCompression::UncompressMemory(CompressionType, DestPixelData, FrameData.UncompressedSize, PixelDataFrames[FrameIndex], FrameData.CompressedSize);
			check(bUncompressSucceeded);
		}
		else
		{
			FMemory::Memcpy(DestPixelData, PixelDataFrames[FrameIndex], FrameData.UncompressedSize);
		}
	}
	// Slow path as we have to adjust for row / slice size differences
	else
	{
		TArray<uint8> Decompressed;
		if (FrameData.CompressedSize > 0)
		{
			Decompressed.AddUninitialized(BlockBytes * FrameData.Size.X * FrameData.Size.Y * FrameData.Size.Z);
			const bool bUncompressSucceeded = FCompression::UncompressMemory(CompressionType, Decompressed.GetData(), Decompressed.Num(), PixelDataFrames[FrameIndex], FrameData.CompressedSize);
			check(bUncompressSucceeded);
		}

		const uint8* SrcData = Decompressed.Num() > 0 ? Decompressed.GetData() : PixelDataFrames[FrameIndex];
		for (int32 Slice=0; Slice < FrameData.Size.Z; ++Slice)
		{
			uint8* DstData = DestPixelData + (Slice * DestSlicePitch);
			for (int32 Row=0; Row < FrameData.Size.Y; ++Row)
			{
				FMemory::Memcpy(DstData, SrcData, SrcRowPitch);
				SrcData += SrcRowPitch;
				DstData += DestRowPitch;
			}
		}
	}
}

void UNDIRenderTargetSimCacheData::ReleasePixelData(int32 FrameIndex)
{
	if (PixelDataFrames.IsValidIndex(FrameIndex))
	{
		FMemory::Free(PixelDataFrames[FrameIndex]);
		PixelDataFrames[FrameIndex] = nullptr;
	}
}

void UNDIRenderTargetSimCacheData::ReleaseAllPixelData()
{
	for (uint8* PixelData : PixelDataFrames)
	{
		FMemory::Free(PixelData);
	}
	PixelDataFrames.Empty();
}

void UNDIRenderTargetSimCacheData::SetPixelData(int32 FrameIndex, FIntVector Size, EPixelFormat Format, TArrayView<uint8> PixelData)
{
	ReleaseAllPixelData();

	Frames.SetNum(FMath::Max(Frames.Num(), FrameIndex) + 1);

	FNDIRenderTargetSimCacheFrame& FrameData = Frames[FrameIndex];
	FrameData.Size				= Size;
	FrameData.Format			= Format;
	FrameData.UncompressedSize	= PixelData.Num();
	FrameData.CompressedSize	= 0;

	// Compressed
	if (!CompressionType.IsNone())
	{
		const ECompressionFlags CompressionFlags = COMPRESS_BiasMemory;
		int CompressedSize = FCompression::CompressMemoryBound(CompressionType, PixelData.Num(), CompressionFlags);

		TArray<uint8> CompressedPixelData;
		CompressedPixelData.AddUninitialized(CompressedSize);
		if (FCompression::CompressMemory(CompressionType, CompressedPixelData.GetData(), CompressedSize, PixelData.GetData(), PixelData.Num(), CompressionFlags))
		{
			FrameData.BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(FrameData.BulkData.Realloc(CompressedSize), CompressedPixelData.GetData(), CompressedSize);
			FrameData.BulkData.Unlock();

			FrameData.CompressedSize = CompressedSize;
			return;
		}
	}

	// Uncompressed
	FrameData.BulkData.Lock(LOCK_READ_WRITE);
	FMemory::Memcpy(FrameData.BulkData.Realloc(PixelData.Num()), PixelData.GetData(), PixelData.Num());
	FrameData.BulkData.Unlock();
}
