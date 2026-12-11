// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceCaptureSubsystem.h"
#include "ShowFlags/EditorShowFlags.h"
#include "SceneCaptureErrors.h"

// Windows headers can leak this macro from another source file in a unity build.
#ifdef LoadImage
#undef LoadImage
#endif

#include "Engine/Engine.h"
#include "ColorManagement/TransferFunctions.h"
#include "Engine/GameViewportClient.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ImageCore.h"
#include "ImageCoreUtils.h"
#include "ImageParallelFor.h"
#include "ImageUtils.h"
#include "IImageWrapperModule.h"
#include "Math/Float16Color.h"
#include "Misc/App.h"
#include "Misc/CString.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderRequest.h"
#include "RenderCommandFence.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "RHISurfaceDataConversion.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "Tasks/Task.h"
#include "Slate/SceneViewport.h"
#include "TextureResource.h"
#include "UObject/GCObject.h"

#include <cerrno>

#if WITH_EDITOR
#include "Recording/EditorViewportRegistry.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(RenderResourceCaptureSubsystem)

namespace UE::RenderResourceCapture::Private
{
	using namespace UE::Renderer::Requests;

	constexpr int64 BytesPerMiB = 1024 * 1024;

	TAutoConsoleVariable<FString> CVarMaxRetainedOutputBytes(
		TEXT("r.RenderResourceCapture.MaxRetainedOutputBytes"),
		TEXT("268435456"), // 256 * 1024 * 1024
		TEXT("Maximum estimated retained broker output bytes shared across captures. Includes whole retained textures (using RHI platform size estimates), all mips/slices/samples and buffer outputs, including outputs not read back. A signed 64-bit decimal byte count; zero, negative or invalid values disable output admission.\n")
		TEXT("Excludes producer scratch, readback staging, CPU copies and encoding; this is not a total GPU or host memory limit."),
		ECVF_Default);

	uint64 ParseRetainedOutputBytes(FString Value)
	{
		Value.TrimStartAndEndInline();
		TCHAR* End = nullptr;
		errno = 0;
		const int64 Bytes = FCString::Strtoi64(*Value, &End, 10);
		return errno != ERANGE && End == *Value + Value.Len() && Bytes >= 0 ? uint64(Bytes) : 0;
	}

	struct FCaptureOutputBudget
	{
		TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> Budget;
		FDelegateHandle ChangedHandle;

		FCaptureOutputBudget()
			: Budget(MakeShared<FOutputResourceBudget, ESPMode::ThreadSafe>(
				ParseRetainedOutputBytes(CVarMaxRetainedOutputBytes.GetValueOnAnyThread())))
		{
			// String CVars have no render-thread shadow; publish the parsed byte limit.
			ChangedHandle = CVarMaxRetainedOutputBytes.AsVariable()->OnChangedDelegate().AddLambda([this](IConsoleVariable* Variable)
			{
				Budget->SetMaxBytes(ParseRetainedOutputBytes(Variable->GetString()));
			});
		}

		~FCaptureOutputBudget()
		{
			CVarMaxRetainedOutputBytes.AsVariable()->OnChangedDelegate().Remove(ChangedHandle);
		}
	};

	FCaptureOutputBudget GCaptureOutputBudget;

	/** Serialize worker writes, including those still running after subsystem shutdown. */
	FCriticalSection GFileWriteMutex;

	TAutoConsoleVariable<float> CVarTimeoutSeconds(
		TEXT("r.RenderResourceCapture.TimeoutSeconds"),
		5.0f,
		TEXT("Seconds a render resource capture waits for its matching render and readback before failing, read when the capture starts."),
		ECVF_Default);

	/** Byte count for error messages: whole bytes below 1 MiB, otherwise MiB with one decimal. */
	FString FormatBytes(int64 Bytes)
	{
		return Bytes < BytesPerMiB
			? FString::Printf(TEXT("%lld bytes"), Bytes)
			: FString::Printf(TEXT("%.1f MiB"), double(Bytes) / double(BytesPerMiB));
	}

	/** How a capture finished: its response, or the code and reason of the error that ended it. */
	struct FCaptureOutcome
	{
		/** Ok when the capture succeeded; otherwise the error's code. */
		EResultCode Code = EResultCode::Ok;
		/** Why the capture failed; empty on success. */
		FString Reason;
		/** The captured outputs; set only on success. */
		FRenderResourceCaptureResponse Response;
	};

