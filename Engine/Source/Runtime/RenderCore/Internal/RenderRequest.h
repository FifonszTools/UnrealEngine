// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/SpscQueue.h"
#include "Internationalization/Text.h"
#include "Math/Box2D.h"
#include "Math/IntRect.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "RenderGraphResources.h"
#include "RendererInterface.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Atomic.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "RenderRequest.generated.h"

/**
 * Render resource requests: clients ask the renderer for named resources (endpoints) of a view, and producers inside
 * the renderer answer them.
 *
 * 1. The client creates an FRequest and adds it to FSceneViewFamily::RenderRequests of every render that should answer it.
 *    In non-shipping builds, ListEndpoints lists the endpoints the renders of the next frame offer, with their parameter schema.
 *    The request's response pool bounds the responses in flight; clients that want the outputs drawn into their own
 *    textures fill it with responses holding those textures with SetResponsePool.
 * 2. The scene renderer's FBroker takes the family's requests whose context matches the family's RenderContext.
 * 3. While rendering a view, systems in the renderer offer endpoints to the scene renderer's FBroker.
 *    The broker makes note of the endpoint specification and returns the matching requests for that endpoint, if any.
 *    Requests whose parameters don't match the offered type are answered with BadRequest instead.
 * 4. The producer renders and responds with RDG resources, or fails the request with a result code and reason. The
 *    broker applies each output's transform and draws it into the request's texture, or a texture it allocates, unless the producer did so itself.
 * 5. At the end of the render graph, the broker handles the requests nobody answered, exports the resources out of the graph as pooled
 *    handles and publishes the offered endpoints for FindEndpoints. Once the graph has executed, it pushes each response into its request's queue.
 * 6. The client dequeues the response on its own thread with FRequest::DequeueResponse. Responses of one render share a
 *    FrameNumber. Destroying the returned handle returns the response to the pool.
 */

#ifndef UE_WITH_RENDER_ENDPOINT_DISCOVERY
#define UE_WITH_RENDER_ENDPOINT_DISCOVERY (!UE_BUILD_SHIPPING)
#endif

/**
 * Who an endpoint is for, from least to most private. Requests only get the endpoints up to the access they accept, see
 * FRequest::AcceptedAccess, so code can't come to depend on an endpoint that isn't meant for it by accident.
 */
UENUM()
enum class ERenderEndpointAccess : uint8
{
	/** A supported contract: clients may rely on it. */
	Public,

	/** For engine code. */
	Internal,

	/**
	 * Private to the renderer. Intended only for debugging tools.
	 * Code outside the renderer must not depend on it.
	 */
	Private,
};


/** Result of a render request, reported in its response. */
UENUM(meta = (PythonType))
enum class ERenderRequestResult : uint16
{
	Ok = 0,

	/**
	 * The producer served one request for this endpoint and view, and it wasn't this one. The response holds the outputs of the
	 * request that was served, see FResponse::RequestParameters; whether they're still useful is up to the client.
	 */
	Limited = 100,

	/**
	 * Answered, but the producer didn't produce every output the client asked for with an output transform or a texture.
	 * The client's textures for those outputs come back with an empty Transform.Viewport: they hold no output. A Limited
	 * response reports Limited instead.
	 */
	Partial,

	/** Malformed: parameter type doesn't match the offer, target doesn't fit, view index out of range, ... */
	BadRequest = 200,
	/** No system offered this endpoint for this view. */
	NotFound,
	/** Valid, but incompatible with another request this frame. */
	Conflict,

	/** The renderer failed, e.g. the endpoint was offered but the request was never answered. */
	InternalError = 300,
	/** The request is valid, but can't be served because it is not implemented. For example, the endpoint doesn't support cropping output. */
	NotImplemented,
	/** Offered, but can't be served by this render: feature disabled, budget, platform, build or project settings, ... */
	Unavailable,
};

namespace UE::Renderer::Requests
{
	using EResultCode = ERenderRequestResult;

