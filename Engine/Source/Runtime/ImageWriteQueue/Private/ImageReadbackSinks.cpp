// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ImageReadbackSinks.h"
#include "ColorManagement/TransferFunctions.h"
#include "ImagePixelData.h"
#include "ImageWriteStream.h"
#include "ImageWriteTask.h"
#include "RenderResponseReadback.h"
#include "RHISurfaceDataConversion.h"

namespace UE::ImageWriteQueue::Private
{
	namespace
	{
		using Renderer::Requests::Readback::FPixels;
		using Renderer::Requests::Readback::FResult;

		/** Decodes sRGB color values to linear, leaving alpha. */
		template <typename ColorType>
		void DecodeSRGB(TArray64<ColorType>& Colors)
		{
			for (ColorType& Color : Colors)
			{
				FLinearColor Linear(Color);
				Linear.R = UE::Color::DecodeSRGB(Linear.R);
				Linear.G = UE::Color::DecodeSRGB(Linear.G);
				Linear.B = UE::Color::DecodeSRGB(Linear.B);
				Color = ColorType(Linear);
			}
		}

		/**
		 * Converts the pixels to pixel data, labeled with the caller's Encoding: the readback doesn't know the transfer function. 8-bit pixels
		 * stay FColor, flagged sRGB or linear. Float pixel data is always linear, so sRGB values of other formats are decoded.
		 */
		TUniquePtr<FImagePixelData> ConvertPixelData(const FPixels& Pixels, EGammaSpace Encoding)
		{
			if (Encoding != EGammaSpace::Linear && Encoding != EGammaSpace::sRGB)
			{
				UE_LOGF(LogImageWriteQueue, Warning, "Can't write read back pixels encoded with gamma space %d, dropped them.", int32(Encoding));
				return nullptr;
			}
			const bool bSRGB = Encoding == EGammaSpace::sRGB;

			const int32 Width = Pixels.Size.X;
			const int32 Height = Pixels.Size.Y;
			const uint32 SrcPitch = Pixels.RowPitchInPixels * GPixelFormats[Pixels.Format].BlockBytes;

			// The conversion functions don't write to their input.
			uint8* RawData = const_cast<uint8*>(Pixels.Data);

			switch (Pixels.Format)
			{
			case PF_FloatRGBA:
			{
				TArray64<FFloat16Color> Colors;
				Colors.SetNumUninitialized(int64(Width) * Height);
				ConvertRawR16G16B16A16FDataToFFloat16Color(Width, Height, RawData, SrcPitch, Colors.GetData());
				if (bSRGB)
				{
					DecodeSRGB(Colors);
				}
				return MakeUnique<TImagePixelData<FFloat16Color>>(Pixels.Size, MoveTemp(Colors));
			}

			case PF_A32B32G32R32F:
			{
				TArray64<FLinearColor> Colors;
				Colors.SetNumUninitialized(int64(Width) * Height);
				for (int32 Y = 0; Y < Height; ++Y)
				{
					FMemory::Memcpy(Colors.GetData() + int64(Y) * Width, Pixels.Data + int64(Y) * SrcPitch, Width * sizeof(FLinearColor));
				}
				if (bSRGB)
				{
					DecodeSRGB(Colors);
				}
				return MakeUnique<TImagePixelData<FLinearColor>>(Pixels.Size, MoveTemp(Colors));
			}

			// Float, so no precision is lost.
			case PF_A2B10G10R10:
			case PF_A2R10G10B10:
			{
				TArray64<FLinearColor> Colors;
				Colors.SetNumUninitialized(int64(Width) * Height);
				ConvertRAWSurfaceDataToFLinearColor(Pixels.Format, Width, Height, RawData, SrcPitch, Colors.GetData(), FReadSurfaceDataFlags());
				if (bSRGB)
				{
					DecodeSRGB(Colors);
				}
				return MakeUnique<TImagePixelData<FLinearColor>>(Pixels.Size, MoveTemp(Colors));
			}

			case PF_R8G8B8A8:
			case PF_B8G8R8A8:
			{
				FReadSurfaceDataFlags ReadDataFlags;
				ReadDataFlags.SetLinearToGamma(false);

				TArray64<FColor> Colors;
				Colors.SetNumUninitialized(int64(Width) * Height);
				ConvertRAWSurfaceDataToFColor(Pixels.Format, Width, Height, RawData, SrcPitch, Colors.GetData(), ReadDataFlags);
				TUniquePtr<FImagePixelData> PixelData = MakeUnique<TImagePixelData<FColor>>(Pixels.Size, MoveTemp(Colors));
				PixelData->SetSRGB(bSRGB);
				return PixelData;
			}

			default:
				UE_LOGF(LogImageWriteQueue, Warning, "Can't write read back pixels in %ls, dropped them.", GPixelFormats[Pixels.Format].Name);
				return nullptr;
			}
		}
	}

	TUniqueFunction<void(const FResult&)> MakeReadbackFileSink(const TSharedRef<IImageWriteQueue, ESPMode::ThreadSafe>& WriteQueue, const FImageWriteTaskOptions& Options, EGammaSpace Encoding, TPromise<bool>&& Completion)
	{
		return [WeakWriteQueue = TWeakPtr<IImageWriteQueue, ESPMode::ThreadSafe>(WriteQueue), Options, Encoding, Completion = MoveTemp(Completion)](const FResult& Result) mutable
		{
			const TSharedPtr<IImageWriteQueue, ESPMode::ThreadSafe> WriteQueue = WeakWriteQueue.Pin();
			if (!WriteQueue)
			{
				Completion.SetValue(false);
				return;
			}

			TUniquePtr<FImagePixelData> PixelData = Result.HasPixels() ? ConvertPixelData(Result.Pixels, Encoding) : nullptr;
			if (!PixelData)
			{
				Completion.SetValue(false);
				return;
			}

			TUniquePtr<FImageWriteTask> ImageTask = MakeUnique<FImageWriteTask>(Options);

			// 8-bit outputs' alpha isn't meaningful, and PNG drops RGB under zero alpha.
			if (PixelData->GetType() == EImagePixelType::Color || ImageTask->Format == EImageFormat::PNG)
			{
				ImageTask->AddPreProcessorToSetAlphaOpaque();
			}

			ImageTask->PixelData = MoveTemp(PixelData);

			// Blocks the rendering thread while the queue is at capacity: backpressure for captures that write every frame, which
			// would otherwise drop writes.
			WriteQueue->Enqueue(MoveTemp(ImageTask)).Next([Completion = MoveTemp(Completion)](bool bWritten) mutable
			{
				Completion.SetValue(bWritten);
			});
		};
	}

	TUniqueFunction<void(const FResult&)> MakeReadbackPipeSink(const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, EGammaSpace Encoding, TPromise<bool>&& Completion)
	{
		return [Pipe, Encoding, Completion = MoveTemp(Completion)](const FResult& Result) mutable
		{
			TUniquePtr<FImagePixelData> PixelData = Result.HasPixels() ? ConvertPixelData(Result.Pixels, Encoding) : nullptr;
			if (!PixelData)
			{
				Completion.SetValue(false);
				return;
			}

			Pipe->Push(MoveTemp(PixelData));
			Completion.SetValue(true);
		};
	}
}