	/** Full path of the directory file captures are written under: RenderResourceCaptures in the project's Saved directory. */
	FString GetCaptureDirectory()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("RenderResourceCaptures"));
	}

	/** Resolve FilePath against the capture directory and check its extension and containment; on failure, Reason explains why. */
	bool ResolveFilePath(FString& FilePath, FString& Reason)
	{
		const FString Directory = GetCaptureDirectory();
		if (!FPaths::IsRelative(FilePath))
		{
			Reason = FString::Printf(TEXT("FilePath must be relative to %s."), *Directory);

			return false;
		}

		const FString Extension = FPaths::GetExtension(FilePath);
		if (!Extension.Equals(TEXT("bin"), ESearchCase::IgnoreCase)
			&& !Extension.Equals(TEXT("png"), ESearchCase::IgnoreCase)
			&& !Extension.Equals(TEXT("exr"), ESearchCase::IgnoreCase))
		{
			Reason = TEXT("FilePath must name a .bin, .png, or .exr file.");

			return false;
		}

		const FString FullPath = FPaths::ConvertRelativePathToFull(Directory, FilePath);
		// Saved is trusted local storage; this lexical check does not resolve symlinks.
		if (!FPaths::IsUnderDirectory(FullPath, Directory))
		{
			Reason = FString::Printf(TEXT("FilePath must stay inside %s."), *Directory);

			return false;
		}

		FilePath = FullPath;

		return true;
	}

	/** Whether FilePath requests image encoding rather than raw storage. */
	bool IsImageFile(const FString& FilePath)
	{
		return !FilePath.IsEmpty() && !FPaths::GetExtension(FilePath).Equals(TEXT("bin"), ESearchCase::IgnoreCase);
	}

	ERawImageFormat::Type GetCaptureImageFormat(EPixelFormat Format)
	{
		if (Format == PF_A2B10G10R10)
		{
			// Packed 10-bit samples are explicitly unpacked by the file writer.
			return ERawImageFormat::RGBA32F;
		}
		const ERawImageFormat::Type ImageFormat = FImageCoreUtils::GetRawImageFormatForPixelFormat(Format);
		if (ImageFormat == ERawImageFormat::Invalid)
		{
			return ImageFormat;
		}
		// The engine mapping includes approximate matches; only exact storage layouts can be viewed without conversion.
		// Its reverse mapping prefers half-float textures for RGBA32F, and RGBA8 is explicitly swizzled by the writer.
		const EPixelFormat ExactFormat = ImageFormat == ERawImageFormat::RGBA32F
			? PF_A32B32G32R32F : FImageCoreUtils::GetPixelFormatForRawImageFormat(ImageFormat);
		return Format == ExactFormat || Format == PF_R8G8B8A8 ? ImageFormat : ERawImageFormat::Invalid;
	}

	bool WriteCaptureFile(TArray<uint8> Bytes, const FRenderResourceCaptureTexture& Texture, const FString& FilePath, bool bInvertAlpha, bool bFinalColor)
	{
		FScopeLock Lock(&GFileWriteMutex);
		if (!IsImageFile(FilePath))
		{
			return FFileHelper::SaveArrayToFile(Bytes, *FilePath);
		}

		const ERawImageFormat::Type Format = GetCaptureImageFormat(Texture.Format);
		if (Format == ERawImageFormat::Invalid || Texture.Size.X <= 0 || Texture.Size.Y <= 0)
		{
			return false;
		}
		const bool bPacked10Bit = Texture.Format == PF_A2B10G10R10;
		const int32 SourceBytesPerPixel = bPacked10Bit ? sizeof(uint32) : ERawImageFormat::GetBytesPerPixel(Format);
		if (int64(Texture.Size.X) * SourceBytesPerPixel != Texture.RowStrideBytes
			|| int64(Texture.RowStrideBytes) * Texture.Size.Y != Bytes.Num())
		{
			return false;
		}

		// ImageCore's 8-bit color layout is BGRA; change only the worker's owned copy, never returned raw bytes.
		if (Texture.Format == PF_R8G8B8A8)
		{
			for (int32 Index = 0; Index < Bytes.Num(); Index += 4)
			{
				Swap(Bytes[Index], Bytes[Index + 2]);
			}
		}

		FImage UnpackedImage;
		FImageView Image;
		if (bPacked10Bit)
		{
			const bool bPng = bFinalColor && FilePath.EndsWith(TEXT(".png"), ESearchCase::IgnoreCase);
			UnpackedImage.Init(Texture.Size.X, Texture.Size.Y, bPng ? ERawImageFormat::BGRA8 : ERawImageFormat::RGBA32F,
				bPng ? EGammaSpace::sRGB : EGammaSpace::Linear);
			FImageCore::ImageParallelFor(TEXT("RenderResourceCapture.Unpack10Bit"), UnpackedImage, [&Bytes, &Texture, bFinalColor](const FImageView& Part, int64 StartY)
			{
				uint8* Source = Bytes.GetData() + StartY * Texture.RowStrideBytes;
				// TODO: Resolve the output transfer function from metadata; packed final Color currently assumes SDR sRGB.
				if (Part.Format == ERawImageFormat::BGRA8)
				{
					ConvertRawR10G10B10A2DataToFColor(Part.SizeX, Part.SizeY, Source, Texture.RowStrideBytes, Part.AsBGRA8().GetData());
					return;
				}
				ConvertRawA2B10G10R10DataToFLinearColor(Part.SizeX, Part.SizeY,
					Source, Texture.RowStrideBytes, Part.AsRGBA32F().GetData());
				if (bFinalColor)
				{
					for (FLinearColor& Pixel : Part.AsRGBA32F())
					{
						Pixel.R = UE::Color::DecodeSRGB(Pixel.R);
						Pixel.G = UE::Color::DecodeSRGB(Pixel.G);
						Pixel.B = UE::Color::DecodeSRGB(Pixel.B);
					}
				}
			});
			Image = UnpackedImage;
			Bytes.Empty();
		}
		else
		{
			// TODO: Resolve the output transfer function from metadata; 8-bit final Color currently assumes SDR sRGB.
			// Tagging it sRGB leaves PNG bytes unchanged and decodes it to linear for EXR. Other formats are always linear.
			const EGammaSpace GammaSpace = bFinalColor && ERawImageFormat::GetFormatNeedsGammaSpace(Format) ? EGammaSpace::sRGB : EGammaSpace::Linear;
			Image = FImageView(Bytes.GetData(), Texture.Size.X, Texture.Size.Y, 1, Format, GammaSpace);
		}
		if (bInvertAlpha)
		{
			FImageCore::InvertAlpha(Image);
		}
		if (bFinalColor && FilePath.EndsWith(TEXT(".png"), ESearchCase::IgnoreCase) && Image.Format != ERawImageFormat::BGRA8)
		{
			// TODO: Replace final Color encoding assumptions with explicit source/output encodings.
			FImage PngImage(Texture.Size.X, Texture.Size.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
			FImageCore::CopyImage(Image, PngImage);
			return FImageUtils::SaveImageByExtension(*FilePath, PngImage);
		}
		return FImageUtils::SaveImageByExtension(*FilePath, Image);
	}

	/** Check a texture output's crop and scale; on failure, Reason explains the problem. */
	bool ValidateTextureRequest(const FRenderResourceCaptureTextureRequest& Texture, FString& Reason)
	{
		if (!FMath::IsFinite(Texture.CropMin.X) || !FMath::IsFinite(Texture.CropMin.Y)
			|| !FMath::IsFinite(Texture.CropMax.X) || !FMath::IsFinite(Texture.CropMax.Y)
			|| Texture.CropMin.X < 0 || Texture.CropMin.Y < 0 || Texture.CropMax.X > 1 || Texture.CropMax.Y > 1
			|| Texture.CropMin.X >= Texture.CropMax.X || Texture.CropMin.Y >= Texture.CropMax.Y)
		{
			Reason = TEXT("Crop must be finite, nonempty, and inside normalized [0, 1] output coordinates.");

			return false;
		}

		// Bound scale by the source size; the budget counts retained allocations, not readback bytes.
		if (!FMath::IsFinite(Texture.Scale) || Texture.Scale <= 0 || Texture.Scale > 1)
		{
			Reason = TEXT("Scale must be finite and in (0, 1].");

			return false;
		}

		return true;
	}

	/**
	 * Check the caller's settings before a capture starts, and resolve its file paths. An empty output list requests the
	 * endpoint's only output. On failure, Reason explains the first problem.
	 */
	bool ValidateRequest(FRenderResourceCaptureRequest& Request, FString& Reason)
	{
		if (Request.AcceptedAccess > ERenderEndpointAccess::Private)
		{
			Reason = TEXT("AcceptedAccess must be Public, Internal, or Private.");

			return false;
		}

		if (Request.Endpoint.IsNone() || Request.ViewIndex < 0)
		{
			Reason = TEXT("Endpoint must be named, and ViewIndex must be nonnegative.");

			return false;
		}

		if (Request.Outputs.IsEmpty())
		{
			Request.Outputs.AddDefaulted();
		}

		TSet<FName> Names;
		TSet<FString> FilePaths;
		for (FRenderResourceCaptureOutputRequest& Output : Request.Outputs)
		{
			if (Output.Name.IsNone() && Request.Outputs.Num() > 1)
			{
				Reason = TEXT("An unnamed output selects the endpoint's only output, so it must be the only output requested.");

				return false;
			}

			bool bNameRequested = false;
			Names.Add(Output.Name, &bNameRequested);
			if (bNameRequested)
			{
				Reason = FString::Printf(TEXT("Output %s is requested more than once."), *Output.Name.ToString());

				return false;
			}

			if (!ValidateTextureRequest(Output.Texture, Reason))
			{
				return false;
			}

			if (!Output.FilePath.IsEmpty())
			{
				if (!ResolveFilePath(Output.FilePath, Reason))
				{
					return false;
				}

				bool bFileNamed = false;
				FilePaths.Add(Output.FilePath, &bFileNamed);
				if (bFileNamed)
				{
					Reason = FString::Printf(TEXT("Outputs must write to different files; %s is named more than once."), *Output.FilePath);

					return false;
				}
			}
		}

		return true;
	}

	/** Uncompressed formats whose pixels are returned exactly as stored. */
	bool IsSupportedReadbackFormat(EPixelFormat Format)
	{
		switch (Format)
		{
		case PF_G8: case PF_R8_UINT:
		case PF_G16: case PF_R16F: case PF_R16_UINT:
		case PF_B8G8R8A8: case PF_R8G8B8A8: case PF_A2B10G10R10:
		case PF_R32_FLOAT: case PF_R32_UINT: case PF_G16R16F:
		case PF_FloatRGBA: case PF_G32R32F:
		case PF_A32B32G32R32F:
			return true;

		default:
			return false;
		}
	}

	// Readbacks copy mapped RHI storage as is, and responses document little-endian multibyte values.
	static_assert(PLATFORM_LITTLE_ENDIAN, "Render resource capture readback does not implement byte swapping.");

	/** Strip RHI row padding without interpreting or converting any sample bits. */
	bool PackRows(const void* Source, int32 RowPitchPixels, int32 BufferHeight, int32 BytesPerPixel, const FRenderResourceCaptureTexture& Layout, TArray<uint8>& OutData)
	{
		if (!Source || Layout.Size.X <= 0 || Layout.Size.Y <= 0 || BytesPerPixel <= 0
			|| RowPitchPixels < Layout.Size.X || BufferHeight < Layout.Size.Y
			|| int64(Layout.Size.X) * BytesPerPixel != Layout.RowStrideBytes
			|| int64(Layout.RowStrideBytes) * Layout.Size.Y > MAX_int32)
		{
			return false;
		}

		OutData.SetNumUninitialized(Layout.RowStrideBytes * Layout.Size.Y);
		for (int32 Row = 0; Row < Layout.Size.Y; ++Row)
		{
			FMemory::Memcpy(OutData.GetData() + int64(Row) * Layout.RowStrideBytes,
				static_cast<const uint8*>(Source) + int64(Row) * RowPitchPixels * BytesPerPixel, Layout.RowStrideBytes);
		}

		return true;
	}

	/** Whether a texture output is cropped or scaled, which a buffer output does not support. */
	bool HasTextureTransform(const FRenderResourceCaptureTextureRequest& Texture)
	{
		return Texture.CropMin != FVector2D::ZeroVector || Texture.CropMax != FVector2D::UnitVector || Texture.Scale != 1.0f;
	}

	/** Broker request for one endpoint. Each output's crop or scale becomes its transform; an unnamed output's applies to the primary output. */
	TSharedRef<FRequest> MakeBrokerRequest(const FRenderResourceCaptureRequest& Request)
	{
		TSharedRef<FRequest> BrokerRequest = MakeShared<FRequest>();
		BrokerRequest->Endpoint = Request.Endpoint;
		BrokerRequest->AcceptedAccess = Request.AcceptedAccess;
		BrokerRequest->Context = Request.Context;
		BrokerRequest->ViewIndex = Request.ViewIndex;
		BrokerRequest->Parameters = Request.Parameters;
		BrokerRequest->OutputBudget = GCaptureOutputBudget.Budget;

		for (const FRenderResourceCaptureOutputRequest& Output : Request.Outputs)
		{
			if (HasTextureTransform(Output.Texture))
			{
				FOutputTransform& Transform = BrokerRequest->OutputTransforms.Add(Output.Name);
				Transform.Crop = FBox2f(FVector2f(Output.Texture.CropMin), FVector2f(Output.Texture.CropMax));
				Transform.MinScale = Output.Texture.Scale;
				Transform.MaxScale = Output.Texture.Scale;
			}
		}

		BrokerRequest->CreateDefaultResponsePool(1);

		return BrokerRequest;
	}

	/** The render-thread side of one capture: its broker request, broker response and readbacks. Fields are grouped by the threads that may touch them. */
	struct FCaptureState
	{
		/** InRequest must have passed ValidateRequest, so it names at least one output. */
		explicit FCaptureState(const FRenderResourceCaptureRequest& InRequest)
			: Request(InRequest), BrokerRequest(MakeBrokerRequest(Request)) {}

		// Unchanged after construction.
		/** The caller's capture settings. */
		FRenderResourceCaptureRequest Request;
		/** The broker request attached to view families; the renderer answers it with broker responses. */
		const TSharedRef<FRequest> BrokerRequest;

		// Shared between the game and render threads.
		/** Set by the game thread once the caller no longer wants the response. */
		std::atomic<bool> Abandoned{false};
		/** Set by the game thread when it enqueues a poll, cleared by the render thread after the poll runs. */
		std::atomic<bool> PollQueued{false};
		/** Set by the render thread once all readback bytes are in CPU memory, ending the render/readback timeout. */
		std::atomic<bool> ReadbackComplete{false};
		/** Set by the render thread once it has no work left for this capture, publishing Outcome to the game thread. */
		std::atomic<bool> Finished{false};
		/** Built by the render thread; the game thread may take it once Finished is set. Ignored once abandoned. */
		FCaptureOutcome Outcome;

		// Render thread only.
		/** The GPU readback of one requested output. */
		struct FOutputReadback
		{
			/** Readback of a buffer output. */
			TUniquePtr<FRHIGPUBufferReadback> Buffer;
			/** Readback of a texture output. */
			TUniquePtr<FRHIGPUTextureReadback> Texture;
			/** Size of one texture pixel in bytes, in the format being read back. */
			int32 BytesPerPixel = 0;
		};

		/** Background write of one output's bytes to its FilePath. */
		struct FOutputWrite
		{
			/** Index of the output in Request.Outputs and the response's Outputs. */
			int32 OutputIndex = 0;
			/** The write, which owns the bytes; true once they are saved. */
			UE::Tasks::TTask<bool> Task;
		};

		/** The broker response; holding it keeps its output resources from being reused until the readbacks complete. */
		FResponseHandle BrokerResponse;
		/** One per requested output, in request order, from when the readbacks are issued until their bytes are copied. */
		TArray<FOutputReadback, TInlineAllocator<1>> Readbacks;
		/** One per output that names a FilePath, from when the bytes are copied until the capture finishes. */
		TArray<FOutputWrite, TInlineAllocator<1>> Writes;

		/**
		 * Report object references held by the request and the broker request, which are unchanged after construction.
		 * Outcome needs no reporting: only Ok responses are kept, whose actual parameters are the request's own, and producer
		 * data is plain data. Producer data holding strong object references would need GC handling in the broker's queue first.
		 */
		void AddReferencedObjects(FReferenceCollector& Collector)
		{
			Request.Parameters.AddStructReferencedObjects(Collector);
			BrokerRequest->Parameters.AddStructReferencedObjects(Collector);
		}

		/**
		 * Advance the capture one step: begin the readbacks once the broker responds, end them once the GPU is done, end the
		 * file writes once they complete, or release an abandoned capture.
		 */
		void Poll(FRHICommandListImmediate& RHICmdList)
		{
			check(IsInRenderingThread());
			if (Finished.load() || IsReadbackPending() || IsWritePending())
			{
				return;
			}

			// An abandoned capture's result is already complete; release its resources now that no readback or write is in flight.
			if (Abandoned.load())
			{
				Finish();
			}
			else if (!Writes.IsEmpty())
			{
				EndWrites();
			}
			else if (Readbacks.IsEmpty())
			{
				TryBeginReadbacks(RHICmdList);
			}
			else
			{
				EndReadbacks();
			}
		}

		/** Release render-thread resources and publish the outcome to the game thread. */
		void Finish()
		{
			check(IsInRenderingThread());
			Readbacks.Reset();
			Writes.Reset();
			BrokerResponse = FResponseHandle();
			// An abandoned capture may still have a queued response; release its renderer outputs.
			while (BrokerRequest->DequeueResponse())
			{
			}
			Finished.store(true);
		}

	private:
		/** A requested output found in the broker response: a texture or a buffer, and its size in bytes. */
		struct FSelectedOutput
		{
			const FResponseTexture* Texture = nullptr;
			const FResponseBuffer* Buffer = nullptr;
			int64 ByteCount = 0;
		};

		/** Whether an issued readback has not completed on the GPU yet. */
		bool IsReadbackPending() const
		{
			return Readbacks.ContainsByPredicate([](const FOutputReadback& Readback)
			{
				return (Readback.Buffer && !Readback.Buffer->IsReady()) || (Readback.Texture && !Readback.Texture->IsReady());
			});
		}

		/** Whether a started file write has not completed yet. */
		bool IsWritePending() const
		{
			return Writes.ContainsByPredicate([](const FOutputWrite& Write) { return !Write.Task.IsCompleted(); });
		}

		/** Returns false after finishing with an error when one output's ByteCount reaches the 2 GiB data limit. */
		bool CheckOutputSize(FName Name, int64 ByteCount)
		{
			if (ByteCount > MAX_int32)
			{
				FinishWithError(EResultCode::Unavailable, FString::Printf(
					TEXT("%s needs %s; each output must be below 2 GiB. Request a smaller crop or scale."), *Name.ToString(), *FormatBytes(ByteCount)));

				return false;
			}

			return true;
		}

		/** Finish with an error, dropping any partially captured output. */
		void FinishWithError(EResultCode Code, FString Reason)
		{
			Outcome = FCaptureOutcome{Code, MoveTemp(Reason)};
			Finish();
		}

		/**
		 * Take the broker response, if one has arrived, and read back every requested output. All outputs are validated
		 * before any readback is issued.
		 */
		void TryBeginReadbacks(FRHICommandListImmediate& RHICmdList)
		{
			BrokerResponse = BrokerRequest->DequeueResponse();
			if (!BrokerResponse)
			{
				return;
			}

			// Never silently expose a Partial or failed response as a successful capture.
			if (BrokerResponse->ResultCode != EResultCode::Ok)
			{
				FString Reason = BrokerResponse->Reason.ToString();
				if (Reason.IsEmpty())
				{
					Reason = TEXT("Renderer did not fulfill the exact request.");
				}

				FinishWithError(BrokerResponse->ResultCode, MoveTemp(Reason));

				return;
			}

			Outcome.Response.FrameNumber = static_cast<int64>(BrokerResponse->FrameNumber);
			Outcome.Response.ActualParameters = BrokerResponse->RequestParameters;
			Outcome.Response.ProducerData = BrokerResponse->Data;

			const int32 NumOutputs = Request.Outputs.Num();
			TArray<FSelectedOutput, TInlineAllocator<1>> Selected;
			Selected.SetNum(NumOutputs);
			Outcome.Response.Outputs.SetNum(NumOutputs);
			for (int32 Index = 0; Index < NumOutputs; ++Index)
			{
				FSelectedOutput& Item = Selected[Index];
				if (!SelectOutput(Request.Outputs[Index], Item)
					|| !(Item.Buffer ? PrepareBuffer(*Item.Buffer, Outcome.Response.Outputs[Index], Item.ByteCount) : PrepareTexture(*Item.Texture, Outcome.Response.Outputs[Index], Item.ByteCount)))
				{
					return;
				}

				if (IsImageFile(Request.Outputs[Index].FilePath))
				{
					if (Item.Buffer)
					{
						FinishWithError(EResultCode::BadRequest, FString::Printf(
							TEXT("%s is a buffer; use a .bin file or return its bytes in Data."), *Item.Buffer->Name.ToString()));
						return;
					}
					if (GetCaptureImageFormat(Outcome.Response.Outputs[Index].Texture.Format) == ERawImageFormat::Invalid)
					{
						FinishWithError(EResultCode::NotImplemented, FString::Printf(
							TEXT("Image export does not support %s; use a .bin file or return its bytes in Data."),
							*Outcome.Response.Outputs[Index].Texture.PixelFormat));
						return;
					}
				}

			}

			// The broker's extracted pooled resources outlive its graph. Establish copy access in a new graph.
			Readbacks.SetNum(NumOutputs);
			FRDGBuilder GraphBuilder(RHICmdList);
			for (int32 Index = 0; Index < NumOutputs; ++Index)
			{
				const FSelectedOutput& Item = Selected[Index];
				FOutputReadback& Readback = Readbacks[Index];
				if (Item.Buffer)
				{
					Outcome.Response.Outputs[Index].Data.SetNumUninitialized(int32(Item.ByteCount));
					Readback.Buffer = MakeUnique<FRHIGPUBufferReadback>(TEXT("RenderResourceCapture"));
					AddEnqueueCopyPass(GraphBuilder, Readback.Buffer.Get(), GraphBuilder.RegisterExternalBuffer(Item.Buffer->Buffer), uint32(Item.ByteCount));
				}
				else
				{
					Readback.BytesPerPixel = GPixelFormats[Outcome.Response.Outputs[Index].Texture.Format].BlockBytes;
					Readback.Texture = MakeUnique<FRHIGPUTextureReadback>(TEXT("RenderResourceCapture"));
					AddEnqueueCopyPass(GraphBuilder, Readback.Texture.Get(), GraphBuilder.RegisterExternalTexture(Item.Texture->Texture), FResolveRect(Item.Texture->Transform.Viewport));
				}
			}

			GraphBuilder.Execute();
		}

		/**
		 * Find a requested output in the broker response: the one it names, or the response's only output when it names none.
		 * Returns false after finishing with an error when there is no such output, or when a buffer is cropped or scaled.
		 */
		bool SelectOutput(const FRenderResourceCaptureOutputRequest& OutputRequest, FSelectedOutput& OutSelected)
		{
			// Names of the response's outputs, built only for error messages.
			const auto JoinOutputNames = [this]()
			{
				TArray<FString> Names;
				for (const FResponseTexture& Item : BrokerResponse->Textures)
				{
					Names.Add(Item.Name.ToString());
				}
				for (const FResponseBuffer& Item : BrokerResponse->Buffers)
				{
					Names.Add(Item.Name.ToString());
				}

				return Names.IsEmpty() ? FString(TEXT("none")) : FString::Join(Names, TEXT(", "));
			};

			const FName Name = OutputRequest.Name;
			if (Name.IsNone())
			{
				const int32 NumOutputs = BrokerResponse->Textures.Num() + BrokerResponse->Buffers.Num();
				if (NumOutputs != 1)
				{
					FinishWithError(EResultCode::BadRequest, NumOutputs == 0
						? FString::Printf(TEXT("%s returned no outputs."), *Request.Endpoint.ToString())
						: FString::Printf(TEXT("%s returned several outputs (%s); name them in Outputs."), *Request.Endpoint.ToString(), *JoinOutputNames()));

					return false;
				}

				OutSelected.Texture = BrokerResponse->Textures.IsEmpty() ? nullptr : &BrokerResponse->Textures[0];
				OutSelected.Buffer = BrokerResponse->Buffers.IsEmpty() ? nullptr : &BrokerResponse->Buffers[0];
			}
			else
			{
				OutSelected.Texture = BrokerResponse->Textures.FindByPredicate([Name](const FResponseTexture& Item) { return Item.Name == Name; });
				OutSelected.Buffer = OutSelected.Texture ? nullptr : BrokerResponse->Buffers.FindByPredicate([Name](const FResponseBuffer& Item) { return Item.Name == Name; });
				if (!OutSelected.Texture && !OutSelected.Buffer)
				{
					FinishWithError(EResultCode::BadRequest, FString::Printf(TEXT("%s has no output %s; it returned %s."),
						*Request.Endpoint.ToString(), *Name.ToString(), *JoinOutputNames()));

					return false;
				}
			}

			if (OutSelected.Buffer && HasTextureTransform(OutputRequest.Texture))
			{
				FinishWithError(EResultCode::BadRequest, FString::Printf(
					TEXT("%s is a buffer; buffer outputs require CropMin (0, 0), CropMax (1, 1), and Scale 1."), *OutSelected.Buffer->Name.ToString()));

				return false;
			}

			return true;
		}

		/** Validate a selected buffer output and describe it in Output. Returns false after finishing with an error. */
		bool PrepareBuffer(const FResponseBuffer& Buffer, FRenderResourceCaptureOutput& Output, int64& OutByteCount)
		{
			if (!Buffer.Buffer)
			{
				FinishWithError(EResultCode::InternalError, TEXT("The selected buffer output has no buffer."));

				return false;
			}

			const FRDGBufferDesc& Desc = Buffer.Buffer->Desc;
			const uint64 ByteCount = uint64(Desc.BytesPerElement) * Desc.NumElements;
			FRHIBuffer* RHIBuffer = Buffer.Buffer->GetRHI();
			if (!RHIBuffer || ByteCount == 0 || ByteCount > RHIBuffer->GetSize())
			{
				FinishWithError(EResultCode::Unavailable, TEXT("Buffer capture requires a nonempty RHI resource covering the output size."));

				return false;
			}

			if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ReservedResource))
			{
				FinishWithError(EResultCode::NotImplemented, TEXT("Buffer capture requires a regular, fully allocated buffer."));

				return false;
			}

			if (!EnumHasAnyFlags(RHIBuffer->GetUsage(), EBufferUsageFlags::SourceCopy))
			{
				FinishWithError(EResultCode::NotImplemented, TEXT("Buffer capture requires a buffer created with SourceCopy usage."));

				return false;
			}

			if (!CheckOutputSize(Buffer.Name, int64(ByteCount)))
			{
				return false;
			}

			Output.Name = Buffer.Name;
			Output.Kind = ERenderResourceCaptureOutputKind::Buffer;
			OutByteCount = int64(ByteCount);

			return true;
		}

		/** Validate a selected texture output and describe its pixel layout in Output. Returns false after finishing with an error. */
		bool PrepareTexture(const FResponseTexture& Texture, FRenderResourceCaptureOutput& Output, int64& OutByteCount)
		{
			if (!Texture.Texture || Texture.Transform.Viewport.IsEmpty())
			{
				FinishWithError(EResultCode::Partial, FString::Printf(TEXT("%s returned %s without any pixels."), *Request.Endpoint.ToString(), *Texture.Name.ToString()));

				return false;
			}

			FRHITexture* RHITexture = Texture.Texture->GetRHI();
			if (!RHITexture)
			{
				FinishWithError(EResultCode::Unavailable, TEXT("The response texture has no RHI resource."));

				return false;
			}

			const FRHITextureDesc& Desc = RHITexture->GetDesc();
			if (!IsSupportedReadbackFormat(Desc.Format) || Desc.Dimension != ETextureDimension::Texture2D || Desc.NumSamples != 1)
			{
				FinishWithError(EResultCode::NotImplemented, TEXT("Readback requires a supported uncompressed, single-sample 2D format. No implicit format conversion is performed."));

				return false;
			}

			const FIntRect Rect = Texture.Transform.Viewport;
			if (Rect.Min.X < 0 || Rect.Min.Y < 0 || Rect.Max.X > Desc.Extent.X || Rect.Max.Y > Desc.Extent.Y)
			{
				FinishWithError(EResultCode::InternalError, TEXT("Renderer returned an invalid output rectangle."));

				return false;
			}

			const int32 BytesPerPixel = GPixelFormats[Desc.Format].BlockBytes;
			const int64 ByteCount = int64(Rect.Width()) * Rect.Height() * BytesPerPixel;
			if (!CheckOutputSize(Texture.Name, ByteCount))
			{
				return false;
			}

			Output.Name = Texture.Name;
			Output.Kind = ERenderResourceCaptureOutputKind::Texture;
			FRenderResourceCaptureTexture& Layout = Output.Texture;
			Layout.Size = Rect.Size();
			Layout.PixelFormat = GPixelFormats[Desc.Format].Name;
			Layout.Format = Desc.Format;
			Layout.RowStrideBytes = Rect.Width() * BytesPerPixel;
			Layout.CropMin = FVector2D(Texture.Transform.Crop.Min);
			Layout.CropMax = FVector2D(Texture.Transform.Crop.Max);
			Layout.Scale = Texture.Transform.MaxScale;
			OutByteCount = ByteCount;

			return true;
		}

		/** Copy every completed readback into the response, textures without row padding, then write the outputs that name a file. */
		void EndReadbacks()
		{
			for (int32 Index = 0; Index < Readbacks.Num(); ++Index)
			{
				FOutputReadback& Readback = Readbacks[Index];
				FRenderResourceCaptureOutput& Output = Outcome.Response.Outputs[Index];
				if (Readback.Buffer)
				{
					const void* Source = Readback.Buffer->Lock(Output.Data.Num());
					if (!Source)
					{
						FinishWithError(EResultCode::InternalError, TEXT("GPU buffer readback failed to map storage."));

						return;
					}

					FMemory::Memcpy(Output.Data.GetData(), Source, Output.Data.Num());
					Readback.Buffer->Unlock();
				}
				else
				{
					int32 RowPitch = 0;
					int32 BufferHeight = 0;
					const void* Source = Readback.Texture->Lock(RowPitch, &BufferHeight);
					const bool bCopied = Source && PackRows(Source, RowPitch, BufferHeight, Readback.BytesPerPixel, Output.Texture, Output.Data);
					if (Source)
					{
						Readback.Texture->Unlock();
					}

					if (!bCopied)
					{
						FinishWithError(EResultCode::InternalError, TEXT("GPU readback returned invalid storage or pitch."));

						return;
					}
				}
			}

			ReadbackComplete.store(true);

			// The bytes are in CPU memory: release the readbacks and the broker's output resources before writing any files.
			Readbacks.Reset();
			BrokerResponse = FResponseHandle();
			BeginWrites();
		}

		/** Finish, or first write each output that names a FilePath on a background task that owns its bytes. */
		void BeginWrites()
		{
			for (int32 Index = 0; Index < Request.Outputs.Num(); ++Index)
			{
				const FString& FilePath = Request.Outputs[Index].FilePath;
				if (!FilePath.IsEmpty())
				{
					Writes.Add({Index, UE::Tasks::Launch(UE_SOURCE_LOCATION,
							[Bytes = MoveTemp(Outcome.Response.Outputs[Index].Data), Texture = Outcome.Response.Outputs[Index].Texture,
								FilePath, bInvertAlpha = Request.Outputs[Index].bInvertAlpha,
								// The selected output's name: an unnamed request selects the endpoint's only output.
								bFinalColor = Request.Endpoint == TEXT("FinalColor") && Outcome.Response.Outputs[Index].Name == TEXT("Color")]() mutable
					{
						return WriteCaptureFile(MoveTemp(Bytes), Texture, FilePath, bInvertAlpha, bFinalColor);
					})});
				}
			}

			if (Writes.IsEmpty())
			{
				Finish();
			}
		}

		/** Report the written files in the response, or fail if any write did not succeed. */
		void EndWrites()
		{
			for (FOutputWrite& Write : Writes)
			{
				const FString& FilePath = Request.Outputs[Write.OutputIndex].FilePath;
				if (!Write.Task.GetResult())
				{
					FinishWithError(EResultCode::Unavailable, FString::Printf(TEXT("Could not write %s."), *FilePath));

					return;
				}

				Outcome.Response.Outputs[Write.OutputIndex].FilePath = FilePath;
			}

			Finish();
		}
	};

	/** Attaches pending captures to matching renders. One per subsystem; used only on the game thread. */
	class FCaptureExtension : public FSceneViewExtensionBase
	{
		/** A capture waiting for its world to render. */
		struct FPendingCapture
		{
			/** World whose renders are matched. */
			TWeakObjectPtr<UWorld> World;
			/** Render target to match, set only by tests (see FTestAccess); explicitly null selects the world's game viewport. */
			TWeakObjectPtr<UTextureRenderTarget2D> Target;
			/** The capture whose broker request is attached. */
			TSharedRef<FCaptureState, ESPMode::ThreadSafe> State;
			/** Editor viewport selected when the capture starts; a weak reference permits it to close. */
			TWeakPtr<FSceneViewport> EditorViewport;
			bool bEditorViewport = false;
		};

	public:
		explicit FCaptureExtension(const FAutoRegister& Register)
			: FSceneViewExtensionBase(Register) {}

		/** Attach the capture's broker request to the next matching render of World into Target or the selected viewport. */
		void Add(UWorld* World, UTextureRenderTarget2D* Target, TSharedRef<FCaptureState, ESPMode::ThreadSafe> State,
			const TSharedPtr<FSceneViewport>& EditorViewport = nullptr)
		{
			check(IsInGameThread());
			Pending.Add({World, Target, MoveTemp(State), EditorViewport, EditorViewport.IsValid()});
		}

		/** Drop captures that were abandoned or whose world is gone. */
		void Prune()
		{
			check(IsInGameThread());
			Pending.RemoveAllSwap([](const FPendingCapture& Entry) { return Entry.State->Abandoned.load() || !Entry.World.IsValid(); });
		}

		/** Attach each pending capture that matches this family; each capture attaches to one render. Unlike SetupViewFamily, runs only for families that render. */
		virtual void BeginRenderViewFamily(FSceneViewFamily& Family) override
		{
			check(IsInGameThread());
			Pending.RemoveAllSwap([&Family](const FPendingCapture& Entry)
			{
				if (!Matches(Entry, Family))
				{
					return false;
				}

				Family.RenderRequests.Add(Entry.State->BrokerRequest);

				return true;
			});
		}

	private:
		/** Active only for renders of a world with a pending capture. */
		virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
		{
			const UWorld* World = Context.GetWorld();
			return World && Pending.ContainsByPredicate([World](const FPendingCapture& Entry) { return Entry.World.Get() == World; });
		}

		/** Whether the family renders the entry's world in its render context, into its target or selected viewport. */
		static bool Matches(const FPendingCapture& Entry, const FSceneViewFamily& Family)
		{
			UWorld* World = Entry.World.Get();
			// Hit-proxy renders draw object ids, not the image.
			if (!World || Entry.State->Abandoned.load() || !Family.Scene || Family.Scene->GetWorld() != World
				|| Family.RenderContext != Entry.State->Request.Context || Family.EngineShowFlags.As<FEditorShowFlags>().HitProxies)
			{
				return false;
			}

			// Test only: render-target captures. Resolve the target's resource per render: resizing or UpdateResource replaces it
			// after the capture starts.
			if (!Entry.Target.IsExplicitlyNull())
			{
				return Entry.Target.IsValid() && Family.RenderTarget == Entry.Target->GameThread_GetRenderTargetResource();
			}

			if (Entry.bEditorViewport)
			{
				const TSharedPtr<FSceneViewport> Viewport = Entry.EditorViewport.Pin();
				return Viewport && Family.RenderTarget == Viewport.Get();
			}

			// The game viewport renders its families into its FViewport, resolved per render since it can change.
			const UGameViewportClient* Client = World->GetGameViewport();
			return Client && Client->Viewport && Family.RenderTarget == Client->Viewport;
		}

		/** Captures waiting for a matching render. */
		TArray<FPendingCapture> Pending;
	};

	/** The game-thread side of one capture. Created and destroyed only on the game thread, which reports its references to GC. */
	struct FCapture : public FGCObject
	{
		/** Result handed to the caller and completed on the game thread. */
		TObjectPtr<URenderResourceCaptureAsyncResult> Result = NewObject<URenderResourceCaptureAsyncResult>();
		/** Render target the capture matches, set only by tests (see FTestAccess), kept alive until the capture is removed. */
		TObjectPtr<UTextureRenderTarget2D> Target;
		/** World whose render the capture waits for. */
		TWeakObjectPtr<UWorld> World;
		/** Editor viewport chosen at capture start, without extending its lifetime. */
		TWeakPtr<FSceneViewport> EditorViewport;
		bool bEditorViewport = false;
		/** Capture state shared with the render thread; null when the capture failed to start. */
		TSharedPtr<FCaptureState, ESPMode::ThreadSafe> State;
		/** FPlatformTime::Seconds() after which waiting for the render/readback fails as timed out. */
		double Deadline = 0;

		/** Report the result, the render target and the object references held by the capture state. */
		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(Result);
			Collector.AddReferencedObject(Target);
			if (State)
			{
				State->AddReferencedObjects(Collector);
			}
		}

		/** Name shown in GC reference reports. */
		virtual FString GetReferencerName() const override
		{
			return TEXT("UE::RenderResourceCapture::Private::FCapture");
		}

		/** Stop attaching to renders and let any issued readback drain. Safe to repeat, and harmless after the capture finishes. */
		void Abandon()
		{
			if (State)
			{
				State->Abandoned.store(true);
			}
		}

		/** Abandon the render-thread side, then complete the result with the outcome's response or error, unless its holder already did. */
		void Complete(FCaptureOutcome&& Outcome)
		{
			// Abandon first: completion callbacks run synchronously and may trigger a render that must not attach this request.
			Abandon();
			if (!Result->bIsComplete)
			{
				if (Outcome.Code == EResultCode::Ok)
				{
					Result->SetValue(MoveTemp(Outcome.Response));
				}
				else
				{
					Result->SetError(FString::Printf(TEXT("[%s] %s"), *StaticEnum<EResultCode>()->GetNameStringByValue(int64(Outcome.Code)), *Outcome.Reason));
				}
			}
		}

		/** Complete the result with an error code and reason. */
		void CompleteWithError(EResultCode Code, FString Reason)
		{
			Complete(FCaptureOutcome{Code, MoveTemp(Reason)});
		}
	};

	/** An endpoint listing waiting for its frame to end. Created and destroyed only on the game thread, which reports its result to GC. */
	struct FEndpointListing : public FGCObject
	{
		/** Result handed to the caller and completed on the game thread. */
		TObjectPtr<URenderResourceCaptureEndpointsAsyncResult> Result = NewObject<URenderResourceCaptureEndpointsAsyncResult>();
		/** The renderer's listing, resolved on the render thread once the frame ends. */
		TFuture<TArray<UE::Renderer::Requests::FEndpointAdvertisement>> Endpoints;

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(Result);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("UE::RenderResourceCapture::Private::FEndpointListing");
		}

		/** Complete the result with the resolved endpoints, unless its holder already completed it. */
		void Complete()
		{
			TArray<FRenderResourceCaptureEndpointInfo> Infos;
			for (const UE::Renderer::Requests::FEndpointAdvertisement& Advertisement : Endpoints.Consume())
			{
				FRenderResourceCaptureEndpointInfo& Info = Infos.AddDefaulted_GetRef();
				Info.Name = Advertisement.EndpointName;
				Info.Access = Advertisement.Access;
				Info.Context = Advertisement.Context;
				Info.PrimaryOutput = Advertisement.PrimaryOutput;
				Info.ParametersType = const_cast<UScriptStruct*>(Advertisement.ParametersType);
				Info.Description = Advertisement.Description.ToString();
			}

			if (!Result->bIsComplete)
			{
				Result->SetValue(MoveTemp(Infos));
			}
		}
	};
}

