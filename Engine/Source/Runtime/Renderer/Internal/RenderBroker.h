// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Misc/EnumClassFlags.h"
#include "RenderGraphDefinitions.h"
#include "RenderGraphResources.h"
#include "RenderRequest.h"
#include "SceneRenderingAllocator.h"
#include "ScreenPass.h"

class FRDGBuilder;
class FSceneView;
class FSceneViewFamily;

namespace UE::Renderer::Requests
{
	/** How the broker exports a resource a producer responded with to the client. */
	enum class EResourceExportFlags : uint8
	{
		/** The broker may hand the resource to the client without a copy. The producer guarantees nothing writes it after Respond. */
		None = 0,

		/** The broker copies the resource, so later passes are free to keep writing it, e.g. a texture the post processing chain keeps drawing into. */
		Copy = 1 << 0,

		/**
		 * Textures only. The producer applied the output's transform itself, rendering into the texture FBroker::MapOutputTexture provided.
		 * Required when rendering into a request's texture directly. That texture belongs to the response, so this excludes Copy.
		 */
		TransformApplied = 1 << 1,
	};
	ENUM_CLASS_FLAGS(EResourceExportFlags);

	struct FProducedTexture
	{
		FName Name;

		/**
		 * ViewRect is the region covering the view, or with TransformApplied, the drawn output, in texels of the subresource below.
		 * Empty means the whole subresource.
		 */
		FScreenPassTexture Texture;

		/**
		 * For mipped, array and cube textures: the 2D subresource that is the output. Slice is the array slice, or for cubes, the face
		 * (ArraySlice * 6 + Face). The broker always copies a subresource other than mip 0 of a 2D texture. Volume textures aren't supported.
		 */
		int32 MipIndex = 0;
		int32 Slice = 0;

		EResourceExportFlags Flags = EResourceExportFlags::Copy;
	};

	struct FProducedBuffer
	{
		FName Name;
		FRDGBufferRef Buffer = nullptr;
		EResourceExportFlags Flags = EResourceExportFlags::Copy;
	};

	struct FResponseBuilder
	{
		EResultCode ResultCode = EResultCode::Ok;

		TArray<FProducedTexture, TInlineAllocator<1>> Textures;
		TArray<FProducedBuffer, TInlineAllocator<1>> Buffers;

		FInstancedStruct Data;
	};

	/** A response as the broker builds it in the render's graph, before Finish exports its resources out of the graph into an FResponse. */
	using FPendingResponseTexture = TResponseTexture<FRDGTextureRef>;
	using FPendingResponseBuffer = TResponseBuffer<FRDGBufferRef>;
	using FPendingResponse = TResponse<FRDGTextureRef, FRDGBufferRef>;

	struct FOutputTextureMapping
	{
		/**
		 * The texture to write, and in ViewRect, exactly the pixels to write. Pixels outside the ViewRect must not be touched.
		 */
		FScreenPassRenderTarget Output;

		/** The Input passed to MapOutputTexture, with Rect cropped to the pixels that are actually used in the output. */
		FScreenPassTextureViewport Input;

		/**
		 * Maps texel positions in Output to texel positions in Input.
		 */
		FScreenTransform OutputToInput;
	};

	/**
	 * Matches requests made to a scene renderer to the responses of its producers.
	 */
	class FBroker
	{
	public:
		/** The broker of the render the view belongs to. */
		static RENDERER_API FBroker& Get(const FSceneView& View);

		/**
		 * Advertises an endpoint for a view this frame and retrieves the requests for it. 
		 * Each endpoint must be offered no more than once per view.
		 */
		TConstArrayView<const FRequest*> Offer(const FSceneView& View, const FEndpointOffer& EndpointOffer)
		{
			check(IsInRenderingThread());
			return OfferEndpoint(View, EndpointOffer, /*bOnlyFirst*/ false);
		}

		/**
		 * Like Offer, but returns the first eligible unbudgeted request, or the first eligible budgeted request if there are no unbudgeted ones.
		 * Returns nullptr if no requests are eligible. Other eligible requests can receive the served request's outputs with result code Limited.
		 */
		const FRequest* OfferOne(const FSceneView& View, const FEndpointOffer& EndpointOffer)
		{
			check(IsInRenderingThread());
			const TConstArrayView<const FRequest*> Requests = OfferEndpoint(View, EndpointOffer, /*bOnlyFirst*/ true);
			return Requests.IsEmpty() ? nullptr : Requests[0];
		}

