// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PostProcessMaterialCapture.h"
#include "ImageWriteQueue.h"
#include "ImageWriteStream.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Modules/ModuleManager.h"
#include "Rendering/PostProcessMaterialEndpoint.h"
#include "RenderRequest.h"
#include "RenderResponseReadback.h"
#include "SceneView.h"

namespace UE::PostProcessMaterialCapture
{
	namespace
	{
		using namespace Renderer::Requests;

		IImageWriteQueueModule& GetImageWriteQueueModule()
		{
			return FModuleManager::LoadModuleChecked<IImageWriteQueueModule>(TEXT("ImageWriteQueue"));
		}

		FString GetFilename(const FString& BaseFilename, const FString& MaterialName)
		{
			// The material name can go into the base filename as a format argument, {material}.
			TMap<FString, FStringFormatArg> FormatMappings;
			FormatMappings.Add(TEXT("material"), MaterialName);
			FString Filename = FString::Format(*BaseFilename, FormatMappings);

			// Otherwise it's appended, to keep the files of different materials apart.
			if (Filename == BaseFilename)
			{
				Filename = BaseFilename + TEXT("_") + MaterialName;
			}

			// The image write task replaces the extension with the format's.
			return Filename + TEXT(".png");
		}

		/** Null, with an ensure, unless the request was made by CreateRequest. */
		const FPostProcessMaterialEndpointParameters* GetParameters(const FRequest& Request)
		{
			const FPostProcessMaterialEndpointParameters* Parameters = Request.Parameters.GetPtr<FPostProcessMaterialEndpointParameters>();
			const bool bIsCaptureRequest = Request.Endpoint == Renderer::PostProcess::Endpoints::PostProcessMaterialEndpoint && Parameters;
			if (!ensureMsgf(bIsCaptureRequest, TEXT("Captures take requests made by UE::PostProcessMaterialCapture::CreateRequest.")))
			{
				return nullptr;
			}
			return Parameters;
		}

		TFuture<bool> RejectCapture()
		{
			return MakeFulfilledPromise<bool>(false).GetFuture();
		}

		/**
		 * The transfer function of the material's output, which the render reports: after tonemapping it depends on the output device, e.g.
		 * linear for HDR scene captures. Invalid for those the readback sinks can't decode (PQ, gammas other than 2.2), failing the capture.
		 */
		EGammaSpace GetColorEncoding(const FInstancedStruct& ResponseData)
		{
			const FPostProcessMaterialResponseData* Data = ResponseData.GetPtr<FPostProcessMaterialResponseData>();
			if (!Data)
			{
				return EGammaSpace::Invalid;
			}

			switch (Data->Transfer)
			{
			case EPostProcessMaterialTransfer::Linear:
				return EGammaSpace::Linear;
			// BT.709's curve is close to sRGB's, which decodes it within a few code values.
			case EPostProcessMaterialTransfer::SRGB:
			case EPostProcessMaterialTransfer::Rec709:
				return EGammaSpace::sRGB;
			case EPostProcessMaterialTransfer::Gamma:
				return FMath::IsNearlyEqual(Data->Gamma, 2.2f, 0.01f) ? EGammaSpace::Pow22 : EGammaSpace::Invalid;
			default:
				return EGammaSpace::Invalid;
			}
		}

		/** The source encoding of values written as rendered. */
		IImageWriteQueueModule::FReadbackSourceEncoding MakeFixedEncoding(EGammaSpace Encoding)
		{
			return [Encoding](const FInstancedStruct&)
			{
				return Encoding;
			};
		}
	}

	TSharedPtr<const FRequest> CreateRequest(FSceneViewFamily& ViewFamily, const FSceneView& View, UMaterialInterface* Material, const FRequestOptions& Options)
	{
		check(IsInGameThread());

		const int32 ViewIndex = ViewFamily.Views.IndexOfByKey(&View);
		if (!Material || !ensureMsgf(ViewIndex != INDEX_NONE, TEXT("The view to capture is not in the view family.")))
		{
			return nullptr;
		}

		FPostProcessMaterialEndpointParameters Parameters;
		Parameters.Material = Material;
		Parameters.Precision = Options.bFloat32 ? EPostProcessMaterialEndpointPrecision::Float32 : EPostProcessMaterialEndpointPrecision::Default;

		TSharedRef<FRequest> Request = MakeShared<FRequest>();
		Request->Endpoint = Renderer::PostProcess::Endpoints::PostProcessMaterialEndpoint;
		Request->ViewIndex = ViewIndex;
		Request->Context = ViewFamily.RenderContext;
		Request->AcceptedAccess = ERenderEndpointAccess::Internal;
		Request->Parameters.InitializeAs<FPostProcessMaterialEndpointParameters>(Parameters);
		Request->CreateDefaultResponsePool(1);

		if (Options.Crop)
		{
			FOutputTransform Transform;
			Transform.Crop = *Options.Crop;
			Request->OutputTransforms.Add(NAME_None, Transform);
		}

		ViewFamily.RenderRequests.Add(Request);
		return Request;
	}