using namespace UE::RenderResourceCapture::Private;

URenderResourceCaptureSubsystem::URenderResourceCaptureSubsystem()
	: FTickableGameObject(ETickableTickType::Never)
{
}

void URenderResourceCaptureSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	SetTickableTickType(ETickableTickType::Conditional);
}

UObject* URenderResourceCaptureSubsystem::ResolveToolDispatchTarget() const
{
	return GEngine ? GEngine->GetEngineSubsystem<URenderResourceCaptureSubsystem>() : nullptr;
}

void URenderResourceCaptureSubsystem::Deinitialize()
{
	bShuttingDown = true;
	SetTickableTickType(ETickableTickType::Never);
	for (const TSharedPtr<FEndpointListing>& Listing : EndpointListings)
	{
		Listing->Result->SetError(TEXT("[Unavailable] Render resource capture subsystem is shutting down."));
	}
	EndpointListings.Reset();

	if (!Captures.IsEmpty())
	{
		TArray<TSharedPtr<FCaptureState, ESPMode::ThreadSafe>> States;
		for (const TSharedPtr<FCapture>& Capture : Captures)
		{
			Capture->CompleteWithError(EResultCode::Unavailable, TEXT("Render resource capture subsystem is shutting down."));
			States.Add(Capture->State);
		}

		// The render thread owns the capture states: let file writes finish, then release them. Wait for that before
		// removing the GC reporting below, and before shutdown reaches the modules the writes use.
		ENQUEUE_RENDER_COMMAND(ReleaseRenderResourceCaptures)([States = MoveTemp(States)](FRHICommandListImmediate&)
		{
			for (const TSharedPtr<FCaptureState, ESPMode::ThreadSafe>& State : States)
			{
				for (FCaptureState::FOutputWrite& Write : State->Writes)
				{
					Write.Task.Wait();
				}
				State->Finish();
			}
		});
		FRenderCommandFence Fence;
		Fence.BeginFence();
		Fence.Wait();
	}

	Captures.Reset();
	Extension.Reset();
	Super::Deinitialize();
}