		/**
		 * Answers a request returned by Offer. Each received request must be answered once (per frame).
		 *
		 * Don't write to the response's textures or buffers without EResourceExportFlags::Copy after calling Respond.
		 * The broker may hand them to the client without a copy, so later passes in the graph would change what the client receives.
		 */
		RENDERER_API void Respond(FRDGBuilder& GraphBuilder, const FRequest& Request, FResponseBuilder&& Response);

		/**
		 * For producers that apply an output's transform themselves, e.g. to render only the cropped region at the output size.
		 * This is optional, but more efficient: producers that don't call it return the full output texture and the broker will crop, scale and copy it.
		 *
		 * Input:      the output as the producer would render it without a transform. Extent is the size of the texture it
		 *             would render into, Rect the region covering the view, e.g. `FScreenPassTextureViewport(SceneColor)` or
		 *             `FScreenPassTextureViewport(Extent, View.ViewRect)`. Only the geometry is used, so no texture needs to
		 *             exist. The request's crop fractions are relative to Input.Rect.
		 * OutputDesc: the texture the producer would create for the output: format, flags and clear value; Extent is
		 *             ignored. The request's texture is used if it can be written that way and holds the same kind of
		 *             values; otherwise a texture is created from OutputDesc at the size of the output,
		 *             and Respond copies it into the request's texture, if any.
		 * OutMapping:  return value. Where to write the output, and what to show in it; see FOutputTextureMapping.
		 *
		 * The producer then writes every pixel of OutMapping.Output.ViewRect and nothing else, e.g. with `FScreenPassTextureViewport(Mapping.Output)`.
		 * Return it with `Response.Textures.Add({ .Name = Output, .Texture = Mapping.Output, .Flags = EResourceExportFlags::TransformApplied })`.
		 *
		 * Returns false if the request can't be served this way, e.g. transform is invalid.
		 * The request has then been automatically failed, don't Respond or Fail it.
		 */
		RENDERER_API bool MapOutputTexture(FRDGBuilder& GraphBuilder, const FRequest& Request, FName Output, const FScreenPassTextureViewport& Input,
			const FRDGTextureDesc& OutputDesc, FOutputTextureMapping& OutMapping);

		RENDERER_API void Fail(const FRequest& Request, EResultCode ResultCode, FText Reason);

		/**
		 * Adds a request from inside the renderer, e.g. based on showflags, alongside the view family's. Must be called
		 * before anything offers the endpoint. A request with a response pool of size zero is only answered
		 * in the graph, see GetPendingResponse; otherwise the response is queued in the request as usual.
		 */
		void AddRequest(const TSharedRef<const FRequest>& Request);

		/**
		 * The response to a request of this render as built so far, or null if it isn't answered yet. Its resources may only be read,
		 * in the render's graph, before Finish.
		 */
		const FPendingResponse* GetPendingResponse(const FRequest& Request) const;

		/**
		 * In a multi-GPU context, this copies the resources of responses that are only answered in the graph to the GPUs of DestGPUMask they weren't
		 * written on, so they can be read there before Finish, e.g. when compositing onto a render target on another GPU. A response
		 * whose resources aren't allocated on those GPUs fails with InternalError instead.
		 */
		void TransferPendingResponses(FRDGBuilder& GraphBuilder, int32 ViewIndex, FRHIGPUMask DestGPUMask);

		bool HasRequestForEndpointStartingWith(FStringView Prefix) const;

		/** True if there is an unanswered request for the endpoint. */
		bool HasRequestForEndpoint(FName Endpoint) const
		{
			return FindRequestForEndpoint(Endpoint) != nullptr;
		}

		/** The first still unanswered request for the endpoint, if any, e.g. to set up work with its parameters before offering it. */
		const FRequest* FindRequestForEndpoint(FName Endpoint) const;

		/**
		 * Whether this render gathers the endpoints offered to it, for ListEndpoints. Rendering thread.
		 * When false, producers can skip work that only serves discovery, e.g. offering endpoints nobody requested.
		 */
		bool IsGatheringEndpoints() const
		{
			return Private::IsGatheringEndpoints();
		}

		explicit FBroker(const FSceneViewFamily& InViewFamily);

		/**
		 * Call at the end of the render's graph. Responds to requests that were unanswered, exports the responses' resources out of the
		 * graph, queues each response for consumption once the graph has executed, and publishes the endpoints offered this frame.
		 */
		void Finish(FRDGBuilder& GraphBuilder);

		UE_NONCOPYABLE(FBroker);

	private:
		enum class ESlotState : uint8
		{
			Pending,
			Offered,
			Answered,

			/** A request OfferOne didn't return, answered with the served request's response. */
			Limited,

			/** A request whose response pool was empty. */
			Skipped,
		};