	class FOutputResourceReservation;

	/** Shared output budget. Limits are sampled on the render thread at admission. */
	class FOutputResourceBudget
	{
	public:
		RENDERCORE_API explicit FOutputResourceBudget(uint64 InMaxBytes);

		uint64 GetMaxBytes() const { return LimitBytes.Load(); }
		void SetMaxBytes(uint64 InMaxBytes) { LimitBytes.Store(InMaxBytes); }

		/** RHI platform allocation size estimate (with descriptor-based fallback), scaled by GPUs. False on invalid descriptor or overflow. */
		RENDERCORE_API static bool EstimateTextureBytes(const FRHITextureDesc& Desc, uint64& OutBytes);

	private:
		friend class FOutputResourceReservation;
		void Release(uint64 Bytes);
		bool TryReserve(uint64 Bytes, uint64 ResponseBytes, FText& OutReason);
		TAtomic<uint64> LimitBytes;
		uint64 UsedBytes = 0;
	};

	/** Keeps a response's output charges until it retires. */
	class FOutputResourceReservation
	{
	public:
		RENDERCORE_API explicit FOutputResourceReservation(TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> InBudget);
		RENDERCORE_API ~FOutputResourceReservation();
		RENDERCORE_API bool TryAdd(uint64 Bytes, FText& OutReason);
		UE_NONCOPYABLE(FOutputResourceReservation);

	private:
		TSharedRef<FOutputResourceBudget, ESPMode::ThreadSafe> Budget;
		uint64 ReservedBytes = 0;
	};

	inline bool IsRequestError(EResultCode Status)
	{
		return uint16(Status) >= 200 && uint16(Status) < 300;
	}

	inline bool IsRendererError(EResultCode Status)
	{
		return uint16(Status) >= 300;
	}

	inline bool IsError(EResultCode Status)
	{
		return IsRequestError(Status) || IsRendererError(Status);
	}

	/**
	 * How a texture output is drawn: crop is applied first, then scale to fit the viewport, clamped to [MinScale, MaxScale].
	 * The result is drawn at the top-left of the viewport and clipped to it, dropping whole source pixels so the scale stays
	 * exact. The defaults return the source unchanged. A crop that selects no pixels, or MinScale above MaxScale, fails
	 * the request with BadRequest.
	 * Scaling point samples; clients that want filtering request a higher scale and downsample themselves. Any format that
	 * can be loaded in a shader can be scaled; depth outputs the broker allocates are R32F.
	 * The broker applies it to the outputs a producer returns, unless the producer applied it itself, e.g. to render only
	 * the cropped region; see FBroker::MapOutputTexture.
	 */
	struct FOutputTransform
	{
		/** Region of the source to keep, as fractions of the output's view rect: (0, 0) - (1, 1) is the whole view. */
		FBox2f Crop = FBox2f(FVector2f::ZeroVector, FVector2f::UnitVector);

		/** Lower limit on the scale applied to the cropped region. */
		float MinScale = 0.0f;

		/** Upper limit on the scale applied to the cropped region. Without a viewport, this is the scale that is used. */
		float MaxScale = 1.0f;

		/**
		 * The region to draw into. Empty means unbounded.
		 * With no target texture set, a non-empty size allocates the output at that size.
		 */
		FIntRect Viewport;

		bool operator==(const FOutputTransform& Other) const
		{
			return Crop.Min == Other.Crop.Min && Crop.Max == Other.Crop.Max && MinScale == Other.MinScale && MaxScale == Other.MaxScale
				&& Viewport == Other.Viewport;
		}
	};

	/**
	 * A texture output of a response. Transform is the transform as it was actually applied:
	 * Transform.Viewport is the region of Texture that holds the output, and empty if it holds none.
	 * If the client allocated the texture (and passed it along with FRequest::SetResponsePool), Name and Texture select the texture an output is drawn into.
	 */
	template<typename TextureType>
	struct TResponseTexture
	{
		FName Name;
		TextureType Texture{};