FString URenderResourceCaptureSubsystem::GetFileDirectory() const
{
	return GetCaptureDirectory();
}

// MCP marshals both limits calls through double-backed JSON numbers, so integer precision above 2^53 is not guaranteed.
// The CVar and Python can be used for byte-exact limits across the full nonnegative int64 range.
int64 URenderResourceCaptureSubsystem::GetCaptureLimits() const
{
	check(IsInGameThread());
	return int64(GCaptureOutputBudget.Budget->GetMaxBytes());
}

int64 URenderResourceCaptureSubsystem::SetCaptureLimits(int64 MaxRetainedOutputBytes)
{
	check(IsInGameThread());
	if (MaxRetainedOutputBytes < 0)
	{
		UE::SceneCaptureToolset::RaiseCaptureError(TEXT("[BadRequest] MaxRetainedOutputBytes must be nonnegative; the limit was not changed."));
		return GetCaptureLimits();
	}

	// Preserve active overrides and use the lowest writable priority for the constructor default.
	const FString Bytes = LexToString(MaxRetainedOutputBytes);
	CVarMaxRetainedOutputBytes.AsVariable()->ReplaceCurrentPriorityAndTag(*Bytes, ECVF_SetByConsole, ECVF_SetByScalability);
	return GetCaptureLimits();
}