		struct FSlot
		{
			explicit FSlot(const TSharedRef<const FRequest>& InRequest)
				: Request(InRequest)
			{
			}

			/** Kept alive until the request is answered. */
			TSharedRef<const FRequest> Request;

			/** The output that None transform keys and unnamed pool textures are for, as offered. */
			FName PrimaryOutput;

			/** The textures of the response taken from the request's response pool, which the outputs are drawn into. Finish returns them with the response. */
			TArray<FResponseTexture, TInlineAllocator<1>> PoolTextures;

			/** Which of PoolTextures the response's outputs were drawn into, by index. Empty until answered, and after a failure. */
			TBitArray<> UsedPoolTextures;

			/** Whether a response was taken from the request's response pool, which the slot's response then returns. */
			bool bHasPoolEntry = false;

			/** The transforms MapOutputTexture applied, by output, for the response. */
			TArray<TPair<FName, FOutputTransform>, TInlineAllocator<1>> AppliedTransforms;

			TSharedPtr<FOutputResourceReservation, ESPMode::ThreadSafe> OutputReservation;
			/** MapOutputTexture already charged these allocations before Respond exports them. */
			TArray<FRDGTextureRef, TInlineAllocator<1>> ChargedMappedTextures;

			/**
			 * The GPUs holding the response's resources: the GPU mask it was answered in, which wrote them, narrowed to the view's GPUs.
			 * Endpoints answer in the scope of the passes producing them.
			 */
			FRHIGPUMask AnswerGPUMask = FRHIGPUMask::GPU0();

			/** For a limited slot, the slot that was served. */
			int32 ServedSlot = INDEX_NONE;
			ESlotState State = ESlotState::Pending;
			FPendingResponse Response;
		};

		/** With bOnlyFirst, the requests after the first get its response with Limited and are not returned. */
		RENDERER_API TConstArrayView<const FRequest*> OfferEndpoint(const FSceneView& View, const FEndpointOffer& EndpointOffer, bool bOnlyFirst);
		FSlot* FindSlot(const FRequest& Request);
		/** Adds a slot for the request, unless it has one. */
		void AddSlot(const TSharedRef<const FRequest>& Request);
		/** Takes a response from the request's response pool, once. Returns false if the pool is empty. */
		static bool TakePoolEntry(FSlot& Slot);
		/** Builds a slot's response from a producer's: applies the request's output transform and writes its targets. */
		void AnswerSlot(FRDGBuilder& GraphBuilder, FSlot& Slot, const FResponseBuilder& Response);
		void FailSlot(FSlot& Slot, EResultCode ResultCode, FText Reason);
		bool ReserveOutput(FSlot& Slot, uint64 Bytes);
		bool ReserveTexture(FSlot& Slot, const FRDGTextureDesc& Desc, FRDGTextureRef Texture = nullptr);
		/** An empty response for a slot, with the frame number and the parameters of the request that was served. */
		FPendingResponse MakePendingResponse(const FSlot& Slot) const;

		/**
		 * Registers the request's texture for an output, if any, and resolves the viewport to draw into. Fails the slot and
		 * returns false if the viewport is invalid.
		 */
		bool ResolveViewport(FRDGBuilder& GraphBuilder, FSlot& Slot, FName Output, const FOutputTransform& Transform, const TRefCountPtr<IPooledRenderTarget>& PoolTexture,
			FRDGTextureRef& OutTexture, FIntRect& OutViewport);

		const FSceneViewFamily& ViewFamily;

		/** Set by Finish: producers can no longer offer. */
		bool bFinished = false;

		/** The graph the responses are built in, which Finish exports their resources from. */
		const FRDGBuilder* AnswerGraphBuilder = nullptr;

		/** One per request. */
		TArray<FSlot, SceneRenderingAllocator> Slots;

		/** Indices into Slots by requested endpoint, so offering an endpoint nobody requested is a single lookup. */
		TMap<FName, TArray<int32, TInlineAllocator<1>>, SceneRenderingSetAllocator> SlotsByEndpoint;

#if UE_WITH_RENDER_ENDPOINT_DISCOVERY
		/** The first offer of each endpoint, for any view, published for discovery. */
		TArray<FEndpointOffer> Offers;
		TSet<FName, DefaultKeyFuncs<FName>, SceneRenderingSetAllocator> OfferedEndpoints;
#endif

		/**
		 * The requests each Offer returned, as consecutive ranges that callers hold views into until the end of the render.
		 * A request is offered at most once, so reserving one entry per slot up front means it never reallocates.
		 */
		TArray<const FRequest*, SceneRenderingAllocator> OfferedRequests;
	};
}