	TFuture<bool> AddFileCapture(const TSharedRef<const FRequest>& Request, const FString& BaseFilename, const FFileCaptureOptions& Options)
	{
		check(IsInGameThread());

		const FPostProcessMaterialEndpointParameters* Parameters = GetParameters(*Request);
		if (!Parameters)
		{
			return RejectCapture();
		}

		// Their image wrappers can't compress the read back pixel formats.
		if (!ensureMsgf(Options.Format != EImageFormat::ICO && Options.Format != EImageFormat::ICNS && Options.Format != EImageFormat::TIFF,
			TEXT("Captures can't be written as ICO, ICNS or TIFF.")))
		{
			return RejectCapture();
		}

		const UMaterialInterface* Material = Parameters->Material.Get();

		FImageWriteTaskOptions WriteOptions;
		WriteOptions.Filename = GetFilename(BaseFilename, Material ? Material->GetName() : FString(TEXT("None")));
		WriteOptions.Format = Options.Format;
		WriteOptions.CompressionQuality = Options.CompressionQuality;

		// Float files (EXR, HDR) keep the values as rendered: after tonemapping they can be data rather than display color. Color in
		// other formats is stored as sRGB codes. Data is stored as rendered, at the format's precision (e.g. 16-bit PNG, float DDS, 8-bit
		// BMP and JPEG).
		const bool bStoresFloat = Options.Format == EImageFormat::EXR || Options.Format == EImageFormat::HDR;
		IImageWriteQueueModule::FReadbackSourceEncoding GetSource = MakeFixedEncoding(EGammaSpace::Linear);
		EGammaSpace Target = EGammaSpace::Linear;
		if (Options.Values == ECaptureValues::Color && !bStoresFloat)
		{
			GetSource = &GetColorEncoding;
			Target = EGammaSpace::sRGB;
		}
		return GetImageWriteQueueModule().AddFileReadback(Request, NAME_None, WriteOptions, MoveTemp(GetSource), Target);
	}

	TFuture<bool> AddPipeCapture(const TSharedRef<const FRequest>& Request, const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, ECaptureValues Values)
	{
		check(IsInGameThread());

		const FPostProcessMaterialEndpointParameters* Parameters = GetParameters(*Request);
		if (!Parameters)
		{
			return RejectCapture();
		}

		const bool bFloat32 = Parameters->Precision == EPostProcessMaterialEndpointPrecision::Float32;
		ensureMsgf(bFloat32 == Pipe->bIsExpecting32BitPixelData, TEXT("The capture request's precision doesn't match the pipe's bIsExpecting32BitPixelData."));

		IImageWriteQueueModule::FReadbackSourceEncoding GetSource = Values == ECaptureValues::Data ? MakeFixedEncoding(EGammaSpace::Linear) : IImageWriteQueueModule::FReadbackSourceEncoding(&GetColorEncoding);
		return GetImageWriteQueueModule().AddPipeReadback(Request, NAME_None, Pipe, MoveTemp(GetSource), EGammaSpace::Linear);
	}

	void FlushCaptures(TConstArrayView<TWeakPtr<const Renderer::Requests::FRequest>> Requests)
	{
		TArray<TSharedRef<const Renderer::Requests::FRequest>, TInlineAllocator<16>> PendingRequests;
		for (const TWeakPtr<const Renderer::Requests::FRequest>& Request : Requests)
		{
			if (TSharedPtr<const Renderer::Requests::FRequest> PinnedRequest = Request.Pin())
			{
				PendingRequests.Add(PinnedRequest.ToSharedRef());
			}
		}
		Readback::Flush(PendingRequests);
	}
}