bool URenderResourceCaptureSubsystem::IsEndpointDiscoverySupported() const
{
	return UE_WITH_RENDER_ENDPOINT_DISCOVERY != 0;
}

URenderResourceCaptureEndpointsAsyncResult* URenderResourceCaptureSubsystem::ListEndpoints(ERenderEndpointAccess AcceptedAccess)
{
	check(IsInGameThread());
	TSharedPtr<FEndpointListing> Listing = MakeShared<FEndpointListing>();
	if (AcceptedAccess > ERenderEndpointAccess::Private)
	{
		Listing->Result->SetError(TEXT("[BadRequest] AcceptedAccess must be Public, Internal, or Private."));
		return Listing->Result;
	}
	if (bShuttingDown)
	{
		Listing->Result->SetError(TEXT("[Unavailable] Render resource capture subsystem is shutting down."));
		return Listing->Result;
	}

	Listing->Endpoints = UE::Renderer::Requests::ListEndpoints(AcceptedAccess);
	if (Listing->Endpoints.IsReady())
	{
		// No discovery or no rendering: the listing resolved empty right away.
		Listing->Complete();
	}
	else
	{
		EndpointListings.Add(Listing);
	}

	return Listing->Result;
}

URenderResourceCaptureAsyncResult* URenderResourceCaptureSubsystem::Capture(UWorld* World, const FRenderResourceCaptureRequest& Request)
{
	return StartCapture(World, nullptr, Request);
}