		FOutputTransform Transform;

		/** Set by the renderer on textures it allocated itself. Keep false on textures provided by the client. */
		bool bRendererOwned = false;
	};

	template<typename BufferType>
	struct TResponseBuffer
	{
		FName Name;
		BufferType Buffer{};
	};

	/**
	 * Answers a request for one rendered frame. Clients get it with pooled resources, see FResponse; inside the renderer,
	 * the broker builds it with graph resources first.
	 * The textures and buffers are read-only: they may be the renderer's own resources, or shared with other requests.
	 * Textures the client provided through FRequest::SetResponsePool may be written again once the response's handle is released.
	 * With multiple GPUs, the client's textures and buffers hold their contents on GPU0, whichever GPUs rendered the view.
	 * The client's textures are left in ERHIAccess::SRVMask, for reads outside of a render graph.
	 */
	template<typename TextureType, typename BufferType>
	struct TResponse
	{
		TResponse() = default;
		TResponse(const TResponse&) = default;
		TResponse(TResponse&&) = default;

		TResponse& operator=(const TResponse& Other)
		{
			if (this != &Other)
			{
				TResponse Copy(Other);
				*this = MoveTemp(Copy);
			}
			return *this;
		}

		TResponse& operator=(TResponse&& Other)
		{
			if (this != &Other)
			{
				FrameNumber = Other.FrameNumber;
				ResultCode = Other.ResultCode;
				Reason = MoveTemp(Other.Reason);
				PrimaryOutput = Other.PrimaryOutput;
				Textures = MoveTemp(Other.Textures);
				Buffers = MoveTemp(Other.Buffers);
				Data = MoveTemp(Other.Data);
				RequestParameters = MoveTemp(Other.RequestParameters);
				// Assignment must retire the old resources before refunding their charge, just like destruction.
				OutputReservation = MoveTemp(Other.OutputReservation);
			}
			return *this;
		}

		// Declared before resources so the last response copy retires its resources before refunding its charge.
		TSharedPtr<FOutputResourceReservation, ESPMode::ThreadSafe> OutputReservation;

		/** Frame index of the render as counted by FSceneViewFamily::FrameCounter. */
		uint64 FrameNumber = 0;

		EResultCode ResultCode = EResultCode::NotFound;
		FText Reason;

		/** The name of the endpoint's primary output, see FEndpointOffer::PrimaryOutput. None if it's unnamed or no endpoint was found. */
		FName PrimaryOutput;

		TArray<TResponseTexture<TextureType>, TInlineAllocator<1>> Textures;
		TArray<TResponseBuffer<BufferType>, TInlineAllocator<1>> Buffers;

		/** Additional CPU-side data. */
		FInstancedStruct Data;

		/**
		 * The parameters of the request the response was produced for: the request's own, or for Limited, those of the
		 * request that was served.
		 */
		FInstancedStruct RequestParameters;
	};

	using FResponseTexture = TResponseTexture<TRefCountPtr<IPooledRenderTarget>>;
	using FResponseBuffer = TResponseBuffer<TRefCountPtr<FRDGPooledBuffer>>;
	using FResponse = TResponse<TRefCountPtr<IPooledRenderTarget>, TRefCountPtr<FRDGPooledBuffer>>;

	/**
	 * Keep this handle alive for as long as the contents of the textures in the response must not be overwritten.
	 * Destroying it returns the response to the response pool, after which a later render may draw into those textures again. 
	 * Rendering commands that read the textures must be enqueued before the handle is destroyed: it's returned on the rendering
	 * thread, after the commands enqueued before. To pass the response on, move the handle.
	 */
	class FResponseHandle
	{
	public:
		FResponseHandle() = default;

		FResponseHandle(FResponseHandle&& Other)
			: Pool(MoveTemp(Other.Pool))
			, Response(MoveTemp(Other.Response))
		{
			Other.Response.Reset();
		}

