// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Containers/UnrealString.h"
#include "Math/Box2D.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

class FSceneView;
class FSceneViewFamily;
class UMaterialInterface;
struct FImagePixelPipe;
enum class EImageFormat : int8;

namespace UE::Renderer::Requests
{
	class FRequest;
}

namespace UE::PostProcessMaterialCapture
{
	struct FRequestOptions
	{
		/** Renders the material to 32-bit float, rather than 16-bit float. */
		bool bFloat32 = false;

		/** The part of the view to capture, in normalized view coordinates. */
		TOptional<FBox2f> Crop;
	};

	/**
	 * Requests the material's output for the view and adds the request to the family.
	 * Pass it to AddFileCapture or AddPipeCapture. Returns null for invalid input.
	 * Remove the request from the family before rendering it again; captures only take its first response.
	 * Call on game thread, before the family is submitted for rendering, e.g. in ISceneViewExtension::SetupView. 
	 */
	ENGINE_API TSharedPtr<const Renderer::Requests::FRequest> CreateRequest(FSceneViewFamily& ViewFamily, const FSceneView& View, UMaterialInterface* Material, const FRequestOptions& Options = {});

	/** What the material outputs, which decides how a capture converts its values. */
	enum class ECaptureValues : uint8
	{
		/**
		 * Color: converted to the destination's encoding from the one the render reports for the material's output. When converting, outputs
 * the readback can't decode (PQ, gammas other than 2.2) fail the capture.
		 * Pipes receive linear color; files other than EXR and HDR store sRGB codes.
		 */
		Color,

		/**
		 * Data, e.g. normals or stencil values: delivered as the material outputs them. 8-bit-only files (e.g. BMP, JPEG) store them
		 * quantized to 8-bit codes, clamped to [0, 1]. PNG and 8-bit files store opaque alpha.
		 */
		Data,
	};

	struct FFileCaptureOptions
	{
		/**
		 * The file format. The file extension follows it.
		 * Request bFloat32 output to write HDR formats such as EXR at full precision.
		 */
		EImageFormat Format{};

		/** The format's compression quality, e.g. an EImageCompressionQuality for EXR files. */
		int32 CompressionQuality = 0;

		/**
		 * Data writes the material's values as they're rendered. Color writes 8-bit sRGB codes to formats other than EXR and HDR. Float files always hold the material's values.
		 */
		ECaptureValues Values = ECaptureValues::Data;
	};

	/**
	 * Performs readback of the response texture and writes it to BaseFilename.png or .exr, see Options, with
	 * {material} in BaseFilename replaced by the material's name, or _<material> appended if it has none.
	 * The future is set on the rendering thread or a write thread: true once the file is written, false if the operation failed.
	 * Call on game thread, after CreateRequest.
	 */
	ENGINE_API TFuture<bool> AddFileCapture(const TSharedRef<const Renderer::Requests::FRequest>& Request, const FString& BaseFilename, const FFileCaptureOptions& Options = {});

	/**
	 * As AddFileCapture, but pushes the output into Pipe, as FLinearColor pixels if the request is bFloat32, else FFloat16Color.
	 * The request must be bFloat32 if and only if Pipe->bIsExpecting32BitPixelData.
	 * The future is set on the rendering thread: true once the pixels are pushed, false if the operation failed and nothing is pushed.
	 */
	ENGINE_API TFuture<bool> AddPipeCapture(const TSharedRef<const Renderer::Requests::FRequest>& Request, const TSharedRef<FImagePixelPipe, ESPMode::ThreadSafe>& Pipe, ECaptureValues Values = ECaptureValues::Color);

	/**
	 * Game thread. Reads back the captures of Requests, and waits until their futures are set, except for file writes.
	 * This waits for the renders that are enqueued. Captures are not answered when those complete, are failed.
	 */
	ENGINE_API void FlushCaptures(TConstArrayView<TWeakPtr<const Renderer::Requests::FRequest>> Requests);
}