URenderResourceCaptureAsyncResult* URenderResourceCaptureSubsystem::CaptureToFiles(UWorld* World, const FRenderResourceCaptureRequest& Request)
{
	check(IsInGameThread());
	if (Request.Outputs.IsEmpty() || Request.Outputs.ContainsByPredicate([](const FRenderResourceCaptureOutputRequest& Output)
		{ return Output.FilePath.IsEmpty(); }))
	{
		URenderResourceCaptureAsyncResult* Result = NewObject<URenderResourceCaptureAsyncResult>();
		Result->SetError(TEXT("[BadRequest] CaptureToFiles requires at least one output and a FilePath for every output."));

		return Result;
	}

	return Capture(World, Request);
}

URenderResourceCaptureAsyncResult* URenderResourceCaptureSubsystem::StartCapture(UWorld* World, UTextureRenderTarget2D* Target, const FRenderResourceCaptureRequest& Request)
{
	check(IsInGameThread());

	TSharedPtr<FCapture> NewCapture = MakeShared<FCapture>();

	FString Reason;
	FRenderResourceCaptureRequest Resolved = Request;
	if (!ValidateRequest(Resolved, Reason))
	{
		NewCapture->CompleteWithError(EResultCode::BadRequest, Reason);

		return NewCapture->Result;
	}

	if (bShuttingDown || !FApp::CanEverRender() || !GDynamicRHI || GUsingNullRHI)
	{
		NewCapture->CompleteWithError(EResultCode::Unavailable, TEXT("This process has no rendering RHI."));

		return NewCapture->Result;
	}

	const bool bRenderableWorld = IsValid(World) && World->Scene;
	TSharedPtr<FSceneViewport> EditorViewport;
	// Test only: Capture passes no target; FTestAccess passes one so tests can capture renders they schedule.
	if (Target)
	{
		if (!bRenderableWorld || !IsValid(Target) || !Target->GameThread_GetRenderTargetResource())
		{
			NewCapture->CompleteWithError(EResultCode::Unavailable, TEXT("A live renderable world and initialized render target are required."));

			return NewCapture->Result;
		}
	}
#if WITH_EDITOR
	else if (bRenderableWorld && World->WorldType == EWorldType::Editor)
	{
		UE::SceneCaptureToolset::Recording::FResolvedEditorViewport ResolvedViewport;
		if (!UE::SceneCaptureToolset::Recording::ResolveEditorViewport(FGuid(), ResolvedViewport, Reason))
		{
			NewCapture->CompleteWithError(EResultCode::Unavailable, MoveTemp(Reason));

			return NewCapture->Result;
		}
		EditorViewport = ResolvedViewport.SceneViewport;
		if (!ResolvedViewport.bIsShown || !EditorViewport->GetClient() || EditorViewport->GetClient()->GetWorld() != World)
		{
			NewCapture->CompleteWithError(EResultCode::Unavailable, TEXT("The active level viewport must be visible and render the requested editor world."));

			return NewCapture->Result;
		}
	}
#endif
	else
	{
		const UGameViewportClient* Client = bRenderableWorld ? World->GetGameViewport() : nullptr;
		if (!Client || !Client->Viewport)
		{
			NewCapture->CompleteWithError(EResultCode::Unavailable, TEXT("World has no live Game/PIE viewport."));

			return NewCapture->Result;
		}
	}

	// Encoding runs on background tasks, so load its module on the game thread before scheduling an image capture.
	if (Resolved.Outputs.ContainsByPredicate([](const FRenderResourceCaptureOutputRequest& Output) { return IsImageFile(Output.FilePath); }))
	{
		FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
	}

	NewCapture->World = World;
	NewCapture->Target = Target;
	NewCapture->EditorViewport = EditorViewport;
	NewCapture->bEditorViewport = EditorViewport.IsValid();
	NewCapture->State = MakeShared<FCaptureState, ESPMode::ThreadSafe>(Resolved);
	NewCapture->Deadline = FPlatformTime::Seconds() + FMath::Max(CVarTimeoutSeconds.GetValueOnGameThread(), 0.0f);
	Captures.Add(NewCapture);

	if (!Extension)
	{
		// Created with the first capture, so processes that never capture register no extension.
		Extension = FSceneViewExtensions::NewExtension<FCaptureExtension>();
	}

	Extension->Add(World, Target, NewCapture->State.ToSharedRef(), EditorViewport);

	return NewCapture->Result;
}