		RENDERCORE_API FResponseHandle& operator=(FResponseHandle&& Other);

		FResponseHandle(const FResponseHandle&) = delete;
		FResponseHandle& operator=(const FResponseHandle&) = delete;

		RENDERCORE_API ~FResponseHandle();

		explicit operator bool() const
		{
			return Response.IsSet();
		}

		const FResponse& operator*() const
		{
			return Response.GetValue();
		}

		const FResponse* operator->() const
		{
			return &Response.GetValue();
		}

	private:
		friend class FRequest;

		FResponseHandle(TSharedPtr<TSpscQueue<FResponse>> InPool, FResponse&& InResponse)
			: Pool(MoveTemp(InPool))
			, Response(MoveTemp(InResponse))
		{
		}

		void RecycleResponse();

		TSharedPtr<TSpscQueue<FResponse>> Pool;
		TOptional<FResponse> Response;
	};

	class FRequest;

	namespace Private
	{
		/** Pushes a response taken from the pool into the queue. Called by the renderer at the end of each render. */
		RENDERCORE_API void EnqueueResponse(const FRequest& Request, FResponse&& Response);

		/** Takes a response from the request's response pool, if any is left. Called by the renderer, on the rendering thread. */
		RENDERCORE_API TOptional<FResponse> TakePoolEntry(const FRequest& Request);

		/** False for a request with a response pool of size zero, which is only answered in the render's graph and gets no queued responses. */
		RENDERCORE_API bool HasResponsePool(const FRequest& Request);
	}

	/**
	 * A request for one endpoint of a view. Sent with every render that should answer it.
	 * Modifying the request parameters requires a new request.
	 */
	class FRequest
	{
	public:
		FName Endpoint;

		/** Set this to select endpoints from a render that is not the main render, e.g. the HitProxy pass. */
		FName Context = NAME_None;

		/** The view in the family this request is for. */
		int32 ViewIndex = 0;

		/** Must match the parameter type the endpoint is offered with. Empty means defaults. */
		FInstancedStruct Parameters;

		/**
		 * The most private endpoint access the requester accepts; requests for more private endpoints fail with NotFound.
		 * Engine code sets Internal, debugging tools can set Private.
		 */
		ERenderEndpointAccess AcceptedAccess = ERenderEndpointAccess::Public;

		/**
		 * Optional: how texture outputs are returned, by output name as in the response. The None key maps to the endpoint's
		 * primary output (FEndpointOffer::PrimaryOutput). Outputs without a transform use DefaultOutputTransform. A
		 * transform for an output the producer doesn't produce makes the response Partial.
		 */
		TMap<FName, FOutputTransform> OutputTransforms;

		/**
		 * Optional: the transform for texture outputs without one in OutputTransforms, e.g. for endpoints whose output names
		 * aren't known up front. Unset returns them unchanged.
		 */
		TOptional<FOutputTransform> DefaultOutputTransform;

		/**
		 * Optional budget for retained outputs and mappings, including unused mappings. Set before submission.
		 * Requires a nonempty default response pool without client textures.
		 */
		TSharedPtr<FOutputResourceBudget, ESPMode::ThreadSafe> OutputBudget;

		/** The default maximum number of responses in flight: one for the client to read while the renderer draws the next. */
		static constexpr int32 DefaultMaxResponsesInFlight = 2;

		RENDERCORE_API FRequest();

		/**
		 * Dequeues the oldest response, if any. Clients must keep dequeuing: each render answering the request takes a
		 * response from the pool, and the handle returns it when destroyed; with none left, renders skip the request.
		 * Call from one thread at a time.
		 */
		RENDERCORE_API FResponseHandle DequeueResponse() const;

