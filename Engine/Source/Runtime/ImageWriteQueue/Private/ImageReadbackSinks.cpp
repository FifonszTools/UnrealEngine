// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ImageReadbackSinks.h"
#include "ColorManagement/TransferFunctions.h"
#include "ImageCore.h"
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

		/**
		 * Decodes Source (sRGB or Pow22) color values to linear, leaving alpha. sRGB is decoded sign-symmetrically, like extended sRGB,
		 * which can hold negative components; sRGB in [0, 1] is unaffected.
		 */
		template <typename ColorType>
		void DecodeToLinear(TArray64<ColorType>& Colors, EGammaSpace Source)
		{
			const auto DecodeColors = [&Colors](auto Decode)
			{
				for (ColorType& Color : Colors)
				{
					FLinearColor Linear(Color);
					Linear.R = Decode(Linear.R);
					Linear.G = Decode(Linear.G);
					Linear.B = Decode(Linear.B);
					Color = ColorType(Linear);
				}
			};

			if (Source == EGammaSpace::Pow22)
			{
				DecodeColors([](float Value)
				{
					return FMath::Pow(FMath::Max(Value, 0.0f), 2.2f);
				});
			}
			else
			{
				DecodeColors([](float Value)
				{
					return FMath::Sign(Value) * UE::Color::DecodeSRGB(FMath::Abs(Value));
				});
			}
		}

		bool IsSupportedTarget(EGammaSpace Encoding)
		{
			return Encoding == EGammaSpace::Linear || Encoding == EGammaSpace::sRGB;
		}

		/** Float pixels can also be decoded from Pow22. */
		bool IsSupportedSource(EGammaSpace Encoding, bool bFloat)
		{
			return IsSupportedTarget(Encoding) || (bFloat && Encoding == EGammaSpace::Pow22);
		}

		/**
		 * Copies the pixels to pixel data, without changing their values: 8-bit pixels are labeled with their Source encoding.
		 * Returns null for pixel formats or encodings that can't be converted to Target.
		 */
		TUniquePtr<FImagePixelData> ReadPixelData(const FPixels& Pixels, EGammaSpace Source, EGammaSpace Target)
		{
			const bool bFloat = Pixels.Format == PF_FloatRGBA || Pixels.Format == PF_A32B32G32R32F || Pixels.Format == PF_A2B10G10R10 || Pixels.Format == PF_A2R10G10B10;
			if (!IsSupportedSource(Source, bFloat) || !IsSupportedTarget(Target))
			{
				UE_LOGF(LogImageWriteQueue, Warning, "Can't convert read back pixels from gamma space %d to %d, dropped them.", int32(Source), int32(Target));
				return nullptr;
			}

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
				return MakeUnique<TImagePixelData<FLinearColor>>(Pixels.Size, MoveTemp(Colors));
			}

			// Float, so no precision is lost.
			case PF_A2B10G10R10:
			case PF_A2R10G10B10:
			{
				TArray64<FLinearColor> Colors;
				Colors.SetNumUninitialized(int64(Width) * Height);
				ConvertRAWSurfaceDataToFLinearColor(Pixels.Format, Width, Height, RawData, SrcPitch, Colors.GetData(), FReadSurfaceDataFlags());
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
				PixelData->SetSRGB(Source == EGammaSpace::sRGB);
				return PixelData;
			}

			default:
				UE_LOGF(LogImageWriteQueue, Warning, "Can't write read back pixels in %ls, dropped them.", GPixelFormats[Pixels.Format].Name);
				return nullptr;
			}
		}

		/**
		 * Converts pixel data holding Source encoded values to Target. Target sRGB yields 8-bit sRGB codes. Target Linear keeps the
		 * precision of float pixel data, and decodes 8-bit sRGB pixels to float.
		 */
		TUniquePtr<FImagePixelData> ConvertEncoding(TUniquePtr<FImagePixelData>&& PixelData, EGammaSpace Source, EGammaSpace Target)
		{
			const EImagePixelType Type = PixelData->GetType();

			// Only float pixels are Pow22 (see ReadPixelData); decoding them leaves the linear case below.
			if (Source == EGammaSpace::Pow22)
			{
				if (Type == EImagePixelType::Float16)
				{
					DecodeToLinear(static_cast<TImagePixelData<FFloat16Color>&>(*PixelData).Pixels, Source);
				}
				else
				{
					DecodeToLinear(static_cast<TImagePixelData<FLinearColor>&>(*PixelData).Pixels, Source);
				}
				Source = EGammaSpace::Linear;
			}

			if (Source == Target && (Type == EImagePixelType::Color || Target == EGammaSpace::Linear))
			{
				return MoveTemp(PixelData);
			}

			const FIntPoint Size = PixelData->GetSize();
			if (Target == EGammaSpace::sRGB)
			{
				// Float values that already are sRGB codes are only quantized: half floats don't round-trip a decode and encode exactly.
				const bool bQuantizeOnly = Source == EGammaSpace::sRGB;
				TArray64<FColor> Colors;
				Colors.SetNumUninitialized(int64(Size.X) * Size.Y);
				FImageCore::CopyImage(PixelData->GetImageView(), FImageView(Colors.GetData(), Size.X, Size.Y, bQuantizeOnly ? EGammaSpace::Linear : EGammaSpace::sRGB));
				TUniquePtr<FImagePixelData> Result = MakeUnique<TImagePixelData<FColor>>(Size, MoveTemp(Colors));
				Result->SetSRGB(true);
				return Result;
			}

			// sRGB to linear.
			switch (Type)
			{
			case EImagePixelType::Float16:
				DecodeToLinear(static_cast<TImagePixelData<FFloat16Color>&>(*PixelData).Pixels, Source);
				return MoveTemp(PixelData);

			case EImagePixelType::Float32:
				DecodeToLinear(static_cast<TImagePixelData<FLinearColor>&>(*PixelData).Pixels, Source);
				return MoveTemp(PixelData);

			default:
			{
				// 8-bit can't hold linear color without banding, so it's decoded to float.
				TArray64<FLinearColor> Colors;
				Colors.SetNumUninitialized(int64(Size.X) * Size.Y);
				FImageCore::CopyImage(PixelData->GetImageView(), FImageView(Colors.GetData(), Size.X, Size.Y));
				return MakeUnique<TImagePixelData<FLinearColor>>(Size, MoveTemp(Colors));
			}
			}
		}

		/** Formats whose image wrappers only store 8-bit pixels, converting float input to sRGB codes. */
		bool Is8BitOnlyFormat(EImageFormat Format)
		{
			return Format == EImageFormat::JPEG || Format == EImageFormat::GrayscaleJPEG || Format == EImageFormat::UEJPEG
				|| Format == EImageFormat::GrayscaleUEJPEG || Format == EImageFormat::BMP || Format == EImageFormat::TGA;
		}

		/** Quantizes float pixel data to 8-bit without encoding it, labeled linear so the writer stores the codes unchanged. */
		TUniquePtr<FImagePixelData> QuantizeLinear(TUniquePtr<FImagePixelData>&& PixelData)
		{
			if (PixelData->GetType() == EImagePixelType::Color)
			{
				return MoveTemp(PixelData);
			}

			const FIntPoint Size = PixelData->GetSize();
			TArray64<FColor> Colors;
			Colors.SetNumUninitialized(int64(Size.X) * Size.Y);
			FImageCore::CopyImage(PixelData->GetImageView(), FImageView(Colors.GetData(), Size.X, Size.Y, EGammaSpace::Linear));
			TUniquePtr<FImagePixelData> Result = MakeUnique<TImagePixelData<FColor>>(Size, MoveTemp(Colors));
			Result->SetSRGB(false);
			return Result;
		}

		/** Converts the pixels' encoding on the write thread rather than the rendering thread, then writes them. */
		class FEncodingImageWriteTask final : public IImageWriteTaskBase
		{
		public:
			FEncodingImageWriteTask(TUniquePtr<FImageWriteTask>&& InTask, EGammaSpace InSource, EGammaSpace InTarget)
				: Task(MoveTemp(InTask))
				, Source(InSource)
				, Target(InTarget)
			{
			}

			virtual bool RunTask() override
			{
				Task->PixelData = ConvertEncoding(MoveTemp(Task->PixelData), Source, Target);

				// The writer would encode linear float values as sRGB codes when converting them to 8-bit.
				if (Target == EGammaSpace::Linear && Is8BitOnlyFormat(Task->Format))
				{
					Task->PixelData = QuantizeLinear(MoveTemp(Task->PixelData));
				}
				return Task->RunTask();
			}

			virtual void OnAbandoned() override
			{
				Task->OnAbandoned();
			}

		private:
			TUniquePtr<FImageWriteTask> Task;
			EGammaSpace Source;
			EGammaSpace Target;
		};
	}

	TUniqueFunction<void(const FResult&)> MakeReadbackFileSink(const TSharedRef<IImageWriteQueue, ESPMode::ThreadSafe>& WriteQueue, const FImageWriteTaskOptions& Options,
		IImageWriteQueueModule::FReadbackSourceEncoding&& GetSource, EGammaSpace Target, TPromise<bool>&& Completion)
	{
		return [WeakWriteQueue = TWeakPtr<IImageWriteQueue, ESPMode::ThreadSafe>(WriteQueue), Options, GetSource = MoveTemp(GetSource), Target, Completion = MoveTemp(Completion)](const FResult& Result) mutable
		{
			const TSharedPtr<IImageWriteQueue, ESPMode::ThreadSafe> WriteQueue = WeakWriteQueue.Pin();
			const EGammaSpace Source = Result.HasPixels() ? GetSource(Result.Data) : EGammaSpace::Invalid;
			TUniquePtr<FImagePixelData> PixelData = WriteQueue && Result.HasPixels() ? ReadPixelData(Result.Pixels, Source, Target) : nullptr;
			if (!PixelData)
			{
				Completion.SetValue(false);
				return;
			}

			TUniquePtr<FImageWriteTask> ImageTask = MakeUnique<FImageWriteTask>(Options);

			// 8-bit outputs' alpha isn't meaningful, and PNG drops RGB under zero alpha. Float outputs keep theirs in other formats (e.g. TGA).
			const bool bWrites8Bit = PixelData->GetType() == EImagePixelType::Color || Target == EGammaSpace::sRGB;
			if (bWrites8Bit || ImageTask->Format == EImageFormat::PNG)
			{
				ImageTask->AddPreProcessorToSetAlphaOpaque();
			}

			ImageTask->PixelData = MoveTemp(PixelData);

			// Blocks the rendering thread while the queue is at capacity: backpressure for captures that write every frame, which
			// would otherwise drop writes.
			WriteQueue->Enqueue(MakeUnique<FEncodingImageWriteTask>(MoveTemp(ImageTask), Source, Target)).Next([Completion = MoveTemp(Completion)](bool bWritten) mutable
			{
				Completion.SetValue(bWritten);
			});
		};
	}

	TUniqueFunction<void(const FResult&)> MakeReadbackPipeSink(const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, IImageWriteQueueModule::FReadbackSourceEncoding&& GetSource,
		EGammaSpace Target, TPromise<bool>&& Completion)
	{
		return [Pipe, GetSource = MoveTemp(GetSource), Target, Completion = MoveTemp(Completion)](const FResult& Result) mutable
		{
			const EGammaSpace Source = Result.HasPixels() ? GetSource(Result.Data) : EGammaSpace::Invalid;
			TUniquePtr<FImagePixelData> PixelData = Result.HasPixels() ? ReadPixelData(Result.Pixels, Source, Target) : nullptr;
			if (!PixelData)
			{
				Completion.SetValue(false);
				return;
			}

			Pipe->Push(ConvertEncoding(MoveTemp(PixelData), Source, Target));
			Completion.SetValue(true);
		};
	}
}