bool URenderResourceCaptureSubsystem::IsTickable() const
{
	// Completed captures stay in Captures until the render thread finishes them.
	return !bShuttingDown && (!Captures.IsEmpty() || !EndpointListings.IsEmpty());
}

TStatId URenderResourceCaptureSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(URenderResourceCaptureSubsystem, STATGROUP_Tickables);
}

void URenderResourceCaptureSubsystem::Tick(float DeltaTime)
{
	check(IsInGameThread());
	// Remove resolved listings before completing them, because completion callbacks can start new listings.
	TArray<TSharedPtr<FEndpointListing>> ResolvedListings;
	EndpointListings.RemoveAll([&ResolvedListings](const TSharedPtr<FEndpointListing>& Listing)
	{
		if (!Listing->Endpoints.IsReady() && !Listing->Result->bIsComplete)
		{
			return false;
		}
		ResolvedListings.Add(Listing);
		return true;
	});
	for (const TSharedPtr<FEndpointListing>& Listing : ResolvedListings)
	{
		if (Listing->Endpoints.IsReady())
		{
			Listing->Complete();
		}
	}

	// Loop over a copy of Captures, because the loop changes it:
	// finished captures are removed, and completion callbacks can start new captures.
	const TArray<TSharedPtr<FCapture>> Snapshot = Captures;
	for (const TSharedPtr<FCapture>& Capture : Snapshot)
	{
		if (Capture->Result->bIsComplete)
		{
			// Also clean up results completed by their holder, e.g. with SetError.
			Capture->Abandon();
		}
		else if (Capture->Result->IsCanceled())
		{
			Capture->CompleteWithError(EResultCode::Unavailable, TEXT("Capture was cancelled."));
		}
		// Once the readback is complete, the remaining work no longer depends on the world.
		else if ((!Capture->World.IsValid() || Capture->World->bIsTearingDown) && !Capture->State->ReadbackComplete.load())
		{
			Capture->CompleteWithError(EResultCode::Unavailable, TEXT("Capture world was destroyed."));
		}
		else if (Capture->bEditorViewport && !Capture->EditorViewport.IsValid() && !Capture->State->ReadbackComplete.load())
		{
			Capture->CompleteWithError(EResultCode::Unavailable, TEXT("Capture editor viewport was closed."));
		}
		else if (Capture->State->Finished.load())
		{
			// The render thread released the capture's resources before publishing its outcome, so the capture is
			// done: remove it before completion callbacks run, which may start new captures.
			Captures.RemoveSingleSwap(Capture);
			Capture->Complete(MoveTemp(Capture->State->Outcome));

			continue;
		}
		else if (FPlatformTime::Seconds() >= Capture->Deadline && !Capture->State->ReadbackComplete.load())
		{
			Capture->CompleteWithError(EResultCode::Unavailable, TEXT("No matching render/readback completed before the deadline. Ensure the source is rendering."));
		}

		if (Capture->State->Finished.load() && Capture->Result->bIsComplete)
		{
			Captures.RemoveSingleSwap(Capture);
		}
		else if (!Capture->State->PollQueued.exchange(true))
		{
			const TSharedPtr<FCaptureState, ESPMode::ThreadSafe> State = Capture->State;
			ENQUEUE_RENDER_COMMAND(PollRenderResourceCapture)([State](FRHICommandListImmediate& RHICmdList)
			{
				State->Poll(RHICmdList);
				State->PollQueued.store(false);
			});
		}
	}

	if (Extension)
	{
		Extension->Prune();
	}
}