		/**
		 * Replaces the response pool with Count responses without pre-allocated textures: the renderer draws outputs into 
		 * renderer-owned textures, and at most Count responses are in flight. Do not call after request is submitted.
		 * Zero is for requests the renderer makes of itself (FBroker::AddRequest): no response is queued, the answer is only read
		 * in the render's graph with FBroker::GetPendingResponse, so its resources can stay transient.
		 */
		RENDERCORE_API void CreateDefaultResponsePool(int32 Count = DefaultMaxResponsesInFlight);

		/**
		 * Replaces the response pool with these slots, holding the client's textures the outputs are drawn into, matched
		 * to outputs by name. Outputs without a client texture get a renderer-owned one. 
		 * The number of responses in the array determines the maximum number of responses in flight; empty is like
		 * CreateDefaultResponsePool(0). Do not call after request is submitted. A client whose textures are only known on the rendering
		 * thread, e.g. a render target initialized this frame, may call it there, in a render command enqueued before the render.
		 */
		RENDERCORE_API void SetResponsePool(TArray<FResponse>&& PoolResponses);

	private:
		void EmptyResponsePool();

		friend void Private::EnqueueResponse(const FRequest& Request, FResponse&& Response);
		friend TOptional<FResponse> Private::TakePoolEntry(const FRequest& Request);
		friend bool Private::HasResponsePool(const FRequest& Request);

		TSharedRef<TSpscQueue<FResponse>> Responses = MakeShared<TSpscQueue<FResponse>>();

		/** After the request is submitted, only accessed on the rendering thread. */
		TSharedRef<TSpscQueue<FResponse>> ResponsePool = MakeShared<TSpscQueue<FResponse>>();

		/** Unset for a pool of size zero. Otherwise an empty pool means the responses are in flight. */
		bool bHasResponsePool = true;
	};

	/** An endpoint a producer offers for a view for a frame, see FBroker::Offer. */
	struct FEndpointOffer
	{
		FName EndpointName;

		/** Type of FRequest::Parameters the endpoint takes, or null if it takes none. */
		const UScriptStruct* ParametersType = nullptr;

		/**
		 * The default texture output. If no name is provided, e.g. for OutputTransforms or for output textures, this one is used.
		 * None means the output returned without a name.
		 */
		FName PrimaryOutput;

		/** What the endpoint provides and what its outputs and data represent. Consider keeping the text in a static rather than rebuilding it per offer. */
		FText Description;

		/** Requests for the endpoint must accept this access, see FRequest::AcceptedAccess. */
		ERenderEndpointAccess Access = ERenderEndpointAccess::Internal;
	};

	/** An endpoint a producer offered, for discovery. */
	struct FEndpointAdvertisement : FEndpointOffer
	{
		/** The render context it was offered in; see FRequest::Context. */
		FName Context;
	};

	/**
	 * Resolves with the endpoints offered in the next frame, on the rendering thread once that frame ends. Callable from any thread.
	 * The list is no guarantee on availability: the endpoints, and their specification, may change over frames.
	 * MostPrivate is the most private access listed, as for FRequest::AcceptedAccess.
	 * Without UE_WITH_RENDER_ENDPOINT_DISCOVERY, or if the application can't render (FApp::CanEverRender), resolves right away with no endpoints.
	 */
	RENDERCORE_API TFuture<TArray<FEndpointAdvertisement>> ListEndpoints(ERenderEndpointAccess MostPrivate = ERenderEndpointAccess::Public);
}

namespace UE::Renderer::Requests::Private
{
	/** Whether the renders of this frame gather the endpoints they offer, for ListEndpoints. Rendering thread. See FBroker::IsGatheringEndpoints. */
#if UE_WITH_RENDER_ENDPOINT_DISCOVERY
	RENDERCORE_API bool IsGatheringEndpoints();
#else
	inline bool IsGatheringEndpoints()
	{
		return false;
	}
#endif

	/** Adds the endpoints a render offered to the frame's listing. Called by the renderer at the end of each render that gathers them. */
	RENDERCORE_API void PublishOffers(FName Context, TArray<FEndpointOffer>&& Offers);
}

